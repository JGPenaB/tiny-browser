// Media elements and Media Source Extensions on Media Foundation's media engine (see media.h). Media Foundation
// calls back on its own threads; what it reports is queued and handed to the page's thread by media_pump().
#include "media.h"

#include <windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfmediaengine.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <map>
#include <unordered_map>

#include "dom.h"
#include "js/builtins.h"
#include "mse.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "d3d11.lib")

namespace tb {

using namespace js;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;

namespace {

// What Media Foundation's threads report, waiting for the page's thread: (kind 0 a player; its id; the event's type)
struct Reported {
    int kind, id;
    std::string type;
};
struct Shared {
    std::mutex mu;
    std::vector<Reported> queue;
    std::function<void()> wake;
    void post(int kind, int id, std::string type) {
        {
            std::lock_guard<std::mutex> lk(mu);
            queue.push_back({kind, id, std::move(type)});
        }
        if (wake) wake();
    }
};

class EngineNotify : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFMediaEngineNotify> {
public:
    std::shared_ptr<Shared> shared;
    int id = 0;
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        static const char* const names[] = {nullptr, "loadstart", "progress", "suspend", "abort", "error", "emptied", "stalled", "play", "pause",
                                            "loadedmetadata", "loadeddata", "waiting", "playing", "canplay", "canplaythrough", "seeking",
                                            "seeked", "timeupdate", "ended", "ratechange", "durationchange", "volumechange"};
        if (event < sizeof(names) / sizeof(*names) && names[event]) shared->post(0, id, names[event]);
        else if (event == MF_MEDIA_ENGINE_EVENT_FORMATCHANGE) shared->post(0, id, "resize");
        return S_OK;
    }
};
// "tbmse:<id>" URLs: the media engine asks this for the MediaSource they name
class Extension : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFMediaEngineExtension> {
public:
    std::unordered_map<int, std::shared_ptr<MseSource>>* sources = nullptr;
    std::mutex* mu = nullptr;
    STDMETHODIMP CanPlayType(BOOL, BSTR, MF_MEDIA_ENGINE_CANPLAY* answer) override {
        *answer = MF_MEDIA_ENGINE_CANPLAY_NOT_SUPPORTED;
        return S_OK;
    }
    STDMETHODIMP BeginCreateObject(BSTR url, IMFByteStream*, MF_OBJECT_TYPE type, IUnknown** cancel, IMFAsyncCallback* callback, IUnknown* state) override {
        if (cancel) *cancel = nullptr;
        std::wstring u = url ? url : L"";
        if (type != MF_OBJECT_MEDIASOURCE || u.rfind(L"tbmse:", 0) != 0) return MF_E_UNSUPPORTED_SCHEME;
        std::shared_ptr<MseSource> source;
        {
            std::lock_guard<std::mutex> lk(*mu);
            auto it = sources->find(_wtoi(u.c_str() + 6));
            if (it == sources->end()) return MF_E_UNSUPPORTED_SCHEME;
            source = it->second;
        }
        return source->attach(callback, state);  // the callback has the source once its SourceBuffers are ready
    }
    STDMETHODIMP CancelObjectCreation(IUnknown*) override { return S_OK; }
    STDMETHODIMP EndCreateObject(IMFAsyncResult* result, IUnknown** object) override {
        *object = nullptr;
        HRESULT hr = result->GetStatus();
        if (FAILED(hr)) return hr;
        return result->GetObject(object);
    }
};

struct Player {
    Node* element = nullptr;
    bool video = false;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<IMFMediaEngineEx> ex;
    ComPtr<EngineNotify> notify;
    ComPtr<ID3D11Texture2D> frame, staging;
    UINT fw = 0, fh = 0;
    bool muted = false;  // the element's muted state, when the engine is kept silent (VmMedia::audible)
};
struct VmMedia {
    MediaHost* host = nullptr;
    bool audible = true;  // (a headless run's players make no sound)
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    std::unordered_map<int, Player> players;
    std::mutex sourcesMu;  // the Extension reads the sources on a Media Foundation thread
    std::unordered_map<int, std::shared_ptr<MseSource>> sources;
    std::unordered_map<int, int> buffers;  // SourceBuffer id: its MediaSource's
    ComPtr<Extension> extension;
    Value hooks = Value::undef();
    int next = 0;
};
std::map<std::pair<Vm*, uint16_t>, VmMedia>& registry() {
    static std::map<std::pair<Vm*, uint16_t>, VmMedia> r;
    return r;
}
VmMedia& vmm(Vm& vm) { return registry()[{&vm, vm.currentRealm}]; }

// Media Foundation, and one Direct3D device that decodes video and holds the frames copied out
struct Platform {
    bool ok = false;
    ComPtr<IMFMediaEngineClassFactory> factory;
    ComPtr<IMFMediaEngineClassFactoryEx> factoryEx;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IMFDXGIDeviceManager> manager;
};
Platform& platform() {
    static Platform p = [] {
        Platform q;
        if (FAILED(MFStartup(MF_VERSION))) return q;
        if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&q.factory)))) return q;
        q.factory.As(&q.factoryEx);
        D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
            if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &q.device, nullptr, &q.context))) break;
        if (q.device) {
            ComPtr<ID3D10Multithread> mt;  // Media Foundation's threads use the device too
            if (SUCCEEDED(q.device.As(&mt))) mt->SetMultithreadProtected(TRUE);
            UINT token = 0;
            if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &q.manager))) q.manager->ResetDevice(q.device.Get(), token);
        }
        q.ok = true;
        return q;
    }();
    return p;
}

