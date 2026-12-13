// Saerch - a native Windows launcher in the spirit of macOS Spotlight.
// The window is created once and kept hidden; the hotkey only shows it. Apps are indexed on a
// background thread and searched in memory, icons load on a worker thread, and only the rows on
// screen are drawn, so opening and typing stay instant.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00  // Windows 10, for SetProcessDpiAwarenessContext
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <propsys.h>
#include <propkey.h>
#include <knownfolders.h>
#include <dwmapi.h>
#include <powrprof.h>
#ifdef DrawText
#undef DrawText
#endif
#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d2d1_1helper.h>
#include <dwrite.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "calc.h"
#include "pages.h"
#include "answers.h"
#include "when.h"
#include "files.h"
#include "pdfrender.h"
#include "clipboard.h"
#include "winlist.h"
#include "bookmarks.h"
#include "contents.h"
#include "pdftext.h"

// ---------------------------------------------------------------------------------------------
// Constants and small helpers
// ---------------------------------------------------------------------------------------------

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#define DWMWA_WINDOW_CORNER_PREFERENCE_ 33
#define DWMWA_SYSTEMBACKDROP_TYPE_ 38
#define DWMWA_TRANSITIONS_FORCEDISABLED_ 3

static const PROPERTYKEY PKEY_Link_TargetParsingPath_ = {
    {0xB9B4B3FC, 0x2B51, 0x4A42, {0xB5, 0xD8, 0x32, 0x41, 0x46, 0xAF, 0xCF, 0x25}}, 2};

enum : UINT {
    WM_APP_INDEXED = WM_APP + 1,
    WM_APP_ICON,
    WM_APP_TRAY,
    WM_APP_SHOW,
    WM_APP_LAUNCH,
    WM_APP_FOLDERCHANGED,
    WM_APP_SETTINGS,  // "Saerch.exe --settings" while it is already running
};
enum { HOTKEY_ID = 1, TIMER_CARET = 1, TIMER_ANIM = 2, TIMER_REINDEX = 3, TIMER_CTRL = 4 };
enum { TIMER_CLIP = 9, TIMER_PASTE = 10 };  // clipboard history: read a new copy, paste a picked one
enum { TRAY_OPEN = 100, TRAY_STARTUP, TRAY_REINDEX, TRAY_SETTINGS, TRAY_EXIT };

// macOS Tahoe Spotlight proportions (in DIPs, which match macOS points): a 52-pt capsule search
// field that grows into a 26-pt-radius panel when results appear.
static const float kInputH = 52.f;
static const float kRadius = 26.f;     // capsule at rest, Tahoe window radius when expanded
static const float kMargin = 40.f;     // transparent border around the shape for its shadow
static const float kRowH = 50.f;
static const float kHeadH = 32.f;      // section header ("Top Hit", "Applications")
static const float kListTop = 6.f;     // padding above the first section
static const float kIcon = 32.f;
static const int kMaxResults = 40;
static const float kPad = 8.f;
// Actions panel (Ctrl+K)
static const float kActW = 310.f;
static const float kActRowH = 34.f;
static const float kActFieldH = 40.f;
static const int kActMaxRows = 8;

template <class T>
static void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

static double NowSec() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

// Lowercase and strip accents so "cafe" finds "Café".
static std::wstring Fold(const std::wstring& s) {
    if (s.empty()) return s;
    std::wstring out;
    int n = NormalizeString(NormalizationD, s.c_str(), (int)s.size(), nullptr, 0);
    if (n > 0) {
        std::wstring d(n, L'\0');
        n = NormalizeString(NormalizationD, s.c_str(), (int)s.size(), &d[0], n);
        if (n > 0) d.resize(n); else d = s;
        out.reserve(d.size());
        for (wchar_t c : d)
            if (!(c >= 0x0300 && c <= 0x036F)) out.push_back(c);
    } else {
        out = s;
    }
    CharLowerBuffW(&out[0], (DWORD)out.size());
    return out;
}

static std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::vector<std::wstring> SplitSpaces(const std::wstring& s) {
    std::vector<std::wstring> r;
    std::wstring cur;
    for (wchar_t c : s) {
        if (c == L' ' || c == L'\t') {
            if (!cur.empty()) r.push_back(cur), cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) r.push_back(cur);
    return r;
}

static std::wstring DataDir() {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p)) && p) {
        r = std::wstring(p) + L"\\Saerch";
        // Earlier names were Dash and Fast Launcher; bring settings, notes and reminders along.
        if (GetFileAttributesW(r.c_str()) == INVALID_FILE_ATTRIBUTES) {
            std::wstring oldDash = std::wstring(p) + L"\\Dash";
            std::wstring oldFl = std::wstring(p) + L"\\FastLauncher";
            if (GetFileAttributesW(oldDash.c_str()) != INVALID_FILE_ATTRIBUTES)
                MoveFileW(oldDash.c_str(), r.c_str());
            else if (GetFileAttributesW(oldFl.c_str()) != INVALID_FILE_ATTRIBUTES)
                MoveFileW(oldFl.c_str(), r.c_str());
        }
        CoTaskMemFree(p);
        CreateDirectoryW(r.c_str(), nullptr);
    }
    return r;
}

static std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        r = p;
        CoTaskMemFree(p);
    }
    return r;
}

static bool CopyToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (h) {
        memcpy(GlobalLock(h), text.c_str(), bytes);
        GlobalUnlock(h);
        ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        if (!ok) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}

static std::wstring ReadClipboard(HWND hwnd) {
    std::wstring r;
    if (!OpenClipboard(hwnd)) return r;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto p = (const wchar_t*)GlobalLock(h)) {
            r = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return r;
}

static std::wstring UrlEncode(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &u[0], n, nullptr, nullptr);
    std::wstring out;
    wchar_t buf[8];
    for (unsigned char c : u) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back((wchar_t)c);
        } else if (c == ' ') {
            out.push_back(L'+');
        } else {
            swprintf(buf, 8, L"%%%02X", c);
            out += buf;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// Settings (an INI file in %APPDATA%\Saerch)
// ---------------------------------------------------------------------------------------------

enum class ThemePref { System, Light, Dark };

// A Quick Key: a short keyword that opens something, with {q} standing for the text typed after
// it. Defined in settings.ini under [QuickKeys] as  keyword=target | name
struct QuickKey {
    std::wstring key;     // folded, no spaces ("gh")
    std::wstring target;  // URL, file, folder or app link ("https://github.com/search?q={q}")
    std::wstring title;   // shown on the row ("Search GitHub")
};

struct Config {
    UINT hotMods = MOD_ALT;
    UINT hotVk = VK_SPACE;
    std::wstring hotkeyText = L"Alt+Space";
    int webEngine = 0;  // index into kEngines
    ThemePref theme = ThemePref::System;
    bool blur = true;
    bool animations = true;
    float opacity = 0.62f;  // tint strength over the blur
    bool onlineAnswers = true;  // definitions, Wikipedia and exchange rates (sends the word/topic)
    bool files = true;          // file and folder search
    bool everything = true;     // use Everything (voidtools) for files when it is running
    std::vector<std::wstring> extraFolders;  // indexed in addition to the user folders
    // Appearance
    int accent = 0;             // 0 = Windows accent colour, 1.. = kAccents
    int rows = 7;               // result rows visible before the list scrolls
    int width = 1;              // 0 compact, 1 standard, 2 wide (kWidths)
    int position = 0;           // 0 upper third, 1 centre of the screen
    bool chips = true;          // category buttons at the right end of the bar
    bool alwaysPaths = false;   // show file paths without holding Alt
    // Behaviour
    int monitor = 0;            // 0 the monitor with the mouse, 1 the primary monitor
    bool keepQuery = false;     // reopen with the last search
    bool learn = true;          // rank what you pick higher next time
    // Result types
    bool calc = true, clock = true, settingsPages = true, commands = true, webRow = true;
    // Everything
    int evScope = 0;            // 0 whole PC, 1 only the folders above
    bool evHideSystem = true;   // leave out Windows, Program Files, AppData and the Recycle Bin
    // Clipboard history: 0 off, 1 30 minutes, 2 8 hours, 3 7 days (Clip::RetentionSecs)
    int clipKeep = 2;
    bool windows = true;        // open windows in results (switch to them)
    bool bookmarks = true;      // Chrome, Edge and Brave bookmarks in results
    bool contents = true;       // search inside files with the Windows Search index
    bool readPdfs = true;       // read PDF text ourselves too (pdftext.h), for PDFs the index can't read
    std::vector<QuickKey> quickKeys;
};

struct AccentDef {
    const wchar_t* name;
    float r, g, b;
};
static const AccentDef kAccents[] = {
    {L"Windows", 0, 0, 0},           {L"Blue", 0.00f, 0.47f, 0.84f},  {L"Indigo", 0.36f, 0.33f, 0.90f},
    {L"Purple", 0.62f, 0.30f, 0.87f}, {L"Pink", 0.88f, 0.26f, 0.52f},  {L"Red", 0.86f, 0.24f, 0.24f},
    {L"Orange", 0.93f, 0.45f, 0.12f}, {L"Green", 0.13f, 0.62f, 0.38f}, {L"Graphite", 0.40f, 0.42f, 0.46f},
};
static const float kWidths[] = {600.f, 680.f, 780.f};
static Config g_cfg;
static const float kRowH_ = 50.f, kHeadH_ = 32.f;
// The visible shape's width, and the list height before it scrolls: one section header plus
// g_cfg.rows rows (default 7), with the list's top and bottom padding.
static float BarW() { return kWidths[std::clamp(g_cfg.width, 0, 2)]; }
static float ListMaxH() { return 6.f + kHeadH_ + g_cfg.rows * kRowH_ + 8.f; }
static std::wstring g_iniPath;

struct Engine {
    const wchar_t* name;
    const wchar_t* prefix;
    const wchar_t* url;  // query is appended
};
static const Engine kEngines[] = {
    {L"Google", L"g:", L"https://www.google.com/search?q="},
    {L"Bing", L"b:", L"https://www.bing.com/search?q="},
    {L"DuckDuckGo", L"d:", L"https://duckduckgo.com/?q="},
    {L"YouTube", L"y:", L"https://www.youtube.com/results?search_query="},
    {L"Wikipedia", L"w:", L"https://en.wikipedia.org/w/index.php?search="},
};

static bool ParseHotkey(const std::wstring& text, UINT& mods, UINT& vk) {
    mods = 0;
    vk = 0;
    std::wstring t = Fold(text);
    size_t start = 0;
    while (start <= t.size()) {
        size_t plus = t.find(L'+', start);
        std::wstring part = Trim(t.substr(start, plus == std::wstring::npos ? std::wstring::npos : plus - start));
        if (part == L"alt") mods |= MOD_ALT;
        else if (part == L"ctrl" || part == L"control") mods |= MOD_CONTROL;
        else if (part == L"shift") mods |= MOD_SHIFT;
        else if (part == L"win" || part == L"windows") mods |= MOD_WIN;
        else if (part == L"space") vk = VK_SPACE;
        else if (part.size() == 1 && iswalnum(part[0])) vk = (UINT)towupper(part[0]);
        else if (part.size() >= 2 && part[0] == L'f' && iswdigit(part[1])) vk = VK_F1 + _wtoi(part.c_str() + 1) - 1;
        else if (!part.empty()) return false;
        if (plus == std::wstring::npos) break;
        start = plus + 1;
    }
    return vk != 0;
}

static std::wstring IniGet(const wchar_t* key, const wchar_t* def) {
    wchar_t buf[512];
    GetPrivateProfileStringW(L"Launcher", key, def, buf, 512, g_iniPath.c_str());
    return Trim(buf);
}

static void LoadConfig() {
    g_iniPath = DataDir() + L"\\settings.ini";
    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // Write a commented default file so the settings are discoverable.
        const char* def =
            "; Saerch settings. Save this file and Saerch picks up the change\r\n"
            "; the next time it opens.\r\n"
            "[Launcher]\r\n"
            "; Examples: Alt+Space, Ctrl+Space, Win+Space, Ctrl+Shift+K\r\n"
            "Hotkey=Alt+Space\r\n"
            "; Google, Bing, DuckDuckGo, YouTube or Wikipedia\r\n"
            "WebEngine=Google\r\n"
            "; System, Light or Dark\r\n"
            "Theme=System\r\n"
            "; Frosted-glass background (1 = on, 0 = off)\r\n"
            "Blur=1\r\n"
            "; Tint strength over the blur, 40-100\r\n"
            "Opacity=62\r\n"
            "Animations=1\r\n"
            "; Inline definitions, Wikipedia summaries and currency rates (1 = on). These send the\r\n"
            "; word or topic you type to dictionaryapi.dev / wikipedia.org; rates come from open.er-api.com.\r\n"
            "OnlineAnswers=1\r\n"
            "; File and folder search (1 = on). Folders adds folders to index, separated by ;\r\n"
            "FileSearch=1\r\n"
            "Folders=\r\n"
            "; Use Everything (voidtools) for file results when it is running\r\n"
            "UseEverything=1\r\n"
            "; Everything searches the whole PC or only the folders above (PC or Folders)\r\n"
            "EverythingScope=PC\r\n"
            "EverythingHideSystem=1\r\n"
            "; Windows, Blue, Indigo, Purple, Pink, Red, Orange, Green or Graphite\r\n"
            "Accent=Windows\r\n"
            "; Compact, Standard or Wide; Upper or Centre; rows shown before the list scrolls (3-14)\r\n"
            "Width=Standard\r\n"
            "Position=Upper\r\n"
            "Rows=7\r\n"
            "; Mouse (the screen with the mouse) or Primary\r\n"
            "Monitor=Mouse\r\n"
            "CategoryButtons=1\r\n"
            "AlwaysShowPaths=0\r\n"
            "RememberSearch=0\r\n"
            "Learn=1\r\n"
            "; Result types (1 = shown)\r\n"
            "Calculator=1\r\n"
            "WorldClock=1\r\n"
            "SettingsPages=1\r\n"
            "Commands=1\r\n"
            "WebRow=1\r\n"
            "OpenWindows=1\r\n"
            "; Bookmarks from Chrome, Edge and Brave (read from their Bookmarks files on this PC)\r\n"
            "Bookmarks=1\r\n"
            "; Search inside files with the Windows Search index (what File Explorer's search uses)\r\n"
            "SearchContents=1\r\n"
            "; Clipboard history (Ctrl+5): Off, 30min, 8h or 7days. Private copies (password managers) are skipped\r\n"
            "ClipboardHistory=8h\r\n";
        HANDLE f = CreateFileW(g_iniPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w;
            WriteFile(f, def, (DWORD)strlen(def), &w, nullptr);
            CloseHandle(f);
        }
    }
    Config c;
    c.hotkeyText = IniGet(L"Hotkey", L"Alt+Space");
    if (!ParseHotkey(c.hotkeyText, c.hotMods, c.hotVk)) {
        c.hotMods = MOD_ALT;
        c.hotVk = VK_SPACE;
        c.hotkeyText = L"Alt+Space";
    }
    std::wstring eng = Fold(IniGet(L"WebEngine", L"Google"));
    for (int i = 0; i < (int)ARRAYSIZE(kEngines); i++)
        if (Fold(kEngines[i].name) == eng) c.webEngine = i;
    std::wstring th = Fold(IniGet(L"Theme", L"System"));
    c.theme = th == L"light" ? ThemePref::Light : th == L"dark" ? ThemePref::Dark : ThemePref::System;
    c.blur = IniGet(L"Blur", L"1") != L"0";
    c.animations = IniGet(L"Animations", L"1") != L"0";
    c.onlineAnswers = IniGet(L"OnlineAnswers", L"1") != L"0";
    c.files = IniGet(L"FileSearch", L"1") != L"0";
    c.everything = IniGet(L"UseEverything", L"1") != L"0";
    {
        std::wstring list = IniGet(L"Folders", L""), cur;
        for (wchar_t ch : list + L";") {
            if (ch == L';') {
                cur = Trim(cur);
                if (!cur.empty()) c.extraFolders.push_back(cur);
                cur.clear();
            } else cur += ch;
        }
    }
    int op = _wtoi(IniGet(L"Opacity", L"62").c_str());
    c.opacity = std::clamp(op, 40, 100) / 100.f;
    auto flag = [](const wchar_t* key, bool def) { return IniGet(key, def ? L"1" : L"0") != L"0"; };
    {
        std::wstring a = Fold(IniGet(L"Accent", L"Windows"));
        for (int i = 0; i < (int)ARRAYSIZE(kAccents); i++)
            if (Fold(kAccents[i].name) == a) c.accent = i;
    }
    c.rows = std::clamp(_wtoi(IniGet(L"Rows", L"7").c_str()), 3, 14);
    {
        std::wstring w = Fold(IniGet(L"Width", L"Standard"));
        c.width = w == L"compact" ? 0 : w == L"wide" ? 2 : 1;
    }
    c.position = Fold(IniGet(L"Position", L"Upper")) == L"centre" || Fold(IniGet(L"Position", L"Upper")) == L"center" ? 1 : 0;
    c.chips = flag(L"CategoryButtons", true);
    c.alwaysPaths = flag(L"AlwaysShowPaths", false);
    c.monitor = Fold(IniGet(L"Monitor", L"Mouse")) == L"primary" ? 1 : 0;
    c.keepQuery = flag(L"RememberSearch", false);
    c.learn = flag(L"Learn", true);
    c.calc = flag(L"Calculator", true);
    c.clock = flag(L"WorldClock", true);
    c.settingsPages = flag(L"SettingsPages", true);
    c.commands = flag(L"Commands", true);
    c.webRow = flag(L"WebRow", true);
    c.windows = flag(L"OpenWindows", true);
    c.bookmarks = flag(L"Bookmarks", true);
    c.contents = flag(L"SearchContents", true);
    c.readPdfs = flag(L"ReadPdfs", true);
    // Quick Keys: a few examples are written once, so the section is there to edit.
    if (IniGet(L"QuickKeysAdded", L"0") != L"1") {
        wchar_t probe[8] = {};
        if (!GetPrivateProfileSectionW(L"QuickKeys", probe, 8, g_iniPath.c_str()))
            WritePrivateProfileSectionW(L"QuickKeys",
                                        L"; keyword=what to open | name. {q} is what you type after the keyword (\"gh saerch\")\0"
                                        L"gh=https://github.com/search?q={q} | Search GitHub\0"
                                        L"maps=https://www.google.com/maps/search/{q} | Google Maps\0"
                                        L"tr=https://translate.google.com/?sl=auto&tl=en&text={q} | Translate\0"
                                        L"dl=%USERPROFILE%\\Downloads | Downloads folder\0",
                                        g_iniPath.c_str());
        WritePrivateProfileStringW(L"Launcher", L"QuickKeysAdded", L"1", g_iniPath.c_str());
    }
    {
        std::vector<wchar_t> buf(32768);
        DWORD n = GetPrivateProfileSectionW(L"QuickKeys", buf.data(), (DWORD)buf.size(), g_iniPath.c_str());
        for (const wchar_t* p = buf.data(); p < buf.data() + n && *p; p += wcslen(p) + 1) {
            std::wstring line = Trim(p);
            size_t eq = line.find(L'=');
            if (line.empty() || line[0] == L';' || eq == std::wstring::npos) continue;
            QuickKey k;
            k.key = Fold(Trim(line.substr(0, eq)));
            std::wstring v = Trim(line.substr(eq + 1));
            size_t bar = v.find(L" | ");
            k.target = Trim(bar == std::wstring::npos ? v : v.substr(0, bar));
            k.title = bar == std::wstring::npos ? L"" : Trim(v.substr(bar + 3));
            if (k.key.empty() || k.key.find(L' ') != std::wstring::npos || k.target.empty()) continue;
            wchar_t ex[2048];  // %USERPROFILE% and friends
            if (ExpandEnvironmentStringsW(k.target.c_str(), ex, 2048)) k.target = ex;
            if (k.title.empty()) k.title = k.target;
            c.quickKeys.push_back(std::move(k));
        }
    }
    c.evScope = Fold(IniGet(L"EverythingScope", L"PC")) == L"folders" ? 1 : 0;
    c.evHideSystem = flag(L"EverythingHideSystem", true);
    {
        std::wstring k = Fold(IniGet(L"ClipboardHistory", L"8h"));
        c.clipKeep = k == L"off" || k == L"0" ? 0 : k == L"30min" ? 1 : k == L"7days" ? 3 : 2;
    }
    g_cfg = c;
}

static FILETIME g_iniTime = {};
static bool IniChanged() {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(g_iniPath.c_str(), GetFileExInfoStandard, &d)) return false;
    if (CompareFileTime(&d.ftLastWriteTime, &g_iniTime) != 0) {
        g_iniTime = d.ftLastWriteTime;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// App index
// ---------------------------------------------------------------------------------------------

struct AppEntry {
    std::wstring name;        // display name
    std::wstring folded;      // Fold(name)
    std::vector<int> wordStarts;
    std::wstring acronym;
    std::wstring parsing;     // AppsFolder parsing name (AUMID or path)
    std::wstring target;      // target file path, when the app has one
    std::wstring key;         // stable key for learning (folded parsing name)
    std::wstring group;       // Spotlight-style section: "Applications", "Folders", "PDF Documents"...
    std::wstring kindLabel;   // the same in the singular, shown after the name
};

// Sorts a Start-menu entry into a section by what it opens, as Spotlight does by file kind.
static void Classify(AppEntry& a) {
    a.group = L"Applications";
    a.kindLabel = L"Application";
    if (a.target.empty()) return;  // Store apps and other shell apps have no file
    DWORD attr = GetFileAttributesW(a.target.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        a.group = L"Folders";
        a.kindLabel = L"Folder";
        return;
    }
    const wchar_t* dot = PathFindExtensionW(a.target.c_str());
    std::wstring ext = Fold(dot && *dot ? dot + 1 : L"");
    struct Kind_ {
        const wchar_t* exts[10];  // unused slots are null
        const wchar_t* group;
        const wchar_t* label;
    };
    static const Kind_ kinds[] = {
        {{L"exe", L"com", L"bat", L"cmd", L"ps1", L"vbs", L"appref-ms", L"lnk", L"jar"}, L"Applications", L"Application"},
        {{L"msc", L"cpl"}, L"System Tools", L"System Tool"},
        {{L"pdf"}, L"PDF Documents", L"PDF Document"},
        {{L"html", L"htm", L"url", L"mht", L"mhtml", L"website"}, L"Web Pages", L"Web Page"},
        {{L"txt", L"md", L"rtf", L"log", L"ini", L"cfg"}, L"Text Documents", L"Text Document"},
        {{L"doc", L"docx", L"odt", L"xls", L"xlsx", L"ppt", L"pptx"}, L"Documents", L"Document"},
        {{L"chm", L"hlp"}, L"Help Files", L"Help File"},
        {{L"png", L"jpg", L"jpeg", L"gif", L"bmp", L"ico", L"webp"}, L"Images", L"Image"},
        {{L"mp4", L"mkv", L"avi", L"mov", L"mp3", L"wav", L"flac"}, L"Media", L"Media File"},
    };
    for (auto& k : kinds)
        for (auto e : k.exts)
            if (e && ext == e) {
                a.group = k.group;
                a.kindLabel = k.label;
                return;
            }
    if (!ext.empty()) {  // any other extension gets its own section, e.g. "XYZ Files"
        std::wstring up = ext;
        CharUpperBuffW(&up[0], (DWORD)up.size());
        a.group = up + L" Files";
        a.kindLabel = up + L" File";
    }
}

static std::vector<AppEntry> g_apps;
static std::atomic<bool> g_indexing{false};
static double g_lastIndex = -1e9;

static void PrepareWords(AppEntry& a) {
    a.wordStarts.clear();
    a.acronym.clear();
    const std::wstring& f = a.folded;
    for (size_t i = 0; i < f.size(); i++) {
        bool start = false;
        if (i == 0) start = iswalnum(f[i]);
        else if (iswalnum(f[i]) && !iswalnum(f[i - 1])) start = true;
        else if (iswupper(a.name.size() > i ? a.name[i] : 0) && i > 0 && iswlower(a.name[i - 1])) start = true;  // CamelCase
        else if (iswdigit(f[i]) && !iswdigit(f[i - 1])) start = true;
        if (start) {
            a.wordStarts.push_back((int)i);
            a.acronym.push_back(f[i]);
        }
    }
}

static std::vector<AppEntry> BuildAppIndex() {
    std::vector<AppEntry> out;
    IShellItem* folder = nullptr;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))))
        return out;
    IEnumShellItems* en = nullptr;
    if (SUCCEEDED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&en)))) {
        IShellItem* item = nullptr;
        while (en->Next(1, &item, nullptr) == S_OK) {
            AppEntry a;
            PWSTR s = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &s)) && s) {
                a.name = s;
                CoTaskMemFree(s);
            }
            s = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &s)) && s) {
                a.parsing = s;
                CoTaskMemFree(s);
            }
            IShellItem2* item2 = nullptr;
            if (SUCCEEDED(item->QueryInterface(IID_PPV_ARGS(&item2)))) {
                s = nullptr;
                if (SUCCEEDED(item2->GetString(PKEY_Link_TargetParsingPath_, &s)) && s) {
                    a.target = s;
                    CoTaskMemFree(s);
                }
                item2->Release();
            }
            item->Release();
            if (a.name.empty() || a.parsing.empty()) continue;
            // Skip uninstallers and help/readme shortcuts, which only add noise.
            std::wstring fn = Fold(a.name);
            if (fn.find(L"uninstall") != std::wstring::npos) continue;
            a.folded = fn;
            a.key = Fold(a.parsing);
            PrepareWords(a);
            Classify(a);
            out.push_back(std::move(a));
        }
        en->Release();
    }
    folder->Release();
    return out;
}

static void StartIndex(HWND hwnd) {
    if (g_indexing.exchange(true)) return;
    std::thread([hwnd] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto* apps = new std::vector<AppEntry>(BuildAppIndex());
        CoUninitialize();
        if (!PostMessageW(hwnd, WM_APP_INDEXED, 0, (LPARAM)apps)) delete apps;
    }).detach();
}

// Watches the Start menu folders and asks for a reindex when they change.
static void StartFolderWatch(HWND hwnd) {
    std::thread([hwnd] {
        std::wstring dirs[] = {KnownFolder(FOLDERID_CommonPrograms), KnownFolder(FOLDERID_Programs)};
        std::vector<HANDLE> hs;
        for (auto& d : dirs) {
            if (d.empty()) continue;
            HANDLE h = FindFirstChangeNotificationW(d.c_str(), TRUE,
                                                    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME);
            if (h != INVALID_HANDLE_VALUE) hs.push_back(h);
        }
        if (hs.empty()) return;
        for (;;) {
            DWORD r = WaitForMultipleObjects((DWORD)hs.size(), hs.data(), FALSE, INFINITE);
            if (r >= WAIT_OBJECT_0 + hs.size()) break;
            FindNextChangeNotification(hs[r - WAIT_OBJECT_0]);
            // Installers write many files in a row; the timer restarts on each event.
            PostMessageW(hwnd, WM_APP_FOLDERCHANGED, 0, 0);
        }
    }).detach();
}

// ---------------------------------------------------------------------------------------------
// Learning: remembers which result was picked for a query
// ---------------------------------------------------------------------------------------------

static std::unordered_map<std::wstring, std::unordered_map<std::wstring, int>> g_learn;  // query -> key -> count
static std::unordered_map<std::wstring, int> g_usage;                                    // key -> launches
static std::wstring g_learnPath;
static bool g_learnDirty = false;

static void LoadLearn() {
    g_learnPath = DataDir() + L"\\learned.tsv";
    HANDLE f = CreateFileW(g_learnPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD size = GetFileSize(f, nullptr), rd = 0;
    std::string buf(size, '\0');
    ReadFile(f, &buf[0], size, &rd, nullptr);
    CloseHandle(f);
    int n = MultiByteToWideChar(CP_UTF8, 0, buf.data(), (int)rd, nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, buf.data(), (int)rd, &w[0], n);
    size_t pos = 0;
    while (pos < w.size()) {
        size_t nl = w.find(L'\n', pos);
        std::wstring line = w.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        pos = nl == std::wstring::npos ? w.size() : nl + 1;
        size_t t1 = line.find(L'\t'), t2 = line.rfind(L'\t');
        if (t1 == std::wstring::npos || t2 == t1) continue;
        std::wstring q = line.substr(0, t1), k = line.substr(t1 + 1, t2 - t1 - 1);
        int c = _wtoi(line.c_str() + t2 + 1);
        if (c <= 0) continue;
        g_learn[q][k] += c;
        g_usage[k] += c;
    }
}

static void SaveLearn() {
    if (!g_learnDirty) return;
    g_learnDirty = false;
    std::wstring w;
    for (auto& [q, m] : g_learn)
        for (auto& [k, c] : m) w += q + L"\t" + k + L"\t" + std::to_wstring(c) + L"\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &u[0], n, nullptr, nullptr);
    std::wstring tmp = g_learnPath + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr;
    WriteFile(f, u.data(), (DWORD)u.size(), &wr, nullptr);
    CloseHandle(f);
    MoveFileExW(tmp.c_str(), g_learnPath.c_str(), MOVEFILE_REPLACE_EXISTING);
}

static void RecordLearn(const std::wstring& query, const std::wstring& key) {
    std::wstring q = Fold(Trim(query));
    if (key.empty() || !g_cfg.learn) return;
    if (!q.empty()) {
        // The typed prefixes also count, so "c", "ch" and "chr" all learn Chrome.
        for (size_t len = 1; len <= q.size() && len <= 12; len++) g_learn[q.substr(0, len)][key] += 1;
    }
    g_usage[key] += 1;
    g_learnDirty = true;
}

// Settings > Reset learning: forget every pick.
static void ResetLearn() {
    g_learn.clear();
    g_usage.clear();
    g_learnDirty = true;
    SaveLearn();
}

static int LearnBonus(const std::wstring& q, const std::wstring& key) {
    if (!g_cfg.learn) return 0;
    int bonus = 0;
    auto it = g_learn.find(q);
    if (it != g_learn.end()) {
        auto jt = it->second.find(key);
        if (jt != it->second.end()) bonus += std::min(jt->second, 10) * 45;
    }
    auto u = g_usage.find(key);
    if (u != g_usage.end()) bonus += std::min(u->second, 20) * 3;
    return bonus;
}

// ---------------------------------------------------------------------------------------------
// Matching
// ---------------------------------------------------------------------------------------------

struct Match {
    int score = 0;               // 0 = no match
    std::vector<int> positions;  // matched character indices, for highlighting
};

static Match MatchToken(const std::wstring& tok, const std::wstring& f, const std::vector<int>& starts,
                        const std::wstring& acronym) {
    Match m;
    if (tok.empty()) return m;
    auto range = [&](int from, int len) {
        for (int i = 0; i < len; i++) m.positions.push_back(from + i);
    };
    if (f == tok) {
        m.score = 1000;
        range(0, (int)tok.size());
        return m;
    }
    if (f.compare(0, tok.size(), tok) == 0) {
        m.score = 900 - std::min<int>((int)(f.size() - tok.size()), 50);
        range(0, (int)tok.size());
        return m;
    }
    for (int s : starts) {
        if (f.compare(s, tok.size(), tok) == 0) {
            m.score = 800 - std::min(s, 50);
            range(s, (int)tok.size());
            return m;
        }
    }
    if (tok.size() >= 2 && acronym.compare(0, tok.size(), tok) == 0) {
        m.score = 760;
        for (size_t i = 0; i < tok.size(); i++) m.positions.push_back(starts[i]);
        return m;
    }
    size_t sub = f.find(tok);
    if (sub != std::wstring::npos && tok.size() >= 2) {
        m.score = 600 - std::min<int>((int)sub, 80);
        range((int)sub, (int)tok.size());
        return m;
    }
    // Fuzzy subsequence; the first letter must start a word so random letters don't match.
    if (tok.size() >= 2) {
        size_t ti = 0;
        int gaps = 0, last = -1;
        std::vector<int> pos;
        for (size_t i = 0; i < f.size() && ti < tok.size(); i++) {
            if (f[i] == tok[ti]) {
                if (ti == 0 && std::find(starts.begin(), starts.end(), (int)i) == starts.end()) continue;
                if (last >= 0) gaps += (int)i - last - 1;
                last = (int)i;
                pos.push_back((int)i);
                ti++;
            }
        }
        if (ti == tok.size() && gaps <= (int)tok.size() * 6) {
            m.score = std::max(100, 400 - gaps * 8);
            m.positions = pos;
        }
    }
    return m;
}

// Whole query first, then each space-separated word must match somewhere.
static Match MatchText(const std::wstring& q, const std::vector<std::wstring>& tokens, const std::wstring& f,
                       const std::vector<int>& starts, const std::wstring& acronym) {
    Match whole = MatchToken(q, f, starts, acronym);
    if (whole.score >= 600 || tokens.size() <= 1) return whole;
    Match all;
    int minScore = 100000;
    for (auto& t : tokens) {
        Match m = MatchToken(t, f, starts, acronym);
        if (!m.score) return whole;
        minScore = std::min(minScore, m.score);
        all.positions.insert(all.positions.end(), m.positions.begin(), m.positions.end());
    }
    all.score = std::max(whole.score, minScore - 60);
    return all;
}

struct WordIndex {
    std::wstring folded;
    std::vector<int> starts;
    std::wstring acronym;
};
static WordIndex MakeWordIndex(const std::wstring& text) {
    AppEntry tmp;
    tmp.name = text;
    tmp.folded = Fold(text);
    PrepareWords(tmp);
    return {tmp.folded, tmp.wordStarts, tmp.acronym};
}

// ---------------------------------------------------------------------------------------------
// Results
// ---------------------------------------------------------------------------------------------

enum class Kind { App, Setting, Command, Calc, Web, Url, Answer, File, Action, Clip, Window, Bookmark, QuickKey };

struct Result {
    Kind kind = Kind::App;
    std::wstring title;
    std::wstring subtitle;  // short kind label ("Application", "Settings")
    std::wstring detail;    // long form (a file path), shown while Alt is held
    std::wstring group;     // section for Start-menu items ("Applications", "Folders"...)
    std::wstring target;    // what Enter opens / runs
    std::wstring copyText;  // what Ctrl+C copies
    std::wstring key;       // learning key
    int app = -1;           // index into g_apps
    int score = 0;
    std::vector<int> hl;    // highlighted characters in the title
    wchar_t glyph = 0;      // icon-font glyph for non-app rows
    bool destructive = false;
    std::wstring body;      // answer cards: the definition or summary
    std::wstring source;    // answer cards: "Dictionary" / "Wikipedia"
    bool content = false;   // a file found by the words inside it (Windows Search index)
};

// ---- Quick answers state ----------------------------------------------------------------------
// Online answers are fetched once per word/topic after typing pauses, then cached for the session.
static std::unordered_map<std::wstring, std::shared_ptr<Answers::Card>> g_cards;  // key -> card (null = none)
static std::wstring g_answerWanted;                                               // key for the current text
static std::atomic<int> g_answerJobs{0};
static Answers::Rates g_rates;
static std::atomic<bool> g_ratesLoading{false};

// ---- File search state ------------------------------------------------------------------------
static std::shared_ptr<Files::Index> g_fileIndex;  // built on a worker thread, swapped in whole
static std::atomic<bool> g_fileBuilding{false};
static double g_fileIndexAt = -1e9;
static std::wstring g_evFor;                       // Everything search the items below answer
static std::vector<Files::EvItem> g_evItems;
static std::wstring g_evAsked;                     // last search sent to Everything
static int g_category = 0;                         // 0 All, 1 Apps, 2 Files, 3 Actions, 4 Clipboard (Ctrl+1-5)
static const wchar_t* kCategoryNames[] = {L"All", L"Applications", L"Files", L"Actions", L"Clipboard"};
// ---- Clipboard history state ------------------------------------------------------------------
static Clip::History g_clip;
static HWND g_prevFg = nullptr;  // the window that was in front before the bar opened (for pasting)
static std::wstring ClipPath() { return DataDir() + L"\\clipboard.tsv"; }
static bool ClipOn() { return g_cfg.clipKeep > 0; }
static void CollectClips(const std::wstring& query);
// ---- Open windows state -----------------------------------------------------------------------
struct OpenWin {
    WinList::Win w;
    WordIndex title, app;  // prepared once when the list arrives, so typing only compares
};
static std::vector<OpenWin> g_windows;
static std::atomic<bool> g_winListing{false};
enum : UINT { WM_APP_WINDOWS = WM_APP + 46 };
// ---- Bookmarks state --------------------------------------------------------------------------
struct BmEntry {
    Bookmarks::Item it;
    WordIndex title;
    std::wstring host;  // folded, "github.com"
};
struct BmLoad {
    std::wstring stamp;
    std::vector<BmEntry> items;
};
static std::vector<BmEntry> g_bookmarks;
static std::wstring g_bmStamp;          // which files (and versions) g_bookmarks came from
static std::atomic<bool> g_bmLoading{false};
static double g_bmCheckedAt = -1e9;
enum : UINT { WM_APP_BOOKMARKS = WM_APP + 47 };
static void StartFileIndex();
static void AskEverything(const std::wstring& search, bool newestFirst);
static void CollectBrowse();
static void CollectActions(const std::wstring& raw, std::vector<Result>& out);
// Preview pane (→)
static bool g_pvOpen = false;
enum { TIMER_PREVIEW = 8 };
// With the preview open the panel widens: results take a narrower left column, the preview the rest.
static const float kPvW = 600.f, kPvH = 620.f;
static const float kListSplitW = 420.f;
static float ListW() { return g_pvOpen ? kListSplitW : BarW(); }
static float ShapeW() { return ListW() + (g_pvOpen ? kPvW : 0.f); }
static void PvSchedule();
static void PvOpen();
static void PvClose();
static void PvFollowSelection();
static void PvScrollBy(float dy);
static void PvPositionHost();
static void DrawPreview();
static void PvReleaseBitmaps();
static bool InList(int xPx);
static std::wstring ResultPath(const Result& r);

static Result FileResult(const std::wstring& name, const std::wstring& path, bool isDir) {
    Result r;
    r.kind = Kind::File;
    r.title = name;
    Files::KindInfo k = Files::KindOf(name, isDir, false);
    std::wstring group = k.group ? k.group : L"", label = k.label ? k.label : L"";
    if (!k.group) {
        size_t dot = name.rfind(L'.');
        std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot + 1);
        CharUpperBuffW(ext.empty() ? nullptr : &ext[0], (DWORD)ext.size());
        group = ext.empty() ? L"Files" : ext + L" Files";
        label = ext.empty() ? L"File" : ext + L" File";
    }
    std::wstring parent = path.substr(0, path.find_last_of(L'\\'));
    std::wstring leaf = parent.substr(parent.find_last_of(L'\\') + 1);
    r.group = group;
    r.subtitle = label + L"  ·  " + leaf;
    r.detail = path;
    r.target = path;
    r.copyText = path;
    r.key = L"f:" + Fold(path);
    return r;
}

