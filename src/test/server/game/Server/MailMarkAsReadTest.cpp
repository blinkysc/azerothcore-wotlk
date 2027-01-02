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

#include "Common.h"
#include "Creature.h"
#include "Define.h"
#include "GameTime.h"
#include "Mail.h"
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
#include <ctime>
#include <gtest/gtest.h>
#include <vector>

namespace
{
constexpr uint32 TEST_MAILBOX_ENTRY = 904225;

struct NextMailTimeResponse
{
    float NextTime = 0.0f;
    uint32 Count = 0;
};

class MailMarkAsReadPacketCapture : public ServerScript
{
public:
    MailMarkAsReadPacketCapture() : ServerScript("MailMarkAsReadPacketCapture", { SERVERHOOK_ON_PACKET_SENT }) { }

    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (session != Session || packet.GetOpcode() != MSG_QUERY_NEXT_MAIL_TIME)
            return;

        WorldPacket copy(packet);
        NextMailTimeResponse resp;
        copy >> resp.NextTime >> resp.Count;
        NextMailResponses.push_back(resp);
    }

    static void EnsureRegistered()
    {
        if (!Instance)
            Instance = new MailMarkAsReadPacketCapture();
    }

    static void Clear()
    {
        NextMailResponses.clear();
    }

    inline static MailMarkAsReadPacketCapture* Instance = nullptr;
    inline static WorldSession* Session = nullptr;
    inline static std::vector<NextMailTimeResponse> NextMailResponses;
};

class MailMarkAsReadTest : public IntegrationTestFixture
{
protected:
    void SetUp() override
    {
        IntegrationTestFixture::SetUp();
        MailMarkAsReadPacketCapture::EnsureRegistered();

        Receiver = CreateTestPlayer(9966, "Markreadrecv");
        Receiver->SetName("Markreadrecv");
        Receiver->SetByteValue(UNIT_FIELD_BYTES_0, 0, RACE_HUMAN);
        Receiver->SetByteValue(UNIT_FIELD_BYTES_0, 1, CLASS_WARRIOR);
        Receiver->SetFaction(TEST_FACTION_HOSTILE_TO_MONSTERS);
        Receiver->setTeamId(TEAM_ALLIANCE);
        Receiver->SetLevel(80);
        Receiver->Relocate(0.0f, 0.0f, 0.0f, 0.0f);

        Mailbox = CreateTestCreature(9967, TEST_MAILBOX_ENTRY, TEST_FACTION_HOSTILE_TO_MONSTERS);
        Mailbox->SetEntry(TEST_MAILBOX_ENTRY);
        Mailbox->ReplaceAllNpcFlags(NPCFlags(UNIT_NPC_FLAG_MAILBOX));
        Mailbox->Relocate(0.0f, 1.0f, 0.0f, 0.0f);
        GetTestMap()->GetObjectsStore().Insert<Creature>(Mailbox->GetGUID(), Mailbox);

        MailMarkAsReadPacketCapture::Session = Receiver->GetSession();
        MailMarkAsReadPacketCapture::Clear();
    }

    void TearDown() override
    {
        MailMarkAsReadPacketCapture::Session = nullptr;
        MailMarkAsReadPacketCapture::Clear();

        if (Mailbox)
            GetTestMap()->GetObjectsStore().Remove<Creature>(Mailbox->GetGUID());

        IntegrationTestFixture::TearDown();
    }

    Mail* AddMail(uint32 mailId, uint32 senderId, time_t deliverTime, time_t expireTime,
        uint32 checked = MAIL_CHECK_MASK_NONE)
    {
        Mail* mail = new Mail();
        mail->messageID = mailId;
        mail->messageType = MAIL_NORMAL;
        mail->stationery = MAIL_STATIONERY_DEFAULT;
        mail->mailTemplateId = 0;
        mail->sender = senderId;
        mail->receiver = Receiver->GetGUID().GetCounter();
        mail->subject = "Test";
        mail->body = "Body";
        mail->deliver_time = deliverTime;
        mail->expire_time = expireTime;
        mail->money = 0;
        mail->COD = 0;
        mail->checked = checked;
        mail->state = MAIL_STATE_UNCHANGED;
        Receiver->AddMail(mail);
        return mail;
    }

    void SendMarkAsRead(uint32 mailId)
    {
        WorldPacket pkt(CMSG_MAIL_MARK_AS_READ);
        pkt << Mailbox->GetGUID() << mailId;
        Receiver->GetSession()->HandleMailMarkAsRead(pkt);
    }

