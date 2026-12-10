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

#include "ByteBuffer.h"
#include "Corpse.h"
#include "CreatureData.h"
#include "DBCStores.h"
#include "FrameArena.h"
#include "GameObject.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "ScriptDefines/UnitScript.h"
#include "ScriptMgr.h"
#include "SpellAuras.h"
#include "UpdateData.h"
#include "UpdateFieldFlags.h"
#include "UpdateFields.h"
#include "UpdateMask.h"
#include "WorldPacket.h"
// Include test fixtures after ScriptMgr.h to avoid testing::Field vs DB Field ambiguity
#include "IntegrationTestFixture.h"
#include "SpellInfoTestHelper.h"
#include "gtest/gtest.h"
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

namespace
{
struct DecodedValuesBlock
{
    uint8 UpdateType{0};
    uint64 PackedGuidRaw{0};
    uint8 BlockCount{0};
    std::map<uint16, uint32> Fields;
};

DecodedValuesBlock DecodeSingleUpdateValuesPacket(WorldPacket& packet)
{
    DecodedValuesBlock decoded;
    packet.rpos(0);

    uint32 blockCountHeader = 0;
    packet >> blockCountHeader;
    EXPECT_EQ(blockCountHeader, 1u);

    packet >> decoded.UpdateType;
    packet.readPackGUID(decoded.PackedGuidRaw);
    packet >> decoded.BlockCount;

    std::vector<uint32> maskWords(decoded.BlockCount, 0);
    for (uint8 i = 0; i < decoded.BlockCount; ++i)
        packet >> maskWords[i];

    for (uint16 bit = 0; bit < static_cast<uint16>(decoded.BlockCount * 32); ++bit)
    {
        if (maskWords[bit >> 5] & (uint32(1) << (bit & 31)))
        {
            uint32 value = 0;
            packet >> value;
            decoded.Fields[bit] = value;
        }
    }

    EXPECT_EQ(packet.rpos(), packet.size());
    return decoded;
}

DecodedValuesBlock DecodeValuesPayload(ByteBuffer& buf)
{
    DecodedValuesBlock decoded;
    buf.rpos(0);

    buf >> decoded.BlockCount;
    std::vector<uint32> maskWords(decoded.BlockCount, 0);
    for (uint8 i = 0; i < decoded.BlockCount; ++i)
        buf >> maskWords[i];

    for (uint16 bit = 0; bit < static_cast<uint16>(decoded.BlockCount * 32); ++bit)
    {
        if (maskWords[bit >> 5] & (uint32(1) << (bit & 31)))
        {
            uint32 value = 0;
            buf >> value;
            decoded.Fields[bit] = value;
        }
    }

    EXPECT_EQ(buf.rpos(), buf.size());
    return decoded;
}

class BroadcastTestPlayer : public TestPlayer
{
public:
    using TestPlayer::TestPlayer;

    void SetGMFlagForTest(bool on)
    {
        if (on)
            m_ExtraFlags |= PLAYER_EXTRA_GM_ON;
        else
            m_ExtraFlags &= ~PLAYER_EXTRA_GM_ON;
    }

    void SetSpectatorFlagForTest(bool on)
    {
        if (on)
            m_ExtraFlags |= PLAYER_EXTRA_SPECTATOR_ON;
        else
            m_ExtraFlags &= ~PLAYER_EXTRA_SPECTATOR_ON;
    }

    void SetGMSpectatorFlagForTest(bool on)
    {
        if (on)
            m_ExtraFlags |= PLAYER_EXTRA_GM_SPECTATOR;
        else
            m_ExtraFlags &= ~PLAYER_EXTRA_GM_SPECTATOR;
    }
};

class BroadcastTestCreature : public TestCreature
{
public:
    void SetCreatureTemplateForTest(CreatureTemplate const* tmpl)
    {
        m_creatureInfo = tmpl;
    }

    void SetLootRecipientGuidForTest(ObjectGuid guid)
    {
        m_lootRecipient = guid;
    }
};

class BroadcastTestGameObject : public GameObject
{
public:
    void InitForTest(ObjectGuid::LowType guidLow, GameObjectTemplate const* goInfo, Map* map)
    {
        Object::_Create(guidLow, goInfo->entry, HighGuid::GameObject);
        SetEntry(goInfo->entry);
        m_goInfo = goInfo;
        SetMap(map);
        Relocate(0.0f, 0.0f, 0.0f, 0.0f);
        SetPhaseMask(1, false);
        SetGoType(GameobjectTypes(goInfo->type));
        SetGoState(GO_STATE_READY);
        SetSpawnedByDefault(true);
        m_lootState = GO_READY;
        Object::AddToWorld();
    }

    void SetLootRecipientGuidForTest(ObjectGuid guid)
    {
        m_lootRecipient = guid;
    }

    void CleanupForTest()
    {
        if (IsInWorld())
            Object::RemoveFromWorld();
    }
};

class BroadcastTestCorpse : public Corpse
{
public:
    void InitForTest(ObjectGuid::LowType guidLow, Player* owner, Map* map)
    {
        Create(guidLow);
        SetMap(map);
        SetGuidValue(CORPSE_FIELD_OWNER, owner->GetGUID());
        Object::AddToWorld();
    }

    void CleanupForTest()
    {
        if (IsInWorld())
            Object::RemoveFromWorld();
    }
};

class ValuesUpdateHookProbeScript : public UnitScript
{
public:
    ValuesUpdateHookProbeScript()
        : UnitScript("ValuesUpdateHookProbeScript", true,
              { UNITHOOK_SHOULD_TRACK_VALUES_UPDATE_POS_BY_INDEX, UNITHOOK_ON_PATCH_VALUES_UPDATE }) { }

    bool ShouldTrackValuesUpdatePosByIndex(Unit const* unit, uint8 /*updateType*/, uint16 index) override
    {
        return Active && unit == TargetUnit && index == TrackedField;
    }

    void OnPatchValuesUpdate(Unit const* unit, ByteBuffer& valuesUpdateBuf,
        BuildValuesCachePosPointers& posPointers, Player* target) override
    {
        if (!Active || unit != TargetUnit)
            return;

        auto itr = posPointers.other.find(TrackedField);
        if (itr != posPointers.other.end())
        {
            uint32 const patched = BaseValue + target->GetGUID().GetCounter();
            valuesUpdateBuf.put<uint32>(itr->second, patched);
            ++PatchCalls;
        }
    }

    static void EnsureRegistered()
    {
        if (!Instance)
            Instance = new ValuesUpdateHookProbeScript();
    }

    inline static ValuesUpdateHookProbeScript* Instance = nullptr;
    inline static bool Active = false;
    inline static Unit const* TargetUnit = nullptr;
    inline static uint16 TrackedField = UNIT_FIELD_LEVEL;
    inline static uint32 BaseValue = 100;
    inline static uint32 PatchCalls = 0;
};

class ValuesUpdateBroadcastTest : public IntegrationTestFixture
{
protected:
    void SetUp() override
    {
        IntegrationTestFixture::SetUp();
        EnsureCrossFactionTemplates();
        _durationEntry = {};
        _durationEntry.Duration[0] = -1;
        _durationEntry.Duration[1] = -1;
        _durationEntry.Duration[2] = -1;
    }

