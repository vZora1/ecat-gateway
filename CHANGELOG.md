# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.0.0] - 2026-11-27

First public release. The gateway was extracted from a board-specific
deployment; all hardware-specific build/deploy material now lives in
`docs/porting/examples/` as reference, and the core builds from a plain
CMake tree on any Linux host with an IgH EtherCAT master.

### Added

- REST + WebSocket API (`/api/v1/...`) for master lifecycle control, slave
  enumeration, PDO read/write, ESI file management and SII/EEPROM tooling.
- Built-in Web UI (static files served by the gateway): master control page and
  one page per slave, including per-parameter PDO read/write and RxPDO echo.
- ESI (XML) driven parameter names, types and module/slot (ETG.5001.1) support,
  with an identity-based ESI matcher and a `product_code + serial` compatibility
  mode.
- FreeRun and Distributed Clock (DC) operation modes, configurable cycle time,
  RT thread with optional CPU pinning (SCHED_FIFO, mlockall).
- Slave state control (INIT/PREOP/SAFEOP/OP), emergency stop (zero all RxPDO),
  per-slave RxPDO clear, hot-plug detection with automatic rescan.
- ESI → SII conversion and SII/EEPROM read/write/format (via vendored
  `siitool`), usable from REST and the Web UI.
- `-DECAT_IGH_STUB=ON` build mode with a bundled no-hardware `libethercat`
  stub for development and CI.
- Unit test (`config_unit`) and end-to-end smoke test (`smoke`) wired into
  CTest; GitHub Actions CI.
- Porting guide with T153 (ARMv7) and RK3576 (AArch64/Buildroot) reference
  examples under `docs/porting/`.
- GPL-2.0-or-later licensing with SPDX identifiers on all first-party files.

### Notes

- Tested against the IgH EtherCAT master 1.6.x userspace library; the master
  kernel modules, bus binding and `/dev/EtherCAT<n>` are supplied by IgH, not
  by this project.
