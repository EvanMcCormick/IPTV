// Core tests: tiny assert harness + in-process loopback HTTP fixture server.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <thread>

#include "catalog.h"
#include "epg.h"
#include "http.h"
#include "scanner.h"
#include "settings.h"
#include "util.h"

using namespace iptv;

static int g_failed = 0, g_passed = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) ++g_passed;                                                    \
        else { ++g_failed; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)
#define CHECK_EQ(a, b)                                                                       \
    do {                                                                                     \
        auto _a = (a); auto _b = (b);                                                        \
        if (_a == _b) ++g_passed;                                                            \
        else { ++g_failed; std::printf("FAIL %s:%d  %s == %s\n", __FILE__, __LINE__, #a, #b); } \
    } while (0)

// ---------------------------------------------------------------------------
struct Route {
    int status = 200;
    std::string body;
    std::string extraHeaders;
    int delayMs = 0;
    std::string requireUa;
};

class FixtureServer {
public:
    std::map<std::string, Route> routes;
    int port = 0;

    void Start() {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
        listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(listen_, (sockaddr*)&a, sizeof a);
        int len = sizeof a;
        getsockname(listen_, (sockaddr*)&a, &len);
        port = ntohs(a.sin_port);
        ::listen(listen_, 64);
        thread_ = std::thread([this] {
            for (;;) {
                SOCKET c = accept(listen_, nullptr, nullptr);
                if (c == INVALID_SOCKET) return;
                std::thread([this, c] { Serve(c); }).detach();
            }
        });
    }
    void Stop() {
        closesocket(listen_);
        thread_.join();
    }
    std::string Url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port) + path; }

private:
    void Serve(SOCKET c) {
        std::string req;
        char buf[4096];
        while (req.find("\r\n\r\n") == std::string::npos) {
            int n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            req.append(buf, n);
        }
        auto sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
        std::string path = sp1 == std::string::npos ? "/" : req.substr(sp1 + 1, sp2 - sp1 - 1);
        Route r;
        if (auto it = routes.find(path); it != routes.end()) r = it->second;
        else { r.status = 404; r.body = "not found"; }
        if (!r.requireUa.empty() && req.find("User-Agent: " + r.requireUa) == std::string::npos) r.status = 403;
        if (r.delayMs) Sleep(r.delayMs);
        std::string resp = "HTTP/1.1 " + std::to_string(r.status) + " X\r\nContent-Length: " +
                           std::to_string(r.body.size()) + "\r\nConnection: close\r\n" + r.extraHeaders + "\r\n" + r.body;
        send(c, resp.data(), (int)resp.size(), 0);
        shutdown(c, SD_SEND);
        Sleep(20);
        closesocket(c);
    }
    SOCKET listen_ = INVALID_SOCKET;
    std::thread thread_;
};

static std::string TsBytes(int packets) {
    std::string s(188 * packets, '\0');
    for (int i = 0; i < packets; ++i) s[i * 188] = 0x47;
    return s;
}

// ---------------------------------------------------------------------------
static void TestUtil() {
    CHECK_EQ(ResolveUrl("http://a.com/x/y/m.m3u8?t=1", "seg.ts"), std::string("http://a.com/x/y/seg.ts"));
    CHECK_EQ(ResolveUrl("http://a.com/x/m.m3u8", "/abs/seg.ts"), std::string("http://a.com/abs/seg.ts"));
    CHECK_EQ(ResolveUrl("https://a.com/x/m.m3u8", "//cdn.b/s.ts"), std::string("https://cdn.b/s.ts"));
    CHECK_EQ(ResolveUrl("http://a.com/m.m3u8", "http://c.d/s.ts"), std::string("http://c.d/s.ts"));
    CHECK_EQ(ResolveUrl("http://a.com", "s.ts"), std::string("http://a.com/s.ts"));
    CHECK(IContains("Hello <HTML>", "<html"));
    CHECK_EQ(Trim("  x \r\n"), std::string("x"));
}

