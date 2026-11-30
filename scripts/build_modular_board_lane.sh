#!/usr/bin/env bash
# Local builds/tests ONLY: no board, SSH, device, sudo or FPGA actions.
set -euo pipefail
cd "$(dirname "$0")/.."
out="$PWD/build/modular_board_lane"
mkdir -p "$out"
common=(-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -Idriver/src)
flow=(driver/src/modular_board_lane_flow.cpp driver/src/modular_board_sentinel_flow.cpp driver/src/modular_runtime.cpp)
runner=(driver/src/modular_board_lane.cpp "${flow[@]}" driver/src/modular_linux_transport.cpp)
fixture=(tests/test_modular_board_lane.cpp "${flow[@]}")
clang -target riscv32-unknown-elf -march=rv32i -mabi=ilp32 -c tests/fpga/kernels/modular_lane_mask.S -o "$out/modular_lane_mask.o"
python3 scripts/verify_modular_lane_vector.py "$out/modular_lane_mask.o"
python3 tests/test_verify_modular_lane_vector.py -v
riscv64-unknown-elf-objdump -d "$out/modular_lane_mask.o"
g++ "${common[@]}" "${fixture[@]}" -o "$out/test_modular_board_lane"
g++ "${common[@]}" "${runner[@]}" -o "$out/modular_board_lane_native"
"$out/test_modular_board_lane"
"$out/test_modular_board_lane" --json-fixtures > "$out/mock_fixtures.jsonl"
python3 tests/test_modular_board_lane_cli.py -v
g++ -std=c++17 -O2 -Wno-unknown-pragmas -Ihls/src -I/mnt/vivado/2026.1/Vitis/include tests/hls/modular/lane_system_tb.cpp -o "$out/lane_system_tb"
"$out/lane_system_tb"
aarch64-linux-gnu-g++ "${common[@]}" -static "${fixture[@]}" -o "$out/test_modular_board_lane_aarch64"
aarch64-linux-gnu-g++ "${common[@]}" -static "${runner[@]}" -o "$out/modular_board_lane_aarch64"
san=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
g++ "${common[@]}" "${san[@]}" "${fixture[@]}" -o "$out/test_modular_board_lane_sanitized"
g++ "${common[@]}" "${san[@]}" "${runner[@]}" -o "$out/modular_board_lane_native_sanitized"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 "$out/test_modular_board_lane_sanitized"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 MODULAR_BOARD_LANE_BIN="$out/modular_board_lane_native_sanitized" MODULAR_BOARD_LANE_TEST_BIN="$out/test_modular_board_lane_sanitized" python3 tests/test_modular_board_lane_cli.py -v
file "$out/modular_board_lane_aarch64" "$out/test_modular_board_lane_aarch64"
sha256sum "$out/modular_board_lane_aarch64" "$out/test_modular_board_lane_aarch64" "$out/lane_system_tb"