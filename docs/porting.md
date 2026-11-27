# Porting Guide

This project is intentionally free of board-specific code. Porting it to your
hardware means supplying four things **from the outside**:

1. a working **IgH EtherCAT master** on the target (kernel modules + userspace
   library),
2. a **toolchain** and an `IGH_ROOT` prefix for the build,
3. a **configuration** that matches your layout (`esi` dir, `webui` dir, RT
   core, HTTP bind),
4. a way to **start it at boot** (systemd or SysV init script).

Everything else — the engine, RT loop, API and Web UI — is portable Linux/C++17.

> Reference ports for two real boards (ARMv7 and AArch64/Buildroot) are kept in
> [`docs/porting/examples/`](porting/examples/). They are examples, not supported
> targets: copy and adapt them for your board.

## 1. What depends on the IgH master

| Area | Files | Notes |
|---|---|---|
| Master API | `src/engine/ecat_master.{hpp,cpp}`, `src/engine/ecat_rt.cpp` | `ecrt_*` calls: request/activate, domains, PDO registration, DC, watchdog |
| Extended operations via ioctl | `src/engine/igh_ioctl.{hpp,cpp}` (used from `engine.cpp`) | rescan, AL-state request, SDO upload/download, SII read/write, ESC register access |
| Behavioural assumptions | `src/engine/engine.cpp` | IgH FSM semantics (PDO read via CoE, PREOP/OP transitions), `EC_IOCTL_MASTER_RESCAN`, `AL status` register `0x0134` |

Nothing else includes `ecrt.h`. If you need to support a different stack
(SOEM, a vendor SDK, Windows), those two modules are the porting surface — see
§7.

## 2. Prerequisites on the target

- Linux with the IgH master kernel modules for your kernel (`ec_master` + a
  network driver, e.g. `ec_generic` or a vendor driver).
- The EtherCAT network interface bound to the master and **not** managed by
  the normal network stack.
- `libethercat.so` installed (or shipped in a private directory next to
  `ecatd`).
- `/dev/EtherCAT<n>` present for the master index you use
  (`ethercat.master_index`).
- A C++17 runtime (libstdc++) compatible with the toolchain used to build,
  plus `libxml2` and `zlib` at runtime.

Verify on the board first, independent of the gateway:

```bash
ethercat master          # shows master state (requires the ethercat CLI)
ethercat slaves          # must show your bus
ls -l /dev/EtherCAT0
```

## 3. Build for the board

Write a CMake toolchain file (see `examples/t153/toolchain.cmake` and
`examples/rk3576/toolchain.cmake`), then:

```bash
cmake -S . -B build/board \
      -DCMAKE_TOOLCHAIN_FILE=/path/to/your-toolchain.cmake \
      -DIGH_ROOT=/path/to/target/igh/prefix \
      -DCMAKE_BUILD_TYPE=Release
cmake --build build/board -j"$(nproc)"
```

`IGH_ROOT` must contain `include/ecrt.h` and `lib/libethercat.so` built for
the target architecture. Two common layouts:

- **Install prefix**: the directory you passed to IgH's
  `./configure --prefix=...` (`lib/.libs` also works).
- **Staging tree**: a buildroot/Yocto sysroot or a private prefix copied from
  the board.

Cross-toolchain notes:

- If your toolchain has no `libxml2`/`zlib` headers, point CMake at your
  sysroot (`CMAKE_SYSROOT` + `CMAKE_FIND_ROOT_PATH`) or install the dev
  packages there.
- `find_package(LibXml2)` and `find_package(ZLIB)` honour `CMAKE_SYSROOT` and
  `CMAKE_PREFIX_PATH`.

## 4. Configuration for your layout

Copy `config/ecat_gateway.json` and adjust:

| Key | Porting decision |
|---|---|
| `esi.dir` | Absolute path, or `esi` next to the binary working directory |
| `webui.dir` | Keep `webui` (relative) for a movable install tree |
| `ethercat.master_index` | The IgH master you bound the interface to |
| `rt.cpu` | Isolated core for the RT thread (`-1` = no pinning) |
| `http.listen` / `http.port` | Bind to the control-network interface, not `0.0.0.0`, if exposed |
| `log.file` | Empty = stdout (systemd/journal or the init script’s redirect) |

## 5. Deploy a self-contained tree

The app resolves `esi` and `webui` relative to its working directory, so ship
one directory and run it from there:

```bash
cmake --install build/board --prefix /opt/ecat_gateway
# /opt/ecat_gateway/{bin/ecatd, config/, webui/, systemd/}

/opt/ecat_gateway/bin/ecatd --config /opt/ecat_gateway/config/ecat_gateway.json
```

`scripts/install.sh` automates the copy and can install/enable the systemd
unit; `scripts/ecat_gateway.sh` is a small start/stop/restart/status wrapper.
For boards without systemd, see `examples/S99ecat_gateway.init` and
`examples/deploy.sh` (uses `tar` over `ssh`, which works when the board has no
`sftp-server`).

