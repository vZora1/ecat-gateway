# ecat_gateway

[English](README.md) | 简体中文

基于 **IgH EtherCAT 主站**的**网络控制网关**：通过 **REST + WebSocket** 对外提供主站控制与
PDO 读写服务，并内置 Web 控制台（主站控制页 + 每从站一个子页）。

项目刻意做到**与具体板卡无关**：源码中没有板级代码、路径或 CPU 编号，移植所需的一切
（工具链、IgH 安装前缀、ESI 目录、RT 绑核、部署布局）都通过配置或环境变量提供，详见
[docs/porting.md](docs/porting.md)。

> 本项目已在运行 IgH 1.6.x 的 ARM 板卡上实测。它属于控制网络基础设施，默认无认证，
> 请勿暴露到不可信网络（见 [SECURITY.md](SECURITY.md)）。

## 功能

- **主站生命周期网络控制**：启动 / 停止 / 重启 / 重新扫描、FreeRun 与 DC 模式、
  可配置通信周期、急停。
- **Web 控制台**：主站控制页 + 每从站页面：TxPDO 实时值、带类型的 RxPDO 写入、
  从站状态切换、ESI 上传、SII 读取/烧写/格式化、模块化设备（Slot）配置。
- **类型安全的 PDO 访问**：ESI 按从站 CoE 身份（`0x1000/0x1008/0x1018`）匹配，提供参数
  名称、数据类型与 PDO 分组；另提供「`product_code + serial` 兼容模式」应对固件设备名
  与 ESI 不一致的现场。
- **安全护栏**：未匹配 ESI 的从站不配置 PDO、保持在 PREOP，避免用猜测的过程数据驱动
  从站；状态频繁变化的从站会被降级隔离；5 秒状态切换冷却避免风暴。
- **热插拔处理**：依据主站响应从站数与链路状态检测插拔，经防抖后自动重扫。
- **开发友好**：`-DECAT_IGH_STUB=ON` 可在无硬件、无 IgH 的机器上构建与测试；CTest
  单元测试 + 端到端 smoke 测试；CI 全量验证。

## 架构速览

```
┌────────────────────────────── Web / API 客户端 ───────────────────────────────┐
│  浏览器 (Web UI)          REST /api/v1/...          WebSocket /api/v1/ws      │
└───────────────┬───────────────────────┬───────────────────────┬───────────────┘
                │ libhv (HTTP/WS/静态)  │                       │
┌───────────────▼───────────────────────▼───────────────────────▼───────────────┐
│                          server/  (REST + WS hub)                              │
├───────────────────────────────────────────────────────────────────────────────┤
│  engine/   控制线程：生命周期命令、从站布局、ESI 匹配、待写 RxPDO；             │
│            RT 线程：receive → process → 发布快照 → queue → send；              │
│            无锁快照供读取                                                      │
├───────────────────────────────────────────────────────────────────────────────┤
│  ecat_master / ecat_rt / igh_ioctl ── IgH 用户态 API (ecrt) + ioctl            │
├───────────────────────────────────────────────────────────────────────────────┤
│  IgH EtherCAT 主站（内核模块） ── /dev/EtherCAT<n> ── 总线（ETH）              │
└───────────────────────────────────────────────────────────────────────────────┘
```

详细设计见 [docs/architecture.md](docs/architecture.md)，网络接口契约见
[docs/device-integration.md](docs/device-integration.md)。

## 依赖

| 项 | 说明 |
|---|---|
| 操作系统 | Linux（RT 线程使用 POSIX `SCHED_FIFO` / `mlockall` / CPU 亲和性） |
| EtherCAT 主站 | IgH EtherCAT 主站 1.6.x：内核模块 + 用户态 `libethercat`（`ecrt.h`、`lib/libethercat.so`）、`/dev/EtherCAT<n>` |
| 编译器 | C++17（GCC 11+ 或 Clang 14+） |
| 构建 | CMake >= 3.16 |
| 库 | libxml2、zlib（ESI XML 解析 / SII 生成） |

## 快速开始（无需硬件）

```bash
cmake -S . -B build/stub -DECAT_IGH_STUB=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/stub -j"$(nproc)"
ctest --test-dir build/stub --output-on-failure     # 单元测试 + smoke 测试

./build/stub/bin/ecatd --config config/ecat_gateway.json
# 浏览器打开 http://127.0.0.1:8080（状态为 stopped、空总线，符合预期）
```

stub 模式用链接期占位库替换 `libethercat`，完全不接触硬件；用于 API / Web UI 开发与 CI，
切勿部署到真实总线。

## 对接真实 IgH 主站构建

```bash
# 也可以用环境变量 IGH_ROOT
cmake -S . -B build/release -DIGH_ROOT=/opt/etherlab -DCMAKE_BUILD_TYPE=Release
cmake --build build/release -j"$(nproc)"

./build/release/bin/ecatd --help
./build/release/bin/ecatd --config config/ecat_gateway.json   # 在工程根目录执行
```

`IGH_ROOT` 需包含 `include/ecrt.h` 与 `lib/libethercat.so`。IgH 主站本身（内核模块、
网口绑定、`ethercat` 命令行）需另行安装并启动，本项目只消费它。

## 交叉编译与部署

传入你的 CMake toolchain 文件：

