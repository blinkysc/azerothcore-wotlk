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
#include "Battleground.h"
#include "BattlegroundMgr.h"
#include "BattlegroundScore.h"
#include "CharacterDatabase.h"
#include "DatabaseEnv.h"
#include "Define.h"
#include "Group.h"
#include "GroupMgr.h"
#include "MapUpdater.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "Opcodes.h"
#include "Player.h"
#include "PreparedStatement.h"
#include "ScriptDefines/AllBattlegroundScript.h"
#include "ScriptDefines/ServerScript.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SQLOperation.h"
#include "WorldConfig.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "IntegrationTestFixture.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace
{
    constexpr uint32 TEST_BG_INSTANCE_1 = 909501;
    constexpr uint32 TEST_BG_INSTANCE_2 = 909502;

    class GroupPacketCapture : public ServerScript
    {
    public:
        GroupPacketCapture() : ServerScript("BgMapThreadSafetyGroupCapture", { SERVERHOOK_ON_PACKET_SENT }) { }

        void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
        {
            if (!Capturing || session != Session)
                return;

            uint16 const opcode = packet.GetOpcode();
            if (opcode == SMSG_GROUP_LIST
                || opcode == SMSG_GROUP_DESTROYED
                || opcode == SMSG_GROUP_UNINVITE)
                Opcodes.push_back(opcode);
        }

        static void EnsureRegistered()
        {
            if (!Instance)
                Instance = new GroupPacketCapture();
        }

        static void Start(WorldSession const* session)
        {
            Session = session;
            Opcodes.clear();
            Capturing = true;
        }

        static void Stop()
        {
            Capturing = false;
            Session = nullptr;
            Opcodes.clear();
        }

        static std::size_t Count(uint16 opcode)
        {
            std::size_t count = 0;
            for (uint16 sent : Opcodes)
                if (sent == opcode)
                    ++count;

            return count;
        }

        inline static GroupPacketCapture* Instance = nullptr;
        inline static WorldSession const* Session = nullptr;
        inline static bool Capturing = false;
        inline static std::vector<uint16> Opcodes;
    };

    class WorkerCallbackMap : public TestMap
    {
    public:
        void Update(uint32 const /*t_diff*/, uint32 const /*s_diff*/, bool /*thread*/ = true) override
        {
            if (Callback)
                Callback();
        }

        std::function<void()> Callback;
    };

    class TestBattleground : public Battleground
    {
        struct Score : public BattlegroundScore
        {
            explicit Score(ObjectGuid guid) : BattlegroundScore(guid) { }
            void BuildObjectivesBlock(WorldPacket& data) override { data << uint32(0); }
        };

    public:
        void AddTestParticipant(Player* player)
        {
            m_Players[player->GetGUID()] = player;
            PlayerScores[player->GetGUID().GetCounter()] = new Score(player->GetGUID());
        }
    };

    class TestGroup : public Group
    {
    public:
        TestGroup(uint8 groupType, ObjectGuid::LowType groupGuidLow, Player* leader, Battleground* bg = nullptr)
        {
            m_groupType = GroupType(groupType);
            m_guid = ObjectGuid::Create<HighGuid::Group>(groupGuidLow);
            m_leaderGuid = leader->GetGUID();
            m_leaderName = leader->GetName();
            if (bg)
                m_bgGroup = bg;

            if (isRaidGroup())
                _initRaidSubGroupsCounter();
        }

        ~TestGroup()
        {
            m_bgGroup = nullptr;
            m_bfGroup = nullptr;

            for (Player* player : _linkedMembers)
            {
                if (player->GetGroup() == this)
                    player->SetGroup(nullptr);

                if (player->GetOriginalGroup() == this)
                    player->SetOriginalGroup(nullptr);
            }

            while (GroupReference* ref = GetFirstMember())
                ref->unlink();
        }

        void AddCurrentMember(Player* player)
        {
            AddSlot(player->GetGUID(), player->GetName());
            player->SetGroup(this, 0);
            _linkedMembers.push_back(player);
        }

        void AddBattlegroundMember(Player* player)
        {
            AddSlot(player->GetGUID(), player->GetName());
            player->SetBattlegroundOrBattlefieldRaid(this, 0);
            _linkedMembers.push_back(player);
        }

    private:
        void AddSlot(ObjectGuid guid, std::string const& name)
        {
            MemberSlot slot;
            slot.guid = guid;
            slot.name = name;
            slot.group = 0;
            slot.flags = 0;
            slot.roles = 0;
            m_memberSlots.push_back(slot);
            SubGroupCounterIncrease(0);
        }

        std::vector<Player*> _linkedMembers;
    };

    void DrainQueuedCharacterOperations()
    {
        while (SQLOperation* op = CharacterDatabase.PopQueuedOperationForTest())
            delete op;
    }

    class BattlegroundMapThreadSafetyTest : public IntegrationTestFixture
    {
    protected:
        void SetUp() override
        {
            IntegrationTestFixture::SetUp();
            GroupPacketCapture::EnsureRegistered();
            ScriptRegistry<AllBattlegroundScript>::InitEnabledHooksIfNeeded(ALLBATTLEGROUNDHOOK_END);
            CharacterDatabase.InitPreparedStatementSizesForTest(MAX_CHARACTERDATABASE_STATEMENTS, 32);
            DrainQueuedCharacterOperations();

            Leader = CreateTestPlayer(909501, "BgThreadLeader");
            Mate = CreateTestPlayer(909502, "BgThreadMate");
            BgMate = CreateTestPlayer(909503, "BgThreadBgMate");

            ObjectAccessor::AddObject<Player>(Leader);
            ObjectAccessor::AddObject<Player>(Mate);
            ObjectAccessor::AddObject<Player>(BgMate);
        }

        void TearDown() override
        {
            GroupPacketCapture::Stop();
            sGroupMgr->ProcessPendingOriginalGroupRejoins();

            ObjectAccessor::RemoveObject<Player>(BgMate);
            ObjectAccessor::RemoveObject<Player>(Mate);
            ObjectAccessor::RemoveObject<Player>(Leader);

            DrainQueuedCharacterOperations();
            IntegrationTestFixture::TearDown();
        }

        TestPlayer* Leader = nullptr;
        TestPlayer* Mate = nullptr;
        TestPlayer* BgMate = nullptr;
    };
}

