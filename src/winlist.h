// The open windows you could switch to, like the ones Alt+Tab shows.
// Listed on a worker thread each time the bar opens; switching is SetForegroundWindow.
#pragma once
#include <windows.h>
#include <dwmapi.h>

#include <string>
#include <vector>

namespace WinList {

struct Win {
    HWND hwnd = nullptr;
    std::wstring title;  // window title
    std::wstring exe;    // full path of the program that owns it
    std::wstring app;    // program name for display and matching ("chrome", "Code")
};

inline std::wstring ExeOf(DWORD pid) {
    std::wstring path;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = ARRAYSIZE(buf);
        if (QueryFullProcessImageNameW(p, 0, buf, &n)) path.assign(buf, n);
        CloseHandle(p);
    }
    return path;
}

// "C:\...\chrome.exe" -> "chrome"
inline std::wstring BaseName(const std::wstring& path) {
    size_t s = path.find_last_of(L"\\/");
    std::wstring n = s == std::wstring::npos ? path : path.substr(s + 1);
    size_t dot = n.rfind(L'.');
    if (dot != std::wstring::npos) n.resize(dot);
    return n;
}

// Store apps run inside ApplicationFrameHost; the real program owns a child CoreWindow.
inline DWORD RealPid(HWND h, DWORD pid) {
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (wcscmp(cls, L"ApplicationFrameWindow") != 0) return pid;
    struct Ctx {
        DWORD host, found;
    } ctx = {pid, 0};
    EnumChildWindows(
        h,
        [](HWND c, LPARAM lp) -> BOOL {
            auto* x = (Ctx*)lp;
            DWORD p = 0;
            GetWindowThreadProcessId(c, &p);
            if (p && p != x->host) {
                x->found = p;
                return FALSE;
            }
            return TRUE;
        },
        (LPARAM)&ctx);
    return ctx.found ? ctx.found : pid;
}

// Windows a person would switch to: visible, not cloaked (other desktops, suspended Store apps),
// top-level app windows with a title, not tool windows, and not this program's own.
inline std::vector<Win> Enumerate(DWORD selfPid) {
    struct Ctx {
        DWORD self;
        std::vector<Win> out;
    } ctx = {selfPid, {}};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* x = (Ctx*)lp;
            if (!IsWindowVisible(h)) return TRUE;
            LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            bool appWindow = (ex & WS_EX_APPWINDOW) != 0;
            if (!appWindow && ((ex & WS_EX_TOOLWINDOW) || GetWindow(h, GW_OWNER))) return TRUE;
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
            wchar_t title[512];
            int n = GetWindowTextW(h, title, ARRAYSIZE(title));
            if (n <= 0) return TRUE;
            wchar_t cls[64] = {};
            GetClassNameW(h, cls, 64);
            if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd")) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == x->self) return TRUE;
            Win w;
            w.hwnd = h;
            w.title.assign(title, n);
            w.exe = ExeOf(RealPid(h, pid));
            w.app = BaseName(w.exe);
            x->out.push_back(std::move(w));
            return TRUE;
        },
        (LPARAM)&ctx);
    return ctx.out;
}

// Brings a window to the front, restoring it first if it is minimised.
inline bool SwitchTo(HWND h) {
    if (!IsWindow(h)) return false;
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    return SetForegroundWindow(h) != FALSE;
}

}  // namespace WinList