static void TestM3U() {
    Catalog cat;
    const char* m3u =
        "#EXTM3U x-tvg-url=\"http://e/g.xml\"\n"
        "#EXTINF:-1 tvg-id=\"CNN.us@HD\" tvg-logo=\"http://l/cnn.png\" group-title=\"News\",CNN, International (720p)\n"
        "#EXTVLCOPT:http-referrer=http://ref/\n"
        "#EXTVLCOPT:http-user-agent=UA1\n"
        "http://s/cnn.m3u8\n"
        "#EXTINF:-1 tvg-id=\"CNN.us\",CNN backup\n"
        "http://s/cnn2.m3u8\n"
        "#EXTINF:-1,No Id Channel\n"
        "\n"
        "rtmp://s/live\n"
        "#EXTINF:-1 tvg-id=\"CNN.us\",dup\n"
        "http://s/cnn2.m3u8\n";
    CHECK_EQ(ImportM3U(cat, m3u), 3);
    CHECK_EQ(cat.channels.size(), (size_t)2);
    int cnn = cat.FindChannel("CNN.us");
    CHECK(cnn >= 0);
    if (cnn >= 0) {
        auto& ch = cat.channels[cnn];
        CHECK_EQ(ch.streams.size(), (size_t)2);
        CHECK_EQ(ch.country, std::string("US"));
        CHECK_EQ(ch.logo, std::string("http://l/cnn.png"));
        auto& s = cat.streams[ch.streams[0]];
        CHECK_EQ(s.title, std::string("CNN, International (720p)"));
        CHECK_EQ(s.referrer, std::string("http://ref/"));
        CHECK_EQ(s.userAgent, std::string("UA1"));
        CHECK_EQ(s.feed, std::string("HD"));
    }
    CHECK(cat.FindChannel("m3u:No Id Channel") >= 0);

    // tvg-language names map to known language codes; unknown names are kept as-is.
    Catalog cat2;
    cat2.languages["eng"] = "English";
    ImportM3U(cat2, "#EXTINF:-1 tvg-language=\"English;Klingon\",Lang TV\nhttp://s/lang.m3u8\n");
    int lt = cat2.FindChannel("m3u:Lang TV");
    CHECK(lt >= 0);
    if (lt >= 0) CHECK(cat2.channels[lt].languages == std::vector<std::string>({"Klingon", "eng"}));
    CHECK_EQ(cat2.languages["Klingon"], std::string("Klingon"));
}

static void TestSettings() {
    Settings s;
    s.favorites = {"A.us", "B.uk"};
    s.country = "US";
    s.category = "news";
    s.language = "eng";
    s.onlineOnly = true;
    s.favoritesOnly = true;
    s.hideOffline = false;
    s.bufferMs = 5000;
    s.volume = 55;
    s.lastChannel = "A.us";
    s.Save();
    Settings t;
    t.Load();
    CHECK(t.favorites == s.favorites);
    CHECK_EQ(t.country, std::string("US"));
    CHECK_EQ(t.category, std::string("news"));
    CHECK_EQ(t.language, std::string("eng"));
    CHECK(t.onlineOnly && t.favoritesOnly && !t.hideOffline);
    CHECK_EQ(t.bufferMs, 5000);
    CHECK_EQ(t.volume, 55);
    CHECK_EQ(t.lastChannel, std::string("A.us"));
}

