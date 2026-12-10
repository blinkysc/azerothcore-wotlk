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

#ifndef ACORE_UNIT_UTILS_H
#define ACORE_UNIT_UTILS_H

#include "ByteBuffer.h"
#include "Errors.h"
#include "Position.h"
#include "UpdateFieldFlags.h"
#include <array>
#include <cstddef>
#include <unordered_map>
#include <vector>

class Unit;

class MMapTargetData
{
public:
    MMapTargetData() = default;
    MMapTargetData(uint32 endTime, Position const* o, Position const* t)
    {
        _endTime = endTime;
        _posOwner.Relocate(o);
        _posTarget.Relocate(t);
    }
    MMapTargetData(MMapTargetData const& c)
    {
        _endTime = c._endTime;
        _posOwner.Relocate(c._posOwner);
        _posTarget.Relocate(c._posTarget);
    }
    MMapTargetData(MMapTargetData&&) = default;
    MMapTargetData& operator=(MMapTargetData const&) = default;
    MMapTargetData& operator=(MMapTargetData&&) = default;
    [[nodiscard]] bool PosChanged(Position const& o, Position const& t) const
    {
        return _posOwner.GetExactDistSq(&o) > 0.5f * 0.5f || _posTarget.GetExactDistSq(&t) > 0.5f * 0.5f;
    }
    uint32 _endTime;
    Position _posOwner;
    Position _posTarget;
};

class SafeUnitPointer
{
public:
    explicit SafeUnitPointer(Unit* defVal) : ptr(defVal), defaultValue(defVal) {}
    SafeUnitPointer(SafeUnitPointer const& /*p*/) { ABORT(); }
    void Initialize(Unit* defVal) { defaultValue = defVal; ptr = defVal; }
    ~SafeUnitPointer();
    void SetPointedTo(Unit* u);
    void UnitDeleted();
    Unit* operator->() const { return ptr; }
    void operator=(Unit* u) { SetPointedTo(u); }
    operator Unit* () const { return ptr; }
private:
    Unit* ptr;
    Unit* defaultValue;
};

// BuildValuesCachePosPointers is marks of the position of some data inside of BuildValue cache.
struct BuildValuesCachePosPointers
{
    BuildValuesCachePosPointers() :
        UnitNPCFlagsPos(-1), UnitFieldAuraStatePos(-1), UnitFieldFlagsPos(-1), UnitFieldDisplayPos(-1),
        UnitDynamicFlagsPos(-1), UnitFieldBytes2Pos(-1), UnitFieldFactionTemplatePos(-1) {}

    void ApplyOffset(uint32 offset)
    {
        if (UnitNPCFlagsPos >= 0)
            UnitNPCFlagsPos += offset;

        if (UnitFieldAuraStatePos >= 0)
            UnitFieldAuraStatePos += offset;

        if (UnitFieldFlagsPos >= 0)
            UnitFieldFlagsPos += offset;

        if (UnitFieldDisplayPos >= 0)
            UnitFieldDisplayPos += offset;

        if (UnitDynamicFlagsPos >= 0)
            UnitDynamicFlagsPos += offset;

        if (UnitFieldBytes2Pos >= 0)
            UnitFieldBytes2Pos += offset;

        if (UnitFieldFactionTemplatePos >= 0)
            UnitFieldFactionTemplatePos += offset;

        for (auto it = other.begin(); it != other.end(); ++it)
            it->second += offset;
    }

    void Reset()
    {
        UnitNPCFlagsPos = -1;
        UnitFieldAuraStatePos = -1;
        UnitFieldFlagsPos = -1;
        UnitFieldDisplayPos = -1;
        UnitDynamicFlagsPos = -1;
        UnitFieldBytes2Pos = -1;
        UnitFieldFactionTemplatePos = -1;
        other.clear();
    }

    int32 UnitNPCFlagsPos;
    int32 UnitFieldAuraStatePos;
    int32 UnitFieldFlagsPos;
    int32 UnitFieldDisplayPos;
    int32 UnitDynamicFlagsPos;
    int32 UnitFieldBytes2Pos;
    int32 UnitFieldFactionTemplatePos;

