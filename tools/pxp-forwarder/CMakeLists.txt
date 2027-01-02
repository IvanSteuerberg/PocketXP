# SPDX-License-Identifier: MIT
# Minimal CMakeLists for building the PocketXP 3DS Home Menu Forwarder stub (pxp-forwarder.elf).
# Included automatically by root CMakeLists.txt on POCKETXP_TARGET=3ds, or standalone with
# -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake.

cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(PocketXPForwarder VERSION 0.1.0 LANGUAGES C)
    set(CMAKE_C_STANDARD 11)
    set(CMAKE_C_STANDARD_REQUIRED ON)
    set(CMAKE_C_EXTENSIONS OFF)
endif()

set(PXP_FORWARDER_GAME_PATH "sdmc:/3ds/pocketxp/boot.pxp" CACHE STRING
    "Default target game path embedded in pxp-forwarder.elf")
set(PXP_FORWARDER_TITLE "PocketXP Game" CACHE STRING
    "Default display title embedded in pxp-forwarder.elf")

add_executable(pxp-forwarder "${CMAKE_CURRENT_LIST_DIR}/src/main.c")
target_compile_definitions(pxp-forwarder PRIVATE
    PXP_FORWARDER_GAME_PATH="${PXP_FORWARDER_GAME_PATH}"
    PXP_FORWARDER_TITLE="${PXP_FORWARDER_TITLE}"
)
target_link_libraries(pxp-forwarder PRIVATE ctru m)
if(COMMAND pocketxp_set_warnings)
    pocketxp_set_warnings(pxp-forwarder)
else()
    target_compile_options(pxp-forwarder PRIVATE -Wall -Wextra)
endif()
