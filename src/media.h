#pragma once
// Audio and video (HTML 4.8.11, media elements; Media Source Extensions) on Windows Media Foundation's media
// engine: it fetches, demultiplexes and decodes (H.264, AAC, MP3 and what else Windows has codecs for), keeps audio
// and video in step and plays the sound itself. A video's frames are copied out when they change and shown as the
// element's picture. Media Source Extensions go through Media Foundation's own MSE source.
#include <cstdint>
#include <functional>
#include <vector>

#include "js/js.h"

namespace tb {

struct Node;

// What the media elements need from the page around them
struct MediaHost {
    virtual ~MediaHost() = default;
    virtual Node* nodeOf(js::Value v) = 0;
    virtual void mediaFrame(Node* video, int w, int h, std::vector<uint8_t>&& bgra) = 0;  // premultiplied BGRA rows from the top
    virtual void wakeSoon(double ms) = 0;                    // asks for media_pump() after this long, on the page's thread
    virtual std::function<void()> threadWake() = 0;          // callable from any thread: asks for media_pump() soon
};

// Defines __media for the prelude's HTMLMediaElement, MediaSource and SourceBuffer. Without `audible` (a headless
// run) the players play to no one: muted underneath, with what scripts set and read unchanged.
void media_install(js::Vm& vm, js::JSObject* global, MediaHost& host, bool audible);
// Hands what Media Foundation reported to the prelude as events, and copies out new video frames. Call inside a
// script entry; it calls into script.
void media_pump(js::Vm& vm);
// Stops and lets go of every player of this VM
void media_release(js::Vm& vm);
// The state a media element's controls show: whether it is paused, where it is and how long it is (NaN when not
// known yet); false when it has no player
bool media_controls_state(const Node* element, bool& paused, double& time, double& duration);

}  // namespace tb
