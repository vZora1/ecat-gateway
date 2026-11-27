# SPDX-License-Identifier: GPL-2.0-or-later
#
# REFERENCE PORT — RK3576 / Buildroot (AArch64)
#
# Adapt for your Buildroot/Yocto SDK. The toolchain and sysroot come from the
# Buildroot output tree; IgH must be a target (aarch64) build.
#
#   export RK3576_BR_OUT=/path/to/buildroot/output/<defconfig>
#   export IGH_ROOT=/path/to/target/igh/prefix        # include/ecrt.h + lib/libethercat.so
#
#   cmake -S . -B build/rk3576 -DCMAKE_TOOLCHAIN_FILE=/path/to/this/file \
#         -DCMAKE_BUILD_TYPE=Release
#   cmake --build build/rk3576 -j"$(nproc)"

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT DEFINED ENV{RK3576_BR_OUT})
    message(FATAL_ERROR
        "Set RK3576_BR_OUT to the Buildroot output directory, e.g.\n"
        "  export RK3576_BR_OUT=/opt/buildroot/output/your_board")
endif()
set(BR_OUT "$ENV{RK3576_BR_OUT}")
set(TOOLCHAIN_PREFIX aarch64-buildroot-linux-gnu-)

if(NOT EXISTS "${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}gcc")
    message(FATAL_ERROR
        "Buildroot toolchain not found: ${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}gcc")
endif()

set(CMAKE_C_COMPILER   ${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}gcc)
set(CMAKE_CXX_COMPILER ${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}g++)
set(CMAKE_AR           ${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}ar)
set(CMAKE_RANLIB       ${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}ranlib)
set(CMAKE_STRIP        ${BR_OUT}/host/bin/${TOOLCHAIN_PREFIX}strip)

# Buildroot staging tree == what the board's /usr contains
set(CMAKE_SYSROOT ${BR_OUT}/staging)

if(NOT DEFINED ENV{IGH_ROOT})
    message(FATAL_ERROR "Set IGH_ROOT to a target-built IgH install prefix")
endif()
set(IGH_ROOT "$ENV{IGH_ROOT}")
list(APPEND CMAKE_FIND_ROOT_PATH ${IGH_ROOT} ${IGH_ROOT}/lib ${CMAKE_SYSROOT})

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-rpath,/usr/lib")
