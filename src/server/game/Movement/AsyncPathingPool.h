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

#ifndef ACORE_ASYNC_PATHING_POOL_H
#define ACORE_ASYNC_PATHING_POOL_H

#include "Define.h"
#include "MPSCQueue.h"
#include "MoveSplineInitArgs.h"
#include "ObjectGuid.h"
#include "PathGenerator.h"
#include <G3D/Vector3.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

struct AsyncPathResult
{
    std::atomic<AsyncPathResult*> NextLink{ nullptr };
    uint64 RequestId{ 0 };
    ObjectGuid RequesterGuid;
    PathType Type{ PATHFIND_BLANK };
    Movement::PointsArray PathPoints;
    G3D::Vector3 StartPosition{ G3D::Vector3::zero() };
    G3D::Vector3 EndPosition{ G3D::Vector3::zero() };
    G3D::Vector3 ActualEndPosition{ G3D::Vector3::zero() };
    uint64 QueueWaitUs{ 0 };
    uint64 SolveUs{ 0 };
    bool ForceDest{ false };
    bool UseStraightPath{ false };
    bool UseRaycast{ false };
    bool MissingTile{ false };
    bool MissingPoly{ false };
};

// Thread-safe MPSC completion sink owned via std::shared_ptr by a Map and referenced by in-flight requests.
// If a Map unloads while requests are in flight, workers push safely and queued results are destroyed
// automatically when the last shared_ptr reference drops.
class AC_GAME_API AsyncPathResultQueue
{
public:
    AsyncPathResultQueue() = default;
    ~AsyncPathResultQueue() = default;

    AsyncPathResultQueue(AsyncPathResultQueue const&) = delete;
    AsyncPathResultQueue& operator=(AsyncPathResultQueue const&) = delete;

    void Push(std::unique_ptr<AsyncPathResult> result)
    {
        if (!result)
            return;

        _approximateSize.fetch_add(1, std::memory_order_relaxed);
        _queue.Enqueue(result.release());
    }

    [[nodiscard]] std::unique_ptr<AsyncPathResult> Pop()
    {
        AsyncPathResult* raw = nullptr;
        if (!_queue.Dequeue(raw))
            return nullptr;

        _approximateSize.fetch_sub(1, std::memory_order_relaxed);
        return std::unique_ptr<AsyncPathResult>(raw);
    }

    template<typename Fn>
    uint32 Drain(Fn&& callback, uint32 maxCount = 0)
    {
        uint32 drained = 0;
        while (maxCount == 0 || drained < maxCount)
        {
            std::unique_ptr<AsyncPathResult> result = Pop();
            if (!result)
                break;

            callback(*result);
            ++drained;
        }

        return drained;
    }

    void Close() { _closed.store(true, std::memory_order_release); }
    [[nodiscard]] bool IsClosed() const { return _closed.load(std::memory_order_acquire); }
    [[nodiscard]] uint32 GetApproximateSize() const { return _approximateSize.load(std::memory_order_relaxed); }

private:
    MPSCQueue<AsyncPathResult, &AsyncPathResult::NextLink> _queue;
    std::atomic<uint32> _approximateSize{ 0 };
    std::atomic<bool> _closed{ false };
};

// Immutable value-only request submitted to AsyncPathingPool.
// Never holds raw WorldObject* or Map* pointers.
struct AsyncPathRequest
{
    uint64 RequestId{ 0 };
    uint32 MapId{ 0 };
    uint32 InstanceId{ 0 };
    ObjectGuid RequesterGuid;
    std::shared_ptr<dtNavMesh> NavMesh;
    // Optional shared lock for non-sealed dynamic-load maps; null when dtNavMesh is sealed/immutable.
    std::shared_ptr<std::shared_mutex> NavMeshLock;
    G3D::Vector3 Start{ G3D::Vector3::zero() };
    G3D::Vector3 Dest{ G3D::Vector3::zero() };
    uint16 IncludeFlags{ 0 };
    uint16 ExcludeFlags{ 0 };
    uint32 PointPathLimit{ MAX_POINT_PATH_LENGTH };
    bool ForceDest{ false };
    bool UseStraightPath{ false };
    bool UseRaycast{ false };
    std::chrono::steady_clock::time_point EnqueueTime{};
    std::shared_ptr<AsyncPathResultQueue> ResultQueue;
};

class AC_GAME_API AsyncPathingPool
{
public:
    static constexpr uint32 DEFAULT_WORKER_THREADS = 2;
    static constexpr uint32 DEFAULT_MAX_PENDING_REQUESTS = 4096;

    AsyncPathingPool() = default;
    ~AsyncPathingPool();

    AsyncPathingPool(AsyncPathingPool const&) = delete;
    AsyncPathingPool& operator=(AsyncPathingPool const&) = delete;

    static AsyncPathingPool* instance();

    void Start(uint32 numThreads = DEFAULT_WORKER_THREADS,
               uint32 maxPendingRequests = DEFAULT_MAX_PENDING_REQUESTS);
    void Stop();

    [[nodiscard]] bool IsRunning() const { return _running.load(std::memory_order_acquire); }

    bool Enqueue(AsyncPathRequest request);
    [[nodiscard]] uint64 NextRequestId() { return _nextRequestId.fetch_add(1, std::memory_order_relaxed); }

    void SetMaxPendingRequests(uint32 maxPending) { _maxPendingRequests.store(maxPending, std::memory_order_relaxed); }
    [[nodiscard]] uint32 GetMaxPendingRequests() const { return _maxPendingRequests.load(std::memory_order_relaxed); }

    [[nodiscard]] std::size_t GetPendingCount() const;
    [[nodiscard]] uint32 GetWorkerCount() const;

    [[nodiscard]] uint64 GetEnqueuedCount() const { return _enqueuedCount.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64 GetCompletedCount() const { return _completedCount.load(std::memory_order_acquire); }
    [[nodiscard]] uint64 GetDroppedQueueFullCount() const
    {
        return _droppedQueueFullCount.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint32 GetActiveWorkers() const { return _activeWorkers.load(std::memory_order_relaxed); }

    void ResetMetrics();

private:
    void WorkerLoop();

    mutable std::mutex _lifecycleMutex;
    mutable std::mutex _queueMutex;
    std::condition_variable _cv;
    std::deque<AsyncPathRequest> _pendingQueue;
    std::vector<std::thread> _workers;

    std::atomic<bool> _running{ false };
    bool _stopping{ false };

    std::atomic<uint32> _maxPendingRequests{ DEFAULT_MAX_PENDING_REQUESTS };
    std::atomic<uint64> _nextRequestId{ 1 };
    std::atomic<uint64> _enqueuedCount{ 0 };
    std::atomic<uint64> _completedCount{ 0 };
    std::atomic<uint64> _droppedQueueFullCount{ 0 };
    std::atomic<uint32> _activeWorkers{ 0 };
};

#define sAsyncPathingPool AsyncPathingPool::instance()

#endif // ACORE_ASYNC_PATHING_POOL_H
