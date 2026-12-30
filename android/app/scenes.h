// Android port: the game's frames made ready for the renderer, on two threads
// (app.cpp's preparation threads, smaller): the 3D scene and the 2D layers of
// the same vblank. For main.cpp alone.
#pragma once
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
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
#include "../../src/video/pack2d.h"
#include "../../src/video/r3d_renderer.h"
#include "../../src/video/text_hd.h"
#include "../../src/video/texture_pack.h"
#include "../../src/video/tilegen.h"

extern Options g_opt;

struct Layers2D {
    uint64_t frame = ~0ull;
    std::vector<uint8_t> vram = std::vector<uint8_t>(TILEGEN_SIZE);
    std::vector<uint32_t> back = std::vector<uint32_t>(BACK_W * SCREEN_H), front = std::vector<uint32_t>(SCREEN_W * SCREEN_H),
                          text_cells = std::vector<uint32_t>(TextHD::ROW_TEXELS * TextHD::ROWS),
                          sky_coords = std::vector<uint32_t>(TileGen::SKY_COORDS_W * TileGen::SKY_COORDS_H);   // (the back layers' scroll alone)
    int splits[3] = {0, 0, 0};
    bool hud_over_picture = false;
    float brightness = 1;
    uint64_t shift_from = ~0ull, shift_to = ~0ull;   // the 2D frames of the back layers' shift
};

// For compose_light.frag: what each 8x8 cell of the foreground holds, in the third byte (blue:
// B8G8R8A8) of its first texel, which nothing else uses: 1 pixels of its own, or of a neighbour
// next to it, or a letter; 2 pictures
inline void mark_cells(const uint32_t* front, uint32_t* cells) {
    constexpr int CX = TextHD::CELLS_X, CY = TextHD::CELLS_Y;
    uint8_t holds[CY][CX] = {};
    for (int y = 0; y < SCREEN_H; y++) {
        const uint32_t* row = front + size_t(y) * SCREEN_W;
        for (int cx = 0; cx < CX; cx++) {
            uint32_t any = 0;
            for (int x = std::max(cx * 8 - 1, 0); x < std::min(cx * 8 + 9, SCREEN_W); x++) any |= row[x];
            if (!any) continue;
            for (int cy = std::max(y - 1, 0) / 8; cy <= std::min(y + 1, SCREEN_H - 1) / 8; cy++) holds[cy][cx] = 1;
        }
    }
    const uint32_t* list = cells + size_t(CY) * TextHD::ROW_TEXELS;   // the pictures on screen (pack2d.h): rectangle in cells, then which
    for (uint32_t i = 0, n = list[0] >> 16 & 255; i < n; i++) {
        const uint32_t rect = list[1 + 2 * i];
        if ((list[2 + 2 * i] >> 8 & 255) > 127) continue;   // (below the 3D)
        for (uint32_t y = rect >> 8 & 255; y < std::min(rect >> 24, uint32_t(CY)); y++)
            for (uint32_t x = rect >> 16 & 255; x < std::min(rect & 255, uint32_t(CX)); x++) holds[y][x] |= 2;
    }
    for (int y = 0; y < CY; y++)
        for (int x = 0; x < CX; x++) {
            uint32_t& t = cells[size_t(y) * TextHD::ROW_TEXELS + size_t(x) * TextHD::CELL_TEXELS];
            t = (t & 0xFFFFFF00u) | holds[y][x] | uint32_t(t >> 24 != 0);
        }
}

