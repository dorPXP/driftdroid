#include "switch_mii_face.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace SwitchMiiFace {

namespace {

struct Field {
    int offset;
    int bytes;
    int shift;
    int width;
};

int Get(const Face& f, Field field) {
    uint64_t word = 0;
    for (int i = 0; i < field.bytes; ++i) {
        word = (word << 8) | f.data[static_cast<size_t>(field.offset + i)];
    }
    return static_cast<int>((word >> field.shift) & ((1ull << field.width) - 1));
}

// Bit layout from the Mii Channel's record (wiibrew's Mii data page), as in the phone app's Mii.kt.
constexpr Field kIsGirl{0x00, 2, 14, 1};
constexpr Field kFavoriteColor{0x00, 2, 1, 4};
constexpr Field kFaceShape{0x20, 2, 13, 3};
constexpr Field kSkinColor{0x20, 2, 10, 3};
constexpr Field kFacialFeature{0x20, 2, 6, 4};
constexpr Field kHairType{0x22, 2, 9, 7};
constexpr Field kHairColor{0x22, 2, 6, 3};
constexpr Field kHairFlipped{0x22, 2, 5, 1};
constexpr Field kBrowType{0x24, 4, 27, 5};
constexpr Field kBrowRotation{0x24, 4, 22, 4};
constexpr Field kBrowColor{0x24, 4, 13, 3};
constexpr Field kBrowSize{0x24, 4, 9, 4};
constexpr Field kBrowVertical{0x24, 4, 4, 5};
constexpr Field kBrowSpacing{0x24, 4, 0, 4};
constexpr Field kEyeType{0x28, 4, 26, 6};
constexpr Field kEyeRotation{0x28, 4, 21, 3};
constexpr Field kEyeVertical{0x28, 4, 16, 5};
constexpr Field kEyeColor{0x28, 4, 13, 3};
constexpr Field kEyeSize{0x28, 4, 9, 3};
constexpr Field kEyeSpacing{0x28, 4, 5, 4};
constexpr Field kNoseType{0x2C, 2, 12, 4};
constexpr Field kNoseSize{0x2C, 2, 8, 4};
constexpr Field kNoseVertical{0x2C, 2, 3, 5};
constexpr Field kLipType{0x2E, 2, 11, 5};
constexpr Field kLipColor{0x2E, 2, 9, 2};
constexpr Field kLipSize{0x2E, 2, 5, 4};
constexpr Field kLipVertical{0x2E, 2, 0, 5};
constexpr Field kGlassesType{0x30, 2, 12, 4};
constexpr Field kGlassesColor{0x30, 2, 9, 3};
constexpr Field kGlassesSize{0x30, 2, 5, 3};
constexpr Field kGlassesVertical{0x30, 2, 0, 5};
constexpr Field kMustacheType{0x32, 2, 14, 2};
constexpr Field kBeardType{0x32, 2, 12, 2};
constexpr Field kFacialHairColor{0x32, 2, 9, 3};
constexpr Field kMustacheSize{0x32, 2, 5, 4};
constexpr Field kMustacheVertical{0x32, 2, 0, 5};
constexpr Field kMoleOn{0x34, 2, 15, 1};
constexpr Field kMoleSize{0x34, 2, 11, 4};
constexpr Field kMoleVertical{0x34, 2, 6, 5};
constexpr Field kMoleHorizontal{0x34, 2, 1, 5};

constexpr ImU32 Rgb(uint32_t rgb) { return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255); }

constexpr uint32_t kFavorite[] = {0xFC2114, 0xFF771B, 0xFFED21, 0x8FF01F, 0x008232, 0x0A50B8,
                                  0x47BAE1, 0xFF627E, 0x8A2AB0, 0x573E17, 0xFFFFFA, 0x181818};
constexpr uint32_t kSkin[] = {0xFFD39D, 0xFFB963, 0xDE7B3D, 0xFFAB80, 0xC85327, 0x752E17};
constexpr uint32_t kHair[] = {0x1A1A1A, 0x562D1B, 0x782515, 0x9D4A20, 0x988B8C, 0x684E1B, 0xAB6A24, 0xFFB757};
constexpr uint32_t kEyes[] = {0x1A1A1A, 0x6B7280, 0x96482D, 0xA59837, 0x555DC3, 0x488F64};
constexpr uint32_t kGlasses[] = {0x909090, 0xCA9366, 0xFF574D, 0x7B87BD, 0xFFAF47, 0xDCC5BE};

template <size_t N>
uint32_t Pick(const uint32_t (&table)[N], int index) {
    return table[static_cast<size_t>(std::clamp(index, 0, static_cast<int>(N) - 1))];
}

int Base64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

void Ellipse(ImDrawList* dl, ImVec2 c, float rx, float ry, ImU32 col) {
    constexpr int kSegments = 28;
    ImVec2 pts[kSegments];
    for (int i = 0; i < kSegments; ++i) {
        const float a = 6.2831853f * static_cast<float>(i) / kSegments;
        pts[i] = ImVec2(c.x + std::cos(a) * rx, c.y + std::sin(a) * ry);
    }
    dl->AddConvexPolyFilled(pts, kSegments, col);
}

}  // namespace

