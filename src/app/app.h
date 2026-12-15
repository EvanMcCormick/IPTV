#pragma once
#include <windows.h>

#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "catalog.h"
#include "epg.h"
#include "player.h"
#include "scanner.h"
#include "settings.h"

namespace iptv {

// Worker -> UI messages (payload pointers are heap-allocated and owned by the receiver).
constexpr UINT WM_APP_CATALOG = WM_APP + 1;        // lParam: CatalogLoad*
constexpr UINT WM_APP_PROGRESS = WM_APP + 2;       // lParam: std::string*
constexpr UINT WM_APP_SCAN_DONE = WM_APP + 3;      // wParam: cancelled
constexpr UINT WM_APP_EPG = WM_APP + 4;            // lParam: EpgLoad*
constexpr UINT WM_APP_GRAB_LINE = WM_APP + 5;      // lParam: std::string*
constexpr UINT WM_APP_GRAB_DONE = WM_APP + 6;      // wParam: exit code
constexpr UINT WM_APP_PLAY_CHANNEL = WM_APP + 7;   // wParam: channel index
// Main -> guide window
constexpr UINT WM_APP_GUIDE_REFRESH = WM_APP + 20;
constexpr UINT WM_APP_GUIDE_LOG = WM_APP + 21;     // lParam: const char* (valid during SendMessage)

struct CatalogLoad {
    Catalog catalog;
    bool fromCache = false;
    std::string error;
};
struct EpgLoad {
    EpgStore store;
    std::string log;
};

struct ChannelState {
    StreamStatus status = StreamStatus::Unscanned;
    bool stale = false;
    int bestLatency = 0;
};

enum class PlayState { Idle, Opening, Playing, Failed };

class App {
public:
    // Shared with the guide window.
    std::shared_ptr<Catalog> catalog = std::make_shared<Catalog>();
    std::shared_ptr<EpgStore> epg = std::make_shared<EpgStore>();
    ScanStore scans;
    Settings settings;
    std::vector<int> visible;  // channel indices shown in the list (filtered + sorted)
    std::string grabLog;
    Grabber grabber;
    int grabDone = 0, grabTotal = 0;
    HWND main = nullptr, guide = nullptr;

    ChannelState StateOf(int channel) const;
    // Streams of a channel ordered best-first (online by latency, then untested, offline last).
    std::vector<int> RankedStreams(int channel) const;
    void StartGrab();
    void CancelGrab();
    static std::string FormatTime(int64_t unix, bool withDay = false);
};

int RunMainWindow(HINSTANCE inst, int show);
HWND CreateGuideWindow(HINSTANCE inst, HWND owner, App* app);
bool RegisterGuideClass(HINSTANCE inst);

// Small shared UI helpers.
int Dpi(HWND h);
int Scale(HWND h, int px);
HFONT CreateUiFont(HWND h, int weight = FW_NORMAL, int sizeDelta = 0);

}  // namespace iptv
