// DriftDroid's Switch launcher: install the game (pick and unpack a disc image) and browse the SD
// card. Runs on aurora's frame loop after the graphics start and before the guest does, drawing
// with ImGui and the Switch system fonts. Layout is in 1280x720 reference units scaled to the
// actual surface, so docked (1080p) and handheld (720p) look the same.
#if defined(__SWITCH__)

#include "i18n.h"
#include "switch_launcher.h"

#include <switch.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "boot_banner.h"
extern "C" void AuroraSwitchRestoreControllers();  // aurora-main/lib/switch/input_switch.cpp
#include "retro_pack_state.h"
#include "retro_rewind_download.h"
#include "runtime_config.h"
#include "runtime_product.h"
#include "switch_images.h"
#include "switch_mii_data.h"
#include "switch_mii_face.h"
#include "switch_mods.h"
#include "switch_net.h"
#include <mbedtls/md5.h>
#include "switch_theme.h"
#include "switch_rom_import.h"
#include "zip_extract.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using SwitchImport::DataState;
using SwitchImport::DiscImage;

// Defined only in DriftDroid Builder builds (tools/pc-builder/DriftDroidBuilder/Builder.cs).
extern "C" __attribute__((weak)) const char* RuntimeBuiltRetroCodeSha256();

namespace {

// ---------------------------------------------------------------------------------------------
// Fonts
// ---------------------------------------------------------------------------------------------

// The font is baked large and drawn at whatever size is asked for, so one atlas serves both the
// launcher (explicit pixel sizes) and the in-game settings panel (scaled down below).
constexpr float kFontBakePx = 40.0f;
constexpr float kInGameFontScale = 0.4f;  // 16 px: close to the old default font's size
bool g_haveButtonGlyphs = false;

// ---------------------------------------------------------------------------------------------
// Look
// ---------------------------------------------------------------------------------------------

// Palette of the Android launcher (ModePickerActivity.kt): a dark grey checkerboard, grey utility
// buttons and Wii-menu blue for the main action.

inline const SwitchTheme::Palette& Pal() { return SwitchTheme::Colors(); }

enum class Tone { Primary, Normal, Danger };

// Per-frame drawing context in reference space.
struct Ctx {
    ImDrawList* dl = nullptr;
    ImFont* font = nullptr;
    float s = 1.0f;      // reference unit -> pixels
    float ox = 0.0f;     // horizontal centring offset (the layout is 16:9)
    ImVec2 display{};
    ImVec2 P(float x, float y) const { return ImVec2(ox + x * s, y * s); }
    ImVec2 Sz(float w, float h) const { return ImVec2(w * s, h * s); }
};
Ctx g;

// ---------------------------------------------------------------------------------------------
// Input. The launcher does its own navigation (ImGui's gamepad navigation is switched off while it
// is open): the D-pad or left stick moves the highlight, A activates, B goes back.
// ---------------------------------------------------------------------------------------------

enum Dir { kUp, kDown, kLeft, kRight };

struct PadInput {
    bool dpad[4] = {};
    bool stick[4] = {};
    bool held[4] = {};
    bool edge[4] = {};
    Clock::time_point nextRepeat[4] = {};
    bool aEdge = false;
    bool bEdge = false;
    bool xEdge = false;
    bool yEdge = false;
    bool lEdge = false;
    bool rEdge = false;
    bool plusEdge = false;
    // Resolved once per frame.
    int moveX = 0;
    int moveY = 0;
    bool activate = false;
    bool back = false;
    bool x = false;
    bool y = false;
    bool prevTab = false;
    bool nextTab = false;
    bool plus = false;
    int touchSteps = 0;  // list rows to move because a finger dragged up or down (+ = down)
    // Presses in the first moment after start are ignored: A is usually still held from hbmenu.
    Clock::time_point armedAt{};
};
PadInput g_in;

// Touch screen: SDL finger events become ImGui mouse events (so every button answers a tap) and a drag
// up or down moves the highlight through a list. Sliders switch the scrolling off while dragged.
struct TouchState {
    bool down = false;
    float lastY = 0.0f;
    float carry = 0.0f;
    bool scrolling = false;
    float startX = 0.0f, startY = 0.0f;
};
TouchState g_touch;
bool g_touchNoScroll = false;

void UpdateHeld(Dir d) {
    const bool now = g_in.dpad[d] || g_in.stick[d];
    if (now && !g_in.held[d]) {
        g_in.edge[d] = true;
    }
    g_in.held[d] = now;
}

// One finger: kind 0 = down, 1 = move, 2 = up; nx and ny run 0..1 across the screen.
void TouchEvent(int kind, float nx, float ny) {
    ImGuiIO& io = ImGui::GetIO();
    const float x = nx * io.DisplaySize.x;
    const float y = ny * io.DisplaySize.y;
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    if (kind == 0) {
        g_touch = TouchState{};
        g_touch.down = true;
        g_touch.lastY = y;
        g_touch.startX = x;
        g_touch.startY = y;
        io.AddMousePosEvent(x, y);
        io.AddMouseButtonEvent(0, true);
    } else if (kind == 1) {
        io.AddMousePosEvent(x, y);
        if (g_touch.down && !g_touchNoScroll) {
            const float unit = std::max(0.25f, io.DisplaySize.y / 720.0f);
            g_touch.carry += y - g_touch.lastY;
            if (g_touch.scrolling || std::fabs(y - g_touch.startY) > 28.0f * unit) {
                g_touch.scrolling = true;
                const float row = 78.0f * unit;
                while (g_touch.carry > row) {
                    g_touch.carry -= row;
                    --g_in.touchSteps;  // finger down = content down = highlight up
                }
                while (g_touch.carry < -row) {
                    g_touch.carry += row;
                    ++g_in.touchSteps;
                }
            }
        }
        g_touch.lastY = y;
    } else {
        io.AddMousePosEvent(x, y);
        io.AddMouseButtonEvent(0, false);
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        g_touch.down = false;
    }
}

// SDL has no touch screen driver on the Switch, so the screen is read here through libnx.
// Handheld mode only; the panel reports 1280 x 720 whatever the output size.
void PollTouchScreen() {
    static bool inited = false;
    static bool touching = false;
    static u32 fingerId = 0;
    static float lastNx = 0.0f, lastNy = 0.0f;
    if (!inited) {
        hidInitializeTouchScreen();
        inited = true;
    }
    HidTouchScreenState state{};
    hidGetTouchScreenStates(&state, 1);
    // Follow the finger that started the touch; ignore the others.
    int pick = -1;
    for (int i = 0; i < state.count; ++i) {
        if (!touching || state.touches[i].finger_id == fingerId) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        if (touching) {
            touching = false;
            TouchEvent(2, lastNx, lastNy);
        }
        return;
    }
    lastNx = state.touches[pick].x / 1280.0f;
    lastNy = state.touches[pick].y / 720.0f;
    if (!touching) {
        touching = true;
        fingerId = state.touches[pick].finger_id;
        TouchEvent(0, lastNx, lastNy);
    } else {
        TouchEvent(1, lastNx, lastNy);
    }
}

// Called for every SDL event while the launcher is open.
void FeedInput(const SDL_Event& event) {
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        switch (event.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: g_in.dpad[kUp] = down; UpdateHeld(kUp); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: g_in.dpad[kDown] = down; UpdateHeld(kDown); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: g_in.dpad[kLeft] = down; UpdateHeld(kLeft); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: g_in.dpad[kRight] = down; UpdateHeld(kRight); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: if (down) g_in.aEdge = true; break;  // A
        case SDL_GAMEPAD_BUTTON_EAST: if (down) g_in.bEdge = true; break;   // B
        case SDL_GAMEPAD_BUTTON_WEST: if (down) g_in.xEdge = true; break;   // X
        case SDL_GAMEPAD_BUTTON_NORTH: if (down) g_in.yEdge = true; break;  // Y
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: if (down) g_in.lEdge = true; break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: if (down) g_in.rEdge = true; break;
        case SDL_GAMEPAD_BUTTON_START: if (down) g_in.plusEdge = true; break;
        default: break;
        }
    } else if (event.type == SDL_EVENT_FINGER_DOWN) {
        TouchEvent(0, event.tfinger.x, event.tfinger.y);
    } else if (event.type == SDL_EVENT_FINGER_MOTION) {
        TouchEvent(1, event.tfinger.x, event.tfinger.y);
    } else if (event.type == SDL_EVENT_FINGER_UP) {
        TouchEvent(2, event.tfinger.x, event.tfinger.y);
    } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
               (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)) {
        // Hysteresis so a stick resting near the threshold does not flutter.
        constexpr int kOn = 18000;
        constexpr int kOff = 11000;
        const int v = event.gaxis.value;
        const bool horizontal = event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
        const Dir negative = horizontal ? kLeft : kUp;
        const Dir positive = horizontal ? kRight : kDown;
        g_in.stick[negative] = g_in.stick[negative] ? v < -kOff : v < -kOn;
        g_in.stick[positive] = g_in.stick[positive] ? v > kOff : v > kOn;
        UpdateHeld(negative);
        UpdateHeld(positive);
    }
}

// Turns this frame's presses (and held-key repeats) into one move and the A/B flags.
void ResolveInput() {
    const auto now = Clock::now();
    g_in.moveX = 0;
    g_in.moveY = 0;
    const bool armed = now >= g_in.armedAt;
    for (int d = 0; d < 4; ++d) {
        bool step = false;
        if (g_in.edge[d]) {
            step = true;
            g_in.nextRepeat[d] = now + std::chrono::milliseconds(380);
        } else if (g_in.held[d] && now >= g_in.nextRepeat[d]) {
            step = true;
            g_in.nextRepeat[d] = now + std::chrono::milliseconds(90);
        }
        g_in.edge[d] = false;
        if (!step || !armed) {
            continue;
        }
        switch (d) {
        case kUp: --g_in.moveY; break;
        case kDown: ++g_in.moveY; break;
        case kLeft: --g_in.moveX; break;
        default: ++g_in.moveX; break;
        }
    }
    if (g_in.touchSteps != 0 && armed) {
        g_in.moveY += g_in.touchSteps > 0 ? 1 : -1;
        g_in.touchSteps += g_in.touchSteps > 0 ? -1 : 1;
    }
    g_in.activate = armed && g_in.aEdge;
    g_in.back = armed && g_in.bEdge;
    g_in.x = armed && g_in.xEdge;
    g_in.y = armed && g_in.yEdge;
    g_in.prevTab = armed && g_in.lEdge;
    g_in.nextTab = armed && g_in.rEdge;
    g_in.plus = armed && g_in.plusEdge;
    g_in.lEdge = false;
    g_in.rEdge = false;
    g_in.plusEdge = false;
    g_in.aEdge = false;
    g_in.bEdge = false;
    g_in.xEdge = false;
    g_in.yEdge = false;
}

// Every launcher text goes through these two: the width and the drawing both use the translation, so
// centred and right-aligned text stays aligned (a text with no translation is shown as written).
float TextWidth(float px, const char* text) {
    return g.font->CalcTextSizeA(px * g.s, FLT_MAX, 0.0f, i18n::Tr(text)).x;
}

void Text(float x, float y, float px, ImU32 color, const char* text) {
    g.dl->AddText(g.font, px * g.s, g.P(x, y), color, i18n::Tr(text));
}

// A translated sentence with %s / %d filled in; the key is the English format string.
template <typename... Args>
std::string Fmt(const char* key, Args... args) {
    char buf[600];
    std::snprintf(buf, sizeof(buf), i18n::Tr(key), args...);
    return buf;
}

// Text that shrinks to fit maxWidth (reference units) instead of running past the edge of its panel.
void TextFit(float x, float y, float px, ImU32 color, const char* text, float maxWidth) {
    const float width = TextWidth(px, text) / g.s;
    if (width > maxWidth) {
        const float scaled = std::max(14.0f, px * maxWidth / width);
        Text(x, y + (px - scaled) * 0.5f, scaled, color, text);
        return;
    }
    Text(x, y, px, color, text);
}

void TextCentered(float centerX, float y, float px, ImU32 color, const char* text) {
    Text(centerX - TextWidth(px, text) / g.s * 0.5f, y, px, color, text);
}

void TextRight(float rightX, float y, float px, ImU32 color, const char* text) {
    Text(rightX - TextWidth(px, text) / g.s, y, px, color, text);
}

// Shortens text with "..." so it fits maxWidth (reference units). keepEnd keeps the tail of a path.
std::string Fit(float px, const std::string& text, float maxWidth, bool keepEnd) {
    if (TextWidth(px, text.c_str()) / g.s <= maxWidth) {
        return text;
    }
    std::string s = text;
    while (s.size() > 4) {
        if (keepEnd) {
            size_t cut = 1;
            while (cut < s.size() && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
                ++cut;
            }
            s.erase(0, cut);
        } else {
            size_t end = s.size() - 1;
            while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) {
                --end;
            }
            s.erase(end);
        }
        const std::string candidate = keepEnd ? "..." + s : s + "...";
        if (TextWidth(px, candidate.c_str()) / g.s <= maxWidth) {
            return candidate;
        }
    }
    return keepEnd ? "..." + s : s + "...";
}

std::string FormatBytes(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1'000'000'000ull) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / 1e9);
    } else if (bytes >= 1'000'000ull) {
        std::snprintf(buf, sizeof(buf), "%.0f MB", static_cast<double>(bytes) / 1e6);
    } else if (bytes >= 1'000ull) {
        std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1e3);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string ShortPath(const std::string& path) {
    return path.rfind("sdmc:", 0) == 0 ? path.substr(5) : path;
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// Nintendo's controller glyphs live in the system "extended" font; without it, plain letters.
const char* Glyph(char button) {
    if (g_haveButtonGlyphs) {
        switch (button) {
        case 'A': return "\xEE\x83\xA0";
        case 'B': return "\xEE\x83\xA1";
        case 'X': return "\xEE\x83\xA2";
        case 'Y': return "\xEE\x83\xA3";
        case 'L': return "\xEE\x83\xA4";
        case 'R': return "\xEE\x83\xA5";
        case '+': return "\xEE\x83\xAF";
        default: break;
        }
    }
    static char fallback[2][2] = {};
    fallback[0][0] = button;
    return fallback[0];
}

// ---------------------------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------------------------

// The launcher's background: by default the Android launcher's dark checkerboard drifting slowly down
// and to the right; a theme may replace it with a gradient (see switch_theme.cpp).
bool g_backgroundDirty = true;  // the theme changed: look at its picture again

// Decodes the picture of a theme file on a worker thread (a big photo takes seconds on the console) and
// uploads it from the main thread when it is ready. The texture cannot be freed, so the number of
// different pictures per session is capped. Called every frame; cheap when nothing is happening.
void RefreshThemeBackground() {
    static std::string uploadedFrom;
    static ImTextureID uploadedTexture = 0;
    static int uploads = 0;
    static std::thread worker;
    static std::atomic<int> state{0};  // 0 idle, 1 decoding, 2 finished
    static std::string decoding;       // the source file the worker is reading
    static std::vector<unsigned char> pixels;
    static int width = 0, height = 0;
    static bool decoded = false;

    const SwitchTheme::Theme& theme = SwitchTheme::Current();
    if (state.load(std::memory_order_acquire) == 2) {
        worker.join();
        state.store(0, std::memory_order_relaxed);
        if (decoded && uploads < 6) {
            ++uploads;
            uploadedTexture = aurora_imgui_add_texture(static_cast<uint32_t>(width), static_cast<uint32_t>(height), pixels.data());
            uploadedFrom = decoding;
        }
        std::vector<unsigned char>().swap(pixels);
        g_backgroundDirty = true;  // maybe the theme changed while the worker ran
    }
    if (!g_backgroundDirty || state.load(std::memory_order_relaxed) == 1) {
        return;
    }
    g_backgroundDirty = false;
    if (!theme.hasImage) {
        SwitchTheme::SetBackgroundTexture(0);
        return;
    }
    if (uploadedTexture != 0 && uploadedFrom == theme.sourceFile) {
        SwitchTheme::SetBackgroundTexture(uploadedTexture);
        return;
    }
    SwitchTheme::SetBackgroundTexture(0);  // the gradient shows until the picture is ready
    if (uploads >= 6) {
        return;
    }
    decoding = theme.sourceFile;
    decoded = false;
    state.store(1, std::memory_order_relaxed);
    worker = std::thread([] {
        int w = 0, h = 0;
        std::vector<unsigned char> out;
        // `decoding` is not touched by the main thread while the worker runs.
        decoded = SwitchTheme::LoadBackgroundPixels(decoding, &out, &w, &h);
        if (decoded) {
            pixels = std::move(out);
            width = w;
            height = h;
        }
        state.store(2, std::memory_order_release);
    });
}

void DrawBackground() {
    RefreshThemeBackground();
    static const Clock::time_point start = Clock::now();
    const float seconds = std::chrono::duration<float>(Clock::now() - start).count();
    SwitchTheme::DrawBackdrop(g.dl, g.display, seconds, g.s);
}

// Banner art shared with the Android launcher (res/drawable-*), resized and stored as raw RGBA so
// no image decoder is needed here.
struct Art {
    ImTextureID texture = 0;
    uint32_t width;
    uint32_t height;
    const unsigned char* pixels;
};
constexpr unsigned char kLogoPixels[] = {
#embed "../assets/switch_launcher/logo_720x134.rgba"
};
constexpr unsigned char kBaseBannerPixels[] = {
#embed "../assets/switch_launcher/channel_mkwii_840x192.rgba"
};
constexpr unsigned char kRetroBannerPixels[] = {
#embed "../assets/switch_launcher/channel_retro_rewind_840x192.rgba"
};
Art g_logo{0, 720, 134, kLogoPixels};
Art g_baseBanner{0, 840, 192, kBaseBannerPixels};
Art g_retroBanner{0, 840, 192, kRetroBannerPixels};

// The logos of the Builder's other mods, on a banner of the same shape.
constexpr unsigned char kItemFeverBannerPixels[] = {
#embed "../assets/switch_launcher/channel_item_fever_840x192.rgba"
};
constexpr unsigned char kDeluxeBannerPixels[] = {
#embed "../assets/switch_launcher/channel_mkw_deluxe_840x192.rgba"
};
Art g_itemFeverBanner{0, 840, 192, kItemFeverBannerPixels};
Art g_deluxeBanner{0, 840, 192, kDeluxeBannerPixels};

Art& ModBanner(const ModProduct::Mod& mod) {
    return std::string_view(mod.id) == "item-fever" ? g_itemFeverBanner : g_deluxeBanner;
}

ImTextureID ArtTexture(Art& art) {
    if (art.texture == 0) {
        art.texture = aurora_imgui_add_texture(art.width, art.height, art.pixels);
    }
    return art.texture;
}

// Title block shared by every screen.
bool g_tabbed = false;
float g_subtitleX = 64;  // the tab bar is showing: the page title is the tab, only its subtitle is drawn

void DrawHeader(const char* title, const char* subtitle) {
    if (g_tabbed) {
        if (subtitle != nullptr && subtitle[0] != 0) {
            Text(g_subtitleX, 92, 20, Pal().muted, subtitle);
        }
        return;
    }
    Text(64, 40, 40, Pal().text, title);
    g.dl->AddRectFilled(g.P(64, 94), g.P(64 + 56, 98), Pal().accent, 2.0f * g.s);
    if (subtitle != nullptr && subtitle[0] != 0) {
        Text(64, 106, 22, Pal().muted, subtitle);
    }
}

struct Hint {
    char button;
    const char* label;
};

void DrawFooter(const std::vector<Hint>& hints, const std::string& rightText) {
    g.dl->AddLine(g.P(64, 650), g.P(1216, 650), Pal().border, 1.0f * g.s);
    float x = 64;
    std::vector<Hint> all = hints;
    if (g_tabbed) {
        all.push_back({'L', "Tabs"});
        all.push_back({'+', "Theme"});
    }
    int hintIndex = 0;
    for (const Hint& hint : all) {
        const float startX = x;
        Text(x, 664, 26, Pal().text, Glyph(hint.button));
        x += TextWidth(26, Glyph(hint.button)) / g.s + 10;
        Text(x, 667, 20, Pal().muted, hint.label);
        x += TextWidth(20, hint.label) / g.s + 34;
        // A tap on a hint does what the button does, so touch can go back, open the theme and so on.
        // (A is left out: a tap already acts on the item it lands on.)
        bool* edge = nullptr;
        switch (hint.button) {
        case 'B': edge = &g_in.bEdge; break;
        case 'X': edge = &g_in.xEdge; break;
        case 'Y': edge = &g_in.yEdge; break;
        case 'L': edge = &g_in.rEdge; break;  // "Tabs": next tab
        case 'R': edge = &g_in.rEdge; break;
        case '+': edge = &g_in.plusEdge; break;
        default: break;
        }
        if (edge != nullptr) {
            ImGui::SetCursorScreenPos(g.P(startX - 8, 652));
            const std::string id = "##footer" + std::to_string(hintIndex);
            if (ImGui::InvisibleButton(id.c_str(), g.Sz(x - startX - 20, 60))) {
                *edge = true;
            }
        }
        ++hintIndex;
    }
    if (!rightText.empty()) {
        TextRight(1216, 667, 20, Pal().muted, rightText.c_str());
    }
}

// Selection helpers; defined after the launcher state below.
int NextItem(bool enabled);
int SelectedItem();
void SelectItem(int index);  // a tap on an item highlights it

// A large selectable button. Returns true when activated (A button or touch).
bool Button(const char* id, const char* label, const char* sub, float x, float y, float w, float h, Tone tone,
            bool enabled = true, bool /*unused*/ = false) {
    const int index = NextItem(enabled);
    ImGui::SetCursorScreenPos(g.P(x, y));
    if (!enabled) {
        ImGui::BeginDisabled();
    }
    const bool clicked = ImGui::InvisibleButton(id, g.Sz(w, h));
    if (clicked) {
        SelectItem(index);
    }
    if (!enabled) {
        ImGui::EndDisabled();
    }
    const bool selected = enabled && index == SelectedItem();
    const bool pressed = enabled && (clicked || (g_in.activate && selected));
    const bool active = selected || (enabled && ImGui::IsItemActive());
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    const float radius = 16.0f * g.s;

    ImU32 fill = Pal().panel;
    ImU32 textColor = Pal().text;
    ImU32 subColor = Pal().muted;
    if (!enabled) {
        fill = IM_COL32(0x2A, 0x2A, 0x2A, 255);
        textColor = IM_COL32(0x77, 0x77, 0x77, 255);
        subColor = IM_COL32(0x66, 0x66, 0x66, 255);
    } else if (tone == Tone::Primary) {
        fill = active ? Pal().accentHi : Pal().accent;
        subColor = IM_COL32(222, 235, 255, 255);
        if (!Pal().classic) {
            textColor = SwitchTheme::TextOn(Pal().accent);
            subColor = SwitchTheme::WithAlpha(textColor, 0.82f);
        }
    } else if (tone == Tone::Danger) {
        fill = active ? Pal().bad : Pal().badDark;
        subColor = IM_COL32(255, 214, 210, 255);
    } else {
        fill = active ? Pal().panelHi : Pal().panel;
    }
    SwitchTheme::FillSurface(g.dl, a, b, fill, radius, enabled && tone != Tone::Normal, active);
    if (active) {
        g.dl->AddRect(ImVec2(a.x - 3 * g.s, a.y - 3 * g.s), ImVec2(b.x + 3 * g.s, b.y + 3 * g.s),
                      tone == Tone::Danger ? Pal().bad : IM_COL32(255, 255, 255, 235), radius + 3 * g.s, 0, 3.0f * g.s);
    } else if (enabled && tone == Tone::Normal) {
        g.dl->AddRect(a, b, Pal().border, radius, 0, 1.0f * g.s);
    }
    const bool hasSub = sub != nullptr && sub[0] != 0;
    const float labelY = hasSub ? y + h * 0.5f - 31 : y + h * 0.5f - 15;
    // A long translation shrinks to fit its button instead of running over the edge.
    float labelPx = 30;
    const float labelWidth = TextWidth(labelPx, label) / g.s;
    if (labelWidth > w - 40) {
        labelPx = std::max(15.0f, labelPx * (w - 40) / labelWidth);
    }
    // Still too wide at the smallest size: cut it with "..." rather than run over the edge.
    const std::string fitted = Fit(labelPx, i18n::Tr(label), w - 40, false);
    Text(x + 28, labelY + (30 - labelPx) * 0.5f, labelPx, textColor, fitted.c_str());
    if (hasSub) {
        Text(x + 28, y + h * 0.5f + 6, 20, subColor, sub);
    }
    return pressed;
}

// A game banner, Wii-channel style: the art fills the button, rounded. Locked banners are dimmed
// and carry a label instead. Returns true when activated.
bool BannerButton(const char* id, Art& art, float x, float y, float w, float h, const char* lockedLabel) {
    const int index = NextItem(true);
    ImGui::SetCursorScreenPos(g.P(x, y));
    const bool clicked = ImGui::InvisibleButton(id, g.Sz(w, h));
    if (clicked) {
        SelectItem(index);
    }
    const bool selected = index == SelectedItem();
    const bool pressed = clicked || (g_in.activate && selected);
    const bool held = ImGui::IsItemActive();
    // The selected banner grows a little; a held one squashes like the Android press bounce.
    const float grow = held ? -0.03f : (selected ? 0.025f : 0.0f);
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    const ImVec2 pad((mx.x - mn.x) * grow * 0.5f, (mx.y - mn.y) * grow * 0.5f);
    const ImVec2 a(mn.x - pad.x, mn.y - pad.y);
    const ImVec2 b(mx.x + pad.x, mx.y + pad.y);
    const float radius = 22.0f * g.s;
    g.dl->AddRectFilled(ImVec2(a.x, a.y + 5 * g.s), ImVec2(b.x, b.y + 5 * g.s), IM_COL32(0, 0, 0, 90), radius);
    g.dl->AddImageRounded(ArtTexture(art), a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, radius);
    if (lockedLabel != nullptr) {
        g.dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 175), radius);
        const float px = 28.0f;
        const float cx = ((a.x + b.x) * 0.5f - g.ox) / g.s;
        const float cy = (a.y + b.y) * 0.5f / g.s - px * 0.5f - 2;
        TextCentered(cx + 1.5f, cy + 2, px, IM_COL32(0, 0, 0, 200), lockedLabel);
        TextCentered(cx, cy, px, IM_COL32_WHITE, lockedLabel);
    }
    if (selected || held) {
        g.dl->AddRect(ImVec2(a.x - 3 * g.s, a.y - 3 * g.s), ImVec2(b.x + 3 * g.s, b.y + 3 * g.s),
                      IM_COL32(255, 255, 255, 240), radius + 3 * g.s, 0, 3.5f * g.s);
    }
    return pressed;
}

