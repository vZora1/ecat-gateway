/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    ecat_rt.cpp
 * @brief   实时循环实现
 */

#include "ecat_rt.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>

namespace ecat {

/* 信号处理器内只允许操作 sig_atomic_t, bool 不保证原子性 */
static volatile std::sig_atomic_t g_running = 1;

/* 注: 作为网关库运行时, 信号由 main() 统一处理; 这里仅保留程序化停止。 */
void rt_loop_stop() { g_running = 0; }

/** 将当前线程绑定到指定 CPU, 返回绑定的 CPU 编号, -1 = 不绑定 */
static int bind_to_cpu(int cpu_id)
{
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(cpu_id, &cpuset);
    if (sched_setaffinity(0, sizeof(cpuset), &cpuset) == -1) {
        std::perror("sched_setaffinity");
        return -1;
    }
    return cpu_id;
}

bool rt_loop_run(EthercatMaster    &master,
                 int                cycle_us,
                 CycleCallback      on_cycle,
                 StatsCallback      on_stats)
{
    if (cycle_us < 50) {
        std::fprintf(stderr, "Min cycle: 50 µs\n");
        return false;
    }

    const int64_t cycle_ns = (int64_t)cycle_us * 1000L;
    /* cycle_us > 1s 时 1'000'000/cycle_us = 0, 取模会除零崩溃 */
    const int     report_every = std::max(1, 1'000'000 / cycle_us);

    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1)
        std::perror("mlockall");

    /* CPU affinity (safe on any CPU count):
     *   - no pinning by default; set config `rt.cpu` (→ ECAT_CPU env) to pin
     *   - ECAT_CPU overrides the default; negative = do not pin
     *   - if the requested core does not exist (e.g. tuned config on a 4-core
     *     board), fall back to the last core, then disable pinning if unknown
     */
    long cpu_count = sysconf(_SC_NPROCESSORS_ONLN);
    int  rt_cpu    = -1;

    if (const char *env = std::getenv("ECAT_CPU")) {
        int parsed_cpu = std::atoi(env);
        if (parsed_cpu >= 0) rt_cpu = parsed_cpu;
    }

    /* 越界保护: 指定的核不存在 → 回退到最后核 → 仍无效则禁用 */
    if (rt_cpu >= 0 && cpu_count > 0 && rt_cpu >= cpu_count) {
        std::fprintf(stderr,
                     "[WARN] CPU %d not available (%ld online), "
                     "fallback to CPU %ld\n", rt_cpu, cpu_count, cpu_count - 1);
        rt_cpu = (int)cpu_count - 1;
    }
    if (rt_cpu >= 0 && cpu_count <= 0)
        rt_cpu = -1;  // 无法检测 CPU 数, 不绑定

    /* CPU_SETSIZE 保护: CPU_SET 越界会写坏调用栈, 必须先校验 */
    if (rt_cpu >= CPU_SETSIZE) {
        std::fprintf(stderr,
                     "[WARN] CPU %d exceeds CPU_SETSIZE (%d) — "
                     "disabling affinity\n", rt_cpu, (int)CPU_SETSIZE);
        rt_cpu = -1;
    }

    if (rt_cpu >= 0)
        bind_to_cpu(rt_cpu);

    /* 保存调用线程原有调度策略, 退出时恢复 (避免 main 线程残留 RT 优先级) */
    int        old_policy = sched_getscheduler(0);
    sched_param old_param{};
    if (old_policy != -1)
        sched_getparam(0, &old_param);

    sched_param rt_param{};
    rt_param.sched_priority = 80;
    if (sched_setscheduler(0, SCHED_FIFO, &rt_param) == -1)
        std::perror("sched_setscheduler");

    /* 打印当前运行的 CPU (验证绑定) */
    int current_cpu = sched_getcpu();
    std::printf("RT thread on CPU %d%s\n", current_cpu,
                (rt_cpu >= 0) ? " (pinned)" : "");

    timespec wakeup{}, start_time{};
    clock_gettime(CLOCK_MONOTONIC, &wakeup);
    start_time = wakeup;

    uint64_t cycle_count          = 0;
    uint64_t overrun_count        = 0;
    int64_t  max_latency_ns       = 0;   // 每秒区间内最大唤醒延迟
    int64_t  global_max_lat_ns    = 0;   // 全程最大唤醒延迟
    int64_t  max_exec_ns          = 0;   // 全程最大单周期执行耗时
    int64_t  interval_max_exec_ns = 0;   // 每秒区间内最大单周期执行耗时
    g_running = 1;

