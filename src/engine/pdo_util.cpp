/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    pdo_util.cpp
 * @brief   PdoType 工具实现
 */
#include "pdo_util.hpp"

#include <cstdlib>

namespace ecat {

PdoType pdo_type_from_esi(const std::string &datatype, int bitlen)
{
    // EtherCAT / ESI 常见 DataType 名 (忽略大小写, 前缀比较)
    std::string upper;
    upper.reserve(datatype.size());
    for (char ch : datatype)
        upper.push_back((char)::toupper((unsigned char)ch));

    if (upper == "BOOL" || upper == "BIT" || upper == "BIT1")          return PdoType::BOOL;
    if (upper == "USINT" || upper == "UINT8" || upper == "BYTE" ||
        upper == "UNSIGNED8" || upper == "BITARR8")                return PdoType::U8;
    if (upper == "SINT" || upper == "INT8")                        return PdoType::S8;
    if (upper == "UINT" || upper == "UINT16" || upper == "WORD" ||
        upper == "UNSIGNED16" || upper == "BITARR16")              return PdoType::U16;
    if (upper == "INT" || upper == "INT16")                        return PdoType::S16;
    if (upper == "UDINT" || upper == "UINT32" || upper == "DWORD" ||
        upper == "UNSIGNED32" || upper == "BITARR32")              return PdoType::U32;
    if (upper == "DINT" || upper == "INT32")                       return PdoType::S32;
    if (upper == "REAL" || upper == "REAL32" || upper == "FLOAT" ||
        upper == "FLOAT32")                                    return PdoType::F32;

    // 未识别: 回退到按位宽推断
    return pdo_type_from_bits((uint16_t)bitlen);
}

PdoType pdo_type_from_bits(uint16_t bit_length)
{
    switch (bit_length) {
        case 1:  return PdoType::BOOL;
        case 8:  return PdoType::U8;
        case 16: return PdoType::U16;
        case 32: return PdoType::F32;   // 默认浮点, ESI 可覆盖为 U32/S32
        default:
            // 非常规位宽: 按可容纳的最小整数类型近似, 读取按 U8 逐字节处理不足
            return (bit_length <= 8)   ? PdoType::U8
                 : (bit_length <= 16)  ? PdoType::U16
                 : (bit_length <= 32)  ? PdoType::U32
                                       : PdoType::U32;
    }
}

PdoType pdo_type_from_str(const std::string &str)
{
    if (str == "u8")  return PdoType::U8;
    if (str == "u16") return PdoType::U16;
    if (str == "u32") return PdoType::U32;
    if (str == "s8")  return PdoType::S8;
    if (str == "s16") return PdoType::S16;
    if (str == "s32") return PdoType::S32;
    if (str == "f32") return PdoType::F32;
    if (str == "bool") return PdoType::BOOL;
    return PdoType::U8;
}

const char *pdo_type_str(PdoType pdo_type)
{
    switch (pdo_type) {
        case PdoType::U8:   return "u8";
        case PdoType::U16:  return "u16";
        case PdoType::U32:  return "u32";
        case PdoType::S8:   return "s8";
        case PdoType::S16:  return "s16";
        case PdoType::S32:  return "s32";
        case PdoType::F32:  return "f32";
        case PdoType::BOOL: return "bool";
    }
    return "u8";
}

int pdo_type_size(PdoType pdo_type)
{
    switch (pdo_type) {
        case PdoType::U8:   return 1;
        case PdoType::U16:  return 2;
        case PdoType::U32:  return 4;
        case PdoType::S8:   return 1;
        case PdoType::S16:  return 2;
        case PdoType::S32:  return 4;
        case PdoType::F32:  return 4;
        case PdoType::BOOL: return 1;
    }
    return 1;
}

uint16_t parse_index(const std::string &str)
{
    if (str.empty()) return 0;
    return (uint16_t)std::strtoul(str.c_str(), nullptr, 0);
}

double read_pdo_as_double(EthercatMaster &master, int slave, const PdoEntry &entry, PdoType pdo_type)
{
    switch (pdo_type) {
        case PdoType::U8:   return (double)master.pdo_read<PdoType::U8>(slave, entry);
        case PdoType::U16:  return (double)master.pdo_read<PdoType::U16>(slave, entry);
        case PdoType::U32:  return (double)master.pdo_read<PdoType::U32>(slave, entry);
        case PdoType::S8:   return (double)master.pdo_read<PdoType::S8>(slave, entry);
        case PdoType::S16:  return (double)master.pdo_read<PdoType::S16>(slave, entry);
        case PdoType::S32:  return (double)master.pdo_read<PdoType::S32>(slave, entry);
        case PdoType::F32:  return (double)master.pdo_read<PdoType::F32>(slave, entry);
        case PdoType::BOOL: return master.pdo_read<PdoType::BOOL>(slave, entry) ? 1.0 : 0.0;
    }
    return 0.0;
}

void write_pdo_from_double(EthercatMaster &master, int slave, const PdoEntry &entry,
                           PdoType pdo_type, double value)
{
    switch (pdo_type) {
        case PdoType::U8:   master.pdo_write<PdoType::U8>(slave, entry, (uint8_t)value);  break;
        case PdoType::U16:  master.pdo_write<PdoType::U16>(slave, entry, (uint16_t)value); break;
        case PdoType::U32:  master.pdo_write<PdoType::U32>(slave, entry, (uint32_t)value); break;
        case PdoType::S8:   master.pdo_write<PdoType::S8>(slave, entry, (int8_t)value);   break;
        case PdoType::S16:  master.pdo_write<PdoType::S16>(slave, entry, (int16_t)value); break;
        case PdoType::S32:  master.pdo_write<PdoType::S32>(slave, entry, (int32_t)value); break;
        case PdoType::F32:  master.pdo_write<PdoType::F32>(slave, entry, (float)value);   break;
        case PdoType::BOOL: master.pdo_write<PdoType::BOOL>(slave, entry, value != 0.0);  break;
    }
}

uint32_t read_pdo_raw(EthercatMaster &master, int slave, const PdoEntry &entry)
{
    if (slave < 0 || slave >= master.slave_count()) return 0;
    uint8_t *data = master.domain_data(slave);
    if (!data) return 0;
    int nbytes = entry.bit_length / 8;
    if (nbytes < 1 || nbytes > 4) return 0;
    if (entry.bit_pos != 0) return 0;   // 只支持字节对齐
    if (entry.offset < 0 || entry.offset + nbytes > master.domain_size(slave))
        return 0;
    uint32_t value = 0;
    std::memcpy(&value, data + entry.offset, nbytes);
    return value;   // EtherCAT 小端, ARM 小端, 直接位模式
}

} // namespace ecat