// The square "three dots" button beside a banner, as on the Android launcher.
bool DotsButton(const char* id, float x, float y, float w, float h) {
    const int index = NextItem(true);
    ImGui::SetCursorScreenPos(g.P(x, y));
    const bool clicked = ImGui::InvisibleButton(id, g.Sz(w, h));
    if (clicked) {
        SelectItem(index);
    }
    const bool selected = index == SelectedItem();
    const bool held = ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    const float radius = 16.0f * g.s;
    g.dl->AddRectFilled(ImVec2(a.x, a.y + 4 * g.s), ImVec2(b.x, b.y + 4 * g.s), IM_COL32(0, 0, 0, 90), radius);
    g.dl->AddRectFilledMultiColor(a, b, IM_COL32(0xF2, 0x5C, 0x4C, 255), IM_COL32(0xF2, 0x5C, 0x4C, 255),
                                  IM_COL32(0xD1, 0x2A, 0x1E, 255), IM_COL32(0xD1, 0x2A, 0x1E, 255));
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    for (int i = -1; i <= 1; ++i) {
        g.dl->AddCircleFilled(ImVec2(c.x, c.y + static_cast<float>(i) * 16.0f * g.s), (held ? 4.0f : 5.0f) * g.s,
                              IM_COL32_WHITE);
    }
    if (selected || held) {
        g.dl->AddRect(ImVec2(a.x - 3 * g.s, a.y - 3 * g.s), ImVec2(b.x + 3 * g.s, b.y + 3 * g.s),
                      IM_COL32(255, 255, 255, 240), 3 * g.s, 0, 3.5f * g.s);
    }
    return clicked || (g_in.activate && selected);
}

// A small grey utility button with a top-to-bottom gradient and a centred label.
// With `art`, a banner fills the button's left end and the label is centred in what is left.
bool GreyButton(const char* id, const char* label, float x, float y, float w, float h, Art* art = nullptr) {
    const int index = NextItem(true);
    ImGui::SetCursorScreenPos(g.P(x, y));
    const bool clicked = ImGui::InvisibleButton(id, g.Sz(w, h));
    if (clicked) {
        SelectItem(index);
    }
    const bool selected = index == SelectedItem();
    const bool pressed = clicked || (g_in.activate && selected);
    const bool active = selected || ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    const float radius = 14.0f * g.s;
    if (Pal().classic) {
        const ImU32 top = active ? IM_COL32(0x78, 0x78, 0x78, 255) : IM_COL32(0x5A, 0x5A, 0x5A, 255);
        const ImU32 bottom = active ? IM_COL32(0x52, 0x52, 0x52, 255) : IM_COL32(0x3A, 0x3A, 0x3A, 255);
        g.dl->AddRectFilled(ImVec2(a.x, a.y + 4 * g.s), ImVec2(b.x, b.y + 4 * g.s), IM_COL32(0, 0, 0, 80), radius);
        const int firstVertex = g.dl->VtxBuffer.Size;
        g.dl->AddRectFilled(a, b, IM_COL32_WHITE, radius);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(g.dl, firstVertex, g.dl->VtxBuffer.Size, a, ImVec2(a.x, b.y), top,
                                                      bottom);
    } else {
        if (SwitchTheme::Current().look == SwitchTheme::Look::Flat || SwitchTheme::Current().look == SwitchTheme::Look::Skeuo) {
            g.dl->AddRectFilled(ImVec2(a.x, a.y + 4 * g.s), ImVec2(b.x, b.y + 4 * g.s), IM_COL32(0, 0, 0, 80), radius);
        }
        SwitchTheme::FillSurface(g.dl, a, b, active ? Pal().panelHi : Pal().panel, radius, false, active);
    }
    if (active) {
        g.dl->AddRect(ImVec2(a.x - 3 * g.s, a.y - 3 * g.s), ImVec2(b.x + 3 * g.s, b.y + 3 * g.s),
                      IM_COL32(255, 255, 255, 235), radius + 3 * g.s, 0, 3.0f * g.s);
    }
    const ImU32 greyText = Pal().classic ? (active ? IM_COL32_WHITE : IM_COL32(0xDD, 0xDD, 0xDD, 255)) : Pal().text;
    float textX = x + w * 0.5f;
    if (art != nullptr) {
        const float artW = h * static_cast<float>(art->width) / static_cast<float>(art->height);
        g.dl->AddImageRounded(ArtTexture(*art), a, ImVec2(a.x + artW * g.s, b.y), ImVec2(0, 0), ImVec2(1, 1),
                              IM_COL32_WHITE, radius, ImDrawFlags_RoundCornersLeft);
        textX = x + artW + (w - artW) * 0.5f;
    }
    TextCentered(textX, y + h * 0.5f - 12, 21, greyText, label);
    return pressed;
}

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------

enum class Screen { Home, Import, Dialog, Progress, Done, Browse, RetroDialog, RetroProgress, Mods, Mii, Theme, Rooms, Ranks, Profile, ThemeEdit };

struct BrowseEntry {
    std::string name;
    bool isDir = false;
    bool isUp = false;
    bool isDisc = false;
    uint64_t size = 0;
    DiscImage disc;  // valid when isDisc
};

constexpr const char* kThemeFile = "sdmc:/switch/WiiCompiled/theme.json";
constexpr const char* kThemeFolder = "sdmc:/switch/WiiCompiled/Themes";

struct ModOnCard {
    const ModProduct::Mod* mod = nullptr;
    bool app = false;       // its .nro is beside RetroRewind.nro
    bool files = false;     // its folder is on the card
    bool matching = false;  // and is the release this DriftDroid supports
};

struct Ui {
    std::vector<SwitchTheme::Theme> themes;  // presets first, then theme files found in the Themes folder
    bool themesLoaded = false;
    Screen screen = Screen::Home;
    bool focusPending = true;
    // Highlight position: index among this frame's selectable items, in drawing order.
    int sel = 0;
    int itemCounter = 0;                 // items drawn so far this frame
    int itemCount = 0;                   // items on the previous frame's screen (0 = unknown)
    bool selMoved = false;               // the highlight moved this frame: scroll it into view
    bool navHorizontal = false;          // left/right moves the highlight instead of up/down
    bool navBoth = true;                 // left/right and up/down both walk the items in drawing order (Home, the first screen)
    std::vector<char> enabled;           // this frame, per item
    std::vector<char> prevEnabled;       // previous frame, used to skip disabled items
    bool starting = false;   // Play pressed: show the splash, then hand over to the game
    int startFrames = 0;
    bool quit = false;

    fs::path dataRoot;
    DataState dataState = DataState::Missing;
    bool retroRewindApp = false;   // RetroRewind.nro is beside this app (base game only)
    bool retroRewindPack = false;  // the RetroRewind6 folder is on the card
    // Whether that pack's game code is the one this build was translated from.
    RetroPackState retroPackState = RetroPackState::Ready;
    // The Builder's other mods that are on the card, as a program, as files or both (base game only).
    std::vector<ModOnCard> modGames;

    // Import list
    std::vector<DiscImage> images;

    // Confirmation dialog
    Screen dialogBack = Screen::Home;
    DiscImage pendingImage;

    // Install progress / result
    std::unique_ptr<SwitchImport::ImportJob> job;
    DiscImage installing;
    std::deque<std::pair<Clock::time_point, uint64_t>> samples;
    bool resultOk = false;
    std::string resultMessage;

    // Mods
    std::vector<SwitchMods::Mod> mods;
    bool modsLoaded = false;
    bool modsChanged = false;
    std::string modDeleteArmed;  // Y was pressed once on this mod; a second press deletes it
    // Mods copied over as .zip files are unpacked, one at a time, when the screen opens.
    std::unique_ptr<ZipExtract::Job> zipJob;
    std::string zipName;
    std::vector<std::string> zipFailed;

    // Retro Rewind pack download
    std::unique_ptr<RetroRewindDownload::Job> retroJob;
    bool retroResult = false;  // the result screen is showing a download, not a game import
    bool retroStopping = false;
    bool retroNetwork = false;
    bool networkKeepsAwake = false;
    bool storeInstallPending = false;  // the store row was activated: download the highlighted mod  // the console is kept from sleeping because of a download
    NifmRequest retroInternet{};

    // Browser
    std::string cwd = "sdmc:/";
    std::vector<BrowseEntry> entries;
    bool entriesLoaded = false;
    std::string focusName;

    // Transient message above the footer
    std::string message;
    ImU32 messageColor = Pal().warn;
    Clock::time_point messageUntil{};
};

Ui* g_ui = nullptr;

void Go(Ui& ui, Screen screen) {
    ui.screen = screen;
    ui.focusPending = true;
    ui.sel = 0;
    ui.selMoved = true;
    ui.navHorizontal = screen == Screen::Dialog || screen == Screen::RetroDialog;
    ui.navBoth = screen == Screen::Home;
}

// Claims the next selectable item slot for this frame.
int NextItem(bool enabled) {
    g_ui->enabled.push_back(enabled ? 1 : 0);
    return g_ui->itemCounter++;
}

int SelectedItem() {
    return g_ui->sel;
}

void SelectItem(int index) {
    g_ui->sel = index;
}

void Notify(Ui& ui, const std::string& text, ImU32 color = Pal().warn, int seconds = 5) {
    ui.message = text;
    ui.messageColor = color;
    ui.messageUntil = Clock::now() + std::chrono::seconds(seconds);
}

void DrawMessage(Ui& ui) {
    if (ui.message.empty()) {
        return;
    }
    if (Clock::now() > ui.messageUntil) {
        ui.message.clear();
        return;
    }
    const std::string text = Fit(22, ui.message, 1100, false);
    TextCentered(640, 612, 22, ui.messageColor, text.c_str());
}

std::string FreeSpaceText() {
    // statvfs is a real SD card query; refresh it every couple of seconds, not every frame.
    static std::string cached;
    static Clock::time_point refreshed{};
    const auto now = Clock::now();
    if (cached.empty() || now - refreshed > std::chrono::seconds(2)) {
        const uint64_t free = SwitchImport::FreeSpaceBytes();
        if (free == UINT64_MAX) {
            cached.clear();
        } else {
            char line[96];
            std::snprintf(line, sizeof(line), TR("SD card: %s free"), FormatBytes(free).c_str());
            cached = line;
        }
        refreshed = now;
    }
    return cached;
}

// Retro Rewind is its own program (its game code is a separate build). The base game's launcher
// starts it by asking the homebrew loader to run it next, and leaves this file behind so it goes
// straight into the game instead of showing a second launcher.
constexpr const char* kRetroRewindNro = "sdmc:/switch/WiiCompiled/RetroRewind.nro";
constexpr const char* kSkipLauncherFlag = "sdmc:/switch/WiiCompiled/Cache/start_directly.flag";
// Where a downloaded pack goes: the first place SwitchFindRetroRewindRoot looks.
constexpr const char* kRetroRewindInstallDir = "sdmc:/switch/WiiCompiled/RetroRewind6";
constexpr const char* kRetroRewindPartialDir = "sdmc:/switch/WiiCompiled/RetroRewind6.partial";
constexpr const char* kRetroRewindDownloadLabel = "Download Retro Rewind (1.8 GB)";

bool FileExists(const char* path) {
    if (FILE* file = std::fopen(path, "rb")) {
        std::fclose(file);
        return true;
    }
    return false;
}

// The Code.pul this program's Retro Rewind code was translated from. A DriftDroid Builder build
// carries its own (tools/pc-builder writes it beside the translated code); otherwise it is the
// release the console's downloader installs.
const char* BuiltRetroCodeSha256() {
    if (RuntimeBuiltRetroCodeSha256 != nullptr) {
        return RuntimeBuiltRetroCodeSha256();
    }
    return RetroRewindDownload::PinnedRelease().codePulSha256;
}

bool RetroPackOutdated(const Ui& ui) {
    return ui.retroRewindPack && ui.retroPackState != RetroPackState::Ready;
}

constexpr const char* kModFilesMissing = "Unpack the mod's download onto the SD card";
constexpr const char* kModFilesMismatch = "The mod's files on the card are another version";
constexpr const char* kRetroMismatchNotice =
    "This DriftDroid was built for a different Retro Rewind. Copy that release's RetroRewind6 folder to the SD card.";

std::string ModNroPath(const ModProduct::Mod& mod) {
    return std::string("sdmc:/switch/WiiCompiled/") + mod.nro;
}

// The mod's folder on the card: where Riivolution has it, or beside DriftDroid's other files.
std::string FindModRoot(const ModProduct::Mod& mod) {
    for (const char* parent : {"sdmc:/", "sdmc:/switch/WiiCompiled/"}) {
        const std::string root = std::string(parent) + mod.folder;
        if (FileExists((root + "/Binaries/Code.pul").c_str())) {
            return root;
        }
    }
    return {};
}

void RefreshData(Ui& ui) {
    ui.dataState = SwitchImport::GetDataState(ui.dataRoot);
    const std::string retroRoot = SwitchFindRetroRewindRoot();
    ui.retroRewindPack = !retroRoot.empty();
    if (const auto* mod = RuntimeProduct::ActiveMod()) {
        // The console cannot download a mod's files, so another release's are never an update.
        ui.retroPackState =
            !ui.retroRewindPack || RetroRewindDownload::InstalledCodeSha256(retroRoot) == mod->codePulSha256
                ? RetroPackState::Ready
                : RetroPackState::NeedsMatchingPack;
        ui.retroRewindApp = false;
        return;
    }
    ui.modGames.clear();
    if (!RuntimeProduct::HasModCode()) {
        for (const auto& mod : ModProduct::kMods) {
            ModOnCard found{&mod, FileExists(ModNroPath(mod).c_str())};
            const std::string root = FindModRoot(mod);
            found.files = !root.empty();
            if (found.app || found.files) {
                found.matching = found.files && RetroRewindDownload::InstalledCodeSha256(root) == mod.codePulSha256;
                ui.modGames.push_back(found);
            }
        }
    }
    ui.retroPackState = ui.retroRewindPack
        ? CheckRetroPack(RetroRewindDownload::InstalledCodeSha256(retroRoot), BuiltRetroCodeSha256(),
                         RetroRewindDownload::LatestCodeSha256())
        : RetroPackState::Ready;
    ui.retroRewindApp = !RuntimeProduct::IsRetroRewind() && FileExists(kRetroRewindNro);
}

// Queues another of DriftDroid's programs to run when this one exits. False when the loader cannot
// do that.
bool QueueProgram(const char* nro) {
    if (!envHasNextLoad()) {
        return false;
    }
    if (FILE* flag = std::fopen(kSkipLauncherFlag, "wb")) {
        std::fclose(flag);
    }
    char args[256];
    std::snprintf(args, sizeof(args), "\"%s\"", nro);
    return R_SUCCEEDED(envSetNextLoad(nro, args));
}

// ---------------------------------------------------------------------------------------------
// Online data (rwfc.net): who is racing where, and the leaderboard. Fetched on worker threads.
// ---------------------------------------------------------------------------------------------

struct RoomPlayer {
    std::string name;
    std::string friendCode;
    int vr = -1;
    bool host = false;
    SwitchMiiFace::Face face;
};

struct RoomInfo {
    std::string label;
    std::string track;
    int averageVr = -1;
    std::vector<RoomPlayer> players;
};

struct RankedPlayer {
    std::string name;
    std::string friendCode;
    std::string vehicle;
    int vr = 0;
    int rank = 0;
    int day = 0;
    int week = 0;
    int month = 0;
    SwitchMiiFace::Face face;
};

enum class Fetch { Idle, Loading, Ready, Failed };

bool g_licensesLoaded = false;
bool g_editActive = false;  // the theme editor has a working copy

struct Online {
    std::mutex mutex;  // guards the vectors and strings below while a worker writes them
    std::atomic<int> roomsState{0};
    std::atomic<int> ranksState{0};
    std::thread roomsThread;
    std::thread ranksThread;
    // Published whole when a fetch finishes; the draw code only copies the pointer.
    std::shared_ptr<const std::vector<RoomInfo>> rooms = std::make_shared<const std::vector<RoomInfo>>();
    int totalPlayers = 0;
    std::string roomsError;
    Clock::time_point roomsAt{};
    std::shared_ptr<const std::vector<RankedPlayer>> ranks = std::make_shared<const std::vector<RankedPlayer>>();
    std::string ranksError;
    Clock::time_point ranksAt{};
};
Online g_online;

Fetch RoomsState() { return static_cast<Fetch>(g_online.roomsState.load(std::memory_order_acquire)); }
Fetch RanksState() { return static_cast<Fetch>(g_online.ranksState.load(std::memory_order_acquire)); }

struct Ui;
void StartRooms(Ui& ui, bool force);
void StartRanks(Ui& ui, bool force);

// ---------------------------------------------------------------------------------------------
// Tabs: the same five pages as the phone launcher
// ---------------------------------------------------------------------------------------------

constexpr int kTabCount = 5;
constexpr Screen kTabScreens[kTabCount] = {Screen::Home, Screen::Mods, Screen::Rooms, Screen::Ranks, Screen::Profile};
constexpr const char* kTabNames[kTabCount] = {"Home", "Mods", "Rooms", "Ranks", "Profile"};

int TabOf(Screen screen) {
    for (int i = 0; i < kTabCount; ++i) {
        if (kTabScreens[i] == screen) {
            return i;
        }
    }
    return -1;
}

void OpenTab(Ui& ui, int tab);

// Small vector icons for the tabs, drawn in a box of [size] pixels at [c] (the centre).
void DrawTabIcon(int tab, ImVec2 c, float size, ImU32 col) {
    ImDrawList* dl = g.dl;
    const float r = size * 0.5f;
    const float lw = std::max(1.5f, size * 0.09f);
    switch (tab) {
    case 0: {  // house
        dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col);
        dl->AddRectFilled(ImVec2(c.x - r * 0.68f, c.y - 1), ImVec2(c.x + r * 0.68f, c.y + r * 0.92f), col, 2.0f * g.s);
        break;
    }
    case 1: {  // puzzle piece
        dl->AddRectFilled(ImVec2(c.x - r * 0.8f, c.y - r * 0.5f), ImVec2(c.x + r * 0.8f, c.y + r * 0.9f), col, 3.0f * g.s);
        dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.62f), r * 0.34f, col);
        dl->AddCircleFilled(ImVec2(c.x + r * 0.8f, c.y + r * 0.2f), r * 0.3f, col);
        break;
    }
    case 2: {  // globe
        dl->AddCircle(c, r * 0.92f, col, 0, lw);
        dl->AddEllipse(c, ImVec2(r * 0.42f, r * 0.92f), col, 0.0f, 0, lw * 0.8f);
        dl->AddLine(ImVec2(c.x - r * 0.92f, c.y), ImVec2(c.x + r * 0.92f, c.y), col, lw * 0.8f);
        break;
    }
    case 3: {  // trophy
        dl->AddRectFilled(ImVec2(c.x - r * 0.55f, c.y - r * 0.85f), ImVec2(c.x + r * 0.55f, c.y + r * 0.1f), col, 4.0f * g.s,
                          ImDrawFlags_RoundCornersBottom);
        dl->AddCircle(ImVec2(c.x - r * 0.62f, c.y - r * 0.45f), r * 0.3f, col, 0, lw * 0.8f);
        dl->AddCircle(ImVec2(c.x + r * 0.62f, c.y - r * 0.45f), r * 0.3f, col, 0, lw * 0.8f);
        dl->AddRectFilled(ImVec2(c.x - r * 0.1f, c.y + r * 0.1f), ImVec2(c.x + r * 0.1f, c.y + r * 0.55f), col);
        dl->AddRectFilled(ImVec2(c.x - r * 0.5f, c.y + r * 0.55f), ImVec2(c.x + r * 0.5f, c.y + r * 0.9f), col, 2.0f * g.s);
        break;
    }
    default: {  // face
        dl->AddCircle(c, r * 0.92f, col, 0, lw);
        dl->AddCircleFilled(ImVec2(c.x - r * 0.32f, c.y - r * 0.15f), r * 0.12f, col);
        dl->AddCircleFilled(ImVec2(c.x + r * 0.32f, c.y - r * 0.15f), r * 0.12f, col);
        dl->PathArcTo(ImVec2(c.x, c.y + r * 0.05f), r * 0.4f, 0.3f, 2.84f);
        dl->PathStroke(col, 0, lw * 0.8f);
        break;
    }
    }
}

// The top bar: the logo, the five tabs as pills (the current one glossy in the accent colour), and
// a gear for the theme. L and R move between tabs.
void DrawTabBar(Ui& ui) {
    const int current = TabOf(ui.screen);
    const float top = 14, h = 54, pillW = 158, gap = 6;
    const float total = kTabCount * pillW + (kTabCount - 1) * gap;
    const float left = 1216 - 56 - total;
    int tapped = -1;
    g.dl->AddImage(ArtTexture(g_logo), g.P(64, 18), g.P(64 + 215, 18 + 40));
    for (int i = 0; i < kTabCount; ++i) {
        const float x = left + i * (pillW + gap);
        const ImVec2 a = g.P(x, top);
        const ImVec2 b = g.P(x + pillW, top + h);
        const bool on = i == current;
        if (on) {
            SwitchTheme::FillSurface(g.dl, a, b, Pal().accent, 27.0f * g.s, true, true);
        }
        if (ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(a, b, false) && i != current) {
            tapped = i;
        }
        const ImU32 col = on ? SwitchTheme::TextOn(Pal().accent) : SwitchTheme::WithAlpha(Pal().text, 0.62f);
        DrawTabIcon(i, g.P(x + 34, top + h * 0.5f), 26.0f * g.s, col);
        const std::string label = Fit(21, i18n::Tr(kTabNames[i]), pillW - 70, false);
        Text(x + 56, top + 15, 21, col, label.c_str());
    }
    // The gear: the theme.
    const ImVec2 gc = g.P(1216 - 18, top + h * 0.5f);
    const ImU32 gearCol = SwitchTheme::WithAlpha(Pal().text, 0.75f);
    g.dl->AddCircle(gc, 11.0f * g.s, gearCol, 0, 4.0f * g.s);
    for (int i = 0; i < 8; ++i) {
        const float ang = static_cast<float>(i) * 3.14159265f / 4.0f;
        g.dl->AddLine(ImVec2(gc.x + std::cos(ang) * 12.0f * g.s, gc.y + std::sin(ang) * 12.0f * g.s),
                      ImVec2(gc.x + std::cos(ang) * 17.0f * g.s, gc.y + std::sin(ang) * 17.0f * g.s), gearCol, 5.0f * g.s);
    }
    g.dl->AddLine(g.P(64, top + h + 8), g.P(1216, top + h + 8), SwitchTheme::WithAlpha(Pal().border, 0.55f), 1.0f * g.s);

    if (g_in.prevTab || g_in.nextTab) {
        const int next = (std::max(current, 0) + (g_in.nextTab ? 1 : kTabCount - 1)) % kTabCount;
        OpenTab(ui, next);
    } else if (tapped >= 0) {
        OpenTab(ui, tapped);
    }
    const bool gearTapped = ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(g.P(1216 - 44, top), g.P(1216 + 8, top + h), false);
    if (g_in.plus || gearTapped) {
        ui.themesLoaded = false;
        Go(ui, Screen::Theme);
    }
}

