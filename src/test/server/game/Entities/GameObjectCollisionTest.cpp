/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation; either version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program. If not, see <http://www.gnu.org/licenses/>.
 */

// Game headers before IntegrationTestFixture.h: it opens using namespace testing (clashes with Field).
#include "Define.h"
#include "DynamicTree.h"
#include "GameObject.h"
#include "GameObjectData.h"
#include "GameObjectModel.h"
#include "Map.h"
#include "ModelIgnoreFlags.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "SharedDefines.h"
#include "UpdateFields.h"
#include "VMapDefinitions.h"
#include "WorldModel.h"
#include "IntegrationTestFixture.h"
#include <G3D/AABox.h>
#include <G3D/Quat.h>
#include <G3D/Vector3.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace
{
    constexpr uint32 COLLISION_DISPLAY_ID = 4000000201u;
    constexpr uint32 INTACT_WALL_DISPLAY_ID = 4000000202u;
    constexpr uint32 DESTROYED_WALL_DISPLAY_ID = 4000000203u;

    template<typename T>
    void WriteBinary(std::ofstream& file, T const& value)
    {
        file.write(reinterpret_cast<char const*>(&value), sizeof(value));
    }

    class TestCollisionGameObject : public GameObject
    {
    public:
        void InitWithoutAdding(ObjectGuid::LowType guidLow, GameObjectTemplate const* goInfo, Map* map)
        {
            Object::_Create(guidLow, goInfo->entry, HighGuid::GameObject);
            m_goInfo = goInfo;
            Relocate(0.0f, 0.0f, 0.0f, 0.0f);
            SetPhaseMask(1, false);
            SetEntry(goInfo->entry);
            SetGoType(GameobjectTypes(goInfo->type));
            SetGoState(GO_STATE_READY);
            // Seed rotation and scale before SetMap and CreateModel while no model is attached yet.
            SetWorldRotation(G3D::Quat());
            SetObjectScale(1.0f);
            SetUInt32Value(GAMEOBJECT_DISPLAYID, goInfo->displayId);
            SetMap(map);
            m_model = CreateModel();
        }

        void Cleanup()
        {
            if (IsInWorld())
                RemoveFromWorld();
        }
    };

    class GameObjectCollisionTest : public IntegrationTestFixture
    {
    protected:
        void SetUp() override
        {
            IntegrationTestFixture::SetUp();

            std::string const testName = UnitTest::GetInstance()->current_test_info()->name();
            _dataDir = std::filesystem::temp_directory_path() / ("ac_go_collision_test_" + testName);
            _dataPath = _dataDir.generic_string() + "/";
            std::filesystem::create_directories(_dataDir / "vmaps");
            ON_CALL(*GetWorldMock(), GetDataPath()).WillByDefault(ReturnRef(_dataPath));

            WriteModels();
            LoadGameObjectModelList(_dataPath);
        }

        void TearDown() override
        {
            for (auto& go : _objects)
                go->Cleanup();

            _objects.clear();

            auto* goTemplates = const_cast<GameObjectTemplateContainer*>(sObjectMgr->GetGameObjectTemplates());
            for (uint32 entry : _registeredEntries)
                goTemplates->erase(entry);

            _registeredEntries.clear();

            IntegrationTestFixture::TearDown();
            std::filesystem::remove_all(_dataDir);
        }

        TestCollisionGameObject* CreateObject(ObjectGuid::LowType guidLow, uint32 entry, bool addToWorld,
            uint32 displayId = COLLISION_DISPLAY_ID, GameobjectTypes type = GAMEOBJECT_TYPE_GENERIC,
            uint32 destroyedDisplayId = 0)
        {
            auto* goTemplates = const_cast<GameObjectTemplateContainer*>(sObjectMgr->GetGameObjectTemplates());
            GameObjectTemplate& tmpl = (*goTemplates)[entry];
            tmpl = GameObjectTemplate{};
            tmpl.entry = entry;
            tmpl.type = type;
            tmpl.displayId = displayId;
            tmpl.size = 1.0f;
            std::fill(std::begin(tmpl.raw.data), std::end(tmpl.raw.data), 0u);
            if (type == GAMEOBJECT_TYPE_DESTRUCTIBLE_BUILDING)
                tmpl.building.destroyedDisplayId = destroyedDisplayId;

            _registeredEntries.push_back(entry);

            auto go = std::make_unique<TestCollisionGameObject>();
            go->InitWithoutAdding(guidLow, &tmpl, GetTestMap());
            if (addToWorld)
                go->AddToWorld();

            TestCollisionGameObject* ptr = go.get();
            _objects.push_back(std::move(go));
            return ptr;
        }

    private:
        void WriteModelEntry(std::ofstream& list, uint32 displayId, std::string const& name,
            std::vector<G3D::Vector3> verts, std::vector<VMAP::MeshTriangle> tris,
            G3D::AABox const& bound)
        {
            std::vector<VMAP::GroupModel> groups = { VMAP::GroupModel(0, 0, bound) };
            groups.front().setMeshData(verts, tris);
            VMAP::WorldModel model;
            model.setGroupModels(groups);
            ASSERT_TRUE(model.writeFile(_dataPath + "vmaps/" + name + ".vmo"));

            WriteBinary(list, displayId);
            WriteBinary(list, uint8(0));
            WriteBinary(list, uint32(name.size()));
            list << name;
            WriteBinary(list, bound.low());
            WriteBinary(list, bound.high());
        }

        void WriteModels()
        {
            std::ofstream list(_dataPath + "vmaps/" + VMAP::GAMEOBJECT_MODELS, std::ios::binary);
            list.write(VMAP::VMAP_MAGIC, 8);

            std::vector<VMAP::MeshTriangle> const quadTris = {
                VMAP::MeshTriangle(0, 1, 2),
                VMAP::MeshTriangle(0, 2, 3)
            };

            WriteModelEntry(list, COLLISION_DISPLAY_ID, "test_go_col_deck",
                {
                    G3D::Vector3(-1.0f, 0.0f, 0.0f),
                    G3D::Vector3(1.0f, 0.0f, 0.0f),
                    G3D::Vector3(1.0f, 10.0f, 0.0f),
                    G3D::Vector3(-1.0f, 10.0f, 0.0f)
                },
                quadTris,
                G3D::AABox(G3D::Vector3(-1.0f, 0.0f, -0.1f), G3D::Vector3(1.0f, 10.0f, 0.1f)));

            // Solid wall across y in [-10, 10] at x = 0.
            WriteModelEntry(list, INTACT_WALL_DISPLAY_ID, "test_go_col_intact_wall",
                {
                    G3D::Vector3(0.0f, 10.0f, 0.0f),
                    G3D::Vector3(0.0f, -10.0f, 0.0f),
                    G3D::Vector3(0.0f, -10.0f, 10.0f),
                    G3D::Vector3(0.0f, 10.0f, 10.0f)
                },
                quadTris,
                G3D::AABox(G3D::Vector3(-0.1f, -10.0f, 0.0f), G3D::Vector3(0.1f, 10.0f, 10.0f)));

            // Destroyed wall: open breach around y = 0, solid remaining pillar across y in [4, 10].
            WriteModelEntry(list, DESTROYED_WALL_DISPLAY_ID, "test_go_col_destroyed_wall",
                {
                    G3D::Vector3(0.0f, 10.0f, 0.0f),
                    G3D::Vector3(0.0f, 4.0f, 0.0f),
                    G3D::Vector3(0.0f, 4.0f, 10.0f),
                    G3D::Vector3(0.0f, 10.0f, 10.0f)
                },
                quadTris,
                G3D::AABox(G3D::Vector3(-0.1f, 4.0f, 0.0f), G3D::Vector3(0.1f, 10.0f, 10.0f)));
        }

        std::filesystem::path _dataDir;
        std::string _dataPath;
        std::vector<std::unique_ptr<TestCollisionGameObject>> _objects;
        std::vector<uint32> _registeredEntries;
    };
}

