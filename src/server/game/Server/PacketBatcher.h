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

#ifndef ACORE_PACKETBATCHER_H
#define ACORE_PACKETBATCHER_H

#include "Common.h"
#include "RefCountedPacketBuf.h"
#include <cstddef>
#include <type_traits>
#include <utility>
#include <vector>

class ZlibDeflateStream;

struct PacketBatcherConfig
{
    bool Enabled = true;
    uint32 MovesCompressThreshold = 300;
    uint32 UpdateObjectCompressThreshold = 100;
    int CompressionLevel = 1;
};

/// Non-owning view of a finalized packet ready for wire framing and encryption.
/// Data is valid only for the duration of the emit callback invocation.
struct EmittedPacketView
{
    uint16 Opcode = 0;
    uint8 const* Data = nullptr;
    std::size_t Size = 0;
    bool Encrypt = true;
};

/// Socket-independent causal-order-preserving wire batcher for WoW 3.3.5a client-native batch opcodes:
///   - SMSG_UPDATE_OBJECT / SMSG_COMPRESSED_UPDATE_OBJECT (0x0A9 / 0x1F6, OUT_OF_RANGE strictly block 0)
///   - SMSG_MULTIPLE_MOVES / SMSG_COMPRESSED_MOVES (0x51E / 0x2FB) movement & small visual batch
///   - SMSG_SEND_ALL_COMBAT_LOG (0x514) combat log batch
/// Switching batch categories or hitting a barrier flushes the active batch first to preserve strict FIFO order.
class AC_GAME_API PacketBatcher
{
public:
    static constexpr std::size_t MAX_PACKED_SUBMESSAGE_PAYLOAD = 253;
    static constexpr std::size_t MAX_COMPRESSED_MOVES_UNCOMPRESSED = 8192;
    static constexpr std::size_t MAX_COMBAT_LOG_BATCH_BYTES = 32768;
    static constexpr std::size_t MAX_UPDATE_OBJECT_COALESCE_BYTES = 131072;

    explicit PacketBatcher(PacketBatcherConfig const& config, ZlibDeflateStream& deflateStream);

    PacketBatcher(PacketBatcher const&) = delete;
    PacketBatcher& operator=(PacketBatcher const&) = delete;

    [[nodiscard]] static PacketBatcher& ThreadLocal();

    void SetConfig(PacketBatcherConfig const& config) noexcept { _config = config; }
    [[nodiscard]] PacketBatcherConfig const& GetConfig() const noexcept { return _config; }

    [[nodiscard]] bool HasPending() const noexcept
    {
        return _updateBlockCount > 0 || _stage2Count > 0 || _stage3Count > 0;
    }

    void Clear() noexcept;

    template<typename EmitFn>
    bool Push(uint16 opcode, uint8 const* data, std::size_t size, bool encrypt, bool inWorld, EmitFn&& emit)
    {
        return PushImpl(opcode, data, size, encrypt, inWorld, &emit,
            [](void* ctx, EmittedPacketView const& pkt) -> bool
            {
                return (*static_cast<std::remove_reference_t<EmitFn>*>(ctx))(pkt);
            });
    }

    template<typename EmitFn>
    bool Push(RefCountedPacketBuf const& buf, bool encrypt, bool inWorld, EmitFn&& emit)
    {
        return Push(buf.GetOpcode(), buf.Data(), buf.Size(), encrypt, inWorld, std::forward<EmitFn>(emit));
    }

    template<typename EmitFn>
    bool Flush(EmitFn&& emit)
    {
        return FlushImpl(&emit,
            [](void* ctx, EmittedPacketView const& pkt) -> bool
            {
                return (*static_cast<std::remove_reference_t<EmitFn>*>(ctx))(pkt);
            });
    }

    /// Returns true for opcodes handled on the client network thread that must never be wrapped in 0x51E/0x2FB.
    [[nodiscard]] static bool IsNetThreadControlOpcode(uint16 opcode) noexcept;

    /// Returns true for the 9 combat log opcodes supported by SMSG_SEND_ALL_COMBAT_LOG (0x514).
    [[nodiscard]] static bool IsCombatLogBatchableOpcode(uint16 opcode) noexcept;

    /// Returns true for in-world movement and small visual opcodes eligible for 0x51E/0x2FB packing.
    [[nodiscard]] static bool IsStage2BatchableOpcode(uint16 opcode) noexcept;

private:
    using RawEmitFn = bool(*)(void*, EmittedPacketView const&);

    bool PushImpl(uint16 opcode, uint8 const* data, std::size_t size, bool encrypt, bool inWorld,
        void* ctx, RawEmitFn emit);
    bool FlushImpl(void* ctx, RawEmitFn emit);

    bool HandleUpdateObject(uint8 const* data, std::size_t size, bool encrypt, void* ctx, RawEmitFn emit);
    bool EmitUpdateObject(uint8 const* data, std::size_t size, bool encrypt, void* ctx, RawEmitFn emit);

    bool FlushUpdateObject(void* ctx, RawEmitFn emit);
    bool FlushStage2(void* ctx, RawEmitFn emit);
    bool FlushStage3(void* ctx, RawEmitFn emit);

    static void AppendUpdateBlocks(std::vector<uint8>& stageBuf, uint32& stageBlockCount,
        uint8 const* blockPtr, std::size_t blockBytes, uint32 incomingBlocks);

    PacketBatcherConfig _config;
    ZlibDeflateStream& _deflate;
    bool _pendingEncrypt{true};

    std::vector<uint8> _updateBuf;
    uint32 _updateBlockCount{0};

    std::vector<uint8> _stage2Buf;
    uint32 _stage2Count{0};
    std::vector<uint8> _stage2EmitScratch;

    std::vector<uint8> _stage3Buf;
    uint32 _stage3Count{0};
    uint16 _stage3SingleOpcode{0};
    std::size_t _stage3SinglePayloadSize{0};

    std::vector<uint8> _compressScratch;
};

#endif // ACORE_PACKETBATCHER_H
