# SPDX-License-Identifier: MIT
# PocketXP Graphical Dual-Screen Launcher & Direct-Boot Handoff library (host + 3DS).

set(_pxp_launcher_root "${CMAKE_CURRENT_LIST_DIR}/..")

add_library(pocketxp_launcher STATIC
    "${_pxp_launcher_root}/runtime/src/launcher/boot_handoff.cpp"
    "${_pxp_launcher_root}/runtime/src/launcher/game_library.cpp"
    "${_pxp_launcher_root}/runtime/src/launcher/launcher_ui.cpp"
)

target_include_directories(pocketxp_launcher
    PUBLIC
        "${_pxp_launcher_root}/runtime/include"
    PRIVATE
        "${_pxp_launcher_root}/runtime/src/rgss"
)

target_link_libraries(pocketxp_launcher
    PUBLIC
        pocketxp_core
        pocketxp_vfs
        pocketxp_graphics
        pocketxp_audio_input
)

if(COMMAND pocketxp_set_warnings)
    pocketxp_set_warnings(pocketxp_launcher)
endif()

if(NOT POCKETXP_TARGET STREQUAL "3ds" AND BUILD_TESTING)
    add_executable(pocketxp_launcher_test
        "${_pxp_launcher_root}/tests/unit/test_launcher.cpp"
    )
    target_include_directories(pocketxp_launcher_test PRIVATE
        "${_pxp_launcher_root}/runtime/src/vfs"
    )
    target_link_libraries(pocketxp_launcher_test PRIVATE
        pocketxp_launcher
        pxp_pack_core
        pocketxp_core
        pocketxp_vfs
        pocketxp_graphics
        pocketxp_audio_input
    )
    if(COMMAND pocketxp_set_warnings)
        pocketxp_set_warnings(pocketxp_launcher_test)
    endif()
    add_test(NAME pocketxp_launcher COMMAND pocketxp_launcher_test)
endif()
