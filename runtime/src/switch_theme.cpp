#include "switch_theme.h"

#include <imgui_internal.h>

#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace SwitchTheme {
namespace {

// --- Colour helpers (ImU32 is 0xAABBGGRR: red in the low byte) ---

constexpr ImU32 Rgba(int r, int g, int b, int a = 255) {
    return IM_COL32(r, g, b, a);
}

ImU32 FromRgb(uint32_t rgb) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255);
}

float Channel(ImU32 c, int shift) {
    return static_cast<float>((c >> shift) & 0xFF);
}

float Luminance(ImU32 c) {
    return (0.2126f * Channel(c, IM_COL32_R_SHIFT) + 0.7152f * Channel(c, IM_COL32_G_SHIFT) +
            0.0722f * Channel(c, IM_COL32_B_SHIFT)) / 255.0f;
}

ImU32 Lighten(ImU32 c, float amount) {
    return Mix(c, IM_COL32(255, 255, 255, (c >> IM_COL32_A_SHIFT) & 0xFF), amount);
}

ImU32 Darken(ImU32 c, float amount) {
    return Mix(c, IM_COL32(0, 0, 0, (c >> IM_COL32_A_SHIFT) & 0xFF), amount);
}

// The colour with its hue turned by [degrees]: toward cyan for a blue, which is how Aero buttons glow.
ImU32 ShiftHue(ImU32 c, float degrees) {
    float h, s, v;
    ImGui::ColorConvertRGBtoHSV(Channel(c, IM_COL32_R_SHIFT) / 255.0f, Channel(c, IM_COL32_G_SHIFT) / 255.0f,
                                Channel(c, IM_COL32_B_SHIFT) / 255.0f, h, s, v);
    h = std::fmod(h + degrees / 360.0f + 1.0f, 1.0f);
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(h, s, v, r, g, b);
    return IM_COL32(static_cast<int>(r * 255), static_cast<int>(g * 255), static_cast<int>(b * 255),
                    (c >> IM_COL32_A_SHIFT) & 0xFF);
}

// --- Presets ---

Theme Make(const char* id, const char* name, Look look, uint32_t top, uint32_t bottom, uint32_t accent,
           bool checker = false, Texture texture = Texture::None) {
    Theme t;
    t.id = id;
    t.name = name;
    t.look = look;
    t.texture = texture;
    t.top = top;
    t.bottom = bottom;
    t.accent = accent;
    t.checker = checker;
    return t;
}

std::vector<Theme> BuildPresets() {
    return {
        Make("classic", "Classic", Look::Flat, 0x222222, 0x3A3A3A, 0x1C5FD1, true),
        Make("pit_lane", "Pit lane", Look::Flat, 0x0C0E11, 0x0C0E11, 0x3DDC84, true),
        Make("aqua_glass", "Aqua glass", Look::Glass, 0x1FA6E8, 0x08407F, 0x3DF2E0),
        Make("frutiger", "Frutiger Aero", Look::Aero, 0x42B0F5, 0xD4F3FF, 0x1E8FF0),
        Make("deep_glass", "Deep sea", Look::Glass, 0x053457, 0x020F22, 0x5CE1E6),
        Make("aurora_glass", "Aurora", Look::Glass, 0x0B1E3A, 0x165C54, 0x9B6BFF),
        Make("sunset_glass", "Sunset glass", Look::Glass, 0x5B2A86, 0xFF9A5C, 0xFFB36B),
        Make("bubble_pop", "Bubble pop", Look::Aero, 0x7FF0E2, 0xC7B8FF, 0xFF8A3D),
        Make("steel", "Brushed steel", Look::Skeuo, 0x2C3036, 0x454B54, 0xFF9F2E, false, Texture::Metal),
        Make("leather", "Leather", Look::Skeuo, 0x3B2A20, 0x5A3E2E, 0xE8B04A, false, Texture::Leather),
        Make("midnight", "Midnight", Look::Flat, 0x0B1226, 0x16284A, 0x5CC8FF),
        Make("sunset", "Sunset", Look::Flat, 0x1E0F1F, 0x40182A, 0xFF8A4C),
        Make("forest", "Forest", Look::Flat, 0x0A1410, 0x133326, 0x7BE495),
        Make("grape", "Grape", Look::Flat, 0x150F24, 0x2D1B50, 0xB69CFF),
        Make("graphite", "Graphite", Look::Flat, 0x141414, 0x2A2A2A, 0xFFC94A),
    };
}

