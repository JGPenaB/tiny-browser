// Media Source Extensions (see mse.h): the ISO BMFF byte stream parser, the track buffers and their coded frame
// processing (MSE 3.5.8), and the IMFMediaSource the media engine plays them from.
//
// One mutex per MediaSource guards everything here: the page's thread appends and removes while Media Foundation's
// threads start, pause, seek and ask the streams for samples.
#include "mse.h"

#include <mfapi.h>
#include <mferror.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")

namespace tb {

using Microsoft::WRL::ChainInterfaces;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t"), z = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, z - a + 1);
}

constexpr LONGLONG kSecond = 10000000;  // Media Foundation's unit of time is 100 ns
constexpr LONGLONG kReorderWindow = 10 * kSecond;  // how far a frame's decode time can be from its presentation time
constexpr LONGLONG kMaxGap = kSecond;  // a stream waits for data to fill a larger gap
constexpr uint64_t kMaxBox = 512u << 20;  // a box larger than this is not a byte stream this takes

LONGLONG ticks(uint64_t v, uint32_t timescale) {
    return (LONGLONG)(v / timescale) * kSecond + (LONGLONG)((v % timescale) * kSecond / timescale);
}
LONGLONG signedTicks(int64_t v, uint32_t timescale) { return v < 0 ? -ticks((uint64_t)-v, timescale) : ticks((uint64_t)v, timescale); }
LONGLONG secondsToTicks(double s) {
    if (s >= 9e11) return LLONG_MAX;
    if (s <= -9e11) return LLONG_MIN;
    return llround(s * kSecond);
}
double tickSeconds(LONGLONG t) { return t == LLONG_MAX ? INFINITY : (double)t / kSecond; }

constexpr uint32_t fourcc(const char (&s)[5]) {
    return (uint32_t)(uint8_t)s[0] << 24 | (uint32_t)(uint8_t)s[1] << 16 | (uint32_t)(uint8_t)s[2] << 8 | (uint8_t)s[3];
}
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

// Big-endian fields, read without running off the end: a short read sets ok to false and gives zeros
struct Bytes {
    const uint8_t* p;
    size_t n, i = 0;
    bool ok = true;
    Bytes(const uint8_t* p, size_t n) : p(p), n(n) {}
    bool has(size_t k) {
        if (n - i >= k) return true;
        ok = false;
        i = n;
        return false;
    }
    uint32_t u8() { return has(1) ? p[i++] : 0; }
    uint32_t u16() { return has(2) ? (i += 2, (uint32_t)p[i - 2] << 8 | p[i - 1]) : 0; }
    uint32_t u24() { return has(3) ? (i += 3, (uint32_t)p[i - 3] << 16 | (uint32_t)p[i - 2] << 8 | p[i - 1]) : 0; }
    uint32_t u32() { return has(4) ? (i += 4, be32(p + i - 4)) : 0; }
    uint64_t u64() { return has(8) ? (i += 8, be64(p + i - 8)) : 0; }
    void skip(size_t k) {
        if (has(k)) i += k;
    }
};

struct Box {
    uint32_t type;
    const uint8_t* body;
    size_t size;
};
// The boxes that exactly fill [p, p + n); false when they do not
bool boxesIn(const uint8_t* p, size_t n, std::vector<Box>& out) {
    size_t i = 0;
    while (n - i >= 8) {
        uint64_t size = be32(p + i);
        size_t header = 8;
        if (size == 1) {
            if (n - i < 16) return false;
            size = be64(p + i + 8);
            header = 16;
        } else if (size == 0) {
            size = n - i;
        }
        if (size < header || size > n - i) return false;
        out.push_back({be32(p + i + 4), p + i + header, (size_t)size - header});
        i += (size_t)size;
    }
    return i == n;
}
const Box* find(const std::vector<Box>& boxes, uint32_t type) {
    for (const Box& b : boxes)
        if (b.type == type) return &b;
    return nullptr;
}
bool children(const Box* b, std::vector<Box>& out, size_t skip = 0) { return b && b->size >= skip && boxesIn(b->body + skip, b->size - skip, out); }

// ---------------------------------------------------------------- initialization segments
struct Track {
    uint32_t id = 0;
    bool video = false;
    uint32_t timescale = 0;
    uint32_t width = 0, height = 0;  // video
    uint32_t profile = 0;
    std::vector<uint8_t> parameterSets;  // the SPS and PPS, each after a start code
    int nalLength = 4;
    uint32_t channels = 0, rate = 0;  // audio
    std::vector<uint8_t> audioConfig;  // the AudioSpecificConfig
    uint32_t defaultDuration = 0, defaultSize = 0, defaultFlags = 0;  // from trex
};
struct Init {
    std::vector<Track> tracks;
    double duration = NAN;
};

bool parseAvcC(const Box& box, Track& t) {
    Bytes b(box.body, box.size);
    b.u8();  // configurationVersion
    t.profile = b.u8();
    b.u16();  // profile compatibility, level
    t.nalLength = (int)(b.u8() & 3) + 1;
    if (t.nalLength == 3) return false;
    static const uint8_t start[] = {0, 0, 0, 1};
    for (int set = 0; set < 2; ++set) {
        uint32_t count = set == 0 ? b.u8() & 31 : b.u8();
        for (uint32_t k = 0; k < count && b.ok; ++k) {
            uint32_t len = b.u16();
            if (!b.has(len)) break;
            t.parameterSets.insert(t.parameterSets.end(), start, start + 4);
            t.parameterSets.insert(t.parameterSets.end(), b.p + b.i, b.p + b.i + len);
            b.i += len;
        }
    }
    return b.ok;
}

