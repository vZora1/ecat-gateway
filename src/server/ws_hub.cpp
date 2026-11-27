/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    ws_hub.cpp
 * @brief   WebSocket 订阅/广播实现
 */
#include "ws_hub.hpp"

#include <chrono>
#include <exception>
#include <vector>

#include "codec.hpp"
#include "../engine/engine.hpp"
#include "../common/log.hpp"

namespace ecat {

WsHub::WsHub(Engine &engine) : engine_(engine)
{
    svc_.onopen = [this](const WebSocketChannelPtr &ch, const HttpRequestPtr &) {
        std::lock_guard<std::mutex> lk(mtx_);
        channels_[ch] = Sub{{"pdo", "status", "events"}};
    };
    svc_.onmessage = [this](const WebSocketChannelPtr &ch, const std::string &msg) {
        nlohmann::json j = nlohmann::json::parse(msg, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return;
        if (j.value("type", "") != "subscribe") return;

        std::set<std::string> streams;
        if (j.contains("streams") && j["streams"].is_array()) {
            for (const auto &x : j["streams"])
                if (x.is_string()) streams.insert(x.get<std::string>());
        }
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = channels_.find(ch);
        if (it != channels_.end()) it->second.streams = std::move(streams);
    };
    svc_.onclose = [this](const WebSocketChannelPtr &ch) {
        std::lock_guard<std::mutex> lk(mtx_);
        channels_.erase(ch);
    };
}

WsHub::~WsHub()
{
    stop();
}

void WsHub::start()
{
    th_ = std::thread([this] { loop(); });
}

void WsHub::stop()
{
    stop_.store(true);
    if (th_.joinable()) th_.join();
}

void WsHub::loop()
{
    int interval = engine_.cfg().ws_interval_ms;
    if (interval < 50) interval = 50;

    while (!stop_.load()) {
        try {
            /* 先统计各流是否有订阅者: 无订阅者时跳过快照拷贝与 JSON 序列化
             * (每 200ms 一次 12KB+ 的 seqlock 拷贝 + 序列化, 空转浪费可观)。 */
            bool want_pdo = false, want_status = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                for (const auto &channel_pair : channels_) {
                    for (const auto &st : channel_pair.second.streams) {
                        if (st == "pdo") want_pdo = true;
                        else if (st == "status") want_status = true;
                    }
                }
            }
            if (!want_pdo && !want_status) {
                std::this_thread::sleep_for(std::chrono::milliseconds(interval));
                continue;
            }

            std::string pdo_msg, status_msg;
            if (want_pdo) {
                Snapshot s;
                engine_.read_snapshot(s);
                pdo_msg = nlohmann::json{
                    {"type", "pdo"}, {"data", snapshot_tx_json(s)}}.dump();
            }
            if (want_status) {
                status_msg = nlohmann::json{
                    {"type", "status"}, {"data", status_json(engine_)}}.dump();
            }

            /* 发送过程中收集故障通道, 循环结束后统一移除 —— 不能在遍历
             * channels_ 的同时 erase (迭代器失效, 未定义行为)。 */
            std::lock_guard<std::mutex> lk(mtx_);
            std::vector<WebSocketChannelPtr> dead;
            for (auto &channel_pair : channels_) {
                for (const auto &st : channel_pair.second.streams) {
                    try {
                        if (st == "pdo" && !pdo_msg.empty())
                            channel_pair.first->send(pdo_msg);
                        else if (st == "status" && !status_msg.empty())
                            channel_pair.first->send(status_msg);
                    } catch (const std::exception &e) {
                        LOG_E("WebSocket send failed: %s", e.what());
                        dead.push_back(channel_pair.first);
                        break;
                    }
                }
            }
            for (const auto &ch : dead)
                channels_.erase(ch);
        } catch (const std::exception &e) {
            LOG_E("WebSocket loop error: %s", e.what());
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(interval));
    }
}

} // namespace ecat