    void TearDown() override
    {
        ValuesUpdateHookProbeScript::Active = false;
        ValuesUpdateHookProbeScript::TargetUnit = nullptr;

        for (Player* p : _registeredAccessorPlayers)
            ObjectAccessor::RemoveObject(p);
        _registeredAccessorPlayers.clear();

        for (BroadcastTestCreature* c : _extraCreatures)
        {
            c->GetObjectVisibilityContainer().CleanVisibilityReferences();
            c->CleanupCombatState();
            delete c;
        }
        _extraCreatures.clear();

        for (BroadcastTestPlayer* p : _extraPlayers)
        {
            p->GetObjectVisibilityContainer().CleanVisibilityReferences();
            if (p->GetGroup())
                p->GetGroupRef().unlink();
            if (p->IsInWorld())
                p->RemoveFromWorld();
        }
        _extraPlayers.clear();

        IntegrationTestFixture::TearDown();
    }

    BroadcastTestPlayer* CreateBroadcastPlayer(ObjectGuid::LowType guidLow, std::string const& name,
        AccountTypes security = SEC_PLAYER)
    {
        auto* session = new WorldSession(guidLow, std::string(name), 0, nullptr, security,
            EXPANSION_WRATH_OF_THE_LICH_KING, 0, LOCALE_enUS, 0, false, false, 0);
        session->InitRBACDataForTest();

        auto* player = new BroadcastTestPlayer(session);
        player->ForceInitValues(guidLow);
        player->GetObjectVisibilityContainer().InitForPlayer();
        session->SetPlayer(player);
        player->SetSession(session);
        player->SetMap(GetTestMap());
        player->AddToWorld();
        _extraPlayers.push_back(player);
        return player;
    }

    BroadcastTestCreature* CreateBroadcastCreature(ObjectGuid::LowType guidLow, uint32 entry, uint32 factionId)
    {
        auto* creature = new BroadcastTestCreature();
        creature->ForceInitValues(guidLow, entry);
        creature->SetTestMap(GetTestMap());
        creature->SetInWorld(true);
        creature->SetAlive(true);
        creature->SetPhase(1);
        creature->SetFaction(factionId);
        creature->SetLevel(80);
        creature->SetMaxHealth(10000);
        creature->SetHealth(10000);
        creature->InitializeThreatManager();
        _extraCreatures.push_back(creature);
        return creature;
    }

    void RegisterInObjectAccessor(Player* player)
    {
        ObjectAccessor::AddObject(player);
        _registeredAccessorPlayers.push_back(player);
    }

    static constexpr uint32 FACTION_ALLIANCE_TEST = 90011;
    static constexpr uint32 FACTION_HORDE_TEST    = 90012;

    static void EnsureCrossFactionTemplates()
    {
        static bool initialized = false;
        if (initialized)
            return;

        initialized = true;

        auto* alliance = new FactionTemplateEntry();
        std::memset(alliance, 0, sizeof(FactionTemplateEntry));
        alliance->ID = FACTION_ALLIANCE_TEST;
        alliance->faction = FACTION_ALLIANCE_TEST;
        alliance->ourMask = FACTION_MASK_PLAYER | FACTION_MASK_ALLIANCE;
        alliance->friendlyMask = FACTION_MASK_ALLIANCE;
        alliance->hostileMask = FACTION_MASK_HORDE;
        sFactionTemplateStore.SetEntry(FACTION_ALLIANCE_TEST, alliance);

        auto* horde = new FactionTemplateEntry();
        std::memset(horde, 0, sizeof(FactionTemplateEntry));
        horde->ID = FACTION_HORDE_TEST;
        horde->faction = FACTION_HORDE_TEST;
        horde->ourMask = FACTION_MASK_PLAYER | FACTION_MASK_HORDE;
        horde->friendlyMask = FACTION_MASK_HORDE;
        horde->hostileMask = FACTION_MASK_ALLIANCE;
        sFactionTemplateStore.SetEntry(FACTION_HORDE_TEST, horde);
    }

    SpellDurationEntry _durationEntry{};
    std::vector<BroadcastTestPlayer*> _extraPlayers;
    std::vector<BroadcastTestCreature*> _extraCreatures;
    std::vector<Player*> _registeredAccessorPlayers;
};
} // namespace

// cppcheck-suppress syntaxError
TEST(FrameArenaTest, AlignedAllocationAndWarmResetReuse)
{
    static_assert(!std::is_copy_constructible_v<FrameArena>);
    static_assert(!std::is_move_constructible_v<FrameArena>);
    static_assert(!std::is_move_assignable_v<FrameArena>);

    FrameArena arena(256);
    EXPECT_EQ(arena.BytesUsed(), 0u);
    EXPECT_EQ(arena.Capacity(), 0u);
    EXPECT_EQ(arena.SlabCount(), 0u);
    EXPECT_EQ(arena.Allocate(0, 8), nullptr);
    EXPECT_EQ(arena.Allocate(std::numeric_limits<std::size_t>::max(), 16), nullptr);

    uint8* p1 = arena.Allocate(13, 1);
    ASSERT_NE(p1, nullptr);
    uint8* p2 = arena.Allocate(24, 16);
    ASSERT_NE(p2, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(p2) % 16u, 0u);

    uint8* p3 = arena.Allocate(32, 64);
    ASSERT_NE(p3, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(p3) % 64u, 0u);

    // Force a second standard slab (256 bytes each)
    uint8* p4 = arena.Allocate(200, 8);
    ASSERT_NE(p4, nullptr);
    std::size_t const standardSlabs = arena.SlabCount();
    std::size_t const standardCapacity = arena.Capacity();
    EXPECT_EQ(standardSlabs, 2u);
    EXPECT_EQ(standardCapacity, 512u);

    // Force a transient oversized slab (> 256 bytes)
    uint8* p5 = arena.Allocate(400, 16);
    ASSERT_NE(p5, nullptr);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(p5) % 16u, 0u);
    EXPECT_EQ(arena.SlabCount(), 3u);
    EXPECT_GT(arena.Capacity(), standardCapacity);

    uint64 const genBefore = arena.Generation();
    EXPECT_GT(arena.BytesUsed(), 0u);

    // Reset releases oversized slabs while keeping standard slabs warm
    arena.Reset();
    EXPECT_EQ(arena.BytesUsed(), 0u);
    EXPECT_EQ(arena.SlabCount(), standardSlabs);
    EXPECT_EQ(arena.Capacity(), standardCapacity);
    EXPECT_EQ(arena.Generation(), genBefore + 1);

    // Reusing warm standard slabs must not allocate additional slabs
    uint8 const sample[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    uint8* copy = arena.AllocateCopy(sample, sizeof(sample), 4);
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(std::memcmp(copy, sample, sizeof(sample)), 0);
    EXPECT_EQ(arena.SlabCount(), standardSlabs);
    EXPECT_EQ(arena.Capacity(), standardCapacity);
}

