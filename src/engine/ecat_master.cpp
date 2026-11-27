/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    ecat_master.cpp
 * @brief   EthercatMaster 实现
 */

#include "ecat_master.hpp"

#include <cstdio>
#include <cstring>
#include <ctime>

namespace ecat {

/* ================================================================ */

EthercatMaster::~EthercatMaster()
{
    close();
}

/* ---- open ---- */

bool EthercatMaster::open(Mode mode, int master_index)
{
    close();
    mode_ = mode;

    if (master_index < 0) master_index = 0;
    master_ = ecrt_request_master((unsigned int)master_index);
    if (!master_) {
        std::fprintf(stderr, "[FATAL] Failed to request master %d\n", master_index);
        return false;
    }

    ec_master_info_t master_info;
    if (ecrt_master(master_, &master_info) < 0) {
        std::fprintf(stderr, "[FATAL] Failed to get master info\n");
        ecrt_release_master(master_);  // 防止内核句柄泄漏
        master_ = nullptr;
        return false;
    }
    if (master_info.slave_count > kMaxSlaves) {
        // 框架数组大小为 kMaxSlaves, 超出部分无法管理, 截断并警告
        std::fprintf(stderr,
                     "[WARN] Bus has %u slaves but framework supports only "
                     "%d — ignoring the rest\n",
                     master_info.slave_count, kMaxSlaves);
    }
    slave_count_ = (master_info.slave_count > kMaxSlaves)
                   ? kMaxSlaves : (int)master_info.slave_count;
    if (!slave_count_) {
        std::fprintf(stderr, "[FATAL] No slaves on bus\n");
        ecrt_release_master(master_);  // 防止内核句柄泄漏
        master_ = nullptr;
        return false;
    }

    std::printf("[INFO] Bus: %d slave(s)\n", slave_count_);

    /* 热插拔后从站可能刚上电, SII(EEPROM) 尚未就绪 —— `ecrt_master_get_slave`
     * 会返回 vendor_id=0/product_code=0 (或被标记 E/error)。此时若立即创建
     * slave config 会因 vendor/product 不匹配而无法配置 PDO, 从站停在 PREOP。
     * 这里等待每个从站 SII 就绪 (vendor_id 非 0) 再继续, 最多 etc__sii_retry*interval。 */
    const int sii_max_retry = 100;              // 100 次
    const int sii_interval_ms = 200;            // ×200ms = 最长 20s
    std::vector<bool> sii_ready((size_t)slave_count_, false);
    for (int retry = 0; retry < sii_max_retry; retry++) {
        bool all_ready = true;
        for (int i = 0; i < slave_count_; i++) {
            if (sii_ready[i]) continue;
            ec_slave_info_t sii{};
            if (ecrt_master_get_slave(master_, i, &sii) == 0 && sii.vendor_id != 0) {
                sii_ready[i] = true;
            } else {
                all_ready = false;
            }
        }
        if (all_ready) break;
        timespec ts{};
        ts.tv_nsec = (long)sii_interval_ms * 1000000L;
        clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, nullptr);
    }
    int sii_unready = 0;
    for (int i = 0; i < slave_count_; i++)
        if (!sii_ready[i]) sii_unready++;
    if (sii_unready)
        std::fprintf(stderr,
                     "[WARN] %d slave(s) SII not ready after wait "
                     "(will still attempt config)\n", sii_unready);

    int configs_ok = 0;
    for (int i = 0; i < slave_count_; i++) {
        ec_slave_info_t slave_info{};
        if (ecrt_master_get_slave(master_, i, &slave_info) < 0) continue;

        slaves_[i].name         = slave_info.name;
        slaves_[i].vendor_id    = slave_info.vendor_id;
        slaves_[i].product_code = slave_info.product_code;
        slaves_[i].position     = slave_info.position;
        slaves_[i].alias        = slave_info.alias;

        std::printf("  S%d: pos=%u alias=%u  0x%08X:0x%08X  \"%s\"\n",
                    i, slave_info.position, slave_info.alias,
                    slave_info.vendor_id, slave_info.product_code, slave_info.name);

        // alias=0 表示按环形位置寻址; position 是从站在总线上的实际位置
        slave_configs_[i] = ecrt_master_slave_config(
                master_, 0, slave_info.position, slave_info.vendor_id, slave_info.product_code);
        if (!slave_configs_[i]) {
            std::fprintf(stderr, "  S%d: config failed\n", i);
            continue;
        }
        configs_ok++;

        domains_[i] = ecrt_master_create_domain(master_);
        if (!domains_[i])
            std::fprintf(stderr, "  S%d: domain failed\n", i);
    }