Palette Derive(const Theme& t) {
    Palette p{};
    p.good = Rgba(63, 185, 80);
    p.warn = Rgba(232, 171, 42);
    p.bad = Rgba(248, 81, 73);
    p.badDark = Rgba(110, 34, 34);
    p.bgTop = FromRgb(t.top);
    p.bgBottom = FromRgb(t.bottom);
    if (t.id == "classic") {
        p.classic = true;
        p.checkDark = Rgba(0x22, 0x22, 0x22);
        p.checkLight = Rgba(0x3A, 0x3A, 0x3A);
        p.panel = Rgba(0x3A, 0x3A, 0x3A);
        p.panelHi = Rgba(0x5A, 0x5A, 0x5A);
        p.border = Rgba(0x66, 0x66, 0x66);
        p.text = Rgba(236, 240, 247);
        p.muted = Rgba(0xB4, 0xB4, 0xB4);
        p.accent = Rgba(0x1C, 0x5F, 0xD1);
        p.accentHi = Rgba(0x4F, 0xA6, 0xFF);
        return p;
    }
    p.classic = false;
    ImU32 avg = Mix(p.bgTop, p.bgBottom, 0.5f);
    if (t.hasImage) {
        // Over a picture, the light or dark of the panels follows the picture as the launcher shows
        // it (darkened by [dim]); the colours of the gradient are only a fallback.
        const float seen = (t.luma >= 0.0f ? t.luma : Luminance(avg)) * (1.0f - t.dim);
        p.light = seen > 0.5f;
        avg = p.light ? Rgba(0xE6, 0xEE, 0xF4) : Mix(avg, Rgba(0, 0, 0), 0.6f);
    } else {
        p.light = Luminance(avg) > 0.5f;
    }
    const ImU32 target = p.light ? Rgba(0, 0, 0) : Rgba(255, 255, 255);
    p.checkDark = Mix(avg, Rgba(0, 0, 0), 0.18f);
    p.checkLight = Mix(avg, Rgba(255, 255, 255), 0.10f);
    p.panel = Mix(avg, target, p.light ? 0.05f : 0.12f);
    p.panelHi = Mix(avg, target, p.light ? 0.12f : 0.22f);
    p.border = Mix(avg, target, p.light ? 0.22f : 0.30f);
    p.text = p.light ? Rgba(0x14, 0x17, 0x1C) : Rgba(236, 240, 247);
    p.muted = p.light ? Rgba(0x4A, 0x51, 0x5B) : Rgba(0xB4, 0xB4, 0xB4);
    p.accent = FromRgb(t.accent);
    p.accentHi = Lighten(p.accent, 0.25f);
    return p;
}

Theme g_theme;
Palette g_palette = Derive(g_theme);
ImTextureID g_backgroundTexture = 0;

// --- Drawing helpers ---

// Fills a rounded rectangle with a vertical gradient. Both ends may be translucent; the soft anti-aliased
// edge keeps its fade (the shape is drawn white, so its edge vertices carry the alpha of the fringe).
void GradientRounded(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImDrawFlags flags, ImU32 c0, ImU32 c1) {
    if (b.y <= a.y || b.x <= a.x) {
        return;
    }
    const int start = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, rounding, flags);
    const int end = dl->VtxBuffer.Size;
    const float height = b.y - a.y;
    for (int i = start; i < end; ++i) {
        ImDrawVert& v = dl->VtxBuffer.Data[i];
        const float t = ImClamp((v.pos.y - a.y) / height, 0.0f, 1.0f);
        const ImU32 c = Mix(c0, c1, t);
        const float fringe = static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
        const int alpha = static_cast<int>(static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF) * fringe);
        v.col = (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
    }
}

