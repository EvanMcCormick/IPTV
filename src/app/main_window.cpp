#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <ctime>
#include <regex>

#include "app.h"
#include "http.h"
#include "resource.h"
#include "util.h"

namespace fs = std::filesystem;

namespace iptv {

// ---------------------------------------------------------------------------
// Shared helpers

int Dpi(HWND h) { return h ? (int)GetDpiForWindow(h) : 96; }
int Scale(HWND h, int px) { return MulDiv(px, Dpi(h), 96); }

HFONT CreateUiFont(HWND h, int weight, int sizeDelta) {
    NONCLIENTMETRICSW ncm{sizeof ncm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, Dpi(h));
    LOGFONTW lf = ncm.lfMessageFont;
    lf.lfWeight = weight;
    if (sizeDelta) lf.lfHeight = lf.lfHeight < 0 ? lf.lfHeight - Scale(h, sizeDelta) : lf.lfHeight + Scale(h, sizeDelta);
    return CreateFontIndirectW(&lf);
}

std::string App::FormatTime(int64_t t, bool withDay) {
    __time64_t tt = t;
    std::tm tm{};
    _localtime64_s(&tm, &tt);
    char buf[32];
    strftime(buf, sizeof buf, withDay ? "%a %H:%M" : "%H:%M", &tm);
    return buf;
}

ChannelState App::StateOf(int c) const {
    ChannelState st;
    const auto& ch = catalog->channels[c];
    int64_t now = NowUnix();
    bool anyOnline = false, anyUnknown = false, anyUnscanned = false, allStale = true;
    int best = INT_MAX;
    for (int s : ch.streams) {
        auto r = scans.Get(catalog->streams[s].url);
        if (r.status != StreamStatus::Unscanned && now - r.checkedAt < kStaleAfterSec) allStale = false;
        switch (r.status) {
            case StreamStatus::Online:
                anyOnline = true;
                best = std::min(best, r.latencyMs);
                break;
            case StreamStatus::Unknown: anyUnknown = true; break;
            case StreamStatus::Unscanned: anyUnscanned = true; break;
            default: break;
        }
    }
    if (anyOnline) st.status = StreamStatus::Online, st.bestLatency = best;
    else if (anyUnscanned) st.status = StreamStatus::Unscanned;
    else if (anyUnknown) st.status = StreamStatus::Unknown;
    else st.status = StreamStatus::Offline;
    st.stale = st.status != StreamStatus::Unscanned && allStale;
    return st;
}

std::vector<int> App::RankedStreams(int c) const {
    auto v = catalog->channels[c].streams;
    auto rank = [&](int s) {
        auto r = scans.Get(catalog->streams[s].url);
        switch (r.status) {
            case StreamStatus::Online: return 0;
            case StreamStatus::Unscanned: return 1;
            case StreamStatus::Unknown: return 2;
            default: return 3;
        }
    };
    std::stable_sort(v.begin(), v.end(), [&](int a, int b) {
        int ra = rank(a), rb = rank(b);
        if (ra != rb) return ra < rb;
        if (ra == 0) return scans.Get(catalog->streams[a].url).latencyMs < scans.Get(catalog->streams[b].url).latencyMs;
        return false;
    });
    return v;
}

void App::StartGrab() {
    if (grabber.Running()) return;
    std::string why;
    if (!Grabber::Available(&why)) {
        grabLog += "Guide grabber unavailable: " + why + "\r\n";
        if (guide) SendMessageW(guide, WM_APP_GUIDE_LOG, 0, 0);
        MessageBoxW(main, Widen("The bundled guide grabber is missing.\n\n" + why).c_str(), L"IPTV Viewer",
                    MB_ICONWARNING);
        return;
    }
    // Which channels: favorites, else what is listed (online first).
    std::vector<int> pick;
    for (auto& id : settings.favorites)
        if (int i = catalog->FindChannel(id); i >= 0 && !catalog->channels[i].guides.empty()) pick.push_back(i);
    if (pick.empty()) {
        for (int pass = 0; pass < 2 && (int)pick.size() < settings.grabMaxChannels; ++pass)
            for (int i : visible) {
                if ((int)pick.size() >= settings.grabMaxChannels) break;
                if (catalog->channels[i].guides.empty()) continue;
                bool online = StateOf(i).status == StreamStatus::Online;
                if ((pass == 0) == online) pick.push_back(i);
            }
    }
    if ((int)pick.size() > settings.grabMaxChannels) pick.resize(settings.grabMaxChannels);
    int count = 0;
    std::string xml = BuildGrabberChannels(*catalog, pick, count);
    if (count == 0) {
        grabLog += "No listed channels have a guide source. Favorite some channels (click the star) and try again.\r\n";
        if (guide) SendMessageW(guide, WM_APP_GUIDE_LOG, 0, 0);
        return;
    }
    std::string err;
    HWND m = main;
    grabDone = 0;
    grabTotal = count;
    grabLog += "Grabbing " + std::to_string(settings.grabDays) + " day(s) of guide data for " + std::to_string(count) +
               " channel(s)" + (settings.favorites.empty() ? "" : " (favorites)") + "...\r\n";
    if (!grabber.Start(
            xml, settings.grabDays,
            [m](const std::string& line) { PostMessageW(m, WM_APP_GRAB_LINE, 0, (LPARAM) new std::string(line)); },
            [m](int code) { PostMessageW(m, WM_APP_GRAB_DONE, (WPARAM)code, 0); }, err)) {
        grabLog += "Could not start grabber: " + err + "\r\n";
    }
    if (guide) SendMessageW(guide, WM_APP_GUIDE_LOG, 0, 0);
}

void App::CancelGrab() { grabber.Cancel(); }

// ---------------------------------------------------------------------------

namespace {

enum : int {
    IDC_SEARCH = 3001, IDC_COUNTRY, IDC_CATEGORY, IDC_ONLINE, IDC_FAVS, IDC_BTN_SCAN, IDC_BTN_GUIDE,
    IDC_LIST = 3010, IDC_VIDEO, IDC_INFO, IDC_STREAMS, IDC_BTN_STOP, IDC_BTN_MUTE, IDC_VOLUME, IDC_BTN_FULL,
    IDC_STATUS, IDC_BTN_NEXT, IDC_LANGUAGE,
};
enum : UINT_PTR { TIMER_SEARCH = 1, TIMER_SCAN_REFRESH, TIMER_TICK, TIMER_AUTOGRAB, TIMER_SAVE, TIMER_FULLSCREEN };

// Playback buffer presets for View > Buffer (IDM_BUFFER_FIRST + index).
struct BufferPreset {
    int ms;
    const wchar_t* label;
};
const BufferPreset kBufferPresets[] = {
    {300, L"&Minimal (0.3 s, lowest delay)"}, {1000, L"&1 second"},  {1500, L"1.&5 seconds (default)"},
    {3000, L"&3 seconds"},                    {5000, L"&5 seconds"}, {10000, L"1&0 seconds"},
    {20000, L"&20 seconds (unstable connections)"},
};
static_assert(std::size(kBufferPresets) <= IDM_BUFFER_LAST - IDM_BUFFER_FIRST + 1);
enum Col { COL_FAV, COL_STATUS, COL_NAME, COL_COUNTRY, COL_NOW };

const COLORREF kOnline = RGB(30, 160, 70), kOffline = RGB(200, 50, 50), kUnknown = RGB(200, 140, 20),
               kUnscanned = RGB(150, 150, 150), kStar = RGB(230, 170, 0);

COLORREF StatusColor(const ChannelState& st) {
    COLORREF c;
    switch (st.status) {
        case StreamStatus::Online: c = kOnline; break;
        case StreamStatus::Offline: c = kOffline; break;
        case StreamStatus::Unknown: c = kUnknown; break;
        default: c = kUnscanned;
    }
    if (st.stale)  // blend toward gray
        c = RGB((GetRValue(c) + 190) / 2, (GetGValue(c) + 190) / 2, (GetBValue(c) + 190) / 2);
    return c;
}

const wchar_t* StatusWord(StreamStatus s) {
    switch (s) {
        case StreamStatus::Online: return L"online";
        case StreamStatus::Offline: return L"offline";
        case StreamStatus::Unknown: return L"unverified";
        default: return L"not scanned";
    }
}

std::string WithCommas(long long n) {
    auto s = std::to_string(n);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert(i, ",");
    return s;
}

// ---- simple dialogs ---------------------------------------------------------

struct InputArgs {
    std::wstring title, label, value;
};

INT_PTR CALLBACK InputProc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INITDIALOG: {
            auto* a = (InputArgs*)lp;
            SetWindowLongPtrW(d, DWLP_USER, lp);
            SetWindowTextW(d, a->title.c_str());
            SetDlgItemTextW(d, IDC_INPUT_LABEL, a->label.c_str());
            SetDlgItemTextW(d, IDC_INPUT_EDIT, a->value.c_str());
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) {
                auto* a = (InputArgs*)GetWindowLongPtrW(d, DWLP_USER);
                wchar_t buf[4096];
                GetDlgItemTextW(d, IDC_INPUT_EDIT, buf, (int)std::size(buf));
                a->value = buf;
                EndDialog(d, IDOK);
            } else if (LOWORD(wp) == IDCANCEL) {
                EndDialog(d, IDCANCEL);
            }
            return TRUE;
    }
    return FALSE;
}

bool InputBox(HWND owner, const std::wstring& title, const std::wstring& label, std::wstring& value) {
    InputArgs a{title, label, value};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_INPUT), owner, InputProc, (LPARAM)&a) != IDOK)
        return false;
    value = a.value;
    return true;
}

