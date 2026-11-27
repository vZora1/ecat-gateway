# Third-party components

This directory vendors third-party code so the gateway builds reproducibly.
Each component keeps its upstream license; the project as a whole is
GPL-2.0-or-later because `siitool` (GPL-2.0-or-later) is linked into `ecatd`.

| Path | Component | Version | License | Notes |
|---|---|---|---|---|
| `libhv/` | [libhv](https://github.com/ithewei/libhv) | 1.3.3 | BSD-3-Clause | HTTP/WebSocket server, static files, JSON header. Built from source as `hv_static` with OpenSSL/MQTT/protocol support disabled. |
| `siitool/` | [siitool](https://github.com/synapticon/siitool) | v2.3 (upstream master) | GPL-2.0-or-later | ESI (XML) → SII (EEPROM image) conversion; library sources only (upstream CLI removed), with the project's upstream fixes applied. |
| `igh/include/ecrt.h` | IgH EtherCAT master userspace library (LGPL-2.1) | 1.6.x | LGPL-2.1 | API header, vendored for building. The library (`libethercat.so`) is **not** vendored: point `IGH_ROOT` at your IgH install, or use `-DECAT_IGH_STUB=ON` for hardware-free development. |
| `../tests/stub/ecrt_stub.c` | project-local stub | — | GPL-2.0-or-later | Not third-party: a link-time placeholder for `libethercat` used by tests/CI. |

## Local patches

- `libhv/CMakeLists.txt`: added `option(LIBHV_INSTALL ...)` (default `OFF`) so
  `cmake --install` of ecat_gateway does **not** install libhv headers,
  archives or CMake package files into the ecat_gateway tree (and so the
  configure step does not write into the install prefix). Headers are still
  copied into `libhv/include/hv` for the build.
- `siitool/`: 4 upstream fixes are applied relative to synapticon master — see
  `siitool/README.md`.

## Updating a vendored component

1. Replace the directory with the upstream release.
2. Re-apply local fixes (see the component's `README.md`, if any).
3. Rebuild and run `ctest`; check `LICENSE`/provenance notes stay accurate.
4. Update this table (version + notes).
