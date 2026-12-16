#include "catalog.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <regex>
#include <set>
#include <unordered_set>

#include "http.h"
#include "util.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace iptv {

int Catalog::FindChannel(const std::string& id) const {
    auto it = byId.find(id);
    return it == byId.end() ? -1 : it->second;
}

int Catalog::AddChannel(Channel c) {
    if (int i = FindChannel(c.id); i >= 0) return i;
    int idx = (int)channels.size();
    byId.emplace(c.id, idx);
    channels.push_back(std::move(c));
    return idx;
}

namespace {

std::string Str(const json& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

// A few feeds use ISO 639-2/B bibliographic codes where languages.json has 639-3.
const std::string& NormalizeLanguage(const std::string& code) {
    static const std::unordered_map<std::string, std::string> kBib = {
        {"alb", "sqi"}, {"arm", "hye"}, {"baq", "eus"}, {"bur", "mya"}, {"chi", "zho"}, {"cze", "ces"},
        {"dut", "nld"}, {"fre", "fra"}, {"geo", "kat"}, {"ger", "deu"}, {"gre", "ell"}, {"ice", "isl"},
        {"mac", "mkd"}, {"mao", "mri"}, {"may", "msa"}, {"per", "fas"}, {"rum", "ron"}, {"slo", "slk"},
        {"tib", "bod"}, {"wel", "cym"},
    };
    auto it = kBib.find(code);
    return it == kBib.end() ? code : it->second;
}

std::vector<std::string> StrArray(const json& o, const char* key) {
    std::vector<std::string> out;
    auto it = o.find(key);
    if (it == o.end() || !it->is_array()) return out;
    for (auto& v : *it)
        if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

json ParseArray(const std::string& text, const char* what) {
    if (text.empty()) return json::array();
    try {
        auto j = json::parse(text);
        if (j.is_array()) return j;
    } catch (const std::exception& e) {
        Log("catalog: %s.json parse error: %s", what, e.what());
    }
    return json::array();
}

}  // namespace

Catalog BuildCatalog(const ApiJson& api) {
    Catalog cat;

    for (auto& c : ParseArray(api.countries, "countries")) {
        auto code = Str(c, "code");
        if (code.empty()) continue;
        // Flag emojis render as plain letters in GDI, so keep just the name.
        cat.countries[code] = Str(c, "name");
    }
    for (auto& c : ParseArray(api.categories, "categories")) {
        auto id = Str(c, "id");
        if (!id.empty()) cat.categories[id] = Str(c, "name");
    }

    for (auto& l : ParseArray(api.languages, "languages")) {
        auto code = Str(l, "code");
        if (!code.empty()) cat.languages[code] = Str(l, "name");
    }
    // Feed languages: "channel@feed" -> codes, and each channel's main feed.
    std::unordered_map<std::string, std::vector<std::string>> feedLangs, mainLangs;
    for (auto& f : ParseArray(api.feeds, "feeds")) {
        auto ch = Str(f, "channel"), id = Str(f, "id");
        if (ch.empty()) continue;
        auto langs = StrArray(f, "languages");
        for (auto& l : langs) l = NormalizeLanguage(l);
        if (f.value("is_main", false)) mainLangs[ch] = langs;
        if (!id.empty()) feedLangs[ch + "@" + id] = std::move(langs);
    }

    std::unordered_set<std::string> blocked;
    for (auto& b : ParseArray(api.blocklist, "blocklist")) blocked.insert(Str(b, "channel"));

    std::unordered_set<std::string> excluded;  // known ids we deliberately drop
    auto channels = ParseArray(api.channels, "channels");
    cat.channels.reserve(channels.size());
    for (auto& c : channels) {
        try {
            Channel ch;
            ch.id = Str(c, "id");
            if (ch.id.empty()) continue;
            bool nsfw = c.value("is_nsfw", false);
            bool closed = c.contains("closed") && c["closed"].is_string();
            if (nsfw || closed || blocked.count(ch.id)) {
                excluded.insert(ch.id);
                continue;
            }
            ch.name = Str(c, "name");
            ch.country = Str(c, "country");
            ch.categories = StrArray(c, "categories");
            cat.AddChannel(std::move(ch));
        } catch (...) {
        }
    }

    // Logos: prefer in-use, channel-level (feed null), then raster formats.
    std::unordered_map<std::string, int> logoScore;
    for (auto& l : ParseArray(api.logos, "logos")) {
        int idx = cat.FindChannel(Str(l, "channel"));
        auto url = Str(l, "url");
        if (idx < 0 || url.empty()) continue;
        int score = (l.value("in_use", false) ? 4 : 0) + (l.contains("feed") && l["feed"].is_null() ? 2 : 0) +
                    (Str(l, "format") == "PNG" ? 1 : 0);
        auto& best = logoScore[cat.channels[idx].id];
        if (cat.channels[idx].logo.empty() || score > best) {
            cat.channels[idx].logo = url;
            best = score;
        }
    }

    for (auto& g : ParseArray(api.guides, "guides")) {
        int idx = cat.FindChannel(Str(g, "channel"));
        if (idx < 0) continue;
        GuideRef ref{Str(g, "site"), Str(g, "site_id"), Str(g, "site_name"), Str(g, "lang"), Str(g, "feed")};
        if (ref.site.empty() || ref.siteId.empty()) continue;
        cat.channels[idx].guides.push_back(std::move(ref));
    }

    for (auto& s : ParseArray(api.streams, "streams")) {
        try {
            Stream st;
            st.url = Str(s, "url");
            if (st.url.empty()) continue;
            st.title = Str(s, "title");
            st.feed = Str(s, "feed");
            st.referrer = Str(s, "referrer");
            st.userAgent = Str(s, "user_agent");
            st.quality = Str(s, "quality");
            st.labels = StrArray(s, "labels");
            auto chId = Str(s, "channel");
            if (excluded.count(chId)) continue;
            int idx = chId.empty() ? -1 : cat.FindChannel(chId);
            if (idx < 0) {
                // Stream without a known channel: give it its own entry.
                Channel ch;
                // Orphan streams sharing a title are one channel with several streams.
                ch.id = !chId.empty() ? chId : "stream:" + (st.title.empty() ? st.url : ToLower(st.title));
                ch.name = st.title.empty() ? chId : st.title;
                idx = cat.AddChannel(std::move(ch));
            }
            st.channel = idx;
            cat.channels[idx].streams.push_back((int)cat.streams.size());
            cat.streams.push_back(std::move(st));
        } catch (...) {
        }
    }

    // Keep only channels that have something to play; rebuild index.
    Catalog out;
    out.countries = std::move(cat.countries);
    out.categories = std::move(cat.categories);
    out.languages = std::move(cat.languages);
    out.streams = std::move(cat.streams);
    for (auto& ch : cat.channels) {
        if (ch.streams.empty()) continue;
        int newIdx = (int)out.channels.size();
        std::set<std::string> langs;
        for (int s : ch.streams) {
            out.streams[s].channel = newIdx;
            // A stream speaks its feed's languages; one without a feed is the main feed.
            auto& feed = out.streams[s].feed;
            const std::vector<std::string>* found = nullptr;
            if (!feed.empty())
                if (auto it = feedLangs.find(ch.id + "@" + feed); it != feedLangs.end()) found = &it->second;
            if (!found)
                if (auto it = mainLangs.find(ch.id); it != mainLangs.end()) found = &it->second;
            if (found) langs.insert(found->begin(), found->end());
        }
        ch.languages.assign(langs.begin(), langs.end());
        out.byId.emplace(ch.id, newIdx);
        out.channels.push_back(std::move(ch));
    }
    return out;
}

int ImportM3U(Catalog& cat, const std::string& text) {
    static const std::regex attrRe(R"re(([A-Za-z0-9_-]+)="([^"]*)")re");
    int added = 0;
    std::map<std::string, std::string> attrs;
    std::string title;
    std::string referrer, userAgent;
    bool pending = false;
    std::unordered_map<std::string, std::string> langByName;  // lower-case name -> code, built on first use

    for (auto& raw : SplitLines(text)) {
        auto line = Trim(raw);
        if (line.empty()) continue;
        if (StartsWith(line, "#EXTINF")) {
            attrs.clear();
            referrer.clear();
            userAgent.clear();
            auto comma = std::string::npos;
            bool inQuote = false;  // the title is after the first comma outside quotes
            for (size_t i = 0; i < line.size(); ++i) {
                if (line[i] == '"') inQuote = !inQuote;
                if (line[i] == ',' && !inQuote) {
                    comma = i;
                    break;
                }
            }
            std::string head = comma == std::string::npos ? line : line.substr(0, comma);
            title = comma == std::string::npos ? "" : Trim(line.substr(comma + 1));
            for (std::sregex_iterator it(head.begin(), head.end(), attrRe), end; it != end; ++it)
                attrs[ToLower((*it)[1].str())] = (*it)[2].str();
            pending = true;
        } else if (StartsWith(line, "#EXTVLCOPT:")) {
            auto opt = line.substr(11);
            if (StartsWith(opt, "http-referrer=")) referrer = opt.substr(14);
            if (StartsWith(opt, "http-user-agent=")) userAgent = opt.substr(16);
        } else if (line[0] != '#') {
            Stream st;
            st.url = line;
            st.title = title.empty() ? line : title;
            st.referrer = referrer;
            st.userAgent = userAgent;
            std::string id = attrs.count("tvg-id") && !attrs["tvg-id"].empty() ? attrs["tvg-id"] : "";
            std::string name = attrs.count("tvg-name") && !attrs["tvg-name"].empty() ? attrs["tvg-name"] : st.title;
            // iptv-org playlists use "CNN.us@HD" as tvg-id; the channel id is before '@'.
            std::string baseId = id.substr(0, id.find('@'));
            if (!id.empty() && id != baseId) st.feed = id.substr(baseId.size() + 1);
            int idx = baseId.empty() ? -1 : cat.FindChannel(baseId);
            if (idx < 0) {
                Channel ch;
                ch.id = baseId.empty() ? "m3u:" + name : baseId;
                ch.name = name;
                ch.imported = true;
                if (attrs.count("tvg-logo")) ch.logo = attrs["tvg-logo"];
                if (attrs.count("group-title") && !attrs["group-title"].empty())
                    ch.categories.push_back(ToLower(attrs["group-title"]));
                if (auto dot = baseId.rfind('.'); dot != std::string::npos) ch.country = ToUpper(baseId.substr(dot + 1));
                if (attrs.count("tvg-language")) {
                    if (langByName.empty())
                        for (auto& [code, lname] : cat.languages) langByName.emplace(ToLower(lname), code);
                    std::set<std::string> langs;
                    std::string part;
                    for (char c : attrs["tvg-language"] + ";") {
                        if (c != ';' && c != ',') { part += c; continue; }
                        auto lname = Trim(part);
                        part.clear();
                        if (lname.empty()) continue;
                        auto it = langByName.find(ToLower(lname));
                        if (it != langByName.end()) langs.insert(it->second);
                        else {
                            langs.insert(lname);
                            cat.languages.emplace(lname, lname);
                        }
                    }
                    ch.languages.assign(langs.begin(), langs.end());
                }
                idx = cat.AddChannel(std::move(ch));
            }
            bool dup = false;
            for (int s : cat.channels[idx].streams) dup |= cat.streams[s].url == st.url;
            if (!dup) {
                st.channel = idx;
                cat.channels[idx].streams.push_back((int)cat.streams.size());
                cat.streams.push_back(std::move(st));
                ++added;
            }
            pending = false;
            title.clear();
        }
    }
    (void)pending;
    return added;
}

Catalog LoadCatalog(bool forceRefresh, bool& fromCache, std::string& error,
                    const std::function<void(const std::string&)>& progress, const std::atomic<bool>* cancel) {
    fromCache = false;
    auto dir = DataDir() / L"api";
    std::error_code ec;
    fs::create_directories(dir, ec);

    ApiJson api;
    std::pair<const char*, std::string*> files[] = {
        {"channels", &api.channels}, {"streams", &api.streams},
        {"logos", &api.logos},       {"guides", &api.guides},         {"categories", &api.categories},
        {"countries", &api.countries}, {"blocklist", &api.blocklist}, {"feeds", &api.feeds},
        {"languages", &api.languages},
    };
    const int64_t maxAge = 12 * 3600;
    for (auto& [name, target] : files) {
        if (cancel && *cancel) break;
        auto path = dir / (std::string(name) + ".json");
        bool fresh = false;
        if (!forceRefresh && fs::exists(path, ec)) {
            auto age = std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() -
                                                                        fs::last_write_time(path, ec))
                           .count();
            fresh = age >= 0 && age < maxAge;
        }
        if (!fresh) {
            if (progress) progress(std::string("Downloading ") + name + ".json");
            HttpRequest rq;
            rq.url = std::string(kApiBase) + name + ".json";
            rq.timeoutMs = 30000;
            rq.cancel = cancel;
            auto tmp = path;
            tmp += L".part";
            rq.toFile = tmp;
            auto res = HttpGet(rq);
            if (res.ok()) {
                fs::rename(tmp, path, ec);
            } else {
                fs::remove(tmp, ec);
                Log("catalog: %s download failed: %d %s", name, res.status, res.error.c_str());
                if (fs::exists(path, ec)) {
                    fromCache = true;
                } else {
                    error = std::string("Could not download ") + name + ".json (" +
                            (res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error) + ")";
                }
            }
        }
        ReadFileBytes(path, *target);
    }
    if (progress) progress("Building channel list");
    return BuildCatalog(api);
}

}  // namespace iptv
