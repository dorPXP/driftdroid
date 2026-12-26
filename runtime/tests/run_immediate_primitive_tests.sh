#!/bin/bash
# Builds and runs immediate_primitive_tests.cpp against the real gx_fifo.cpp and aurora's vertex
# writers on this PC. Needs the libraries of a desktop build: DEPS=<its folder> (default
# linux-native-build). "bench" as argument times one particle quad instead; a number sets the
# count of random cases.
set -euo pipefail
cd "$(dirname "$0")/../.."
DEPS="$(realpath "${DEPS:-linux-native-build}")/_deps"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
FLAGS=(-DAURORA -DAURORA_ENABLE_GX -DIMGUI_ENABLE_FREETYPE '-DIMGUI_USER_CONFIG="aurora/imgui_config.h"'
       -DNOMINMAX -DSDL_MAIN_HANDLED -DTARGET_PC -DWEBGPU_DAWN -DMKW_FORCE_GUEST_STATE_GLOBAL
       -std=gnu++20 -O3 -ffast-math -w -march=x86-64-v3 -ffunction-sections -fdata-sections
       -Iruntime/include -Iruntime/src -I. -Iaurora-main/include
       -I"$DEPS/fmt-src/include" -I"$DEPS/sdl-build/include-revision" -I"$DEPS/sdl-src/include"
       -I"$DEPS/xxhash-src" -I"$DEPS/imgui-src" -I"$DEPS/abseil-cpp-src" -I"$DEPS/sqlite3-src"
       -Iruntime/third_party/libco -isystem "$DEPS/tracy-src/public" -isystem runtime/third_party/toml11
       -isystem runtime/third_party -isystem "$DEPS/dawn_prebuilt-src/include")
PIDS=()
for source in runtime/tests/immediate_primitive_tests.cpp runtime/src/hle/gx/gx_fifo.cpp \
              aurora-main/lib/dolphin/gx/{GXVert,GXGeometry,GXGet}.cpp; do
    PCH=()
    [[ $source == runtime/* ]] && PCH=(-include runtime/include/mkw_pch.h)
    clang++ "${FLAGS[@]}" "${PCH[@]}" -c "$source" -o "$OUT/$(basename "$source").o" &
    PIDS+=($!)
done
for pid in "${PIDS[@]}"; do wait "$pid"; done
clang++ "$OUT"/*.o "$DEPS/fmt-build/libfmt.a" \
    "$DEPS/abseil-cpp-build/absl/container/libabsl_raw_hash_set.a" -Wl,--gc-sections -o "$OUT/tests"
"$OUT/tests" "$@"
