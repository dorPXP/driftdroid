// Host test: may Retro Rewind start with the pack on the SD card? (switch_launcher.cpp)
// g++ -std=c++20 -Iruntime/include runtime/tests/retro_pack_state_tests.cpp -o /tmp/t && /tmp/t
#include "retro_pack_state.h"

#include <cstdio>

int main() {
    const char* pinned = "d68778e9e126ebd80d45fd4ad57882e269a4b99d121b066910ef04e0a9a4360d"; // 6.13.5
    const char* older = "11f70007b093d5490ad6ad85868eff4d62b6d80f6ff321cd0c9dec2c59e1b640";  // 6.13.4
    const char* newer = "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"; // a later release
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s  %s\n", ok ? "pass" : "FAIL", what);
        failures += ok ? 0 : 1;
    };
    using State = RetroPackState;
    check(CheckRetroPack(pinned, pinned, pinned) == State::Ready, "matching pack starts");
    check(CheckRetroPack(older, pinned, pinned) == State::UpdateAvailable,
          "1.4.0's 6.13.4 pack is updated before it can start");
    check(CheckRetroPack("", pinned, pinned) == State::UpdateAvailable, "an unreadable pack does not start");
    // A DriftDroid Builder build made for a newer Retro Rewind.
    check(CheckRetroPack(newer, newer, pinned) == State::Ready, "a Builder build starts with its own release");
    check(CheckRetroPack(pinned, newer, pinned) == State::NeedsMatchingPack,
          "a Builder build for a newer release cannot be updated by the console's downloader");
    check(CheckRetroPack(newer, pinned, pinned) == State::UpdateAvailable,
          "a pack newer than the build does not start");
    return failures == 0 ? 0 : 1;
}
