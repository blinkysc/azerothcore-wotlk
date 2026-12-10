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

#include "PacketBatcher.h"
#include "Opcodes.h"
#include "UpdateData.h"
#include "ZlibDeflateStream.h"
#include <limits>

namespace
{
    constexpr std::size_t MAX_STAGE2_BUFFER_BYTES = 65536;
    constexpr std::size_t COMBAT_LOG_HEADER_BYTES = 8;
    constexpr std::size_t COMBAT_LOG_ENTRY_HEADER_BYTES = 8;

    inline uint32 ReadUInt32LE(uint8 const* ptr) noexcept
    {
        return static_cast<uint32>(ptr[0]) |
               (static_cast<uint32>(ptr[1]) << 8) |
               (static_cast<uint32>(ptr[2]) << 16) |
               (static_cast<uint32>(ptr[3]) << 24);
    }

    inline void WriteUInt32LE(uint8* ptr, uint32 value) noexcept
    {
        ptr[0] = static_cast<uint8>(value & 0xFFu);
        ptr[1] = static_cast<uint8>((value >> 8) & 0xFFu);
        ptr[2] = static_cast<uint8>((value >> 16) & 0xFFu);
        ptr[3] = static_cast<uint8>((value >> 24) & 0xFFu);
    }

    inline void AppendUInt32LE(std::vector<uint8>& dst, uint32 value)
    {
        std::size_t const offset = dst.size();
        dst.resize(offset + sizeof(uint32));
        WriteUInt32LE(dst.data() + offset, value);
    }

    inline void AppendUInt16LE(std::vector<uint8>& dst, uint16 value)
    {
        dst.push_back(static_cast<uint8>(value & 0xFFu));
        dst.push_back(static_cast<uint8>((value >> 8) & 0xFFu));
    }

    inline void AppendBytes(std::vector<uint8>& dst, uint8 const* data, std::size_t size)
    {
        if (size == 0)
            return;

        dst.insert(dst.end(), data, data + size);
    }
}

PacketBatcher::PacketBatcher(PacketBatcherConfig const& config, ZlibDeflateStream& deflateStream)
    : _config(config), _deflate(deflateStream)
{
}

PacketBatcher& PacketBatcher::ThreadLocal()
{
    thread_local PacketBatcher instance(PacketBatcherConfig(), ZlibDeflateStream::ThreadLocal());
    return instance;
}

void PacketBatcher::Clear() noexcept
{
    _pendingEncrypt = true;

    _updateBuf.clear();
    _updateBlockCount = 0;

    _stage2Buf.clear();
    _stage2Count = 0;

    _stage3Buf.clear();
    _stage3Count = 0;
    _stage3SingleOpcode = 0;
    _stage3SinglePayloadSize = 0;
}

bool PacketBatcher::IsNetThreadControlOpcode(uint16 opcode) noexcept
{
    switch (opcode)
    {
        case SMSG_PONG:
        case SMSG_AUTH_CHALLENGE:
        case SMSG_REDIRECT_CLIENT:
        case SMSG_SUSPEND_COMMS:
        case SMSG_FORCE_SEND_QUEUED_PACKETS:
            return true;
        default:
            return false;
    }
}

bool PacketBatcher::IsCombatLogBatchableOpcode(uint16 opcode) noexcept
{
    switch (opcode)
    {
        case SMSG_SPELLBREAKLOG:
        case SMSG_SPELLHEALLOG:
        case SMSG_SPELLENERGIZELOG:
        case SMSG_SPELLLOGMISS:
        case SMSG_SPELLLOGEXECUTE:
        case SMSG_PERIODICAURALOG:
        case SMSG_SPELLNONMELEEDAMAGELOG:
        case SMSG_SPELLDISPELLOG:
        case SMSG_SPELLSTEALLOG:
            return true;
        default:
            return false;
    }
}

