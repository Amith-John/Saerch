// Browser bookmarks from Chromium browsers (Chrome, Edge, Brave). Each profile keeps them in a
// plain JSON file named "Bookmarks"; it is read on a worker thread and again only when it changes.
#pragma once
#include <windows.h>

#include <string>
#include <unordered_set>
#include <vector>

#include "net.h"  // Net::ParseJson

namespace Bookmarks {

struct Item {
    std::wstring title, url;
    std::wstring browser;  // "Chrome", "Edge", "Brave"
    std::wstring folder;   // the folder it sits in ("Bookmarks bar", "Work")
};

struct Source {
    std::wstring path;
    std::wstring browser;
    ULONGLONG mtime = 0;
};

// Every profile's Bookmarks file, with its last-write time (0 when missing).
inline std::vector<Source> FindSources() {
    std::vector<Source> out;
    wchar_t base[MAX_PATH];
    if (!ExpandEnvironmentStringsW(L"%LOCALAPPDATA%", base, MAX_PATH)) return out;
    static const std::pair<const wchar_t*, const wchar_t*> browsers[] = {
        {L"\\Google\\Chrome\\User Data", L"Chrome"},
        {L"\\Microsoft\\Edge\\User Data", L"Edge"},
        {L"\\BraveSoftware\\Brave-Browser\\User Data", L"Brave"},
    };
    for (auto& b : browsers) {
        std::wstring root = std::wstring(base) + b.first;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            std::wstring dir = fd.cFileName;
            if (dir != L"Default" && dir.rfind(L"Profile ", 0) != 0) continue;
            Source s;
            s.path = root + L"\\" + dir + L"\\Bookmarks";
            s.browser = b.second;
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (!GetFileAttributesExW(s.path.c_str(), GetFileExInfoStandard, &a)) continue;
            s.mtime = ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
            out.push_back(std::move(s));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

// A fingerprint of the sources; when it changes, the bookmarks are read again.
inline std::wstring Stamp(const std::vector<Source>& src) {
    std::wstring s;
    for (auto& x : src) s += x.path + L"|" + std::to_wstring(x.mtime) + L";";
    return s;
}

inline void Walk(const Net::Json& node, const std::wstring& folder, const std::wstring& browser, std::vector<Item>& out) {
    const Net::Json& type = node[L"type"];
    if (type.type == Net::Json::String && type.str == L"url") {
        Item it;
        it.title = node[L"name"].str;
        it.url = node[L"url"].str;
        it.browser = browser;
        it.folder = folder;
        // Only web pages; javascript: bookmarklets would run code if opened from here.
        if (it.url.rfind(L"http://", 0) == 0 || it.url.rfind(L"https://", 0) == 0) out.push_back(std::move(it));
        return;
    }
    const Net::Json& kids = node[L"children"];
    std::wstring name = node[L"name"].str;
    for (size_t i = 0; i < kids.size(); i++) Walk(kids[i], name.empty() ? folder : name, browser, out);
}

// Reads every source; the same URL saved in several places or browsers is listed once.
inline std::vector<Item> Load(const std::vector<Source>& src) {
    std::vector<Item> out;
    for (auto& s : src) {
        HANDLE f = CreateFileW(s.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER size = {};
        GetFileSizeEx(f, &size);
        if (size.QuadPart <= 0 || size.QuadPart > 64LL * 1024 * 1024) {
            CloseHandle(f);
            continue;
        }
        std::string body((size_t)size.QuadPart, '\0');
        DWORD rd = 0;
        ReadFile(f, &body[0], (DWORD)body.size(), &rd, nullptr);
        CloseHandle(f);
        body.resize(rd);
        Net::Json doc;
        if (!Net::ParseJson(body, doc)) continue;
        const Net::Json& roots = doc[L"roots"];
        for (auto& kv : roots.obj) Walk(kv.second, L"", s.browser, out);
    }
    std::vector<Item> uniq;
    std::unordered_set<std::wstring> seen;
    for (auto& it : out)
        if (seen.insert(it.url).second) uniq.push_back(std::move(it));
    return uniq;
}

// "https://www.github.com/foo" -> "github.com"
inline std::wstring Host(const std::wstring& url) {
    size_t s = url.find(L"://");
    s = s == std::wstring::npos ? 0 : s + 3;
    size_t e = url.find_first_of(L"/?#:", s);
    std::wstring h = url.substr(s, e == std::wstring::npos ? std::wstring::npos : e - s);
    if (h.rfind(L"www.", 0) == 0) h.erase(0, 4);
    return h;
}

}  // namespace Bookmarks
