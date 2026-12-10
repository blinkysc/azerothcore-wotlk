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

#include "ChatTextBuilder.h"
#include "CreatureTextMgr.h"
#include "IntegrationTestFixture.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "ScriptDefines/ServerScript.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "gtest/gtest.h"
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace
{
struct CountingLocaleBuilder
{
    mutable uint32 BuildCalls{0};
    mutable std::map<LocaleConstant, uint32> CallsPerLocale;

    void operator()(WorldPacket& data, LocaleConstant locale) const
    {
        ++BuildCalls;
        ++CallsPerLocale[locale];
        data.Initialize(SMSG_MESSAGECHAT, 32);
        data << uint32(locale);
        data << std::string("localized-msg");
    }
};

struct CountingWhisperBuilder
{
    mutable uint32 BuildCalls{0};
    mutable std::map<LocaleConstant, uint32> CallsPerLocale;

    std::size_t operator()(WorldPacket* data, LocaleConstant locale) const
    {
        ++BuildCalls;
        ++CallsPerLocale[locale];
        data->Initialize(SMSG_MESSAGECHAT, 32);
        *data << uint8(CHAT_MSG_MONSTER_WHISPER);
        *data << uint32(locale);
        std::size_t const guidPos = data->wpos();
        *data << uint64(0);
        *data << std::string("whisper-body");
        return guidPos;
    }
};

class TalkPacketCaptureScript : public ServerScript
{
public:
    TalkPacketCaptureScript() : ServerScript("TalkPacketCaptureScript", { SERVERHOOK_ON_PACKET_SENT }) { }

    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (!Capturing)
            return;

        Captured[session].emplace_back(packet);
    }

    static void EnsureRegistered()
    {
        if (!Instance)
            Instance = new TalkPacketCaptureScript();
    }

    static void Arm()
    {
        Captured.clear();
        Capturing = true;
    }

    static void Disarm()
    {
        Capturing = false;
        Captured.clear();
    }

    inline static TalkPacketCaptureScript* Instance = nullptr;
    inline static bool Capturing = false;
    inline static std::map<WorldSession*, std::vector<WorldPacket>> Captured;
};

class LocalizedTalkCacheTest : public IntegrationTestFixture
{
protected:
    void SetUp() override
    {
        IntegrationTestFixture::SetUp();
        TalkPacketCaptureScript::EnsureRegistered();
        TalkPacketCaptureScript::Arm();
    }

    void TearDown() override
    {
        TalkPacketCaptureScript::Disarm();

        for (TestPlayer* p : _localePlayers)
        {
            p->GetObjectVisibilityContainer().CleanVisibilityReferences();
            if (p->IsInWorld())
                p->RemoveFromWorld();
        }
        _localePlayers.clear();

        IntegrationTestFixture::TearDown();
    }

    TestPlayer* CreateLocalePlayer(ObjectGuid::LowType guidLow, std::string const& name, LocaleConstant locale)
    {
        auto* session = new WorldSession(guidLow, std::string(name), 0, nullptr, SEC_PLAYER,
            EXPANSION_WRATH_OF_THE_LICH_KING, 0, locale, 0, false, false, 0);
        session->InitRBACDataForTest();

        auto* player = new TestPlayer(session);
        player->ForceInitValues(guidLow);
        player->GetObjectVisibilityContainer().InitForPlayer();
        session->SetPlayer(player);
        player->SetSession(session);
        player->SetMap(GetTestMap());
        player->AddToWorld();
        _localePlayers.push_back(player);
        return player;
    }

    std::vector<TestPlayer*> _localePlayers;
};
} // namespace

// cppcheck-suppress syntaxError
TEST(LocalizedPacketCacheTest, BuildsOncePerLocaleAndHandlesBounds)
{
    CountingLocaleBuilder builder;
    Acore::LocalizedPacketCache<CountingLocaleBuilder> cache(builder);

    EXPECT_FALSE(cache.HasCached(LOCALE_enUS));
    WorldPacket const& en1 = cache.GetPacket(LOCALE_enUS);
    WorldPacket const& en2 = cache.GetPacket(LOCALE_enUS);
    WorldPacket const& en3 = cache.GetPacket(LOCALE_enUS);
    EXPECT_TRUE(cache.HasCached(LOCALE_enUS));
    EXPECT_EQ(&en1, &en2);
    EXPECT_EQ(&en1, &en3);
    EXPECT_EQ(builder.BuildCalls, 1u);
    EXPECT_EQ(builder.CallsPerLocale[LOCALE_enUS], 1u);

    WorldPacket const& de1 = cache.GetPacket(LOCALE_deDE);
    WorldPacket const& de2 = cache.GetPacket(LOCALE_deDE);
    EXPECT_EQ(&de1, &de2);
    EXPECT_NE(&en1, &de1);
    EXPECT_EQ(builder.BuildCalls, 2u);
    EXPECT_EQ(builder.CallsPerLocale[LOCALE_deDE], 1u);

    // Out-of-bounds locale falls back to DEFAULT_LOCALE (already cached as LOCALE_enUS)
    WorldPacket const& fallback = cache.GetPacket(TOTAL_LOCALES);
    EXPECT_EQ(&fallback, &en1);
    EXPECT_EQ(builder.BuildCalls, 2u);
}

