cmake_minimum_required(VERSION 3.24)
project(ScreenManager VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TD_BUILD_TESTS "Build unit tests" ON)
option(TD_BUILD_APP "Build the Windows service (needs Windows SDK + NVENC headers)" ${WIN32})
set(TD_NVCODEC_TAG "n12.1.14.1" CACHE STRING "FFmpeg/nv-codec-headers tag providing nvEncodeAPI.h")
set(TD_NVCODEC_DIR "" CACHE PATH "Directory containing ffnvcodec/nvEncodeAPI.h (skips download)")
# NVIDIA/nvapi has no tags: pinned commit. Headers only (MIT); functions come from the driver's nvapi64.dll.
set(TD_NVAPI_COMMIT "51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e" CACHE STRING "NVIDIA/nvapi commit providing nvapi.h")
set(TD_NVAPI_DIR "" CACHE PATH "Directory containing nvapi.h (skips download)")
# Dear ImGui (MIT): the main window (settings_window.cpp), D3D11 + Win32 backends
set(TD_IMGUI_TAG "v1.93.1" CACHE STRING "ocornut/imgui tag")
set(TD_IMGUI_DIR "" CACHE PATH "Directory containing imgui.cpp (skips download)")

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /MP)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    # Small static binary: no VC runtime DLL dependency for the service
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    add_compile_options(-Wall -Wextra)
endif()

# ------------------------------------------------------------------ core (platform independent)
add_library(td_core STATIC
    src/core/protocol.cpp
    src/core/profile.cpp
    src/core/toml.cpp
    src/core/config.cpp
    src/core/h264.cpp
    src/core/adb_proto.cpp
    src/core/log.cpp
)
target_include_directories(td_core PUBLIC src)

# ------------------------------------------------------------------ tests
if(TD_BUILD_TESTS)
    add_executable(td_tests
        tests/test_main.cpp
        tests/test_protocol.cpp
        tests/test_core.cpp
        tests/test_h264.cpp
    )
    target_link_libraries(td_tests PRIVATE td_core)
    target_include_directories(td_tests PRIVATE tests)
    set(TD_VECTORS "${CMAKE_CURRENT_SOURCE_DIR}/../protocol/testvectors/vectors.txt")
    target_compile_definitions(td_tests PRIVATE TD_VECTORS_FILE="${TD_VECTORS}")
    enable_testing()
    add_test(NAME td_tests COMMAND td_tests)
    add_custom_target(vectors
        COMMAND td_tests --write-vectors "${TD_VECTORS}"
        DEPENDS td_tests
        COMMENT "Regenerating protocol golden vectors")
endif()

# ------------------------------------------------------------------ Windows service
if(TD_BUILD_APP)
    enable_language(RC)
    if(TD_NVCODEC_DIR)
        set(NVCODEC_INCLUDE "${TD_NVCODEC_DIR}")
    else()
        include(FetchContent)
        FetchContent_Declare(nvcodec
            URL https://github.com/FFmpeg/nv-codec-headers/archive/refs/tags/${TD_NVCODEC_TAG}.tar.gz
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(nvcodec)
        set(NVCODEC_INCLUDE "${nvcodec_SOURCE_DIR}/include")
    endif()
    if(TD_NVAPI_DIR)
        set(NVAPI_INCLUDE "${TD_NVAPI_DIR}")
    else()
        include(FetchContent)
        FetchContent_Declare(nvapi
            URL https://github.com/NVIDIA/nvapi/archive/${TD_NVAPI_COMMIT}.tar.gz
            URL_HASH SHA256=8231f0c4ddd2473e34d891bc4a627f02cb7d01a43c5e69ed8670c85e00a89cdc
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(nvapi)  # no CMakeLists.txt in the archive: only populates
        set(NVAPI_INCLUDE "${nvapi_SOURCE_DIR}")
    endif()

    if(TD_IMGUI_DIR)
        set(IMGUI_DIR "${TD_IMGUI_DIR}")
    else()
        include(FetchContent)
        FetchContent_Declare(imgui
            URL https://github.com/ocornut/imgui/archive/refs/tags/${TD_IMGUI_TAG}.tar.gz
            URL_HASH SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(imgui)  # no CMakeLists.txt upstream: only populates
        set(IMGUI_DIR "${imgui_SOURCE_DIR}")
    endif()
    add_library(td_imgui STATIC
        ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
    target_include_directories(td_imgui PUBLIC "${IMGUI_DIR}")
    target_compile_definitions(td_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_DISABLE_DEMO_WINDOWS
        IMGUI_DISABLE_DEBUG_TOOLS)
    if(MSVC)
        target_compile_options(td_imgui PRIVATE /W0)
    endif()

    # Everything except the entry point lives in a static lib so the console self-test tool can reuse it.
    set(TD_WIN_SOURCES
        src/win/util.cpp
        src/win/vdisplay.cpp
        src/win/capture.cpp
        src/win/nvenc.cpp
        src/win/selftest.cpp
        src/win/adb_client.cpp
        src/win/device_manager.cpp
        src/win/cursor_compositor.cpp
        src/win/transport.cpp
        src/win/touch_input.cpp
        src/win/streamer.cpp
        src/win/session.cpp
        src/win/test_scene.cpp
        src/win/usb_speed.cpp
        src/win/system_events.cpp
        src/win/tray.cpp
        src/win/settings_window.cpp
        src/win/latency_test_window.cpp
        src/win/service.cpp
        src/win/app.cpp
        src/win/debug_report.cpp
        src/win/driver_install.cpp
        src/win/nv_profile.cpp
    )
    add_library(td_win STATIC ${TD_WIN_SOURCES})
    target_include_directories(td_win PUBLIC src "${NVCODEC_INCLUDE}")
    target_include_directories(td_win PRIVATE "${NVAPI_INCLUDE}")
    target_link_libraries(td_win PRIVATE td_imgui)
    target_link_libraries(td_win PUBLIC td_core
        d3d11 dxgi d3dcompiler ws2_32 setupapi cfgmgr32 wtsapi32 userenv shell32 comctl32 advapi32 powrprof shlwapi avrt dwmapi psapi newdev)
    target_compile_definitions(td_win PUBLIC TD_VERSION="${PROJECT_VERSION}")

    # Console tool: stage-1 check (capture -> NVENC) without a tablet.
    add_executable(td_selftest src/win/selftest_main.cpp src/win/touch_selftest.cpp)
    target_link_libraries(td_selftest PRIVATE td_win)

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/win/main.cpp")
        add_executable(ScreenManager WIN32 src/win/main.cpp res/ScreenManager.rc)
        target_link_libraries(ScreenManager PRIVATE td_win)
        if(MSVC)
            target_link_options(ScreenManager PRIVATE /MANIFEST:NO)
        endif()
        install(TARGETS ScreenManager RUNTIME DESTINATION .)
    endif()
    install(TARGETS td_selftest RUNTIME DESTINATION .)
endif()
