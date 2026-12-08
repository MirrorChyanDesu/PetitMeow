cmake_minimum_required(VERSION 3.22)
project(petit_agent VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PETIT_BUILD_AGENT_BIN "Build libpetit_agent.so executable linked against MaaAgentServer" ON)
option(PETIT_BUILD_TESTS "Build offline host unit tests" ON)
set(MAA_SDK_INCLUDE_DIR "" CACHE PATH "Path to MaaFramework SDK include directory")
set(MAA_SDK_LIB_DIR "" CACHE PATH "Path to directory containing libMaaAgentServer.so")

add_library(petit_core STATIC
    src/image.cpp
    src/image_ops.cpp
    src/image_match.cpp
    src/png_loader.cpp
    src/json_lite.cpp
    src/coord_mapper.cpp
    src/resource_resolver.cpp
    src/touch_guard.cpp
    src/virtual_joystick.cpp
    src/thermal_policy.cpp
    src/illuminant.cpp
    src/bite_detector.cpp
    src/redline_detector.cpp
    src/food_vision.cpp
    src/dialogue_detector.cpp
    src/fish_onnx.cpp
    src/ort_fish_engine.cpp
    src/water_vision.cpp
    src/water_river_vision.cpp
    src/water_fish_vision.cpp
    src/coastal_contour.cpp
    src/bobber_vision.cpp
    src/exploration_vision.cpp
    src/claim_vision.cpp
    src/rhythm_vision.cpp
    src/probe_runner.cpp
    src/probe_vision_ops.cpp
    src/tasks.cpp
    src/task_fishing.cpp
    src/task_fishing_aim.cpp
    src/task_start_game.cpp
    src/task_routine.cpp
    src/task_routine_extra.cpp
    src/task_patrol.cpp
    src/task_patrol_pickup.cpp
    src/task_assist.cpp
    src/nav/homography_stitch.cpp
    src/nav/spherical_stitch.cpp
    src/nav/spherical_graph.cpp
    src/nav/spherical_affine.cpp
    src/nav/spherical_blend.cpp
    src/nav/spherical_grid.cpp
    src/nav/island_cache.cpp
    src/nav/voxel_detector.cpp
    src/nav/pose_estimator.cpp
    src/nav/player_locator.cpp
    src/nav/player_locator_offscreen.cpp
    src/nav/player_locator_adaptive.cpp
    src/nav/woodcutting_vision.cpp
    src/nav/route_planner.cpp
    src/nav/mobile_map_io.cpp
    src/nav/nav_session.cpp
    src/nav/coast_navigator.cpp
    src/nav/map_sweep_calib.cpp
    src/nav/task_nav_actions.cpp
    src/nav/task_woodcutting.cpp
)

