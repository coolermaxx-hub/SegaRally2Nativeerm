// Android port: the program around the game on the phone, in place of app.cpp
// (Windows' window and its messages). The menus, the settings, the records and
// the gamepads are the project's own; what is here puts them on a phone's
// screen, with touch, and follows app.cpp's main loop where the two do the same.
// A modified version of Sega Rally 2 Native by snicolast (see LICENSE); no
// build of it may be shared.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <map>
#include <thread>

#include "../../src/audio/scsp.h"
#include "../../src/runtime/app_internal.h"
#include "../../src/runtime/bindings.h"
#include "../../src/runtime/game_hooks.h"
#include "../../src/runtime/pad_rumble.h"
#include "../../src/runtime/settings_bridge.h"
#include "../../src/runtime/stats.h"
#include "../../src/ui/achievement_toast.h"
#include "../../src/ui/frontend.h"
#include "../../src/ui/menu_music.h"
#include "../../src/video/r3d_dust.h"
#include "../../src/video/ui_overlay.h"
#include "app.h"
#include "pacing.h"
#include "scenes.h"
#include "touch_controls.h"

extern bool g_fast_idle;

static constexpr const char *TITLE = "SR2 Native", *SETTINGS = "save/settings.ini", *SETTINGS_OF = "save/settings_of.txt";
// The menus' letters, this much larger than on a monitor: they are read (and touched) at arm's length
static constexpr float MENU_SCALE = 1.25f;

// ---- The system's events ----
// SDL's own queue is read (and thrown away) by gamepad.cpp, so what else is
// wanted is taken as it goes by, on whichever thread that is
static std::mutex g_events_mutex;
static std::vector<SDL_Event> g_events;
static std::atomic<bool> g_came_back{false};
static HWND g_window = nullptr;

static bool SDLCALL on_event(void*, SDL_Event* e) {
    switch (e->type) {
    case SDL_EVENT_WILL_ENTER_BACKGROUND:   // Android may end the app from here on without a word
        g_hold = true;
        printf("%s in the background\n", LOG_ENDED);
        if (!g_boot_skip && g_ram) {
            SDL_Delay(40);   // the game stops at its next frame
            backup_ram_save();
            stats_save();
        }
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        g_android_surface_lost = g_came_back = true;
        printf("%s\n", LOG_RESUMED);
        break;
    case SDL_EVENT_QUIT:
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
        std::lock_guard<std::mutex> lock(g_events_mutex);
        g_events.push_back(*e);
        break;
    }
    default: break;
    }
    return true;
}

void android_events() { SDL_PumpEvents(); }
HWND GetForegroundWindow() { return g_window; }   // (in the background nothing here runs)
short GetAsyncKeyState(int) { return 0; }         // the car is not driven with a keyboard here

static int menu_key(SDL_Keycode k) {   // a keyboard, if there is one, still works the menus
    switch (k) {
    case SDLK_AC_BACK: case SDLK_ESCAPE: return VK_ESCAPE;
    case SDLK_RETURN: case SDLK_KP_ENTER: return VK_RETURN;
    case SDLK_UP: return VK_UP;
    case SDLK_DOWN: return VK_DOWN;
    case SDLK_LEFT: return VK_LEFT;
    case SDLK_RIGHT: return VK_RIGHT;
    default: return 0;
    }
}

// ---- Settings ----
static FrontendSettings phone_defaults() {   // light ones: what a phone draws at the game's speed
    FrontendSettings s;
    s.render_scale = 67;
    s.aa = 2;   // OFF
    s.bloom = 0;
    s.ao = s.car_probes = s.car_shadows = s.soft = s.hdr = s.reflections = s.sharpen = false;
    s.ray_tracing = s.gi = 0;
    s.object_distance = 150;
    s.shadows = s.hd_hud = s.hd_liveries = s.smooth = s.dust = true;
    return s;
}

static void save_settings(const FrontendSettings& s) {
    const std::string part = std::string(SETTINGS) + ".part";
    if (FILE* f = fopen(part.c_str(), "w")) {
        fputs(s.text(false).c_str(), f);
        if (fclose(f) == 0) rename(part.c_str(), SETTINGS);
    }
}

static FrontendSettings load_settings() {
    FrontendSettings s = phone_defaults();
    s.load(SETTINGS);
    s.experience = 0;   // what a phone has no choice of (Frontend::on_phone)
    s.sync_monitor = s.telemetry = false;
    s.ray_tracing = s.gi = 0;
    s.reflections = false;
    s.render_scale = std::clamp(s.render_scale, 50, 100);
    // Settings saved by an earlier version, which wrote what it had not as off: on, once
    int of = 0;
    if (FILE* f = fopen(SETTINGS_OF, "r")) {
        if (fscanf(f, "%d", &of) != 1) of = 0;
        fclose(f);
    }
    if (of < 3) s.shadows = s.hd_hud = s.hd_liveries = s.smooth = true;
    if (of < 4) {
        s.dust = true;
        if (SDL_GetPathInfo(SETTINGS, nullptr)) save_settings(s);
        if (FILE* f = fopen(SETTINGS_OF, "w")) fputs("4\n", f), fclose(f);
    }
    return s;
}

