#include "util.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace iptv {

std::wstring Widen(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string Narrow(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::filesystem::path g_dataDir;
static std::once_flag g_dataOnce;

void SetDataDir(const std::filesystem::path& dir) {
    g_dataDir = dir;
    std::filesystem::create_directories(g_dataDir);
}

const std::filesystem::path& DataDir() {
    std::call_once(g_dataOnce, [] {
        if (!g_dataDir.empty()) return;
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) {
            g_dataDir = std::filesystem::path(p) / L"IPTVViewer";
            CoTaskMemFree(p);
        } else {
            g_dataDir = std::filesystem::temp_directory_path() / L"IPTVViewer";
        }
        std::error_code ec;
        std::filesystem::create_directories(g_dataDir, ec);
    });
    return g_dataDir;
}

std::filesystem::path ExeDir() {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

bool ReadFileBytes(const std::filesystem::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    auto size = f.tellg();
    if (size < 0) return false;
    out.resize((size_t)size);
    f.seekg(0);
    f.read(out.data(), size);
    return (bool)f || f.eof();
}

bool WriteFileAtomic(const std::filesystem::path& p, std::string_view data) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    auto tmp = p;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

int64_t NowUnix() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string ToLower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string ToUpper(std::string s) {
    for (auto& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return std::string(s.substr(a, b - a));
}

bool StartsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool IContains(std::string_view h, std::string_view n) {
    if (n.empty()) return true;
    auto it = std::search(h.begin(), h.end(), n.begin(), n.end(), [](char a, char b) {
        return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
    });
    return it != h.end();
}

std::vector<std::string> SplitLines(std::string_view text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        auto line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        lines.emplace_back(line);
        if (end == text.size()) break;
        start = end + 1;
    }
    return lines;
}

std::string ResolveUrl(const std::string& base, const std::string& ref) {
    if (ref.find("://") != std::string::npos) return ref;
    auto schemeEnd = base.find("://");
    if (schemeEnd == std::string::npos) return ref;
    if (StartsWith(ref, "//")) return base.substr(0, schemeEnd + 1) + ref;
    auto hostEnd = base.find('/', schemeEnd + 3);
    std::string origin = hostEnd == std::string::npos ? base : base.substr(0, hostEnd);
    if (StartsWith(ref, "/")) return origin + ref;
    std::string path = base.substr(0, base.find_first_of("?#"));
    auto slash = path.rfind('/');
    if (slash == std::string::npos || slash < schemeEnd + 3) return origin + "/" + ref;
    return path.substr(0, slash + 1) + ref;
}

void Log(const char* fmt, ...) {
    static std::mutex m;
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2200];
    snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d [%lu] %s\n", st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId(), msg);
    OutputDebugStringA(line);

    std::lock_guard lk(m);
    auto path = DataDir() / L"app.log";
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 4 * 1024 * 1024) {
        auto old = path;
        old += L".1";
        MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    std::ofstream f(path, std::ios::app | std::ios::binary);
    f << line;
}

}  // namespace iptv