// esds: ES_Descriptor, DecoderConfigDescriptor, DecoderSpecificInfo (ISO/IEC 14496-1 7.2.6), for the
// AudioSpecificConfig
bool parseEsds(const Box& box, Track& t) {
    Bytes b(box.body, box.size);
    b.u32();  // version and flags
    auto descriptor = [&](uint32_t want) -> size_t {
        if (b.u8() != want) return 0;
        size_t len = 0;
        for (int k = 0; k < 4; ++k) {
            uint32_t c = b.u8();
            len = len << 7 | (c & 0x7F);
            if (!(c & 0x80)) break;
        }
        return b.ok ? len : 0;
    };
    if (!descriptor(3)) return false;
    b.u16();  // ES_ID
    uint32_t flags = b.u8();
    if (flags & 0x80) b.u16();
    if (flags & 0x40) b.skip(b.u8());
    if (flags & 0x20) b.u16();
    if (!descriptor(4)) return false;
    uint32_t objectType = b.u8();
    if (objectType != 0x40 && objectType != 0x66 && objectType != 0x67 && objectType != 0x68) return false;  // AAC
    b.skip(12);  // stream type, buffer size, bit rates
    size_t len = descriptor(5);
    if (!len || !b.has(len)) return false;
    t.audioConfig.assign(b.p + b.i, b.p + b.i + len);
    // AudioSpecificConfig (14496-3 1.6.2.1): the object type, the sampling frequency, the channel configuration
    static const uint32_t rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    uint64_t bits = 0;
    for (size_t k = 0; k < 8; ++k) bits = bits << 8 | (k < len ? t.audioConfig[k] : 0);
    int at = 64;
    auto take = [&](int n) {
        at -= n;
        return (uint32_t)(bits >> at) & ((1u << n) - 1);
    };
    if (take(5) == 31) take(6);
    uint32_t freq = take(4);
    uint32_t rate = freq == 15 ? take(24) : freq < 13 ? rates[freq] : 0;
    uint32_t channels = take(4);
    if (rate) t.rate = rate;
    if (channels >= 1 && channels <= 7) t.channels = channels == 7 ? 8 : channels;
    return t.rate && t.channels;
}

bool parseTrack(const Box& trak, Track& t, bool& usable) {
    usable = false;
    std::vector<Box> kids, mdia, minf, stbl;
    if (!children(&trak, kids)) return false;
    const Box* tkhd = find(kids, fourcc("tkhd"));
    if (!tkhd) return false;
    Bytes h(tkhd->body, tkhd->size);
    h.skip(h.u8() == 1 ? 3 + 16 : 3 + 8);
    t.id = h.u32();
    if (!h.ok || !children(find(kids, fourcc("mdia")), mdia)) return false;
    const Box* mdhd = find(mdia, fourcc("mdhd"));
    const Box* hdlr = find(mdia, fourcc("hdlr"));
    if (!mdhd || !hdlr || hdlr->size < 12) return false;
    Bytes m(mdhd->body, mdhd->size);
    m.skip(m.u8() == 1 ? 3 + 16 : 3 + 8);
    t.timescale = m.u32();
    if (!m.ok || !t.timescale) return false;
    uint32_t handler = be32(hdlr->body + 8);
    if (handler != fourcc("vide") && handler != fourcc("soun")) return true;  // text, metadata: tracks this does not play
    t.video = handler == fourcc("vide");
    if (!children(find(mdia, fourcc("minf")), minf) || !children(find(minf, fourcc("stbl")), stbl)) return false;
    const Box* stsd = find(stbl, fourcc("stsd"));
    std::vector<Box> entries;
    if (!stsd || !children(stsd, entries, 8) || entries.empty()) return false;
    const Box& e = entries[0];
    std::vector<Box> inner;
    if (t.video) {
        if (e.type != fourcc("avc1") && e.type != fourcc("avc3")) return false;  // encrypted, HEVC, VP9, AV1: not taken
        if (e.size < 78 || !boxesIn(e.body + 78, e.size - 78, inner)) return false;
        t.width = (uint32_t)e.body[24] << 8 | e.body[25];
        t.height = (uint32_t)e.body[26] << 8 | e.body[27];
        const Box* avcC = find(inner, fourcc("avcC"));
        if (!avcC || !parseAvcC(*avcC, t)) return false;
    } else {
        if (e.type != fourcc("mp4a") || e.size < 28) return false;
        uint32_t version = (uint32_t)e.body[8] << 8 | e.body[9];
        size_t skip = version == 1 ? 28 + 16 : version == 2 ? 28 + 36 : 28;  // QuickTime sound descriptions
        if (e.size < skip || !boxesIn(e.body + skip, e.size - skip, inner)) return false;
        t.channels = (uint32_t)e.body[16] << 8 | e.body[17];
        t.rate = be32(e.body + 24) >> 16;
        const Box* esds = find(inner, fourcc("esds"));
        if (!esds || !parseEsds(*esds, t)) return false;
    }
    usable = true;
    return true;
}

bool parseInit(const uint8_t* p, size_t n, Init& in) {
    std::vector<Box> moov;
    if (!boxesIn(p, n, moov)) return false;
    uint32_t movieScale = 0;
    if (const Box* mvhd = find(moov, fourcc("mvhd"))) {
        Bytes b(mvhd->body, mvhd->size);
        bool v1 = b.u8() == 1;
        b.skip(v1 ? 3 + 16 : 3 + 8);
        movieScale = b.u32();
        uint64_t d = v1 ? b.u64() : b.u32();
        if (b.ok && movieScale && d && d != (v1 ? UINT64_MAX : UINT32_MAX)) in.duration = (double)d / movieScale;
    }
    std::vector<Box> mvex;
    if (const Box* x = find(moov, fourcc("mvex")); x && !children(x, mvex)) return false;
    if (const Box* mehd = find(mvex, fourcc("mehd")); mehd && movieScale) {
        Bytes b(mehd->body, mehd->size);
        uint64_t d = b.u8() == 1 ? (b.skip(3), b.u64()) : (b.skip(3), b.u32());
        if (b.ok && d) in.duration = (double)d / movieScale;
    }
    for (const Box& box : moov) {
        if (box.type != fourcc("trak")) continue;
        Track t;
        bool usable = false;
        if (!parseTrack(box, t, usable)) return false;
        if (!usable) continue;
        for (const Box& x : mvex) {
            if (x.type != fourcc("trex") || x.size < 24 || be32(x.body + 4) != t.id) continue;
            t.defaultDuration = be32(x.body + 12);
            t.defaultSize = be32(x.body + 16);
            t.defaultFlags = be32(x.body + 20);
        }
        in.tracks.push_back(std::move(t));
    }
    return true;
}

// ---------------------------------------------------------------- track buffers
struct Frame {
    LONGLONG pts, dts, duration;
    bool key;
    uint32_t append;  // which append it came in
    std::vector<uint8_t> data;  // H.264 with start codes, the parameter sets ahead of a key frame; or raw AAC
};
struct TrackBuffer {
    Track track;  // as the latest initialization segment describes it
    std::vector<Frame> frames;  // in decode order
    uint64_t nextDecodeTime = 0;  // in the track's timescale: where a fragment without a tfdt starts
    // the coded frame processing algorithm's variables (MSE 3.5.8)
    bool lastDtsSet = false, highestEndSet = false, needRandomAccess = true;
    LONGLONG lastDts = 0, lastDuration = 0, highestEnd = 0;
};
struct Sample {  // a sample a moof describes, waiting for the mdat that holds it
    uint32_t track;
    uint64_t pos;
    uint32_t size;
    LONGLONG dts, pts, duration;
    bool key;
};
using Ranges = std::vector<std::pair<LONGLONG, LONGLONG>>;

