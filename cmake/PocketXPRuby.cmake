# SPDX-License-Identifier: MIT
# CRuby 3.1 + RGSS1/mkxp-z C-API bindings build fragment (host + Nintendo 3DS).

set(_pxp_ruby_root "${CMAKE_CURRENT_LIST_DIR}/..")

if(POCKETXP_TARGET STREQUAL "3ds")
    set(POCKETXP_ENABLE_3DS_RUBY "AUTO" CACHE STRING
        "Enable embedded CRuby 3.1.6 on Nintendo 3DS (AUTO, ON, or OFF)")
    set_property(CACHE POCKETXP_ENABLE_3DS_RUBY PROPERTY STRINGS AUTO ON OFF)

    set(POCKETXP_3DS_RUBY_DIR "${_pxp_ruby_root}/third_party/install-3ds/ruby"
        CACHE PATH "Path to prebuilt CRuby 3.1.6 static install for Nintendo 3DS")

    set(_pxp_ruby_lib "${POCKETXP_3DS_RUBY_DIR}/lib/libruby-static.a")
    set(_pxp_ruby_spec "${POCKETXP_3DS_RUBY_DIR}/ruby-3ds-libs.txt")

    if(POCKETXP_ENABLE_3DS_RUBY STREQUAL "OFF")
        set(POCKETXP_HAS_RUBY 0)
    elseif(POCKETXP_ENABLE_3DS_RUBY STREQUAL "ON")
        if(NOT EXISTS "${_pxp_ruby_lib}")
            message(FATAL_ERROR
                "POCKETXP_ENABLE_3DS_RUBY=ON but '${_pxp_ruby_lib}' does not exist.")
        endif()
        set(POCKETXP_HAS_RUBY 1)
    elseif(POCKETXP_ENABLE_3DS_RUBY STREQUAL "AUTO")
        if(EXISTS "${_pxp_ruby_lib}" AND EXISTS "${_pxp_ruby_spec}")
            set(POCKETXP_HAS_RUBY 1)
        else()
            set(POCKETXP_HAS_RUBY 0)
            message(STATUS "PocketXP: prebuilt 3DS CRuby not found at ${POCKETXP_3DS_RUBY_DIR}; building with POCKETXP_HAS_RUBY=0")
        endif()
    else()
        message(FATAL_ERROR
            "Invalid POCKETXP_ENABLE_3DS_RUBY='${POCKETXP_ENABLE_3DS_RUBY}'. Expected AUTO, ON, or OFF.")
    endif()
else()
    set(POCKETXP_HAS_RUBY 1)
endif()