// ---------------------------------------------------------------------------------------------
// Home
// ---------------------------------------------------------------------------------------------

// True when the launcher was opened as an applet (for example from the Album) and not by taking over a
// game's title. The game then gets far too little memory and aborts while starting, so the launcher says
// so instead of letting it crash.
bool InAppletMode() {
    const AppletType type = appletGetAppletType();
    return type != AppletType_Application && type != AppletType_SystemApplication;
}

constexpr const char* kAppletModeNotice =
    "Opened from the Album: too little memory for the game. Start DriftDroid from its Home tile.";

// A translucent panel, used for the details beside a list and the Trackside strip.
void DetailPanel(float x, float y, float w, float h) {
    SwitchTheme::FillSurface(g.dl, g.P(x, y), g.P(x + w, y + h), Pal().panel, 20.0f * g.s, false, false);
}

void OpenTab(Ui& ui, int tab) {
    switch (kTabScreens[tab]) {
    case Screen::Mods: ui.modsLoaded = false; break;
    case Screen::Rooms: StartRooms(ui, false); break;
    case Screen::Ranks: StartRanks(ui, false); break;
    case Screen::Profile: g_licensesLoaded = false; break;
    default: break;
    }
    Go(ui, kTabScreens[tab]);
}

// A small slanted accent bar and a label, the phone launcher's section heading.
void SectionLabel(float x, float y, const char* text) {
    const ImVec2 a = g.P(x, y + 2), b = g.P(x + 12, y + 26);
    g.dl->AddQuadFilled(ImVec2(a.x + 4 * g.s, a.y), ImVec2(b.x + 4 * g.s, a.y), ImVec2(b.x, b.y), ImVec2(a.x, b.y), Pal().accent);
    Text(x + 26, y, 22, Pal().muted, text);
}

// A wide rounded button with a centred label, drawn through the theme. Returns true when activated.
bool PillButton(const char* id, const char* label, float x, float y, float w, float h, Tone tone, bool playIcon = false) {
    const int index = NextItem(true);
    ImGui::SetCursorScreenPos(g.P(x, y));
    const bool clicked = ImGui::InvisibleButton(id, g.Sz(w, h));
    if (clicked) {
        SelectItem(index);
    }
    const bool selected = index == SelectedItem();
    const bool pressed = clicked || (g_in.activate && selected);
    const bool active = selected || ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    const float radius = h * 0.5f * g.s;
    ImU32 fill = tone == Tone::Primary ? Pal().accent : (active ? Pal().panelHi : Pal().panel);
    if (tone == Tone::Primary && active) {
        fill = Pal().accentHi;
    }
    SwitchTheme::FillSurface(g.dl, a, b, fill, radius, tone == Tone::Primary, active);
    if (active) {
        g.dl->AddRect(ImVec2(a.x - 3 * g.s, a.y - 3 * g.s), ImVec2(b.x + 3 * g.s, b.y + 3 * g.s),
                      IM_COL32(255, 255, 255, 235), radius + 3 * g.s, 0, 3.0f * g.s);
    }
    const ImU32 text = tone == Tone::Primary && !Pal().classic ? SwitchTheme::TextOn(Pal().accent) : Pal().text;
    const std::string fitted = Fit(26, i18n::Tr(label), w - 90, false);
    const float tw = TextWidth(26, fitted.c_str()) / g.s;
    const float iconW = playIcon ? 30.0f : 0.0f;
    const float startX = x + w * 0.5f - (tw + iconW) * 0.5f;
    if (playIcon) {
        const ImVec2 c = g.P(startX + 9, y + h * 0.5f);
        g.dl->AddTriangleFilled(ImVec2(c.x - 8 * g.s, c.y - 11 * g.s), ImVec2(c.x - 8 * g.s, c.y + 11 * g.s),
                                ImVec2(c.x + 12 * g.s, c.y), text);
    }
    Text(startX + iconW, y + h * 0.5f - 15, 26, text, fitted.c_str());
    return pressed;
}

// One game card: banner, name, a status line, the big Play pill and (optionally) the round "more" button.
// [playLabel] is "Play" or what is missing; [playPrimary] false draws the pill in the neutral tone.
struct CardResult {
    bool play = false;
    bool more = false;
};

CardResult GameCard(const char* id, Art& art, float x, float y, float w, float h, const char* name, const char* status,
                    ImU32 dot, const char* playLabel, bool playPrimary, bool showMore) {
    CardResult out;
    ImGui::PushID(id);
    const float radius = 22.0f * g.s;
    const float bannerH = w * static_cast<float>(art.height) / static_cast<float>(art.width);
    SwitchTheme::FillSurface(g.dl, g.P(x, y), g.P(x + w, y + h), Pal().panel, radius, false, false);
    g.dl->AddImageRounded(ArtTexture(art), g.P(x, y), g.P(x + w, y + bannerH), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE,
                          radius, ImDrawFlags_RoundCornersTop);
    Text(x + 28, y + bannerH + 12, 34, Pal().text, name);
    g.dl->AddCircleFilled(g.P(x + 36, y + bannerH + 70), 6.0f * g.s, dot);
    const std::string st = Fit(21, i18n::Tr(status), w - 90, false);
    Text(x + 54, y + bannerH + 58, 21, Pal().muted, st.c_str());
    const float py = y + h - 24 - 62;
    const float pw = w - 48 - (showMore ? 74.0f : 0.0f);
    out.play = PillButton("##play", playLabel, x + 24, py, pw, 62, playPrimary ? Tone::Primary : Tone::Normal, playPrimary);
    if (showMore) {
        // The round "more" button: three dots.
        const int index = NextItem(true);
        ImGui::SetCursorScreenPos(g.P(x + w - 24 - 62, py));
        const bool clicked = ImGui::InvisibleButton("##more", g.Sz(62, 62));
        if (clicked) {
            SelectItem(index);
        }
        const bool selected = index == SelectedItem();
        const bool active = selected || ImGui::IsItemActive();
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        SwitchTheme::FillSurface(g.dl, a, b, active ? Pal().panelHi : Pal().panel, 31.0f * g.s, false, active);
        const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        for (int i = -1; i <= 1; ++i) {
            g.dl->AddCircleFilled(ImVec2(c.x, c.y + static_cast<float>(i) * 14.0f * g.s), 4.5f * g.s, Pal().text);
        }
        if (active) {
            g.dl->AddRect(ImVec2(a.x - 3 * g.s, a.y - 3 * g.s), ImVec2(b.x + 3 * g.s, b.y + 3 * g.s),
                          IM_COL32(255, 255, 255, 235), 34.0f * g.s, 0, 3.0f * g.s);
        }
        out.more = clicked || (g_in.activate && selected);
    }
    ImGui::PopID();
    return out;
}

// The Home tab, laid out like the phone launcher: a "Start grid" of game cards, then a few tools.
void DrawHome(Ui& ui) {
    const bool retroRewind = RuntimeProduct::IsRetroRewind();
    const bool installed = ui.dataState == DataState::Ready;
    static const bool appletMode = InAppletMode();

    const auto openImport = [&ui] {
        ui.images = SwitchImport::FindDiscImages();
        Go(ui, Screen::Import);
    };
    if (ui.focusPending) {
        ui.sel = 0;  // the first card's Play
    }

    SectionLabel(64, 96, "Start grid");
    const float cw = 560, ch = 310, cy = 124;
    const auto* mod = RuntimeProduct::ActiveMod();
    const bool two = !retroRewind && mod == nullptr;
    float cx = two ? 64.0f : 360.0f;

    if (mod != nullptr) {
        // A mod's own program: the one game it holds.
        const char* label = "Play";
        const char* status = "Ready";
        const bool ready = installed && ui.retroRewindPack && !RetroPackOutdated(ui);
        if (!installed) {
            label = "Install with ISO/WBFS";
            status = "Install Mario Kart Wii first";
        } else if (!ui.retroRewindPack) {
            label = "Files missing";
            status = kModFilesMissing;
        } else if (!ready) {
            label = "Files do not match";
            status = kModFilesMismatch;
        }
        const CardResult r = GameCard("mod", ModBanner(*mod), cx, cy, cw, ch, mod->name, status,
                                      ready ? Pal().good : Pal().warn, label, ready, false);
        if (r.play) {
            if (!installed) {
                openImport();
            } else if (!ready) {
                Notify(ui, ui.retroRewindPack ? kModFilesMismatch : kModFilesMissing, Pal().bad, 8);
            } else if (appletMode) {
                Notify(ui, kAppletModeNotice, Pal().bad, 8);
            } else {
                ui.starting = true;
            }
        }
    } else {
        // Retro Rewind
        const char* label = "Play";
        bool primary = true;
        const char* status = "Ready";
        ImU32 dot = Pal().good;
        if (!two) {
            if (!installed) {
                label = "Install with ISO/WBFS";
                primary = false;
                status = "Install Mario Kart Wii first";
                dot = Pal().warn;
            } else if (!ui.retroRewindPack) {
                label = kRetroRewindDownloadLabel;
                primary = false;
                status = "The Retro Rewind pack is not on the SD card yet";
                dot = Pal().warn;
            } else if (RetroPackOutdated(ui)) {
                label = ui.retroPackState == RetroPackState::UpdateAvailable ? "Update Retro Rewind"
                                                                            : "Pack does not match";
                primary = false;
                status = "The Retro Rewind pack on the card is for another version";
                dot = Pal().warn;
            }
        } else if (!ui.retroRewindApp) {
            label = "Needs RetroRewind.nro";
            primary = false;
            status = "Put RetroRewind.nro in /switch/WiiCompiled";
            dot = Pal().warn;
        } else if (!ui.retroRewindPack) {
            label = kRetroRewindDownloadLabel;
            primary = false;
            status = "The Retro Rewind pack is not on the SD card yet";
            dot = Pal().warn;
        } else if (RetroPackOutdated(ui)) {
            label = ui.retroPackState == RetroPackState::UpdateAvailable ? "Update Retro Rewind"
                                                                        : "Pack does not match";
            primary = false;
            status = "The Retro Rewind pack on the card is for another version";
            dot = Pal().warn;
        } else if (!installed) {
            label = "Install the game first";
            primary = false;
            status = "Install Mario Kart Wii first";
            dot = Pal().warn;
        }
        const bool locked = !primary;
        const bool more = two ? (ui.retroRewindApp && ui.retroRewindPack) : ui.retroRewindPack;
        const CardResult r = GameCard("rr", g_retroBanner, cx, cy, cw, ch, "Retro Rewind", status, dot, label, primary, more);
        if (r.play) {
            if (!two) {
                if (!locked && appletMode) {
                    Notify(ui, kAppletModeNotice, Pal().bad, 8);
                } else if (!locked) {
                    ui.starting = true;
                } else if (!installed) {
                    openImport();
                } else if (ui.retroPackState == RetroPackState::NeedsMatchingPack && ui.retroRewindPack) {
                    Notify(ui, kRetroMismatchNotice, Pal().bad, 8);
                } else {
                    Go(ui, Screen::RetroDialog);
                }
            } else if (locked) {
                if (!ui.retroRewindApp) {
                    Notify(ui, "Put RetroRewind.nro in /switch/WiiCompiled on the SD card.");
                } else if (!ui.retroRewindPack || ui.retroPackState == RetroPackState::UpdateAvailable) {
                    Go(ui, Screen::RetroDialog);
                } else if (ui.retroPackState == RetroPackState::NeedsMatchingPack) {
                    Notify(ui, kRetroMismatchNotice, Pal().bad, 8);
                } else {
                    Notify(ui, "Install Mario Kart Wii first.");
                }
            } else if (appletMode) {
                Notify(ui, kAppletModeNotice, Pal().bad, 8);
            } else if (QueueProgram(kRetroRewindNro)) {
                ui.quit = true;
            } else {
                Notify(ui, "Could not start Retro Rewind from here.");
            }
        }
        if (r.more) {
            Go(ui, Screen::RetroDialog);
        }
    }

    // Mario Kart Wii (only in the base game's launcher)
    if (two) {
        cx += cw + 32;
        const char* status = "Ready";
        ImU32 dot = Pal().good;
        const char* label = "Play";
        if (!installed) {
            label = "Install with ISO/WBFS";
            status = ui.dataState == DataState::Partial ? "A previous import did not complete"
                     : ui.dataState == DataState::Outdated ? "Your game files need unpacking again"
                                                           : "Import your Mario Kart Wii (PAL) disc image";
            dot = Pal().warn;
        }
        const CardResult r = GameCard("mkw", g_baseBanner, cx, cy, cw, ch, "Mario Kart Wii", status, dot, label, installed, false);
        if (r.play) {
            if (installed && appletMode) {
                Notify(ui, kAppletModeNotice, Pal().bad, 8);
            } else if (installed) {
                ui.starting = true;
            } else {
                openImport();
            }
        }
    }

    // The Builder's other mods take the row below the cards when any is on the card. Who is online
    // is on the Rooms tab as well.
    if (!ui.modGames.empty()) {
        SectionLabel(64, 444, "More games");
        const float gap = 32.0f;
        const float n = static_cast<float>(ui.modGames.size());
        const float mw = (1152.0f - gap * (n - 1)) / n;
        float mx = 64;
        for (const ModOnCard& game : ui.modGames) {
            if (GreyButton(game.mod->id, game.mod->name, mx, 474, mw, 60, &ModBanner(*game.mod))) {
                if (!installed) {
                    Notify(ui, "Install Mario Kart Wii first.");
                } else if (!game.app) {
                    Notify(ui, "Make this game with DriftDroid Builder and copy its .nro to /switch/WiiCompiled.",
                           Pal().bad, 8);
                } else if (!game.files) {
                    Notify(ui, kModFilesMissing, Pal().bad, 8);
                } else if (!game.matching) {
                    Notify(ui, kModFilesMismatch, Pal().bad, 8);
                } else if (appletMode) {
                    Notify(ui, kAppletModeNotice, Pal().bad, 8);
                } else if (QueueProgram(ModNroPath(*game.mod).c_str())) {
                    ui.quit = true;
                } else {
                    Notify(ui, "Could not start this game from here.");
                }
            }
            mx += mw + gap;
        }
    }

    // Trackside: who is online right now.
    static bool roomsAsked = false;
    if (!roomsAsked) {
        roomsAsked = true;
        StartRooms(ui, false);
    }
    if (ui.modGames.empty()) {
        SectionLabel(64, 444, "Trackside");
        DetailPanel(64, 474, 1152, 60);
        const ImVec2 gc = g.P(100, 504);
        g.dl->AddCircle(gc, 14.0f * g.s, Pal().muted, 0, 2.5f * g.s);
        g.dl->AddEllipse(gc, ImVec2(6.0f * g.s, 14.0f * g.s), Pal().muted, 0.0f, 0, 2.0f * g.s);
        g.dl->AddLine(ImVec2(gc.x - 14.0f * g.s, gc.y), ImVec2(gc.x + 14.0f * g.s, gc.y), Pal().muted, 2.0f * g.s);
        Text(132, 480, 17, Pal().muted, "Online now");
        std::string line;
        {
            std::lock_guard<std::mutex> lock(g_online.mutex);
            if (RoomsState() == Fetch::Ready || !g_online.rooms->empty()) {
                line = Fmt("%d racers in %d rooms", g_online.totalPlayers, static_cast<int>(g_online.rooms->size()));
            }
        }
        if (line.empty()) {
            line = RoomsState() == Fetch::Failed ? i18n::Tr("No connection") : i18n::Tr("Looking for rooms...");
        }
        Text(132, 498, 26, Pal().text, line.c_str());
    }

    // Tools
    SectionLabel(64, 548, "Tools");
    const float tw = 370, th = 46, ty = 580, tgap = 21;
    if (GreyButton("##import", installed ? "Reinstall game..." : "Import game...", 64, ty, tw, th)) {
        openImport();
    }
    if (GreyButton("##browse", "Browse SD card...", 64 + tw + tgap, ty, tw, th)) {
        Go(ui, Screen::Browse);
        ui.entriesLoaded = false;
        ui.focusName.clear();
    }
    if (GreyButton("##quit", "Quit", 64 + 2 * (tw + tgap), ty, tw, th)) {
        ui.quit = true;
    }
    if (appletMode && ui.message.empty()) {
        TextCentered(640, 636, 18, Pal().bad, kAppletModeNotice);
    }
    ui.focusPending = false;
    DrawMessage(ui);
    DrawFooter({{'A', "Select"}}, FreeSpaceText());
}

// ---------------------------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------------------------

// A two-line list row. Returns true when activated.
// Set just before a ListRow call to give that row a picture slot on its left (0 = an empty slot while the
// picture loads). Cleared by the row.
bool g_rowThumbSlot = false;
ImTextureID g_rowThumb = 0;

bool ListRow(const char* id, float width, float height, ImU32 stripe, const char* title, const std::string& detail,
             const char* rightTop, const char* rightBottom, bool /*unused*/) {
    const bool thumbSlot = g_rowThumbSlot;
    const ImTextureID thumb = g_rowThumb;
    g_rowThumbSlot = false;
    g_rowThumb = 0;
    const int index = NextItem(true);
    const bool clicked = ImGui::InvisibleButton(id, g.Sz(width, height));
    if (clicked) {
        SelectItem(index);
    }
    const bool selected = index == g_ui->sel;
    if (selected && g_ui->selMoved) {
        ImGui::SetScrollHereY(0.5f);
    }
    const bool pressed = clicked || (g_in.activate && selected);
    const bool active = selected || ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    const float radius = 14.0f * g.s;
    SwitchTheme::FillSurface(g.dl, a, b, active ? Pal().panelHi : Pal().panel, radius, false, active);
    if (active) {
        g.dl->AddRect(ImVec2(a.x - 2 * g.s, a.y - 2 * g.s), ImVec2(b.x + 2 * g.s, b.y + 2 * g.s),
                      IM_COL32(255, 255, 255, 235), radius + 2 * g.s, 0, 3.0f * g.s);
    } else {
        g.dl->AddRect(a, b, Pal().border, radius, 0, 1.0f * g.s);
    }
    if (stripe != 0) {
        g.dl->AddRectFilled(ImVec2(a.x + 14 * g.s, a.y + 16 * g.s), ImVec2(a.x + 20 * g.s, b.y - 16 * g.s), stripe,
                            3.0f * g.s);
    }
    float left = (a.x - g.ox) / g.s + (stripe != 0 ? 40.0f : 28.0f);
    if (thumbSlot) {
        const ImVec2 ta(a.x + 12 * g.s, a.y + 10 * g.s);
        const ImVec2 tb(ta.x + 100 * g.s, ta.y + (height - 20) * g.s);
        if (thumb != 0) {
            g.dl->AddImageRounded(thumb, ta, tb, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 8.0f * g.s);
        } else {
            g.dl->AddRectFilled(ta, tb, IM_COL32(255, 255, 255, 28), 8.0f * g.s);
        }
        left = (a.x - g.ox) / g.s + 124.0f;
    }
    const float top = a.y / g.s;
    const float rightWidth = (rightTop != nullptr ? std::max(TextWidth(24, rightTop), TextWidth(18, rightBottom ? rightBottom : "")) / g.s : 0.0f) + 24;
    const float textWidth = width - (left - (a.x - g.ox) / g.s) - rightWidth - 28;
    const std::string fitTitle = Fit(28, title, textWidth, false);
    Text(left, top + 14, 28, Pal().text, fitTitle.c_str());
    if (!detail.empty()) {
        const std::string fitDetail = Fit(19, detail, textWidth, true);
        Text(left, top + 54, 19, Pal().muted, fitDetail.c_str());
    }
    const float rightEdge = (b.x - g.ox) / g.s - 26;
    if (rightTop != nullptr) {
        TextRight(rightEdge, top + 16, 24, Pal().text, rightTop);
    }
    if (rightBottom != nullptr) {
        TextRight(rightEdge, top + 54, 18, Pal().muted, rightBottom);
    }
    return pressed;
}

void StartInstallDialog(Ui& ui, const DiscImage& image, Screen back) {
    ui.pendingImage = image;
    ui.dialogBack = back;
    Go(ui, Screen::Dialog);
}

void DrawImport(Ui& ui) {
    DrawHeader("Import game", "Choose your Mario Kart Wii (PAL) disc image");

    ImGui::SetCursorScreenPos(g.P(64, 134));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 12.0f * g.s));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8.0f * g.s);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, Pal().border);
    ImGui::BeginChild("##images", g.Sz(1152, 462), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav);

    const float width = 1138;
    bool focusFirst = ui.focusPending;
    if (ui.images.empty()) {
        // Space for the explanation is reserved above the Browse row.
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float baseY = (origin.y) / g.s;
        const float lx = 64 + 8;
        Text(lx, baseY + 2, 28, Pal().text, "No disc images found");
        Text(lx, baseY + 44, 21, Pal().muted, "Copy your Mario Kart Wii (PAL) .wbfs or .iso file to the SD card,");
        Text(lx, baseY + 74, 21, Pal().muted, "for example into /wbfs or /switch/WiiCompiled, then open this screen again.");
        Text(lx, baseY + 104, 21, Pal().muted, "Or use Browse below to pick a file stored anywhere on the card.");
        ImGui::Dummy(g.Sz(width, 148));
    }
    for (size_t i = 0; i < ui.images.size(); ++i) {
        const DiscImage& image = ui.images[i];
        ImGui::PushID(static_cast<int>(i));
        std::string title;
        ImU32 stripe = Pal().bad;
        if (image.Supported()) {
            title = "Mario Kart Wii (PAL)";
            stripe = Pal().good;
        } else if (image.gameId.empty()) {
            title = "Not a readable Wii disc image";
        } else {
            title = Fmt("Unsupported game (ID %s)", image.gameId.c_str());
        }
        const std::string size = FormatBytes(image.totalSize);
        const std::string parts = image.parts.size() > 1 ? Fmt("%d parts", static_cast<int>(image.parts.size())) : "";
        if (ListRow("##row", width, 92, stripe, title.c_str(), ShortPath(image.parts[0]), size.c_str(),
                    parts.empty() ? nullptr : parts.c_str(), focusFirst && i == 0)) {
            if (image.Supported()) {
                StartInstallDialog(ui, image, Screen::Import);
            } else {
                Notify(ui, "Only PAL Mario Kart Wii (game ID RMCP01) is supported.");
            }
        }
        ImGui::PopID();
        if (i == 0) {
            focusFirst = false;
        }
    }
    if (ListRow("##browse", width, 92, Pal().accent, "Browse the SD card...", "Pick a disc image stored somewhere else",
                nullptr, nullptr, focusFirst)) {
        Go(ui, Screen::Browse);
        ui.entriesLoaded = false;
        ui.focusName.clear();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ui.focusPending = false;

    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawMessage(ui);
    DrawFooter({{'A', "Select"}, {'B', "Back"}}, FreeSpaceText());
}

// ---------------------------------------------------------------------------------------------
// Confirmation dialogs
// ---------------------------------------------------------------------------------------------

void BeginInstall(Ui& ui) {
    const uint64_t free = SwitchImport::FreeSpaceBytes();
    // A fresh install needs the whole game's worth; reinstalling overwrites the files already there.
    const bool replacing = ui.dataState != DataState::Missing;
    const uint64_t needed = replacing ? SwitchImport::kReplaceFreeBytes : SwitchImport::kRequiredFreeBytes;
    if (free < needed) {
        ui.resultOk = false;
        ui.resultMessage = Fmt("Not enough free space on the SD card: about %s is needed, %s is free. Free up some space on the SD card and try again.",
                               FormatBytes(needed).c_str(), FormatBytes(free).c_str());
        Go(ui, Screen::Done);
        return;
    }
    ui.installing = ui.pendingImage;
    ui.job = std::make_unique<SwitchImport::ImportJob>();
    const std::string error = ui.job->Start(ui.installing, ui.dataRoot);
    if (!error.empty()) {
        ui.job.reset();
        ui.resultOk = false;
        ui.resultMessage = error;
        Go(ui, Screen::Done);
        return;
    }
    ui.samples.clear();
    ui.samples.emplace_back(Clock::now(), 0);
    Go(ui, Screen::Progress);
}