// cppcheck-suppress syntaxError
TEST_F(BattlegroundMapThreadSafetyTest, WorkerThreadBgLeaveDefersOriginalGroupRejoinUntilWorldTick)
{
    TestGroup origGroup(GROUPTYPE_NORMAL, 909510, Leader);
    origGroup.AddCurrentMember(Leader);
    origGroup.AddCurrentMember(Mate);
    ASSERT_TRUE(Leader->HasPlayerFlag(PLAYER_FLAGS_GROUP_LEADER));

    TestBattleground bg;
    TestGroup bgRaid(GROUPTYPE_BGRAID, 909511, BgMate, &bg);
    bgRaid.AddCurrentMember(BgMate);
    bgRaid.AddBattlegroundMember(Leader);
    ASSERT_EQ(Leader->GetGroup(), &bgRaid);
    ASSERT_EQ(Leader->GetOriginalGroup(), &origGroup);

    GroupPacketCapture::Start(Leader->GetSession());

    bool ranOnWorker = false;
    MapUpdater updater;
    updater.activate(1);
    WorkerCallbackMap workerMap;
    workerMap.Callback = [&]()
    {
        ranOnWorker = MapUpdater::IsWorkerThread();
        bgRaid.RemoveMember(Leader->GetGUID());
        Leader->RemoveFromWorld();
    };
    updater.schedule_update(workerMap, 0, 0);
    updater.wait();
    updater.deactivate();

    EXPECT_TRUE(ranOnWorker);
    EXPECT_FALSE(MapUpdater::IsWorkerThread());

    // Original group must not be touched before the world thread drains pending rejoins
    EXPECT_EQ(Leader->GetGroup(), nullptr);
    EXPECT_EQ(Leader->GetOriginalGroup(), &origGroup);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 0u);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_DESTROYED), 0u);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_UNINVITE), 0u);

    // Off-world player rejoins on the world thread and defers SMSG_GROUP_LIST until map arrival
    sGroupMgr->ProcessPendingOriginalGroupRejoins();
    EXPECT_EQ(Leader->GetGroup(), &origGroup);
    EXPECT_EQ(Leader->GetOriginalGroup(), nullptr);
    EXPECT_TRUE(Leader->HasPlayerFlag(PLAYER_FLAGS_GROUP_LEADER));
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 0u);

    Leader->AddToWorld();
    Leader->ProcessDelayedOperations();
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 1u);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_DESTROYED), 0u);
}