// cppcheck-suppress syntaxError
TEST(FrameArenaTest, UniqueMonotonicIdPreventsABACollision)
{
    uint64 firstId = 0;
    uint64 firstGen = 0;
    BroadcastValuesCache cache;

    alignas(FrameArena) uint8 storage[sizeof(FrameArena)];
    {
        FrameArena* arenaA = new (storage) FrameArena(256);
        firstId = arenaA->Id();
        firstGen = arenaA->Generation();
        uint8* slice = arenaA->Allocate(16, 4);
        ASSERT_NE(slice, nullptr);

        BroadcastValuesSlot& slot = cache.GetSlot(UF_FLAG_PUBLIC);
        slot.VisibleFlag = UF_FLAG_PUBLIC;
        slot.UpdateType = UPDATETYPE_VALUES;
        slot.FieldNotifyFlags = 0;
        slot.HasPerCasterAuraState = false;
        slot.HasHooks = false;
        slot.ValuesVersion = 1;
        slot.ArenaId = firstId;
        slot.ArenaGeneration = firstGen;
        slot.ArenaData = slice;
        slot.Size = 16;
        slot.Valid = true;

        EXPECT_NE(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_VALUES, 0, false, false, 1, firstId, firstGen), nullptr);
        arenaA->~FrameArena();
    }

    // Reconstruct a brand-new FrameArena at the exact same address with the exact same initial Generation()
    {
        FrameArena* arenaB = new (storage) FrameArena(256);
        EXPECT_GT(arenaB->Id(), firstId);
        EXPECT_EQ(arenaB->Generation(), firstGen);
        EXPECT_EQ(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_VALUES, 0, false, false, 1, arenaB->Id(), arenaB->Generation()), nullptr);
        arenaB->~FrameArena();
    }
}

// cppcheck-suppress syntaxError
TEST(BroadcastValuesCacheTest, HasHooksAndValuesVersionKeyIsolation)
{
    BroadcastValuesCache cache;
    BroadcastValuesSlot& slot = cache.GetSlot(UF_FLAG_PUBLIC);
    slot.VisibleFlag = UF_FLAG_PUBLIC;
    slot.UpdateType = UPDATETYPE_VALUES;
    slot.FieldNotifyFlags = 0;
    slot.HasPerCasterAuraState = false;
    slot.HasHooks = false;
    slot.ValuesVersion = 42;
    slot.ArenaId = 0;
    slot.ArenaGeneration = 0;
    slot.ArenaData = nullptr;
    slot.InlineBuffer.assign(8, 0xAB);
    slot.Size = 8;
    slot.Valid = true;

    // Exact match hits
    EXPECT_NE(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_VALUES, 0, false, false, 42, 0, 0), nullptr);

    // Toggling hasHooks must miss
    EXPECT_EQ(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_VALUES, 0, false, true, 42, 0, 0), nullptr);

    // Advancing valuesVersion must miss
    EXPECT_EQ(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_VALUES, 0, false, false, 43, 0, 0), nullptr);

    // Changing notify flags or updateType must miss
    EXPECT_EQ(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_VALUES, UF_FLAG_DYNAMIC, false, false, 42, 0, 0), nullptr);
    EXPECT_EQ(cache.Find(UF_FLAG_PUBLIC, UPDATETYPE_CREATE_OBJECT, 0, false, false, 42, 0, 0), nullptr);
}

// cppcheck-suppress syntaxError
TEST(UpdateMaskTest, SetCountEdgeCasesAndInlineHeapTransitions)
{
    UpdateMask mask;
    EXPECT_EQ(mask.GetCount(), 0u);
    EXPECT_EQ(mask.GetBlockCount(), 0u);
    EXPECT_FALSE(mask.IsUsingHeap());

    mask.SetCount(0);
    EXPECT_EQ(mask.GetCount(), 0u);
    EXPECT_EQ(mask.GetBlockCount(), 0u);
    EXPECT_FALSE(mask.IsUsingHeap());

    mask.SetCount(1);
    EXPECT_EQ(mask.GetBlockCount(), 1u);
    EXPECT_FALSE(mask.IsUsingHeap());
    mask.SetBit(0);
    EXPECT_TRUE(mask.GetBit(0));

    mask.SetCount(32);
    EXPECT_EQ(mask.GetBlockCount(), 1u);
    EXPECT_FALSE(mask.IsUsingHeap());
    EXPECT_FALSE(mask.GetBit(0));

    mask.SetCount(33);
    EXPECT_EQ(mask.GetBlockCount(), 2u);
    EXPECT_FALSE(mask.IsUsingHeap());

    mask.SetCount(2048);
    EXPECT_EQ(mask.GetBlockCount(), 64u);
    EXPECT_FALSE(mask.IsUsingHeap());
    mask.SetBit(2047);
    EXPECT_TRUE(mask.GetBit(2047));

    // Crossing 2048 transitions cleanly to heap
    mask.SetCount(2049);
    EXPECT_EQ(mask.GetBlockCount(), 65u);
    EXPECT_TRUE(mask.IsUsingHeap());
    mask.SetBit(2048);
    EXPECT_TRUE(mask.GetBit(2048));

    // Shrinking back from heap to inline frees heap buffer and clears bits
    mask.SetCount(64);
    EXPECT_EQ(mask.GetBlockCount(), 2u);
    EXPECT_FALSE(mask.IsUsingHeap());
    EXPECT_FALSE(mask.GetBit(0));

    // Shrinking to zero stays valid
    mask.SetCount(0);
    EXPECT_EQ(mask.GetBlockCount(), 0u);
    EXPECT_FALSE(mask.IsUsingHeap());
}

// cppcheck-suppress syntaxError
TEST(UpdateMaskTest, StackStorageAndBitExactPacketParity)
{
    UpdateMask playerMask;
    playerMask.SetCount(PLAYER_END);
    EXPECT_FALSE(playerMask.IsUsingHeap());
    EXPECT_EQ(playerMask.GetCount(), static_cast<uint32>(PLAYER_END));
    EXPECT_EQ(playerMask.GetBlockCount(), (static_cast<uint32>(PLAYER_END) + 31u) / 32u);

    uint32 const testBits[] = { 0u, 1u, 17u, 31u, 32u, 33u, 63u, 64u, 147u, 511u, 512u, PLAYER_END - 1u };
    for (uint32 bit : testBits)
        playerMask.SetBit(bit);

    for (uint32 bit : testBits)
        EXPECT_TRUE(playerMask.GetBit(bit));

    playerMask.UnsetBit(32u);
    EXPECT_FALSE(playerMask.GetBit(32u));

    ByteBuffer actual;
    playerMask.AppendToPacket(&actual);

    ByteBuffer expected;
    for (uint32 block = 0; block < playerMask.GetBlockCount(); ++block)
    {
        uint32 word = 0;
        for (uint32 j = 0; j < 32; ++j)
        {
            uint32 const idx = block * 32u + j;
            if (idx < playerMask.GetCount() && playerMask.GetBit(idx))
                word |= (uint32(1) << j);
        }

        expected << word;
    }

    ASSERT_EQ(actual.size(), expected.size());
    EXPECT_EQ(std::memcmp(actual.contents(), expected.contents(), actual.size()), 0);

    // Bitwise operators including unequal count fallback
    UpdateMask smallMask;
    smallMask.SetCount(64);
    smallMask.SetBit(17u);
    smallMask.SetBit(40u);

    UpdateMask combined = playerMask | smallMask;
    EXPECT_TRUE(combined.GetBit(17u));
    EXPECT_TRUE(combined.GetBit(40u));
    EXPECT_TRUE(combined.GetBit(PLAYER_END - 1u));

    UpdateMask intersected = playerMask;
    intersected &= smallMask;
    EXPECT_TRUE(intersected.GetBit(17u));
    EXPECT_FALSE(intersected.GetBit(40u));
    EXPECT_FALSE(intersected.GetBit(PLAYER_END - 1u));

    // Heap fallback beyond 2048 bits
    UpdateMask hugeMask;
    hugeMask.SetCount(3000);
    EXPECT_TRUE(hugeMask.IsUsingHeap());
    hugeMask.SetBit(2999u);
    EXPECT_TRUE(hugeMask.GetBit(2999u));

    UpdateMask movedMask(std::move(hugeMask));
    EXPECT_TRUE(movedMask.IsUsingHeap());
    EXPECT_TRUE(movedMask.GetBit(2999u));
}

