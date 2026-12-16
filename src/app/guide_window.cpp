// TV guide window: channel x time grid (GDI, double-buffered), detail panel, grabber log.
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>

#include "app.h"
#include "util.h"

namespace iptv {
namespace {

enum : int { IDC_G_GRAB = 4001, IDC_G_CANCEL, IDC_G_ONLY, IDC_G_GRID, IDC_G_DETAIL, IDC_G_LOG, IDC_G_NOW };
constexpr UINT_PTR TIMER_NOWLINE = 1;

struct Guide {
    App* app = nullptr;
    HWND hwnd{}, grid{}, detail{}, log{}, btnGrab{}, btnCancel{}, chkOnly{}, btnNow{};
    HFONT font{}, bold{}, small{};
    std::shared_ptr<EpgStore> epg;  // snapshot kept alive while painting
    std::shared_ptr<Catalog> catalog;
    std::vector<int> rows;          // channel indices
    int64_t t0 = 0, t1 = 0;         // timeline range (unix)
    int scrollX = 0, scrollY = 0;   // px, rows
    int hoverRow = -1;
    int64_t hoverStart = 0;         // identifies hovered programme in its row

    int NameW() const { return Scale(hwnd, 190); }
    int HeaderH() const { return Scale(hwnd, 28); }
    int RowH() const { return Scale(hwnd, 40); }
    double PxPerSec() const { return Scale(hwnd, 300) / 3600.0; }  // 150 px per 30 min at 96 dpi
    int TimelineW() const { return (int)((t1 - t0) * PxPerSec()); }
    int XOf(int64_t t) const { return NameW() + (int)((t - t0) * PxPerSec()) - scrollX; }
    int64_t TimeAt(int x) const { return t0 + (int64_t)((x - NameW() + scrollX) / PxPerSec()); }