```bash
cmake -S . -B build/board \
      -DCMAKE_TOOLCHAIN_FILE=/path/to/your-board-toolchain.cmake \
      -DIGH_ROOT=/path/to/board/igh/prefix
cmake --build build/board -j"$(nproc)"

cmake --install build/board --prefix /opt/ecat_gateway
# /opt/ecat_gateway/{bin/ecatd,config/,webui/,systemd/}
```

程序按工作目录解析 `esi` / `webui` 相对路径，因此整个安装目录可以整体搬运。
`scripts/install.sh` 封装了安装步骤，`systemd/ecat_gateway.service` 用于开机启动。
项目原始部署所用的板级工具链、init 脚本与部署脚本作为**参考移植示例**保留在
[docs/porting/examples/](docs/porting/examples/)，移植前请先阅读
[docs/porting.md](docs/porting.md)。

## 配置

`config/ecat_gateway.json`（所有键均可省略，括号中为默认值）：

| 键 | 默认 | 含义 |
|---|---|---|
| `http.listen` / `http.port` | `0.0.0.0` / `8080` | API 与 Web UI 监听地址 |
| `http.threads` | `2` | libhv 工作线程数 |
| `websocket.enable` | `true` | 是否启用 `/api/v1/ws` |
| `websocket.default_interval_ms` | `200` | 默认推送间隔 |
| `ethercat.master_index` | `0` | IgH 主站编号 → `/dev/EtherCAT<n>` |
| `ethercat.default_mode` | `freerun` | `freerun` 或 `dc` |
| `ethercat.default_cycle_us` | `1000` | 启动时的通信周期（µs，50 … 1000000） |
| `ethercat.op_timeout_ms` | `15000` | 等待从站进入 OP 的超时 |
| `ethercat.auto_rescan` | `true` | 热插拔后是否防抖自动重扫 |
| `ethercat.rescan_debounce_ms` / `rescan_cooldown_ms` | `3000` / `10000` | 防重扫风暴参数 |
| `esi.dir` | `esi` | ESI 目录；相对路径按进程工作目录解析 |
| `esi.compat_mode` | `false` | 只按 `product_code + serial` 匹配 ESI |
| `rt.cpu` | `-1` | RT 线程绑核（生产建议配合内核 `isolcpus=`） |
| `webui.dir` | `webui` | Web UI 静态目录 |
| `log.file` / `log.level` | `""` / `2` | 日志文件（空 = stdout）、`0=err … 3=debug` |

`--config <path>` 指定其它配置文件；`ecatd --version` / `--help` 打印版本与帮助。

## RT 调优提示

- 用 `rt.cpu` 把 RT 线程绑定到隔离核，并在内核启动参数中设置 `isolcpus=<core>`
  及 nohz/rcu 隔离，可获得最佳抖动表现（Web UI 与 `/master/status` 可观察
  `latency` / `max_exec`）。
- `mlockall` 与 `SCHED_FIFO` 需要 `CAP_IPC_LOCK` + `CAP_SYS_NICE`（通常以 root 运行，
  或 systemd 单元设置 `LimitMEMLOCK=infinity`）。
- 网关**不负责**加载 IgH 模块或绑定网口；请先启动 IgH 主站（systemd、init 脚本或
  `ethercat` 命令）。
- 保持 `ethercat.master_index` 与目标 `/dev/EtherCAT<n>` 一致。

## 测试

```bash
cmake -S . -B build/stub -DECAT_IGH_STUB=ON
cmake --build build/stub -j"$(nproc)"
ctest --test-dir build/stub --output-on-failure
```

- `config_unit`：配置解析与持久化。
- `smoke`：在回环端口启动 `ecatd`，校验 `/master/status`、Web UI，以及空总线下
  `master/start` 的优雅失败。

## 目录结构

```
src/common/     配置、日志、小工具
src/engine/     主站封装、RT 循环、IgH ioctl、ESI 仓库、引擎
src/server/     REST 路由、WebSocket hub、JSON 编码
webui/          静态 Web 控制台（原生 JS，无需构建）
tests/          单元测试、smoke 测试、无硬件 libethercat stub
third_party/    libhv（BSD-3）、siitool（GPL-2.0-or-later）、ecrt.h（LGPL-2.1）
docs/           架构、移植、接口契约；zh/ 为中文文档
```

## 文档

- [docs/architecture.md](docs/architecture.md)：设计与线程模型。
- [docs/device-integration.md](docs/device-integration.md)：面向其它设备/服务的 REST/WS 契约。
- [docs/porting.md](docs/porting.md)：移植到你的板卡/主站，含参考示例。
- [docs/zh/](docs/zh/)：中文版设计文档与集成文档。
- [CHANGELOG.md](CHANGELOG.md)、[CONTRIBUTING.md](CONTRIBUTING.md)、[SECURITY.md](SECURITY.md)。

## 许可证

GPL-2.0-or-later，见 [LICENSE](LICENSE)。

第三方组件保留各自许可证：

- **libhv**（HTTP/WebSocket 运行时，内置）— BSD-3-Clause。
- **siitool**（ESI → SII 转换，内置）— GPL-2.0-or-later（源自 IgH 主站工具链），
  被链接进 `ecatd`，因此整个项目采用 GPL-2.0-or-later。
- **ecrt.h** / **libethercat**（IgH 用户态库）— LGPL-2.1；头文件随仓库提供以便编译，
  库由你安装的 IgH 提供。

版权所有 (C) 2026 ecat-gateway contributors。