void DrawDialog(Ui& ui) {
    const float x = 200, y = 150, w = 880, h = 380;
    SwitchTheme::FillSurface(g.dl, g.P(x, y), g.P(x + w, y + h), Pal().panel, 22.0f * g.s, false, false);
    g.dl->AddRect(g.P(x, y), g.P(x + w, y + h), Pal().border, 22.0f * g.s, 0, 1.0f * g.s);

    Text(x + 44, y + 40, 38, Pal().text, "Install Mario Kart Wii?");
    const std::string fit1 = Fit(24, ShortPath(ui.pendingImage.parts[0]), w - 88, true);
    Text(x + 44, y + 110, 24, Pal().text, fit1.c_str());
    const std::string line2 = ui.dataState == DataState::Missing
                                  ? Fmt("Unpacks to %s and uses about 2.7 GB.", ShortPath(ui.dataRoot.string()).c_str())
                                  : Fmt("Unpacks over %s; little extra space is needed.", ShortPath(ui.dataRoot.string()).c_str());
    const std::string fit2 = Fit(21, line2, w - 88, false);
    Text(x + 44, y + 154, 21, Pal().muted, fit2.c_str());
    const char* line3 = ui.dataState == DataState::Ready ? "This replaces the game data that is already installed."
                                                         : "It takes about 6 minutes. Keep the console on.";
    TextFit(x + 44, y + 190, 21, Pal().muted, line3, w - 88);

    const float by = y + h - 112;
    if (ui.focusPending) {
        ui.sel = 1;  // Install
    }
    if (Button("##cancel", "Cancel", nullptr, x + 44, by, 380, 76, Tone::Normal)) {
        Go(ui, ui.dialogBack);
    }
    if (Button("##confirm", "Install", nullptr, x + w - 44 - 380, by, 380, 76, Tone::Primary, true,
               ui.focusPending)) {
        BeginInstall(ui);
    }
    ui.focusPending = false;
    if (g_in.back) {
        Go(ui, ui.dialogBack);
    }
    DrawFooter({{'A', "Select"}, {'B', "Cancel"}}, "");
}

// ---------------------------------------------------------------------------------------------
// Install progress and result
// ---------------------------------------------------------------------------------------------

void DrawProgressBar(float x, float y, float w, float h, double fraction) {
    const float radius = h * 0.5f;
    g.dl->AddRectFilled(g.P(x, y), g.P(x + w, y + h), IM_COL32(0x2A, 0x2A, 0x2A, 255), radius * g.s);
    const float fill = static_cast<float>(std::clamp(fraction, 0.0, 1.0)) * w;
    if (fill > 1.0f) {
        g.dl->AddRectFilled(g.P(x, y), g.P(x + std::max(fill, h), y + h), Pal().accent, radius * g.s);
    }
}

// The big percentage, bar, amounts and speed shared by the import and download screens.
void DrawProgressBody(Ui& ui, uint64_t done, uint64_t total) {
    const double fraction = total != 0 ? std::min(1.0, static_cast<double>(done) / static_cast<double>(total)) : 0.0;

    // Speed over roughly the last five seconds.
    const auto now = Clock::now();
    if (now - ui.samples.back().first >= std::chrono::milliseconds(500)) {
        ui.samples.emplace_back(now, done);
    }
    while (ui.samples.size() > 2 && now - ui.samples[1].first > std::chrono::seconds(5)) {
        ui.samples.pop_front();
    }
    double bytesPerSecond = 0.0;
    if (ui.samples.size() >= 2) {
        const double dt = std::chrono::duration<double>(ui.samples.back().first - ui.samples.front().first).count();
        if (dt > 0.5 && ui.samples.back().second >= ui.samples.front().second) {
            bytesPerSecond = static_cast<double>(ui.samples.back().second - ui.samples.front().second) / dt;
        }
    }

    char percent[16];
    std::snprintf(percent, sizeof(percent), "%d%%", static_cast<int>(fraction * 100.0));
    TextCentered(640, 190, 84, Pal().text, total != 0 ? percent : "...");
    DrawProgressBar(160, 320, 960, 34, fraction);

    char line[96];
    if (total != 0) {
        std::snprintf(line, sizeof(line), "%s of %s", FormatBytes(done).c_str(), FormatBytes(total).c_str());
    } else {
        std::snprintf(line, sizeof(line), "Preparing...");
    }
    TextCentered(640, 376, 26, Pal().text, line);
    if (bytesPerSecond > 0.0 && total > done) {
        const int eta = static_cast<int>(static_cast<double>(total - done) / bytesPerSecond);
        std::snprintf(line, sizeof(line), "%.1f MB/s  -  about %d:%02d left", bytesPerSecond / 1e6, eta / 60, eta % 60);
        TextCentered(640, 418, 21, Pal().muted, line);
    }
    TextCentered(640, 540, 21, Pal().warn, "Keep the console on and leave the SD card in.");
}

void DrawProgress(Ui& ui) {
    DrawHeader("Installing", ShortPath(ui.installing.parts[0]).c_str());
    DrawProgressBody(ui, ui.job ? ui.job->BytesDone() : 0, ui.job ? ui.job->BytesTotal() : 0);

    if (ui.job && ui.job->Finished()) {
        const std::string error = ui.job->Finish();
        ui.job.reset();
        ui.resultOk = error.empty();
        ui.resultMessage = error;
        ui.retroResult = false;
        RefreshData(ui);
        Go(ui, Screen::Done);
    }
    DrawFooter({}, "");
}

// ---------------------------------------------------------------------------------------------
// Retro Rewind pack download
// ---------------------------------------------------------------------------------------------

// Opens what a download needs and nothing else does: sockets, an internet request (so the console
// keeps Wi-Fi up) and no auto-sleep. All of it is closed again when the download ends, because the
// launcher may hand the process to another program, which must not inherit an open session.
// Opens the network for the launcher. [keepAwake] stops the console sleeping meanwhile; a download needs
// that, the passive Rooms and Ranks pages do not.
void OpenRetroNetwork(Ui& ui, bool keepAwake = true) {
    if (ui.retroNetwork) {
        if (keepAwake && !ui.networkKeepsAwake) {
            appletSetAutoSleepDisabled(true);
            ui.networkKeepsAwake = true;
        }
        return;
    }
    socketInitializeDefault();
    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        if (R_SUCCEEDED(nifmCreateRequest(&ui.retroInternet, true))) {
            nifmRequestSubmit(&ui.retroInternet);
        }
    }
    if (keepAwake) {
        appletSetAutoSleepDisabled(true);
        ui.networkKeepsAwake = true;
    }
    ui.retroNetwork = true;
}

void CloseRetroNetwork(Ui& ui) {
    if (!ui.retroNetwork) {
        return;
    }
    if (ui.networkKeepsAwake) {
        appletSetAutoSleepDisabled(false);
        ui.networkKeepsAwake = false;
    }
    nifmRequestClose(&ui.retroInternet);
    ui.retroInternet = NifmRequest{};
    nifmExit();
    socketExit();
    ui.retroNetwork = false;
}

void BeginRetroDownload(Ui& ui) {
    ui.retroResult = true;
    // A download that was started before already holds most of its space.
    const uint64_t needed = FileExists(kRetroRewindPartialDir) ? (300ull << 20) : RetroRewindDownload::RequiredFreeBytes();
    const uint64_t free = SwitchImport::FreeSpaceBytes();
    if (free < needed) {
        ui.resultOk = false;
        ui.resultMessage = Fmt("Not enough free space on the SD card: about %s is needed, %s is free. Free up some space on the SD card and try again.",
                               FormatBytes(needed).c_str(), FormatBytes(free).c_str());
        Go(ui, Screen::Done);
        return;
    }
    OpenRetroNetwork(ui);
    ui.retroStopping = false;
    ui.retroJob = std::make_unique<RetroRewindDownload::Job>();
    ui.retroJob->Start(kRetroRewindInstallDir, RuntimeConfigFile::ApplicationDataDirectory() / "cacert.pem");
    ui.samples.clear();
    ui.samples.emplace_back(Clock::now(), 0);
    Go(ui, Screen::RetroProgress);
}

void DrawRetroDialog(Ui& ui) {
    const float x = 200, y = 150, w = 880, h = 380;
    SwitchTheme::FillSurface(g.dl, g.P(x, y), g.P(x + w, y + h), Pal().panel, 22.0f * g.s, false, false);
    g.dl->AddRect(g.P(x, y), g.P(x + w, y + h), Pal().border, 22.0f * g.s, 0, 1.0f * g.s);

    const bool resume = FileExists(kRetroRewindPartialDir);
    const bool update = RetroPackOutdated(ui);
    Text(x + 44, y + 40, 38, Pal().text,
         update ? "Update Retro Rewind?" : ui.retroRewindPack ? "Download Retro Rewind again?" : "Download Retro Rewind?");
    const std::string line1 = Fmt("Version %s, straight from the official Retro Rewind server.", RetroRewindDownload::PinnedVersion());
    TextFit(x + 44, y + 110, 24, Pal().text, line1.c_str(), w - 88);
    TextFit(x + 44, y + 154, 21, Pal().muted,
            resume ? "Continues the download that was started before."
            : update ? "Usually a small update. A very old pack is downloaded again (about 1.8 GB)."
                     : "About 1.8 GB to download; needs Wi-Fi and 2.3 GB free on the SD card.", w - 88);
    TextFit(x + 44, y + 190, 21, Pal().muted, "It can take 10 to 30 minutes. Keep the console on.", w - 88);
    if (ui.retroRewindPack) {
        TextFit(x + 44, y + 226, 21, Pal().muted, "The pack you have now stays in use until the new one is complete.", w - 88);
    }

    const float by = y + h - 112;
    if (ui.focusPending) {
        ui.sel = 1;  // Download
    }
    if (Button("##cancel", "Cancel", nullptr, x + 44, by, 380, 76, Tone::Normal)) {
        Go(ui, Screen::Home);
    }
    if (Button("##confirm", resume ? "Continue" : "Download", nullptr, x + w - 44 - 380, by, 380, 76, Tone::Primary,
               true, ui.focusPending)) {
        BeginRetroDownload(ui);
    }
    ui.focusPending = false;
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawFooter({{'A', "Select"}, {'B', "Cancel"}}, FreeSpaceText());
}

void DrawRetroProgress(Ui& ui) {
    DrawHeader("Downloading Retro Rewind", RetroRewindDownload::PinnedVersion());
    DrawProgressBody(ui, ui.retroJob ? ui.retroJob->BytesDone() : 0, ui.retroJob ? ui.retroJob->BytesTotal() : 0);
    if (ui.retroStopping) {
        TextCentered(640, 470, 24, Pal().text, "Stopping...");
    } else if (ui.retroJob && ui.retroJob->Reconnecting()) {
        TextCentered(640, 470, 24, Pal().warn, "Connection lost. Trying again...");
    }

    if (g_in.back && ui.retroJob && !ui.retroStopping) {
        ui.retroJob->Cancel();
        ui.retroStopping = true;
    }
    if (ui.retroJob && ui.retroJob->Finished()) {
        const std::string error = ui.retroJob->Finish();
        ui.retroJob.reset();
        CloseRetroNetwork(ui);
        ui.resultOk = error.empty();
        ui.resultMessage = error;
        ui.retroResult = true;
        RefreshData(ui);
        Go(ui, Screen::Done);
    }
    DrawFooter(ui.retroStopping ? std::vector<Hint>{} : std::vector<Hint>{{'B', "Stop (progress is kept)"}}, "");
}

void DrawDone(Ui& ui) {
    const bool retro = ui.retroResult;
    DrawHeader(ui.resultOk ? "Installed" : retro ? "Download not finished" : "Install failed", nullptr);

    // Status badge.
    const ImU32 color = ui.resultOk ? Pal().good : Pal().bad;
    g.dl->AddCircleFilled(g.P(640, 220), 56.0f * g.s, color);
    if (ui.resultOk) {
        g.dl->AddPolyline(std::array<ImVec2, 3>{g.P(614, 222), g.P(634, 244), g.P(670, 198)}.data(), 3,
                          IM_COL32(255, 255, 255, 255), 0, 9.0f * g.s);
    } else {
        g.dl->AddLine(g.P(616, 196), g.P(664, 244), IM_COL32(255, 255, 255, 255), 9.0f * g.s);
        g.dl->AddLine(g.P(664, 196), g.P(616, 244), IM_COL32(255, 255, 255, 255), 9.0f * g.s);
    }
    if (ui.resultOk) {
        TextCentered(640, 296, 34, Pal().text, retro ? "Retro Rewind is ready." : "Mario Kart Wii is ready to play.");
    } else {
        // Wrap the message over two lines.
        std::string message = ui.resultMessage;
        std::string second;
        const size_t maxChars = 78;
        if (message.size() > maxChars) {
            size_t cut = message.rfind(' ', maxChars);
            if (cut == std::string::npos) {
                cut = maxChars;
            }
            second = message.substr(cut + 1);
            message = message.substr(0, cut);
        }
        TextCentered(640, 296, 24, Pal().text, message.c_str());
        if (!second.empty()) {
            const std::string fit = Fit(24, second, 1100, false);
            TextCentered(640, 332, 24, Pal().text, fit.c_str());
        }
    }

    const float bx = 380, bw = 520;
    float by = 392;
    if (retro) {
        // Playing Retro Rewind is the banner's job (from the regular game it means switching
        // programs), so a finished download just goes back to the menu.
        if (!ui.resultOk) {
            if (Button("##retry", "Try again", nullptr, bx, by, bw, 74, Tone::Primary, true, ui.focusPending)) {
                Go(ui, Screen::RetroDialog);
            }
            by += 86;
        }
        if (Button("##menu", "Back to menu", nullptr, bx, by, bw, 74, ui.resultOk ? Tone::Primary : Tone::Normal, true,
                   ui.resultOk && ui.focusPending)) {
            Go(ui, Screen::Home);
        }
    } else if (ui.resultOk) {
        if (Button("##play", "Play now", nullptr, bx, by, bw, 74, Tone::Primary, true, ui.focusPending)) {
            if (RuntimeProduct::HasModCode() && (!ui.retroRewindPack || RetroPackOutdated(ui))) {
                Go(ui, Screen::Home);  // the Retro Rewind card there offers the pack
            } else {
                ui.starting = true;
            }
        }
        by += 86;
        if (Button("##menu", "Back to menu", nullptr, bx, by, bw, 74, Tone::Normal)) {
            Go(ui, Screen::Home);
        }
    } else {
        if (Button("##retry", "Back to import", nullptr, bx, by, bw, 74, Tone::Primary, true, ui.focusPending)) {
            ui.images = SwitchImport::FindDiscImages();
            Go(ui, Screen::Import);
        }
        by += 86;
        if (Button("##menu", "Back to menu", nullptr, bx, by, bw, 74, Tone::Normal)) {
            Go(ui, Screen::Home);
        }
    }
    ui.focusPending = false;
    DrawMessage(ui);
    DrawFooter({{'A', "Select"}}, FreeSpaceText());
}

// ---------------------------------------------------------------------------------------------
// Mods
// ---------------------------------------------------------------------------------------------

// The next .zip in the Mods folder that has no unpacked folder yet, "" when there is none.
std::string NextModZip(const Ui& ui) {
    std::vector<std::string> zips;
    std::error_code ec;
    for (fs::directory_iterator it(SwitchMods::kFolder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && Lower(it->path().extension().string()) == ".zip") {
            zips.push_back(it->path().filename().string());
        }
    }
    std::sort(zips.begin(), zips.end());
    for (const std::string& zip : zips) {
        const std::string folder = std::string(SwitchMods::kFolder) + "/" + fs::path(zip).stem().string();
        if (!fs::exists(folder, ec) &&
            std::find(ui.zipFailed.begin(), ui.zipFailed.end(), zip) == ui.zipFailed.end()) {
            return zip;
        }
    }
    return {};
}

void DrawMods(Ui& ui) {
    if (ui.zipJob) {
        DrawHeader("Mods", "Unpacking a mod that was copied over as a .zip file.");
        const std::string name = Fit(26, ui.zipName, 1000, false);
        TextCentered(640, 150, 26, Pal().text, name.c_str());
        DrawProgressBody(ui, ui.zipJob->BytesDone(), ui.zipJob->BytesTotal());
        if (ui.zipJob->Finished()) {
            const std::string error = ui.zipJob->Finish();
            ui.zipJob.reset();
            if (!error.empty()) {
                ui.zipFailed.push_back(ui.zipName);
                Notify(ui, ui.zipName + ": " + error, Pal().warn, 10);
            } else {
                ui.modsChanged = true;
            }
            ui.modsLoaded = false;  // look again: another zip may be waiting
        }
        DrawFooter({}, "");
        return;
    }
    if (!ui.modsLoaded) {
        std::error_code ec;
        fs::create_directories(SwitchMods::kFolder, ec);
        if (const std::string zip = NextModZip(ui); !zip.empty()) {
            ui.zipName = zip;
            ui.zipJob = std::make_unique<ZipExtract::Job>();
            ui.zipJob->Start(std::string(SwitchMods::kFolder) + "/" + zip,
                             std::string(SwitchMods::kFolder) + "/" + fs::path(zip).stem().string());
            ui.samples.clear();
            ui.samples.emplace_back(Clock::now(), 0);
            return;
        }
        ui.mods = SwitchMods::List();
        ui.modsLoaded = true;
        ui.modDeleteArmed.clear();
    }
    DrawHeader("Mods", "Folders in /switch/WiiCompiled/Mods. The one at the top wins when two change the same file.");

    if (ui.mods.empty()) {
        TextCentered(640, 250, 28, Pal().text, "No mods yet.");
        TextCentered(640, 300, 21, Pal().muted, "Copy each mod, as a .zip or as its folder (the one with \"riivolution\" inside),");
        TextCentered(640, 330, 21, Pal().muted, "into /switch/WiiCompiled/Mods on the SD card, then come back here.");
        ui.focusPending = false;
        if (g_in.back) {
            Go(ui, Screen::Home);
        }
        DrawMessage(ui);
        DrawFooter({{'B', "Back"}}, FreeSpaceText());
        return;
    }

    if (ui.focusPending) {
        ui.sel = 0;
        ui.focusPending = false;
    }
    const int count = static_cast<int>(ui.mods.size());
    const int sel = std::clamp(ui.sel, 0, count - 1);
    // Six rows fit above the message line; the window follows the highlight.
    constexpr int kRows = 6;
    const int first = std::clamp(sel - kRows / 2, 0, std::max(0, count - kRows));
    // Rows above the window still count as items, so the highlight index stays the list index.
    for (int i = 0; i < first; ++i) {
        NextItem(true);
    }
    float y = 150;
    int toggled = -1;
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const SwitchMods::Mod& mod = ui.mods[static_cast<size_t>(i)];
        const std::string label = Fit(30, mod.name, 760, false);
        const std::string sub = Fmt("%s  -  priority %d of %d", i18n::Tr(mod.enabled ? "On" : "Off"), i + 1, count);
        ImGui::PushID(i);
        if (Button("##mod", label.c_str(), sub.c_str(), 160, y, 960, 62, mod.enabled ? Tone::Primary : Tone::Normal)) {
            toggled = i;
        }
        ImGui::PopID();
        y += 68;
    }
    for (int i = first + kRows; i < count; ++i) {
        NextItem(true);
    }

    SwitchMods::Mod& current = ui.mods[static_cast<size_t>(sel)];
    if (toggled >= 0) {
        SwitchMods::Mod& mod = ui.mods[static_cast<size_t>(toggled)];
        mod.enabled = !mod.enabled;
        SwitchMods::SetEnabled(mod, mod.enabled);
        ui.sel = toggled;
        ui.modsChanged = true;
        ui.modDeleteArmed.clear();
    } else if (g_in.x && sel > 0) {
        std::swap(ui.mods[static_cast<size_t>(sel)], ui.mods[static_cast<size_t>(sel - 1)]);
        SwitchMods::SaveOrder(ui.mods);
        ui.sel = sel - 1;
        ui.modsChanged = true;
        ui.modDeleteArmed.clear();
    } else if (g_in.y) {
        if (ui.modDeleteArmed == current.name) {
            const std::string name = current.name;
            if (SwitchMods::Delete(current)) {
                Notify(ui, Fmt("Deleted %s.", name.c_str()), Pal().good);
            } else {
                Notify(ui, Fmt("Could not delete %s.", name.c_str()));
            }
            ui.modsLoaded = false;
            ui.modsChanged = true;
        } else {
            ui.modDeleteArmed = current.name;
            Notify(ui, Fmt("Press Y again to delete %s from the SD card.", current.name.c_str()), Pal().warn, 4);
        }
    } else if (g_in.moveY != 0) {
        ui.modDeleteArmed.clear();
    }
    if (g_in.back) {
        if (ui.modsChanged) {
            Notify(ui, "Mod changes apply the next time the game starts.", Pal().good);
            ui.modsChanged = false;
        }
        Go(ui, Screen::Home);
    }
    DrawMessage(ui);
    DrawFooter({{'A', "On / off"}, {'X', "Move up"}, {'Y', "Delete"}, {'B', "Back"}}, FreeSpaceText());
}

// ---------------------------------------------------------------------------------------------
// Theme
// ---------------------------------------------------------------------------------------------

const char* LookName(SwitchTheme::Look look) {
    switch (look) {
    case SwitchTheme::Look::Glass: return "Glass";
    case SwitchTheme::Look::Aero: return "Aero";
    case SwitchTheme::Look::Skeuo: return "Skeuomorphic";
    default: return "Flat";
    }
}

bool SameTheme(const SwitchTheme::Theme& a, const SwitchTheme::Theme& b) {
    return a.name == b.name && a.look == b.look && a.top == b.top && a.bottom == b.bottom && a.accent == b.accent &&
           a.hasImage == b.hasImage;
}

void LoadThemeList(Ui& ui) {
    ui.themes = SwitchTheme::Presets();
    std::error_code ec;
    if (fs::is_directory(kThemeFolder, ec)) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(kThemeFolder, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".json" &&
                entry.file_size(ec) < 6'000'000) {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            if (ui.themes.size() >= 60) {
                break;
            }
            std::ifstream in(file, std::ios::binary);
            std::ostringstream text;
            text << in.rdbuf();
            SwitchTheme::Theme theme;
            if (SwitchTheme::ParseThemeJson(text.str(), &theme)) {
                theme.id = "file:" + file.filename().string();
                theme.sourceFile = file.string();
                ui.themes.push_back(theme);
            }
        }
    }
    ui.themesLoaded = true;
}

void DrawTheme(Ui& ui) {
    if (!ui.themesLoaded) {
        LoadThemeList(ui);
    }
    DrawHeader("Theme", "Pick a look for the launcher. Theme files from the phone go in /switch/WiiCompiled/Themes.");
    if (ui.focusPending) {
        const auto& current = SwitchTheme::Current();
        ui.sel = 0;
        for (size_t i = 0; i < ui.themes.size(); ++i) {
            if (SameTheme(ui.themes[i], current)) {
                ui.sel = static_cast<int>(i);
            }
        }
        ui.focusPending = false;
    }
    const int count = static_cast<int>(ui.themes.size());
    const int sel = std::clamp(ui.sel, 0, std::max(0, count - 1));
    constexpr int kRows = 6;
    const int first = std::clamp(sel - kRows / 2, 0, std::max(0, count - kRows));
    for (int i = 0; i < first; ++i) {
        NextItem(true);
    }
    float y = 150;
    int chosen = -1;
    const auto& current = SwitchTheme::Current();
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const SwitchTheme::Theme& theme = ui.themes[static_cast<size_t>(i)];
        const bool isCurrent = SameTheme(theme, current);
        const std::string label = Fit(30, theme.name, 700, false);
        std::string sub = i18n::Tr(LookName(theme.look));
        if (isCurrent) {
            sub += "  -  ";
            sub += i18n::Tr("In use");
        }
        ImGui::PushID(i);
        if (Button("##theme", label.c_str(), sub.c_str(), 160, y, 960, 62, isCurrent ? Tone::Primary : Tone::Normal)) {
            chosen = i;
        }
        // Colour chips: the two background colours and the accent.
        const float cx = 1070;
        const struct { uint32_t rgb; float dx; } chips[] = {{theme.top, 0}, {theme.bottom, 26}, {theme.accent, 52}};
        for (const auto& chip : chips) {
            const ImU32 c = IM_COL32((chip.rgb >> 16) & 255, (chip.rgb >> 8) & 255, chip.rgb & 255, 255);
            g.dl->AddCircleFilled(g.P(cx - 52 + chip.dx, y + 31), 10.0f * g.s, c);
            g.dl->AddCircle(g.P(cx - 52 + chip.dx, y + 31), 10.0f * g.s, IM_COL32(255, 255, 255, 170), 0, 1.5f * g.s);
        }
        ImGui::PopID();
        y += 68;
    }
    for (int i = first + kRows; i < count; ++i) {
        NextItem(true);
    }
    if (chosen >= 0) {
        SwitchTheme::Use(ui.themes[static_cast<size_t>(chosen)]);
        g_backgroundDirty = true;
        std::error_code ec;
        fs::create_directories(fs::path(kThemeFile).parent_path(), ec);
        if (SwitchTheme::SaveFile(kThemeFile)) {
            Notify(ui, Fmt("Theme: %s", ui.themes[static_cast<size_t>(chosen)].name.c_str()), Pal().good, 3);
        } else {
            Notify(ui, "The theme works now but could not be saved on the SD card.", Pal().warn, 6);
        }
        ui.sel = chosen;
    }
    if (g_in.x) {
        g_editActive = false;
        Go(ui, Screen::ThemeEdit);
        return;
    }
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawMessage(ui);
    DrawFooter({{'A', "Apply"}, {'X', "Make your own"}, {'B', "Back"}}, "");
}

