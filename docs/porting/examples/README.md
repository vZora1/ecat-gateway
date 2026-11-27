# Porting Examples (reference only)

These files are **examples from the project's original deployments**, kept to
show how a port is put together. They are not part of the build, not tested in
CI, and not supported targets. Copy what you need and adapt it.

| Path | What it shows |
|---|---|
| `t153/` | ARMv7 (`arm-linux-gnueabihf`) port of a Tronlong T153-class board: toolchain file and config. Private glibc/libstdc++ runtime via `patchelf` is described in [../porting.md](../../porting.md) §8. |
| `rk3576/` | AArch64 port against a Buildroot sysroot (Tronlong TL3576/RK3576-class board). |
| `deploy.sh` | Deploy a self-contained install tree over `ssh` using `tar` (works on boards without `sftp-server`). |
| `S99ecat_gateway.init` | SysV init script for boards without systemd. |

Read [../porting.md](../../porting.md) first; it explains what each piece is for.

A port consists of:

1. a CMake toolchain file (compiler, sysroot, `CMAKE_FIND_ROOT_PATH` modes),
2. `IGH_ROOT` pointing at a **target-architecture** IgH prefix,
3. a config file with the `esi`/`webui` dirs, `master_index` and `rt.cpu` your
   board uses,
4. a startup mechanism (systemd unit from `systemd/`, or a SysV script like
   `S99ecat_gateway.init`),
5. verification on the board (`ethercat slaves`, then the gateway REST API).
