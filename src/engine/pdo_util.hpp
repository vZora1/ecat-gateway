/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    pdo_util.hpp
 * @brief   PdoType 工具: 类型名/大小/位宽映射 + 动态类型读写分派
 */
#pragma once

#include <cstdint>
#include <string>

#include "ecat_master.hpp"

namespace ecat {

/** 从 ESI 的 <DataType> + <BitLen> 推断 PdoType。 */
PdoType     pdo_type_from_esi(const std::string &datatype, int bitlen);
/** 无 ESI 信息时按位宽粗略推断 (32 位默认 F32 常见于浮点参数)。 */
PdoType     pdo_type_from_bits(uint16_t bit_length);
/** 字符串 → PdoType ("u8"/"f32"/"bool"/...)。 */
PdoType     pdo_type_from_str(const std::string &str);
const char *pdo_type_str(PdoType pdo_type);
int         pdo_type_size(PdoType pdo_type);

/** 解析 "0x7005"/"7005"/十进制 → uint16_t。 */
uint16_t    parse_index(const std::string &str);

/** 动态类型读取 (RT 回调内使用, 无堆分配)。 */
double read_pdo_as_double(EthercatMaster &master, int slave, const PdoEntry &entry, PdoType pdo_type);
/** 动态类型写入。 */
void   write_pdo_from_double(EthercatMaster &master, int slave, const PdoEntry &entry,
                             PdoType pdo_type, double value);
/** 读取条目原始无符号值 (按 bit_length 取 1/2/4 字节, 小端), 供前端重解释;
 *  仅字节对齐 (bit_pos==0) 时有效, 否则返回 0。 */
uint32_t read_pdo_raw(EthercatMaster &master, int slave, const PdoEntry &entry);

} // namespace ecat
