#include "epg.h"

#include <windows.h>
#include <shlwapi.h>
#include <xmllite.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <map>
#include <set>

#include "http.h"
#include "miniz.h"
#include "util.h"

#pragma comment(lib, "xmllite.lib")
#pragma comment(lib, "shlwapi.lib")

namespace fs = std::filesystem;

namespace iptv {

int64_t ParseXmltvTime(const std::string& s) {
    if (s.size() < 12) return 0;
    for (int i = 0; i < 12; ++i)
        if (!std::isdigit((unsigned char)s[i])) return 0;
    auto num = [&](int pos, int len) { return std::stoi(s.substr(pos, len)); };
    std::tm tm{};
    tm.tm_year = num(0, 4) - 1900;
    tm.tm_mon = num(4, 2) - 1;
    tm.tm_mday = num(6, 2);
    tm.tm_hour = num(8, 2);
    tm.tm_min = num(10, 2);
    tm.tm_sec = (s.size() >= 14 && std::isdigit((unsigned char)s[12]) && std::isdigit((unsigned char)s[13]))
                    ? num(12, 2) : 0;
    int64_t t = _mkgmtime64(&tm);
    if (t < 0) return 0;
    auto sign = s.find_first_of("+-", 12);
    if (sign != std::string::npos && sign + 5 <= s.size()) {
        int hh = std::stoi(s.substr(sign + 1, 2)), mm = std::stoi(s.substr(sign + 3, 2));
        int off = (hh * 60 + mm) * 60;
        t += s[sign] == '+' ? -off : off;  // local = UTC + offset
    }
    return t;
}

bool Gunzip(const std::string& in, std::string& out) {
    const auto* p = reinterpret_cast<const unsigned char*>(in.data());
    size_t n = in.size();
    if (n < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8) return false;
    unsigned flags = p[3];
    size_t pos = 10;
    if (flags & 4) {  // FEXTRA
        if (pos + 2 > n) return false;
        pos += 2 + (p[pos] | (p[pos + 1] << 8));
    }
    if (flags & 8) while (pos < n && p[pos++]) {}   // FNAME
    if (flags & 16) while (pos < n && p[pos++]) {}  // FCOMMENT
    if (flags & 2) pos += 2;                        // FHCRC
    if (pos >= n) return false;
    size_t outLen = 0;
    void* buf = tinfl_decompress_mem_to_heap(p + pos, n - pos, &outLen, 0);
    if (!buf) return false;
    out.assign(static_cast<char*>(buf), outLen);
    mz_free(buf);
    return true;
}

namespace {

std::string ReadText(IXmlReader* r) {
    // Collect text content of the current element (handles CDATA, stops at its end tag).
    std::wstring acc;
    if (r->IsEmptyElement()) return {};
    XmlNodeType t;
    int depth = 1;
    while (depth > 0 && r->Read(&t) == S_OK) {
        if (t == XmlNodeType_Element && !r->IsEmptyElement()) ++depth;
        else if (t == XmlNodeType_EndElement) --depth;
        else if (t == XmlNodeType_Text || t == XmlNodeType_CDATA || t == XmlNodeType_Whitespace) {
            const wchar_t* v = nullptr;
            UINT len = 0;
            r->GetValue(&v, &len);
            acc.append(v, len);
        }
    }
    return Trim(Narrow(acc));
}

std::string Attr(IXmlReader* r, const wchar_t* name) {
    if (r->MoveToAttributeByName(name, nullptr) != S_OK) return {};
    const wchar_t* v = nullptr;
    UINT len = 0;
    r->GetValue(&v, &len);
    std::string s = Narrow(std::wstring_view(v, len));
    r->MoveToElement();
    return s;
}

}  // namespace

int EpgStore::AddXmltv(const std::string& raw, int64_t dropBefore) {
    std::string unzipped;
    const std::string* data = &raw;
    if (raw.size() > 2 && (unsigned char)raw[0] == 0x1f && (unsigned char)raw[1] == 0x8b) {
        if (!Gunzip(raw, unzipped)) return -1;
        data = &unzipped;
    }

    IStream* stream = SHCreateMemStream(reinterpret_cast<const BYTE*>(data->data()), (UINT)data->size());
    if (!stream) return -1;
    IXmlReader* reader = nullptr;
    if (FAILED(CreateXmlReader(__uuidof(IXmlReader), (void**)&reader, nullptr))) {
        stream->Release();
        return -1;
    }
    // XMLTV files usually carry <!DOCTYPE tv SYSTEM "xmltv.dtd">. Parse (don't reject) it; with no
    // resolver set XmlLite never fetches the external DTD.
    reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Parse);
    reader->SetProperty(XmlReaderProperty_XmlResolver, 0);
    reader->SetProperty(XmlReaderProperty_MaxEntityExpansion, 10000);
    reader->SetInput(stream);

