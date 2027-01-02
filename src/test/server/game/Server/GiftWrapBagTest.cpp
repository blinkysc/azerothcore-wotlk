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
#include "CharacterDatabase.h"
#include "DatabaseEnv.h"
#include "Define.h"
#include "Item.h"
#include "ItemPackets.h"
#include "ItemTemplate.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "SQLOperation.h"
#include "ScriptDefines/ServerScript.h"
#include "SharedDefines.h"
#include "TestPlayer.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "IntegrationTestFixture.h"
#include <cstddef>
#include <gtest/gtest.h>
#include <utility>
#include <vector>

namespace
{
constexpr uint32 ENTRY_WRAPPING_PAPER = 5042;
constexpr uint32 ENTRY_WRAPPED_GIFT   = 5043;

enum GiftWrapBagTestItems : uint32
{
    ITEM_TEST_NORMAL_BAG = 906301,
    ITEM_TEST_MINING_BAG,
    ITEM_TEST_QUIVER,
    ITEM_TEST_SOUL_BAG,
    ITEM_TEST_MINING_PICK,
    ITEM_TEST_ARROW,
    ITEM_TEST_SOUL_ITEM,
    ITEM_TEST_KEY,
    ITEM_TEST_END
};

constexpr uint8 INV_BAG_NORMAL = INVENTORY_SLOT_BAG_START;
constexpr uint8 INV_BAG_MINING = INVENTORY_SLOT_BAG_START + 1;
constexpr uint8 INV_BAG_QUIVER = INVENTORY_SLOT_BAG_START + 2;
constexpr uint8 INV_BAG_SOUL   = INVENTORY_SLOT_BAG_START + 3;
constexpr uint8 BANK_BAG_FIRST = BANK_SLOT_BAG_START;

struct CapturedEquipError
{
    uint8 Code = 0;
    ObjectGuid Item1;
    ObjectGuid Item2;
    uint8 BagSlot = 0;
};

uint16 Pos(uint8 bag, uint8 slot)
{
    return uint16((bag << 8) | slot);
}

class GiftWrapBagErrorCapture : public ServerScript
{
public:
    GiftWrapBagErrorCapture() : ServerScript("GiftWrapBagErrorCapture", { SERVERHOOK_ON_PACKET_SENT }) { }

    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (session != Session || packet.GetOpcode() != SMSG_INVENTORY_CHANGE_FAILURE)
            return;

        WorldPacket copy(packet);
        CapturedEquipError error;
        copy >> error.Code;
        if (error.Code != EQUIP_ERR_OK)
            copy >> error.Item1 >> error.Item2 >> error.BagSlot;

        Errors.push_back(error);
    }

    static void EnsureRegistered()
    {
        if (!Instance)
            Instance = new GiftWrapBagErrorCapture();
    }

    static void Clear()
    {
        Errors.clear();
    }

    inline static GiftWrapBagErrorCapture* Instance = nullptr;
    inline static WorldSession* Session = nullptr;
    inline static std::vector<CapturedEquipError> Errors;
};

ItemTemplate MakeTemplate(uint32 entry, uint32 itemClass, uint32 subClass, uint32 invType, int32 stackable = 1)
{
    ItemTemplate tmpl{};
    tmpl.ItemId = entry;
    tmpl.Class = itemClass;
    tmpl.SubClass = subClass;
    tmpl.InventoryType = invType;
    tmpl.Quality = ITEM_QUALITY_NORMAL;
    tmpl.Stackable = stackable;
    tmpl.AllowableClass = -1;
    tmpl.AllowableRace = -1;
    tmpl.Bonding = NO_BIND;
    return tmpl;
}

void DrainQueuedOperations()
{
    while (SQLOperation* op = CharacterDatabase.PopQueuedOperationForTest())
        delete op;
}

void SendWrapItem(Player* player, Item const* wrapper, Item const* target)
{
    WorldPacket data(CMSG_WRAP_ITEM, 4);
    data << wrapper->GetBagSlot() << wrapper->GetSlot() << target->GetBagSlot() << target->GetSlot();
    WorldPackets::Item::WrapItem packet(std::move(data));
    packet.Read();
    player->GetSession()->HandleWrapItemOpcode(packet);
}

