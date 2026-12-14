// File and folder search: a compact in-memory index of the user's folders, search filters, and
// Everything (voidtools) integration when Everything is running.
#pragma once
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

namespace Files {

// ---- Kinds --------------------------------------------------------------------------------------

struct KindInfo {
    const wchar_t* group;  // section title
    const wchar_t* label;  // singular, shown after the name
    const wchar_t* filter; // name for kind: filters
};

inline KindInfo KindOf(std::wstring_view name, bool isDir, bool startMenu) {
    if (isDir) return {L"Folders", L"Folder", L"folder"};
    size_t dot = name.rfind(L'.');
    std::wstring ext;
    if (dot != std::wstring_view::npos && dot + 1 < name.size())
        for (wchar_t c : name.substr(dot + 1)) ext += (wchar_t)towlower(c);
    struct K {
        const wchar_t* exts[12];
        KindInfo kind;
    };
    static const K kinds[] = {
        {{L"msc", L"cpl"}, {L"System Tools", L"System Tool", L"app"}},
        {{L"pdf"}, {L"PDF Documents", L"PDF Document", L"pdf"}},
        {{L"html", L"htm", L"url", L"mht", L"mhtml", L"website"}, {L"Web Pages", L"Web Page", L"web"}},
        {{L"txt", L"md", L"rtf", L"log", L"ini", L"cfg", L"csv", L"json", L"xml", L"yaml", L"yml"},
         {L"Text Documents", L"Text Document", L"text"}},
        {{L"doc", L"docx", L"odt", L"pages"}, {L"Documents", L"Document", L"doc"}},
        {{L"xls", L"xlsx", L"ods", L"numbers"}, {L"Spreadsheets", L"Spreadsheet", L"sheet"}},
        {{L"ppt", L"pptx", L"odp", L"key"}, {L"Presentations", L"Presentation", L"slides"}},
        {{L"chm", L"hlp"}, {L"Help Files", L"Help File", L"help"}},
        {{L"png", L"jpg", L"jpeg", L"gif", L"bmp", L"ico", L"webp", L"heic", L"tif", L"tiff", L"svg", L"raw"},
         {L"Images", L"Image", L"image"}},
        {{L"mp4", L"mkv", L"avi", L"mov", L"wmv", L"webm", L"m4v"}, {L"Movies", L"Movie", L"video"}},
        {{L"mp3", L"wav", L"flac", L"m4a", L"aac", L"ogg", L"wma"}, {L"Music", L"Audio File", L"audio"}},
        {{L"zip", L"rar", L"7z", L"tar", L"gz", L"iso"}, {L"Archives", L"Archive", L"archive"}},
        {{L"cpp", L"h", L"c", L"cs", L"py", L"js", L"ts", L"java", L"go", L"rs", L"ps1", L"sh"},
         {L"Code", L"Source File", L"code"}},
        {{L"lnk", L"appref-ms"}, {L"Shortcuts", L"Shortcut", L"app"}},
    };
    static const wchar_t* programs[] = {L"exe", L"com", L"bat", L"cmd", L"vbs", L"jar", L"msi"};
    for (auto p : programs)
        if (ext == p) return startMenu ? KindInfo{L"Applications", L"Application", L"app"} : KindInfo{L"Programs", L"Program", L"app"};
    for (auto& k : kinds)
        for (auto e : k.exts)
            if (e && ext == e) {
                if (startMenu && ext == L"lnk") return {L"Applications", L"Application", L"app"};
                return k.kind;
            }
    return {nullptr, nullptr, L"other"};  // caller builds "XYZ Files"
}

// ---- Index --------------------------------------------------------------------------------------

struct Entry {
    uint32_t dir;      // index into dirs
    uint32_t nameOff;  // into names / lower
    uint16_t nameLen;
    bool isDir;
    ULONGLONG size;
    ULONGLONG mtime;   // FILETIME ticks
};

struct Index {
    std::vector<std::wstring> dirs;
    std::wstring names, lower;  // pooled, so 100k files cost a few MB
    std::vector<Entry> entries;
    std::wstring_view Name(const Entry& e) const { return std::wstring_view(names).substr(e.nameOff, e.nameLen); }
    std::wstring_view Lower(const Entry& e) const { return std::wstring_view(lower).substr(e.nameOff, e.nameLen); }
    std::wstring Path(const Entry& e) const { return dirs[e.dir] + L"\\" + std::wstring(Name(e)); }
};

inline std::wstring KnownPath(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) r = p;
    CoTaskMemFree(p);
    return r;
}

