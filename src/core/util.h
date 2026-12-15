#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace iptv {

std::wstring Widen(std::string_view utf8);
std::string Narrow(std::wstring_view wide);

// %LOCALAPPDATA%\IPTVViewer (created on first call). Override with SetDataDir (tests).
const std::filesystem::path& DataDir();
void SetDataDir(const std::filesystem::path& dir);
// Directory containing the running exe.
std::filesystem::path ExeDir();

bool ReadFileBytes(const std::filesystem::path& p, std::string& out);
bool WriteFileAtomic(const std::filesystem::path& p, std::string_view data);

int64_t NowUnix();
std::string ToLower(std::string s);
std::string ToUpper(std::string s);
std::string Trim(std::string_view s);
bool StartsWith(std::string_view s, std::string_view prefix);
bool IContains(std::string_view haystack, std::string_view needle);
std::vector<std::string> SplitLines(std::string_view text);

// Resolve a possibly-relative URI against a base URL (enough for HLS playlists).
std::string ResolveUrl(const std::string& base, const std::string& ref);

// Rolling log in DataDir()/app.log.
void Log(const char* fmt, ...);

}  // namespace iptv
