/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    http_api.hpp
 * @brief   REST 路由注册
 */
#pragma once

#include "hv/HttpService.h"

namespace ecat {

class Engine;

/** 把所有 /api/v1/... 路由注册到 router 上。 */
void register_http_api(hv::HttpService &router, Engine &engine);

} // namespace ecat