constexpr ImDrawFlags kTop = ImDrawFlags_RoundCornersTop;
constexpr ImDrawFlags kBottom = ImDrawFlags_RoundCornersBottom;

ImU32 White(float alpha) {
    return Rgba(255, 255, 255, static_cast<int>(ImClamp(alpha, 0.0f, 1.0f) * 255));
}

void DarkGlass(float panelAlpha, bool active, ImU32* top, ImU32* bottom) {
    const float a = ImClamp(panelAlpha * 1.55f + (active ? 0.10f : 0.0f), 0.10f, 0.92f);
    *top = Rgba(16, 26, 40, static_cast<int>(ImMin(a + 0.06f, 0.94f) * 255));
    *bottom = Rgba(10, 18, 30, static_cast<int>(ImMax(a - 0.04f, 0.06f) * 255));
}

void Neutral(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 base, float r, float lw, bool active) {
    const Theme& t = g_theme;
    const Palette& p = g_palette;
    const float h = b.y - a.y;
    const ImVec2 sheenEnd(b.x, a.y + h * 0.55f);
    switch (t.look) {
    case Look::Flat:
        dl->AddRectFilled(a, b, base, r);
        break;
    case Look::Glass: {
        if (p.light) {
            const float al = t.panelAlpha + (active ? 0.12f : 0.0f);
            GradientRounded(dl, a, b, r, 0, White(al + 0.10f), White(ImMax(al - 0.04f, 0.03f)));
        } else {
            ImU32 top, bottom;
            DarkGlass(t.panelAlpha, active, &top, &bottom);
            GradientRounded(dl, a, b, r, 0, top, bottom);
        }
        GradientRounded(dl, a, sheenEnd, r, kTop, White(p.light ? 0.40f : 0.20f), White(0.0f));
        dl->AddRect(a, b, White(p.light ? 0.75f : 0.28f), r, 0, lw);
        break;
    }
    case Look::Aero: {
        if (p.light) {
            GradientRounded(dl, a, b, r, 0, White(active ? 0.90f : 0.80f), White(active ? 0.64f : 0.52f));
        } else {
            ImU32 top, bottom;
            DarkGlass(t.panelAlpha, active, &top, &bottom);
            GradientRounded(dl, a, b, r, 0, top, bottom);
        }
        GradientRounded(dl, a, ImVec2(b.x, a.y + h * 0.42f), r, kTop, White(p.light ? 0.55f : 0.22f), White(0.0f));
        dl->AddRect(a, b, White(p.light ? 0.95f : 0.55f), r, 0, lw);
        break;
    }
    case Look::Skeuo: {
        const ImU32 s = active ? Lighten(base, 0.08f) : base;
        GradientRounded(dl, a, ImVec2(b.x, a.y + h * 0.5f), r, kTop, Lighten(s, 0.16f), s);
        GradientRounded(dl, ImVec2(a.x, a.y + h * 0.5f), b, r, kBottom, s, Darken(s, 0.14f));
        dl->AddRect(a, b, Rgba(0, 0, 0, 150), r, 0, lw);
        const float inset = lw * 1.5f;
        dl->AddLine(ImVec2(a.x + r * 0.6f, a.y + inset), ImVec2(b.x - r * 0.6f, a.y + inset), White(0.38f), lw);
        dl->AddLine(ImVec2(a.x + r * 0.6f, b.y - inset), ImVec2(b.x - r * 0.6f, b.y - inset), Rgba(0, 0, 0, 90), lw);
        if (b.x - a.x > 220.0f && h > 100.0f) {
            // A stitched border, drawn as a faint inset outline.
            dl->AddRect(ImVec2(a.x + 8 * lw, a.y + 8 * lw), ImVec2(b.x - 8 * lw, b.y - 8 * lw), White(0.14f),
                        ImMax(r - 8 * lw, 2.0f), 0, lw);
        }
        break;
    }
    }
}

