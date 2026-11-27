# SII 逆向解析：格式规范与 slave0.sii 实测

> 本文记录 **EtherCAT SII（Slave Information Interface）二进制格式的逆向结果**，
> 以及 `slave0.sii` 的完整解析。
>
> - 正向流程（本工程已有）：**ESI XML → SII**，实现见 `third_party/siitool/`（`esi.c` / `sii.c`）。
> - 反向流程（本文）：**SII 二进制 → 结构化信息**，工具为 `scripts/sii_decode.py`。
>
> 格式依据：与 `third_party/siitool/sii.c` 的 `parse_preamble` / `parse_stdconfig` /
> `parse_string_section` / `parse_pdo_section` / `parse_dclock_section` 等实现一致，
> 并用实际文件逐字节校验。

---

## 1. 工具

```bash
# 人类可读全量报告
python3 scripts/sii_decode.py <file.sii>

# 机器可读 JSON（键见第 7 节）
python3 scripts/sii_decode.py <file.sii> --json
```

脚本纯标准库、无外部依赖，可直接在开发机运行，也可拷到板端（板端有 python3）。

**为什么不直接用 `siitool -p`**：siitool 的打印模式存在一个缺陷——它把**整个 PDO
类别当成一个 PDO 的条目表**，遇到「一个类别内含多个 PDO」时会把后续 PDO 的头误读
成条目（见第 8 节）。`sii_decode.py` 按每个 PDO 头里的 `entries` 计数正确切分。

---

## 2. 总体布局

```
偏移        长度     内容
0x0000      16 B     Preamble（PDI 控制/配置、同步脉冲、别名、校验和）
0x0010      112 B    Standard Configuration（身份、邮箱、协议、EEPROM 大小、版本）
0x0080      ...      类别区（Category），顺序排列，直到文件结束
```

类别区由若干「类别」顺序组成，每类结构相同：

```
+0  u16  Category Type
+2  u16  Category Length（单位：字，数据字节数 = 2 × 该值）
+4  ...  数据（2 × 该值 字节）
```

### 类别类型码

| Type | 名称 | 说明 |
|------|------|------|
| `0x0A` | Strings | 字符串表（设备名/参数名等） |
| `0x1E` | General | 厂商/组/订货号、CoE 能力、物理端口等 |
| `0x28` | FMMU | FMMU 用途（输出/输入/邮箱状态） |
| `0x29` | SyncManager | SM 配置（地址/长度/控制/类型） |
| `0x32` | TxPDO | 输入过程数据（从站 → 主站） |
| `0x33` | RxPDO | 输出过程数据（主站 → 从站） |
| `0x3C` | DC | 分布式时钟（Distributed Clock） |
| `0x1F` | DataTypes | 自定义数据类型（本文件未出现） |

> 一个类别内**可以包含多个 PDO**（尤其 `0x32`/`0x33`），见第 4.6 节。

---

## 3. Preamble（0x00，16 字节）

| 偏移 | 类型 | 字段 | 说明 |
|------|------|------|------|
| `0x00` | u16 | PDI Control | 过程数据接口控制 |
| `0x02` | u16 | PDI Configuration | 过程数据接口配置 |
| `0x04` | u16 | Sync Impulse Length | 同步脉冲长度，**单位 10 ns**（值 ×10 = ns） |
| `0x06` | u16 | PDI Configuration 2 | |
| `0x08` | u16 | Configured Station Alias | 配置站别名（0 = 未配置，按环位寻址） |
| `0x0A` | 4 B | Reserved | |
| `0x0E` | u16 | Checksum | Preamble CRC（覆盖 0x00–0x0F，初值 0xFF，CRC-8） |

---

## 4. Standard Configuration（0x10，112 字节）

| 偏移 | 类型 | 字段 |
|------|------|------|
| `0x10` | u32 | Vendor ID |
| `0x14` | u32 | Product Code |
| `0x18` | u32 | Revision Number |
| `0x1C` | u32 | Serial Number |
| `0x20` | 8 B | Reserved |
| `0x28` | u16 | Bootstrap Mailbox Rx Offset |
| `0x2A` | u16 | Bootstrap Mailbox Rx Size |
| `0x2C` | u16 | Bootstrap Mailbox Tx Offset |
| `0x2E` | u16 | Bootstrap Mailbox Tx Size |
| `0x30` | u16 | Standard Mailbox Rx Offset |
| `0x32` | u16 | Standard Mailbox Rx Size |
| `0x34` | u16 | Standard Mailbox Tx Offset |
| `0x36` | u16 | Standard Mailbox Tx Size |
| `0x38` | u16 | Mailbox Protocols（位域） |
| `0x3A` | 66 B | Reserved |
| `0x7C` | u16 | EEPROM Size（**编码值**，见下） |
| `0x7E` | u16 | SII Version |

