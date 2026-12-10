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

#ifndef __UPDATEMASK_H
#define __UPDATEMASK_H

#include "ByteBuffer.h"
#include "Define.h"
#include "Errors.h"
#include <array>
#include <cstring>

class UpdateMask
{
public:
    /// Type representing how client reads update mask
    typedef uint32 ClientUpdateMaskType;

    enum UpdateMaskCount
    {
        CLIENT_UPDATE_MASK_BITS = sizeof(ClientUpdateMaskType) * 8,
    };

    static constexpr uint32 INLINE_BLOCK_COUNT = 64; // 2048 bits covers PLAYER_END with zero heap allocations

    UpdateMask() : _bits(_inlineBits.data()) { }

    UpdateMask(UpdateMask const& right) : _bits(_inlineBits.data())
    {
        SetCount(right.GetCount());
        if (_blockCount)
            std::memcpy(_bits, right._bits, sizeof(ClientUpdateMaskType) * _blockCount);
    }

    UpdateMask(UpdateMask&& right) noexcept : _fieldCount(right._fieldCount), _blockCount(right._blockCount), _bits(_inlineBits.data())
    {
        if (right._bits == right._inlineBits.data())
        {
            if (_blockCount)
                std::memcpy(_inlineBits.data(), right._inlineBits.data(), sizeof(ClientUpdateMaskType) * _blockCount);
        }
        else
        {
            _bits = right._bits;
            right._bits = right._inlineBits.data();
        }

        right._fieldCount = 0;
        right._blockCount = 0;
    }

    ~UpdateMask()
    {
        if (_bits != _inlineBits.data())
            delete[] _bits;
    }

    void SetBit(uint32 index) { _bits[index >> 5] |= (ClientUpdateMaskType(1) << (index & 31)); }
    void UnsetBit(uint32 index) { _bits[index >> 5] &= ~(ClientUpdateMaskType(1) << (index & 31)); }
    [[nodiscard]] bool GetBit(uint32 index) const { return (_bits[index >> 5] & (ClientUpdateMaskType(1) << (index & 31))) != 0; }

    void AppendToPacket(ByteBuffer* data) const
    {
#if ACORE_ENDIAN == ACORE_LITTLEENDIAN
        if (_blockCount)
            data->append(reinterpret_cast<uint8 const*>(_bits), sizeof(ClientUpdateMaskType) * _blockCount);
#else
        for (uint32 i = 0; i < _blockCount; ++i)
            *data << _bits[i];
#endif
    }

    [[nodiscard]] uint32 GetBlockCount() const { return _blockCount; }
    [[nodiscard]] uint32 GetCount() const { return _fieldCount; }
    [[nodiscard]] ClientUpdateMaskType const* GetBlocks() const { return _bits; }
    [[nodiscard]] bool IsUsingHeap() const { return _bits != _inlineBits.data(); }

    void SetCount(uint32 valuesCount)
    {
        if (_bits != _inlineBits.data())
            delete[] _bits;

        _bits = _inlineBits.data();
        _fieldCount = 0;
        _blockCount = 0;

        uint32 const newBlockCount = valuesCount ? ((valuesCount - 1) / CLIENT_UPDATE_MASK_BITS + 1) : 0;
        if (newBlockCount > INLINE_BLOCK_COUNT)
            _bits = new ClientUpdateMaskType[newBlockCount];

        _fieldCount = valuesCount;
        _blockCount = newBlockCount;

        if (_blockCount)
            std::memset(_bits, 0, sizeof(ClientUpdateMaskType) * _blockCount);
    }

    void Clear()
    {
        if (_blockCount)
            std::memset(_bits, 0, sizeof(ClientUpdateMaskType) * _blockCount);
    }

    UpdateMask& operator=(UpdateMask const& right)
    {
        if (this == &right)
            return *this;

        SetCount(right.GetCount());
        if (_blockCount)
            std::memcpy(_bits, right._bits, sizeof(ClientUpdateMaskType) * _blockCount);

        return *this;
    }

    UpdateMask& operator=(UpdateMask&& right) noexcept
    {
        if (this == &right)
            return *this;

        if (_bits != _inlineBits.data())
            delete[] _bits;

        _fieldCount = right._fieldCount;
        _blockCount = right._blockCount;

        if (right._bits == right._inlineBits.data())
        {
            _bits = _inlineBits.data();
            if (_blockCount)
                std::memcpy(_inlineBits.data(), right._inlineBits.data(), sizeof(ClientUpdateMaskType) * _blockCount);
        }
        else
        {
            _bits = right._bits;
            right._bits = right._inlineBits.data();
        }

        right._fieldCount = 0;
        right._blockCount = 0;
        return *this;
    }

    UpdateMask& operator&=(UpdateMask const& right)
    {
        ASSERT(right.GetCount() <= GetCount());
        for (uint32 i = 0; i < right._blockCount; ++i)
            _bits[i] &= right._bits[i];

        for (uint32 i = right._blockCount; i < _blockCount; ++i)
            _bits[i] = 0;

        return *this;
    }

    UpdateMask& operator|=(UpdateMask const& right)
    {
        ASSERT(right.GetCount() <= GetCount());
        for (uint32 i = 0; i < right._blockCount; ++i)
            _bits[i] |= right._bits[i];

        return *this;
    }

    UpdateMask operator|(UpdateMask const& right) const
    {
        UpdateMask ret(*this);
        ret |= right;
        return ret;
    }

private:
    uint32 _fieldCount{0};
    uint32 _blockCount{0};
    std::array<ClientUpdateMaskType, INLINE_BLOCK_COUNT> _inlineBits{};
    ClientUpdateMaskType* _bits{nullptr};
};

#endif