void Coloured(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 base, float r, float lw, bool active) {
    const Theme& t = g_theme;
    const float h = b.y - a.y;
    const float w = b.x - a.x;
    const ImVec2 mid(b.x, a.y + h * 0.55f);
    switch (t.look) {
    case Look::Flat:
        dl->AddRectFilled(a, b, base, r);
        break;
    case Look::Glass:
        GradientRounded(dl, a, b, r, 0, WithAlpha(Lighten(base, active ? 0.26f : 0.14f), 0.96f),
                        WithAlpha(Darken(base, 0.16f), 0.94f));
        GradientRounded(dl, a, ImVec2(b.x, a.y + h * 0.55f), r, kTop, White(0.26f), White(0.0f));
        dl->AddRect(a, b, White(0.50f), r, 0, lw);
        break;
    case Look::Aero: {
        // Dark and saturated at the top, bright at the bottom: light seen through coloured glass.
        const ImU32 deep = Darken(base, 0.34f);
        const ImU32 glow = Lighten(ShiftHue(base, -14.0f), active ? 0.62f : 0.52f);
        GradientRounded(dl, a, mid, r, kTop, deep, base);
        GradientRounded(dl, ImVec2(a.x, mid.y), b, r, kBottom, base, glow);
        GradientRounded(dl, ImVec2(a.x, b.y - h * 0.45f), b, r, kBottom, White(0.0f), White(0.42f));
        dl->AddRect(a, b, Darken(base, 0.50f), r, 0, lw * 1.6f);
        const float in = lw * 1.6f;
        dl->AddRect(ImVec2(a.x + in, a.y + in), ImVec2(b.x - in, b.y - in), White(0.55f), ImMax(r - in, 0.0f), 0, lw * 0.8f);
        const float side = w * 0.075f;
        GradientRounded(dl, ImVec2(a.x + side, a.y + h * 0.07f), ImVec2(b.x - side, a.y + h * 0.50f),
                        ImMin(h * 0.22f, r * 0.85f), 0, White(0.78f), White(0.16f));
        break;
    }
    case Look::Skeuo: {
        const ImU32 s = active ? Lighten(base, 0.10f) : base;
        GradientRounded(dl, a, mid, r, kTop, Lighten(s, 0.42f), s);
        GradientRounded(dl, ImVec2(a.x, mid.y), b, r, kBottom, s, Darken(s, 0.30f));
        dl->AddRect(a, b, Darken(base, 0.62f), r, 0, lw * 1.6f);
        const float inset = lw * 2.4f;
        dl->AddLine(ImVec2(a.x + r * 0.6f, a.y + inset), ImVec2(b.x - r * 0.6f, a.y + inset), White(0.50f), lw);
        dl->AddLine(ImVec2(a.x + r * 0.6f, b.y - inset), ImVec2(b.x - r * 0.6f, b.y - inset), Rgba(0, 0, 0, 115), lw);
        break;
    }
    }
}

// --- A tiny JSON reader: top-level scalar values only (the theme file's settings) ---

struct Scalars {
    std::map<std::string, std::string> values;
};

void SkipSpace(const std::string& s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        ++i;
    }
}

bool ReadString(const std::string& s, size_t& i, std::string* out) {
    if (i >= s.size() || s[i] != '"') {
        return false;
    }
    ++i;
    std::string value;
    while (i < s.size() && s[i] != '"') {
        if (s[i] == '\\' && i + 1 < s.size()) {
            ++i;
            value += s[i] == 'n' ? '\n' : s[i];
        } else {
            value += s[i];
        }
        ++i;
    }
    if (i >= s.size()) {
        return false;
    }
    ++i;
    *out = value;
    return true;
}