class GiftWrapBagTest : public IntegrationTestFixture
{
protected:
    void SetUp() override
    {
        IntegrationTestFixture::SetUp();
        GiftWrapBagErrorCapture::EnsureRegistered();
        CharacterDatabase.InitPreparedStatementSizesForTest(MAX_CHARACTERDATABASE_STATEMENTS, 32);
        DrainQueuedOperations();

        auto* store = const_cast<std::vector<ItemTemplate*>*>(sObjectMgr->GetItemTemplateStoreFast());
        _oldTemplateSize = store->size();
        if (store->size() < ITEM_TEST_END)
            store->resize(ITEM_TEST_END);

        _savedPaper = (*store)[ENTRY_WRAPPING_PAPER];
        _savedGift = (*store)[ENTRY_WRAPPED_GIFT];

        _paper = MakeTemplate(ENTRY_WRAPPING_PAPER, ITEM_CLASS_CONSUMABLE, 8, INVTYPE_NON_EQUIP, 10);
        _paper.Flags = ITEM_FLAG_IS_WRAPPER;

        _gift = MakeTemplate(ENTRY_WRAPPED_GIFT, ITEM_CLASS_CONSUMABLE, 8, INVTYPE_NON_EQUIP, 1);
        _gift.Flags = ITEM_FLAG_IS_WRAPPER;

        _normalBag = MakeTemplate(ITEM_TEST_NORMAL_BAG, ITEM_CLASS_CONTAINER, ITEM_SUBCLASS_CONTAINER, INVTYPE_BAG);
        _normalBag.ContainerSlots = 8;

        _miningBag = MakeTemplate(
            ITEM_TEST_MINING_BAG, ITEM_CLASS_CONTAINER, ITEM_SUBCLASS_MINING_CONTAINER, INVTYPE_BAG);
        _miningBag.ContainerSlots = 8;
        _miningBag.BagFamily = BAG_FAMILY_MASK_MINING_SUPP;

        _quiver = MakeTemplate(ITEM_TEST_QUIVER, ITEM_CLASS_QUIVER, ITEM_SUBCLASS_QUIVER, INVTYPE_BAG);
        _quiver.ContainerSlots = 8;
        _quiver.BagFamily = BAG_FAMILY_MASK_ARROWS;

        _soulBag = MakeTemplate(ITEM_TEST_SOUL_BAG, ITEM_CLASS_CONTAINER, ITEM_SUBCLASS_SOUL_CONTAINER, INVTYPE_BAG);
        _soulBag.ContainerSlots = 8;
        _soulBag.BagFamily = BAG_FAMILY_MASK_SOUL_SHARDS;

        _miningPick = MakeTemplate(ITEM_TEST_MINING_PICK, ITEM_CLASS_TRADE_GOODS, 0, INVTYPE_NON_EQUIP);
        _miningPick.BagFamily = BAG_FAMILY_MASK_MINING_SUPP;

        _arrow = MakeTemplate(ITEM_TEST_ARROW, ITEM_CLASS_PROJECTILE, ITEM_SUBCLASS_ARROW, INVTYPE_AMMO);
        _arrow.BagFamily = BAG_FAMILY_MASK_ARROWS;

        _soulItem = MakeTemplate(ITEM_TEST_SOUL_ITEM, ITEM_CLASS_MISC, 0, INVTYPE_NON_EQUIP);
        _soulItem.BagFamily = BAG_FAMILY_MASK_SOUL_SHARDS;

        _key = MakeTemplate(ITEM_TEST_KEY, ITEM_CLASS_KEY, ITEM_SUBCLASS_KEY, INVTYPE_NON_EQUIP);
        _key.BagFamily = BAG_FAMILY_MASK_KEYS;

        (*store)[ENTRY_WRAPPING_PAPER] = &_paper;
        (*store)[ENTRY_WRAPPED_GIFT] = &_gift;
        (*store)[ITEM_TEST_NORMAL_BAG] = &_normalBag;
        (*store)[ITEM_TEST_MINING_BAG] = &_miningBag;
        (*store)[ITEM_TEST_QUIVER] = &_quiver;
        (*store)[ITEM_TEST_SOUL_BAG] = &_soulBag;
        (*store)[ITEM_TEST_MINING_PICK] = &_miningPick;
        (*store)[ITEM_TEST_ARROW] = &_arrow;
        (*store)[ITEM_TEST_SOUL_ITEM] = &_soulItem;
        (*store)[ITEM_TEST_KEY] = &_key;

        Tester = CreateTestPlayer(9631, "GiftBagTester");
        Tester->SetLevel(80);
        ObjectAccessor::AddObject<Player>(Tester);

        GiftWrapBagErrorCapture::Session = Tester->GetSession();
        GiftWrapBagErrorCapture::Clear();
    }

