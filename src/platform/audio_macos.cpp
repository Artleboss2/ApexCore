// CoreAudio backend: AudioUnit default output with a render callback.
//
// The backend keeps a small lock-free SPSC ring for the real-time render
// callback. write() enqueues one mixer chunk and paces itself to the chunk
// duration, like a blocking device API. A CoreAudio property listener watches
// kAudioHardwarePropertyDefaultOutputDevice; when the default device changes,
// write() returns false and the audio thread reopens the new endpoint.

#include "audio/audio.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

namespace apex::audio {

namespace {

constexpr u32 kRingCapacity = 8192;
constexpr u32 kRingMask = kRingCapacity - 1u;

class CoreAudioBackend final : public AudioBackend {
public:
    ~CoreAudioBackend() noexcept override { close(); }

    bool open(u32 sampleRate, u32 channels, u32 framesPerBuffer) noexcept override
    {
        close();
        if (sampleRate == 0 || channels == 0 || channels > 2) {
            return false;
        }
        sampleRate_ = sampleRate;
        channels_ = channels;
        writeIndex_.store(0, std::memory_order_relaxed);
        readIndex_.store(0, std::memory_order_relaxed);
        underrunFrames_.store(0, std::memory_order_relaxed);
        deviceChanged_.store(false, std::memory_order_relaxed);

        device_ = defaultOutputDevice();
        if (device_ == kAudioObjectUnknown) {
            return false;
        }

        UInt32 bufferFrames = framesPerBuffer > 0 ? framesPerBuffer : 512u;
        if (bufferFrames < 64u) {
            bufferFrames = 64u;
        }
        if (bufferFrames > 4096u) {
            bufferFrames = 4096u;
        }
        AudioObjectPropertyAddress bufferAddress{kAudioDevicePropertyBufferFrameSize,
                                                 kAudioDevicePropertyScopeOutput,
                                                 kAudioObjectPropertyElementMain};
        AudioObjectSetPropertyData(device_, &bufferAddress, 0, nullptr, sizeof(bufferFrames),
                                   &bufferFrames);

        AudioObjectPropertyAddress defaultAddress{kAudioHardwarePropertyDefaultOutputDevice,
                                                  kAudioObjectPropertyScopeGlobal,
                                                  kAudioObjectPropertyElementMain};
        if (AudioObjectAddPropertyListener(kAudioObjectSystemObject, &defaultAddress,
                                           &CoreAudioBackend::deviceChangedProc, this) == noErr) {
            listenerInstalled_ = true;
        }

        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_DefaultOutput;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (component == nullptr) {
            close();
            return false;
        }
        if (AudioComponentInstanceNew(component, &unit_) != noErr || unit_ == nullptr) {
            close();
            return false;
        }

        AURenderCallbackStruct callback{};
        callback.inputProc = &CoreAudioBackend::renderProc;
        callback.inputProcRefCon = this;
        if (AudioUnitSetProperty(unit_, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                                 0, &callback, sizeof(callback)) != noErr) {
            close();
            return false;
        }

        AudioStreamBasicDescription format{};
        format.mSampleRate = static_cast<Float64>(sampleRate);
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        format.mBytesPerPacket = channels * static_cast<UInt32>(sizeof(f32));
        format.mFramesPerPacket = 1;
        format.mBytesPerFrame = channels * static_cast<UInt32>(sizeof(f32));
        format.mChannelsPerFrame = channels;
        format.mBitsPerChannel = 32;
        if (AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0,
                                 &format, sizeof(format)) != noErr) {
            close();
            return false;
        }

        if (AudioUnitInitialize(unit_) != noErr) {
            close();
            return false;
        }
        if (AudioOutputUnitStart(unit_) != noErr) {
            close();
            return false;
        }
        started_ = true;
        bufferFrames_ = bufferFrames;

        UInt32 actualFrames = 0;
        UInt32 actualSize = sizeof(actualFrames);
        if (AudioObjectGetPropertyData(device_, &bufferAddress, 0, nullptr, &actualSize,
                                       &actualFrames) == noErr &&
            actualFrames > 0) {
            bufferFrames_ = actualFrames;
        }
        UInt32 deviceLatency = 0;
        UInt32 latencySize = sizeof(deviceLatency);
        AudioObjectPropertyAddress latencyAddress{kAudioDevicePropertyLatency,
                                                  kAudioDevicePropertyScopeOutput,
                                                  kAudioObjectPropertyElementMain};
        (void)AudioObjectGetPropertyData(device_, &latencyAddress, 0, nullptr, &latencySize,
                                         &deviceLatency);
        UInt32 safetyOffset = 0;
        UInt32 safetySize = sizeof(safetyOffset);
        AudioObjectPropertyAddress safetyAddress{kAudioDevicePropertySafetyOffset,
                                                 kAudioDevicePropertyScopeOutput,
                                                 kAudioObjectPropertyElementMain};
        (void)AudioObjectGetPropertyData(device_, &safetyAddress, 0, nullptr, &safetySize,
                                         &safetyOffset);
        latency_ = static_cast<f32>(bufferFrames_ + deviceLatency + safetyOffset) /
                   static_cast<f32>(sampleRate_);
        if (latency_ <= 0.0f) {
            latency_ = static_cast<f32>(bufferFrames_) / static_cast<f32>(sampleRate_);
        }
        nextWriteTime_ = std::chrono::steady_clock::now();
        return true;
    }

