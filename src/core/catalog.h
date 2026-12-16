#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace iptv {

struct Stream {
    std::string url;
    std::string title;
    std::string feed;
    std::string referrer;
    std::string userAgent;
    std::string quality;
    std::vector<std::string> labels;  // "Geo-blocked", "Not 24/7"
    int channel = -1;                 // index into Catalog::channels
};

struct GuideRef {  // one row of guides.json
    std::string site, siteId, siteName, lang, feed;
};

struct Channel {
    std::string id;       // iptv-org id ("CNN.us") or tvg-id / synthetic id for imports
    std::string name;
    std::string country;  // ISO alpha-2
    std::vector<std::string> categories;
    std::string logo;
    std::vector<int> streams;      // indices into Catalog::streams
    std::vector<GuideRef> guides;  // grabber sources
    std::vector<std::string> languages;  // sorted ISO 639-3 codes spoken on its streams' feeds
    bool imported = false;         // came from a user M3U
};

struct Catalog {
    std::vector<Channel> channels;
    std::vector<Stream> streams;
    std::map<std::string, std::string> countries;   // code -> "🇺🇸 United States"
    std::map<std::string, std::string> categories;  // id -> name
    std::map<std::string, std::string> languages;   // code -> name
    std::unordered_map<std::string, int> byId;      // channel id -> index

    int FindChannel(const std::string& id) const;
    int AddChannel(Channel c);  // returns index; merges into existing id if present
};

// Raw JSON texts of the iptv-org API endpoints (any may be empty).
struct ApiJson {
    std::string channels, streams, logos, guides, categories, countries, blocklist, feeds, languages;
};

// Build a catalog from iptv-org API JSON. Drops NSFW, closed and blocklisted channels.
// Bad entries are skipped, never fatal. Throws only if channels+streams are both unusable.
Catalog BuildCatalog(const ApiJson& api);

// Parse an M3U/M3U8 playlist into the catalog (channels keyed by tvg-id, else name).
// Returns number of streams added.
int ImportM3U(Catalog& cat, const std::string& text);

// Fetch (with on-disk cache in DataDir()/api) and build. `fromCache` is set when the
// network failed and stale cache was used. `progress` gets human-readable steps.
Catalog LoadCatalog(bool forceRefresh, bool& fromCache, std::string& error,
                    const std::function<void(const std::string&)>& progress,
                    const std::atomic<bool>* cancel);

constexpr const char* kApiBase = "https://iptv-org.github.io/api/";

}  // namespace iptv
