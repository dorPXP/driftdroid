#pragma once

// Which of Retro Rewind's update archives the Switch downloader applies to the pack on the card
// (retro_rewind_download.cpp). The list is oldest first: the updates this DriftDroid was released
// with, then any a DriftDroid Builder build added for releases newer than the pinned full archive.

#include <cstddef>
#include <string_view>
#include <vector>

struct RetroUpdate {
    std::string_view version;
    std::string_view codeSha;     // Code.pul once this update is in
    std::string_view fromVersion; // the pack it applies to: version (empty = any)...
    std::string_view fromCodeSha; // ...and game code
};

struct RetroUpdatePlan {
    bool fullArchive;
    size_t firstUpdate; // apply updates[firstUpdate..end]; after the full archive when fullArchive
};

// "6.13.10" is newer than "6.13.9": compared number by number. Text that is not a version counts
// as oldest.
inline int CompareRetroVersions(std::string_view a, std::string_view b) {
    const auto next = [](std::string_view& text) {
        unsigned long value = 0;
        size_t i = 0;
        for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) {
            value = value * 10 + static_cast<unsigned long>(text[i] - '0');
        }
        text.remove_prefix(i < text.size() && text[i] == '.' ? i + 1 : text.size());
        return value;
    };
    while (!a.empty() || !b.empty()) {
        const unsigned long x = next(a);
        const unsigned long y = next(b);
        if (x != y) {
            return x < y ? -1 : 1;
        }
    }
    return 0;
}

// `inFullArchive`: how many of the updates the pinned full archive already contains.
// `partialOrNone`: a full download was left unfinished (or there is no pack to update).
// `interrupted`: the pack itself holds an unfinished update.
inline RetroUpdatePlan PlanRetroUpdate(const std::vector<RetroUpdate>& updates, size_t inFullArchive,
                                       std::string_view code, std::string_view version, bool partialOrNone,
                                       bool interrupted) {
    const RetroUpdatePlan full{true, inFullArchive};
    if (partialOrNone || updates.empty() || code.empty()) {
        return full;
    }
    const size_t last = updates.size() - 1;
    if (code == updates[last].codeSha) {
        if (version != updates[last].version) {
            // The right game code but behind: every update newer than the pack's version, none
            // from before this game code arrived (those carry older code).
            size_t arrived = 0;
            while (updates[arrived].codeSha != code) {
                ++arrived;
            }
            size_t first = arrived;
            while (first < last && CompareRetroVersions(updates[first].version, version) <= 0) {
                ++first;
            }
            return {false, first};
        }
        // A pack already at the newest version is downloaded afresh: that is what asking again
        // means. Unless its last update never finished.
        return interrupted ? RetroUpdatePlan{false, last} : full;
    }
    for (size_t i = 0; i < updates.size(); ++i) {
        if (code == updates[i].fromCodeSha && (updates[i].fromVersion.empty() || version == updates[i].fromVersion)) {
            return {false, i};
        }
    }
    return full;
}
