# Security Policy

## Supported Versions

Only the latest release on the default branch is supported with security fixes.

## Reporting a Vulnerability

Please **do not** open a public issue for security problems.

Report privately through the repository host's private vulnerability reporting
channel (for example, GitHub "Security" → "Advisories" → "Report a
vulnerability"), or contact the maintainers listed in `CONTRIBUTING.md`.

Please include:

- affected version/commit,
- a minimal reproduction (configuration, request sequence, slave/ESI setup),
- impact assessment (what an attacker could achieve).

We will acknowledge the report as soon as possible and coordinate disclosure.

## Scope Notes

- The gateway exposes an **unauthenticated** HTTP/WebSocket API by default and
  is intended for trusted, isolated control networks. Do not expose it to the
  Internet. Bind it to an internal interface with `http.listen` and/or put it
  behind an authenticating reverse proxy.
- `POST /api/v1/master/slaves/{p}/esi-apply`, `.../eeprom-format` and the SII
  write paths **permanently modify slave EEPROM**. Treat them as privileged
  maintenance operations.
- The gateway must access `/dev/EtherCAT<n>` and use `SCHED_FIFO` / `mlockall`,
  so it normally runs as `root` or with equivalent capabilities. Keep the
  install tree writable only by administrators.
