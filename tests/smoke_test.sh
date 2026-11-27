#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# End-to-end smoke test for a stub build (no EtherCAT master, no hardware):
#   - ecatd starts and serves the REST API
#   - /api/v1/master/status answers {"code":0,...} with the master stopped
#   - the Web UI is served
#   - starting the master fails gracefully (stub bus has no slaves)
#
# Usage: smoke_test.sh <path-to-ecatd>
set -eu

BIN="$1"
PORT=18080
TMP="$(mktemp -d)"
PID=""

cleanup() {
    if [ -n "$PID" ]; then
        kill "$PID" 2>/dev/null || true
        wait "$PID" 2>/dev/null || true
    fi
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

mkdir -p "$TMP/esi" "$TMP/webui"
printf '<html><body>ecat-gateway-webui-ok</body></html>\n' > "$TMP/webui/index.html"

cat > "$TMP/config.json" <<EOF
{
  "http": { "listen": "127.0.0.1", "port": $PORT, "threads": 1 },
  "websocket": { "enable": false },
  "esi": { "dir": "$TMP/esi" },
  "webui": { "dir": "$TMP/webui" },
  "rt": { "cpu": -1 },
  "log": { "level": 2, "file": "" }
}
EOF

"$BIN" --config "$TMP/config.json" > "$TMP/ecatd.log" 2>&1 &
PID=$!

# wait until the HTTP server accepts connections (max ~10 s)
i=0
while [ "$i" -lt 100 ]; do
    if curl -fsS "http://127.0.0.1:$PORT/api/v1/master/status" > "$TMP/status.json" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$PID" 2>/dev/null; then
        echo "FAIL: ecatd exited early"
        cat "$TMP/ecatd.log"
        exit 1
    fi
    i=$((i + 1))
    sleep 0.1
done

if [ "$i" -ge 100 ]; then
    echo "FAIL: ecatd did not become reachable"
    cat "$TMP/ecatd.log"
    exit 1
fi

grep -q '"code":0' "$TMP/status.json" || {
    echo "FAIL: /master/status did not return code 0"
    cat "$TMP/status.json"
    exit 1
}

curl -fsS "http://127.0.0.1:$PORT/" | grep -q 'ecat-gateway-webui-ok' || {
    echo "FAIL: Web UI not served"
    exit 1
}

RESPONSE="$(curl -fsS -X POST "http://127.0.0.1:$PORT/api/v1/master/start" -d '{}')"
case "$RESPONSE" in
    *'"code":0'*)
        echo "FAIL: start reported success without any EtherCAT slave"
        echo "$RESPONSE"
        exit 1
        ;;
esac

echo "smoke test passed"
