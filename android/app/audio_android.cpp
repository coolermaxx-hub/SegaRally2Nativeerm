// Android port: AudioOut (src/audio/audio_out.h) over SDL, in place of
// audio_out.cpp (WASAPI). A thread keeps about 40 ms queued.
#include <SDL3/SDL.h>

#include <chrono>
#include <cstdio>
#include <vector>

#include "../../src/audio/audio_out.h"

bool AudioOut::start() {
    if (running_.exchange(true)) return true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void AudioOut::stop() {
    running_ = false;
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
}

void AudioOut::run() {
    while (running_ && !play_default_device()) std::this_thread::sleep_for(std::chrono::seconds(1));
}

bool AudioOut::play_default_device() {
    constexpr int rate = 48000, channels = 2, block = 480;
    const SDL_AudioSpec spec{SDL_AUDIO_F32, channels, rate};
    SDL_AudioStream* out = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!out) return printf("[sound] no output: %s\n", SDL_GetError()), false;
    printf("[sound] output open\n");
    stream_.set_output_rate(rate);
    SDL_ResumeAudioStreamDevice(out);
    std::vector<float> samples(block * channels);
    while (running_) {
        if (SDL_GetAudioStreamQueued(out) >= int(rate / 25 * channels * sizeof(float))) {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }
        stream_.pull(samples.data(), block);
        if (!SDL_PutAudioStreamData(out, samples.data(), int(samples.size() * sizeof(float)))) break;
    }
    SDL_DestroyAudioStream(out);
    return !running_;
}
