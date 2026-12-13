// Deflate decompression (RFC 1950/1951), for the compressed streams inside PDF files.
// Windows has no public API for deflate (its Compression API speaks MSZIP, XPRESS and LZMS),
// so this is a small canonical-Huffman decoder. Output is capped, and broken input just ends
// the output early: callers get whatever decoded cleanly.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace Inflate {

namespace detail {

struct Bits {
    const uint8_t* p;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;  // bits held in buf; always < 8 between calls
    bool bad = false;
    Bits(const uint8_t* data, size_t size) : p(data), n(size) {}
    uint32_t Get(int k) {  // k <= 16
        while (cnt < k) {
            if (pos >= n) {
                bad = true;
                return 0;
            }
            buf |= (uint32_t)p[pos++] << cnt;
            cnt += 8;
        }
        uint32_t v = buf & ((1u << k) - 1);
        buf >>= k;
        cnt -= k;
        return v;
    }
};

struct Huff {
    uint16_t count[16];  // codes of each length
    uint16_t sym[320];   // symbols ordered by code
};

// Builds a decoding table from code lengths. False when the lengths are impossible.
inline bool Build(Huff& h, const uint8_t* len, int n) {
    for (auto& c : h.count) c = 0;
    for (int s = 0; s < n; s++) h.count[len[s]]++;
    if (h.count[0] == n) return true;  // no codes (allowed for an unused distance table)
    int left = 1;
    for (int l = 1; l < 16; l++) {
        left <<= 1;
        left -= h.count[l];
        if (left < 0) return false;  // more codes than lengths allow
    }
    uint16_t offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = offs[l] + h.count[l];
    for (int s = 0; s < n; s++)
        if (len[s]) h.sym[offs[len[s]]++] = (uint16_t)s;
    return true;
}

inline int Decode(Bits& b, const Huff& h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= (int)b.Get(1);
        if (b.bad) return -1;
        int c = h.count[l];
        if (code - c < first) return h.sym[index + (code - first)];
        index += c;
        first += c;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

constexpr uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// One compressed block. Returns false on bad data; "full" is set when the cap is reached.
inline bool Codes(Bits& b, const Huff& lit, const Huff& dist, std::string& out, size_t cap, bool& full) {
    for (;;) {
        int s = Decode(b, lit);
        if (s < 0) return false;
        if (s < 256) {
            if (out.size() >= cap) return full = true, true;
            out.push_back((char)s);
        } else if (s == 256) {
            return true;
        } else {
            s -= 257;
            if (s >= 29) return false;
            size_t len = kLenBase[s] + b.Get(kLenExtra[s]);
            int d = Decode(b, dist);
            if (d < 0 || d >= 30) return false;
            size_t back = kDistBase[d] + b.Get(kDistExtra[d]);
            if (b.bad || back > out.size()) return false;
            if (out.size() + len > cap) return full = true, true;
            size_t from = out.size() - back;
            for (size_t i = 0; i < len; i++) out.push_back(out[from + i]);
        }
    }
}

}  // namespace detail

// Decompresses zlib-wrapped or raw deflate data, up to cap bytes of output.
inline std::string Zlib(const void* data, size_t size, size_t cap = 64u << 20) {
    using namespace detail;
    std::string out;
    const uint8_t* p = (const uint8_t*)data;
    if (size >= 2 && (p[0] & 0x0F) == 8 && ((p[0] << 8) | p[1]) % 31 == 0) p += 2, size -= 2;  // zlib header
    Bits b(p, size);
    bool last = false, full = false;
    while (!last && !b.bad && !full) {
        last = b.Get(1) != 0;
        uint32_t type = b.Get(2);
        if (b.bad) break;
        if (type == 0) {  // stored
            b.buf = 0, b.cnt = 0;
            if (b.pos + 4 > b.n) break;
            uint32_t len = b.p[b.pos] | (b.p[b.pos + 1] << 8);
            uint32_t nlen = b.p[b.pos + 2] | (b.p[b.pos + 3] << 8);
            b.pos += 4;
            if ((len ^ 0xFFFF) != nlen) break;
            size_t take = len;
            if (b.pos + take > b.n) take = b.n - b.pos, b.bad = true;
            if (out.size() + take > cap) take = cap - out.size(), full = true;
            out.append((const char*)b.p + b.pos, take);
            b.pos += take;
        } else if (type == 1) {  // fixed codes
            static Huff lit, dist;
            static bool built = [] {
                uint8_t l[288];
                for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                Build(lit, l, 288);
                uint8_t d[30];
                for (auto& x : d) x = 5;
                Build(dist, d, 30);
                return true;
            }();
            (void)built;
            if (!Codes(b, lit, dist, out, cap, full)) break;
        } else if (type == 2) {  // dynamic codes
            int nlit = (int)b.Get(5) + 257, ndist = (int)b.Get(5) + 1, ncode = (int)b.Get(4) + 4;
            if (b.bad || nlit > 286 || ndist > 30) break;
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t len[320] = {};
            for (int i = 0; i < ncode; i++) len[order[i]] = (uint8_t)b.Get(3);
            Huff lencode;
            if (b.bad || !Build(lencode, len, 19)) break;
            for (auto& x : len) x = 0;
            int idx = 0;
            bool ok = true;
            while (idx < nlit + ndist) {
                int s = Decode(b, lencode);
                if (s < 0) { ok = false; break; }
                if (s < 16) { len[idx++] = (uint8_t)s; continue; }
                uint8_t v = 0;
                int rep;
                if (s == 16) {
                    if (idx == 0) { ok = false; break; }
                    v = len[idx - 1];
                    rep = 3 + (int)b.Get(2);
                } else if (s == 17) {
                    rep = 3 + (int)b.Get(3);
                } else {
                    rep = 11 + (int)b.Get(7);
                }
                if (b.bad || idx + rep > nlit + ndist) { ok = false; break; }
                while (rep--) len[idx++] = v;
            }
            if (!ok || len[256] == 0) break;
            Huff lit, dist;
            if (!Build(lit, len, nlit) || !Build(dist, len + nlit, ndist)) break;
            if (!Codes(b, lit, dist, out, cap, full)) break;
        } else {
            break;
        }
    }
    return out;
}

}  // namespace Inflate