std::wstring wide(Vm& vm, Value v) {
    const std::u16string& s = vm.toStr16(v);
    return std::wstring(s.begin(), s.end());
}
Player* playerOf(CallInfo& ci, int i = 0) {
    auto& ps = vmm(ci.vm).players;
    auto it = ps.find(ci.vm.toInt32(ci.arg(i)));
    return it == ps.end() || !it->second.engine ? nullptr : &it->second;
}
Value ranges(Vm& vm, IMFMediaTimeRange* r) {  // [start, end, start, end...]
    JSArray* a = vm.newArray();
    if (!r) return Value::cell(a);
    for (DWORD i = 0; i < r->GetLength(); ++i) {
        double s = 0, e = 0;
        r->GetStart(i, &s);
        r->GetEnd(i, &e);
        a->elems.push_back(Value::num(s));
        a->elems.push_back(Value::num(e));
    }
    return Value::cell(a);
}

// ---------------------------------------------------------------- players
JSFN(mediaCreate) {  // create(element, isVideo) -> id, or -1 without Media Foundation
    Vm& vm = ci.vm;
    VmMedia& m = vmm(vm);
    Platform& p = platform();
    Node* el = m.host ? m.host->nodeOf(ci.arg(0)) : nullptr;
    if (!p.ok || !el) return Value::i32(-1);
    bool video = vm.toBool(ci.arg(1));
    int id = ++m.next;
    Player& pl = m.players[id];
    pl.element = el;
    pl.video = video;
    pl.notify = Microsoft::WRL::Make<EngineNotify>();
    pl.notify->shared = m.shared;
    pl.notify->id = id;
    if (!m.extension) {
        m.extension = Microsoft::WRL::Make<Extension>();
        m.extension->sources = &m.sources;
        m.extension->mu = &m.sourcesMu;
    }
    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 4);
    attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, pl.notify.Get());
    attrs->SetUnknown(MF_MEDIA_ENGINE_EXTENSION, m.extension.Get());
    if (video && p.manager) attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, p.manager.Get());
    attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    if (FAILED(p.factory->CreateInstance(video ? 0 : MF_MEDIA_ENGINE_AUDIOONLY, attrs.Get(), &pl.engine))) {
        m.players.erase(id);
        return Value::i32(-1);
    }
    pl.engine.As(&pl.ex);
    if (!m.audible) pl.engine->SetMuted(TRUE);
    return Value::i32(id);
}
JSFN(mediaLoad) {  // load(id, url): an http(s), file or data URL, or "tbmse:<id>" for a MediaSource
    if (Player* p = playerOf(ci)) {
        std::wstring url = wide(ci.vm, ci.arg(1));
        BSTR b = SysAllocString(url.c_str());
        p->engine->SetSource(b);
        SysFreeString(b);
        p->engine->Load();
    }
    return Value::undef();
}
JSFN(mediaPlay) {
    if (Player* p = playerOf(ci)) p->engine->Play();
    return Value::undef();
}
JSFN(mediaPause) {
    if (Player* p = playerOf(ci)) p->engine->Pause();
    return Value::undef();
}
JSFN(mediaSeek) {
    if (Player* p = playerOf(ci)) p->engine->SetCurrentTime(ci.vm.toNumber(ci.arg(1)));
    return Value::undef();
}
// state(id): [currentTime, duration, paused, ended, readyState, networkState, seeking, volume, muted, playbackRate,
// videoWidth, videoHeight, error code]
JSFN(mediaState) {
    Vm& vm = ci.vm;
    JSArray* a = vm.newArray();
    Player* p = playerOf(ci);
    if (!p) return Value::null();
    IMFMediaEngine* e = p->engine.Get();
    DWORD w = 0, h = 0;
    if (p->video) e->GetNativeVideoSize(&w, &h);
    ComPtr<IMFMediaError> err;
    e->GetError(&err);
    double d = e->GetDuration();
    for (Value v : {Value::num(e->GetCurrentTime()), Value::num(std::isnan(d) ? NAN : d), Value::boolean(e->IsPaused() != FALSE),
                    Value::boolean(e->IsEnded() != FALSE), Value::i32(e->GetReadyState()), Value::i32(e->GetNetworkState()),
                    Value::boolean(e->IsSeeking() != FALSE), Value::num(e->GetVolume()), Value::boolean(vmm(vm).audible ? e->GetMuted() != FALSE : p->muted),
                    Value::num(e->GetPlaybackRate()), Value::i32((int)w), Value::i32((int)h), Value::i32(err ? err->GetErrorCode() : 0)})
        a->elems.push_back(v);
    return Value::cell(a);
}
JSFN(mediaSet) {  // set(id, what, value): volume, muted, playbackRate, loop, autoplay
    Player* p = playerOf(ci);
    if (!p) return Value::undef();
    Vm& vm = ci.vm;
    std::string what = utf16to8(vm.toStr16(ci.arg(1)));
    Value v = ci.arg(2);
    if (what == "volume") p->engine->SetVolume(std::clamp(vm.toNumber(v), 0.0, 1.0));
    else if (what == "muted") {
        if (vmm(vm).audible) p->engine->SetMuted(vm.toBool(v));
        else p->muted = vm.toBool(v);
    }
    else if (what == "playbackRate") p->engine->SetPlaybackRate(vm.toNumber(v));
    else if (what == "loop") p->engine->SetLoop(vm.toBool(v));
    return Value::undef();
}
JSFN(mediaBuffered) {
    Player* p = playerOf(ci);
    ComPtr<IMFMediaTimeRange> r;
    if (p) p->engine->GetBuffered(&r);
    return ranges(ci.vm, r.Get());
}
JSFN(mediaCanPlay) {  // canPlay(type): 0 no, 1 maybe, 2 probably (HTML canPlayType)
    Platform& p = platform();
    if (!p.ok) return Value::i32(0);
    VmMedia& m = vmm(ci.vm);
    // any player can answer; one made for the question if there is none
    ComPtr<IMFMediaEngine> e;
    for (auto& [id, pl] : m.players)
        if (pl.engine) { e = pl.engine; break; }
    if (!e) {
        static ComPtr<IMFMediaEngine> asker;
        if (!asker) {
            ComPtr<EngineNotify> n = Microsoft::WRL::Make<EngineNotify>();
            n->shared = std::make_shared<Shared>();
            ComPtr<IMFAttributes> attrs;
            MFCreateAttributes(&attrs, 2);
            attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, n.Get());
            attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
            p.factory->CreateInstance(0, attrs.Get(), &asker);
        }
        e = asker;
    }
    if (!e) return Value::i32(0);
    std::wstring type = wide(ci.vm, ci.arg(0));
    BSTR b = SysAllocString(type.c_str());
    MF_MEDIA_ENGINE_CANPLAY answer = MF_MEDIA_ENGINE_CANPLAY_NOT_SUPPORTED;
    e->CanPlayType(b, &answer);
    SysFreeString(b);
    return Value::i32((int)answer);
}
JSFN(mediaDestroy) {
    VmMedia& m = vmm(ci.vm);
    auto it = m.players.find(ci.vm.toInt32(ci.arg(0)));
    if (it != m.players.end()) {
        if (it->second.engine) it->second.engine->Shutdown();
        m.players.erase(it);
    }
    return Value::undef();
}

