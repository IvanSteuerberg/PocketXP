# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)

project(PocketXP
    VERSION 0.1.0
    DESCRIPTION "Open-Source RGSS1 Runtime"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CompilerWarnings)

# Select target platform (defaults to "3ds" when configured with devkitPro's 3DS toolchain)
if(NOT DEFINED POCKETXP_TARGET)
    if(DEFINED NINTENDO_3DS AND NINTENDO_3DS)
        set(_pocketxp_default_target "3ds")
    else()
        set(_pocketxp_default_target "host")
    endif()
    set(POCKETXP_TARGET "${_pocketxp_default_target}" CACHE STRING "Build target platform (host or 3ds)")
else()
    set(POCKETXP_TARGET "${POCKETXP_TARGET}" CACHE STRING "Build target platform (host or 3ds)")
endif()
set_property(CACHE POCKETXP_TARGET PROPERTY STRINGS host 3ds)

if(POCKETXP_TARGET STREQUAL "3ds")
    if(NOT (DEFINED NINTENDO_3DS AND NINTENDO_3DS))
        message(FATAL_ERROR
            "POCKETXP_TARGET=3ds requires -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake")
    endif()
    include(3DSHelpers)
elseif(POCKETXP_TARGET STREQUAL "host")
    if(DEFINED NINTENDO_3DS AND NINTENDO_3DS)
        message(FATAL_ERROR
            "POCKETXP_TARGET=host cannot be used with the Nintendo 3DS toolchain file; pass -DPOCKETXP_TARGET=3ds")
    endif()
else()
    message(FATAL_ERROR "Invalid POCKETXP_TARGET='${POCKETXP_TARGET}'. Expected 'host' or '3ds'.")
endif()

set(_pocketxp_build_type "${CMAKE_BUILD_TYPE}")
if(NOT _pocketxp_build_type)
    set(_pocketxp_build_type "Unspecified")
endif()