// Adds file and folder results for `f` (name words + filters) to `out`.
static void CollectFiles(const Files::Filter& f, const std::wstring& learnQuery, std::vector<Result>& out) {
    std::vector<std::wstring> words = SplitSpaces(f.name);
    const size_t want = g_category == 2 ? 60 : f.any ? 40 : 24;
    // Everything, when it is running, answers asynchronously; its last reply is used meanwhile.
    // It returns the newest few hundred matches; they are scored here like the built-in index.
    if (g_cfg.everything && Files::EverythingWindow()) {
        std::vector<std::wstring> scope;
        if (g_cfg.evScope == 1) {
            scope = Files::DefaultRoots();
            for (auto& x : g_cfg.extraFolders) scope.push_back(x);
        }
        std::wstring search = Files::EverythingSearch(f, g_cfg.evHideSystem, scope);
        if (search != g_evAsked) AskEverything(search, true);
        if (g_evFor != search) return;
        struct EvHit {
            int score;
            const Files::EvItem* it;
        };
        std::vector<EvHit> hits;
        for (auto& it : g_evItems) {
            std::wstring low = Fold(it.name);
            int s = words.empty() ? 500 : Files::ScoreName(low, words);
            if (!words.empty() && !s) s = 300;  // matched by Everything's own rules (diacritics, paths...)
            hits.push_back({s, &it});
        }
        size_t n = std::min(hits.size(), want);
        // Best score first; the list is already newest first, so stable_sort keeps that for ties.
        std::stable_sort(hits.begin(), hits.end(), [](const EvHit& a, const EvHit& b) { return a.score > b.score; });
        for (size_t i = 0; i < n; i++) {
            const Files::EvItem& it = *hits[i].it;
            std::wstring path = it.path + L"\\" + it.name;
            Result r = FileResult(it.name, path, it.isDir);
            r.score = hits[i].score + LearnBonus(learnQuery, r.key);
            if (!words.empty()) {
                std::wstring low = Fold(it.name);
                for (auto& w : words) {
                    size_t at = low.find(w);
                    for (size_t k = 0; at != std::wstring::npos && k < w.size(); k++) r.hl.push_back((int)(at + k));
                }
            }
            out.push_back(std::move(r));
        }
        return;
    }
    auto ix = g_fileIndex;
    if (!ix) return;
    struct Hit {
        int score;
        const Files::Entry* e;
    };
    std::vector<Hit> hits;
    for (auto& e : ix->entries) {
        std::wstring_view low = ix->Lower(e);
        int s = words.empty() ? 1 : Files::ScoreName(low, words);
        if (!s) continue;
        if (f.any && !Files::PassesFilter(f, low, e.isDir, e.size, e.mtime)) continue;
        hits.push_back({s, &e});
    }
    // Best score first; newer files win ties.
    size_t n = std::min(hits.size(), want);
    std::partial_sort(hits.begin(), hits.begin() + n, hits.end(), [](const Hit& a, const Hit& b) {
        return a.score != b.score ? a.score > b.score : a.e->mtime > b.e->mtime;
    });
    for (size_t i = 0; i < n; i++) {
        const Files::Entry& e = *hits[i].e;
        Result r = FileResult(std::wstring(ix->Name(e)), ix->Path(e), e.isDir);
        r.score = hits[i].score + LearnBonus(learnQuery, r.key);
        if (!words.empty()) {  // highlight the first match of each word
            std::wstring_view low = ix->Lower(e);
            for (auto& w : words) {
                size_t at = low.find(w);
                for (size_t k = 0; at != std::wstring_view::npos && k < w.size(); k++) r.hl.push_back((int)(at + k));
            }
        }
        out.push_back(std::move(r));
    }
}

static bool AllLetters(const std::wstring& s) {
    for (wchar_t c : s)
        if (!iswalpha(c) && c != L'-' && c != L'\'') return false;
    return !s.empty();
}

// Which online answer (if any) the text asks for: "d:<word>" for a definition, "w:<topic>" for
// a Wikipedia summary.
static std::wstring AnswerKey(const std::wstring& raw) {
    std::wstring t = Trim(raw);
    std::wstring f;
    for (wchar_t c : t) f += towlower(c);
    for (const wchar_t* p : {L"define ", L"definition of ", L"meaning of ", L"what does "}) {
        size_t n = wcslen(p);
        if (f.compare(0, n, p) == 0) {
            std::wstring w = Trim(f.substr(n));
            if (w.size() > 5 && w.compare(w.size() - 5, 5, L" mean") == 0) w = Trim(w.substr(0, w.size() - 5));
            return AllLetters(w) ? L"d:" + w : L"";
        }
    }
    for (const wchar_t* p : {L"wiki ", L"wikipedia ", L"what is ", L"what are ", L"who is ", L"who was ",
                             L"who are ", L"tell me about ", L"what was "}) {
        size_t n = wcslen(p);
        if (f.compare(0, n, p) == 0) {
            std::wstring topic = Trim(t.substr(n));
            while (!topic.empty() && (topic.back() == L'?' || topic.back() == L'.')) topic.pop_back();
            return topic.size() >= 2 ? L"w:" + topic : L"";
        }
    }
    if (!f.empty() && f.back() == L'?') {
        std::wstring topic = Trim(t.substr(0, t.size() - 1));
        return topic.size() >= 2 ? L"w:" + topic : L"";
    }
    // A single plain word gets a definition, like Spotlight's dictionary results.
    if (f.size() >= 3 && f.size() <= 30 && AllLetters(f)) return L"d:" + f;
    return L"";
}

// Actions panel (Ctrl+K), in the spirit of Raycast's action menu.
enum class ActId { Open, Admin, Location, Properties, CopyPath, CopyName, CopyResult, CopyUrl, Uninstall, QuickLook, OpenWith,
                   ClipDelete, CloseWindow };
struct Action {
    ActId id;
    std::wstring name;
    std::vector<std::wstring> keys;  // shortcut keycaps shown on the right
    wchar_t glyph;
    bool danger = false;
};
static bool g_actOpen = false;
static std::vector<Action> g_actAll;  // actions for the selected result
static std::vector<int> g_actShown;   // indexes into g_actAll after filtering
static int g_actSel = 0;
static std::wstring g_actFilter;

static std::vector<Result> g_results;
static std::vector<std::wstring> g_header;  // section title drawn above result i (empty = none)
static std::vector<float> g_itemY;          // top of each result row inside the list
static std::vector<float> g_itemH;          // height of each result row
static float CardHeight(const struct Result& r);
static void LoadRates(bool fetchIfStale);
static float g_contentH = 0;                // full list height
static float g_scrollY = 0;                 // list scroll offset
static int g_sel = 0;
static std::wstring g_text;
static int g_caret = 0, g_anchor = 0;
static int g_confirm = -1;  // index of a destructive result armed for a second Enter
static Calc::Context g_calcCtx;
static std::vector<std::pair<std::wstring, std::wstring>> g_extraPages;  // title, uri (Settings)

struct PageIndex {
    const PageDef* def;
    WordIndex title;
    std::wstring keywords;  // folded
    bool command;
};
static std::vector<PageIndex> g_pages;

static void BuildPageIndex() {
    for (auto& p : kSettingsPages) g_pages.push_back({&p, MakeWordIndex(p.title), Fold(p.keywords), false});
    for (auto& p : kMoreSettingsPages) g_pages.push_back({&p, MakeWordIndex(p.title), Fold(p.keywords), false});
    for (auto& p : kCommandDefs) g_pages.push_back({&p, MakeWordIndex(p.title), Fold(p.keywords), true});
}

static wchar_t CommandGlyph(const std::wstring& id) {
    if (id == L"lock") return 0xE72E;
    if (id == L"sleep" || id == L"hibernate") return 0xE708;
    if (id == L"shutdown") return 0xE7E8;
    if (id == L"restart") return 0xE777;
    if (id == L"signout") return 0xF3B1;
    if (id == L"emptyrecyclebin") return 0xE74D;
    if (id == L"terminal") return 0xE756;
    if (id == L"explorer") return 0xEC50;
    if (id == L"taskmgr") return 0xE9D9;
    return 0xE713;
}

static bool IsDestructive(const std::wstring& id) {
    return id == L"shutdown" || id == L"restart" || id == L"signout" || id == L"hibernate" ||
           id == L"emptyrecyclebin";
}

static bool LooksLikeUrl(const std::wstring& t) {
    if (t.empty() || t.find(L' ') != std::wstring::npos) return false;
    std::wstring f = Fold(t);
    if (f.rfind(L"http://", 0) == 0 || f.rfind(L"https://", 0) == 0) return f.size() > 8;
    if (f.rfind(L"localhost", 0) == 0) return true;
    size_t host = f.find_first_of(L"/?#");
    std::wstring h = f.substr(0, host);
    size_t colon = h.find(L':');
    if (colon != std::wstring::npos) h = h.substr(0, colon);
    size_t dot = h.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 2 > h.size()) return false;
    std::wstring tld = h.substr(dot + 1);
    if (tld.size() < 2 || tld.size() > 24) return false;
    for (wchar_t c : tld)
        if (!iswalpha(c)) return false;
    for (wchar_t c : h)
        if (!(iswalnum(c) || c == L'.' || c == L'-')) return false;
    // "file.exe", "notes.txt" are not sites.
    static const wchar_t* fileExts[] = {L"exe", L"txt", L"pdf", L"doc", L"docx", L"png", L"jpg", L"lnk", L"msi", L"zip"};
    for (auto e : fileExts)
        if (tld == e) return false;
    return true;
}

// ---- Search inside files (Windows Search index) ----------------------------------------------
// The SQL for the current text is also the cache key. Results arrive on WM_APP_CONTENT after a
// short pause in typing, and are listed in their own section near the end.
static std::unordered_map<std::wstring, std::shared_ptr<std::vector<Contents::Hit>>> g_contentCache;  // null = in flight
static std::wstring g_contentWanted;  // SQL the current text asks for
static std::wstring g_contentLabel;   // the words, for the section header
static std::atomic<int> g_contentJobs{0};
enum : UINT { WM_APP_CONTENT = WM_APP + 48 };
enum { TIMER_CONTENT = 11 };

// The text with plain-English dates turned into filters ("report from last week" -> "report date:week").
static std::wstring EffectiveText() {
    std::wstring raw = Trim(g_text);
    std::wstring nat = Files::Natural(raw);
    return nat.empty() ? raw : nat;
}

static bool IsContentPrefix(const std::wstring& folded) {
    return folded.rfind(L"content:", 0) == 0 || folded.rfind(L"in:", 0) == 0;
}

// What the current text asks to find inside files; false when it shouldn't search inside files.
static bool ContentRequest(Contents::Request& rq, std::wstring* label) {
    if (!g_cfg.files || !g_cfg.contents || g_category == 1 || g_category == 3 || g_category == 4) return false;
    std::wstring raw = Trim(g_text);
    if (raw.empty() || raw[0] == L'?') return false;
    std::wstring f = Fold(raw);
    for (auto& e : kEngines)
        if (f.rfind(e.prefix, 0) == 0) return false;
    if (f.rfind(L"clip:", 0) == 0) return false;
    if (IsContentPrefix(f)) {
        rq.words = SplitSpaces(Trim(f.substr(f.find(L':') + 1)));
    } else {
        Files::Filter ff = Files::ParseFilter(EffectiveText());
        rq.words = SplitSpaces(Fold(ff.name));
        rq.after = ff.after, rq.before = ff.before, rq.ext = ff.ext, rq.kind = ff.kind;
    }
    size_t letters = 0;
    for (auto& w : rq.words) letters += w.size();
    if (letters < 3) return false;
    static const std::wstring profile = KnownFolder(FOLDERID_Profile);
    rq.scopes.push_back(profile);
    for (auto& x : g_cfg.extraFolders)
        if (_wcsnicmp(x.c_str(), profile.c_str(), profile.size()) != 0) rq.scopes.push_back(x);
    if (label) {
        label->clear();
        for (auto& w : rq.words) *label += (label->empty() ? L"" : L" ") + w;
    }
    return true;
}

// The index query for the current text (also the cache key), or "" when there is none.
static std::wstring ContentSql(std::wstring* label = nullptr) {
    Contents::Request rq;
    return ContentRequest(rq, label) ? Contents::BuildSql(rq) : L"";
}

// Adds the index's answer for the current text, skipping files already listed by name.
static void AddContentHits() {
    std::wstring label;
    std::wstring sql = ContentSql(&label);
    auto it = sql.empty() ? g_contentCache.end() : g_contentCache.find(sql);
    if (it == g_contentCache.end() || !it->second) return;
    g_contentLabel = label;
    for (auto& h : *it->second) {
        bool dup = false;
        for (auto& r : g_results)
            if (r.kind == Kind::File && _wcsicmp(r.target.c_str(), h.path.c_str()) == 0) {
                dup = true;
                break;
            }
        if (dup) continue;
        Result r = FileResult(h.name, h.path, false);
        r.content = true;
        r.score = 100;
        g_results.push_back(std::move(r));
    }
}

static void CollectResults() {
    g_actOpen = false;  // the panel belonged to the old selection
    g_actFilter.clear();
    g_results.clear();
    g_header.clear();
    g_itemY.clear();
    g_itemH.clear();
    g_contentH = 0;
    g_sel = 0;
    g_scrollY = 0;
    g_confirm = -1;
    std::wstring raw = Trim(g_text);
    if (raw.empty()) {
        if (g_category) CollectBrowse();  // a category with no text lists everything in it
        return;
    }
    // Clipboard history: the Clipboard category (Ctrl+5) or "clip:" searches what you copied.
    if (g_category == 4 || Fold(raw).rfind(L"clip:", 0) == 0) {
        CollectClips(g_category == 4 ? raw : Trim(raw.substr(5)));
        return;
    }

    // "content:words" (or "in:words") searches only inside files.
    if (IsContentPrefix(Fold(raw))) {
        AddContentHits();
        return;
    }
    // File filters ("kind:pdf report", "ext:docx", "size:>10mb", "date:week", or plain English
    // like "report from last week") search files only.
    Files::Filter ff = Files::ParseFilter(EffectiveText());
    if (ff.any) {
        if (g_cfg.files) {
            CollectFiles(ff, Fold(raw), g_results);
            AddContentHits();
        }
        return;
    }

    // Web prefixes: "?" uses the default engine, "g:", "y:" ... pick one.
    int engine = -1;
    std::wstring webQuery;
    if (raw[0] == L'?') {
        engine = g_cfg.webEngine;
        webQuery = Trim(raw.substr(1));
    } else {
        for (int i = 0; i < (int)ARRAYSIZE(kEngines); i++) {
            size_t pl = wcslen(kEngines[i].prefix);
            if (raw.size() >= pl && _wcsnicmp(raw.c_str(), kEngines[i].prefix, pl) == 0) {
                engine = i;
                webQuery = Trim(raw.substr(pl));
            }
        }
    }
    if (engine >= 0) {
        Result r;
        r.kind = Kind::Web;
        r.glyph = 0xE721;
        r.title = webQuery.empty() ? std::wstring(L"Search ") + kEngines[engine].name
                                   : webQuery;
        r.subtitle = std::wstring(L"Search ") + kEngines[engine].name;
        r.target = webQuery.empty() ? std::wstring(kEngines[engine].url).substr(0, std::wstring(kEngines[engine].url).find(L'/', 8))
                                    : std::wstring(kEngines[engine].url) + UrlEncode(webQuery);
        r.copyText = webQuery;
        g_results.push_back(r);
        return;
    }

    std::wstring q = Fold(raw);
    std::vector<std::wstring> tokens = SplitSpaces(q);

    // Quick Keys: "gh saerch" -> github.com/search?q=saerch. The row leads; the normal search still runs.
    for (auto& k : g_cfg.quickKeys) {
        if (q != k.key && q.rfind(k.key + L" ", 0) != 0) continue;
        std::wstring rest = Trim(raw.substr(std::min(raw.size(), k.key.size())));
        bool takesText = k.target.find(L"{q}") != std::wstring::npos;
        Result r;
        r.kind = Kind::QuickKey;
        r.glyph = 0xE765;
        r.key = L"qk:" + k.key;
        if (takesText && rest.empty()) {
            r.title = k.title + L"…";
            r.subtitle = L"Type what to look for after \u201C" + k.key + L"\u201D";
            r.target = L"fill|" + k.key + L" ";
            r.group = L"bare";  // just the keyword so far: apps named like it stay on top
        } else {
            std::wstring t = k.target;
            if (takesText) {
                bool url = t.find(L"://") != std::wstring::npos || Fold(t).rfind(L"mailto:", 0) == 0;
                std::wstring v = rest;
                if (url) {
                    v = UrlEncode(rest);
                    if (Fold(t).rfind(L"mailto:", 0) == 0)  // mail apps want %20, not +
                        for (size_t at; (at = v.find(L'+')) != std::wstring::npos;) v.replace(at, 1, L"%20");
                }
                for (size_t at; (at = t.find(L"{q}")) != std::wstring::npos;) t.replace(at, 3, v);
            }
            r.title = takesText ? rest : k.title;
            r.subtitle = takesText ? k.title : L"Quick Key";
            r.detail = t;
            r.target = t;
        }
        r.copyText = r.target.rfind(L"fill|", 0) == 0 ? k.key : r.target;
        g_results.push_back(std::move(r));
        break;
    }

    // Calculator and unit conversion
    Calc::Result cr;
    if (g_cfg.calc) cr = Calc::Evaluate(raw, Calc::SystemLocale(), g_calcCtx);
    bool calcOk = g_cfg.calc && cr.status == Calc::Status::Ok;

    std::vector<Result> rs;
    for (int i = 0; i < (int)g_apps.size(); i++) {
        const AppEntry& a = g_apps[i];
        Match m = MatchText(q, tokens, a.folded, a.wordStarts, a.acronym);
        if (!m.score) continue;
        Result r;
        r.kind = Kind::App;
        r.app = i;
        r.title = a.name;
        r.subtitle = a.kindLabel;
        r.group = a.group;
        r.detail = a.target;  // shown while Alt is held
        r.target = a.parsing;
        r.copyText = a.target.empty() ? a.name : a.target;
        r.key = a.key;
        r.hl = std::move(m.positions);
        r.score = m.score + LearnBonus(q, a.key);
        rs.push_back(std::move(r));
    }
    for (auto& p : g_pages) {
        if (p.command ? !g_cfg.commands : !g_cfg.settingsPages) continue;
        Match m = MatchText(q, tokens, p.title.folded, p.title.starts, p.title.acronym);
        int score = m.score;
        if (!score && q.size() >= 3) {
            // Keyword hit: every typed word starts a keyword.
            std::vector<std::wstring> kws = SplitSpaces(p.keywords);
            bool all = true;
            for (auto& t : tokens) {
                bool hit = false;
                for (auto& k : kws)
                    if (k.compare(0, t.size(), t) == 0) hit = true;
                if (!hit) all = false;
            }
            if (all) score = 450;
        }
        if (!score) continue;
        Result r;
        r.kind = p.command ? Kind::Command : Kind::Setting;
        r.title = p.def->title;
        r.target = p.def->uri;
        r.copyText = p.def->title;
        r.key = std::wstring(p.command ? L"cmd:" : L"set:") + p.def->uri;
        r.hl = std::move(m.positions);
        if (p.command) {
            r.glyph = CommandGlyph(p.def->uri);
            r.destructive = IsDestructive(p.def->uri);
            r.subtitle = L"Command";
        } else {
            r.glyph = 0xE713;
            r.subtitle = L"Settings";
            r.detail = p.def->uri;
        }
        // Settings rank just below equally good app matches.
        r.score = score - 40 + LearnBonus(q, r.key);
        rs.push_back(std::move(r));
    }
    std::stable_sort(rs.begin(), rs.end(), [](const Result& a, const Result& b) { return a.score > b.score; });
    // Same-named rows look like a mistake: a Settings page and a command ("Bluetooth"), or two
    // shortcuts with one name ("Samples"). Keep the better-scored one of each.
    {
        std::vector<std::wstring> seenApp, seenSys;
        std::vector<Result> uniq;
        for (auto& r : rs) {
            auto& seen = r.kind == Kind::App ? seenApp : seenSys;
            std::wstring f = Fold(r.title);
            if (std::find(seen.begin(), seen.end(), f) != seen.end()) continue;
            seen.push_back(f);
            uniq.push_back(std::move(r));
        }
        rs = std::move(uniq);
    }
    if ((int)rs.size() > kMaxResults) rs.resize(kMaxResults);

    bool strongApp = !rs.empty() && rs[0].score >= 800;
    if (calcOk && !(cr.loneConstant && strongApp)) {
        Result r;
        r.kind = Kind::Calc;
        r.glyph = 0xE8EF;
        std::wstring shown = cr.display.empty() ? Calc::Format(cr.value, Calc::SystemLocale()) : cr.display;
        r.title = L"= " + shown;
        r.subtitle = raw;
        r.copyText = cr.insertable.empty() ? shown : cr.insertable;
        r.target = r.copyText;
        g_results.push_back(r);
    }
    // Currency: "100 usd to inr", "$20 in euros", "50 gbp" (to the local currency).
    if (!calcOk && g_cfg.calc && g_cfg.onlineAnswers) {
        Answers::CurrencyQuery cq;
        if (!g_rates.perUsd.empty() && Answers::ParseCurrency(raw, g_rates, cq)) {
            if (cq.to.empty()) {
                wchar_t code[9] = {};
                GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SINTLSYMBOL, code, 9);
                cq.to = code;
                if (cq.to == cq.from || !g_rates.perUsd.count(cq.to)) cq.to = cq.from == L"USD" ? L"EUR" : L"USD";
            }
            double v = cq.amount / g_rates.perUsd[cq.from] * g_rates.perUsd[cq.to];
            wchar_t num[64], amt[64];
            swprintf(num, 64, L"%.2f", v);
            swprintf(amt, 64, L"%.2f", cq.amount);
            auto pretty = [](const wchar_t* n) {
                wchar_t out[96] = {};
                NUMBERFMTW nf = {2, 1, 3, (LPWSTR)L".", (LPWSTR)L",", 1};
                GetNumberFormatEx(LOCALE_NAME_USER_DEFAULT, 0, n, &nf, out, 96);
                return std::wstring(out[0] ? out : n);
            };
            Result r;
            r.kind = Kind::Calc;
            r.group = L"Currency";
            r.glyph = 0xE8C7;
            r.title = L"= " + pretty(num) + L" " + cq.to;
            r.subtitle = pretty(amt) + L" " + cq.from + L"  →  " + cq.to;
            r.copyText = num;
            r.target = num;
            g_results.push_back(r);
            LoadRates(true);  // refreshes in the background when the cached rates are over 12 hours old
        } else if (g_rates.perUsd.empty() && !g_ratesLoading) {
            // Rates load in the background; the result appears when they arrive.
            std::wstring f = Fold(raw);
            bool digit = f.find_first_of(L"0123456789") != std::wstring::npos;
            if (digit && f.find_first_of(L"$€£₹¥") != std::wstring::npos) LoadRates(true);
            else if (digit) {
                Answers::Rates probe;
                for (auto c : {L"USD", L"EUR", L"GBP", L"INR", L"JPY", L"AED", L"CNY", L"AUD", L"CAD", L"SAR"}) probe.perUsd[c] = 1;
                Answers::CurrencyQuery tmp;
                if (Answers::ParseCurrency(raw, probe, tmp)) LoadRates(true);
            }
        }
    }
    // World clock and date maths: "time in tokyo", "10am pst to ist", "days until christmas"
    if (!calcOk && g_cfg.clock) {
        When::Answer wa;
        if (When::Evaluate(raw, wa)) {
            Result r;
            r.kind = Kind::Calc;
            r.group = wa.section;
            r.glyph = wa.section == L"World Clock" ? 0xE823 : 0xE787;
            r.title = wa.title;
            r.subtitle = wa.subtitle;
            r.copyText = wa.copy;
            r.target = wa.copy;
            g_results.push_back(r);
        }
    }
    // Definitions and Wikipedia summaries already fetched for this text.
    if (g_cfg.onlineAnswers) {
        std::wstring key = AnswerKey(raw);
        auto it = key.empty() ? g_cards.end() : g_cards.find(key);
        if (it != g_cards.end() && it->second) {
            const Answers::Card& c = *it->second;
            Result r;
            r.kind = Kind::Answer;
            r.group = c.section;
            r.glyph = c.section == L"Definition" ? 0xE82D : 0xE774;
            r.title = c.title;
            r.subtitle = c.subtitle;
            r.body = c.body;
            r.source = c.source;
            r.target = c.url;
            r.copyText = c.title + L"\r\n" + c.body;
            g_results.push_back(r);
        }
    }
    if (LooksLikeUrl(raw) && !strongApp) {
        Result r;
        r.kind = Kind::Url;
        r.glyph = 0xE71B;
        r.title = raw;
        r.subtitle = L"Website";
        std::wstring f = Fold(raw);
        r.target = (f.rfind(L"http", 0) == 0) ? raw : L"https://" + raw;
        r.copyText = r.target;
        g_results.push_back(r);
    }
    for (auto& r : rs) g_results.push_back(std::move(r));
    // Open windows: a good match on the title or the program's name ("chrome", "excel").
    if (g_cfg.windows && q.size() >= 2) {
        for (auto& ow : g_windows) {
            if (!IsWindow(ow.w.hwnd)) continue;
            Match mt = MatchText(q, tokens, ow.title.folded, ow.title.starts, ow.title.acronym);
            Match ma = MatchText(q, tokens, ow.app.folded, ow.app.starts, ow.app.acronym);
            int score = std::max(mt.score, ma.score);
            if (score < 600) continue;  // fuzzy hits in long titles are mostly noise
            Result r;
            r.kind = Kind::Window;
            r.glyph = 0xE737;
            r.title = ow.w.title;
            r.subtitle = ow.w.app.empty() ? L"Window" : ow.w.app;
            r.detail = ow.w.exe;
            r.target = std::to_wstring((unsigned long long)(ULONG_PTR)ow.w.hwnd);
            r.copyText = ow.w.title;
            r.key = L"win:" + Fold(ow.w.app);
            if (mt.score >= ma.score) r.hl = std::move(mt.positions);
            r.score = score - 100 + LearnBonus(q, r.key);
            g_results.push_back(std::move(r));
        }
    }
    // Browser bookmarks: a good match on the title or the site ("github", "docs.google").
    if (g_cfg.bookmarks && q.size() >= 2) {
        bool oneWord = tokens.size() == 1;
        for (auto& b : g_bookmarks) {
            Match m = MatchText(q, tokens, b.title.folded, b.title.starts, b.title.acronym);
            int score = m.score;
            if (oneWord && score < 650) {
                size_t at = b.host.find(q);
                if (at == 0) score = 700;
                else if (at != std::wstring::npos && b.host[at - 1] == L'.') score = 650;
            }
            if (score < 600) continue;
            Result r;
            r.kind = Kind::Bookmark;
            r.glyph = 0xE734;
            r.title = b.it.title.empty() ? b.it.url : b.it.title;
            r.subtitle = Bookmarks::Host(b.it.url);
            r.detail = b.it.url;
            r.target = b.it.url;
            r.copyText = b.it.url;
            r.key = L"bm:" + b.it.url;
            if (score == m.score) r.hl = std::move(m.positions);
            r.score = score - 120 + LearnBonus(q, r.key);
            g_results.push_back(std::move(r));
        }
    }
    // One letter is too vague for files, except when the Files category asks for files only.
    if (g_cfg.files && (q.size() >= 2 || g_category == 2)) CollectFiles(ff, q, g_results);
    AddContentHits();  // files with these words inside, once the index has answered
    CollectActions(raw, g_results);  // timer, reminder, note, email
    // The web search row is the fallback (unless turned off in Settings).
    if (g_cfg.webRow) {
        Result r;
        r.kind = Kind::Web;
        r.glyph = 0xE721;
        r.title = raw;
        r.subtitle = std::wstring(L"Search ") + kEngines[g_cfg.webEngine].name;
        r.target = std::wstring(kEngines[g_cfg.webEngine].url) + UrlEncode(raw);
        r.copyText = raw;
        g_results.push_back(r);
    }
}

// Spotlight-style sections, one per kind of thing: Applications first, then each file kind from
// the Start menu (Folders, PDF Documents, Web Pages...) in order of their best match, then
// Settings, Commands and the web. A maths result, when there is one, leads. Each section shows
// a few results so the list stays short; Ctrl+Up/Down jumps between sections.
static void GroupResults() {
    std::vector<Result> in = std::move(g_results);
    g_results.clear();
    g_header.clear();
    std::vector<bool> used(in.size(), false);
    auto take = [&](int i, const std::wstring& header) {
        used[i] = true;
        g_header.push_back(header);
        g_results.push_back(std::move(in[i]));
    };
    auto section = [&](auto match, const std::wstring& title, int cap) {
        int n = 0;
        for (int i = 0; i < (int)in.size() && n < cap; i++) {
            if (used[i] || !match(in[i])) continue;
            take(i, n == 0 ? title : L"");
            n++;
        }
    };
    auto isApp = [](const Result& r) { return r.kind == Kind::App && r.group == L"Applications"; };
    auto isFile = [](const Result& r) { return r.kind == Kind::File || (r.kind == Kind::App && r.group != L"Applications"); };
    auto isAction = [](const Result& r) {
        return r.kind == Kind::Setting || r.kind == Kind::Command || r.kind == Kind::Action;
    };
    // Category filter (Ctrl+1-4): drop everything outside it.
    if (g_category)
        for (int i = 0; i < (int)in.size(); i++) {
            const Result& r = in[i];
            bool keep = g_category == 1   ? isApp(r) || r.kind == Kind::Window
                        : g_category == 2 ? isFile(r)
                        : g_category == 3 ? isAction(r)
                                          : r.kind == Kind::Clip;
            if (!keep) used[i] = true;
        }
    // A category or a file filter is a request to see more of one kind.
    bool focused = g_category != 0 || Files::ParseFilter(EffectiveText()).any || Trim(g_text).empty() ||
                   IsContentPrefix(Fold(Trim(g_text)));
    int few = focused ? 60 : 4;

    section([](const Result& r) { return r.kind == Kind::QuickKey && r.group != L"bare"; }, L"Quick Key", 1);
    // Instant answers lead: Calculator, Currency, World Clock or Date.
    for (int i = 0; i < (int)in.size(); i++)
        if (!used[i] && in[i].kind == Kind::Calc) take(i, in[i].group.empty() ? L"Calculator" : in[i].group);
    section(isApp, L"Applications", focused ? 200 : 7);
    section([](const Result& r) { return r.kind == Kind::QuickKey; }, L"Quick Key", 1);
    {  // open windows, best match first
        std::vector<int> idx;
        for (int i = 0; i < (int)in.size(); i++)
            if (!used[i] && in[i].kind == Kind::Window) idx.push_back(i);
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return in[a].score > in[b].score; });
        for (int k = 0; k < (int)idx.size() && k < (focused ? 60 : 4); k++) take(idx[k], k == 0 ? L"Open Windows" : L"");
    }
    section([](const Result& r) { return r.kind == Kind::Action; }, L"Actions", 6);
    {  // bookmarks, best match first
        std::vector<int> idx;
        for (int i = 0; i < (int)in.size(); i++)
            if (!used[i] && in[i].kind == Kind::Bookmark) idx.push_back(i);
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return in[a].score > in[b].score; });
        for (int k = 0; k < (int)idx.size() && k < (focused ? 60 : 4); k++) take(idx[k], k == 0 ? L"Bookmarks" : L"");
    }
    // Each file kind gets its own section, ordered by its best match.
    std::vector<std::pair<std::wstring, int>> kinds;  // group, best score
    for (int i = 0; i < (int)in.size(); i++) {
        if (used[i] || !isFile(in[i]) || in[i].content) continue;
        auto it = std::find_if(kinds.begin(), kinds.end(), [&](auto& k) { return k.first == in[i].group; });
        if (it == kinds.end()) kinds.push_back({in[i].group, in[i].score});
        else it->second = std::max(it->second, in[i].score);
    }
    std::stable_sort(kinds.begin(), kinds.end(), [](auto& a, auto& b) { return a.second > b.second; });
    for (auto& g : kinds) {
        // Within a section, best score first.
        std::vector<int> idx;
        for (int i = 0; i < (int)in.size(); i++)
            if (!used[i] && isFile(in[i]) && !in[i].content && in[i].group == g.first) idx.push_back(i);
        std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return in[a].score > in[b].score; });
        for (int k = 0; k < (int)idx.size() && k < few; k++) take(idx[k], k == 0 ? g.first : L"");
    }
    section([](const Result& r) { return r.content; }, L"Documents containing \u201C" + g_contentLabel + L"\u201D", focused ? 60 : 5);
    section([](const Result& r) { return r.kind == Kind::Answer && r.group == L"Definition"; }, L"Definition", 1);
    section([](const Result& r) { return r.kind == Kind::Answer && r.group == L"Wikipedia"; }, L"Wikipedia", 1);
    section([](const Result& r) { return r.kind == Kind::Setting; }, L"Settings", focused ? 60 : 5);
    section([](const Result& r) { return r.kind == Kind::Command; }, L"Commands", focused ? 60 : 4);
    section([](const Result& r) { return r.kind == Kind::Url; }, L"Website", 1);
    section([](const Result& r) { return r.kind == Kind::Clip; }, L"Clipboard", (int)Clip::kMaxEntries);
    if (!g_category) section([](const Result& r) { return r.kind == Kind::Web; }, L"Search the Web", 1);
    // Row positions inside the list (answer cards are taller than rows).
    g_itemY.clear();
    g_itemH.clear();
    float y = kListTop;
    for (size_t i = 0; i < g_results.size(); i++) {
        if (!g_header[i].empty()) y += kHeadH;
        float h = g_results[i].kind == Kind::Answer ? CardHeight(g_results[i]) : kRowH;
        g_itemY.push_back(y);
        g_itemH.push_back(h);
        y += h;
    }
    g_contentH = g_results.empty() ? 0 : y + kPad;
}

static void RunSearch() {
    CollectResults();
    GroupResults();
}

// ---------------------------------------------------------------------------------------------
// Rendering state
// ---------------------------------------------------------------------------------------------

static HWND g_hwnd = nullptr;
static HINSTANCE g_hinst = nullptr;
static ID2D1Factory1* g_d2d = nullptr;
static IDWriteFactory* g_dw = nullptr;
// The window has no redirection surface: DirectComposition shows a premultiplied-alpha swap
// chain, so the shape can be any size and roundness with a soft shadow around it.
static ID3D11Device* g_d3d = nullptr;
static ID2D1Device* g_d2dDev = nullptr;
static ID2D1DeviceContext* g_rt = nullptr;
static IDXGISwapChain1* g_swap = nullptr;
static ID2D1Bitmap1* g_backbuf = nullptr;
static IDCompositionDevice* g_dcomp = nullptr;
static IDCompositionTarget* g_dtarget = nullptr;
static IDCompositionVisual* g_visual = nullptr;
static UINT g_bufW = 0, g_bufH = 0;
static ID2D1SolidColorBrush* g_brush = nullptr;
static IDWriteTextFormat* g_fmtInput = nullptr;
static IDWriteTextFormat* g_fmtTitle = nullptr;
static IDWriteTextFormat* g_fmtSub = nullptr;
static IDWriteTextFormat* g_fmtGlyph = nullptr;
static IDWriteTextFormat* g_fmtHint = nullptr;
static IDWriteTextFormat* g_fmtBig = nullptr;
static IDWriteTextFormat* g_fmtKey = nullptr;      // keycap labels
static IDWriteTextFormat* g_fmtMag = nullptr;      // search-field magnifier
static IDWriteTextFormat* g_fmtGlyphSm = nullptr;  // action panel icons
static IDWriteTextFormat* g_fmtHead = nullptr;     // section headers
static IDWriteTextFormat* g_fmtCardTitle = nullptr;  // answer card heading
static IDWriteTextFormat* g_fmtCardBody = nullptr;   // answer card text (wraps)
static const wchar_t* g_iconFont = L"Segoe MDL2 Assets";
static IDWriteTextFormat* g_fmtAct = nullptr;  // action panel rows
static float g_scale = 1.f;  // DPI / 96
static bool g_visible = false;
static bool g_dark = true;
static D2D1_COLOR_F g_accent = D2D1::ColorF(0.0f, 0.47f, 0.84f);
static double g_shownAt = 0;
static float g_selPix = 0;    // animated selection position (list DIPs)
static bool g_caretOn = true;
static std::wstring g_toast;  // short message shown in the input area ("Copied")
static double g_toastAt = -1e9;
static POINT g_winPos = {};   // window position in screen pixels (where it is now)
// Smooth geometry: the shape glides from its old size/position to the new one. g_tgtPos is where
// the window settles (shape at kMargin inside it); during a transition the window covers both.
static POINT g_tgtPos = {};
static float g_curL = 0, g_curW = 680.f, g_curH = 52.f;  // shape left (screen px), width/height (DIPs)
static float g_fromL = 0, g_fromW = 0, g_fromH = 0, g_toL = 0, g_toW = 0, g_toH = 0;
static double g_geoStart = 0;
static bool g_geoAnim = false;
static float g_drawW = 680.f;  // shape width for the frame being drawn
static RECT g_monRc = {};     // monitor the bar is on, in screen pixels

