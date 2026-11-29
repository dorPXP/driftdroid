// A Wii Mii's face for the Switch launcher: the 74-byte record (as Retro WFC hands it out, base64) and a
// plain avatar drawn from the Mii's own colours. rwfc.net serves a finished picture for most players; this
// avatar stands in while it loads or when there is none, and needs no network at all (so it also works
// for players who block Nintendo's servers). Port of the phone app's Mii.kt / MiiAvatarDrawable.
#pragma once

#include <imgui.h>

#include <array>
#include <cstdint>
#include <string>

namespace SwitchMiiFace {

constexpr int kRecordBytes = 74;

struct Face {
    bool valid = false;
    std::array<uint8_t, kRecordBytes> data{};
};

// False for empty or malformed data (an unused slot, not base64, wrong size).
bool FromBase64(const std::string& text, Face* out);

// A simple picture drawn from the Mii's colours, [size] pixels wide, centred on [center]. A null or
// invalid face draws a neutral silhouette.
void DrawAvatar(ImDrawList* dl, ImVec2 center, float size, const Face* face);

}  // namespace SwitchMiiFace
