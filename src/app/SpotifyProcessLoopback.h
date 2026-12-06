#pragma once

// Windows process-loopback capture for the official Spotify Desktop process tree.
// The captured samples feed the same analyser input used by ShadeTube's built-in audio engine.
#include "audio/AudioEngine.h"

#include <cstdint>
#include <memory>

namespace st::app {

class SpotifyProcessLoopback {
public:
    SpotifyProcessLoopback();
    ~SpotifyProcessLoopback();

    SpotifyProcessLoopback(const SpotifyProcessLoopback&) = delete;
    SpotifyProcessLoopback& operator=(const SpotifyProcessLoopback&) = delete;

    // Zero stops capture. The worker starts/stops asynchronously when the target changes.
    void setTargetProcess(uint32_t processId) noexcept;

    // Returns false (and clears the output) when Spotify is not being captured/playing.
    bool waveform(float* samples, int count, audio::AudioEngine::WaveInfo* info = nullptr) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace st::app
