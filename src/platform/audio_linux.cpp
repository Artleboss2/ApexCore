// ALSA backend, loaded at run time with dlopen.
//
// The build needs no ALSA headers and no import library. On desktops running
// PipeWire or PulseAudio, the ALSA "default" PCM is routed through their ALSA
// compatibility layer; the backend also tries the "pipewire" and "pulse" PCM
// names when "default" is missing. APEX_AUDIO_DEVICE overrides the device name.
// If no device can be opened, Audio falls back to the null backend.

#include "audio/audio.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>

namespace apex::audio {

namespace {

struct AlsaPcm;
struct AlsaHwParams;

struct AlsaApi {
    void *lib = nullptr;

    int (*openPcm)(AlsaPcm **pcm, const char *name, int stream, int mode) = nullptr;
    int (*closePcm)(AlsaPcm *pcm) = nullptr;
    int (*drop)(AlsaPcm *pcm) = nullptr;
    int (*prepare)(AlsaPcm *pcm) = nullptr;
    long (*writei)(AlsaPcm *pcm, const void *buffer, unsigned long frames) = nullptr;
    int (*recover)(AlsaPcm *pcm, int err, int silent) = nullptr;

    int (*hwParamsMalloc)(AlsaHwParams **params) = nullptr;
    void (*hwParamsFree)(AlsaHwParams *params) = nullptr;
    int (*hwParamsAny)(AlsaPcm *pcm, AlsaHwParams *params) = nullptr;
    int (*hwParamsSetAccess)(AlsaPcm *pcm, AlsaHwParams *params, int access) = nullptr;
    int (*hwParamsSetFormat)(AlsaPcm *pcm, AlsaHwParams *params, int format) = nullptr;
    int (*hwParamsSetChannels)(AlsaPcm *pcm, AlsaHwParams *params, unsigned int channels) = nullptr;
    int (*hwParamsSetRateNear)(AlsaPcm *pcm, AlsaHwParams *params, unsigned int *rate,
                               int *dir) = nullptr;
    int (*hwParamsSetPeriodSizeNear)(AlsaPcm *pcm, AlsaHwParams *params,
                                     unsigned long *frames, int *dir) = nullptr;
    int (*hwParamsSetBufferSizeNear)(AlsaPcm *pcm, AlsaHwParams *params,
                                     unsigned long *frames, int *dir) = nullptr;
    int (*hwParams)(AlsaPcm *pcm, AlsaHwParams *params) = nullptr;
    // The default (old ABI) symbols exported by libasound take an output pointer.
    int (*hwParamsGetPeriodSize)(const AlsaHwParams *params, unsigned long *frames,
                                 int *dir) = nullptr;
    int (*hwParamsGetBufferSize)(const AlsaHwParams *params, unsigned long *frames) = nullptr;
};

template <typename Fn> bool loadAlsaSymbol(void *lib, const char *name, Fn &out) noexcept
{
    void *symbol = dlsym(lib, name);
    if (symbol == nullptr) {
        return false;
    }
    out = reinterpret_cast<Fn>(symbol);
    return true;
}

bool loadAlsaApi(AlsaApi &api) noexcept
{
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
        lib = dlopen("libasound.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (lib == nullptr) {
        return false;
    }
    const bool ok =
        loadAlsaSymbol(lib, "snd_pcm_open", api.openPcm) &&
        loadAlsaSymbol(lib, "snd_pcm_close", api.closePcm) &&
        loadAlsaSymbol(lib, "snd_pcm_drop", api.drop) &&
        loadAlsaSymbol(lib, "snd_pcm_prepare", api.prepare) &&
        loadAlsaSymbol(lib, "snd_pcm_writei", api.writei) &&
        loadAlsaSymbol(lib, "snd_pcm_recover", api.recover) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_malloc", api.hwParamsMalloc) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_free", api.hwParamsFree) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_any", api.hwParamsAny) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_set_access", api.hwParamsSetAccess) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_set_format", api.hwParamsSetFormat) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_set_channels", api.hwParamsSetChannels) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_set_rate_near", api.hwParamsSetRateNear) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_set_period_size_near",
                       api.hwParamsSetPeriodSizeNear) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_set_buffer_size_near",
                       api.hwParamsSetBufferSizeNear) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params", api.hwParams) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_get_period_size", api.hwParamsGetPeriodSize) &&
        loadAlsaSymbol(lib, "snd_pcm_hw_params_get_buffer_size", api.hwParamsGetBufferSize);
    if (!ok) {
        dlclose(lib);
        return false;
    }
    api.lib = lib;
    return true;
}

void unloadAlsaApi(AlsaApi &api) noexcept
{
    if (api.lib != nullptr) {
        dlclose(api.lib);
    }
    api = AlsaApi{};
}

constexpr int kStreamPlayback = 0;
constexpr int kAccessRwInterleaved = 3;
constexpr int kFormatFloatLe = 14;

class AlsaBackend final : public AudioBackend {
public:
    ~AlsaBackend() noexcept override { close(); }

