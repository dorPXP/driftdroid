// Host test for the whole-primitive path of runtime/src/hle/gx/gx_fifo.cpp: random vertex layouts
// and data go through the incremental parser and through the collected path, and the bytes that
// reach aurora's command stream must be the same. Links the real gx_fifo.cpp, GXVert.cpp and
// GXGeometry.cpp; guest memory, the command buffer and the renderer are stand-ins.
// Build and run: runtime/tests/run_immediate_primitive_tests.sh
#include "hle/gx/gx_internal.h"
#include "hle/gx/gx_stream_common.h"
#include "../../aurora-main/lib/dolphin/gx/__gx.h"
#include "../../aurora-main/lib/dolphin/gx/gx.hpp"
#include "../../aurora-main/lib/gx/fifo.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

void GxFifoBeginImmediatePrimitive(GXPrimitive prim, GXVtxFmt fmt, uint32_t vertexCount);

namespace {
constexpr uint32_t kGuestBase = 0x80000000u;
std::vector<uint8_t> g_guest(0x20000);
std::vector<uint8_t> g_stream(1u << 22);
uint64_t g_collectedDraws = 0;
bool g_benchmark = false;
uint8_t* Guest(uint32_t addr, size_t len) {
    const uint64_t off = static_cast<uint64_t>(addr) - kGuestBase;
    return addr >= kGuestBase && off + len <= g_guest.size() ? g_guest.data() + off : nullptr;
}
}  // namespace

// --- stand-ins ------------------------------------------------------------
__GXData_struct g_gxData;
__GXData_struct* __gx = &g_gxData;
extern "C" void __GXSetDirtyState() { g_gxData.dirtyState = 0; }
extern "C" void __GXSendFlushPrim() {}

namespace aurora::gx::fifo {
namespace detail {
uint8_t* sBufferData = g_stream.data();
uint32_t sBufferSize = 0;
uint32_t sBufferCapacity = 0;
bool sInDisplayList = false;
uint8_t* sDlBuffer = nullptr;
uint32_t sDlSize = 0;
uint32_t sDlWritePos = 0;
}
uint32_t g_vtxLayoutEpoch = 0;
void write_data_grow(const void*, uint32_t) { std::abort(); }
void drain_async() {}
bool in_display_list() { return false; }
bool threaded() { return true; }
const uint8_t* get_buffer_data() { return detail::sBufferData; }
uint32_t get_buffer_size() { return detail::sBufferSize; }
bool submit_raw_draw(GXPrimitive, GXVtxFmt, const uint8_t*, uint16_t, uint32_t) { std::abort(); }
bool submit_draw_in_stream(GXPrimitive prim, GXVtxFmt fmt, const uint8_t* v, uint16_t n, uint32_t bytes) {
    ++g_collectedDraws;
    __GXSetDirtyState();
    write_u8(static_cast<uint8_t>(prim) | static_cast<uint8_t>(fmt));
    write_u16(n);
    write_data(v, bytes);
    return true;
}
}

aurora::Module Log("test");
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char* message, unsigned int) noexcept { std::puts(message); }
void Module::show_fatal_dialog(const char*, std::string_view) noexcept { std::abort(); }
namespace gx { GXState g_gxState; }
}

void EnsureAuroraFrameActive() {}
bool g_alphaCompareValid = true;
std::atomic_bool g_auroraFrameHadWork{false};
GxDisplayListState g_dlRecordState;
void WriteDisplayListData(unsigned int, unsigned int) { std::abort(); }
extern "C" {
void wgpuBindGroupRelease(WGPUBindGroup) {}
void GXApplyBPReg(u8, u32) { std::abort(); }
void GXCallDisplayList(const void*, u32) { std::abort(); }
void GX__CallDisplayList_80172f64(uint32_t, uint32_t) { std::abort(); }
void GXSetAlphaCompare(GXCompare, u8, GXAlphaOp, GXCompare, u8) {}
}

bool Memory::Contains(uint32_t addr, size_t length) { return Guest(addr, length) != nullptr; }
void* GuestToHostPtr(uint32_t addr, size_t len) { return Guest(addr, len); }
namespace MemoryInline {
uintptr_t g_fullReadablePageBias[kPageCount];
uint8_t Read8Slow(uint32_t a) { auto* p = Guest(a, 1); return p ? p[0] : 0; }
uint16_t Read16Slow(uint32_t a) { return static_cast<uint16_t>(Read8Slow(a) << 8 | Read8Slow(a + 1)); }
uint32_t Read32Slow(uint32_t a) { return static_cast<uint32_t>(Read16Slow(a)) << 16 | Read16Slow(a + 2); }
}