Ranges trackRanges(const TrackBuffer& tb) {
    Ranges iv;
    LONGLONG longest = 0;
    for (const Frame& f : tb.frames) {
        iv.push_back({f.pts, f.pts + f.duration});
        longest = std::max(longest, f.duration);
    }
    std::sort(iv.begin(), iv.end());
    Ranges out;
    LONGLONG slack = std::max<LONGLONG>(2 * longest, 10000);  // gaps smaller than two frames do not split a range
    for (auto& r : iv) {
        if (!out.empty() && r.first <= out.back().second + slack) out.back().second = std::max(out.back().second, r.second);
        else out.push_back(r);
    }
    return out;
}
Ranges intersect(const Ranges& a, const Ranges& b) {
    Ranges out;
    for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
        LONGLONG s = std::max(a[i].first, b[j].first), e = std::min(a[i].second, b[j].second);
        if (s < e) out.push_back({s, e});
        if (a[i].second < b[j].second) ++i;
        else ++j;
    }
    return out;
}

// Removes the frames presented in [from, to) (or [from, to]) and those decoded after them up to the next random
// access point, which cannot be decoded without them (MSE 3.5.8 step 14, 3.5.9). Frames of the append in progress are
// the ones being added and stay.
void removeFrames(TrackBuffer& tb, LONGLONG from, LONGLONG to, bool inclusive, uint32_t keep) {
    std::vector<Frame>& v = tb.frames;
    if (v.empty()) return;
    auto byDts = [](const Frame& f, LONGLONG d) { return f.dts < d; };
    size_t a = std::lower_bound(v.begin(), v.end(), from == LLONG_MIN ? LLONG_MIN : from - kReorderWindow, byDts) - v.begin();
    std::vector<char> drop;
    size_t first = v.size();
    for (size_t i = a; i < v.size(); ++i) {
        if (to != LLONG_MAX && v[i].dts > to + kReorderWindow) break;
        bool in = v[i].pts >= from && (inclusive ? v[i].pts <= to : v[i].pts < to);
        if (!in || v[i].append == keep) continue;
        if (drop.empty()) drop.assign(v.size(), 0);
        drop[i] = 1;
        first = std::min(first, i);
    }
    if (drop.empty()) return;
    bool following = false;
    for (size_t i = first; i < v.size(); ++i) {
        if (drop[i]) following = true;
        else if (v[i].append == keep) continue;
        else if (v[i].key) following = false;
        else if (following) drop[i] = 1;
    }
    size_t w = 0;
    for (size_t i = 0; i < v.size(); ++i)
        if (!drop[i]) {
            if (w != i) v[w] = std::move(v[i]);
            ++w;
        }
    v.resize(w);
}

// A SourceBuffer: its track buffers, its segment parser, and the coded frame processing state
struct Buffer {
    bool video = false;  // its type allows video
    bool gotInit = false;
    std::vector<TrackBuffer> tracks;
    std::vector<uint8_t> input;  // bytes not yet parsed
    uint64_t inputPos = 0;  // where input[0] is in the byte stream
    std::vector<Sample> samples;  // a media segment's, parsed from its moof
    double offset = 0;  // timestampOffset
    LONGLONG windowStart = 0, windowEnd = LLONG_MAX;
    bool sequence = false, groupStartSet = false;
    LONGLONG groupStart = 0, groupEnd = 0;
    uint32_t appends = 0;
    TrackBuffer* track(uint32_t id) {
        for (TrackBuffer& t : tracks)
            if (t.track.id == id) return &t;
        return nullptr;
    }
    bool parsingMedia() const { return !samples.empty(); }
};

bool parseMoof(Buffer& b, const uint8_t* p, size_t n, uint64_t moofPos) {
    std::vector<Box> moof;
    if (!boxesIn(p, n, moof)) return false;
    b.samples.clear();
    uint64_t previousEnd = moofPos;  // where the last track fragment's data ended
    bool firstTraf = true;
    for (const Box& traf : moof) {
        if (traf.type != fourcc("traf")) continue;
        std::vector<Box> kids;
        if (!children(&traf, kids)) return false;
        const Box* tfhd = find(kids, fourcc("tfhd"));
        if (!tfhd) return false;
        Bytes h(tfhd->body, tfhd->size);
        uint32_t flags = h.u32() & 0xFFFFFF;
        uint32_t id = h.u32();
        TrackBuffer* tb = b.track(id);
        if (!tb) continue;  // a track this SourceBuffer does not keep
        const Track& t = tb->track;
        if (flags & 0x1) return false;  // base-data-offset-present: an offset into a file, not into a byte stream
        if (flags & 0x2) h.u32();
        uint32_t defDuration = flags & 0x8 ? h.u32() : t.defaultDuration;
        uint32_t defSize = flags & 0x10 ? h.u32() : t.defaultSize;
        uint32_t defFlags = flags & 0x20 ? h.u32() : t.defaultFlags;
        if (!h.ok) return false;
        uint64_t base = flags & 0x20000 || firstTraf ? moofPos : previousEnd;
        firstTraf = false;
        uint64_t decode = tb->nextDecodeTime;
        if (const Box* tfdt = find(kids, fourcc("tfdt"))) {
            Bytes d(tfdt->body, tfdt->size);
            decode = d.u8() == 1 ? (d.skip(3), d.u64()) : (d.skip(3), d.u32());
            if (!d.ok) return false;
        }
        uint64_t pos = base;
        for (const Box& trun : kids) {
            if (trun.type != fourcc("trun")) continue;
            Bytes r(trun.body, trun.size);
            uint32_t vf = r.u32();
            uint32_t version = vf >> 24, rf = vf & 0xFFFFFF;
            uint32_t count = r.u32();
            if (rf & 0x1) pos = base + (int64_t)(int32_t)r.u32();
            bool haveFirst = rf & 0x4;
            uint32_t firstFlags = haveFirst ? r.u32() : 0;
            size_t perSample = (rf & 0x100 ? 4 : 0) + (rf & 0x200 ? 4 : 0) + (rf & 0x400 ? 4 : 0) + (rf & 0x800 ? 4 : 0);
            if (!r.ok || (perSample && count > (r.n - r.i) / perSample) || count > (1u << 20)) return false;
            for (uint32_t k = 0; k < count; ++k) {
                uint32_t duration = rf & 0x100 ? r.u32() : defDuration;
                uint32_t size = rf & 0x200 ? r.u32() : defSize;
                uint32_t sflags = rf & 0x400 ? r.u32() : k == 0 && haveFirst ? firstFlags : defFlags;
                int64_t cto = rf & 0x800 ? (version ? (int64_t)(int32_t)r.u32() : (int64_t)r.u32()) : 0;
                LONGLONG dts = ticks(decode, t.timescale);
                b.samples.push_back({id, pos, size, dts, dts + signedTicks(cto, t.timescale), ticks(duration, t.timescale), !(sflags & 0x10000)});
                pos += size;
                decode += duration;
            }
            if (!r.ok) return false;
        }
        tb->nextDecodeTime = decode;
        previousEnd = pos;
    }
    return true;
}

