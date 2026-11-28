#pragma once
// Media Source Extensions (W3C MSE): the byte streams a MediaSource's SourceBuffers take, parsed and buffered as the
// spec's track buffers, and handed to Media Foundation's media engine as a media source of our own. The page's side
// (the prelude) keeps readyState, updating and the events; this keeps what the bytes hold.
//
// Byte streams are fragmented MP4 (the ISO BMFF byte stream format) with H.264 video and AAC audio: an initialization
// segment (moov) gives the tracks, then media segments (moof and mdat) give coded frames, which go through the spec's
// coded frame processing (timestampOffset, the append window, overlaps replacing what was buffered).
#include <windows.h>
#include <mfidl.h>

#include <memory>
#include <string>
#include <vector>

namespace tb {

struct MseSource {
    virtual ~MseSource() = default;
    virtual void setDuration(double seconds) = 0;  // for the presentation it plays as (NaN or +Infinity: none)
    virtual void setEnded(bool ended) = 0;  // endOfStream() was called: streams end where their buffered data does
    // A SourceBuffer, with the id given: 0, or -1 for a type it cannot take, -2 when no more can be added (the source
    // has been handed to a player)
    virtual int addBuffer(int sb, const std::string& type) = 0;
    virtual void removeBuffer(int sb) = 0;
    struct AppendResult {
        bool error = false;  // not a valid byte stream: the append error algorithm
        double initDuration = -1;  // an initialization segment came: its duration, +Infinity when it has none
        double groupEnd = -1;  // coded frames came: the group end timestamp
    };
    virtual AppendResult append(int sb, const uint8_t* data, size_t n) = 0;
    virtual void remove(int sb, double start, double end) = 0;  // the coded frame removal algorithm
    virtual void resetParser(int sb) = 0;  // abort(), changeType() and errors: a partial segment is dropped
    virtual std::vector<double> buffered(int sb) = 0;  // [start, end, start, end...]
    virtual double highestPresentationTime(int sb) = 0;  // NaN with nothing buffered
    virtual double timestampOffset(int sb) = 0;
    // These two fail (false) while a media segment is partly parsed (MSE: PARSING_MEDIA_SEGMENT)
    virtual bool setTimestampOffset(int sb, double seconds) = 0;
    virtual bool setSequenceMode(int sb, bool sequence) = 0;
    virtual void setAppendWindow(int sb, double start, double end) = 0;
    // The media engine asks for the source, on one of its threads: the callback gets it once every SourceBuffer has
    // its initialization segment
    virtual HRESULT attach(IMFAsyncCallback* callback, IUnknown* state) = 0;
    virtual void detach() = 0;  // the media element let go of it: its SourceBuffers go too
};

std::shared_ptr<MseSource> mse_create();
bool mse_type_supported(const std::string& type);  // MediaSource.isTypeSupported

}  // namespace tb