std::wstring OpenFileDialog(HWND owner, const wchar_t* filter) {
    wchar_t file[MAX_PATH * 4] = L"";
    OPENFILENAMEW ofn{sizeof ofn};
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = (DWORD)std::size(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    return GetOpenFileNameW(&ofn) ? file : L"";
}

INT_PTR CALLBACK SourcesProc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
    auto* sources = (std::vector<std::string>*)GetWindowLongPtrW(d, DWLP_USER);
    auto refill = [&] {
        HWND lb = GetDlgItem(d, IDC_SRC_LIST);
        SendMessageW(lb, LB_RESETCONTENT, 0, 0);
        for (auto& s : *sources) SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)Widen(s).c_str());
    };
    switch (msg) {
        case WM_INITDIALOG:
            SetWindowLongPtrW(d, DWLP_USER, lp);
            sources = (std::vector<std::string>*)lp;
            refill();
            SendDlgItemMessageW(d, IDC_SRC_EDIT, EM_SETCUEBANNER, TRUE, (LPARAM)L"https://example.com/guide.xml.gz");
            return TRUE;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_SRC_BROWSE: {
                    auto f = OpenFileDialog(d, L"XMLTV guides (*.xml;*.gz)\0*.xml;*.gz\0All files\0*.*\0");
                    if (!f.empty()) SetDlgItemTextW(d, IDC_SRC_EDIT, f.c_str());
                    return TRUE;
                }
                case IDC_SRC_ADD: {
                    wchar_t buf[4096];
                    GetDlgItemTextW(d, IDC_SRC_EDIT, buf, (int)std::size(buf));
                    auto s = Trim(Narrow(buf));
                    if (!s.empty() && std::find(sources->begin(), sources->end(), s) == sources->end()) {
                        sources->push_back(s);
                        refill();
                        SetDlgItemTextW(d, IDC_SRC_EDIT, L"");
                    }
                    return TRUE;
                }
                case IDC_SRC_REMOVE: {
                    int sel = (int)SendDlgItemMessageW(d, IDC_SRC_LIST, LB_GETCURSEL, 0, 0);
                    if (sel >= 0 && sel < (int)sources->size()) {
                        sources->erase(sources->begin() + sel);
                        refill();
                    }
                    return TRUE;
                }
                case IDOK:
                case IDCANCEL: EndDialog(d, IDOK); return TRUE;
            }
            break;
    }
    return FALSE;
}

// ---- main window ------------------------------------------------------------

class MainWindow {
public:
    explicit MainWindow(HINSTANCE inst) : inst_(inst) {}
    int Run(int show);

private:
    static LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK VideoProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK InfoProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);

    void OnCreate();
    void CreateFonts();
    void Layout();
    void OnCommand(int id, int code);
    LRESULT OnNotify(NMHDR* nm);

    void LoadCatalogAsync(bool force);
    void OnCatalog(CatalogLoad* load);
    void LoadEpgAsync();
    void FillFilterCombos();
    std::vector<int> FilteredChannels(bool byStatus) const;  // byStatus: apply online/offline hiding
    void Refilter();
    void UpdateStatus();

    void StartScan(int mode);  // 0 visible, 1 all, 2 stale
    void ScanChannel(int c);

    void PlayChannel(int c);
    void PlayStream(int s);
    void Failover(const std::string& reason);
    void FillStreamCombo();
    void OnPlayerEvent(PlayerEvent e, LPARAM gen);

    void ToggleFavorite(int c);
    void ToggleFullscreen();
    void UpdateExitBar();          // full screen: show/hide the exit button, watch for Esc
    void ShowVideoMenu(POINT pt);  // right-click on the video
    static LRESULT CALLBACK ExitBarProc(HWND, UINT, WPARAM, LPARAM);
    void ShowListMenu(POINT pt);
    void OpenGuide();
    void ImportPlaylist(const std::string& source);
    int SelectedChannel() const;
    void SettingsChanged();  // saves settings.json shortly (coalesces bursts such as volume drags)
    void SyncMenuChecks();
    void SetBuffer(int ms);

    HINSTANCE inst_;
    HWND hwnd_ = nullptr;
    HWND search_{}, country_{}, category_{}, language_{}, online_{}, favs_{}, btnScan_{}, btnGuide_{};
    HWND list_{}, video_{}, info_{}, streams_{}, btnStop_{}, btnMute_{}, volume_{}, btnFull_{}, btnNext_{},
        status_{};
    HFONT font_{}, bold_{}, big_{};
    HACCEL accel_{};

    App app_;
    Player player_;
    Scanner scanner_;
    std::thread catalogThread_, epgThread_;
    std::atomic<bool> shuttingDown_{false};
    bool catalogLoading_ = false, catalogFromCache_ = false, epgLoading_ = false;
    std::string catalogError_, progressText_;
    std::vector<std::string> countryCodes_, categoryIds_, languageCodes_;
    int ticks_ = 0, scanRefreshes_ = 0;
    std::vector<int> scanOnly_;  // set by ScanChannel for one StartScan call
    std::atomic<int> scanOnline_{0};
    std::string lastScanSummary_;

    int current_ = -1;          // playing channel
    int currentStream_ = -1;
    std::vector<int> ranked_;   // current channel's streams, ranked
    std::set<int> tried_;
    PlayState playState_ = PlayState::Idle;
    std::string playMessage_;
    ULONGLONG playStart_ = 0;

    int splitX_ = 0;
    bool dragging_ = false;
    bool fullscreen_ = false;
    // Full-screen exit button: a small owned popup at the top centre of the screen. It shows for a
    // few seconds on entering full screen and whenever the mouse is near the top edge.
    HWND exitBar_ = nullptr;
    ULONGLONG exitBarUntil_ = 0;
    bool exitBarHot_ = false, escWasDown_ = false;
    WINDOWPLACEMENT savedPlacement_{sizeof(WINDOWPLACEMENT)};
    LONG_PTR savedStyle_ = 0;
};

MainWindow* Self(HWND h) { return (MainWindow*)GetWindowLongPtrW(h, GWLP_USERDATA); }