### EEPROM 大小编码

`eeprom_size` 字段不是字节数，而是**编码值**：

```
字节数 = (值 << 7) + 0x80        // 宏 EE_TO_BYTES(x)
值     = (字节数 - 0x80) >> 7    // 宏 BYTES_TO_EE(x)
```

例：字段值 `15` → `(15<<7)+0x80 = 2048` 字节。

### Mailbox 协议位域（0x38）

| 位 | 协议 |
|----|------|
| 0 | FoE |
| 1 | EoE |
| 2 | CoE |
| 3 | SoE |
| 4 | VoE |

---

## 5. 各类别字段

### 5.1 Strings（0x0A）

```
count (1 B)
重复 count 次: length (1 B) + text (length B)
```

字符串 **id 隐式递增，从 1 开始**（无显式 id 字段）。索引 0 表示「未设置」。

### 5.2 General（0x1E，32 字节）

| 偏移 | 字段 |
|------|------|
| 0 | Group Index（字符串索引） |
| 1 | Image Index |
| 2 | Order Index（订货号） |
| 3 | Name Index（设备名） |
| 4 | Reserved |
| 5 | CoE Details（位域，见下） |
| 6 | FoE Details |
| 7 | EoE Details |
| 8 | SoE Channels（保留） |
| 9 | DS402 Channels（保留） |
| 10 | SysMan Class（保留） |
| 11 | Flags（位域，见下） |
| 12–13 | CurrentOnEBus（i16，mA） |
| 14–15 | Reserved |
| 16–17 | Physical Ports（4 个 4 bit：Port0/1/2/3） |
| 18–19 | Physical Memory Address |
| 20–31 | Reserved（12 B） |

**CoE Details（偏移 5）**

| 位 | 含义 |
|----|------|
| 0 | Enable SDO |
| 1 | Enable SDO Info |
| 2 | Enable PDO Assign |
| 3 | Enable PDO Configuration |
| 4 | Enable Upload at Startup |
| 5 | Enable SDO complete access |

**Flags（偏移 11）**

| 位 | 含义 |
|----|------|
| 0 | Flag SafeOp |
| 1 | Flag notLRW |
| 2 | Flag MBox Data Link Layer |
| 3 | Flag Ident AL Status |
| 4 | Flag Ident Physical Memory |

**Physical Port（4 bit 取值）**：`0x0` 未使用、`0x1` MII、`0x2` 保留、`0x3` EBUS

### 5.3 FMMU（0x28）

每个字节描述一个 FMMU 的用途：

| 值 | 含义 |
|----|------|
| `0x00` / `0xFF` | 未使用 |
| `0x01` | 用于输出（Outputs） |
| `0x02` | 用于输入（Inputs） |
| `0x03` | 用于 SyncManager 邮箱状态（MBoxStat） |

### 5.4 SyncManager（0x29）

每条记录 8 字节：

| 偏移 | 类型 | 字段 |
|------|------|------|
| +0 | u16 | Physical Start Address |
| +2 | u16 | Length（**默认尺寸**） |
| +4 | u8 | Control Register |
| +5 | u8 | Status Register |
| +6 | u8 | Enable |
| +7 | u8 | SM Type（见下） |

**SM Type**：`0` 未用、`1` Mailbox Out、`2` Mailbox In、`3` Process Data Out、`4` Process Data In

> ⚠️ 这里的 Length 是 **SM 的默认/上电尺寸**，不一定等于 PDO 映射的实际字节数。
> 实际过程数据长度由 PDO 映射（0x1C12/0x1C13 与 0x1600/0x1A00 的条目）决定。

### 5.5 PDO 类别（0x32 TxPDO / 0x33 RxPDO）

**一个类别可包含多个 PDO，顺序排列**：

```
重复直到类别数据耗尽:
  PDO 头 (8 B):
    +0  u16  PDO Index
    +2  u8   条目数 N
    +3  u8   SyncManager
    +4  u8   Synchronization
    +5  u8   Name Index（字符串索引）
    +6  u16  Flags
  紧接 N 条条目 (每条 8 B):
    +0  u16  条目 Index
    +2  u8   SubIndex
    +3  u8   Name Index（字符串索引）
    +4  u8   Data Type（CoE 基本类型索引）
    +5  u8   Bit Length
    +6  u16  Flags
```

**位填充条目**：`Index == 0x0000 && SubIndex == 0x00 && NameIndex == 0` 时表示
对齐用的位填充（只占 `Bit Length` 位，不是真实参数）。

### 5.6 DC（0x3C，24 字节）

| 偏移 | 类型 | 字段 |
|------|------|------|
| 0 | u32 | Cycle Time 0 |
| 4 | u32 | Shift Time 0 |
| 8 | u32 | Shift Time 1 |
| 12 | u16 | Sync1 Cycle Factor |
| 14 | u16 | Assign Activate |
| 16 | u16 | Sync0 Cycle Factor |
| 18 | u8 | Name Index |
| 19 | u8 | Description Index |
| 20 | 4 B | Reserved |

### 5.7 数据类型码（条目 Data Type 字段）

指向 CoE 对象字典的基本数据类型（0x0001–0x003F 中的常用项）：

| 码 | 类型 | 典型位宽 |
|----|------|---------|
| `0x01` | BOOLEAN | 1 |
| `0x02` | INTEGER8 | 8 |
| `0x03` | INTEGER16 | 16 |
| `0x04` | INTEGER32 | 32 |
| `0x05` | UNSIGNED8 | 8 |
| `0x06` | UNSIGNED16 | 16 |
| `0x07` | UNSIGNED32 | 32 |
| `0x08` | REAL32 | 32 |
| `0x09` | VISIBLE_STRING | — |

---

## 6. `/home/czy/Desktop/slave0.sii` 实测解析

文件 1560 字节，类别区从 `0x80` 起，覆盖到 `0x616`（末尾 2 字节填充）。

### 6.1 类别分布

| 偏移 | 类型 | 名称 | 大小 |
|------|------|------|------|
| `0x0080` | `0x0A` | Strings | 926 B |
| `0x0422` | `0x1E` | General | 32 B |
| `0x0446` | `0x28` | FMMU | 4 B |
| `0x044E` | `0x29` | SyncManager | 32 B |
| `0x0472` | `0x32` | TxPDO | 336 B（**含 2 个 PDO**） |
| `0x05C6` | `0x33` | RxPDO | 48 B |
| `0x05FA` | `0x3C` | DC | 24 B |

### 6.2 Preamble / 身份

| 字段 | 值 |
|------|-----|
| PDI Control | `0x0E89` |
| PDI Configuration | `0xCC80` |
| Sync Impulse Length | 50000 ns |
| PDI Configuration 2 | `0x0000` |
| Configured Station Alias | `0x0000`（未配置，按环位寻址） |
| Checksum | `0x008A` |
| **Vendor ID** | `0x00000CD5`（3285） |
| **Product Code** | `0x00001000`（4096） |
| **Revision** | `0x00000004` |
| **Serial** | `0x00000000` |
| EEPROM Size | 2048 字节（字段 15） |
| SII Version | 1 |

### 6.3 邮箱与协议

| 项 | 值 |
|----|-----|
| Bootstrap Mailbox | 未配置（偏移 0 / 大小 0） |
| Standard Mailbox Rx | `0x1000` / 128 字节 |
| Standard Mailbox Tx | `0x1080` / 128 字节 |
| 支持协议 | **CoE**（SDO） |

### 6.4 General

| 项 | 值 |
|----|-----|
| 设备名 | **Central** |
| 组 | Central |
| 订货号 | Central |
| 图像 | 未设置 |
| CoE: SDO / SDO Info | 是 / 是 |
| CoE: PDO Assign / PDO Config | **否 / 否** |
| CoE: Upload at Startup | 否 |
| CoE: SDO complete access | 是 |
| FoE / EoE | 未启用 |
| Flags | MBox Data Link Layer = 是，其余否 |
| CurrentOnEBus | 0 mA |
| 物理端口 | Port0=MII，Port1=MII，Port2/3=未使用 |
| Physical Memory Address | `0x0000` |

### 6.5 SyncManager / FMMU

| SM | 地址 | 长度 | Control | 类型 |
|----|------|------|---------|------|
| SM0 | `0x1000` | 128 | `0x26` | Mailbox Out |
| SM1 | `0x1080` | 128 | `0x22` | Mailbox In |
| SM2 | `0x1100` | 2 | `0x64` | Process Data Out |
| SM3 | `0x1400` | 6 | `0x20` | Process Data In |

| FMMU | 用途 |
|------|------|
| FMMU0 | Outputs |
| FMMU1 | Inputs |
| FMMU2 | SyncM mailbox status（MBoxStat） |
| FMMU3 | 未使用（原始值 `0xFF`） |

### 6.6 PDO 映射

#### RxPDO `0x1600` "RF Default Ouputs"（SM2，5 条，48 bit = 6 字节）

| 索引 | 名称 | 类型码 | 位宽 |
|------|------|--------|------|
| `0x7000:01` | RF ON Request | `0x01` BOOLEAN | 1 |
| `0x7000:02` | Error Reset | `0x01` BOOLEAN | 1 |
| — | *位填充* | — | 6 |
| `0x7004:01` | Regulation/Control Mode | `0x05` UNSIGNED8 | 8 |
| `0x7005:01` | Setpoint | `0x08` REAL32 | 32 |

#### TxPDO `0x1A00` "RF Default Inputs"（SM3，15 条，152 bit = 19 字节）

| 索引 | 名称 | 类型码 | 位宽 |
|------|------|--------|------|
| `0x6000:01` | RF ON Indicatin | `0x01` | 1 |
| `0x6000:02` | RF ON Requested Indicatin | `0x01` | 1 |
| `0x6000:03` | ECAT is Not Active Control | `0x01` | 1 |
| `0x6000:04` | Control Value Out Of Range | `0x01` | 1 |
| `0x6000:05` | Error present | `0x01` | 1 |
| `0x6000:06` | Warning present | `0x01` | 1 |
| `0x6000:07` | Setpoint Not Reach | `0x01` | 1 |
| `0x6002:01` | Interlock Open | `0x01` | 1 |
| `0x6002:02` | OverTemp Error | `0x01` | 1 |
| — | *位填充* | — | 7 |
| `0x6004:01` | Regulation/Control Mode Display | `0x05` | 8 |
| `0x6005:01` | Actual Setpoint | `0x08` REAL32 | 32 |
| `0x6006:01` | Actual Forward Power | `0x08` REAL32 | 32 |
| `0x6006:02` | Actual Reflected Power | `0x08` REAL32 | 32 |
| `0x6006:03` | Actual Delivered Power | `0x08` REAL32 | 32 |

#### TxPDO `0x1A01` "User Inputs"（SM3，25 条，552 bit = 69 字节）

| 索引 | 名称 | 类型码 | 位宽 |
|------|------|--------|------|
| `0xF384:01` | Active Manufacturer Error Details | `0x07` UNSIGNED32 | 32 |
| `0x6002:05` | Water Leak Error | `0x01` | 1 |
| `0x6002:03` | Cooling/Fan Error | `0x01` | 1 |
| `0x6002:04` | AC line Error | `0x01` | 1 |
| `0x3000:01` | System Ready | `0x01` | 1 |
| `0x3000:02` | AC OK | `0x01` | 1 |
| `0x3000:03` | Plasma OK | `0x01` | 1 |
| `0x6002:06` | OverLoad Error | `0x01` | 1 |
| `0x6002:08` | Systemic Interaction Error | `0x01` | 1 |
| `0x300C:01` | Frequency Command | `0x08` REAL32 | 32 |
| `0x300C:02` | Plasma Resistance | `0x08` REAL32 | 32 |
| `0x300C:03` | Avg Ignition Vloop | `0x08` REAL32 | 32 |
| `0x300C:04` | Report Total Failed Ignitions | `0x07` UNSIGNED32 | 32 |
| `0x300C:05` | Report Total Ignitions Cmds | `0x07` UNSIGNED32 | 32 |
| `0x300C:06` | Report Ignition Time | `0x08` REAL32 | 32 |
| `0x300C:07` | Report Average Ignition Time | `0x08` REAL32 | 32 |
| `0x9004:01` | Report Total RF ON time | `0x07` | 32 |
| `0x9004:02` | Report Total Energy | `0x07` | 32 |
| `0x9004:03` | Report RF ON Event | `0x07` | 32 |
| `0x9004:04` | Report OverTemp Event | `0x07` | 32 |
| `0x9004:05` | Report AC ON Event | `0x07` | 32 |
| `0x9004:06` | Report Error Event | `0x07` | 32 |
| `0x9003:01` | Report FET Temp | `0x07` | 32 |
| `0x9003:02` | Report Ferrite Temp | `0x07` | 32 |
| `0x9003:03` | Report PlasmaBlk Temp | `0x07` | 32 |

