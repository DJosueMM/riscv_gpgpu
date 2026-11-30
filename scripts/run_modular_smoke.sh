#!/usr/bin/env bash
# Run via bash; no board access, sudo, IP export or bitstream build.
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:---native}"
if [[ $# -gt 1 ]]; then
    echo "Usage: bash scripts/run_modular_smoke.sh [--native|--rtl|--all]" >&2
    exit 2
fi
case "$MODE" in
    --native|--rtl|--all) ;;
    --help|-h)
        echo "Usage: bash scripts/run_modular_smoke.sh [--native|--rtl|--all]"
        exit 0 ;;
    *) echo "Unknown mode: $MODE" >&2; exit 2 ;;
esac
cd "$ROOT"
mkdir -p build/modular_smoke/logs
python3 scripts/generate_modular_csr.py --check
# Host compiler/Python must not inherit Vivado's incompatible runtime libraries.
host_python() {
    env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I "$@"
}
host_python -m unittest discover -s tests -p 'test_build_modular_sentinel.py' \
    > build/modular_smoke/logs/sentinel_unit.log 2>&1 || {
        cat build/modular_smoke/logs/sentinel_unit.log; exit 1;
    }
host_python -m unittest discover -s tests -p 'test_modular_rtl_manifest.py' \
    > build/modular_smoke/logs/manifest_unit.log 2>&1 || {
        cat build/modular_smoke/logs/manifest_unit.log; exit 1;
    }
echo "PASS: compiler artifact and RTL manifest Python suites"
host_python -m unittest discover -s tests -p 'test_check_modular_board_contract.py' \
    > build/modular_smoke/logs/board_contract_unit.log 2>&1 || {
        cat build/modular_smoke/logs/board_contract_unit.log; exit 1;
    }
echo "PASS: offline board-contract Python suite (no board access)"
host_python -m unittest discover -s tests -p 'test_package_modular_kv260.py' \
    > build/modular_smoke/logs/package_unit.log 2>&1 || {
        cat build/modular_smoke/logs/package_unit.log; exit 1;
    }
echo "PASS: package-validation Python suite (fixture files only)"
# Native runtime/HLS integration consumes the same compiled images as RTL.
host_python scripts/build_modular_sentinel.py
host_python scripts/build_modular_sentinel.py --check
host_python scripts/build_modular_sentinel.py \
    --output-dir build/modular_sentinel_ddr --data-base 0x60000000
host_python scripts/build_modular_sentinel.py \
    --output-dir build/modular_sentinel_ddr --data-base 0x60000000 --check
if [[ "$MODE" != --native || -z "${XILINX_HLS_INCLUDE:-}" ]]; then
    # Source in this same shell: tool PATH is not assumed to persist.
    # setup-env probes optional missing install roots with find pipelines.
    set +o pipefail
    source scripts/setup-env.sh > build/modular_smoke/logs/environment.log 2>&1
fi
set -o pipefail
if [[ "$MODE" != --rtl ]]; then
    HLS_INCLUDE="${XILINX_HLS_INCLUDE:-${XILINX_VITIS:-}/include}"
    if [[ ! -f "$HLS_INCLUDE/ap_int.h" ]]; then
        echo "Set XILINX_HLS_INCLUDE to the Vitis directory containing ap_int.h" >&2
        exit 1
    fi
    cmake -S . -B build-hls-csim -DBUILD_TESTS=ON \
        -DBUILD_SYSTEMC_MODELS=OFF -DBUILD_SYSTEMC_INTEGRATION=OFF \
        -DBUILD_BENCHMARKS=OFF -DXILINX_HLS_INCLUDE="$HLS_INCLUDE" \
        > build/modular_smoke/logs/configure.log 2>&1
    cmake --build build-hls-csim --parallel 4 --target \
        test_modular_stage_smoke test_modular_arbiter_smoke \
        test_modular_lsu_smoke \
        test_modular_core_smoke test_modular_csr_smoke \
        test_modular_multi_core_smoke \
        test_modular_router_smoke test_modular_system_smoke \
        test_modular_runtime test_modular_runtime_system \
        test_modular_linux_transport \
        modular_csr_probe \
        modular_board_sentinel test_modular_board_sentinel \
        modular_board_relaunch test_modular_board_relaunch \
        modular_board_multi_cu test_modular_board_multi_cu \
        test_mem_arbiter test_cu_dispatch_unit test_barrier_arbiter \
        > build/modular_smoke/logs/build.log 2>&1
    ctest --test-dir build-hls-csim --output-on-failure --timeout 120 \
        -R '^(modular_(stage|arbiter|lsu|core|csr|router|system|multi_core)_smoke|modular_board_(sentinel|relaunch|multi_cu)_tests|modular_csr_probe_tests|modular_linux_transport_tests|modular_runtime_(tests|system_(local|ddr)|artifact_(local|ddr)_check)|mem_arbiter_tests|cu_dispatch_unit_tests|barrier_arbiter_tests)$' \
        | tee build/modular_smoke/logs/native.log
