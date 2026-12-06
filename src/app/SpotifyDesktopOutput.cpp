#include "app/SpotifyDesktopOutput.h"

#include "core/Log.h"
#include "core/Utf.h"

#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <ksmedia.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/ftm.h>
#include <wrl/implements.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.Control.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cctype>
#include <cwctype>
#include <functional>
#include <limits>
#include <vector>
#include <thread>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#pragma comment(lib, "shlwapi.lib")

namespace st::app {

namespace wm = winrt::Windows::Media::Control;
using Microsoft::WRL::ComPtr;

namespace {

std::string normalized(std::string_view text) {
    std::wstring wide = toWide(std::string(text));
    if (wide.empty()) return {};

    const int length = static_cast<int>(wide.size());
    const int mappedLength = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), length,
        nullptr, 0, nullptr, nullptr, 0);
    if (mappedLength > 0) {
        std::wstring mapped(static_cast<size_t>(mappedLength), wchar_t{});
        const int written = LCMapStringEx(
            LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), length,
            mapped.data(), mappedLength, nullptr, nullptr, 0);
        if (written > 0) wide = std::move(mapped);
    }

    std::wstring compact;
    compact.reserve(wide.size());
    for (const wchar_t ch : wide) {
        // Preserve non-ASCII code points. The C runtime's default locale may not classify
        // accented letters as alphanumeric, but dropping them makes different songs collide.
        if (ch >= 0x80 || (ch <= 0x7f && std::isalnum(static_cast<unsigned char>(ch))))
            compact.push_back(ch);
    }
    return toUtf8(compact);
}

bool matchesTrack(std::string_view expectedTitle, std::string_view expectedArtist,
                  std::string_view expectedAlbum, const std::string& title,
                  const std::string& artist, const std::string& album) {
    const std::string expected = normalized(expectedTitle);
    const std::string actual = normalized(title);
    if (expected.empty() || actual.empty() || expected != actual) return false;

    const std::string wantedArtist = normalized(expectedArtist);
    const std::string actualArtist = normalized(artist);
    if (!wantedArtist.empty() && (actualArtist.empty() || wantedArtist != actualArtist)) return false;

    const std::string wantedAlbum = normalized(expectedAlbum);
    const std::string actualAlbum = normalized(album);
    return wantedAlbum.empty() || actualAlbum.empty() || wantedAlbum == actualAlbum;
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

bool isSpotifyExecutable(const std::wstring& path) {
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring leaf = slash == std::wstring::npos ? path : path.substr(slash + 1);
    return _wcsicmp(leaf.c_str(), L"Spotify.exe") == 0;
}

std::wstring environmentPath(const wchar_t* variable) {
    wchar_t value[32768]{};
    const DWORD length = GetEnvironmentVariableW(variable, value, static_cast<DWORD>(_countof(value)));
    if (length == 0 || length >= _countof(value)) return {};
    return value;
}

// Resolve the executable behind the spotify: protocol first. This works with the normal desktop
// installer and, when Windows exposes its executable, the Store installation. Known install paths
// are fallbacks; URI activation remains available for installations that do not expose a path.
std::wstring spotifyExecutablePath() {
    wchar_t associatedExe[32768]{};
    DWORD associatedChars = static_cast<DWORD>(_countof(associatedExe));
    const HRESULT association = AssocQueryStringW(
        ASSOCF_IS_PROTOCOL, ASSOCSTR_EXECUTABLE, L"spotify", nullptr,
        associatedExe, &associatedChars);
    if (SUCCEEDED(association)) {
        std::wstring path = associatedExe;
        if (isSpotifyExecutable(path)) return path;
    }

    const std::wstring appData = environmentPath(L"APPDATA");
    const std::wstring localAppData = environmentPath(L"LOCALAPPDATA");
    const std::wstring programFiles = environmentPath(L"ProgramFiles");
    const std::wstring programFilesX86 = environmentPath(L"ProgramFiles(x86)");
    const std::wstring candidates[] = {
        appData.empty() ? L"" : appData + L"\\Spotify\\Spotify.exe",
        localAppData.empty() ? L"" : localAppData + L"\\Programs\\Spotify\\Spotify.exe",
        localAppData.empty() ? L"" : localAppData + L"\\Spotify\\Spotify.exe",
        programFiles.empty() ? L"" : programFiles + L"\\Spotify\\Spotify.exe",
        programFilesX86.empty() ? L"" : programFilesX86 + L"\\Spotify\\Spotify.exe"
    };
    for (const auto& candidate : candidates) {
        if (isSpotifyExecutable(candidate)) return candidate;
    }
    return {};
}

bool launchSpotifyMinimized() {
    const std::wstring executable = spotifyExecutablePath();
    if (executable.empty()) return false;

    // Spotify's Windows client supports --minimized. STARTF_USESHOWWINDOW/SW_HIDE is an
    // additional guard; the window is hidden again after it is created (see hideSpotifyWindows).
    std::wstring commandLine = L"\"" + executable + L"\" --minimized";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    if (CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                       CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return true;
    }

    const HINSTANCE result = ShellExecuteW(nullptr, L"open", executable.c_str(),
                                            L"--minimized", nullptr, SW_HIDE);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

struct HideSpotifyWindowsContext {
    const std::unordered_set<DWORD>* processIds = nullptr;
};

BOOL CALLBACK hideSpotifyWindowProc(HWND window, LPARAM parameter) {
    const auto* context = reinterpret_cast<const HideSpotifyWindowsContext*>(parameter);
    if (!context || !context->processIds || !IsWindowVisible(window)) return TRUE;

    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (context->processIds->find(processId) != context->processIds->end()) {
        // Hiding the top-level Spotify window leaves its audio and GSMTC session running.
        // ShowWindowAsync avoids blocking ShadeTube's media-session worker on Spotify's UI thread.
        ShowWindowAsync(window, SW_HIDE);
    }
    return TRUE;
}

void hideSpotifyWindows() {
    const auto processIds = spotifyProcessIds();
    if (processIds.empty()) return;
    const HideSpotifyWindowsContext context{&processIds};
    EnumWindows(hideSpotifyWindowProc, reinterpret_cast<LPARAM>(&context));
}

// Spotify is a separate process. Apply the player's volume to Spotify's Windows audio
// session rather than changing ShadeTube's own (silent) WASAPI output.
bool applySpotifyVolume(float volume) {
    const auto pids = spotifyProcessIds();
    if (pids.empty()) return false;
    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) || !devices)
        return false;
    ComPtr<IMMDeviceCollection> endpoints;
    if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints))) return false;
    bool applied = false;
    UINT endpointCount = 0;
    if (FAILED(endpoints->GetCount(&endpointCount))) return false;
    for (UINT endpointIndex = 0; endpointIndex < endpointCount; ++endpointIndex) {
        ComPtr<IMMDevice> device;
        if (FAILED(endpoints->Item(endpointIndex, &device)) || !device) continue;
        ComPtr<IAudioSessionManager2> manager;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(manager.GetAddressOf()))) || !manager) continue;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(manager->GetSessionEnumerator(&sessions))) continue;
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
            if (SUCCEEDED(simple->SetMasterVolume(std::clamp(volume, 0.f, 1.f), nullptr))) applied = true;
        }
    }
    return applied;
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

