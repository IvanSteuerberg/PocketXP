# SPDX-License-Identifier: MIT
# PocketXP M5 PC asset optimizer & .pxp v1 packer build fragment.
# Include from root CMakeLists.txt on host builds, or via tools/pxp-pack/CMakeLists.txt.

if(NOT (DEFINED POCKETXP_TARGET AND POCKETXP_TARGET STREQUAL "3ds"))
    set(_pxp_pack_root "${CMAKE_CURRENT_LIST_DIR}/..")

    find_package(PNG REQUIRED)
    find_package(ZLIB REQUIRED)
    find_package(Threads REQUIRED)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PXP_VORBISFILE QUIET vorbisfile vorbis ogg)
    endif()

    set(_pxp_pack_sources
        "${_pxp_pack_root}/tools/pxp-pack/src/lz4_codec.cpp"
        "${_pxp_pack_root}/tools/pxp-pack/src/image_io.cpp"
        "${_pxp_pack_root}/tools/pxp-pack/src/tex_packer.cpp"
        "${_pxp_pack_root}/tools/pxp-pack/src/audio_packer.cpp"
        "${_pxp_pack_root}/tools/pxp-pack/src/rgssad_reader.cpp"
        "${_pxp_pack_root}/tools/pxp-pack/src/ruby18_patcher.cpp"
        "${_pxp_pack_root}/tools/pxp-pack/src/pxp_writer.cpp"
        "${_pxp_pack_root}/runtime/src/audio/wav_decoder.cpp"
        "${_pxp_pack_root}/runtime/src/audio/ogg_decoder.cpp"
        "${_pxp_pack_root}/runtime/src/audio/adpcm_stream.cpp"
    )

    add_library(pxp_pack_core STATIC ${_pxp_pack_sources})
    target_include_directories(pxp_pack_core
        PUBLIC
            "${_pxp_pack_root}/tools/pxp-pack/src"
            "${_pxp_pack_root}/runtime/include"
    )
    target_link_libraries(pxp_pack_core
        PUBLIC
            PNG::PNG
            ZLIB::ZLIB
            Threads::Threads
    )
    if(PXP_VORBISFILE_FOUND)
        target_compile_definitions(pxp_pack_core PRIVATE PXP_HAVE_VORBISFILE=1)
        target_include_directories(pxp_pack_core PRIVATE ${PXP_VORBISFILE_INCLUDE_DIRS})
        target_link_libraries(pxp_pack_core PRIVATE ${PXP_VORBISFILE_LIBRARIES})
    endif()
    if(COMMAND pocketxp_set_warnings)
        pocketxp_set_warnings(pxp_pack_core)
    else()
        target_compile_options(pxp_pack_core PRIVATE -Wall -Wextra -Werror)
    endif()

    add_executable(pxp-pack "${_pxp_pack_root}/tools/pxp-pack/src/main.cpp")
    target_link_libraries(pxp-pack PRIVATE pxp_pack_core)
    if(COMMAND pocketxp_set_warnings)
        pocketxp_set_warnings(pxp-pack)
    else()
        target_compile_options(pxp-pack PRIVATE -Wall -Wextra -Werror)
    endif()

    if(BUILD_TESTING)
        add_executable(pxp_pack_test "${_pxp_pack_root}/tools/pxp-pack/tests/test_pxp_pack.cpp")
        target_link_libraries(pxp_pack_test PRIVATE pxp_pack_core PNG::PNG ZLIB::ZLIB)
        if(COMMAND pocketxp_set_warnings)
            pocketxp_set_warnings(pxp_pack_test)
        else()
            target_compile_options(pxp_pack_test PRIVATE -Wall -Wextra -Werror)
        endif()
        target_compile_definitions(pxp_pack_test PRIVATE PXP_PACK_BIN_PATH="$<TARGET_FILE:pxp-pack>")
        add_test(NAME pocketxp_pxp_pack COMMAND pxp_pack_test)
    endif()
endif()
