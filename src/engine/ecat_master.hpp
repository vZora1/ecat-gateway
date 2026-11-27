/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    ecat_master.hpp
 * @brief   EtherCAT 主站 C++ RAII 封装
 */

#pragma once

extern "C" {
#include "ecrt.h"
}

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "esi_to_sii.hpp"   // EsSyncPdos (CoE PDO 分配为空时的 ESI 配置回退)

namespace ecat {

/* ================================================================
 *  常量
 * ================================================================ */

inline constexpr int kMaxSlaves  = 16;
inline constexpr int kRegistrySize = 512;

enum class Mode { FreeRun = 0, DC = 1 };

/* ================================================================
 *  SlaveInfo — 从站信息
 * ================================================================ */

struct SlaveInfo {
    std::string name;
    uint32_t    vendor_id   = 0;
    uint32_t    product_code = 0;
    uint16_t    position    = 0;
    uint16_t    alias       = 0;   /**< 从站别名地址 (0 = 按环形位置寻址) */
    int         pdo_count   = 0;
    bool        in_op       = false;
};

/* ================================================================
 *  PdoEntry — 注册表中的一条 PDO 记录
 * ================================================================ */

struct PdoEntry {
    int      slave      = -1;
    uint16_t pdo_index  = 0;   /**< 所属 PDO 索引 (如 0x1600) */
    uint16_t index      = 0;   /**< 对象索引 (如 0x7005) */
    uint8_t  subindex   = 0;
    int      offset     = -1;
    int      bit_pos    = 0;   /**< 字节内位偏移 (0-7), BOOL 条目使用 */
    uint16_t bit_length = 0;   /**< 位宽 (1/8/16/32/...), 来自 SII */
    bool     is_output  = false; /**< 方向: true=输出(RxPDO, SM2), false=输入(TxPDO, SM3) */
};

/* ================================================================
 *  PdoType — 类型安全的 PDO 读写
 * ================================================================ */

enum class PdoType { U8, U16, U32, S8, S16, S32, F32, BOOL };

/* 方向别名 (值集合相同, 仅提供语义清晰的命名):
   RxPdoType = 主站 → 从站 (输出/RxPDO, 写入侧);
   TxPdoType = 从站 → 主站 (输入/TxPDO, 回读侧).
   生成器模板实参写作 add_value_random<RxPdoType::U8, TxPdoType::U8>. */
using RxPdoType = PdoType;
using TxPdoType = PdoType;

template <PdoType> struct PdoTraits {};
template <> struct PdoTraits<PdoType::U8>  { using type = uint8_t;  static constexpr int size = 1; };
template <> struct PdoTraits<PdoType::U16> { using type = uint16_t; static constexpr int size = 2; };
template <> struct PdoTraits<PdoType::U32> { using type = uint32_t; static constexpr int size = 4; };
template <> struct PdoTraits<PdoType::S8>  { using type = int8_t;   static constexpr int size = 1; };
template <> struct PdoTraits<PdoType::S16> { using type = int16_t;  static constexpr int size = 2; };
template <> struct PdoTraits<PdoType::S32> { using type = int32_t;  static constexpr int size = 4; };
template <> struct PdoTraits<PdoType::F32> { using type = float;    static constexpr int size = 4; };
template <> struct PdoTraits<PdoType::BOOL>{ using type = bool;     static constexpr int size = 1; };

/* ================================================================
 *  EthercatMaster — 主站 RAII 类
 * ================================================================ */

class EthercatMaster {
public:
    EthercatMaster() = default;
    ~EthercatMaster();

    // 禁止拷贝
    EthercatMaster(const EthercatMaster &)            = delete;
    EthercatMaster &operator=(const EthercatMaster &) = delete;

    // ---- 生命周期 ----

    /** 打开主站并扫描总线
     *  @param master_index 请求的 IgH master 编号 (须与 ioctl 路径 cfg.master_index 一致) */
    bool open(Mode mode = Mode::FreeRun, int master_index = 0);

    /** 激活主站 */
    bool activate();

    /** 等待从站进入 OP。
     *  expected_op: 期望进入 OP 的从站数 (默认 -1 = 全部从站)。用于「部分从站
     *  被有意保持在 PREOP」的场景 (如 ESI 未找到被按在 PREOP), 避免等满超时。 */
    int wait_for_op(int timeout_ms = 3000, int expected_op = -1);

