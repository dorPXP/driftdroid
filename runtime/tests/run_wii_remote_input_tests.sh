#!/bin/bash
# Builds and runs wii_remote_input_tests.cpp on the PC.
set -euo pipefail
R="$(cd "$(dirname "$0")/.." && pwd)"; T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
INC=(-I"$R/include"); for d in "$R"/third_party/*/include "$R"/third_party/*/; do INC+=(-I"$d"); done
g++ -std=c++20 -O1 "${INC[@]}" "$R/tests/wii_remote_input_tests.cpp" "$R/src/hle/input/wii_remote_input.cpp" -o "$T/t" -lpthread
"$T/t"