    if (!configs_ok) {
        std::fprintf(stderr, "[FATAL] No slave configurations created\n");
        ecrt_release_master(master_);
        master_ = nullptr;
        slave_count_ = 0;
        return false;
    }

    return true;
}

/* ---- activate ---- */

bool EthercatMaster::activate()
{
    if (!master_) {
        std::fprintf(stderr, "[FATAL] Master not opened\n");
        return false;
    }
    if (ecrt_master_activate(master_)) {
        std::fprintf(stderr, "[FATAL] Activation failed\n");
        return false;
    }
    active_ = true;

    for (int i = 0; i < slave_count_; i++) {
        if (domains_[i]) {
            domain_data_[i] = ecrt_domain_data(domains_[i]);
            domain_size_[i] = (int)ecrt_domain_size(domains_[i]);  // 一次性缓存, RT 零 ioctl
        }
    }

    for (int i = 0; i < slave_count_; i++) {
        ec_slave_info_t slave_info{};
        if (ecrt_master_get_slave(master_, i, &slave_info) < 0) continue;
        std::printf("[INFO]   S%d: al_state=0x%02X\n", i, slave_info.al_state);
    }

    return true;
}

/* ---- wait_for_op ---- */

int EthercatMaster::wait_for_op(int timeout_ms, int expected_op)
{
    if (!master_) return 0;

    /* 期望进入 OP 的从站数: 默认全部; 被有意保持在 PREOP 的从站 (如 ESI 未找到)
     * 不计入, 否则每轮都会白等满超时。 */
    const int expect = (expected_op >= 0 && expected_op <= slave_count_)
                           ? expected_op : slave_count_;

    timespec wakeup{};
    clock_gettime(CLOCK_MONOTONIC, &wakeup);

    int64_t deadline_ns    = (int64_t)timeout_ms * 1000000L;
    int64_t elapsed_ns     = 0;
    int64_t wait_cycle_ns  = (cycle_ns > 0) ? (int64_t)cycle_ns : 2000000L;

    std::printf("[INFO] Waiting OP (max %d ms, expect %d/%d)...\n",
                timeout_ms, expect, slave_count_);

    int op_count = 0;
    int64_t refused_since_ns = -1;   // 从站明确拒绝状态迁移的起始时刻
    while (elapsed_ns < deadline_ns) {
        /* 归一化时间戳累加: 任意周期长度都不会使 tv_nsec 溢出 */
        wakeup.tv_nsec += wait_cycle_ns;
        wakeup.tv_sec  += wakeup.tv_nsec / 1'000'000'000L;
        wakeup.tv_nsec %= 1'000'000'000L;
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wakeup, nullptr);
        elapsed_ns += wait_cycle_ns;

        if (mode_ == Mode::DC) {
            uint64_t app_time_ns = (uint64_t)wakeup.tv_sec * 1'000'000'000ULL
                                   + (uint64_t)wakeup.tv_nsec;
            ecrt_master_application_time(master_, app_time_ns);
        }

        ecrt_master_receive(master_);

        for (int i = 0; i < slave_count_; i++) {
            if (!domains_[i]) continue;
            ec_slave_info_t slave_info{};
            if (ecrt_master_get_slave(master_, i, &slave_info) < 0) continue;
            /* 只比较状态位 (bit0-3), 屏蔽错误标志位 (bit4+) */
            if ((slave_info.al_state & 0x0F) >= 4)  // SAFEOP 及以上
                ecrt_domain_process(domains_[i]);
        }

        if (mode_ == Mode::DC) {
            ecrt_master_sync_reference_clock(master_);
            ecrt_master_sync_slave_clocks(master_);
        }

        for (int i = 0; i < slave_count_; i++) {
            if (!domains_[i]) continue;
            ec_slave_info_t slave_info{};
            if (ecrt_master_get_slave(master_, i, &slave_info) < 0) continue;
            if ((slave_info.al_state & 0x0F) >= 4)
                ecrt_domain_queue(domains_[i]);
        }

        ecrt_master_send(master_);

        /* 期望的从站全部进入 OP 后提前退出, 不必等满超时 */
        op_count = 0;
        bool any_refused = false;
        for (int i = 0; i < slave_count_; i++) {
            ec_slave_info_t slave_info{};
            if (ecrt_master_get_slave(master_, i, &slave_info) < 0) continue;
            if (slave_info.al_state & 0x08) op_count++;
            /* 从站已明确拒绝状态迁移: AL 错误标志置位且尚未到 SAFEOP。
             * 此时它不会自己再往 OP 走, 继续等满 op_timeout 纯属白等
             * (实测错误配置会白等 15s, 加上回滚重扫共 32s)。 */
            if (slave_info.error_flag && (slave_info.al_state & 0x0C) == 0)
                any_refused = true;
        }
        if (op_count >= expect) break;

        /* 拒绝状态持续 ≥1.5s 才放弃, 避免个别固件短暂报错后自愈被误判 */
        if (any_refused) {
            if (refused_since_ns < 0) refused_since_ns = elapsed_ns;
            else if (elapsed_ns - refused_since_ns >= 1'500'000'000LL) {
                std::printf("[WARN] 从站拒绝状态迁移 (AL 错误标志持续 %.1fs), "
                            "提前结束等待\n", (double)(elapsed_ns - refused_since_ns) / 1e9);
                break;
            }
        } else {
            refused_since_ns = -1;
        }
    }

    op_count = 0;
    for (int i = 0; i < slave_count_; i++) {
        ec_slave_info_t slave_info{};
        slaves_[i].in_op = false;
        if (ecrt_master_get_slave(master_, i, &slave_info) < 0) continue;
        slaves_[i].in_op = (slave_info.al_state & 8);
        if (slaves_[i].in_op) op_count++;

        std::printf("[INFO]   S%d (%s): %s\n", i,
                    slaves_[i].name.c_str(),
                    slaves_[i].in_op ? "OP" :
                    (slave_info.al_state & 4) ? "SAFEOP" : "PREOP");
    }
    return op_count;
}

