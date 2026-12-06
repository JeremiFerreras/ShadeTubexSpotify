#pragma once
// Where the player's items play instead of this PC's audio engine (Player::setRemoteOutput; app/Casting: a cast device).
// The player stays the controller (queue, next / previous, resolving, the song cache, prefetch): it hands the output
// the same StreamSource it would give the engine, with the track for its metadata, and the output answers with the
// engine's events (state, end, gapless advance, errors; tags as given). UI thread only, except that the events may be
// fired from any thread (the player posts them to the UI thread, as the engine's).
//
// What the engine does to the sound (equalizer, loudness normalisation, limiter, crossfade, speed) doesn't reach a
// remote output: StreamSource::gainDb / crossfadeMs / speed are ignored there.
#include "audio/AudioEngine.h"
#include "catalog/Models.h"

#include <cstdint>
#include <functional>

namespace st::player {

class RemoteOutput {
public:
    virtual ~RemoteOutput() = default;

    // Set once by the player before anything else.
    virtual void setEvents(audio::EngineEvents events) = 0;

    // Optional metadata feed for outputs whose own service may choose the next track (Spotify Autoplay, Connect).
    // The player marshals this callback onto its UI thread and mirrors the externally selected item in its queue.
    virtual void setTrackChangedHandler(std::function<void(const catalog::Track&, uint64_t)> handler) {
        (void)handler;
    }
    virtual void setPlaybackModesChangedHandler(std::function<void(bool, int)> handler) { (void)handler; }
    virtual bool handlesAutoplay() const { return false; }
    virtual void setShuffle(bool enabled) { (void)enabled; }
    // Player::RepeatMode values are passed as 0=Off, 1=All/Context, 2=One/Track.
    virtual void setRepeatMode(int mode) { (void)mode; }
    virtual void addToQueue(const catalog::Track& track) { (void)track; }
    // Skip through the service's own playback context when it owns Autoplay / recommendations.
    virtual void skipNext() {}
    virtual void skipPrevious() {}

    // Starts `source` (its tag identifies it) at `startMs`, playing or paused. A live source is a station (no seeking,
    // no end). Replaces what played.
    virtual void open(const audio::StreamSource& source, const catalog::Track& track, int64_t startMs, bool autoplay) = 0;
    // The next item, for a gapless move where the device can (onEnded(finished, next) then); otherwise it opens it
    // early, so open() with the same tag starts quickly.
    virtual void preload(const audio::StreamSource& source, const catalog::Track& track) = 0;
    virtual void clearPreload() = 0;
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void stop() = 0;   // nothing loaded afterwards (currentTag() 0)
    virtual void seek(int64_t ms) = 0;

    virtual void setVolume(float v) = 0;   // 0..1, the device's own volume
    virtual float volume() const = 0;

    virtual uint64_t currentTag() const = 0;
    virtual int64_t positionMs() const = 0;
    virtual int64_t durationMs() const = 0;    // 0 = unknown
    // Optional tap of the audio rendered by this output, oldest sample first. Outputs without a tap return false.
    virtual bool waveform(float* samples, int count, audio::AudioEngine::WaveInfo* info = nullptr) const {
        (void)samples;
        (void)count;
        (void)info;
        return false;
    }
    // Notify an output that its visualizer is open; implementations may start an optional capture tap.
    virtual void setVisualizerCaptureEnabled(bool enabled) { (void)enabled; }
    virtual audio::AudioEngine::Clock clock() const = 0;
    // The device plays WebM / Opus (YouTube's high quality stream) as it is. False: the player asks for AAC, which every
    // device takes without a transcode.
    virtual bool acceptsWebm() const = 0;
    // True when open() needs a resolved media stream. Spotify Desktop opens the track URI itself.
    virtual bool requiresStream() const { return true; }
};

} // namespace st::player
