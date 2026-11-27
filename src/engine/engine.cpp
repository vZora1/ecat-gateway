/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    engine.cpp
 * @brief   EtherCAT 引擎实现
 */
#include "engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <algorithm>
#include <unistd.h>
#include <stdexcept>

#include "igh_ioctl.hpp"
#include "pdo_util.hpp"
#include "esi_to_sii.hpp"
#include "../common/log.hpp"

namespace ecat {

namespace {

uint64_t now_us()
{
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

uint64_t now_ms()
{
    return now_us() / 1000ULL;
}

uint8_t al_state_from_str(const std::string &s)
{
    if (s == "init")   return 1;
    if (s == "preop")  return 2;
    if (s == "safeop") return 4;
    if (s == "op")     return 8;
    return 0;
}

} // namespace

Engine::Engine(const Config &cfg)
    : cfg_(cfg), esi_(cfg.esi_dir)
{
    cycle_us_ = cfg.default_cycle_us;
    mode_     = (cfg.default_mode == "dc") ? 1 : 0;
    /* ESI 匹配模式 (兼容性模式只看 Product Code + Serial): 配置决定初始值,
     * WebUI 可在运行期切换 (下次构建布局/启动主站时生效)。 */
    esi_.set_match_mode(cfg.esi_compat_mode ? EsiMatchMode::Compat : EsiMatchMode::Identity);
    if (cfg.rt_cpu >= 0) {
        // 覆盖模板的 CPU 亲和默认值 (ECAT_CPU 环境变量)
        setenv("ECAT_CPU", std::to_string(cfg.rt_cpu).c_str(), 1);
    }
}

Engine::~Engine()
{
    shutdown();
}

void Engine::start_thread()
{
    esi_.rescan();
    th_ = std::thread([this] { thread_main(); });
}

void Engine::shutdown()
{
    bool expected = false;
    if (!shutdown_.compare_exchange_strong(expected, true)) return;

    // 让 RT 循环退出
    stop_requested_.store(true);
    cmd_cv_.notify_all();

    if (th_.joinable()) th_.join();
    if (rt_th_.joinable()) rt_th_.join();
    if (name_th_.joinable()) {
        name_gen_.fetch_add(1);
        /* 与识别线程同理: SDO 字典读取可能阻塞, detach 避免卡主流程 */
        name_th_.detach();
    }
    if (ident_th_.joinable()) {
        ident_gen_.fetch_add(1);
        /* 识别线程可能阻塞在内核 SDO 上传 (从站 CoE 异常时 ioctl 长时间
         * 挂起, 甚至 D 状态不可杀); join 会卡死主流程 (rescan/stop/烧录)。
         * 改 detach: ioctl 返回后线程检查 ident_gen 自行退出。 */
        ident_th_.detach();
    }

    master_.close();
    state_ = 0;
}

nlohmann::json Engine::command(const std::string &op, const nlohmann::json &params)
{
    Command command;
    command.op     = op;
    command.params = params;
    std::future<nlohmann::json> fut = command.promise.get_future();
    {
        std::lock_guard<std::mutex> lock(cmd_mtx_);
        cmd_q_.push_back(std::move(command));
    }
    cmd_cv_.notify_one();
    return fut.get();
}

Layout Engine::layout_copy() const
{
    std::lock_guard<std::mutex> lock(layout_mtx_);
    return layout_;
}

bool Engine::slave_mismatch(int pos) const
{
    std::lock_guard<std::mutex> lock(slave_mismatch_mtx_);
    return slave_mismatch_.count(pos) != 0;
}

bool Engine::slave_esi_missing(int pos) const
{
    std::lock_guard<std::mutex> lock(esi_missing_mtx_);
    return esi_missing_.count(pos) != 0;
}

bool Engine::esi_compat_mode() const
{
    return esi_.match_mode() == EsiMatchMode::Compat;
}

void Engine::set_esi_compat_mode(bool enabled, bool persist)
{
    esi_.set_match_mode(enabled ? EsiMatchMode::Compat : EsiMatchMode::Identity);
    LOG_I("ESI 匹配模式切换为 %s (%s)", enabled ? "兼容性 (仅 Product Code + Serial)"
                                                 : "身份 (设备名 + vendor/product/revision)",
          persist ? "并写入配置文件" : "仅本次运行");
    if (persist && !cfg_.config_path.empty()) {
        if (!save_esi_compat_mode(cfg_.config_path, enabled))
            LOG_W("兼容性模式写入配置失败: %s", cfg_.config_path.c_str());
    }
}

void Engine::set_slave_warning(int pos, const std::string &w)
{
    std::lock_guard<std::mutex> lock(slave_warn_mtx_);
    if (pos < 0) return;
    if ((int)slave_warnings_.size() <= pos) slave_warnings_.resize((size_t)pos + 1);
    for (const auto &x : slave_warnings_[(size_t)pos])
        if (x == w) return;   // 去重
    slave_warnings_[(size_t)pos].push_back(w);
}

void Engine::clear_slave_warnings()
{
    std::lock_guard<std::mutex> lock(slave_warn_mtx_);
    slave_warnings_.clear();
}

std::vector<std::string> Engine::slave_warnings(int pos) const
{
    std::lock_guard<std::mutex> lock(slave_warn_mtx_);
    if (pos < 0 || pos >= (int)slave_warnings_.size()) return {};
    return slave_warnings_[(size_t)pos];
}

/** 标记长操作开始 (1=启动 2=重扫 3=重启), 供 /status 与 WS 状态流提示前端。 */
void Engine::begin_long_op(int kind)
{
    op_state_.store(kind, std::memory_order_relaxed);
    op_start_s_.store((int64_t)::time(nullptr), std::memory_order_relaxed);
}

void Engine::end_long_op()
{
    op_state_.store(0, std::memory_order_relaxed);
}

void Engine::thread_main()
{
    for (;;) {
        Command command;
        bool has_cmd = false;
        {
            std::unique_lock<std::mutex> lock(cmd_mtx_);
            // 500ms 超时: 命令到来立即处理, 空闲时周期性检查自动重扫
            if (cmd_cv_.wait_for(lock, std::chrono::milliseconds(500),
                                 [this] { return shutdown_.load() || !cmd_q_.empty(); })) {
                if (shutdown_.load() && cmd_q_.empty()) break;
                command = std::move(cmd_q_.front());
                cmd_q_.pop_front();
                has_cmd = true;
            }
        }

        if (has_cmd) {
            nlohmann::json result;
            /* 手动命令 (start/stop/restart/rescan 等) = 新运行周期, 允许
             * 再次触发「隔离后自动重启」 */
            isolate_restart_done_ = false;
            if (command.op == "start") {
                begin_long_op(1);
                do_start(command.params, result);
                end_long_op();
            } else if (command.op == "stop") {
                do_stop(result);
            } else if (command.op == "estop") {
                do_estop(result);
            } else if (command.op == "restart" || command.op == "mode" || command.op == "cycle") {
                begin_long_op(3);   // 重启/切模式/改周期 = 停 + 启
                do_stop(result);
                if (result["code"] == 0)
                    do_start(command.params, result);
                end_long_op();
            } else if (command.op == "rescan") {
                begin_long_op(2);
                do_rescan(result);
                end_long_op();
            } else if (command.op == "pdo_write") {
                do_pdo_write(command.params, result);
            } else if (command.op == "slave_state") {
                do_slave_state(command.params, result);
            } else if (command.op == "esi_apply") {
                do_slave_esi_apply(command.params, result);
            } else if (command.op == "eeprom_format") {
                do_slave_eeprom_format(command.params, result);
            } else if (command.op == "slots_apply") {
                do_slave_slots_apply(command.params, result);
            } else {
                result = err_json(1001, "unknown op: " + command.op);
            }

            command.promise.set_value(std::move(result));
        } else {
            // 空闲超时: 检查拓扑变化 → 按策略自动重扫
            check_auto_rescan();
            // 空闲时: 从站状态稳定性监控 (状态频繁变化 → 降级隔离)
            check_slave_stability();

            /* 读取从站别名寄存器 0x0012 (Configured Station Alias)。
             * 必须等到 RT 循环已稳定发报 (cycle>20) 才做, 否则 ioctl 会阻塞
             * 在 D 状态 (见 do_start 里置标志处的说明)。 */
            if (alias_refresh_pending_.load(std::memory_order_relaxed) &&
                state_.load() == 2) {
                Snapshot snap;
                read_snapshot(snap);
                if (snap.cycle > 20) {
                    alias_refresh_pending_.store(false, std::memory_order_relaxed);
                    refresh_slave_aliases();
                }
            }
        }
    }
}

/** 从站状态稳定性监控:
 *  从站在 ~5s 窗口内状态变化 ≥4 次 → 判定为不稳定 (常见于固件/XML/CoE
 *  数据不规范, 或 PDO 配置与固件不匹配), 将该从站降级 PREOP 隔离:
 *  - 不参与 process data (最低限度安全运行)
 *  - 持续阻止其进 OP (防止主站/用户重新拉 OP 后又乱跳)
 *  - 其它从站不受影响照常 OP
 */
void Engine::check_slave_stability()
{
    if (state_.load() != 2) return;

    const int64_t now = now_ms();
    Snapshot snap;
    store_.read(snap);

    if ((int)stab_last_state_.size() != snap.slave_count) {
        stab_last_state_.assign((size_t)snap.slave_count, 0xff);
        stab_changes_.assign((size_t)snap.slave_count, 0);
        stab_window_start_ = now;
    }

    /* ESI 未找到的从站被我们主动按在 PREOP, 而主站 FSM 会反复尝试拉它进 OP,
     * 其 AL 状态必然震荡 —— 这是「我们主动保持」的结果, 不是从站不稳定。
     * 因此这类从站不参与稳定性判定 (否则会被误判隔离并触发自动重启)。 */
    const std::set<int> esi_held = esi_missing_snapshot();

    for (int i = 0; i < snap.slave_count; i++) {
        uint8_t al_state = snap.slaves[i].al_state;
        if (esi_held.count(i)) {
            /* 该从站由「ESI 未找到」这条独立路径保持 PREOP; 顺手清掉可能残留的
             * 「不稳定隔离」标记 —— unstable_ 是永久粘性的 (隔离后重启仍保留),
             * 若不清掉, 用户上传 ESI 后该从站仍会被永久隔离在 PREOP。 */
            unstable_.erase(i);
            stab_last_state_[(size_t)i] = al_state;
            stab_changes_[(size_t)i] = 0;
            continue;
        }
        if (stab_last_state_[(size_t)i] != 0xff &&
            al_state != stab_last_state_[(size_t)i]) {
            stab_changes_[(size_t)i]++;
        }
        stab_last_state_[(size_t)i] = al_state;
    }

    if (now - stab_window_start_ >= 5000) {
        for (int i = 0; i < snap.slave_count; i++) {
            if (esi_held.count(i)) {
                stab_changes_[(size_t)i] = 0;
                continue;
            }
            if (stab_changes_[(size_t)i] >= 4 && !unstable_.count(i)) {
                unstable_.insert(i);
                set_slave_warning(i,
                    "从站状态频繁变化 (固件/XML/CoE 数据可能不规范), 已降级 PREOP 隔离");
                std::string err_msg;
                igh_request_state(cfg_.master_index, (uint16_t)i, 2, err_msg);
                LOG_W("slave %d state unstable (%d changes/5s) — 已降级 PREOP 隔离%snap",
                      i, stab_changes_[(size_t)i],
                      err_msg.empty() ? "" : (", 降级失败: " + err_msg).c_str());
            }
            stab_changes_[(size_t)i] = 0;
        }
        stab_window_start_ = now;
    }

    /* 已隔离从站: 持续阻止进 OP (状态高于 PREOP 时再降) */
    for (int i : unstable_) {
        if (i >= snap.slave_count) continue;
        if (snap.slaves[i].al_state > 2) {
            std::string err_msg;
            igh_request_state(cfg_.master_index, (uint16_t)i, 2, err_msg);
        }
    }

    /* ESI 文件未找到的从站: 保持在 PREOP。主机制是 setup_pdos_all 里**完全不给
     * 这类从站配置 PDO** —— IgH 的 FSM 没有 sync manager 可配, 自然停在 PREOP,
     * 不会进 OP(实测 AL 状态稳定, 从站状态灯规律闪烁)。
     * 这里只是一道安全网: 万一 FSM 仍把它拉高了(如固件自行分配 PDO), 就按回去。
     * 正常情况该分支不会触发 (状态始终 ≤ PREOP, 零额外 ioctl)。 */
    for (int i : esi_held) {
        if (i >= snap.slave_count) continue;
        if (snap.slaves[i].al_state > 2) {
            std::string err_msg;
            if (!igh_request_state(cfg_.master_index, (uint16_t)i, 2, err_msg))
                LOG_W("esi missing: slave %d -> PREOP failed: %s", i, err_msg.c_str());
        }
    }

    /* 有从站被隔离且存在未能进 OP 的从站时, 自动重启主站一次:
     * 隔离后主站 FSM 不再被问题从站的 CoE 异常阻塞, 正常从站 (如被连带
     * 拖乱的本体正常从站) 有机会重新完成 fsm_pdo_read 并以固件 PDO 配置
     * 进 OP; 被隔离从站会在重启后被继续降级 (unstable_ 保留)。
     * 只自动重启一次, 避免反复重启循环。
     * 注意: 期望 OP 数须扣掉被有意保持在 PREOP 的从站 (ESI 未找到), 否则
     * 「op_count < slave_count」恒为真, 每次用户命令后都会白白重启一次。 */
    const int expected_op = std::max(0, (int)snap.slave_count - (int)esi_held.size());
    if (!unstable_.empty() && !isolate_restart_done_ &&
        snap.op_count < expected_op) {
        isolate_restart_done_ = true;
        LOG_W("slave(s) isolated, restarting master once to let healthy slaves reach OP");
        nlohmann::json rescan_params;
        begin_long_op(2);   // 自动重扫同样耗时, 前端提示
        do_rescan(rescan_params);
        end_long_op();
    }
}

/** 拓扑变化处理策略:
 *  - 拔线 (dir=1): 不重扫 —— 前端将对应从站标为离线并提示手动重扫, 其余从站不受影响。
 *  - 新从站接入 (dir=2, 响应数增加): 若 cfg_.auto_rescan, 经 debounce 后自动重扫加载;
 *    重扫结束后前端通过 op 状态自动刷新。debounce/cooldown 防「重扫风暴」。
 *  - 链路抖动 (dir=3, 响应数未变): 仅提示, 不自动重扫。
 *
 * 说明: IgH 无法做到「零扰动」热加载 —— 自动重扫会短暂把已有从站拉回 INIT
 * 再自动拉起 (约 1~2s), 但全程无需人工干预, 已是 IgH 架构下的最优自动加载。
 */
void Engine::check_auto_rescan()
{
    if (state_.load() != 2) {
        topo_changed_.store(false, std::memory_order_relaxed);
        attach_pending_ = false;
        return;
    }

    /* 状态切换后的抑制窗口内: 忽略拓扑事件。状态切换 (igh_request_state) 会
     * 触发 FSM 重配, 响应数波动, 若此时误判热插拔会触发重扫打断切换。 */
    if ((int64_t)now_ms() < suppress_auto_rescan_until_ms_.load(std::memory_order_relaxed)) {
        topo_changed_.store(false, std::memory_order_relaxed);
        topo_event_dir_.store(0, std::memory_order_relaxed);
        attach_pending_ = false;
        return;
    }

    const bool changed = topo_changed_.exchange(false, std::memory_order_relaxed);
    if (changed) {
        const int dir = topo_event_dir_.exchange(0, std::memory_order_relaxed);
        if (dir == 1) {
            LOG_W("slave disconnect detected — 保留子页面并提示手动重扫, 不自动重启总线");
        } else if (dir == 2) {
            if (cfg_.auto_rescan) {
                if (!attach_pending_) {
                    attach_pending_ = true;
                    attach_detected_ms_ = now_ms();
                    LOG_I("new slave attached — 将在 %d ms 后自动重扫加载新从站",
                          cfg_.rescan_debounce_ms);
                }
            } else {
                LOG_W("new slave attached — auto_rescan 关闭, 需手动「重新扫描」加载新从站");
            }
        } else if (dir == 4) {
            // 整条总线断电后恢复: 与「新从站接入」同样经 debounce/cooldown 自动重扫,
            // 重新加载全部从站 (修复主站 FSM 原地重配失败导致从站卡 INIT)。
            if (cfg_.auto_rescan) {
                if (!attach_pending_) {
                    attach_pending_ = true;
                    attach_detected_ms_ = now_ms();
                    LOG_I("bus recovery — 将在 %d ms 后自动重扫重新加载全部从站",
                          cfg_.rescan_debounce_ms);
                }
            } else {
                LOG_W("bus recovery — auto_rescan 关闭, 需手动「重新扫描」加载从站");
            }
        } else if (dir == 3) {
            LOG_W("link event detected (响应数未变) — 仅提示, 不自动重扫");
        }
    }

    /* debounce + cooldown 判定 (即使本拍无新事件, 也要处理上一拍挂起的接入) */
    if (attach_pending_) {
        const int64_t now = now_ms();
        const bool debounced = (now - attach_detected_ms_ >= (int64_t)cfg_.rescan_debounce_ms);
        const bool cooled    = (now - last_auto_rescan_ms_ >= (int64_t)cfg_.rescan_cooldown_ms);
        if (debounced && cooled) {
            attach_pending_ = false;
            last_auto_rescan_ms_ = now;
            LOG_I("auto rescan to load newly attached slave (debounce=%dms, cooldown=%dms)",
                  cfg_.rescan_debounce_ms, cfg_.rescan_cooldown_ms);
            nlohmann::json rp;
            begin_long_op(2);
            do_rescan(rp);
            end_long_op();
            if (rp.value("code", 0) != 0) {
                LOG_W("auto rescan failed: %s", rp.value("message", "").c_str());
                // 自动重扫失败会把原有从站也停掉; 尽力恢复运行, 避免比不自动重扫更糟
                restore_after_stop(true);
            }
        }
    }
}

void Engine::do_start(const nlohmann::json &params, nlohmann::json &out)
{
    if (state_.load() == 2) {
        out = err_json(1003, "master already running");
        return;
    }

    // 新一次启动会重建 domain (输出从 0 开始), 已下发值缓存随之失效
    clear_rx_value_cache();

    std::string mode_str  = params.value("mode", dc_mode() ? "dc" : "freerun");
    int         cycle_us_val = params.value("cycle_us", cycle_us_.load());
    if (mode_str != "freerun" && mode_str != "dc") {
        out = err_json(1001, "invalid mode (must be 'freerun' or 'dc')");
        return;
    }
    if (cycle_us_val < 50 || cycle_us_val > 1000000) {
        out = err_json(1001, "cycle_us out of range [50, 1000000]");
        return;
    }

    Mode run_mode = (mode_str == "dc") ? Mode::DC : Mode::FreeRun;
    mode_    = (int)run_mode;
    cycle_us_ = cycle_us_val;

    stop_requested_.store(false);
    estop_.store(false);

    if (!master_.open(run_mode, cfg_.master_index)) {
        state_ = 0;
        out = err_json(1004,
                "open master failed (check the IgH master device /dev/EtherCAT<n> is up "
                "and at least one slave is connected)");
        return;
    }

    /* 等待从站 PDO 分配信息就绪 + 配置 + 激活, 整体可重试:
     * IgH 扫描时通过 CoE 读取固件 PDO 分配 (fsm_pdo_read) 并覆盖 SII 的 PDO;
     * 若某从站 CoE 异常 (如新接入从站的 SDO 字典超时) 阻塞了主站 FSM,
     * 其它从站的 fsm_pdo_read 可能超时失败 → 配置了 SII 的 PDO (与固件不
     * 匹配) → 激活时被从站拒绝 → 状态乱跳。重试 (重新 open/扫描) 后
     * fsm_pdo_read 有机会成功, 配置固件 PDO 后稳定 OP。 */

    /* 从站 SII 未就绪 (刚上电初始化中 / EEPROM 异常): 快速失败, 不盲目重试
     * (重试 4 次 × ~40s 会长时间占用命令线程, 导致 HTTP 服务卡死)。 */
    {
        bool sii_ready = master_.slave_count() > 0;
        for (int i = 0; i < master_.slave_count(); i++) {
            if (master_.slave_info(i).vendor_id == 0) { sii_ready = false; break; }
        }
        if (!sii_ready) {
            master_.close();
            state_ = 0;
            out = err_json(1004,
                "从站 SII 未就绪 (上电初始化中或 EEPROM 异常), 请等待从站就绪后重试");
            return;
        }
    }

    int op_count = 0;
    int best_op = -1;
    /* attempt 循环外: 首次尝试构建的 ESI PDO 回退与「模块化设备」标记,
     * 重试时必须复用 —— 否则重试会退化成 SII 配置, 模块 PDO 全部丢失。 */
    std::vector<std::vector<EsSyncPdos>> esi_fallback;
    std::set<int> force_esi_slaves;   // 模块化设备: 强制以 ESI PDO 列表为准

    for (int attempt = 0; attempt < 4; attempt++) {
        if (attempt > 0) {
            LOG_W("master start attempt %d: op=%d/%d, retrying...",
                  attempt + 1, op_count, master_.slave_count());
            master_.close();
            if (!master_.open(run_mode, cfg_.master_index)) break;
        }

        /* 等待从站 PDO 分配信息就绪 (轮询 SM2 的 PDO 数直到连续 5 次稳定)。
         * 用 igh_get_sync_info (直接 ioctl) 而非 ecrt_master_get_sync_manager:
         * 后者在从站未就绪时向 stderr 打印 "Failed to get sync manager
         * information", 等待循环里会刷屏。
         * 并行轮询所有从站: 主站 FSM 是并行读取各从站 PDO 分配的, 串行轮询
         * 会把耗时累加 (2 从站 ≈ 2×), 并行后总耗时取最大值而非求和。 */
        {
            const int n = master_.slave_count();
            std::vector<int>  prev((size_t)n, -1);
            std::vector<int>  stable((size_t)n, 0);
            std::vector<bool> done((size_t)n, false);
            int remaining = n;
            for (int t = 0; t < 30 && remaining > 0; t++) {
                for (int i = 0; i < n; i++) {
                    if (done[i]) continue;
                    uint8_t pdc = 0;
                    std::string err_msg;
                    if (igh_get_sync_info(cfg_.master_index, (uint16_t)i, 2, pdc, err_msg)) {
                        if (prev[i] == -1) {
                            prev[i] = (int)pdc;
                        } else if ((int)pdc != prev[i]) {
                            prev[i]   = (int)pdc;
                            stable[i] = 0;
                        } else {
                            stable[i]++;
                        }
                        if (stable[i] >= 5) { done[i] = true; remaining--; }
                    }
                }
                if (remaining <= 0) break;
                ::usleep(200 * 1000);
            }
        }

        /* ESI PDO 配置回退: 固件 CoE 的 PDO 分配 (0x1C12/0x1C13) 某方向为空
         * (如 RF PG 0x1C13:0=0, 且 CoE 不支持 PDO Configuration) 时, 从站
         * 该方向的过程数据 SM 无法被配置, 进 OP 后约 1s 即被固件踢回 PREOP。
         * 用 CoE 身份匹配到的 ESI 的 PDO 列表补齐, 使从站可稳定运行。
         * ESI 匹配仍仅通过 CoE (用户要求); ESI 的 SM 地址/长度与从站实际
         * 值不一致时拒绝回退, 不影响原有行为。 */
        /* 注意: 这两个容器必须在 attempt 循环**之外**构建。放在循环内时,
         * attempt 1 (重试) 会拿到空容器 —— 模块化设备因此丢失 "强制用 ESI
         * 列表" 标记并退化成 SII 配置 (只配设备级 PDO), 表现为「重启后模块
         * 参数全消失、只有设备级 PDO」。 */
        if (attempt == 0) {
            esi_.rescan();      // 每次启动/重启都重读 ESI 目录 (新增 ESI 文件后重启即生效)

            /* CoE 身份读取必须发生在进 OP 之前 (从站处于 PREOP 阶段):
             * 该从站固件 CoE 脆弱, OP 期间的任何 SDO 上传都会导致固件崩溃
             * 掉线 (实测: 模板测试框架激活后零 SDO 流量 → 25s+ 稳定 OP;
             * 网关在 OP 后异步上传 0x1000/0x1008/0x1018 → 从站约 1s 后
             * 掉线重启)。此处有界等待 (≤6s) 上传完成, 超时则放弃 CoE 身份
             * (按 SII 身份匹配 ESI), 绝不在 OP 后发起任何 SDO 请求。 */
            ident_done_.store(false);
            if (ident_th_.joinable()) {
                ident_gen_.fetch_add(1);
                ident_th_.detach();
            }
            ident_th_ = std::thread([this]() {
                resolve_identity(ident_gen_.load());
                ident_done_.store(true);
            });
            for (int t = 0; t < 300 && !ident_done_.load(); t++)
                ::usleep(20 * 1000);   // ≤ 6s
            if (!ident_done_.load()) {
                ident_gen_.fetch_add(1);   // 终止剩余上传
                if (ident_th_.joinable()) ident_th_.detach();
                LOG_W("CoE identity upload timeout — 按 SII 身份匹配 ESI");
            } else if (ident_th_.joinable()) {
                ident_th_.join();
            }

            esi_fallback = build_esi_pdo_fallback(force_esi_slaves);

            /* ESI 匹配判定必须早于 PDO 配置: 未找到 ESI 的从站在 setup_pdos_all
             * 里完全不配 PDO, IgH 的 FSM 因此自然停在 PREOP (不进 OP, 也就不会
             * 出现「进 OP 再被按回」的状态震荡 —— 从站状态灯与前端指示灯都不闪)。
             * 此处先跑一遍布局, 目的只是填充 esi_missing_ (此时 registry 尚空,
             * rx/tx 为空, 由下面的第二次 build_layout 补齐)。 */
            build_layout();
        }
        setup_pdos_all(master_, esi_fallback, esi_missing_snapshot(), force_esi_slaves);
        if (attempt == 0) {
            build_layout();
        }
        master_.cycle_ns = (int64_t)cycle_us_val * 1000;

        /* SM watchdog 周期配置: 某些从站固件要求 watchdog 使能 (bit6=1)
         * 且默认周期较短 (约 100ms), 主站配置大量 PDO 期间可能超时。
         * 将 divider 放大到 ≈2×主站周期 (40ns 单位), intervals=10000
         * (超时 ≈ 20000×cycle), 避免配置/启动期间 watchdog 误触发。 */
        {
            long wd_div = (long)cycle_us_val * 50;   // 2×周期, 40ns 单位
            if (wd_div < 100) wd_div = 100;
            if (wd_div > 65535) wd_div = 65535;
            for (int i = 0; i < master_.slave_count(); i++) {
                if (auto *slave_config = master_.raw_config(i))
                    ecrt_slave_config_watchdog(slave_config, (uint16_t)wd_div, 10000);
            }
        }

        if (run_mode == Mode::DC) {
            uint16_t assign_activate = (uint16_t)params.value("dc_assign_activate", 0x0300);
            int32_t  sync0_shift = (int32_t)params.value("sync0_shift_ns", 0);
            int32_t  sync1_shift = (int32_t)params.value("sync1_shift_ns", 0);
            for (int i = 0; i < master_.slave_count(); i++) {
                if (auto *slave_config = master_.raw_config(i))
                    ecrt_slave_config_dc(slave_config, assign_activate, (uint32_t)master_.cycle_ns, sync0_shift, 0, sync1_shift);
            }
        }

        if (!master_.activate()) {
            master_.close();
            state_ = 0;
            out = err_json(1006, "master activate failed");
            return;
        }

        /* ESI 未找到的从站: 已在 setup_pdos_all 里跳过 PDO 配置, FSM 自然停在
         * PREOP。此处再发一次 PREOP 请求作为安全网 (幂等, 正常情况无副作用);
         * 期望 OP 数相应扣掉这些从站, 否则每轮白等满 op_timeout。 */
        const std::set<int> esi_missing_now = esi_missing_snapshot();
        for (int held_pos : esi_missing_now) {
            if (held_pos < 0 || held_pos >= master_.slave_count()) continue;
            std::string state_err;
            if (!igh_request_state(cfg_.master_index, (uint16_t)held_pos, 2, state_err))
                LOG_W("esi missing: slave %d -> PREOP failed: %s",
                      held_pos, state_err.c_str());
        }
        const int expected_op = std::max(0, master_.slave_count() -
                                            (int)esi_missing_now.size());

        op_count = master_.wait_for_op(cfg_.op_timeout_ms, expected_op);
        if (op_count >= expected_op)
            break;   // 期望的从站全部 OP (ESI 缺失者被有意保持在 PREOP)
        /* 重试若未带来进 OP 的改善 (卡在 PREOP 的从站重开也无法进 OP),
         * 提前退出, 避免 4×op_timeout_ms 的长时间空等 (如 4×15s=60s)。 */
        if (op_count <= best_op) break;
        best_op = op_count;
    }

    /* 重试循环里 open() 可能失败 (如从站全部掉电 → "No slaves on bus"),
     * 此时 master_ 已释放为空指针; 继续启动 RT 线程会在 ecrt_master_receive
     * 空指针解引用崩溃。这里必须拦截, 返回错误而不是带 0 从站「启动成功」。 */
    if (master_.slave_count() <= 0) {
        master_.close();
        state_ = 0;
        out = err_json(1004, "no slaves on bus (all slaves offline)");
        LOG_W("master start failed: no slaves on bus");
        return;
    }

    slave_count_ = master_.slave_count();
    op_count_    = op_count;
    start_time_s_ = (int64_t)::time(nullptr);
    state_ = 2;

    // 重置拓扑跟踪基线 (启动/重启后的初始一致性, 避免误报变化)
    topo_changed_.store(false, std::memory_order_relaxed);
    topo_event_dir_.store(0, std::memory_order_relaxed);
    attach_events_.store(0, std::memory_order_relaxed);
    last_topology_count_ = slave_count_;
    last_link_up_prev_ = 1;
    last_responding_ = slave_count_;

    // 重置状态稳定性监控 (新运行周期重新评估)
    // 注意: isolate_restart_done_ 不在此重置 —— 由命令线程的手动命令重置,
    // 避免「隔离后自动重启」触发新一轮自动重启 (循环)。

    // 启动 RT 线程
    rt_th_ = std::thread([this, cycle_us_val]() {
        ecat::rt_loop_run(master_, cycle_us_val,
            [this](EthercatMaster &master, uint64_t cycle) { rt_on_cycle(master, cycle); },
            [this](const RtStats &stats) { rt_on_stats(stats); });
    });

    /* 别名寄存器 (ESC 0x0012) 的读取必须等 RT 循环真正跑起来: 该 ioctl 依赖
     * 「应用侧 ecrt_master_send 发出数据报」才能完成, 否则会永久阻塞在
     * ec_ioctl_slave_reg_read 里 (D 状态, 连 kill 都杀不掉)。因此这里只置标志,
     * 由控制线程在 RT 循环稳定后执行 (见 thread_main 空闲分支)。 */
    alias_refresh_pending_.store(true, std::memory_order_relaxed);

    // 注意: CoE 身份读取已在进 OP 前 (PREOP 阶段) 有界完成, 这里不再启动
    // ident 线程 —— 该从站固件 CoE 脆弱, OP 期间的 SDO 上传会使固件崩溃
    // 掉线 (见 do_start 内注释)。OP 后进程内不再发起任何 SDO 请求。

    // 异步读取 PDO 条目名称 (仅未匹配 ESI 的从站): 只在从站处于 PREOP 时
    // 读 SDO 字典 (resolve_entry_names 内按 AL 状态过滤), 不会向 OP 从站
    // 发起 SDO, 避免固件崩溃。
    bool need_sdo_names = false;
    {
        std::lock_guard<std::mutex> lock(layout_mtx_);
        for (const auto &sm : layout_.slaves)
            if (sm.esi_file.empty()) { need_sdo_names = true; break; }
    }
    if (need_sdo_names) {
        if (name_th_.joinable()) {
            name_gen_.fetch_add(1);
            name_th_.detach();   // 同上: SDO 字典读取可能阻塞, 不 join
        }
        {
            std::lock_guard<std::mutex> lock(coe_bad_mtx_);
            coe_bad_.clear();
        }
        clear_slave_warnings();
        name_th_ = std::thread([this]() { resolve_entry_names(name_gen_.load()); });
    } else {
        if (name_th_.joinable()) {
            name_gen_.fetch_add(1);
            name_th_.detach();   // 同上
        }
    }

    LOG_I("master started: mode=%s cycle=%d us slaves=%d op=%d",
          mode_str.c_str(), cycle_us_val, master_.slave_count(), op_count);

    out = ok_json(nlohmann::json{
        {"mode", mode_str}, {"cycle_us", cycle_us_val},
        {"slave_count", master_.slave_count()}, {"op_count", op_count}});
}

void Engine::do_stop(nlohmann::json &out)
{
    alias_refresh_pending_.store(false, std::memory_order_relaxed);  // 停机不再补读别名
    if (state_.load() == 2) {
        stop_requested_.store(true);
        if (rt_th_.joinable()) rt_th_.join();
    }
    if (name_th_.joinable()) {
        name_gen_.fetch_add(1);
        /* 与识别线程同理: SDO 字典读取可能阻塞, detach 避免卡主流程 */
        name_th_.detach();
    }
    if (ident_th_.joinable()) {
        ident_gen_.fetch_add(1);
        /* 识别线程可能阻塞在内核 SDO 上传 (从站 CoE 异常时 ioctl 长时间
         * 挂起, 甚至 D 状态不可杀); join 会卡死主流程 (rescan/stop/烧录)。
         * 改 detach: ioctl 返回后线程检查 ident_gen 自行退出。 */
        ident_th_.detach();
    }
    master_.close();

    // 停止后输出已复位到 0, 清掉已下发值缓存 (避免前端回显不再生效的值)
    clear_rx_value_cache();

    // 停止后清空从站布局与快照: /status 的 slaves/op_count 归零, /slaves 返回空,
    // 避免前端继续显示旧的 OP 从站页面。
    {
        std::lock_guard<std::mutex> lock(layout_mtx_);
        layout_ = Layout{};
        tx_refs_ = nullptr;
        coe_idents_.clear();
    }
    slave_count_.store(0);
    op_count_.store(0);
    store_.publish_cleared();

    state_    = 0;
    out = ok_json();
    LOG_I("master stopped");
}

/** 急停: 清零全部从站 RxPDO 并下发 → 所有从站切 INIT → 停止主站。
 *  顺序很重要: 先让 RT 线程把清零后的过程数据发出去 (下一周期), 再切 INIT/
 *  停主站, 避免从站带着上一次的输出离开 OP。 */
void Engine::do_estop(nlohmann::json &out)
{
    if (state_.load() == 2) {
        // 1) 清零所有 RxPDO: RT 线程在下一周期清零 domain 并 queue/send
        estop_.store(true);
        // 等 RT 线程完成「清零 + 发送」(保守等 2 个周期)
        int us = cycle_us_.load() * 2;
        if (us < 200)  us = 200;
        if (us > 2000000) us = 2000000;
        ::usleep((useconds_t)us);

        // 2) 所有从站切 INIT (输出停止)
        for (int i = 0; i < slave_count_.load(); i++) {
            std::string err_msg;
            if (!igh_request_state(cfg_.master_index, (uint16_t)i, 1, err_msg))
                LOG_W("estop: slave %d -> INIT failed: %s", i, err_msg.c_str());
        }
    }

    // 3) 停止主站
    do_stop(out);
    if (out["code"] == 0) {
        out["data"] = nlohmann::json{{"estop", true}};
        LOG_I("estop: RxPDO cleared, slaves -> INIT, master stopped");
    }
}

void Engine::do_rescan(nlohmann::json &out)
{
    do_stop(out);
    if (out["code"] != 0) return;

    std::string err_msg;
    if (!igh_rescan(cfg_.master_index, err_msg)) {
        out = err_json(1010, "rescan ioctl failed: " + err_msg);
        return;
    }

    // 重启主站 (沿用当前 mode/cycle); ESI 目录在 do_start 内统一重读
    do_start(nlohmann::json::object(), out);
}

/** esi_apply/eeprom_format 中途失败时的主站恢复 (见头文件注释)。 */
void Engine::restore_after_stop(bool was_running)
{
    if (!was_running) return;
    nlohmann::json sp;
    sp["mode"]     = (mode_.load() != 0) ? "dc" : "freerun";
    sp["cycle_us"] = cycle_us_.load();
    nlohmann::json so;
    do_start(sp, so);
    if (so["code"] != 0)
        LOG_W("restore master after failed operation failed: %s",
              so.value("message", "").c_str());
}

void Engine::do_pdo_write(const nlohmann::json &params, nlohmann::json &out)
{
    if (state_.load() != 2) {
        out = err_json(1002, "master not running");
        return;
    }
    int pos = params.value("position", -1);
    if (pos < 0 || pos >= slave_count_.load()) {
        out = err_json(1007, "slave position out of range");
        return;
    }
    if (!params.contains("values") || !params["values"].is_array()) {
        out = err_json(1001, "field 'values' (array) required");
        return;
    }

    std::vector<PdoWriteValue> writes;
    writes.reserve(params["values"].size());
    for (const auto &value_item : params["values"]) {
        if (!value_item.is_object()) {
            out = err_json(1001, "each entry in 'values' must be an object");
            return;
        }
        uint16_t index = parse_index(value_item.value("index", ""));
        if (index == 0) {
            out = err_json(1001, "value entry missing valid 'index' (e.g. \"0x7005\")");
            return;
        }
        uint8_t  subindex   = (uint8_t)value_item.value("subindex", 0);
        PdoType  pdo_type     = pdo_type_from_str(value_item.value("type", "u8"));
        double   value   = value_item.value("value", 0.0);
        writes.push_back({pos, index, subindex, pdo_type, value});
    }
    if (writes.empty()) {
        out = err_json(1001, "empty write list");
        return;
    }

    {
        std::lock_guard<std::mutex> lock(write_mtx_);
        pending_writes_.insert(pending_writes_.end(), writes.begin(), writes.end());
    }
    // 记录本次下发值: 供前端重新打开/多客户端打开时回显用户上次配置的 RxPDO 参数
    {
        std::lock_guard<std::mutex> lock(rx_cache_mtx_);
        auto &slave_cache = rx_value_cache_[pos];
        for (const auto &write_entry : writes)
            slave_cache[((uint32_t)write_entry.index << 8) | write_entry.subindex] =
                {write_entry.value, write_entry.type};
    }
    out = ok_json(nlohmann::json{{"queued", (int)writes.size()}});
}

void Engine::do_slave_state(const nlohmann::json &params, nlohmann::json &out)
{
    int pos = params.value("position", -1);
    if (pos < 0) {
        out = err_json(1001, "position required");
        return;
    }
    uint8_t target_state = al_state_from_str(params.value("state", ""));
    if (target_state == 0) {
        out = err_json(1001, "invalid state (init/preop/safeop/op)");
        return;
    }

    /* ESI 文件未找到的从站被无条件按在 PREOP: 拒绝任何把它拉高到
     * SAFEOP/OP 的请求 (必须先从界面上传对应 ESI, 重扫匹配成功后才放行)。
     * 请求 INIT/PREOP 仍允许。 */
    if (target_state > 2 && slave_esi_missing(pos)) {
        out = err_json(1016,
            "该从站的 ESI 文件未找到, 已保持在 PREOP; 请先上传对应的 ESI 文件并重新扫描");
        return;
    }

    /* 5 秒冷却: 快速连续切换状态会让 IgH FSM 反复重配总线、响应数剧烈波动,
     * 易被误判为热插拔而触发重扫。冷却期内拒绝新的状态切换请求。 */
    {
        const int64_t now = (int64_t)now_ms();
        const int64_t last = last_slave_state_ms_.load(std::memory_order_relaxed);
        if (last > 0 && now - last < 5000) {
            out = err_json(1001, "状态切换冷却中，请 " +
                                std::to_string((5000 - (now - last) + 999) / 1000) +
                                " 秒后再试");
            return;
        }
        last_slave_state_ms_.store(now, std::memory_order_relaxed);
    }

    std::string err_msg;
    if (!igh_request_state(cfg_.master_index, (uint16_t)pos, target_state, err_msg)) {
        out = err_json(1010, err_msg);
        return;
    }
    // 状态切换会触发 IgH FSM 重配, 导致响应数波动; 抑制随后 5s 内的自动重扫,
    // 避免把「状态切换导致的响应数波动」误判为热插拔而重扫。
    suppress_auto_rescan_until_ms_.store((int64_t)now_ms() + 5000, std::memory_order_relaxed);
    out = ok_json(nlohmann::json{{"position", pos}, {"state", params.value("state", "")}});
}

/**
 * 上传 ESI 三步合一 (对指定从站):
 *  1) 把 XML 保存到 ESI 目录 (供主站匹配)
 *  2) 用 siitool 把 XML 转为 SII 二进制, 并写一份临时 .sii 到 ESI 目录
 *  3) 把 SII 字数组烧写进从站 EEPROM (EC_IOCTL_SLAVE_SII_WRITE)
 *
 * 烧写 EEPROM 是持久且不可逆的高危操作; 期间需要主站脱离 process data
 * (从站须处于非 OP 以便内核访问 SII), 因此本命令会: 停主站 → 写 SII → 重启主站。
 * 其它从站会随重启短暂离线后恢复 OP。
 */
void Engine::do_slave_esi_apply(const nlohmann::json &params, nlohmann::json &out)
{
    int pos = params.value("position", -1);
    if (pos < 0 || pos >= master_.slave_count()) {
        out = err_json(1007, "slave position out of range");
        return;
    }
    if (!params.contains("xml") || !params["xml"].is_string() || params["xml"].get_ref<const std::string &>().empty()) {
        out = err_json(1001, "field 'xml' (ESI content) required");
        return;
    }
    const std::string &xml = params["xml"].get_ref<const std::string &>();
    // params.value("file", 默认值) 对「参数存在但为空串」不会触发默认值,
    // 空串净化后会变成 ".xml" 坏文件名; 先取再判空。
    std::string file = params.value("file", "");
    if (file.empty())
        file = std::string("slave") + std::to_string(pos) + ".xml";
    // 文件名净化, 强制 .xml
    for (char &c : file)
        if (!(std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-'))
            c = '_';
    std::string lf = file;
    for (char &c : lf) c = (char)std::tolower((unsigned char)c);
    if (lf.size() < 4 || lf.compare(lf.size() - 4, 4, ".xml") != 0) file += ".xml";

    // ---- 停主站 (写 SII 需要从站退出 OP / 主站非 active) ----
    bool was_running = (state_.load() == 2);
    if (was_running) {
        stop_requested_.store(true);
        if (rt_th_.joinable()) rt_th_.join();
    }
    if (name_th_.joinable()) { name_gen_.fetch_add(1); name_th_.detach(); }
    if (ident_th_.joinable()) { ident_gen_.fetch_add(1); ident_th_.detach(); }
    // 释放/停用主站, 使从站回到 INIT (SII 写需要主站非 active、从站无 process data)
    master_.close();
    state_ = 0;
    op_count_ = 0;
    slave_count_.store(0);
    store_.publish_cleared();   // 与 do_stop 一致: 停止期间 status/slaves 不再显示旧 OP 数据

    std::string prefix = "esi_apply[slave " + std::to_string(pos) + "]: ";

    // ---- 1) 保存 XML 到 ESI 目录 ----
    std::string xml_path = cfg_.esi_dir + "/" + file;
    {
        std::ofstream of(xml_path, std::ios::binary | std::ios::trunc);
        if (!of) {
            restore_after_stop(was_running);
            out = err_json(1010, prefix + "cannot write " + xml_path);
            return;
        }
        of.write(xml.data(), (std::streamsize)xml.size());
    }

    // ---- 2) XML → SII 二进制 + 写临时 .sii 文件 ----
    // 必须带 PDO 映射 (+DC), 否则生成的是 264 字节的基础配置, 从站 PDO 列表
    // 不完整。PDO/entry 字符串不写入 (见 esi_to_sii), 映射数据完整。
    std::vector<uint8_t> sii = esi_to_sii(xml, 0, true);
    if (sii.empty()) {
        restore_after_stop(was_running);
        out = err_json(1012, prefix + "ESI→SII conversion failed");
        return;
    }
    if (sii.size() > 8192) {
        restore_after_stop(was_running);
        out = err_json(1012, prefix + "generated SII (" + std::to_string(sii.size()) +
                       " bytes) exceeds EEPROM size (8192 bytes)");
        return;
    }
    std::string sii_path = cfg_.esi_dir + "/" + file + ".sii";
    {
        std::ofstream of(sii_path, std::ios::binary | std::ios::trunc);
        if (of) of.write((const char *)sii.data(), (std::streamsize)sii.size());
    }

    // ---- 3) 字数组烧写从站 EEPROM ----
    // SII 为 16-bit 字序 (little-endian 字节对)
    std::vector<uint16_t> words;
    words.reserve(sii.size() / 2);
    for (size_t i = 0; i + 1 < sii.size(); i += 2)
        words.push_back((uint16_t)((uint16_t)sii[i] | ((uint16_t)sii[i + 1] << 8)));
    if (sii.size() & 1)
        words.push_back(sii.back());

    std::string err_msg;
    if (words.empty() || !igh_sii_write(cfg_.master_index, (uint16_t)pos, words, err_msg)) {
        out = err_json(1013, prefix + "SII write failed: " + err_msg);
        // 尝试把主站恢复到操作前的运行状态 (EEPROM 可能未被改写或部分改写)
        restore_after_stop(was_running);
        return;
    }

    LOG_I("%sSII written: %zu bytes (%zu words) -> ESI dir + EEPROM", prefix.c_str(),
          sii.size(), words.size());

    // ---- 3.5) 重新扫描 + 读回校验 ----
    // IgH 的 SII 写请求由内核 FSM 异步执行; 写入后必须重新扫描
    // (重新从 EEPROM 读取) 才能验证。若写入未生效 / EEPROM 接口异常
    // (如烧录时总线被干扰), 此处失败并返回明确错误, 避免
    // 「接口返回成功但 EEPROM 没写进去」的静默失败。
    std::string rescan_err;
    if (!igh_rescan(cfg_.master_index, rescan_err)) {
        restore_after_stop(was_running);
        out = err_json(1013, prefix + "rescan after SII write failed: " + rescan_err);
        return;
    }
    std::vector<uint16_t> back;
    bool verify_ok = false;
    for (int i = 0; i < 20; i++) {   // 最长 ~10s 等待扫描完成
        back.clear();
        std::string err_msg;
        if (igh_sii_read(cfg_.master_index, (uint16_t)pos, back,
                          (uint32_t)words.size(), err_msg) &&
            back.size() >= words.size() &&
            std::equal(words.begin(), words.end(), back.begin())) {
            verify_ok = true;
            break;
        }
        ::usleep(500 * 1000);
    }
    if (!verify_ok) {
        restore_after_stop(was_running);
        out = err_json(1013, prefix + "SII write verification failed: read back " +
                       std::to_string(back.size()) + " words, expected " +
                       std::to_string(words.size()));
        return;
    }
    LOG_I("%sSII verified: %zu words read back match EEPROM", prefix.c_str(),
          words.size());

    // ---- 不再自动重启主站: SII 已改写, 需用户先给从站断电重启 (ESC 重新
    // 从 EEPROM 加载新配置), 之后再手动「启动/重新扫描」主站。 ----
    out = ok_json(nlohmann::json{
        {"position", pos}, {"file", file}, {"sii_size", sii.size()},
        {"words", words.size()}, {"sii_file", file + ".sii"},
        {"restart_required", true},
        {"message", "SII 已烧写进从站 EEPROM。请给从站断电重启, 再点击「启动」重新扫描主站。"}});
}

/**
 * 格式化从站 EEPROM: 全部写入 0xFF (清除身份/PDO/字符串, 恢复空片状态)。
 * 高危且不可逆: 要求 confirm=true 显式确认; 期间停主站 → 写 0xFF → 重启主站。
 * 格式化后从站无有效 SII, 主站可能无法识别该从站, 需重新烧录 ESI 恢复。
 */
void Engine::do_slave_eeprom_format(const nlohmann::json &params, nlohmann::json &out)
{
    int pos = params.value("position", -1);
    if (pos < 0 || pos >= master_.slave_count()) {
        out = err_json(1007, "slave position out of range");
        return;
    }
    if (!params.value("confirm", false)) {
        out = err_json(1001, "格式化 EEPROM 是危险操作, 必须传 confirm=true 显式确认");
        return;
    }

    std::string prefix = "eeprom_format[slave " + std::to_string(pos) + "]: ";

    /* 读当前 SII 大小 (二分), 全 0xFF 覆盖同长度区域 */
    std::vector<uint16_t> cur;
    std::string err_msg;
    if (!igh_sii_read_all(cfg_.master_index, (uint16_t)pos, cur, err_msg)) {
        out = err_json(1015, prefix + "read SII size failed: " + err_msg);
        return;
    }
    if (cur.empty()) {
        out = err_json(1015, prefix + "slave SII is empty");
        return;
    }
    std::vector<uint16_t> words(cur.size(), 0xFFFF);

    /* 停主站 (与 esi_apply 相同: 写 SII 需要主站非 active) */
    bool was_running = (state_.load() == 2);
    if (was_running) {
        stop_requested_.store(true);
        if (rt_th_.joinable()) rt_th_.join();
    }
    if (name_th_.joinable()) { name_gen_.fetch_add(1); name_th_.detach(); }
    if (ident_th_.joinable()) { ident_gen_.fetch_add(1); ident_th_.detach(); }
    master_.close();
    state_ = 0;
    op_count_ = 0;
    slave_count_.store(0);
    store_.publish_cleared();   // 与 do_stop 一致: 停止期间 status/slaves 不再显示旧 OP 数据

    /* 写入全 0xFF (igh_sii_write 内部会等待从站重新扫描就绪) */
    if (!igh_sii_write(cfg_.master_index, (uint16_t)pos, words, err_msg)) {
        out = err_json(1013, prefix + "SII format write failed: " + err_msg);
        // 格式化失败 (可能部分写入): 尝试恢复主站运行
        restore_after_stop(was_running);
        return;
    }
    LOG_W("%sEEPROM formatted: %zu bytes (0xFF) written", prefix.c_str(),
          words.size() * 2);

    /* 不再自动重启主站: 格式化后从站无有效 SII, 需用户先给从站断电重启,
     * 再重新烧录 ESI 并手动「启动/重新扫描」主站。 */
    out = ok_json(nlohmann::json{
        {"position", pos},
        {"formatted_words", words.size()},
        {"formatted_bytes", words.size() * 2},
        {"restart_required", true},
        {"warning", "EEPROM 已清空 (0xFF)。从站身份/PDO 已丢失。请给从站断电重启, 重新烧录 ESI, 再点击「启动」重新扫描主站。"}});
}

/** 模块化设备 Profile (ETG.5001.1): 保存模块(Slot)配置。
 *  写 CoE 0xF030「Configured Module Ident List」:
 *    sub0 = 模块数量 (USINT; ESI 标为 ro, 写失败不致命)
 *    sub1..N = ModuleIdent (UDINT, 小端 4 字节)
 *  从站据此重建 PDO 分配, 随后重扫让新模块的参数列表生效。 */
void Engine::do_slave_slots_apply(const nlohmann::json &params, nlohmann::json &out)
{
    int pos = params.value("position", -1);
    if (pos < 0) { out = err_json(1001, "position required"); return; }
    if (state_.load() != 2) { out = err_json(1002, "master not running"); return; }
    if (pos >= slave_count_.load()) { out = err_json(1007, "slave position out of range"); return; }

    // ---- 解析目标模块列表 (槽位实例顺序) ----
    std::vector<uint32_t> idents;
    if (params.contains("idents") && params["idents"].is_array()) {
        for (const auto &value_item : params["idents"]) {
            uint32_t ident = 0;
            if (value_item.is_number_unsigned()) {
                ident = value_item.get<uint32_t>();
            } else if (value_item.is_number_integer()) {
                ident = (uint32_t)value_item.get<int64_t>();
            } else if (value_item.is_string()) {
                // ModuleIdent 是 32 位; 不能用 parse_index (uint16_t 会截断)
                ident = (uint32_t)std::strtoul(
                    value_item.get_ref<const std::string &>().c_str(), nullptr, 0);
            }
            /* 保留 0 作为「该槽位空置」的占位 —— 列表元素与槽位实例一一对应,
             * 否则清空中间槽位后位置信息会丢失 (如 [CW, Level] 会被误当成
             * slot0=CW / slot1=Level)。 */
            idents.push_back(ident);
        }
    }
    if (idents.empty()) { out = err_json(1001, "empty module list (idents required)"); return; }
    /* 注意: 三个槽位全空是**合法**配置 (ESI 里 MinInstances=0) —— 此时从站只
     * 跑设备级过程数据 (Rx 0x1600 / Tx 0x1A00), 同样能正常进 OP。
     * 必填与否只看每个槽位自己的 MinInstances, 见下面按槽位的校验。 */

    // ---- 对照 ESI 槽位定义校验 (数量上限 + 模块是否允许) ----
    int max_total = 0;
    {
        Layout lay = layout_copy();
        if (pos < (int)lay.slaves.size()) {
            const SlaveMeta &sm = lay.slaves[pos];
            if (sm.slots.empty()) {
                out = err_json(1017, "该从站不是模块化设备 (ESI 无 <Slots> 定义)");
                return;
            }
            for (const auto &sl : sm.slots) max_total += sl.max_instances;
            if ((int)idents.size() > max_total) {
                out = err_json(1001, "模块数量超过该设备上限 (max " +
                                    std::to_string(max_total) + ")");
                return;
            }
            /* 每个模块必须被某个槽位允许插入 —— 这是 ESI (<Slot><ModuleIdent>)
             * 声明的可配置范围, 与从站当前是否已配置无关 (0xF030/0xF050 只反映
             * 「当前生效」的模块, 不能用它判断某模块能不能配)。 */
            for (uint32_t want : idents) {
                if (want == 0) continue;      // 空槽位占位
                bool allowed = false;
                for (const auto &sl : sm.slots)
                    for (uint32_t id : sl.module_idents)
                        if (id == want) { allowed = true; break; }
                if (!allowed) {
                    char m2[256];
                    std::snprintf(m2, sizeof(m2),
                        "模块 0x%08X 不被该设备的任何槽位支持 "
                        "(ESI <Slot><ModuleIdent> 未声明该模块)", want);
                    out = err_json(1001, m2);
                    return;
                }
            }
            /* 按 ESI MinInstances 校验必填槽位 (新 ESI 三个槽位都是 0 = 全可空,
             * 只有设备声明了必填实例时才拒绝)。idents 与「槽位实例」扁平顺序
             * 一一对应, 不足的部分视为空。 */
            int flat = 0;
            for (const auto &sl : sm.slots) {
                for (int inst = 0; inst < sl.max_instances; inst++) {
                    const uint32_t cur = (flat < (int)idents.size()) ? idents[(size_t)flat] : 0;
                    if (inst < sl.min_instances && cur == 0) {
                        char m3[256];
                        std::snprintf(m3, sizeof(m3),
                            "槽位「%s」的实例 %d 为必填 (ESI MinInstances=%d), 不能为空",
                            sl.name.c_str(), inst, sl.min_instances);
                        out = err_json(1001, m3);
                        return;
                    }
                    flat++;
                }
            }
        }
    }
    if (max_total <= 0) max_total = (int)idents.size();

    // ---- 写 0xF030 前先把从站切到 PREOP (该对象写限制 = PreOP) ----
    std::string err_msg;
    igh_request_state(cfg_.master_index, (uint16_t)pos, 2, err_msg);
    for (int t = 0; t < 40; t++) {                    // ≤4s 等到 INIT/PREOP
        const uint8_t al = master_.slave_al_state(pos);
        if ((al & 0x0F) <= 2) break;
        ::usleep(100 * 1000);
    }

    /* ---- 写 0xF030「Configured Module Ident List」—— 必须用 Complete Access ----
     * 该对象在 ESI 中声明 rw/WriteRestrictions=PreOP、BitSize=112 (14 字节),
     * 是 ETG.5001.1 里真正「告诉从站启用哪些模块」的开关。
     * 两点都是实测确定的:
     *   1) **逐子项写入必然被拒** —— 写 0xF030:01 返回 0x06010003。
     *      必须用 CoE Complete Access 整对象一次写入, 这也是 TwinCAT 的做法。
     *   2) **载荷布局是 sub0 + 1 字节对齐填充 + N×UDINT**, 填充必须紧跟 sub0。
     *      少填/把填充放到尾部都会返回 0x06090030。
     * 写入成功后从站会按新模块列表重建 0x1C12/0x1C13 与 SM 尺寸
     * (实测写 3 个模块后 0x1C12:0/0x1C13:0 由 1 变成 7)。
     * 元素个数 sub0 取设备自身声明值 (读不到时退回 ESI 槽位上限), 未用槽位填 0。 */
    int elem_count = 0;
    {
        std::vector<uint8_t> sub0_bytes;
        if (igh_sdo_upload(cfg_.master_index, (uint16_t)pos, 0xF030, 0,
                           sub0_bytes, err_msg) && !sub0_bytes.empty())
            elem_count = (int)sub0_bytes[0];
        if (elem_count <= 0 || elem_count > max_total) elem_count = max_total;
        if (elem_count <= 0) elem_count = (int)idents.size();
        if (elem_count > 8) elem_count = 8;            // 防御: 异常固件
    }
    /* Complete Access 载荷布局 (实测确定, 与 ESI 的 BitSize=112 完全吻合):
     *   [0]        sub0   = 模块数量        (USINT, 1 字节)
     *   [1]        pad    = 对齐填充        (1 字节, 必须是 0)
     *   [2+4k ..]  sub(k+1) = ModuleIdent   (UDINT, 小端)
     * 即 2 + 4*N 字节 (N=3 时为 14 字节 = 112 bit)。
     * 填充必须放在 sub0 **之后** —— 放尾部或干脆不加都会返回
     * 0x06090030 "Value range of parameter exceeded" (已逐一实测)。 */
    std::vector<uint8_t> f030((size_t)(2 + elem_count * 4), 0);
    f030[0] = (uint8_t)elem_count;
    for (int k = 0; k < elem_count && k < (int)idents.size(); k++) {
        const uint32_t ident = idents[(size_t)k];
        const size_t base = (size_t)(2 + k * 4);
        f030[base]     = (uint8_t)(ident);
        f030[base + 1] = (uint8_t)(ident >> 8);
        f030[base + 2] = (uint8_t)(ident >> 16);
        f030[base + 3] = (uint8_t)(ident >> 24);
    }
    const bool ident_list_written = igh_sdo_download_complete(
            cfg_.master_index, (uint16_t)pos, 0xF030, f030, err_msg);
    if (!ident_list_written) {
        LOG_W("slots: 0xF030 complete-access write failed (tolerated): %s", err_msg.c_str());
    } else {
        LOG_I("slots: 0xF030 module ident list written via complete access "
              "(%d slots: %s)", elem_count, [&] {
                  std::string s;
                  for (size_t k = 0; k < idents.size(); k++) {
                      char b[16];
                      std::snprintf(b, sizeof(b), "%s0x%08X", k ? "," : "", idents[k]);
                      s += b;
                  }
                  return s;
              }().c_str());
    }

    // ---- 记录旧配置 (失败时回滚用) ----
    const std::vector<uint32_t> prev_idents = slot_config_copy(pos);

    // ---- 记录配置 + 重扫使新模块的 PDO 分配生效 ----
    set_slot_config(pos, idents);
    LOG_I("slots[%d]: module list applied (%zu module(s): %s)", pos, idents.size(),
          [&] {
              std::string s;
              for (size_t k = 0; k < idents.size(); k++) {
                  char b[16];
                  std::snprintf(b, sizeof(b), "%s0x%08X", k ? "," : "", idents[k]);
                  s += b;
              }
              return s;
          }().c_str());

    /* 应用配置: 走「停 → 显式重扫 → 启」(do_rescan)。
     * 曾尝试「跳过总线重扫」的快速重配 (只 stop+start), 实测反而更差:
     *   - 从站进不了 OP (主站/从站的 PDO 信息需要重扫来刷新);
     *   - wait_for_op 白等满超时, 耗时 32s (带重扫仅 ~3s)。
     * 因此保留重扫路径 —— IgH 的 PDO 布局在 activate 时固定, 无法像 TwinCAT
     * 那样只对单个从站做动态重映射。 */
    nlohmann::json rescan_out;
    do_rescan(rescan_out);
    bool rescan_ok = (rescan_out.value("code", -1) == 0);

    /* 安全检查: 组合后的过程数据如果被从站拒绝 (AL 状态停在 PREOP 且带错误
     * 标志), 自动回滚到上一配置 —— 否则设备会卡在 PREOP 起不来。
     * 注: 这不是「SM 容量上限」判断。实测该从站接受任意更小的过程数据
     * (仅设备级 PDO: Rx 15B/Tx 7B 也能正常进 OP), 也接受把任意 PDO 写进
     * 0x1C12/0x1C13; 拒绝只发生在配置了它未使能的模块 (Pulse/Level) 时,
     * 由从站固件返回 AL 0x001E "Invalid input configuration"。
     * wait_for_op 已能在识别到拒绝后 ~1.5s 提前结束, 不再白等满超时。 */
    if (rescan_ok && state_.load() == 2) {
        const int need_op = std::max(0, slave_count_.load() -
                                        (int)esi_missing_snapshot().size());
        const int actual_op = op_count_.load();
        if (actual_op < need_op) {
            /* 读 AL 状态码 (寄存器 0x0134, 小端 16 位), 把从站的真实拒绝
             * 原因带给用户, 而不是只说"进不了 OP"。 */
            unsigned al_code = 0;
            {
                uint8_t buf[2] = {0, 0};
                std::string reg_err;
                if (igh_slave_reg_read(cfg_.master_index, (uint16_t)pos, 0x0134,
                                       buf, sizeof(buf), reg_err))
                    al_code = (unsigned)buf[0] | ((unsigned)buf[1] << 8);
            }
            LOG_W("slots[%d]: 从站未进 OP (op=%d/%d, AL status 0x%04X), 回滚到上一配置",
                  pos, actual_op, need_op, al_code);
            if (!prev_idents.empty()) set_slot_config(pos, prev_idents);
            else                     clear_slot_config(pos);
            nlohmann::json rollback_out;
            do_rescan(rollback_out);
            rescan_ok = (rollback_out.value("code", -1) == 0);

            char msg[320];
            std::snprintf(msg, sizeof(msg),
                "该模块组合被从站拒绝 (AL status 0x%04X%s): 从站固件没有使能这些模块, "
                "无法进入 OP。已自动回滚到上一配置。",
                al_code, al_code == 0x001E ? " Invalid input configuration" : "");
            out = err_json(1018, msg);
            return;
        }
    }

    out = ok_json(nlohmann::json{
        {"position", pos},
        {"idents", idents},
        {"count_written", ident_list_written},
        {"idents_written", ident_list_written},
        {"rescan_ok", rescan_ok},
        {"rescan_msg", rescan_ok ? std::string() : rescan_out.value("message", std::string())},
        {"message", "模块配置已保存, 参数列表已按新模块刷新"}});
}

void Engine::build_layout()
{
    std::lock_guard<std::mutex> lock(layout_mtx_);
    build_layout_locked();
}

void Engine::refresh_slave_aliases()
{
    const int n = master_.slave_count();
    if (n <= 0) return;

    std::lock_guard<std::mutex> lock(layout_mtx_);
    for (int i = 0; i < n && i < (int)layout_.slaves.size(); i++) {
        uint8_t buf[2] = {0, 0};
        std::string err;
        if (igh_slave_reg_read(cfg_.master_index, (uint16_t)i, 0x0012,
                               buf, sizeof(buf), err)) {
            layout_.slaves[i].alias = (uint16_t)(buf[0] | ((uint16_t)buf[1] << 8));
        } else {
            LOG_W("read alias reg 0x0012 of slave %d failed (keep SII alias %u): %s",
                  i, layout_.slaves[i].alias, err.c_str());
        }
    }
}

/** 要求已持有 layout_mtx_。身份参数: CoE (coe_idents_) 优先, SII 回退。 */
void Engine::build_layout_locked()
{
    Layout layout;
    tx_refs_ = nullptr;
    std::vector<TxEntryRef> tx_ref_list;

    // slave -> (pdo_index -> pdo name), 来自 SII (通过 master ioctl)
    std::vector<std::map<uint16_t, std::string>> pdo_names(master_.slave_count());

    // 模块化设备 Profile: slave -> (pdo_index -> 所属模块), 取自 ESI <Modules>
    struct ModuleRef { uint32_t ident; std::string name; };
    std::vector<std::map<uint16_t, ModuleRef>> slave_pdo_module(master_.slave_count());

    for (int slave_idx = 0; slave_idx < master_.slave_count(); slave_idx++) {
        SlaveMeta slave_meta;
        const SlaveInfo &slave_info = master_.slave_info(slave_idx);
        const SlaveCoEIdentity *coe_identity =
            (slave_idx < (int)coe_idents_.size() && coe_idents_[slave_idx].ok) ? &coe_idents_[slave_idx] : nullptr;

        slave_meta.position  = slave_info.position;
        slave_meta.alias     = slave_info.alias;
        slave_meta.name      = slave_info.name;
        slave_meta.vendor_id = slave_info.vendor_id;
        slave_meta.product_code = slave_info.product_code;
        slave_meta.pdo_count = slave_info.pdo_count;

        ec_slave_info_t esc_info {};
        if (ecrt_master_get_slave(master_.raw_master(), slave_idx, &esc_info) == 0) {
            slave_meta.revision_number = esc_info.revision_number;
            slave_meta.serial_number   = esc_info.serial_number;
            // 别名以本次 ioctl 读到的为权威 (主站启动/重扫时重建布局 → 自然刷新)
            slave_meta.alias           = esc_info.alias;
        }

        // CoE 身份补充 (SDO 上传成功时): 0x1000/0x1018:1-4。
        // 注意: 设备名 name 以 SII(EEPROM) 为权威 (与 ethercat 一致) —— 从站的
        // SII 名称与 CoE 0x1008 可能不一致 (本例: SII=3K2PIN, 0x1008=RF PG),
        // 若用 CoE 覆盖会导致显示/匹配错误。故仅当 SII 名为空时才回退 CoE 名。
        if (coe_identity) {
            if (coe_identity->device_type) slave_meta.device_type = coe_identity->device_type;
            if (slave_meta.name.empty() && !coe_identity->name.empty()) slave_meta.name = coe_identity->name;
            if (coe_identity->vendor)   slave_meta.vendor_id = coe_identity->vendor;
            if (coe_identity->product)  slave_meta.product_code = coe_identity->product;
            if (coe_identity->revision) slave_meta.revision_number = coe_identity->revision;
            if (coe_identity->serial)   slave_meta.serial_number = coe_identity->serial;
        }

        // 记录是否匹配到 ESI 文件。
        // 仅通过 CoE 身份匹配 (用户要求): 匹配时设备名优先用 CoE 0x1008,
        // vendor/product 用 CoE 0x1018 (已在上方覆盖); SII(EEPROM) 数据
        // 不参与匹配。显示名仍保留 SII 名 (更贴近 EEPROM 内容)。 */
        const auto esi_match = esi_.find(
            slave_meta.vendor_id, slave_meta.product_code, slave_meta.revision_number,
            (coe_identity && !coe_identity->name.empty()) ? coe_identity->name : slave_meta.name,
            slave_meta.device_type, slave_meta.serial_number);
        // 登记/清除「ESI 未找到」标记: 未找到的从站无权威的参数名/类型来源,
        // 主站无法保证过程数据配置正确 → 由 check_slave_stability 无条件按在
        // PREOP, 前端提示用户上传对应 ESI 文件。
        {
            std::lock_guard<std::mutex> lock(esi_missing_mtx_);
            if (esi_match) {
                slave_meta.esi_file = esi_match->file;
                esi_missing_.erase((int)slave_idx);
            } else {
                esi_missing_.insert((int)slave_idx);
            }
        }

        /* 模块化设备 Profile (ETG.5001.1): 槽位定义 + 模块库 (供 UI 配置与
         * 按模块分组显示), 并建立 pdo_index → 模块 的映射供每条参数打标。 */
        if (esi_match) {
            for (const auto &es : esi_match->slots) {
                SlotDef sd;
                sd.name          = es.name;
                sd.min_instances = es.min_instances;
                sd.max_instances = es.max_instances;
                sd.module_idents = es.module_idents;
                sd.default_idents = es.default_idents;
                slave_meta.slots.push_back(std::move(sd));
            }
            for (const auto &em : esi_match->modules) {
                slave_meta.modules.push_back(ModuleDef{em.module_ident, em.name});
                for (const auto &mp : em.pdos) {
                    if (mp.index != 0)
                        slave_pdo_module[slave_idx][mp.index] = ModuleRef{em.module_ident, em.name};
                }
            }
            // 当前生效配置: 引擎记录的优先, 未记录则用 ESI 的 Default 模块
            slave_meta.slot_config = slot_config_copy((int)slave_idx);
            if (slave_meta.slot_config.empty()) {
                for (const auto &sd : slave_meta.slots)
                    for (uint32_t id : sd.default_idents)
                        slave_meta.slot_config.push_back(id);
            }
        }

        // 收集 SM2/SM3 下各 PDO 的名称 (SII 字符串, 同 `ethercat pdo` 信息源)
        for (int sync_index = 2; sync_index <= 3; sync_index++) {
            ec_sync_info_t sync_info {};
            if (ecrt_master_get_sync_manager(master_.raw_master(), slave_idx, sync_index,
                                             &sync_info) < 0)
                continue;
            for (unsigned int pdo_pos = 0; pdo_pos < sync_info.n_pdos; pdo_pos++) {
                uint16_t pdo_index = 0;
                uint8_t  entry_count = 0;
                std::string pdo_name, err_msg;
                if (igh_get_pdo_info(cfg_.master_index, (uint16_t)slave_idx, (uint32_t)sync_index,
                                     pdo_pos, pdo_index, entry_count, pdo_name, err_msg)) {
                    if (!pdo_name.empty())
                        pdo_names[slave_idx][pdo_index] = std::move(pdo_name);
                }
            }
        }

        layout.slaves.push_back(std::move(slave_meta));
    }

    for (int i = 0; i < master_.registry_count(); i++) {
        const PdoEntry *entry = master_.registry_at(i);
        if (!entry || entry->slave < 0 || entry->slave >= (int)layout.slaves.size()) continue;

        SlaveMeta &slave_meta = layout.slaves[entry->slave];
        PdoMeta pdo_meta;
        pdo_meta.index      = entry->index;
        pdo_meta.subindex   = entry->subindex;
        pdo_meta.pdo_index  = entry->pdo_index;
        pdo_meta.bit_length = entry->bit_length;
        pdo_meta.bit_pos    = entry->bit_pos;
        pdo_meta.is_rx      = entry->is_output;
        auto pdo_name_it = pdo_names[entry->slave].find(entry->pdo_index);
        if (pdo_name_it != pdo_names[entry->slave].end())
            pdo_meta.pdo_name = pdo_name_it->second;

        // 模块归属 (模块化设备): 该 PDO 属于哪个模块 → 打标供前端分组着色
        {
            auto mod_it = slave_pdo_module[entry->slave].find(entry->pdo_index);
            if (mod_it != slave_pdo_module[entry->slave].end()) {
                pdo_meta.module_ident = mod_it->second.ident;
                pdo_meta.module_name  = mod_it->second.name;
            }
        }

        const auto entry_meta = esi_.find_entry(slave_meta.vendor_id, slave_meta.product_code,
                                        slave_meta.revision_number, slave_meta.name,
                                        entry->index, entry->subindex,
                                        slave_meta.device_type, slave_meta.serial_number);
        if (entry_meta && !entry_meta->data_type.empty()) {
            pdo_meta.type        = pdo_type_from_esi(entry_meta->data_type, entry_meta->bit_len);
            pdo_meta.name        = entry_meta->name;
            pdo_meta.type_locked = true;   // ESI 提供的类型 → 前端锁定
        } else {
            pdo_meta.type = pdo_type_from_bits(entry->bit_length);
        }
        if (entry->bit_length == 1)
            pdo_meta.type_locked = true;   // 1 位 bool 无类型可切换
        if (pdo_meta.name.empty()) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "0x%04X:%02X", entry->index, entry->subindex);
            pdo_meta.name = buf;
        }
        pdo_meta.size_bytes = (uint8_t)pdo_type_size(pdo_meta.type);

        if (pdo_meta.is_rx) {
            slave_meta.rx.push_back(std::move(pdo_meta));
        } else {
            slave_meta.tx.push_back(pdo_meta);
            tx_ref_list.push_back({entry->slave, *entry, pdo_meta.type});
        }
    }

    tx_refs_ = std::make_shared<const std::vector<TxEntryRef>>(std::move(tx_ref_list));
    layout_ = std::move(layout);
    LOG_I("layout built: %zu slave(slave_idx), %zu tx entries", layout_.slaves.size(), tx_refs_->size());
}

/** 从 CoE 身份匹配到的 ESI 提取 SM2/SM3 的 PDO 列表 (配置回退用)。
 *  ESI 匹配规则与 build_layout_locked 一致 (仅通过 CoE 身份);
 *  ESI 声明的 SM 地址/长度与从站实际 SM (SII/固件) 不一致时拒绝该回退,
 *  避免错误 ESI 破坏过程数据配置。是否采用由 setup_pdos_all 决定
 *  (仅当 CoE 该方向 PDO 分配为空时)。 */
std::vector<std::vector<EsSyncPdos>> Engine::build_esi_pdo_fallback(std::set<int> &force_esi_slaves)
{
    std::vector<std::vector<EsSyncPdos>> fallback((size_t)master_.slave_count());

    /* 在锁内取 CoE 身份快照: 若 do_start 的 6s 有界等待超时, 识别线程被
     * detach 后可能仍在逐从站提交 coe_idents_, 直接读会与该写构成数据竞争。 */
    std::vector<SlaveCoEIdentity> coe_snapshot;
    {
        std::lock_guard<std::mutex> lock(layout_mtx_);
        coe_snapshot = coe_idents_;
    }

    for (int slave_idx = 0; slave_idx < master_.slave_count(); slave_idx++) {
        const SlaveInfo &slave_info = master_.slave_info(slave_idx);
        ec_slave_info_t esc_info {};
        if (ecrt_master_get_slave(master_.raw_master(), slave_idx, &esc_info) != 0)
            continue;

        // CoE 身份优先 (与 build_layout_locked 相同); 未解析时用 SII 身份
        uint32_t    vid = slave_info.vendor_id, pid = slave_info.product_code;
        uint32_t    rev  = esc_info.revision_number;
        uint32_t    dtype = 0, ser = esc_info.serial_number;
        std::string name = slave_info.name;
        if (slave_idx < (int)coe_snapshot.size() && coe_snapshot[slave_idx].ok) {
            const SlaveCoEIdentity &coe_identity = coe_snapshot[slave_idx];
            if (coe_identity.device_type) dtype = coe_identity.device_type;
            if (!coe_identity.name.empty()) name = coe_identity.name;
            if (coe_identity.vendor)   vid = coe_identity.vendor;
            if (coe_identity.product)  pid = coe_identity.product;
            if (coe_identity.revision) rev = coe_identity.revision;
            if (coe_identity.serial)   ser = coe_identity.serial;
        }
        const auto esi_match = esi_.find(vid, pid, rev, name, dtype, ser);
        if (!esi_match) continue;

        std::string xml;
        if (!EsiRepository::read_file(cfg_.esi_dir, esi_match->file, xml))
            continue;
        std::vector<EsSyncPdos> syncs;
        if (!esi_match->slots.empty()) {
            /* 模块化设备: 基线只取 <Device> 自身的过程数据 PDO。
             * 不能走 esi_extract_sync_pdos —— 它经 siitool 生成 SII 时会把
             * 文件级 <Modules> 里所有模块的 PDO 全量并入, 使「只选 1 个模块」
             * 也被配成全部模块 (与新 ESI 的 MinInstances=0/Default=0 语义冲突)。 */
            for (const auto &dev_pdo : esi_match->device_pdos) {
                const int sm = dev_pdo.is_rx ? 2 : 3;
                size_t gi = syncs.size();
                for (size_t k = 0; k < syncs.size(); k++)
                    if (syncs[k].sm == (uint8_t)sm) { gi = k; break; }
                if (gi == syncs.size()) {
                    EsSyncPdos grp;
                    grp.sm = (uint8_t)sm;
                    syncs.push_back(std::move(grp));
                }
                EsPdo pdo;
                pdo.index = dev_pdo.index;
                for (const auto &e : dev_pdo.entries)
                    pdo.entries.push_back({e.index, e.subindex, e.bit_length});
                if (!pdo.entries.empty())
                    syncs[gi].pdos.push_back(std::move(pdo));
            }
        } else if (!esi_extract_sync_pdos(xml, esi_match->device_index, syncs)) {
            continue;
        }

        for (const auto &esi_sync : syncs) {
            // 一致性校验: ESI SM 地址/长度 vs 从站实际 SM
            uint8_t  pdo_count = 0;
            uint16_t phys_addr = 0, data_size = 0;
            std::string err_msg;
            if (!igh_get_sync_info(cfg_.master_index, (uint16_t)slave_idx,
                                   (uint32_t)esi_sync.sm, pdo_count, err_msg,
                                   &phys_addr, &data_size))
                continue;
            int bits = 0;
            for (const auto &pdo : esi_sync.pdos)
                for (const auto &entry : pdo.entries) bits += entry.bit_length;
            const bool size_ok = (esi_sync.phys_addr == phys_addr) &&
                                 ((bits + 7) / 8 == (int)data_size);
            if (!size_ok && esi_match->slots.empty()) {
                // 非模块化设备: 尺寸不一致时按原策略跳过回退
                LOG_W("S%d: ESI SM%d (0x%04X/%dB, %d bit) 与从站实际 "
                      "(0x%04X/%dB) 不一致, 跳过 PDO 回退",
                      slave_idx, esi_sync.sm, esi_sync.phys_addr, esi_sync.length, bits, phys_addr, data_size);
                continue;
            }
            fallback[(size_t)slave_idx].push_back(esi_sync);
        }

        /* 模块化设备 (ETG.5001.1): 把「已配置模块」携带的 PDO 并入对应 SM,
         * 并把该从站标记为强制使用 ESI 列表 —— 设备 EEPROM 的 SII 只含设备级
         * PDO, 不含插槽模块的 PDO, 只从 SII 取会缺模块参数。 */
        if (!esi_match->slots.empty()) {
            std::vector<uint32_t> slot_cfg = slot_config_copy(slave_idx);
            if (slot_cfg.empty()) {
                /* 没有保存过的槽位配置: 以从站当前的 0xF030「Configured Module
                 * Ident List」为准。设备可能已被 TwinCAT 或其它工具配置过, 若
                 * 直接套用 ESI 默认值 (新 ESI 是 MinInstances=0 / Default=0,
                 * 即全部不启用), 主站一启动就会把设备已有的模块配置覆盖掉。
                 * 只有在完全读不到 0xF030 时才退回 ESI 的 Default 模块。 */
                std::vector<uint8_t> sub0_bytes;
                std::string probe_err;
                const bool have_sub0 =
                    igh_sdo_upload(cfg_.master_index, (uint16_t)slave_idx,
                                   0xF030, 0, sub0_bytes, probe_err) &&
                    !sub0_bytes.empty();
                if (have_sub0) {
                    const int elem = std::min((int)sub0_bytes[0], 8);
                    for (int k = 0; k < elem; k++) {
                        std::vector<uint8_t> b;
                        std::string e;
                        uint32_t ident = 0;
                        if (igh_sdo_upload(cfg_.master_index, (uint16_t)slave_idx,
                                           0xF030, (uint8_t)(k + 1), b, e) &&
                            b.size() >= 4)
                            ident = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                                    ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
                        slot_cfg.push_back(ident);   // 0 = 该槽位为空
                    }
                }
                if (slot_cfg.empty()) {
                    for (const auto &sl : esi_match->slots)
                        for (uint32_t id : sl.default_idents) slot_cfg.push_back(id);
                }
                /* 把实际生效的槽位配置登记回内存, 前端据此回显选中状态
                 * (否则启动后界面显示「未配置」, 与设备实际运行的模块不符)。 */
                if (!slot_cfg.empty()) set_slot_config(slave_idx, slot_cfg);
            }
            int added_pdos = 0;
            for (uint32_t want_ident : slot_cfg) {
                for (const auto &esi_mod : esi_match->modules) {
                    if (esi_mod.module_ident != want_ident) continue;
                    for (const auto &mod_pdo : esi_mod.pdos) {
                        const int sm = mod_pdo.is_rx ? 2 : 3;
                        // 找/建该 SM 的分组 (不持有引用: push_back 会让引用失效)
                        size_t gi = fallback[(size_t)slave_idx].size();
                        for (size_t k = 0; k < fallback[(size_t)slave_idx].size(); k++) {
                            if (fallback[(size_t)slave_idx][k].sm == (uint8_t)sm) { gi = k; break; }
                        }
                        if (gi == fallback[(size_t)slave_idx].size()) {
                            EsSyncPdos grp;
                            grp.sm = (uint8_t)sm;
                            uint8_t  pdo_cnt = 0;
                            std::string sm_err;
                            uint16_t sm_addr = 0, sm_size = 0;
                            igh_get_sync_info(cfg_.master_index, (uint16_t)slave_idx,
                                              (uint32_t)sm, pdo_cnt, sm_err, &sm_addr, &sm_size);
                            grp.phys_addr = sm_addr;
                            grp.length    = sm_size;
                            fallback[(size_t)slave_idx].push_back(std::move(grp));
                        }
                        EsPdo pdo;
                        pdo.index = mod_pdo.index;
                        for (const auto &me : mod_pdo.entries)
                            pdo.entries.push_back({me.index, me.subindex, me.bit_length});
                        if (!pdo.entries.empty()) {
                            fallback[(size_t)slave_idx][gi].pdos.push_back(std::move(pdo));
                            added_pdos++;
                        }
                    }
                }
            }
            force_esi_slaves.insert(slave_idx);
            LOG_I("S%d: 模块化设备 — 已配置模块 %zu 个, 并入 %d 个模块 PDO (强制用 ESI 列表)",
                  slave_idx, slot_cfg.size(), added_pdos);
        }
    }
    return fallback;
}

/**
 * 条目名称: 迭代 SDO 字典 (而非按任意 index 查询, 避免内核日志刷屏),
 * 只收集布局关心的对象, 把「当前已就绪」的名称增量应用。
 * 重扫后 OP/字典抓取可能很慢 (wait_for_op 提前超时), 因此轮询放宽到 ~3 分钟。
 * @param gen 启动时的代际号; 重启/停止时 name_gen_ 变化, 本线程立即退出。
 */
void Engine::resolve_entry_names(int gen)
{
    auto is_fallback_name = [](const std::string &n) {
        return n.empty() ||
               (n.size() == 9 && n[0] == '0' && n[1] == 'x' && n[6] == ':');
    };

    const int max_attempts = 150;   // 150 × 2s ≈ 5 min (链路抖动时字典抓取可能很慢)
    int stale = 0;
    for (int attempt = 0; attempt < max_attempts; attempt++) {
        if (name_gen_.load() != gen) return;

        Layout layout;
        {
            std::lock_guard<std::mutex> lock(layout_mtx_);
            layout = layout_;
        }

        // 布局关心的对象索引 (仍为回退名的条目)
        std::set<uint16_t> wanted;
        for (const auto &slave_meta : layout.slaves) {
            for (const auto &pdo_meta : slave_meta.rx)
                if (is_fallback_name(pdo_meta.name)) wanted.insert(pdo_meta.index);
            for (const auto &pdo_meta : slave_meta.tx)
                if (is_fallback_name(pdo_meta.name)) wanted.insert(pdo_meta.index);
        }
        if (wanted.empty()) break;   // 全部已命名

        // 迭代 SDO 字典
        std::vector<std::map<uint32_t, std::string>> names(layout.slaves.size());
        for (size_t slave_idx = 0; slave_idx < layout.slaves.size(); slave_idx++) {
            /* CoE 字典异常从站: 之前已标记, 不再尝试 (防止反复超时阻塞主站 FSM) */
            {
                std::lock_guard<std::mutex> lock(coe_bad_mtx_);
                if (coe_bad_.count((int)slave_idx)) continue;
            }
            /* SDO 字典读取预检: 只对 PREOP 状态从站读取 —— 该从站固件 CoE
             * 脆弱, 对 SAFEOP/OP 从站发起 SDO 请求会使固件崩溃掉线 (实测)。
             * PREOP 从站为隔离/未进 OP 的问题从站, 读取失败也不影响总线。 */
            {
                uint8_t al_state = 0;
                std::string err_msg;
                if (!igh_slave_al_state(cfg_.master_index, (uint16_t)slave_idx, al_state, err_msg) || al_state != 2)
                    continue;
            }
            bool dict_ok = true;
            for (uint16_t pos = 0; pos < 512; pos++) {
                uint16_t idx = 0;
                uint8_t  max_sub = 0;
                std::string obj_name, err_msg;
                if (!igh_get_sdo(cfg_.master_index, (uint16_t)slave_idx, pos,
                                 idx, max_sub, obj_name, err_msg)) {
                    /* 区分「字典正常结束」与「CoE 异常」: 正常结束的 errmsg
                     * 为空/无响应特征; 超时/abort/无响应 = 固件 CoE 不规范,
                     * 标记该从站并跳过后续轮询 (避免反复阻塞主站 FSM)。 */
                    std::string el = err_msg;
                    for (auto &c : el) c = (char)std::tolower((unsigned char)c);
                    if (el.find("timeout") != std::string::npos ||
                        el.find("timed out") != std::string::npos ||
                        el.find("no response") != std::string::npos ||
                        el.find("abort") != std::string::npos ||
                        el.find("i/o error") != std::string::npos ||
                        el.find("no such") != std::string::npos) {
                        dict_ok = false;
                    }
                    break;
                }
                if (!wanted.count(idx)) continue;
                for (uint8_t sub = 1; sub <= max_sub; sub++) {
                    std::string desc, err_msg;
                    if (igh_get_sdo_entry_desc(cfg_.master_index, (uint16_t)slave_idx, idx, sub, desc, err_msg) &&
                        !desc.empty() && desc.compare(0, 8, "SubIndex") != 0)
                        names[slave_idx][((uint32_t)idx << 8) | sub] = std::move(desc);
                }
            }
            if (!dict_ok) {
                /* 该从站 CoE 字典异常: 记录警告, 并把它从后续轮询中剔除
                 * (下次 attempt 不再尝试, 防止反复超时阻塞主站 FSM)。 */
                set_slave_warning((int)slave_idx, "CoE 字典读取异常 (SDO 无响应/超时), 已跳过名称抓取");
                std::lock_guard<std::mutex> lock(coe_bad_mtx_);
                coe_bad_.insert((int)slave_idx);
            }
        }

        // 增量应用
        bool applied = false;
        {
            std::lock_guard<std::mutex> lock(layout_mtx_);
            for (size_t slave_idx = 0; slave_idx < layout_.slaves.size() && slave_idx < names.size(); slave_idx++) {
                auto &slave_meta = layout_.slaves[slave_idx];
                for (auto &pdo_meta : slave_meta.rx) {
                    auto iter = names[slave_idx].find(((uint32_t)pdo_meta.index << 8) | pdo_meta.subindex);
                    if (iter != names[slave_idx].end() && is_fallback_name(pdo_meta.name)) {
                        pdo_meta.name = iter->second;
                        applied = true;
                    }
                }
                for (auto &pdo_meta : slave_meta.tx) {
                    auto iter = names[slave_idx].find(((uint32_t)pdo_meta.index << 8) | pdo_meta.subindex);
                    if (iter != names[slave_idx].end() && is_fallback_name(pdo_meta.name)) {
                        pdo_meta.name = iter->second;
                        applied = true;
                    }
                }
            }
        }

        if (applied) {
            LOG_D("entry names applied (attempt %d)", attempt + 1);
            stale = 0;
        } else {
            stale++;
        }
        // 至少轮询 3 min, 之后连续 30s 无新名称则停止 (链路抖动时字典可能很晚才完整)
        if (attempt >= 90 && stale >= 15) break;

        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    LOG_I("entry name resolution finished (gen=%d)", gen);
}

/**
 * CoE 身份读取: 对每个从站 SDO 上传 0x1000(Device type) / 0x1008(Device name)
 * / 0x1018:1-4(Vendor ID, Product Code, Revision Number, Serial number),
 * 然后按真实身份重新匹配 ESI 并重建布局。
 *
 * 用途: SII 中的 vendor/product 往往多位 0 或缺失, 而 CoE 身份对象是设备固件自报的
 * 权威值; 同一 vendor/product 下多台设备靠 0x1008 设备名 / 0x1000 类型区分。
 * 读取失败或从站未就绪时回退到 SII 值 (保持原行为)。
 */
void Engine::resolve_identity(int gen)
{
    const int current_gen = ident_gen_.load();
    if (current_gen != gen) return;

    const int n = master_.slave_count();
    if (n <= 0) return;
    std::vector<SlaveCoEIdentity> identities((size_t)n);

    for (int slave_idx = 0; slave_idx < n; slave_idx++) {
        // Check generation more frequently to avoid stale work
        if (ident_gen_.load() != gen) return;
        auto &identity = identities[slave_idx];

        /* 复用 CoE 身份缓存: 若该位置从站的 SII 签名 (vendor/product/name)
         * 与上次一致, 直接复用缓存的 CoE 身份 (成功/失败/不可用结果都复用),
         * 避免重扫/重启时反复 PREOP 等待 + SDO 上传 (慢且对脆弱 CoE 有风险)。 */
        bool cached = false;
        {
            const SlaveInfo &slave_info = master_.slave_info(slave_idx);
            std::lock_guard<std::mutex> lock(layout_mtx_);
            if (slave_idx < (int)coe_cache_.size() &&
                coe_cache_[(size_t)slave_idx].sii_vendor  == slave_info.vendor_id &&
                coe_cache_[(size_t)slave_idx].sii_product == slave_info.product_code &&
                coe_cache_[(size_t)slave_idx].sii_name    == slave_info.name) {
                identity = coe_cache_[(size_t)slave_idx].coe;
                cached = true;
            }
        }
        if (cached) {
            LOG_I("slave %d reuse cached CoE identity (ok=%d vendor=0x%X product=0x%X)",
                  slave_idx, (int)identity.ok, identity.vendor, identity.product);
        }

        /* 真正尝试了 SDO 上传 (到 PREOP 才尝试) —— 用于区分「上传失败」与
         * 「PREOP 未就绪」, 后者不触发降级告警。 */
        bool attempted = false;

        if (!cached) {
            /* SDO 上传预检: 从站需已进入 PREOP (CoE 邮箱可用), 否则等待其
             * 完成 PREOP 迁移 (open 后内核仍在异步把从站拉到 PREOP)。
             * 对异常从站发起 SDO 上传可能在内核 FSM 中长期挂起
             * (D 状态不可杀, 导致进程无法关闭), 预检可避免大部分场景。 */
            {
                uint8_t al_state = 0;
                std::string err_msg;
                int waited = 0;
                while (waited < 25) {   // ≤ 2.5s
                    if (igh_slave_al_state(cfg_.master_index, (uint16_t)slave_idx, al_state, err_msg) && al_state >= 2)
                        break;
                    if (ident_gen_.load() != gen) return;
                    ::usleep(100 * 1000);
                    waited++;
                }
                if (al_state >= 2) {
                    attempted = true;
                } else {
                    /* PREOP 未就绪: 不 continue, 落入下方统一提交并缓存
                     * 「不可用」结果 —— 下次重扫直接复用, 不再重复 2.5s 等待。 */
                    LOG_I("slave %d CoE not in PREOP (state=%u after %dms) — 缓存为不可用",
                          slave_idx, al_state, waited * 100);
                }
            }

            if (attempted) {
                // SDO 上传在 RT 循环启动瞬间偶发失败 (邮箱调度竞争), 每个对象重试最多 3 次
                int retries = 3;
                auto rd_u32 = [&](uint16_t idx, uint8_t sub, uint32_t &out) {
                    for (int r = 0; r < retries; r++) {
                        if (ident_gen_.load() != gen) return;
                        std::vector<uint8_t> data;
                        std::string err_msg;
                        if (igh_sdo_upload(cfg_.master_index, (uint16_t)slave_idx, idx, sub, data, err_msg) &&
                            data.size() >= 4) {
                            out = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                                  ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
                            identity.ok = true;
                            return;
                        }
                        LOG_D("slave %d SDO upload 0x%04X:%u failed: %slave_idx", slave_idx, idx, sub, err_msg.c_str());
                        if (r + 1 < retries)
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                };

                // 0x1000:00 Device type
                rd_u32(0x1000, 0, identity.device_type);

                // 0x1008:00 Device name (ASCII, 去尾空白/NUL)
                for (int r = 0; r < retries; r++) {
                    if (ident_gen_.load() != gen) break;
                    std::vector<uint8_t> data;
                    std::string err_msg;
                    if (igh_sdo_upload(cfg_.master_index, (uint16_t)slave_idx, 0x1008, 0, data, err_msg) &&
                        !data.empty()) {
                        std::string nm((const char *)data.data(), data.size());
                        while (!nm.empty() &&
                               (nm.back() == '\0' || nm.back() == ' ' || nm.back() == '\r' ||
                                nm.back() == '\n' || nm.back() == '\t'))
                            nm.pop_back();
                        identity.name = std::move(nm);
                        if (!identity.name.empty()) identity.ok = true;
                        break;
                    }
                    LOG_D("slave %d SDO upload 0x1008:0 failed: %slave_idx", slave_idx, err_msg.c_str());
                    if (r + 1 < retries)
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }

                // 0x1018:01..04 Identity object
                rd_u32(0x1018, 1, identity.vendor);
                rd_u32(0x1018, 2, identity.product);
                rd_u32(0x1018, 3, identity.revision);
                rd_u32(0x1018, 4, identity.serial);
            }
        }

        /* 逐从站提交身份: do_start 的有界等待超时中止线程时, 已完成从站
         * 的身份不丢失 (坏从站会拖慢后续从站, 但前面健康的已完成)。
         * 同时更新 CoE 身份缓存 (跨重扫复用; 成功/失败都缓存)。 */
        {
            std::lock_guard<std::mutex> lock(layout_mtx_);
            if ((int)coe_idents_.size() <= slave_idx) coe_idents_.resize((size_t)slave_idx + 1);
            coe_idents_[(size_t)slave_idx] = identity;
            if (!cached) {
                const SlaveInfo &slave_info = master_.slave_info(slave_idx);
                if ((int)coe_cache_.size() <= slave_idx) coe_cache_.resize((size_t)slave_idx + 1);
                coe_cache_[(size_t)slave_idx].coe = identity;
                coe_cache_[(size_t)slave_idx].sii_vendor  = slave_info.vendor_id;
                coe_cache_[(size_t)slave_idx].sii_product = slave_info.product_code;
                coe_cache_[(size_t)slave_idx].sii_name    = slave_info.name;
            }
        }

        /* CoE 数据不规范检测: 提醒用户, 并对基本不可用的从站降到 PREOP
         * (最低限度安全运行: 不参与 process data, 避免固件不规范导致异常)。
         * 仅在「真正尝试过上传」时判定 —— PREOP 未就绪/缓存复用都不降级,
         * 否则降级请求会与 FSM 进 OP 冲突, 拖慢启动。 */
        if (attempted) {
            if (identity.device_type == 0 && identity.vendor == 0) {
                // 0x1000 与 0x1018 全部失败 → CoE 基本不可用
                set_slave_warning(slave_idx, "CoE 身份对象读取失败 (0x1000/0x1018 无响应), 已降级 PREOP");
                std::string err_msg;
                igh_request_state(cfg_.master_index, (uint16_t)slave_idx, 2, err_msg);
                LOG_W("slave %d CoE identity unavailable — 已降级 PREOP (最低限度运行)%slave_idx",
                      slave_idx, err_msg.empty() ? "" : (", 降级失败: " + err_msg).c_str());
            } else if (identity.name.empty()) {
                // 0x1000 有, 0x1008 缺失 → 固件对象字典不完整 (不规范但可识别)
                set_slave_warning(slave_idx, "CoE 0x1008 (设备名) 不存在, 固件对象字典不完整");
            }
        }
    }

    // 用 CoE 身份重新匹配 ESI 并重建布局 (含 tx_refs_ 换新);
    // coe_idents_ 已在上面逐从站提交, 此处仅重建布局。
    {
        std::lock_guard<std::mutex> lock(layout_mtx_);
        build_layout_locked();
    }

    // 仅通过 CoE 身份进行 ESI 匹配与安全判断; SII(EEPROM) 数据不参与
    // 安全判断 (SII 内容可能由用户/工具写入, 与固件 CoE 存在差异属正常,
    // 不应因此阻止从站运行)。此处仅保留纯提示性的警告, 不再降级 OP。
    for (int slave_idx = 0; slave_idx < n; slave_idx++) {
        const std::string &sii_name = master_.slave_info(slave_idx).name;
        const std::string &coe_name =
            (slave_idx < (int)coe_idents_.size() && coe_idents_[slave_idx].ok)
                ? coe_idents_[slave_idx].name : "";
        if (sii_name.empty() || coe_name.empty()) continue;

        // 忽略首尾空白、大小写不敏感比较
        auto trim_and_lower_eq = [](const std::string &a, const std::string &b) {
            size_t as = a.find_first_not_of(" \t\r\n");
            size_t bs = b.find_first_not_of(" \t\r\n");
            if (as == std::string::npos || bs == std::string::npos) return false;
            size_t ae = a.find_last_not_of(" \t\r\n");
            size_t be = b.find_last_not_of(" \t\r\n");
            if (ae - as != be - bs) return false;
            for (size_t i = 0; i <= ae - as; i++) {
                char x = a[as + i], y = b[bs + i];
                if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
                if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
                if (x != y) return false;
            }
            return true;
        };
        if (!trim_and_lower_eq(sii_name, coe_name)) {
            // 仅提示, 不降级: SII 名称与固件 0x1008 名称不一致
            set_slave_warning(slave_idx,
                "SII 名称与固件 CoE 名称不一致 (SII 数据可能被工具改写, 仅提示)");
        }
        std::lock_guard<std::mutex> lock(slave_mismatch_mtx_);
        slave_mismatch_.erase(slave_idx);
    }
    LOG_I("CoE identity resolved (gen=%d)", gen);
}

void Engine::apply_pending_writes(EthercatMaster &master)
{
    std::unique_lock<std::mutex> lock(write_mtx_, std::try_to_lock);
    if (!lock.owns_lock() || pending_writes_.empty()) return;

    for (const auto &write_val : pending_writes_) {
        const PdoEntry *entry = master.registry_find(write_val.slave, write_val.index, write_val.subindex);
        if (!entry) {
            // 静默跳过会掩盖「index/subindex 不匹配」的写入丢失, 显式告警
            LOG_W("pdo write dropped: S%d 0x%04X:%02X not in registry",
                  write_val.slave, write_val.index, write_val.subindex);
            continue;
        }
        LOG_D("pdo write: S%d 0x%04X:%02X type=%d off=%d bitpos=%d len=%u out=%d val=%g",
              write_val.slave, write_val.index, write_val.subindex, (int)write_val.type, entry->offset, entry->bit_pos,
              entry->bit_length, (int)entry->is_output, write_val.value);
        write_pdo_from_double(master, write_val.slave, *entry, write_val.type, write_val.value);
    }
    pending_writes_.clear();
}

void Engine::rt_on_cycle(EthercatMaster &master, uint64_t cycle)
{
    if (stop_requested_.load(std::memory_order_acquire)) {
        ecat::rt_loop_stop();
        return;
    }
    if (estop_.exchange(false)) {
        for (int slave_idx = 0; slave_idx < master.slave_count(); slave_idx++)
            master.zero_rx_domain(slave_idx);
        // 急停时丢弃已排队但未应用的 RxPDO 写, 保证输出保持清零
        std::unique_lock<std::mutex> lock(write_mtx_, std::try_to_lock);
        if (lock.owns_lock()) pending_writes_.clear();
    }

    // 逐从站清空 RxPDO 输出 (一键清空按钮): 清零该从站全部输出条目,
    // 并丢弃其已排队但未应用的写, 避免清空后被待写值覆盖。
    const uint32_t clear_mask = clear_rxpdo_mask_.exchange(0, std::memory_order_relaxed);
    if (clear_mask) {
        for (int slave_idx = 0; slave_idx < master.slave_count(); slave_idx++) {
            if (clear_mask & (1u << slave_idx))
                master.zero_rx_domain(slave_idx);
        }
        std::unique_lock<std::mutex> lock(write_mtx_, std::try_to_lock);
        if (lock.owns_lock()) {
            pending_writes_.erase(
                std::remove_if(pending_writes_.begin(), pending_writes_.end(),
                               [clear_mask](const PdoWriteValue &w) {
                                   return (clear_mask & (1u << w.slave)) != 0;
                               }),
                pending_writes_.end());
        }
    }

    apply_pending_writes(master);

    Snapshot snap;
    snap.cycle        = cycle;
    snap.timestamp_us = now_us();
    snap.slave_count  = (uint8_t)master.slave_count();

    // 状态刷新 (AL 状态 + 物理链路 + 拓扑变化检测) 含 ioctl, 只每 kStatusInterval
    // 周期做一次, 避免 RT 周期路径每次 syscall 造成抖动; 其余周期沿用最近一次刷新值。
    //
    // 热插拔判定 (IgH 行为):
    //  - 拔线: 从站失联 → slaves_responding 立即下降, 但上游链路仍 up → 仅标记离线
    //    (该从站及其下游不响应; 不重扫, 不影响仍在线的其它从站)。
    //  - 插线: 物理插拔必然经历链路断开/恢复 → link_up 翻转 (1→0 或 0→1) → 重扫。
    if ((cycle % kStatusInterval) == 0) {
        master.mark_slave_states_dirty();
        ec_master_info_t minfo {};
        ec_master_state_t mstate {};
        bool minfo_ok = (ecrt_master(master.raw_master(), &minfo) == 0);
        bool mstate_ok = (ecrt_master_state(master.raw_master(), &mstate) == 0);
        int link = minfo_ok ? (minfo.link_up ? 1 : 0) : -1;
        int responding = mstate_ok ? (int)mstate.slaves_responding : -1;
        int topology_count = minfo_ok ? (int)minfo.slave_count : -1;
        if (link >= 0) last_link_up_ = (uint8_t)link;

        /* responding 对称消抖: 插回网线瞬间广播 WC 会瞬时波动 (掉 0 或双计
         * 成 4), 直接使用会导致 op_count/online 瞬时归零、拓扑检测误报
         * 「新从站接入/总线恢复」。这里仅在「变化持续 ≥1s」时才接受新值,
         * 瞬时波动沿用上一稳定值; 该消抖值同时用于显示与拓扑检测。 */
        int responding_debounced_prev = last_responding_debounced_;
        if (responding >= 0) {
            if (last_responding_debounced_ < 0) {
                last_responding_debounced_ = responding;      // 首次: 直接采纳
                responding_change_since_ms_ = 0;
            } else if (responding != last_responding_debounced_) {
                if (responding_change_since_ms_ == 0) {
                    responding_change_since_ms_ = now_ms();
                }
                if ((now_ms() - responding_change_since_ms_) >= 1000) {
                    last_responding_debounced_ = responding;  // 持续变化: 接受
                    responding_change_since_ms_ = 0;
                }
            } else {
                responding_change_since_ms_ = 0;              // 无变化: 重置
            }
        }

        // 读 AL 状态 (每从站)。OP 计数只统计仍响应的从站 (拔线后失联从站的
        // AL 状态可能残留 OP 位)。用「消抖后的响应数」而非瞬时 responding,
        // 避免插回网线瞬间广播 WC 波动导致 op_count 瞬时归零。
        int op_count = 0;
        for (int i = 0; i < master.slave_count(); i++) {
            uint8_t al_state = master.slave_al_state(i);
            last_al_state_[i] = al_state;
            if ((al_state & 0x08) &&
                    (last_responding_debounced_ < 0 || i < last_responding_debounced_)) op_count++;
        }
        last_op_count_ = op_count;

        // 拓扑变化检测 (用消抖后的响应数, 避免瞬时波动误报)
        bool link_flip = (link >= 0 && last_link_up_prev_ >= 0 && link != last_link_up_prev_);
        bool lost_responders = (responding_debounced_prev >= 0 &&
                                last_responding_debounced_ >= 0 &&
                                last_responding_debounced_ < responding_debounced_prev);
        // 新从站接入: 响应数必须「超过当前配置的从站数」(真正多出一个从站)。
        // 不能用瞬时 responding —— 状态切换/环形重闭合会瞬时双计 (如 4>2) 误报。
        bool gained_responders = (last_responding_debounced_ >= 0 &&
                                  last_responding_debounced_ > master.slave_count());
        // 总线断电后恢复: 消抖后的响应数从 0 (持续无响应) 回升到 >0。
        // 瞬时 0 响应 (帧瞬态丢失) 不会让消抖值降到 0, 故不会误触发重扫。
        const bool in_suppress = ((int64_t)now_ms() <
            suppress_auto_rescan_until_ms_.load(std::memory_order_relaxed));
        bool recovery_from_down = (!in_suppress &&
                responding_debounced_prev == 0 && last_responding_debounced_ > 0);
        // 恢复重扫 (dir=4) 已挂起时, 不降级为断开/链路事件 —— 防止恢复期抖动
        // (0→1→0→1) 把「总线恢复重扫」冲掉。
        const bool recovery_pending =
            (topo_event_dir_.load(std::memory_order_relaxed) == 4);
        if (lost_responders && !recovery_pending) {
            // 断开: 响应从站数下降且链路仍 up → 不重扫, 仅标记离线并提示
            topo_change_ms_.store(now_ms(), std::memory_order_relaxed);
            topo_event_dir_.store(1, std::memory_order_relaxed);
            bool was_unset = !topo_changed_.exchange(true, std::memory_order_relaxed);
            if (was_unset)
                LOG_W("slave disconnect detected: responding %d -> %d (link=%d) "
                      "— 标记离线, 不自动重扫",
                      responding_debounced_prev, last_responding_debounced_, link);
        } else if (recovery_from_down) {
            // 总线断电后恢复: 触发自动重扫 (dir=4), 经 debounce 后重新加载全部从站
            topo_change_ms_.store(now_ms(), std::memory_order_relaxed);
            topo_event_dir_.store(4, std::memory_order_relaxed);
            attach_events_.fetch_add(1, std::memory_order_relaxed);
            bool was_unset = !topo_changed_.exchange(true, std::memory_order_relaxed);
            if (was_unset)
                LOG_W("bus recovery: responding %d -> %d — 将自动重扫重新加载从站",
                      responding_debounced_prev, last_responding_debounced_);
        } else if (gained_responders) {
            // 新从站接入 (响应数超过配置数): 自动重扫候选 (经 debounce 后加载, 前端提示)
            topo_change_ms_.store(now_ms(), std::memory_order_relaxed);
            topo_event_dir_.store(2, std::memory_order_relaxed);
            attach_events_.fetch_add(1, std::memory_order_relaxed);
            bool was_unset = !topo_changed_.exchange(true, std::memory_order_relaxed);
            if (was_unset)
                LOG_W("new slave attached (responding %d > configured %d) — 将自动重扫加载",
                      last_responding_debounced_, master.slave_count());
        } else if (link_flip) {
            // 链路抖动/同一从站重插 (响应数未变): 仅提示, 不自动重扫
            topo_change_ms_.store(now_ms(), std::memory_order_relaxed);
            topo_event_dir_.store(3, std::memory_order_relaxed);
            bool was_unset = !topo_changed_.exchange(true, std::memory_order_relaxed);
            if (was_unset)
                LOG_W("link flip (responding %d unchanged, link %d -> %d) — 仅提示",
                      last_responding_debounced_, last_link_up_prev_, link);
        }

        last_topology_count_ = topology_count;
        last_responding_ = responding;
        last_link_up_prev_ = link;
    }

    // per-slave online: 菊花链+ebus 供电, 失联从站及其下游不响应 →
    // 前 responding 个从站在线, 其后全部离线 (INIT/PREOP/OP 均在线,
    // 只要该从站响应主站即算在线, 与 AL 状态无关)。用消抖后的响应数,
    // 避免插回网线瞬间瞬时 0 响应导致 online 全 0。
    const int responding_now = last_responding_debounced_ >= 0
            ? last_responding_debounced_ : master.slave_count();
    // Ensure responding_now is within valid bounds
    const int safe_responding = std::max(0, std::min(responding_now, master.slave_count()));
    // Clamp iteration to avoid array bounds violations (kMaxSlaves = 16)
    const int iteration_limit = std::min(master.slave_count(), 16);
    for (int i = 0; i < iteration_limit; i++) {
        snap.slaves[i].al_state = last_al_state_[i];
        snap.slaves[i].online   = (i < safe_responding) ? 1 : 0;
    }
    snap.op_count = last_op_count_;
    snap.link_up  = last_link_up_;

    auto tx_ref_list = tx_refs_;   // 原子拷贝 shared_ptr (身份解析换新后本周期即用新表)
    int tx_idx = 0;
    if (tx_ref_list) {
        for (const auto &tx_ref : *tx_ref_list) {
            if (tx_idx >= kMaxPdoEntries) break;
            snap.tx[tx_idx].slave    = (uint8_t)tx_ref.slave;
            snap.tx[tx_idx].index    = tx_ref.entry.index;
            snap.tx[tx_idx].subindex = tx_ref.entry.subindex;
            snap.tx[tx_idx].type     = (uint8_t)tx_ref.type;
            snap.tx[tx_idx].value    = read_pdo_as_double(master, tx_ref.slave, tx_ref.entry, tx_ref.type);
            // 8/16/32 位且字节对齐时保存原始无符号值, 供前端 u8/s8/u16/s16/u32/s32/f32 重解释
            snap.tx[tx_idx].raw      = (tx_ref.entry.bit_length == 8 || tx_ref.entry.bit_length == 16 ||
                                tx_ref.entry.bit_length == 32)
                                   ? read_pdo_raw(master, tx_ref.slave, tx_ref.entry) : 0;
            tx_idx++;
        }
    }
    snap.tx_count        = (uint16_t)tx_idx;
    snap.max_latency_us  = last_stats_.max_latency_us;
    snap.max_exec_us     = last_stats_.max_exec_us;
    snap.overrun_count   = last_stats_.overrun_count;

    store_.publish(snap);
    op_count_.store(last_op_count_);
}

void Engine::rt_on_stats(const RtStats &stats)
{
    last_stats_ = stats;
}

} // namespace ecat