    bool write(const f32 *interleavedStereo, u32 frames) noexcept override
    {
        if (!started_ || unit_ == nullptr || interleavedStereo == nullptr) {
            return false;
        }
        if (deviceChanged_.load(std::memory_order_acquire)) {
            return false;
        }
        const f32 *source = interleavedStereo;
        u32 remaining = frames;
        const auto waitStart = std::chrono::steady_clock::now();
        while (remaining > 0) {
            if (deviceChanged_.load(std::memory_order_acquire)) {
                return false;
            }
            const u32 count = ringWrite(source, remaining);
            source += static_cast<usize>(count) * channels_;
            remaining -= count;
            if (count == 0) {
                if (std::chrono::steady_clock::now() - waitStart > std::chrono::milliseconds(500)) {
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
        }

        const auto chunkDuration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<f64>(static_cast<f64>(frames) / static_cast<f64>(sampleRate_)));
        nextWriteTime_ += chunkDuration;
        auto now = std::chrono::steady_clock::now();
        if (now > nextWriteTime_ + std::chrono::milliseconds(100)) {
            nextWriteTime_ = now;
        }
        while (now < nextWriteTime_) {
            if (deviceChanged_.load(std::memory_order_acquire)) {
                return false;
            }
            auto wait = nextWriteTime_ - now;
            if (wait > std::chrono::milliseconds(5)) {
                wait = std::chrono::milliseconds(5);
            }
            std::this_thread::sleep_for(wait);
            now = std::chrono::steady_clock::now();
        }
        return !deviceChanged_.load(std::memory_order_acquire);
    }

    void close() noexcept override
    {
        if (listenerInstalled_) {
            AudioObjectPropertyAddress defaultAddress{kAudioHardwarePropertyDefaultOutputDevice,
                                                      kAudioObjectPropertyScopeGlobal,
                                                      kAudioObjectPropertyElementMain};
            (void)AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &defaultAddress,
                                                     &CoreAudioBackend::deviceChangedProc, this);
            listenerInstalled_ = false;
        }
        if (unit_ != nullptr) {
            if (started_) {
                (void)AudioOutputUnitStop(unit_);
            }
            (void)AudioUnitUninitialize(unit_);
            (void)AudioComponentInstanceDispose(unit_);
            unit_ = nullptr;
        }
        started_ = false;
        device_ = kAudioObjectUnknown;
        deviceChanged_.store(false, std::memory_order_relaxed);
        writeIndex_.store(0, std::memory_order_relaxed);
        readIndex_.store(0, std::memory_order_relaxed);
        bufferFrames_ = 0;
        sampleRate_ = 0;
        channels_ = 0;
        latency_ = 0.0f;
    }