// Holding Alt reveals file paths; holding Ctrl reveals the Ctrl+1-9 shortcuts.
// Alt only counts once it has been released after opening, since Alt+Space opens the bar.
static bool g_altArmed = false, g_altShow = false, g_ctrlShow = false;

struct Palette {
    D2D1_COLOR_F tint, base, text, sub, faint, selText, selSub, divider, field, panel, keycap, edge;
};
static Palette g_pal;

static void BuildWallBrush();
static void SetThemeChanged();  // the Settings window follows the theme (defined with it)

// Menus (the tray menu) and common dialogs follow the app's theme through uxtheme's
// SetPreferredAppMode (ordinal 135, Windows 10 1903+); without it they are always light.
static void ApplyAppMode(bool dark) {
    typedef int(WINAPI * SetPreferredAppMode_t)(int);
    typedef void(WINAPI * FlushMenuThemes_t)();
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    static auto setMode = (SetPreferredAppMode_t)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    static auto flush = (FlushMenuThemes_t)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (setMode) setMode(dark ? 2 /*ForceDark*/ : 3 /*ForceLight*/);
    if (flush) flush();
}

// Windows' own accent colour (the one Settings > Personalization > Colours shows).
static bool SystemAccent(float& r, float& g, float& b) {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr,
                     &v, &sz) == ERROR_SUCCESS) {  // 0xAABBGGRR
        r = (v & 0xFF) / 255.f, g = ((v >> 8) & 0xFF) / 255.f, b = ((v >> 16) & 0xFF) / 255.f;
        return true;
    }
    DWORD col = 0;
    BOOL opaque = FALSE;
    if (FAILED(DwmGetColorizationColor(&col, &opaque))) return false;
    r = ((col >> 16) & 0xFF) / 255.f, g = ((col >> 8) & 0xFF) / 255.f, b = (col & 0xFF) / 255.f;
    return true;
}

static void LoadPalette() {
    bool wasDark = g_dark;
    if (g_cfg.theme == ThemePref::System) {
        DWORD v = 1, sz = sizeof(v);
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
        g_dark = v == 0;
    } else {
        g_dark = g_cfg.theme == ThemePref::Dark;
    }
    float r = 0.0f, g = 0.47f, b = 0.84f;
    int acc = std::clamp(g_cfg.accent, 0, (int)ARRAYSIZE(kAccents) - 1);
    if (acc > 0) {
        r = kAccents[acc].r, g = kAccents[acc].g, b = kAccents[acc].b;
    } else if (SystemAccent(r, g, b)) {
        // Very light or very dark accents don't work as a selection fill; nudge them.
        float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        if (lum > 0.6f) r *= 0.7f, g *= 0.7f, b *= 0.7f;
        if (lum < 0.08f) r = 0.0f, g = 0.47f, b = 0.84f;
    }
    g_accent = D2D1::ColorF(r, g, b);
    // Mica's published recipe: the wallpaper with its luminosity set to the tint colour, then
    // the tint on top (dark #202020 at 80%, light #F3F3F3 at 50%). The Opacity setting (62 by
    // default) scales the tint: lower shows more of the wallpaper, 100 is nearly solid.
    float k = g_cfg.opacity / 0.62f;
    if (g_dark) {
        g_pal.base = D2D1::ColorF(0.125f, 0.125f, 0.125f, 1);
        g_pal.tint = D2D1::ColorF(0.125f, 0.125f, 0.125f, std::clamp(0.80f * k, 0.45f, 1.f));
        g_pal.text = D2D1::ColorF(1, 1, 1, 0.95f);
        g_pal.sub = D2D1::ColorF(1, 1, 1, 0.60f);
        g_pal.faint = D2D1::ColorF(1, 1, 1, 0.40f);
        g_pal.divider = D2D1::ColorF(1, 1, 1, 0.07f);
        g_pal.field = D2D1::ColorF(1, 1, 1, 0.06f);
        g_pal.panel = D2D1::ColorF(0.17f, 0.17f, 0.18f, 0.99f);
        g_pal.keycap = D2D1::ColorF(1, 1, 1, 0.10f);
        g_pal.edge = D2D1::ColorF(1, 1, 1, 0.10f);
    } else {
        g_pal.base = D2D1::ColorF(0.953f, 0.953f, 0.953f, 1);
        g_pal.tint = D2D1::ColorF(0.953f, 0.953f, 0.953f, std::clamp(0.50f * k, 0.30f, 1.f));
        g_pal.text = D2D1::ColorF(0, 0, 0, 0.9f);
        g_pal.sub = D2D1::ColorF(0, 0, 0, 0.55f);
        g_pal.faint = D2D1::ColorF(0, 0, 0, 0.40f);
        g_pal.divider = D2D1::ColorF(0, 0, 0, 0.07f);
        g_pal.field = D2D1::ColorF(0, 0, 0, 0.04f);
        g_pal.panel = D2D1::ColorF(0.985f, 0.985f, 0.99f, 0.99f);
        g_pal.keycap = D2D1::ColorF(0, 0, 0, 0.07f);
        g_pal.edge = D2D1::ColorF(0, 0, 0, 0.12f);
    }
    g_pal.selText = D2D1::ColorF(1, 1, 1, 1);
    g_pal.selSub = D2D1::ColorF(1, 1, 1, 0.78f);
    if (wasDark != g_dark) BuildWallBrush();
    static int appMode = -1;
    if (appMode != (int)g_dark) {
        appMode = (int)g_dark;
        ApplyAppMode(g_dark);
    }
    SetThemeChanged();
}

static DWORD WinBuild() {
    static DWORD build = [] {
        typedef LONG(WINAPI * RtlGetVersion_t)(OSVERSIONINFOW*);
        OSVERSIONINFOW v = {sizeof(v)};
        if (auto fn = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) fn(&v);
        return v.dwBuildNumber;
    }();
    return build;
}

// The shape, shadow and material are all drawn by us, so DWM must add nothing of its own.
static void ApplyWindowStyle() {
    int corner = 1;  // DWMWCP_DONOTROUND
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE_, &corner, sizeof(corner));
    COLORREF none = 0xFFFFFFFE;  // DWMWA_COLOR_NONE: no 1-px Windows 11 border
    DwmSetWindowAttribute(g_hwnd, 34 /*DWMWA_BORDER_COLOR*/, &none, sizeof(none));
    BOOL noTransitions = TRUE;  // the window appears at once; content fades in instead
    DwmSetWindowAttribute(g_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED_, &noTransitions, sizeof(noTransitions));
}

// ---------------------------------------------------------------------------------------------
// Mica material: the desktop wallpaper, blurred and toned, mapped to where the bar sits on screen
// (this is what Windows 11 Mica does, so the bar matches the Settings app).
// ---------------------------------------------------------------------------------------------

struct WallPixels {
    std::wstring key;         // path|size|time|monitor, to skip reloading the same wallpaper
    RECT mon = {};
    int w = 0, h = 0;
    std::vector<BYTE> bgra;   // blurred, opaque
    COLORREF solid = 0;       // used when there is no picture
};
static WallPixels g_wall;
static ID2D1BitmapBrush1* g_wallBrush = nullptr;
static ID2D1Bitmap1* g_wallBmp = nullptr;
static std::atomic<bool> g_wallBusy{false};
static std::wstring g_wallKey;  // key of the last load request

static void BoxBlur(std::vector<float>& px, int w, int h, int r) {
    std::vector<float> tmp(px.size());
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++)  // horizontal
            for (int c = 0; c < 3; c++) {
                float sum = 0;
                for (int k = -r; k <= r; k++) sum += px[(y * w + std::clamp(k, 0, w - 1)) * 3 + c];
                for (int x = 0; x < w; x++) {
                    tmp[(y * w + x) * 3 + c] = sum / (2 * r + 1);
                    sum += px[(y * w + std::min(x + r + 1, w - 1)) * 3 + c] - px[(y * w + std::max(x - r, 0)) * 3 + c];
                }
            }
        for (int x = 0; x < w; x++)  // vertical
            for (int c = 0; c < 3; c++) {
                float sum = 0;
                for (int k = -r; k <= r; k++) sum += tmp[(std::clamp(k, 0, h - 1) * w + x) * 3 + c];
                for (int y = 0; y < h; y++) {
                    px[(y * w + x) * 3 + c] = sum / (2 * r + 1);
                    sum += tmp[(std::min(y + r + 1, h - 1) * w + x) * 3 + c] - tmp[(std::max(y - r, 0) * w + x) * 3 + c];
                }
            }
    }
}

// Runs on a worker thread. Returns false when nothing changed since `lastKey`.
static bool LoadWallpaper(const RECT& mon, const std::wstring& lastKey, WallPixels& out) {
    std::wstring path;
    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    COLORREF solid = RGB(32, 32, 32);
    IDesktopWallpaper* dw = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        UINT count = 0;
        dw->GetMonitorDevicePathCount(&count);
        for (UINT i = 0; i < count; i++) {
            LPWSTR id = nullptr;
            RECT r;
            if (SUCCEEDED(dw->GetMonitorDevicePathAt(i, &id)) && id) {
                if (SUCCEEDED(dw->GetMonitorRECT(id, &r)) && EqualRect(&r, &mon)) {
                    LPWSTR p = nullptr;
                    if (SUCCEEDED(dw->GetWallpaper(id, &p)) && p) {
                        path = p;
                        CoTaskMemFree(p);
                    }
                }
                CoTaskMemFree(id);
            }
        }
        dw->GetPosition(&pos);
        dw->GetBackgroundColor(&solid);
        dw->Release();
    }
    if (path.empty()) {
        wchar_t p[MAX_PATH] = {};
        if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, p, 0)) path = p;
    }
    WIN32_FILE_ATTRIBUTE_DATA fa = {};
    bool haveFile = !path.empty() && GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa);
    wchar_t keyBuf[160];
    swprintf(keyBuf, 160, L"|%lu|%lu|%d|%ld,%ld,%ld,%ld|%d|%06x", fa.nFileSizeLow, fa.ftLastWriteTime.dwLowDateTime,
             (int)pos, mon.left, mon.top, mon.right, mon.bottom, haveFile, (unsigned)solid);
    out.key = path + keyBuf;
    if (out.key == lastKey) return false;
    out.mon = mon;
    out.solid = solid;
    if (!haveFile) return true;

    // Decode a small copy that covers the monitor (Fill) or is squeezed to it (Stretch), then blur.
    int mw = mon.right - mon.left, mh = mon.bottom - mon.top;
    int tw = std::max(48, mw / 12), th = std::max(32, mh / 12);
    IWICImagingFactory* wic = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICBitmapClipper* clip = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame))) {
        UINT iw = 0, ih = 0;
        frame->GetSize(&iw, &ih);
        UINT sw = tw, sh = th;
        if (pos != DWPOS_STRETCH && iw && ih) {
            double s = std::max((double)tw / iw, (double)th / ih);
            sw = std::max<UINT>(tw, (UINT)std::ceil(iw * s));
            sh = std::max<UINT>(th, (UINT)std::ceil(ih * s));
        }
        WICRect cr = {(INT)(sw - tw) / 2, (INT)(sh - th) / 2, tw, th};
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame, sw, sh, WICBitmapInterpolationModeFant)) &&
            SUCCEEDED(wic->CreateBitmapClipper(&clip)) && SUCCEEDED(clip->Initialize(scaler, &cr)) &&
            SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(clip, GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                                       WICBitmapPaletteTypeCustom))) {
            std::vector<BYTE> raw((size_t)tw * th * 4);
            if (SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, (UINT)raw.size(), raw.data()))) {
                std::vector<float> f((size_t)tw * th * 3);
                for (size_t i = 0; i < (size_t)tw * th; i++)
                    for (int c = 0; c < 3; c++) f[i * 3 + c] = raw[i * 4 + 2 - c] / 255.f;  // to RGB
                BoxBlur(f, tw, th, std::max(3, tw / 22));
                out.w = tw;
                out.h = th;
                out.bgra.resize((size_t)tw * th * 4);
                for (size_t i = 0; i < (size_t)tw * th; i++) {
                    for (int c = 0; c < 3; c++) out.bgra[i * 4 + 2 - c] = (BYTE)std::lround(std::clamp(f[i * 3 + c], 0.f, 1.f) * 255);
                    out.bgra[i * 4 + 3] = 255;
                }
                ok = true;
            }
        }
    }
    if (conv) conv->Release();
    if (clip) clip->Release();
    if (scaler) scaler->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (wic) wic->Release();
    if (!ok) out.w = out.h = 0;
    return true;
}

enum : UINT { WM_APP_WALLPAPER = WM_APP + 40 };

static void RequestWallpaper(const RECT& mon) {
    if (g_wallBusy.exchange(true)) return;
    std::wstring last = g_wallKey;
    std::thread([mon, last] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto* w = new WallPixels;
        bool changed = LoadWallpaper(mon, last, *w);
        CoUninitialize();
        g_wallBusy = false;
        if (!changed || !PostMessageW(g_hwnd, WM_APP_WALLPAPER, 0, (LPARAM)w)) delete w;
    }).detach();
}

// Applies Mica's luminosity step for the current theme and uploads the result.
static void BuildWallBrush() {
    SafeRelease(g_wallBrush);
    SafeRelease(g_wallBmp);
    if (!g_rt || !g_wall.w) return;
    std::vector<BYTE> px = g_wall.bgra;
    float L = g_dark ? 0.125f : 0.953f;
    for (size_t i = 0; i < px.size(); i += 4) {
        float r = px[i + 2] / 255.f, g = px[i + 1] / 255.f, b = px[i] / 255.f;
        float d = L - (0.30f * r + 0.59f * g + 0.11f * b);  // SetLum, as in the W3C luminosity blend
        r += d, g += d, b += d;
        float l = 0.30f * r + 0.59f * g + 0.11f * b, n = std::min({r, g, b}), x = std::max({r, g, b});
        auto clipc = [&](float c) {
            if (n < 0) c = l + (c - l) * l / (l - n);
            if (x > 1) c = l + (c - l) * (1 - l) / (x - l);
            return std::clamp(c, 0.f, 1.f);
        };
        px[i + 2] = (BYTE)std::lround(clipc(r) * 255);
        px[i + 1] = (BYTE)std::lround(clipc(g) * 255);
        px[i] = (BYTE)std::lround(clipc(b) * 255);
    }
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(g_rt->CreateBitmap(D2D1::SizeU(g_wall.w, g_wall.h), px.data(), g_wall.w * 4, &bp, &g_wallBmp))) return;
    D2D1_BITMAP_BRUSH_PROPERTIES1 brp = D2D1::BitmapBrushProperties1(
        D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    g_rt->CreateBitmapBrush(g_wallBmp, &brp, nullptr, &g_wallBrush);
}

// Draws the material inside `shape` (window DIPs).
static void DrawMaterial(const D2D1_ROUNDED_RECT& shape) {
    bool useWall = g_cfg.blur && g_wallBrush && EqualRect(&g_wall.mon, &g_monRc);
    if (useWall) {
        float mw = (float)(g_monRc.right - g_monRc.left), mh = (float)(g_monRc.bottom - g_monRc.top);
        g_wallBrush->SetTransform(D2D1::Matrix3x2F::Scale(mw / g_wall.w / g_scale, mh / g_wall.h / g_scale) *
                                  D2D1::Matrix3x2F::Translation((g_monRc.left - g_winPos.x) / g_scale,
                                                                (g_monRc.top - g_winPos.y) / g_scale));
        g_rt->FillRoundedRectangle(shape, g_wallBrush);
        g_brush->SetColor(g_pal.tint);
    } else {
        g_brush->SetColor(g_pal.base);
    }
    g_rt->FillRoundedRectangle(shape, g_brush);
}

static void CreateFormats() {
    auto make = [](const wchar_t* family, float size, DWRITE_FONT_WEIGHT w, IDWriteTextFormat** out) {
        g_dw->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                               L"", out);
        (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        IDWriteInlineObject* ell = nullptr;
        g_dw->CreateEllipsisTrimmingSign(*out, &ell);
        DWRITE_TRIMMING t = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        (*out)->SetTrimming(&t, ell);
        SafeRelease(ell);
    };
    make(L"Segoe UI Variable Display", 21.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtInput);
    make(L"Segoe UI Variable Text", 12.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_fmtHead);
    make(L"Segoe UI Variable Display", 18.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_fmtCardTitle);
    make(L"Segoe UI Variable Text", 13.5f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtCardBody);
    g_fmtCardBody->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    g_fmtCardBody->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    g_fmtCardBody->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 20.f, 15.f);
    g_fmtHead->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_FAR);
    make(L"Segoe UI Variable Text", 15.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtTitle);
    make(L"Segoe UI Variable Text", 13.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtSub);
    make(L"Segoe UI Variable Text", 12.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtHint);
    make(L"Segoe UI Variable Display", 19.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_fmtBig);
    make(L"Segoe UI Variable Text", 11.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_fmtKey);
    make(L"Segoe UI Variable Text", 13.5f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtAct);
    g_fmtHint->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    g_fmtKey->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

    // Segoe Fluent Icons on Windows 11, Segoe MDL2 Assets on Windows 10.
    const wchar_t* iconFont = L"Segoe MDL2 Assets";
    IDWriteFontCollection* fc = nullptr;
    if (SUCCEEDED(g_dw->GetSystemFontCollection(&fc, FALSE))) {
        UINT32 idx;
        BOOL exists = FALSE;
        if (SUCCEEDED(fc->FindFamilyName(L"Segoe Fluent Icons", &idx, &exists)) && exists)
            iconFont = L"Segoe Fluent Icons";
        fc->Release();
    }
    g_iconFont = iconFont;
    make(iconFont, 16.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtGlyph);
    g_fmtGlyph->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    make(iconFont, 20.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtMag);
    g_fmtMag->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    make(iconFont, 13.f, DWRITE_FONT_WEIGHT_NORMAL, &g_fmtGlyphSm);
    g_fmtGlyphSm->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
}

// ---------------------------------------------------------------------------------------------
// Icons: loaded on a worker thread, turned into D2D bitmaps on the UI thread
// ---------------------------------------------------------------------------------------------

struct IconPixels {
    std::wstring key;
    int w = 0, h = 0;
    std::vector<BYTE> bgra;  // premultiplied
};

static std::unordered_map<std::wstring, ID2D1Bitmap*> g_icons;     // key -> bitmap (nullptr = failed)
static std::unordered_map<std::wstring, bool> g_iconRequested;
static std::mutex g_iconMx;
static std::condition_variable g_iconCv;
static std::deque<std::pair<std::wstring, std::wstring>> g_iconQueue;  // key, parsing name
static int g_iconPx = 32;

static bool LoadIconPixels(const std::wstring& path, int px, IconPixels& out) {
    IShellItemImageFactory* f = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&f)))) return false;
    HBITMAP hb = nullptr;
    HRESULT hr = f->GetImage(SIZE{px, px}, SIIGBF_ICONONLY, &hb);
    f->Release();
    if (FAILED(hr) || !hb) return false;
    BITMAP bm = {};
    GetObjectW(hb, sizeof(bm), &bm);
    int w = bm.bmWidth, h = std::abs(bm.bmHeight);
    if (w <= 0 || h <= 0) {
        DeleteObject(hb);
        return false;
    }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    out.bgra.resize((size_t)w * h * 4);
    HDC dc = GetDC(nullptr);
    int got = GetDIBits(dc, hb, 0, h, out.bgra.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    DeleteObject(hb);
    if (!got) return false;
    // Icons without alpha get it added. Icons with alpha come back either premultiplied or with
    // straight alpha depending on the source; a colour brighter than its alpha means straight,
    // and drawing that as premultiplied gives the jagged, haloed edges.
    bool anyAlpha = false, straight = false;
    for (size_t i = 0; i < out.bgra.size(); i += 4) {
        BYTE a = out.bgra[i + 3];
        if (a) anyAlpha = true;
        if (out.bgra[i] > a || out.bgra[i + 1] > a || out.bgra[i + 2] > a) straight = true;
    }
    if (!anyAlpha) {
        for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 255;
    } else if (straight) {
        for (size_t i = 0; i < out.bgra.size(); i += 4) {
            unsigned a = out.bgra[i + 3];
            for (int c = 0; c < 3; c++) out.bgra[i + c] = (BYTE)((out.bgra[i + c] * a + 127) / 255);
        }
    }
    out.w = w;
    out.h = h;
    return true;
}

static void IconWorker() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        std::pair<std::wstring, std::wstring> job;
        int px;
        {
            std::unique_lock<std::mutex> lk(g_iconMx);
            g_iconCv.wait(lk, [] { return !g_iconQueue.empty(); });
            job = g_iconQueue.front();
            g_iconQueue.pop_front();
            px = g_iconPx;
        }
        auto* p = new IconPixels;
        p->key = job.first;
        if (!LoadIconPixels(job.second, px, *p)) p->w = 0;
        if (!PostMessageW(g_hwnd, WM_APP_ICON, 0, (LPARAM)p)) delete p;
    }
}

// urgent = on screen now, so it jumps the queue.
static void RequestIcon(const AppEntry& a, bool urgent) {
    if (g_iconRequested.count(a.key)) return;
    g_iconRequested[a.key] = true;
    std::lock_guard<std::mutex> lk(g_iconMx);
    std::wstring path = L"shell:AppsFolder\\" + a.parsing;
    if (urgent) g_iconQueue.emplace_front(a.key, path);
    else g_iconQueue.emplace_back(a.key, path);
    g_iconCv.notify_one();
}

// Files and folders: the icon for a path (keyed by the path).
static void RequestIconPath(const std::wstring& key, const std::wstring& path) {
    if (g_iconRequested.count(key)) return;
    g_iconRequested[key] = true;
    std::lock_guard<std::mutex> lk(g_iconMx);
    g_iconQueue.emplace_front(key, path);
    g_iconCv.notify_one();
}

static void ClearIcons() {
    for (auto& [k, b] : g_icons) SafeRelease(b);
    g_icons.clear();
    g_iconRequested.clear();
    std::lock_guard<std::mutex> lk(g_iconMx);
    g_iconQueue.clear();
}

// ---------------------------------------------------------------------------------------------
// Layout and drawing
// ---------------------------------------------------------------------------------------------

static int ActRows() { return std::max(1, std::min((int)g_actShown.size(), kActMaxRows)); }
static float ActPanelH() { return kActFieldH + 1 + 6 + ActRows() * kActRowH + 6; }

// Heights of the visible shape, in DIPs. Everything below is in shape coordinates (0,0 = the
// shape's top-left); the window adds kMargin on every side for the shadow.
static float ListH() { return g_results.empty() ? 0.f : std::min(g_contentH, ListMaxH()); }
static float ShapeH() {
    float h = g_results.empty() ? kInputH : kInputH + 1 + ListH();
    if (g_actOpen) h = std::max(h, kInputH + 1 + kPad + ActPanelH() + kPad);
    if (g_pvOpen) h = std::max(h, kInputH + 1 + kPvH);  // the preview needs room even for a short list
    return h;
}
static float ShapeRadius() { return kRadius; }

// The actions panel sits in the bottom-right corner, like Raycast's.
static D2D1_RECT_F ActPanelRect() {
    float right = ListW() - kPad - 6, bottom = ShapeH() - kPad - 6;
    return D2D1::RectF(right - kActW, bottom - ActPanelH(), right, bottom);
}

static void DiscardTarget() {
    PvReleaseBitmaps();  // made on the old device
    SafeRelease(g_brush);
    SafeRelease(g_wallBrush);
    SafeRelease(g_wallBmp);
    for (auto& [k, b] : g_icons) SafeRelease(b);
    g_icons.clear();
    g_iconRequested.clear();
    if (g_rt) g_rt->SetTarget(nullptr);
    SafeRelease(g_backbuf);
    SafeRelease(g_rt);
    SafeRelease(g_d2dDev);
    SafeRelease(g_visual);
    SafeRelease(g_dtarget);
    SafeRelease(g_dcomp);
    SafeRelease(g_swap);
    SafeRelease(g_d3d);
    g_bufW = g_bufH = 0;
}

static bool BindBackbuffer() {
    if (g_rt) g_rt->SetTarget(nullptr);
    SafeRelease(g_backbuf);
    IDXGISurface* surf = nullptr;
    if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&surf)))) return false;
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f * g_scale, 96.f * g_scale);
    HRESULT hr = g_rt->CreateBitmapFromDxgiSurface(surf, &bp, &g_backbuf);
    surf->Release();
    if (FAILED(hr)) return false;
    g_rt->SetTarget(g_backbuf);
    g_rt->SetDpi(96.f * g_scale, 96.f * g_scale);
    return true;
}

static bool EnsureTarget() {
    if (g_rt && g_swap) return true;
    DiscardTarget();
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    UINT w = std::max<UINT>(8, rc.right), h = std::max<UINT>(8, rc.bottom);
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                                   &g_d3d, nullptr, nullptr);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &g_d3d,
                               nullptr, nullptr);
    if (FAILED(hr)) return false;
    IDXGIDevice* dx = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    bool ok = SUCCEEDED(g_d3d->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(g_d2d->CreateDevice(dx, &g_d2dDev)) &&
              SUCCEEDED(g_d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g_rt)) &&
              SUCCEEDED(dx->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory)));
    if (ok) {
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = w;
        d.Height = h;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        ok = SUCCEEDED(factory->CreateSwapChainForComposition(g_d3d, &d, nullptr, &g_swap)) &&
             SUCCEEDED(DCompositionCreateDevice(dx, IID_PPV_ARGS(&g_dcomp))) &&
             SUCCEEDED(g_dcomp->CreateTargetForHwnd(g_hwnd, TRUE, &g_dtarget)) &&
             SUCCEEDED(g_dcomp->CreateVisual(&g_visual)) && SUCCEEDED(g_visual->SetContent(g_swap)) &&
             SUCCEEDED(g_dtarget->SetRoot(g_visual)) && SUCCEEDED(g_dcomp->Commit());
    }
    if (factory) factory->Release();
    if (adapter) adapter->Release();
    if (dx) dx->Release();
    if (!ok || !BindBackbuffer()) {
        DiscardTarget();
        return false;
    }
    g_bufW = w;
    g_bufH = h;
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &g_brush);
    BuildWallBrush();
    return true;
}

// Matches the swap chain to the window size (pixels).
static void ResizeTarget(UINT w, UINT h) {
    if (!g_swap || (w == g_bufW && h == g_bufH)) return;
    g_rt->SetTarget(nullptr);
    SafeRelease(g_backbuf);
    if (FAILED(g_swap->ResizeBuffers(2, w, h, DXGI_FORMAT_UNKNOWN, 0)) || !BindBackbuffer()) {
        DiscardTarget();
        return;
    }
    g_bufW = w;
    g_bufH = h;
}

static void Fill(const D2D1_RECT_F& r, D2D1_COLOR_F c, float radius = 0) {
    g_brush->SetColor(c);
    if (radius > 0) g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), g_brush);
    else g_rt->FillRectangle(r, g_brush);
}

static void Text(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    g_brush->SetColor(c);
    g_rt->DrawText(s.c_str(), (UINT32)s.size(), f, r, g_brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static ID2D1Bitmap* IconFor(const Result& r) {
    if (r.kind == Kind::File) {
        auto it = g_icons.find(r.key);
        if (it != g_icons.end()) return it->second;
        RequestIconPath(r.key, r.target);
        return nullptr;
    }
    if (r.kind == Kind::Window && !r.detail.empty()) {  // the program's icon
        std::wstring key = L"exe:" + r.detail;
        auto it = g_icons.find(key);
        if (it != g_icons.end()) return it->second;
        RequestIconPath(key, r.detail);
        return nullptr;
    }
    if (r.kind != Kind::App || r.app < 0 || r.app >= (int)g_apps.size()) return nullptr;
    const AppEntry& a = g_apps[r.app];
    auto it = g_icons.find(a.key);
    if (it != g_icons.end()) return it->second;
    RequestIcon(a, true);
    return nullptr;
}

static float TextWidth(const std::wstring& s, IDWriteTextFormat* f) {
    IDWriteTextLayout* lay = nullptr;
    float w = 0;
    if (SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4000.f, 100.f, &lay))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(lay->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
        lay->Release();
    }
    return w;
}

// Draws keycaps right-aligned at `right`, vertically centred on `cy`; returns their left edge.
static float DrawKeys(float right, float cy, const std::vector<std::wstring>& keys, bool onAccent) {
    float x = right;
    for (int k = (int)keys.size() - 1; k >= 0; k--) {
        bool enter = keys[k] == L"↵";  // text fonts draw this arrow tiny; use the icon font's Enter glyph
        float w = enter ? 24.f : std::max(20.f, TextWidth(keys[k], g_fmtKey) + 12.f);
        D2D1_RECT_F r = D2D1::RectF(x - w, cy - 10, x, cy + 10);
        Fill(r, onAccent ? D2D1::ColorF(1, 1, 1, 0.20f) : g_pal.keycap, 5);
        D2D1_COLOR_F c = onAccent ? g_pal.selText : g_pal.sub;
        if (enter) Text(L"\xE751", g_fmtGlyphSm, D2D1::RectF(r.left, r.top + 1, r.right, r.bottom + 1), c);
        else Text(keys[k], g_fmtKey, r, c);
        x -= w + 4;
    }
    return x + 4;
}

// First result whose row is (at least partly) inside the list viewport.
static int FirstVisible() {
    for (int i = 0; i < (int)g_itemY.size(); i++)
        if (g_itemY[i] + g_itemH[i] > g_scrollY + 1) return i;
    return 0;
}

static void DrawRow(int i, float y, bool selected) {
    const Result& r = g_results[i];
    float x = 20;
    D2D1_COLOR_F tc = selected ? g_pal.selText : g_pal.text;
    float cy = y + kRowH / 2;

    // Icon
    D2D1_RECT_F ir = D2D1::RectF(x, cy - kIcon / 2, x + kIcon, cy + kIcon / 2);
    if (ID2D1Bitmap* bmp = IconFor(r)) {
        g_rt->DrawBitmap(bmp, &ir, 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
    } else {
        Fill(ir, selected ? D2D1::ColorF(1, 1, 1, 0.18f) : g_pal.field, 7);
        if (r.glyph) {
            wchar_t g[2] = {r.glyph, 0};
            Text(g, g_fmtGlyph, ir, selected ? g_pal.selText : g_accent);
        } else if (!r.title.empty()) {
            wchar_t g[2] = {(wchar_t)towupper(r.title[0]), 0};
            Text(g, g_fmtKey, ir, tc);
        }
    }

    float tx = x + kIcon + 12;
    float right = ListW() - 20;

    // Right side: what Enter does on the selected row, Ctrl+N while Ctrl is held.
    float textRight = right;
    int nth = i - FirstVisible();
    if (selected) {
        if (g_confirm == i) {
            std::wstring s = L"Press Enter again to confirm";
            float w = TextWidth(s, g_fmtHint);
            Text(s, g_fmtHint, D2D1::RectF(right - w - 4, y, right, y + kRowH), g_pal.selText);
            textRight = right - w - 16;
        } else {
            bool calc = r.kind == Kind::Calc;
            float kx = DrawKeys(right, cy, calc ? std::vector<std::wstring>{L"↵"} : std::vector<std::wstring>{L"Ctrl", L"K"}, true);
            std::wstring label = calc ? L"Copy" : L"Actions";
            float w = TextWidth(label, g_fmtHint);
            Text(label, g_fmtHint, D2D1::RectF(kx - w - 10, y, kx - 7, y + kRowH), g_pal.selSub);
            textRight = kx - w - 20;
        }
    } else if (g_altShow && nth >= 0 && nth < 9) {  // Alt+1-9 opens a row
        textRight = DrawKeys(right, cy, {L"Alt", std::to_wstring(nth + 1)}, false) - 12;
    }

    // Title, with the matched letters in bold
    IDWriteTextFormat* tf = r.kind == Kind::Calc ? g_fmtBig : g_fmtTitle;
    float titleW = 0;
    IDWriteTextLayout* lay = nullptr;
    if (SUCCEEDED(g_dw->CreateTextLayout(r.title.c_str(), (UINT32)r.title.size(), tf, std::max(10.f, textRight - tx), kRowH, &lay))) {
        if (!r.hl.empty())
            for (int p : r.hl)
                if (p >= 0 && p < (int)r.title.size()) lay->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_RANGE{(UINT32)p, 1});
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(lay->GetMetrics(&m))) titleW = m.width;
        g_brush->SetColor(tc);
        g_rt->DrawTextLayout(D2D1::Point2F(tx, y), lay, g_brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        lay->Release();
    }

    // Kind label after the title; Alt swaps it for the full path.
    const std::wstring& tail = ((g_altShow || g_cfg.alwaysPaths) && !r.detail.empty()) ? r.detail : r.subtitle;
    float sx = tx + titleW + 10;
    if (!tail.empty() && textRight - sx > 40) {
        D2D1_COLOR_F c = selected ? g_pal.selSub : ((g_altShow || g_cfg.alwaysPaths) && !r.detail.empty() ? g_pal.sub : g_pal.faint);
        Text(L"— " + tail, g_fmtSub, D2D1::RectF(sx, y + 0.5f, textRight, y + kRowH), c);
    }
}

// ---- Category buttons on the bar ----
static const float kChipR = 15.f;
static int ChipCount() { return ClipOn() ? 4 : 3; }  // Apps, Files, Actions (+ Clipboard)
static D2D1_ELLIPSE ChipCircle(int c) {  // c = 1..ChipCount(), left to right
    float cx = g_drawW - 14 - kChipR - (ChipCount() - c) * (2 * kChipR + 6);
    return D2D1::Ellipse(D2D1::Point2F(cx, kInputH / 2), kChipR, kChipR);
}
// Category under a point in client pixels, or 0.
static int ChipAt(int xPx, int yPx) {
    if (!g_cfg.chips) return 0;
    float x = xPx / g_scale - kMargin, y = yPx / g_scale - kMargin;
    for (int c = 1; c <= ChipCount(); c++) {
        D2D1_ELLIPSE e = ChipCircle(c);
        float dx = x - e.point.x, dy = y - e.point.y;
        if (dx * dx + dy * dy <= (kChipR + 2) * (kChipR + 2)) return c;
    }
    return 0;
}

// ---- Answer cards (definitions, Wikipedia) ----
static const float kCardBodyMax = 120.f;  // six lines; longer text is cut with an ellipsis
static float CardBodyW() { return ListW() - (20 + kIcon + 12) - 28; }

static float CardBodyHeight(const std::wstring& body) {
    IDWriteTextLayout* lay = nullptr;
    float h = 0;
    if (g_dw && g_fmtCardBody &&
        SUCCEEDED(g_dw->CreateTextLayout(body.c_str(), (UINT32)body.size(), g_fmtCardBody, CardBodyW(), 2000.f, &lay))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(lay->GetMetrics(&m))) h = m.height;
        lay->Release();
    }
    return std::min(h, kCardBodyMax);
}

static float CardHeight(const Result& r) {
    return 12 + 26 + (r.subtitle.empty() ? 0 : 20) + 6 + CardBodyHeight(r.body) + 8 + 18 + 10;
}

static void DrawCard(int i, float y, float h, bool selected) {
    const Result& r = g_results[i];
    float x = 20, tx = x + kIcon + 12, right = ListW() - 20;
    D2D1_COLOR_F tc = selected ? g_pal.selText : g_pal.text, sc = selected ? g_pal.selSub : g_pal.sub;
    D2D1_RECT_F ir = D2D1::RectF(x, y + 14, x + kIcon, y + 14 + kIcon);
    Fill(ir, selected ? D2D1::ColorF(1, 1, 1, 0.18f) : g_pal.field, 8);
    wchar_t g[2] = {r.glyph, 0};
    Text(g, g_fmtGlyph, ir, selected ? g_pal.selText : g_accent);

    float cy = y + 12;
    float titleRight = right;
    if (selected) {
        float kx = DrawKeys(right, cy + 13, {L"Ctrl", L"K"}, true);
        float w = TextWidth(L"Actions", g_fmtHint);
        Text(L"Actions", g_fmtHint, D2D1::RectF(kx - w - 10, cy, kx - 7, cy + 26), g_pal.selSub);
        titleRight = kx - w - 20;
    }
    Text(r.title, g_fmtCardTitle, D2D1::RectF(tx, cy, titleRight, cy + 26), tc);
    cy += 26;
    if (!r.subtitle.empty()) {
        Text(r.subtitle, g_fmtSub, D2D1::RectF(tx, cy, right, cy + 20), sc);
        cy += 20;
    }
    cy += 6;
    float bh = CardBodyHeight(r.body);
    IDWriteTextLayout* lay = nullptr;
    if (SUCCEEDED(g_dw->CreateTextLayout(r.body.c_str(), (UINT32)r.body.size(), g_fmtCardBody, CardBodyW(), bh, &lay))) {
        g_brush->SetColor(selected ? D2D1::ColorF(1, 1, 1, 0.92f) : g_pal.text);
        g_rt->PushAxisAlignedClip(D2D1::RectF(tx, cy, tx + CardBodyW(), cy + bh), D2D1_ANTIALIAS_MODE_ALIASED);
        g_rt->DrawTextLayout(D2D1::Point2F(tx, cy), lay, g_brush);
        g_rt->PopAxisAlignedClip();
        lay->Release();
    }
    cy += bh + 8;
    Text(r.source + L"  ·  Enter opens the full page", g_fmtSub, D2D1::RectF(tx, cy, right, cy + 18),
         selected ? g_pal.selSub : g_pal.faint);
    (void)h;
}