// cppcheck-suppress syntaxError
TEST_F(LocalizedTalkCacheTest, CreatureTextLocalizerNonWhisperBuildsOncePerLocale)
{
    TestPlayer* enA = CreateLocalePlayer(201, "EnA", LOCALE_enUS);
    TestPlayer* enB = CreateLocalePlayer(202, "EnB", LOCALE_enUS);
    TestPlayer* enC = CreateLocalePlayer(203, "EnC", LOCALE_enUS);
    TestPlayer* frA = CreateLocalePlayer(204, "FrA", LOCALE_frFR);
    TestPlayer* frB = CreateLocalePlayer(205, "FrB", LOCALE_frFR);

    CountingWhisperBuilder builder;
    CreatureTextLocalizer<CountingWhisperBuilder> localizer(builder, CHAT_MSG_MONSTER_SAY);

    localizer(enA);
    localizer(enB);
    localizer(enC);
    localizer(frA);
    localizer(frB);

    EXPECT_EQ(builder.BuildCalls, 2u);
    EXPECT_EQ(builder.CallsPerLocale[LOCALE_enUS], 1u);
    EXPECT_EQ(builder.CallsPerLocale[LOCALE_frFR], 1u);

    ASSERT_EQ(TalkPacketCaptureScript::Captured[enA->GetSession()].size(), 1u);
    ASSERT_EQ(TalkPacketCaptureScript::Captured[enB->GetSession()].size(), 1u);
    ASSERT_EQ(TalkPacketCaptureScript::Captured[enC->GetSession()].size(), 1u);
    ASSERT_EQ(TalkPacketCaptureScript::Captured[frA->GetSession()].size(), 1u);
    ASSERT_EQ(TalkPacketCaptureScript::Captured[frB->GetSession()].size(), 1u);

    WorldPacket const& pktEnA = TalkPacketCaptureScript::Captured[enA->GetSession()][0];
    WorldPacket const& pktEnB = TalkPacketCaptureScript::Captured[enB->GetSession()][0];
    ASSERT_EQ(pktEnA.size(), pktEnB.size());
    EXPECT_EQ(std::memcmp(pktEnA.contents(), pktEnB.contents(), pktEnA.size()), 0);
}

// cppcheck-suppress syntaxError
TEST_F(LocalizedTalkCacheTest, CreatureTextLocalizerWhisperPatchesReceiverGuidWithoutMutatingCache)
{
    TestPlayer* target1 = CreateLocalePlayer(210, "WhisperOne", LOCALE_enUS);
    TestPlayer* target2 = CreateLocalePlayer(211, "WhisperTwo", LOCALE_enUS);
    TestPlayer* targetDe = CreateLocalePlayer(212, "WhisperDe", LOCALE_deDE);

    CountingWhisperBuilder builder;
    CreatureTextLocalizer<CountingWhisperBuilder> localizer(builder, CHAT_MSG_MONSTER_WHISPER);

    localizer(target1);
    localizer(target2);
    localizer(targetDe);

    // Built once per locale even for whispers
    EXPECT_EQ(builder.BuildCalls, 2u);
    EXPECT_EQ(builder.CallsPerLocale[LOCALE_enUS], 1u);
    EXPECT_EQ(builder.CallsPerLocale[LOCALE_deDE], 1u);

    auto readReceiverGuid = [](WorldPacket pkt) -> uint64
    {
        pkt.rpos(0);
        uint8 msgType = 0;
        uint32 locale = 0;
        uint64 receiverGuid = 0;
        pkt >> msgType >> locale >> receiverGuid;
        return receiverGuid;
    };

    ASSERT_EQ(TalkPacketCaptureScript::Captured[target1->GetSession()].size(), 1u);
    ASSERT_EQ(TalkPacketCaptureScript::Captured[target2->GetSession()].size(), 1u);
    ASSERT_EQ(TalkPacketCaptureScript::Captured[targetDe->GetSession()].size(), 1u);

    EXPECT_EQ(readReceiverGuid(TalkPacketCaptureScript::Captured[target1->GetSession()][0]),
        target1->GetGUID().GetRawValue());
    EXPECT_EQ(readReceiverGuid(TalkPacketCaptureScript::Captured[target2->GetSession()][0]),
        target2->GetGUID().GetRawValue());
    EXPECT_EQ(readReceiverGuid(TalkPacketCaptureScript::Captured[targetDe->GetSession()][0]),
        targetDe->GetGUID().GetRawValue());
}