static void TestCatalogJoin() {
    ApiJson api;
    api.channels = R"([
      {"id":"A.us","name":"Alpha","country":"US","categories":["news"],"is_nsfw":false,"closed":null},
      {"id":"B.us","name":"Bravo","country":"US","categories":[],"is_nsfw":true},
      {"id":"C.uk","name":"Charlie","country":"UK","categories":["movies"],"is_nsfw":false,"closed":"2020-01-01"},
      {"id":"D.fr","name":"Delta","country":"FR","categories":[],"is_nsfw":false},
      {"id":"E.de","name":"Echo","country":"DE","categories":[],"is_nsfw":false},
      {"bad":1}
    ])";
    api.streams = R"([
      {"channel":"A.us","feed":null,"title":"Alpha","url":"http://a/1.m3u8","referrer":null,"user_agent":"UA","quality":"720p","labels":[]},
      {"channel":"A.us","feed":"HD","title":"Alpha HD","url":"http://a/2.m3u8","referrer":null,"user_agent":null,"quality":null,"labels":["Geo-blocked"]},
      {"channel":"B.us","title":"Bravo","url":"http://b/1.m3u8"},
      {"channel":"C.uk","title":"Charlie","url":"http://c/1.m3u8"},
      {"channel":"E.de","title":"Echo","url":"http://e/1.m3u8"},
      {"channel":null,"title":"Orphan TV","url":"http://o/1.m3u8"},
      {"channel":null,"title":"orphan tv","url":"http://o/2.m3u8"},
      {"channel":"Orphan.cz","title":"Czech One","url":"http://cz/1.m3u8"},
      {"channel":"A.us","title":"no url"}
    ])";
    api.blocklist = R"([{"channel":"E.de","reason":"dmca","ref":"x"}])";
    api.logos = R"([
      {"channel":"A.us","feed":"HD","in_use":true,"format":"PNG","url":"http://l/a-hd.png"},
      {"channel":"A.us","feed":null,"in_use":true,"format":"SVG","url":"http://l/a.svg"}
    ])";
    api.guides = R"([{"channel":"A.us","feed":null,"site":"tv.com","site_id":"1","site_name":"Alpha","lang":"en"}])";
    api.countries = R"([{"name":"United States","code":"US","languages":["eng"],"flag":"🇺🇸"}])";
    api.categories = R"([{"id":"news","name":"News"}])";
    api.feeds = R"([
      {"channel":"A.us","id":"SD","is_main":true,"languages":["eng"]},
      {"channel":"A.us","id":"HD","is_main":false,"languages":["spa","eng"]},
      {"channel":"D.fr","id":"SD","is_main":true,"languages":["fra"]},
      {"channel":"Orphan.cz","id":"SD","is_main":true,"languages":["cze"]}
    ])";
    api.languages = R"([{"code":"eng","name":"English"},{"code":"spa","name":"Spanish"},{"code":"fra","name":"French"}])";
    auto cat = BuildCatalog(api);
    if (int ai = cat.FindChannel("A.us"); ai >= 0) {
        // Stream 1 has no feed -> main feed (eng); stream 2 is the HD feed (spa, eng).
        CHECK(cat.channels[ai].languages == std::vector<std::string>({"eng", "spa"}));
    }
    CHECK_EQ(cat.languages["spa"], std::string("Spanish"));
    if (int oi = cat.FindChannel("stream:orphan tv"); oi >= 0) CHECK(cat.channels[oi].languages.empty());
    int cz = cat.FindChannel("Orphan.cz");  // unknown channel id, but its feed still names a language
    CHECK(cz >= 0);
    if (cz >= 0) CHECK(cat.channels[cz].languages == std::vector<std::string>({"ces"}));  // "cze" normalized

    CHECK_EQ(cat.channels.size(), (size_t)3);  // Alpha, Orphan TV, Orphan.cz (Delta has no streams)
    int a = cat.FindChannel("A.us");
    CHECK(a >= 0);
    if (a >= 0) {
        CHECK_EQ(cat.channels[a].streams.size(), (size_t)2);
        CHECK_EQ(cat.channels[a].logo, std::string("http://l/a.svg"));
        CHECK_EQ(cat.channels[a].guides.size(), (size_t)1);
        CHECK_EQ(cat.streams[cat.channels[a].streams[0]].userAgent, std::string("UA"));
        CHECK_EQ(cat.streams[cat.channels[a].streams[0]].channel, a);
    }
    CHECK(cat.FindChannel("B.us") < 0);
    CHECK(cat.FindChannel("C.uk") < 0);
    CHECK(cat.FindChannel("E.de") < 0);
    int orphan = cat.FindChannel("stream:orphan tv");
    CHECK(orphan >= 0);
    if (orphan >= 0) CHECK_EQ(cat.channels[orphan].streams.size(), (size_t)2);
    CHECK_EQ(cat.countries["US"], std::string("United States"));
    // Garbage input must not throw.
    ApiJson junk;
    junk.channels = "{not json";
    junk.streams = "[1,2,null]";
    CHECK_EQ(BuildCatalog(junk).channels.size(), (size_t)0);
}