bool FromBase64(const std::string& text, Face* out) {
    std::vector<uint8_t> bytes;
    uint32_t acc = 0;
    int bits = 0;
    for (const char c : text) {
        if (c == '=' || c == '\n' || c == '\r' || c == ' ') {
            continue;
        }
        const int v = Base64Value(c);
        if (v < 0) {
            return false;
        }
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
        }
    }
    if (bytes.size() != static_cast<size_t>(kRecordBytes)) {
        return false;
    }
    const bool allZero = std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b == 0; });
    const bool allOnes = std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b == 0xFF; });
    if (allZero || allOnes) {
        return false;
    }
    std::copy(bytes.begin(), bytes.end(), out->data.begin());
    out->valid = true;
    return true;
}

void DrawAvatar(ImDrawList* dl, ImVec2 c, float size, const Face* face) {
    const bool blank = face == nullptr || !face->valid;
    const ImU32 favorite = blank ? IM_COL32(255, 255, 255, 40)
                                 : (Rgb(Pick(kFavorite, Get(*face, kFavoriteColor))) & 0x00FFFFFF) | (72u << 24);
    dl->AddCircleFilled(c, size / 2.0f, favorite, 32);
    if (blank) {
        const ImU32 grey = IM_COL32(255, 255, 255, 70);
        dl->AddCircleFilled(ImVec2(c.x, c.y - size * 0.08f), size * 0.16f, grey, 20);
        Ellipse(dl, ImVec2(c.x, c.y + size * 0.31f), size * 0.27f, size * 0.19f, grey);
        return;
    }
    const ImU32 skin = Rgb(Pick(kSkin, Get(*face, kSkinColor)));
    const ImU32 hair = Rgb(Pick(kHair, Get(*face, kHairColor)));
    const ImU32 eyes = Rgb(Pick(kEyes, Get(*face, kEyeColor)));
    const bool glasses = Get(*face, kGlassesType) > 0;
    const ImU32 glassColor = Rgb(Pick(kGlasses, Get(*face, kGlassesColor)));
    const bool facialHair = Get(*face, kMustacheType) > 0 || Get(*face, kBeardType) > 0;
    const ImU32 facialColor = Rgb(Pick(kHair, std::min(7, Get(*face, kFacialHairColor))));
    const float wide = 0.30f + static_cast<float>(Get(*face, kFaceShape)) * 0.006f;

    Ellipse(dl, ImVec2(c.x, c.y - size * 0.09f), size * (wide + 0.04f), size * 0.27f, hair);  // hair behind the face
    Ellipse(dl, ImVec2(c.x, c.y + size * 0.045f), size * wide, size * 0.315f, skin);           // face
    // Fringe: the upper half of an ellipse.
    {
        constexpr int kSegments = 16;
        ImVec2 pts[kSegments + 1];
        const float rx = size * (wide + 0.02f);
        const float ry = size * 0.155f;
        const ImVec2 fc(c.x, c.y - size * 0.215f);
        for (int i = 0; i <= kSegments; ++i) {
            const float a = 3.1415927f + 3.1415927f * static_cast<float>(i) / kSegments;
            pts[i] = ImVec2(fc.x + std::cos(a) * rx, fc.y + std::sin(a) * ry);
        }
        dl->AddConvexPolyFilled(pts, kSegments + 1, hair);
    }
    const float eyeY = c.y + size * 0.03f;
    dl->AddCircleFilled(ImVec2(c.x - size * 0.11f, eyeY), size * 0.035f, eyes, 12);
    dl->AddCircleFilled(ImVec2(c.x + size * 0.11f, eyeY), size * 0.035f, eyes, 12);
    if (glasses) {
        dl->AddCircle(ImVec2(c.x - size * 0.11f, eyeY), size * 0.075f, glassColor, 16, std::max(1.0f, size * 0.025f));
        dl->AddCircle(ImVec2(c.x + size * 0.11f, eyeY), size * 0.075f, glassColor, 16, std::max(1.0f, size * 0.025f));
    }
    if (facialHair) {
        Ellipse(dl, ImVec2(c.x, c.y + size * 0.18f), size * 0.12f, size * 0.04f, facialColor);
    } else {
        constexpr int kSegments = 10;
        ImVec2 pts[kSegments + 1];
        for (int i = 0; i <= kSegments; ++i) {
            const float a = (20.0f + 140.0f * static_cast<float>(i) / kSegments) * 0.0174533f;
            pts[i] = ImVec2(c.x + std::cos(a) * size * 0.08f, c.y + size * 0.1f + std::sin(a) * size * 0.05f + size * 0.05f);
        }
        dl->AddPolyline(pts, kSegments + 1, IM_COL32(0x9C, 0x3B, 0x2B, 255), 0, std::max(1.0f, size * 0.022f));
    }
}

}  // namespace SwitchMiiFace
