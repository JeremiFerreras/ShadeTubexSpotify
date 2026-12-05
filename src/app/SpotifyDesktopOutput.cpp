#include "app/SpotifyDesktopOutput.h"

#include "core/Log.h"
#include "core/Utf.h"

#include <windows.h>
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace st::app {

namespace wm = winrt::Windows::Media::Control;
using Microsoft::WRL::ComPtr;

namespace {

std::string normalized(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char ch : text) {
        if (std::isalnum(ch)) out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

bool matchesTrack(std::string_view expectedTitle, std::string_view expectedArtist,
                  const std::string& title, const std::string& artist) {
    const std::string expected = normalized(expectedTitle);
    const std::string actual = normalized(title);
    if (expected.empty() || actual.empty()) return false;

    const bool titleMatches = expected == actual ||
                              (expected.size() >= 5 && actual.find(expected) != std::string::npos) ||
                              (actual.size() >= 5 && expected.find(actual) != std::string::npos);
    if (!titleMatches) return false;

    const std::string wantedArtist = normalized(expectedArtist);
    const std::string actualArtist = normalized(artist);
    if (wantedArtist.empty()) return true;
    if (actualArtist.empty()) return false;   // never confirm a title-only hit when the requested track has an artist
    return wantedArtist == actualArtist ||
           (actualArtist.size() >= 5 && wantedArtist.find(actualArtist) != std::string::npos) ||
           (wantedArtist.size() >= 5 && actualArtist.find(wantedArtist) != std::string::npos);
}

bool spotifyAppId(const std::string& appId) {
    std::string lower = appId;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.find("spotify") != std::string::npos;
}

std::unordered_set<DWORD> spotifyProcessIds() {
    std::unordered_set<DWORD> ids;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return ids;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"Spotify.exe") == 0) ids.insert(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return ids;
}

// Spotify is a separate process. Apply the player's volume to Spotify's Windows audio
// session rather than changing ShadeTube's own (silent) WASAPI output.
void applySpotifyVolume(float volume) {
    const auto pids = spotifyProcessIds();
    if (pids.empty()) return;

    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) || !devices)
        return;

    ComPtr<IMMDeviceCollection> endpoints;
    if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints)) || !endpoints) return;

    UINT endpointCount = 0;
    if (FAILED(endpoints->GetCount(&endpointCount))) return;
    for (UINT endpointIndex = 0; endpointIndex < endpointCount; ++endpointIndex) {
        ComPtr<IMMDevice> device;
        if (FAILED(endpoints->Item(endpointIndex, &device)) || !device) continue;

        ComPtr<IAudioSessionManager2> manager;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(manager.GetAddressOf()))) || !manager)
            continue;

        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(manager->GetSessionEnumerator(&sessions)) || !sessions) continue;

        int count = 0;
        if (FAILED(sessions->GetCount(&count))) continue;
        for (int i = 0; i < count; ++i) {
            ComPtr<IAudioSessionControl> control;
            if (FAILED(sessions->GetSession(i, &control)) || !control) continue;

            ComPtr<IAudioSessionControl2> control2;
            if (FAILED(control.As(&control2)) || !control2) continue;

            DWORD pid = 0;
            if (FAILED(control2->GetProcessId(&pid)) || pids.count(pid) == 0) continue;

            ComPtr<ISimpleAudioVolume> simple;
            if (FAILED(control.As(&simple)) || !simple) continue;
            simple->SetMasterVolume(std::clamp(volume, 0.f, 1.f), nullptr);
        }
    }
}

wm::GlobalSystemMediaTransportControlsSession findSpotifySession(
    const wm::GlobalSystemMediaTransportControlsSessionManager& manager) {
    wm::GlobalSystemMediaTransportControlsSession fallback{nullptr};
    const auto sessions = manager.GetSessions();
    for (uint32_t i = 0; i < sessions.Size(); ++i) {
        auto session = sessions.GetAt(i);
        try {
            if (!spotifyAppId(winrt::to_string(session.SourceAppUserModelId()))) continue;
            const auto state = session.GetPlaybackInfo().PlaybackStatus();
            if (state == wm::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing) return session;
            if (!fallback) fallback = session;
        } catch (...) {
        }
    }
    return fallback;
}