// ---------------------------------------------------------------------------------------------
// Mii data
// ---------------------------------------------------------------------------------------------

void DrawMii(Ui& ui) {
    DrawHeader("Mii data", "Everything goes through the folder /switch/WiiCompiled/Mii on the SD card.");
    const fs::path database =
        RuntimeConfigFile::ApplicationDataDirectory() / "NAND" / "shared2" / "menu" / "FaceLib" / "RFL_DB.dat";
    const fs::path folder = "sdmc:/switch/WiiCompiled/Mii";
    const auto report = [&ui](const SwitchMiiData::Result& result) {
        Notify(ui, result.message, result.ok ? Pal().good : Pal().warn, 8);
    };

    const float bx = 240, bw = 800, bh = 86;
    float y = 170;
    if (Button("##export", "Save my Miis to the SD card", "Copies the game's Mii database there as RFL_DB.dat.", bx, y, bw,
               bh, Tone::Normal, true, ui.focusPending)) {
        report(SwitchMiiData::Export(database, folder));
    }
    y += bh + 14;
    if (Button("##add", "Add single Miis", "Adds every .rcd, .mii or .miigx file in the folder to a free slot.", bx, y,
               bw, bh, Tone::Normal)) {
        report(SwitchMiiData::AddSingleMiis(database, folder));
    }
    y += bh + 14;
    if (Button("##replace", "Replace all my Miis", "Uses the RFL_DB.dat in the folder instead. The old one is kept as a backup.",
               bx, y, bw, bh, Tone::Danger)) {
        report(SwitchMiiData::Replace(database, folder));
    }
    ui.focusPending = false;
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawMessage(ui);
    DrawFooter({{'A', "Select"}, {'B', "Back"}}, "");
}

// ---------------------------------------------------------------------------------------------
// SD card browser
// ---------------------------------------------------------------------------------------------

std::string ChildPath(const std::string& dir, const std::string& name) {
    return !dir.empty() && dir.back() == '/' ? dir + name : dir + "/" + name;
}

std::string ParentPath(const std::string& dir) {
    if (dir.size() <= 6) {  // "sdmc:/"
        return "sdmc:/";
    }
    std::string p = dir;
    while (!p.empty() && p.back() == '/') {
        p.pop_back();
    }
    const size_t slash = p.find_last_of('/');
    if (slash == std::string::npos) {
        return "sdmc:/";
    }
    p.erase(slash);
    return p.size() < 6 ? "sdmc:/" : p;
}

bool IsRoot(const std::string& dir) {
    return dir.size() <= 6;
}

void LoadEntries(Ui& ui) {
    ui.entries.clear();
    if (!IsRoot(ui.cwd)) {
        BrowseEntry up;
        up.name = "Up one folder";
        up.isDir = true;
        up.isUp = true;
        ui.entries.push_back(std::move(up));
    }
    std::vector<BrowseEntry> dirs;
    std::vector<BrowseEntry> files;
    std::error_code ec;
    for (auto it = fs::directory_iterator(ui.cwd, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code typeEc;
        BrowseEntry entry;
        entry.name = it->path().filename().string();
        if (entry.name.empty()) {
            continue;
        }
        entry.isDir = it->is_directory(typeEc);
        if (entry.isDir) {
            dirs.push_back(std::move(entry));
            continue;
        }
        const std::string ext = Lower(it->path().extension().string());
        const bool discExt = ext == ".iso" || ext == ".gcm" || ext == ".wbfs";
        if (!discExt) {
            continue;
        }
        entry.size = fs::file_size(it->path(), typeEc);
        if (discExt) {
            DiscImage disc;
            if (SwitchImport::InspectDiscFile(ChildPath(ui.cwd, entry.name), disc)) {
                entry.isDisc = true;
                entry.disc = std::move(disc);
            }
        }
        files.push_back(std::move(entry));
    }
    const auto byName = [](const BrowseEntry& a, const BrowseEntry& b) { return Lower(a.name) < Lower(b.name); };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    for (auto& e : dirs) ui.entries.push_back(std::move(e));
    for (auto& e : files) ui.entries.push_back(std::move(e));
}

// Small icons drawn with primitives (the system font has no folder/file glyphs).
void DrawEntryIcon(const BrowseEntry& e, ImVec2 topLeft, float size) {
    const ImVec2 a = topLeft;
    const ImVec2 b(a.x + size, a.y + size * 0.8f);
    if (e.isUp) {
        g.dl->AddTriangleFilled(ImVec2(a.x + size * 0.5f, a.y), ImVec2(a.x, a.y + size * 0.6f),
                                ImVec2(a.x + size, a.y + size * 0.6f), Pal().muted);
        g.dl->AddRectFilled(ImVec2(a.x + size * 0.35f, a.y + size * 0.55f), ImVec2(a.x + size * 0.65f, a.y + size * 0.9f),
                            Pal().muted);
    } else if (e.isDir) {
        g.dl->AddRectFilled(ImVec2(a.x, a.y + size * 0.08f), ImVec2(a.x + size * 0.45f, a.y + size * 0.3f), Pal().warn,
                            3.0f * g.s);
        g.dl->AddRectFilled(ImVec2(a.x, a.y + size * 0.2f), b, Pal().warn, 4.0f * g.s);
    } else if (e.isDisc) {
        const ImU32 c = e.disc.Supported() ? Pal().good : Pal().muted;
        const ImVec2 center(a.x + size * 0.5f, a.y + size * 0.5f);
        g.dl->AddCircleFilled(center, size * 0.5f, c);
        g.dl->AddCircleFilled(center, size * 0.16f, Pal().panel);
    } else {
        g.dl->AddRectFilled(ImVec2(a.x + size * 0.12f, a.y), ImVec2(a.x + size * 0.88f, a.y + size), Pal().border,
                            4.0f * g.s);
        g.dl->AddRectFilled(ImVec2(a.x + size * 0.28f, a.y + size * 0.3f), ImVec2(a.x + size * 0.72f, a.y + size * 0.38f),
                            Pal().muted);
        g.dl->AddRectFilled(ImVec2(a.x + size * 0.28f, a.y + size * 0.5f), ImVec2(a.x + size * 0.72f, a.y + size * 0.58f),
                            Pal().muted);
    }
}

void DrawBrowse(Ui& ui) {
    if (!ui.entriesLoaded) {
        LoadEntries(ui);
        ui.entriesLoaded = true;
    }
    DrawHeader("Browse SD card", nullptr);
    const std::string pathText = Fit(22, IsRoot(ui.cwd) ? "SD card" : "SD card" + ShortPath(ui.cwd), 1150, true);
    Text(64, 106, 22, Pal().muted, pathText.c_str());

    const float rowH = 64;
    const float gap = 8;
    ImGui::SetCursorScreenPos(g.P(64, 142));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, gap * g.s));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8.0f * g.s);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, Pal().border);
    ImGui::BeginChild("##browse", g.Sz(1152, 456), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav);

    const float width = 1138;
    int focusIndex = -1;
    if (ui.focusPending || !ui.focusName.empty()) {
        focusIndex = 0;
        for (size_t i = 0; i < ui.entries.size(); ++i) {
            if (!ui.focusName.empty() && ui.entries[i].name == ui.focusName) {
                focusIndex = static_cast<int>(i);
                break;
            }
        }
        // First entry that is not the "up" row is the natural landing spot in a fresh folder.
        if (ui.focusName.empty() && ui.entries.size() > 1 && ui.entries[0].isUp) {
            focusIndex = 1;
        }
    }

    if (focusIndex >= 0) {
        ui.sel = focusIndex;
        ui.selMoved = true;
    }
    ui.sel = std::clamp(ui.sel, 0, std::max(0, static_cast<int>(ui.entries.size()) - 1));
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(ui.entries.size()), (rowH + gap) * g.s);
    clipper.IncludeItemByIndex(ui.sel);
    std::string enterDir;
    bool goUp = false;
    std::string pickedFileName;
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const BrowseEntry& e = ui.entries[static_cast<size_t>(i)];
            ImGui::PushID(i);
            const bool clicked = ImGui::InvisibleButton("##entry", g.Sz(width, rowH));
            const bool selected = i == ui.sel;
            if (selected && ui.selMoved) {
                ImGui::SetScrollHereY(0.5f);
            }
            const bool pressed = clicked || (g_in.activate && selected);
            const bool active = selected || ImGui::IsItemActive();
            const ImVec2 a = ImGui::GetItemRectMin();
            const ImVec2 b = ImGui::GetItemRectMax();
            const float radius = 12.0f * g.s;
            SwitchTheme::FillSurface(g.dl, a, b, active ? Pal().panelHi : Pal().panel, radius, false, active);
            if (active) {
                g.dl->AddRect(ImVec2(a.x - 2 * g.s, a.y - 2 * g.s), ImVec2(b.x + 2 * g.s, b.y + 2 * g.s),
                              IM_COL32(255, 255, 255, 235), radius + 2 * g.s, 0, 3.0f * g.s);
            }
            DrawEntryIcon(e, ImVec2(a.x + 20 * g.s, a.y + 14 * g.s), 36.0f * g.s);
            const float left = (a.x - g.ox) / g.s + 76;
            const float top = a.y / g.s;
            std::string right;
            ImU32 rightColor = Pal().muted;
            if (e.isDisc) {
                right = e.disc.Supported() ? Fmt("Mario Kart Wii (PAL)  -  %s", FormatBytes(e.disc.totalSize).c_str())
                                           : Fmt("Game ID %s  -  %s",
                                                 (e.disc.gameId.empty() ? std::string(i18n::Tr("unknown")) : e.disc.gameId).c_str(),
                                                 FormatBytes(e.disc.totalSize).c_str());
                rightColor = e.disc.Supported() ? Pal().good : Pal().muted;
            } else if (!e.isDir) {
                right = FormatBytes(e.size);
            }
            const float rightWidth = right.empty() ? 0.0f : TextWidth(20, right.c_str()) / g.s + 20;
            const std::string name = Fit(26, e.name, width - 76 - rightWidth - 28, false);
            Text(left, top + 17, 26, e.isUp ? Pal().muted : Pal().text, name.c_str());
            if (!right.empty()) {
                TextRight((b.x - g.ox) / g.s - 24, top + 21, 20, rightColor, right.c_str());
            }
            if (pressed) {
                if (e.isUp) {
                    goUp = true;
                } else if (e.isDir) {
                    enterDir = e.name;
                } else {
                    pickedFileName = e.name;
                }
            }
            ImGui::PopID();
        }
    }
    clipper.End();
    ui.itemCounter = static_cast<int>(ui.entries.size());
    ui.enabled.assign(ui.entries.size(), 1);
    if (ui.entries.empty()) {
        Text(64 + 8, 142 / 1.0f + 4, 24, Pal().muted, "This folder is empty.");
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ui.focusPending = false;
    ui.focusName.clear();

    // Actions.
    if (goUp || g_in.back) {
        if (IsRoot(ui.cwd)) {
            Go(ui, Screen::Home);
        } else {
            const std::string cameFrom = fs::path(ui.cwd).filename().string();
            ui.cwd = ParentPath(ui.cwd);
            ui.focusName = cameFrom;
            ui.entriesLoaded = false;
            ui.focusPending = true;
        }
    } else if (!enterDir.empty()) {
        ui.cwd = ChildPath(ui.cwd, enterDir);
        ui.entriesLoaded = false;
        ui.focusName.clear();
        ui.focusPending = true;
    } else if (!pickedFileName.empty()) {
        for (const BrowseEntry& e : ui.entries) {
            if (e.name != pickedFileName) {
                continue;
            }
            if (e.isDisc && e.disc.Supported()) {
                StartInstallDialog(ui, e.disc, Screen::Browse);
            } else if (e.isDisc) {
                Notify(ui, "Only PAL Mario Kart Wii (game ID RMCP01) is supported.");
            } else {
                Notify(ui, "That is not a Wii disc image (.iso, .wbfs or .gcm).", Pal().muted);
            }
            break;
        }
    }
    DrawMessage(ui);
    DrawFooter({{'A', "Open"}, {'B', "Back"}}, FreeSpaceText());
}

// ---------------------------------------------------------------------------------------------
// Input and frame loop
// ---------------------------------------------------------------------------------------------

void HandleEvents(const AuroraEvent* events) {
    PollTouchScreen();
    if (events == nullptr) {
        return;
    }
    for (const AuroraEvent* ev = events; ev->type != AURORA_NONE; ++ev) {
        if (ev->type == AURORA_EXIT) {
            // Closed from the home menu: end the process directly, as the in-game exit does.
            AuroraSwitchRestoreControllers();
            std::_Exit(EXIT_SUCCESS);
        }
        if (ev->type == AURORA_SDL_EVENT) {
            FeedInput(ev->sdl);
        }
    }
}

// Full-screen splash shown from Play until the game draws its first frame (the game takes several
// seconds to start, and this stays on screen the whole time).
void DrawStarting() {
    // The disc's own Wii Menu banner when the game data has one. The game's startup screen draws
    // the same banner and carries the animation on from here.
    if (BootBanner::Draw(g.dl, 0.0f, 0.0f, g.display.x, g.display.y)) {
        return;
    }
    // Same look as the game's own startup screen, which takes over from here.
    g.dl->AddRectFilled(ImVec2(0, 0), g.display, IM_COL32(0, 0, 0, 255));
    TextCentered(640, 340, 40, IM_COL32(255, 255, 255, 255), "DriftDroid");
}

// ---------------------------------------------------------------------------------------------
// Rooms and Ranks
// ---------------------------------------------------------------------------------------------

constexpr const char* kRwfcHost = "rwfc.net";

// Names carry private-use and emoji characters the launcher's font does not have; drop them.
std::string CleanName(const std::string& in) {
    std::string out;
    for (size_t i = 0; i < in.size();) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + n > in.size()) {
            break;
        }
        bool keep = true;
        if (n == 4) {
            keep = false;
        } else if (n == 3) {
            const uint32_t cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(in[i + 1]) & 0x3F) << 6) |
                                (static_cast<unsigned char>(in[i + 2]) & 0x3F);
            keep = !(cp >= 0xE000 && cp <= 0xF8FF) && !(cp >= 0xFE00 && cp <= 0xFE0F) && cp != 0x200D;
        } else if (n == 1 && c < 0x20) {
            keep = false;
        }
        if (keep) {
            out.append(in, i, n);
        }
        i += n;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out.empty() ? std::string("Player") : out;
}

// Drops the characters the launcher's font cannot draw (they would show as "?").
std::string Renderable(const std::string& in) {
    if (g.font == nullptr) {
        return in;
    }
    std::string out;
    for (size_t i = 0; i < in.size();) {
        unsigned int cp = 0;
        const int n = ImTextCharFromUtf8(&cp, in.c_str() + i, in.c_str() + in.size());
        if (n <= 0) {
            break;
        }
        if (cp < 0x80 || g.font->FindGlyphNoFallback(static_cast<ImWchar>(cp)) != nullptr) {
            out.append(in, i, static_cast<size_t>(n));
        }
        i += static_cast<size_t>(n);
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(0, 1);
    }
    return out.empty() ? std::string("Player") : out;
}

std::string GroupDigits(long long v) {
    std::string digits = std::to_string(v < 0 ? -v : v);
    for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) {
        digits.insert(static_cast<size_t>(i), ",");
    }
    return v < 0 ? "-" + digits : digits;
}

// One GET with a few retries while the Wi-Fi connection is still coming up.
SwitchNet::Response GetWithRetry(const std::string& path) {
    const std::filesystem::path ca = RuntimeConfigFile::ApplicationDataDirectory() / "cacert.pem";
    SwitchNet::Response res;
    for (int attempt = 0; attempt < 6; ++attempt) {
        res = SwitchNet::HttpsGet(kRwfcHost, path, ca);
        if (res.error != "no network" && res.error != "could not connect") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    }
    return res;
}

void RoomsWorker() {
    const SwitchNet::Response res = GetWithRetry("/api/roomstatus");
    SwitchNet::Json root;
    std::vector<RoomInfo> rooms;
    int total = 0;
    std::string error = res.error;
    if (error.empty() && !res.Ok()) {
        error = "server answered " + std::to_string(res.status);
    }
    if (error.empty() && !SwitchNet::ParseJson(res.body, &root)) {
        error = "unreadable answer";
    }
    if (error.empty()) {
        const SwitchNet::Json* list = root.Get("rooms");
        if (list != nullptr) {
            for (const SwitchNet::Json& r : list->array) {
                if (r.Bool("isSuspended") || r.Bool("suspend")) {
                    continue;
                }
                RoomInfo info;
                const SwitchNet::Json* players = r.Get("players");
                if (players != nullptr) {
                    for (const SwitchNet::Json& pl : players->array) {
                        if (pl.Bool("isSuspended")) {
                            continue;
                        }
                        RoomPlayer rp;
                        std::string name = pl.Str("name");
                        if (name.empty()) {
                            if (const SwitchNet::Json* mii = pl.Get("mii")) {
                                name = mii->Str("name");
                            }
                        }
                        rp.name = CleanName(name);
                        if (const SwitchNet::Json* mii = pl.Get("mii")) {
                            SwitchMiiFace::FromBase64(mii->Str("data"), &rp.face);
                        }
                        rp.friendCode = pl.Str("friendCode");
                        rp.vr = pl.Has("vr") ? static_cast<int>(pl.Num("vr")) : -1;
                        rp.host = pl.Bool("isOpenHost");
                        info.players.push_back(std::move(rp));
                    }
                }
                if (info.players.empty()) {
                    continue;
                }
                const std::string roomType = r.Str("roomType");
                const std::string type = r.Str("type");
                if (!roomType.empty()) {
                    info.label = roomType;
                } else if (!r.Bool("isPublic", true) || type == "private") {
                    info.label = "Private room";
                } else if (type == "anybody") {
                    info.label = "Worldwide";
                } else {
                    info.label = type.empty() ? "Room" : type;
                }
                info.averageVr = r.Has("averageVR") ? static_cast<int>(r.Num("averageVR")) : -1;
                if (const SwitchNet::Json* race = r.Get("race")) {
                    info.track = race->Str("trackName");
                }
                rooms.push_back(std::move(info));
            }
        }
        total = root.Has("totalPlayers") ? static_cast<int>(root.Num("totalPlayers")) : 0;
        std::stable_sort(rooms.begin(), rooms.end(),
                         [](const RoomInfo& a, const RoomInfo& b) { return a.players.size() > b.players.size(); });
        if (total == 0) {
            for (const RoomInfo& r : rooms) {
                total += static_cast<int>(r.players.size());
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_online.mutex);
        if (error.empty()) {
            g_online.rooms = std::make_shared<const std::vector<RoomInfo>>(std::move(rooms));
            g_online.totalPlayers = total;
            g_online.roomsError.clear();
        } else {
            g_online.roomsError = error;
        }
        g_online.roomsAt = Clock::now();
    }
    g_online.roomsState.store(static_cast<int>(error.empty() ? Fetch::Ready : Fetch::Failed), std::memory_order_release);
}

void RanksWorker() {
    const SwitchNet::Response res = GetWithRetry("/api/leaderboard/top/100");
    SwitchNet::Json root;
    std::vector<RankedPlayer> ranks;
    std::string error = res.error;
    if (error.empty() && !res.Ok()) {
        error = "server answered " + std::to_string(res.status);
    }
    if (error.empty() && !SwitchNet::ParseJson(res.body, &root)) {
        error = "unreadable answer";
    }
    if (error.empty()) {
        int position = 0;
        for (const SwitchNet::Json& p : root.array) {
            RankedPlayer rp;
            rp.name = CleanName(p.Str("name"));
            SwitchMiiFace::FromBase64(p.Str("miiData"), &rp.face);
            rp.friendCode = p.Str("friendCode");
            rp.vehicle = p.Str("vehiclePreference");
            rp.vr = static_cast<int>(p.Num("vr"));
            rp.rank = p.Has("rank") ? static_cast<int>(p.Num("rank")) : ++position;
            if (const SwitchNet::Json* stats = p.Get("vrStats")) {
                rp.day = static_cast<int>(stats->Num("last24Hours"));
                rp.week = static_cast<int>(stats->Num("lastWeek"));
                rp.month = static_cast<int>(stats->Num("lastMonth"));
            }
            ranks.push_back(std::move(rp));
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_online.mutex);
        if (error.empty()) {
            g_online.ranks = std::make_shared<const std::vector<RankedPlayer>>(std::move(ranks));
            g_online.ranksError.clear();
        } else {
            g_online.ranksError = error;
        }
        g_online.ranksAt = Clock::now();
    }
    g_online.ranksState.store(static_cast<int>(error.empty() ? Fetch::Ready : Fetch::Failed), std::memory_order_release);
}

// Joins a finished worker thread (a std::thread cannot be detached on this platform).
void ReapWorkers() {
    if (RoomsState() != Fetch::Loading && g_online.roomsThread.joinable()) {
        g_online.roomsThread.join();
    }
    if (RanksState() != Fetch::Loading && g_online.ranksThread.joinable()) {
        g_online.ranksThread.join();
    }
}

void StartRooms(Ui& ui, bool force) {
    ReapWorkers();
    if (RoomsState() == Fetch::Loading) {
        return;
    }
    const bool fresh = RoomsState() == Fetch::Ready && Clock::now() - g_online.roomsAt < std::chrono::seconds(45);
    if (fresh && !force) {
        return;
    }
    OpenRetroNetwork(ui, false);
    g_online.roomsState.store(static_cast<int>(Fetch::Loading), std::memory_order_release);
    g_online.roomsThread = std::thread(RoomsWorker);
}

void StartRanks(Ui& ui, bool force) {
    ReapWorkers();
    if (RanksState() == Fetch::Loading) {
        return;
    }
    const bool fresh = RanksState() == Fetch::Ready && Clock::now() - g_online.ranksAt < std::chrono::seconds(90);
    if (fresh && !force) {
        return;
    }
    OpenRetroNetwork(ui, false);
    g_online.ranksState.store(static_cast<int>(Fetch::Loading), std::memory_order_release);
    g_online.ranksThread = std::thread(RanksWorker);
}

// Ends the workers before the network is closed (they finish within the socket timeouts).
void StopOnlineWorkers() {
    if (g_online.roomsThread.joinable()) {
        g_online.roomsThread.join();
    }
    if (g_online.ranksThread.joinable()) {
        g_online.ranksThread.join();
    }
}

std::string AgoText(Clock::time_point at) {
    const long long s = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - at).count();
    if (s < 5) return i18n::Tr("just now");
    if (s < 90) return Fmt("%d seconds ago", static_cast<int>(s));
    return Fmt("%d minutes ago", static_cast<int>(s / 60));
}

// Shown in place of a list: loading, an error, or nothing yet.
void DrawStatusBlock(const char* text, bool error) {
    DetailPanel(240, 250, 800, 120);
    TextCentered(640, 292, 28, error ? Pal().warn : Pal().text, text);
}

// Pictures of the racers' Miis come from rwfc.net itself (the same host as the Rooms and Ranks data), by
// friend code; players it has no picture for, and the moments while one loads, get a plain avatar drawn from
// the Mii's own colours. Nothing here touches Nintendo's servers.
// A Mii's face with its top-left corner at (x, y) in launcher units, [size] units wide.
void DrawMiiPicture(const SwitchMiiFace::Face& face, const std::string& friendCode, float x, float y, float size) {
    ImTextureID texture = 0;
    if (!friendCode.empty()) {
        texture = SwitchImages::Get(kRwfcHost, "/api/leaderboard/player/" + friendCode, "miiImageBase64");
    }
    const ImVec2 a = g.P(x, y);
    const ImVec2 b = g.P(x + size, y + size);
    const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    if (texture != 0) {
        g.dl->AddCircleFilled(mid, size * g.s * 0.5f, IM_COL32(255, 255, 255, 40), 32);
        g.dl->AddImage(texture, a, b);
    } else {
        SwitchMiiFace::DrawAvatar(g.dl, mid, size * g.s, face.valid ? &face : nullptr);
    }
}

