# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# Tests
#   config_unit  — config parsing / persistence (no hardware, no IgH needed)
#   smoke        — end-to-end HTTP + Web UI check, only with ECAT_IGH_STUB=ON

add_executable(test_config test_config.cpp
    ${CMAKE_SOURCE_DIR}/src/common/config.cpp)
target_include_directories(test_config PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/common
    ${CMAKE_SOURCE_DIR}/third_party/libhv
    ${CMAKE_SOURCE_DIR}/third_party/libhv/include)

add_test(NAME config_unit COMMAND test_config)

if(ECAT_IGH_STUB)
    add_test(NAME smoke
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/smoke_test.sh $<TARGET_FILE:ecatd>)
    set_tests_properties(smoke PROPERTIES TIMEOUT 60)
endif()
