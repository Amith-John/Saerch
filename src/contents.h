// Search inside files with the Windows Search index (the one File Explorer's search box uses).
// Windows keeps the index up to date in the background; a query is a SQL statement sent over
// OLE DB to the "Search.CollatorDSO" provider built into Windows, so nothing extra is installed.
// Queries run on a worker thread and usually answer in tens of milliseconds.
#pragma once
#include <windows.h>
#include <oledb.h>
#include <oledberr.h>

#include <cstddef>
#include <string>
#include <vector>

namespace Contents {

struct Hit {
    std::wstring path, name;
    ULONGLONG mtime = 0;  // FILETIME ticks (UTC)
};

// Is the Windows Search service running? Without it the index can't be queried.
inline bool ServiceRunning() {
    bool on = false;
    if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE svc = OpenServiceW(scm, L"WSearch", SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS st = {};
            if (QueryServiceStatus(svc, &st)) on = st.dwCurrentState == SERVICE_RUNNING;
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    return on;
}

// Keeps letters, digits and a few joiners; quotes, wildcards and brackets would change the query.
inline std::wstring CleanWord(const std::wstring& w) {
    std::wstring o;
    for (wchar_t c : w)
        if (iswalnum(c) || c == L'-' || c == L'_' || c == L'.' || c == L'@' || c > 127) o += c;
    while (!o.empty() && (o.back() == L'.' || o.back() == L'-')) o.pop_back();
    return o;
}

inline std::wstring SqlDate(ULONGLONG ticks) {
    FILETIME ft = {(DWORD)ticks, (DWORD)(ticks >> 32)};
    SYSTEMTIME st;
    FileTimeToSystemTime(&ft, &st);
    wchar_t b[32];
    swprintf(b, 32, L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

// How a typed word must match. Every word but the last must appear whole ("no" must not match
// "node"); the last may still be half typed, so it matches as a prefix once it has 3 letters.
inline bool PrefixWord(size_t i, size_t count, const std::wstring& w) { return i + 1 == count && w.size() >= 3; }

// Folders full of tool and program files nobody means when they search their documents.
inline const wchar_t* const kSkipDirs[] = {L"node_modules", L".git", L"AppData", L"site-packages", L".venv", L"__pycache__", L".cache"};

// True when a path goes through one of kSkipDirs.
inline bool SkippedPath(const std::wstring& path) {
    for (const wchar_t* d : kSkipDirs) {
        size_t n = wcslen(d);
        for (size_t at = 0; (at = path.find(L'\\', at)) != std::wstring::npos; at++)
            if (_wcsnicmp(path.c_str() + at + 1, d, n) == 0 && (path[at + 1 + n] == L'\\' || path[at + 1 + n] == 0))
                return true;
    }
    return false;
}

struct Request {
    std::vector<std::wstring> words;   // every word must appear in the file's text (see PrefixWord)
    std::vector<std::wstring> scopes;  // folders to look in
    ULONGLONG after = 0, before = ~0ULL;
    std::wstring ext;                  // "pdf"
    std::wstring kind;                 // Files::Filter kind ("doc", "image", ...)
    int top = 20;
};

// The SQL for a request, or "" when there is nothing to search for.
inline std::wstring BuildSql(const Request& r) {
    std::vector<std::wstring> words;
    for (auto& w : r.words) {
        std::wstring c = CleanWord(w);
        if (!c.empty()) words.push_back(c);
    }
    std::wstring terms;
    for (size_t i = 0; i < words.size(); i++) {
        if (!terms.empty()) terms += L" AND ";
        terms += L"\"" + words[i] + (PrefixWord(i, words.size(), words[i]) ? L"*\"" : L"\"");
    }
    if (terms.empty()) return L"";
    std::wstring sql = L"SELECT TOP " + std::to_wstring(r.top) +
                       L" System.ItemPathDisplay, System.ItemNameDisplay, System.DateModified FROM SystemIndex WHERE "
                       L"CONTAINS(System.Search.Contents, '" + terms + L"')";
    std::wstring scope;
    for (auto s : r.scopes) {
        if (s.empty()) continue;
        for (auto& c : s)
            if (c == L'\\') c = L'/';
        std::wstring q;
        for (wchar_t c : s) q += c == L'\'' ? std::wstring(L"''") : std::wstring(1, c);
        scope += (scope.empty() ? L"" : L" OR ") + std::wstring(L"SCOPE='file:") + q + L"'";
    }
    if (!scope.empty()) sql += L" AND (" + scope + L")";
    for (const wchar_t* d : kSkipDirs) sql += L" AND NOT System.ItemPathDisplay LIKE '%\\" + std::wstring(d) + L"\\%'";
    if (r.after) sql += L" AND System.DateModified >= '" + SqlDate(r.after) + L"'";
    if (r.before != ~0ULL) sql += L" AND System.DateModified < '" + SqlDate(r.before) + L"'";
    std::wstring ext = CleanWord(r.ext);
    if (!ext.empty()) sql += L" AND System.FileExtension = '." + ext + L"'";
    const std::wstring& k = r.kind;
    if (k == L"pdf") sql += L" AND System.FileExtension = '.pdf'";
    else if (k == L"doc") sql += L" AND System.Kind = 'document'";
    else if (k == L"image") sql += L" AND System.Kind = 'picture'";
    else if (k == L"video") sql += L" AND System.Kind = 'video'";
    else if (k == L"audio") sql += L" AND System.Kind = 'music'";
    else if (k == L"sheet") sql += L" AND (System.FileExtension = '.xlsx' OR System.FileExtension = '.xls' OR System.FileExtension = '.ods' OR System.FileExtension = '.csv')";
    else if (k == L"slides") sql += L" AND (System.FileExtension = '.pptx' OR System.FileExtension = '.ppt' OR System.FileExtension = '.odp')";
    else if (k == L"text") sql += L" AND (System.FileExtension = '.txt' OR System.FileExtension = '.md' OR System.FileExtension = '.rtf' OR System.FileExtension = '.log')";
    else if (!k.empty() && k != L"file") return L"";  // folders, apps, archives: nothing to read inside
    sql += L" ORDER BY System.Search.Rank DESC";
    return sql;
}

// Runs the SQL against the index. Call on a worker thread (it initialises COM for itself).
inline bool Query(const std::wstring& sql, std::vector<Hit>& out) {
    static const GUID kDbGuidDefault = {0xc8b521fb, 0x5cf3, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    IDBInitialize* init = nullptr;
    IDBCreateSession* session = nullptr;
    IDBCreateCommand* create = nullptr;
    ICommandText* cmd = nullptr;
    IRowset* rows = nullptr;
    IAccessor* acc = nullptr;
    HACCESSOR ha = 0;
    CLSID clsid;
    struct Row {
        DBSTATUS st[3];
        VARIANT v[3];
    };
    DBBINDING b[3] = {};
    for (int i = 0; i < 3; i++) {
        b[i].iOrdinal = (DBORDINAL)(i + 1);
        b[i].obValue = offsetof(Row, v) + i * sizeof(VARIANT);
        b[i].obStatus = offsetof(Row, st) + i * sizeof(DBSTATUS);
        b[i].dwPart = DBPART_VALUE | DBPART_STATUS;
        b[i].dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        b[i].eParamIO = DBPARAMIO_NOTPARAM;
        b[i].cbMaxLen = sizeof(VARIANT);
        b[i].wType = DBTYPE_VARIANT;
    }
    if (SUCCEEDED(CLSIDFromProgID(L"Search.CollatorDSO", &clsid)) &&
        SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IDBInitialize, (void**)&init)) &&
        SUCCEEDED(init->Initialize()) && SUCCEEDED(init->QueryInterface(IID_IDBCreateSession, (void**)&session)) &&
        SUCCEEDED(session->CreateSession(nullptr, IID_IDBCreateCommand, (IUnknown**)&create)) &&
        SUCCEEDED(create->CreateCommand(nullptr, IID_ICommandText, (IUnknown**)&cmd)) &&
        SUCCEEDED(cmd->SetCommandText(kDbGuidDefault, sql.c_str())) &&
        SUCCEEDED(cmd->Execute(nullptr, IID_IRowset, nullptr, nullptr, (IUnknown**)&rows)) && rows &&
        SUCCEEDED(rows->QueryInterface(IID_IAccessor, (void**)&acc)) &&
        SUCCEEDED(acc->CreateAccessor(DBACCESSOR_ROWDATA, 3, b, sizeof(Row), &ha, nullptr))) {
        ok = true;
        HROW handles[32];
        for (;;) {
            HROW* ph = handles;
            DBCOUNTITEM got = 0;
            HRESULT hr = rows->GetNextRows(DB_NULL_HCHAPTER, 0, 32, &got, &ph);
            if (FAILED(hr) || !got) break;
            for (DBCOUNTITEM k = 0; k < got; k++) {
                Row row;
                for (int i = 0; i < 3; i++) VariantInit(&row.v[i]), row.st[i] = DBSTATUS_E_UNAVAILABLE;
                if (SUCCEEDED(rows->GetData(handles[k], ha, &row))) {
                    Hit h;
                    if (row.st[0] == DBSTATUS_S_OK && row.v[0].vt == VT_BSTR && row.v[0].bstrVal) h.path = row.v[0].bstrVal;
                    if (row.st[1] == DBSTATUS_S_OK && row.v[1].vt == VT_BSTR && row.v[1].bstrVal) h.name = row.v[1].bstrVal;
                    if (row.st[2] == DBSTATUS_S_OK && row.v[2].vt == VT_DATE) {
                        SYSTEMTIME st;
                        FILETIME ft;
                        if (VariantTimeToSystemTime(row.v[2].date, &st) && SystemTimeToFileTime(&st, &ft))
                            h.mtime = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
                    }
                    if (!h.path.empty()) {
                        if (h.name.empty()) h.name = h.path.substr(h.path.find_last_of(L"\\/") + 1);
                        out.push_back(std::move(h));
                    }
                }
                for (int i = 0; i < 3; i++) VariantClear(&row.v[i]);
            }
            rows->ReleaseRows(got, handles, nullptr, nullptr, nullptr);
            if (hr == DB_S_ENDOFROWSET) break;
        }
    }
    if (acc) {
        if (ha) acc->ReleaseAccessor(ha, nullptr);
        acc->Release();
    }
    if (rows) rows->Release();
    if (cmd) cmd->Release();
    if (create) create->Release();
    if (session) session->Release();
    if (init) init->Release();
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

}  // namespace Contents
