# EtherCAT Master 网络控制网关 — 详细软件设计

> 项目代号：**ecat_gateway**（可执行文件 `ecatd`）
> 目标：在部署了 IgH EtherCAT Master 的 **Tronlong T153 ARM32 开发板**上运行（用户明确只需板端），
> 通过可靠的网络接口向外界（其它设备 / 上层 Web 服务）提供主站控制与 PDO 数据读写能力。

---

## 1. 概述

### 1.1 背景与目标

`template/` 目录下是一套成熟的 IgH 主站测试框架（C++17），封装了：

- `EthercatMaster`（`ecat_master.hpp/.cpp`）：主站 RAII 生命周期 + PDO 自动发现（`setup_pdos_all`）。
- `rt_loop_run`（`ecat_rt.hpp/.cpp`）：SCHED_FIFO 实时循环（receive → process → callback → queue → send）。
- `rt_channel.hpp`：RT 线程 → 监控线程的无锁快照通道（SpScQueue + eventfd）。
- `CMakePresets.json` + `cmake/toolchain-t153.cmake` + `igh_arm/`：host 与 T153 交叉编译两套构建。

本工程在 `template` 的基础上，把「一次性跑测试的 CLI 程序」改造成「常驻的、可被网络远程控制的服务」，并保留其核心的实时性与 PDO 发现/读写能力。

### 1.2 需求分解

| 编号 | 需求 | 归属层 |
|------|------|--------|
| R1 | 主站启动 / 停止 / 重启 | 控制命令 |
| R2 | 重新扫描从站 | 控制命令 |
| R3 | 输出从站信息（标识、状态、PDO 布局） | 控制命令 + 查询 |
| R4 | 切换 FreeRun / DC 模式 | 控制命令 |
| R5 | 修改通信周期 | 控制命令 |
| R6 | 读取 ESI 文件（/ SII EEPROM 信息） | 控制命令 + 查询 |
| R7 | 从站 PDO 数据写入（RxPDO）与读取（TxPDO） | 数据服务 |
| R8 | 网络接口可继续向上开发 Web 服务 | 网络层（协议契约） |
| R9 | Web 主站控制界面 + 每从站一个子页面 | Web UI |
| R10 | RxPDO / TxPDO 分两列显示（含索引/名称/大小） | Web UI |
| R11 | 从站上传数据（TxPDO）定时自动刷新 | Web UI + 推送通道 |
| R12 | 下发数据（RxPDO）先输入、统一「发送」按钮下发 | Web UI + 批量写接口 |

### 1.3 术语

- **IgH**：Ingenieurgemeinschaft IgH 的 EtherCAT Master（开源 Linux 主站，`libethercat.so`）。
- **RxPDO / TxPDO**：沿用 template 的语义——RxPDO = 主站 → 从站（输出，SM2）；TxPDO = 从站 → 主站（输入，SM3）。
- **SII**：从站 EEPROM 中的 Slave Information Interface 数据（可理解为「从站内的 ESI」）。
- **ESI**：EtherCAT Slave Information XML 文件（厂商发布的从站描述文件）。
- **AL 状态**：EtherCAT 应用层状态机（INIT/ PREOP/ SAFEOP/ OP）。

---

## 2. 总体架构

### 2.1 分层

```
┌─────────────────────────────────────────────────────────────────────┐
│  Web UI (浏览器, 人)        其它设备 / 上层服务 (机器)                │
│  ─ 主站控制页                ─ HTTP REST + WebSocket (JSON)          │
│  ─ 每从站一个子页                 │                                   │
└──────────────┬────────────────────┼───────────────────────────────────┘
               │ 静态资源(可选同进程托管) │ REST/WS
               ▼                    ▼
┌─────────────────────────────────────────────────────────────────────┐
│                      ecatd (C++17 守护进程)                          │
│  ┌───────────────────────────────────────────────────────────────┐  │
│  │  网络服务层 (libhv 事件循环线程池 ×N)                          │  │
│  │   · REST 控制器 /api/v1/...                                    │  │
│  │   · WebSocket 控制器 /ws  (订阅推送: PDO/状态)                 │  │
│  │   · 静态资源托管 /webui/**                                     │  │
│  └──────────────┬────────────────────────────────────────────────┘  │
│                 │ 命令队列(生命周期/写入) + 原子快照(读取)          │
│  ┌──────────────▼────────────────────────────────────────────────┐  │
│  │  控制线程 (Engine::thread_main, SCHED_OTHER)                   │  │
│  │   · 唯一持有 EthercatMaster 生命周期 + 命令队列串行执行         │  │
│  │   · start 时创建 RT 线程; 名称/ESI 解析线程                     │  │
│  └──────────────┬────────────────────────────────────────────────┘  │
│  ┌──────────────▼────────────────────────────────────────────────┐  │
│  │  RT 线程 (SCHED_FIFO, 绑定隔离核 CPU3)                         │  │
│  │   · rt_loop_run 周期收发 (复用 template)                       │  │
│  │   · 每周期: 读 TxPDO → seqlock 快照; 应用待写 RxPDO            │  │
│  └──────────────┬────────────────────────────────────────────────┘  │
│                 │ libethercat.so (IgH C API, 复用 template 封装)   │
│                 ▼                                                   │
│         ec_master.ko + 网卡驱动 (内核)                              │
└─────────────────────────────────────────────────────────────────────┘
```

### 2.2 部署拓扑

> 目标只有 T153 开发板（用户明确：不需要 x86 本机运行）。

```
[浏览器/其它设备] ──HTTP/WS──> <t153_ip>:8080/ecatd ──libethercat(ARM)──> /dev/EtherCAT0
```

