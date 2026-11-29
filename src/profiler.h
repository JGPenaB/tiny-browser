#pragma once
// A sampling profiler of the browser's own code (TB_NATIVE_PROFILE, a debugging aid). See profiler.cpp.
#include <string>

namespace tb {

void profiler_start();      // starts sampling the calling thread, when TB_NATIVE_PROFILE is set
std::string profiler_take();  // what the samples since the last take show, most samples first; empty when off
void profiler_reset();        // forgets the samples so far
void crash_report_install();  // TB_CRASH_FILE: a crash writes its call stack there

}  // namespace tb
