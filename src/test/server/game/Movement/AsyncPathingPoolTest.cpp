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

#include "AsyncPathingPool.h"
#include "DetourExtended.h"
#include "DetourNavMeshBuilder.h"
#include "MMapMgr.h"
#include "MapDefines.h"
#include "PathGenerator.h"
#include "gtest/gtest.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <shared_mutex>
#include <thread>
#include <unordered_set>
#include <vector>

namespace
{
    std::shared_ptr<dtNavMesh> CreateUninitializedNavMesh()
    {
        dtNavMesh* mesh = dtAllocNavMesh();
        return std::shared_ptr<dtNavMesh>(mesh, MMAP::NavMeshDeleter());
    }

    std::shared_ptr<dtNavMesh> CreateEmptyInitializedNavMesh()
    {
        dtNavMesh* mesh = dtAllocNavMesh();
        if (!mesh)
            return nullptr;

        dtNavMeshParams params;
        std::memset(&params, 0, sizeof(params));
        params.orig[0] = 0.0f;
        params.orig[1] = 0.0f;
        params.orig[2] = 0.0f;
        params.tileWidth = 100.0f;
        params.tileHeight = 100.0f;
        params.maxTiles = 4;
        params.maxPolys = 64;

        if (dtStatusFailed(mesh->init(&params)))
        {
            dtFreeNavMesh(mesh);
            return nullptr;
        }

        return std::shared_ptr<dtNavMesh>(mesh, MMAP::NavMeshDeleter());
    }

    // Builds a single flat 100x100 navigable ground quad covering Detour X,Z in [0, 100], Y = 0
    // (WoW X in [0, 100], Y in [0, 100], Z = 0).
    std::shared_ptr<dtNavMesh> CreateSingleQuadNavMesh()
    {
        std::shared_ptr<dtNavMesh> mesh = CreateEmptyInitializedNavMesh();
        if (!mesh)
            return nullptr;

        unsigned short const verts[4 * 3] =
        {
            0,   0, 0,
            0,   0, 100,
            100, 0, 100,
            100, 0, 0
        };
        unsigned short const polys[4 * 2] =
        {
            0, 1, 2, 3,
            0xffff, 0xffff, 0xffff, 0xffff
        };
        unsigned short const polyFlags[1] = { NAV_GROUND };
        unsigned char const polyAreas[1] = { 1 };

        dtNavMeshCreateParams params;
        std::memset(&params, 0, sizeof(params));
        params.verts = verts;
        params.vertCount = 4;
        params.polys = polys;
        params.polyFlags = polyFlags;
        params.polyAreas = polyAreas;
        params.polyCount = 1;
        params.nvp = 4;
        params.tileX = 0;
        params.tileY = 0;
        params.tileLayer = 0;
        params.bmin[0] = 0.0f;
        params.bmin[1] = -1.0f;
        params.bmin[2] = 0.0f;
        params.bmax[0] = 100.0f;
        params.bmax[1] = 1.0f;
        params.bmax[2] = 100.0f;
        params.walkableHeight = 2.0f;
        params.walkableRadius = 0.6f;
        params.walkableClimb = 0.9f;
        params.cs = 1.0f;
        params.ch = 1.0f;
        params.buildBvTree = true;

        unsigned char* navData = nullptr;
        int navDataSize = 0;
        if (!dtCreateNavMeshData(&params, &navData, &navDataSize))
            return nullptr;

        dtTileRef tileRef = 0;
        if (dtStatusFailed(mesh->addTile(navData, navDataSize, DT_TILE_FREE_DATA, 0, &tileRef)))
        {
            dtFree(navData);
            return nullptr;
        }

        return mesh;
    }

    template<typename Pred>
    bool WaitUntil(Pred&& predicate, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000))
    {
        auto const deadline = std::chrono::steady_clock::now() + timeout;
        while (!predicate())
        {
            if (std::chrono::steady_clock::now() >= deadline)
                return false;

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return true;
    }

    AsyncPathRequest MakeRequest(std::shared_ptr<dtNavMesh> navMesh,
                                 std::shared_ptr<AsyncPathResultQueue> resultQueue,
                                 uint32 requesterLow,
                                 G3D::Vector3 const& start = G3D::Vector3(10.0f, 10.0f, 0.0f),
                                 G3D::Vector3 const& dest = G3D::Vector3(80.0f, 80.0f, 0.0f))
    {
        AsyncPathRequest req;
        req.MapId = 0;
        req.InstanceId = 0;
        req.RequesterGuid = ObjectGuid(HighGuid::Unit, 1000u, ObjectGuid::LowType(requesterLow));
        req.NavMesh = std::move(navMesh);
        req.Start = start;
        req.Dest = dest;
        req.IncludeFlags = NAV_GROUND;
        req.ExcludeFlags = 0;
        req.PointPathLimit = MAX_POINT_PATH_LENGTH;
        req.ForceDest = false;
        req.UseStraightPath = false;
        req.UseRaycast = false;
        req.ResultQueue = std::move(resultQueue);
        return req;
    }
}

// cppcheck-suppress syntaxError
TEST(AsyncPathingPoolTest, StartStopLifecycle)
{
    AsyncPathingPool pool;
    EXPECT_FALSE(pool.IsRunning());
    EXPECT_EQ(pool.GetWorkerCount(), 0u);

    auto queue = std::make_shared<AsyncPathResultQueue>();
    EXPECT_FALSE(pool.Enqueue(MakeRequest(nullptr, queue, 1)));

    // Starting with 0 threads leaves pool stopped.
    pool.Start(0, 64);
    EXPECT_FALSE(pool.IsRunning());
    EXPECT_EQ(pool.GetWorkerCount(), 0u);

    pool.Start(2, 128);
    EXPECT_TRUE(pool.IsRunning());
    EXPECT_EQ(pool.GetWorkerCount(), 2u);
    EXPECT_EQ(pool.GetMaxPendingRequests(), 128u);

    // Second Start while running is a no-op.
    pool.Start(4, 256);
    EXPECT_TRUE(pool.IsRunning());
    EXPECT_EQ(pool.GetWorkerCount(), 2u);

    pool.Stop();
    EXPECT_FALSE(pool.IsRunning());
    EXPECT_EQ(pool.GetWorkerCount(), 0u);
    EXPECT_FALSE(pool.Enqueue(MakeRequest(nullptr, queue, 2)));

    // Second Stop is a safe no-op, and restart works.
    pool.Stop();
    pool.Start(1, 32);
    EXPECT_TRUE(pool.IsRunning());
    EXPECT_EQ(pool.GetWorkerCount(), 1u);
    pool.Stop();
}

