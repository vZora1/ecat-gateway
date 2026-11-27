/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    log.hpp
 * @brief   轻量日志 (header-only, 线程安全)
 */
#pragma once

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

namespace ecat {

enum class LogLevel { Error = 0, Warn = 1, Info = 2, Debug = 3 };

inline LogLevel    g_log_level = LogLevel::Info;
inline std::FILE  *g_log_file  = nullptr;
inline std::mutex  g_log_mutex;

inline void log_init(LogLevel level, const std::string &path)
{
    g_log_level = level;
    if (!path.empty())
        g_log_file = std::fopen(path.c_str(), "a");
}

inline const char *log_level_name(LogLevel l)
{
    switch (l) {
        case LogLevel::Error: return "ERR";
        case LogLevel::Warn:  return "WRN";
        case LogLevel::Info:  return "INF";
        case LogLevel::Debug: return "DBG";
    }
    return "?";
}

inline void log_write(LogLevel level, const char *fmt, ...)
{
    if ((int)level > (int)g_log_level) return;
    std::lock_guard<std::mutex> lk(g_log_mutex);

    std::time_t now = std::time(nullptr);
    struct tm time_info {};
    localtime_r(&now, &time_info);
    char ts[32];
    std::strftime(ts, sizeof(ts), "%F %T", &time_info);

    std::FILE *out = g_log_file ? g_log_file : stderr;
    std::fprintf(out, "[%s][%s] ", ts, log_level_name(level));
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(out, fmt, ap);
    va_end(ap);
    std::fprintf(out, "\n");
    std::fflush(out);
}

} // namespace ecat

#define LOG_E(...) ::ecat::log_write(::ecat::LogLevel::Error, __VA_ARGS__)
#define LOG_W(...) ::ecat::log_write(::ecat::LogLevel::Warn,  __VA_ARGS__)
#define LOG_I(...) ::ecat::log_write(::ecat::LogLevel::Info,  __VA_ARGS__)
#define LOG_D(...) ::ecat::log_write(::ecat::LogLevel::Debug, __VA_ARGS__)
