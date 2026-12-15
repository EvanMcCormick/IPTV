#pragma once
#include <atomic>
#include <filesystem>
#include <string>

namespace iptv {

struct HttpRequest {
    std::string url;
    std::string userAgent;   // empty = default
    std::string referrer;    // empty = none
    int timeoutMs = 6000;    // per phase (resolve/connect/send/receive) and overall body read
    size_t maxBytes = 0;     // 0 = unlimited; stop reading after this many body bytes
    const std::atomic<bool>* cancel = nullptr;
    std::filesystem::path toFile;  // non-empty: stream body to this file instead of memory
};

struct HttpResponse {
    int status = 0;          // 0 = transport failure (see error)
    std::string body;
    std::string error;       // "timeout", "dns", "connect", "tls", "cancelled", ...
    std::string contentType;
    std::string finalUrl;    // after redirects
    int latencyMs = 0;       // time to response headers
    bool ok() const { return status >= 200 && status < 300; }
};

// Synchronous, thread-safe (one shared WinHTTP session). Follows redirects,
// accepts gzip/deflate content-encoding.
HttpResponse HttpGet(const HttpRequest& req);

constexpr const char* kDefaultUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) IPTVViewer/1.0 (libVLC)";

}  // namespace iptv
