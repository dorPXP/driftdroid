#include "switch_net.h"

#ifndef SWITCHNET_JSON_ONLY  // (the PC test of the JSON reader skips the network half)
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <memory>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace SwitchNet {

// ---------------------------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------------------------

const Json* Json::Get(const char* key) const {
    for (const auto& [name, value] : object) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

std::string Json::Str(const char* key, const std::string& fallback) const {
    const Json* v = Get(key);
    return v != nullptr && v->type == Type::String ? v->string : fallback;
}

double Json::Num(const char* key, double fallback) const {
    const Json* v = Get(key);
    return v != nullptr && v->type == Type::Number ? v->number : fallback;
}

bool Json::Bool(const char* key, bool fallback) const {
    const Json* v = Get(key);
    return v != nullptr && v->type == Type::Bool ? v->boolean : fallback;
}

namespace {

struct Reader {
    const std::string& s;
    size_t i = 0;
    explicit Reader(const std::string& text) : s(text) {}

    void Space() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
            ++i;
        }
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    bool Hex4(uint32_t* out) {
        if (i + 4 > s.size()) {
            return false;
        }
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i + static_cast<size_t>(k)];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        i += 4;
        *out = v;
        return true;
    }

    bool String(std::string* out) {
        if (i >= s.size() || s[i] != '"') {
            return false;
        }
        ++i;
        out->clear();
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c != '\\') {
                *out += c;
                continue;
            }
            if (i >= s.size()) {
                return false;
            }
            const char e = s[i++];
            switch (e) {
            case 'n': *out += '\n'; break;
            case 't': *out += '\t'; break;
            case 'r': *out += '\r'; break;
            case 'b': *out += '\b'; break;
            case 'f': *out += '\f'; break;
            case 'u': {
                uint32_t cp = 0;
                if (!Hex4(&cp)) {
                    return false;
                }
                if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                    i += 2;
                    uint32_t low = 0;
                    if (!Hex4(&low)) {
                        return false;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                }
                AppendUtf8(*out, cp);
                break;
            }
            default: *out += e; break;
            }
        }
        if (i >= s.size()) {
            return false;
        }
        ++i;
        return true;
    }

    bool Value(Json* out, int depth) {
        if (depth > 64) {
            return false;
        }
        Space();
        if (i >= s.size()) {
            return false;
        }
        const char c = s[i];
        if (c == '"') {
            out->type = Json::Type::String;
            return String(&out->string);
        }
        if (c == '{') {
            ++i;
            out->type = Json::Type::Object;
            Space();
            if (i < s.size() && s[i] == '}') {
                ++i;
                return true;
            }
            while (true) {
                Space();
                std::string key;
                if (!String(&key)) {
                    return false;
                }
                Space();
                if (i >= s.size() || s[i] != ':') {
                    return false;
                }
                ++i;
                out->object.emplace_back(std::move(key), Json{});
                if (!Value(&out->object.back().second, depth + 1)) {
                    return false;
                }
                Space();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == '}') {
                    ++i;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            ++i;
            out->type = Json::Type::Array;
            Space();
            if (i < s.size() && s[i] == ']') {
                ++i;
                return true;
            }
            while (true) {
                out->array.emplace_back();
                if (!Value(&out->array.back(), depth + 1)) {
                    return false;
                }
                Space();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == ']') {
                    ++i;
                    return true;
                }
                return false;
            }
        }
        if (s.compare(i, 4, "true") == 0) {
            i += 4;
            out->type = Json::Type::Bool;
            out->boolean = true;
            return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            i += 5;
            out->type = Json::Type::Bool;
            return true;
        }
        if (s.compare(i, 4, "null") == 0) {
            i += 4;
            return true;
        }
        char* end = nullptr;
        const double v = std::strtod(s.c_str() + i, &end);
        if (end == s.c_str() + i || !std::isfinite(v)) {
            return false;
        }
        i = static_cast<size_t>(end - s.c_str());
        out->type = Json::Type::Number;
        out->number = v;
        return true;
    }
};

}  // namespace

bool ParseJson(const std::string& text, Json* out) {
    Reader r(text);
    *out = Json{};
    if (!r.Value(out, 0)) {
        return false;
    }
    r.Space();
    return r.i == text.size();
}

