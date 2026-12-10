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

#include "ObjectGuid.h"
#include "OpenAddressedGuidMap.h"
#include "gtest/gtest.h"
#include <set>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace
{
    ObjectGuid MakePlayerGuid(uint32 low)
    {
        return ObjectGuid::Create<HighGuid::Player>(low);
    }

    ObjectGuid MakeUnitGuid(uint32 entry, uint32 low)
    {
        return ObjectGuid::Create<HighGuid::Unit>(entry, low);
    }

    ObjectGuid MakeGameObjectGuid(uint32 entry, uint32 low)
    {
        return ObjectGuid::Create<HighGuid::GameObject>(entry, low);
    }
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, EmptyZeroAllocation)
{
    static_assert(std::is_const_v<decltype(std::declval<OpenAddressedGuidMap<int>::iterator>()->first)>);

    OpenAddressedGuidMap<int> map;
    EXPECT_TRUE(map.empty());
    EXPECT_EQ(map.size(), 0u);
    EXPECT_EQ(map.capacity(), 0u);
    EXPECT_EQ(map.begin(), map.end());
    EXPECT_EQ(map.cbegin(), map.cend());
    EXPECT_EQ(map.find(MakePlayerGuid(1)), map.end());
    EXPECT_FALSE(map.contains(MakePlayerGuid(1)));
    EXPECT_EQ(map.count(MakePlayerGuid(1)), 0u);
    EXPECT_EQ(map.erase(MakePlayerGuid(1)), 0u);
    EXPECT_THROW(static_cast<void>(map.at(MakePlayerGuid(1))), std::out_of_range);

    map.reserve(0);
    EXPECT_EQ(map.capacity(), 0u);
    map.clear();
    EXPECT_EQ(map.capacity(), 0u);
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, InsertFindOverwriteAndEmptyGuid)
{
    OpenAddressedGuidMap<uint32> map;
    ObjectGuid const g1 = MakePlayerGuid(10);
    ObjectGuid const g2 = MakeUnitGuid(1234, 20);
    ObjectGuid const g3 = MakeGameObjectGuid(5678, 30);

    auto const res1 = map.insert(std::make_pair(g1, 100u));
    EXPECT_TRUE(res1.second);
    EXPECT_EQ(res1.first->first, g1);
    EXPECT_EQ(res1.first->second, 100u);

    // Duplicate insert must not overwrite existing value
    auto const resDup = map.insert(std::make_pair(g1, 999u));
    EXPECT_FALSE(resDup.second);
    EXPECT_EQ(resDup.first->second, 100u);

    auto const res2 = map.emplace(g2, 200u);
    EXPECT_TRUE(res2.second);
    EXPECT_EQ(map.find(g2)->second, 200u);

    // operator[] default-inserts and allows overwrite
    EXPECT_EQ(map[g3], 0u);
    map[g3] = 300u;
    EXPECT_EQ(map.find(g3)->second, 300u);

    // Empty ObjectGuid (raw 0) must not collide with empty-slot sentinel
    auto const resEmpty = map.emplace(ObjectGuid::Empty, 42u);
    EXPECT_TRUE(resEmpty.second);
    EXPECT_TRUE(map.contains(ObjectGuid::Empty));
    EXPECT_EQ(map.find(ObjectGuid::Empty)->second, 42u);
    EXPECT_EQ(map.size(), 4u);

    EXPECT_EQ(map.erase(ObjectGuid::Empty), 1u);
    EXPECT_FALSE(map.contains(ObjectGuid::Empty));
    EXPECT_EQ(map.size(), 3u);
    EXPECT_EQ(map.find(g1)->second, 100u);
    EXPECT_EQ(map.find(g2)->second, 200u);
    EXPECT_EQ(map.find(g3)->second, 300u);
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, AtTryEmplaceInsertOrAssignAndEquality)
{
    OpenAddressedGuidMap<uint32> map;
    ObjectGuid const g1 = MakePlayerGuid(1);
    ObjectGuid const g2 = MakePlayerGuid(2);
    ObjectGuid const g3 = MakePlayerGuid(3);

    auto const [it1, ins1] = map.try_emplace(g1, 11u);
    EXPECT_TRUE(ins1);
    EXPECT_EQ(it1->second, 11u);

    auto const [it1Dup, ins1Dup] = map.try_emplace(g1, 99u);
    EXPECT_FALSE(ins1Dup);
    EXPECT_EQ(it1Dup->second, 11u);

    auto const [it2, ins2] = map.insert_or_assign(g2, 22u);
    EXPECT_TRUE(ins2);
    EXPECT_EQ(it2->second, 22u);

    auto const [it2Assign, ins2Assign] = map.insert_or_assign(g2, 222u);
    EXPECT_FALSE(ins2Assign);
    EXPECT_EQ(it2Assign->second, 222u);

    // Pair overload of emplace
    auto const [it3, ins3] = map.emplace(std::make_pair(g3, 33u));
    EXPECT_TRUE(ins3);
    EXPECT_EQ(it3->second, 33u);

    // at() mutable and const access + out_of_range throw
    EXPECT_EQ(map.at(g1), 11u);
    map.at(g1) = 111u;
    OpenAddressedGuidMap<uint32> const& constRef = map;
    EXPECT_EQ(constRef.at(g1), 111u);
    EXPECT_EQ(constRef.at(g2), 222u);
    EXPECT_THROW(static_cast<void>(constRef.at(MakePlayerGuid(999))), std::out_of_range);

    // Order-independent equality
    OpenAddressedGuidMap<uint32> other;
    other.emplace(g3, 33u);
    other.emplace(g1, 111u);
    other.emplace(g2, 222u);
    EXPECT_EQ(map, other);
    EXPECT_FALSE(map != other);

    other.at(g3) = 34u;
    EXPECT_NE(map, other);
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, EraseRange)
{
    OpenAddressedGuidMap<uint32> map;
    for (uint32 i = 1; i <= 10; ++i)
        map.emplace(MakePlayerGuid(i), i);

    // Empty range is a no-op
    auto const noopIt = map.erase(map.cbegin() + 3, map.cbegin() + 3);
    EXPECT_EQ(noopIt, map.begin() + 3);
    EXPECT_EQ(map.size(), 10u);

    // Erase middle range [2, 6) -> removes exactly those 4 keys
    std::set<uint64> removedKeys;
    for (auto itr = map.cbegin() + 2; itr != map.cbegin() + 6; ++itr)
        removedKeys.insert(itr->first.GetRawValue());

    auto const afterMiddle = map.erase(map.cbegin() + 2, map.cbegin() + 6);
    EXPECT_EQ(afterMiddle, map.begin() + 2);
    EXPECT_EQ(map.size(), 6u);
    for (uint64 const raw : removedKeys)
        EXPECT_FALSE(map.contains(ObjectGuid(raw)));

    // Erase suffix [4, end)
    auto const afterSuffix = map.erase(map.cbegin() + 4, map.cend());
    EXPECT_EQ(afterSuffix, map.end());
    EXPECT_EQ(map.size(), 4u);

    // Erase entire remaining range
    auto const afterAll = map.erase(map.cbegin(), map.cend());
    EXPECT_EQ(afterAll, map.end());
    EXPECT_TRUE(map.empty());
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, EraseByKeyBackwardShiftCycles)
{
    OpenAddressedGuidMap<uint32> map;
    std::unordered_map<uint64, uint32> reference;

    // Repeated insert/erase cycles exercise backward-shift deletion without tombstones
    for (uint32 round = 0; round < 10; ++round)
    {
        uint32 const base = round * 100;
        for (uint32 i = 1; i <= 150; ++i)
        {
            ObjectGuid const guid = MakePlayerGuid(base + i);
            map.emplace(guid, base + i);
            reference[guid.GetRawValue()] = base + i;
        }

        for (uint32 i = 1; i <= 150; i += 2)
        {
            ObjectGuid const guid = MakePlayerGuid(base + i);
            EXPECT_EQ(map.erase(guid), 1u);
            EXPECT_EQ(map.erase(guid), 0u);
            reference.erase(guid.GetRawValue());
        }

        ASSERT_EQ(map.size(), reference.size());
        for (auto const& kv : reference)
        {
            auto const itr = map.find(ObjectGuid(kv.first));
            ASSERT_NE(itr, map.end());
            EXPECT_EQ(itr->second, kv.second);
        }
    }
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, EraseDuringIterationAll)
{
    OpenAddressedGuidMap<uint32> map;
    std::set<uint64> expected;

    for (uint32 i = 1; i <= 64; ++i)
    {
        ObjectGuid const guid = MakePlayerGuid(i);
        map.emplace(guid, i);
        expected.insert(guid.GetRawValue());
    }

    std::set<uint64> visited;
    for (auto itr = map.begin(); itr != map.end();)
    {
        auto const [insertedItr, wasNew] = visited.insert(itr->first.GetRawValue());
        (void)insertedItr;
        EXPECT_TRUE(wasNew);
        itr = map.erase(itr);
    }

    EXPECT_TRUE(map.empty());
    EXPECT_EQ(map.size(), 0u);
    EXPECT_EQ(visited, expected);
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, EraseDuringIterationAlternatingAndEdges)
{
    // Single-element map
    {
        OpenAddressedGuidMap<uint32> single;
        single.emplace(MakePlayerGuid(1), 1u);
        auto itr = single.begin();
        itr = single.erase(itr);
        EXPECT_EQ(itr, single.end());
        EXPECT_TRUE(single.empty());
    }

    // Erase alternating (even values) while visiting every element exactly once
    {
        OpenAddressedGuidMap<uint32> map;
        std::set<uint32> expectedVisited;
        std::set<uint32> expectedKept;

        for (uint32 i = 1; i <= 128; ++i)
        {
            map.emplace(MakeUnitGuid(500, i), i);
            expectedVisited.insert(i);
            if ((i % 2) != 0)
                expectedKept.insert(i);
        }

        std::set<uint32> visited;
        for (auto itr = map.begin(); itr != map.end();)
        {
            auto const [pos, wasNew] = visited.insert(itr->second);
            (void)pos;
            EXPECT_TRUE(wasNew);

            if ((itr->second % 2) == 0)
                itr = map.erase(itr);
            else
                ++itr;
        }

        EXPECT_EQ(visited, expectedVisited);
        EXPECT_EQ(map.size(), expectedKept.size());
        for (uint32 const v : expectedKept)
        {
            auto const itr = map.find(MakeUnitGuid(500, v));
            ASSERT_NE(itr, map.end());
            EXPECT_EQ(itr->second, v);
        }
    }

    // Erase only first element and only last element
    {
        OpenAddressedGuidMap<uint32> map;
        for (uint32 i = 1; i <= 8; ++i)
            map.emplace(MakePlayerGuid(i), i);

        ObjectGuid const firstKey = map.begin()->first;
        auto const afterFirst = map.erase(map.begin());
        EXPECT_EQ(afterFirst, map.begin());
        EXPECT_FALSE(map.contains(firstKey));
        EXPECT_EQ(map.size(), 7u);

        auto lastItr = map.end() - 1;
        ObjectGuid const lastKey = lastItr->first;
        auto const afterLast = map.erase(lastItr);
        EXPECT_EQ(afterLast, map.end());
        EXPECT_FALSE(map.contains(lastKey));
        EXPECT_EQ(map.size(), 6u);
    }
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, EraseConstIteratorAndEndGuard)
{
    OpenAddressedGuidMap<uint32> map;
    map.emplace(MakePlayerGuid(1), 10u);
    map.emplace(MakePlayerGuid(2), 20u);

    auto const endRes = map.erase(map.end());
    EXPECT_EQ(endRes, map.end());
    EXPECT_EQ(map.size(), 2u);

    auto const next = map.erase(map.cbegin());
    EXPECT_EQ(map.size(), 1u);
    EXPECT_EQ(next, map.begin());
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, CopyMoveSwapAndClear)
{
    OpenAddressedGuidMap<uint32> original;
    for (uint32 i = 1; i <= 25; ++i)
        original.emplace(MakePlayerGuid(i), i * 10u);

    OpenAddressedGuidMap<uint32> copied(original);
    ASSERT_EQ(copied.size(), 25u);
    for (uint32 i = 1; i <= 25; ++i)
    {
        auto const itr = copied.find(MakePlayerGuid(i));
        ASSERT_NE(itr, copied.end());
        EXPECT_EQ(itr->second, i * 10u);
    }

    OpenAddressedGuidMap<uint32> assigned;
    assigned = copied;
    EXPECT_EQ(assigned.size(), 25u);

    OpenAddressedGuidMap<uint32> moved(std::move(copied));
    EXPECT_EQ(moved.size(), 25u);
    EXPECT_TRUE(copied.empty());
    EXPECT_EQ(copied.capacity(), 0u);
    EXPECT_EQ(copied.find(MakePlayerGuid(1)), copied.end());

    OpenAddressedGuidMap<uint32> moveAssigned;
    moveAssigned = std::move(assigned);
    EXPECT_EQ(moveAssigned.size(), 25u);
    EXPECT_TRUE(assigned.empty());
    EXPECT_EQ(assigned.capacity(), 0u);

    std::size_t const capBeforeClear = moved.capacity();
    moved.clear();
    EXPECT_TRUE(moved.empty());
    EXPECT_EQ(moved.size(), 0u);
    EXPECT_EQ(moved.capacity(), capBeforeClear);
    EXPECT_FALSE(moved.contains(MakePlayerGuid(1)));

    moved.emplace(MakePlayerGuid(999), 999u);
    EXPECT_EQ(moved.size(), 1u);
    EXPECT_EQ(moved.find(MakePlayerGuid(999))->second, 999u);
}

