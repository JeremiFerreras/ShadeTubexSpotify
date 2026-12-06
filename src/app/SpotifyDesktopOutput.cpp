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

DWORD windowsBuildNumber() {
    // GetVersionEx can be manifest-limited; RtlGetVersion reports the actual OS build.
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto getVersion = ntdll
        ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))
        : nullptr;
    if (!getVersion) return 0;
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    return getVersion(&version) == 0 ? version.dwBuildNumber : 0;
}

std::vector<DWORD> spotifyActiveRenderProcessTreeRoots() {
    struct ProcessInfo { DWORD parent = 0; };
    std::unordered_map<DWORD, ProcessInfo> processes;
    std::unordered_set<DWORD> spotifyPids;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return {};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            processes.emplace(entry.th32ProcessID, ProcessInfo{entry.th32ParentProcessID});
            if (_wcsicmp(entry.szExeFile, L"Spotify.exe") == 0)
                spotifyPids.insert(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (spotifyPids.empty()) return {};

    // Process-loopback captures one PID and its descendants. Find every distinct Spotify
    // process-tree root that has an active render session, not merely the first session PID.
    auto rootFor = [&](DWORD processId) {
        std::unordered_set<DWORD> visited;
        while (processId && visited.insert(processId).second) {
            const auto it = processes.find(processId);
            if (it == processes.end() || !spotifyPids.contains(it->second.parent)) break;
            processId = it->second.parent;
        }
        return processId;
    };

    std::vector<DWORD> activeRoots;
    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&devices))) || !devices)
        return activeRoots;

    ComPtr<IMMDeviceCollection> endpoints;
    if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints)) || !endpoints)
        return activeRoots;

    UINT endpointCount = 0;
    if (FAILED(endpoints->GetCount(&endpointCount))) return activeRoots;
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
            const DWORD root = rootFor(pid);
            if (root && std::find(activeRoots.begin(), activeRoots.end(), root) == activeRoots.end())
                activeRoots.push_back(root);
        }
    }
    std::sort(activeRoots.begin(), activeRoots.end());
    return activeRoots;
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
    {
        std::lock_guard lock(mutex_);
        events_ = std::move(events);
    }
    callbackGeneration_.fetch_add(1, std::memory_order_acq_rel);
    wake_.notify_all();
}