bool PacketBatcher::IsStage2BatchableOpcode(uint16 opcode) noexcept
{
    if (IsNetThreadControlOpcode(opcode))
        return false;

    switch (opcode)
    {
        // Broadcast movement and spline updates
        case MSG_MOVE_START_FORWARD:
        case MSG_MOVE_START_BACKWARD:
        case MSG_MOVE_STOP:
        case MSG_MOVE_START_STRAFE_LEFT:
        case MSG_MOVE_START_STRAFE_RIGHT:
        case MSG_MOVE_STOP_STRAFE:
        case MSG_MOVE_JUMP:
        case MSG_MOVE_START_TURN_LEFT:
        case MSG_MOVE_START_TURN_RIGHT:
        case MSG_MOVE_STOP_TURN:
        case MSG_MOVE_START_PITCH_UP:
        case MSG_MOVE_START_PITCH_DOWN:
        case MSG_MOVE_STOP_PITCH:
        case MSG_MOVE_SET_RUN_MODE:
        case MSG_MOVE_SET_WALK_MODE:
        case MSG_MOVE_FALL_LAND:
        case MSG_MOVE_START_SWIM:
        case MSG_MOVE_STOP_SWIM:
        case MSG_MOVE_SET_RUN_SPEED:
        case MSG_MOVE_SET_RUN_BACK_SPEED:
        case MSG_MOVE_SET_WALK_SPEED:
        case MSG_MOVE_SET_SWIM_SPEED:
        case MSG_MOVE_SET_SWIM_BACK_SPEED:
        case MSG_MOVE_SET_TURN_RATE:
        case MSG_MOVE_SET_FACING:
        case MSG_MOVE_SET_PITCH:
        case SMSG_MONSTER_MOVE:
        case MSG_MOVE_ROOT:
        case MSG_MOVE_UNROOT:
        case MSG_MOVE_HEARTBEAT:
        case MSG_MOVE_KNOCK_BACK:
        case MSG_MOVE_HOVER:
        case SMSG_MONSTER_MOVE_TRANSPORT:
        case MSG_MOVE_FEATHER_FALL:
        case MSG_MOVE_WATER_WALK:
        case MSG_MOVE_TIME_SKIPPED:
        case MSG_MOVE_UPDATE_CAN_TRANSITION_BETWEEN_SWIM_AND_FLY:
        case MSG_MOVE_START_ASCEND:
        case MSG_MOVE_STOP_ASCEND:
        case MSG_MOVE_SET_FLIGHT_SPEED:
        case MSG_MOVE_SET_FLIGHT_BACK_SPEED:
        case MSG_MOVE_START_DESCEND:
        case MSG_MOVE_UPDATE_CAN_FLY:
        case MSG_MOVE_SET_PITCH_RATE:
        case MSG_MOVE_GRAVITY_CHNG:
        case MSG_MOVE_SET_COLLISION_HGT:
        case SMSG_SPLINE_SET_RUN_SPEED:
        case SMSG_SPLINE_SET_RUN_BACK_SPEED:
        case SMSG_SPLINE_SET_SWIM_SPEED:
        case SMSG_SPLINE_SET_WALK_SPEED:
        case SMSG_SPLINE_SET_SWIM_BACK_SPEED:
        case SMSG_SPLINE_SET_TURN_RATE:
        case SMSG_SPLINE_MOVE_UNROOT:
        case SMSG_SPLINE_MOVE_FEATHER_FALL:
        case SMSG_SPLINE_MOVE_NORMAL_FALL:
        case SMSG_SPLINE_MOVE_SET_HOVER:
        case SMSG_SPLINE_MOVE_UNSET_HOVER:
        case SMSG_SPLINE_MOVE_WATER_WALK:
        case SMSG_SPLINE_MOVE_LAND_WALK:
        case SMSG_SPLINE_MOVE_START_SWIM:
        case SMSG_SPLINE_MOVE_STOP_SWIM:
        case SMSG_SPLINE_MOVE_SET_RUN_MODE:
        case SMSG_SPLINE_MOVE_SET_WALK_MODE:
        case SMSG_SPLINE_MOVE_ROOT:
        case SMSG_SPLINE_SET_FLIGHT_SPEED:
        case SMSG_SPLINE_SET_FLIGHT_BACK_SPEED:
        case SMSG_SPLINE_MOVE_SET_FLYING:
        case SMSG_SPLINE_MOVE_UNSET_FLYING:
        case SMSG_SPLINE_SET_PITCH_RATE:
        case SMSG_SPLINE_MOVE_GRAVITY_DISABLE:
        case SMSG_SPLINE_MOVE_GRAVITY_ENABLE:
        // High-frequency small visual, audio, aura, resource, and notification updates
        case SMSG_GAMEOBJECT_CUSTOM_ANIM:
        case SMSG_EMOTE:
        case SMSG_TEXT_EMOTE:
        case SMSG_SPELL_START:
        case SMSG_SPELL_GO:
        case SMSG_AI_REACTION:
        case SMSG_ATTACKSTART:
        case SMSG_ATTACKSTOP:
        case SMSG_ATTACKERSTATEUPDATE:
        case SMSG_NOTIFICATION:
        case SMSG_SPELL_DELAYED:
        case SMSG_PLAY_SPELL_VISUAL:
        case SMSG_PLAY_SPELL_IMPACT:
        case SMSG_PLAY_OBJECT_SOUND:
        case SMSG_STANDSTATE_UPDATE:
        case SMSG_PLAY_SOUND:
        case SMSG_SPELL_UPDATE_CHAIN_TARGETS:
        case SMSG_PLAY_DANCE:
        case SMSG_HEALTH_UPDATE:
        case SMSG_POWER_UPDATE:
        case SMSG_HIGHEST_THREAT_UPDATE:
        case SMSG_THREAT_UPDATE:
        case SMSG_THREAT_REMOVE:
        case SMSG_THREAT_CLEAR:
        case SMSG_AURA_UPDATE_ALL:
        case SMSG_AURA_UPDATE:
            return true;
        default:
            return false;
    }
}

