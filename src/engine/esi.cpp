/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    esi.cpp
 * @brief   ESI 解析实现 (针对 <RxPdo>/<TxPdo> 中 <Entry> 的名称/类型/位宽提取)
 *
 * 说明: 仅为名称/类型解析做定向提取, 不追求完整 XML 语义;
 *       任何解析异常均回退为空值, 由上层按位宽推断类型。
 */
#include "esi.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <sstream>

#include "../common/log.hpp"

namespace ecat {

namespace {

std::string read_all(const std::string &path)
{
    std::ifstream file(path);
    if (!file) return "";
    std::stringstream stream;
    stream << file.rdbuf();
    return stream.str();
}

// 提取 <tag> ... </tag> 内容
std::string tag_content(const std::string &s, const std::string &tag)
{
    std::string open  = "<" + tag + ">";
    std::string close = "</" + tag + ">";
    size_t a = s.find(open);
    if (a == std::string::npos) return "";
    a += open.size();
    size_t b = s.find(close, a);
    if (b == std::string::npos) return "";
    return s.substr(a, b - a);
}

uint32_t parse_hex(const std::string &s)
{
    // 取第一个十六进制数字开始, 连续解析
    size_t start = s.find_first_of("0123456789abcdefABCDEF");
    if (start == std::string::npos) return 0;
    uint32_t v = 0;
    for (size_t i = start; i < s.size(); i++) {
        char c = s[i];
        if (std::isxdigit((unsigned char)c)) {
            int d = (c <= '9') ? (c - '0')
                  : (std::tolower((unsigned char)c) - 'a' + 10);
            v = v * 16 + (uint32_t)d;
        } else {
            break;
        }
    }
    return v;
}

int parse_int(const std::string &s)
{
    if (s.empty()) return 0;
    return std::atoi(s.c_str());
}

/** 通用数值解析: 含 0x/#x 前缀或字母 → 十六进制; 纯数字 → 十进制。
 *  ESI 规范: <Index>/<Id> 用 #x 十六进制, <SubIndex> 用十进制。 */
uint32_t parse_num(const std::string &s)
{
    bool hex = false;
    for (char c : s) {
        if (c == 'x' || c == 'X' || std::isalpha((unsigned char)c)) {
            hex = true;
            break;
        }
    }
    if (hex) return parse_hex(s);

    uint32_t v = 0;
    for (char c : s) {
        if (c >= '0' && c <= '9')
            v = v * 10 + (uint32_t)(c - '0');
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            continue;
        else
            break;
    }
    return v;
}

// 提取形如 Key="value" 的属性值 (用于 ProductCode= / RevisionNo= / ModuleIdent= 等)。
// 兼容两种 key 写法: 含结尾引号 ("Key=\"") 或仅到等号 ("Key=")。
std::string attr_after(const std::string &s, const std::string &key)
{
    size_t p = s.find(key);
    if (p == std::string::npos) return "";
    p += key.size();
    // 跳过等号后/引号前的空白
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) p++;
    // 开头引号可能已被 key 吃掉, 也可能还没吃 — 两种都允许
    if (p < s.size() && s[p] == '"') p++;
    size_t e = s.find('"', p);
    if (e == std::string::npos) return "";
    return s.substr(p, e - p);
}

/** 容错取标签文本: 支持 <Tag>text</Tag> 与 <Tag attr="..">text</Tag> 两种。 */
std::string tag_content_any(const std::string &s, const std::string &tag)
{
    std::string open = "<" + tag;
    size_t a = s.find(open);
    if (a == std::string::npos) return "";
    // 确保是完整标签名 (排除 <TagXxx>)
    size_t after = a + open.size();
    if (after < s.size() && s[after] != '>' && s[after] != ' ' &&
        s[after] != '\t' && s[after] != '\r' && s[after] != '\n')
        return "";
    size_t gt = s.find('>', a);
    if (gt == std::string::npos) return "";
    std::string close = "</" + tag + ">";
    size_t b = s.find(close, gt);
    if (b == std::string::npos) return "";
    return s.substr(gt + 1, b - gt - 1);
}

/** 十六进制字节串 → 字节数组 (可含 0x 前缀/空白; "8B13DB07" → 8B 13 DB 07)。 */
std::vector<uint8_t> hex_to_bytes(const std::string &s)
{
    std::vector<uint8_t> out;
    uint8_t hi = 0;
    bool have_hi = false;
    size_t start = 0;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        start = 2;   // 跳过 0x 前缀 (0 也是十六进制字符, 不能参与解析)
    for (size_t k = start; k < s.size(); k++) {
        char c = s[k];
        int v = -1;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        if (v < 0) continue;   // 跳过空白等非十六进制字符
        if (!have_hi) { hi = (uint8_t)v; have_hi = true; }
        else { out.push_back((uint8_t)((hi << 4) | v)); have_hi = false; }
    }
    return out;
}

/** 字节数组按小端解释为 u32 (不足 4 字节时高位补 0)。 */
uint32_t bytes_le_u32(const std::vector<uint8_t> &b)
{
    uint32_t v = 0;
    for (size_t i = 0; i < 4 && i < b.size(); i++)
        v |= (uint32_t)b[i] << (8 * i);
    return v;
}

/** 字节数组按 ASCII 解释为字符串, 去除尾部空白/填充。 */
std::string bytes_ascii(const std::vector<uint8_t> &b)
{
    std::string s;
    for (uint8_t c : b)
        if (c >= 0x20 && c < 0x7F) s += (char)c;
    size_t e2 = s.find_last_not_of(" \t\r\n");
    return e2 == std::string::npos ? "" : s.substr(0, e2 + 1);
}

// 基础 XML 实体反转义
void unescape(std::string &s)
{
    auto rep = [&](const std::string &from, const std::string &to) {
        size_t p = 0;
        while ((p = s.find(from, p)) != std::string::npos) {
            s.replace(p, from.size(), to);
            p += to.size();
        }
    };
    rep("&amp;", "&"); rep("&lt;", "<"); rep("&gt;", ">");
    rep("&quot;", "\""); rep("&apos;", "'");
}

/* ---- ETG.5001.1 模块化设备 Profile 解析 ---- */

/** 解析文件级 <Modules> 模块库。
 *  结构: <Modules><Module><Type ModuleIdent="#x...">名称</Type>
 *          <RxPdo|TxPdo><Index>#x...</Index><Name>..</Name>...</RxPdo|TxPdo>
 *        </Module>...</Modules> */
std::vector<EsiModule> parse_modules(const std::string &xml)
{
    std::vector<EsiModule> out;
    size_t ms = xml.find("<Modules>");
    if (ms == std::string::npos) return out;
    size_t me = xml.find("</Modules>", ms);
    if (me == std::string::npos) return out;
    std::string mods = xml.substr(ms, me - ms);

    size_t mp = 0;
    while ((mp = mods.find("<Module>", mp)) != std::string::npos) {
        size_t mend = mods.find("</Module>", mp);
        if (mend == std::string::npos) break;
        std::string m = mods.substr(mp, mend - mp);
        mp = mend + 9;

        EsiModule em;
        // <Type ModuleIdent="#x00020001">RF CW Mode</Type>
        size_t tp = m.find("<Type");
        if (tp == std::string::npos) continue;
        size_t tclose = m.find('>', tp);
        if (tclose == std::string::npos) continue;
        em.module_ident = parse_num(
            attr_after(m.substr(tp, tclose - tp + 1), "ModuleIdent=\""));
        size_t tend = m.find("</Type>", tclose);
        if (tend != std::string::npos)
            em.name = m.substr(tclose + 1, tend - tclose - 1);
        unescape(em.name);

        // 模块携带的 PDO (RxPdo / TxPdo), 只需索引/方向/名称
        for (const char *kind : {"RxPdo", "TxPdo"}) {
            std::string open  = std::string("<") + kind;
            std::string close = std::string("</") + kind + ">";
            size_t pp = 0;
            while ((pp = m.find(open, pp)) != std::string::npos) {
                size_t pend = m.find(close, pp);
                if (pend == std::string::npos) break;
                std::string pblk = m.substr(pp, pend - pp);
                pp = pend + close.size();

                EsiModulePdo pdo;
                // <Index DependOnSlot="false">#x1601</Index> — 必须容忍属性
                pdo.index = (uint16_t)parse_num(tag_content_any(pblk, "Index"));
                pdo.is_rx = (std::string(kind) == "RxPdo");
                pdo.name  = tag_content(pblk, "Name");
                unescape(pdo.name);
                // 条目 (含 Index #x0 的位填充, 配置从站 PDO 映射时需要保留)
                size_t ep = 0;
                while ((ep = pblk.find("<Entry>", ep)) != std::string::npos) {
                    size_t eend = pblk.find("</Entry>", ep);
                    if (eend == std::string::npos) break;
                    std::string eblk = pblk.substr(ep, eend - ep);
                    ep = eend + 8;

                    EsiModuleEntry mod_entry;
                    mod_entry.index      = (uint16_t)parse_num(tag_content_any(eblk, "Index"));
                    mod_entry.subindex   = (uint8_t)parse_num(tag_content(eblk, "SubIndex"));
                    mod_entry.bit_length = (uint8_t)parse_int(tag_content(eblk, "BitLen"));
                    mod_entry.name       = tag_content(eblk, "Name");
                    mod_entry.data_type  = tag_content(eblk, "DataType");
                    unescape(mod_entry.name);
                    pdo.entries.push_back(mod_entry);
                }
                em.pdos.push_back(std::move(pdo));
            }
        }
        if (em.module_ident != 0)
            out.push_back(std::move(em));
    }
    return out;
}

/** 解析 <Device> 内的 <Slots> 槽位定义。
 *  结构: <Slots SlotIndexIncrement=".." SlotPdoIncrement="..">
 *          <Slot MinInstances="1" MaxInstances="3">
 *            <Name>Slot 0</Name>
 *            <ModuleIdent Default="1">#x00020001</ModuleIdent> ...
 *          </Slot></Slots> */
std::vector<EsiSlot> parse_slots(const std::string &dev)
{
    std::vector<EsiSlot> out;
    size_t ss = dev.find("<Slots");
    if (ss == std::string::npos) return out;
    size_t se = dev.find("</Slots>", ss);
    if (se == std::string::npos) return out;
    size_t body = dev.find('>', ss);
    if (body == std::string::npos) return out;
    std::string slots = dev.substr(body, se - body);

    size_t sp = 0;
    while ((sp = slots.find("<Slot", sp)) != std::string::npos) {
        // 跳过容器标签 <Slots ...>
        if (slots.compare(sp, 6, "<Slots") == 0) { sp += 6; continue; }
        size_t send = slots.find("</Slot>", sp);
        if (send == std::string::npos) break;
        std::string s = slots.substr(sp, send - sp);
        sp = send + 7;

        size_t stag = s.find('>');
        std::string sattrs = s.substr(0, stag == std::string::npos ? s.size() : stag);
        EsiSlot sl;
        const std::string min_v = attr_after(sattrs, "MinInstances=\"");
        const std::string max_v = attr_after(sattrs, "MaxInstances=\"");
        sl.min_instances = min_v.empty() ? 1 : parse_int(min_v);
        sl.max_instances = max_v.empty() ? 1 : parse_int(max_v);
        if (sl.max_instances <= 0) sl.max_instances = 1;
        if (sl.min_instances < 0)  sl.min_instances = 0;
        if (sl.min_instances > sl.max_instances) sl.min_instances = sl.max_instances;
        sl.name = tag_content_any(s, "Name");   // <Name LcId="1033">Slot 0</Name>
        unescape(sl.name);

        size_t ip = 0;
        while ((ip = s.find("<ModuleIdent", ip)) != std::string::npos) {
            size_t iclose = s.find('>', ip);
            if (iclose == std::string::npos) break;
            size_t iend = s.find("</ModuleIdent>", iclose);
            if (iend == std::string::npos) break;
            std::string itag = s.substr(ip, iclose - ip + 1);
            std::string ival = s.substr(iclose + 1, iend - iclose - 1);
            uint32_t ident = parse_num(ival);
            ip = iend + 14;
            if (ident == 0) continue;
            sl.module_idents.push_back(ident);
            if (attr_after(itag, "Default=\"") == "1")
                sl.default_idents.push_back(ident);
        }
        out.push_back(std::move(sl));
    }
    return out;
}

/** 解析 <Device> 自身的过程数据 PDO (不含文件级 <Modules> 里的模块 PDO)。
 *  结构: <Device>...<RxPdo Sm="2"><Index>#x1600</Index><Name>..</Name>
 *          <Entry><Index>..</Index><SubIndex>..</SubIndex><BitLen>..</BitLen>..
 *        </RxPdo> ... </Device>
 *  模块化设备必须用这份列表作为配置基线, 再按槽位配置追加模块 PDO ——
 *  esi_extract_sync_pdos 走 siitool 生成 SII, 会把所有模块全量并入。 */
std::vector<EsiModulePdo> parse_device_pdos(const std::string &dev)
{
    std::vector<EsiModulePdo> out;
    for (const char *kind : {"RxPdo", "TxPdo"}) {
        std::string open  = std::string("<") + kind;
        std::string close = std::string("</") + kind + ">";
        size_t pp = 0;
        while ((pp = dev.find(open, pp)) != std::string::npos) {
            size_t pend = dev.find(close, pp);
            if (pend == std::string::npos) break;
            std::string pblk = dev.substr(pp, pend - pp);
            pp = pend + close.size();

            EsiModulePdo pdo;
            // <Index DependOnSlot="false">#x1601</Index> — tag_content 只取标签间内容
            pdo.index = (uint16_t)parse_num(tag_content_any(pblk, "Index"));
            pdo.is_rx = (std::string(kind) == "RxPdo");
            pdo.name  = tag_content(pblk, "Name");
            unescape(pdo.name);
            if (pdo.index == 0) continue;

            size_t ep = 0;
            while ((ep = pblk.find("<Entry>", ep)) != std::string::npos) {
                size_t eend = pblk.find("</Entry>", ep);
                if (eend == std::string::npos) break;
                std::string eblk = pblk.substr(ep, eend - ep);
                ep = eend + 8;

                EsiModuleEntry entry;
                entry.index      = (uint16_t)parse_num(tag_content_any(eblk, "Index"));
                entry.subindex   = (uint8_t)parse_num(tag_content(eblk, "SubIndex"));
                entry.bit_length = (uint8_t)parse_int(tag_content(eblk, "BitLen"));
                entry.name       = tag_content(eblk, "Name");
                entry.data_type  = tag_content(eblk, "DataType");
                unescape(entry.name);
                pdo.entries.push_back(entry);
            }
            out.push_back(std::move(pdo));
        }
    }
    return out;
}

} // namespace

