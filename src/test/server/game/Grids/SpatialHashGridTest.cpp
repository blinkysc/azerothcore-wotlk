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

#include "ObjectGuid.h"
#include "SpatialHashGrid.h"
#include "ZoneHotEntityTable.h"
#include "gtest/gtest.h"
#include <limits>
#include <set>
#include <vector>

namespace
{
    struct DummyEntity
    {
        uint32 Id = 0;
        uint32 Slot = ZoneHotEntityTable::INVALID_SLOT;
        float X = 0.0f;
        float Y = 0.0f;
        bool IsPlayer = false;
    };

    WorldObject* AsFakeWorldObject(DummyEntity* entity)
    {
        return reinterpret_cast<WorldObject*>(entity);
    }

    DummyEntity* FromFakeWorldObject(WorldObject* ptr)
    {
        return reinterpret_cast<DummyEntity*>(ptr);
    }

    uint32 NextDeterministicRand(uint32& state)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    float RandCoord(uint32& state, float minVal, float maxVal)
    {
        float const t = static_cast<float>(NextDeterministicRand(state) & 0xFFFFu) / 65535.0f;
        return minVal + t * (maxVal - minVal);
    }

    HotObserverContext MakeNormalObserver(float x, float y, float sightRange, uint32 phaseMask = 1, uint64 guid = 1)
    {
        HotObserverContext obs;
        obs.SightX = x;
        obs.SightY = y;
        obs.SightZ = 0.0f;
        obs.SightRange = sightRange;
        obs.WintergraspSightRange = 175.0f;
        obs.PhaseMask = phaseMask;
        obs.ServerVisDetectMask = 1;
        obs.ObserverRawGuid = guid;
        obs.IsCombinedPhase = true;
        obs.IsNormalObserver = true;
        obs.ObserverInWintergrasp = false;
        return obs;
    }

    ZoneHotEntityInit MakeNormalTarget(float x, float y, uint8 typeId, uint64 guid, uint32 phaseMask = 1)
    {
        ZoneHotEntityInit init;
        init.PosX = x;
        init.PosY = y;
        init.PosZ = 0.0f;
        init.ObjectSize = 0.5f;
        init.PhaseMask = phaseMask;
        init.ServerVisMask = 1;
        init.RawGuid = guid;
        init.TypeId = typeId;
        init.HotFlags = HOT_FLAG_NONE;
        return init;
    }
}

// cppcheck-suppress syntaxError
TEST(SpatialHashGridTest, CellCoordinateHashingPositiveAndNegative)
{
    EXPECT_FLOAT_EQ(SpatialHashGrid::CELL_SIZE, 32.0f);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(0.0f), 0);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(31.99f), 0);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(32.0f), 1);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(64.0f), 2);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(-0.01f), -1);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(-32.0f), -1);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(-32.01f), -2);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(-64.0f), -2);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(-64.01f), -3);

    // Extreme and non-finite coordinates clamp safely without overflow
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(std::numeric_limits<float>::quiet_NaN()), 0);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(std::numeric_limits<float>::infinity()), 0);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(1e20f), std::numeric_limits<int32>::max() - 1);
    EXPECT_EQ(SpatialHashGrid::ToCellCoord(-1e20f), std::numeric_limits<int32>::min() + 1);

    std::set<uint64> keys;
    for (int32 cx = -3; cx <= 3; ++cx)
    {
        for (int32 cy = -3; cy <= 3; ++cy)
            EXPECT_TRUE(keys.insert(SpatialHashGrid::MakeCellKey(cx, cy)).second);
    }

    EXPECT_EQ(keys.size(), 49u);
}

// cppcheck-suppress syntaxError
TEST(SpatialHashGridTest, InsertMoveNoOpMissingAndNonFiniteGuards)
{
    SpatialHashGrid grid;
    EXPECT_TRUE(grid.Empty());
    EXPECT_EQ(grid.GetCellCount(), 0u);
    EXPECT_EQ(grid.GetEntityCount(), 0u);

    // Non-finite coordinates are ignored safely
    float const nanVal = std::numeric_limits<float>::quiet_NaN();
    float const infVal = std::numeric_limits<float>::infinity();
    grid.Insert(99, nanVal, 0.0f, true);
    grid.Insert(99, 0.0f, infVal, false);
    EXPECT_TRUE(grid.Empty());
    EXPECT_FALSE(grid.Move(99, nanVal, 0.0f, 10.0f, 10.0f, true));
    EXPECT_FALSE(grid.UpdateSlotIndex(99, 100, nanVal, 0.0f, true));

    // Insert into cell (0, 0) and (-1, -1)
    grid.Insert(0, 5.0f, 5.0f, true);
    grid.Insert(1, -1.0f, -1.0f, false);
    EXPECT_EQ(grid.GetCellCount(), 2u);
    EXPECT_EQ(grid.GetEntityCount(), 2u);

    // Move within same 32 yd cell is a no-op returning true
    EXPECT_TRUE(grid.Move(0, 5.0f, 5.0f, 31.5f, 31.5f, true));
    EXPECT_EQ(grid.GetCellCount(), 2u);
    EXPECT_EQ(grid.GetEntityCount(), 2u);

    // Moving a missing slot across cells returns false without inserting or altering entity count
    EXPECT_FALSE(grid.Move(777, 5.0f, 5.0f, 70.0f, -50.0f, true));
    EXPECT_EQ(grid.GetCellCount(), 2u);
    EXPECT_EQ(grid.GetEntityCount(), 2u);

    // Move across cell boundary vacates old cell (0, 0) and creates (2, -2)
    EXPECT_TRUE(grid.Move(0, 31.5f, 31.5f, 70.0f, -50.0f, true));
    EXPECT_EQ(grid.GetCellCount(), 2u);
    EXPECT_EQ(grid.GetEntityCount(), 2u);

    std::vector<uint32> nearOrigin;
    grid.QueryRadius(10.0f, 10.0f, 10.0f, false, [&nearOrigin](uint32 slot)
    {
        nearOrigin.push_back(slot);
    });
    EXPECT_TRUE(nearOrigin.empty());

    std::vector<uint32> nearMoved;
    grid.QueryRadius(70.0f, -50.0f, 5.0f, true, [&nearMoved](uint32 slot)
    {
        nearMoved.push_back(slot);
    });
    ASSERT_EQ(nearMoved.size(), 1u);
    EXPECT_EQ(nearMoved[0], 0u);

    // Remove both entities and confirm empty cells are reclaimed
    grid.Remove(0, 70.0f, -50.0f, true);
    grid.Remove(1, -1.0f, -1.0f, false);
    EXPECT_TRUE(grid.Empty());
    EXPECT_EQ(grid.GetCellCount(), 0u);
    EXPECT_EQ(grid.GetEntityCount(), 0u);
}

// cppcheck-suppress syntaxError
TEST(SpatialHashGridTest, SwapAndPopRebindingWithZoneHotEntityTable)
{
    ZoneHotEntityTable table;
    SpatialHashGrid grid;

    constexpr uint32 count = 40;
    std::vector<DummyEntity> entities(count);

    for (uint32 i = 0; i < count; ++i)
    {
        entities[i].Id = i + 1;
        entities[i].X = static_cast<float>((static_cast<int32>(i) - 20) * 17);
        entities[i].Y = static_cast<float>(((static_cast<int32>(i) % 7) - 3) * 25);
        entities[i].IsPlayer = (i % 3) == 0;

        ZoneHotEntityInit init;
        init.PosX = entities[i].X;
        init.PosY = entities[i].Y;
        init.RawGuid = ObjectGuid::Create<HighGuid::Player>(entities[i].Id).GetRawValue();
        init.TypeId = entities[i].IsPlayer ? TYPEID_PLAYER : TYPEID_UNIT;
        init.ColdPtr = AsFakeWorldObject(&entities[i]);

        uint32 const slot = table.AddEntity(init);
        entities[i].Slot = slot;
        grid.Insert(slot, entities[i].X, entities[i].Y, entities[i].IsPlayer);
    }

    EXPECT_EQ(table.Size(), count);
    EXPECT_EQ(grid.GetEntityCount(), count);

    // Remove front, middle, and back entries while keeping slot indices synchronized
    uint32 const removeIndices[] = { 0, 19, 39, 5, 12, 27, 1, 38 };
    std::set<uint32> removedIds;

    for (uint32 const idx : removeIndices)
    {
        DummyEntity& target = entities[idx];
        uint32 const slotToRemove = target.Slot;
        removedIds.insert(target.Id);

        grid.Remove(slotToRemove, target.X, target.Y, target.IsPlayer);
        HotEntitySwapResult const swapRes = table.RemoveEntity(slotToRemove);
        target.Slot = ZoneHotEntityTable::INVALID_SLOT;

        if (swapRes.WasSwapped)
        {
            DummyEntity* moved = FromFakeWorldObject(swapRes.MovedObject);
            ASSERT_NE(moved, nullptr);
            EXPECT_EQ(moved->Slot, swapRes.OldSlot);
            EXPECT_TRUE(grid.UpdateSlotIndex(swapRes.OldSlot, swapRes.NewSlot, moved->X, moved->Y, moved->IsPlayer));
            moved->Slot = swapRes.NewSlot;
        }
    }

    EXPECT_EQ(table.Size(), count - removedIds.size());
    EXPECT_EQ(grid.GetEntityCount(), table.Size());

    // Verify every remaining entity maps 1-to-1 across table and grid
    std::set<uint32> seenSlots;
    grid.QueryRadius(0.0f, 0.0f, 1000.0f, false, [&seenSlots](uint32 slot)
    {
        EXPECT_TRUE(seenSlots.insert(slot).second);
    });
    EXPECT_EQ(seenSlots.size(), table.Size());

    for (DummyEntity const& entity : entities)
    {
        if (removedIds.contains(entity.Id))
        {
            EXPECT_EQ(entity.Slot, ZoneHotEntityTable::INVALID_SLOT);
            continue;
        }

        ASSERT_LT(entity.Slot, table.Size());
        EXPECT_TRUE(seenSlots.contains(entity.Slot));
        EXPECT_EQ(FromFakeWorldObject(table.ColdPtr()[entity.Slot]), &entity);
        EXPECT_FLOAT_EQ(table.PosX()[entity.Slot], entity.X);
        EXPECT_FLOAT_EQ(table.PosY()[entity.Slot], entity.Y);
    }
}

// cppcheck-suppress syntaxError
TEST(SpatialHashGridTest, RadiusQueryExactnessVsBruteForce)
{
    ZoneHotEntityTable table;
    SpatialHashGrid grid;

    uint32 rng = 0x12345678u;
    constexpr uint32 entityCount = 500;
    std::vector<bool> isPlayerFlags(entityCount, false);

    for (uint32 i = 0; i < entityCount; ++i)
    {
        float const x = RandCoord(rng, -400.0f, 400.0f);
        float const y = RandCoord(rng, -400.0f, 400.0f);
        bool const isPlayer = (i % 4) == 0;
        isPlayerFlags[i] = isPlayer;

        ZoneHotEntityInit init;
        init.PosX = x;
        init.PosY = y;
        init.RawGuid = i + 1;
        init.TypeId = isPlayer ? TYPEID_PLAYER : TYPEID_UNIT;

        uint32 const slot = table.AddEntity(init);
        grid.Insert(slot, x, y, isPlayer);
    }

    float const radii[] = { 10.0f, 32.0f, 90.0f, 200.0f };
    for (int q = 0; q < 40; ++q)
    {
        float const qx = RandCoord(rng, -450.0f, 450.0f);
        float const qy = RandCoord(rng, -450.0f, 450.0f);
        float const radius = radii[q % 4];
        bool const playersOnly = (q % 2) == 0;
        float const radiusSq = radius * radius;

        std::set<uint32> gridHits;
        grid.QueryRadius(qx, qy, radius, playersOnly, [&](uint32 slot)
        {
            if (playersOnly)
            {
                EXPECT_TRUE(isPlayerFlags[slot]);
            }

            float const dx = table.PosX()[slot] - qx;
            float const dy = table.PosY()[slot] - qy;
            if (dx * dx + dy * dy <= radiusSq)
                gridHits.insert(slot);
        });

        std::set<uint32> bruteForceHits;
        for (uint32 slot = 0; slot < entityCount; ++slot)
        {
            if (playersOnly && !isPlayerFlags[slot])
                continue;

            float const dx = table.PosX()[slot] - qx;
            float const dy = table.PosY()[slot] - qy;
            if (dx * dx + dy * dy <= radiusSq)
                bruteForceHits.insert(slot);
        }

        EXPECT_EQ(gridHits, bruteForceHits);
    }

    // Verify early-exit bool visitor stops after 5 items
    uint32 visitedCount = 0;
    grid.QueryRadius(0.0f, 0.0f, 500.0f, false, [&visitedCount](uint32)
    {
        ++visitedCount;
        return visitedCount < 5;
    });
    EXPECT_EQ(visitedCount, 5u);

    // Verify huge-radius overflow guard and invalid radius guard
    uint32 hugeVisited = 0;
    grid.QueryRadius(0.0f, 0.0f, 1e9f, false, [&hugeVisited](uint32)
    {
        ++hugeVisited;
    });
    EXPECT_EQ(hugeVisited, entityCount);

    uint32 invalidVisited = 0;
    grid.QueryRadius(0.0f, 0.0f, -5.0f, false, [&invalidVisited](uint32)
    {
        ++invalidVisited;
    });
    grid.QueryRadius(0.0f, 0.0f, std::numeric_limits<float>::quiet_NaN(), false, [&invalidVisited](uint32)
    {
        ++invalidVisited;
    });
    EXPECT_EQ(invalidVisited, 0u);
}

// cppcheck-suppress syntaxError
TEST(SpatialHashGridTest, PlayersOnlyFiltering)
{
    SpatialHashGrid grid;
    grid.Insert(10, 10.0f, 10.0f, true);
    grid.Insert(11, 12.0f, 12.0f, false);
    grid.Insert(12, 15.0f, 15.0f, true);
    grid.Insert(13, 18.0f, 18.0f, false);

    std::set<uint32> players;
    grid.QueryRadius(12.0f, 12.0f, 20.0f, true, [&players](uint32 slot)
    {
        players.insert(slot);
    });
    EXPECT_EQ(players, (std::set<uint32>{ 10u, 12u }));

    std::set<uint32> allEntities;
    grid.QueryRadius(12.0f, 12.0f, 20.0f, false, [&allEntities](uint32 slot)
    {
        allEntities.insert(slot);
    });
    EXPECT_EQ(allEntities, (std::set<uint32>{ 10u, 11u, 12u, 13u }));
}

// cppcheck-suppress syntaxError
TEST(ZoneHotEntityTableTest, VehicleBaseSwapAndRemoveFixup)
{
    ZoneHotEntityTable table;

    uint32 const bystander = table.AddEntity(MakeNormalTarget(0.0f, 0.0f, TYPEID_UNIT, 10u));
    uint32 const vehicleA = table.AddEntity(MakeNormalTarget(10.0f, 0.0f, TYPEID_UNIT, 20u));
    uint32 const passengerA1 = table.AddEntity(MakeNormalTarget(10.0f, 0.0f, TYPEID_PLAYER, 21u));
    uint32 const passengerB1 = table.AddEntity(MakeNormalTarget(20.0f, 0.0f, TYPEID_PLAYER, 31u));
    uint32 const vehicleB = table.AddEntity(MakeNormalTarget(20.0f, 0.0f, TYPEID_UNIT, 30u));

    table.SetVehicleBaseSlot(passengerA1, static_cast<int32>(vehicleA));
    table.SetVehicleBaseSlot(passengerB1, static_cast<int32>(vehicleB));

    // Removing bystander (slot 0) swaps vehicleB (lastSlot 4 -> slot 0) and remaps passengerB1
    HotEntitySwapResult const swapB = table.RemoveEntity(bystander);
    ASSERT_TRUE(swapB.WasSwapped);
    EXPECT_EQ(swapB.OldSlot, vehicleB);
    EXPECT_EQ(swapB.NewSlot, bystander);
    EXPECT_EQ(table.VehicleBaseSlot()[passengerB1], static_cast<int32>(bystander));
    EXPECT_EQ(table.VehicleBaseSlot()[passengerA1], static_cast<int32>(vehicleA));

    // Add a passenger of vehicleA at lastSlot, then remove vehicleA:
    // both passengerA1 and the swapped-in passenger must be cleared to NO_VEHICLE_BASE
    ZoneHotEntityInit pA2Init = MakeNormalTarget(10.0f, 0.0f, TYPEID_PLAYER, 22u);
    pA2Init.VehicleBaseSlot = static_cast<int32>(vehicleA);
    uint32 const passengerA2 = table.AddEntity(pA2Init);
    EXPECT_EQ(passengerA2, 4u);

    HotEntitySwapResult const swapA = table.RemoveEntity(vehicleA);
    ASSERT_TRUE(swapA.WasSwapped);
    EXPECT_EQ(swapA.NewSlot, vehicleA);
    // passengerA2 moved into vehicleA's old slot and must have its VehicleBaseSlot cleared
    EXPECT_EQ(table.VehicleBaseSlot()[vehicleA], ZoneHotEntityTable::NO_VEHICLE_BASE);
    EXPECT_EQ(table.VehicleBaseSlot()[passengerA1], ZoneHotEntityTable::NO_VEHICLE_BASE);
    // passengerB1 still points to vehicleB (now at slot 0)
    EXPECT_EQ(table.VehicleBaseSlot()[passengerB1], static_cast<int32>(bystander));
}

// cppcheck-suppress syntaxError
TEST(ZoneHotEntityTableTest, QuickRejectAndQuickAcceptPredicates)
{
    ZoneHotEntityTable table;
    HotObserverContext const normalObs = MakeNormalObserver(100.0f, 100.0f, 90.0f, 0x1u, 1001u);

    // 0: Self entity (never rejected, always accepted)
    uint32 const selfSlot = table.AddEntity(MakeNormalTarget(5000.0f, 5000.0f, TYPEID_PLAYER, 1001u, 0x2u));
    EXPECT_FALSE(table.CanQuickReject(selfSlot, normalObs));
    EXPECT_TRUE(table.CanQuickAccept(selfSlot, normalObs));

    // 1: Normal in-range creature
    uint32 const nearUnit = table.AddEntity(MakeNormalTarget(150.0f, 100.0f, TYPEID_UNIT, 2001u));
    EXPECT_FALSE(table.CanQuickReject(nearUnit, normalObs));
    EXPECT_TRUE(table.CanQuickAccept(nearUnit, normalObs));

    // 2: Strict boundary check (dx == SightRange + ObjectSize == 90.5 -> rejected, not accepted)
    uint32 const boundaryUnit = table.AddEntity(MakeNormalTarget(190.5f, 100.0f, TYPEID_UNIT, 2002u));
    EXPECT_TRUE(table.CanQuickReject(boundaryUnit, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(boundaryUnit, normalObs));

    // Zero maxDist is never accepted
    HotObserverContext zeroRangeObs = normalObs;
    zeroRangeObs.SightRange = 0.0f;
    uint32 const zeroSizeUnit = table.AddEntity(MakeNormalTarget(100.0f, 100.0f, TYPEID_UNIT, 2099u));
    table.SetObjectSize(zeroSizeUnit, 0.0f);
    EXPECT_TRUE(table.CanQuickReject(zeroSizeUnit, zeroRangeObs));
    EXPECT_FALSE(table.CanQuickAccept(zeroSizeUnit, zeroRangeObs));

    // Large ObjectSize brings target strictly within SightRange + ObjectSize
    table.SetObjectSize(boundaryUnit, 6.0f);
    EXPECT_FALSE(table.CanQuickReject(boundaryUnit, normalObs));
    EXPECT_TRUE(table.CanQuickAccept(boundaryUnit, normalObs));

    // 3: Wintergrasp target-dependent sight range (175 yd only when BOTH are in Wintergrasp)
    uint32 const wgUnit = table.AddEntity(MakeNormalTarget(250.0f, 100.0f, TYPEID_UNIT, 2030u)); // 150 yd away
    table.AddHotFlag(wgUnit, HOT_IN_WINTERGRASP);
    // Observer NOT in Wintergrasp -> uses 90 yd normal range -> quick-rejected
    EXPECT_TRUE(table.CanQuickReject(wgUnit, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(wgUnit, normalObs));

    HotObserverContext wgObs = normalObs;
    wgObs.ObserverInWintergrasp = true;
    // Both in Wintergrasp -> 150 yd < 175.5 yd -> quick-accepted
    EXPECT_FALSE(table.CanQuickReject(wgUnit, wgObs));
    EXPECT_TRUE(table.CanQuickAccept(wgUnit, wgObs));

    // Target outside Wintergrasp while observer is in Wintergrasp -> uses 90 yd -> quick-rejected
    uint32 const outsideWgUnit = table.AddEntity(MakeNormalTarget(250.0f, 100.0f, TYPEID_UNIT, 2031u));
    EXPECT_TRUE(table.CanQuickReject(outsideWgUnit, wgObs));
    EXPECT_FALSE(table.CanQuickAccept(outsideWgUnit, wgObs));

    // Both in Wintergrasp but beyond 175.5 yd -> quick-rejected
    table.UpdatePosition(wgUnit, 280.0f, 100.0f, 0.0f, 0.0f);
    EXPECT_TRUE(table.CanQuickReject(wgUnit, wgObs));
    EXPECT_FALSE(table.CanQuickAccept(wgUnit, wgObs));

    // 4: Phase mismatch (combined phase and non-combined phase)
    uint32 const otherPhase = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_UNIT, 2003u, 0x2u));
    EXPECT_TRUE(table.CanQuickReject(otherPhase, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(otherPhase, normalObs));

    HotObserverContext nonCombinedObs = normalObs;
    nonCombinedObs.IsCombinedPhase = false;
    nonCombinedObs.PhaseMask = 0x3u;
    EXPECT_TRUE(table.CanQuickReject(nearUnit, nonCombinedObs));
    EXPECT_FALSE(table.CanQuickAccept(nearUnit, nonCombinedObs));

    // 5: ServerVisMask mismatch prevents quick-accept
    uint32 const noServerVis = table.AddEntity(MakeNormalTarget(110.0f, 100.0f, TYPEID_UNIT, 2032u));
    table.SetServerVisMask(noServerVis, 0u);
    EXPECT_FALSE(table.CanQuickAccept(noServerVis, normalObs));

    // 6: Stealth and invisibility require slow path in range, distance-rejected out of range
    uint32 const stealthSlot = table.AddEntity(MakeNormalTarget(110.0f, 100.0f, TYPEID_PLAYER, 2004u));
    table.AddHotFlag(stealthSlot, HOT_HAS_STEALTH);
    EXPECT_FALSE(table.CanQuickReject(stealthSlot, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(stealthSlot, normalObs));
    table.UpdatePosition(stealthSlot, 300.0f, 100.0f, 0.0f, 0.0f);
    EXPECT_TRUE(table.CanQuickReject(stealthSlot, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(stealthSlot, normalObs));

    uint32 const invisSlot = table.AddEntity(MakeNormalTarget(110.0f, 100.0f, TYPEID_UNIT, 2005u));
    table.AddHotFlag(invisSlot, HOT_HAS_INVIS);
    EXPECT_FALSE(table.CanQuickReject(invisSlot, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(invisSlot, normalObs));

    // 7: Vehicle base passenger & summoner-only fall back to slow path in range
    uint32 const vehiclePassenger = table.AddEntity(MakeNormalTarget(110.0f, 100.0f, TYPEID_UNIT, 2006u));
    table.AddHotFlag(vehiclePassenger, HOT_HAS_VEHICLE_BASE);
    table.SetVehicleBaseSlot(vehiclePassenger, static_cast<int32>(nearUnit));
    EXPECT_FALSE(table.CanQuickReject(vehiclePassenger, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(vehiclePassenger, normalObs));

    uint32 const summonerOnly = table.AddEntity(MakeNormalTarget(110.0f, 100.0f, TYPEID_UNIT, 2007u));
    table.AddHotFlag(summonerOnly, HOT_SUMMONER_ONLY);
    EXPECT_FALSE(table.CanQuickReject(summonerOnly, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(summonerOnly, normalObs));

    // 8: Infinite visibility / overridden visibility must never be quick-rejected by distance
    uint32 const infiniteVis = table.AddEntity(MakeNormalTarget(600.0f, 600.0f, TYPEID_UNIT, 2008u));
    table.AddHotFlag(infiniteVis, HOT_INFINITE_VIS);
    EXPECT_FALSE(table.CanQuickReject(infiniteVis, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(infiniteVis, normalObs));

    uint32 const overriddenVis = table.AddEntity(MakeNormalTarget(300.0f, 100.0f, TYPEID_UNIT, 2009u));
    table.AddHotFlag(overriddenVis, HOT_VIS_OVERRIDDEN);
    EXPECT_FALSE(table.CanQuickReject(overriddenVis, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(overriddenVis, normalObs));

    // 9: Despawned, GM-hidden, spectator are quick-rejected for normal observers, slow-path for GM observers
    uint32 const despawned = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_UNIT, 2010u));
    table.AddHotFlag(despawned, HOT_IS_DESPAWNED);
    EXPECT_TRUE(table.CanQuickReject(despawned, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(despawned, normalObs));

    HotObserverContext gmObs = normalObs;
    gmObs.IsNormalObserver = false;
    EXPECT_FALSE(table.CanQuickReject(despawned, gmObs));
    EXPECT_FALSE(table.CanQuickAccept(despawned, gmObs));

    uint32 const gmHidden = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_UNIT, 2011u));
    table.AddHotFlag(gmHidden, HOT_HAS_GM_VIS);
    EXPECT_TRUE(table.CanQuickReject(gmHidden, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(gmHidden, normalObs));

    uint32 const spectator = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_PLAYER, 2012u));
    table.AddHotFlag(spectator, HOT_IS_SPECTATOR);
    EXPECT_TRUE(table.CanQuickReject(spectator, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(spectator, normalObs));

    // 10: Ghost-only non-player is rejected, ghost-only player goes to slow path (groupmate visibility)
    uint32 const spiritHealer = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_UNIT, 2013u));
    table.AddHotFlag(spiritHealer, HOT_GHOST_ONLY);
    EXPECT_TRUE(table.CanQuickReject(spiritHealer, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(spiritHealer, normalObs));

    uint32 const ghostPlayer = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_PLAYER, 2014u));
    table.AddHotFlag(ghostPlayer, HOT_GHOST_ONLY);
    EXPECT_FALSE(table.CanQuickReject(ghostPlayer, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(ghostPlayer, normalObs));

    // 11: Never-visible is always rejected even for non-normal observers; always-visible falls back
    uint32 const neverVis = table.AddEntity(MakeNormalTarget(105.0f, 100.0f, TYPEID_UNIT, 2015u));
    table.AddHotFlag(neverVis, HOT_IS_NEVER_VISIBLE);
    EXPECT_TRUE(table.CanQuickReject(neverVis, normalObs));
    EXPECT_TRUE(table.CanQuickReject(neverVis, gmObs));
    EXPECT_FALSE(table.CanQuickAccept(neverVis, normalObs));

    uint32 const alwaysVis = table.AddEntity(MakeNormalTarget(500.0f, 500.0f, TYPEID_UNIT, 2016u));
    table.AddHotFlag(alwaysVis, HOT_IS_ALWAYS_VISIBLE);
    EXPECT_FALSE(table.CanQuickReject(alwaysVis, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(alwaysVis, normalObs));

    // 12: GameObject uses OBB in slow path: never quick-accepted and NEVER quick-rejected by Euclidean distance
    uint32 const goSlot = table.AddEntity(MakeNormalTarget(110.0f, 100.0f, TYPEID_GAMEOBJECT, 2017u));
    EXPECT_FALSE(table.CanQuickReject(goSlot, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(goSlot, normalObs));
    table.UpdatePosition(goSlot, 300.0f, 100.0f, 0.0f, 0.0f);
    EXPECT_FALSE(table.CanQuickReject(goSlot, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(goSlot, normalObs));
    // Still quick-rejected for non-distance reasons (phase mismatch)
    table.SetPhaseMask(goSlot, 0x2u);
    EXPECT_TRUE(table.CanQuickReject(goSlot, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(goSlot, normalObs));

    // 13: Out-of-bounds slot is always rejected and never accepted
    EXPECT_TRUE(table.CanQuickReject(99999u, normalObs));
    EXPECT_FALSE(table.CanQuickAccept(99999u, normalObs));

    // Global mutual-exclusion invariant across all slots
    for (uint32 slot = 0; slot < table.Size(); ++slot)
    {
        EXPECT_FALSE(table.CanQuickReject(slot, normalObs) && table.CanQuickAccept(slot, normalObs));
        EXPECT_FALSE(table.CanQuickReject(slot, wgObs) && table.CanQuickAccept(slot, wgObs));
        EXPECT_FALSE(table.CanQuickReject(slot, gmObs) && table.CanQuickAccept(slot, gmObs));
    }
}