If the board’s `libstdc++`/glibc is older than the toolchain requires, ship a
private runtime next to `ecatd` and set the interpreter/RUNPATH with
`patchelf` instead of touching system libraries — the reference T153 port
documents this pattern (§8).

## 6. Start at boot

### systemd

```bash
sudo cp /opt/ecat_gateway/systemd/ecat_gateway.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now ecat_gateway
```

The unit sets `LimitMEMLOCK=infinity` and runs as root (needed for
`SCHED_FIFO` and `/dev/EtherCAT<n>`). Adjust `After=`/`Wants=` if your IgH
master is started by a different unit.

### SysV init

Copy `examples/S99ecat_gateway.init` to `/etc/init.d/S99ecat_gateway` (or the
name your init system expects), adjust `PREFIX`, and make sure it runs **after**
the IgH master init script.

## 7. RT tuning

The RT thread runs `SCHED_FIFO` (priority 80) with `mlockall(MCL_CURRENT|MCL_FUTURE)`
and optional CPU pinning (`rt.cpu` → `ECAT_CPU` env). To get stable jitter:

- Boot with `isolcpus=<core>` (and, if available, `nohz_full=`/`rcu_nocbs=`) so
  the RT core runs nothing else.
- Pin the RT thread to that core (`rt.cpu`); keep the network IRQ and the IgH
  master threads on other cores.
- Keep `ethercat.default_cycle_us` realistic for your CPU and bus length; watch
  `max_latency_us`, `max_exec_us` and `overrun_count` in `/master/status` and
  the Web UI.
- Ensure the process may raise `SCHED_FIFO` (root, or `CAP_SYS_NICE`) and lock
  memory (`CAP_IPC_LOCK` / `LimitMEMLOCK=infinity`).

## 8. Reference notes from the original boards

The gateway was first deployed on two Tronlong boards. The reusable lessons:

- **T153 (ARMv7, glibc 2.33)**: the toolchain output required glibc ≥ 2.34 and
  `GLIBCXX_3.4.29`; shipping a private glibc/libstdc++/libxml2/libz set in
  `lib/` and rewriting `PT_INTERP`/`RUNPATH` with `patchelf` avoids touching
  the board’s system libraries. The board had no `sftp-server`, so deployment
  used `tar` over `ssh`.
- **RK3576 (AArch64, Buildroot)**: build against the Buildroot sysroot so
  headers/libraries match the board; the IgH master was started by the board’s
  own init script and the gateway only consumed `/dev/EtherCAT0`.

See [`examples/t153/`](porting/examples/t153/) and [`examples/rk3576/`](porting/examples/rk3576/).

## 9. Replacing IgH with another master stack

If your platform cannot run IgH, port the two modules above:

| IgH operation | Used for | What a port must provide |
|---|---|---|
| `ecrt_request_master` / `ecrt_master_activate` / `ecrt_release_master` | lifecycle | open/close a bus handle |
| `ecrt_master` / `ecrt_master_state` / `ecrt_master_get_slave` | slave info, AL state, link state | enumerate slaves + per-slave state |
| `ecrt_master_slave_config` / `ecrt_master_create_domain` | per-slave config & domain | map process data |
| `ecrt_slave_config_pdos` / `ecrt_slave_config_reg_pdo_entry` | PDO mapping + offsets | register entry offsets/bit lengths |
| `ecrt_master_receive/send`, `ecrt_domain_process/queue` | RT cycle | cyclic process-data exchange |
| `ecrt_master_application_time`, `ecrt_master_sync_reference_clock`, `ecrt_master_sync_slave_clocks` | DC mode | distributed-clock sync |
| `ecrt_slave_config_dc`, `ecrt_slave_config_watchdog` | DC/watchdog config | equivalent configuration |
| ioctl `RESCAN`, `SLAVE_STATE`, SDO upload/download, SII read/write, register read | extended ops | bus rescan, state request, mailbox/SII access |

Practical approach:

1. Keep the `EthercatMaster` public interface (types in `ecat_master.hpp`:
   `SlaveInfo`, `PdoEntry`, registry accessors, domain data, `zero_rx_*`,
   `pdo_read/pdo_write`).
2. Implement it over your stack; keep the same domain semantics (writable
   process image before queue, readable after process, `offset` relative to the
   domain buffer).
3. Re-implement the `igh_*` helpers (`src/engine/igh_ioctl.{hpp,cpp}`) over your
   stack’s mailbox/SII API.
4. `setup_pdos_all()` and `wait_for_op()` encode IgH FSM behaviour (SII/CoE PDO
   precedence, PREOP as the “no PDO configured” hold state) — adapt comments and
   expectations for your FSM.
5. Keep the API contract unchanged: `docs/device-integration.md` is the
   externally visible behaviour, and `tests/smoke_test.sh` plus the
   `config_unit` test run without hardware against the stub.

A stub build (`-DECAT_IGH_STUB=ON`) is the fastest way to develop a new
backend skeleton and the surrounding tests without hardware.
