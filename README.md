# ecat_gateway

[![CI](https://github.com/vZora1/ecat-gateway/actions/workflows/ci.yml/badge.svg)](https://github.com/vZora1/ecat-gateway/actions/workflows/ci.yml)
[![License: GPL-2.0-or-later](https://img.shields.io/badge/license-GPL--2.0--or--later-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-informational.svg)](https://en.cppreference.com/w/cpp/17)

A **web-based EtherCAT master gateway** built on top of the
[IgH EtherCAT master](https://docs.etherlab.org/ethercat/). It exposes the
master over **REST + WebSocket**, ships a **built-in Web console**, and adds
the engineering features that are usually missing from a bare IgH
application: ESI-driven parameter names/types, per-slave PDO read/write,
module/slot profiles (ETG.5001.1), hot-plug detection, SII/EEPROM tooling and
a real-time control loop with FreeRun/DC support.

The project is deliberately **board-agnostic**: there is no board-specific
code, path or CPU number in the source tree. Everything a port needs
(toolchain, IgH install prefix, ESI directory, RT core, deployment layout) is
configured, not compiled in. See **[docs/porting.md](docs/porting.md)**.

> Status: the gateway has been field-tested on ARM boards running IgH 1.6.x.
> It is control-network infrastructure — do not expose it to untrusted networks
> (see [SECURITY.md](SECURITY.md)).

---

## Features

- **Master lifecycle over the network** — start / stop / restart / rescan,
  FreeRun or Distributed Clock, configurable cycle time, emergency stop.
- **Web console** — master control page plus one page per slave: live TxPDO
  values, RxPDO writes with per-parameter types, slave state switching, ESI
  upload, SII download/format, slot (module) configuration.
- **Typed PDO access** — ESI is matched against the slave identity (CoE
  `0x1000/0x1008/0x1018`) and provides parameter names, data types and PDO
  grouping. A `product_code + serial` compatibility mode covers firmware whose
  advertised device name does not match its ESI.
- **Safety rails** — slaves without a matching ESI file are held in PREOP
  instead of being driven with guessed process data; unstable slaves are
  isolated; a 5 s cool-down prevents state-change storms.
- **Hot-plug handling** — disconnect/reconnect is detected from the master's
  responding-slave and link state, with debounced automatic rescan.
- **Developer friendly** — build and test on a laptop with no hardware using
  `-DECAT_IGH_STUB=ON`; CTest unit + end-to-end smoke tests; CI on every push.

## Architecture at a glance

```
┌────────────────────────────── Web / API clients ──────────────────────────────┐
│  browser (Web UI)          REST /api/v1/...          WebSocket /api/v1/ws     │
└───────────────┬───────────────────────┬───────────────────────┬───────────────┘
                │ libhv (HTTP/WS/static)│                       │
┌───────────────▼───────────────────────▼───────────────────────▼───────────────┐
│                              server/  (REST + WS hub)                         │
├───────────────────────────────────────────────────────────────────────────────┤
│  engine/   control thread: lifecycle commands, layout, ESI matching,          │
│            pending RxPDO writes;  RT thread: receive → process → publish →    │
│            queue → send;  lock-free snapshot store for readers                │
├───────────────────────────────────────────────────────────────────────────────┤
│  ecat_master / ecat_rt / igh_ioctl  ── IgH userspace API (ecrt) + ioctl       │
├───────────────────────────────────────────────────────────────────────────────┤
│  IgH EtherCAT master (kernel modules)  ──  /dev/EtherCAT<n>  ──  bus (ETH)    │
└───────────────────────────────────────────────────────────────────────────────┘
```

More detail: [docs/architecture.md](docs/architecture.md); the network contract:
[docs/device-integration.md](docs/device-integration.md).

## Requirements

| Item | Notes |
|---|---|
| OS | Linux (RT thread uses POSIX `SCHED_FIFO` / `mlockall` / CPU affinity) |
| EtherCAT master | IgH EtherCAT master 1.6.x: kernel modules + userspace `libethercat` (`ecrt.h`, `lib/libethercat.so`), `/dev/EtherCAT<n>` |
| Compiler | C++17 (GCC 11+ or Clang 14+) |
| Build | CMake >= 3.16 |
| Libraries | libxml2, zlib (ESI XML parsing / SII generation) |

## Quick start (no hardware)

```bash
cmake -S . -B build/stub -DECAT_IGH_STUB=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/stub -j"$(nproc)"
ctest --test-dir build/stub --output-on-failure     # unit + smoke tests

./build/stub/bin/ecatd --config config/ecat_gateway.json
# open http://127.0.0.1:8080  (status: stopped, empty bus, as expected)
```

The stub replaces `libethercat` with a link-time placeholder: it never touches
hardware. Use it for API/Web UI work and CI; never on a live bus.

## Build against a real IgH master

```bash
# IGH_ROOT may also be exported in the environment
cmake -S . -B build/release -DIGH_ROOT=/opt/etherlab -DCMAKE_BUILD_TYPE=Release
cmake --build build/release -j"$(nproc)"

./build/release/bin/ecatd --help
./build/release/bin/ecatd --config config/ecat_gateway.json   # from the tree root
```

`IGH_ROOT` must contain `include/ecrt.h` and `lib/libethercat.so`. The IgH
master itself (kernel modules, bus binding, `ethercat` CLI) is installed and
started separately — this project only consumes it.

## Cross-compiling and deploying

Use a CMake toolchain file and pass it as usual:

```bash
cmake -S . -B build/board \
      -DCMAKE_TOOLCHAIN_FILE=/path/to/your-board-toolchain.cmake \
      -DIGH_ROOT=/path/to/board/igh/prefix
cmake --build build/board -j"$(nproc)"
```

Then install a self-contained tree (the app resolves `esi`/`webui` relative to
its working directory, so the tree can be moved as a unit):

```bash
cmake --install build/board --prefix /opt/ecat_gateway
# /opt/ecat_gateway/{bin/ecatd,config/,webui/,systemd/}
```

`scripts/install.sh` wraps this, and `systemd/ecat_gateway.service` starts the
service on boot. Board-specific toolchains, init scripts and deployment recipes
from the project's original deployment are kept as **reference examples** in
[docs/porting/examples/](docs/porting/examples/) — read
[docs/porting.md](docs/porting.md) before porting.

## Configuration

`config/ecat_gateway.json` (all keys optional; defaults shown):

| Key | Default | Meaning |
|---|---|---|
| `http.listen` / `http.port` | `0.0.0.0` / `8080` | API + Web UI bind address |
| `http.threads` | `2` | libhv worker threads |
| `websocket.enable` | `true` | Enable `/api/v1/ws` |
| `websocket.default_interval_ms` | `200` | Default push interval |
| `ethercat.master_index` | `0` | IgH master index → `/dev/EtherCAT<n>` |
| `ethercat.default_mode` | `freerun` | `freerun` or `dc` |
| `ethercat.default_cycle_us` | `1000` | Cycle time at start (µs, 50 … 1000000) |
| `ethercat.op_timeout_ms` | `15000` | Wait for slaves to reach OP |
| `ethercat.auto_rescan` | `true` | Debounced automatic rescan on hot-plug |
| `ethercat.rescan_debounce_ms` / `rescan_cooldown_ms` | `3000` / `10000` | Anti-storm tuning |
| `esi.dir` | `esi` | ESI (XML) directory; relative paths resolve against the CWD |
| `esi.compat_mode` | `false` | Match ESI by `product_code + serial` only |
| `rt.cpu` | `-1` | Pin the RT thread to a CPU (recommended in production, with `isolcpus=`) |
| `webui.dir` | `webui` | Static Web UI directory |
| `log.file` / `log.level` | `""` / `2` | Log file (empty = stdout), `0=err … 3=debug` |

`--config <path>` selects another file; `ecatd --version` / `--help` print
build information.

## RT tuning notes

- Pin the RT thread to an isolated core (`rt.cpu`) and boot the kernel with
  `isolcpus=<core>` and nohz/rcu isolation for best latency (`latency` /
  `max_exec` are visible in the Web UI and `/master/status`).
- `mlockall` and `SCHED_FIFO` need `CAP_IPC_LOCK` + `CAP_SYS_NICE` (typically
  root, or `LimitMEMLOCK=infinity` for systemd).
- The gateway does **not** load IgH modules or bind the network interface;
  start the IgH master first (systemd unit, init script, or `ethercat` CLI).
- Keep `ethercat.master_index` in sync with the `/dev/EtherCAT<n>` you want.

## Tests

```bash
cmake -S . -B build/stub -DECAT_IGH_STUB=ON
cmake --build build/stub -j"$(nproc)"
ctest --test-dir build/stub --output-on-failure
```

- `config_unit` — config parsing and persistence.
- `smoke` — starts `ecatd` on a loopback port, checks `/master/status`, the
  Web UI and the graceful failure of `master/start` on an empty bus.

## Project layout

```
src/common/     config, logging, small utilities
src/engine/     master wrapper, RT loop, IgH ioctls, ESI repository, engine
src/server/     REST routes, WebSocket hub, JSON encoding
webui/          static Web console (vanilla JS, no build step)
tests/          unit test, smoke test, no-hardware libethercat stub
third_party/    libhv (BSD-3), siitool (GPL-2.0-or-later), ecrt.h (LGPL-2.1)
docs/           architecture, porting, API contract; zh/ keeps Chinese docs
```

## Documentation

- [docs/architecture.md](docs/architecture.md) — design, threading model, data flow.
- [docs/device-integration.md](docs/device-integration.md) — REST/WebSocket contract for other devices and services.
- [docs/porting.md](docs/porting.md) — porting to your board / your EtherCAT master, with reference examples.
- [docs/zh/](docs/zh/) — Chinese versions of the design and integration docs.
- [examples/python/](examples/python/) — minimal standard-library REST client.
- [CHANGELOG.md](CHANGELOG.md), [CONTRIBUTING.md](CONTRIBUTING.md), [SECURITY.md](SECURITY.md).

## License

GPL-2.0-or-later — see [LICENSE](LICENSE).

Third-party components keep their own licenses:

- **libhv** (HTTP/WebSocket runtime, vendored) — BSD-3-Clause.
- **siitool** (ESI → SII conversion, vendored) — GPL-2.0-or-later (derived from
  the IgH EtherCAT master tooling); linked into `ecatd`, which is why the
  project as a whole is GPL-2.0-or-later.
- **ecrt.h** / **libethercat** (IgH userspace library) — LGPL-2.1. The header is
  vendored for building; the library is provided by your IgH installation.

Copyright (C) 2026 ecat-gateway contributors.