// Skips an array or object, including strings that contain brackets.
bool SkipNested(const std::string& s, size_t& i) {
    int depth = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '"') {
            std::string ignore;
            if (!ReadString(s, i, &ignore)) {
                return false;
            }
            continue;
        }
        if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            --depth;
            if (depth == 0) {
                ++i;
                return true;
            }
        }
        ++i;
    }
    return false;
}

bool ReadScalars(const std::string& s, Scalars* out) {
    size_t i = 0;
    SkipSpace(s, i);
    if (i >= s.size() || s[i] != '{') {
        return false;
    }
    ++i;
    while (true) {
        SkipSpace(s, i);
        if (i < s.size() && s[i] == '}') {
            return true;
        }
        std::string key;
        if (!ReadString(s, i, &key)) {
            return false;
        }
        SkipSpace(s, i);
        if (i >= s.size() || s[i] != ':') {
            return false;
        }
        ++i;
        SkipSpace(s, i);
        if (i >= s.size()) {
            return false;
        }
        if (s[i] == '"') {
            std::string value;
            if (!ReadString(s, i, &value)) {
                return false;
            }
            out->values[key] = value;
        } else if (s[i] == '[' || s[i] == '{') {
            if (!SkipNested(s, i)) {
                return false;
            }
        } else {
            const size_t start = i;
            while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ' ' && s[i] != '\n' && s[i] != '\r') {
                ++i;
            }
            out->values[key] = s.substr(start, i - start);
        }
        SkipSpace(s, i);
        if (i < s.size() && s[i] == ',') {
            ++i;
        }
    }
}

bool ParseHex(const std::string& text, uint32_t* out) {
    std::string d = text;
    if (!d.empty() && d[0] == '#') {
        d.erase(0, 1);
    }
    if (d.size() != 6) {
        return false;
    }
    uint32_t v = 0;
    for (char c : d) {
        v <<= 4;
        if (c >= '0' && c <= '9') {
            v |= static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            v |= static_cast<uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            v |= static_cast<uint32_t>(c - 'A' + 10);
        } else {
            return false;
        }
    }
    *out = v;
    return true;
}

float Number(const Scalars& s, const char* key, float fallback, float lo, float hi) {
    const auto it = s.values.find(key);
    if (it == s.values.end()) {
        return fallback;
    }
    char* end = nullptr;
    const float v = std::strtof(it->second.c_str(), &end);
    if (end == it->second.c_str() || !std::isfinite(v)) {
        return fallback;
    }
    return ImClamp(v, lo, hi);
}

bool Base64Decode(const std::string& in, std::vector<unsigned char>* out) {
    static int table[256];
    static bool ready = false;
    if (!ready) {
        for (int& v : table) v = -1;
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) table[static_cast<unsigned char>(a[i])] = i;
        ready = true;
    }
    out->clear();
    out->reserve(in.size() / 4 * 3);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char ch : in) {
        if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ') {
            continue;
        }
        const int v = table[ch];
        if (v < 0) {
            return false;
        }
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out->push_back(static_cast<unsigned char>((acc >> bits) & 0xFF));
        }
    }
    return !out->empty();
}

const char* LookId(Look l) {
    switch (l) {
    case Look::Glass: return "glass";
    case Look::Aero: return "aero";
    case Look::Skeuo: return "skeuo";
    default: return "flat";
    }
}

const char* TextureId(Texture t) {
    switch (t) {
    case Texture::Metal: return "metal";
    case Texture::Leather: return "leather";
    default: return "none";
    }
}

}  // namespace

ImU32 Mix(ImU32 a, ImU32 b, float amount) {
    amount = ImClamp(amount, 0.0f, 1.0f);
    auto lerp = [&](int shift) {
        const float x = static_cast<float>((a >> shift) & 0xFF);
        const float y = static_cast<float>((b >> shift) & 0xFF);
        return static_cast<ImU32>(ImClamp(x + (y - x) * amount, 0.0f, 255.0f) + 0.5f) & 0xFF;
    };
    return (lerp(IM_COL32_R_SHIFT) << IM_COL32_R_SHIFT) | (lerp(IM_COL32_G_SHIFT) << IM_COL32_G_SHIFT) |
           (lerp(IM_COL32_B_SHIFT) << IM_COL32_B_SHIFT) | (lerp(IM_COL32_A_SHIFT) << IM_COL32_A_SHIFT);
}

