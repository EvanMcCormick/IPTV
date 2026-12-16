#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "catalog.h"

namespace iptv {

struct Programme {
    int64_t start = 0, stop = 0;  // unix seconds, UTC
    std::string title, subtitle, desc, category;
};

// Parse an XMLTV time "YYYYMMDDhhmmss[ ±hhmm]" to unix UTC. Returns 0 on failure.
int64_t ParseXmltvTime(const std::string& s);

// Decompress a gzip buffer. Returns false if not gzip / corrupt.
bool Gunzip(const std::string& in, std::string& out);

class EpgStore {
public:
    // Parse XMLTV text (plain or gzip). Programmes ending before `dropBefore` are skipped.
    // Returns number of programmes added, or -1 on parse failure.
    int AddXmltv(const std::string& data, int64_t dropBefore);

    // Programmes for a channel id (exact, then base id without "@feed"), sorted by start.
    const std::vector<Programme>* Find(const std::string& channelId) const;
    // Current and next programme at `now`.
    bool NowNext(const std::string& channelId, int64_t now, const Programme** cur, const Programme** next) const;

    void Finalize();  // sort + dedupe; call after all AddXmltv
    size_t ChannelCount() const { return byChannel_.size(); }
    size_t ProgrammeCount() const;

private:
    std::unordered_map<std::string, std::vector<Programme>> byChannel_;
};

// Load guide.xml from the grabber plus every extra source (URL or file path).
EpgStore LoadEpg(const std::vector<std::string>& extraSources, std::string& log, const std::atomic<bool>* cancel);

std::filesystem::path GrabbedGuidePath();  // DataDir()/guide.xml

// ---- Grabber ---------------------------------------------------------------

// Build an iptv-org/epg custom channels.xml for the given channel indices: one site per
// channel, preferring the sites covering the most requested channels. Returns XML; `count`
// receives the number of channels that had a guide source.
std::string BuildGrabberChannels(const Catalog& cat, const std::vector<int>& channels, int& count);

// Condenses grabber console output for display. Node prints each failed request as a
// multi-hundred-line error dump; this keeps the grabber's own status lines, reports the
// first error of each kind per site as one line, and counts repeats for Finish().
class GrabLogFilter {
public:
    std::vector<std::string> Feed(std::string_view rawLine);
    std::vector<std::string> Finish();

private:
    void CloseError(std::vector<std::string>& out);

    bool inError_ = false;
    std::string message_, site_, host_, statusText_;
    int status_ = 0;
    struct Seen {
        std::string key, label;
        int count;
    };
    std::vector<Seen> seen_;  // first-seen order
};

// Runs the bundled grabber (<exe>\epg\node.exe + <exe>\epg\grabber) as a hidden child.
class Grabber {
public:
    using OnLine = std::function<void(const std::string&)>;
    using OnExit = std::function<void(int exitCode)>;

    ~Grabber();
    static bool Available(std::string* why = nullptr);
    bool Start(const std::string& channelsXml, int days, OnLine onLine, OnExit onExit, std::string& error);
    void Cancel();
    bool Running() const { return running_; }

private:
    void* process_ = nullptr;
    void* job_ = nullptr;
    std::mutex jobMutex_;
    std::thread reader_;
    std::atomic<bool> running_{false};
};

}  // namespace iptv
