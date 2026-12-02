// Curve25519 arithmetic in the layout of TweetNaCl (public domain): a field element is 16 signed 64-bit limbs of 16
// bits each, reduced lazily; the ladder and the point operations take the same time whatever the secret bits are.
#include "curve25519.h"

#include <cstring>

namespace tb::curve25519 {
namespace {

using Fe = int64_t[16];

const Fe kZero = {0}, kOne = {1}, k121665 = {0xDB41, 1};
// d = -121665/121666, 2d, the base point's x and y, and sqrt(-1), mod p = 2^255 - 19 (RFC 8032, 5.1)
const Fe kD = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
const Fe kD2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
const Fe kBaseX = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
const Fe kBaseY = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};
const Fe kSqrtM1 = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};
// L, the order of the base point, little-endian
const uint8_t kL[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
                        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};

void copy(Fe o, const Fe a) { std::memcpy(o, a, sizeof(Fe)); }
void carry(Fe o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (int64_t)1 << 16;
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);  // (2^256 = 38 mod p)
        o[i] -= c << 16;
    }
}
void select(Fe p, Fe q, int b) {  // swaps p and q when b is 1
    int64_t mask = ~(int64_t)(b - 1);
    for (int i = 0; i < 16; ++i) {
        int64_t t = mask & (p[i] ^ q[i]);
        p[i] ^= t, q[i] ^= t;
    }
}
void pack(uint8_t out[32], const Fe n) {  // (fully reduced)
    Fe t, m;
    copy(t, n);
    carry(t), carry(t), carry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        select(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) out[2 * i] = (uint8_t)(t[i] & 0xff), out[2 * i + 1] = (uint8_t)(t[i] >> 8);
}
void unpack(Fe o, const uint8_t n[32]) {  // (the top bit ignored)
    for (int i = 0; i < 16; ++i) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}
bool different(const Fe a, const Fe b) {
    uint8_t x[32], y[32];
    pack(x, a), pack(y, b);
    return std::memcmp(x, y, 32) != 0;
}
int parity(const Fe a) {
    uint8_t d[32];
    pack(d, a);
    return d[0] & 1;
}
void add(Fe o, const Fe a, const Fe b) { for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i]; }
void sub(Fe o, const Fe a, const Fe b) { for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i]; }
void mul(Fe o, const Fe a, const Fe b) {
    int64_t t[31] = {0};
    for (int i = 0; i < 16; ++i)
        for (int j = 0; j < 16; ++j) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    carry(o), carry(o);
}
void square(Fe o, const Fe a) { mul(o, a, a); }
void invert(Fe o, const Fe in) {  // in^(p-2)
    Fe c;
    copy(c, in);
    for (int a = 253; a >= 0; --a) {
        square(c, c);
        if (a != 2 && a != 4) mul(c, c, in);
    }
    copy(o, c);
}
void pow2523(Fe o, const Fe in) {  // in^((p-5)/8)
    Fe c;
    copy(c, in);
    for (int a = 250; a >= 0; --a) {
        square(c, c);
        if (a != 1) mul(c, c, in);
    }
    copy(o, c);
}