void EsiRepository::rescan()
{
    std::lock_guard<std::mutex> lk(mtx_);
    slaves_.clear();
    if (dir_.empty()) return;

    // 简单遍历目录下 *.xml (list_files_locked: 已持有 mtx_, 不再加锁)
    std::vector<std::string> files = list_files_locked();
    for (const auto &fn : files) {
        std::string xml = read_all(dir_ + "/" + fn);
        if (xml.empty()) continue;

        std::string vblk = tag_content(xml, "Vendor");

        // 文件级模块库 (<Modules> 位于 <EtherCATInfo> 下, 各 Device 共用)
        std::vector<EsiModule> file_modules = parse_modules(xml);

        // 一个 ESI 文件可含多个 <Device>, 每个作为独立从站描述解析
        size_t dpos = 0;
        int device_index = 0;
        while ((dpos = xml.find("<Device", dpos)) != std::string::npos) {
            size_t dend = xml.find("</Device>", dpos);
            if (dend == std::string::npos) break;
            std::string dev = xml.substr(dpos, dend - dpos);
            dpos = dend + 9;

            EsiSlaveInfo si;
            si.file         = fn;
            si.device_index = device_index++;
            si.vendor_id   = parse_num(tag_content(vblk, "Id"));
            // 模块化设备 Profile: <Slots> 在本 Device 内, 模块库取自文件级
            si.slots   = parse_slots(dev);
            si.modules = file_modules;
            // 设备自身过程数据 PDO (模块化设备配置基线, 不含任何模块)
            if (!si.slots.empty())
                si.device_pdos = parse_device_pdos(dev);

            // 从 <Type ...>RF PG</Type> 提取 ProductCode/RevisionNo:
            // 直接在该 Device 块内找 ProductCode=/RevisionNo= 属性 (tag_content 取不到属性)
            si.product_code = parse_num(attr_after(dev, "ProductCode=\""));
            si.revision    = parse_num(attr_after(dev, "RevisionNo=\""));
            si.name        = tag_content(dev, "Name");   // 设备名 (Device 块内首个 <Name>)

            // ---- 解析字典默认值 (0x1000/0x1008/0x1018) ----
            // 优先以字典中的 CoE 身份默认值为准; 缺失时回退 <Vendor><Id> / <Type> 属性。
            size_t opos = 0;
            while ((opos = dev.find("<Object>", opos)) != std::string::npos) {
                size_t oend = dev.find("</Object>", opos);
                if (oend == std::string::npos) break;
                std::string obj = dev.substr(opos, oend - opos);
                opos = oend + 9;

                uint32_t oidx = parse_num(tag_content(obj, "Index"));
                if (oidx == 0x1000) {                  // Device type
                    si.device_type = bytes_le_u32(hex_to_bytes(tag_content(obj, "DefaultData")));
                } else if (oidx == 0x1008) {           // Device name (ASCII)
                    std::string n = bytes_ascii(hex_to_bytes(tag_content(obj, "DefaultData")));
                    if (!n.empty()) si.name = std::move(n);
                } else if (oidx == 0x1018) {           // Identity object 子项
                    size_t spos = 0;
                    while ((spos = obj.find("<SubItem>", spos)) != std::string::npos) {
                        size_t send = obj.find("</SubItem>", spos);
                        if (send == std::string::npos) break;
                        std::string sub = obj.substr(spos, send - spos);
                        spos = send + 10;
                        std::string sname = tag_content(sub, "Name");
                        uint32_t v = bytes_le_u32(hex_to_bytes(tag_content(sub, "DefaultData")));
                        if (sname == "Vendor ID")        si.vendor_id    = v;
                        else if (sname == "Product Code") si.product_code = v;
                        else if (sname == "Revision Number") si.revision = v;
                        else if (sname == "Serial number")   si.serial    = v;
                    }
                }
            }

            // 设备内的 <Entry> 条目
            size_t pos = 0;
            while ((pos = dev.find("<Entry", pos)) != std::string::npos) {
                size_t end = dev.find("</Entry>", pos);
                if (end == std::string::npos) break;
                std::string block = dev.substr(pos, end - pos);
                pos = end + 8;

                std::string idx = tag_content(block, "Index");
                std::string sub = tag_content(block, "SubIndex");
                EsiEntryMeta meta;
                meta.name      = tag_content(block, "Name");
                meta.data_type = tag_content(block, "DataType");
                meta.bit_len   = parse_int(tag_content(block, "BitLen"));
                unescape(meta.name);

                uint32_t index = parse_num(idx);              // #x 十六进制
                uint8_t  subindex = (uint8_t)parse_num(sub);  // 十进制
                if (index == 0) continue;
                uint32_t key = (index << 8) | subindex;
                if (!si.entries.count(key) || !meta.name.empty())
                    si.entries[key] = std::move(meta);
            }

            /* 模块化设备 (ETG.5001.1): 模块 PDO 的条目也并入条目表 ——
             * 使模块参数与设备级公共参数行为一致: 都能从 ESI 拿到名称/数据类型
             * (前端据此锁定类型, 而不是给一个可切换的类型下拉)。 */
            for (const auto &esi_mod : si.modules) {
                for (const auto &mod_pdo : esi_mod.pdos) {
                    for (const auto &mod_entry : mod_pdo.entries) {
                        if (mod_entry.index == 0) continue;   // 位填充, 无对象
                        const uint32_t key =
                            ((uint32_t)mod_entry.index << 8) | mod_entry.subindex;
                        auto it = si.entries.find(key);
                        if (it == si.entries.end()) {
                            EsiEntryMeta meta;
                            meta.name      = mod_entry.name;
                            meta.data_type = mod_entry.data_type;
                            meta.bit_len   = mod_entry.bit_length;
                            si.entries.emplace(key, std::move(meta));
                        } else {
                            // 已有条目缺名称/类型时用模块里的补齐 (不覆盖已有值)
                            if (it->second.name.empty() && !mod_entry.name.empty())
                                it->second.name = mod_entry.name;
                            if (it->second.data_type.empty() && !mod_entry.data_type.empty())
                                it->second.data_type = mod_entry.data_type;
                        }
                    }
                }
            }

            if (si.vendor_id != 0 || si.product_code != 0)
                slaves_.push_back(std::move(si));
        }
    }
    LOG_I("ESI: parsed %zu slave description(s) from %s", slaves_.size(), dir_.c_str());
}

