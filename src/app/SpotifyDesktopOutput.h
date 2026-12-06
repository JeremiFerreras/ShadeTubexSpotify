#pragma once

// Playback on the official Spotify Desktop client. The app owns the queue and metadata;
// Spotify owns decoding and the actual audio output. This backend intentionally does not
// resolve a YouTube stream.
#include "audio/Spectrum.h"
#include "player/RemoteOutput.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <deque>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

namespace st::app {

class SpotifyDesktopOutput final : public player::RemoteOutput {
public:
    explicit SpotifyDesktopOutput(float initialVolume = 1.f);
    ~SpotifyDesktopOutput() override;

    SpotifyDesktopOutput(const SpotifyDesktopOutput&) = delete;
    SpotifyDesktopOutput& operator=(const SpotifyDesktopOutput&) = delete;

    void setEvents(audio::EngineEvents events) override;
    void setTrackChangedHandler(std::function<void(const catalog::Track&, uint64_t)> handler) override;
    void setPlaybackModesChangedHandler(std::function<void(bool, int)> handler) override;
    bool handlesAutoplay() const override { return true; }
    void setShuffle(bool enabled) override;
    void setRepeatMode(int mode) override;
    void skipNext() override;
    void skipPrevious() override;
    void open(const audio::StreamSource& source, const catalog::Track& track, int64_t startMs, bool autoplay) override;
    void preload(const audio::StreamSource& source, const catalog::Track& track) override;
    void clearPreload() override;
    void play() override;
    void pause() override;
    void stop() override;
    void seek(int64_t ms) override;
    void setVolume(float volume) override;
    float volume() const override;

    uint64_t currentTag() const override;
    int64_t positionMs() const override;
    int64_t durationMs() const override;
    audio::AudioEngine::Clock clock() const override;
    bool waveform(float* samples, int count, audio::AudioEngine::WaveInfo* info = nullptr) const override;
    void setVisualizerCaptureEnabled(bool enabled) override;
    bool acceptsWebm() const override { return false; }

    // Unlike a cast receiver, Spotify resolves the Spotify URI itself. The Player must not
    // call MatchService or prefetch a YouTube stream for this output.
    bool requiresStream() const override { return false; }

private:
    enum class CommandType { Play, Pause, Next, Previous, Seek };
    struct Command {
        CommandType type = CommandType::Play;
        int64_t positionMs = 0;
    };
    struct Request {
        uint64_t generation = 0;
        uint64_t tag = 0;
        std::string uri;
        std::string title;
        std::string artist;
        std::string album;
        int64_t durationMs = 0;
        int64_t startMs = 0;
        bool autoplay = true;
        std::chrono::steady_clock::time_point openedAt;
    };

    void run(std::stop_token stop);
    void setLoopbackCaptureActive(bool enabled);
    void captureVisualizerAudio(std::stop_token stop);
    void enqueue(Command command);
    void emitState(audio::State state, uint64_t tag);
    void emitEnded(uint64_t tag);
    void emitError(uint64_t tag, const std::string& message);
    void emitTrackChanged(catalog::Track track, uint64_t tag);
    void emitPlaybackModesChanged(bool shuffle, int repeatMode);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable shutdownCondition_;
    std::condition_variable windowHideWake_;
    std::deque<Command> commands_;
    std::optional<Request> request_;
    audio::EngineEvents events_;
    std::function<void(const catalog::Track&, uint64_t)> trackChangedHandler_;
    std::function<void(bool, int)> playbackModesChangedHandler_;
    std::atomic<uint64_t> playbackModesHandlerGeneration_{0};
    // The worker can discover a running Spotify session before Player installs its callbacks.
    // Re-emit the current passive session after either callback is registered.
    std::atomic<uint64_t> callbackGeneration_{0};
    std::jthread worker_;
    std::jthread windowHider_; // hides Spotify windows without waiting for the media-session worker
    audio::Spectrum visualizerSpectrum_;
    std::atomic<int64_t> visualizerLastSampleMs_{0};
    std::jthread visualizerCaptureWorker_;
    std::atomic<bool> visualizerCaptureRequested_{false};
    std::atomic<uint64_t> visualizerRequestGeneration_{0};
    std::atomic<bool> visualizerCaptureEnabled_{false};

    std::atomic<uint64_t> tag_{0};
    std::atomic<int64_t> positionBaseMs_{0};
    std::atomic<int64_t> durationMs_{0};
    std::atomic<float> volume_{1.f};
    std::atomic<bool> playing_{false};
    // Grace deadline used for faster window-hiding polls after startup or Spotify URI activation.
    std::atomic<uint64_t> hideWindowsUntilMs_{0};
    std::atomic<uint64_t> hideWakeGeneration_{0};
    std::chrono::steady_clock::time_point positionAt_{};
    bool volumeDirty_ = true;
    bool shutdownRequested_ = false;
    bool shutdownComplete_ = false;
    uint64_t nextGeneration_ = 0;
    std::atomic<int> lastPublishedState_{-1};
    std::atomic<bool> shuffleEnabled_{false};
    std::atomic<int> repeatMode_{0}; // Player::RepeatMode: 0=Off, 1=All, 2=One
    std::atomic<uint64_t> modesGeneration_{0}; // preserve Spotify's native settings on startup
};

} // namespace st::app