// The options' values from the menu's, and those a phone sets its own way
static void take_options(const FrontendSettings& s) {
    options_from_settings(g_opt, s);
    g_opt.msaa = s.aa == 0 ? 4 : 1;
    g_opt.supersample = 1.0f;   // RENDER SCALE is the whole picture's here (g_android_output)
    g_opt.interp = s.smooth;
}

// What the renderer's shaders are made with or without (R3DRenderer::set_light_more)
static bool more_light(const Options& o) { return o.hdr || o.soft || o.car_probes || o.car_shadows; }

static void apply_picture_options(R3DRenderer& r, const Options& o) {   // (as app.cpp's)
    r.set_max_aspect(o.max_aspect);
    r.set_pixel_aspect(o.pixel_aspect);
    r.set_smooth_2d(false);
    r.set_hud_edges(!o.hud_centre);
    r.set_distance_haze(o.haze);
    r.set_bloom(o.bloom);
    r.set_picture(o.saturation, o.gamma);
    r.set_ambient_occlusion(o.ao);
    r.set_sun(o.sun);
    r.set_shadows(o.shadows ? 1.0f : 0.0f);
    r.set_car_light(o.car_probes, o.car_shadows);
    r.set_ray_tracing(0);
    r.set_soft_particles(o.soft);
    r.set_hdr(o.hdr);
    r.set_reflections(false);
    r.set_global_illumination(0);
    r.set_sharpen(o.sharpen ? 0.5f : 0.0f);
    r.set_fxaa(o.fxaa);
    r3d_set_sr2_dust(o.dust);
}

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

// The game runs on unseen and muted, at full speed, to SELECT GAME (runtime.cpp,
// arcade_entry_frame; 1: from wherever it is, 3: the game on is ended first)
static void run_unseen(int entry) {
    g_arcade_entry = entry;
    g_boot_skip = g_fast_idle = true;
    g_sound.set_dsp_enabled(false);
    g_sound.set_muted(true);
}

static std::wstring wide(const std::string& t) {   // (Latin-1)
    std::wstring w;
    for (char c : t) w += wchar_t(uint8_t(c));
    return w;
}

// A gamepad somebody is using right now (0: none). Not just any there is: phones
// count odd things as one, and the touch controls would go away for them
static SDL_JoystickID pad_in_use() {
    int n = 0;
    SDL_JoystickID found = 0, *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n && !found; i++) {
        SDL_Gamepad* pad = SDL_IsJoystickVirtual(ids[i]) ? nullptr : SDL_GetGamepadFromID(ids[i]);
        for (int b = 0; pad && b < SDL_GAMEPAD_BUTTON_COUNT; b++)
            if (SDL_GetGamepadButton(pad, SDL_GamepadButton(b))) found = ids[i];
        for (int a = 0; pad && a < SDL_GAMEPAD_AXIS_COUNT; a++)
            if (std::abs(int(SDL_GetGamepadAxis(pad, SDL_GamepadAxis(a)))) > 10000) found = ids[i];
    }
    SDL_free(ids);
    return found;
}

