#include "settings.h"

#include <nlohmann/json.hpp>

#include "util.h"

using json = nlohmann::json;

namespace iptv {

void Settings::Load() {
    std::string text;
    if (!ReadFileBytes(DataDir() / L"settings.json", text)) return;
    try {
        auto j = json::parse(text);
        favorites = j.value("favorites", favorites);
        xmltvSources = j.value("xmltvSources", xmltvSources);
        m3uImports = j.value("m3uImports", m3uImports);
        hideOffline = j.value("hideOffline", hideOffline);
        scanConcurrency = std::clamp(j.value("scanConcurrency", scanConcurrency), 1, 128);
        scanTimeoutMs = std::clamp(j.value("scanTimeoutMs", scanTimeoutMs), 1000, 60000);
        grabDays = std::clamp(j.value("grabDays", grabDays), 1, 7);
        grabEveryHours = std::clamp(j.value("grabEveryHours", grabEveryHours), 0, 168);
        grabMaxChannels = std::clamp(j.value("grabMaxChannels", grabMaxChannels), 1, 5000);
        volume = std::clamp(j.value("volume", volume), 0, 150);
        lastChannel = j.value("lastChannel", lastChannel);
        bufferMs = std::clamp(j.value("bufferMs", bufferMs), 100, 60000);
        country = j.value("country", country);
        category = j.value("category", category);
        language = j.value("language", language);
        onlineOnly = j.value("onlineOnly", onlineOnly);
        favoritesOnly = j.value("favoritesOnly", favoritesOnly);
    } catch (const std::exception& e) {
        Log("settings.json unreadable: %s", e.what());
    }
}

void Settings::Save() const {
    json j{{"favorites", favorites},         {"xmltvSources", xmltvSources},
           {"m3uImports", m3uImports},       {"hideOffline", hideOffline},
           {"scanConcurrency", scanConcurrency}, {"scanTimeoutMs", scanTimeoutMs},
           {"grabDays", grabDays},           {"grabEveryHours", grabEveryHours},
           {"grabMaxChannels", grabMaxChannels}, {"volume", volume},
           {"bufferMs", bufferMs},           {"lastChannel", lastChannel},
           {"country", country},             {"category", category},
           {"language", language},           {"onlineOnly", onlineOnly},
           {"favoritesOnly", favoritesOnly}};
    WriteFileAtomic(DataDir() / L"settings.json", j.dump(2));
}

}  // namespace iptv