void PacketBatcher::AppendUpdateBlocks(std::vector<uint8>& stageBuf, uint32& stageBlockCount,
    uint8 const* blockPtr, std::size_t blockBytes, uint32 incomingBlocks)
{
    if (stageBuf.empty())
        stageBuf.resize(sizeof(uint32), 0);

    AppendBytes(stageBuf, blockPtr, blockBytes);
    stageBlockCount += incomingBlocks;
}

bool PacketBatcher::EmitUpdateObject(uint8 const* data, std::size_t size, bool encrypt, void* ctx, RawEmitFn emit)
{
    if (size > _config.UpdateObjectCompressThreshold)
    {
        if (_deflate.CompressWithSizeHeader(data, size, _compressScratch, _config.CompressionLevel) &&
            _compressScratch.size() < size)
        {
            EmittedPacketView pkt;
            pkt.Opcode = SMSG_COMPRESSED_UPDATE_OBJECT;
            pkt.Data = _compressScratch.data();
            pkt.Size = _compressScratch.size();
            pkt.Encrypt = encrypt;
            return emit(ctx, pkt);
        }
    }

    EmittedPacketView pkt;
    pkt.Opcode = SMSG_UPDATE_OBJECT;
    pkt.Data = data;
    pkt.Size = size;
    pkt.Encrypt = encrypt;
    return emit(ctx, pkt);
}

