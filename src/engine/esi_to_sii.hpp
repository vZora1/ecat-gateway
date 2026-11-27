/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    esi_to_sii.hpp
 * @brief   ESI(XML) → SII(EEPROM binary) 转换封装 (基于 vendored siitool)
 *
 * 提供纯内存转换: 输入 ESI XML 文本, 输出 SII 二进制字节。所有错误返回空 vector。
 * 上层 (server/http_api) 调用; 无外部文件依赖, 可在进程内直接转换。
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ecat {

/** ESI XML → SII EEPROM 二进制。
 *  @param xml       ESI XML 全文 (允许带 BOM/前导空白)。
 *  @param device    设备序号 (多 Device 时选择, 默认 0)。
 *  @param include_dc_config   是否写 DC 配置 (对应 siitool -c)。
 *  @return SII 二进制字节; 失败为空。
 *
 *  注意: 不写入 PDO 映射 —— 从站固件 CoE 运行时通过 SDO 提供 PDO 映射
 *  (0x1C12/0x1C13), SII 无需重复写入; 写入映射还会使 SII 超出 EEPROM
 *  8192 字节上限 (如完整版 RF PG ESI)。
 */
std::vector<uint8_t> esi_to_sii(const std::string &xml, int device = 0,
                                bool include_dc_config = false);

/* ================================================================
 *  ESI PDO 提取 (配置回退用)
 *
 * 固件 CoE 的 PDO 分配 (0x1C12/0x1C13) 可能为空 (如 RF PG 的 0x1C13:0=0,
 * 且其 CoE 不支持 PDO Configuration), 而 SII/ESI 声明了完整的过程数据。
 * 此时用「CoE 身份匹配到的 ESI」的 PDO 列表补齐该方向的配置,
 * 使从站的过程数据 SM 能被正确配置并进入稳定 OP。
 * ================================================================ */

struct EsPdoEntry {
    uint16_t index     = 0;
    uint8_t  subindex  = 0;
    uint8_t  bit_length = 0;
};

struct EsPdo {
    uint16_t index = 0;
    std::vector<EsPdoEntry> entries;
};

/** 单个 SM (仅过程数据 SM2/SM3) 的 ESI PDO 配置 */
struct EsSyncPdos {
    uint8_t  sm = 0;          // 2 或 3
    uint16_t phys_addr = 0;   // ESI 声明的 SM 起始地址 (用于与从站实际 SM 一致性校验)
    uint16_t length    = 0;   // ESI 声明的 SM 长度 (字节)
    std::vector<EsPdo> pdos;
};

/** 解析 ESI(XML) 提取 SM2/SM3 的 PDO 列表 (名称/类型不参与, 仅映射结构)。
 *  @param xml     ESI XML 全文 (允许带 BOM/前导空白)。
 *  @param device  设备序号 (与 EsiSlaveInfo::device_index 对应)。
 *  @return 提取到至少一个 SM 的 PDO 列表时为 true。 */
bool esi_extract_sync_pdos(const std::string &xml, int device,
                           std::vector<EsSyncPdos> &out);

} // namespace ecat
