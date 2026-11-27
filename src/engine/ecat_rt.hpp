/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    ecat_rt.hpp
 * @brief   实时循环 C++ 封装
 */

#pragma once

#include "ecat_master.hpp"
#include <cstdint>
#include <functional>

namespace ecat {

using CycleCallback = std::function<void(EthercatMaster &, uint64_t cycle)>;

/** 每秒统计快照 (由 RT 循环产生, 通过回调交付) */
struct RtStats {
    uint64_t cycle_count    = 0;  /**< 当前周期计数 */
    int      max_latency_us = 0;  /**< 本区间最大唤醒延迟 [µs] */
    int      max_exec_us    = 0;  /**< 本区间最大单周期执行耗时 [µs] */
    uint64_t overrun_count  = 0;  /**< 累计截止时间过载次数 */
};

/**
 * 统计回调: 每秒在 RT 线程中调用一次.
 * ★ 运行在 RT 上下文中: 禁止 IO/锁/内存分配, 只允许把数据拷贝
 *   进无锁快照通道 (如 SpScQueue), 交给监控线程打印.
 */
using StatsCallback = std::function<void(const RtStats &)>;

/**
 * @brief 启动 RT 循环 (阻塞, Ctrl+C 退出)
 * @param master      已配置+激活的主站
 * @param cycle_us    周期 [µs] (≥50)
 * @param on_cycle    每周期回调 (receive → process → on_cycle → queue → send),
 *                    禁止 IO/锁/分配
 * @param on_stats    每秒统计回调 (RT 上下文, 只允许拷贝快照, 见 StatsCallback)
 * @return true = 正常启动并退出; false = 参数非法, 循环未运行
 *
 * 退出时会恢复调用线程原有的调度策略, 不会残留 SCHED_FIFO.
 */
bool rt_loop_run(EthercatMaster    &master,
                 int                cycle_us,
                 CycleCallback      on_cycle,
                 StatsCallback      on_stats = {});

/**
 * @brief 请求 RT 循环正常退出 (代码调用, 不走信号)
 *        下一周期结束后 rt_loop_run 返回
 */
void rt_loop_stop();

} // namespace ecat