// cppcheck-suppress syntaxError
TEST_F(LocalizedTalkCacheTest, BroadcastTextBuilderUsesPrefetchedBroadcastText)
{
    TestCreature* speaker = CreateTestCreature(220, 50100, TEST_FACTION_HOSTILE_TO_MONSTERS);

    BroadcastText bct;
    bct.Id = 999999;
    bct.LanguageID = LANG_UNIVERSAL;
    bct.MaleText.resize(TOTAL_LOCALES);
    bct.MaleText[LOCALE_enUS] = "Hello world";
    bct.MaleText[LOCALE_deDE] = "Hallo Welt";

    Acore::BroadcastTextBuilder builder(speaker, CHAT_MSG_MONSTER_SAY, bct.Id, GENDER_MALE, nullptr, 0, &bct);
    Acore::LocalizedPacketCache<Acore::BroadcastTextBuilder> cache(builder);

    WorldPacket const& enPkt = cache.GetPacket(LOCALE_enUS);
    WorldPacket const& dePkt = cache.GetPacket(LOCALE_deDE);

    std::string const enBytes(reinterpret_cast<char const*>(enPkt.contents()), enPkt.size());
    std::string const deBytes(reinterpret_cast<char const*>(dePkt.contents()), dePkt.size());

    EXPECT_NE(enBytes.find("Hello world"), std::string::npos);
    EXPECT_NE(deBytes.find("Hallo Welt"), std::string::npos);
}

// cppcheck-suppress syntaxError
TEST_F(LocalizedTalkCacheTest, UnitTalkDeliversToVisiblePlayersInRangeAndSelf)
{
    TestPlayer* speaker = CreateLocalePlayer(230, "Speaker", LOCALE_enUS);
    TestPlayer* nearEn = CreateLocalePlayer(231, "NearEn", LOCALE_enUS);
    TestPlayer* nearFr = CreateLocalePlayer(232, "NearFr", LOCALE_frFR);
    TestPlayer* farVisible = CreateLocalePlayer(233, "FarVisible", LOCALE_enUS);
    TestPlayer* nearInvisible = CreateLocalePlayer(234, "NearInvisible", LOCALE_enUS);

    speaker->Relocate(0.0f, 0.0f, 0.0f, 0.0f);
    nearEn->Relocate(10.0f, 0.0f, 0.0f, 0.0f);
    nearFr->Relocate(15.0f, 0.0f, 0.0f, 0.0f);
    farVisible->Relocate(100.0f, 0.0f, 0.0f, 0.0f);
    nearInvisible->Relocate(5.0f, 0.0f, 0.0f, 0.0f);

    nearEn->GetObjectVisibilityContainer().LinkWorldObjectVisibility(speaker);
    nearFr->GetObjectVisibilityContainer().LinkWorldObjectVisibility(speaker);
    farVisible->GetObjectVisibilityContainer().LinkWorldObjectVisibility(speaker);

    speaker->Talk("Range check message", CHAT_MSG_MONSTER_SAY, LANG_UNIVERSAL, 25.0f, nullptr);

    EXPECT_EQ(TalkPacketCaptureScript::Captured[speaker->GetSession()].size(), 1u);
    EXPECT_EQ(TalkPacketCaptureScript::Captured[nearEn->GetSession()].size(), 1u);
    EXPECT_EQ(TalkPacketCaptureScript::Captured[nearFr->GetSession()].size(), 1u);
    EXPECT_EQ(TalkPacketCaptureScript::Captured[farVisible->GetSession()].size(), 0u);
    EXPECT_EQ(TalkPacketCaptureScript::Captured[nearInvisible->GetSession()].size(), 0u);
}
