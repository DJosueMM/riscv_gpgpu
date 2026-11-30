# CMakeLists.txt - RTL/FPGA flow smoke test (T020) + FpgaDriver unit tests (T051)
#
# Unlike tests/hls/ (csim against real Vitis HLS headers via plain g++), this
# drives the actual vitis_hls tool in batch mode - real C-synthesis, not a
# functional stand-in for it. Long-running (~1-2 min per kernel per board)
# and skips boards without installed device support, so it's a separate
# opt-in target rather than bundled into the default ctest run.

include(RiscvKernel)

find_program(VITIS_HLS_EXECUTABLE vitis_hls)
# Vitis 2026.1+ unified CLI: standalone vitis_hls no longer ships
if(NOT VITIS_HLS_EXECUTABLE)
    find_program(VITIS_RUN_EXECUTABLE vitis-run)
    if(VITIS_RUN_EXECUTABLE)
        set(VITIS_HLS_EXECUTABLE "${VITIS_RUN_EXECUTABLE}")
        set(VITIS_HLS_CMD "${VITIS_RUN_EXECUTABLE}" --mode hls --tcl)
    endif()
else()
    set(VITIS_HLS_CMD "${VITIS_HLS_EXECUTABLE}" -f)
endif()

if(BUILD_TESTS AND VITIS_HLS_EXECUTABLE)
    add_test(NAME fpga_flow_smoke_test
        COMMAND ${VITIS_HLS_CMD} ${CMAKE_CURRENT_SOURCE_DIR}/test_flow.tcl
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )
    # csynth for both kernels, per installed board - see test_flow.tcl's header.
    set_tests_properties(fpga_flow_smoke_test PROPERTIES
        TIMEOUT 1800
        LABELS "fpga;slow"
    )
else()
    message(STATUS "vitis_hls not found on PATH - skipping fpga_flow_smoke_test. source scripts/setup-env.sh to enable.")
endif()

# ── FpgaDriver + ELF loader unit tests (T051/T052) ───────────────────────────
# Builds on any platform: on x86 it uses file-backed fake windows; on aarch64
# (cross-build with -DFPGA_TARGET=ON) the same binary runs against real hardware.
if(BUILD_TESTS)
    find_package(GTest QUIET)
    if(GTest_FOUND)
        add_executable(test_fpga_driver test_fpga_driver.cpp)
        target_include_directories(test_fpga_driver PRIVATE
            ${CMAKE_SOURCE_DIR}/driver/src
        )
        target_link_libraries(test_fpga_driver PRIVATE
            driver_lib
            GTest::GTest GTest::Main
        )
        if(FPGA_TARGET)
            target_compile_definitions(test_fpga_driver PRIVATE FPGA_TARGET)
        endif()
        add_test(NAME fpga_driver_tests COMMAND test_fpga_driver)
        install(TARGETS test_fpga_driver RUNTIME DESTINATION bin)
    else()
        message(STATUS "GTest not found - skipping test_fpga_driver. Install libgtest-dev to enable.")
    endif()

    # Standalone smoke test -- no GTest, no FpgaDriver, raw POSIX /dev/mem.
    add_executable(fpga_smoke_test fpga_smoke_test.cpp)
    if(FPGA_TARGET)
        target_compile_definitions(fpga_smoke_test PRIVATE FPGA_TARGET)
    endif()
    install(TARGETS fpga_smoke_test RUNTIME DESTINATION bin)

    # FPGA Rodinia benchmark -- no GTest, raw POSIX /dev/mem + ELF loader.
    # Loads RISC-V kernel ELF (built with FPGA_LINK) into DDR and times it.
    add_executable(fpga_rodinia_bench fpga_rodinia_bench.cpp)
    target_compile_options(fpga_rodinia_bench PRIVATE -std=c++17)
    # Static link: board GLIBC (2.35) is older than the cross-compiler's headers.
    target_link_options(fpga_rodinia_bench PRIVATE -static)
    target_link_libraries(fpga_rodinia_bench PRIVATE pthread)
    if(FPGA_TARGET)
        target_compile_definitions(fpga_rodinia_bench PRIVATE FPGA_TARGET)
    endif()
    install(TARGETS fpga_rodinia_bench RUNTIME DESTINATION bin)

    # Minimal physical proof: one global store followed by host readback.
    add_executable(kria_first_kernel_test kria_first_kernel_test.cpp)
    target_compile_options(kria_first_kernel_test PRIVATE -std=c++17)
    target_link_options(kria_first_kernel_test PRIVATE -static)
    if(FPGA_TARGET)
        target_compile_definitions(kria_first_kernel_test PRIVATE FPGA_TARGET)
    endif()
    install(TARGETS kria_first_kernel_test RUNTIME DESTINATION bin)

    add_riscv_kernel(kria_sentinel_ocm
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/kernels/kria_sentinel.cpp"
        ENTRY kria_sentinel
        MARCH rv32imf
        MABI ilp32
        OCM_LINK
    )
    add_riscv_kernel(kria_sentinel_ddr
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/kernels/kria_sentinel.cpp"
        ENTRY kria_sentinel
        MARCH rv32imf
        MABI ilp32
        FPGA_LINK
    )
    # Diagnostic-only: no memory access at all, isolates whether a hang is in
    # the mem_req_out/mem_resp_in round-trip or earlier in dispatch/decode.
    add_riscv_kernel(kria_sentinel_nomem_ddr
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/kernels/kria_sentinel_nomem.cpp"
        ENTRY kria_sentinel_nomem
        MARCH rv32imf
        MABI ilp32
        FPGA_LINK
    )
    # Diagnostic-only: 3 ALU instructions + HALT, still no memory access -
    # isolates whether the decode loop can advance past its FIRST instruction
    # at all (kria_sentinel_nomem only ever dispatches one instruction).
    add_riscv_kernel(kria_sentinel_multi_nomem_ddr
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/kernels/kria_sentinel_multi_nomem.cpp"
        ENTRY kria_sentinel_multi_nomem
        MARCH rv32imf
        MABI ilp32
        FPGA_LINK
    )
    # Diagnostic-only: exact LUI/ADDI/LUI prefix of the real kria_sentinel
    # kernel (builds the same value+address constants) but WITHOUT the SW
    # that follows, then HALT - isolates LUI decode from the SW/memory path.
    add_riscv_kernel(kria_sentinel_lui_nomem_ddr
        SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/kernels/kria_sentinel_lui_nomem.cpp"
        ENTRY kria_sentinel_lui_nomem
        MARCH rv32imf
        MABI ilp32
        FPGA_LINK
    )
endif()
