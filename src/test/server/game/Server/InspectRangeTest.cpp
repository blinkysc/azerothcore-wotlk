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
#include "ArenaTeam.h"
#include "ArenaTeamMgr.h"
#include "DBCStores.h"
#include "DBCStructure.h"
#include "Define.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptDefines/ArenaTeamScript.h"
#include "ScriptDefines/ServerScript.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "IntegrationTestFixture.h"
#include "TestPlayer.h"
#include "gtest/gtest.h"
#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>

namespace
{
constexpr uint32 TEST_ARENA_TEAM_ID = 99801;
constexpr uint32 TEST_DISPLAY_ID = 99815;

class InspectPacketCapture : public ServerScript
{
public:
    InspectPacketCapture() : ServerScript("InspectPacketCapture", { SERVERHOOK_ON_PACKET_SENT }) { }

    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (session != Session)
            return;

        switch (packet.GetOpcode())
        {
            case SMSG_INSPECT_TALENT:
            case MSG_INSPECT_HONOR_STATS:
            case MSG_INSPECT_ARENA_TEAMS:
            case SMSG_RESPOND_INSPECT_ACHIEVEMENTS:
                SentOpcodes.push_back(packet.GetOpcode());
                break;
            default:
                break;
        }
    }

    static void EnsureRegistered()
    {
        if (!Instance)
            Instance = new InspectPacketCapture();
    }

    static void Clear()
    {
        SentOpcodes.clear();
    }

    static std::size_t Count(uint16 opcode)
    {
        return static_cast<std::size_t>(std::count(SentOpcodes.begin(), SentOpcodes.end(), opcode));
    }

    inline static InspectPacketCapture* Instance = nullptr;
    inline static WorldSession* Session = nullptr;
    inline static std::vector<uint16> SentOpcodes;
};

class TestInspectArenaTeam : public ArenaTeam
{
public:
    TestInspectArenaTeam(uint32 id, ObjectGuid memberGuid)
    {
        TeamId = id;
        Type = ARENA_TEAM_2v2;
        TeamName = "InspectRangeTeam";
        CaptainGuid = memberGuid;

        ArenaTeamMember member{};
        member.Guid = memberGuid;
        member.Name = "InspectTarget";
        member.Class = CLASS_WARRIOR;
        Members.push_back(member);
    }
};

class InspectRangeTest : public IntegrationTestFixture
{
protected:
    void SetUp() override
    {
        IntegrationTestFixture::SetUp();
        ScriptRegistry<ArenaTeamScript>::InitEnabledHooksIfNeeded(ARENATEAMHOOK_END);
        InspectPacketCapture::EnsureRegistered();

        auto* modelData = new CreatureModelDataEntry{};
        modelData->Id = TEST_DISPLAY_ID;
        modelData->Scale = 1.0f;
        modelData->CollisionWidth = 1.0f;
        modelData->CollisionHeight = 2.0f;
        sCreatureModelDataStore.SetEntry(TEST_DISPLAY_ID, modelData);

        auto* displayInfo = new CreatureDisplayInfoEntry{};
        displayInfo->Displayid = TEST_DISPLAY_ID;
        displayInfo->ModelId = TEST_DISPLAY_ID;
        displayInfo->scale = 1.0f;
        sCreatureDisplayInfoStore.SetEntry(TEST_DISPLAY_ID, displayInfo);

        _inspector = CreateTestPlayer(9981, "Inspector");
        _inspector->SetName("Inspector");
        _inspector->SetLevel(80);
        _inspector->SetRaceForTest(RACE_HUMAN);
        _inspector->SetFaction(TEST_FACTION_HOSTILE_TO_MONSTERS);
        _inspector->SetNativeDisplayId(TEST_DISPLAY_ID);
        _inspector->SetDisplayId(TEST_DISPLAY_ID);
        ObjectAccessor::AddObject<::Player>(_inspector);

        _target = CreateTestPlayer(9982, "InspectTarget");
        _target->SetName("InspectTarget");
        _target->SetLevel(80);
        _target->SetRaceForTest(RACE_HUMAN);
        _target->SetFaction(TEST_FACTION_HOSTILE_TO_MONSTERS);
        _target->SetNativeDisplayId(TEST_DISPLAY_ID);
        _target->SetDisplayId(TEST_DISPLAY_ID);
        ObjectAccessor::AddObject<::Player>(_target);

        _team = std::make_unique<TestInspectArenaTeam>(TEST_ARENA_TEAM_ID, _target->GetGUID());
        sArenaTeamMgr->AddArenaTeam(_team.get());
        _target->SetInArenaTeam(TEST_ARENA_TEAM_ID, ARENA_SLOT_2v2, ARENA_TEAM_2v2);

        InspectPacketCapture::Session = _inspector->GetSession();
        InspectPacketCapture::Clear();
    }

