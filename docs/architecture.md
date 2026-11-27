# Architecture

This document describes how ecat_gateway is put together: the layers, the
threading model, the master lifecycle, ESI matching, and the data path between
the real-time loop and the network API.

- Chinese version: [zh/design.md](zh/design.md) (older, board-specific
  wording retained for reference).
- Network contract: [device-integration.md](device-integration.md).
- Porting to another board/master: [porting.md](porting.md).

## 1. Scope

The gateway is an **application** on top of an IgH EtherCAT master. It does
not contain the EtherCAT master itself: kernel modules, bus/interface binding
and `/dev/EtherCAT<n>` are provided by IgH. The gateway:

1. opens and activates an IgH master,
2. discovers slaves and builds PDO layouts (from CoE/SII, enriched by ESI),
3. runs the cyclic process-data loop,
4. exposes control and data over REST + WebSocket,
5. serves a static Web console.

## 2. Layers

```
src/common/    Config, logging, JSON helpers                 (no IgH dependency)
src/engine/    EthercatMaster (ecrt RAII), RT loop, igh ioctls,
               ESI repository, Layout/Snapshot, Engine       (only layer touching IgH)
src/server/    HTTP routes, WebSocket hub, JSON codec         (talks to Engine only)
webui/         static Web console                             (talks to the HTTP API only)
```

`Engine` is the single owner of the master and the only component that mutates
bus state. `src/server/` and `webui/` never see `ecrt`/ioctl types.

## 3. Threading model

| Thread | Created by | Responsibility |
|---|---|---|
| Control thread | `Engine::start_thread()` | Serializes lifecycle commands (`start/stop/restart/rescan/esi_apply/...`), builds the layout, runs periodic background checks (auto-rescan, stability, alias refresh) every 500 ms. |
| RT thread | `do_start()` | The cyclic loop at `cycle_us`: receive → domain process → per-cycle callback → DC sync → queue → send, plus a once-per-second stats callback. Later joined at stop. |
| libhv network threads | `main()` | HTTP requests and WebSocket sessions. Commands block on a `std::future` resolved by the control thread. |
| Name thread | `do_start()` | Resolves PDO entry names from the CoE dictionary, only for slaves without ESI (detached on stop). |
| Identity thread | `do_start()` | Reads CoE identity (`0x1000/0x1008/0x1018`) in PREOP, bounded to ~6 s; detached on stop. |

Rules that keep this safe:

- **All bus state changes go through the control thread.** Network handlers
  submit `Engine::command(op, params)` and wait for the JSON result; the
  control thread drains a FIFO queue, so two conflicting lifecycle commands
  can never interleave.
- **The RT thread never takes a blocking lock.** Readers use a single-writer
  seqlock snapshot (`SnapshotStore::publish/read`); pending RxPDO writes are
  handed over with `try_lock`, and the RT path does no allocation or I/O.
- Slow/unsafe operations (SDO uploads, SII access) never run in OP: they are
  performed while the master is stopped or the slave is in PREOP, because some
  firmwares crash or stall if CoE is used in OP.

## 4. Master lifecycle

### 4.1 Start

```
open master (ecrt_request_master) → wait for SII readiness → slave configs + domains
  → ESI dir rescan
  → CoE identity read in PREOP (bounded, ≤6 s) → ESI matching
  → ESI PDO fallback for empty CoE PDO assignment; force-ESI for modular devices
  → setup_pdos_all (registry: PDO entry offsets, directions, bit lengths)
  → SM watchdog config, optional DC config
  → activate (ecrt_master_activate) → wait for OP (op_timeout_ms)
  → spawn RT thread; refresh alias registers later; start name resolution if needed
```

Retries: the start is attempted up to 4 times, re-opening the master, because
the IgH FSM may fail to read PDO assignment (`fsm_pdo_read`) while a CoE-broken
slave blocks the bus. The ESI fallback and modular-device flags are computed
once and reused across attempts.

`wait_for_op()` stops early when the expected number of slaves reached OP, or
when a slave explicitly refused the transition (AL error flag) for >1.5 s.

### 4.2 Stop / restart / rescan

- **stop**: stop RT thread, join it, detach helper threads, `ecrt_release_master`,
  clear layout/snapshots and RxPDO echo cache.
- **restart / mode / cycle**: stop then start with the new parameters.
- **rescan**: stop, `EC_IOCTL_MASTER_RESCAN` ioctl, start again (ESI directory
  is re-read on start, so a newly uploaded ESI takes effect).
- **estop**: zero all RxPDO outputs in the next RT cycle, request INIT for every
  slave, then stop the master.

### 4.3 Hot-plug and topology

Every `kStatusInterval` (20) RT cycles the loop reads `ecrt_master` /
`ecrt_master_state` and the per-slave AL states. The responding-slave count is
debounced (a change must persist ≥1 s) to survive broadcast glitches:

| Event | Detection | Action |
|---|---|---|
| Slave unplugged | responding count drops, link stays up | mark offline; **no** rescan |
| New slave inserted | responding count > configured slave count | debounce → auto rescan (if enabled) |
| Bus power restored | debounced responding 0 → >0 | debounce → auto rescan |
| Link flap only | link flips, responding unchanged | log only |

