/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    snapshot.hpp
 * @brief   RT → 网络层 的 PDO 快照 (单写者 seqlock, 无锁、无堆分配)
 */
#pragma once

#include <atomic>
#include <cstdint>

#include "ecat_master.hpp"   // kMaxSlaves / kRegistrySize

namespace ecat {

inline constexpr int kMaxPdoEntries = kRegistrySize;   // TxPDO 值上限 = 注册表上限

/** 一次总线快照 (纯 POD, 无堆分配)。 */
struct Snapshot {
    uint64_t cycle        = 0;
    uint64_t timestamp_us = 0;
    uint8_t  slave_count  = 0;
    uint8_t  link_up      = 0;
    int      op_count     = 0;

    struct SlaveState {
        uint8_t al_state = 0;   // INIT/PREOP/SAFEOP/OP 位
        uint8_t online   = 0;
    } slaves[kMaxSlaves];

    // RT 统计
    int      max_latency_us = 0;
    int      max_exec_us    = 0;
    uint64_t overrun_count  = 0;

    // TxPDO 值 (从站 → 主站)
    uint16_t tx_count = 0;
    struct TxValue {
        uint8_t  slave;
        uint16_t index;
        uint8_t  subindex;
        uint8_t  type;      // PdoType
        double   value;     // 按默认类型解释的值
        uint32_t raw;       // 原始 32 位 (字节对齐时有效), 供前端 u32/s32/f32 重解释
    } tx[kMaxPdoEntries];
};

/**
 * 单写者(RT) / 多读者 快照存储。
 * 写者每周期 publish 一次; 读者 read 时若撞上写入会自旋重试 (微秒级)。
 */
class SnapshotStore {
public:
    void publish(const Snapshot &src)
    {
        uint64_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_release);   // odd = 写入中
        buf_ = src;
        seq_.store(s + 2, std::memory_order_release);   // even = 完成
    }

    void read(Snapshot &dst) const
    {
        for (;;) {
            uint64_t s1 = seq_.load(std::memory_order_acquire);
            if (s1 & 1ULL) continue;                    // 写者正在进行
            dst = buf_;
            uint64_t s2 = seq_.load(std::memory_order_acquire);
            if (s1 == s2) return;                       // 读到一致快照
        }
    }

    /** 发布一个清零快照 (主站停止/关闭后调用, 让 status/slaves 不再显示旧的 OP 数据)。 */
    void publish_cleared()
    {
        uint64_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_release);
        buf_ = Snapshot{};   // 全 0: slave_count=0, op_count=0, link_up=0
        seq_.store(s + 2, std::memory_order_release);
    }

private:
    Snapshot buf_{};
    mutable std::atomic<uint64_t> seq_{0};
};

} // namespace ecat
