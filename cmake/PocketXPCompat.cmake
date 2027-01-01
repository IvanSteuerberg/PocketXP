# SPDX-License-Identifier: MIT
# Compatibility module source/header manifest (M4):
#   - Win32API/MiniFFI native shim dispatcher
#   - Lexer-aware Ruby 1.8 -> 3.x rewriter
#   - RGSS1 Ruby preload script and synchronized C++ constant header

if(NOT DEFINED POCKETXP_COMPAT_ROOT)
    get_filename_component(POCKETXP_COMPAT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

set(POCKETXP_COMPAT_SOURCES
    "${POCKETXP_COMPAT_ROOT}/runtime/src/compat/win32_shim.cpp"
    "${POCKETXP_COMPAT_ROOT}/runtime/src/compat/ruby18_rewriter.cpp"
)

set(POCKETXP_COMPAT_HEADERS
    "${POCKETXP_COMPAT_ROOT}/runtime/include/pocketxp/compat/win32_shim.hpp"
    "${POCKETXP_COMPAT_ROOT}/runtime/include/pocketxp/compat/ruby18_rewriter.hpp"
    "${POCKETXP_COMPAT_ROOT}/runtime/include/pocketxp/compat/rgss1_preload.hpp"
)

set(POCKETXP_COMPAT_SCRIPTS
    "${POCKETXP_COMPAT_ROOT}/runtime/scripts/rgss1_preload.rb"
)

# Convenience helper: adds the compat sources/headers to an existing target.
function(pocketxp_add_compat_sources target_name)
    target_sources(${target_name} PRIVATE
        ${POCKETXP_COMPAT_SOURCES}
        ${POCKETXP_COMPAT_HEADERS}
    )
endfunction()