    std::printf("RT loop: %d µs, %s mode\n", cycle_us,
                (master.mode() == Mode::DC) ? "DC" : "FreeRun");

    while (g_running) {

        /* 1. 精确周期睡眠 (归一化累加, 任意周期长度均安全) */
        wakeup.tv_nsec += cycle_ns;
        wakeup.tv_sec  += wakeup.tv_nsec / 1'000'000'000L;
        wakeup.tv_nsec %= 1'000'000'000L;
        int sleep_result = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
                                           &wakeup, nullptr);
        if (sleep_result && sleep_result != EINTR) {  // EINTR = 信号打断, 交由 g_running 判断
            std::perror("clock_nanosleep");
            break;
        }
        if (!g_running) break;

        /* 延迟测量 + 过载检测 */
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t latency_ns = (now.tv_sec - wakeup.tv_sec) * 1'000'000'000L
                             + (now.tv_nsec - wakeup.tv_nsec);
        if (latency_ns > max_latency_ns)    max_latency_ns    = latency_ns;
        if (latency_ns > global_max_lat_ns) global_max_lat_ns = latency_ns;

        if (latency_ns > cycle_ns) {
            /* 上一周期执行超时, 已错过截止时间:
               重新对齐时间基准, 避免连续追赶造成突发负载 */
            overrun_count++;
            wakeup = now;
        }

        /* 2. DC 应用时间 (DC 模式必须每周期设置, FreeRun 跳过) */
        if (master.mode() == Mode::DC) {
            uint64_t app_time_ns = (uint64_t)wakeup.tv_sec * 1'000'000'000ULL
                                   + (uint64_t)wakeup.tv_nsec;
            ecrt_master_application_time(master.raw_master(), app_time_ns);
        }

        /* 3. 收帧 */
        ecrt_master_receive(master.raw_master());

        /* 4. 处理 domain */
        for (int i = 0; i < master.slave_count(); i++) {
            if (master.raw_domain(i))
                ecrt_domain_process(master.raw_domain(i));
        }

        /* 5. 用户回调 */
        if (on_cycle)
            on_cycle(master, cycle_count);

        /* 6. DC 时钟同步 (DC 模式必须在 queue 之前完成) */
        if (master.mode() == Mode::DC) {
            ecrt_master_sync_reference_clock(master.raw_master());
            ecrt_master_sync_slave_clocks(master.raw_master());
        }

        /* 7. 输出排队 */
        for (int i = 0; i < master.slave_count(); i++) {
            if (master.raw_domain(i))
                ecrt_domain_queue(master.raw_domain(i));
        }

        /* 8. 发帧 */
        ecrt_master_send(master.raw_master());

        /* 单周期执行耗时统计 (含收帧→发帧全链路) */
        timespec done{};
        clock_gettime(CLOCK_MONOTONIC, &done);
        int64_t exec_ns = (done.tv_sec - now.tv_sec) * 1'000'000'000L
                          + (done.tv_nsec - now.tv_nsec);
        if (exec_ns > max_exec_ns)          max_exec_ns          = exec_ns;
        if (exec_ns > interval_max_exec_ns) interval_max_exec_ns = exec_ns;

        cycle_count++;

        /* 每秒: 交付统计快照 (回调内只允许拷贝, 禁止 IO/锁) */
        if (on_stats && (cycle_count % report_every == 0)) {
            RtStats st;
            st.cycle_count    = cycle_count;
            st.max_latency_us = (int)(max_latency_ns / 1000);
            st.max_exec_us    = (int)(interval_max_exec_ns / 1000);
            st.overrun_count  = overrun_count;
            on_stats(st);
            max_latency_ns       = 0;
            interval_max_exec_ns = 0;
        }
    }

    timespec end_time{};
    clock_gettime(CLOCK_MONOTONIC, &end_time);
    long total_s = end_time.tv_sec - start_time.tv_sec;
    if (total_s < 1) total_s = 1;

    std::printf("\nRT loop ended: %lu cycles in %ld s (avg %lu Hz)\n",
                (unsigned long)cycle_count, total_s,
                (unsigned long)(cycle_count / (uint64_t)total_s));
    std::printf("Max wakeup latency: %ld µs | max cycle exec: %ld µs | "
                "deadline overruns: %lu\n",
                (long)(global_max_lat_ns / 1000),
                (long)(max_exec_ns / 1000),
                (unsigned long)overrun_count);

    /* 恢复调用线程原有调度策略, 避免 main 线程残留 SCHED_FIFO */
    if (old_policy != -1 && sched_setscheduler(0, old_policy, &old_param) == -1)
        std::perror("sched_setscheduler (restore)");

    return true;
}

} // namespace ecat
