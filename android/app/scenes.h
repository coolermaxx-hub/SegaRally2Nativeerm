// Android port: the game's frames made ready for the renderer, on two threads
// (app.cpp's preparation threads, smaller): the 3D scene and the 2D layers of
// the same vblank. For main.cpp alone.
#pragma once
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/common/clock.h"
#include "../../src/runtime/game_ram.h"
#include "../../src/runtime/options.h"
#include "../../src/runtime/ppc_rt.h"
#include "../../src/runtime/runtime.h"
#include "../../src/video/r3d_renderer.h"
#include "../../src/video/texture_pack.h"
#include "../../src/video/tilegen.h"

extern Options g_opt;

struct Layers2D {
    uint64_t frame = ~0ull;
    std::vector<uint8_t> vram = std::vector<uint8_t>(TILEGEN_SIZE);
    std::vector<uint32_t> back = std::vector<uint32_t>(BACK_W * SCREEN_H), front = std::vector<uint32_t>(SCREEN_W * SCREEN_H);
    int splits[3] = {0, 0, 0};
    float brightness = 1;
};

inline void compose_2d(Layers2D& out) {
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
    Preparer(R3DSceneBuilder& b, TexturePack& own) : builder_(b), own_(own), front_([this] { front(); }), back_([this] { back(); }) {}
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
    std::vector<RgbaImage> take_pictures() {   // pictures of the port's own the scenes use since the last call
        std::lock_guard<std::mutex> lock(ready_mutex_);
        return std::exchange(pictures_, {});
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
            if (auto pictures = own_.take_new_images(); !pictures.empty()) {
                std::lock_guard<std::mutex> lock(ready_mutex_);
                std::move(pictures.begin(), pictures.end(), std::back_inserter(pictures_));
            }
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
    TexturePack& own_;
    std::vector<RgbaImage> pictures_;
    std::atomic<bool> stop_{false};
    std::mutex handoff_mutex_, ready_mutex_, snaps_mutex_;
    std::condition_variable cv_;
    Handoff handoff_;
    std::shared_ptr<Prepared> ready_;
    Snap snaps_[4];
    size_t newest_ = 0;
    std::thread front_, back_;   // (last: they use all of the above)
};