/* ---- close ---- */

void EthercatMaster::close()
{
    if (!master_) return;  // 未打开或已关闭，直接返回

    // 只有激活后才需要 deactivate
    if (active_) ecrt_master_deactivate(master_);

    // 必须调用 release，否则内核 master 句柄不释放，
    // 重启程序将报 "Failed to request master 0"
    ecrt_release_master(master_);

    master_         = nullptr;
    active_         = false;
    slave_count_    = 0;
    registry_count_ = 0;
    state_cache_dirty_ = false;
    for (auto &domain : domains_)        domain = nullptr;
    for (auto &slave_config : slave_configs_)  slave_config = nullptr;
    for (auto &p : domain_data_)    p = nullptr;
    for (auto &z : domain_size_)    z = 0;
    std::printf("[INFO] Master closed.\n");
}

/* ---- slave_al_state ---- */

uint8_t EthercatMaster::slave_al_state(int idx) const
{
    if (!master_ || idx < 0 || idx >= slave_count_) return 0;

    /* 缓存已过期: 批量刷新全部从站 (每周期至多一次) */
    if (state_cache_dirty_) {
        for (int i = 0; i < slave_count_; i++) {
            ec_slave_info_t info{};
            if (ecrt_master_get_slave(master_, i, &info) == 0)
                cached_al_state_[i] = info.al_state;
            else
                cached_al_state_[i] = 0;   // 读取失败: 从站失联
        }
        state_cache_dirty_ = false;
    }
    return cached_al_state_[idx];
}

/* ---- registry ---- */

void EthercatMaster::registry_add(int slave, uint16_t pdo_index,
                                  uint16_t index, uint8_t subindex,
                                  int offset, int bit_pos, uint16_t bit_length,
                                  bool is_output)
{
    if (registry_count_ < kRegistrySize) {
        registry_[registry_count_++] = {slave, pdo_index, index, subindex,
                                        offset, bit_pos, bit_length,
                                        is_output};
        return;
    }
    /* 注册表已满: 后续 PDO 无法被测试步骤找到, 必须显式警告 */
    static bool warned = false;
    if (!warned) {
        warned = true;
        std::fprintf(stderr,
                     "[WARN] PDO registry full (%d entries) — further PDO "
                     "entries are ignored! Increase kRegistrySize.\n",
                     kRegistrySize);
    }
}

const PdoEntry *EthercatMaster::registry_find(
        int slave, uint16_t index, uint8_t subindex) const
{
    for (int i = 0; i < registry_count_; i++) {
        if (registry_[i].slave    == slave
                && registry_[i].index    == index
                && registry_[i].subindex == subindex)
            return &registry_[i];
    }
    return nullptr;
}

