/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    esi.hpp
 * @brief   ESI (EtherCAT Slave Information) 文件仓库 + 最小 XML 名称/类型解析
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ecat {

/** ESI 匹配模式 */
enum class EsiMatchMode : int {
    /** 默认: 设备名 + vendor/product/revision/device_type/serial 全字段匹配 */
    Identity = 0,
    /** 兼容性模式: 只用 Product Code + Serial (忽略设备名/vendor/revision/
     *  device_type) —— 现场遇到 ESI 文件名/设备名与固件不一致但产品码相同
     *  时使用。 */
    Compat = 1,
};

struct EsiEntryMeta {
    std::string name;
    std::string data_type;
    int         bit_len = 0;
};

/* ---- ETG.5001.1 模块化设备 Profile (Module / Slot) ---- */

/** 模块 PDO 里的一条条目 (映射结构 + 名称/数据类型)。
 *  名称/类型并入 EsiSlaveInfo::entries, 使模块参数与设备级公共参数行为一致
 *  (ESI 提供类型 → 前端锁定不可切换)。 */
struct EsiModuleEntry {
    uint16_t    index      = 0;
    uint8_t     subindex   = 0;
    uint8_t     bit_length = 0;
    std::string name;
    std::string data_type;
};

/** 模块携带的一个 PDO (索引/方向/名称 + 条目列表)。 */
struct EsiModulePdo {
    uint16_t    index = 0;      // PDO 索引 (如 0x1601 / 0x1A01)
    bool        is_rx = false;  // true = RxPDO (主站→从站)
    std::string name;           // PDO 名称
    std::vector<EsiModuleEntry> entries;   // 条目列表 (用于配置从站 PDO)
};

/** ESI <Modules><Module>: 一个可插拔模块。 */
struct EsiModule {
    uint32_t    module_ident = 0;   // ModuleIdent (如 0x00020001)
    std::string name;               // <Type ModuleIdent="...">名称</Type>
    std::vector<EsiModulePdo> pdos; // 该模块携带的 PDO 列表
};

/** ESI <Slots><Slot>: 一个槽位定义。 */
struct EsiSlot {
    std::string           name;
    int                   min_instances = 1;
    int                   max_instances = 1;
    std::vector<uint32_t> module_idents;   // 该槽位可插入的模块 (ModuleIdent)
    std::vector<uint32_t> default_idents;  // Default="1" 的模块 (默认配置)
};

struct EsiSlaveInfo {
    std::string file;         // 来源文件名
    int         device_index = 0;   // 文件内第几个 <Device> (0-based, 供 PDO 提取)
    std::string name;         // 设备名 (Device <Name> 或字典 0x1008 默认)
    uint32_t    vendor_id    = 0;   // 0x1018:01 默认 / <Vendor><Id>
    uint32_t    product_code = 0;   // 0x1018:02 默认 / <Type ProductCode>
    uint32_t    revision     = 0;   // 0x1018:03 默认 / <Type RevisionNo>
    uint32_t    serial       = 0;   // 0x1018:04 默认 (通常为 0 = 不参与判别)
    uint32_t    device_type  = 0;   // 0x1000 Device type 默认
    // key = (index << 8) | subindex
    std::map<uint32_t, EsiEntryMeta> entries;
    /* 模块化设备 (ETG.5001.1): <Slots> 位于 <Device> 内, <Modules> 位于文件级
     * (<EtherCATInfo> 下), 这里每个 Device 拷贝一份, 便于按 pdo_index 反查模块。 */
    std::vector<EsiSlot>   slots;
    std::vector<EsiModule> modules;
    /* <Device> 自身的过程数据 PDO (不含任何模块) —— 模块化设备配置从站时
     * 必须以「本列表 + 已配置模块的 PDO」构造同步管理器内容。不能用
     * esi_extract_sync_pdos: 它经 siitool 生成 SII, 会把文件级 <Modules> 里
     * 所有模块的 PDO 全量并入, 导致「只选 1 个模块」也被配成全部模块。 */
    std::vector<EsiModulePdo> device_pdos;
};

class EsiRepository {
public:
    explicit EsiRepository(std::string dir) : dir_(std::move(dir)) {}

    /** 重新扫描目录并解析全部 .xml (启动/重扫/上传时调用)。
     *  线程安全: 内部加锁; 与 find/find_entry/list_files 可并发调用。 */
    void rescan();

    /** 按 CoE 身份参数匹配 (线程安全, 返回拷贝 — 仓库可能随时被 rescan
     *  重建, 返回内部指针会悬垂)。
     *  匹配规则 (EsiMatchMode::Identity): 名称精确匹配 (忽略首尾空白/大小写)
     *  且 vendor/product/revision/device_type/serial 无「双方非 0 且不等」的
     *  冲突; 多个候选按「精确匹配 (含 0==0) 字段数」优先, 保证从站身份字段
     *  为 0 (未知) 时不会误选 product/revision 不同的特定 ESI (而是选 0==0
     *  的通用 ESI)。
     *  兼容性模式 (EsiMatchMode::Compat): 只看 product_code + serial,
     *  忽略 name/vendor/revision/device_type (见 find_compat_locked)。 */
    std::optional<EsiSlaveInfo> find(uint32_t vendor, uint32_t product, uint32_t revision,
                                     const std::string &name = "", uint32_t device_type = 0,
                                     uint32_t serial = 0) const;
    std::optional<EsiEntryMeta> find_entry(uint32_t vendor, uint32_t product, uint32_t revision,
                                           const std::string &name, uint16_t index,
                                           uint8_t subindex, uint32_t device_type = 0,
                                           uint32_t serial = 0) const;

    /** 在已确定的 EsiSlaveInfo 中查条目 (免去重复身份匹配)。 */
    static const EsiEntryMeta *find_entry_in(const EsiSlaveInfo &s, uint16_t index,
                                             uint8_t subindex);

    std::vector<std::string> list_files() const;
    const std::string &dir() const { return dir_; }

    /** 设置/读取匹配模式 (线程安全, 运行中切换即刻对后续匹配生效)。 */
    void set_match_mode(EsiMatchMode mode) { match_mode_.store((int)mode, std::memory_order_relaxed); }
    EsiMatchMode match_mode() const { return (EsiMatchMode)match_mode_.load(std::memory_order_relaxed); }

    static bool read_file(const std::string &dir, const std::string &file, std::string &out);

private:
    /** 兼容性模式匹配实现 (要求已持有 mtx_)。 */
    std::optional<EsiSlaveInfo> find_compat_locked(uint32_t product, uint32_t serial) const;

    std::vector<std::string> list_files_locked() const;   // 要求已持有 mtx_
    std::string dir_;
    mutable std::mutex mtx_;          // 保护 slaves_ (rescan 重建 vs find 并发读)
    std::vector<EsiSlaveInfo> slaves_;
    std::atomic<int> match_mode_{(int)EsiMatchMode::Identity};
};

} // namespace ecat