bool toAnnexB(const Track& t, const uint8_t* p, size_t n, bool key, std::vector<uint8_t>& out) {
    static const uint8_t start[] = {0, 0, 0, 1};
    out.reserve(n + 16 + (key ? t.parameterSets.size() : 0));
    if (key) out.insert(out.end(), t.parameterSets.begin(), t.parameterSets.end());
    size_t i = 0, L = (size_t)t.nalLength;
    while (i < n) {
        if (n - i < L) return false;
        size_t len = 0;
        for (size_t k = 0; k < L; ++k) len = len << 8 | p[i + k];
        i += L;
        if (len > n - i) return false;
        out.insert(out.end(), start, start + 4);
        out.insert(out.end(), p + i, p + i + len);
        i += len;
    }
    return true;
}

// The coded frame processing algorithm (MSE 3.5.8) for one frame
void processFrame(Buffer& b, TrackBuffer& tb, Frame f, MseSource::AppendResult& result) {
    const LONGLONG pts0 = f.pts, dts0 = f.dts;
    for (int pass = 0; pass < 2; ++pass) {
        if (b.sequence && b.groupStartSet) {  // a coded frame group starts where the last one ended
            b.offset = (double)(b.groupStart - pts0) / kSecond;
            b.groupEnd = b.groupStart;
            for (TrackBuffer& t : b.tracks) t.needRandomAccess = true;
            b.groupStartSet = false;
        }
        LONGLONG offset = secondsToTicks(b.offset);
        f.pts = pts0 + offset;
        f.dts = dts0 + offset;
        if (tb.lastDtsSet && (f.dts < tb.lastDts || f.dts - tb.lastDts > 2 * tb.lastDuration)) {  // a discontinuity
            if (b.sequence) {
                b.groupStart = b.groupEnd;
                b.groupStartSet = true;
            } else {
                b.groupEnd = f.pts;
            }
            for (TrackBuffer& t : b.tracks) {
                t.lastDtsSet = t.highestEndSet = false;
                t.needRandomAccess = true;
            }
            continue;
        }
        break;
    }
    LONGLONG end = f.pts + f.duration;
    if (f.pts < b.windowStart || end > b.windowEnd) {  // outside the append window
        tb.needRandomAccess = true;
        return;
    }
    if (tb.needRandomAccess) {
        if (!f.key) return;
        tb.needRandomAccess = false;
    }
    if (!tb.highestEndSet) removeFrames(tb, f.pts, end, false, b.appends);
    else if (tb.highestEnd <= f.pts) removeFrames(tb, tb.highestEnd, end, true, b.appends);
    tb.lastDts = f.dts;
    tb.lastDuration = f.duration;
    tb.lastDtsSet = true;
    if (!tb.highestEndSet || end > tb.highestEnd) {
        tb.highestEnd = end;
        tb.highestEndSet = true;
    }
    if (end > b.groupEnd) b.groupEnd = end;
    result.groupEnd = std::max(result.groupEnd, tickSeconds(b.groupEnd));
    auto at = std::upper_bound(tb.frames.begin(), tb.frames.end(), f.dts, [](LONGLONG d, const Frame& x) { return d < x.dts; });
    tb.frames.insert(at, std::move(f));
}

// The samples of the pending moof that this mdat (its payload at payloadPos) holds
bool mediaData(Buffer& b, const uint8_t* p, size_t n, uint64_t payloadPos, MseSource::AppendResult& result) {
    std::vector<Sample> later;
    for (const Sample& s : b.samples) {
        if (s.pos < payloadPos) continue;  // in an earlier mdat that did not have it
        if (s.pos + s.size > payloadPos + n) {
            later.push_back(s);
            continue;
        }
        TrackBuffer* tb = b.track(s.track);
        if (!tb) continue;
        Frame f{s.pts, s.dts, s.duration, s.key, b.appends, {}};
        const uint8_t* data = p + (s.pos - payloadPos);
        if (tb->track.video) {
            if (!toAnnexB(tb->track, data, s.size, s.key, f.data)) return false;
        } else {
            f.data.assign(data, data + s.size);
        }
        processFrame(b, *tb, std::move(f), result);
    }
    b.samples.swap(later);
    return true;
}

// ---------------------------------------------------------------- the media source the engine plays
struct State;
class SourceCom;

class StreamCom : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ChainInterfaces<IMFMediaStream, IMFMediaEventGenerator>> {
public:
    ComPtr<SourceCom> source;
    ComPtr<IMFStreamDescriptor> descriptor;
    ComPtr<IMFMediaEventQueue> queue;
    size_t index = 0;
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** e) override { return queue->GetEvent(flags, e); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* st) override { return queue->BeginGetEvent(cb, st); }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* r, IMFMediaEvent** e) override { return queue->EndGetEvent(r, e); }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT hr, const PROPVARIANT* v) override { return queue->QueueEventParamVar(t, g, hr, v); }
    STDMETHODIMP GetMediaSource(IMFMediaSource** out) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** out) override { return descriptor.CopyTo(out); }
    STDMETHODIMP RequestSample(IUnknown* token) override;
};