ImU32 TextOn(ImU32 base) {
    return Luminance(base) > 0.62f ? Rgba(0x14, 0x17, 0x1C) : Rgba(255, 255, 255);
}

ImU32 WithAlpha(ImU32 colour, float alpha) {
    return (colour & ~IM_COL32_A_MASK) |
           (static_cast<ImU32>(ImClamp(alpha, 0.0f, 1.0f) * 255.0f) << IM_COL32_A_SHIFT);
}

const std::vector<Theme>& Presets() {
    static const std::vector<Theme> presets = BuildPresets();
    return presets;
}

const Theme& Current() {
    return g_theme;
}

const Palette& Colors() {
    return g_palette;
}

void Use(const Theme& theme) {
    g_theme = theme;
    g_palette = Derive(g_theme);
}

bool ParseThemeJson(const std::string& text, Theme* out) {
    Scalars s;
    if (!ReadScalars(text, &s)) {
        return false;
    }
    const auto format = s.values.find("format");
    if (format == s.values.end() || format->second != "driftdroid-theme") {
        return false;
    }
    Theme t;
    t.id = "file";
    const auto name = s.values.find("name");
    t.name = name != s.values.end() && !name->second.empty() ? name->second.substr(0, 40) : "Theme file";
    const auto look = s.values.find("look");
    t.look = Look::Flat;
    if (look != s.values.end()) {
        if (look->second == "glass") t.look = Look::Glass;
        else if (look->second == "aero") t.look = Look::Aero;
        else if (look->second == "skeuo") t.look = Look::Skeuo;
    }
    const auto texture = s.values.find("texture");
    if (texture != s.values.end()) {
        if (texture->second == "metal") t.texture = Texture::Metal;
        else if (texture->second == "leather") t.texture = Texture::Leather;
    }
    for (auto [key, target] : {std::pair<const char*, uint32_t*>{"top", &t.top}, {"bottom", &t.bottom}, {"accent", &t.accent}}) {
        const auto it = s.values.find(key);
        uint32_t v;
        if (it != s.values.end() && ParseHex(it->second, &v)) {
            *target = v;
        }
    }
    const auto pattern = s.values.find("pattern");
    t.checker = pattern != s.values.end() && pattern->second == "checker";
    const auto image = s.values.find("image");
    t.hasImage = image != s.values.end() && image->second.size() > 64;
    t.dim = Number(s, "dim", 0.35f, 0.0f, 0.9f);
    t.luma = Number(s, "luma", -1.0f, -1.0f, 1.0f);
    t.angle = Number(s, "angle", 90.0f, 0.0f, 360.0f);
    t.panelAlpha = Number(s, "panelAlpha", 0.30f, 0.12f, 0.85f);
    t.cornerScale = Number(s, "cornerScale", 1.0f, 0.5f, 1.8f);
    *out = t;
    return true;
}

std::string ToJson(const Theme& t) {
    char buffer[768];
    std::snprintf(buffer, sizeof(buffer),
                  "{\n \"format\": \"driftdroid-theme\",\n \"version\": 1,\n \"name\": \"%s\",\n \"look\": \"%s\",\n"
                  " \"texture\": \"%s\",\n \"top\": \"#%06X\",\n \"bottom\": \"#%06X\",\n \"accent\": \"#%06X\",\n"
                  " \"angle\": %.0f,\n \"panelAlpha\": %.3f,\n \"cornerScale\": %.3f,\n \"pattern\": \"%s\"\n}\n",
                  t.name.c_str(), LookId(t.look), TextureId(t.texture), t.top & 0xFFFFFF, t.bottom & 0xFFFFFF,
                  t.accent & 0xFFFFFF, t.angle, t.panelAlpha, t.cornerScale, t.checker ? "checker" : "none");
    return buffer;
}

