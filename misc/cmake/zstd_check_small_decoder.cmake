#
# UPX "CMake" build file; see https://cmake.org/
# Copyright (C) Markus Franz Xaver Johannes Oberhumer
#
# usage: cmake -DINPUT=file -DAUTO=file -DSMALL=file -P zstd_check_small_decoder.cmake
#
# Checks that "upx --zstd" (AUTO) linked the small zstd decoder for a file
# (INPUT) up to 512 KiB, like "upx --zstd --small" (SMALL). The outputs are
# not byte-identical (--small also picks other small stub parts), but the
# fast decoder would add about 6 KiB, so allow at most 2 KiB difference.
#

file(SIZE "${INPUT}" input_size)
if(input_size GREATER 524288)
    message(FATAL_ERROR "${INPUT}: ${input_size} bytes, more than 512 KiB, so --zstd "
                        "rightly uses the fast decoder; the test program must be smaller")
endif()

file(SIZE "${AUTO}" auto_size)
file(SIZE "${SMALL}" small_size)
math(EXPR limit "${small_size} + 2048")
if(auto_size GREATER limit)
    message(FATAL_ERROR "${AUTO}: ${auto_size} bytes, but ${SMALL}: ${small_size} bytes; "
                        "--zstd did not use the small decoder")
endif()
message(STATUS "${AUTO}: ${auto_size} bytes, ${SMALL}: ${small_size} bytes: small decoder")

# vim:set ft=cmake ts=4 sw=4 tw=0 et:
