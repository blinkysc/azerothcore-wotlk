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
#include "MMapMgr.h"
#include "PathGenerator.h"
#include <unordered_map>

namespace
{
    constexpr std::size_t WORKER_QUERY_CACHE_PRUNE_THRESHOLD = 32;

    struct CachedNavMeshQuery
    {
        std::weak_ptr<dtNavMesh> Owner;
        MMAP::ManagedNavMeshQuery Query;
    };

    using WorkerQueryCache = std::unordered_map<dtNavMesh const*, CachedNavMeshQuery>;

    struct ActiveWorkerGuard
    {
        explicit ActiveWorkerGuard(std::atomic<uint32>& counter) : _counter(counter)
        {
            _counter.fetch_add(1, std::memory_order_relaxed);
        }

        ~ActiveWorkerGuard()
        {
            _counter.fetch_sub(1, std::memory_order_relaxed);
        }

        ActiveWorkerGuard(ActiveWorkerGuard const&) = delete;
        ActiveWorkerGuard& operator=(ActiveWorkerGuard const&) = delete;

    private:
        std::atomic<uint32>& _counter;
    };

    bool IsSameControlBlock(std::weak_ptr<dtNavMesh> const& weakOwner, std::shared_ptr<dtNavMesh> const& navMesh)
    {
        return !weakOwner.owner_before(navMesh) && !navMesh.owner_before(weakOwner);
    }

    void PruneExpiredQueries(WorkerQueryCache& cache)
    {
        for (auto it = cache.begin(); it != cache.end(); )
        {
            if (it->second.Owner.expired())
                it = cache.erase(it);
            else
                ++it;
        }
    }

    dtNavMeshQuery const* GetOrCreateQuery(WorkerQueryCache& cache, std::shared_ptr<dtNavMesh> const& navMesh)
    {
        if (!navMesh)
            return nullptr;

        dtNavMesh const* key = navMesh.get();
        auto it = cache.find(key);
        if (it != cache.end() && it->second.Query && !it->second.Owner.expired() &&
            IsSameControlBlock(it->second.Owner, navMesh))
            return it->second.Query.get();

        if (cache.size() >= WORKER_QUERY_CACHE_PRUNE_THRESHOLD)
            PruneExpiredQueries(cache);

        MMAP::ManagedNavMeshQuery query = MMAP::MMapMgr::CreateNavMeshQuery(navMesh.get());
        if (!query)
        {
            cache.erase(key);
            return nullptr;
        }

        dtNavMeshQuery const* rawQuery = query.get();
        CachedNavMeshQuery entry;
        entry.Owner = navMesh;
        entry.Query = std::move(query);
        cache[key] = std::move(entry);
        return rawQuery;
    }

    uint64 ElapsedMicroseconds(std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end)
    {
        auto const diff = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        return diff > 0 ? static_cast<uint64>(diff) : 0;
    }
}

AsyncPathingPool::~AsyncPathingPool()
{
    Stop();
}

AsyncPathingPool* AsyncPathingPool::instance()
{
    static AsyncPathingPool instance;
    return &instance;
}

void AsyncPathingPool::Start(uint32 numThreads, uint32 maxPendingRequests)
{
    std::lock_guard<std::mutex> lifecycleLock(_lifecycleMutex);

    {
        std::lock_guard<std::mutex> queueLock(_queueMutex);
        if (_running.load(std::memory_order_acquire))
            return;

        _maxPendingRequests.store(maxPendingRequests, std::memory_order_relaxed);
        if (numThreads == 0)
            return;

        _stopping = false;
        _pendingQueue.clear();
        _running.store(true, std::memory_order_release);
    }

    try
    {
        _workers.reserve(numThreads);
        for (uint32 i = 0; i < numThreads; ++i)
            _workers.emplace_back(&AsyncPathingPool::WorkerLoop, this);
    }
    catch (...)
    {
        {
            std::lock_guard<std::mutex> queueLock(_queueMutex);
            _stopping = true;
            _running.store(false, std::memory_order_release);
        }

        _cv.notify_all();

        for (std::thread& worker : _workers)
            if (worker.joinable())
                worker.join();

        _workers.clear();
        throw;
    }
}

void AsyncPathingPool::Stop()
{
    std::lock_guard<std::mutex> lifecycleLock(_lifecycleMutex);

    {
        std::lock_guard<std::mutex> queueLock(_queueMutex);
        if (!_running.load(std::memory_order_acquire) && _workers.empty())
            return;

        _stopping = true;
        _running.store(false, std::memory_order_release);
    }

    _cv.notify_all();

    for (std::thread& worker : _workers)
        if (worker.joinable())
            worker.join();

    _workers.clear();

    {
        std::lock_guard<std::mutex> queueLock(_queueMutex);
        _pendingQueue.clear();
    }
}

bool AsyncPathingPool::Enqueue(AsyncPathRequest request)
{
    if (!request.ResultQueue || request.ResultQueue->IsClosed())
        return false;

    {
        std::lock_guard<std::mutex> queueLock(_queueMutex);
        if (!_running.load(std::memory_order_acquire) || _stopping)
            return false;

        uint32 const maxPending = _maxPendingRequests.load(std::memory_order_relaxed);
        if (_pendingQueue.size() >= maxPending)
        {
            _droppedQueueFullCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        if (request.RequestId == 0)
            request.RequestId = NextRequestId();

        if (request.EnqueueTime == std::chrono::steady_clock::time_point{})
            request.EnqueueTime = std::chrono::steady_clock::now();

        _pendingQueue.push_back(std::move(request));
        _enqueuedCount.fetch_add(1, std::memory_order_relaxed);
    }

    _cv.notify_one();
    return true;
}

std::size_t AsyncPathingPool::GetPendingCount() const
{
    std::lock_guard<std::mutex> queueLock(_queueMutex);
    return _pendingQueue.size();
}

uint32 AsyncPathingPool::GetWorkerCount() const
{
    std::lock_guard<std::mutex> lifecycleLock(_lifecycleMutex);
    return static_cast<uint32>(_workers.size());
}

void AsyncPathingPool::ResetMetrics()
{
    _enqueuedCount.store(0, std::memory_order_relaxed);
    _completedCount.store(0, std::memory_order_relaxed);
    _droppedQueueFullCount.store(0, std::memory_order_relaxed);
}

void AsyncPathingPool::WorkerLoop()
{
    WorkerQueryCache queryCache;

    for (;;)
    {
        AsyncPathRequest request;
        {
            std::unique_lock<std::mutex> queueLock(_queueMutex);
            _cv.wait(queueLock, [this]()
            {
                return _stopping || !_pendingQueue.empty();
            });

            if (_stopping)
                break;

            request = std::move(_pendingQueue.front());
            _pendingQueue.pop_front();
        }

        ActiveWorkerGuard activeGuard(_activeWorkers);

        if (!request.ResultQueue || request.ResultQueue->IsClosed())
            continue;

        auto const solveStart = std::chrono::steady_clock::now();
        uint64 const queueWaitUs = (request.EnqueueTime != std::chrono::steady_clock::time_point{})
            ? ElapsedMicroseconds(request.EnqueueTime, solveStart)
            : 0;

        auto result = std::make_unique<AsyncPathResult>();
        result->RequestId = request.RequestId;
        result->RequesterGuid = request.RequesterGuid;
        result->StartPosition = request.Start;
        result->EndPosition = request.Dest;
        result->ActualEndPosition = request.Dest;
        result->QueueWaitUs = queueWaitUs;
        result->ForceDest = request.ForceDest;
        result->UseStraightPath = request.UseStraightPath;
        result->UseRaycast = request.UseRaycast;

        if (!request.NavMesh)
        {
            result->Type = PATHFIND_NOPATH;
            result->MissingTile = true;
        }
        else
        {
            std::shared_lock<std::shared_mutex> navLock;
            if (request.NavMeshLock)
                navLock = std::shared_lock<std::shared_mutex>(*request.NavMeshLock);

            dtNavMeshQuery const* query = GetOrCreateQuery(queryCache, request.NavMesh);
            if (!query)
            {
                result->Type = PATHFIND_NOPATH;
                result->MissingTile = true;
            }
            else
            {
                dtQueryFilterExt filter;
                filter.setIncludeFlags(request.IncludeFlags);
                filter.setExcludeFlags(request.ExcludeFlags);

                PathGenerator::NavMeshSolveResult solveResult;
                PathGenerator::SolveNavMeshPath(
                    request.NavMesh.get(),
                    query,
                    request.Start,
                    request.Dest,
                    filter,
                    request.PointPathLimit,
                    request.UseStraightPath,
                    request.UseRaycast,
                    solveResult);

                result->Type = solveResult.Type;
                result->PathPoints = std::move(solveResult.Points);
                result->ActualEndPosition = solveResult.ActualEndPosition;
                result->MissingTile = solveResult.MissingTile;
                result->MissingPoly = solveResult.MissingPoly;
            }
        }

        auto const solveEnd = std::chrono::steady_clock::now();
        result->SolveUs = ElapsedMicroseconds(solveStart, solveEnd);

        if (!request.ResultQueue->IsClosed())
            request.ResultQueue->Push(std::move(result));

        _completedCount.fetch_add(1, std::memory_order_release);
    }
}
