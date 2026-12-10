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

#include "RandomMovementGenerator.h"
#include "AsyncPathingPool.h"
#include "Creature.h"
#include "CreatureGroups.h"
#include "Map.h"
#include "MapMgr.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "ObjectAccessor.h"
#include "Spell.h"
#include "Util.h"
#include "World.h"
#include <algorithm>
#include <chrono>

namespace
{
    bool ValidateRandomGroundPath(Creature* creature, Map const* map, PathGenerator const& pathGen,
                                  float x, float y, float levelZ, Movement::PointsArray& outPath)
    {
        if (pathGen.GetPathType() & PATHFIND_NOPATH)
            return false;

        // generated path is too long
        float const pathLen = pathGen.getPathLength();
        if (pathLen * pathLen > creature->GetExactDistSq(x, y, levelZ) * MAX_PATH_LENGHT_FACTOR * MAX_PATH_LENGHT_FACTOR)
            return false;

        outPath = pathGen.GetPath();
        if (outPath.size() < 2)
            return false;

        Movement::PointsArray::iterator itr = outPath.begin();
        Movement::PointsArray::iterator itrNext = outPath.begin() + 1;
        for (; itrNext != outPath.end(); ++itr, ++itrNext)
        {
            float const distDiff = std::sqrt(((*itr).x - (*itrNext).x) * ((*itr).x - (*itrNext).x) +
                                             ((*itr).y - (*itrNext).y) * ((*itr).y - (*itrNext).y));
            float const zDiff = std::fabs((*itr).z - (*itrNext).z);

            // Xinef: tree climbing, cut as much as we can
            if (zDiff > 2.0f || (G3D::fuzzyNe(zDiff, 0.0f) && distDiff / zDiff < 2.15f)) // ~25 deg
                return false;

            if (!map->isInLineOfSight((*itr).x, (*itr).y, (*itr).z + 2.f, (*itrNext).x, (*itrNext).y, (*itrNext).z + 2.f,
                                      creature->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                return false;
        }

        return true;
    }
}

template<class T>
RandomMovementGenerator<T>::~RandomMovementGenerator() { }

template RandomMovementGenerator<Creature>::~RandomMovementGenerator();

template<>
void RandomMovementGenerator<Creature>::LaunchPath(Creature* creature, uint8 newPoint, uint16 pathIdx, Movement::PointsArray const& finalPath);

template<>
void RandomMovementGenerator<Creature>::_setRandomLocation(Creature* creature)
{
    if (!creature)
        return;

    if (creature->_moveState != MAP_OBJECT_CELL_MOVE_NONE)
        return;

    if (_validPointsVector[_currentPoint].empty())
    {
        if (_currentPoint == RANDOM_POINTS_NUMBER) // cant go anywhere from initial position, lets stay
            return;
        // go back to initial position and will never return to this point
        _currentPoint = RANDOM_POINTS_NUMBER;
        _currDestPosition.Relocate(_initialPosition);
        creature->AddUnitState(UNIT_STATE_ROAMING_MOVE);
        Movement::MoveSplineInit init(creature);
        init.MoveTo(_currDestPosition.GetPositionX(), _currDestPosition.GetPositionY(), _currDestPosition.GetPositionZ());

        bool walk = true;
        switch (creature->GetMovementTemplate().GetRandom())
        {
            case CreatureRandomMovementType::CanRun:
                walk = creature->IsWalking();
                break;
            case CreatureRandomMovementType::AlwaysRun:
                walk = false;
                break;
            default:
                break;
        }

        init.SetWalk(walk);
        init.Launch();
        if (creature->GetFormation() && creature->GetFormation()->GetLeader() == creature && creature->GetFormation()->CanLeaderStartMoving())
            creature->GetFormation()->LeaderStartedMoving();
        return;
    }

    uint8 random = urand(0, _validPointsVector[_currentPoint].size() - 1);
    std::vector<uint8>::iterator randomIter = _validPointsVector[_currentPoint].begin() + random;
    uint8 newPoint = *randomIter;
    uint16 pathIdx = uint16(_currentPoint * RANDOM_POINTS_NUMBER + newPoint);

    // cant go anywhere from new point, so dont go there to not be stuck
    if (_validPointsVector[newPoint].empty())
    {
        _validPointsVector[_currentPoint].erase(randomIter);
        return;
    }

    Movement::PointsArray& finalPath = _preComputedPaths[pathIdx];
    if (finalPath.empty())
    {
        Map* map = creature->GetMap();
        float x = _destinationPoints[newPoint].x, y = _destinationPoints[newPoint].y, z = _destinationPoints[newPoint].z;
        // invalid coordinates
        if (!Acore::IsValidMapCoord(x, y))
        {
            _validPointsVector[_currentPoint].erase(randomIter);
            _preComputedPaths.erase(pathIdx);
            return;
        }

        float ground = INVALID_HEIGHT;
        float levelZ = creature->GetMapWaterOrGroundLevel(x, y, z, &ground);
        float newZ = INVALID_HEIGHT;

        // flying creature
        if (creature->CanFly())
            newZ = std::max<float>(levelZ, z + rand_norm() * _wanderDistance / 2.0f);
        // point underwater
        else if (ground < levelZ)
        {
            if (!creature->CanEnterWater())
            {
                _validPointsVector[_currentPoint].erase(randomIter);
                _preComputedPaths.erase(pathIdx);
                return;
            }
            else
            {
                if (levelZ > INVALID_HEIGHT)
                    newZ = std::min<float>(levelZ - 2.0f, z + rand_norm() * _wanderDistance / 2.0f);
                newZ = std::max<float>(ground, newZ);
            }
        }
        // point on ground
        else
        {
            if (levelZ <= INVALID_HEIGHT || !creature->CanWalk())
            {
                _validPointsVector[_currentPoint].erase(randomIter);
                _preComputedPaths.erase(pathIdx);
                return;
            }
        }

        creature->UpdateAllowedPositionZ(x, y, newZ);

        if (newZ > INVALID_HEIGHT)
        {
            // flying / swiming creature - dest not in los
            if (!creature->IsWithinLOS(x, y, newZ))
            {
                _validPointsVector[_currentPoint].erase(randomIter);
                _preComputedPaths.erase(pathIdx);
                return;
            }

            finalPath.push_back(G3D::Vector3(creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ()));
            finalPath.push_back(G3D::Vector3(x, y, newZ));
        }
        else // ground
        {
            if (!_pathGenerator)
                _pathGenerator = std::make_unique<PathGenerator>(creature);
            else
                _pathGenerator->Clear();

            bool const canAsync = map && sAsyncPathingPool->IsRunning() &&
                                  map->GetMapCollisionData().GetMMapNavMeshSharedPtr() != nullptr &&
                                  !creature->GetTransport() &&
                                  !creature->HasUnitState(UNIT_STATE_IGNORE_PATHFINDING);
            if (map && !map->TryConsumePathBudget() && canAsync)
            {
                AsyncPathRequest req = _pathGenerator->BuildAsyncRequest(x, y, levelZ, false);
                if (uint64 const reqId = map->EnqueueAsyncPath(std::move(req)))
                {
                    _pendingPathRequestId = reqId;
                    _pendingPath = { x, y, levelZ, _currentPoint, newPoint, pathIdx };
                    _preComputedPaths.erase(pathIdx);
                    return;
                }
            }

            _pendingPathRequestId = 0;
            auto const start = std::chrono::steady_clock::now();
            bool const result = _pathGenerator->CalculatePath(x, y, levelZ, false);
            if (map)
            {
                auto const elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - start).count();
                map->RecordPathSpentUs(elapsed > 0 ? static_cast<uint64>(elapsed) : 0);
            }

            if (!result || !ValidateRandomGroundPath(creature, map, *_pathGenerator, x, y, levelZ, finalPath))
            {
                _validPointsVector[_currentPoint].erase(randomIter);
                _preComputedPaths.erase(pathIdx);
                return;
            }
        }
    }

    LaunchPath(creature, newPoint, pathIdx, finalPath);
}

template<>
void RandomMovementGenerator<Creature>::LaunchPath(Creature* creature, uint8 newPoint, uint16 pathIdx, Movement::PointsArray const& finalPath)
{
    _currentPoint = newPoint;
    ASSERT(!finalPath.empty());
    G3D::Vector3 finalPoint = finalPath.back();
    _currDestPosition.Relocate(finalPoint.x, finalPoint.y, finalPoint.z);

    creature->AddUnitState(UNIT_STATE_ROAMING_MOVE);
    bool walk = true;
    switch (creature->GetMovementTemplate().GetRandom())
    {
        case CreatureRandomMovementType::CanRun:
            walk = creature->IsWalking();
            break;
        case CreatureRandomMovementType::AlwaysRun:
            walk = false;
            break;
        default:
            break;
    }

    Movement::MoveSplineInit init(creature);
    init.MovebyPath(finalPath);
    init.SetWalk(walk);
    init.Launch();

    ++_moveCount;
    if (roll_chance_i((int32)_moveCount * 25 + 10))
    {
        _moveCount = 0;
        _nextMoveTime.Reset(urand(4000, 8000));
    }

    // Call for creature group update
    if (creature->GetFormation() && creature->GetFormation()->GetLeader() == creature && creature->GetFormation()->CanLeaderStartMoving())
        creature->GetFormation()->LeaderStartedMoving();

    if (sWorld->getBoolConfig(CONFIG_DONT_CACHE_RANDOM_MOVEMENT_PATHS))
        _preComputedPaths.erase(pathIdx);
}

template<>
void RandomMovementGenerator<Creature>::OnAsyncPathCompleted(Creature* creature, AsyncPathResult&& result)
{
    if (result.RequestId == 0 || result.RequestId != _pendingPathRequestId)
        return;

    _pendingPathRequestId = 0;

    if (!creature || !creature->IsAlive() || !creature->IsInWorld())
        return;

    if (creature->_moveState != MAP_OBJECT_CELL_MOVE_NONE ||
        creature->HasUnitState(UNIT_STATE_NOT_MOVE) ||
        creature->IsMovementPreventedByCasting() ||
        creature->HasUnitFlag(UNIT_FLAG_DISABLE_MOVE))
        return;

    if (_pendingPath.SourcePoint != _currentPoint)
        return;

    if (!_pathGenerator)
        _pathGenerator = std::make_unique<PathGenerator>(creature);

    Map* map = creature->GetMap();
    bool const applied = _pathGenerator->ApplyAsyncPathResult(
        std::move(result), _pendingPath.DestX, _pendingPath.DestY, _pendingPath.DestZ);

    Movement::PointsArray finalPath;
    if (!applied || !ValidateRandomGroundPath(
            creature, map, *_pathGenerator, _pendingPath.DestX, _pendingPath.DestY, _pendingPath.DestZ, finalPath))
    {
        std::vector<uint8>& validPts = _validPointsVector[_currentPoint];
        auto it = std::find(validPts.begin(), validPts.end(), _pendingPath.TargetPoint);
        if (it != validPts.end())
            validPts.erase(it);

        _preComputedPaths.erase(_pendingPath.PathIdx);
        return;
    }

    Movement::PointsArray& cachedPath = _preComputedPaths[_pendingPath.PathIdx];
    cachedPath = std::move(finalPath);
    LaunchPath(creature, _pendingPath.TargetPoint, _pendingPath.PathIdx, cachedPath);
}

template<>
void RandomMovementGenerator<Creature>::DoInitialize(Creature* creature)
{
    _pendingPathRequestId = 0;
    if (!creature->IsAlive())
        return;

    if (!_wanderDistance)
        _wanderDistance = creature->GetWanderDistance();

    _nextMoveTime.Reset(creature->GetSpawnId() && creature->GetWanderDistance() == _wanderDistance ? urand(1, 5000) : 0);
    _wanderDistance = std::max((creature->GetWanderDistance() == _wanderDistance && creature->GetInstanceId() == 0) ? (creature->CanFly() ? MIN_WANDER_DISTANCE_AIR : MIN_WANDER_DISTANCE_GROUND) : 0.0f, _wanderDistance);

    if (G3D::fuzzyEq(_initialPosition.GetExactDist2d(0.0f, 0.0f), 0.0f))
    {
        _initialPosition.Relocate(creature);
        _destinationPoints.clear();
        for (uint8 i = 0; i < RANDOM_POINTS_NUMBER; ++i)
        {
            float angle = (M_PI * 2.0f / (float)RANDOM_POINTS_NUMBER) * i;
            float factor = 0.5f + rand_norm() * 0.5f;
            _destinationPoints.push_back(G3D::Vector3(_initialPosition.GetPositionX() + _wanderDistance * cos(angle)*factor, _initialPosition.GetPositionY() + _wanderDistance * std::sin(angle)*factor, _initialPosition.GetPositionZ()));
        }
    }

    creature->AddUnitState(UNIT_STATE_ROAMING | UNIT_STATE_ROAMING_MOVE);
}

template<>
void RandomMovementGenerator<Creature>::DoReset(Creature* creature)
{
    DoInitialize(creature);
}

template<>
void RandomMovementGenerator<Creature>::DoFinalize(Creature* creature)
{
    _pendingPathRequestId = 0;
    creature->ClearUnitState(UNIT_STATE_ROAMING | UNIT_STATE_ROAMING_MOVE);
}

template<>
bool RandomMovementGenerator<Creature>::DoUpdate(Creature* creature, const uint32 diff)
{
    if (creature->HasUnitState(UNIT_STATE_NOT_MOVE) || creature->IsMovementPreventedByCasting())
    {
        _pendingPathRequestId = 0;
        _nextMoveTime.Reset(0);  // Expire the timer
        creature->StopMoving();
        return true;
    }

    // xinef: if we got disable move flag, do not remove default generator - just prevent movement
    if (creature->HasUnitFlag(UNIT_FLAG_DISABLE_MOVE))
    {
        _pendingPathRequestId = 0;
        _nextMoveTime.Reset(0);  // Expire the timer
        creature->ClearUnitState(UNIT_STATE_ROAMING_MOVE);
        return true;
    }

    if (creature->movespline->Finalized() && _pendingPathRequestId == 0)
    {
        _nextMoveTime.Update(diff);
        if (_nextMoveTime.Passed())
            _setRandomLocation(creature);
    }
    return true;
}

template<>
bool RandomMovementGenerator<Creature>::GetResetPosition(float& x, float& y, float& z)
{
    if (_currentPoint < RANDOM_POINTS_NUMBER)
        _currDestPosition.GetPosition(x, y, z);
    else if (G3D::fuzzyNe(_initialPosition.GetExactDist2d(0.0f, 0.0f), 0.0f)) // if initial position is not 0.0f, 0.0f
        _initialPosition.GetPosition(x, y, z);
    else
        return false;
    return true;
}