int main(int, char**) {
    setpriority(PRIO_PROCESS, 0, -8);   // and every thread started from here (refused: as it is)
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    if (!SDL_Init(SDL_INIT_VIDEO)) return SDL_Log("SDL_Init: %s", SDL_GetError()), 1;
    SDL_AddEventWatch(on_event, nullptr);
    if (char* p = SDL_GetPrefPath("sr2port", "forest")) {
        if (chdir(p) != 0) SDL_Log("no folder of its own");
        SDL_free(p);
    }
    report_start();
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) printf("[sound] %s\n", SDL_GetError());
    for (const char* d : {"save", "save/clean_textures", "out", "data"}) mkdir(d, 0700);
    unpack_hd_texts();

    g_opt.menu = true;
    g_opt.aniso = 2;
    const FrontendSettings saved = load_settings();
    take_options(saved);

    VkPresenter presenter;
    g_android_output = float(saved.render_scale) / 100.0f;
    presenter.set_pipeline_cache_file("save/pipeline_cache.bin");
    if (!presenter.init(TITLE, 1280, 720)) return report_fail("The screen could not be started.");
    printf("GPU: %s\n", presenter.device_name().c_str());
    g_window = presenter.hwnd();

    std::vector<uint8_t> program, samples, dsb_program, dsb_mpeg;
    if (!load_part("crom.bin", g_crom, true) || !load_part("banked_crom.bin", g_banked, true) ||
        !load_part("vrom.bin", g_vrom, true) || !load_part("sound_program.bin", program, true) ||
        !load_part("sound_samples.bin", samples, true) || !load_part("drive_program.bin", g_drive_rom, true))
        return report_fail("The game's data is not in the app.");
    load_part("dsb_program.bin", dsb_program, false);
    load_part("dsb_mpeg.bin", dsb_mpeg, false);
    // The menus' music, one of the game's own tunes, made ready once (app.cpp)
    g_menu_music_path = "data/menu_title_00L.wav";
    std::atomic<bool> tune_ready{SDL_GetPathInfo(g_menu_music_path.c_str(), nullptr)};
    if (!tune_ready && !dsb_program.empty() && !dsb_mpeg.empty())
        std::thread([&tune_ready, code = dsb_program, mpeg = dsb_mpeg] {
            const char* part = "data/menu_title.part";
            if (Dsb2::extract_track(code, mpeg, 0, 0, part) && rename(part, g_menu_music_path.c_str()) == 0) tune_ready = true;
        }).detach();
    g_sound.init(std::move(program), std::move(samples), &g_audio);
    if (!dsb_program.empty() && !dsb_mpeg.empty()) g_sound.init_dsb(std::move(dsb_program), std::move(dsb_mpeg));
    g_ram = static_cast<uint8_t*>(calloc(RAM_SIZE + 8, 1));
    g_eeprom.load("save/eeprom.bin", false);
    stats_init();
    backup_ram_load("save/backup.bin");
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_start_time);
    g_pads.trigger_rumble = false;
    g_pads.init();

    // The game starts behind the menu, unseen
    g_realtime = true;
    g_menu_open = g_hold = true;
    g_skip_attract = true;
    g_boot_skip = g_fast_idle = true;
    g_sound.set_dsp_enabled(false);
    g_sound.set_muted(true);
    g_audio.start();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, size_t(512) << 20);   // the game nests its calls deep (app.cpp)
    pthread_t game;
    if (pthread_create(&game, &attr, run_game, nullptr) != 0) return report_fail("The game's thread could not be started.");

    // ---- The renderer ----
    TexturePack pack;   // HD LIVERIES, and the port's own pictures: SELECT COURSE's FOREST card (app.cpp)
    pack.init("textures", "", "save/clean_textures");
    pack.load_in_background();
    Composer2D flat;   // the 2D layers, with HD HUD
    flat.start();
    std::unique_ptr<R3DRenderer> renderer;
    std::map<uint32_t, RgbaImage> pictures, overlays;   // what it was given so far, by place (another renderer needs them again)
    auto make_renderer = [&] {
        renderer = std::make_unique<R3DRenderer>();
        renderer->set_light(true);
        renderer->set_light_more(more_light(g_opt));
        if (!renderer->init(presenter, 1.0f, g_opt.msaa, g_opt.aniso)) return false;
        apply_picture_options(*renderer, g_opt);
        renderer->set_text_atlas(flat.text);
        presenter.save_pipeline_cache();
        return true;
    };
    if (!make_renderer()) return report_fail("The 3D renderer could not be started.");

    R3DSceneBuilder builder;
    builder.set_vrom(g_vrom.data(), g_vrom.size());
    builder.set_remove_letterbox(true);
    builder.set_own_models(SR2_OWN_VROM);
    pack.set_max_slots(renderer->texture_slots());
    builder.set_own_pictures(&pack);
    builder.own_texture(0x04F00100, {"res/forest/card.png", 0.0f, 2.0f / 3.0f, true, "res/forest/prototype.png"});
    builder.own_texture(0x02F80100, {"res/forest/card.png", 2.0f / 3.0f, 1.0f, true, "res/forest/prototype.png"});
    builder.set_texture_pack(&pack, &g_texture_ram);

    // ---- The menus ----
    Frontend frontend;
    UiOverlay ui, toast_layer;
    TouchControls touch;
    AchievementToast notices;
    if (!frontend.init("third_party/fonts")) return report_fail("The menu's letters are not in the app.");
    if (!ui.init(presenter) || !touch.init(presenter)) return report_fail("The menu could not be started.");
    const bool notices_on = notices.init("third_party/fonts") && toast_layer.init(presenter);
    frontend.for_phone(MENU_SCALE);
    frontend.settings = frontend.other = saved;
    frontend.aa_at_launch = saved.aa;
    frontend.scale_at_launch = saved.render_scale;
    frontend.rt_available = frontend.dlss_available = frontend.photo_offered = false;
    frontend.pause_blur = ui.can_freeze();
    for (int slot = 0; slot < UiOverlay::BACKDROPS; slot++) {
        const uint32_t* px = nullptr;
        int w = 0, h = 0;
        frontend.backdrop_pixels(slot, px, w, h);
        ui.set_backdrop(slot, px, uint32_t(w), uint32_t(h), 0.0f);
    }
    frontend.set_motion(true);
    frontend.open_splash();
    printf("[start] ready to draw\n");

    Preparer prep(builder, pack, flat);
    std::shared_ptr<Prepared> drawn;
    Layers2D own;
    std::vector<uint16_t> rows;
    std::vector<uint32_t> ui_pixels, notice_pixels;
    uint64_t shown_2d = ~0ull, shift_from = ~0ull, shift_to = ~0ull, drawn_from = ~0ull;   // (drawn_from: the vblank of the 3D before `drawn`)
    auto show_2d = [&](const Layers2D& l) {
        renderer->set_sky_coords(l.sky_coords.data());
        renderer->set_text_cells(l.text_cells.data());
        renderer->set_layers(l.back.data(), l.front.data());
        renderer->set_sr2_hud_splits(l.splits);
        renderer->set_sr2_hud_over_picture(l.hud_over_picture);
        renderer->set_hud_band(l.splits[0] || l.splits[1] || l.splits[2]);
        renderer->set_overlay_brightness(l.brightness);
        shown_2d = l.frame;
        shift_from = l.shift_from, shift_to = l.shift_to;
    };
    // New pictures to the renderer; those it had no room for are not used again
    auto give_pictures = [&] {
        auto give = [&](std::vector<RgbaImage> fresh, std::map<uint32_t, RgbaImage>& kept, bool overlay) {
            if (fresh.empty()) return;
            overlay ? renderer->add_overlays(fresh) : renderer->add_replacements(fresh);
            for (RgbaImage& i : fresh) kept.insert_or_assign(i.slot, std::move(i));
        };
        give(prep.take_pictures(), pictures, false);
        give(flat.take_pictures(), overlays, true);
        for (const R3DRenderer::FailedPicture& f : renderer->take_failed()) {
            printf("[video] no room for a picture of %dx%d\n", f.w, f.h);
            f.overlay ? flat.drop(f.slot) : prep.drop(f.slot);
            (f.overlay ? overlays : pictures).erase(f.slot);
        }
    };

    // The options that take effect at once: all of them here
    auto apply_settings = [&](FrontendSettings& s) {
        const int msaa = g_opt.msaa;
        const bool more = more_light(g_opt);
        take_options(s);
        g_sound.set_volume(g_opt.volume);
        g_sound.set_music_gain(g_opt.music);
        g_sound.set_rear_boost(g_opt.rear_boost);
        Scsp::set_cubic(g_opt.cubic_samples);
        g_audio.set_speakers(AudioStream::Speakers(g_opt.speakers));
        notices.set_volume(g_opt.volume);
        g_pad_rumble = s.vibration;
        g_trigger_share = 0;
        g_pads.stick_dead = s.stick_dead, g_pads.steer_sens = s.steer_sens;
        g_pads.trigger_dead = s.trigger_dead, g_pads.trigger_sens = s.trigger_sens;
        if (g_android_output != float(s.render_scale) / 100.0f) g_android_output = float(s.render_scale) / 100.0f, g_android_resize = true;
        frontend.scale_at_launch = s.render_scale;
        frontend.aa_at_launch = s.aa;
        if (msaa != g_opt.msaa || more != more_light(g_opt)) {   // another number of samples, or other shaders: another renderer, given all it had
            const double from = qpc_seconds();
            renderer->shutdown();
            if (!make_renderer()) return false;
            std::vector<uint16_t> texels;
            g_texture_ram.copy_all(texels);
            g_texture_ram.load_all(texels);
            for (const auto& [slot, i] : pictures) renderer->add_replacements({i});
            for (const auto& [slot, i] : overlays) renderer->add_overlays({i});
            if (drawn) {
                renderer->set_scene(&drawn->scene);
                show_2d(drawn->layers);
            }
            printf("[video] %d samples, in %.0f ms\n", g_opt.msaa, (qpc_seconds() - from) * 1000);
        } else {
            apply_picture_options(*renderer, g_opt);
        }
        return true;
    };
    if (!apply_settings(frontend.settings)) return report_fail("The settings could not be applied.");

    bool quit = false, pad_in_menu = false, told = false, redraw = true;
    SDL_JoystickID driving = 0;   // the gamepad that drives; 0: the touch screen
    int arcade_join = 1;   // 1: the run to SELECT GAME is still to start
    bool arcade_entered = false, play_waits = false, debug_waits = false, debug_given_up = false;
    auto open_pause = [&] {
        if (frontend.active() || g_boot_skip) return;
        frontend.open(Frontend::Screen::Pause);
        g_menu_open = g_hold = true;
    };
    int menu_draws = 0;
    double menu_ms = 0, menu_worst = 0;
    auto close_menu = [&] {
        if (menu_draws) printf("[menu] drawn %d times, %.1f ms each, %.0f at most\n", menu_draws, menu_ms / menu_draws, menu_worst);
        menu_draws = 0, menu_ms = menu_worst = 0;
        frontend.open(Frontend::Screen::None);
        ui.hide();
        g_menu_open = g_hold = false;
    };

    // One finger works the menus: a tap chooses, a slide moves a long list
    struct { bool on = false, slid = false; SDL_FingerID id = 0; float x0 = 0, y0 = 0, y = 0; } tap;
    auto menu_touch = [&](const SDL_TouchFingerEvent& f, Uint32 type, float w, float h) {
        const float x = f.x * w, y = f.y * h, row = 60.0f * MENU_SCALE * h / 1080.0f;
        if (type == SDL_EVENT_FINGER_DOWN && !tap.on) {
            tap = {true, false, f.fingerID, x, y, y};   // (nothing is chosen yet: the page would move under the finger)
        } else if (!tap.on || f.fingerID != tap.id) {
            return;
        } else if (type == SDL_EVENT_FINGER_MOTION) {
            if (std::hypot(x - tap.x0, y - tap.y0) > row * 0.6f) tap.slid = true;
            if (const int n = int((tap.y - y) / row); n && tap.slid) frontend.scroll(n), tap.y -= float(n) * row;
        } else {
            tap.on = false;
            if (type != SDL_EVENT_FINGER_UP || tap.slid) return;
            // (waiting for a gamepad's button: a tap anywhere stops that)
            if (frontend.wheel_prompt.on && frontend.wheel_prompt.choices.empty()) frontend.key(VK_ESCAPE);
            else frontend.click(int(x), int(y));
        }
    };

    MenuMusic& music = *new MenuMusic;   // never destroyed: the audio thread reads it to the end
    bool music_open = false;
    double music_at = qpc_seconds(), back_at = -10, notice_until = -1, rumble_until = 0, pace = 0;
    Frontend::Screen screen_was = Frontend::Screen::None;
    Vsync vsync;   // when images are due, and the size of their 3D (pacing.h)
    vsync.start(reinterpret_cast<SDL_Window*>(presenter.hwnd()));
    Pacer pacer;
    Lead lead;
    Motion motion;
    uint64_t due = 0;       // the refresh the next image is due at (0: whenever it is ready)
    float shown_t = 1;
    int presents = 0, second = 0;
    double from = 0, longest = 0, before = 0;
    uint64_t frames_from = 0;

    while (!quit && presenter.pump()) {
        if (presenter.device_lost()) return report_fail("The phone's graphics driver stopped.");
        int sw = 0, sh = 0;
        SDL_GetWindowSizeInPixels(reinterpret_cast<SDL_Window*>(presenter.hwnd()), &sw, &sh);
        const float aspect = sw > 0 && sh > 0 ? float(sw) / float(sh) : 16.0f / 9.0f;
        // The menus are drawn at the picture's size, not the screen's
        const int w = std::max(1, int(float(sw) * g_android_output + 0.5f)), h = std::max(1, int(float(sh) * g_android_output + 0.5f));
        vsync.window(reinterpret_cast<SDL_Window*>(presenter.hwnd()));
        g_wide_view = compute_layout(float(w), float(h), g_opt.max_aspect, g_opt.pixel_aspect).view_w / SCREEN_W;

        // ---- What the system sent ----
        std::vector<SDL_Event> events;
        {
            std::lock_guard<std::mutex> lock(g_events_mutex);
            events.swap(g_events);
        }
        for (const SDL_Event& e : events) {
            if (e.type == SDL_EVENT_QUIT) quit = true;
            else if (e.type == SDL_EVENT_KEY_DOWN) {
                const int vk = menu_key(e.key.key);
                if (!vk) continue;
                if (!frontend.active()) {
                    if (vk == VK_ESCAPE) open_pause();
                    continue;
                }
                pad_in_menu = false;
                if (vk == VK_ESCAPE && frontend.screen() == Frontend::Screen::Main && !frontend.starting) {
                    if (qpc_seconds() - back_at < 3) quit = true;
                    else toast("Back again to leave the game");
                    back_at = qpc_seconds();
                }
                frontend.key(vk);
            } else {
                const SDL_TouchFingerEvent& f = e.tfinger;
                if (e.type != SDL_EVENT_FINGER_DOWN && e.type != SDL_EVENT_FINGER_MOTION) touch.up(f.fingerID);
                if (frontend.active()) {
                    pad_in_menu = false;
                    menu_touch(f, e.type, float(w), float(h));
                } else if (e.type == SDL_EVENT_FINGER_DOWN) {
                    driving = 0;   // (the touch controls are back)
                    touch.attach(true);
                    touch.down(f.fingerID, f.x, f.y);
                } else if (e.type == SDL_EVENT_FINGER_MOTION) touch.move(f.fingerID, f.x, f.y);
            }
        }
        if (g_came_back.exchange(false)) {
            touch.release();
            tap.on = false;
            open_pause();
            g_hold = g_menu_open;
            redraw = true;
        }

        // ---- The game behind the menu (app.cpp's order) ----
        if (arcade_join && !g_boot_skip) {
            arcade_join = 0;
            arcade_entered = true;
            run_unseen(1);
        }
        if (g_game_over_menu.exchange(false)) {
            arcade_join = 0;
            play_waits = debug_waits = frontend.starting = false;
            frontend.open(Frontend::Screen::Main);
            g_menu_open = g_hold = true;
        }
        const bool busy = arcade_join || g_arcade_entry || g_boot_skip;
        if (debug_given_up && !busy) {
            debug_given_up = false;
            run_unseen(3);
        } else if (play_waits && !busy) {
            play_waits = debug_waits = frontend.starting = false;
            close_menu();
            if (!told && touch.attached()) toast("Slide on the left to steer. Tap the pause sign for the menu");
            told = true;
        }
        for (Frontend::Action a : frontend.take_actions()) {
            FrontendSettings& s = frontend.settings;
            switch (a) {
            case Frontend::Action::StartArcade:
                if (!arcade_entered) arcade_join = 1;
                if (!arcade_join && !g_arcade_entry && !g_boot_skip) {
                    close_menu();
                    break;
                }
                play_waits = frontend.starting = true;   // the menu stays until SELECT GAME is up behind it
                frontend.invalidate();
                break;
            case Frontend::Action::Resume: close_menu(); break;
            case Frontend::Action::StartDebug:   // QUICK RACE
                g_debug_jump = frontend.debug_choice;
                if (!arcade_entered) arcade_join = 1;
                else if (!g_arcade_entry) run_unseen(3);
                play_waits = debug_waits = frontend.starting = true;
                frontend.invalidate();
                break;
            case Frontend::Action::CancelPlay:
                if (debug_waits) debug_given_up = true;
                play_waits = debug_waits = frontend.starting = false;
                frontend.open(Frontend::Screen::Main);
                break;
            case Frontend::Action::QuitToMenu:
                arcade_join = 0;
                run_unseen(3);
                frontend.open(Frontend::Screen::Main);
                break;
            case Frontend::Action::Quit: quit = true; break;
            case Frontend::Action::WheelCancel: bind_listen_cancel(); break;
            case Frontend::Action::BindRow: bind_row_input(frontend.bind_row + 1, true); break;   // (+ 1: without DEVICE's row)
            case Frontend::Action::BindClear: bind_row_clear(frontend.bind_row + 1, true); break;
            case Frontend::Action::SettingsChanged:
                if (!apply_settings(s)) return report_fail("The setting could not be applied.");
                save_settings(s);
                redraw = true;
                break;
            default: break;
            }
        }
        g_debug_freeze_time = frontend.debug_time_frozen;

        // ---- Gamepads, and the fingers' own ----
        const bool racing = rd32(game_ram::SELECT_STEP) == 17;
        touch.update(aspect, !frontend.active() && !g_boot_skip, racing && rd32(game_ram::SELECT_GEARS) == 1);
        if (touch.take_pause()) open_pause();
        poll_keyboard(presenter.hwnd());
        if (const SDL_JoystickID used = pad_in_use()) driving = used;
        SDL_Gamepad* pad = driving ? SDL_GetGamepadFromID(driving) : nullptr;
        if (pad && !g_menu_open && !SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) {
            static constexpr float LEVEL[4] = {0, 0.45f, 0.75f, 1.0f};   // a gamepad with no motors: the phone's instead
            const float m = std::max(g_pad_motor[0].load(), 0.6f * g_pad_motor[1].load()) * LEVEL[std::clamp(g_pad_rumble, 0, 3)];
            if (m > 0.05f) phone_vibrate(m), rumble_until = qpc_seconds() + 0.06;
        }
        if (rumble_until > 0 && qpc_seconds() > rumble_until) phone_vibrate(0), rumble_until = 0;
        const char* driver = pad ? SDL_GetGamepadName(pad) : TouchControls::NAME;
        g_driving_pad = -1;
        for (int i = 0; i < Gamepads::MAX && driver && g_driving_pad < 0; i++)
            if (const PadState& p = g_pads.pad(i); p.connected && p.name == driver) g_driving_pad = i;
        if (poll_gamepads(presenter.hwnd())) {
            open_pause();
            pad_in_menu = pad != nullptr;
        }
        if (driving && !pad) driving = 0, open_pause();   // pulled out in the middle of a race
        touch.attach(!pad);
        if (g_pads.changed()) {
            std::wstring names;
            for (int i = 0; i < Gamepads::MAX; i++)
                if (const PadState& p = g_pads.pad(i); p.connected && p.name != TouchControls::NAME)
                    names += (names.empty() ? L"" : L", ") + wide(p.name);
            frontend.gamepads = names;
            frontend.invalidate();
        }
        for (PadKey k : g_pads.take_keys()) {
            static const int VK[] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_ESCAPE, 'Q', 'E', 'G'};
            if (!frontend.active()) break;
            const bool resume = frontend.screen() == Frontend::Screen::Pause;
            frontend.key(k == PadKey::Start ? (resume ? VK_ESCAPE : VK_RETURN) : VK[int(k)]);
            pad_in_menu = true;
        }
        press_update();
        if (frontend.active()) {
            if (frontend.pad_prompts != pad_in_menu) frontend.pad_prompts = pad_in_menu, frontend.invalidate();
            const int style = frontend.settings.button_prompts;
            const bool ps = style == 2 || (style == 0 && g_pads.menu_pad_playstation());
            if (frontend.pad_playstation != ps) {
                frontend.pad_playstation = ps;
                bind_set_playstation(ps);
                frontend.invalidate();
            }
            // OPTIONS > CONTROLS: the gamepad's buttons, the one being chosen, and the stick and triggers now
            std::vector<Frontend::WheelLine> lines;
            for (const WheelRow& r : bind_rows(true))
                lines.push_back({wide(r.group), wide(r.label), wide(r.value), wide(r.hint), r.fill, r.meter, r.live});
            lines.erase(lines.begin());   // (DEVICE: no keyboard to choose)
            bool moved = lines.size() != frontend.bind_lines.size();
            for (size_t i = 0; !moved && i < lines.size(); i++) moved = lines[i].live != frontend.bind_lines[i].live;
            if (lines != frontend.bind_lines) frontend.set_bind_lines(lines), frontend.invalidate();
            else if (moved && frontend.showing_controls()) frontend.bind_lines = lines, frontend.invalidate();
            const WheelPrompt p = bind_prompt();
            if (Frontend::WheelPromptView& view = frontend.wheel_prompt; p.on || view.on) {
                view = {};
                view.on = p.on;
                view.icon = int(p.icon);
                view.kicker = wide(p.kicker), view.title = wide(p.title), view.action = wide(p.action), view.hint = wide(p.hint);
                view.glyph = wide(p.glyph), view.moving = wide(p.moving), view.done = wide(p.done), view.note = wide(p.note);
                view.progress = p.progress, view.time_left = p.time_left, view.done_age = p.done_age;
                view.cancel_button = wide(p.cancel_button);
                frontend.invalidate();
            }
            Frontend::PadLive live;
            for (int i = 0; i < Gamepads::MAX && pad; i++)
                if (const PadState& s = g_pads.pad(i); s.connected) {
                    live.on = true;
                    if (std::fabs(s.raw_stick) > std::fabs(live.stick)) live.stick = s.raw_stick;
                    live.trigger = std::max(live.trigger, s.raw_trigger);
                }
            if (Frontend::PadLive& was = frontend.pad_live; frontend.showing_controls() &&
                (live.on != was.on || std::fabs(live.stick - was.stick) > 0.004f || std::fabs(live.trigger - was.trigger) > 0.004f))
                was = live, frontend.invalidate();
        } else {
            pad_in_menu = false;
            if (bind_listening()) bind_listen_cancel();
        }
        if (frontend.screen() != screen_was) {
            screen_was = frontend.screen();
            if (screen_was == Frontend::Screen::Records || screen_was == Frontend::Screen::Main) frontend.records = stats_view(), frontend.invalidate();
            touch.release();
            tap.on = false;
            redraw = true;
        }

        // ---- Sound of the menus ----
        if (!music_open && tune_ready) {
            music_open = true;
            if (music.open())
                g_audio.set_extra([](void* m, float* out, size_t frames, int channels, int rate) {
                    static_cast<MenuMusic*>(m)->mix(out, frames, channels, rate);
                }, &music);
        }
        const double now = qpc_seconds();
        music.update(frontend.active() && !frontend.over_game() && !frontend.splash() && !frontend.starting && frontend.settings.menu_music,
                     frontend.settings.music, now - music_at);
        music_at = now;

        // ---- The picture ----
        if (notices_on) {
            for (int i : stats_take_new_achievements()) {
                notices.push(achievement_table()[size_t(i)].name, achievement_table()[size_t(i)].text);
                notice_until = std::max(notice_until, now) + 8;
            }
            if (now > notice_until) toast_layer.hide();
            else if (notices.draw(w, h, now, notice_pixels)) toast_layer.set_image(notice_pixels.data(), uint32_t(w), uint32_t(h)), redraw = true;
        }
        const bool menu = frontend.active(), covered = menu && !frontend.over_game();
        if (const double t = qpc_seconds(); menu && frontend.draw(w, h, ui_pixels)) {
            const double ms = (qpc_seconds() - t) * 1000;
            menu_draws++, menu_ms += ms, menu_worst = std::max(menu_worst, ms);
            ui.set_image(ui_pixels.data(), uint32_t(w), uint32_t(h));
            redraw = true;
        }
        ui.set_motion(menu ? frontend.motion_backdrop() : -1);
        ui.set_freeze(menu && frontend.over_game() && frontend.pause_blur);
        // An image may be prepared while the last one is still drawn, but not the menus' and notices' (their buffers are single)
        const bool alone = menu || now <= notice_until + 0.1;
        auto present = [&](bool game) {
            presenter.frame([&](VkCommandBuffer cmd, VkImageView view, VkExtent2D extent) {
                if (game) renderer->record(cmd, view, extent);
                ui.record(cmd, view, extent);
                touch.record(cmd, view, extent);
                toast_layer.record(cmd, view, extent);
            });
            redraw = false;
        };
        if (menu || g_boot_skip) before = from = 0, due = 0, motion.stop();
        if (covered) {   // the menu over its own backdrop, which moves: 60 a second are plenty
            if (now < pace) {
                SDL_Delay(Uint32(std::clamp((pace - now) * 1000, 1.0, 8.0)));
                continue;
            }
            pace = std::max(pace + 1.0 / 60, now);
            android_wait_image(true);
            present(false);
            continue;
        }
        if (g_boot_skip) {   // (a run to SELECT GAME with no menu over it)
            android_wait_image(true);
            presenter.show_wait(nullptr, -1.0f);
            continue;
        }
        // MOTION SMOOTH: an image at every refresh it is due at, between two game frames; else each frame once
        // (not in the attract, as app.cpp)
        const bool smooth = g_opt.interp && !menu && !g_in_attract;
        const double refresh = vsync.period();
        double display = now;
        bool late = false;
        if (smooth) {
            const Vsync::Tick tick = vsync.wait(due, 0.002);   // (not longer: the gamepads and fingers are read in between)
            if (tick.n < due && now - tick.at < 0.1) continue;
            late = due && tick.n > due;
            due = tick.n + uint64_t(pacer.step()) + lead.skip();
            display = tick.at;
            if (tick.real) android_show_at(lead.show_at(tick.at, refresh));
        } else {
            due = 0;
            motion.stop();
        }
        const bool behind = android_wait_image(alone) > 0.0003;
        bool changed = redraw && drawn;
        const Preparer::Frames ready = prep.ready();
        const uint64_t newest_2d = prep.poll_2d();
        std::shared_ptr<Prepared> next;
        if (smooth) next = motion.next(ready, drawn, display);
        else if (!ready.empty() && ready.back() != drawn) next = ready.back();
        give_pictures();
        if (next) {
            changed = true;
            if (!smooth) late = drawn && next->serial > drawn->serial + 1;
            drawn_from = drawn ? drawn->state->vblank : ~0ull;
            renderer->set_scene(&next->scene);
            renderer->stage_scene();
            if (next->layers.frame != ~0ull) show_2d(next->layers);
            drawn = next;
        }
        // With no 3D frames coming, the newest 2D layers alone
        if (newest_2d != ~0ull && newest_2d != shown_2d && (ready.empty() || newest_2d > ready.back()->state->vblank + 4)) {
            prep.take_2d(newest_2d, own);
            flat.compose(own);
            give_pictures();
            show_2d(own);
            changed = true;
        }
        const float t = smooth && drawn ? motion.between(*drawn) : menu ? shown_t : 1.0f;
        if (t != shown_t && drawn) changed = true;
        if (!changed) {
            if (!smooth) SDL_Delay(menu ? 8 : 1);
            continue;
        }
        shown_t = t;
        renderer->set_interpolation(t);
        renderer->set_back_shift(drawn && shift_to == drawn->state->vblank && shift_from == drawn_from ? 1 - t : 0.0f);
        renderer->set_drawn_share(pacer.share());
        {   // SPEED BLUR, eased (app.cpp)
            static double last = 0;
            static float amount = 0;
            const float dt = float(std::min(now - last, 0.1));
            last = now;
            float t = 0, speed;
            const uint32_t bits = rd32(game_ram::SPEED);   // m/s
            memcpy(&speed, &bits, 4);
            if (g_opt.speed_blur > 0 && !menu && racing && std::isfinite(speed) && speed < 200.0f) t = std::clamp((speed - 20.0f) / 50.0f, 0.0f, 1.0f);
            amount += (t * t * (3.0f - 2.0f * t) - amount) * std::min(1.0f, dt / 0.4f);
            renderer->set_speed_blur(g_opt.speed_blur * amount);
        }
        int y0, y1;
        if (g_texture_ram.take_dirty(rows, y0, y1)) renderer->upload_texture_rows(rows, y0, y1);
        present(true);
        if (menu) continue;

        const double done = qpc_seconds();
        if (before > 0)
            pacer.image(late, behind, float((smooth ? refresh * pacer.step() : 1 / 57.5) * 1000), float(refresh * 1000));
        if (before > 0) longest = std::max(longest, done - before);
        for (const AndroidShown& s : android_shown()) lead.result(s.meant, s.actual, s.earliest, refresh);
        before = done;
        presents++;
        if (from == 0) from = done, presents = 0, longest = 0, frames_from = g_game_frames, presenter.take_timing();
        if (done - from >= 10) {   // every ten seconds, a line
            const VkPresenter::Timing t = presenter.take_timing();
            const double k = 1000.0 / std::max(1, t.frames);
            const float front = prep.front_ms.exchange(0), back = prep.back_ms.exchange(0);
            float gpu = 0;
            const std::string gpu_text = renderer->take_gpu_average(&gpu);
            char speed[120];
            snprintf(speed, sizeof speed, "V4   %.0f FPS   GAME %.0f   GPU %.1f MS   CPU %.0f + %.0f + %.1f MS   3D %.0f%%", presents / (done - from),
                     double(g_game_frames - frames_from) / (done - from), gpu, front, back, t.record * k, pacer.share() * 100);
            frontend.phone_speed = wide(speed);
            printf("[%4d s] picture %.1f fps, game %.1f, longest gap %.0f ms, make %.0f+%.0f ms, wait %.1f draw %.1f show %.1f ms, "
                   "%zu polygons, %.0f Hz / %d, %d%% on time (+%d), 3D size %.0f%%, %s, worst %s\n",
                   second += 10, presents / (done - from), double(g_game_frames - frames_from) / (done - from), longest * 1000,
                   front, back, t.gpu_wait * k, t.record * k, t.present * k,
                   drawn ? drawn->scene.polygons : size_t(0), 1 / refresh, smooth ? pacer.step() : 0, lead.shown ? lead.even * 100 / lead.shown : -1, lead.refreshes(), pacer.share() * 100,
                   gpu_text.c_str(), renderer->worst_gpu_frame().c_str());
            from = done, presents = 0, frames_from = g_game_frames, longest = 0, lead.even = lead.shown = 0;
        }
    }
    vkDeviceWaitIdle(presenter.device());
    touch.attach(false);
    phone_vibrate(0);
    g_hold = false;
    g_quit = true;   // the game stands still at its next frame, then its records are saved
    for (int i = 0; i < 200 && !g_parked; i++) SDL_Delay(5);
    backup_ram_save();
    stats_save();
    g_audio.stop();
    presenter.save_pipeline_cache();
    printf("%s\n", LOG_ENDED);
    report_copy();
    toast("Report copied: paste it to Claude if something was wrong");
    SDL_Delay(600);
    _exit(0);
}
