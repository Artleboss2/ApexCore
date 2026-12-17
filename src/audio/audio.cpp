#include "audio/audio.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace apex::audio {

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__)
AudioBackend *createPlatformAudioBackend() noexcept
{
    return nullptr;
}
#endif

namespace {

constexpr f32 kTwoPi = 6.28318530717958647692f;
constexpr f32 kSilenceThreshold = 0.0005f;
constexpr f32 kGainSmoothSeconds = 0.004f;
constexpr u32 kMixBlockFrames = 256;
constexpr u32 kDeviceChunkFrames = 512;
constexpr u32 kPcmRingFrames = 1024;
constexpr u32 kDeviceFadeFrames = 240; // 5 ms at 48 kHz

// Null backend: accepts everything and outputs silence. It is the guaranteed
// fallback for tests, headless runs and machines without a sound device.
class NullAudioBackend final : public AudioBackend {
public:
    bool open(u32 sampleRate, u32 channels, u32 framesPerBuffer) noexcept override
    {
        (void)sampleRate;
        (void)channels;
        (void)framesPerBuffer;
        opened_ = true;
        return true;
    }

    bool write(const f32 *interleavedStereo, u32 frames) noexcept override
    {
        (void)interleavedStereo;
        (void)frames;
        return opened_;
    }

    void close() noexcept override { opened_ = false; }
    f32 latency() const noexcept override { return 0.0f; }
    const char *name() const noexcept override { return "null"; }

private:
    bool opened_ = false;
};

// Lock-free single-producer / single-consumer queue for control commands.
template <typename T, u32 Capacity> class SpscRing {
    static_assert(Capacity > 1 && (Capacity & (Capacity - 1)) == 0, "power-of-two capacity");

public:
    bool push(const T &value) noexcept
    {
        const u32 head = head_.load(std::memory_order_relaxed);
        const u32 next = (head + 1u) & kMask;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        slots_[head] = value;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T &out) noexcept
    {
        const u32 tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        out = slots_[tail];
        tail_.store((tail + 1u) & kMask, std::memory_order_release);
        return true;
    }

private:
    static constexpr u32 kMask = Capacity - 1u;
    T slots_[Capacity]{};
    std::atomic<u32> head_{0};
    std::atomic<u32> tail_{0};
};

// Lock-free single-producer / single-consumer ring of interleaved stereo
// frames between the mixer thread and the device thread.
class PcmRing {
public:
    u32 write(const f32 *interleaved, u32 frames) noexcept
    {
        const u32 w = writeIndex_.load(std::memory_order_relaxed);
        const u32 r = readIndex_.load(std::memory_order_acquire);
        const u32 freeFrames = kCapacity - (w - r);
        const u32 count = frames < freeFrames ? frames : freeFrames;
        for (u32 i = 0; i < count; ++i) {
            const u32 slot = (w + i) & kMask;
            data_[slot * kMixChannels] = interleaved[i * kMixChannels];
            data_[slot * kMixChannels + 1u] = interleaved[i * kMixChannels + 1u];
        }
        writeIndex_.store(w + count, std::memory_order_release);
        return count;
    }

    u32 read(f32 *out, u32 frames) noexcept
    {
        const u32 r = readIndex_.load(std::memory_order_relaxed);
        const u32 w = writeIndex_.load(std::memory_order_acquire);
        const u32 available = w - r;
        const u32 count = frames < available ? frames : available;
        for (u32 i = 0; i < count; ++i) {
            const u32 slot = (r + i) & kMask;
            out[i * kMixChannels] = data_[slot * kMixChannels];
            out[i * kMixChannels + 1u] = data_[slot * kMixChannels + 1u];
        }
        readIndex_.store(r + count, std::memory_order_release);
        return count;
    }

    u32 available() const noexcept
    {
        const u32 w = writeIndex_.load(std::memory_order_acquire);
        const u32 r = readIndex_.load(std::memory_order_acquire);
        return w - r;
    }

    u32 freeFrames() const noexcept
    {
        const u32 w = writeIndex_.load(std::memory_order_relaxed);
        const u32 r = readIndex_.load(std::memory_order_acquire);
        const u32 used = w - r;
        return used < kCapacity ? kCapacity - used : 0u;
    }

private:
    static constexpr u32 kCapacity = kPcmRingFrames; // power of two
    static constexpr u32 kMask = kCapacity - 1u;
    f32 data_[kCapacity * kMixChannels]{};
    std::atomic<u32> writeIndex_{0};
    std::atomic<u32> readIndex_{0};
};

struct SmoothedValue {
    f32 current = 1.0f;
    f32 target = 1.0f;
    f32 coef = 0.005f;

    void snap(f32 value) noexcept
    {
        current = value;
        target = value;
    }

    f32 next() noexcept
    {
        current += (target - current) * coef;
        return current;
    }
};

struct CombFilter {
    std::vector<f32> buffer;
    u32 position = 0;
    f32 lowpass = 0.0f;

    void init(u32 frames) noexcept
    {
        if (frames < 8u) {
            frames = 8u;
        }
        buffer.assign(frames, 0.0f);
        position = 0;
        lowpass = 0.0f;
    }

