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

#include "SpatialHashGrid.h"
#include "Errors.h"
#include <algorithm>
#include <utility>

namespace
{
    bool SwapPopSlot(std::vector<uint32>& slots, uint32 targetSlot) noexcept
    {
        for (std::size_t i = 0; i < slots.size(); ++i)
        {
            if (slots[i] == targetSlot)
            {
                slots[i] = slots.back();
                slots.pop_back();
                return true;
            }
        }

        return false;
    }

    bool ReplaceSlot(std::vector<uint32>& slots, uint32 oldSlot, uint32 newSlot) noexcept
    {
        for (uint32& entry : slots)
        {
            if (entry == oldSlot)
            {
                entry = newSlot;
                return true;
            }
        }

        return false;
    }
}

SpatialHashGrid::SpatialHashGrid(SpatialHashGrid const& other) :
    _cells(other._cells),
    _capacity(other._capacity),
    _entityCount(other._entityCount)
{
    if (_capacity > 0)
    {
        _index = std::make_unique<uint32[]>(_capacity);
        std::copy_n(other._index.get(), _capacity, _index.get());
    }
}

SpatialHashGrid& SpatialHashGrid::operator=(SpatialHashGrid const& other)
{
    if (this == &other)
        return *this;

    SpatialHashGrid copy(other);
    _cells.swap(copy._cells);
    _index.swap(copy._index);
    std::swap(_capacity, copy._capacity);
    std::swap(_entityCount, copy._entityCount);
    return *this;
}

SpatialHashGrid::SpatialHashGrid(SpatialHashGrid&& other) noexcept :
    _cells(std::move(other._cells)),
    _index(std::move(other._index)),
    _capacity(other._capacity),
    _entityCount(other._entityCount)
{
    other._capacity = 0;
    other._entityCount = 0;
}

SpatialHashGrid& SpatialHashGrid::operator=(SpatialHashGrid&& other) noexcept
{
    if (this == &other)
        return *this;

    _cells = std::move(other._cells);
    _index = std::move(other._index);
    _capacity = other._capacity;
    _entityCount = other._entityCount;
    other._capacity = 0;
    other._entityCount = 0;
    return *this;
}

void SpatialHashGrid::Insert(uint32 slot, float x, float y, bool isPlayer)
{
    if (!std::isfinite(x) || !std::isfinite(y))
        return;

    int32 const cellX = ToCellCoord(x);
    int32 const cellY = ToCellCoord(y);
    uint64 const key = MakeCellKey(cellX, cellY);

    SpatialHashCell& cell = FindOrCreateCell(cellX, cellY, key);
    if (isPlayer)
        cell.PlayerSlots.push_back(slot);
    else
        cell.NonPlayerSlots.push_back(slot);

    ++_entityCount;
}

bool SpatialHashGrid::Move(uint32 slot, float oldX, float oldY, float newX, float newY, bool isPlayer)
{
    if (!std::isfinite(oldX) || !std::isfinite(oldY) || !std::isfinite(newX) || !std::isfinite(newY))
        return false;

    int32 const oldCellX = ToCellCoord(oldX);
    int32 const oldCellY = ToCellCoord(oldY);
    int32 const newCellX = ToCellCoord(newX);
    int32 const newCellY = ToCellCoord(newY);

    if (oldCellX == newCellX && oldCellY == newCellY)
        return true;

    if (!RemoveFromCellByKey(slot, MakeCellKey(oldCellX, oldCellY), isPlayer))
        return false;

    uint64 const newKey = MakeCellKey(newCellX, newCellY);
    SpatialHashCell& newCell = FindOrCreateCell(newCellX, newCellY, newKey);
    if (isPlayer)
        newCell.PlayerSlots.push_back(slot);
    else
        newCell.NonPlayerSlots.push_back(slot);

    ++_entityCount;
    return true;
}

void SpatialHashGrid::Remove(uint32 slot, float x, float y, bool isPlayer)
{
    if (!std::isfinite(x) || !std::isfinite(y))
        return;

    RemoveFromCellByKey(slot, MakeCellKeyForPos(x, y), isPlayer);
}

bool SpatialHashGrid::UpdateSlotIndex(uint32 oldSlot, uint32 newSlot, float x, float y, bool isPlayer)
{
    if (!std::isfinite(x) || !std::isfinite(y))
        return false;

    if (oldSlot == newSlot)
        return true;

    std::size_t const indexSlot = FindIndexSlot(MakeCellKeyForPos(x, y));
    if (indexSlot == INVALID_INDEX)
        return false;

    SpatialHashCell& cell = _cells[_index[indexSlot] - 1];
    return isPlayer
        ? ReplaceSlot(cell.PlayerSlots, oldSlot, newSlot)
        : ReplaceSlot(cell.NonPlayerSlots, oldSlot, newSlot);
}