bool PacketBatcher::HandleUpdateObject(uint8 const* data, std::size_t size, bool encrypt, void* ctx, RawEmitFn emit)
{
    // Preserve strict causal ordering: flush any pending Stage 2 / Stage 3 batch before buffering an update object.
    if ((_stage2Count > 0 || _stage3Count > 0) && !FlushImpl(ctx, emit))
        return false;

    if (size < 5)
    {
        if (_updateBlockCount > 0 && !FlushUpdateObject(ctx, emit))
            return false;

        EmittedPacketView pkt;
        pkt.Opcode = SMSG_UPDATE_OBJECT;
        pkt.Data = data;
        pkt.Size = size;
        pkt.Encrypt = encrypt;
        return emit(ctx, pkt);
    }

    uint32 const incomingBlocks = ReadUInt32LE(data);
    if (incomingBlocks == 0)
    {
        if (_updateBlockCount > 0 && !FlushUpdateObject(ctx, emit))
            return false;

        EmittedPacketView pkt;
        pkt.Opcode = SMSG_UPDATE_OBJECT;
        pkt.Data = data;
        pkt.Size = size;
        pkt.Encrypt = encrypt;
        return emit(ctx, pkt);
    }

    if (size > MAX_UPDATE_OBJECT_COALESCE_BYTES)
    {
        if (_updateBlockCount > 0 && !FlushUpdateObject(ctx, emit))
            return false;

        return EmitUpdateObject(data, size, encrypt, ctx, emit);
    }

    uint8 const firstBlockType = data[4];
    uint8 const* blockPtr = data + sizeof(uint32);
    std::size_t const blockBytes = size - sizeof(uint32);

    // The client expects UPDATETYPE_OUT_OF_RANGE_OBJECTS strictly at block index 0 of its packet.
    // Multi-block packets may carry an out-of-range block or mixed lifecycle types, so only single-block
    // non-OUT_OF_RANGE packets coalesce onto an already non-empty update buffer.
    if (firstBlockType == UPDATETYPE_OUT_OF_RANGE_OBJECTS || incomingBlocks > 1)
    {
        if (_updateBlockCount > 0 && !FlushUpdateObject(ctx, emit))
            return false;
    }
    else if (_updateBlockCount > 0 &&
             (_updateBuf.size() + blockBytes > MAX_UPDATE_OBJECT_COALESCE_BYTES ||
              incomingBlocks > std::numeric_limits<uint32>::max() - _updateBlockCount))
    {
        if (!FlushUpdateObject(ctx, emit))
            return false;
    }

    if (_updateBlockCount == 0)
        _pendingEncrypt = encrypt;

    AppendUpdateBlocks(_updateBuf, _updateBlockCount, blockPtr, blockBytes, incomingBlocks);
    return true;
}

bool PacketBatcher::PushImpl(uint16 opcode, uint8 const* data, std::size_t size, bool encrypt, bool inWorld,
    void* ctx, RawEmitFn emit)
{
    if (size > 0 && !data)
        return false;

    if (HasPending() && encrypt != _pendingEncrypt)
    {
        if (!FlushImpl(ctx, emit))
            return false;
    }

    // Never wrap pre-world or loading-screen packets in 0x51E/0x2FB/0x514, while still compressing 0x0A9 -> 0x1F6.
    if (!inWorld || !_config.Enabled)
    {
        if (HasPending() && !FlushImpl(ctx, emit))
            return false;

        if (opcode == SMSG_UPDATE_OBJECT)
            return EmitUpdateObject(data, size, encrypt, ctx, emit);

        EmittedPacketView pkt;
        pkt.Opcode = opcode;
        pkt.Data = data;
        pkt.Size = size;
        pkt.Encrypt = encrypt;
        return emit(ctx, pkt);
    }

    if (IsNetThreadControlOpcode(opcode))
    {
        if (HasPending() && !FlushImpl(ctx, emit))
            return false;

        EmittedPacketView pkt;
        pkt.Opcode = opcode;
        pkt.Data = data;
        pkt.Size = size;
        pkt.Encrypt = encrypt;
        return emit(ctx, pkt);
    }

    if (opcode == SMSG_UPDATE_OBJECT)
        return HandleUpdateObject(data, size, encrypt, ctx, emit);

    if (IsStage2BatchableOpcode(opcode) && size <= MAX_PACKED_SUBMESSAGE_PAYLOAD)
    {
        if ((_updateBlockCount > 0 || _stage3Count > 0) && !FlushImpl(ctx, emit))
            return false;

        std::size_t const entryBytes = 3 + size;
        if (_stage2Count > 0 && _stage2Buf.size() + entryBytes > MAX_STAGE2_BUFFER_BYTES)
        {
            if (!FlushStage2(ctx, emit))
                return false;
        }

        if (_stage2Count == 0)
        {
            _pendingEncrypt = encrypt;
            _stage2Buf.resize(sizeof(uint32), 0);
        }

        _stage2Buf.push_back(static_cast<uint8>(2 + size));
        AppendUInt16LE(_stage2Buf, opcode);
        AppendBytes(_stage2Buf, data, size);
        ++_stage2Count;
        return true;
    }

    if (IsCombatLogBatchableOpcode(opcode))
    {
        if ((_updateBlockCount > 0 || _stage2Count > 0) && !FlushImpl(ctx, emit))
            return false;

        if (size > MAX_COMBAT_LOG_BATCH_BYTES - COMBAT_LOG_HEADER_BYTES - COMBAT_LOG_ENTRY_HEADER_BYTES)
        {
            if (_stage3Count > 0 && !FlushStage3(ctx, emit))
                return false;

            EmittedPacketView pkt;
            pkt.Opcode = opcode;
            pkt.Data = data;
            pkt.Size = size;
            pkt.Encrypt = encrypt;
            return emit(ctx, pkt);
        }

        std::size_t const entryBytes = COMBAT_LOG_ENTRY_HEADER_BYTES + size;
        if (_stage3Count > 0 && _stage3Buf.size() + entryBytes > MAX_COMBAT_LOG_BATCH_BYTES)
        {
            if (!FlushStage3(ctx, emit))
                return false;
        }

        if (_stage3Count == 0)
        {
            _pendingEncrypt = encrypt;
            _stage3Buf.resize(COMBAT_LOG_HEADER_BYTES, 0);
            _stage3SingleOpcode = opcode;
            _stage3SinglePayloadSize = size;
        }

        // Client expects entryTime == baseTime (0) for same-tick dispatch, followed by 4-byte uint32 opcode.
        AppendUInt32LE(_stage3Buf, 0);
        AppendUInt32LE(_stage3Buf, static_cast<uint32>(opcode));
        AppendBytes(_stage3Buf, data, size);
        ++_stage3Count;

        // The client may abort early to end-of-packet on these opcodes when the unit or spell is missing.
        // Flushing immediately ensures they are always standalone or the final entry of 0x514 with no trailing entries.
        if (opcode == SMSG_PERIODICAURALOG || opcode == SMSG_SPELLLOGEXECUTE)
            return FlushStage3(ctx, emit);

        return true;
    }

    // Causal barrier or non-batchable packet: flush any pending batch first, then emit standalone.
    if (HasPending() && !FlushImpl(ctx, emit))
        return false;

    EmittedPacketView pkt;
    pkt.Opcode = opcode;
    pkt.Data = data;
    pkt.Size = size;
    pkt.Encrypt = encrypt;
    return emit(ctx, pkt);
}