static void DrawActions() {
    D2D1_RECT_F p = ActPanelRect();
    const float rad = 14;
    // Soft shadow, then the panel itself.
    for (int k = 6; k >= 1; k--) {
        float e = (float)k * 2.f;
        Fill(D2D1::RectF(p.left - e, p.top - e + 4, p.right + e, p.bottom + e + 4), D2D1::ColorF(0, 0, 0, g_dark ? 0.045f : 0.02f), rad + e);
    }
    Fill(p, g_pal.panel, rad);
    g_brush->SetColor(g_pal.edge);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(p.left + 0.5f, p.top + 0.5f, p.right - 0.5f, p.bottom - 0.5f), rad, rad), g_brush);

    // Filter field
    float fx = p.left + 16;
    D2D1_RECT_F fr = D2D1::RectF(fx, p.top, p.right - 16, p.top + kActFieldH);
    if (g_actFilter.empty()) {
        Text(L"Search actions…", g_fmtAct, fr, g_pal.faint);
        if (g_caretOn) Fill(D2D1::RectF(fx - 1, p.top + kActFieldH / 2 - 9, fx + 0.5f, p.top + kActFieldH / 2 + 9), g_accent);
    } else {
        Text(g_actFilter, g_fmtAct, fr, g_pal.text);
        float w = TextWidth(g_actFilter, g_fmtAct);
        if (g_caretOn) Fill(D2D1::RectF(fx + w + 1, p.top + kActFieldH / 2 - 9, fx + w + 2.5f, p.top + kActFieldH / 2 + 9), g_accent);
    }
    Fill(D2D1::RectF(p.left, p.top + kActFieldH, p.right, p.top + kActFieldH + 1), g_pal.divider);

    float top = p.top + kActFieldH + 1 + 6;
    if (g_actShown.empty()) {
        Text(L"No matching actions", g_fmtAct, D2D1::RectF(fx, top, p.right - 14, top + kActRowH), g_pal.faint);
        return;
    }
    int first = std::max(0, std::min(g_actSel - kActMaxRows + 1, (int)g_actShown.size() - kActMaxRows));
    for (int k = 0; k < ActRows(); k++) {
        int si = first + k;
        if (si >= (int)g_actShown.size()) break;
        const Action& a = g_actAll[g_actShown[si]];
        float y = top + k * kActRowH;
        bool sel = si == g_actSel;
        if (sel) Fill(D2D1::RectF(p.left + 6, y, p.right - 6, y + kActRowH), g_dark ? D2D1::ColorF(1, 1, 1, 0.09f) : D2D1::ColorF(0, 0, 0, 0.06f), 8);
        D2D1_COLOR_F tc = a.danger ? D2D1::ColorF(0.93f, 0.33f, 0.31f) : g_pal.text;
        wchar_t g[2] = {a.glyph, 0};
        Text(g, g_fmtGlyphSm, D2D1::RectF(p.left + 12, y, p.left + 34, y + kActRowH), a.danger ? tc : g_pal.sub);
        float kx = a.keys.empty() ? p.right - 14 : DrawKeys(p.right - 14, y + kActRowH / 2, a.keys, false);
        Text(a.name, g_fmtAct, D2D1::RectF(p.left + 42, y, kx - 8, y + kActRowH), tc);
    }
}

static void PvGeometrySettled();

static void PlaceWindowPx(int x, int y, int w, int h) {
    RECT wr;
    GetWindowRect(g_hwnd, &wr);
    if (wr.left != x || wr.top != y || wr.right - wr.left != w || wr.bottom - wr.top != h)
        SetWindowPos(g_hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    ResizeTarget(w, h);
    g_winPos = {x, y};
}

// Moves the shape to its target (ShapeW/ShapeH at g_tgtPos), gliding when animations are on.
static void SetGeometry(bool animate) {
    float s = g_scale;
    int m = (int)std::lround(kMargin * s);
    float tL = (float)(g_tgtPos.x + m), tW = ShapeW(), tH = ShapeH();
    if (g_geoAnim && std::fabs(tL - g_toL) < 0.5f && std::fabs(tW - g_toW) < 0.25f && std::fabs(tH - g_toH) < 0.25f) return;
    bool same = std::fabs(tL - g_curL) < 0.5f && std::fabs(tW - g_curW) < 0.25f && std::fabs(tH - g_curH) < 0.25f;
    if (!animate || !g_cfg.animations || !g_visible || same) {
        g_geoAnim = false;
        g_curL = tL, g_curW = tW, g_curH = tH;
        PlaceWindowPx(g_tgtPos.x, g_tgtPos.y, (int)std::lround((tW + 2 * kMargin) * s), (int)std::lround((tH + 2 * kMargin) * s));
        return;
    }
    g_fromL = g_curL, g_fromW = g_curW, g_fromH = g_curH;
    g_toL = tL, g_toW = tW, g_toH = tH;
    g_geoStart = NowSec();
    g_geoAnim = true;
    // For the transition the window covers both the old and the new shape.
    int left = (int)std::floor(std::min(g_curL, tL)) - m;
    int right = (int)std::ceil(std::max(g_curL + g_curW * s, tL + tW * s)) + m;
    int h = (int)std::lround((std::max(g_curH, tH) + 2 * kMargin) * s);
    PlaceWindowPx(left, g_tgtPos.y, right - left, h);
    SetTimer(g_hwnd, TIMER_ANIM, 8, nullptr);
}

// Advances a geometry transition (called from the animation timer).
static void StepGeometry() {
    if (!g_geoAnim) return;
    float t = (float)std::clamp((NowSec() - g_geoStart) / 0.22, 0.0, 1.0);
    float e = 1 - (1 - t) * (1 - t) * (1 - t);  // ease out cubic
    g_curL = g_fromL + (g_toL - g_fromL) * e;
    g_curW = g_fromW + (g_toW - g_fromW) * e;
    g_curH = g_fromH + (g_toH - g_fromH) * e;
    if (t >= 1) {
        g_geoAnim = false;
        SetGeometry(false);  // settle: window exactly around the shape again
        PvGeometrySettled();
    }
}

static void Render() {
    if (!EnsureTarget()) return;
    double t = NowSec();
    float fade = 1.f;
    if (g_cfg.animations) fade = (float)std::clamp((t - g_shownAt) / 0.16, 0.0, 1.0);
    fade = 1 - (1 - fade) * (1 - fade) * (1 - fade);  // ease out
    g_drawW = g_curW;

    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    bool layer = fade < 1.f;
    if (layer)
        g_rt->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                               D2D1::IdentityMatrix(), fade, nullptr, D2D1_LAYER_OPTIONS1_NONE),
                        nullptr);

    // Shape: a capsule with no results, a 26-pt rounded panel with them (animated size/position).
    float H = g_curH;
    float rad = std::min(ShapeRadius(), H / 2);
    float offX = (g_curL - g_winPos.x) / g_scale, offY = kMargin;
    D2D1_RECT_F S = D2D1::RectF(offX, offY, offX + g_curW, offY + H);
    // Opening: the panel grows in from 96.5% about its top centre while it fades in.
    float sc = 0.965f + 0.035f * fade;
    D2D1::Matrix3x2F base = D2D1::Matrix3x2F::Scale(sc, sc, D2D1::Point2F((S.left + S.right) / 2, S.top));
    g_rt->SetTransform(base);

    // Soft drop shadow: stacked translucent shapes, widest first.
    for (int k = 14; k >= 1; k--) {
        float e = k * 2.2f;
        float a = (g_dark ? 0.030f : 0.016f) * (1.f - k / 15.f) + 0.004f;
        Fill(D2D1::RectF(S.left - e, S.top - e + 10, S.right + e, S.bottom + e + 10), D2D1::ColorF(0, 0, 0, a), rad + e);
    }
    Fill(D2D1::RectF(S.left - 1, S.top, S.right + 1, S.bottom + 1.5f), D2D1::ColorF(0, 0, 0, g_dark ? 0.35f : 0.10f), rad + 1);

    DrawMaterial(D2D1::RoundedRect(S, rad, rad));
    g_brush->SetColor(g_pal.edge);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(S.left + 0.5f, S.top + 0.5f, S.right - 0.5f, S.bottom - 0.5f), rad - 0.5f, rad - 0.5f), g_brush);

    // Content, in shape coordinates, clipped to the (possibly still moving) shape.
    g_rt->SetTransform(D2D1::Matrix3x2F::Translation(offX, offY) * base);
    g_rt->PushAxisAlignedClip(D2D1::RectF(0, 0, g_curW, H), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    // Search field
    wchar_t mag[2] = {0xE721, 0};
    Text(mag, g_fmtMag, D2D1::RectF(16, 0, 48, kInputH), g_pal.sub);
    // Category buttons at the right end of the bar (Tahoe's Apps / Files / Actions).
    for (int c = 1; c <= ChipCount() && g_cfg.chips; c++) {
        D2D1_ELLIPSE e = ChipCircle(c);
        bool on = g_category == c;
        g_brush->SetColor(on ? g_accent : g_pal.field);
        g_rt->FillEllipse(e, g_brush);
        static const wchar_t glyphs[] = {0, 0xE80A, 0xE8B7, 0xE945, 0xE77F};
        wchar_t g[2] = {glyphs[c], 0};
        Text(g, g_fmtGlyphSm, D2D1::RectF(e.point.x - 14, e.point.y - 14, e.point.x + 14, e.point.y + 14),
             on ? g_pal.selText : g_pal.sub);
    }
    float ix = 52, iw = (g_cfg.chips ? ChipCircle(1).point.x - kChipR - 10 : g_drawW - 20) - ix;
    if (g_category) {  // a token for the active category, before the text
        std::wstring name = kCategoryNames[g_category];
        float w = TextWidth(name, g_fmtHint) + 20;
        Fill(D2D1::RectF(ix, kInputH / 2 - 13, ix + w, kInputH / 2 + 13), D2D1::ColorF(g_accent.r, g_accent.g, g_accent.b, 0.85f), 13);
        Text(name, g_fmtKey, D2D1::RectF(ix, kInputH / 2 - 13, ix + w, kInputH / 2 + 13), g_pal.selText);
        ix += w + 8;
        iw -= w + 8;
    }
    if (g_text.empty())
        Text(g_category ? L"Search " + std::wstring(g_category == 1 ? L"applications" : g_category == 2 ? L"files" : g_category == 3 ? L"actions" : L"clipboard")
                        : std::wstring(L"Search"),
             g_fmtInput, D2D1::RectF(ix, 0, ix + iw, kInputH), g_pal.faint);
    IDWriteTextLayout* lay = nullptr;
    if (SUCCEEDED(g_dw->CreateTextLayout(g_text.c_str(), (UINT32)g_text.size(), g_fmtInput, 10000.f, kInputH, &lay))) {
        DWRITE_HIT_TEST_METRICS hm;
        float cx = 0, cy = 0, ax = 0, ay = 0;
        lay->HitTestTextPosition((UINT32)g_caret, FALSE, &cx, &cy, &hm);
        lay->HitTestTextPosition((UINT32)g_anchor, FALSE, &ax, &ay, &hm);
        float scrollX = std::max(0.f, cx - iw + 4);  // keep the caret in view for long input
        g_rt->PushAxisAlignedClip(D2D1::RectF(ix, 0, ix + iw, kInputH), D2D1_ANTIALIAS_MODE_ALIASED);
        if (g_anchor != g_caret) {
            float a = std::min(ax, cx), b = std::max(ax, cx);
            Fill(D2D1::RectF(ix + a - scrollX, kInputH / 2 - 13, ix + b - scrollX, kInputH / 2 + 13),
                 D2D1::ColorF(g_accent.r, g_accent.g, g_accent.b, 0.45f));
        }
        g_brush->SetColor(g_pal.text);
        g_rt->DrawTextLayout(D2D1::Point2F(ix - scrollX, 0), lay, g_brush);
        if (g_caretOn && g_visible && !g_actOpen)
            Fill(D2D1::RectF(ix + cx - scrollX, kInputH / 2 - 12, ix + cx - scrollX + 1.5f, kInputH / 2 + 12), g_accent);
        g_rt->PopAxisAlignedClip();
        lay->Release();
    }
    if (t - g_toastAt < 1.2 && !g_toast.empty())
        Text(g_toast, g_fmtHint, D2D1::RectF(ix, 0, g_drawW - 24, kInputH), g_accent);

    if (!g_results.empty()) {
        Fill(D2D1::RectF(16, kInputH, g_drawW - 16, kInputH + 1), g_pal.divider);
        float listTop = kInputH + 1, listH = ListH();
        g_rt->PushAxisAlignedClip(D2D1::RectF(0, listTop, ListW(), listTop + listH), D2D1_ANTIALIAS_MODE_ALIASED);
        float sy = listTop + g_selPix - g_scrollY;
        Fill(D2D1::RectF(kPad, sy, ListW() - kPad, sy + g_itemH[g_sel]), g_accent, 12);
        for (int i = 0; i < (int)g_results.size(); i++) {
            float y = listTop + g_itemY[i] - g_scrollY;
            if (y + g_itemH[i] < listTop || y - kHeadH > listTop + listH) continue;
            if (!g_header[i].empty())
                Text(g_header[i], g_fmtHead, D2D1::RectF(20, y - kHeadH, ListW() - 20, y - 5), g_pal.sub);
            if (g_results[i].kind == Kind::Answer) DrawCard(i, y, g_itemH[i], i == g_sel);
            else DrawRow(i, y, i == g_sel);
        }
        g_rt->PopAxisAlignedClip();
        if (g_contentH > listH + 0.5f) {  // scroll indicator
            float th = std::max(24.f, listH * listH / g_contentH);
            float ty = listTop + 6 + (listH - 12 - th) * (g_scrollY / (g_contentH - listH));
            Fill(D2D1::RectF(ListW() - 7, ty, ListW() - 4, ty + th), g_pal.faint, 1.5f);
        }
    }
    if (g_pvOpen) DrawPreview();
    if (g_actOpen) DrawActions();
    g_rt->PopAxisAlignedClip();

    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (layer) g_rt->PopLayer();
    HRESULT hr = g_rt->EndDraw();
    HRESULT pr = g_swap->Present(1, 0);
    if (hr == D2DERR_RECREATE_TARGET || pr == DXGI_ERROR_DEVICE_REMOVED || pr == DXGI_ERROR_DEVICE_RESET) DiscardTarget();
}

static float SelTarget() { return g_results.empty() ? 0.f : g_itemY[std::clamp(g_sel, 0, (int)g_itemY.size() - 1)]; }

static bool Animating() {
    double t = NowSec();
    bool fading = g_cfg.animations && t - g_shownAt < 0.17;
    bool sliding = std::fabs(g_selPix - SelTarget()) > 0.3f;
    bool toast = t - g_toastAt < 1.3;
    return fading || sliding || toast || g_geoAnim;
}

static void Invalidate() {
    if (!g_visible) return;
    Render();
    if (Animating()) SetTimer(g_hwnd, TIMER_ANIM, 8, nullptr);
}

static void ResizeToFit() {
    SetGeometry(true);
    if (g_pvOpen && !g_geoAnim) PvPositionHost();
}

static void ClampScroll() {
    g_scrollY = std::clamp(g_scrollY, 0.f, std::max(0.f, g_contentH - ListH()));
}

// Scrolls so the selected row (and its section header) is in view.
static void SelectionChanged(bool snap) {
    if (g_results.empty()) return;
    float y = g_itemY[g_sel];
    float top = y - (g_header[g_sel].empty() ? 0 : kHeadH) - (g_sel == 0 ? kListTop : 0);
    float bottom = y + g_itemH[g_sel] + (g_sel == (int)g_results.size() - 1 ? kPad : 0);
    if (top < g_scrollY) g_scrollY = top;
    if (bottom > g_scrollY + ListH()) g_scrollY = bottom - ListH();
    ClampScroll();
    if (snap || !g_cfg.animations) g_selPix = y;
    if (g_confirm != g_sel) g_confirm = -1;
    PvSchedule();
}

enum : UINT { WM_APP_ANSWER = WM_APP + 41, WM_APP_RATES = WM_APP + 42 };
enum { TIMER_ANSWER = 5 };

// Starts the wait-then-fetch for the online answer the current text asks for, if any.
static void ScheduleAnswer() {
    KillTimer(g_hwnd, TIMER_ANSWER);
    if (!g_cfg.onlineAnswers) return;
    std::wstring key = AnswerKey(g_text);
    g_answerWanted = key;
    if (!key.empty() && !g_cards.count(key)) SetTimer(g_hwnd, TIMER_ANSWER, 350, nullptr);
}

struct AnswerJob {
    std::wstring key;
    std::shared_ptr<Answers::Card> card;
};

static void FetchAnswer(const std::wstring& key) {
    if (key.empty() || g_cards.count(key) || g_answerJobs > 3) return;
    g_cards[key] = nullptr;  // in flight; also stops repeat requests if it fails
    g_answerJobs++;
    std::thread([key] {
        auto card = std::make_shared<Answers::Card>();
        bool ok = key[0] == L'd' ? Answers::FetchDefinition(key.substr(2), *card) : Answers::FetchWikipedia(key.substr(2), *card);
        auto* job = new AnswerJob{key, ok ? card : nullptr};
        g_answerJobs--;
        if (!PostMessageW(g_hwnd, WM_APP_ANSWER, 0, (LPARAM)job)) delete job;
    }).detach();
}

// Exchange rates: cached in rates.json for 12 hours, fetched in the background when needed.
static void LoadRates(bool fetchIfStale) {
    std::wstring path = DataDir() + L"\\rates.json";
    if (g_rates.perUsd.empty()) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD size = GetFileSize(f, nullptr), rd = 0;
            std::string buf(size, '\0');
            ReadFile(f, &buf[0], size, &rd, nullptr);
            FILETIME ft;
            GetFileTime(f, nullptr, nullptr, &ft);
            CloseHandle(f);
            Answers::Rates r;
            if (Answers::ParseRates(buf, r)) {
                r.fetchedAt = (long long)((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000000ULL);
                g_rates = r;
            }
        }
    }
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    long long nowSec = (long long)((((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime) / 10000000ULL);
    bool stale = g_rates.perUsd.empty() || nowSec - g_rates.fetchedAt > 12 * 3600;
    if (!stale || !fetchIfStale || !g_cfg.onlineAnswers || g_ratesLoading.exchange(true)) return;
    std::thread([path, nowSec] {
        std::string json;
        auto* r = new Answers::Rates;
        if (Answers::FetchRates(json) && Answers::ParseRates(json, *r)) {
            r->fetchedAt = nowSec;
            HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD w;
                WriteFile(f, json.data(), (DWORD)json.size(), &w, nullptr);
                CloseHandle(f);
            }
        } else {
            r->perUsd.clear();
        }
        if (!PostMessageW(g_hwnd, WM_APP_RATES, 0, (LPARAM)r)) delete r;
    }).detach();
}

struct ContentJob {
    std::wstring sql;
    std::shared_ptr<std::vector<Contents::Hit>> hits;
};

// ---- PDF text, read by Saerch itself (pdftext.h) ------------------------------------------------
// The Windows Search index only has a PDF's text if the PDF filter installed on the PC could read
// it, which often fails. So after each file scan a low-priority thread reads new or changed PDFs
// into pdftext.bin, and searches inside files also look through that file.
static std::mutex g_pdfLock;  // held while pdftext.bin is read or replaced
static std::atomic<bool> g_pdfBuilding{false};
static int g_pdfCount = -1;  // PDFs with text, after the last pass (-1 = not known yet)
enum : UINT { WM_APP_PDFTEXT = WM_APP + 49 };
static std::wstring PdfCachePath() { return DataDir() + L"\\pdftext.bin"; }

static void StartPdfText() {
    if (!g_cfg.files || !g_cfg.contents || !g_cfg.readPdfs || !g_fileIndex || g_pdfBuilding.exchange(true)) return;
    struct Want {
        std::wstring path;
        ULONGLONG size, mtime;
    };
    auto want = std::make_shared<std::vector<Want>>();
    const Files::Index& ix = *g_fileIndex;
    for (auto& e : ix.entries) {
        if (e.isDir || e.nameLen < 5 || e.size > (40ull << 20)) continue;
        std::wstring_view low = ix.Lower(e);
        if (low.substr(low.size() - 4) != L".pdf") continue;
        std::wstring p = ix.Path(e);
        if (!Contents::SkippedPath(p)) want->push_back({std::move(p), e.size, e.mtime});
    }
    std::thread([want] {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);  // low CPU and disk priority
        const std::wstring file = PdfCachePath();
        std::string old;
        {
            std::lock_guard<std::mutex> lock(g_pdfLock);
            old = Pdf::ReadAll(file);
        }
        struct Prev {
            ULONGLONG size, mtime;
            std::string_view text;
        };
        std::unordered_map<std::string, Prev> prev;
        Pdf::ForEach(old, [&](std::string_view path, ULONGLONG size, ULONGLONG mtime, std::string_view text) {
            prev[std::string(path)] = {size, mtime, text};
            return true;
        });
        std::vector<Pdf::Record> recs;
        recs.reserve(want->size());
        std::unordered_set<std::string> done;
        int fresh = 0, withText = 0;
        bool stopped = false;
        auto save = [&](bool final) {
            std::vector<Pdf::Record> all;
            const std::vector<Pdf::Record>* out = &recs;
            if (!final) {  // a checkpoint keeps what isn't re-checked yet
                all = recs;
                for (auto& kv : prev)
                    if (!done.count(kv.first)) all.push_back({kv.first, kv.second.size, kv.second.mtime, std::string(kv.second.text)});
                out = &all;
            }
            std::lock_guard<std::mutex> lock(g_pdfLock);
            Pdf::WriteCache(file, *out);
        };
        for (auto& w : *want) {
            if (!g_cfg.readPdfs) {  // turned off in Settings meanwhile
                stopped = true;
                break;
            }
            Pdf::Record r;
            r.path = Pdf::Utf8(w.path);
            r.size = w.size, r.mtime = w.mtime;
            if (!done.insert(r.path).second) continue;
            auto it = prev.find(r.path);
            if (it != prev.end() && it->second.size == w.size && it->second.mtime == w.mtime) {
                r.text = std::string(it->second.text);
            } else {
                r.text = Pdf::Utf8(Fold(Pdf::ExtractText(w.path)));
                if (++fresh % 100 == 0) save(false);
            }
            withText += !r.text.empty();
            recs.push_back(std::move(r));
        }
        if (!stopped && (fresh || recs.size() != prev.size())) save(true);
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        PostMessageW(g_hwnd, WM_APP_PDFTEXT, stopped ? (WPARAM)-1 : (WPARAM)withText, fresh > 0 || recs.size() != prev.size());
    }).detach();
}

// PDFs from pdftext.bin whose text has every word: those with the words side by side first, then
// newest first. Runs on a worker thread.
static std::vector<Contents::Hit> SearchPdfs(const Contents::Request& rq) {
    std::vector<Contents::Hit> hits;
    if (!g_cfg.readPdfs) return hits;
    const std::wstring& k = rq.kind;
    if (!(k.empty() || k == L"file" || k == L"pdf" || k == L"doc")) return hits;
    if (!rq.ext.empty() && _wcsicmp(rq.ext.c_str(), L"pdf") != 0) return hits;
    std::vector<std::wstring> clean;
    for (auto& w : rq.words) {
        std::wstring c = Contents::CleanWord(w);
        if (!c.empty()) clean.push_back(c);
    }
    if (clean.empty()) return hits;
    std::vector<std::pair<std::string, bool>> words;  // UTF-8 word, prefix match
    for (size_t i = 0; i < clean.size(); i++) words.push_back({Pdf::Utf8(clean[i]), Contents::PrefixWord(i, clean.size(), clean[i])});
    std::string phrase;
    for (auto& w : words) phrase += (phrase.empty() ? "" : " ") + w.first;
    std::vector<bool> together;  // per hit: the words appear as one phrase
    std::string raw;
    {
        std::lock_guard<std::mutex> lock(g_pdfLock);
        raw = Pdf::ReadAll(PdfCachePath());
    }
    Pdf::ForEach(raw, [&](std::string_view path, ULONGLONG, ULONGLONG mtime, std::string_view text) {
        if (text.empty() || mtime < rq.after || mtime >= rq.before) return true;
        for (auto& w : words)
            if (!Pdf::HasWord(text, w.first, w.second)) return true;
        std::wstring p = Pdf::Wide(path);
        bool inScope = rq.scopes.empty();
        for (auto& s : rq.scopes)
            if (!s.empty() && p.size() > s.size() && _wcsnicmp(p.c_str(), s.c_str(), s.size()) == 0 &&
                (p[s.size()] == L'\\' || s.back() == L'\\'))
                inScope = true;
        if (!inScope || Contents::SkippedPath(p) || GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
        Contents::Hit h;
        h.path = p;
        h.name = p.substr(p.find_last_of(L'\\') + 1);
        h.mtime = mtime;
        hits.push_back(std::move(h));
        together.push_back(words.size() > 1 && Pdf::HasWord(text, phrase, words.back().second));
        return true;
    });
    std::vector<size_t> order(hits.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (together[a] != together[b]) return (bool)together[a];
        return hits[a].mtime > hits[b].mtime;
    });
    std::vector<Contents::Hit> sorted;
    for (size_t i = 0; i < order.size() && i < (size_t)rq.top; i++) sorted.push_back(std::move(hits[order[i]]));
    return sorted;
}

// Waits for a pause in typing, then asks the index (see TIMER_CONTENT).
static void ScheduleContent() {
    KillTimer(g_hwnd, TIMER_CONTENT);
    std::wstring sql = ContentSql();
    g_contentWanted = sql;
    if (!sql.empty() && !g_contentCache.count(sql)) SetTimer(g_hwnd, TIMER_CONTENT, 300, nullptr);
}

static void FetchContent(const std::wstring& sql) {
    if (sql.empty() || g_contentCache.count(sql)) return;
    if (g_contentJobs > 2) {  // the index is slow right now; try again shortly
        SetTimer(g_hwnd, TIMER_CONTENT, 300, nullptr);
        return;
    }
    if (g_contentCache.size() > 64) g_contentCache.clear();
    g_contentCache[sql] = nullptr;  // in flight
    g_contentJobs++;
    Contents::Request rq;
    ContentRequest(rq, nullptr);  // the request sql was built from
    std::thread([sql, rq] {
        auto hits = std::make_shared<std::vector<Contents::Hit>>();
        std::vector<Contents::Hit> index;
        Contents::Query(sql, index);  // on failure (index off) the list stays empty
        // PDFs Saerch read itself go first (the index may have no text for them), then the
        // index's own ranking, without repeats.
        std::vector<Contents::Hit> pdfs = SearchPdfs(rq);
        auto add = [&](Contents::Hit& h) {
            for (auto& m : *hits)
                if (_wcsicmp(m.path.c_str(), h.path.c_str()) == 0) return;
            hits->push_back(std::move(h));
        };
        for (size_t i = 0; i < pdfs.size() && i < 10; i++) add(pdfs[i]);
        for (auto& h : index) add(h);
        for (size_t i = 10; i < pdfs.size(); i++) add(pdfs[i]);
        if (hits->size() > (size_t)rq.top) hits->resize(rq.top);
        auto* job = new ContentJob{sql, hits};
        g_contentJobs--;
        if (!PostMessageW(g_hwnd, WM_APP_CONTENT, 0, (LPARAM)job)) delete job;
    }).detach();
}

static void Refresh() {
    g_actOpen = false;
    g_actFilter.clear();
    RunSearch();
    g_scrollY = 0;
    g_selPix = SelTarget();
    ResizeToFit();
    Invalidate();
    ScheduleAnswer();
    ScheduleContent();
    PvSchedule();
}

// Re-runs the search after background data arrives, keeping the same row selected.
static void RefreshKeep() {
    // An empty bar only has results when a category is browsing (Files lists newest files).
    if (!g_visible || (Trim(g_text).empty() && !g_category)) return;
    std::wstring title = g_results.empty() ? L"" : g_results[g_sel].title;
    Kind kind = g_results.empty() ? Kind::Web : g_results[g_sel].kind;
    float scroll = g_scrollY;
    bool hadSel = g_sel > 0;
    RunSearch();
    g_scrollY = 0;
    if (hadSel)
        for (int i = 0; i < (int)g_results.size(); i++)
            if (g_results[i].kind == kind && g_results[i].title == title) {
                g_sel = i;
                g_scrollY = scroll;
                break;
            }
    SelectionChanged(true);
    ResizeToFit();
    Invalidate();
}

// ---------------------------------------------------------------------------------------------
// Show / hide / launch
// ---------------------------------------------------------------------------------------------

static void Toast(const std::wstring& s) {
    g_toast = s;
    g_toastAt = NowSec();
    Invalidate();
}

static void HideLauncher() {
    if (!g_visible) return;
    g_visible = false;  // first, so closing the preview doesn't animate
    PvClose();
    g_actOpen = false;
    g_actFilter.clear();
    g_altShow = g_ctrlShow = false;
    ShowWindow(g_hwnd, SW_HIDE);
    KillTimer(g_hwnd, TIMER_CTRL);
    KillTimer(g_hwnd, TIMER_CARET);
    KillTimer(g_hwnd, TIMER_ANIM);
    SaveLearn();
}

static void ClipPruneAndSave() {
    g_clip.Prune(Clip::RetentionSecs(g_cfg.clipKeep), Clip::NowSec());
    if (g_clip.Dirty()) g_clip.Save(ClipPath());
}

// Re-reads browser bookmarks on a worker thread when their files changed (checked at most every
// 30 seconds, when the bar opens). The result arrives as WM_APP_BOOKMARKS.
static void StartBookmarks(bool force) {
    if (!g_cfg.bookmarks || (!force && NowSec() - g_bmCheckedAt < 30) || g_bmLoading.exchange(true)) return;
    g_bmCheckedAt = NowSec();
    std::wstring last = g_bmStamp;
    std::thread([last] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        auto src = Bookmarks::FindSources();
        std::wstring stamp = Bookmarks::Stamp(src);
        BmLoad* load = nullptr;  // null = nothing changed
        if (stamp != last) {
            load = new BmLoad;
            load->stamp = stamp;
            for (auto& it : Bookmarks::Load(src)) {
                BmEntry e;
                e.title = MakeWordIndex(it.title);
                e.host = Fold(Bookmarks::Host(it.url));
                e.it = std::move(it);
                load->items.push_back(std::move(e));
            }
        }
        if (!PostMessageW(g_hwnd, WM_APP_BOOKMARKS, 0, (LPARAM)load)) delete load;
    }).detach();
}

// Lists the open windows on a worker thread; the list arrives as WM_APP_WINDOWS.
static void StartWindowList() {
    if (!g_cfg.windows || g_winListing.exchange(true)) return;
    std::thread([] {
        auto* v = new std::vector<WinList::Win>(WinList::Enumerate(GetCurrentProcessId()));
        if (!PostMessageW(g_hwnd, WM_APP_WINDOWS, 0, (LPARAM)v)) delete v;
    }).detach();
}

static void ShowLauncher() {
    {
        HWND fg = GetForegroundWindow();
        if (fg && fg != g_hwnd) g_prevFg = fg;  // clipboard rows paste back into it
    }
    if (IniChanged()) {
        UnregisterHotKey(g_hwnd, HOTKEY_ID);
        LoadConfig();
        RegisterHotKey(g_hwnd, HOTKEY_ID, g_cfg.hotMods | MOD_NOREPEAT, g_cfg.hotVk);
    }
    POINT pt = {0, 0};  // (0,0) is always on the primary monitor
    if (g_cfg.monitor == 0) GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    UINT dpiX = 96, dpiY = 96;
    typedef HRESULT(WINAPI * GetDpiForMonitor_t)(HMONITOR, int, UINT*, UINT*);
    static auto getDpi = (GetDpiForMonitor_t)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    if (getDpi) getDpi(mon, 0, &dpiX, &dpiY);
    float scale = dpiX / 96.f;
    if (scale != g_scale) {
        g_scale = scale;
        if (g_rt && g_swap) BindBackbuffer();  // the target bitmap carries the DPI
        // Ask the shell for a standard icon size so it picks a real frame instead of rescaling one.
        int need = (int)std::lround(kIcon * g_scale), px = 256;
        for (int s : {16, 20, 24, 32, 40, 48, 64, 96, 128, 256})
            if (s >= need) {
                px = s;
                break;
            }
        if (px != g_iconPx) {
            {
                std::lock_guard<std::mutex> lk(g_iconMx);
                g_iconPx = px;
            }
            ClearIcons();
        }
    }
    LoadPalette();

    // "Remember last search" brings back the text (selected, so typing replaces it) and category.
    std::wstring keepText = g_cfg.keepQuery ? g_text : L"";
    int keepCategory = g_cfg.keepQuery ? g_category : 0;
    g_text.clear();
    g_caret = g_anchor = 0;
    g_results.clear();
    g_header.clear();
    g_itemY.clear();
    g_itemH.clear();
    g_contentH = 0;
    g_sel = 0;
    g_scrollY = 0;
    g_selPix = 0;
    g_confirm = -1;
    g_toast.clear();
    g_actOpen = false;
    g_actFilter.clear();
    g_altShow = g_ctrlShow = false;
    g_altArmed = GetAsyncKeyState(VK_MENU) >= 0;  // opened with Alt+Space: wait for Alt to be released
    g_category = 0;

    // Centred, a little above the upper third like Spotlight, or nearer the middle.
    const RECT& wa = mi.rcWork;
    int sw = (int)std::lround(BarW() * g_scale);
    int sx = wa.left + (wa.right - wa.left - sw) / 2;
    int sy = wa.top + (int)((wa.bottom - wa.top) * (g_cfg.position == 1 ? 0.34 : 0.24));
    int m = (int)std::lround(kMargin * g_scale);
    g_winPos = {sx - m, sy - m};
    g_tgtPos = g_winPos;
    g_curL = (float)sx, g_curW = BarW(), g_curH = kInputH;
    g_geoAnim = false;
    g_monRc = mi.rcMonitor;
    int w = (int)std::lround((BarW() + 2 * kMargin) * g_scale);
    int h = (int)std::lround((kInputH + 2 * kMargin) * g_scale);
    SetWindowPos(g_hwnd, HWND_TOPMOST, g_winPos.x, g_winPos.y, w, h, SWP_NOACTIVATE);
    ResizeTarget(w, h);
    RequestWallpaper(g_monRc);  // reloads only if the wallpaper or monitor changed

    g_visible = true;
    g_caretOn = true;
    g_shownAt = NowSec();
    Render();  // draw before showing so the first frame is complete
    ShowWindow(g_hwnd, SW_SHOW);
    // The hotkey gives this process the right to take focus.
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    SetTimer(g_hwnd, TIMER_CARET, GetCaretBlinkTime(), nullptr);
    if (g_cfg.animations) SetTimer(g_hwnd, TIMER_ANIM, 8, nullptr);
    if (!keepText.empty() || keepCategory) {
        g_text = keepText;
        g_category = keepCategory;
        g_anchor = 0;
        g_caret = (int)g_text.size();
        Refresh();
    }

    // Quiet refresh if the index is old (new Store apps don't touch the Start menu folders).
    if (NowSec() - g_lastIndex > 300) StartIndex(g_hwnd);
    if (g_cfg.files && NowSec() - g_fileIndexAt > 900) StartFileIndex();
    ClipPruneAndSave();
    g_contentCache.clear();  // files change between opens; ask the index afresh
    StartWindowList();
    StartBookmarks(false);
}

static void RunCommand(const std::wstring& id) {
    auto open = [](const wchar_t* file, const wchar_t* params = nullptr) {
        ShellExecuteW(nullptr, L"open", file, params, nullptr, SW_SHOWNORMAL);
    };
    if (id == L"lock") LockWorkStation();
    else if (id == L"sleep") SetSuspendState(FALSE, FALSE, FALSE);
    else if (id == L"hibernate") SetSuspendState(TRUE, FALSE, FALSE);
    else if (id == L"shutdown") open(L"shutdown.exe", L"/s /hybrid /t 0");
    else if (id == L"restart") open(L"shutdown.exe", L"/r /t 0");
    else if (id == L"signout") ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_FLAG_PLANNED);
    else if (id == L"taskmgr") open(L"taskmgr.exe");
    else if (id == L"control") open(L"control.exe");
    else if (id == L"devmgmt") open(L"devmgmt.msc");
    else if (id == L"services") open(L"services.msc");
    else if (id == L"regedit") open(L"regedit.exe");
    else if (id == L"netconnections") open(L"ncpa.cpl");
    else if (id == L"settings") open(L"ms-settings:");
    else if (id == L"windowsupdate") open(L"ms-settings:windowsupdate");
    else if (id == L"installedapps") open(L"ms-settings:appsfeatures");
    else if (id == L"display") open(L"ms-settings:display");
    else if (id == L"sound") open(L"ms-settings:sound");
    else if (id == L"bluetooth") open(L"ms-settings:bluetooth");
    else if (id == L"printers") open(L"ms-settings:printers");
    else if (id == L"explorer") open(L"explorer.exe");
    else if (id == L"terminal") {
        if ((INT_PTR)ShellExecuteW(nullptr, L"open", L"wt.exe", nullptr, nullptr, SW_SHOWNORMAL) <= 32)
            open(L"powershell.exe");
    } else if (id == L"emptyrecyclebin") {
        SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    }
}

