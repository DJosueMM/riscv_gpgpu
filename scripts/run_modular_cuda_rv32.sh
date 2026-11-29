#!/usr/bin/env bash
# Standalone native core-only test; no CMake, synthesis, runtime or board access.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
OUT="$ROOT/build/modular_cuda_rv32"
HLS_INCLUDE="${XILINX_HLS_INCLUDE:-/mnt/vivado/2026.1/Vitis/include}"
if [[ ! -f "$HLS_INCLUDE/ap_int.h" ]]; then
    echo "Set XILINX_HLS_INCLUDE to the vendor directory containing ap_int.h" >&2
    exit 1
fi
host_python() { env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/python3 -I "$@"; }
host_python -m unittest discover -s tests -p test_build_modular_cuda_rv32.py -v
host_python scripts/build_modular_cuda_rv32.py build/modular_cuda_32/vector_add.ptx
env -u LD_LIBRARY_PATH -u LD_PRELOAD /usr/bin/g++ -std=c++17 -O2 \
    -Wno-unknown-pragmas -Ihls/src -I"$HLS_INCLUDE" \
    tests/hls/modular/cuda_ptx_core_tb.cpp -o "$OUT/cuda_ptx_core_tb"
env -u LD_LIBRARY_PATH -u LD_PRELOAD "$OUT/cuda_ptx_core_tb" "$OUT/vector_add.hex" \
    | tee "$OUT/core_model.log"