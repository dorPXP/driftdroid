#!/bin/bash
# Builds and runs aurora's gx_fifo_test.cpp on this PC without configuring aurora's own test build.
# Needs the libraries of a desktop build: DEPS=<its folder> (default linux-native-build) and a
# googletest source folder: GTEST=<folder> (default: the Android NDK's copy).
# Arguments go to the test program, e.g. --gtest_filter=*TevOrder*
set -euo pipefail
cd "$(dirname "$0")/../../aurora-main"
DEPS="$(realpath "${DEPS:-../linux-native-build}")/_deps"
GTEST="${GTEST:-$(ls -d "$HOME"/android-sdk/ndk/*/sources/third_party/googletest | tail -1)}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
export OUT
FLAGS=(-DAURORA -DTARGET_PC -DAURORA_ENABLE_GX -DWEBGPU_DAWN -DSDL_MAIN_HANDLED -std=gnu++20 -O1 -w
       -march=x86-64-v3 -ffunction-sections -fdata-sections -Iinclude -Ilib -Ilib/dolphin/gx
       -isystem "$GTEST/include" -I"$GTEST" -I"$DEPS/fmt-src/include" -I"$DEPS/xxhash-src"
       -I"$DEPS/abseil-cpp-src" -I"$DEPS/sdl-build/include-revision" -I"$DEPS/sdl-src/include"
       -I"$DEPS/imgui-src" -isystem "$DEPS/tracy-src/public" -isystem "$DEPS/dawn_prebuilt-src/include")
GX=(Bump Cull Cpu2Efb DispList Draw Extra Fifo FrameBuffer Geometry Get Lighting Manage Aurora Pixel
    Tev Texture Transform Vert)
SOURCES=(tests/gx_fifo_test.cpp tests/gx_test_stubs.cpp tests/texture_bind_group_cache_key_test.cpp
         lib/gfx/efb_ram_encoder.cpp lib/gx/{fifo,command_processor,shader_info,frame_interpolation}.cpp
         "${GX[@]/#/lib/dolphin/gx/GX}" "$GTEST/src/gtest-all.cc" "$GTEST/src/gtest_main.cc")
for source in "${SOURCES[@]}"; do
    [[ -f $source ]] || source="$source.cpp"
    printf '%s\0' "$source"
done | xargs -0 -P "${JOBS:-4}" -I{} sh -c 'src=$1; shift; exec "$@" -c "$src" -o "$OUT/$(basename "$src").o"' \
    _ {} "${CXX:-clang++}" "${FLAGS[@]}"
"${CXX:-clang++}" "$OUT"/*.o "$DEPS/fmt-build/libfmt.a" "$DEPS/xxhash-build/libxxhash.a" -Wl,--start-group \
    $(find "$DEPS/abseil-cpp-build" -name '*.a') -Wl,--end-group -Wl,--gc-sections -lpthread -ldl -o "$OUT/tests"
"$OUT/tests" "$@"