    std::unordered_map<uint16 /*index*/, uint32 /*pos*/> other;
};

// BuildValuesCachedBuffer cache for calculated BuildValue.
struct BuildValuesCachedBuffer
{
    BuildValuesCachedBuffer(uint32 bufferSize) :
        buffer(bufferSize), posPointers() {}

    ByteBuffer buffer;

    BuildValuesCachePosPointers posPointers;
};

enum class UpdateObserverClass : uint8
{
    Public      = 0,
    Party       = 1,
    Owner       = 2,
    SpecialInfo = 3,
    Private     = 4,
    Count       = 5
};

inline UpdateObserverClass ClassifyUpdateObserver(uint32 visibleFlag)
{
    if (visibleFlag & UF_FLAG_PRIVATE)
        return UpdateObserverClass::Private;

    if (visibleFlag & UF_FLAG_SPECIAL_INFO)
        return UpdateObserverClass::SpecialInfo;

    if (visibleFlag & UF_FLAG_OWNER)
        return UpdateObserverClass::Owner;

    if (visibleFlag & UF_FLAG_PARTY_MEMBER)
        return UpdateObserverClass::Party;

    return UpdateObserverClass::Public;
}

struct BroadcastValuesSlot
{
    uint32 VisibleFlag{0};
    uint16 FieldNotifyFlags{0};
    uint8 UpdateType{0};
    uint8 HeaderSize{0};
    bool Valid{false};
    bool HasPatchableFields{false};
    bool HasPerCasterAuraState{false};
    bool HasHooks{false};

    uint64 ValuesVersion{0};
    uint64 ArenaId{0};
    uint64 ArenaGeneration{0};
    uint8 const* ArenaData{nullptr};
    std::size_t Size{0};
    std::vector<uint8> InlineBuffer;

    BuildValuesCachePosPointers PosPointers;

    [[nodiscard]] uint8 const* GetData() const
    {
        return ArenaData ? ArenaData : InlineBuffer.data();
    }
};

class BroadcastValuesCache
{
public:
    static constexpr std::size_t SlotCount = static_cast<std::size_t>(UpdateObserverClass::Count);

    [[nodiscard]] BroadcastValuesSlot* Find(uint32 visibleFlag, uint8 updateType, uint16 fieldNotifyFlags,
        bool hasPerCasterAuraState, bool hasHooks, uint64 valuesVersion, uint64 arenaId, uint64 arenaGeneration)
    {
        BroadcastValuesSlot& slot = _slots[static_cast<std::size_t>(ClassifyUpdateObserver(visibleFlag))];
        if (!slot.Valid)
            return nullptr;

        if (slot.VisibleFlag != visibleFlag || slot.UpdateType != updateType ||
            slot.FieldNotifyFlags != fieldNotifyFlags || slot.HasPerCasterAuraState != hasPerCasterAuraState ||
            slot.HasHooks != hasHooks || slot.ValuesVersion != valuesVersion)
            return nullptr;

        if (slot.ArenaData)
        {
            if (arenaId == 0 || slot.ArenaId != arenaId || slot.ArenaGeneration != arenaGeneration)
                return nullptr;
        }

        return &slot;
    }

    [[nodiscard]] BroadcastValuesSlot& GetSlot(uint32 visibleFlag)
    {
        return _slots[static_cast<std::size_t>(ClassifyUpdateObserver(visibleFlag))];
    }

    void Invalidate()
    {
        for (BroadcastValuesSlot& slot : _slots)
        {
            slot.Valid = false;
            slot.ArenaId = 0;
            slot.ArenaGeneration = 0;
            slot.ArenaData = nullptr;
            slot.Size = 0;
        }
    }

private:
    std::array<BroadcastValuesSlot, SlotCount> _slots{};
};

#endif // ACORE_UNIT_UTILS_H
