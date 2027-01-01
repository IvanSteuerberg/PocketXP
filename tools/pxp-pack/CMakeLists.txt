# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)

project(pxp-pack
    VERSION 0.1.0
    DESCRIPTION "PocketXP PC Asset Optimizer and .pxp v1 Packer"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(POCKETXP_TARGET "host" CACHE STRING "Build target platform (host)")
include(CTest)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/PocketXPPxpPack.cmake")