// cppcheck-suppress syntaxError
TEST(UpdateDataTest, AddRawBlockMatchesAddUpdateBlockByteForByte)
{
    ByteBuffer sampleBlock;
    sampleBlock << uint8(UPDATETYPE_VALUES);
    sampleBlock << uint8(0x01) << uint8(0x2A);
    sampleBlock << uint8(1) << uint32(0x00000001) << uint32(0x12345678);

    UpdateData viaByteBuffer;
    viaByteBuffer.AddUpdateBlock(sampleBlock);

    UpdateData viaRawBlock;
    viaRawBlock.Reserve(sampleBlock.size());
    viaRawBlock.AddRawBlock(nullptr, 10);
    viaRawBlock.AddRawBlock(sampleBlock.contents(), 0);
    EXPECT_FALSE(viaRawBlock.HasData());
    viaRawBlock.AddRawBlock(sampleBlock.contents(), sampleBlock.size());
    EXPECT_TRUE(viaRawBlock.HasData());

    WorldPacket pktA;
    WorldPacket pktB;
    ASSERT_TRUE(viaByteBuffer.BuildPacket(pktA));
    ASSERT_TRUE(viaRawBlock.BuildPacket(pktB));

    ASSERT_EQ(pktA.size(), pktB.size());
    EXPECT_EQ(std::memcmp(pktA.contents(), pktB.contents(), pktA.size()), 0);
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, FiveVisibilityClassesAndArenaCacheInvalidation)
{
    BroadcastTestPlayer* owner = CreateBroadcastPlayer(10, "Owner");
    BroadcastTestPlayer* partyMate = CreateBroadcastPlayer(11, "PartyMate");
    BroadcastTestPlayer* empathyCaster = CreateBroadcastPlayer(12, "EmpathyCaster");
    BroadcastTestPlayer* bystander = CreateBroadcastPlayer(13, "Bystander");

    Group group;
    owner->GetGroupRef().link(&group, owner);
    partyMate->GetGroupRef().link(&group, partyMate);

    // Test all 5 observer classes:
    // 1. Player self -> UF_FLAG_PRIVATE (sees PLAYER_FIELD_COINAGE, UF_FLAG_PRIVATE)
    // 2. Party member -> UF_FLAG_PARTY_MEMBER (sees UNIT_FIELD_POWER_REGEN_FLAT_MODIFIER or PLAYER_QUEST_LOG_1_1)
    // 3. Public bystander -> UF_FLAG_PUBLIC only
    owner->ClearUpdateMask(false);
    owner->SetUInt32Value(UNIT_FIELD_HEALTH, 4321);
    owner->SetUInt32Value(PLAYER_QUEST_LOG_1_1, 7777);
    owner->SetUInt32Value(PLAYER_FIELD_COINAGE, 99999);
    owner->InvalidateValuesUpdateCache();

    owner->GetObjectVisibilityContainer().LinkWorldObjectVisibility(partyMate);
    partyMate->GetObjectVisibilityContainer().LinkWorldObjectVisibility(owner);
    bystander->GetObjectVisibilityContainer().LinkWorldObjectVisibility(owner);

    FrameArena arena;
    UpdateDataMapType dataMap;
    owner->BuildValuesUpdateForObservers(dataMap, arena);

    ASSERT_EQ(dataMap.count(owner), 1u);
    ASSERT_EQ(dataMap.count(partyMate), 1u);
    ASSERT_EQ(dataMap.count(bystander), 1u);

    WorldPacket selfPkt;
    WorldPacket partyPkt;
    WorldPacket pubPkt;
    dataMap[owner].BuildPacket(selfPkt);
    dataMap[partyMate].BuildPacket(partyPkt);
    dataMap[bystander].BuildPacket(pubPkt);

    DecodedValuesBlock selfDec = DecodeSingleUpdateValuesPacket(selfPkt);
    DecodedValuesBlock partyDec = DecodeSingleUpdateValuesPacket(partyPkt);
    DecodedValuesBlock pubDec = DecodeSingleUpdateValuesPacket(pubPkt);

    EXPECT_EQ(selfDec.Fields[UNIT_FIELD_HEALTH], 4321u);
    EXPECT_EQ(selfDec.Fields[PLAYER_QUEST_LOG_1_1], 7777u);
    EXPECT_EQ(selfDec.Fields[PLAYER_FIELD_COINAGE], 99999u);

    EXPECT_EQ(partyDec.Fields[UNIT_FIELD_HEALTH], 4321u);
    EXPECT_EQ(partyDec.Fields[PLAYER_QUEST_LOG_1_1], 7777u);
    EXPECT_EQ(partyDec.Fields.count(PLAYER_FIELD_COINAGE), 0u);

    EXPECT_EQ(pubDec.Fields[UNIT_FIELD_HEALTH], 4321u);
    EXPECT_EQ(pubDec.Fields.count(PLAYER_QUEST_LOG_1_1), 0u);
    EXPECT_EQ(pubDec.Fields.count(PLAYER_FIELD_COINAGE), 0u);

    // 4 & 5. Pet/summon with UF_FLAG_OWNER + UF_FLAG_SPECIAL_INFO (SPELL_AURA_EMPATHY)
    BroadcastTestCreature* minion = CreateBroadcastCreature(20, 50001, FACTION_ALLIANCE_TEST);
    minion->SetOwnerGUID(owner->GetGUID());
    minion->SetDynamicFlag(UNIT_DYNFLAG_SPECIALINFO);

    std::unique_ptr<SpellInfo> empathyInfo = SpellInfoBuilder()
        .WithId(90701)
        .WithEffect(0, SPELL_EFFECT_APPLY_AURA, SPELL_AURA_EMPATHY)
        .BuildUnique();
    empathyInfo->DurationEntry = &_durationEntry;
    Aura* empathyAura = empathyCaster->AddAura(empathyInfo.get(), 0x1, minion);
    ASSERT_NE(empathyAura, nullptr);

    minion->ClearUpdateMask(false);
    minion->SetUInt32Value(UNIT_FIELD_HEALTH, 5555);
    minion->SetUInt32Value(UNIT_FIELD_PETEXPERIENCE, 888); // UF_FLAG_OWNER
    minion->SetUInt32Value(UNIT_FIELD_RESISTANCES, 123);    // UF_FLAG_PRIVATE | UF_FLAG_OWNER | UF_FLAG_SPECIAL_INFO
    minion->InvalidateValuesUpdateCache();

    arena.Reset();
    UpdateData ownerData;
    UpdateData empathyData;
    UpdateData bystanderData;
    minion->BuildValuesUpdateBlockWithArena(&ownerData, owner, arena);
    minion->BuildValuesUpdateBlockWithArena(&empathyData, empathyCaster, arena);
    minion->BuildValuesUpdateBlockWithArena(&bystanderData, bystander, arena);

    WorldPacket ownerPkt;
    WorldPacket empPkt;
    WorldPacket bystPkt;
    ownerData.BuildPacket(ownerPkt);
    empathyData.BuildPacket(empPkt);
    bystanderData.BuildPacket(bystPkt);

    DecodedValuesBlock ownerDec = DecodeSingleUpdateValuesPacket(ownerPkt);
    DecodedValuesBlock empDec = DecodeSingleUpdateValuesPacket(empPkt);
    DecodedValuesBlock bystDec = DecodeSingleUpdateValuesPacket(bystPkt);

    EXPECT_EQ(ownerDec.Fields[UNIT_FIELD_PETEXPERIENCE], 888u);
    EXPECT_EQ(ownerDec.Fields[UNIT_FIELD_RESISTANCES], 123u);
    EXPECT_EQ(empDec.Fields.count(UNIT_FIELD_PETEXPERIENCE), 0u);
    EXPECT_EQ(empDec.Fields[UNIT_FIELD_RESISTANCES], 123u);
    EXPECT_EQ(bystDec.Fields.count(UNIT_FIELD_PETEXPERIENCE), 0u);
    EXPECT_EQ(bystDec.Fields.count(UNIT_FIELD_RESISTANCES), 0u);

    // Arena reset must invalidate arena-backed cache slots cleanly
    arena.Reset();
    minion->SetUInt32Value(UNIT_FIELD_HEALTH, 6666);
    UpdateData afterResetData;
    minion->BuildValuesUpdateBlockWithArena(&afterResetData, bystander, arena);
    WorldPacket afterResetPkt;
    afterResetData.BuildPacket(afterResetPkt);
    DecodedValuesBlock afterResetDec = DecodeSingleUpdateValuesPacket(afterResetPkt);
    EXPECT_EQ(afterResetDec.Fields[UNIT_FIELD_HEALTH], 6666u);

    empathyAura->Remove();
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, UnitFieldAuraStatePerCasterConflagrate)
{
    BroadcastTestPlayer* warlock = CreateBroadcastPlayer(30, "Warlock");
    BroadcastTestPlayer* otherPlayer = CreateBroadcastPlayer(31, "OtherPlayer");
    BroadcastTestCreature* target = CreateBroadcastCreature(32, 50002, FACTION_HORDE_TEST);

    std::unique_ptr<SpellInfo> immolateInfo = SpellInfoBuilder()
        .WithId(90702)
        .WithSpellFamilyName(SPELLFAMILY_WARLOCK)
        .WithSpellFamilyFlags(4, 0, 0)
        .WithEffect(0, SPELL_EFFECT_APPLY_AURA, SPELL_AURA_PERIODIC_DAMAGE)
        .BuildUnique();
    immolateInfo->DurationEntry = &_durationEntry;
    immolateInfo->_auraState = AURA_STATE_CONFLAGRATE;

    Aura* immolate = warlock->AddAura(immolateInfo.get(), 0x1, target);
    ASSERT_NE(immolate, nullptr);
    ASSERT_TRUE(target->HasFlag(UNIT_FIELD_AURASTATE, 1u << (AURA_STATE_CONFLAGRATE - 1)));

    // Even after clearing update mask, per-caster aura state forces UNIT_FIELD_AURASTATE into update block
    target->ClearUpdateMask(false);
    target->InvalidateValuesUpdateCache();

    FrameArena arena;
    UpdateData warlockData;
    UpdateData otherData;
    target->BuildValuesUpdateBlockWithArena(&warlockData, warlock, arena);
    target->BuildValuesUpdateBlockWithArena(&otherData, otherPlayer, arena);

    WorldPacket warlockPkt;
    WorldPacket otherPkt;
    warlockData.BuildPacket(warlockPkt);
    otherData.BuildPacket(otherPkt);

    DecodedValuesBlock warlockDec = DecodeSingleUpdateValuesPacket(warlockPkt);
    DecodedValuesBlock otherDec = DecodeSingleUpdateValuesPacket(otherPkt);

    uint32 const conflagBit = uint32(1) << (AURA_STATE_CONFLAGRATE - 1);
    ASSERT_EQ(warlockDec.Fields.count(UNIT_FIELD_AURASTATE), 1u);
    ASSERT_EQ(otherDec.Fields.count(UNIT_FIELD_AURASTATE), 1u);
    EXPECT_NE(warlockDec.Fields[UNIT_FIELD_AURASTATE] & conflagBit, 0u);
    EXPECT_EQ(otherDec.Fields[UNIT_FIELD_AURASTATE] & conflagBit, 0u);

    immolate->Remove();
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, UnitNpcFlagsSpellClickVendorTrainerAndInstantTaxi)
{
    BroadcastTestPlayer* player = CreateBroadcastPlayer(40, "NpcObserver");
    BroadcastTestCreature* npc = CreateBroadcastCreature(41, 50003, FACTION_ALLIANCE_TEST);

    ON_CALL(*GetWorldMock(), getIntConfig(CONFIG_INSTANT_TAXI)).WillByDefault(Return(2));

    npc->ClearUpdateMask(false);
    npc->ReplaceAllNpcFlags(NPCFlags(UNIT_NPC_FLAG_FLIGHTMASTER | UNIT_NPC_FLAG_SPELLCLICK |
        UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_TRAINER));
    npc->InvalidateValuesUpdateCache();

    FrameArena arena;
    UpdateData data;
    npc->BuildValuesUpdateBlockWithArena(&data, player, arena);

    WorldPacket pkt;
    data.BuildPacket(pkt);
    DecodedValuesBlock dec = DecodeSingleUpdateValuesPacket(pkt);
    ASSERT_EQ(dec.Fields.count(UNIT_NPC_FLAGS), 1u);

    uint32 const flags = dec.Fields[UNIT_NPC_FLAGS];
    // Instant taxi = 2 adds UNIT_NPC_FLAG_GOSSIP to flightmasters
    EXPECT_NE(flags & UNIT_NPC_FLAG_GOSSIP, 0u);
    EXPECT_NE(flags & UNIT_NPC_FLAG_FLIGHTMASTER, 0u);
    // Without spellclick entry in ObjectMgr, CanSeeSpellClickOn returns false -> stripped
    EXPECT_EQ(flags & UNIT_NPC_FLAG_SPELLCLICK, 0u);
    // Without vendor conditions or gossip menu restrictions in ObjectMgr, CanSeeVendor returns true -> preserved
    EXPECT_NE(flags & UNIT_NPC_FLAG_VENDOR, 0u);
    EXPECT_NE(flags & UNIT_NPC_FLAG_REPAIR, 0u);
    // Without trainer restriction in ObjectMgr, CanSeeTrainer returns true -> preserved
    EXPECT_NE(flags & UNIT_NPC_FLAG_TRAINER, 0u);
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, UnitFieldFlagsGMSelectableAndDisplayIdTrigger)
{
    BroadcastTestPlayer* gm = CreateBroadcastPlayer(50, "GMObserver", SEC_GAMEMASTER);
    gm->SetGMFlagForTest(true);
    BroadcastTestPlayer* normal = CreateBroadcastPlayer(51, "NormalObserver", SEC_PLAYER);

    CreatureTemplate triggerTmpl;
    triggerTmpl.Entry = 50004;
    triggerTmpl.faction = FACTION_ALLIANCE_TEST;
    triggerTmpl.flags_extra = CREATURE_FLAG_EXTRA_TRIGGER;

    BroadcastTestCreature* trigger = CreateBroadcastCreature(52, 50004, FACTION_ALLIANCE_TEST);
    trigger->SetCreatureTemplateForTest(&triggerTmpl);

    trigger->ClearUpdateMask(false);
    trigger->SetUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
    trigger->SetUInt32Value(UNIT_FIELD_DISPLAYID, 12345);
    trigger->InvalidateValuesUpdateCache();

    FrameArena arena;
    UpdateData gmData;
    UpdateData normalData;
    trigger->BuildValuesUpdateBlockWithArena(&gmData, gm, arena);
    trigger->BuildValuesUpdateBlockWithArena(&normalData, normal, arena);

    WorldPacket gmPkt;
    WorldPacket normalPkt;
    gmData.BuildPacket(gmPkt);
    normalData.BuildPacket(normalPkt);

    DecodedValuesBlock gmDec = DecodeSingleUpdateValuesPacket(gmPkt);
    DecodedValuesBlock normalDec = DecodeSingleUpdateValuesPacket(normalPkt);

    // UNIT_FIELD_FLAGS: GM has UNIT_FLAG_NOT_SELECTABLE stripped; normal player retains it
    EXPECT_EQ(gmDec.Fields[UNIT_FIELD_FLAGS] & UNIT_FLAG_NOT_SELECTABLE, 0u);
    EXPECT_NE(normalDec.Fields[UNIT_FIELD_FLAGS] & UNIT_FLAG_NOT_SELECTABLE, 0u);

    // UNIT_FIELD_DISPLAYID: trigger shows visible model to GM, invisible model to non-GM
    EXPECT_EQ(gmDec.Fields[UNIT_FIELD_DISPLAYID], CreatureModel::DefaultVisibleModel.CreatureDisplayID);
    EXPECT_EQ(normalDec.Fields[UNIT_FIELD_DISPLAYID], CreatureModel::DefaultInvisibleModel.CreatureDisplayID);
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, UnitDynamicFlagsTappedLootableAndTrackUnit)
{
    BroadcastTestPlayer* tapper = CreateBroadcastPlayer(60, "Tapper");
    BroadcastTestPlayer* bystander = CreateBroadcastPlayer(61, "Bystander");
    RegisterInObjectAccessor(tapper);
    RegisterInObjectAccessor(bystander);

    BroadcastTestCreature* mob = CreateBroadcastCreature(62, 50005, FACTION_HORDE_TEST);

    std::unique_ptr<SpellInfo> trackInfo = SpellInfoBuilder()
        .WithId(90703)
        .WithAttributesEx3(SPELL_ATTR3_ALLOW_AURA_WHILE_DEAD)
        .WithEffect(0, SPELL_EFFECT_APPLY_AURA, SPELL_AURA_MOD_STALKED)
        .BuildUnique();
    trackInfo->DurationEntry = &_durationEntry;
    Aura* stalkedAura = tapper->AddAura(trackInfo.get(), 0x1, mob);
    ASSERT_NE(stalkedAura, nullptr);
    ASSERT_TRUE(mob->HasAuraTypeWithCaster(SPELL_AURA_MOD_STALKED, tapper->GetGUID()));

    mob->SetAlive(false);
    mob->LowerPlayerDamageReq(100000, true);
    mob->loot.gold = 500;
    mob->SetLootRecipientGuidForTest(tapper->GetGUID());

    mob->ClearUpdateMask(false);
    mob->ReplaceAllDynamicFlags(UNIT_DYNFLAG_LOOTABLE | UNIT_DYNFLAG_TRACK_UNIT);
    mob->InvalidateValuesUpdateCache();

    FrameArena arena;
    UpdateData tapperData;
    UpdateData bystanderData;
    mob->BuildValuesUpdateBlockWithArena(&tapperData, tapper, arena);
    mob->BuildValuesUpdateBlockWithArena(&bystanderData, bystander, arena);

    WorldPacket tapperPkt;
    WorldPacket bystanderPkt;
    tapperData.BuildPacket(tapperPkt);
    bystanderData.BuildPacket(bystanderPkt);

    DecodedValuesBlock tapperDec = DecodeSingleUpdateValuesPacket(tapperPkt);
    DecodedValuesBlock bystanderDec = DecodeSingleUpdateValuesPacket(bystanderPkt);

    uint32 const tapperDyn = tapperDec.Fields[UNIT_DYNAMIC_FLAGS];
    uint32 const bystanderDyn = bystanderDec.Fields[UNIT_DYNAMIC_FLAGS];

    EXPECT_NE(tapperDyn & UNIT_DYNFLAG_TAPPED, 0u);
    EXPECT_NE(tapperDyn & UNIT_DYNFLAG_TAPPED_BY_PLAYER, 0u);
    EXPECT_NE(tapperDyn & UNIT_DYNFLAG_LOOTABLE, 0u);
    EXPECT_NE(tapperDyn & UNIT_DYNFLAG_TRACK_UNIT, 0u);

    EXPECT_NE(bystanderDyn & UNIT_DYNFLAG_TAPPED, 0u);
    EXPECT_EQ(bystanderDyn & UNIT_DYNFLAG_TAPPED_BY_PLAYER, 0u);
    EXPECT_EQ(bystanderDyn & UNIT_DYNFLAG_LOOTABLE, 0u);
    EXPECT_EQ(bystanderDyn & UNIT_DYNFLAG_TRACK_UNIT, 0u);

    stalkedAura->Remove();
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, UnitFieldBytes2AndFactionTemplateCrossFactionAndSpectator)
{
    BroadcastTestPlayer* alliance = CreateBroadcastPlayer(70, "AllianceMember");
    BroadcastTestPlayer* horde = CreateBroadcastPlayer(71, "HordeMember");
    BroadcastTestPlayer* spectator = CreateBroadcastPlayer(72, "ArenaSpectator");
    BroadcastTestPlayer* gmSpectator = CreateBroadcastPlayer(73, "GMSpectator");

    alliance->SetUInt32Value(UNIT_FIELD_FACTIONTEMPLATE, FACTION_ALLIANCE_TEST);
    horde->SetUInt32Value(UNIT_FIELD_FACTIONTEMPLATE, FACTION_HORDE_TEST);
    spectator->SetUInt32Value(UNIT_FIELD_FACTIONTEMPLATE, FACTION_HORDE_TEST);
    gmSpectator->SetUInt32Value(UNIT_FIELD_FACTIONTEMPLATE, FACTION_HORDE_TEST);

    Group group;
    alliance->GetGroupRef().link(&group, alliance);
    horde->GetGroupRef().link(&group, horde);

    ON_CALL(*GetWorldMock(), getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GROUP)).WillByDefault(Return(true));
    GetTestMap()->SetMapType(MAP_ARENA);
    spectator->SetSpectatorFlagForTest(true);
    gmSpectator->SetGMSpectatorFlagForTest(true);

    uint32 const rawBytes2 = ((UNIT_BYTE2_FLAG_PVP | UNIT_BYTE2_FLAG_FFA_PVP | UNIT_BYTE2_FLAG_SANCTUARY) << 8) | 0x01;
    alliance->ClearUpdateMask(false);
    alliance->SetUInt32Value(UNIT_FIELD_BYTES_2, rawBytes2);
    alliance->ForceValuesUpdateAtIndex(UNIT_FIELD_FACTIONTEMPLATE);
    alliance->InvalidateValuesUpdateCache();

    FrameArena arena;
    UpdateData selfData;
    UpdateData hordeData;
    UpdateData specData;
    UpdateData gmSpecData;
    alliance->BuildValuesUpdateBlockWithArena(&selfData, alliance, arena);
    alliance->BuildValuesUpdateBlockWithArena(&hordeData, horde, arena);
    alliance->BuildValuesUpdateBlockWithArena(&specData, spectator, arena);
    alliance->BuildValuesUpdateBlockWithArena(&gmSpecData, gmSpectator, arena);

    WorldPacket selfPkt;
    WorldPacket hordePkt;
    WorldPacket specPkt;
    WorldPacket gmSpecPkt;
    selfData.BuildPacket(selfPkt);
    hordeData.BuildPacket(hordePkt);
    specData.BuildPacket(specPkt);
    gmSpecData.BuildPacket(gmSpecPkt);

    DecodedValuesBlock selfDec = DecodeSingleUpdateValuesPacket(selfPkt);
    DecodedValuesBlock hordeDec = DecodeSingleUpdateValuesPacket(hordePkt);
    DecodedValuesBlock specDec = DecodeSingleUpdateValuesPacket(specPkt);
    DecodedValuesBlock gmSpecDec = DecodeSingleUpdateValuesPacket(gmSpecPkt);

    EXPECT_EQ(selfDec.Fields[UNIT_FIELD_BYTES_2], rawBytes2);
    EXPECT_EQ(selfDec.Fields[UNIT_FIELD_FACTIONTEMPLATE], FACTION_ALLIANCE_TEST);

    // Cross-faction raid member sees only sanctuary bit in byte 1 and target's own faction
    EXPECT_EQ(hordeDec.Fields[UNIT_FIELD_BYTES_2], rawBytes2 & (UNIT_BYTE2_FLAG_SANCTUARY << 8));
    EXPECT_EQ(hordeDec.Fields[UNIT_FIELD_FACTIONTEMPLATE], FACTION_HORDE_TEST);

    // Arena spectator sees PvP/FFA/Sanctuary cleared and target's own faction
    EXPECT_EQ(specDec.Fields[UNIT_FIELD_BYTES_2], rawBytes2 & 0xFFFFF2FFu);
    EXPECT_EQ(specDec.Fields[UNIT_FIELD_FACTIONTEMPLATE], FACTION_HORDE_TEST);

    // GM spectator sees target's own faction
    EXPECT_EQ(gmSpecDec.Fields[UNIT_FIELD_FACTIONTEMPLATE], FACTION_HORDE_TEST);
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, GameObjectDynamicAndChestGroupLootFlags)
{
    BroadcastTestPlayer* questPlayer = CreateBroadcastPlayer(80, "QuestPlayer");
    BroadcastTestPlayer* normalPlayer = CreateBroadcastPlayer(81, "NormalPlayer");
    BroadcastTestPlayer* gmPlayer = CreateBroadcastPlayer(82, "GMPlayer", SEC_GAMEMASTER);
    gmPlayer->SetGMFlagForTest(true);

    ON_CALL(*GetWorldMock(), getBoolConfig(CONFIG_OBJECT_SPARKLES)).WillByDefault(Return(true));

    // 1. GAMEOBJECT_DYNAMIC on goober with quest requirement
    GameObjectTemplate gooberTmpl{};
    gooberTmpl.entry = 90801;
    gooberTmpl.type = GAMEOBJECT_TYPE_GOOBER;
    gooberTmpl.goober.questId = 90850;
    gooberTmpl.IsForQuests = true;

    QuestStatusData incompleteQuest{};
    incompleteQuest.Status = QUEST_STATUS_INCOMPLETE;
    questPlayer->getQuestStatusMap()[90850] = incompleteQuest;

    BroadcastTestGameObject goober;
    goober.InitForTest(801, &gooberTmpl, GetTestMap());
    goober.ClearUpdateMask(false);
    goober.ForceValuesUpdateAtIndex(GAMEOBJECT_DYNAMIC);

    ByteBuffer qBuf;
    ByteBuffer nBuf;
    ByteBuffer gmBuf;
    goober.BuildValuesUpdate(UPDATETYPE_VALUES, &qBuf, questPlayer);
    goober.BuildValuesUpdate(UPDATETYPE_VALUES, &nBuf, normalPlayer);
    goober.BuildValuesUpdate(UPDATETYPE_VALUES, &gmBuf, gmPlayer);

    DecodedValuesBlock qDec = DecodeValuesPayload(qBuf);
    DecodedValuesBlock nDec = DecodeValuesPayload(nBuf);
    DecodedValuesBlock gmDec = DecodeValuesPayload(gmBuf);

    uint16 const qDyn = static_cast<uint16>(qDec.Fields[GAMEOBJECT_DYNAMIC] & 0xFFFFu);
    uint16 const nDyn = static_cast<uint16>(nDec.Fields[GAMEOBJECT_DYNAMIC] & 0xFFFFu);
    uint16 const gmDyn = static_cast<uint16>(gmDec.Fields[GAMEOBJECT_DYNAMIC] & 0xFFFFu);

    EXPECT_EQ(qDyn, static_cast<uint16>(GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_SPARKLE));
    EXPECT_EQ(nDyn, 0u);
    EXPECT_EQ(gmDyn, static_cast<uint16>(GO_DYNFLAG_LO_ACTIVATE));
    goober.CleanupForTest();

    // 2. GAMEOBJECT_FLAGS on group-loot chest
    GameObjectTemplate chestTmpl{};
    chestTmpl.entry = 90802;
    chestTmpl.type = GAMEOBJECT_TYPE_CHEST;
    chestTmpl.chest.groupLootRules = 1;

    BroadcastTestGameObject chest;
    chest.InitForTest(802, &chestTmpl, GetTestMap());
    chest.SetLootRecipientGuidForTest(questPlayer->GetGUID());
    chest.ClearUpdateMask(false);

    ByteBuffer allowedBuf;
    ByteBuffer deniedBuf;
    chest.BuildValuesUpdate(UPDATETYPE_VALUES, &allowedBuf, questPlayer);
    chest.BuildValuesUpdate(UPDATETYPE_VALUES, &deniedBuf, normalPlayer);

    DecodedValuesBlock allowedDec = DecodeValuesPayload(allowedBuf);
    DecodedValuesBlock deniedDec = DecodeValuesPayload(deniedBuf);

    ASSERT_EQ(allowedDec.Fields.count(GAMEOBJECT_FLAGS), 1u);
    ASSERT_EQ(deniedDec.Fields.count(GAMEOBJECT_FLAGS), 1u);
    EXPECT_EQ(allowedDec.Fields[GAMEOBJECT_FLAGS] & (GO_FLAG_LOCKED | GO_FLAG_NOT_SELECTABLE), 0u);
    EXPECT_EQ(deniedDec.Fields[GAMEOBJECT_FLAGS] & (GO_FLAG_LOCKED | GO_FLAG_NOT_SELECTABLE),
        static_cast<uint32>(GO_FLAG_LOCKED | GO_FLAG_NOT_SELECTABLE));
    chest.CleanupForTest();
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, CorpseBytes1AndBytes2CrossFactionAppearance)
{
    BroadcastTestPlayer* owner = CreateBroadcastPlayer(90, "CorpseOwner");
    BroadcastTestPlayer* allyMate = CreateBroadcastPlayer(91, "SameFactionMate");
    BroadcastTestPlayer* hordeMate = CreateBroadcastPlayer(92, "CrossFactionMate");

    owner->setTeamId(TEAM_ALLIANCE);
    allyMate->setTeamId(TEAM_ALLIANCE);
    hordeMate->setTeamId(TEAM_HORDE);
    hordeMate->setRace(RACE_ORC);
    hordeMate->SetUInt32Value(PLAYER_BYTES, 0x11223344u);
    hordeMate->SetUInt32Value(PLAYER_BYTES_2, 0x00000055u);
    hordeMate->SetByteValue(PLAYER_BYTES_3, 0, GENDER_FEMALE);

    RegisterInObjectAccessor(owner);

    Group group;
    owner->GetGroupRef().link(&group, owner);
    allyMate->GetGroupRef().link(&group, allyMate);
    hordeMate->GetGroupRef().link(&group, hordeMate);

    ON_CALL(*GetWorldMock(), getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GROUP)).WillByDefault(Return(true));

    uint32 const origBytes1 = 0xAA010000u;
    uint32 const origBytes2 = 0xBBCCDDEEu;

    BroadcastTestCorpse corpse;
    corpse.InitForTest(901, owner, GetTestMap());
    corpse.ClearUpdateMask(false);
    corpse.SetUInt32Value(CORPSE_FIELD_BYTES_1, origBytes1);
    corpse.SetUInt32Value(CORPSE_FIELD_BYTES_2, origBytes2);

    ByteBuffer ownerBuf;
    ByteBuffer allyBuf;
    ByteBuffer hordeBuf;
    corpse.BuildValuesUpdate(UPDATETYPE_VALUES, &ownerBuf, owner);
    corpse.BuildValuesUpdate(UPDATETYPE_VALUES, &allyBuf, allyMate);
    corpse.BuildValuesUpdate(UPDATETYPE_VALUES, &hordeBuf, hordeMate);

    DecodedValuesBlock ownerDec = DecodeValuesPayload(ownerBuf);
    DecodedValuesBlock allyDec = DecodeValuesPayload(allyBuf);
    DecodedValuesBlock hordeDec = DecodeValuesPayload(hordeBuf);

    EXPECT_EQ(ownerDec.Fields[CORPSE_FIELD_BYTES_1], origBytes1);
    EXPECT_EQ(ownerDec.Fields[CORPSE_FIELD_BYTES_2], origBytes2);
    EXPECT_EQ(allyDec.Fields[CORPSE_FIELD_BYTES_1], origBytes1);
    EXPECT_EQ(allyDec.Fields[CORPSE_FIELD_BYTES_2], origBytes2);

    uint32 const expectedBytes1 = (0x00u) | (uint32(RACE_ORC) << 8) | (uint32(GENDER_FEMALE) << 16) | (0x44u << 24);
    uint32 const expectedBytes2 = (0x33u) | (0x22u << 8) | (0x11u << 16) | (0x55u << 24);
    EXPECT_EQ(hordeDec.Fields[CORPSE_FIELD_BYTES_1], expectedBytes1);
    EXPECT_EQ(hordeDec.Fields[CORPSE_FIELD_BYTES_2], expectedBytes2);

    corpse.CleanupForTest();
}

