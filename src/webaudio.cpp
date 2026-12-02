#include "webaudio.h"

#include <windows.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "js/builtins.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shlwapi.lib")

namespace tb {

using namespace js;
using Microsoft::WRL::ComPtr;

namespace {

constexpr int kQuantum = 128;  // the render quantum (Web Audio 2.4)
constexpr double kNever = std::numeric_limits<double>::infinity();
constexpr double kPi = 3.14159265358979323846;

enum NodeType { Destination, Gain, Oscillator, BufferSource, ConstantSource };

// An automation event (1.6.3): setValueAtTime, linearRampToValueAtTime, exponentialRampToValueAtTime,
// setTargetAtTime, setValueCurveAtTime
struct Event {
    enum Type { Set, Linear, Exponential, Target, Curve } type;
    double time, value = 0, constant = 0, duration = 0;
    std::vector<float> curve;
};
struct Param {
    float value = 0, minValue = -3.4028235e38f, maxValue = 3.4028235e38f;
    bool aRate = true;
    std::vector<Event> events;  // in time order
    std::vector<int> inputs;    // nodes whose output is added to it
    float out[kQuantum] = {};   // its value at each frame of the quantum rendered last
};
struct Buffer {
    double sampleRate = 44100;
    std::vector<std::vector<float>> channels;
    size_t length() const { return channels.empty() ? 0 : channels[0].size(); }
};
struct ANode {
    NodeType type = Gain;
    int channelCount = 2, mode = 0, interpretation = 0;  // (mode: max, clamped-max, explicit; interpretation: speakers, discrete)
    std::vector<int> inputs;                              // nodes connected to its input
    std::vector<Param> params;
    double start = kNever, stop = kNever, offset = 0, duration = kNever;  // a scheduled source's times, in seconds
    bool ended = false;
    int wave = 0;  // an oscillator's: sine, square, sawtooth, triangle, custom
    std::vector<float> real, imag;
    bool normalize = true;
    std::vector<std::vector<float>> tables;  // its custom wave's tables, as many partials as each allows
    double phase = 0;
    std::shared_ptr<Buffer> buffer;
    bool loop = false;
    double loopStart = 0, loopEnd = 0, playhead = 0, played = 0;
    int outChannels = 1;
    std::vector<float> out;  // outChannels * kQuantum
    uint64_t rendered = ~0ull;
    bool busy = false;
};
struct Context {
    double sampleRate = 44100;
    int channels = 2;
    uint64_t frame = 0;  // the frames rendered
    std::map<int, ANode> nodes;
    int next = 1;
    std::vector<int> ended;  // sources that ended and have not been reported
    std::mutex mu;
    // an AudioContext's: the thread that renders it to the output in real time, whether it renders now, the frames
    // rendered and not yet sent (interleaved), and where in them the output stands (resampling to the device's rate)
    std::thread output;
    std::atomic<bool> quit{false};
    bool running = false;
    std::vector<float> fifo;
    double fifoAt = 0;
    std::function<void()> wake;
};

// (the contexts of each realm: same-origin frames share an engine)
std::map<std::pair<Vm*, uint16_t>, std::map<int, std::unique_ptr<Context>>>& registry() {
    static std::map<std::pair<Vm*, uint16_t>, std::map<int, std::unique_ptr<Context>>> r;
    return r;
}
int nextContext = 1;
std::map<int, std::unique_ptr<Context>>& contextsOf(Vm& vm) { return registry()[{&vm, vm.currentRealm}]; }
Context* contextOf(CallInfo& ci) {
    auto& m = contextsOf(ci.vm);
    auto it = m.find(ci.vm.toInt32(ci.arg(0)));
    return it == m.end() ? nullptr : it->second.get();
}
ANode* nodeOf(Context& c, int id) {
    auto it = c.nodes.find(id);
    return it == c.nodes.end() ? nullptr : &it->second;
}
JSTypedArray* floats(Value v) {
    if (!v.isObject() || v.asObject()->cls != Cls::TypedArray) return nullptr;
    auto* t = (JSTypedArray*)v.asObject();
    return t->type == TA::F32 && !typedOutOfBounds(t) ? t : nullptr;
}
std::vector<float> floatsOf(Value v) {
    std::vector<float> out;
    if (JSTypedArray* t = floats(v)) {
        const float* p = (const float*)(t->buffer->data() + t->offset);
        out.assign(p, p + typedLength(t));
    }
    return out;
}

// ---- automation: a parameter's value at a time (1.6.3), from its events before `limit` (the value it had before
// event `limit`)
double valueAt(const Param& p, double t, size_t limit) {
    const auto& ev = p.events;
    size_t n = std::min(limit, ev.size());
    int i = -1;
    for (size_t k = 0; k < n && ev[k].time <= t; ++k) i = (int)k;
    auto endOf = [&](int k, double& time, double& value) {  // (where event k's own change ends)
        const Event& e = ev[k];
        if (e.type == Event::Curve) time = e.time + e.duration, value = e.curve.empty() ? valueAt(p, e.time, k) : e.curve.back();
        else if (e.type == Event::Target) time = e.time, value = valueAt(p, e.time, k);
        else time = e.time, value = e.value;
    };
    size_t j = (size_t)(i + 1);
    if (j < n && (ev[j].type == Event::Linear || ev[j].type == Event::Exponential)) {  // (a ramp under way to the next event)
        double t0 = 0, v0 = p.value;
        if (i >= 0) endOf(i, t0, v0);
        if (i >= 0 && ev[i].type == Event::Curve && t < t0) {
        } else {
            double t1 = ev[j].time, v1 = ev[j].value, f = t1 > t0 ? (t - t0) / (t1 - t0) : 1;
            if (ev[j].type == Event::Linear) return v0 + (v1 - v0) * f;
            if (v0 == 0 || (v0 < 0) != (v1 < 0)) return v0;  // (no exponential ramp between them: the value held)
            return v0 * std::pow(v1 / v0, f);
        }
    }
    if (i < 0) return p.value;
    const Event& e = ev[i];
    switch (e.type) {
    case Event::Set:
    case Event::Linear:
    case Event::Exponential: return e.value;
    case Event::Target: return e.value + (valueAt(p, e.time, i) - e.value) * std::exp(-(t - e.time) / e.constant);
    case Event::Curve: {
        if (e.curve.empty()) return valueAt(p, e.time, i);
        if (t >= e.time + e.duration) return e.curve.back();
        double k = (e.curve.size() - 1) * (t - e.time) / e.duration;
        size_t a = (size_t)k;
        if (a + 1 >= e.curve.size()) return e.curve.back();
        return e.curve[a] + (e.curve[a + 1] - e.curve[a]) * (k - a);
    }
    }
    return p.value;
}
void addEvent(Param& p, Event e, double now) {
    if ((e.type == Event::Linear || e.type == Event::Exponential) && p.events.empty())  // (a ramp from the value it has now)
        p.events.push_back({Event::Set, now, (double)p.value});
    auto at = std::upper_bound(p.events.begin(), p.events.end(), e.time, [](double t, const Event& x) { return t < x.time; });
    p.events.insert(at, std::move(e));
}

// ---- mixing (3.? channel up-mixing and down-mixing): one output's channels added into an input of `count` channels
void mixInto(float* dst, int dch, const float* src, int sch, bool speakers) {
    auto add = [&](int d, int s, float k) {
        for (int i = 0; i < kQuantum; ++i) dst[d * kQuantum + i] += k * src[s * kQuantum + i];
    };
    if (sch == dch || !speakers) {
        for (int ch = 0; ch < std::min(sch, dch); ++ch) add(ch, ch, 1);
        return;
    }
    const float h = 0.7071067811865476f;
    if (sch == 1) {  // (mono: to left and right, or to the centre of 5.1)
        if (dch == 2 || dch == 4) add(0, 0, 1), add(1, 0, 1);
        else if (dch == 6) add(2, 0, 1);
        else add(0, 0, 1);
    } else if (sch == 2) {
        if (dch == 1) add(0, 0, 0.5f), add(0, 1, 0.5f);
        else add(0, 0, 1), add(1, 1, 1);
    } else if (sch == 4) {
        if (dch == 1) add(0, 0, 0.25f), add(0, 1, 0.25f), add(0, 2, 0.25f), add(0, 3, 0.25f);
        else if (dch == 2) add(0, 0, 0.5f), add(0, 2, 0.5f), add(1, 1, 0.5f), add(1, 3, 0.5f);
        else if (dch == 6) add(0, 0, 1), add(1, 1, 1), add(4, 2, 1), add(5, 3, 1);
        else for (int ch = 0; ch < std::min(sch, dch); ++ch) add(ch, ch, 1);
    } else if (sch == 6) {
        if (dch == 1) add(0, 0, h), add(0, 1, h), add(0, 2, 1), add(0, 4, 0.5f), add(0, 5, 0.5f);
        else if (dch == 2) add(0, 0, 1), add(0, 2, h), add(0, 4, h), add(1, 1, 1), add(1, 2, h), add(1, 5, h);
        else if (dch == 4) add(0, 0, 1), add(0, 2, h), add(1, 1, 1), add(1, 2, h), add(2, 4, 1), add(3, 5, 1);
        else for (int ch = 0; ch < std::min(sch, dch); ++ch) add(ch, ch, 1);
    } else {
        for (int ch = 0; ch < std::min(sch, dch); ++ch) add(ch, ch, 1);
    }
}

// ---- oscillator waves (1.27, 1.30): the built-in ones as PeriodicWaves of their Fourier coefficients, normalized to
// a peak of 1, in tables of 4096 points, one for each power of two of partials (the most below the Nyquist frequency
// is used, as other engines band-limit them)
constexpr int kTable = 4096;
void coefficients(int type, int k, double& a, double& b) {
    a = 0, b = 0;
    double kp = k * kPi;
    if (type == 0) b = k == 1 ? 1 : 0;
    else if (type == 1) b = (k & 1) ? 4 / kp : 0;
    else if (type == 2) b = ((k & 1) ? 2 : -2) / kp;
    else if (type == 3) b = 8 * std::sin(kp / 2) / (kp * kp);
}
std::vector<std::vector<float>> makeTables(const std::vector<float>& real, const std::vector<float>& imag, bool normalize, int type) {
    std::vector<std::vector<float>> tables;
    int most = type >= 0 ? 2048 : (int)std::max(real.size(), imag.size()) - 1;
    double scale = 1;
    for (int partials = 1;; partials *= 2) {
        int use = std::min(partials, std::max(most, 1));
        std::vector<float> t(kTable);
        for (int i = 0; i < kTable; ++i) {
            double x = 0, ph = 2 * kPi * i / kTable;
            for (int k = 1; k <= use; ++k) {
                double a, b;
                if (type >= 0) coefficients(type, k, a, b);
                else a = k < (int)real.size() ? real[k] : 0, b = k < (int)imag.size() ? imag[k] : 0;
                if (a != 0) x += a * std::cos(k * ph);
                if (b != 0) x += b * std::sin(k * ph);
            }
            t[i] = (float)x;
        }
        tables.push_back(std::move(t));
        if (use >= most) break;
    }
    if (normalize) {  // (by the peak of the wave with all its partials)
        float peak = 0;
        for (float v : tables.back()) peak = std::max(peak, std::fabs(v));
        scale = peak > 0 ? 1 / peak : 1;
    }
    for (auto& t : tables)
        for (float& v : t) v = (float)(v * scale);
    return tables;
}
const std::vector<std::vector<float>>& builtInTables(int type) {
    static std::vector<std::vector<float>> made[4];
    static std::once_flag once[4];
    std::call_once(once[type], [&] { made[type] = makeTables({}, {}, true, type); });
    return made[type];
}

// ---- rendering (2.4): a node's output for the quantum, its inputs and parameters first
void pull(Context& c, int id);
// The channels of an input, mixed (computedNumberOfChannels: 1.5.? channelCountMode)
int mixInput(Context& c, const ANode& n, const std::vector<int>& from, std::vector<float>& into) {
    int widest = 0;
    for (int f : from) {
        pull(c, f);
        if (ANode* src = nodeOf(c, f)) widest = std::max(widest, src->outChannels);
    }
    int count = n.mode == 2 ? n.channelCount : n.mode == 1 ? std::min(std::max(widest, 1), n.channelCount) : std::max(widest, 1);
    into.assign((size_t)count * kQuantum, 0.f);
    for (int f : from)
        if (ANode* src = nodeOf(c, f)) mixInto(into.data(), count, src->out.data(), src->outChannels, n.interpretation == 0);
    return count;
}
void computeParam(Context& c, Param& p) {
    double t0 = c.frame / c.sampleRate;
    int frames = p.aRate ? kQuantum : 1;
    for (int i = 0; i < frames; ++i) p.out[i] = (float)valueAt(p, t0 + i / c.sampleRate, p.events.size());
    for (int i = frames; i < kQuantum; ++i) p.out[i] = p.out[0];
    if (!p.inputs.empty()) {  // (what is connected to it, mixed down to one channel and added)
        ANode mono;
        mono.mode = 2, mono.channelCount = 1;
        std::vector<float> in;
        mixInput(c, mono, p.inputs, in);
        for (int i = 0; i < kQuantum; ++i) p.out[i] += in[p.aRate ? i : 0];
    }
    for (float& v : p.out) v = std::isnan(v) ? p.value : std::clamp(v, p.minValue, p.maxValue);
}
// The frames of this quantum a scheduled source plays: [from, to)
void playing(Context& c, ANode& n, int& from, int& to) {
    double sr = c.sampleRate;
    double a = std::ceil(n.start * sr - 1e-9), b = n.stop == kNever ? kNever : std::ceil(n.stop * sr - 1e-9);
    from = (int)std::clamp(a - (double)c.frame, 0.0, (double)kQuantum);
    to = b == kNever ? kQuantum : (int)std::clamp(b - (double)c.frame, 0.0, (double)kQuantum);
    if (n.ended || n.start == kNever) from = to = 0;
}
void endSource(Context& c, ANode& n, int id) {
    if (n.ended) return;
    n.ended = true;
    c.ended.push_back(id);
}
void pull(Context& c, int id) {
    ANode* np = nodeOf(c, id);
    if (!np || np->rendered == c.frame) return;
    ANode& n = *np;
    if (n.busy) {  // (a cycle: what it gave last time is all there is; cycles need a delay, and there is none yet)
        std::fill(n.out.begin(), n.out.end(), 0.f);
        return;
    }
    n.busy = true;
    for (Param& p : n.params) computeParam(c, p);
    std::vector<float> in;
    switch (n.type) {
    case Destination:
    case Gain: {
        int count = mixInput(c, n, n.inputs, in);
        n.outChannels = count;
        n.out = in;
        if (n.type == Gain)
            for (int ch = 0; ch < count; ++ch)
                for (int i = 0; i < kQuantum; ++i) n.out[ch * kQuantum + i] *= n.params[0].out[i];
        break;
    }
    case Oscillator:
    case ConstantSource: {
        n.outChannels = 1;
        n.out.assign(kQuantum, 0.f);
        int from, to;
        playing(c, n, from, to);
        const auto& tables = n.type == Oscillator && n.wave > 0 ? (n.wave == 4 ? n.tables : builtInTables(n.wave)) : n.tables;
        for (int i = from; i < to; ++i) {
            if (n.type == ConstantSource) {
                n.out[i] = n.params[0].out[i];
                continue;
            }
            double f = n.params[0].out[i] * std::pow(2.0, n.params[1].out[i] / 1200), nyquist = c.sampleRate / 2;
            if (std::fabs(f) >= nyquist) f = 0;  // (above the Nyquist frequency: silence, 1.27)
            if (n.wave == 0) n.out[i] = (float)std::sin(2 * kPi * n.phase);
            else if (!tables.empty()) {
                size_t which = 0;  // (the table with the most partials that stay below the Nyquist frequency)
                while (which + 1 < tables.size() && (double)(1u << (which + 1)) * std::fabs(f) < nyquist) ++which;
                double x = n.phase * kTable;
                int a = (int)x;
                double frac = x - a;
                const auto& t = tables[which];
                n.out[i] = (float)(t[a % kTable] + (t[(a + 1) % kTable] - t[a % kTable]) * frac);
            }
            n.phase += f / c.sampleRate;
            n.phase -= std::floor(n.phase);
        }
        if (to < kQuantum && n.stop != kNever && (c.frame + kQuantum) / c.sampleRate >= n.stop) endSource(c, n, id);
        break;
    }
    case BufferSource: {
        Buffer* b = n.buffer.get();
        int chs = b && b->length() ? (int)b->channels.size() : 1;
        n.outChannels = chs;
        n.out.assign((size_t)chs * kQuantum, 0.f);
        int from, to;
        playing(c, n, from, to);
        if (!b || !b->length()) {
            if (to < kQuantum || from < to) endSource(c, n, id);  // (no buffer: it ends at once, playing nothing)
            break;
        }
        // (playbackRate and detune are k-rate here: 1.10.?)
        double rate = n.params[0].out[0] * std::pow(2.0, n.params[1].out[0] / 1200) * b->sampleRate / c.sampleRate;
        double len = (double)b->length();
        double ls = n.loopStart * b->sampleRate, le = n.loopEnd * b->sampleRate;
        if (!(n.loopEnd > 0 && le > ls && le <= len)) le = len;  // (the loop's ends as the buffer's when they do not make one)
        if (!(ls >= 0 && ls < le)) ls = 0;
        bool stopped = false;
        for (int i = from; i < to && !stopped; ++i) {
            if (!n.loop && (n.playhead >= len || n.playhead < 0)) { stopped = true; break; }
            if (n.duration != kNever && n.played >= n.duration * b->sampleRate) { stopped = true; break; }
            if (n.loop) {
                if (n.playhead >= le) n.playhead = ls + std::fmod(n.playhead - ls, le - ls);
                else if (n.playhead < 0) n.playhead = 0;
            }
            double x = n.playhead;
            size_t a = (size_t)x;
            double frac = x - a;
            for (int ch = 0; ch < chs; ++ch) {
                const auto& data = b->channels[ch];
                float s0 = a < data.size() ? data[a] : 0, s1;
                size_t a1 = a + 1;
                if (n.loop && a1 >= (size_t)le) a1 = (size_t)ls;
                // (past the last frame: on the line through the last two, as other engines go on; how is the engine's choice)
                s1 = a1 < data.size() ? data[a1] : n.loop ? data[(size_t)ls] : a >= 1 && a < data.size() ? 2 * s0 - data[a - 1] : s0;
                n.out[ch * kQuantum + i] = (float)(s0 + (s1 - s0) * frac);
            }
            n.playhead += rate;
            n.played += std::fabs(rate);
        }
        if (stopped || (to < kQuantum && n.stop != kNever && (c.frame + kQuantum) / c.sampleRate >= n.stop)) endSource(c, n, id);
        break;
    }
    }
    n.rendered = c.frame;
    n.busy = false;
}
void renderQuantum(Context& c, float* dst, int channels) {  // (the destination's channels, one after another)
    pull(c, 0);
    ANode& d = c.nodes[0];
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < kQuantum; ++i) dst[ch * kQuantum + i] = ch < d.outChannels ? d.out[ch * kQuantum + i] : 0.f;
    c.frame += kQuantum;
}

// ---- real time (an AudioContext): frames for the output, at its rate, from the context's quanta, linearly resampled
// when the rates differ; silence while the context is suspended
bool gAudible = true;
const GUID kFloatFormat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};  // (KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)
void outputFrames(Context& c, float* dst, int dstChannels, uint32_t frames, double dstRate) {
    bool report = false;
    {
        std::lock_guard<std::mutex> lk(c.mu);
        if (!c.running) {
            std::fill(dst, dst + (size_t)frames * dstChannels, 0.f);
            return;
        }
        double step = c.sampleRate / dstRate;
        std::vector<float> q((size_t)c.channels * kQuantum);
        for (uint32_t f = 0; f < frames; ++f) {
            size_t a = (size_t)c.fifoAt;
            while ((a + 2) * c.channels > c.fifo.size()) {  // (another quantum, interleaved)
                renderQuantum(c, q.data(), c.channels);
                for (int i = 0; i < kQuantum; ++i)
                    for (int ch = 0; ch < c.channels; ++ch) c.fifo.push_back(q[ch * kQuantum + i]);
            }
            double frac = c.fifoAt - a;
            for (int ch = 0; ch < dstChannels; ++ch) {
                int from = c.channels == 1 ? 0 : ch;  // (mono to both speakers)
                float v = 0;
                if (from < c.channels && (c.channels > 1 || ch < 2)) {
                    float s0 = c.fifo[a * c.channels + from], s1 = c.fifo[(a + 1) * c.channels + from];
                    v = (float)(s0 + (s1 - s0) * frac);
                }
                dst[(size_t)f * dstChannels + ch] = v;
            }
            c.fifoAt += step;
        }
        size_t used = (size_t)c.fifoAt;  // (the frames behind the output go)
        c.fifo.erase(c.fifo.begin(), c.fifo.begin() + std::min(c.fifo.size(), used * c.channels));
        c.fifoAt -= used;
        report = !c.ended.empty();
    }
    if (report && c.wake) c.wake();
}
// The default output device's mix format: its rate and channels (48000 and 2 when there is none, or for a test run)
void deviceFormat(double& rate, int& channels) {
    static double r = 0;
    static int n = 2;
    static std::once_flag once;
    std::call_once(once, [] {
        r = 48000;
        if (!gAudible) return;
        std::thread([] {  // (on a thread of its own, in the multithreaded apartment)
            if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
            ComPtr<IMMDeviceEnumerator> en;
            ComPtr<IMMDevice> dev;
            ComPtr<IAudioClient> client;
            WAVEFORMATEX* wf = nullptr;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
                SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
                SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf())) && SUCCEEDED(client->GetMixFormat(&wf))) {
                r = wf->nSamplesPerSec;
                n = wf->nChannels;
                CoTaskMemFree(wf);
            }
            CoUninitialize();
        }).join();
    });
    rate = r, channels = n;
}
// Rendering in real time to nothing (a test run, or no output device): the frames the time passed asks for
void silentOutput(Context* c) {
    auto last = std::chrono::steady_clock::now();
    double owed = 0;
    std::vector<float> tmp;
    while (!c->quit) {
        Sleep(5);
        auto now = std::chrono::steady_clock::now();
        owed += std::chrono::duration<double>(now - last).count() * 48000;
        last = now;
        uint32_t n = (uint32_t)owed;
        owed -= n;
        tmp.resize((size_t)n * 2);
        if (n) outputFrames(*c, tmp.data(), 2, n, 48000);
    }
}
// The default output device in shared mode (WASAPI), fed as it asks
void deviceOutput(Context* c) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return silentOutput(c);
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    WAVEFORMATEX* wf = nullptr;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 size = 0;
    bool ok = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
              SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
              SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf())) && SUCCEEDED(client->GetMixFormat(&wf)) &&
              SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, wf, nullptr)) &&
              SUCCEEDED(client->SetEventHandle(ready)) && SUCCEEDED(client->GetBufferSize(&size)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&render)));
    bool isFloat = wf && (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                          (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && ((WAVEFORMATEXTENSIBLE*)wf)->SubFormat == kFloatFormat));
    if (ok && (isFloat || wf->wBitsPerSample == 16) && SUCCEEDED(client->Start())) {
        std::vector<float> tmp;
        while (!c->quit) {
            WaitForSingleObject(ready, 100);
            UINT32 pad = 0;
            BYTE* data = nullptr;
            if (FAILED(client->GetCurrentPadding(&pad))) break;
            UINT32 n = size - pad;
            if (!n || FAILED(render->GetBuffer(n, &data))) continue;
            tmp.resize((size_t)n * wf->nChannels);
            outputFrames(*c, tmp.data(), wf->nChannels, n, wf->nSamplesPerSec);
            if (isFloat) memcpy(data, tmp.data(), tmp.size() * sizeof(float));
            else
                for (size_t i = 0; i < tmp.size(); ++i) ((int16_t*)data)[i] = (int16_t)std::lround(std::clamp(tmp[i], -1.f, 1.f) * 32767);
            render->ReleaseBuffer(n, 0);
        }
        client->Stop();
    } else if (!c->quit) {
        silentOutput(c);  // (no device that takes it: the time goes on all the same)
    }
    if (wf) CoTaskMemFree(wf);
    CloseHandle(ready);
    render.Reset(), client.Reset(), dev.Reset(), en.Reset();
    CoUninitialize();
}
void stopOutput(Context& c) {
    c.quit = true;
    if (c.output.joinable()) c.output.join();
}
struct Hooks {  // (a realm's: its hook in the prelude, and how to wake its page's thread)
    Value hook = Value::undef();
    std::function<void()> wake;
};
std::map<std::pair<Vm*, uint16_t>, Hooks>& hooks() {
    static std::map<std::pair<Vm*, uint16_t>, Hooks> h;
    return h;
}

// ---- decodeAudioData (1.1.?): an encoded file's audio, as Media Foundation's source reader decodes it (WAV, MP3,
// AAC, FLAC and the other codecs Windows has), as float samples, then resampled to the context's rate by a windowed
// sinc (how is the browser's choice; this keeps what is below both Nyquist frequencies)
std::vector<float> resampled(const std::vector<float>& in, double from, double to) {
    if (from == to || in.empty()) return in;
    double ratio = to / from, cutoff = std::min(1.0, ratio);
    const int half = 16;  // (taps on each side, at the lower of the two rates)
    double reach = half / cutoff;
    std::vector<float> out((size_t)std::ceil(in.size() * ratio));
    for (size_t i = 0; i < out.size(); ++i) {
        double t = i / ratio, sum = 0, weights = 0;
        long a = (long)std::floor(t - reach) + 1, b = (long)std::floor(t + reach);
        for (long k = std::max(a, 0L); k <= b && k < (long)in.size(); ++k) {
            double x = (t - k) * cutoff, sinc = x == 0 ? 1 : std::sin(kPi * x) / (kPi * x);
            double w = 0.42 + 0.5 * std::cos(kPi * (t - k) / reach) + 0.08 * std::cos(2 * kPi * (t - k) / reach);  // (Blackman)
            sum += in[k] * sinc * w;
            weights += sinc * w;
        }
        out[i] = (float)(weights != 0 ? sum / weights : 0);
    }
    return out;
}
bool decodeAudio(const uint8_t* bytes, size_t size, double rate, std::vector<std::vector<float>>& channels) {
    static std::once_flag started;
    std::call_once(started, [] { MFStartup(MF_VERSION); });
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(bytes, (UINT)size));
    ComPtr<IMFByteStream> bs;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> want, got;
    if (!stream || FAILED(MFCreateMFByteStreamOnStream(stream.Get(), &bs)) || FAILED(MFCreateSourceReaderFromByteStream(bs.Get(), nullptr, &reader)))
        return false;
    DWORD audio = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    UINT32 count = 0, from = 0;
    if (FAILED(reader->SetStreamSelection(audio, TRUE)) || FAILED(MFCreateMediaType(&want)) || FAILED(want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float)) || FAILED(reader->SetCurrentMediaType(audio, nullptr, want.Get())) ||
        FAILED(reader->GetCurrentMediaType(audio, &got)) || FAILED(got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &count)) ||
        FAILED(got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &from)) || !count || !from)
        return false;
    std::vector<float> all;
    for (;;) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(audio, 0, nullptr, &flags, nullptr, &sample)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        ComPtr<IMFMediaBuffer> buf;
        BYTE* p = nullptr;
        DWORD len = 0;
        if (!sample || FAILED(sample->ConvertToContiguousBuffer(&buf)) || FAILED(buf->Lock(&p, nullptr, &len))) continue;
        all.insert(all.end(), (const float*)p, (const float*)(p + len - len % sizeof(float)));
        buf->Unlock();
    }
    size_t frames = all.size() / count;
    if (!frames) return false;
    channels.assign(count, std::vector<float>(frames));
    for (size_t f = 0; f < frames; ++f)
        for (UINT32 ch = 0; ch < count; ++ch) channels[ch][f] = all[f * count + ch];
    for (auto& ch : channels) ch = resampled(ch, from, rate);
    return true;
}

// ---- __audio
Param param(float value, float lo = -3.4028235e38f, float hi = 3.4028235e38f, bool aRate = true) {
    Param p;
    p.value = value, p.minValue = lo, p.maxValue = hi, p.aRate = aRate;
    return p;
}
Value audioContext(CallInfo& ci) {  // context(sampleRate, channels) -> id
    auto c = std::make_unique<Context>();
    c->sampleRate = ci.vm.toNumber(ci.arg(0));
    c->channels = std::clamp(ci.vm.toInt32(ci.arg(1)), 1, 32);
    ANode d;
    d.type = Destination, d.mode = 2, d.channelCount = c->channels;
    c->nodes[0] = d;
    int id = nextContext++;
    contextsOf(ci.vm)[id] = std::move(c);
    return Value::i32(id);
}
Value audioCreate(CallInfo& ci) {  // create(context, type) -> node id
    Context* c = contextOf(ci);
    if (!c) return Value::i32(0);
    std::lock_guard<std::mutex> lk(c->mu);
    ANode n;
    n.type = (NodeType)ci.vm.toInt32(ci.arg(1));
    float nyquist = (float)(c->sampleRate / 2);
    if (n.type == Gain) n.params = {param(1)};
    else if (n.type == Oscillator) n.params = {param(440, -nyquist, nyquist), param(0, -153600, 153600)};
    else if (n.type == BufferSource) n.params = {param(1, -3.4028235e38f, 3.4028235e38f, false), param(0, -3.4028235e38f, 3.4028235e38f, false)};
    else if (n.type == ConstantSource) n.params = {param(1)};
    n.out.assign(kQuantum, 0.f);
    int id = c->next++;
    c->nodes[id] = std::move(n);
    return Value::i32(id);
}
Value audioConnect(CallInfo& ci) {  // connect(context, from, to, param): to's input, or its parameter `param` (>= 0)
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    int from = ci.vm.toInt32(ci.arg(1)), to = ci.vm.toInt32(ci.arg(2)), p = ci.vm.toInt32(ci.arg(3));
    ANode* t = nodeOf(*c, to);
    if (!t || !nodeOf(*c, from)) return Value::undef();
    std::vector<int>& list = p >= 0 && p < (int)t->params.size() ? t->params[p].inputs : t->inputs;
    if (std::find(list.begin(), list.end(), from) == list.end()) list.push_back(from);
    return Value::undef();
}
Value audioDisconnect(CallInfo& ci) {  // disconnect(context, from, to (-1: all), param (-1: input, -2: both))
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    int from = ci.vm.toInt32(ci.arg(1)), to = ci.vm.toInt32(ci.arg(2)), p = ci.vm.toInt32(ci.arg(3));
    auto drop = [&](std::vector<int>& v) { v.erase(std::remove(v.begin(), v.end(), from), v.end()); };
    for (auto& [id, n] : c->nodes) {
        if (to >= 0 && id != to) continue;
        if (p == -1 || p == -2) drop(n.inputs);
        for (size_t k = 0; k < n.params.size(); ++k)
            if (p == -2 || p == (int)k) drop(n.params[k].inputs);
    }
    return Value::undef();
}
Value audioParam(CallInfo& ci) {  // param(context, node, index, op, a, b, c): op 0 value, 1 set, 2 linear, 3 exponential,
                                  // 4 target, 5 curve (a: the values), 6 cancel, 7 cancel and hold; -1 read the value
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    ANode* n = nodeOf(*c, vm.toInt32(ci.arg(1)));
    int index = vm.toInt32(ci.arg(2)), op = vm.toInt32(ci.arg(3));
    if (!n || index < 0 || index >= (int)n->params.size()) return Value::undef();
    Param& p = n->params[index];
    double now = c->frame / c->sampleRate, a = vm.toNumber(ci.arg(4)), b = vm.toNumber(ci.arg(5)), k = vm.toNumber(ci.arg(6));
    switch (op) {
    case -1: return Value::num(p.events.empty() ? p.value : std::clamp((float)valueAt(p, now, p.events.size()), p.minValue, p.maxValue));
    case 0: p.value = (float)a; break;
    case 1: addEvent(p, {Event::Set, b, a}, now); break;
    case 2: addEvent(p, {Event::Linear, b, a}, now); break;
    case 3: addEvent(p, {Event::Exponential, b, a}, now); break;
    case 4: addEvent(p, {Event::Target, b, a, k}, now); break;
    case 5: {
        Event e{Event::Curve, b, 0, 0, k};
        e.curve = floatsOf(ci.arg(4));
        addEvent(p, std::move(e), now);
        break;
    }
    case 6: p.events.erase(std::remove_if(p.events.begin(), p.events.end(), [&](const Event& e) { return e.time >= b; }), p.events.end()); break;
    case 7: {
        double held = valueAt(p, b, p.events.size());
        p.events.erase(std::remove_if(p.events.begin(), p.events.end(), [&](const Event& e) { return e.time > b; }), p.events.end());
        addEvent(p, {Event::Set, b, held}, now);
        break;
    }
    }
    return Value::undef();
}
Value audioSet(CallInfo& ci) {  // set(context, node, key, value, ...)
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    ANode* n = nodeOf(*c, vm.toInt32(ci.arg(1)));
    if (!n) return Value::undef();
    std::string key;  // (an ASCII name)
    for (char16_t ch : vm.toStr16(ci.arg(2))) key += (char)(ch < 128 ? ch : '?');
    Value v = ci.arg(3);
    if (key == "wave") n->wave = vm.toInt32(v);
    else if (key == "periodicWave") {  // (value: real, then imag and whether to normalize)
        n->wave = 4;
        n->tables = makeTables(floatsOf(v), floatsOf(ci.arg(4)), vm.toBool(ci.arg(5)), -1);
    } else if (key == "buffer") {  // (value: an array of the channels' Float32Arrays; then the sample rate)
        auto b = std::make_shared<Buffer>();
        b->sampleRate = vm.toNumber(ci.arg(4));
        if (v.isObject() && v.asObject()->cls == Cls::Array)
            for (Value ch : ((JSArray*)v.asObject())->elems) b->channels.push_back(floatsOf(ch));
        n->buffer = b;
    } else if (key == "loop") n->loop = vm.toBool(v);
    else if (key == "loopStart") n->loopStart = vm.toNumber(v);
    else if (key == "loopEnd") n->loopEnd = vm.toNumber(v);
    else if (key == "channelCount") n->channelCount = std::clamp(vm.toInt32(v), 1, 32);
    else if (key == "channelCountMode") n->mode = vm.toInt32(v);
    else if (key == "channelInterpretation") n->interpretation = vm.toInt32(v);
    return Value::undef();
}
Value audioStart(CallInfo& ci) {  // start(context, node, when, offset, duration)
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    ANode* n = nodeOf(*c, vm.toInt32(ci.arg(1)));
    if (!n) return Value::undef();
    double now = c->frame / c->sampleRate;
    n->start = std::max(vm.toNumber(ci.arg(2)), now);
    n->offset = ci.arg(3).isUndef() ? 0 : std::max(0.0, vm.toNumber(ci.arg(3)));
    n->duration = ci.arg(4).isUndef() ? kNever : std::max(0.0, vm.toNumber(ci.arg(4)));
    if (n->buffer) {
        double len = n->buffer->length() / n->buffer->sampleRate;
        if (n->offset > len && !n->loop) n->offset = len;
        n->playhead = n->offset * n->buffer->sampleRate;
    }
    return Value::undef();
}
Value audioStop(CallInfo& ci) {  // stop(context, node, when)
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    if (ANode* n = nodeOf(*c, ci.vm.toInt32(ci.arg(1)))) n->stop = std::max(ci.vm.toNumber(ci.arg(2)), c->frame / c->sampleRate);
    return Value::undef();
}
Value audioRender(CallInfo& ci) {  // render(context, length) -> [Float32Array per channel]: an offline context's whole output
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    JSArray* out = vm.newArray();
    Value keep = Value::cell(out);
    if (!c) return keep;
    std::lock_guard<std::mutex> lk(c->mu);
    uint32_t length = (uint32_t)std::max(0.0, vm.toNumber(ci.arg(1)));
    std::vector<JSTypedArray*> chans;
    for (int ch = 0; ch < c->channels; ++ch) {
        JSTypedArray* t = newTypedArray(vm, TA::F32, length);
        out->elems.push_back(Value::cell(t));
        chans.push_back(t);
    }
    std::vector<float> q((size_t)c->channels * kQuantum);
    for (uint32_t at = 0; at < length; at += kQuantum) {
        renderQuantum(*c, q.data(), c->channels);
        uint32_t n = std::min<uint32_t>(kQuantum, length - at);
        for (int ch = 0; ch < c->channels; ++ch) std::copy(q.begin() + ch * kQuantum, q.begin() + ch * kQuantum + n, (float*)(chans[ch]->buffer->data() + chans[ch]->offset) + at);
    }
    return keep;
}
Value audioEnded(CallInfo& ci) {  // ended(context) -> [node ids]: the sources that ended since it was last asked
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    JSArray* out = vm.newArray();
    Value keep = Value::cell(out);
    if (!c) return keep;
    std::lock_guard<std::mutex> lk(c->mu);
    for (int id : c->ended) out->elems.push_back(Value::i32(id));
    c->ended.clear();
    return keep;
}
Value audioTime(CallInfo& ci) {  // time(context): currentTime
    Context* c = contextOf(ci);
    if (!c) return Value::num(0);
    std::lock_guard<std::mutex> lk(c->mu);
    return Value::num(c->frame / c->sampleRate);
}
Value audioClose(CallInfo& ci) {  // close(context)
    auto& m = contextsOf(ci.vm);
    auto it = m.find(ci.vm.toInt32(ci.arg(0)));
    if (it == m.end()) return Value::undef();
    stopOutput(*it->second);
    m.erase(it);
    return Value::undef();
}
Value audioDevice(CallInfo& ci) {  // device() -> [rate, channels] of the output
    double rate;
    int channels;
    deviceFormat(rate, channels);
    JSArray* a = ci.vm.newArray();
    Value keep = Value::cell(a);
    a->elems.push_back(Value::num(rate));
    a->elems.push_back(Value::i32(channels));
    return keep;
}
Value audioRealtime(CallInfo& ci) {  // realtime(context): it renders to the output from now on, while running
    Context* c = contextOf(ci);
    if (!c || c->output.joinable()) return Value::undef();
    c->wake = hooks()[{&ci.vm, ci.vm.currentRealm}].wake;
    c->output = std::thread(gAudible ? deviceOutput : silentOutput, c);
    return Value::undef();
}
Value audioRun(CallInfo& ci) {  // run(context, running): resume or suspend its rendering
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    c->running = ci.vm.toBool(ci.arg(1));
    return Value::undef();
}
Value audioDecode(CallInfo& ci) {  // decode(bytes (a Uint8Array), rate) -> [Float32Array per channel], or null
    Vm& vm = ci.vm;
    Value v = ci.arg(0);
    if (!v.isObject() || v.asObject()->cls != Cls::TypedArray) return Value::null();
    auto* t = (JSTypedArray*)v.asObject();
    if (typedOutOfBounds(t)) return Value::null();
    std::vector<std::vector<float>> chans;
    if (!decodeAudio(t->buffer->data() + t->offset, typedLength(t), vm.toNumber(ci.arg(1)), chans)) return Value::null();
    JSArray* out = vm.newArray();
    Value keep = Value::cell(out);
    for (auto& ch : chans) {
        JSTypedArray* a = newTypedArray(vm, TA::F32, (uint32_t)ch.size());
        std::copy(ch.begin(), ch.end(), (float*)(a->buffer->data() + a->offset));
        out->elems.push_back(Value::cell(a));
    }
    return keep;
}
Value audioHooks(CallInfo& ci) {  // hooks(fn): fn(context) when sources of that context ended
    hooks()[{&ci.vm, ci.vm.currentRealm}].hook = ci.arg(0);
    return Value::undef();
}

}  // namespace

void webaudio_install(Vm& vm, JSObject* G, std::function<void()> wake, bool audible) {
    hooks()[{&vm, vm.currentRealm}].wake = std::move(wake);
    gAudible = audible;
    vm.rootTracers.push_back([&vm, realm = vm.currentRealm](Gc& g) {
        auto it = hooks().find({&vm, realm});
        if (it != hooks().end()) g.mark(it->second.hook);
    });
    JSObject* o = vm.newObject();
    struct F {
        const char* name;
        NativeFn fn;
    };
    static const F fns[] = {{"context", audioContext}, {"create", audioCreate}, {"connect", audioConnect}, {"disconnect", audioDisconnect},
                            {"param", audioParam}, {"set", audioSet}, {"start", audioStart}, {"stop", audioStop},
                            {"render", audioRender}, {"ended", audioEnded}, {"time", audioTime}, {"close", audioClose},
                            {"device", audioDevice}, {"realtime", audioRealtime}, {"run", audioRun}, {"hooks", audioHooks},
                            {"decode", audioDecode}};
    for (const F& f : fns) vm.defFn(o, f.name, f.fn, 2);
    vm.def(G, "__audio", Value::cell(o), PF_W | PF_C);
}

void webaudio_pump(Vm& vm) {
    auto h = hooks().find({&vm, vm.currentRealm});
    auto r = registry().find({&vm, vm.currentRealm});
    if (h == hooks().end() || r == registry().end() || !vm.isCallable(h->second.hook)) return;
    std::vector<int> due;
    for (auto& [id, c] : r->second) {
        std::lock_guard<std::mutex> lk(c->mu);
        if (!c->ended.empty()) due.push_back(id);
    }
    for (int id : due) {
        Value args[] = {Value::i32(id)};
        try {
            vm.call(h->second.hook, Value::undef(), args, 1);
        } catch (JSThrow&) {
            vm.pending = Value::undef();  // (the prelude's hook reports its own errors)
        }
    }
}

void webaudio_release(Vm& vm) {
    auto it = registry().find({&vm, vm.currentRealm});
    if (it != registry().end())
        for (auto& [id, c] : it->second) stopOutput(*c);
    registry().erase({&vm, vm.currentRealm});
    hooks().erase({&vm, vm.currentRealm});
}

}  // namespace tb
