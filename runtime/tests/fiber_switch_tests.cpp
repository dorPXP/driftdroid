// Host test for GuestFiberManager's register hand-off between guest threads, running the real
// fiber_manager.cpp on libco. All guest threads share one register file (the persistent CpuContext),
// as in the game; a switch must give each thread its own values back.
//
// Build and run: runtime/tests/run_fiber_switch_tests.sh

#include "abi_bridge.h"
#include "fiber_manager.h"
#include "memory.h"
#include "memory_access.h"
#include "recomp_mod_loader.h"
#include "system_bridge.h"

#include <cstdio>
#include <cstdlib>
#include <map>

// ---- what fiber_manager.cpp needs from the rest of the runtime ---------------------------------

namespace {
CpuContext g_threadFile{};
std::map<uint32_t, uint8_t> g_bytes; // sparse guest memory
bool g_interrupts = true;
std::map<uint32_t, TranslatedFunctionInfo> g_functions;
} // namespace

CpuContext& GetPersistentCpuContext() { return g_threadFile; }
bool OS_HLE_InterruptsEnabled() noexcept { return g_interrupts; }
extern "C" int32_t OS__RestoreInterrupts_801a65d4(int32_t level) {
    const bool was = g_interrupts;
    g_interrupts = level != 0;
    return was;
}
void VI_HLE_ForceRetrace(CpuContext*) {}

namespace MemoryInline {
PageEntry g_pageTable[kPageCount];
uintptr_t g_fullReadablePageBias[kPageCount];
uintptr_t g_fullWritablePageBias[kPageCount];
const SparseWritablePageTable* g_sparseWritablePageTables[kPageCount];
static uint32_t Load(uint32_t address, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value = (value << 8) | g_bytes[address + i];
    return value;
}
static void Store(uint32_t address, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) g_bytes[address + i] = static_cast<uint8_t>(value >> (8 * (bytes - 1 - i)));
}
uint16_t Read16Slow(uint32_t address) { return static_cast<uint16_t>(Load(address, 2)); }
uint32_t Read32Slow(uint32_t address) { return Load(address, 4); }
void Write16Slow(uint32_t address, uint16_t value) { Store(address, value, 2); }
void Write32Slow(uint32_t address, uint32_t value) { Store(address, value, 4); }
} // namespace MemoryInline

namespace RecompMod {
std::atomic<uint8_t> g_executableWriteGuardPages[kExecutableWriteGuardPageCount];
}
namespace RuntimeCrash {
void FatalMissingGuestTarget(uint32_t target, struct CpuContext*) noexcept {
    std::printf("missing guest target 0x%08X\n", target);
    std::_Exit(2);
}
} // namespace RuntimeCrash
const RawDispatchRecord* TranslatedFunctionRegistry::FindRawByAddressPtrSlow(uint32_t) { return nullptr; }

const TranslatedFunctionInfo* TranslatedFunctionRegistry::FindByAddressPtrSlow(uint32_t address) {
    const auto it = g_functions.find(address);
    return it == g_functions.end() ? nullptr : &it->second;
}

// The game's thread exit (os_thread.cpp). The real one retires the thread and lets the scheduler
// pick the next; this stand-in always picks the main thread.
namespace {
uint32_t g_exitedThread = 0;
uint32_t g_exitValue = 0;
} // namespace
extern "C" void OSExitThread_HLE_801aa0f0(CpuContext* cpu) {
    g_exitedThread = Memory::Read32(0x800000e4u);
    g_exitValue = cpu->gpr[3];
    Fiber::GuestFiberManager::ExitGuestThread(g_exitedThread, Fiber::ThreadState::MORIBUND);
    Memory::Write32(0x800000e4u, 0x80010000u);
    Memory::Write32(0x800000d4u, 0x80010000u);
    Fiber::GuestFiberManager::SwitchToThread(0x80010000u, cpu);
}

// ---- helpers -------------------------------------------------------------------------------------

namespace {
using Manager = Fiber::GuestFiberManager;

constexpr uint32_t kMain = 0x80010000u;
constexpr uint32_t kWorker = 0x80011000u;
constexpr uint32_t kFresh = 0x80012000u;
constexpr uint32_t kEntry = 0x80020000u;
constexpr uint32_t kFreshEntry = 0x80020100u;
constexpr uint32_t kRunningThread = 0x800000e4u;
constexpr uint32_t kCurrentContext = 0x800000d4u;

constexpr uint32_t kMainValue = 0xAAAA0029u;
constexpr uint32_t kWorkerValue = 0xBBBB0029u;
constexpr uint32_t kCallbackValue = 0xDEAD0029u;

int g_failures = 0;
void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "pass" : "FAIL", what);
    if (!ok) ++g_failures;
}