std::string mediaKey(const std::string& title, const std::string& artist, const std::string& album) {
    return normalized(title) + "|" + normalized(artist) + "|" + normalized(album);
}



class ProcessLoopbackActivation final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    HRESULT RuntimeClassInitialize() noexcept {
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        return event_ ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    ~ProcessLoopbackActivation() {
        if (event_) CloseHandle(event_);
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) noexcept override {
        HRESULT result = E_POINTER;
        ComPtr<IAudioClient> activatedClient;
        if (operation) {
            HRESULT activationResult = E_UNEXPECTED;
            ComPtr<IUnknown> activated;
            result = operation->GetActivateResult(&activationResult, &activated);
            if (SUCCEEDED(result)) result = activationResult;
            if (SUCCEEDED(result)) result = activated.As(&activatedClient);
        }
        {
            // ActivateCompleted runs on a COM callback thread; wait() reads on the capture
            // worker. The event signals completion, but protect the C++ objects explicitly too.
            std::lock_guard lock(resultMutex_);
            result_ = result;
            if (SUCCEEDED(result)) audioClient_ = std::move(activatedClient);
        }
        if (event_) SetEvent(event_);
        return S_OK;
    }

    HRESULT wait(ComPtr<IAudioClient>& client) {
        if (!event_) return E_HANDLE;
        const DWORD waitResult = WaitForSingleObject(event_, 10'000);
        if (waitResult != WAIT_OBJECT_0)
            return waitResult == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(ERROR_TIMEOUT)
                                               : HRESULT_FROM_WIN32(GetLastError());
        std::lock_guard lock(resultMutex_);
        if (SUCCEEDED(result_)) client = audioClient_;
        return result_;
    }

private:
    HANDLE event_ = nullptr;
    std::mutex resultMutex_;
    HRESULT result_ = E_PENDING;
    ComPtr<IAudioClient> audioClient_;
};

std::vector<DWORD> spotifyActiveRenderProcessIds() {
    // Process-loopback must target a process that actually owns an active render session.
    // Do not guess a Spotify root process: Spotify can have independent process trees, and
    // INCLUDE_TARGET_PROCESS_TREE only includes the chosen PID and its descendants.
    const auto spotifyPids = spotifyProcessIds();
    if (spotifyPids.empty()) return {};

    std::vector<DWORD> activeIds;
    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&devices))) || !devices)
        return activeIds;

    ComPtr<IMMDeviceCollection> endpoints;
    if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints)) || !endpoints)
        return activeIds;

    UINT endpointCount = 0;
    if (FAILED(endpoints->GetCount(&endpointCount))) return activeIds;
    for (UINT i = 0; i < endpointCount; ++i) {
        ComPtr<IMMDevice> endpoint;
        if (FAILED(endpoints->Item(i, &endpoint)) || !endpoint) continue;
        ComPtr<IAudioSessionManager2> manager;
        if (FAILED(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(manager.GetAddressOf()))) || !manager)
            continue;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(manager->GetSessionEnumerator(&sessions)) || !sessions) continue;
        int sessionCount = 0;
        if (FAILED(sessions->GetCount(&sessionCount))) continue;
        for (int j = 0; j < sessionCount; ++j) {
            ComPtr<IAudioSessionControl> control;
            if (FAILED(sessions->GetSession(j, &control)) || !control) continue;
            AudioSessionState state{};
            if (FAILED(control->GetState(&state)) || state != AudioSessionStateActive) continue;
            ComPtr<IAudioSessionControl2> control2;
            if (FAILED(control.As(&control2)) || !control2) continue;
            DWORD pid = 0;
            if (FAILED(control2->GetProcessId(&pid)) || !spotifyPids.contains(pid)) continue;
            if (std::find(activeIds.begin(), activeIds.end(), pid) == activeIds.end())
                activeIds.push_back(pid);
        }
    }
    return activeIds;
}
HRESULT activateSpotifyProcessLoopback(DWORD processId, ComPtr<IAudioClient>& client) {
    if (processId == 0) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = processId;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT activation{};
    activation.vt = VT_BLOB;
    activation.blob.cbSize = sizeof(params);
    activation.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    ComPtr<ProcessLoopbackActivation> handler;
    HRESULT hr = Microsoft::WRL::MakeAndInitialize<ProcessLoopbackActivation>(&handler);
    if (FAILED(hr) || !handler) return FAILED(hr) ? hr : E_OUTOFMEMORY;

    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                                     &activation, handler.Get(), &operation);
    if (FAILED(hr)) return hr;
    return handler->wait(client);
}

bool loopbackFormatIsFloat(const WAVEFORMATEX* format, bool& isFloat) {
    if (!format) return false;
    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
        return true;
    }
    if (format->wFormatTag == WAVE_FORMAT_PCM) {
        isFloat = false;
        return true;
    }
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
        if (IsEqualGUID(extensible->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            isFloat = true;
            return true;
        }
        if (IsEqualGUID(extensible->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            isFloat = false;
            return true;
        }
    }
    return false;
}

