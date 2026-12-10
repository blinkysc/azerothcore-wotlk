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

#ifndef ACORE_ZLIBDEFLATESTREAM_H
#define ACORE_ZLIBDEFLATESTREAM_H

#include "Common.h"
#include <cstddef>
#include <memory>
#include <vector>

/// Reusable per-thread zlib deflate compressor avoiding per-packet deflateInit/deflateEnd allocations.
/// Not thread-safe across threads; use ThreadLocal() on each network I/O thread or own an instance per thread.
class AC_GAME_API ZlibDeflateStream
{
public:
    ZlibDeflateStream();
    ~ZlibDeflateStream();

    ZlibDeflateStream(ZlibDeflateStream const&) = delete;
    ZlibDeflateStream& operator=(ZlibDeflateStream const&) = delete;

    /// Compresses src[0..srcSize) into dst as [uint32_le srcSize][zlib stream].
    /// Verifies deflateReset() and deflate(..., Z_FINISH) == Z_STREAM_END; clears dst and returns false on error.
    [[nodiscard]] bool CompressWithSizeHeader(uint8 const* src, std::size_t srcSize,
        std::vector<uint8>& dst, int level);

    [[nodiscard]] static ZlibDeflateStream& ThreadLocal();

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] int GetLevel() const noexcept;
    [[nodiscard]] uint64 GetInitCount() const noexcept;
    [[nodiscard]] uint64 GetResetCount() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

#endif // ACORE_ZLIBDEFLATESTREAM_H
