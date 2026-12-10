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

#include "GuidMgr.h"
#include "ObjectMgr.h"
#include "gtest/gtest.h"
#include <atomic>
#include <thread>
#include <unordered_set>
#include <vector>

namespace
{
constexpr uint32 TEST_THREAD_COUNT = 8;
constexpr uint32 TEST_IDS_PER_THREAD = 1000;
constexpr uint32 TEST_TOTAL_IDS = TEST_THREAD_COUNT * TEST_IDS_PER_THREAD;

template<typename T, typename GenFn>
void VerifyConcurrentUniqueIds(GenFn&& generator)
{
    std::vector<std::vector<T>> perThreadIds(TEST_THREAD_COUNT);
    std::vector<std::thread> threads;
    threads.reserve(TEST_THREAD_COUNT);

    std::atomic<bool> startFlag{ false };

    for (uint32 t = 0; t < TEST_THREAD_COUNT; ++t)
    {
        perThreadIds[t].reserve(TEST_IDS_PER_THREAD);
        threads.emplace_back([t, &perThreadIds, &startFlag, &generator]()
        {
            while (!startFlag.load(std::memory_order_acquire))
                std::this_thread::yield();

            for (uint32 i = 0; i < TEST_IDS_PER_THREAD; ++i)
                perThreadIds[t].push_back(generator());
        });
    }

    startFlag.store(true, std::memory_order_release);

    for (std::thread& thread : threads)
        thread.join();

    std::unordered_set<T> uniqueIds;
    uniqueIds.reserve(TEST_TOTAL_IDS);
    for (auto const& ids : perThreadIds)
    {
        for (T id : ids)
        {
            auto const inserted = uniqueIds.insert(id).second;
            ASSERT_TRUE(inserted) << "Duplicate generated ID detected: " << id;
        }
    }

    EXPECT_EQ(uniqueIds.size(), TEST_TOTAL_IDS);
}
} // namespace

// File-scope fixture matches friend class ObjectMgrSealedTest in ObjectMgr.h
class ObjectMgrSealedTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        _wasSealed = sObjectMgr->IsSealed();
        sObjectMgr->SetSealedForTest(false);
    }

    void TearDown() override
    {
        sObjectMgr->SetSealedForTest(_wasSealed);
    }

    bool _wasSealed{ false };
};

// cppcheck-suppress syntaxError
TEST(GuidMgrConcurrencyTest, ConcurrentAtomicGenerationProducesUniqueIds)
{
    uint32 const savedAuctionId = sGuidMgr->GetNextAuctionID();
    uint32 const savedMailId = sGuidMgr->GetNextMailID();
    uint32 const savedPetNumber = sGuidMgr->GetNextPetNumber();
    uint64 const savedEquipSetGuid = sGuidMgr->GetNextEquipmentSetGuid();
    ObjectGuid::LowType const savedCreatureSpawnId = sGuidMgr->GetNextCreatureSpawnId();
    ObjectGuid::LowType const savedGameObjectSpawnId = sGuidMgr->GetNextGameObjectSpawnId();
    ObjectGuid::LowType const savedPlayerGuid = sGuidMgr->GetGenerator<HighGuid::Player>().GetNextAfterMaxUsed();
    ObjectGuid::LowType const savedItemGuid = sGuidMgr->GetGenerator<HighGuid::Item>().GetNextAfterMaxUsed();

    sGuidMgr->SetNextAuctionID(10000);
    sGuidMgr->SetNextMailID(20000);
    sGuidMgr->SetNextPetNumber(30000);
    sGuidMgr->SetNextEquipmentSetGuid(40000);
    sGuidMgr->SetNextCreatureSpawnId(50000);
    sGuidMgr->SetNextGameObjectSpawnId(60000);
    sGuidMgr->GetGenerator<HighGuid::Player>().Set(70000);
    sGuidMgr->GetGenerator<HighGuid::Item>().Set(80000);

    VerifyConcurrentUniqueIds<uint32>([]() { return sGuidMgr->GenerateAuctionID(); });
    VerifyConcurrentUniqueIds<uint32>([]() { return sGuidMgr->GenerateMailID(); });
    VerifyConcurrentUniqueIds<uint32>([]() { return sGuidMgr->GeneratePetNumber(); });
    VerifyConcurrentUniqueIds<uint64>([]() { return sGuidMgr->GenerateEquipmentSetGuid(); });
    VerifyConcurrentUniqueIds<ObjectGuid::LowType>([]() { return sGuidMgr->GenerateCreatureSpawnId(); });
    VerifyConcurrentUniqueIds<ObjectGuid::LowType>([]() { return sGuidMgr->GenerateGameObjectSpawnId(); });
    VerifyConcurrentUniqueIds<ObjectGuid::LowType>([]() { return sGuidMgr->GetGenerator<HighGuid::Player>().Generate(); });
    VerifyConcurrentUniqueIds<ObjectGuid::LowType>([]() { return sGuidMgr->GetGenerator<HighGuid::Item>().Generate(); });

    sGuidMgr->SetNextAuctionID(savedAuctionId);
    sGuidMgr->SetNextMailID(savedMailId);
    sGuidMgr->SetNextPetNumber(savedPetNumber);
    sGuidMgr->SetNextEquipmentSetGuid(savedEquipSetGuid);
    sGuidMgr->SetNextCreatureSpawnId(savedCreatureSpawnId);
    sGuidMgr->SetNextGameObjectSpawnId(savedGameObjectSpawnId);
    sGuidMgr->GetGenerator<HighGuid::Player>().Set(savedPlayerGuid);
    sGuidMgr->GetGenerator<HighGuid::Item>().Set(savedItemGuid);
}

