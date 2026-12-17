#include "assets/wav.h"

#include <cmath>
#include <cstring>

#include "assets/io.h"

namespace apex::assets {

namespace {

u16 readU16LE(const u8 *p) noexcept
{
    return static_cast<u16>(p[0] | (static_cast<u16>(p[1]) << 8));
}

u32 readU32LE(const u8 *p) noexcept
{
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

bool fail(AssetError *error, const char *file, const char *message) noexcept
{
    setAssetError(error, AssetErrorCode::CorruptData, file, message);
    return false;
}

} // namespace

bool decodeWav(const u8 *data, usize size, AudioData &out, AssetError *error,
               const char *file) noexcept
{
    clearAssetError(error);
    out = AudioData{};
    if (data == nullptr || size < 12u || std::memcmp(data, "RIFF", 4) != 0 ||
        std::memcmp(data + 8, "WAVE", 4) != 0) {
        return fail(error, file, "wav: bad RIFF/WAVE header");
    }
    bool haveFormat = false;
    bool haveData = false;
    u16 formatTag = 0;
    u16 channels = 0;
    u32 sampleRate = 0;
    u16 blockAlign = 0;
    u16 bitsPerSample = 0;
    const u8 *sampleData = nullptr;
    usize sampleBytes = 0;

    usize at = 12;
    while (at + 8u <= size) {
        const u8 *id = data + at;
        const u32 chunkSize = readU32LE(data + at + 4u);
        const usize body = at + 8u;
        if (chunkSize > size - body) {
            return fail(error, file, "wav: truncated chunk");
        }
        if (std::memcmp(id, "fmt ", 4) == 0) {
            if (chunkSize < 16u) {
                return fail(error, file, "wav: fmt chunk too short");
            }
            formatTag = readU16LE(data + body);
            channels = readU16LE(data + body + 2u);
            sampleRate = readU32LE(data + body + 4u);
            blockAlign = readU16LE(data + body + 12u);
            bitsPerSample = readU16LE(data + body + 14u);
            haveFormat = true;
        } else if (std::memcmp(id, "data", 4) == 0) {
            sampleData = data + body;
            sampleBytes = chunkSize;
            haveData = true;
        }
        at = body + chunkSize + (chunkSize & 1u);
    }
    if (!haveFormat) {
        return fail(error, file, "wav: missing fmt chunk");
    }
    if (!haveData) {
        return fail(error, file, "wav: missing data chunk");
    }
    if (channels == 0 || channels > 8u) {
        return fail(error, file, "wav: unsupported channel count");
    }
    if (sampleRate == 0 || sampleRate > 192000u) {
        return fail(error, file, "wav: unsupported sample rate");
    }
    if (formatTag != 1u && formatTag != 3u) {
        return fail(error, file, "wav: unsupported format tag");
    }
    if (formatTag == 1u && bitsPerSample != 8u && bitsPerSample != 16u &&
        bitsPerSample != 24u && bitsPerSample != 32u) {
        return fail(error, file, "wav: unsupported PCM bit depth");
    }
    if (formatTag == 3u && bitsPerSample != 32u && bitsPerSample != 64u) {
        return fail(error, file, "wav: unsupported float bit depth");
    }
    const u32 bytesPerSample = bitsPerSample / 8u;
    const u32 expectedAlign = static_cast<u32>(channels) * bytesPerSample;
    if (blockAlign == 0 || blockAlign != expectedAlign) {
        return fail(error, file, "wav: block alignment mismatch");
    }
    if (sampleBytes % blockAlign != 0) {
        return fail(error, file, "wav: data size is not a whole frame");
    }
    const usize frames = sampleBytes / blockAlign;
    if (frames == 0) {
        return fail(error, file, "wav: empty audio data");
    }
    if (frames > 64u * 1024u * 1024u ||
        static_cast<u64>(frames) * channels > 64ull * 1024ull * 1024ull) {
        return fail(error, file, "wav: audio too large");
    }

    out.sampleRate = sampleRate;
    out.channels = channels;
    out.frames = static_cast<u32>(frames);
    out.samples.resize(frames * channels);
    const usize sampleCount = frames * channels;
    for (usize i = 0; i < sampleCount; ++i) {
        const u8 *p = sampleData + i * bytesPerSample;
        f32 value = 0.0f;
        if (formatTag == 1u) {
            if (bitsPerSample == 8u) {
                value = (static_cast<f32>(p[0]) - 128.0f) / 128.0f;
            } else if (bitsPerSample == 16u) {
                const std::int16_t v = static_cast<std::int16_t>(readU16LE(p));
                value = static_cast<f32>(v) / 32768.0f;
            } else if (bitsPerSample == 24u) {
                i32 v = static_cast<i32>(p[0]) | (static_cast<i32>(p[1]) << 8) |
                        (static_cast<i32>(p[2]) << 16);
                if ((v & 0x800000) != 0) {
                    v |= ~0xFFFFFF;
                }
                value = static_cast<f32>(v) / 8388608.0f;
            } else {
                const i32 v = static_cast<i32>(readU32LE(p));
                value = static_cast<f32>(v) / 2147483648.0f;
            }
        } else if (bitsPerSample == 32u) {
            std::memcpy(&value, p, sizeof(value));
        } else {
            f64 wide = 0.0;
            std::memcpy(&wide, p, sizeof(wide));
            value = static_cast<f32>(wide);
        }
        if (!std::isfinite(value)) {
            value = 0.0f;
        }
        out.samples[i] = value;
    }
    return true;
}

bool loadWavFile(const char *path, AudioData &out, AssetError *error) noexcept
{
    clearAssetError(error);
    std::vector<u8> data;
    if (!readFile(path, data, error)) {
        return false;
    }
    return decodeWav(data.data(), data.size(), out, error, path);
}

void makePlaceholderAudio(AudioData &out) noexcept
{
    out.sampleRate = 48000;
    out.channels = 1;
    out.frames = 1;
    out.samples = {0.0f};
}

} // namespace apex::assets