    /** 关闭 */
    void close();

    // ---- 查询 ----

    int  slave_count() const { return slave_count_; }
    bool is_active()    const { return active_; }
    Mode mode()         const { return mode_; }

    SlaveInfo &slave_info(int idx) { return slaves_[idx]; }
    const SlaveInfo &slave_info(int idx) const { return slaves_[idx]; }

    /** 查询从站 AL 状态 (优先读缓存, 见 mark_slave_states_dirty) */
    uint8_t slave_al_state(int idx) const;

    /**
     * RT 循环内每周期调用一次: 标记 AL 状态缓存过期.
     * 真正的刷新推迟到本周期内首次查询时执行 (每周期至多 N 次 ioctl,
     * 无查询的周期零开销), 取代原先每个测试步骤每次触发/稳定各一次
     * ecrt_master_get_slave() 的重复 ioctl.
     */
    void mark_slave_states_dirty() { state_cache_dirty_ = true; }

    // ---- PDO 注册表 ----

    void registry_add(int slave, uint16_t pdo_index, uint16_t index,
                      uint8_t subindex, int offset, int bit_pos,
                      uint16_t bit_length, bool is_output = true);
    const PdoEntry *registry_find(int slave, uint16_t index,
                                  uint8_t subindex) const;

    /** 注册表条目总数 (供网关枚举布局)。 */
    int registry_count() const { return registry_count_; }

    /** 按下标取注册表条目, 越界返回 nullptr (供网关枚举布局)。 */
    const PdoEntry *registry_at(int i) const
    {
        return (i >= 0 && i < registry_count_) ? &registry_[i] : nullptr;
    }

    /** 打印所有已注册的 PDO Entry (按从站 + offset 排序) */
    void print_pdo_list() const;

    // ---- 域数据访问 ----

    /** 获取从站的 domain 数据指针 (越界返回 nullptr) */
    uint8_t *domain_data(int slave)
    {
        if (slave < 0 || slave >= slave_count_) return nullptr;
        return domain_data_[slave];
    }

    /** 缓存的主站 domain 大小 (激活时取一次, RT 周期内零 ioctl 边界检查)。 */
    int domain_size(int slave) const
    {
        return (slave >= 0 && slave < kMaxSlaves) ? domain_size_[slave] : 0;
    }

    /**
     * 将指定从站的全部 RxPDO 输出条目按位清零.
     * 只清零输出方向 (SM2) 的条目, 输入 (TxPDO) 数据不受影响 —
     * 旧实现 memset 整个 domain 缓冲区, 会连带清零本周期已解析的
     * 输入数据区 (虽会被下一周期覆盖, 但语义错误且多写无效字节).
     * 注意: 须在 RT 回调内 (ecrt_domain_process 之后、ecrt_domain_queue 之前) 调用
     */
    void zero_rx_domain(int slave)
    {
        if (slave < 0 || slave >= slave_count_) return;
        uint8_t *data = domain_data_[slave];
        if (!data || !domains_[slave]) return;
        const int domain_size = (int)ecrt_domain_size(domains_[slave]);

        for (int i = 0; i < registry_count_; i++) {
            const PdoEntry &entry = registry_[i];
            if (entry.slave != slave || !entry.is_output) continue;
            if (entry.offset < 0 || entry.bit_length == 0) continue;
            if (entry.bit_pos >= 8) continue; // Invalid bit position
            for (int bit = 0; bit < entry.bit_length; bit++) {
                int byte = entry.offset + (entry.bit_pos + bit) / 8;
                if (byte < 0 || byte >= domain_size) break;
                int bit_offset = (entry.bit_pos + bit) % 8;
                if (bit_offset >= 0 && bit_offset < 8) {
                    data[byte] &= (uint8_t)~(1u << bit_offset);
                }
            }
        }
    }

