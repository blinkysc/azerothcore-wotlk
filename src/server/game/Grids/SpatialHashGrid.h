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

#ifndef ACORE_SPATIAL_HASH_GRID_H
#define ACORE_SPATIAL_HASH_GRID_H

#include "Define.h"
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

// Flat uniform 32-yard spatial hash grid storing ZoneHotEntityTable slot indices.
//
// Each occupied cell separates PlayerSlots from NonPlayerSlots so player-only
// broadcasts and visibility scans skip creatures/gameobjects entirely.
// Cells are stored contiguously and indexed via a power-of-2 open-addressed table
// with tombstone-free backward-shift deletion.
class SpatialHashGrid
{
public:
    static constexpr float CELL_SIZE = 32.0f;
    static constexpr float INV_CELL_SIZE = 1.0f / CELL_SIZE;

    SpatialHashGrid() noexcept = default;
    SpatialHashGrid(SpatialHashGrid const& other);
    SpatialHashGrid& operator=(SpatialHashGrid const& other);
    SpatialHashGrid(SpatialHashGrid&& other) noexcept;
    SpatialHashGrid& operator=(SpatialHashGrid&& other) noexcept;
    ~SpatialHashGrid() = default;

    [[nodiscard]] static int32 ToCellCoord(float coord) noexcept
    {
        if (!std::isfinite(coord))
            return 0;

        double const scaled = std::floor(static_cast<double>(coord) * static_cast<double>(INV_CELL_SIZE));
        constexpr double minCell = static_cast<double>(std::numeric_limits<int32>::min() + 1);
        constexpr double maxCell = static_cast<double>(std::numeric_limits<int32>::max() - 1);
        if (scaled <= minCell)
            return std::numeric_limits<int32>::min() + 1;

        if (scaled >= maxCell)
            return std::numeric_limits<int32>::max() - 1;

        return static_cast<int32>(scaled);
    }

    [[nodiscard]] static constexpr uint64 MakeCellKey(int32 cellX, int32 cellY) noexcept
    {
        return (static_cast<uint64>(static_cast<uint32>(cellX)) << 32) |
               static_cast<uint64>(static_cast<uint32>(cellY));
    }

    [[nodiscard]] static uint64 MakeCellKeyForPos(float x, float y) noexcept
    {
        return MakeCellKey(ToCellCoord(x), ToCellCoord(y));
    }

    void Insert(uint32 slot, float x, float y, bool isPlayer);

    // Moves an entity slot between cells; O(1) no-op returning true when cell is unchanged.
    // Returns false without mutating the grid if coordinates are non-finite or slot was not found.
    bool Move(uint32 slot, float oldX, float oldY, float newX, float newY, bool isPlayer);

    void Remove(uint32 slot, float x, float y, bool isPlayer);

    // Rebinds oldSlot -> newSlot after a ZoneHotEntityTable::RemoveEntity swap-and-pop.
    bool UpdateSlotIndex(uint32 oldSlot, uint32 newSlot, float x, float y, bool isPlayer);

    void Clear() noexcept;
    void ReserveCells(std::size_t cellCount);

    [[nodiscard]] std::size_t GetCellCount() const noexcept { return _cells.size(); }
    [[nodiscard]] std::size_t GetEntityCount() const noexcept { return _entityCount; }
    [[nodiscard]] bool Empty() const noexcept { return _entityCount == 0; }

    // Visits every entity slot stored in cells intersecting [x - radius, x + radius] x [y - radius, y + radius].
    // Zero heap allocations. Visitor may return void or bool (returning false stops iteration early).
    // Callers perform exact 2D/3D distance filtering against ZoneHotEntityTable as needed.
    template <typename Visitor>
    void QueryRadius(float x, float y, float radius, bool playersOnly, Visitor&& fn) const
    {
        if (_cells.empty() || radius < 0.0f || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(radius))
            return;

        // Avoid float-to-int32 range clamping edge cases for huge radii; scan all occupied cells directly.
        if (radius > 1000000.0f)
        {
            for (SpatialHashCell const& cell : _cells)
            {
                if (!VisitCell(cell, playersOnly, fn))
                    return;
            }

            return;
        }

        int32 const minCellX = ToCellCoord(x - radius);
        int32 const maxCellX = ToCellCoord(x + radius);
        int32 const minCellY = ToCellCoord(y - radius);
        int32 const maxCellY = ToCellCoord(y + radius);

        int64 const spanX = static_cast<int64>(maxCellX) - static_cast<int64>(minCellX) + 1;
        int64 const spanY = static_cast<int64>(maxCellY) - static_cast<int64>(minCellY) + 1;
        int64 const cellThreshold = static_cast<int64>(_cells.size()) * 2;

        bool const scanAllCells = spanX <= 0 || spanY <= 0 || spanX > cellThreshold ||
                                  spanY > cellThreshold || (spanX * spanY) > cellThreshold;

        if (scanAllCells)
        {
            for (SpatialHashCell const& cell : _cells)
            {
                if (cell.CellX < minCellX || cell.CellX > maxCellX ||
                    cell.CellY < minCellY || cell.CellY > maxCellY)
                    continue;

                if (!VisitCell(cell, playersOnly, fn))
                    return;
            }

            return;
        }

        for (int64 cx = static_cast<int64>(minCellX); cx <= static_cast<int64>(maxCellX); ++cx)
        {
            for (int64 cy = static_cast<int64>(minCellY); cy <= static_cast<int64>(maxCellY); ++cy)
            {
                SpatialHashCell const* cell = FindCell(MakeCellKey(static_cast<int32>(cx), static_cast<int32>(cy)));
                if (!cell)
                    continue;

                if (!VisitCell(*cell, playersOnly, fn))
                    return;
            }
        }
    }

private:
    struct SpatialHashCell
    {
        uint64 Key = 0;
        int32 CellX = 0;
        int32 CellY = 0;
        std::vector<uint32> PlayerSlots;
        std::vector<uint32> NonPlayerSlots;