    f32 process(f32 input, f32 feedback, f32 damping) noexcept
    {
        const usize size = buffer.size();
        if (size == 0) {
            return 0.0f;
        }
        const f32 out = buffer[position];
        lowpass += (out - lowpass) * damping;
        buffer[position] = input + lowpass * feedback;
        ++position;
        if (position >= size) {
            position = 0;
        }
        return out;
    }
};

f32 softLimit(f32 value) noexcept
{
    const f32 magnitude = std::fabs(value);
    if (magnitude <= 0.8f) {
        return value;
    }
    const f32 sign = value < 0.0f ? -1.0f : 1.0f;
    return sign * (0.8f + 0.2f * std::tanh((magnitude - 0.8f) / 0.2f));
}

f32 clampValue(f32 value, f32 low, f32 high) noexcept
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

struct MixVoice {
    bool active = false;
    bool stopping = false;
    bool spatial = false;
    bool loop = false;
    Bus bus = Bus::Sfx;
    const Sound *sound = nullptr;
    VoiceId id = 0;
    Vec3 position{};
    SpatialParams spatialParams{};
    f32 volume = 1.0f;
    f32 pitch = 1.0f;
    f64 playhead = 0.0;
    f32 gainLeft = 0.0f;
    f32 gainRight = 0.0f;
};

struct BusState {
    BusEffects effects{};
    f32 volume = 1.0f;
    bool mute = false;
    bool solo = false;
    SmoothedValue gain;

    // One-pole filters, stereo.
    f32 lowL = 0.0f;
    f32 lowR = 0.0f;
    f32 hpPrevInL = 0.0f;
    f32 hpPrevInR = 0.0f;
    f32 hpPrevOutL = 0.0f;
    f32 hpPrevOutR = 0.0f;

    f32 driveMix = 0.0f;
    std::vector<f32> delayL;
    std::vector<f32> delayR;
    u32 delayPosition = 0;
    u32 maxDelayFrames = 1;
    f32 delayWet = 0.0f;

    CombFilter combL0;
    CombFilter combL1;
    CombFilter combR0;
    CombFilter combR1;
    f32 reverbWet = 0.0f;
};

} // namespace

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
bool Sound::setMono(const f32 *samples, u32 frames, u32 sampleRate) noexcept
{
    if (samples == nullptr || frames == 0 || sampleRate == 0) {
        samples_.clear();
        return false;
    }
    samples_.assign(samples, samples + frames);
    sampleRate_ = sampleRate;
    return true;
}

void Sound::createTone(f32 frequencyHz, f32 durationSeconds, f32 gain) noexcept
{
    if (frequencyHz <= 0.0f || durationSeconds <= 0.0f) {
        samples_.clear();
        return;
    }
    const u32 frames = static_cast<u32>(durationSeconds * static_cast<f32>(kSampleRate) + 0.5f);
    samples_.resize(frames > 0 ? frames : 1u);
    sampleRate_ = kSampleRate;
    const f64 step = static_cast<f64>(kTwoPi) * static_cast<f64>(frequencyHz) /
                     static_cast<f64>(kSampleRate);
    for (u32 i = 0; i < samples_.size(); ++i) {
        samples_[i] = static_cast<f32>(std::sin(step * static_cast<f64>(i)) * gain);
    }
}

// ---------------------------------------------------------------------------
// Mixer
// ---------------------------------------------------------------------------
struct Mixer::Impl {
    u32 sampleRate = kSampleRate;
    Listener listener{};
    MixVoice voices[kMaxVoices]{};
    VoiceId nextId = 1;
    f32 voiceCoef = 0.005f;
    f32 busCoef = 0.005f;
    BusState buses[kBusCount];
    std::vector<f32> busAudio;

    bool init(u32 rate) noexcept
    {
        sampleRate = rate >= 8000u && rate <= 192000u ? rate : kSampleRate;
        voiceCoef = 1.0f - std::exp(-1.0f / (kGainSmoothSeconds * static_cast<f32>(sampleRate)));
        busCoef = voiceCoef;
        listener = Listener{};
        nextId = 1;
        for (u32 i = 0; i < kMaxVoices; ++i) {
            voices[i] = MixVoice{};
        }
        busAudio.assign(static_cast<usize>(kBusCount) * kMixBlockFrames * kMixChannels, 0.0f);
        for (u32 i = 0; i < kBusCount; ++i) {
            BusState &bus = buses[i];
            bus = BusState{};
            bus.volume = 1.0f;
            bus.gain.coef = busCoef;
            bus.gain.snap(1.0f);
            bus.maxDelayFrames = sampleRate > 2u ? sampleRate : 2u;
            bus.delayL.assign(bus.maxDelayFrames, 0.0f);
            bus.delayR.assign(bus.maxDelayFrames, 0.0f);
            const f32 sr = static_cast<f32>(sampleRate);
            bus.reverbWet = 0.0f;
            bus.combL0.init(static_cast<u32>(0.0297f * sr));
            bus.combL1.init(static_cast<u32>(0.0371f * sr));
            bus.combR0.init(static_cast<u32>(0.0311f * sr));
            bus.combR1.init(static_cast<u32>(0.0411f * sr));
        }
        return true;
    }

    VoiceId allocateId() noexcept
    {
        VoiceId id = nextId++;
        if (id == kInvalidVoice) {
            id = nextId++;
        }
        return id;
    }

    MixVoice *findVoice(VoiceId id) noexcept
    {
        if (id == kInvalidVoice) {
            return nullptr;
        }
        for (u32 i = 0; i < kMaxVoices; ++i) {
            if (voices[i].active && voices[i].id == id) {
                return &voices[i];
            }
        }
        return nullptr;
    }

