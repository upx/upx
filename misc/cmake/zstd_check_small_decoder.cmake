#
# UPX "CMake" build file; see https://cmake.org/
# Copyright (C) Markus Franz Xaver Johannes Oberhumer
#
# usage: cmake -DINPUT=file -DAUTO=file -DSMALL=file -P zstd_check_small_decoder.cmake
#
# Checks which zstd decoder "upx --zstd" (AUTO) linked, compared with
# "upx --zstd --small" (SMALL). For a file (INPUT) up to 512 KiB it must be
# the small decoder: the outputs are not byte-identical (--small also picks
# other small stub parts), but the fast decoder adds about 6 KiB, so allow
# at most 2 KiB difference. A larger INPUT (e.g. linked with a static
# C library) must get the fast decoder, so more than 2 KiB difference.
#

file(SIZE "${INPUT}" input_size)
file(SIZE "${AUTO}" auto_size)
file(SIZE "${SMALL}" small_size)
math(EXPR limit "${small_size} + 2048")
set(sizes "${AUTO}: ${auto_size} bytes, ${SMALL}: ${small_size} bytes")
if(input_size GREATER 524288)
    if(NOT auto_size GREATER limit)
        message(FATAL_ERROR "${INPUT}: ${input_size} bytes, more than 512 KiB, but ${sizes}; "
                            "--zstd did not use the fast decoder")
    endif()
    message(STATUS "${INPUT}: ${input_size} bytes; ${sizes}: fast decoder")
else()
    if(auto_size GREATER limit)
        message(FATAL_ERROR "${INPUT}: ${input_size} bytes, but ${sizes}; "
                            "--zstd did not use the small decoder")
    endif()
    message(STATUS "${INPUT}: ${input_size} bytes; ${sizes}: small decoder")
endif()

# vim:set ft=cmake ts=4 sw=4 tw=0 et:
