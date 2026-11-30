#pragma once
#include <cstdint>
#include <functional>

namespace audio {

constexpr uint32_t kRate = 48000;

// the platform output pulls interleaved stereo float frames from render
void StartOutput(std::function<void(float* out, uint32_t frames)> render);
// silences the output while true (the pause menu); the mixer keeps running so nothing it times drifts
void SetMuted(bool muted);

}  // namespace audio
