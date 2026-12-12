#pragma once

#include <cstddef>
#include <new>
#include <utility>

#include "core/Types.h"

namespace apex::memory {

// Fixed-capacity object pool.
//
// The storage and the free list live inside the object itself, so a pool never
// touches the heap. Slots keep a stable address and are reused, which means the
// renderer can recycle GPU handles without growing the RAM footprint.
template <typename T, u32 Capacity>
class StaticPool {
public:
    static_assert(Capacity > 0, "a pool needs at least one slot");

    StaticPool() noexcept
    {
        // Fill the free list so create() hands out slots low index first.
        for (u32 i = 0; i < Capacity; ++i) {
            free_[i] = Capacity - 1u - i;
        }
        freeCount_ = Capacity;
    }

    ~StaticPool() = default;

    StaticPool(const StaticPool &) = delete;
    StaticPool &operator=(const StaticPool &) = delete;

    template <typename... Args>
    [[nodiscard]] T *create(Args &&...args) noexcept
    {
        if (freeCount_ == 0) {
            return nullptr;
        }
        const u32 index = free_[--freeCount_];
        void *slot = storage_ + (static_cast<std::size_t>(index) * sizeof(T));
        return new (slot) T(std::forward<Args>(args)...);
    }

    void destroy(T *object) noexcept
    {
        if (object == nullptr) {
            return;
        }
        auto *raw = reinterpret_cast<unsigned char *>(object);
        if (raw < storage_ || raw >= storage_ + sizeof(storage_)) {
            return; // not ours: ignore instead of corrupting the free list
        }
        const std::size_t bytes = static_cast<std::size_t>(raw - storage_);
        object->~T();
        free_[freeCount_++] = static_cast<u32>(bytes / sizeof(T));
    }

    [[nodiscard]] u32 activeCount() const noexcept { return Capacity - freeCount_; }
    [[nodiscard]] static constexpr u32 capacity() noexcept { return Capacity; }
    [[nodiscard]] static constexpr std::size_t byteSize() noexcept { return sizeof(storage_); }

private:
    alignas(T) unsigned char storage_[sizeof(T) * Capacity];
    u32 free_[Capacity];
    u32 freeCount_ = 0;
};

} // namespace apex::memory
