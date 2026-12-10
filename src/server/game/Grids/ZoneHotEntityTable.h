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

#ifndef ACORE_ZONE_HOT_ENTITY_TABLE_H
#define ACORE_ZONE_HOT_ENTITY_TABLE_H

#include "Define.h"
#include "Errors.h"
#include <cstddef>
#include <limits>
#include <vector>

class WorldObject;

// Per-entity visibility fast-path flags packed into uint16 for SoA pre-filtering.
// A target with (HotFlags & ~HOT_IN_WINTERGRASP) == 0 has no special visibility edge cases.
// HOT_IS_ALWAYS_VISIBLE must be set whenever IsAlwaysVisibleFor or IsAlwaysDetectableFor
// may return true for any seer, including owned/charmed units (pets, guardians, minions)
// and owned GameObjects (traps, totems, summoned GOs).
enum HotEntityFlags : uint16
{
    HOT_FLAG_NONE            = 0x0000,
    HOT_HAS_STEALTH          = 1u << 0,
    HOT_HAS_INVIS            = 1u << 1,
    HOT_HAS_GM_VIS           = 1u << 2,
    HOT_GHOST_ONLY           = 1u << 3,
    HOT_HAS_VIS_CONDITIONS   = 1u << 4,
    HOT_HAS_CUSTOM_CANBESEEN = 1u << 5,
    HOT_SUMMONER_ONLY        = 1u << 6,
    HOT_HAS_VEHICLE_BASE     = 1u << 7,
    HOT_IS_ARENA_PET         = 1u << 8,
    HOT_IS_SPECTATOR         = 1u << 9,
    HOT_IS_DESPAWNED         = 1u << 10,
    HOT_IS_ALWAYS_VISIBLE    = 1u << 11,
    HOT_IS_NEVER_VISIBLE     = 1u << 12,
    HOT_IN_WINTERGRASP       = 1u << 13,
    HOT_VIS_OVERRIDDEN       = 1u << 14,
    HOT_INFINITE_VIS         = 1u << 15
};

// Bit flags stored in the VisFlags column of ZoneHotEntityTable.
enum HotVisFlags : uint32
{
    VIS_FLAG_NONE            = 0x00000000u,
    VIS_FLAG_IS_VEHICLE_BASE = 1u << 0
};

struct ZoneHotEntityInit
{
    float PosX = 0.0f;
    float PosY = 0.0f;
    float PosZ = 0.0f;
    float Orientation = 0.0f;
    float ObjectSize = 0.0f;
    uint32 CellId = 0;
    uint32 ZoneId = 0;
    uint32 PhaseMask = 1;
    uint32 VisFlags = VIS_FLAG_NONE;
    uint32 StealthInvisBits = 0;
    uint32 ServerVisMask = 1; // GHOST_VISIBILITY_ALIVE by default
    int32 VehicleBaseSlot = -1;
    uint64 RawGuid = 0;
    uint16 OwnerNodeId = 0;
    uint32 DirtyTickStamp = 0;
    uint32 NextMoveSendMs = 0;
    uint8 TypeId = 0;
    uint16 HotFlags = HOT_FLAG_NONE;
    WorldObject* ColdPtr = nullptr;
};

struct HotEntitySwapResult
{
    WorldObject* MovedObject = nullptr;
    uint32 OldSlot = std::numeric_limits<uint32>::max();
    uint32 NewSlot = std::numeric_limits<uint32>::max();
    bool WasSwapped = false;
};

// Snapshot of a Player observer for SoA visibility pre-filtering.
// IsNormalObserver must be true ONLY when the observer satisfies ALL of:
// - IsInWorld() and alive (not ghost) with alive ghost detection (GHOST_VISIBILITY_ALIVE)
// - Non-GM (SERVERSIDE_VISIBILITY_GM == 0) and non-spectator
// - !GetCharmerOrOwner() and m_mover == this
// - !GetCinematicMgr().IsOnCinematic() and no farsight override (!GetFarSightDistance())
// - No active invisibility aura (m_invisibility.GetFlags() == 0) and no special CanAlwaysSee state
struct HotObserverContext
{
    float SightX = 0.0f;
    float SightY = 0.0f;
    float SightZ = 0.0f;
    float SightRange = 0.0f;
    float WintergraspSightRange = 175.0f;
    uint32 PhaseMask = 1;
    uint32 ServerVisDetectMask = 1; // GHOST_VISIBILITY_ALIVE by default
    uint64 ObserverRawGuid = 0;
    bool IsCombinedPhase = true;
    bool IsNormalObserver = true;
    bool ObserverInWintergrasp = false;
};

// Contiguous Structure-of-Arrays (SoA) hot table for active map entities.
// High-frequency spatial queries and visibility pre-filters scan these parallel arrays
// without dereferencing cold WorldObject instances except on confirmed hits or slow paths.
class ZoneHotEntityTable
{
public:
    static constexpr uint32 INVALID_SLOT = std::numeric_limits<uint32>::max();
    static constexpr int32 NO_VEHICLE_BASE = -1;

    ZoneHotEntityTable() = default;

    [[nodiscard]] uint32 AddEntity(ZoneHotEntityInit const& init);

    // O(1) swap-and-pop removal (plus a targeted vehicle-base reference pass only when
    // the removed or swapped entity is a vehicle base with active passengers).
    // When WasSwapped is true, the caller must update MovedObject's stored spatial slot
    // to NewSlot and call SpatialHashGrid::UpdateSlotIndex.
    [[nodiscard]] HotEntitySwapResult RemoveEntity(uint32 slot);

    void Reserve(std::size_t capacity);
    void Clear() noexcept;

    [[nodiscard]] std::size_t Size() const noexcept { return _coldPtr.size(); }
    [[nodiscard]] bool Empty() const noexcept { return _coldPtr.empty(); }

