#pragma once
#include <set>
#include <string>
#include <vector>

namespace iptv {

struct Settings {
    std::set<std::string> favorites;          // channel ids
    std::vector<std::string> xmltvSources;    // extra guide URLs/files
    std::vector<std::string> m3uImports;      // imported playlist paths/URLs
    bool hideOffline = true;
    int scanConcurrency = 32;
    int scanTimeoutMs = 6000;
    int grabDays = 2;
    int grabEveryHours = 12;                  // 0 = never automatically
    int grabMaxChannels = 300;
    int volume = 80;
    int bufferMs = 1500;                      // libVLC network caching per stream
    std::string lastChannel;
    std::string country, category, language; // last filter ("" = all)
    bool onlineOnly = false;
    bool favoritesOnly = false;

    void Load();
    void Save() const;
};

}  // namespace iptv