    int added = 0;
    bool failed = false;
    XmlNodeType type;
    HRESULT hr;
    while ((hr = reader->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        const wchar_t* name = nullptr;
        reader->GetLocalName(&name, nullptr);
        if (wcscmp(name, L"programme") != 0) continue;

        Programme p;
        std::string channel = Attr(reader, L"channel");
        p.start = ParseXmltvTime(Attr(reader, L"start"));
        p.stop = ParseXmltvTime(Attr(reader, L"stop"));
        if (reader->IsEmptyElement()) continue;

        int depth = 1;
        XmlNodeType t;
        while (depth > 0 && reader->Read(&t) == S_OK) {
            if (t == XmlNodeType_EndElement) {
                --depth;
                continue;
            }
            if (t != XmlNodeType_Element) continue;
            const wchar_t* child = nullptr;
            reader->GetLocalName(&child, nullptr);
            bool empty = reader->IsEmptyElement();
            std::string* target = nullptr;
            if (!wcscmp(child, L"title")) target = &p.title;
            else if (!wcscmp(child, L"sub-title")) target = &p.subtitle;
            else if (!wcscmp(child, L"desc")) target = &p.desc;
            else if (!wcscmp(child, L"category")) target = &p.category;
            if (target) {
                if (target->empty()) *target = ReadText(reader);  // first language wins
                else ReadText(reader);
            } else if (!empty) {
                ++depth;
            }
        }
        if (channel.empty() || !p.start) continue;
        if (!p.stop) p.stop = p.start + 30 * 60;  // unknown end: assume 30 min (fixed in Finalize)
        if (p.stop < dropBefore) continue;
        byChannel_[channel].push_back(std::move(p));
        ++added;
    }
    if (FAILED(hr)) failed = true;
    reader->Release();
    stream->Release();
    if (failed && added == 0) return -1;
    return added;
}

void EpgStore::Finalize() {
    // Also index "X.us@Feed" programmes under the base id "X.us" when the base has none.
    std::vector<std::pair<std::string, std::string>> aliases;
    for (auto& [id, _] : byChannel_)
        if (auto at = id.find('@'); at != std::string::npos && !byChannel_.count(id.substr(0, at)))
            aliases.emplace_back(id.substr(0, at), id);
    for (auto& [base, full] : aliases)
        if (!byChannel_.count(base)) byChannel_[base] = byChannel_[full];

    for (auto& [_, v] : byChannel_) {
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.start < b.start; });
        v.erase(std::unique(v.begin(), v.end(), [](auto& a, auto& b) { return a.start == b.start; }), v.end());
        for (size_t i = 0; i + 1 < v.size(); ++i)
            if (v[i].stop > v[i + 1].start || v[i].stop <= v[i].start) v[i].stop = v[i + 1].start;
    }
}

const std::vector<Programme>* EpgStore::Find(const std::string& id) const {
    if (auto it = byChannel_.find(id); it != byChannel_.end()) return &it->second;
    if (auto at = id.find('@'); at != std::string::npos)
        if (auto it = byChannel_.find(id.substr(0, at)); it != byChannel_.end()) return &it->second;
    return nullptr;
}