TEST_F(BattlegroundMapThreadSafetyTest, WorkerThreadInWorldBfLeaveDefersRejoinAndSendsGroupListOnWorldTick)
{
    TestGroup origGroup(GROUPTYPE_NORMAL, 909512, Leader);
    origGroup.AddCurrentMember(Leader);
    origGroup.AddCurrentMember(Mate);
    ASSERT_TRUE(Leader->HasPlayerFlag(PLAYER_FLAGS_GROUP_LEADER));

    auto* bfRaid = new Group();
    bfRaid->SetBattlefieldGroup(reinterpret_cast<Battlefield*>(0x1));
    ASSERT_TRUE(bfRaid->Create(Leader));
    sGroupMgr->AddGroup(bfRaid);
    ASSERT_EQ(Leader->GetGroup(), bfRaid);
    ASSERT_EQ(Leader->GetOriginalGroup(), &origGroup);

    GroupPacketCapture::Start(Leader->GetSession());

    MapUpdater updater;
    updater.activate(1);
    WorkerCallbackMap workerMap;
    workerMap.Callback = [&]()
    {
        bfRaid->RemoveMember(Leader->GetGUID());
    };
    updater.schedule_update(workerMap, 0, 0);
    updater.wait();
    updater.deactivate();

    // Disbanding the 1-member battlefield raid on a worker thread defers relink and skips SMSG_GROUP_DESTROYED
    EXPECT_EQ(Leader->GetGroup(), nullptr);
    EXPECT_EQ(Leader->GetOriginalGroup(), &origGroup);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 0u);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_DESTROYED), 0u);

    // Player stayed in world: world thread relinks and sends SMSG_GROUP_LIST directly
    sGroupMgr->ProcessPendingOriginalGroupRejoins();
    EXPECT_EQ(Leader->GetGroup(), &origGroup);
    EXPECT_EQ(Leader->GetOriginalGroup(), nullptr);
    EXPECT_TRUE(Leader->HasPlayerFlag(PLAYER_FLAGS_GROUP_LEADER));
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 1u);
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_DESTROYED), 0u);
}

