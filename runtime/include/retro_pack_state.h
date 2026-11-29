#pragma once

#include <string_view>

// May Retro Rewind start with the pack on the SD card? The pack's game code (Binaries/Code.pul)
// has to be the very one this build's native code was translated from; with any other, the game
// runs code against the wrong data. The SHA-256 of Code.pul decides:
//  - installed: the pack's on the card (empty when it cannot be read);
//  - built: the one this build was translated from;
//  - downloadable: the one the console's own downloader installs (retro_rewind_download.cpp).
enum class RetroPackState {
    Ready,
    UpdateAvailable,   // the console can fetch the matching release
    NeedsMatchingPack, // a DriftDroid Builder build for a release the console cannot fetch
};

inline RetroPackState CheckRetroPack(std::string_view installed, std::string_view built,
                                     std::string_view downloadable) {
    if (!installed.empty() && installed == built) {
        return RetroPackState::Ready;
    }
    return built == downloadable ? RetroPackState::UpdateAvailable : RetroPackState::NeedsMatchingPack;
}