namespace {

/** 忽略首尾空白、大小写不敏感的名称比较 (精确匹配)。 */
bool names_match(const std::string &name_a, const std::string &name_b)
{
    size_t i = 0, j = 0;
    auto is_ws = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; };
    while (i < name_a.size() && is_ws(name_a[i])) i++;
    while (j < name_b.size() && is_ws(name_b[j])) j++;
    for (; i < name_a.size() && j < name_b.size(); i++, j++) {
        char ch_a = name_a[i], ch_b = name_b[j];
        if (ch_a >= 'A' && ch_a <= 'Z') ch_a = (char)(ch_a + 32);
        if (ch_b >= 'A' && ch_b <= 'Z') ch_b = (char)(ch_b + 32);
        if (ch_a != ch_b) return false;
    }
    if (i != name_a.size() || j != name_b.size()) return false;
    return true;
}

} // namespace

std::optional<EsiSlaveInfo> EsiRepository::find_compat_locked(uint32_t product, uint32_t serial) const
{
    /* 兼容性模式: 只用 Product Code + Serial 定位 ESI 文件。
     *   - product_code 必须相等 (该模式下它是唯一主键, 不做 0 通配 —
     *     product=0 只与 product=0 的 ESI 匹配, 避免误选通用文件)
     *   - serial: 双方相等 → 强匹配; 一方为 0 → 视为通配 (多数从站 serial=0)
     *   - 多个候选: serial 精确匹配优先, 其余保持解析顺序 (文件名排序) 取第一个 */
    const EsiSlaveInfo *best = nullptr;
    bool best_serial_exact = false;
    for (const auto &c : slaves_) {
        if (c.product_code != product) continue;
        if (!(c.serial == serial || c.serial == 0 || serial == 0)) continue;
        const bool exact = (c.serial == serial);
        if (!best || (exact && !best_serial_exact)) {
            best = &c;
            best_serial_exact = exact;
        }
        if (best_serial_exact) break;   /* 已是最优候选 */
    }
    if (!best) return std::nullopt;
    return *best;
}

