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

constexpr int kTimeoutSeconds = 15;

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

}  // namespace

Response HttpsGet(const char* host, const std::string& path, const std::filesystem::path& caBundle, size_t maxBytes) {
    Response res;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt roots;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&roots);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&config);
    int fd = -1;
    auto cleanup = [&] {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&config);
        mbedtls_x509_crt_free(&roots);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
        if (fd >= 0) {
            ::close(fd);
        }
    };
    auto fail = [&](const char* what) {
        res.error = what;
        cleanup();
        return res;
    };

    static const char tag[] = "driftdroid_launcher_net";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, reinterpret_cast<const unsigned char*>(tag),
                              sizeof(tag) - 1) != 0) {
        return fail("tls setup");
    }
    if (mbedtls_x509_crt_parse_file(&roots, caBundle.string().c_str()) < 0) {
        return fail("certificates missing");
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    if (::getaddrinfo(host, "443", &hints, &list) != 0 || list == nullptr) {
        return fail("no network");
    }
    for (const addrinfo* a = list; a != nullptr && fd < 0; a = a->ai_next) {
        const int s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s < 0) {
            continue;
        }
        timeval timeout{};
        timeout.tv_sec = kTimeoutSeconds;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        if (::connect(s, a->ai_addr, a->ai_addrlen) == 0) {
            fd = s;
        } else {
            ::close(s);
        }
    }
    ::freeaddrinfo(list);
    if (fd < 0) {
        return fail("could not connect");
    }

    if (mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return fail("tls setup");
    }
    mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&config, &roots, nullptr);
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &drbg);
    if (mbedtls_ssl_setup(&ssl, &config) != 0 || mbedtls_ssl_set_hostname(&ssl, host) != 0) {
        return fail("tls setup");
    }
    mbedtls_ssl_set_bio(&ssl, &fd, BioSend, BioRecv, nullptr);
    int rc = 0;
    while ((rc = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            return fail("secure connection failed");
        }
    }

    char request[1024];
    const int requestSize = std::snprintf(request, sizeof(request),
                                          "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: DriftDroid\r\n"
                                          "Accept: application/json\r\nAccept-Encoding: identity\r\n"
                                          "Connection: close\r\n\r\n",
                                          path.c_str(), host);
    for (int sent = 0; sent < requestSize;) {
        rc = mbedtls_ssl_write(&ssl, reinterpret_cast<const unsigned char*>(request) + sent, static_cast<size_t>(requestSize - sent));
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (rc <= 0) {
            return fail("request failed");
        }
        sent += rc;
    }

    std::string raw;
    std::vector<unsigned char> buffer(8192);
    while (raw.size() < maxBytes + 16384) {
        rc = mbedtls_ssl_read(&ssl, buffer.data(), buffer.size());
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (rc <= 0) {
            break;  // closed (Connection: close) or timed out
        }
        raw.append(reinterpret_cast<const char*>(buffer.data()), static_cast<size_t>(rc));
    }
    cleanup();

    const size_t headEnd = raw.find("\r\n\r\n");
    if (headEnd == std::string::npos || raw.compare(0, 5, "HTTP/") != 0) {
        res.error = "no answer";
        return res;
    }
    const std::string head = Lower(raw.substr(0, headEnd));
    const size_t space = head.find(' ');
    res.status = space == std::string::npos ? 0 : std::atoi(head.c_str() + space + 1);
    std::string body = raw.substr(headEnd + 4);
    if (head.find("transfer-encoding: chunked") != std::string::npos) {
        std::string out;
        size_t pos = 0;
        while (pos < body.size()) {
            const size_t eol = body.find("\r\n", pos);
            if (eol == std::string::npos) {
                break;
            }
            const unsigned long size = std::strtoul(body.c_str() + pos, nullptr, 16);
            pos = eol + 2;
            if (size == 0 || pos + size > body.size()) {
                if (size != 0) {
                    out.append(body, pos, std::string::npos);  // truncated: keep what arrived
                }
                break;
            }
            out.append(body, pos, size);
            pos += size + 2;
        }
        body = std::move(out);
    }
    if (body.size() > maxBytes) {
        res.error = "answer too big";
        return res;
    }
    res.body = std::move(body);
    return res;
}
#endif  // SWITCHNET_JSON_ONLY

}  // namespace SwitchNet