target_include_directories(petit_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if (MSVC)
    target_compile_options(petit_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(petit_core PRIVATE -Wall -Wextra -Wpedantic)
    if (CMAKE_BUILD_TYPE STREQUAL "Release")
        target_compile_options(petit_core PRIVATE -O2 -ffunction-sections -fdata-sections)
    endif()
endif()

# Android NDK 原生自带 libz 与 libdl；宿主机若检测到 zlib 则优先使用，否则启用内置 DEFLATE 解压。
if (ANDROID)
    target_compile_definitions(petit_core PRIVATE PETIT_HAS_ZLIB=1)
    target_link_libraries(petit_core PUBLIC z dl)
else()
    find_package(ZLIB QUIET)
    if (ZLIB_FOUND)
        target_compile_definitions(petit_core PRIVATE PETIT_HAS_ZLIB=1)
        target_link_libraries(petit_core PUBLIC ZLIB::ZLIB)
    endif()
endif()

if (PETIT_BUILD_AGENT_BIN)
    if (NOT MAA_SDK_INCLUDE_DIR OR NOT EXISTS "${MAA_SDK_INCLUDE_DIR}/MaaAgentServer/MaaAgentServerAPI.h")
        message(FATAL_ERROR "MAA_SDK_INCLUDE_DIR must point to MaaFramework v5.16.x include/ directory")
    endif()
    find_library(MAA_AGENT_SERVER_LIB
        NAMES MaaAgentServer
        PATHS "${MAA_SDK_LIB_DIR}"
        NO_DEFAULT_PATH
        NO_CMAKE_FIND_ROOT_PATH
    )
    if (NOT MAA_AGENT_SERVER_LIB)
        message(FATAL_ERROR "Cannot find libMaaAgentServer.so in MAA_SDK_LIB_DIR='${MAA_SDK_LIB_DIR}'")
    endif()

    # MaaFwApp nativeLibs 约定：单文件可执行 ELF 命名为 libpetit_agent.so，由 libagentexec.so execv 启动。
    # 仅链接 libMaaAgentServer.so（内部已导出全部 MaaContext/MaaController/MaaBuffer RPC stub），
    # 严禁同时链接 libMaaFramework.so 以免符号冲突。
    add_executable(petit_agent src/maa_agent_main.cpp)
    set_target_properties(petit_agent PROPERTIES
        OUTPUT_NAME "libpetit_agent"
        PREFIX ""
        SUFFIX ".so"
        POSITION_INDEPENDENT_CODE ON
    )
    target_include_directories(petit_agent PRIVATE "${MAA_SDK_INCLUDE_DIR}")
    target_link_libraries(petit_agent PRIVATE petit_core "${MAA_AGENT_SERVER_LIB}")
    if (NOT MSVC)
        target_compile_options(petit_agent PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if (ANDROID)
        target_link_libraries(petit_agent PRIVATE log)
        # Android 15+ 要求 ELF LOAD 段满足 16KB 页对齐；$ORIGIN 便于从 nativeLibraryDir 解析同目录 .so。
        target_link_options(petit_agent PRIVATE
            -Wl,-z,max-page-size=16384
            -Wl,-rpath,$ORIGIN
            -Wl,--gc-sections
        )
        if (CMAKE_BUILD_TYPE STREQUAL "Release")
            target_link_options(petit_agent PRIVATE -Wl,--strip-all)
        endif()
    endif()
endif()

if (PETIT_BUILD_TESTS)
    enable_testing()
    add_executable(petit_agent_tests
        tests/test_core.cpp
        tests/test_vision.cpp
        tests/test_tasks.cpp
        tests/test_v2_vision.cpp
        tests/test_v2_tasks.cpp
        tests/test_probe.cpp
        tests/test_v3_vision.cpp
        tests/test_v3_nav.cpp
        tests/test_v4_nav_migration.cpp
        tests/test_v5_multiclass_nn.cpp
        tests/test_v6_nav_upgrade.cpp
        tests/test_v6_nav_pose_session.cpp
        tests/test_v6_coastal_social.cpp
    )
    target_link_libraries(petit_agent_tests PRIVATE petit_core)
    target_include_directories(petit_agent_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    get_filename_component(PETIT_REPO_RESOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../resource/resource" ABSOLUTE)
    target_compile_definitions(petit_agent_tests PRIVATE PETIT_REPO_RESOURCE_DIR="${PETIT_REPO_RESOURCE_DIR}")
    if (NOT MSVC)
        target_compile_options(petit_agent_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if (MINGW)
        # 避免宿主机 PATH 中其他软件携带的旧版 libstdc++-6.dll 导致 STATUS_ENTRYPOINT_NOT_FOUND (0xc0000139)。
        target_link_options(petit_agent_tests PRIVATE -static-libgcc -static-libstdc++ -static)
    endif()
    add_test(NAME petit_agent_tests COMMAND petit_agent_tests)

    # 宿主机离线探针 CLI 包装，便于直接以 `--probe` 命令行实测 PNG 样本（不链接 MaaAgentServer）。
    add_executable(petit_probe tests/probe_main.cpp)
    target_link_libraries(petit_probe PRIVATE petit_core)
    if (NOT MSVC)
        target_compile_options(petit_probe PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if (MINGW)
        target_link_options(petit_probe PRIVATE -static-libgcc -static-libstdc++ -static)
    endif()
endif()