    const Programme* Hovered() const {
        if (hoverRow < 0 || hoverRow >= (int)rows.size()) return nullptr;
        auto* v = epg->Find(catalog->channels[rows[hoverRow]].id);
        if (!v) return nullptr;
        for (auto& p : *v)
            if (p.start == hoverStart) return &p;
        return nullptr;
    }
};

Guide* G(HWND h) { return (Guide*)GetWindowLongPtrW(h, GWLP_USERDATA); }

void UpdateScrollbars(Guide* g) {
    RECT rc;
    GetClientRect(g->grid, &rc);
    int visRows = std::max(1, (int)(rc.bottom - g->HeaderH()) / g->RowH());
    int maxY = std::max(0, (int)g->rows.size() - visRows);
    g->scrollY = std::clamp(g->scrollY, 0, maxY);
    SCROLLINFO si{sizeof si, SIF_ALL};
    si.nMin = 0;
    si.nMax = std::max(0, (int)g->rows.size() - 1);
    si.nPage = visRows;
    si.nPos = g->scrollY;
    SetScrollInfo(g->grid, SB_VERT, &si, TRUE);

    int viewW = std::max(1, (int)rc.right - g->NameW());
    int maxX = std::max(0, g->TimelineW() - viewW);
    g->scrollX = std::clamp(g->scrollX, 0, maxX);
    si.nMax = std::max(0, g->TimelineW() - 1);
    si.nPage = viewW;
    si.nPos = g->scrollX;
    SetScrollInfo(g->grid, SB_HORZ, &si, TRUE);
}

void ScrollToNow(Guide* g) {
    g->scrollX = std::max(0, (int)((NowUnix() - g->t0) * g->PxPerSec()) - Scale(g->hwnd, 80));
    UpdateScrollbars(g);
    InvalidateRect(g->grid, nullptr, FALSE);
}

void Rebuild(Guide* g) {
    g->epg = g->app->epg;
    g->catalog = g->app->catalog;
    bool only = Button_GetCheck(g->chkOnly) == BST_CHECKED;
    g->rows.clear();
    int64_t maxStop = 0;
    for (int c : g->app->visible) {
        if (c >= (int)g->catalog->channels.size()) continue;
        auto* v = g->epg->Find(g->catalog->channels[c].id);
        if (only && (!v || v->empty())) continue;
        g->rows.push_back(c);
        if (v && !v->empty()) maxStop = std::max(maxStop, v->back().stop);
    }
    int64_t now = NowUnix();
    int64_t newT0 = (now - 3600) / 1800 * 1800;
    bool first = g->t0 == 0;
    g->t0 = newT0;
    g->t1 = std::clamp<int64_t>(maxStop, g->t0 + 6 * 3600, g->t0 + 8 * 86400);
    g->hoverRow = -1;
    UpdateScrollbars(g);
    if (first) ScrollToNow(g);
    InvalidateRect(g->grid, nullptr, FALSE);
    InvalidateRect(g->detail, nullptr, FALSE);
}

void PaintGrid(Guide* g, HDC dc, const RECT& rc) {
    HBRUSH bg = CreateSolidBrush(RGB(250, 250, 252));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    int hh = g->HeaderH(), rh = g->RowH(), nw = g->NameW();
    int64_t now = NowUnix();

    if (g->rows.empty()) {
        SelectObject(dc, g->font);
        SetTextColor(dc, RGB(90, 95, 105));
        RECT r = rc;
        r.top += Scale(g->hwnd, 60);
        const wchar_t* msg = g->epg->ChannelCount() == 0
            ? L"No guide data yet.\n\nClick “Grab guide now”: it downloads listings for your favorite channels,\n"
              L"or (with no favorites) for the channels in the main list that have a guide source."
            : L"None of the listed channels have guide data.\nChange the filter in the main window, untick "
              L"“Only channels with listings”, or grab again.";
        DrawTextW(dc, msg, -1, &r, DT_CENTER | DT_WORDBREAK);
        return;
    }

    HPEN grid = CreatePen(PS_SOLID, 1, RGB(222, 224, 230));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    HBRUSH progBrush = CreateSolidBrush(RGB(236, 240, 248)), nowBrush = CreateSolidBrush(RGB(214, 232, 255)),
           hoverBrush = CreateSolidBrush(RGB(255, 236, 200)), nameBrush = CreateSolidBrush(RGB(242, 243, 246)),
           headBrush = CreateSolidBrush(RGB(232, 234, 240));

    // Rows
    int visRows = (rc.bottom - hh) / rh + 1;
    for (int i = 0; i < visRows; ++i) {
        int ri = g->scrollY + i;
        if (ri >= (int)g->rows.size()) break;
        int y = hh + i * rh;
        auto& ch = g->catalog->channels[g->rows[ri]];
        if (auto* v = g->epg->Find(ch.id)) {
            int64_t viewStart = g->TimeAt(nw), viewEnd = g->TimeAt(rc.right);
            auto it = std::lower_bound(v->begin(), v->end(), viewStart,
                                       [](const Programme& p, int64_t t) { return p.stop <= t; });
            for (; it != v->end() && it->start < viewEnd; ++it) {
                RECT pr{std::max(nw, g->XOf(it->start)), y + 1, g->XOf(it->stop), y + rh};
                if (pr.right <= pr.left) continue;
                bool hover = ri == g->hoverRow && it->start == g->hoverStart;
                bool isNow = it->start <= now && now < it->stop;
                FillRect(dc, &pr, hover ? hoverBrush : isNow ? nowBrush : progBrush);
                MoveToEx(dc, pr.left, pr.top, nullptr);
                LineTo(dc, pr.left, pr.bottom);
                RECT tr = pr;
                InflateRect(&tr, -Scale(g->hwnd, 5), -Scale(g->hwnd, 3));
                SelectObject(dc, g->bold);
                SetTextColor(dc, RGB(30, 32, 40));
                std::wstring title = Widen(it->title);
                DrawTextW(dc, title.c_str(), -1, &tr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(dc, g->small);
                SetTextColor(dc, RGB(100, 105, 115));
                std::wstring sub = Widen(App::FormatTime(it->start) + "–" + App::FormatTime(it->stop));
                if (!it->subtitle.empty()) sub += L"  " + Widen(it->subtitle);
                DrawTextW(dc, sub.c_str(), -1, &tr, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }
        }
        MoveToEx(dc, nw, y + rh, nullptr);
        LineTo(dc, rc.right, y + rh);
        // name cell drawn on top of anything scrolled under it
        RECT nr{0, y, nw, y + rh};
        FillRect(dc, &nr, nameBrush);
        InflateRect(&nr, -Scale(g->hwnd, 8), 0);
        SelectObject(dc, g->bold);
        SetTextColor(dc, RGB(30, 32, 40));
        std::wstring name = Widen(ch.name);
        if (g->app->settings.favorites.count(ch.id)) name = L"★ " + name;
        DrawTextW(dc, name.c_str(), -1, &nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        MoveToEx(dc, 0, y + rh, nullptr);
        LineTo(dc, nw, y + rh);
    }
    MoveToEx(dc, nw, 0, nullptr);
    LineTo(dc, nw, rc.bottom);

    // Header with half-hour ticks
    RECT hr{0, 0, rc.right, hh};
    FillRect(dc, &hr, headBrush);
    SelectObject(dc, g->font);
    SetTextColor(dc, RGB(60, 64, 72));
    for (int64_t t = g->t0; t <= g->t1; t += 1800) {
        int x = g->XOf(t);
        if (x < nw - Scale(g->hwnd, 150) || x > rc.right) continue;
        MoveToEx(dc, x, hh - Scale(g->hwnd, 6), nullptr);
        LineTo(dc, x, hh);
        __time64_t tt = t;
        std::tm tm{};
        _localtime64_s(&tm, &tt);
        std::string label = App::FormatTime(t, tm.tm_hour == 0 && tm.tm_min == 0);
        RECT lr{x + Scale(g->hwnd, 4), 0, x + Scale(g->hwnd, 150), hh};
        if (lr.left >= nw) DrawTextW(dc, Widen(label).c_str(), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    RECT corner{0, 0, nw, hh};
    FillRect(dc, &corner, headBrush);
    SelectObject(dc, g->small);
    RECT cr = corner;
    InflateRect(&cr, -Scale(g->hwnd, 8), 0);
    std::wstring today = Widen(App::FormatTime(now, true)) + L"  ·  " + std::to_wstring(g->rows.size()) + L" ch";
    DrawTextW(dc, today.c_str(), -1, &cr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Now line
    int nx = g->XOf(now);
    if (nx >= nw && nx < rc.right) {
        HPEN red = CreatePen(PS_SOLID, Scale(g->hwnd, 2), RGB(220, 40, 40));
        SelectObject(dc, red);
        MoveToEx(dc, nx, hh - Scale(g->hwnd, 4), nullptr);
        LineTo(dc, nx, rc.bottom);
        SelectObject(dc, grid);
        DeleteObject(red);
    }

    SelectObject(dc, oldPen);
    for (HBRUSH b : {progBrush, nowBrush, hoverBrush, nameBrush, headBrush}) DeleteObject(b);
    DeleteObject(grid);
}

LRESULT CALLBACK GridProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Guide* g = G(GetParent(h));
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC wdc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            HDC dc = CreateCompatibleDC(wdc);
            HBITMAP bmp = CreateCompatibleBitmap(wdc, std::max(1L, rc.right), std::max(1L, rc.bottom));
            HGDIOBJ ob = SelectObject(dc, bmp);
            if (g && g->epg) PaintGrid(g, dc, rc);
            BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
            SelectObject(dc, ob);
            DeleteObject(bmp);
            DeleteDC(dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_SIZE:
            if (g) UpdateScrollbars(g);
            return 0;
        case WM_VSCROLL:
        case WM_HSCROLL: {
            if (!g) return 0;
            bool vert = msg == WM_VSCROLL;
            SCROLLINFO si{sizeof si, SIF_ALL};
            GetScrollInfo(h, vert ? SB_VERT : SB_HORZ, &si);
            int pos = si.nPos, line = vert ? 1 : Scale(h, 60), page = (int)si.nPage;
            switch (LOWORD(wp)) {
                case SB_LINEUP: pos -= line; break;
                case SB_LINEDOWN: pos += line; break;
                case SB_PAGEUP: pos -= page; break;
                case SB_PAGEDOWN: pos += page; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: pos = si.nTrackPos; break;
                case SB_TOP: pos = 0; break;
                case SB_BOTTOM: pos = si.nMax; break;
            }
            (vert ? g->scrollY : g->scrollX) = pos;
            UpdateScrollbars(g);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            if (!g) return 0;
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            bool horiz = msg == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT);
            if (horiz) g->scrollX += (msg == WM_MOUSEHWHEEL ? 1 : -1) * delta * Scale(h, 120) / WHEEL_DELTA;
            else g->scrollY -= delta * 3 / WHEEL_DELTA;
            UpdateScrollbars(g);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g) return 0;
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            int row = y < g->HeaderH() ? -1 : g->scrollY + (y - g->HeaderH()) / g->RowH();
            int64_t start = 0;
            if (row >= 0 && row < (int)g->rows.size() && x >= g->NameW()) {
                int64_t t = g->TimeAt(x);
                if (auto* v = g->epg->Find(g->catalog->channels[g->rows[row]].id)) {
                    auto it = std::upper_bound(v->begin(), v->end(), t,
                                               [](int64_t tt, const Programme& p) { return tt < p.start; });
                    if (it != v->begin() && std::prev(it)->stop > t) start = std::prev(it)->start;
                }
            } else if (row >= (int)g->rows.size()) {
                row = -1;
            }
            if (row != g->hoverRow || start != g->hoverStart) {
                g->hoverRow = row;
                g->hoverStart = start;
                InvalidateRect(h, nullptr, FALSE);
                InvalidateRect(g->detail, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_LBUTTONDOWN: SetFocus(h); return 0;
        case WM_LBUTTONDBLCLK:
            if (g && g->hoverRow >= 0 && g->hoverRow < (int)g->rows.size())
                PostMessageW(g->app->main, WM_APP_PLAY_CHANNEL, (WPARAM)g->rows[g->hoverRow], 0);
            return 0;
        case WM_GETDLGCODE: return DLGC_WANTARROWS;
        case WM_KEYDOWN:
            if (!g) return 0;
            switch (wp) {
                case VK_UP: SendMessageW(h, WM_VSCROLL, SB_LINEUP, 0); break;
                case VK_DOWN: SendMessageW(h, WM_VSCROLL, SB_LINEDOWN, 0); break;
                case VK_PRIOR: SendMessageW(h, WM_VSCROLL, SB_PAGEUP, 0); break;
                case VK_NEXT: SendMessageW(h, WM_VSCROLL, SB_PAGEDOWN, 0); break;
                case VK_LEFT: SendMessageW(h, WM_HSCROLL, SB_LINEUP, 0); break;
                case VK_RIGHT: SendMessageW(h, WM_HSCROLL, SB_LINEDOWN, 0); break;
            }
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK DetailProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg != WM_PAINT) return DefWindowProcW(h, msg, wp, lp);
    Guide* g = G(GetParent(h));
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, std::max(1L, rc.right), std::max(1L, rc.bottom));
    HGDIOBJ ob = SelectObject(dc, bmp);
    HBRUSH bg = CreateSolidBrush(RGB(24, 26, 32));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    RECT r = rc;
    InflateRect(&r, -Scale(h, 10), -Scale(h, 6));
    if (g && g->epg) {
        if (const Programme* p = g->Hovered()) {
            auto& ch = g->catalog->channels[g->rows[g->hoverRow]];
            std::wstring head = Widen(p->title);
            if (!p->subtitle.empty()) head += L" — " + Widen(p->subtitle);
            SelectObject(dc, g->bold);
            SetTextColor(dc, RGB(240, 240, 245));
            DrawTextW(dc, head.c_str(), -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            r.top += Scale(h, 22);
            std::wstring meta = Widen(ch.name + "   " + App::FormatTime(p->start, true) + "–" +
                                      App::FormatTime(p->stop) + "   " + std::to_string((p->stop - p->start) / 60) +
                                      " min" + (p->category.empty() ? "" : "   " + p->category));
            meta += L"   ·  double-click to watch";
            SelectObject(dc, g->font);
            SetTextColor(dc, RGB(150, 160, 175));
            DrawTextW(dc, meta.c_str(), -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            r.top += Scale(h, 20);
            SetTextColor(dc, RGB(215, 218, 225));
            DrawTextW(dc, Widen(p->desc).c_str(), -1, &r, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
        } else {
            SelectObject(dc, g->font);
            SetTextColor(dc, RGB(150, 160, 175));
            DrawTextW(dc,
                      L"Hover a programme for details. Double-click to watch the channel. "
                      L"Scroll with the wheel (Shift+wheel for time).",
                      -1, &r, DT_LEFT | DT_TOP | DT_WORDBREAK);
        }
    }
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
    return 0;
}

void LayoutGuide(Guide* g) {
    RECT rc;
    GetClientRect(g->hwnd, &rc);
    int pad = Scale(g->hwnd, 6), rowH = Scale(g->hwnd, 26), gap = Scale(g->hwnd, 6);
    int x = pad;
    auto place = [&](HWND h, int w) {
        MoveWindow(h, x, pad, w, rowH, TRUE);
        x += w + gap;
    };
    place(g->btnGrab, Scale(g->hwnd, 130));
    place(g->btnCancel, Scale(g->hwnd, 80));
    place(g->btnNow, Scale(g->hwnd, 80));
    place(g->chkOnly, Scale(g->hwnd, 220));
    int logH = Scale(g->hwnd, 110), detailH = Scale(g->hwnd, 96);
    int top = pad + rowH + pad;
    int logY = rc.bottom - pad - logH, detailY = logY - gap - detailH;
    MoveWindow(g->grid, pad, top, rc.right - 2 * pad, std::max(10, detailY - gap - top), TRUE);
    MoveWindow(g->detail, pad, detailY, rc.right - 2 * pad, detailH, TRUE);
    MoveWindow(g->log, pad, logY, rc.right - 2 * pad, logH, TRUE);
}

void SyncLog(Guide* g) {
    SetWindowTextW(g->log, Widen(g->app->grabLog).c_str());
    SendMessageW(g->log, EM_SETSEL, (WPARAM)-1, -1);
    SendMessageW(g->log, EM_SCROLLCARET, 0, 0);
    EnableWindow(g->btnCancel, g->app->grabber.Running());
    EnableWindow(g->btnGrab, !g->app->grabber.Running());
}

void MakeFonts(Guide* g) {
    for (HFONT f : {g->font, g->bold, g->small})
        if (f) DeleteObject(f);
    g->font = CreateUiFont(g->hwnd);
    g->bold = CreateUiFont(g->hwnd, FW_SEMIBOLD);
    g->small = CreateUiFont(g->hwnd, FW_NORMAL, -1);
    for (HWND c : {g->btnGrab, g->btnCancel, g->btnNow, g->chkOnly, g->log})
        SendMessageW(c, WM_SETFONT, (WPARAM)g->font, TRUE);
}

LRESULT CALLBACK GuideProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Guide* g = G(h);
    switch (msg) {
        case WM_CREATE: {
            g = (Guide*)((CREATESTRUCTW*)lp)->lpCreateParams;
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)g);
            g->hwnd = h;
            auto inst = ((CREATESTRUCTW*)lp)->hInstance;
            auto child = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
                return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, h,
                                       (HMENU)(INT_PTR)id, inst, nullptr);
            };
            g->btnGrab = child(WC_BUTTONW, L"Grab guide now", WS_TABSTOP, IDC_G_GRAB);
            g->btnCancel = child(WC_BUTTONW, L"Cancel", WS_TABSTOP, IDC_G_CANCEL);
            g->btnNow = child(WC_BUTTONW, L"Now", WS_TABSTOP, IDC_G_NOW);
            g->chkOnly = child(WC_BUTTONW, L"Only channels with listings", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_G_ONLY);
            Button_SetCheck(g->chkOnly, BST_CHECKED);
            g->grid = child(L"IPTVGuideGrid", L"", WS_TABSTOP | WS_VSCROLL | WS_HSCROLL, IDC_G_GRID, WS_EX_CLIENTEDGE);
            g->detail = child(L"IPTVGuideDetail", L"", 0, IDC_G_DETAIL);
            g->log = child(WC_EDITW, L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, IDC_G_LOG,
                           WS_EX_CLIENTEDGE);
            MakeFonts(g);
            Rebuild(g);
            SyncLog(g);
            SetTimer(h, TIMER_NOWLINE, 30000, nullptr);
            return 0;
        }
        case WM_SIZE:
            if (g) LayoutGuide(g);
            return 0;
        case WM_GETMINMAXINFO:
            ((MINMAXINFO*)lp)->ptMinTrackSize = {Scale(h, 600), Scale(h, 420)};
            return 0;
        case WM_DPICHANGED: {
            auto* r = (RECT*)lp;
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
            MakeFonts(g);
            LayoutGuide(g);
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_G_GRAB:
                    g->app->StartGrab();
                    SyncLog(g);
                    return 0;
                case IDC_G_CANCEL: g->app->CancelGrab(); return 0;
                case IDC_G_NOW: ScrollToNow(g); return 0;
                case IDC_G_ONLY: Rebuild(g); return 0;
            }
            return 0;
        case WM_TIMER:
            if (g && g->t0 && NowUnix() - g->t0 > 3 * 3600) Rebuild(g);  // slide the window forward
            if (g) InvalidateRect(g->grid, nullptr, FALSE);
            return 0;
        case WM_APP_GUIDE_REFRESH:
            Rebuild(g);
            return 0;
        case WM_APP_GUIDE_LOG:
            SyncLog(g);
            return 0;
        case WM_CLOSE:
            ShowWindow(h, SW_HIDE);  // keep state; main window owns lifetime
            return 0;
        case WM_DESTROY:
            g->app->guide = nullptr;
            for (HFONT f : {g->font, g->bold, g->small}) DeleteObject(f);
            delete g;
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

bool RegisterGuideClass(HINSTANCE inst) {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = GuideProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(101));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"IPTVGuide";
    RegisterClassExW(&wc);

    WNDCLASSEXW gc{sizeof gc};
    gc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;  // full repaint on resize (now-line, centring)
    gc.lpfnWndProc = GridProc;
    gc.hInstance = inst;
    gc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    gc.lpszClassName = L"IPTVGuideGrid";
    RegisterClassExW(&gc);

    WNDCLASSEXW dc{sizeof dc};
    dc.style = CS_HREDRAW | CS_VREDRAW;
    dc.lpfnWndProc = DetailProc;
    dc.hInstance = inst;
    dc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    dc.lpszClassName = L"IPTVGuideDetail";
    return RegisterClassExW(&dc) != 0;
}

HWND CreateGuideWindow(HINSTANCE inst, HWND owner, App* app) {
    auto* g = new Guide;
    g->app = app;
    RECT orc;
    GetWindowRect(owner, &orc);
    int w = Scale(owner, 1180), h = Scale(owner, 760);
    HWND hwnd = CreateWindowExW(0, L"IPTVGuide", L"TV Guide — IPTV Viewer", WS_OVERLAPPEDWINDOW,
                                orc.left + Scale(owner, 40), orc.top + Scale(owner, 40), w, h, owner, nullptr, inst, g);
    if (!hwnd) delete g;
    return hwnd;
}

}  // namespace iptv