// What the scheduler does around a switch: publish the new running thread, then switch.
void Switch(uint32_t thread, CpuContext* cpu) {
    Memory::Write32(kRunningThread, thread);
    Memory::Write32(kCurrentContext, thread);
    Manager::SwitchToThread(thread, cpu);
}

// A guest thread that keeps its own value in r29 and yields back to main whenever it runs.
void WorkerEntry(CpuContext* cpu) {
    for (;;) {
        cpu->gpr[29] = kWorkerValue;
        Switch(kMain, cpu);
    }
}

CpuContext* g_freshRanOn = nullptr;
void FreshEntry(CpuContext* cpu) {
    g_freshRanOn = cpu;
    cpu->gpr[29] = kWorkerValue;
    for (;;) Switch(kMain, cpu);
}

// A short-lived thread, like the ones the online sign-in starts: it returns from its entry.
void ShortEntry(CpuContext* cpu) { cpu->gpr[3] = 0x1234u; }

void Register(uint32_t address, void (*function)(CpuContext*)) {
    TranslatedFunctionInfo info{};
    info.address = address;
    info.rawCpuInvoker = function;
    info.nonvolatileFprWriteMask = 0;
    g_functions[address] = info;
}
} // namespace

int main() {
    Register(kEntry, WorkerEntry);
    Register(kFreshEntry, FreshEntry);
    CpuContext* const file = &g_threadFile;
    CpuContextScope scope(file);

    Manager::Initialize();
    Memory::Write32(kRunningThread, kMain);
    Memory::Write32(kCurrentContext, kMain);
    Manager::RegisterMainThreadAsFiber(kMain, file);
    Manager::CreateGuestFiber(kWorker, kEntry, 0, 0x80100000u);
    Manager::CreateGuestFiber(kFresh, kFreshEntry, 0, 0x80200000u);

    // An ordinary switch there and back, on the shared register file.
    file->gpr[29] = kMainValue;
    Switch(kWorker, file);
    Check(file->gpr[29] == kMainValue, "ordinary switch: main gets its registers back");

    // A timer/audio/retrace callback interrupts main and runs on a private copy; the scheduler
    // switches threads while that copy is the one it was handed (vi.cpp's deferred reschedule).
    // The interrupted function then reads its registers from the shared file again.
    {
        file->gpr[29] = kMainValue;
        CpuContext scratch = *file;
        scratch.gpr[29] = kCallbackValue;
        Switch(kWorker, &scratch);
        Check(file->gpr[29] == kMainValue, "switch from a callback copy: the interrupted thread's registers survive");
        Check(scratch.gpr[29] == kCallbackValue, "switch from a callback copy: the callback keeps its own copy");
    }

    // The same, when the woken thread has never run: it must start on the shared file, not on
    // the callback's temporary copy.
    {
        file->gpr[29] = kMainValue;
        CpuContext scratch = *file;
        scratch.gpr[29] = kCallbackValue;
        Switch(kFresh, &scratch);
        Check(g_freshRanOn == file, "new thread started from a callback runs on the shared register file");
        Check(file->gpr[29] == kMainValue, "new thread started from a callback: the interrupted registers survive");
    }

    // A thread whose entry function returns must leave through the game's thread exit, so the
    // scheduler knows which thread runs next and keeps saving its registers.
    {
        constexpr uint32_t kShort = 0x80013000u;
        constexpr uint32_t kShortEntry = 0x80020200u;
        Register(kShortEntry, ShortEntry);
        Manager::CreateGuestFiber(kShort, kShortEntry, 0, 0x80300000u);
        Memory::Write16(kShort + 0x2CAu, 1); // detached
        file->gpr[29] = kMainValue;
        Switch(kShort, file);
        Check(g_exitedThread == kShort && g_exitValue == 0x1234u, "returning thread goes through the game's thread exit");
        Check(Manager::GetCurrentGuestThread() == kMain, "after it, the resumed thread is known as the running one");
        Check(file->gpr[29] == kMainValue, "after it, main has its own registers");
        // Main's registers must still be saved on its next switch: change one, go away and back.
        file->gpr[29] = kMainValue + 1;
        Switch(kWorker, file);
        Check(file->gpr[29] == kMainValue + 1, "after it, main's registers are saved on its next switch");
    }

    std::printf("%s\n", g_failures == 0 ? "all passed" : "failures");
    std::fflush(stdout);
    std::_Exit(g_failures == 0 ? 0 : 1);
}
