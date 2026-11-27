/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    codec.hpp
 * @brief   领域模型 ↔ JSON 编码 (REST 与 WebSocket 共用)
 */
#pragma once

#include <cstdio>
#include <ctime>
#include <string>

#include "hv/json.hpp"

#include "../engine/engine.hpp"
#include "../engine/pdo_util.hpp"

namespace ecat {

inline std::string fmt_index(uint16_t i)
{
    char b[16];
    std::snprintf(b, sizeof(b), "0x%04X", i);
    return b;
}

inline const char *al_state_str(uint8_t st)
{
    return (st & 8) ? "op" : (st & 4) ? "safeop" : (st & 2) ? "preop"
           : (st & 1) ? "init" : "unknown";
}

/** 32 位十六进制串 (如 0x00020001), 用于 ModuleIdent。 */
inline std::string fmt_ident(uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08X", v);
    return b;
}

inline nlohmann::json pdo_meta_json(const PdoMeta &m)
{
    nlohmann::json j{
        {"index",      fmt_index(m.index)},
        {"subindex",   m.subindex},
        {"name",       m.name},
        {"type",       pdo_type_str(m.type)},
        {"bit_length", m.bit_length},
        {"size_bytes", m.size_bytes},
        {"pdo_index",  fmt_index(m.pdo_index)},
        {"pdo_name",   m.pdo_name},
        {"type_locked", m.type_locked},
        {"direction",  m.is_rx ? "rx" : "tx"},
    };
    // 模块化设备: 该参数所属模块 (0/空 = 设备级公共参数)
    if (m.module_ident != 0) {
        j["module_ident"] = fmt_ident(m.module_ident);
        j["module_name"]  = m.module_name;
    }
    return j;
}

inline nlohmann::json slave_meta_json(const SlaveMeta &s)
{
    nlohmann::json rx = nlohmann::json::array();
    nlohmann::json tx = nlohmann::json::array();
    for (const auto &m : s.rx) rx.push_back(pdo_meta_json(m));
    for (const auto &m : s.tx) tx.push_back(pdo_meta_json(m));

    // 模块化设备 Profile: 槽位定义 + 模块库 + 当前配置
    nlohmann::json slots = nlohmann::json::array();
    for (const auto &sl : s.slots) {
        nlohmann::json idents = nlohmann::json::array();
        for (uint32_t id : sl.module_idents) idents.push_back(fmt_ident(id));
        nlohmann::json defaults = nlohmann::json::array();
        for (uint32_t id : sl.default_idents) defaults.push_back(fmt_ident(id));
        slots.push_back({
            {"name",          sl.name},
            {"min_instances", sl.min_instances},
            {"max_instances", sl.max_instances},
            {"module_idents", std::move(idents)},
            {"default_idents", std::move(defaults)},
        });
    }
    nlohmann::json mods = nlohmann::json::array();
    for (const auto &md : s.modules)
        mods.push_back({{"ident", fmt_ident(md.ident)}, {"name", md.name}});
    nlohmann::json slot_cfg = nlohmann::json::array();
    for (uint32_t id : s.slot_config) slot_cfg.push_back(fmt_ident(id));

    return nlohmann::json{
        {"position",    s.position},
        {"alias",       s.alias},
        {"name",        s.name},
        {"vendor_id",   s.vendor_id},
        {"product_code", s.product_code},
        {"revision",    s.revision_number},
        {"serial",      s.serial_number},
        {"device_type", s.device_type},
        {"pdo_count",   s.pdo_count},
        {"esi_file",    s.esi_file},
        {"rx",          std::move(rx)},
        {"tx",          std::move(tx)},
        {"slots",       std::move(slots)},
        {"modules",     std::move(mods)},
        {"slot_config", std::move(slot_cfg)},
    };
}

inline nlohmann::json layout_json(const Layout &layout)
{
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &s : layout.slaves) arr.push_back(slave_meta_json(s));
    return arr;
}

/** TxPDO 值按从站分组的 JSON。 */
inline nlohmann::json snapshot_tx_json(const Snapshot &s)
{
    nlohmann::json j;
    j["cycle"]        = s.cycle;
    j["timestamp_us"] = s.timestamp_us;

    std::vector<nlohmann::json> per_slave(s.slave_count, nlohmann::json::array());
    for (int i = 0; i < s.tx_count; i++) {
        const auto &tx_value = s.tx[i];
        if (tx_value.slave >= per_slave.size()) continue;
        per_slave[tx_value.slave].push_back(nlohmann::json{
            {"index",    fmt_index(tx_value.index)},
            {"subindex", tx_value.subindex},
            {"type",     pdo_type_str((PdoType)tx_value.type)},
            {"value",    tx_value.value},
            {"raw",      tx_value.raw},
        });
    }

    nlohmann::json slaves = nlohmann::json::array();
    for (int i = 0; i < s.slave_count; i++) {
        slaves.push_back(nlohmann::json{
            {"position", i},
            {"tx",       std::move(per_slave[i])},
        });
    }
    j["slaves"] = std::move(slaves);
    return j;
}

/** 主站状态 JSON (读引擎原子量 + 快照)。 */
inline nlohmann::json status_json(Engine &e)
{
    Snapshot s;
    e.read_snapshot(s);

    const char *state = e.state() == 2 ? "running" : e.state() == 1 ? "scanned" : "stopped";
    nlohmann::json j;
    j["state"]       = state;
    j["mode"]        = e.dc_mode() ? "dc" : "freerun";
    j["cycle_us"]    = e.cycle_us();
    j["slave_count"] = e.slave_count();
    j["op_count"]    = s.op_count;
    j["link_up"]     = s.link_up != 0;
    j["uptime_s"]    = (e.state() == 2)
                           ? std::max<int64_t>(0, (int64_t)::time(nullptr) - e.start_time_s())
                           : 0;
    // 长操作状态 (启动/重启/重扫): 前端据此显示「正在启动中…」覆盖层
    const int op = e.op_state();
    j["op"] = nlohmann::json{
        {"state",   op == 2 ? "rescanning" : op == 3 ? "restarting"
                   : op == 1 ? "starting" : "idle"},
        {"since_s", op != 0
                        ? std::max<int64_t>(0, (int64_t)::time(nullptr) - e.op_start_s())
                        : 0},
    };
    j["stats"] = nlohmann::json{
        {"max_latency_us", s.max_latency_us},
        {"max_exec_us",    s.max_exec_us},
        {"overrun_count",  s.overrun_count},
    };
    // ESI 匹配模式 (顶部栏开关回显): true = 兼容性模式 (仅 Product Code + Serial)
    j["esi_compat_mode"] = e.esi_compat_mode();

    nlohmann::json slaves = nlohmann::json::array();
    for (int i = 0; i < s.slave_count; i++) {
        slaves.push_back(nlohmann::json{
            {"position", i},
            {"al_state", al_state_str(s.slaves[i].al_state)},
            {"online",   s.slaves[i].online != 0},
        });
    }
    j["slaves"] = std::move(slaves);
    j["responding"] = e.responding_count();
    j["attach_events"] = e.attach_events();   // 新从站接入事件计数 (前端提示手动重扫)
    j["auto_rescan"] = e.cfg().auto_rescan;   // 热插拔自动加载开关 (前端据此显示提示文案)
    return j;
}

} // namespace ecat
