# Converts a text file into a C header containing a byte array.
# Usage: cmake -DIN=<file> -DOUT=<header> -P embed.cmake
file(READ ${IN} HEX_CONTENT HEX)
string(LENGTH "${HEX_CONTENT}" HEX_LEN)
math(EXPR BYTE_LEN "${HEX_LEN} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX_CONTENT}")
string(REGEX REPLACE "(0x[0-9a-f][0-9a-f],){16}" "\\0\n" BYTES "${BYTES}")
file(WRITE ${OUT}
"// Generated from ${IN}. Do not edit.\n#pragma once\n#include <stddef.h>\n#include <stdint.h>\n"
"static const uint8_t web_ui_html[] = {\n${BYTES}\n};\n"
"static const size_t web_ui_html_len = ${BYTE_LEN};\n")
