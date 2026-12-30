// Android port: the screen's refreshes (pacing.h), from Android's Choreographer.
// Its functions are looked up as the app runs: they came with different Android
// versions. Where there are none (tests on a computer) a clock takes their place.
#include <SDL3/SDL.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>

#include "../../src/common/clock.h"
#include "pacing.h"

static void* android_function(const char* name) {
#ifdef __ANDROID__
    static void* lib = dlopen("libandroid.so", RTLD_NOW);
    return lib ? dlsym(lib, name) : nullptr;
#else
    (void)name;
    return nullptr;
#endif
}

void Vsync::start(SDL_Window* w) {
    if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)); m && m->refresh_rate > 20)
        period_ = 1.0 / m->refresh_rate;
    if (const char* e = getenv("SR2_REFRESH")) period_ = 1.0 / std::max(20.0, atof(e));   // (tests)
    last_ = {1, qpc_seconds()};
    window(w);
    std::thread([this] { run(); }).detach();   // (to the end of the app)
}

void Vsync::window(SDL_Window* w) {
    void* native = SDL_GetPointerProperty(SDL_GetWindowProperties(w), "SDL.window.android.window", nullptr);
    if (native == window_) return;
    window_ = native;
    static auto set_rate = reinterpret_cast<int32_t (*)(void*, float, int8_t)>(android_function("ANativeWindow_setFrameRate"));
    if (native && set_rate) printf("[video] 120 Hz asked for: %d\n", int(set_rate(native, 120.0f, 0)));
}

void Vsync::run() {
    auto prepare = reinterpret_cast<void* (*)(int)>(android_function("ALooper_prepare"));
    auto poll = reinterpret_cast<int (*)(int, int*, int*, void**)>(android_function("ALooper_pollOnce"));
    auto instance = reinterpret_cast<void* (*)()>(android_function("AChoreographer_getInstance"));
    post_ = reinterpret_cast<decltype(post_)>(android_function("AChoreographer_postFrameCallback64"));
    if (prepare && poll && instance && post_) {
        prepare(0);
        choreographer_ = instance();
    }
    if (!choreographer_) {
        printf("[video] no refresh signal: a clock at %.0f Hz\n", 1 / period_);
        return;
    }
    post_(choreographer_, on_refresh, this);
    for (;;) poll(1000, nullptr, nullptr, nullptr);
}

void Vsync::on_refresh(int64_t nanoseconds, void* self) {   // (CLOCK_MONOTONIC, as qpc_seconds)
    auto* v = static_cast<Vsync*>(self);
    v->post_(v->choreographer_, on_refresh, self);
    v->signal(double(nanoseconds) * 1e-9);
}

void Vsync::signal(double at) {
    std::lock_guard<std::mutex> lock(mutex_);
    const double gap = at - last_.at;
    if (gap <= 0) return;
    const double refreshes = std::max(1.0, std::round(gap / period_));
    const bool fits = std::fabs(gap / period_ - refreshes) < 0.2;
    if (fits && refreshes < 4) period_ += (gap / refreshes - period_) * 0.05;
    if (fits && refreshes == 1) strange_ = 0;
    else if (gap > 0.004 && gap < 0.05 && ++strange_ >= 12) period_ = gap, strange_ = 0;   // the screen changed its rate
    last_.n += signalled_ ? uint64_t(std::min(refreshes, 1000.0)) : 1;
    last_.at = at;
    last_.real = true;
    signalled_ = true;
    cv_.notify_all();
}

double Vsync::period() {
    std::lock_guard<std::mutex> lock(mutex_);
    return period_;
}

Vsync::Tick Vsync::wait(uint64_t n, double seconds) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (signalled_) {
        cv_.wait_for(lock, std::chrono::duration<double>(seconds), [&] { return last_.n >= n; });
        return last_;
    }
    const double now = qpc_seconds();
    if (n > last_.n)
        if (const double left = std::min(last_.at + double(n - last_.n) * period_ - now, seconds); left > 0)
            SDL_DelayPrecise(Uint64(left * 1e9));
    if (const double passed = std::floor((qpc_seconds() - last_.at) / period_ + 1e-6); passed > 0)
        last_.n += uint64_t(passed), last_.at += passed * period_;
    return last_;
}
