#pragma once

// WAV PCM/float decoder. Samples are interleaved float in [-1, 1].

#include <vector>

#include "assets/asset_error.h"
#include "core/types.h"

namespace apex::assets {

struct AudioData {
    u32 sampleRate = 0;
    u32 channels = 0;
    u32 frames = 0;
    std::vector<f32> samples; // frames * channels

    [[nodiscard]] bool valid() const noexcept
    {
        return sampleRate > 0 && channels > 0 && frames > 0 &&
               samples.size() == static_cast<usize>(frames) * channels;
    }
};

[[nodiscard]] bool decodeWav(const u8 *data, usize size, AudioData &out,
                             AssetError *error = nullptr, const char *file = nullptr) noexcept;
[[nodiscard]] bool loadWavFile(const char *path, AudioData &out,
                               AssetError *error = nullptr) noexcept;
void makePlaceholderAudio(AudioData &out) noexcept;

} // namespace apex::assets