std::string mediaKey(const std::string& title, const std::string& artist) {
    return normalized(title) + "|" + normalized(artist);
}

} // namespace

SpotifyDesktopOutput::SpotifyDesktopOutput(float initialVolume) : volume_(std::clamp(initialVolume, 0.f, 1.f)) {
    worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

SpotifyDesktopOutput::~SpotifyDesktopOutput() {
    worker_.request_stop();
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void SpotifyDesktopOutput::setEvents(audio::EngineEvents events) {
    std::lock_guard lock(mutex_);
    events_ = std::move(events);
}

void SpotifyDesktopOutput::emitState(audio::State state, uint64_t tag) {
    std::function<void(audio::State, uint64_t)> callback;
    {
        std::lock_guard lock(mutex_);
        callback = events_.onState;
    }
    if (callback && tag) callback(state, tag);
}

void SpotifyDesktopOutput::emitEnded(uint64_t tag) {
    std::function<void(uint64_t, uint64_t)> callback;
    {
        std::lock_guard lock(mutex_);
        callback = events_.onEnded;
    }
    if (callback && tag) callback(tag, 0);
}

void SpotifyDesktopOutput::emitError(uint64_t tag, const std::string& message) {
    std::function<void(audio::ErrorKind, const std::string&, uint64_t)> callback;
    {
        std::lock_guard lock(mutex_);
        callback = events_.onError;
    }
    if (callback && tag) callback(audio::ErrorKind::Other, message, tag);
}

void SpotifyDesktopOutput::open(const audio::StreamSource& source, const catalog::Track& track, int64_t startMs, bool autoplay) {
    constexpr std::string_view prefix = "spotify:track:";
    const std::string& uri = track.spotifyUri.empty() ? track.id : track.spotifyUri;
    if (uri.rfind(prefix, 0) != 0 || uri.size() <= prefix.size()) {
        emitError(source.tag, "Spotify Desktop output requires a Spotify track URI");
        return;
    }

    for (const unsigned char c : std::string_view(uri).substr(prefix.size())) {
        if (!std::isalnum(c)) {
            emitError(source.tag, "The Spotify track URI contains an invalid identifier");
            return;
        }
    }

    Request request;
    {
        std::lock_guard lock(mutex_);
        request.generation = ++nextGeneration_;
        request.tag = source.tag;
        request.uri = uri;
        request.title = track.name;
        request.artist = track.artistLine();
        request.durationMs = std::max<int64_t>(0, track.durationMs);
        request.startMs = std::max<int64_t>(0, startMs);
        request.autoplay = autoplay;
        request.openedAt = std::chrono::steady_clock::now();
        request_ = request;
        commands_.clear();
        positionBaseMs_.store(request.startMs, std::memory_order_relaxed);
        durationMs_.store(request.durationMs, std::memory_order_relaxed);
        positionAt_ = std::chrono::steady_clock::now();
        playing_.store(false, std::memory_order_relaxed);
        tag_.store(source.tag, std::memory_order_release);
        lastPublishedState_ = -1;
    }

    emitState(audio::State::Loading, source.tag);
    const std::wstring targetUri = toWide(uri);
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", targetUri.c_str(), nullptr, nullptr, SW_HIDE);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        {
            std::lock_guard lock(mutex_);
            if (request_ && request_->generation == request.generation) request_.reset();
        }
        tag_.store(0, std::memory_order_release);
        emitError(source.tag, "Spotify Desktop could not open the track URI. Check that the official Spotify app is installed.");
        return;
    }
    wake_.notify_all();
}

void SpotifyDesktopOutput::preload(const audio::StreamSource&, const catalog::Track&) {
    // Spotify owns its decoder and buffering. ShadeTube advances its own queue on the active
    // track's end instead of resolving or downloading the next track.
}

