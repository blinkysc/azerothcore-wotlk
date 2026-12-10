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

#ifndef ACORE_MAPTILESCOPE_H
#define ACORE_MAPTILESCOPE_H

#include "Define.h"
#include "MapDefines.h"
#include <bitset>
#include <functional>
#include <string>
#include <vector>

class MapTileScope
{
public:
    static constexpr std::size_t TOTAL_TILES = static_cast<std::size_t>(MAX_NUMBER_OF_GRIDS) * MAX_NUMBER_OF_GRIDS;
    using ZoneResolverFn = std::function<uint32(uint32 areaId)>;

    MapTileScope() = default;

    void SetRestricted(bool restricted);
    [[nodiscard]] bool IsRestricted() const { return _restricted; }

    void Freeze() { _frozen = true; }
    [[nodiscard]] bool IsFrozen() const { return _frozen; }

    void AllowTile(uint32 gx, uint32 gy);
    void AllowTileRect(uint32 minGx, uint32 minGy, uint32 maxGx, uint32 maxGy);
    void ExpandHalo(uint32 haloTiles);

    [[nodiscard]] bool Contains(uint32 gx, uint32 gy) const;
    [[nodiscard]] uint32 AllowedTileCount() const { return static_cast<uint32>(_allowedTiles.count()); }

    template<typename Fn>
    void ForEachAllowedTile(Fn&& fn) const
    {
        for (uint32 gy = 0; gy < MAX_NUMBER_OF_GRIDS; ++gy)
        {
            std::size_t const rowBase = static_cast<std::size_t>(gy) * MAX_NUMBER_OF_GRIDS;
            for (uint32 gx = 0; gx < MAX_NUMBER_OF_GRIDS; ++gx)
            {
                if (_allowedTiles.test(rowBase + gx))
                    fn(gx, gy);
            }
        }
    }

    static MapTileScope BuildFromZoneIds(
        uint32 mapId,
        std::vector<uint32> const& zoneIds,
        std::string const& dataDir,
        uint32 haloTiles = 1);

    static MapTileScope BuildFromZoneIds(
        uint32 mapId,
        std::vector<uint32> const& zoneIds,
        std::string const& dataDir,
        ZoneResolverFn const& resolveParentZone,
        uint32 haloTiles = 1);

    static MapTileScope BuildFromWorldBounds(
        float minX,
        float minY,
        float maxX,
        float maxY,
        uint32 haloTiles = 1);

private:
    static constexpr std::size_t TileIndex(uint32 gx, uint32 gy)
    {
        return static_cast<std::size_t>(gy) * MAX_NUMBER_OF_GRIDS + gx;
    }

    std::bitset<TOTAL_TILES> _allowedTiles;
    bool _restricted{ false };
    bool _frozen{ false };
};

#endif // ACORE_MAPTILESCOPE_H
