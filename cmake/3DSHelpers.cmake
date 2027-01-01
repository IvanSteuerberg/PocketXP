# SPDX-License-Identifier: MIT
# Helpers for Nintendo 3DS homebrew packaging (.smdh / .3dsx) via devkitPro CMake.

function(pocketxp_add_3ds_package target_name)
    set(options "")
    set(one_value_args NAME DESCRIPTION AUTHOR ICON)
    cmake_parse_arguments(PXP3DS "${options}" "${one_value_args}" "" ${ARGN})

    if(NOT PXP3DS_NAME)
        set(PXP3DS_NAME "PocketXP")
    endif()
    if(NOT PXP3DS_DESCRIPTION)
        set(PXP3DS_DESCRIPTION "Open-Source RGSS1 Runtime")
    endif()
    if(NOT PXP3DS_AUTHOR)
        set(PXP3DS_AUTHOR "PocketXP Contributors")
    endif()

    set(smdh_output "${CMAKE_CURRENT_BINARY_DIR}/${target_name}.smdh")
    set(smdh_args
        OUTPUT "${smdh_output}"
        NAME "${PXP3DS_NAME}"
        DESCRIPTION "${PXP3DS_DESCRIPTION}"
        AUTHOR "${PXP3DS_AUTHOR}"
    )
    if(PXP3DS_ICON)
        list(APPEND smdh_args ICON "${PXP3DS_ICON}")
    endif()

    ctr_generate_smdh(${smdh_args})
    ctr_create_3dsx(${target_name} SMDH "${smdh_output}")
endfunction()