bool EpgStore::NowNext(const std::string& id, int64_t now, const Programme** cur, const Programme** next) const {
    *cur = *next = nullptr;
    auto* v = Find(id);
    if (!v) return false;
    auto it = std::upper_bound(v->begin(), v->end(), now, [](int64_t t, const Programme& p) { return t < p.start; });
    if (it != v->begin() && std::prev(it)->stop > now) *cur = &*std::prev(it);
    if (it != v->end()) *next = &*it;
    return *cur || *next;
}

size_t EpgStore::ProgrammeCount() const {
    size_t n = 0;
    for (auto& [_, v] : byChannel_) n += v.size();
    return n;
}

fs::path GrabbedGuidePath() { return DataDir() / L"guide.xml"; }

EpgStore LoadEpg(const std::vector<std::string>& extraSources, std::string& log, const std::atomic<bool>* cancel) {
    EpgStore store;
    int64_t dropBefore = NowUnix() - 6 * 3600;
    auto addOne = [&](const std::string& label, const std::string& data) {
        int n = store.AddXmltv(data, dropBefore);
        log += n < 0 ? label + ": not valid XMLTV\n" : label + ": " + std::to_string(n) + " programmes\n";
    };

    std::string data;
    if (ReadFileBytes(GrabbedGuidePath(), data)) addOne("Grabbed guide", data);

    for (auto& src : extraSources) {
        if (cancel && *cancel) break;
        data.clear();
        if (StartsWith(ToLower(src), "http://") || StartsWith(ToLower(src), "https://")) {
            HttpRequest rq;
            rq.url = src;
            rq.timeoutMs = 30000;
            rq.cancel = cancel;
            auto res = HttpGet(rq);
            if (!res.ok()) {
                log += src + ": download failed (" + (res.status ? "HTTP " + std::to_string(res.status) : res.error) + ")\n";
                continue;
            }
            data = std::move(res.body);
        } else if (!ReadFileBytes(fs::path(Widen(src)), data)) {
            log += src + ": cannot read file\n";
            continue;
        }
        addOne(src, data);
    }
    store.Finalize();
    return store;
}

// ---------------------------------------------------------------------------

static std::string XmlEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o += c;
        }
    }
    return o;
}

std::string BuildGrabberChannels(const Catalog& cat, const std::vector<int>& channels, int& count) {
    std::map<std::string, int> siteCoverage;
    for (int c : channels) {
        std::set<std::string> sites;
        for (auto& g : cat.channels[c].guides) sites.insert(g.site);
        for (auto& s : sites) ++siteCoverage[s];
    }
    std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<channels>\n";
    count = 0;
    for (int c : channels) {
        auto& ch = cat.channels[c];
        const GuideRef* best = nullptr;
        for (auto& g : ch.guides) {
            // Prefer the channel's main feed (no feed / same as stream feed), then site coverage.
            auto score = [&](const GuideRef& r) { return siteCoverage[r.site] * 2 + (r.feed.empty() ? 1 : 0); };
            if (!best || score(g) > score(*best)) best = &g;
        }
        if (!best) continue;
        std::string xmltvId = best->feed.empty() ? ch.id : ch.id + "@" + best->feed;
        xml += "  <channel site=\"" + XmlEscape(best->site) + "\" lang=\"" + XmlEscape(best->lang) +
               "\" xmltv_id=\"" + XmlEscape(xmltvId) + "\" site_id=\"" + XmlEscape(best->siteId) + "\">" +
               XmlEscape(best->siteName.empty() ? ch.name : best->siteName) + "</channel>\n";
        ++count;
    }
    xml += "</channels>\n";
    return xml;
}

// ---------------------------------------------------------------------------

// ---- GrabLogFilter ----------------------------------------------------------

namespace {

std::string StripAnsi(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\x1b' && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
            continue;
        }
        out += s[i];
    }
    return out;
}

// The grabber's own progress lines start with a log-level symbol and spaces:
// "i   [3/600] site ...", "√   done in ...", "×   ...". Node prints ✔/✖/⚠/ℹ on some consoles.
bool IsStatusLine(std::string_view s) {
    static const char* const kSymbols[] = {"i", "\xE2\x88\x9A", "\xC3\x97", "\xE2\x9C\x94", "\xE2\x9C\x96",
                                           "\xE2\x9A\xA0", "\xE2\x84\xB9", "\xE2\x80\xBC"};
    for (const char* sym : kSymbols) {
        std::string_view p(sym);
        if (s.size() > p.size() + 1 && s.substr(0, p.size()) == p && s[p.size()] == ' ' && s[p.size() + 1] == ' ')
            return true;
    }
    return false;
}

