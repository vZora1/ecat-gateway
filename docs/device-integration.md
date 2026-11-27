# Device Integration Guide

This document is the network contract for **devices and services** (not the
browser) that want to control the EtherCAT master or read/write process data.
Only HTTP/WebSocket + JSON is required — no EtherCAT, kernel or IgH knowledge.

The service listens on `http://<host>:8080` by default (config
`http.listen`/`http.port`), API prefix `/api/v1`.

---

## 1. Connection

| Item | Value |
|---|---|
| Base URL | `http://<host>:8080/api/v1` |
| Control | HTTP REST (JSON body), `GET/POST/PUT` |
| Realtime | WebSocket `ws://<host>:8080/api/v1/ws` |
| Response envelope | `{ "code": 0, "message": "ok", "data": { ... } }` |
| Authentication | none (open by default); restrict with `http.listen` or a reverse proxy |

`code == 0` means success; any other value is an error (see §8). The HTTP
status code is always `200`; the business result is in `code`.

---

## 2. Conventions

- **position** — slave position on the bus, starting at `0` (same ordering as
  `ethercat slaves`). Every slave-scoped endpoint uses it.
- **index** — hexadecimal string, e.g. `"0x7000"`.
- **subindex** — decimal number, e.g. `1`, `16` (i.e. `0x10` prints as `10`).
- **type** — `u8 | u16 | u32 | s8 | s16 | s32 | f32 | bool`.
- **type_locked** — the type is fixed by the matched ESI file (cannot be
  changed by the caller); `false` means the caller may pick the type.
- **raw** — raw unsigned value of byte-aligned 8/16/32-bit entries, so callers
  can reinterpret it as any type of the same size.
- **PDO direction** — `rx` = master → slave (write side); `tx` = slave → master
  (read side).

---

## 3. Typical control flow

```
1  GET  /master/status          query state (decide whether to start)
2  POST /master/start           open + scan + reach OP + start the RT loop
3  GET  /master/slaves          list slaves (position/name/OP/ESI)
4  GET  /master/slaves/{p}/pdo  PDO layout (names/bit lengths/types/locks)
5  WS   subscribe "pdo"         live TxPDO values (or poll GET /pdo/{p})
6  PUT  /pdo/{p}                batch RxPDO writes (atomic per cycle)
7  POST /master/stop            stop
```

---

## 4. REST reference

### 4.1 Master control

| Method | Path | Body | Description |
|---|---|---|---|
| GET | `/master/status` | — | Master status (state, mode, cycle, slaves, link, stats) |
| POST | `/master/start` | `{"mode":"freerun","cycle_us":1000}` | Open + scan + reach OP + run RT loop |
| POST | `/master/stop` | `{}` | Stop |
| POST | `/master/restart` | `{"mode":"freerun","cycle_us":1000}` | Stop + start |
| POST | `/master/rescan` | `{}` | Rescan the bus (slow, several seconds) |
| POST | `/master/mode` | `{"mode":"dc","dc_assign_activate":768,"sync0_shift_ns":0,"sync1_shift_ns":0}` | Switch FreeRun/DC (restarts) |
| POST | `/master/cycle` | `{"cycle_us":2000}` | Change cycle time (restarts) |
| POST | `/master/estop` | `{}` | Emergency stop: zero all RxPDO outputs, INIT all slaves, stop |
| GET | `/master/esi-compat` | — | `{"enable":bool,"scope":"product_code+serial"}` |
| POST | `/master/esi-compat` | `{"enable":true,"persist":true}` | Toggle ESI compatibility matching |

```bash
curl -X POST http://<host>:8080/api/v1/master/start \
     -H 'Content-Type: application/json' \
     -d '{"mode":"freerun","cycle_us":1000}'
# {"code":0,"message":"ok","data":{"mode":"freerun","cycle_us":1000,"slave_count":2,"op_count":2}}
```

`status` example:

```json
{
  "code": 0, "message": "ok",
  "data": {
    "state": "running", "mode": "freerun", "cycle_us": 1000,
    "slave_count": 2, "op_count": 2, "link_up": true, "uptime_s": 123,
    "slaves": [
      { "position": 0, "al_state": "op", "online": true },
      { "position": 1, "al_state": "op", "online": true }
    ],
    "stats": { "max_latency_us": 2, "max_exec_us": 100, "overrun_count": 0 }
  }
}
```

### 4.2 Slave information

| Method | Path | Description |
|---|---|---|
| GET | `/master/slaves` | List: position, alias, name, vendor/product/revision/serial/device_type, pdo_count, `esi_file`, `mismatch`, `esi_missing`, `al_state`, `online` |
| GET | `/master/slaves/{p}` | One slave: above plus Rx/Tx layout, warnings |
| GET | `/master/slaves/{p}/pdo` | PDO layout with names/types/locks + cached RxPDO values |
| POST | `/master/slaves/{p}/state` | Switch AL state: `{"state":"init\|preop\|safeop\|op"}` |

