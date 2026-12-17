#pragma once

// Native audio backend, software mixer and spatial sources.
//
// The game talks to Audio on its own thread: every control change goes through
// a lock-free SPSC command ring to the audio thread, so a slow or missing sound
// device never blocks a frame. The mixer renders fixed blocks into a lock-free
// PCM ring that the device thread drains into the platform backend.
//
// Platform backends implement AudioBackend:
//   Windows  WASAPI shared mode (audio_win32.cpp)
//   Linux    ALSA, which also serves PipeWire through its ALSA/Pulse plugins
//            (audio_linux.cpp)
//   macOS    CoreAudio AudioUnit default output (audio_macos.cpp)
// When no platform device is available (or APEX_AUDIO=0), a null backend takes
// over and the game keeps running silently.

#include "core/math.h"
#include "core/types.h"

#include <atomic>
#include <vector>

namespace apex::audio {

inline constexpr u32 kSampleRate = 48000;
inline constexpr u32 kMixChannels = 2;
inline constexpr u32 kMaxVoices = 64;

enum class Bus : u32 {
    Master = 0,
    Music = 1,
    Sfx = 2,
    Voice = 3,
    Ui = 4,
    Count = 5,
};

inline constexpr u32 kBusCount = static_cast<u32>(Bus::Count);
using VoiceId = u32;
inline constexpr VoiceId kInvalidVoice = 0;

// ---------------------------------------------------------------------------
// Platform backend contract
// ---------------------------------------------------------------------------
// write() takes interleaved stereo float frames in [-1, 1] and blocks the
// calling (device) thread until the device accepts them. It returns false when
// the device disappeared or the default endpoint changed; the audio layer then
// closes and reopens the backend without involving the game thread.
class AudioBackend {
public:
    virtual ~AudioBackend() = default;

    virtual bool open(u32 sampleRate, u32 channels, u32 framesPerBuffer) noexcept = 0;
    virtual bool write(const f32 *interleavedStereo, u32 frames) noexcept = 0;
    virtual void close() noexcept = 0;
    // Estimated output latency in seconds (device buffer + engine safety).
    virtual f32 latency() const noexcept = 0;
    virtual const char *name() const noexcept = 0;
};

// Implemented once per platform. Returns nullptr when the platform library is
// missing; the caller then uses the null backend.
AudioBackend *createPlatformAudioBackend() noexcept;

// ---------------------------------------------------------------------------
// Sounds and mixer controls
// ---------------------------------------------------------------------------
struct SpatialParams {
    f32 minDistance = 1.0f;
    f32 maxDistance = 50.0f;
    // 1 is linear attenuation; greater values make the falloff steeper.
    f32 rolloff = 1.0f;
    f32 panStrength = 1.0f;
};

struct BusEffects {
    bool lowPassEnabled = false;
    f32 lowPassHz = 18000.0f;

    bool highPassEnabled = false;
    f32 highPassHz = 20.0f;

    bool driveEnabled = false;
    f32 drive = 2.0f;

    bool delayEnabled = false;
    f32 delayMs = 250.0f;
    f32 delayFeedback = 0.35f;
    f32 delayMix = 0.25f;

    bool reverbEnabled = false;
    f32 reverbRoom = 0.5f;
    f32 reverbMix = 0.2f;
};

struct Listener {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
};

// Mono PCM clip owned by the caller. It must stay alive and unchanged while a
// voice that references it is playing.
class Sound {
public:
    Sound() = default;

    // Copies mono samples (range [-1, 1]). Returns false for empty input.
    bool setMono(const f32 *samples, u32 frames, u32 sampleRate = kSampleRate) noexcept;
    // Procedural sine clip, useful for tests, placeholders and UI beeps.
    void createTone(f32 frequencyHz, f32 durationSeconds, f32 gain = 0.5f) noexcept;

    [[nodiscard]] const f32 *data() const noexcept { return samples_.data(); }
    [[nodiscard]] u32 frames() const noexcept { return static_cast<u32>(samples_.size()); }
    [[nodiscard]] u32 sampleRate() const noexcept { return sampleRate_; }

private:
    std::vector<f32> samples_;
    u32 sampleRate_ = kSampleRate;
};

// Software mixer: buses, volume/mute/solo, simple effects, 2D/3D voices.
// Used directly for offline tests and by Audio on its audio thread.
class Mixer {
public:
    Mixer() = default;
    ~Mixer();

    Mixer(const Mixer &) = delete;
    Mixer &operator=(const Mixer &) = delete;

    bool init(u32 sampleRate = kSampleRate) noexcept;
    void shutdown() noexcept;
    [[nodiscard]] u32 sampleRate() const noexcept;

