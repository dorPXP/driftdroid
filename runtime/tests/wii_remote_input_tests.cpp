// What Wii Wheel mode (also "shake to trick") presses on the remote for the player's buttons.
// Remote directions as the game sees them held sideways: player up = Right, player down = Left.
#include "wii_remote_input.h"

#include <cstdint>
#include <cstdio>

namespace {
constexpr uint16_t kPadL = 0x0040;
constexpr uint16_t kPadUp = 0x0008;
constexpr uint32_t kRemoteLeft = 0x0001, kRemoteRight = 0x0002, kRemoteDown = 0x0004, kRemoteUp = 0x0008;
constexpr uint32_t kRemoteDpad = kRemoteLeft | kRemoteRight | kRemoteDown | kRemoteUp;
int g_failures = 0;

void Expect(const char* what, uint16_t buttons, int8_t stickX, int8_t stickY, bool driving, uint32_t want) {
    WiiRemoteInput::PublishGameCubeButtons(buttons, 0, 0, stickX, stickY, driving);
    const uint32_t got = WiiRemoteInput::Read().buttons & kRemoteDpad;
    if (got != want) {
        ++g_failures;
        std::printf("FAIL %s: remote D-pad %04X, expected %04X\n", what, got, want);
    } else {
        std::printf("ok   %s\n", what);
    }
}
} // namespace

int main() {
    Expect("race: item alone trails, then throws", kPadL, 0, 0, true, kRemoteUp);
    Expect("race: item with stick up throws forward (issue #41)", kPadL, 0, 100, true, kRemoteRight);
    Expect("race: item with D-pad up throws forward", kPadL | kPadUp, 0, 0, true, kRemoteRight);
    Expect("race: item with stick down throws backward", kPadL, 0, -100, true, kRemoteLeft);
    Expect("race: item with the stick slightly up still trails", kPadL, 0, 30, true, kRemoteUp);
    Expect("race: item while steering still trails", kPadL, 100, 20, true, kRemoteUp);
    Expect("race: stick up without the item button uses nothing", 0, 0, 100, true, 0);
    Expect("menu: stick up moves the cursor up", 0, 0, 100, false, kRemoteRight);
    Expect("menu: stick down moves the cursor down", 0, 0, -100, false, kRemoteLeft);
    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