static void TestXmltv() {
    CHECK_EQ(ParseXmltvTime("20261215230000 +0000"), (int64_t)1797375600);
    CHECK_EQ(ParseXmltvTime("20261216000000 +0100"), (int64_t)1797375600);
    CHECK_EQ(ParseXmltvTime("20261215180000 -0500"), (int64_t)1797375600);
    CHECK_EQ(ParseXmltvTime("202612152300"), (int64_t)1797375600);
    CHECK_EQ(ParseXmltvTime("garbage"), (int64_t)0);

    const char* xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE tv SYSTEM "xmltv.dtd">
<tv>
 <channel id="A.us@SD"><display-name>A</display-name></channel>
 <programme start="20261215230000 +0000" stop="20261215233000 +0000" channel="A.us@SD">
   <title lang="en">Show &amp; Tell</title><title lang="fr">Montrer</title>
   <sub-title>Ep 1</sub-title><desc><![CDATA[First <b>episode</b>]]></desc>
   <category>News</category><icon src="x"/><credits><actor>Z</actor></credits>
 </programme>
 <programme start="20261215233000 +0000" stop="20261216000000 +0000" channel="A.us@SD"><title>Late</title></programme>
 <programme start="20261215233000 +0000" stop="20261216000000 +0000" channel="A.us@SD"><title>Dup</title></programme>
 <programme start="20200101000000 +0000" stop="20200101010000 +0000" channel="A.us@SD"><title>Old</title></programme>
 <programme start="20261215220000 +0000" stop="20261215230000 +0000" channel="B.uk"><title>B show</title></programme>
</tv>)";
    EpgStore store;
    CHECK_EQ(store.AddXmltv(xml, 1797370000), 4);
    store.Finalize();
    auto* a = store.Find("A.us");  // resolved via the @SD alias
    CHECK(a != nullptr);
    if (a) {
        CHECK_EQ(a->size(), (size_t)2);
        CHECK_EQ((*a)[0].title, std::string("Show & Tell"));
        CHECK_EQ((*a)[0].subtitle, std::string("Ep 1"));
        CHECK_EQ((*a)[0].desc, std::string("First <b>episode</b>"));
        CHECK_EQ((*a)[0].category, std::string("News"));
    }
    const Programme *cur, *next;
    CHECK(store.NowNext("A.us@SD", 1797375600 + 60, &cur, &next));
    CHECK(cur && cur->title == "Show & Tell");
    CHECK(next && next->title == "Late");
    CHECK(store.NowNext("A.us", 1797375600 - 60, &cur, &next));
    CHECK(cur == nullptr && next && next->title == "Show & Tell");
    CHECK(store.Find("Nope.us") == nullptr);

    // gzip round trip via miniz-compatible stream: compress with a tiny stored-block gzip.
    std::string payload = "<tv><programme start=\"20261215230000 +0000\" stop=\"20261215233000 +0000\" channel=\"G\"><title>Z</title></programme></tv>";
    std::string gz("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10);
    gz += '\x01';  // final stored block
    uint16_t len = (uint16_t)payload.size(), nlen = (uint16_t)~len;
    gz += (char)(len & 0xff); gz += (char)(len >> 8); gz += (char)(nlen & 0xff); gz += (char)(nlen >> 8);
    gz += payload;
    gz += std::string(8, '\0');  // crc/size (not verified)
    EpgStore gzStore;
    CHECK_EQ(gzStore.AddXmltv(gz, 0), 1);
    CHECK_EQ(EpgStore().AddXmltv("<tv><unclosed", 0), -1);
}

static void TestGrabberChannels() {
    Catalog cat;
    Channel a; a.id = "A.us"; a.name = "A & Co";
    a.guides = {{"rare.com", "9", "A", "en", ""}, {"big.com", "1", "A Big", "en", ""}};
    Channel b; b.id = "B.us"; b.name = "B";
    b.guides = {{"big.com", "2", "B", "en", "HD"}};
    Channel c; c.id = "C.us"; c.name = "C";  // no guides
    cat.AddChannel(a); cat.AddChannel(b); cat.AddChannel(c);
    int count = 0;
    auto xml = BuildGrabberChannels(cat, {0, 1, 2}, count);
    CHECK_EQ(count, 2);
    CHECK(xml.find(R"(site="big.com" lang="en" xmltv_id="A.us" site_id="1">A Big</channel>)") != std::string::npos);
    CHECK(xml.find(R"(xmltv_id="B.us@HD" site_id="2")") != std::string::npos);
    CHECK(xml.find("rare.com") == std::string::npos);
    CHECK(xml.find("C.us") == std::string::npos);
}

