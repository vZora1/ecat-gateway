/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    json_util.hpp
 * @brief   统一应答封装 (code/message/data) 与 JSON 类型
 *
 * 使用 libhv 内置的 nlohmann::json (include/hv/json.hpp) 作为唯一 JSON 库。
 */
#pragma once

#include <string>

#include "hv/json.hpp"

namespace ecat {

inline nlohmann::json ok_json(nlohmann::json data = nlohmann::json::object())
{
    nlohmann::json json;
    json["code"]    = 0;
    json["message"] = "ok";
    json["data"]    = std::move(data);
    return json;
}

inline nlohmann::json err_json(int code, const std::string &msg)
{
    nlohmann::json json;
    json["code"]    = code;
    json["message"] = msg;
    json["data"]    = nlohmann::json::object();
    return json;
}

} // namespace ecat
