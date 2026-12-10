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

#include "StageHistogram.h"
#include "gtest/gtest.h"
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <thread>

namespace
{
    bool HasBalancedJsonBracesAndQuotes(std::string const& json)
    {
        if (json.empty() || json.front() != '{' || json.back() != '}')
            return false;

        int depth = 0;
        bool inQuotes = false;
        char prevNonSpace = '\0';

        for (char c : json)
        {
            if (c == '"' && prevNonSpace != '\\')
                inQuotes = !inQuotes;
            else if (!inQuotes)
            {
                if (c == '{')
                    ++depth;
                else if (c == '}')
                {
                    if (prevNonSpace == ',')
                        return false;

                    --depth;
                    if (depth < 0)
                        return false;
                }
            }

            if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
                prevNonSpace = c;
        }

        return !inQuotes && depth == 0;
    }

    double RelativeError(uint64 actual, uint64 expected)
    {
        if (expected == 0)
            return actual == 0 ? 0.0 : 1.0;

        double const diff = std::fabs(static_cast<double>(actual) - static_cast<double>(expected));
        return diff / static_cast<double>(expected);
    }
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, EmptyHistogramDefaults)
{
    MicrosecondHistogram hist;
    EXPECT_EQ(hist.Count(), 0u);
    EXPECT_EQ(hist.SumUs(), 0u);
    EXPECT_EQ(hist.MinUs(), 0u);
    EXPECT_EQ(hist.MaxUs(), 0u);
    EXPECT_DOUBLE_EQ(hist.MeanUs(), 0.0);
    EXPECT_EQ(hist.PercentileUs(0.0), 0u);
    EXPECT_EQ(hist.PercentileUs(50.0), 0u);
    EXPECT_EQ(hist.PercentileUs(95.0), 0u);
    EXPECT_EQ(hist.PercentileUs(99.0), 0u);
    EXPECT_EQ(hist.PercentileUs(100.0), 0u);
    EXPECT_EQ(hist.BucketCount(MicrosecondHistogram::NUM_BUCKETS), 0u);
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, BucketBoundariesCoverFullRange)
{
    // Verify all 64 bucket bounds are contiguous and strictly increasing.
    for (std::size_t i = 0; i < MicrosecondHistogram::NUM_BUCKETS; ++i)
    {
        auto const bounds = MicrosecondHistogram::BucketBounds(i);
        EXPECT_LT(bounds.first, bounds.second);
        EXPECT_EQ(MicrosecondHistogram::BucketIndex(bounds.first), i);

        if (i + 1 < MicrosecondHistogram::NUM_BUCKETS)
        {
            auto const nextBounds = MicrosecondHistogram::BucketBounds(i + 1);
            EXPECT_EQ(bounds.second, nextBounds.first);
            EXPECT_EQ(MicrosecondHistogram::BucketIndex(bounds.second - 1), i);
        }
    }

    // Key boundary points across 0 us to > 1,000,000 us.
    std::array<uint64, 6> const samples = { 0, 1, 50, 1000, 50000, 2000000 };
    MicrosecondHistogram hist;
    std::size_t prevBucket = 0;

    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        uint64 const sample = samples[i];
        std::size_t const bucket = MicrosecondHistogram::BucketIndex(sample);
        EXPECT_LT(bucket, MicrosecondHistogram::NUM_BUCKETS);

        auto const bounds = MicrosecondHistogram::BucketBounds(bucket);
        EXPECT_GE(sample, bounds.first);
        if (bucket + 1 < MicrosecondHistogram::NUM_BUCKETS)
        {
            EXPECT_LT(sample, bounds.second);
        }

        if (i > 0)
        {
            EXPECT_GT(bucket, prevBucket);
        }

        prevBucket = bucket;
        hist.Record(sample);
    }

    EXPECT_EQ(MicrosecondHistogram::BucketIndex(0), 0u);
    EXPECT_EQ(MicrosecondHistogram::BucketIndex(2000000), MicrosecondHistogram::NUM_BUCKETS - 1);
    EXPECT_EQ(hist.Count(), samples.size());
    EXPECT_EQ(hist.MinUs(), 0u);
    EXPECT_EQ(hist.MaxUs(), 2000000u);
    EXPECT_EQ(hist.BucketCount(0), 1u);
    EXPECT_EQ(hist.BucketCount(MicrosecondHistogram::NUM_BUCKETS - 1), 1u);
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, PercentileAccuracyUniformAndConstant)
{
    MicrosecondHistogram uniform;
    for (uint64 v = 1; v <= 10000; ++v)
        uniform.Record(v);

    EXPECT_EQ(uniform.Count(), 10000u);
    EXPECT_EQ(uniform.MinUs(), 1u);
    EXPECT_EQ(uniform.MaxUs(), 10000u);
    EXPECT_NEAR(uniform.MeanUs(), 5000.5, 1e-6);

    uint64 const p50 = uniform.PercentileUs(50.0);
    uint64 const p90 = uniform.PercentileUs(90.0);
    uint64 const p95 = uniform.PercentileUs(95.0);
    uint64 const p99 = uniform.PercentileUs(99.0);
    uint64 const p999 = uniform.PercentileUs(99.9);
    uint64 const p100 = uniform.PercentileUs(100.0);

    EXPECT_LT(RelativeError(p50, 5000), 0.0625);
    EXPECT_LT(RelativeError(p90, 9000), 0.0625);
    EXPECT_LT(RelativeError(p95, 9500), 0.0625);
    EXPECT_LT(RelativeError(p99, 9900), 0.0625);
    EXPECT_LT(RelativeError(p999, 9990), 0.0625);
    EXPECT_EQ(p100, 10000u);

    EXPECT_LE(uniform.MinUs(), p50);
    EXPECT_LE(p50, p90);
    EXPECT_LE(p90, p95);
    EXPECT_LE(p95, p99);
    EXPECT_LE(p99, p999);
    EXPECT_LE(p999, uniform.MaxUs());

    // Constant value distribution should be exact via min/max clamping.
    MicrosecondHistogram constant;
    for (uint32 i = 0; i < 100; ++i)
        constant.Record(50000);

    EXPECT_EQ(constant.PercentileUs(50.0), 50000u);
    EXPECT_EQ(constant.PercentileUs(95.0), 50000u);
    EXPECT_EQ(constant.PercentileUs(99.0), 50000u);
    EXPECT_EQ(constant.MaxUs(), 50000u);
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, MergeAndReset)
{
    MicrosecondHistogram left;
    left.Record(50);
    left.Record(100);
    left.Record(1000);

    MicrosecondHistogram right;
    right.Record(10);
    right.Record(50000);
    right.Record(2000000);

    MicrosecondHistogram empty;
    left.Merge(empty);
    EXPECT_EQ(left.Count(), 3u);
    EXPECT_EQ(left.MinUs(), 50u);
    EXPECT_EQ(left.MaxUs(), 1000u);

    empty.Merge(right);
    EXPECT_EQ(empty.Count(), 3u);
    EXPECT_EQ(empty.MinUs(), 10u);
    EXPECT_EQ(empty.MaxUs(), 2000000u);

    left.Merge(right);
    EXPECT_EQ(left.Count(), 6u);
    EXPECT_EQ(left.SumUs(), 50u + 100u + 1000u + 10u + 50000u + 2000000u);
    EXPECT_EQ(left.MinUs(), 10u);
    EXPECT_EQ(left.MaxUs(), 2000000u);
    EXPECT_EQ(left.BucketCount(MicrosecondHistogram::BucketIndex(50)), 1u);
    EXPECT_EQ(left.BucketCount(MicrosecondHistogram::BucketIndex(2000000)), 1u);

    left.Reset();
    EXPECT_EQ(left.Count(), 0u);
    EXPECT_EQ(left.SumUs(), 0u);
    EXPECT_EQ(left.MinUs(), 0u);
    EXPECT_EQ(left.MaxUs(), 0u);
    EXPECT_EQ(left.PercentileUs(99.0), 0u);
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, TickStageProfileMergeResetAndFormatJson)
{
    TickStageProfile profileA;
    EXPECT_TRUE(profileA.Empty());
    EXPECT_EQ(profileA.FormatJson(), "{\"stages\":{}}");
    EXPECT_TRUE(HasBalancedJsonBracesAndQuotes(profileA.FormatJson()));

    profileA.Record(TickStage::WorldTotal, 1200);
    profileA.Record(TickStage::MapPathfindingSync, 450);

    TickStageProfile profileB;
    profileB.Record(TickStage::WorldTotal, 2400);
    profileB.Record(TickStage::PathAsyncSolve, 800);
    profileB.Record(TickStage::PathAsyncQueueWait, 120);

    profileA.MergeFrom(profileB);
    EXPECT_FALSE(profileA.Empty());
    EXPECT_EQ(profileA.Stage(TickStage::WorldTotal).Count(), 2u);
    EXPECT_EQ(profileA.Stage(TickStage::WorldTotal).MaxUs(), 2400u);
    EXPECT_EQ(profileA.Stage(TickStage::MapPathfindingSync).Count(), 1u);
    EXPECT_EQ(profileA.Stage(TickStage::PathAsyncSolve).Count(), 1u);
    EXPECT_EQ(profileA.Stage(TickStage::PathAsyncQueueWait).Count(), 1u);

    std::string const json = profileA.FormatJson();
    EXPECT_TRUE(HasBalancedJsonBracesAndQuotes(json));
    EXPECT_NE(json.find("\"WorldTotal\":{"), std::string::npos);
    EXPECT_NE(json.find("\"MapPathfindingSync\":{"), std::string::npos);
    EXPECT_NE(json.find("\"PathAsyncSolve\":{"), std::string::npos);
    EXPECT_NE(json.find("\"PathAsyncQueueWait\":{"), std::string::npos);
    EXPECT_NE(json.find("\"p50_us\":"), std::string::npos);
    EXPECT_NE(json.find("\"p95_us\":"), std::string::npos);
    EXPECT_NE(json.find("\"p99_us\":"), std::string::npos);
    EXPECT_NE(json.find("\"p999_us\":"), std::string::npos);
    EXPECT_NE(json.find("\"max_us\":2400"), std::string::npos);
    EXPECT_EQ(json.find("\"WorldScripts\":"), std::string::npos);

    std::string const fullJson = profileA.FormatJson(true);
    EXPECT_TRUE(HasBalancedJsonBracesAndQuotes(fullJson));
    EXPECT_NE(fullJson.find("\"WorldScripts\":"), std::string::npos);

    std::string const text = profileA.FormatText();
    EXPECT_NE(text.find("WorldTotal"), std::string::npos);
    EXPECT_NE(text.find("PathAsyncSolve"), std::string::npos);

    profileA.Reset();
    EXPECT_TRUE(profileA.Empty());
    EXPECT_EQ(profileA.FormatJson(), "{\"stages\":{}}");
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, ScopedStageTimerRecordsElapsedTime)
{
    MicrosecondHistogram hist;
    {
        ScopedStageTimer disabledTimer(hist, false);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }

    EXPECT_EQ(hist.Count(), 0u);

    {
        ScopedStageTimer timer(hist);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        timer.Stop();
        timer.Stop(); // Idempotent second Stop should not double-record.
    }

    EXPECT_EQ(hist.Count(), 1u);
    EXPECT_GE(hist.SumUs(), 500u);

    TickStageProfile profile;
    {
        ScopedStageTimer stageTimer(profile, TickStage::MapTotal);
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }

    EXPECT_EQ(profile.Stage(TickStage::MapTotal).Count(), 1u);
    EXPECT_GE(profile.Stage(TickStage::MapTotal).MaxUs(), 200u);
}