TEST_F(GameObjectCollisionTest, SetWorldRotationAndSetObjectScaleRefreshModel)
{
    TestCollisionGameObject* go = CreateObject(9830, 900820, true);
    ASSERT_NE(go->m_model, nullptr);

    // Pitch +Y up to +Z so the deck stands vertically up to z = 10 and clears y = 5
    go->SetWorldRotation(G3D::Quat::fromAxisAngleRotation(G3D::Vector3::unitX(), static_cast<float>(G3D::pi()) * 0.5f));
    GetTestMap()->Balance();

    EXPECT_FALSE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        0.0f, -5.0f, 5.0f, 0.0f, 5.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
    EXPECT_TRUE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        0.0f, 5.0f, 2.0f, 0.0f, 5.0f, -2.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
    EXPECT_TRUE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        0.0f, -5.0f, 15.0f, 0.0f, 5.0f, 15.0f, 1, VMAP::ModelIgnoreFlags::Nothing));

    // Double scale so the vertical deck now reaches z = 20
    go->SetObjectScale(2.0f);
    GetTestMap()->Balance();

    EXPECT_FALSE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        0.0f, -5.0f, 15.0f, 0.0f, 5.0f, 15.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
}

TEST_F(GameObjectCollisionTest, PreWorldRotationAndScaleAppliedBeforeAddToWorld)
{
    TestCollisionGameObject* go = CreateObject(9831, 900821, false);
    ASSERT_NE(go->m_model, nullptr);

    // Update rotation and scale after CreateModel() while not yet in the world
    go->SetWorldRotation(G3D::Quat::fromAxisAngleRotation(G3D::Vector3::unitX(), static_cast<float>(G3D::pi()) * 0.5f));
    go->SetObjectScale(2.0f);
    EXPECT_NEAR(go->m_model->GetBounds().high().z, 20.0f, 1e-3f);

    go->AddToWorld();
    GetTestMap()->Balance();

    EXPECT_FALSE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        0.0f, -5.0f, 15.0f, 0.0f, 5.0f, 15.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
    EXPECT_TRUE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        0.0f, 5.0f, 2.0f, 0.0f, 5.0f, -2.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
}

