/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef ACORE_FRAME_ARENA_H
#define ACORE_FRAME_ARENA_H

#include "Define.h"
#include "Errors.h"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

class FrameArena
{
public:
    static constexpr std::size_t DefaultSlabSize = 64 * 1024;

    explicit FrameArena(std::size_t slabSize = DefaultSlabSize)
        : _slabSize(slabSize > 0 ? slabSize : DefaultSlabSize), _id(NextArenaId()) { }

    FrameArena(FrameArena const&) = delete;
    FrameArena& operator=(FrameArena const&) = delete;
    FrameArena(FrameArena&&) = delete;
    FrameArena& operator=(FrameArena&&) = delete;
    ~FrameArena() = default;

    // Allocates `size` bytes aligned to `align` (must be a non-zero power of two).
    // Returned pointers stay valid until the next Reset() or destruction of this arena.
    [[nodiscard]] uint8* Allocate(std::size_t size, std::size_t align = alignof(std::max_align_t))
    {
        ASSERT(align != 0 && (align & (align - 1)) == 0);

        if (size == 0)
            return nullptr;

        if (size > std::numeric_limits<std::size_t>::max() - (align - 1))
            return nullptr;

        if (!_slabs.empty())
        {
            if (uint8* ptr = TryAllocateFromSlab(_slabs[_currentSlab], size, align))
                return ptr;

            while (_currentSlab + 1 < _slabs.size())
            {
                ++_currentSlab;
                _currentOffset = 0;

                if (uint8* ptr = TryAllocateFromSlab(_slabs[_currentSlab], size, align))
                    return ptr;
            }
        }

        std::size_t const allocSize = std::max(_slabSize, size + (align - 1));
        Slab slab;
        slab.Data = std::make_unique<uint8[]>(allocSize);
        slab.Size = allocSize;
        _capacity += allocSize;

        _slabs.push_back(std::move(slab));
        _currentSlab = _slabs.size() - 1;
        _currentOffset = 0;

        uint8* ptr = TryAllocateFromSlab(_slabs[_currentSlab], size, align);
        ASSERT(ptr != nullptr);
        return ptr;
    }

    [[nodiscard]] uint8* AllocateCopy(uint8 const* src, std::size_t size, std::size_t align = 1)
    {
        if (!src || size == 0)
            return nullptr;

        uint8* dst = Allocate(size, align);
        if (!dst)
            return nullptr;

        std::memcpy(dst, src, size);
        return dst;
    }

    // Resets bump offsets and increments generation, keeping standard slabs warm while releasing transient oversized slabs.
    void Reset()
    {
        if (!_slabs.empty())
        {
            std::size_t writeIdx = 0;
            std::size_t keptCapacity = 0;
            for (std::size_t i = 0; i < _slabs.size(); ++i)
            {
                if (_slabs[i].Size <= _slabSize)
                {
                    keptCapacity += _slabs[i].Size;
                    if (writeIdx != i)
                        _slabs[writeIdx] = std::move(_slabs[i]);

                    ++writeIdx;
                }
            }

            _slabs.resize(writeIdx);
            _capacity = keptCapacity;
        }

        _currentSlab = 0;
        _currentOffset = 0;
        _bytesUsed = 0;
        if (++_generation == 0)
            _generation = 1;
    }

    [[nodiscard]] uint64 Id() const { return _id; }
    [[nodiscard]] std::size_t BytesUsed() const { return _bytesUsed; }
    [[nodiscard]] std::size_t Capacity() const { return _capacity; }
    [[nodiscard]] std::size_t SlabCount() const { return _slabs.size(); }
    [[nodiscard]] uint64 Generation() const { return _generation; }

private:
    struct Slab
    {
        std::unique_ptr<uint8[]> Data;
        std::size_t Size{0};
    };

    static uint64 NextArenaId()
    {
        static std::atomic<uint64> s_nextId{1};
        return s_nextId.fetch_add(1, std::memory_order_relaxed);
    }

    uint8* TryAllocateFromSlab(Slab& slab, std::size_t size, std::size_t align)
    {
        std::uintptr_t const base = reinterpret_cast<std::uintptr_t>(slab.Data.get());
        std::uintptr_t const cur = base + _currentOffset;
        std::uintptr_t const aligned = (cur + align - 1) & ~(align - 1);
        std::size_t const alignedOffset = static_cast<std::size_t>(aligned - base);

        if (alignedOffset > slab.Size || size > slab.Size - alignedOffset)
            return nullptr;

        std::size_t const newOffset = alignedOffset + size;
        _bytesUsed += newOffset - _currentOffset;
        _currentOffset = newOffset;
        return reinterpret_cast<uint8*>(aligned);
    }

    std::size_t _slabSize{DefaultSlabSize};
    uint64 _id{0};
    std::vector<Slab> _slabs;
    std::size_t _currentSlab{0};
    std::size_t _currentOffset{0};
    std::size_t _bytesUsed{0};
    std::size_t _capacity{0};
    uint64 _generation{1};
};

#endif // ACORE_FRAME_ARENA_H
