// Linux and Android: the mixer's output through SDL's audio (PipeWire, PulseAudio, ALSA, AAudio)
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "core/log.h"

namespace audio {

namespace {
std::atomic<bool> g_muted{false};
}  // namespace

void SetMuted(bool muted) { g_muted = muted; }

void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::thread([render] {
        SDL_AudioStream* s = nullptr;
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, int(kRate)};
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "480");
        if (SDL_InitSubSystem(SDL_INIT_AUDIO)) s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (!s) {
            LOGE("audio: no output, no sound: %s", SDL_GetError());
            return;
        }
        // the device tells when it takes some, instead of being asked every other millisecond
        SDL_Semaphore* taken = SDL_CreateSemaphore(0);
        SDL_SetAudioStreamGetCallback(
            s, [](void* sem, SDL_AudioStream*, int, int) { SDL_SignalSemaphore(static_cast<SDL_Semaphore*>(sem)); }, taken);
        SDL_ResumeAudioStreamDevice(s);
        LOGR("audio: %s", SDL_GetCurrentAudioDriver());
        // as the XAudio2 output: 30 ms queued, 10 more each time it runs dry, up to 100
        constexpr uint32_t kFrames = kRate / 100;
        constexpr int kBytes = int(kFrames * 8);
        constexpr int kMaxQueued = 10;
        int depth = 3;
        std::vector<float> b(kFrames * 2);
        for (bool started = false;;) {
            int queued = SDL_GetAudioStreamQueued(s) / kBytes;
            if (started && !queued && depth < kMaxQueued) {
                depth++;
                LOGI("audio: output starved, queueing %d ms", depth * 10);
            }
            if (queued >= depth) {
                SDL_WaitSemaphoreTimeout(taken, 5);
                continue;
            }
            render(b.data(), kFrames);
            if (g_muted) std::fill(b.begin(), b.end(), 0.0f);
            SDL_PutAudioStreamData(s, b.data(), kBytes);
            started = true;
        }
    }).detach();
}

}  // namespace audio