// cppcheck-suppress syntaxError
TEST(AsyncPathingPoolTest, ConcurrentEnqueueAndMpscDrain)
{
    AsyncPathingPool pool;
    pool.Start(2, 1024);

    std::shared_ptr<dtNavMesh> navMesh = CreateSingleQuadNavMesh();
    ASSERT_NE(navMesh, nullptr);

    auto resultQueue = std::make_shared<AsyncPathResultQueue>();

    constexpr uint32 PRODUCER_COUNT = 4;
    constexpr uint32 REQUESTS_PER_PRODUCER = 64;
    constexpr uint32 TOTAL_REQUESTS = PRODUCER_COUNT * REQUESTS_PER_PRODUCER;

    std::vector<std::thread> producers;
    producers.reserve(PRODUCER_COUNT);
    std::atomic<uint32> enqueueFailures{ 0 };

    for (uint32 p = 0; p < PRODUCER_COUNT; ++p)
    {
        producers.emplace_back([&, p]()
        {
            for (uint32 i = 0; i < REQUESTS_PER_PRODUCER; ++i)
            {
                uint32 const low = p * REQUESTS_PER_PRODUCER + i + 1;
                AsyncPathRequest req = MakeRequest(navMesh, resultQueue, low);
                if (!pool.Enqueue(std::move(req)))
                    enqueueFailures.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (std::thread& producer : producers)
        producer.join();

    EXPECT_EQ(enqueueFailures.load(), 0u);
    ASSERT_TRUE(WaitUntil([&]() { return pool.GetCompletedCount() >= TOTAL_REQUESTS; }));

    std::unordered_set<uint64> seenIds;
    uint32 drained = 0;
    drained += resultQueue->Drain([&](AsyncPathResult const& result)
    {
        EXPECT_NE(result.RequestId, 0u);
        EXPECT_TRUE(seenIds.insert(result.RequestId).second);
        EXPECT_EQ(result.Type, PATHFIND_NORMAL);
        EXPECT_GE(result.PathPoints.size(), 2u);
    });

    EXPECT_EQ(drained, TOTAL_REQUESTS);
    EXPECT_EQ(seenIds.size(), TOTAL_REQUESTS);
    EXPECT_EQ(resultQueue->GetApproximateSize(), 0u);
    EXPECT_EQ(pool.GetEnqueuedCount(), TOTAL_REQUESTS);
    EXPECT_EQ(pool.GetCompletedCount(), TOTAL_REQUESTS);
    EXPECT_EQ(pool.GetDroppedQueueFullCount(), 0u);

    pool.Stop();
}

// cppcheck-suppress syntaxError
TEST(AsyncPathingPoolTest, BoundedQueueOverflowRejectsCleanly)
{
    AsyncPathingPool pool;
    constexpr uint32 MAX_PENDING = 4;
    pool.Start(1, MAX_PENDING);

    std::shared_ptr<dtNavMesh> navMesh = CreateEmptyInitializedNavMesh();
    ASSERT_NE(navMesh, nullptr);

    auto navLock = std::make_shared<std::shared_mutex>();
    auto resultQueue = std::make_shared<AsyncPathResultQueue>();

    // Hold exclusive write lock so the single worker deterministically blocks on request 0.
    std::unique_lock<std::shared_mutex> writerLock(*navLock);

    AsyncPathRequest blocker = MakeRequest(navMesh, resultQueue, 1);
    blocker.NavMeshLock = navLock;
    ASSERT_TRUE(pool.Enqueue(std::move(blocker)));

    ASSERT_TRUE(WaitUntil([&]() { return pool.GetActiveWorkers() == 1u && pool.GetPendingCount() == 0u; }));

    // Fill the pending queue to capacity.
    for (uint32 i = 0; i < MAX_PENDING; ++i)
    {
        AsyncPathRequest req = MakeRequest(navMesh, resultQueue, i + 2);
        req.NavMeshLock = navLock;
        EXPECT_TRUE(pool.Enqueue(std::move(req)));
    }

    EXPECT_EQ(pool.GetPendingCount(), MAX_PENDING);

    // Additional enqueues must be rejected cleanly without blocking or throwing.
    EXPECT_FALSE(pool.Enqueue(MakeRequest(navMesh, resultQueue, 100)));
    EXPECT_FALSE(pool.Enqueue(MakeRequest(navMesh, resultQueue, 101)));
    EXPECT_EQ(pool.GetDroppedQueueFullCount(), 2u);

    writerLock.unlock();

    ASSERT_TRUE(WaitUntil([&]() { return pool.GetCompletedCount() == MAX_PENDING + 1; }));

    uint32 drained = resultQueue->Drain([](AsyncPathResult const& result)
    {
        EXPECT_EQ(result.Type, PATHFIND_NOPATH);
    });

    EXPECT_EQ(drained, MAX_PENDING + 1);
    EXPECT_EQ(pool.GetEnqueuedCount(), MAX_PENDING + 1);
    EXPECT_EQ(pool.GetDroppedQueueFullCount(), 2u);

    pool.Stop();
}

// cppcheck-suppress syntaxError
TEST(AsyncPathingPoolTest, StaleMapQueueDestructionIsSafe)
{
    AsyncPathingPool pool;
    pool.Start(1, 64);

    std::shared_ptr<dtNavMesh> navMesh = CreateEmptyInitializedNavMesh();
    ASSERT_NE(navMesh, nullptr);

    auto navLock = std::make_shared<std::shared_mutex>();
    std::weak_ptr<AsyncPathResultQueue> weakQueueUnclosed;
    std::weak_ptr<AsyncPathResultQueue> weakQueueClosed;

    {
        std::unique_lock<std::shared_mutex> writerLock(*navLock);

        auto unclosedQueue = std::make_shared<AsyncPathResultQueue>();
        weakQueueUnclosed = unclosedQueue;

        auto closedQueue = std::make_shared<AsyncPathResultQueue>();
        weakQueueClosed = closedQueue;

        // First request blocks the worker; remaining requests sit in the pending queue.
        for (uint32 i = 0; i < 6; ++i)
        {
            AsyncPathRequest req = MakeRequest(navMesh, unclosedQueue, i + 1);
            req.NavMeshLock = navLock;
            ASSERT_TRUE(pool.Enqueue(std::move(req)));
        }

        for (uint32 i = 0; i < 4; ++i)
        {
            AsyncPathRequest req = MakeRequest(navMesh, closedQueue, i + 20);
            req.NavMeshLock = navLock;
            ASSERT_TRUE(pool.Enqueue(std::move(req)));
        }

        ASSERT_TRUE(WaitUntil([&]() { return pool.GetActiveWorkers() == 1u; }));

        // Simulate Map unload while requests are still queued/in-flight:
        // one map drops its shared_ptr without closing, the other closes and drops.
        closedQueue->Close();
        EXPECT_FALSE(pool.Enqueue(MakeRequest(navMesh, closedQueue, 99)));

        unclosedQueue.reset();
        closedQueue.reset();

        // Worker/pending queue still hold references so neither queue is prematurely freed.
        EXPECT_FALSE(weakQueueUnclosed.expired());
    }

    // Once writerLock releases, workers finish and drop the final references cleanly.
    ASSERT_TRUE(WaitUntil([&]()
    {
        return weakQueueUnclosed.expired() && weakQueueClosed.expired() && pool.GetPendingCount() == 0u;
    }));

    EXPECT_TRUE(weakQueueUnclosed.expired());
    EXPECT_TRUE(weakQueueClosed.expired());

    pool.Stop();
}

// cppcheck-suppress syntaxError
TEST(AsyncPathingPoolTest, NullAndEmptyNavMeshReturnNoPathGracefully)
{
    AsyncPathingPool pool;
    pool.Start(2, 64);

    auto resultQueue = std::make_shared<AsyncPathResultQueue>();
    std::shared_ptr<dtNavMesh> uninitMesh = CreateUninitializedNavMesh();
    std::shared_ptr<dtNavMesh> emptyMesh = CreateEmptyInitializedNavMesh();
    ASSERT_NE(uninitMesh, nullptr);
    ASSERT_NE(emptyMesh, nullptr);

    ASSERT_TRUE(pool.Enqueue(MakeRequest(nullptr, resultQueue, 1)));
    ASSERT_TRUE(pool.Enqueue(MakeRequest(uninitMesh, resultQueue, 2)));
    ASSERT_TRUE(pool.Enqueue(MakeRequest(emptyMesh, resultQueue, 3)));

    ASSERT_TRUE(WaitUntil([&]() { return pool.GetCompletedCount() == 3u; }));

    uint32 drained = resultQueue->Drain([](AsyncPathResult const& result)
    {
        EXPECT_EQ(result.Type, PATHFIND_NOPATH);
        EXPECT_TRUE(result.MissingTile);
        EXPECT_TRUE(result.PathPoints.empty());
    });

    EXPECT_EQ(drained, 3u);
    pool.Stop();

    // Also verify pure PathGenerator::SolveNavMeshPath directly with null/empty inputs.
    dtQueryFilterExt filter;
    filter.setIncludeFlags(NAV_GROUND);
    PathGenerator::NavMeshSolveResult solveResult;

    EXPECT_FALSE(PathGenerator::SolveNavMeshPath(
        nullptr, nullptr, G3D::Vector3(10.0f, 10.0f, 0.0f), G3D::Vector3(20.0f, 20.0f, 0.0f),
        filter, MAX_POINT_PATH_LENGTH, false, false, solveResult));
    EXPECT_EQ(solveResult.Type, PATHFIND_NOPATH);
    EXPECT_TRUE(solveResult.MissingTile);

    MMAP::ManagedNavMeshQuery emptyQuery = MMAP::MMapMgr::CreateNavMeshQuery(emptyMesh.get());
    ASSERT_NE(emptyQuery, nullptr);
    EXPECT_FALSE(PathGenerator::SolveNavMeshPath(
        emptyMesh.get(), emptyQuery.get(), G3D::Vector3(10.0f, 10.0f, 0.0f), G3D::Vector3(20.0f, 20.0f, 0.0f),
        filter, MAX_POINT_PATH_LENGTH, false, false, solveResult));
    EXPECT_EQ(solveResult.Type, PATHFIND_NOPATH);
    EXPECT_TRUE(solveResult.MissingTile);
}

// cppcheck-suppress syntaxError
TEST(AsyncPathingPoolTest, PureDetourSolverBuildsSmoothStraightAndRaycastPaths)
{
    std::shared_ptr<dtNavMesh> navMesh = CreateSingleQuadNavMesh();
    ASSERT_NE(navMesh, nullptr);

    MMAP::ManagedNavMeshQuery query = MMAP::MMapMgr::CreateNavMeshQuery(navMesh.get());
    ASSERT_NE(query, nullptr);

    dtQueryFilterExt filter;
    filter.setIncludeFlags(NAV_GROUND);

    G3D::Vector3 const start(10.0f, 10.0f, 0.0f);
    G3D::Vector3 const dest(80.0f, 80.0f, 0.0f);

    // Smooth path
    PathGenerator::NavMeshSolveResult smoothResult;
    EXPECT_TRUE(PathGenerator::SolveNavMeshPath(
        navMesh.get(), query.get(), start, dest, filter, MAX_POINT_PATH_LENGTH, false, false, smoothResult));
    EXPECT_EQ(smoothResult.Type, PATHFIND_NORMAL);
    EXPECT_GE(smoothResult.Points.size(), 2u);
    EXPECT_NEAR(smoothResult.ActualEndPosition.x, dest.x, 1.0f);
    EXPECT_NEAR(smoothResult.ActualEndPosition.y, dest.y, 1.0f);

    // Straight path
    PathGenerator::NavMeshSolveResult straightResult;
    EXPECT_TRUE(PathGenerator::SolveNavMeshPath(
        navMesh.get(), query.get(), start, dest, filter, MAX_POINT_PATH_LENGTH, true, false, straightResult));
    EXPECT_EQ(straightResult.Type, PATHFIND_NORMAL);
    EXPECT_EQ(straightResult.Points.size(), 2u);

    // Raycast path
    PathGenerator::NavMeshSolveResult raycastResult;
    EXPECT_TRUE(PathGenerator::SolveNavMeshPath(
        navMesh.get(), query.get(), start, dest, filter, MAX_POINT_PATH_LENGTH, false, true, raycastResult));
    EXPECT_EQ(raycastResult.Type, PATHFIND_NORMAL);
    EXPECT_EQ(raycastResult.Points.size(), 2u);

    // Query attached to a different navMesh is rejected safely.
    std::shared_ptr<dtNavMesh> otherMesh = CreateEmptyInitializedNavMesh();
    ASSERT_NE(otherMesh, nullptr);
    PathGenerator::NavMeshSolveResult mismatchedResult;
    EXPECT_FALSE(PathGenerator::SolveNavMeshPath(
        otherMesh.get(), query.get(), start, dest, filter, MAX_POINT_PATH_LENGTH, false, false, mismatchedResult));
    EXPECT_EQ(mismatchedResult.Type, PATHFIND_NOPATH);
    EXPECT_FALSE(mismatchedResult.MissingTile);
}
