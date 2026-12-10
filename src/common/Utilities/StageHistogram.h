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

#ifndef ACORE_STAGE_HISTOGRAM_H
#define ACORE_STAGE_HISTOGRAM_H

#include "Define.h"
#include "StringFormat.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

class MicrosecondHistogram
{
public:
    static constexpr std::size_t NUM_BUCKETS = 64;
    static constexpr uint32 OCTAVE_SUB_BITS = 2;
    static constexpr uint32 FIRST_OCTAVE_BIT = 5;  // 32 us
    static constexpr uint32 LAST_OCTAVE_BIT = 19;  // [524288, 1048576) us
    static constexpr std::size_t FIRST_OCTAVE_BUCKET = 3;
    static constexpr uint64 MAX_TRACKED_US = uint64(1) << (LAST_OCTAVE_BIT + 1); // 1,048,576 us

    MicrosecondHistogram() = default;

    void Record(uint64 durationUs)
    {
        ++_buckets[BucketIndex(durationUs)];
        if (_count == 0)
        {
            _minUs = durationUs;
            _maxUs = durationUs;
        }
        else
        {
            if (durationUs < _minUs)
                _minUs = durationUs;

            if (durationUs > _maxUs)
                _maxUs = durationUs;
        }

        ++_count;
        constexpr uint64 MAX_U64 = std::numeric_limits<uint64>::max();
        _sumUs = (durationUs > MAX_U64 - _sumUs) ? MAX_U64 : (_sumUs + durationUs);
    }

    void Reset()
    {
        _buckets.fill(0);
        _count = 0;
        _sumUs = 0;
        _minUs = 0;
        _maxUs = 0;
    }

    void Merge(MicrosecondHistogram const& other)
    {
        if (other._count == 0)
            return;

        if (_count == 0)
        {
            *this = other;
            return;
        }

        for (std::size_t i = 0; i < NUM_BUCKETS; ++i)
            _buckets[i] += other._buckets[i];

        _count += other._count;
        constexpr uint64 MAX_U64 = std::numeric_limits<uint64>::max();
        _sumUs = (other._sumUs > MAX_U64 - _sumUs) ? MAX_U64 : (_sumUs + other._sumUs);
        if (other._minUs < _minUs)
            _minUs = other._minUs;

        if (other._maxUs > _maxUs)
            _maxUs = other._maxUs;
    }

    [[nodiscard]] uint64 Count() const { return _count; }
    [[nodiscard]] uint64 SumUs() const { return _sumUs; }
    [[nodiscard]] uint64 MinUs() const { return _count ? _minUs : 0; }
    [[nodiscard]] uint64 MaxUs() const { return _maxUs; }

    [[nodiscard]] double MeanUs() const
    {
        if (_count == 0)
            return 0.0;

        return static_cast<double>(_sumUs) / static_cast<double>(_count);
    }

    [[nodiscard]] uint64 BucketCount(std::size_t index) const
    {
        if (index >= NUM_BUCKETS)
            return 0;

        return _buckets[index];
    }

    [[nodiscard]] uint64 PercentileUs(double pct) const
    {
        if (_count == 0)
            return 0;

        if (!(pct > 0.0))
            return _minUs;

        if (pct >= 100.0)
            return _maxUs;

        double const target = (pct / 100.0) * static_cast<double>(_count);
        uint64 cumulative = 0;

        for (std::size_t i = 0; i < NUM_BUCKETS; ++i)
        {
            uint64 const bucketCount = _buckets[i];
            if (bucketCount == 0)
                continue;

            uint64 const prev = cumulative;
            cumulative += bucketCount;
            if (static_cast<double>(cumulative) < target)
                continue;

            std::pair<uint64, uint64> const bounds = BucketBounds(i);
            uint64 const effLow = std::max(bounds.first, _minUs);
            uint64 effHigh = (i == NUM_BUCKETS - 1)
                ? std::max(effLow, _maxUs)
                : std::min(bounds.second - 1, _maxUs);
            if (effHigh < effLow)
                effHigh = effLow;

            double const pos = std::clamp(
                target - static_cast<double>(prev), 0.0, static_cast<double>(bucketCount));
            double const frac = (bucketCount > 1)
                ? std::clamp((pos - 0.5) / static_cast<double>(bucketCount), 0.0, 1.0)
                : 0.5;

            uint64 const span = effHigh - effLow;
            double const scaled = std::round(frac * static_cast<double>(span));
            uint64 const delta = (scaled >= static_cast<double>(span))
                ? span
                : (scaled > 0.0 ? static_cast<uint64>(scaled) : 0);
            return effLow + delta;
        }

        return _maxUs;
    }

    [[nodiscard]] static constexpr std::size_t BucketIndex(uint64 durationUs)
    {
        if (durationUs == 0)
            return 0;

        if (durationUs < 8)
            return 1;

        if (durationUs < (uint64(1) << FIRST_OCTAVE_BIT))
            return 2;

        if (durationUs >= MAX_TRACKED_US)
            return NUM_BUCKETS - 1;

        uint32 const msb = static_cast<uint32>(std::bit_width(durationUs)) - 1;
        uint32 const subMask = (uint32(1) << OCTAVE_SUB_BITS) - 1;
        uint32 const sub = static_cast<uint32>((durationUs >> (msb - OCTAVE_SUB_BITS)) & subMask);
        std::size_t const octaveIndex = static_cast<std::size_t>(msb - FIRST_OCTAVE_BIT);
        return FIRST_OCTAVE_BUCKET + (octaveIndex << OCTAVE_SUB_BITS) + sub;
    }

    // Returns half-open [low, high) microsecond bounds for buckets 0..62,
    // and [MAX_TRACKED_US, UINT64_MAX] for overflow bucket 63.
    [[nodiscard]] static constexpr std::pair<uint64, uint64> BucketBounds(std::size_t index)
    {
        if (index == 0)
            return std::pair<uint64, uint64>(0, 1);

        if (index == 1)
            return std::pair<uint64, uint64>(1, 8);

        if (index == 2)
            return std::pair<uint64, uint64>(8, uint64(1) << FIRST_OCTAVE_BIT);

        if (index >= NUM_BUCKETS - 1)
            return std::pair<uint64, uint64>(MAX_TRACKED_US, std::numeric_limits<uint64>::max());

        std::size_t const offset = index - FIRST_OCTAVE_BUCKET;
        uint32 const msb = FIRST_OCTAVE_BIT + static_cast<uint32>(offset >> OCTAVE_SUB_BITS);
        uint32 const sub = static_cast<uint32>(offset & ((std::size_t(1) << OCTAVE_SUB_BITS) - 1));
        uint64 const step = uint64(1) << (msb - OCTAVE_SUB_BITS);
        uint64 const low = (uint64(1) << msb) + static_cast<uint64>(sub) * step;
        return std::pair<uint64, uint64>(low, low + step);
    }

private:
    std::array<uint64, NUM_BUCKETS> _buckets{};
    uint64 _count{ 0 };
    uint64 _sumUs{ 0 };
    uint64 _minUs{ 0 };
    uint64 _maxUs{ 0 };
};

enum class TickStage : uint8
{
    WorldTotal = 0,
    WorldSessions,
    WorldMapsDispatchWait,
    WorldMapsDelayed,
    WorldBgPvpLfg,
    WorldSqlCallbacks,
    WorldScripts,
    MapTotal,
    MapDynamicTree,
    MapSessions,
    MapPlayers,
    MapNonPlayerObjects,
    MapPathfindingSync,
    MapPathfindingAsyncDrain,
    MapSendObjectUpdates,
    MapMoveLists,
    MapVisibility,
    MapScriptsMisc,
    MapDelayedUpdate,
    PathAsyncQueueWait,
    PathAsyncSolve,
    Count
};

class TickStageProfile
{
public:
    static constexpr std::size_t STAGE_COUNT = static_cast<std::size_t>(TickStage::Count);

    TickStageProfile() = default;

    [[nodiscard]] static constexpr std::string_view GetStageName(TickStage stage)
    {
        switch (stage)
        {
            case TickStage::WorldTotal:               return "WorldTotal";
            case TickStage::WorldSessions:            return "WorldSessions";
            case TickStage::WorldMapsDispatchWait:    return "WorldMapsDispatchWait";
            case TickStage::WorldMapsDelayed:         return "WorldMapsDelayed";
            case TickStage::WorldBgPvpLfg:            return "WorldBgPvpLfg";
            case TickStage::WorldSqlCallbacks:        return "WorldSqlCallbacks";
            case TickStage::WorldScripts:             return "WorldScripts";
            case TickStage::MapTotal:                 return "MapTotal";
            case TickStage::MapDynamicTree:           return "MapDynamicTree";
            case TickStage::MapSessions:              return "MapSessions";
            case TickStage::MapPlayers:               return "MapPlayers";
            case TickStage::MapNonPlayerObjects:      return "MapNonPlayerObjects";
            case TickStage::MapPathfindingSync:       return "MapPathfindingSync";
            case TickStage::MapPathfindingAsyncDrain: return "MapPathfindingAsyncDrain";
            case TickStage::MapSendObjectUpdates:     return "MapSendObjectUpdates";
            case TickStage::MapMoveLists:             return "MapMoveLists";
            case TickStage::MapVisibility:            return "MapVisibility";
            case TickStage::MapScriptsMisc:           return "MapScriptsMisc";
            case TickStage::MapDelayedUpdate:         return "MapDelayedUpdate";
            case TickStage::PathAsyncQueueWait:       return "PathAsyncQueueWait";
            case TickStage::PathAsyncSolve:           return "PathAsyncSolve";
            default:                                  return "Unknown";
        }
    }

    [[nodiscard]] MicrosecondHistogram& Stage(TickStage stage)
    {
        std::size_t const idx = static_cast<std::size_t>(stage);
        return _stages[idx < STAGE_COUNT ? idx : 0];
    }

    [[nodiscard]] MicrosecondHistogram const& Stage(TickStage stage) const
    {
        std::size_t const idx = static_cast<std::size_t>(stage);
        return _stages[idx < STAGE_COUNT ? idx : 0];
    }

    void Record(TickStage stage, uint64 durationUs)
    {
        std::size_t const idx = static_cast<std::size_t>(stage);
        if (idx >= STAGE_COUNT)
            return;

        _stages[idx].Record(durationUs);
    }

    void MergeFrom(TickStageProfile const& other)
    {
        for (std::size_t i = 0; i < STAGE_COUNT; ++i)
            _stages[i].Merge(other._stages[i]);
    }

    void Reset()
    {
        for (MicrosecondHistogram& hist : _stages)
            hist.Reset();
    }

    [[nodiscard]] bool Empty() const
    {
        for (MicrosecondHistogram const& hist : _stages)
            if (hist.Count() > 0)
                return false;

        return true;
    }

    [[nodiscard]] std::string FormatText(bool includeEmpty = false) const
    {
        std::string out;
        out.reserve(2048);
        out += "Stage                       Count     Mean(us)"
               "      p50      p90      p95      p99    p99.9      Max   Sum(ms)\n";

        for (std::size_t i = 0; i < STAGE_COUNT; ++i)
        {
            MicrosecondHistogram const& hist = _stages[i];
            if (!includeEmpty && hist.Count() == 0)
                continue;

            TickStage const stage = static_cast<TickStage>(i);
            double const sumMs = static_cast<double>(hist.SumUs()) / 1000.0;
            out += Acore::StringFormat(
                "{:<26} {:>6} {:>12.1f} {:>8} {:>8} {:>8} {:>8} {:>8} {:>8} {:>9.2f}\n",
                GetStageName(stage),
                hist.Count(),
                hist.MeanUs(),
                hist.PercentileUs(50.0),
                hist.PercentileUs(90.0),
                hist.PercentileUs(95.0),
                hist.PercentileUs(99.0),
                hist.PercentileUs(99.9),
                hist.MaxUs(),
                sumMs);
        }

        return out;
    }

    [[nodiscard]] std::string FormatJson(bool includeEmpty = false) const
    {
        std::string out;
        out.reserve(2048);
        out += "{\"stages\":{";

        bool first = true;
        for (std::size_t i = 0; i < STAGE_COUNT; ++i)
        {
            MicrosecondHistogram const& hist = _stages[i];
            if (!includeEmpty && hist.Count() == 0)
                continue;

            if (!first)
                out += ',';

            first = false;
            TickStage const stage = static_cast<TickStage>(i);
            out += Acore::StringFormat(
                "\"{}\":{{\"count\":{},\"sum_us\":{},\"mean_us\":{:.2f},\"min_us\":{},"
                "\"p50_us\":{},\"p90_us\":{},\"p95_us\":{},\"p99_us\":{},\"p999_us\":{},\"max_us\":{}}}",
                GetStageName(stage),
                hist.Count(),
                hist.SumUs(),
                hist.MeanUs(),
                hist.MinUs(),
                hist.PercentileUs(50.0),
                hist.PercentileUs(90.0),
                hist.PercentileUs(95.0),
                hist.PercentileUs(99.0),
                hist.PercentileUs(99.9),
                hist.MaxUs());
        }

        out += "}}";
        return out;
    }

private:
    std::array<MicrosecondHistogram, STAGE_COUNT> _stages{};
};

class ScopedStageTimer
{
public:
    explicit ScopedStageTimer(MicrosecondHistogram& histogram, bool enabled = true)
        : _histogram(enabled ? &histogram : nullptr)
    {
        if (_histogram)
            _start = std::chrono::steady_clock::now();
    }

    ScopedStageTimer(TickStageProfile& profile, TickStage stage, bool enabled = true)
        : _histogram((enabled && static_cast<std::size_t>(stage) < TickStageProfile::STAGE_COUNT)
                     ? &profile.Stage(stage)
                     : nullptr)
    {
        if (_histogram)
            _start = std::chrono::steady_clock::now();
    }

    ~ScopedStageTimer()
    {
        Stop();
    }

    ScopedStageTimer(ScopedStageTimer const&) = delete;
    ScopedStageTimer& operator=(ScopedStageTimer const&) = delete;
    ScopedStageTimer(ScopedStageTimer&&) = delete;
    ScopedStageTimer& operator=(ScopedStageTimer&&) = delete;

    void Stop()
    {
        if (!_histogram)
            return;

        auto const elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - _start).count();
        _histogram->Record(elapsed > 0 ? static_cast<uint64>(elapsed) : 0);
        _histogram = nullptr;
    }

private:
    MicrosecondHistogram* _histogram{ nullptr };
    std::chrono::steady_clock::time_point _start{};
};

#endif // ACORE_STAGE_HISTOGRAM_H