// The 2D layers of a frame made for the renderer, with HD HUD's letters and
// pictures (app.cpp, compose_2d)
class Composer2D {
public:
    TextHD text;
    void start() {
        has_text_ = text.init("textures/text");
        Pack2D::set_ram_reader([](uint32_t addr) { return rd32(addr); });
        pack_.init("textures/2d", 1, 191);
        printf("[start] HD HUD: %s, %s\n", has_text_ ? "letters" : "no letters", pack_.empty() ? "no pictures" : "pictures");
    }
    std::vector<RgbaImage> take_pictures() {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::exchange(pictures_, {});
    }
    void drop(uint32_t slot) {
        std::lock_guard<std::mutex> lock(mutex_);
        pack_.drop_slot(slot);
    }
    void compose(Layers2D& out) {   // (frames in turn: the scroll's shift is from the one before)
        std::lock_guard<std::mutex> lock(mutex_);
        const bool hd = !g_opt.classic_hud, pictures = hd && !pack_.empty();
        if (pictures) pack_.load_in_background();
        if (!hd || !has_text_) std::fill(out.text_cells.begin(), out.text_cells.end(), 0u);
        TileGen::compose(out.vram.data(),
                         {.back = out.back.data(),
                          .front = out.front.data(),
                          .front_raw = pictures ? raw_.data() : nullptr,
                          .front_raw_top = pictures ? raw_top_.data() : nullptr,
                          .front_under = pictures ? under_.data() : nullptr,
                          .text_cells = hd && has_text_ ? out.text_cells.data() : nullptr,
                          .back_rows = rows_.data()},
                         hd && has_text_ ? &text : nullptr);
        uint32_t* shift = &out.sky_coords[(SCREEN_H + 1) * TileGen::SKY_COORDS_W];
        for (int y = 0; y < SCREEN_H; y++) {
            const int32_t *now = &rows_[size_t(3 * y)], *was = &rows_before_[size_t(3 * y)];
            const int dx = ((now[1] - was[1] + 256) & 511) - 256, dy = ((now[2] - was[2] + 256) & 511) - 256;
            const bool known = now[0] >= 0 && now[0] == was[0] && std::abs(dx) < 100 && std::abs(dy) < 100;
            shift[y] = known ? 0xFF0000FFu | uint32_t(dx + 128) << 16 | uint32_t(dy + 128) << 8 : 0;
        }
        out.shift_from = rows_frame_;
        out.shift_to = rows_frame_ = out.frame;
        rows_before_.swap(rows_);
        find_hud(out);
        if (pictures) {
            pack_.apply(out.front.data(), SCREEN_W, raw_.data(), raw_top_.data(), out.text_cells.data(), false, under_.data(),
                        out.back.data() + BACK_MARGIN, BACK_W);
            auto fresh = pack_.take_new_images();
            std::move(fresh.begin(), fresh.end(), std::back_inserter(pictures_));
        }
        mark_cells(out.front.data(), out.text_cells.data());
        int offset[3];
        TileGen::front_offset(out.vram.data(), offset);
        out.brightness = float(offset[0] + offset[1] + offset[2]) / (3 * 255.0f);
    }

private:
    // Where the race HUD's groups part, to go to the picture's corners (app.cpp, compose_2d)
    static void find_hud(Layers2D& out) {
        auto letter = [&](int x, int y) {
            return (out.text_cells[size_t((y / 8) * TextHD::ROW_TEXELS + (x / 8) * TextHD::CELL_TEXELS)] >> 24) != 0;
        };
        auto shows = [&](int x, int y) { return (out.front[size_t(y * SCREEN_W + x)] >> 24) != 0 || letter(x, y); };
        auto empty = [&](int x, int y0, int y1) {
            for (int y = y0; y < y1; y++)
                if (shows(x, y)) return false;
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
        auto count = [](auto& what, int x0, int x1, int y0, int y1) {
            int n = 0;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) n += what(x, y);
            return n;
        };
        const bool labels = count(shows, 16, 120, 18, 30) > 150;
        const bool hud = labels && (count(shows, 370, 480, 18, 30) > 150 ||
                                    (count(shows, 16, 120, 40, 50) > 150 && count(shows, 370, 480, 18, 30) < 20 &&
                                     count(shows, 150, 350, 0, 60) < 20 && count(shows, 356, 389, 350, 368) > 150));   // (the alternate HUD)
        out.hud_over_picture = count(letter, 16, 120, 18, 30) > 150 && count(letter, 370, 480, 18, 30) > 150;
        out.splits[0] = hud ? first(138, 214, 0, R3DRenderer::SR2_HUD_LEFT_ROWS) : 0;
        out.splits[1] = hud ? last(282, 362, 0, R3DRenderer::SR2_HUD_TOP_ROWS) : 0;
        out.splits[2] = hud ? first(232, 384, R3DRenderer::SR2_HUD_BOTTOM_ROW, SCREEN_H) : 0;
    }

    std::mutex mutex_;
    Pack2D pack_;
    bool has_text_ = false;
    std::vector<RgbaImage> pictures_;
    std::vector<uint32_t> raw_ = std::vector<uint32_t>(SCREEN_W * SCREEN_H), raw_top_ = raw_, under_ = raw_;
    std::vector<int32_t> rows_ = std::vector<int32_t>(SCREEN_H * 3), rows_before_ = std::vector<int32_t>(SCREEN_H * 3, -1);
    uint64_t rows_frame_ = ~0ull;
};

struct Prepared {
    std::shared_ptr<const R3DFrameState> state;
    R3DScene scene;
    Layers2D layers;
    uint64_t serial = 0;
    double ready_at = 0;
};

