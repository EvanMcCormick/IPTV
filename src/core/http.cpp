#include "http.h"

#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <condition_variable>
#include <fstream>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

#include "util.h"

namespace iptv {
namespace {

struct HandleCloser {
    void operator()(HINTERNET h) const {
        if (h) WinHttpCloseHandle(h);
    }
};
using Handle = std::unique_ptr<void, HandleCloser>;

HINTERNET Session() {
    static HINTERNET session = [] {
        HINTERNET s = WinHttpOpen(Widen(kDefaultUserAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s)  // pre-8.1 fallback
            s = WinHttpOpen(Widen(kDefaultUserAgent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (s) {
            DWORD v = WINHTTP_DECOMPRESSION_FLAG_ALL;
            WinHttpSetOption(s, WINHTTP_OPTION_DECOMPRESSION, &v, sizeof v);
            v = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
            WinHttpSetOption(s, WINHTTP_OPTION_REDIRECT_POLICY, &v, sizeof v);
            v = 512;
            WinHttpSetOption(s, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &v, sizeof v);
        }
        return s;
    }();
    return session;
}

// Synchronous WinHTTP timeouts are not reliable (the header wait can overrun them), so a
// single watchdog thread closes request handles at a hard deadline or on cancellation.
// Closing a handle makes the blocked WinHttp* call on the owning thread fail promptly.
struct Watch {
    HINTERNET handle;
    std::atomic<int64_t> deadlineMs;  // steady-clock ms
    const std::atomic<bool>* cancel;
    bool fired = false;
};

class Watchdog {
public:
    static Watchdog& Get() {
        static Watchdog* w = new Watchdog;  // intentionally leaked: lives for the process
        return *w;
    }
    static int64_t NowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void Add(Watch* w) {
        std::lock_guard lk(m_);
        list_.push_back(w);
    }
    // Returns true if the watchdog already closed the handle.
    bool Remove(Watch* w) {
        std::lock_guard lk(m_);
        list_.remove(w);
        return w->fired;
    }

private:
    Watchdog() {
        std::thread([this] {
            for (;;) {
                Sleep(50);
                std::lock_guard lk(m_);
                int64_t now = NowMs();
                for (auto it = list_.begin(); it != list_.end();) {
                    Watch* w = *it;
                    if (now >= w->deadlineMs || (w->cancel && w->cancel->load())) {
                        w->fired = true;
                        WinHttpCloseHandle(w->handle);
                        it = list_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
        }).detach();
    }
    std::mutex m_;
    std::list<Watch*> list_;
};

std::string ErrorName(DWORD e) {
    switch (e) {
        case ERROR_WINHTTP_TIMEOUT: return "timeout";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "dns";
        case ERROR_WINHTTP_CANNOT_CONNECT:
        case ERROR_WINHTTP_CONNECTION_ERROR: return "connect";
        case ERROR_WINHTTP_SECURE_FAILURE:
        case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
        case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
        case ERROR_WINHTTP_SECURE_INVALID_CA:
        case ERROR_WINHTTP_SECURE_CERT_REV_FAILED:
        case ERROR_WINHTTP_SECURE_INVALID_CERT: return "tls";
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME:
        case ERROR_WINHTTP_INVALID_URL: return "bad url";
        case ERROR_WINHTTP_REDIRECT_FAILED: return "redirect";
        case ERROR_WINHTTP_OPERATION_CANCELLED: return "cancelled";
        default: return "winhttp " + std::to_string(e);
    }
}

}  // namespace

HttpResponse HttpGet(const HttpRequest& req) {
    HttpResponse res;
    auto t0 = std::chrono::steady_clock::now();
    auto elapsedMs = [&] {
        return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    };
    auto fail = [&](std::string e) {
        res.status = 0;
        res.error = std::move(e);
        return res;
    };
    auto cancelled = [&] { return req.cancel && req.cancel->load(std::memory_order_relaxed); };
    if (cancelled()) return fail("cancelled");

    HINTERNET session = Session();
    if (!session) return fail("winhttp init");

    std::wstring wurl = Widen(req.url);
    URL_COMPONENTS uc{sizeof uc};
    wchar_t host[256]{}, path[8192]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = (DWORD)std::size(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = (DWORD)std::size(path);
    uc.dwSchemeLength = 1;
    uc.dwExtraInfoLength = 1;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return fail("bad url");
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) return fail("bad url");
    std::wstring object(path, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength) object.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (object.empty()) object = L"/";

    Handle conn(WinHttpConnect(session, host, uc.nPort, 0));
    if (!conn) return fail(ErrorName(GetLastError()));
    HINTERNET rq = WinHttpOpenRequest(conn.get(), L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!rq) return fail(ErrorName(GetLastError()));
    int t = req.timeoutMs;
    WinHttpSetTimeouts(rq, t, t, t, t);
    DWORD rrt = (DWORD)t;
    WinHttpSetOption(rq, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &rrt, sizeof rrt);

    Watch watch{rq, Watchdog::NowMs() + t + 250, req.cancel};
    Watchdog::Get().Add(&watch);
    struct Releaser {
        Watch& w;
        ~Releaser() {
            if (!Watchdog::Get().Remove(&w)) WinHttpCloseHandle(w.handle);
        }
    } releaser{watch};
    auto transportError = [&](DWORD e) {
        if (watch.fired) return fail(cancelled() ? "cancelled" : "timeout");
        return fail(ErrorName(e));
    };

    std::wstring headers = L"Accept: */*\r\n";
    headers += L"User-Agent: " + Widen(req.userAgent.empty() ? kDefaultUserAgent : req.userAgent) + L"\r\n";
    if (!req.referrer.empty()) headers += L"Referer: " + Widen(req.referrer) + L"\r\n";

    if (!WinHttpSendRequest(rq, headers.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(rq, nullptr))
        return transportError(GetLastError());
    res.latencyMs = elapsedMs();

    DWORD status = 0, sz = sizeof status;
    WinHttpQueryHeaders(rq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &sz, WINHTTP_NO_HEADER_INDEX);
    wchar_t ctype[256]{};
    sz = sizeof ctype;
    if (WinHttpQueryHeaders(rq, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX, ctype, &sz,
                            WINHTTP_NO_HEADER_INDEX))
        res.contentType = Narrow(ctype);
    {
        DWORD len = 0;
        WinHttpQueryOption(rq, WINHTTP_OPTION_URL, nullptr, &len);
        if (len) {
            std::wstring u(len / sizeof(wchar_t), L'\0');
            if (WinHttpQueryOption(rq, WINHTTP_OPTION_URL, u.data(), &len)) {
                u.resize(wcsnlen(u.c_str(), u.size()));
                res.finalUrl = Narrow(u);
            }
        }
        if (res.finalUrl.empty()) res.finalUrl = req.url;
    }

    std::ofstream file;
    if (!req.toFile.empty()) {
        file.open(req.toFile, std::ios::binary | std::ios::trunc);
        if (!file) return fail("cannot write " + req.toFile.string());
    }

    // Body deadline: generous for file downloads, tight for probes (live streams never end).
    watch.deadlineMs = Watchdog::NowMs() + (req.toFile.empty() ? (int64_t)t * 2 : 10LL * 60 * 1000);
    size_t total = 0;
    char buf[64 * 1024];
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(rq, buf, sizeof buf, &got)) {
            if (cancelled()) return fail("cancelled");
            if (total > 0 && req.maxBytes) break;  // trickling live stream: keep what we have
            return transportError(GetLastError());
        }
        if (got == 0) break;
        total += got;
        if (file.is_open())
            file.write(buf, got);
        else
            res.body.append(buf, got);
        if (req.maxBytes && total >= req.maxBytes) break;
    }
    if (file.is_open() && !file) return fail("write error");
    res.status = (int)status;
    return res;
}

}  // namespace iptv
