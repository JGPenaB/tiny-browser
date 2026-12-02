#pragma once
// Web Audio (W3C Web Audio API 1.1): the audio graphs of a page's contexts, rendered a render quantum of 128 frames at
// a time, pulled from the destination; an OfflineAudioContext's all at once when it starts rendering. Defines
// __audio for the prelude's AudioContext, OfflineAudioContext, AudioNode, AudioParam and AudioBuffer.
#include "js/js.h"

namespace tb {

void webaudio_install(js::Vm& vm, js::JSObject* global);
// Lets go of every context of this VM
void webaudio_release(js::Vm& vm);

}  // namespace tb
