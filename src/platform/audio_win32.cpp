// WASAPI shared-mode backend.
//
// Opens the default render endpoint in shared mode with a 10 ms engine buffer
// (20 ms retry) and event-driven writes. The mixer already runs at 48 kHz
// stereo float; AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM lets Windows adapt that to
// the endpoint mix format. write() polls the default endpoint periodically and
// returns false on device invalidation or endpoint switch, so the audio thread
// reopens the new default without blocking the game.

#include "audio/audio.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

#include <cwchar>
#include <cstring>

namespace apex::audio {

namespace {

class WasapiBackend final : public AudioBackend {
public:
    ~WasapiBackend() noexcept override { close(); }

    bool open(u32 sampleRate, u32 channels, u32 framesPerBuffer) noexcept override
    {
        (void)framesPerBuffer;
        close();
        if (sampleRate == 0 || channels == 0 || channels > 2) {
            return false;
        }

        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            comInitialized_ = true;
        } else if (hr != RPC_E_CHANGED_MODE) {
            return false;
        }

        hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                              IID_IMMDeviceEnumerator,
                              reinterpret_cast<void **>(&enumerator_));
        if (FAILED(hr) || enumerator_ == nullptr) {
            close();
            return false;
        }
        hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device_);
        if (FAILED(hr) || device_ == nullptr) {
            close();
            return false;
        }
        if (device_->GetId(&deviceId_) != S_OK) {
            deviceId_ = nullptr;
        }
        hr = device_->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                               reinterpret_cast<void **>(&client_));
        if (FAILED(hr) || client_ == nullptr) {
            close();
            return false;
        }

        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event_ == nullptr) {
            close();
            return false;
        }

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = static_cast<WORD>(channels);
        format.nSamplesPerSec = sampleRate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = static_cast<WORD>(channels * sizeof(f32));
        format.nAvgBytesPerSec = sampleRate * format.nBlockAlign;
        format.cbSize = 0;

        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        // 10 ms (1 000 000 * 10 / 100 = 100000 in 100 ns units); shared mode
        // rounds to the engine period. Retry once with 20 ms if the endpoint
        // refuses the shorter buffer.
        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 100000, 0, &format, nullptr);
        if (FAILED(hr)) {
            hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &format, nullptr);
        }
        if (FAILED(hr)) {
            close();
            return false;
        }
        hr = client_->SetEventHandle(event_);
        if (FAILED(hr)) {
            close();
            return false;
        }
        hr = client_->GetBufferSize(&bufferFrames_);
        if (FAILED(hr) || bufferFrames_ == 0) {
            close();
            return false;
        }
        hr = client_->GetService(IID_IAudioRenderClient, reinterpret_cast<void **>(&render_));
        if (FAILED(hr) || render_ == nullptr) {
            close();
            return false;
        }

        REFERENCE_TIME streamLatency = 0;
        const bool hasStreamLatency =
            SUCCEEDED(client_->GetStreamLatency(&streamLatency)) && streamLatency > 0;
        sampleRate_ = sampleRate;
        channels_ = channels;
        latency_ = static_cast<f32>(bufferFrames_) / static_cast<f32>(sampleRate_);
        if (hasStreamLatency) {
            latency_ += static_cast<f32>(streamLatency) / 10000000.0f;
        }
        started_ = false;
        writeCounter_ = 0;
        return true;
    }

    bool write(const f32 *interleavedStereo, u32 frames) noexcept override
    {
        if (client_ == nullptr || render_ == nullptr || interleavedStereo == nullptr) {
            return false;
        }
        if ((++writeCounter_ & 15u) == 0u && defaultEndpointChanged()) {
            return false;
        }

        const f32 *source = interleavedStereo;
        u32 remaining = frames;
        while (remaining > 0) {
            UINT32 padding = 0;
            HRESULT hr = client_->GetCurrentPadding(&padding);
            if (FAILED(hr)) {
                return false;
            }
            const u32 available = bufferFrames_ > padding ? bufferFrames_ - padding : 0u;
            if (available == 0u) {
                if (!started_) {
                    hr = client_->Start();
                    if (FAILED(hr)) {
                        return false;
                    }
                    started_ = true;
                }
                const DWORD waited = WaitForSingleObject(event_, 500);
                if (waited != WAIT_OBJECT_0) {
                    return false;
                }
                if ((++writeCounter_ & 15u) == 0u && defaultEndpointChanged()) {
                    return false;
                }
                continue;
            }
            const u32 count = remaining < available ? remaining : available;
            BYTE *target = nullptr;
            hr = render_->GetBuffer(count, &target);
            if (FAILED(hr) || target == nullptr) {
                return false;
            }
            std::memcpy(target, source,
                        static_cast<usize>(count) * channels_ * sizeof(f32));
            hr = render_->ReleaseBuffer(count, 0);
            if (FAILED(hr)) {
                return false;
            }
            source += static_cast<usize>(count) * channels_;
            remaining -= count;
            if (!started_) {
                hr = client_->Start();
                if (FAILED(hr)) {
                    return false;
                }
                started_ = true;
            }
        }
        return true;
    }

    void close() noexcept override
    {
        if (client_ != nullptr && started_) {
            client_->Stop();
        }
        if (render_ != nullptr) {
            render_->Release();
            render_ = nullptr;
        }
        if (client_ != nullptr) {
            client_->Release();
            client_ = nullptr;
        }
        if (device_ != nullptr) {
            device_->Release();
            device_ = nullptr;
        }
        if (enumerator_ != nullptr) {
            enumerator_->Release();
            enumerator_ = nullptr;
        }
        if (event_ != nullptr) {
            CloseHandle(event_);
            event_ = nullptr;
        }
        if (deviceId_ != nullptr) {
            CoTaskMemFree(deviceId_);
            deviceId_ = nullptr;
        }
        if (comInitialized_) {
            CoUninitialize();
            comInitialized_ = false;
        }
        bufferFrames_ = 0;
        started_ = false;
        sampleRate_ = 0;
        channels_ = 0;
        latency_ = 0.0f;
    }

    f32 latency() const noexcept override { return latency_; }
    const char *name() const noexcept override { return "WASAPI"; }

private:
    bool defaultEndpointChanged() noexcept
    {
        if (enumerator_ == nullptr || deviceId_ == nullptr) {
            return false;
        }
        IMMDevice *current = nullptr;
        if (FAILED(enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &current)) ||
            current == nullptr) {
            return true;
        }
        LPWSTR id = nullptr;
        bool changed = false;
        if (SUCCEEDED(current->GetId(&id)) && id != nullptr) {
            changed = std::wcscmp(id, deviceId_) != 0;
            CoTaskMemFree(id);
        }
        current->Release();
        return changed;
    }

    bool comInitialized_ = false;
    IMMDeviceEnumerator *enumerator_ = nullptr;
    IMMDevice *device_ = nullptr;
    IAudioClient *client_ = nullptr;
    IAudioRenderClient *render_ = nullptr;
    HANDLE event_ = nullptr;
    LPWSTR deviceId_ = nullptr;
    UINT32 bufferFrames_ = 0;
    u32 sampleRate_ = 0;
    u32 channels_ = 0;
    u32 writeCounter_ = 0;
    f32 latency_ = 0.0f;
    bool started_ = false;
};

} // namespace

AudioBackend *createPlatformAudioBackend() noexcept
{
    return new WasapiBackend();
}

} // namespace apex::audio
