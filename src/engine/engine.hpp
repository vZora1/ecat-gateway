/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    engine.hpp
 * @brief   EtherCAT 引擎: 生命周期状态机 + 命令队列 + RT 回调 + PDO 读写
 *
 * 线程模型:
 *   - 控制线程 (Engine::thread_main): 唯一持有 EthercatMaster, 串行处理命令
 *     (start/stop/restart/rescan/mode/cycle/pdo_write/slave_state)。
 *   - RT 线程 (start 时由控制线程创建): 跑 ecat::rt_loop_run 周期收发,
 *     每周期写 PDO 快照 + 应用待写 RxPDO。
 *   - 网络线程: 通过 command() 阻塞下发命令; 通过 read_snapshot()/layout_copy()
 *     无锁/加锁读取。
 */
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../common/config.hpp"
#include "../common/json_util.hpp"
#include "ecat_master.hpp"
#include "ecat_rt.hpp"
#include "esi.hpp"
#include "snapshot.hpp"
#include "types.hpp"

namespace ecat {

/** RT 读取用: 解析后的 TxPDO 条目引用。 */
struct TxEntryRef {
    int      slave;
    PdoEntry entry;
    PdoType  type;
};

/** 待写 RxPDO 值。 */
struct PdoWriteValue {
    int      slave;
    uint16_t index;
    uint8_t  subindex;
    PdoType  type;
    double   value;
};

/** RxPDO 上次成功下发的值 (缓存用于 UI 回显)。
 *  键为 (index << 8) | subindex, 值为下发时的数值与类型 (类型可被用户切换)。 */
struct RxCachedValue {
    double  value;
    PdoType type;
};

class Engine {
public:
    explicit Engine(const Config &cfg);
    ~Engine();

    void start_thread();
    void shutdown();

    // ---- 只读查询 (线程安全, 无需引擎往返) ----
    void read_snapshot(Snapshot &dst) const { store_.read(dst); }
    Layout layout_copy() const;

    const Config &cfg() const { return cfg_; }
    EsiRepository &esi() { return esi_; }

    int      state() const { return state_.load(); }          // 0=stopped 1=scanned 2=running
    int      cycle_us() const { return cycle_us_.load(); }
    bool     dc_mode() const { return mode_.load() != 0; }
    int      slave_count() const { return slave_count_.load(); }
    int      op_count() const { return op_count_.load(); }
    int      responding_count() const { return last_responding_; }
    /** 长操作状态 (引擎线程执行中, 供前端提示): 0=无 1=启动 2=重扫 3=重启。 */
    int      op_state() const { return op_state_.load(std::memory_order_relaxed); }
    int64_t  op_start_s() const { return op_start_s_.load(std::memory_order_relaxed); }
    /** 新从站接入事件计数 (热插拔检测, 供 UI 提示「需手动重扫」)。 */
    uint32_t attach_events() const { return attach_events_.load(std::memory_order_relaxed); }
    bool     slave_mismatch(int pos) const;
    /** 该从站的 ESI 文件是否未找到 (未找到 → 被无条件按在 PREOP, 前端提示上传 ESI)。 */
    bool     slave_esi_missing(int pos) const;
    /** ESI 匹配是否处于兼容性模式 (只按 Product Code + Serial)。 */
    bool     esi_compat_mode() const;
    /** 切换 ESI 兼容性模式: 只按 Product Code + Serial 匹配 ESI 文件。
     *  @param enabled true = 兼容性模式
     *  @param persist true = 同时写回配置文件 (进程重启/重新上电仍生效)
     *  立即对后续匹配生效; 已在运行/已建布局的从站需「重启主站」或「重新扫描」
     *  才会按新模式重新匹配。 */
    void     set_esi_compat_mode(bool enabled, bool persist = true);
    /** 从站警告 (XML/CoE 数据不规范等), 供 UI 提醒。 */
    void     set_slave_warning(int pos, const std::string &warning);
    void     clear_slave_warnings();
    std::vector<std::string> slave_warnings(int pos) const;
    int64_t  start_time_s() const { return start_time_s_.load(); }

    // ---- 变更命令 (阻塞, 引擎线程执行) ----
    nlohmann::json command(const std::string &op, const nlohmann::json &params);

    /** 请求急停: 下一 RT 周期清零所有从站 RxPDO 输出 (无阻塞)。 */
    void request_estop() { estop_.store(true); }

