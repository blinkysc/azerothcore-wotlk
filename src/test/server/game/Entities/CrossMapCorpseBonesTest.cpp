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

// Game headers first: IntegrationTestFixture.h has using namespace testing, whose Field and Optional clash with them
#include "Corpse.h"
#include "DatabaseEnv.h"
#include "DBCEnums.h"
#include "DBCStores.h"
#include "DBCStructure.h"
#include "Define.h"
#include "GridDefines.h"
#include "Map.h"
#include "MapInstanced.h"
#include "MapMgr.h"
#include "MovementGenerator.h"
#include "ObjectGuid.h"
#include "Position.h"
#include "PreparedStatement.h"
#include "SharedDefines.h"
#include "SQLOperation.h"
#include "Transaction.h"
#include "UpdateFields.h"
#include "WorldConfig.h"
#include "IntegrationTestFixture.h"
#include "TestMap.h"
#include "TestPlayer.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include <algorithm>
#include <memory>
#include <unordered_set>
#include <variant>
#include <vector>

namespace
{
constexpr uint32 TEST_MODEL_ID       = 98501;
constexpr uint32 TEST_DUNGEON_MAP_ID = 9850;
constexpr uint32 INSTANCE_ID_A       = 10;
constexpr uint32 INSTANCE_ID_B       = 11;
constexpr float CORPSE_X             = 100.0f;
constexpr float CORPSE_Y             = 100.0f;

class TestDungeonMap : public Map
{
public:
    TestDungeonMap(uint32 mapId, uint32 instanceId, Map* parent)
        : Map(mapId, instanceId, DUNGEON_DIFFICULTY_NORMAL, parent) { }
};

class CrossMapCorpseBonesTest : public IntegrationTestFixture
{
protected:
    static void SetUpTestSuite()
    {
        if (!sMovementGeneratorRegistry->HasItem(IDLE_MOTION_TYPE))
            (new IdleMovementFactory())->RegisterSelf();

        auto* modelData = new CreatureModelDataEntry{};
        modelData->Id = TEST_MODEL_ID;
        modelData->CollisionHeight = 2.0f;
        sCreatureModelDataStore.SetEntry(TEST_MODEL_ID, modelData);

        auto* displayInfo = new CreatureDisplayInfoEntry{};
        displayInfo->Displayid = TEST_MODEL_ID;
        displayInfo->ModelId = TEST_MODEL_ID;
        displayInfo->scale = 1.0f;
        sCreatureDisplayInfoStore.SetEntry(TEST_MODEL_ID, displayInfo);

        auto* dungeonMap = new MapEntry{};
        dungeonMap->MapID = TEST_DUNGEON_MAP_ID;
        dungeonMap->map_type = MAP_INSTANCE;
        dungeonMap->entrance_map = -1;
        sMapStore.SetEntry(TEST_DUNGEON_MAP_ID, dungeonMap);
    }

    static void TearDownTestSuite()
    {
        sMapStore.SetEntry(TEST_DUNGEON_MAP_ID, nullptr);
        sCreatureDisplayInfoStore.SetEntry(TEST_MODEL_ID, nullptr);
        sCreatureModelDataStore.SetEntry(TEST_MODEL_ID, nullptr);
    }

    void SetUp() override
    {
        IntegrationTestFixture::SetUp();

        CharacterDatabase.InitPreparedStatementSizesForTest(MAX_CHARACTERDATABASE_STATEMENTS, 32);
        ON_CALL(*GetWorldMock(), getBoolConfig(CONFIG_DEATH_BONES_WORLD)).WillByDefault(Return(true));

        _dungeonBase = sMapMgr->CreateBaseMap(TEST_DUNGEON_MAP_ID)->ToMapInstanced();
        InstanceA = AddDungeonCopy(INSTANCE_ID_A);
        InstanceB = AddDungeonCopy(INSTANCE_ID_B);

        Victim = CreatePlayer(9851, "CrossMapVictim");
        Other = CreatePlayer(9852, "CrossMapOther");
    }

    void TearDown() override
    {
        MovePlayerToMap(Victim, GetTestMap());
        MovePlayerToMap(Other, GetTestMap());

        for (auto& instance : _instances)
            instance->UnloadAll();

        if (_dungeonBase)
            _dungeonBase->GetInstancedMaps().clear();

        _instances.clear();
        InstanceA = nullptr;
        InstanceB = nullptr;
        _dungeonBase = nullptr;

        sMapMgr->UnloadAll();
        DrainDbQueue();

        IntegrationTestFixture::TearDown();
    }

    TestDungeonMap* AddDungeonCopy(uint32 instanceId)
    {
        _instances.push_back(std::make_unique<TestDungeonMap>(TEST_DUNGEON_MAP_ID, instanceId, _dungeonBase));
        TestDungeonMap* map = _instances.back().get();
        map->LoadGrid(CORPSE_X, CORPSE_Y);
        _dungeonBase->GetInstancedMaps()[instanceId] = map;
        return map;
    }

    TestPlayer* CreatePlayer(ObjectGuid::LowType guidLow, char const* name)
    {
        TestPlayer* player = CreateTestPlayer(guidLow, name);
        player->SetRaceForTest(RACE_HUMAN);
        player->setTeamId(TEAM_ALLIANCE);
        player->SetDisplayId(TEST_MODEL_ID);
        player->SetNativeDisplayId(TEST_MODEL_ID);
        player->SetMaxHealth(1000);
        player->SetHealth(1000);
        player->SetLevel(80);
        player->Relocate(CORPSE_X, CORPSE_Y, 0.0f, 0.0f);
        return player;
    }

    static void MovePlayerToMap(TestPlayer* player, Map* map)
    {
        if (!player || !map)
            return;

        if (player->IsInWorld())
            player->RemoveFromWorld();

        player->ResetMap();
        player->SetMap(map);
        player->WorldRelocate(WorldLocation(map->GetId(), CORPSE_X, CORPSE_Y, 0.0f, 0.0f));
    }

    static Corpse* CreateCorpseOn(TestPlayer* player, Map* map)
    {
        MovePlayerToMap(player, map);
        Corpse* corpse = player->CreateCorpse();
        if (corpse)
            map->AddToMap(corpse);

        return corpse;
    }

    static std::vector<Corpse*> FindBonesFor(Map const* map, ObjectGuid ownerGuid)
    {
        std::vector<Corpse*> out;
        GridCoord const grid = Acore::ComputeGridCoord(CORPSE_X, CORPSE_Y);
        if (std::unordered_set<Corpse*> const* corpses = map->GetCorpsesInGrid(grid.GetId()))
            for (Corpse* corpse : *corpses)
                if (corpse->GetOwnerGUID() == ownerGuid && corpse->GetType() == CORPSE_BONES)
                    out.push_back(corpse);

        return out;
    }

    static std::vector<uint32> PopQueuedStatementIndices()
    {
        std::vector<uint32> indices;
        while (SQLOperation* op = CharacterDatabase.PopQueuedOperationForTest())
        {
            std::unique_ptr<SQLOperation> owned(op);
            if (auto* txTask = dynamic_cast<TransactionTask*>(owned.get()))
                if (TransactionBase const* tx = txTask->GetTransactionForTest())
                    for (SQLElementData const& elem : tx->GetQueriesForTest())
                        if (elem.type == SQL_ELEMENT_PREPARED)
                            if (auto const* stmtPtr = std::get_if<PreparedStatementBase*>(&elem.element))
                                if (*stmtPtr)
                                    indices.push_back((*stmtPtr)->GetIndex());
        }
        return indices;
    }

    static bool HasStatement(std::vector<uint32> const& indices, uint32 target)
    {
        for (uint32 idx : indices)
            if (idx == target)
                return true;

        return false;
    }

    static void DrainDbQueue()
    {
        while (SQLOperation* op = CharacterDatabase.PopQueuedOperationForTest())
            delete op;
    }

    TestDungeonMap* InstanceA = nullptr;
    TestDungeonMap* InstanceB = nullptr;
    TestPlayer* Victim = nullptr;
    TestPlayer* Other = nullptr;

private:
    MapInstanced* _dungeonBase = nullptr;
    std::vector<std::unique_ptr<TestDungeonMap>> _instances;
};
}

TEST_F(CrossMapCorpseBonesTest, CrossMapSpawnCorpseBonesConvertsOnlyMatchingInstanceAndHonorsFlags)
{
    ASSERT_NE(CreateCorpseOn(Victim, InstanceA), nullptr);
    Corpse* otherCorpse = CreateCorpseOn(Other, InstanceB);
    ASSERT_NE(otherCorpse, nullptr);

    // Ghost revives outside the dungeon (map 0): only the copy holding this player's corpse converts to bones
    MovePlayerToMap(Victim, GetTestMap());
    DrainDbQueue();
    Victim->SpawnCorpseBones();
    sMapMgr->Update(0);

    EXPECT_EQ(InstanceA->GetCorpseByPlayer(Victim->GetGUID()), nullptr);
    std::vector<Corpse*> const bones = FindBonesFor(InstanceA, Victim->GetGUID());
    ASSERT_EQ(bones.size(), 1u);
    EXPECT_TRUE(bones[0]->HasFlag(CORPSE_FIELD_FLAGS, CORPSE_FLAG_BONES));
    EXPECT_EQ(InstanceB->GetCorpseByPlayer(Other->GetGUID()), otherCorpse);
    EXPECT_FALSE(Victim->HasCorpse());

    std::vector<uint32> const defaultStmts = PopQueuedStatementIndices();
    EXPECT_EQ(std::count(defaultStmts.begin(), defaultStmts.end(), uint32(CHAR_DEL_CORPSE)), 1);
    EXPECT_TRUE(HasStatement(defaultStmts, CHAR_UPD_CHAR_REMOVE_GHOST));

    // Clean up bones before checking leaveBones = false and triggerSave = false
    InstanceA->RemoveCorpse(bones[0]);
    delete bones[0];

    // leaveBones = false removes the corpse on the other map without leaving bones and still clears the ghost flag
    ASSERT_NE(CreateCorpseOn(Victim, InstanceA), nullptr);
    MovePlayerToMap(Victim, GetTestMap());
    DrainDbQueue();
    Victim->SpawnCorpseBones(true, false);
    sMapMgr->Update(0);

    EXPECT_EQ(InstanceA->GetCorpseByPlayer(Victim->GetGUID()), nullptr);
    EXPECT_TRUE(FindBonesFor(InstanceA, Victim->GetGUID()).empty());
    std::vector<uint32> const noBonesStmts = PopQueuedStatementIndices();
    EXPECT_TRUE(HasStatement(noBonesStmts, CHAR_DEL_CORPSE));
    EXPECT_TRUE(HasStatement(noBonesStmts, CHAR_UPD_CHAR_REMOVE_GHOST));

    // triggerSave = false converts the corpse on the other map and deletes its DB row without clearing the ghost flag
    ASSERT_NE(CreateCorpseOn(Victim, InstanceA), nullptr);
    MovePlayerToMap(Victim, GetTestMap());
    DrainDbQueue();
    Victim->SpawnCorpseBones(false, true);
    sMapMgr->Update(0);

    EXPECT_EQ(InstanceA->GetCorpseByPlayer(Victim->GetGUID()), nullptr);
    EXPECT_EQ(FindBonesFor(InstanceA, Victim->GetGUID()).size(), 1u);
    std::vector<uint32> const noSaveStmts = PopQueuedStatementIndices();
    EXPECT_TRUE(HasStatement(noSaveStmts, CHAR_DEL_CORPSE));
    EXPECT_FALSE(HasStatement(noSaveStmts, CHAR_UPD_CHAR_REMOVE_GHOST));
}

TEST_F(CrossMapCorpseBonesTest, RevivalInOtherCopyOfDungeonLeavesBones)
{
    ASSERT_NE(CreateCorpseOn(Victim, InstanceA), nullptr);

    MovePlayerToMap(Victim, InstanceB);
    Victim->SpawnCorpseBones();
    sMapMgr->Update(0);

    EXPECT_EQ(InstanceA->GetCorpseByPlayer(Victim->GetGUID()), nullptr);
    EXPECT_EQ(FindBonesFor(InstanceA, Victim->GetGUID()).size(), 1u);
    EXPECT_FALSE(Victim->HasCorpse());
}