inline std::vector<std::wstring> DefaultRoots() {
    std::vector<std::wstring> r;
    for (auto id : {FOLDERID_Desktop, FOLDERID_Documents, FOLDERID_Downloads, FOLDERID_Pictures, FOLDERID_Music,
                    FOLDERID_Videos, FOLDERID_SkyDrive}) {
        std::wstring p = KnownPath(id);
        if (!p.empty()) r.push_back(p);
    }
    return r;
}

inline bool SkipDir(const wchar_t* n) {
    if (n[0] == L'.') return true;  // .git, .vs, .cache ...
    static const wchar_t* skip[] = {L"node_modules", L"AppData", L"$RECYCLE.BIN", L"__pycache__", L"venv",
                                    L"site-packages", L"System Volume Information", L"obj", L"bin\\Debug"};
    for (auto s : skip)
        if (_wcsicmp(n, s) == 0) return true;
    return false;
}

// Walks the roots (skipping roots inside other roots). Runs on a worker thread.
inline void Build(std::vector<std::wstring> roots, Index& ix, size_t cap = 400000) {
    std::sort(roots.begin(), roots.end(), [](const std::wstring& a, const std::wstring& b) { return a.size() < b.size(); });
    std::vector<std::wstring> uniq;
    for (auto& r : roots) {
        bool inside = false;
        for (auto& u : uniq)
            if (r.size() > u.size() && _wcsnicmp(r.c_str(), u.c_str(), u.size()) == 0 && r[u.size()] == L'\\') inside = true;
        if (!inside && GetFileAttributesW(r.c_str()) != INVALID_FILE_ATTRIBUTES) uniq.push_back(r);
    }
    struct Job {
        std::wstring path;
        int depth;
    };
    std::vector<Job> stack;
    for (auto& r : uniq) stack.push_back({r, 0});
    while (!stack.empty() && ix.entries.size() < cap) {
        Job j = std::move(stack.back());
        stack.pop_back();
        uint32_t dirIdx = (uint32_t)ix.dirs.size();
        ix.dirs.push_back(j.path);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW((j.path + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const wchar_t* n = fd.cFileName;
            if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0))) continue;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir && (SkipDir(n) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) continue;
            size_t len = wcslen(n);
            if (len > 0xFFFF) continue;
            Entry e;
            e.dir = dirIdx;
            e.nameOff = (uint32_t)ix.names.size();
            e.nameLen = (uint16_t)len;
            e.isDir = isDir;
            e.size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            e.mtime = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            ix.names.append(n, len);
            std::wstring low(n, len);
            CharLowerBuffW(&low[0], (DWORD)len);
            ix.lower += low;
            ix.entries.push_back(e);
            if (isDir && j.depth < 10) stack.push_back({j.path + L"\\" + n, j.depth + 1});
        } while (FindNextFileW(h, &fd) && ix.entries.size() < cap);
        FindClose(h);
    }
}

// ---- Filters ------------------------------------------------------------------------------------

struct Filter {
    std::wstring name;     // what is left to match against names (lowercase)
    std::wstring kind;     // kind: value (folder, pdf, image, ...)
    std::wstring ext;      // ext: value without the dot
    ULONGLONG minSize = 0, maxSize = ~0ULL;
    ULONGLONG after = 0, before = ~0ULL;  // FILETIME ticks
    std::wstring evDate;   // the same date filter in Everything's syntax ("dm:>=2026-11-25")
    bool any = false;      // a filter was given
};

