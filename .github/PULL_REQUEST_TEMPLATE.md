<!-- SPDX-License-Identifier: GPL-2.0-or-later -->

## What

Short summary of the change.

## Why

Motivation, linked issue (`Closes #...`), field observations that triggered it.

## How

Implementation notes worth reviewing (threading, RT-path impact, ESI/PDO
semantics, ioctl use, config/API changes).

## Testing

- [ ] `cmake -S . -B build -DECAT_IGH_STUB=ON && cmake --build build && ctest --test-dir build`
- [ ] Built against a real IgH master (`IGH_ROOT=...`) — board/platform:
- [ ] Exercised with real slaves (if applicable) — describe:
- [ ] `CHANGELOG.md` updated for user-visible changes

## API / docs

- [ ] No API change
- [ ] API change documented in `docs/device-integration.md`
- [ ] Porting impact documented in `docs/porting.md`