// "AxiosError: ...", "Error: ...", "TypeError: ..." -> message; otherwise empty.
bool ParseErrorStart(std::string_view s, std::string& message) {
    // Error class names are capitalised; this skips dump fields like "isAxiosError: true,".
    if (s.empty() || !std::isupper((unsigned char)s[0])) return false;
    size_t i = 0;
    while (i < s.size() && std::isalpha((unsigned char)s[i])) ++i;
    if (i < 5 || s.substr(i - 5, 5) != "Error" || i >= s.size() || s[i] != ':') return false;
    message = Trim(s.substr(i + 1));
    return true;
}

// Value of `key: 'value'` or `key: value,` when the line starts with key.
bool FieldValue(std::string_view s, std::string_view key, std::string& value) {
    if (s.size() <= key.size() + 1 || s.substr(0, key.size()) != key || s[key.size()] != ':') return false;
    std::string v = Trim(s.substr(key.size() + 1));
    while (!v.empty() && (v.back() == ',' || v.back() == '\'')) v.pop_back();
    if (!v.empty() && v.front() == '\'') v.erase(0, 1);
    value = v;
    return !value.empty();
}

}  // namespace

std::vector<std::string> GrabLogFilter::Feed(std::string_view rawLine) {
    std::vector<std::string> out;
    std::string line = Trim(StripAnsi(rawLine));
    if (line.empty()) return out;

    std::string message;
    if (IsStatusLine(line)) {
        if (inError_) CloseError(out);
        out.push_back(line);
        return out;
    }
    if (ParseErrorStart(line, message)) {
        if (inError_) CloseError(out);
        inError_ = true;
        message_ = message;
        site_.clear(); host_.clear(); statusText_.clear();
        status_ = 0;
        constexpr std::string_view kStatus = "Request failed with status code ";
        if (StartsWith(message_, kStatus)) status_ = std::atoi(message_.c_str() + kStatus.size());
        return out;
    }
    if (!inError_) {
        if (StartsWith(line, "at ")) {  // a stack trace without its header line
            inError_ = true;
            message_ = "error";
            site_.clear(); host_.clear(); statusText_.clear();
            status_ = 0;
        } else {
            out.push_back(line);
            return out;
        }
    }

    // Inside an error dump: pick out what identifies it, show nothing.
    std::string v;
    for (std::string_view marker : {"\\sites\\", "/sites/"}) {
        size_t at = line.find(marker);
        if (site_.empty() && at != std::string::npos) {
            size_t b = at + marker.size();
            size_t e = line.find_first_of("\\/", b);
            site_ = line.substr(b, e == std::string::npos ? std::string::npos : e - b);
        }
    }
    if (host_.empty() && FieldValue(line, "url", v)) {
        size_t b = v.find("://");
        b = b == std::string::npos ? 0 : b + 3;
        host_ = v.substr(b, v.find_first_of("/?:", b) - b);
    }
    if (status_ == 0 && (FieldValue(line, "status", v) || FieldValue(line, "statusCode", v))) status_ = std::atoi(v.c_str());
    if (statusText_.empty() && (FieldValue(line, "statusMessage", v) || FieldValue(line, "statusText", v))) statusText_ = v;
    return out;
}

void GrabLogFilter::CloseError(std::vector<std::string>& out) {
    inError_ = false;
    std::string who = !site_.empty() ? site_ : !host_.empty() ? host_ : "grabber";
    std::string key, label;
    if (status_ > 0) {
        key = who + ": HTTP " + std::to_string(status_);
        label = statusText_.empty() ? key : key + " " + statusText_;
    } else {
        key = label = who + ": " + (message_.size() > 160 ? message_.substr(0, 160) + "..." : message_);
    }
    for (auto& s : seen_) {
        if (s.key == key) {
            if (s.label == key) s.label = label;  // a later dump may carry the status text
            ++s.count;
            return;
        }
    }
    seen_.push_back({key, label, 1});
    out.push_back("! " + label);
}

