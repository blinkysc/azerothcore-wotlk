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

#ifndef ACORE_REFCOUNTEDPACKETBUF_H
#define ACORE_REFCOUNTEDPACKETBUF_H

#include "Common.h"
#include "WorldPacket.h"
#include <atomic>
#include <cstddef>
#include <cstring>
#include <limits>
#include <new>

class RefCountedPacketBuf;

class RefCountedPacketBufPtr
{
public:
    RefCountedPacketBufPtr() noexcept = default;
    RefCountedPacketBufPtr(std::nullptr_t) noexcept { }

    RefCountedPacketBufPtr(RefCountedPacketBufPtr const& other) noexcept;
    RefCountedPacketBufPtr(RefCountedPacketBufPtr&& other) noexcept
        : _ptr(other._ptr)
    {
        other._ptr = nullptr;
    }

    ~RefCountedPacketBufPtr() noexcept;

    RefCountedPacketBufPtr& operator=(RefCountedPacketBufPtr const& other) noexcept;
    RefCountedPacketBufPtr& operator=(RefCountedPacketBufPtr&& other) noexcept;
    RefCountedPacketBufPtr& operator=(std::nullptr_t) noexcept;

    void Reset() noexcept;

    [[nodiscard]] RefCountedPacketBuf const* Get() const noexcept { return _ptr; }
    [[nodiscard]] RefCountedPacketBuf const* operator->() const noexcept { return _ptr; }
    [[nodiscard]] RefCountedPacketBuf const& operator*() const noexcept { return *_ptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return _ptr != nullptr; }

    [[nodiscard]] bool operator==(RefCountedPacketBufPtr const& other) const noexcept { return _ptr == other._ptr; }
    [[nodiscard]] bool operator!=(RefCountedPacketBufPtr const& other) const noexcept { return _ptr != other._ptr; }
    [[nodiscard]] bool operator==(std::nullptr_t) const noexcept { return _ptr == nullptr; }
    [[nodiscard]] bool operator!=(std::nullptr_t) const noexcept { return _ptr != nullptr; }

private:
    friend class RefCountedPacketBuf;

    static RefCountedPacketBufPtr Adopt(RefCountedPacketBuf const* ptr) noexcept
    {
        RefCountedPacketBufPtr result;
        result._ptr = ptr;
        return result;
    }

    RefCountedPacketBuf const* _ptr{nullptr};
};

/// Immutable, intrusively reference-counted packet buffer stored in a single contiguous allocation.
/// Safe to share across multiple WorldSocket send queues without per-recipient payload copies.
class RefCountedPacketBuf final
{
public:
    RefCountedPacketBuf(RefCountedPacketBuf const&) = delete;
    RefCountedPacketBuf& operator=(RefCountedPacketBuf const&) = delete;

    [[nodiscard]] static RefCountedPacketBufPtr Create(WorldPacket const& packet)
    {
        return Create(packet.GetOpcode(), packet.empty() ? nullptr : packet.contents(), packet.size());
    }

    [[nodiscard]] static RefCountedPacketBufPtr Create(uint16 opcode, uint8 const* data, std::size_t size)
    {
        static_assert(alignof(RefCountedPacketBuf) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__,
            "RefCountedPacketBuf alignment must not exceed default operator new alignment");

        if (size > std::numeric_limits<std::size_t>::max() - sizeof(RefCountedPacketBuf))
            throw std::bad_array_new_length();

        void* raw = ::operator new(sizeof(RefCountedPacketBuf) + size);
        auto* buf = new (raw) RefCountedPacketBuf(opcode, size);
        if (size > 0)
        {
            uint8* payload = reinterpret_cast<uint8*>(buf + 1);
            if (data)
                std::memcpy(payload, data, size);
            else
                std::memset(payload, 0, size);
        }

        return RefCountedPacketBufPtr::Adopt(buf);
    }

    void AddRef() const noexcept
    {
        _refCount.fetch_add(1, std::memory_order_relaxed);
    }

    void Release() const noexcept
    {
        if (_refCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
            Destroy(this);
    }

    [[nodiscard]] uint8 const* Data() const noexcept
    {
        return _size > 0 ? reinterpret_cast<uint8 const*>(this + 1) : nullptr;
    }

    [[nodiscard]] std::size_t Size() const noexcept { return _size; }
    [[nodiscard]] bool Empty() const noexcept { return _size == 0; }
    [[nodiscard]] uint16 GetOpcode() const noexcept { return _opcode; }
    [[nodiscard]] uint32 RefCount() const noexcept { return _refCount.load(std::memory_order_relaxed); }

private:
    RefCountedPacketBuf(uint16 opcode, std::size_t size) noexcept
        : _refCount(1), _size(size), _opcode(opcode)
    {
    }

    ~RefCountedPacketBuf() noexcept = default;

    static void Destroy(RefCountedPacketBuf const* self) noexcept
    {
        void* raw = const_cast<RefCountedPacketBuf*>(self);
        self->~RefCountedPacketBuf();
        ::operator delete(raw);
    }

    mutable std::atomic<uint32> _refCount;
    std::size_t _size;
    uint16 _opcode;
};

inline RefCountedPacketBufPtr::RefCountedPacketBufPtr(RefCountedPacketBufPtr const& other) noexcept
    : _ptr(other._ptr)
{
    if (_ptr)
        _ptr->AddRef();
}

inline RefCountedPacketBufPtr::~RefCountedPacketBufPtr() noexcept
{
    if (_ptr)
        _ptr->Release();
}

inline RefCountedPacketBufPtr& RefCountedPacketBufPtr::operator=(RefCountedPacketBufPtr const& other) noexcept
{
    if (other._ptr)
        other._ptr->AddRef();

    RefCountedPacketBuf const* old = _ptr;
    _ptr = other._ptr;
    if (old)
        old->Release();

    return *this;
}

inline RefCountedPacketBufPtr& RefCountedPacketBufPtr::operator=(RefCountedPacketBufPtr&& other) noexcept
{
    if (this != &other)
    {
        RefCountedPacketBuf const* old = _ptr;
        _ptr = other._ptr;
        other._ptr = nullptr;
        if (old)
            old->Release();
    }

    return *this;
}

inline RefCountedPacketBufPtr& RefCountedPacketBufPtr::operator=(std::nullptr_t) noexcept
{
    Reset();
    return *this;
}

inline void RefCountedPacketBufPtr::Reset() noexcept
{
    RefCountedPacketBuf const* old = _ptr;
    _ptr = nullptr;
    if (old)
        old->Release();
}

#endif // ACORE_REFCOUNTEDPACKETBUF_H