// ---------------------------------------------------------------- Media Source Extensions (mse.cpp)
JSFN(mseCreate) {  // -> id, or -1 without Media Foundation
    VmMedia& m = vmm(ci.vm);
    if (!platform().ok) return Value::i32(-1);
    int id = ++m.next;
    std::lock_guard<std::mutex> lk(m.sourcesMu);
    m.sources[id] = mse_create();
    return Value::i32(id);
}
MseSource* mseOf(CallInfo& ci) {
    VmMedia& m = vmm(ci.vm);
    auto it = m.sources.find(ci.vm.toInt32(ci.arg(0)));
    return it == m.sources.end() ? nullptr : it->second.get();
}
JSFN(mseIsTypeSupported) { return Value::boolean(platform().ok && mse_type_supported(utf16to8(ci.vm.toStr16(ci.arg(0))))); }
JSFN(mseAddSourceBuffer) {  // (mse, type) -> id, or -1 for a type not supported, -2 when no more can be added
    VmMedia& m = vmm(ci.vm);
    MseSource* s = mseOf(ci);
    if (!s) return Value::i32(-2);
    int id = ++m.next;
    int r = s->addBuffer(id, utf16to8(ci.vm.toStr16(ci.arg(1))));
    if (r < 0) return Value::i32(r);
    m.buffers[id] = ci.vm.toInt32(ci.arg(0));
    return Value::i32(id);
}
JSFN(mseEndOfStream) {  // (mse, ended)
    if (MseSource* s = mseOf(ci)) s->setEnded(ci.vm.toBool(ci.arg(1)));
    return Value::undef();
}
JSFN(mseDuration) {  // (mse, duration)
    if (MseSource* s = mseOf(ci)) s->setDuration(ci.vm.toNumber(ci.arg(1)));
    return Value::undef();
}
JSFN(mseDetach) {
    VmMedia& m = vmm(ci.vm);
    MseSource* s = mseOf(ci);
    if (!s) return Value::undef();
    s->detach();
    int mse = ci.vm.toInt32(ci.arg(0));
    for (auto it = m.buffers.begin(); it != m.buffers.end();) it = it->second == mse ? m.buffers.erase(it) : std::next(it);
    return Value::undef();
}
// A SourceBuffer's MediaSource, and the SourceBuffer's id
MseSource* bufferOf(CallInfo& ci, int& sb) {
    VmMedia& m = vmm(ci.vm);
    sb = ci.vm.toInt32(ci.arg(0));
    auto it = m.buffers.find(sb);
    if (it == m.buffers.end()) return nullptr;
    auto s = m.sources.find(it->second);
    return s == m.sources.end() ? nullptr : s->second.get();
}
JSFN(sbAppend) {  // (sb, bytes) -> [error, initialization segment's duration or -1, group end or -1]
    Vm& vm = ci.vm;
    int sb = 0;
    MseSource* s = bufferOf(ci, sb);
    Value v = ci.arg(1);
    MseSource::AppendResult r;
    r.error = true;
    if (s && v.isObject() && v.asObject()->cls == Cls::TypedArray) {
        JSTypedArray* t = (JSTypedArray*)v.asObject();
        if (!typedOutOfBounds(t)) r = s->append(sb, t->buffer->data() + t->offset, (size_t)typedLength(t) * kTaSize[(int)t->type]);
    }
    JSArray* a = vm.newArray();
    for (Value x : {Value::i32(r.error ? 1 : 0), Value::num(r.initDuration), Value::num(r.groupEnd)}) a->elems.push_back(x);
    return Value::cell(a);
}
JSFN(sbRemove) {  // (sb, start, end)
    int sb = 0;
    if (MseSource* s = bufferOf(ci, sb)) s->remove(sb, ci.vm.toNumber(ci.arg(1)), ci.vm.toNumber(ci.arg(2)));
    return Value::undef();
}
JSFN(sbAbort) {  // (sb): the parser drops what it has of a segment
    int sb = 0;
    if (MseSource* s = bufferOf(ci, sb)) s->resetParser(sb);
    return Value::undef();
}
JSFN(sbBuffered) {
    Vm& vm = ci.vm;
    int sb = 0;
    MseSource* s = bufferOf(ci, sb);
    JSArray* a = vm.newArray();
    if (s)
        for (double x : s->buffered(sb)) a->elems.push_back(Value::num(x));
    return Value::cell(a);
}
JSFN(sbHighest) {  // (sb) -> the highest presentation timestamp buffered, or NaN
    int sb = 0;
    MseSource* s = bufferOf(ci, sb);
    return Value::num(s ? s->highestPresentationTime(sb) : NAN);
}
JSFN(sbTimestampOffset) {  // (sb[, offset]): the offset; or, setting it, false while a media segment is parsed
    int sb = 0;
    MseSource* s = bufferOf(ci, sb);
    if (ci.argc > 1) return Value::boolean(s && s->setTimestampOffset(sb, ci.vm.toNumber(ci.arg(1))));
    return Value::num(s ? s->timestampOffset(sb) : 0);
}
JSFN(sbMode) {  // (sb, sequence) -> false while a media segment is parsed
    int sb = 0;
    MseSource* s = bufferOf(ci, sb);
    return Value::boolean(s && s->setSequenceMode(sb, ci.vm.toBool(ci.arg(1))));
}
JSFN(sbAppendWindow) {  // (sb, start, end)
    int sb = 0;
    if (MseSource* s = bufferOf(ci, sb)) s->setAppendWindow(sb, ci.vm.toNumber(ci.arg(1)), ci.vm.toNumber(ci.arg(2)));
    return Value::undef();
}
JSFN(sbRemoveFrom) {  // (sb): its MediaSource lets go of it
    int sb = 0;
    if (MseSource* s = bufferOf(ci, sb)) s->removeBuffer(sb);
    vmm(ci.vm).buffers.erase(sb);
    return Value::undef();
}
JSFN(mediaHooks) {
    vmm(ci.vm).hooks = ci.arg(0);
    return Value::undef();
}

