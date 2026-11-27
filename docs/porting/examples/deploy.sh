#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# REFERENCE EXAMPLE: deploy a self-contained install tree to a board over ssh.
#
#   ./deploy.sh <board-ip> [local-tree] [remote-dir] [--with-autostart]
#
# Uses tar over ssh instead of scp/rsync, because many minimal root filesystems
# have no sftp-server (scp then fails) and no rsync at all.
#
# The local tree is what `cmake --install` (or scripts/install.sh) produced and
# must contain bin/ecatd, config/, webui/ and ecat_gateway.sh.

set -eu

BOARD="${1:?usage: $0 <board-ip> [local-tree] [remote-dir] [--with-autostart]}"
LOCAL="${2:-/opt/ecat_gateway}"
REMOTE="${3:-/opt/ecat_gateway}"
AUTOSTART="${4:-}"

[ -x "$LOCAL/bin/ecatd" ] || { echo "no $LOCAL/bin/ecatd — install first" >&2; exit 1; }
[ -f "$LOCAL/ecat_gateway.sh" ] 2>/dev/null || true

echo "==> stopping running instance on $BOARD (if any)"
ssh "root@$BOARD" "pkill -TERM -x ecatd 2>/dev/null || true; sleep 1" || true

echo "==> copying tree to $BOARD:$REMOTE"
tar -C "$LOCAL" -cf - . | ssh "root@$BOARD" \
    "mkdir -p '$REMOTE' && tar -C '$REMOTE' -xf -"

if [ "$AUTOSTART" = "--with-autostart" ] && [ -f "$LOCAL/ecat_gateway.sh" ]; then
    echo "==> installing SysV init script /etc/init.d/S99ecat_gateway"
    ssh "root@$BOARD" \
        "cp '$REMOTE/ecat_gateway.sh' /etc/init.d/S99ecat_gateway && chmod 755 /etc/init.d/S99ecat_gateway"
fi

echo "==> done. start on the board with:"
echo "    $REMOTE/ecat_gateway.sh start"
echo "    (IgH master must already be running; check with: ethercat master)"