    VoiceId startVoice(const Sound &sound, bool spatial, Vec3 position, f32 volume, f32 pitch,
                       Bus bus, bool loop, const SpatialParams &params, VoiceId requestedId) noexcept
    {
        if (sound.data() == nullptr || sound.frames() == 0 || sound.sampleRate() == 0) {
            return kInvalidVoice;
        }
        MixVoice *slot = nullptr;
        for (u32 i = 0; i < kMaxVoices; ++i) {
            if (!voices[i].active) {
                slot = &voices[i];
                break;
            }
        }
        if (slot == nullptr) {
            return kInvalidVoice;
        }
        const VoiceId id = requestedId != kInvalidVoice ? requestedId : allocateId();
        *slot = MixVoice{};
        slot->active = true;
        slot->spatial = spatial;
        slot->loop = loop;
        slot->bus = bus;
        slot->sound = &sound;
        slot->id = id;
        slot->position = position;
        slot->spatialParams = params;
        slot->volume = volume > 0.0f ? volume : 0.0f;
        slot->pitch = clampValue(pitch, 0.05f, 4.0f);
        slot->playhead = 0.0;
        slot->gainLeft = 0.0f;
        slot->gainRight = 0.0f;
        return id;
    }

    void computeTargets(const MixVoice &voice, f32 &targetLeft, f32 &targetRight) const noexcept
    {
        if (voice.stopping) {
            targetLeft = 0.0f;
            targetRight = 0.0f;
            return;
        }
        const f32 volume = clampValue(voice.volume, 0.0f, 4.0f);
        if (!voice.spatial) {
            targetLeft = volume;
            targetRight = volume;
            return;
        }
        const Vec3 delta = voice.position - listener.position;
        const f32 distance = length(delta);
        const f32 minDistance = voice.spatialParams.minDistance > 0.001f
                                    ? voice.spatialParams.minDistance
                                    : 0.001f;
        f32 maxDistance = voice.spatialParams.maxDistance;
        if (maxDistance < minDistance) {
            maxDistance = minDistance;
        }
        f32 attenuation = 0.0f;
        if (distance <= minDistance) {
            attenuation = 1.0f;
        } else if (distance >= maxDistance) {
            attenuation = 0.0f;
        } else {
            const f32 t = clampValue((distance - minDistance) / (maxDistance - minDistance), 0.0f, 1.0f);
            const f32 rolloff = voice.spatialParams.rolloff > 0.01f ? voice.spatialParams.rolloff : 0.01f;
            attenuation = std::pow(1.0f - t, rolloff);
        }

        f32 pan = 0.0f;
        if (distance > 1e-4f && attenuation > 0.0f) {
            const Vec3 direction = delta / distance;
            Vec3 right = cross(listener.forward, listener.up);
            const f32 rightLen = length(right);
            if (rightLen > 1e-4f) {
                right = right / rightLen;
                pan = clampValue(dot(direction, right) * voice.spatialParams.panStrength, -1.0f, 1.0f);
            }
        }
        const f32 leftGain = std::sqrt((1.0f - pan) * 0.5f);
        const f32 rightGain = std::sqrt((1.0f + pan) * 0.5f);
        const f32 scalar = volume * attenuation;
        targetLeft = leftGain * scalar;
        targetRight = rightGain * scalar;
    }

    void processEffects(BusState &bus, f32 *buffer, u32 frames) noexcept
    {
        const BusEffects &fx = bus.effects;
        const f32 sr = static_cast<f32>(sampleRate);
        const bool filters = fx.lowPassEnabled || fx.highPassEnabled;
        f32 lowAlpha = 0.0f;
        f32 highAlpha = 0.0f;
        if (fx.lowPassEnabled) {
            const f32 cutoff = clampValue(fx.lowPassHz, 20.0f, sr * 0.45f);
            lowAlpha = 1.0f - std::exp(-kTwoPi * cutoff / sr);
        }
        if (fx.highPassEnabled) {
            const f32 cutoff = clampValue(fx.highPassHz, 10.0f, sr * 0.45f);
            highAlpha = 1.0f / (1.0f + kTwoPi * cutoff / sr);
        }
        const bool driveActive = fx.driveEnabled || bus.driveMix > 1e-4f;
        const f32 driveAmount = clampValue(fx.drive, 0.1f, 10.0f);
        const f32 driveNorm = std::tanh(driveAmount);
        const f32 driveInvNorm = driveNorm > 1e-6f ? 1.0f / driveNorm : 1.0f;
        const bool delayActive = fx.delayEnabled || bus.delayWet > 1e-4f;
        const f32 delayFramesFloat = clampValue(fx.delayMs, 1.0f, 1000.0f) * 0.001f * sr;
        u32 delayFrames = static_cast<u32>(delayFramesFloat + 0.5f);
        if (delayFrames < 1u) {
            delayFrames = 1u;
        }
        if (delayFrames >= bus.maxDelayFrames) {
            delayFrames = bus.maxDelayFrames - 1u;
        }
        const f32 delayFeedback = clampValue(fx.delayFeedback, 0.0f, 0.92f);
        const bool reverbActive = fx.reverbEnabled || bus.reverbWet > 1e-4f;
        const f32 reverbFeedback = clampValue(0.2f + clampValue(fx.reverbRoom, 0.0f, 1.0f) * 0.65f,
                                              0.0f, 0.9f);

        for (u32 i = 0; i < frames; ++i) {
            f32 left = buffer[i * kMixChannels];
            f32 right = buffer[i * kMixChannels + 1u];

            if (filters) {
                if (fx.lowPassEnabled) {
                    bus.lowL += (left - bus.lowL) * lowAlpha;
                    bus.lowR += (right - bus.lowR) * lowAlpha;
                    left = bus.lowL;
                    right = bus.lowR;
                }
                if (fx.highPassEnabled) {
                    const f32 outL = highAlpha * (bus.hpPrevOutL + left - bus.hpPrevInL);
                    bus.hpPrevInL = left;
                    bus.hpPrevOutL = outL;
                    const f32 outR = highAlpha * (bus.hpPrevOutR + right - bus.hpPrevInR);
                    bus.hpPrevInR = right;
                    bus.hpPrevOutR = outR;
                    left = outL;
                    right = outR;
                }
            }

            if (driveActive) {
                const f32 target = fx.driveEnabled ? 1.0f : 0.0f;
                bus.driveMix += (target - bus.driveMix) * busCoef;
                const f32 wetL = std::tanh(left * driveAmount) * driveInvNorm;
                const f32 wetR = std::tanh(right * driveAmount) * driveInvNorm;
                left += (wetL - left) * bus.driveMix;
                right += (wetR - right) * bus.driveMix;
            }

            if (delayActive) {
                const f32 target = fx.delayEnabled ? clampValue(fx.delayMix, 0.0f, 1.0f) : 0.0f;
                bus.delayWet += (target - bus.delayWet) * busCoef;
                u32 readPos = bus.delayPosition + bus.maxDelayFrames - delayFrames;
                if (readPos >= bus.maxDelayFrames) {
                    readPos -= bus.maxDelayFrames;
                }
                const f32 delayedL = bus.delayL[readPos];
                const f32 delayedR = bus.delayR[readPos];
                bus.delayL[bus.delayPosition] = left + delayedL * delayFeedback;
                bus.delayR[bus.delayPosition] = right + delayedR * delayFeedback;
                ++bus.delayPosition;
                if (bus.delayPosition >= bus.maxDelayFrames) {
                    bus.delayPosition = 0;
                }
                left += delayedL * bus.delayWet;
                right += delayedR * bus.delayWet;
            }

            if (reverbActive) {
                const f32 target = fx.reverbEnabled ? clampValue(fx.reverbMix, 0.0f, 1.0f) : 0.0f;
                bus.reverbWet += (target - bus.reverbWet) * busCoef;
                const f32 wetL =
                    (bus.combL0.process(left, reverbFeedback, 0.35f) +
                     bus.combL1.process(left, reverbFeedback, 0.35f)) *
                    0.5f;
                const f32 wetR =
                    (bus.combR0.process(right, reverbFeedback, 0.35f) +
                     bus.combR1.process(right, reverbFeedback, 0.35f)) *
                    0.5f;
                left += wetL * bus.reverbWet;
                right += wetR * bus.reverbWet;
            }

            buffer[i * kMixChannels] = left;
            buffer[i * kMixChannels + 1u] = right;
        }
    }

    void renderChunk(f32 *out, u32 frames) noexcept
    {
        bool anySolo = false;
        for (u32 b = 1; b < kBusCount; ++b) {
            if (buses[b].solo) {
                anySolo = true;
            }
        }
        for (u32 b = 0; b < kBusCount; ++b) {
            BusState &bus = buses[b];
            f32 target = bus.volume;
            if (bus.mute) {
                target = 0.0f;
            } else if (b != 0 && anySolo && !bus.solo) {
                target = 0.0f;
            }
            bus.gain.target = target;
        }

        const usize sampleCount = static_cast<usize>(kBusCount) * frames * kMixChannels;
        std::fill(busAudio.begin(), busAudio.begin() + sampleCount, 0.0f);

        const u32 endFadeFrames = sampleRate > 1000u ? sampleRate / 333u : 1u;

        for (u32 vi = 0; vi < kMaxVoices; ++vi) {
            MixVoice &voice = voices[vi];
            if (!voice.active) {
                continue;
            }
            if (voice.sound == nullptr || voice.sound->data() == nullptr || voice.sound->frames() == 0) {
                voice.active = false;
                continue;
            }
            f32 targetLeft = 0.0f;
            f32 targetRight = 0.0f;
            computeTargets(voice, targetLeft, targetRight);

            u32 busIndex = static_cast<u32>(voice.bus);
            if (busIndex >= kBusCount) {
                busIndex = static_cast<u32>(Bus::Sfx);
            }
            f32 *dest = &busAudio[static_cast<usize>(busIndex) * frames * kMixChannels];
            const f32 *samples = voice.sound->data();
            const usize sampleFrames = voice.sound->frames();
            const f64 advance = static_cast<f64>(voice.sound->sampleRate()) /
                                static_cast<f64>(sampleRate) * static_cast<f64>(voice.pitch);

            for (u32 i = 0; i < frames; ++i) {
                voice.gainLeft += (targetLeft - voice.gainLeft) * voiceCoef;
                voice.gainRight += (targetRight - voice.gainRight) * voiceCoef;
                if (voice.stopping && std::fabs(voice.gainLeft) < kSilenceThreshold &&
                    std::fabs(voice.gainRight) < kSilenceThreshold) {
                    voice.active = false;
                    break;
                }
                if (voice.playhead >= static_cast<f64>(sampleFrames)) {
                    if (voice.loop) {
                        voice.playhead = std::fmod(voice.playhead, static_cast<f64>(sampleFrames));
                    } else {
                        voice.active = false;
                        break;
                    }
                }
                const usize i0 = static_cast<usize>(voice.playhead);
                const f32 frac = static_cast<f32>(voice.playhead - static_cast<f64>(i0));
                usize i1 = i0 + 1u;
                if (i1 >= sampleFrames) {
                    i1 = voice.loop ? 0u : i0;
                }
                f32 sample = samples[i0] + (samples[i1] - samples[i0]) * frac;
                if (!voice.loop) {
                    const f64 remaining = static_cast<f64>(sampleFrames) - voice.playhead;
                    if (remaining < static_cast<f64>(endFadeFrames)) {
                        const f32 fade = static_cast<f32>(remaining / static_cast<f64>(endFadeFrames));
                        sample *= clampValue(fade, 0.0f, 1.0f);
                    }
                }
                dest[i * kMixChannels] += sample * voice.gainLeft;
                dest[i * kMixChannels + 1u] += sample * voice.gainRight;
                voice.playhead += advance;
            }
        }

        f32 *master = busAudio.data();
        for (u32 b = 1; b < kBusCount; ++b) {
            f32 *busBuffer = &busAudio[static_cast<usize>(b) * frames * kMixChannels];
            processEffects(buses[b], busBuffer, frames);
            for (u32 i = 0; i < frames; ++i) {
                const f32 gain = buses[b].gain.next();
                busBuffer[i * kMixChannels] *= gain;
                busBuffer[i * kMixChannels + 1u] *= gain;
            }
            for (u32 i = 0; i < frames * kMixChannels; ++i) {
                master[i] += busBuffer[i];
            }
        }
        processEffects(buses[0], master, frames);
        for (u32 i = 0; i < frames; ++i) {
            const f32 left = softLimit(master[i * kMixChannels] * buses[0].gain.next());
            const f32 right = softLimit(master[i * kMixChannels + 1u] * buses[0].gain.current);
            out[i * kMixChannels] = left;
            out[i * kMixChannels + 1u] = right;
        }
    }

    void render(f32 *out, u32 frames) noexcept
    {
        u32 done = 0;
        while (done < frames) {
            const u32 chunk = frames - done < kMixBlockFrames ? frames - done : kMixBlockFrames;
            renderChunk(out + static_cast<usize>(done) * kMixChannels, chunk);
            done += chunk;
        }
    }
};

Mixer::~Mixer()
{
    shutdown();
}

bool Mixer::init(u32 sampleRate) noexcept
{
    if (impl_ != nullptr) {
        return true;
    }
    auto *impl = new Impl();
    if (!impl->init(sampleRate)) {
        delete impl;
        return false;
    }
    impl_ = impl;
    return true;
}

void Mixer::shutdown() noexcept
{
    delete impl_;
    impl_ = nullptr;
}

u32 Mixer::sampleRate() const noexcept
{
    return impl_ != nullptr ? impl_->sampleRate : kSampleRate;
}

void Mixer::setListener(Vec3 position, Vec3 forward, Vec3 up) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    impl_->listener.position = position;
    impl_->listener.forward = forward;
    impl_->listener.up = up;
}

const Listener &Mixer::listener() const noexcept
{
    static const Listener fallback{};
    return impl_ != nullptr ? impl_->listener : fallback;
}

VoiceId Mixer::play2D(const Sound &sound, f32 volume, f32 pitch, Bus bus, bool loop,
                      VoiceId requestedId) noexcept
{
    if (impl_ == nullptr) {
        return kInvalidVoice;
    }
    return impl_->startVoice(sound, false, Vec3{}, volume, pitch, bus, loop, SpatialParams{},
                             requestedId);
}

VoiceId Mixer::play3D(const Sound &sound, Vec3 position, f32 volume, f32 pitch, Bus bus, bool loop,
                      const SpatialParams &spatial, VoiceId requestedId) noexcept
{
    if (impl_ == nullptr) {
        return kInvalidVoice;
    }
    return impl_->startVoice(sound, true, position, volume, pitch, bus, loop, spatial, requestedId);
}

void Mixer::stopVoice(VoiceId id) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (MixVoice *voice = impl_->findVoice(id)) {
        voice->stopping = true;
    }
}

void Mixer::stopAll() noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    for (u32 i = 0; i < kMaxVoices; ++i) {
        if (impl_->voices[i].active) {
            impl_->voices[i].stopping = true;
        }
    }
}

void Mixer::setVoicePosition(VoiceId id, Vec3 position) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (MixVoice *voice = impl_->findVoice(id)) {
        voice->position = position;
    }
}

void Mixer::setVoiceVolume(VoiceId id, f32 volume) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (MixVoice *voice = impl_->findVoice(id)) {
        voice->volume = volume > 0.0f ? volume : 0.0f;
    }
}

void Mixer::setVoicePitch(VoiceId id, f32 pitch) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (MixVoice *voice = impl_->findVoice(id)) {
        voice->pitch = clampValue(pitch, 0.05f, 4.0f);
    }
}

void Mixer::setBusVolume(Bus bus, f32 volume) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->buses[index].volume = clampValue(volume, 0.0f, 2.0f);
}

f32 Mixer::busVolume(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return 0.0f;
    }
    return impl_->buses[index].volume;
}

void Mixer::setBusMute(Bus bus, bool mute) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->buses[index].mute = mute;
}

bool Mixer::busMute(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    return impl_ != nullptr && index < kBusCount && impl_->buses[index].mute;
}

void Mixer::setBusSolo(Bus bus, bool solo) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->buses[index].solo = solo;
}

bool Mixer::busSolo(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    return impl_ != nullptr && index < kBusCount && impl_->buses[index].solo;
}

void Mixer::setBusEffects(Bus bus, const BusEffects &effects) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->buses[index].effects = effects;
}

const BusEffects &Mixer::busEffects(Bus bus) const noexcept
{
    static const BusEffects fallback{};
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return fallback;
    }
    return impl_->buses[index].effects;
}

u32 Mixer::activeVoiceCount() const noexcept
{
    if (impl_ == nullptr) {
        return 0;
    }
    u32 count = 0;
    for (u32 i = 0; i < kMaxVoices; ++i) {
        if (impl_->voices[i].active) {
            ++count;
        }
    }
    return count;
}

void Mixer::render(f32 *interleavedStereo, u32 frames) noexcept
{
    if (interleavedStereo == nullptr || frames == 0) {
        return;
    }
    if (impl_ == nullptr) {
        std::memset(interleavedStereo, 0,
                    static_cast<usize>(frames) * kMixChannels * sizeof(f32));
        return;
    }
    impl_->render(interleavedStereo, frames);
}

