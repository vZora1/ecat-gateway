/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    esi_to_sii.cpp
 * @brief   ESI(XML) → SII 转换实现 (封装 vendored siitool 库函数)
 */
#include "esi_to_sii.hpp"

#include <algorithm>
#include <cstring>

// 引入 vendored siitool 库头文件 (C 库, 需 extern "C" 避免 C++ 名称修饰)
extern "C" {
#include "siitool/esi.h"
#include "siitool/sii.h"
}

namespace ecat {

std::vector<uint8_t> esi_to_sii(const std::string &xml, int device,
                                bool include_dc_config)
{
    if (xml.empty()) return {};

    // 跳过 UTF-8 BOM 及前导空白, 定位到第一个 '<' (与 siitool main.c 一致,
    // 避免 BOM 导致 xmlReadMemory / search 异常)
    size_t start = 0;
    while (start < xml.size() && xml[start] != '<') start++;
    if (start >= xml.size()) return {};

    EsiData *esi = esi_init_string(
        reinterpret_cast<const unsigned char *>(xml.data() + start),
        xml.size() - start);
    if (!esi) return {};

    std::vector<uint8_t> out;
    // 只生成不带 PDO 映射的 SII: 固件 CoE 运行时通过 SDO 提供 PDO 映射
    // (0x1C12/0x1C13), SII 无需重复写入; 写入映射还会使 SII 超出 EEPROM
    // 8192 字节上限 (如完整版 RF PG ESI)。
    if (esi_parse(esi, device, 0) != 0) {
        esi_release(esi);
        return {};
    }

    SiiInfo *sii = esi_get_sii(esi);
    if (!sii) {
        esi_release(esi);
        return {};
    }
    sii_cat_sort(sii);

    size_t size = sii_generate(sii, 0u, include_dc_config ? 1u : 0u);
    if (size > 0 && sii->rawbytes) {
        out.assign(sii->rawbytes, sii->rawbytes + size);
    }

    esi_release(esi);   // 内部 release sii (含 rawbytes)
    return out;
}

/* ---- ESI PDO 提取 (配置回退用) ---- */

bool esi_extract_sync_pdos(const std::string &xml, int device,
                           std::vector<EsSyncPdos> &out)
{
    out.clear();
    if (xml.empty()) return false;

    // 跳过 UTF-8 BOM 及前导空白 (与 esi_to_sii 一致)
    size_t start = 0;
    while (start < xml.size() && xml[start] != '<') start++;
    if (start >= xml.size()) return false;

    EsiData *esi = esi_init_string(
        reinterpret_cast<const unsigned char *>(xml.data() + start),
        xml.size() - start);
    if (!esi) return false;

    if (esi_parse(esi, device, 0) != 0) {   // 0 = 不带 PDO 字符串, 映射数据完整
        esi_release(esi);
        return false;
    }
    SiiInfo *sii = esi_get_sii(esi);
    if (!sii) {
        esi_release(esi);
        return false;
    }

    // SM 地址/长度 (SII_CAT_SYNCM, 按 XML 文档顺序 SM0..SM3)
    struct SmAddr { uint16_t addr; uint16_t len; };
    std::vector<SmAddr> sm_addrs;
    if (struct _sii_cat *smcat = sii_category_find(sii, SII_CAT_SYNCM)) {
        if (smcat->data) {
            struct _sii_syncm *syncman = (struct _sii_syncm *)smcat->data;
            for (struct _syncm_entry *sm_entry = syncman->list; sm_entry; sm_entry = sm_entry->next)
                sm_addrs.push_back({sm_entry->phys_address, sm_entry->length});
        }
    }

    // RX/TX PDO → 按 syncmanager (Sm=) 分组, 仅保留过程数据 SM2/SM3
    for (enum eSection cattype : {SII_CAT_RXPDO, SII_CAT_TXPDO}) {
        struct _sii_cat *cat = sii_category_find(sii, cattype);
        if (!cat || !cat->data) continue;
        for (struct _sii_pdo *sii_pdo = (struct _sii_pdo *)cat->data; sii_pdo; sii_pdo = sii_pdo->next) {
            if (sii_pdo->syncmanager != 2 && sii_pdo->syncmanager != 3) continue;
            EsSyncPdos *esi_sync = nullptr;
            for (auto &sync : out)
                if (sync.sm == sii_pdo->syncmanager) { esi_sync = &sync; break; }
            if (!esi_sync) {
                out.push_back(EsSyncPdos{});
                esi_sync = &out.back();
                esi_sync->sm = sii_pdo->syncmanager;
                if ((size_t)sii_pdo->syncmanager < sm_addrs.size()) {
                    esi_sync->phys_addr = sm_addrs[sii_pdo->syncmanager].addr;
                    esi_sync->length    = sm_addrs[sii_pdo->syncmanager].len;
                }
            }
            EsPdo pdo;
            pdo.index = sii_pdo->index;
            for (struct _pdo_entry *pdo_entry = sii_pdo->list; pdo_entry; pdo_entry = pdo_entry->next) {
                EsPdoEntry entry;
                entry.index      = pdo_entry->index;
                entry.subindex   = pdo_entry->subindex;
                entry.bit_length = pdo_entry->bit_length;
                pdo.entries.push_back(entry);
            }
            esi_sync->pdos.push_back(std::move(pdo));
        }
    }

    esi_release(esi);

    // 去掉没有任何条目的 SM (空 PDO 列表无意义)
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](const EsSyncPdos &sync) { return sync.pdos.empty(); }),
              out.end());
    return !out.empty();
}

} // namespace ecat
