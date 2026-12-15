#include <windows.h>
#include <commctrl.h>
#include <dbghelp.h>
#include <objbase.h>

#include <string>

#include "app.h"
#include "util.h"

namespace {

LONG WINAPI CrashHandler(EXCEPTION_POINTERS* ep) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[64];
    swprintf_s(name, L"crash-%04d%02d%02d-%02d%02d%02d.dmp", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
               st.wSecond);
    auto path = iptv::DataDir() / name;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, MiniDumpWithIndirectlyReferencedMemory,
                          &mei, nullptr, nullptr);
        CloseHandle(f);
    }
    iptv::Log("CRASH 0x%08lx, dump written to %s", ep->ExceptionRecord->ExceptionCode, path.string().c_str());
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetUnhandledExceptionFilter(CrashHandler);
    // Single instance: bring the existing window forward.
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\IPTVViewer.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND w = FindWindowW(L"IPTVViewerMain", nullptr)) {
            ShowWindow(w, SW_RESTORE);
            SetForegroundWindow(w);
        }
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    iptv::Log("IPTV Viewer starting");
    int rc = iptv::RunMainWindow(inst, show);
    iptv::Log("IPTV Viewer exiting");
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return rc;
}