// ---------------------------------------------------------------------------
// Audio (threads, command ring, PCM ring)
// ---------------------------------------------------------------------------
namespace {

enum class CommandType : u8 {
    Play,
    Stop,
    StopAll,
    VoicePosition,
    VoiceVolume,
    VoicePitch,
    Listener,
    BusVolume,
    BusMute,
    BusSolo,
    BusEffects,
};

struct AudioCommand {
    CommandType type = CommandType::StopAll;
    VoiceId id = kInvalidVoice;
    Bus bus = Bus::Sfx;
    const Sound *sound = nullptr;
    Vec3 v0{};
    Vec3 v1{};
    Vec3 v2{};
    f32 f0 = 0.0f;
    f32 f1 = 0.0f;
    bool flag = false;
    bool spatial = false;
    SpatialParams spatialParams{};
    BusEffects effects{};
};

} // namespace

struct Audio::Impl {
    u32 sampleRate = kSampleRate;
    PcmRing pcm;
    SpscRing<AudioCommand, 256> commands;
    Mixer mixer;
    std::thread mixerThread;
    std::thread deviceThread;
    std::atomic<bool> quit{false};
    std::atomic<bool> startupDone{false};
    std::atomic<bool> initialized{false};
    AudioBackend *backend = nullptr;
    std::atomic<const char *> backendName{"none"};
    std::atomic<f32> backendLatency{0.0f};
    std::atomic<u32> underruns{0};
    std::atomic<u32> reopens{0};
    std::atomic<u32> dropped{0};
    std::atomic<u32> activeVoiceCounter{0};
    std::atomic<bool> stopAllRequested{false};
    std::atomic<f32> busVolume[kBusCount];
    std::atomic<bool> busMute[kBusCount];
    std::atomic<bool> busSolo[kBusCount];
    BusEffects busEffects[kBusCount];
    VoiceId nextVoiceId = 1;

    Impl() noexcept
    {
        for (u32 i = 0; i < kBusCount; ++i) {
            busVolume[i].store(1.0f, std::memory_order_relaxed);
            busMute[i].store(false, std::memory_order_relaxed);
            busSolo[i].store(false, std::memory_order_relaxed);
            busEffects[i] = BusEffects{};
        }
    }

    void pushCommand(const AudioCommand &command) noexcept
    {
        // Queue full: drop the newest control change, never wait for the audio
        // thread. The game frame keeps running.
        (void)commands.push(command);
    }

    void applyCommands() noexcept
    {
        AudioCommand command;
        while (commands.pop(command)) {
            switch (command.type) {
            case CommandType::Play:
                if (command.sound != nullptr) {
                    if (command.spatial) {
                        (void)mixer.play3D(*command.sound, command.v0, command.f0, command.f1,
                                           command.bus, command.flag, command.spatialParams,
                                           command.id);
                    } else {
                        (void)mixer.play2D(*command.sound, command.f0, command.f1, command.bus,
                                           command.flag, command.id);
                    }
                }
                break;
            case CommandType::Stop:
                mixer.stopVoice(command.id);
                break;
            case CommandType::StopAll:
                mixer.stopAll();
                break;
            case CommandType::VoicePosition:
                mixer.setVoicePosition(command.id, command.v0);
                break;
            case CommandType::VoiceVolume:
                mixer.setVoiceVolume(command.id, command.f0);
                break;
            case CommandType::VoicePitch:
                mixer.setVoicePitch(command.id, command.f0);
                break;
            case CommandType::Listener:
                mixer.setListener(command.v0, command.v1, command.v2);
                break;
            case CommandType::BusVolume:
                mixer.setBusVolume(command.bus, command.f0);
                break;
            case CommandType::BusMute:
                mixer.setBusMute(command.bus, command.flag);
                break;
            case CommandType::BusSolo:
                mixer.setBusSolo(command.bus, command.flag);
                break;
            case CommandType::BusEffects:
                mixer.setBusEffects(command.bus, command.effects);
                break;
            }
        }
        activeVoiceCounter.store(mixer.activeVoiceCount(), std::memory_order_release);
    }

    void mixerMain() noexcept
    {
        f32 block[kMixBlockFrames * kMixChannels];
        const auto blockDuration = std::chrono::microseconds(
            static_cast<i64>(1000000.0 * static_cast<f64>(kMixBlockFrames) /
                             static_cast<f64>(sampleRate) + 0.5));
        auto next = std::chrono::steady_clock::now();
        while (!quit.load(std::memory_order_acquire)) {
            applyCommands();
            if (stopAllRequested.exchange(false, std::memory_order_acq_rel)) {
                mixer.stopAll();
            }
            if (pcm.freeFrames() < kMixBlockFrames) {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                next = std::chrono::steady_clock::now();
                continue;
            }
            mixer.render(block, kMixBlockFrames);
            activeVoiceCounter.store(mixer.activeVoiceCount(), std::memory_order_release);
            const u32 written = pcm.write(block, kMixBlockFrames);
            if (written < kMixBlockFrames) {
                dropped.fetch_add(kMixBlockFrames - written, std::memory_order_relaxed);
            }
            next += blockDuration;
            const auto now = std::chrono::steady_clock::now();
            if (now > next && now - next > std::chrono::milliseconds(50)) {
                next = now;
            }
            if (next > now) {
                std::this_thread::sleep_until(next);
            }
        }
    }