`ecatd` 永远与 IgH 主站同机部署（R1），网络层只负责把本机的主站能力暴露出去。

### 2.3 关键设计原则

1. **协议契约优先**：REST + WebSocket 的 JSON 数据模型是稳定契约（见 §6），HTTP 框架只是实现细节，换框架不影响上层 Web 服务。
2. **主站访问收敛到固定线程**：`EthercatMaster` 生命周期只在控制线程变更、周期数据只在 RT 线程读写，二者通过「停 RT → 改配置 → 起 RT」串行衔接，杜绝数据竞争。
3. **RT 实时性不降级**：实时循环内零 IO / 零锁 / 零堆分配，快照用无锁/原子方式交付网络层（延续 template 的设计）。
4. **命令与数据分流**：控制命令走「请求→排队→引擎执行→应答」；高频 TxPDO 走「引擎写快照 → 网络层原子读取/广播」，互不阻塞。

---

## 3. 技术选型

| 项 | 选型 | 说明 |
|----|------|------|
| 语言 | C++17 | 与 template 一致 |
| 构建 | CMake ≥ 3.16 + CMakePresets | CLion 直接打开即用；仅保留 T153 交叉编译 preset |
| EtherCAT | libethercat.so（IgH 1.5+） | 复用 `third_party/igh/`（ARM 库 + 头文件） |
| 网络框架 | **libhv 1.3.3** | C 库 + C++ 封装；HTTP 服务 + WebSocket 服务 + 静态文件托管 + 内置 JSON，单事件循环、无 OpenSSL 依赖、专为嵌入式/ARM 设计，本机已有源码 → 直接 vendor 进 `third_party/libhv` |
| JSON | libhv 内置 `hv::Json`（= nlohmann::json） | 随 libhv 一并 vendor，无额外依赖 |
| 配置 | 单个 JSON 文件 | 监听地址/端口、默认周期、ESI 目录、CPU 亲和、日志级别 |
| 交叉编译 | gcc-linaro-11.3.1 (arm-linux-gnueabihf) | 复用 template 的工具链自动发现 |

> **选型说明（面向开发板）**：目标只有 T153（ARM32 Cortex-A7）。在**无外网**、且需
> 「REST + WebSocket 推送 + 静态 Web 托管」的前提下，libhv 是最合适的选择——它
> 已在开发机本地存在（BSD 许可）、体积小、单事件循环、`WITH_OPENSSL=OFF` 即可零外部
> 依赖交叉编译（只依赖 pthread），且 `HttpServer`/`WebSocketServer`/静态文件/JSON
> 一站式满足 R8/R9/R11。Drogon 依赖树（trantor/jsoncpp/openssl）交叉编译成本高、
> 且无法联网拉取，故不采用。

---

## 4. 目录结构规划

```
ecat_gateway/
├── CMakeLists.txt                 # 顶层构建 (libhv + ecatd)
├── CMakePresets.json              # release-t153 / debug-t153
├── cmake/
│   └── toolchain-t153.cmake       # linaro 工具链自动发现 + third_party/igh
├── config/
│   └── ecat_gateway.json          # 运行配置
├── docs/
│   └── design.md                  # 本文档
├── src/
│   ├── main.cpp                   # 装配: 读配置 → 引擎 → libhv HTTP/WS → 阻塞
│   ├── common/
│   │   ├── config.hpp/.cpp        # 配置加载
│   │   ├── json_util.hpp          # 统一应答 {code,message,data}
│   │   └── log.hpp                # 轻量日志
│   ├── engine/
│   │   ├── ecat_master.hpp/.cpp   # 自 template 复用 (+ registry 枚举访问器)
│   │   ├── ecat_rt.hpp/.cpp       # 自 template 复用 (移除信号安装, 程序化停止)
│   │   ├── rt_channel.hpp         # 自 template 复用 (备用)
│   │   ├── snapshot.hpp           # 单写者 seqlock PDO 快照
│   │   ├── pdo_util.hpp/.cpp      # PdoType 工具 + 动态读写分派
│   │   ├── esi.hpp/.cpp           # ESI XML 名称/类型解析 + 文件列表/读取
│   │   ├── igh_ioctl.hpp/.cpp     # /dev/EtherCAT0 ioctl (重扫 / 从站状态)
│   │   ├── types.hpp              # 领域模型 (SlaveMeta/PdoMeta/Layout)
│   │   └── engine.hpp/.cpp        # 状态机 + 命令队列 + RT 回调
│   └── server/
│       ├── codec.hpp              # 领域模型 ↔ JSON
│       ├── http_api.hpp/.cpp      # REST 路由
│       └── ws_hub.hpp/.cpp        # WebSocket 订阅/广播
├── scripts/
│   ├── deploy_t153.sh              # 一键部署到板端 (bin/config/webui)
│   └── ecat_gateway.sh             # 板端管理脚本: start/stop/restart/status
├── systemd/
│   └── ecat_gateway.service        # 可选开机自启 unit
├── webui/                         # 前端 (libhv 静态托管)
│   ├── index.html
│   ├── css/app.css
│   └── js/
│       ├── api.js                 # REST/WS 客户端封装
│       └── app.js                 # 主站页 + 从站子页 (分组两列 + 类型下拉 + 名称轮询)
├── third_party/
│   ├── libhv/                     # libhv 1.3.3 源码 (vendor, WITH_OPENSSL=OFF)
│   └── igh/                       # ARM 版 IgH 头文件 + libethercat.so + ioctl.h
└── cmake-build-t153-release/      # 构建产物 (bin/ecatd)
```

---

## 5. 线程与并发模型

### 5.1 线程清单

