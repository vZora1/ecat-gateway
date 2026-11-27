/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    http_api.cpp
 * @brief   REST 路由实现 (统一应答 {code,message,data}, HTTP 200)
 */
#include "http_api.hpp"

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

#include "codec.hpp"
#include "../engine/engine.hpp"
#include "../engine/igh_ioctl.hpp"
#include "../engine/pdo_util.hpp"
#include "../engine/esi_to_sii.hpp"
#include "../common/log.hpp"

using namespace hv;

namespace ecat {

namespace {

int json_reply(HttpResponse *resp, const nlohmann::json &j)
{
    resp->SetHeader("Content-Type", "application/json");
    resp->SetBody(j.dump());
    return 200;
}

nlohmann::json parse_body(HttpRequest *req)
{
    if (req->body.empty()) return nlohmann::json::object();
    nlohmann::json j = nlohmann::json::parse(req->body, nullptr, false);
    return j.is_discarded() ? nlohmann::json::object() : j;
}

int parse_pos(HttpRequest *req)
{
    return std::atoi(req->GetParam("position", "-1").c_str());
}

} // namespace

void register_http_api(HttpService &router, Engine &engine)
{
    // ---- 主站状态 ----
    router.GET("/api/v1/master/status", [&](HttpRequest *, HttpResponse *resp) {
        return json_reply(resp, ok_json(status_json(engine)));
    });

    // ---- 主站控制 ----
    router.POST("/api/v1/master/start", [&](HttpRequest *req, HttpResponse *resp) {
        return json_reply(resp, engine.command("start", parse_body(req)));
    });
    router.POST("/api/v1/master/stop", [&](HttpRequest *, HttpResponse *resp) {
        return json_reply(resp, engine.command("stop", nlohmann::json::object()));
    });
    router.POST("/api/v1/master/restart", [&](HttpRequest *req, HttpResponse *resp) {
        return json_reply(resp, engine.command("restart", parse_body(req)));
    });
    router.POST("/api/v1/master/rescan", [&](HttpRequest *, HttpResponse *resp) {
        return json_reply(resp, engine.command("rescan", nlohmann::json::object()));
    });
    router.POST("/api/v1/master/mode", [&](HttpRequest *req, HttpResponse *resp) {
        return json_reply(resp, engine.command("mode", parse_body(req)));
    });
    router.POST("/api/v1/master/cycle", [&](HttpRequest *req, HttpResponse *resp) {
        return json_reply(resp, engine.command("cycle", parse_body(req)));
    });
    router.POST("/api/v1/master/estop", [&](HttpRequest *, HttpResponse *resp) {
        // 急停: 清零 RxPDO 并下发 → 从站切 INIT → 停止主站 (引擎线程执行)
        return json_reply(resp, engine.command("estop", nlohmann::json::object()));
    });

    // ---- ESI 匹配模式 (兼容性模式开关) ----
    // GET  → 当前模式; POST {enable:true|false, persist?:true} → 切换
    // 兼容性模式: 只按 Product Code + Serial 匹配 ESI 文件 (忽略设备名/
    // vendor/revision/device_type), 用于 ESI 与固件命名不一致的现场。
    router.GET("/api/v1/master/esi-compat", [&](HttpRequest *, HttpResponse *resp) {
        return json_reply(resp, ok_json(nlohmann::json{
            {"enable",  engine.esi_compat_mode()},
            {"scope",   "product_code+serial"},
        }));
    });
    router.POST("/api/v1/master/esi-compat", [&](HttpRequest *req, HttpResponse *resp) {
        const nlohmann::json body = parse_body(req);
        if (!body.is_object() || !body.contains("enable") || !body["enable"].is_boolean())
            return json_reply(resp, err_json(1002, "missing boolean field: enable"));
        const bool enable  = body["enable"].get<bool>();
        const bool persist = body.value("persist", true);
        engine.set_esi_compat_mode(enable, persist);
        const bool running = engine.state() == 2;
        return json_reply(resp, ok_json(nlohmann::json{
            {"enable",       enable},
            {"persist",      persist},
            {"need_restart", running},   // 运行中切换 → 需重启主站才重新匹配
        }));
    });

    // ---- 从站信息 ----
    router.GET("/api/v1/master/slaves", [&](HttpRequest *, HttpResponse *resp) {
        Layout layout = engine.layout_copy();
        Snapshot s;
        engine.read_snapshot(s);

        nlohmann::json arr = nlohmann::json::array();
        int n = (int)layout.slaves.size();
        for (int i = 0; i < n; i++) {
            const auto &slave_meta = layout.slaves[i];
            nlohmann::json st = nlohmann::json{{"al_state", "unknown"}, {"online", false}};
            if (i < s.slave_count) {
                st["al_state"] = al_state_str(s.slaves[i].al_state);
                st["online"]   = s.slaves[i].online != 0;
            }
            arr.push_back(nlohmann::json{
                {"position", i},
                {"alias", slave_meta.alias},
                {"name", slave_meta.name},
                {"vendor_id", slave_meta.vendor_id},
                {"product_code", slave_meta.product_code},
                {"revision", slave_meta.revision_number},
                {"serial", slave_meta.serial_number},
                {"device_type", slave_meta.device_type},
                {"pdo_count", slave_meta.pdo_count},
                {"esi_file",  slave_meta.esi_file},
                {"mismatch",  engine.slave_mismatch(i)},
                {"esi_missing", engine.slave_esi_missing(i)},
                {"al_state", st["al_state"]},
                {"online", st["online"]},
            });
        }
        return json_reply(resp, ok_json(std::move(arr)));
    });

    router.GET("/api/v1/master/slaves/:position", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        Layout layout = engine.layout_copy();
        if (pos < 0 || pos >= (int)layout.slaves.size())
            return json_reply(resp, err_json(1007, "slave position not found"));

        const auto &slave_meta = layout.slaves[pos];
        nlohmann::json j = slave_meta_json(slave_meta);
        // 附上当前 AL 状态
        Snapshot s;
        engine.read_snapshot(s);
        if (pos < s.slave_count) {
            j["al_state"] = al_state_str(s.slaves[pos].al_state);
            j["online"]   = s.slaves[pos].online != 0;
        } else {
            j["al_state"] = "unknown";
            j["online"]   = false;
        }
        j["mismatch"] = engine.slave_mismatch(pos);
        j["warnings"] = engine.slave_warnings(pos);
        j["esi_missing"] = engine.slave_esi_missing(pos);
        return json_reply(resp, ok_json(std::move(j)));
    });