    void deviceMain() noexcept
    {
        bool opened = false;
        if (backend != nullptr) {
            opened = backend->open(sampleRate, kMixChannels, kDeviceChunkFrames);
        }
        if (!opened) {
            if (backend != nullptr) {
                backend->close();
                delete backend;
                backend = nullptr;
            }
            backend = new NullAudioBackend();
            std::fprintf(stderr, "[Renderbud] audio unavailable, using null backend.\n");
            opened = backend->open(sampleRate, kMixChannels, kDeviceChunkFrames);
        }
        if (opened) {
            backendName.store(backend->name(), std::memory_order_release);
            backendLatency.store(backend->latency(), std::memory_order_release);
        }
        startupDone.store(true, std::memory_order_release);
        if (!opened) {
            while (!quit.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return;
        }

        u32 fadeRemaining = 0;
        while (!quit.load(std::memory_order_acquire)) {
            f32 chunk[kDeviceChunkFrames * kMixChannels];
            u32 got = 0;
            bool waited = false;
            while (!quit.load(std::memory_order_acquire) && got < kDeviceChunkFrames) {
                const u32 count = pcm.read(chunk + got * kMixChannels, kDeviceChunkFrames - got);
                if (count == 0) {
                    if (!waited) {
                        underruns.fetch_add(1, std::memory_order_relaxed);
                        waited = true;
                    }
                    std::this_thread::sleep_for(std::chrono::microseconds(500));
                }
                got += count;
            }
            if (quit.load(std::memory_order_acquire)) {
                break;
            }
            if (fadeRemaining > 0) {
                for (u32 i = 0; i < kDeviceChunkFrames && fadeRemaining > 0; ++i) {
                    const f32 gain = static_cast<f32>(kDeviceFadeFrames - fadeRemaining) /
                                     static_cast<f32>(kDeviceFadeFrames);
                    chunk[i * kMixChannels] *= gain;
                    chunk[i * kMixChannels + 1u] *= gain;
                    --fadeRemaining;
                }
            }
            const bool ok = backend != nullptr && backend->write(chunk, kDeviceChunkFrames);
            if (!ok) {
                if (quit.load(std::memory_order_acquire)) {
                    break;
                }
                reopens.fetch_add(1, std::memory_order_relaxed);
                backendLatency.store(0.0f, std::memory_order_release);
                if (backend != nullptr) {
                    backend->close();
                }
                bool reopened = false;
                while (!quit.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(120));
                    if (backend != nullptr &&
                        backend->open(sampleRate, kMixChannels, kDeviceChunkFrames)) {
                        reopened = true;
                        break;
                    }
                    if (backend != nullptr) {
                        backend->close();
                    }
                }
                if (quit.load(std::memory_order_acquire)) {
                    break;
                }
                if (!reopened) {
                    break;
                }
                backendLatency.store(backend->latency(), std::memory_order_release);
                fadeRemaining = kDeviceFadeFrames;
                continue;
            }
        }
        if (backend != nullptr) {
            backend->close();
        }
    }
};

Audio::~Audio()
{
    shutdown();
}

bool Audio::init() noexcept
{
    if (impl_ != nullptr) {
        return true;
    }
    AudioBackend *backend = nullptr;
    const char *disabled = std::getenv("APEX_AUDIO");
    const char *forced = std::getenv("APEX_AUDIO_BACKEND");
    const bool useNull = (disabled != nullptr && std::atoi(disabled) == 0) ||
                         (forced != nullptr && std::strcmp(forced, "null") == 0);
    if (useNull) {
        backend = new NullAudioBackend();
    } else {
        backend = createPlatformAudioBackend();
        if (backend == nullptr) {
            std::fprintf(stderr, "[Renderbud] audio unavailable, using null backend.\n");
            backend = new NullAudioBackend();
        }
    }
    return startWithBackend(backend);
}

bool Audio::initWithBackend(AudioBackend *backend) noexcept
{
    if (impl_ != nullptr || backend == nullptr) {
        return false;
    }
    return startWithBackend(backend);
}

bool Audio::startWithBackend(AudioBackend *backend) noexcept
{
    auto *impl = new Impl();
    impl->backend = backend;
    if (!impl->mixer.init(impl->sampleRate)) {
        delete backend;
        delete impl;
        return false;
    }
    impl_ = impl;
    impl->deviceThread = std::thread(&Impl::deviceMain, impl);
    impl->mixerThread = std::thread(&Impl::mixerMain, impl);
    const auto start = std::chrono::steady_clock::now();
    while (!impl->startupDone.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(3)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    impl->initialized.store(true, std::memory_order_release);
    return true;
}

void Audio::shutdown() noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    Impl *impl = impl_;
    impl->quit.store(true, std::memory_order_release);
    if (impl->mixerThread.joinable()) {
        impl->mixerThread.join();
    }
    if (impl->deviceThread.joinable()) {
        impl->deviceThread.join();
    }
    if (impl->backend != nullptr) {
        delete impl->backend;
        impl->backend = nullptr;
    }
    impl->mixer.shutdown();
    impl_ = nullptr;
    delete impl;
}

bool Audio::isInitialized() const noexcept
{
    return impl_ != nullptr && impl_->initialized.load(std::memory_order_acquire);
}

const char *Audio::backendName() const noexcept
{
    if (impl_ == nullptr) {
        return "none";
    }
    const char *name = impl_->backendName.load(std::memory_order_acquire);
    return name != nullptr ? name : "none";
}

u32 Audio::sampleRate() const noexcept
{
    return impl_ != nullptr ? impl_->sampleRate : kSampleRate;
}

f32 Audio::latency() const noexcept
{
    if (impl_ == nullptr || !impl_->initialized.load(std::memory_order_acquire)) {
        return 0.0f;
    }
    const f32 device = impl_->backendLatency.load(std::memory_order_acquire);
    const u32 queued = impl_->pcm.available();
    return device + static_cast<f32>(queued) / static_cast<f32>(impl_->sampleRate);
}

