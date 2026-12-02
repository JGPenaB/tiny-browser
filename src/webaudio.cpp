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
#include <array>
#include <complex>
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

enum NodeType { Destination, Gain, Oscillator, BufferSource, ConstantSource, Biquad, Delay, StereoPanner, Analyser, Compressor, WaveShaper,
                Splitter, Merger, IIRFilter, Panner, Listener, Convolver };

// An automation event (1.6.3): setValueAtTime, linearRampToValueAtTime, exponentialRampToValueAtTime,
// setTargetAtTime, setValueCurveAtTime
struct Event {
    enum Type { Set, Linear, Exponential, Target, Curve } type;
    double time, value = 0, constant = 0, duration = 0;
    std::vector<float> curve;
};
struct Conn {  // (one node's output)
    int node = 0, output = 0;
    bool operator==(const Conn& o) const { return node == o.node && output == o.output; }
};
struct Param {
    float value = 0, minValue = -3.4028235e38f, maxValue = 3.4028235e38f;
    bool aRate = true;
    std::vector<Event> events;  // in time order
    std::vector<Conn> inputs;   // the outputs added to it
    float out[kQuantum] = {};   // its value at each frame of the quantum rendered last
};
struct Buffer {
    double sampleRate = 44100;
    std::vector<std::vector<float>> channels;
    size_t length() const { return channels.empty() ? 0 : channels[0].size(); }
};
// A convolver's impulse response, as the spectra of its 128-frame parts (each zero-padded to 256 points), for
// uniformly partitioned overlap-save convolution; and, for each input channel, the spectra of its last inputs
struct Convolution {
    int channels = 0;                                      // (the response's: 1, 2 or 4)
    std::vector<std::vector<std::vector<std::complex<float>>>> parts;  // [channel][part][bin]
    float scale = 1;
    std::vector<std::vector<std::vector<std::complex<float>>>> history;  // [input channel][part ago][bin]
    std::vector<std::vector<float>> last;                  // [input channel]: its previous 128 frames
    size_t at = 0;                                         // (where the newest input spectrum is in history)
};
constexpr size_t kAnalysed = 32768;  // (the most an analyser looks back: its largest fftSize)
struct ANode {
    NodeType type = Gain;
    int channelCount = 2, mode = 0, interpretation = 0;  // (mode: max, clamped-max, explicit; interpretation: speakers, discrete)
    std::vector<std::vector<Conn>> inputs;                // each input's connections
    std::vector<Param> params;
    double start = kNever, stop = kNever, offset = 0, duration = kNever;  // a scheduled source's times, in seconds
    bool ended = false;
    int wave = 0;  // an oscillator's: sine, square, sawtooth, triangle, custom
    std::vector<std::vector<float>> tables;  // its custom wave's tables, as many partials as each allows
    double phase = 0;
    std::shared_ptr<Buffer> buffer;
    bool loop = false;
    double loopStart = 0, loopEnd = 0, playhead = 0, played = 0;
    int filter = 0;                               // a biquad's type: lowpass, highpass, bandpass, lowshelf, highshelf, peaking, notch, allpass
    std::vector<std::array<double, 4>> state;     // a biquad's last two inputs and outputs, for each channel
    std::vector<double> ff, fb;                   // an IIR filter's coefficients
    std::vector<std::vector<double>> history;     // its past inputs, then outputs, for each channel
    std::vector<std::vector<float>> line;         // a delay's line, for each channel
    size_t lineAt = 0;                            // (where this quantum's input goes in it)
    double maxDelay = 1;
    bool early = false;                           // (its output this quantum was made before its input was taken: a cycle)
    std::vector<float> recent;                    // an analyser's last input, mixed to one channel (kAnalysed of it)
    size_t recentAt = 0;
    std::vector<double> smoothed;                 // its smoothed magnitudes, and when they were made
    uint64_t smoothedAt = ~0ull;
    double envelope = 0;                          // a compressor's gain reduction now (dB), and what it reports
    float reduction = 0;
    double refDistance = 1, maxDistance = 10000, rolloff = 1, coneInner = 360, coneOuter = 360, coneOuterGain = 0;  // a panner's
    int distanceModel = 1;                        // (linear, inverse, exponential)
    std::shared_ptr<Convolution> convolution;     // a convolver's response
    std::vector<float> curve;                     // a wave shaper's curve
    bool hasCurve = false;
    std::vector<int> outChannels = {1};           // each output's channels
    std::vector<std::vector<float>> outs = {std::vector<float>(kQuantum)};  // each output: its channels, one after another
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
std::vector<double> doublesOf(Value v) {  // (a Float64Array's numbers)
    std::vector<double> out;
    if (v.isObject() && v.asObject()->cls == Cls::TypedArray) {
        auto* t = (JSTypedArray*)v.asObject();
        if (t->type == TA::F64 && !typedOutOfBounds(t)) {
            const double* p = (const double*)(t->buffer->data() + t->offset);
            out.assign(p, p + typedLength(t));
        }
    }
    return out;
}
float* floatData(Value v, uint32_t& length) {  // (a Float32Array's memory, to write into)
    JSTypedArray* t = floats(v);
    length = t ? typedLength(t) : 0;
    return t ? (float*)(t->buffer->data() + t->offset) : nullptr;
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

// An FFT of 256 points, in place (forward, or inverse unscaled)
void fft256(std::complex<float>* x, bool inverse) {
    const int n = 256;
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        double a = (inverse ? 2 : -2) * kPi / len;
        std::complex<float> w((float)std::cos(a), (float)std::sin(a));
        for (int i = 0; i < n; i += len) {
            std::complex<float> wk = 1;
            for (int k = 0; k < len / 2; ++k, wk *= w) {
                auto u = x[i + k], v = x[i + k + len / 2] * wk;
                x[i + k] = u + v, x[i + k + len / 2] = u - v;
            }
        }
    }
}
// A convolver's response prepared (1.17: normalized by its RMS power when asked, calculateNormalizationScale)
std::shared_ptr<Convolution> prepareConvolution(const std::vector<std::vector<float>>& ir, double rate, bool normalize) {
    auto cv = std::make_shared<Convolution>();
    cv->channels = (int)ir.size();
    size_t length = ir.empty() ? 0 : ir[0].size();
    if (normalize) {
        double power = 0;
        for (auto& ch : ir)
            for (float s : ch) power += (double)s * s;
        power = std::sqrt(power / (std::max<size_t>(1, ir.size() * length)));
        if (!std::isfinite(power) || power < 0.000125) power = 0.000125;
        double scale = 1 / power * 0.00125;
        if (rate > 0) scale *= 44100 / rate;
        if (cv->channels == 4) scale *= 0.5;
        cv->scale = (float)scale;
    }
    size_t parts = std::max<size_t>(1, (length + kQuantum - 1) / kQuantum);
    for (auto& ch : ir) {
        std::vector<std::vector<std::complex<float>>> spectra;
        for (size_t p = 0; p < parts; ++p) {
            std::vector<std::complex<float>> x(256);
            for (int i = 0; i < kQuantum && p * kQuantum + i < ch.size(); ++i) x[i] = ch[p * kQuantum + i];
            fft256(x.data(), false);
            spectra.push_back(std::move(x));
        }
        cv->parts.push_back(std::move(spectra));
    }
    return cv;
}
// ---- rendering (2.4): a node's outputs for the quantum, its inputs and parameters first
void pull(Context& c, int id);
const std::vector<float>* outputOf(Context& c, Conn k, int& channels) {
    ANode* n = nodeOf(c, k.node);
    if (!n || k.output >= (int)n->outs.size()) return nullptr;
    channels = n->outChannels[k.output];
    return &n->outs[k.output];
}
// The channels of an input, mixed (computedNumberOfChannels: 1.5.? channelCountMode)
int mixInput(Context& c, const ANode& n, const std::vector<Conn>& from, std::vector<float>& into) {
    int widest = 0, ch = 0;
    for (const Conn& k : from) {
        pull(c, k.node);
        if (outputOf(c, k, ch)) widest = std::max(widest, ch);
    }
    int count = n.mode == 2 ? n.channelCount : n.mode == 1 ? std::min(std::max(widest, 1), n.channelCount) : std::max(widest, 1);
    into.assign((size_t)count * kQuantum, 0.f);
    for (const Conn& k : from)
        if (const auto* src = outputOf(c, k, ch)) mixInto(into.data(), count, src->data(), ch, n.interpretation == 0);
    return count;
}
void setOutput(ANode& n, int output, int channels) {
    n.outChannels[output] = channels;
    n.outs[output].assign((size_t)channels * kQuantum, 0.f);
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
// A biquad filter's coefficients (1.13.?, from the Audio EQ Cookbook): b0, b1, b2, a1, a2, divided by a0
void biquadCoefficients(int type, double f, double q, double g, double sr, double co[5]) {
    double w0 = 2 * kPi * std::clamp(f, 0.0, sr / 2) / sr, cw = std::cos(w0), sw = std::sin(w0), A = std::pow(10.0, g / 40);
    double aQ = sw / (2 * std::max(q, 1e-30)), aQdB = sw / (2 * std::pow(10.0, q / 20)), aS = sw / 2 * std::sqrt(2.0), sA = 2 * aS * std::sqrt(A);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (type) {
    case 0: b0 = (1 - cw) / 2, b1 = 1 - cw, b2 = (1 - cw) / 2, a0 = 1 + aQdB, a1 = -2 * cw, a2 = 1 - aQdB; break;
    case 1: b0 = (1 + cw) / 2, b1 = -(1 + cw), b2 = (1 + cw) / 2, a0 = 1 + aQdB, a1 = -2 * cw, a2 = 1 - aQdB; break;
    case 2: b0 = aQ, b1 = 0, b2 = -aQ, a0 = 1 + aQ, a1 = -2 * cw, a2 = 1 - aQ; break;
    case 3: b0 = A * ((A + 1) - (A - 1) * cw + sA), b1 = 2 * A * ((A - 1) - (A + 1) * cw), b2 = A * ((A + 1) - (A - 1) * cw - sA);
            a0 = (A + 1) + (A - 1) * cw + sA, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - sA; break;
    case 4: b0 = A * ((A + 1) + (A - 1) * cw + sA), b1 = -2 * A * ((A - 1) + (A + 1) * cw), b2 = A * ((A + 1) + (A - 1) * cw - sA);
            a0 = (A + 1) - (A - 1) * cw + sA, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - sA; break;
    case 5: b0 = 1 + aQ * A, b1 = -2 * cw, b2 = 1 - aQ * A, a0 = 1 + aQ / A, a1 = -2 * cw, a2 = 1 - aQ / A; break;
    case 6: b0 = 1, b1 = -2 * cw, b2 = 1, a0 = 1 + aQ, a1 = -2 * cw, a2 = 1 - aQ; break;
    case 7: b0 = 1 - aQ, b1 = -2 * cw, b2 = 1 + aQ, a0 = 1 + aQ, a1 = -2 * cw, a2 = 1 - aQ; break;
    }
    co[0] = b0 / a0, co[1] = b1 / a0, co[2] = b2 / a0, co[3] = a1 / a0, co[4] = a2 / a0;
}
// A delay's output for this quantum, from its line: `cycle` when its input cannot come first (it is in a cycle, so
// its delay is at least a quantum: 1.18)
void delayOut(Context& c, ANode& n, bool cycle) {
    int chs = n.line.empty() ? 1 : (int)n.line.size();
    setOutput(n, 0, chs);
    if (n.line.empty()) return;
    size_t L = n.line[0].size();
    for (int i = 0; i < kQuantum; ++i) {
        double d = std::clamp((double)n.params[0].out[i], 0.0, n.maxDelay) * c.sampleRate;
        if (cycle) d = std::max(d, (double)kQuantum);
        double at = (double)(n.lineAt + i) - d;
        while (at < 0) at += L;
        size_t a = (size_t)at % L, b = (a + 1) % L;
        double frac = at - std::floor(at);
        for (int ch = 0; ch < chs; ++ch) n.outs[0][ch * kQuantum + i] = (float)(n.line[ch][a] + (n.line[ch][b] - n.line[ch][a]) * frac);
    }
}
void pull(Context& c, int id) {
    ANode* np = nodeOf(c, id);
    if (!np || np->rendered == c.frame) return;
    ANode& n = *np;
    if (n.busy) {
        if (n.type == Delay && !n.early) {  // (a cycle through a delay: its output from what it had)
            delayOut(c, n, true);
            n.early = true;
        } else if (n.type != Delay)
            for (auto& o : n.outs) std::fill(o.begin(), o.end(), 0.f);  // (any other cycle is silent: 1.? cycles need a delay)
        return;
    }
    n.busy = true;
    for (Param& p : n.params) computeParam(c, p);
    std::vector<float> in;
    int count = 1;
    if (!n.inputs.empty() && n.type != Merger) count = mixInput(c, n, n.inputs[0], in);
    switch (n.type) {
    case Destination:
    case Gain:
    case Analyser: {
        setOutput(n, 0, count);
        n.outs[0] = in;
        if (n.type == Gain)
            for (int ch = 0; ch < count; ++ch)
                for (int i = 0; i < kQuantum; ++i) n.outs[0][ch * kQuantum + i] *= n.params[0].out[i];
        if (n.type == Analyser)  // (what it saw, mixed to one channel: 1.8)
            for (int i = 0; i < kQuantum; ++i) {
                float m = 0;
                if (count == 2 && n.interpretation == 0) m = 0.5f * (in[i] + in[kQuantum + i]);
                else for (int ch = 0; ch < count; ++ch) m += in[ch * kQuantum + i];
                if (count > 2 && n.interpretation == 0) m /= count;  // (an approximation of the speakers' down-mix beyond stereo)
                n.recent[n.recentAt] = m;
                n.recentAt = (n.recentAt + 1) % kAnalysed;
            }
        break;
    }
    case Oscillator:
    case ConstantSource: {
        setOutput(n, 0, 1);
        float* out = n.outs[0].data();
        int from, to;
        playing(c, n, from, to);
        const auto& tables = n.type == Oscillator && n.wave > 0 ? (n.wave == 4 ? n.tables : builtInTables(n.wave)) : n.tables;
        for (int i = from; i < to; ++i) {
            if (n.type == ConstantSource) {
                out[i] = n.params[0].out[i];
                continue;
            }
            double f = n.params[0].out[i] * std::pow(2.0, n.params[1].out[i] / 1200), nyquist = c.sampleRate / 2;
            if (std::fabs(f) >= nyquist) f = 0;  // (above the Nyquist frequency: silence, 1.27)
            if (n.wave == 0) out[i] = (float)std::sin(2 * kPi * n.phase);
            else if (!tables.empty()) {
                size_t which = 0;  // (the table with the most partials that stay below the Nyquist frequency)
                while (which + 1 < tables.size() && (double)(1u << (which + 1)) * std::fabs(f) < nyquist) ++which;
                double x = n.phase * kTable;
                int a = (int)x;
                double frac = x - a;
                const auto& tb = tables[which];
                out[i] = (float)(tb[a % kTable] + (tb[(a + 1) % kTable] - tb[a % kTable]) * frac);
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
        setOutput(n, 0, chs);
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
                n.outs[0][ch * kQuantum + i] = (float)(s0 + (s1 - s0) * frac);
            }
            n.playhead += rate;
            n.played += std::fabs(rate);
        }
        if (stopped || (to < kQuantum && n.stop != kNever && (c.frame + kQuantum) / c.sampleRate >= n.stop)) endSource(c, n, id);
        break;
    }
    case Biquad: {
        setOutput(n, 0, count);
        n.state.resize(count, {0, 0, 0, 0});
        double co[5], last[3] = {-1, -1, -1};
        for (int i = 0; i < kQuantum; ++i) {
            double f = n.params[0].out[i] * std::pow(2.0, n.params[1].out[i] / 1200), q = n.params[2].out[i], g = n.params[3].out[i];
            if (f != last[0] || q != last[1] || g != last[2]) {
                biquadCoefficients(n.filter, f, q, g, c.sampleRate, co);
                last[0] = f, last[1] = q, last[2] = g;
            }
            for (int ch = 0; ch < count; ++ch) {
                auto& s = n.state[ch];
                double x = in[ch * kQuantum + i], y = co[0] * x + co[1] * s[0] + co[2] * s[1] - co[3] * s[2] - co[4] * s[3];
                s[1] = s[0], s[0] = x, s[3] = s[2], s[2] = y;
                n.outs[0][ch * kQuantum + i] = (float)y;
            }
        }
        break;
    }
    case IIRFilter: {
        setOutput(n, 0, count);
        size_t nf = n.ff.size(), nb = n.fb.size();
        n.history.resize(count, std::vector<double>(nf + nb, 0.0));
        for (int ch = 0; ch < count; ++ch) {
            auto& h = n.history[ch];  // (x[n-1..], then y[n-1..])
            for (int i = 0; i < kQuantum; ++i) {
                double x = in[ch * kQuantum + i], y = nf ? n.ff[0] * x : 0;
                for (size_t k = 1; k < nf; ++k) y += n.ff[k] * h[k - 1];
                for (size_t k = 1; k < nb; ++k) y -= n.fb[k] * h[nf - 1 + k - 1];
                y /= nb && n.fb[0] != 0 ? n.fb[0] : 1;
                for (size_t k = nf - 1; k > 1; --k) h[k - 1] = h[k - 2];
                if (nf > 1) h[0] = x;
                for (size_t k = nb - 1; k > 1; --k) h[nf - 1 + k - 1] = h[nf - 1 + k - 2];
                if (nb > 1) h[nf - 1] = y;
                n.outs[0][ch * kQuantum + i] = (float)y;
            }
        }
        break;
    }
    case Delay: {
        size_t L = (size_t)std::ceil(n.maxDelay * c.sampleRate) + 2 * kQuantum;
        if ((int)n.line.size() != count || n.line[0].size() != L) {  // (as many lines as the input has channels)
            n.line.assign(count, std::vector<float>(L, 0.f));
            n.lineAt = 0;
            n.early = false;
        }
        for (int ch = 0; ch < count; ++ch)
            for (int i = 0; i < kQuantum; ++i) n.line[ch][(n.lineAt + i) % L] = in[ch * kQuantum + i];
        if (!n.early) delayOut(c, n, false);
        n.lineAt = (n.lineAt + kQuantum) % L;
        n.early = false;
        break;
    }
    case StereoPanner: {  // (equal-power: 1.25.?)
        setOutput(n, 0, 2);
        float* L = n.outs[0].data();
        float* R = L + kQuantum;
        for (int i = 0; i < kQuantum; ++i) {
            double pan = std::clamp((double)n.params[0].out[i], -1.0, 1.0);
            if (count == 1) {
                double x = (pan + 1) / 2;
                L[i] = (float)(in[i] * std::cos(x * kPi / 2));
                R[i] = (float)(in[i] * std::sin(x * kPi / 2));
            } else {
                double x = pan <= 0 ? pan + 1 : pan, gl = std::cos(x * kPi / 2), gr = std::sin(x * kPi / 2);
                double l = in[i], r = in[kQuantum + i];
                if (pan <= 0) L[i] = (float)(l + r * gl), R[i] = (float)(r * gr);
                else L[i] = (float)(l * gl), R[i] = (float)(r + l * gr);
            }
        }
        break;
    }
    case Compressor: {  // (1.19 Processing: a 6 ms look-ahead, an envelope follower, a make-up gain from the curve)
        setOutput(n, 0, count);
        double T = n.params[0].out[0], K = n.params[1].out[0], R = std::max(1.0f, n.params[2].out[0]);
        double sr = c.sampleRate, attack = std::max(1.0, n.params[3].out[0] * sr), release = std::max(1.0, n.params[4].out[0] * sr);
        auto curve = [&](double x) {  // (identity to the threshold, a quadratic knee in dB to threshold + knee, then 1 / ratio)
            double db = x > 0 ? 20 * std::log10(x) : -1000, y;
            if (db <= T) y = db;
            else if (K > 0 && db < T + K) y = db + (1 / R - 1) * (db - T) * (db - T) / (2 * K);
            else y = K > 0 ? T + K / 2 + K / (2 * R) + (db - T - K) / R : T + (db - T) / R;
            return std::pow(10.0, y / 20);
        };
        double makeup = std::pow(1 / curve(1.0), 0.6), ka = 1 - std::exp(-1 / attack), kr = 1 - std::exp(-1 / release);
        size_t D = (size_t)std::lround(0.006 * sr) + 1;
        if ((int)n.line.size() != count || n.line[0].size() != D) n.line.assign(count, std::vector<float>(D, 0.f)), n.lineAt = 0;
        double gain = n.envelope == 0 ? 1 : n.envelope, reductionGain = gain * makeup;
        for (int i = 0; i < kQuantum; ++i) {
            double x = 0;
            for (int ch = 0; ch < count; ++ch) x = std::max(x, (double)std::fabs(in[ch * kQuantum + i]));
            double attenuation = x < 0.0001 ? 1 : curve(x) / x, detector = std::min(1.0, attenuation);
            if (attenuation > gain) gain = std::min(1.0, gain * std::pow(detector / gain, kr));  // (releasing)
            else gain += (detector - gain) * ka;                                                 // (attacking)
            reductionGain = gain * makeup;
            for (int ch = 0; ch < count; ++ch) {
                float delayed = n.line[ch][(n.lineAt + 1) % D];
                n.line[ch][n.lineAt] = in[ch * kQuantum + i];
                n.outs[0][ch * kQuantum + i] = (float)(delayed * reductionGain);
            }
            n.lineAt = (n.lineAt + 1) % D;
        }
        n.envelope = gain;
        n.reduction = (float)(20 * std::log10(reductionGain));  // (the metering gain: 1.19)
        break;
    }
    case WaveShaper: {  // (the curve from -1 to 1, interpolated: 1.31)
        setOutput(n, 0, count);
        size_t N = n.curve.size();
        for (int k = 0; k < count * kQuantum; ++k) {
            double x = in[k];
            if (!n.hasCurve || !N) { n.outs[0][k] = (float)x; continue; }
            double v = (N - 1) * (x + 1) / 2;
            if (v <= 0) n.outs[0][k] = n.curve[0];
            else if (v >= N - 1) n.outs[0][k] = n.curve[N - 1];
            else {
                size_t a = (size_t)v;
                n.outs[0][k] = (float)(n.curve[a] + (n.curve[a + 1] - n.curve[a]) * (v - a));
            }
        }
        break;
    }
    case Splitter:  // (each output one channel of the input: 1.15)
        for (size_t o = 0; o < n.outs.size(); ++o) {
            setOutput(n, (int)o, 1);
            if ((int)o < count) std::copy(in.begin() + o * kQuantum, in.begin() + (o + 1) * kQuantum, n.outs[o].begin());
        }
        break;
    case Convolver: {  // (1.17: mono or stereo in; a response of 1, 2 or 4 channels: what goes where)
        Convolution* cv = n.convolution.get();
        if (!cv || !cv->channels) {
            setOutput(n, 0, 1);
            break;
        }
        int outs = count == 1 && cv->channels == 1 ? 1 : 2;
        setOutput(n, 0, outs);
        size_t P = cv->parts[0].size();
        if ((int)cv->history.size() != count) {
            cv->history.assign(count, std::vector<std::vector<std::complex<float>>>(P, std::vector<std::complex<float>>(256)));
            cv->last.assign(count, std::vector<float>(kQuantum, 0.f));
            cv->at = 0;
        }
        cv->at = (cv->at + 1) % P;
        for (int ch = 0; ch < count; ++ch) {  // (this input's spectrum: its last 128 frames, then these)
            auto& x = cv->history[ch][cv->at];
            for (int i = 0; i < kQuantum; ++i) x[i] = cv->last[ch][i], x[kQuantum + i] = in[ch * kQuantum + i];
            std::copy(in.begin() + ch * kQuantum, in.begin() + (ch + 1) * kQuantum, cv->last[ch].begin());
            fft256(x.data(), false);
        }
        auto convolve = [&](int input, int response, float* out) {  // (out += input * response, overlap-save)
            std::vector<std::complex<float>> y(256);
            for (size_t p = 0; p < P; ++p) {
                const auto& x = cv->history[input][(cv->at + P - p) % P];
                const auto& h = cv->parts[response][p];
                for (int k = 0; k <= 128; ++k) y[k] += x[k] * h[k];
            }
            for (int k = 129; k < 256; ++k) y[k] = std::conj(y[256 - k]);  // (a real signal's spectrum)
            fft256(y.data(), true);
            for (int i = 0; i < kQuantum; ++i) out[i] += y[kQuantum + i].real() / 256 * cv->scale;
        };
        float* L = n.outs[0].data();
        float* R = outs == 2 ? L + kQuantum : nullptr;
        int inR = count == 2 ? 1 : 0;
        if (cv->channels == 1) {
            convolve(0, 0, L);
            if (R) convolve(inR, 0, R);
        } else if (cv->channels == 2) {
            convolve(0, 0, L);
            convolve(inR, 1, R);
        } else {  // (true stereo: left to left and right, right to left and right)
            convolve(0, 0, L);
            convolve(0, 1, R);
            convolve(inR, 2, L);
            convolve(inR, 3, R);
        }
        break;
    }
    case Panner: {  // (6: azimuth from the listener, equal-power panning, the distance model's gain and the cone's)
        setOutput(n, 0, 2);
        ANode& L = c.nodes[-1];
        if (L.rendered != c.frame) {
            for (Param& p : L.params) computeParam(c, p);
            L.rendered = c.frame;
        }
        double gl = 0, gr = 0, gain = 1, azimuth = 0, last[15] = {};
        bool have = false;
        for (int i = 0; i < kQuantum; ++i) {
            double v[15];
            for (int k = 0; k < 6; ++k) v[k] = n.params[k].out[i];
            for (int k = 0; k < 9; ++k) v[6 + k] = L.params[k].out[i];
            if (!have || !std::equal(v, v + 15, last)) {
                std::copy(v, v + 15, last);
                have = true;
                using V3 = std::array<double, 3>;
                auto sub = [](V3 a, V3 b) { return V3{a[0] - b[0], a[1] - b[1], a[2] - b[2]}; };
                auto dot = [](V3 a, V3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
                auto cross = [](V3 a, V3 b) { return V3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; };
                auto norm = [&](V3 a) { double l = std::sqrt(dot(a, a)); return l > 0 ? V3{a[0] / l, a[1] / l, a[2] / l} : a; };
                V3 src{v[0], v[1], v[2]}, orient{v[3], v[4], v[5]}, pos{v[6], v[7], v[8]}, fwd{v[9], v[10], v[11]}, up{v[12], v[13], v[14]};
                V3 rel = sub(src, pos);
                double distance = std::sqrt(dot(rel, rel));
                azimuth = 0;
                if (distance > 0) {  // (6.2 azimuth: on the listener's horizontal plane, from its front, turning right)
                    V3 s = norm(rel), right = norm(cross(fwd, up)), front = norm(fwd), upn = cross(right, front);
                    V3 projected = norm(sub(s, V3{upn[0] * dot(s, upn), upn[1] * dot(s, upn), upn[2] * dot(s, upn)}));
                    azimuth = 180 / kPi * std::acos(std::clamp(dot(projected, right), -1.0, 1.0));
                    if (dot(projected, front) < 0) azimuth = 360 - azimuth;
                    azimuth = azimuth <= 270 ? 90 - azimuth : 450 - azimuth;
                }
                double a = std::clamp(azimuth, -180.0, 180.0);  // (6.3.1 equal power)
                if (a < -90) a = -180 - a;
                else if (a > 90) a = 180 - a;
                double x = count == 1 ? (a + 90) / 180 : a <= 0 ? (a + 90) / 90 : a / 90;
                gl = std::cos(x * kPi / 2), gr = std::sin(x * kPi / 2);
                azimuth = a;
                double d = distance, ref = n.refDistance, most = n.maxDistance, roll = n.rolloff;  // (6.4 distance)
                if (n.distanceModel == 0) gain = 1 - std::clamp(roll, 0.0, 1.0) * (std::clamp(d, std::min(ref, most), std::max(ref, most)) - ref) / (most - ref == 0 ? 1 : most - ref);
                else if (n.distanceModel == 1) gain = ref / (ref + roll * (std::max(d, ref) - ref));
                else gain = std::pow(std::max(d, ref) / ref, -roll);
                if (!(dot(orient, orient) == 0 || (n.coneInner >= 360 && n.coneOuter >= 360))) {  // (6.5 the cone)
                    double angle = 180 / kPi * std::acos(std::clamp(dot(norm(sub(pos, src)), norm(orient)), -1.0, 1.0));
                    double inner = n.coneInner / 2, outer = n.coneOuter / 2;
                    if (angle > inner) gain *= angle >= outer ? n.coneOuterGain : (1 - (angle - inner) / (outer - inner)) + n.coneOuterGain * (angle - inner) / (outer - inner);
                }
            }
            float* outL = n.outs[0].data();
            float* outR = outL + kQuantum;
            if (count == 1) outL[i] = (float)(in[i] * gl * gain), outR[i] = (float)(in[i] * gr * gain);
            else if (azimuth <= 0) outL[i] = (float)((in[i] + in[kQuantum + i] * gl) * gain), outR[i] = (float)(in[kQuantum + i] * gr * gain);
            else outL[i] = (float)(in[i] * gl * gain), outR[i] = (float)((in[kQuantum + i] + in[i] * gr) * gain);
        }
        break;
    }
    case Merger: {  // (each input, mixed to one channel, a channel of the output: 1.14)
        int m = (int)n.inputs.size();
        setOutput(n, 0, m);
        for (int k = 0; k < m; ++k) {
            mixInput(c, n, n.inputs[k], in);
            std::copy(in.begin(), in.begin() + kQuantum, n.outs[0].begin() + k * kQuantum);
        }
        break;
    }
    }
    n.rendered = c.frame;
    n.busy = false;
}
void renderQuantum(Context& c, float* dst, int channels) {  // (the destination's channels, one after another)
    pull(c, 0);
    for (auto& [id, n] : c.nodes)  // (an analyser takes in what comes to it, whether or not it goes on: 1.8)
        if (n.type == Analyser) pull(c, id);
    ANode& d = c.nodes[0];
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < kQuantum; ++i) dst[ch * kQuantum + i] = ch < d.outChannels[0] ? d.outs[0][ch * kQuantum + i] : 0.f;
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
    d.inputs.resize(1);
    c->nodes[0] = d;
    ANode listener;  // (the context's AudioListener: its position, forward and up, 1.? AudioListener)
    float big = 3.4028235e38f;
    listener.type = Listener;
    for (float v : {0.f, 0.f, 0.f, 0.f, 0.f, -1.f, 0.f, 1.f, 0.f}) listener.params.push_back(param(v, -big, big));
    c->nodes[-1] = listener;
    int id = nextContext++;
    contextsOf(ci.vm)[id] = std::move(c);
    return Value::i32(id);
}
Value audioCreate(CallInfo& ci) {  // create(context, type, n) -> node id; n: a splitter's outputs, a merger's inputs, a delay's most
    Context* c = contextOf(ci);
    if (!c) return Value::i32(0);
    std::lock_guard<std::mutex> lk(c->mu);
    ANode n;
    n.type = (NodeType)ci.vm.toInt32(ci.arg(1));
    double arg = ci.vm.toNumber(ci.arg(2));
    float nyquist = (float)(c->sampleRate / 2), big = 3.4028235e38f;
    int inputs = 1, outputs = 1;
    switch (n.type) {
    case Gain: n.params = {param(1)}; break;
    case Oscillator: n.params = {param(440, -nyquist, nyquist), param(0, -153600, 153600)}, inputs = 0; break;
    case BufferSource: n.params = {param(1, -big, big, false), param(0, -big, big, false)}, inputs = 0; break;
    case ConstantSource: n.params = {param(1)}, inputs = 0; break;
    case Biquad: n.params = {param(350, 0, nyquist), param(0, -153600, 153600), param(1), param(0, -big, 1541.27f)}; break;
    case Delay: n.maxDelay = arg > 0 ? arg : 1, n.params = {param(0, 0, (float)n.maxDelay)}; break;
    case StereoPanner: n.params = {param(0, -1, 1)}, n.mode = 1; break;
    case Compressor:
        n.params = {param(-24, -100, 0, false), param(30, 0, 40, false), param(12, 1, 20, false), param(0.003f, 0, 1, false), param(0.25f, 0, 1, false)};
        n.mode = 1;
        break;
    case Analyser: n.recent.assign(kAnalysed, 0.f); break;
    case Splitter: outputs = std::clamp((int)arg, 1, 32), n.channelCount = outputs, n.mode = 2, n.interpretation = 1; break;
    case Merger: inputs = std::clamp((int)arg, 1, 32), n.channelCount = 1, n.mode = 2; break;
    case Convolver: n.mode = 1; break;
    case Panner: n.params = {param(0, -big, big), param(0, -big, big), param(0, -big, big), param(1, -big, big), param(0, -big, big), param(0, -big, big)}, n.mode = 1; break;
    default: break;
    }
    n.inputs.resize(inputs);
    n.outChannels.assign(outputs, 1);
    n.outs.assign(outputs, std::vector<float>(kQuantum));
    int id = c->next++;
    c->nodes[id] = std::move(n);
    return Value::i32(id);
}
Value audioConnect(CallInfo& ci) {  // connect(context, from, output, to, input, param): to's input, or its parameter `param` (>= 0)
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    Conn k{vm.toInt32(ci.arg(1)), vm.toInt32(ci.arg(2))};
    int to = vm.toInt32(ci.arg(3)), input = vm.toInt32(ci.arg(4)), p = vm.toInt32(ci.arg(5));
    ANode* t = nodeOf(*c, to);
    if (!t || !nodeOf(*c, k.node)) return Value::undef();
    std::vector<Conn>* list = p >= 0 && p < (int)t->params.size() ? &t->params[p].inputs : input >= 0 && input < (int)t->inputs.size() ? &t->inputs[input] : nullptr;
    if (list && std::find(list->begin(), list->end(), k) == list->end()) list->push_back(k);
    return Value::undef();
}
Value audioDisconnect(CallInfo& ci) {  // disconnect(context, from, output, to, input, param): -1 any (param -1: no
                                       // parameter, -2: any), the connections from `from` that fit
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    int from = vm.toInt32(ci.arg(1)), output = vm.toInt32(ci.arg(2)), to = vm.toInt32(ci.arg(3)), input = vm.toInt32(ci.arg(4)), p = vm.toInt32(ci.arg(5));
    auto drop = [&](std::vector<Conn>& v) {
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Conn& k) { return k.node == from && (output < 0 || k.output == output); }), v.end());
    };
    for (auto& [id, n] : c->nodes) {
        if (to >= 0 && id != to) continue;
        if (p == -1 || p == -2)
            for (size_t i = 0; i < n.inputs.size(); ++i)
                if (input < 0 || input == (int)i) drop(n.inputs[i]);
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
    else if (key == "filterType") n->filter = vm.toInt32(v);
    else if (key == "convolver") {  // (value: an array of the response's channels, or null; then its rate and whether to normalize)
        std::vector<std::vector<float>> ir;
        if (v.isObject() && v.asObject()->cls == Cls::Array)
            for (Value ch : ((JSArray*)v.asObject())->elems) ir.push_back(floatsOf(ch));
        n->convolution = ir.empty() ? nullptr : prepareConvolution(ir, vm.toNumber(ci.arg(4)), vm.toBool(ci.arg(5)));
    }
    else if (key == "distanceModel") n->distanceModel = vm.toInt32(v);
    else if (key == "refDistance") n->refDistance = vm.toNumber(v);
    else if (key == "maxDistance") n->maxDistance = vm.toNumber(v);
    else if (key == "rolloffFactor") n->rolloff = vm.toNumber(v);
    else if (key == "coneInnerAngle") n->coneInner = vm.toNumber(v);
    else if (key == "coneOuterAngle") n->coneOuter = vm.toNumber(v);
    else if (key == "coneOuterGain") n->coneOuterGain = vm.toNumber(v);
    else if (key == "curve") n->hasCurve = !v.isNullish(), n->curve = floatsOf(v);
    else if (key == "iir") n->ff = doublesOf(v), n->fb = doublesOf(ci.arg(4)), n->history.clear();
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
Value audioResponse(CallInfo& ci) {  // response(context, node, frequencies, magnitudes, phases): a filter's, at the values now
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    ANode* n = nodeOf(*c, vm.toInt32(ci.arg(1)));
    uint32_t nf, nm, np;
    float *freqs = floatData(ci.arg(2), nf), *mags = floatData(ci.arg(3), nm), *phases = floatData(ci.arg(4), np);
    if (!n || !freqs) return Value::undef();
    double now = c->frame / c->sampleRate, nyquist = c->sampleRate / 2;
    std::vector<double> b, a;
    if (n->type == Biquad) {
        auto at = [&](int k) { const Param& p = n->params[k]; return std::clamp(valueAt(p, now, p.events.size()), (double)p.minValue, (double)p.maxValue); };
        double co[5];
        biquadCoefficients(n->filter, at(0) * std::pow(2.0, at(1) / 1200), at(2), at(3), c->sampleRate, co);
        b = {co[0], co[1], co[2]}, a = {1, co[3], co[4]};
    } else b = n->ff, a = n->fb;
    for (uint32_t i = 0; i < std::min({nf, nm, np}); ++i) {
        double f = freqs[i];
        if (!(f >= 0 && f <= nyquist)) {
            mags[i] = phases[i] = std::numeric_limits<float>::quiet_NaN();
            continue;
        }
        std::complex<double> z = std::polar(1.0, -kPi * f / nyquist), num = 0, den = 0, zk = 1;
        for (size_t k = 0; k < std::max(b.size(), a.size()); ++k, zk *= z) {
            if (k < b.size()) num += b[k] * zk;
            if (k < a.size()) den += a[k] * zk;
        }
        std::complex<double> h = num / den;
        mags[i] = (float)std::abs(h);
        phases[i] = (float)std::arg(h);
    }
    return Value::undef();
}
void fft(std::vector<std::complex<double>>& x) {  // (in place, radix 2)
    size_t n = x.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        std::complex<double> w = std::polar(1.0, -2 * kPi / len);
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> wk = 1;
            for (size_t k = 0; k < len / 2; ++k, wk *= w) {
                auto u = x[i + k], v = x[i + k + len / 2] * wk;
                x[i + k] = u + v, x[i + k + len / 2] = u - v;
            }
        }
    }
}
Value audioAnalyse(CallInfo& ci) {  // analyse(context, node, kind, into, fftSize, smoothing, minDb, maxDb): an analyser's data
                                    // (kind 0 float and 1 byte time domain, 2 float and 3 byte frequency: 1.8.?)
    Vm& vm = ci.vm;
    Context* c = contextOf(ci);
    if (!c) return Value::undef();
    std::lock_guard<std::mutex> lk(c->mu);
    ANode* n = nodeOf(*c, vm.toInt32(ci.arg(1)));
    int kind = vm.toInt32(ci.arg(2));
    Value into = ci.arg(3);
    size_t size = (size_t)vm.toNumber(ci.arg(4));
    if (!n || n->recent.empty() || !into.isObject() || into.asObject()->cls != Cls::TypedArray || size < 32 || size > kAnalysed) return Value::undef();
    auto* t = (JSTypedArray*)into.asObject();
    if (typedOutOfBounds(t)) return Value::undef();
    uint32_t length = typedLength(t);
    uint8_t* bytes = t->buffer->data() + t->offset;
    double minDb = vm.toNumber(ci.arg(6)), maxDb = vm.toNumber(ci.arg(7));
    auto sample = [&](size_t i) { return n->recent[(n->recentAt + kAnalysed - size + i) % kAnalysed]; };  // (the last `size`, oldest first)
    if (kind <= 1) {
        for (uint32_t i = 0; i < std::min<size_t>(length, size); ++i) {
            if (kind == 0) ((float*)bytes)[i] = sample(i);
            else bytes[i] = (uint8_t)std::clamp(std::floor(128.0 * (sample(i) + 1)), 0.0, 255.0);
        }
        return Value::undef();
    }
    if (n->smoothed.size() != size / 2) n->smoothed.assign(size / 2, 0.0), n->smoothedAt = ~0ull;
    if (n->smoothedAt != c->frame) {  // (once a quantum: Blackman window, FFT, smoothed over time)
        double tau = std::clamp(vm.toNumber(ci.arg(5)), 0.0, 1.0);
        std::vector<std::complex<double>> x(size);
        for (size_t i = 0; i < size; ++i) {
            double a = 2 * kPi * i / size, w = 0.42 - 0.5 * std::cos(a) + 0.08 * std::cos(2 * a);
            x[i] = sample(i) * w;
        }
        fft(x);
        for (size_t k = 0; k < size / 2; ++k) {
            double mag = std::abs(x[k]) / size;
            n->smoothed[k] = tau * n->smoothed[k] + (1 - tau) * (std::isfinite(mag) ? mag : 0);
        }
        n->smoothedAt = c->frame;
    }
    for (uint32_t k = 0; k < std::min<size_t>(length, size / 2); ++k) {
        double db = n->smoothed[k] > 0 ? 20 * std::log10(n->smoothed[k]) : -std::numeric_limits<double>::infinity();
        if (kind == 2) ((float*)bytes)[k] = (float)db;
        else bytes[k] = (uint8_t)std::clamp(std::floor(255 / (maxDb - minDb) * (db - minDb)), 0.0, 255.0);
    }
    return Value::undef();
}
Value audioReduction(CallInfo& ci) {  // reduction(context, node): a compressor's gain reduction, in dB
    Context* c = contextOf(ci);
    if (!c) return Value::num(0);
    std::lock_guard<std::mutex> lk(c->mu);
    ANode* n = nodeOf(*c, ci.vm.toInt32(ci.arg(1)));
    return Value::num(n ? n->reduction : 0);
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
                            {"decode", audioDecode}, {"response", audioResponse}, {"analyse", audioAnalyse}, {"reduction", audioReduction}};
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