// cppcheck-suppress syntaxError
TEST(OpenAddressedGuidMapTest, TenThousandEntryResizeRehashStress)
{
    OpenAddressedGuidMap<uint32> map;
    std::unordered_map<uint64, uint32> reference;
    constexpr uint32 totalCount = 10000;

    for (uint32 i = 1; i <= totalCount; ++i)
    {
        ObjectGuid guid;
        if ((i % 3) == 0)
            guid = MakeGameObjectGuid(2000 + (i % 50), i);
        else if ((i % 3) == 1)
            guid = MakeUnitGuid(1000 + (i % 50), i);
        else
            guid = MakePlayerGuid(i);

        auto const [itr, inserted] = map.emplace(guid, i);
        ASSERT_TRUE(inserted);
        ASSERT_EQ(itr->second, i);
        reference[guid.GetRawValue()] = i;
    }

    ASSERT_EQ(map.size(), totalCount);
    for (auto const& kv : reference)
    {
        auto const itr = map.find(ObjectGuid(kv.first));
        ASSERT_NE(itr, map.end());
        EXPECT_EQ(itr->second, kv.second);
    }

    // Erase 3,750 by key
    for (uint32 i = 1; i <= totalCount; ++i)
    {
        if ((i % 8) < 3)
        {
            ObjectGuid guid;
            if ((i % 3) == 0)
                guid = MakeGameObjectGuid(2000 + (i % 50), i);
            else if ((i % 3) == 1)
                guid = MakeUnitGuid(1000 + (i % 50), i);
            else
                guid = MakePlayerGuid(i);

            EXPECT_EQ(map.erase(guid), 1u);
            reference.erase(guid.GetRawValue());
        }
    }

    // Erase another 3,750 during forward iteration
    std::set<uint64> visited;
    for (auto itr = map.begin(); itr != map.end();)
    {
        EXPECT_TRUE(visited.insert(itr->first.GetRawValue()).second);
        if ((itr->second % 8) >= 3 && (itr->second % 8) < 6)
        {
            reference.erase(itr->first.GetRawValue());
            itr = map.erase(itr);
        }
        else
        {
            ++itr;
        }
    }

    ASSERT_EQ(map.size(), reference.size());
    EXPECT_EQ(map.size(), 2500u);

    // Re-insert 5,000 new keys
    for (uint32 i = totalCount + 1; i <= totalCount + 5000; ++i)
    {
        ObjectGuid const guid = MakePlayerGuid(i);
        EXPECT_TRUE(map.emplace(guid, i).second);
        reference[guid.GetRawValue()] = i;
    }

    ASSERT_EQ(map.size(), reference.size());
    EXPECT_EQ(map.size(), 7500u);

    for (auto const& kv : reference)
    {
        auto const itr = map.find(ObjectGuid(kv.first));
        ASSERT_NE(itr, map.end());
        EXPECT_EQ(itr->second, kv.second);
    }

    // Verify STL range-for traversal visits exact set
    std::size_t rangeCount = 0;
    for (auto const& kvPair : map)
    {
        auto const refItr = reference.find(kvPair.first.GetRawValue());
        ASSERT_NE(refItr, reference.end());
        EXPECT_EQ(refItr->second, kvPair.second);
        ++rangeCount;
    }

    EXPECT_EQ(rangeCount, reference.size());
}