bool LoadFile(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream text;
    text << in.rdbuf();
    const std::string data = text.str();
    if (data.size() > 6'000'000) {
        return false;
    }
    Theme t;
    if (!ParseThemeJson(data, &t)) {
        return false;
    }
    // A saved choice of a built-in preset keeps that preset's id (so Classic keeps its exact palette).
    t.sourceFile = path;
    for (const Theme& p : Presets()) {
        if (!t.hasImage && p.name == t.name && p.look == t.look && p.top == t.top && p.bottom == t.bottom && p.accent == t.accent) {
            t.id = p.id;
            break;
        }
    }
    Use(t);
    return true;
}

bool SaveFile(const char* path) {
    if (g_theme.hasImage && !g_theme.sourceFile.empty()) {
        // The picture lives only in the theme file it came from, so the saved choice is a copy of it.
        if (g_theme.sourceFile == path) {
            return true;
        }
        std::ifstream in(g_theme.sourceFile, std::ios::binary);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!in || !out) {
            return false;
        }
        out << in.rdbuf();
        return static_cast<bool>(out);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << ToJson(g_theme);
    return static_cast<bool>(out);
}

bool DecodeImage(const unsigned char* bytes, size_t size, int64_t maxPixels, std::vector<unsigned char>* rgba, int* width, int* height) {
    int w = 0, h = 0, comp = 0;
    if (size == 0 || size > 0x7FFFFFFF ||
        !stbi_info_from_memory(bytes, static_cast<int>(size), &w, &h, &comp) || w <= 0 || h <= 0 ||
        static_cast<int64_t>(w) * h > maxPixels) {
        return false;
    }
    unsigned char* src = stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, &comp, 4);
    if (src == nullptr) {
        return false;
    }
    rgba->assign(src, src + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(src);
    *width = w;
    *height = h;
    return true;
}

bool LoadBackgroundPixels(const std::string& themeFile, std::vector<unsigned char>* rgba, int* width, int* height) {
    if (themeFile.empty()) {
        return false;
    }
    std::ifstream in(themeFile, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream text;
    text << in.rdbuf();
    Scalars s;
    if (!ReadScalars(text.str(), &s)) {
        return false;
    }
    const auto it = s.values.find("image");
    std::vector<unsigned char> bytes;
    if (it == s.values.end() || !Base64Decode(it->second, &bytes)) {
        return false;
    }
    s.values.clear();
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp) || w <= 0 || h <= 0 ||
        static_cast<int64_t>(w) * h > 40'000'000) {
        return false;
    }
    unsigned char* src = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    if (src == nullptr) {
        return false;
    }
    bytes.clear();
    bytes.shrink_to_fit();
    // Fill a 1280x720 frame: scale to cover, crop the middle, average the source pixels under each
    // output pixel so a big photo shrinks smoothly.
    constexpr int kW = 1280, kH = 720;
    const float scale = std::max(static_cast<float>(kW) / static_cast<float>(w), static_cast<float>(kH) / static_cast<float>(h));
    const float cropX = (static_cast<float>(w) * scale - kW) * 0.5f;
    const float cropY = (static_cast<float>(h) * scale - kH) * 0.5f;
    rgba->assign(static_cast<size_t>(kW) * kH * 4, 255);
    for (int y = 0; y < kH; ++y) {
        const int y0 = std::clamp(static_cast<int>((static_cast<float>(y) + cropY) / scale), 0, h - 1);
        const int y1 = std::clamp(static_cast<int>(std::ceil((static_cast<float>(y + 1) + cropY) / scale)), y0 + 1, h);
        for (int x = 0; x < kW; ++x) {
            const int x0 = std::clamp(static_cast<int>((static_cast<float>(x) + cropX) / scale), 0, w - 1);
            const int x1 = std::clamp(static_cast<int>(std::ceil((static_cast<float>(x + 1) + cropX) / scale)), x0 + 1, w);
            uint32_t sum[3] = {0, 0, 0};
            for (int sy = y0; sy < y1; ++sy) {
                const unsigned char* row = src + (static_cast<size_t>(sy) * w + x0) * 4;
                for (int sx = x0; sx < x1; ++sx, row += 4) {
                    sum[0] += row[0];
                    sum[1] += row[1];
                    sum[2] += row[2];
                }
            }
            const uint32_t n = static_cast<uint32_t>((x1 - x0) * (y1 - y0));
            unsigned char* d = rgba->data() + (static_cast<size_t>(y) * kW + x) * 4;
            d[0] = static_cast<unsigned char>(sum[0] / n);
            d[1] = static_cast<unsigned char>(sum[1] / n);
            d[2] = static_cast<unsigned char>(sum[2] / n);
        }
    }
    stbi_image_free(src);
    *width = kW;
    *height = kH;
    return true;
}