// cppcheck-suppress syntaxError
TEST_F(ValuesUpdateBroadcastTest, UnitScriptValuesUpdateHookPatchesPerObserver)
{
    ValuesUpdateHookProbeScript::EnsureRegistered();
    EXPECT_TRUE(sScriptMgr->HasUnitValuesUpdateHooks());

    BroadcastTestPlayer* observerA = CreateBroadcastPlayer(100, "HookObserverA");
    BroadcastTestPlayer* observerB = CreateBroadcastPlayer(101, "HookObserverB");
    BroadcastTestCreature* mob = CreateBroadcastCreature(102, 50006, FACTION_ALLIANCE_TEST);

    ValuesUpdateHookProbeScript::TargetUnit = mob;
    ValuesUpdateHookProbeScript::TrackedField = UNIT_FIELD_LEVEL;
    ValuesUpdateHookProbeScript::BaseValue = 500;
    ValuesUpdateHookProbeScript::PatchCalls = 0;
    ValuesUpdateHookProbeScript::Active = true;

    mob->ClearUpdateMask(false);
    mob->SetUInt32Value(UNIT_FIELD_LEVEL, 81);
    mob->InvalidateValuesUpdateCache();

    FrameArena arena;
    UpdateData dataA;
    UpdateData dataB;
    mob->BuildValuesUpdateBlockWithArena(&dataA, observerA, arena);
    mob->BuildValuesUpdateBlockWithArena(&dataB, observerB, arena);

    WorldPacket pktA;
    WorldPacket pktB;
    dataA.BuildPacket(pktA);
    dataB.BuildPacket(pktB);

    DecodedValuesBlock decA = DecodeSingleUpdateValuesPacket(pktA);
    DecodedValuesBlock decB = DecodeSingleUpdateValuesPacket(pktB);

    EXPECT_EQ(ValuesUpdateHookProbeScript::PatchCalls, 2u);
    EXPECT_EQ(decA.Fields[UNIT_FIELD_LEVEL], 500u + observerA->GetGUID().GetCounter());
    EXPECT_EQ(decB.Fields[UNIT_FIELD_LEVEL], 500u + observerB->GetGUID().GetCounter());
}