        [[nodiscard]] bool Empty() const noexcept
        {
            return PlayerSlots.empty() && NonPlayerSlots.empty();
        }
    };

    static constexpr std::size_t MIN_CAPACITY = 16;
    static constexpr std::size_t MAX_CAPACITY = std::size_t(1) << 31;
    static constexpr std::size_t INVALID_INDEX = std::numeric_limits<std::size_t>::max();

    static constexpr std::size_t MaxLoadForCapacity(std::size_t cap) noexcept
    {
        return (cap / 10) * 7 + ((cap % 10) * 7) / 10;
    }

    static constexpr std::size_t MAX_CELLS = (MAX_CAPACITY / 10) * 7 + ((MAX_CAPACITY % 10) * 7) / 10;

    static std::size_t HashCellKey(uint64 key) noexcept
    {
        key += UI64LIT(0x9E3779B97F4A7C15);
        key = (key ^ (key >> 30)) * UI64LIT(0xBF58476D1CE4E5B9);
        key = (key ^ (key >> 27)) * UI64LIT(0x94D049BB133111EB);
        return static_cast<std::size_t>(key ^ (key >> 31));
    }

    static std::size_t ComputeCapacityFor(std::size_t count) noexcept;

    [[nodiscard]] std::size_t FindIndexSlot(uint64 key) const noexcept
    {
        if (_capacity == 0)
            return INVALID_INDEX;

        std::size_t const mask = _capacity - 1;
        std::size_t slot = HashCellKey(key) & mask;
        while (uint32 const cellTag = _index[slot])
        {
            if (_cells[cellTag - 1].Key == key)
                return slot;

            slot = (slot + 1) & mask;
        }

        return INVALID_INDEX;
    }

    [[nodiscard]] SpatialHashCell const* FindCell(uint64 key) const noexcept
    {
        std::size_t const indexSlot = FindIndexSlot(key);
        if (indexSlot == INVALID_INDEX)
            return nullptr;

        return &_cells[_index[indexSlot] - 1];
    }

    template <typename Visitor>
    static bool VisitCell(SpatialHashCell const& cell, bool playersOnly, Visitor& fn)
    {
        for (uint32 const slot : cell.PlayerSlots)
        {
            if constexpr (std::is_same_v<std::invoke_result_t<Visitor&, uint32>, bool>)
            {
                if (!fn(slot))
                    return false;
            }
            else
            {
                fn(slot);
            }
        }

        if (!playersOnly)
        {
            for (uint32 const slot : cell.NonPlayerSlots)
            {
                if constexpr (std::is_same_v<std::invoke_result_t<Visitor&, uint32>, bool>)
                {
                    if (!fn(slot))
                        return false;
                }
                else
                {
                    fn(slot);
                }
            }
        }

        return true;
    }

    SpatialHashCell& FindOrCreateCell(int32 cellX, int32 cellY, uint64 key);
    bool RemoveFromCellByKey(uint32 slot, uint64 key, bool isPlayer);
    void EraseCellAtIndexSlot(std::size_t indexSlot);
    void EraseIndexSlot(std::size_t hole) noexcept;
    void Rehash(std::size_t newCapacity);

    std::vector<SpatialHashCell> _cells;
    std::unique_ptr<uint32[]> _index;
    std::size_t _capacity = 0;
    std::size_t _entityCount = 0;
};

#endif // ACORE_SPATIAL_HASH_GRID_H
