/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 *
 * Unit tests for config loading / persistence. No hardware, no IgH needed.
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <unistd.h>

#include "common/config.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char *what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

std::string make_temp_dir()
{
    char tmpl[] = "/tmp/ecat_cfg_XXXXXX";
    char *dir = mkdtemp(tmpl);
    return dir ? std::string(dir) : std::string();
}

void write_file(const std::string &path, const std::string &content)
{
    std::ofstream out(path);
    out << content;
}

} // namespace

int main()
{
    using ecat::Config;

    /* ---- 1. missing config file: defaults are kept, load returns false ---- */
    {
        Config cfg;
        bool ok = ecat::load_config("/nonexistent/ecat_gateway.json", cfg);
        check(!ok, "missing config file reports failure");
        check(cfg.esi_dir == "esi", "default esi dir is relative 'esi'");
        check(cfg.rt_cpu == -1, "default rt cpu is -1 (no pinning)");
        check(cfg.port == 8080, "default http port is 8080");
        check(cfg.master_index == 0, "default master index is 0");
    }

    const std::string dir = make_temp_dir();
    if (dir.empty()) {
        std::fprintf(stderr, "cannot create temp dir\n");
        return 1;
    }
    const std::string cfg_path = dir + "/config.json";

    /* ---- 2. partial config overrides only the given keys ---- */
    {
        write_file(cfg_path, R"({
  "http": { "port": 9091, "threads": 4 },
  "esi": { "dir": "/data/esi", "compat_mode": true },
  "rt": { "cpu": 2 },
  "log": { "level": 3 }
})");
        Config cfg;
        check(ecat::load_config(cfg_path, cfg), "valid config loads");
        check(cfg.port == 9091, "http.port parsed");
        check(cfg.threads == 4, "http.threads parsed");
        check(cfg.listen == "0.0.0.0", "untouched key keeps default");
        check(cfg.esi_dir == "/data/esi", "esi.dir parsed");
        check(cfg.esi_compat_mode, "esi.compat_mode parsed");
        check(cfg.rt_cpu == 2, "rt.cpu parsed");
        check(cfg.log_level == 3, "log.level parsed");
    }

    /* ---- 3. save_esi_compat_mode rewrites one key, keeps the rest ---- */
    {
        write_file(cfg_path, R"({
  "http": { "port": 9090 },
  "esi": { "dir": "esi" }
})");
        check(ecat::save_esi_compat_mode(cfg_path, true),
              "compat_mode persisted");
        Config cfg;
        check(ecat::load_config(cfg_path, cfg), "config reloads after write");
        check(cfg.port == 9090, "unrelated key survives compat_mode write");
        check(cfg.esi_compat_mode, "compat_mode round-trips");
    }

    std::remove(cfg_path.c_str());
    rmdir(dir.c_str());

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all config checks passed\n");
    return 0;
}
