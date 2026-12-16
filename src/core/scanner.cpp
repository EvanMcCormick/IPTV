#include "scanner.h"

#include <nlohmann/json.hpp>

#include "util.h"

using json = nlohmann::json;

namespace iptv {

BodyKind ClassifyBody(const std::string& body, const std::string& contentType) {
    if (body.empty()) return BodyKind::Empty;

    size_t start = 0;
    if (StartsWith(body, "\xEF\xBB\xBF")) start = 3;
    while (start < body.size() && std::isspace((unsigned char)body[start])) ++start;
    std::string_view text(body.data() + start, body.size() - start);
    if (text.empty()) return BodyKind::Empty;

    if (StartsWith(text, "#EXTM3U")) {
        if (text.find("#EXT-X-STREAM-INF") != std::string_view::npos) return BodyKind::HlsMaster;
        return BodyKind::HlsMedia;
    }
    // MPEG-TS: 0x47 sync byte repeating every 188 bytes (allow a short junk prefix).
    for (size_t off = 0; off < 188 && off + 188 < body.size(); ++off) {
        if ((unsigned char)body[off] != 0x47) continue;
        int hits = 0, possible = 0;
        for (size_t p = off; p < body.size() && possible < 4; p += 188, ++possible)
            if ((unsigned char)body[p] == 0x47) ++hits;
        if (hits == possible && hits >= 2) return BodyKind::MpegTs;
    }
    std::string_view head = text.substr(0, 1024);
    if (IContains(head, "<MPD")) return BodyKind::Binary;  // DASH manifest: playable by VLC
    if (text[0] == '<' || IContains(head, "<html") || IContains(contentType, "text/html")) return BodyKind::Html;

    size_t sample = std::min<size_t>(text.size(), 512), printable = 0;
    for (size_t i = 0; i < sample; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c >= 0x20 || c == '\n' || c == '\r' || c == '\t') ++printable;
    }
    return printable * 100 / sample >= 95 ? BodyKind::OtherText : BodyKind::Binary;
}

std::string FirstHlsUri(const std::string& playlist, bool master) {
    bool expectVariant = false;
    for (auto& raw : SplitLines(playlist)) {
        auto line = Trim(raw);
        if (line.empty()) continue;
        if (master) {
            if (StartsWith(line, "#EXT-X-STREAM-INF")) expectVariant = true;
            else if (expectVariant && line[0] != '#') return line;
        } else if (line[0] != '#') {
            return line;
        }
    }
    return {};
}

static ScanRecord Result(StreamStatus s, std::string reason, int latency) {
    ScanRecord r;
    r.status = s;
    r.reason = std::move(reason);
    r.latencyMs = latency;
    r.checkedAt = NowUnix();
    return r;
}

static std::string FailReason(const HttpResponse& r, const char* prefix) {
    std::string p = prefix;
    if (!p.empty()) p += ' ';
    return p + (r.status == 0 ? r.error : "HTTP " + std::to_string(r.status));
}

ScanRecord ProbeStream(const Stream& s, const Fetcher& fetch) {
    auto lower = ToLower(s.url.substr(0, 8));
    if (!StartsWith(lower, "http://") && !StartsWith(lower, "https://")) {
        auto scheme = s.url.substr(0, s.url.find(':'));
        return Result(StreamStatus::Unknown, "not HTTP (" + scheme + ")", 0);
    }

    auto r = fetch(s.url);
    int latency = r.latencyMs;
    if (!r.ok()) return Result(StreamStatus::Offline, FailReason(r, ""), latency);

    std::string base = r.finalUrl.empty() ? s.url : r.finalUrl;
    auto kind = ClassifyBody(r.body, r.contentType);

    for (int depth = 0; depth < 3; ++depth) {
        switch (kind) {
            case BodyKind::Empty: return Result(StreamStatus::Offline, "empty response", latency);
            case BodyKind::Html: return Result(StreamStatus::Offline, "html page", latency);
            case BodyKind::MpegTs:
            case BodyKind::Binary: return Result(StreamStatus::Online, "", latency);
            case BodyKind::OtherText: return Result(StreamStatus::Unknown, "unrecognized response", latency);
            case BodyKind::HlsMaster: {
                auto uri = FirstHlsUri(r.body, true);
                if (uri.empty()) return Result(StreamStatus::Offline, "empty master playlist", latency);
                r = fetch(ResolveUrl(base, uri));
                if (!r.ok()) return Result(StreamStatus::Offline, FailReason(r, "variant"), latency);
                base = r.finalUrl.empty() ? ResolveUrl(base, uri) : r.finalUrl;
                kind = ClassifyBody(r.body, r.contentType);
                continue;
            }
            case BodyKind::HlsMedia: {
                auto uri = FirstHlsUri(r.body, false);
                if (uri.empty()) return Result(StreamStatus::Offline, "no segments", latency);
                auto seg = fetch(ResolveUrl(base, uri));
                if (!seg.ok()) return Result(StreamStatus::Offline, FailReason(seg, "segment"), latency);
                auto segKind = ClassifyBody(seg.body, seg.contentType);
                if (segKind == BodyKind::Empty) return Result(StreamStatus::Offline, "segment empty", latency);
                if (segKind == BodyKind::Html) return Result(StreamStatus::Offline, "segment html page", latency);
                return Result(StreamStatus::Online, "", latency);
            }
        }
    }
    return Result(StreamStatus::Unknown, "playlist nesting too deep", latency);
}

