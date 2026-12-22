#include "switch_sd_list.h"

#if defined(__SWITCH__)
#include <switch.h>

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>
#endif

namespace SwitchSdList {

#if defined(__SWITCH__)
namespace {

constexpr const char* kPrefix = "sdmc:";

// One folder's entries, read before descending so only one directory handle is open at a time.
bool ReadFolder(FsFileSystem* fs, const std::string& path, std::vector<FsDirectoryEntry>& out) {
    char fsPath[FS_MAX_PATH];
    if (path.size() >= sizeof(fsPath)) {
        return false;
    }
    std::memcpy(fsPath, path.c_str(), path.size() + 1);
    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(fs, fsPath, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir))) {
        return false;
    }
    out.clear();
    FsDirectoryEntry batch[64];
    for (;;) {
        s64 count = 0;
        if (R_FAILED(fsDirRead(&dir, &count, sizeof(batch) / sizeof(batch[0]), batch)) || count <= 0) {
            break;
        }
        out.insert(out.end(), batch, batch + count);
    }
    fsDirClose(&dir);
    return true;
}

// Joins as std::filesystem::path's operator/ does, so entries are spelled as directory_iterator
// spells them (the caller takes paths relative to the root it gave).
std::string Join(const std::string& dir, const char* name) {
    return dir.empty() || dir.back() == '/' ? dir + name : dir + "/" + name;
}

// `entries` is the folder at `fsPath` (`shown` as the caller spells it), already read.
void Walk(FsFileSystem* fs, const std::string& fsPath, const std::string& shown,
          const std::vector<FsDirectoryEntry>& entries, bool recursive, const std::function<void(const Entry&)>& visit) {
    Entry entry;
    for (const FsDirectoryEntry& e : entries) {
        const std::string child = Join(fsPath, e.name);
        entry.path = Join(shown, e.name);
        entry.directory = e.type == FsDirEntryType_Dir;
        entry.size = entry.directory ? 0 : static_cast<uint64_t>(e.file_size);
        visit(entry);
        std::vector<FsDirectoryEntry> children;
        if (entry.directory && recursive && ReadFolder(fs, child, children)) {
            const std::string childShown = entry.path;
            Walk(fs, child, childShown, children, recursive, visit);
        }
    }
}

}  // namespace

bool List(const std::string& root, bool recursive, const std::function<void(const Entry&)>& visit) {
    if (root.compare(0, std::strlen(kPrefix), kPrefix) != 0) {
        return false;
    }
    FsFileSystem* fs = fsdevGetDeviceFileSystem("sdmc");
    if (fs == nullptr) {
        return false;
    }
    std::string fsPath = root.substr(std::strlen(kPrefix));
    if (fsPath.empty() || fsPath.front() != '/') {
        fsPath.insert(fsPath.begin(), '/');
    }
    while (fsPath.size() > 1 && fsPath.back() == '/') {
        fsPath.pop_back();
    }
    std::vector<FsDirectoryEntry> entries;
    if (!ReadFolder(fs, fsPath, entries)) {
        return false;
    }
    Walk(fs, fsPath, root, entries, recursive, visit);
    return true;
}

Found Lookup(const std::string& path, uint64_t* size) {
    if (path.compare(0, std::strlen(kPrefix), kPrefix) != 0) {
        return Found::Unknown;
    }
    std::string fsPath = path.substr(std::strlen(kPrefix));
    while (fsPath.size() > 1 && fsPath.back() == '/') {
        fsPath.pop_back();
    }
    const size_t slash = fsPath.rfind('/');
    if (slash == std::string::npos || slash + 1 >= fsPath.size()) {
        return Found::Unknown;
    }
    const std::string folder = slash == 0 ? "/" : fsPath.substr(0, slash);
    const std::string name = fsPath.substr(slash + 1);

    // The SD card's names are case-insensitive, its listings are not: keep the case as listed and
    // let a miss fall back to the caller's own stat.
    struct Folder {
        bool listed = false;
        std::unordered_map<std::string, FsDirectoryEntry> entries;
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, Folder> folders;
    std::lock_guard lock(mutex);
    Folder& cached = folders[folder];
    if (!cached.listed) {
        FsFileSystem* fs = fsdevGetDeviceFileSystem("sdmc");
        std::vector<FsDirectoryEntry> entries;
        if (fs == nullptr || !ReadFolder(fs, folder, entries)) {
            folders.erase(folder);
            return Found::Unknown;
        }
        for (const FsDirectoryEntry& e : entries) {
            cached.entries.emplace(e.name, e);
        }
        cached.listed = true;
    }
    const auto it = cached.entries.find(name);
    if (it == cached.entries.end()) {
        return Found::Unknown;
    }
    if (it->second.type == FsDirEntryType_Dir) {
        return Found::Directory;
    }
    if (size != nullptr) {
        *size = static_cast<uint64_t>(it->second.file_size);
    }
    return Found::File;
}
#else
bool List(const std::string&, bool, const std::function<void(const Entry&)>&) {
    return false;
}

Found Lookup(const std::string&, uint64_t*) {
    return Found::Unknown;
}
#endif

}  // namespace SwitchSdList