int MainWindow::Run(int show) {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst_;
    wc.hIcon = LoadIconW(inst_, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MENU);
    wc.lpszClassName = L"IPTVViewerMain";
    RegisterClassExW(&wc);

    WNDCLASSEXW vc{sizeof vc};
    // H/VREDRAW: these panels centre or right-align their drawing, so a resize must repaint
    // all of it, not just the newly exposed strip.
    vc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    vc.lpfnWndProc = VideoProc;
    vc.hInstance = inst_;
    vc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    vc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    vc.lpszClassName = L"IPTVVideo";
    RegisterClassExW(&vc);

    WNDCLASSEXW ic{sizeof ic};
    ic.style = CS_HREDRAW | CS_VREDRAW;
    ic.lpfnWndProc = InfoProc;
    ic.hInstance = inst_;
    ic.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    ic.lpszClassName = L"IPTVInfo";
    RegisterClassExW(&ic);

    WNDCLASSEXW xc{sizeof xc};
    xc.style = CS_HREDRAW | CS_VREDRAW;
    xc.lpfnWndProc = ExitBarProc;
    xc.hInstance = inst_;
    xc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    xc.lpszClassName = L"IPTVExitBar";
    RegisterClassExW(&xc);
    RegisterGuideClass(inst_);

    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"IPTV Viewer", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                            CW_USEDEFAULT, 1360, 820, nullptr, nullptr, inst_, this);
    if (!hwnd_) return 1;
    // Size for DPI after creation.
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int w = std::min(Scale(hwnd_, 1360), (int)(wa.right - wa.left)), h = std::min(Scale(hwnd_, 820), (int)(wa.bottom - wa.top));
    SetWindowPos(hwnd_, nullptr, wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2, w, h,
                 SWP_NOZORDER);
    ShowWindow(hwnd_, show);
    UpdateWindow(hwnd_);
    accel_ = LoadAcceleratorsW(inst_, MAKEINTRESOURCEW(IDR_ACCEL));

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && fullscreen_) {
            ToggleFullscreen();
            continue;
        }
        if (app_.guide && IsDialogMessageW(app_.guide, &msg)) continue;
        if (!TranslateAcceleratorW(hwnd_, accel_, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return (int)msg.wParam;
}

LRESULT CALLBACK MainWindow::Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = (MainWindow*)((CREATESTRUCTW*)lp)->lpCreateParams;
        self->hwnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
    }
    if (auto* self = Self(h)) return self->Handle(msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK MainWindow::VideoProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDBLCLK:
            PostMessageW(GetParent(h), WM_COMMAND, IDM_FULLSCREEN, 0);
            return 0;
        case WM_RBUTTONUP:
            if (auto* main = Self(GetParent(h))) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ClientToScreen(h, &pt);
                main->ShowVideoMenu(pt);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
            auto* main = Self(GetParent(h));
            std::wstring text;
            if (main) {
                if (main->catalogLoading_) text = L"Loading channels...\n" + Widen(main->progressText_);
                else if (!main->catalogError_.empty() && main->app_.catalog->channels.empty())
                    text = Widen(main->catalogError_) + L"\n\nFile › Refresh channel catalog to retry.";
                else if (main->playState_ == PlayState::Failed) text = Widen(main->playMessage_);
                else if (main->playState_ == PlayState::Opening) text = L"Connecting...";
                else if (main->playState_ == PlayState::Idle)
                    text = L"Double-click a channel to watch.\nPress F5 to check which channels matching your filters are online.";
            }
            if (!text.empty()) {
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(200, 200, 200));
                HGDIOBJ old = SelectObject(dc, main ? main->big_ : GetStockObject(DEFAULT_GUI_FONT));
                RECT tr = rc;
                DrawTextW(dc, text.c_str(), -1, &tr, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
                int th = tr.bottom - tr.top;
                tr = rc;
                tr.top = (rc.bottom - th) / 2;
                InflateRect(&tr, -Scale(h, 20), 0);
                DrawTextW(dc, text.c_str(), -1, &tr, DT_CENTER | DT_WORDBREAK);
                SelectObject(dc, old);
            }
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK MainWindow::InfoProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg != WM_PAINT) return DefWindowProcW(h, msg, wp, lp);
    auto* self = Self(GetParent(h));
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    HBRUSH bg = CreateSolidBrush(RGB(24, 26, 32));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);

    if (self && self->current_ >= 0 && self->current_ < (int)self->app_.catalog->channels.size()) {
        auto& app = self->app_;
        auto& ch = app.catalog->channels[self->current_];
        int pad = Scale(h, 10), line = Scale(h, 20);
        RECT r{pad, Scale(h, 6), rc.right - pad, Scale(h, 6) + line + Scale(h, 4)};

        // Right side: player status/stats.
        std::wstring right;
        if (self->playState_ == PlayState::Playing) right = Widen(self->player_.StatsText());
        else if (self->playState_ == PlayState::Opening) {
            int pct = (int)self->player_.BufferPercent();
            right = pct > 0 ? L"Buffering " + std::to_wstring(pct) + L"%" : L"Connecting...";
        } else if (self->playState_ == PlayState::Failed) right = L"Unavailable";
        SelectObject(dc, self->font_);
        SetTextColor(dc, RGB(160, 170, 185));
        DrawTextW(dc, right.c_str(), -1, &r, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

        SelectObject(dc, self->bold_);
        SetTextColor(dc, RGB(240, 240, 245));
        std::wstring title = Widen(ch.name);
        if (!ch.country.empty()) title += L"   " + Widen(app.catalog->countries.count(ch.country) ? app.catalog->countries.at(ch.country) : ch.country);
        DrawTextW(dc, title.c_str(), -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

        const Programme *cur = nullptr, *next = nullptr;
        int64_t now = NowUnix();
        app.epg->NowNext(ch.id, now, &cur, &next);
        SelectObject(dc, self->font_);
        RECT r2{pad, r.bottom + Scale(h, 2), rc.right - pad, r.bottom + Scale(h, 2) + line};
        if (cur) {
            std::wstring t = L"Now  " + Widen(App::FormatTime(cur->start) + "–" + App::FormatTime(cur->stop)) +
                             L"   " + Widen(cur->title);
            if (!cur->subtitle.empty()) t += L" — " + Widen(cur->subtitle);
            SetTextColor(dc, RGB(225, 228, 235));
            RECT tr = r2;
            tr.right = rc.right - pad - Scale(h, 170);
            DrawTextW(dc, t.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
            // progress bar
            RECT bar{rc.right - pad - Scale(h, 160), r2.top + line / 2 - Scale(h, 3), rc.right - pad - Scale(h, 60),
                     r2.top + line / 2 + Scale(h, 3)};
            HBRUSH track = CreateSolidBrush(RGB(60, 64, 74)), fill = CreateSolidBrush(RGB(90, 170, 255));
            FillRect(dc, &bar, track);
            double frac = cur->stop > cur->start ? double(now - cur->start) / double(cur->stop - cur->start) : 0;
            RECT f = bar;
            f.right = f.left + (LONG)((bar.right - bar.left) * std::clamp(frac, 0.0, 1.0));
            FillRect(dc, &f, fill);
            DeleteObject(track);
            DeleteObject(fill);
            RECT lt{bar.right + Scale(h, 6), r2.top, rc.right - pad, r2.bottom};
            std::wstring left = std::to_wstring(std::max<int64_t>(0, (cur->stop - now + 59) / 60)) + L" min left";
            SetTextColor(dc, RGB(160, 170, 185));
            DrawTextW(dc, left.c_str(), -1, &lt, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        } else {
            SetTextColor(dc, RGB(140, 145, 155));
            std::wstring t = ch.guides.empty() && !app.epg->Find(ch.id)
                                 ? L"No guide source for this channel"
                                 : L"No guide data yet — Guide › Grab guide data now (or favorite the channel)";
            DrawTextW(dc, t.c_str(), -1, &r2, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
        RECT r3{pad, r2.bottom, rc.right - pad, r2.bottom + line};
        if (next) {
            std::wstring t = L"Next " + Widen(App::FormatTime(next->start)) + L"   " + Widen(next->title);
            SetTextColor(dc, RGB(160, 170, 185));
            DrawTextW(dc, t.c_str(), -1, &r3, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
    }
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
    return 0;
}

void MainWindow::CreateFonts() {
    for (HFONT f : {font_, bold_, big_})
        if (f) DeleteObject(f);
    font_ = CreateUiFont(hwnd_);
    bold_ = CreateUiFont(hwnd_, FW_SEMIBOLD, 2);
    big_ = CreateUiFont(hwnd_, FW_NORMAL, 3);
    EnumChildWindows(
        hwnd_, [](HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }, (LPARAM)font_);
}

void MainWindow::OnCreate() {
    auto child = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
        return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, hwnd_,
                               (HMENU)(INT_PTR)id, inst_, nullptr);
    };
    search_ = child(WC_EDITW, L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_SEARCH, WS_EX_CLIENTEDGE);
    SendMessageW(search_, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search channels (Ctrl+F)");
    country_ = child(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, IDC_COUNTRY);
    category_ = child(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, IDC_CATEGORY);
    language_ = child(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, IDC_LANGUAGE);
    online_ = child(WC_BUTTONW, L"Online only", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_ONLINE);
    favs_ = child(WC_BUTTONW, L"★ Favorites", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_FAVS);
    btnScan_ = child(WC_BUTTONW, L"Scan (F5)", WS_TABSTOP, IDC_BTN_SCAN);
    btnGuide_ = child(WC_BUTTONW, L"TV Guide", WS_TABSTOP, IDC_BTN_GUIDE);

    list_ = child(WC_LISTVIEWW, L"",
                  WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS, IDC_LIST,
                  WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
    SetWindowTheme(list_, L"Explorer", nullptr);
    struct { const wchar_t* name; int w; int fmt; } cols[] = {
        {L"★", 28, LVCFMT_CENTER}, {L"●", 28, LVCFMT_CENTER}, {L"Channel", 210, LVCFMT_LEFT},
        {L"Ctry", 44, LVCFMT_LEFT},     {L"On now", 180, LVCFMT_LEFT}};
    for (int i = 0; i < (int)std::size(cols); ++i) {
        LVCOLUMNW c{LVCF_TEXT | LVCF_WIDTH | LVCF_FMT};
        c.pszText = (LPWSTR)cols[i].name;
        c.cx = Scale(hwnd_, cols[i].w);
        c.fmt = cols[i].fmt;
        ListView_InsertColumn(list_, i, &c);
    }

    video_ = child(L"IPTVVideo", L"", WS_CLIPCHILDREN, IDC_VIDEO);
    info_ = child(L"IPTVInfo", L"", 0, IDC_INFO);
    streams_ = child(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, IDC_STREAMS);
    btnNext_ = child(WC_BUTTONW, L"Next stream", WS_TABSTOP, IDC_BTN_NEXT);
    btnStop_ = child(WC_BUTTONW, L"Stop", WS_TABSTOP, IDC_BTN_STOP);
    btnMute_ = child(WC_BUTTONW, L"Mute", WS_TABSTOP, IDC_BTN_MUTE);
    volume_ = child(TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_NOTICKS | TBS_BOTH, IDC_VOLUME);
    SendMessageW(volume_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 150));
    btnFull_ = child(WC_BUTTONW, L"Fullscreen", WS_TABSTOP, IDC_BTN_FULL);
    status_ = child(STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP, IDC_STATUS);

    splitX_ = Scale(hwnd_, 520);
    CreateFonts();

    app_.main = hwnd_;
    app_.settings.Load();
    app_.scans.Load();
    SendMessageW(volume_, TBM_SETPOS, TRUE, app_.settings.volume);
    Button_SetCheck(online_, app_.settings.onlineOnly ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(favs_, app_.settings.favoritesOnly ? BST_CHECKED : BST_UNCHECKED);
    SyncMenuChecks();

    std::string err;
    if (!player_.Init(video_, hwnd_, err)) {
        Log("player init failed: %s", err.c_str());
        MessageBoxW(hwnd_, Widen(err + "\n\nPlayback is disabled.").c_str(), L"IPTV Viewer", MB_ICONERROR);
    }
    player_.SetVolume(app_.settings.volume);

    SetTimer(hwnd_, TIMER_TICK, 1000, nullptr);
    SetTimer(hwnd_, TIMER_AUTOGRAB, 10 * 60 * 1000, nullptr);
    LoadCatalogAsync(false);
}

void MainWindow::Layout() {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    if (fullscreen_) {
        MoveWindow(video_, 0, 0, rc.right, rc.bottom, TRUE);
        return;
    }
    SendMessageW(status_, WM_SIZE, 0, 0);
    RECT sr;
    GetWindowRect(status_, &sr);
    int statusH = sr.bottom - sr.top;
    int parts[] = {rc.right * 34 / 100, rc.right * 70 / 100, -1};
    SendMessageW(status_, SB_SETPARTS, 3, (LPARAM)parts);

    int pad = Scale(hwnd_, 6), rowH = Scale(hwnd_, 26), gap = Scale(hwnd_, 6);
    int x = pad, y = pad;
    auto place = [&](HWND h, int w, int hgt = 0) {
        MoveWindow(h, x, y, w, hgt ? hgt : rowH, TRUE);
        x += w + gap;
    };
    int searchW = std::max(Scale(hwnd_, 150), std::min(Scale(hwnd_, 320), (int)rc.right - Scale(hwnd_, 930)));
    place(search_, searchW);
    place(country_, Scale(hwnd_, 170), Scale(hwnd_, 400));
    place(category_, Scale(hwnd_, 140), Scale(hwnd_, 400));
    place(language_, Scale(hwnd_, 140), Scale(hwnd_, 400));
    place(online_, Scale(hwnd_, 96));
    place(favs_, Scale(hwnd_, 96));
    place(btnScan_, Scale(hwnd_, 86));
    place(btnGuide_, Scale(hwnd_, 80));

    int top = pad + rowH + pad;
    int bottom = rc.bottom - statusH - pad;
    splitX_ = std::clamp(splitX_, Scale(hwnd_, 260), std::max(Scale(hwnd_, 260), (int)rc.right - Scale(hwnd_, 360)));
    MoveWindow(list_, pad, top, splitX_ - pad, bottom - top, TRUE);

    int vx = splitX_ + Scale(hwnd_, 5), vw = rc.right - vx - pad;
    int ctrlH = Scale(hwnd_, 28), infoH = Scale(hwnd_, 74);
    int ctrlY = bottom - ctrlH, infoY = ctrlY - gap - infoH;
    MoveWindow(video_, vx, top, vw, infoY - top, TRUE);
    MoveWindow(info_, vx, infoY, vw, infoH, TRUE);
    x = vx;
    y = ctrlY;
    rowH = ctrlH;
    int fixed = Scale(hwnd_, 90) * 3 + Scale(hwnd_, 70) + Scale(hwnd_, 120) + gap * 5;
    place(streams_, std::max(Scale(hwnd_, 120), vw - fixed), Scale(hwnd_, 300));
    place(btnNext_, Scale(hwnd_, 90));
    place(btnStop_, Scale(hwnd_, 70));
    place(btnMute_, Scale(hwnd_, 90));
    place(volume_, Scale(hwnd_, 120));
    place(btnFull_, Scale(hwnd_, 90));

    // Keep the last column filling the list.
    RECT lr;
    GetClientRect(list_, &lr);
    int used = 0;
    for (int i = 0; i < COL_NOW; ++i) used += ListView_GetColumnWidth(list_, i);
    ListView_SetColumnWidth(list_, COL_NOW, std::max(Scale(hwnd_, 80), (int)lr.right - used));
}

// ---- catalog / EPG loading ---------------------------------------------------

void MainWindow::LoadCatalogAsync(bool force) {
    if (catalogLoading_) return;
    scanner_.Cancel();
    scanner_.Join();
    if (catalogThread_.joinable()) catalogThread_.join();
    catalogLoading_ = true;
    progressText_.clear();
    InvalidateRect(video_, nullptr, FALSE);
    UpdateStatus();
    HWND h = hwnd_;
    auto imports = app_.settings.m3uImports;
    catalogThread_ = std::thread([this, h, force, imports] {
        auto* load = new CatalogLoad;
        load->catalog = LoadCatalog(
            force, load->fromCache, load->error,
            [h](const std::string& s) { PostMessageW(h, WM_APP_PROGRESS, 0, (LPARAM) new std::string(s)); },
            &shuttingDown_);
        for (auto& src : imports) {
            if (shuttingDown_) break;
            std::string text;
            if (StartsWith(ToLower(src), "http")) {
                PostMessageW(h, WM_APP_PROGRESS, 0, (LPARAM) new std::string("Downloading playlist " + src));
                HttpRequest rq;
                rq.url = src;
                rq.timeoutMs = 30000;
                rq.cancel = &shuttingDown_;
                auto res = HttpGet(rq);
                if (res.ok()) text = std::move(res.body);
                else Log("playlist %s failed: %d %s", src.c_str(), res.status, res.error.c_str());
            } else {
                ReadFileBytes(fs::path(Widen(src)), text);
            }
            if (!text.empty()) Log("playlist %s: %d streams", src.c_str(), ImportM3U(load->catalog, text));
        }
        PostMessageW(h, WM_APP_CATALOG, 0, (LPARAM)load);
    });
}

void MainWindow::OnCatalog(CatalogLoad* load) {
    std::unique_ptr<CatalogLoad> owner(load);
    catalogLoading_ = false;
    std::string playingId = current_ >= 0 ? app_.catalog->channels[current_].id : app_.settings.lastChannel;
    if (!load->catalog.channels.empty() || app_.catalog->channels.empty()) {
        app_.catalog = std::make_shared<Catalog>(std::move(load->catalog));
    }
    catalogFromCache_ = load->fromCache;
    catalogError_ = load->error;
    current_ = app_.catalog->FindChannel(playingId);
    if (current_ < 0) {
        player_.Stop();
        playState_ = PlayState::Idle;
        currentStream_ = -1;
    }
    FillFilterCombos();
    Refilter();
    FillStreamCombo();
    UpdateStatus();
    InvalidateRect(video_, nullptr, FALSE);
    InvalidateRect(info_, nullptr, FALSE);
    if (current_ >= 0) {
        auto it = std::find(app_.visible.begin(), app_.visible.end(), current_);
        if (it != app_.visible.end()) {
            int row = (int)(it - app_.visible.begin());
            ListView_SetItemState(list_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(list_, row, FALSE);
        }
    }
    if (app_.guide) SendMessageW(app_.guide, WM_APP_GUIDE_REFRESH, 0, 0);
    LoadEpgAsync();
}

void MainWindow::LoadEpgAsync() {
    if (epgLoading_) return;
    if (epgThread_.joinable()) epgThread_.join();
    epgLoading_ = true;
    UpdateStatus();
    HWND h = hwnd_;
    auto sources = app_.settings.xmltvSources;
    epgThread_ = std::thread([this, h, sources] {
        auto* load = new EpgLoad;
        load->store = LoadEpg(sources, load->log, &shuttingDown_);
        PostMessageW(h, WM_APP_EPG, 0, (LPARAM)load);
    });
}

void MainWindow::FillFilterCombos() {
    auto& cat = *app_.catalog;
    std::set<std::string> countries, categories;
    std::map<std::string, int> languages;  // code -> channel count
    for (auto& ch : cat.channels) {
        if (!ch.country.empty()) countries.insert(ch.country);
        for (auto& c : ch.categories) categories.insert(c);
        for (auto& l : ch.languages) ++languages[l];
    }
    countryCodes_.assign(countries.begin(), countries.end());
    std::sort(countryCodes_.begin(), countryCodes_.end(), [&](auto& a, auto& b) {
        auto na = cat.countries.count(a) ? cat.countries.at(a) : a;
        auto nb = cat.countries.count(b) ? cat.countries.at(b) : b;
        return na < nb;
    });
    categoryIds_.assign(categories.begin(), categories.end());

    SendMessageW(country_, CB_RESETCONTENT, 0, 0);
    SendMessageW(country_, CB_ADDSTRING, 0, (LPARAM)L"All countries");
    int sel = 0;
    for (size_t i = 0; i < countryCodes_.size(); ++i) {
        auto& code = countryCodes_[i];
        std::string label = cat.countries.count(code) ? cat.countries.at(code) : code;
        SendMessageW(country_, CB_ADDSTRING, 0, (LPARAM)Widen(label).c_str());
        if (code == app_.settings.country) sel = (int)i + 1;
    }
    SendMessageW(country_, CB_SETCURSEL, sel, 0);

    SendMessageW(category_, CB_RESETCONTENT, 0, 0);
    SendMessageW(category_, CB_ADDSTRING, 0, (LPARAM)L"All categories");
    sel = 0;
    for (size_t i = 0; i < categoryIds_.size(); ++i) {
        auto& id = categoryIds_[i];
        std::string label = cat.categories.count(id) ? cat.categories.at(id) : id;
        SendMessageW(category_, CB_ADDSTRING, 0, (LPARAM)Widen(label).c_str());
        if (id == app_.settings.category) sel = (int)i + 1;
    }
    SendMessageW(category_, CB_SETCURSEL, sel, 0);

    // Languages: sorted by name, labelled with how many channels speak them.
    languageCodes_.clear();
    for (auto& [code, n] : languages) languageCodes_.push_back(code);
    auto langName = [&](const std::string& code) {
        auto it = cat.languages.find(code);
        return it != cat.languages.end() && !it->second.empty() ? it->second : code;
    };
    std::sort(languageCodes_.begin(), languageCodes_.end(),
              [&](auto& a, auto& b) { return _stricmp(langName(a).c_str(), langName(b).c_str()) < 0; });
    SendMessageW(language_, CB_RESETCONTENT, 0, 0);
    SendMessageW(language_, CB_ADDSTRING, 0, (LPARAM)L"All languages");
    sel = 0;
    for (size_t i = 0; i < languageCodes_.size(); ++i) {
        auto& code = languageCodes_[i];
        std::string label = langName(code) + " (" + WithCommas((long long)languages[code]) + ")";
        SendMessageW(language_, CB_ADDSTRING, 0, (LPARAM)Widen(label).c_str());
        if (code == app_.settings.language) sel = (int)i + 1;
    }
    SendMessageW(language_, CB_SETCURSEL, sel, 0);
}

std::vector<int> MainWindow::FilteredChannels(bool byStatus) const {
    auto& cat = *app_.catalog;
    wchar_t buf[256];
    GetWindowTextW(search_, buf, (int)std::size(buf));
    std::string q = Trim(Narrow(buf));
    // Filters come from settings (restored at startup, updated by the controls), so a
    // filter that matches nothing in this catalog is ignored rather than forgotten.
    auto has = [](const std::vector<std::string>& v, const std::string& x) {
        return std::find(v.begin(), v.end(), x) != v.end();
    };
    const auto& s = app_.settings;
    std::string country = has(countryCodes_, s.country) ? s.country : "";
    std::string category = has(categoryIds_, s.category) ? s.category : "";
    std::string language = has(languageCodes_, s.language) ? s.language : "";

    std::vector<int> out;
    for (int i = 0; i < (int)cat.channels.size(); ++i) {
        auto& ch = cat.channels[i];
        if (!country.empty() && ch.country != country) continue;
        if (!category.empty() && !has(ch.categories, category)) continue;
        if (!language.empty() && !std::binary_search(ch.languages.begin(), ch.languages.end(), language)) continue;
        if (s.favoritesOnly && !s.favorites.count(ch.id)) continue;
        if (!q.empty() && !IContains(ch.name, q) && !IContains(ch.id, q)) continue;
        if (byStatus && (s.onlineOnly || s.hideOffline)) {
            auto st = app_.StateOf(i).status;
            if (s.onlineOnly && st != StreamStatus::Online) continue;
            if (st == StreamStatus::Offline && i != current_) continue;
        }
        out.push_back(i);
    }
    return out;
}

void MainWindow::Refilter() {
    auto& cat = *app_.catalog;
    int keepSel = SelectedChannel();
    app_.visible = FilteredChannels(true);
    std::stable_sort(app_.visible.begin(), app_.visible.end(), [&](int a, int b) {
        return _stricmp(cat.channels[a].name.c_str(), cat.channels[b].name.c_str()) < 0;
    });
    ListView_SetItemCountEx(list_, (int)app_.visible.size(), LVSICF_NOSCROLL);
    ListView_SetItemState(list_, -1, 0, LVIS_SELECTED);
    if (keepSel >= 0) {
        auto it = std::find(app_.visible.begin(), app_.visible.end(), keepSel);
        if (it != app_.visible.end())
            ListView_SetItemState(list_, (int)(it - app_.visible.begin()), LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
    }
    InvalidateRect(list_, nullptr, FALSE);
    UpdateStatus();
    if (app_.guide) SendMessageW(app_.guide, WM_APP_GUIDE_REFRESH, 0, 0);
}

void MainWindow::UpdateStatus() {
    auto& cat = *app_.catalog;
    std::string p0;
    if (catalogLoading_) p0 = progressText_.empty() ? "Loading catalog..." : progressText_;
    else if (!catalogError_.empty() && cat.channels.empty()) p0 = catalogError_;
    else {
        p0 = WithCommas((long long)app_.visible.size()) + " of " + WithCommas((long long)cat.channels.size()) +
             " channels · " + WithCommas((long long)cat.streams.size()) + " streams";
        if (catalogFromCache_) p0 += " (offline: cached catalog)";
    }
    std::string p1;
    if (scanner_.Running())
        p1 = "Scanning " + WithCommas(scanner_.Done()) + " / " + WithCommas(scanner_.Total()) + " · " +
             WithCommas(scanOnline_.load()) + " online  (Scan › Cancel)";
    else p1 = lastScanSummary_.empty() ? (app_.scans.Empty() ? "Not scanned yet — press F5" : "Scan results loaded")
                                       : lastScanSummary_;
    std::string p2;
    if (app_.grabber.Running())
        p2 = "Grabbing guide " + std::to_string(app_.grabDone) + " / " + std::to_string(app_.grabTotal);
    else if (epgLoading_) p2 = "Loading guide...";
    else if (app_.epg->ChannelCount())
        p2 = "Guide: " + WithCommas((long long)app_.epg->ChannelCount()) + " channels, " +
             WithCommas((long long)app_.epg->ProgrammeCount()) + " programmes";
    else p2 = "No guide data (Guide › Grab)";
    SendMessageW(status_, SB_SETTEXTW, 0, (LPARAM)Widen(p0).c_str());
    SendMessageW(status_, SB_SETTEXTW, 1, (LPARAM)Widen(p1).c_str());
    SendMessageW(status_, SB_SETTEXTW, 2, (LPARAM)Widen(p2).c_str());
    EnableMenuItem(GetMenu(hwnd_), IDM_SCAN_CANCEL, scanner_.Running() ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(GetMenu(hwnd_), IDM_GRAB_CANCEL, app_.grabber.Running() ? MF_ENABLED : MF_GRAYED);
    SetWindowTextW(btnScan_, scanner_.Running() ? L"Cancel scan" : L"Scan (F5)");
}

// ---- scanning ---------------------------------------------------------------

void MainWindow::StartScan(int mode) {
    if (scanner_.Running()) return;
    auto& cat = *app_.catalog;
    std::vector<int> idx;
    int64_t now = NowUnix();
    if (mode == 0) {
        // Everything the filters select, including channels hidden only for being offline or
        // unscanned: with "Online only" on, an unscanned list is empty until it is scanned.
        for (int c : scanOnly_.empty() ? FilteredChannels(false) : scanOnly_)
            for (int s : cat.channels[c].streams) idx.push_back(s);
    } else {
        for (int s = 0; s < (int)cat.streams.size(); ++s) {
            if (mode == 2) {
                auto r = app_.scans.Get(cat.streams[s].url);
                if (r.status != StreamStatus::Unscanned && now - r.checkedAt < kStaleAfterSec) continue;
            }
            idx.push_back(s);
        }
    }
    if (idx.empty()) {
        lastScanSummary_ = "Nothing to scan";
        UpdateStatus();
        return;
    }
    if (mode == 1 && idx.size() > 3000) {
        auto msg = L"Scan all " + Widen(WithCommas((long long)idx.size())) +
                   L" streams? This takes several minutes. You can keep watching while it runs.";
        if (MessageBoxW(hwnd_, msg.c_str(), L"IPTV Viewer", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;
    }
    scanOnline_ = 0;
    HWND h = hwnd_;
    auto catalog = app_.catalog;  // keep alive for the scan
    scanner_.Start(
        &catalog->streams, std::move(idx), app_.settings.scanConcurrency, app_.settings.scanTimeoutMs,
        [this, catalog](int s, const ScanRecord& r) {
            app_.scans.Put(catalog->streams[s].url, r);
            if (r.status == StreamStatus::Online) ++scanOnline_;
        },
        [h, catalog](bool cancelled) { PostMessageW(h, WM_APP_SCAN_DONE, cancelled, 0); });
    SetTimer(hwnd_, TIMER_SCAN_REFRESH, 500, nullptr);
    UpdateStatus();
}

void MainWindow::ScanChannel(int c) {
    if (scanner_.Running()) return;
    scanOnly_ = {c};
    StartScan(0);
    scanOnly_.clear();
}

// ---- playback ---------------------------------------------------------------

void MainWindow::PlayChannel(int c) {
    if (c < 0 || c >= (int)app_.catalog->channels.size()) return;
    current_ = c;
    app_.settings.lastChannel = app_.catalog->channels[c].id;
    SettingsChanged();
    ranked_ = app_.RankedStreams(c);
    tried_.clear();
    FillStreamCombo();
    if (ranked_.empty()) {
        playState_ = PlayState::Failed;
        playMessage_ = "This channel has no streams.";
    } else {
        PlayStream(ranked_[0]);
    }
    InvalidateRect(info_, nullptr, FALSE);
    InvalidateRect(list_, nullptr, FALSE);
    SetWindowTextW(hwnd_, (Widen(app_.catalog->channels[c].name) + L" — IPTV Viewer").c_str());
}

void MainWindow::PlayStream(int s) {
    currentStream_ = s;
    tried_.insert(s);
    playState_ = PlayState::Opening;
    playStart_ = GetTickCount64();
    player_.Play(app_.catalog->streams[s], app_.settings.bufferMs);
    for (int i = 0; i < (int)ranked_.size(); ++i)
        if (ranked_[i] == s) SendMessageW(streams_, CB_SETCURSEL, i, 0);
    InvalidateRect(video_, nullptr, FALSE);
    InvalidateRect(info_, nullptr, FALSE);
}

void MainWindow::Failover(const std::string& reason) {
    if (currentStream_ >= 0) {
        ScanRecord r;
        r.status = StreamStatus::Offline;
        r.reason = reason;
        r.checkedAt = NowUnix();
        app_.scans.Put(app_.catalog->streams[currentStream_].url, r);
        Log("playback failed (%s): %s", reason.c_str(), app_.catalog->streams[currentStream_].url.c_str());
    }
    for (int s : ranked_) {
        if (!tried_.count(s)) {
            PlayStream(s);
            FillStreamCombo();
            return;
        }
    }
    player_.Stop();
    playState_ = PlayState::Failed;
    playMessage_ = "Stream unavailable (" + reason + ").\n" +
                   (ranked_.size() > 1 ? "All " + std::to_string(ranked_.size()) + " streams for this channel failed."
                                       : std::string("This channel has no other streams."));
    FillStreamCombo();
    InvalidateRect(video_, nullptr, FALSE);
    InvalidateRect(info_, nullptr, FALSE);
    InvalidateRect(list_, nullptr, FALSE);
}

void MainWindow::FillStreamCombo() {
    SendMessageW(streams_, CB_RESETCONTENT, 0, 0);
    if (current_ < 0) return;
    if (ranked_.empty()) ranked_ = app_.RankedStreams(current_);
    for (int i = 0; i < (int)ranked_.size(); ++i) {
        auto& st = app_.catalog->streams[ranked_[i]];
        auto r = app_.scans.Get(st.url);
        std::wstring label = std::to_wstring(i + 1) + L". ";
        label += Widen(st.quality.empty() ? (st.feed.empty() ? "stream" : st.feed) : st.quality);
        label += L"  — ";
        label += StatusWord(r.status);
        if (r.status == StreamStatus::Online && r.latencyMs) label += L" " + std::to_wstring(r.latencyMs) + L" ms";
        if (!r.reason.empty()) label += L" (" + Widen(r.reason) + L")";
        for (auto& l : st.labels) label += L" [" + Widen(l) + L"]";
        SendMessageW(streams_, CB_ADDSTRING, 0, (LPARAM)label.c_str());
        if (ranked_[i] == currentStream_) SendMessageW(streams_, CB_SETCURSEL, i, 0);
    }
}

void MainWindow::OnPlayerEvent(PlayerEvent e, LPARAM gen) {
    if (gen != player_.Generation()) return;  // stale event from previous media
    switch (e) {
        case PlayerEvent::Playing:
            if (playState_ != PlayState::Playing && currentStream_ >= 0) {
                ScanRecord r;
                r.status = StreamStatus::Online;
                r.checkedAt = NowUnix();
                r.latencyMs = (int)(GetTickCount64() - playStart_);
                auto old = app_.scans.Get(app_.catalog->streams[currentStream_].url);
                if (old.status == StreamStatus::Online && old.latencyMs) r.latencyMs = old.latencyMs;
                app_.scans.Put(app_.catalog->streams[currentStream_].url, r);
                FillStreamCombo();
                InvalidateRect(list_, nullptr, FALSE);
            }
            playState_ = PlayState::Playing;
            break;
        case PlayerEvent::Buffering: break;
        case PlayerEvent::Error: Failover("playback error"); return;
        case PlayerEvent::Ended: Failover("stream ended"); return;
        case PlayerEvent::Stopped: break;
    }
    InvalidateRect(video_, nullptr, FALSE);
    InvalidateRect(info_, nullptr, FALSE);
}

// ---- misc actions -------------------------------------------------------------

int MainWindow::SelectedChannel() const {
    int row = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    return row >= 0 && row < (int)app_.visible.size() ? app_.visible[row] : -1;
}

void MainWindow::ToggleFavorite(int c) {
    if (c < 0) return;
    auto& id = app_.catalog->channels[c].id;
    if (!app_.settings.favorites.erase(id)) app_.settings.favorites.insert(id);
    app_.settings.Save();
    if (Button_GetCheck(favs_) == BST_CHECKED) Refilter();
    else InvalidateRect(list_, nullptr, FALSE);
}

void MainWindow::SettingsChanged() {
    // Coalesce bursts (volume drags, rapid filter changes) into one write shortly after.
    SetTimer(hwnd_, TIMER_SAVE, 400, nullptr);
}

void MainWindow::SyncMenuChecks() {
    HMENU menu = GetMenu(hwnd_);
    if (!menu) return;
    CheckMenuItem(menu, IDM_HIDE_OFFLINE, app_.settings.hideOffline ? MF_CHECKED : MF_UNCHECKED);
    // Find the Buffer submenu (the popup holding IDM_BUFFER_FIRST) and fill it from the presets.
    for (int top = 0; top < GetMenuItemCount(menu); ++top) {
        HMENU sub = GetSubMenu(menu, top);
        for (int i = 0; sub && i < GetMenuItemCount(sub); ++i) {
            HMENU buf = GetSubMenu(sub, i);
            if (!buf || GetMenuItemCount(buf) < 1) continue;
            UINT first = GetMenuItemID(buf, 0);
            if (first < IDM_BUFFER_FIRST || first > IDM_BUFFER_LAST) continue;
            while (GetMenuItemCount(buf) > 0) DeleteMenu(buf, 0, MF_BYPOSITION);
            int checked = -1;
            for (int k = 0; k < (int)std::size(kBufferPresets); ++k) {
                AppendMenuW(buf, MF_STRING, IDM_BUFFER_FIRST + k, kBufferPresets[k].label);
                if (kBufferPresets[k].ms == app_.settings.bufferMs) checked = k;
            }
            if (checked >= 0)
                CheckMenuRadioItem(buf, IDM_BUFFER_FIRST, IDM_BUFFER_FIRST + (int)std::size(kBufferPresets) - 1,
                                   IDM_BUFFER_FIRST + checked, MF_BYCOMMAND);
            return;
        }
    }
}

void MainWindow::SetBuffer(int ms) {
    app_.settings.bufferMs = ms;
    SyncMenuChecks();
    SettingsChanged();
    // Apply now: restart the current stream with the new buffer.
    if (current_ >= 0 && currentStream_ >= 0 && playState_ != PlayState::Idle) {
        tried_.clear();
        PlayStream(currentStream_);
    }
}

void MainWindow::ToggleFullscreen() {
    if (!fullscreen_) {
        GetWindowPlacement(hwnd_, &savedPlacement_);
        savedStyle_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        fullscreen_ = true;
        for (HWND c : {search_, country_, category_, language_, online_, favs_, btnScan_, btnGuide_, list_, info_, streams_,
                       btnStop_, btnMute_, volume_, btnFull_, btnNext_, status_})
            ShowWindow(c, SW_HIDE);
        SetMenu(hwnd_, nullptr);
        SetWindowLongPtrW(hwnd_, GWL_STYLE, (savedStyle_ & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);

        // Exit button: a rounded pill, "(x) Exit full screen  Esc", at the top centre.
        const wchar_t* label = L"Exit full screen";
        const wchar_t* key = L"Esc";
        HDC dc = GetDC(hwnd_);
        HGDIOBJ old = SelectObject(dc, big_);
        SIZE ls{}, ks{};
        GetTextExtentPoint32W(dc, label, (int)wcslen(label), &ls);
        SelectObject(dc, font_);
        GetTextExtentPoint32W(dc, key, (int)wcslen(key), &ks);
        SelectObject(dc, old);
        ReleaseDC(hwnd_, dc);
        int h = Scale(hwnd_, 52), pad = Scale(hwnd_, 10), circle = h - 2 * pad;
        int w = pad + circle + Scale(hwnd_, 12) + ls.cx + Scale(hwnd_, 14) + ks.cx + Scale(hwnd_, 12) + pad + Scale(hwnd_, 6);
        int x = (mi.rcMonitor.left + mi.rcMonitor.right - w) / 2, y = mi.rcMonitor.top + Scale(hwnd_, 18);
        exitBar_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE, L"IPTVExitBar", L"Exit full screen",
                                   WS_POPUP, x, y, w, h, hwnd_, nullptr, inst_, this);
        if (exitBar_) {
            SetLayeredWindowAttributes(exitBar_, 0, 230, LWA_ALPHA);
            SetWindowRgn(exitBar_, CreateRoundRectRgn(0, 0, w + 1, h + 1, h, h), FALSE);
            ShowWindow(exitBar_, SW_SHOWNOACTIVATE);
        }
        exitBarUntil_ = GetTickCount64() + 3500;  // announce how to leave, then get out of the way
        exitBarHot_ = false;
        escWasDown_ = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        SetTimer(hwnd_, TIMER_FULLSCREEN, 100, nullptr);
    } else {
        fullscreen_ = false;
        KillTimer(hwnd_, TIMER_FULLSCREEN);
        if (exitBar_) DestroyWindow(exitBar_);
        exitBar_ = nullptr;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, savedStyle_);
        SetMenu(hwnd_, LoadMenuW(inst_, MAKEINTRESOURCEW(IDR_MENU)));
        SyncMenuChecks();
        for (HWND c : {search_, country_, category_, language_, online_, favs_, btnScan_, btnGuide_, list_, info_, streams_,
                       btnStop_, btnMute_, volume_, btnFull_, btnNext_, status_})
            ShowWindow(c, SW_SHOW);
        SetWindowPlacement(hwnd_, &savedPlacement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        UpdateStatus();
    }
    Layout();
}

void MainWindow::UpdateExitBar() {
    if (!fullscreen_) return;
    // Is IPTV Viewer the app in front? (The video surface belongs to libVLC's own thread, so
    // check the process rather than a specific window.)
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    bool active = pid == GetCurrentProcessId();

    // Esc. Polled as well as handled in the message loop: once the video has been clicked,
    // keyboard focus can sit in libVLC's window, whose keys never reach our message loop.
    // Esc that closes an open menu (such as the right-click menu) is not "leave full screen".
    GUITHREADINFO gti{sizeof gti};
    bool inMenu = GetGUIThreadInfo(GetCurrentThreadId(), &gti) && (gti.flags & GUI_INMENUMODE);
    bool escDown = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    bool escPressed = active && !inMenu && escDown && !escWasDown_;
    escWasDown_ = escDown;
    if (escPressed) {
        ToggleFullscreen();
        return;
    }
    if (!exitBar_) return;

    POINT pt;
    GetCursorPos(&pt);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    RECT bar;
    GetWindowRect(exitBar_, &bar);
    bool over = PtInRect(&bar, pt) != FALSE;
    bool nearTop = active && PtInRect(&mi.rcMonitor, pt) && pt.y < mi.rcMonitor.top + Scale(hwnd_, 120);
    ULONGLONG now = GetTickCount64();
    if (over || nearTop) exitBarUntil_ = std::max(exitBarUntil_, now + 1500);

    bool show = now < exitBarUntil_;
    if (show != (IsWindowVisible(exitBar_) != FALSE)) ShowWindow(exitBar_, show ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (over != exitBarHot_) {
        exitBarHot_ = over;
        InvalidateRect(exitBar_, nullptr, FALSE);
    }
}

LRESULT CALLBACK MainWindow::ExitBarProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)lp)->lpCreateParams);
    auto* self = (MainWindow*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;  // clicking it must not pull focus off the video
        case WM_LBUTTONUP:
            if (self) PostMessageW(self->hwnd_, WM_COMMAND, IDM_FULLSCREEN, 0);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC wdc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            int w = rc.right, ht = rc.bottom;
            HDC dc = CreateCompatibleDC(wdc);
            HBITMAP bmp = CreateCompatibleBitmap(wdc, w, ht);
            HGDIOBJ oldBmp = SelectObject(dc, bmp);

            bool hot = self && self->exitBarHot_;
            HBRUSH bg = CreateSolidBrush(hot ? RGB(58, 58, 58) : RGB(30, 30, 30));
            FillRect(dc, &rc, bg);
            DeleteObject(bg);

            int pad = Scale(h, 10), d = ht - 2 * pad;
            RECT circle{pad, pad, pad + d, pad + d};
            // Circle: red when hovered, outlined otherwise.
            HPEN pen = CreatePen(PS_SOLID, std::max(2, Scale(h, 2)), RGB(235, 235, 235));
            HBRUSH fill = hot ? CreateSolidBrush(RGB(196, 43, 28)) : (HBRUSH)GetStockObject(NULL_BRUSH);
            HGDIOBJ oldPen = SelectObject(dc, pen), oldBrush = SelectObject(dc, fill);
            Ellipse(dc, circle.left, circle.top, circle.right, circle.bottom);
            int inset = d * 3 / 10;  // the X sits inside the circle
            MoveToEx(dc, circle.left + inset, circle.top + inset, nullptr);
            LineTo(dc, circle.right - inset, circle.bottom - inset);
            MoveToEx(dc, circle.right - inset - 1, circle.top + inset, nullptr);
            LineTo(dc, circle.left + inset - 1, circle.bottom - inset);
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
            DeleteObject(pen);
            if (hot) DeleteObject(fill);

            SetBkMode(dc, TRANSPARENT);
            RECT tr{circle.right + Scale(h, 12), 0, w, ht};
            if (self) SelectObject(dc, self->big_);
            SetTextColor(dc, RGB(240, 240, 240));
            DrawTextW(dc, L"Exit full screen", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            // "Esc" as a key cap on the right.
            if (self) SelectObject(dc, self->font_);
            SIZE ks{};
            GetTextExtentPoint32W(dc, L"Esc", 3, &ks);
            int kw = ks.cx + Scale(h, 12), kh = ks.cy + Scale(h, 6);
            RECT key{w - pad - Scale(h, 6) - kw, (ht - kh) / 2, w - pad - Scale(h, 6), (ht - kh) / 2 + kh};
            HPEN kp = CreatePen(PS_SOLID, 1, RGB(150, 150, 150));
            oldPen = SelectObject(dc, kp);
            oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            RoundRect(dc, key.left, key.top, key.right, key.bottom, Scale(h, 6), Scale(h, 6));
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
            DeleteObject(kp);
            SetTextColor(dc, RGB(190, 190, 190));
            DrawTextW(dc, L"Esc", -1, &key, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            BitBlt(wdc, 0, 0, w, ht, dc, 0, 0, SRCCOPY);
            SelectObject(dc, oldBmp);
            DeleteObject(bmp);
            DeleteDC(dc);
            EndPaint(h, &ps);
            return 0;
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void MainWindow::ShowVideoMenu(POINT pt) {
    bool playing = playState_ != PlayState::Idle;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_FULLSCREEN, fullscreen_ ? L"E&xit full screen\tEsc" : L"&Full screen\tF11");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (player_.Muted() ? MF_CHECKED : 0), IDM_MUTE, L"&Mute\tCtrl+M");
    AppendMenuW(m, MF_STRING | (playing ? 0 : MF_GRAYED), IDM_NEXT_STREAM, L"&Next stream\tCtrl+N");
    AppendMenuW(m, MF_STRING | (playing ? 0 : MF_GRAYED), IDM_STOP, L"&Stop\tCtrl+S");
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(m);
}

void MainWindow::ShowListMenu(POINT pt) {
    int c = SelectedChannel();
    if (c < 0) return;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_CTX_PLAY, L"&Play");
    AppendMenuW(m, MF_STRING, IDM_CTX_FAV,
                app_.settings.favorites.count(app_.catalog->channels[c].id) ? L"Remove from &favorites"
                                                                            : L"Add to &favorites");
    AppendMenuW(m, MF_STRING | (scanner_.Running() ? MF_GRAYED : 0), IDM_CTX_SCAN, L"&Scan this channel");
    AppendMenuW(m, MF_STRING, IDM_CTX_COPY, L"&Copy stream URL");
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(m);
}

void MainWindow::OpenGuide() {
    if (!app_.guide) app_.guide = CreateGuideWindow(inst_, hwnd_, &app_);
    if (app_.guide) {
        ShowWindow(app_.guide, SW_SHOW);
        SetForegroundWindow(app_.guide);
    }
}

void MainWindow::ImportPlaylist(const std::string& source) {
    auto& v = app_.settings.m3uImports;
    if (std::find(v.begin(), v.end(), source) == v.end()) v.push_back(source);
    app_.settings.Save();
    LoadCatalogAsync(false);
}

// ---- message handling ---------------------------------------------------------

void MainWindow::OnCommand(int id, int code) {
    switch (id) {
        case IDC_SEARCH:
            if (code == EN_CHANGE) SetTimer(hwnd_, TIMER_SEARCH, 200, nullptr);
            return;
        case IDC_COUNTRY:
        case IDC_CATEGORY:
        case IDC_LANGUAGE:
            if (code == CBN_SELCHANGE) {
                HWND combo = id == IDC_COUNTRY ? country_ : id == IDC_CATEGORY ? category_ : language_;
                auto& codes = id == IDC_COUNTRY ? countryCodes_ : id == IDC_CATEGORY ? categoryIds_ : languageCodes_;
                auto& target = id == IDC_COUNTRY    ? app_.settings.country
                               : id == IDC_CATEGORY ? app_.settings.category
                                                    : app_.settings.language;
                int i = (int)SendMessageW(combo, CB_GETCURSEL, 0, 0);
                target = i > 0 && i <= (int)codes.size() ? codes[i - 1] : "";
                SettingsChanged();
                Refilter();
            }
            return;
        case IDC_ONLINE:
        case IDC_FAVS:
            if (code == BN_CLICKED) {
                app_.settings.onlineOnly = Button_GetCheck(online_) == BST_CHECKED;
                app_.settings.favoritesOnly = Button_GetCheck(favs_) == BST_CHECKED;
                SettingsChanged();
                Refilter();
            }
            return;
        case IDC_STREAMS:
            if (code == CBN_SELCHANGE) {
                int i = (int)SendMessageW(streams_, CB_GETCURSEL, 0, 0);
                if (i >= 0 && i < (int)ranked_.size()) {
                    tried_.clear();
                    PlayStream(ranked_[i]);
                }
            }
            return;
        case IDC_BTN_SCAN:
            if (scanner_.Running()) scanner_.Cancel();
            else StartScan(0);
            return;
        case IDC_BTN_GUIDE:
        case IDM_GUIDE: OpenGuide(); return;
        case IDC_BTN_STOP:
        case IDM_STOP:
            player_.Stop();
            playState_ = PlayState::Idle;
            InvalidateRect(video_, nullptr, FALSE);
            InvalidateRect(info_, nullptr, FALSE);
            return;
        case IDC_BTN_NEXT:
        case IDM_NEXT_STREAM:
            if (current_ >= 0 && ranked_.size() > 1) {
                auto it = std::find(ranked_.begin(), ranked_.end(), currentStream_);
                size_t i = it == ranked_.end() ? 0 : (size_t)(it - ranked_.begin() + 1) % ranked_.size();
                tried_.clear();
                PlayStream(ranked_[i]);
            }
            return;
        case IDC_BTN_MUTE:
        case IDM_MUTE:
            player_.SetMute(!player_.Muted());
            SetWindowTextW(btnMute_, player_.Muted() ? L"Unmute" : L"Mute");
            return;
        case IDC_BTN_FULL:
        case IDM_FULLSCREEN: ToggleFullscreen(); return;
        case IDM_FOCUS_SEARCH:
            if (fullscreen_) ToggleFullscreen();
            SetFocus(search_);
            SendMessageW(search_, EM_SETSEL, 0, -1);
            return;
        case IDM_IMPORT_FILE: {
            auto f = OpenFileDialog(hwnd_, L"Playlists (*.m3u;*.m3u8)\0*.m3u;*.m3u8\0All files\0*.*\0");
            if (!f.empty()) ImportPlaylist(Narrow(f));
            return;
        }
        case IDM_IMPORT_URL: {
            std::wstring url;
            if (InputBox(hwnd_, L"Import playlist", L"M3U playlist URL:", url) && !Trim(Narrow(url)).empty())
                ImportPlaylist(Trim(Narrow(url)));
            return;
        }
        case IDM_REFRESH: LoadCatalogAsync(true); return;
        case IDM_EXIT: PostMessageW(hwnd_, WM_CLOSE, 0, 0); return;
        case IDM_SCAN_VISIBLE: StartScan(0); return;
        case IDM_SCAN_ALL: StartScan(1); return;
        case IDM_SCAN_STALE: StartScan(2); return;
        case IDM_SCAN_CANCEL: scanner_.Cancel(); return;
        case IDM_HIDE_OFFLINE:
            app_.settings.hideOffline = !app_.settings.hideOffline;
            SyncMenuChecks();
            SettingsChanged();
            Refilter();
            return;
        case IDM_GRAB:
            OpenGuide();
            app_.StartGrab();
            UpdateStatus();
            return;
        case IDM_GRAB_CANCEL: app_.CancelGrab(); return;
        case IDM_RELOAD_EPG: LoadEpgAsync(); return;
        case IDM_SOURCES: {
            auto before = app_.settings.xmltvSources;
            DialogBoxParamW(inst_, MAKEINTRESOURCEW(IDD_SOURCES), hwnd_, SourcesProc,
                            (LPARAM)&app_.settings.xmltvSources);
            if (before != app_.settings.xmltvSources) {
                app_.settings.Save();
                LoadEpgAsync();
            }
            return;
        }
        case IDM_OPEN_DATA:
            ShellExecuteW(hwnd_, L"open", DataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        case IDM_ABOUT: {
            DialogBoxParamW(
                inst_, MAKEINTRESOURCEW(IDD_ABOUT), hwnd_,
                [](HWND d, UINT m, WPARAM w, LPARAM) -> INT_PTR {
                    if (m == WM_INITDIALOG) {
                        SetDlgItemTextW(
                            d, IDC_ABOUT_TEXT,
                            L"IPTV Viewer 1.0\n\nPlayback: libVLC 3 (VideoLAN, LGPL-2.1).\n"
                            L"Channels and streams: iptv-org/iptv, iptv-org/database via iptv-org/api.\n"
                            L"TV guide: iptv-org/epg grabber (bundled with Node.js).\n\n"
                            L"Streams are third-party links; availability and legality vary by region.");
                        return TRUE;
                    }
                    if (m == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) {
                        EndDialog(d, 0);
                        return TRUE;
                    }
                    return FALSE;
                },
                0);
            return;
        }
        case IDM_CTX_PLAY: PlayChannel(SelectedChannel()); return;
        default:
            if (id >= IDM_BUFFER_FIRST && id < IDM_BUFFER_FIRST + (int)std::size(kBufferPresets))
                SetBuffer(kBufferPresets[id - IDM_BUFFER_FIRST].ms);
            return;
        case IDM_CTX_FAV: ToggleFavorite(SelectedChannel()); return;
        case IDM_CTX_SCAN: ScanChannel(SelectedChannel()); return;
        case IDM_CTX_COPY: {
            int c = SelectedChannel();
            if (c < 0 || app_.catalog->channels[c].streams.empty()) return;
            int s = (c == current_ && currentStream_ >= 0) ? currentStream_ : app_.RankedStreams(c)[0];
            std::wstring url = Widen(app_.catalog->streams[s].url);
            if (OpenClipboard(hwnd_)) {
                EmptyClipboard();
                size_t bytes = (url.size() + 1) * sizeof(wchar_t);
                if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                    memcpy(GlobalLock(g), url.c_str(), bytes);
                    GlobalUnlock(g);
                    if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
                }
                CloseClipboard();
            }
            return;
        }
    }
}

LRESULT MainWindow::OnNotify(NMHDR* nm) {
    if (nm->hwndFrom != list_) return 0;
    switch (nm->code) {
        case LVN_GETDISPINFOW: {
            auto* di = (NMLVDISPINFOW*)nm;
            if (!(di->item.mask & LVIF_TEXT) || di->item.iItem >= (int)app_.visible.size()) return 0;
            int c = app_.visible[di->item.iItem];
            auto& ch = app_.catalog->channels[c];
            std::wstring text;
            switch (di->item.iSubItem) {
                case COL_FAV: text = app_.settings.favorites.count(ch.id) ? L"★" : L"☆"; break;
                case COL_STATUS: text = L"●"; break;
                case COL_NAME: text = (c == current_ ? L"▶ " : L"") + Widen(ch.name); break;
                case COL_COUNTRY: text = Widen(ch.country); break;
                case COL_NOW: {
                    const Programme *cur, *next;
                    if (app_.epg->NowNext(ch.id, NowUnix(), &cur, &next) && cur) text = Widen(cur->title);
                    break;
                }
            }
            wcsncpy_s(di->item.pszText, di->item.cchTextMax, text.c_str(), _TRUNCATE);
            return 0;
        }
        case LVN_GETINFOTIPW: {
            auto* tip = (NMLVGETINFOTIPW*)nm;
            if (tip->iItem >= (int)app_.visible.size()) return 0;
            int c = app_.visible[tip->iItem];
            auto& ch = app_.catalog->channels[c];
            auto st = app_.StateOf(c);
            std::wstring t = Widen(ch.name) + L"\n" + Widen(ch.id) + L"\n" + std::to_wstring(ch.streams.size()) +
                             L" stream(s), " + StatusWord(st.status) + (st.stale ? L" (stale)" : L"");
            if (st.status == StreamStatus::Online) t += L", " + std::to_wstring(st.bestLatency) + L" ms";
            const Programme *cur, *next;
            if (app_.epg->NowNext(ch.id, NowUnix(), &cur, &next)) {
                if (cur) t += L"\nNow: " + Widen(cur->title);
                if (next) t += L"\nNext " + Widen(App::FormatTime(next->start)) + L": " + Widen(next->title);
            }
            wcsncpy_s(tip->pszText, tip->cchTextMax, t.c_str(), _TRUNCATE);
            return 0;
        }
        case NM_CUSTOMDRAW: {
            auto* cd = (NMLVCUSTOMDRAW*)nm;
            switch (cd->nmcd.dwDrawStage) {
                case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW;
                case CDDS_ITEMPREPAINT: return CDRF_NOTIFYSUBITEMDRAW;
                case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
                    int row = (int)cd->nmcd.dwItemSpec;
                    cd->clrText = GetSysColor(COLOR_WINDOWTEXT);
                    if (row < (int)app_.visible.size()) {
                        int c = app_.visible[row];
                        if (cd->iSubItem == COL_STATUS) cd->clrText = StatusColor(app_.StateOf(c));
                        else if (cd->iSubItem == COL_FAV) cd->clrText = kStar;
                        else if (cd->iSubItem == COL_NOW) cd->clrText = RGB(100, 105, 115);
                    }
                    return CDRF_NEWFONT;
                }
            }
            return CDRF_DODEFAULT;
        }
        case NM_CLICK: {
            auto* ia = (NMITEMACTIVATE*)nm;
            if (ia->iItem >= 0 && ia->iSubItem == COL_FAV && ia->iItem < (int)app_.visible.size())
                ToggleFavorite(app_.visible[ia->iItem]);
            return 0;
        }
        case LVN_ITEMACTIVATE: {
            auto* ia = (NMITEMACTIVATE*)nm;
            if (ia->iItem >= 0 && ia->iItem < (int)app_.visible.size()) PlayChannel(app_.visible[ia->iItem]);
            return 0;
        }
        case NM_RCLICK: {
            POINT pt;
            GetCursorPos(&pt);
            ShowListMenu(pt);
            return 0;
        }
        case LVN_KEYDOWN: {
            auto* kd = (NMLVKEYDOWN*)nm;
            if (kd->wVKey == VK_SPACE) ToggleFavorite(SelectedChannel());
            return 0;
        }
    }
    return 0;
}

LRESULT MainWindow::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: OnCreate(); return 0;
        case WM_SIZE: Layout(); return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = (MINMAXINFO*)lp;
            mmi->ptMinTrackSize = {Scale(hwnd_, 1040), Scale(hwnd_, 540)};
            return 0;
        }
        case WM_DPICHANGED: {
            auto* r = (RECT*)lp;
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
            CreateFonts();
            Layout();
            return 0;
        }
        case WM_COMMAND: OnCommand(LOWORD(wp), HIWORD(wp)); return 0;
        case WM_NOTIFY: return OnNotify((NMHDR*)lp);
        case WM_HSCROLL:
            if ((HWND)lp == volume_) {
                app_.settings.volume = (int)SendMessageW(volume_, TBM_GETPOS, 0, 0);
                player_.SetVolume(app_.settings.volume);
                SettingsChanged();
            }
            return 0;
        case WM_SETCURSOR: {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd_, &pt);
            if (!fullscreen_ && (HWND)wp == hwnd_ && pt.x >= splitX_ && pt.x < splitX_ + Scale(hwnd_, 5)) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                return TRUE;
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            int x = GET_X_LPARAM(lp);
            if (!fullscreen_ && x >= splitX_ && x < splitX_ + Scale(hwnd_, 5)) {
                dragging_ = true;
                SetCapture(hwnd_);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (dragging_) {
                splitX_ = GET_X_LPARAM(lp);
                Layout();
            }
            return 0;
        case WM_LBUTTONUP:
            if (dragging_) {
                dragging_ = false;
                ReleaseCapture();
            }
            return 0;
        case WM_TIMER:
            switch (wp) {
                case TIMER_SEARCH:
                    KillTimer(hwnd_, TIMER_SEARCH);
                    Refilter();
                    break;
                case TIMER_SCAN_REFRESH:
                    // Every 2 s, refilter so channels found online appear (and dead ones go)
                    // while the scan runs; in between, just repaint the status dots.
                    if (++scanRefreshes_ % 4 == 0) Refilter();
                    else {
                        InvalidateRect(list_, nullptr, FALSE);
                        UpdateStatus();
                    }
                    break;
                case TIMER_TICK:
                    // A large buffer legitimately takes longer before the first frame.
                    if (playState_ == PlayState::Opening &&
                        GetTickCount64() - playStart_ > (ULONGLONG)std::max(15000, app_.settings.bufferMs + 10000))
                        Failover("timed out");
                    InvalidateRect(info_, nullptr, FALSE);
                    // Persist scan results (from scans and playback failures) every few seconds,
                    // so a crash or forced close loses little.
                    if (++ticks_ % 5 == 0) app_.scans.SaveIfDirty();
                    break;
                case TIMER_FULLSCREEN:
                    UpdateExitBar();
                    break;
                case TIMER_SAVE:
                    KillTimer(hwnd_, TIMER_SAVE);
                    app_.settings.Save();
                    break;
                case TIMER_AUTOGRAB: {
                    int hrs = app_.settings.grabEveryHours;
                    if (!hrs || app_.grabber.Running() || app_.catalog->channels.empty()) break;
                    if (app_.settings.favorites.empty() && app_.scans.Empty()) break;  // nothing sensible to grab
                    std::error_code ec;
                    auto p = GrabbedGuidePath();
                    bool due = !fs::exists(p, ec) ||
                               fs::file_time_type::clock::now() - fs::last_write_time(p, ec) > std::chrono::hours(hrs);
                    if (due) {
                        app_.StartGrab();
                        UpdateStatus();
                    }
                    break;
                }
            }
            return 0;
        case WM_APP_PROGRESS: {
            std::unique_ptr<std::string> s((std::string*)lp);
            progressText_ = *s;
            UpdateStatus();
            InvalidateRect(video_, nullptr, FALSE);
            return 0;
        }
        case WM_APP_CATALOG: OnCatalog((CatalogLoad*)lp); return 0;
        case WM_APP_SCAN_DONE: {
            KillTimer(hwnd_, TIMER_SCAN_REFRESH);
            scanner_.Join();
            app_.scans.SaveIfDirty();
            lastScanSummary_ = (wp ? "Scan cancelled: " : "Scan done: ") + WithCommas(scanner_.Done()) + " checked, " +
                               WithCommas(scanOnline_.load()) + " online";
            Refilter();
            if (current_ >= 0) FillStreamCombo();
            return 0;
        }
        case WM_APP_EPG: {
            std::unique_ptr<EpgLoad> load((EpgLoad*)lp);
            epgLoading_ = false;
            app_.epg = std::make_shared<EpgStore>(std::move(load->store));
            app_.grabLog += load->log;
            Log("epg loaded: %s", load->log.c_str());
            UpdateStatus();
            InvalidateRect(list_, nullptr, FALSE);
            InvalidateRect(info_, nullptr, FALSE);
            if (app_.guide) {
                SendMessageW(app_.guide, WM_APP_GUIDE_LOG, 0, 0);
                SendMessageW(app_.guide, WM_APP_GUIDE_REFRESH, 0, 0);
            }
            return 0;
        }
        case WM_APP_GRAB_LINE: {
            std::unique_ptr<std::string> line((std::string*)lp);
            static const std::regex prog(R"(\[(\d+)/(\d+)\])");
            std::smatch m;
            if (std::regex_search(*line, m, prog)) {
                app_.grabDone = std::stoi(m[1]);
                app_.grabTotal = std::stoi(m[2]);
            }
            app_.grabLog += *line + "\r\n";
            if (app_.grabLog.size() > 200000) app_.grabLog.erase(0, app_.grabLog.size() - 150000);
            if (app_.guide) SendMessageW(app_.guide, WM_APP_GUIDE_LOG, 0, 0);
            UpdateStatus();
            return 0;
        }
        case WM_APP_GRAB_DONE: {
            int code = (int)wp;
            app_.grabLog += code == 0 ? "Guide grab finished.\r\n"
                                      : "Guide grab " + std::string(code == 3 ? "cancelled" : "failed (exit " + std::to_string(code) + ")") +
                                            "; keeping the previous guide.\r\n";
            if (app_.guide) SendMessageW(app_.guide, WM_APP_GUIDE_LOG, 0, 0);
            if (code == 0) LoadEpgAsync();
            UpdateStatus();
            return 0;
        }
        case WM_APP_PLAY_CHANNEL:
            PlayChannel((int)wp);
            SetForegroundWindow(hwnd_);
            return 0;
        case WM_APP_PLAYER: OnPlayerEvent((PlayerEvent)wp, lp); return 0;
        case WM_CLOSE:
            shuttingDown_ = true;
            KillTimer(hwnd_, TIMER_SAVE);
            app_.settings.Save();
            scanner_.Cancel();
            app_.CancelGrab();
            player_.Stop();
            if (app_.guide) DestroyWindow(app_.guide);
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            player_.Shutdown();  // release libVLC while its window still exists
            scanner_.Join();
            app_.scans.SaveIfDirty();
            if (catalogThread_.joinable()) catalogThread_.join();
            if (epgThread_.joinable()) epgThread_.join();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace

int RunMainWindow(HINSTANCE inst, int show) {
    auto* w = new MainWindow(inst);  // lives until process exit (worker callbacks may reference it)
    return w->Run(show);
}

}  // namespace iptv