// ---- Edwards points in extended coordinates (X, Y, Z, T), x = X/Z, y = Y/Z, xy = T/Z
using Point = Fe[4];
void pointAdd(Point p, Point q) {  // p += q (RFC 8032, 5.1.4; also doubling)
    Fe a, b, c, d, t, e, f, g, h;
    sub(a, p[1], p[0]), sub(t, q[1], q[0]), mul(a, a, t);
    add(b, p[0], p[1]), add(t, q[0], q[1]), mul(b, b, t);
    mul(c, p[3], q[3]), mul(c, c, kD2);
    mul(d, p[2], q[2]), add(d, d, d);
    sub(e, b, a), sub(f, d, c), add(g, d, c), add(h, b, a);
    mul(p[0], e, f), mul(p[1], h, g), mul(p[2], g, f), mul(p[3], e, h);
}
void pointSwap(Point p, Point q, int b) {
    for (int i = 0; i < 4; ++i) select(p[i], q[i], b);
}
void pointPack(uint8_t out[32], Point p) {  // (y, with x's parity in the top bit)
    Fe tx, ty, zi;
    invert(zi, p[2]);
    mul(tx, p[0], zi), mul(ty, p[1], zi);
    pack(out, ty);
    out[31] ^= (uint8_t)(parity(tx) << 7);
}
void scalarMult(Point p, Point q, const uint8_t s[32]) {  // p = [s]q (q is used up)
    copy(p[0], kZero), copy(p[1], kOne), copy(p[2], kOne), copy(p[3], kZero);
    for (int i = 255; i >= 0; --i) {
        int b = (s[i / 8] >> (i & 7)) & 1;
        pointSwap(p, q, b);
        pointAdd(q, p);
        pointAdd(p, p);
        pointSwap(p, q, b);
    }
}
void scalarBase(Point p, const uint8_t s[32]) {
    Point q;
    copy(q[0], kBaseX), copy(q[1], kBaseY), copy(q[2], kOne), mul(q[3], kBaseX, kBaseY);
    scalarMult(p, q, s);
}
// Decoding (RFC 8032, 5.1.3), as its negation: false when y is not below p, there is no x, or x is 0 with its sign
// bit set
bool decodeNegated(Point r, const uint8_t in[32]) {
    // y < p: not (all of its bytes ff but the first at least ed and the last 7f)
    bool high = (in[31] & 0x7f) == 0x7f && in[0] >= 0xed;
    for (int i = 1; i < 31 && high; ++i) high = in[i] == 0xff;
    if (high) return false;
    Fe t, chk, num, den, den2, den4, den6;
    copy(r[2], kOne);
    unpack(r[1], in);
    square(num, r[1]);
    mul(den, num, kD);
    sub(num, num, r[2]);
    add(den, r[2], den);
    square(den2, den), square(den4, den2), mul(den6, den4, den2);
    mul(t, den6, num), mul(t, t, den);
    pow2523(t, t);
    mul(t, t, num), mul(t, t, den), mul(t, t, den), mul(r[0], t, den);
    square(chk, r[0]), mul(chk, chk, den);
    if (different(chk, num)) mul(r[0], r[0], kSqrtM1);
    square(chk, r[0]), mul(chk, chk, den);
    if (different(chk, num)) return false;
    if (!different(r[0], kZero) && (in[31] >> 7)) return false;
    if (parity(r[0]) == (in[31] >> 7)) sub(r[0], kZero, r[0]);
    mul(r[3], r[0], r[1]);
    return true;
}
bool smallOrder(Point p) {  // [8]p is the neutral element
    Point q;
    for (int i = 0; i < 4; ++i) copy(q[i], p[i]);
    for (int i = 0; i < 3; ++i) pointAdd(q, q);
    uint8_t e[32], neutral[32] = {1};
    pointPack(e, q);
    return std::memcmp(e, neutral, 32) == 0;
}

// ---- scalars mod L
void modL(uint8_t r[32], int64_t x[64]) {
    for (int i = 63; i >= 32; --i) {
        int64_t c = 0;
        int j;
        for (j = i - 32; j < i - 12; ++j) {
            x[j] += c - 16 * x[i] * kL[j - (i - 32)];
            c = (x[j] + 128) >> 8;
            x[j] -= c * 256;
        }
        x[j] += c;
        x[i] = 0;
    }
    int64_t c = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += c - (x[31] >> 4) * kL[j];
        c = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; ++j) x[j] -= c * kL[j];
    for (int i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}
void reduce64(uint8_t r[32], const std::vector<uint8_t>& h) {  // a 64-byte hash mod L
    int64_t x[64];
    for (int i = 0; i < 64; ++i) x[i] = h[i];
    modL(r, x);
}
bool belowL(const uint8_t s[32]) {
    for (int i = 31; i >= 0; --i) {
        if (s[i] < kL[i]) return true;
        if (s[i] > kL[i]) return false;
    }
    return false;
}
std::vector<uint8_t> joined(std::initializer_list<std::pair<const uint8_t*, size_t>> parts) {
    std::vector<uint8_t> out;
    for (auto& [p, n] : parts) out.insert(out.end(), p, p + n);
    return out;
}

}  // namespace