// A video's current frame, when it has a new one, copied out for the page (MF frame-server mode)
void grabFrame(VmMedia& m, Player& p) {
    Platform& pf = platform();
    if (!p.video || !pf.device) return;
    LONGLONG pts = 0;
    if (p.engine->OnVideoStreamTick(&pts) != S_OK) return;
    DWORD w = 0, h = 0;
    if (FAILED(p.engine->GetNativeVideoSize(&w, &h)) || !w || !h || w > 8192 || h > 8192) return;
    if (!p.frame || p.fw != w || p.fh != h) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        p.frame.Reset();
        p.staging.Reset();
        if (FAILED(pf.device->CreateTexture2D(&d, nullptr, &p.frame))) return;
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(pf.device->CreateTexture2D(&d, nullptr, &p.staging))) return;
        p.fw = w;
        p.fh = h;
    }
    MFVideoNormalizedRect src{0, 0, 1, 1};
    RECT dst{0, 0, (LONG)w, (LONG)h};
    MFARGB border{0, 0, 0, 255};
    if (FAILED(p.engine->TransferVideoFrame(p.frame.Get(), &src, &dst, &border))) return;
    pf.context->CopyResource(p.staging.Get(), p.frame.Get());
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(pf.context->Map(p.staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return;
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (DWORD y = 0; y < h; ++y) memcpy(px.data() + (size_t)y * w * 4, (const uint8_t*)map.pData + (size_t)y * map.RowPitch, (size_t)w * 4);
    pf.context->Unmap(p.staging.Get(), 0);
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;  // video is opaque
    m.host->mediaFrame(p.element, (int)w, (int)h, std::move(px));
}

}  // namespace