TEST_F(BattlegroundMapThreadSafetyTest, WorkerThreadDelayedGroupRestoreDefersGroupListUntilWorldTick)
{
    TestGroup origGroup(GROUPTYPE_NORMAL, 909513, Leader);
    origGroup.AddCurrentMember(Leader);
    origGroup.AddCurrentMember(Mate);

    GroupPacketCapture::Start(Leader->GetSession());

    {
        MapUpdater updater;
        updater.activate(1);
        WorkerCallbackMap workerMap;
        workerMap.Callback = [&]()
        {
            Leader->ScheduleDelayedOperation(DELAYED_BG_GROUP_RESTORE);
            Leader->ProcessDelayedOperations();
            Leader->ScheduleDelayedOperation(DELAYED_BG_GROUP_RESTORE);
            Leader->ProcessDelayedOperations();
        };
        updater.schedule_update(workerMap, 0, 0);
        updater.wait();
        updater.deactivate();
    }

    // Delayed group restore on a worker thread defers SMSG_GROUP_LIST and sends it only once on the world tick
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 0u);

    sGroupMgr->ProcessPendingOriginalGroupRejoins();
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 1u);

    TestBattleground bg;
    TestGroup bgRaid(GROUPTYPE_BGRAID, 909514, BgMate, &bg);
    bgRaid.AddCurrentMember(BgMate);
    bgRaid.AddBattlegroundMember(Leader);
    ASSERT_EQ(Leader->GetGroup(), &bgRaid);

    GroupPacketCapture::Start(Leader->GetSession());

    {
        MapUpdater updater;
        updater.activate(1);
        WorkerCallbackMap workerMap;
        workerMap.Callback = [&]()
        {
            Leader->ScheduleDelayedOperation(DELAYED_BG_GROUP_RESTORE);
            Leader->ProcessDelayedOperations();
        };
        updater.schedule_update(workerMap, 0, 0);
        updater.wait();
        updater.deactivate();
    }

    // Battleground raid does not receive a delayed group list restore
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 0u);

    sGroupMgr->ProcessPendingOriginalGroupRejoins();
    EXPECT_EQ(GroupPacketCapture::Count(SMSG_GROUP_LIST), 0u);
}

TEST_F(BattlegroundMapThreadSafetyTest, ConsecutiveBattlegroundEndsAssignDistinctPvpStatsIds)
{
    ON_CALL(*GetWorldMock(), getBoolConfig(CONFIG_BATTLEGROUND_STORE_STATISTICS_ENABLE))
        .WillByDefault(Return(true));
    sBattlegroundMgr->SetNextPvpStatsBattlegroundId(500);

    TestBattleground bg1;
    bg1.SetBgTypeID(BATTLEGROUND_WS);
    bg1.SetInstanceID(TEST_BG_INSTANCE_1);
    bg1.SetLevelRange(80, 80);
    bg1.SetStatus(STATUS_IN_PROGRESS);
    Leader->SetBattlegroundId(TEST_BG_INSTANCE_1, BATTLEGROUND_WS, 0, false, false, TEAM_ALLIANCE);
    bg1.AddTestParticipant(Leader);

    TestBattleground bg2;
    bg2.SetBgTypeID(BATTLEGROUND_WS);
    bg2.SetInstanceID(TEST_BG_INSTANCE_2);
    bg2.SetLevelRange(80, 80);
    bg2.SetStatus(STATUS_IN_PROGRESS);
    Mate->SetBattlegroundId(TEST_BG_INSTANCE_2, BATTLEGROUND_WS, 0, false, false, TEAM_HORDE);
    bg2.AddTestParticipant(Mate);

    bg1.EndBattleground(PVP_TEAM_ALLIANCE);
    bg2.EndBattleground(PVP_TEAM_HORDE);

    std::vector<uint64> bgRowIds;
    std::vector<uint64> playerRowIds;
    while (SQLOperation* rawOp = CharacterDatabase.PopQueuedOperationForTest())
    {
        std::unique_ptr<SQLOperation> op(rawOp);
        auto* task = dynamic_cast<PreparedStatementTask*>(op.get());
        if (!task)
            continue;

        PreparedStatementBase const* stmt = task->GetStatementForTest();
        if (!stmt || stmt->GetParameters().empty())
            continue;

        auto const* id = std::get_if<uint64>(&stmt->GetParameters()[0].data);
        if (!id)
            continue;

        if (stmt->GetIndex() == CHAR_INS_PVPSTATS_BATTLEGROUND)
            bgRowIds.push_back(*id);
        else if (stmt->GetIndex() == CHAR_INS_PVPSTATS_PLAYER)
            playerRowIds.push_back(*id);
    }

    ASSERT_EQ(bgRowIds.size(), 2u);
    EXPECT_EQ(bgRowIds[0], 500u);
    EXPECT_EQ(bgRowIds[1], 501u);

    ASSERT_EQ(playerRowIds.size(), 2u);
    EXPECT_EQ(playerRowIds[0], 500u);
    EXPECT_EQ(playerRowIds[1], 501u);
}
