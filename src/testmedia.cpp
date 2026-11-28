// tinybrowser.exe --make-test-video <out.mp4> [--fragmented]: writes the clip the media tests play, so no video has to
// be downloaded: two seconds at 320 by 240 and 30 frames a second, red for the first second and blue for the next,
// H.264, with a 440 Hz tone in AAC. --fragmented writes a fragmented MP4, as Media Source Extensions take.
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

namespace tb {

using Microsoft::WRL::ComPtr;

namespace {

uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
void put32(uint8_t* p, uint32_t v) {
    for (int k = 0; k < 4; ++k) p[k] = (uint8_t)(v >> (24 - 8 * k));
}
void add32(std::vector<uint8_t>& o, uint32_t v) {
    o.resize(o.size() + 4);
    put32(&o[o.size() - 4], v);
}
constexpr uint32_t box(const char (&s)[5]) { return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint32_t)s[3]; }

// Media Source Extensions take media segments that address their data from the moof and say where each track
// fragment starts (the ISO BMFF byte stream format's movie-fragment relative addressing, and tfdt, as DASH segments
// have). Media Foundation's writer gives base data offsets into the file and no tfdt, so each moof is rebuilt: tfhd
// without the base data offset and with default-base-is-moof, a tfdt after it, and trun data offsets from the moof.
bool rebuildFragments(std::vector<uint8_t>& f) {
    std::vector<uint8_t> out;
    std::vector<std::pair<uint32_t, uint64_t>> decode;  // per track: where its next fragment starts
    auto decodeOf = [&](uint32_t track) -> uint64_t& {
        for (auto& d : decode)
            if (d.first == track) return d.second;
        decode.push_back({track, 0});
        return decode.back().second;
    };
    for (size_t i = 0; i + 8 <= f.size();) {
        uint32_t size = rd32(&f[i]), type = rd32(&f[i + 4]);
        if (size < 8 || size > f.size() - i) return false;
        if (type == box("mfra")) {  // its offsets into the file would be stale
            i += size;
            continue;
        }
        if (type != box("moof")) {
            out.insert(out.end(), f.begin() + i, f.begin() + i + size);
            i += size;
            continue;
        }
        const size_t moofEnd = i + size;
        std::vector<uint8_t> body;  // the new moof's children
        std::vector<std::pair<size_t, int64_t>> offsets;  // trun data offsets in body: where the data is from the moof's end
        for (size_t c = i + 8; c + 8 <= moofEnd;) {
            uint32_t cs = rd32(&f[c]), ct = rd32(&f[c + 4]);
            if (cs < 8 || c + cs > moofEnd) return false;
            if (ct != box("traf")) {
                body.insert(body.end(), f.begin() + c, f.begin() + c + cs);
                c += cs;
                continue;
            }
            size_t trafAt = body.size();
            add32(body, 0);
            add32(body, box("traf"));
            uint32_t track = 0, defDuration = 0;
            uint64_t base = 0, duration = 0;
            for (size_t k = c + 8; k + 8 <= c + cs;) {
                uint32_t ks = rd32(&f[k]), kt = rd32(&f[k + 4]);
                const uint8_t* kb = &f[k + 8];
                if (ks < 8 || k + ks > c + cs) return false;
                if (kt == box("tfhd")) {
                    uint32_t flags = rd32(kb) & 0xFFFFFF;
                    if (!(flags & 0x1)) return false;
                    track = rd32(kb + 4);
                    base = (uint64_t)rd32(kb + 8) << 32 | rd32(kb + 12);
                    if (flags & 0x8) defDuration = rd32(kb + 16 + (flags & 0x2 ? 4 : 0));
                    add32(body, ks - 8);
                    add32(body, box("tfhd"));
                    add32(body, (flags & ~0x1u) | 0x20000);
                    add32(body, track);
                    body.insert(body.end(), kb + 16, kb + ks - 8);
                    add32(body, 20);  // tfdt, version 1
                    add32(body, box("tfdt"));
                    add32(body, 0x01000000);
                    uint64_t d = decodeOf(track);
                    add32(body, (uint32_t)(d >> 32));
                    add32(body, (uint32_t)d);
                } else if (kt == box("trun")) {
                    uint32_t flags = rd32(kb) & 0xFFFFFF, count = rd32(kb + 4);
                    if (!(flags & 0x1)) return false;
                    offsets.push_back({body.size() + 16, (int64_t)base + (int32_t)rd32(kb + 8) - (int64_t)moofEnd});
                    size_t at = 12 + (flags & 0x4 ? 4 : 0);
                    size_t per = 4 * (!!(flags & 0x100) + !!(flags & 0x200) + !!(flags & 0x400) + !!(flags & 0x800));
                    for (uint32_t s = 0; s < count; ++s) duration += flags & 0x100 ? rd32(kb + at + s * per) : defDuration;
                    body.insert(body.end(), f.begin() + k, f.begin() + k + ks);
                } else {
                    body.insert(body.end(), f.begin() + k, f.begin() + k + ks);
                }
                k += ks;
            }
            put32(&body[trafAt], (uint32_t)(body.size() - trafAt));
            decodeOf(track) += duration;
            c += cs;
        }
        uint32_t newSize = (uint32_t)body.size() + 8;
        for (auto& [at, fromEnd] : offsets) put32(&body[at], (uint32_t)(int32_t)(newSize + fromEnd));
        add32(out, newSize);
        add32(out, box("moof"));
        out.insert(out.end(), body.begin(), body.end());
        i += size;
    }
    f.swap(out);
    return true;
}

}  // namespace