// cppcheck-suppress syntaxError
TEST(StageHistogramTest, NanAndHugeUint64PercentilesAndSumSaturation)
{
    MicrosecondHistogram hist;
    uint64 const maxU64 = std::numeric_limits<uint64>::max();
    uint64 const hugeLow = maxU64 - 1000000u;

    hist.Record(100);
    hist.Record(hugeLow);
    hist.Record(maxU64);

    // Sum saturates cleanly at UINT64_MAX without unsigned wraparound.
    EXPECT_EQ(hist.SumUs(), maxU64);

    MicrosecondHistogram other;
    other.Record(500);
    other.Merge(hist);
    EXPECT_EQ(other.SumUs(), maxU64);

    // NaN and negative percentiles return MinUs; >= 100 and +inf return MaxUs.
    double const nanVal = std::numeric_limits<double>::quiet_NaN();
    double const infVal = std::numeric_limits<double>::infinity();
    EXPECT_EQ(hist.PercentileUs(nanVal), 100u);
    EXPECT_EQ(hist.PercentileUs(-infVal), 100u);
    EXPECT_EQ(hist.PercentileUs(-10.0), 100u);
    EXPECT_EQ(hist.PercentileUs(infVal), maxU64);
    EXPECT_EQ(hist.PercentileUs(100.0), maxU64);

    // Overflow bucket with huge uint64 span computes safely in [MAX_TRACKED_US, maxU64].
    uint64 const p50 = hist.PercentileUs(50.0);
    uint64 const p99 = hist.PercentileUs(99.0);
    EXPECT_GE(p50, MicrosecondHistogram::MAX_TRACKED_US);
    EXPECT_LE(p50, maxU64);
    EXPECT_GE(p99, p50);
    EXPECT_LE(p99, maxU64);
}
