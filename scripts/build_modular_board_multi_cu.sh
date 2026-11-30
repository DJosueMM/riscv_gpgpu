#!/usr/bin/env bash
# Build and verify native + static AArch64 4-CU (16-thread) Kria KV260 runner.
set -euo pipefail
cd "$(dirname "$0")/.."
out="$PWD/build/modular_board_multi_cu"
mkdir -p "$out"

common=(-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -Idriver/src)
flow=(driver/src/modular_board_multi_cu_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp)
runner=(driver/src/modular_board_multi_cu.cpp "${flow[@]}" driver/src/modular_linux_transport.cpp)
fixture=(tests/test_modular_board_multi_cu.cpp "${flow[@]}")

g++ "${common[@]}" "${fixture[@]}" -o "$out/test_modular_board_multi_cu"
g++ "${common[@]}" "${runner[@]}" -o "$out/modular_board_multi_cu_native"
"$out/test_modular_board_multi_cu"

aarch64-linux-gnu-g++ "${common[@]}" -static "${fixture[@]}" -o "$out/test_modular_board_multi_cu_aarch64"
aarch64-linux-gnu-g++ "${common[@]}" -static "${runner[@]}" -o "$out/modular_board_multi_cu_aarch64"

san=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
g++ "${common[@]}" "${san[@]}" "${fixture[@]}" -o "$out/test_modular_board_multi_cu_sanitized"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 "$out/test_modular_board_multi_cu_sanitized"

file "$out/modular_board_multi_cu_aarch64" "$out/test_modular_board_multi_cu_aarch64"
sha256sum "$out/modular_board_multi_cu_aarch64" "$out/test_modular_board_multi_cu_aarch64"