int make_test_video(const std::wstring& path, bool fragmented) {
    const UINT32 w = 320, h = 240, fps = 30, frames = 60, rate = 44100;
    if (FAILED(MFStartup(MF_VERSION))) return 2;
    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 2);
    attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, fragmented ? MFTranscodeContainerType_FMPEG4 : MFTranscodeContainerType_MPEG4);
    ComPtr<IMFSinkWriter> writer;
    if (FAILED(MFCreateSinkWriterFromURL(path.c_str(), nullptr, attrs.Get(), &writer))) return 3;
    // video: H.264 out of RGB32 frames
    ComPtr<IMFMediaType> vout, vin, aout, ain;
    MFCreateMediaType(&vout);
    vout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    vout->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    vout->SetUINT32(MF_MT_AVG_BITRATE, 400000);
    vout->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(vout.Get(), MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(vout.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(vout.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    DWORD vs = 0, as = 0;
    if (FAILED(writer->AddStream(vout.Get(), &vs))) return 4;
    MFCreateMediaType(&vin);
    vin->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    vin->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    vin->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(vin.Get(), MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(vin.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(vin.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(writer->SetInputMediaType(vs, vin.Get(), nullptr))) return 5;
    // audio: AAC out of 16-bit stereo PCM
    MFCreateMediaType(&aout);
    aout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    aout->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    aout->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    aout->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    aout->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    aout->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
    if (FAILED(writer->AddStream(aout.Get(), &as))) return 6;
    MFCreateMediaType(&ain);
    ain->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    ain->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    ain->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    ain->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    ain->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    ain->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    ain->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * 4);
    if (FAILED(writer->SetInputMediaType(as, ain.Get(), nullptr))) return 7;
    if (FAILED(writer->BeginWriting())) return 8;
    const LONGLONG frameTime = 10000000LL / fps;
    UINT32 samplesPerFrame = rate / fps;
    for (UINT32 f = 0; f < frames; ++f) {
        ComPtr<IMFMediaBuffer> buf;
        MFCreateMemoryBuffer(w * h * 4, &buf);
        BYTE* p = nullptr;
        buf->Lock(&p, nullptr, nullptr);
        DWORD color = f < fps ? 0x00FF0000 : 0x000000FF;  // red, then blue (BGRA as a DWORD: 0x00RRGGBB)
        for (UINT32 i = 0; i < w * h; ++i) ((DWORD*)p)[i] = color;
        buf->Unlock();
        buf->SetCurrentLength(w * h * 4);
        ComPtr<IMFSample> sample;
        MFCreateSample(&sample);
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime(f * frameTime);
        sample->SetSampleDuration(frameTime);
        if (FAILED(writer->WriteSample(vs, sample.Get()))) return 9;
        ComPtr<IMFMediaBuffer> abuf;
        MFCreateMemoryBuffer(samplesPerFrame * 4, &abuf);
        abuf->Lock(&p, nullptr, nullptr);
        for (UINT32 i = 0; i < samplesPerFrame; ++i) {
            double t = (double)(f * samplesPerFrame + i) / rate;
            short v = (short)(3000 * std::sin(2 * 3.14159265358979 * 440 * t));
            ((short*)p)[2 * i] = ((short*)p)[2 * i + 1] = v;
        }
        abuf->Unlock();
        abuf->SetCurrentLength(samplesPerFrame * 4);
        ComPtr<IMFSample> asample;
        MFCreateSample(&asample);
        asample->AddBuffer(abuf.Get());
        asample->SetSampleTime(f * frameTime);
        asample->SetSampleDuration(frameTime);
        if (FAILED(writer->WriteSample(as, asample.Get()))) return 10;
    }
    if (FAILED(writer->Finalize())) return 11;
    writer.Reset();
    MFShutdown();
    if (!fragmented) return 0;
    FILE* fp = _wfopen(path.c_str(), L"rb");
    if (!fp) return 12;
    std::vector<uint8_t> file;
    uint8_t chunk[65536];
    for (size_t n; (n = fread(chunk, 1, sizeof chunk, fp)) > 0;) file.insert(file.end(), chunk, chunk + n);
    fclose(fp);
    if (!rebuildFragments(file)) return 13;
    fp = _wfopen(path.c_str(), L"wb");
    if (!fp) return 14;
    bool ok = fwrite(file.data(), 1, file.size(), fp) == file.size();
    fclose(fp);
    return ok ? 0 : 15;
}

}  // namespace tb
