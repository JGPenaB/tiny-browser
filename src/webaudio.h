#pragma once
// Web Audio (W3C Web Audio API 1.1): the audio graphs of a page's contexts, rendered a render quantum of 128 frames at
// a time, pulled from the destination; an OfflineAudioContext's all at once when it starts rendering. Defines
// __audio for the prelude's AudioContext, OfflineAudioContext, AudioNode, AudioParam and AudioBuffer.
#include <functional>

#include "js/js.h"

namespace tb {

// wake: callable from any thread, asks for webaudio_pump() on the page's thread; audible: whether an AudioContext plays
// to the speakers (else, as for a test run, it is rendered in real time to nothing)
void webaudio_install(js::Vm& vm, js::JSObject* global, std::function<void()> wake, bool audible);
// Hands what the contexts' rendering reported (sources that ended) to the prelude. Call inside a script entry.
void webaudio_pump(js::Vm& vm);
// Lets go of every context of this VM's current realm
void webaudio_release(js::Vm& vm);

}  // namespace tb
