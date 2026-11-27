# 设备集成指南 — 通过网络接口连接并控制 EtherCAT 主站

> 适用对象：**其它设备 / 上层服务**（非浏览器）。本文档只依赖 HTTP/WebSocket + JSON，
> 不要求任何 EtherCAT / 内核 / IgH 知识。所有示例均已在 T153 板端实测。
>
> 服务默认监听 `http://<板IP>:8080`，接口前缀 `/api/v1`。

---

## 1. 连接信息

| 项 | 值 |
|----|----|
| 地址 | `http://<板IP>:8080`（默认监听 `0.0.0.0`） |
| 控制命令 | HTTP REST（JSON），`POST/PUT/GET` |
| 实时数据推送 | WebSocket `ws://<板IP>:8080/api/v1/ws` |
| 应答格式 | 统一 `{ "code": 0, "message": "ok", "data": {...} }` |
| 认证 | 当前无认证（开放）；可改 `config.http.listen` 限制来源 |

> `code=0` 表示成功；非 0 见 §7 错误码表。HTTP 状态码一律为 200，业务结果看 `code` 字段。

---

## 2. 数据模型约定

- **position**：从站位置，`0` 起（与 `ethercat slaves` 的环形位置一致），所有从站相关接口都用它定位。
- **index**：十六进制字符串，如 `"0x7000"`。
- **subindex**：十进制数字，如 `1`、`16`（`0x10` 显示成 10）。
- **type**：`u8|u16|u32|s8|s16|s32|f32|bool`。
- **type_locked**：该条目类型已被 ESI 文件锁定（不可改），未匹配 ESI 时可由调用方指定类型。
- **raw**：8/16/32 位字节对齐条目的原始无符号值，便于调用方按目标类型重新解释。

**PDO 方向**：`rx` = 主站 → 从站（写）；`tx` = 从站 → 主站（读）。

---

## 3. 典型控制流程

```
① GET  /master/status          查询当前状态（决定是否已启动）
② POST /master/start           启动主站（等待从站进 OP）
③ GET  /master/slaves          获取从站列表（数量/名称/OP/ESI）
④ GET  /master/slaves/{p}/pdo  获取从站 PDO 布局（名称/位数/类型/锁定）
⑤ WS   订阅 pdo 流              实时读取 TxPDO 值（或 GET /pdo/{p} 轮询）
⑥ PUT  /pdo/{p}                统一下发 RxPDO 值
⑦ POST /master/stop            停止
```

---

## 4. REST 接口

### 4.1 主站控制

| 方法 | 路径 | 请求体 | 说明 |
|------|------|--------|------|
| GET | `/api/v1/master/status` | — | 主站状态 |
| POST | `/api/v1/master/start` | `{"mode":"freerun","cycle_us":1000}` | 启动（打开+扫描+进 OP+跑实时循环） |
| POST | `/api/v1/master/stop` | `{}` | 停止 |
| POST | `/api/v1/master/restart` | `{"mode":"freerun","cycle_us":1000}` | 重启 |
| POST | `/api/v1/master/rescan` | `{}` | 重新扫描总线（较慢，~数秒） |
| POST | `/api/v1/master/mode` | `{"mode":"dc","dc_assign_activate":768}` | 切换 FreeRun/DC（会重启） |
| POST | `/api/v1/master/cycle` | `{"cycle_us":2000}` | 改通信周期（会重启） |
| POST | `/api/v1/master/estop` | `{}` | 急停：下一周期清零所有输出 |

```bash
# 示例：启动主站，FreeRun、1ms 周期，等待进 OP
curl -X POST http://192.168.2.15:8080/api/v1/master/start \
     -H 'Content-Type: application/json' \
     -d '{"mode":"freerun","cycle_us":1000}'
# 应答: {"code":0,"message":"ok","data":{"mode":"freerun","cycle_us":1000,"slave_count":2,"op_count":2}}
```

### 4.2 查询

```bash
# 主站状态
curl http://192.168.2.15:8080/api/v1/master/status
# 从站列表 (含 esi_file: 匹配到的 ESI 文件名; alias: 从站别名地址, 十进制)
curl http://192.168.2.15:8080/api/v1/master/slaves
# 单个从站详情 (标识 + 别名 + Rx/Tx 布局)
curl http://192.168.2.15:8080/api/v1/master/slaves/0
curl http://192.168.2.15:8080/api/v1/master/slaves/0/pdo
```

`status` 应答示例：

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

`slaves` 应答示例（列表）：