u32 Audio::underruns() const noexcept
{
    return impl_ != nullptr ? impl_->underruns.load(std::memory_order_relaxed) : 0u;
}

u32 Audio::deviceReopens() const noexcept
{
    return impl_ != nullptr ? impl_->reopens.load(std::memory_order_relaxed) : 0u;
}

u32 Audio::droppedFrames() const noexcept
{
    return impl_ != nullptr ? impl_->dropped.load(std::memory_order_relaxed) : 0u;
}

VoiceId Audio::play2D(const Sound &sound, f32 volume, f32 pitch, Bus bus, bool loop) noexcept
{
    if (impl_ == nullptr || !impl_->initialized.load(std::memory_order_acquire) ||
        sound.frames() == 0) {
        return kInvalidVoice;
    }
    VoiceId id = impl_->nextVoiceId++;
    if (id == kInvalidVoice) {
        id = impl_->nextVoiceId++;
    }
    AudioCommand command;
    command.type = CommandType::Play;
    command.id = id;
    command.bus = bus;
    command.sound = &sound;
    command.f0 = volume;
    command.f1 = pitch;
    command.flag = loop;
    command.spatial = false;
    if (!impl_->commands.push(command)) {
        return kInvalidVoice;
    }
    return id;
}

VoiceId Audio::play3D(const Sound &sound, Vec3 position, f32 volume, f32 pitch, Bus bus, bool loop,
                      const SpatialParams &spatial) noexcept
{
    if (impl_ == nullptr || !impl_->initialized.load(std::memory_order_acquire) ||
        sound.frames() == 0) {
        return kInvalidVoice;
    }
    VoiceId id = impl_->nextVoiceId++;
    if (id == kInvalidVoice) {
        id = impl_->nextVoiceId++;
    }
    AudioCommand command;
    command.type = CommandType::Play;
    command.id = id;
    command.bus = bus;
    command.sound = &sound;
    command.v0 = position;
    command.f0 = volume;
    command.f1 = pitch;
    command.flag = loop;
    command.spatial = true;
    command.spatialParams = spatial;
    if (!impl_->commands.push(command)) {
        return kInvalidVoice;
    }
    return id;
}

void Audio::stopVoice(VoiceId id) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    AudioCommand command;
    command.type = CommandType::Stop;
    command.id = id;
    impl_->pushCommand(command);
}

void Audio::stopAll() noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    // Dedicated flag: a full command queue must never swallow stopAll.
    impl_->stopAllRequested.store(true, std::memory_order_release);
}

void Audio::setVoicePosition(VoiceId id, Vec3 position) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    AudioCommand command;
    command.type = CommandType::VoicePosition;
    command.id = id;
    command.v0 = position;
    impl_->pushCommand(command);
}

void Audio::setVoiceVolume(VoiceId id, f32 volume) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    AudioCommand command;
    command.type = CommandType::VoiceVolume;
    command.id = id;
    command.f0 = volume;
    impl_->pushCommand(command);
}

void Audio::setVoicePitch(VoiceId id, f32 pitch) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    AudioCommand command;
    command.type = CommandType::VoicePitch;
    command.id = id;
    command.f0 = pitch;
    impl_->pushCommand(command);
}

void Audio::setListener(Vec3 position, Vec3 forward, Vec3 up) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    AudioCommand command;
    command.type = CommandType::Listener;
    command.v0 = position;
    command.v1 = forward;
    command.v2 = up;
    impl_->pushCommand(command);
}

void Audio::setBusVolume(Bus bus, f32 volume) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    const f32 value = clampValue(volume, 0.0f, 2.0f);
    impl_->busVolume[index].store(value, std::memory_order_relaxed);
    AudioCommand command;
    command.type = CommandType::BusVolume;
    command.bus = bus;
    command.f0 = value;
    impl_->pushCommand(command);
}

f32 Audio::busVolume(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return 0.0f;
    }
    return impl_->busVolume[index].load(std::memory_order_relaxed);
}

void Audio::setBusMute(Bus bus, bool mute) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->busMute[index].store(mute, std::memory_order_relaxed);
    AudioCommand command;
    command.type = CommandType::BusMute;
    command.bus = bus;
    command.flag = mute;
    impl_->pushCommand(command);
}

bool Audio::busMute(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    return impl_ != nullptr && index < kBusCount &&
           impl_->busMute[index].load(std::memory_order_relaxed);
}

void Audio::setBusSolo(Bus bus, bool solo) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->busSolo[index].store(solo, std::memory_order_relaxed);
    AudioCommand command;
    command.type = CommandType::BusSolo;
    command.bus = bus;
    command.flag = solo;
    impl_->pushCommand(command);
}

bool Audio::busSolo(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    return impl_ != nullptr && index < kBusCount &&
           impl_->busSolo[index].load(std::memory_order_relaxed);
}

void Audio::setBusEffects(Bus bus, const BusEffects &effects) noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return;
    }
    impl_->busEffects[index] = effects;
    AudioCommand command;
    command.type = CommandType::BusEffects;
    command.bus = bus;
    command.effects = effects;
    impl_->pushCommand(command);
}

BusEffects Audio::busEffects(Bus bus) const noexcept
{
    const u32 index = static_cast<u32>(bus);
    if (impl_ == nullptr || index >= kBusCount) {
        return BusEffects{};
    }
    return impl_->busEffects[index];
}

u32 Audio::activeVoices() const noexcept
{
    return impl_ != nullptr ? impl_->activeVoiceCounter.load(std::memory_order_acquire) : 0u;
}

} // namespace apex::audio
