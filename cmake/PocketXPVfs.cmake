# SPDX-License-Identifier: MIT
# PocketXP M1 Virtual File System build fragment.
# Include from root CMakeLists.txt after defining POCKETXP_TARGET and pocketxp_set_warnings().

set(_pxp_vfs_root "${CMAKE_CURRENT_LIST_DIR}/..")

add_library(pocketxp_vfs STATIC
    "${_pxp_vfs_root}/runtime/src/vfs/composite_vfs.cpp"
    "${_pxp_vfs_root}/runtime/src/vfs/loose_dir_vfs.cpp"
    "${_pxp_vfs_root}/runtime/src/vfs/pxp_archive_vfs.cpp"
    "${_pxp_vfs_root}/runtime/src/vfs/rgssad_vfs.cpp"
    "${_pxp_vfs_root}/runtime/src/vfs/save_backup_manager.cpp"
)

target_include_directories(pocketxp_vfs
    PUBLIC
        "${_pxp_vfs_root}/runtime/include"
    PRIVATE
        "${_pxp_vfs_root}/runtime/src/vfs"
)
target_compile_features(pocketxp_vfs PUBLIC cxx_std_17)

if(POCKETXP_TARGET STREQUAL "3ds")
    # __3DS__ is predefined by devkitARM; it selects the tighter archive memory bounds.
    target_link_libraries(pocketxp_vfs PUBLIC ctru)
endif()

if(COMMAND pocketxp_set_warnings)
    pocketxp_set_warnings(pocketxp_vfs)
endif()

if(NOT POCKETXP_TARGET STREQUAL "3ds" AND BUILD_TESTING)
    add_executable(pocketxp_vfs_test
        "${_pxp_vfs_root}/tests/unit/test_vfs.cpp"
    )
    # test_vfs.cpp builds LZ4 fixtures with the private lz4_min.hpp helper.
    target_include_directories(pocketxp_vfs_test PRIVATE "${_pxp_vfs_root}/runtime/src/vfs")
    target_link_libraries(pocketxp_vfs_test PRIVATE pocketxp_vfs)
    if(COMMAND pocketxp_set_warnings)
        pocketxp_set_warnings(pocketxp_vfs_test)
    endif()
    add_test(NAME pocketxp_vfs COMMAND pocketxp_vfs_test)
endif()
