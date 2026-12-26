#pragma once

// A small HTTPS GET client (mbedTLS, certificates checked against cacert.pem) and a JSON reader, for the
// launcher's Rooms and Ranks pages. Blocking: call from a worker thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace SwitchNet {

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;

    // Defined below the struct: the standard library may need the finished type for pair<..., Json>.
    Json();
    Json(const Json&);
    Json(Json&&) noexcept;
    Json& operator=(const Json&);
    Json& operator=(Json&&) noexcept;
    ~Json();

    const Json* Get(const char* key) const;
    std::string Str(const char* key, const std::string& fallback = "") const;
    double Num(const char* key, double fallback = 0) const;
    bool Bool(const char* key, bool fallback = false) const;
    bool Has(const char* key) const { return Get(key) != nullptr && Get(key)->type != Type::Null; }
};
inline Json::Json() = default;
inline Json::Json(const Json&) = default;
inline Json::Json(Json&&) noexcept = default;
inline Json& Json::operator=(const Json&) = default;
inline Json& Json::operator=(Json&&) noexcept = default;
inline Json::~Json() = default;

// False on malformed input (nesting deeper than 64 is refused).
bool ParseJson(const std::string& text, Json* out);

struct Response {
    int status = 0;
    std::string body;
    std::string error;  // empty when a response was received
    bool Ok() const { return error.empty() && status >= 200 && status < 300; }
};

Response HttpsGet(const char* host, const std::string& path, const std::filesystem::path& caBundle,
                  size_t maxBytes = 4'000'000);

// Progress of a download, shared with the thread that started it.
struct Progress {
    std::atomic<uint64_t> done{0};
    std::atomic<uint64_t> total{0};  // 0 until the size is known
    std::atomic<bool> cancel{false};
};

// Downloads [url] (https only, redirects followed) into [destination], through a ".part" file that is
// renamed when complete. Returns "" on success, otherwise a short reason.
std::string HttpsDownload(const std::string& url, const std::filesystem::path& destination, const std::filesystem::path& caBundle,
                          Progress* progress);

}  // namespace SwitchNet