| 线程 | 调度 | 职责 | 是否触碰 EthercatMaster |
|------|------|------|------------------------|
| **控制线程** (Engine::thread_main) | SCHED_OTHER | 唯一持有 `EthercatMaster`；串行处理命令队列 (start/stop/restart/rescan/mode/cycle/pdo_write/slave_state)；start 时创建 RT 线程 | ✅ 唯一写入生命周期 |
| **RT 线程** (start 时创建) | SCHED_FIFO（复用 rt_loop） | 跑 `rt_loop_run` 周期收发；每周期写快照 + 应用待写 RxPDO + 检查停止标志 | ✅ 周期读写 domain |
| **libhv 事件循环线程** × N | SCHED_OTHER | REST 请求处理、WebSocket 收发、静态资源 | ❌ 只读写快照/命令队列 |
| **广播线程** (WsHub) | SCHED_OTHER | 按订阅间隔读最新快照并 push 给 WS 客户端 | ❌ 只读快照 |

### 5.2 三个共享对象

1. **命令队列**（网络 → 控制线程）：`std::mutex + std::condition_variable` 包装的
   `deque<Command>`，每个 `Command` 携带 `std::promise<json>`；控制线程执行后 set_value，
   请求方 `future.get()` 阻塞等待。**写 PDO（RxPDO）也走命令队列**：控制线程解析条目并
   追加进待写缓冲，RT 线程下一周期 `try_lock` 后统一应用（保证批量写在同周期原子生效）。

2. **PDO 快照**（RT → 网络，只读）：RT 每周期把 TxPDO 值 + AL 状态打包进纯 POD
   `Snapshot`，用**单写者 seqlock**（`SnapshotStore`）发布；网络层 REST/WS 读「最新一帧」，
   读侧无锁、撞上写入仅微秒级自旋重试。

3. **待写缓冲区**：`std::mutex` + `std::vector<PdoWriteValue>`，控制线程 append，
   RT 线程 `try_lock` 后应用（拿不到锁就下周期再试，绝不阻塞 RT）。

### 5.3 生命周期命令的串行化

「停止 / 重启 / 重扫 / 切模式 / 改周期」都会改变主站配置，必须**先在引擎线程内停掉
当前 RT 循环 → 改配置 → 再重启 RT 循环**。因此所有控制命令统一进命令队列，由引擎线程
串行处理，天然避免「改配置与收发帧并发」。

```
Engine 线程主循环 (伪代码):
  loop:
    cmd = wait_command()
    switch cmd.type:
      START:   open → setup_pdos_all → activate → wait_op → spawn_rt_loop()
      STOP:    stop_rt_loop() → deactivate → release
      RESTART: STOP 逻辑 + START 逻辑
      RESCAN:  STOP → ioctl(MASTER_RESCAN) → START
      MODE:    STOP → (重设 mode + DC 配置) → START
      CYCLE:   STOP → 改 cycle_ns/(DC SYNC0) → START  或 DC 下在线改
      PDOWRITE: 存入待写缓冲 (RT 周期内应用)
      SDO_*:   ecrt_master_sdo_upload/download (非 RT, 阻塞可接受)
      SII/ESI: ioctl 读 SII / 读 ESI 文件并解析
```

---

## 6. 网络接口设计（稳定契约）

### 6.1 总体约定

- 传输：HTTP/1.1（可升级 HTTPS/WSS），`Content-Type: application/json`。
- 前缀：`/api/v1`。
- 统一应答封装：

```json
{ "code": 0, "message": "ok", "data": { ... } }
```

- `code` 非 0 表示失败，`message` 为人类可读错误；具体错误码见 §6.6。
- 从站定位统一用**环形位置 `position`**（即 IgH 的 slave position，与 template 的
  `ec_slave_info_t.position` 一致），不用数组下标（下标会因重扫/掉线变化）。

### 6.2 主站控制 REST

| 方法 | 路径 | 请求体 | 说明 |
|------|------|--------|------|
| GET | `/api/v1/master/status` | — | 主站状态（见 6.3.1） |
| POST | `/api/v1/master/start` | `{"mode":"freerun","cycle_us":1000}` | 启动（打开+扫描+激活+进 OP+跑 RT） |
| POST | `/api/v1/master/stop` | — | 停止（停 RT + 去激活 + 释放） |
| POST | `/api/v1/master/restart` | `{"mode":"freerun","cycle_us":1000}` | 停止后重新启动 |
| POST | `/api/v1/master/rescan` | — | 停 RT → 触发总线重扫 → 重新发现从站（R2） |
| POST | `/api/v1/master/mode` | `{"mode":"dc","dc_assign_activate":768,"sync0_shift_ns":0,"sync1_shift_ns":0}` | 切换 FreeRun/DC（R4） |
| POST | `/api/v1/master/cycle` | `{"cycle_us":2000}` | 修改通信周期（R5） |
| GET | `/api/v1/master/slaves` | — | 从站列表（R3，摘要） |
| GET | `/api/v1/master/slaves/{position}` | — | 单从站详情（含 PDO 布局） |
| GET | `/api/v1/master/slaves/{position}/pdo` | — | 单从站 PDO 布局（Rx/Tx 分组） |
| POST | `/api/v1/master/slaves/{position}/state` | `{"state":"op"}` | 请求 AL 状态切换（INIT/PREOP/SAFEOP/OP） |

### 6.3 数据模型

#### 6.3.1 MasterStatus

```json
{
  "state": "running",            // stopped|scanned|running
  "mode": "freerun",             // freerun|dc
  "cycle_us": 1000,
  "slave_count": 2,
  "link_up": true,
  "app_time_ns": 1234567890,
  "op_count": 2,
  "uptime_s": 120,
  "stats": { "max_latency_us": 15, "max_exec_us": 33, "overrun_count": 0 }
}
```

