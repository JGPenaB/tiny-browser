// DEFLATE (RFC 1951) with its zlib (RFC 1950) and gzip (RFC 1952) wrappers, for CompressionStream and
// DecompressionStream (WHATWG Compression). The compressor finds repeats with a hash chain and codes them with the
// fixed Huffman codes; the decompressor takes every kind of block.
#include "deflate.h"

#include <array>
#include <cstring>

namespace tb {
namespace {

// ---- reading bits, least significant first
struct BitReader {
    const uint8_t* p;
    size_t n, pos = 0;
    uint32_t bits = 0;
    int count = 0;
    bool fail = false;
    uint32_t get(int need) {
        while (count < need) {
            if (pos >= n) {
                fail = true;
                return 0;
            }
            bits |= (uint32_t)p[pos++] << count;
            count += 8;
        }
        uint32_t v = bits & ((1u << need) - 1);
        bits >>= need;
        count -= need;
        return v;
    }
    void alignByte() {
        bits = 0;
        count = 0;
    }
};

// A canonical Huffman code (3.2.2): counts of each length and the symbols in code order
struct Huffman {
    std::array<uint16_t, 16> counts{};
    std::vector<uint16_t> symbols;
    bool build(const uint8_t* lengths, int n, bool codeLengths = false) {
        counts.fill(0);
        for (int i = 0; i < n; ++i) counts[lengths[i]]++;
        counts[0] = 0;
        int left = 1;
        for (int len = 1; len < 16; ++len) {
            left <<= 1;
            left -= counts[len];
            if (left < 0) return false;  // over-subscribed
        }
        // Only a one-bit single symbol (or an unused distance tree) may be incomplete.
        int total = 0;
        for (int len = 1; len < 16; ++len) total += counts[len];
        if (left && (codeLengths || total > 1 || counts[1] != total)) return false;
        std::array<uint16_t, 16> offs{};
        for (int len = 1; len < 15; ++len) offs[len + 1] = offs[len] + counts[len];
        symbols.assign(n, 0);
        for (int i = 0; i < n; ++i)
            if (lengths[i]) symbols[offs[lengths[i]]++] = (uint16_t)i;
        return true;
    }
    int decode(BitReader& br) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= (int)br.get(1);
            if (br.fail) return -1;
            int count = counts[len];
            if (code - count < first) return symbols[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

const uint16_t kLenBase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t kDistExtra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool inflateBlocks(BitReader& br, std::vector<uint8_t>& out) {
    Huffman fixedLit, fixedDist;
    {
        uint8_t l[288];
        for (int i = 0; i < 288; ++i) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        fixedLit.build(l, 288);
        uint8_t d[32];
        std::memset(d, 5, sizeof d);
        fixedDist.build(d, 32);
    }
    for (;;) {
        uint32_t last = br.get(1), type = br.get(2);
        if (br.fail) return false;
        if (type == 0) {  // stored
            br.alignByte();
            if (br.pos + 4 > br.n) return false;
            uint16_t len = (uint16_t)(br.p[br.pos] | br.p[br.pos + 1] << 8), nlen = (uint16_t)(br.p[br.pos + 2] | br.p[br.pos + 3] << 8);
            br.pos += 4;
            if ((uint16_t)~nlen != len || br.pos + len > br.n) return false;
            out.insert(out.end(), br.p + br.pos, br.p + br.pos + len);
            br.pos += len;
        } else if (type == 1 || type == 2) {
            Huffman dynLit, dynDist;
            const Huffman *lit = &fixedLit, *dist = &fixedDist;
            if (type == 2) {
                int hlit = (int)br.get(5) + 257, hdist = (int)br.get(5) + 1, hclen = (int)br.get(4) + 4;
                if (br.fail || hlit > 286) return false;
                static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                uint8_t cl[19] = {};
                for (int i = 0; i < hclen; ++i) cl[order[i]] = (uint8_t)br.get(3);
                Huffman clh;
                if (br.fail || !clh.build(cl, 19, true)) return false;
                uint8_t lengths[320] = {};
                for (int i = 0; i < hlit + hdist;) {
                    int sym = clh.decode(br);
                    if (sym < 0) return false;
                    if (sym < 16) lengths[i++] = (uint8_t)sym;
                    else {
                        int repeat, value = 0;
                        if (sym == 16) {
                            if (i == 0) return false;
                            value = lengths[i - 1];
                            repeat = 3 + (int)br.get(2);
                        } else if (sym == 17)
                            repeat = 3 + (int)br.get(3);
                        else
                            repeat = 11 + (int)br.get(7);
                        if (i + repeat > hlit + hdist) return false;
                        while (repeat--) lengths[i++] = (uint8_t)value;
                    }
                }
                if (br.fail || !lengths[256] || !dynLit.build(lengths, hlit) || !dynDist.build(lengths + hlit, hdist)) return false;
                lit = &dynLit;
                dist = &dynDist;
            }
            for (;;) {
                int sym = lit->decode(br);
                if (sym < 0) return false;
                if (sym < 256) out.push_back((uint8_t)sym);
                else if (sym == 256)
                    break;
                else {
                    sym -= 257;
                    if (sym >= 29) return false;
                    size_t len = kLenBase[sym] + br.get(kLenExtra[sym]);
                    int ds = dist->decode(br);
                    if (ds < 0 || ds >= 30) return false;
                    size_t d = kDistBase[ds] + br.get(kDistExtra[ds]);
                    if (br.fail || d > out.size()) return false;
                    size_t from = out.size() - d;
                    for (size_t k = 0; k < len; ++k) out.push_back(out[from + k]);
                }
            }
        } else
            return false;
        if (last) return true;
    }
}

uint32_t adler32(const uint8_t* p, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; ++i) {
        a = (a + p[i]) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}
uint32_t crc32(const uint8_t* p, size_t n) {
    static const auto table = [] {
        std::array<uint32_t, 256> values{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            values[i] = c;
        }
        return values;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ---- writing bits, least significant first; Huffman codes go most significant first
struct BitWriter {
    std::vector<uint8_t>& out;
    uint32_t bits = 0;
    int count = 0;
    void put(uint32_t v, int n) {
        bits |= v << count;
        count += n;
        while (count >= 8) {
            out.push_back((uint8_t)bits);
            bits >>= 8;
            count -= 8;
        }
    }
    void code(uint32_t c, int n) {  // a Huffman code, reversed into the stream's bit order
        uint32_t r = 0;
        for (int i = 0; i < n; ++i) r |= ((c >> i) & 1) << (n - 1 - i);
        put(r, n);
    }
    void flush() {
        if (count) out.push_back((uint8_t)bits);
        bits = 0;
        count = 0;
    }
};
void fixedLiteral(BitWriter& w, int sym) {  // the fixed literal/length code (3.2.6)
    if (sym < 144) w.code(0x30 + sym, 8);
    else if (sym < 256) w.code(0x190 + sym - 144, 9);
    else if (sym < 280) w.code(sym - 256, 7);
    else w.code(0xC0 + sym - 280, 8);
}
void deflateFixed(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
    BitWriter w{out};
    w.put(1, 1);  // the last block
    w.put(1, 2);  // fixed codes
    const int kHash = 1 << 15, kWindow = 32768, kChain = 64;
    std::vector<int> head(kHash, -1), prev(n, -1);
    auto hash = [&](size_t i) { return ((p[i] << 10) ^ (p[i + 1] << 5) ^ p[i + 2]) & (kHash - 1); };
    size_t i = 0;
    while (i < n) {
        size_t bestLen = 0, bestDist = 0;
        if (i + 3 <= n) {
            int h = hash(i), tries = kChain;
            for (int j = head[h]; j >= 0 && (int)i - j <= kWindow && tries--; j = prev[j]) {
                size_t len = 0, max = std::min<size_t>(258, n - i);
                while (len < max && p[j + len] == p[i + len]) ++len;
                if (len > bestLen) {
                    bestLen = len;
                    bestDist = i - j;
                    if (len == max) break;
                }
            }
        }
        size_t step = bestLen >= 3 ? bestLen : 1;
        if (bestLen >= 3) {
            int ls = 0;
            while (ls < 28 && kLenBase[ls + 1] <= bestLen) ++ls;
            fixedLiteral(w, 257 + ls);
            w.put((uint32_t)(bestLen - kLenBase[ls]), kLenExtra[ls]);
            int ds = 0;
            while (ds < 29 && kDistBase[ds + 1] <= bestDist) ++ds;
            w.code(ds, 5);
            w.put((uint32_t)(bestDist - kDistBase[ds]), kDistExtra[ds]);
        } else
            fixedLiteral(w, p[i]);
        for (size_t k = 0; k < step; ++k, ++i)
            if (i + 3 <= n) {
                int h = hash(i);
                prev[i] = head[h];
                head[h] = (int)i;
            }
    }
    fixedLiteral(w, 256);
    w.flush();
}

}  // namespace

bool inflate_data(const uint8_t* p, size_t n, int format, std::vector<uint8_t>& out) {
    out.clear();
    size_t start = 0;
    if (format == kDeflate) {
        if (n < 2 || (p[0] & 15) != 8 || (p[0] >> 4) > 7 || ((p[0] << 8) | p[1]) % 31 || (p[1] & 32)) return false;
        start = 2;
    } else if (format == kGzip) {
        if (n < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8) return false;
        uint8_t flags = p[3];
        if (flags & 0xe0) return false;
        start = 10;
        if (flags & 4) {
            if (start + 2 > n) return false;
            start += 2 + (p[start] | p[start + 1] << 8);
        }
        for (int bit : {8, 16})
            if (flags & bit) {
                while (start < n && p[start]) ++start;
                ++start;
            }
        if (flags & 2) {
            if (start + 2 > n || (crc32(p, start) & 0xffff) != (uint32_t)(p[start] | p[start + 1] << 8)) return false;
            start += 2;
        }
        if (start > n) return false;
    }
    BitReader br{p + start, n - start};
    if (!inflateBlocks(br, out)) return false;
    size_t end = start + br.pos;
    if (format == kDeflate) {
        if (end + 4 != n) return false;
        uint32_t want = (uint32_t)p[end] << 24 | p[end + 1] << 16 | p[end + 2] << 8 | p[end + 3];
        return want == adler32(out.data(), out.size());
    }
    if (format == kGzip) {
        if (end + 8 != n) return false;
        uint32_t crc = p[end] | p[end + 1] << 8 | p[end + 2] << 16 | (uint32_t)p[end + 3] << 24;
        uint32_t size = p[end + 4] | p[end + 5] << 8 | p[end + 6] << 16 | (uint32_t)p[end + 7] << 24;
        return crc == crc32(out.data(), out.size()) && size == (uint32_t)out.size();
    }
    return end == n;  // nothing may follow the raw stream
}

std::vector<uint8_t> deflate_data(const uint8_t* p, size_t n, int format) {
    std::vector<uint8_t> out;
    if (format == kDeflate) out = {0x78, 0x9c};
    if (format == kGzip) out = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    deflateFixed(p, n, out);
    if (format == kDeflate) {
        uint32_t a = adler32(p, n);
        for (int s : {24, 16, 8, 0}) out.push_back((uint8_t)(a >> s));
    } else if (format == kGzip) {
        uint32_t c = crc32(p, n), size = (uint32_t)n;
        for (int s : {0, 8, 16, 24}) out.push_back((uint8_t)(c >> s));
        for (int s : {0, 8, 16, 24}) out.push_back((uint8_t)(size >> s));
    }
    return out;
}

}  // namespace tb
