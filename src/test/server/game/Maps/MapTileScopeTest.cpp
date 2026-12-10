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

#include "GridTerrainData.h"
#include "MapTileScope.h"
#include "MapTree.h"
#include "StringFormat.h"
#include "gtest/gtest.h"
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
class TempMapDirGuard
{
public:
    TempMapDirGuard()
    {
        auto const stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        _root = std::filesystem::temp_directory_path() / Acore::StringFormat("ac_map_tile_scope_test_{}", stamp);
        std::filesystem::create_directories(_root / "maps");
    }

    ~TempMapDirGuard()
    {
        std::error_code ec;
        std::filesystem::remove_all(_root, ec);
    }

    [[nodiscard]] std::string RootPath() const { return _root.string(); }

    std::string MapFilePath(uint32 mapId, uint32 gx, uint32 gy) const
    {
        return (_root / "maps" / Acore::StringFormat("{:03}{:02}{:02}.map", mapId, gx, gy)).string();
    }

private:
    std::filesystem::path _root;
};

bool WriteSyntheticUniformAreaMapFile(std::string const& filename, uint16 gridArea)
{
    std::ofstream out(filename, std::ios::binary);
    if (!out)
        return false;

    map_fileheader header;
    std::memset(&header, 0, sizeof(header));
    header.mapMagic = MapMagic.asUInt;
    header.versionMagic = MapVersionMagic;
    header.areaMapOffset = sizeof(map_fileheader);
    header.areaMapSize = sizeof(map_areaHeader);

    map_areaHeader areaHeader;
    areaHeader.fourcc = MapAreaMagic.asUInt;
    areaHeader.flags = MAP_AREA_NO_AREA;
    areaHeader.gridArea = gridArea;

    out.write(reinterpret_cast<char const*>(&header), sizeof(header));
    out.write(reinterpret_cast<char const*>(&areaHeader), sizeof(areaHeader));
    return out.good();
}

bool WriteSyntheticGridAreaMapFile(std::string const& filename, LoadedAreaData::AreaMapType const& areaMap)
{
    std::ofstream out(filename, std::ios::binary);
    if (!out)
        return false;

    map_fileheader header;
    std::memset(&header, 0, sizeof(header));
    header.mapMagic = MapMagic.asUInt;
    header.versionMagic = MapVersionMagic;
    header.areaMapOffset = sizeof(map_fileheader);
    header.areaMapSize = sizeof(map_areaHeader) + sizeof(areaMap);

    map_areaHeader areaHeader;
    areaHeader.fourcc = MapAreaMagic.asUInt;
    areaHeader.flags = 0;
    areaHeader.gridArea = 0;

    out.write(reinterpret_cast<char const*>(&header), sizeof(header));
    out.write(reinterpret_cast<char const*>(&areaHeader), sizeof(areaHeader));
    out.write(reinterpret_cast<char const*>(areaMap.data()), sizeof(areaMap));
    return out.good();
}
} // namespace

// cppcheck-suppress syntaxError
TEST(MapTileScopeTest, AllowTileAndRectBasic)
{
    MapTileScope scope;
    EXPECT_FALSE(scope.IsRestricted());
    EXPECT_FALSE(scope.IsFrozen());
    EXPECT_EQ(scope.AllowedTileCount(), 0u);

    scope.AllowTile(21, 30);
    scope.AllowTile(MAX_NUMBER_OF_GRIDS, 0);
    scope.AllowTile(0, MAX_NUMBER_OF_GRIDS);

    EXPECT_EQ(scope.AllowedTileCount(), 1u);
    EXPECT_TRUE(scope.Contains(21, 30));
    EXPECT_FALSE(scope.Contains(20, 30));
    EXPECT_FALSE(scope.Contains(MAX_NUMBER_OF_GRIDS, 0));

    // Reversed min/max arguments should normalize cleanly
    scope.AllowTileRect(5, 8, 3, 6);
    EXPECT_EQ(scope.AllowedTileCount(), 1u + 9u);

    std::set<std::pair<uint32, uint32>> visited;
    scope.ForEachAllowedTile([&visited](uint32 gx, uint32 gy)
    {
        visited.emplace(gx, gy);
    });
    EXPECT_EQ(visited.size(), 10u);
    EXPECT_TRUE(visited.contains(std::make_pair(3u, 6u)));
    EXPECT_TRUE(visited.contains(std::make_pair(5u, 8u)));
    EXPECT_TRUE(visited.contains(std::make_pair(21u, 30u)));
}

// cppcheck-suppress syntaxError
TEST(MapTileScopeTest, ExpandHaloClampsAtGridEdges)
{
    MapTileScope topLeft;
    topLeft.AllowTile(0, 0);
    topLeft.ExpandHalo(1);
    EXPECT_EQ(topLeft.AllowedTileCount(), 4u);
    EXPECT_TRUE(topLeft.Contains(0, 0));
    EXPECT_TRUE(topLeft.Contains(1, 0));
    EXPECT_TRUE(topLeft.Contains(0, 1));
    EXPECT_TRUE(topLeft.Contains(1, 1));
    EXPECT_FALSE(topLeft.Contains(2, 0));

    MapTileScope bottomRight;
    bottomRight.AllowTile(MAX_NUMBER_OF_GRIDS - 1, MAX_NUMBER_OF_GRIDS - 1);
    bottomRight.ExpandHalo(2);
    EXPECT_EQ(bottomRight.AllowedTileCount(), 9u);
    EXPECT_TRUE(bottomRight.Contains(61, 61));
    EXPECT_TRUE(bottomRight.Contains(63, 63));
    EXPECT_FALSE(bottomRight.Contains(60, 63));

    MapTileScope center;
    center.AllowTile(32, 32);
    center.ExpandHalo(1);
    EXPECT_EQ(center.AllowedTileCount(), 9u);
    EXPECT_TRUE(center.Contains(31, 31));
    EXPECT_TRUE(center.Contains(33, 33));
    EXPECT_FALSE(center.Contains(30, 32));

    // Huge haloTiles must clamp cleanly without uint32 addition overflow
    MapTileScope hugeHalo;
    hugeHalo.AllowTile(32, 32);
    hugeHalo.ExpandHalo(std::numeric_limits<uint32>::max());
    EXPECT_EQ(hugeHalo.AllowedTileCount(), static_cast<uint32>(MapTileScope::TOTAL_TILES));
    EXPECT_TRUE(hugeHalo.Contains(0, 0));
    EXPECT_TRUE(hugeHalo.Contains(63, 63));
}

// cppcheck-suppress syntaxError
TEST(MapTileScopeTest, BuildFromWorldBoundsInvertedAxes)
{
    // Dalaran (Northrend): x = 5804.15, y = 624.77 -> gx = 21, gy = 30
    MapTileScope dalaranNoHalo = MapTileScope::BuildFromWorldBounds(5804.15f, 624.77f, 5804.15f, 624.77f, 0);
    EXPECT_TRUE(dalaranNoHalo.IsRestricted());
    EXPECT_EQ(dalaranNoHalo.AllowedTileCount(), 1u);
    EXPECT_TRUE(dalaranNoHalo.Contains(21, 30));

    MapTileScope dalaranWithHalo = MapTileScope::BuildFromWorldBounds(5804.15f, 624.77f, 5804.15f, 624.77f, 1);
    EXPECT_EQ(dalaranWithHalo.AllowedTileCount(), 9u);
    EXPECT_TRUE(dalaranWithHalo.Contains(20, 29));
    EXPECT_TRUE(dalaranWithHalo.Contains(22, 31));

    // Wintergrasp bounds: x in [4500, 5400] -> gx in [21, 23], y in [2200, 3600] -> gy in [25, 27]
    MapTileScope wg = MapTileScope::BuildFromWorldBounds(4500.0f, 2200.0f, 5400.0f, 3600.0f, 0);
    EXPECT_EQ(wg.AllowedTileCount(), 9u);
    EXPECT_TRUE(wg.Contains(21, 25));
    EXPECT_TRUE(wg.Contains(23, 27));
    EXPECT_FALSE(wg.Contains(20, 25));
    EXPECT_FALSE(wg.Contains(24, 27));

    // Swapped min/max coordinates must produce the same tiles
    MapTileScope wgSwapped = MapTileScope::BuildFromWorldBounds(5400.0f, 3600.0f, 4500.0f, 2200.0f, 0);
    EXPECT_EQ(wgSwapped.AllowedTileCount(), wg.AllowedTileCount());
    EXPECT_TRUE(wgSwapped.Contains(21, 25));
    EXPECT_TRUE(wgSwapped.Contains(23, 27));

    // Elwynn Forest (-9464, 62) to Westfall (-10510, 1037) -> gx in [49, 51], gy in [30, 31]
    MapTileScope elwynnWestfall = MapTileScope::BuildFromWorldBounds(-10510.0f, 62.0f, -9464.0f, 1037.0f, 0);
    EXPECT_EQ(elwynnWestfall.AllowedTileCount(), 6u);
    EXPECT_TRUE(elwynnWestfall.Contains(49, 30));
    EXPECT_TRUE(elwynnWestfall.Contains(51, 31));
    EXPECT_FALSE(elwynnWestfall.Contains(48, 30));
    EXPECT_FALSE(elwynnWestfall.Contains(52, 31));

    // Non-finite bounds must be rejected and yield an empty restricted scope
    float const nanVal = std::numeric_limits<float>::quiet_NaN();
    float const infVal = std::numeric_limits<float>::infinity();
    MapTileScope nanScope = MapTileScope::BuildFromWorldBounds(nanVal, 0.0f, 100.0f, 100.0f, 1);
    EXPECT_TRUE(nanScope.IsRestricted());
    EXPECT_EQ(nanScope.AllowedTileCount(), 0u);

    MapTileScope infScope = MapTileScope::BuildFromWorldBounds(0.0f, -infVal, 100.0f, 100.0f, 1);
    EXPECT_TRUE(infScope.IsRestricted());
    EXPECT_EQ(infScope.AllowedTileCount(), 0u);
}

// cppcheck-suppress syntaxError
TEST(MapTileScopeTest, FreezePreventsFurtherMutations)
{
    MapTileScope scope;
    scope.SetRestricted(true);
    scope.AllowTile(10, 10);
    scope.Freeze();

    EXPECT_TRUE(scope.IsFrozen());
    EXPECT_TRUE(scope.IsRestricted());
    EXPECT_EQ(scope.AllowedTileCount(), 1u);

    scope.SetRestricted(false);
    scope.AllowTile(11, 11);
    scope.AllowTileRect(0, 0, 5, 5);
    scope.ExpandHalo(2);

    EXPECT_TRUE(scope.IsRestricted());
    EXPECT_EQ(scope.AllowedTileCount(), 1u);
    EXPECT_TRUE(scope.Contains(10, 10));
    EXPECT_FALSE(scope.Contains(11, 11));
    EXPECT_FALSE(scope.Contains(0, 0));
}

// cppcheck-suppress syntaxError
TEST(MapTileScopeTest, ReadAreaIdsFromMapFileAndBuildFromZoneIds)
{
    TempMapDirGuard tempDir;

    constexpr uint32 MAP_NORTHREND_ID = 571;
    constexpr uint16 ZONE_DALARAN = 4395;
    constexpr uint16 SUBZONE_DALARAN_SEWERS = 4560;
    constexpr uint16 SUBZONE_WINTERGRASP_KEEP = 4561;
    constexpr uint16 ZONE_WINTERGRASP = 4197;
    constexpr uint16 ZONE_DRAGONBLIGHT = 65;

    std::string const uniformFile = tempDir.MapFilePath(MAP_NORTHREND_ID, 21, 30);
    ASSERT_TRUE(WriteSyntheticUniformAreaMapFile(uniformFile, ZONE_DALARAN));

    LoadedAreaData::AreaMapType gridAreas;
    gridAreas.fill(0);
    gridAreas[0] = SUBZONE_DALARAN_SEWERS;
    gridAreas[17] = SUBZONE_WINTERGRASP_KEEP;
    gridAreas[42] = SUBZONE_DALARAN_SEWERS;
    std::string const gridFile = tempDir.MapFilePath(MAP_NORTHREND_ID, 22, 30);
    ASSERT_TRUE(WriteSyntheticGridAreaMapFile(gridFile, gridAreas));

    std::string const unrelatedFile = tempDir.MapFilePath(MAP_NORTHREND_ID, 25, 30);
    ASSERT_TRUE(WriteSyntheticUniformAreaMapFile(unrelatedFile, ZONE_DRAGONBLIGHT));

    std::string const corruptFile = tempDir.MapFilePath(MAP_NORTHREND_ID, 0, 0);
    {
        std::ofstream badOut(corruptFile, std::ios::binary);
        badOut << "INVALID_MAP_HEADER_DATA_PADDING";
    }

    std::vector<uint16> parsedAreas;
    EXPECT_TRUE(GridTerrainData::ReadAreaIdsFromMapFile(uniformFile, parsedAreas));
    ASSERT_EQ(parsedAreas.size(), 1u);
    EXPECT_EQ(parsedAreas[0], ZONE_DALARAN);

    EXPECT_TRUE(GridTerrainData::ReadAreaIdsFromMapFile(gridFile, parsedAreas));
    ASSERT_EQ(parsedAreas.size(), 2u);
    EXPECT_EQ(parsedAreas[0], SUBZONE_DALARAN_SEWERS);
    EXPECT_EQ(parsedAreas[1], SUBZONE_WINTERGRASP_KEEP);

    EXPECT_FALSE(GridTerrainData::ReadAreaIdsFromMapFile(corruptFile, parsedAreas));
    EXPECT_TRUE(parsedAreas.empty());

    // Truncated areaMapSize (smaller than area header + 16x16 grid when MAP_AREA_NO_AREA is unset) must fail
    std::string const truncatedFile = tempDir.MapFilePath(MAP_NORTHREND_ID, 0, 1);
    {
        std::ofstream truncOut(truncatedFile, std::ios::binary);
        map_fileheader hdr;
        std::memset(&hdr, 0, sizeof(hdr));
        hdr.mapMagic = MapMagic.asUInt;
        hdr.versionMagic = MapVersionMagic;
        hdr.areaMapOffset = sizeof(map_fileheader);
        hdr.areaMapSize = sizeof(map_areaHeader) + 4;

        map_areaHeader areaHdr;
        areaHdr.fourcc = MapAreaMagic.asUInt;
        areaHdr.flags = 0;
        areaHdr.gridArea = 0;

        truncOut.write(reinterpret_cast<char const*>(&hdr), sizeof(hdr));
        truncOut.write(reinterpret_cast<char const*>(&areaHdr), sizeof(areaHdr));
        uint32 pad = 0;
        truncOut.write(reinterpret_cast<char const*>(&pad), sizeof(pad));
    }
    EXPECT_FALSE(GridTerrainData::ReadAreaIdsFromMapFile(truncatedFile, parsedAreas));
    EXPECT_TRUE(parsedAreas.empty());

    // Out-of-bounds areaMapOffset beyond EOF must fail
    std::string const oobOffsetFile = tempDir.MapFilePath(MAP_NORTHREND_ID, 0, 2);
    {
        std::ofstream oobOut(oobOffsetFile, std::ios::binary);
        map_fileheader hdr;
        std::memset(&hdr, 0, sizeof(hdr));
        hdr.mapMagic = MapMagic.asUInt;
        hdr.versionMagic = MapVersionMagic;
        hdr.areaMapOffset = 999999;
        hdr.areaMapSize = sizeof(map_areaHeader);
        oobOut.write(reinterpret_cast<char const*>(&hdr), sizeof(hdr));
    }
    EXPECT_FALSE(GridTerrainData::ReadAreaIdsFromMapFile(oobOffsetFile, parsedAreas));
    EXPECT_TRUE(parsedAreas.empty());

    EXPECT_FALSE(GridTerrainData::ReadAreaIdsFromMapFile(tempDir.MapFilePath(MAP_NORTHREND_ID, 60, 60), parsedAreas));

    auto resolveParentZone = [](uint32 areaId) -> uint32
    {
        if (areaId == SUBZONE_DALARAN_SEWERS)
            return ZONE_DALARAN;

        if (areaId == SUBZONE_WINTERGRASP_KEEP)
            return ZONE_WINTERGRASP;

        return areaId;
    };

    MapTileScope scope = MapTileScope::BuildFromZoneIds(
        MAP_NORTHREND_ID,
        std::vector<uint32>{ ZONE_DALARAN },
        tempDir.RootPath(),
        resolveParentZone,
        1);

    EXPECT_TRUE(scope.IsRestricted());
    // Matched tiles (21, 30) and (22, 30); with halo=1 -> [20..23] x [29..31] = 12 tiles
    EXPECT_EQ(scope.AllowedTileCount(), 12u);
    EXPECT_TRUE(scope.Contains(21, 30));
    EXPECT_TRUE(scope.Contains(22, 30));
    EXPECT_TRUE(scope.Contains(20, 29));
    EXPECT_TRUE(scope.Contains(23, 31));
    EXPECT_FALSE(scope.Contains(25, 30));
    EXPECT_FALSE(scope.Contains(0, 0));
}

// cppcheck-suppress syntaxError
TEST(MapTileScopeTest, StaticMapTreeSealRejectsTileLoads)
{
    VMAP::StaticMapTree tree(571, "/nonexistent");
    EXPECT_FALSE(tree.IsSealed());

    // Pre-register a tile before sealing (non-tiled fake load path)
    EXPECT_TRUE(tree.LoadMapTile(20, 30));
    EXPECT_EQ(tree.numLoadedTiles(), 1u);

    tree.Seal();
    EXPECT_TRUE(tree.IsSealed());

    // Already-loaded tile returns true; unloaded tile and InitMap/UnloadMap/UnloadMapTile are rejected
    EXPECT_TRUE(tree.LoadMapTile(20, 30));
    EXPECT_FALSE(tree.LoadMapTile(21, 30));
    EXPECT_FALSE(tree.InitMap("571.vmtree"));
    tree.UnloadMapTile(20, 30);
    tree.UnloadMap();
    EXPECT_EQ(tree.numLoadedTiles(), 1u);
}
