# QNX 6.5.0 SP1 ARMv7 (TI OMAP5432 / hu-omap) CMake Toolchain File
# Usage:
#   export QNX_HOST=/opt/qnx650/host/linux/x86
#   export QNX_TARGET=/opt/qnx650/target/qnx6
#   cmake -B build-qnx -DCMAKE_TOOLCHAIN_FILE=cmake/qnx-armv7-toolchain.cmake -DCARLINK_TARGET_QNX=ON

set(CMAKE_SYSTEM_NAME QNX)
set(CMAKE_SYSTEM_VERSION 6.5.0)
set(CMAKE_SYSTEM_PROCESSOR armv7)

if(NOT DEFINED ENV{QNX_HOST} OR NOT DEFINED ENV{QNX_TARGET})
    message(FATAL_ERROR "Please source qnx650-env.sh so QNX_HOST and QNX_TARGET are defined.")
endif()

set(QNX_HOST "$ENV{QNX_HOST}")
set(QNX_TARGET "$ENV{QNX_TARGET}")

set(CMAKE_C_COMPILER "${QNX_HOST}/usr/bin/ntoarmv7-gcc")
set(CMAKE_CXX_COMPILER "${QNX_HOST}/usr/bin/ntoarmv7-g++")
set(CMAKE_AR "${QNX_HOST}/usr/bin/ntoarmv7-ar" CACHE FILEPATH "Archiver")
set(CMAKE_RANLIB "${QNX_HOST}/usr/bin/ntoarmv7-ranlib" CACHE FILEPATH "Ranlib")
set(CMAKE_STRIP "${QNX_HOST}/usr/bin/ntoarmv7-strip" CACHE FILEPATH "Strip")

# Cortex-A15 (OMAP5432) with NEON + VFPv3-D16 / VFPv4 softfp ABI matching QNX 6.5.0 armle-v7
set(QNX_ARM_FLAGS "-march=armv7-a -mfpu=neon -mfloat-abi=softfp -fPIC")
set(CMAKE_C_FLAGS_INIT "${QNX_ARM_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${QNX_ARM_FLAGS} -fno-exceptions")

# Avoid missing newer libstdc++ symbols on stock NBTevo_O18184I image
set(CMAKE_EXE_LINKER_FLAGS_INIT "-Wl,--as-needed -static-libgcc")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-Wl,--as-needed -static-libgcc")

set(CMAKE_SYSROOT "${QNX_TARGET}")
set(CMAKE_FIND_ROOT_PATH "${QNX_TARGET}/armle-v7")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