### 6.7 DC

| 字段 | 值 |
|------|-----|
| Cycle Time 0 | 0 |
| Shift Time 0 / 1 | 0 / 0 |
| Sync0 / Sync1 Cycle Factor | 1 / 1 |
| Assign Activate | `0x0000`（DC 未启用） |
| Name / Description | Synchron / SM-Synchron |

### 6.8 字符串表（49 条）

| id | 字符串 | id | 字符串 |
|----|--------|----|--------|
| 1 | Central | 26 | Plasma OK |
| 2 | Synchron | 27 | OverLoad Error |
| 3 | SM-Synchron | 28 | Systemic Interaction Error |
| 4 | RF Default Inputs | 29 | Frequency Command |
| 5 | RF ON Indicatin | 30 | Plasma Resistance |
| 6 | RF ON Requested Indicatin | 31 | Avg Ignition Vloop |
| 7 | ECAT is Not Active Control | 32 | Report Total Failed Ignitions |
| 8 | Control Value Out Of Range | 33 | Report Total Ignitions Cmds |
| 9 | Error present | 34 | Report Ignition Time |
| 10 | Warning present | 35 | Report Average Ignition Time |
| 11 | Setpoint Not Reach | 36 | Report Total RF ON time |
| 12 | Interlock Open | 37 | Report Total Energy |
| 13 | OverTemp Error | 38 | Report RF ON Event |
| 14 | Regulation/Control Mode Display | 39 | Report OverTemp Event |
| 15 | Actual Setpoint | 40 | Report AC ON Event |
| 16 | Actual Forward Power | 41 | Report Error Event |
| 17 | Actual Reflected Power | 42 | Report FET Temp |
| 18 | Actual Delivered Power | 43 | Report Ferrite Temp |
| 19 | User Inputs | 44 | Report PlasmaBlk Temp |
| 20 | Active Manufacturer Error Details | 45 | RF Default Ouputs |
| 21 | Water Leak Error | 46 | RF ON Request |
| 22 | Cooling/Fan Error | 47 | Error Reset |
| 23 | AC line Error | 48 | Regulation/Control Mode |
| 24 | System Ready | 49 | Setpoint |
| 25 | AC OK | | |

> 注意 SII 原文如此：`RF ON Indicatin`（少个 g）、`RF Default Ouputs`（少个 t）——
> 这是 ESI 源文件里的拼写，不是解析错误。

### 6.9 过程数据大小

| PDO | 条目 | 位宽合计 | 字节 |
|-----|------|---------|------|
| RxPDO `0x1600` | 5（含 1 条填充） | 48 bit | 6 |
| TxPDO `0x1A00` | 15（含 1 条填充） | 152 bit | 19 |
| TxPDO `0x1A01` | 25 | 552 bit | 69 |

> SII 里 SyncManager 的 Length（SM2=2、SM3=6）是**默认尺寸**，与上面按映射算出的
> 实际字节数不一致属正常现象（该从站 `Enable PDO Assign/Config = no`，PDO 分配由
> 固件决定，以 CoE（0x1C12/0x1C13）为准）。

---

## 7. JSON 输出结构