    /**
     * 将指定从站某个 RxPDO (如 0x1600) 的全部条目按位清零.
     * 只影响该 PDO 的输出, 其余 RxPDO 与所有输入数据不受影响.
     * 注意: 须在 RT 回调内 (ecrt_domain_process 之后、ecrt_domain_queue 之前) 调用.
     * @return 实际清零的条目数 (0 = 注册表中没有该 PDO, 请检查 PDO 索引)
     */
    int zero_rx_pdo(int slave, uint16_t pdo_index)
    {
        if (slave < 0 || slave >= slave_count_) return 0;
        uint8_t *data = domain_data_[slave];
        if (!data || !domains_[slave]) return 0;
        const int domain_size = (int)ecrt_domain_size(domains_[slave]);

        int zeroed = 0;
        for (int i = 0; i < registry_count_; i++) {
            const PdoEntry &entry = registry_[i];
            if (entry.slave != slave || entry.pdo_index != pdo_index) continue;
            if (entry.offset < 0 || entry.bit_length == 0) continue;
            if (entry.bit_pos >= 8) continue; // Invalid bit position

            /* 按位清零: 覆盖 BOOL 位打包与未对齐条目 */
            for (int bit = 0; bit < entry.bit_length; bit++) {
                int byte = entry.offset + (entry.bit_pos + bit) / 8;
                if (byte < 0 || byte >= domain_size) break;
                int bit_offset = (entry.bit_pos + bit) % 8;
                if (bit_offset >= 0 && bit_offset < 8) {
                    data[byte] &= (uint8_t)~(1u << bit_offset);
                }
            }
            zeroed++;
        }
        return zeroed;
    }

    /** 模板化 PDO 写入 */
    template <PdoType Type>
    void pdo_write(int slave, const PdoEntry &entry,
                   typename PdoTraits<Type>::type value);

    /** 模板化 PDO 读取 */
    template <PdoType Type>
    typename PdoTraits<Type>::type pdo_read(int slave,
                                            const PdoEntry &entry) const;

    // ---- 原始句柄 (供高级用户) ----

    ec_master_t *raw_master() { return master_; }
    ec_domain_t *raw_domain(int slave)
    {
        if (slave < 0 || slave >= slave_count_) return nullptr;
        return domains_[slave];
    }
    ec_slave_config_t *raw_config(int slave)
    {
        if (slave < 0 || slave >= slave_count_) return nullptr;
        return slave_configs_[slave];
    }

    // ---- DC 配置 (DC 模式时由外部设置) ----
    int64_t cycle_ns = 0;

private:
    ec_master_t       *master_ = nullptr;
    ec_domain_t       *domains_[kMaxSlaves] = {};
    ec_slave_config_t *slave_configs_[kMaxSlaves] = {};
    uint8_t           *domain_data_[kMaxSlaves] = {};
    int                domain_size_[kMaxSlaves] = {};   // 激活时缓存 (RT 零 ioctl)

    int               slave_count_ = 0;
    bool              active_      = false;
    Mode              mode_        = Mode::FreeRun;

    std::array<SlaveInfo, kMaxSlaves> slaves_;
    std::array<PdoEntry, kRegistrySize> registry_;
    int               registry_count_ = 0;

