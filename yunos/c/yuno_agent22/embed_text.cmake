#
#   Write a text file as a C array, so that a binary carries it:
#
#       cmake -DIN=<file> -DOUT=<header> -DNAME=<C name> -P embed_text.cmake
#
#   The header holds `static const char <NAME>[]`, the bytes of the file
#   and a final 0, so the array is also the text of the file as a C string.
#   agent22 carries its build-package job this way (build_package_job.sh).
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
if(NOT IN OR NOT OUT OR NOT NAME)
    message(FATAL_ERROR "embed_text.cmake needs -DIN=<file> -DOUT=<header> -DNAME=<C name>")
endif()

file(READ "${IN}" content HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${content}")
#   16 bytes a line (a CMake regex has no {16})
set(byte "0x[0-9a-f][0-9a-f],")
string(REGEX REPLACE "(${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte}${byte})"
    "\\1\n    " bytes "${bytes}")
get_filename_component(source_name "${IN}" NAME)

file(WRITE "${OUT}.tmp"
    "/*\n"
    " *  Made from ${source_name} by embed_text.cmake at build time: do not edit.\n"
    " */\n"
    "static const char ${NAME}[] = {\n"
    "    ${bytes}0x00\n"
    "};\n"
)
configure_file("${OUT}.tmp" "${OUT}" COPYONLY)
file(REMOVE "${OUT}.tmp")
