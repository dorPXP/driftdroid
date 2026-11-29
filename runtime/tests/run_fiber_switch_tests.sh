#!/bin/bash
# Builds and runs fiber_switch_tests.cpp against the real fiber_manager.cpp on this PC (x86-64).
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
INC="-Iruntime/include -Iruntime/third_party/libco -Iruntime/src -Iaurora-main/include"
gcc -c runtime/third_party/libco/libco.c -o "$OUT/libco.o"
g++ -std=c++20 -march=x86-64-v3 -ffunction-sections -fdata-sections $INC \
    runtime/tests/fiber_switch_tests.cpp runtime/src/fiber_manager.cpp "$OUT/libco.o" \
    -Wl,--gc-sections -pthread -o "$OUT/fiber_switch_tests"
"$OUT/fiber_switch_tests"
