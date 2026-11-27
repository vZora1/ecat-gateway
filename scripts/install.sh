#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# Install a built ecatd into a self-contained tree.
#
#   ./scripts/install.sh <build-dir> [prefix] [--systemd]
#
#   <build-dir>  CMake build directory containing bin/ecatd
#   [prefix]     install tree (default /opt/ecat_gateway)
#   --systemd    also install + enable the systemd unit (needs root)
#
# Result:
#   $PREFIX/bin/ecatd
#   $PREFIX/config/ecat_gateway.json   (existing file is preserved)
#   $PREFIX/webui/
#   $PREFIX/esi/                        (empty, ready for ESI files)
#   $PREFIX/systemd/ecat_gateway.service
#   $PREFIX/ecat_gateway.sh             (start|stop|restart|status)

set -eu

SRC_DIR=$(cd "$(dirname "$0")/.." && pwd)

BUILD="${1:?usage: $0 <build-dir> [prefix] [--systemd]}"
PREFIX="${2:-/opt/ecat_gateway}"
WITH_SYSTEMD=""
for arg in "$@"; do
    [ "$arg" = "--systemd" ] && WITH_SYSTEMD=1
done

BIN="$BUILD/bin/ecatd"
[ -x "$BIN" ] || { echo "missing $BIN — build first (cmake --build <dir>)" >&2; exit 1; }

echo "==> installing to $PREFIX"
mkdir -p "$PREFIX/bin" "$PREFIX/config" "$PREFIX/esi" "$PREFIX/systemd"
install -m 755 "$BIN" "$PREFIX/bin/ecatd"

if [ -f "$PREFIX/config/ecat_gateway.json" ]; then
    echo "    keeping existing $PREFIX/config/ecat_gateway.json"
else
    install -m 644 "$SRC_DIR/config/ecat_gateway.json" "$PREFIX/config/ecat_gateway.json"
fi

rm -rf "$PREFIX/webui"
cp -a "$SRC_DIR/webui" "$PREFIX/webui"

install -m 755 "$SRC_DIR/scripts/ecat_gateway.sh" "$PREFIX/ecat_gateway.sh"

sed "s|/opt/ecat_gateway|$PREFIX|g" "$SRC_DIR/systemd/ecat_gateway.service" \
    > "$PREFIX/systemd/ecat_gateway.service"

if [ -n "$WITH_SYSTEMD" ]; then
    if [ -d /etc/systemd/system ] && [ "$(id -u)" = "0" ]; then
        echo "==> installing systemd unit"
        cp "$PREFIX/systemd/ecat_gateway.service" /etc/systemd/system/ecat_gateway.service
        systemctl daemon-reload
        systemctl enable ecat_gateway.service
        echo "    start it with: systemctl start ecat_gateway"
    else
        echo "[WARN] --systemd needs root and a systemd host; unit left in $PREFIX/systemd/" >&2
    fi
fi

echo "==> done"
echo "    start:    $PREFIX/ecat_gateway.sh start"
echo "    config:   $PREFIX/config/ecat_gateway.json"
echo "    ESI dir:  $PREFIX/esi"
echo "    (start the IgH master first; verify with: ethercat master)"
