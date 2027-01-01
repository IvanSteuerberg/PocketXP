# SPDX-License-Identifier: MIT
# Usage: cmake -DINPUT_FILE=<bin> -DOUTPUT_C=<file.c> -DOUTPUT_H=<file.h> -DSYMBOL=<name> -P EmbedBinary.cmake

if(NOT INPUT_FILE OR NOT OUTPUT_C OR NOT OUTPUT_H OR NOT SYMBOL)
    message(FATAL_ERROR "EmbedBinary.cmake requires INPUT_FILE, OUTPUT_C, OUTPUT_H, and SYMBOL")
endif()

file(READ "${INPUT_FILE}" _hex HEX)
string(LENGTH "${_hex}" _hex_len)
math(EXPR _byte_len "${_hex_len} / 2")

string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " _c_bytes "${_hex}")
# Wrap lines roughly every 16 bytes for readability.
string(REGEX REPLACE "((0x[0-9a-f][0-9a-f], ){16})" "\\1\n    " _c_bytes_wrapped "${_c_bytes}")

file(WRITE "${OUTPUT_H}"
"/* SPDX-License-Identifier: MIT */\n"
"/* Auto-generated from ${INPUT_FILE} by EmbedBinary.cmake */\n"
"#pragma once\n"
"#include <stddef.h>\n"
"#include <stdint.h>\n"
"#ifdef __cplusplus\n"
"extern \"C\" {\n"
"#endif\n"
"extern const uint8_t ${SYMBOL}_data[];\n"
"extern const size_t ${SYMBOL}_size;\n"
"#ifdef __cplusplus\n"
"}\n"
"#endif\n"
)

file(WRITE "${OUTPUT_C}"
"/* SPDX-License-Identifier: MIT */\n"
"/* Auto-generated from ${INPUT_FILE} by EmbedBinary.cmake */\n"
"#include <stddef.h>\n"
"#include <stdint.h>\n"
"const uint8_t ${SYMBOL}_data[] __attribute__((aligned(16))) = {\n"
"    ${_c_bytes_wrapped}\n"
"};\n"
"const size_t ${SYMBOL}_size = ${_byte_len}u;\n"
)