std::vector<std::string> GrabLogFilter::Finish() {
    std::vector<std::string> out;
    if (inError_) CloseError(out);
    for (auto& s : seen_)
        if (s.count > 1) out.push_back("! " + std::to_string(s.count) + "\xC3\x97 " + s.label);
    seen_.clear();
    return out;
}

static fs::path GrabberRoot() { return ExeDir() / L"epg"; }

bool Grabber::Available(std::string* why) {
    auto root = GrabberRoot();
    std::error_code ec;
    if (!fs::exists(root / L"node.exe", ec)) {
        if (why) *why = "bundled Node.js not found in " + root.string();
        return false;
    }
    if (!fs::exists(root / L"grabber" / L"scripts" / L"commands" / L"epg" / L"grab.ts", ec)) {
        if (why) *why = "bundled iptv-org/epg grabber not found in " + root.string();
        return false;
    }
    return true;
}

Grabber::~Grabber() {
    Cancel();
    if (reader_.joinable()) reader_.join();
}

bool Grabber::Start(const std::string& channelsXml, int days, OnLine onLine, OnExit onExit, std::string& error) {
    if (running_) {
        error = "grabber already running";
        return false;
    }
    if (reader_.joinable()) reader_.join();
    if (!Available(&error)) return false;

    auto chFile = DataDir() / L"grab.channels.xml";
    if (!WriteFileAtomic(chFile, channelsXml)) {
        error = "cannot write " + chFile.string();
        return false;
    }
    auto out = DataDir() / L"guide.grabbing.xml";
    auto root = GrabberRoot();
    std::wstring cmd = L"\"" + (root / L"node.exe").wstring() + L"\" -r @swc-node/register scripts/commands/epg/grab.ts" +
                       L" \"--channels=" + chFile.wstring() + L"\" \"--output=" + out.wstring() + L"\"" +
                       L" --days=" + std::to_wstring(days) + L" --maxConnections=3 --timeout=15000";

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        error = "CreatePipe failed";
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);

    STARTUPINFOW si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    // Node needs a writable npm cache/temp; keep it off the install dir.
    SetEnvironmentVariableW(L"FORCE_COLOR", L"0");
    std::wstring cwd = (root / L"grabber").wstring();
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                             nullptr, cwd.c_str(), &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        error = "cannot start node.exe (" + std::to_string(GetLastError()) + ")";
        CloseHandle(rd);
        CloseHandle(job);
        return false;
    }
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    process_ = pi.hProcess;
    job_ = job;
    running_ = true;
    Log("grabber started: %s", Narrow(cmd).c_str());

    reader_ = std::thread([this, rd, out, onLine, onExit] {
        GrabLogFilter filter;
        auto emit = [&](std::string_view raw) {
            for (auto& line : filter.Feed(raw)) onLine(line);
        };
        std::string pending;
        char buf[4096];
        DWORD got;
        while (ReadFile(rd, buf, sizeof buf, &got, nullptr) && got) {
            pending.append(buf, got);
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos) {
                emit(std::string_view(pending).substr(0, nl));
                pending.erase(0, nl + 1);
            }
        }
        emit(pending);
        for (auto& line : filter.Finish()) onLine(line);
        CloseHandle(rd);
        WaitForSingleObject(process_, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(process_, &code);
        CloseHandle(process_);
        process_ = nullptr;
        {
            std::lock_guard lk(jobMutex_);
            CloseHandle(job_);
            job_ = nullptr;
        }
        std::error_code ec;
        if (code == 0 && fs::exists(out, ec) && fs::file_size(out, ec) > 0) {
            fs::rename(out, GrabbedGuidePath(), ec);
            if (ec) code = 2;
        }
        running_ = false;
        Log("grabber exited with %lu", code);
        onExit((int)code);
    });
    return true;
}

void Grabber::Cancel() {
    std::lock_guard lk(jobMutex_);
    if (running_ && job_) TerminateJobObject(job_, 3);
}

}  // namespace iptv
