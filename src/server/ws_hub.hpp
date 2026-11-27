/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    ws_hub.hpp
 * @brief   WebSocket 订阅/广播
 */
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "hv/WebSocketServer.h"

namespace ecat {

class Engine;

class WsHub {
public:
    explicit WsHub(Engine &engine);
    ~WsHub();

    hv::WebSocketService *service() { return &svc_; }

    void start();
    void stop();

private:
    struct Sub {
        std::set<std::string> streams;
    };

    void loop();

    Engine &engine_;
    hv::WebSocketService svc_;
    std::mutex mtx_;
    std::map<WebSocketChannelPtr, Sub> channels_;
    std::thread th_;
    std::atomic<bool> stop_{false};
};

} // namespace ecat