```json
{ "code": 0, "data": [
  { "position": 0, "name": "RF PG", "vendor_id": 917768, "product_code": 0,
    "revision": 0, "serial": 0, "device_type": 131797899,
    "pdo_count": 275, "esi_file": "ethercat.xml", "al_state": "op", "online": true }
] }
```

> `vendor_id`/`product_code`/`serial`/`device_type` 是十进制数字，转十六进制后与
> ESI 文件中的 `#x` 值对应（`917768 = 0x00000E08`，`131797899 = 0x07DB138B`）。
> 这些字段来自从站 CoE 身份对象（`0x1000`/`0x1008`/`0x1018`，SDO 上传读取）；
> ESI 匹配即按这些参数与 ESI 字典默认值逐项比对（0 = 不参与判别）。

### 4.3 从站状态切换

```bash
curl -X POST http://192.168.2.15:8080/api/v1/master/slaves/0/state \
     -H 'Content-Type: application/json' -d '{"state":"op"}'
# state: init | preop | safeop | op
```

### 4.4 PDO 读取（TxPDO，从站 → 主站）

```bash
curl http://192.168.2.15:8080/api/v1/pdo/0
```

```json
{
  "code": 0, "message": "ok",
  "data": {
    "position": 0, "cycle": 123456, "timestamp_us": 2911301599,
    "tx": [
      { "index": "0x6005", "subindex": 1, "type": "f32", "value": 500.0, "raw": 1138805441 },
      { "index": "0x2000", "subindex": 3, "type": "u32", "value": 445813.0, "raw": 445813 },
      { "index": "0x6000", "subindex": 5, "type": "bool", "value": 1.0, "raw": 0 }
    ]
  }
}
```

- 返回**最新一帧快照**，不触发总线读写，延迟约一个通信周期。
- `value` 是后端按条目类型解释的值；`raw` 是原始无符号值（8/16/32 位字节对齐条目）。
- 若条目 `type_locked=false`（未匹配 ESI），调用方可自行按 `raw` 用所需类型重新解释。

### 4.5 PDO 写入（RxPDO，主站 → 从站，统一下发）

```bash
curl -X PUT http://192.168.2.15:8080/api/v1/pdo/0 \
     -H 'Content-Type: application/json' \
     -d '{"values":[
            {"index":"0x7005","subindex":1,"type":"f32","value":500.0},
            {"index":"0x7001","subindex":5,"type":"bool","value":true}
         ]}'
# 应答: {"code":0,"message":"ok","data":{"queued":2}}
```

- 一次 `PUT` 内的所有值在**同一实时周期**原子生效。
- **`type` 必填**：主站只知条目 bit 长度，类型由调用方指定（`u8/s8`、`u16/s16`、`u32/s32/f32`）。
  ESI 锁定的条目（`type_locked=true`）应按 ESI 类型写；未锁定可自选。
- 未注册的 index/subindex 返回 `code=1008`。
- `value`：`bool` 用 `true/false` 或 `1/0`；整型写整数；`f32` 写浮点。

### 4.6 ESI 文件

```bash
curl http://192.168.2.15:8080/api/v1/master/esi            # 列出 ESI 目录文件
curl http://192.168.2.15:8080/api/v1/master/esi/ethercat.xml  # 返回文件内容
```

---

## 5. WebSocket 推送（推荐用于实时监控）

端点：`ws://<板IP>:8080/api/v1/ws`

### 订阅（客户端 → 服务端）

```json
{ "type": "subscribe", "streams": ["pdo", "status"], "interval_ms": 200 }
```

`streams`：`pdo`（TxPDO 值）、`status`（主站/从站状态）。未订阅默认两者都推。

### 推送（服务端 → 客户端）

```json
// pdo 流 (每 interval_ms 一帧, 全部从站的 TxPDO)
{ "type": "pdo", "data": {
    "cycle": 123456, "timestamp_us": 2911301599,
    "slaves": [
      { "position": 0, "tx": [ { "index": "0x6005", "subindex": 1, "type": "f32", "value": 500.0, "raw": 1138805441 } ] },
      { "position": 1, "tx": [ ... ] }
    ] } }

// status 流
{ "type": "status", "data": { "state": "running", "slave_count": 2, "op_count": 2,
    "slaves": [ { "position": 0, "al_state": "op", "online": true } ], ... } }
```

- 订阅后按 `interval_ms`（默认 200ms）周期性推送；掉线/恢复（`online`、`link_up`）也会随 `status` 帧变化体现。
- 断线后请自动重连并重新 `subscribe`。

---

## 6. 客户端示例代码

### Python（控制命令 + 轮询读取）

