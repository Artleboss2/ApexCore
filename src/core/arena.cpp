#include "core/arena.h"

#include <new>

namespace apex::memory {

ArenaAllocator::ArenaAllocator(std::size_t capacityBytes)
    : capacity_(capacityBytes)
{
    // Exactly one OS allocation for the whole lifetime of the arena.
    // With -fno-exceptions a failed allocation terminates: the engine has a
    // fixed RAM budget and would not be able to run without it anyway.
    base_ = static_cast<unsigned char *>(
        ::operator new(capacity_, std::align_val_t{kBaseAlignment}));
}

ArenaAllocator::~ArenaAllocator()
{
    ::operator delete(base_, std::align_val_t{kBaseAlignment});
}

void *ArenaAllocator::allocate(std::size_t sizeBytes, std::size_t alignment) noexcept
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return nullptr;
    }
    if (alignment > kBaseAlignment) {
        return nullptr;
    }

    const std::size_t alignedOffset = (used_ + (alignment - 1)) & ~(alignment - 1);
    if (alignedOffset > capacity_ || sizeBytes > capacity_ - alignedOffset) {
        return nullptr;
    }

    used_ = alignedOffset + sizeBytes;
    if (used_ > peak_) {
        peak_ = used_;
    }
    return base_ + alignedOffset;
}

} // namespace apex::memory