enum class LaunchHow { Open, Location, Admin, Properties, Uninstall, OpenWith };
static bool DoActionCommand(const std::wstring& cmd);  // timers, reminders, notes, email
static void PreviewSelected();                        // Quick Look

static void ShowInExplorer(const std::wstring& path) {
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str());
    if (pidl) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
    }
}

struct LaunchJob {
    Result r;
    LaunchHow how;
};

// Runs after the window is hidden, so a slow shell call never shows as a frozen bar.
static void DoLaunch(LaunchJob* job) {
    const Result& r = job->r;
    switch (r.kind) {
        case Kind::App: {
            std::wstring appFile = r.app >= 0 && r.app < (int)g_apps.size() ? g_apps[r.app].target : L"";
            if (job->how == LaunchHow::Properties) {
                if (!appFile.empty()) SHObjectProperties(nullptr, SHOP_FILEPATH, appFile.c_str(), nullptr);
                break;
            }
            if (job->how == LaunchHow::Uninstall) {
                ShellExecuteW(nullptr, L"open", L"ms-settings:appsfeatures", nullptr, nullptr, SW_SHOWNORMAL);
                break;
            }
            if (job->how == LaunchHow::Location) {
                std::wstring p = r.app >= 0 && r.app < (int)g_apps.size() ? g_apps[r.app].target : L"";
                if (!p.empty()) {
                    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(p.c_str());
                    if (pidl) {
                        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
                        ILFree(pidl);
                    }
                } else {
                    ShellExecuteW(nullptr, L"open", L"shell:AppsFolder", nullptr, nullptr, SW_SHOWNORMAL);
                }
                break;
            }
            std::wstring target = L"shell:AppsFolder\\" + r.target;
            std::wstring file = target;
            if (job->how == LaunchHow::Admin && r.app >= 0 && !g_apps[r.app].target.empty()) file = g_apps[r.app].target;
            SHELLEXECUTEINFOW sei = {sizeof(sei)};
            sei.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI;
            sei.lpVerb = job->how == LaunchHow::Admin ? L"runas" : L"open";
            sei.lpFile = file.c_str();
            sei.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&sei) && job->how == LaunchHow::Admin) {
                sei.lpFile = target.c_str();
                ShellExecuteExW(&sei);
            }
            break;
        }
        case Kind::Command:
            RunCommand(r.target);
            break;
        case Kind::Setting:
        case Kind::Web:
        case Kind::Url:
        case Kind::Answer:
        case Kind::Bookmark:
        case Kind::QuickKey:
            ShellExecuteW(nullptr, L"open", r.target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case Kind::File: {
            const std::wstring& p = r.target;
            if (job->how == LaunchHow::Properties) SHObjectProperties(nullptr, SHOP_FILEPATH, p.c_str(), nullptr);
            else if (job->how == LaunchHow::Location) ShowInExplorer(p);
            else {
                SHELLEXECUTEINFOW sei = {sizeof(sei)};
                sei.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI | SEE_MASK_INVOKEIDLIST;
                sei.lpVerb = job->how == LaunchHow::Admin ? L"runas" : job->how == LaunchHow::OpenWith ? L"openas" : nullptr;
                sei.lpFile = p.c_str();
                sei.nShow = SW_SHOWNORMAL;
                ShellExecuteExW(&sei);
            }
            break;
        }
        case Kind::Window: {
            HWND h = (HWND)(ULONG_PTR)_wcstoui64(r.target.c_str(), nullptr, 10);
            if (job->how == LaunchHow::Location) ShowInExplorer(r.detail);
            else WinList::SwitchTo(h);
            break;
        }
        case Kind::Calc:
        case Kind::Action:
        case Kind::Clip:
            break;
    }
    delete job;
}

static void Activate(int i, LaunchHow how) {
    if (i < 0 || i >= (int)g_results.size()) return;
    Result& r = g_results[i];
    if (r.kind == Kind::Calc) {
        CopyToClipboard(g_hwnd, r.copyText);
        double v;
        if (Calc::detail::ParseCleanDecimal(r.copyText, v)) {
            g_calcCtx.hasAns = true;
            g_calcCtx.ans = v;
        }
        Toast(L"Copied " + r.copyText);
        return;
    }
    if (r.kind == Kind::Action) {
        std::wstring cmd = r.target;
        if (DoActionCommand(cmd)) HideLauncher();
        return;
    }
    if (r.kind == Kind::QuickKey && r.target.rfind(L"fill|", 0) == 0) {
        DoActionCommand(r.target);  // puts "gh " in the bar, ready for the search words
        return;
    }
    if (r.kind == Kind::Clip) {
        // Put it back on the clipboard, then paste it into the window that was in front.
        CopyToClipboard(g_hwnd, r.copyText);
        HWND prev = g_prevFg;
        HideLauncher();
        if (how == LaunchHow::Open && prev && IsWindow(prev) && SetForegroundWindow(prev))
            SetTimer(g_hwnd, TIMER_PASTE, 90, nullptr);
        return;
    }
    if (r.destructive && g_confirm != i) {
        g_confirm = i;
        g_sel = i;
        SelectionChanged(false);
        Invalidate();
        return;
    }
    if (how == LaunchHow::Open || how == LaunchHow::Admin) RecordLearn(g_text, r.key);
    auto* job = new LaunchJob{r, how};
    HideLauncher();
    PostMessageW(g_hwnd, WM_APP_LAUNCH, 0, (LPARAM)job);
}

// ---------------------------------------------------------------------------------------------
// Actions panel (Ctrl+K)
// ---------------------------------------------------------------------------------------------

static std::vector<Action> BuildActions(const Result& r) {
    std::vector<Action> a;
    bool hasFile = r.kind == Kind::App && r.app >= 0 && r.app < (int)g_apps.size() && !g_apps[r.app].target.empty();
    switch (r.kind) {
        case Kind::App:
            a.push_back({ActId::Open, L"Open", {L"↵"}, 0xE8A7});
            a.push_back({ActId::Admin, L"Run as administrator", {L"Ctrl", L"Shift", L"↵"}, 0xE7EF});
            if (hasFile) {
                a.push_back({ActId::Location, L"Show in File Explorer", {L"Ctrl", L"↵"}, 0xEC50});
                a.push_back({ActId::QuickLook, L"Quick Look", {L"Ctrl", L"Y"}, 0xE7B3});
                a.push_back({ActId::CopyPath, L"Copy path", {L"Ctrl", L"C"}, 0xE8C8});
                a.push_back({ActId::Properties, L"Properties", {L"Alt", L"↵"}, 0xE946});
            }
            a.push_back({ActId::CopyName, L"Copy name", {}, 0xE8C8});
            a.push_back({ActId::Uninstall, L"Uninstall…", {}, 0xE74D, true});
            break;
        case Kind::Setting:
            a.push_back({ActId::Open, L"Open in Settings", {L"↵"}, 0xE713});
            a.push_back({ActId::CopyName, L"Copy name", {}, 0xE8C8});
            a.push_back({ActId::CopyUrl, L"Copy settings link", {}, 0xE71B});
            break;
        case Kind::Command:
            a.push_back({ActId::Open, r.destructive ? L"Run (asks first)" : L"Run", {L"↵"}, r.glyph ? r.glyph : (wchar_t)0xE768});
            a.push_back({ActId::CopyName, L"Copy name", {}, 0xE8C8});
            break;
        case Kind::Calc:
            a.push_back({ActId::CopyResult, L"Copy result", {L"↵"}, 0xE8C8});
            a.push_back({ActId::CopyName, L"Copy expression", {}, 0xE8C8});
            break;
        case Kind::File:
            a.push_back({ActId::Open, L"Open", {L"↵"}, 0xE8A7});
            a.push_back({ActId::QuickLook, L"Quick Look", {L"Ctrl", L"Y"}, 0xE7B3});
            a.push_back({ActId::OpenWith, L"Open with…", {}, 0xE7AC});
            a.push_back({ActId::Location, L"Show in File Explorer", {L"Ctrl", L"↵"}, 0xEC50});
            a.push_back({ActId::CopyPath, L"Copy path", {L"Ctrl", L"C"}, 0xE8C8});
            a.push_back({ActId::CopyName, L"Copy name", {}, 0xE8C8});
            a.push_back({ActId::Properties, L"Properties", {L"Alt", L"↵"}, 0xE946});
            break;
        case Kind::Action:
            if (!r.target.empty()) a.push_back({ActId::Open, r.target.rfind(L"cancel|", 0) == 0 ? L"Cancel" : L"Run", {L"↵"}, r.glyph});
            a.push_back({ActId::CopyName, L"Copy text", {}, 0xE8C8});
            break;
        case Kind::Answer:
            a.push_back({ActId::Open, L"Open the full page", {L"↵"}, 0xE774});
            a.push_back({ActId::CopyName, L"Copy text", {L"Ctrl", L"C"}, 0xE8C8});
            a.push_back({ActId::CopyUrl, L"Copy link", {}, 0xE71B});
            break;
        case Kind::Web:
        case Kind::Url:
            a.push_back({ActId::Open, r.kind == Kind::Url ? L"Open in browser" : L"Search the web", {L"↵"}, 0xE774});
            a.push_back({ActId::CopyUrl, L"Copy link", {}, 0xE71B});
            a.push_back({ActId::CopyName, L"Copy text", {L"Ctrl", L"C"}, 0xE8C8});
            break;
        case Kind::QuickKey:
            a.push_back({ActId::Open, L"Open", {L"↵"}, 0xE765});
            if (r.target.rfind(L"fill|", 0) != 0) a.push_back({ActId::CopyUrl, L"Copy link", {}, 0xE71B});
            break;
        case Kind::Bookmark:
            a.push_back({ActId::Open, L"Open in browser", {L"↵"}, 0xE774});
            a.push_back({ActId::CopyUrl, L"Copy link", {L"Ctrl", L"C"}, 0xE71B});
            a.push_back({ActId::CopyName, L"Copy title", {}, 0xE8C8});
            break;
        case Kind::Window:
            a.push_back({ActId::Open, L"Switch to window", {L"↵"}, 0xE737});
            a.push_back({ActId::CloseWindow, L"Close window", {}, 0xE711, true});
            if (!r.detail.empty()) a.push_back({ActId::Location, L"Show program in File Explorer", {L"Ctrl", L"↵"}, 0xEC50});
            a.push_back({ActId::CopyName, L"Copy title", {}, 0xE8C8});
            break;
        case Kind::Clip:
            a.push_back({ActId::Open, L"Paste", {L"↵"}, 0xE77F});
            a.push_back({ActId::CopyName, L"Copy", {L"Ctrl", L"C"}, 0xE8C8});
            a.push_back({ActId::ClipDelete, L"Remove from history", {}, 0xE74D, true});
            break;
    }
    return a;
}

static void FilterActions() {
    g_actShown.clear();
    std::wstring f = Fold(Trim(g_actFilter));
    for (int i = 0; i < (int)g_actAll.size(); i++) {
        if (f.empty()) {
            g_actShown.push_back(i);
            continue;
        }
        WordIndex w = MakeWordIndex(g_actAll[i].name);
        if (MatchText(f, SplitSpaces(f), w.folded, w.starts, w.acronym).score) g_actShown.push_back(i);
    }
    g_actSel = std::clamp(g_actSel, 0, std::max(0, (int)g_actShown.size() - 1));
}

static void ResizeToFit();
static void CloseActions() {
    if (!g_actOpen) return;
    g_actOpen = false;
    g_actFilter.clear();
    ResizeToFit();
    Invalidate();
}

static void OpenActions() {
    if (g_results.empty()) return;
    g_actAll = BuildActions(g_results[g_sel]);
    g_actFilter.clear();
    g_actSel = 0;
    FilterActions();
    g_actOpen = true;
    ResizeToFit();
    Invalidate();
}

static void RunAction(int shownIndex) {
    if (shownIndex < 0 || shownIndex >= (int)g_actShown.size() || g_results.empty()) return;
    Action a = g_actAll[g_actShown[shownIndex]];
    Result& r = g_results[g_sel];
    CloseActions();
    switch (a.id) {
        case ActId::Open: Activate(g_sel, LaunchHow::Open); break;
        case ActId::Admin: Activate(g_sel, LaunchHow::Admin); break;
        case ActId::Location: Activate(g_sel, LaunchHow::Location); break;
        case ActId::Properties: Activate(g_sel, LaunchHow::Properties); break;
        case ActId::Uninstall: Activate(g_sel, LaunchHow::Uninstall); break;
        case ActId::CopyResult: Activate(g_sel, LaunchHow::Open); break;
        case ActId::QuickLook: PreviewSelected(); break;
        case ActId::OpenWith: Activate(g_sel, LaunchHow::OpenWith); break;
        case ActId::CopyPath:
            CopyToClipboard(g_hwnd, r.kind == Kind::File ? r.target : g_apps[r.app].target);
            Toast(L"Copied path");
            break;
        case ActId::CopyName:
            CopyToClipboard(g_hwnd, r.kind == Kind::Calc ? r.subtitle
                                    : (r.kind == Kind::Web || r.kind == Kind::Answer || r.kind == Kind::Clip) ? r.copyText
                                                                                                               : r.title);
            Toast(L"Copied");
            break;
        case ActId::CloseWindow: {
            HWND h = (HWND)(ULONG_PTR)_wcstoui64(r.target.c_str(), nullptr, 10);
            if (IsWindow(h)) PostMessageW(h, WM_CLOSE, 0, 0);  // the app may still ask to save
            g_windows.erase(std::remove_if(g_windows.begin(), g_windows.end(), [h](const OpenWin& w) { return w.w.hwnd == h; }),
                            g_windows.end());
            RefreshKeep();
            Toast(L"Asked the window to close");
            break;
        }
        case ActId::ClipDelete: {
            std::wstring text = r.copyText;
            g_clip.Remove(text);
            g_clip.Save(ClipPath());
            RefreshKeep();
            Toast(L"Removed from clipboard history");
            break;
        }
        case ActId::CopyUrl:
            CopyToClipboard(g_hwnd, r.target);
            Toast(L"Copied link");
            break;
    }
}

// Keys while the panel is open. Returns true when handled.
static bool OnActionKey(WPARAM vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    int n = (int)g_actShown.size();
    switch (vk) {
        case VK_ESCAPE:
            CloseActions();
            return true;
        case 'K':
            if (ctrl) {
                CloseActions();
                return true;
            }
            return false;
        case VK_UP:
        case VK_DOWN:
            if (n) g_actSel = (g_actSel + (vk == VK_DOWN ? 1 : -1) + n) % n;
            Invalidate();
            return true;
        case VK_RETURN:
            if (GetKeyState(VK_SHIFT) < 0 || ctrl) {
                CloseActions();
                return false;  // let the normal shortcut run
            }
            RunAction(g_actSel);
            return true;
        case VK_BACK:
            if (!g_actFilter.empty()) {
                if (ctrl) g_actFilter.clear();
                else g_actFilter.pop_back();
                FilterActions();
                ResizeToFit();
                Invalidate();
            }
            return true;
        case VK_TAB:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_DELETE:
            return true;  // swallowed so the search text stays put
    }
    if (ctrl) CloseActions();  // other Ctrl shortcuts act on the result as usual
    return false;
}

// ---------------------------------------------------------------------------------------------
// Text editing
// ---------------------------------------------------------------------------------------------

static bool IsWordChar(wchar_t c) { return iswalnum(c) || c == L'_'; }

static int WordLeft(int p) {
    while (p > 0 && !IsWordChar(g_text[p - 1])) p--;
    while (p > 0 && IsWordChar(g_text[p - 1])) p--;
    return p;
}
static int WordRight(int p) {
    int n = (int)g_text.size();
    while (p < n && !IsWordChar(g_text[p])) p++;
    while (p < n && IsWordChar(g_text[p])) p++;
    return p;
}

static void DeleteSelection() {
    int a = std::min(g_anchor, g_caret), b = std::max(g_anchor, g_caret);
    g_text.erase(a, b - a);
    g_caret = g_anchor = a;
}

static void InsertText(const std::wstring& s) {
    std::wstring clean;
    for (wchar_t c : s)
        if (c >= 32 || c == L'\t') clean.push_back(c == L'\t' ? L' ' : c);
    if (clean.empty()) return;
    DeleteSelection();
    g_text.insert(g_caret, clean);
    g_caret += (int)clean.size();
    g_anchor = g_caret;
    Refresh();
}

static void MoveCaret(int pos, bool shift) {
    g_caret = std::clamp(pos, 0, (int)g_text.size());
    if (!shift) g_anchor = g_caret;
    g_caretOn = true;
    SetTimer(g_hwnd, TIMER_CARET, GetCaretBlinkTime(), nullptr);
    Invalidate();
}

static void PreviewSelected();
static bool g_eatChar = false;  // swallow the WM_CHAR of a key we already handled

// Ctrl+1 All, Ctrl+2 Applications, Ctrl+3 Files, Ctrl+4 Actions; pressing the active one again
// goes back to All.
static void SetCategory(int c) {
    g_category = (g_category == c) ? 0 : c;
    Refresh();
}

static bool OnKey(WPARAM vk) {
    if (g_actOpen) {
        if (OnActionKey(vk)) return true;
        if (g_actOpen) return false;  // typing goes to the panel's filter via WM_CHAR
    }
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0;
    int n = (int)g_results.size();
    if (ctrl && vk == 'K') {
        OpenActions();
        return true;
    }
    if (alt && vk == VK_RETURN) {
        if (n && (g_results[g_sel].kind == Kind::App || g_results[g_sel].kind == Kind::File))
            Activate(g_sel, LaunchHow::Properties);
        return true;
    }
    switch (vk) {
        case VK_ESCAPE:
            if (g_pvOpen) {
                PvClose();
                return true;
            }
            if (!g_text.empty()) {
                g_text.clear();
                g_caret = g_anchor = 0;
                Refresh();
            } else {
                HideLauncher();
            }
            return true;
        case VK_RETURN:
            Activate(g_sel, ctrl && shift ? LaunchHow::Admin : ctrl ? LaunchHow::Location : LaunchHow::Open);
            return true;
        case VK_DOWN:
        case VK_UP:
            if (n && ctrl) {
                // Jump between sections, like Cmd+Up/Down in Spotlight.
                int cur = g_sel;
                while (cur > 0 && g_header[cur].empty()) cur--;  // start of the current section
                int target = cur;
                if (vk == VK_DOWN) {
                    for (int i = g_sel + 1; i < n; i++)
                        if (!g_header[i].empty()) {
                            target = i;
                            break;
                        }
                    if (target == cur) target = g_sel;  // already in the last section
                } else {
                    for (int i = cur - 1; i >= 0; i--)
                        if (!g_header[i].empty()) {
                            target = i;
                            break;
                        }
                }
                g_sel = target;
                SelectionChanged(false);
                Invalidate();
            } else if (n) {
                g_sel = (g_sel + (vk == VK_DOWN ? 1 : -1) + n) % n;
                SelectionChanged(std::fabs(g_itemY[g_sel] - g_selPix) > kRowH * 1.5f + kHeadH);
                Invalidate();
            }
            return true;
        case VK_NEXT:
        case VK_PRIOR:
            if (g_pvOpen) {  // page through the preview
                PvScrollBy((vk == VK_NEXT ? 1 : -1) * 500.f);
                return true;
            }
            if (n) {
                g_sel = std::clamp(g_sel + (vk == VK_NEXT ? 8 : -8), 0, n - 1);
                SelectionChanged(true);
                Invalidate();
            }
            return true;
        case VK_TAB:
            if (n && g_results[g_sel].kind == Kind::QuickKey) {  // "gh" + Tab -> "gh "
                g_text = g_results[g_sel].key.substr(3) + L" ";
                g_caret = g_anchor = (int)g_text.size();
                Refresh();
                return true;
            }
            // Autocomplete with the selected result's name.
            if (n && g_results[g_sel].kind != Kind::Web && g_results[g_sel].kind != Kind::Calc && g_results[g_sel].kind != Kind::Clip) {
                g_text = g_results[g_sel].title;
                g_caret = g_anchor = (int)g_text.size();
                Refresh();
            }
            return true;
        case VK_LEFT:
            if (g_pvOpen && !ctrl && !shift) {  // ← closes the preview
                PvClose();
                return true;
            }
            MoveCaret(ctrl ? WordLeft(g_caret) : (!shift && g_anchor != g_caret ? std::min(g_anchor, g_caret) : g_caret - 1), shift);
            return true;
        case VK_RIGHT:
            // → at the end of the text previews the selected file, like Spotlight.
            if (!ctrl && !shift && n && g_caret == (int)g_text.size() && g_anchor == g_caret) {
                if (!g_pvOpen) {
                    if (!ResultPath(g_results[g_sel]).empty()) PvOpen();
                    else Toast(L"No preview for this result");
                }
                return true;
            }
            MoveCaret(ctrl ? WordRight(g_caret) : (!shift && g_anchor != g_caret ? std::max(g_anchor, g_caret) : g_caret + 1), shift);
            return true;
        case VK_HOME:
            if (ctrl && n) {
                g_sel = 0;
                SelectionChanged(true);
                Invalidate();
            } else {
                MoveCaret(0, shift);
            }
            return true;
        case VK_END:
            if (ctrl && n) {
                g_sel = n - 1;
                SelectionChanged(true);
                Invalidate();
            } else {
                MoveCaret((int)g_text.size(), shift);
            }
            return true;
        case VK_BACK:
            if (g_text.empty() && g_category) {  // Backspace on an empty bar leaves the category
                SetCategory(0);
                return true;
            }
            if (g_anchor == g_caret && g_caret > 0) g_anchor = ctrl ? WordLeft(g_caret) : g_caret - 1;
            if (g_anchor != g_caret) {
                DeleteSelection();
                Refresh();
            }
            return true;
        case VK_DELETE:
            if (g_anchor == g_caret && g_caret < (int)g_text.size())
                g_anchor = ctrl ? WordRight(g_caret) : g_caret + 1;
            if (g_anchor != g_caret) {
                DeleteSelection();
                Refresh();
            }
            return true;
    }
    if (ctrl) {
        if (vk == 'A') {
            g_anchor = 0;
            g_caret = (int)g_text.size();
            Invalidate();
            return true;
        }
        if (vk == 'V') {
            InsertText(ReadClipboard(g_hwnd));
            return true;
        }
        if (vk == 'C' || vk == 'X') {
            if (g_anchor != g_caret) {
                int a = std::min(g_anchor, g_caret), b = std::max(g_anchor, g_caret);
                CopyToClipboard(g_hwnd, g_text.substr(a, b - a));
                if (vk == 'X') {
                    DeleteSelection();
                    Refresh();
                }
            } else if (vk == 'C' && n) {
                // Nothing selected: copy the result (a path, a calculation...).
                CopyToClipboard(g_hwnd, g_results[g_sel].copyText);
                Toast(L"Copied");
            }
            return true;
        }
        if (vk >= '1' && vk <= '5') {  // categories, like Cmd+1-4 in Tahoe's Spotlight (5 = Clipboard)
            if (vk == '5' && !ClipOn()) Toast(L"Clipboard history is off (Settings → Search)");
            else SetCategory((int)(vk - '1'));
            return true;
        }
        if (vk == 'Y') {
            PreviewSelected();
            return true;
        }
    }
    if (alt && vk >= '1' && vk <= '9') {  // open the Nth visible row
        int i = FirstVisible() + (int)(vk - '1');
        if (i < n) Activate(i, LaunchHow::Open);
        return true;
    }
    if (vk == VK_SPACE && shift && !ctrl && n) {  // Shift+Space previews, like Space in Finder
        g_eatChar = true;  // don't also type the space
        PreviewSelected();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// Tray and startup
// ---------------------------------------------------------------------------------------------

static NOTIFYICONDATAW g_nid = {};
static const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t kAppName[] = L"Saerch";

static bool StartupEnabled() {
    wchar_t buf[MAX_PATH * 2];
    DWORD sz = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kAppName, RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS;
}

static void SetStartup(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(exe) + L"\" --background";
        RegSetValueExW(k, kAppName, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kAppName);
    }
    RegCloseKey(k);
}

// The tray glyph ("*_") is white on a dark taskbar (icon 2) and dark on a light one (icon 3).
static bool g_trayLight = false;
static HICON TrayIcon() {
    DWORD v = 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    g_trayLight = v != 0;
    int cx = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem()), cy = GetSystemMetricsForDpi(SM_CYSMICON, GetDpiForSystem());
    HICON h = (HICON)LoadImageW(g_hinst, MAKEINTRESOURCEW(g_trayLight ? 3 : 2), IMAGE_ICON, cx, cy, 0);
    if (!h) h = (HICON)LoadImageW(g_hinst, MAKEINTRESOURCEW(1), IMAGE_ICON, cx, cy, 0);
    return h ? h : LoadIconW(nullptr, IDI_APPLICATION);
}
// Called when Windows' theme changes: swaps the tray glyph if the taskbar changed colour.
static void UpdateTrayIcon() {
    DWORD v = 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    if ((v != 0) == g_trayLight || !g_nid.hWnd) return;
    HICON old = g_nid.hIcon;
    g_nid.hIcon = TrayIcon();
    g_nid.uFlags = NIF_ICON;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    if (old) DestroyIcon(old);
}

static void AddTray() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = TrayIcon();
    swprintf(g_nid.szTip, ARRAYSIZE(g_nid.szTip), L"Saerch (%ls)", g_cfg.hotkeyText.c_str());
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static void OpenSettings();