// --- test -----------------------------------------------------------------
namespace {
std::mt19937 g_rng(20261226);
uint32_t Rand(uint32_t n) { return static_cast<uint32_t>(g_rng() % n); }

struct Case {
    uint32_t fmt, prim, verts;
    std::vector<std::pair<uint32_t, uint32_t>> writes;  // value, size
};

// What GX__Begin_8016f0f0 leaves, then the game's writes. Returns the bytes added to the stream.
std::vector<uint8_t> Run(const Case& c, bool collected) {
    using namespace aurora::gx::fifo;
    if (!g_benchmark) ++g_vtxLayoutEpoch;  // both runs publish the layout themselves
    detail::sBufferSize = 0;
    detail::sBufferCapacity = static_cast<uint32_t>(g_stream.size());
    auto& s = g_hleGxState;
    s.currentVtxFmt = static_cast<GXVtxFmt>(c.fmt);
    s.currentPrim = static_cast<GXPrimitive>(c.prim);
    s.vertsRemaining = c.verts;
    s.inBegin = true;
    s.auroraBeginCalled = false;
    s.fifoReadOffset = s.fifoByteCount = 0;
    s.ResetVertex();
    if (collected) {
        GxFifoBeginImmediatePrimitive(s.currentPrim, s.currentVtxFmt, c.verts);
    }
    for (const auto& [value, size] : c.writes) {
        HleFifoWrite(value, size);
    }
    if (s.inBegin || s.vertsRemaining != 0 || s.fifoByteCount != 0) {
        std::printf("FAILED: primitive left open (collected=%d)\n", collected);
        std::exit(1);
    }
    return {g_stream.begin(), g_stream.begin() + detail::sBufferSize};
}

uint32_t RandomWord() {
    static const uint32_t special[] = {0, 0x80000000u, 0x3F800000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u,
                                       0x7FA12345u, 0xFFA12345u, 0x00000001u, 0x807FFFFFu, 0x7F7FFFFFu, 0xFFFFFFFFu};
    return Rand(4) == 0 ? special[Rand(std::size(special))] : static_cast<uint32_t>(g_rng());
}

// A particle quad: float positions written directly, texture coordinates by 8-bit index.
int Benchmark() {
    g_benchmark = true;
    auto& s = g_hleGxState;
    s.vtxDesc[GX_VA_POS] = GX_DIRECT;
    s.vtxDesc[GX_VA_TEX0] = GX_INDEX8;
    s.vtxAttrFmt[0][GX_VA_POS] = {GX_POS_XYZ, GX_F32, 0};
    s.vtxAttrFmt[0][GX_VA_TEX0] = {GX_TEX_ST, GX_F32, 0};
    s.vtxArray[GX_VA_TEX0].base = kGuestBase + 0x100;
    s.vtxArray[GX_VA_TEX0].stride = 8;
    s.InvalidateVtxLayoutHash();
    Case c{0, GX_QUADS, 4, {}};
    for (uint32_t v = 0; v < 4; ++v) {
        for (int i = 0; i < 3; ++i) c.writes.emplace_back(0x3F800000u + v, 4);
        c.writes.emplace_back(v, 1);
    }
    for (const bool collected : {false, true}) {
        const auto start = std::chrono::steady_clock::now();
        constexpr int kQuads = 1000000;
        for (int i = 0; i < kQuads; ++i) Run(c, collected);
        const std::chrono::duration<double, std::nano> took = std::chrono::steady_clock::now() - start;
        std::printf("%s: %.0f ns per quad (this PC, layout publish included)\n",
                    collected ? "collected  " : "incremental", took.count() / kQuads);
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "bench") == 0) return Benchmark();
    const int cases = argc > 1 ? std::atoi(argv[1]) : 300000;
    uint64_t same = 0, indexed = 0, indexedCollected = 0;
    std::map<std::string, uint64_t> different;
    for (int n = 0; n < cases; ++n) {
        for (size_t i = 0; i + 4 <= g_guest.size() && n % 64 == 0; i += 4) {
            BigEndian::Write32(g_guest.data() + i, RandomWord());
        }
        auto& s = g_hleGxState;
        for (auto& d : s.vtxDesc) d = GX_NONE;
        Case c;
        c.fmt = Rand(8);
        c.prim = Rand(2) ? GX_QUADS : GX_TRIANGLESTRIP;
        c.verts = 1 + Rand(Rand(20) == 0 ? 600 : 12);
        std::vector<uint8_t> bytes;
        bool anyIndexed = false;
        std::string name;
        const GXCompType numeric[] = {GX_U8, GX_S8, GX_U16, GX_S16, GX_F32};
        for (int a = GX_VA_PNMTXIDX; a <= GX_VA_TEX7; ++a) {
            auto& f = s.vtxAttrFmt[c.fmt][a];
            const bool color = a == GX_VA_CLR0 || a == GX_VA_CLR1;
            if (a < GX_VA_POS) {
                if (Rand(6) == 0) s.vtxDesc[a] = GX_DIRECT;
                continue;
            }
            f.type = color ? static_cast<GXCompType>(Rand(6)) : numeric[Rand(5)];
            f.cnt = static_cast<GXCompCnt>(Rand(2));
            f.frac = static_cast<uint8_t>(Rand(32));
            if (a != GX_VA_POS && Rand(a == GX_VA_NRM ? 8 : 3) != 0) continue;
            const uint32_t kind = Rand(3);
            // Direct data has had its own path (and check mode) since before this one.
            s.vtxDesc[a] = kind == 0 ? GX_DIRECT : kind == 1 ? GX_INDEX8 : GX_INDEX16;
            name += (kind != 0 ? " indexed " : " direct ") + std::to_string(a) + ":type" + std::to_string(f.type) +
                    ",cnt" + std::to_string(f.cnt);
            if (kind != 0) {
                anyIndexed = true;
                s.vtxArray[a].stride = Rand(50) == 0 ? 0 : 1 + Rand(40);
                s.vtxArray[a].base = Rand(50) == 0 ? 0 : kGuestBase + Rand(0x8000);
            }
        }
        if (!anyIndexed) continue;
        s.InvalidateVtxLayoutHash();
        const bool outside = Rand(40) == 0;
        for (uint32_t v = 0; v < c.verts; ++v) {
            for (int a = 0; a <= GX_VA_TEX7; ++a) {
                const auto type = s.vtxDesc[a];
                const auto& f = s.vtxAttrFmt[c.fmt][a];
                if (type == GX_NONE) continue;
                if (type == GX_INDEX8) {
                    bytes.push_back(static_cast<uint8_t>(g_rng()));
                } else if (type == GX_INDEX16) {
                    const uint32_t index = outside ? Rand(65536) : Rand(1024);
                    bytes.push_back(static_cast<uint8_t>(index >> 8));
                    bytes.push_back(static_cast<uint8_t>(index));
                } else {
                    uint32_t count = GxStream::DirectAttrByteSize(static_cast<GXAttr>(a), f, true, 1u);
                    while (count != 0) {
                        const uint32_t word = RandomWord();
                        for (uint32_t i = 0; i < std::min(count, 4u); ++i) bytes.push_back(static_cast<uint8_t>(word >> (24 - 8 * i)));
                        count -= std::min(count, 4u);
                    }
                }
            }
        }
        for (size_t at = 0; at < bytes.size();) {
            uint32_t size = 1u << Rand(3);
            while (at + size > bytes.size()) size >>= 1;
            uint32_t value = 0;
            for (uint32_t i = 0; i < size; ++i) value = value << 8 | bytes[at++];
            c.writes.emplace_back(value, size);
        }
        ++indexed;
        const auto expected = Run(c, false);
        const uint64_t before = g_collectedDraws;
        const auto actual = Run(c, true);
        const bool wasCollected = g_collectedDraws != before;
        indexedCollected += wasCollected;
        if (expected == actual) {
            ++same;
        } else {
            size_t at = 0;
            while (at < expected.size() && at < actual.size() && expected[at] == actual[at]) ++at;
            char text[128];
            std::snprintf(text, sizeof(text), " (sizes %zu %zu, first difference at %zu)", expected.size(), actual.size(), at);
            different[name + text]++;
        }
    }
    std::printf("%llu primitives with indexed attributes: %llu collected, %llu identical, %zu different\n",
                static_cast<unsigned long long>(indexed), static_cast<unsigned long long>(indexedCollected),
                static_cast<unsigned long long>(same), static_cast<size_t>(indexed - same));
    int shown = 0;
    for (const auto& [what, count] : different) {
        if (++shown > 20) break;
        std::printf("  %s\n", what.c_str());
    }
    return indexed == same && indexedCollected > indexed / 4 ? 0 : 1;
}
