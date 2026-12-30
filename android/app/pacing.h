// Android port: when an image is due, and how large its 3D is drawn. A 120 Hz
// screen gets one for every refresh where the phone can, else one for every
// second refresh; where not even those come in time the 3D shrinks a little
// (R3DRenderer::set_drawn_share). For main.cpp alone.
//
// Only images that really came late count, not the graphics chip's time alone:
// a phone slows its chip down as long as the images are on time, so that they
// always seem to take nearly all there is.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>

struct SDL_Window;

// The screen's refreshes (vsync.cpp): Android's own signal, or a clock at the screen's rate
class Vsync {
public:
    struct Tick { uint64_t n = 0; double at = 0; bool real = false; };   // a refresh, numbered, and when (qpc_seconds); real: Android said so
    void start(SDL_Window* window);
    // The newest refresh: number n or later, or whichever there is after so many seconds
    Tick wait(uint64_t n, double seconds);
    double period();
    void window(SDL_Window* window);   // every loop: asks a new surface for 120 Hz

private:
    static void on_refresh(int64_t nanoseconds, void* self);
    void signal(double at);
    void run();
    std::mutex mutex_;
    std::condition_variable cv_;
    Tick last_;
    double period_ = 1.0 / 60;
    int strange_ = 0;
    bool signalled_ = false;
    void *window_ = nullptr, *choreographer_ = nullptr;
    void (*post_)(void*, void (*)(int64_t, void*), void*) = nullptr;
};

class Pacer {
public:
    int step() const { return step_; }        // refreshes an image is shown for
    float share() const { return share_; }    // of the 3D's size

    // After each image: did it come late, had the graphics chip still been busy with
    // the one before, the time there is for one and between the screen's refreshes (ms)
    void image(bool late, bool chip, float room_ms, float refresh_ms) {
        const bool fast = refresh_ms < 11.0f;   // (60 or 90 Hz: every refresh)
        if (!fast) step_ = 1;
        else if (!fast_) step_ = 2;
        fast_ = fast;
        images_++, late_ += late, chip_ += late && chip;
        if (images_ < (trying_ ? 10 : 30)) return;
        const float seconds = float(images_) * room_ms / 1000;
        const int late_ones = std::exchange(late_, 0), chips = std::exchange(chip_, 0);
        const bool on_time = late_ones * 60 <= images_;
        images_ = 0;
        // (one late image in sixty is let be: it takes several near each other, or one now and then for long)
        trouble_ = std::max(trouble_ + float(late_ones) - (trying_ ? 0.0f : 0.5f), 0.0f);
        chip_trouble_ = trouble_ > 0 ? std::max(chip_trouble_ + float(chips) - 0.5f, 0.0f) : 0;
        calm_ = on_time ? calm_ + seconds : 0;
        steady_ += seconds;
        if (trouble_ >= 3) {
            if (fast && step_ == 1) {   // not every refresh, then; tried again, later each time
                step_ = 2;
                every_wait_ = std::min(every_wait_ * 4, 900.0f);
            } else if (chip_trouble_ >= 2 && share_ > SMALLEST) {   // (else it is not the graphics chip's doing)
                if (grew_) size_wait_ = std::min(size_wait_ * 2, 120.0f);   // it had just been made larger: too soon
                share_ = std::max(share_ - (chips * 3 > 30 ? 0.10f : 0.05f), SMALLEST);
            }
            trying_ = grew_ = false;
            trouble_ = chip_trouble_ = calm_ = steady_ = 0;
            return;
        }
        if (trying_ && calm_ > 1) trying_ = false;
        if (grew_ && calm_ > 3) grew_ = false;
        if (share_ < 1 && calm_ > size_wait_) {
            share_ = std::min(share_ + 0.05f, 1.0f);
            grew_ = true;
            calm_ = 0;
        } else if (share_ >= 1 && fast && step_ == 2 && calm_ > every_wait_) {
            // (only trying tells: the chip runs slower as long as it is in time)
            step_ = 1;
            trying_ = true;
            calm_ = trouble_ = 0;
        }
        if (steady_ > 60) size_wait_ = std::max(size_wait_ * 0.5f, 4.0f), steady_ = 0;
    }

private:
    static constexpr float SMALLEST = 0.6f;
    int step_ = 1, images_ = 0, late_ = 0, chip_ = 0;
    bool fast_ = false, grew_ = false, trying_ = false;
    float share_ = 1;
    float trouble_ = 0, chip_trouble_ = 0;       // late images of late, and those the graphics chip was behind
    float calm_ = 0, steady_ = 0;                // seconds on time, seconds since a change for less
    float size_wait_ = 4, every_wait_ = 15;      // seconds on time before the 3D grows, before every refresh is tried
};

// Which refresh an image is meant to be on the screen at (android_show_at): as
// soon after its own as nearly all of them can make, since the delay is felt in
// the steering. Without it an image done a little sooner or later than the
// others was shown a refresh off
class Lead {
public:
    int refreshes() const { return lead_; }
    int even = 0, shown = 0;   // images shown when they were meant to be, of all (the report)

    // The time to ask for: halfway between two of the screen's refreshes, which
    // come some time after Android's signal (it is measured)
    double show_at(double tick, double refresh) {
        const double at = tick + (lead_ - before_) * refresh;
        asked_[next_++ % 16] = {at, lead_};
        return at;
    }

    // To leave out a refresh, once: then the images waiting for others catch up
    bool skip() { return std::exchange(skip_, false); }

    // What became of an image: when it was meant to be shown, when it was, and when it could have been
    void result(double meant, double actual, double earliest, double refresh) {
        const Asked* image = nullptr;
        for (const Asked& a : asked_)
            if (std::fabs(a.at - meant) < 1e-6) image = &a;
        if (!image) return;
        const double part = (actual - meant) / refresh;
        shown++, even += part <= 1;
        before_ = std::clamp(before_ + 0.02 * (0.5 - (part - std::floor(part))), 0.0, 1.0);
        if (earliest <= 0 || earliest > actual) earliest = actual;
        needed_[count_++ % LONG] = image->lead + int(std::lround((earliest - meant) / refresh - 0.5));
        // With an image for every refresh, some that had to wait for others make all after them wait
        behind_ = part > 1 && earliest < actual - 0.5 * refresh ? behind_ + 1 : std::min(behind_, 0);
        if (behind_ >= 30) skip_ = true, behind_ = -30;
        if (behind_ < 0) behind_++;
        if (over(lead_, SHORT) >= 3) {   // three of the last sixty came too late
            while (lead_ < 5 && over(lead_, SHORT) >= 3) lead_++;
        } else if (lead_ > 1 && count_ >= LONG && count_ % SHORT == 0 && over(lead_ - 1, LONG) <= 2) {
            lead_--;
        }
    }

private:
    static constexpr unsigned SHORT = 60, LONG = 240;
    struct Asked { double at = 0; int lead = 0; };
    int over(int lead, unsigned images) const {   // how many of the last ones needed more
        int n = 0;
        for (unsigned i = 1; i <= std::min(images, count_); i++) n += needed_[(count_ - i) % LONG] > lead;
        return n;
    }
    Asked asked_[16];
    int needed_[LONG] = {}, lead_ = 2;
    unsigned next_ = 0, count_ = 0;
    double before_ = 0.5;
    int behind_ = 0;
    bool skip_ = false;
};