void EthercatMaster::print_pdo_list() const
{
    if (registry_count_ == 0) {
        std::printf("[PDO] No PDO entries registered.\n");
        return;
    }

    std::printf("\n");
    std::printf("══════════════════════════════════════════════════════════════\n");
    std::printf("  PDO Entry Registry — %d entries total\n", registry_count_);
    std::printf("══════════════════════════════════════════════════════════════\n");

    int current_slave = -1;
    for (int i = 0; i < registry_count_; i++) {
        const auto &entry = registry_[i];
        if (entry.slave != current_slave) {
            current_slave = entry.slave;
            std::printf("  ── S%d ──────────────────────────────────────────\n",
                       current_slave);
        }
        std::printf("  [%3d] S%d  Pdo0x%04X  0x%04X:%02X  offset=%4d  bit=%d  len=%u\n",
                   i, entry.slave, entry.pdo_index, entry.index, entry.subindex,
                   entry.offset, entry.bit_pos, entry.bit_length);
    }
    std::printf("══════════════════════════════════════════════════════════════\n\n");
    std::fflush(stdout);
}

/* ================================================================
 *  PDO 自动发现 (在 open 之后、activate 之前调用)
 * ================================================================ */

void setup_pdos_all(EthercatMaster &master,
                    const std::vector<std::vector<EsSyncPdos>> &esi_fallback,
                    const std::set<int> &hold_preop_slaves,
                    const std::set<int> &force_esi_slaves)
{
    for (int slave_idx = 0; slave_idx < master.slave_count(); slave_idx++) {
        /* 需要保持在 PREOP 的从站 (如 ESI 未找到): 完全不配置 PDO。
         * IgH 的 FSM 进 PREOP 后若发现该从站没有 sync manager 可配, 就停在
         * PREOP 不再往 SAFEOP/OP 走 —— 这是唯一不会引起 AL 状态震荡的
         * 「不进 OP」手段 (无需事后反复按回, 从站状态灯也就不会乱闪)。 */
        if (hold_preop_slaves.count(slave_idx)) {
            std::printf("[INFO]   S%d: held in PREOP (no PDO configured)\n", slave_idx);
            continue;
        }

        auto *config = master.raw_config(slave_idx);
        auto *domain = master.raw_domain(slave_idx);
        if (!config || !domain) continue;

        /* 归一化 PDO 数据 (方向 2=输出/RxPDO, 3=输入/TxPDO):
         * CoE 的 PDO 分配优先; 某方向 CoE 为空时回退到匹配 ESI 的 PDO 列表
         * (固件 CoE 不支持/未实现 PDO 分配时, 从站接口以 ESI 声明为准)。 */
        struct NEntry { uint16_t index; uint8_t subindex; uint8_t bit_length; };
        struct NPdo   { uint16_t index; std::vector<NEntry> entries; };
        struct NSync  { uint8_t sm; bool is_output; std::vector<NPdo> pdos; };
        std::vector<NSync> syncs;

        for (int sync_index = 2; sync_index <= 3; sync_index++) {
            ec_sync_info_t sync_info {};
            if (ecrt_master_get_sync_manager(master.raw_master(),
                                             slave_idx, sync_index,
                                             &sync_info) < 0)
                continue;

            NSync pdo_sync;
            pdo_sync.sm        = (uint8_t)sync_index;
            pdo_sync.is_output = (sync_index == 2);

            /* SII(EEPROM) PDO 列表 (IgH 默认来源) */
            auto load_sii_pdos = [&]() {
                for (unsigned int pdo_idx = 0; pdo_idx < sync_info.n_pdos;
                     pdo_idx++) {
                    ec_pdo_info_t pdo_info;
                    if (ecrt_master_get_pdo(master.raw_master(),
                                            slave_idx, sync_index, pdo_idx,
                                            &pdo_info) < 0)
                        continue;
                    NPdo pdo_block;
                    pdo_block.index = pdo_info.index;
                    for (unsigned int entry_idx = 0;
                         entry_idx < pdo_info.n_entries; entry_idx++) {
                        ec_pdo_entry_info_t entry_info;
                        if (ecrt_master_get_pdo_entry(master.raw_master(),
                                slave_idx, sync_index, pdo_idx, entry_idx,
                                &entry_info) < 0)
                            continue;
                        pdo_block.entries.push_back(
                            {entry_info.index, entry_info.subindex,
                             entry_info.bit_length});
                    }
                    if (!pdo_block.entries.empty())
                        pdo_sync.pdos.push_back(std::move(pdo_block));
                }
            };
            /* ESI 的 PDO 列表 (SII 为空时的回退 / 模块化设备的强制来源) */
            auto load_esi_pdos = [&]() -> bool {
                if (slave_idx >= (int)esi_fallback.size()) return false;
                bool used = false;
                for (const auto &esi_sync : esi_fallback[(size_t)slave_idx]) {
                    if (esi_sync.sm != (uint8_t)sync_index || esi_sync.pdos.empty())
                        continue;
                    int bits = 0;
                    for (const auto &pdo : esi_sync.pdos)
                        for (const auto &entry : pdo.entries) bits += entry.bit_length;
                    std::printf("  S%d: SM%d 使用 ESI PDO %zu 个 (%d 字节)%s\n",
                                slave_idx, sync_index, esi_sync.pdos.size(),
                                (bits + 7) / 8,
                                force_esi_slaves.count(slave_idx) ? " [模块化设备]" : "");
                    for (const auto &pdo : esi_sync.pdos) {
                        NPdo pdo_block;
                        pdo_block.index = pdo.index;
                        for (const auto &entry : pdo.entries)
                            pdo_block.entries.push_back(
                                {entry.index, entry.subindex, entry.bit_length});
                        pdo_sync.pdos.push_back(std::move(pdo_block));
                    }
                    used = true;
                }
                return used;
            };

            /* 模块化设备 (ETG.5001.1): 强制用 ESI (设备级 + 已配置模块) 的 PDO
             * 列表 —— 设备 EEPROM 的 SII 不含模块 PDO, 只从 SII 取会缺模块参数。 */
            if (force_esi_slaves.count(slave_idx)) {
                if (!load_esi_pdos() && sync_info.n_pdos > 0)
                    load_sii_pdos();
            } else if (sync_info.n_pdos > 0) {
                load_sii_pdos();
            } else {
                load_esi_pdos();
            }

            if (!pdo_sync.pdos.empty())
                syncs.push_back(std::move(pdo_sync));
        }

        if (syncs.empty()) {
            std::printf("  S%d: no process-data PDOs found (SM2/SM3 empty)\n",
                        slave_idx);
            continue;
        }

        /* 预分配一次到位: 后续只做下标赋值, 不再 realloc —
           保证 pdo_buffer 内指向 entry_buffer 的指针全程有效 */
        int total_pdos = 0, total_entries = 0;
        for (const auto &pdo_sync : syncs) {
            total_pdos += (int)pdo_sync.pdos.size();
            for (const auto &pdo_block : pdo_sync.pdos)
                total_entries += (int)pdo_block.entries.size();
        }
        std::vector<ec_pdo_info_t>       pdo_buffer(total_pdos);
        std::vector<ec_pdo_entry_info_t> entry_buffer(total_entries);
        std::vector<uint16_t>            pdo_of_entry(total_entries);
        std::vector<uint8_t>             entry_is_output(total_entries);

        ec_sync_info_t sync_managers[4]{};
        int sync_count = 0, pdo_count = 0, entry_count = 0;

        for (const auto &pdo_sync : syncs) {
            int pdo_start = pdo_count;
            for (const auto &pdo_block : pdo_sync.pdos) {
                int entry_start = entry_count;
                for (const auto &entry : pdo_block.entries) {
                    entry_buffer[entry_count] = {
                        entry.index, entry.subindex, entry.bit_length};
                    pdo_of_entry[entry_count]    = pdo_block.index;
                    entry_is_output[entry_count] = pdo_sync.is_output ? 1 : 0;
                    entry_count++;
                }
                pdo_buffer[pdo_count++] = {
                    pdo_block.index,
                    (unsigned)(entry_count - entry_start),
                    (entry_count > entry_start) ? &entry_buffer[entry_start]
                                                : nullptr};
            }
            if (pdo_count > pdo_start)
                sync_managers[sync_count++] = {
                    pdo_sync.sm,
                    pdo_sync.is_output ? EC_DIR_OUTPUT : EC_DIR_INPUT,
                    static_cast<unsigned>(pdo_count - pdo_start),
                    &pdo_buffer[pdo_start], EC_WD_DEFAULT};
        }

        if (sync_count > 0) {
            sync_managers[sync_count].index = 0xff;
            ecrt_slave_config_pdos(config, EC_END, sync_managers);

            int registered = 0;
            for (int i = 0; i < entry_count; i++) {
                if (entry_buffer[i].index == 0x0000) continue;
                unsigned int bit_position = 0;
                int offset = ecrt_slave_config_reg_pdo_entry(
                        config, entry_buffer[i].index, entry_buffer[i].subindex,
                        domain, &bit_position);
                if (offset >= 0) {
                    registered++;
                    master.registry_add(slave_idx, pdo_of_entry[i],
                                        entry_buffer[i].index,
                                        entry_buffer[i].subindex,
                                        offset, (int)bit_position,
                                        entry_buffer[i].bit_length,
                                        entry_is_output[i] != 0);
                }
            }
            master.slave_info(slave_idx).pdo_count = registered;
            std::printf("  S%d: %d PDO entries registered\n",
                        slave_idx, registered);
        }
    }
}

} // namespace ecat