bool decodeLoopbackMono(const BYTE* input, UINT32 frames, const WAVEFORMATEX* format, std::vector<float>& mono) {
    if (!input || !format || format->nChannels == 0 || format->nBlockAlign == 0) return false;
    bool isFloat = false;
    if (!loopbackFormatIsFloat(format, isFloat)) return false;

    const WORD bits = format->wBitsPerSample;
    const size_t bytesPerSample = (bits + 7u) / 8u;
    if (bytesPerSample == 0 || bytesPerSample * format->nChannels > format->nBlockAlign) return false;
    if (isFloat ? (bits != 32 && bits != 64) : (bits != 8 && bits != 16 && bits != 24 && bits != 32))
        return false;

    mono.resize(frames);
    for (UINT32 frame = 0; frame < frames; ++frame) {
        const BYTE* row = input + static_cast<size_t>(frame) * format->nBlockAlign;
        double sum = 0.0;
        for (WORD channel = 0; channel < format->nChannels; ++channel) {
            const BYTE* sample = row + static_cast<size_t>(channel) * bytesPerSample;
            double value = 0.0;
            if (isFloat && bits == 32) {
                float v = 0.f;
                std::memcpy(&v, sample, sizeof(v));
                value = std::isfinite(v) ? v : 0.0;
            } else if (isFloat && bits == 64) {
                double v = 0.0;
                std::memcpy(&v, sample, sizeof(v));
                value = std::isfinite(v) ? v : 0.0;
            } else if (bits == 8) {
                value = (static_cast<int>(sample[0]) - 128) / 128.0;
            } else if (bits == 16) {
                int16_t v = 0;
                std::memcpy(&v, sample, sizeof(v));
                value = static_cast<double>(v) / 32768.0;
            } else if (bits == 24) {
                uint32_t raw = static_cast<uint32_t>(sample[0]) |
                               (static_cast<uint32_t>(sample[1]) << 8) |
                               (static_cast<uint32_t>(sample[2]) << 16);
                const int32_t v = (raw & 0x800000u) ? static_cast<int32_t>(raw | 0xff000000u)
                                                     : static_cast<int32_t>(raw);
                value = static_cast<double>(v) / 8388608.0;
            } else {
                int32_t v = 0;
                std::memcpy(&v, sample, sizeof(v));
                value = static_cast<double>(v) / 2147483648.0;
            }
            sum += value;
        }
        mono[frame] = static_cast<float>(std::clamp(sum / format->nChannels, -1.0, 1.0));
    }
    return true;
}


} // namespace

SpotifyDesktopOutput::SpotifyDesktopOutput(float initialVolume) : volume_(std::clamp(initialVolume, 0.f, 1.f)) {
    // Window hiding must not wait behind asynchronous GSMTC calls in the media-session worker.
    windowHider_ = std::jthread([this](std::stop_token stop) {
        std::mutex waitMutex;
        std::unique_lock lock(waitMutex);
        uint64_t observedGeneration = hideWakeGeneration_.load(std::memory_order_acquire);
        while (!stop.stop_requested()) {
            const bool urgent = GetTickCount64() < hideWindowsUntilMs_.load(std::memory_order_acquire);
            lock.unlock();
            hideSpotifyWindows();
            lock.lock();
            const auto delay = urgent ? std::chrono::milliseconds(50) : std::chrono::milliseconds(500);
            windowHideWake_.wait_for(lock, delay, [&] {
                return stop.stop_requested() ||
                       hideWakeGeneration_.load(std::memory_order_acquire) != observedGeneration;
            });
            observedGeneration = hideWakeGeneration_.load(std::memory_order_acquire);
        }
    });
    worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

SpotifyDesktopOutput::~SpotifyDesktopOutput() {
    if (worker_.joinable()) {
        // ShadeTube is the visible player. Pause the hidden Spotify session before leaving so
        // closing ShadeTube does not leave audio running invisibly in the background.
        {
            std::lock_guard lock(mutex_);
            const bool ownsPlayback = request_.has_value() && tag_.load(std::memory_order_acquire) != 0;
            shutdownRequested_ = true;
            commands_.clear();
            if (ownsPlayback) commands_.push_back({CommandType::Pause, 0});
        }
        wake_.notify_all();
        {
            std::unique_lock lock(mutex_);
            shutdownCondition_.wait_for(lock, std::chrono::seconds(2), [this] { return shutdownComplete_; });
        }
        worker_.request_stop();
        wake_.notify_all();
        worker_.join();
    }
    if (windowHider_.joinable()) {
        windowHider_.request_stop();
        windowHideWake_.notify_all();
        windowHider_.join();
    }
}

void SpotifyDesktopOutput::setEvents(audio::EngineEvents events) {
    std::lock_guard lock(mutex_);
    events_ = std::move(events);
}

void SpotifyDesktopOutput::setTrackChangedHandler(
    std::function<void(const catalog::Track&, uint64_t)> handler) {
    std::lock_guard lock(mutex_);
    trackChangedHandler_ = std::move(handler);
}

void SpotifyDesktopOutput::setPlaybackModesChangedHandler(std::function<void(bool, int)> handler) {
    {
        std::lock_guard lock(mutex_);
        playbackModesChangedHandler_ = std::move(handler);
    }
    playbackModesHandlerGeneration_.fetch_add(1, std::memory_order_acq_rel);
    wake_.notify_all();
}

void SpotifyDesktopOutput::emitPlaybackModesChanged(bool shuffle, int repeatMode) {
    std::function<void(bool, int)> callback;
    {
        std::lock_guard lock(mutex_);
        callback = playbackModesChangedHandler_;
    }
    if (callback) callback(shuffle, repeatMode);
}

void SpotifyDesktopOutput::emitTrackChanged(catalog::Track track, uint64_t tag) {
    std::function<void(const catalog::Track&, uint64_t)> callback;
    {
        std::lock_guard lock(mutex_);
        callback = trackChangedHandler_;
    }
    if (callback && tag) callback(track, tag);
}

void SpotifyDesktopOutput::setShuffle(bool enabled) {
    shuffleEnabled_.store(enabled, std::memory_order_release);
    modesGeneration_.fetch_add(1, std::memory_order_acq_rel);
    wake_.notify_all();
}

void SpotifyDesktopOutput::setRepeatMode(int mode) {
    repeatMode_.store(std::clamp(mode, 0, 2), std::memory_order_release);
    modesGeneration_.fetch_add(1, std::memory_order_acq_rel);
    wake_.notify_all();
}

void SpotifyDesktopOutput::skipNext() { enqueue({CommandType::Next, 0}); }
void SpotifyDesktopOutput::skipPrevious() { enqueue({CommandType::Previous, 0}); }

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
    if (uri.rfind(prefix, 0) != 0 || uri.size() != prefix.size() + 22) {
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
        request.album = track.album.name;
        request.durationMs = std::max<int64_t>(0, track.durationMs);
        request.startMs = std::max<int64_t>(0, startMs);
        request.autoplay = autoplay;
        request.openedAt = std::chrono::steady_clock::now();
        request_ = request;
        commands_.clear();
        volumeDirty_ = true; // a relaunched Spotify audio session needs ShadeTube's stored volume
        positionBaseMs_.store(request.startMs, std::memory_order_relaxed);
        durationMs_.store(request.durationMs, std::memory_order_relaxed);
        positionAt_ = std::chrono::steady_clock::now();
        playing_.store(false, std::memory_order_relaxed);
        tag_.store(source.tag, std::memory_order_release);
        lastPublishedState_ = -1;
    }

    emitState(audio::State::Loading, source.tag);
    // URI activation may restore the already-running Spotify window even when ShellExecute is
    // passed SW_HIDE. Keep hiding its top-level window for a short hand-off window after activation.
    hideWindowsUntilMs_.store(GetTickCount64() + 12'000, std::memory_order_release);
    hideWakeGeneration_.fetch_add(1, std::memory_order_acq_rel);
    windowHideWake_.notify_all();
    const std::wstring targetUri = toWide(uri);
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", targetUri.c_str(), nullptr, nullptr, SW_HIDE);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        {
            std::lock_guard lock(mutex_);
            if (request_ && request_->generation == request.generation) request_.reset();
            tag_.store(0, std::memory_order_release);
            playing_.store(false, std::memory_order_relaxed);
            positionBaseMs_.store(0, std::memory_order_relaxed);
            durationMs_.store(0, std::memory_order_relaxed);
            positionAt_ = std::chrono::steady_clock::now();
        }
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
        // A transport command without an active ShadeTube tag must never target an unrelated Spotify session.
        if (tag_.load(std::memory_order_acquire) == 0) return;
        commands_.push_back(command);
    }
    wake_.notify_all();
}

