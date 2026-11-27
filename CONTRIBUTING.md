# Contributing

Thanks for your interest in improving ecat_gateway! This project is a
GPL-2.0-or-later EtherCAT master gateway and aims to stay portable across
Linux boards that run the IgH EtherCAT master.

By participating you agree to follow our
[Code of Conduct](CODE_OF_CONDUCT.md).

## Ways to contribute

- **Bug reports / field findings** — bus timing, firmware quirks, ESI corner
  cases and slave EEPROM oddities are welcome; they are the most valuable input
  for this project.
- **Ports** — new toolchains, boards, RT tuning recipes and porting notes.
- **Features** — API additions, Web UI improvements, tests and docs.
- **Translations / docs** — English is primary; Chinese docs live in
  `docs/zh/`.

## Development setup

### Build without hardware (recommended for first contact)

```bash
cmake -S . -B build/stub -DECAT_IGH_STUB=ON
cmake --build build/stub -j"$(nproc)"
ctest --test-dir build/stub --output-on-failure
```

This links a bundled stub of `libethercat`: the gateway starts, serves the API
and the Web UI, and reports an empty bus. Never deploy a stub build on a real
bus.

### Build against a real IgH master

```bash
cmake -S . -B build/release -DIGH_ROOT=/opt/etherlab
cmake --build build/release -j"$(nproc)"
```

Requirements: IgH EtherCAT master userspace library (`include/ecrt.h`,
`lib/libethercat.so`), libxml2, zlib, a C++17 compiler and CMake >= 3.16.

### Cross-compiling for a board

Provide a CMake toolchain file; see [docs/porting.md](docs/porting.md) and the
reference examples in `docs/porting/examples/` (ARMv7 and AArch64).

## Coding style

- C++17, 4-space indentation, `-Wall -Wextra` clean.
- Run `clang-format` (config in `.clang-format`); keep diffs focused.
- Keep the RT callback path free of allocation, locks and I/O.
- New first-party files start with an SPDX header:

  ```c
  /* SPDX-License-Identifier: GPL-2.0-or-later
   * Copyright (C) <year> ecat-gateway contributors
   */
  ```

- Comments and log messages: English for new code. Existing Chinese comments
  may stay; translate them when you touch the surrounding code.
- Do not vendor board-specific artifacts (prebuilt libraries, toolchains,
  proprietary firmwares, ESI files of customer devices) into the repository.

## Tests

- `config_unit` — configuration parsing/persistence.
- `smoke` — end-to-end HTTP + Web UI check on a stub build (registered for
  `-DECAT_IGH_STUB=ON` only).
- Add a test when you fix a bug that can be exercised without hardware; add a
  note in the PR when the reproduction requires a real bus.

## Pull requests

1. Open an issue first for non-trivial changes so the approach can be agreed.
2. One logical change per PR; include motivation and behaviour changes.
3. Update `CHANGELOG.md` (Unreleased section) for user-visible changes.
4. Update docs/API docs when the contract changes.
5. Make sure `ctest` passes and the build is warning-free.
6. Use [Conventional Commits](https://www.conventionalcommits.org/) style
   subjects (`feat:`, `fix:`, `docs:`, ...).

## Reporting security issues

Please do not open public issues for vulnerabilities; see [SECURITY.md](SECURITY.md).