std::optional<EsiSlaveInfo> EsiRepository::find(uint32_t vendor, uint32_t product, uint32_t revision,
                                                const std::string &name, uint32_t device_type,
                                                uint32_t serial) const
{
    std::lock_guard<std::mutex> lk(mtx_);

    if (match_mode() == EsiMatchMode::Compat)
        return find_compat_locked(product, serial);

    /* 字段匹配分级 (vendor/product/revision/device_type/serial):
     *   - 强匹配 (exact): esi_val == slave_val (含 0==0)
     *   - 弱匹配 (wildcard): 一方为 0、另一方非 0 → 该字段不作为判别条件
     *   - 不匹配: 双方非 0 且不等
     *
     * 关键点: 从站身份字段为 0 (未知) 时, 若沿用「0=通配 + 按文件名序返回
     * 第一个命中」, 会把 product=0 的通用 ESI 与 product=6530082 的特定 ESI
     * 都视为命中, 从而误选字母序更靠前的那一个。改为对候选打分, 优先
     * 「强匹配字段最多」者 —— 通用 ESI (product=0==0) 的强匹配数多于
     * 特定 ESI (product=6530082 vs 0 只能弱匹配)。 */
    auto weak   = [](uint32_t e, uint32_t s) { return e == s || e == 0 || s == 0; };
    auto strong = [](uint32_t e, uint32_t s) { return e == s; };

    const EsiSlaveInfo *best = nullptr;
    int best_score = -1;
    for (const auto &c : slaves_) {
        if (!names_match(c.name, name)) continue;
        if (!weak(c.vendor_id, vendor) || !weak(c.product_code, product) ||
            !weak(c.revision, revision) || !weak(c.device_type, device_type) ||
            !weak(c.serial, serial))
            continue;
        int sc = 0;
        if (strong(c.vendor_id, vendor)) sc++;
        if (strong(c.product_code, product)) sc++;
        if (strong(c.revision, revision)) sc++;
        if (strong(c.device_type, device_type)) sc++;
        if (strong(c.serial, serial)) sc++;
        if (sc > best_score) { best_score = sc; best = &c; }
    }
    if (best) return *best;

    /* 回退: 完全忽略 revision (老逻辑: 同 vendor+product+name 下 revision
     * 可能因固件版本不同)。仅在无任何「revision 可弱匹配」候选时使用。 */
    for (const auto &c : slaves_) {
        if (!names_match(c.name, name)) continue;
        if (weak(c.vendor_id, vendor) && weak(c.product_code, product) &&
            weak(c.device_type, device_type) && weak(c.serial, serial))
            return c;
    }
    return std::nullopt;
}

