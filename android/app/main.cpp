// Android port: the program around the game on the phone, in place of app.cpp
// (Windows' window, menus and settings). It starts the game straight into a
// practice race on FOREST, draws it with the project's own renderer, plays its
// sound and drives the car by touch or gamepad. A modified version of Sega
// Rally 2 Native by snicolast (see LICENSE); no build of it may be shared.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>
#include <unwind.h>

#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <deque>
#include <future>
#include <thread>

#include "../../src/runtime/game_hooks.h"
#include "../../src/runtime/game_ram.h"
#include "../../src/runtime/options.h"
#include "../../src/runtime/ppc_rt.h"
#include "../../src/runtime/runtime.h"
#include "../../src/video/r3d_dust.h"
#include "../../src/video/r3d_renderer.h"
#include "../../src/video/tilegen.h"
#include "app.h"

extern Options g_opt;
extern bool g_fast_idle;

// ---- What to start (runtime.cpp, debug_jump_frame): course 4 is FOREST; car 0; automatic ----
static constexpr int START = 4 | 0 << 4 | 0 << 8;
// The picture: this much of the screen's own size, which then enlarges it
static constexpr float OUTPUT = 0.67f;

// ---- The log, kept in the app's own folder; Back copies it to the clipboard ----
static const char *LOG = "log.txt", *OLD_LOG = "log_old.txt", *ENDED = "[end]", *RESUMED = "[resumed]";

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
    const std::string s = "SR2 Forest, version 1\n";
    if (t.size() <= start_bytes + end_bytes) return s + t;
    return s + t.substr(0, start_bytes) + "\n ...\n" + t.substr(t.size() - end_bytes);
}
static bool ended_well(const std::string& log) {   // (closed, or stopped by Android while in the background)
    const size_t end = log.rfind(ENDED), back = log.rfind(RESUMED);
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

static void toast(const char* text) {
#ifdef __ANDROID__
    SDL_ShowAndroidToast(text, 1, -1, 0, 0);
#else   // (tried on a PC)
    printf("[toast] %s\n", text);
#endif
}

// ---- Touch and gamepad ----
// Left half: put a finger down and slide it left or right to steer. Right side:
// lower part the accelerator, upper part the brake. Top middle: the view.
struct Finger { SDL_FingerID id; float x0, x, y; };
static std::vector<Finger> g_fingers;
static SDL_Gamepad* g_pad = nullptr;
static bool g_quit_app = false;

static bool SDLCALL lifecycle(void*, SDL_Event* e) {   // at once, on Android's own thread
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) g_hold = true, printf("%s in the background\n", ENDED);
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) g_android_surface_lost = true, g_hold = false, printf("%s\n", RESUMED);
    return true;
}

void android_events() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT:
            g_quit_app = true;
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_AC_BACK || e.key.key == SDLK_ESCAPE) g_quit_app = true;
            break;
        case SDL_EVENT_FINGER_DOWN:
            g_fingers.push_back({e.tfinger.fingerID, e.tfinger.x, e.tfinger.x, e.tfinger.y});
            break;
        case SDL_EVENT_FINGER_MOTION:
            for (Finger& f : g_fingers)
                if (f.id == e.tfinger.fingerID) f.x = e.tfinger.x, f.y = e.tfinger.y;
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            std::erase_if(g_fingers, [&](const Finger& f) { return f.id == e.tfinger.fingerID; });
            break;
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            g_fingers.clear();
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            if (!g_pad) g_pad = SDL_OpenGamepad(e.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (g_pad && SDL_GetGamepadID(g_pad) == e.gdevice.which) SDL_CloseGamepad(g_pad), g_pad = nullptr;
            break;
        default:
            break;
        }
    }
}

