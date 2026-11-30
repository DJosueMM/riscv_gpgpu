add_library(driver_lib STATIC
    loader.cpp
    fpga_driver.cpp
    fpga_elf_loader.cpp
)
target_include_directories(driver_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
add_library(modular_runtime_lib STATIC modular_runtime.cpp)
target_include_directories(modular_runtime_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(modular_runtime_lib PUBLIC cxx_std_17)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(modular_linux_transport_lib STATIC modular_linux_transport.cpp)
    target_link_libraries(modular_linux_transport_lib PUBLIC modular_runtime_lib)
    add_executable(modular_csr_probe modular_csr_probe.cpp)
    target_link_libraries(modular_csr_probe PRIVATE modular_linux_transport_lib)
    add_library(modular_board_sentinel_lib STATIC modular_board_sentinel_flow.cpp)
    target_link_libraries(modular_board_sentinel_lib PUBLIC modular_runtime_lib)
    add_executable(modular_board_sentinel modular_board_sentinel.cpp)
    target_link_libraries(modular_board_sentinel PRIVATE
        modular_board_sentinel_lib modular_linux_transport_lib)
    add_library(modular_board_relaunch_lib STATIC modular_board_relaunch_flow.cpp)
    target_link_libraries(modular_board_relaunch_lib PUBLIC modular_board_sentinel_lib)
    add_executable(modular_board_relaunch modular_board_relaunch.cpp)
    target_link_libraries(modular_board_relaunch PRIVATE
        modular_board_relaunch_lib modular_linux_transport_lib)
    add_library(modular_board_multi_cu_lib STATIC modular_board_multi_cu_flow.cpp)
    target_link_libraries(modular_board_multi_cu_lib PUBLIC modular_board_sentinel_lib)
    add_executable(modular_board_multi_cu modular_board_multi_cu.cpp)
    target_link_libraries(modular_board_multi_cu PRIVATE
        modular_board_multi_cu_lib modular_linux_transport_lib)
    add_library(modular_cuda_launch_lib STATIC modular_cuda_launch_flow.cpp)
    target_link_libraries(modular_cuda_launch_lib PUBLIC modular_board_sentinel_lib)
    add_executable(modular_cuda_launch modular_cuda_launch.cpp)
    target_link_libraries(modular_cuda_launch PRIVATE
        modular_cuda_launch_lib modular_linux_transport_lib)
    if(BUILD_TESTS)
        add_executable(test_modular_cuda_launch ../../tests/test_modular_cuda_launch.cpp)
        target_link_libraries(test_modular_cuda_launch PRIVATE modular_cuda_launch_lib)
        add_test(NAME modular_cuda_launch_tests COMMAND test_modular_cuda_launch)
        set_tests_properties(modular_cuda_launch_tests PROPERTIES
            TIMEOUT 30 LABELS "modular;runtime;linux;cuda")
        add_executable(test_modular_board_multi_cu ../../tests/test_modular_board_multi_cu.cpp)
        target_link_libraries(test_modular_board_multi_cu PRIVATE modular_board_multi_cu_lib)
        add_test(NAME modular_board_multi_cu_tests COMMAND test_modular_board_multi_cu)
        set_tests_properties(modular_board_multi_cu_tests PROPERTIES
            TIMEOUT 30 LABELS "modular;runtime;linux")
        add_executable(test_modular_board_relaunch ../../tests/test_modular_board_relaunch.cpp)
        target_link_libraries(test_modular_board_relaunch PRIVATE modular_board_relaunch_lib)
        add_test(NAME modular_board_relaunch_tests COMMAND test_modular_board_relaunch)
        set_tests_properties(modular_board_relaunch_tests PROPERTIES
            TIMEOUT 30 LABELS "modular;runtime;linux")
        add_executable(test_modular_board_sentinel ../../tests/test_modular_board_sentinel.cpp)
        target_link_libraries(test_modular_board_sentinel PRIVATE modular_board_sentinel_lib)
        add_test(NAME modular_board_sentinel_tests COMMAND test_modular_board_sentinel)
        set_tests_properties(modular_board_sentinel_tests PROPERTIES
            TIMEOUT 30 LABELS "modular;runtime;linux")
        add_executable(test_modular_linux_transport test_modular_linux_transport.cpp)
        target_link_libraries(test_modular_linux_transport PRIVATE modular_linux_transport_lib)
        add_test(NAME modular_linux_transport_tests COMMAND test_modular_linux_transport)
        set_tests_properties(modular_linux_transport_tests PROPERTIES
            TIMEOUT 30 LABELS "modular;runtime;linux")
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        add_test(NAME modular_csr_probe_tests COMMAND ${CMAKE_COMMAND} -E env
            "MODULAR_CSR_PROBE=$<TARGET_FILE:modular_csr_probe>"
            ${Python3_EXECUTABLE} -I
            ${PROJECT_SOURCE_DIR}/tests/test_modular_csr_probe.py)
        set_tests_properties(modular_csr_probe_tests PROPERTIES
            TIMEOUT 30 LABELS "modular;runtime;linux")
        add_test(NAME cuda_to_rv32_pipeline_tests COMMAND
            ${Python3_EXECUTABLE} -I
            ${PROJECT_SOURCE_DIR}/tests/test_compile_cuda_to_rv32.py)
        set_tests_properties(cuda_to_rv32_pipeline_tests PROPERTIES
            TIMEOUT 60 LABELS "modular;compiler;cuda")
    endif()
endif()
if(BUILD_TESTS)
    add_executable(test_modular_runtime test_modular_runtime.cpp)
    target_link_libraries(test_modular_runtime PRIVATE modular_runtime_lib)
    add_test(NAME modular_runtime_tests COMMAND test_modular_runtime)
    set_tests_properties(modular_runtime_tests PROPERTIES
        TIMEOUT 30 LABELS "modular;runtime")
endif()
if(FPGA_TARGET)
    target_compile_definitions(driver_lib PUBLIC FPGA_TARGET)
endif()

# ── PTX→RISC-V transpiler library ─────────────────────────────────────────────
add_library(ptx_transpiler_lib STATIC
    ptx_transpiler/ptx_parser.cpp
    ptx_transpiler/rv_emitter.cpp
    ptx_transpiler/ptx_transpiler.cpp
)
target_include_directories(ptx_transpiler_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ptx_transpiler
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_features(ptx_transpiler_lib PUBLIC cxx_std_17)

if(BUILD_TESTS AND GTest_FOUND)
    add_executable(test_driver_api test_driver_api.cpp)
    target_link_libraries(test_driver_api PRIVATE GTest::GTest GTest::Main driver_lib)
    add_test(NAME driver_api_tests COMMAND test_driver_api)
elseif(BUILD_TESTS)
    message(WARNING "GTest not found. Skipping driver API tests.")
endif()
