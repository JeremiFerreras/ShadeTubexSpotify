#include "app/SpotifyProcessLoopback.h"

#include "audio/Spectrum.h"
#include "core/Log.h"

#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <stop_token>
#include <thread>
#include <vector>

namespace st::app {

namespace {

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::FtmBase;

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) : handle_(handle) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& other) noexcept : handle_(other.release()) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }
    HANDLE get() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ && handle_ != INVALID_HANDLE_VALUE; }
    HANDLE release() noexcept {
        HANDLE result = handle_;
        handle_ = nullptr;
        return result;
    }
    void reset(HANDLE next = nullptr) noexcept {
        if (handle_ && handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = next;
    }
private:
    HANDLE handle_ = nullptr;
};

class ActivationHandler final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    ActivationHandler() : completed_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ActivationHandler() { if (completed_) CloseHandle(completed_); }
    HANDLE completedEvent() const noexcept { return completed_; }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        ComPtr<IUnknown> activated;
        HRESULT callResult = operation ? operation->GetActivateResult(&activationResult_, &activated) : E_POINTER;
        if (SUCCEEDED(callResult) && SUCCEEDED(activationResult_)) {
            const HRESULT queryResult = activated.As(&audioClient_);
            if (FAILED(queryResult)) activationResult_ = queryResult;
        } else if (FAILED(callResult)) {
            activationResult_ = callResult;
        }
        SetEvent(completed_);
        return S_OK;
    }

    HRESULT activationResult() const noexcept { return activationResult_; }
    ComPtr<IAudioClient> audioClient() const noexcept { return audioClient_; }

private:
    HANDLE completed_ = nullptr;
    HRESULT activationResult_ = E_PENDING;
    ComPtr<IAudioClient> audioClient_;
};

constexpr uint32_t kCaptureRate = 48000;
constexpr uint16_t kCaptureChannels = 2;

} // namespace

struct SpotifyProcessLoopback::Impl {
    Impl() {
        wakeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (wakeEvent && stopEvent) {
            worker = std::jthread([this](std::stop_token stop) { run(stop); });
        } else {
            ST_LOG_ERROR("spotify-loopback", "could not create process-loopback worker events");
        }
    }

    ~Impl() {
        if (worker.joinable()) {
            worker.request_stop();
            if (stopEvent) SetEvent(stopEvent.get());
            if (wakeEvent) SetEvent(wakeEvent.get());
            worker.join();
        }
    }

    void setTargetProcess(uint32_t processId) noexcept {
        const uint32_t previous = targetProcessId.exchange(processId, std::memory_order_acq_rel);
        if (previous != processId && wakeEvent) SetEvent(wakeEvent.get());
    }

    bool waveform(float* samples, int count, audio::AudioEngine::WaveInfo* info) const noexcept {
        if (!samples || count <= 0) return false;
        if (activeProcessId.load(std::memory_order_acquire) == 0 ||
            activeProcessId.load(std::memory_order_relaxed) != targetProcessId.load(std::memory_order_relaxed)) {
            std::fill(samples, samples + count, 0.f);
            if (info) *info = {};
            return false;
        }
        const uint64_t position = spectrum.snapshot(samples, static_cast<size_t>(count));
        if (info) *info = {spectrum.sampleRate(), position};
        if (activeProcessId.load(std::memory_order_acquire) == 0) {
            std::fill(samples, samples + count, 0.f);
            if (info) *info = {};
            return false;
        }
        return true;
    }