static void TestGrabLogFilter() {
    GrabLogFilter f;
    std::vector<std::string> shown;
    auto feed = [&](const char* text) {
        for (auto& line : SplitLines(text))
            for (auto& s : f.Feed(line)) shown.push_back(s);
    };
    feed("\x1b[36mi\x1b[39m   [1/600] programtv.onet.pl (pl) - BBCFirst.uk - Dec 16, 2026 (23 programs)\n"
         "AxiosError: Request failed with status code 429\n"
         "at settle (D:\\x\\axios.cjs:2530:12)\n"
         "at loadProgramDetails (D:\\x\\deps\\epg\\sites\\programtv.onet.pl\\programtv.onet.pl.config.js:83:16)\n"
         "isAxiosError: true,\n"
         "code: 'ERR_BAD_REQUEST',\n"
         "headers: Object [AxiosHeaders] {\n"
         "url: 'https://programtv.onet.pl/tv/a?entry=1',\n"
         "statusMessage: 'Too Many Requests',\n"
         "status: 429\n"
         "}\n"
         "AxiosError: Request failed with status code 429\n"
         "url: 'https://programtv.onet.pl/tv/b?entry=2',\n"
         "status: 429\n"
         "}\n"
         "i   [2/600] example.com (en) - A.us - Dec 16, 2026 (5 programs)\n"
         "Error: timeout of 15000ms exceeded\n"
         "at D:\\x\\deps\\epg\\sites\\example.com\\example.com.config.js:1:1\n"
         "\xE2\x88\x9A   done in 00h 01m 27s\n");
    for (auto& s : f.Finish()) shown.push_back(s);

    std::string all;
    for (auto& s : shown) all += s + "\n";
    CHECK(all.find("isAxiosError") == std::string::npos);
    CHECK(all.find("at settle") == std::string::npos);
    CHECK(all.find("\x1b[") == std::string::npos);
    CHECK(all.find("[1/600] programtv.onet.pl") != std::string::npos);
    CHECK(all.find("[2/600] example.com") != std::string::npos);
    CHECK(all.find("done in 00h 01m 27s") != std::string::npos);
    // First 429 is reported once as it happens; the second only counts toward the summary.
    CHECK(all.find("programtv.onet.pl: HTTP 429 Too Many Requests") != std::string::npos);
    CHECK(all.find("example.com: timeout of 15000ms exceeded") != std::string::npos);
    CHECK(all.find("2\xC3\x97 programtv.onet.pl: HTTP 429") != std::string::npos);
    CHECK(all.find("true,") == std::string::npos);  // "isAxiosError: true," is not a new error
    CHECK(shown.size() <= 8);
}