    f32 latency() const noexcept override { return latency_; }
    const char *name() const noexcept override { return "CoreAudio"; }

private:
    static AudioDeviceID defaultOutputDevice() noexcept
    {
        AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultOutputDevice,
                                           kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
        AudioDeviceID device = kAudioObjectUnknown;
        UInt32 size = sizeof(device);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size,
                                       &device) != noErr) {
            return kAudioObjectUnknown;
        }
        return device;
    }

    static OSStatus deviceChangedProc(AudioObjectID, UInt32,
                                      const AudioObjectPropertyAddress[], void *clientData) noexcept
    {
        if (clientData != nullptr) {
            static_cast<CoreAudioBackend *>(clientData)->deviceChanged_.store(
                true, std::memory_order_release);
        }
        return noErr;
    }

    u32 ringWrite(const f32 *interleaved, u32 frames) noexcept
    {
        const u32 w = writeIndex_.load(std::memory_order_relaxed);
        const u32 r = readIndex_.load(std::memory_order_acquire);
        const u32 freeFrames = kRingCapacity - (w - r);
        const u32 count = frames < freeFrames ? frames : freeFrames;
        for (u32 i = 0; i < count; ++i) {
            const u32 slot = (w + i) & kRingMask;
            ring_[slot * kMixChannels] = interleaved[i * channels_];
            ring_[slot * kMixChannels + 1u] = interleaved[i * channels_ + 1u];
        }
        writeIndex_.store(w + count, std::memory_order_release);
        return count;
    }

    u32 ringRead(f32 *out, u32 frames) noexcept
    {
        const u32 r = readIndex_.load(std::memory_order_relaxed);
        const u32 w = writeIndex_.load(std::memory_order_acquire);
        const u32 available = w - r;
        const u32 count = frames < available ? frames : available;
        for (u32 i = 0; i < count; ++i) {
            const u32 slot = (r + i) & kRingMask;
            out[i * kMixChannels] = ring_[slot * kMixChannels];
            out[i * kMixChannels + 1u] = ring_[slot * kMixChannels + 1u];
        }
        readIndex_.store(r + count, std::memory_order_release);
        return count;
    }

    OSStatus renderFrames(UInt32 frameCount, AudioBufferList *ioData) noexcept
    {
        if (ioData == nullptr) {
            return noErr;
        }
        for (UInt32 b = 0; b < ioData->mNumberBuffers; ++b) {
            AudioBuffer &buffer = ioData->mBuffers[b];
            if (buffer.mData != nullptr && buffer.mDataByteSize > 0) {
                std::memset(buffer.mData, 0, buffer.mDataByteSize);
            }
        }
        if (ioData->mNumberBuffers == 0 || frameCount == 0) {
            return noErr;
        }

        if (ioData->mNumberBuffers == 1) {
            AudioBuffer &buffer = ioData->mBuffers[0];
            if (buffer.mData == nullptr) {
                return noErr;
            }
            const u32 stride = buffer.mNumberChannels > 0 ? buffer.mNumberChannels : channels_;
            f32 *destination = static_cast<f32 *>(buffer.mData);
            const u32 capacityFrames =
                static_cast<u32>(buffer.mDataByteSize /
                                 (stride * static_cast<UInt32>(sizeof(f32))));
            const u32 want = frameCount < capacityFrames ? frameCount : capacityFrames;
            if (stride == kMixChannels) {
                const u32 got = ringRead(destination, want);
                if (got < want) {
                    underrunFrames_.fetch_add(want - got, std::memory_order_relaxed);
                }
            } else if (stride == 1u) {
                f32 temp[kMixChannels];
                for (u32 i = 0; i < want; ++i) {
                    if (ringRead(temp, 1u) == 0) {
                        underrunFrames_.fetch_add(1u, std::memory_order_relaxed);
                        break;
                    }
                    destination[i] = (temp[0] + temp[1]) * 0.5f;
                }
            }
            return noErr;
        }

        // Non-interleaved fallback: each AudioBuffer holds one channel.
        f32 temp[256 * kMixChannels];
        u32 done = 0;
        while (done < frameCount) {
            u32 chunk = frameCount - done;
            if (chunk > 256u) {
                chunk = 256u;
            }
            const u32 got = ringRead(temp, chunk);
            if (got < chunk) {
                underrunFrames_.fetch_add(chunk - got, std::memory_order_relaxed);
            }
            if (got == 0) {
                break;
            }
            for (UInt32 b = 0; b < ioData->mNumberBuffers && b < channels_; ++b) {
                AudioBuffer &buffer = ioData->mBuffers[b];
                if (buffer.mData == nullptr) {
                    continue;
                }
                f32 *destination = static_cast<f32 *>(buffer.mData);
                const u32 capacity =
                    static_cast<u32>(buffer.mDataByteSize / static_cast<UInt32>(sizeof(f32)));
                for (u32 i = 0; i < got && done + i < capacity; ++i) {
                    destination[done + i] = temp[i * kMixChannels + b];
                }
            }
            done += got;
        }
        return noErr;
    }

    static OSStatus renderProc(void *refCon, AudioUnitRenderActionFlags *,
                               const AudioTimeStamp *, UInt32, UInt32 frameCount,
                               AudioBufferList *ioData) noexcept
    {
        if (refCon == nullptr) {
            return noErr;
        }
        return static_cast<CoreAudioBackend *>(refCon)->renderFrames(frameCount, ioData);
    }

    AudioComponentInstance unit_ = nullptr;
    AudioDeviceID device_ = kAudioObjectUnknown;
    std::atomic<bool> deviceChanged_{false};
    std::atomic<u32> writeIndex_{0};
    std::atomic<u32> readIndex_{0};
    std::atomic<u32> underrunFrames_{0};
    f32 ring_[kRingCapacity * kMixChannels]{};
    u32 sampleRate_ = 0;
    u32 channels_ = 0;
    u32 bufferFrames_ = 0;
    f32 latency_ = 0.0f;
    bool started_ = false;
    bool listenerInstalled_ = false;
    std::chrono::steady_clock::time_point nextWriteTime_{};
};

} // namespace

AudioBackend *createPlatformAudioBackend() noexcept
{
    return new CoreAudioBackend();
}

} // namespace apex::audio