static void TrayMenu() {
    HMENU m = CreatePopupMenu();
    std::wstring open = L"Open\t" + g_cfg.hotkeyText;
    AppendMenuW(m, MF_STRING, TRAY_OPEN, open.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (StartupEnabled() ? MF_CHECKED : 0), TRAY_STARTUP, L"Start with Windows");
    AppendMenuW(m, MF_STRING, TRAY_REINDEX, L"Rescan apps");
    AppendMenuW(m, MF_STRING, TRAY_SETTINGS, L"Settings…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, TRAY_EXIT, L"Exit");
    SetMenuDefaultItem(m, TRAY_OPEN, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
    switch (cmd) {
        case TRAY_OPEN: ShowLauncher(); break;
        case TRAY_STARTUP: SetStartup(!StartupEnabled()); break;
        case TRAY_REINDEX: StartIndex(g_hwnd); break;
        case TRAY_SETTINGS: OpenSettings(); break;
        case TRAY_EXIT: DestroyWindow(g_hwnd); break;
    }
}

// ---------------------------------------------------------------------------------------------
// Background data: the file index and Everything
// ---------------------------------------------------------------------------------------------

enum : UINT { WM_APP_FILES = WM_APP + 43 };
enum { TIMER_ALARM = 6, TIMER_FILES = 7 };

static void StartFileIndex() {
    if (!g_cfg.files || g_fileBuilding.exchange(true)) return;
    std::vector<std::wstring> roots = Files::DefaultRoots();
    for (auto& f : g_cfg.extraFolders) roots.push_back(f);
    std::thread([roots] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        auto* ix = new Files::Index;
        Files::Build(roots, *ix);
        if (!PostMessageW(g_hwnd, WM_APP_FILES, 0, (LPARAM)ix)) delete ix;
    }).detach();
}

// Each query gets its own reply id, so a slow reply to an older search is never shown as the
// answer to the current one.
static DWORD g_evSeq = 0, g_evAskedId = 0;
static void AskEverything(const std::wstring& search, bool newestFirst) {
    HWND ev = Files::EverythingWindow();
    if (!ev) return;
    g_evAsked = search;
    g_evSeq = (g_evSeq + 1) & 0xFFFF;
    g_evAskedId = Files::EV_REPLY_BASE | g_evSeq;
    Files::EverythingQuery(ev, g_hwnd, search, 300, newestFirst, g_evAskedId);
}

// ---------------------------------------------------------------------------------------------
// Actions: timers, reminders, notes, email
// ---------------------------------------------------------------------------------------------

struct Alarm {
    int id;
    ULONGLONG due;     // FILETIME ticks (UTC)
    ULONGLONG start;   // when it was set
    bool timer;        // timer or reminder
    std::wstring text;
};
static std::vector<Alarm> g_alarms;
static int g_alarmNext = 1;
static const ULONGLONG kTickSec = 10000000ULL;

static std::wstring AlarmPath() { return DataDir() + L"\\reminders.tsv"; }

static void SaveAlarms() {
    std::wstring w;
    for (auto& a : g_alarms)
        w += std::to_wstring(a.due) + L"\t" + std::to_wstring(a.start) + L"\t" + (a.timer ? L"t" : L"r") + L"\t" + a.text + L"\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &u[0], n, nullptr, nullptr);
    HANDLE f = CreateFileW(AlarmPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr;
    WriteFile(f, u.data(), (DWORD)u.size(), &wr, nullptr);
    CloseHandle(f);
}

static void Notify(const std::wstring& title, const std::wstring& text) {
    NOTIFYICONDATAW n = g_nid;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO;
    wcsncpy(n.szInfoTitle, title.c_str(), ARRAYSIZE(n.szInfoTitle) - 1);
    wcsncpy(n.szInfo, text.empty() ? L" " : text.c_str(), ARRAYSIZE(n.szInfo) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &n);
    MessageBeep(MB_ICONINFORMATION);
}

static std::wstring Span(ULONGLONG ticks) {
    ULONGLONG s = ticks / kTickSec;
    wchar_t b[48];
    if (s >= 3600) swprintf(b, 48, L"%llu:%02llu:%02llu", s / 3600, (s / 60) % 60, s % 60);
    else swprintf(b, 48, L"%llu:%02llu", s / 60, s % 60);
    return b;
}

static std::wstring SpanWords(ULONGLONG secs) {
    ULONGLONG h = secs / 3600, m = (secs / 60) % 60, s = secs % 60;
    std::wstring r;
    if (h) r += std::to_wstring(h) + (h == 1 ? L" hour" : L" hours");
    if (m) r += (r.empty() ? L"" : L" ") + std::to_wstring(m) + (m == 1 ? L" minute" : L" minutes");
    if (s && !h) r += (r.empty() ? L"" : L" ") + std::to_wstring(s) + (s == 1 ? L" second" : L" seconds");
    return r;
}

static std::wstring LocalClock(ULONGLONG utcTicks, bool withDay) {
    FILETIME ft = {(DWORD)utcTicks, (DWORD)(utcTicks >> 32)}, lft;
    FileTimeToLocalFileTime(&ft, &lft);
    SYSTEMTIME st, now;
    FileTimeToSystemTime(&lft, &st);
    GetLocalTime(&now);
    std::wstring s = When::FmtTime(st);
    if (withDay) {
        if (st.wDay == now.wDay && st.wMonth == now.wMonth && st.wYear == now.wYear) s += L" today";
        else s += L", " + When::FmtDate(st, L"ddd d MMM");
    }
    return s;
}

// Fires due alarms and sets the timer for the next one.
static void CheckAlarms() {
    KillTimer(g_hwnd, TIMER_ALARM);
    ULONGLONG now = Files::NowTicks();
    bool changed = false;
    for (size_t i = 0; i < g_alarms.size();) {
        Alarm& a = g_alarms[i];
        if (a.due <= now + kTickSec / 2) {
            bool late = now > a.due && now - a.due > 120 * kTickSec;  // due can be a moment ahead
            if (a.timer) Notify(a.text.empty() ? L"Timer done" : a.text, L"Your " + SpanWords((a.due - a.start) / kTickSec) + L" timer is done.");
            else Notify(late ? L"Missed reminder" : L"Reminder", a.text);
            g_alarms.erase(g_alarms.begin() + i);
            changed = true;
        } else {
            i++;
        }
    }
    if (changed) SaveAlarms();
    ULONGLONG next = ~0ULL;
    for (auto& a : g_alarms) next = std::min(next, a.due);
    if (next != ~0ULL) {
        ULONGLONG ms = (next - now) / 10000ULL;
        SetTimer(g_hwnd, TIMER_ALARM, (UINT)std::min<ULONGLONG>(std::max<ULONGLONG>(ms, 50), 3600000ULL), nullptr);
    }
}

static void LoadAlarms() {
    HANDLE f = CreateFileW(AlarmPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD size = GetFileSize(f, nullptr), rd = 0;
    std::string buf(size, '\0');
    ReadFile(f, &buf[0], size, &rd, nullptr);
    CloseHandle(f);
    std::wstring w = Net::Utf8ToWide(buf.substr(0, rd));
    size_t pos = 0;
    while (pos < w.size()) {
        size_t nl = w.find(L'\n', pos);
        std::wstring line = w.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        pos = nl == std::wstring::npos ? w.size() : nl + 1;
        std::vector<std::wstring> p;
        size_t s = 0;
        for (int k = 0; k < 3; k++) {
            size_t t = line.find(L'\t', s);
            if (t == std::wstring::npos) break;
            p.push_back(line.substr(s, t - s));
            s = t + 1;
        }
        if (p.size() < 3) continue;
        Alarm a;
        a.id = g_alarmNext++;
        a.due = wcstoull(p[0].c_str(), nullptr, 10);
        a.start = wcstoull(p[1].c_str(), nullptr, 10);
        a.timer = p[2] == L"t";
        a.text = line.substr(s);
        if (a.due) g_alarms.push_back(a);
    }
    CheckAlarms();  // missed ones fire now
}

static void AddAlarm(ULONGLONG due, bool timer, const std::wstring& text) {
    g_alarms.push_back({g_alarmNext++, due, Files::NowTicks(), timer, text});
    SaveAlarms();
    CheckAlarms();
}

// "5m", "5 min", "1h30m", "1h 30m", "90s", "an hour", "half an hour", "2 hours 15 minutes".
// Consumes duration words from the front of `w` starting at `i`; returns seconds (0 if none).
static ULONGLONG ParseDuration(const std::vector<std::wstring>& w, size_t& i) {
    ULONGLONG total = 0;
    size_t start = i;
    auto unitSecs = [](const std::wstring& u) -> ULONGLONG {
        if (u == L"s" || u == L"sec" || u == L"secs" || u == L"second" || u == L"seconds") return 1;
        if (u == L"m" || u == L"min" || u == L"mins" || u == L"minute" || u == L"minutes") return 60;
        if (u == L"h" || u == L"hr" || u == L"hrs" || u == L"hour" || u == L"hours") return 3600;
        return 0;
    };
    while (i < w.size()) {
        const std::wstring& t = w[i];
        if (t == L"and" && total) {
            i++;
            continue;
        }
        if (t == L"half" && i + 2 < w.size() && w[i + 1] == L"an" && w[i + 2] == L"hour") {
            total += 1800, i += 3;
            continue;
        }
        if ((t == L"a" || t == L"an") && i + 1 < w.size() && unitSecs(w[i + 1])) {
            total += unitSecs(w[i + 1]), i += 2;
            continue;
        }
        // "1h30m", "90s", "5m"
        size_t k = 0;
        ULONGLONG part = 0;
        bool any = false, ok = true;
        while (k < t.size()) {
            size_t d = k;
            while (k < t.size() && (iswdigit(t[k]) || t[k] == L'.')) k++;
            if (d == k) {
                ok = false;
                break;
            }
            double v = _wtof(t.substr(d, k - d).c_str());
            size_t u0 = k;
            while (k < t.size() && iswalpha(t[k])) k++;
            std::wstring unit = t.substr(u0, k - u0);
            if (unit.empty()) {  // number alone: the unit is the next word
                if (k == t.size() && i + 1 < w.size() && unitSecs(w[i + 1])) {
                    part += (ULONGLONG)(v * unitSecs(w[i + 1]));
                    any = true;
                    i++;
                } else ok = false;
                break;
            }
            if (!unitSecs(unit)) {
                ok = false;
                break;
            }
            part += (ULONGLONG)(v * unitSecs(unit));
            any = true;
        }
        if (!ok || !any) break;
        total += part;
        i++;
    }
    if (!total) i = start;
    return total;
}

static std::vector<std::wstring> Words(const std::wstring& s) {
    std::vector<std::wstring> w;
    std::wstring cur;
    for (wchar_t c : s) {
        if (c == L' ' || c == L'\t') {
            if (!cur.empty()) w.push_back(cur), cur.clear();
        } else cur += c;
    }
    if (!cur.empty()) w.push_back(cur);
    return w;
}

static std::wstring Join(const std::vector<std::wstring>& w, size_t from, size_t to) {
    std::wstring r;
    for (size_t k = from; k < to && k < w.size(); k++) r += (r.empty() ? L"" : L" ") + w[k];
    return r;
}

static Result ActionRow(const std::wstring& title, const std::wstring& sub, const std::wstring& cmd, wchar_t glyph) {
    Result r;
    r.kind = Kind::Action;
    r.title = title;
    r.subtitle = sub;
    r.target = cmd;
    r.copyText = title;
    r.glyph = glyph;
    r.key = L"act:" + title;
    return r;
}

static void ListAlarms(std::vector<Result>& out, bool timers, bool reminders) {
    ULONGLONG now = Files::NowTicks();
    for (auto& a : g_alarms) {
        if ((a.timer && !timers) || (!a.timer && !reminders)) continue;
        std::wstring title = a.timer ? (a.text.empty() ? L"Timer" : a.text) + L"  —  " + Span(a.due > now ? a.due - now : 0) + L" left"
                                     : a.text + L"  —  " + LocalClock(a.due, true);
        out.push_back(ActionRow(title, L"Enter cancels", L"cancel|" + std::to_wstring(a.id), a.timer ? 0xE916 : 0xEA8F));
    }
}

static void CollectActions(const std::wstring& raw, std::vector<Result>& out) {
    std::wstring s = Trim(raw);
    std::wstring low;
    for (wchar_t c : s) low += towlower(c);
    std::vector<std::wstring> w = Words(low), orig = Words(s);
    if (w.empty()) return;

    // Timers: "timer 5m tea", "5 min timer", "set a timer for 10 minutes"
    {
        size_t i = 0;
        bool named = false;
        if (w[0] == L"timer" || w[0] == L"countdown") i = 1, named = true;
        else if (w.size() > 3 && w[0] == L"set" && w[1] == L"a" && w[2] == L"timer") i = 3, named = true;
        if (named && i < w.size() && w[i] == L"for") i++;
        size_t d0 = i;
        ULONGLONG secs = ParseDuration(w, i);
        if (secs && !named && i < w.size() && w[i] == L"timer") named = true, i++;
        if (secs && named) {
            std::wstring label = Join(orig, i, orig.size());
            if (d0 > 0 && label.empty()) label = L"";
            out.push_back(ActionRow(L"Start a timer for " + SpanWords(secs), label.empty() ? L"Timer" : label,
                                    L"timer|" + std::to_wstring(secs) + L"|" + label, 0xE916));
        } else if (named && w.size() == 1) {
            ListAlarms(out, true, false);
            out.push_back(ActionRow(L"Start a timer…", L"Type a length, e.g. timer 10m tea", L"fill|timer ", 0xE916));
        }
        if (w.size() == 1 && w[0] == L"timers") ListAlarms(out, true, false);
    }

    // Reminders: "remind me to call mum in 20 min", "remind me at 5pm to stretch", "reminder pay rent tomorrow at 9am"
    if (w[0] == L"remind" || w[0] == L"reminder" || w[0] == L"reminders") {
        size_t i = 1;
        if (i < w.size() && w[i] == L"me") i++;
        if (w.size() == 1 && w[0] != L"remind") {
            ListAlarms(out, false, true);
            if (w[0] == L"reminder") out.push_back(ActionRow(L"Set a reminder…", L"e.g. remind me to call mum in 20 min", L"fill|remind me to ", 0xEA8F));
            return;
        }
        std::vector<std::wstring> rw(w.begin() + i, w.end()), ro(orig.begin() + std::min(i, orig.size()), orig.end());
        ULONGLONG due = 0;
        std::wstring when;
        bool tomorrow = false;
        // Drop "tomorrow" anywhere.
        for (size_t k = 0; k < rw.size(); k++)
            if (rw[k] == L"tomorrow") {
                tomorrow = true;
                rw.erase(rw.begin() + k), ro.erase(ro.begin() + k);
                break;
            }
        size_t cut0 = std::wstring::npos, cut1 = 0;
        for (size_t k = 0; k < rw.size() && !due; k++) {
            if (rw[k] == L"in") {
                size_t j = k + 1;
                ULONGLONG secs = ParseDuration(rw, j);
                if (secs) due = Files::NowTicks() + secs * kTickSec, when = L"in " + SpanWords(secs), cut0 = k, cut1 = j;
            } else if (rw[k] == L"at") {
                std::wstring rest = Join(rw, k + 1, rw.size());
                int h, m;
                std::wstring after = rest;
                if (When::ParseClock(after, h, m)) {
                    size_t used = Words(rest).size() - Words(after).size();
                    SYSTEMTIME lt;
                    GetLocalTime(&lt);
                    lt.wHour = (WORD)h, lt.wMinute = (WORD)m, lt.wSecond = lt.wMilliseconds = 0;
                    FILETIME lft, uft;
                    SystemTimeToFileTime(&lt, &lft);
                    LocalFileTimeToFileTime(&lft, &uft);
                    ULONGLONG t = ((ULONGLONG)uft.dwHighDateTime << 32) | uft.dwLowDateTime;
                    if (tomorrow || t <= Files::NowTicks()) t += 86400ULL * kTickSec;
                    due = t, cut0 = k, cut1 = k + 1 + used;
                }
            }
        }
        if (due && tomorrow && when.rfind(L"in ", 0) == 0) due += 86400ULL * kTickSec;
        if (due) {
            std::vector<std::wstring> msg;
            for (size_t k = 0; k < ro.size(); k++)
                if (k < cut0 || k >= cut1) msg.push_back(ro[k]);
            if (!msg.empty() && (msg[0] == L"to" || msg[0] == L"To")) msg.erase(msg.begin());
            std::wstring text = Join(msg, 0, msg.size());
            if (text.empty()) text = L"Reminder";
            out.push_back(ActionRow(L"Remind me: " + text, LocalClock(due, true) + (when.empty() ? L"" : L"  ·  " + when),
                                    L"remind|" + std::to_wstring(due) + L"|" + text, 0xEA8F));
        } else {
            out.push_back(ActionRow(L"Remind me…", L"Add \"in 20 min\" or \"at 5pm\"", L"", 0xEA8F));
        }
        return;
    }

    // The app's own settings: "dash settings", "preferences"
    if (low.rfind(L"saerch", 0) == 0 || low.rfind(L"launcher", 0) == 0 || low == L"preferences" || low == L"prefs")
        out.push_back(ActionRow(L"Saerch Settings", L"Shortcut, theme, search and folders", L"prefs", 0xE713));

    // Notes: "note buy milk", "notes"
    if (w[0] == L"note" || w[0] == L"notes" || w[0] == L"jot") {
        std::wstring text = Trim(s.substr(std::min(s.size(), w[0].size())));
        if (!text.empty() && w[0] != L"notes") out.push_back(ActionRow(L"Add note: " + text, L"Saved to notes.md", L"note|" + text, 0xE70B));
        out.push_back(ActionRow(L"Open notes", L"notes.md", L"notes", 0xE70B));
        return;
    }

    // Email: "email", "mail anna@x.com lunch friday", "new email"
    if (w[0] == L"email" || w[0] == L"mail" || w[0] == L"compose" || (w.size() > 1 && w[0] == L"new" && (w[1] == L"email" || w[1] == L"mail"))) {
        size_t i = w[0] == L"new" ? 2 : 1;
        if (i < w.size() && w[i] == L"to") i++;
        std::wstring to, subject;
        for (size_t k = i; k < orig.size(); k++) {
            if (to.empty() && orig[k].find(L'@') != std::wstring::npos) to = orig[k];
            else if (!(subject.empty() && (w[k] == L"about" || w[k] == L"re" || w[k] == L"subject"))) subject += (subject.empty() ? L"" : L" ") + orig[k];
        }
        std::wstring url = L"mailto:" + to + (subject.empty() ? L"" : L"?subject=" + UrlEncode(subject));
        for (size_t at; (at = url.find(L'+')) != std::wstring::npos;) url.replace(at, 1, L"%20");
        out.push_back(ActionRow(to.empty() ? L"New email" : L"New email to " + to, subject.empty() ? L"Opens your mail app" : L"Subject: " + subject,
                                L"open|" + url, 0xE715));
    }
}

// Runs an action row's command. Returns true when the bar should close.
static bool DoActionCommand(const std::wstring& cmd) {
    auto field = [&](int n) {
        size_t s = 0;
        for (int k = 0; k < n; k++) {
            s = cmd.find(L'|', s);
            if (s == std::wstring::npos) return std::wstring();
            s++;
        }
        size_t e = cmd.find(L'|', s);
        return cmd.substr(s, e == std::wstring::npos ? std::wstring::npos : e - s);
    };
    std::wstring verb = field(0);
    if (verb == L"fill") {
        g_text = cmd.substr(5);
        g_caret = g_anchor = (int)g_text.size();
        Refresh();
        return false;
    }
    if (verb == L"timer") {
        ULONGLONG secs = wcstoull(field(1).c_str(), nullptr, 10);
        std::wstring label = cmd.substr(cmd.find(L'|', 6) + 1);
        AddAlarm(Files::NowTicks() + secs * kTickSec, true, label);
        Notify(L"Timer started", SpanWords(secs) + (label.empty() ? L"" : L" · " + label));
        return true;
    }
    if (verb == L"remind") {
        ULONGLONG due = wcstoull(field(1).c_str(), nullptr, 10);
        std::wstring text = cmd.substr(cmd.find(L'|', 7) + 1);
        AddAlarm(due, false, text);
        Notify(L"Reminder set", text + L" · " + LocalClock(due, true));
        return true;
    }
    if (verb == L"cancel") {
        int id = _wtoi(field(1).c_str());
        g_alarms.erase(std::remove_if(g_alarms.begin(), g_alarms.end(), [id](const Alarm& a) { return a.id == id; }), g_alarms.end());
        SaveAlarms();
        CheckAlarms();
        Toast(L"Cancelled");
        RefreshKeep();
        return false;
    }
    if (verb == L"note" || verb == L"notes") {
        std::wstring path = DataDir() + L"\\notes.md";
        if (verb == L"note") {
            SYSTEMTIME st;
            GetLocalTime(&st);
            std::wstring line = L"- " + When::FmtDate(st, L"yyyy-MM-dd") + L" " + When::FmtTime(st) + L"  " + cmd.substr(5) + L"\r\n";
            bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
            if (fresh) line = L"# Notes\r\n\r\n" + line;
            int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), nullptr, 0, nullptr, nullptr);
            std::string u(n, '\0');
            WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), &u[0], n, nullptr, nullptr);
            HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD wr;
                WriteFile(f, u.data(), (DWORD)u.size(), &wr, nullptr);
                CloseHandle(f);
            }
            Toast(L"Note saved");
            g_text.clear();
            g_caret = g_anchor = 0;
            Refresh();
            return false;
        }
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD wr;
                WriteFile(f, "# Notes\r\n\r\n", 11, &wr, nullptr);
                CloseHandle(f);
            }
        }
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    if (verb == L"open") {
        ShellExecuteW(nullptr, L"open", cmd.substr(5).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    if (verb == L"prefs") {
        OpenSettings();
        return true;
    }
    return false;
}

// An empty bar with a category selected lists that category (Ctrl+2/3/4).
// Clipboard history rows, newest first; `query` keeps only entries containing every word.
static void CollectClips(const std::wstring& query) {
    if (!ClipOn()) return;
    std::vector<std::wstring> words = SplitSpaces(Fold(Trim(query)));
    long long now = Clip::NowSec();
    for (auto& e : g_clip.Items()) {
        if (!words.empty()) {
            if (e.folded.empty()) e.folded = Fold(e.text);
            bool all = true;
            for (auto& w : words)
                if (e.folded.find(w) == std::wstring::npos) all = false;
            if (!all) continue;
        }
        Result r;
        r.kind = Kind::Clip;
        r.glyph = 0xE77F;
        r.title = Clip::OneLine(e.text);
        r.subtitle = Clip::Ago(e.at, now);
        size_t lines = std::count(e.text.begin(), e.text.end(), L'\n');
        if (lines) r.subtitle += L"  ·  " + std::to_wstring(lines + 1) + L" lines";
        r.target = e.text;
        r.copyText = e.text;
        if (!words.empty()) {  // highlight the first match of each word in the visible line
            std::wstring low = Fold(r.title);
            if (low.size() == r.title.size())
                for (auto& w : words) {
                    size_t at = low.find(w);
                    for (size_t k = 0; at != std::wstring::npos && k < w.size(); k++) r.hl.push_back((int)(at + k));
                }
        }
        g_results.push_back(std::move(r));
    }
}

static void CollectBrowse() {
    if (g_category == 4) {
        CollectClips(L"");
    } else if (g_category == 1) {
        std::vector<int> idx(g_apps.size());
        for (int i = 0; i < (int)idx.size(); i++) idx[i] = i;
        std::sort(idx.begin(), idx.end(), [](int a, int b) { return _wcsicmp(g_apps[a].name.c_str(), g_apps[b].name.c_str()) < 0; });
        for (int i : idx) {
            const AppEntry& a = g_apps[i];
            if (a.group != L"Applications") continue;
            Result r;
            r.kind = Kind::App;
            r.app = i;
            r.title = a.name;
            r.subtitle = a.kindLabel;
            r.group = a.group;
            r.detail = a.target;
            r.target = a.parsing;
            r.copyText = a.target.empty() ? a.name : a.target;
            r.key = a.key;
            g_results.push_back(std::move(r));
        }
    } else if (g_category == 2) {
        Files::Filter f;
        f.any = true;
        f.kind = L"file";
        CollectFiles(f, L"", g_results);  // newest files first
    } else if (g_category == 3) {
        CollectActions(L"timer", g_results);
        CollectActions(L"reminder", g_results);
        CollectActions(L"notes", g_results);
        CollectActions(L"email", g_results);
        for (auto& p : g_pages)
            if (p.command) {
                Result r;
                r.kind = Kind::Command;
                r.title = p.def->title;
                r.target = p.def->uri;
                r.glyph = CommandGlyph(p.def->uri);
                r.destructive = IsDestructive(p.def->uri);
                r.subtitle = L"Command";
                r.key = std::wstring(L"cmd:") + p.def->uri;
                g_results.push_back(std::move(r));
            }
    }
}

// ---------------------------------------------------------------------------------------------
// Quick Look (via the QuickLook app) and dragging results out
// ---------------------------------------------------------------------------------------------

// The file a result stands for, if any (Store apps have none).
static std::wstring ResultPath(const Result& r) {
    if (r.kind == Kind::File) return r.target;
    if (r.kind == Kind::App && r.app >= 0 && r.app < (int)g_apps.size()) return g_apps[r.app].target;
    return L"";
}

// QuickLook (github.com/QL-Win/QuickLook) listens on a named pipe; "Toggle|path" previews a file.
static bool QuickLook(const std::wstring& path) {
    HANDLE tok = nullptr;
    std::wstring sid;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        BYTE buf[256];
        DWORD len = 0;
        if (GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &len)) {
            LPWSTR s = nullptr;
            typedef BOOL(WINAPI * ConvertSid_t)(PSID, LPWSTR*);
            auto conv = (ConvertSid_t)GetProcAddress(GetModuleHandleW(L"advapi32.dll"), "ConvertSidToStringSidW");
            if (conv && conv(((TOKEN_USER*)buf)->User.Sid, &s)) {
                sid = s;
                LocalFree(s);
            }
        }
        CloseHandle(tok);
    }
    if (sid.empty()) return false;
    std::wstring pipe = L"\\\\.\\pipe\\QuickLook.App.Pipe." + sid;
    HANDLE h = CreateFileW(pipe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::wstring msg = L"QuickLook.App.PipeMessages.Toggle|" + path + L"\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, msg.c_str(), (int)msg.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, msg.c_str(), (int)msg.size(), &u[0], n, nullptr, nullptr);
    DWORD wr = 0;
    BOOL ok = WriteFile(h, u.data(), (DWORD)u.size(), &wr, nullptr);
    CloseHandle(h);
    return ok;
}

static void PreviewSelected() {
    if (g_results.empty()) return;
    std::wstring p = ResultPath(g_results[g_sel]);
    if (p.empty()) {
        Toast(L"Nothing to preview");
        return;
    }
    if (QuickLook(p)) HideLauncher();
    else if (!g_pvOpen) PvOpen();  // no QuickLook app: use the built-in split preview
    else PvClose();
}

// Drags a result's file out of the bar (into Explorer, a chat, an editor...).
static bool g_dragArmed = false, g_dragged = false;
static POINT g_dragFrom = {};
static int g_dragRow = -1;

static void StartDrag(int row) {
    if (row < 0 || row >= (int)g_results.size()) return;
    const Result& r = g_results[row];
    std::wstring parse = ResultPath(r);
    if (parse.empty() && r.kind == Kind::App) parse = L"shell:AppsFolder\\" + r.target;  // Store app: drops a shortcut
    if (parse.empty()) return;
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&item)))) return;
    IDataObject* data = nullptr;
    if (SUCCEEDED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) {
        DWORD effect = 0;
        g_dragged = true;
        HRESULT hr = SHDoDragDrop(g_hwnd, data, nullptr, DROPEFFECT_COPY | DROPEFFECT_LINK, &effect);
        data->Release();
        if (hr == DRAGDROP_S_DROP) HideLauncher();
    }
    item->Release();
}

// ---------------------------------------------------------------------------------------------
// Preview (→ on a file): the panel widens into a split view, like Spotlight. Results stay on the
// left; the right part shows the file. PDF pages (Windows.Data.Pdf) and thumbnails are drawn by
// the bar itself; Office, text, HTML and media use Windows' preview handlers, which need a real
// window, so they run in a borderless card placed exactly over the preview area.
// ---------------------------------------------------------------------------------------------

enum : UINT { WM_APP_PVIMAGE = WM_APP + 44 };
static const float kPvHead = 62.f;
static HWND g_pvHost = nullptr;
static std::wstring g_pvPath, g_pvTitle, g_pvMeta, g_pvStatus;
static IPreviewHandler* g_pvHandler = nullptr;
static std::atomic<int> g_pvGen{0};
static POINT g_barHome = {};
static float g_pvScroll = 0;
static int g_pvPageCount = 0;
static std::wstring g_pvDeferred;  // a previewer to start when the panel stops moving
struct PvImage {
    int gen = 0, index = 0, count = 0, w = 0, h = 0;
    bool failed = false;
    std::vector<BYTE> bgra;  // premultiplied
};
static std::vector<ID2D1Bitmap1*> g_pvBmps;
static std::vector<D2D1_SIZE_F> g_pvSizes;  // in DIPs

// The preview half, in shape coordinates.
static D2D1_RECT_F PvArea() { return D2D1::RectF(ListW(), kInputH + 1, ShapeW(), ShapeH()); }
static D2D1_RECT_F PvContent() {
    D2D1_RECT_F a = PvArea();
    return D2D1::RectF(a.left + 16, a.top + kPvHead, a.right - 18, a.bottom - 16);
}
static RECT PvContentScreen() {
    D2D1_RECT_F c = PvContent();
    float s = g_scale;
    return {g_tgtPos.x + (LONG)std::lround((kMargin + c.left) * s), g_tgtPos.y + (LONG)std::lround((kMargin + c.top) * s),
            g_tgtPos.x + (LONG)std::lround((kMargin + c.right) * s), g_tgtPos.y + (LONG)std::lround((kMargin + c.bottom) * s)};
}
static bool InList(int xPx) { return !g_pvOpen || xPx / g_scale - kMargin < ListW(); }

static void PvReleaseBitmaps() {
    for (auto* b : g_pvBmps) SafeRelease(b);
    g_pvBmps.clear();
    g_pvSizes.clear();
}

// Office won't preview files marked as downloaded from the internet (Protected View). The user
// chose to allow it: those files are previewed from a temporary copy without the mark, which is
// deleted when the preview moves on. The original file is never changed.
static std::wstring g_pvTemp;
static std::wstring PvTempDir() {
    wchar_t td[MAX_PATH];
    GetTempPathW(MAX_PATH, td);
    return std::wstring(td) + L"saerch_pv";
}
static void PvDeleteTemp() {
    if (g_pvTemp.empty()) return;
    DeleteFileW(g_pvTemp.c_str());
    g_pvTemp.clear();
}
static std::wstring PvUnmarkedCopy(const std::wstring& path) {
    if (GetFileAttributesW((path + L":Zone.Identifier").c_str()) == INVALID_FILE_ATTRIBUTES) return path;
    std::wstring dir = PvTempDir();
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring dst = dir + L"\\" + path.substr(path.find_last_of(L'\\') + 1);
    // A plain byte copy: CopyFile would carry the Zone.Identifier stream along.
    HANDLE in = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE out = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    bool ok = in != INVALID_HANDLE_VALUE && out != INVALID_HANDLE_VALUE;
    if (ok) {
        static char buf[1 << 16];
        DWORD r = 0, w = 0;
        while (ReadFile(in, buf, sizeof(buf), &r, nullptr) && r)
            if (!WriteFile(out, buf, r, &w, nullptr)) {
                ok = false;
                break;
            }
    }
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (!ok) {
        DeleteFileW(dst.c_str());
        return path;
    }
    g_pvTemp = dst;
    return dst;
}

static void PvUnloadHandler() {
    if (g_pvHandler) {
        g_pvHandler->Unload();
        g_pvHandler->Release();
        g_pvHandler = nullptr;
    }
    PvDeleteTemp();
    if (g_pvHost) ShowWindow(g_pvHost, SW_HIDE);
}

static std::wstring PvMetaFor(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return L"";
    bool dir = fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
    Files::KindInfo k = Files::KindOf(name, dir, false);
    std::wstring s = k.label ? k.label : L"File";
    if (!dir) {
        wchar_t sz[32];
        StrFormatByteSizeW(((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow, sz, 32);
        s += std::wstring(L"  ·  ") + sz;
    }
    FILETIME lft;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&fa.ftLastWriteTime, &lft);
    FileTimeToSystemTime(&lft, &st);
    s += L"  ·  Modified " + When::FmtDate(st, L"d MMM yyyy");
    return s;
}

static LRESULT CALLBACK PvHostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;  // the bar keeps the keyboard
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH b = CreateSolidBrush(g_dark ? RGB(32, 32, 32) : RGB(250, 250, 250));
            FillRect((HDC)wp, &rc, b);
            DeleteObject(b);
            return 1;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Keeps the handler card exactly over the preview area.
static void PvPositionHost() {
    if (!g_pvHost || !g_pvHandler) return;
    RECT r = PvContentScreen();
    SetWindowPos(g_pvHost, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT cr = {0, 0, r.right - r.left, r.bottom - r.top};
    g_pvHandler->SetRect(&cr);
}

// Starts a shell preview handler for the file, if one exists. Text-like files without one use the
// Windows TXT previewer (Markdown, JSON, logs...).
static bool PvTryHandler(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    if (!ext || !*ext) return false;
    wchar_t clsidStr[64] = {};
    DWORD n = 64;
    CLSID clsid;
    bool have = SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR, ASSOCSTR_SHELLEXTENSION, ext,
                                            L"{8895b1c6-b41f-4c1c-a562-0d564250836f}", clsidStr, &n)) &&
                SUCCEEDED(CLSIDFromString(clsidStr, &clsid));
    if (!have) {
        std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
        std::wstring kind = Files::KindOf(name, false, false).filter;
        if (kind == L"text" || kind == L"code")
            have = SUCCEEDED(CLSIDFromString(L"{1531d583-8375-4d3f-b5fb-d23bbd169f22}", &clsid));
    }
    if (!have) return false;
    // Office previewers refuse downloaded (marked) files; give them an unmarked temporary copy.
    std::wstring extLow = Fold(ext);
    bool office = extLow.rfind(L".doc", 0) == 0 || extLow.rfind(L".xls", 0) == 0 || extLow.rfind(L".ppt", 0) == 0 ||
                  extLow == L".rtf" || extLow == L".vsdx";
    const std::wstring usePath = office ? PvUnmarkedCopy(path) : path;
    IPreviewHandler* ph = nullptr;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&ph))) &&
        FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ph))))
        return false;
    bool init = false;
    IInitializeWithFile* wf = nullptr;
    if (SUCCEEDED(ph->QueryInterface(IID_PPV_ARGS(&wf)))) {
        init = SUCCEEDED(wf->Initialize(usePath.c_str(), STGM_READ));
        wf->Release();
    }
    if (!init) {
        IInitializeWithItem* wi = nullptr;
        IShellItem* si = nullptr;
        if (SUCCEEDED(ph->QueryInterface(IID_PPV_ARGS(&wi))) &&
            SUCCEEDED(SHCreateItemFromParsingName(usePath.c_str(), nullptr, IID_PPV_ARGS(&si))))
            init = SUCCEEDED(wi->Initialize(si, STGM_READ));
        if (si) si->Release();
        if (wi) wi->Release();
    }
    if (!init) {
        IInitializeWithStream* ws = nullptr;
        IStream* st = nullptr;
        if (SUCCEEDED(ph->QueryInterface(IID_PPV_ARGS(&ws))) &&
            SUCCEEDED(SHCreateStreamOnFileEx(usePath.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr, &st)))
            init = SUCCEEDED(ws->Initialize(st, STGM_READ));
        if (st) st->Release();
        if (ws) ws->Release();
    }
    if (!init) {
        ph->Release();
        PvDeleteTemp();
        return false;
    }
    if (!g_pvHost) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = PvHostProc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"SaerchPreviewHost";
        RegisterClassExW(&wc);
        g_pvHost = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP | WS_CLIPCHILDREN,
                                   0, 0, 10, 10, g_hwnd, nullptr, g_hinst, nullptr);
        int corner = 3;  // DWMWCP_ROUNDSMALL: a card inside the panel
        DwmSetWindowAttribute(g_pvHost, DWMWA_WINDOW_CORNER_PREFERENCE_, &corner, sizeof(corner));
        COLORREF none = 0xFFFFFFFE;
        DwmSetWindowAttribute(g_pvHost, 34 /*DWMWA_BORDER_COLOR*/, &none, sizeof(none));
    }
    IPreviewHandlerVisuals* vis = nullptr;  // match the theme where the handler allows it
    if (SUCCEEDED(ph->QueryInterface(IID_PPV_ARGS(&vis)))) {
        vis->SetBackgroundColor(g_dark ? RGB(32, 32, 32) : RGB(250, 250, 250));
        vis->SetTextColor(g_dark ? RGB(240, 240, 240) : RGB(20, 20, 20));
        vis->Release();
    }
    RECT r = PvContentScreen();
    SetWindowPos(g_pvHost, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(g_pvHost, SW_SHOWNOACTIVATE);
    RECT cr = {0, 0, r.right - r.left, r.bottom - r.top};
    if (FAILED(ph->SetWindow(g_pvHost, &cr)) || FAILED(ph->DoPreview())) {
        ph->Unload();
        ph->Release();
        PvDeleteTemp();
        ShowWindow(g_pvHost, SW_HIDE);
        return false;
    }
    g_pvHandler = ph;
    SetForegroundWindow(g_hwnd);  // some handlers take the focus; typing belongs to the bar
    SetFocus(g_hwnd);
    return true;
}

static void PvThumbnail(const std::wstring& path, int gen, int px) {
    std::thread([path, gen, px] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto* img = new PvImage;
        img->gen = gen;
        IShellItemImageFactory* f = nullptr;
        HBITMAP hb = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->GetImage(SIZE{px, px}, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hb)) && hb) {
            BITMAP bm = {};
            GetObjectW(hb, sizeof(bm), &bm);
            img->w = bm.bmWidth, img->h = std::abs(bm.bmHeight);
            BITMAPINFO bi = {};
            bi.bmiHeader = {sizeof(bi.bmiHeader), img->w, -img->h, 1, 32, BI_RGB};
            img->bgra.resize((size_t)img->w * img->h * 4);
            HDC dc = GetDC(nullptr);
            GetDIBits(dc, hb, 0, img->h, img->bgra.data(), &bi, DIB_RGB_COLORS);
            ReleaseDC(nullptr, dc);
            bool anyAlpha = false, straight = false;
            for (size_t i = 0; i < img->bgra.size(); i += 4) {
                BYTE a = img->bgra[i + 3];
                anyAlpha |= a != 0;
                straight |= img->bgra[i] > a || img->bgra[i + 1] > a || img->bgra[i + 2] > a;
            }
            for (size_t i = 0; i < img->bgra.size(); i += 4) {
                if (!anyAlpha) img->bgra[i + 3] = 255;
                else if (straight)
                    for (int c = 0; c < 3; c++) img->bgra[i + c] = (BYTE)(img->bgra[i + c] * img->bgra[i + 3] / 255);
            }
            DeleteObject(hb);
        } else {
            img->failed = true;
        }
        if (f) f->Release();
        CoUninitialize();
        if (!PostMessageW(g_hwnd, WM_APP_PVIMAGE, 0, (LPARAM)img)) delete img;
    }).detach();
}

static void PvLoad(const std::wstring& path) {
    if (path == g_pvPath && (g_pvHandler || !g_pvBmps.empty())) return;
    PvUnloadHandler();
    PvReleaseBitmaps();
    int gen = ++g_pvGen;
    g_pvScroll = 0;
    g_pvPageCount = 0;
    g_pvPath = path;
    g_pvTitle = path.empty() ? L"" : path.substr(path.find_last_of(L'\\') + 1);
    g_pvMeta = path.empty() ? L"" : PvMetaFor(path);
    g_pvStatus = path.empty() ? L"No preview for this result" : L"";
    Invalidate();
    if (path.empty()) return;
    D2D1_RECT_F c = PvContent();
    int widthPx = std::max(64, (int)std::lround((c.right - c.left) * g_scale));
    std::wstring ext = Fold(PathFindExtensionW(path.c_str()));
    if (ext == L".pdf") {
        g_pvStatus = L"Opening PDF…";
        std::thread([path, gen, widthPx] {
            RoInitialize(RO_INIT_MULTITHREADED);
            auto cancelled = [gen] { return g_pvGen != gen; };
            bool ok = Pdf::Render(path, 30, widthPx, cancelled, [gen](Pdf::Page&& p) {
                auto* img = new PvImage;
                img->gen = gen, img->index = p.index, img->count = p.count, img->w = p.w, img->h = p.h;
                img->bgra = std::move(p.bgra);
                if (!PostMessageW(g_hwnd, WM_APP_PVIMAGE, 0, (LPARAM)img)) delete img;
            });
            if (!ok) {
                auto* img = new PvImage;
                img->gen = gen;
                img->failed = true;
                if (!PostMessageW(g_hwnd, WM_APP_PVIMAGE, 1, (LPARAM)img)) delete img;
            }
            RoUninitialize();
        }).detach();
        return;
    }
    DWORD attr = GetFileAttributesW(path.c_str());
    if (g_geoAnim && attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        // A previewer is a real window; start it once the panel has finished widening.
        g_pvDeferred = path;
        g_pvStatus = L"Loading preview…";
        return;
    }
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY) && PvTryHandler(path)) return;
    // Office refuses to preview files marked as downloaded from the internet (Protected View).
    if (GetFileAttributesW((path + L":Zone.Identifier").c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wstring ext2 = Fold(PathFindExtensionW(path.c_str()));
        if (ext2.rfind(L".doc", 0) == 0 || ext2.rfind(L".xls", 0) == 0 || ext2.rfind(L".ppt", 0) == 0) {
            g_pvStatus = L"Office couldn't preview this downloaded file";
            return;
        }
    }
    g_pvStatus = L"Loading preview…";
    PvThumbnail(path, gen, std::min(widthPx, 512));
}

// A rendered page or thumbnail arrived from a worker thread.
static void PvOnImage(PvImage* img, bool pdfFailed) {
    if (img->gen == g_pvGen && g_pvOpen) {
        if (img->failed) {
            g_pvStatus = pdfFailed ? L"This PDF can't be previewed" : L"No preview available";
        } else if (EnsureTarget()) {
            D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            ID2D1Bitmap1* b = nullptr;
            if (SUCCEEDED(g_rt->CreateBitmap(D2D1::SizeU(img->w, img->h), img->bgra.data(), img->w * 4, &bp, &b))) {
                g_pvBmps.push_back(b);
                g_pvSizes.push_back(D2D1::SizeF(img->w / g_scale, img->h / g_scale));
                g_pvPageCount = img->count;
                g_pvStatus.clear();
            }
        }
        Invalidate();
    }
    delete img;
}

static float PvContentHeight() {
    D2D1_RECT_F c = PvContent();
    float w = c.right - c.left, h = 0;
    for (auto& s : g_pvSizes) h += std::min(s.height, s.height * w / std::max(1.f, s.width)) + 12;
    return h;
}

static void PvScrollBy(float dy) {
    if (!g_pvOpen || g_pvHandler) return;
    D2D1_RECT_F c = PvContent();
    g_pvScroll = std::clamp(g_pvScroll + dy, 0.f, std::max(0.f, PvContentHeight() - (c.bottom - c.top)));
    Invalidate();
}

// Draws the preview half inside the panel (called from Render, in shape coordinates).
static void DrawPreview() {
    D2D1_RECT_F a = PvArea(), c = PvContent();
    Fill(D2D1::RectF(a.left, a.top + 12, a.left + 1, a.bottom - 12), g_pal.divider);  // the split
    Text(g_pvTitle, g_fmtCardTitle, D2D1::RectF(a.left + 18, a.top + 10, a.right - 18, a.top + 36), g_pal.text);
    std::wstring meta = g_pvMeta;
    if (g_pvPageCount > 1) meta += L"  ·  " + std::to_wstring(g_pvPageCount) + L" pages";
    Text(meta, g_fmtSub, D2D1::RectF(a.left + 18, a.top + 36, a.right - 18, a.top + 54), g_pal.sub);
    if (g_pvHandler) {  // the handler card covers this; give it a soft frame
        Fill(D2D1::RectF(c.left - 1, c.top - 1, c.right + 1, c.bottom + 1), g_pal.field, 6);
        return;
    }
    g_rt->PushAxisAlignedClip(c, D2D1_ANTIALIAS_MODE_ALIASED);
    float y = c.top - g_pvScroll, cw = c.right - c.left;
    for (size_t i = 0; i < g_pvBmps.size(); i++) {
        D2D1_SIZE_F s = g_pvSizes[i];
        float w = std::min(s.width, cw), h = s.height * w / std::max(1.f, s.width);
        float x = c.left + (cw - w) / 2;
        if (y + h > c.top && y < c.bottom) {
            D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
            if (g_pvPageCount) Fill(D2D1::RectF(r.left - 1, r.top - 1, r.right + 1, r.bottom + 1), D2D1::ColorF(0, 0, 0, 0.25f), 3);
            g_rt->DrawBitmap(g_pvBmps[i], &r, 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        }
        y += h + 12;
    }
    g_rt->PopAxisAlignedClip();
    if (g_pvBmps.empty() && !g_pvStatus.empty()) {
        float w = TextWidth(g_pvStatus, g_fmtSub);
        float cx = (c.left + c.right) / 2, cy = (c.top + c.bottom) / 2;
        Text(g_pvStatus, g_fmtSub, D2D1::RectF(cx - w / 2, cy - 10, cx + w / 2 + 2, cy + 10), g_pal.sub);
    }
    if (PvContentHeight() > c.bottom - c.top) {  // scroll indicator
        float total = PvContentHeight(), vh = c.bottom - c.top;
        float th = std::max(30.f, vh * vh / total), ty = c.top + (vh - th) * (g_pvScroll / (total - vh));
        Fill(D2D1::RectF(a.right - 9, ty, a.right - 6, ty + th), g_pal.faint, 1.5f);
    }
}

// Widens the panel (keeping the pair centred) and shows the selected file.
static void PvOpen() {
    if (g_results.empty() || g_pvOpen) return;
    g_barHome = g_tgtPos;
    g_pvOpen = true;
    g_pvPath.clear();
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    int sw = (int)std::lround(ShapeW() * g_scale), m = (int)std::lround(kMargin * g_scale);
    g_tgtPos.x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - sw) / 2 - m;  // keep the wider panel centred
    ResizeToFit();  // glides open
    PvLoad(ResultPath(g_results[g_sel]));
    Invalidate();
}

static void PvClose() {
    if (!g_pvOpen) return;
    g_pvGen++;
    KillTimer(g_hwnd, TIMER_PREVIEW);
    PvUnloadHandler();
    PvReleaseBitmaps();
    g_pvPath.clear();
    g_pvDeferred.clear();
    g_pvOpen = false;
    g_tgtPos = g_barHome;
    ResizeToFit();  // glides back
    Invalidate();
}

// The panel stopped moving: put the previewer card in place, or start the one that was waiting.
static void PvGeometrySettled() {
    if (!g_pvOpen) return;
    PvPositionHost();
    if (!g_pvDeferred.empty()) {
        std::wstring p = g_pvDeferred;
        g_pvDeferred.clear();
        if (p == g_pvPath) {
            g_pvPath.clear();
            PvLoad(p);
        }
    }
}

// Selection or results changed: follow them shortly, so arrowing through a list stays quick.
static void PvSchedule() {
    if (g_pvOpen) SetTimer(g_hwnd, TIMER_PREVIEW, 110, nullptr);
}
static void PvFollowSelection() {
    if (!g_pvOpen) return;
    PvLoad(g_results.empty() ? L"" : ResultPath(g_results[g_sel]));
}

// ---------------------------------------------------------------------------------------------
// Settings window: a normal window with real Mica (drawn by DWM, like Windows Settings) and
// custom-drawn Windows 11 style cards. Every change is written to settings.ini at once.
// ---------------------------------------------------------------------------------------------

static HWND g_setHwnd = nullptr;
// Drawn with the bar's Direct2D device into its own DirectComposition swap chain, so DWM's Mica
// shows through the transparent parts (a plain HWND render target shows only white with Mica).
static ID2D1RenderTarget* g_setRt = nullptr;         // = g_rt while painting
static ID2D1SolidColorBrush* g_setBrush = nullptr;  // = g_brush while painting
static IDXGISwapChain1* g_setSwap = nullptr;
static IDCompositionTarget* g_setTarget = nullptr;
static IDCompositionVisual* g_setVisual = nullptr;
static ID2D1Bitmap1* g_setBuf = nullptr;
static UINT g_setW = 0, g_setH = 0;

static void SetReleaseSurface() {
    SafeRelease(g_setBuf);
    SafeRelease(g_setVisual);
    SafeRelease(g_setTarget);
    SafeRelease(g_setSwap);
    g_setW = g_setH = 0;
}

