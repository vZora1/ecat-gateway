# SPDX-License-Identifier: GPL-2.0-or-later
#
# REFERENCE PORT — T153-class board, ARMv7 (arm-linux-gnueabihf)
#
# Copy this file out of the tree and adapt it for your board. It expects a
# Linaro-style toolchain and a target-built IgH master prefix:
#
#   export T153_TOOLCHAIN_DIR=/path/to/gcc-linaro-11.3.1-...-arm-linux-gnueabihf
#   export IGH_ROOT=/path/to/target/igh/prefix        # include/ecrt.h + lib/libethercat.so
#
#   cmake -S . -B build/t153 -DCMAKE_TOOLCHAIN_FILE=/path/to/this/file \
#         -DCMAKE_BUILD_TYPE=Release
#   cmake --build build/t153 -j"$(nproc)"

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR armv7l)

if(NOT DEFINED ENV{T153_TOOLCHAIN_DIR})
    message(FATAL_ERROR
        "Set T153_TOOLCHAIN_DIR to the unpacked ARMv7 toolchain, e.g.\n"
        "  export T153_TOOLCHAIN_DIR=/opt/toolchains/gcc-linaro-11.3.1-arm-linux-gnueabihf")
endif()
set(TOOLCHAIN_BASE "$ENV{T153_TOOLCHAIN_DIR}")
set(TOOLCHAIN_PREFIX arm-linux-gnueabihf-)

set(CMAKE_C_COMPILER   ${TOOLCHAIN_BASE}/bin/${TOOLCHAIN_PREFIX}gcc)
set(CMAKE_CXX_COMPILER ${TOOLCHAIN_BASE}/bin/${TOOLCHAIN_PREFIX}g++)
set(CMAKE_AR           ${TOOLCHAIN_BASE}/bin/${TOOLCHAIN_PREFIX}ar)
set(CMAKE_RANLIB       ${TOOLCHAIN_BASE}/bin/${TOOLCHAIN_PREFIX}ranlib)
set(CMAKE_STRIP        ${TOOLCHAIN_BASE}/bin/${TOOLCHAIN_PREFIX}strip)

# Toolchain sysroot: provides the standard ARM libs (librt, libpthread, ...)
set(CMAKE_SYSROOT ${TOOLCHAIN_BASE}/arm-linux-gnueabihf/libc)

# IgH prefix (target build!): the gateway links against it
if(NOT DEFINED ENV{IGH_ROOT})
    message(FATAL_ERROR "Set IGH_ROOT to a target-built IgH install prefix")
endif()
set(IGH_ROOT "$ENV{IGH_ROOT}")
list(APPEND CMAKE_FIND_ROOT_PATH ${IGH_ROOT} ${IGH_ROOT}/lib ${CMAKE_SYSROOT})

# Search the sysroot/IgH prefix only, never the host
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Runtime library search path on the target
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-rpath,/usr/lib")
