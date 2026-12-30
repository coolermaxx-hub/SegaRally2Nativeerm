// Android port: the log and the reports made from it. Back out of the app (or a
// run that broke) puts one on the clipboard, for a chat with whoever helps.
#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <unwind.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../src/runtime/runtime.h"
#include "app.h"

static const char *LOG = "log.txt", *OLD_LOG = "log_old.txt";
extern const char *const LOG_ENDED = "[end]", *const LOG_RESUMED = "[resumed]";

static std::string read_text(const char* path) {
    std::string s;
    if (FILE* f = fopen(path, "rb")) {
        char b[4096];
        while (size_t n = fread(b, 1, sizeof b, f)) s.append(b, n);
        fclose(f);
    }
    return s;
}

// The log's start and end, without the runtime's speed lines and with the
// game's own addresses hidden: safe to paste
static std::string report(const std::string& log, size_t start_bytes, size_t end_bytes) {
    std::string t;
    for (size_t at = 0; at < log.size();) {
        size_t end = std::min(log.find('\n', at), log.size() - 1) + 1;
        if (log.compare(at, 8, "  frame ") != 0) t.append(log, at, end - at);
        at = end;
    }
    for (size_t i = 0; i < t.size();) {
        size_t n = 0;
        while (i + n < t.size() && isxdigit(uint8_t(t[i + n]))) n++;
        if (n >= 8) std::fill_n(t.begin() + ptrdiff_t(i), n, '*');
        i += n + 1;
    }
    const std::string s = "SR2 Native on Android, version 2\n";
    if (t.size() <= start_bytes + end_bytes) return s + t;
    return s + t.substr(0, start_bytes) + "\n ...\n" + t.substr(t.size() - end_bytes);
}
static bool ended_well(const std::string& log) {   // (closed, or stopped by Android while in the background)
    const size_t end = log.rfind(LOG_ENDED), back = log.rfind(LOG_RESUMED);
    return log.empty() || (end != std::string::npos && (back == std::string::npos || end > back));
}

struct Trace { void* at[48]; int n; };
static _Unwind_Reason_Code trace_step(_Unwind_Context* c, void* arg) {
    Trace& t = *static_cast<Trace*>(arg);
    if (t.n == 48) return _URC_END_OF_STACK;
    t.at[t.n++] = reinterpret_cast<void*>(_Unwind_GetIP(c));
    return _URC_NO_REASON;
}
static void on_crash(int sig, siginfo_t* info, void*) {   // where it stopped, into the log
    signal(sig, SIG_DFL);
    char b[256];
    auto put = [&](int n) { if (n > 0) (void)!write(1, b, std::min<size_t>(size_t(n), sizeof b - 1)); };
    put(snprintf(b, sizeof b, "\n[crash] signal %d, address %p, frame %llu\n", sig, info->si_addr, (unsigned long long)g_game_frames));
    Trace t{};
    _Unwind_Backtrace(trace_step, &t);
    for (int i = 0; i < t.n && i < 24; i++) {
        Dl_info d{};
        dladdr(t.at[i], &d);
        const char* lib = d.dli_fname ? strrchr(d.dli_fname, '/') : nullptr;
        put(snprintf(b, sizeof b, "  %s+0x%zx %.120s\n", lib ? lib + 1 : "?",
                     size_t(static_cast<char*>(t.at[i]) - static_cast<char*>(d.dli_fbase)), d.dli_sname ? d.dli_sname : ""));
    }
    raise(sig);
}

void toast(const char* text) {
#ifdef __ANDROID__
    SDL_ShowAndroidToast(text, 1, -1, 0, 0);
#else   // (tried on a PC)
    printf("[toast] %s\n", text);
#endif
}

void report_start() {
    rename(LOG, OLD_LOG);
    if (int fd = open(LOG, O_CREAT | O_TRUNC | O_WRONLY | O_APPEND, 0600); fd >= 0) dup2(fd, 1), dup2(fd, 2), close(fd);
    setvbuf(stdout, nullptr, _IOLBF, 4096);
    struct sigaction sa{};
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(s, &sa, nullptr);
    if (std::string old = read_text(OLD_LOG); !ended_well(old)) {
        SDL_SetClipboardText(report(old, 1500, 3500).c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "SR2 Native",
                                 "Last time the game stopped by itself. A report was copied: paste it to Claude.\n\nTap OK to try again.", nullptr);
    }
}

void report_copy() {
    fflush(stdout);
    SDL_SetClipboardText(report(read_text(LOG), 1500, 3500).c_str());
}

int report_fail(const char* what) {
    printf("[fail] %s\n", what);
    report_copy();
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "SR2 Native", (std::string(what) + "\n\nA report was copied: paste it to Claude.").c_str(), nullptr);
    return 1;
}