    void ExpectPendingUnreadCount(uint32 expectedCount)
    {
        MailMarkAsReadPacketCapture::Clear();
        WorldPacket pkt(MSG_QUERY_NEXT_MAIL_TIME);
        Receiver->GetSession()->HandleQueryNextMailTime(pkt);
        ASSERT_EQ(MailMarkAsReadPacketCapture::NextMailResponses.size(), 1u);
        auto const& resp = MailMarkAsReadPacketCapture::NextMailResponses.front();
        EXPECT_FLOAT_EQ(resp.NextTime, 0.0f);
        EXPECT_EQ(resp.Count, expectedCount);
    }

    TestPlayer* Receiver = nullptr;
    TestCreature* Mailbox = nullptr;
};
}

TEST_F(MailMarkAsReadTest, ExpiredMailDoesNotDecrementUnreadCounter)
{
    time_t const now = GameTime::GetGameTime().count();
    Mail* expiredMail = AddMail(8101, 2001, now - 2 * DAY, now - 1);
    Mail* activeMail = AddMail(8102, 2002, now, now);

    Receiver->UpdateNextMailTimeAndUnreads();
    ASSERT_EQ(Receiver->unReadMails, 1u);
    Receiver->m_mailsUpdated = false;

    SendMarkAsRead(expiredMail->messageID);

    EXPECT_EQ(Receiver->unReadMails, 1u);
    EXPECT_EQ(expiredMail->checked, uint32(MAIL_CHECK_MASK_NONE));
    EXPECT_EQ(expiredMail->state, MAIL_STATE_UNCHANGED);
    EXPECT_FALSE(Receiver->m_mailsUpdated);
    ExpectPendingUnreadCount(1u);

    // A mail at the exact delivery and expiry boundary is still readable.
    SendMarkAsRead(activeMail->messageID);

    EXPECT_EQ(Receiver->unReadMails, 0u);
    EXPECT_NE(activeMail->checked & MAIL_CHECK_MASK_READ, 0u);
    EXPECT_EQ(activeMail->state, MAIL_STATE_CHANGED);
    EXPECT_TRUE(Receiver->m_mailsUpdated);
}

TEST_F(MailMarkAsReadTest, AlreadyReadMailDoesNotDecrementUnreadCounter)
{
    time_t const now = GameTime::GetGameTime().count();
    Mail* firstMail = AddMail(8111, 2011, now - 10, now + 30 * DAY);
    AddMail(8112, 2012, now - 10, now + 30 * DAY);

    Receiver->UpdateNextMailTimeAndUnreads();
    ASSERT_EQ(Receiver->unReadMails, 2u);

    SendMarkAsRead(firstMail->messageID);
    ASSERT_EQ(Receiver->unReadMails, 1u);
    ASSERT_NE(firstMail->checked & MAIL_CHECK_MASK_READ, 0u);

    firstMail->state = MAIL_STATE_UNCHANGED;
    Receiver->m_mailsUpdated = false;

    SendMarkAsRead(firstMail->messageID);

    EXPECT_EQ(Receiver->unReadMails, 1u);
    EXPECT_EQ(firstMail->state, MAIL_STATE_UNCHANGED);
    EXPECT_FALSE(Receiver->m_mailsUpdated);
    ExpectPendingUnreadCount(1u);
}

TEST_F(MailMarkAsReadTest, UndeliveredMailDoesNotDecrementUnreadCounter)
{
    time_t const now = GameTime::GetGameTime().count();
    Mail* undeliveredMail = AddMail(8121, 2021, now + 1, now + 30 * DAY);
    AddMail(8122, 2022, now - 10, now + 30 * DAY);

    Receiver->UpdateNextMailTimeAndUnreads();
    ASSERT_EQ(Receiver->unReadMails, 1u);
    Receiver->m_mailsUpdated = false;

    SendMarkAsRead(undeliveredMail->messageID);

    EXPECT_EQ(Receiver->unReadMails, 1u);
    EXPECT_EQ(undeliveredMail->checked, uint32(MAIL_CHECK_MASK_NONE));
    EXPECT_EQ(undeliveredMail->state, MAIL_STATE_UNCHANGED);
    EXPECT_FALSE(Receiver->m_mailsUpdated);
    ExpectPendingUnreadCount(1u);
}
