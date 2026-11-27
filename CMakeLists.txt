# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 ecat-gateway contributors
#
# ecat_gateway — EtherCAT master network gateway (REST + WebSocket + Web UI)
#
# Build requirements:
#   - CMake >= 3.16, a C/C++17 toolchain
#   - IgH EtherCAT master userspace library (LGPL-2.1): ecrt.h + libethercat
#     Point IGH_ROOT at the install prefix (env var or -DIGH_ROOT=...),
#     default /usr/local.
#   - libxml2 + zlib (only needed for the ESI -> SII conversion feature)
#
# Options:
#   -DECAT_IGH_STUB=ON    Link the bundled no-hardware stub instead of a real
#                         libethercat. For development and CI only.
#   -DECAT_BUILD_TESTS=ON Build unit tests and the smoke test (default ON).

cmake_minimum_required(VERSION 3.16)
project(ecat_gateway VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_FLAGS_DEBUG   "-O0 -g -Wall -Wextra")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG -Wall -Wextra")

option(ECAT_BUILD_TESTS "Build unit tests and the smoke test" ON)
option(ECAT_IGH_STUB "Link the bundled no-hardware IgH stub (dev/CI only)" OFF)

include(GNUInstallDirs)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# IgH EtherCAT master userspace library (ecrt.h + libethercat.so, LGPL-2.1)
# ---------------------------------------------------------------------------
if(ECAT_IGH_STUB)
    message(STATUS "ECAT_IGH_STUB=ON: linking the no-hardware IgH stub "
                   "(no EtherCAT master required)")
    set(IGH_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/third_party/igh/include")
    set(IGH_LIB_TARGET ecrt_stub)
else()
    if(NOT IGH_ROOT)
        if(DEFINED ENV{IGH_ROOT})
            set(IGH_ROOT "$ENV{IGH_ROOT}")
        else()
            set(IGH_ROOT "/usr/local")
        endif()
    endif()
    message(STATUS "IgH EtherCAT master root: ${IGH_ROOT}")

    find_path(IGH_INCLUDE_DIR ecrt.h
        PATHS ${IGH_ROOT}/include /usr/local/include /usr/include)
    find_library(ETHERCAT_LIB NAMES ethercat
        PATHS ${IGH_ROOT}/lib/.libs ${IGH_ROOT}/lib /usr/local/lib /usr/lib)

    if(NOT IGH_INCLUDE_DIR OR NOT ETHERCAT_LIB)
        message(FATAL_ERROR
            "IgH EtherCAT master not found under IGH_ROOT=${IGH_ROOT}\n"
            "Install the IgH master userspace library, then point IGH_ROOT at\n"
            "the install prefix (it must contain include/ecrt.h and\n"
            "lib/libethercat.so):\n"
            "    cmake -DIGH_ROOT=/opt/etherlab ...\n"
            "or build for development without hardware:\n"
            "    cmake -DECAT_IGH_STUB=ON ...")
    endif()
    set(IGH_LIB_TARGET ${ETHERCAT_LIB})
endif()

# ---------------------------------------------------------------------------
# libxml2 / zlib (siitool: ESI XML -> SII EEPROM conversion)
# ---------------------------------------------------------------------------
find_package(LibXml2 REQUIRED)
find_package(ZLIB REQUIRED)

# ---------------------------------------------------------------------------
# libhv (HTTP + WebSocket + static files + JSON, BSD-3-Clause)
# ---------------------------------------------------------------------------
set(BUILD_EXAMPLES   OFF CACHE BOOL "" FORCE)
set(BUILD_UNITTEST   OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED     OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC     ON  CACHE BOOL "" FORCE)
set(WITH_HTTP        ON  CACHE BOOL "" FORCE)
set(WITH_HTTP_SERVER ON  CACHE BOOL "" FORCE)
set(WITH_OPENSSL     OFF CACHE BOOL "" FORCE)
set(WITH_MQTT        OFF CACHE BOOL "" FORCE)
set(WITH_PROTOCOL    OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/libhv)

# ---------------------------------------------------------------------------
# Optional no-hardware stub of libethercat (ECAT_IGH_STUB only)
# ---------------------------------------------------------------------------
if(ECAT_IGH_STUB)
    add_library(ecrt_stub STATIC tests/stub/ecrt_stub.c)
    target_include_directories(ecrt_stub PRIVATE ${IGH_INCLUDE_DIR})
endif()

# ---------------------------------------------------------------------------
# ecatd
# ---------------------------------------------------------------------------
add_executable(ecatd
    src/main.cpp
    src/common/config.cpp
    src/engine/ecat_master.cpp
    src/engine/ecat_rt.cpp
    src/engine/engine.cpp
    src/engine/pdo_util.cpp
    src/engine/esi.cpp
    src/engine/igh_ioctl.cpp
    src/engine/esi_to_sii.cpp
    src/server/http_api.cpp
    src/server/ws_hub.cpp
    # vendored siitool: ESI(XML) -> SII conversion library
    third_party/siitool/sii.c
    third_party/siitool/esi.c
    third_party/siitool/esifile.c
    third_party/siitool/crc8.c
)

target_include_directories(ecatd PRIVATE
    ${IGH_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/common
    ${CMAKE_SOURCE_DIR}/src/engine
    ${CMAKE_SOURCE_DIR}/src/server
    ${CMAKE_SOURCE_DIR}/third_party/libhv
    ${CMAKE_SOURCE_DIR}/third_party/libhv/include
    ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(ecatd PRIVATE
    ECAT_GATEWAY_VERSION="${PROJECT_VERSION}")

target_link_libraries(ecatd PRIVATE
    hv_static
    ${IGH_LIB_TARGET}
    Threads::Threads
    LibXml2::LibXml2
    ZLIB::ZLIB
    m
)

# librt is a separate library only on some systems (glibc >= 2.17 folded it in)
find_library(RT_LIB rt)
if(RT_LIB)
    target_link_libraries(ecatd PRIVATE ${RT_LIB})
endif()

set_target_properties(ecatd PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# ---------------------------------------------------------------------------
# Install: self-contained tree (bin/ config/ webui/ systemd/) so that the
# relative "esi" / "webui" config paths keep working after `make install`.
# Typical prefix: /opt/ecat_gateway
# ---------------------------------------------------------------------------
install(TARGETS ecatd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES config/ecat_gateway.json DESTINATION config)
install(DIRECTORY webui DESTINATION .)
install(FILES systemd/ecat_gateway.service DESTINATION systemd)
install(FILES README.md LICENSE DESTINATION .)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(ECAT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
