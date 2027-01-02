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
#include "BankPackets.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DBCStructure.h"
#include "Define.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptDefines/ServerScript.h"
#include "SharedDefines.h"
#include "UnitDefines.h"
#include "UpdateFields.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include "IntegrationTestFixture.h"
#include <array>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace
{
constexpr uint32 TEST_BANKER_ENTRY = 904901;
constexpr uint32 MAX_BANK_BAG_SLOTS = BANK_SLOT_BAG_END - BANK_SLOT_BAG_START;
constexpr uint32 SEVENTH_SLOT_PRICE = 250000;
constexpr uint32 EXTRA_SLOT_PRICE = 999999999;

class BuyBankSlotCapture : public ServerScript
{
public:
    BuyBankSlotCapture() : ServerScript("BuyBankSlotCapture", { SERVERHOOK_ON_PACKET_SENT }) { }

    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (session != Session || packet.GetOpcode() != SMSG_BUY_BANK_SLOT_RESULT)
            return;

        WorldPacket copy(packet);
        uint32 result = 0;
        copy >> result;
        Results.push_back(result);
    }

    static void EnsureRegistered()
    {
        if (!Instance)
            Instance = new BuyBankSlotCapture();
    }

    static void Clear()
    {
        Results.clear();
    }

    inline static BuyBankSlotCapture* Instance = nullptr;
    inline static WorldSession* Session = nullptr;
    inline static std::vector<uint32> Results;
};

class BuyBankSlotLimitTest : public IntegrationTestFixture
{
protected:
    void SetUp() override
    {
        IntegrationTestFixture::SetUp();
        BuyBankSlotCapture::EnsureRegistered();

        constexpr std::array<BankBagSlotPricesEntry, 2> slotPrices =
        {{
            { MAX_BANK_BAG_SLOTS, SEVENTH_SLOT_PRICE },
            { MAX_BANK_BAG_SLOTS + 1, EXTRA_SLOT_PRICE }
        }};

        for (std::size_t i = 0; i < slotPrices.size(); ++i)
        {
            BankBagSlotPricesEntry const* existing = sBankBagSlotPricesStore.LookupEntry(slotPrices[i].ID);
            _savedPrices[i] = existing ? std::optional<BankBagSlotPricesEntry>(*existing) : std::nullopt;
            sBankBagSlotPricesStore.SetEntry(slotPrices[i].ID, new BankBagSlotPricesEntry(slotPrices[i]));
        }

        Tester = CreateTestPlayer(9841, "BankSlotTester");
        Tester->SetName("BankSlotTester");
        Tester->SetByteValue(UNIT_FIELD_BYTES_0, 0, RACE_HUMAN);
        Tester->SetByteValue(UNIT_FIELD_BYTES_0, 1, CLASS_PRIEST);
        Tester->SetFaction(TEST_FACTION_HOSTILE_TO_MONSTERS);
        Tester->setTeamId(TEAM_ALLIANCE);
        Tester->SetLevel(80);
        Tester->SetMaxHealth(1000);
        Tester->SetHealth(1000);
        Tester->Relocate(0.0f, 0.0f, 0.0f, 0.0f);
        ObjectAccessor::AddObject<Player>(Tester);

        Banker = CreateTestCreature(9842, TEST_BANKER_ENTRY, TEST_FACTION_HOSTILE_TO_MONSTERS);
        Banker->ReplaceAllNpcFlags(UNIT_NPC_FLAG_BANKER);
        Banker->Relocate(1.0f, 0.0f, 0.0f, 0.0f);
        GetTestMap()->GetObjectsStore().Insert<Creature>(Banker->GetGUID(), Banker);

        BuyBankSlotCapture::Session = Tester->GetSession();
        BuyBankSlotCapture::Clear();
    }

    void TearDown() override
    {
        BuyBankSlotCapture::Session = nullptr;
        BuyBankSlotCapture::Clear();

        GetTestMap()->GetObjectsStore().Remove<Creature>(Banker->GetGUID());
        ObjectAccessor::RemoveObject<Player>(Tester);

        IntegrationTestFixture::TearDown();

        constexpr std::array<uint32, 2> slotIds = { MAX_BANK_BAG_SLOTS, MAX_BANK_BAG_SLOTS + 1 };
        for (std::size_t i = 0; i < slotIds.size(); ++i)
            sBankBagSlotPricesStore.SetEntry(
                slotIds[i],
                _savedPrices[i] ? new BankBagSlotPricesEntry(*_savedPrices[i]) : nullptr);
    }

    void SendBuyBankSlot()
    {
        WorldPacket raw(CMSG_BUY_BANK_SLOT, 8);
        raw << Banker->GetGUID();
        WorldPackets::Bank::BuyBankSlot packet(std::move(raw));
        packet.Read();
        Tester->GetSession()->HandleBuyBankSlotOpcode(packet);
    }

    TestPlayer* Tester = nullptr;
    TestCreature* Banker = nullptr;

private:
    std::array<std::optional<BankBagSlotPricesEntry>, 2> _savedPrices{};
};
}

// cppcheck-suppress syntaxError
TEST_F(BuyBankSlotLimitTest, SellsSeventhSlotThenRefusesEighthWithEnoughMoney)
{
    uint32 const startMoney = SEVENTH_SLOT_PRICE + EXTRA_SLOT_PRICE + 50000;
    Tester->SetBankBagSlotCount(MAX_BANK_BAG_SLOTS - 1);
    Tester->SetMoney(startMoney);

    SendBuyBankSlot();

    EXPECT_EQ(Tester->GetBankBagSlotCount(), MAX_BANK_BAG_SLOTS);
    EXPECT_EQ(Tester->GetMoney(), startMoney - SEVENTH_SLOT_PRICE);
    ASSERT_EQ(BuyBankSlotCapture::Results.size(), 1u);
    EXPECT_EQ(BuyBankSlotCapture::Results[0], uint32(ERR_BANKSLOT_OK));

    BuyBankSlotCapture::Clear();
    SendBuyBankSlot();

    EXPECT_EQ(Tester->GetBankBagSlotCount(), MAX_BANK_BAG_SLOTS);
    EXPECT_EQ(Tester->GetMoney(), startMoney - SEVENTH_SLOT_PRICE);
    ASSERT_EQ(BuyBankSlotCapture::Results.size(), 1u);
    EXPECT_EQ(BuyBankSlotCapture::Results[0], uint32(ERR_BANKSLOT_FAILED_TOO_MANY));
}

// cppcheck-suppress syntaxError
TEST_F(BuyBankSlotLimitTest, RefusesEighthSlotWithLittleMoney)
{
    uint32 const startMoney = 1000;
    Tester->SetBankBagSlotCount(MAX_BANK_BAG_SLOTS);
    Tester->SetMoney(startMoney);

    SendBuyBankSlot();

    EXPECT_EQ(Tester->GetBankBagSlotCount(), MAX_BANK_BAG_SLOTS);
    EXPECT_EQ(Tester->GetMoney(), startMoney);
    ASSERT_EQ(BuyBankSlotCapture::Results.size(), 1u);
    EXPECT_EQ(BuyBankSlotCapture::Results[0], uint32(ERR_BANKSLOT_FAILED_TOO_MANY));
}
