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

#include "ZlibDeflateStream.h"
#include "Log.h"
#include <cstring>
#include <limits>
#include <zlib.h>

struct ZlibDeflateStream::Impl
{
    z_stream Stream{};
    bool Initialized{false};
    bool NeedsReset{false};
    int Level{0};
    uint64 InitCount{0};
    uint64 ResetCount{0};

    ~Impl()
    {
        Shutdown();
    }

    void Shutdown() noexcept
    {
        if (Initialized)
        {
            deflateEnd(&Stream);
            Initialized = false;
            NeedsReset = false;
        }
    }

    bool Prepare(int level)
    {
        if (Initialized && Level != level)
            Shutdown();

        if (!Initialized)
        {
            std::memset(&Stream, 0, sizeof(Stream));
            int const initRes = deflateInit(&Stream, level);
            if (initRes != Z_OK)
            {
                LOG_ERROR("network", "ZlibDeflateStream: deflateInit(level={}) failed: {} ({})",
                    level, initRes, zError(initRes));
                return false;
            }

            Initialized = true;
            NeedsReset = false;
            Level = level;
            ++InitCount;
            return true;
        }

        if (NeedsReset)
        {
            int const resetRes = deflateReset(&Stream);
            if (resetRes != Z_OK)
            {
                LOG_ERROR("network", "ZlibDeflateStream: deflateReset failed: {} ({})",
                    resetRes, zError(resetRes));
                Shutdown();
                return false;
            }

            NeedsReset = false;
            ++ResetCount;
        }

        return true;
    }
};

ZlibDeflateStream::ZlibDeflateStream()
    : _impl(std::make_unique<Impl>())
{
}

ZlibDeflateStream::~ZlibDeflateStream() = default;

bool ZlibDeflateStream::CompressWithSizeHeader(uint8 const* src, std::size_t srcSize,
    std::vector<uint8>& dst, int level)
{
    dst.clear();

    if (srcSize > std::numeric_limits<uint32>::max() || srcSize > std::numeric_limits<uInt>::max())
        return false;

    if (srcSize > 0 && !src)
        return false;

    if (!_impl->Prepare(level))
        return false;

    uLong const bound = deflateBound(&_impl->Stream, static_cast<uLong>(srcSize));
    if (bound > std::numeric_limits<uInt>::max() ||
        bound > std::numeric_limits<std::size_t>::max() - sizeof(uint32))
    {
        return false;
    }

    dst.resize(sizeof(uint32) + static_cast<std::size_t>(bound));

    uint32 const uncompressedSize = static_cast<uint32>(srcSize);
    dst[0] = static_cast<uint8>(uncompressedSize & 0xFFu);
    dst[1] = static_cast<uint8>((uncompressedSize >> 8) & 0xFFu);
    dst[2] = static_cast<uint8>((uncompressedSize >> 16) & 0xFFu);
    dst[3] = static_cast<uint8>((uncompressedSize >> 24) & 0xFFu);

    static Bytef const emptyInput = 0;
    _impl->Stream.next_in = (srcSize > 0)
        ? const_cast<Bytef*>(reinterpret_cast<Bytef const*>(src))
        : const_cast<Bytef*>(&emptyInput);
    _impl->Stream.avail_in = static_cast<uInt>(srcSize);
    _impl->Stream.next_out = reinterpret_cast<Bytef*>(dst.data() + sizeof(uint32));
    _impl->Stream.avail_out = static_cast<uInt>(bound);

    // Mark dirty before deflate so a failed/aborted call never skips reset or leaves corrupt state.
    _impl->NeedsReset = true;

    int const finishRes = deflate(&_impl->Stream, Z_FINISH);
    if (finishRes != Z_STREAM_END || _impl->Stream.avail_in != 0)
    {
        LOG_ERROR("network", "ZlibDeflateStream: deflate(Z_FINISH) failed: {} ({}), avail_in={}",
            finishRes, zError(finishRes), _impl->Stream.avail_in);
        _impl->Shutdown();
        dst.clear();
        return false;
    }

    std::size_t const compressedSize = static_cast<std::size_t>(_impl->Stream.total_out);
    dst.resize(sizeof(uint32) + compressedSize);
    return true;
}

ZlibDeflateStream& ZlibDeflateStream::ThreadLocal()
{
    thread_local ZlibDeflateStream instance;
    return instance;
}

bool ZlibDeflateStream::IsInitialized() const noexcept
{
    return _impl->Initialized;
}

int ZlibDeflateStream::GetLevel() const noexcept
{
    return _impl->Level;
}

uint64 ZlibDeflateStream::GetInitCount() const noexcept
{
    return _impl->InitCount;
}

uint64 ZlibDeflateStream::GetResetCount() const noexcept
{
    return _impl->ResetCount;
}