# Embed sprite2d.shbin on 3DS so GraphicsCitro3DBackend always has its PICA200 vertex shader.
if(POCKETXP_TARGET STREQUAL "3ds")
    set(POCKETXP_SPRITE2D_EMBED_C "${CMAKE_CURRENT_BINARY_DIR}/sprite2d_embedded.c")
    set(POCKETXP_SPRITE2D_EMBED_H "${CMAKE_CURRENT_BINARY_DIR}/sprite2d_embedded.h")
    add_custom_command(
        OUTPUT "${POCKETXP_SPRITE2D_EMBED_C}" "${POCKETXP_SPRITE2D_EMBED_H}"
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/sprite2d.shbin"
            "-DOUTPUT_C=${POCKETXP_SPRITE2D_EMBED_C}"
            "-DOUTPUT_H=${POCKETXP_SPRITE2D_EMBED_H}"
            "-DSYMBOL=kSprite2dShbin"
            -P "${CMAKE_CURRENT_LIST_DIR}/EmbedBinary.cmake"
        DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/sprite2d.shbin" pocketxp_shaders
                "${CMAKE_CURRENT_LIST_DIR}/EmbedBinary.cmake"
        COMMENT "Embedding compiled PICA200 vertex shader sprite2d.shbin"
        VERBATIM
    )
    add_library(pocketxp_embedded_shaders STATIC "${POCKETXP_SPRITE2D_EMBED_C}")
    target_include_directories(pocketxp_embedded_shaders PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
    add_dependencies(pocketxp_embedded_shaders pocketxp_shaders)
endif()

if(POCKETXP_HAS_RUBY)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(POCKETXP_RUBY_PNG REQUIRED libpng)

    set(_pxp_ruby_sources
        "${_pxp_ruby_root}/runtime/src/ruby/ruby_vm.cpp"
        "${_pxp_ruby_root}/runtime/src/ruby/bindings_values.cpp"
        "${_pxp_ruby_root}/runtime/src/ruby/bindings_bitmap.cpp"
        "${_pxp_ruby_root}/runtime/src/ruby/bindings_scene.cpp"
        "${_pxp_ruby_root}/runtime/src/ruby/bindings_modules.cpp"
        "${_pxp_ruby_root}/runtime/src/ruby/engine.cpp"
    )

    if(POCKETXP_TARGET STREQUAL "3ds")
        list(APPEND _pxp_ruby_sources "${_pxp_ruby_root}/runtime/platform/3ds/posix_shims.c")
    endif()

    add_library(pocketxp_ruby STATIC ${_pxp_ruby_sources})
    target_compile_definitions(pocketxp_ruby PUBLIC POCKETXP_HAS_RUBY=1)
    target_include_directories(pocketxp_ruby
        PUBLIC
            "${_pxp_ruby_root}/runtime/include"
            "${_pxp_ruby_root}/runtime/platform"
        PRIVATE
            "${_pxp_ruby_root}/runtime/src/ruby"
            ${POCKETXP_RUBY_PNG_INCLUDE_DIRS}
    )
    target_link_directories(pocketxp_ruby PRIVATE ${POCKETXP_RUBY_PNG_LIBRARY_DIRS})
    target_link_libraries(pocketxp_ruby
        PUBLIC
            pocketxp_core
            pocketxp_vfs
            pocketxp_graphics
            pocketxp_audio_input
            pocketxp_compat
        PRIVATE
            ${POCKETXP_RUBY_PNG_LIBRARIES}
    )
    if(COMMAND pocketxp_set_warnings)
        pocketxp_set_warnings(pocketxp_ruby)
    endif()

    if(POCKETXP_TARGET STREQUAL "3ds")
        target_include_directories(pocketxp_ruby PRIVATE
            "${POCKETXP_3DS_RUBY_DIR}/include/ruby-3.1.0"
            "${POCKETXP_3DS_RUBY_DIR}/include/ruby-3.1.0/arm-eabi"
            "${_pxp_ruby_root}/runtime/platform/3ds"
        )

        # Parse ruby-3ds-libs.txt directly so static extension archives stay synchronized.
        file(STRINGS "${_pxp_ruby_spec}" _pxp_ruby_raw_lines)
        set(_pxp_ruby_link_items "")
        foreach(_line IN LISTS _pxp_ruby_raw_lines)
            string(STRIP "${_line}" _trimmed)
            if(_trimmed STREQUAL "" OR _trimmed MATCHES "^#")
                continue()
            endif()
            string(REPLACE "\${RUBY_INSTALL_DIR}" "${POCKETXP_3DS_RUBY_DIR}" _resolved "${_trimmed}")
            list(APPEND _pxp_ruby_link_items "${_resolved}")
        endforeach()
        target_link_libraries(pocketxp_ruby PUBLIC ${_pxp_ruby_link_items})
        message(STATUS "PocketXP: 3DS CRuby 3.1.6 enabled from ${POCKETXP_3DS_RUBY_DIR}")
    else()
        pkg_check_modules(POCKETXP_HOST_RUBY ruby-3.1)
        if(POCKETXP_HOST_RUBY_FOUND)
            target_include_directories(pocketxp_ruby PRIVATE ${POCKETXP_HOST_RUBY_INCLUDE_DIRS})
            target_link_directories(pocketxp_ruby PUBLIC ${POCKETXP_HOST_RUBY_LIBRARY_DIRS})
            target_link_libraries(pocketxp_ruby PUBLIC ${POCKETXP_HOST_RUBY_LIBRARIES})
        else()
            find_program(POCKETXP_RUBY_EXE ruby REQUIRED)
            execute_process(
                COMMAND "${POCKETXP_RUBY_EXE}" -rrbconfig -e
                    "print [RbConfig::CONFIG['rubyhdrdir'], RbConfig::CONFIG['rubyarchhdrdir'], RbConfig::CONFIG['libdir'], RbConfig::CONFIG['RUBY_SO_NAME']].join('|')"
                OUTPUT_VARIABLE _ruby_info
                RESULT_VARIABLE _ruby_rc
            )
            if(NOT _ruby_rc EQUAL 0)
                message(FATAL_ERROR "Could not locate host ruby-3.1 headers/libs.")
            endif()
            string(REPLACE "|" ";" _ruby_parts "${_ruby_info}")
            list(GET _ruby_parts 0 _ruby_hdr)
            list(GET _ruby_parts 1 _ruby_arch_hdr)
            list(GET _ruby_parts 2 _ruby_libdir)
            list(GET _ruby_parts 3 _ruby_libname)
            target_include_directories(pocketxp_ruby PRIVATE "${_ruby_hdr}" "${_ruby_arch_hdr}")
            target_link_directories(pocketxp_ruby PUBLIC "${_ruby_libdir}")
            target_link_libraries(pocketxp_ruby PUBLIC "${_ruby_libname}" m)
        endif()
    endif()
else()
    add_library(pocketxp_ruby INTERFACE)
    target_compile_definitions(pocketxp_ruby INTERFACE POCKETXP_HAS_RUBY=0)
endif()