#### 6.3.2 SlaveInfo（摘要）

```json
{
  "position": 0,
  "alias": 12,                    // 从站别名地址 (十进制; 0 = 未设别名, 按环形位置寻址)
  "name": "Setpoint Slave",
  "vendor_id": 0x00000abc, "product_code": 0x00001234,
  "revision": 1, "serial": 0,
  "al_state": "op",               // init|preop|safeop|op (+ error_flag)
  "online": true,
  "pdo_count": 18,
  "esi_file": "vendor_abc_setpoint.xml"
}
```

> `alias` 取自从站 **ESC 寄存器 `0x0012`（Configured Station Alias）**，即硬件里
> 实际配置的别名地址（十进制展示）。**不要**用 `ecrt_master_get_slave()` 的
> `ec_slave_info_t.alias`：那个值来自 SII(EEPROM)，现场常见「别名只写进了 ESC
> 寄存器、EEPROM 里仍是 0」的情况，会显示成 0（`ethercat slaves` 显示 `0:0`
> 也是同一原因）。
>
> 读取时机：主站启动 / 重新扫描总线后，由控制线程在 **RT 循环稳定发报之后**
> 读一次（`Engine::refresh_slave_aliases()`）。必须等 RT 循环跑起来 ——
> `EC_IOCTL_SLAVE_REG_READ` 依赖应用侧 `ecrt_master_send` 发出数据报，提前调用
> 会永久阻塞在该 ioctl（D 状态，连 `kill -9` 都杀不掉）。寄存器读失败时回退用
> SII 里的 alias。

#### 6.3.3 PdoEntry（单条参数）

```json
{
  "index": "0x7005", "subindex": 1,
  "name": "Power Setpoint",        // 名称: ESI 优先, 其次 SDO 字典, 回退 0xXXXX:XX
  "type": "f32",                   // u8|u16|u32|s8|s16|s32|f32|bool (默认/ESI 推断)
  "type_locked": true,             // ESI 提供类型(或 1 位 bool) → 前端锁定不可改
  "bit_length": 32,                // 主站实际只知 bit 长度, 前端「位数」列显示此值
  "size_bytes": 4,
  "pdo_index": "0x1600",           // 所属 PDO
  "pdo_name": "System Settings",   // 所属 PDO 组名 (SII)
  "direction": "rx"                // rx=输出(主站→从站) tx=输入(从站→主站)
}
```

#### 6.3.4 SlavePdoLayout（R10：Rx/Tx 两列的数据来源）

```json
{
  "position": 0,
  "alias": 12,                    // 从站别名地址 (十进制, 同 6.3.2)
  "rx": [ {PdoEntry...}, ... ],   // 主站→从站 (SM2)
  "tx": [ {PdoEntry...}, ... ]    // 从站→主站 (SM3)
}
```

### 6.4 PDO 数据读写 REST（R7）

#### 读取（TxPDO，从站上传，R11 自动刷新的数据源）

```
GET /api/v1/pdo/{position}
```
```json
{
  "position": 0,
  "cycle": 123456, "timestamp_us": 123456789,
  "tx": [
    { "index":"0x6005", "subindex":1, "value": 500.0, "type":"f32", "raw": 1138805441 },
    { "index":"0x6002", "subindex":1, "value": true,  "type":"bool", "raw": 0 }
  ]
}
```

> `raw` 为 8/16/32 位字节对齐条目的原始无符号值，供前端在可切换类型时按
> u8/s8/u16/s16/u32/s32/f32 重新解释显示；类型被 ESI 锁定的条目直接显示 `value`。

> 该接口返回「最新一帧快照」，不触发总线读写，延迟 = 一个通信周期量级。

#### 写入（RxPDO，统一下发，R12）

```
PUT /api/v1/pdo/{position}
```
```json
{
  "position": 0,
  "values": [
    { "index":"0x7005", "subindex":1, "value": 500.0, "type":"f32" },
    { "index":"0x7001", "subindex":5, "value": true,  "type":"bool" }
  ]
}
```
应答：
```json
{ "code":0, "message":"ok", "data": { "queued": 2 } }
```

- 一次 `PUT` 内的 `values` 在**同一 RT 周期内**应用（即 Web 的「统一发送」语义）。
- `type` 必填（对应 `PdoType`），写入前按 `PdoEntry` 校验位宽，避免越界写坏 domain。
- 未注册的 index/subindex 返回明确的 `code=1008`。

### 6.5 WebSocket（R8 推送通道）

端点：`/api/v1/ws`

客户端 → 服务端（订阅）：
```json
{ "type":"subscribe", "streams":["pdo","status","events"], "interval_ms":200 }
```

服务端 → 客户端（推送，按订阅间隔或事件驱动）：
```json
// stream = pdo    (R11 自动刷新的实现基础)
{ "type":"pdo", "data": { "positions":[0,1], "tx":{ "0":[...], "1":[...] } } }
// stream = status
{ "type":"status", "data": { MasterStatus } }
// stream = events (从站掉线/上线、OP 变化、错误)
{ "type":"event", "data": { "kind":"slave_state_change", "position":0, "state":"op" } }
```

Web UI 用 `pdo` 流定时刷新 TxPDO 两列，用 `status` 流刷新主站状态条，用 `events` 流
弹出告警；其它设备可订阅同样流做机器消费。**REST 与 WS 共享同一份快照与同一份数据模型。**

### 6.6 错误码（摘要）

