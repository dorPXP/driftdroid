#include "switch_images.h"

#include <aurora/imgui.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "switch_net.h"
#include "switch_theme.h"

namespace SwitchImages {
namespace {

using Clock = std::chrono::steady_clock;

enum class State { Queued, Loading, Decoded, Ready, Failed };

struct Entry {
    std::string host;
    std::string path;
    std::string jsonField;
    State state = State::Queued;
    std::vector<unsigned char> rgba;
    int width = 0;
    int height = 0;
    ImTextureID texture = 0;
    uint64_t lastAsked = 0;
    Clock::time_point failedAt{};
};

constexpr int kWorkers = 2;
constexpr int kMaxTextures = 220;  // aurora cannot free a texture, so the total is capped
constexpr int kUploadsPerFrame = 2;
constexpr uint64_t kStaleTicks = 600;  // a request nobody has asked about for this many frames is skipped
constexpr size_t kMaxDecodedBytes = 24u * 1024u * 1024u;  // decoded but not yet uploaded pictures
constexpr uint64_t kSweepEvery = 60;
constexpr auto kRetryAfter = std::chrono::seconds(90);

std::mutex g_mutex;
std::condition_variable g_wake;
std::unordered_map<std::string, std::unique_ptr<Entry>> g_cache;
std::thread g_threads[kWorkers];
bool g_started = false;
bool g_stop = false;
uint64_t g_tick = 0;  // guarded by g_mutex
size_t g_decodedBytes = 0;  // guarded by g_mutex
int g_uploadsLeft = kUploadsPerFrame;
int g_textures = 0;
std::filesystem::path g_ca;
void (*g_ensureNetwork)() = nullptr;

std::string Key(const std::string& host, const std::string& path, const char* field) {
    return host + path + (field != nullptr ? std::string("#") + field : std::string());
}

int Base64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool Base64Decode(const std::string& text, std::string* out) {
    uint32_t acc = 0;
    int bits = 0;
    for (const char c : text) {
        if (c == '=' || c == '\n' || c == '\r') {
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
            out->push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return !out->empty();
}

// Picks the queued picture the player asked about most recently. Caller holds the lock.
Entry* PickWork() {
    Entry* best = nullptr;
    if (g_decodedBytes >= kMaxDecodedBytes) {
        return nullptr;  // wait for the render thread to upload some before decoding more
    }
    for (auto& [key, e] : g_cache) {
        if (e->state != State::Queued || g_tick - e->lastAsked > kStaleTicks) {
            continue;
        }
        if (best == nullptr || e->lastAsked > best->lastAsked) {
            best = e.get();
        }
    }
    return best;
}

void Worker() {
    for (;;) {
        Entry* work = nullptr;
        std::string host, path, field;
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            for (;;) {
                if (g_stop) {
                    return;
                }
                work = PickWork();
                if (work != nullptr) {
                    break;
                }
                g_wake.wait_for(lock, std::chrono::milliseconds(500));
            }
            work->state = State::Loading;
            host = work->host;
            path = work->path;
            field = work->jsonField;
        }
        // Entries are never erased, so [work] stays valid while the lock is not held.
        std::vector<unsigned char> pixels;
        int w = 0, h = 0;
        bool ok = false;
        const SwitchNet::Response res = SwitchNet::HttpsGet(host.c_str(), path, g_ca, 2'500'000);
        if (res.Ok() && !res.body.empty()) {
            std::string decoded;
            const std::string* image = &res.body;
            if (!field.empty()) {
                SwitchNet::Json root;
                if (SwitchNet::ParseJson(res.body, &root) && Base64Decode(root.Str(field.c_str()), &decoded)) {
                    image = &decoded;
                } else {
                    image = nullptr;
                }
            }
            if (image != nullptr) {
                ok = SwitchTheme::DecodeImage(reinterpret_cast<const unsigned char*>(image->data()), image->size(), 2'000'000,
                                              &pixels, &w, &h);
            }
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        if (ok && g_tick - work->lastAsked > kStaleTicks) {
            work->state = State::Queued;  // the player scrolled away meanwhile: do not keep the pixels
        } else if (ok) {
            work->rgba = std::move(pixels);
            work->width = w;
            work->height = h;
            work->state = State::Decoded;
            g_decodedBytes += work->rgba.size();
        } else {
            work->state = State::Failed;
            work->failedAt = Clock::now();
        }
    }
}

}  // namespace

void Configure(const std::filesystem::path& caBundle, void (*ensureNetwork)()) {
    g_ca = caBundle;
    g_ensureNetwork = ensureNetwork;
}

void NewFrame() {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_tick;
    g_uploadsLeft = kUploadsPerFrame;
    if (g_tick % kSweepEvery != 0) {
        return;
    }
    // Drop decoded pictures nobody asked about for a while (the list was scrolled away).
    for (auto& [key, e] : g_cache) {
        if (e->state == State::Decoded && g_tick - e->lastAsked > kStaleTicks) {
            g_decodedBytes -= e->rgba.size();
            e->rgba.clear();
            e->rgba.shrink_to_fit();
            e->state = State::Queued;
        }
    }
}

ImTextureID Get(const std::string& host, const std::string& path, const char* jsonField) {
    if (host.empty() || path.empty()) {
        return 0;
    }
    std::unique_lock<std::mutex> lock(g_mutex);
    auto& slot = g_cache[Key(host, path, jsonField)];
    if (!slot) {
        slot = std::make_unique<Entry>();
        slot->host = host;
        slot->path = path;
        slot->jsonField = jsonField != nullptr ? jsonField : "";
    }
    Entry& e = *slot;
    e.lastAsked = g_tick;
    switch (e.state) {
    case State::Ready:
        return e.texture;
    case State::Decoded:
        if (g_uploadsLeft > 0) {
            if (g_textures >= kMaxTextures) {
                e.state = State::Failed;
                e.failedAt = Clock::time_point::max();  // never retried: the pool is full
                g_decodedBytes -= e.rgba.size();
                e.rgba.clear();
                e.rgba.shrink_to_fit();
                return 0;
            }
            --g_uploadsLeft;
            e.texture = aurora_imgui_add_texture(static_cast<uint32_t>(e.width), static_cast<uint32_t>(e.height), e.rgba.data());
            ++g_textures;
            g_decodedBytes -= e.rgba.size();
            e.rgba.clear();
            e.rgba.shrink_to_fit();
            e.state = State::Ready;
            return e.texture;
        }
        return 0;
    case State::Failed:
        if (e.failedAt != Clock::time_point::max() && Clock::now() - e.failedAt > kRetryAfter) {
            e.state = State::Queued;
            g_wake.notify_one();
        }
        return 0;
    case State::Queued:
    case State::Loading:
        break;
    }
    if (!g_started) {
        g_started = true;
        g_stop = false;
        lock.unlock();
        if (g_ensureNetwork != nullptr) {
            g_ensureNetwork();
        }
        lock.lock();
        for (std::thread& t : g_threads) {
            t = std::thread(Worker);
        }
    }
    g_wake.notify_one();
    return 0;
}

void Stop() {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_started) {
            return;
        }
        g_stop = true;
    }
    g_wake.notify_all();
    for (std::thread& t : g_threads) {
        if (t.joinable()) {
            t.join();
        }
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_started = false;
}

}  // namespace SwitchImages