#ifndef SWITCHNET_JSON_ONLY
// ---------------------------------------------------------------------------------------------
// HTTPS
// ---------------------------------------------------------------------------------------------

namespace {

constexpr int kTimeoutSeconds = 20;

int BioSend(void* ctx, const unsigned char* buf, size_t len) {
    const ssize_t n = ::send(*static_cast<int*>(ctx), buf, len, 0);
    return n < 0 ? -0x004E : static_cast<int>(n);
}

int BioRecv(void* ctx, unsigned char* buf, size_t len) {
    const ssize_t n = ::recv(*static_cast<int*>(ctx), buf, len, 0);
    return n < 0 ? -0x004C : static_cast<int>(n);
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

struct Url {
    std::string host;
    std::string path;
};

bool SplitUrl(const std::string& url, const std::string& currentHost, Url* out) {
    if (url.compare(0, 8, "https://") == 0) {
        const size_t slash = url.find('/', 8);
        out->host = url.substr(8, slash == std::string::npos ? std::string::npos : slash - 8);
        out->path = slash == std::string::npos ? "/" : url.substr(slash);
        return !out->host.empty();
    }
    if (!url.empty() && url[0] == '/') {
        out->host = currentHost;
        out->path = url;
        return true;
    }
    return false;  // plain http or something else: not followed
}

// One TLS connection that has sent a GET and read the response head.
class Request {
public:
    Request() {
        mbedtls_entropy_init(&entropy_);
        mbedtls_ctr_drbg_init(&drbg_);
        mbedtls_x509_crt_init(&roots_);
        mbedtls_ssl_init(&ssl_);
        mbedtls_ssl_config_init(&config_);
    }
    ~Request() {
        mbedtls_ssl_free(&ssl_);
        mbedtls_ssl_config_free(&config_);
        mbedtls_x509_crt_free(&roots_);
        mbedtls_ctr_drbg_free(&drbg_);
        mbedtls_entropy_free(&entropy_);
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    Request(const Request&) = delete;
    Request& operator=(const Request&) = delete;

    // Connects, sends the GET and reads the head. Empty string = ok, otherwise what went wrong.
    std::string Start(const Url& url, const std::filesystem::path& caBundle) {
        static const char tag[] = "driftdroid_launcher_net";
        if (mbedtls_ctr_drbg_seed(&drbg_, mbedtls_entropy_func, &entropy_, reinterpret_cast<const unsigned char*>(tag),
                                  sizeof(tag) - 1) != 0) {
            return "tls setup";
        }
        if (mbedtls_x509_crt_parse_file(&roots_, caBundle.string().c_str()) < 0) {
            return "certificates missing";
        }
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* list = nullptr;
        if (::getaddrinfo(url.host.c_str(), "443", &hints, &list) != 0 || list == nullptr) {
            return "no network";
        }
        for (const addrinfo* a = list; a != nullptr && fd_ < 0; a = a->ai_next) {
            const int s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s < 0) {
                continue;
            }
            timeval timeout{};
            timeout.tv_sec = kTimeoutSeconds;
            ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            if (::connect(s, a->ai_addr, a->ai_addrlen) == 0) {
                fd_ = s;
            } else {
                ::close(s);
            }
        }
        ::freeaddrinfo(list);
        if (fd_ < 0) {
            return "could not connect";
        }
        if (mbedtls_ssl_config_defaults(&config_, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
            return "tls setup";
        }
        mbedtls_ssl_conf_authmode(&config_, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&config_, &roots_, nullptr);
        mbedtls_ssl_conf_rng(&config_, mbedtls_ctr_drbg_random, &drbg_);
        if (mbedtls_ssl_setup(&ssl_, &config_) != 0 || mbedtls_ssl_set_hostname(&ssl_, url.host.c_str()) != 0) {
            return "tls setup";
        }
        mbedtls_ssl_set_bio(&ssl_, &fd_, BioSend, BioRecv, nullptr);
        int rc = 0;
        while ((rc = mbedtls_ssl_handshake(&ssl_)) != 0) {
            if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
                return "secure connection failed";
            }
        }
        std::string request = "GET " + url.path + " HTTP/1.1\r\nHost: " + url.host +
                              "\r\nUser-Agent: DriftDroid\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n";
        for (size_t sent = 0; sent < request.size();) {
            rc = mbedtls_ssl_write(&ssl_, reinterpret_cast<const unsigned char*>(request.data()) + sent, request.size() - sent);
            if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                continue;
            }
            if (rc <= 0) {
                return "request failed";
            }
            sent += static_cast<size_t>(rc);
        }
        // The head: everything up to the blank line; whatever was read past it belongs to the body.
        std::string raw;
        std::vector<unsigned char> buffer(4096);
        size_t headEnd = std::string::npos;
        while (headEnd == std::string::npos) {
            if (raw.size() > 65536) {
                return "no answer";
            }
            const int n = RawRead(buffer.data(), buffer.size());
            if (n <= 0) {
                return "no answer";
            }
            raw.append(reinterpret_cast<const char*>(buffer.data()), static_cast<size_t>(n));
            headEnd = raw.find("\r\n\r\n");
        }
        if (raw.compare(0, 5, "HTTP/") != 0) {
            return "no answer";
        }
        head_ = raw.substr(0, headEnd);
        leftover_ = raw.substr(headEnd + 4);
        const std::string lower = Lower(head_);
        const size_t space = lower.find(' ');
        status_ = space == std::string::npos ? 0 : std::atoi(lower.c_str() + space + 1);
        chunked_ = lower.find("transfer-encoding: chunked") != std::string::npos;
        const size_t cl = lower.find("content-length:");
        if (cl != std::string::npos) {
            remaining_ = std::strtoll(lower.c_str() + cl + 15, nullptr, 10);
            total_ = remaining_;
        }
        return "";
    }

    int Status() const { return status_; }
    long long ContentLength() const { return total_; }

    std::string Location() const {
        const std::string lower = Lower(head_);
        const size_t at = lower.find("\r\nlocation:");
        if (at == std::string::npos) {
            return "";
        }
        size_t start = at + 11;
        while (start < head_.size() && head_[start] == ' ') {
            ++start;
        }
        const size_t end = head_.find("\r\n", start);
        return head_.substr(start, end == std::string::npos ? std::string::npos : end - start);
    }

    // Body bytes: 0 at the end, -1 on an error.
    int Body(unsigned char* out, size_t size) {
        if (done_) {
            return 0;
        }
        if (chunked_) {
            while (chunkLeft_ == 0) {
                if (chunkEnded_) {
                    done_ = true;
                    return 0;
                }
                // "size\r\n" (after the CRLF that ends the previous chunk)
                std::string line;
                while (line.size() < 32) {
                    unsigned char c = 0;
                    if (RawRead(&c, 1) <= 0) {
                        return -1;
                    }
                    if (c == '\n') {
                        break;
                    }
                    if (c != '\r') {
                        line += static_cast<char>(c);
                    }
                }
                if (line.empty()) {
                    continue;  // the CRLF after a chunk
                }
                chunkLeft_ = std::strtoll(line.c_str(), nullptr, 16);
                if (chunkLeft_ == 0) {
                    chunkEnded_ = true;
                }
            }
            const int n = RawRead(out, static_cast<size_t>(std::min<long long>(static_cast<long long>(size), chunkLeft_)));
            if (n <= 0) {
                return -1;
            }
            chunkLeft_ -= n;
            return n;
        }
        if (remaining_ >= 0) {
            if (remaining_ == 0) {
                done_ = true;
                return 0;
            }
            const int n = RawRead(out, static_cast<size_t>(std::min<long long>(static_cast<long long>(size), remaining_)));
            if (n <= 0) {
                return -1;
            }
            remaining_ -= n;
            return n;
        }
        const int n = RawRead(out, size);
        if (n <= 0) {
            done_ = true;
            return 0;
        }
        return n;
    }

private:
    int RawRead(unsigned char* out, size_t size) {
        if (leftoverPos_ < leftover_.size()) {
            const size_t n = std::min(size, leftover_.size() - leftoverPos_);
            std::memcpy(out, leftover_.data() + leftoverPos_, n);
            leftoverPos_ += n;
            return static_cast<int>(n);
        }
        int rc = 0;
        do {
            rc = mbedtls_ssl_read(&ssl_, out, size);
        } while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
        return rc;
    }

    mbedtls_entropy_context entropy_;
    mbedtls_ctr_drbg_context drbg_;
    mbedtls_x509_crt roots_;
    mbedtls_ssl_context ssl_;
    mbedtls_ssl_config config_;
    int fd_ = -1;
    std::string head_;
    std::string leftover_;
    size_t leftoverPos_ = 0;
    int status_ = 0;
    bool chunked_ = false;
    long long remaining_ = -1;
    long long total_ = -1;
    long long chunkLeft_ = 0;
    bool chunkEnded_ = false;
    bool done_ = false;
};

// Opens [url], following up to five redirects. On success [*request] holds a 2xx response ready to read.
std::string Open(const Url& first, const std::filesystem::path& ca, std::unique_ptr<Request>* request, int* status) {
    Url url = first;
    for (int hop = 0; hop < 6; ++hop) {
        auto r = std::make_unique<Request>();
        const std::string error = r->Start(url, ca);
        if (!error.empty()) {
            return error;
        }
        *status = r->Status();
        if (r->Status() >= 300 && r->Status() < 400) {
            Url next;
            if (!SplitUrl(r->Location(), url.host, &next)) {
                return "bad redirect";
            }
            url = next;
            continue;
        }
        *request = std::move(r);
        return "";
    }
    return "too many redirects";
}

}  // namespace

