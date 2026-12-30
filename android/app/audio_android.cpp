// Android port: AudioOut (src/audio/audio_out.h) over SDL, in place of
// audio_out.cpp (WASAPI). A thread keeps about 40 ms queued. And the one
// sound Windows plays by itself there, the achievements' chime.
#include <SDL3/SDL.h>

#include <chrono>
#include <cstdio>
#include <vector>

#include "../../src/audio/audio_out.h"
#include <mmsystem.h>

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
        const auto wanted = AudioStream::Speakers(speakers_.load());   // (two channels, whatever is asked)
        stream_.pull(samples.data(), block, wanted == AudioStream::Speakers::Surround ? AudioStream::Speakers::Stereo : wanted);
        if (Extra extra = extra_.load()) extra(extra_user_.load(), samples.data(), block, channels, rate);
        if (!SDL_PutAudioStreamData(out, samples.data(), int(samples.size() * sizeof(float)))) break;
    }
    SDL_DestroyAudioStream(out);
    return !running_;
}

BOOL PlaySoundW(LPCWSTR wav, HINSTANCE, DWORD) {
    static SDL_AudioStream* out = nullptr;
    if (out) SDL_ClearAudioStream(out);
    if (!wav) return TRUE;
    const auto* bytes = reinterpret_cast<const Uint8*>(wav);   // (WAV in memory: its length is in its head)
    const size_t size = 8 + size_t(bytes[4] | bytes[5] << 8 | bytes[6] << 16 | bytes[7] << 24);
    SDL_AudioSpec spec;
    Uint8* samples = nullptr;
    Uint32 length = 0;
    if (!SDL_LoadWAV_IO(SDL_IOFromConstMem(bytes, size), true, &spec, &samples, &length)) return FALSE;
    if (!out) out = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (out) SDL_PutAudioStreamData(out, samples, int(length)), SDL_ResumeAudioStreamDevice(out);
    SDL_free(samples);
    return out != nullptr;
}