void x25519(const uint8_t k[32], const uint8_t u[32], uint8_t out[32]) {  // (the Montgomery ladder of RFC 7748, 5)
    uint8_t z[32];
    std::memcpy(z, k, 32);
    z[31] = (uint8_t)((k[31] & 127) | 64), z[0] &= 248;
    Fe x, a, b, c, d, e, f;
    unpack(x, u);
    copy(b, x);
    copy(a, kZero), copy(c, kZero), copy(d, kZero);
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        select(a, b, r), select(c, d, r);
        add(e, a, c), sub(a, a, c), add(c, b, d), sub(b, b, d);
        square(d, e), square(f, a), mul(a, c, a), mul(c, b, e);
        add(e, a, c), sub(a, a, c), square(b, a), sub(c, d, f);
        mul(a, c, k121665), add(a, a, d), mul(c, c, a), mul(a, d, f);
        mul(d, b, x), square(b, e);
        select(a, b, r), select(c, d, r);
    }
    invert(c, c);
    mul(a, a, c);
    pack(out, a);
    std::memset(z, 0, 32);
}
void x25519Public(const uint8_t k[32], uint8_t out[32]) {
    const uint8_t nine[32] = {9};
    x25519(k, nine, out);
}

void ed25519Public(const uint8_t seed[32], uint8_t pub[32], const Sha512& sha) {
    std::vector<uint8_t> h = sha(std::vector<uint8_t>(seed, seed + 32));
    h[0] &= 248, h[31] &= 127, h[31] |= 64;
    Point p;
    scalarBase(p, h.data());
    pointPack(pub, p);
    std::fill(h.begin(), h.end(), 0);
}
void ed25519Sign(const uint8_t seed[32], const std::vector<uint8_t>& message, uint8_t sig[64], const Sha512& sha) {  // (RFC 8032, 5.1.6)
    std::vector<uint8_t> h = sha(std::vector<uint8_t>(seed, seed + 32));
    h[0] &= 248, h[31] &= 127, h[31] |= 64;
    uint8_t pub[32], r[32], k[32];
    Point p;
    scalarBase(p, h.data());
    pointPack(pub, p);
    reduce64(r, sha(joined({{h.data() + 32, 32}, {message.data(), message.size()}})));
    scalarBase(p, r);
    pointPack(sig, p);  // R
    reduce64(k, sha(joined({{sig, 32}, {pub, 32}, {message.data(), message.size()}})));
    int64_t x[64] = {0};
    for (int i = 0; i < 32; ++i) x[i] = r[i];
    for (int i = 0; i < 32; ++i)
        for (int j = 0; j < 32; ++j) x[i + j] += (int64_t)k[i] * h[j];
    modL(sig + 32, x);  // S = r + k a mod L
    std::fill(h.begin(), h.end(), 0);
    std::memset(r, 0, 32);
}
bool ed25519Verify(const uint8_t pub[32], const std::vector<uint8_t>& message, const uint8_t sig[64], const Sha512& sha) {
    Point a, r, p, q;
    if (!decodeNegated(a, pub) || smallOrder(a)) return false;
    if (!decodeNegated(r, sig) || smallOrder(r)) return false;
    if (!belowL(sig + 32)) return false;
    uint8_t k[32], t[32];
    reduce64(k, sha(joined({{sig, 32}, {pub, 32}, {message.data(), message.size()}})));
    scalarMult(p, a, k);  // [k](-A)
    scalarBase(q, sig + 32);  // [S]B
    pointAdd(p, q);
    pointPack(t, p);
    return std::memcmp(t, sig, 32) == 0;
}

}  // namespace tb::curve25519
