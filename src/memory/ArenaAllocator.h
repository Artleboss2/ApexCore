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
// reset() drops everything at once in O(1). The engine uses it to release the
// shader sources directly after they are compiled to GPU programs.
class ArenaAllocator {
public:
    // Default alignment of a returned block.
    static constexpr std::size_t kDefaultAlignment = 16;
    // Alignment of the arena base address. It is also the largest alignment a
    // caller may request, which keeps the allocator itself allocation-free.
    static constexpr std::size_t kBaseAlignment = 64;

    explicit ArenaAllocator(std::size_t capacityBytes);
    ~ArenaAllocator();

    ArenaAllocator(const ArenaAllocator &) = delete;
    ArenaAllocator &operator=(const ArenaAllocator &) = delete;

    // Returns nullptr when the request does not fit or the alignment is not a
    // power of two no larger than kBaseAlignment. No exception, no assert.
    [[nodiscard]] void *allocate(std::size_t sizeBytes,
                                 std::size_t alignment = kDefaultAlignment) noexcept;

    // Typed helper: allocates a raw array, no constructor is run.
    template <typename T>
    [[nodiscard]] T *allocateArray(std::size_t count) noexcept {
        return static_cast<T *>(allocate(sizeof(T) * count, alignof(T)));
    }

    // Releases every block at once. Peak usage is kept, so the monitor can
    // still report the real high-water mark.
    void reset() noexcept { used_ = 0; }

    [[nodiscard]] std::size_t used() const noexcept { return used_; }
    [[nodiscard]] std::size_t peak() const noexcept { return peak_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t available() const noexcept { return capacity_ - used_; }

private:
    unsigned char *base_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t used_ = 0;
    std::size_t peak_ = 0;
};

} // namespace apex::memory