    /* AL 状态缓存: RT 每周期 mark_dirty 一次, 首次查询时批量刷新 */
    mutable std::array<uint8_t, kMaxSlaves> cached_al_state_{};
    mutable bool                            state_cache_dirty_ = false;
};

/* ================================================================
 *  模板实现 (header-only)
 * ================================================================ */

template <PdoType Type>
void EthercatMaster::pdo_write(int slave, const PdoEntry &entry,
                               typename PdoTraits<Type>::type value)
{
    if (slave < 0 || slave >= slave_count_ || !domains_[slave]) return;
    if (entry.offset < 0
        || entry.offset + PdoTraits<Type>::size > domain_size_[slave])
        return;
    uint8_t *data = domain_data_[slave];

    /* 多字节用 memcpy 而非 EC_WRITE_* 宏: 宏是直接解引用 (leXX_to_cpup),
     * 编译器可能将其与后续浮点转换合并成 vstr/vldr (VFP 指令需 4 字节对齐),
     * 而 PDO 条目在 domain 缓冲中的 offset 可以非对齐 → ARM 上触发对齐异常
     * (Alignment trap / SIGBUS)。memcpy 语义保证编译器生成非对齐安全的访问。 */
    if constexpr (Type == PdoType::U8)  EC_WRITE_U8(data + entry.offset, value);
    if constexpr (Type == PdoType::S8)  EC_WRITE_S8(data + entry.offset, value);
    if constexpr (Type == PdoType::U16) std::memcpy(data + entry.offset, &value, 2);
    if constexpr (Type == PdoType::S16) std::memcpy(data + entry.offset, &value, 2);
    if constexpr (Type == PdoType::U32) std::memcpy(data + entry.offset, &value, 4);
    if constexpr (Type == PdoType::S32) std::memcpy(data + entry.offset, &value, 4);
    if constexpr (Type == PdoType::F32) std::memcpy(data + entry.offset, &value, 4);
    if constexpr (Type == PdoType::BOOL) {
        // 1-bit bool: 需按 bit_pos 定位到字节内的正确位
        uint8_t byte = EC_READ_U8(data + entry.offset);
        if (value) byte |=   (uint8_t)(1u << entry.bit_pos);
        else       byte &= ~((uint8_t)(1u << entry.bit_pos));
        EC_WRITE_U8(data + entry.offset, byte);
    }
}

template <PdoType Type>
typename PdoTraits<Type>::type EthercatMaster::pdo_read(
        int slave, const PdoEntry &entry) const
{
    if (slave < 0 || slave >= slave_count_ || !domains_[slave]) return {};
    if (entry.offset < 0
        || entry.offset + PdoTraits<Type>::size > domain_size_[slave])
        return {};
    const uint8_t *data = domain_data_[slave];

    if constexpr (Type == PdoType::U8)  return EC_READ_U8(data + entry.offset);
    if constexpr (Type == PdoType::S8)  return EC_READ_S8(data + entry.offset);
    if constexpr (Type == PdoType::U16) { uint16_t v; std::memcpy(&v, data + entry.offset, 2); return v; }
    if constexpr (Type == PdoType::S16) { int16_t  v; std::memcpy(&v, data + entry.offset, 2); return v; }
    if constexpr (Type == PdoType::U32) { uint32_t v; std::memcpy(&v, data + entry.offset, 4); return v; }
    if constexpr (Type == PdoType::S32) { int32_t  v; std::memcpy(&v, data + entry.offset, 4); return v; }
    if constexpr (Type == PdoType::F32) { float    v; std::memcpy(&v, data + entry.offset, 4); return v; }
    if constexpr (Type == PdoType::BOOL)
        return ((EC_READ_U8(data + entry.offset) >> entry.bit_pos) & 0x01u) != 0u;
    return {};  // 抑制编译器 "control reaches end of non-void function" 警告
}

/** PDO 自动发现并注册 (在 open 之后、activate 之前调用)。
 *  @param esi_fallback 每从站的可选 ESI PDO 回退列表 (与从站位置一一对应):
 *  当 CoE 的 PDO 分配 (0x1C12/0x1C13) 某方向为空时, 用匹配 ESI 中该 SM 的
 *  PDO 列表补齐 (固件 CoE 不支持/未实现 PDO 分配时, 从站接口以 ESI 为准)。
 *  @param hold_preop_slaves 需要「有意保持在 PREOP」的从站集合 (如 ESI 未找到):
 *  这些从站**完全不配置 PDO** —— IgH 的 FSM 没有 sync manager 可配, 自然
 *  停在 PREOP, 不会进 OP。这比「进 OP 后再反复按回 PREOP」干净得多 (后者会
 *  让 AL 状态持续震荡: 从站状态灯乱闪 + 前端指示灯闪)。
 *  @param force_esi_slaves 强制以 ESI 的 PDO 列表为准的从站集合 (模块化设备,
 *  ETG.5001.1): 设备 EEPROM 的 SII 只含设备级 PDO, 不含插槽模块的 PDO,
 *  因此必须用「ESI 设备级 + 已配置模块」的合并列表来配置, 模块参数才会出现。 */
void setup_pdos_all(EthercatMaster &master,
                    const std::vector<std::vector<EsSyncPdos>> &esi_fallback = {},
                    const std::set<int> &hold_preop_slaves = {},
                    const std::set<int> &force_esi_slaves = {});

} // namespace ecat