void SpotifyDesktopOutput::play() { enqueue({CommandType::Play, 0}); }
void SpotifyDesktopOutput::pause() { enqueue({CommandType::Pause, 0}); }

void SpotifyDesktopOutput::stop() {
    uint64_t oldTag = 0;
    {
        std::lock_guard lock(mutex_);
        oldTag = tag_.exchange(0, std::memory_order_acq_rel);
        // Keep the tag, position, timestamp, duration and playing flag on one coherent clock snapshot.
        playing_.store(false, std::memory_order_relaxed);
        positionBaseMs_.store(0, std::memory_order_relaxed);
        positionAt_ = std::chrono::steady_clock::now();
        durationMs_.store(0, std::memory_order_relaxed);
        request_.reset();
        commands_.clear();
        // A Stop with no active ShadeTube tag must not pause an independently started Spotify session.
        if (oldTag) commands_.push_back({CommandType::Pause, 0});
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
    // Read the position, timestamp and playback flag from one coherent poll snapshot.
    std::lock_guard lock(mutex_);
    int64_t position = positionBaseMs_.load(std::memory_order_relaxed);
    if (playing_.load(std::memory_order_relaxed)) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - positionAt_).count();
        position += std::max<int64_t>(0, elapsed);
    }
    const int64_t duration = durationMs_.load(std::memory_order_relaxed);
    return duration > 0 ? std::min(position, duration) : position;
}

int64_t SpotifyDesktopOutput::durationMs() const {
    std::lock_guard lock(mutex_);
    return durationMs_.load(std::memory_order_relaxed);
}


bool SpotifyDesktopOutput::waveform(float* samples, int count, audio::AudioEngine::WaveInfo* info) const {
    if (!samples || count <= 0) return false;
    const int64_t lastSampleMs = visualizerLastSampleMs_.load(std::memory_order_acquire);
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!visualizerCaptureEnabled_.load(std::memory_order_acquire) ||
        !playing_.load(std::memory_order_acquire) || lastSampleMs == 0 || nowMs - lastSampleMs > 250) {
        std::fill(samples, samples + count, 0.f);
        if (info) *info = {visualizerSpectrum_.sampleRate(), 0};
        return false;
    }
    const size_t available = std::min<size_t>(static_cast<size_t>(count), audio::Spectrum::kHistory);
    const uint64_t position = visualizerSpectrum_.snapshot(samples, available);
    if (available < static_cast<size_t>(count))
        std::fill(samples + available, samples + count, 0.f);
    if (info) *info = {visualizerSpectrum_.sampleRate(), position};
    return true;
}

void SpotifyDesktopOutput::setLoopbackCaptureActive(bool enabled) {
    const bool wasEnabled = visualizerCaptureEnabled_.exchange(enabled, std::memory_order_acq_rel);
    if (wasEnabled == enabled) return;

    if (enabled) {
        visualizerLastSampleMs_.store(0, std::memory_order_release);
        if (visualizerCaptureWorker_.joinable()) visualizerCaptureWorker_.join();
        visualizerSpectrum_.pushSilence(audio::Spectrum::kHistory);
        visualizerCaptureWorker_ = std::jthread([this](std::stop_token stop) { captureVisualizerAudio(stop); });
    } else if (visualizerCaptureWorker_.joinable()) {
        visualizerCaptureWorker_.request_stop();
        visualizerCaptureWorker_.join();
    }
}

