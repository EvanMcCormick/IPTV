#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "catalog.h"
#include "http.h"

namespace iptv {

enum class StreamStatus { Unscanned = 0, Online, Offline, Unknown };

struct ScanRecord {
    StreamStatus status = StreamStatus::Unscanned;
    int latencyMs = 0;
    int64_t checkedAt = 0;  // unix seconds
    std::string reason;     // "HTTP 403", "timeout", "segment 404", "html page", ...
};

constexpr int64_t kStaleAfterSec = 24 * 3600;

// What the body of a probe response looks like.
enum class BodyKind { Empty, Html, HlsMaster, HlsMedia, MpegTs, Binary, OtherText };
BodyKind ClassifyBody(const std::string& body, const std::string& contentType);

// First variant URI of an HLS master playlist / first segment of a media playlist (relative, as written).
std::string FirstHlsUri(const std::string& playlist, bool master);

using Fetcher = std::function<HttpResponse(const std::string& url)>;

// Probe one stream. `fetch` performs a size-limited GET honoring the stream's headers.
ScanRecord ProbeStream(const Stream& s, const Fetcher& fetch);

// Thread-safe URL -> record store persisted to DataDir()/scan.json.
class ScanStore {
public:
    void Load();
    void Save() const;
    ScanRecord Get(const std::string& url) const;
    void Put(const std::string& url, const ScanRecord& r);
    bool Empty() const;
    // Saves only if something was Put since the last save; returns whether it saved.
    bool SaveIfDirty();

private:
    mutable std::mutex m_;
    mutable bool dirty_ = false;  // guarded by m_
    std::unordered_map<std::string, ScanRecord> map_;
};

// Worker pool scanning a list of streams.
class Scanner {
public:
    using OnResult = std::function<void(int streamIndex, const ScanRecord&)>;
    using OnDone = std::function<void(bool cancelled)>;

    ~Scanner();
    // `streams` must outlive the scan (catalog is kept alive by the caller).
    void Start(const std::vector<Stream>* streams, std::vector<int> indices, int concurrency, int timeoutMs,
               OnResult onResult, OnDone onDone);
    void Cancel();
    void Join();
    bool Running() const { return running_; }
    int Done() const { return done_; }
    int Total() const { return total_; }

private:
    std::vector<std::thread> workers_;
    std::thread finisher_;
    std::atomic<bool> cancel_{false}, running_{false};
    std::atomic<int> next_{0}, done_{0}, total_{0};
    std::vector<int> indices_;
};

}  // namespace iptv
