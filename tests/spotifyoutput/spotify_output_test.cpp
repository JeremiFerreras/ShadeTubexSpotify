// Offline contract tests for Player + a Spotify-like RemoteOutput.
// These tests do not start Spotify, open a GSMTC session, or require an audio device.
#include "../TestEnv.h"

#include "core/Dispatcher.h"
#include "core/Settings.h"
#include "player/Player.h"
#include "player/RemoteOutput.h"
#include "youtube/MatchService.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using st::catalog::Track;
using st::player::Player;
using st::player::RemoteOutput;
using st::player::Status;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                                                       \
    do {                                                                                                        \
        if (condition) {                                                                                        \
            std::printf("  ok    %s\n", #condition);                                                            \
        } else {                                                                                                \
            std::printf("  FAIL  %s (line %d)\n", #condition, __LINE__);                                        \
            ++g_failures;                                                                                       \
        }                                                                                                       \
    } while (false)

struct OpenCall {
    std::string id;
    std::string uri;
    std::string streamUrl;
    uint64_t tag = 0;
    int64_t startMs = 0;
    bool autoplay = false;
};

class FakeSpotifyOutput final : public RemoteOutput {
public:
    void setEvents(st::audio::EngineEvents events) override { events_ = std::move(events); }
    void setTrackChangedHandler(std::function<void(const Track&, uint64_t)> handler) override {
        trackChangedHandler_ = std::move(handler);
    }
    void setPlaybackModesChangedHandler(std::function<void(bool, int)> handler) override {
        playbackModesChangedHandler_ = std::move(handler);
    }
    bool handlesAutoplay() const override { return true; }
    void setShuffle(bool enabled) override { shuffleEnabled = enabled; }
    void setRepeatMode(int mode) override { repeatMode = mode; }
    void addToQueue(const Track& track) override { addedToSpotifyQueue.push_back(track.id); }
    void skipNext() override { ++skipNextCalls; }
    void skipPrevious() override { ++skipPreviousCalls; }

    void open(const st::audio::StreamSource& source, const Track& track, int64_t startMs, bool autoplay) override {
        const std::string uri = track.spotifyUri.empty() ? track.id : track.spotifyUri;
        opened.push_back({track.id, uri, source.url, source.tag, startMs, autoplay});
        tag_ = source.tag;
        positionMs_ = std::max<int64_t>(0, startMs);
        durationMs_ = std::max<int64_t>(track.durationMs, source.durationMsHint);
        playing_ = autoplay;
        emitState(st::audio::State::Loading, tag_);
        emitState(autoplay ? st::audio::State::Playing : st::audio::State::Paused, tag_);
    }

    void preload(const st::audio::StreamSource&, const Track&) override { ++preloadCalls; }
    void clearPreload() override { ++clearPreloadCalls; }
    void play() override {
        ++playCalls;
        playing_ = true;
        emitState(st::audio::State::Playing, tag_);
    }
    void pause() override {
        ++pauseCalls;
        playing_ = false;
        emitState(st::audio::State::Paused, tag_);
    }
    void stop() override {
        const uint64_t oldTag = tag_;
        tag_ = 0;
        positionMs_ = 0;
        durationMs_ = 0;
        playing_ = false;
        emitState(st::audio::State::Idle, oldTag);
    }
    void seek(int64_t ms) override {
        ++seekCalls;
        positionMs_ = std::max<int64_t>(0, ms);
    }
    void setVolume(float value) override { volume_ = std::clamp(value, 0.f, 1.f); }
    float volume() const override { return volume_; }

    uint64_t currentTag() const override { return tag_; }
    int64_t positionMs() const override { return positionMs_; }
    int64_t durationMs() const override { return durationMs_; }
    st::audio::AudioEngine::Clock clock() const override {
        st::audio::AudioEngine::Clock result;
        result.tag = useClockOverride ? clockTagOverride : tag_;
        result.posMs = static_cast<double>(useClockOverride ? clockPositionOverride : positionMs_);
        result.atMs = st::audio::AudioEngine::qpcNowMs();
        result.rate = playing_ ? 1.0 : 0.0;
        return result;
    }
    bool acceptsWebm() const override { return false; }
    bool requiresStream() const override { return false; }
    void setVisualizerCaptureEnabled(bool enabled) override { visualizerCaptureEnabled = enabled; }
    bool waveform(float* samples, int count, st::audio::AudioEngine::WaveInfo* info = nullptr) const override {
        if (!waveformAvailable || !samples || count <= 0) {
            if (samples && count > 0) std::fill(samples, samples + count, 0.f);
            if (info) *info = {};
            return false;
        }
        std::fill(samples, samples + count, waveformValue);
        if (info) *info = {48000, waveformPosition};
        return true;
    }

    void finishCurrent() {
        const uint64_t finished = tag_;
        positionMs_ = durationMs_;
        playing_ = false;
        if (events_.onEnded && finished) events_.onEnded(finished, 0);
    }

    void failTag(uint64_t tag) {
        if (events_.onError && tag)
            events_.onError(st::audio::ErrorKind::Other, "simulated remote failure", tag);
    }
    void reportTrackChanged(const Track& track) {
        if (trackChangedHandler_ && tag_) trackChangedHandler_(track, tag_);
    }
    void reportPassivePlayback(const Track& track, uint64_t tag, int64_t positionMs) {
        tag_ = tag;
        positionMs_ = std::max<int64_t>(0, positionMs);
        durationMs_ = std::max<int64_t>(track.durationMs, 0);
        playing_ = true;
        if (trackChangedHandler_) trackChangedHandler_(track, tag_);
        emitState(st::audio::State::Playing, tag_);
    }
    void reportPassiveTrackChanged(const Track& track) {
        if (trackChangedHandler_ && tag_) trackChangedHandler_(track, tag_);
        if (tag_) emitState(playing_ ? st::audio::State::Playing : st::audio::State::Paused, tag_);
    }
    void reportPassiveState(st::audio::State state) {
        playing_ = state == st::audio::State::Playing;
        emitState(state, tag_);
    }
    void reportPlaybackModes(bool shuffle, int repeat) {
        if (playbackModesChangedHandler_) playbackModesChangedHandler_(shuffle, repeat);
    }

    std::vector<OpenCall> opened;
    int preloadCalls = 0;
    int clearPreloadCalls = 0;
    int playCalls = 0;
    int pauseCalls = 0;
    int seekCalls = 0;
    int skipNextCalls = 0;
    int skipPreviousCalls = 0;
    bool shuffleEnabled = false;
    int repeatMode = 0;
    bool waveformAvailable = false;
    bool visualizerCaptureEnabled = false;
    float waveformValue = 0.25f;
    uint64_t waveformPosition = 4096;
    bool useClockOverride = false;
    uint64_t clockTagOverride = 0;
    int64_t clockPositionOverride = 0;
    std::vector<std::string> addedToSpotifyQueue;

private:
    void emitState(st::audio::State state, uint64_t tag) {
        if (events_.onState && tag) events_.onState(state, tag);
    }

    st::audio::EngineEvents events_;
    std::function<void(const Track&, uint64_t)> trackChangedHandler_;
    std::function<void(bool, int)> playbackModesChangedHandler_;
    uint64_t tag_ = 0;
    int64_t positionMs_ = 0;
    int64_t durationMs_ = 0;
    float volume_ = 0.7f;
    bool playing_ = false;
};

Track spotifyTrack(const std::string& id, const std::string& name) {
    Track result;
    result.id = id;
    result.spotifyUri = id;
    result.name = name;
    result.artists = {{"spotify:artist:4V8Sr092TqfHkfAA5fXXqG", "Test Artist"}};
    result.durationMs = 1200; // short on purpose: the remote output must still never prefetch a stream
    return result;
}

void drainUi(unsigned ms = 40) { st::Dispatcher::pump(std::chrono::milliseconds(ms)); }

void testRemoteOutputContract() {
    std::printf("Player / Spotify remote-output contract (offline)\n");

    st::Settings::get().shuffle = false;
    st::Settings::get().repeat = st::RepeatMode::Off;
    st::Settings::get().preloadNext = true;

    st::youtube::MatchService matcher{YoutubeExplode::YoutubeClient()};
    Player player(&matcher);
    auto output = std::make_shared<FakeSpotifyOutput>();
    output->shuffleEnabled = true;
    output->repeatMode = 2;
    CHECK(!player.usesRemoteOutput());
    player.setRemoteOutput(output, false);
    CHECK(player.usesRemoteOutput());

    player.setVisualizerCaptureEnabled(true);
    CHECK(output->visualizerCaptureEnabled);
    player.setVisualizerCaptureEnabled(false);
    CHECK(!output->visualizerCaptureEnabled);

    // The visualizer must read the remote output tap when Spotify owns the audio device.
    float remoteWave[8]{};
    st::audio::AudioEngine::WaveInfo remoteWaveInfo{};
    output->waveformAvailable = true;
    output->waveformPosition = 12345;
    CHECK(player.waveform(remoteWave, 8, &remoteWaveInfo));
    CHECK(std::abs(remoteWave[0] - 0.25f) < 0.0001f);
    CHECK(remoteWaveInfo.rate == 48000 && remoteWaveInfo.position == 12345);
    output->waveformAvailable = false;
    CHECK(!player.waveform(remoteWave, 8, &remoteWaveInfo));

    player.pause(); // Empty ShadeTube state must not pause an unrelated remote session.
    CHECK(output->pauseCalls == 0);
    output->reportPlaybackModes(true, 2);
    drainUi();
    CHECK(st::Settings::get().shuffle);
    CHECK(st::Settings::get().repeat == st::RepeatMode::One);
    player.setShuffle(false);
    CHECK(!output->shuffleEnabled);
    player.setShuffle(true);
    CHECK(output->shuffleEnabled);
    player.setRepeat(st::RepeatMode::All);
    CHECK(output->repeatMode == 1);
    player.setRepeat(st::RepeatMode::Off);
    CHECK(output->repeatMode == 0);

    int errorCount = 0;
    std::wstring lastError;
    player.onError = [&](const std::wstring& message) {
        ++errorCount;
        lastError = message;
    };

    const Track first = spotifyTrack("spotify:track:1111111111111111111111", "First");
    const Track second = spotifyTrack("spotify:track:2222222222222222222222", "Second");

    player.playContext({first, second}, 0, {"spotify-test", L"Spotify contract"});
    drainUi();
    CHECK(player.current() && player.current()->id == first.id);
    CHECK(player.status() == Status::Playing);
    CHECK(output->opened.size() == 1);
    CHECK(output->opened[0].uri == first.id);
    CHECK(output->opened[0].streamUrl.empty());

    // Synchronized lyrics read an atomic heard-clock snapshot, not a separate tag + position pair.
    output->useClockOverride = true;
    output->clockTagOverride = output->currentTag();
    output->clockPositionOverride = 5234;
    const int64_t lyricClock = player.heardPositionMs();
    CHECK(lyricClock >= 5234 && lyricClock <= 5354);
    output->clockTagOverride = output->currentTag() + 1; // a stale clock from another track must not drive lyrics
    CHECK(player.heardPositionMs() == 0);
    output->useClockOverride = false;
    player.previous(); // no previous item inside ShadeTube: use Spotify's own history
    drainUi();
    CHECK(output->skipPreviousCalls == 1);
    CHECK(output->opened[0].tag != 0);

    const uint64_t firstGenerationTag = output->opened[0].tag;
    player.next();
    drainUi();
    CHECK(player.current() && player.current()->id == second.id);
    CHECK(output->opened.size() == 2);
    CHECK(output->opened[1].uri == second.id);

    // When a local item exists, Previous and Next follow the ShadeTube queue rather than native Spotify history.
    player.previous();
    drainUi();
    CHECK(player.current() && player.current()->id == first.id);
    CHECK(output->opened.size() == 3);
    CHECK(output->opened[2].uri == first.id);
    CHECK(output->opened[2].tag != firstGenerationTag);

    // A late failure from the first open must not mark the third open of the same track as failed.
    output->failTag(firstGenerationTag);
    drainUi();
    CHECK(player.status() == Status::Playing);
    CHECK(errorCount == 0);
    CHECK(player.current() && player.current()->id == first.id);

    player.pause();
    drainUi();
    CHECK(output->pauseCalls == 1);
    CHECK(player.status() == Status::Paused);
    player.play();
    drainUi();
    CHECK(output->playCalls == 1);
    CHECK(player.status() == Status::Playing);

    player.seek(500);
    drainUi();
    CHECK(output->seekCalls == 1);
    CHECK(output->positionMs() == 500);
    player.setVolume(0.37f);
    CHECK(std::abs(player.volume() - 0.37f) < 0.001f);
    CHECK(std::abs(st::Settings::get().volume - 0.37f) < 0.001f);

    // Spotify changing to an item in the upcoming context is mirrored without reopening the same URI.
    Track upcomingProbe = spotifyTrack("spotify:track:6666666666666666666666", "Upcoming from Spotify");
    upcomingProbe.album.id = "release-group-test";
    upcomingProbe.album.name = "Original Catalog Album";
    upcomingProbe.videoId = "pinned-video-test";
    upcomingProbe.uid = "spotify-playlist-row-test";
    upcomingProbe.explicitContent = true;
    upcomingProbe.trackNumber = 7;
    upcomingProbe.addedAt = 123456;
    upcomingProbe.listenCount = 42;
    upcomingProbe.isrcs = {"USABC2600001"};
    player.enqueue({upcomingProbe});
    drainUi();
    Track upcomingMetadata = upcomingProbe;
    upcomingMetadata.id = "spotify:external:upcoming";
    upcomingMetadata.spotifyUri.clear();
    upcomingMetadata.artists = {{ "", "Test Artist" }}; // GSMTC has no catalog artist ID
    upcomingMetadata.album = {};                         // not every session publishes album data
    upcomingMetadata.explicitContent = false;
    upcomingMetadata.trackNumber = 0;
    upcomingMetadata.durationMs = 0;
    upcomingMetadata.addedAt = 0;
    upcomingMetadata.listenCount = 0;
    upcomingMetadata.isrcs.clear();
    const size_t beforeUpcomingMirror = output->opened.size();
    output->reportTrackChanged(upcomingMetadata);
    drainUi();
    CHECK(player.current() && player.current()->id == upcomingProbe.id);
    CHECK(player.current() && player.current()->artists.front().id == upcomingProbe.artists.front().id);
    CHECK(player.current() && player.current()->album.id == upcomingProbe.album.id);
    CHECK(player.current() && player.current()->album.name == upcomingProbe.album.name);
    CHECK(player.current() && player.current()->videoId == upcomingProbe.videoId);
    CHECK(player.current() && player.current()->uid == upcomingProbe.uid);
    CHECK(player.current() && player.current()->explicitContent);
    CHECK(player.current() && player.current()->trackNumber == 7);
    CHECK(player.current() && player.current()->addedAt == 123456);
    CHECK(player.current() && player.current()->listenCount == 42);
    CHECK(player.current() && player.current()->isrcs == upcomingProbe.isrcs);
    CHECK(output->opened.size() == beforeUpcomingMirror);

    // ShadeTube stores volume while no track is active; the real backend applies it only after
    // ShadeTube has opened a track, so an unrelated Spotify session is left alone.
    CHECK(output->addedToSpotifyQueue.empty());

    // A natural end advances the app-owned queue and opens the next Spotify URI.
    output->finishCurrent();
    CHECK(st::Dispatcher::pump(std::chrono::milliseconds(500), [&] {
        return player.current() && player.current()->id == second.id && output->opened.size() == 4;
    }));
    CHECK(output->opened.size() == 4);
    CHECK(output->opened.back().uri == second.id);

    // This output has no media stream: even near the end, Player must not ask it to preload one.
    drainUi(1300);
    CHECK(output->preloadCalls == 0);

    // Spotify Autoplay chooses the next recommendation when ShadeTube has no manual queue item.
    // A deliberate user queue item must take priority, but the ordinary playlist context must not.
    const Track queued = spotifyTrack("spotify:track:5555555555555555555555", "Queued by user");
    player.enqueue({queued});
    drainUi();
    CHECK(!output->addedToSpotifyQueue.empty());
    Track recommendation;
    recommendation.id = "spotify:external:recommendation";
    recommendation.name = "Spotify Autoplay recommendation";
    recommendation.artists = {{ "", "Spotify Artist" }};
    recommendation.playable = false;
    const size_t beforeQueuedHandoff = output->opened.size();
    output->reportTrackChanged(recommendation);
    drainUi();
    CHECK(player.current() && player.current()->id == queued.id);
    CHECK(output->opened.size() == beforeQueuedHandoff + 1);
    CHECK(output->opened.back().uri == queued.id);

    // With the manual queue exhausted, show the Spotify-selected recommendation instead of advancing
    // to a separate ShadeTube recommendation or replaying the previous catalog track.
    const size_t beforeAutoplayHandoff = output->opened.size();
    output->reportTrackChanged(recommendation);
    drainUi();
    CHECK(player.current() && player.current()->id == recommendation.id);
    CHECK(player.current() && !player.current()->playable);
    CHECK(output->opened.size() == beforeAutoplayHandoff);
    output->finishCurrent();
    drainUi();
    CHECK(player.status() == Status::Idle);
    const int playCallsBeforeExternalResume = output->playCalls;
    player.play();
    drainUi();
    CHECK(output->playCalls == playCallsBeforeExternalResume + 1);
    CHECK(player.status() == Status::Playing);
    player.next();
    drainUi();
    CHECK(output->skipNextCalls == 1);

    // A manually queued song must beat a context song even if shuffle/reordering puts
    // that ordinary item before the queued slot in ShadeTube's internal order.
    const Track contextFirst = spotifyTrack("spotify:track:9999999999999999999991", "Context first");
    const Track contextLater = spotifyTrack("spotify:track:9999999999999999999992", "Context later");
    const Track manualNext = spotifyTrack("spotify:track:9999999999999999999993", "Manual next");
    Track reorderedContext = spotifyTrack("spotify:track:9999999999999999999994", "Reordered context");
    reorderedContext.recommended = true; // inserted context item, not a user queue item
    player.playContext({contextFirst, contextLater}, 0, {"queued-priority", L"Queued priority"});
    drainUi();
    player.enqueue({manualNext});
    drainUi();
    CHECK(player.insertAt(1, {reorderedContext}) == 1); // place an ordinary context item before Play Next
    Track spotifyPickedEarlier = reorderedContext;
    spotifyPickedEarlier.id = "spotify:external:context-earlier";
    spotifyPickedEarlier.spotifyUri.clear();
    const size_t beforeManualPriority = output->opened.size();
    output->reportTrackChanged(spotifyPickedEarlier);
    drainUi();
    CHECK(player.current() && player.current()->id == manualNext.id);
    CHECK(output->opened.size() == beforeManualPriority + 1);
    CHECK(output->opened.back().uri == manualNext.id);

    // Turning shuffle off must restore the context order without moving Play Next behind it.
    const Track shuffleFirst = spotifyTrack("spotify:track:9999999999999999999981", "Shuffle first");
    const Track shuffleContext = spotifyTrack("spotify:track:9999999999999999999982", "Shuffle context");
    const Track shuffleQueued = spotifyTrack("spotify:track:9999999999999999999983", "Shuffle queued");
    player.playContext({shuffleFirst, shuffleContext}, 0, {"shuffle-queue-priority", L"Shuffle queue priority"});
    drainUi();
    player.enqueue({shuffleQueued});
    drainUi();
    player.setShuffle(true);
    player.setShuffle(false);
    player.next();
    drainUi();
    CHECK(player.current() && player.current()->id == shuffleQueued.id);

    // If Spotify repeats a previously played item, it must be displayed as an external selection
    // rather than rewinding the visible queue to an earlier slot.
    const Track historyOne = spotifyTrack("spotify:track:7777777777777777777777", "Previously played");
    const Track historyTwo = spotifyTrack("spotify:track:8888888888888888888888", "Currently playing");
    player.playContext({historyOne, historyTwo}, 0, {"autoplay-history", L"Autoplay history"});
    drainUi();
    player.next();
    drainUi();
    Track repeatedHistory = historyOne;
    repeatedHistory.id = "spotify:external:repeated-history";
    repeatedHistory.spotifyUri.clear();
    repeatedHistory.playable = false;
    const size_t beforeRepeatedHistory = output->opened.size();
    output->reportTrackChanged(repeatedHistory);
    drainUi();
    CHECK(player.current() && player.current()->id == repeatedHistory.id);
    CHECK(output->opened.size() == beforeRepeatedHistory);

    // GSMTC-only recommendations must never become fake playable tracks in the saved session.
    st::player::QueueState savedQueue;
    savedQueue.items = {historyOne, repeatedHistory};
    savedQueue.order = {0, 1};
    savedQueue.pos = 1;
    CHECK(savedQueue.items[1].playable == false);
    const auto savedJson = st::player::QueueSet::stateToJson(savedQueue);
    const auto restoredQueue = st::player::QueueSet::stateFromJson(savedJson);
    CHECK(restoredQueue.items.size() == 1);
    CHECK(restoredQueue.items.front().id == historyOne.id);

    // Repeat One loops the current item; Previous at the beginning must not jump into Spotify history.
    player.playContext({historyOne}, 0, {"repeat-one", L"Repeat One"});
    drainUi();
    player.setRepeat(st::RepeatMode::One);
    const int seekBeforeRepeatOnePrevious = output->seekCalls;
    const int nativePreviousBeforeRepeatOne = output->skipPreviousCalls;
    player.previous();
    drainUi();
    CHECK(output->seekCalls == seekBeforeRepeatOnePrevious + 1);
    CHECK(output->skipPreviousCalls == nativePreviousBeforeRepeatOne);
    player.setRepeat(st::RepeatMode::Off);

    // Repeat All belongs to ShadeTube's active context; Next and Previous must wrap locally.
    player.playContext({historyOne, historyTwo}, 0, {"repeat-all", L"Repeat All"});
    drainUi();
    player.setRepeat(st::RepeatMode::All);
    const size_t beforeRepeatAll = output->opened.size();
    const int skipCallsBeforeRepeatAll = output->skipNextCalls;
    const int previousCallsBeforeRepeatAll = output->skipPreviousCalls;
    player.next(); // second item
    drainUi();
    CHECK(player.current() && player.current()->id == historyTwo.id);
    player.next(); // wrap to first
    drainUi();
    CHECK(player.current() && player.current()->id == historyOne.id);
    player.previous(); // wrap back to last
    drainUi();
    CHECK(player.current() && player.current()->id == historyTwo.id);
    CHECK(output->opened.size() == beforeRepeatAll + 3);
    CHECK(output->skipNextCalls == skipCallsBeforeRepeatAll);
    CHECK(output->skipPreviousCalls == previousCallsBeforeRepeatAll);
    player.setRepeat(st::RepeatMode::Off);

    int localLookups = 0;
    player.localFileFor = [&](const std::string&) {
        ++localLookups;
        return std::wstring{};
    };

    // A MusicBrainz recording MBID may be mapped only when the resolver returns one valid Spotify track URI.
    Track mapped;
    mapped.id = "5f1a9d42-0000-0000-0000-000000000001";
    mapped.name = "Canonical MBID recording";
    mapped.artists = {{"mb-artist", "Test Artist"}};
    mapped.durationMs = 1200;
    constexpr const char* mappedUri = "spotify:track:3333333333333333333333";
    player.spotifyUriResolver = [](const Track&, const YoutubeExplode::CancellationToken&) {
        return std::string("spotify:track:3333333333333333333333");
    };
    const size_t opensBeforeMapped = output->opened.size();
    player.playContext({mapped}, 0, {"mbid-resolver-test", L"MBID resolver"});
    CHECK(st::Dispatcher::pump(std::chrono::milliseconds(1000), [&] { return output->opened.size() == opensBeforeMapped + 1; }));
    CHECK(output->opened.size() == opensBeforeMapped + 1);
    CHECK(output->opened.back().uri == mappedUri);
    CHECK(player.current() && player.current()->id == mapped.id);
    CHECK(player.current() && player.current()->spotifyUri == mappedUri);
    CHECK(localLookups == 0);

    // Pause while a mapping is pending must survive the asynchronous completion. Resume should use the
    // already-opened session, not restart the mapping request or begin playback unexpectedly.
    Track pauseDuringResolve;
    pauseDuringResolve.id = "5f1a9d42-0000-0000-0000-000000000002";
    pauseDuringResolve.name = "Pause during mapping";
    pauseDuringResolve.artists = {{"mb-artist", "Test Artist"}};
    pauseDuringResolve.durationMs = 1200;
    std::promise<std::string> mappingPromise;
    const auto mappingFuture = mappingPromise.get_future().share();
    player.spotifyUriResolver = [mappingFuture](const Track&, const YoutubeExplode::CancellationToken&) {
        return mappingFuture.get();
    };
    const size_t opensBeforePausedMapping = output->opened.size();
    player.playContext({pauseDuringResolve}, 0, {"pause-during-resolve", L"Pause during resolver"});
    player.pause();
    mappingPromise.set_value("spotify:track:4444444444444444444444");
    CHECK(st::Dispatcher::pump(std::chrono::milliseconds(1000), [&] {
        return output->opened.size() == opensBeforePausedMapping + 1;
    }));
    drainUi();
    CHECK(output->opened.size() == opensBeforePausedMapping + 1);
    CHECK(!output->opened.back().autoplay);
    CHECK(player.status() == Status::Paused);
    const int playCallsBeforeResume = output->playCalls;
    player.play();
    drainUi();
    CHECK(output->playCalls == playCallsBeforeResume + 1);
    CHECK(player.status() == Status::Playing);

    // YouTube Music metadata / arbitrary source IDs are not title-matched; an empty or ambiguous result stays closed.
    Track unsupported;
    unsupported.id = "ytm:track:unresolved-recording";
    unsupported.name = "Unresolved open-catalog track";
    unsupported.artists = {{"ytm-artist", "Test Artist"}};
    unsupported.durationMs = 1200;
    player.spotifyUriResolver = [](const Track&, const YoutubeExplode::CancellationToken&) { return std::string{}; };
    const size_t opensBeforeUnsupported = output->opened.size();
    player.playContext({unsupported}, 0, {"unsupported-test", L"Unsupported URI"});
    CHECK(st::Dispatcher::pump(std::chrono::milliseconds(1000), [&] { return player.status() == Status::Error; }));
    CHECK(player.status() == Status::Error);
    CHECK(player.current() && player.current()->id == unsupported.id);
    CHECK(output->opened.size() == opensBeforeUnsupported);
    CHECK(output->currentTag() == 0);
    CHECK(localLookups == 0);
    CHECK(!player.currentMatch().has_value());
    CHECK(player.currentStream().url.empty());
    CHECK(errorCount == 1);
    CHECK(!lastError.empty());
}

void testPassiveSpotifySessionAdoption() {
    std::printf("Spotify playback already active outside ShadeTube (offline)\\n");
    st::Settings::get().shuffle = false;
    st::Settings::get().repeat = st::RepeatMode::Off;

    st::youtube::MatchService matcher{YoutubeExplode::YoutubeClient()};
    Player player(&matcher);
    auto output = std::make_shared<FakeSpotifyOutput>();
    player.setRemoteOutput(output, false);

    Track alreadyPlaying = spotifyTrack("spotify:external:session-on-start", "Already playing in Spotify");
    alreadyPlaying.spotifyUri.clear();
    alreadyPlaying.playable = false;
    alreadyPlaying.durationMs = 180000;
    constexpr uint64_t passiveTag = (uint64_t{1} << 63) | 1;
    output->reportPassivePlayback(alreadyPlaying, passiveTag, 1800);
    drainUi();

    CHECK(player.current() && player.current()->id == alreadyPlaying.id);
    CHECK(player.current() && !player.current()->playable);
    CHECK(player.status() == Status::Playing);
    CHECK(output->currentTag() == passiveTag);
    CHECK(player.positionMs() >= 1800 && player.positionMs() < 2600);
    CHECK(output->opened.empty()); // observing Spotify must not issue a second open().

    output->reportPassiveState(st::audio::State::Paused);
    drainUi();
    CHECK(player.status() == Status::Paused);

    player.play(); // the adopted, GSMTC-only row still controls the existing Spotify session
    drainUi();
    CHECK(output->playCalls == 1);
    CHECK(player.status() == Status::Playing);

    Track next = spotifyTrack("spotify:external:session-next", "Next track selected in Spotify");
    next.spotifyUri.clear();
    next.playable = false;
    next.durationMs = 180000;
    output->reportPassiveTrackChanged(next);
    drainUi();
    CHECK(player.current() && player.current()->id == next.id);
    CHECK(player.status() == Status::Playing);
    CHECK(output->opened.empty());
}

} // namespace

int main() {
    st::testenv::utf8Console();
    const fs::path root = st::testenv::tempDir() / ("shadetube_spotify_output_test_" + std::to_string(st::testenv::pid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "profile", ec);
    st::testenv::setEnv("SHADETUBE_DATA_DIR", root / "profile");

    st::Dispatcher::init();
    try {
        testRemoteOutputContract();
        testPassiveSpotifySessionAdoption();
    } catch (const std::exception& e) {
        std::printf("  FAIL  unexpected exception: %s\n", e.what());
        ++g_failures;
    }
    st::Dispatcher::shutdown();
    fs::remove_all(root, ec);

    std::printf(g_failures ? "\n%d FAILED\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