    void TearDown() override
    {
        GiftWrapBagErrorCapture::Session = nullptr;
        GiftWrapBagErrorCapture::Clear();

        if (Tester)
            ObjectAccessor::RemoveObject<Player>(Tester);

        DrainQueuedOperations();
        IntegrationTestFixture::TearDown();

        auto* store = const_cast<std::vector<ItemTemplate*>*>(sObjectMgr->GetItemTemplateStoreFast());
        for (uint32 entry = ITEM_TEST_NORMAL_BAG; entry < ITEM_TEST_END; ++entry)
            (*store)[entry] = nullptr;

        (*store)[ENTRY_WRAPPING_PAPER] = _savedPaper;
        (*store)[ENTRY_WRAPPED_GIFT] = _savedGift;
        store->resize(_oldTemplateSize);
    }

    Item* StoreAt(uint8 bag, uint8 slot, uint32 entry, uint32 count = 1)
    {
        ItemPosCountVec dest;
        if (Tester->CanStoreNewItem(bag, slot, dest, entry, count) != EQUIP_ERR_OK)
            return nullptr;

        return Tester->StoreNewItem(dest, entry, false);
    }

    Item* EquipBagAt(uint8 bagSlot, uint32 entry)
    {
        Item* bag = StoreAt(INVENTORY_SLOT_BAG_0, INVENTORY_SLOT_ITEM_END - 1, entry, 1);
        if (!bag)
            return nullptr;

        Tester->SwapItem(bag->GetPos(), Pos(INVENTORY_SLOT_BAG_0, bagSlot));
        GiftWrapBagErrorCapture::Clear();
        return Tester->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot) == bag ? bag : nullptr;
    }

    Item* StoreInBagSlot(uint8 bagSlot, uint8 slot, uint32 entry)
    {
        Item* item = StoreAt(INVENTORY_SLOT_BAG_0, INVENTORY_SLOT_ITEM_END - 1, entry, 1);
        if (!item)
            return nullptr;

        Tester->SwapItem(item->GetPos(), Pos(bagSlot, slot));
        GiftWrapBagErrorCapture::Clear();
        return Tester->GetItemByPos(bagSlot, slot) == item ? item : nullptr;
    }

    TestPlayer* Tester = nullptr;

private:
    ItemTemplate _paper{};
    ItemTemplate _gift{};
    ItemTemplate _normalBag{};
    ItemTemplate _miningBag{};
    ItemTemplate _quiver{};
    ItemTemplate _soulBag{};
    ItemTemplate _miningPick{};
    ItemTemplate _arrow{};
    ItemTemplate _soulItem{};
    ItemTemplate _key{};
    ItemTemplate* _savedPaper = nullptr;
    ItemTemplate* _savedGift = nullptr;
    std::size_t _oldTemplateSize = 0;
};
}

