#pragma once

// Fundamental types of Renderbud. No OS header, no third-party header.

#include <cstddef>
#include <cstdint>

namespace apex {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;
using f32 = float;
using f64 = double;
using usize = std::size_t;

// Simulation step: the simulation always advances by exactly this amount, so a
// run is reproducible no matter how fast the machine renders.
inline constexpr f32 kFixedTimestep = 1.0f / 60.0f;

// Largest wall-clock delta fed to the accumulator. A slow frame can otherwise
// request hundreds of steps at once and stall.
inline constexpr f32 kMaxFrameTime = 0.25f;

} // namespace apex
