#
# UPX "CMake" build file; see https://upx.github.io/
# Copyright (C) Markus Franz Xaver Johannes Oberhumer
#

function(upx_pe_exact_roundtrip name input extension runner options)

set(fo "--force-overwrite")
set(packed "${CMAKE_CURRENT_BINARY_DIR}/XTesting/$<CONFIG>/upx-test-pe-${name}-packed.${extension}")
set(unpacked "${CMAKE_CURRENT_BINARY_DIR}/XTesting/$<CONFIG>/upx-test-pe-${name}-unpacked.${extension}")
upx_add_test(upx-pe-exact-pack-${name} upx --exact ${options} "${input}" ${fo} -o "${packed}")
if(NOT "${runner}" STREQUAL "skip")
    if(NOT UPX_CONFIG_DISABLE_RUN_UNPACKED_TEST)
        upx_add_test(upx-pe-${name}-run-original ${runner} "${input}" ${ARGN})
    endif()
    if(NOT UPX_CONFIG_DISABLE_RUN_PACKED_TEST)
        upx_add_test(upx-pe-exact-run-${name} ${runner} "${packed}" ${ARGN})
        upx_test_depends(upx-pe-exact-run-${name} upx-pe-exact-pack-${name})
    endif()
endif()
upx_add_test(upx-pe-exact-unpack-${name} upx -d "${packed}" ${fo} -o "${unpacked}")
upx_add_test(upx-pe-exact-compare-${name} "${CMAKE_COMMAND}" -E compare_files "${input}" "${unpacked}")
upx_add_test(upx-pe-exact-list-${name} upx -l "${packed}")
upx_add_test(upx-pe-exact-fileinfo-${name} upx --fileinfo "${packed}")
upx_add_test(upx-pe-exact-test-${name} upx -t "${packed}")
foreach(action IN ITEMS unpack list fileinfo test)
    upx_test_depends(upx-pe-exact-${action}-${name} upx-pe-exact-pack-${name})
endforeach()
upx_test_depends(upx-pe-exact-compare-${name} upx-pe-exact-unpack-${name})
if(TEST upx-pe-${name}-prepare)
    upx_test_depends(upx-pe-exact-pack-${name} upx-pe-${name}-prepare)
    if(TEST upx-pe-${name}-run-original)
        upx_test_depends(upx-pe-${name}-run-original upx-pe-${name}-prepare)
    endif()
endif()

endfunction()

function(upx_pe_exact_test)