| code | 含义 |
|------|------|
| 0 | 成功 |
| 1001 | 参数非法（模式/周期越界/类型不匹配） |
| 1002 | 主站未启动（操作要求 RUNNING） |
| 1003 | 主站已在运行（操作要求 STOPPED） |
| 1004 | 请求主站失败 / 打开 `/dev/EtherCAT0` 失败 |
| 1005 | 无从站在线 |
| 1006 | 激活失败 / 从站未进 OP |
| 1007 | 从站不存在（position 无效） |
| 1008 | PDO 未注册（index/subindex 不在注册表） |
| 1009 | SDO 访问失败（带 abort code） |
| 1010 | ESI/SII 读取失败 |

### 6.7 其它设备的接入

「网络接口提供给其它设备控制」（R3/R8）：设备侧只需实现 HTTP client + JSON 编解码
（或 WS client），调用 §6.2/§6.4/§6.5 即可，无需任何 EtherCAT/内核知识。
**面向设备开发者的完整接入文档（连接、示例、Python/curl 代码、错误码）见
`docs/device_integration.md`**。

---

## 7. 主站控制命令 → IgH API 映射

以下映射基于 template 已实现的封装 + IgH 头文件 `ecrt.h` / `master/ioctl.h`。

### 7.1 启动（START）

```
EthercatMaster::open(mode)        → ecrt_request_master(0), ecrt_master_get_slave 扫描
setup_pdos_all(master)            → ecrt_master_get_sync_manager/get_pdo/get_pdo_entry
                                     + ecrt_slave_config_pdos + reg_pdo_entry
(若 DC) ecrt_slave_config_dc(...)
EthercatMaster::activate()        → ecrt_master_activate
EthercatMaster::wait_for_op(...)  → 驱动到 OP
rt_loop_run(...)                  → 周期 receive/process/queue/send
```

### 7.2 停止 / 重启（STOP / RESTART）

```
停止: rt_loop_stop() → ecrt_master_deactivate → ecrt_release_master
重启: 停止 + 启动 (可在新 mode/cycle 下)
```

### 7.3 重新扫描从站（RESCAN，R2）

IgH 库的实时 API 无 rescan，需走 master 设备 ioctl：

```
打开 /dev/EtherCAT0 (主站索引 0) → ioctl(fd, EC_IOCTL_MASTER_RESCAN)
```

- 需 `master/ioctl.h`（含 `EC_IOCTL_MASTER_RESCAN = 0x0a` 等定义），随工程 vendor 一份
  （模板的 `igh_arm/include/` 只含 `ecrt.h/ectty.h`，故把 `ioctl.h` 复制进 `src/engine/`
  或 `third_party/igh/`，与目标主站版本保持一致）。
- 重扫会清空已缓存从站信息，因此引擎执行序列为：**停 RT → 释放 master → rescan →
  重新 open/发现 → 重新激活**。

**热插拔自动处理（R2 扩展）**：

- RT 状态刷新（每 `kStatusInterval`=20 周期）通过 `ecrt_master()` 读 `slave_count/link_up`、
  `ecrt_master_state()` 读 `slaves_responding`（当前响应的从站数）。
- **断开从站**：`responding` 下降且链路仍 up → 仅把该从站标为 offline（菊花链+ebus
  供电下前端按「位置 < responding」判定在线），**不自动重扫**，不影响其它从站的 OP。
  前端保留该从站子页面但清空参数，提示用户手动点「重新扫描」。
- **接入/接回从站**：`responding` 回升或 `link_up` 翻转 → 延迟 `rescan_debounce_ms`
  (默认 3s，确保链路稳定) 后自动执行 `rescan`（停+扫+启，重建布局并加载新从站）；
  其余从站短暂重启后自动恢复 OP。两次自动重扫间隔下限 `rescan_cooldown_ms`（10s）
  防止抖动频繁重启。
- 控制线程每 500ms 超时检查 `check_auto_rescan()`（命令队列空闲时）。
- **关键点（SII 就绪等待）**：热插拔重扫时新从站可能刚上电，SII/EEPROM 尚未就绪
  （`ecrt_master_get_slave` 返回 vendor_id=0/product_code=0 且被标记 error），若立即
  创建 slave config 会因 vendor/product 不匹配而配不出 PDO，从站停在 PREOP 无法进
  OP。因此 `open()` 会等待每个从站 SII 就绪（vendor_id 非 0，轮询 200ms×最多 100
  次 = 最长 20s），就绪后再创建 config / 配置 PDO，确保新接入从站能进入 OP。
- 前端每 3s 轮询 `/api/v1/master/slaves`，按「数量+位置+名称+esi」指纹检测拓扑变化，
  变化时重建标签与子页面；在线/掉线翻转由 WS status 实时驱动。

### 7.4 切换 FreeRun / DC（R4）

- FreeRun：`open(Mode::FreeRun)`，不调用 `ecrt_slave_config_dc`。
- DC：`open(Mode::DC)` 后、`activate` 前调用 `ecrt_slave_config_dc(config, assign_activate,
  sync0_cycle, sync0_shift, sync1_shift)`；`assign_activate` 默认 `0x0300`（DC + SYNC0）。
- DC 三件套（`ecrt_master_application_time / sync_reference_clock / sync_slave_clocks`）
  已由 template 的 `rt_loop_run`/`wait_for_op` 每周期按序调用，本工程继承，无需重写。
- 模式切换属于「重配置」，走 RESTART 语义。

### 7.5 修改通信周期（R5）

- FreeRun：改 `cycle_ns` 后重跑 RT 循环即可。
- DC：需同时把新周期写入 `ecrt_slave_config_dc` 的 SYNC0 cycle，走「停 → 重配 DC → 激活」。
- 周期范围校验沿用 template：`[50µs, 1s]`，DC 模式建议 ≥ 500µs。

### 7.6 ESI / 参数名称与类型解析（R6 / R10）

**名称/类型来源（按优先级）**：

1. **ESI XML 文件**（首选，用户指定目录 `/ecat_apps/esi`）：
   - **匹配条件 = CoE 身份对象**（SDO 上传读取，`EC_IOCTL_SLAVE_SDO_UPLOAD`）：
     `0x1000` Device type、`0x1008` Device name、`0x1018:01-04`
     Vendor ID / Product Code / Revision Number / Serial number，
     与 ESI 字典中对应对象的 `<DefaultData>` 默认值逐项比对。
   - **容错规则**：数值字段双方非零才要求相等（0 = 该参数不参与判别）；
     设备名双方非空才要求相等（大小写不敏感、忽略首尾空白）。这样同
     vendor/product 的多台设备靠 `0x1008` 设备名 / `0x1000` 类型区分，
     串行号按设备逐一唯一、通常不参与判别（ESI 中默认 0）。
   - **SII 回退**：CoE 身份读取失败/从站未就绪时，用 SII 的
     vendor/product/revision/设备名匹配（保持原行为）。
   - 解析每个 `<Device>` 块（一个文件可含多个设备）：`<Type ProductCode/RevisionNo>`、
     设备名（块内首个 `<Name>`，缺省用字典 `0x1008` 默认）、字典 `0x1000` 默认
     （Device type）、`<RxPdo>/<TxPdo>` 内 `<Entry>` 的
     `<Index>`（`#x` 十六进制）/ `<SubIndex>`（**十进制**！）/ `<Name>` / `<DataType>` / `<BitLen>`。
   - ESI 提供的名称/类型直接用于显示，且 `type_locked=true` —— **前端锁定类型不可改**。
   - **CoE 身份解析为启动后异步线程**（重试 3 次/对象，消除 RT 启动瞬间邮箱竞争）：
     读取一次后按真实身份重建布局与 `tx_refs_`（`shared_ptr` 原子换新，RT 线程每周期
     拷贝一份，无锁安全）。
2. **SDO 字典**（仅当存在未匹配 ESI 的从站）：`EC_IOCTL_SLAVE_SDO`/`EC_IOCTL_SLAVE_SDO_ENTRY`
   迭代字典，按 `(index, subindex)` 取 `description` 作名称。**绕过内核 attach_pdo_names**：
   该函数在 SDO 字典抓取中断（个别 SDO 上传超时）后不会执行，导致 `ethercat pdo`
   条目名长期为空；本工程自行轮询字典（2s/次，最长 5 分钟，增量应用，重扫/重启
   用代际号令旧线程退出），只填充仍为回退名的条目（不覆盖 ESI 名称）。
3. **回退**：均无来源时显示 `0xXXXX:XX`（如 `0x7000:01`）。

**前端显示**：
- 「位数」列显示 bit 长度（主站只知 bit 数）；**无「大小」列**。
- 8/16/32 位条目在「值」后带类型下拉 `u8/s8`、`u16/s16`、`u32/s32/f32`；
  **ESI 锁定**（`type_locked`）的条目只显示类型文本，无下拉。
- 索引列 subindex 用 2 位大写十六进制（如 `0x3002:0A`，与 `ethercat pdo` 一致）。

接口：

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/v1/master/esi` | 列出 ESI 目录下文件清单 |
| GET | `/api/v1/master/esi/{file}` | 返回单个 ESI 文件内容 |
| GET | `/api/v1/master/slaves` | 从站列表（含 `esi_file` 字段：匹配到的文件名或空） |
| GET | `/api/v1/master/slaves/{p}/pdo` | 完整从站信息 + Rx/Tx 布局（含 `esi_file`/`type_locked`/`alias`） |

> 从站信息行显示 `ESI: ✓ ethercat.xml` 或 `ESI: 未找到`；
> 并显示 CoE 读取到的 `device_type`（0x1000）与 `serial`（0x1018:04）。
> **别名（alias）以十进制显示在 `position` 之前**：非 0 时高亮，为 0 时弱化
> （表示该从站未设别名、按环形位置寻址），鼠标悬停有说明。

### 7.7 PDO 读写（R7）

- 写 RxPDO：`EthercatMaster::pdo_write<PdoType>(slave, entry, value)`（模板化，复用）。
  引擎把 PUT 的 `{index,subindex,value,type}` 按 `registry_find` 解析成 `PdoEntry*`，
  在 RT 周期内应用；BOOL 自动按 `entry.bit_pos` 位寻址（template 已实现）。
- 读 TxPDO：`EthercatMaster::pdo_read<PdoType>(slave, entry)`（模板化，复用）。
  引擎在 RT 回调里读全部 TxPDO 打包进快照。
- SDO（可选，CoE 对象字典，非过程数据，用于参数/状态配置）：`ecrt_master_sdo_upload/
  download`（阻塞，仅引擎线程、非 RT 上下文调用）。

---

## 8. Web 前端设计

### 8.1 技术栈

- 纯静态 SPA（`webui/`），由 `ecatd` 静态托管（`GET /` → `index.html`），或部署到任意静态服务器。
- 前端通过 `js/api.js` 统一走 §6 的 REST/WS 契约，**不直接依赖后端实现**。
- 建议：原生 ES Modules + fetch + WebSocket；可选 Vue/React（无强制）。

### 8.2 页面结构

```
┌──────────────────────────────────────────────────────────────┐
│  顶部状态条: 主站状态 · 模式 · 周期 · 从站数 · OP 数 · 延迟    │
│  [启动] [停止] [重启] [重新扫描] [模式:FreeRun/DC] [周期:µs]   │  ← 主站控制
├──────────────────────────────────────────────────────────────┤
│  页签: [从站0:RF PG] [从站1:3K2PIN] ...                       │  ← 扫描到几个就几个
├──────────────────────────────────────────────────────────────┤
│  从站子页 (整页无滚动条, 仅两列各自滚动):                      │
│  ┌ 从站信息行: 名称/Vendor/Product/position/ESI状态 + [统一下发]┐
│  ┌ 状态切换: [INIT][PREOP][SAFEOP][OP] (当前状态高亮变绿)      │ │
│  ├───────────── RxPDO 列 ──────────┬── TxPDO 列 ─────────────┤ │
│  │  按 PDO 组 (0x1600/0x1700...)   │  按 PDO 组 (0x1A00...)   │ │
│  │  分小框显示, 框头 = 组索引+组名  │  分小框显示              │ │
│  │  表列: 索引(hex) 名称 位数 值    │  表列: 索引 名称 位数 值  │ │
│  │  值: 输入框 [+类型下拉/锁定标签] │  值: 显示值 [+类型下拉]   │ │
│  └─────────────────────────────────┴──────────────────────────┘ │
└──────────────────────────────────────────────────────────────┘
```

### 8.3 关键交互

- **布局**：`body{height:100vh;overflow:hidden;flex}` 顶部/页签/从站信息固定，
  Rx/Tx 两列 `grid 1fr 1fr` 平分横向、各自 `overflow-y:auto`（整页无滚动条）。
- **PDO 分组**：按 `pdo_index` 把每列条目分组成小框（`table-layout:fixed` + 统一列宽，
  保证各组同名列对齐），框头显示 `0x1600 · System Settings`。
- **类型选择**：8 位 `u8/s8`、16 位 `u16/s16`、32 位 `u32/s32/f32` 下拉；
  Tx 按所选类型用 `raw` 重解释显示，Rx 按所选类型解析并随「统一下发」写入；
  ESI 锁定的条目（`type_locked`）只显示类型文本、不可改。
- **TxPDO 自动刷新**（R11）：订阅 WS `pdo` 流（200ms），按 index/subindex 就地更新值。
- **RxPDO 统一下发**（R12）：在信息行点「统一下发」→ `PUT /pdo/{p}` 一次提交全部输入。
- **名称轮询**：主站 SDO 字典增量抓取较慢（重扫后可达 1~3 分钟），前端每 4s 拉一次布局
  就地补全名称单元格（不丢输入框内容），名称稳定后停止。
- **从站状态**：WS `status` 流更新四个状态按钮，当前 AL 状态按钮变绿。

---

## 9. 状态机与异常处理

### 9.1 引擎状态机

```
            start                activate/op        (运行中)
  STOPPED ──────────► SCANNED ────────────────► RUNNING
    ▲                    │  ▲                      │
    └──── stop ──────────┘  └──── restart/rescan ──┘
```

- 每个状态只允许合法命令，非法返回 `1002/1003`。
- 掉线/热插拔：RT 周期内 `ecrt_master_get_slave` 检测 `error_flag` 或 AL 回退，写入快照
  的 `online/state`，通过 `events` 流推送；不做自动重启（由上层/人决策）。

### 9.2 安全与可靠性

- **输出安全**：提供「急停/全部输出清零」命令（复用 template 的 `zero_rx_domain`），
  作为 `POST /api/v1/master/estop`，供异常时一键清零所有 RxPDO。
- **输入校验**：所有命令参数（mode/cycle_us/state/type/value）在进入引擎前严格校验，
  写 PDO 校验位宽与范围，越界直接拒绝。
- **权限**：默认监听 `0.0.0.0:8080`（对外可达，用户经 eth0 直连访问）；如需限制可改
  `http.listen`。预留 token/Basic Auth 配置项（一期可只做 IP 白名单）。
- **RT 保护**：延续 template —— RT 循环零 IO/锁/分配；写值只用模板化 POD 写；网络/日志
  全部在非 RT 线程。

---

## 10. 构建与部署（仅 T153）

### 10.1 CLion 开发

1. `File → Open` → 选择 `ecat_gateway/`。
2. CLion 识别 `CMakeLists.txt` 与 `CMakePresets.json`。
3. 选 `release-t153` 或 `debug-t153` preset（交叉编译）。
4. 运行/部署：产物 `cmake-build-t153-release/bin/ecatd` 拷到板端，
   以 root 运行（需 `mlockall/SCHED_FIFO` 与访问 `/dev/EtherCAT0`）。

### 10.2 交叉编译（T153）

```bash
cd ecat_gateway
cmake --preset release-t153
cmake --build cmake-build-t153-release -j$(nproc)
# 产物: cmake-build-t153-release/bin/ecatd  (ELF 32-bit ARM EABI5 hard-float)
```

- 工具链 `cmake/toolchain-t153.cmake` 自动发现 `template/toolchain/gcc-linaro-11.3.1`。
- IgH ARM 库随工程打包在 `third_party/igh/`（`libethercat.so` + `ecrt.h`）。
- libhv 以源码子目录方式一起交叉编译（`WITH_OPENSSL=OFF`，无外部二进制依赖）。
- 动态依赖仅 `libethercat.so.1 / libstdc++.so.6 / libm / libgcc_s / libc`（板端镜像同源 linaro 工具链，已具备）。

### 10.3 部署

- `scripts/deploy_t153.sh <t153_ip>` 一键部署：二进制 → `/usr/local/bin/ecatd`，
  配置 → `/etc/ecat_gateway/ecat_gateway.json`，webui → `/etc/ecat_gateway/webui/`。
- 板端管理脚本 `/ecat_apps/ecat_gateway.sh`：`start|stop|restart|status`（仅管理 ecatd 进程）。
- systemd unit（`systemd/ecat_gateway.service`）：`ExecStart=/usr/local/bin/ecatd --config
  /etc/ecat_gateway/ecat_gateway.json`，`After=ethercat.service`。
- ESI 文件放到板端 **`/ecat_apps/esi/`**（新增文件后点「重新扫描」或重启即生效）。
- 配置示例（`config/ecat_gateway.json`）：

```json
{
  "http": { "listen": "0.0.0.0", "port": 8080, "threads": 2 },
  "websocket": { "enable": true, "default_interval_ms": 200 },
  "ethercat": { "master_index": 0, "default_mode": "freerun", "default_cycle_us": 1000, "op_timeout_ms": 15000 },
  "esi": { "dir": "/ecat_apps/esi" },
  "rt": { "cpu": 3 },
  "webui": { "dir": "webui" },
  "log": { "level": 2, "file": "" }
}
```

---

## 11. 与 template 参考代码的复用关系

| template 文件 | 本工程用法 |
|---------------|-----------|
| `src/ecat_master.hpp/.cpp` | 复用；新增 `registry_count()/registry_at()` 枚举访问器；PDO 多字节读写改用 `memcpy`（避免 ARM 上 VFP `vldr/vstr` 因非对齐 offset 触发对齐异常 SIGBUS） |
| `src/ecat_rt.hpp/.cpp` | 复用；移除内部 SIGINT/SIGTERM 安装（改由 main 统一处理），保留 `rt_loop_stop()` 程序化停止 |
| `src/rt_channel.hpp` | 复制备用（命令队列改用 mutex+cv+promise） |
| `cmake/toolchain-t153.cmake` | 复制后改 `IGH_ROOT` 指向 `third_party/igh`、加 template 工具链候选路径 |
| `igh_arm/` | 复制到 `third_party/igh/`（libethercat.so + ecrt.h/ectty.h + ioctl.h） |
| `setup_pdos_all` | 复用为 PDO 发现核心，输出进 registry → `build_layout()` |

新增：`engine`（状态机/命令队列/快照/待写缓冲）、`server`（REST/WS/codec）、`esi`（ESI 解析）、
`igh_ioctl`（重扫/从站状态）、`webui`（前端）。

---

## 12. 实施状态

| 里程碑 | 内容 | 状态 |
|--------|------|------|
| M0 | 工程骨架 + 复用 master/rt/PDO 发现 | ✅ 完成 |
| M1 | 引擎状态机 + 命令队列 + seqlock 快照 + RxPDO 写缓冲 | ✅ 完成 |
| M2 | REST API + 统一应答/错误码 | ✅ 完成 |
| M3 | WebSocket 推送 + ESI 名称/类型解析 + SDO 字典补名 | ✅ 完成 |
| M4 | Web UI（分组两列 + 类型下拉 + 名称轮询 + ESI 状态） | ✅ 完成 |
| M5 | T153 交叉编译 | ✅ 通过（`bin/ecatd` ELF32 ARM EABI5） |
| M6 | 板端实机联调（启动/OP/PDO 读写/名称/ESI/类型锁定/RT 绑核） | ✅ 板端验证（2 从站 OP，275 条目全部按 ESI 命名锁定） |
| M7 | 部署脚本 + 板端管理脚本 + systemd | ✅ 完成 |

> 说明：SII EEPROM 原始读取（`EC_IOCTL_SLAVE_SII_READ`）与 SDO 读写为可选扩展；
> 从站 AL 状态切换与总线重扫走 `/dev/EtherCAT0` ioctl 已实现。

---

## 13. 风险与备选

| 风险 | 影响 | 缓解 |
|------|------|------|
| 参数无 ESI/SDO 名称来源 | 名称缺失 | 回退显示 `0xXXXX:XX`；ESI 拷入目录后重扫 |
| 内核 attach_pdo_names 在 SDO 字典抓取中断时不执行 | `ethercat pdo` 条目名长期为空 | 本工程自行轮询 SDO 字典补名（2s/次、最长 5 分钟、增量应用） |
| ESI `<SubIndex>` 用十进制、`<Index>` 用 `#x` 十六进制 | sub≥10 条目匹配失败 | 解析器 `parse_num` 按前缀/字母判定进制 |
| 同 vendor/product 的多设备 | ESI 误匹配 | 匹配条件加入设备名（大小写不敏感） |
| 重扫/切模式需中断通信 | 控制命令期间短暂停 | 明确「重配置=停+起」语义 |
| 多客户端并发写同一 PDO | 后写覆盖 | 命令队列串行应用，最后一个生效 |
| 板端 libstdc++/libgcc 版本 | 运行失败 | 板端镜像与 linaro 工具链同源，已含对应 .so |

---

## 14. 注意事项（板端实测经验）

1. **ARM 非对齐访问**：`pdo_read/pdo_write` 多字节读写必须用 `memcpy`，不能直接解引用
   （`EC_READ_U32` 等宏会被编译器合并成 VFP `vldr/vstr`，而 PDO offset 可非对齐 →
   ARM 上 SIGBUS 对齐异常，`dmesg` 报 `Alignment trap`）。
2. **EtherCAT 链路抖动**：板端实测偶发 `Working counter changed to 0/3`、
   `datagram TIMED OUT / SKIPPED` —— 会拖慢 SDO 字典抓取（名称解析变慢），建议检查
   网线/供电，并做网卡优化：`ethtool -K <网卡> rx off tx off sg off tso off gso off gro off lro off`。
3. **RT 绑核**：板端 `isolcpus=3`，RT 线程固定 `sched_setaffinity` 到 CPU3（隔离核），
   实测延迟 ~2µs、零 overrun；其它线程在 0-2 核。
4. **名称/类型规则**：匹配到 ESI 的从站按 ESI 显示且锁定类型、不再读从站；
   未匹配的从站由 SDO 字典补名（前端每 4s 轮询补全，最长 ~6 分钟）。