TEST_F(GiftWrapBagTest, SpecialtyBagsRejectWrapWhileNormalBagAllowsSameItem)
{
    Tester->SetBankBagSlotCount(1);

    ASSERT_NE(EquipBagAt(INV_BAG_NORMAL, ITEM_TEST_NORMAL_BAG), nullptr);
    ASSERT_NE(EquipBagAt(INV_BAG_MINING, ITEM_TEST_MINING_BAG), nullptr);
    ASSERT_NE(EquipBagAt(INV_BAG_QUIVER, ITEM_TEST_QUIVER), nullptr);
    ASSERT_NE(EquipBagAt(INV_BAG_SOUL, ITEM_TEST_SOUL_BAG), nullptr);
    ASSERT_NE(EquipBagAt(BANK_BAG_FIRST, ITEM_TEST_MINING_BAG), nullptr);

    Item* paper = StoreAt(INVENTORY_SLOT_BAG_0, INVENTORY_SLOT_ITEM_START, ENTRY_WRAPPING_PAPER, 2);
    ASSERT_NE(paper, nullptr);

    Item* pickInMining = StoreInBagSlot(INV_BAG_MINING, 0, ITEM_TEST_MINING_PICK);
    Item* pickInBankMining = StoreInBagSlot(BANK_BAG_FIRST, 0, ITEM_TEST_MINING_PICK);
    Item* arrowInQuiver = StoreInBagSlot(INV_BAG_QUIVER, 0, ITEM_TEST_ARROW);
    Item* itemInSoulBag = StoreInBagSlot(INV_BAG_SOUL, 0, ITEM_TEST_SOUL_ITEM);
    Item* pickInNormal = StoreInBagSlot(INV_BAG_NORMAL, 0, ITEM_TEST_MINING_PICK);
    ASSERT_NE(pickInMining, nullptr);
    ASSERT_NE(pickInBankMining, nullptr);
    ASSERT_NE(arrowInQuiver, nullptr);
    ASSERT_NE(itemInSoulBag, nullptr);
    ASSERT_NE(pickInNormal, nullptr);

    struct SpecialtyCase
    {
        Item* Target;
        uint32 Entry;
        uint8 BagSlot;
    };

    SpecialtyCase const cases[] =
    {
        { pickInMining, ITEM_TEST_MINING_PICK, INV_BAG_MINING },
        { pickInBankMining, ITEM_TEST_MINING_PICK, BANK_BAG_FIRST },
        { arrowInQuiver, ITEM_TEST_ARROW, INV_BAG_QUIVER },
        { itemInSoulBag, ITEM_TEST_SOUL_ITEM, INV_BAG_SOUL }
    };

    for (SpecialtyCase const& testCase : cases)
    {
        GiftWrapBagErrorCapture::Clear();
        DrainQueuedOperations();

        SendWrapItem(Tester, paper, testCase.Target);

        EXPECT_FALSE(testCase.Target->IsWrapped());
        EXPECT_EQ(testCase.Target->GetEntry(), testCase.Entry);
        EXPECT_EQ(paper->GetCount(), 2u);
        EXPECT_EQ(CharacterDatabase.PopQueuedOperationForTest(), nullptr);
        ASSERT_EQ(GiftWrapBagErrorCapture::Errors.size(), 1u);
        EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].Code, uint8(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG2));
        EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].Item1, testCase.Target->GetGUID());
        EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].Item2, ObjectGuid::Empty);
        EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].BagSlot, testCase.BagSlot);
    }

    GiftWrapBagErrorCapture::Clear();
    DrainQueuedOperations();

    SendWrapItem(Tester, paper, pickInNormal);

    EXPECT_TRUE(pickInNormal->IsWrapped());
    EXPECT_EQ(pickInNormal->GetEntry(), ENTRY_WRAPPED_GIFT);
    EXPECT_EQ(paper->GetCount(), 1u);
    EXPECT_TRUE(GiftWrapBagErrorCapture::Errors.empty());

    SQLOperation* op = CharacterDatabase.PopQueuedOperationForTest();
    EXPECT_NE(op, nullptr);
    delete op;
    DrainQueuedOperations();
}

TEST_F(GiftWrapBagTest, KeyringRejectsWrapWhileNormalBagAllowsSameKey)
{
    ASSERT_NE(EquipBagAt(INV_BAG_NORMAL, ITEM_TEST_NORMAL_BAG), nullptr);

    Item* paper = StoreAt(INVENTORY_SLOT_BAG_0, INVENTORY_SLOT_ITEM_START, ENTRY_WRAPPING_PAPER, 2);
    Item* keyInKeyring = StoreAt(INVENTORY_SLOT_BAG_0, KEYRING_SLOT_START, ITEM_TEST_KEY, 1);
    Item* keyInNormal = StoreAt(INV_BAG_NORMAL, 0, ITEM_TEST_KEY, 1);
    ASSERT_NE(paper, nullptr);
    ASSERT_NE(keyInKeyring, nullptr);
    ASSERT_NE(keyInNormal, nullptr);

    GiftWrapBagErrorCapture::Clear();
    DrainQueuedOperations();

    SendWrapItem(Tester, paper, keyInKeyring);

    EXPECT_FALSE(keyInKeyring->IsWrapped());
    EXPECT_EQ(keyInKeyring->GetEntry(), ITEM_TEST_KEY);
    EXPECT_EQ(paper->GetCount(), 2u);
    EXPECT_EQ(CharacterDatabase.PopQueuedOperationForTest(), nullptr);
    ASSERT_EQ(GiftWrapBagErrorCapture::Errors.size(), 1u);
    EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].Code, uint8(EQUIP_ERR_ITEM_DOESNT_GO_INTO_BAG));
    EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].Item1, keyInKeyring->GetGUID());
    EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].Item2, ObjectGuid::Empty);
    EXPECT_EQ(GiftWrapBagErrorCapture::Errors[0].BagSlot, 0u);

    GiftWrapBagErrorCapture::Clear();
    DrainQueuedOperations();

    SendWrapItem(Tester, paper, keyInNormal);

    EXPECT_TRUE(keyInNormal->IsWrapped());
    EXPECT_EQ(keyInNormal->GetEntry(), ENTRY_WRAPPED_GIFT);
    EXPECT_EQ(paper->GetCount(), 1u);
    EXPECT_TRUE(GiftWrapBagErrorCapture::Errors.empty());

    SQLOperation* op = CharacterDatabase.PopQueuedOperationForTest();
    EXPECT_NE(op, nullptr);
    delete op;
    DrainQueuedOperations();
}