void SpotifyDesktopOutput::clearPreload() {}

void SpotifyDesktopOutput::enqueue(Command command) {
    {
        std::lock_guard lock(mutex_);
        commands_.push_back(command);
    }
    wake_.notify_all();
}

void SpotifyDesktopOutput::play() { enqueue({CommandType::Play, 0}); }
void SpotifyDesktopOutput::pause() { enqueue({CommandType::Pause, 0}); }

void SpotifyDesktopOutput::stop() {
    const uint64_t oldTag = tag_.exchange(0, std::memory_order_acq_rel);
    playing_.store(false, std::memory_order_relaxed);
    positionBaseMs_.store(0, std::memory_order_relaxed);
    durationMs_.store(0, std::memory_order_relaxed);
    {
        std::lock_guard lock(mutex_);
        request_.reset();
        commands_.push_back({CommandType::Pause, 0});
    }
    wake_.notify_all();
    if (oldTag) emitState(audio::State::Idle, oldTag);
}

void SpotifyDesktopOutput::seek(int64_t ms) {
    enqueue({CommandType::Seek, std::max<int64_t>(0, ms)});
}

void SpotifyDesktopOutput::setVolume(float volume) {
    volume_.store(std::clamp(volume, 0.f, 1.f), std::memory_order_relaxed);
    {
        std::lock_guard lock(mutex_);
        volumeDirty_ = true;
    }
    wake_.notify_all();
}

float SpotifyDesktopOutput::volume() const {
    return volume_.load(std::memory_order_relaxed);
}

uint64_t SpotifyDesktopOutput::currentTag() const {
    return tag_.load(std::memory_order_acquire);
}

int64_t SpotifyDesktopOutput::positionMs() const {
    int64_t position = positionBaseMs_.load(std::memory_order_relaxed);
    if (!playing_.load(std::memory_order_relaxed)) return position;
    std::chrono::steady_clock::time_point at;
    {
        std::lock_guard lock(mutex_);
        at = positionAt_;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - at).count();
    const int64_t duration = durationMs_.load(std::memory_order_relaxed);
    position += std::max<int64_t>(0, elapsed);
    return duration > 0 ? std::min(position, duration) : position;
}

int64_t SpotifyDesktopOutput::durationMs() const {
    return durationMs_.load(std::memory_order_relaxed);
}

audio::AudioEngine::Clock SpotifyDesktopOutput::clock() const {
    audio::AudioEngine::Clock result;
    result.tag = currentTag();
    result.posMs = static_cast<double>(positionMs());
    result.atMs = audio::AudioEngine::qpcNowMs();
    result.rate = playing_.load(std::memory_order_relaxed) ? 1.0 : 0.0;
    return result;
}