void SpotifyDesktopOutput::captureVisualizerAudio(std::stop_token stop) {
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
        ST_LOG_WARN("visualizer", "Process-loopback COM initialization failed: 0x{:08X}",
                    static_cast<uint32_t>(comResult));
        return;
    }
    const bool uninitializeCom = SUCCEEDED(comResult);

    bool loggedCaptureFailure = false;
    DWORD activeProcessId = 0;
    while (!stop.stop_requested()) {
        const std::vector<DWORD> activeProcessIds = spotifyActiveRenderProcessIds();
        if (activeProcessIds.empty()) {
            if (!loggedCaptureFailure) {
                ST_LOG_WARN("visualizer", "Spotify has no active Windows render-session PID yet; "
                                          "waiting before starting process-loopback capture");
                loggedCaptureFailure = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            continue;
        }
        const DWORD processId = activeProcessIds.front();
        if (loggedCaptureFailure) {
            ST_LOG_INFO("visualizer", "Spotify render session found: PID {} ({} active Spotify render-session process(es))",
                        processId, activeProcessIds.size());
        }

        ComPtr<IAudioClient> client;
        HRESULT hr = activateSpotifyProcessLoopback(processId, client);
        if (SUCCEEDED(hr) && client) {
            // The process-loopback virtual endpoint does not reliably implement GetMixFormat.
            // Follow Microsoft's ApplicationLoopback sample: request a known PCM format and let the
            // audio engine convert the Spotify render stream into it.
            WAVEFORMATEX captureFormat{};
            captureFormat.wFormatTag = WAVE_FORMAT_PCM;
            captureFormat.nChannels = 2;
            captureFormat.nSamplesPerSec = 44100;
            captureFormat.wBitsPerSample = 16;
            captureFormat.nBlockAlign = captureFormat.nChannels * captureFormat.wBitsPerSample / 8;
            captureFormat.nAvgBytesPerSec = captureFormat.nSamplesPerSec * captureFormat.nBlockAlign;
            WAVEFORMATEX* format = &captureFormat;

            HANDLE event = nullptr;
            ComPtr<IAudioCaptureClient> capture;
            bool started = false;
            event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!event) hr = HRESULT_FROM_WIN32(GetLastError());
            if (SUCCEEDED(hr) && event) {
                // Shared-mode event-driven WASAPI streams require both duration parameters to be zero.
                // AUTOCONVERTPCM lets the process-loopback endpoint deliver this known PCM format.
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_NOPERSIST,
                                        0, 0, format, nullptr);
            }
            if (SUCCEEDED(hr) && event) hr = client->SetEventHandle(event);
            if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&capture));
            bool isFloat = false;
            if (SUCCEEDED(hr) && (!loopbackFormatIsFloat(format, isFloat) ||
                                  format->nChannels == 0 || format->nBlockAlign == 0))
                hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
            if (SUCCEEDED(hr)) {
                hr = client->Start();
                started = SUCCEEDED(hr);
            }

            if (SUCCEEDED(hr) && started) {
                visualizerSpectrum_.setSampleRate(format->nSamplesPerSec);
                ST_LOG_INFO("visualizer", "Spotify process-loopback active: render-session PID {} plus child processes, "
                                          "{} Hz, {} channels; {} active Spotify render PID(s) detected",
                            processId, format->nSamplesPerSec, format->nChannels, activeProcessIds.size());
                loggedCaptureFailure = false;
                activeProcessId = processId;
                std::vector<float> mono;
                bool loggedFirstPacket = false;
                bool loggedFirstSignal = false;
                uint64_t packetCount = 0;
                uint64_t silentPacketCount = 0;
                float maxObservedPeak = 0.f;
                const auto captureStartedAt = std::chrono::steady_clock::now();
                auto nextProcessCheck = captureStartedAt + std::chrono::seconds(2);
                bool loggedNoPackets = false;
                bool loggedOnlySilence = false;
                while (!stop.stop_requested()) {
                    const DWORD wait = WaitForSingleObject(event, 100);
                    if (wait == WAIT_TIMEOUT) {
                        // Spotify can be relaunched while ShadeTube stays open. Re-check the
                        // exact process that owns an active render session, not an arbitrary root.
                        const auto now = std::chrono::steady_clock::now();
                        if (!loggedNoPackets && !loggedFirstPacket &&
                            now - captureStartedAt >= std::chrono::seconds(3)) {
                            ST_LOG_WARN("visualizer", "Spotify process-loopback started for PID {} but Windows "
                                                      "has not signalled an audio packet after 3 seconds",
                                        activeProcessId);
                            loggedNoPackets = true;
                        }
                        if (now >= nextProcessCheck) {
                            nextProcessCheck = now + std::chrono::seconds(2);
                            const auto currentProcessIds = spotifyActiveRenderProcessIds();
                            if (std::find(currentProcessIds.begin(), currentProcessIds.end(), activeProcessId) ==
                                currentProcessIds.end()) {
                                hr = HRESULT_FROM_WIN32(ERROR_PROCESS_ABORTED);
                                break;
                            }
                        }
                        continue;
                    }
                    if (wait != WAIT_OBJECT_0) {
                        hr = HRESULT_FROM_WIN32(GetLastError());
                        break;
                    }

                    UINT32 packetFrames = 0;
                    hr = capture->GetNextPacketSize(&packetFrames);
                    if (FAILED(hr)) break;
                    while (packetFrames > 0 && !stop.stop_requested()) {
                        BYTE* data = nullptr;
                        UINT32 frames = 0;
                        DWORD flags = 0;
                        hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                        if (FAILED(hr)) break;
                        float peak = 0.f;
                        ++packetCount;
                        if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0) {
                            ++silentPacketCount;
                            visualizerSpectrum_.pushSilence(frames);
                        } else if (decodeLoopbackMono(data, frames, format, mono)) {
                            for (const float sample : mono) peak = std::max(peak, std::fabs(sample));
                            maxObservedPeak = std::max(maxObservedPeak, peak);
                            visualizerSpectrum_.push(mono.data(), mono.size(), 1);
                        } else {
                            hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
                        }
                        if (SUCCEEDED(hr) && frames > 0) {
                            visualizerLastSampleMs_.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_release);
                            if (!loggedFirstPacket) {
                                ST_LOG_INFO("visualizer", "Spotify process-loopback first packet: {} frames, flags 0x{:08X}, peak {:.4f}",
                                            frames, flags, peak);
                                loggedFirstPacket = true;
                            }
                            if (!loggedFirstSignal && peak > 0.001f) {
                                ST_LOG_INFO("visualizer", "Spotify process-loopback received non-silent audio: peak {:.4f}", peak);
                                loggedFirstSignal = true;
                            }
                            if (!loggedOnlySilence && !loggedFirstSignal &&
                                std::chrono::steady_clock::now() - captureStartedAt >= std::chrono::seconds(3)) {
                                ST_LOG_WARN("visualizer", "Spotify process-loopback is receiving packets for PID {}, "
                                                          "but no sample has exceeded 0.001 in 3 seconds "
                                                          "(packets {}, silent {}, max peak {:.5f})",
                                            activeProcessId, packetCount, silentPacketCount, maxObservedPeak);
                                loggedOnlySilence = true;
                            }
                        }
                        const HRESULT releaseResult = capture->ReleaseBuffer(frames);
                        if (FAILED(hr) || FAILED(releaseResult)) {
                            if (SUCCEEDED(hr)) hr = releaseResult;
                            break;
                        }
                        hr = capture->GetNextPacketSize(&packetFrames);
                        if (FAILED(hr)) break;
                    }
                    if (FAILED(hr)) break;
                }
                client->Stop();
                started = false;
            }

            if (started) client->Stop();
            if (event) CloseHandle(event);
            // format points to captureFormat on this stack; no CoTaskMemFree is needed.
        }

        if (!stop.stop_requested() && !loggedCaptureFailure) {
            ST_LOG_WARN("visualizer", "Spotify process-loopback capture unavailable (HRESULT 0x{:08X}); "
                                     "system audio will not be used as a fallback",
                        static_cast<uint32_t>(hr));
            loggedCaptureFailure = true;
        }
        if (!stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }

    if (uninitializeCom) CoUninitialize();
}