```python
import json, time, urllib.request

BASE = "http://192.168.2.15:8080/api/v1"

def call(method, path, body=None):
    req = urllib.request.Request(BASE + path, method=method,
        data=json.dumps(body or {}).encode() if body is not None else None,
        headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.load(r)

# 1. 启动主站
r = call("POST", "/master/start", {"mode": "freerun", "cycle_us": 1000})
assert r["code"] == 0, r

# 2. 等 OP
for _ in range(50):
    st = call("GET", "/master/status")["data"]
    if st["state"] == "running" and st["op_count"] == st["slave_count"]:
        break
    time.sleep(0.5)

# 3. 读从站0全部 TxPDO
data = call("GET", "/pdo/0")["data"]
for v in data["tx"]:
    print(v["index"], v["subindex"], v["type"], v["value"])

# 4. 写从站0两个 RxPDO (同一周期生效)
call("PUT", "/pdo/0", {"values": [
    {"index": "0x7005", "subindex": 1, "type": "f32", "value": 500.0},
    {"index": "0x7001", "subindex": 5, "type": "bool", "value": True},
]})
```

### Python（WebSocket 实时订阅，需 `websocket-client` 库）

```python
import json, websocket

def on_message(ws, msg):
    m = json.loads(msg)
    if m["type"] == "pdo":
        for s in m["data"]["slaves"]:
            for v in s["tx"]:
                if v["type"] == "f32":
                    print(f"S{s['position']} {v['index']}:{v['subindex']} = {v['value']}")

ws = websocket.WebSocketApp("ws://192.168.2.15:8080/api/v1/ws",
                            on_message=on_message,
                            on_open=lambda ws: ws.send(
                                json.dumps({"type": "subscribe", "streams": ["pdo"], "interval_ms": 200})))
ws.run_forever()
```

### curl（控制类命令速查）

```bash
B=http://192.168.2.15:8080/api/v1
curl -s $B/master/status
curl -s -X POST $B/master/start     -H 'Content-Type: application/json' -d '{"mode":"freerun","cycle_us":1000}'
curl -s -X POST $B/master/stop      -H 'Content-Type: application/json' -d '{}'
curl -s -X POST $B/master/restart   -H 'Content-Type: application/json' -d '{"mode":"freerun","cycle_us":1000}'
curl -s -X POST $B/master/rescan    -H 'Content-Type: application/json' -d '{}'
curl -s -X POST $B/master/estop     -H 'Content-Type: application/json' -d '{}'
curl -s $B/master/slaves
curl -s $B/master/slaves/0/pdo
curl -s $B/pdo/0
curl -s -X PUT $B/pdo/0 -H 'Content-Type: application/json' \
     -d '{"values":[{"index":"0x7005","subindex":1,"type":"f32","value":500.0}]}'
```

---

## 7. 错误码

| code | 含义 |
|------|------|
| 0 | 成功 |
| 1001 | 参数非法（模式/周期越界/类型不匹配） |
| 1002 | 主站未启动（操作要求运行中） |
| 1003 | 主站已在运行（操作要求停止态） |
| 1004 | 请求/打开主站失败（无 `/dev/EtherCAT0` 或无从站） |
| 1005 | 无从站在线 |
| 1006 | 激活失败 / 从站未进 OP |
| 1007 | 从站 position 不存在 |
| 1008 | PDO 未注册（index/subindex 不在注册表） |
| 1010 | ESI/SII 读取失败 |

---

## 8. 注意事项

1. **position 稳定性**：重扫/重启后从站位置通常不变（按总线环形顺序），但拔插从站可能改变，
   建议启动后重新拉取 `/master/slaves`。
2. **类型语义**：主站只知道每个参数的 bit 长度；`PUT /pdo/{p}` 的 `type` 由调用方指定。
   若从站匹配到 ESI 文件（`esi_file` 非空、`type_locked=true`），请按 ESI 类型读写。
3. **写入时机**：`PUT` 返回 `queued` 即已进入待写队列，下一个实时周期生效；
   可用随后的 `GET /pdo/{p}`（TxPDO 回读）确认从站实际收到。
4. **周期与 OP 超时**：`start` 是同步操作，默认等待最多 15 秒进 OP（可配
   `ethercat.op_timeout_ms`）；重扫后因总线重新扫描可能较慢，客户端应加大超时。
5. **安全**：`estop` 会清零所有从站输出；异常时优先调用它，再决定是否 `stop`。
6. **并发**：多个设备可同时连接；写命令在主站命令队列串行执行（后写覆盖先写）。