void media_install(Vm& vm, JSObject* G, MediaHost& host, bool audible) {
    VmMedia& m = vmm(vm);
    m.host = &host;
    m.audible = audible;
    m.shared->wake = host.threadWake();
    vm.rootTracers.push_back([&vm, realm = vm.currentRealm](Gc& g) {
        auto it = registry().find({&vm, realm});
        if (it != registry().end()) g.mark(it->second.hooks);
    });
    JSObject* o = vm.newObject();
    struct F {
        const char* name;
        NativeFn fn;
    };
    static const F fns[] = {{"create", mediaCreate}, {"load", mediaLoad}, {"play", mediaPlay}, {"pause", mediaPause}, {"seek", mediaSeek},
                            {"state", mediaState}, {"set", mediaSet}, {"buffered", mediaBuffered}, {"canPlay", mediaCanPlay},
                            {"destroy", mediaDestroy}, {"mseCreate", mseCreate}, {"mseIsTypeSupported", mseIsTypeSupported},
                            {"mseAddSourceBuffer", mseAddSourceBuffer}, {"mseEndOfStream", mseEndOfStream}, {"mseDuration", mseDuration},
                            {"mseDetach", mseDetach}, {"sbAppend", sbAppend}, {"sbRemove", sbRemove}, {"sbAbort", sbAbort},
                            {"sbBuffered", sbBuffered}, {"sbHighest", sbHighest}, {"sbTimestampOffset", sbTimestampOffset}, {"sbMode", sbMode},
                            {"sbAppendWindow", sbAppendWindow}, {"sbRemoveFrom", sbRemoveFrom}, {"hooks", mediaHooks}};
    for (const F& f : fns) vm.defFn(o, f.name, f.fn, 2);
    vm.def(G, "__media", Value::cell(o), PF_W | PF_C);
}