void SpotifyDesktopOutput::setVisualizerCaptureEnabled(bool enabled) {
    visualizerCaptureRequested_.store(enabled, std::memory_order_release);
    visualizerRequestGeneration_.fetch_add(1, std::memory_order_acq_rel);
    wake_.notify_all();
}

audio::AudioEngine::Clock SpotifyDesktopOutput::clock() const {
    audio::AudioEngine::Clock result;
    std::lock_guard lock(mutex_);

    // Read every part of the clock from the same GSMTC poll. Otherwise the player bar / lyrics
    // can pair the new position with the previous poll's playing flag or track tag.
    const auto now = std::chrono::steady_clock::now();
    const bool isPlaying = playing_.load(std::memory_order_relaxed);
    int64_t position = positionBaseMs_.load(std::memory_order_relaxed);
    if (isPlaying) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - positionAt_).count();
        position += std::max<int64_t>(0, elapsed);
    }

    const int64_t duration = durationMs_.load(std::memory_order_relaxed);
    if (duration > 0) position = std::min(position, duration);
    result.tag = tag_.load(std::memory_order_acquire);
    result.posMs = static_cast<double>(std::max<int64_t>(0, position));
    result.atMs = audio::AudioEngine::qpcNowMs();
    result.rate = isPlaying ? 1.0 : 0.0;
    return result;
}