    router.GET("/api/v1/master/slaves/:position/pdo", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        Layout layout = engine.layout_copy();
        if (pos < 0 || pos >= (int)layout.slaves.size())
            return json_reply(resp, err_json(1007, "slave position not found"));

        // 返回完整从站信息 (含 vendor/product/esi_file) + Rx/Tx 布局
        const auto &slave_meta = layout.slaves[pos];
        nlohmann::json j = slave_meta_json(slave_meta);
        // 附上 RxPDO 已下发值缓存: 用户重新打开网页或多个用户同时打开时,
        // 都能看到上次配置好的参数值 (缓存由引擎在 pdo_write 时更新)。
        // j["rx"] 与 slave_meta.rx 顺序一致, 用 PdoMeta 的数值 index/subindex 查表。
        {
            auto rx_cache = engine.rx_value_cache_copy(pos);
            for (size_t i = 0; i < slave_meta.rx.size() && i < j["rx"].size(); i++) {
                const PdoMeta &entry_meta = slave_meta.rx[i];
                auto iter = rx_cache.find(((uint32_t)entry_meta.index << 8) |
                                          entry_meta.subindex);
                if (iter != rx_cache.end()) {
                    j["rx"][i]["value"]       = iter->second.value;
                    j["rx"][i]["cached_type"] = pdo_type_str(iter->second.type);
                    j["rx"][i]["has_value"]   = true;
                } else {
                    j["rx"][i]["has_value"] = false;
                }
            }
        }
        // 附上当前 AL 状态
        Snapshot s;
        engine.read_snapshot(s);
        if (pos < s.slave_count) {
            j["al_state"] = al_state_str(s.slaves[pos].al_state);
            j["online"]   = s.slaves[pos].online != 0;
        } else {
            j["al_state"] = "unknown";
            j["online"]   = false;
        }
        j["mismatch"] = engine.slave_mismatch(pos);
        j["esi_missing"] = engine.slave_esi_missing(pos);
        return json_reply(resp, ok_json(std::move(j)));
    });

    router.POST("/api/v1/master/slaves/:position/state", [&](HttpRequest *req, HttpResponse *resp) {
        nlohmann::json p = parse_body(req);
        p["position"] = parse_pos(req);
        return json_reply(resp, engine.command("slave_state", p));
    });

    // ---- 模块化设备 Profile (Module / Slot, ETG.5001.1) ----
    // GET: 槽位定义 + 模块库 + 当前配置 (供「Slot 配置」界面)
    router.GET("/api/v1/master/slaves/:position/slots", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        Layout layout = engine.layout_copy();
        if (pos < 0 || pos >= (int)layout.slaves.size())
            return json_reply(resp, err_json(1007, "slave position not found"));
        const SlaveMeta &slave_meta = layout.slaves[pos];
        nlohmann::json j = slave_meta_json(slave_meta);   // 含 slots/modules/slot_config
        j["position"]   = pos;
        j["is_modular"] = !slave_meta.slots.empty();
        return json_reply(resp, ok_json(std::move(j)));
    });

    // PUT: 保存模块配置 (写 CoE 0xF030 → 重扫刷新参数列表)
    router.PUT("/api/v1/master/slaves/:position/slots", [&](HttpRequest *req, HttpResponse *resp) {
        nlohmann::json p = parse_body(req);
        p["position"] = parse_pos(req);
        return json_reply(resp, engine.command("slots_apply", p));
    });

    // ---- 下载从站 SII (EEPROM 全量内容) ----
    // GET /api/v1/master/slaves/:position/sii?download=1
    //   读回从站 EEPROM 全量内容 (烧录验证用)。
    //   ?download=1 → application/octet-stream 下载 (slave<pos>.sii);
    //   否则 JSON: {size, words, categories:[{type, size_words}]}。
    router.GET("/api/v1/master/slaves/:position/sii", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        if (pos < 0)
            return json_reply(resp, err_json(1001, "position required"));

        std::vector<uint16_t> words;
        std::string err_msg;
        if (!igh_sii_read_all(engine.cfg().master_index, (uint16_t)pos, words, err_msg))
            return json_reply(resp, err_json(1015, "SII read failed: " + err_msg));

        std::string binary;
        binary.reserve(words.size() * 2);
        for (uint16_t w : words) {
            binary.push_back((char)(w & 0xff));
            binary.push_back((char)((w >> 8) & 0xff));
        }

        if (req->GetParam("download", "0") == "1") {
            resp->SetHeader("Content-Type", "application/octet-stream");
            resp->SetHeader("Content-Disposition",
                            "attachment; filename=\"slave" + std::to_string(pos) + ".sii\"");
            resp->SetBody(binary);
            return 200;
        }

        // 分类列表 (便于判断内容: 0x0a 字符串 / 0x32,0x33 PDO / 0x3c DC ...)
        nlohmann::json categories = nlohmann::json::array();
        {
            size_t off = 0x80;
            while (off + 4 <= binary.size()) {
                uint16_t t  = (uint16_t)((uint8_t)binary[off] | ((uint8_t)binary[off + 1] << 8));
                uint16_t sz = (uint16_t)((uint8_t)binary[off + 2] | ((uint8_t)binary[off + 3] << 8));
                if (t == 0xffff) break;
                categories.push_back({{"type", t}, {"size_words", sz}});
                off += 4 + (size_t)sz * 2;
            }
        }
        return json_reply(resp, ok_json(nlohmann::json{
            {"position", pos}, {"size", binary.size()}, {"words", words.size()},
            {"categories", categories}}));
    });

    // ---- PDO 读写 ----
    router.GET("/api/v1/pdo/:position", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        Snapshot s;
        engine.read_snapshot(s);
        nlohmann::json tx = nlohmann::json::array();
        for (int i = 0; i < s.tx_count; i++) {
            if (s.tx[i].slave != pos) continue;
            tx.push_back(nlohmann::json{
                {"index", fmt_index(s.tx[i].index)},
                {"subindex", s.tx[i].subindex},
                {"type", pdo_type_str((PdoType)s.tx[i].type)},
                {"value", s.tx[i].value},
                {"raw", s.tx[i].raw},
            });
        }
        return json_reply(resp, ok_json(nlohmann::json{
            {"position", pos}, {"cycle", s.cycle}, {"timestamp_us", s.timestamp_us},
            {"tx", std::move(tx)}}));
    });

    router.PUT("/api/v1/pdo/:position", [&](HttpRequest *req, HttpResponse *resp) {
        nlohmann::json p = parse_body(req);
        p["position"] = parse_pos(req);
        return json_reply(resp, engine.command("pdo_write", p));
    });

    // 清 0 指定从站全部 RxPDO (下一 RT 周期清零 domain 输出并下发)
    router.POST("/api/v1/pdo/:position/clear", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        if (pos < 0 || pos >= engine.slave_count()) {
            return json_reply(resp, err_json(1007, "slave position out of range"));
        }
        engine.request_clear_rxpdo(pos);
        return json_reply(resp, ok_json(nlohmann::json{{"cleared", true}, {"position", pos}}));
    });

    // ---- ESI ----
    router.GET("/api/v1/master/esi", [&](HttpRequest *, HttpResponse *resp) {
        auto files = engine.esi().list_files();
        nlohmann::json arr = nlohmann::json::array();
        for (auto &f : files) arr.push_back(f);
        return json_reply(resp, ok_json(std::move(arr)));
    });

    router.GET("/api/v1/master/esi/:file", [&](HttpRequest *req, HttpResponse *resp) {
        std::string file = req->GetParam("file");
        std::string content;
        if (!EsiRepository::read_file(engine.esi().dir(), file, content))
            return json_reply(resp, err_json(1010, "esi file not found: " + file));
        return json_reply(resp, ok_json(nlohmann::json{
            {"file", file}, {"content", std::move(content)}}));
    });

    // ---- ESI 上传 (网页上传 ESI XML, ≤500KB) ----
    router.POST("/api/v1/master/esi/upload", [&](HttpRequest *req, HttpResponse *resp) {
        const std::string &body = req->body;
        const size_t max_bytes = 500 * 1024;   // 500KB
        if (body.empty())
            return json_reply(resp, err_json(1001, "empty body"));
        if (body.size() > max_bytes)
            return json_reply(resp, err_json(1001,
                "file too large: " + std::to_string(body.size()) + " bytes (max 500KB)"));
        // 粗判是 ESI XML (至少含 <EtherCATInfo 或 <Device)
        if (body.find("<EtherCATInfo") == std::string::npos &&
            body.find("<Device") == std::string::npos)
            return json_reply(resp, err_json(1001, "not a valid ESI XML"));

        // 文件名: 可选 query 参数 name=xxx.xml, 缺省用随机名; 只允许 .xml
        std::string name = req->GetParam("name");
        if (name.empty()) {
            static std::atomic<uint64_t> seq{0};   // 多线程 HTTP 下必须原子自增
            name = "upload_" + std::to_string((uint64_t)::time(nullptr)) +
                   "_" + std::to_string(seq.fetch_add(1, std::memory_order_relaxed)) + ".xml";
        }
        // 防路径穿越: 只允许 [A-Za-z0-9_.-]
        for (char &c : name)
            if (!(std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-'))
                c = '_';
        std::string lower = name;
        for (char &c : lower) c = (char)std::tolower((unsigned char)c);
        if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".xml") != 0)
            name += ".xml";

        std::string path = engine.esi().dir() + "/" + name;
        {
            std::ofstream of(path, std::ios::binary | std::ios::trunc);
            if (!of)
                return json_reply(resp, err_json(1010, "cannot write " + path));
            of.write(body.data(), (std::streamsize)body.size());
        }

        // 针对目标从站 (可选 param pos, 仅用于提示)
        int pos = std::atoi(req->GetParam("pos", "-1").c_str());

        // 重新扫描 ESI 目录, 使新文件生效
        engine.esi().rescan();
        LOG_I("ESI uploaded: %s (%zu bytes) for slave pos=%d", name.c_str(), body.size(), pos);
        return json_reply(resp, ok_json(nlohmann::json{
            {"file", name}, {"size", body.size()}, {"pos", pos}}));
    });

    // ---- ESI → SII 转换 (siitool) ----
    // POST /api/v1/master/esi/:file/sii?download=1
    //   读取已上传的 ESI XML, 转换为 SII EEPROM 二进制。
    //   ?download=1 → 直接以 application/octet-stream 返回二进制;
    //   否则 JSON 返回 {size, hex} (hex = BASE64 由 data 字段携带)。
    router.POST("/api/v1/master/esi/:file/sii", [&](HttpRequest *req, HttpResponse *resp) {
        std::string file = req->GetParam("file");
        std::string content;
        if (!EsiRepository::read_file(engine.esi().dir(), file, content))
            return json_reply(resp, err_json(1010, "esi file not found: " + file));

        int device = std::atoi(req->GetParam("device", "0").c_str());
        bool dc_config  = req->GetParam("dc", "0") == "1";

        std::vector<uint8_t> sii = esi_to_sii(content, device, dc_config);
        if (sii.empty())
            return json_reply(resp, err_json(1012, "ESI→SII conversion failed (invalid ESI or no SII generated)"));

        if (req->GetParam("download", "0") == "1") {
            resp->SetHeader("Content-Type", "application/octet-stream");
            resp->SetHeader("Content-Disposition",
                            "attachment; filename=\"" + file + ".sii\"");
            resp->SetBody(std::string((const char *)sii.data(), sii.size()));
            return 200;
        }
        return json_reply(resp, ok_json(nlohmann::json{
            {"file", file}, {"size", sii.size()},
            {"data", nlohmann::json::binary_t(sii)}}));
    });

    // ---- 上传 ESI 三步合一 (对指定从站) ----
    // POST /api/v1/master/slaves/:position/esi-apply  (raw body = XML)
    //   ?pos 自动从 path 取; ?file=可选文件名
    //   步骤: 存 XML 到 ESI 目录 → siitool 转 SII → 烧写从站 EEPROM (停/启主站)
    router.POST("/api/v1/master/slaves/:position/esi-apply", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        if (pos < 0) return json_reply(resp, err_json(1001, "position required"));
        if (req->body.empty() || req->body.size() > 500 * 1024)
            return json_reply(resp, err_json(1001, "empty or too large XML body"));

        nlohmann::json p = {
            {"position", pos},
            {"xml", req->body},
            {"file", req->GetParam("file", "")},
        };
        return json_reply(resp, engine.command("esi_apply", p));
    });

    // ---- 格式化从站 EEPROM (全部写入 0xFF) ----
    // POST /api/v1/master/slaves/:position/eeprom-format?confirm=1
    //   高危: 清除从站身份/PDO/字符串, 需 confirm=1 显式确认。
    router.POST("/api/v1/master/slaves/:position/eeprom-format", [&](HttpRequest *req, HttpResponse *resp) {
        int pos = parse_pos(req);
        if (pos < 0) return json_reply(resp, err_json(1001, "position required"));
        nlohmann::json p = {
            {"position", pos},
            {"confirm", req->GetParam("confirm", "0") == "1"},
        };
        return json_reply(resp, engine.command("eeprom_format", p));
    });
}

} // namespace ecat