`slave_count`/`vendor_id` etc. are decimal; convert to hex to compare with the
`#x...` values in the ESI file. These come from the slave's CoE identity objects
(`0x1000`/`0x1008`/`0x1018`, read via SDO upload); ESI matching compares them
with the ESI dictionary defaults (0 = ignore that field).

Example (`/master/slaves` element):

```json
{ "position": 0, "alias": 0, "name": "MyDevice", "vendor_id": 12345,
  "product_code": 1000, "revision": 1, "serial": 7, "device_type": 500,
  "pdo_count": 42, "esi_file": "mydevice.xml", "mismatch": false,
  "esi_missing": false, "al_state": "op", "online": true }
```

### 4.3 PDO read (TxPDO, slave → master)

```bash
curl http://<host>:8080/api/v1/pdo/0
```

```json
{
  "code": 0, "message": "ok",
  "data": {
    "position": 0, "cycle": 123456, "timestamp_us": 2911301599,
    "tx": [
      { "index": "0x6005", "subindex": 1, "type": "f32", "value": 500.0, "raw": 1138805441 },
      { "index": "0x6000", "subindex": 5, "type": "bool", "value": 1.0, "raw": 0 }
    ]
  }
}
```

- Returns the **latest RT snapshot** (about one cycle old); no bus access.
- `value` is interpreted by the entry type; `raw` is the raw unsigned value for
  byte-aligned 8/16/32-bit entries.
- When `type_locked` is `false`, reinterpret `raw` as needed (e.g. read a `u32`
  as `f32`).

### 4.4 PDO write (RxPDO, master → slave, batched)

```bash
curl -X PUT http://<host>:8080/api/v1/pdo/0 \
     -H 'Content-Type: application/json' \
     -d '{"values":[
           {"index":"0x7005","subindex":1,"type":"f32","value":500.0},
           {"index":"0x7001","subindex":5,"type":"bool","value":true}
         ]}'
# {"code":0,"message":"ok","data":{"queued":2}}
```

- All values in one `PUT` take effect **atomically in the same RT cycle**.
- `type` is mandatory (the master only knows bit lengths). For ESI-locked
  entries use the ESI type; otherwise any same-width type is accepted.
- Unknown `index`/`subindex` → `code 1008`.
- Clear all RxPDO outputs of a slave: `POST /api/v1/pdo/{p}/clear` (next cycle).

### 4.5 ESI files

| Method | Path | Description |
|---|---|---|
| GET | `/master/esi` | List ESI file names in `esi.dir` |
| GET | `/master/esi/{file}` | Return one file's content (`{"file","content"}`) |
| POST | `/master/esi/upload?name=x.xml&pos=0` | Upload an ESI XML (raw XML body, ≤ 500 KB) |
| POST | `/master/esi/{file}/sii?device=0&dc=0&download=1` | Convert ESI → SII; JSON with base64 `data`, or binary when `download=1` |
| POST | `/master/slaves/{p}/esi-apply?file=x.xml` | Upload XML, convert and **write the slave EEPROM** (stops/restarts the master) |
| POST | `/master/slaves/{p}/eeprom-format?confirm=1` | **Destructive**: fill the slave EEPROM with `0xFF` (requires `confirm=1`) |

`esi-apply` and `eeprom-format` are privileged maintenance operations.

### 4.6 SII / EEPROM download

| Method | Path | Description |
|---|---|---|
| GET | `/master/slaves/{p}/sii` | Read the slave's full SII: `{size, words, categories:[{type,size_words}]}` |
| GET | `/master/slaves/{p}/sii?download=1` | Same as a binary download (`application/octet-stream`) |

### 4.7 Modular devices (ETG.5001.1)

| Method | Path | Description |
|---|---|---|
| GET | `/master/slaves/{p}/slots` | Slot definitions, module library, current configuration, `is_modular` |
| PUT | `/master/slaves/{p}/slots` | Apply a module list: `{"idents":["0x00020001","0x00020002"]}` (CoE `0xF030`), then rescan |

If the slave rejects the combination (does not reach OP), the gateway rolls
back to the previous configuration automatically and returns `code 1018` with
the slave's AL status code.

---

## 5. WebSocket

Endpoint: `ws://<host>:8080/api/v1/ws`

### Subscribe (client → server)

```json
{ "type": "subscribe", "streams": ["pdo", "status"], "interval_ms": 200 }
```

`streams`: `pdo` (TxPDO values), `status` (master/slave state). Default: both.

### Pushes (server → client)

```json
{ "type": "pdo", "data": {
    "cycle": 123456, "timestamp_us": 2911301599,
    "slaves": [
      { "position": 0, "tx": [ { "index": "0x6005", "subindex": 1, "type": "f32", "value": 500.0, "raw": 1138805441 } ] }
    ] } }

{ "type": "status", "data": { "state": "running", "slave_count": 2, "op_count": 2,
    "slaves": [ { "position": 0, "al_state": "op", "online": true } ] } }
```