void SpotifyDesktopOutput::run(std::stop_token stop) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (const std::exception& e) {
        ST_LOG_ERROR("spotify-desktop", "COM initialization failed: {}", e.what());
        {
            std::lock_guard lock(mutex_);
            shutdownComplete_ = true;
        }
        shutdownCondition_.notify_all();
        return;
    }

    // ShadeTube owns the visible UI; start the official Spotify client once in the background.
    // If this install does not expose a direct executable path (some Store configurations), URI
    // activation on the first Play request remains the fallback.
    if (spotifyProcessIds().empty()) {
        if (launchSpotifyMinimized()) {
            ST_LOG_INFO("spotify-desktop", "started Spotify in minimized background mode");
        } else {
            ST_LOG_INFO("spotify-desktop", "Spotify executable path unavailable; will use URI activation on first track");
        }
    } else {
        ST_LOG_INFO("spotify-desktop", "reusing the existing Spotify process");
    }
    hideWindowsUntilMs_.store(GetTickCount64() + 8'000, std::memory_order_release);
    hideWakeGeneration_.fetch_add(1, std::memory_order_acq_rel);
    windowHideWake_.notify_all();

    wm::GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
    auto nextManagerAttempt = std::chrono::steady_clock::time_point{};
    auto nextVolumeApply = std::chrono::steady_clock::time_point{};
    auto nextModesRetry = std::chrono::steady_clock::time_point{};
    auto endCandidateAt = std::chrono::steady_clock::time_point{};
    uint64_t appliedModesGeneration = 0;
    uint64_t confirmedGeneration = 0;
    uint64_t endedGeneration = 0;
    uint64_t pendingGeneration = 0;
    std::string lastMedia;
    std::optional<bool> lastObservedShuffle;
    std::optional<int> lastObservedRepeat;
    uint64_t lastModesHandlerGeneration = std::numeric_limits<uint64_t>::max();
    int64_t lastPosition = 0;
    int64_t lastDuration = 0;
    bool volumePending = true;
    // Commands are held locally until the requested track is confirmed. They are scoped to
    // one request generation, so a stale Pause/Seek cannot leak into the next song.
    std::deque<Command> pendingCommands;
    uint64_t handledVisualizerRequestGeneration =
        visualizerRequestGeneration_.load(std::memory_order_acquire);

    while (!stop.stop_requested()) {
        std::deque<Command> freshCommands;
        std::optional<Request> request;
        bool shuttingDown = false;
        {
            std::unique_lock lock(mutex_);
            const auto pollInterval = GetTickCount64() <
                    hideWindowsUntilMs_.load(std::memory_order_acquire)
                ? std::chrono::milliseconds(50)
                : std::chrono::milliseconds(250);
            wake_.wait_for(lock, pollInterval, [&] {
                return stop.stop_requested() || !commands_.empty() || volumeDirty_ ||
                   visualizerRequestGeneration_.load(std::memory_order_acquire) !=
                       handledVisualizerRequestGeneration;
            });
            if (stop.stop_requested()) break;
            freshCommands = std::move(commands_);
            commands_.clear();
            request = request_;
            shuttingDown = shutdownRequested_;
            if (volumeDirty_) {
                volumeDirty_ = false;
                volumePending = true;
                nextVolumeApply = {};
            }
        }

        if (request && request->tag != tag_.load(std::memory_order_acquire)) request.reset();
        const uint64_t requestGeneration = request ? request->generation : 0;
        if (requestGeneration != pendingGeneration) {
            pendingCommands.clear();
            pendingGeneration = requestGeneration;
            endCandidateAt = {};
        }
        std::deque<Command> commands = std::move(pendingCommands);
        commands.insert(commands.end(), freshCommands.begin(), freshCommands.end());
        const bool requestActive = request && request->tag == tag_.load(std::memory_order_acquire);
        const uint64_t visualizerRequestGeneration =
            visualizerRequestGeneration_.load(std::memory_order_acquire);
        bool captureShouldRun = false;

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
            // Apply ShadeTube's shuffle / repeat controls to Spotify's own playback session.
            const uint64_t desiredModesGeneration = modesGeneration_.load(std::memory_order_acquire);
            if (requestActive && desiredModesGeneration != appliedModesGeneration && now >= nextModesRetry) {
                try {
                    const int mode = repeatMode_.load(std::memory_order_acquire);
                    const auto repeat = mode == 2
                        ? winrt::Windows::Media::MediaPlaybackAutoRepeatMode::Track
                        : mode == 1
                            ? winrt::Windows::Media::MediaPlaybackAutoRepeatMode::List
                            : winrt::Windows::Media::MediaPlaybackAutoRepeatMode::None;
                    const bool shuffleOk = session.TryChangeShuffleActiveAsync(
                        shuffleEnabled_.load(std::memory_order_acquire)).get();
                    const bool repeatOk = session.TryChangeAutoRepeatModeAsync(repeat).get();
                    if (shuffleOk && repeatOk) {
                        appliedModesGeneration = desiredModesGeneration;
                    } else {
                        ST_LOG_WARN("spotify-desktop", "Spotify rejected a shuffle/repeat setting");
                        nextModesRetry = now + std::chrono::seconds(2);
                    }
                } catch (const std::exception& e) {
                    ST_LOG_WARN("spotify-desktop", "could not apply Spotify shuffle/repeat settings: {}", e.what());
                    nextModesRetry = now + std::chrono::seconds(2);
                }
            }
            try {
                // Read the selected session before issuing commands. A Spotify session can exist
                // while the URI launch is still switching away from the song that was playing.
                const auto properties = session.TryGetMediaPropertiesAsync().get();
                const auto timeline = session.GetTimelineProperties();
                const auto timelineReadAt = std::chrono::steady_clock::now();
                // GSMTC Position is current as of LastUpdatedTime, not as of this polling pass.
                auto timelineAge = winrt::clock::now() - timeline.LastUpdatedTime();
                if (timelineAge < winrt::clock::duration::zero()) timelineAge = winrt::clock::duration::zero();
                const auto maxTimelineAge =
                    std::chrono::duration_cast<winrt::clock::duration>(std::chrono::seconds(10));
                timelineAge = std::min(timelineAge, maxTimelineAge);
                const auto timelineSampleAt = timelineReadAt -
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(timelineAge);
                const auto playback = session.GetPlaybackInfo();
                const std::string title = winrt::to_string(properties.Title());
                const std::string artist = winrt::to_string(properties.Artist());
                const std::string album = winrt::to_string(properties.AlbumTitle());
                const std::string appId = winrt::to_string(session.SourceAppUserModelId());
                const std::string key = mediaKey(title, artist, album);

                // Reflect Spotify's current settings instead of forcing its shuffle/repeat state off at launch.
                const auto reportedShuffle = playback.IsShuffleActive();
                const auto reportedRepeat = playback.AutoRepeatMode();
                if (requestActive && reportedShuffle && reportedRepeat) {
                    const bool shuffle = reportedShuffle.Value();
                    const auto nativeRepeat = reportedRepeat.Value();
                    const int repeat = nativeRepeat == winrt::Windows::Media::MediaPlaybackAutoRepeatMode::Track ? 2
                                     : nativeRepeat == winrt::Windows::Media::MediaPlaybackAutoRepeatMode::List ? 1 : 0;
                    const uint64_t handlerGeneration = playbackModesHandlerGeneration_.load(std::memory_order_acquire);
                    if (!lastObservedShuffle || !lastObservedRepeat || *lastObservedShuffle != shuffle ||
                        *lastObservedRepeat != repeat || lastModesHandlerGeneration != handlerGeneration) {
                        lastObservedShuffle = shuffle;
                        lastObservedRepeat = repeat;
                        lastModesHandlerGeneration = handlerGeneration;
                        emitPlaybackModesChanged(shuffle, repeat);
                    }
                }

                const int64_t position = std::max<int64_t>(0, (timeline.Position() - timeline.StartTime()).count() / 10000);
                const int64_t duration = std::max<int64_t>(
                    0, (timeline.EndTime() - timeline.StartTime()).count() / 10000);
                const bool wasPlayingAtTimelineSample =
                    playback.PlaybackStatus() == wm::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                bool isPlaying = wasPlayingAtTimelineSample;

                if (request && !requestActive) commands.clear();

                bool justConfirmed = false;
                bool positionWasExplicitlySet = false;
                int64_t publishedPosition = position;
                if (requestActive && matchesTrack(request->title, request->artist, request->album, title, artist, album)) {
                    if (confirmedGeneration != request->generation) {
                        confirmedGeneration = request->generation;
                        endedGeneration = 0;
                        lastMedia = key;
                        lastPosition = position;
                        lastDuration = duration > 0 ? duration : request->durationMs;
                        endCandidateAt = {};
                        publishedPosition = request->startMs;
                        positionWasExplicitlySet = true;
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

                    if (changedTrack && !title.empty()) {
                        // Spotify selected the next item itself (Autoplay, its own queue, or a native
                        // skip). Mirror now-playing metadata without firing onEnded: ShadeTube must
                        // not replace Spotify's recommendation with a separate queue advance.
                        catalog::Track observed;
                        observed.id = "spotify:external:" + key;
                        observed.name = title;
                        if (!artist.empty()) observed.artists = {{ "", artist }};
                        observed.album.name = album;
                        observed.durationMs = static_cast<int>(std::clamp<int64_t>(
                            duration, 0, std::numeric_limits<int>::max()));
                        observed.trackNumber = static_cast<int>(properties.TrackNumber());
                        observed.playable = false; // GSMTC supplies display metadata, not the Spotify track URI.
                        // Update the observed identity immediately. Without this, the same GSMTC
                        // metadata is reported on every 250 ms poll and ShadeTube appends duplicates.
                        lastMedia = key;
                        lastPosition = position;
                        lastDuration = duration > 0 ? duration : request->durationMs;
                        endCandidateAt = {};
                        emitTrackChanged(std::move(observed), request->tag);
                    } else if (stoppedAtEnd && (reachedEnd || endCandidateAt != std::chrono::steady_clock::time_point{})) {
                        // Autoplay may publish its next item a little after the outgoing session
                        // reports Stopped. Wait briefly before allowing ShadeTube to advance.
                        if (endCandidateAt == std::chrono::steady_clock::time_point{}) {
                            endCandidateAt = now;
                        } else if (now - endCandidateAt >= std::chrono::milliseconds(1500)) {
                            endedGeneration = request->generation;
                            emitEnded(request->tag);
                        }
                    } else if (!stoppedAtEnd) {
                        endCandidateAt = {};
                    }
                }

                if (requestActive && confirmedGeneration != request->generation &&
                    now - request->openedAt > std::chrono::seconds(60) &&
                    endedGeneration != request->generation) {
                    endedGeneration = request->generation;
                    emitError(request->tag, "Spotify Desktop did not confirm the requested track within 60 seconds.");
                }

                const bool controlsReady = !requestActive || confirmedGeneration == request->generation || shuttingDown;
                if (controlsReady) {
                    for (const auto& command : commands) {
                        switch (command.type) {
                        case CommandType::Play:
                            if (endedGeneration == request->generation) { endedGeneration = 0; endCandidateAt = {}; }
                            if (session.TryPlayAsync().get()) isPlaying = true;
                            break;
                        case CommandType::Pause:
                            if (session.TryPauseAsync().get()) isPlaying = false;
                            break;
                        case CommandType::Next:
                            if (endedGeneration == request->generation) { endedGeneration = 0; endCandidateAt = {}; }
                            (void)session.TrySkipNextAsync().get();
                            break;
                        case CommandType::Previous:
                            if (endedGeneration == request->generation) { endedGeneration = 0; endCandidateAt = {}; }
                            (void)session.TrySkipPreviousAsync().get();
                            break;
                        case CommandType::Seek:
                            if (session.TryChangePlaybackPositionAsync(command.positionMs * 10000).get()) {
                                publishedPosition = command.positionMs;
                                positionWasExplicitlySet = true;
                            }
                            break;
                        }
                    }
                } else if (endedGeneration != request->generation) {
                    pendingCommands = std::move(commands);
                }

                if (requestActive && confirmedGeneration == request->generation) {
                    const auto positionAnchorAt = std::chrono::steady_clock::now();
                    if (!positionWasExplicitlySet && wasPlayingAtTimelineSample) {
                        const auto sampleAge = std::chrono::duration_cast<std::chrono::milliseconds>(
                            positionAnchorAt - timelineSampleAt).count();
                        publishedPosition += std::max<int64_t>(0, sampleAge);
                    }
                    {
                        std::lock_guard lock(mutex_);
                        positionBaseMs_.store(publishedPosition, std::memory_order_relaxed);
                        durationMs_.store(duration > 0 ? duration : request->durationMs,
                                          std::memory_order_relaxed);
                        positionAt_ = positionAnchorAt;
                        playing_.store(isPlaying, std::memory_order_relaxed);
                    }
                    captureShouldRun = isPlaying &&
                        visualizerCaptureRequested_.load(std::memory_order_acquire);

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
                    {
                        std::lock_guard lock(mutex_);
                        playing_.store(false, std::memory_order_relaxed);
                    }
                    if (!requestActive) lastPublishedState_ = -1;
                }

                // Do not alter the Spotify audio session until it confirms this ShadeTube request.
                // Retry if GSMTC is ready before Windows exposes the corresponding audio session.
                if (requestActive && confirmedGeneration == request->generation &&
                    volumePending && now >= nextVolumeApply) {
                    if (applySpotifyVolume(volume_.load(std::memory_order_relaxed))) volumePending = false;
                    else nextVolumeApply = now + std::chrono::seconds(2);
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
                captureShouldRun = false;
            }
        } else {
            appliedModesGeneration = 0;
            lastObservedShuffle.reset();
            lastObservedRepeat.reset();
            lastModesHandlerGeneration = std::numeric_limits<uint64_t>::max();
            // Spotify may take a few polling cycles to expose GSMTC after ShellExecute. Defer
            // commands only while this exact request is active; a Stop with no session is a no-op.
            if (request && request->tag == tag_.load(std::memory_order_acquire) &&
                confirmedGeneration != request->generation && endedGeneration != request->generation) {
                pendingCommands = std::move(commands);
            }

            {
                std::lock_guard lock(mutex_);
                playing_.store(false, std::memory_order_relaxed);
            }
            if (request && request->tag == tag_.load(std::memory_order_acquire) &&
                confirmedGeneration != request->generation &&
                now - request->openedAt > std::chrono::seconds(60) &&
                endedGeneration != request->generation) {
                endedGeneration = request->generation;
                emitError(request->tag, "Spotify Desktop did not expose a media session within 60 seconds.");
            }
            // Without a confirmed GSMTC session, keep the volume pending; don't touch another Spotify session.
        }

        setLoopbackCaptureActive(captureShouldRun);
        handledVisualizerRequestGeneration = visualizerRequestGeneration;
        if (shuttingDown) {
            {
                std::lock_guard lock(mutex_);
                shutdownComplete_ = true;
            }
            shutdownCondition_.notify_all();
            break;
        }
    }

    setLoopbackCaptureActive(false);
    manager = nullptr;
    winrt::uninit_apartment();
    {
        std::lock_guard lock(mutex_);
        shutdownComplete_ = true;
    }
    shutdownCondition_.notify_all();
}

} // namespace st::app
