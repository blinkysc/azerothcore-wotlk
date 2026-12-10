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

#include "Opcodes.h"
#include "PacketBatcher.h"
#include "RefCountedPacketBuf.h"
#include "UpdateData.h"
#include "WorldPacket.h"
#include "ZlibDeflateStream.h"
#include "gtest/gtest.h"
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <vector>
#include <zlib.h>

namespace
{
struct CapturedPacket
{
    uint16 Opcode = 0;
    std::vector<uint8> Body;
    bool Encrypt = true;
};

struct UnpackedSubMessage
{
    uint16 Opcode = 0;
    std::vector<uint8> Body;
};

uint16 ReadUInt16LE(uint8 const* ptr)
{
    return static_cast<uint16>(ptr[0]) | (static_cast<uint16>(ptr[1]) << 8);
}

uint32 ReadUInt32LE(uint8 const* ptr)
{
    return static_cast<uint32>(ptr[0]) |
           (static_cast<uint32>(ptr[1]) << 8) |
           (static_cast<uint32>(ptr[2]) << 16) |
           (static_cast<uint32>(ptr[3]) << 24);
}

std::vector<uint8> MakePattern(std::size_t size, uint8 seed)
{
    std::vector<uint8> data(size);
    for (std::size_t i = 0; i < size; ++i)
        data[i] = static_cast<uint8>((seed + i) & 0xFFu);

    return data;
}

std::vector<uint8> MakeCompressiblePayload(std::size_t size, uint8 tag)
{
    std::vector<uint8> data(size, tag);
    if (size >= 4)
    {
        data[0] = static_cast<uint8>(tag ^ 0x5Au);
        data[size - 1] = static_cast<uint8>(tag + 1u);
    }

    return data;
}

std::vector<uint8> MakeUpdateObjectPayload(uint32 blockCount, uint8 firstBlockType, std::size_t extraBytes, uint8 fill)
{
    std::vector<uint8> buf(sizeof(uint32) + 1 + extraBytes, fill);
    buf[0] = static_cast<uint8>(blockCount & 0xFFu);
    buf[1] = static_cast<uint8>((blockCount >> 8) & 0xFFu);
    buf[2] = static_cast<uint8>((blockCount >> 16) & 0xFFu);
    buf[3] = static_cast<uint8>((blockCount >> 24) & 0xFFu);
    buf[4] = firstBlockType;
    return buf;
}

bool DecompressSizePrefixed(std::vector<uint8> const& wire, std::vector<uint8>& out, uint32& declaredSize)
{
    if (wire.size() < sizeof(uint32))
        return false;

    declaredSize = ReadUInt32LE(wire.data());
    out.resize(declaredSize);
    uLongf destLen = static_cast<uLongf>(declaredSize);
    static Bytef emptyOut = 0;
    Bytef* destPtr = declaredSize > 0 ? reinterpret_cast<Bytef*>(out.data()) : &emptyOut;
    int const res = uncompress(destPtr, &destLen,
        reinterpret_cast<Bytef const*>(wire.data() + sizeof(uint32)),
        static_cast<uLong>(wire.size() - sizeof(uint32)));
    return res == Z_OK && destLen == declaredSize;
}

std::vector<UnpackedSubMessage> ParsePackedMoves(uint8 const* data, std::size_t size)
{
    std::vector<UnpackedSubMessage> result;
    std::size_t offset = 0;
    while (offset < size)
    {
        EXPECT_LE(offset + 3, size);
        if (offset + 3 > size)
            break;

        uint8 const subLen = data[offset];
        EXPECT_GE(subLen, 2u);
        if (subLen < 2u || offset + 1 + subLen > size)
            break;

        UnpackedSubMessage msg;
        msg.Opcode = ReadUInt16LE(data + offset + 1);
        std::size_t const payloadLen = static_cast<std::size_t>(subLen - 2);
        msg.Body.assign(data + offset + 3, data + offset + 3 + payloadLen);
        result.push_back(std::move(msg));
        offset += 1 + subLen;
    }

    EXPECT_EQ(offset, size);
    return result;
}

auto MakeCollector(std::vector<CapturedPacket>& out)
{
    return [&out](EmittedPacketView const& pkt) -> bool
    {
        CapturedPacket captured;
        captured.Opcode = pkt.Opcode;
        captured.Encrypt = pkt.Encrypt;
        if (pkt.Size > 0 && pkt.Data)
            captured.Body.assign(pkt.Data, pkt.Data + pkt.Size);

        out.push_back(std::move(captured));
        return true;
    };
}
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, RefCountedPacketBufLifecycleAndPayload)
{
    WorldPacket pkt(MSG_MOVE_HEARTBEAT, 16);
    pkt << uint32(0x11223344u);
    pkt << uint32(0x55667788u);

    RefCountedPacketBufPtr buf1 = RefCountedPacketBuf::Create(pkt);
    ASSERT_TRUE(static_cast<bool>(buf1));
    EXPECT_EQ(buf1->GetOpcode(), MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(buf1->Size(), 8u);
    EXPECT_FALSE(buf1->Empty());
    EXPECT_EQ(buf1->RefCount(), 1u);
    ASSERT_NE(buf1->Data(), nullptr);
    EXPECT_EQ(std::memcmp(buf1->Data(), pkt.contents(), pkt.size()), 0);

    RefCountedPacketBufPtr buf2 = buf1;
    EXPECT_EQ(buf1.Get(), buf2.Get());
    EXPECT_EQ(buf1->RefCount(), 2u);

    RefCountedPacketBufPtr buf3(std::move(buf2));
    EXPECT_FALSE(static_cast<bool>(buf2));
    EXPECT_EQ(buf1->RefCount(), 2u);

    buf3 = buf1;
    EXPECT_EQ(buf1->RefCount(), 2u);

    buf3.Reset();
    EXPECT_EQ(buf1->RefCount(), 1u);

    RefCountedPacketBufPtr emptyBuf = RefCountedPacketBuf::Create(SMSG_LOGOUT_COMPLETE, nullptr, 0);
    ASSERT_TRUE(static_cast<bool>(emptyBuf));
    EXPECT_EQ(emptyBuf->GetOpcode(), SMSG_LOGOUT_COMPLETE);
    EXPECT_EQ(emptyBuf->Size(), 0u);
    EXPECT_TRUE(emptyBuf->Empty());
    EXPECT_EQ(emptyBuf->Data(), nullptr);
    EXPECT_EQ(emptyBuf->RefCount(), 1u);

    EXPECT_THROW(
        (void)RefCountedPacketBuf::Create(MSG_MOVE_HEARTBEAT, nullptr, std::numeric_limits<std::size_t>::max()),
        std::bad_array_new_length);
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, ZlibDeflateStreamReuseLevelChangeAndEdgeSizes)
{
    ZlibDeflateStream stream;
    EXPECT_FALSE(stream.IsInitialized());
    EXPECT_EQ(stream.GetInitCount(), 0u);
    EXPECT_EQ(stream.GetResetCount(), 0u);

    std::vector<uint8> compressed;
    std::vector<uint8> restored;
    uint32 declaredSize = 0;

    // Multi-call reuse with same compression level should deflateInit once and deflateReset on subsequent calls.
    for (int i = 0; i < 5; ++i)
    {
        std::size_t const inputSize = 512 + static_cast<std::size_t>(i) * 128;
        std::vector<uint8> input = MakeCompressiblePayload(inputSize, static_cast<uint8>(i + 1));
        ASSERT_TRUE(stream.CompressWithSizeHeader(input.data(), input.size(), compressed, 1));
        ASSERT_TRUE(DecompressSizePrefixed(compressed, restored, declaredSize));
        EXPECT_EQ(declaredSize, input.size());
        EXPECT_EQ(restored, input);
    }

    EXPECT_TRUE(stream.IsInitialized());
    EXPECT_EQ(stream.GetLevel(), 1);
    EXPECT_EQ(stream.GetInitCount(), 1u);
    EXPECT_EQ(stream.GetResetCount(), 4u);

    // Changing compression level triggers automatic re-init and decompresses identically.
    std::vector<uint8> largeInput = MakeCompressiblePayload(32768, 0x3Au);
    ASSERT_TRUE(stream.CompressWithSizeHeader(largeInput.data(), largeInput.size(), compressed, 6));
    EXPECT_EQ(stream.GetLevel(), 6);
    EXPECT_EQ(stream.GetInitCount(), 2u);
    EXPECT_EQ(stream.GetResetCount(), 4u);
    ASSERT_TRUE(DecompressSizePrefixed(compressed, restored, declaredSize));
    EXPECT_EQ(declaredSize, largeInput.size());
    EXPECT_EQ(restored, largeInput);

    // Empty payload round-trip.
    ASSERT_TRUE(stream.CompressWithSizeHeader(nullptr, 0, compressed, 6));
    ASSERT_TRUE(DecompressSizePrefixed(compressed, restored, declaredSize));
    EXPECT_EQ(declaredSize, 0u);
    EXPECT_TRUE(restored.empty());

    // Invalid compression level fails cleanly without leaving corrupt bytes in dst.
    EXPECT_FALSE(stream.CompressWithSizeHeader(largeInput.data(), largeInput.size(), compressed, 99));
    EXPECT_TRUE(compressed.empty());
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, MultipleMovesExactWireFormatAndSingleStandalone)
{
    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    cfg.MovesCompressThreshold = 300;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    // Null pointer with non-zero size must be rejected cleanly.
    EXPECT_FALSE(batcher.Push(MSG_MOVE_HEARTBEAT, nullptr, 16, true, true, collect));
    EXPECT_TRUE(emitted.empty());

    // Single Stage-2 packet must emit standalone (never wrapped in 0x51E).
    std::vector<uint8> singlePayload = MakePattern(16, 0x10);
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, singlePayload.data(), singlePayload.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));
    ASSERT_EQ(emitted.size(), 1u);
    EXPECT_EQ(emitted[0].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(emitted[0].Body, singlePayload);
    emitted.clear();

    // Two small Stage-2 packets (< 300 B total) emit SMSG_MULTIPLE_MOVES (0x51E) with 4-byte uint32_le size.
    std::vector<uint8> p1 = MakePattern(20, 0x20);
    std::vector<uint8> p2 = MakePattern(12, 0x40);
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, p1.data(), p1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_NOTIFICATION, p2.data(), p2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 1u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_MULTIPLE_MOVES);
    ASSERT_GE(emitted[0].Body.size(), sizeof(uint32));

    uint32 const declaredSubLen = ReadUInt32LE(emitted[0].Body.data());
    std::size_t const expectedSubLen = (3 + p1.size()) + (3 + p2.size());
    EXPECT_EQ(declaredSubLen, expectedSubLen);
    EXPECT_EQ(emitted[0].Body.size(), sizeof(uint32) + expectedSubLen);

    std::vector<UnpackedSubMessage> unpacked = ParsePackedMoves(
        emitted[0].Body.data() + sizeof(uint32), emitted[0].Body.size() - sizeof(uint32));
    ASSERT_EQ(unpacked.size(), 2u);
    EXPECT_EQ(unpacked[0].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(unpacked[0].Body, p1);
    EXPECT_EQ(unpacked[1].Opcode, SMSG_NOTIFICATION);
    EXPECT_EQ(unpacked[1].Body, p2);
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, CompressedMovesChunkSplittingAt8192Cap)
{
    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    cfg.MovesCompressThreshold = 300;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    // 55 packets * (3 + 200) = 11,165 bytes > 8192 -> must split into 2 SMSG_COMPRESSED_MOVES chunks, each <= 8192 B.
    constexpr std::size_t packetCount = 55;
    std::vector<std::vector<uint8>> sentPayloads;
    sentPayloads.reserve(packetCount);

    for (std::size_t i = 0; i < packetCount; ++i)
    {
        std::vector<uint8> body = MakeCompressiblePayload(200, static_cast<uint8>(i));
        sentPayloads.push_back(body);
        ASSERT_TRUE(batcher.Push(SMSG_MONSTER_MOVE, body.data(), body.size(), true, true, collect));
    }

    ASSERT_TRUE(batcher.Flush(collect));
    ASSERT_EQ(emitted.size(), 2u);

    std::vector<UnpackedSubMessage> allUnpacked;
    for (CapturedPacket const& pkt : emitted)
    {
        EXPECT_EQ(pkt.Opcode, SMSG_COMPRESSED_MOVES);

        std::vector<uint8> rawChunk;
        uint32 declaredSize = 0;
        ASSERT_TRUE(DecompressSizePrefixed(pkt.Body, rawChunk, declaredSize));
        EXPECT_LE(declaredSize, PacketBatcher::MAX_COMPRESSED_MOVES_UNCOMPRESSED);
        EXPECT_GT(declaredSize, 0u);

        std::vector<UnpackedSubMessage> chunkMsgs = ParsePackedMoves(rawChunk.data(), rawChunk.size());
        for (UnpackedSubMessage& m : chunkMsgs)
            allUnpacked.push_back(std::move(m));
    }

    ASSERT_EQ(allUnpacked.size(), packetCount);
    for (std::size_t i = 0; i < packetCount; ++i)
    {
        EXPECT_EQ(allUnpacked[i].Opcode, SMSG_MONSTER_MOVE);
        EXPECT_EQ(allUnpacked[i].Body, sentPayloads[i]);
    }
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, Stage2Payload253Boundary)
{
    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    cfg.MovesCompressThreshold = 10000;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    std::vector<uint8> exact253A = MakePattern(253, 0x01);
    std::vector<uint8> exact253B = MakePattern(253, 0x02);
    std::vector<uint8> over254 = MakePattern(254, 0x03);

    ASSERT_TRUE(batcher.Push(SMSG_MONSTER_MOVE, exact253A.data(), exact253A.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_MONSTER_MOVE, exact253B.data(), exact253B.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_MONSTER_MOVE, over254.data(), over254.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    // The two 253-byte packets batch into 0x51E; the 254-byte packet flushes them and emits standalone.
    ASSERT_EQ(emitted.size(), 2u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_MULTIPLE_MOVES);
    std::vector<UnpackedSubMessage> unpacked = ParsePackedMoves(
        emitted[0].Body.data() + sizeof(uint32), emitted[0].Body.size() - sizeof(uint32));
    ASSERT_EQ(unpacked.size(), 2u);
    EXPECT_EQ(unpacked[0].Body, exact253A);
    EXPECT_EQ(unpacked[1].Body, exact253B);

    EXPECT_EQ(emitted[1].Opcode, SMSG_MONSTER_MOVE);
    EXPECT_EQ(emitted[1].Body, over254);
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, NetThreadControlOpcodesNeverWrapped)
{
    constexpr std::array<uint16, 5> controlOpcodes =
    {
        SMSG_PONG,
        SMSG_AUTH_CHALLENGE,
        SMSG_REDIRECT_CLIENT,
        SMSG_SUSPEND_COMMS,
        SMSG_FORCE_SEND_QUEUED_PACKETS
    };

    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    PacketBatcher batcher(cfg, deflate);

    std::vector<uint8> moveBody = MakePattern(16, 0x55);
    std::vector<uint8> ctrlBody = MakePattern(8, 0xAA);

    for (uint16 ctrlOpcode : controlOpcodes)
    {
        EXPECT_TRUE(PacketBatcher::IsNetThreadControlOpcode(ctrlOpcode));
        EXPECT_FALSE(PacketBatcher::IsStage2BatchableOpcode(ctrlOpcode));
        EXPECT_FALSE(PacketBatcher::IsCombatLogBatchableOpcode(ctrlOpcode));

        std::vector<CapturedPacket> emitted;
        auto collect = MakeCollector(emitted);

        ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, moveBody.data(), moveBody.size(), true, true, collect));
        ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, moveBody.data(), moveBody.size(), true, true, collect));
        ASSERT_TRUE(batcher.Push(ctrlOpcode, ctrlBody.data(), ctrlBody.size(), true, true, collect));
        ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, moveBody.data(), moveBody.size(), true, true, collect));
        ASSERT_TRUE(batcher.Flush(collect));

        ASSERT_EQ(emitted.size(), 3u);
        EXPECT_EQ(emitted[0].Opcode, SMSG_MULTIPLE_MOVES);
        EXPECT_EQ(emitted[1].Opcode, ctrlOpcode);
        EXPECT_EQ(emitted[1].Body, ctrlBody);
        EXPECT_EQ(emitted[2].Opcode, MSG_MOVE_HEARTBEAT);
    }
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, CombatLogBatchAllNineOpcodesAndEarlyAbortFlush)
{
    constexpr std::array<uint16, 9> allCombatLogOpcodes =
    {
        SMSG_SPELLBREAKLOG,
        SMSG_SPELLHEALLOG,
        SMSG_SPELLENERGIZELOG,
        SMSG_SPELLLOGMISS,
        SMSG_SPELLLOGEXECUTE,
        SMSG_PERIODICAURALOG,
        SMSG_SPELLNONMELEEDAMAGELOG,
        SMSG_SPELLDISPELLOG,
        SMSG_SPELLSTEALLOG
    };

    for (uint16 op : allCombatLogOpcodes)
        EXPECT_TRUE(PacketBatcher::IsCombatLogBatchableOpcode(op));

    EXPECT_FALSE(PacketBatcher::IsCombatLogBatchableOpcode(SMSG_ATTACKERSTATEUPDATE));
    EXPECT_FALSE(PacketBatcher::IsCombatLogBatchableOpcode(SMSG_ENVIRONMENTAL_DAMAGE_LOG));
    EXPECT_FALSE(PacketBatcher::IsCombatLogBatchableOpcode(SMSG_SPELL_GO));
    EXPECT_FALSE(PacketBatcher::IsCombatLogBatchableOpcode(SMSG_MESSAGECHAT));

    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    // Single combat log packet emits standalone.
    std::vector<uint8> singleBody = MakePattern(14, 0x33);
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, singleBody.data(), singleBody.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));
    ASSERT_EQ(emitted.size(), 1u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_SPELLNONMELEEDAMAGELOG);
    EXPECT_EQ(emitted[0].Body, singleBody);
    emitted.clear();

    // The 7 non-early-abort opcodes + SMSG_PERIODICAURALOG (0x24E) last batch into one 0x514 and flush immediately.
    constexpr std::array<uint16, 8> batchWithPeriodicLast =
    {
        SMSG_SPELLBREAKLOG,
        SMSG_SPELLHEALLOG,
        SMSG_SPELLENERGIZELOG,
        SMSG_SPELLLOGMISS,
        SMSG_SPELLNONMELEEDAMAGELOG,
        SMSG_SPELLDISPELLOG,
        SMSG_SPELLSTEALLOG,
        SMSG_PERIODICAURALOG
    };

    std::vector<std::vector<uint8>> bodies;
    for (std::size_t i = 0; i < batchWithPeriodicLast.size(); ++i)
    {
        std::vector<uint8> body = MakePattern(10 + i, static_cast<uint8>(0x60 + i));
        bodies.push_back(body);
        ASSERT_TRUE(batcher.Push(batchWithPeriodicLast[i], body.data(), body.size(), true, true, collect));
    }

    // SMSG_PERIODICAURALOG must have flushed Stage 3 immediately before Flush() is even called.
    ASSERT_EQ(emitted.size(), 1u);
    EXPECT_FALSE(batcher.HasPending());
    EXPECT_EQ(emitted[0].Opcode, SMSG_SEND_ALL_COMBAT_LOG);
    ASSERT_GE(emitted[0].Body.size(), 8u);

    uint32 const count = ReadUInt32LE(emitted[0].Body.data());
    uint32 const baseTime = ReadUInt32LE(emitted[0].Body.data() + 4);
    EXPECT_EQ(count, 8u);
    EXPECT_EQ(baseTime, 0u);

    std::size_t offset = 8;
    for (std::size_t i = 0; i < batchWithPeriodicLast.size(); ++i)
    {
        ASSERT_LE(offset + 8 + bodies[i].size(), emitted[0].Body.size());
        uint32 const entryTime = ReadUInt32LE(emitted[0].Body.data() + offset);
        uint32 const innerOpcode = ReadUInt32LE(emitted[0].Body.data() + offset + 4);
        EXPECT_EQ(entryTime, baseTime);
        EXPECT_EQ(innerOpcode, static_cast<uint32>(batchWithPeriodicLast[i]));
        EXPECT_EQ(std::memcmp(emitted[0].Body.data() + offset + 8, bodies[i].data(), bodies[i].size()), 0);
        offset += 8 + bodies[i].size();
    }

    EXPECT_EQ(offset, emitted[0].Body.size());
    emitted.clear();

    // No combat log entry may follow SMSG_PERIODICAURALOG (0x24E) or SMSG_SPELLLOGEXECUTE (0x24C) inside 0x514.
    std::vector<uint8> b1 = MakePattern(12, 0x71);
    std::vector<uint8> b2 = MakePattern(12, 0x72);
    std::vector<uint8> b3 = MakePattern(12, 0x73);
    ASSERT_TRUE(batcher.Push(SMSG_PERIODICAURALOG, b1.data(), b1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLHEALLOG, b2.data(), b2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLLOGEXECUTE, b3.data(), b3.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, b1.data(), b1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    // Packet 0: standalone 0x24E (flushed immediately when alone)
    // Packet 1: 0x514 containing [0x150, 0x24C] (flushed immediately on 0x24C so nothing trails it)
    // Packet 2: standalone 0x250
    ASSERT_EQ(emitted.size(), 3u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_PERIODICAURALOG);
    EXPECT_EQ(emitted[1].Opcode, SMSG_SEND_ALL_COMBAT_LOG);
    EXPECT_EQ(ReadUInt32LE(emitted[1].Body.data()), 2u);
    EXPECT_EQ(ReadUInt32LE(emitted[1].Body.data() + 12), static_cast<uint32>(SMSG_SPELLHEALLOG));
    EXPECT_EQ(ReadUInt32LE(emitted[1].Body.data() + 8 + (8 + b2.size()) + 4),
        static_cast<uint32>(SMSG_SPELLLOGEXECUTE));
    EXPECT_EQ(emitted[2].Opcode, SMSG_SPELLNONMELEEDAMAGELOG);
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, UpdateObjectCoalesceOutOfRangeAndMultiBlockBarriers)
{
    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    cfg.UpdateObjectCompressThreshold = 100;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    // Contiguous single-block CREATE + single-block VALUES coalesce into a single compressed 0x1F6 packet.
    std::vector<uint8> create1 = MakeUpdateObjectPayload(1, UPDATETYPE_CREATE_OBJECT, 120, 0x11);
    std::vector<uint8> values1 = MakeUpdateObjectPayload(1, UPDATETYPE_VALUES, 120, 0x22);
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, create1.data(), create1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, values1.data(), values1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 1u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_COMPRESSED_UPDATE_OBJECT);

    std::vector<uint8> rawUpdate;
    uint32 declaredSize = 0;
    ASSERT_TRUE(DecompressSizePrefixed(emitted[0].Body, rawUpdate, declaredSize));
    EXPECT_EQ(ReadUInt32LE(rawUpdate.data()), 2u);
    EXPECT_EQ(rawUpdate[4], UPDATETYPE_CREATE_OBJECT);
    emitted.clear();

    // OUT_OF_RANGE and multi-block (> 1 block) packets flush any non-empty update buffer first so their
    // block 0 always remains block index 0; subsequent single-block non-OUT_OF_RANGE packets coalesce after them.
    std::vector<uint8> create2 = MakeUpdateObjectPayload(1, UPDATETYPE_CREATE_OBJECT2, 16, 0x33);
    std::vector<uint8> outOfRange1 = MakeUpdateObjectPayload(1, UPDATETYPE_OUT_OF_RANGE_OBJECTS, 16, 0x44);
    std::vector<uint8> create3 = MakeUpdateObjectPayload(1, UPDATETYPE_CREATE_OBJECT, 16, 0x55);
    std::vector<uint8> multiBlock = MakeUpdateObjectPayload(3, UPDATETYPE_VALUES, 24, 0x66);
    std::vector<uint8> values2 = MakeUpdateObjectPayload(1, UPDATETYPE_VALUES, 16, 0x77);
    std::vector<uint8> outOfRange2 = MakeUpdateObjectPayload(1, UPDATETYPE_OUT_OF_RANGE_OBJECTS, 16, 0x88);

    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, create2.data(), create2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, outOfRange1.data(), outOfRange1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, create3.data(), create3.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, multiBlock.data(), multiBlock.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, values2.data(), values2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, outOfRange2.data(), outOfRange2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    // Packet 0: create2 (1 block, CREATE_OBJECT2)
    // Packet 1: outOfRange1 + create3 (2 blocks, OUT_OF_RANGE strictly at block index 0)
    // Packet 2: multiBlock + values2 (4 blocks, multiBlock flushed prior buffer first so its block 0 stayed block 0)
    // Packet 3: outOfRange2 (1 block, OUT_OF_RANGE strictly at block index 0)
    ASSERT_EQ(emitted.size(), 4u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(ReadUInt32LE(emitted[0].Body.data()), 1u);
    EXPECT_EQ(emitted[0].Body[4], UPDATETYPE_CREATE_OBJECT2);

    EXPECT_EQ(emitted[1].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(ReadUInt32LE(emitted[1].Body.data()), 2u);
    EXPECT_EQ(emitted[1].Body[4], UPDATETYPE_OUT_OF_RANGE_OBJECTS);

    EXPECT_EQ(emitted[2].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(ReadUInt32LE(emitted[2].Body.data()), 4u);
    EXPECT_EQ(emitted[2].Body[4], UPDATETYPE_VALUES);

    EXPECT_EQ(emitted[3].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(ReadUInt32LE(emitted[3].Body.data()), 1u);
    EXPECT_EQ(emitted[3].Body[4], UPDATETYPE_OUT_OF_RANGE_OBJECTS);
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, StrictCausalOrderingAndDestroyBarrier)
{
    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    cfg.MovesCompressThreshold = 300;
    cfg.UpdateObjectCompressThreshold = 500;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    std::vector<uint8> createPkt = MakeUpdateObjectPayload(1, UPDATETYPE_CREATE_OBJECT, 20, 0x40);
    std::vector<uint8> move1 = MakePattern(20, 0x30);
    std::vector<uint8> move2 = MakePattern(20, 0x31);
    std::vector<uint8> clog1 = MakePattern(12, 0x20);
    std::vector<uint8> clog2 = MakePattern(12, 0x21);
    std::vector<uint8> valuesPkt = MakeUpdateObjectPayload(1, UPDATETYPE_VALUES, 20, 0x10);
    std::vector<uint8> destroyPkt = MakePattern(9, 0x50);

    // Canonical intra-tick sequence: CREATE -> moves -> combat log -> VALUES -> DESTROY barrier.
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, createPkt.data(), createPkt.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, move1.data(), move1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_STOP, move2.data(), move2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, clog1.data(), clog1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLHEALLOG, clog2.data(), clog2.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, valuesPkt.data(), valuesPkt.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_DESTROY_OBJECT, destroyPkt.data(), destroyPkt.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 5u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(emitted[0].Body[4], UPDATETYPE_CREATE_OBJECT);
    EXPECT_EQ(emitted[1].Opcode, SMSG_MULTIPLE_MOVES);
    EXPECT_EQ(emitted[2].Opcode, SMSG_SEND_ALL_COMBAT_LOG);
    EXPECT_EQ(emitted[3].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(emitted[3].Body[4], UPDATETYPE_VALUES);
    EXPECT_EQ(emitted[4].Opcode, SMSG_DESTROY_OBJECT);
    EXPECT_EQ(emitted[4].Body, destroyPkt);
    emitted.clear();

    // Strict causal order: an earlier VALUES update must NEVER be reordered behind a later Stage 2 packet,
    // and an earlier combat log must NEVER be reordered behind a later movement packet.
    std::vector<uint8> healthPkt = MakePattern(14, 0x61);
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, valuesPkt.data(), valuesPkt.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_HEALTH_UPDATE, healthPkt.data(), healthPkt.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, clog1.data(), clog1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, move1.data(), move1.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 4u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_UPDATE_OBJECT);
    EXPECT_EQ(emitted[1].Opcode, SMSG_HEALTH_UPDATE);
    EXPECT_EQ(emitted[2].Opcode, SMSG_SPELLNONMELEEDAMAGELOG);
    EXPECT_EQ(emitted[3].Opcode, MSG_MOVE_HEARTBEAT);
}

// cppcheck-suppress syntaxError
TEST(PacketBatcherTest, PreWorldClusterModeAndDisabledBehavior)
{
    ZlibDeflateStream deflate;
    PacketBatcherConfig cfg;
    cfg.Enabled = true;
    cfg.UpdateObjectCompressThreshold = 100;
    PacketBatcher batcher(cfg, deflate);

    std::vector<CapturedPacket> emitted;
    auto collect = MakeCollector(emitted);

    std::vector<uint8> bodyA = MakePattern(16, 0x0A);
    std::vector<uint8> bodyB = MakePattern(16, 0x0B);
    std::vector<uint8> largeUpdate = MakeUpdateObjectPayload(1, UPDATETYPE_CREATE_OBJECT, 200, 0x11);

    // Pre-world (!inWorld) must bypass 0x51E/0x514 batching while still compressing standalone 0x0A9 -> 0x1F6.
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyA.data(), bodyA.size(), true, false, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyB.data(), bodyB.size(), true, false, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, bodyA.data(), bodyA.size(), true, false, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLHEALLOG, bodyB.data(), bodyB.size(), true, false, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, largeUpdate.data(), largeUpdate.size(), true, false, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 5u);
    EXPECT_EQ(emitted[0].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(emitted[1].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(emitted[2].Opcode, SMSG_SPELLNONMELEEDAMAGELOG);
    EXPECT_EQ(emitted[3].Opcode, SMSG_SPELLHEALLOG);
    EXPECT_EQ(emitted[4].Opcode, SMSG_COMPRESSED_UPDATE_OBJECT);
    EXPECT_TRUE(emitted[4].Encrypt);
    emitted.clear();

    // Cluster mode (!encrypt, inWorld) still batches 0x51E/0x514 and compresses 0x0A9 -> 0x1F6 with Encrypt=false.
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyA.data(), bodyA.size(), false, true, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyB.data(), bodyB.size(), false, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, bodyA.data(), bodyA.size(), false, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLHEALLOG, bodyB.data(), bodyB.size(), false, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, largeUpdate.data(), largeUpdate.size(), false, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 3u);
    EXPECT_EQ(emitted[0].Opcode, SMSG_MULTIPLE_MOVES);
    EXPECT_FALSE(emitted[0].Encrypt);
    EXPECT_EQ(emitted[1].Opcode, SMSG_SEND_ALL_COMBAT_LOG);
    EXPECT_FALSE(emitted[1].Encrypt);
    EXPECT_EQ(emitted[2].Opcode, SMSG_COMPRESSED_UPDATE_OBJECT);
    EXPECT_FALSE(emitted[2].Encrypt);
    emitted.clear();

    // Toggling encrypt mid-stream flushes the pending batch rather than mixing encryption states.
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyA.data(), bodyA.size(), false, true, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyB.data(), bodyB.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 2u);
    EXPECT_EQ(emitted[0].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_FALSE(emitted[0].Encrypt);
    EXPECT_EQ(emitted[1].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_TRUE(emitted[1].Encrypt);
    emitted.clear();

    // Disabled config bypasses 0x51E/0x514 batching while still compressing standalone 0x0A9 -> 0x1F6.
    cfg.Enabled = false;
    batcher.SetConfig(cfg);
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyA.data(), bodyA.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(MSG_MOVE_HEARTBEAT, bodyB.data(), bodyB.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLNONMELEEDAMAGELOG, bodyA.data(), bodyA.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_SPELLHEALLOG, bodyB.data(), bodyB.size(), true, true, collect));
    ASSERT_TRUE(batcher.Push(SMSG_UPDATE_OBJECT, largeUpdate.data(), largeUpdate.size(), true, true, collect));
    ASSERT_TRUE(batcher.Flush(collect));

    ASSERT_EQ(emitted.size(), 5u);
    EXPECT_EQ(emitted[0].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(emitted[1].Opcode, MSG_MOVE_HEARTBEAT);
    EXPECT_EQ(emitted[2].Opcode, SMSG_SPELLNONMELEEDAMAGELOG);
    EXPECT_EQ(emitted[3].Opcode, SMSG_SPELLHEALLOG);
    EXPECT_EQ(emitted[4].Opcode, SMSG_COMPRESSED_UPDATE_OBJECT);
}