inline ULONGLONG ParseSize(const std::wstring& s) {
    wchar_t* end = nullptr;
    double v = wcstod(s.c_str(), &end);
    std::wstring u = end ? end : L"";
    double mul = 1;
    if (u == L"k" || u == L"kb") mul = 1024;
    else if (u == L"m" || u == L"mb") mul = 1024.0 * 1024;
    else if (u == L"g" || u == L"gb") mul = 1024.0 * 1024 * 1024;
    return (ULONGLONG)(v * mul);
}

inline ULONGLONG NowTicks() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

// Short kind prefixes ("pdf:", "img:", "docs:" ...) -> canonical kind value, or nullptr if not a prefix.
inline const wchar_t* KindFromPrefix(const std::wstring& lowerKey) {
    static const std::pair<const wchar_t*, const wchar_t*> m[] = {
        {L"pdf", L"pdf"},       {L"doc", L"doc"},       {L"docs", L"doc"},      {L"word", L"doc"},
        {L"xls", L"sheet"},     {L"excel", L"sheet"},   {L"sheet", L"sheet"},   {L"sheets", L"sheet"},
        {L"ppt", L"slides"},    {L"slides", L"slides"}, {L"powerpoint", L"slides"},
        {L"img", L"image"},     {L"image", L"image"},   {L"images", L"image"},  {L"photo", L"image"},
        {L"photos", L"image"},  {L"pic", L"image"},     {L"pics", L"image"},
        {L"video", L"video"},   {L"videos", L"video"},  {L"movie", L"video"},
        {L"audio", L"audio"},   {L"music", L"audio"},   {L"song", L"audio"},
        {L"folder", L"folder"}, {L"folders", L"folder"}, {L"dir", L"folder"},
        {L"code", L"code"},     {L"txt", L"text"},      {L"text", L"text"},
        {L"zip", L"archive"},   {L"archive", L"archive"},
        {L"file", L"file"},     {L"files", L"file"}};
    for (auto& p : m)
        if (lowerKey == p.first) return p.second;
    return nullptr;
}

inline bool IsKindPrefix(const std::wstring& lowerKey) { return KindFromPrefix(lowerKey) != nullptr; }

// Short display label for a kind value (token pill), or nullptr.
inline const wchar_t* KindTitle(const std::wstring& kind) {
    static const std::pair<const wchar_t*, const wchar_t*> m[] = {
        {L"pdf", L"PDF"},          {L"doc", L"Documents"}, {L"sheet", L"Spreadsheets"}, {L"slides", L"Presentations"},
        {L"image", L"Images"},     {L"video", L"Movies"},  {L"audio", L"Music"},       {L"folder", L"Folders"},
        {L"code", L"Code"},        {L"text", L"Text"},     {L"archive", L"Archives"},   {L"file", L"Files"},
        {L"app", L"Apps"}};
    for (auto& p : m)
        if (kind == p.first) return p.second;
    return nullptr;
}

