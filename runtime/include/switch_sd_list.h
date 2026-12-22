#pragma once

// Lists a folder on the Switch's SD card through the card's own directory reads, which carry every
// file's size. Listing with std::filesystem costs a stat per file on top of the directory read, and
// on the Switch each stat is several file system requests (the entry's type, then open, size and
// close): for Retro Rewind's pack, thousands of files read at every start (DVDInit's disc index).

#include <cstdint>
#include <functional>
#include <string>

namespace SwitchSdList {

struct Entry {
    std::string path;  // the root, as given, joined with the names below it
    bool directory = false;
    uint64_t size = 0;  // files only
};

// Calls `visit` for every entry under `root`, a folder before what is in it (the order of
// std::filesystem::recursive_directory_iterator). False, having visited nothing, when `root` is
// not an "sdmc:/" path or cannot be opened, or on any other platform: the caller lists it itself.
// A sub-folder that cannot be opened is left out.
bool List(const std::string& root, bool recursive, const std::function<void(const Entry&)>& visit);

// What is at `path` on the SD card, from one listing of its folder, kept for the next lookup in
// that folder: Retro Rewind's XML names 152 single files across a few folders, each a stat (or
// two) before. Unknown when the listing has no entry spelled so (names on the card ignore case),
// `path` is not an "sdmc:/" path, its folder cannot be listed, or on any other platform: the caller
// stats it itself. For boot-time scans of files nothing writes meanwhile.
enum class Found { Unknown, File, Directory };
Found Lookup(const std::string& path, uint64_t* size = nullptr);

}  // namespace SwitchSdList
