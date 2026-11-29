// The Switch launcher's look: colours, a backdrop and how panels and buttons are drawn, chosen from
// presets or read from a theme file made on Android (.driftdroid-theme.json). Plain ImGui drawing,
// no console code, so it also builds on a PC (tools/switch-theme-preview renders it to a picture).
#pragma once

#include <imgui.h>

#include <cstdint>
#include <string>
#include <vector>

namespace SwitchTheme {

enum class Look { Flat, Glass, Aero, Skeuo };
enum class Texture { None, Metal, Leather };

// Colours are 0xRRGGBB.
struct Theme {
    std::string id = "classic";
    std::string name = "Classic";
    Look look = Look::Flat;
    Texture texture = Texture::None;
    uint32_t top = 0x222222;
    uint32_t bottom = 0x222222;
    uint32_t accent = 0x1C5FD1;
    bool checker = true;  // the drifting checkerboard instead of the plain gradient
    float angle = 90.0f;
    float panelAlpha = 0.30f;
    float cornerScale = 1.0f;
    // A theme file exported from the phone can carry a picture (base64 in the file). Only the
    // facts are kept here; the picture is read from [sourceFile] when the theme is used.
    bool hasImage = false;
    float dim = 0.35f;    // how much the picture is darkened, 0..1
    float luma = -1.0f;   // average brightness of the picture as measured on the phone, -1 = unknown
    std::string sourceFile;
};

// Colours the launcher's widgets read. Derived from the theme; the Classic preset reproduces the
// original greys and Wii blue exactly.
struct Palette {
    ImU32 checkDark, checkLight;
    ImU32 bgTop, bgBottom;
    ImU32 panel, panelHi, border;
    ImU32 text, muted;
    ImU32 accent, accentHi;
    ImU32 good, warn, bad, badDark;
    bool light = false;
    bool classic = true;
};

const std::vector<Theme>& Presets();

// The theme in use. Use() also rebuilds the palette.
const Theme& Current();
const Palette& Colors();
void Use(const Theme& theme);

// A theme file in the format Android exports. Returns false (and leaves the theme alone) when the
// text is not one.
bool ParseThemeJson(const std::string& text, Theme* out);
std::string ToJson(const Theme& theme);
bool LoadFile(const char* path);
bool SaveFile(const char* path);

// The picture inside the theme file [themeFile], decoded and scaled to fill a 16:9 screen (RGBA8, at most
// 1280x720). False when the theme has no picture or it cannot be read.
bool LoadBackgroundPixels(const std::string& themeFile, std::vector<unsigned char>* rgba, int* width, int* height);

// Decodes a JPEG or PNG held in memory to RGBA8. False when it is another format, damaged, or over [maxPixels].
bool DecodeImage(const unsigned char* bytes, size_t size, int64_t maxPixels, std::vector<unsigned char>* rgba, int* width, int* height);
// The launcher uploads those pixels and hands the texture back; 0 means "no picture".
void SetBackgroundTexture(ImTextureID texture);
// Where the theme in use came from (a file path) or empty for a preset.
const std::string& SourceFile();

// --- Drawing ---

// The backdrop: the drifting checkerboard or the gradient. [scale] is the UI scale (reference
// units to pixels), [seconds] drives the drift.
void DrawBackdrop(ImDrawList* dl, ImVec2 size, float seconds, float scale);

// A panel or button body between [a] and [b]. [coloured] fills (the main action, danger) turn glossy
// in the glass looks; neutral ones turn translucent. [base] is the flat colour for the Flat look and
// the tint for coloured fills. [active] is the highlighted item.
void FillSurface(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 base, float rounding, bool coloured, bool active);

// Small helpers also used by the preview.
ImU32 Mix(ImU32 a, ImU32 b, float amount);
// Dark or white text, whichever reads better on [base].
ImU32 TextOn(ImU32 base);
ImU32 WithAlpha(ImU32 colour, float alpha);

}  // namespace SwitchTheme
