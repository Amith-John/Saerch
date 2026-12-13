// Clipboard history: the text you copy, newest first, kept for a set time.
// Windows tells the bar's window about each change (AddClipboardFormatListener), so nothing polls.
// Copies that apps mark as private (password managers) are never stored.
#pragma once
#include <windows.h>

#include <deque>
#include <string>
#include <vector>

namespace Clip {

struct Entry {
    std::wstring text;
    long long at = 0;              // when it was copied, Unix seconds
    mutable std::wstring folded;   // lowercase search copy, filled in by the bar the first time it searches
};

inline long long NowSec() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULONGLONG t = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (long long)(t / 10000000ULL) - 11644473600LL;
}

// Retention choices, in seconds (index = the setting: Off, 30 min, 8 hours, 7 days).
inline long long RetentionSecs(int choice) {
    static const long long s[] = {0, 30 * 60, 8 * 3600, 7 * 24 * 3600};
    return choice >= 0 && choice < 4 ? s[choice] : 0;
}

static const size_t kMaxEntries = 100;
static const size_t kMaxChars = 64 * 1024;

// True when the app that copied asked clipboard monitors to leave this copy alone.
inline bool IsPrivate() {
    static const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static const UINT ignore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
    static const UINT canInclude = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    if (IsClipboardFormatAvailable(exclude) || IsClipboardFormatAvailable(ignore)) return true;
    if (IsClipboardFormatAvailable(canInclude)) {
        // A DWORD 0 means "keep out of clipboard history" (Windows' own Win+V honours it too).
        if (HANDLE h = GetClipboardData(canInclude)) {
            if (auto* p = (const DWORD*)GlobalLock(h)) {
                bool no = GlobalSize(h) >= sizeof(DWORD) && *p == 0;
                GlobalUnlock(h);
                if (no) return true;
            }
        }
    }
    return false;
}

// Reads the clipboard's text if it may be stored. Returns false when the clipboard is busy
// (another app has it open), so the caller can try again a moment later.
inline bool ReadForHistory(HWND hwnd, std::wstring& out, bool& skip) {
    out.clear();
    skip = false;
    if (!OpenClipboard(hwnd)) return false;
    if (IsPrivate() || !IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        skip = true;
    } else if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(h)) {
            size_t cap = GlobalSize(h) / sizeof(wchar_t), n = 0;
            while (n < cap && p[n]) n++;
            if (n > kMaxChars) skip = true;  // too big to be useful in a list; leave it out
            else out.assign(p, n);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    // Whitespace-only copies aren't worth a row.
    if (out.find_first_not_of(L" \t\r\n") == std::wstring::npos) skip = true;
    return true;
}

class History {
  public:
    const std::deque<Entry>& Items() const { return items_; }

    // Newest first; copying something already in the list moves it to the top.
    void Add(const std::wstring& text, long long now) {
        for (auto it = items_.begin(); it != items_.end(); ++it)
            if (it->text == text) {
                items_.erase(it);
                break;
            }
        items_.push_front({text, now});
        while (items_.size() > kMaxEntries) items_.pop_back();
        dirty_ = true;
    }
    void Remove(const std::wstring& text) {
        for (auto it = items_.begin(); it != items_.end(); ++it)
            if (it->text == text) {
                items_.erase(it);
                dirty_ = true;
                return;
            }
    }
    void Clear() {
        if (!items_.empty()) dirty_ = true;
        items_.clear();
    }
    // Drops entries older than the retention time (0 = keep nothing).
    void Prune(long long retention, long long now) {
        while (!items_.empty() && (retention <= 0 || now - items_.back().at > retention)) {
            items_.pop_back();
            dirty_ = true;
        }
    }
    bool Dirty() const { return dirty_; }

    // One entry per line: "<unix seconds>\t<text>", with \\, \t, \r and \n escaped. UTF-8.
    void Save(const std::wstring& path) {
        dirty_ = false;
        if (items_.empty()) {
            DeleteFileW(path.c_str());
            return;
        }
        std::wstring all;
        for (auto& e : items_) {
            all += std::to_wstring(e.at) + L"\t";
            for (wchar_t c : e.text) {
                if (c == L'\\') all += L"\\\\";
                else if (c == L'\t') all += L"\\t";
                else if (c == L'\r') all += L"\\r";
                else if (c == L'\n') all += L"\\n";
                else all += c;
            }
            all += L"\n";
        }
        int n = WideCharToMultiByte(CP_UTF8, 0, all.c_str(), (int)all.size(), nullptr, 0, nullptr, nullptr);
        std::string u(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, all.c_str(), (int)all.size(), &u[0], n, nullptr, nullptr);
        std::wstring tmp = path + L".tmp";
        HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD w = 0;
        BOOL ok = WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr);
        CloseHandle(f);
        if (ok) MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        else DeleteFileW(tmp.c_str());
    }

    void Load(const std::wstring& path) {
        items_.clear();
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD size = GetFileSize(f, nullptr), rd = 0;
        std::string u(size, '\0');
        if (size) ReadFile(f, &u[0], size, &rd, nullptr);
        CloseHandle(f);
        u.resize(rd);
        int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), nullptr, 0);
        std::wstring all(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), &all[0], n);
        size_t pos = 0;
        while (pos < all.size() && items_.size() < kMaxEntries) {
            size_t eol = all.find(L'\n', pos);
            if (eol == std::wstring::npos) eol = all.size();
            size_t tab = all.find(L'\t', pos);
            if (tab != std::wstring::npos && tab < eol) {
                Entry e;
                e.at = _wtoi64(all.substr(pos, tab - pos).c_str());
                for (size_t i = tab + 1; i < eol; i++) {
                    wchar_t c = all[i];
                    if (c == L'\\' && i + 1 < eol) {
                        wchar_t d = all[++i];
                        e.text += d == L't' ? L'\t' : d == L'r' ? L'\r' : d == L'n' ? L'\n' : d;
                    } else e.text += c;
                }
                if (!e.text.empty()) items_.push_back(std::move(e));
            }
            pos = eol + 1;
        }
        dirty_ = false;
    }

  private:
    std::deque<Entry> items_;
    bool dirty_ = false;
};

// One line for the list: whitespace runs collapsed, cut to `max` characters.
inline std::wstring OneLine(const std::wstring& s, size_t max = 160) {
    std::wstring o;
    bool space = false;
    for (wchar_t c : s) {
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
            space = !o.empty();
            continue;
        }
        if (space) o += L' ';
        space = false;
        o += c;
        if (o.size() >= max) {
            o += L"…";
            break;
        }
    }
    return o;
}

// "just now", "5 min ago", "3 h ago", "2 days ago"
inline std::wstring Ago(long long at, long long now) {
    long long d = now - at;
    if (d < 60) return L"Just now";
    if (d < 3600) return std::to_wstring(d / 60) + L" min ago";
    if (d < 86400) return std::to_wstring(d / 3600) + L" h ago";
    long long days = d / 86400;
    return std::to_wstring(days) + (days == 1 ? L" day ago" : L" days ago");
}

}  // namespace Clip