void SpotifyDesktopOutput::setTrackChangedHandler(
    std::function<void(const catalog::Track&, uint64_t)> handler) {
    {
        std::lock_guard lock(mutex_);
        trackChangedHandler_ = std::move(handler);
    }
    callbackGeneration_.fetch_add(1, std::memory_order_acq_rel);
    wake_.notify_all();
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
    const DWORD build = windowsBuildNumber();
    // Microsoft documents process-loopback as requiring build 20348+, but the official sample
    // has also been reported working on Windows 10 22H2 (19045). Warn, then test activation
    // and trust the actual HRESULT rather than rejecting a possibly backported implementation.
    if (build == 0) {
        ST_LOG_WARN("visualizer", "Could not determine Windows build before process-loopback activation");
    } else if (build < 20348) {
        ST_LOG_WARN("visualizer", "Windows build {} is below the documented process-loopback minimum 20348; "
                                  "attempting activation anyway because support may be backported",
                    build);
    }

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
        ST_LOG_WARN("visualizer", "Process-loopback COM initialization failed: 0x{:08X}",
                    static_cast<uint32_t>(comResult));
        return;
    }
    const bool uninitializeCom = SUCCEEDED(comResult);

    struct ProcessCapture {
        DWORD processId = 0;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioCaptureClient> capture;
        HANDLE event = nullptr;
        bool started = false;
        WAVEFORMATEX format{};
        bool loggedFirstPacket = false;
        bool loggedFirstSignal = false;
        bool loggedSilence = false;
        uint64_t packetCount = 0;
        uint64_t silentPacketCount = 0;
        float maxPeak = 0.f;
    };

    bool loggedNoSpotifyRenderSession = false;
    bool loggedStartFailure = false;
    while (!stop.stop_requested()) {
        const std::vector<DWORD> processRoots = spotifyActiveRenderProcessTreeRoots();
        if (processRoots.empty()) {
            if (!loggedNoSpotifyRenderSession) {
                ST_LOG_WARN("visualizer", "Spotify has no active Windows render-session process tree yet; "
                                          "waiting before starting process-loopback capture");
                loggedNoSpotifyRenderSession = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            continue;
        }

        std::vector<ProcessCapture> streams;
        streams.reserve(std::min<size_t>(processRoots.size(), MAXIMUM_WAIT_OBJECTS));
        for (const DWORD processId : processRoots) {
            if (streams.size() >= MAXIMUM_WAIT_OBJECTS) {
                ST_LOG_WARN("visualizer", "Spotify exposed more than {} active render process trees; "
                                          "additional trees will not be captured", MAXIMUM_WAIT_OBJECTS);
                break;
            }

            ProcessCapture stream;
            stream.processId = processId;
            const char* failedStage = "ActivateAudioInterfaceAsync";
            HRESULT hr = activateSpotifyProcessLoopback(processId, stream.client);
            if (SUCCEEDED(hr) && !stream.client) hr = E_NOINTERFACE;
            if (SUCCEEDED(hr) && stream.client) {
                // The process-loopback virtual endpoint does not reliably implement GetMixFormat.
                // Follow Microsoft's ApplicationLoopback sample: request known PCM and let the
                // audio engine convert Spotify's render stream into it.
                stream.format.wFormatTag = WAVE_FORMAT_PCM;
                stream.format.nChannels = 2;
                stream.format.nSamplesPerSec = 44100;
                stream.format.wBitsPerSample = 16;
                stream.format.nBlockAlign = stream.format.nChannels * stream.format.wBitsPerSample / 8;
                stream.format.nAvgBytesPerSec = stream.format.nSamplesPerSec * stream.format.nBlockAlign;

                stream.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                failedStage = "CreateEventW";
                if (!stream.event) hr = HRESULT_FROM_WIN32(GetLastError());
                if (SUCCEEDED(hr)) {
                    // Match Microsoft's ApplicationLoopback sample flags exactly. NOPERSIST is
                    // a rendering-session persistence flag and is rejected for this loopback
                    // capture stream with AUDCLNT_E_INVALID_STREAM_FLAG (0x88890021).
                    failedStage = "IAudioClient::Initialize";
                    // Shared-mode event-driven WASAPI streams require both duration parameters to be zero.
                    hr = stream.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                                   AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                                       AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                                   0, 0, &stream.format, nullptr);
                }
                if (SUCCEEDED(hr)) {
                    failedStage = "IAudioClient::SetEventHandle";
                    hr = stream.client->SetEventHandle(stream.event);
                }
                if (SUCCEEDED(hr)) {
                    failedStage = "IAudioClient::GetService";
                    hr = stream.client->GetService(IID_PPV_ARGS(&stream.capture));
                }
                if (SUCCEEDED(hr)) {
                    failedStage = "IAudioClient::Start";
                    hr = stream.client->Start();
                    stream.started = SUCCEEDED(hr);
                }
            }
            if (SUCCEEDED(hr) && stream.started) {
                visualizerSpectrum_.setSampleRate(44100);
                ST_LOG_INFO("visualizer", "Spotify process-loopback active: tree root PID {} plus children, "
                                          "44100 Hz PCM; capturing {} active Spotify process tree(s)",
                            processId, processRoots.size());
                streams.push_back(std::move(stream));
                loggedStartFailure = false;
            } else {
                ST_LOG_WARN("visualizer", "Spotify process-loopback could not start for tree root PID {} at {} "
                                          "(HRESULT 0x{:08X})", processId, failedStage, static_cast<uint32_t>(hr));
                if (stream.started && stream.client) stream.client->Stop();
                if (stream.event) CloseHandle(stream.event);
            }
        }

        if (streams.empty()) {
            if (!loggedStartFailure) {
                ST_LOG_WARN("visualizer", "No Spotify process-loopback stream could be started; retrying");
                loggedStartFailure = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        std::vector<HANDLE> events;
        events.reserve(streams.size());
        for (const auto& stream : streams) events.push_back(stream.event);

        auto nextProcessCheck = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        const auto captureStartedAt = std::chrono::steady_clock::now();
        bool loggedNoPackets = false;
        bool rebind = false;
        HRESULT captureError = S_OK;
        std::vector<float> mono;

        while (!stop.stop_requested()) {
            const DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(),
                                                      FALSE, 100);
            if (wait == WAIT_TIMEOUT) {
                const auto now = std::chrono::steady_clock::now();
                if (!loggedNoPackets && now - captureStartedAt >= std::chrono::seconds(3)) {
                    for (const auto& stream : streams) {
                        if (stream.packetCount == 0) {
                            ST_LOG_WARN("visualizer", "Spotify process-loopback tree PID {} has not delivered "
                                                      "an audio packet after 3 seconds",
                                        stream.processId);
                        } else if (!stream.loggedFirstSignal) {
                            ST_LOG_WARN("visualizer", "Spotify process-loopback tree PID {} has packets but only "
                                                      "silent/near-silent samples (packets {}, silent {}, max peak {:.5f})",
                                        stream.processId, stream.packetCount, stream.silentPacketCount, stream.maxPeak);
                        }
                    }
                    loggedNoPackets = true;
                }
                if (now >= nextProcessCheck) {
                    nextProcessCheck = now + std::chrono::seconds(2);
                    if (spotifyActiveRenderProcessTreeRoots() != processRoots) {
                        rebind = true;
                        break;
                    }
                }
                continue;
            }

            if (wait < WAIT_OBJECT_0 ||
                wait >= WAIT_OBJECT_0 + static_cast<DWORD>(streams.size())) {
                captureError = wait == WAIT_FAILED ? HRESULT_FROM_WIN32(GetLastError()) : E_UNEXPECTED;
                break;
            }

            ProcessCapture& stream = streams[wait - WAIT_OBJECT_0];
            UINT32 packetFrames = 0;
            captureError = stream.capture->GetNextPacketSize(&packetFrames);
            if (FAILED(captureError)) break;
            while (packetFrames > 0 && !stop.stop_requested()) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                captureError = stream.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(captureError)) break;

                float peak = 0.f;
                ++stream.packetCount;
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0) {
                    ++stream.silentPacketCount;
                    visualizerSpectrum_.pushSilence(frames);
                } else if (decodeLoopbackMono(data, frames, &stream.format, mono)) {
                    for (const float sample : mono) peak = std::max(peak, std::fabs(sample));
                    visualizerSpectrum_.push(mono.data(), mono.size(), 1);
                    stream.maxPeak = std::max(stream.maxPeak, peak);
                } else {
                    captureError = AUDCLNT_E_UNSUPPORTED_FORMAT;
                }

                if (SUCCEEDED(captureError) && frames > 0) {
                    visualizerLastSampleMs_.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_release);
                    if (!stream.loggedFirstPacket) {
                        ST_LOG_INFO("visualizer", "Spotify process-loopback first packet: PID {}, {} frames, flags 0x{:08X}, peak {:.4f}",
                                    stream.processId, frames, flags, peak);
                        stream.loggedFirstPacket = true;
                    }
                    if (!stream.loggedFirstSignal && peak > 0.001f) {
                        ST_LOG_INFO("visualizer", "Spotify process-loopback received non-silent audio from PID {}: peak {:.4f}",
                                    stream.processId, peak);
                        stream.loggedFirstSignal = true;
                    }
                    // This check belongs on the packet path, not only on WAIT_TIMEOUT:
                    // a continuously signalled (but silent) stream may never time out.
                    if (!stream.loggedFirstSignal && !stream.loggedSilence &&
                        std::chrono::steady_clock::now() - captureStartedAt >= std::chrono::seconds(3)) {
                        ST_LOG_WARN("visualizer", "Spotify process-loopback tree PID {} is delivering packets but no "
                                                  "sample has exceeded 0.001 (packets {}, silent {}, max peak {:.5f})",
                                    stream.processId, stream.packetCount, stream.silentPacketCount, stream.maxPeak);
                        stream.loggedSilence = true;
                    }
                    stream.maxPeak = std::max(stream.maxPeak, peak);
                }

                const HRESULT releaseResult = stream.capture->ReleaseBuffer(frames);
                if (FAILED(captureError) || FAILED(releaseResult)) {
                    if (SUCCEEDED(captureError)) captureError = releaseResult;
                    break;
                }
                captureError = stream.capture->GetNextPacketSize(&packetFrames);
                if (FAILED(captureError)) break;
            }
            if (FAILED(captureError)) break;
        }

        for (auto& stream : streams) {
            if (stream.started && stream.client) stream.client->Stop();
            if (stream.event) CloseHandle(stream.event);
        }

        if (stop.stop_requested()) break;
        if (FAILED(captureError)) {
            ST_LOG_WARN("visualizer", "Spotify process-loopback stream failed (HRESULT 0x{:08X}); reopening active process trees",
                        static_cast<uint32_t>(captureError));
        } else if (rebind) {
            ST_LOG_INFO("visualizer", "Spotify active render process trees changed; rebinding process-loopback capture");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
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
    uint64_t handledCallbackGeneration = callbackGeneration_.load(std::memory_order_acquire);
    // Spotify can be started from its own UI or already be playing when ShadeTube opens.
    // Give such a session a reserved tag range so its events cannot collide with Player's
    // monotonically increasing request tags.
    uint64_t passiveTag = 0;
    uint64_t passiveTagCounter = 0;
    std::string passiveMedia;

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
                       handledVisualizerRequestGeneration ||
                   callbackGeneration_.load(std::memory_order_acquire) != handledCallbackGeneration;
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
        if (requestActive || (passiveTag != 0 && tag_.load(std::memory_order_acquire) != passiveTag)) {
            passiveTag = 0;
            passiveMedia.clear();
        }
        const uint64_t visualizerRequestGeneration =
            visualizerRequestGeneration_.load(std::memory_order_acquire);
        const uint64_t callbackGeneration = callbackGeneration_.load(std::memory_order_acquire);
        if (callbackGeneration != handledCallbackGeneration) {
            handledCallbackGeneration = callbackGeneration;
            if (passiveTag != 0) {
                // The session may have been discovered before Player installed its handlers.
                // Clearing these markers makes the current track and state publish again below.
                passiveMedia.clear();
                lastPublishedState_ = -1;
            }
        }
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
                } else if (!requestActive && !shuttingDown) {
                    // No ShadeTube request owns this session. Still mirror genuine Spotify playback
                    // when the user starts it in Spotify itself or it was already playing at launch.
                    // Do not adopt while a new explicit open is being created, or while Stop's
                    // pause command is waiting to be applied.
                    const bool pausePending = std::any_of(commands.begin(), commands.end(),
                        [](const Command& command) { return command.type == CommandType::Pause; });
                    bool newlyAdopted = false;
                    if (passiveTag == 0 && isPlaying && !title.empty() && !pausePending) {
                        std::lock_guard lock(mutex_);
                        // Re-check the request under the same lock used by open(); a user selection
                        // racing this poll always wins over passive session discovery.
                        if (!request_ && tag_.load(std::memory_order_acquire) == 0) {
                            passiveTag = (uint64_t{1} << 63) | ++passiveTagCounter;
                            tag_.store(passiveTag, std::memory_order_release);
                            newlyAdopted = true;
                        }
                    }

                    if (passiveTag != 0 && tag_.load(std::memory_order_acquire) == passiveTag) {
                        if (!title.empty() && (newlyAdopted || key != passiveMedia)) {
                            catalog::Track observed;
                            observed.id = "spotify:external:" + key;
                            observed.name = title;
                            if (!artist.empty()) observed.artists = {{ "", artist }};
                            observed.album.name = album;
                            observed.durationMs = static_cast<int>(std::clamp<int64_t>(
                                duration, 0, std::numeric_limits<int>::max()));
                            observed.trackNumber = static_cast<int>(properties.TrackNumber());
                            observed.playable = false; // GSMTC metadata is display-only, not a reopenable Spotify URI.

                            passiveMedia = key;
                            emitTrackChanged(std::move(observed), passiveTag);
                            // The player may have reached its own queue end while Spotify kept
                            // playing. Re-publish state with each external track change.
                            lastPublishedState_ = -1;
                            if (newlyAdopted) {
                                ST_LOG_INFO("spotify-desktop", "adopted Spotify playback started outside ShadeTube: {} — {}",
                                            artist, title);
                            } else {
                                ST_LOG_INFO("spotify-desktop", "Spotify external session changed track: {} — {}",
                                            artist, title);
                            }
                        }

                        const auto positionAnchorAt = std::chrono::steady_clock::now();
                        int64_t publishedPosition = position;
                        if (!positionWasExplicitlySet && wasPlayingAtTimelineSample) {
                            const auto sampleAge = std::chrono::duration_cast<std::chrono::milliseconds>(
                                positionAnchorAt - timelineSampleAt).count();
                            publishedPosition += std::max<int64_t>(0, sampleAge);
                        }
                        {
                            std::lock_guard lock(mutex_);
                            positionBaseMs_.store(publishedPosition, std::memory_order_relaxed);
                            durationMs_.store(duration, std::memory_order_relaxed);
                            positionAt_ = positionAnchorAt;
                            playing_.store(isPlaying, std::memory_order_relaxed);
                        }
                        const int state = isPlaying ? static_cast<int>(audio::State::Playing)
                                                    : static_cast<int>(audio::State::Paused);
                        if (state != lastPublishedState_) {
                            lastPublishedState_ = state;
                            emitState(isPlaying ? audio::State::Playing : audio::State::Paused, passiveTag);
                        }
                        captureShouldRun = isPlaying &&
                            visualizerCaptureRequested_.load(std::memory_order_acquire);
                    } else {
                        std::lock_guard lock(mutex_);
                        playing_.store(false, std::memory_order_relaxed);
                        lastPublishedState_ = -1;
                    }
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
                if (!requestActive && passiveTag != 0) {
                    // A transient GSMTC read failure must not leave ShadeTube frozen in Playing.
                    // Clear the passive publish markers so the same track/state is replayed when
                    // the session becomes readable again.
                    {
                        std::lock_guard lock(mutex_);
                        playing_.store(false, std::memory_order_relaxed);
                    }
                    passiveMedia.clear();
                    lastPublishedState_ = -1;
                }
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
            if (!requestActive && passiveTag != 0) {
                // If Windows temporarily removes the Spotify session, force a fresh track/state
                // notification when it reappears, even when it is the same song.
                passiveMedia.clear();
                lastPublishedState_ = -1;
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
