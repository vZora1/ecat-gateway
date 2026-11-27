/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    config.cpp
 * @brief   配置加载实现
 */
#include "config.hpp"

#include <fstream>
#include <sstream>

#include "hv/json.hpp"

namespace ecat {

namespace {

std::string read_file(const std::string &path)
{
    std::ifstream file(path);
    if (!file) return "";
    std::stringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

int get_int(const nlohmann::json &json, const char *key, int def)
{
    if (!json.is_object()) return def;
    auto iter = json.find(key);
    if (iter == json.end() || !iter->is_number()) return def;
    return iter->get<int>();
}

bool get_bool(const nlohmann::json &json, const char *key, bool def)
{
    if (!json.is_object()) return def;
    auto iter = json.find(key);
    if (iter == json.end() || !iter->is_boolean()) return def;
    return iter->get<bool>();
}

std::string get_str(const nlohmann::json &json, const char *key, const std::string &def)
{
    if (!json.is_object()) return def;
    auto iter = json.find(key);
    if (iter == json.end() || !iter->is_string()) return def;
    return iter->get<std::string>();
}

} // namespace

bool load_config(const std::string &path, Config &out)
{
    std::string text = read_file(path);
    if (text.empty()) return false;

    nlohmann::json json = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (json.is_discarded() || !json.is_object()) return false;

    if (json.contains("http")) {
        const auto &h = json["http"];
        out.listen  = get_str(h, "listen", out.listen);
        out.port    = get_int(h, "port", out.port);
        out.threads = get_int(h, "threads", out.threads);
    }
    if (json.contains("websocket")) {
        const auto &w = json["websocket"];
        out.ws_enable      = get_bool(w, "enable", out.ws_enable);
        out.ws_interval_ms = get_int(w, "default_interval_ms", out.ws_interval_ms);
    }
    if (json.contains("ethercat")) {
        const auto &e = json["ethercat"];
        out.master_index     = get_int(e, "master_index", out.master_index);
        out.default_mode     = get_str(e, "default_mode", out.default_mode);
        out.default_cycle_us = get_int(e, "default_cycle_us", out.default_cycle_us);
        out.op_timeout_ms    = get_int(e, "op_timeout_ms", out.op_timeout_ms);
        out.auto_rescan      = get_bool(e, "auto_rescan", out.auto_rescan);
        out.rescan_debounce_ms  = get_int(e, "rescan_debounce_ms", out.rescan_debounce_ms);
        out.rescan_cooldown_ms  = get_int(e, "rescan_cooldown_ms", out.rescan_cooldown_ms);
    }
    if (json.contains("esi")) {
        out.esi_dir       = get_str(json["esi"], "dir", out.esi_dir);
        out.esi_compat_mode = get_bool(json["esi"], "compat_mode", out.esi_compat_mode);
    }
    if (json.contains("rt")) {
        out.rt_cpu = get_int(json["rt"], "cpu", out.rt_cpu);
    }
    if (json.contains("webui")) {
        out.webui_dir = get_str(json["webui"], "dir", out.webui_dir);
    }
    if (json.contains("log")) {
        const auto &l = json["log"];
        out.log_file  = get_str(l, "file", out.log_file);
        out.log_level = get_int(l, "level", out.log_level);
    }
    return true;
}

bool save_esi_compat_mode(const std::string &path, bool enabled)
{
    if (path.empty()) return false;

    /* 保留文件原有其它键: 读 -> 改 esi.compat_mode -> 写回。
     * 少量关键场景 (WebUI 切换开关), 不追求保序/保缩进; 解析失败时退回
     * 只保留该键的最小文件, 至少让开关在重启后仍生效。 */
    nlohmann::json json;
    std::string text = read_file(path);
    if (!text.empty()) {
        json = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    }
    if (!json.is_object()) json = nlohmann::json::object();

    if (!json.contains("esi") || !json["esi"].is_object())
        json["esi"] = nlohmann::json::object();
    json["esi"]["compat_mode"] = enabled;

    std::ofstream file(path, std::ios::trunc);
    if (!file) return false;
    file << json.dump(2) << "\n";
    return (bool)file;
}

} // namespace ecat
