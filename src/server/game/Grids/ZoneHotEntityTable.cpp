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

#include "ZoneHotEntityTable.h"
#include "ObjectGuid.h"
#include <algorithm>

uint32 ZoneHotEntityTable::AddEntity(ZoneHotEntityInit const& init)
{
    constexpr std::size_t maxSlots = static_cast<std::size_t>(std::numeric_limits<int32>::max());
    ASSERT(_coldPtr.size() < maxSlots);

    // Pre-reserve all 20 columns atomically so subsequent push_backs cannot throw mid-update.
    if (_coldPtr.size() == _coldPtr.capacity())
    {
        std::size_t const nextCap = _coldPtr.capacity() == 0
            ? 64u
            : std::min(maxSlots, _coldPtr.capacity() * 2);
        Reserve(std::max(_coldPtr.size() + 1, nextCap));
    }

    uint32 const slot = static_cast<uint32>(_coldPtr.size());

    _posX.push_back(init.PosX);
    _posY.push_back(init.PosY);
    _posZ.push_back(init.PosZ);
    _orientation.push_back(init.Orientation);
    _objectSize.push_back(init.ObjectSize);
    _cellId.push_back(init.CellId);
    _zoneId.push_back(init.ZoneId);
    _phaseMask.push_back(init.PhaseMask);
    _visFlags.push_back(init.VisFlags);
    _stealthInvisBits.push_back(init.StealthInvisBits);
    _serverVisMask.push_back(init.ServerVisMask);
    _vehicleBaseSlot.push_back(init.VehicleBaseSlot);
    _rawGuid.push_back(init.RawGuid);
    _ownerNodeId.push_back(init.OwnerNodeId);
    _dirtyTickStamp.push_back(init.DirtyTickStamp);
    _nextMoveSendMs.push_back(init.NextMoveSendMs);
    _typeId.push_back(init.TypeId);
    _hotFlags.push_back(init.HotFlags);
    _coldPtr.push_back(init.ColdPtr);
    _vehicleBasePassengerCount.push_back(0);

    if (init.VehicleBaseSlot != NO_VEHICLE_BASE)
    {
        ++_vehiclePassengerCount;
        if (init.VehicleBaseSlot >= 0 && static_cast<std::size_t>(init.VehicleBaseSlot) < _visFlags.size())
        {
            std::size_t const baseIdx = static_cast<std::size_t>(init.VehicleBaseSlot);
            ++_vehicleBasePassengerCount[baseIdx];
            _visFlags[baseIdx] |= VIS_FLAG_IS_VEHICLE_BASE;
        }
    }

    return slot;
}