bool PacketBatcher::FlushUpdateObject(void* ctx, RawEmitFn emit)
{
    if (_updateBlockCount == 0)
        return true;

    WriteUInt32LE(_updateBuf.data(), _updateBlockCount);
    bool const ok = EmitUpdateObject(_updateBuf.data(), _updateBuf.size(), _pendingEncrypt, ctx, emit);
    _updateBuf.clear();
    _updateBlockCount = 0;
    return ok;
}

bool PacketBatcher::FlushStage2(void* ctx, RawEmitFn emit)
{
    if (_stage2Count == 0)
        return true;

    std::size_t const totalEnd = _stage2Buf.size();
    std::size_t chunkStart = sizeof(uint32);
    bool ok = true;

    while (chunkStart < totalEnd)
    {
        std::size_t chunkEnd = chunkStart;
        uint32 chunkCount = 0;

        // Enforce client stack safety cap on each packed/compressed chunk (uncompressedSize <= 8192 bytes).
        while (chunkEnd < totalEnd)
        {
            std::size_t const subLen = _stage2Buf[chunkEnd];
            std::size_t const entrySize = 1 + subLen;
            if (chunkCount > 0 && (chunkEnd - chunkStart) + entrySize > MAX_COMPRESSED_MOVES_UNCOMPRESSED)
                break;

            chunkEnd += entrySize;
            ++chunkCount;
        }

        if (chunkCount == 1)
        {
            uint8 const* entry = _stage2Buf.data() + chunkStart;
            uint8 const subLen = entry[0];
            uint16 const opcode = static_cast<uint16>(entry[1]) | (static_cast<uint16>(entry[2]) << 8);
            std::size_t const payloadLen = static_cast<std::size_t>(subLen - 2);

            EmittedPacketView pkt;
            pkt.Opcode = opcode;
            pkt.Data = payloadLen > 0 ? (entry + 3) : nullptr;
            pkt.Size = payloadLen;
            pkt.Encrypt = _pendingEncrypt;
            ok = emit(ctx, pkt);
        }
        else
        {
            uint8 const* chunkData = _stage2Buf.data() + chunkStart;
            std::size_t const chunkBytes = chunkEnd - chunkStart;
            bool emittedCompressed = false;

            if (chunkBytes >= _config.MovesCompressThreshold)
            {
                bool const compressed = _deflate.CompressWithSizeHeader(
                    chunkData, chunkBytes, _compressScratch, _config.CompressionLevel);
                if (compressed && _compressScratch.size() < sizeof(uint32) + chunkBytes)
                {
                    EmittedPacketView pkt;
                    pkt.Opcode = SMSG_COMPRESSED_MOVES;
                    pkt.Data = _compressScratch.data();
                    pkt.Size = _compressScratch.size();
                    pkt.Encrypt = _pendingEncrypt;
                    ok = emit(ctx, pkt);
                    emittedCompressed = true;
                }
            }

            if (!emittedCompressed)
            {
                // The client expects a leading 4-byte uint32_le sub-payload byte length in SMSG_MULTIPLE_MOVES.
                if (chunkStart == sizeof(uint32))
                {
                    WriteUInt32LE(_stage2Buf.data(), static_cast<uint32>(chunkBytes));

                    EmittedPacketView pkt;
                    pkt.Opcode = SMSG_MULTIPLE_MOVES;
                    pkt.Data = _stage2Buf.data();
                    pkt.Size = sizeof(uint32) + chunkBytes;
                    pkt.Encrypt = _pendingEncrypt;
                    ok = emit(ctx, pkt);
                }
                else
                {
                    _stage2EmitScratch.resize(sizeof(uint32));
                    WriteUInt32LE(_stage2EmitScratch.data(), static_cast<uint32>(chunkBytes));
                    AppendBytes(_stage2EmitScratch, chunkData, chunkBytes);

                    EmittedPacketView pkt;
                    pkt.Opcode = SMSG_MULTIPLE_MOVES;
                    pkt.Data = _stage2EmitScratch.data();
                    pkt.Size = _stage2EmitScratch.size();
                    pkt.Encrypt = _pendingEncrypt;
                    ok = emit(ctx, pkt);
                }
            }
        }

        if (!ok)
            break;

        chunkStart = chunkEnd;
    }

    _stage2Buf.clear();
    _stage2Count = 0;
    return ok;
}