    bool open(u32 sampleRate, u32 channels, u32 framesPerBuffer) noexcept override
    {
        close();
        if (sampleRate == 0 || channels == 0 || channels > 8) {
            return false;
        }
        if (!loadAlsaApi(api_)) {
            return false;
        }
        const char *forced = std::getenv("APEX_AUDIO_DEVICE");
        bool opened = false;
        if (forced != nullptr && forced[0] != '\0') {
            opened = openDevice(forced, sampleRate, channels, framesPerBuffer);
        } else {
            static const char *const candidates[] = {"default", "pipewire", "pulse"};
            for (const char *name : candidates) {
                opened = openDevice(name, sampleRate, channels, framesPerBuffer);
                if (opened) {
                    break;
                }
            }
        }
        if (!opened) {
            unloadAlsaApi(api_);
            return false;
        }
        return true;
    }

    bool write(const f32 *interleavedStereo, u32 frames) noexcept override
    {
        if (pcm_ == nullptr || interleavedStereo == nullptr) {
            return false;
        }
        const f32 *source = interleavedStereo;
        u32 remaining = frames;
        while (remaining > 0) {
            const long written = api_.writei(pcm_, source, static_cast<unsigned long>(remaining));
            if (written < 0) {
                const int error = static_cast<int>(-written);
                if (error == EPIPE || error == ESTRPIPE || error == EAGAIN) {
                    if (api_.recover(pcm_, -error, 1) < 0) {
                        return false;
                    }
                    continue;
                }
                // ENODEV, EBADFD, EIO...: the device went away or changed.
                return false;
            }
            if (written == 0) {
                return false;
            }
            source += static_cast<usize>(written) * channels_;
            remaining -= static_cast<u32>(written);
        }
        return true;
    }

    void close() noexcept override
    {
        if (pcm_ != nullptr) {
            if (api_.drop != nullptr) {
                api_.drop(pcm_);
            }
            if (api_.closePcm != nullptr) {
                api_.closePcm(pcm_);
            }
            pcm_ = nullptr;
        }
        unloadAlsaApi(api_);
        latency_ = 0.0f;
        channels_ = 0;
        sampleRate_ = 0;
    }

    f32 latency() const noexcept override { return latency_; }
    const char *name() const noexcept override { return "ALSA/PipeWire"; }

private:
    bool openDevice(const char *name, u32 sampleRate, u32 channels, u32 framesPerBuffer) noexcept
    {
        AlsaPcm *handle = nullptr;
        if (api_.openPcm(&handle, name, kStreamPlayback, 0) < 0 || handle == nullptr) {
            return false;
        }

        AlsaHwParams *params = nullptr;
        bool configured = false;
        if (api_.hwParamsMalloc(&params) >= 0 && params != nullptr) {
            unsigned int rate = sampleRate;
            int dir = 0;
            unsigned long period = framesPerBuffer > 0 ? framesPerBuffer : 512u;
            unsigned long buffer = period * 2u;
            if (api_.hwParamsAny(handle, params) >= 0 &&
                api_.hwParamsSetAccess(handle, params, kAccessRwInterleaved) >= 0 &&
                api_.hwParamsSetFormat(handle, params, kFormatFloatLe) >= 0 &&
                api_.hwParamsSetChannels(handle, params, channels) >= 0 &&
                api_.hwParamsSetRateNear(handle, params, &rate, &dir) >= 0 &&
                api_.hwParamsSetPeriodSizeNear(handle, params, &period, &dir) >= 0 &&
                api_.hwParamsSetBufferSizeNear(handle, params, &buffer, &dir) >= 0 &&
                api_.hwParams(handle, params) >= 0) {
                if (api_.hwParamsGetPeriodSize(params, &period, &dir) < 0 || period == 0u) {
                    period = framesPerBuffer > 0 ? framesPerBuffer : 512u;
                }
                if (api_.hwParamsGetBufferSize(params, &buffer) < 0 || buffer < period) {
                    buffer = period * 2u;
                }
                if (period == 0u) {
                    period = framesPerBuffer > 0 ? framesPerBuffer : 512u;
                }
                if (buffer < period) {
                    buffer = period * 2u;
                }
                sampleRate_ = rate > 0u ? rate : sampleRate;
                channels_ = channels;
                latency_ = static_cast<f32>(buffer) / static_cast<f32>(sampleRate_);
                configured = api_.prepare(handle) >= 0;
            }
            api_.hwParamsFree(params);
        }
        if (!configured) {
            api_.closePcm(handle);
            pcm_ = nullptr;
            return false;
        }
        pcm_ = handle;
        return true;
    }

    AlsaApi api_{};
    AlsaPcm *pcm_ = nullptr;
    u32 sampleRate_ = 0;
    u32 channels_ = 0;
    f32 latency_ = 0.0f;
};

} // namespace

AudioBackend *createPlatformAudioBackend() noexcept
{
    return new AlsaBackend();
}

} // namespace apex::audio