static void drive() {
    if (g_boot_skip) return;   // (the run to the race presses the pedal by itself)
    float steer = 0, gas = 0, brake = 0;
    bool view = false;
    for (const Finger& f : g_fingers) {
        if (f.x0 < 0.45f) steer += (f.x - f.x0) / 0.12f;
        else if (f.x0 < 0.55f) view |= f.y < 0.3f;
        else (f.y > 0.4f ? gas : brake) = 1;
    }
    if (g_pad) {
        auto axis = [](SDL_GamepadAxis a) { return float(SDL_GetGamepadAxis(g_pad, a)) / 32767.0f; };
        const float x = axis(SDL_GAMEPAD_AXIS_LEFTX);
        if (std::abs(x) > 0.08f) steer += x;
        gas = std::max(gas, axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        brake = std::max(brake, axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        view |= SDL_GetGamepadButton(g_pad, SDL_GAMEPAD_BUTTON_NORTH);
        g_inputs.handbrake = SDL_GetGamepadButton(g_pad, SDL_GAMEPAD_BUTTON_EAST);
        g_inputs.start[0] = SDL_GetGamepadButton(g_pad, SDL_GAMEPAD_BUTTON_START);
    }
    g_inputs.steer = std::clamp(int(std::lround(128 + 127 * std::clamp(steer, -1.0f, 1.0f))), 0, 255);
    g_inputs.accel = int(255 * std::clamp(gas, 0.0f, 1.0f));
    g_inputs.brake = int(255 * std::clamp(brake, 0.0f, 1.0f));
    g_inputs.view = view;
}

// ---- The game's frames made ready for the renderer (app.cpp's preparation thread, smaller) ----
struct Layers2D {
    uint64_t frame = ~0ull;
    std::vector<uint8_t> vram = std::vector<uint8_t>(TILEGEN_SIZE);
    std::vector<uint32_t> back = std::vector<uint32_t>(BACK_W * SCREEN_H), front = std::vector<uint32_t>(SCREEN_W * SCREEN_H);
    int splits[3] = {0, 0, 0};
    float brightness = 1;
};

static void compose_2d(Layers2D& out) {
    TileGen::compose(out.vram.data(), {.back = out.back.data(), .front = out.front.data()});
    // Where the race HUD's groups part, to go to the picture's corners (app.cpp, compose_2d)
    auto empty = [&](int x, int y0, int y1) {
        for (int y = y0; y < y1; y++)
            if (out.front[size_t(y * SCREEN_W + x)] >> 24) return false;
        return true;
    };
    auto first = [&](int x0, int x1, int y0, int y1) {
        for (int x = x0; x <= x1; x++) if (empty(x, y0, y1)) return x;
        return 0;
    };
    auto last = [&](int x0, int x1, int y0, int y1) {
        for (int x = x1; x >= x0; x--) if (empty(x, y0, y1)) return x;
        return 0;
    };
    auto lit = [&](int x0, int x1, int y0, int y1) {
        int n = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) n += (out.front[size_t(y * SCREEN_W + x)] >> 24) != 0;
        return n;
    };
    const bool hud = lit(16, 120, 18, 30) > 150 && lit(370, 480, 18, 30) > 150;
    out.splits[0] = hud ? first(138, 214, 0, R3DRenderer::SR2_HUD_LEFT_ROWS) : 0;
    out.splits[1] = hud ? last(282, 362, 0, R3DRenderer::SR2_HUD_TOP_ROWS) : 0;
    out.splits[2] = hud ? first(232, 384, R3DRenderer::SR2_HUD_BOTTOM_ROW, SCREEN_H) : 0;
    int offset[3];
    TileGen::front_offset(out.vram.data(), offset);
    out.brightness = float(offset[0] + offset[1] + offset[2]) / (3 * 255.0f);
}

struct Prepared {
    std::shared_ptr<const R3DFrameState> state;
    R3DScene scene;
    Layers2D layers;
    uint64_t serial = 0;
};

class Preparer {
public:
    explicit Preparer(R3DSceneBuilder& b) : builder_(b), front_([this] { front(); }), back_([this] { back(); }) {}
    ~Preparer() {
        stop_ = true;
        g_r3d_cv.notify_all();
        cv_.notify_all();
        front_.join();
        back_.join();
    }
    std::shared_ptr<Prepared> newest() {
        std::lock_guard<std::mutex> lock(ready_mutex_);
        return ready_;
    }
    uint64_t poll_2d() {   // the game's newest 2D layers kept in a ring; the newest's vblank
        std::lock_guard<std::mutex> lock(snaps_mutex_);
        poll_locked();
        return snaps_[newest_].frame;
    }
    void take_2d(uint64_t up_to, Layers2D& out) {
        std::lock_guard<std::mutex> lock(snaps_mutex_);
        poll_locked();
        const Snap* pick = nullptr;
        for (const Snap& s : snaps_)
            if (s.frame != ~0ull && s.frame <= up_to && (!pick || s.frame > pick->frame)) pick = &s;
        out.frame = pick ? pick->frame : ~0ull;
        if (pick) memcpy(out.vram.data(), pick->vram.data(), TILEGEN_SIZE);
    }
    std::atomic<float> front_ms{0}, back_ms{0};   // the slowest since last read

private:
    struct Snap { uint64_t frame = ~0ull; std::vector<uint8_t> vram = std::vector<uint8_t>(TILEGEN_SIZE); };
    struct Handoff { std::shared_ptr<Prepared> p; R3DSceneBuilder::Part* part = nullptr; };

    void poll_locked() {
        std::lock_guard<std::mutex> lock(g_video_mutex);
        if (g_video_frame == snaps_[newest_].frame || g_boot_skip || g_video_vram.size() < TILEGEN_SIZE) return;
        newest_ = (newest_ + 1) % std::size(snaps_);
        snaps_[newest_].frame = g_video_frame;
        memcpy(snaps_[newest_].vram.data(), g_video_vram.data(), TILEGEN_SIZE);
    }
    static void peak(std::atomic<float>& to, double from) {
        float ms = float((qpc_seconds() - from) * 1000);
        if (ms > to) to = ms;
    }
    void front() {
        std::vector<std::shared_ptr<Prepared>> pool;
        std::shared_ptr<const R3DFrameState> done;
        R3DSceneBuilder::Part parts[3];
        uint64_t serial = 0;
        while (!stop_) {
            std::shared_ptr<const R3DFrameState> state;
            {
                std::unique_lock<std::mutex> lock(g_r3d_mutex);
                g_r3d_cv.wait_for(lock, std::chrono::milliseconds(20), [&] { return stop_ || g_r3d_latest != done; });
                state = g_r3d_latest;
            }
            if (!state || state == done || g_boot_skip) continue;
            done = state;
            std::shared_ptr<Prepared> p;
            for (auto& q : pool)
                if (q.use_count() == 1) p = q;
            if (!p) pool.push_back(p = std::make_shared<Prepared>());
            p->state = state;
            p->serial = ++serial;
            double from = qpc_seconds();
            take_2d(state->vblank, p->layers);
            std::future<void> layers;
            if (p->layers.frame != ~0ull) layers = std::async(std::launch::async, [&] { compose_2d(p->layers); });
            const uint32_t round = rd32(game_ram::G_ROUND);
            builder_.set_fov_widened(g_wide_applied);
            builder_.set_forest(round < 18 && round % 6 == 1, g_opt.sun, g_opt.shadows);
            builder_.set_view_wide(std::max(1.0f, g_wide_view.load()));
            R3DSceneBuilder::Part& part = parts[serial % 3];
            builder_.build_front(*state, p->scene, part);
            if (layers.valid()) layers.get();
            peak(front_ms, from);
            std::unique_lock<std::mutex> lock(handoff_mutex_);
            cv_.wait(lock, [&] { return stop_ || !handoff_.p; });
            handoff_ = {p, &part};
            lock.unlock();
            cv_.notify_all();
        }
    }
    void back() {
        for (;;) {
            Handoff h;
            {
                std::unique_lock<std::mutex> lock(handoff_mutex_);
                cv_.wait(lock, [&] { return stop_ || handoff_.p; });
                if (stop_) return;
                h = std::exchange(handoff_, {});
            }
            cv_.notify_all();
            double from = qpc_seconds();
            builder_.build_back(h.p->scene, *h.part);
            peak(back_ms, from);
            std::lock_guard<std::mutex> lock(ready_mutex_);
            ready_ = h.p;
        }
    }

    R3DSceneBuilder& builder_;
    std::atomic<bool> stop_{false};
    std::mutex handoff_mutex_, ready_mutex_, snaps_mutex_;
    std::condition_variable cv_;
    Handoff handoff_;
    std::shared_ptr<Prepared> ready_;
    Snap snaps_[4];
    size_t newest_ = 0;
    std::thread front_, back_;   // (last: they use all of the above)
};

// ---- Start-up ----
// The ROM's parts are inside the APK that was built on this phone (assets/data/)
static bool load_part(const char* name, std::vector<uint8_t>& out, bool required) {
    size_t size = 0;
    void* data = SDL_LoadFile((std::string("data/") + name).c_str(), &size);
    if (!data) {
        if (required) printf("[rom] %s: %s\n", name, SDL_GetError());
        return !required;
    }
    out.assign(static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
    SDL_free(data);
    return true;
}

static void* run_game(void*) {
    setpriority(PRIO_PROCESS, 0, -8);   // (refused: as it is)
    game_thread(nullptr);
    return nullptr;
}

static int fail(const char* what) {
    printf("[fail] %s\n", what);
    fflush(stdout);
    std::string text = report(read_text(LOG), 1500, 3000);
    SDL_SetClipboardText(text.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "SR2 Forest", (std::string(what) + "\n\nA report was copied: paste it to Claude.").c_str(), nullptr);
    return 1;
}

int main(int, char**) {
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) return SDL_Log("SDL_Init: %s", SDL_GetError()), 1;
    SDL_AddEventWatch(lifecycle, nullptr);
    if (char* p = SDL_GetPrefPath("sr2port", "forest")) {
        if (chdir(p) != 0) SDL_Log("no folder of its own");
        SDL_free(p);
    }
    rename(LOG, OLD_LOG);
    if (int fd = open(LOG, O_CREAT | O_TRUNC | O_WRONLY | O_APPEND, 0600); fd >= 0) dup2(fd, 1), dup2(fd, 2), close(fd);
    setvbuf(stdout, nullptr, _IOLBF, 4096);
    struct sigaction sa{};
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(s, &sa, nullptr);
    if (std::string old = read_text(OLD_LOG); !ended_well(old)) {
        SDL_SetClipboardText(report(old, 1500, 3500).c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "SR2 Forest",
                                 "Last time the game stopped by itself. A report was copied: paste it to Claude.\n\nTap OK to try again.", nullptr);
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) printf("[sound] %s\n", SDL_GetError());
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) printf("[pad] %s\n", SDL_GetError());
    mkdir("save", 0700);
    mkdir("out", 0700);

    // Light settings for a phone: no ray tracing, no sun shadows yet
    g_opt.menu = false;
    g_opt.classic_hud = g_opt.classic_liveries = true;
    g_opt.msaa = 1, g_opt.fxaa = false, g_opt.aniso = 2;
    g_opt.shadows = g_opt.car_probes = g_opt.car_shadows = g_opt.reflections = g_opt.soft = g_opt.hdr = g_opt.sharpen = false;
    g_opt.ao = g_opt.bloom = 0;
    g_opt.gi = g_opt.ray_tracing = 0;
    g_opt.interp = false;
    g_opt.dust = false;
    g_opt.object_distance = 150;

    VkPresenter presenter;
    g_android_output = OUTPUT;
    presenter.set_pipeline_cache_file("save/pipeline_cache.bin");
    if (!presenter.init("SR2 Forest", 1280, 720)) return fail("The screen could not be started.");
    printf("GPU: %s\n", presenter.device_name().c_str());

    std::vector<uint8_t> program, samples, dsb_program, dsb_mpeg;
    if (!load_part("crom.bin", g_crom, true) || !load_part("banked_crom.bin", g_banked, true) ||
        !load_part("vrom.bin", g_vrom, true) || !load_part("sound_program.bin", program, true) ||
        !load_part("sound_samples.bin", samples, true) || !load_part("drive_program.bin", g_drive_rom, true))
        return fail("The game's data is not in the app.");
    load_part("dsb_program.bin", dsb_program, false);
    load_part("dsb_mpeg.bin", dsb_mpeg, false);
    g_sound.init(std::move(program), std::move(samples), &g_audio);
    if (!dsb_program.empty() && !dsb_mpeg.empty()) g_sound.init_dsb(std::move(dsb_program), std::move(dsb_mpeg));
    g_sound.set_volume(g_opt.volume);
    g_sound.set_music_gain(g_opt.music);
    g_ram = static_cast<uint8_t*>(calloc(RAM_SIZE + 8, 1));
    g_eeprom.load("save/eeprom.bin", false);
    backup_ram_load("save/backup.bin");
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_start_time);

    // The game runs unseen, at full speed, through its start and its selects to the race
    g_realtime = true;
    g_skip_attract = true;
    g_debug_jump = START;
    g_arcade_entry = 1;
    g_boot_skip = g_fast_idle = true;
    g_sound.set_dsp_enabled(false);
    g_sound.set_muted(true);
    g_audio.start();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(512) << 20);   // the game nests its calls deep (app.cpp)
    pthread_t game;
    if (pthread_create(&game, &attr, run_game, nullptr) != 0) return fail("The game's thread could not be started.");

    R3DRenderer renderer;
    if (!renderer.init(presenter, 1.0f, g_opt.msaa, g_opt.aniso)) return fail("The 3D renderer could not be started.");
    presenter.save_pipeline_cache();
    renderer.set_max_aspect(g_opt.max_aspect);
    renderer.set_pixel_aspect(g_opt.pixel_aspect);
    renderer.set_smooth_2d(false);
    renderer.set_fxaa(g_opt.fxaa);
    renderer.set_distance_haze(g_opt.haze);
    renderer.set_bloom(g_opt.bloom);
    renderer.set_ambient_occlusion(g_opt.ao);
    renderer.set_sun(g_opt.sun);
    renderer.set_shadows(0);
    renderer.set_car_light(false, false);
    renderer.set_ray_tracing(0);
    renderer.set_soft_particles(false);
    renderer.set_hdr(false);
    renderer.set_reflections(false);
    renderer.set_global_illumination(0);
    renderer.set_sharpen(0);
    r3d_set_sr2_dust(g_opt.dust);
    const std::vector<uint32_t> no_text(TextHD::ROW_TEXELS * TextHD::ROWS, 0), no_sky(TileGen::SKY_COORDS_W * TileGen::SKY_COORDS_H, 0);
    renderer.set_text_cells(no_text.data());
    renderer.set_sky_coords(no_sky.data());
    renderer.set_interpolation(1.0f);

    R3DSceneBuilder builder;
    TexturePack no_pack;
    builder.set_vrom(g_vrom.data(), g_vrom.size());
    builder.set_remove_letterbox(true);
    builder.set_own_models(SR2_OWN_VROM);
    builder.set_own_pictures(&no_pack);
    builder.set_texture_pack(nullptr, &g_texture_ram);
    printf("[start] ready to draw\n");

    {
        Preparer prep(builder);
        std::shared_ptr<Prepared> drawn;
        Layers2D own;
        std::vector<uint16_t> rows;
        uint64_t shown_2d = ~0ull, frames_from = 0;
        bool told = false;
        int presents = 0, second = 0;
        double from = 0, longest = 0, before = 0;
        auto show_2d = [&](const Layers2D& l) {
            renderer.set_layers(l.back.data(), l.front.data());
            renderer.set_sr2_hud_splits(l.splits);
            renderer.set_hud_band(l.splits[0] || l.splits[1] || l.splits[2]);
            renderer.set_overlay_brightness(l.brightness);
            shown_2d = l.frame;
        };
        while (presenter.pump() && !g_quit_app) {
            if (presenter.device_lost()) return fail("The phone's graphics driver stopped.");
            if (g_game_over_menu.exchange(false)) g_debug_jump = START, told = false;   // the race is over: the next one, on FOREST again
            drive();
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(reinterpret_cast<SDL_Window*>(presenter.hwnd()), &w, &h);
            if (w > 0 && h > 0) g_wide_view = compute_layout(float(w), float(h), g_opt.max_aspect, g_opt.pixel_aspect).view_w / SCREEN_W;
            if (g_boot_skip) {
                presenter.show_wait(nullptr, 1.0f - std::exp(-float(g_game_frames) / 1500.0f));
                before = 0;
                continue;
            }
            if (!told) {
                told = true;
                printf("[start] on screen after %llu frames\n", (unsigned long long)g_game_frames);
                toast("Left side: slide to steer. Right side: gas (low), brake (high)");
            }
            std::shared_ptr<Prepared> next = prep.newest();
            const uint64_t newest_2d = prep.poll_2d();
            bool changed = false;
            if (next && next != drawn) {
                changed = true;
                renderer.set_scene(&next->scene);
                if (next->layers.frame != ~0ull) show_2d(next->layers);
                drawn = next;
            }
            // With no 3D frames coming, the newest 2D layers alone
            if (newest_2d != ~0ull && newest_2d != shown_2d && (!drawn || newest_2d > drawn->state->vblank + 4)) {
                prep.take_2d(newest_2d, own);
                compose_2d(own);
                show_2d(own);
                changed = true;
            }
            if (!changed) {
                SDL_Delay(1);
                continue;
            }
            int y0, y1;
            if (g_texture_ram.take_dirty(rows, y0, y1)) renderer.upload_texture_rows(rows, y0, y1);
            presenter.frame([&](VkCommandBuffer cmd, VkImageView view, VkExtent2D extent) { renderer.record(cmd, view, extent); });

            const double now = qpc_seconds();
            if (before > 0) longest = std::max(longest, now - before);
            before = now;
            presents++;
            if (from == 0) from = now, presents = 0, frames_from = g_game_frames;
            if (now - from >= 10) {   // every ten seconds, a line
                const VkPresenter::Timing t = presenter.take_timing();
                const double k = 1000.0 / std::max(1, t.frames);
                printf("[%4d s] picture %.1f fps, game %.1f, longest gap %.0f ms, make %.0f+%.0f ms, wait %.1f draw %.1f show %.1f ms, "
                       "%zu polygons, %s\n",
                       second += 10, presents / (now - from), double(g_game_frames - frames_from) / (now - from), longest * 1000,
                       prep.front_ms.exchange(0), prep.back_ms.exchange(0), t.gpu_wait * k, t.record * k, t.present * k,
                       drawn ? drawn->scene.polygons : size_t(0), renderer.worst_gpu_frame().c_str());
                from = now, presents = 0, frames_from = g_game_frames, longest = 0;
            }
        }
        vkDeviceWaitIdle(presenter.device());
    }
    g_hold = false;
    g_quit = true;   // the game stands still at its next frame, then its records are saved
    for (int i = 0; i < 200 && !g_parked; i++) SDL_Delay(5);
    backup_ram_save();
    g_audio.stop();
    presenter.save_pipeline_cache();
    printf("%s\n", ENDED);
    fflush(stdout);
    SDL_SetClipboardText(report(read_text(LOG), 1500, 3500).c_str());
    toast("Report copied: paste it to Claude");
    SDL_Delay(600);
    _exit(0);
}