void DrawRooms(Ui& ui) {
    if (g_in.x) {
        StartRooms(ui, true);
    }
    const Fetch state = RoomsState();
    std::shared_ptr<const std::vector<RoomInfo>> roomsSnap;
    int total = 0;
    std::string error;
    Clock::time_point at{};
    {
        std::lock_guard<std::mutex> lock(g_online.mutex);
        roomsSnap = g_online.rooms;
        total = g_online.totalPlayers;
        error = g_online.roomsError;
        at = g_online.roomsAt;
    }
    const std::vector<RoomInfo>& rooms = *roomsSnap;
    if (state == Fetch::Ready || !rooms.empty()) {
        const std::string head = Fmt("%d racers online in %d rooms", total, static_cast<int>(rooms.size()));
        Text(64, 92, 20, Pal().muted, (head + "  -  " + AgoText(at) + (state == Fetch::Loading ? "  ..." : "")).c_str());
    } else {
        DrawHeader("Rooms", "Who is racing on Retro Rewind right now.");
    }
    if (rooms.empty()) {
        if (state == Fetch::Loading || state == Fetch::Idle) {
            DrawStatusBlock("Looking for rooms...", false);
        } else if (state == Fetch::Failed) {
            DrawStatusBlock(error == "no network" || error == "could not connect"
                                ? "No internet connection. Check the Switch's Wi-Fi."
                                : "Could not load the rooms. Try again with X.",
                            true);
        } else {
            DrawStatusBlock("Nobody is racing right now.", false);
        }
        if (g_in.back) {
            Go(ui, Screen::Home);
        }
        DrawFooter({{'X', "Refresh"}, {'B', "Back"}}, "");
        return;
    }

    if (ui.focusPending) {
        ui.sel = 0;
        ui.focusPending = false;
    }
    const int count = static_cast<int>(rooms.size());
    const int sel = std::clamp(ui.sel, 0, count - 1);
    constexpr int kRows = 6;
    const int first = std::clamp(sel - kRows / 2, 0, std::max(0, count - kRows));
    for (int i = 0; i < first; ++i) {
        NextItem(true);
    }
    float y = 128;
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const RoomInfo& room = rooms[static_cast<size_t>(i)];
        std::string detail = Fmt("%d players", static_cast<int>(room.players.size()));
        if (room.averageVr > 0) {
            detail += "  -  VR " + GroupDigits(room.averageVr);
        }
        if (!room.track.empty()) {
            detail += "  -  " + room.track;
        }
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(g.P(64, y));
        ListRow("##room", 600, 76, 0, Renderable(room.label).c_str(), detail, nullptr, nullptr, false);
        ImGui::PopID();
        y += 82;
    }
    for (int i = first + kRows; i < count; ++i) {
        NextItem(true);
    }

    // The players of the highlighted room.
    const RoomInfo& cur = rooms[static_cast<size_t>(sel)];
    DetailPanel(690, 128, 526, 484);
    Text(716, 142, 28, Pal().text, Fit(28, Renderable(cur.label), 470, false).c_str());
    float py = 188;
    int shown = 0;
    for (const RoomPlayer& pl : cur.players) {
        if (shown >= 11) {
            break;
        }
        DrawMiiPicture(pl.face, pl.friendCode, 716, py - 3, 30);
        Text(756, py, 22, Pal().text, Fit(22, Renderable(pl.name) + (pl.host ? "  *" : ""), 290, false).c_str());
        if (pl.vr >= 0) {
            TextRight(1190, py, 22, Pal().muted, GroupDigits(pl.vr).c_str());
        }
        py += 36;
        ++shown;
    }
    if (static_cast<int>(cur.players.size()) > shown) {
        Text(716, py, 20, Pal().muted, Fmt("+ %d more", static_cast<int>(cur.players.size()) - shown).c_str());
    }
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawFooter({{'X', "Refresh"}, {'B', "Back"}}, "");
}

void DrawRanks(Ui& ui) {
    if (g_in.x) {
        StartRanks(ui, true);
    }
    const Fetch state = RanksState();
    std::shared_ptr<const std::vector<RankedPlayer>> ranksSnap;
    std::string error;
    Clock::time_point at{};
    {
        std::lock_guard<std::mutex> lock(g_online.mutex);
        ranksSnap = g_online.ranks;
        error = g_online.ranksError;
        at = g_online.ranksAt;
    }
    const std::vector<RankedPlayer>& ranks = *ranksSnap;
    if (ranks.empty()) {
        DrawHeader("Ranks", "The VR leaderboard of Retro Rewind.");
        if (state == Fetch::Loading || state == Fetch::Idle) {
            DrawStatusBlock("Loading the leaderboard...", false);
        } else {
            DrawStatusBlock(error == "no network" || error == "could not connect"
                                ? "No internet connection. Check the Switch's Wi-Fi."
                                : "Could not load the leaderboard. Try again with X.",
                            true);
        }
        if (g_in.back) {
            Go(ui, Screen::Home);
        }
        DrawFooter({{'X', "Refresh"}, {'B', "Back"}}, "");
        return;
    }
    Text(64, 92, 20, Pal().muted, (std::string(i18n::Tr("Top players by VR")) + "  -  " + AgoText(at)).c_str());
    if (ui.focusPending) {
        ui.sel = 0;
        ui.focusPending = false;
    }
    const int count = static_cast<int>(ranks.size());
    const int sel = std::clamp(ui.sel, 0, count - 1);
    constexpr int kRows = 6;
    const int first = std::clamp(sel - kRows / 2, 0, std::max(0, count - kRows));
    for (int i = 0; i < first; ++i) {
        NextItem(true);
    }
    float y = 128;
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const RankedPlayer& pl = ranks[static_cast<size_t>(i)];
        const std::string title = "#" + std::to_string(pl.rank) + "  " + Renderable(pl.name);
        const std::string vr = GroupDigits(pl.vr);
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(g.P(64, y));
        ListRow("##rank", 600, 76, 0, title.c_str(), pl.friendCode, vr.c_str(), "VR", false);
        ImGui::PopID();
        y += 82;
    }
    for (int i = first + kRows; i < count; ++i) {
        NextItem(true);
    }
    const RankedPlayer& cur = ranks[static_cast<size_t>(sel)];
    DetailPanel(690, 128, 526, 484);
    DrawMiiPicture(cur.face, cur.friendCode, 1098, 138, 96);
    Text(716, 142, 30, Pal().text, Fit(30, Renderable(cur.name), 360, false).c_str());
    Text(716, 184, 22, Pal().muted, cur.friendCode.c_str());
    Text(716, 240, 54, Pal().warn, GroupDigits(cur.vr).c_str());
    Text(716, 302, 20, Pal().muted, "VR");
    const auto gain = [](int v) { return (v >= 0 ? "+" : "") + GroupDigits(v); };
    Text(716, 350, 22, Pal().text, Fmt("Last 24 hours").c_str());
    TextRight(1190, 350, 22, cur.day >= 0 ? Pal().good : Pal().bad, gain(cur.day).c_str());
    Text(716, 392, 22, Pal().text, Fmt("Last week").c_str());
    TextRight(1190, 392, 22, cur.week >= 0 ? Pal().good : Pal().bad, gain(cur.week).c_str());
    Text(716, 434, 22, Pal().text, Fmt("Last month").c_str());
    TextRight(1190, 434, 22, cur.month >= 0 ? Pal().good : Pal().bad, gain(cur.month).c_str());
    if (!cur.vehicle.empty()) {
        Text(716, 490, 22, Pal().muted, Fmt("Prefers: %s", cur.vehicle.c_str()).c_str());
    }
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawFooter({{'X', "Refresh"}, {'B', "Back"}}, "");
}

// ---------------------------------------------------------------------------------------------
// Profile: the licenses in the game saves
// ---------------------------------------------------------------------------------------------

struct SaveFriend {
    std::string name;
    std::string code;
    int vr = 0;
    bool pending = false;
};

struct SaveLicense {
    std::string game;
    std::string name;
    std::string code;
    int vr = 0;
    int br = 0;
    uint32_t races = 0;
    uint32_t wins = 0;
    std::vector<SaveFriend> friends;
};

std::vector<SaveLicense> g_licenses;

uint32_t BeU32(const unsigned char* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
uint32_t BeU16(const unsigned char* p) {
    return (static_cast<uint32_t>(p[0]) << 8) | p[1];
}

std::string Utf16BeToUtf8(const unsigned char* p, int chars) {
    std::string out;
    for (int i = 0; i < chars; ++i) {
        uint32_t c = BeU16(p + i * 2);
        if (c == 0) {
            break;
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// "1234-5678-9012" for a profile id: a 7-bit checksum (the first byte of MD5(id little-endian + "JCMR")
// shifted right) on top of the 32-bit id. Empty when there is no id.
std::string FriendCodeOf(uint32_t pid) {
    if (pid == 0) {
        return "";
    }
    const unsigned char input[8] = {static_cast<unsigned char>(pid), static_cast<unsigned char>(pid >> 8),
                                    static_cast<unsigned char>(pid >> 16), static_cast<unsigned char>(pid >> 24),
                                    'J', 'C', 'M', 'R'};
    unsigned char digest[16] = {};
    mbedtls_md5(input, sizeof(input), digest);
    const unsigned long long code = (static_cast<unsigned long long>(digest[0] >> 1) << 32) | pid;
    char digits[32];
    std::snprintf(digits, sizeof(digits), "%012llu", code);
    return std::string(digits, 4) + "-" + std::string(digits + 4, 4) + "-" + std::string(digits + 8, 4);
}

// Retro Rewind keeps its real, uncapped rating in RRRating.pul, 100 big-endian entries after an
// 8-byte header. Version 2 (6.14 and later, in its own folder): profile id, VR and BR as whole
// numbers. Version 1: profile id, VR/100 and BR/100 as floats, flags. Format from WheelWizard's
// RrRatingReader. The newest file that can be read wins; the old one stays behind after an update.
std::map<uint32_t, std::pair<int, int>> LoadRrRatings(const fs::path& root) {
    std::map<uint32_t, std::pair<int, int>> out;
    for (const char* rel : {"NAND/shared2/Pulsar/RRRating/RRRating.pul", "NAND/shared2/Pulsar/RetroRewind6/RRRating.pul",
                            "riivolution/save/RetroWFC/RRRating.pul"}) {
        std::ifstream in(root / rel, std::ios::binary);
        if (!in) {
            continue;
        }
        std::vector<unsigned char> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (b.size() < 8 || BeU32(b.data()) != 0x52525254) {
            continue;
        }
        const unsigned version = BeU16(b.data() + 4);
        const size_t entryBytes = version == 1 ? 16 : 12;
        if ((version != 1 && version != 2) || b.size() < 8 + entryBytes * 100) {
            continue;
        }
        const size_t count = std::min<size_t>(BeU16(b.data() + 6), 100);
        const auto flt = [](const unsigned char* q) {
            const uint32_t bits = BeU32(q);
            float f;
            std::memcpy(&f, &bits, sizeof(f));
            return f;
        };
        for (size_t i = 0; i < count; ++i) {
            const unsigned char* e = b.data() + 8 + i * entryBytes;
            const uint32_t pid = BeU32(e);
            if (version == 2) {
                if (pid != 0) {
                    out[pid] = {static_cast<int>(BeU32(e + 4)), static_cast<int>(BeU32(e + 8))};
                }
            } else if (pid != 0 && (BeU32(e + 12) & 1) != 0) {
                out[pid] = {static_cast<int>(std::lround(flt(e + 4) * 100)), static_cast<int>(std::lround(flt(e + 8) * 100))};
            }
        }
        break;
    }
    return out;
}

void ReadSave(const fs::path& root, const char* rel, const char* game, bool retro, std::vector<SaveLicense>* out) {
    constexpr size_t kLicenseOffset = 0x08, kLicenseBytes = 0x8CC0, kNeeded = kLicenseOffset + 4 * kLicenseBytes;
    std::ifstream in(root / rel, std::ios::binary);
    if (!in) {
        return;
    }
    std::vector<unsigned char> b(kNeeded);
    in.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()));
    if (static_cast<size_t>(in.gcount()) < kNeeded || std::memcmp(b.data(), "RKSD", 4) != 0) {
        return;
    }
    const auto ratings = retro ? LoadRrRatings(root) : std::map<uint32_t, std::pair<int, int>>{};
    for (int index = 0; index < 4; ++index) {
        const unsigned char* base = b.data() + kLicenseOffset + static_cast<size_t>(index) * kLicenseBytes;
        if (std::memcmp(base, "RKPD", 4) != 0) {
            continue;
        }
        SaveLicense lic;
        lic.game = game;
        lic.name = Utf16BeToUtf8(base + 0x14, 10);
        const uint32_t miiId = BeU32(base + 0x28);
        if (lic.name.empty() && miiId == 0) {
            continue;
        }
        const uint32_t pid = BeU32(base + 0x5C);
        lic.code = FriendCodeOf(pid);
        lic.vr = static_cast<int>(BeU16(base + 0xB0));
        lic.br = static_cast<int>(BeU16(base + 0xB2));
        if (const auto it = ratings.find(pid); it != ratings.end()) {
            lic.vr = it->second.first;
            lic.br = it->second.second;
        }
        lic.races = BeU32(base + 0xB4);
        lic.wins = BeU32(base + 0xDC);
        for (int slot = 0; slot < 30; ++slot) {
            const unsigned char* f = base + 0x56D0 + static_cast<size_t>(slot) * 0x1C0;
            const unsigned char* mii = f + 0x1A;
            bool empty = true;
            for (int k = 0; k < 74; ++k) {
                if (mii[k] != 0) {
                    empty = false;
                    break;
                }
            }
            if (empty) {
                continue;
            }
            SaveFriend fr;
            fr.name = Utf16BeToUtf8(mii + 2, 10);
            fr.code = FriendCodeOf(BeU32(f + 0x04));
            const auto rating = [retro](uint32_t stored) {
                return static_cast<int>(retro && stored != 5000 && stored <= 10000 ? stored * 100 : stored);
            };
            fr.vr = rating(BeU16(f + 0x16));
            const uint32_t state = BeU16(f + 0x10) & 3;
            const unsigned char control = base[0x8B50 + static_cast<size_t>(slot) * 0x0C + 2];
            fr.pending = state == 1 && (control == 0x10 || control == 0);
            lic.friends.push_back(std::move(fr));
        }
        out->push_back(std::move(lic));
    }
}

void LoadLicenses() {
    g_licenses.clear();
    const fs::path root = RuntimeConfigFile::ApplicationDataDirectory();
    ReadSave(root, "riivolution/save/RetroWFC/RMCP/rksys.dat", "Retro Rewind", true, &g_licenses);
    ReadSave(root, "NAND/title/00010004/524d4350/data/rksys.dat", "Mario Kart Wii", false, &g_licenses);
    g_licensesLoaded = true;
}

void DrawProfile(Ui& ui) {
    if (!g_licensesLoaded) {
        LoadLicenses();
    }
    if (g_in.y) {
        Go(ui, Screen::Mii);
        return;
    }
    if (g_licenses.empty()) {
        DrawHeader("Profile", "Licenses, ratings and friends from your saves.");
        DrawStatusBlock("No license yet. Start a game once to create one.", false);
        if (g_in.back) {
            Go(ui, Screen::Home);
        }
        DrawFooter({{'Y', "Mii data"}, {'B', "Back"}}, "");
        return;
    }
    DrawHeader("Profile", "Licenses, ratings and friends from your saves.");
    if (ui.focusPending) {
        ui.sel = 0;
        ui.focusPending = false;
    }
    const int count = static_cast<int>(g_licenses.size());
    const int sel = std::clamp(ui.sel, 0, count - 1);
    constexpr int kRows = 6;
    const int first = std::clamp(sel - kRows / 2, 0, std::max(0, count - kRows));
    for (int i = 0; i < first; ++i) {
        NextItem(true);
    }
    float y = 128;
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const SaveLicense& lic = g_licenses[static_cast<size_t>(i)];
        const std::string vr = GroupDigits(lic.vr);
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(g.P(64, y));
        ListRow("##license", 600, 76, 0, Renderable(lic.name).c_str(), std::string(i18n::Tr(lic.game.c_str())) + (lic.code.empty() ? "" : "  -  " + lic.code),
                vr.c_str(), "VR", false);
        ImGui::PopID();
        y += 82;
    }
    for (int i = first + kRows; i < count; ++i) {
        NextItem(true);
    }
    const SaveLicense& cur = g_licenses[static_cast<size_t>(sel)];
    DetailPanel(690, 128, 526, 484);
    Text(716, 142, 32, Pal().text, Fit(32, Renderable(cur.name), 470, false).c_str());
    Text(716, 186, 21, Pal().muted, (std::string(i18n::Tr(cur.game.c_str())) + (cur.code.empty() ? "" : "  -  " + cur.code)).c_str());
    Text(716, 232, 50, Pal().warn, GroupDigits(cur.vr).c_str());
    Text(716, 290, 18, Pal().muted, "VR");
    Text(900, 232, 50, Pal().text, GroupDigits(cur.br).c_str());
    Text(900, 290, 18, Pal().muted, "BR");
    Text(1060, 232, 50, Pal().text, GroupDigits(cur.wins).c_str());
    Text(1060, 290, 18, Pal().muted, "Wins");
    Text(716, 322, 20, Pal().muted, Fmt("%d races", static_cast<int>(cur.races)).c_str());
    Text(716, 366, 20, Pal().muted, Fmt("Friends: %d of 30", static_cast<int>(cur.friends.size())).c_str());
    float fy = 398;
    int shown = 0;
    for (const SaveFriend& fr : cur.friends) {
        if (shown >= 6) {
            break;
        }
        const std::string name = Fit(21, Renderable(fr.name) + (fr.pending ? "  (" + std::string(i18n::Tr("pending")) + ")" : ""), 300, false);
        Text(716, fy, 21, Pal().text, name.c_str());
        TextRight(1190, fy, 21, Pal().muted, fr.vr > 0 ? GroupDigits(fr.vr).c_str() : fr.code.c_str());
        fy += 32;
        ++shown;
    }
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawFooter({{'Y', "Mii data"}, {'B', "Back"}}, "");
}

// ---------------------------------------------------------------------------------------------
// Theme editor: make your own. Every change applies at once to the whole launcher.
// ---------------------------------------------------------------------------------------------

struct EditState {
    SwitchTheme::Theme theme;
    SwitchTheme::Theme before;
    float h[3] = {}, sat[3] = {}, val[3] = {};  // top, bottom, accent
};
EditState g_edit;

uint32_t HsvToRgb(float h, float sat, float val) {
    float r, gr, b;
    ImGui::ColorConvertHSVtoRGB(h, sat, val, r, gr, b);
    return (static_cast<uint32_t>(std::lround(r * 255)) << 16) | (static_cast<uint32_t>(std::lround(gr * 255)) << 8) |
           static_cast<uint32_t>(std::lround(b * 255));
}

void BeginEdit() {
    g_edit.before = SwitchTheme::Current();
    g_edit.theme = g_edit.before;
    g_edit.theme.id = "custom";
    g_edit.theme.checker = g_edit.before.checker;
    const uint32_t colours[3] = {g_edit.theme.top, g_edit.theme.bottom, g_edit.theme.accent};
    for (int i = 0; i < 3; ++i) {
        ImGui::ColorConvertRGBtoHSV(static_cast<float>((colours[i] >> 16) & 255) / 255.0f,
                                    static_cast<float>((colours[i] >> 8) & 255) / 255.0f,
                                    static_cast<float>(colours[i] & 255) / 255.0f, g_edit.h[i], g_edit.sat[i], g_edit.val[i]);
    }
    g_editActive = true;
}

void ApplyEdit() {
    g_edit.theme.top = HsvToRgb(g_edit.h[0], g_edit.sat[0], g_edit.val[0]);
    g_edit.theme.bottom = HsvToRgb(g_edit.h[1], g_edit.sat[1], g_edit.val[1]);
    g_edit.theme.accent = HsvToRgb(g_edit.h[2], g_edit.sat[2], g_edit.val[2]);
    SwitchTheme::Use(g_edit.theme);
}

// A name for a saved theme that no file in the Themes folder has yet.
std::string FreshThemeName() {
    for (int n = 1; n < 1000; ++n) {
        const std::string name = "My theme " + std::to_string(n);
        std::error_code ec;
        if (!fs::exists(fs::path(kThemeFolder) / (name + ".json"), ec)) {
            return name;
        }
    }
    return "My theme";
}

enum EditRow { kRowLook, kRowBackground, kRowTop, kRowBottom, kRowAccent, kRowPanel, kRowCorners, kRowSave, kRowReset, kEditRows };

// --- The colour picker: a saturation/brightness square, a hue bar and a palette. D-pad moves in the
// square, L and R turn the hue, X and Y step through the palette; a finger drags on the square and
// the bar and taps a palette chip.
int g_pickTarget = -1;  // 0 top, 1 bottom, 2 accent; -1 = the picker is closed
float g_pickBefore[3] = {};
int g_paletteIndex = -1;

constexpr uint32_t kPalette[] = {
    0xFF3B30, 0xFF9500, 0xFFCC00, 0x34C759, 0x00C7BE, 0x32ADE6, 0x007AFF, 0x5856D6, 0xAF52DE, 0xFF2D55, 0xA2845E, 0x8E8E93,
    0xFFFFFF, 0xD1D1D6, 0x48484A, 0x1C1C1E, 0xFFB3BA, 0xFFDFBA, 0xFFFFBA, 0xBAFFC9, 0xBAE1FF, 0xD5AAFF, 0x7FF0E2, 0x0B1226,
};
constexpr int kPaletteCount = static_cast<int>(sizeof(kPalette) / sizeof(kPalette[0]));

void SetColourFromRgb(int which, uint32_t rgb) {
    ImGui::ColorConvertRGBtoHSV(static_cast<float>((rgb >> 16) & 255) / 255.0f, static_cast<float>((rgb >> 8) & 255) / 255.0f,
                                static_cast<float>(rgb & 255) / 255.0f, g_edit.h[which], g_edit.sat[which], g_edit.val[which]);
}

ImU32 RgbU32(uint32_t rgb) {
    return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
}

std::string HexOf(uint32_t rgb) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "#%06X", rgb & 0xFFFFFF);
    return buffer;
}