```jsonc
{
  "file": "...", "size": 1560,
  "preamble": { "pdi_control", "pdi_config", "sync_impulse_ns",
                "pdi_config2", "configured_station_alias", "checksum" },
  "config":   { "vendor_id", "product_code", "revision", "serial",
                "bootstrap_mbox": {...}, "standard_mbox": {...},
                "mailbox_protocols": {...}, "eeprom_size_bytes", "sii_version" },
  "category_offsets": [ { "offset", "type", "name", "size" }, ... ],
  "strings": { "1": "Central", ... },
  "general": { "name", "group", "image", "order", "coe": {...}, "flags": {...},
               "current_on_ebus_ma", "physical_ports", "physical_memory_address" },
  "fmmu": [ { "fmmu", "usage", "raw" }, ... ],
  "sync_managers": [ { "sm", "start_address", "length", "control", "status",
                       "enable", "type" }, ... ],
  "pdos": [ { "direction", "index", "entries_count", "sync_manager", "sync",
              "name", "name_index", "flags",
              "entries": [ { "index", "subindex", "name", "name_index",
                             "data_type", "bit_length", "flags", "kind" } ] }, ... ],
  "dc": { "cycle_time_0", "shift_time_0", "shift_time_1", "sync1_cycle_factor",
          "assign_activate", "sync0_cycle_factor", "name_index", "desc_index",
          "name", "description" }
}
```

---

## 8. siitool 的多 PDO 解析缺陷（本文副产物）

`third_party/siitool/sii.c` 的 `parse_pdo_section()`：

```c
pdo->entries = *b; b++;              /* 读第一个 PDO 的头 */
...
while ((unsigned int)(b-buffer) < secsize) {   /* 把整个类别剩余字节都当条目读 */
    ... pdo_add_entry(...);
}
```

它把**整个 PDO 类别**当成「一个 PDO + 其条目表」，没有按 `entries` 计数在
PDO 边界处切分。后果：

- 一个类别含多个 PDO 时（本例 TxPDO 类别含 `0x1A00` 15 条 + `0x1A01` 25 条），
  第二个 PDO 的 8 字节头会被当成一条「条目」解析；
- `siitool -p` 输出 `Entries: 15` 却打印 41 条，其中第 16 条 index 显示为
  `0x1a01`（其实是第二个 PDO 的索引）。

`scripts/sii_decode.py` 已按「读头 → 按 entries 切分 → 继续下一个 PDO」正确实现。
如需修复 siitool 本身（让 `siitool -p` 也正确），需同时改 `parse_pdo_section()`
（按 entries 切分、用 `pdo->next` 挂链）与 `cat_print_pdo()`（遍历 `pdo->next`）。

> `struct _sii_pdo` 的 `next` 字段注释为 "next PDO in the same category (merged
> 0x32/0x33)"，说明数据结构本已支持多 PDO，只是解析与打印路径未使用它。

---

## 9. 校验方法

1. **CRC 校验**：Preamble 的 CRC-8（初值 `0xFF`，覆盖 `0x00–0x0F`）应为 0。
   该文件 checksum 字段 `0x008A`，校验通过。
2. **偏移闭合**：从 `0x80` 顺序累加「4 + 2×字数」应正好到达文件末尾
   （本例 `0x616` + 2 字节填充 = 1560）。
3. **与 siitool 交叉比对**：身份（Vendor/Product/Revision）、EEPROM 大小、
   Strings、SyncManager、DC 等字段与 `siitool -p` 输出一致（PDO 部分以本文
   修正后的结果为准）。

---

## 10. 与 ESI（XML）的对应关系

| SII 字段 | XML（ESI）来源 |
|----------|---------------|
| Vendor ID / Product Code / RevisionNo | `<Vendor><Id>`、`<Device><Type ProductCode/RevisionNo>` |
| 设备名 / 组 / 订货号 | `<Device><Name>`、`<Group>`、`<OrderNumber>` |
| CoE 能力 | `<Mailbox><CoE>` 下各 `<SdoInfo>`/`<PdoAssign>` 等 |
| SyncManager | `<Sm>` |
| RxPDO / TxPDO | `<RxPdo>` / `<TxPdo>` 及其 `<Entry>` |
| DC | `<Dc>` |
| Strings | 上述各处 `<Name>` 去重后编号 |

正反两向可互验：把本文解析结果与对应 ESI 的 `<RxPdo>/<TxPdo>` 条目逐条比对，
即可确认烧录到 EEPROM 的 SII 是否与厂商 ESI 一致（这也是「上传 ESI → 转 SII →
烧录 → 读回校验」链路的校验依据）。
