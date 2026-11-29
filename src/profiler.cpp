// A sampling profiler of the browser's own code, a debugging aid turned on by TB_NATIVE_PROFILE: a thread stops the
// thread that runs page scripts about once a millisecond, notes its call stack (unwound with the exe's own unwind
// tables) and lets it go on. Nothing is allocated while the thread is stopped, as it may hold the heap's lock.
// Names come from the program database next to the exe.
#include "profiler.h"

#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")

namespace tb {

std::string takeSamples();

namespace {

constexpr int kDepth = 48, kSamples = 1 << 16;
struct Sample {
    int n = 0;
    DWORD64 pc[kDepth];
};
Sample* g_ring = nullptr;
std::atomic<int> g_count{0};  // samples written since the last take
std::atomic<bool> g_paused{false};

void sampler(DWORD target) {
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, target);
    if (!t) return;
    timeBeginPeriod(1);
    // TB_NATIVE_PROFILE_STALL_MS: a task still running after this long (one sample a millisecond) has its profile
    // appended to TB_NATIVE_PROFILE_STALL_FILE (or stderr), for a task that never ends
    static const int stall = getenv("TB_NATIVE_PROFILE_STALL_MS") ? atoi(getenv("TB_NATIVE_PROFILE_STALL_MS")) : 0;
    for (;;) {
        Sleep(1);
        if (g_paused.load()) continue;
        int at = g_count.load();
        if (stall > 0 && at >= stall) {
            std::string report = takeSamples();
            const char* path = getenv("TB_NATIVE_PROFILE_STALL_FILE");  // stderr goes nowhere in a windowed program
            if (FILE* f = path ? fopen(path, "a") : stderr) {
                fprintf(f, "stalled task, native profile: %s\n", report.c_str());
                if (f == stderr) fflush(f);
                else fclose(f);
            }
            continue;
        }
        if (at >= kSamples) continue;
        if (SuspendThread(t) == (DWORD)-1) continue;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        Sample& s = g_ring[at];
        s.n = 0;
        if (GetThreadContext(t, &ctx)) {
            for (int i = 0; i < kDepth && ctx.Rip; ++i) {
                s.pc[s.n++] = ctx.Rip;
                DWORD64 base = 0;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
                if (fn) {
                    void* handler = nullptr;
                    DWORD64 frame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler, &frame, nullptr);
                } else {  // a leaf function: the return address is on top of the stack
                    if (!ctx.Rsp) break;
                    ctx.Rip = *(DWORD64*)ctx.Rsp;
                    ctx.Rsp += 8;
                }
            }
        }
        ResumeThread(t);
        g_count.store(at + 1);
    }
}

std::string nameOf(DWORD64 pc, std::unordered_map<DWORD64, std::string>& cache) {
    auto it = cache.find(pc);
    if (it != cache.end()) return it->second;
    char buf[sizeof(SYMBOL_INFO) + 512] = {};
    SYMBOL_INFO* sym = (SYMBOL_INFO*)buf;
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 511;
    DWORD64 disp = 0;
    std::string name = SymFromAddr(GetCurrentProcess(), pc, &disp, sym) ? std::string(sym->Name) : "?";
    cache[pc] = name;
    return name;
}

}  // namespace

void profiler_start() {
    static bool started = false;
    if (started || !getenv("TB_NATIVE_PROFILE")) return;
    started = true;
    g_ring = new Sample[kSamples];
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    DWORD me = GetCurrentThreadId();
    std::thread(sampler, me).detach();
}

// with TB_NATIVE_PROFILE_STALL_MS the samples run on across tasks, so a loop of short tasks shows up as well
void profiler_reset() {
    if (!getenv("TB_NATIVE_PROFILE_STALL_MS")) g_count.store(0);
}

std::string profiler_take() { return takeSamples(); }

std::string takeSamples() {
    if (!g_ring) return {};
    g_paused.store(true);
    Sleep(3);  // a sample under way finishes
    int n = g_count.load();
    std::unordered_map<DWORD64, std::string> cache;
    std::unordered_map<std::string, int> self, total;
    for (int i = 0; i < n; ++i) {
        Sample& s = g_ring[i];
        if (!s.n) continue;
        ++self[nameOf(s.pc[0], cache)];
        std::unordered_set<std::string> seen;
        for (int k = 0; k < s.n; ++k) {
            std::string f = nameOf(s.pc[k], cache);
            if (seen.insert(f).second) ++total[f];
        }
    }
    g_count.store(0);
    g_paused.store(false);
    auto top = [](std::unordered_map<std::string, int>& m, size_t count) {
        std::vector<std::pair<std::string, int>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
        std::string out;
        for (size_t i = 0; i < v.size() && i < count; ++i) out += "\n  " + std::to_string(v[i].second) + "  " + v[i].first;
        return out;
    };
    return std::to_string(n) + " samples; own time:" + top(self, 30) + "\nwith what they call:" + top(total, 40);
}

// TB_CRASH_FILE (a debugging aid): a crash writes the faulting thread's call stack, with source lines, to that file
namespace {
LONG WINAPI writeCrash(EXCEPTION_POINTERS* ep) {
    const char* path = getenv("TB_CRASH_FILE");
    FILE* f = path ? fopen(path, "w") : nullptr;
    if (!f) return EXCEPTION_CONTINUE_SEARCH;
    fprintf(f, "exception %08lx at %p\n", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    CONTEXT ctx = *ep->ContextRecord;
    for (int i = 0; i < 64 && ctx.Rip; ++i) {
        char buf[sizeof(SYMBOL_INFO) + 512] = {};
        SYMBOL_INFO* sym = (SYMBOL_INFO*)buf;
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 511;
        DWORD64 disp = 0;
        IMAGEHLP_LINE64 line = {sizeof(line)};
        DWORD ldisp = 0;
        bool named = SymFromAddr(GetCurrentProcess(), ctx.Rip, &disp, sym);
        bool lined = SymGetLineFromAddr64(GetCurrentProcess(), ctx.Rip, &ldisp, &line);
        fprintf(f, "%s %s:%lu\n", named ? sym->Name : "?", lined ? line.FileName : "", lined ? line.LineNumber : 0);
        DWORD64 base = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
        if (!fn) break;
        void* handler = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler, &frame, nullptr);
    }
    fclose(f);
    return EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace
void crash_report_install() {
    if (getenv("TB_CRASH_FILE")) SetUnhandledExceptionFilter(writeCrash);
}

}  // namespace tb
