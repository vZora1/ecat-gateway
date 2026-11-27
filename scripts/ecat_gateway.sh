#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# ecat_gateway process manager: start | stop | restart | status
#
# Layout (a self-contained tree, see scripts/install.sh):
#   $BASE/bin/ecatd
#   $BASE/config/ecat_gateway.json
#   $BASE/webui/, $BASE/esi/
#
# Environment overrides:
#   ECAT_GATEWAY_HOME    install tree (default: this script's directory, else
#                        /opt/ecat_gateway)
#   ECAT_GATEWAY_CONFIG  config file (default: $BASE/config/ecat_gateway.json)
#   ECAT_GATEWAY_LOG     log file (default: /var/log/ecatd.log)
#
# This script only manages the ecatd process. The IgH EtherCAT master itself
# (kernel modules, interface binding, /dev/EtherCAT<n>) is started separately;
# starting/stopping the *bus* is done from the Web UI or the REST API.

set -eu

SELF_DIR=$(cd "$(dirname "$0")" && pwd)
if [ -x "$SELF_DIR/bin/ecatd" ]; then
    BASE=$SELF_DIR
else
    BASE=${ECAT_GATEWAY_HOME:-/opt/ecat_gateway}
fi
BIN="$BASE/bin/ecatd"
CONFIG="${ECAT_GATEWAY_CONFIG:-$BASE/config/ecat_gateway.json}"
LOG="${ECAT_GATEWAY_LOG:-/var/log/ecatd.log}"

is_running() {
    [ -n "$(pidof ecatd 2>/dev/null)" ]
}

start() {
    if is_running; then
        echo "ecatd is already running (pid $(pidof ecatd))"
        return 0
    fi
    [ -x "$BIN" ] || { echo "missing $BIN — install first" >&2; return 1; }
    [ -f "$CONFIG" ] || { echo "missing config $CONFIG" >&2; return 1; }

    mkdir -p "$(dirname "$LOG")" 2>/dev/null || true

    if [ ! -e /dev/EtherCAT0 ]; then
        echo "[WARN] /dev/EtherCAT0 not found — is the IgH master running?" >&2
    fi

    cd "$BASE" || exit 1
    setsid "$BIN" --config "$CONFIG" </dev/null >>"$LOG" 2>&1 &
    sleep 1
    if is_running; then
        echo "ecatd started (pid $(pidof ecatd)), log: $LOG"
    else
        echo "ecatd failed to start, see $LOG" >&2
        return 1
    fi
}

stop() {
    if ! is_running; then
        echo "ecatd is not running"
        return 0
    fi
    pkill -TERM -x ecatd 2>/dev/null || true
    i=0
    while is_running && [ "$i" -lt 50 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    if is_running; then
        echo "ecatd did not exit, sending KILL" >&2
        pkill -KILL -x ecatd 2>/dev/null || true
    fi
    echo "ecatd stopped"
}

status() {
    if is_running; then
        echo "ecatd is running (pid $(pidof ecatd))"
    else
        echo "ecatd is not running"
        return 1
    fi
}

case "${1:-}" in
    start)   start ;;
    stop)    stop ;;
    restart) stop; start ;;
    status)  status ;;
    *)
        echo "Usage: $0 {start|stop|restart|status}" >&2
        exit 1
        ;;
esac