    void waitForRetry(std::stop_token stop, std::chrono::milliseconds duration) {
        if (stop.stop_requested()) return;
        HANDLE handles[] = {stopEvent.get(), wakeEvent.get()};
        WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(duration.count()));
    }

    void run(std::stop_token stop) {
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(comResult)) {
            ST_LOG_ERROR("spotify-loopback", "COM initialization failed (0x{:08X})", static_cast<uint32_t>(comResult));
            return;
        }

        while (!stop.stop_requested()) {
            const uint32_t pid = targetProcessId.load(std::memory_order_acquire);
            if (pid == 0) {
                activeProcessId.store(0, std::memory_order_release);
                waitForRetry(stop, std::chrono::milliseconds(500));
                continue;
            }

            const bool captured = captureProcess(pid, stop);
            if (!captured && !stop.stop_requested() && targetProcessId.load(std::memory_order_acquire) == pid) {
                // Unsupported Windows builds and transient Spotify restarts should not spin or affect playback.
                waitForRetry(stop, std::chrono::seconds(5));
            }
        }

        activeProcessId.store(0, std::memory_order_release);
        CoUninitialize();
    }

    bool captureProcess(uint32_t pid, std::stop_token stop) {
        // Consume a wake-up that may have been queued by the first target assignment before
        // activation began. A later PID change still wakes this wait immediately.
        WaitForSingleObject(wakeEvent.get(), 0);
        if (stop.stop_requested() || targetProcessId.load(std::memory_order_acquire) != pid) return false;

        auto callback = Make<ActivationHandler>();
        if (!callback || !callback->completedEvent()) return false;

        AUDIOCLIENT_ACTIVATION_PARAMS params{};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId = pid;
        params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

        // ActivateAudioInterfaceAsync copies the activation blob before returning.
        PROPVARIANT activation{};
        activation.vt = VT_BLOB;
        activation.blob.cbSize = sizeof(params);
        activation.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        HRESULT hr = ActivateAudioInterfaceAsync(
            VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &activation, callback.Get(), &operation);
        if (FAILED(hr)) {
            ST_LOG_WARN("spotify-loopback", "activation could not start for Spotify pid {} (0x{:08X})",
                        pid, static_cast<uint32_t>(hr));
            return false;
        }

        HANDLE activationHandles[] = {stopEvent.get(), wakeEvent.get(), callback->completedEvent()};
        const DWORD activationWait = WaitForMultipleObjects(3, activationHandles, FALSE, 10000);
        if (activationWait != WAIT_OBJECT_0 + 2 || stop.stop_requested() ||
            targetProcessId.load(std::memory_order_acquire) != pid) {
            return false;
        }
        hr = callback->activationResult();
        if (FAILED(hr)) {
            ST_LOG_WARN("spotify-loopback", "process-loopback is unavailable for Spotify pid {} (0x{:08X})",
                        pid, static_cast<uint32_t>(hr));
            return false;
        }

        ComPtr<IAudioClient> audioClient = callback->audioClient();
        if (!audioClient) return false;

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = kCaptureChannels;
        format.nSamplesPerSec = kCaptureRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

        hr = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            0, 0, &format, nullptr);
        if (FAILED(hr)) {
            ST_LOG_WARN("spotify-loopback", "audio client initialization failed for pid {} (0x{:08X})",
                        pid, static_cast<uint32_t>(hr));
            return false;
        }

        UniqueHandle samplesReady(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!samplesReady) return false;
        hr = audioClient->SetEventHandle(samplesReady.get());
        if (FAILED(hr)) return false;

        UINT32 bufferFrames = 0;
        hr = audioClient->GetBufferSize(&bufferFrames);
        if (FAILED(hr) || bufferFrames == 0) return false;

        ComPtr<IAudioCaptureClient> captureClient;
        hr = audioClient->GetService(IID_PPV_ARGS(&captureClient));
        if (FAILED(hr) || !captureClient) return false;

        std::vector<float> converted(static_cast<size_t>(bufferFrames) * kCaptureChannels);
        spectrum.setSampleRate(kCaptureRate);
        spectrum.pushSilence(audio::Spectrum::kHistory);

        hr = audioClient->Start();
        if (FAILED(hr)) {
            ST_LOG_WARN("spotify-loopback", "could not start Spotify audio capture for pid {} (0x{:08X})",
                        pid, static_cast<uint32_t>(hr));
            return false;
        }

        activeProcessId.store(pid, std::memory_order_release);
        ST_LOG_INFO("spotify-loopback", "capturing Spotify process tree (pid {})", pid);

        HANDLE captureHandles[] = {stopEvent.get(), wakeEvent.get(), samplesReady.get()};
        bool healthy = true;
        while (!stop.stop_requested() && targetProcessId.load(std::memory_order_acquire) == pid) {
            const DWORD wait = WaitForMultipleObjects(3, captureHandles, FALSE, 1000);
            if (wait == WAIT_OBJECT_0 || wait == WAIT_OBJECT_0 + 1) break;
            if (wait == WAIT_TIMEOUT) continue;
            if (wait != WAIT_OBJECT_0 + 2) {
                healthy = false;
                break;
            }

            UINT32 packetFrames = 0;
            while (true) {
                hr = captureClient->GetNextPacketSize(&packetFrames);
                if (FAILED(hr)) {
                    healthy = false;
                    break;
                }
                if (packetFrames == 0) break;

                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = captureClient->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) {
                    healthy = false;
                    break;
                }

                if (frames > bufferFrames) {
                    captureClient->ReleaseBuffer(frames);
                    healthy = false;
                    break;
                }

                const size_t sampleCount = static_cast<size_t>(frames) * kCaptureChannels;
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                    std::fill_n(converted.data(), sampleCount, 0.f);
                } else {
                    const auto* pcm = reinterpret_cast<const int16_t*>(data);
                    for (size_t i = 0; i < sampleCount; ++i)
                        converted[i] = static_cast<float>(pcm[i]) / 32768.f;
                }
                spectrum.push(converted.data(), frames, kCaptureChannels);

                hr = captureClient->ReleaseBuffer(frames);
                if (FAILED(hr)) {
                    healthy = false;
                    break;
                }
            }
            if (!healthy) break;
        }

        activeProcessId.store(0, std::memory_order_release);
        audioClient->Stop();
        if (!healthy) ST_LOG_WARN("spotify-loopback", "Spotify process-loopback stream ended unexpectedly for pid {}", pid);
        return healthy;
    }

    UniqueHandle wakeEvent;
    UniqueHandle stopEvent;
    std::atomic<uint32_t> targetProcessId{0};
    std::atomic<uint32_t> activeProcessId{0};
    audio::Spectrum spectrum;
    std::jthread worker;
};

SpotifyProcessLoopback::SpotifyProcessLoopback() : impl_(std::make_unique<Impl>()) {}
SpotifyProcessLoopback::~SpotifyProcessLoopback() = default;

void SpotifyProcessLoopback::setTargetProcess(uint32_t processId) noexcept {
    if (impl_) impl_->setTargetProcess(processId);
}

bool SpotifyProcessLoopback::waveform(float* samples, int count, audio::AudioEngine::WaveInfo* info) const noexcept {
    return impl_ && impl_->waveform(samples, count, info);
}

} // namespace st::app
