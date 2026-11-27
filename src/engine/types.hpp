/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    types.hpp
 * @brief   领域数据模型 (从站布局 / PDO 元数据)
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ecat_master.hpp"

namespace ecat {

/** 单条 PDO 参数的展示元数据 (索引/名称/大小/类型/方向)。 */
struct PdoMeta {
    uint16_t    index      = 0;
    uint8_t     subindex   = 0;
    std::string name;
    PdoType     type       = PdoType::U8;
    uint16_t    bit_length = 0;
    uint8_t     size_bytes = 0;
    bool        is_rx      = false;   // true = 主站→从站 (RxPDO), false = 从站→主站 (TxPDO)
    uint16_t    pdo_index  = 0;       // 所属 PDO (0x1600 / 0x1A00)
    std::string pdo_name;             // 所属 PDO 名称 (来自 SII, 如 "System Settings")
    bool        type_locked = false;  // ESI 提供类型 (或 1 位 bool) → 前端不可切换类型
    int         bit_pos    = 0;
    /* 模块化设备 Profile: 该参数所属模块 (0 / 空 = 设备级公共参数)。
     * 前端据此按模块分组并用不同浅色背景区分。 */
    uint32_t    module_ident = 0;
    std::string module_name;
};

/** 模块化设备 Profile: 槽位定义 (来自 ESI <Slots>, 供 UI 配置)。 */
struct SlotDef {
    std::string           name;
    int                   min_instances = 1;
    int                   max_instances = 1;
    std::vector<uint32_t> module_idents;   // 该槽位可插入的模块
    std::vector<uint32_t> default_idents;  // Default="1" 的模块 (默认配置)
};

/** 模块库的一项 (来自 ESI <Modules>, 供 UI 下拉选择)。 */
struct ModuleDef {
    uint32_t    ident = 0;
    std::string name;
};

/** 单个从站布局。 */
struct SlaveMeta {
    uint16_t position      = 0;
    uint16_t alias         = 0;   // 从站别名地址: ESC 寄存器 0x0012 的实测值
                                  // (读失败时回退 SII 里的 alias); 0 = 未设别名
    std::string name;
    uint32_t vendor_id     = 0;
    uint32_t product_code  = 0;
    uint32_t revision_number = 0;
    uint32_t serial_number   = 0;
    uint32_t device_type     = 0;   // 0x1000 Device type (CoE 读取)
    int      pdo_count     = 0;
    std::string esi_file;              // 匹配到的 ESI 文件名 (空 = 未找到)
    std::vector<PdoMeta> rx;   // 主站→从站
    std::vector<PdoMeta> tx;   // 从站→主站
    /* 模块化设备 (ETG.5001.1); slots 为空表示非模块化设备。 */
    std::vector<SlotDef>   slots;        // 槽位定义
    std::vector<ModuleDef> modules;      // 模块库
    std::vector<uint32_t>  slot_config;  // 当前生效的模块配置 (slot 实例 → ModuleIdent)
};

/** 全总线布局。 */
struct Layout {
    std::vector<SlaveMeta> slaves;
};

} // namespace ecat