void DrawPicker(Ui& ui) {
    const int w = g_pickTarget;
    static const char* names[] = {"Top colour", "Bottom colour", "Accent colour"};
    DrawHeader(names[w], "Drag on the square and the bar, or use the D-pad and the shoulder buttons.");
    DetailPanel(180, 128, 920, 500);

    const ImVec2 sv0 = g.P(220, 168), sv1 = g.P(220 + 400, 168 + 400);
    const ImVec2 hb0 = g.P(650, 168), hb1 = g.P(650 + 46, 168 + 400);
    float& hue = g_edit.h[w];
    float& sat = g_edit.sat[w];
    float& val = g_edit.val[w];
    bool changed = false;

    // Touch and mouse: dragging inside the square or the bar.
    static int dragging = 0;  // 1 square, 2 bar
    g_touchNoScroll = true;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsMouseClicked(0)) {
        if (mouse.x >= sv0.x && mouse.x <= sv1.x && mouse.y >= sv0.y && mouse.y <= sv1.y) {
            dragging = 1;
        } else if (mouse.x >= hb0.x - 12 * g.s && mouse.x <= hb1.x + 12 * g.s && mouse.y >= hb0.y && mouse.y <= hb1.y) {
            dragging = 2;
        } else {
            dragging = 0;
        }
    }
    if (!ImGui::IsMouseDown(0)) {
        dragging = 0;
    }
    if (dragging == 1) {
        sat = std::clamp((mouse.x - sv0.x) / (sv1.x - sv0.x), 0.0f, 1.0f);
        val = 1.0f - std::clamp((mouse.y - sv0.y) / (sv1.y - sv0.y), 0.0f, 1.0f);
        g_paletteIndex = -1;
        changed = true;
    } else if (dragging == 2) {
        hue = std::clamp((mouse.y - hb0.y) / (hb1.y - hb0.y), 0.0f, 0.999f);
        g_paletteIndex = -1;
        changed = true;
    }
    // Controller.
    if (g_in.moveX != 0) {
        sat = std::clamp(sat + 0.03f * static_cast<float>(g_in.moveX), 0.0f, 1.0f);
        changed = true;
    }
    if (g_in.moveY != 0) {
        val = std::clamp(val - 0.03f * static_cast<float>(g_in.moveY), 0.0f, 1.0f);
        changed = true;
    }
    if (g_in.nextTab || g_in.prevTab) {
        hue = std::fmod(hue + (g_in.nextTab ? 0.02f : -0.02f) + 1.0f, 1.0f);
        changed = true;
    }
    if (g_in.x || g_in.y) {
        g_paletteIndex = (g_paletteIndex + (g_in.x ? 1 : kPaletteCount - 1) + (g_paletteIndex < 0 ? 0 : 0)) % kPaletteCount;
        SetColourFromRgb(w, kPalette[g_paletteIndex]);
        changed = true;
    }

    // The square: white to the pure hue across, then clear to black going down.
    const uint32_t pure = HsvToRgb(hue, 1.0f, 1.0f);
    g.dl->AddRectFilledMultiColor(sv0, sv1, IM_COL32_WHITE, RgbU32(pure), RgbU32(pure), IM_COL32_WHITE);
    g.dl->AddRectFilledMultiColor(sv0, sv1, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32_BLACK, IM_COL32_BLACK);
    g.dl->AddRect(sv0, sv1, IM_COL32(255, 255, 255, 120), 4.0f * g.s, 0, 2.0f * g.s);
    const ImVec2 knob(sv0.x + (sv1.x - sv0.x) * sat, sv0.y + (sv1.y - sv0.y) * (1.0f - val));
    g.dl->AddCircle(knob, 11.0f * g.s, IM_COL32_BLACK, 0, 4.0f * g.s);
    g.dl->AddCircle(knob, 11.0f * g.s, IM_COL32_WHITE, 0, 2.5f * g.s);
    // The hue bar.
    for (int i = 0; i < 6; ++i) {
        const float y0 = hb0.y + (hb1.y - hb0.y) * static_cast<float>(i) / 6.0f;
        const float y1 = hb0.y + (hb1.y - hb0.y) * static_cast<float>(i + 1) / 6.0f;
        g.dl->AddRectFilledMultiColor(ImVec2(hb0.x, y0), ImVec2(hb1.x, y1), RgbU32(HsvToRgb(static_cast<float>(i) / 6.0f, 1, 1)),
                                      RgbU32(HsvToRgb(static_cast<float>(i) / 6.0f, 1, 1)),
                                      RgbU32(HsvToRgb(static_cast<float>(i + 1) / 6.0f, 1, 1)),
                                      RgbU32(HsvToRgb(static_cast<float>(i + 1) / 6.0f, 1, 1)));
    }
    g.dl->AddRect(hb0, hb1, IM_COL32(255, 255, 255, 120), 4.0f * g.s, 0, 2.0f * g.s);
    const float hy = hb0.y + (hb1.y - hb0.y) * hue;
    g.dl->AddRectFilled(ImVec2(hb0.x - 8 * g.s, hy - 5 * g.s), ImVec2(hb1.x + 8 * g.s, hy + 5 * g.s), IM_COL32_WHITE, 3.0f * g.s);
    g.dl->AddRect(ImVec2(hb0.x - 8 * g.s, hy - 5 * g.s), ImVec2(hb1.x + 8 * g.s, hy + 5 * g.s), IM_COL32_BLACK, 3.0f * g.s, 0, 1.5f * g.s);

    // The result and the palette.
    const uint32_t now = HsvToRgb(hue, sat, val);
    g.dl->AddRectFilled(g.P(730, 168), g.P(1060, 258), RgbU32(now), 16.0f * g.s);
    g.dl->AddRect(g.P(730, 168), g.P(1060, 258), IM_COL32(255, 255, 255, 200), 16.0f * g.s, 0, 2.0f * g.s);
    Text(730, 272, 38, Pal().text, HexOf(now).c_str());
    Text(730, 322, 20, Pal().muted, Fmt("R %d   G %d   B %d", static_cast<int>((now >> 16) & 255), static_cast<int>((now >> 8) & 255),
                                       static_cast<int>(now & 255)).c_str());
    for (int i = 0; i < kPaletteCount; ++i) {
        const int col = i % 8, row = i / 8;
        const ImVec2 a = g.P(730 + col * 42, 372 + row * 44), b = g.P(730 + col * 42 + 36, 372 + row * 44 + 36);
        g.dl->AddRectFilled(a, b, RgbU32(kPalette[i]), 8.0f * g.s);
        if (i == g_paletteIndex) {
            g.dl->AddRect(a, b, IM_COL32_WHITE, 8.0f * g.s, 0, 3.0f * g.s);
        }
        if (ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(a, b, false)) {
            g_paletteIndex = i;
            SetColourFromRgb(w, kPalette[i]);
            changed = true;
        }
    }
    if (changed) {
        ApplyEdit();
        g_backgroundDirty = true;
    }
    // Touch buttons.
    bool tapDone = false, tapCancel = false;
    {
        const ImVec2 d0 = g.P(930, 566), d1 = g.P(1070, 612), c0 = g.P(780, 566), c1 = g.P(910, 612);
        SwitchTheme::FillSurface(g.dl, d0, d1, Pal().accent, 23.0f * g.s, true, false);
        Text(930 + 70 - TextWidth(24, i18n::Tr("Done")) / g.s * 0.5f, 576, 24, SwitchTheme::TextOn(Pal().accent), "Done");
        SwitchTheme::FillSurface(g.dl, c0, c1, Pal().panelHi, 23.0f * g.s, false, false);
        Text(780 + 65 - TextWidth(24, i18n::Tr("Cancel")) / g.s * 0.5f, 576, 24, Pal().text, "Cancel");
        tapDone = ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(d0, d1, false);
        tapCancel = ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(c0, c1, false);
    }
    if (g_in.activate || tapDone) {
        g_pickTarget = -1;
    } else if (g_in.back || tapCancel) {
        g_edit.h[w] = g_pickBefore[0];
        g_edit.sat[w] = g_pickBefore[1];
        g_edit.val[w] = g_pickBefore[2];
        ApplyEdit();
        g_pickTarget = -1;
    }
    DrawFooter({{'A', "Done"}, {'B', "Cancel"}, {'X', "Next colour"}}, "");
}

void DrawThemeEdit(Ui& ui) {
    if (!g_editActive) {
        BeginEdit();
        g_pickTarget = -1;
    }
    g_touchNoScroll = false;
    if (g_pickTarget >= 0) {
        DrawPicker(ui);
        return;
    }
    using SwitchTheme::Look;
    SwitchTheme::Theme& t = g_edit.theme;
    DrawHeader("Make your own", "Left and right change a value, A opens a colour. Everything updates as you go.");
    if (ui.focusPending) {
        ui.sel = 0;
        ui.focusPending = false;
    }
    const int sel = std::clamp(ui.sel, 0, kEditRows - 1);
    const auto step = [](float v, float d, float lo, float hi) { return std::clamp(v + d, lo, hi); };
    const int dx = g_in.moveX;
    bool changed = false;
    float y = 128;
    for (int row = 0; row < kEditRows; ++row) {
        const int index = NextItem(true);
        ImGui::PushID(row);
        ImGui::SetCursorScreenPos(g.P(160, y));
        const bool clicked = ImGui::InvisibleButton("##row", g.Sz(960, 50));
        if (clicked) {
            SelectItem(index);
        }
        const bool selected = index == SelectedItem();
        const bool active = selected || ImGui::IsItemActive();
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        SwitchTheme::FillSurface(g.dl, a, b, active ? Pal().panelHi : Pal().panel, 14.0f * g.s, false, active);
        if (active) {
            g.dl->AddRect(ImVec2(a.x - 2 * g.s, a.y - 2 * g.s), ImVec2(b.x + 2 * g.s, b.y + 2 * g.s), IM_COL32(255, 255, 255, 235),
                          16.0f * g.s, 0, 3.0f * g.s);
        }
        const char* label = "";
        std::string value;
        float fraction = -1.0f;
        float* sliderValue = nullptr;
        float sliderLo = 0, sliderHi = 1;
        uint32_t swatch = 0;
        const int colour = row >= kRowTop && row <= kRowAccent ? row - kRowTop : -1;
        switch (row) {
        case kRowLook: {
            label = "Look";
            static const char* names[] = {"Flat", "Glass", "Aero", "Skeuomorphic"};
            value = i18n::Tr(names[static_cast<int>(t.look)]);
            if ((dx != 0 && selected) || clicked) {
                t.look = static_cast<Look>((static_cast<int>(t.look) + (dx != 0 ? dx : 1) + 4) % 4);
                changed = true;
            }
            break;
        }
        case kRowBackground:
            label = "Background";
            value = t.hasImage ? i18n::Tr("Picture") : i18n::Tr(t.checker ? "Checkerboard" : "Gradient");
            if (((dx != 0 && selected) || clicked) && !t.hasImage) {
                t.checker = !t.checker;
                changed = true;
            }
            break;
        case kRowPanel:
            label = "Panel opacity";
            sliderValue = &t.panelAlpha;
            sliderLo = 0.12f;
            sliderHi = 0.85f;
            value = Fmt("%d%%", static_cast<int>(std::lround(t.panelAlpha * 100)));
            if (dx != 0 && selected) {
                t.panelAlpha = step(t.panelAlpha, 0.03f * static_cast<float>(dx), 0.12f, 0.85f);
                changed = true;
            }
            break;
        case kRowCorners:
            label = "Rounded corners";
            sliderValue = &t.cornerScale;
            sliderLo = 0.5f;
            sliderHi = 1.8f;
            value = Fmt("%d%%", static_cast<int>(std::lround(t.cornerScale * 100)));
            if (dx != 0 && selected) {
                t.cornerScale = step(t.cornerScale, 0.1f * static_cast<float>(dx), 0.5f, 1.8f);
                changed = true;
            }
            break;
        case kRowSave:
            label = "Save this theme";
            value = "A";
            break;
        case kRowReset:
            label = "Undo all changes";
            value = "A";
            break;
        default: {
            static const char* labels[] = {"Top colour", "Bottom colour", "Accent colour"};
            label = labels[colour];
            swatch = HsvToRgb(g_edit.h[colour], g_edit.sat[colour], g_edit.val[colour]);
            value = HexOf(swatch);
            break;
        }
        }
        Text(184, y + 11, 25, Pal().text, Fit(25, i18n::Tr(label), 380, false).c_str());
        if (sliderValue != nullptr) {
            fraction = (*sliderValue - sliderLo) / (sliderHi - sliderLo);
            const ImVec2 ta = g.P(520, y + 20), tb = g.P(900, y + 28);
            // A finger on the bar sets the value.
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(0)) {
                g_touchNoScroll = true;
                const float f = std::clamp((ImGui::GetIO().MousePos.x - ta.x) / (tb.x - ta.x), 0.0f, 1.0f);
                *sliderValue = sliderLo + f * (sliderHi - sliderLo);
                fraction = f;
                changed = true;
            }
            g.dl->AddRectFilled(ta, tb, SwitchTheme::WithAlpha(Pal().text, 0.22f), 4.0f * g.s);
            g.dl->AddRectFilled(ta, ImVec2(ta.x + (tb.x - ta.x) * std::clamp(fraction, 0.0f, 1.0f), tb.y), Pal().accent, 4.0f * g.s);
            g.dl->AddCircleFilled(ImVec2(ta.x + (tb.x - ta.x) * std::clamp(fraction, 0.0f, 1.0f), (ta.y + tb.y) * 0.5f), 10.0f * g.s,
                                  Pal().text);
            TextRight(1090, y + 11, 23, Pal().muted, value.c_str());
        } else if (colour >= 0) {
            TextRight(980, y + 11, 25, Pal().muted, value.c_str());
            g.dl->AddRectFilled(g.P(1002, y + 8), g.P(1094, y + 42), RgbU32(swatch), 10.0f * g.s);
            g.dl->AddRect(g.P(1002, y + 8), g.P(1094, y + 42), IM_COL32(255, 255, 255, 200), 10.0f * g.s, 0, 2.0f * g.s);
        } else {
            TextRight(1090, y + 11, 25, Pal().muted, value.c_str());
        }
        if (clicked || (g_in.activate && selected)) {
            if (colour >= 0) {
                g_pickTarget = colour;
                g_pickBefore[0] = g_edit.h[colour];
                g_pickBefore[1] = g_edit.sat[colour];
                g_pickBefore[2] = g_edit.val[colour];
                g_paletteIndex = -1;
                ui.focusPending = false;
            } else if (row == kRowSave) {
                t.name = FreshThemeName();
                std::error_code ec;
                fs::create_directories(kThemeFolder, ec);
                const std::string path = std::string(kThemeFolder) + "/" + t.name + ".json";
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                out << SwitchTheme::ToJson(t);
                out.close();
                t.id = "file:" + t.name + ".json";
                t.sourceFile.clear();
                t.hasImage = false;
                SwitchTheme::Use(t);
                g_backgroundDirty = true;
                SwitchTheme::SaveFile(kThemeFile);
                ui.themesLoaded = false;
                Notify(ui, Fmt("Saved as %s", t.name.c_str()), Pal().good, 4);
            } else if (row == kRowReset) {
                SwitchTheme::Use(g_edit.before);
                g_backgroundDirty = true;
                g_editActive = false;
                BeginEdit();
                Notify(ui, "Back to how it was.", Pal().good, 3);
            }
        }
        ImGui::PopID();
        y += 56;
    }
    (void)sel;
    if (changed) {
        ApplyEdit();
        g_backgroundDirty = true;
    }
    if (g_in.back) {
        // Leaving keeps what you made: it stays in use and is saved as the launcher's theme.
        SwitchTheme::SaveFile(kThemeFile);
        g_editActive = false;
        ui.themesLoaded = false;
        Go(ui, Screen::Theme);
    }
    DrawMessage(ui);
    DrawFooter({{'A', "Select"}, {'B', "Done"}}, "");
}

// ---------------------------------------------------------------------------------------------
// Mods: the store (GameBanana)
// ---------------------------------------------------------------------------------------------

struct StoreMod {
    int id = 0;
    std::string name;
    std::string author;
    std::string category;
    int likes = 0;
    int views = 0;
    std::string thumbHost;  // the first preview picture (220 px wide), if the mod has one
    std::string thumbPath;
};

struct StoreFile {
    std::string name;
    long long size = 0;
    std::string url;
};

struct StoreCategory {
    int id;  // 0 = all
    const char* label;
};
constexpr StoreCategory kStoreCategories[] = {{0, "All"}, {10080, "Skins"}, {799, "Tracks"}, {2083, "UI"}, {4152, "Other"}};
constexpr int kStoreCategoryCount = 5;
constexpr int kStoreGameId = 5896;  // Mario Kart Wii on GameBanana

struct Store {
    std::mutex mutex;
    std::atomic<int> listState{0};
    std::thread listThread;
    std::shared_ptr<const std::vector<StoreMod>> mods = std::make_shared<const std::vector<StoreMod>>();
    int total = 0;
    int page = 0;
    bool complete = false;
    std::string listError;
    int category = 0;
    // The highlighted mod's page.
    std::atomic<int> detailState{0};
    std::thread detailThread;
    int detailId = -1;        // the mod the details belong to
    int detailWanted = -1;    // the mod the highlight is on
    Clock::time_point wantedSince{};
    std::string detailText;
    std::vector<std::pair<std::string, std::string>> detailImages;  // (host, path) of the preview pictures
    std::vector<StoreFile> files;
    int downloads = 0;
    std::string version;
    std::string detailError;
    // A download.
    std::atomic<int> dlState{0};  // 0 idle, 1 running, 2 finished, 3 failed
    std::thread dlThread;
    SwitchNet::Progress progress;
    std::string dlName;
    std::string dlError;
};
Store g_store;
bool StoreListEmpty() {
    std::lock_guard<std::mutex> lock(g_store.mutex);
    return g_store.mods->empty();
}
int g_modsPage = 0;  // 0 installed mods, 1 the store