class Preparer {
public:
    using Frames = std::vector<std::shared_ptr<Prepared>>;
    Preparer(R3DSceneBuilder& b, TexturePack& pack, Composer2D& flat) : builder_(b), pack_(pack), flat_(flat), front_([this] { front(); }), back_([this] { back(); }) {}
    ~Preparer() {
        stop_ = true;
        g_r3d_cv.notify_all();
        cv_.notify_all();
        front_.join();
        back_.join();
    }
    Frames ready() {   // the last ones made, oldest first
        std::lock_guard<std::mutex> lock(ready_mutex_);
        return {ready_.begin(), ready_.end()};
    }
    std::vector<RgbaImage> take_pictures() {   // the 3D's own pictures the scenes use since the last call
        std::lock_guard<std::mutex> lock(ready_mutex_);
        return std::exchange(pictures_, {});
    }
    void drop(uint32_t slot) {   // the graphics chip had no room for it
        std::lock_guard<std::mutex> lock(ready_mutex_);
        dropped_.push_back(slot);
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
            if (p->layers.frame != ~0ull) layers = std::async(std::launch::async, [&] { flat_.compose(p->layers); });
            const uint32_t round = rd32(game_ram::G_ROUND);
            builder_.set_fov_widened(g_wide_applied);
            builder_.set_forest(round < 18 && round % 6 == 1, g_opt.sun, g_opt.shadows);
            builder_.set_view_wide(std::max(1.0f, g_wide_view.load()));
            std::vector<uint32_t> dropped;
            {
                std::lock_guard<std::mutex> lock(ready_mutex_);
                dropped.swap(dropped_);
            }
            for (uint32_t slot : dropped) pack_.drop_slot(slot);
            pack_.set_use_files(!g_opt.classic_liveries);
            pack_.set_unpaint_shadows(g_opt.shadows);   // (FOREST's road without the shadows painted on it)
            R3DSceneBuilder::Part& part = parts[serial % 3];
            builder_.build_front(*state, p->scene, part);
            auto pictures = pack_.take_new_images();
            if (RgbaImage read; pack_.take_loaded(read)) pictures.push_back(std::move(read));   // (one a frame: each takes a moment)
            if (!pictures.empty()) {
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
            h.p->ready_at = qpc_seconds();
            ready_.push_back(h.p);
            if (ready_.size() > 4) ready_.pop_front();
        }
    }

    R3DSceneBuilder& builder_;
    TexturePack& pack_;
    Composer2D& flat_;
    std::vector<RgbaImage> pictures_;
    std::vector<uint32_t> dropped_;
    std::atomic<bool> stop_{false};
    std::mutex handoff_mutex_, ready_mutex_, snaps_mutex_;
    std::condition_variable cv_;
    Handoff handoff_;
    std::deque<std::shared_ptr<Prepared>> ready_;
    Snap snaps_[4];
    size_t newest_ = 0;
    std::thread front_, back_;   // (last: they use all of the above)
};

// MOTION SMOOTH: which game frame an image shows, and how far from the one
// before it to it (app.cpp's main loop). The picture runs a frame and the
// frames' lateness behind the game, so the next one is always there in time
class Motion {
public:
    void stop() { on_ = false; }
    // The frame to go on to, for an image shown at `display` (none: the same one)
    std::shared_ptr<Prepared> next(const Preparer::Frames& ready, const std::shared_ptr<Prepared>& built, double display) {
        if (ready.empty()) return nullptr;
        const std::shared_ptr<Prepared>& newest = ready.back();
        if (newest->serial != seen_) {
            const double time = newest->state->time;
            if (seen_ && on_) {   // (the shorter of the last two: a frame left out is not the game's pace)
                const double interval = std::clamp(time - seen_time_, 1.0 / 240, 0.1);
                period_ = std::min(interval, last_interval_);
                last_interval_ = interval;
            }
            const double late = std::clamp(newest->ready_at - time, 0.0, 0.05);
            if (++count_ >= 120) count_ = 0, peak_[1] = std::exchange(peak_[0], 0);
            const double needed = std::max(peak_[0], peak_[1]);
            peak_[0] = std::max(peak_[0], late);
            lateness_ = late > lateness_ ? late + 0.0015 : std::max(lateness_ - (lateness_ > needed + 0.004 ? 0.0003 : 0.00003), late);
            seen_ = newest->serial;
            seen_time_ = time;
        }
        shown_ = display - lateness_ - period_ - 0.0005;
        std::shared_ptr<Prepared> to;
        if (!on_ || !built) {
            if (newest != built) to = newest;
        } else if (shown_ >= built->state->time) {
            for (const auto& p : ready) {
                if (p->serial <= built->serial) continue;
                to = p;
                if (p->state->time >= shown_) break;
            }
        }
        on_ = true;
        if (to && built) frame_ = std::clamp(to->state->time - built->state->time, 1.0 / 240, 0.1);
        return to;
    }
    float between(const Prepared& built) const {   // 0: the frame before, 1: this one
        return float(std::clamp((shown_ - built.state->time) / frame_ + 1.0, 0.0, 1.0));
    }

private:
    bool on_ = false;
    uint64_t seen_ = 0;
    double seen_time_ = 0, period_ = 1 / 57.5, last_interval_ = 1 / 57.5, frame_ = 1 / 57.5, lateness_ = 0, shown_ = 0, peak_[2] = {};
    int count_ = 0;
};