    void setListener(Vec3 position, Vec3 forward, Vec3 up) noexcept;
    [[nodiscard]] const Listener &listener() const noexcept;

    // requestedId = 0 allocates an id; Audio passes the id it already returned
    // to the game so commands can target the voice before it starts.
    VoiceId play2D(const Sound &sound, f32 volume = 1.0f, f32 pitch = 1.0f,
                   Bus bus = Bus::Sfx, bool loop = false, VoiceId requestedId = 0) noexcept;
    VoiceId play3D(const Sound &sound, Vec3 position, f32 volume = 1.0f, f32 pitch = 1.0f,
                   Bus bus = Bus::Sfx, bool loop = false,
                   const SpatialParams &spatial = SpatialParams{},
                   VoiceId requestedId = 0) noexcept;

    void stopVoice(VoiceId id) noexcept;
    void stopAll() noexcept;
    void setVoicePosition(VoiceId id, Vec3 position) noexcept;
    void setVoiceVolume(VoiceId id, f32 volume) noexcept;
    void setVoicePitch(VoiceId id, f32 pitch) noexcept;

    void setBusVolume(Bus bus, f32 volume) noexcept;
    [[nodiscard]] f32 busVolume(Bus bus) const noexcept;
    void setBusMute(Bus bus, bool mute) noexcept;
    [[nodiscard]] bool busMute(Bus bus) const noexcept;
    void setBusSolo(Bus bus, bool solo) noexcept;
    [[nodiscard]] bool busSolo(Bus bus) const noexcept;
    void setBusEffects(Bus bus, const BusEffects &effects) noexcept;
    [[nodiscard]] const BusEffects &busEffects(Bus bus) const noexcept;

    [[nodiscard]] u32 activeVoiceCount() const noexcept;

    // Renders interleaved stereo float frames. Output is soft-limited and never
    // exceeds [-1, 1]. Safe on one thread only.
    void render(f32 *interleavedStereo, u32 frames) noexcept;

private:
    struct Impl;
    Impl *impl_ = nullptr;
};

// ---------------------------------------------------------------------------
// Threaded audio system
// ---------------------------------------------------------------------------
class Audio {
public:
    Audio() = default;
    ~Audio();

    Audio(const Audio &) = delete;
    Audio &operator=(const Audio &) = delete;

    // Tries the platform backend, then falls back to the null backend.
    // Never fails because of a missing or busy sound device.
    bool init() noexcept;
    // Creates the audio threads around an owned custom backend; used by tests
    // and embedders. Takes ownership of backend.
    bool initWithBackend(AudioBackend *backend) noexcept;

    void shutdown() noexcept;
    [[nodiscard]] bool isInitialized() const noexcept;
    [[nodiscard]] const char *backendName() const noexcept;
    [[nodiscard]] u32 sampleRate() const noexcept;
    // Device latency plus PCM ring backlog, in seconds.
    [[nodiscard]] f32 latency() const noexcept;
    [[nodiscard]] u32 underruns() const noexcept;
    [[nodiscard]] u32 deviceReopens() const noexcept;
    [[nodiscard]] u32 droppedFrames() const noexcept;

    VoiceId play2D(const Sound &sound, f32 volume = 1.0f, f32 pitch = 1.0f,
                   Bus bus = Bus::Sfx, bool loop = false) noexcept;
    VoiceId play3D(const Sound &sound, Vec3 position, f32 volume = 1.0f, f32 pitch = 1.0f,
                   Bus bus = Bus::Sfx, bool loop = false,
                   const SpatialParams &spatial = SpatialParams{}) noexcept;

    void stopVoice(VoiceId id) noexcept;
    void stopAll() noexcept;
    void setVoicePosition(VoiceId id, Vec3 position) noexcept;
    void setVoiceVolume(VoiceId id, f32 volume) noexcept;
    void setVoicePitch(VoiceId id, f32 pitch) noexcept;

    void setListener(Vec3 position, Vec3 forward, Vec3 up) noexcept;

    void setBusVolume(Bus bus, f32 volume) noexcept;
    [[nodiscard]] f32 busVolume(Bus bus) const noexcept;
    void setBusMute(Bus bus, bool mute) noexcept;
    [[nodiscard]] bool busMute(Bus bus) const noexcept;
    void setBusSolo(Bus bus, bool solo) noexcept;
    [[nodiscard]] bool busSolo(Bus bus) const noexcept;
    void setBusEffects(Bus bus, const BusEffects &effects) noexcept;
    [[nodiscard]] BusEffects busEffects(Bus bus) const noexcept;

    [[nodiscard]] u32 activeVoices() const noexcept;

private:
    struct Impl;
    Impl *impl_ = nullptr;
    bool startWithBackend(AudioBackend *backend) noexcept;
};

} // namespace apex::audio
