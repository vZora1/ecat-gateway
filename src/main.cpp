/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    main.cpp
 * @brief   ecatd entry point: config → engine → HTTP/WebSocket service → Web UI
 *
 * Runs on any Linux host/board that provides an IgH EtherCAT master
 * (libethercat userspace library + /dev/EtherCAT<n>). No board-specific code
 * lives here — deployment paths come from the config file / CLI.
 */
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "hv/HttpServer.h"

#include "common/config.hpp"
#include "common/log.hpp"
#include "engine/engine.hpp"
#include "server/http_api.hpp"
#include "server/ws_hub.hpp"

#ifndef ECAT_GATEWAY_VERSION
#define ECAT_GATEWAY_VERSION "dev"
#endif

using namespace ecat;

namespace {

volatile std::sig_atomic_t g_signal = 0;
void on_signal(int) { g_signal = 1; }

void print_usage(const char *prog)
{
    std::printf(
        "Usage: %s [options]\n"
        "\n"
        "Options:\n"
        "  --config <path>   Path to JSON config (default: config/ecat_gateway.json)\n"
        "  --version         Print version and exit\n"
        "  -h, --help        Print this help and exit\n",
        prog);
}

} // namespace

int main(int argc, char **argv)
{
    std::string cfg_path = "config/ecat_gateway.json";
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            cfg_path = argv[++i];
        } else if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("ecatd %s\n", ECAT_GATEWAY_VERSION);
            return 0;
        } else if (std::strcmp(argv[i], "-h") == 0 ||
                   std::strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    Config cfg;
    if (!load_config(cfg_path, cfg)) {
        std::fprintf(stderr, "[WARN] config not found: %s, using defaults\n", cfg_path.c_str());
    }
    cfg.config_path = cfg_path;   // WebUI 切兼容性模式时回写此文件
    log_init((LogLevel)cfg.log_level, cfg.log_file);
    LOG_I("ecatd starting (config=%s)", cfg_path.c_str());

    Engine engine(cfg);
    engine.start_thread();

    hv::HttpService router;
    register_http_api(router, engine);

    // 静态 Web UI (由 libhv 静态文件服务托管)
    router.Static("/", cfg.webui_dir.c_str());
    router.home_page = "index.html";

    WsHub hub(engine);

    hv::HttpServer server;
    server.registerHttpService(&router);
    server.ws = hub.service();
    server.setHost(cfg.listen.c_str());
    server.setPort(cfg.port);
    server.setThreadNum(cfg.threads < 1 ? 1 : cfg.threads);

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    if (server.start() != 0) {
        LOG_E("HTTP server failed to start on %s:%d", cfg.listen.c_str(), cfg.port);
        engine.shutdown();
        return 1;
    }
    if (cfg.ws_enable) hub.start();

    LOG_I("listening on http://%s:%d  (webui=%s)", cfg.listen.c_str(), cfg.port,
          cfg.webui_dir.c_str());

    while (!g_signal)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    LOG_I("shutting down ...");
    hub.stop();
    server.stop();
    engine.shutdown();
    LOG_I("ecatd exited");
    return 0;
}