void SetBackgroundTexture(ImTextureID texture) {
    g_backgroundTexture = texture;
}

const std::string& SourceFile() {
    return g_theme.sourceFile;
}

void DrawBackdrop(ImDrawList* dl, ImVec2 size, float seconds, float scale) {
    const Palette& p = g_palette;
    if (g_theme.hasImage && g_backgroundTexture != 0) {
        dl->AddImage(g_backgroundTexture, ImVec2(0, 0), size);
        dl->AddRectFilled(ImVec2(0, 0), size, Rgba(0, 0, 0, static_cast<int>(g_theme.dim * 255.0f)));
        return;
    }
    if (g_theme.checker) {
        const float tile = 42.0f * scale;
        const float period = tile * 2.0f;
        const float offX = std::fmod(seconds * 0.1f * tile, period);
        const float offY = std::fmod(seconds * 0.1f * tile * 0.6f, period);
        dl->AddRectFilled(ImVec2(0, 0), size, p.checkDark);
        // Anti-aliased polygons, not plain rectangles: a rectangle's edge snaps to whole pixels and
        // at this speed the pattern would creep forward in visible single-pixel jumps.
        const ImDrawListFlags saved = dl->Flags;
        dl->Flags |= ImDrawListFlags_AntiAliasedFill;
        int row = 0;
        for (float y = offY - period; y < size.y; y += tile, ++row) {
            for (float x = offX - period + ((row & 1) != 0 ? tile : 0.0f); x < size.x; x += period) {
                dl->PathRect(ImVec2(x, y), ImVec2(x + tile, y + tile));
                dl->PathFillConvex(p.checkLight);
            }
        }
        dl->Flags = saved;
        return;
    }
    // The gradient, in the four directions the theme file allows.
    const float a = g_theme.angle;
    ImU32 tl = p.bgTop, tr = p.bgTop, bl = p.bgBottom, br = p.bgBottom;
    if (a < 22.5f || a >= 337.5f) {  // left to right
        tl = bl = p.bgTop;
        tr = br = p.bgBottom;
    } else if (a < 67.5f) {  // diagonal down and right
        tl = p.bgTop;
        br = p.bgBottom;
        tr = bl = Mix(p.bgTop, p.bgBottom, 0.5f);
    } else if (a < 112.5f) {  // top to bottom
    } else if (a < 157.5f) {  // diagonal down and left
        tr = p.bgTop;
        bl = p.bgBottom;
        tl = br = Mix(p.bgTop, p.bgBottom, 0.5f);
    }
    dl->AddRectFilledMultiColor(ImVec2(0, 0), size, tl, tr, br, bl);
}

void FillSurface(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 base, float rounding, bool coloured, bool active) {
    const float r = ImMin(rounding * g_theme.cornerScale * (g_theme.look == Look::Aero ? 1.5f : 1.0f), (b.y - a.y) * 0.5f);
    const float lw = ImMax(1.5f, rounding * 0.07f);
    if (coloured) {
        Coloured(dl, a, b, base, r, lw, active);
    } else {
        Neutral(dl, a, b, base, r, lw, active);
    }
}

}  // namespace SwitchTheme