static bool SetEnsureSurface() {
    if (!EnsureTarget()) return false;
    RECT rc;
    GetClientRect(g_setHwnd, &rc);
    UINT w = std::max<UINT>(8, rc.right), h = std::max<UINT>(8, rc.bottom);
    if (!g_setSwap) {
        IDXGIDevice* dx = nullptr;
        IDXGIAdapter* ad = nullptr;
        IDXGIFactory2* fac = nullptr;
        bool ok = SUCCEEDED(g_d3d->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)) &&
                  SUCCEEDED(ad->GetParent(IID_PPV_ARGS(&fac)));
        if (ok) {
            DXGI_SWAP_CHAIN_DESC1 d = {};
            d.Width = w, d.Height = h, d.Format = DXGI_FORMAT_B8G8R8A8_UNORM, d.SampleDesc.Count = 1;
            d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, d.BufferCount = 2;
            d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            ok = SUCCEEDED(fac->CreateSwapChainForComposition(g_d3d, &d, nullptr, &g_setSwap)) &&
                 SUCCEEDED(g_dcomp->CreateTargetForHwnd(g_setHwnd, FALSE, &g_setTarget)) &&
                 SUCCEEDED(g_dcomp->CreateVisual(&g_setVisual)) && SUCCEEDED(g_setVisual->SetContent(g_setSwap)) &&
                 SUCCEEDED(g_setTarget->SetRoot(g_setVisual)) && SUCCEEDED(g_dcomp->Commit());
        }
        if (fac) fac->Release();
        if (ad) ad->Release();
        if (dx) dx->Release();
        if (!ok) {
            SetReleaseSurface();
            return false;
        }
        g_setW = w, g_setH = h;
    } else if (w != g_setW || h != g_setH) {
        SafeRelease(g_setBuf);
        if (FAILED(g_setSwap->ResizeBuffers(2, w, h, DXGI_FORMAT_UNKNOWN, 0))) return false;
        g_setW = w, g_setH = h;
    }
    if (!g_setBuf) {
        IDXGISurface* s = nullptr;
        if (FAILED(g_setSwap->GetBuffer(0, IID_PPV_ARGS(&s)))) return false;
        float dpi = (float)GetDpiForWindow(g_setHwnd);
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
        HRESULT hr = g_rt->CreateBitmapFromDxgiSurface(s, &bp, &g_setBuf);
        s->Release();
        if (FAILED(hr)) return false;
    }
    return true;
}
static IDWriteTextFormat *g_sfTitle = nullptr, *g_sfHead = nullptr, *g_sfLabel = nullptr, *g_sfSub = nullptr,
                         *g_sfCenter = nullptr, *g_sfIcon = nullptr, *g_sfNav = nullptr, *g_sfBig = nullptr,
                         *g_sfWrap = nullptr;
static bool g_setRecording = false;  // capturing a new shortcut
static std::wstring g_setNote;       // one-line message under the shortcut ("In use by another app")
static float g_setScroll = 0, g_setMaxScroll = 0;
static int g_setPage = 0;            // 0 General, 1 Appearance, 2 Search, 3 Files, 4 About
static D2D1_POINT_2F g_setMouse = {-1, -1};  // in DIPs, client coordinates
static int g_setHot = -1;            // index into g_setHits under the mouse
static bool g_setDrag = false;       // dragging the tint slider
static const float kSetW = 900.f, kSetH = 680.f, kSetNavW = 232.f;
static const wchar_t kVersion[] = L"0.2.1";
// Update check (About page)
static int g_updState = 0;  // 0 not checked, 1 checking, 2 up to date, 3 newer available, 4 failed
static std::wstring g_updVersion, g_updUrl;
enum : UINT { WM_APP_UPDATE = WM_APP + 45 };

enum SetId { S_NONE, S_NAV, S_HOTKEY, S_STARTUP, S_KEEP, S_MONITOR, S_THEME, S_ACCENT, S_BLUR, S_OPACITY, S_ANIM,
             S_WIDTH, S_ROWS_DOWN, S_ROWS_UP, S_POSITION, S_CHIPS, S_PATHS, S_ENGINE, S_CALC, S_CLOCK, S_SETPAGES,
             S_COMMANDS, S_WEBROW, S_ONLINE, S_LEARN, S_LEARN_RESET, S_FILES, S_FOLDER_ADD, S_FOLDER_CLEAR,
             S_EVERYTHING, S_EV_GET, S_EV_SCOPE, S_EV_HIDE, S_RESCAN, S_NOTES, S_DATA, S_UPDATE, S_UPDATE_GET,
             S_GITHUB, S_RESET_ALL, S_CLIP_KEEP, S_CLIP_CLEAR, S_WINDOWS, S_BOOKMARKS, S_CONTENTS, S_QK_EDIT, S_READ_PDFS };
struct SetHit {
    D2D1_RECT_F r;
    SetId id;
    int value;
    bool scrolls;  // inside the scrolling page (rect is in page coordinates)
};
static std::vector<SetHit> g_setHits;

static void SetIni(const wchar_t* key, const std::wstring& value) {
    WritePrivateProfileStringW(L"Launcher", key, value.c_str(), g_iniPath.c_str());
    LoadConfig();
    IniChanged();  // remember the new timestamp so the bar doesn't reload again
    LoadPalette();
}

// The theme changed (from Settings or Windows): the Settings window's title bar and Mica follow.
static void SetThemeChanged() {
    if (!g_setHwnd) return;
    BOOL dark = g_dark;
    DwmSetWindowAttribute(g_setHwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    InvalidateRect(g_setHwnd, nullptr, FALSE);
}

// Everything: where it is installed (empty when it isn't).
static std::wstring EverythingExe() {
    for (const wchar_t* base : {L"%ProgramFiles%\\Everything\\Everything.exe", L"%ProgramFiles(x86)%\\Everything\\Everything.exe",
                                L"%LOCALAPPDATA%\\Programs\\Everything\\Everything.exe"}) {
        wchar_t p[MAX_PATH];
        ExpandEnvironmentStringsW(base, p, MAX_PATH);
        if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return L"";
}

// Starts Everything if it is installed; otherwise installs it with winget (or opens its website).
static void GetEverything() {
    std::wstring exe = EverythingExe();
    if (!exe.empty()) {
        ShellExecuteW(nullptr, L"open", exe.c_str(), L"-startup", nullptr, SW_SHOWNORMAL);
        return;
    }
    wchar_t winget[MAX_PATH];
    ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Microsoft\\WindowsApps\\winget.exe", winget, MAX_PATH);
    if (GetFileAttributesW(winget) != INVALID_FILE_ATTRIBUTES)
        ShellExecuteW(nullptr, L"open", winget,
                      L"install -e --id voidtools.Everything --accept-package-agreements --accept-source-agreements",
                      nullptr, SW_SHOWNORMAL);
    else
        ShellExecuteW(nullptr, L"open", L"https://www.voidtools.com/downloads/", nullptr, nullptr, SW_SHOWNORMAL);
}

// Compares "0.2.0" style versions: >0 when a is newer.
static int CompareVersions(const std::wstring& a, const std::wstring& b) {
    int x[3] = {}, y[3] = {};
    swscanf(a.c_str(), L"%d.%d.%d", &x[0], &x[1], &x[2]);
    swscanf(b.c_str(), L"%d.%d.%d", &y[0], &y[1], &y[2]);
    for (int i = 0; i < 3; i++)
        if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}

static void CheckForUpdates() {
    if (g_updState == 1) return;
    g_updState = 1;
    std::thread([] {
        std::string body;
        auto* res = new std::pair<std::wstring, std::wstring>();
        if (Net::HttpGet(L"https://api.github.com/repos/Amith-John/Saerch/releases/latest", body, 8000)) {
            auto field = [&](const char* name) {
                std::string key = std::string("\"") + name + "\"";
                size_t at = body.find(key);
                if (at == std::string::npos) return std::string();
                size_t q1 = body.find('"', body.find(':', at) + 1);
                size_t q2 = q1 == std::string::npos ? q1 : body.find('"', q1 + 1);
                return q2 == std::string::npos ? std::string() : body.substr(q1 + 1, q2 - q1 - 1);
            };
            std::string tag = field("tag_name");
            if (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) tag.erase(0, 1);
            res->first = Net::Utf8ToWide(tag);
            res->second = Net::Utf8ToWide(field("html_url"));
        }
        if (!PostMessageW(g_hwnd, WM_APP_UPDATE, 0, (LPARAM)res)) delete res;
    }).detach();
}

static void SetMakeFormats() {
    if (g_sfTitle) return;
    auto make = [](const wchar_t* fam, float size, DWRITE_FONT_WEIGHT w, IDWriteTextFormat** out,
                   DWRITE_TEXT_ALIGNMENT a = DWRITE_TEXT_ALIGNMENT_LEADING) {
        g_dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", out);
        (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        (*out)->SetTextAlignment(a);
        IDWriteInlineObject* ell = nullptr;
        g_dw->CreateEllipsisTrimmingSign(*out, &ell);
        DWRITE_TRIMMING t = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        (*out)->SetTrimming(&t, ell);
        SafeRelease(ell);
    };
    make(L"Segoe UI Variable Display", 28.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_sfTitle);
    make(L"Segoe UI Variable Text", 14.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_sfHead);
    make(L"Segoe UI Variable Text", 14.f, DWRITE_FONT_WEIGHT_NORMAL, &g_sfLabel);
    make(L"Segoe UI Variable Text", 12.f, DWRITE_FONT_WEIGHT_NORMAL, &g_sfSub);
    make(L"Segoe UI Variable Text", 13.f, DWRITE_FONT_WEIGHT_NORMAL, &g_sfCenter, DWRITE_TEXT_ALIGNMENT_CENTER);
    make(g_iconFont, 16.f, DWRITE_FONT_WEIGHT_NORMAL, &g_sfIcon, DWRITE_TEXT_ALIGNMENT_CENTER);
    make(L"Segoe UI Variable Text", 14.f, DWRITE_FONT_WEIGHT_NORMAL, &g_sfNav);
    make(L"Segoe UI Variable Display", 20.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_sfBig);
    make(L"Segoe UI Variable Text", 13.f, DWRITE_FONT_WEIGHT_NORMAL, &g_sfWrap);
    g_sfWrap->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    g_sfWrap->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
}

static void SFill(const D2D1_RECT_F& r, D2D1_COLOR_F c, float rad = 0) {
    g_setBrush->SetColor(c);
    if (rad > 0) g_setRt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), g_setBrush);
    else g_setRt->FillRectangle(r, g_setBrush);
}
static void SStroke(const D2D1_RECT_F& r, D2D1_COLOR_F c, float rad) {
    g_setBrush->SetColor(c);
    g_setRt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad), g_setBrush);
}
static void SText(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    g_setBrush->SetColor(c);
    g_setRt->DrawText(s.c_str(), (UINT32)s.size(), f, r, g_setBrush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static float SWidth(const std::wstring& s, IDWriteTextFormat* f) { return TextWidth(s, f); }

// The app's logo (the "G3" mark): a blue rounded tile, a white asterisk and a cyan cursor.
static void DrawLogo(float x, float y, float size) {
    ID2D1GradientStopCollection* stops = nullptr;
    D2D1_GRADIENT_STOP gs[] = {{0.f, D2D1::ColorF(0.05f, 0.16f, 0.42f)}, {1.f, D2D1::ColorF(0.16f, 0.52f, 1.0f)}};
    g_setRt->CreateGradientStopCollection(gs, 2, &stops);
    ID2D1LinearGradientBrush* grad = nullptr;
    if (stops)
        g_setRt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y + size), D2D1::Point2F(x + size, y)),
                                           stops, &grad);
    float rad = size * 0.23f;
    D2D1_ROUNDED_RECT tile = D2D1::RoundedRect(D2D1::RectF(x, y, x + size, y + size), rad, rad);
    if (grad) g_setRt->FillRoundedRectangle(tile, grad);
    g_setBrush->SetColor(D2D1::ColorF(1, 1, 1, 0.22f));
    g_setRt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 0.5f, y + 0.5f, x + size - 0.5f, y + size - 0.5f), rad, rad), g_setBrush, 1.f);
    ID2D1StrokeStyle* round = nullptr;
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    ID2D1Factory* fac = nullptr;
    g_setRt->GetFactory(&fac);
    if (fac) fac->CreateStrokeStyle(sp, nullptr, 0, &round), fac->Release();
    float cx = x + size * 0.44f, cy = y + size * 0.43f, arm = size * 0.25f, w = size * 0.115f;
    g_setBrush->SetColor(D2D1::ColorF(1, 1, 1));
    for (int i = 0; i < 3; i++) {
        float a = (90.f + i * 60.f) * 3.14159265f / 180.f;
        float dx = cosf(a) * arm, dy = sinf(a) * arm;
        g_setRt->DrawLine(D2D1::Point2F(cx - dx, cy - dy), D2D1::Point2F(cx + dx, cy + dy), g_setBrush, w, round);
    }
    float ux = x + size * 0.62f, uy = y + size * 0.73f;
    SFill(D2D1::RectF(ux, uy, ux + size * 0.22f, uy + size * 0.085f), D2D1::ColorF(0.24f, 0.84f, 1.f), size * 0.04f);
    SafeRelease(round);
    SafeRelease(grad);
    SafeRelease(stops);
}

static void SetPaint() {
    if (!g_setHwnd || !SetEnsureSurface()) return;
    // Borrow the bar's device context for this window's surface, then hand it back.
    ID2D1Image* oldTarget = nullptr;
    g_rt->GetTarget(&oldTarget);
    g_rt->SetTarget(g_setBuf);
    float dpi = (float)GetDpiForWindow(g_setHwnd);
    g_rt->SetDpi(dpi, dpi);
    g_setRt = g_rt;
    g_setBrush = g_brush;
    SetMakeFormats();
    g_setHits.clear();
    RECT crc;
    GetClientRect(g_setHwnd, &crc);
    const float viewW = crc.right * 96.f / dpi, viewH = crc.bottom * 96.f / dpi;
    const D2D1_COLOR_F text = g_pal.text, sub = g_pal.sub;
    const D2D1_COLOR_F card = g_dark ? D2D1::ColorF(1, 1, 1, 0.05f) : D2D1::ColorF(1, 1, 1, 0.70f);
    const D2D1_COLOR_F cardHot = g_dark ? D2D1::ColorF(1, 1, 1, 0.08f) : D2D1::ColorF(1, 1, 1, 0.85f);
    const D2D1_COLOR_F edge = g_dark ? D2D1::ColorF(0, 0, 0, 0.25f) : D2D1::ColorF(0, 0, 0, 0.06f);
    const D2D1_COLOR_F ctrl = g_dark ? D2D1::ColorF(1, 1, 1, 0.07f) : D2D1::ColorF(1, 1, 1, 0.9f);
    const D2D1_COLOR_F ctrlHot = g_dark ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0.97f, 0.97f, 0.97f, 1.f);
    const D2D1_COLOR_F navHot = g_dark ? D2D1::ColorF(1, 1, 1, 0.06f) : D2D1::ColorF(0, 0, 0, 0.04f);
    const D2D1_COLOR_F navSel = g_dark ? D2D1::ColorF(1, 1, 1, 0.09f) : D2D1::ColorF(0, 0, 0, 0.06f);
    // Is the mouse over `r` (page coordinates when `scrolls`)?
    auto hot = [&](const D2D1_RECT_F& r, bool scrolls) {
        float mx = g_setMouse.x, my = g_setMouse.y + (scrolls ? g_setScroll : 0);
        return mx >= r.left && mx <= r.right && my >= r.top && my <= r.bottom;
    };
    auto hit = [&](const D2D1_RECT_F& r, SetId id, int value, bool scrolls = true) {
        g_setHits.push_back({r, id, value, scrolls});
    };

    g_setRt->BeginDraw();
    g_setRt->Clear(D2D1::ColorF(0, 0, 0, 0));  // Mica shows through

    // ---- Navigation (left) ----
    {
        DrawLogo(24, 22, 36);
        SText(L"Saerch", g_sfBig, D2D1::RectF(70, 20, kSetNavW, 46), text);
        SText(std::wstring(L"Version ") + kVersion, g_sfSub, D2D1::RectF(71, 42, kSetNavW, 60), sub);
        struct Nav { wchar_t icon; const wchar_t* name; };
        static const Nav navs[] = {{0xE713, L"General"}, {0xE790, L"Appearance"}, {0xE721, L"Search"},
                                   {0xE8B7, L"Files"}, {0xE946, L"About"}};
        float ny = 84;
        for (int i = 0; i < (int)ARRAYSIZE(navs); i++) {
            D2D1_RECT_F r = D2D1::RectF(12, ny, kSetNavW - 12, ny + 38);
            bool sel = g_setPage == i;
            if (sel) SFill(r, navSel, 5);
            else if (hot(r, false)) SFill(r, navHot, 5);
            if (sel) SFill(D2D1::RectF(r.left, ny + 11, r.left + 3, ny + 27), g_accent, 1.5f);
            SText(std::wstring(1, navs[i].icon), g_sfIcon, D2D1::RectF(r.left + 12, ny, r.left + 38, ny + 38), text);
            SText(navs[i].name, g_sfNav, D2D1::RectF(r.left + 48, ny, r.right - 8, ny + 38), text);
            hit(r, S_NAV, i, false);
            ny += 42;
        }
    }

    // ---- Page (right), scrolls ----
    g_setScroll = std::clamp(g_setScroll, 0.f, g_setMaxScroll);
    const float px0 = kSetNavW + 12, pageW = std::min(820.f, viewW - px0 - 28);
    float x0 = px0, x1 = px0 + pageW, y = 22;
    g_setRt->PushAxisAlignedClip(D2D1::RectF(kSetNavW, 0, viewW, viewH), D2D1_ANTIALIAS_MODE_ALIASED);
    g_setRt->SetTransform(D2D1::Matrix3x2F::Translation(0, -g_setScroll));
    static const wchar_t* titles[] = {L"General", L"Appearance", L"Search", L"Files", L"About"};
    SText(titles[g_setPage], g_sfTitle, D2D1::RectF(x0, y, x1, y + 44), text);
    y += 62;

    auto head = [&](const wchar_t* t) {
        y += 6;
        SText(t, g_sfHead, D2D1::RectF(x0 + 2, y, x1, y + 28), text);
        y += 32;
    };
    // A card row: icon, label and sub-label on the left; the control is drawn by `ctl` into the
    // right part and adds its own hit rectangle(s).
    auto row = [&](wchar_t icon, const std::wstring& label, const std::wstring& subl, auto ctl, float ctlW = 300) {
        D2D1_RECT_F r = D2D1::RectF(x0, y, x1, y + 68);
        SFill(r, hot(r, true) ? cardHot : card, 6);
        SStroke(r, edge, 6);
        if (icon) SText(std::wstring(1, icon), g_sfIcon, D2D1::RectF(x0 + 16, y, x0 + 42, y + 68), text);
        // The control goes first so the labels can use all the room to its left.
        size_t firstHit = g_setHits.size();
        ctl(r);
        float tx = x0 + (icon ? 58 : 20), tr = x1 - ctlW;
        if (g_setHits.size() > firstHit) {
            tr = x1;
            for (size_t k = firstHit; k < g_setHits.size(); k++) tr = std::min(tr, g_setHits[k].r.left - 16);
            if (tr > x1 - 140) tr = x1 - 140;
        }
        if (subl.empty()) SText(label, g_sfLabel, D2D1::RectF(tx, y, tr, y + 68), text);
        else {
            SText(label, g_sfLabel, D2D1::RectF(tx, y + 13, tr, y + 35), text);
            SText(subl, g_sfSub, D2D1::RectF(tx, y + 34, tr, y + 53), sub);
        }
        y += 72;
    };
    auto toggle = [&](SetId id, bool on, int value = 0) {
        return [=, &hot](const D2D1_RECT_F& r) {
            float cx = r.right - 20 - 40, cy = (r.top + r.bottom) / 2;
            D2D1_RECT_F t = D2D1::RectF(cx, cy - 10, cx + 40, cy + 10);
            D2D1_RECT_F area = D2D1::RectF(cx - 50, r.top, r.right, r.bottom);
            bool h = hot(area, true);
            if (on) SFill(t, h ? D2D1::ColorF(g_accent.r * 0.9f, g_accent.g * 0.9f, g_accent.b * 0.9f) : g_accent, 10);
            else {
                SFill(t, h ? ctrlHot : D2D1::ColorF(0, 0, 0, 0.0f), 10);
                SStroke(t, sub, 10);
            }
            g_setBrush->SetColor(on ? D2D1::ColorF(1, 1, 1) : sub);
            float knob = h ? 7.f : 6.f;
            g_setRt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(on ? t.right - 10 : t.left + 10, cy), knob, knob), g_setBrush);
            SText(on ? L"On" : L"Off", g_sfLabel, D2D1::RectF(cx - 44, cy - 12, cx - 10, cy + 12), text);
            g_setHits.push_back({area, id, value, true});
        };
    };
    auto segmented = [&](SetId id, std::vector<std::wstring> opts, int cur) {
        return [=, &hot](const D2D1_RECT_F& r) {
            float w = 0;
            std::vector<float> ws;
            for (auto& o : opts) ws.push_back(SWidth(o, g_sfCenter) + 26), w += ws.back();
            float x = r.right - 20 - w, cy = (r.top + r.bottom) / 2;
            D2D1_RECT_F all = D2D1::RectF(x, cy - 16, x + w, cy + 16);
            SFill(all, ctrl, 6);
            SStroke(all, edge, 6);
            for (size_t i = 0; i < opts.size(); i++) {
                D2D1_RECT_F s = D2D1::RectF(x + 3, cy - 13, x + ws[i] - 3, cy + 13);
                D2D1_RECT_F hr = D2D1::RectF(x, cy - 16, x + ws[i], cy + 16);
                if ((int)i == cur) SFill(s, g_accent, 4);
                else if (hot(hr, true)) SFill(s, ctrlHot, 4);
                SText(opts[i], g_sfCenter, s, (int)i == cur ? g_pal.selText : text);
                g_setHits.push_back({hr, id, (int)i, true});
                x += ws[i];
            }
        };
    };
    // A push button at `right` DIPs from the card's right edge; returns its width and painter.
    auto button = [&](SetId id, const std::wstring& label, float right, bool accent = false) {
        float w = SWidth(label, g_sfCenter) + 32;
        return std::make_pair(w, [=, &hot](const D2D1_RECT_F& r) {
            float cy = (r.top + r.bottom) / 2;
            D2D1_RECT_F b = D2D1::RectF(r.right - right - w, cy - 16, r.right - right, cy + 16);
            bool h = hot(b, true);
            if (accent) SFill(b, h ? D2D1::ColorF(g_accent.r * 0.9f, g_accent.g * 0.9f, g_accent.b * 0.9f) : g_accent, 6);
            else {
                SFill(b, h ? ctrlHot : ctrl, 6);
                SStroke(b, edge, 6);
            }
            SText(label, g_sfCenter, b, accent ? g_pal.selText : text);
            g_setHits.push_back({b, id, 0, true});
        });
    };
    auto pad = [&](float h) { y += h; };

    if (g_setPage == 0) {  // ---- General ----
        row(0xE765, L"Shortcut", g_setNote.empty() ? L"Opens Saerch from anywhere. Click to change it" : g_setNote,
            [&](const D2D1_RECT_F& r) {
                std::wstring label = g_setRecording ? L"Press keys…  (Esc cancels)" : g_cfg.hotkeyText;
                float w = std::max(150.f, SWidth(label, g_sfCenter) + 32), cy = (r.top + r.bottom) / 2;
                D2D1_RECT_F b = D2D1::RectF(r.right - 20 - w, cy - 16, r.right - 20, cy + 16);
                SFill(b, hot(b, true) ? ctrlHot : ctrl, 6);
                SStroke(b, g_setRecording ? g_accent : edge, 6);
                SText(label, g_sfCenter, b, text);
                hit(b, S_HOTKEY, 0);
            });
        row(0xE7E8, L"Start with Windows", L"Runs quietly in the tray when you sign in", toggle(S_STARTUP, StartupEnabled()));
        row(0xE81C, L"Remember last search", L"Reopen with what you typed last time, selected", toggle(S_KEEP, g_cfg.keepQuery));
        row(0xE7F4, L"Open on", L"Which screen the bar appears on", segmented(S_MONITOR, {L"Screen with mouse", L"Main screen"}, g_cfg.monitor));
        head(L"Tips");
        {
            const wchar_t* tips =
                L"Type ` on an empty bar to search files only.   Ctrl+1 / 2 / 3 / 4 / 5 pick a category.\n"
                L"Ctrl+K shows actions for the selected result.   Hold Alt to see file paths.\n"
                L"→ at the end of the text previews the selected file.   Ctrl+Y opens Quick Look.";
            D2D1_RECT_F r = D2D1::RectF(x0, y, x1, y + 84);
            SFill(r, card, 6);
            SStroke(r, edge, 6);
            SText(tips, g_sfWrap, D2D1::RectF(x0 + 20, y + 14, x1 - 20, y + 80), sub);
            y += 88;
        }
    } else if (g_setPage == 1) {  // ---- Appearance ----
        row(0xE790, L"Theme", L"", segmented(S_THEME, {L"System", L"Light", L"Dark"}, (int)g_cfg.theme));
        row(0xE771, L"Accent colour", kAccents[std::clamp(g_cfg.accent, 0, (int)ARRAYSIZE(kAccents) - 1)].name,
            [&](const D2D1_RECT_F& r) {
                int n = (int)ARRAYSIZE(kAccents);
                float d = 24, gap = 8, x = r.right - 20 - n * d - (n - 1) * gap, cy = (r.top + r.bottom) / 2;
                for (int i = 0; i < n; i++) {
                    D2D1_COLOR_F c = i == 0 ? D2D1::ColorF(0, 0, 0, 0) : D2D1::ColorF(kAccents[i].r, kAccents[i].g, kAccents[i].b);
                    float sx = x + i * (d + gap) + d / 2;
                    D2D1_RECT_F hr = D2D1::RectF(sx - d / 2 - 3, cy - d / 2 - 3, sx + d / 2 + 3, cy + d / 2 + 3);
                    bool sel = std::clamp(g_cfg.accent, 0, n - 1) == i, h = hot(hr, true);
                    float rr = d / 2 - (h ? 0 : 1);
                    if (i == 0) {  // "Windows": the system accent, marked with a thin inner ring
                        float sr = 0, sg = 0.47f, sb = 0.84f;
                        SystemAccent(sr, sg, sb);
                        g_setBrush->SetColor(D2D1::ColorF(sr, sg, sb));
                        g_setRt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx, cy), rr, rr), g_setBrush);
                        g_setBrush->SetColor(D2D1::ColorF(1, 1, 1, 0.9f));
                        g_setRt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, cy), rr - 5, rr - 5), g_setBrush, 1.5f);
                    } else {
                        g_setBrush->SetColor(c);
                        g_setRt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx, cy), rr, rr), g_setBrush);
                    }
                    if (sel) {
                        g_setBrush->SetColor(text);
                        g_setRt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, cy), d / 2 + 3, d / 2 + 3), g_setBrush, 2.f);
                    }
                    hit(hr, S_ACCENT, i);
                }
            }, 360);
        row(0xF5ED, L"Mica background", L"Your wallpaper, blurred, behind the bar", toggle(S_BLUR, g_cfg.blur));
        row(0xE793, L"Background tint", L"Lower shows more of the wallpaper", [&](const D2D1_RECT_F& r) {
            float w = 220, x = r.right - 20 - w - 44, cy = (r.top + r.bottom) / 2;
            float v = (g_cfg.opacity - 0.40f) / 0.60f;
            D2D1_RECT_F track = D2D1::RectF(x, cy - 2, x + w, cy + 2);
            SFill(track, g_dark ? D2D1::ColorF(1, 1, 1, 0.3f) : D2D1::ColorF(0, 0, 0, 0.25f), 2);
            SFill(D2D1::RectF(x, cy - 2, x + w * v, cy + 2), g_accent, 2);
            D2D1_RECT_F hr = D2D1::RectF(x - 10, cy - 14, x + w + 10, cy + 14);
            bool h = hot(hr, true) || g_setDrag;
            g_setBrush->SetColor(g_dark ? D2D1::ColorF(0.27f, 0.27f, 0.27f) : D2D1::ColorF(1, 1, 1));
            g_setRt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + w * v, cy), 10, 10), g_setBrush);
            SStroke(D2D1::RectF(x + w * v - 10, cy - 10, x + w * v + 10, cy + 10), edge, 10);
            g_setBrush->SetColor(g_accent);
            float k = h ? 7.f : 5.f;
            g_setRt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + w * v, cy), k, k), g_setBrush);
            SText(std::to_wstring((int)std::lround(g_cfg.opacity * 100)) + L"%", g_sfCenter, D2D1::RectF(x + w + 8, cy - 12, x + w + 52, cy + 12), text);
            hit(hr, S_OPACITY, (int)x * 1000 + (int)w);  // value carries the track for dragging
        });
        row(0xE945, L"Animations", L"Fade in, glide the panel and slide the selection", toggle(S_ANIM, g_cfg.animations));
        head(L"Layout");
        row(0xE740, L"Bar width", L"", segmented(S_WIDTH, {L"Compact", L"Standard", L"Wide"}, g_cfg.width));
        row(0xE8FD, L"Results to show", L"Rows before the list scrolls", [&](const D2D1_RECT_F& r) {
            float cy = (r.top + r.bottom) / 2, x = r.right - 20 - 128;
            D2D1_RECT_F minus = D2D1::RectF(x, cy - 16, x + 36, cy + 16), plus = D2D1::RectF(x + 92, cy - 16, x + 128, cy + 16);
            for (auto* b : {&minus, &plus}) {
                SFill(*b, hot(*b, true) ? ctrlHot : ctrl, 6);
                SStroke(*b, edge, 6);
            }
            SText(L"−", g_sfCenter, minus, g_cfg.rows > 3 ? text : sub);
            SText(L"+", g_sfCenter, plus, g_cfg.rows < 14 ? text : sub);
            SText(std::to_wstring(g_cfg.rows), g_sfCenter, D2D1::RectF(x + 36, cy - 16, x + 92, cy + 16), text);
            hit(minus, S_ROWS_DOWN, 0);
            hit(plus, S_ROWS_UP, 0);
        });
        row(0xE8A0, L"Position", L"Where the bar opens on the screen", segmented(S_POSITION, {L"Upper", L"Centre"}, g_cfg.position));
        row(0xE8FD, L"Category buttons", L"The Apps, Files and Actions buttons on the bar", toggle(S_CHIPS, g_cfg.chips));
        row(0xE8B7, L"Always show file paths", L"Otherwise hold Alt to see them", toggle(S_PATHS, g_cfg.alwaysPaths));
    } else if (g_setPage == 2) {  // ---- Search ----
        {
            std::vector<std::wstring> names;
            for (auto& e : kEngines) names.push_back(e.name);
            row(0xE774, L"Web search", L"", segmented(S_ENGINE, names, g_cfg.webEngine), 480);
        }
        head(L"Show in results");
        row(0xE8EF, L"Calculator and currency", L"12*(3+4), 10 km in miles, 100 usd to inr", toggle(S_CALC, g_cfg.calc));
        row(0xE823, L"World clock and dates", L"time in tokyo, days until christmas", toggle(S_CLOCK, g_cfg.clock));
        row(0xE713, L"Windows Settings pages", L"Bluetooth, Display, Wi-Fi…", toggle(S_SETPAGES, g_cfg.settingsPages));
        row(0xE7E8, L"Commands", L"Lock, sleep, restart, empty Recycle Bin…", toggle(S_COMMANDS, g_cfg.commands));
        row(0xE737, L"Open windows", L"Type a window's title or program to switch to it", toggle(S_WINDOWS, g_cfg.windows));
        row(0xE734, L"Browser bookmarks", g_bookmarks.empty() ? L"Chrome, Edge and Brave bookmarks on this PC"
                                                              : std::to_wstring(g_bookmarks.size()) + L" bookmarks from Chrome, Edge and Brave",
            toggle(S_BOOKMARKS, g_cfg.bookmarks));
        row(0xE721, L"Search the web row", L"The last row, which searches the web for your text", toggle(S_WEBROW, g_cfg.webRow));
        row(0xE82D, L"Online answers", L"Definitions, Wikipedia and exchange rates (sends the word you type)",
            toggle(S_ONLINE, g_cfg.onlineAnswers));
        head(L"Ranking");
        row(0xE9D9, L"Learn from what I open", L"Results you pick often move to the top", toggle(S_LEARN, g_cfg.learn));
        {
            auto reset = button(S_LEARN_RESET, L"Reset", 20);
            row(0xE894, L"Forget what I've opened", L"Clears the learned ranking", reset.second);
        }
        head(L"Quick Keys");
        {
            std::wstring list;
            for (auto& k : g_cfg.quickKeys) list += (list.empty() ? L"" : L",  ") + k.key;
            auto edit = button(S_QK_EDIT, L"Edit…", 20);
            row(0xE765, L"Quick Keys", list.empty() ? L"None yet. Add keyword=link lines under [QuickKeys] in settings.ini"
                                                    : L"Type a keyword, a space and your text: " + list,
                edit.second);
        }
        head(L"Clipboard");
        row(0xE77F, L"Clipboard history", L"Ctrl+5 lists what you copied. Password managers' copies are skipped",
            segmented(S_CLIP_KEEP, {L"Off", L"30 min", L"8 hours", L"7 days"}, g_cfg.clipKeep), 420);
        {
            auto clear = button(S_CLIP_CLEAR, L"Clear", 20);
            row(0xE74D, L"Clear clipboard history",
                std::to_wstring(g_clip.Items().size()) + (g_clip.Items().size() == 1 ? L" item" : L" items") + L", stored in clipboard.tsv",
                clear.second);
        }
    } else if (g_setPage == 3) {  // ---- Files ----
        row(0xE8B7, L"Search files and folders", L"Desktop, Documents, Downloads, Pictures, Music, Videos, OneDrive",
            toggle(S_FILES, g_cfg.files));
        {
            std::wstring list;
            for (auto& f : g_cfg.extraFolders) list += (list.empty() ? L"" : L";  ") + f;
            auto add = button(S_FOLDER_ADD, L"Add folder…", 20);
            auto clear = button(S_FOLDER_CLEAR, L"Clear", 20 + add.first + 8);
            row(0xE8F4, L"More folders to search", list.empty() ? L"None" : list, [&](const D2D1_RECT_F& r) {
                add.second(r);
                if (!g_cfg.extraFolders.empty()) clear.second(r);
            });
        }
        head(L"Inside files");
        {
            static double checkedAt = -1e9;
            static bool running = false;
            if (NowSec() - checkedAt > 5) running = Contents::ServiceRunning(), checkedAt = NowSec();
            row(0xE8A5, L"Search inside files",
                running ? L"Finds documents by the words in them, using the Windows Search index. Try content:word"
                        : L"Windows Search is turned off on this PC, so this finds nothing",
                toggle(S_CONTENTS, g_cfg.contents));
            if (g_cfg.contents)
                row(0xEA90, L"Read PDFs",
                    !g_cfg.readPdfs     ? L"Off: PDFs are found only if Windows Search could read them"
                    : g_pdfBuilding     ? L"Reading your PDFs in the background…"
                    : g_pdfCount >= 0   ? std::to_wstring(g_pdfCount) + L" PDFs with text, stored in pdftext.bin. Scanned PDFs have no text to read"
                                        : L"Saerch reads PDF text itself, so PDFs are found even when Windows couldn't read them",
                    toggle(S_READ_PDFS, g_cfg.readPdfs));
        }
        head(L"Everything");
        {
            bool running = Files::EverythingWindow() != nullptr;
            bool installed = running || !EverythingExe().empty();
            std::wstring status = running ? L"Running: instant results from every drive"
                                  : installed ? L"Installed but not running"
                                              : L"Not installed. Everything (voidtools.com) finds any file on your PC instantly";
            auto get = button(S_EV_GET, installed ? L"Start Everything" : L"Install Everything", 20, true);
            row(0xE721, L"Everything search", status, [&](const D2D1_RECT_F& r) {
                if (!running) get.second(r);
                else {
                    float cy = (r.top + r.bottom) / 2;
                    g_setBrush->SetColor(D2D1::ColorF(0.13f, 0.70f, 0.38f));
                    g_setRt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.right - 120, cy), 5, 5), g_setBrush);
                    SText(L"Connected", g_sfLabel, D2D1::RectF(r.right - 108, cy - 12, r.right - 20, cy + 12), text);
                }
            }, 420);
        }
        row(0xE71C, L"Use Everything for files", L"Falls back to Saerch's own index when Everything isn't running",
            toggle(S_EVERYTHING, g_cfg.everything));
        row(0xE7C3, L"Everything searches", L"", segmented(S_EV_SCOPE, {L"Whole PC", L"My folders only"}, g_cfg.evScope));
        row(0xE7BA, L"Hide system files", L"Leave out Windows, Program Files, AppData and the Recycle Bin", toggle(S_EV_HIDE, g_cfg.evHideSystem));
        head(L"Index");
        {
            auto rescan = button(S_RESCAN, L"Rescan", 20);
            row(0xE72C, L"Rescan apps and files",
                g_fileIndex ? std::to_wstring(g_apps.size()) + L" apps, " + std::to_wstring(g_fileIndex->entries.size()) + L" files and folders"
                            : std::to_wstring(g_apps.size()) + L" apps",
                rescan.second);
        }
    } else {  // ---- About ----
        {
            D2D1_RECT_F r = D2D1::RectF(x0, y, x1, y + 120);
            SFill(r, card, 6);
            SStroke(r, edge, 6);
            DrawLogo(x0 + 24, y + 24, 72);
            SText(L"Saerch", g_sfTitle, D2D1::RectF(x0 + 120, y + 22, x1 - 20, y + 62), text);
            SText(std::wstring(L"Version ") + kVersion + L"  ·  A Spotlight-style launcher for Windows", g_sfLabel,
                  D2D1::RectF(x0 + 121, y + 62, x1 - 20, y + 84), sub);
            SText(L"MIT licence  ·  © 2026 Amith-John", g_sfSub, D2D1::RectF(x0 + 121, y + 84, x1 - 20, y + 102), sub);
            y += 124;
        }
        {
            std::wstring status = g_updState == 1   ? L"Checking…"
                                  : g_updState == 2 ? L"You have the latest version"
                                  : g_updState == 3 ? L"Version " + g_updVersion + L" is available"
                                  : g_updState == 4 ? L"Couldn't reach GitHub. Check your connection"
                                                    : L"See if there's a newer version on GitHub";
            auto check = button(S_UPDATE, L"Check now", 20);
            auto get = button(S_UPDATE_GET, L"Download", 20, true);
            row(0xE895, L"Updates", status, [&](const D2D1_RECT_F& r) {
                if (g_updState == 3) get.second(r);
                else check.second(r);
            });
        }
        {
            auto gh = button(S_GITHUB, L"Open", 20);
            row(0xE774, L"Project page", L"github.com/Amith-John/Saerch: source code, releases and issues", gh.second);
        }
        head(L"Your data");
        {
            auto notes = button(S_NOTES, L"Open notes", 20);
            auto data = button(S_DATA, L"Open folder", 20 + notes.first + 8);
            row(0xE8B7, L"Notes, reminders and settings", DataDir(), [&](const D2D1_RECT_F& r) {
                notes.second(r);
                data.second(r);
            });
            auto reset = button(S_RESET_ALL, L"Reset", 20);
            row(0xE777, L"Reset all settings", L"Back to the defaults (keeps notes, reminders and learning)", reset.second);
        }
    }
    pad(16);
    float contentH = y;
    g_setRt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_setRt->PopAxisAlignedClip();
    // A thin scroll indicator when the page is taller than the window.
    if (contentH > viewH) {
        float trackH = viewH - 16, thumbH = std::max(30.f, trackH * viewH / contentH);
        float thumbY = 8 + (trackH - thumbH) * (g_setScroll / std::max(1.f, contentH - viewH));
        SFill(D2D1::RectF(viewW - 6, thumbY, viewW - 3, thumbY + thumbH), g_dark ? D2D1::ColorF(1, 1, 1, 0.3f) : D2D1::ColorF(0, 0, 0, 0.3f), 1.5f);
    }
    HRESULT ehr = g_setRt->EndDraw();
    g_setSwap->Present(1, 0);
    g_rt->SetTarget(oldTarget);
    SafeRelease(oldTarget);
    g_rt->SetDpi(96.f * g_scale, 96.f * g_scale);
    if (ehr == D2DERR_RECREATE_TARGET) SetReleaseSurface();
    // Keep the scroll range in step with the content.
    float maxScroll = std::max(0.f, contentH - viewH);
    g_setMaxScroll = maxScroll;  // the wheel stops here, so the page never overshoots and snaps back
    if (g_setScroll > maxScroll) {
        g_setScroll = maxScroll;
        InvalidateRect(g_setHwnd, nullptr, FALSE);
    }
}

