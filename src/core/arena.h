#pragma once

#include <cstddef>

namespace apex::memory {

// Linear (bump) allocator.
//
// One single OS allocation happens in the constructor. From then on an
// allocation is four integer operations: align the cursor, move it, return the
// old address. There is no header per block, no free list and no fragmentation,
// so the bookkeeping cost is a few bytes for the whole arena instead of ~16-32
// bytes per allocation.
//
// Every engine buffer (meshes, textures, command buffer, world arrays, pixel
// and depth buffers) is carved from here at start-up. Nothing allocates inside
// the frame loop.
class ArenaAllocator {
public:
    static constexpr std::size_t kDefaultAlignment = 16;
    static constexpr std::size_t kBaseAlignment = 64;

    explicit ArenaAllocator(std::size_t capacityBytes);
    ~ArenaAllocator();

    ArenaAllocator(const ArenaAllocator &) = delete;
    ArenaAllocator &operator=(const ArenaAllocator &) = delete;

    // Returns nullptr when the request does not fit or the alignment is not a
    // power of two no larger than kBaseAlignment. No exception, no assert.
    [[nodiscard]] void *allocate(std::size_t sizeBytes,
                                 std::size_t alignment = kDefaultAlignment) noexcept;

    template <typename T>
    [[nodiscard]] T *allocateArray(std::size_t count) noexcept
    {
        return static_cast<T *>(allocate(sizeof(T) * count, alignof(T)));
    }

    void reset() noexcept { used_ = 0; }

    [[nodiscard]] std::size_t used() const noexcept { return used_; }
    [[nodiscard]] std::size_t peak() const noexcept { return peak_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

private:
    unsigned char *base_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t used_ = 0;
    std::size_t peak_ = 0;
};

} // namespace apex::memory
