/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    igh_ioctl.hpp
 * @brief   IgH master 字符设备 ioctl 的极简封装
 *
 * libethercat 实时 API 不提供总线重扫 / 单从站状态请求 / PDO(条目) 名称读取,
 * 需直接对 /dev/EtherCAT{n} 发 ioctl。此处常量与结构体与 IgH master/ioctl.h
 * 严格一致 (EC_IOCTL_TYPE=0xa4, 版本 magic 37)。
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <linux/ioctl.h>

namespace ecat {

#define ECAT_IOCTL_TYPE 0xa4
#define ECAT_IO(nr)          _IO(ECAT_IOCTL_TYPE, nr)
#define ECAT_IOW(nr, type)   _IOW(ECAT_IOCTL_TYPE, nr, type)
#define ECAT_IOWR(nr, type)  _IOWR(ECAT_IOCTL_TYPE, nr, type)

#define ECAT_IOCTL_STRING_SIZE 64

typedef struct {
    uint16_t slave_position;
    uint8_t  al_state;
} ecat_ioctl_slave_state_t;

typedef struct {
    // inputs
    uint16_t slave_position;
    uint32_t sync_index;
    // outputs
    uint16_t physical_start_address;
    uint16_t default_size;
    uint8_t  control_register;
    uint8_t  enable;
    uint8_t  pdo_count;
} ecat_ioctl_slave_sync_t;

typedef struct {
    // inputs
    uint16_t slave_position;
    uint32_t sync_index;
    uint32_t pdo_pos;
    // outputs
    uint16_t index;
    uint8_t  entry_count;
    int8_t   name[ECAT_IOCTL_STRING_SIZE];
} ecat_ioctl_slave_sync_pdo_t;

typedef struct {
    // inputs
    uint16_t slave_position;
    uint32_t sync_index;
    uint32_t pdo_pos;
    uint32_t entry_pos;
    // outputs
    uint16_t index;
    uint8_t  subindex;
    uint8_t  bit_length;
    int8_t   name[ECAT_IOCTL_STRING_SIZE];
} ecat_ioctl_slave_sync_pdo_entry_t;

typedef struct {
    // inputs
    uint16_t slave_position;
    uint16_t sdo_position;
    // outputs
    uint16_t sdo_index;
    uint8_t  max_subindex;
    int8_t   name[ECAT_IOCTL_STRING_SIZE];
} ecat_ioctl_slave_sdo_t;

typedef struct {
    // inputs
    uint16_t slave_position;
    int      sdo_spec;            // positive: index, negative: list position
    uint8_t  sdo_entry_subindex;
    // outputs
    uint16_t data_type;
    uint16_t bit_length;
    uint8_t  read_access[3];
    uint8_t  write_access[3];
    int8_t   description[ECAT_IOCTL_STRING_SIZE];
} ecat_ioctl_slave_sdo_entry_t;

/** 与 IgH master/ioctl.h 的 ec_ioctl_slave_sdo_upload_t 逐字段一致 (ARM32:
 *  size_t/指针 4 字节, 编译器自动对齐, 总大小 24 字节)。
 *  target 指向调用方缓冲区, 内核把 SDO 上传数据 copy_to_user 到该处。 */
typedef struct {
    // inputs
    uint16_t slave_position;
    uint16_t sdo_index;
    uint8_t  sdo_entry_subindex;
    size_t   target_size;
    uint8_t *target;              // 内核写入上传数据的用户缓冲区
    // outputs
    size_t   data_size;           // 实际数据长度
    uint32_t abort_code;          // 0=成功, 非 0 为 SDO Abort 码
} ecat_ioctl_slave_sdo_upload_t;

/** 与 IgH master/ioctl.h 的 ec_ioctl_slave_sdo_download_t 逐字段一致。
 *  用于向从站对象字典写数据 (如模块化设备的 0xF030 模块配置列表)。 */
typedef struct {
    // inputs
    uint16_t slave_position;
    uint16_t sdo_index;
    uint8_t  sdo_entry_subindex;
    uint8_t  complete_access;     // 0=单子项访问
    size_t   data_size;           // 要写入的字节数
    uint8_t *data;                // 要写入的数据
    // outputs
    uint32_t abort_code;          // 0=成功, 非 0 为 SDO Abort 码
} ecat_ioctl_slave_sdo_download_t;

/** 与 IgH master/ioctl.h 的 ec_ioctl_slave_sii_t 一致 (ARM32: 16 字节)。 */
typedef struct {
    uint16_t slave_position;
    uint16_t offset;              // word 地址 (按 16 位字)
    uint32_t nwords;              // word 数
    uint16_t *words;              // 要写入/读出的 SII 字
} ecat_ioctl_slave_sii_t;

/** 与 IgH master/ioctl.h 的 ec_ioctl_slave_reg_t 一致。 */
typedef struct {
    uint16_t slave_position;      // in
    uint8_t  emergency;           // in
    uint16_t address;             // in: ESC 寄存器地址
    size_t   size;                // in: 字节数
    uint8_t *data;                // in/out: 数据缓冲
} ecat_ioctl_slave_reg_t;

#define ECAT_IOCTL_MASTER_RESCAN        ECAT_IO(0x0a)
#define ECAT_IOCTL_SLAVE_STATE          ECAT_IOW(0x0b, ecat_ioctl_slave_state_t)
#define ECAT_IOCTL_SLAVE_SYNC           ECAT_IOWR(0x03, ecat_ioctl_slave_sync_t)
#define ECAT_IOCTL_SLAVE_SYNC_PDO       ECAT_IOWR(0x04, ecat_ioctl_slave_sync_pdo_t)
#define ECAT_IOCTL_SLAVE_SYNC_PDO_ENTRY ECAT_IOWR(0x05, ecat_ioctl_slave_sync_pdo_entry_t)
#define ECAT_IOCTL_SLAVE_SII_READ       ECAT_IOWR(0x10, ecat_ioctl_slave_sii_t)
#define ECAT_IOCTL_SLAVE_SII_WRITE       ECAT_IOW(0x11, ecat_ioctl_slave_sii_t)
#define ECAT_IOCTL_SLAVE_REG_READ       ECAT_IOWR(0x12, ecat_ioctl_slave_reg_t)
#define ECAT_IOCTL_SLAVE_REG_WRITE       ECAT_IOW(0x13, ecat_ioctl_slave_reg_t)
#define ECAT_IOCTL_SLAVE_SDO            ECAT_IOWR(0x0c, ecat_ioctl_slave_sdo_t)
#define ECAT_IOCTL_SLAVE_SDO_ENTRY      ECAT_IOWR(0x0d, ecat_ioctl_slave_sdo_entry_t)
#define ECAT_IOCTL_SLAVE_SDO_UPLOAD     ECAT_IOWR(0x0e, ecat_ioctl_slave_sdo_upload_t)
#define ECAT_IOCTL_SLAVE_SDO_DOWNLOAD   ECAT_IOWR(0x0f, ecat_ioctl_slave_sdo_download_t)

/** 触发总线重扫 (须先停掉主站实时应用)。 */
bool igh_rescan(int master_index, std::string &errmsg);

/** 请求从站切换到目标 AL 状态: 1=INIT 2=PREOP 4=SAFEOP 8=OP。 */
/** 查询从站 AL 状态 (快速 ioctl), 用于 SDO 上传前预检。 */
bool igh_slave_al_state(int master_index, uint16_t position, uint8_t &al_state,
                        std::string &errmsg);
bool igh_request_state(int master_index, uint16_t position, uint8_t al_state,
                       std::string &errmsg);

/** 读取从站某 SM 的信息 (PDO 数量; 可选输出物理地址/长度, 用于配置一致性校验)。 */
bool igh_get_sync_info(int master_index, uint16_t slave_position, uint32_t sync_index,
                       uint8_t &pdo_count, std::string &errmsg,
                       uint16_t *phys_addr = nullptr, uint16_t *default_size = nullptr);

/** 读取从站某 SM 下第 pdo_pos 个 PDO 的 index / 条目数 / 名称 (来自 SII)。 */
bool igh_get_pdo_info(int master_index, uint16_t slave_position, uint32_t sync_index,
                      uint32_t pdo_pos, uint16_t &index, uint8_t &entry_count,
                      std::string &name, std::string &errmsg);

/** 读取从站某 PDO 下第 entry_pos 个条目的 index/subindex/名称 (来自 SDO 字典)。 */
bool igh_get_pdo_entry_info(int master_index, uint16_t slave_position, uint32_t sync_index,
                            uint32_t pdo_pos, uint32_t entry_pos,
                            uint16_t &index, uint8_t &subindex, std::string &name,
                            std::string &errmsg);

/** 读取 SDO 字典中某对象某子索引的描述 (名称)。
 *  内核的 attach_pdo_names 在 SDO 字典抓取失败时不会执行, 导致 PDO 条目名称为空;
 *  这里直接从字典按 (sdo_index, subindex) 取 description, 不依赖 attach。 */
bool igh_get_sdo_entry_desc(int master_index, uint16_t slave_position, uint16_t sdo_index,
                            uint8_t subindex, std::string &description,
                            std::string &errmsg);

/** 读取 SDO 字典第 sdo_position 个对象 (index + max_subindex)。越界返回 false。 */
bool igh_get_sdo(int master_index, uint16_t slave_position, uint16_t sdo_position,
                 uint16_t &sdo_index, uint8_t &max_subindex, std::string &name,
                 std::string &errmsg);

/** SDO 上传: 读取从站某对象某子索引的值 (原始字节)。
 *  要求主站已激活且从站在 PREOP 及以上 (邮箱可用)。
 *  返回 true 且 data 为上传到的原始字节 (如 0x1008 设备名、0x1018 身份子项)。 */
bool igh_sdo_upload(int master_index, uint16_t slave_position, uint16_t sdo_index,
                    uint8_t subindex, std::vector<uint8_t> &data,
                    std::string &errmsg);

/** SDO 下载 (写从站对象字典, 如模块化设备 0xF030 模块配置列表)。 */
bool igh_sdo_download(int master_index, uint16_t slave_position, uint16_t sdo_index,
                      uint8_t subindex, const std::vector<uint8_t> &data,
                      std::string &errmsg);

/** SDO 下载 —— CoE Complete Access (整对象一次写入, 数据从 sub0 起连续排列)。
 *  模块化设备 (ETG.5001.1) 的 0xF030「Configured Module Ident List」必须这样写:
 *  该对象在 ESI 中声明为 rw/PreOP, 但子项单独写入会被从站拒绝 (0x06010003),
 *  只有 Complete Access 整对象写才会被接受 —— 这是 TwinCAT 加载多模块的方式。 */
bool igh_sdo_download_complete(int master_index, uint16_t slave_position,
                               uint16_t sdo_index, const std::vector<uint8_t> &data,
                               std::string &errmsg);

/** 读取从站 SII (EEPROM) — 原始 word 数组。 */
bool igh_sii_read(int master_index, uint16_t slave_position, std::vector<uint16_t> &words,
                  uint32_t max_words, std::string &errmsg);

/** 读取从站 ESC 寄存器 (小端, 直接字节直出)。
 *
 *  典型用途: 读 `0x0012` (Configured Station Alias) 取从站真实别名地址 ——
 *  IgH 的 `ec_slave_info_t.alias` 来自 SII(EEPROM), 现场常见「别名只写进 ESC
 *  寄存器、EEPROM 里是 0」的情况, 会导致显示成 0。
 *  要求主站已 activate 且从站在总线上可寻址。 */
bool igh_slave_reg_read(int master_index, uint16_t slave_position,
                        uint16_t address, uint8_t *data, size_t size,
                        std::string &errmsg);

/** 读取从站 SII (EEPROM) 全量内容 (下载/校验用)。
 *  先查询从站存在, 再二分确定实际 SII 大小 (最大 EC_MAX_SII_SIZE=4096 words),
 *  一次性读回全部 words。 */
bool igh_sii_read_all(int master_index, uint16_t slave_position,
                      std::vector<uint16_t> &words, std::string &errmsg);

/** 写入从站 SII (EEPROM) — 烧写整段 word 数组 (从 offset=0 起)。
 *  高危操作: 会永久改写从站 EEPROM。要求主站已 activate 且从站可写 SII。 */
bool igh_sii_write(int master_index, uint16_t slave_position,
                   const std::vector<uint16_t> &words, std::string &errmsg);

} // namespace ecat