static void SetRegisterHotkey() {
    UnregisterHotKey(g_hwnd, HOTKEY_ID);
    if (!RegisterHotKey(g_hwnd, HOTKEY_ID, g_cfg.hotMods | MOD_NOREPEAT, g_cfg.hotVk))
        g_setNote = g_cfg.hotkeyText + L" is used by another app; pick another";
    else
        g_setNote.clear();
    swprintf(g_nid.szTip, ARRAYSIZE(g_nid.szTip), L"Saerch (%ls)", g_cfg.hotkeyText.c_str());
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
}

static void SetAddFolder() {
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    DWORD opt = 0;
    d->GetOptions(&opt);
    d->SetOptions(opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(L"Add a folder to search");
    if (SUCCEEDED(d->Show(g_setHwnd))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(d->GetResult(&it))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                std::wstring list;
                for (auto& f : g_cfg.extraFolders) list += f + L";";
                SetIni(L"Folders", list + p);
                CoTaskMemFree(p);
                StartFileIndex();
            }
            it->Release();
        }
    }
    d->Release();
}

// Index of the hit rectangle under a point (DIPs, client coordinates), or -1.
static int SetHitAt(float x, float y) {
    for (int i = (int)g_setHits.size() - 1; i >= 0; i--) {
        const SetHit& h = g_setHits[i];
        float yy = y + (h.scrolls ? g_setScroll : 0);
        if (x >= h.r.left && x <= h.r.right && yy >= h.r.top && yy <= h.r.bottom) return i;
    }
    return -1;
}

// Sets the tint from a point on the slider track.
static void SetSliderAt(float x, int value, bool save) {
    float tx = (float)(value / 1000), tw = (float)(value % 1000);
    float v = std::clamp((x - tx) / std::max(1.f, tw), 0.f, 1.f);
    int pct = (int)std::lround(40 + v * 60);
    g_cfg.opacity = pct / 100.f;
    LoadPalette();
    if (save) SetIni(L"Opacity", std::to_wstring(pct));
    InvalidateRect(g_setHwnd, nullptr, FALSE);
}
static int g_setSliderValue = 0;

static void SetClick(float x, float y) {
    int i = SetHitAt(x, y);
    if (i < 0) return;
    SetHit h = g_setHits[i];
    auto flip = [](const wchar_t* key, bool cur) { SetIni(key, cur ? L"0" : L"1"); };
    switch (h.id) {
        case S_NAV:
            if (g_setPage != h.value) g_setPage = h.value, g_setScroll = 0;
            break;
        case S_HOTKEY:
            g_setRecording = !g_setRecording;
            if (g_setRecording) UnregisterHotKey(g_hwnd, HOTKEY_ID);  // so the current shortcut can be pressed
            else SetRegisterHotkey();
            break;
        case S_STARTUP: SetStartup(!StartupEnabled()); break;
        case S_KEEP: flip(L"RememberSearch", g_cfg.keepQuery); break;
        case S_MONITOR: SetIni(L"Monitor", h.value ? L"Primary" : L"Mouse"); break;
        case S_THEME: SetIni(L"Theme", h.value == 0 ? L"System" : h.value == 1 ? L"Light" : L"Dark"); break;
        case S_ACCENT: SetIni(L"Accent", kAccents[h.value].name); break;
        case S_BLUR: flip(L"Blur", g_cfg.blur); break;
        case S_ANIM: flip(L"Animations", g_cfg.animations); break;
        case S_WIDTH: SetIni(L"Width", h.value == 0 ? L"Compact" : h.value == 1 ? L"Standard" : L"Wide"); break;
        case S_ROWS_DOWN: SetIni(L"Rows", std::to_wstring(std::max(3, g_cfg.rows - 1))); break;
        case S_ROWS_UP: SetIni(L"Rows", std::to_wstring(std::min(14, g_cfg.rows + 1))); break;
        case S_POSITION: SetIni(L"Position", h.value ? L"Centre" : L"Upper"); break;
        case S_CHIPS: flip(L"CategoryButtons", g_cfg.chips); break;
        case S_PATHS: flip(L"AlwaysShowPaths", g_cfg.alwaysPaths); break;
        case S_ENGINE: SetIni(L"WebEngine", kEngines[h.value].name); break;
        case S_CALC: flip(L"Calculator", g_cfg.calc); break;
        case S_CLOCK: flip(L"WorldClock", g_cfg.clock); break;
        case S_SETPAGES: flip(L"SettingsPages", g_cfg.settingsPages); break;
        case S_COMMANDS: flip(L"Commands", g_cfg.commands); break;
        case S_WEBROW: flip(L"WebRow", g_cfg.webRow); break;
        case S_WINDOWS: flip(L"OpenWindows", g_cfg.windows); break;
        case S_BOOKMARKS:
            flip(L"Bookmarks", g_cfg.bookmarks);
            if (g_cfg.bookmarks) StartBookmarks(true);
            else g_bookmarks.clear(), g_bmStamp.clear();
            break;
        case S_ONLINE: flip(L"OnlineAnswers", g_cfg.onlineAnswers); break;
        case S_LEARN: flip(L"Learn", g_cfg.learn); break;
        case S_CLIP_KEEP: {
            static const wchar_t* keep[] = {L"Off", L"30min", L"8h", L"7days"};
            SetIni(L"ClipboardHistory", keep[std::clamp(h.value, 0, 3)]);
            ClipPruneAndSave();  // Off empties it and deletes the file
            break;
        }
        case S_CLIP_CLEAR:
            if (MessageBoxW(g_setHwnd, L"Clear your clipboard history?", L"Saerch", MB_OKCANCEL | MB_ICONQUESTION) == IDOK) {
                g_clip.Clear();
                g_clip.Save(ClipPath());
            }
            break;
        case S_LEARN_RESET:
            if (MessageBoxW(g_setHwnd, L"Forget which results you've opened? The ranking starts fresh.", L"Saerch",
                            MB_OKCANCEL | MB_ICONQUESTION) == IDOK)
                ResetLearn();
            break;
        case S_FILES:
            flip(L"FileSearch", g_cfg.files);
            if (g_cfg.files) StartFileIndex();
            break;
        case S_FOLDER_ADD: SetAddFolder(); break;
        case S_FOLDER_CLEAR:
            SetIni(L"Folders", L"");
            StartFileIndex();
            break;
        case S_EVERYTHING: flip(L"UseEverything", g_cfg.everything); break;
        case S_CONTENTS:
            flip(L"SearchContents", g_cfg.contents);
            if (g_cfg.contents) StartPdfText();
            break;
        case S_READ_PDFS:
            flip(L"ReadPdfs", g_cfg.readPdfs);
            if (g_cfg.readPdfs) {
                StartPdfText();
            } else {  // forget what was read
                std::lock_guard<std::mutex> lock(g_pdfLock);
                DeleteFileW(PdfCachePath().c_str());
                g_pdfCount = -1;
            }
            g_contentCache.clear();
            break;
        case S_QK_EDIT: ShellExecuteW(nullptr, L"open", g_iniPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
        case S_EV_GET:
            GetEverything();
            SetTimer(g_setHwnd, 1, 2000, nullptr);  // repaint the status once it has started
            break;
        case S_EV_SCOPE: SetIni(L"EverythingScope", h.value ? L"Folders" : L"PC"); break;
        case S_EV_HIDE: flip(L"EverythingHideSystem", g_cfg.evHideSystem); break;
        case S_RESCAN:
            StartIndex(g_hwnd);
            StartFileIndex();
            break;
        case S_NOTES: DoActionCommand(L"notes"); break;
        case S_DATA: ShellExecuteW(nullptr, L"open", DataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
        case S_UPDATE: CheckForUpdates(); break;
        case S_UPDATE_GET:
            ShellExecuteW(nullptr, L"open", g_updUrl.empty() ? L"https://github.com/Amith-John/Saerch/releases/latest" : g_updUrl.c_str(),
                          nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case S_GITHUB: ShellExecuteW(nullptr, L"open", L"https://github.com/Amith-John/Saerch", nullptr, nullptr, SW_SHOWNORMAL); break;
        case S_RESET_ALL:
            if (MessageBoxW(g_setHwnd, L"Reset all settings to their defaults?", L"Saerch", MB_OKCANCEL | MB_ICONQUESTION) == IDOK) {
                DeleteFileW(g_iniPath.c_str());
                LoadConfig();  // writes a fresh default file
                IniChanged();
                LoadPalette();
                SetRegisterHotkey();
            }
            break;
        default: break;
    }
    InvalidateRect(g_setHwnd, nullptr, FALSE);
}

// Turns a key press into a shortcut while recording. Returns true when handled.
static bool SetRecordKey(WPARAM vk) {
    if (!g_setRecording) return false;
    if (vk == VK_ESCAPE) {
        g_setRecording = false;
        SetRegisterHotkey();
        InvalidateRect(g_setHwnd, nullptr, FALSE);
        return true;
    }
    if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN) return true;
    std::wstring key;
    if (vk == VK_SPACE) key = L"Space";
    else if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) key = std::wstring(1, (wchar_t)vk);
    else if (vk >= VK_F1 && vk <= VK_F12) key = L"F" + std::to_wstring(vk - VK_F1 + 1);
    else return true;
    std::wstring t;
    if (GetKeyState(VK_CONTROL) < 0) t += L"Ctrl+";
    if (GetKeyState(VK_MENU) < 0) t += L"Alt+";
    if (GetKeyState(VK_SHIFT) < 0) t += L"Shift+";
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) t += L"Win+";
    if (t.empty() && key[0] != L'F') return true;  // a plain letter would block typing everywhere
    g_setRecording = false;
    SetIni(L"Hotkey", t + key);
    SetRegisterHotkey();
    InvalidateRect(g_setHwnd, nullptr, FALSE);
    return true;
}

static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    float s = 96.f / GetDpiForWindow(hwnd);
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            SetPaint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = (MINMAXINFO*)lp;
            mm->ptMinTrackSize.x = (LONG)(720 / s);
            mm->ptMinTrackSize.y = (LONG)(460 / s);
            return 0;
        }
        case WM_DPICHANGED: {
            RECT* r = (RECT*)lp;
            SafeRelease(g_setBuf);  // recreated at the new DPI
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_TIMER:
            KillTimer(hwnd, wp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            float x = GET_X_LPARAM(lp) * s, y = GET_Y_LPARAM(lp) * s;
            int i = SetHitAt(x, y);
            if (i >= 0 && g_setHits[i].id == S_OPACITY) {
                g_setDrag = true;
                g_setSliderValue = g_setHits[i].value;
                SetCapture(hwnd);
                SetSliderAt(x, g_setSliderValue, false);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            float x = GET_X_LPARAM(lp) * s, y = GET_Y_LPARAM(lp) * s;
            g_setMouse = D2D1::Point2F(x, y);
            if (g_setDrag) {
                SetSliderAt(x, g_setSliderValue, false);
                return 0;
            }
            TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            int hot = SetHitAt(x, y);
            // Cards highlight too, so repaint whenever the mouse moves to another control or card.
            static float lastY = -1;
            bool cardChange = std::fabs(y - lastY) > 4;
            lastY = y;
            if (hot != g_setHot || cardChange) {
                g_setHot = hot;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            SetCursor(LoadCursorW(nullptr, hot >= 0 ? IDC_HAND : IDC_ARROW));
            return 0;
        }
        case WM_MOUSELEAVE:
            g_setMouse = D2D1::Point2F(-1, -1);
            g_setHot = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONUP: {
            float x = GET_X_LPARAM(lp) * s, y = GET_Y_LPARAM(lp) * s;
            if (g_setDrag) {
                g_setDrag = false;
                ReleaseCapture();
                SetSliderAt(x, g_setSliderValue, true);
                return 0;
            }
            SetClick(x, y);
            return 0;
        }
        case WM_MOUSEWHEEL:
            g_setScroll = std::clamp(g_setScroll - GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA * 60.f, 0.f, g_setMaxScroll);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (SetRecordKey(wp)) return 0;
            if (wp == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (wp == VK_TAB && GetKeyState(VK_CONTROL) < 0) {  // Ctrl+Tab / Ctrl+Shift+Tab switch pages
                g_setPage = (g_setPage + (GetKeyState(VK_SHIFT) < 0 ? 4 : 1)) % 5;
                g_setScroll = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_SYSCHAR:
            if (g_setRecording) return 0;
            break;
        case WM_SYSCOMMAND:
            if (g_setRecording && (wp & 0xFFF0) == SC_KEYMENU) return 0;
            break;
        case WM_SETTINGCHANGE:
            LoadPalette();  // also updates this window's title bar (SetThemeChanged)
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DESTROY:
            if (g_setRecording) {
                g_setRecording = false;
                SetRegisterHotkey();
            }
            SetReleaseSurface();
            g_setHwnd = nullptr;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void OpenSettings() {
    if (g_setHwnd) {
        ShowWindow(g_setHwnd, SW_RESTORE);
        SetForegroundWindow(g_setHwnd);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = SettingsProc;
        wc.hInstance = g_hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(g_hinst, MAKEINTRESOURCEW(1));
        wc.lpszClassName = L"SaerchSettings";
        RegisterClassExW(&wc);
        registered = true;
    }
    LoadConfig();
    LoadPalette();
    POINT pt;
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    UINT dpi = 96, dy;
    typedef HRESULT(WINAPI * GetDpiForMonitor_t)(HMONITOR, int, UINT*, UINT*);
    static auto getDpi = (GetDpiForMonitor_t)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    if (getDpi) getDpi(mon, 0, &dpi, &dy);
    DWORD style = WS_OVERLAPPEDWINDOW;
    float workW = (mi.rcWork.right - mi.rcWork.left) * 96.f / dpi, workH = (mi.rcWork.bottom - mi.rcWork.top) * 96.f / dpi;
    RECT r = {0, 0, MulDiv((int)std::min(kSetW, workW - 40), dpi, 96), MulDiv((int)std::min(kSetH, workH - 60), dpi, 96)};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2, y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - h) / 2;
    g_setScroll = 0;
    g_setNote.clear();
    g_setMouse = D2D1::Point2F(-1, -1);
    g_setHwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, L"SaerchSettings", L"Saerch Settings", style, x, y, w, h, nullptr, nullptr, g_hinst, nullptr);
    if (!g_setHwnd) return;
    BOOL dark = g_dark;
    DwmSetWindowAttribute(g_setHwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    int mica = 2;  // DWMSBT_MAINWINDOW: the same Mica as the Settings app
    DwmSetWindowAttribute(g_setHwnd, DWMWA_SYSTEMBACKDROP_TYPE_, &mica, sizeof(mica));
    MARGINS m = {-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(g_setHwnd, &m);
    ShowWindow(g_setHwnd, SW_SHOW);
    SetForegroundWindow(g_setHwnd);
}


// ---------------------------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------------------------

static UINT g_taskbarCreated = 0;

// Index into g_actShown under the point, -1 on the panel but not a row, -2 outside the panel.
static int ActionAt(int xPx, int yPx) {
    float x = xPx / g_scale - kMargin, y = yPx / g_scale - kMargin;
    D2D1_RECT_F p = ActPanelRect();
    if (x < p.left || x > p.right || y < p.top || y > p.bottom) return -2;
    float top = p.top + kActFieldH + 1 + 6;
    if (y < top) return -1;
    int k = (int)((y - top) / kActRowH);
    int first = std::max(0, std::min(g_actSel - kActMaxRows + 1, (int)g_actShown.size() - kActMaxRows));
    int i = first + k;
    return k < ActRows() && i < (int)g_actShown.size() ? i : -1;
}

// True when the point (client pixels) is inside the visible shape rather than its shadow.
static bool InShape(int xPx, int yPx) {
    float x = xPx / g_scale - kMargin, y = yPx / g_scale - kMargin;
    return x >= 0 && x <= ShapeW() && y >= 0 && y <= ShapeH();
}

static int RowAt(int yPx) {
    float y = yPx / g_scale - kMargin - (kInputH + 1);
    if (y < 0 || y > ListH()) return -1;
    y += g_scrollY;
    for (int i = 0; i < (int)g_itemY.size(); i++)
        if (y >= g_itemY[i] && y < g_itemY[i] + g_itemH[i]) return i;
    return -1;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_HOTKEY:
            if (wp == HOTKEY_ID) {
                if (g_visible && GetForegroundWindow() == hwnd) HideLauncher();
                else ShowLauncher();
            }
            return 0;
        case WM_APP_SETTINGS:
            OpenSettings();
            return 0;
        case WM_APP_UPDATE: {  // the About page's update check finished
            auto* r = (std::pair<std::wstring, std::wstring>*)lp;
            if (r->first.empty()) g_updState = 4;
            else {
                g_updVersion = r->first;
                g_updUrl = r->second;
                g_updState = CompareVersions(r->first, kVersion) > 0 ? 3 : 2;
            }
            delete r;
            if (g_setHwnd) InvalidateRect(g_setHwnd, nullptr, FALSE);
            return 0;
        }
        case WM_APP_SHOW:
            ShowLauncher();
            return 0;
        case WM_ACTIVATE:
            // Focus moving into the preview pane (or a previewer inside it) keeps the bar open.
            if (LOWORD(wp) == WA_INACTIVE && !(g_pvHost && lp && GetAncestor((HWND)lp, GA_ROOT) == g_pvHost)) HideLauncher();
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (msg == WM_SYSKEYDOWN && wp == VK_F4) {
                HideLauncher();
                return 0;
            }
            if (wp == VK_MENU) {
                if (g_altArmed && !g_altShow) {
                    g_altShow = true;
                    Invalidate();
                }
                return 0;
            }
            if (wp == VK_CONTROL) {
                // Show the Ctrl+1-9 hints only if Ctrl is held on its own for a moment.
                if (!(lp & (1 << 30))) SetTimer(hwnd, TIMER_CTRL, 450, nullptr);
                return 0;
            }
            if (wp != VK_SHIFT) KillTimer(hwnd, TIMER_CTRL);
            if (OnKey(wp)) return 0;
            break;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (wp == VK_MENU) {
                g_altArmed = true;
                if (g_altShow) {
                    g_altShow = false;
                    Invalidate();
                }
            } else if (wp == VK_CONTROL) {
                KillTimer(hwnd, TIMER_CTRL);
                if (g_ctrlShow) {
                    g_ctrlShow = false;
                    Invalidate();
                }
            }
            break;
        case WM_CHAR:
            if (g_eatChar) {
                g_eatChar = false;
                return 0;
            }
            if (g_actOpen) {
                if (wp >= 32 && GetKeyState(VK_CONTROL) >= 0) {
                    g_actFilter.push_back((wchar_t)wp);
                    g_actSel = 0;
                    FilterActions();
                    ResizeToFit();
                    Invalidate();
                }
                return 0;
            }
            // ` on an empty bar switches to Files (like Ctrl+3); the file name typed next searches files only.
            if (wp == L'`' && g_text.empty() && GetKeyState(VK_CONTROL) >= 0) {
                SetCategory(2);
                return 0;
            }
            if (wp >= 32 && GetKeyState(VK_CONTROL) >= 0) InsertText(std::wstring(1, (wchar_t)wp));
            else if (wp >= 32 && GetKeyState(VK_MENU) < 0) InsertText(std::wstring(1, (wchar_t)wp));  // AltGr
            return 0;
        case WM_SYSCHAR:
            return 0;  // no beep on Alt+letter
        case WM_SYSCOMMAND:
            if ((wp & 0xFFF0) == SC_KEYMENU) return 0;  // releasing Alt must not open a menu
            break;
        case WM_MOUSEMOVE: {
            // Windows sends a move when the window appears or resizes under a still cursor;
            // only a real movement may change the selection.
            static POINT last = {-1, -1};
            POINT pt;
            GetCursorPos(&pt);
            if (pt.x == last.x && pt.y == last.y) return 0;
            bool first = last.x == -1;
            last = pt;
            if (first || NowSec() - g_shownAt < 0.15) return 0;
            // Dragging a row out of the bar hands its file to the drop target.
            if ((wp & MK_LBUTTON) && g_dragArmed && !g_actOpen &&
                (std::abs(pt.x - g_dragFrom.x) > GetSystemMetrics(SM_CXDRAG) ||
                 std::abs(pt.y - g_dragFrom.y) > GetSystemMetrics(SM_CYDRAG))) {
                g_dragArmed = false;
                StartDrag(g_dragRow);
                return 0;
            }
            if (g_actOpen) {
                int a = ActionAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                if (a >= 0 && a != g_actSel) {
                    g_actSel = a;
                    Invalidate();
                }
                return 0;
            }
            int i = InList(GET_X_LPARAM(lp)) ? RowAt(GET_Y_LPARAM(lp)) : -1;
            if (i >= 0 && i != g_sel) {
                g_sel = i;
                SelectionChanged(false);
                Invalidate();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            g_dragArmed = false;
            if (g_dragged) {  // the drag consumed this click
                g_dragged = false;
                return 0;
            }
            if (int c = ChipAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) {
                SetCategory(c);
                return 0;
            }
            if (g_actOpen) {
                int a = ActionAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
                if (a >= 0) RunAction(a);
                else if (a == -2) CloseActions();
                return 0;
            }
            int i = InList(GET_X_LPARAM(lp)) ? RowAt(GET_Y_LPARAM(lp)) : -1;
            if (i >= 0) Activate(i, GetKeyState(VK_CONTROL) < 0 ? LaunchHow::Location : LaunchHow::Open);
            return 0;
        }
        case WM_LBUTTONDOWN:
            // The window is larger than the shape (room for the shadow); a click there is "outside".
            if (!InShape(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) {
                HideLauncher();
                return 0;
            }
            g_dragRow = (g_actOpen || !InList(GET_X_LPARAM(lp))) ? -1 : RowAt(GET_Y_LPARAM(lp));
            g_dragArmed = g_dragRow >= 0;
            g_dragged = false;
            GetCursorPos(&g_dragFrom);
            return 0;
        case WM_MOUSEWHEEL: {
            if (g_actOpen) return 0;
            POINT wpt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};  // screen coordinates
            ScreenToClient(hwnd, &wpt);
            if (!InList(wpt.x)) {  // over the preview half
                PvScrollBy(-(float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * 120.f);
                return 0;
            }
            if (g_contentH > ListH()) {
                g_scrollY -= (float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * kRowH * 1.5f;
                ClampScroll();
                Invalidate();
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == TIMER_CARET) {
                g_caretOn = !g_caretOn;
                Invalidate();
            } else if (wp == TIMER_ANIM) {
                StepGeometry();
                float target = SelTarget();
                if (g_cfg.animations) {
                    float d = target - g_selPix;
                    g_selPix += d * 0.45f;
                    if (std::fabs(d) < 0.5f) g_selPix = target;
                } else {
                    g_selPix = target;
                }
                if (g_visible) Render();
                if (!g_visible || !Animating()) KillTimer(hwnd, TIMER_ANIM);
            } else if (wp == TIMER_CTRL) {
                KillTimer(hwnd, TIMER_CTRL);
            } else if (wp == TIMER_PREVIEW) {
                KillTimer(hwnd, TIMER_PREVIEW);
                PvFollowSelection();
            } else if (wp == TIMER_ALARM) {
                CheckAlarms();
            } else if (wp == TIMER_FILES) {
                KillTimer(hwnd, TIMER_FILES);
                StartFileIndex();
                StartBookmarks(true);
            } else if (wp == TIMER_ANSWER) {
                KillTimer(hwnd, TIMER_ANSWER);
                if (g_visible && AnswerKey(g_text) == g_answerWanted) FetchAnswer(g_answerWanted);
            } else if (wp == TIMER_REINDEX) {
                KillTimer(hwnd, TIMER_REINDEX);
                StartIndex(hwnd);
            } else if (wp == TIMER_CONTENT) {
                KillTimer(hwnd, TIMER_CONTENT);
                if (g_visible && ContentSql() == g_contentWanted) FetchContent(g_contentWanted);
            } else if (wp == TIMER_CLIP) {
                // Read the new copy. Another app may still hold the clipboard; try again shortly.
                static int tries = 0;
                std::wstring text;
                bool skip = false;
                if (!Clip::ReadForHistory(hwnd, text, skip)) {
                    if (++tries < 5) return 0;  // the timer fires again
                    skip = true;
                }
                tries = 0;
                KillTimer(hwnd, TIMER_CLIP);
                if (!skip && ClipOn()) {
                    long long now = Clip::NowSec();
                    g_clip.Add(text, now);
                    g_clip.Prune(Clip::RetentionSecs(g_cfg.clipKeep), now);
                    g_clip.Save(ClipPath());
                    if (g_visible && (g_category == 4 || Fold(Trim(g_text)).rfind(L"clip:", 0) == 0)) RefreshKeep();
                }
            } else if (wp == TIMER_PASTE) {
                KillTimer(hwnd, TIMER_PASTE);
                // Ctrl+V into the window the bar was opened over. Keys still held (Ctrl, Alt) are
                // released first so they don't turn the paste into another shortcut.
                if (!g_visible && GetForegroundWindow() == g_prevFg) {
                    std::vector<INPUT> in;
                    auto key = [&](WORD vk, bool up) {
                        INPUT i = {};
                        i.type = INPUT_KEYBOARD;
                        i.ki.wVk = vk;
                        i.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
                        in.push_back(i);
                    };
                    for (WORD vk : {(WORD)VK_MENU, (WORD)VK_SHIFT, (WORD)VK_LWIN})
                        if (GetAsyncKeyState(vk) < 0) key(vk, true);
                    key(VK_CONTROL, false);
                    key('V', false);
                    key('V', true);
                    key(VK_CONTROL, true);
                    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
                }
            }
            return 0;
        case WM_APP_INDEXED: {
            auto* apps = (std::vector<AppEntry>*)lp;
            g_indexing = false;
            g_lastIndex = NowSec();
            if (!apps->empty()) {
                g_apps = std::move(*apps);
                if (g_visible && (!g_text.empty() || g_category)) Refresh();
                // Warm every icon in the background so results never show placeholders.
                for (auto& a : g_apps) RequestIcon(a, false);
            }
            delete apps;
            return 0;
        }
        case WM_APP_ICON: {
            auto* p = (IconPixels*)lp;
            ID2D1Bitmap1* bmp = nullptr;
            if (p->w > 0 && EnsureTarget()) {
                D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                g_rt->CreateBitmap(D2D1::SizeU(p->w, p->h), p->bgra.data(), p->w * 4, &bp, &bmp);
            }
            auto it = g_icons.find(p->key);
            if (it != g_icons.end()) SafeRelease(it->second);
            g_icons[p->key] = bmp;
            delete p;
            if (g_visible) Invalidate();
            return 0;
        }
        case WM_APP_FOLDERCHANGED:
            SetTimer(hwnd, TIMER_REINDEX, 4000, nullptr);  // restarts the debounce
            return 0;
        case WM_CLIPBOARDUPDATE:
            // Apps often write the clipboard in several steps; read it once they're done.
            if (ClipOn()) SetTimer(hwnd, TIMER_CLIP, 80, nullptr);
            return 0;
        case WM_APP_LAUNCH:
            DoLaunch((LaunchJob*)lp);
            return 0;
        case WM_APP_TRAY:
            if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == NIN_SELECT) ShowLauncher();
            else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) TrayMenu();
            return 0;
        case WM_APP_ANSWER: {
            auto* job = (AnswerJob*)lp;
            g_cards[job->key] = job->card;
            bool current = job->card && AnswerKey(g_text) == job->key;
            delete job;
            if (current) RefreshKeep();
            return 0;
        }
        case WM_APP_WINDOWS: {
            auto* v = (std::vector<WinList::Win>*)lp;
            g_winListing = false;
            g_windows.clear();
            for (auto& w : *v) g_windows.push_back({w, MakeWordIndex(w.title), MakeWordIndex(w.app)});
            delete v;
            if (!Trim(g_text).empty()) RefreshKeep();
            return 0;
        }
        case WM_APP_CONTENT: {
            auto* job = (ContentJob*)lp;
            g_contentCache[job->sql] = job->hits;
            bool current = g_visible && ContentSql() == job->sql;
            delete job;
            if (current) RefreshKeep();
            return 0;
        }
        case WM_APP_PDFTEXT:
            g_pdfBuilding = false;
            g_pdfCount = (int)wp;
            if (lp) {  // new text: searches may find more now
                g_contentCache.clear();
                if (g_visible) ScheduleContent();
            }
            if (g_setHwnd) InvalidateRect(g_setHwnd, nullptr, FALSE);
            return 0;
        case WM_APP_BOOKMARKS: {
            auto* load = (BmLoad*)lp;
            g_bmLoading = false;
            if (load) {
                g_bookmarks = std::move(load->items);
                g_bmStamp = load->stamp;
                delete load;
                RefreshKeep();
            }
            return 0;
        }
        case WM_APP_PVIMAGE:
            PvOnImage((PvImage*)lp, wp == 1);
            return 0;
        case WM_APP_FILES: {
            g_fileIndex.reset((Files::Index*)lp);
            g_fileBuilding = false;
            g_fileIndexAt = NowSec();
            RefreshKeep();
            StartPdfText();
            return 0;
        }
        case WM_COPYDATA: {  // Everything's reply to a file search
            std::vector<Files::EvItem> items;
            DWORD id = 0;
            if (!Files::EverythingParse((const COPYDATASTRUCT*)lp, items, id)) return FALSE;
            if (id != g_evAskedId) return TRUE;  // an older search; a newer reply is on its way
            g_evItems = std::move(items);
            g_evFor = g_evAsked;
            RefreshKeep();
            return TRUE;
        }
        case WM_APP_RATES: {
            auto* r = (Answers::Rates*)lp;
            if (!r->perUsd.empty()) g_rates = std::move(*r);
            g_ratesLoading = false;
            delete r;
            RefreshKeep();
            return 0;
        }
        case WM_APP_WALLPAPER: {
            auto* w = (WallPixels*)lp;
            g_wall = std::move(*w);
            g_wallKey = g_wall.key;
            delete w;
            BuildWallBrush();
            if (g_visible) Invalidate();
            return 0;
        }
        case WM_SETTINGCHANGE:
            UpdateTrayIcon();
            [[fallthrough]];
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            if (msg == WM_SETTINGCHANGE && wp == SPI_SETDESKWALLPAPER) RequestWallpaper(g_monRc);
            LoadPalette();
            if (g_visible) Invalidate();
            return 0;
        case WM_DPICHANGED:
            return 0;  // sizing is handled on each show
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            if (g_visible) Render();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DISPLAYCHANGE:
            DiscardTarget();
            return 0;
        case WM_DESTROY:
            SaveLearn();
            RemoveClipboardFormatListener(hwnd);
            Shell_NotifyIconW(NIM_DELETE, &g_nid);
            PostQuitMessage(0);
            return 0;
        default:
            if (msg == g_taskbarCreated && g_taskbarCreated) {
                Shell_NotifyIconW(NIM_ADD, &g_nid);  // Explorer restarted
                return 0;
            }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    g_hinst = hInst;
    // --background: start in the tray (sign-in).  --settings: open Settings.  --quit: close the
    // running copy (the installer and uninstaller use it).
    bool background = cmdLine && wcsstr(cmdLine, L"--background");
    bool settings = cmdLine && wcsstr(cmdLine, L"--settings");
    bool quit = cmdLine && wcsstr(cmdLine, L"--quit");
    SetCurrentProcessExplicitAppUserModelID(L"AmithJohn.Saerch");  // matches the Start menu shortcut

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Saerch.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Already running: ask it to open (or close), then quit.
        if (HWND other = FindWindowW(L"SaerchWnd", nullptr)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(other, quit ? WM_CLOSE : settings ? WM_APP_SETTINGS : WM_APP_SHOW, 0, 0);
        }
        return 0;
    }
    if (quit) return 0;  // nothing running

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool firstRun = GetFileAttributesW((DataDir() + L"\\settings.ini").c_str()) == INVALID_FILE_ATTRIBUTES;
    OleInitialize(nullptr);  // COM plus drag and drop
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    if (!g_d2d || !g_dw) {
        MessageBoxW(nullptr, L"Direct2D is not available on this system.", L"Saerch", MB_ICONERROR);
        return 1;
    }

    LoadConfig();
    IniChanged();  // remember the current timestamp
    LoadLearn();
    LoadRates(false);  // cached exchange rates, if any
    BuildPageIndex();
    CreateFormats();

    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"SaerchWnd";
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    // No redirection bitmap: the content comes from a DirectComposition swap chain with alpha.
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName,
                             L"Saerch", WS_POPUP, 0, 0, (int)(BarW() + 2 * kMargin),
                             (int)(kInputH + 2 * kMargin), nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    // Everything may run elevated (as a service helper); let its replies through UIPI.
    ChangeWindowMessageFilterEx(g_hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_hwnd, g_taskbarCreated, MSGFLT_ALLOW, nullptr);

    if (!RegisterHotKey(g_hwnd, HOTKEY_ID, g_cfg.hotMods | MOD_NOREPEAT, g_cfg.hotVk)) {
        std::wstring m = L"The shortcut " + g_cfg.hotkeyText +
                         L" is already used by another program.\n\nChoose another one in Settings (tray icon "
                         L"> Settings), then reopen Saerch.";
        MessageBoxW(nullptr, m.c_str(), L"Saerch", MB_ICONWARNING);
    }

    // Prepare everything the first open needs, so it is as fast as every other open.
    ApplyWindowStyle();
    LoadPalette();
    EnsureTarget();
    {
        // Warm the Mica material for the primary monitor.
        MONITORINFO mi = {sizeof(mi)};
        GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
        g_monRc = mi.rcMonitor;
        RequestWallpaper(g_monRc);
    }
    std::thread(IconWorker).detach();
    StartIndex(g_hwnd);
    {  // the startup entry used to be called FastLauncher or Dash; replace it with Saerch's own
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            bool hadOld = false;
            for (const wchar_t* oldName : {L"FastLauncher", L"Dash"}) {
                if (RegQueryValueExW(k, oldName, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
                    RegDeleteValueW(k, oldName);
                    hadOld = true;
                }
            }
            RegCloseKey(k);
            if (hadOld) SetStartup(true);
        }
    }
    LoadAlarms();                                  // reminders saved from last time; missed ones fire now
    g_clip.Load(ClipPath());                       // clipboard history, minus what has expired
    ClipPruneAndSave();
    AddClipboardFormatListener(g_hwnd);
    {  // temporary preview copies left over from a previous run
        WIN32_FIND_DATAW fd;
        std::wstring dir = PvTempDir();
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
            while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    SetTimer(g_hwnd, TIMER_FILES, 3000, nullptr);  // index files once the app list is done
    StartFolderWatch(g_hwnd);
    AddTray();
    if (settings) OpenSettings();
    else if (!background) ShowLauncher();
    if (firstRun)
        Notify(L"Saerch is ready", L"Press " + g_cfg.hotkeyText + L" to search. Right-click the tray icon for Settings.");

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    ReleaseMutex(mutex);
    return 0;
}