void SpatialHashGrid::Clear() noexcept
{
    _cells.clear();
    if (_index)
        std::fill_n(_index.get(), _capacity, uint32(0));

    _entityCount = 0;
}

void SpatialHashGrid::ReserveCells(std::size_t cellCount)
{
    if (cellCount == 0)
        return;

    ASSERT(cellCount <= MAX_CELLS);
    _cells.reserve(cellCount);
    if (cellCount > MaxLoadForCapacity(_capacity))
        Rehash(ComputeCapacityFor(cellCount));
}

std::size_t SpatialHashGrid::ComputeCapacityFor(std::size_t count) noexcept
{
    ASSERT(count <= MAX_CELLS);
    std::size_t cap = MIN_CAPACITY;
    while (count > MaxLoadForCapacity(cap))
        cap <<= 1;

    return cap;
}

SpatialHashGrid::SpatialHashCell& SpatialHashGrid::FindOrCreateCell(int32 cellX, int32 cellY, uint64 key)
{
    std::size_t const existingSlot = FindIndexSlot(key);
    if (existingSlot != INVALID_INDEX)
        return _cells[_index[existingSlot] - 1];

    std::size_t const needed = _cells.size() + 1;
    ASSERT(needed <= MAX_CELLS);
    if (_capacity == 0 || needed > MaxLoadForCapacity(_capacity))
        Rehash(ComputeCapacityFor(needed));

    std::size_t const mask = _capacity - 1;
    std::size_t slot = HashCellKey(key) & mask;
    while (_index[slot] != 0)
        slot = (slot + 1) & mask;

    std::size_t const denseIdx = _cells.size();
    SpatialHashCell& cell = _cells.emplace_back();
    cell.Key = key;
    cell.CellX = cellX;
    cell.CellY = cellY;
    _index[slot] = static_cast<uint32>(denseIdx + 1);
    return cell;
}

bool SpatialHashGrid::RemoveFromCellByKey(uint32 slot, uint64 key, bool isPlayer)
{
    std::size_t const indexSlot = FindIndexSlot(key);
    if (indexSlot == INVALID_INDEX)
        return false;

    SpatialHashCell& cell = _cells[_index[indexSlot] - 1];
    bool const removed = isPlayer
        ? SwapPopSlot(cell.PlayerSlots, slot)
        : SwapPopSlot(cell.NonPlayerSlots, slot);
    if (!removed)
        return false;

    ASSERT(_entityCount > 0);
    --_entityCount;

    if (cell.Empty())
        EraseCellAtIndexSlot(indexSlot);

    return true;
}

void SpatialHashGrid::EraseCellAtIndexSlot(std::size_t indexSlot)
{
    std::size_t const denseIdx = static_cast<std::size_t>(_index[indexSlot] - 1);
    EraseIndexSlot(indexSlot);

    std::size_t const lastIdx = _cells.size() - 1;
    if (denseIdx != lastIdx)
    {
        uint64 const movedKey = _cells[lastIdx].Key;
        std::size_t const movedSlot = FindIndexSlot(movedKey);
        ASSERT(movedSlot != INVALID_INDEX);
        _cells[denseIdx] = std::move(_cells[lastIdx]);
        _index[movedSlot] = static_cast<uint32>(denseIdx + 1);
    }

    _cells.pop_back();
}

void SpatialHashGrid::EraseIndexSlot(std::size_t hole) noexcept
{
    std::size_t const mask = _capacity - 1;
    std::size_t curr = (hole + 1) & mask;

    while (_index[curr] != 0)
    {
        uint32 const cellIdx = _index[curr] - 1;
        std::size_t const home = HashCellKey(_cells[cellIdx].Key) & mask;

        if (((hole - home) & mask) < ((curr - home) & mask))
        {
            _index[hole] = _index[curr];
            hole = curr;
        }

        curr = (curr + 1) & mask;
    }

    _index[hole] = 0;
}

void SpatialHashGrid::Rehash(std::size_t newCapacity)
{
    ASSERT(newCapacity >= MIN_CAPACITY && newCapacity <= MAX_CAPACITY && (newCapacity & (newCapacity - 1)) == 0);
    std::unique_ptr<uint32[]> newIndex = std::make_unique<uint32[]>(newCapacity);
    std::size_t const mask = newCapacity - 1;

    for (std::size_t i = 0; i < _cells.size(); ++i)
    {
        std::size_t slot = HashCellKey(_cells[i].Key) & mask;
        while (newIndex[slot] != 0)
            slot = (slot + 1) & mask;

        newIndex[slot] = static_cast<uint32>(i + 1);
    }

    _index = std::move(newIndex);
    _capacity = newCapacity;
}