    /** 请求清空指定从站的全部 RxPDO 输出 (无阻塞, 下一 RT 周期生效)。
     *  同时清掉该从站的已下发值缓存, 使前端回显为 0。 */
    void request_clear_rxpdo(int pos) {
        if (pos >= 0 && pos < 32)
            clear_rxpdo_mask_.fetch_or(1u << pos, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(rx_cache_mtx_);
        rx_value_cache_.erase(pos);
    }

    /** 取某从站 RxPDO 已下发值的缓存快照 (键 (index<<8)|subindex → {值,类型})。
     *  供前端重新打开/多客户端打开时回显用户上次配置的值。 */
    std::map<uint32_t, RxCachedValue> rx_value_cache_copy(int pos) const {
        std::lock_guard<std::mutex> lock(rx_cache_mtx_);
        auto iter = rx_value_cache_.find(pos);
        return (iter == rx_value_cache_.end()) ? std::map<uint32_t, RxCachedValue>{}
                                               : iter->second;
    }

    /* ---- 模块化设备 Profile (Module/Slot) ---- */
    /** 取某从站当前配置的模块列表 (ModuleIdent, 槽位实例顺序; 空 = 用 ESI 默认)。 */
    std::vector<uint32_t> slot_config_copy(int pos) const {
        std::lock_guard<std::mutex> lock(slot_cfg_mtx_);
        auto iter = slot_config_.find(pos);
        return (iter == slot_config_.end()) ? std::vector<uint32_t>{} : iter->second;
    }
    /** 记录某从站的模块配置 (由 slot_apply 命令写入成功 0xF030 后调用)。 */
    void set_slot_config(int pos, const std::vector<uint32_t> &idents) {
        std::lock_guard<std::mutex> lock(slot_cfg_mtx_);
        slot_config_[pos] = idents;
    }
    void clear_slot_config(int pos) {
        std::lock_guard<std::mutex> lock(slot_cfg_mtx_);
        slot_config_.erase(pos);
    }

private:
    struct Command {
        std::string               op;
        nlohmann::json            params;
        std::promise<nlohmann::json> promise;
    };

    void thread_main();
    /** 清空 RxPDO 已下发值缓存 (停主站/启动/急停/清0 时输出已复位, 缓存需同步)。 */
    void clear_rx_value_cache() {
        std::lock_guard<std::mutex> lock(rx_cache_mtx_);
        rx_value_cache_.clear();
    }
    void do_start(const nlohmann::json &params, nlohmann::json &out);
    void do_stop(nlohmann::json &out);
    void do_rescan(nlohmann::json &out);
    /** 急停: 清零全部 RxPDO 并下发 → 从站切 INIT → 停止主站。 */
    void do_estop(nlohmann::json &out);
    void do_pdo_write(const nlohmann::json &params, nlohmann::json &out);
    void do_slave_state(const nlohmann::json &params, nlohmann::json &out);
    // 上传 ESI + 转 SII + 烧写从站 EEPROM (三步合一)
    void do_slave_esi_apply(const nlohmann::json &params, nlohmann::json &out);
    void do_slave_eeprom_format(const nlohmann::json &params, nlohmann::json &out);
    /** 模块化设备 Profile: 保存模块(Slot)配置 —— 写 CoE 0xF030 (数量+ModuleIdent
     *  列表) 到从站, 使从站按新模块重建 PDO 分配, 随后重扫使配置生效。 */
    void do_slave_slots_apply(const nlohmann::json &params, nlohmann::json &out);
    /** esi_apply/eeprom_format 中途失败时, 尽量把主站恢复到操作前的运行状态
     *  (was_running=true 才尝试; 失败仅记录日志, 不覆盖原始错误)。 */
    void restore_after_stop(bool was_running);

    void build_layout();
    void build_layout_locked();       // 要求已持有 layout_mtx_
    /** 读取每个从站的 ESC 寄存器 0x0012 (Configured Station Alias) 覆盖布局里的
     *  alias —— IgH 的 ec_slave_info_t.alias 来自 SII(EEPROM), 别名只写进 ESC
     *  寄存器时它会显示 0。须在主站 activate 之后调用。 */
    void refresh_slave_aliases();
    /** CoE PDO 分配为空的方向, 用匹配 ESI 的 PDO 列表补齐 (启动时调用一次)。
     *  模块化设备 (ETG.5001.1): 把已配置模块的 PDO 并入 SM2/SM3, 并把该从站
     *  加入 force_esi_slaves (强制以 ESI 列表为准, 因为 SII 不含模块 PDO)。 */
    std::vector<std::vector<EsSyncPdos>> build_esi_pdo_fallback(std::set<int> &force_esi_slaves);
    void resolve_entry_names(int gen);
    void resolve_identity(int gen);   // CoE 身份 (0x1000/0x1008/0x1018) → 重新匹配 ESI
    void check_auto_rescan();         // 拓扑变化后的自动重扫决策 (控制线程每 500ms)
    void apply_pending_writes(EthercatMaster &master);
    void rt_on_cycle(EthercatMaster &master, uint64_t cycle);
    void rt_on_stats(const RtStats &stats);

    /** 标记长操作开始 (1=启动 2=重扫 3=重启), 供前端提示; 结束须调用 end_long_op。 */
    void begin_long_op(int kind);
    void end_long_op();

    Config cfg_;
    EsiRepository esi_;

    /** 从站 CoE 身份对象 (SDO 上传读取; 读取失败字段为 0/空)。 */
    struct SlaveCoEIdentity {
        bool        ok      = false;   // 至少读到一项
        uint32_t    device_type = 0;   // 0x1000
        std::string name;             // 0x1008
        uint32_t    vendor   = 0;     // 0x1018:01
        uint32_t    product  = 0;     // 0x1018:02
        uint32_t    revision = 0;     // 0x1018:03
        uint32_t    serial   = 0;     // 0x1018:04
    };

    // 状态
    std::atomic<int>      state_{0};
    std::atomic<int>      cycle_us_{1000};
    std::atomic<int>      mode_{0};          // 0=freerun 1=dc
    std::atomic<int>      slave_count_{0};
    std::atomic<int>      op_count_{0};
    std::atomic<int64_t>  start_time_s_{0};
    std::atomic<bool>     estop_{false};
    // 请求清空 RxPDO 的从站位掩码 (逐从站清空, RT 线程消费)
    std::atomic<uint32_t> clear_rxpdo_mask_{0};
    // 长操作状态 (引擎线程执行中): 0=无 1=启动 2=重扫 3=重启; op_start_s_ 为墙钟秒
    std::atomic<int>      op_state_{0};
    std::atomic<int64_t>  op_start_s_{0};

    SnapshotStore store_;

    mutable std::mutex layout_mtx_;
    Layout layout_;
    std::vector<SlaveCoEIdentity> coe_idents_;   // CoE 身份 (受 layout_mtx_ 保护)
    std::atomic<bool> ident_done_{false};        // PREOP 阶段身份上传完成标志

    /** 待读取从站别名寄存器 (ESC 0x0012)。启动/重扫后置位, 由控制线程在
     *  RT 循环稳定发报后执行一次 (提前读会让 ioctl 永久阻塞)。 */
    std::atomic<bool> alias_refresh_pending_{false};

    /** CoE 身份缓存 (跨 stop/rescan 复用, 不清空): 重扫/重启时避免对脆弱
     *  CoE 从站重复 SDO 上传 (慢且可能触发固件掉线)。按位置索引, 复用前用
     *  SII 签名 (vendor/product/name) 校验是同一物理从站。受 layout_mtx_ 保护。 */
    struct CoEIdentityCache {
        SlaveCoEIdentity coe;
        uint32_t   sii_vendor  = 0;
        uint32_t   sii_product = 0;
        std::string sii_name;
    };
    std::vector<CoEIdentityCache> coe_cache_;

    EthercatMaster master_;
    // RT 线程每周期拷贝一次 shared_ptr (原子操作), 身份/类型更新后整体换新, 无锁安全
    std::shared_ptr<const std::vector<TxEntryRef>> tx_refs_;

    // 命令队列 (网络 → 控制线程)
    std::thread th_;
    std::mutex  cmd_mtx_;
    std::condition_variable cmd_cv_;
    std::deque<Command> cmd_q_;

    std::atomic<bool> shutdown_{false};
    std::atomic<bool> stop_requested_{false};

    // RT 线程
    std::thread rt_th_;

    // 条目名称解析线程 (start 后异步读取 SDO 字典名称)
    std::thread name_th_;
    std::atomic<int> name_gen_{0};   // 名称解析代际号: 重启时 +1 令旧线程尽快退出

    // CoE 身份读取线程 (start 后异步读取 0x1000/0x1008/0x1018 → 重新匹配 ESI)
    std::thread ident_th_;
    std::atomic<int> ident_gen_{0};

    // 待写 RxPDO (控制线程 append, RT 线程 try_lock 后应用)
    std::mutex write_mtx_;
    std::vector<PdoWriteValue> pending_writes_;

    // RxPDO 已下发值缓存: position → ((index<<8)|subindex → {值,类型})。
    // 供前端重新打开/多客户端打开时回显用户上次配置的值 (写命令时更新,
    // 清0/停主站/重启主站时清空 —— 那些操作会把实际输出复位)。
    mutable std::mutex rx_cache_mtx_;
    std::map<int, std::map<uint32_t, RxCachedValue>> rx_value_cache_;

    // 状态刷新: AL 状态与物理链路 (ecrt_master) 的 ioctl 只每 kStatusInterval 周期
    // 刷新一次 (1kHz 下 20ms), 保证 RT 周期路径零 ioctl, 降低抖动
    static constexpr int kStatusInterval = 20;    // 刷新间隔 (周期数)
    std::array<uint8_t, kMaxSlaves> last_al_state_{};   // 最近一次刷新值 (RT 线程)
    int      last_op_count_    = 0;
    uint8_t  last_link_up_     = 1;   // 全局物理链路 (总线级)
    int      last_link_up_prev_ = 1;  // 上次全局链路 (变化检测; -1=未知)
    int      last_topology_count_ = 0; // 上次扫描的 slave_count (ioctl ecrt_master)
    int      last_responding_  = 0;   // 上次响应的从站数 (ecrt_master_state)
    int      last_responding_debounced_ = -1; // 对称消抖后的响应从站数 (-1=未初始化)
    int64_t  responding_change_since_ms_ = 0; // 响应数开始变化的时刻 (对称消抖)
    // 拓扑变化检测 (RT 线程置位, 控制线程消费)
    std::atomic<bool>  topo_changed_{false};
    std::atomic<int64_t> topo_change_ms_{0};
    std::atomic<int>   topo_event_dir_{0};   // 1=拔线(断开) 2=新从站接入 3=链路抖动 4=总线断电恢复(均经 debounce 自动重扫, 1/3 除外)
    std::atomic<uint32_t> attach_events_{0}; // 新从站/总线恢复事件计数 (前端提示)
    // 热插拔自动加载 (auto_rescan): 仅控制线程访问
    bool     attach_pending_ = false;        // 已检测到新从站, 等待 debounce 后自动重扫
    int64_t  attach_detected_ms_ = 0;        // 检测到新从站的时间 (debounce 起点)
    int64_t  last_auto_rescan_ms_ = 0;       // 上次自动重扫时间 (cooldown)
    // 状态切换后的自动重扫抑制窗口 (状态切换会让响应数波动, 期间忽略拓扑事件)
    std::atomic<int64_t> suppress_auto_rescan_until_ms_{0};
    // 状态切换 5 秒冷却 (防止快速连续切换导致 FSM 重配、响应数波动误判热插拔)
    std::atomic<int64_t> last_slave_state_ms_{0};
    // SII vs CoE 身份不匹配的从站集合 (resolve_identity 维护; 供前端提示下载正确 ESI)
    std::set<int> slave_mismatch_;
    mutable std::mutex slave_mismatch_mtx_;
    /* ESI 文件未匹配到的从站集合 (build_layout_locked 维护)。这类从站的 PDO
     * 参数名/类型无权威来源 (仅 SII/CoE 回退), 主站无法保证过程数据配置正确,
     * 因此**完全不为其配置 PDO** (setup_pdos_all 跳过) —— IgH 的 FSM 没有
     * sync manager 可配, 自然停在 PREOP 不进 OP (不震荡: 从站状态灯规律闪烁)。
     * 前端据此提示用户上传对应 ESI 文件。 */
    std::set<int> esi_missing_;
    mutable std::mutex esi_missing_mtx_;
    /* 模块化设备 Profile (ETG.5001.1): position → 当前配置的模块列表
     * (槽位实例顺序, 值为 ModuleIdent)。由「Slot 配置」写入 0xF030 后更新;
     * 未配置时回退 ESI 的 Default 模块。 */
    std::map<int, std::vector<uint32_t>> slot_config_;
    mutable std::mutex slot_cfg_mtx_;
    std::vector<std::vector<std::string>> slave_warnings_;
    mutable std::mutex slave_warn_mtx_;
    std::set<int> coe_bad_;   // CoE 字典异常从站 (名称线程跳过), 由命令线程重置
    mutable std::mutex coe_bad_mtx_;
    // 状态稳定性监控 (从站状态频繁变化 → 降级 PREOP 隔离)
    std::vector<uint8_t> stab_last_state_;
    std::vector<int>     stab_changes_;
    int64_t              stab_window_start_ = 0;
    std::set<int>        unstable_;
    bool                 isolate_restart_done_ = false;
    void check_slave_stability();
    std::set<int> slave_mismatch_snapshot() const {
        std::lock_guard<std::mutex> lk(slave_mismatch_mtx_);
        return slave_mismatch_;
    }
    /** ESI 未找到的从站集合快照 (供启动时计算期望 OP 数 / 周期强制 PREOP)。 */
    std::set<int> esi_missing_snapshot() const {
        std::lock_guard<std::mutex> lk(esi_missing_mtx_);
        return esi_missing_;
    }

    RtStats last_stats_;
};

} // namespace ecat
