# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
sii_decode.py —— EtherCAT SII (Slave Information Interface / EEPROM 二进制) 逆向解析

从二进制的 .sii / EEPROM dump 提取全部有效信息 (与工程里 siitool 的 XML→SII 生成
方向互逆)。

格式依据 (与 third_party/siitool/sii.c 的 parse_* 实现一致):
  0x00  Preamble (16 B): PDI control/config, sync impulse, alias, checksum
  0x10  Std config (112 B): identity(vendor/product/revision/serial), mailbox 配置,
        mailbox 协议, EEPROM 大小, SII version
  0x80  起为类别区, 每类 = 4 B 头 (type word + 字数 word) + (2*字数) B 数据
类别: 0x0A Strings / 0x1E General / 0x28 FMMU / 0x29 SyncManager /
      0x32 TxPDO / 0x33 RxPDO / 0x3C DC

注意: siitool 的 parse_pdo_section 把整个 PDO 类别当成"一个 PDO 的条目表",
遇到一个类别内含多个 PDO (本文件 TxPDO 类别含 0x1a00 + 0x1a01) 时会把第二个
PDO 的头误读成"条目"。本脚本按 PDO 头里的 entries 计数正确切分。

用法: python3 sii_decode.py <file.sii> [--json]
"""
import json
import sys

# ---- 基础读取 (小端) ----
def u8(b, o):
    return b[o]

def u16(b, o):
    return b[o] | (b[o + 1] << 8)

def u32(b, o):
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)

def s16(b, o):
    v = u16(b, o)
    return v - 0x10000 if v & 0x8000 else v

def ee_to_bytes(x):
    """EEPROM 大小编码: bytes = (x << 7) + 0x80"""
    return (x << 7) + 0x80

# ---- 类别定义 ----
CAT = {
    0x0A: "Strings",
    0x1E: "General",
    0x28: "FMMU",
    0x29: "SyncManager",
    0x32: "TxPDO",
    0x33: "RxPDO",
    0x3C: "DC",
    0x1F: "DataTypes",
}

PHYSPORT = {0x00: "not used", 0x01: "MII", 0x02: "reserved", 0x03: "EBUS"}
SMTYPE = {0: "unused", 1: "Mailbox Out", 2: "Mailbox In",
          3: "Process Data Out", 4: "Process Data In"}

def parse_strings(data):
    """Strings 类别: count(1) + [len(1) + text] * count, id 从 1 递增"""
    count = data[0]
    pos, out = 1, {}
    for sid in range(1, count + 1):
        if pos >= len(data):
            break
        ln = data[pos]
        pos += 1
        out[sid] = data[pos:pos + ln].decode("latin-1")
        pos += ln
    return out

def cat_str(strings, idx):
    """把字符串索引解析成文本"""
    if idx == 0:
        return ""
    return strings.get(idx, "")

def parse_general(data, strings):
    """General 类别 (32 B) —— 字段与 sii.h struct _sii_general 一致"""
    g = {
        "group": cat_str(strings, data[0]),
        "group_index": data[0],
        "image": cat_str(strings, data[1]),
        "image_index": data[1],
        "order": cat_str(strings, data[2]),
        "order_index": data[2],
        "name": cat_str(strings, data[3]),
        "name_index": data[3],
    }
    coe = data[5]
    g["coe"] = {
        "enable_sdo": bool(coe & 0x01),
        "enable_sdo_info": bool(coe & 0x02),
        "enable_pdo_assign": bool(coe & 0x04),
        "enable_pdo_config": bool(coe & 0x08),
        "enable_upload_at_startup": bool(coe & 0x10),
        "enable_sdo_complete_access": bool(coe & 0x20),
    }
    g["foe_enabled"] = bool(data[6])
    g["eoe_enabled"] = bool(data[7])
    flags = data[11]
    g["flags"] = {
        "safe_op": bool(flags & 0x01),
        "not_lrw": bool(flags & 0x02),
        "mbox_data_link_layer": bool(flags & 0x04),
        "ident_al_status": bool(flags & 0x08),
        "ident_physical_memory": bool(flags & 0x10),
    }
    g["current_on_ebus_ma"] = s16(data, 12)
    ports = u16(data, 16)
    g["physical_ports"] = [PHYSPORT.get((ports >> (4 * i)) & 0xF, "?") for i in range(4)]
    g["physical_memory_address"] = u16(data, 18)
    return g

def parse_fmmu(data):
    """FMMU 类别: 每字节一个 FMMU 用途 (0x01 输出/0x02 输入/0x03 MBoxStat; 0x00/0xFF 未用)"""
    use = {0x00: "not used", 0xFF: "not used", 0x01: "Outputs", 0x02: "Inputs",
           0x03: "SyncM mailbox status (MBoxStat)"}
    return [{"fmmu": i, "usage": use.get(b, "?"), "raw": b}
            for i, b in enumerate(data)]

def parse_syncm(data):
    """SyncManager 类别: n × 8 B (start 2, len 2, control 1, status 1, enable 1, type 1)"""
    out = []
    for i in range(len(data) // 8):
        o = i * 8
        out.append({
            "sm": i,
            "start_address": u16(data, o),
            "length": u16(data, o + 2),
            "control": u8(data, o + 4),
            "status": u8(data, o + 5),
            "enable": u8(data, o + 6),
            "type": SMTYPE.get(u8(data, o + 7), "?"),
        })
    return out

def parse_pdo_category(data, strings, direction):
    """PDO 类别 (TxPDO/RxPDO): 一个类别可含多个 PDO, 每个 PDO =
    8 B 头 (index 2, entries 1, syncm 1, dcsync 1, name_index 1, flags 2)
    + entries × 8 B (index 2, subindex 1, name_index 1, data_type 1, bitlen 1, flags 2)"""
    pdos, pos = [], 0
    while pos + 8 <= len(data):
        pdo = {
            "direction": direction,
            "index": u16(data, pos),
            "entries_count": u8(data, pos + 2),
            "sync_manager": u8(data, pos + 3),
            "sync": u8(data, pos + 4),
            "name": cat_str(strings, u8(data, pos + 5)),
            "name_index": u8(data, pos + 5),
            "flags": u16(data, pos + 6),
            "entries": [],
        }
        pos += 8
        for _ in range(pdo["entries_count"]):
            if pos + 8 > len(data):
                break
            e = {
                "index": u16(data, pos),
                "subindex": u8(data, pos + 2),
                "name": cat_str(strings, u8(data, pos + 3)),
                "name_index": u8(data, pos + 3),
                "data_type": u8(data, pos + 4),
                "bit_length": u8(data, pos + 5),
                "flags": u16(data, pos + 6),
            }
            # 0x0000:00 且无名 = 位填充 (bit padding)
            if e["index"] == 0 and e["subindex"] == 0 and e["name_index"] == 0:
                e["kind"] = "padding"
            else:
                e["kind"] = "entry"
            pdo["entries"].append(e)
            pos += 8
        pdos.append(pdo)
    return pdos

def parse_dc(data):
    """DC 类别 (24 B): cycle 4, shift0 4, shift1 4, sync1Factor 2,
    assignActivate 2, sync0Factor 2, nameIdx 1, descIdx 1, reserved 4"""
    return {
        "cycle_time_0": u32(data, 0),
        "shift_time_0": u32(data, 4),
        "shift_time_1": u32(data, 8),
        "sync1_cycle_factor": u16(data, 12),
        "assign_activate": u16(data, 14),
        "sync0_cycle_factor": u16(data, 16),
        "name_index": u8(data, 18),
        "desc_index": u8(data, 19),
    }

def decode(path):
    data = open(path, "rb").read()
    result = {"file": path, "size": len(data)}

    # ---------- Preamble ----------
    result["preamble"] = {
        "pdi_control": u16(data, 0x00),
        "pdi_config": u16(data, 0x02),
        "sync_impulse_ns": u16(data, 0x04) * 10,
        "pdi_config2": u16(data, 0x06),
        "configured_station_alias": u16(data, 0x08),
        "checksum": u16(data, 0x0E),
    }

    # ---------- Std config ----------
    mbox_proto = u16(data, 0x38)
    result["config"] = {
        "vendor_id": u32(data, 0x10),
        "product_code": u32(data, 0x14),
        "revision": u32(data, 0x18),
        "serial": u32(data, 0x1C),
        "bootstrap_mbox": {
            "rx_offset": u16(data, 0x28), "rx_size": u16(data, 0x2A),
            "tx_offset": u16(data, 0x2C), "tx_size": u16(data, 0x2E),
        },
        "standard_mbox": {
            "rx_offset": u16(data, 0x30), "rx_size": u16(data, 0x32),
            "tx_offset": u16(data, 0x34), "tx_size": u16(data, 0x36),
        },
        "mailbox_protocols": {
            "coe": bool(mbox_proto & 0x0004),
            "eoe": bool(mbox_proto & 0x0002),
            "foe": bool(mbox_proto & 0x0001),
            "soe": bool(mbox_proto & 0x0008),
            "voe": bool(mbox_proto & 0x0010),
        },
        "eeprom_size_bytes": ee_to_bytes(u16(data, 0x7C)),
        "sii_version": u16(data, 0x7E),
    }

    # ---------- 类别扫描 ----------
    cats = {}
    order = []
    off = 0x80
    while off + 4 <= len(data):
        typ = u16(data, off)
        words = u16(data, off + 2)
        size = words * 2
        if words == 0:
            break
        body = data[off + 4: off + 4 + size]
        cats.setdefault(typ, []).append(body)
        order.append((off, typ, size))
        off += 4 + size
    result["category_offsets"] = [
        {"offset": "0x%04X" % o, "type": "0x%02X" % t,
         "name": CAT.get(t, "unknown"), "size": s} for o, t, s in order
    ]

    strings = parse_strings(cats[0x0A][0]) if 0x0A in cats else {}
    result["strings"] = {str(k): v for k, v in strings.items()}

    if 0x1E in cats:
        result["general"] = parse_general(cats[0x1E][0], strings)
    if 0x28 in cats:
        result["fmmu"] = parse_fmmu(cats[0x28][0])
    if 0x29 in cats:
        result["sync_managers"] = parse_syncm(cats[0x29][0])

    pdos = []
    for typ, name in ((0x33, "RxPDO"), (0x32, "TxPDO")):
        for body in cats.get(typ, []):
            pdos.extend(parse_pdo_category(body, strings, name))
    result["pdos"] = pdos

    if 0x3C in cats:
        dc = parse_dc(cats[0x3C][0])
        dc["name"] = cat_str(strings, dc["name_index"])
        dc["description"] = cat_str(strings, dc["desc_index"])
        result["dc"] = dc

    return result

def report(r):
    c, p = r["config"], r["preamble"]
    L = []
    L.append("=" * 72)
    L.append("SII 解析: %s  (%d 字节)" % (r["file"], r["size"]))
    L.append("=" * 72)
    L.append("")
    L.append("[Preamble / 配置]")
    L.append("  PDI Control          : 0x%04X" % p["pdi_control"])
    L.append("  PDI Config           : 0x%04X" % p["pdi_config"])
    L.append("  Sync Impulse Length  : %d ns" % p["sync_impulse_ns"])
    L.append("  PDI Config 2         : 0x%04X" % p["pdi_config2"])
    L.append("  Configured Station Alias: 0x%04X" % p["configured_station_alias"])
    L.append("  Checksum of Preamble : 0x%04X" % p["checksum"])
    L.append("")
    L.append("[Identity 身份]")
    L.append("  Vendor ID            : 0x%08X (%d)" % (c["vendor_id"], c["vendor_id"]))
    L.append("  Product Code         : 0x%08X (%d)" % (c["product_code"], c["product_code"]))
    L.append("  Revision No          : 0x%08X (%d)" % (c["revision"], c["revision"]))
    L.append("  Serial No            : 0x%08X" % c["serial"])
    L.append("  EEPROM size          : %d bytes" % c["eeprom_size_bytes"])
    L.append("  SII version          : %d" % c["sii_version"])
    L.append("")
    m = c["standard_mbox"]
    L.append("[Mailbox (standard)]")
    L.append("  Rx: offset 0x%04X size %d" % (m["rx_offset"], m["rx_size"]))
    L.append("  Tx: offset 0x%04X size %d" % (m["tx_offset"], m["tx_size"]))
    mb = c["mailbox_protocols"]
    L.append("  Protocols: " + ", ".join(k.upper() for k, v in mb.items() if v))
    L.append("")

    g = r.get("general")
    if g:
        L.append("[General 厂商信息]")
        L.append("  Name                 : %s" % g["name"])
        L.append("  Group                : %s" % g["group"])
        L.append("  Image                : %s" % (g["image"] or "(not set)"))
        L.append("  Order Number         : %s" % g["order"])
        coe = g["coe"]
        L.append("  CoE: SDO=%s SDO-Info=%s PDO-Assign=%s PDO-Config=%s "
                 "Upload-Startup=%s Complete-Access=%s" % tuple(
                     "yes" if coe[k] else "no" for k in
                     ("enable_sdo", "enable_sdo_info", "enable_pdo_assign",
                      "enable_pdo_config", "enable_upload_at_startup",
                      "enable_sdo_complete_access")))
        L.append("  FoE: %s | EoE: %s" % (
            "enabled" if g["foe_enabled"] else "not enabled",
            "enabled" if g["eoe_enabled"] else "not enabled"))
        fl = g["flags"]
        L.append("  Flags: SafeOp=%s notLRW=%s MBoxDataLinkLayer=%s "
                 "IdentALStatus=%s IdentPhysicalMemory=%s" % tuple(
                     "yes" if fl[k] else "no" for k in
                     ("safe_op", "not_lrw", "mbox_data_link_layer",
                      "ident_al_status", "ident_physical_memory")))
        L.append("  Current on EBus      : %d mA" % g["current_on_ebus_ma"])
        L.append("  Physical Ports       : " + ", ".join(
            "Port%d=%s" % (i, t) for i, t in enumerate(g["physical_ports"])))
        L.append("  Physical Memory Addr : 0x%04X" % g["physical_memory_address"])
        L.append("")

    if r.get("fmmu"):
        L.append("[FMMU]")
        for f in r["fmmu"]:
            L.append("  FMMU%d: %s" % (f["fmmu"], f["usage"]))
        L.append("")

    if r.get("sync_managers"):
        L.append("[SyncManager]")
        for s in r["sync_managers"]:
            L.append("  SM%d: addr 0x%04X len %-4d ctrl 0x%02X enable %d  %s" % (
                s["sm"], s["start_address"], s["length"], s["control"],
                s["enable"], s["type"]))
        L.append("")

    L.append("[PDO 映射]")
    for pdo in r["pdos"]:
        L.append("  %s 0x%04X  \"%s\"  SM%d  条目 %d  (flags 0x%04X)" % (
            pdo["direction"], pdo["index"], pdo["name"], pdo["sync_manager"],
            pdo["entries_count"], pdo["flags"]))
        for e in pdo["entries"]:
            if e["kind"] == "padding":
                L.append("      [填充] %d bit" % e["bit_length"])
            else:
                L.append("      0x%04X:%02X  %-32s  type 0x%02X  bitlen %-3d" % (
                    e["index"], e["subindex"], '"%s"' % e["name"],
                    e["data_type"], e["bit_length"]))
        L.append("")

    if r.get("dc"):
        d = r["dc"]
        L.append("[DC 分布式时钟]")
        L.append("  Cycle Time 0         : %d" % d["cycle_time_0"])
        L.append("  Shift Time 0 / 1     : %d / %d" % (d["shift_time_0"], d["shift_time_1"]))
        L.append("  Sync0 / Sync1 Factor : %d / %d" % (d["sync0_cycle_factor"], d["sync1_cycle_factor"]))
        L.append("  Assign Activate      : 0x%04X" % d["assign_activate"])
        L.append("  Name / Description   : %s / %s" % (d["name"], d["description"]))
        L.append("")

    L.append("[类别分布]")
    for c_ in r["category_offsets"]:
        L.append("  @%s  type %s  %-12s  %d 字节" % (
            c_["offset"], c_["type"], c_["name"], c_["size"]))
    L.append("")
    L.append("[Strings 字符串表] 共 %d 条" % len(r["strings"]))
    for k in sorted(r["strings"], key=int):
        L.append("  %2s: %s" % (k, r["strings"][k]))
    return "\n".join(L)

def main():
    if len(sys.argv) < 2:
        print("用法: python3 sii_decode.py <file.sii> [--json]")
        return 1
    path = sys.argv[1]
    r = decode(path)
    if "--json" in sys.argv:
        print(json.dumps(r, indent=2, ensure_ascii=False))
    else:
        print(report(r))
    return 0

if __name__ == "__main__":
    sys.exit(main())
