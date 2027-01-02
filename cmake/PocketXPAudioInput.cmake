# SPDX-License-Identifier: MIT
# PocketXP M3 Audio & Input build fragment.
# Include from root CMakeLists.txt after defining POCKETXP_TARGET and pocketxp_set_warnings().

set(_pxp_audio_input_root "${CMAKE_CURRENT_LIST_DIR}/..")

set(_pxp_audio_input_sources
    "${_pxp_audio_input_root}/runtime/src/audio/wav_decoder.cpp"
    "${_pxp_audio_input_root}/runtime/src/audio/ogg_decoder.cpp"
    "${_pxp_audio_input_root}/runtime/src/audio/adpcm_stream.cpp"
    "${_pxp_audio_input_root}/runtime/src/audio/audio_state.cpp"
    "${_pxp_audio_input_root}/runtime/src/input/control_profile.cpp"
    "${_pxp_audio_input_root}/runtime/src/input/input_manager.cpp"
)

if(POCKETXP_TARGET STREQUAL "3ds")
    list(APPEND _pxp_audio_input_sources
        "${_pxp_audio_input_root}/runtime/platform/3ds/audio_ndsp.cpp"
        "${_pxp_audio_input_root}/runtime/platform/3ds/input_3ds.cpp"
    )
else()
    list(APPEND _pxp_audio_input_sources
        "${_pxp_audio_input_root}/runtime/platform/host/audio_headless.cpp"
        "${_pxp_audio_input_root}/runtime/platform/host/input_headless.cpp"
    )
endif()

add_library(pocketxp_audio_input STATIC ${_pxp_audio_input_sources})

target_include_directories(pocketxp_audio_input
    PUBLIC
        "${_pxp_audio_input_root}/runtime/include"
        "${_pxp_audio_input_root}/runtime/platform"
)

if(COMMAND pocketxp_set_warnings)
    pocketxp_set_warnings(pocketxp_audio_input)
endif()

if(POCKETXP_TARGET STREQUAL "3ds")
    target_compile_definitions(pocketxp_audio_input PUBLIC POCKETXP_HAVE_TREMOR=1)
    if(EXISTS "/opt/devkitpro/portlibs/3ds/include")
        target_include_directories(pocketxp_audio_input PRIVATE "/opt/devkitpro/portlibs/3ds/include")
    endif()
    if(EXISTS "/opt/devkitpro/portlibs/3ds/lib")
        target_link_directories(pocketxp_audio_input PUBLIC "/opt/devkitpro/portlibs/3ds/lib")
    endif()
    target_link_libraries(pocketxp_audio_input PUBLIC vorbisidec ogg ctru m)
else()
    if(BUILD_TESTING)
        add_executable(pocketxp_audio_input_test
            "${_pxp_audio_input_root}/tests/unit/test_audio_input.cpp"
        )
        target_link_libraries(pocketxp_audio_input_test PRIVATE pocketxp_audio_input)
        if(COMMAND pocketxp_set_warnings)
            pocketxp_set_warnings(pocketxp_audio_input_test)
        endif()
        add_test(NAME pocketxp_audio_input COMMAND pocketxp_audio_input_test)
    endif()
endif()