    // Per-slot hot mutators
    void UpdatePosition(uint32 slot, float x, float y, float z, float orientation) noexcept;
    void SetObjectSize(uint32 slot, float objectSize) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _objectSize[slot] = objectSize;
    }
    void SetCellId(uint32 slot, uint32 cellId) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _cellId[slot] = cellId;
    }
    void SetZoneId(uint32 slot, uint32 zoneId) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _zoneId[slot] = zoneId;
    }
    void SetPhaseMask(uint32 slot, uint32 phaseMask) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _phaseMask[slot] = phaseMask;
    }
    void SetVisFlags(uint32 slot, uint32 visFlags) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _visFlags[slot] = visFlags;
    }
    void SetStealthInvisBits(uint32 slot, uint32 bits) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _stealthInvisBits[slot] = bits;
    }
    void SetServerVisMask(uint32 slot, uint32 mask) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _serverVisMask[slot] = mask;
    }
    void SetVehicleBaseSlot(uint32 slot, int32 baseSlot) noexcept;
    void SetOwnerNodeId(uint32 slot, uint16 ownerNodeId) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _ownerNodeId[slot] = ownerNodeId;
    }
    void SetDirtyTickStamp(uint32 slot, uint32 tickStamp) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _dirtyTickStamp[slot] = tickStamp;
    }
    void SetNextMoveSendMs(uint32 slot, uint32 nextSendMs) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _nextMoveSendMs[slot] = nextSendMs;
    }
    void SetHotFlags(uint32 slot, uint16 flags) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _hotFlags[slot] = flags;
    }
    void AddHotFlag(uint32 slot, uint16 flag) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _hotFlags[slot] |= flag;
    }
    void RemoveHotFlag(uint32 slot, uint16 flag) noexcept
    {
        ASSERT(slot < _coldPtr.size());
        _hotFlags[slot] &= static_cast<uint16>(~flag);
    }

    // Fast SoA visibility pre-filters for Player observers.
    // CanQuickReject returns true ONLY when observer->CanSeeOrDetect(target, false, true) is guaranteed false.
    // CanQuickAccept returns true ONLY when observer->CanSeeOrDetect(target, false, true) is guaranteed true.
    // Both predicates are mutually exclusive for every valid slot and observer context.
    [[nodiscard]] bool CanQuickReject(uint32 slot, HotObserverContext const& observer) const noexcept;
    [[nodiscard]] bool CanQuickAccept(uint32 slot, HotObserverContext const& observer) const noexcept;

    // Contiguous SoA column read accessors for vectorized/tight scans
    [[nodiscard]] std::vector<float> const& PosX() const noexcept { return _posX; }
    [[nodiscard]] std::vector<float> const& PosY() const noexcept { return _posY; }
    [[nodiscard]] std::vector<float> const& PosZ() const noexcept { return _posZ; }
    [[nodiscard]] std::vector<float> const& Orientation() const noexcept { return _orientation; }
    [[nodiscard]] std::vector<float> const& ObjectSize() const noexcept { return _objectSize; }
    [[nodiscard]] std::vector<uint32> const& CellId() const noexcept { return _cellId; }
    [[nodiscard]] std::vector<uint32> const& ZoneId() const noexcept { return _zoneId; }
    [[nodiscard]] std::vector<uint32> const& PhaseMask() const noexcept { return _phaseMask; }
    [[nodiscard]] std::vector<uint32> const& VisFlags() const noexcept { return _visFlags; }
    [[nodiscard]] std::vector<uint32> const& StealthInvisBits() const noexcept { return _stealthInvisBits; }
    [[nodiscard]] std::vector<uint32> const& ServerVisMask() const noexcept { return _serverVisMask; }
    [[nodiscard]] std::vector<int32> const& VehicleBaseSlot() const noexcept { return _vehicleBaseSlot; }
    [[nodiscard]] std::vector<uint64> const& RawGuid() const noexcept { return _rawGuid; }
    [[nodiscard]] std::vector<uint16> const& OwnerNodeId() const noexcept { return _ownerNodeId; }
    [[nodiscard]] std::vector<uint32> const& DirtyTickStamp() const noexcept { return _dirtyTickStamp; }
    [[nodiscard]] std::vector<uint32> const& NextMoveSendMs() const noexcept { return _nextMoveSendMs; }
    [[nodiscard]] std::vector<uint8> const& TypeId() const noexcept { return _typeId; }
    [[nodiscard]] std::vector<uint16> const& HotFlags() const noexcept { return _hotFlags; }
    [[nodiscard]] std::vector<WorldObject*> const& ColdPtr() const noexcept { return _coldPtr; }

private:
    std::vector<float> _posX;
    std::vector<float> _posY;
    std::vector<float> _posZ;
    std::vector<float> _orientation;
    std::vector<float> _objectSize;
    std::vector<uint32> _cellId;
    std::vector<uint32> _zoneId;
    std::vector<uint32> _phaseMask;
    std::vector<uint32> _visFlags;
    std::vector<uint32> _stealthInvisBits;
    std::vector<uint32> _serverVisMask;
    std::vector<int32> _vehicleBaseSlot;
    std::vector<uint64> _rawGuid;
    std::vector<uint16> _ownerNodeId;
    std::vector<uint32> _dirtyTickStamp;
    std::vector<uint32> _nextMoveSendMs;
    std::vector<uint8> _typeId;
    std::vector<uint16> _hotFlags;
    std::vector<WorldObject*> _coldPtr;
    std::vector<uint16> _vehicleBasePassengerCount;
    uint32 _vehiclePassengerCount = 0;
};

#endif // ACORE_ZONE_HOT_ENTITY_TABLE_H
