// Reads the text of a PDF, so Saerch can find PDFs by the words in them even when the Windows
// Search index has none of their text (that depends on whichever PDF filter some other program
// installed). This is a small reader, not a full PDF engine: it walks the pages, decompresses
// their content streams, and decodes the text drawn by Tj/TJ through each font's ToUnicode map.
// Encrypted PDFs and streams in other compressions are skipped. Any malformed input just ends
// the text early; nothing here throws past ExtractText.
#pragma once
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "inflate.h"

namespace Pdf {

namespace detail {

struct Obj {
    enum T : uint8_t { Null, Bool, Num, Str, Name, Arr, Dict, Ref, Op } t = Null;
    double num = 0;  // number, bool, or the object number of a reference
    std::string s;   // string bytes, name (without '/'), or operator
    std::vector<Obj> a;
    std::vector<std::pair<std::string, Obj>> d;
    const Obj* Get(const char* key) const {
        for (auto& kv : d)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    bool Is(T type, const char* text) const { return t == type && s == text; }
};

inline bool White(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
inline bool Delim(char c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}
inline int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct Lexer {
    const char* p;
    const char* end;
    void Skip() {
        while (p < end) {
            if (White(*p)) p++;
            else if (*p == '%')
                while (p < end && *p != '\n' && *p != '\r') p++;
            else break;
        }
    }
    // Reads an unsigned integer at p without moving past it unless it is one. -1 when not.
    long long Int(const char*& q) const {
        const char* s = q;
        long long v = 0;
        while (q < end && *q >= '0' && *q <= '9' && q - s < 12) v = v * 10 + (*q++ - '0');
        if (q == s || (q < end && !White(*q) && !Delim(*q))) {
            q = s;
            return -1;
        }
        return v;
    }
};

// Parses one object (or content-stream operator). False at the end of input.
inline bool Parse(Lexer& L, Obj& o, int depth = 0) {
    o = Obj();
    L.Skip();
    if (L.p >= L.end) return false;
    char c = *L.p;
    if (depth > 48) {  // absurd nesting: give up on this value
        L.p++;
        return true;
    }
    if (c == '/') {
        L.p++;
        o.t = Obj::Name;
        while (L.p < L.end && !White(*L.p) && !Delim(*L.p)) {
            if (*L.p == '#' && L.p + 2 < L.end && Hex(L.p[1]) >= 0 && Hex(L.p[2]) >= 0) {
                o.s += (char)(Hex(L.p[1]) * 16 + Hex(L.p[2]));
                L.p += 3;
            } else {
                o.s += *L.p++;
            }
        }
    } else if (c == '(') {
        L.p++;
        o.t = Obj::Str;
        int nest = 1;
        while (L.p < L.end) {
            char ch = *L.p++;
            if (ch == '\\' && L.p < L.end) {
                char e = *L.p++;
                switch (e) {
                    case 'n': o.s += '\n'; break;
                    case 'r': o.s += '\r'; break;
                    case 't': o.s += '\t'; break;
                    case 'b': o.s += '\b'; break;
                    case 'f': o.s += '\f'; break;
                    case '\r':
                        if (L.p < L.end && *L.p == '\n') L.p++;
                        break;
                    case '\n': break;
                    default:
                        if (e >= '0' && e <= '7') {
                            int v = e - '0';
                            for (int k = 0; k < 2 && L.p < L.end && *L.p >= '0' && *L.p <= '7'; k++) v = v * 8 + (*L.p++ - '0');
                            o.s += (char)v;
                        } else {
                            o.s += e;
                        }
                }
            } else if (ch == '(') {
                nest++;
                o.s += ch;
            } else if (ch == ')') {
                if (--nest == 0) break;
                o.s += ch;
            } else {
                o.s += ch;
            }
        }
    } else if (c == '<' && L.p + 1 < L.end && L.p[1] == '<') {
        L.p += 2;
        o.t = Obj::Dict;
        for (;;) {
            L.Skip();
            if (L.p >= L.end) break;
            if (*L.p == '>' && L.p + 1 < L.end && L.p[1] == '>') {
                L.p += 2;
                break;
            }
            Obj key;
            if (!Parse(L, key, depth + 1)) break;
            if (key.t != Obj::Name) continue;  // malformed; resynchronise on the next name
            Obj val;
            if (!Parse(L, val, depth + 1)) break;
            o.d.emplace_back(std::move(key.s), std::move(val));
        }
    } else if (c == '<') {
        L.p++;
        o.t = Obj::Str;
        int hi = -1;
        while (L.p < L.end && *L.p != '>') {
            int h = Hex(*L.p++);
            if (h < 0) continue;
            if (hi < 0) hi = h;
            else o.s += (char)(hi * 16 + h), hi = -1;
        }
        if (hi >= 0) o.s += (char)(hi * 16);
        if (L.p < L.end) L.p++;
    } else if (c == '[') {
        L.p++;
        o.t = Obj::Arr;
        for (;;) {
            L.Skip();
            if (L.p >= L.end) break;
            if (*L.p == ']') {
                L.p++;
                break;
            }
            Obj item;
            if (!Parse(L, item, depth + 1)) break;
            o.a.push_back(std::move(item));
        }
    } else if (Delim(c)) {  // a stray ')', '>', ']', '{' or '}'
        L.p++;
        o.t = Obj::Op;
        o.s = c;
    } else if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
        char buf[40];
        int n = 0;
        const char* s = L.p;
        while (L.p < L.end && n < 39 && ((*L.p >= '0' && *L.p <= '9') || *L.p == '-' || *L.p == '+' || *L.p == '.')) buf[n++] = *L.p++;
        while (L.p < L.end && !White(*L.p) && !Delim(*L.p)) L.p++;  // junk glued to the number
        buf[n] = 0;
        o.t = Obj::Num;
        o.num = strtod(buf, nullptr);
        bool integer = *s >= '0' && *s <= '9' && !memchr(buf, '.', n);
        if (integer) {  // "12 0 R" is a reference
            const char* q = L.p;
            while (q < L.end && White(*q)) q++;
            if (L.Int(q) >= 0) {
                while (q < L.end && White(*q)) q++;
                if (q < L.end && *q == 'R' && (q + 1 >= L.end || White(q[1]) || Delim(q[1]))) {
                    o.t = Obj::Ref;
                    L.p = q + 1;
                }
            }
        }
    } else {
        o.t = Obj::Op;
        while (L.p < L.end && !White(*L.p) && !Delim(*L.p) && o.s.size() < 32) o.s += *L.p++;
        if (o.s.empty()) L.p++;
        if (o.s == "true" || o.s == "false") o.t = Obj::Bool, o.num = o.s == "true";
        else if (o.s == "null") o.t = Obj::Null;
    }
    return true;
}

// Windows-1252 for bytes in fonts without a usable map.
inline wchar_t Ansi(unsigned char b) {
    static const wchar_t k80[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
    if (b >= 0x80 && b < 0xA0) return k80[b - 0x80] ? k80[b - 0x80] : L' ';
    return (wchar_t)b;
}

// The character of a standard glyph name, for /Differences encodings ("a", "space", "uni00E9").
inline wchar_t GlyphChar(const std::string& n) {
    if (n.size() == 1 && (unsigned char)n[0] < 0x80) return (wchar_t)n[0];
    if (n.size() == 7 && n.compare(0, 3, "uni") == 0) {
        int v = 0;
        for (int i = 3; i < 7; i++) {
            int h = Hex(n[i]);
            if (h < 0) return 0;
            v = v * 16 + h;
        }
        return (wchar_t)v;
    }
    static const struct { const char* name; wchar_t c; } kNames[] = {
        {"space", L' '}, {"period", L'.'}, {"comma", L','}, {"hyphen", L'-'}, {"colon", L':'}, {"semicolon", L';'},
        {"parenleft", L'('}, {"parenright", L')'}, {"quoteright", L'\''}, {"quoteleft", L'\''}, {"slash", L'/'},
        {"at", L'@'}, {"ampersand", L'&'}, {"percent", L'%'}, {"question", L'?'}, {"exclam", L'!'}, {"endash", L'-'},
        {"emdash", L'-'}, {"zero", L'0'}, {"one", L'1'}, {"two", L'2'}, {"three", L'3'}, {"four", L'4'}, {"five", L'5'},
        {"six", L'6'}, {"seven", L'7'}, {"eight", L'8'}, {"nine", L'9'}, {"fi", 0xFB01}, {"fl", 0xFB02}, {"ff", 0xFB00},
        {"quotedblleft", L'"'}, {"quotedblright", L'"'}, {"underscore", L'_'}, {"plus", L'+'}, {"equal", L'='}};
    for (auto& k : kNames)
        if (n == k.name) return k.c;
    return 0;
}

struct Font {
    std::unordered_map<uint32_t, std::wstring> map;  // from ToUnicode
    std::unordered_map<int, wchar_t> diff;           // from /Differences
    int bytes = 1;
    bool cid = false;  // Type0: two-byte glyph ids, meaningless without a map
};

class Doc {
  public:
    std::string file;

    bool Open() {
        size_t sig = file.find("%PDF");
        if (sig == std::string::npos || sig > 1024) return false;
        if (file.find("/Encrypt") != std::string::npos) return false;  // can't read the text without decrypting
        IndexObjects();
        return true;
    }

    // Appends the text of every page.
    void Text(std::wstring& out, size_t cap) {
        out_ = &out;
        cap_ = cap;
        std::unordered_set<const Obj*> seen;
        const Obj* root = nullptr;
        // The newest trailer (or cross-reference stream) names the document catalog.
        for (size_t at = file.rfind("/Root"); at != std::string::npos; at = file.rfind("/Root", at - 1)) {
            Lexer L{file.data() + at + 5, file.data() + file.size()};
            Obj r;
            if (Parse(L, r) && r.t == Obj::Ref) root = R(&r);
            if (root || at == 0) break;
        }
        const Obj* pages = root ? R(root->Get("Pages")) : nullptr;
        if (pages) Walk(pages, nullptr, 0, seen);
        if (pagesDone_ == 0) {  // no usable page tree: read every page object there is
            std::vector<int> nums;
            for (auto& kv : where_) nums.push_back(kv.first);
            std::sort(nums.begin(), nums.end());
            for (int n : nums) {
                if (Full()) break;
                const Obj* o = Load(n);
                const Obj* t = o ? o->Get("Type") : nullptr;
                if (t && t->Is(Obj::Name, "Page")) Page(o, Inherited(o));
            }
        }
    }

  private:
    struct Loc {
        const std::string* buf;
        size_t off;
    };
    std::unordered_map<int, Loc> where_;
    std::vector<std::unique_ptr<std::string>> bufs_;  // decoded object streams
    std::unordered_map<int, std::unique_ptr<Obj>> loaded_;
    std::unordered_map<const Obj*, std::unique_ptr<Font>> fonts_;
    std::unordered_set<int> formsRunning_;
    std::wstring* out_ = nullptr;
    size_t cap_ = 0;
    int pagesDone_ = 0;
    int loadDepth_ = 0;

    bool Full() const { return out_->size() >= cap_; }

    // Finds every "N G obj" in the file (later ones win, as in incremental updates), then the
    // objects packed inside object streams.
    void IndexObjects() {
        const size_t n = file.size();
        std::vector<std::pair<size_t, int>> byOffset;
        for (size_t i = file.find("obj"); i != std::string::npos; i = file.find("obj", i + 3)) {
            size_t e = i + 3;
            if (e < n && !White(file[e]) && !Delim(file[e])) continue;
            size_t j = i;
            if (j == 0 || !White(file[j - 1])) continue;
            while (j > 0 && White(file[j - 1])) j--;
            size_t g = j;
            while (j > 0 && file[j - 1] >= '0' && file[j - 1] <= '9') j--;
            if (j == g || j == 0 || !White(file[j - 1])) continue;
            while (j > 0 && White(file[j - 1])) j--;
            size_t ne = j;
            while (j > 0 && file[j - 1] >= '0' && file[j - 1] <= '9') j--;
            if (j == ne || ne - j > 9) continue;
            int num = atoi(file.substr(j, ne - j).c_str());
            where_[num] = {&file, e};
            byOffset.push_back({e, num});
        }
        // Object streams: their dictionaries are plain text, so find "/ObjStm" and the object around it.
        for (size_t at = file.find("/ObjStm"); at != std::string::npos; at = file.find("/ObjStm", at + 7)) {
            auto it = std::upper_bound(byOffset.begin(), byOffset.end(), std::make_pair(at, 0x7fffffff));
            if (it == byOffset.begin()) continue;
            --it;
            const Obj* dict = nullptr;
            std::string data;
            if (!Stream(it->second, data, &dict) || !dict) continue;
            const Obj* type = dict->Get("Type");
            const Obj* cnt = dict->Get("N");
            const Obj* first = dict->Get("First");
            if (!type || !type->Is(Obj::Name, "ObjStm") || !cnt || !first) continue;
            auto buf = std::make_unique<std::string>(std::move(data));
            Lexer L{buf->data(), buf->data() + buf->size()};
            int count = (int)cnt->num;
            size_t base = (size_t)first->num;
            for (int k = 0; k < count && k < 100000; k++) {
                Obj num, off;
                if (!Parse(L, num) || !Parse(L, off) || num.t != Obj::Num || off.t != Obj::Num) break;
                size_t pos = base + (size_t)off.num;
                if (pos < buf->size() && !where_.count((int)num.num)) where_[(int)num.num] = {buf.get(), pos};
            }
            bufs_.push_back(std::move(buf));
        }
    }

    // The object with this number, parsed once. Null when missing.
    const Obj* Load(int num) {
        auto c = loaded_.find(num);
        if (c != loaded_.end()) return c->second.get();
        auto w = where_.find(num);
        if (w == where_.end() || loadDepth_ > 16) return nullptr;
        loadDepth_++;
        auto o = std::make_unique<Obj>();
        Lexer L{w->second.buf->data() + w->second.off, w->second.buf->data() + w->second.buf->size()};
        Parse(L, *o);
        loadDepth_--;
        return (loaded_[num] = std::move(o)).get();
    }

    // Follows a reference.
    const Obj* R(const Obj* o) {
        for (int hops = 0; o && o->t == Obj::Ref && hops < 8; hops++) o = Load((int)o->num);
        return o && o->t != Obj::Ref ? o : nullptr;
    }

    // The decoded data of stream object num.
    bool Stream(int num, std::string& data, const Obj** dictOut = nullptr) {
        auto w = where_.find(num);
        if (w == where_.end() || w->second.buf != &file) return false;  // streams are never inside object streams
        const Obj* dict = Load(num);
        if (!dict || dict->t != Obj::Dict) return false;
        if (dictOut) *dictOut = dict;
        // Find "stream" after the dictionary.
        Lexer L{file.data() + w->second.off, file.data() + file.size()};
        Obj skip;
        Parse(L, skip);
        L.Skip();
        if (L.end - L.p < 6 || memcmp(L.p, "stream", 6) != 0) return false;
        L.p += 6;
        if (L.p < L.end && *L.p == '\r') L.p++;
        if (L.p < L.end && *L.p == '\n') L.p++;
        size_t begin = L.p - file.data(), len = std::string::npos;
        const Obj* lo = R(dict->Get("Length"));
        if (lo && lo->t == Obj::Num && lo->num >= 0 && begin + (size_t)lo->num <= file.size()) {
            size_t e = begin + (size_t)lo->num, k = e;
            while (k < file.size() && White(file[k])) k++;
            if (file.compare(k, 9, "endstream") == 0) len = (size_t)lo->num;
            (void)e;
        }
        if (len == std::string::npos) {
            size_t e = file.find("endstream", begin);
            if (e == std::string::npos) return false;
            while (e > begin && (file[e - 1] == '\n' || file[e - 1] == '\r')) e--;
            len = e - begin;
        }
        // Filters: none, or FlateDecode (alone or repeated).
        const Obj* f = R(dict->Get("Filter"));
        std::vector<const Obj*> filters;
        if (f && f->t == Obj::Name) filters.push_back(f);
        else if (f && f->t == Obj::Arr)
            for (auto& x : f->a) filters.push_back(&x);
        data.assign(file, begin, len);
        for (const Obj* x : filters) {
            if (x->Is(Obj::Name, "FlateDecode") || x->Is(Obj::Name, "Fl")) data = Inflate::Zlib(data.data(), data.size(), 32u << 20);
            else if (x->Is(Obj::Name, "ASCII85Decode") || x->Is(Obj::Name, "A85")) data = Ascii85(data);
            else if (x->Is(Obj::Name, "ASCIIHexDecode") || x->Is(Obj::Name, "AHx")) data = AsciiHex(data);
            else return false;  // images and other compressions hold no text
        }
        return true;
    }

    static std::string Ascii85(const std::string& in) {
        std::string out;
        uint32_t tuple = 0;
        int n = 0;
        for (size_t i = 0; i < in.size(); i++) {
            char c = in[i];
            if (c == '~') break;  // "~>" ends the data
            if (White(c)) continue;
            if (c == 'z' && n == 0) {
                out.append(4, '\0');
                continue;
            }
            if (c < '!' || c > 'u') continue;
            tuple = tuple * 85 + (uint32_t)(c - '!');
            if (++n == 5) {
                for (int k = 3; k >= 0; k--) out += (char)(tuple >> (k * 8));
                tuple = 0, n = 0;
            }
        }
        if (n > 1) {  // a short last group is padded with 'u'
            for (int k = n; k < 5; k++) tuple = tuple * 85 + 84;
            for (int k = 0; k < n - 1; k++) out += (char)(tuple >> ((3 - k) * 8));
        }
        return out;
    }

    static std::string AsciiHex(const std::string& in) {
        std::string out;
        int hi = -1;
        for (char c : in) {
            if (c == '>') break;
            int h = Hex(c);
            if (h < 0) continue;
            if (hi < 0) hi = h;
            else out += (char)(hi * 16 + h), hi = -1;
        }
        if (hi >= 0) out += (char)(hi * 16);
        return out;
    }

    // Resources a page inherits from its parents in the page tree.
    const Obj* Inherited(const Obj* node) {
        for (int up = 0; node && up < 32; up++) {
            if (const Obj* r = R(node->Get("Resources"))) return r;
            node = R(node->Get("Parent"));
        }
        return nullptr;
    }

    void Walk(const Obj* node, const Obj* res, int depth, std::unordered_set<const Obj*>& seen) {
        if (!node || node->t != Obj::Dict || depth > 32 || Full() || !seen.insert(node).second) return;
        if (const Obj* r = R(node->Get("Resources"))) res = r;
        const Obj* kids = R(node->Get("Kids"));
        if (kids && kids->t == Obj::Arr) {
            for (auto& k : kids->a) Walk(R(&k), res, depth + 1, seen);
        } else {
            Page(node, res);
        }
    }

    void Page(const Obj* page, const Obj* res) {
        pagesDone_++;
        const Obj* c = page->Get("Contents");
        if (!c) return;
        std::string content;
        auto add = [&](const Obj& ref) {
            std::string part;
            if (ref.t == Obj::Ref && Stream((int)ref.num, part)) content += part + "\n";
        };
        if (c->t == Obj::Ref) {
            const Obj* t = R(c);
            if (t && t->t == Obj::Arr) for (auto& x : t->a) add(x);
            else add(*c);
        } else if (c->t == Obj::Arr) {
            for (auto& x : c->a) add(x);
        }
        Run(content, res, 0);
        Space();
    }

    void Space() {
        if (!out_->empty() && out_->back() != L' ') out_->push_back(L' ');
    }
    void Put(wchar_t ch) {
        if (Full()) return;
        if (ch < 32 || ch == 0xFFFD || ch == 0xA0) return Space();
        if (ch == L' ') return Space();
        out_->push_back(ch);
    }

    Font* GetFont(const Obj* res, const std::string& name) {
        const Obj* fonts = res ? R(res->Get("Font")) : nullptr;
        const Obj* fo = fonts && fonts->t == Obj::Dict ? R(fonts->Get(name.c_str())) : nullptr;
        if (!fo || fo->t != Obj::Dict) return nullptr;
        auto& slot = fonts_[fo];
        if (slot) return slot.get();
        slot = std::make_unique<Font>();
        Font& f = *slot;
        const Obj* sub = fo->Get("Subtype");
        f.cid = sub && sub->Is(Obj::Name, "Type0");
        if (f.cid) f.bytes = 2;
        const Obj* tu = fo->Get("ToUnicode");
        std::string cmap;
        if (tu && tu->t == Obj::Ref && Stream((int)tu->num, cmap)) ParseCMap(cmap, f);
        const Obj* enc = R(fo->Get("Encoding"));
        const Obj* diffs = enc && enc->t == Obj::Dict ? R(enc->Get("Differences")) : nullptr;
        if (diffs && diffs->t == Obj::Arr) {
            int code = 0;
            for (auto& x : diffs->a) {
                if (x.t == Obj::Num) code = (int)x.num;
                else if (x.t == Obj::Name) {
                    if (wchar_t ch = GlyphChar(x.s)) f.diff[code] = ch;
                    code++;
                }
            }
        }
        return &f;
    }

    static uint32_t Code(const std::string& s) {
        uint32_t v = 0;
        for (size_t i = 0; i < s.size() && i < 4; i++) v = (v << 8) | (unsigned char)s[i];
        return v;
    }
    static std::wstring Utf16(const std::string& s) {
        std::wstring w;
        if (s.size() == 1) w += (wchar_t)(unsigned char)s[0];
        for (size_t i = 0; i + 1 < s.size(); i += 2) w += (wchar_t)(((unsigned char)s[i] << 8) | (unsigned char)s[i + 1]);
        return w;
    }

    static void ParseCMap(const std::string& s, Font& f) {
        Lexer L{s.data(), s.data() + s.size()};
        std::vector<Obj> ops;
        Obj o;
        bool sized = false;
        size_t entries = 0;
        while (Parse(L, o) && entries < 200000) {
            if (o.t != Obj::Op) {
                ops.push_back(std::move(o));
                continue;
            }
            if (o.s == "endcodespacerange" && !ops.empty() && ops[0].t == Obj::Str && !ops[0].s.empty()) {
                f.bytes = (int)std::min<size_t>(ops[0].s.size(), 4);
                sized = true;
            } else if (o.s == "endbfchar") {
                for (size_t i = 0; i + 1 < ops.size(); i += 2) {
                    if (ops[i].t != Obj::Str || ops[i + 1].t != Obj::Str) continue;
                    if (!sized && !ops[i].s.empty()) f.bytes = (int)std::min<size_t>(ops[i].s.size(), 4), sized = true;
                    f.map[Code(ops[i].s)] = Utf16(ops[i + 1].s);
                    entries++;
                }
            } else if (o.s == "endbfrange") {
                for (size_t i = 0; i + 2 < ops.size(); i += 3) {
                    if (ops[i].t != Obj::Str || ops[i + 1].t != Obj::Str) continue;
                    if (!sized && !ops[i].s.empty()) f.bytes = (int)std::min<size_t>(ops[i].s.size(), 4), sized = true;
                    uint32_t lo = Code(ops[i].s), hi = Code(ops[i + 1].s);
                    if (hi < lo || hi - lo > 65535) continue;
                    if (ops[i + 2].t == Obj::Str) {
                        std::wstring base = Utf16(ops[i + 2].s);
                        if (base.empty()) continue;
                        for (uint32_t c = lo; c <= hi; c++, entries++) {
                            std::wstring w = base;
                            w.back() = (wchar_t)(w.back() + (c - lo));
                            f.map[c] = w;
                        }
                    } else if (ops[i + 2].t == Obj::Arr) {
                        uint32_t c = lo;
                        for (auto& x : ops[i + 2].a) {
                            if (c > hi) break;
                            if (x.t == Obj::Str) f.map[c] = Utf16(x.s), entries++;
                            c++;
                        }
                    }
                }
            }
            ops.clear();
        }
    }

    void Show(const std::string& bytes, const Font* f) {
        if (f && !f->map.empty()) {
            size_t step = (size_t)f->bytes;
            for (size_t i = 0; i + step <= bytes.size(); i += step) {
                auto it = f->map.find(Code(bytes.substr(i, step)));
                if (it != f->map.end()) {
                    for (wchar_t ch : it->second) Put(ch);
                } else if (step == 1) {
                    Put(Ansi((unsigned char)bytes[i]));
                }
            }
        } else if (f && f->cid) {
            return;  // glyph ids with no map back to characters
        } else {
            for (unsigned char b : bytes) {
                if (f) {
                    auto d = f->diff.find(b);
                    if (d != f->diff.end()) {
                        Put(d->second);
                        continue;
                    }
                }
                Put(Ansi(b));
            }
        }
    }

    // Runs a content stream, keeping only what draws text.
    void Run(const std::string& content, const Obj* res, int depth) {
        Lexer L{content.data(), content.data() + content.size()};
        std::vector<Obj> ops;
        std::vector<const Font*> saved;
        const Font* font = nullptr;
        Obj o;
        while (!Full() && Parse(L, o)) {
            if (o.t != Obj::Op) {
                if (ops.size() > 32) ops.erase(ops.begin());
                ops.push_back(std::move(o));
                continue;
            }
            const std::string& op = o.s;
            const Obj* last = ops.empty() ? nullptr : &ops.back();
            if (op == "Tj" || op == "'" || op == "\"") {
                if (op != "Tj") Space();
                if (last && last->t == Obj::Str) Show(last->s, font);
            } else if (op == "TJ") {
                if (last && last->t == Obj::Arr)
                    for (auto& x : last->a) {
                        if (x.t == Obj::Str) Show(x.s, font);
                        else if (x.t == Obj::Num && x.num < -200) Space();
                    }
            } else if (op == "Tf") {
                if (ops.size() >= 2 && ops[ops.size() - 2].t == Obj::Name) font = GetFont(res, ops[ops.size() - 2].s);
            } else if (op == "Td" || op == "TD" || op == "T*" || op == "Tm" || op == "BT" || op == "ET") {
                Space();
            } else if (op == "q") {
                if (saved.size() < 64) saved.push_back(font);
            } else if (op == "Q") {
                if (!saved.empty()) font = saved.back(), saved.pop_back();
            } else if (op == "BI") {  // inline image: skip its binary data up to "EI"
                for (; L.p + 2 <= L.end; L.p++)
                    if (L.p[0] == 'E' && L.p[1] == 'I' && White(L.p[-1]) && (L.p + 2 == L.end || White(L.p[2]))) {
                        L.p += 2;
                        break;
                    }
            } else if (op == "Do" && last && last->t == Obj::Name && depth < 6) {
                const Obj* xo = res ? R(res->Get("XObject")) : nullptr;
                const Obj* ref = xo && xo->t == Obj::Dict ? xo->Get(last->s.c_str()) : nullptr;
                if (ref && ref->t == Obj::Ref && formsRunning_.insert((int)ref->num).second) {
                    const Obj* dict = nullptr;
                    std::string data;
                    if (Stream((int)ref->num, data, &dict) && dict) {
                        const Obj* sub = dict->Get("Subtype");
                        if (sub && sub->Is(Obj::Name, "Form")) {
                            const Obj* fr = R(dict->Get("Resources"));
                            Run(data, fr ? fr : res, depth + 1);
                        }
                    }
                    formsRunning_.erase((int)ref->num);
                }
            }
            ops.clear();
        }
    }
};

}  // namespace detail

// The text of the PDF at path (at most cap characters), or "" when it can't be read.
inline std::wstring ExtractText(const std::wstring& path, size_t cap = 256 * 1024, ULONGLONG maxBytes = 40ull << 20) {
    std::wstring out;
    try {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return out;
        LARGE_INTEGER size;
        detail::Doc doc;
        bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && (ULONGLONG)size.QuadPart <= maxBytes;
        if (ok) {
            doc.file.resize((size_t)size.QuadPart);
            size_t got = 0;
            while (got < doc.file.size()) {
                DWORD n = 0;
                if (!ReadFile(h, &doc.file[got], (DWORD)std::min<size_t>(doc.file.size() - got, 1u << 24), &n, nullptr) || !n) break;
                got += n;
            }
            doc.file.resize(got);
        }
        CloseHandle(h);
        if (ok && doc.Open()) doc.Text(out, cap);
    } catch (...) {
        // out of memory on a huge file: whatever was read so far
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

// ---- Cache file ------------------------------------------------------------------------------
// pdftext.bin keeps the text of every PDF read, so each is read once (and again only when it
// changes). Layout: "SPDF1\n", then for each PDF: u32 path length, path (UTF-8), u64 size,
// u64 mtime, u32 text length, text (folded, UTF-8). Searches stream through it; it is never
// held in memory between searches.

struct Record {
    std::string path;  // UTF-8
    ULONGLONG size = 0, mtime = 0;
    std::string text;  // folded, UTF-8; empty for PDFs with no text (scans)
};

inline std::string Utf8(const std::wstring& w) {
    std::string s;
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n > 0) {
        s.resize(n);
        WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    }
    return s;
}

inline std::wstring Wide(std::string_view s) {
    std::wstring w;
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n > 0) {
        w.resize(n);
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    }
    return w;
}

inline std::string ReadAll(const std::wstring& path) {
    std::string s;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return s;
    LARGE_INTEGER size;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1ll << 31)) {
        s.resize((size_t)size.QuadPart);
        size_t got = 0;
        while (got < s.size()) {
            DWORD n = 0;
            if (!ReadFile(h, &s[got], (DWORD)std::min<size_t>(s.size() - got, 1u << 24), &n, nullptr) || !n) break;
            got += n;
        }
        s.resize(got);
    }
    CloseHandle(h);
    return s;
}

// Calls f(path, size, mtime, text) for each record until f returns false.
template <class F>
inline void ForEach(const std::string& raw, F&& f) {
    if (raw.compare(0, 6, "SPDF1\n") != 0) return;
    size_t p = 6;
    auto take = [&](void* v, size_t n) {
        if (p + n > raw.size()) return false;
        memcpy(v, raw.data() + p, n);
        p += n;
        return true;
    };
    for (;;) {
        uint32_t pl = 0, tl = 0;
        ULONGLONG size = 0, mtime = 0;
        if (!take(&pl, 4) || p + pl > raw.size()) return;
        std::string_view path(raw.data() + p, pl);
        p += pl;
        if (!take(&size, 8) || !take(&mtime, 8) || !take(&tl, 4) || p + tl > raw.size()) return;
        std::string_view text(raw.data() + p, tl);
        p += tl;
        if (!f(path, size, mtime, text)) return;
    }
}

// Writes the records to a temporary file, then swaps it in.
inline bool WriteCache(const std::wstring& file, const std::vector<Record>& recs) {
    std::string out = "SPDF1\n";
    auto put = [&](const void* v, size_t n) { out.append((const char*)v, n); };
    for (auto& r : recs) {
        uint32_t pl = (uint32_t)r.path.size(), tl = (uint32_t)r.text.size();
        put(&pl, 4), put(r.path.data(), pl), put(&r.size, 8), put(&r.mtime, 8), put(&tl, 4), put(r.text.data(), tl);
    }
    std::wstring tmp = file + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(h, out.data(), (DWORD)out.size(), &wrote, nullptr) && wrote == out.size();
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

// Does the folded text contain w as a word (or, with prefix, as the start of one)? Bytes of
// non-ASCII letters count as letters.
inline bool HasWord(std::string_view text, std::string_view w, bool prefix) {
    auto letter = [](unsigned char c) { return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    for (size_t at = text.find(w); at != std::string_view::npos; at = text.find(w, at + 1)) {
        if (at > 0 && letter((unsigned char)text[at - 1])) continue;
        size_t e = at + w.size();
        if (!prefix && e < text.size() && letter((unsigned char)text[e])) continue;
        return true;
    }
    return false;
}

}  // namespace Pdf