HotEntitySwapResult ZoneHotEntityTable::RemoveEntity(uint32 slot)
{
    HotEntitySwapResult result;
    if (slot >= _coldPtr.size())
        return result;

    uint32 const lastSlot = static_cast<uint32>(_coldPtr.size() - 1);

    int32 const removedOldBase = _vehicleBaseSlot[slot];
    if (removedOldBase != NO_VEHICLE_BASE)
    {
        ASSERT(_vehiclePassengerCount > 0);
        --_vehiclePassengerCount;
        if (removedOldBase >= 0 && static_cast<std::size_t>(removedOldBase) < _vehicleBasePassengerCount.size())
        {
            std::size_t const oldIdx = static_cast<std::size_t>(removedOldBase);
            if (_vehicleBasePassengerCount[oldIdx] > 0)
                --_vehicleBasePassengerCount[oldIdx];

            if (_vehicleBasePassengerCount[oldIdx] == 0)
                _visFlags[oldIdx] &= ~VIS_FLAG_IS_VEHICLE_BASE;
        }
    }

    uint32 const removedVisFlags = _visFlags[slot];
    uint32 const movedVisFlags = (slot != lastSlot) ? _visFlags[lastSlot] : VIS_FLAG_NONE;

    if (slot != lastSlot)
    {
        _posX[slot] = _posX[lastSlot];
        _posY[slot] = _posY[lastSlot];
        _posZ[slot] = _posZ[lastSlot];
        _orientation[slot] = _orientation[lastSlot];
        _objectSize[slot] = _objectSize[lastSlot];
        _cellId[slot] = _cellId[lastSlot];
        _zoneId[slot] = _zoneId[lastSlot];
        _phaseMask[slot] = _phaseMask[lastSlot];
        _visFlags[slot] = _visFlags[lastSlot];
        _stealthInvisBits[slot] = _stealthInvisBits[lastSlot];
        _serverVisMask[slot] = _serverVisMask[lastSlot];
        _vehicleBaseSlot[slot] = _vehicleBaseSlot[lastSlot];
        _rawGuid[slot] = _rawGuid[lastSlot];
        _ownerNodeId[slot] = _ownerNodeId[lastSlot];
        _dirtyTickStamp[slot] = _dirtyTickStamp[lastSlot];
        _nextMoveSendMs[slot] = _nextMoveSendMs[lastSlot];
        _typeId[slot] = _typeId[lastSlot];
        _hotFlags[slot] = _hotFlags[lastSlot];
        _coldPtr[slot] = _coldPtr[lastSlot];
        _vehicleBasePassengerCount[slot] = _vehicleBasePassengerCount[lastSlot];

        result.MovedObject = _coldPtr[slot];
        result.OldSlot = lastSlot;
        result.NewSlot = slot;
        result.WasSwapped = true;
    }

    _posX.pop_back();
    _posY.pop_back();
    _posZ.pop_back();
    _orientation.pop_back();
    _objectSize.pop_back();
    _cellId.pop_back();
    _zoneId.pop_back();
    _phaseMask.pop_back();
    _visFlags.pop_back();
    _stealthInvisBits.pop_back();
    _serverVisMask.pop_back();
    _vehicleBaseSlot.pop_back();
    _rawGuid.pop_back();
    _ownerNodeId.pop_back();
    _dirtyTickStamp.pop_back();
    _nextMoveSendMs.pop_back();
    _typeId.pop_back();
    _hotFlags.pop_back();
    _coldPtr.pop_back();
    _vehicleBasePassengerCount.pop_back();

    bool const needVehicleFixup = _vehiclePassengerCount > 0 &&
                                  (((removedVisFlags & VIS_FLAG_IS_VEHICLE_BASE) != 0) ||
                                   ((movedVisFlags & VIS_FLAG_IS_VEHICLE_BASE) != 0));
    if (needVehicleFixup)
    {
        int32 const removedIdx = static_cast<int32>(slot);
        int32 const movedOldIdx = static_cast<int32>(lastSlot);

        for (int32& baseSlot : _vehicleBaseSlot)
        {
            if (baseSlot == removedIdx)
            {
                baseSlot = NO_VEHICLE_BASE;
                ASSERT(_vehiclePassengerCount > 0);
                --_vehiclePassengerCount;
            }
            else if (result.WasSwapped && baseSlot == movedOldIdx)
            {
                baseSlot = removedIdx;
            }
        }
    }

    return result;
}

void ZoneHotEntityTable::Reserve(std::size_t capacity)
{
    _posX.reserve(capacity);
    _posY.reserve(capacity);
    _posZ.reserve(capacity);
    _orientation.reserve(capacity);
    _objectSize.reserve(capacity);
    _cellId.reserve(capacity);
    _zoneId.reserve(capacity);
    _phaseMask.reserve(capacity);
    _visFlags.reserve(capacity);
    _stealthInvisBits.reserve(capacity);
    _serverVisMask.reserve(capacity);
    _vehicleBaseSlot.reserve(capacity);
    _rawGuid.reserve(capacity);
    _ownerNodeId.reserve(capacity);
    _dirtyTickStamp.reserve(capacity);
    _nextMoveSendMs.reserve(capacity);
    _typeId.reserve(capacity);
    _hotFlags.reserve(capacity);
    _coldPtr.reserve(capacity);
    _vehicleBasePassengerCount.reserve(capacity);
}

void ZoneHotEntityTable::Clear() noexcept
{
    _posX.clear();
    _posY.clear();
    _posZ.clear();
    _orientation.clear();
    _objectSize.clear();
    _cellId.clear();
    _zoneId.clear();
    _phaseMask.clear();
    _visFlags.clear();
    _stealthInvisBits.clear();
    _serverVisMask.clear();
    _vehicleBaseSlot.clear();
    _rawGuid.clear();
    _ownerNodeId.clear();
    _dirtyTickStamp.clear();
    _nextMoveSendMs.clear();
    _typeId.clear();
    _hotFlags.clear();
    _coldPtr.clear();
    _vehicleBasePassengerCount.clear();
    _vehiclePassengerCount = 0;
}

void ZoneHotEntityTable::UpdatePosition(uint32 slot, float x, float y, float z, float orientation) noexcept
{
    ASSERT(slot < _coldPtr.size());
    _posX[slot] = x;
    _posY[slot] = y;
    _posZ[slot] = z;
    _orientation[slot] = orientation;
}