TEST_F(GameObjectCollisionTest, DestroyedBuildingKeepsDestroyedModelCollision)
{
    TestCollisionGameObject* building = CreateObject(9832, 900822, true,
        INTACT_WALL_DISPLAY_ID, GAMEOBJECT_TYPE_DESTRUCTIBLE_BUILDING, DESTROYED_WALL_DISPLAY_ID);
    GetTestMap()->Balance();

    ASSERT_FALSE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        -5.0f, 0.0f, 5.0f, 5.0f, 0.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));

    building->SetDestructibleState(GO_DESTRUCTIBLE_DESTROYED);
    GetTestMap()->Balance();

    ASSERT_NE(building->m_model, nullptr);
    EXPECT_TRUE(building->m_model->isEnabled());
    // Center breach opens while the remaining side pillar still blocks line of sight.
    EXPECT_TRUE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        -5.0f, 0.0f, 5.0f, 5.0f, 0.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
    EXPECT_FALSE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        -5.0f, 7.0f, 5.0f, 5.0f, 7.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
}

TEST_F(GameObjectCollisionTest, PreWorldDisplayChangeUpdatesModelBeforeAddToWorld)
{
    TestCollisionGameObject* building = CreateObject(9833, 900823, false,
        INTACT_WALL_DISPLAY_ID, GAMEOBJECT_TYPE_DESTRUCTIBLE_BUILDING, DESTROYED_WALL_DISPLAY_ID);
    ASSERT_NE(building->m_model, nullptr);
    ASSERT_EQ(building->m_model->name, "test_go_col_intact_wall");

    building->SetDisplayId(DESTROYED_WALL_DISPLAY_ID);
    ASSERT_NE(building->m_model, nullptr);
    EXPECT_EQ(building->m_model->name, "test_go_col_destroyed_wall");

    building->AddToWorld();
    GetTestMap()->Balance();

    EXPECT_TRUE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        -5.0f, 0.0f, 5.0f, 5.0f, 0.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
    EXPECT_FALSE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        -5.0f, 7.0f, 5.0f, 5.0f, 7.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
}

TEST_F(GameObjectCollisionTest, DisabledCollisionStaysDisabledAcrossDisplayChange)
{
    TestCollisionGameObject* go = CreateObject(9834, 900824, true, INTACT_WALL_DISPLAY_ID);
    go->EnableCollision(false);
    GetTestMap()->Balance();
    ASSERT_FALSE(go->m_model->isEnabled());

    go->SetDisplayId(DESTROYED_WALL_DISPLAY_ID);
    GetTestMap()->Balance();

    ASSERT_NE(go->m_model, nullptr);
    EXPECT_EQ(go->m_model->name, "test_go_col_destroyed_wall");
    EXPECT_FALSE(go->m_model->isEnabled());
    EXPECT_TRUE(GetTestMap()->GetDynamicMapTree().isInLineOfSight(
        -5.0f, 7.0f, 5.0f, 5.0f, 7.0f, 5.0f, 1, VMAP::ModelIgnoreFlags::Nothing));
}