static void TestScanner() {
    FixtureServer srv;
    srv.routes["/ts"] = {200, TsBytes(8)};
    srv.routes["/master.m3u8"] = {200, "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv/media.m3u8\n"};
    srv.routes["/v/media.m3u8"] = {200, "#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXTINF:6,\nseg1.ts\n"};
    srv.routes["/v/seg1.ts"] = {200, TsBytes(4)};
    srv.routes["/broken.m3u8"] = {200, "#EXTM3U\n#EXTINF:6,\nmissing.ts\n"};
    srv.routes["/html"] = {200, "<!DOCTYPE html><html>geo blocked</html>", "Content-Type: text/html\r\n"};
    srv.routes["/403"] = {403, "no"};
    srv.routes["/redirect"] = {302, "", "Location: /ts\r\n"};
    srv.routes["/empty"] = {200, ""};
    srv.routes["/slow"] = {200, TsBytes(2), "", 2500};
    srv.routes["/ua"] = {200, TsBytes(4), "", 0, "TestUA/1"};
    srv.routes["/nosegs.m3u8"] = {200, "#EXTM3U\n#EXT-X-TARGETDURATION:6\n"};
    srv.Start();

    auto probe = [&](const std::string& url, const std::string& ua = "", int timeout = 4000) {
        Stream s;
        s.url = url;
        s.userAgent = ua;
        return ProbeStream(s, [&](const std::string& u) {
            HttpRequest rq;
            rq.url = u;
            rq.userAgent = ua;
            rq.timeoutMs = timeout;
            rq.maxBytes = 64 * 1024;
            return HttpGet(rq);
        });
    };
    auto r = probe(srv.Url("/ts"));
    CHECK(r.status == StreamStatus::Online);
    r = probe(srv.Url("/master.m3u8"));
    CHECK(r.status == StreamStatus::Online);
    r = probe(srv.Url("/broken.m3u8"));
    CHECK(r.status == StreamStatus::Offline);
    CHECK_EQ(r.reason, std::string("segment HTTP 404"));
    r = probe(srv.Url("/html"));
    CHECK(r.status == StreamStatus::Offline && r.reason == "html page");
    r = probe(srv.Url("/403"));
    CHECK(r.status == StreamStatus::Offline && r.reason == "HTTP 403");
    r = probe(srv.Url("/redirect"));
    CHECK(r.status == StreamStatus::Online);
    r = probe(srv.Url("/empty"));
    CHECK(r.status == StreamStatus::Offline && r.reason == "empty response");
    r = probe(srv.Url("/slow"), "", 1000);
    CHECK(r.status == StreamStatus::Offline && r.reason == "timeout");
    r = probe(srv.Url("/ua"));
    CHECK(r.status == StreamStatus::Offline);
    r = probe(srv.Url("/ua"), "TestUA/1");
    CHECK(r.status == StreamStatus::Online);
    r = probe(srv.Url("/nosegs.m3u8"));
    CHECK(r.status == StreamStatus::Offline && r.reason == "no segments");
    r = probe("rtmp://example/live");
    CHECK(r.status == StreamStatus::Unknown);
    r = probe("http://127.0.0.1:1/closed");
    CHECK(r.status == StreamStatus::Offline);

    // Pool: results for every stream, delivered once.
    std::vector<Stream> streams;
    for (auto p : {"/ts", "/master.m3u8", "/403", "/html", "/broken.m3u8", "/redirect"}) {
        Stream s; s.url = srv.Url(p); streams.push_back(s);
    }
    std::atomic<int> online{0}, results{0};
    std::atomic<bool> done{false};
    Scanner sc;
    sc.Start(&streams, {0, 1, 2, 3, 4, 5}, 4, 4000,
             [&](int, const ScanRecord& rec) { ++results; if (rec.status == StreamStatus::Online) ++online; },
             [&](bool) { done = true; });
    sc.Join();
    CHECK(done.load());
    CHECK_EQ(results.load(), 6);
    CHECK_EQ(online.load(), 3);
    CHECK_EQ(sc.Done(), 6);

    srv.Stop();
}

static void TestScanStore() {
    ScanStore st;
    ScanRecord r; r.status = StreamStatus::Offline; r.reason = "HTTP 404"; r.checkedAt = 42; r.latencyMs = 7;
    st.Put("http://x", r);
    st.Save();
    ScanStore st2;
    st2.Load();
    auto g = st2.Get("http://x");
    CHECK(g.status == StreamStatus::Offline && g.reason == "HTTP 404" && g.checkedAt == 42 && g.latencyMs == 7);
    CHECK(st2.Get("http://none").status == StreamStatus::Unscanned);

    // SaveIfDirty writes only after a Put.
    CHECK(!st2.SaveIfDirty());
    r.reason = "HTTP 500";
    st2.Put("http://y", r);
    CHECK(st2.SaveIfDirty());
    CHECK(!st2.SaveIfDirty());
    ScanStore st3;
    st3.Load();
    CHECK_EQ(st3.Get("http://y").reason, std::string("HTTP 500"));
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    auto tmp = std::filesystem::temp_directory_path() / L"iptv_tests";
    std::filesystem::remove_all(tmp);
    SetDataDir(tmp);

    TestUtil();
    TestM3U();
    TestCatalogJoin();
    TestXmltv();
    TestGrabberChannels();
    TestGrabLogFilter();
    TestSettings();
    TestScanStore();
    TestScanner();

    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
