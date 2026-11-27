#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
"""Minimal ecat_gateway REST client and example.

Requires only the Python 3 standard library. See docs/device-integration.md for
the full API contract.

Usage:
    python3 examples/python/ecat_gateway_client.py http://192.168.1.10:8080
"""
import json
import sys
import urllib.request


class EcadClient:
    """Thin client for the ecat_gateway REST API (no WebSocket support)."""

    def __init__(self, base_url, timeout=20):
        self.base = base_url.rstrip("/") + "/api/v1"
        self.timeout = timeout

    def _call(self, method, path, body=None):
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(
            self.base + path,
            method=method,
            data=data,
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(req, timeout=self.timeout) as resp:
            return json.load(resp)

    def status(self):
        return self._call("GET", "/master/status")

    def start(self, mode="freerun", cycle_us=1000):
        return self._call(
            "POST", "/master/start", {"mode": mode, "cycle_us": cycle_us}
        )

    def stop(self):
        return self._call("POST", "/master/stop", {})

    def rescan(self):
        return self._call("POST", "/master/rescan", {})

    def estop(self):
        return self._call("POST", "/master/estop", {})

    def slaves(self):
        return self._call("GET", "/master/slaves")

    def pdo(self, position):
        """Latest TxPDO snapshot of one slave."""
        return self._call("GET", f"/pdo/{position}")

    def write_pdo(self, position, values):
        """Batch RxPDO write: [{"index": "0x7005", "subindex": 1, "type": "f32", "value": 1.0}, ...]"""
        return self._call("PUT", f"/pdo/{position}", {"values": values})


def main():
    base = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8080"
    client = EcadClient(base)

    status = client.status()
    print(f"state={status['data']['state']} mode={status['data']['mode']}")
    if status["data"]["state"] != "running":
        print("starting master ...", client.start()["code"])
        status = client.status()

    for slave in client.slaves()["data"]:
        print(
            f"S{slave['position']}: {slave['name']} "
            f"al_state={slave['al_state']} esi={slave.get('esi_file', '')}"
        )

    for entry in client.pdo(0)["data"]["tx"]:
        print(f"  {entry['index']}:{entry['subindex']} {entry['type']}={entry['value']}")


if __name__ == "__main__":
    main()