set(emu "")
if(DEFINED CMAKE_CROSSCOMPILING_EMULATOR)
    set(emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
endif()
set(exact_dll "$<TARGET_FILE:upx-test-pe-exact-dll>")
set(fo "--force-overwrite")
set(wd "${CMAKE_CURRENT_BINARY_DIR}/XTesting/$<CONFIG>")
upx_pe_exact_roundtrip(dll "${exact_dll}" dll upx-test-pe-exact-dll-loader "")
if(UPX_TEST_MISA77)
    upx_pe_exact_roundtrip(dll-misa77 "${exact_dll}" dll upx-test-pe-exact-dll-loader --misa77)
    # Check that --misa77 did not fall back to NRV.
    set_tests_properties(upx-pe-exact-fileinfo-dll-misa77 PROPERTIES
                         PASS_REGULAR_EXPRESSION ", method 18,")
    if(NOT UPX_CONFIG_DISABLE_RUN_PACKED_TEST)
        include(CheckCSourceCompiles)
        check_c_source_compiles("
#if !defined(__aarch64__) && !defined(_M_ARM64)
#error not ARM64
#endif
int main(void) { return 0; }" UPX_TEST_PE_ARM64)
        if(UPX_TEST_PE_ARM64)
            set(good "${wd}/upx-test-pe-dll-misa77-packed.dll")
            set(bad "${wd}/upx-test-pe-dll-misa77-failure.dll")
            upx_add_test(upx-pe-dll-misa77-failure-prepare upx-test-pe-exact-fixture
                         "${good}" "${bad}" misa77-failure)
            upx_test_depends(upx-pe-dll-misa77-failure-prepare upx-pe-exact-pack-dll-misa77)
            upx_add_test(upx-pe-dll-misa77-failure-run upx-test-pe-exact-dll-loader
                         "${good}" reject-first "${bad}")
            upx_test_depends(upx-pe-dll-misa77-failure-run upx-pe-dll-misa77-failure-prepare)
        endif()
    endif()
endif()

foreach(name IN ITEMS gap empty zero-gap unordered overlay cet)
    set(mode "${name}")
    set(runner upx-test-pe-exact-dll-loader)
    set(run_args "")
    if(name STREQUAL "empty")
        set(mode empty-imports)
        set(run_args no-tls)
    elseif(name STREQUAL "zero-gap")
        set(runner skip)
    endif()
    set(input "${wd}/upx-test-pe-${name}.dll")
    upx_add_test(upx-pe-${name}-prepare upx-test-pe-exact-fixture "${exact_dll}" "${input}" ${mode})
    upx_pe_exact_roundtrip(${name} "${input}" dll "${runner}" "" ${run_args})
endforeach()

upx_add_test(upx-pe-normal-pack-gap upx --force "${wd}/upx-test-pe-gap.dll" ${fo}
             -o upx-test-pe-gap-normal-packed.dll)
upx_add_test(upx-pe-normal-unpack-gap upx -d upx-test-pe-gap-normal-packed.dll ${fo}
             -o upx-test-pe-gap-normal-unpacked.dll)
upx_test_depends(upx-pe-normal-pack-gap upx-pe-gap-prepare)
upx_test_depends(upx-pe-normal-unpack-gap upx-pe-normal-pack-gap)

upx_add_test(upx-pe-normal-pack-stripped upx --force --strip-relocs=1 "$<TARGET_FILE:upx>" ${fo}
             -o upx-test-pe-stripped-packed.exe)
upx_add_test(upx-pe-normal-unpack-stripped upx -d upx-test-pe-stripped-packed.exe ${fo}
             -o upx-test-pe-stripped-unpacked.exe)
upx_test_depends(upx-pe-normal-unpack-stripped upx-pe-normal-pack-stripped)

upx_add_test(upx-pe-exact-reject-strip-relocs upx --exact --strip-relocs=1 "${exact_dll}" ${fo}
             -o "${wd}/upx-test-pe-strip-relocs-rejected.dll")
set_tests_properties(upx-pe-exact-reject-strip-relocs PROPERTIES
                     PASS_REGULAR_EXPRESSION "cannot use both '--exact' and '--strip-relocs'")

set(guard_exe "${wd}/upx-test-pe-guard-cf.exe")
upx_add_test(upx-pe-guard-cf-prepare upx-test-pe-exact-fixture
             "$<TARGET_FILE:upx>" "${guard_exe}" guard-cf)
upx_pe_exact_roundtrip(guard-cf "${guard_exe}" exe "${emu}" --force --version-short)
upx_add_test(upx-pe-exact-reject-guard-cf upx --exact "${guard_exe}" ${fo}
             -o "${wd}/upx-test-pe-guard-cf-rejected.exe")
set_tests_properties(upx-pe-exact-reject-guard-cf PROPERTIES
                     PASS_REGULAR_EXPRESSION "GUARD_CF enabled PE files are not supported")
upx_test_depends(upx-pe-exact-reject-guard-cf upx-pe-guard-cf-prepare)

set(tail_dll "${wd}/upx-test-pe-raw-tail.dll")
upx_add_test(upx-pe-raw-tail-prepare upx-test-pe-exact-fixture "${exact_dll}" "${tail_dll}" raw-tail)
upx_add_test(upx-pe-exact-reject-raw-tail upx --exact -3 "${tail_dll}" ${fo}
             -o "${wd}/upx-test-pe-raw-tail-packed.dll")
set_tests_properties(upx-pe-exact-reject-raw-tail PROPERTIES
                     PASS_REGULAR_EXPRESSION "option '--exact' does not work with this file")
upx_test_depends(upx-pe-exact-reject-raw-tail upx-pe-raw-tail-prepare)

set(no_sections "${wd}/upx-test-pe-no-sections.dll")
upx_add_test(upx-pe-no-sections-prepare upx-test-pe-exact-fixture
             "${exact_dll}" "${no_sections}" zero-sections)
upx_add_test(upx-pe-exact-reject-no-sections upx --exact "${no_sections}" ${fo}
             -o "${wd}/upx-test-pe-no-sections-packed.dll")
set_tests_properties(upx-pe-exact-reject-no-sections PROPERTIES
                     PASS_REGULAR_EXPRESSION "No section was found")
upx_test_depends(upx-pe-exact-reject-no-sections upx-pe-no-sections-prepare)

set(wrapping "${wd}/upx-test-pe-wrapping-rva.dll")
upx_add_test(upx-pe-wrapping-prepare upx-test-pe-exact-fixture
             "${exact_dll}" "${wrapping}" wrap-rva)
upx_add_test(upx-pe-exact-reject-wrapping-rva upx --exact "${wrapping}" ${fo}
             -o "${wd}/upx-test-pe-wrapping-rva-packed.dll")
set_tests_properties(upx-pe-exact-reject-wrapping-rva PROPERTIES
                     PASS_REGULAR_EXPRESSION "section size problem")
upx_test_depends(upx-pe-exact-reject-wrapping-rva upx-pe-wrapping-prepare)

set(wince "${wd}/upx-test-pe-wince.dll")
upx_add_test(upx-pe-wince-prepare upx-test-pe-exact-fixture "${exact_dll}" "${wince}" wince)
upx_add_test(upx-pe-exact-reject-wince upx --exact "${wince}" ${fo}
             -o "${wd}/upx-test-pe-wince-packed.dll")
set_tests_properties(upx-pe-exact-reject-wince PROPERTIES
                     PASS_REGULAR_EXPRESSION "option '--exact' does not work with this file")
upx_test_depends(upx-pe-exact-reject-wince upx-pe-wince-prepare)

set(tls_exe "${wd}/upx-test-pe-tls-nonzero.exe")
upx_add_test(upx-pe-exe-tls-prepare upx-test-pe-exact-fixture
             "$<TARGET_FILE:upx-test-pe-exact-tls-exe>" "${tls_exe}" tls-index)
upx_pe_exact_roundtrip(exe-tls "${tls_exe}" exe "${emu}" "")

endfunction()

# vim:set ft=cmake ts=4 sw=4 tw=0 et:
