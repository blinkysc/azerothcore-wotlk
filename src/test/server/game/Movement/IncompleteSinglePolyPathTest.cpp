/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation; either version 2 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// Game headers before IntegrationTestFixture.h (which pulls in using namespace testing).
#include "CombatManager.h"
#include "Common.h"
#include "Creature.h"
#include "DBCStore.h"
#include "DBCStores.h"
#include "DBCStructure.h"
#include "Define.h"
#include "DetourAlloc.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshBuilder.h"
#include "GameObjectModel.h"
#include "IWorld.h"
#include "MMapMgr.h"
#include "MapCollisionData.h"
#include "MapDefines.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "PathGenerator.h"
#include "Player.h"
#include "Random.h"
#include "SharedDefines.h"
#include "TargetedMovementGenerator.h"
#include "Unit.h"
#include "UnitDefines.h"
#include "UpdateFields.h"
#include "VMapDefinitions.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldModel.h"
#include "WorldSession.h"
#include "IntegrationTestFixture.h"
#include "TestCreature.h"
#include "TestMap.h"
#include "TestPlayer.h"
#include "WorldMock.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include <G3D/AABox.h>
#include <G3D/Vector3.h>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace
{
    constexpr uint32 TEST_DISPLAY_ID = 99212;
    constexpr uint32 GATE_DISPLAY_ID = 99213;

    void EnsureTestModelAndFactionData()
    {
        if (!sCreatureModelDataStore.LookupEntry(TEST_DISPLAY_ID))
        {
            auto* model = new CreatureModelDataEntry{};
            model->Id = TEST_DISPLAY_ID;
            model->Scale = 1.0f;
            model->CollisionWidth = 1.0f;
            model->CollisionHeight = 2.0f;
            sCreatureModelDataStore.SetEntry(TEST_DISPLAY_ID, model);

            auto* display = new CreatureDisplayInfoEntry{};
            display->Displayid = TEST_DISPLAY_ID;
            display->ModelId = TEST_DISPLAY_ID;
            display->scale = 1.0f;
            sCreatureDisplayInfoStore.SetEntry(TEST_DISPLAY_ID, display);
        }

        if (!sFactionTemplateStore.LookupEntry(TEST_FACTION_HOSTILE_TO_MONSTERS))
        {
            auto* f1 = new FactionTemplateEntry();
            std::memset(f1, 0, sizeof(FactionTemplateEntry));
            f1->ID = TEST_FACTION_HOSTILE_TO_MONSTERS;
            f1->faction = TEST_FACTION_HOSTILE_TO_MONSTERS;
            f1->ourMask = 0x1;
            f1->friendlyMask = 0x1;
            f1->hostileMask = 0x8;
            sFactionTemplateStore.SetEntry(TEST_FACTION_HOSTILE_TO_MONSTERS, f1);
        }

        if (!sFactionTemplateStore.LookupEntry(TEST_FACTION_HOSTILE_TO_ALL))
        {
            auto* f2 = new FactionTemplateEntry();
            std::memset(f2, 0, sizeof(FactionTemplateEntry));
            f2->ID = TEST_FACTION_HOSTILE_TO_ALL;
            f2->faction = TEST_FACTION_HOSTILE_TO_ALL;
            f2->ourMask = 0x8;
            f2->friendlyMask = 0x0;
            f2->hostileMask = 0x1;
            sFactionTemplateStore.SetEntry(TEST_FACTION_HOSTILE_TO_ALL, f2);
        }
    }

    // Thin gate across the narrow gap on lane 2 (X=21.8, Y in [20, 60]); blocks the line of sight while closed.
    class GateOwner : public GameObjectModelOwnerBase
    {
    public:
        explicit GateOwner(bool const& closed) : _closed(closed) { }

        bool IsSpawned() const override { return _closed; }
        uint32 GetDisplayId() const override { return GATE_DISPLAY_ID; }
        uint32 GetPhaseMask() const override { return 1; }
        G3D::Vector3 GetPosition() const override { return G3D::Vector3(21.8f, 40.0f, 0.0f); }
        float GetOrientation() const override { return 0.0f; }
        float GetScale() const override { return 1.0f; }
        void DebugVisualizeCorner(G3D::Vector3 const& /*corner*/) const override { }

    private:
        bool const& _closed;
    };

    template <typename T>
    void WriteBinary(std::ofstream& file, T const& value)
    {
        file.write(reinterpret_cast<char const*>(&value), sizeof(value));
    }

    GameObjectModel* CreateGateModel(bool const& closed)
    {
        std::filesystem::path const dataPath = std::filesystem::temp_directory_path() /
            ("ac_path_gate_" + std::to_string(rand32()));
        std::filesystem::create_directories(dataPath / "vmaps");

        G3D::AABox const bound(G3D::Vector3(-0.1f, -20.0f, -10.0f), G3D::Vector3(0.1f, 20.0f, 20.0f));
        std::vector<G3D::Vector3> vertices =
        {
            { 0.0f, -20.0f, -10.0f }, { 0.0f, 20.0f, -10.0f },
            { 0.0f, 20.0f, 20.0f }, { 0.0f, -20.0f, 20.0f }
        };
        std::vector<VMAP::MeshTriangle> triangles = { { 0, 1, 2 }, { 0, 2, 3 } };
        std::vector<VMAP::GroupModel> groups;
        groups.emplace_back(0, 0, bound);
        groups.back().setMeshData(vertices, triangles);
        VMAP::WorldModel world;
        world.setGroupModels(groups);
        world.writeFile((dataPath / "vmaps" / "gate.wmo.vmo").string());

        std::string const name = "gate.wmo";
        uint32 const nameLength = static_cast<uint32>(name.size());
        uint8 const isWmo = 1;
        std::ofstream list(dataPath / "vmaps" / VMAP::GAMEOBJECT_MODELS, std::ios::binary);
        list.write(VMAP::VMAP_MAGIC, 8);
        WriteBinary(list, GATE_DISPLAY_ID);
        WriteBinary(list, isWmo);
        WriteBinary(list, nameLength);
        list.write(name.data(), nameLength);
        WriteBinary(list, bound.low());
        WriteBinary(list, bound.high());
        list.close();

        std::string const root = dataPath.string() + "/";
        LoadGameObjectModelList(root);
        GameObjectModel* model = GameObjectModel::Create(std::make_unique<GateOwner>(closed), root);
        std::error_code ec;
        std::filesystem::remove_all(dataPath, ec);
        return model;
    }

    // Build two isolated test lanes on Z=0 (WoW (x, y, z) maps to Detour (y, z, x)):
    //   Lane 1 (Y=[0,20]):  poly 0 X=[0,10] <-> poly 1 X=[10,20], 10 yd gap, poly 2 X=[30,40].
    //   Lane 2 (Y=[30,50]): poly 3 X=[10,20], 2 yd gap, poly 4 X=[22,30] (melee-reachable across gap).
    bool WriteDisconnectedGapMMap(std::filesystem::path const& root)
    {
        std::filesystem::create_directories(root / "mmaps");

        dtNavMeshParams navParams{};
        navParams.orig[0] = 0.0f;
        navParams.orig[1] = -5.0f;
        navParams.orig[2] = 0.0f;
        navParams.tileWidth = 100.0f;
        navParams.tileHeight = 100.0f;
        navParams.maxTiles = 4;
        navParams.maxPolys = 64;

        std::ofstream mapFile(root / "mmaps" / "000.mmap", std::ios::binary);
        if (!mapFile)
            return false;

        mapFile.write(reinterpret_cast<char const*>(&navParams), sizeof(navParams));
        mapFile.close();

        constexpr int POLY_COUNT = 5;
        constexpr int VERT_COUNT = 18;
        constexpr int NVP = 4;
        constexpr unsigned short MESH_NULL_IDX = 0xffff;

        std::array<unsigned short, VERT_COUNT * 3> verts =
        {{
            // Lane 1: Y in [0, 20]
            0, 5, 0,   20, 5, 0,
            0, 5, 10,  20, 5, 10,
            0, 5, 20,  20, 5, 20,
            0, 5, 30,  20, 5, 30,
            0, 5, 40,  20, 5, 40,
            // Lane 2: Y in [30, 50]
            30, 5, 10, 50, 5, 10,
            30, 5, 20, 50, 5, 20,
            30, 5, 22, 50, 5, 22,
            30, 5, 30, 50, 5, 30
        }};

        std::array<unsigned short, POLY_COUNT * 2 * NVP> polys =
        {{
            0,  2,  3,  1,  MESH_NULL_IDX, 1,             MESH_NULL_IDX, MESH_NULL_IDX,
            2,  4,  5,  3,  MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX, 0,
            6,  8,  9,  7,  MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX,
            10, 12, 13, 11, MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX,
            14, 16, 17, 15, MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX, MESH_NULL_IDX
        }};

        std::array<unsigned short, POLY_COUNT> polyFlags =
            {{ NAV_GROUND, NAV_GROUND, NAV_GROUND, NAV_GROUND, NAV_GROUND }};
        std::array<unsigned char, POLY_COUNT> polyAreas = {{ 1, 1, 1, 1, 1 }};

        dtNavMeshCreateParams params{};
        params.verts = verts.data();
        params.vertCount = VERT_COUNT;
        params.polys = polys.data();
        params.polyFlags = polyFlags.data();
        params.polyAreas = polyAreas.data();
        params.polyCount = POLY_COUNT;
        params.nvp = NVP;
        params.tileX = 0;
        params.tileY = 0;
        params.tileLayer = 0;
        params.bmin[0] = 0.0f;
        params.bmin[1] = -5.0f;
        params.bmin[2] = 0.0f;
        params.bmax[0] = 100.0f;
        params.bmax[1] = 10.0f;
        params.bmax[2] = 100.0f;
        params.walkableHeight = 2.0f;
        params.walkableRadius = 0.5f;
        params.walkableClimb = 1.0f;
        params.cs = 1.0f;
        params.ch = 1.0f;
        params.buildBvTree = true;

        unsigned char* navData = nullptr;
        int navDataSize = 0;
        if (!dtCreateNavMeshData(&params, &navData, &navDataSize))
            return false;

        MmapTileHeader header{};
        header.size = static_cast<uint32>(navDataSize);

        std::ofstream tileFile(root / "mmaps" / "0000000.mmtile", std::ios::binary);
        if (!tileFile)
        {
            dtFree(navData);
            return false;
        }

        tileFile.write(reinterpret_cast<char const*>(&header), sizeof(header));
        tileFile.write(reinterpret_cast<char const*>(navData), navDataSize);
        tileFile.close();
        dtFree(navData);
        return true;
    }

    class IncompleteSinglePolyPathTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            TestMap::EnsureDBC();
            EnsureTestModelAndFactionData();

            _dataDir = std::filesystem::temp_directory_path() /
                ("ac_path_gap_" + std::to_string(rand32()));
            ASSERT_TRUE(WriteDisconnectedGapMMap(_dataDir));
            _dataPathStr = _dataDir.string() + "/";

            _originalWorld = sWorld.release();
            _worldMock = new NiceMock<WorldMock>();
            sWorld.reset(_worldMock);

            static std::string emptyString;
            ON_CALL(*_worldMock, GetDataPath()).WillByDefault(ReturnRef(_dataPathStr));
            ON_CALL(*_worldMock, GetRealmName()).WillByDefault(ReturnRef(emptyString));
            ON_CALL(*_worldMock, GetDefaultDbcLocale()).WillByDefault(Return(LOCALE_enUS));
            ON_CALL(*_worldMock, getBoolConfig(_)).WillByDefault(Return(false));
            ON_CALL(*_worldMock, getBoolConfig(CONFIG_ENABLE_MMAPS)).WillByDefault(Return(true));
            ON_CALL(*_worldMock, getBoolConfig(CONFIG_CHECK_GOBJECT_LOS)).WillByDefault(Return(true));
            ON_CALL(*_worldMock, getIntConfig(_)).WillByDefault(Return(0));
            ON_CALL(*_worldMock, getFloatConfig(_)).WillByDefault(Return(0.0f));
            ON_CALL(*_worldMock, getFloatConfig(AnyRate())).WillByDefault(Return(1.0f));
            ON_CALL(*_worldMock, GetPlayerSecurityLimit()).WillByDefault(Return(SEC_PLAYER));

            _map = std::make_unique<TestMap>();
            ASSERT_NE(_map->GetMapCollisionData().GetMMapData().GetNavMesh(), nullptr);
            ASSERT_EQ(_map->GetMapCollisionData().LoadMMapTile(0, 0), MMAP::MMAP_LOAD_RESULT_OK);

            _gate.reset(CreateGateModel(_gateClosed));
            ASSERT_TRUE(_gate);
            _map->InsertGameObjectModel(*_gate);

            _unit = CreateCreature(21, 12349, TEST_FACTION_HOSTILE_TO_ALL);
            _unit->Relocate(5.0f, 10.0f, 0.0f, 0.0f);
        }

        void TearDown() override
        {
            _chase.reset();
            if (_unit)
                _unit->AttackStop();

            for (TestCreature* creature : _creatures)
            {
                creature->AttackStop();
                _map->GetObjectsStore().Remove<Creature>(creature->GetGUID());
                if (creature->IsInWorld())
                    creature->RemoveFromWorld();

                delete creature;
            }
            _creatures.clear();

            for (TestPlayer* player : _players)
            {
                ObjectAccessor::RemoveObject<Player>(player);
                if (player->IsInWorld())
                    player->RemoveFromWorld();
            }
            _players.clear();

            if (_gate && _map)
                _map->RemoveGameObjectModel(*_gate);

            _gate.reset();
            _map.reset();

            if (_worldMock)
            {
                IWorld* currentWorld = sWorld.release();
                delete currentWorld;
                _worldMock = nullptr;
                sWorld.reset(_originalWorld);
                _originalWorld = nullptr;
            }

            std::error_code ec;
            std::filesystem::remove_all(_dataDir, ec);
        }

        TestCreature* CreateCreature(ObjectGuid::LowType guidLow, uint32 entry, uint32 factionId)
        {
            auto* creature = new TestCreature();
            creature->ForceInitValues(guidLow, entry);
            creature->SetTestMap(_map.get());
            creature->SetInWorld(true);
            creature->SetAlive(true);
            creature->SetPhase(1);
            creature->SetFaction(factionId);
            creature->SetLevel(80);
            creature->SetMaxHealth(10000);
            creature->SetHealth(10000);
            creature->SetNativeDisplayId(TEST_DISPLAY_ID);
            creature->SetFloatValue(UNIT_FIELD_COMBATREACH, DEFAULT_COMBAT_REACH);
            creature->SetIsCombatDisallowed(false);
            creature->InitializeThreatManager();
            _map->GetObjectsStore().Insert<Creature>(creature->GetGUID(), creature);
            _creatures.push_back(creature);
            return creature;
        }

        TestPlayer* CreatePlayer(ObjectGuid::LowType guidLow, std::string const& name)
        {
            auto* session = new WorldSession(guidLow, std::string(name), 0, nullptr, SEC_PLAYER,
                EXPANSION_WRATH_OF_THE_LICH_KING, 0, LOCALE_enUS, 0, false, false, 0);
            session->InitRBACDataForTest();

            auto* player = new TestPlayer(session);
            player->ForceInitValues(guidLow);
            session->SetPlayer(player);
            player->SetSession(session);
            player->SetMap(_map.get());
            player->AddToWorld();
            player->SetUnitFlag(UNIT_FLAG_PLAYER_CONTROLLED);
            player->SetDisplayId(TEST_DISPLAY_ID);
            player->SetNativeDisplayId(TEST_DISPLAY_ID);
            player->SetFloatValue(UNIT_FIELD_COMBATREACH, DEFAULT_COMBAT_REACH);
            player->SetFaction(TEST_FACTION_HOSTILE_TO_MONSTERS);
            player->SetMaxHealth(10000);
            player->SetHealth(10000);
            player->setDeathState(DeathState::Alive);
            ObjectAccessor::AddObject<Player>(player);
            _players.push_back(player);
            return player;
        }

        void StartChase(TestCreature* chaser, Unit* target)
        {
            ASSERT_TRUE(chaser->Attack(target, false));
            ASSERT_EQ(chaser->GetVictim(), target);
            _chase = std::make_unique<ChaseMovementGenerator<Creature>>(target);
            _chase->DoInitialize(chaser);
        }

        bool _gateClosed = false;
        std::filesystem::path _dataDir;
        std::string _dataPathStr;
        IWorld* _originalWorld = nullptr;
        NiceMock<WorldMock>* _worldMock = nullptr;
        std::unique_ptr<TestMap> _map;
        std::unique_ptr<GameObjectModel> _gate;
        TestCreature* _unit = nullptr;
        std::vector<TestCreature*> _creatures;
        std::vector<TestPlayer*> _players;
        std::unique_ptr<ChaseMovementGenerator<Creature>> _chase;
    };
}

TEST_F(IncompleteSinglePolyPathTest, SmoothPathAtObstacleEdgeDoesNotCross)
{
    PathGenerator path(_unit);

    // Start directly on the obstacle edge (X=20) aiming across the gap to X=35.
    // findPath returns a 1-poly partial path and FindSmoothPath returns 1 point;
    // BuildPointPath must not append the unclamped target on the far side.
    ASSERT_TRUE(path.CalculatePath(20.0f, 10.0f, 0.0f, 35.0f, 10.0f, 0.0f, false));
    EXPECT_TRUE((path.GetPathType() & PATHFIND_NOPATH) != 0);
}

TEST_F(IncompleteSinglePolyPathTest, SmoothPathInsideLastPolyStopsAtEdge)
{
    PathGenerator path(_unit);

    // Start 2 yd behind the obstacle edge inside the closest reachable poly (X=18 -> X=35).
    // FindSmoothPath must clamp the target onto the poly boundary (X=20) instead of crossing the gap.
    ASSERT_TRUE(path.CalculatePath(18.0f, 10.0f, 0.0f, 35.0f, 10.0f, 0.0f, false));
    EXPECT_EQ(path.GetPathType(), PATHFIND_INCOMPLETE);
    EXPECT_NEAR(path.GetActualEndPosition().x, 20.0f, 0.1f);
    for (G3D::Vector3 const& pt : path.GetPath())
        EXPECT_LE(pt.x, 20.05f);
}

TEST_F(IncompleteSinglePolyPathTest, StraightPathAtObstacleEdgeDoesNotCross)
{
    PathGenerator path(_unit);
    path.SetUseStraightPath(true);

    // Same 1-poly partial path at the obstacle edge with straight-path mode enabled.
    ASSERT_TRUE(path.CalculatePath(20.0f, 10.0f, 0.0f, 35.0f, 10.0f, 0.0f, false));
    EXPECT_TRUE((path.GetPathType() & PATHFIND_NOPATH) != 0);
}

TEST_F(IncompleteSinglePolyPathTest, RepathFromIncompleteArrivalDoesNotCross)
{
    PathGenerator path(_unit);

    // First path walks from poly 0 to the edge of poly 1 (X=20).
    ASSERT_TRUE(path.CalculatePath(5.0f, 10.0f, 0.0f, 35.0f, 10.0f, 0.0f, false));
    ASSERT_EQ(path.GetPathType(), PATHFIND_INCOMPLETE);
    ASSERT_NEAR(path.GetActualEndPosition().x, 20.0f, 0.1f);

    // Repathing from that arrival edge toward the same unreachable target must not cross the gap.
    G3D::Vector3 const edgePos = path.GetActualEndPosition();
    ASSERT_TRUE(path.CalculatePath(edgePos.x, edgePos.y, edgePos.z, 35.0f, 10.0f, 0.0f, false));
    EXPECT_TRUE((path.GetPathType() & PATHFIND_NOPATH) != 0);
}

TEST_F(IncompleteSinglePolyPathTest, FailedPathInMeleeRangeAndSightStopsEvadeTimer)
{
    // Target stands 4.5 yd across the 2 yd gap in sight (outside maxTarget=3.5, inside meleeRange=5.0).
    TestPlayer* player = CreatePlayer(101, "EdgePlayer");
    _unit->Relocate(20.0f, 40.0f, 0.0f, 0.0f);
    player->Relocate(24.5f, 40.0f, 0.0f, 0.0f);
    ASSERT_TRUE(_unit->IsWithinLOSInMap(player));

    StartChase(_unit, player);
    _unit->SetCannotReachTarget(player->GetGUID());
    ASSERT_TRUE(_unit->CanNotReachTarget());
    ASSERT_TRUE(_unit->GetCombatManager().IsInEvadeMode());

    ASSERT_TRUE(_chase->DoUpdate(_unit, 100));
    EXPECT_TRUE(_unit->movespline->Finalized());
    EXPECT_FALSE(_unit->CanNotReachTarget());
    EXPECT_FALSE(_unit->GetCombatManager().IsInEvadeMode());
}

TEST_F(IncompleteSinglePolyPathTest, PetWithFailedPathInMeleeRangeAndSightKeepsAttacking)
{
    // Player-controlled pet at the edge, 4.5 yd from a hostile NPC across the gap in sight.
    TestCreature* pet = CreateCreature(22, 12350, TEST_FACTION_HOSTILE_TO_MONSTERS);
    pet->SetControlledByPlayer(true);
    TestCreature* npcTarget = CreateCreature(23, 12351, TEST_FACTION_HOSTILE_TO_ALL);
    pet->Relocate(20.0f, 40.0f, 0.0f, 0.0f);
    npcTarget->Relocate(24.5f, 40.0f, 0.0f, 0.0f);
    ASSERT_TRUE(pet->IsWithinLOSInMap(npcTarget));

    StartChase(pet, npcTarget);
    ASSERT_TRUE(_chase->DoUpdate(pet, 100));
    EXPECT_EQ(pet->GetVictim(), npcTarget);
    EXPECT_FALSE(pet->CanNotReachTarget());
}

TEST_F(IncompleteSinglePolyPathTest, ClosedGateInMeleeRangeIsNotCrossed)
{
    // The closed gate blocks the line of sight across the 2 yd gap, so 4.5 yd are not enough to attack.
    _gateClosed = true;
    TestPlayer* player = CreatePlayer(102, "GatePlayer");
    _unit->Relocate(15.0f, 40.0f, 0.0f, 0.0f);
    player->Relocate(24.5f, 40.0f, 0.0f, 0.0f);
    ASSERT_FALSE(_unit->IsWithinLOSInMap(player));

    StartChase(_unit, player);
    ASSERT_TRUE(_chase->DoUpdate(_unit, 100));
    ASSERT_FALSE(_unit->movespline->Finalized());

    // Finish the approach spline at the gate edge (X=20, 4.5 yd from player, still out of sight).
    _unit->movespline->updateState(60000);
    _unit->Relocate(20.0f, 40.0f, 0.0f, 0.0f);
    ASSERT_TRUE(_chase->DoUpdate(_unit, 50));

    // The target moves a little closer: the next path fails at the closed gate, the creature stays there and evades.
    player->Relocate(24.2f, 40.0f, 0.0f, 0.0f);
    ASSERT_TRUE(_chase->DoUpdate(_unit, 400));
    EXPECT_TRUE(_unit->movespline->Finalized());
    EXPECT_TRUE(_unit->CanNotReachTarget());
    EXPECT_TRUE(_unit->GetCombatManager().IsInEvadeMode());
}