// cppcheck-suppress syntaxError
TEST(GuidMgrConcurrencyTest, GeneratePetNumberExactSequenceMatchesNextCounter)
{
    uint32 const savedPetNumber = sGuidMgr->GetNextPetNumber();

    sGuidMgr->SetNextPetNumber(500);
    EXPECT_EQ(sGuidMgr->GeneratePetNumber(), 500u);
    EXPECT_EQ(sGuidMgr->GeneratePetNumber(), 501u);
    EXPECT_EQ(sGuidMgr->GetNextPetNumber(), 502u);

    sGuidMgr->SetNextPetNumber(savedPetNumber);
}

// cppcheck-suppress syntaxError
TEST_F(ObjectMgrSealedTest, SealRejectsRuntimeMutationsWithoutModifyingStores)
{
    constexpr ObjectGuid::LowType TEST_CREATURE_SPAWN_ID = 9876543;
    constexpr ObjectGuid::LowType TEST_GO_SPAWN_ID = 9876544;
    constexpr uint32 TEST_VENDOR_ENTRY = 9876545;
    constexpr uint32 TEST_ITEM_ENTRY = 9876546;
    constexpr uint16 TEST_MAP_ID = 571;

    CreatureData dummyCreData;
    dummyCreData.spawnId = TEST_CREATURE_SPAWN_ID;
    dummyCreData.id = 12345;
    dummyCreData.mapid = TEST_MAP_ID;
    dummyCreData.posX = 5804.15f;
    dummyCreData.posY = 624.77f;
    dummyCreData.spawnMask = 1;

    GameObjectData dummyGoData;
    dummyGoData.spawnId = TEST_GO_SPAWN_ID;
    dummyGoData.id = 54321;
    dummyGoData.mapid = TEST_MAP_ID;
    dummyGoData.posX = 5804.15f;
    dummyGoData.posY = 624.77f;
    dummyGoData.spawnMask = 1;

    GridCoord const gridCoord = Acore::ComputeGridCoord(dummyCreData.posX, dummyCreData.posY);

    EXPECT_FALSE(sObjectMgr->IsSealed());
    sObjectMgr->Seal();
    EXPECT_TRUE(sObjectMgr->IsSealed());

    EXPECT_EQ(sObjectMgr->AddGOData(54321, TEST_MAP_ID, 0.0f, 0.0f, 0.0f, 0.0f), 0u);
    EXPECT_EQ(sObjectMgr->AddCreData(12345, TEST_MAP_ID, 0.0f, 0.0f, 0.0f, 0.0f), 0u);

    sObjectMgr->AddCreatureToGrid(TEST_CREATURE_SPAWN_ID, &dummyCreData);
    EXPECT_FALSE(sObjectMgr->GetGridObjectGuids(TEST_MAP_ID, 0, gridCoord.GetId()).creatures.contains(TEST_CREATURE_SPAWN_ID));

    sObjectMgr->AddGameobjectToGrid(TEST_GO_SPAWN_ID, &dummyGoData);
    EXPECT_FALSE(sObjectMgr->GetGridObjectGuids(TEST_MAP_ID, 0, gridCoord.GetId()).gameobjects.contains(TEST_GO_SPAWN_ID));

    sObjectMgr->AddVendorItem(TEST_VENDOR_ENTRY, TEST_ITEM_ENTRY, 0, 0, 0, false);
    EXPECT_EQ(sObjectMgr->GetNpcVendorItemList(TEST_VENDOR_ENTRY), nullptr);
    EXPECT_FALSE(sObjectMgr->RemoveVendorItem(TEST_VENDOR_ENTRY, TEST_ITEM_ENTRY, false));

    GameTele tele;
    tele.position_x = 0.0f;
    tele.position_y = 0.0f;
    tele.position_z = 0.0f;
    tele.orientation = 0.0f;
    tele.mapId = TEST_MAP_ID;
    tele.name = "SealedObjectMgrTestTele";
    EXPECT_FALSE(sObjectMgr->AddGameTele(tele));
    EXPECT_FALSE(sObjectMgr->DeleteGameTele("SealedObjectMgrTestTele"));

    EXPECT_FALSE(sObjectMgr->SetCreatureLinkedRespawn(TEST_CREATURE_SPAWN_ID, 0));

    sObjectMgr->AddReservedPlayerName("SealedReservedTestName");
    EXPECT_FALSE(sObjectMgr->IsReservedName("SealedReservedTestName"));

    sObjectMgr->AddProfanityPlayerName("SealedProfanityTestName");
    EXPECT_FALSE(sObjectMgr->IsProfanityName("SealedProfanityTestName"));

    CreatureData& scratchCre = sObjectMgr->NewOrExistCreatureData(TEST_CREATURE_SPAWN_ID);
    scratchCre.id = 99999;
    EXPECT_EQ(sObjectMgr->GetCreatureData(TEST_CREATURE_SPAWN_ID), nullptr);

    GameObjectData& scratchGo = sObjectMgr->NewGOData(TEST_GO_SPAWN_ID);
    scratchGo.id = 99998;
    EXPECT_EQ(sObjectMgr->GetGameObjectData(TEST_GO_SPAWN_ID), nullptr);

    // Reload and locale mutators must be rejected cleanly when sealed without touching DB
    LocaleConstant const originalLocale = sObjectMgr->GetDBCLocaleIndex();
    sObjectMgr->SetDBCLocaleIndex(originalLocale == LOCALE_enUS ? LOCALE_deDE : LOCALE_enUS);
    EXPECT_EQ(sObjectMgr->GetDBCLocaleIndex(), originalLocale);

    sObjectMgr->AddQuestLocaleForTest(999991, LOCALE_deDE, "SealedTitle");
    EXPECT_EQ(sObjectMgr->GetQuestLocale(999991), nullptr);
    sObjectMgr->RemoveQuestLocaleForTest(999991);

    sObjectMgr->LoadGameTele();
    sObjectMgr->LoadVendors();
    sObjectMgr->LoadQuests();
    EXPECT_FALSE(sObjectMgr->LoadAcoreStrings());
    sObjectMgr->LoadChatFilter();

    // GetBaseXP on an absent level must return 0 without mutating _baseXPTable
    EXPECT_EQ(sObjectMgr->GetBaseXP(255), 0u);
}

