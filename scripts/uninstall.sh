#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# Remove an installed ecat_gateway tree.
#
#   ./scripts/uninstall.sh [prefix] [--yes]
#
# Stops the running gateway (and the systemd unit, if present), then deletes
# the install tree. Without --yes it asks for confirmation first.

set -eu

PREFIX="${1:-/opt/ecat_gateway}"
CONFIRM=""
for arg in "$@"; do
    [ "$arg" = "--yes" ] && CONFIRM=1
done

if [ -x "$PREFIX/ecat_gateway.sh" ]; then
    "$PREFIX/ecat_gateway.sh" stop || true
fi

if [ -f /etc/systemd/system/ecat_gateway.service ]; then
    if [ "$(id -u)" = "0" ]; then
        systemctl disable --now ecat_gateway.service 2>/dev/null || true
        rm -f /etc/systemd/system/ecat_gateway.service
        systemctl daemon-reload || true
    else
        echo "[WARN] not root: systemd unit not removed" >&2
    fi
fi

if [ -z "$CONFIRM" ]; then
    printf "Delete %s? [y/N] " "$PREFIX"
    read -r answer
    case "$answer" in
        y|Y) ;;
        *) echo "aborted"; exit 1 ;;
    esac
fi

rm -rf "$PREFIX"
echo "removed $PREFIX"