- Push interval defaults to `interval_ms` (200 ms).
- Unplug/recovery is reflected through `online` / `link_up` in `status` frames.
- Reconnect and re-`subscribe` after a disconnect.

---

## 6. Client examples

### Python (control + polling)

```python
import json, time, urllib.request

BASE = "http://<host>:8080/api/v1"

def call(method, path, body=None):
    req = urllib.request.Request(BASE + path, method=method,
        data=json.dumps(body or {}).encode() if body is not None else None,
        headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.load(r)

r = call("POST", "/master/start", {"mode": "freerun", "cycle_us": 1000})
assert r["code"] == 0, r

for _ in range(50):
    st = call("GET", "/master/status")["data"]
    if st["state"] == "running" and st["op_count"] == st["slave_count"]:
        break
    time.sleep(0.5)

for v in call("GET", "/pdo/0")["data"]["tx"]:
    print(v["index"], v["subindex"], v["type"], v["value"])

call("PUT", "/pdo/0", {"values": [
    {"index": "0x7005", "subindex": 1, "type": "f32", "value": 500.0},
    {"index": "0x7001", "subindex": 5, "type": "bool", "value": True},
]})
```

### Python (WebSocket, requires `websocket-client`)

```python
import json, websocket

def on_message(ws, msg):
    m = json.loads(msg)
    if m["type"] == "pdo":
        for s in m["data"]["slaves"]:
            for v in s["tx"]:
                if v["type"] == "f32":
                    print(f"S{s['position']} {v['index']}:{v['subindex']} = {v['value']}")

ws = websocket.WebSocketApp("ws://<host>:8080/api/v1/ws",
                            on_message=on_message,
                            on_open=lambda ws: ws.send(json.dumps(
                                {"type": "subscribe", "streams": ["pdo"], "interval_ms": 200})))
ws.run_forever()
```

### curl cheat sheet

```bash
B=http://<host>:8080/api/v1
curl -s $B/master/status
curl -s -X POST $B/master/start   -H 'Content-Type: application/json' -d '{"mode":"freerun","cycle_us":1000}'
curl -s -X POST $B/master/stop    -H 'Content-Type: application/json' -d '{}'
curl -s -X POST $B/master/restart -H 'Content-Type: application/json' -d '{"mode":"freerun","cycle_us":1000}'
curl -s -X POST $B/master/rescan  -H 'Content-Type: application/json' -d '{}'
curl -s -X POST $B/master/estop   -H 'Content-Type: application/json' -d '{}'
curl -s $B/master/slaves
curl -s $B/master/slaves/0/pdo
curl -s $B/pdo/0
curl -s -X PUT $B/pdo/0 -H 'Content-Type: application/json' \
     -d '{"values":[{"index":"0x7005","subindex":1,"type":"f32","value":500.0}]}'
```

---

## 7. Behaviour notes

1. **Position stability** — positions usually survive rescan/restart (ring
   order), but inserting/removing slaves can shift them: re-fetch
   `/master/slaves` after start.
2. **Types** — the master only knows bit lengths; `PUT /pdo/{p}` requires the
   caller to name the type. Respect `type_locked` entries (use the ESI type).
3. **Write semantics** — `PUT` returns once the values are queued; they apply
   on the next RT cycle. Confirm with a subsequent `GET /pdo/{p}` (TxPDO
   readback).
4. **Timing** — `start` waits up to `ethercat.op_timeout_ms` (default 15 s) for
   OP; rescan can take longer. Give clients generous HTTP timeouts.
5. **Safety** — `estop` zeros all outputs; prefer it first when something goes
   wrong, then decide whether to `stop`.
6. **Concurrency** — multiple clients may connect; write commands are executed
   serially by the control thread (later writes override earlier ones).

---

## 8. Error codes

| code | Meaning |
|---|---|
| 0 | success |
| 1001 | invalid parameter (mode/cycle/type/body) |
| 1002 | master not running (operation requires running) |
| 1003 | master already running (operation requires stopped) |
| 1004 | cannot open master (no `/dev/EtherCAT<n>` or no slaves) |
| 1006 | activation failed / slaves did not reach OP |
| 1007 | slave position out of range or not found |
| 1008 | PDO not registered (index/subindex not in the registry) |
| 1010 | ESI/SII read failed (file missing, ioctl error) |
| 1012 | ESI → SII conversion failed |
| 1013 | SII write/verify failed |
| 1015 | SII read failed / EEPROM empty |
| 1016 | slave is held in PREOP because its ESI file is missing |
| 1017 | slave is not a modular device (no `<Slots>` in ESI) |
| 1018 | module combination rejected by the slave (rolled back) |