bool PacketBatcher::FlushStage3(void* ctx, RawEmitFn emit)
{
    if (_stage3Count == 0)
        return true;

    bool ok = true;
    if (_stage3Count == 1)
    {
        EmittedPacketView pkt;
        pkt.Opcode = _stage3SingleOpcode;
        pkt.Data = _stage3SinglePayloadSize > 0
            ? (_stage3Buf.data() + COMBAT_LOG_HEADER_BYTES + COMBAT_LOG_ENTRY_HEADER_BYTES)
            : nullptr;
        pkt.Size = _stage3SinglePayloadSize;
        pkt.Encrypt = _pendingEncrypt;
        ok = emit(ctx, pkt);
    }
    else
    {
        WriteUInt32LE(_stage3Buf.data(), _stage3Count);
        WriteUInt32LE(_stage3Buf.data() + sizeof(uint32), 0);

        EmittedPacketView pkt;
        pkt.Opcode = SMSG_SEND_ALL_COMBAT_LOG;
        pkt.Data = _stage3Buf.data();
        pkt.Size = _stage3Buf.size();
        pkt.Encrypt = _pendingEncrypt;
        ok = emit(ctx, pkt);
    }

    _stage3Buf.clear();
    _stage3Count = 0;
    _stage3SingleOpcode = 0;
    _stage3SinglePayloadSize = 0;
    return ok;
}

bool PacketBatcher::FlushImpl(void* ctx, RawEmitFn emit)
{
    if (!FlushUpdateObject(ctx, emit))
    {
        Clear();
        return false;
    }

    if (!FlushStage2(ctx, emit))
    {
        Clear();
        return false;
    }

    if (!FlushStage3(ctx, emit))
    {
        Clear();
        return false;
    }

    return true;
}