std::string StripHtml(const std::string& html) {
    std::string out;
    bool inTag = false;
    for (size_t i = 0; i < html.size(); ++i) {
        const char c = html[i];
        if (c == '<') {
            inTag = true;
            const std::string tag = Lower(html.substr(i + 1, 3));
            if (tag.compare(0, 2, "br") == 0 || tag.compare(0, 1, "p") == 0 || tag.compare(0, 2, "li") == 0 ||
                tag.compare(0, 2, "h1") == 0 || tag.compare(0, 2, "h2") == 0 || tag.compare(0, 2, "h3") == 0) {
                out += ' ';
            }
            continue;
        }
        if (c == '>') {
            inTag = false;
            continue;
        }
        if (inTag) {
            continue;
        }
        if (c == '&') {
            const size_t semi = html.find(';', i);
            if (semi != std::string::npos && semi - i <= 8) {
                const std::string ent = html.substr(i + 1, semi - i - 1);
                if (ent == "amp") out += '&';
                else if (ent == "lt") out += '<';
                else if (ent == "gt") out += '>';
                else if (ent == "quot") out += '"';
                else if (ent == "apos" || ent == "#39") out += '\'';
                else if (ent == "nbsp") out += ' ';
                else out += ' ';
                i = semi;
                continue;
            }
        }
        out += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
    std::string squeezed;
    bool lastSpace = true;
    for (char c : out) {
        if (c == ' ') {
            if (!lastSpace) {
                squeezed += ' ';
            }
            lastSpace = true;
        } else {
            squeezed += c;
            lastSpace = false;
        }
    }
    while (!squeezed.empty() && squeezed.back() == ' ') {
        squeezed.pop_back();
    }
    return squeezed;
}

std::string SafeFileName(const std::string& name, int id) {
    std::string out;
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_' || c == '.') {
            out += c;
        }
        if (out.size() >= 48) {
            break;
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    return (out.empty() ? std::string("mod") : out) + " [" + std::to_string(id) + "]";
}

void StoreListWorker(int category, int page, bool append) {
    std::string path = "/apiv12/Mod/Index?_aFilters%5BGeneric_Game%5D=" + std::to_string(kStoreGameId);
    if (kStoreCategories[category].id != 0) {
        path += "&_aFilters%5BGeneric_Category%5D=" + std::to_string(kStoreCategories[category].id);
    }
    path += "&_nPage=" + std::to_string(page) + "&_nPerpage=20";
    SwitchNet::Response res;
    for (int attempt = 0; attempt < 6; ++attempt) {
        res = SwitchNet::HttpsGet("gamebanana.com", path, RuntimeConfigFile::ApplicationDataDirectory() / "cacert.pem", 3'000'000);
        if (res.error != "no network" && res.error != "could not connect") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    }
    std::string error = res.error;
    if (error.empty() && !res.Ok()) {
        error = "server answered " + std::to_string(res.status);
    }
    SwitchNet::Json root;
    std::vector<StoreMod> mods;
    int total = 0;
    bool complete = true;
    if (error.empty() && !SwitchNet::ParseJson(res.body, &root)) {
        error = "unreadable answer";
    }
    if (error.empty()) {
        if (const SwitchNet::Json* records = root.Get("_aRecords")) {
            for (const SwitchNet::Json& r : records->array) {
                const std::string model = r.Str("_sModelName");
                if (!model.empty() && Lower(model) != "mod") {
                    continue;
                }
                StoreMod m;
                m.id = static_cast<int>(r.Num("_idRow"));
                m.name = r.Str("_sName", "Untitled");
                if (const SwitchNet::Json* sub = r.Get("_aSubmitter")) {
                    m.author = sub->Str("_sName");
                }
                const SwitchNet::Json* cat = r.Get("_aRootCategory");
                if (cat == nullptr) {
                    cat = r.Get("_aCategory");
                }
                if (cat != nullptr) {
                    m.category = cat->Str("_sName");
                }
                m.likes = static_cast<int>(r.Num("_nLikeCount"));
                m.views = static_cast<int>(r.Num("_nViewCount"));
                if (const SwitchNet::Json* media = r.Get("_aPreviewMedia")) {
                    if (const SwitchNet::Json* images = media->Get("_aImages")) {
                        if (!images->array.empty()) {
                            const SwitchNet::Json& im = images->array[0];
                            std::string base = im.Str("_sBaseUrl");
                            std::string file = im.Str("_sFile220");
                            if (file.empty()) {
                                file = im.Str("_sFile");
                            }
                            // "https://images.gamebanana.com/img/ss/mods" -> host + path
                            if (base.compare(0, 8, "https://") == 0 && !file.empty()) {
                                const size_t slash = base.find('/', 8);
                                m.thumbHost = base.substr(8, slash == std::string::npos ? std::string::npos : slash - 8);
                                m.thumbPath = (slash == std::string::npos ? "" : base.substr(slash)) + "/" + file;
                            }
                        }
                    }
                }
                if (m.id > 0) {
                    mods.push_back(std::move(m));
                }
            }
        }
        if (const SwitchNet::Json* meta = root.Get("_aMetadata")) {
            total = static_cast<int>(meta->Num("_nRecordCount", static_cast<double>(mods.size())));
            complete = meta->Bool("_bIsComplete", mods.empty());
        }
        if (mods.empty()) {
            complete = true;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        if (g_store.category != category) {
            // The category changed while this was loading: drop the result.
        } else if (error.empty()) {
            // Copy-on-write: the draw code may still hold the previous list.
            auto next = std::make_shared<std::vector<StoreMod>>();
            if (append) {
                *next = *g_store.mods;
            }
            for (StoreMod& m : mods) {
                next->push_back(std::move(m));
            }
            g_store.mods = std::move(next);
            g_store.total = total;
            g_store.page = page;
            g_store.complete = complete;
            g_store.listError.clear();
        } else {
            g_store.listError = error;
        }
    }
    g_store.listState.store(static_cast<int>(error.empty() ? Fetch::Ready : Fetch::Failed), std::memory_order_release);
}

void StoreDetailWorker(int id) {
    const SwitchNet::Response res = SwitchNet::HttpsGet("gamebanana.com", "/apiv12/Mod/" + std::to_string(id) + "/ProfilePage",
                                                        RuntimeConfigFile::ApplicationDataDirectory() / "cacert.pem", 3'000'000);
    std::string error = res.error;
    if (error.empty() && !res.Ok()) {
        error = "server answered " + std::to_string(res.status);
    }
    SwitchNet::Json root;
    if (error.empty() && !SwitchNet::ParseJson(res.body, &root)) {
        error = "unreadable answer";
    }
    std::vector<StoreFile> files;
    std::vector<std::pair<std::string, std::string>> images;
    std::string text, version;
    int downloads = 0;
    if (error.empty()) {
        text = StripHtml(root.Str("_sText"));
        if (const SwitchNet::Json* media = root.Get("_aPreviewMedia")) {
            if (const SwitchNet::Json* list = media->Get("_aImages")) {
                for (const SwitchNet::Json& im : list->array) {
                    const std::string base = im.Str("_sBaseUrl");
                    std::string file = im.Str("_sFile220");
                    if (file.empty()) {
                        file = im.Str("_sFile");
                    }
                    if (base.compare(0, 8, "https://") != 0 || file.empty()) {
                        continue;
                    }
                    const size_t slash = base.find('/', 8);
                    images.emplace_back(base.substr(8, slash == std::string::npos ? std::string::npos : slash - 8),
                                        (slash == std::string::npos ? std::string() : base.substr(slash)) + "/" + file);
                }
            }
        }
        version = root.Str("_sVersion");
        downloads = static_cast<int>(root.Num("_nDownloadCount"));
        if (const SwitchNet::Json* list = root.Get("_aFiles")) {
            for (const SwitchNet::Json& f : list->array) {
                StoreFile sf;
                sf.url = f.Str("_sDownloadUrl");
                sf.name = f.Str("_sFile", "file");
                sf.size = static_cast<long long>(f.Num("_nFilesize"));
                if (!sf.url.empty()) {
                    files.push_back(std::move(sf));
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        g_store.detailId = id;
        g_store.detailText = std::move(text);
        g_store.detailImages = std::move(images);
        g_store.files = std::move(files);
        g_store.downloads = downloads;
        g_store.version = std::move(version);
        g_store.detailError = error;
    }
    g_store.detailState.store(static_cast<int>(error.empty() ? Fetch::Ready : Fetch::Failed), std::memory_order_release);
}

void StoreDownloadWorker(std::string url, std::string name, std::string dest) {
    const std::string error = SwitchNet::HttpsDownload(url, dest, RuntimeConfigFile::ApplicationDataDirectory() / "cacert.pem",
                                                       &g_store.progress);
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        g_store.dlName = name;
        g_store.dlError = error;
    }
    g_store.dlState.store(error.empty() ? 2 : 3, std::memory_order_release);
}

void ReapStoreWorkers() {
    if (static_cast<Fetch>(g_store.listState.load()) != Fetch::Loading && g_store.listThread.joinable()) {
        g_store.listThread.join();
    }
    if (static_cast<Fetch>(g_store.detailState.load()) != Fetch::Loading && g_store.detailThread.joinable()) {
        g_store.detailThread.join();
    }
    const int dl = g_store.dlState.load();
    if (dl != 1 && g_store.dlThread.joinable()) {
        g_store.dlThread.join();
    }
}

void StopStoreWorkers() {
    g_store.progress.cancel.store(true);
    for (std::thread* t : {&g_store.listThread, &g_store.detailThread, &g_store.dlThread}) {
        if (t->joinable()) {
            t->join();
        }
    }
}

void StoreLoad(Ui& ui, int page, bool append) {
    ReapStoreWorkers();
    if (static_cast<Fetch>(g_store.listState.load()) == Fetch::Loading) {
        return;
    }
    OpenRetroNetwork(ui, false);
    g_store.listState.store(static_cast<int>(Fetch::Loading), std::memory_order_release);
    int category;
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        category = g_store.category;
    }
    g_store.listThread = std::thread(StoreListWorker, category, page, append);
}

void StoreSetCategory(Ui& ui, int category) {
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        g_store.category = category;
        g_store.mods = std::make_shared<const std::vector<StoreMod>>();
        g_store.page = 0;
        g_store.complete = false;
        g_store.detailId = -1;
        g_store.detailWanted = -1;
    }
    ReapStoreWorkers();
    g_store.listState.store(static_cast<int>(Fetch::Idle));
    ui.sel = 0;
    StoreLoad(ui, 1, false);
}

std::string FormatSize(long long bytes) {
    char buffer[32];
    if (bytes >= 1024LL * 1024 * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%.1f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024 * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld KB", bytes / 1024);
    }
    return buffer;
}

// Word-wraps [text] into at most [maxLines] lines no wider than [width] reference units.
std::vector<std::string> WrapText(const std::string& text, float px, float width, size_t maxLines) {
    std::vector<std::string> lines;
    std::string line;
    size_t i = 0;
    while (i < text.size() && lines.size() < maxLines) {
        size_t end = text.find(' ', i);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string word = text.substr(i, end - i);
        const std::string trial = line.empty() ? word : line + " " + word;
        if (!line.empty() && TextWidth(px, trial.c_str()) / g.s > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = trial;
        }
        i = end + 1;
    }
    if (!line.empty() && lines.size() < maxLines) {
        lines.push_back(line);
    } else if (!line.empty() && !lines.empty()) {
        lines.back() += "...";
    }
    return lines;
}

// The two pages of the Mods tab: what is installed, and the store.
void DrawModsSegments(Ui& ui) {
    const char* names[2] = {"Installed", "Get more"};
    float x = 64;
    for (int i = 0; i < 2; ++i) {
        const float w = 150;
        const ImVec2 a = g.P(x, 84), b = g.P(x + w, 114);
        const bool on = i == g_modsPage;
        if (on) {
            SwitchTheme::FillSurface(g.dl, a, b, Pal().accent, 15.0f * g.s, true, false);
        }
        const ImU32 col = on ? SwitchTheme::TextOn(Pal().accent) : SwitchTheme::WithAlpha(Pal().text, 0.7f);
        const std::string label = Fit(20, i18n::Tr(names[i]), w - 20, false);
        TextCentered(x + w * 0.5f, 88, 20, col, label.c_str());
        if (ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(a, b, false) && i != g_modsPage) {
            g_modsPage = i;
            ui.sel = 0;
            ui.focusPending = true;
            ui.modsLoaded = false;
            if (i == 1 && StoreListEmpty()) {
                StoreLoad(ui, 1, false);
            }
        }
        x += w + 8;
    }
}

void DrawStore(Ui& ui) {
    ReapStoreWorkers();
    // A download in progress takes over the page.
    const int dl = g_store.dlState.load();
    if (dl == 1) {
        DetailPanel(240, 220, 800, 220);
        std::string name;
        {
            std::lock_guard<std::mutex> lock(g_store.mutex);
            name = g_store.dlName;
        }
        TextCentered(640, 246, 28, Pal().text, Fit(28, name, 740, false).c_str());
        const uint64_t done = g_store.progress.done.load(), total = g_store.progress.total.load();
        DrawProgressBar(300, 320, 680, 22, total > 0 ? static_cast<double>(done) / static_cast<double>(total) : 0.0);
        TextCentered(640, 362, 22, Pal().muted,
                     (FormatSize(static_cast<long long>(done)) + (total > 0 ? " / " + FormatSize(static_cast<long long>(total)) : "")).c_str());
        if (g_in.back) {
            g_store.progress.cancel.store(true);
        }
        DrawFooter({{'B', "Cancel"}}, "");
        return;
    }
    if (dl == 2 || dl == 3) {
        std::string name, error;
        {
            std::lock_guard<std::mutex> lock(g_store.mutex);
            name = g_store.dlName;
            error = g_store.dlError;
        }
        g_store.dlState.store(0);
        ReapStoreWorkers();
        if (dl == 2) {
            // Back to the installed list, which unpacks the new .zip by itself.
            g_modsPage = 0;
            ui.modsLoaded = false;
            ui.focusPending = true;
            Notify(ui, Fmt("Downloaded %s. Unpacking it now.", name.c_str()), Pal().good, 6);
            return;
        }
        if (error != "cancelled") {
            Notify(ui, Fmt("Could not download %s.", name.c_str()) + " " + error, Pal().warn, 8);
        }
    }

    const Fetch state = static_cast<Fetch>(g_store.listState.load());
    std::shared_ptr<const std::vector<StoreMod>> modsSnap;
    std::string error;
    int total = 0, category = 0;
    bool complete = false;
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        modsSnap = g_store.mods;
        error = g_store.listError;
        total = g_store.total;
        category = g_store.category;
        complete = g_store.complete;
    }
    const std::vector<StoreMod>& mods = *modsSnap;
    if (g_in.y) {
        StoreSetCategory(ui, (category + 1) % kStoreCategoryCount);
        return;
    }
    if (g_in.x && state != Fetch::Loading) {
        StoreSetCategory(ui, category);
        return;
    }
    Text(420, 88, 20, Pal().muted,
         (std::string(i18n::Tr(kStoreCategories[category].label)) + (total > 0 ? "  -  " + Fmt("%d mods", total) : "")).c_str());
    if (mods.empty()) {
        if (state == Fetch::Loading || state == Fetch::Idle) {
            DrawStatusBlock("Loading mods...", false);
        } else {
            DrawStatusBlock(error == "no network" || error == "could not connect" ? "No internet connection. Check the Switch's Wi-Fi."
                                                                                  : "Could not load the mods. Try again with X.",
                            true);
        }
        if (g_in.back) {
            Go(ui, Screen::Home);
        }
        DrawFooter({{'X', "Refresh"}, {'Y', "Category"}, {'B', "Back"}}, "");
        return;
    }
    if (ui.focusPending) {
        ui.sel = 0;
        ui.focusPending = false;
    }
    const int count = static_cast<int>(mods.size());
    const int sel = std::clamp(ui.sel, 0, count - 1);
    constexpr int kRows = 6;
    const int first = std::clamp(sel - kRows / 2, 0, std::max(0, count - kRows));
    for (int i = 0; i < first; ++i) {
        NextItem(true);
    }
    float y = 128;
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const StoreMod& mod = mods[static_cast<size_t>(i)];
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(g.P(64, y));
        const std::string likes = std::to_string(mod.likes);
        g_rowThumbSlot = true;
        g_rowThumb = SwitchImages::Get(mod.thumbHost, mod.thumbPath);
        if (ListRow("##storemod", 600, 76, 0, Renderable(mod.name).c_str(),
                    Renderable(mod.author) + (mod.category.empty() ? "" : "  -  " + mod.category), likes.c_str(), "likes", false)) {
            g_in.activate = false;
            ui.sel = i;
            g_store.detailWanted = mod.id;  // handled below
            ui.dialogBack = Screen::Mods;
            // Start the download of the highlighted mod's first .zip once its page is known.
            ui.storeInstallPending = true;
        }
        ImGui::PopID();
        y += 82;
    }
    for (int i = first + kRows; i < count; ++i) {
        NextItem(true);
    }
    // More pages as the end of the list comes near.
    if (!complete && state != Fetch::Loading && sel >= count - 4) {
        int page;
        {
            std::lock_guard<std::mutex> lock(g_store.mutex);
            page = g_store.page;
        }
        StoreLoad(ui, page + 1, true);
    }

    // The details of the highlighted mod.
    const StoreMod& cur = mods[static_cast<size_t>(sel)];
    if (g_store.detailWanted != cur.id) {
        g_store.detailWanted = cur.id;
        g_store.wantedSince = Clock::now();
    }
    int detailId;
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        detailId = g_store.detailId;
    }
    const bool detailBusy = static_cast<Fetch>(g_store.detailState.load()) == Fetch::Loading;
    if (detailId != cur.id && !detailBusy && Clock::now() - g_store.wantedSince > std::chrono::milliseconds(350)) {
        ReapStoreWorkers();
        OpenRetroNetwork(ui, false);
        g_store.detailState.store(static_cast<int>(Fetch::Loading), std::memory_order_release);
        g_store.detailThread = std::thread(StoreDetailWorker, cur.id);
    }
    DetailPanel(690, 128, 526, 484);
    Text(716, 142, 28, Pal().text, Fit(28, Renderable(cur.name), 470, false).c_str());
    Text(716, 182, 20, Pal().muted, (std::string(i18n::Tr("by")) + " " + Renderable(cur.author)).c_str());
    std::vector<StoreFile> files;
    std::vector<std::pair<std::string, std::string>> pictures;
    std::string text, version, detailError;
    int downloads = 0;
    bool haveDetails = false;
    {
        std::lock_guard<std::mutex> lock(g_store.mutex);
        haveDetails = g_store.detailId == cur.id;
        files = g_store.files;
        pictures = g_store.detailImages;
        text = g_store.detailText;
        version = g_store.version;
        downloads = g_store.downloads;
        detailError = g_store.detailError;
    }
    Text(716, 210, 19, Pal().muted,
         (Fmt("%d likes", cur.likes) + "  -  " + Fmt("%d views", cur.views) + (haveDetails ? "  -  " + Fmt("%d downloads", downloads) : "")).c_str());
    if (!haveDetails) {
        Text(716, 262, 21, Pal().muted, detailBusy || detailError.empty() ? i18n::Tr("Loading...") : i18n::Tr("Could not load this mod."));
    } else {
        float ty = 250;
        for (const std::string& line : WrapText(Renderable(text), 19, 470, 7)) {
            Text(716, ty, 19, Pal().text, line.c_str());
            ty += 26;
        }
        ty += 10;
        // The mod's preview pictures under the description, as many as fit above the download line.
        {
            constexpr float kW = 150, kH = 84, kGap = 12;
            const int total = static_cast<int>(pictures.size());
            int shown = 0;
            for (float row = ty; row + kH <= 530 && shown < total; row += kH + 10) {
                for (int col = 0; col < 3 && shown < total; ++col, ++shown) {
                    const float x = 716 + col * (kW + kGap);
                    const ImVec2 a = g.P(x, row);
                    const ImVec2 b = g.P(x + kW, row + kH);
                    const ImTextureID tex = SwitchImages::Get(pictures[static_cast<size_t>(shown)].first,
                                                              pictures[static_cast<size_t>(shown)].second);
                    if (tex != 0) {
                        g.dl->AddImageRounded(tex, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 8.0f * g.s);
                    } else {
                        g.dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 28), 8.0f * g.s);
                    }
                }
            }
            if (shown < total) {
                TextRight(1190, 582, 18, Pal().muted, Fmt("+ %d more pictures", total - shown).c_str());
            }
        }
        ty = std::max(ty + 14, 450.0f);
        const StoreFile* zip = nullptr;
        for (const StoreFile& f : files) {
            if (Lower(f.name).size() > 4 && Lower(f.name).substr(Lower(f.name).size() - 4) == ".zip") {
                zip = &f;
                break;
            }
        }
        if (zip != nullptr) {
            Text(716, 540, 19, Pal().good,
                 (std::string(i18n::Tr("A downloads")) + ":  " + Fit(19, Renderable(zip->name), 250, false) + "  (" + FormatSize(zip->size) + ")").c_str());
        } else if (!files.empty()) {
            Text(716, 540, 19, Pal().warn, i18n::Tr("This mod is not a .zip, so it cannot be installed here yet."));
        }
        // The A button or a tap on the highlighted row starts the download.
        if (ui.storeInstallPending) {
            ui.storeInstallPending = false;
            if (zip != nullptr && g_store.dlState.load() == 0) {
                OpenRetroNetwork(ui, true);
                const std::string dest = std::string(SwitchMods::kFolder) + "/" + SafeFileName(cur.name, cur.id) + ".zip";
                {
                    std::lock_guard<std::mutex> lock(g_store.mutex);
                    g_store.dlName = Renderable(cur.name);
                    g_store.dlError.clear();
                }
                g_store.progress.done.store(0);
                g_store.progress.total.store(static_cast<uint64_t>(std::max<long long>(0, zip->size)));
                g_store.progress.cancel.store(false);
                g_store.dlState.store(1, std::memory_order_release);
                g_store.dlThread = std::thread(StoreDownloadWorker, zip->url, Renderable(cur.name), dest);
            } else if (zip == nullptr) {
                Notify(ui, "This mod is not a .zip, so it cannot be installed here yet.", Pal().warn, 5);
            }
        }
    }
    ui.storeInstallPending = false;
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawMessage(ui);
    DrawFooter({{'A', "Install"}, {'X', "Refresh"}, {'Y', "Category"}, {'B', "Back"}}, "");
}

void DrawPlaceholder(Ui& ui, const char* title) {
    DrawHeader(title, "");
    TextCentered(640, 300, 30, Pal().text, "Coming up.");
    if (g_in.back) {
        Go(ui, Screen::Home);
    }
    DrawFooter({{'B', "Back"}}, "");
}

void DrawFrame(Ui& ui) {
    SwitchImages::NewFrame();
    const ImGuiIO& io = ImGui::GetIO();
    g.display = io.DisplaySize;
    g.s = std::max(0.25f, io.DisplaySize.y / 720.0f);
    g.ox = std::max(0.0f, (io.DisplaySize.x - 1280.0f * g.s) * 0.5f);
    g.font = ImGui::GetFont();

    // Move the highlight (up/down in lists, left/right in dialogs), skipping disabled items.
    const Screen screenAtStart = ui.screen;
    {
        const int step = ui.navBoth ? (g_in.moveY != 0 ? g_in.moveY : g_in.moveX)
                                    : (ui.navHorizontal ? g_in.moveX : g_in.moveY);
        if (step != 0 && ui.itemCount > 0) {
            const int dir = step > 0 ? 1 : -1;
            int next = ui.sel;
            do {
                next += dir;
            } while (next >= 0 && next < ui.itemCount &&
                     static_cast<size_t>(next) < ui.prevEnabled.size() && !ui.prevEnabled[static_cast<size_t>(next)]);
            if (next >= 0 && next < ui.itemCount) {
                ui.sel = next;
                ui.selMoved = true;
            }
        }
    }
    ui.itemCounter = 0;
    ui.enabled.clear();
    if (ui.screen != Screen::ThemeEdit) {
        g_touchNoScroll = false;
    }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav;
    if (ImGui::Begin("##driftdroid-launcher", nullptr, kFlags)) {
        g.dl = ImGui::GetWindowDrawList();
        if (ui.starting) {
            DrawStarting();
            ++ui.startFrames;
        } else {
        DrawBackground();
        g_tabbed = TabOf(ui.screen) >= 0 && !ui.zipJob;
        g_subtitleX = ui.screen == Screen::Mods ? 420.0f : 64.0f;
        if (g_tabbed) {
            DrawTabBar(ui);
        }
        switch (ui.screen) {
        case Screen::Home: DrawHome(ui); break;
        case Screen::Import: DrawImport(ui); break;
        case Screen::Dialog: DrawDialog(ui); break;
        case Screen::Progress: DrawProgress(ui); break;
        case Screen::Done: DrawDone(ui); break;
        case Screen::Browse: DrawBrowse(ui); break;
        case Screen::RetroDialog: DrawRetroDialog(ui); break;
        case Screen::RetroProgress: DrawRetroProgress(ui); break;
        case Screen::Mods:
            DrawModsSegments(ui);
            if (g_in.moveX != 0 && !ui.zipJob) {
                g_modsPage = g_in.moveX > 0 ? 1 : 0;
                ui.sel = 0;
                ui.focusPending = true;
                ui.modsLoaded = false;
                if (g_modsPage == 1 && StoreListEmpty()) {
                    StoreLoad(ui, 1, false);
                }
            }
            if (g_modsPage == 1 && !ui.zipJob) {
                DrawStore(ui);
            } else {
                DrawMods(ui);
            }
            break;
        case Screen::Mii: DrawMii(ui); break;
        case Screen::Theme: DrawTheme(ui); break;
        case Screen::Rooms: DrawRooms(ui); break;
        case Screen::Ranks: DrawRanks(ui); break;
        case Screen::Profile: DrawProfile(ui); break;
        case Screen::ThemeEdit: DrawThemeEdit(ui); break;
        }
        g_tabbed = false;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);

    if (ui.screen == screenAtStart) {
        ui.itemCount = ui.itemCounter;
        ui.prevEnabled.swap(ui.enabled);
        if (ui.itemCount > 0) {
            ui.sel = std::clamp(ui.sel, 0, ui.itemCount - 1);
        }
    } else {
        ui.itemCount = 0;  // screen changed: no movement until it has drawn once
        ui.prevEnabled.clear();
    }
    ui.selMoved = false;
}

}  // namespace

void SwitchLauncherInitFonts(const AuroraWindowSize*) {
    ImGuiIO& io = ImGui::GetIO();
    if (R_FAILED(plInitialize(PlServiceType_User))) {
        return;  // keep ImGui's built-in font
    }
    // The shared font memory must stay valid for the life of the process, so the service is never
    // shut down and the atlas does not take ownership of the data.
    PlFontData standard{};
    if (R_FAILED(plGetSharedFontByType(&standard, PlSharedFontType_Standard)) || standard.address == nullptr) {
        return;
    }
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = 2;
    config.OversampleV = 1;
    // The language's own characters on top of the default range. The standard font covers Latin,
    // Cyrillic and Japanese; the console's Chinese and Korean fonts are merged in for those languages
    // (they are only asked for the characters the language uses, so the atlas stays small).
    i18n::SetLanguage(i18n::SavedChoice());
    static ImVector<ImWchar> glyphRanges;  // everything the chosen language needs
    static ImVector<ImWchar> nameRanges;   // only the characters of the languages' own names
    {
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
        for (const unsigned int codepoint : i18n::UsedCodepoints()) {
            builder.AddChar(static_cast<ImWchar>(codepoint));
        }
        for (const unsigned int codepoint : i18n::NameCodepoints()) {
            builder.AddChar(static_cast<ImWchar>(codepoint));
        }
        builder.BuildRanges(&glyphRanges);
        ImFontGlyphRangesBuilder names;
        for (const unsigned int codepoint : i18n::NameCodepoints()) {
            names.AddChar(static_cast<ImWchar>(codepoint));
        }
        names.BuildRanges(&nameRanges);
    }
    io.Fonts->AddFontFromMemoryTTF(standard.address, static_cast<int>(standard.size), kFontBakePx, &config,
                                   glyphRanges.Data);
    // The console's Korean and Chinese fonts are always merged in, for the Language list's own names;
    // in the matching language they also take that language's full text. Merged on top, the Chinese
    // font would replace the standard font's kanji with Chinese forms, so for Japanese it only gets
    // the few characters of the language names.
    const std::string& language = i18n::Language();
    for (const PlSharedFontType type : {PlSharedFontType_KO, PlSharedFontType_ChineseSimplified}) {
        const bool active = (type == PlSharedFontType_KO && language == "ko") ||
                            (type == PlSharedFontType_ChineseSimplified && language == "zh-Hans");
        PlFontData extra{};
        if (R_SUCCEEDED(plGetSharedFontByType(&extra, type)) && extra.address != nullptr) {
            ImFontConfig merge = config;
            merge.MergeMode = true;
            io.Fonts->AddFontFromMemoryTTF(extra.address, static_cast<int>(extra.size), kFontBakePx, &merge,
                                           active ? glyphRanges.Data : nameRanges.Data);
        }
    }
    PlFontData extended{};
    if (R_SUCCEEDED(plGetSharedFontByType(&extended, PlSharedFontType_NintendoExt)) && extended.address != nullptr) {
        static const ImWchar kButtonRange[] = {0xE000, 0xE153, 0};
        ImFontConfig merge = config;
        merge.MergeMode = true;
        io.Fonts->AddFontFromMemoryTTF(extended.address, static_cast<int>(extended.size), kFontBakePx, &merge,
                                       kButtonRange);
        g_haveButtonGlyphs = true;
    }
    // The baked size is large; the in-game settings panel uses ImGui's default scale, so bring it
    // back down to roughly the size the old built-in font had.
    io.FontGlobalScale = kInGameFontScale;
}

bool SwitchRunLauncher() {
    Ui ui;
    ui.dataRoot = RuntimeConfigFile::ResolvedDvdRoot();
    if (ui.dataRoot.empty()) {
        return true;
    }
    SwitchTheme::LoadFile(kThemeFile);
    RefreshData(ui);
    if (ui.dataState != DataState::Ready) {
        ui.images = SwitchImport::FindDiscImages();
    }
    // Started from the base game's launcher: go straight in, as long as everything is in place.
    // Straight in still goes through the splash below, the same as pressing Play, so the banner
    // is up while Retro Rewind starts instead of a black screen.
    if (FileExists(kSkipLauncherFlag)) {
        std::remove(kSkipLauncherFlag);
        if (RuntimeProduct::HasModCode() && ui.dataState == DataState::Ready && ui.retroRewindPack &&
            !RetroPackOutdated(ui)) {
            ui.starting = true;
        }
    }

    g_ui = &ui;
    SwitchImages::Configure(RuntimeConfigFile::ApplicationDataDirectory() / "cacert.pem", [] {
        if (g_ui != nullptr) {
            OpenRetroNetwork(*g_ui, false);
        }
    });
    g_in = PadInput{};
    g_in.armedAt = Clock::now() + std::chrono::milliseconds(600);
    // ImGui's own gamepad navigation (and its window switcher on X) stays off while the launcher
    // is open; restored below for the in-game settings panel.
    ImGuiIO& launcherIo = ImGui::GetIO();
    const ImGuiConfigFlags savedConfigFlags = launcherIo.ConfigFlags;
    launcherIo.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;

    auto nextFrame = Clock::now();
    constexpr auto kFrame = std::chrono::microseconds(16667);
    while (!ui.quit && !(ui.starting && ui.startFrames >= 3)) {
        HandleEvents(aurora_update());
        ResolveInput();
        if (!aurora_begin_frame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }
        aurora_wait_for_frame_worker();
        DrawFrame(ui);
        aurora_end_frame();

        // Hold roughly 60 fps; a frame that ran long just starts the next one right away.
        nextFrame += kFrame;
        const auto now = Clock::now();
        if (nextFrame > now) {
            std::this_thread::sleep_until(nextFrame);
        } else {
            nextFrame = now;
        }
    }
    // Hand over with the next frame already begun. The frame worker only reports a frame as sealed
    // once the following frame has been allowed to begin, and startup drains GX (which waits for
    // "sealed") before the guest begins a frame of its own - returning straight after end_frame
    // left the two waiting on each other forever. The caller marks the runtime's frame as active.
    if (ui.starting) {
        while (!aurora_begin_frame()) {
            HandleEvents(aurora_update());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    // Leaving with a download still running (the HOME menu closing the app): stop it and release
    // the network before anything else runs.
    ui.retroJob.reset();
    StopOnlineWorkers();
    StopStoreWorkers();
    SwitchImages::Stop();
    // Workers are joined above, so no thread is inside a socket. Close the sessions properly before the
    // loader gets the heap back: leaving them open made the loader map over memory the socket service
    // still held (bsdsocket aborted and the console crashed), seen after quitting with the network used.
    CloseRetroNetwork(ui);
    launcherIo.ConfigFlags = savedConfigFlags;
    g_ui = nullptr;
    g_in = PadInput{};
    return ui.starting;
}

std::string SwitchFindRetroRewindRoot() {
    if (const auto* mod = RuntimeProduct::ActiveMod()) {
        return FindModRoot(*mod);
    }
    static constexpr const char* kCandidates[] = {
        "sdmc:/switch/WiiCompiled/RetroRewind6",
        "sdmc:/switch/WiiCompiled/RetroRewind/RetroRewind6",
        "sdmc:/RetroRewind6",
    };
    for (const char* candidate : kCandidates) {
        if (FileExists((std::string(candidate) + "/Binaries/Code.pul").c_str())) {
            return candidate;
        }
    }
    return {};
}

#endif  // __SWITCH__