void ZoneHotEntityTable::SetVehicleBaseSlot(uint32 slot, int32 baseSlot) noexcept
{
    ASSERT(slot < _coldPtr.size());

    int32 const oldBase = _vehicleBaseSlot[slot];
    if (oldBase == baseSlot)
        return;

    if (oldBase != NO_VEHICLE_BASE)
    {
        ASSERT(_vehiclePassengerCount > 0);
        --_vehiclePassengerCount;
        if (oldBase >= 0 && static_cast<std::size_t>(oldBase) < _vehicleBasePassengerCount.size())
        {
            std::size_t const oldIdx = static_cast<std::size_t>(oldBase);
            if (_vehicleBasePassengerCount[oldIdx] > 0)
                --_vehicleBasePassengerCount[oldIdx];

            if (_vehicleBasePassengerCount[oldIdx] == 0)
                _visFlags[oldIdx] &= ~VIS_FLAG_IS_VEHICLE_BASE;
        }
    }

    _vehicleBaseSlot[slot] = baseSlot;
    if (baseSlot != NO_VEHICLE_BASE)
    {
        ++_vehiclePassengerCount;
        if (baseSlot >= 0 && static_cast<std::size_t>(baseSlot) < _visFlags.size())
        {
            std::size_t const newIdx = static_cast<std::size_t>(baseSlot);
            ++_vehicleBasePassengerCount[newIdx];
            _visFlags[newIdx] |= VIS_FLAG_IS_VEHICLE_BASE;
        }
    }
}

bool ZoneHotEntityTable::CanQuickReject(uint32 slot, HotObserverContext const& observer) const noexcept
{
    if (slot >= _coldPtr.size())
        return true;

    if (observer.ObserverRawGuid != 0 && _rawGuid[slot] == observer.ObserverRawGuid)
        return false;

    uint16 const flags = _hotFlags[slot];

    // CanNeverSee runs before IsAlwaysVisibleFor / CanAlwaysSee
    if ((flags & HOT_IS_NEVER_VISIBLE) != 0)
        return true;

    bool const samePhase = observer.IsCombinedPhase
        ? ((observer.PhaseMask & _phaseMask[slot]) != 0)
        : (observer.PhaseMask == _phaseMask[slot]);
    if (!samePhase)
        return true;

    // Targets that may be always-visible or special observers must fall back to CanSeeOrDetect
    if ((flags & HOT_IS_ALWAYS_VISIBLE) != 0 || !observer.IsNormalObserver)
        return false;

    if ((flags & (HOT_IS_SPECTATOR | HOT_HAS_GM_VIS | HOT_IS_DESPAWNED)) != 0)
        return true;

    // Alive normal players can still see dead groupmates (players), but never ghost-only non-players
    if ((flags & HOT_GHOST_ONLY) != 0 && _typeId[slot] != TYPEID_PLAYER)
        return true;

    // GameObjects use an oriented bounding box in IsWithinSightRange, so never Euclidean-reject them
    if (_typeId[slot] != TYPEID_GAMEOBJECT && (flags & (HOT_VIS_OVERRIDDEN | HOT_INFINITE_VIS)) == 0)
    {
        float const sightRange = (observer.ObserverInWintergrasp && (flags & HOT_IN_WINTERGRASP) != 0)
            ? observer.WintergraspSightRange
            : observer.SightRange;
        float const maxDist = sightRange + _objectSize[slot];
        if (maxDist <= 0.0f)
            return true;

        float const dx = _posX[slot] - observer.SightX;
        float const dy = _posY[slot] - observer.SightY;
        if (dx * dx + dy * dy >= maxDist * maxDist)
            return true;
    }

    return false;
}

bool ZoneHotEntityTable::CanQuickAccept(uint32 slot, HotObserverContext const& observer) const noexcept
{
    if (slot >= _coldPtr.size())
        return false;

    if (observer.ObserverRawGuid != 0 && _rawGuid[slot] == observer.ObserverRawGuid)
        return true;

    if (!observer.IsNormalObserver)
        return false;

    uint16 const flags = _hotFlags[slot];
    constexpr uint16 quickAcceptBlockMask = static_cast<uint16>(~HOT_IN_WINTERGRASP);
    if ((flags & quickAcceptBlockMask) != 0 ||
        _stealthInvisBits[slot] != 0 ||
        _vehicleBaseSlot[slot] != NO_VEHICLE_BASE)
        return false;

    // GameObjects use oriented bounding boxes in IsWithinSightRange; fall back to exact check
    if (_typeId[slot] == TYPEID_GAMEOBJECT)
        return false;

    if ((_serverVisMask[slot] & observer.ServerVisDetectMask) == 0)
        return false;

    bool const samePhase = observer.IsCombinedPhase
        ? ((observer.PhaseMask & _phaseMask[slot]) != 0)
        : (observer.PhaseMask == _phaseMask[slot]);
    if (!samePhase)
        return false;

    float const sightRange = (observer.ObserverInWintergrasp && (flags & HOT_IN_WINTERGRASP) != 0)
        ? observer.WintergraspSightRange
        : observer.SightRange;
    float const maxDist = sightRange + _objectSize[slot];
    if (maxDist <= 0.0f)
        return false;

    float const dx = _posX[slot] - observer.SightX;
    float const dy = _posY[slot] - observer.SightY;
    return dx * dx + dy * dy < maxDist * maxDist;
}
