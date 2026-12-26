#pragma once

#include <string_view>

// The Pulsar mods DriftDroid Builder can make besides Retro Rewind. Each is a program (Switch) or
// library (Android) of its own that takes Retro Rewind's place in the build: the same generated
// code folders and the same "retro_rewind" dispatch profile, translated from the mod's Code.pul
// (projects/mkwii/recomp.yml has a profile per mod). The builder says which mod it is by compiling
// one small file into it that defines RuntimeBuiltModId(); without that file it is Retro Rewind.
//
// The same list is in tools/pc-builder/DriftDroidBuilder/Mods.cs; the Android app reads it from the
// mod pack's manifest. tools/pc-builder/check_mods.py compares them.
namespace ModProduct {

struct Mod {
    const char* id;             // the recomp.yml profile
    const char* name;           // shown to the player
    const char* folder;         // the mod's folder on the SD card, as its download has it
    const char* nro;            // its program on Switch, in /switch/WiiCompiled
    const char* codePulSha256;  // <folder>/Binaries/Code.pul of the supported release
};

inline constexpr Mod kMods[] = {
    {"item-fever", "Item Fever", "ItemFever", "ItemFever.nro",
     "bfc111b508b4316a47091e5cc747962eb6ea427e944f51dba65a18e5e511b22c"},
    {"mkw-deluxe", "Mario Kart Wii Deluxe", "mkwdx", "MKWDeluxe.nro",
     "078cf9d0c27d3524577d38890bbfb423a7ab788c5968186e2614c9db0cd9c940"},
};

inline const Mod* Find(std::string_view id) noexcept {
    for (const Mod& mod : kMods) {
        if (id == mod.id) {
            return &mod;
        }
    }
    return nullptr;
}

// The mod this program was built for; null for the original game and for Retro Rewind.
const Mod* Built() noexcept;

} // namespace ModProduct