Auto-rescan is disabled during a suppression window after manual state
changes, and obeys `rescan_debounce_ms` / `rescan_cooldown_ms`.

## 5. ESI matching

For every slave the engine collects identity fields: vendor, product code,
revision, serial, device type, device name (SII name; CoE `0x1008` as fallback)
and matches them against all ESI files in `esi.dir`.

- **Identity mode (default)**: all non-zero fields must agree; the candidate
  with the most exact matches wins.
- **Compatibility mode** (`esi.compat_mode` or the Web UI toggle): only
  `product_code` (strict) and `serial` (equal or wildcard) are compared. This
  is for firmware whose advertised name does not match its ESI.

A slave **without a matching ESI** is held in PREOP: `setup_pdos_all()` skips
it entirely, so the IgH FSM has no sync-manager configuration and the slave
stays in PREOP instead of oscillating. The Web UI offers an ESI upload for that
slave; after rescan the slave can reach OP.

ESI also supplies:

- parameter names and data types (types from ESI are locked in the UI),
- PDO fallback when a slave's CoE PDO assignment is empty,
- modular-device (ETG.5001.1) geometry: `<Slots>`, `<Modules>`, module PDOs.

## 6. PDO registry and layout

`EthercatMaster` holds a fixed-size registry of mapped PDO entries:
`{slave, pdo_index, index, subindex, offset, bit_pos, bit_length, is_output}`.

- Offsets come from `ecrt_slave_config_reg_pdo_entry()`; each slave has its own
  domain, so per-slave clear/zero operations are possible.
- `Layout` (slaves → `SlaveMeta` with Rx/Tx `PdoMeta`) is the read-side
  projection used by the API, rebuilt on start/rescan and after identity
  resolution.
- `Byte-level access` uses `memcpy`-based reads/writes rather than the
  `EC_READ_*` macros for multi-byte values, to stay alignment-safe on ARM
  (unaligned PDO offsets otherwise trap with SIGBUS).
- `BOOL` entries are bit-packed and read/written bit-by-bit using `bit_pos`.

## 7. Data path

```
process image (per-slave domain)
   ▲ write (RT)                 │ read (RT)
   │ zero_rx_domain/clear/pdo   │ read_pdo_as_double/raw
RT cycle ──► Snapshot (seqlock) ──► /api/v1/pdo, WebSocket "pdo" stream
   ▲
   │ pending RxPDO writes (try_lock queue)
PUT /api/v1/pdo/{p} ──► Engine::command("pdo_write") ──► pending_writes_
```

- One `PUT` batch applies atomically in the next RT cycle.
- The engine caches the last written RxPDO value per slave/parameter so the Web
  UI (or another client) can echo user configuration; the cache is cleared on
  stop/estop/clear, because those reset the physical outputs.
- WebSocket `pdo`/`status` frames are built from `SnapshotStore::read()`; the
  push interval defaults to 200 ms.

## 8. Stability guard

The control thread watches per-slave AL state changes on a 5 s window. A slave
that changed state ≥4 times in that window is considered unstable (bad
firmware/ESI/CoE data): it is forced to PREOP and isolated from the process
data path; the master is restarted once so the remaining healthy slaves can
reach OP. Slaves held PREOP because their ESI is missing are excluded from this
heuristic (their state changes are intentional).

## 9. Network layer

- REST + WebSocket via vendored libhv; JSON via nlohmann (header-only).
- Every response is HTTP 200 with `{"code":0|error,"message":...,"data":...}`;
  see [device-integration.md](device-integration.md) for the full contract.
- The Web UI is plain HTML/CSS/JS served statically from `webui.dir`; no
  front-end build step.

## 10. Limits and known behaviours

- `kMaxSlaves = 16`, `kRegistrySize = 512` PDO entries are compile-time limits;
  raise them in `ecat_master.hpp` for bigger buses.
- The RT path is `SCHED_FIFO` + `mlockall`; tune `rt.cpu` and `isolcpus` for
  jitter-sensitive applications.
- Operations that write SII/EEPROM (`esi-apply`, `eeprom-format`, SII write)
  stop the master first and permanently modify the slave; the API returns
  verification results when possible.
- ESI/SII handling depends on libxml2 + zlib; `siitool` is derived from the
  IgH tooling and links into the binary under GPL-2.0-or-later.

## 11. Where to port

| Concern | Where |
|---|---|
| Master API (IgH `ecrt_*`) | `src/engine/ecat_master.{hpp,cpp}`, `src/engine/ecat_rt.cpp` |
| IgH-only ioctl operations (rescan, AL state, SDO, SII, registers) | `src/engine/igh_ioctl.{hpp,cpp}`, used from `src/engine/engine.cpp` |
| RT scheduling / CPU affinity | `src/engine/ecat_rt.cpp` |
| Deployment paths | `config/ecat_gateway.json`, `systemd/`, `scripts/` |
| Board toolchains | `docs/porting/examples/` (reference only) |

See [porting.md](porting.md) for step-by-step guidance.