// "report kind:pdf size:>2mb date:week" -> name "report" + filters
inline Filter ParseFilter(const std::wstring& text) {
    Filter f;
    std::wstring word, rest;
    auto flush = [&]() {
        if (word.empty()) return;
        std::wstring w = word;
        for (auto& c : w) c = towlower(c);
        size_t colon = w.find(L':');
        std::wstring key = colon == std::wstring::npos ? L"" : w.substr(0, colon), val = colon == std::wstring::npos ? L"" : w.substr(colon + 1);
        if (key == L"kind" || key == L"type") f.kind = val, f.any = true;
        else if (key == L"ext") {
            while (!val.empty() && val[0] == L'.') val.erase(0, 1);
            f.ext = val, f.any = true;
        } else if (key == L"size" && !val.empty()) {
            f.any = true;
            if (val[0] == L'>') f.minSize = ParseSize(val.substr(1));
            else if (val[0] == L'<') f.maxSize = ParseSize(val.substr(1));
            else {
                ULONGLONG v = ParseSize(val);
                f.minSize = v * 9 / 10, f.maxSize = v * 11 / 10;
            }
        } else if ((key == L"date" || key == L"modified" || key == L"dm") && !val.empty()) {
            f.any = true;
            ULONGLONG day = 864000000000ULL, now = NowTicks();
            SYSTEMTIME lt;
            GetLocalTime(&lt);
            ULONGLONG sinceMidnight = (ULONGLONG)(lt.wHour * 3600 + lt.wMinute * 60 + lt.wSecond) * 10000000ULL;
            // Everything wants local calendar dates: "dm:>=YYYY-MM-DD".
            auto localDate = [](int daysBack) {
                SYSTEMTIME st;
                GetLocalTime(&st);
                FILETIME ft;
                SystemTimeToFileTime(&st, &ft);
                ULONGLONG t = (((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - (ULONGLONG)daysBack * 864000000000ULL;
                ft.dwLowDateTime = (DWORD)t, ft.dwHighDateTime = (DWORD)(t >> 32);
                FileTimeToSystemTime(&ft, &st);
                wchar_t b[16];
                swprintf(b, 16, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
                return std::wstring(b);
            };
            if (val == L"today") f.after = now - sinceMidnight, f.evDate = L"dm:today";
            else if (val == L"yesterday")
                f.after = now - sinceMidnight - day, f.before = now - sinceMidnight, f.evDate = L"dm:yesterday";
            else if (val == L"week" || val == L"thisweek") f.after = now - 7 * day, f.evDate = L"dm:>=" + localDate(7);
            else if (val == L"month" || val == L"thismonth") f.after = now - 30 * day, f.evDate = L"dm:>=" + localDate(30);
            else if (val == L"year" || val == L"thisyear") f.after = now - 365 * day, f.evDate = L"dm:>=" + localDate(365);
            else {
                bool gt = val[0] == L'>', lt2 = val[0] == L'<';
                std::wstring d = (gt || lt2) ? val.substr(1) : val;
                int y = 0, m = 0, dd = 0;
                if (swscanf(d.c_str(), L"%d-%d-%d", &y, &m, &dd) == 3) {
                    wchar_t b[24];
                    swprintf(b, 24, L"dm:%ls%04d-%02d-%02d", gt ? L">" : lt2 ? L"<" : L"", y, m, dd);
                    f.evDate = b;
                    SYSTEMTIME st = {};
                    st.wYear = (WORD)y, st.wMonth = (WORD)m, st.wDay = (WORD)dd;
                    FILETIME ft;
                    if (SystemTimeToFileTime(&st, &ft)) {
                        ULONGLONG t = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
                        if (gt) f.after = t;
                        else if (lt2) f.before = t;
                        else f.after = t, f.before = t + day;
                    }
                }
            }
        } else if (colon != std::wstring::npos && IsKindPrefix(key)) {
            // "pdf:invoice" / "pdf:" -> kind pdf (+ "invoice" stays a name word)
            f.kind = KindFromPrefix(key), f.any = true;
            if (!val.empty()) {
                if (!rest.empty()) rest += L' ';
                rest += val;
            }
        } else {
            if (!rest.empty()) rest += L' ';
            rest += w;
        }
        word.clear();
    };
    for (wchar_t c : text) {
        if (c == L' ' || c == L'\t') flush();
        else word += c;
    }
    flush();
    f.name = rest;
    return f;
}

// Spotlight-style plain English for dates: "report from last week" -> "report date:week",
// "photos from yesterday" -> "kind:image date:yesterday". The date phrase must end the text and
// follow "from", "modified", "edited", "changed" or "since", so ordinary searches are untouched.
// Returns "" when the text has no such phrase.
inline std::wstring Natural(const std::wstring& text) {
    std::vector<std::wstring> w;
    {
        std::wstring cur;
        for (wchar_t c : text + L" ") {
            if (c == L' ' || c == L'\t') {
                if (!cur.empty()) w.push_back(cur), cur.clear();
            } else cur += (wchar_t)towlower(c);
        }
    }
    if (w.size() < 3) return L"";
    static const std::pair<std::vector<std::wstring>, const wchar_t*> dates[] = {
        {{L"today"}, L"today"},          {{L"yesterday"}, L"yesterday"},
        {{L"this", L"week"}, L"week"},   {{L"last", L"week"}, L"week"},   {{L"past", L"week"}, L"week"},
        {{L"this", L"month"}, L"month"}, {{L"last", L"month"}, L"month"}, {{L"past", L"month"}, L"month"},
        {{L"this", L"year"}, L"year"},   {{L"last", L"year"}, L"year"},   {{L"past", L"year"}, L"year"},
    };
    const wchar_t* date = nullptr;
    size_t cut = 0;  // index of the intro word
    for (auto& d : dates) {
        size_t n = d.first.size();
        if (w.size() < n + 2) continue;
        if (!std::equal(d.first.begin(), d.first.end(), w.end() - n)) continue;
        const std::wstring& intro = w[w.size() - n - 1];
        if (intro == L"from" || intro == L"modified" || intro == L"edited" || intro == L"changed" || intro == L"since") {
            date = d.second;
            cut = w.size() - n - 1;
            break;
        }
    }
    if (!date) return L"";
    static const std::pair<const wchar_t*, const wchar_t*> kinds[] = {
        {L"documents", L"doc"},      {L"document", L"doc"},    {L"docs", L"doc"},       {L"pdfs", L"pdf"},
        {L"pdf", L"pdf"},            {L"images", L"image"},    {L"photos", L"image"},   {L"pictures", L"image"},
        {L"pics", L"image"},         {L"screenshots", L"image"}, {L"videos", L"video"}, {L"movies", L"video"},
        {L"spreadsheets", L"sheet"}, {L"sheets", L"sheet"},    {L"presentations", L"slides"}, {L"slides", L"slides"},
        {L"music", L"audio"},        {L"songs", L"audio"},     {L"folders", L"folder"}, {L"files", L"file"},
    };
    std::wstring out;
    size_t start = 0;
    for (auto& k : kinds)
        if (w[0] == k.first) {
            out = std::wstring(L"kind:") + k.second;
            start = 1;
            break;
        }
    for (size_t i = start; i < cut; i++) out += (out.empty() ? L"" : L" ") + w[i];
    return out + L" date:" + date;
}

inline bool PassesFilter(const Filter& f, std::wstring_view lowerName, bool isDir, ULONGLONG size, ULONGLONG mtime) {
    if (!f.ext.empty()) {
        if (isDir || lowerName.size() <= f.ext.size() + 1) return false;
        if (lowerName.substr(lowerName.size() - f.ext.size()) != f.ext || lowerName[lowerName.size() - f.ext.size() - 1] != L'.')
            return false;
    }
    if (!f.kind.empty()) {
        KindInfo k = KindOf(lowerName, isDir, false);
        std::wstring want = f.kind;
        if (want == L"folders" || want == L"dir") want = L"folder";
        if (want == L"photo" || want == L"picture" || want == L"pic") want = L"image";
        if (want == L"movie" || want == L"film") want = L"video";
        if (want == L"music" || want == L"song") want = L"audio";
        if (want == L"document" || want == L"word") want = L"doc";
        if (want == L"file") {
            if (isDir) return false;
        } else if (want != k.filter) return false;
    }
    if (!isDir && (size < f.minSize || size > f.maxSize)) return false;
    if (mtime < f.after || mtime >= f.before) return false;
    return true;
}

// Scores a lowercase name against lowercase query words: prefix > word start > substring.
inline int ScoreName(std::wstring_view name, const std::vector<std::wstring>& words) {
    int worst = 1000;
    for (auto& w : words) {
        size_t at = name.find(w);
        if (at == std::wstring_view::npos) return 0;
        int s = 600 - (int)std::min<size_t>(at, 60);
        if (at == 0) s = 900;
        else {
            for (size_t p = at; p != std::wstring_view::npos; p = name.find(w, p + 1))
                if (p > 0 && !iswalnum(name[p - 1])) {
                    s = 800;
                    break;
                }
        }
        worst = std::min(worst, s);
    }
    // Exact name (ignoring extension) is best.
    if (words.size() == 1) {
        size_t dot = name.rfind(L'.');
        std::wstring_view stem = dot == std::wstring_view::npos ? name : name.substr(0, dot);
        if (stem == words[0]) worst = 980;
    }
    return worst;
}

// ---- Everything (voidtools) IPC -------------------------------------------------------------------
// When Everything is running, file results come from it instead of the built-in index.

#pragma pack(push, 1)
struct EvQuery2 {
    DWORD reply_hwnd;
    DWORD reply_copydata_message;
    DWORD search_flags;
    DWORD offset;
    DWORD max_results;
    DWORD request_flags;
    DWORD sort_type;
    // followed by the search text (wide, null-terminated)
};
struct EvList2 {
    DWORD totitems, numitems, offset, request_flags, sort_type;
};
struct EvItem2 {
    DWORD flags, data_offset;
};
#pragma pack(pop)

enum : DWORD {
    EV_COPYDATA_QUERY2W = 18,
    EV_REQUEST_NAME = 0x1,
    EV_REQUEST_PATH = 0x2,
    EV_REQUEST_SIZE = 0x10,
    EV_REQUEST_DATE_MODIFIED = 0x40,
    EV_ITEM_FOLDER = 0x1,
    EV_SORT_DATE_MODIFIED_DESC = 14,
    EV_SORT_NAME_ASC = 1,
    EV_REPLY_BASE = 0x53450000,  // our own reply ids: base + a sequence number (low 16 bits)
};

inline HWND EverythingWindow() { return FindWindowW(L"EVERYTHING_TASKBAR_NOTIFICATION", nullptr); }

// Translates our filters to Everything's search syntax. `hideSystem` leaves out Windows, program
// folders, AppData and the Recycle Bin; `scope`, when not empty, limits the search to those folders.
inline std::wstring EverythingSearch(const Filter& f, bool hideSystem = false, const std::vector<std::wstring>& scope = {}) {
    std::wstring s = f.name;
    if (!f.ext.empty()) s += L" ext:" + f.ext;
    if (f.kind == L"folder" || f.kind == L"folders") s += L" folder:";
    else if (f.kind == L"file") s += L" file:";
    else if (!f.kind.empty()) {
        static const std::pair<const wchar_t*, const wchar_t*> m[] = {
            {L"pdf", L"ext:pdf"}, {L"image", L"pic:"}, {L"photo", L"pic:"}, {L"video", L"video:"},
            {L"audio", L"audio:"}, {L"music", L"audio:"}, {L"doc", L"doc:"}, {L"archive", L"zip:"},
            {L"app", L"exe:"}, {L"sheet", L"ext:xls;xlsx;ods"}, {L"slides", L"ext:ppt;pptx;odp"},
            {L"code", L"ext:cpp;h;c;cs;py;js;ts;java;go;rs;ps1;sh"}, {L"text", L"ext:txt;md;rtf;log"}};
        for (auto& p : m)
            if (f.kind == p.first) s += std::wstring(L" ") + p.second;
    }
    if (f.minSize) s += L" size:>" + std::to_wstring(f.minSize);
    if (f.maxSize != ~0ULL) s += L" size:<" + std::to_wstring(f.maxSize);
    if (!f.evDate.empty()) s += L" " + f.evDate;
    if (hideSystem) {
        wchar_t win[MAX_PATH] = L"C:\\Windows";
        GetWindowsDirectoryW(win, MAX_PATH);
        s += L" !\"" + std::wstring(win) + L"\\\"";
        s += LR"( !\AppData\ !\$Recycle.Bin\ !"\System Volume Information\" !\Windows.old\ !\$WinREAgent\)";
        s += LR"( !"\Program Files\" !"\Program Files (x86)\" !\ProgramData\ !\node_modules\ !\.git\ !\Config.Msi\)";
    }
    if (!scope.empty()) {
        std::wstring any;
        for (auto& r : scope) {
            if (r.empty()) continue;
            std::wstring p = r;
            if (p.back() != L'\\') p += L'\\';
            any += (any.empty() ? L"\"" : L"|\"") + p + L"\"";
        }
        if (!any.empty()) s += L" <" + any + L">";
    }
    return s;
}

inline bool EverythingQuery(HWND ev, HWND reply, const std::wstring& search, DWORD max, bool newestFirst, DWORD replyId) {
    std::vector<BYTE> buf(sizeof(EvQuery2) + (search.size() + 1) * sizeof(wchar_t));
    auto* q = (EvQuery2*)buf.data();
    q->reply_hwnd = (DWORD)(ULONG_PTR)reply;
    q->reply_copydata_message = replyId;
    q->search_flags = 0;
    q->offset = 0;
    q->max_results = max;
    q->request_flags = EV_REQUEST_NAME | EV_REQUEST_PATH | EV_REQUEST_SIZE | EV_REQUEST_DATE_MODIFIED;
    q->sort_type = newestFirst ? EV_SORT_DATE_MODIFIED_DESC : EV_SORT_NAME_ASC;
    memcpy(buf.data() + sizeof(EvQuery2), search.c_str(), (search.size() + 1) * sizeof(wchar_t));
    COPYDATASTRUCT cds = {EV_COPYDATA_QUERY2W, (DWORD)buf.size(), buf.data()};
    return SendMessageTimeoutW(ev, WM_COPYDATA, (WPARAM)reply, (LPARAM)&cds, SMTO_ABORTIFHUNG, 300, nullptr) != 0;
}

struct EvItem {
    std::wstring name, path;
    bool isDir;
    ULONGLONG size, mtime;
};

// Parses the WM_COPYDATA reply; `id` is the reply id the query was sent with.
inline bool EverythingParse(const COPYDATASTRUCT* cds, std::vector<EvItem>& out, DWORD& id) {
    if (!cds || (cds->dwData & 0xFFFF0000) != EV_REPLY_BASE || cds->cbData < sizeof(EvList2)) return false;
    id = (DWORD)cds->dwData;
    const BYTE* base = (const BYTE*)cds->lpData;
    const BYTE* endp = base + cds->cbData;
    auto* list = (const EvList2*)base;
    auto* items = (const EvItem2*)(base + sizeof(EvList2));
    if ((const BYTE*)(items + list->numitems) > endp) return false;
    for (DWORD i = 0; i < list->numitems; i++) {
        const BYTE* p = base + items[i].data_offset;
        EvItem it;
        it.isDir = (items[i].flags & EV_ITEM_FOLDER) != 0;
        auto readStr = [&](std::wstring& s) {
            if (p + 4 > endp) return false;
            DWORD len = *(const DWORD*)p;
            p += 4;
            if (p + (len + 1) * 2 > endp) return false;
            s.assign((const wchar_t*)p, len);
            p += (len + 1) * 2;
            return true;
        };
        if (!readStr(it.name) || !readStr(it.path)) return false;
        if (p + 16 > endp) return false;
        it.size = *(const ULONGLONG*)p;
        p += 8;
        it.mtime = *(const ULONGLONG*)p;
        out.push_back(std::move(it));
    }
    return true;
}

}  // namespace Files