    void TearDown() override
    {
        InspectPacketCapture::Session = nullptr;
        InspectPacketCapture::Clear();

        sArenaTeamMgr->RemoveArenaTeam(TEST_ARENA_TEAM_ID);
        _team.reset();

        if (_target)
            ObjectAccessor::RemoveObject<::Player>(_target);

        if (_inspector)
            ObjectAccessor::RemoveObject<::Player>(_inspector);

        IntegrationTestFixture::TearDown();

        sCreatureDisplayInfoStore.SetEntry(TEST_DISPLAY_ID, nullptr);
        sCreatureModelDataStore.SetEntry(TEST_DISPLAY_ID, nullptr);
    }

    void PlaceAndScale(float distance, float scale)
    {
        _inspector->Relocate(0.0f, 0.0f, 0.0f, 0.0f);
        _target->Relocate(distance, 0.0f, 0.0f, 0.0f);
        _inspector->SetObjectScale(scale);
        _target->SetObjectScale(scale);
    }

    void SendAllInspectRequests()
    {
        InspectPacketCapture::Clear();

        WorldPacket inspectPkt(CMSG_INSPECT, 8);
        inspectPkt << _target->GetGUID();
        _inspector->GetSession()->HandleInspectOpcode(inspectPkt);

        WorldPacket honorPkt(MSG_INSPECT_HONOR_STATS, 8);
        honorPkt << _target->GetGUID();
        _inspector->GetSession()->HandleInspectHonorStatsOpcode(honorPkt);

        WorldPacket arenaPkt(MSG_INSPECT_ARENA_TEAMS, 8);
        arenaPkt << _target->GetGUID();
        _inspector->GetSession()->HandleInspectArenaTeamsOpcode(arenaPkt);

        WorldPacket achievePkt(CMSG_QUERY_INSPECT_ACHIEVEMENTS, 9);
        achievePkt << _target->GetPackGUID();
        _inspector->GetSession()->HandleQueryInspectAchievements(achievePkt);
    }

private:
    TestPlayer* _inspector = nullptr;
    TestPlayer* _target = nullptr;
    std::unique_ptr<TestInspectArenaTeam> _team;
};
}

TEST_F(InspectRangeTest, ShrunkPlayersWithinRangeAreAnsweredByAllHandlers)
{
    PlaceAndScale(29.5f, 0.35f);
    SendAllInspectRequests();

    EXPECT_EQ(InspectPacketCapture::Count(SMSG_INSPECT_TALENT), 1u);
    EXPECT_EQ(InspectPacketCapture::Count(MSG_INSPECT_HONOR_STATS), 1u);
    EXPECT_EQ(InspectPacketCapture::Count(MSG_INSPECT_ARENA_TEAMS), 1u);
    EXPECT_EQ(InspectPacketCapture::Count(SMSG_RESPOND_INSPECT_ACHIEVEMENTS), 1u);

    // Distance past the fixed center-to-center cap is still rejected.
    PlaceAndScale(31.5f, 0.35f);
    SendAllInspectRequests();

    EXPECT_EQ(InspectPacketCapture::Count(SMSG_INSPECT_TALENT), 0u);
    EXPECT_EQ(InspectPacketCapture::Count(MSG_INSPECT_HONOR_STATS), 0u);
    EXPECT_EQ(InspectPacketCapture::Count(MSG_INSPECT_ARENA_TEAMS), 0u);
    EXPECT_EQ(InspectPacketCapture::Count(SMSG_RESPOND_INSPECT_ACHIEVEMENTS), 0u);
}

TEST_F(InspectRangeTest, EnlargedPlayersBeyondRangeAreRejectedByAllHandlers)
{
    PlaceAndScale(30.5f, 2.0f);
    SendAllInspectRequests();

    ASSERT_EQ(InspectPacketCapture::Count(SMSG_INSPECT_TALENT), 1u);
    ASSERT_EQ(InspectPacketCapture::Count(MSG_INSPECT_HONOR_STATS), 1u);
    ASSERT_EQ(InspectPacketCapture::Count(MSG_INSPECT_ARENA_TEAMS), 1u);
    ASSERT_EQ(InspectPacketCapture::Count(SMSG_RESPOND_INSPECT_ACHIEVEMENTS), 1u);

    PlaceAndScale(32.5f, 2.0f);
    SendAllInspectRequests();

    EXPECT_EQ(InspectPacketCapture::Count(SMSG_INSPECT_TALENT), 0u);
    EXPECT_EQ(InspectPacketCapture::Count(MSG_INSPECT_HONOR_STATS), 0u);
    EXPECT_EQ(InspectPacketCapture::Count(MSG_INSPECT_ARENA_TEAMS), 0u);
    EXPECT_EQ(InspectPacketCapture::Count(SMSG_RESPOND_INSPECT_ACHIEVEMENTS), 0u);
}