fi
if [[ "$MODE" != --native ]]; then
    command -v vitis-run >/dev/null || { echo "vitis-run is required" >&2; exit 1; }
    # Remove old provenance before regeneration: an interrupted build must not
    # leave a usable success snapshot from the previous HLS run.
    rm -f build/modular_smoke/system/rtl_manifest.json
    # Fail rather than wait forever if generated RTL fails to return ap_done.
    timeout --kill-after=10s "${MODULAR_SMOKE_TIMEOUT:-1800}s" \
        vitis-run --mode hls --tcl tests/hls/modular/run_smoke.tcl \
        > build/modular_smoke/logs/xsim.log 2>&1 || {
            result=$?
            tail -60 build/modular_smoke/logs/xsim.log
            exit "$result"
        }
    grep -E 'PASS:? modular|C/RTL co-simulation finished' \
        build/modular_smoke/logs/xsim.log
    host_python scripts/modular_rtl_manifest.py --write
    host_python scripts/modular_rtl_manifest.py --check
    for unit in axil tick_adapter system_adapter axi_memory system_axi \
                compiled_sentinel program_store loaded_sentinel \
                host_backend host_sentinel shell_sentinel kv260_sentinel \
                multi_core; do
        log="build/modular_smoke/logs/rtl_${unit}.log"
        timeout --kill-after=10s "${MODULAR_RTL_TIMEOUT:-180}s" \
            vivado -mode batch -nojournal -nolog \
                -source "tests/rtl/run_modular_${unit}.tcl" > "$log" 2>&1 || {
                result=$?
                tail -60 "$log"
                exit "$result"
            }
        case "$unit" in
            axil) marker=MODULAR_AXIL_TCL_PASS ;;
            tick_adapter) marker=MODULAR_TICK_ADAPTER_TCL_PASS ;;
            system_adapter) marker=MODULAR_SYSTEM_ADAPTER_TCL_PASS ;;
            axi_memory) marker=MODULAR_AXI_MEMORY_TCL_PASS ;;
            system_axi) marker=MODULAR_SYSTEM_AXI_TCL_PASS ;;
            compiled_sentinel) marker=MODULAR_COMPILED_SENTINEL_TCL_PASS ;;
            program_store) marker=MODULAR_PROGRAM_STORE_TCL_PASS ;;
            loaded_sentinel) marker=MODULAR_LOADED_SENTINEL_TCL_PASS ;;
            host_backend) marker=MODULAR_HOST_BACKEND_TCL_PASS ;;
            host_sentinel) marker=MODULAR_HOST_SENTINEL_TCL_PASS ;;
            shell_sentinel) marker=MODULAR_SHELL_SENTINEL_TCL_PASS ;;
            kv260_sentinel) marker=MODULAR_KV260_SENTINEL_TCL_PASS ;;
            multi_core) marker=MODULAR_MULTI_CORE_TCL_PASS ;;
        esac
        grep -E "^${marker}(:|[[:space:]]|$)" "$log"
    done
fi