void media_pump(Vm& vm) {
    auto it = registry().find({&vm, vm.currentRealm});
    if (it == registry().end()) return;
    VmMedia& m = it->second;
    std::vector<Reported> events;
    {
        std::lock_guard<std::mutex> lk(m.shared->mu);
        events.swap(m.shared->queue);
    }
    for (Reported& r : events) {
        if (!vm.isCallable(m.hooks)) break;
        Value args[] = {Value::i32(r.kind), Value::i32(r.id), vm.strv(std::string_view(r.type))};
        try {
            vm.call(m.hooks, Value::undef(), args, 3);
        } catch (JSThrow&) {
            vm.pending = Value::undef();  // the prelude's hook reports its own errors
        }
    }
    bool playing = false;
    for (auto& [id, p] : m.players) {
        if (!p.engine) continue;
        if (p.video) grabFrame(m, p);
        if (!p.engine->IsPaused() && !p.engine->IsEnded()) playing = true;
    }
    if (playing) m.host->wakeSoon(15);  // the next frame
}

bool media_controls_state(const Node* element, bool& paused, double& time, double& duration) {
    for (auto& [key, m] : registry())
        for (auto& [id, p] : m.players)
            if (p.element == element && p.engine) {
                paused = p.engine->IsPaused() || p.engine->IsEnded();
                time = p.engine->GetCurrentTime();
                duration = p.engine->GetDuration();
                return true;
            }
    return false;
}

void media_release(Vm& vm) {
    auto it = registry().find({&vm, vm.currentRealm});
    if (it == registry().end()) return;
    for (auto& [id, p] : it->second.players)
        if (p.engine) p.engine->Shutdown();
    it->second.shared->wake = nullptr;
    registry().erase(it);
}

}  // namespace tb