// ---------------------------------------------------------------------------

void ScanStore::Load() {
    std::string text;
    if (!ReadFileBytes(DataDir() / L"scan.json", text)) return;
    try {
        auto j = json::parse(text);
        std::lock_guard lk(m_);
        for (auto& [url, v] : j.items()) {
            ScanRecord r;
            r.status = (StreamStatus)v.value("s", 0);
            r.latencyMs = v.value("l", 0);
            r.checkedAt = v.value("t", (int64_t)0);
            r.reason = v.value("r", std::string());
            map_[url] = r;
        }
    } catch (const std::exception& e) {
        Log("scan.json unreadable: %s", e.what());
    }
}

void ScanStore::Save() const {
    json j = json::object();
    {
        std::lock_guard lk(m_);
        dirty_ = false;
        for (auto& [url, r] : map_) {
            json v{{"s", (int)r.status}, {"l", r.latencyMs}, {"t", r.checkedAt}};
            if (!r.reason.empty()) v["r"] = r.reason;
            j[url] = std::move(v);
        }
    }
    WriteFileAtomic(DataDir() / L"scan.json", j.dump());
}

ScanRecord ScanStore::Get(const std::string& url) const {
    std::lock_guard lk(m_);
    auto it = map_.find(url);
    return it == map_.end() ? ScanRecord{} : it->second;
}

void ScanStore::Put(const std::string& url, const ScanRecord& r) {
    std::lock_guard lk(m_);
    map_[url] = r;
    dirty_ = true;
}

bool ScanStore::Empty() const {
    std::lock_guard lk(m_);
    return map_.empty();
}

bool ScanStore::SaveIfDirty() {
    {
        std::lock_guard lk(m_);
        if (!dirty_) return false;
    }
    Save();
    return true;
}

// ---------------------------------------------------------------------------

Scanner::~Scanner() {
    Cancel();
    Join();
}

void Scanner::Start(const std::vector<Stream>* streams, std::vector<int> indices, int concurrency, int timeoutMs,
                    OnResult onResult, OnDone onDone) {
    Cancel();
    Join();
    cancel_ = false;
    indices_ = std::move(indices);
    next_ = 0;
    done_ = 0;
    total_ = (int)indices_.size();
    running_ = true;
    int n = std::max(1, std::min(concurrency, (int)indices_.size()));

    for (int w = 0; w < n; ++w) {
        workers_.emplace_back([this, streams, timeoutMs, onResult] {
            for (;;) {
                if (cancel_) return;
                int i = next_++;
                if (i >= (int)indices_.size()) return;
                const Stream& s = (*streams)[indices_[i]];
                Fetcher fetch = [&](const std::string& url) {
                    HttpRequest rq;
                    rq.url = url;
                    rq.userAgent = s.userAgent;
                    rq.referrer = s.referrer;
                    rq.timeoutMs = timeoutMs;
                    rq.maxBytes = 64 * 1024;
                    rq.cancel = &cancel_;
                    return HttpGet(rq);
                };
                ScanRecord r = ProbeStream(s, fetch);
                if (cancel_) return;  // a cancelled probe says nothing about the stream
                ++done_;
                onResult(indices_[i], r);
            }
        });
    }
    finisher_ = std::thread([this, onDone] {
        for (auto& t : workers_) t.join();
        workers_.clear();
        running_ = false;
        onDone(cancel_.load());
    });
}

void Scanner::Cancel() { cancel_ = true; }

void Scanner::Join() {
    if (finisher_.joinable()) finisher_.join();
}

}  // namespace iptv