// cppcheck-suppress syntaxError
TEST_F(ObjectMgrSealedTest, SealedObjectMgrStillAllowsGuidGenerationViaGuidMgr)
{
    uint32 const savedAuctionId = sGuidMgr->GetNextAuctionID();
    uint32 const savedMailId = sGuidMgr->GetNextMailID();
    uint32 const savedPetNumber = sGuidMgr->GetNextPetNumber();
    uint64 const savedEquipSetGuid = sGuidMgr->GetNextEquipmentSetGuid();
    ObjectGuid::LowType const savedCreatureSpawnId = sGuidMgr->GetNextCreatureSpawnId();
    ObjectGuid::LowType const savedGameObjectSpawnId = sGuidMgr->GetNextGameObjectSpawnId();
    ObjectGuid::LowType const savedPlayerGuid = sGuidMgr->GetGenerator<HighGuid::Player>().GetNextAfterMaxUsed();

    sObjectMgr->Seal();
    ASSERT_TRUE(sObjectMgr->IsSealed());

    uint32 const auction1 = sObjectMgr->GenerateAuctionID();
    uint32 const auction2 = sObjectMgr->GenerateAuctionID();
    EXPECT_EQ(auction2, auction1 + 1);

    uint32 const mail1 = sObjectMgr->GenerateMailID();
    uint32 const mail2 = sObjectMgr->GenerateMailID();
    EXPECT_EQ(mail2, mail1 + 1);

    uint32 const pet1 = sObjectMgr->GeneratePetNumber();
    uint32 const pet2 = sObjectMgr->GeneratePetNumber();
    EXPECT_EQ(pet2, pet1 + 1);

    uint64 const equip1 = sObjectMgr->GenerateEquipmentSetGuid();
    uint64 const equip2 = sObjectMgr->GenerateEquipmentSetGuid();
    EXPECT_EQ(equip2, equip1 + 1);

    ObjectGuid::LowType const cre1 = sObjectMgr->GenerateCreatureSpawnId();
    ObjectGuid::LowType const cre2 = sObjectMgr->GenerateCreatureSpawnId();
    EXPECT_EQ(cre2, cre1 + 1);

    ObjectGuid::LowType const go1 = sObjectMgr->GenerateGameObjectSpawnId();
    ObjectGuid::LowType const go2 = sObjectMgr->GenerateGameObjectSpawnId();
    EXPECT_EQ(go2, go1 + 1);

    ObjectGuid::LowType const plr1 = sObjectMgr->GetGenerator<HighGuid::Player>().Generate();
    ObjectGuid::LowType const plr2 = sObjectMgr->GetGenerator<HighGuid::Player>().Generate();
    EXPECT_EQ(plr2, plr1 + 1);

    sGuidMgr->SetNextAuctionID(savedAuctionId);
    sGuidMgr->SetNextMailID(savedMailId);
    sGuidMgr->SetNextPetNumber(savedPetNumber);
    sGuidMgr->SetNextEquipmentSetGuid(savedEquipSetGuid);
    sGuidMgr->SetNextCreatureSpawnId(savedCreatureSpawnId);
    sGuidMgr->SetNextGameObjectSpawnId(savedGameObjectSpawnId);
    sGuidMgr->GetGenerator<HighGuid::Player>().Set(savedPlayerGuid);
}