std::optional<EsiEntryMeta> EsiRepository::find_entry(uint32_t vendor, uint32_t product,
                                                      uint32_t revision,
                                                      const std::string &filename, uint16_t index,
                                                      uint8_t subindex, uint32_t device_type,
                                                      uint32_t serial) const
{
    auto s = find(vendor, product, revision, filename, device_type, serial);
    if (!s) return std::nullopt;
    const EsiEntryMeta *m = find_entry_in(*s, index, subindex);
    if (!m) return std::nullopt;
    return *m;
}

const EsiEntryMeta *EsiRepository::find_entry_in(const EsiSlaveInfo &s, uint16_t index,
                                                 uint8_t subindex)
{
    uint32_t key = ((uint32_t)index << 8) | subindex;
    auto it = s.entries.find(key);
    return it == s.entries.end() ? nullptr : &it->second;
}

std::vector<std::string> EsiRepository::list_files() const
{
    std::lock_guard<std::mutex> lk(mtx_);   // 与 rescan 的目录读取串行化
    return list_files_locked();
}

/** 目录遍历实现 (要求已持有 mtx_)。 */
std::vector<std::string> EsiRepository::list_files_locked() const
{
    std::vector<std::string> out;
    if (dir_.empty()) return out;

    // 用 readdir 而非 popen/fork: 进程内存在 RT 线程 (mlockall), 避免多线程下 fork
    DIR *d = ::opendir(dir_.c_str());
    if (!d) return out;
    while (struct dirent *e = ::readdir(d)) {
        std::string name = e->d_name;
        if (name.size() < 4) continue;
        if (name.compare(name.size() - 4, 4, ".xml") != 0) continue;
        /* 跳过隐藏文件 (如历史 bug 产生的 ".xml" 坏文件): 这类文件内容
         * 可能有效, 但文件名不可用/易与正常文件混淆, 不作为 ESI 候选 */
        if (name[0] == '.') continue;
        out.push_back(std::move(name));
    }
    ::closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

bool EsiRepository::read_file(const std::string &dir, const std::string &file, std::string &out)
{
    // 防路径穿越
    if (file.empty() || file.find("..") != std::string::npos ||
        file.find('/') != std::string::npos || file.find('\\') != std::string::npos)
        return false;
    std::string path = dir + "/" + file;
    out = read_all(path);
    return !out.empty();
}

} // namespace ecat
