// Small HTTPS GET (WinHTTP) and a minimal JSON reader, for the online quick answers.
#pragma once
#include <windows.h>
#include <winhttp.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Net {

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

// Blocking GET; call it from a worker thread. Returns false on any failure or non-200 status.
inline bool HttpGet(const std::wstring& url, std::string& body, DWORD timeoutMs = 5000) {
    URL_COMPONENTS uc = {sizeof(uc)};
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    wchar_t extra[2048] = {};
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    std::wstring object = std::wstring(path) + extra;
    bool ok = false;
    HINTERNET s = WinHttpOpen(L"Saerch/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, (int)timeoutMs, (int)timeoutMs, (int)timeoutMs, (int)timeoutMs);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : nullptr;
    if (r && WinHttpSendRequest(r, L"Accept: application/json\r\n", (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &sz, WINHTTP_NO_HEADER_INDEX);
        body.clear();
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(r, &avail) || !avail) break;
            std::string buf(avail, '\0');
            DWORD got = 0;
            if (!WinHttpReadData(r, &buf[0], avail, &got) || !got) break;
            body.append(buf.data(), got);
            if (body.size() > 4 * 1024 * 1024) break;
        }
        ok = status == 200 && !body.empty();
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

// ---- JSON --------------------------------------------------------------------------------------

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0;
    std::wstring str;
    std::vector<Json> arr;
    std::vector<std::pair<std::wstring, Json>> obj;

    const Json& operator[](const wchar_t* key) const {
        static const Json none;
        if (type == Object)
            for (auto& kv : obj)
                if (kv.first == key) return kv.second;
        return none;
    }
    const Json& operator[](size_t i) const {
        static const Json none;
        return type == Array && i < arr.size() ? arr[i] : none;
    }
    size_t size() const { return type == Array ? arr.size() : type == Object ? obj.size() : 0; }
    bool IsNull() const { return type == Null; }
};

class JsonParser {
  public:
    explicit JsonParser(const std::string& s) : s_(s) {}
    bool Parse(Json& out) {
        Ws();
        if (!Value(out, 0)) return false;
        return true;
    }

  private:
    const std::string& s_;
    size_t p_ = 0;
    void Ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) p_++;
    }
    bool Lit(const char* w) {
        size_t n = strlen(w);
        if (s_.compare(p_, n, w) != 0) return false;
        p_ += n;
        return true;
    }
    static void PutUtf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) o += (char)(0xC0 | (cp >> 6)), o += (char)(0x80 | (cp & 0x3F));
        else if (cp < 0x10000)
            o += (char)(0xE0 | (cp >> 12)), o += (char)(0x80 | ((cp >> 6) & 0x3F)), o += (char)(0x80 | (cp & 0x3F));
        else
            o += (char)(0xF0 | (cp >> 18)), o += (char)(0x80 | ((cp >> 12) & 0x3F)),
                o += (char)(0x80 | ((cp >> 6) & 0x3F)), o += (char)(0x80 | (cp & 0x3F));
    }
    bool Str(std::wstring& out) {
        if (p_ >= s_.size() || s_[p_] != '"') return false;
        p_++;
        std::string u;
        while (p_ < s_.size() && s_[p_] != '"') {
            char c = s_[p_++];
            if (c != '\\') {
                u += c;
                continue;
            }
            if (p_ >= s_.size()) return false;
            char e = s_[p_++];
            switch (e) {
                case 'n': u += '\n'; break;
                case 't': u += '\t'; break;
                case 'r': u += '\r'; break;
                case 'b': u += '\b'; break;
                case 'f': u += '\f'; break;
                case 'u': {
                    if (p_ + 4 > s_.size()) return false;
                    unsigned cp = (unsigned)strtoul(s_.substr(p_, 4).c_str(), nullptr, 16);
                    p_ += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p_ + 6 <= s_.size() && s_[p_] == '\\' && s_[p_ + 1] == 'u') {
                        unsigned lo = (unsigned)strtoul(s_.substr(p_ + 2, 4).c_str(), nullptr, 16);
                        p_ += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    PutUtf8(u, cp);
                    break;
                }
                default: u += e;
            }
        }
        if (p_ >= s_.size()) return false;
        p_++;
        out = Utf8ToWide(u);
        return true;
    }
    bool Value(Json& v, int depth) {
        if (depth > 64 || p_ >= s_.size()) return false;
        char c = s_[p_];
        if (c == '{') {
            v.type = Json::Object;
            p_++;
            Ws();
            if (p_ < s_.size() && s_[p_] == '}') return ++p_, true;
            for (;;) {
                Ws();
                std::wstring k;
                if (!Str(k)) return false;
                Ws();
                if (p_ >= s_.size() || s_[p_] != ':') return false;
                p_++;
                Ws();
                Json child;
                if (!Value(child, depth + 1)) return false;
                v.obj.emplace_back(std::move(k), std::move(child));
                Ws();
                if (p_ < s_.size() && s_[p_] == ',') {
                    p_++;
                    continue;
                }
                if (p_ < s_.size() && s_[p_] == '}') return ++p_, true;
                return false;
            }
        }
        if (c == '[') {
            v.type = Json::Array;
            p_++;
            Ws();
            if (p_ < s_.size() && s_[p_] == ']') return ++p_, true;
            for (;;) {
                Ws();
                Json child;
                if (!Value(child, depth + 1)) return false;
                v.arr.push_back(std::move(child));
                Ws();
                if (p_ < s_.size() && s_[p_] == ',') {
                    p_++;
                    continue;
                }
                if (p_ < s_.size() && s_[p_] == ']') return ++p_, true;
                return false;
            }
        }
        if (c == '"') {
            v.type = Json::String;
            return Str(v.str);
        }
        if (Lit("true")) return v.type = Json::Bool, v.b = true, true;
        if (Lit("false")) return v.type = Json::Bool, v.b = false, true;
        if (Lit("null")) return v.type = Json::Null, true;
        char* end = nullptr;
        v.num = strtod(s_.c_str() + p_, &end);
        if (end == s_.c_str() + p_) return false;
        p_ = end - s_.c_str();
        v.type = Json::Number;
        return true;
    }
};

inline bool ParseJson(const std::string& s, Json& out) { return JsonParser(s).Parse(out); }

}  // namespace Net
