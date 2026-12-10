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

#include "MapTileScope.h"
#include "DBCStores.h"
#include "GridDefines.h"
#include "GridTerrainData.h"
#include "StringFormat.h"
#include <algorithm>
#include <cmath>
#include <unordered_set>

void MapTileScope::SetRestricted(bool restricted)
{
    if (_frozen)
        return;

    _restricted = restricted;
}

void MapTileScope::AllowTile(uint32 gx, uint32 gy)
{
    if (_frozen || gx >= MAX_NUMBER_OF_GRIDS || gy >= MAX_NUMBER_OF_GRIDS)
        return;

    _allowedTiles.set(TileIndex(gx, gy));
}

void MapTileScope::AllowTileRect(uint32 minGx, uint32 minGy, uint32 maxGx, uint32 maxGy)
{
    if (_frozen)
        return;

    if (minGx > maxGx)
        std::swap(minGx, maxGx);

    if (minGy > maxGy)
        std::swap(minGy, maxGy);

    if (minGx >= MAX_NUMBER_OF_GRIDS || minGy >= MAX_NUMBER_OF_GRIDS)
        return;

    uint32 const clampedMaxGx = std::min<uint32>(maxGx, MAX_NUMBER_OF_GRIDS - 1);
    uint32 const clampedMaxGy = std::min<uint32>(maxGy, MAX_NUMBER_OF_GRIDS - 1);

    for (uint32 gy = minGy; gy <= clampedMaxGy; ++gy)
    {
        std::size_t const rowBase = static_cast<std::size_t>(gy) * MAX_NUMBER_OF_GRIDS;
        for (uint32 gx = minGx; gx <= clampedMaxGx; ++gx)
            _allowedTiles.set(rowBase + gx);
    }
}

void MapTileScope::ExpandHalo(uint32 haloTiles)
{
    if (_frozen || haloTiles == 0 || _allowedTiles.none())
        return;

    haloTiles = std::min<uint32>(haloTiles, MAX_NUMBER_OF_GRIDS - 1);

    std::bitset<TOTAL_TILES> expanded = _allowedTiles;
    for (uint32 gy = 0; gy < MAX_NUMBER_OF_GRIDS; ++gy)
    {
        std::size_t const rowBase = static_cast<std::size_t>(gy) * MAX_NUMBER_OF_GRIDS;
        for (uint32 gx = 0; gx < MAX_NUMBER_OF_GRIDS; ++gx)
        {
            if (!_allowedTiles.test(rowBase + gx))
                continue;

            uint32 const minX = gx > haloTiles ? gx - haloTiles : 0;
            uint32 const maxX = std::min<uint32>(gx + haloTiles, MAX_NUMBER_OF_GRIDS - 1);
            uint32 const minY = gy > haloTiles ? gy - haloTiles : 0;
            uint32 const maxY = std::min<uint32>(gy + haloTiles, MAX_NUMBER_OF_GRIDS - 1);

            for (uint32 ny = minY; ny <= maxY; ++ny)
            {
                std::size_t const dstRow = static_cast<std::size_t>(ny) * MAX_NUMBER_OF_GRIDS;
                for (uint32 nx = minX; nx <= maxX; ++nx)
                    expanded.set(dstRow + nx);
            }
        }
    }

    _allowedTiles = expanded;
}

bool MapTileScope::Contains(uint32 gx, uint32 gy) const
{
    if (gx >= MAX_NUMBER_OF_GRIDS || gy >= MAX_NUMBER_OF_GRIDS)
        return false;

    return _allowedTiles.test(TileIndex(gx, gy));
}

MapTileScope MapTileScope::BuildFromZoneIds(
    uint32 mapId,
    std::vector<uint32> const& zoneIds,
    std::string const& dataDir,
    uint32 haloTiles)
{
    auto resolveParentZone = [](uint32 areaId) -> uint32
    {
        if (AreaTableEntry const* entry = sAreaTableStore.LookupEntry(areaId))
            return entry->zone ? entry->zone : entry->ID;

        return areaId;
    };

    return BuildFromZoneIds(mapId, zoneIds, dataDir, resolveParentZone, haloTiles);
}

MapTileScope MapTileScope::BuildFromZoneIds(
    uint32 mapId,
    std::vector<uint32> const& zoneIds,
    std::string const& dataDir,
    ZoneResolverFn const& resolveParentZone,
    uint32 haloTiles)
{
    MapTileScope scope;
    scope.SetRestricted(true);

    if (zoneIds.empty())
        return scope;

    std::unordered_set<uint32> targetZones(zoneIds.begin(), zoneIds.end());

    std::string baseDir = dataDir;
    if (!baseDir.empty() && baseDir.back() != '/' && baseDir.back() != '\\')
        baseDir.push_back('/');

    std::vector<uint16> areaIds;
    for (uint32 gx = 0; gx < MAX_NUMBER_OF_GRIDS; ++gx)
    {
        for (uint32 gy = 0; gy < MAX_NUMBER_OF_GRIDS; ++gy)
        {
            std::string const mapFileName = Acore::StringFormat("{}maps/{:03}{:02}{:02}.map", baseDir, mapId, gx, gy);
            if (!GridTerrainData::ReadAreaIdsFromMapFile(mapFileName, areaIds))
                continue;

            for (uint16 areaId : areaIds)
            {
                if (targetZones.contains(areaId))
                {
                    scope.AllowTile(gx, gy);
                    break;
                }

                if (resolveParentZone)
                {
                    uint32 const parentZone = resolveParentZone(areaId);
                    if (parentZone != 0 && targetZones.contains(parentZone))
                    {
                        scope.AllowTile(gx, gy);
                        break;
                    }
                }
            }
        }
    }

    scope.ExpandHalo(haloTiles);
    return scope;
}

MapTileScope MapTileScope::BuildFromWorldBounds(
    float minX,
    float minY,
    float maxX,
    float maxY,
    uint32 haloTiles)
{
    MapTileScope scope;
    scope.SetRestricted(true);

    if (!std::isfinite(minX) || !std::isfinite(minY) || !std::isfinite(maxX) || !std::isfinite(maxY))
        return scope;

    float loX = std::min(minX, maxX);
    float hiX = std::max(minX, maxX);
    float loY = std::min(minY, maxY);
    float hiY = std::max(minY, maxY);

    Acore::NormalizeMapCoord(loX);
    Acore::NormalizeMapCoord(hiX);
    Acore::NormalizeMapCoord(loY);
    Acore::NormalizeMapCoord(hiY);

    // WoW grid axes are inverted relative to world coordinates (larger world X/Y -> smaller gx/gy).
    GridCoord const coordLo = Acore::ComputeGridCoord(loX, loY).normalize();
    GridCoord const coordHi = Acore::ComputeGridCoord(hiX, hiY).normalize();

    uint32 const minGx = std::min(coordLo.x_coord, coordHi.x_coord);
    uint32 const maxGx = std::max(coordLo.x_coord, coordHi.x_coord);
    uint32 const minGy = std::min(coordLo.y_coord, coordHi.y_coord);
    uint32 const maxGy = std::max(coordLo.y_coord, coordHi.y_coord);

    scope.AllowTileRect(minGx, minGy, maxGx, maxGy);
    scope.ExpandHalo(haloTiles);
    return scope;
}