add_library(pocketxp_core STATIC
    runtime/src/rgss/table.cpp
    runtime/src/rgss/color.cpp
    runtime/src/rgss/tone.cpp
    runtime/src/rgss/rect.cpp
    runtime/src/rgss/font.cpp
    runtime/src/config/mkxp_config.cpp
    runtime/src/net/release_updater.cpp
)
target_include_directories(pocketxp_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include")
target_compile_definitions(pocketxp_core PUBLIC
    POCKETXP_BUILD_TYPE="${_pocketxp_build_type}"
)
pocketxp_set_warnings(pocketxp_core)

if(POCKETXP_TARGET STREQUAL "3ds")
    target_compile_definitions(pocketxp_core PUBLIC POCKETXP_TARGET_3DS=1)
else()
    target_compile_definitions(pocketxp_core PUBLIC POCKETXP_TARGET_HOST=1)
    include(CTest)
endif()

# Unified subsystem libraries (VFS, Graphics, Audio/Input, Compat, and Host pxp-pack)
include(PocketXPVfs)
include(PocketXPGraphics)
include(PocketXPAudioInput)
include(PocketXPCompat)
include(PocketXPPxpPack)
include(PocketXPLauncher)

add_library(pocketxp_compat STATIC ${POCKETXP_COMPAT_SOURCES})
target_include_directories(pocketxp_compat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include")
target_link_libraries(pocketxp_compat PUBLIC pocketxp_core)
pocketxp_set_warnings(pocketxp_compat)

include(PocketXPRuby)

if(POCKETXP_TARGET STREQUAL "3ds")
    add_executable(pocketxp runtime/src/main_3ds.cpp)
    target_link_libraries(pocketxp PRIVATE
        pocketxp_ruby
        pocketxp_launcher
        pocketxp_embedded_shaders
        pocketxp_core
        pocketxp_vfs
        pocketxp_graphics
        pocketxp_audio_input
        pocketxp_compat
    )
    pocketxp_set_warnings(pocketxp)

    pocketxp_add_3ds_package(pocketxp
        NAME "PocketXP"
        DESCRIPTION "Open-Source RGSS1 Runtime"
        AUTHOR "PocketXP Contributors"
    )

    add_subdirectory(tools/pxp-forwarder)
else()
    add_executable(pocketxp runtime/src/main_host.cpp)
    target_link_libraries(pocketxp PRIVATE
        pocketxp_ruby
        pocketxp_core
        pocketxp_vfs
        pocketxp_graphics
        pocketxp_audio_input
        pocketxp_compat
    )
    pocketxp_set_warnings(pocketxp)

    if(BUILD_TESTING)
        add_executable(pocketxp_smoke_test tests/smoke/test_smoke.cpp)
        target_link_libraries(pocketxp_smoke_test PRIVATE pocketxp_core)
        pocketxp_set_warnings(pocketxp_smoke_test)

        add_executable(pocketxp_rgss_values_test tests/unit/test_rgss_values.cpp)
        target_link_libraries(pocketxp_rgss_values_test PRIVATE pocketxp_core)
        pocketxp_set_warnings(pocketxp_rgss_values_test)

        add_executable(pocketxp_mkxp_config_test tests/unit/test_mkxp_config.cpp)
        target_link_libraries(pocketxp_mkxp_config_test PRIVATE pocketxp_core)
        pocketxp_set_warnings(pocketxp_mkxp_config_test)

        add_executable(pocketxp_frame_timing_test tests/unit/test_frame_timing.cpp)
        target_link_libraries(pocketxp_frame_timing_test PRIVATE pocketxp_core)
        pocketxp_set_warnings(pocketxp_frame_timing_test)

        add_executable(pocketxp_user_config_atomic_save_test tests/unit/test_user_config_and_atomic_save.cpp)
        target_link_libraries(pocketxp_user_config_atomic_save_test PRIVATE pocketxp_core pocketxp_vfs)
        pocketxp_set_warnings(pocketxp_user_config_atomic_save_test)

        add_executable(pocketxp_hud_companion_test tests/unit/test_hud_companion.cpp)
        target_link_libraries(pocketxp_hud_companion_test PRIVATE pocketxp_core)
        pocketxp_set_warnings(pocketxp_hud_companion_test)

        add_executable(pocketxp_release_updater_test tests/unit/test_release_updater.cpp)
        target_link_libraries(pocketxp_release_updater_test PRIVATE pocketxp_core)
        target_compile_definitions(pocketxp_release_updater_test PRIVATE
            POCKETXP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        )
        pocketxp_set_warnings(pocketxp_release_updater_test)

        add_executable(pocketxp_corruption_fuzz_test tests/unit/test_corruption_fuzz.cpp)
        target_include_directories(pocketxp_corruption_fuzz_test PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/runtime/src/vfs"
        )
        target_link_libraries(pocketxp_corruption_fuzz_test PRIVATE
            pocketxp_core
            pocketxp_vfs
            pocketxp_graphics
            pocketxp_audio_input
        )
        pocketxp_set_warnings(pocketxp_corruption_fuzz_test)

        add_executable(pocketxp_compat_test tests/unit/test_compat.cpp)
        target_link_libraries(pocketxp_compat_test PRIVATE pocketxp_compat pocketxp_core)
        pocketxp_set_warnings(pocketxp_compat_test)

        add_executable(pocketxp_ruby_rgss_e2e_test tests/integration/test_ruby_rgss_e2e.cpp)
        target_link_libraries(pocketxp_ruby_rgss_e2e_test PRIVATE
            pocketxp_ruby
            pxp_pack_core
            pocketxp_core
            pocketxp_vfs
            pocketxp_graphics
            pocketxp_audio_input
            pocketxp_compat
        )
        target_compile_definitions(pocketxp_ruby_rgss_e2e_test PRIVATE
            POCKETXP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        )
        pocketxp_set_warnings(pocketxp_ruby_rgss_e2e_test)

        add_test(NAME pocketxp_version_smoke COMMAND pocketxp_smoke_test)
        add_test(NAME pocketxp_host_cli_smoke COMMAND pocketxp --smoke-test)
        add_test(NAME pocketxp_rgss_values COMMAND pocketxp_rgss_values_test)
        add_test(NAME pocketxp_mkxp_config COMMAND pocketxp_mkxp_config_test)
        add_test(NAME pocketxp_frame_timing COMMAND pocketxp_frame_timing_test)
        add_test(NAME pocketxp_user_config_atomic_save COMMAND pocketxp_user_config_atomic_save_test)
        add_test(NAME pocketxp_hud_companion COMMAND pocketxp_hud_companion_test)
        add_test(NAME pocketxp_release_updater COMMAND pocketxp_release_updater_test)
        add_test(NAME pocketxp_corruption_fuzz COMMAND pocketxp_corruption_fuzz_test)
        add_test(NAME pocketxp_compat COMMAND pocketxp_compat_test)
        add_test(NAME pocketxp_ruby_rgss_e2e COMMAND pocketxp_ruby_rgss_e2e_test)

        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(
                NAME pocketxp_pxp_pack_gui
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_SOURCE_DIR}/tools/pxp-pack-gui/test_packer_controller.py
            )
            set_tests_properties(pocketxp_pxp_pack_gui PROPERTIES
                ENVIRONMENT "PXP_PACK_BIN=$<TARGET_FILE:pxp-pack>"
            )
        endif()
    endif()
endif()
