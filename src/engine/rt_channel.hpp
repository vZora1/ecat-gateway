/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    rt_channel.hpp
 * @brief   RT 线程 → 监控线程 的无锁消息通道
 *
 * 设计目标: RT 线程 (生产者) 只做 O(1) 无锁操作与非阻塞 syscall,
 *           监控线程 (消费者) 负责全部打印/IO, 互不影响实时性。
 *
 *   SpScQueue<T, N>: 单生产者-单消费者环形队列 (容量须为 2 的幂).
 *                     push 仅在队列满时丢弃消息 (监控停顿超过 N 秒才会发生;
 *                     可接受的降级: 丢报告总好过阻塞 RT 线程).
 *   EventNotify:     eventfd 封装. 生产者 notify() 为非阻塞写,
 *                    消费者用 poll(fd, timeout) 等待唤醒.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <sys/eventfd.h>
#include <unistd.h>

namespace ecat {

template <typename T, size_t N>
class SpScQueue {
    static_assert(N > 0 && (N & (N - 1)) == 0,
                  "capacity must be a power of two");

public:
    /** 生产者调用. 队列满时返回 false (消息被丢弃), 并累计丢弃计数. */
    bool push(T &&item)
    {
        const size_t t = tail_.load(std::memory_order_relaxed);
        const size_t h = head_.load(std::memory_order_acquire);
        if (t - h >= N) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        buf_[t & (N - 1)] = std::move(item);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    /** 消费者调用. 队列空时返回 false. */
    bool pop(T &out)
    {
        const size_t h = head_.load(std::memory_order_relaxed);
        const size_t t = tail_.load(std::memory_order_acquire);
        if (t == h) return false;
        out = std::move(buf_[h & (N - 1)]);
        buf_[h & (N - 1)] = T{};  // 复位槽位 (其中 std::string 的堆内存在消费者侧释放)
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

    /** 累计被丢弃的消息数 (监控线程跟不上 RT 线程时增长). */
    uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::array<T, N> buf_{};
    std::atomic<size_t> head_{0};  // 消费者下标
    std::atomic<size_t> tail_{0};  // 生产者下标
    std::atomic<uint64_t> dropped_{0};  // push 时队列满丢弃的消息数
};

class EventNotify {
public:
    EventNotify() : fd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}
    ~EventNotify() { if (fd_ >= 0) ::close(fd_); }

    EventNotify(const EventNotify &)            = delete;
    EventNotify &operator=(const EventNotify &) = delete;

    /** 生产者调用: 计数 +1 唤醒消费者. 非阻塞, 计数器满时静默忽略. */
    void notify()
    {
        if (fd_ < 0) return;
        uint64_t one = 1;
        (void)::write(fd_, &one, sizeof(one));
    }

    /** 消费者调用: 清空计数器 (仅作唤醒提示, 消息本身在队列里). */
    void clear()
    {
        if (fd_ < 0) return;
        uint64_t v;
        while (::read(fd_, &v, sizeof(v)) == (ssize_t)sizeof(v)) {}
    }

    int fd() const { return fd_; }

private:
    int fd_ = -1;
};

} // namespace ecat
