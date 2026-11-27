/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    config.hpp
 * @brief   运行配置
 */
#pragma once

#include <string>

namespace ecat {

struct Config {
    // http
    std::string listen   = "0.0.0.0";
    int         port     = 8080;
    int         threads  = 2;
    // websocket
    bool ws_enable         = true;
    int  ws_interval_ms    = 200;
    // ethercat
    int         master_index      = 0;
    std::string default_mode      = "freerun";   // freerun | dc
    int         default_cycle_us  = 1000;
    int         op_timeout_ms     = 15000;       // 重扫后总线扫描+OP 可能较慢
    // 热插拔自动加载: 检测到「新从站接入」(响应数增加) 时, 经 debounce 后
    // 自动重扫加载新从站 (重扫会短暂重置已有从站再自动拉起)。关闭则仅提示手动重扫。
    bool        auto_rescan       = true;
    int         rescan_debounce_ms = 3000;   // 检测到接入后等待的防抖时间
    int         rescan_cooldown_ms = 10000;  // 两次自动重扫之间的最小间隔
    // esi
    /** ESI directory. Relative paths are resolved against the process working
     *  directory, so a self-contained install tree can be moved freely. */
    std::string esi_dir           = "esi";
    /** 兼容性模式: 只按 Product Code + Serial 匹配 ESI (忽略设备名/vendor/
     *  revision/device_type)。可在 WebUI 顶部栏切换, 并回写到配置文件。 */
    bool        esi_compat_mode   = false;
    // rt
    /** CPU the RT thread is pinned to (-1 = no pinning). In production it is
     *  recommended to pin to an isolated core (kernel `isolcpus=<n>`), e.g. 3. */
    int         rt_cpu            = -1;
    // webui
    std::string webui_dir         = "webui";
    // log
    std::string log_file;
    int         log_level         = 2;           // 0=err 1=warn 2=info 3=debug
    /** 配置来源路径 (main 填入; WebUI 切换兼容性模式时回写此文件)。 */
    std::string config_path;
};

/** 从 JSON 文件加载配置, 失败返回 false (保持 out 的默认值)。 */
bool load_config(const std::string &path, Config &out);

/** 把 esi.compat_mode 写回配置文件 (保留其它键; 失败返回 false)。
 *  用于 WebUI 切换「兼容性模式」后持久化, 进程重启/重新上电仍生效。 */
bool save_esi_compat_mode(const std::string &path, bool enabled);

} // namespace ecat