Response HttpsGet(const char* host, const std::string& path, const std::filesystem::path& caBundle, size_t maxBytes) {
    Response res;
    std::unique_ptr<Request> request;
    res.error = Open(Url{host, path}, caBundle, &request, &res.status);
    if (!res.error.empty()) {
        return res;
    }
    std::vector<unsigned char> buffer(8192);
    while (true) {
        const int n = request->Body(buffer.data(), buffer.size());
        if (n < 0) {
            break;  // truncated: keep what arrived
        }
        if (n == 0) {
            break;
        }
        res.body.append(reinterpret_cast<const char*>(buffer.data()), static_cast<size_t>(n));
        if (res.body.size() > maxBytes) {
            res.error = "answer too big";
            res.body.clear();
            return res;
        }
    }
    return res;
}

std::string HttpsDownload(const std::string& url, const std::filesystem::path& destination, const std::filesystem::path& caBundle,
                          Progress* progress) {
    Url first;
    if (!SplitUrl(url, "", &first)) {
        return "bad address";
    }
    std::unique_ptr<Request> request;
    int status = 0;
    std::string error = Open(first, caBundle, &request, &status);
    if (!error.empty()) {
        return error;
    }
    if (status < 200 || status >= 300) {
        return "server answered " + std::to_string(status);
    }
    if (progress != nullptr && request->ContentLength() > 0) {
        progress->total.store(static_cast<uint64_t>(request->ContentLength()));
    }
    std::filesystem::path partial = destination;
    partial += ".part";
    std::error_code ec;
    std::filesystem::create_directories(destination.parent_path(), ec);
    FILE* out = std::fopen(partial.string().c_str(), "wb");
    if (out == nullptr) {
        return "could not write the file";
    }
    std::vector<unsigned char> buffer(65536);
    uint64_t done = 0;
    while (true) {
        if (progress != nullptr && progress->cancel.load()) {
            std::fclose(out);
            std::filesystem::remove(partial, ec);
            return "cancelled";
        }
        const int n = request->Body(buffer.data(), buffer.size());
        if (n < 0) {
            std::fclose(out);
            std::filesystem::remove(partial, ec);
            return "the download was interrupted";
        }
        if (n == 0) {
            break;
        }
        if (std::fwrite(buffer.data(), 1, static_cast<size_t>(n), out) != static_cast<size_t>(n)) {
            std::fclose(out);
            std::filesystem::remove(partial, ec);
            return "the SD card is full";
        }
        done += static_cast<uint64_t>(n);
        if (progress != nullptr) {
            progress->done.store(done);
        }
    }
    if (std::fclose(out) != 0) {
        std::filesystem::remove(partial, ec);
        return "could not write the file";
    }
    // Horizon's rename does not replace an existing file (a mod downloaded a second time).
    std::filesystem::remove(destination, ec);
    ec.clear();
    std::filesystem::rename(partial, destination, ec);
    if (ec) {
        std::error_code cleanupEc;
        std::filesystem::remove(partial, cleanupEc);
        return "could not finish the file";
    }
    return "";
}
#endif  // SWITCHNET_JSON_ONLY

}  // namespace SwitchNet
