# SPDX-License-Identifier: MIT
# Modular CMake fragment for Milestone 2 Graphics Engine (host + 3DS).
# Included from root CMakeLists.txt during milestone integration without merge conflicts.

find_package(PkgConfig REQUIRED)
pkg_check_modules(POCKETXP_PNG REQUIRED libpng)
pkg_check_modules(POCKETXP_FT REQUIRED freetype2)

set(POCKETXP_GRAPHICS_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/../runtime/src/rgss/image_decode.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../runtime/src/rgss/bitmap.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../runtime/src/rgss/scene.cpp"
)

if(POCKETXP_TARGET STREQUAL "3ds")
    list(APPEND POCKETXP_GRAPHICS_SOURCES
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/platform/3ds/graphics_citro3d.cpp"
    )
else()
    list(APPEND POCKETXP_GRAPHICS_SOURCES
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/platform/host/graphics_headless.cpp"
    )
endif()

add_library(pocketxp_graphics STATIC ${POCKETXP_GRAPHICS_SOURCES})
target_include_directories(pocketxp_graphics
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/include"
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/platform"
    PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/src/rgss"
        ${POCKETXP_PNG_INCLUDE_DIRS}
        ${POCKETXP_FT_INCLUDE_DIRS}
)
target_link_libraries(pocketxp_graphics
    PUBLIC
        pocketxp_core
    PRIVATE
        ${POCKETXP_PNG_LIBRARIES}
        ${POCKETXP_FT_LIBRARIES}
)
target_link_directories(pocketxp_graphics PRIVATE
    ${POCKETXP_PNG_LIBRARY_DIRS}
    ${POCKETXP_FT_LIBRARY_DIRS}
)
if(COMMAND pocketxp_set_warnings)
    pocketxp_set_warnings(pocketxp_graphics)
endif()

if(POCKETXP_TARGET STREQUAL "3ds")
    find_program(PICASSO_EXECUTABLE picasso HINTS /opt/devkitpro/tools/bin REQUIRED)
    set(POCKETXP_SPRITE2D_SRC
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/platform/3ds/shaders/sprite2d.v.pica")
    set(POCKETXP_SPRITE2D_SHBIN "${CMAKE_CURRENT_BINARY_DIR}/sprite2d.shbin")
    set(POCKETXP_SPRITE2D_HEADER "${CMAKE_CURRENT_BINARY_DIR}/sprite2d_shbin.h")

    add_custom_command(
        OUTPUT "${POCKETXP_SPRITE2D_SHBIN}" "${POCKETXP_SPRITE2D_HEADER}"
        COMMAND "${PICASSO_EXECUTABLE}"
            -o "${POCKETXP_SPRITE2D_SHBIN}"
            -h "${POCKETXP_SPRITE2D_HEADER}"
            "${POCKETXP_SPRITE2D_SRC}"
        DEPENDS "${POCKETXP_SPRITE2D_SRC}"
        COMMENT "Assembling PICA200 vertex shader sprite2d.v.pica"
        VERBATIM
    )
    add_custom_target(pocketxp_shaders DEPENDS "${POCKETXP_SPRITE2D_SHBIN}")
    add_dependencies(pocketxp_graphics pocketxp_shaders)
    target_link_libraries(pocketxp_graphics PUBLIC citro3d ctru m z)
endif()

if(NOT POCKETXP_TARGET STREQUAL "3ds" AND BUILD_TESTING)
    add_executable(pocketxp_graphics_test
        "${CMAKE_CURRENT_LIST_DIR}/../tests/unit/test_graphics.cpp"
    )
    target_include_directories(pocketxp_graphics_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runtime/src/rgss"
    )
    target_link_libraries(pocketxp_graphics_test PRIVATE pocketxp_graphics pocketxp_core)
    if(COMMAND pocketxp_set_warnings)
        pocketxp_set_warnings(pocketxp_graphics_test)
    endif()
    add_test(NAME pocketxp_graphics COMMAND pocketxp_graphics_test)
endif()
