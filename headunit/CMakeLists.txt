cmake_minimum_required(VERSION 3.16)
project(nbt_carlink LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CARLINK_TARGET_QNX "Cross-compile for BMW NBT EVO ID5/ID6 QNX 6.5.0 armv7" OFF)
option(CARLINK_USE_MMR "Use stock QNX mm-renderer + annexb.fifo IVA-HD HW H.264 decoder (NBT-AAD method)" ON)
option(CARLINK_ENABLE_SCREEN "Link QNX Screen API for physical display probing / fallback rendering" OFF)
option(CARLINK_USE_MBEDTLS "Link static mbedTLS 2.28 LTS for real ECDH P-256 + AES-128-GCM" OFF)
option(CARLINK_USE_FFMPEG "Link static ARMv7 NEON FFmpeg libavcodec fallback decoder" OFF)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

# ==============================================================================
# 1. Core Daemon: nbt-carlinkd -> /opt/carlink/nbt-carlinkd
# ==============================================================================
add_executable(nbt-carlinkd
    src/daemon/main.cpp
    src/daemon/bmw_input.cpp
    src/daemon/config.cpp
    src/daemon/id6_env.cpp
    src/daemon/ipc_server.cpp
    src/protocol/carlink_crypto.cpp
    src/protocol/ble_advertiser.cpp
    src/protocol/carlife_hu.cpp
    src/protocol/ucar_session.cpp
    src/protocol/iccoa_ucar_v2.cpp
    src/protocol/usb_carlink.cpp
    src/protocol/wfd_rtsp_server.cpp
    src/media/rtp_ts_demuxer.cpp
    src/media/mmr_video_sink.cpp
    src/media/bmw_audio.cpp
    src/media/volume_osd.cpp
    src/media/qnx_screen_renderer.cpp
)

if(CARLINK_USE_MBEDTLS)
    target_compile_definitions(nbt-carlinkd PRIVATE CARLINK_USE_MBEDTLS=1)
    if(DEFINED MBEDTLS_PREFIX)
        target_include_directories(nbt-carlinkd PRIVATE "${MBEDTLS_PREFIX}/include")
        target_link_directories(nbt-carlinkd PRIVATE "${MBEDTLS_PREFIX}/lib")
    endif()
    target_link_libraries(nbt-carlinkd PRIVATE mbedtls mbedx509 mbedcrypto)
endif()

if(CARLINK_USE_FFMPEG)
    target_compile_definitions(nbt-carlinkd PRIVATE CARLINK_USE_FFMPEG=1)
    target_link_libraries(nbt-carlinkd PRIVATE avcodec avutil)
endif()

if(CARLINK_TARGET_QNX)
    target_compile_definitions(nbt-carlinkd PRIVATE __QNX_NBT_EVO__=1)
    target_link_options(nbt-carlinkd PRIVATE -static-libstdc++ -static-libgcc)
    target_link_libraries(nbt-carlinkd PRIVATE usbdi socket m)
    if(CARLINK_USE_MMR)
        # Uses runtime dlopen("libmmrndclient.so.1") so no proprietary compile-time headers needed
        target_compile_definitions(nbt-carlinkd PRIVATE CARLINK_USE_MMR=1)
    endif()
    if(CARLINK_ENABLE_SCREEN)
        target_compile_definitions(nbt-carlinkd PRIVATE CARLINK_USE_QNX_SCREEN=1)
        target_link_libraries(nbt-carlinkd PRIVATE screen EGL GLESv2)
    endif()
else()
    find_package(Threads REQUIRED)
    target_link_libraries(nbt-carlinkd PRIVATE Threads::Threads dl)
endif()

# ==============================================================================
# 2. ID6 HMI Plugin Shared Library: libNbtCarlink.so
#    Deployed to: /opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so
# ==============================================================================
add_library(NbtCarlink SHARED
    src/hmi_plugin/nbt_carlink_plugin.cpp
)

set_target_properties(NbtCarlink PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME "NbtCarlink"
)

if(CARLINK_TARGET_QNX)
    target_compile_definitions(NbtCarlink PRIVATE __QNX_NBT_EVO__=1)
    target_compile_options(NbtCarlink PRIVATE -fvisibility=hidden -fno-exceptions -fno-rtti)
    # -static-libstdc++ with zero C++ usage pulls 0 bytes from libstdc++.a and eliminates DT_NEEDED libstdc++.so.6
    target_link_options(NbtCarlink PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,-z,nodelete)
    target_link_libraries(NbtCarlink PRIVATE socket)
endif()

# Optional host-side unit tests (no QNX SDK needed), e.g.:
#   cmake -S headunit -B build-host -DCARLINK_BUILD_TESTS=ON
#   cmake --build build-host && ctest --test-dir build-host --output-on-failure
if(NOT CARLINK_TARGET_QNX)
    option(CARLINK_BUILD_TESTS "Build host-side unit tests" OFF)
    if(CARLINK_BUILD_TESTS)
        enable_testing()
        add_executable(test_media_info tools/test_media_info.cpp)
        target_include_directories(test_media_info PRIVATE include)
        add_test(NAME test_media_info COMMAND test_media_info)
    endif()
endif()