void SpotifyDesktopOutput::run(std::stop_token stop) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (const std::exception& e) {
        ST_LOG_ERROR("spotify-desktop", "COM initialization failed: {}", e.what());
        return;
    }

    wm::GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
    auto nextManagerAttempt = std::chrono::steady_clock::time_point{};
    auto nextVolumeApply = std::chrono::steady_clock::time_point{};
    uint64_t confirmedGeneration = 0;
    uint64_t endedGeneration = 0;
    uint64_t pendingGeneration = 0;
    std::string lastMedia;
    int64_t lastPosition = 0;
    int64_t lastDuration = 0;
    bool volumePending = true;
    // Commands are held locally until the requested track is confirmed. They are scoped to
    // one request generation, so a stale Pause/Seek cannot leak into the next song.
    std::deque<Command> pendingCommands;

    while (!stop.stop_requested()) {
        std::deque<Command> freshCommands;
        std::optional<Request> request;
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(250), [&] {
                return stop.stop_requested() || !commands_.empty() || volumeDirty_;
            });
            if (stop.stop_requested()) break;
            freshCommands = std::move(commands_);
            commands_.clear();
            request = request_;
            if (volumeDirty_) {
                volumeDirty_ = false;
                volumePending = true;
            }
        }

        if (request && request->tag != tag_.load(std::memory_order_acquire)) request.reset();
        const uint64_t requestGeneration = request ? request->generation : 0;
        if (requestGeneration != pendingGeneration) {
            pendingCommands.clear();
            pendingGeneration = requestGeneration;
        }
        std::deque<Command> commands = std::move(pendingCommands);
        commands.insert(commands.end(), freshCommands.begin(), freshCommands.end());

        const auto now = std::chrono::steady_clock::now();
        if (!manager && now >= nextManagerAttempt) {
            try {
                manager = wm::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                ST_LOG_INFO("spotify-desktop", "Windows media-session manager is available");
            } catch (const std::exception& e) {
                ST_LOG_WARN("spotify-desktop", "cannot access Windows media sessions: {}", e.what());
                nextManagerAttempt = now + std::chrono::seconds(5);
            }
        }

        wm::GlobalSystemMediaTransportControlsSession session{nullptr};
        if (manager) {
            try {
                session = findSpotifySession(manager);
            } catch (const std::exception& e) {
                ST_LOG_WARN("spotify-desktop", "session enumeration failed: {}", e.what());
                manager = nullptr;
                nextManagerAttempt = now + std::chrono::seconds(5);
            }
        }

        if (session) {
            try {
                // Read the selected session before issuing commands. A Spotify session can exist
                // while the URI launch is still switching away from the song that was playing.
                const auto properties = session.TryGetMediaPropertiesAsync().get();
                const auto timeline = session.GetTimelineProperties();
                const auto playback = session.GetPlaybackInfo();
                const std::string title = winrt::to_string(properties.Title());
                const std::string artist = winrt::to_string(properties.Artist());
                const std::string appId = winrt::to_string(session.SourceAppUserModelId());
                const std::string key = mediaKey(title, artist);

                const int64_t position = std::max<int64_t>(0, (timeline.Position() - timeline.StartTime()).count() / 10000);
                const int64_t duration = std::max<int64_t>(
                    0, (timeline.EndTime() - timeline.StartTime()).count() / 10000);
                bool isPlaying =
                    playback.PlaybackStatus() == wm::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;

                const bool requestActive = request && request->tag == tag_.load(std::memory_order_acquire);
                if (request && !requestActive) commands.clear();

                bool justConfirmed = false;
                int64_t publishedPosition = position;
                if (requestActive && matchesTrack(request->title, request->artist, title, artist)) {
                    if (confirmedGeneration != request->generation) {
                        confirmedGeneration = request->generation;
                        endedGeneration = 0;
                        lastMedia = key;
                        lastPosition = position;
                        lastDuration = duration > 0 ? duration : request->durationMs;
                        publishedPosition = request->startMs;
                        if (request->startMs > 0)
                            (void)session.TryChangePlaybackPositionAsync(request->startMs * 10000).get();
                        if (request->autoplay && !isPlaying)
                            isPlaying = session.TryPlayAsync().get();
                        else if (!request->autoplay && isPlaying)
                            isPlaying = !session.TryPauseAsync().get();
                        justConfirmed = true;
                        ST_LOG_INFO("spotify-desktop", "Spotify confirmed: {} — {}", artist, title);
                    }
                }

                if (requestActive && confirmedGeneration == request->generation &&
                    endedGeneration != request->generation && !justConfirmed) {
                    const bool changedTrack = key != lastMedia;
                    const bool reachedEnd = lastDuration > 0 &&
                        std::max(lastPosition, position) >= lastDuration - 2500;
                    const bool stoppedAtEnd =
                        playback.PlaybackStatus() == wm::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Stopped;
                    if (reachedEnd && (changedTrack || stoppedAtEnd)) {
                        endedGeneration = request->generation;
                        emitEnded(request->tag);
                    }
                }

                if (requestActive && confirmedGeneration != request->generation &&
                    now - request->openedAt > std::chrono::seconds(60) &&
                    endedGeneration != request->generation) {
                    endedGeneration = request->generation;
                    emitError(request->tag, "Spotify Desktop did not confirm the requested track within 60 seconds.");
                }

                const bool controlsReady = !requestActive || confirmedGeneration == request->generation;
                if (controlsReady) {
                    for (const auto& command : commands) {
                        switch (command.type) {
                        case CommandType::Play:
                            if (session.TryPlayAsync().get()) isPlaying = true;
                            break;
                        case CommandType::Pause:
                            if (session.TryPauseAsync().get()) isPlaying = false;
                            break;
                        case CommandType::Next: (void)session.TrySkipNextAsync().get(); break;
                        case CommandType::Previous: (void)session.TrySkipPreviousAsync().get(); break;
                        case CommandType::Seek:
                            if (session.TryChangePlaybackPositionAsync(command.positionMs * 10000).get())
                                publishedPosition = command.positionMs;
                            break;
                        }
                    }
                } else if (endedGeneration != request->generation) {
                    pendingCommands = std::move(commands);
                }

                if (requestActive && confirmedGeneration == request->generation) {
                    positionBaseMs_.store(publishedPosition, std::memory_order_relaxed);
                    durationMs_.store(duration > 0 ? duration : request->durationMs, std::memory_order_relaxed);
                    {
                        std::lock_guard lock(mutex_);
                        positionAt_ = std::chrono::steady_clock::now();
                    }
                    playing_.store(isPlaying, std::memory_order_relaxed);

                    if (endedGeneration != request->generation) {
                        const int state = isPlaying ? static_cast<int>(audio::State::Playing)
                                                    : static_cast<int>(audio::State::Paused);
                        if (state != lastPublishedState_) {
                            lastPublishedState_ = state;
                            emitState(isPlaying ? audio::State::Playing : audio::State::Paused, request->tag);
                        }
                    }
                    lastMedia = key;
                    lastPosition = position;
                    lastDuration = duration > 0 ? duration : request->durationMs;
                } else {
                    // Never expose the previous Spotify song's timeline as the newly requested one.
                    playing_.store(false, std::memory_order_relaxed);
                    if (!requestActive) lastPublishedState_ = -1;
                }

                if (volumePending || now >= nextVolumeApply) {
                    applySpotifyVolume(volume_.load(std::memory_order_relaxed));
                    volumePending = false;
                    nextVolumeApply = now + std::chrono::seconds(2);
                }
                static thread_local std::string loggedAppId;
                if (!appId.empty() && loggedAppId != appId) {
                    loggedAppId = appId;
                    ST_LOG_INFO("spotify-desktop", "attached to media session {}", appId);
                }
            } catch (const std::exception& e) {
                // A query failure must not consume controls for a track that has not yet been confirmed.
                if (request && request->tag == tag_.load(std::memory_order_acquire) &&
                    confirmedGeneration != request->generation && endedGeneration != request->generation) {
                    pendingCommands = std::move(commands);
                }
                ST_LOG_WARN("spotify-desktop", "Spotify session query failed: {}", e.what());
            }
        } else {
            // Spotify may take a few polling cycles to expose GSMTC after ShellExecute. Defer
            // commands only while this exact request is active; a Stop with no session is a no-op.
            if (request && request->tag == tag_.load(std::memory_order_acquire) &&
                confirmedGeneration != request->generation && endedGeneration != request->generation) {
                pendingCommands = std::move(commands);
            }

            playing_.store(false, std::memory_order_relaxed);
            if (request && request->tag == tag_.load(std::memory_order_acquire) &&
                confirmedGeneration != request->generation &&
                now - request->openedAt > std::chrono::seconds(60) &&
                endedGeneration != request->generation) {
                endedGeneration = request->generation;
                emitError(request->tag, "Spotify Desktop did not expose a media session within 60 seconds.");
            }
            if (volumePending || now >= nextVolumeApply) {
                applySpotifyVolume(volume_.load(std::memory_order_relaxed));
                volumePending = false;
                nextVolumeApply = now + std::chrono::seconds(2);
            }
        }
    }

    manager = nullptr;
    winrt::uninit_apartment();
}

} // namespace st::app