class SourceCom : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ChainInterfaces<IMFMediaSource, IMFMediaEventGenerator>> {
public:
    struct Reader {  // a stream's place in its track buffer
        ComPtr<StreamCom> stream;
        int sb = 0;
        size_t track = 0;
        bool active = false, ended = false;
        bool seeking = true;  // to target: the frame to start from is not found yet
        LONGLONG target = 0;
        LONGLONG lastDts = 0, expected = 0;  // the last frame given, and when the next one is due
        bool discontinuity = true;
        std::deque<ComPtr<IUnknown>> requests;
    };
    std::weak_ptr<State> state;
    ComPtr<IMFMediaEventQueue> queue;
    ComPtr<IMFPresentationDescriptor> presentation;
    std::vector<Reader> readers;  // these and the rest are guarded by the State's mutex
    enum class Run { Stopped, Started, Paused } run = Run::Stopped;
    bool shut = false, buffering = false, presentationEnded = false;

    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** e) override { return queue->GetEvent(flags, e); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* st) override { return queue->BeginGetEvent(cb, st); }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* r, IMFMediaEvent** e) override { return queue->EndGetEvent(r, e); }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT hr, const PROPVARIANT* v) override { return queue->QueueEventParamVar(t, g, hr, v); }
    STDMETHODIMP GetCharacteristics(DWORD* out) override;
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** out) override;
    STDMETHODIMP Start(IMFPresentationDescriptor* pd, const GUID* format, const PROPVARIANT* position) override;
    STDMETHODIMP Stop() override;
    STDMETHODIMP Pause() override;
    STDMETHODIMP Shutdown() override;

    HRESULT request(size_t index, IUnknown* token);
    void deliver(State& st);  // with the State's mutex held
    void shutdownQueues();
};

struct State : MseSource, std::enable_shared_from_this<State> {
    std::mutex mu;
    double duration = NAN;
    bool ended = false;
    std::map<int, Buffer> buffers;  // by id, which is the order they were added in
    ComPtr<IMFAsyncCallback> waiting;  // the engine, waiting for the source
    ComPtr<IUnknown> waitingState;
    ComPtr<SourceCom> com;
    ~State() override {
        if (com) com->shutdownQueues();
    }
    Buffer* buffer(int sb) {
        auto it = buffers.find(sb);
        return it == buffers.end() ? nullptr : &it->second;
    }
    void handOver();
    HRESULT makeSource(ComPtr<SourceCom>& out);

    void setDuration(double seconds) override {
        std::lock_guard<std::mutex> lk(mu);
        duration = seconds;
        if (com && com->presentation && std::isfinite(seconds)) com->presentation->SetUINT64(MF_PD_DURATION, (UINT64)secondsToTicks(seconds));
    }
    void setEnded(bool e) override {
        std::lock_guard<std::mutex> lk(mu);
        ended = e;
        if (com) com->deliver(*this);
    }
    int addBuffer(int sb, const std::string& type) override {
        if (!mse_type_supported(type)) return -1;
        std::lock_guard<std::mutex> lk(mu);
        if (com) return -2;
        Buffer& b = buffers[sb];
        b.video = lower(trim(type)).rfind("video/", 0) == 0;
        return 0;
    }
    void removeBuffer(int sb) override {
        std::lock_guard<std::mutex> lk(mu);
        buffers.erase(sb);
        if (com) com->deliver(*this);
    }
    AppendResult append(int sb, const uint8_t* data, size_t n) override;
    void remove(int sb, double start, double end) override;
    void resetParser(int sb) override {
        std::lock_guard<std::mutex> lk(mu);
        if (Buffer* b = buffer(sb)) reset(*b);
    }
    static void reset(Buffer& b) {  // the reset parser state algorithm (MSE 3.5.2)
        b.input.clear();
        b.samples.clear();
        for (TrackBuffer& t : b.tracks) {
            t.lastDtsSet = t.highestEndSet = false;
            t.needRandomAccess = true;
        }
        if (b.sequence) {
            b.groupStart = b.groupEnd;
            b.groupStartSet = true;
        }
    }
    std::vector<double> buffered(int sb) override {
        std::lock_guard<std::mutex> lk(mu);
        std::vector<double> out;
        Buffer* b = buffer(sb);
        if (!b || b->tracks.empty()) return out;
        std::vector<Ranges> each;
        LONGLONG highest = LLONG_MIN;
        for (TrackBuffer& t : b->tracks) {
            each.push_back(trackRanges(t));
            if (!each.back().empty()) highest = std::max(highest, each.back().back().second);
        }
        Ranges r;
        for (size_t i = 0; i < each.size(); ++i) {
            if (ended && !each[i].empty()) each[i].back().second = highest;  // the ended state's extension (MSE 3.1)
            r = i == 0 ? each[i] : intersect(r, each[i]);
        }
        for (auto& x : r) {
            out.push_back(tickSeconds(x.first));
            out.push_back(tickSeconds(x.second));
        }
        return out;
    }
    double highestPresentationTime(int sb) override {
        std::lock_guard<std::mutex> lk(mu);
        Buffer* b = buffer(sb);
        LONGLONG h = LLONG_MIN;
        if (b)
            for (TrackBuffer& t : b->tracks)
                for (Frame& f : t.frames) h = std::max(h, f.pts);
        return h == LLONG_MIN ? NAN : tickSeconds(h);
    }
    double timestampOffset(int sb) override {
        std::lock_guard<std::mutex> lk(mu);
        Buffer* b = buffer(sb);
        return b ? b->offset : 0;
    }
    bool setTimestampOffset(int sb, double seconds) override {
        std::lock_guard<std::mutex> lk(mu);
        Buffer* b = buffer(sb);
        if (!b || b->parsingMedia()) return false;
        b->offset = seconds;
        if (b->sequence) {
            b->groupStart = secondsToTicks(seconds);
            b->groupStartSet = true;
        }
        return true;
    }
    bool setSequenceMode(int sb, bool sequence) override {
        std::lock_guard<std::mutex> lk(mu);
        Buffer* b = buffer(sb);
        if (!b || b->parsingMedia()) return false;
        b->sequence = sequence;
        if (sequence) {
            b->groupStart = b->groupEnd;
            b->groupStartSet = true;
        }
        return true;
    }
    void setAppendWindow(int sb, double start, double end) override {
        std::lock_guard<std::mutex> lk(mu);
        if (Buffer* b = buffer(sb)) {
            b->windowStart = secondsToTicks(start);
            b->windowEnd = secondsToTicks(end);
        }
    }
    HRESULT attach(IMFAsyncCallback* callback, IUnknown* st) override {
        std::lock_guard<std::mutex> lk(mu);
        waiting = callback;
        waitingState = st;
        com.Reset();  // one an earlier player had: that player shuts it down
        handOver();
        return S_OK;
    }
    void detach() override {
        std::lock_guard<std::mutex> lk(mu);
        waiting.Reset();
        waitingState.Reset();
        com.Reset();  // its player shuts it down
        buffers.clear();
        ended = false;
        duration = NAN;
    }
};

STDMETHODIMP StreamCom::GetMediaSource(IMFMediaSource** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    return source ? source.CopyTo(out) : MF_E_SHUTDOWN;
}
STDMETHODIMP StreamCom::RequestSample(IUnknown* token) { return source ? source->request(index, token) : MF_E_SHUTDOWN; }

STDMETHODIMP SourceCom::GetCharacteristics(DWORD* out) {
    if (!out) return E_POINTER;
    *out = MFMEDIASOURCE_CAN_SEEK | MFMEDIASOURCE_CAN_PAUSE;
    return shut ? MF_E_SHUTDOWN : S_OK;
}
STDMETHODIMP SourceCom::CreatePresentationDescriptor(IMFPresentationDescriptor** out) {
    if (!out) return E_POINTER;
    auto st = state.lock();
    if (!st) return MF_E_SHUTDOWN;
    std::lock_guard<std::mutex> lk(st->mu);
    if (shut) return MF_E_SHUTDOWN;
    return presentation->Clone(out);
}
STDMETHODIMP SourceCom::Start(IMFPresentationDescriptor* pd, const GUID* format, const PROPVARIANT* position) {
    if (!pd || !position) return E_INVALIDARG;
    if (format && *format != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
    if (position->vt != VT_EMPTY && position->vt != VT_I8) return MF_E_UNSUPPORTED_TIME_FORMAT;
    auto st = state.lock();
    if (!st) return MF_E_SHUTDOWN;
    std::lock_guard<std::mutex> lk(st->mu);
    if (shut) return MF_E_SHUTDOWN;
    bool seek = position->vt == VT_I8, fromStop = run == Run::Stopped;
    LONGLONG at = seek ? position->hVal.QuadPart : 0;
    bool seeked = seek && !fromStop;  // a seek while started or paused
    DWORD count = 0;
    pd->GetStreamDescriptorCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        BOOL selected = FALSE;
        ComPtr<IMFStreamDescriptor> sd;
        DWORD id = 0;
        if (FAILED(pd->GetStreamDescriptorByIndex(i, &selected, &sd)) || FAILED(sd->GetStreamIdentifier(&id)) || id < 1 || id > readers.size()) continue;
        Reader& r = readers[id - 1];
        if (!selected) {
            r.active = false;
            r.requests.clear();
            continue;
        }
        ComPtr<IUnknown> unk;
        r.stream.As(&unk);
        queue->QueueEventParamUnk(r.active ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK, unk.Get());
        r.active = true;
        if (seek || fromStop) {
            r.seeking = true;
            r.target = at;
            r.ended = false;
            r.discontinuity = true;
        }
    }
    if (seek || fromStop) presentationEnded = false;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (seek || fromStop) {
        v.vt = VT_I8;
        v.hVal.QuadPart = at;
    }
    queue->QueueEventParamVar(seeked ? MESourceSeeked : MESourceStarted, GUID_NULL, S_OK, &v);
    for (Reader& r : readers)
        if (r.active) r.stream->queue->QueueEventParamVar(seeked ? MEStreamSeeked : MEStreamStarted, GUID_NULL, S_OK, &v);
    run = Run::Started;
    deliver(*st);
    return S_OK;
}
STDMETHODIMP SourceCom::Stop() {
    auto st = state.lock();
    if (!st) return MF_E_SHUTDOWN;
    std::lock_guard<std::mutex> lk(st->mu);
    if (shut) return MF_E_SHUTDOWN;
    queue->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    for (Reader& r : readers) {
        r.requests.clear();
        if (r.active) r.stream->queue->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    }
    run = Run::Stopped;
    buffering = false;
    return S_OK;
}
STDMETHODIMP SourceCom::Pause() {
    auto st = state.lock();
    if (!st) return MF_E_SHUTDOWN;
    std::lock_guard<std::mutex> lk(st->mu);
    if (shut) return MF_E_SHUTDOWN;
    if (run != Run::Started) return MF_E_INVALID_STATE_TRANSITION;
    queue->QueueEventParamVar(MESourcePaused, GUID_NULL, S_OK, nullptr);
    for (Reader& r : readers)
        if (r.active) r.stream->queue->QueueEventParamVar(MEStreamPaused, GUID_NULL, S_OK, nullptr);
    run = Run::Paused;
    return S_OK;
}
void SourceCom::shutdownQueues() {
    shut = true;
    queue->Shutdown();
    for (Reader& r : readers) r.stream->queue->Shutdown();
    readers.clear();  // the streams keep the source until the engine lets go of them
}
STDMETHODIMP SourceCom::Shutdown() {
    auto st = state.lock();
    if (!st) {  // the page has let go of the MediaSource: nothing else can be in here
        if (!shut) shutdownQueues();
        return S_OK;
    }
    std::lock_guard<std::mutex> lk(st->mu);
    if (!shut) shutdownQueues();
    return S_OK;
}
HRESULT SourceCom::request(size_t index, IUnknown* token) {
    auto st = state.lock();
    if (!st) return MF_E_SHUTDOWN;
    std::lock_guard<std::mutex> lk(st->mu);
    if (shut) return MF_E_SHUTDOWN;
    if (index >= readers.size()) return E_INVALIDARG;
    Reader& r = readers[index];
    if (r.ended) return MF_E_END_OF_STREAM;
    if (!r.active || run == Run::Stopped) return MF_E_INVALIDREQUEST;
    r.requests.push_back(token);
    deliver(*st);
    return S_OK;
}

// The frame to start from for a seek to target: the last random access point at or before it, when what is buffered
// runs on from there to the target; or one just after it (a target before the first frame). -1 when there is none.
long startFrame(const TrackBuffer& tb, LONGLONG target) {
    const std::vector<Frame>& v = tb.frames;
    long best = -1;
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].key && v[i].pts <= target + 10000 && (best < 0 || v[i].pts > v[best].pts)) best = (long)i;
    if (best >= 0) {
        for (auto& r : trackRanges(tb))
            if (r.first <= v[best].pts && v[best].pts < r.second) return r.second > target ? best : -1;
        return -1;
    }
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].key && v[i].pts > target && v[i].pts - target <= kSecond && (best < 0 || v[i].pts < v[best].pts)) best = (long)i;
    return best;
}

void SourceCom::deliver(State& st) {
    if (shut || run != Run::Started) return;
    bool starving = false;
    for (Reader& r : readers) {
        if (!r.active || r.ended) continue;
        Buffer* b = st.buffer(r.sb);
        TrackBuffer* tb = b && r.track < b->tracks.size() ? &b->tracks[r.track] : nullptr;
        while (!r.requests.empty()) {
            long idx = -1;
            bool jump = false;
            if (tb && r.seeking) {
                idx = startFrame(*tb, r.target);
            } else if (tb) {
                std::vector<Frame>& v = tb->frames;
                auto it = std::upper_bound(v.begin(), v.end(), r.lastDts, [](LONGLONG d, const Frame& x) { return d < x.dts; });
                if (it != v.end() && !(it != v.begin() && (it - 1)->dts == r.lastDts)) {
                    // what followed the last frame given was replaced or removed: on from the next random access point
                    while (it != v.end() && !it->key) ++it;
                    jump = true;
                }
                if (it != v.end() && (st.ended || it->dts <= r.expected + kMaxGap)) idx = (long)(it - v.begin());
            }
            if (idx < 0) {
                if (st.ended || !tb) {
                    r.ended = true;
                    r.requests.clear();
                    r.stream->queue->QueueEventParamVar(MEEndOfStream, GUID_NULL, S_OK, nullptr);
                } else {
                    starving = true;
                }
                break;
            }
            const Frame& f = tb->frames[(size_t)idx];
            ComPtr<IMFMediaBuffer> buf;
            ComPtr<IMFSample> sample;
            BYTE* p = nullptr;
            if (FAILED(MFCreateMemoryBuffer((DWORD)f.data.size(), &buf)) || FAILED(buf->Lock(&p, nullptr, nullptr))) break;
            memcpy(p, f.data.data(), f.data.size());
            buf->Unlock();
            buf->SetCurrentLength((DWORD)f.data.size());
            if (FAILED(MFCreateSample(&sample))) break;
            sample->AddBuffer(buf.Get());
            sample->SetSampleTime(f.pts);
            sample->SetSampleDuration(f.duration);
            if (f.key) sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            if (r.discontinuity || jump) sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
            if (r.requests.front()) sample->SetUnknown(MFSampleExtension_Token, r.requests.front().Get());
            r.seeking = r.discontinuity = false;
            r.lastDts = f.dts;
            r.expected = f.dts + f.duration;
            r.requests.pop_front();
            r.stream->queue->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
        }
    }
    bool allEnded = !readers.empty();
    for (Reader& r : readers)
        if (r.active && !r.ended) allEnded = false;
    if (allEnded && !presentationEnded) {
        presentationEnded = true;
        queue->QueueEventParamVar(MEEndOfPresentation, GUID_NULL, S_OK, nullptr);
    }
    if (starving != buffering) {  // the player waits (HTML: "waiting") until the data comes
        buffering = starving;
        queue->QueueEventParamVar(starving ? MEBufferingStarted : MEBufferingStopped, GUID_NULL, S_OK, nullptr);
    }
}

ComPtr<IMFMediaType> mediaTypeOf(const Track& t) {
    ComPtr<IMFMediaType> mt;
    if (FAILED(MFCreateMediaType(&mt))) return nullptr;
    if (t.video) {
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        if (t.width && t.height) MFSetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, t.width, t.height);
        MFSetAttributeRatio(mt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (t.profile) mt->SetUINT32(MF_MT_MPEG2_PROFILE, t.profile);
        if (!t.parameterSets.empty()) mt->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, t.parameterSets.data(), (UINT32)t.parameterSets.size());
    } else {
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        mt->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, t.rate);
        mt->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, t.channels);
        mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        mt->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);  // raw AAC frames
        mt->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0xFE);
        // what follows WAVEFORMATEX in HEAACWAVEINFO (payload type, profile and level, reserved), then the
        // AudioSpecificConfig
        std::vector<uint8_t> info(12, 0);
        info[2] = 0xFE;
        info.insert(info.end(), t.audioConfig.begin(), t.audioConfig.end());
        mt->SetBlob(MF_MT_USER_DATA, info.data(), (UINT32)info.size());
    }
    return mt;
}

// Once the engine waits for the source and every SourceBuffer has had its initialization segment (MSE: the media
// element reaches HAVE_METADATA), the source is made from their tracks and handed over
void State::handOver() {
    if (!waiting || com || buffers.empty()) return;
    for (auto& [id, b] : buffers)
        if (!b.gotInit) return;
    ComPtr<SourceCom> s;
    HRESULT hr = makeSource(s);
    ComPtr<IUnknown> unk;
    if (SUCCEEDED(hr)) {
        com = s;
        s.As(&unk);
    }
    ComPtr<IMFAsyncResult> result;
    if (SUCCEEDED(MFCreateAsyncResult(unk.Get(), waiting.Get(), waitingState.Get(), &result))) {
        result->SetStatus(hr);
        MFInvokeCallback(result.Get());
    }
    waiting.Reset();
    waitingState.Reset();
}
HRESULT State::makeSource(ComPtr<SourceCom>& out) {
    ComPtr<SourceCom> s = Microsoft::WRL::Make<SourceCom>();
    if (!s) return E_OUTOFMEMORY;
    HRESULT hr = MFCreateEventQueue(&s->queue);
    if (FAILED(hr)) return hr;
    s->state = weak_from_this();
    std::vector<ComPtr<IMFStreamDescriptor>> descriptors;
    std::vector<bool> select;
    bool video = false, audio = false;
    for (auto& [id, b] : buffers)
        for (size_t k = 0; k < b.tracks.size(); ++k) {
            const Track& t = b.tracks[k].track;
            ComPtr<IMFMediaType> mt = mediaTypeOf(t);
            if (!mt) return E_OUTOFMEMORY;
            ComPtr<IMFStreamDescriptor> sd;
            ComPtr<IMFMediaTypeHandler> handler;
            IMFMediaType* types[] = {mt.Get()};
            if (FAILED(hr = MFCreateStreamDescriptor((DWORD)descriptors.size() + 1, 1, types, &sd)) || FAILED(hr = sd->GetMediaTypeHandler(&handler)) ||
                FAILED(hr = handler->SetCurrentMediaType(mt.Get())))
                return hr;
            ComPtr<StreamCom> stream = Microsoft::WRL::Make<StreamCom>();
            if (!stream) return E_OUTOFMEMORY;
            if (FAILED(hr = MFCreateEventQueue(&stream->queue))) return hr;
            stream->source = s;
            stream->descriptor = sd;
            stream->index = s->readers.size();
            SourceCom::Reader r;
            r.stream = stream;
            r.sb = id;
            r.track = k;
            s->readers.push_back(std::move(r));
            descriptors.push_back(sd);
            select.push_back(t.video ? !video : !audio);  // the first video track and the first audio track play
            (t.video ? video : audio) = true;
        }
    if (descriptors.empty()) return MF_E_INVALIDMEDIATYPE;
    std::vector<IMFStreamDescriptor*> raw;
    for (auto& d : descriptors) raw.push_back(d.Get());
    if (FAILED(hr = MFCreatePresentationDescriptor((DWORD)raw.size(), raw.data(), &s->presentation))) return hr;
    for (size_t i = 0; i < select.size(); ++i) select[i] ? s->presentation->SelectStream((DWORD)i) : s->presentation->DeselectStream((DWORD)i);
    if (std::isfinite(duration)) s->presentation->SetUINT64(MF_PD_DURATION, (UINT64)secondsToTicks(duration));
    out = s;
    return S_OK;
}

MseSource::AppendResult State::append(int sb, const uint8_t* data, size_t n) {
    std::lock_guard<std::mutex> lk(mu);
    AppendResult result;
    Buffer* bp = buffer(sb);
    if (!bp) {
        result.error = true;
        return result;
    }
    Buffer& b = *bp;
    ++b.appends;
    b.input.insert(b.input.end(), data, data + n);
    size_t i = 0;
    bool ok = true;
    while (ok && b.input.size() - i >= 8) {  // the segment parser loop (MSE 3.5.1), a whole box at a time
        const uint8_t* p = b.input.data() + i;
        size_t left = b.input.size() - i;
        uint64_t size = be32(p);
        uint32_t type = be32(p + 4);
        size_t header = 8;
        if (size == 1) {
            if (left < 16) break;
            size = be64(p + 8);
            header = 16;
        }
        if (size < header || size > kMaxBox) {  // (a size of 0, "to the end", cannot be told in a stream)
            ok = false;
            break;
        }
        if (size > left) break;  // the rest of it has not come yet
        uint64_t at = b.inputPos + i;
        const uint8_t* body = p + header;
        size_t len = (size_t)size - header;
        if (type == fourcc("moov")) {
            Init in;
            ok = parseInit(body, len, in);
            // only the tracks its type names: an audio/* SourceBuffer takes no video
            in.tracks.erase(std::remove_if(in.tracks.begin(), in.tracks.end(), [&](const Track& t) { return t.video && !b.video; }), in.tracks.end());
            if (ok && in.tracks.empty()) ok = false;
            if (ok && !b.gotInit) {
                for (Track& t : in.tracks) b.tracks.push_back(TrackBuffer{std::move(t)});
                b.gotInit = true;
            } else if (ok) {  // a later one must have the same tracks (MSE 3.5.7 step 5)
                ok = in.tracks.size() == b.tracks.size();
                for (size_t k = 0; ok && k < in.tracks.size(); ++k) {
                    ok = in.tracks[k].video == b.tracks[k].track.video;
                    if (ok) b.tracks[k].track = std::move(in.tracks[k]);
                }
            }
            if (ok) result.initDuration = std::isnan(in.duration) ? INFINITY : in.duration;
        } else if (type == fourcc("moof")) {
            ok = b.gotInit && parseMoof(b, body, len, at);
        } else if (type == fourcc("mdat")) {
            ok = mediaData(b, body, len, at + header, result);
        }  // ftyp, styp, sidx, emsg, prft, free, skip, uuid: nothing to keep
        if (ok) i += (size_t)size;
    }
    if (!ok) {
        reset(b);
        result.error = true;
        return result;
    }
    b.input.erase(b.input.begin(), b.input.begin() + (ptrdiff_t)i);
    b.inputPos += i;
    handOver();
    if (com) com->deliver(*this);
    return result;
}

void State::remove(int sb, double start, double end) {  // the coded frame removal algorithm (MSE 3.5.9)
    std::lock_guard<std::mutex> lk(mu);
    Buffer* b = buffer(sb);
    if (!b) return;
    LONGLONG from = secondsToTicks(start), to = secondsToTicks(end);
    for (TrackBuffer& t : b->tracks) {
        LONGLONG removeEnd = LLONG_MAX;  // up to the next random access point, which frames after it need
        for (const Frame& f : t.frames)
            if (f.key && f.pts >= to) removeEnd = std::min(removeEnd, f.pts);
        removeFrames(t, from, removeEnd, false, 0);
    }
    if (com) com->deliver(*this);
}

}  // namespace

std::shared_ptr<MseSource> mse_create() { return std::make_shared<State>(); }

// MP4 with H.264 (Constrained Baseline, Main, High: what Media Foundation decodes) and AAC
bool mse_type_supported(const std::string& type) {
    std::string s = lower(type);
    size_t semi = s.find(';');
    std::string mime = trim(s.substr(0, semi));
    bool video = mime == "video/mp4";
    if (!video && mime != "audio/mp4") return false;
    std::string codecs;
    bool haveCodecs = false;
    while (semi != std::string::npos) {
        size_t next = s.find(';', semi + 1);
        std::string param = s.substr(semi + 1, next == std::string::npos ? std::string::npos : next - semi - 1);
        size_t eq = param.find('=');
        if (eq != std::string::npos && trim(param.substr(0, eq)) == "codecs") {
            codecs = trim(param.substr(eq + 1));
            if (codecs.size() >= 2 && codecs.front() == '"' && codecs.back() == '"') codecs = codecs.substr(1, codecs.size() - 2);
            haveCodecs = true;
        }
        semi = next;
    }
    if (!haveCodecs) return true;
    size_t at = 0;
    int count = 0;
    while (at <= codecs.size()) {
        size_t comma = codecs.find(',', at);
        std::string c = trim(codecs.substr(at, comma == std::string::npos ? std::string::npos : comma - at));
        at = comma == std::string::npos ? codecs.size() + 1 : comma + 1;
        ++count;
        if (c.rfind("avc1.", 0) == 0 || c.rfind("avc3.", 0) == 0) {
            std::string hex = c.substr(5);
            if (!video || hex.size() != 6 || hex.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
            int profile = std::stoi(hex.substr(0, 2), nullptr, 16), level = std::stoi(hex.substr(4, 2), nullptr, 16);
            if ((profile != 66 && profile != 77 && profile != 100) || level > 52) return false;
        } else if (c != "mp4a.40.2" && c != "mp4a.40.02" && c != "mp4a.40.5" && c != "mp4a.40.05" && c != "mp4a.40.29" && c != "mp4a.67") {
            return false;
        }
    }
    return count > 0;
}

}  // namespace tb
