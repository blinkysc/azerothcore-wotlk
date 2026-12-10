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

#include "Map.h"
#include "AsyncPathingPool.h"
#include "Battleground.h"
#include "CellImpl.h"
#include "Chat.h"
#include "ConditionMgr.h"
#include "DisableMgr.h"
#include "DynamicTree.h"
#include "GameTime.h"
#include "Geometry.h"
#include "GridNotifiers.h"
#include "Group.h"
#include "IVMapMgr.h"
#include "InstanceScript.h"
#include "LFGMgr.h"
#include "MapGrid.h"
#include "MapInstanced.h"
#include "Metric.h"
#include "MiscPackets.h"
#include "MotionMaster.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "Pet.h"
#include "PoolMgr.h"
#include "RandomMovementGenerator.h"
#include "ScriptMgr.h"
#include "TC9Sidecar.h"
#include "TargetedMovementGenerator.h"
#include "TemporarySummon.h"
#include "Transport.h"
#include "VMapFactory.h"
#include "VMapMgr2.h"
#include "Vehicle.h"
#include "Weather.h"
#include "WeatherMgr.h"
#include <deque>

#define MAP_INVALID_ZONE        0xFFFFFFFF

std::atomic<uint64> Map::_defaultPathBudgetUs{ 3000 };
std::atomic<bool> Map::_tickProfilerEnabled{ false };

void Map::SetDefaultPathBudgetUs(uint64 budgetUs)
{
    _defaultPathBudgetUs.store(budgetUs, std::memory_order_relaxed);
}

uint64 Map::GetDefaultPathBudgetUs()
{
    return _defaultPathBudgetUs.load(std::memory_order_relaxed);
}

void Map::SetTickProfilerEnabled(bool enabled)
{
    _tickProfilerEnabled.store(enabled, std::memory_order_relaxed);
}

bool Map::IsTickProfilerEnabled()
{
    return _tickProfilerEnabled.load(std::memory_order_relaxed);
}

ZoneDynamicInfo::ZoneDynamicInfo() : MusicId(0), DefaultWeather(nullptr), WeatherId(WEATHER_STATE_FINE),
                                     WeatherGrade(0.0f), OverrideLightId(0), LightFadeInTime(0) { }

Map::~Map()
{
    // UnloadAll must be called before deleting the map

    if (_asyncPathResults)
        _asyncPathResults->Close();

    // Kill all scheduled events without executing them, since the map and its objects are being destroyed.
    // This prevents events from running on invalid or deleted objects during map destruction.
    Events.KillAllEvents(false);

    sScriptMgr->OnDestroyMap(this);

    if (!m_scriptSchedule.empty())
        sScriptMgr->DecreaseScheduledScriptCount(m_scriptSchedule.size());
}

Map::Map(uint32 id, uint32 InstanceId, uint8 SpawnMode, Map* _parent) :
    _mapGridManager(this), i_mapEntry(sMapStore.LookupEntry(id)), _mapCollisionData(*this, _parent),
    i_spawnMode(SpawnMode), i_InstanceId(InstanceId), m_unloadTimer(0),
    m_VisibleDistance(DEFAULT_VISIBILITY_DISTANCE), _instanceResetPeriod(0),
    _transportsUpdateIter(_transports.end()), i_scriptLock(false), _defaultLight(GetDefaultMapLight(id)),
    _asyncPathResults(std::make_shared<AsyncPathResultQueue>()), _pathBudgetUs(GetDefaultPathBudgetUs())
{
    m_parentMap = (_parent ? _parent : this);

    _mapGridManager.SetTileScope(&_tileScope);

    _zonePlayerCountMap.clear();
    _updatableObjectListRecheckTimer.SetInterval(UPDATABLE_OBJECT_LIST_RECHECK_TIMER);

    //lets initialize visibility distance for map
    Map::InitVisibilityDistance();

    _weatherUpdateTimer.SetInterval(1 * IN_MILLISECONDS);
    _corpseUpdateTimer.SetInterval(20 * MINUTE * IN_MILLISECONDS);

    _poolData = sPoolMgr->InitPoolsForMap(this);
}

// Hook called after map is created AND after added to map list
void Map::OnCreateMap()
{
    // Instances load all grids by default (both base map and child maps)
    if (GetInstanceId())
        LoadAllGrids();

    sScriptMgr->OnCreateMap(this);
}

void Map::InitVisibilityDistance()
{
    //init visibility for continents
    m_VisibleDistance = World::GetMaxVisibleDistanceOnContinents();

    switch (GetId())
    {
        case MAP_EBON_HOLD: // Scarlet Enclave (DK starting zone)
            m_VisibleDistance = 125.0f;
            break;
        case MAP_SCOTT_TEST: // (box map)
            m_VisibleDistance = 200.0f;
            break;
    }
}

// Template specialization of utility methods
template<class T>
void Map::AddToGrid(T* obj, Cell const& cell)
{
    MapGridType* grid = GetMapGrid(cell.GridX(), cell.GridY());
    if (!grid)
    {
        LogOutOfScopeGridAccess("AddToGrid", cell.GridX(), cell.GridY(), obj->GetGUID());
        return;
    }

    grid->AddGridObject<T>(cell.CellX(), cell.CellY(), obj);

    obj->SetCurrentCell(cell);
}

template<>
void Map::AddToGrid(Creature* obj, Cell const& cell)
{
    MapGridType* grid = GetMapGrid(cell.GridX(), cell.GridY());
    if (!grid)
    {
        LogOutOfScopeGridAccess("AddToGrid", cell.GridX(), cell.GridY(), obj->GetGUID());
        return;
    }

    grid->AddGridObject(cell.CellX(), cell.CellY(), obj);
    if (obj->IsFarVisible())
        grid->AddFarVisibleObject(cell.CellX(), cell.CellY(), obj);

    obj->SetCurrentCell(cell);
}

template<>
void Map::AddToGrid(GameObject* obj, Cell const& cell)
{
    MapGridType* grid = GetMapGrid(cell.GridX(), cell.GridY());
    if (!grid)
    {
        LogOutOfScopeGridAccess("AddToGrid", cell.GridX(), cell.GridY(), obj->GetGUID());
        return;
    }

    grid->AddGridObject(cell.CellX(), cell.CellY(), obj);
    if (obj->IsFarVisible())
        grid->AddFarVisibleObject(cell.CellX(), cell.CellY(), obj);

    obj->SetCurrentCell(cell);
}

template<>
void Map::AddToGrid(Player* obj, Cell const& cell)
{
    MapGridType* grid = GetMapGrid(cell.GridX(), cell.GridY());
    if (!grid)
    {
        LogOutOfScopeGridAccess("AddToGrid", cell.GridX(), cell.GridY(), obj->GetGUID());
        return;
    }

    grid->AddGridObject(cell.CellX(), cell.CellY(), obj);
}

template<>
void Map::AddToGrid(Corpse* obj, Cell const& cell)
{
    MapGridType* grid = GetMapGrid(cell.GridX(), cell.GridY());
    if (!grid)
    {
        LogOutOfScopeGridAccess("AddToGrid", cell.GridX(), cell.GridY(), obj->GetGUID());
        return;
    }

    // Corpses are a special object type - they can be added to grid via a call to AddToMap
    // or loaded through ObjectGridLoader.
    // Both corpses loaded from database and these freshly generated by Player::CreateCoprse are added to _corpsesByCell
    // ObjectGridLoader loads all corpses from _corpsesByCell even if they were already added to grid before it was loaded
    // so we need to explicitly check it here (Map::AddToGrid is only called from Player::BuildPlayerRepop, not from ObjectGridLoader)
    // to avoid failing an assertion in GridObject::AddToGrid
    if (grid->IsObjectDataLoaded())
        grid->AddGridObject(cell.CellX(), cell.CellY(), obj);
}

template<class T>
void Map::DeleteFromWorld(T* obj)
{
    // Note: In case resurrectable corpse and pet its removed from global lists in own destructor
    delete obj;
}

template<>
void Map::DeleteFromWorld(Player* player)
{
    ObjectAccessor::RemoveObject(player);

    RemoveUpdateObject(player); //TODO: I do not know why we need this, it should be removed in ~Object anyway
    delete player;
}

bool Map::EnsureGridCreated(GridCoord const& gridCoord)
{
    return _mapGridManager.CreateGrid(gridCoord.x_coord, gridCoord.y_coord);
}

bool Map::EnsureGridLoaded(Cell const& cell)
{
    if (!EnsureGridCreated(GridCoord(cell.GridX(), cell.GridY())))
        return false;

    if (_mapGridManager.LoadGrid(cell.GridX(), cell.GridY()))
    {
        Balance();
        return true;
    }

    return false;
}

void Map::ApplyTileScope(MapTileScope const& scope, bool preloadObjects)
{
    _tileScope = scope;
    _mapGridManager.SetTileScope(&_tileScope);
    _loggedOutOfScopeAddGrids.reset();
    PreloadScopedTiles(preloadObjects);
}

void Map::PreloadScopedTiles(bool loadObjects)
{
    bool loadedAny = false;
    _tileScope.ForEachAllowedTile([this, loadObjects, &loadedAny](uint32 gx, uint32 gy)
    {
        EnsureGridCreated(GridCoord(gx, gy));
        if (loadObjects && _mapGridManager.LoadGrid(gx, gy))
            loadedAny = true;
    });

    if (loadedAny)
        Balance();

    if (_tileScope.IsRestricted() || _tileScope.AllowedTileCount() > 0)
    {
        _tileScope.Freeze();
        _mapCollisionData.Seal();
    }
}

void Map::LogOutOfScopeGridAccess(char const* caller, uint32 gx, uint32 gy, ObjectGuid guid)
{
    if (!MapGridManager::IsValidGridCoordinates(gx, gy))
    {
        LOG_ERROR("maps", "Map::{}: invalid grid [{}, {}] for {} on map {}", caller, gx, gy, guid.ToString(), GetId());
        return;
    }

    std::size_t const bit = static_cast<std::size_t>(gy) * MAX_NUMBER_OF_GRIDS + gx;
    if (!_loggedOutOfScopeAddGrids.test(bit))
    {
        _loggedOutOfScopeAddGrids.set(bit);
        LOG_ERROR("maps", "Map::{}: out-of-scope grid [{}, {}] for {} on map {}", caller, gx, gy, guid.ToString(), GetId());
    }
}

MapGridType* Map::GetMapGrid(uint16 const x, uint16 const y)
{
    return _mapGridManager.GetGrid(x, y);
}

bool Map::IsGridLoaded(GridCoord const& gridCoord) const
{
    return _mapGridManager.IsGridLoaded(gridCoord.x_coord, gridCoord.y_coord);
}

bool Map::IsGridCreated(GridCoord const& gridCoord) const
{
    return _mapGridManager.IsGridCreated(gridCoord.x_coord, gridCoord.y_coord);
}

void Map::LoadGrid(float x, float y)
{
    EnsureGridLoaded(Cell(x, y));
}

void Map::LoadAllGrids()
{
    for (uint32 gridX = 0; gridX < MAX_NUMBER_OF_GRIDS; ++gridX)
    {
        for (uint32 gridY = 0; gridY < MAX_NUMBER_OF_GRIDS; ++gridY)
        {
            if (_tileScope.IsRestricted() && !_tileScope.Contains(gridX, gridY))
                continue;

            if (EnsureGridCreated(GridCoord(gridX, gridY)) && _mapGridManager.LoadGrid(gridX, gridY))
                Balance();
        }
    }
}

void Map::LoadGridsInRange(Position const& center, float radius)
{
    if (_mapGridManager.IsGridsFullyLoaded())
        return;

    float const x = center.GetPositionX();
    float const y = center.GetPositionY();

    CellCoord cellCoord(Acore::ComputeCellCoord(x, y));
    if (!cellCoord.IsCoordValid())
        return;

    if (radius > SIZE_OF_GRIDS)
        radius = SIZE_OF_GRIDS;

    CellArea area = Cell::CalculateCellArea(x, y, radius);
    if (!area)
        return;

    for (uint32 x = area.low_bound.x_coord; x <= area.high_bound.x_coord; ++x)
    {
        for (uint32 y = area.low_bound.y_coord; y <= area.high_bound.y_coord; ++y)
        {
            CellCoord cellCoord(x, y);
            Cell cell(cellCoord);
            EnsureGridLoaded(cell);
        }
    }
}

bool Map::AddPlayerToMap(Player* player)
{
    CellCoord cellCoord = Acore::ComputeCellCoord(player->GetPositionX(), player->GetPositionY());
    if (!cellCoord.IsCoordValid())
    {
        LOG_ERROR("maps", "Map::Add: Player ({}) has invalid coordinates X:{} Y:{} grid cell [{}:{}]",
            player->GetGUID().ToString(), player->GetPositionX(), player->GetPositionY(), cellCoord.x_coord, cellCoord.y_coord);
        return false;
    }

    Cell cell(cellCoord);
    LoadGridsInRange(*player, MAX_VISIBILITY_DISTANCE);
    if (!GetMapGrid(cell.GridX(), cell.GridY()))
    {
        LogOutOfScopeGridAccess("AddPlayerToMap", cell.GridX(), cell.GridY(), player->GetGUID());
        return false;
    }

    AddToGrid(player, cell);

    // Check if we are adding to correct map
    ASSERT (player->GetMap() == this);
    player->SetMap(this);
    player->AddToWorld();

    SendInitTransports(player);
    SendInitSelf(player);

    player->UpdateObjectVisibility(false);

    // A player base keeps its vehicle kit across the map change; re-seat the passengers it was carrying.
    if (Vehicle* vehicle = player->GetVehicleKit())
        vehicle->Reset();

    if (player->IsAlive())
        ConvertCorpseToBones(player->GetGUID());

    sScriptMgr->OnPlayerEnterMap(this, player);
    return true;
}

template<class T>
void Map::InitializeObject(T* /*obj*/)
{
}

template<>
void Map::InitializeObject(Creature*  /*obj*/)
{
    //obj->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
}

template<>
void Map::InitializeObject(GameObject*  /*obj*/)
{
    //obj->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
}

template<class T>
bool Map::AddToMap(T* obj, bool checkTransport)
{
    //TODO: Needs clean up. An object should not be added to map twice.
    if (obj->IsInWorld())
    {
        ASSERT(obj->IsInGrid());
        obj->UpdateObjectVisibility(true);
        return true;
    }

    CellCoord cellCoord = Acore::ComputeCellCoord(obj->GetPositionX(), obj->GetPositionY());
    //It will create many problems (including crashes) if an object is not added to grid after creation
    //The correct way to fix it is to make AddToMap return false and delete the object if it is not added to grid
    //But now AddToMap is used in too many places, I will just see how many ASSERT failures it will cause
    ASSERT(cellCoord.IsCoordValid());
    if (!cellCoord.IsCoordValid())
    {
        LOG_ERROR("maps", "Map::AddToMap: Object {} has invalid coordinates X:{} Y:{} grid cell [{}:{}]",
            obj->GetGUID().ToString(), obj->GetPositionX(), obj->GetPositionY(), cellCoord.x_coord, cellCoord.y_coord);
        return false; //Should delete object
    }

    Cell cell(cellCoord);
    if (obj->isActiveObject())
        EnsureGridLoaded(cell);
    else
        EnsureGridCreated(GridCoord(cell.GridX(), cell.GridY()));

    if (!GetMapGrid(cell.GridX(), cell.GridY()))
    {
        LogOutOfScopeGridAccess("AddToMap", cell.GridX(), cell.GridY(), obj->GetGUID());
        return false;
    }

    AddToGrid(obj, cell);

    //Must already be set before AddToMap. Usually during obj->Create.
    //obj->SetMap(this);
    obj->AddToWorld();

    if (checkTransport)
        if (!(obj->IsGameObject() && obj->ToGameObject()->IsTransport())) // dont add transport to transport ;d
            if (Transport* transport = GetTransportForPos(obj->GetPhaseMask(), obj->GetPositionX(), obj->GetPositionY(), obj->GetPositionZ(), obj))
                transport->AddPassenger(obj, true);

    InitializeObject(obj);

    //something, such as vehicle, needs to be update immediately
    //also, trigger needs to cast spell, if not update, cannot see visual
    obj->UpdateObjectVisibilityOnCreate();

    // Post-visibility so accessories seat after the vehicle's create packet reaches clients.
    if (obj->IsCreature())
        if (Vehicle* vehicle = obj->ToCreature()->GetVehicleKit())
            vehicle->Reset();
    return true;
}

template<>
bool Map::AddToMap(Transport* obj, bool /*checkTransport*/)
{
    //TODO: Needs clean up. An object should not be added to map twice.
    if (obj->IsInWorld())
        return true;

    CellCoord cellCoord = Acore::ComputeCellCoord(obj->GetPositionX(), obj->GetPositionY());
    if (!cellCoord.IsCoordValid())
    {
        LOG_ERROR("maps", "Map::Add: Object {} has invalid coordinates X:{} Y:{} grid cell [{}:{}]",
            obj->GetGUID().ToString(), obj->GetPositionX(), obj->GetPositionY(), cellCoord.x_coord, cellCoord.y_coord);
        return false; //Should delete object
    }

    Cell cell(cellCoord);
    EnsureGridLoaded(cell);

    obj->AddToWorld();

    _transports.insert(obj);

    // Broadcast creation to players
    // Skip players that are not in world. Sending the create to their loading client
    // could materialize a lingering transport on whatever map they are teleporting to.
    // They get the correct transport list from SendInitTransports when added to their new map
    for (Map::PlayerList::const_iterator itr = GetPlayers().begin(); itr != GetPlayers().end(); ++itr)
    {
        if (itr->GetSource()->IsInWorld() && itr->GetSource()->GetTransport() != obj)
        {
            UpdateData data;
            obj->BuildCreateUpdateBlockForPlayer(&data, itr->GetSource());
            WorldPacket packet;
            data.BuildPacket(packet);
            itr->GetSource()->SendDirectMessage(&packet);
        }
    }

    return true;
}

void Map::MarkNearbyCellsOf(WorldObject* obj)
{
    // Check for valid position
    if (!obj->IsPositionValid())
        return;

    // Update mobs/objects in ALL visible cells around object!
    CellArea area = Cell::CalculateCellArea(obj->GetPositionX(), obj->GetPositionY(), obj->GetGridActivationRange());
    for (uint32 x = area.low_bound.x_coord; x <= area.high_bound.x_coord; ++x)
    {
        for (uint32 y = area.low_bound.y_coord; y <= area.high_bound.y_coord; ++y)
        {
            // marked cells are those that have been visited
            uint32 cell_id = (y * TOTAL_NUMBER_OF_CELLS_PER_MAP) + x;
            markCell(cell_id);
        }
    }
}

void Map::UpdatePlayerZoneStats(uint32 oldZone, uint32 newZone)
{
    // Nothing to do if no change
    if (oldZone == newZone)
        return;

    if (oldZone != MAP_INVALID_ZONE)
    {
        uint32& oldZoneCount = _zonePlayerCountMap[oldZone];
        if (oldZoneCount)
            --oldZoneCount;
    }

    if (newZone != MAP_INVALID_ZONE)
        ++_zonePlayerCountMap[newZone];
}

void Map::Update(const uint32 t_diff, const uint32 s_diff, bool  /*thread*/)
{
    _pathSpentUsThisTick = 0;
    if (!_hasCustomPathBudget)
        _pathBudgetUs = GetDefaultPathBudgetUs();

    bool const profileEnabled = IsTickProfilerEnabled();
    ScopedStageTimer totalTimer(_tickProfile, TickStage::MapTotal, profileEnabled);

    if (t_diff)
    {
        ScopedStageTimer dynamicTreeTimer(_tickProfile, TickStage::MapDynamicTree, profileEnabled);
        _mapCollisionData.GetDynamicTree().update(t_diff);
    }

    DrainAsyncPathResults();

    // Update world sessions and players
    {
        ScopedStageTimer sessionsTimer(_tickProfile, TickStage::MapSessions, profileEnabled);
        for (m_mapRefIter = m_mapRefMgr.begin(); m_mapRefIter != m_mapRefMgr.end(); ++m_mapRefIter)
        {
            Player* player = m_mapRefIter->GetSource();
            if (player && player->IsInWorld())
            {
                // Update session
                WorldSession* session = player->GetSession();
                MapSessionFilter updater(session);
                session->Update(s_diff, updater);

                // update players at tick
                if (!t_diff)
                {
                    RefreshSpatialEntityFlags(player);
                    player->Update(s_diff);
                }
            }
        }
    }

    Events.Update(t_diff);

    if (!t_diff)
    {
        ScopedStageTimer visTimer(_tickProfile, TickStage::MapVisibility, profileEnabled);
        HandleDelayedVisibility();
        return;
    }

    /// Process any due respawns (non-compatibility mode spawns)
    if (!sWorld->getBoolConfig(CONFIG_RESPAWN_FORCE_COMPATIBILITY_MODE))
    {
        if (_respawnCheckTimer <= t_diff)
        {
            ProcessRespawns();
            _respawnCheckTimer = 5000; // Check every 5 seconds
        }
        else
            _respawnCheckTimer -= t_diff;
    }

    _updatableObjectListRecheckTimer.Update(t_diff);
    resetMarkedCells();

    // Update players
    {
        ScopedStageTimer playersTimer(_tickProfile, TickStage::MapPlayers, profileEnabled);
        for (m_mapRefIter = m_mapRefMgr.begin(); m_mapRefIter != m_mapRefMgr.end(); ++m_mapRefIter)
        {
            Player* player = m_mapRefIter->GetSource();

            if (!player || !player->IsInWorld())
                continue;

            RefreshSpatialEntityFlags(player);
            player->Update(s_diff);

            if (_updatableObjectListRecheckTimer.Passed())
            {
                MarkNearbyCellsOf(player);

                // If player is using far sight, update viewpoint
                if (WorldObject* viewPoint = player->GetViewpoint())
                {
                    if (Creature* viewCreature = viewPoint->ToCreature())
                        MarkNearbyCellsOf(viewCreature);
                    else if (DynamicObject* viewObject = viewPoint->ToDynObject())
                        MarkNearbyCellsOf(viewObject);
                }
            }
        }
    }

    {
        ScopedStageTimer nonPlayersTimer(_tickProfile, TickStage::MapNonPlayerObjects, profileEnabled);
        UpdateNonPlayerObjects(t_diff);
    }

    SendObjectUpdates();

    ///- Process necessary scripts
    {
        ScopedStageTimer scriptsTimer(_tickProfile, TickStage::MapScriptsMisc, profileEnabled);
        if (!m_scriptSchedule.empty())
        {
            i_scriptLock = true;
            ScriptsProcess();
            i_scriptLock = false;
        }
    }

    {
        ScopedStageTimer moveListsTimer(_tickProfile, TickStage::MapMoveLists, profileEnabled);
        MoveAllCreaturesInMoveList();
        MoveAllGameObjectsInMoveList();
        MoveAllDynamicObjectsInMoveList();
    }

    {
        ScopedStageTimer visTimer(_tickProfile, TickStage::MapVisibility, profileEnabled);
        HandleDelayedVisibility();
    }

    {
        ScopedStageTimer miscTimer(_tickProfile, TickStage::MapScriptsMisc, profileEnabled);
        UpdatePlayersRedirectKickEvent(t_diff);

        UpdateWeather(t_diff);
        UpdateExpiredCorpses(t_diff);

        sScriptMgr->OnMapUpdate(this, t_diff);
    }

    METRIC_VALUE("map_creatures", uint64(GetObjectsStore().Size<Creature>()),
        METRIC_TAG("map_id", std::to_string(GetId())),
        METRIC_TAG("map_instanceid", std::to_string(GetInstanceId())));

    METRIC_VALUE("map_gameobjects", uint64(GetObjectsStore().Size<GameObject>()),
        METRIC_TAG("map_id", std::to_string(GetId())),
        METRIC_TAG("map_instanceid", std::to_string(GetInstanceId())));
}

void Map::UpdateNonPlayerObjects(uint32 const diff)
{
    for (WorldObject* obj : _pendingAddUpdatableObjectList)
        _AddObjectToUpdateList(obj);
    _pendingAddUpdatableObjectList.clear();

    if (_updatableObjectListRecheckTimer.Passed())
    {
        for (uint32 i = 0; i < _updatableObjectList.size();)
        {
            WorldObject* obj = _updatableObjectList[i];
            if (!obj->IsInWorld())
            {
                ++i;
                continue;
            }

            obj->Update(diff);

            if (!obj->IsUpdateNeeded())
            {
                _RemoveObjectFromUpdateList(obj);
                // Intentional no iteration here, obj is swapped with last element in
                // _updatableObjectList so next loop will update that object at the same index
            }
            else
                ++i;
        }
        _updatableObjectListRecheckTimer.Reset();
    }
    else
    {
        for (uint32 i = 0; i < _updatableObjectList.size(); ++i)
        {
            WorldObject* obj = _updatableObjectList[i];
            if (!obj->IsInWorld())
                continue;

            obj->Update(diff);
        }
    }
}

void Map::AddObjectToPendingUpdateList(WorldObject* obj)
{
    if (!obj->CanBeAddedToMapUpdateList())
        return;

    UpdatableMapObject* mapUpdatableObject = dynamic_cast<UpdatableMapObject*>(obj);
    if (!mapUpdatableObject || mapUpdatableObject->GetUpdateState() != UpdatableMapObject::UpdateState::NotUpdating)
        return;

    _pendingAddUpdatableObjectList.insert(obj);
    mapUpdatableObject->SetUpdateState(UpdatableMapObject::UpdateState::PendingAdd);
}

// Internal use only
void Map::_AddObjectToUpdateList(WorldObject* obj)
{
    UpdatableMapObject* mapUpdatableObject = dynamic_cast<UpdatableMapObject*>(obj);
    ASSERT(mapUpdatableObject && mapUpdatableObject->GetUpdateState() == UpdatableMapObject::UpdateState::PendingAdd);

    mapUpdatableObject->SetUpdateState(UpdatableMapObject::UpdateState::Updating);
    mapUpdatableObject->SetMapUpdateListOffset(_updatableObjectList.size());
    _updatableObjectList.push_back(obj);
}

// Internal use only
void Map::_RemoveObjectFromUpdateList(WorldObject* obj)
{
    UpdatableMapObject* mapUpdatableObject = dynamic_cast<UpdatableMapObject*>(obj);
    ASSERT(mapUpdatableObject && mapUpdatableObject->GetUpdateState() == UpdatableMapObject::UpdateState::Updating);

    if (obj != _updatableObjectList.back())
    {
        dynamic_cast<UpdatableMapObject*>(_updatableObjectList.back())->SetMapUpdateListOffset(mapUpdatableObject->GetMapUpdateListOffset());
        std::swap(_updatableObjectList[mapUpdatableObject->GetMapUpdateListOffset()], _updatableObjectList.back());
    }

    _updatableObjectList.pop_back();
    mapUpdatableObject->SetUpdateState(UpdatableMapObject::UpdateState::NotUpdating);
}

void Map::RemoveObjectFromMapUpdateList(WorldObject* obj)
{
    if (!obj->CanBeAddedToMapUpdateList())
        return;

    UpdatableMapObject* mapUpdatableObject = dynamic_cast<UpdatableMapObject*>(obj);
    if (mapUpdatableObject->GetUpdateState() == UpdatableMapObject::UpdateState::PendingAdd)
        _pendingAddUpdatableObjectList.erase(obj);
    else if (mapUpdatableObject->GetUpdateState() == UpdatableMapObject::UpdateState::Updating)
        _RemoveObjectFromUpdateList(obj);
}

// Used in VisibilityDistanceType::Large and VisibilityDistanceType::Gigantic
void Map::AddWorldObjectToFarVisibleMap(WorldObject* obj)
{
    if (Creature* creature = obj->ToCreature())
    {
        if (!creature->IsInGrid())
            return;

        Cell curr_cell = creature->GetCurrentCell();
        MapGridType* grid = GetMapGrid(curr_cell.GridX(), curr_cell.GridY());
        if (grid)
            grid->AddFarVisibleObject(curr_cell.CellX(), curr_cell.CellY(), creature);
    }
    else if (GameObject* go = obj->ToGameObject())
    {
        if (!go->IsInGrid())
            return;

        Cell curr_cell = go->GetCurrentCell();
        MapGridType* grid = GetMapGrid(curr_cell.GridX(), curr_cell.GridY());
        if (grid)
            grid->AddFarVisibleObject(curr_cell.CellX(), curr_cell.CellY(), go);
    }
}

void Map::RemoveWorldObjectFromFarVisibleMap(WorldObject* obj)
{
    if (Creature* creature = obj->ToCreature())
    {
        Cell curr_cell = creature->GetCurrentCell();
        MapGridType* grid = GetMapGrid(curr_cell.GridX(), curr_cell.GridY());
        if (grid)
            grid->RemoveFarVisibleObject(curr_cell.CellX(), curr_cell.CellY(), creature);
    }
    else if (GameObject* go = obj->ToGameObject())
    {
        Cell curr_cell = go->GetCurrentCell();
        MapGridType* grid = GetMapGrid(curr_cell.GridX(), curr_cell.GridY());
        if (grid)
            grid->RemoveFarVisibleObject(curr_cell.CellX(), curr_cell.CellY(), go);
    }
}

// Used in VisibilityDistanceType::Infinite
void Map::AddWorldObjectToZoneWideVisibleMap(uint32 zoneId, WorldObject* obj)
{
    _zoneWideVisibleWorldObjectsMap[zoneId].insert(obj);
}

void Map::RemoveWorldObjectFromZoneWideVisibleMap(uint32 zoneId, WorldObject* obj)
{
    ZoneWideVisibleWorldObjectsMap::iterator itr = _zoneWideVisibleWorldObjectsMap.find(zoneId);
    if (itr == _zoneWideVisibleWorldObjectsMap.end())
        return;

    itr->second.erase(obj);
}

ZoneWideVisibleWorldObjectsSet const* Map::GetZoneWideVisibleWorldObjectsForZone(uint32 zoneId) const
{
    ZoneWideVisibleWorldObjectsMap::const_iterator itr = _zoneWideVisibleWorldObjectsMap.find(zoneId);
    if (itr == _zoneWideVisibleWorldObjectsMap.end())
        return nullptr;

    return &itr->second;
}

void Map::HandleDelayedVisibility()
{
    if (i_objectsForDelayedVisibility.empty())
        return;
    for (std::unordered_set<Unit*>::iterator itr = i_objectsForDelayedVisibility.begin(); itr != i_objectsForDelayedVisibility.end(); ++itr)
        (*itr)->ExecuteDelayedUnitRelocationEvent();
    i_objectsForDelayedVisibility.clear();
}

struct ResetNotifier
{
    template<class T>inline void resetNotify(GridRefMgr<T>& m)
    {
        for (typename GridRefMgr<T>::iterator iter = m.begin(); iter != m.end(); ++iter)
            iter->GetSource()->ResetAllNotifies();
    }
    template<class T> void Visit(GridRefMgr<T>&) {}
    void Visit(CreatureMapType& m) { resetNotify<Creature>(m);}
    void Visit(PlayerMapType& m) { resetNotify<Player>(m);}
};

void Map::RemovePlayerFromMap(Player* player, bool remove)
{
    UpdatePlayerZoneStats(player->GetZoneId(), MAP_INVALID_ZONE);

    player->GetThreatMgr().RemoveMeFromThreatLists(); // pussywizard: multithreading crashfix

    player->RemoveFromWorld();
    SendRemoveTransports(player);

    if (player->IsInGrid())
        player->RemoveFromGrid();
    else
        ASSERT(remove); //maybe deleted in logoutplayer when player is not in a map

    sScriptMgr->OnPlayerLeaveMap(this, player);
    if (remove)
    {
        DeleteFromWorld(player);
    }
}

void Map::AfterPlayerUnlinkFromMap()
{
}

template<class T>
void Map::RemoveFromMap(T* obj, bool remove)
{
    obj->RemoveFromWorld();

    obj->RemoveFromGrid();

    obj->ResetMap();

    if (remove)
    {
        RemoveObjectFromMapUpdateList(obj);
        DeleteFromWorld(obj);
    }
}

template<>
void Map::RemoveFromMap(Transport* obj, bool remove)
{
    obj->RemoveFromWorld();

    Map::PlayerList const& players = GetPlayers();
    if (!players.IsEmpty())
    {
        UpdateData data;
        obj->BuildOutOfRangeUpdateBlock(&data);
        WorldPacket packet;
        data.BuildPacket(packet);
        // Skip players that are not in world
        // Their client already received the destroy from SendRemoveTransports when leaving this map
        for (Map::PlayerList::const_iterator itr = players.begin(); itr != players.end(); ++itr)
            if (itr->GetSource()->IsInWorld() && itr->GetSource()->GetTransport() != obj)
                itr->GetSource()->SendDirectMessage(&packet);
    }

    if (_transportsUpdateIter != _transports.end())
    {
        TransportsContainer::iterator itr = _transports.find(obj);
        if (itr == _transports.end())
            return;
        if (itr == _transportsUpdateIter)
            ++_transportsUpdateIter;
        _transports.erase(itr);
    }
    else
        _transports.erase(obj);

    obj->ResetMap();

    RemoveObjectFromMapUpdateList(obj);

    if (remove)
    {
        // if option set then object already saved at this moment
        if (!sWorld->getBoolConfig(CONFIG_SAVE_RESPAWN_TIME_IMMEDIATELY))
            obj->SaveRespawnTime();
        DeleteFromWorld(obj);
    }
}

void Map::PlayerRelocation(Player* player, float x, float y, float z, float o)
{
    Cell old_cell(player->GetPositionX(), player->GetPositionY());
    Cell new_cell(x, y);

    if (old_cell.DiffGrid(new_cell) || old_cell.DiffCell(new_cell))
    {
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        if (GetMapGrid(new_cell.GridX(), new_cell.GridY()))
        {
            player->RemoveFromGrid();
            AddToGrid(player, new_cell);
        }
        else
        {
            LogOutOfScopeGridAccess("PlayerRelocation", new_cell.GridX(), new_cell.GridY(), player->GetGUID());
            return;
        }
    }

    player->Relocate(x, y, z, o);
    if (player->IsVehicle())
        player->GetVehicleKit()->RelocatePassengers();
    player->UpdatePositionData();
    player->UpdateObjectVisibility(false);
}

void Map::CreatureRelocation(Creature* creature, float x, float y, float z, float o)
{
    Cell old_cell = creature->GetCurrentCell();
    Cell new_cell(x, y);

    bool const cellChanged = old_cell.DiffGrid(new_cell) || old_cell.DiffCell(new_cell);

    if (cellChanged)
    {
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        AddCreatureToMoveList(creature);
    }
    else
        RemoveCreatureFromMoveList(creature);

    creature->Relocate(x, y, z, o);
    if (creature->IsVehicle())
        creature->GetVehicleKit()->RelocatePassengers();

    // Terrain status (zone / area / floor / liquid) is derived lazily: the getters recompute it on
    // demand, the same as for GameObjects. GetFullTerrainStatusForPosition() is VMAP-heavy and used to
    // run on every spline sub-step, so a wandering creature that nothing is querying now costs no
    // raycast. Re-derive eagerly here only when the result must be exact immediately and nothing is
    // guaranteed to read it:
    //  - the creature changed grid cell;
    //  - it is in combat or evading home (a mob chasing / returning through water must have the
    //    correct swim state at once);
    //  - it is zone-wide visible (world boss / event NPC) - ProcessPositionDataChanged() moves it
    //    between zone visibility maps only on a real derive, so throttling could hide it from players
    //    after it crosses a zone border.
    // For a plain wandering creature, Creature::Update() keeps the swim / fly / hover flags in step
    // with the terrain it moves over.
    if (cellChanged || creature->IsInCombat() || creature->IsInEvadeMode() || creature->IsZoneWideVisible())
    {
        creature->UpdatePositionData();
    }
    else
        creature->SetPositionDataUpdate();

    creature->UpdateObjectVisibility(false);
}

void Map::GameObjectRelocation(GameObject* go, float x, float y, float z, float o)
{
    Cell old_cell = go->GetCurrentCell();
    Cell new_cell(x, y);

    if (old_cell.DiffGrid(new_cell) || old_cell.DiffCell(new_cell))
    {
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        AddGameObjectToMoveList(go);
    }
    else
        RemoveGameObjectFromMoveList(go);

    go->Relocate(x, y, z, o);
    go->UpdateModelPosition();
    go->SetPositionDataUpdate();
    go->UpdateObjectVisibility(false);
}

void Map::DynamicObjectRelocation(DynamicObject* dynObj, float x, float y, float z, float o)
{
    Cell old_cell = dynObj->GetCurrentCell();
    Cell new_cell(x, y);

    if (old_cell.DiffGrid(new_cell) || old_cell.DiffCell(new_cell))
    {
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        AddDynamicObjectToMoveList(dynObj);
    }
    else
        RemoveDynamicObjectFromMoveList(dynObj);

    dynObj->Relocate(x, y, z, o);
    dynObj->SetPositionDataUpdate();
    dynObj->UpdateObjectVisibility(false);
}

void Map::AddCreatureToMoveList(Creature* c)
{
    if (c->_moveState == MAP_OBJECT_CELL_MOVE_NONE)
        _creaturesToMove.push_back(c);
    c->_moveState = MAP_OBJECT_CELL_MOVE_ACTIVE;
}

void Map::RemoveCreatureFromMoveList(Creature* c)
{
    if (c->_moveState == MAP_OBJECT_CELL_MOVE_ACTIVE)
        c->_moveState = MAP_OBJECT_CELL_MOVE_INACTIVE;
}

void Map::AddGameObjectToMoveList(GameObject* go)
{
    if (go->_moveState == MAP_OBJECT_CELL_MOVE_NONE)
        _gameObjectsToMove.push_back(go);
    go->_moveState = MAP_OBJECT_CELL_MOVE_ACTIVE;
}

void Map::RemoveGameObjectFromMoveList(GameObject* go)
{
    if (go->_moveState == MAP_OBJECT_CELL_MOVE_ACTIVE)
        go->_moveState = MAP_OBJECT_CELL_MOVE_INACTIVE;
}

void Map::AddDynamicObjectToMoveList(DynamicObject* dynObj)
{
    if (dynObj->_moveState == MAP_OBJECT_CELL_MOVE_NONE)
        _dynamicObjectsToMove.push_back(dynObj);
    dynObj->_moveState = MAP_OBJECT_CELL_MOVE_ACTIVE;
}

void Map::RemoveDynamicObjectFromMoveList(DynamicObject* dynObj)
{
    if (dynObj->_moveState == MAP_OBJECT_CELL_MOVE_ACTIVE)
        dynObj->_moveState = MAP_OBJECT_CELL_MOVE_INACTIVE;
}

void Map::MoveAllCreaturesInMoveList()
{
    for (std::vector<Creature*>::iterator itr = _creaturesToMove.begin(); itr != _creaturesToMove.end(); ++itr)
    {
        Creature* c = *itr;
        if (c->FindMap() != this)
            continue;

        if (c->_moveState != MAP_OBJECT_CELL_MOVE_ACTIVE)
        {
            c->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
            continue;
        }

        c->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
        if (!c->IsInWorld())
            continue;

        Cell const& old_cell = c->GetCurrentCell();
        Cell new_cell(c->GetPositionX(), c->GetPositionY());
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        if (!GetMapGrid(new_cell.GridX(), new_cell.GridY()))
        {
            LogOutOfScopeGridAccess("MoveAllCreaturesInMoveList", new_cell.GridX(), new_cell.GridY(), c->GetGUID());
            continue;
        }

        if (c->IsFarVisible())
        {
            // Removes via GetCurrentCell, added back in AddToGrid
            RemoveWorldObjectFromFarVisibleMap(c);
        }

        c->RemoveFromGrid();
        AddToGrid(c, new_cell);
    }
    _creaturesToMove.clear();
}

void Map::MoveAllGameObjectsInMoveList()
{
    for (std::vector<GameObject*>::iterator itr = _gameObjectsToMove.begin(); itr != _gameObjectsToMove.end(); ++itr)
    {
        GameObject* go = *itr;
        if (go->FindMap() != this)
            continue;

        if (go->_moveState != MAP_OBJECT_CELL_MOVE_ACTIVE)
        {
            go->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
            continue;
        }

        go->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
        if (!go->IsInWorld())
            continue;

        Cell const& old_cell = go->GetCurrentCell();
        Cell new_cell(go->GetPositionX(), go->GetPositionY());
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        if (!GetMapGrid(new_cell.GridX(), new_cell.GridY()))
        {
            LogOutOfScopeGridAccess("MoveAllGameObjectsInMoveList", new_cell.GridX(), new_cell.GridY(), go->GetGUID());
            continue;
        }

        if (go->IsFarVisible())
        {
            // Removes via GetCurrentCell, added back in AddToGrid
            RemoveWorldObjectFromFarVisibleMap(go);
        }

        go->RemoveFromGrid();
        AddToGrid(go, new_cell);
    }
    _gameObjectsToMove.clear();
}

void Map::MoveAllDynamicObjectsInMoveList()
{
    for (std::vector<DynamicObject*>::iterator itr = _dynamicObjectsToMove.begin(); itr != _dynamicObjectsToMove.end(); ++itr)
    {
        DynamicObject* dynObj = *itr;
        if (dynObj->FindMap() != this)
            continue;

        if (dynObj->_moveState != MAP_OBJECT_CELL_MOVE_ACTIVE)
        {
            dynObj->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
            continue;
        }

        dynObj->_moveState = MAP_OBJECT_CELL_MOVE_NONE;
        if (!dynObj->IsInWorld())
            continue;

        Cell const& old_cell = dynObj->GetCurrentCell();
        Cell new_cell(dynObj->GetPositionX(), dynObj->GetPositionY());
        if (old_cell.DiffGrid(new_cell))
            EnsureGridLoaded(new_cell);

        if (!GetMapGrid(new_cell.GridX(), new_cell.GridY()))
        {
            LogOutOfScopeGridAccess("MoveAllDynamicObjectsInMoveList", new_cell.GridX(), new_cell.GridY(), dynObj->GetGUID());
            continue;
        }

        dynObj->RemoveFromGrid();
        AddToGrid(dynObj, new_cell);
    }
    _dynamicObjectsToMove.clear();
}

bool Map::UnloadGrid(MapGridType& grid)
{
    _mapGridManager.UnloadGrid(grid.GetX(), grid.GetY());

    ASSERT(i_objectsToRemove.empty());
    LOG_DEBUG("maps", "Unloading grid[{}, {}] for map {} finished", grid.GetX(), grid.GetY(), GetId());
    return true;
}

void Map::RemoveAllPlayers()
{
    if (HavePlayers())
    {
        for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
        {
            Player* player = itr->GetSource();
            if (!player->IsBeingTeleportedFar())
            {
                // this is happening for bg
                LOG_ERROR("maps", "Map::UnloadAll: player {} is still in map {} during unload, this should not happen!", player->GetName(), GetId());
                player->TeleportTo(player->m_homebindMapId, player->m_homebindX, player->m_homebindY, player->m_homebindZ, player->GetOrientation());
            }
        }
    }
}

void Map::UnloadAll()
{
    if (_asyncPathResults)
        _asyncPathResults->Close();

    // clear all delayed moves, useless anyway do this moves before map unload.
    _creaturesToMove.clear();
    _gameObjectsToMove.clear();
    _dynamicObjectsToMove.clear();

    for (GridRefMgr<MapGridType>::iterator i = GridRefMgr<MapGridType>::begin(); i != GridRefMgr<MapGridType>::end();)
    {
        MapGridType* grid = i->GetSource();
        ++i;
        if (grid)
        {
            _mapGridManager.UnloadGrid(grid->GetX(), grid->GetY(), true);
            ASSERT(i_objectsToRemove.empty());
        }
    }

    // pussywizard: crashfix, some npc can be left on transport (not a default passenger)
    if (!AllTransportsEmpty())
        AllTransportsRemovePassengers();

    for (TransportsContainer::iterator itr = _transports.begin(); itr != _transports.end();)
    {
        Transport* transport = *itr;
        ++itr;

        RemoveFromMap<Transport>(transport, true);
    }

    _transports.clear();

    for (auto& cellCorpsePair : _corpsesByGrid)
    {
        for (Corpse* corpse : cellCorpsePair.second)
        {
            corpse->RemoveFromWorld();
            corpse->ResetMap();
            delete corpse;
        }
    }

    _corpsesByGrid.clear();
    _corpsesByPlayer.clear();
    _corpseBones.clear();

    _spatialHash.Clear();
    _hotEntityTable.Clear();
    _maxEntityExtent = 32.0f;
}

std::shared_ptr<GridTerrainData> Map::GetGridTerrainDataSharedPtr(GridCoord const& gridCoord)
{
    MapGridType* grid = _mapGridManager.GetGrid(gridCoord.x_coord, gridCoord.y_coord);
    if (!grid)
        return {};

    return grid->GetTerrainDataSharedPtr();
}

GridTerrainData* Map::GetGridTerrainData(GridCoord const& gridCoord)
{
    if (!MapGridManager::IsValidGridCoordinates(gridCoord.x_coord, gridCoord.y_coord))
        return nullptr;

    // ensure GridMap is created
    EnsureGridCreated(gridCoord);
    MapGridType* grid = _mapGridManager.GetGrid(gridCoord.x_coord, gridCoord.y_coord);
    if (!grid)
        return nullptr;

    return grid->GetTerrainData();
}

GridTerrainData* Map::GetGridTerrainData(float x, float y)
{
    GridCoord const gridCoord = Acore::ComputeGridCoord(x, y);
    return GetGridTerrainData(gridCoord);
}

float Map::GetWaterOrGroundLevel(uint32 phasemask, float x, float y, float z, float* ground /*= nullptr*/, bool /*swim = false*/, float collisionHeight) const
{
    // we need ground level (including grid height version) for proper return water level in point
    float ground_z = GetHeight(phasemask, x, y, z + Z_OFFSET_FIND_HEIGHT, true, 50.0f);
    if (ground)
        *ground = ground_z;

    LiquidData const& liquidData = const_cast<Map*>(this)->GetLiquidData(phasemask, x, y, ground_z, collisionHeight, {});
    switch (liquidData.Status)
    {
        case LIQUID_MAP_ABOVE_WATER:
            return std::max<float>(liquidData.Level, ground_z);
        case LIQUID_MAP_NO_WATER:
            return ground_z;
        default:
            return liquidData.Level;
    }

    return VMAP_INVALID_HEIGHT_VALUE;
}

Transport* Map::GetTransportForPos(uint32 phase, float x, float y, float z, WorldObject* worldobject)
{
    G3D::Vector3 v(x, y, z + 2.0f);
    G3D::Ray r(v, G3D::Vector3(0, 0, -1));
    for (TransportsContainer::const_iterator itr = _transports.begin(); itr != _transports.end(); ++itr)
        if ((*itr)->IsInWorld() && (*itr)->GetExactDistSq(x, y, z) < 75.0f * 75.0f && (*itr)->m_model)
        {
            float dist = 30.0f;
            bool hit = (*itr)->m_model->intersectRay(r, dist, false, phase, VMAP::ModelIgnoreFlags::Nothing);
            if (hit)
                return *itr;
        }

    if (worldobject)
        if (GameObject* staticTrans = worldobject->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_TRANSPORT, 75.0f))
            if (staticTrans->m_model)
            {
                float dist = 10.0f;
                bool hit = staticTrans->m_model->intersectRay(r, dist, false, phase, VMAP::ModelIgnoreFlags::Nothing);
                if (hit)
                    if (GetHeight(phase, x, y, z, true, 30.0f) < (v.z - dist + 1.0f))
                        return staticTrans->ToTransport();
            }

    return nullptr;
}

float Map::GetHeight(float x, float y, float z, bool checkVMap /*= true*/, float maxSearchDist /*= DEFAULT_HEIGHT_SEARCH*/) const
{
    // find raw .map surface under Z coordinates
    float mapHeight = VMAP_INVALID_HEIGHT_VALUE;
    float gridHeight = GetGridHeight(x, y);
    if (G3D::fuzzyGe(z, gridHeight - GROUND_HEIGHT_TOLERANCE))
        mapHeight = gridHeight;

    float vmapHeight = VMAP_INVALID_HEIGHT_VALUE;
    if (checkVMap)
        vmapHeight = _mapCollisionData.GetStaticTree().getHeight(x, y, z, maxSearchDist); // look from a bit higher pos to find the floor

    // mapHeight set for any above raw ground Z or <= INVALID_HEIGHT
    // vmapheight set for any under Z value or <= INVALID_HEIGHT
    if (vmapHeight > INVALID_HEIGHT)
    {
        if (mapHeight > INVALID_HEIGHT)
        {
            // we have mapheight and vmapheight and must select more appropriate

            // we are already under the surface or vmap height above map heigt
            // or if the distance of the vmap height is less the land height distance
            if (vmapHeight > mapHeight || std::fabs(mapHeight - z) > std::fabs(vmapHeight - z))
                return vmapHeight;
            else
                return mapHeight;                           // better use .map surface height
        }
        else
            return vmapHeight;                              // we have only vmapHeight (if have)
    }

    return mapHeight;                               // explicitly use map data
}

float Map::GetGridHeight(float x, float y) const
{
    if (GridTerrainData* gmap = const_cast<Map*>(this)->GetGridTerrainData(x, y))
        return gmap->getHeight(x, y);

    return INVALID_HEIGHT;
}

float Map::GetMinHeight(float x, float y) const
{
    if (GridTerrainData const* grid = const_cast<Map*>(this)->GetGridTerrainData(x, y))
        return grid->getMinHeight(x, y);

    return MIN_HEIGHT;
}

static inline bool IsInWMOInterior(uint32 mogpFlags)
{
    return (mogpFlags & 0x2000) != 0;
}

bool Map::GetAreaInfo(uint32 phaseMask, float x, float y, float z, uint32& flags, int32& adtId, int32& rootId, int32& groupId) const
{
    float check_z = z;
    VMAP::AreaAndLiquidData vdata;
    VMAP::AreaAndLiquidData ddata;

    bool hasVmapAreaInfo = _mapCollisionData.GetStaticTree().GetAreaAndLiquidData(x, y, z, {}, vdata) && vdata.areaInfo.has_value();
    bool hasDynamicAreaInfo = _mapCollisionData.GetDynamicTree().GetAreaAndLiquidData(x, y, z, phaseMask, {}, ddata) && ddata.areaInfo.has_value();
    auto useVmap = [&] { check_z = vdata.floorZ; groupId = vdata.areaInfo->groupId; adtId = vdata.areaInfo->adtId; rootId = vdata.areaInfo->rootId; flags = vdata.areaInfo->mogpFlags; };
    auto useDyn = [&] { check_z = ddata.floorZ; groupId = ddata.areaInfo->groupId; adtId = ddata.areaInfo->adtId; rootId = ddata.areaInfo->rootId; flags = ddata.areaInfo->mogpFlags; };
    if (hasVmapAreaInfo)
    {
        if (hasDynamicAreaInfo && ddata.floorZ > vdata.floorZ)
            useDyn();
        else
            useVmap();
    }
    else if (hasDynamicAreaInfo)
    {
        useDyn();
    }

    if (hasVmapAreaInfo || hasDynamicAreaInfo)
    {
        // check if there's terrain between player height and object height
        if (GridTerrainData* gmap = const_cast<Map*>(this)->GetGridTerrainData(x, y))
        {
            float mapHeight = gmap->getHeight(x, y);
            // z + 2.0f condition taken from GetHeight(), not sure if it's such a great choice...
            if (z + 2.0f > mapHeight && mapHeight > check_z)
                return false;
        }

        return true;
    }

    return false;
}

uint32 Map::GetAreaId(uint32 phaseMask, float x, float y, float z) const
{
    uint32 mogpFlags;
    int32 adtId, rootId, groupId;
    float vmapZ = z;
    bool hasVmapArea = GetAreaInfo(phaseMask, x, y, vmapZ, mogpFlags, adtId, rootId, groupId);

    uint32 gridAreaId    = 0;
    float  gridMapHeight = INVALID_HEIGHT;
    if (GridTerrainData* gmap = const_cast<Map*>(this)->GetGridTerrainData(x, y))
    {
        gridAreaId    = gmap->getArea(x, y);
        gridMapHeight = gmap->getHeight(x, y);
    }

    uint16 areaId = 0;

    // floor is the height we are closer to (but only if above)
    if (hasVmapArea && G3D::fuzzyGe(z, vmapZ - GROUND_HEIGHT_TOLERANCE) && (G3D::fuzzyLt(z, gridMapHeight - GROUND_HEIGHT_TOLERANCE) || vmapZ > gridMapHeight))
    {
        // wmo found
        if (WMOAreaTableEntry const* wmoEntry = GetWMOAreaTableEntryByTripple(rootId, adtId, groupId))
            areaId = wmoEntry->areaId;

        if (!areaId)
            areaId = gridAreaId;
    }
    else
        areaId = gridAreaId;

    if (!areaId)
        areaId = i_mapEntry->linked_zone;

    return areaId;
}

uint32 Map::GetZoneId(uint32 phaseMask, float x, float y, float z) const
{
    uint32 areaId = GetAreaId(phaseMask, x, y, z);
    if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaId))
        if (area->zone)
            return area->zone;

    return areaId;
}

void Map::GetZoneAndAreaId(uint32 phaseMask, uint32& zoneid, uint32& areaid, float x, float y, float z) const
{
    areaid = zoneid = GetAreaId(phaseMask, x, y, z);
    if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(areaid))
        if (area->zone)
            zoneid = area->zone;
}

LiquidData const Map::GetLiquidData(uint32 phaseMask, float x, float y, float z, float collisionHeight, Optional<uint8> ReqLiquidType)
{
   LiquidData liquidData;
   liquidData.Status = LIQUID_MAP_NO_WATER;

    VMAP::AreaAndLiquidData vmapData;
    bool useGridLiquid = true;
    if (_mapCollisionData.GetStaticTree().GetAreaAndLiquidData(x, y, z, ReqLiquidType, vmapData) && vmapData.liquidInfo)
    {
        useGridLiquid = !vmapData.areaInfo || !IsInWMOInterior(vmapData.areaInfo->mogpFlags);
        LOG_DEBUG("maps", "GetLiquidStatus(): vmap liquid level: {} ground: {} type: {}", vmapData.liquidInfo->level, vmapData.floorZ, vmapData.liquidInfo->type);
        // Check water level and ground level
        if (vmapData.liquidInfo->level > vmapData.floorZ && G3D::fuzzyGe(z, vmapData.floorZ - GROUND_HEIGHT_TOLERANCE))
        {
            // hardcoded in client like this
            if (GetId() == MAP_OUTLAND && vmapData.liquidInfo->type == 2)
                vmapData.liquidInfo->type = 15;

            uint32 liquidFlagType = 0;
            if (LiquidTypeEntry const* liq = sLiquidTypeStore.LookupEntry(vmapData.liquidInfo->type))
                liquidFlagType = liq->Type;

            if (vmapData.liquidInfo->type && vmapData.liquidInfo->type < 21)
            {
                if (AreaTableEntry const* area = sAreaTableStore.LookupEntry(GetAreaId(phaseMask, x, y, z)))
                {
                    uint32 overrideLiquid = area->LiquidTypeOverride[liquidFlagType];
                    if (!overrideLiquid && area->zone)
                    {
                        area = sAreaTableStore.LookupEntry(area->zone);
                        if (area)
                            overrideLiquid = area->LiquidTypeOverride[liquidFlagType];
                    }

                    if (LiquidTypeEntry const* liq = sLiquidTypeStore.LookupEntry(overrideLiquid))
                    {
                        vmapData.liquidInfo->type = overrideLiquid;
                        liquidFlagType = liq->Type;
                    }
                }
            }

            liquidData.Level = vmapData.liquidInfo->level;
            liquidData.DepthLevel = vmapData.floorZ;
            liquidData.Entry = vmapData.liquidInfo->type;
            liquidData.Flags = 1 << liquidFlagType;
        }

        float delta = vmapData.liquidInfo->level - z;

        // Get position delta
        if (delta > collisionHeight)
            liquidData.Status = LIQUID_MAP_UNDER_WATER;
        else if (delta > 0.0f)
            liquidData.Status = LIQUID_MAP_IN_WATER;
        else if (delta > -0.1f)
            liquidData.Status = LIQUID_MAP_WATER_WALK;
        else
            liquidData.Status = LIQUID_MAP_ABOVE_WATER;
    }

    if (useGridLiquid)
    {
        if (GridTerrainData* gmap = const_cast<Map*>(this)->GetGridTerrainData(x, y))
        {
            LiquidData const& map_data = gmap->GetLiquidData(x, y, z, collisionHeight, ReqLiquidType);
            // Not override LIQUID_MAP_ABOVE_WATER with LIQUID_MAP_NO_WATER:
            if (map_data.Status != LIQUID_MAP_NO_WATER && (map_data.Level > vmapData.floorZ))
            {
                // hardcoded in client like this
                uint32 liquidEntry = map_data.Entry;
                if (GetId() == MAP_OUTLAND && liquidEntry == 2)
                    liquidEntry = 15;

                liquidData = map_data;
                liquidData.Entry = liquidEntry;
            }
        }
    }

   return liquidData;
}

void Map::GetFullTerrainStatusForPosition(uint32 phaseMask, float x, float y, float z, float collisionHeight, PositionFullTerrainStatus& data, Optional<uint8> reqLiquidType)
{
    GridTerrainData* gmap = GetGridTerrainData(x, y);

    VMAP::AreaAndLiquidData vmapData;
    VMAP::AreaAndLiquidData dynData;
    VMAP::AreaAndLiquidData* wmoData = nullptr;
    _mapCollisionData.GetStaticTree().GetAreaAndLiquidData(x, y, z, reqLiquidType, vmapData);
    _mapCollisionData.GetDynamicTree().GetAreaAndLiquidData(x, y, z, phaseMask, reqLiquidType, dynData);

    uint32 gridAreaId = 0;
    float gridMapHeight = INVALID_HEIGHT;
    if (gmap)
    {
        gridAreaId = gmap->getArea(x, y);
        gridMapHeight = gmap->getHeight(x, y);
    }

    bool useGridLiquid = true;

    // floor is the height we are closer to (but only if above)
    data.floorZ = VMAP_INVALID_HEIGHT;
    if (gridMapHeight > INVALID_HEIGHT && G3D::fuzzyGe(z, gridMapHeight - GROUND_HEIGHT_TOLERANCE))
        data.floorZ = gridMapHeight;

    if (vmapData.floorZ > VMAP_INVALID_HEIGHT && G3D::fuzzyGe(z, vmapData.floorZ - GROUND_HEIGHT_TOLERANCE) &&
        (G3D::fuzzyLt(z, gridMapHeight - GROUND_HEIGHT_TOLERANCE) || vmapData.floorZ > gridMapHeight))
    {
        data.floorZ = vmapData.floorZ;
        wmoData = &vmapData;
    }

    // NOTE: Objects will not detect a case when a wmo providing area/liquid despawns from under them
    // but this is fine as these kind of objects are not meant to be spawned and despawned a lot
    // example: Lich King platform
    if (dynData.floorZ > VMAP_INVALID_HEIGHT && G3D::fuzzyGe(z, dynData.floorZ - GROUND_HEIGHT_TOLERANCE) &&
        (G3D::fuzzyLt(z, gridMapHeight - GROUND_HEIGHT_TOLERANCE) || dynData.floorZ > gridMapHeight) &&
        (G3D::fuzzyLt(z, vmapData.floorZ - GROUND_HEIGHT_TOLERANCE) || dynData.floorZ > vmapData.floorZ))
    {
        data.floorZ = dynData.floorZ;
        wmoData = &dynData;
    }

    if (wmoData)
    {
        if (wmoData->areaInfo)
        {
            // wmo found
            WMOAreaTableEntry const* wmoEntry = GetWMOAreaTableEntryByTripple(wmoData->areaInfo->rootId, wmoData->areaInfo->adtId, wmoData->areaInfo->groupId);
            data.outdoors = (wmoData->areaInfo->mogpFlags & 0x8) != 0;
            if (wmoEntry)
            {
                data.areaId = wmoEntry->areaId;
                if (wmoEntry->Flags & 4)
                    data.outdoors = true;
                else if (wmoEntry->Flags & 2)
                    data.outdoors = false;
            }

            if (!data.areaId)
                data.areaId = gridAreaId;

            useGridLiquid = !IsInWMOInterior(wmoData->areaInfo->mogpFlags);
        }
    }
    else
    {
        data.outdoors = true;
        data.areaId = gridAreaId;
        if (AreaTableEntry const* areaEntry = sAreaTableStore.LookupEntry(data.areaId))
            data.outdoors = (areaEntry->flags & (AREA_FLAG_INSIDE | AREA_FLAG_OUTSIDE)) != AREA_FLAG_INSIDE;
    }

    if (!data.areaId)
        data.areaId = i_mapEntry->linked_zone;

    AreaTableEntry const* areaEntry = sAreaTableStore.LookupEntry(data.areaId);

    // liquid processing
    if (wmoData && wmoData->liquidInfo && wmoData->liquidInfo->level > wmoData->floorZ)
    {
        uint32 liquidType = wmoData->liquidInfo->type;
        if (GetId() == MAP_OUTLAND && liquidType == 2) // gotta love blizzard hacks
            liquidType = 15;

        uint32 liquidFlagType = 0;
        if (LiquidTypeEntry const* liquidData = sLiquidTypeStore.LookupEntry(liquidType))
            liquidFlagType = liquidData->Type;

        if (liquidType && liquidType < 21 && areaEntry)
        {
            uint32 overrideLiquid = areaEntry->LiquidTypeOverride[liquidFlagType];
            if (!overrideLiquid && areaEntry->zone)
            {
                AreaTableEntry const* zoneEntry = sAreaTableStore.LookupEntry(areaEntry->zone);
                if (zoneEntry)
                    overrideLiquid = zoneEntry->LiquidTypeOverride[liquidFlagType];
            }

            if (LiquidTypeEntry const* overrideData = sLiquidTypeStore.LookupEntry(overrideLiquid))
            {
                liquidType = overrideLiquid;
                liquidFlagType = overrideData->Type;
            }
        }

        data.liquidInfo.Level = wmoData->liquidInfo->level;
        data.liquidInfo.DepthLevel = wmoData->floorZ;
        data.liquidInfo.Entry = liquidType;
        data.liquidInfo.Flags = 1 << liquidFlagType;

        // Get position delta
        float delta = wmoData->liquidInfo->level - z;

        if (delta > collisionHeight)
            data.liquidInfo.Status = LIQUID_MAP_UNDER_WATER;
        else if (delta > 0.0f)
            data.liquidInfo.Status = LIQUID_MAP_IN_WATER;
        else if (delta > -0.1f)
            data.liquidInfo.Status = LIQUID_MAP_WATER_WALK;
        else
            data.liquidInfo.Status = LIQUID_MAP_ABOVE_WATER;
    }

    // look up liquid data from grid map
    if (gmap && useGridLiquid)
    {
        LiquidData const& gridLiquidData = gmap->GetLiquidData(x, y, z, collisionHeight, reqLiquidType);
        if (gridLiquidData.Status != LIQUID_MAP_NO_WATER && (!wmoData || gridLiquidData.Level > wmoData->floorZ))
        {
            uint32 liquidEntry = gridLiquidData.Entry;
            if (GetId() == MAP_OUTLAND && liquidEntry == 2)
                liquidEntry = 15;

            data.liquidInfo = gridLiquidData;
            data.liquidInfo.Entry = liquidEntry;
        }
    }
}

float Map::GetWaterLevel(float x, float y) const
{
    if (GridTerrainData* gmap = const_cast<Map*>(this)->GetGridTerrainData(x, y))
        return gmap->getLiquidLevel(x, y);

    return INVALID_HEIGHT;
}

bool Map::isInLineOfSight(float x1, float y1, float z1, float x2, float y2, float z2, uint32 phasemask, LineOfSightChecks checks, VMAP::ModelIgnoreFlags ignoreFlags) const
{
    if (!sWorld->getBoolConfig(CONFIG_VMAP_BLIZZLIKE_PVP_LOS))
    {
        if (IsBattlegroundOrArena())
        {
            ignoreFlags = VMAP::ModelIgnoreFlags::Nothing;
        }
    }

    if (!sWorld->getBoolConfig(CONFIG_VMAP_BLIZZLIKE_LOS_OPEN_WORLD))
    {
        if (IsWorldMap())
        {
            ignoreFlags = VMAP::ModelIgnoreFlags::Nothing;
        }
    }

    if ((checks & LINEOFSIGHT_CHECK_VMAP) && !_mapCollisionData.GetStaticTree().isInLineOfSight(x1, y1, z1, x2, y2, z2, ignoreFlags))
    {
        return false;
    }

    if (sWorld->getBoolConfig(CONFIG_CHECK_GOBJECT_LOS) && (checks & LINEOFSIGHT_CHECK_GOBJECT_ALL))
    {
        ignoreFlags = VMAP::ModelIgnoreFlags::Nothing;
        if (!(checks & LINEOFSIGHT_CHECK_GOBJECT_M2))
        {
            ignoreFlags = VMAP::ModelIgnoreFlags::M2;
        }

        if (!_mapCollisionData.GetDynamicTree().isInLineOfSight(x1, y1, z1, x2, y2, z2, phasemask, ignoreFlags))
        {
            return false;
        }
    }

    return true;
}

float Map::GetHeight(uint32 phasemask, float x, float y, float z, bool vmap/*=true*/, float maxSearchDist /*= DEFAULT_HEIGHT_SEARCH*/) const
{
    float h1, h2;
    h1 = GetHeight(x, y, z, vmap, maxSearchDist);
    h2 = _mapCollisionData.GetDynamicTree().getHeight(x, y, z, maxSearchDist, phasemask);
    return std::max<float>(h1, h2);
}

bool Map::IsInWater(uint32 phaseMask, float x, float y, float pZ, float collisionHeight) const
{
    LiquidData const& liquidData = const_cast<Map*>(this)->GetLiquidData(phaseMask, x, y, pZ, collisionHeight, {});
    return (liquidData.Status & MAP_LIQUID_STATUS_SWIMMING) != 0;
}

bool Map::IsUnderWater(uint32 phaseMask, float x, float y, float z, float collisionHeight) const
{
    LiquidData const& liquidData = const_cast<Map*>(this)->GetLiquidData(phaseMask, x, y, z, collisionHeight, MAP_LIQUID_TYPE_WATER | MAP_LIQUID_TYPE_OCEAN);
    return liquidData.Status == LIQUID_MAP_UNDER_WATER;
}

bool Map::HasEnoughWater(WorldObject const* searcher, float x, float y, float z) const
{
    LiquidData const& liquidData = const_cast<Map*>(this)->GetLiquidData(
        searcher->GetPhaseMask(), x, y, z, searcher->GetCollisionHeight(), MAP_ALL_LIQUIDS);

    if ((liquidData.Status & MAP_LIQUID_STATUS_SWIMMING) == 0)
        return false;

    float minHeightInWater = searcher->GetMinHeightInWater();
    return liquidData.Level > INVALID_HEIGHT &&
           liquidData.Level > liquidData.DepthLevel &&
           liquidData.Level - liquidData.DepthLevel >= minHeightInWater;
}

char const* Map::GetMapName() const
{
    return i_mapEntry ? i_mapEntry->name[sWorld->GetDefaultDbcLocale()] : "UNNAMEDMAP\x0";
}

void Map::SendInitSelf(Player* player)
{
    LOG_DEBUG("maps", "Creating player data for himself {}", player->GetGUID().ToString());

    WorldPacket packet;
    UpdateData data;

    // attach to player data current transport data
    if (Transport* transport = player->GetTransport())
        transport->BuildCreateUpdateBlockForPlayer(&data, player);

    // build data for self presence in world at own client (one time for map)
    player->BuildCreateUpdateBlockForPlayer(&data, player);

    // build and send self update packet before sending to player his own auras
    data.BuildPacket(packet);
    player->SendDirectMessage(&packet);

    // send to player his own auras (this is needed here for timely initialization of some fields on client)
    player->GetAurasForTarget(player, true);

    // clean buffers for further work
    packet.clear();
    data.Clear();

    // build other passengers at transport also (they always visible and marked as visible and will not send at visibility update at add to map
    if (Transport* transport = player->GetTransport())
        for (Transport::PassengerSet::const_iterator itr = transport->GetPassengers().begin(); itr != transport->GetPassengers().end(); ++itr)
            if (player != (*itr) && player->HaveAtClient(*itr))
                (*itr)->BuildCreateUpdateBlockForPlayer(&data, player);

    data.BuildPacket(packet);
    player->SendDirectMessage(&packet);
}

void Map::UpdateExpiredCorpses(uint32 const diff)
{
    _corpseUpdateTimer.Update(diff);
    if (!_corpseUpdateTimer.Passed())
        return;

    RemoveOldCorpses();

    _corpseUpdateTimer.Reset();
}

void Map::SendInitTransports(Player* player)
{
    if (_transports.empty())
        return;

    // Hack to send out transports
    UpdateData transData;
    for (TransportsContainer::const_iterator itr = _transports.begin(); itr != _transports.end(); ++itr)
        if (*itr != player->GetTransport() && (!sToCloud9Sidecar->ClusterModeEnabled() || player->InSamePhase(*itr)))
            (*itr)->BuildCreateUpdateBlockForPlayer(&transData, player);

    if (!transData.HasData())
        return;

    WorldPacket packet;
    transData.BuildPacket(packet);
    player->SendDirectMessage(&packet);
}

void Map::SendRemoveTransports(Player* player)
{
    if (_transports.empty())
        return;

    // Hack to send out transports
    UpdateData transData;
    for (TransportsContainer::const_iterator itr = _transports.begin(); itr != _transports.end(); ++itr)
        if (*itr != player->GetTransport())
            (*itr)->BuildOutOfRangeUpdateBlock(&transData);

    if (!transData.HasData())
        return;

    WorldPacket packet;
    transData.BuildPacket(packet);
    player->SendDirectMessage(&packet);
}

void Map::SendObjectUpdates()
{
    _updateArena.Reset();
    ScopedStageTimer updateTimer(_tickProfile, TickStage::MapSendObjectUpdates, IsTickProfilerEnabled());

    UpdateDataMapType update_players;

    while (!_updateObjects.empty())
    {
        Object* obj = *_updateObjects.begin();
        ASSERT(obj->IsInWorld());

        _updateObjects.erase(_updateObjects.begin());

        if (Unit* unit = obj->ToUnit())
            unit->BuildValuesUpdateForObservers(update_players, _updateArena);
        else
            obj->BuildUpdate(update_players);
    }

    WorldPacket packet;                                     // here we allocate a std::vector with a size of 0x10000
    for (UpdateDataMapType::iterator iter = update_players.begin(); iter != update_players.end(); ++iter)
    {
        if (!sScriptMgr->CanSendObjectUpdatesToPlayer(this, iter->first))
        {
            iter->second.Clear();
            continue;
        }

        iter->second.BuildPacket(packet);
        iter->first->SendDirectMessage(&packet);
        packet.clear();                                     // clean the string
    }
}

void Map::RecordPathSpentUs(uint64 elapsedUs)
{
    _pathSpentUsThisTick += elapsedUs;
    if (IsTickProfilerEnabled())
        _tickProfile.Record(TickStage::MapPathfindingSync, elapsedUs);
}

uint64 Map::EnqueueAsyncPath(AsyncPathRequest&& request)
{
    if (!_asyncPathResults || _asyncPathResults->IsClosed() || !sAsyncPathingPool->IsRunning())
        return 0;

    if (!request.ResultQueue)
        request.ResultQueue = _asyncPathResults;

    if (!request.NavMesh)
        request.NavMesh = _mapCollisionData.GetMMapNavMeshSharedPtr();

    if (!request.NavMesh)
        return 0;

    if (!request.NavMeshLock && !_mapCollisionData.IsSealed())
        request.NavMeshLock = _mapCollisionData.GetMMapNavMeshLock();

    if (request.RequestId == 0)
        request.RequestId = sAsyncPathingPool->NextRequestId();

    uint64 const requestId = request.RequestId;
    if (!sAsyncPathingPool->Enqueue(std::move(request)))
        return 0;

    return requestId;
}

void Map::DrainAsyncPathResults()
{
    if (!_asyncPathResults)
        return;

    bool const profileEnabled = IsTickProfilerEnabled();
    ScopedStageTimer drainTimer(_tickProfile, TickStage::MapPathfindingAsyncDrain, profileEnabled);

    while (std::unique_ptr<AsyncPathResult> res = _asyncPathResults->Pop())
    {
        if (profileEnabled)
        {
            _tickProfile.Record(TickStage::PathAsyncQueueWait, res->QueueWaitUs);
            _tickProfile.Record(TickStage::PathAsyncSolve, res->SolveUs);
        }

        Unit* unit = nullptr;
        if (res->RequesterGuid.IsPlayer())
        {
            Player* player = ObjectAccessor::FindPlayer(res->RequesterGuid);
            if (player && player->FindMap() == this)
                unit = player;
        }
        else if (res->RequesterGuid.IsAnyTypeCreature())
            unit = GetCreature(res->RequesterGuid);

        if (!unit || !unit->IsInWorld() || !unit->IsAlive())
            continue;

        MotionMaster* motionMaster = unit->GetMotionMaster();
        if (!motionMaster || motionMaster->empty())
            continue;

        MovementGenerator* top = motionMaster->top();
        if (!top)
            continue;

        MovementGeneratorType const topType = top->GetMovementGeneratorType();
        if (topType != RANDOM_MOTION_TYPE && unit->IsCreature())
        {
            if (MovementGenerator* idleGen = motionMaster->GetMotionSlot(MOTION_SLOT_IDLE))
            {
                if (idleGen->GetMovementGeneratorType() == RANDOM_MOTION_TYPE)
                {
                    auto* randomGen = static_cast<RandomMovementGenerator<Creature>*>(idleGen);
                    if (randomGen->GetPendingPathRequestId() == res->RequestId)
                    {
                        randomGen->ClearPendingPathRequestId();
                        continue;
                    }
                }
            }
        }

        switch (topType)
        {
            case CHASE_MOTION_TYPE:
                if (Creature* creature = unit->ToCreature())
                    static_cast<ChaseMovementGenerator<Creature>*>(top)->OnAsyncPathCompleted(creature, std::move(*res));
                else if (Player* player = unit->ToPlayer())
                    static_cast<ChaseMovementGenerator<Player>*>(top)->OnAsyncPathCompleted(player, std::move(*res));
                break;
            case FOLLOW_MOTION_TYPE:
                if (Creature* creature = unit->ToCreature())
                    static_cast<FollowMovementGenerator<Creature>*>(top)->OnAsyncPathCompleted(creature, std::move(*res));
                else if (Player* player = unit->ToPlayer())
                    static_cast<FollowMovementGenerator<Player>*>(top)->OnAsyncPathCompleted(player, std::move(*res));
                break;
            case RANDOM_MOTION_TYPE:
                if (Creature* creature = unit->ToCreature())
                    static_cast<RandomMovementGenerator<Creature>*>(top)->OnAsyncPathCompleted(creature, std::move(*res));
                break;
            default:
                break;
        }
    }
}

uint16 Map::ComputeHotEntityFlags(WorldObject const* obj)
{
    if (!obj)
        return HOT_IS_NEVER_VISIBLE;

    uint16 flags = HOT_FLAG_NONE;

    if (obj->m_stealth.GetFlags() != 0)
        flags |= HOT_HAS_STEALTH;

    if (obj->m_invisibility.GetFlags() != 0)
        flags |= HOT_HAS_INVIS;

    if (obj->m_serverSideVisibility.GetValue(SERVERSIDE_VISIBILITY_GM) != 0)
        flags |= HOT_HAS_GM_VIS;

    if ((obj->m_serverSideVisibility.GetValue(SERVERSIDE_VISIBILITY_GHOST) & GHOST_VISIBILITY_ALIVE) == 0)
        flags |= HOT_GHOST_ONLY;

    if (obj->IsNeverVisible())
        flags |= HOT_IS_NEVER_VISIBLE;

    if (obj->IsInvisibleDueToDespawn())
        flags |= HOT_IS_DESPAWNED;

    if (obj->IsInWintergrasp())
        flags |= HOT_IN_WINTERGRASP;

    if (obj->IsVisibilityOverridden())
        flags |= HOT_VIS_OVERRIDDEN;

    if (obj->IsZoneWideVisible())
        flags |= HOT_INFINITE_VIS;

    if (Creature const* creature = obj->ToCreature())
    {
        if (!creature->IsAlive())
            flags |= HOT_HAS_CUSTOM_CANBESEEN;

        if (sConditionMgr->HasObjectVisibilityConditions(creature->GetEntry(), false))
            flags |= HOT_HAS_VIS_CONDITIONS;

        if (creature->GetScriptId() != 0)
            flags |= HOT_HAS_CUSTOM_CANBESEEN;

        if (TempSummon const* tempSummon = creature->ToTempSummon())
            if (tempSummon->IsVisibleBySummonerOnly())
                flags |= HOT_SUMMONER_ONLY;
    }
    else if (GameObject const* go = obj->ToGameObject())
    {
        if (sConditionMgr->HasObjectVisibilityConditions(go->GetEntry(), true))
            flags |= HOT_HAS_VIS_CONDITIONS;

        if (go->GetScriptId() != 0)
            flags |= HOT_HAS_CUSTOM_CANBESEEN;

        if (go->IsTransport() || go->IsDestructibleBuilding() || go->GetOwnerGUID())
            flags |= HOT_IS_ALWAYS_VISIBLE;
    }

    if (Unit const* unit = obj->ToUnit())
    {
        if (unit->GetVehicleBase() != nullptr)
            flags |= HOT_HAS_VEHICLE_BASE;

        if (unit->GetCharmerOrOwnerGUID())
            flags |= HOT_IS_ALWAYS_VISIBLE;

        if (unit->IsPet() && unit->GetOwnerGUID() && unit->FindMap() && unit->FindMap()->IsBattleArena())
            flags |= HOT_IS_ARENA_PET;
    }

    if (Player const* player = obj->ToPlayer())
    {
        if (player->IsSpectator() && player->FindMap() && player->FindMap()->IsBattleArena())
            flags |= HOT_IS_SPECTATOR;
    }

    return flags;
}

HotObserverContext Map::BuildHotObserverContext(Player const* observer) const
{
    HotObserverContext ctx;
    if (!observer)
    {
        ctx.IsNormalObserver = false;
        return ctx;
    }

    Position const& sightPos = observer->GetSightPosition();
    ctx.SightX = sightPos.GetPositionX();
    ctx.SightY = sightPos.GetPositionY();
    ctx.SightZ = sightPos.GetPositionZ();
    ctx.SightRange = GetVisibilityRange();
    ctx.WintergraspSightRange = VISIBILITY_DIST_WINTERGRASP;
    ctx.PhaseMask = observer->GetPhaseMask();
    ctx.ServerVisDetectMask = observer->m_serverSideVisibilityDetect.GetValue(SERVERSIDE_VISIBILITY_GHOST);
    ctx.ObserverRawGuid = observer->GetGUID().GetRawValue();
    ctx.IsCombinedPhase = observer->m_useCombinedPhases;
    ctx.ObserverInWintergrasp = observer->IsInWintergrasp();

    ctx.IsNormalObserver =
        observer->IsInWorld() &&
        observer->IsAlive() &&
        ((ctx.ServerVisDetectMask & GHOST_VISIBILITY_ALIVE) != 0) &&
        observer->m_serverSideVisibilityDetect.GetValue(SERVERSIDE_VISIBILITY_GM) == 0 &&
        observer->m_serverSideVisibility.GetValue(SERVERSIDE_VISIBILITY_GM) == 0 &&
        !observer->IsSpectator() &&
        !observer->GetCharmerOrOwnerGUID() &&
        observer->m_mover == observer &&
        observer->m_seer == observer &&
        !observer->GetGuidValue(PLAYER_FARSIGHT) &&
        !observer->GetCinematicMgr().IsOnCinematic() &&
        !observer->GetFarSightDistance() &&
        observer->m_invisibility.GetFlags() == 0;

    return ctx;
}

void Map::RegisterSpatialEntity(WorldObject* obj)
{
    if (!obj)
        return;

    if (obj->IsGameObject() && obj->ToGameObject()->IsTransport())
        return;

    if (obj->GetSpatialSlot() != ZoneHotEntityTable::INVALID_SLOT)
    {
        UpdateSpatialEntityPosition(obj);
        RefreshSpatialEntityFlags(obj);
        return;
    }

    CellCoord const cellCoord = Acore::ComputeCellCoord(obj->GetPositionX(), obj->GetPositionY());
    int32 vehicleBaseSlot = ZoneHotEntityTable::NO_VEHICLE_BASE;
    if (Unit const* unit = obj->ToUnit())
        if (Unit const* base = unit->GetVehicleBase())
            if (base->GetSpatialSlot() != ZoneHotEntityTable::INVALID_SLOT && base->GetSpatialSlot() < _hotEntityTable.Size())
                vehicleBaseSlot = static_cast<int32>(base->GetSpatialSlot());

    ZoneHotEntityInit init;
    init.PosX = obj->GetPositionX();
    init.PosY = obj->GetPositionY();
    init.PosZ = obj->GetPositionZ();
    init.Orientation = obj->GetOrientation();
    init.ObjectSize = obj->GetObjectSize();
    init.CellId = cellCoord.IsCoordValid() ? cellCoord.GetId() : 0u;
    init.ZoneId = obj->GetCachedZoneId();
    init.PhaseMask = obj->GetPhaseMask();
    init.VisFlags = VIS_FLAG_NONE;
    init.StealthInvisBits = obj->m_stealth.GetFlags() | (obj->m_invisibility.GetFlags() << 16);
    init.ServerVisMask = obj->m_serverSideVisibility.GetValue(SERVERSIDE_VISIBILITY_GHOST);
    init.VehicleBaseSlot = vehicleBaseSlot;
    init.RawGuid = obj->GetGUID().GetRawValue();
    init.TypeId = static_cast<uint8>(obj->GetTypeId());
    init.HotFlags = ComputeHotEntityFlags(obj);
    init.ColdPtr = obj;

    if (init.ObjectSize > _maxEntityExtent)
        _maxEntityExtent = init.ObjectSize;

    uint32 const slot = _hotEntityTable.AddEntity(init);
    obj->SetSpatialSlot(slot);
    _spatialHash.Insert(slot, init.PosX, init.PosY, obj->IsPlayer());
    ++_spatialMutationEpoch;
}

void Map::UnregisterSpatialEntity(WorldObject* obj)
{
    if (!obj)
        return;

    uint32 const slot = obj->GetSpatialSlot();
    if (slot == ZoneHotEntityTable::INVALID_SLOT || slot >= _hotEntityTable.Size())
    {
        obj->SetSpatialSlot(ZoneHotEntityTable::INVALID_SLOT);
        return;
    }

    float const oldX = _hotEntityTable.PosX()[slot];
    float const oldY = _hotEntityTable.PosY()[slot];
    bool const isPlayer = (_hotEntityTable.TypeId()[slot] == TYPEID_PLAYER);

    _spatialHash.Remove(slot, oldX, oldY, isPlayer);
    HotEntitySwapResult const swap = _hotEntityTable.RemoveEntity(slot);
    obj->SetSpatialSlot(ZoneHotEntityTable::INVALID_SLOT);

    if (swap.WasSwapped && swap.MovedObject)
    {
        swap.MovedObject->SetSpatialSlot(swap.NewSlot);
        _spatialHash.UpdateSlotIndex(
            swap.OldSlot,
            swap.NewSlot,
            _hotEntityTable.PosX()[swap.NewSlot],
            _hotEntityTable.PosY()[swap.NewSlot],
            _hotEntityTable.TypeId()[swap.NewSlot] == TYPEID_PLAYER);
    }

    ++_spatialMutationEpoch;
}

void Map::UpdateSpatialEntityPosition(WorldObject* obj)
{
    if (!obj)
        return;

    uint32 const slot = obj->GetSpatialSlot();
    if (slot == ZoneHotEntityTable::INVALID_SLOT || slot >= _hotEntityTable.Size())
        return;

    float const oldX = _hotEntityTable.PosX()[slot];
    float const oldY = _hotEntityTable.PosY()[slot];
    float const newX = obj->GetPositionX();
    float const newY = obj->GetPositionY();
    float const newZ = obj->GetPositionZ();
    float const newO = obj->GetOrientation();
    bool const isPlayer = (_hotEntityTable.TypeId()[slot] == TYPEID_PLAYER);

    _spatialHash.Move(slot, oldX, oldY, newX, newY, isPlayer);
    _hotEntityTable.UpdatePosition(slot, newX, newY, newZ, newO);

    if (obj->IsInWintergrasp())
        _hotEntityTable.AddHotFlag(slot, HOT_IN_WINTERGRASP);
    else
        _hotEntityTable.RemoveHotFlag(slot, HOT_IN_WINTERGRASP);
}

void Map::RefreshSpatialEntityFlags(WorldObject* obj)
{
    if (!obj)
        return;

    uint32 const slot = obj->GetSpatialSlot();
    if (slot == ZoneHotEntityTable::INVALID_SLOT || slot >= _hotEntityTable.Size())
        return;

    _hotEntityTable.SetHotFlags(slot, ComputeHotEntityFlags(obj));
    _hotEntityTable.SetPhaseMask(slot, obj->GetPhaseMask());
    _hotEntityTable.SetZoneId(slot, obj->GetCachedZoneId());
    float const objectSize = obj->GetObjectSize();
    _hotEntityTable.SetObjectSize(slot, objectSize);
    if (objectSize > _maxEntityExtent)
        _maxEntityExtent = objectSize;
    _hotEntityTable.SetStealthInvisBits(slot, obj->m_stealth.GetFlags() | (obj->m_invisibility.GetFlags() << 16));
    _hotEntityTable.SetServerVisMask(slot, obj->m_serverSideVisibility.GetValue(SERVERSIDE_VISIBILITY_GHOST));

    int32 baseSlot = ZoneHotEntityTable::NO_VEHICLE_BASE;
    if (Unit const* unit = obj->ToUnit())
        if (Unit const* base = unit->GetVehicleBase())
            if (base->GetSpatialSlot() != ZoneHotEntityTable::INVALID_SLOT && base->GetSpatialSlot() < _hotEntityTable.Size())
                baseSlot = static_cast<int32>(base->GetSpatialSlot());

    if (_hotEntityTable.VehicleBaseSlot()[slot] != baseSlot)
        _hotEntityTable.SetVehicleBaseSlot(slot, baseSlot);
}

WorldObject* Map::FindSpatialObjectByGuid(ObjectGuid guid, uint8 typeId)
{
    switch (typeId)
    {
        case TYPEID_PLAYER:
        {
            Player* player = ObjectAccessor::FindPlayer(guid);
            return (player && player->FindMap() == this) ? player : nullptr;
        }
        case TYPEID_UNIT:
            return GetCreature(guid);
        case TYPEID_GAMEOBJECT:
            return GetGameObject(guid);
        case TYPEID_DYNAMICOBJECT:
            return GetDynamicObject(guid);
        case TYPEID_CORPSE:
            return GetCorpse(guid);
        default:
            return nullptr;
    }
}

namespace
{
    struct VisibilityCandidate
    {
        ObjectGuid Guid;
        WorldObject* Ptr{ nullptr };
        uint8 TypeId{ TYPEID_OBJECT };
        bool QuickAccepted{ false };
        bool IsVehicleBase{ false };
    };

    struct ObserverEntry
    {
        ObjectGuid Guid;
        WorldObject* Ptr{ nullptr };
        uint8 TypeId{ TYPEID_OBJECT };
    };

    struct PlayerEntry
    {
        ObjectGuid Guid;
        Player* Ptr{ nullptr };
    };

    template <typename T>
    class ScopedScratchVector
    {
    public:
        ScopedScratchVector()
        {
            Pool& pool = GetPool();
            if (pool.Depth >= pool.Buffers.size())
                pool.Buffers.emplace_back();

            _vec = &pool.Buffers[pool.Depth++];
            _vec->clear();
        }

        ~ScopedScratchVector()
        {
            _vec->clear();
            --GetPool().Depth;
        }

        ScopedScratchVector(ScopedScratchVector const&) = delete;
        ScopedScratchVector& operator=(ScopedScratchVector const&) = delete;

        std::vector<T>& Get() { return *_vec; }

    private:
        struct Pool
        {
            std::deque<std::vector<T>> Buffers;
            std::size_t Depth{ 0 };
        };

        static Pool& GetPool()
        {
            thread_local Pool s_pool;
            return s_pool;
        }

        std::vector<T>* _vec{ nullptr };
    };
}

void Map::VisitVisibleObjectsForPlayer(Player& player, Position const& center, float radius, bool gobjOnly,
    bool notifyOtherPlayers, Acore::VisibleNotifier& notifier)
{
    if (_spatialHash.Empty())
        return;

    RefreshSpatialEntityFlags(&player);
    HotObserverContext const observer = BuildHotObserverContext(&player);
    float const baseRange = observer.ObserverInWintergrasp ? observer.WintergraspSightRange : observer.SightRange;
    float const queryRadius = std::max(radius, baseRange) + _maxEntityExtent;

    ScopedScratchVector<VisibilityCandidate> candidatesGuard;
    ScopedScratchVector<VisibilityCandidate> vehiclePassengersGuard;
    std::vector<VisibilityCandidate>& candidates = candidatesGuard.Get();
    std::vector<VisibilityCandidate>& vehiclePassengers = vehiclePassengersGuard.Get();

    auto const& rawGuids = _hotEntityTable.RawGuid();
    auto const& typeIds = _hotEntityTable.TypeId();
    auto const& hotFlags = _hotEntityTable.HotFlags();
    auto const& visFlags = _hotEntityTable.VisFlags();
    auto const& vehicleBaseSlots = _hotEntityTable.VehicleBaseSlot();
    auto const& coldPtrs = _hotEntityTable.ColdPtr();
    std::size_t const tableSize = _hotEntityTable.Size();

    _spatialHash.QueryRadius(center.GetPositionX(), center.GetPositionY(), queryRadius, false,
        [&](uint32 slot)
        {
            if (slot >= tableSize)
                return;

            uint8 const typeId = typeIds[slot];
            if (gobjOnly && typeId != TYPEID_GAMEOBJECT)
                return;

            uint64 const rawGuid = rawGuids[slot];
            if (rawGuid == observer.ObserverRawGuid)
                return;

            bool const isPassenger = ((hotFlags[slot] & HOT_HAS_VEHICLE_BASE) != 0) ||
                                     (vehicleBaseSlots[slot] != ZoneHotEntityTable::NO_VEHICLE_BASE);
            bool const isPlayer = (typeId == TYPEID_PLAYER);
            ObjectGuid const guid(rawGuid);
            bool const haveAtClient = player.HaveAtClient(guid);

            if (!isPassenger)
            {
                if (_hotEntityTable.CanQuickReject(slot, observer))
                {
                    if (!haveAtClient)
                    {
                        if (notifyOtherPlayers && isPlayer)
                            candidates.push_back({ guid, coldPtrs[slot], typeId, false, false });

                        return;
                    }
                }
                else if (_hotEntityTable.CanQuickAccept(slot, observer))
                {
                    if (haveAtClient)
                    {
                        WorldObject* obj = coldPtrs[slot];
                        if (!isPlayer && obj)
                            AddObjectToPendingUpdateList(obj);

                        if (notifyOtherPlayers && isPlayer)
                            candidates.push_back({ guid, obj, typeId, true, false });

                        return;
                    }

                    candidates.push_back({ guid, coldPtrs[slot], typeId, true, false });
                    return;
                }

                candidates.push_back({ guid, coldPtrs[slot], typeId, false, false });
            }
            else
            {
                if (_hotEntityTable.CanQuickReject(slot, observer) && !haveAtClient && !(notifyOtherPlayers && isPlayer))
                    return;

                bool const isBase = (visFlags[slot] & VIS_FLAG_IS_VEHICLE_BASE) != 0;
                vehiclePassengers.push_back({ guid, coldPtrs[slot], typeId, false, isBase });
            }
        });

    uint64 const epoch = _spatialMutationEpoch;

    auto processCandidate = [&](VisibilityCandidate const& cand)
    {
        bool const epochIntact = (_spatialMutationEpoch == epoch);
        WorldObject* obj = epochIntact ? cand.Ptr : FindSpatialObjectByGuid(cand.Guid, cand.TypeId);
        if (!obj || !obj->IsInWorld())
            return;

        if (cand.QuickAccepted && epochIntact)
        {
            if (!player.HaveAtClient(cand.Guid))
            {
                AddObjectToPendingUpdateList(obj);
                obj->BuildCreateUpdateBlockForPlayer(&notifier.i_data, &player);
                player.GetObjectVisibilityContainer().LinkWorldObjectVisibility(obj);
                if (cand.TypeId == TYPEID_UNIT || cand.TypeId == TYPEID_PLAYER)
                    notifier.i_visibleNow.push_back(obj->ToUnit());
            }

            if (notifyOtherPlayers && cand.TypeId == TYPEID_PLAYER)
                obj->ToPlayer()->UpdateVisibilityOf(&player);

            return;
        }

        switch (cand.TypeId)
        {
            case TYPEID_PLAYER:
            {
                Player* other = obj->ToPlayer();
                player.UpdateVisibilityOf(other, notifier.i_data, notifier.i_visibleNow);
                if (notifyOtherPlayers)
                    other->UpdateVisibilityOf(&player);
                break;
            }
            case TYPEID_UNIT:
                player.UpdateVisibilityOf(obj->ToCreature(), notifier.i_data, notifier.i_visibleNow);
                break;
            case TYPEID_GAMEOBJECT:
                player.UpdateVisibilityOf(obj->ToGameObject(), notifier.i_data, notifier.i_visibleNow);
                break;
            case TYPEID_DYNAMICOBJECT:
                player.UpdateVisibilityOf(obj->ToDynObject(), notifier.i_data, notifier.i_visibleNow);
                break;
            case TYPEID_CORPSE:
                player.UpdateVisibilityOf(obj->ToCorpse(), notifier.i_data, notifier.i_visibleNow);
                break;
            default:
                break;
        }
    };

    // Phase 1: non-passengers (including all non-passenger vehicle bases)
    for (VisibilityCandidate const& cand : candidates)
        processCandidate(cand);

    // Phase 2: vehicle passengers (vehicle bases first to preserve HaveAtClient(vehicleBase))
    if (!vehiclePassengers.empty())
    {
        for (VisibilityCandidate const& cand : vehiclePassengers)
            if (cand.IsVehicleBase)
                processCandidate(cand);

        for (VisibilityCandidate const& cand : vehiclePassengers)
            if (!cand.IsVehicleBase)
                processCandidate(cand);
    }
}

void Map::VisitVisibleChangesAround(WorldObject& obj, float radius, Acore::VisibleChangesNotifier& notifier)
{
    if (_spatialHash.Empty())
        return;

    ScopedScratchVector<ObserverEntry> observersGuard;
    std::vector<ObserverEntry>& observers = observersGuard.Get();
    auto const& rawGuids = _hotEntityTable.RawGuid();
    auto const& typeIds = _hotEntityTable.TypeId();
    auto const& coldPtrs = _hotEntityTable.ColdPtr();
    std::size_t const tableSize = _hotEntityTable.Size();

    _spatialHash.QueryRadius(obj.GetPositionX(), obj.GetPositionY(), radius + obj.GetCombatReach() + 32.0f, false,
        [&](uint32 slot)
        {
            if (slot >= tableSize)
                return;

            uint8 const typeId = typeIds[slot];
            if (typeId != TYPEID_PLAYER && typeId != TYPEID_UNIT && typeId != TYPEID_DYNAMICOBJECT)
                return;

            WorldObject* ptr = coldPtrs[slot];
            if (!ptr || ptr == &obj)
                return;

            if (typeId == TYPEID_UNIT && !ptr->ToCreature()->HasSharedVision())
                return;

            if (typeId == TYPEID_DYNAMICOBJECT && !ptr->ToDynObject()->GetCasterGUID().IsPlayer())
                return;

            observers.push_back({ ObjectGuid(rawGuids[slot]), ptr, typeId });
        });

    uint64 const epoch = _spatialMutationEpoch;
    for (ObserverEntry const& entry : observers)
    {
        WorldObject* ptr = (_spatialMutationEpoch == epoch) ? entry.Ptr : FindSpatialObjectByGuid(entry.Guid, entry.TypeId);
        if (!ptr || !ptr->IsInWorld())
            continue;

        switch (entry.TypeId)
        {
            case TYPEID_PLAYER:
                notifier.VisitPlayer(ptr->ToPlayer());
                break;
            case TYPEID_UNIT:
                notifier.VisitCreature(ptr->ToCreature());
                break;
            case TYPEID_DYNAMICOBJECT:
                notifier.VisitDynamicObject(ptr->ToDynObject());
                break;
            default:
                break;
        }
    }
}

void Map::VisitCreatureRelocationPlayers(Creature& creature, float radius, Acore::CreatureRelocationNotifier& notifier)
{
    if (_spatialHash.Empty())
        return;

    ScopedScratchVector<PlayerEntry> playersGuard;
    std::vector<PlayerEntry>& players = playersGuard.Get();
    auto const& rawGuids = _hotEntityTable.RawGuid();
    auto const& coldPtrs = _hotEntityTable.ColdPtr();
    std::size_t const tableSize = _hotEntityTable.Size();

    _spatialHash.QueryRadius(creature.GetPositionX(), creature.GetPositionY(), radius + creature.GetCombatReach() + 32.0f, true,
        [&](uint32 slot)
        {
            if (slot >= tableSize)
                return;

            if (WorldObject* ptr = coldPtrs[slot])
                if (Player* player = ptr->ToPlayer())
                    players.push_back({ ObjectGuid(rawGuids[slot]), player });
        });

    uint64 const epoch = _spatialMutationEpoch;
    for (PlayerEntry const& entry : players)
    {
        Player* player = (_spatialMutationEpoch == epoch) ? entry.Ptr : ObjectAccessor::FindPlayer(entry.Guid);
        if (!player || !player->IsInWorld() || player->FindMap() != this)
            continue;

        notifier.VisitPlayer(player);
    }
}

uint32 Map::ApplyDynamicModeRespawnScaling(WorldObject const* obj, uint32 respawnDelay) const
{
    ASSERT(obj->GetMap() == this);

    float rate = sWorld->getFloatConfig(obj->IsGameObject() ? CONFIG_RESPAWN_DYNAMICRATE_GAMEOBJECT : CONFIG_RESPAWN_DYNAMICRATE_CREATURE);

    if (rate == 1.0f)
        return respawnDelay;

    // No instanced maps (dungeons, battlegrounds, arenas etc.)
    if (obj->GetMap()->Instanceable())
        return respawnDelay;

    if (Creature const* creature = obj->ToCreature())
    {
        // Temporary spawns (no DB spawn id, e.g. summons / battlefield-spawned
        // creatures such as Wintergrasp turrets) are not part of the respawn system.
        if (!creature->GetSpawnId())
            return respawnDelay;

        // No quest givers or world bosses
        if (creature->IsQuestGiver() || creature->isWorldBoss()
            || (creature->GetCreatureTemplate()->rank == CREATURE_ELITE_RARE)
            || (creature->GetCreatureTemplate()->rank == CREATURE_ELITE_RAREELITE))
            return respawnDelay;
    }
    // Temporary gameobjects (no DB spawn id) are likewise excluded.
    else if (GameObject const* go = obj->ToGameObject())
    {
        if (!go->GetSpawnId())
            return respawnDelay;
    }

    auto it = _zonePlayerCountMap.find(obj->GetZoneId());
    if (it == _zonePlayerCountMap.end())
        return respawnDelay;
    uint32 const playerCount = it->second;
    if (!playerCount)
        return respawnDelay;
    double const adjustFactor =  rate / playerCount;
    if (adjustFactor >= 1.0) // nothing to do here
        return respawnDelay;
    uint32 const timeMinimum = sWorld->getIntConfig(obj->IsGameObject() ? CONFIG_RESPAWN_DYNAMICMINIMUM_GAMEOBJECT : CONFIG_RESPAWN_DYNAMICMINIMUM_CREATURE);
    if (respawnDelay <= timeMinimum)
        return respawnDelay;

    return std::max<uint32>(std::ceil(respawnDelay * adjustFactor), timeMinimum);
}

void Map::DelayedUpdate(const uint32 t_diff)
{
    ScopedStageTimer delayedTimer(_tickProfile, TickStage::MapDelayedUpdate, IsTickProfilerEnabled());

    for (_transportsUpdateIter = _transports.begin(); _transportsUpdateIter != _transports.end();)
    {
        Transport* transport = *_transportsUpdateIter;
        ++_transportsUpdateIter;

        if (!transport->IsInWorld())
            continue;

        transport->DelayedUpdate(t_diff);
    }

    RemoveAllObjectsInRemoveList();
}

void Map::AddObjectToRemoveList(WorldObject* obj)
{
    ASSERT(obj->GetMapId() == GetId() && obj->GetInstanceId() == GetInstanceId());

    obj->CleanupsBeforeDelete(false);                            // remove or simplify at least cross referenced links

    i_objectsToRemove.insert(obj);
    //LOG_DEBUG("maps", "Object ({}) added to removing list.", obj->GetGUID().ToString());
}

void Map::RemoveAllObjectsInRemoveList()
{
    while (!i_objectsToRemove.empty())
    {
        std::unordered_set<WorldObject*>::iterator itr = i_objectsToRemove.begin();
        WorldObject* obj = *itr;
        i_objectsToRemove.erase(itr);

        switch (obj->GetTypeId())
        {
            case TYPEID_CORPSE:
                {
                    Corpse* corpse = ObjectAccessor::GetCorpse(*obj, obj->GetGUID());
                    if (!corpse)
                        LOG_ERROR("maps", "Tried to delete corpse/bones {} that is not in map.", obj->GetGUID().ToString());
                    else
                        RemoveFromMap(corpse, true);
                    break;
                }
            case TYPEID_DYNAMICOBJECT:
                RemoveFromMap((DynamicObject*)obj, true);
                break;
            case TYPEID_GAMEOBJECT:
                if (Transport* transport = obj->ToGameObject()->ToTransport())
                    RemoveFromMap(transport, true);
                else
                    RemoveFromMap(obj->ToGameObject(), true);
                break;
            case TYPEID_UNIT:
                // in case triggered sequence some spell can continue casting after prev CleanupsBeforeDelete call
                // make sure that like sources auras/etc removed before destructor start
                obj->ToCreature()->CleanupsBeforeDelete();
                RemoveFromMap(obj->ToCreature(), true);
                break;
            default:
                LOG_ERROR("maps", "Non-grid object (TypeId: {}) is in grid object remove list, ignored.", obj->GetTypeId());
                break;
        }
    }
}

uint32 Map::GetPlayersCountExceptGMs(bool aliveOnly /*= false*/) const
{
    uint32 count = 0;
    for (auto const& ref : m_mapRefMgr)
        if (Player* player = ref.GetSource())
            if (!player->IsGameMaster() && (!aliveOnly || (player->IsAlive() && !player->HasSpiritOfRedemptionAura())))
                ++count;
    return count;
}

void Map::StartPlayersRedirectKickTimer()
{
    for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
        itr->GetSource()->SendSystemMessage("Preparing to enter parallel dimension... One minute!\nAccelerate transfer: Teleport or type \"/ready\" in chat.");

    _redirectKickTimer.Reset(60 * SECOND * IN_MILLISECONDS);
    _lastAnnounceRedirectKickTimer.Reset(55 * SECOND * IN_MILLISECONDS);

    _lastAnnounceRedirectKickTimer.Update(1);

}

void Map::StopPlayersRedirectKickTimer()
{
    _redirectKickTimer.Reset(0);
    _lastAnnounceRedirectKickTimer.Reset(0);
}

void Map::UpdatePlayersRedirectKickEvent(uint32 diff)
{
    if (_redirectKickTimer.Passed())
        return;

    _redirectKickTimer.Update(diff);

    if (_redirectKickTimer.Passed())
    {
        auto emptyPacket = WorldPacket();
        for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
            itr->GetSource()->GetSession()->HandleTC9PrepareForRedirect(emptyPacket);

        return;
    }

    if (_lastAnnounceRedirectKickTimer.Passed())
        return;

    _lastAnnounceRedirectKickTimer.Update(diff);

    if (_lastAnnounceRedirectKickTimer.Passed())
        for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
            itr->GetSource()->SendSystemMessage("Dimensional shift incoming! Prepare to transition in 5 seconds...");
}

void Map::SendToPlayers(WorldPacket const* data) const
{
    for (MapRefMgr::const_iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
        itr->GetSource()->SendDirectMessage(data);
}

template bool Map::AddToMap(Corpse*, bool);
template bool Map::AddToMap(Creature*, bool);
template bool Map::AddToMap(GameObject*, bool);
template bool Map::AddToMap(DynamicObject*, bool);

template void Map::RemoveFromMap(Corpse*, bool);
template void Map::RemoveFromMap(Creature*, bool);
template void Map::RemoveFromMap(GameObject*, bool);
template void Map::RemoveFromMap(DynamicObject*, bool);

/* ******* Dungeon Instance Maps ******* */

InstanceMap::InstanceMap(uint32 id, uint32 InstanceId, uint8 SpawnMode, Map* _parent)
    : Map(id, InstanceId, SpawnMode, _parent),
      m_resetAfterUnload(false), m_unloadWhenEmpty(false),
      instance_data(nullptr), i_script_id(0)
{
    //lets initialize visibility distance for dungeons
    InstanceMap::InitVisibilityDistance();

    // the timer is started by default, and stopped when the first player joins
    // this make sure it gets unloaded if for some reason no player joins
    m_unloadTimer = std::max(sWorld->getIntConfig(CONFIG_INSTANCE_UNLOAD_DELAY), (uint32)MIN_UNLOAD_DELAY);

    // pussywizard:
    if (IsRaid())
        if (time_t resetTime = sInstanceSaveMgr->GetResetTimeFor(id, Difficulty(SpawnMode)))
            if (time_t extendedResetTime = sInstanceSaveMgr->GetExtendedResetTimeFor(id, Difficulty(SpawnMode)))
                _instanceResetPeriod = extendedResetTime - resetTime;
}

InstanceMap::~InstanceMap()
{
    delete instance_data;
    instance_data = nullptr;
    sInstanceSaveMgr->DeleteInstanceSaveIfNeeded(GetInstanceId(), true);
}

void InstanceMap::InitVisibilityDistance()
{
    //init visibility distance for instances
    m_VisibleDistance = World::GetMaxVisibleDistanceInInstances();

    // pussywizard: this CAN NOT exceed MAX_VISIBILITY_DISTANCE
    switch (GetId())
    {
        case 429: // Dire Maul
        case 550: // The Eye
        case 578: // The Nexus: The Oculus
            m_VisibleDistance = 175.0f;
            break;
        case 649: // Trial of the Crusader
        case 650: // Trial of the Champion
        case 595: // Culling of Startholme
        case 658: // Pit of Saron
            m_VisibleDistance = 150.0f;
            break;
        case 615: // Obsidian Sanctum
        case 616: // Eye of Eternity
        case 603: // Ulduar
        case 668: // Halls of Reflection
        case 631: // Icecrown Citadel
        case 724: // Ruby Sanctum
            m_VisibleDistance = 200.0f;
            break;
        case 531: // Ahn'Qiraj Temple
            m_VisibleDistance = 300.0f;
            break;
    }
}

/*
    Do map specific checks to see if the player can enter
*/
Map::EnterState InstanceMap::CannotEnter(Player* player, bool loginCheck)
{
    if (!loginCheck && player->GetMapRef().getTarget() == this)
    {
        LOG_ERROR("maps", "InstanceMap::CanEnter - player {} ({}) already in map {}, {}, {}!",
            player->GetName(), player->GetGUID().ToString(), GetId(), GetInstanceId(), GetSpawnMode());

        return CANNOT_ENTER_ALREADY_IN_MAP;
    }

    // allow GM's to enter
    if (player->IsGameMaster())
        return Map::CannotEnter(player, loginCheck);

    // cannot enter if the instance is full (player cap), GMs don't count
    uint32 maxPlayers = GetMaxPlayers();
    if (GetPlayersCountExceptGMs() >= (loginCheck ? maxPlayers + 1 : maxPlayers))
    {
        LOG_DEBUG("maps", "MAP: Instance '{}' of map '{}' cannot have more than '{}' players. Player '{}' rejected", GetInstanceId(), GetMapName(), maxPlayers, player->GetName());
        player->SendTransferAborted(GetId(), TRANSFER_ABORT_MAX_PLAYERS);
        return CANNOT_ENTER_MAX_PLAYERS;
    }

    // cannot enter while an encounter is in progress on raids
    bool checkProgress = (IsRaid() || GetId() == 668 /*HoR*/);
    if (checkProgress && GetInstanceScript() && GetInstanceScript()->IsEncounterInProgress())
    {
        player->SendTransferAborted(GetId(), TRANSFER_ABORT_ZONE_IN_COMBAT);
        return CANNOT_ENTER_ZONE_IN_COMBAT;
    }

    // xinef: dont allow LFG Group to enter other instance that is selected
    if (Group* group = player->GetGroup())
        if (group->isLFGGroup())
            if (!sLFGMgr->inLfgDungeonMap(group->GetGUID(), GetId(), GetDifficulty()))
            {
                player->SendTransferAborted(GetId(), TRANSFER_ABORT_MAP_NOT_ALLOWED);
                return CANNOT_ENTER_UNSPECIFIED_REASON;
            }

    // cannot enter if instance is in use by another party/soloer that have a permanent save in the same instance id
    PlayerList const& playerList = GetPlayers();
    if (!playerList.IsEmpty())
        for (PlayerList::const_iterator i = playerList.begin(); i != playerList.end(); ++i)
            if (Player* iPlayer = i->GetSource())
            {
                if (iPlayer == player) // login case, player already added to map
                    continue;
                if (iPlayer->IsGameMaster()) // bypass GMs
                    continue;
                if (!player->GetGroup()) // player has not group and there is someone inside, deny entry
                {
                    player->SendTransferAborted(GetId(), TRANSFER_ABORT_MAX_PLAYERS);
                    return CANNOT_ENTER_INSTANCE_BIND_MISMATCH;
                }
                // player inside instance has no group or his groups is different to entering player's one, deny entry
                if (!iPlayer->GetGroup() || iPlayer->GetGroup() != player->GetGroup())
                {
                    player->SendTransferAborted(GetId(), TRANSFER_ABORT_MAX_PLAYERS);
                    return CANNOT_ENTER_INSTANCE_BIND_MISMATCH;
                }
                break;
            }

    return Map::CannotEnter(player, loginCheck);
}

/*
    Do map specific checks and add the player to the map if successful.
*/
bool InstanceMap::AddPlayerToMap(Player* player)
{
    if (m_resetAfterUnload) // this instance has been reset, it's not meant to be used anymore
        return false;

    if (IsDungeon())
    {
        Group* group = player->GetGroup();

        // get an instance save for the map
        InstanceSave* mapSave = sInstanceSaveMgr->GetInstanceSave(GetInstanceId());
        if (!mapSave)
        {
            LOG_ERROR("maps", "InstanceMap::Add: InstanceSave does not exist for map {} spawnmode {} with instance id {}", GetId(), GetSpawnMode(), GetInstanceId());
            return false;
        }

        // check for existing instance binds
        InstancePlayerBind* playerBind = sInstanceSaveMgr->PlayerGetBoundInstance(player->GetGUID(), GetId(), Difficulty(GetSpawnMode()));
        if (playerBind && playerBind->perm)
        {
            if (playerBind->save != mapSave)
            {
                LOG_ERROR("maps", "InstanceMap::Add: player {} ({}) is permanently bound to instance {}, {}, {}, {} but he is being put into instance {}, {}, {}, {}",
                    player->GetName(), player->GetGUID().ToString(), playerBind->save->GetMapId(), playerBind->save->GetInstanceId(), playerBind->save->GetDifficulty(),
                    playerBind->save->CanReset(), mapSave->GetMapId(), mapSave->GetInstanceId(), mapSave->GetDifficulty(), mapSave->CanReset());
                return false;
            }
        }
        else if (player->GetSession()->PlayerLoading() && playerBind && playerBind->save != mapSave)
        {
            // Prevent "Convert to Raid" exploit to reset instances
            return false;
        }
        else
        {
            playerBind = sInstanceSaveMgr->PlayerBindToInstance(player->GetGUID(), mapSave, false, player);
            // pussywizard: bind lider also if not yet bound
            if (Group* g = player->GetGroup())
                if (g->GetLeaderGUID() != player->GetGUID())
                    if (!sInstanceSaveMgr->PlayerGetBoundInstance(g->GetLeaderGUID(), mapSave->GetMapId(), mapSave->GetDifficulty()))
                    {
                        sInstanceSaveMgr->PlayerCreateBoundInstancesMaps(g->GetLeaderGUID());
                        sInstanceSaveMgr->PlayerBindToInstance(g->GetLeaderGUID(), mapSave, false, ObjectAccessor::FindConnectedPlayer(g->GetLeaderGUID()));
                    }
        }

        // increase current instances (hourly limit)
        // xinef: specific instances are still limited
        if (!group || !group->isLFGGroup() || !group->IsLfgRandomInstance())
            player->AddInstanceEnterTime(GetInstanceId(), GameTime::GetGameTime().count());

        if (!playerBind->perm && !mapSave->CanReset() && group && !group->isLFGGroup() && !group->IsLfgRandomInstance())
        {
            WorldPacket data(SMSG_INSTANCE_LOCK_WARNING_QUERY, 9);
            data << uint32(60000);
            data << uint32(instance_data ? instance_data->GetCompletedEncounterMask() : 0);
            data << uint8(0);
            player->SendDirectMessage(&data);
            player->SetPendingBind(mapSave->GetInstanceId(), 60000);
        }
    }

    // initialize unload state
    m_unloadTimer = 0;
    m_resetAfterUnload = false;
    m_unloadWhenEmpty = false;

    // this will acquire the same mutex so it cannot be in the previous block
    Map::AddPlayerToMap(player);

    if (instance_data)
        instance_data->OnPlayerEnter(player);

    return true;
}

void InstanceMap::Update(const uint32 t_diff, const uint32 s_diff, bool /*thread*/)
{
    Map::Update(t_diff, s_diff);

    if (t_diff)
        if (instance_data)
            instance_data->Update(t_diff);
}

void InstanceMap::RemovePlayerFromMap(Player* player, bool remove)
{
    if (instance_data)
        instance_data->OnPlayerLeave(player);
    // pussywizard: moved m_unloadTimer to InstanceMap::AfterPlayerUnlinkFromMap(), in this function if 2 players run out at the same time the instance won't close
    //if (!m_unloadTimer && m_mapRefMgr.getSize() == 1)
    //    m_unloadTimer = m_unloadWhenEmpty ? MIN_UNLOAD_DELAY : std::max(sWorld->getIntConfig(CONFIG_INSTANCE_UNLOAD_DELAY), (uint32)MIN_UNLOAD_DELAY);
    Map::RemovePlayerFromMap(player, remove);

    // If remove == true - player already deleted.
    if (!remove)
        player->SetPendingBind(0, 0);
}

void InstanceMap::AfterPlayerUnlinkFromMap()
{
    if (!m_unloadTimer && !HavePlayers())
        m_unloadTimer = m_unloadWhenEmpty ? MIN_UNLOAD_DELAY : std::max(sWorld->getIntConfig(CONFIG_INSTANCE_UNLOAD_DELAY), (uint32)MIN_UNLOAD_DELAY);
    Map::AfterPlayerUnlinkFromMap();
}

void InstanceMap::CreateInstanceScript(bool load, std::string data, uint32 completedEncounterMask)
{
    if (instance_data)
    {
        return;
    }

    bool isOtherAI = false;

    sScriptMgr->OnBeforeCreateInstanceScript(this, &instance_data, load, data, completedEncounterMask);

    if (instance_data)
        isOtherAI = true;

    // if ALE AI was fetched succesfully we should not call CreateInstanceData nor set the unused scriptID
    if (!isOtherAI)
    {
        InstanceTemplate const* mInstance = sObjectMgr->GetInstanceTemplate(GetId());
        if (mInstance)
        {
            i_script_id = mInstance->ScriptId;
            instance_data = sScriptMgr->CreateInstanceScript(this);
        }
    }

    if (!instance_data)
        return;

    // use mangos behavior if we are dealing with ALE AI
    // initialize should then be called only if load is false
    if (!isOtherAI || !load)
    {
        instance_data->Initialize();
    }

    if (load)
    {
        instance_data->SetCompletedEncountersMask(completedEncounterMask, false);
        if (data != "")
            instance_data->Load(data.c_str());
    }

    instance_data->LoadInstanceSavedGameobjectStateData();
}

/*
    Returns true if there are no players in the instance
*/
bool InstanceMap::Reset(uint8 method, GuidList* globalResetSkipList)
{
    if (method == INSTANCE_RESET_GLOBAL)
    {
        // pussywizard: teleport out immediately
        for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
        {
            // teleport players that are no longer bound (can be still bound if extended id)
            if (!globalResetSkipList || std::find(globalResetSkipList->begin(), globalResetSkipList->end(), itr->GetSource()->GetGUID()) == globalResetSkipList->end())
                itr->GetSource()->RepopAtGraveyard();
        }

        // reset map only if noone is bound
        if (!globalResetSkipList || globalResetSkipList->empty())
        {
            // pussywizard: setting both m_unloadWhenEmpty and m_unloadTimer intended, in case RepopAtGraveyard failed
            if (HavePlayers())
                m_unloadWhenEmpty = true;
            m_unloadTimer = MIN_UNLOAD_DELAY;
            m_resetAfterUnload = true;
        }

        return m_mapRefMgr.IsEmpty();
    }

    if (HavePlayers())
    {
        if (method == INSTANCE_RESET_ALL || method == INSTANCE_RESET_CHANGE_DIFFICULTY)
        {
            for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
                itr->GetSource()->SendResetFailedNotify(GetId());
        }
    }
    else
    {
        m_unloadTimer = MIN_UNLOAD_DELAY;
        m_resetAfterUnload = true;
    }

    return m_mapRefMgr.IsEmpty();
}

std::string const& InstanceMap::GetScriptName() const
{
    return sObjectMgr->GetScriptName(i_script_id);
}

void InstanceMap::PermBindAllPlayers()
{
    if (!IsDungeon())
        return;

    InstanceSave* save = sInstanceSaveMgr->GetInstanceSave(GetInstanceId());
    if (!save)
    {
        LOG_ERROR("maps", "Cannot bind players because no instance save is available for instance map (Name: {}, Entry: {}, InstanceId: {})!", GetMapName(), GetId(), GetInstanceId());
        return;
    }

    Player* player;
    Group* group;
    // group members outside the instance group don't get bound
    for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
    {
        player = itr->GetSource();
        group = player->GetGroup();

        // players inside an instance cannot be bound to other instances
        // some players may already be permanently bound, in this case nothing happens
        InstancePlayerBind* bind = sInstanceSaveMgr->PlayerGetBoundInstance(player->GetGUID(), save->GetMapId(), save->GetDifficulty());

        if (!bind || !bind->perm)
        {
            WorldPacket data(SMSG_INSTANCE_SAVE_CREATED, 4);
            data << uint32(0);
            player->SendDirectMessage(&data);
            sInstanceSaveMgr->PlayerBindToInstance(player->GetGUID(), save, true, player);
        }

        // Xinef: Difficulty change prevention
        if (group)
            group->SetDifficultyChangePrevention(DIFFICULTY_PREVENTION_CHANGE_BOSS_KILLED);
    }
}

void InstanceMap::UnloadAll()
{
    ASSERT(!HavePlayers());

    if (m_resetAfterUnload)
    {
        DeleteRespawnTimes();
        DeleteCorpseData();
    }

    Map::UnloadAll();
}

void InstanceMap::SendResetWarnings(uint32 timeLeft) const
{
    for (MapRefMgr::const_iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
        itr->GetSource()->SendInstanceResetWarning(GetId(), itr->GetSource()->GetDifficulty(IsRaid()), timeLeft, false);
}

MapDifficulty const* Map::GetMapDifficulty() const
{
    return GetMapDifficultyData(GetId(), GetDifficulty());
}

uint32 InstanceMap::GetMaxPlayers() const
{
    MapDifficulty const* mapDiff = GetMapDifficulty();
    if (mapDiff && mapDiff->maxPlayers)
        return mapDiff->maxPlayers;

    return GetEntry()->maxPlayers;
}

uint32 InstanceMap::GetMaxResetDelay() const
{
    MapDifficulty const* mapDiff = GetMapDifficulty();
    return mapDiff ? mapDiff->resetTime : 0;
}

/* ******* Battleground Instance Maps ******* */

BattlegroundMap::BattlegroundMap(uint32 id, uint32 InstanceId, Map* _parent, uint8 spawnMode)
    : Map(id, InstanceId, spawnMode, _parent), m_bg(nullptr)
{
    //lets initialize visibility distance for BG/Arenas
    BattlegroundMap::InitVisibilityDistance();
}

BattlegroundMap::~BattlegroundMap()
{
    if (m_bg)
    {
        //unlink to prevent crash, always unlink all pointer reference before destruction
        m_bg->SetBgMap(nullptr);
        m_bg = nullptr;
    }
}

void BattlegroundMap::InitVisibilityDistance()
{
    //init visibility distance for BG/Arenas
    m_VisibleDistance = World::GetMaxVisibleDistanceInBGArenas();

    if (IsBattleArena()) // pussywizard: start with 30yd visibility range on arenas to ensure players can't get informations about the opponents in any way
        m_VisibleDistance = 30.0f;
}

Map::EnterState BattlegroundMap::CannotEnter(Player* player, bool loginCheck)
{
    if (!loginCheck && player->GetMapRef().getTarget() == this)
    {
        LOG_ERROR("maps", "BGMap::CanEnter - player {} is already in map!", player->GetGUID().ToString());
        ABORT();
        return CANNOT_ENTER_ALREADY_IN_MAP;
    }

    if (player->GetBattlegroundId() != GetInstanceId())
        return CANNOT_ENTER_INSTANCE_BIND_MISMATCH;

    // pussywizard: no need to check player limit here, invitations are limited by Battleground::GetFreeSlotsForTeam

    return Map::CannotEnter(player, loginCheck);
}

bool BattlegroundMap::AddPlayerToMap(Player* player)
{
    player->m_InstanceValid = true;
    if (IsBattleArena())
        player->CastSpell(player, 100102, true);
    return Map::AddPlayerToMap(player);
}

void BattlegroundMap::RemovePlayerFromMap(Player* player, bool remove)
{
    if (Battleground* bg = GetBG())
    {
        bg->RemovePlayerAtLeave(player);
        if (IsBattleArena())
            bg->RemoveSpectator(player);
    }
    if (IsBattleArena())
        player->RemoveAura(100102);
    Map::RemovePlayerFromMap(player, remove);
}

void BattlegroundMap::SetUnload()
{
    m_unloadTimer = MIN_UNLOAD_DELAY;
}

void BattlegroundMap::RemoveAllPlayers()
{
    if (HavePlayers())
        for (MapRefMgr::iterator itr = m_mapRefMgr.begin(); itr != m_mapRefMgr.end(); ++itr)
            if (Player* player = itr->GetSource())
                if (!player->IsBeingTeleportedFar())
                    player->TeleportTo(player->GetEntryPoint());
}

Corpse* Map::GetCorpse(ObjectGuid const& guid)
{
    return _objectsStore.Find<Corpse>(guid);
}

Creature* Map::GetCreature(ObjectGuid const& guid)
{
    return _objectsStore.Find<Creature>(guid);
}

GameObject* Map::GetGameObject(ObjectGuid const& guid)
{
    return _objectsStore.Find<GameObject>(guid);
}

Pet* Map::GetPet(ObjectGuid const& guid)
{
    return dynamic_cast<Pet*>(_objectsStore.Find<Creature>(guid));
}

Transport* Map::GetTransport(ObjectGuid const& guid)
{
    if (guid.GetHigh() != HighGuid::Mo_Transport && guid.GetHigh() != HighGuid::Transport)
        return nullptr;

    GameObject* go = GetGameObject(guid);
    return go ? go->ToTransport() : nullptr;
}

DynamicObject* Map::GetDynamicObject(ObjectGuid const& guid)
{
    return _objectsStore.Find<DynamicObject>(guid);
}

void Map::UpdateIteratorBack(Player* player)
{
    if (m_mapRefIter == player->GetMapRef())
        m_mapRefIter = m_mapRefIter->nocheck_prev();
}

void Map::SaveCreatureRespawnTime(ObjectGuid::LowType spawnId, time_t& respawnTime)
{
    if (!respawnTime)
    {
        // Delete only
        RemoveCreatureRespawnTime(spawnId);
        return;
    }

    time_t now = GameTime::GetGameTime().count();
    if (GetInstanceResetPeriod() > 0 && respawnTime - now + 5 >= GetInstanceResetPeriod())
        respawnTime = now + YEAR;

    // Remove old queue entry if updating an existing respawn time
    auto itr = _creatureRespawnTimes.find(spawnId);
    if (itr != _creatureRespawnTimes.end())
        _respawnQueue.erase({itr->second, SPAWN_TYPE_CREATURE, spawnId});

    _creatureRespawnTimes[spawnId] = respawnTime;
    _respawnQueue.insert({respawnTime, SPAWN_TYPE_CREATURE, spawnId});

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_CREATURE_RESPAWN);
    stmt->SetData(0, spawnId);
    stmt->SetData(1, uint32(respawnTime));
    stmt->SetData(2, GetId());
    stmt->SetData(3, GetInstanceId());
    CharacterDatabase.Execute(stmt);
}

void Map::RemoveCreatureRespawnTime(ObjectGuid::LowType spawnId)
{
    auto itr = _creatureRespawnTimes.find(spawnId);
    if (itr != _creatureRespawnTimes.end())
    {
        _respawnQueue.erase({itr->second, SPAWN_TYPE_CREATURE, spawnId});
        _creatureRespawnTimes.erase(itr);
    }

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CREATURE_RESPAWN);
    stmt->SetData(0, spawnId);
    stmt->SetData(1, GetId());
    stmt->SetData(2, GetInstanceId());
    CharacterDatabase.Execute(stmt);
}

void Map::ForceCreatureRespawn(ObjectGuid::LowType spawnId)
{
    time_t now = GameTime::GetGameTime().count();
    SaveCreatureRespawnTime(spawnId, now);
    _forcedCreatureRespawns.insert(spawnId);
}

void Map::SaveGORespawnTime(ObjectGuid::LowType spawnId, time_t& respawnTime)
{
    if (!respawnTime)
    {
        // Delete only
        RemoveGORespawnTime(spawnId);
        return;
    }

    time_t now = GameTime::GetGameTime().count();
    if (GetInstanceResetPeriod() > 0 && respawnTime - now + 5 >= GetInstanceResetPeriod())
        respawnTime = now + YEAR;

    // Remove old queue entry if updating an existing respawn time
    auto itr = _goRespawnTimes.find(spawnId);
    if (itr != _goRespawnTimes.end())
        _respawnQueue.erase({itr->second, SPAWN_TYPE_GAMEOBJECT, spawnId});

    _goRespawnTimes[spawnId] = respawnTime;
    _respawnQueue.insert({respawnTime, SPAWN_TYPE_GAMEOBJECT, spawnId});

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_REP_GO_RESPAWN);
    stmt->SetData(0, spawnId);
    stmt->SetData(1, uint32(respawnTime));
    stmt->SetData(2, GetId());
    stmt->SetData(3, GetInstanceId());
    CharacterDatabase.Execute(stmt);
}

void Map::RemoveGORespawnTime(ObjectGuid::LowType spawnId)
{
    auto itr = _goRespawnTimes.find(spawnId);
    if (itr != _goRespawnTimes.end())
    {
        _respawnQueue.erase({itr->second, SPAWN_TYPE_GAMEOBJECT, spawnId});
        _goRespawnTimes.erase(itr);
    }

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_GO_RESPAWN);
    stmt->SetData(0, spawnId);
    stmt->SetData(1, GetId());
    stmt->SetData(2, GetInstanceId());
    CharacterDatabase.Execute(stmt);
}

void Map::LoadRespawnTimes()
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CREATURE_RESPAWNS);
    stmt->SetData(0, GetId());
    stmt->SetData(1, GetInstanceId());
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            ObjectGuid::LowType lowguid = fields[0].Get<uint32>();
            time_t respawnTime = time_t(fields[1].Get<uint32>());

            _creatureRespawnTimes[lowguid] = respawnTime;
            _respawnQueue.insert({respawnTime, SPAWN_TYPE_CREATURE, lowguid});
        } while (result->NextRow());
    }

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_GO_RESPAWNS);
    stmt->SetData(0, GetId());
    stmt->SetData(1, GetInstanceId());
    if (PreparedQueryResult result = CharacterDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            ObjectGuid::LowType lowguid = fields[0].Get<uint32>();
            time_t respawnTime = time_t(fields[1].Get<uint32>());

            _goRespawnTimes[lowguid] = respawnTime;
            _respawnQueue.insert({respawnTime, SPAWN_TYPE_GAMEOBJECT, lowguid});
        } while (result->NextRow());
    }
}

void Map::DeleteRespawnTimes()
{
    _creatureRespawnTimes.clear();
    _goRespawnTimes.clear();
    _respawnQueue.clear();

    DeleteRespawnTimesInDB(GetId(), GetInstanceId());
}

void Map::DeleteRespawnTimesInDB(uint16 mapId, uint32 instanceId)
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CREATURE_RESPAWN_BY_INSTANCE);
    stmt->SetData(0, mapId);
    stmt->SetData(1, instanceId);
    CharacterDatabase.Execute(stmt);

    stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_GO_RESPAWN_BY_INSTANCE);
    stmt->SetData(0, mapId);
    stmt->SetData(1, instanceId);
    CharacterDatabase.Execute(stmt);
}

bool Map::IsSpawnGroupActive(uint32 groupId) const
{
    SpawnGroupTemplateData const* data = sObjectMgr->GetSpawnGroupData(groupId);
    if (!data)
        return false;

    // System groups are always active
    if (data->flags & SPAWNGROUP_FLAG_SYSTEM)
        return true;

    // Per-map toggled state: XOR with default.
    // MANUAL_SPAWN groups default to inactive; toggling makes them active.
    // Non-MANUAL groups default to active; toggling makes them inactive.
    bool toggled = _toggledSpawnGroupIds.count(groupId) != 0;
    bool defaultActive = !(data->flags & SPAWNGROUP_FLAG_MANUAL_SPAWN);
    return toggled != defaultActive; // XOR: toggled flips the default
}

bool Map::SpawnGroupSpawn(uint32 groupId, bool ignoreRespawn /*= false*/, bool force /*= false*/)
{
    SpawnGroupTemplateData const* groupData = sObjectMgr->GetSpawnGroupData(groupId);
    if (!groupData || (groupData->flags & SPAWNGROUP_FLAG_SYSTEM))
    {
        LOG_ERROR("maps", "Tried to spawn non-existing (or system) spawn group {}. Blocked.", groupId);
        return false;
    }

    if (groupData->mapId != SPAWNGROUP_MAP_UNSET && groupData->mapId != GetId())
    {
        LOG_ERROR("maps", "Tried to spawn group {} on map {}, but group has map {}. Blocked.",
            groupId, GetId(), groupData->mapId);
        return false;
    }

    // Mark group as active on this map (toggle to active state)
    if (groupData->flags & SPAWNGROUP_FLAG_MANUAL_SPAWN)
        _toggledSpawnGroupIds.insert(groupId);
    else
        _toggledSpawnGroupIds.erase(groupId);

    auto range = sObjectMgr->GetSpawnDataForGroup(groupId);
    for (auto it = range.first; it != range.second; ++it)
    {
        SpawnData const* data = it->second;
        ObjectGuid::LowType spawnId = data->spawnId;

        // Check if there's already an alive instance
        if (!force)
        {
            if (data->type == SPAWN_TYPE_CREATURE)
            {
                auto bounds = _creatureBySpawnIdStore.equal_range(spawnId);
                bool alive = false;
                for (auto itr = bounds.first; itr != bounds.second; ++itr)
                    if (itr->second->IsAlive())
                        alive = true;
                if (alive)
                    continue;
            }
            else if (data->type == SPAWN_TYPE_GAMEOBJECT)
            {
                if (_gameobjectBySpawnIdStore.count(spawnId))
                    continue;
            }
        }

        time_t respawnTime = GetRespawnTime(data->type, spawnId);
        if (respawnTime && respawnTime > GameTime::GetGameTime().count())
        {
            if (!force && !ignoreRespawn)
                continue;
            RemoveRespawnTime(data->type, spawnId);
        }

        // Don't spawn if grid isn't loaded (will be handled in grid loader)
        if (!IsGridLoaded(data->posX, data->posY))
            continue;

        switch (data->type)
        {
            case SPAWN_TYPE_CREATURE:
            {
                Creature* creature = new Creature();
                if (!creature->LoadCreatureFromDB(spawnId, this, true, true))
                    delete creature;
                break;
            }
            case SPAWN_TYPE_GAMEOBJECT:
            {
                GameObject* gameobject = new GameObject();
                if (!gameobject->LoadGameObjectFromDB(spawnId, this, true))
                    delete gameobject;
                break;
            }
            default:
                break;
        }
    }

    return true;
}

bool Map::SpawnGroupDespawn(uint32 groupId, bool deleteRespawnTimes /*= false*/)
{
    SpawnGroupTemplateData const* groupData = sObjectMgr->GetSpawnGroupData(groupId);
    if (!groupData || (groupData->flags & SPAWNGROUP_FLAG_SYSTEM))
    {
        LOG_ERROR("maps", "Tried to despawn non-existing (or system) spawn group {}. Blocked.", groupId);
        return false;
    }

    if (groupData->mapId != SPAWNGROUP_MAP_UNSET && groupData->mapId != GetId())
    {
        LOG_ERROR("maps", "Tried to despawn group {} on map {}, but group has map {}. Blocked.",
            groupId, GetId(), groupData->mapId);
        return false;
    }

    // Mark group as inactive on this map (toggle to inactive state)
    if (groupData->flags & SPAWNGROUP_FLAG_MANUAL_SPAWN)
        _toggledSpawnGroupIds.erase(groupId);
    else
        _toggledSpawnGroupIds.insert(groupId);

    std::vector<WorldObject*> toUnload;
    auto range = sObjectMgr->GetSpawnDataForGroup(groupId);
    for (auto it = range.first; it != range.second; ++it)
    {
        SpawnData const* data = it->second;
        ObjectGuid::LowType spawnId = data->spawnId;

        if (deleteRespawnTimes)
            RemoveRespawnTime(data->type, spawnId);

        switch (data->type)
        {
            case SPAWN_TYPE_CREATURE:
            {
                auto bounds = _creatureBySpawnIdStore.equal_range(spawnId);
                for (auto itr = bounds.first; itr != bounds.second; ++itr)
                    toUnload.emplace_back(itr->second);
                break;
            }
            case SPAWN_TYPE_GAMEOBJECT:
            {
                auto bounds = _gameobjectBySpawnIdStore.equal_range(spawnId);
                for (auto itr = bounds.first; itr != bounds.second; ++itr)
                    toUnload.emplace_back(itr->second);
                break;
            }
            default:
                break;
        }
    }

    for (WorldObject* obj : toUnload)
        obj->AddObjectToRemoveList();

    return true;
}

void Map::ProcessRespawns()
{
    time_t now = GameTime::GetGameTime().count();

    // Process due respawns from the time-ordered queue.
    // Entries are sorted by respawnTime — once we hit a future time, we're done.
    while (!_respawnQueue.empty())
    {
        auto it = _respawnQueue.begin();
        if (it->respawnTime > now)
            break; // nothing else is due this tick

        SpawnObjectType type = it->type;
        ObjectGuid::LowType spawnId = it->spawnId;

        // Remove from queue first — handlers below call Remove*RespawnTime()
        // which also erases from queue, so we must pop before processing.
        _respawnQueue.erase(it);

        if (type == SPAWN_TYPE_CREATURE)
            ProcessCreatureRespawn(spawnId);
        else if (type == SPAWN_TYPE_GAMEOBJECT)
            ProcessGameObjectRespawn(spawnId);
    }
}

void Map::ProcessCreatureRespawn(ObjectGuid::LowType spawnId)
{
    // Consumed by every attempt, or a mark set on a continent would never go away
    bool const forced = _forcedCreatureRespawns.erase(spawnId) != 0;

    // Pool members are handled entirely by the pool system on this map's pool data
    if (uint32 poolId = sPoolMgr->IsPartOfAPool<Creature>(spawnId))
    {
        sPoolMgr->UpdatePool<Creature>(GetPoolData(), poolId, spawnId);
        RemoveCreatureRespawnTime(spawnId);
        return;
    }

    CreatureData const* data = sObjectMgr->GetCreatureData(spawnId);
    if (!data)
    {
        RemoveCreatureRespawnTime(spawnId);
        return;
    }

    // Compat-mode creatures handle their own respawn in-place — don't interfere.
    // Clean up the stale respawn time entry since the legacy system manages these.
    SpawnGroupTemplateData const* groupData = sObjectMgr->GetSpawnGroupData(data->spawnGroupId);
    if (!groupData || (groupData->flags & SPAWNGROUP_FLAG_COMPATIBILITY_MODE))
    {
        RemoveCreatureRespawnTime(spawnId);
        return;
    }

    // Don't respawn if the spawn group is not active
    if (!IsSpawnGroupActive(data->spawnGroupId))
    {
        // Re-queue — will be checked again next ProcessRespawns() tick
        _respawnQueue.insert({GameTime::GetGameTime().count() + 5, SPAWN_TYPE_CREATURE, spawnId});
        return;
    }

    // Skip if grid isn't loaded (will be handled in grid loader)
    if (!IsGridLoaded(data->posX, data->posY))
    {
        _respawnQueue.insert({GameTime::GetGameTime().count() + 5, SPAWN_TYPE_CREATURE, spawnId});
        return;
    }

    // Skip if already alive
    auto bounds = _creatureBySpawnIdStore.equal_range(spawnId);
    for (auto itr = bounds.first; itr != bounds.second; ++itr)
    {
        if (itr->second->IsAlive())
        {
            RemoveCreatureRespawnTime(spawnId);
            return;
        }
    }

    // A spawn whose BossAI bound it to a DONE encounter stays down, as BossAI::CanRespawn keeps
    // compat-mode spawns down. The expired row is kept so a reload still loads the boss dead, and
    // the check repeats like an inactive group's. A forced Respawn() passes, as force does in compat mode.
    if (InstanceMap* instanceMap = ToInstanceMap())
        if (InstanceScript* script = instanceMap->GetInstanceScript())
            if (!forced && script->IsBossSpawnDone(spawnId))
            {
                _respawnQueue.insert({GameTime::GetGameTime().count() + 5, SPAWN_TYPE_CREATURE, spawnId});
                return;
            }

    // Check linked_respawn: don't spawn if the master creature is still dead.
    // This mirrors the check in Creature::Respawn() for compat-mode creatures:
    // hard-reset creatures and forced respawns bypass it (the former despawn on
    // evade and must always come back), and a creature linked to itself never auto-respawns.
    ObjectGuid dbtableHighGuid = ObjectGuid::Create<HighGuid::Unit>(data->id, spawnId);
    time_t linkedRespawntime = GetLinkedRespawnTime(dbtableHighGuid);
    CreatureTemplate const* cInfo = sObjectMgr->GetCreatureTemplate(data->id);
    if (linkedRespawntime && !forced && !(cInfo && cInfo->HasFlagsExtra(CREATURE_FLAG_EXTRA_HARD_RESET)))
    {
        time_t now = GameTime::GetGameTime().count();
        time_t newRespawnTime;
        if (sObjectMgr->GetLinkedRespawnGuid(dbtableHighGuid) == dbtableHighGuid)
            newRespawnTime = now + DAY; // if linking self, never respawn (check delayed to next day)
        else
            newRespawnTime = (now > linkedRespawntime ? now : linkedRespawntime) + urand(5, MINUTE); // master is still dead; re-queue at the master's respawn time + a small offset
        SaveCreatureRespawnTime(spawnId, newRespawnTime);
        return;
    }

    // Remove respawn time BEFORE LoadFromDB, otherwise the creature
    // reads it back and loads as DEAD instead of ALIVE
    RemoveCreatureRespawnTime(spawnId);

    Creature* creature = new Creature();
    if (!creature->LoadCreatureFromDB(spawnId, this, true, true))
        delete creature;
}

void Map::ProcessGameObjectRespawn(ObjectGuid::LowType spawnId)
{
    // Pool members are handled entirely by the pool system on this map's pool data
    if (uint32 poolId = sPoolMgr->IsPartOfAPool<GameObject>(spawnId))
    {
        sPoolMgr->UpdatePool<GameObject>(GetPoolData(), poolId, spawnId);
        RemoveGORespawnTime(spawnId);
        return;
    }

    GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
    if (!data)
    {
        RemoveGORespawnTime(spawnId);
        return;
    }

    // Compat-mode gameobjects handle their own respawn — don't interfere.
    // Clean up the stale respawn time entry since the legacy system manages these.
    SpawnGroupTemplateData const* groupData = sObjectMgr->GetSpawnGroupData(data->spawnGroupId);
    if (!groupData || (groupData->flags & SPAWNGROUP_FLAG_COMPATIBILITY_MODE))
    {
        RemoveGORespawnTime(spawnId);
        return;
    }

    // Don't respawn if the spawn group is not active
    if (!IsSpawnGroupActive(data->spawnGroupId))
    {
        _respawnQueue.insert({GameTime::GetGameTime().count() + 5, SPAWN_TYPE_GAMEOBJECT, spawnId});
        return;
    }

    // Skip if grid isn't loaded (will be handled in grid loader)
    if (!IsGridLoaded(data->posX, data->posY))
    {
        _respawnQueue.insert({GameTime::GetGameTime().count() + 5, SPAWN_TYPE_GAMEOBJECT, spawnId});
        return;
    }

    if (_gameobjectBySpawnIdStore.count(spawnId))
    {
        RemoveGORespawnTime(spawnId);
        return;
    }

    // Remove respawn time BEFORE LoadFromDB, otherwise the GO
    // reads it back and loads as despawned
    RemoveGORespawnTime(spawnId);

    GameObject* gameobject = new GameObject();
    if (!gameobject->LoadGameObjectFromDB(spawnId, this, true))
        delete gameobject;
}

void Map::UpdateEncounterState(EncounterCreditType type, uint32 creditEntry, Unit* source)
{
    Difficulty difficulty_fixed = (IsSharedDifficultyMap(GetId()) ? Difficulty(GetDifficulty() % 2) : GetDifficulty());
    DungeonEncounterList const* encounters;
    // 631 : ICC - 724 : Ruby Sanctum --- For heroic difficulties, for some reason, we don't have an encounter list, so we get the encounter list from normal diff. We shouldn't change difficulty_fixed variable.
    if ((GetId() == 631 || GetId() == 724) && IsHeroic())
    {
        encounters = sObjectMgr->GetDungeonEncounterList(GetId(), !Is25ManRaid() ? RAID_DIFFICULTY_10MAN_NORMAL : RAID_DIFFICULTY_25MAN_NORMAL);
    }
    else
    {
        encounters = sObjectMgr->GetDungeonEncounterList(GetId(), difficulty_fixed);
    }

    if (!encounters)
    {
        return;
    }

    uint32 dungeonId = 0;
    bool updated = false;

    for (DungeonEncounterList::const_iterator itr = encounters->begin(); itr != encounters->end(); ++itr)
    {
        DungeonEncounter const* encounter = *itr;
        if (encounter->creditType == type && encounter->creditEntry == creditEntry)
        {
            if (source)
                if (InstanceScript* instanceScript = source->GetInstanceScript())
                {
                    uint32 prevMask = instanceScript->GetCompletedEncounterMask();
                    instanceScript->SetCompletedEncountersMask((1 << encounter->dbcEntry->encounterIndex) | instanceScript->GetCompletedEncounterMask(), true);
                    if (prevMask != instanceScript->GetCompletedEncounterMask())
                        updated = true;
                }

            if (encounter->lastEncounterDungeon)
            {
                dungeonId = encounter->lastEncounterDungeon;
                break;
            }
        }
    }

    // pussywizard:
    LogEncounterFinished(type, creditEntry);

    sScriptMgr->OnAfterUpdateEncounterState(this, type, creditEntry, source, difficulty_fixed, encounters, dungeonId, updated);

    if (dungeonId)
    {
        Map::PlayerList const& players = GetPlayers();
        for (Map::PlayerList::const_iterator i = players.begin(); i != players.end(); ++i)
        {
            if (Player* player = i->GetSource())
                if (Group* grp = player->GetGroup())
                    if (grp->isLFGGroup())
                    {
                        sLFGMgr->FinishDungeon(grp->GetGUID(), dungeonId, this);
                        return;
                    }
        }
    }
}

void Map::LogEncounterFinished(EncounterCreditType type, uint32 creditEntry)
{
    if (!IsRaid() || !GetEntry() || GetEntry()->Expansion() < 2) // only for wotlk raids, because logs take up tons of mysql memory
        return;
    InstanceMap* map = ToInstanceMap();
    if (!map)
        return;
    std::string playersInfo;
    char buffer[16384], buffer2[255];
    Map::PlayerList const& pl = map->GetPlayers();
    for (Map::PlayerList::const_iterator itr = pl.begin(); itr != pl.end(); ++itr)
        if (Player* p = itr->GetSource())
        {
            std::string auraStr;
            Unit::AuraApplicationMap const& a = p->GetAppliedAuras();
            for (auto iterator = a.begin(); iterator != a.end(); ++iterator)
            {
                snprintf(buffer2, 255, "%u(%u) ", iterator->first, iterator->second->GetEffectMask());
                auraStr += buffer2;
            }

            snprintf(buffer, 16384, "%s (%s, acc: %u, ip: %s, guild: %u), xyz: (%.1f, %.1f, %.1f), auras: %s\n",
                p->GetName().c_str(), p->GetGUID().ToString().c_str(), p->GetSession()->GetAccountId(), p->GetSession()->GetRemoteAddress().c_str(), p->GetGuildId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), auraStr.c_str());
            playersInfo += buffer;
        }
    CleanStringForMysqlQuery(playersInfo);
    CharacterDatabase.Execute("INSERT INTO log_encounter VALUES(NOW(), {}, {}, {}, {}, '{}')", GetId(), (uint32)GetDifficulty(), type, creditEntry, playersInfo);
}

bool Map::AllTransportsEmpty() const
{
    for (TransportsContainer::const_iterator itr = _transports.begin(); itr != _transports.end(); ++itr)
        if (!(*itr)->GetPassengers().empty())
            return false;

    return true;
}

void Map::AllTransportsRemovePassengers()
{
    for (TransportsContainer::const_iterator itr = _transports.begin(); itr != _transports.end(); ++itr)
        while (!(*itr)->GetPassengers().empty())
            (*itr)->RemovePassenger(*((*itr)->GetPassengers().begin()), true);
}

time_t Map::GetLinkedRespawnTime(ObjectGuid guid) const
{
    ObjectGuid linkedGuid = sObjectMgr->GetLinkedRespawnGuid(guid);
    switch (linkedGuid.GetHigh())
    {
        case HighGuid::Unit:
            return GetCreatureRespawnTime(linkedGuid.GetCounter());
        case HighGuid::GameObject:
            return GetGORespawnTime(linkedGuid.GetCounter());
        default:
            break;
    }

    return time_t(0);
}

void Map::AddCorpse(Corpse* corpse)
{
    corpse->SetMap(this);

    GridCoord const gridCoord = Acore::ComputeGridCoord(corpse->GetPositionX(), corpse->GetPositionY());
    _corpsesByGrid[gridCoord.GetId()].insert(corpse);
    if (corpse->GetType() != CORPSE_BONES)
        _corpsesByPlayer[corpse->GetOwnerGUID()] = corpse;
    else
        _corpseBones.insert(corpse);
}

void Map::RemoveCorpse(Corpse* corpse)
{
    ASSERT(corpse);
    GridCoord const gridCoord = Acore::ComputeGridCoord(corpse->GetPositionX(), corpse->GetPositionY());

    corpse->DestroyForVisiblePlayers();
    if (corpse->IsInGrid())
        RemoveFromMap(corpse, false);
    else
    {
        corpse->RemoveFromWorld();
        corpse->ResetMap();
    }

    _corpsesByGrid[gridCoord.GetId()].erase(corpse);
    if (corpse->GetType() != CORPSE_BONES)
        _corpsesByPlayer.erase(corpse->GetOwnerGUID());
    else
        _corpseBones.erase(corpse);
}

Corpse* Map::ConvertCorpseToBones(ObjectGuid const& ownerGuid, bool insignia /*= false*/)
{
    Corpse* corpse = GetCorpseByPlayer(ownerGuid);
    if (!corpse)
        return nullptr;

    RemoveCorpse(corpse);

    // remove corpse from DB
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    corpse->DeleteFromDB(trans);
    CharacterDatabase.CommitTransaction(trans);

    Corpse* bones = NULL;

    // create the bones only if the map and the grid is loaded at the corpse's location
    // ignore bones creating option in case insignia
    if ((insignia ||
        (IsBattlegroundOrArena() ? sWorld->getBoolConfig(CONFIG_DEATH_BONES_BG_OR_ARENA) : sWorld->getBoolConfig(CONFIG_DEATH_BONES_WORLD))) &&
        IsGridLoaded(corpse->GetPositionX(), corpse->GetPositionY()))
    {
        // Create bones, don't change Corpse
        bones = new Corpse();
        bones->Create(corpse->GetGUID().GetCounter());

        for (uint8 i = OBJECT_FIELD_TYPE + 1; i < CORPSE_END; ++i)                    // don't overwrite guid and object type
            bones->SetUInt32Value(i, corpse->GetUInt32Value(i));

        bones->SetCellCoord(corpse->GetCellCoord());
        bones->Relocate(corpse->GetPositionX(), corpse->GetPositionY(), corpse->GetPositionZ(), corpse->GetOrientation());
        bones->SetPhaseMask(corpse->GetPhaseMask(), false);

        bones->SetUInt32Value(CORPSE_FIELD_FLAGS, CORPSE_FLAG_UNK2 | CORPSE_FLAG_BONES);
        bones->SetGuidValue(CORPSE_FIELD_OWNER, corpse->GetOwnerGUID());

        for (uint8 i = 0; i < EQUIPMENT_SLOT_END; ++i)
            if (corpse->GetUInt32Value(CORPSE_FIELD_ITEM + i))
                bones->SetUInt32Value(CORPSE_FIELD_ITEM + i, 0);

        AddCorpse(bones);

        bones->UpdatePositionData();

        // add bones in grid store if grid loaded where corpse placed
        AddToMap(bones);
    }

    // all references to the corpse should be removed at this point
    delete corpse;

    return bones;
}

void Map::RemoveOldCorpses()
{
    time_t now = GameTime::GetGameTime().count();

    std::vector<ObjectGuid> corpses;
    corpses.reserve(_corpsesByPlayer.size());

    for (auto const& p : _corpsesByPlayer)
        if (p.second->IsExpired(now))
            corpses.push_back(p.first);

    for (ObjectGuid const& ownerGuid : corpses)
        ConvertCorpseToBones(ownerGuid);

    std::vector<Corpse*> expiredBones;
    for (Corpse* bones : _corpseBones)
        if (bones->IsExpired(now))
            expiredBones.push_back(bones);

    for (Corpse* bones : expiredBones)
    {
        RemoveCorpse(bones);
        delete bones;
    }
}

void Map::ScheduleCreatureRespawn(ObjectGuid creatureGuid, Milliseconds respawnTimer, Position pos)
{
    Events.AddEventAtOffset([this, creatureGuid, pos]()
    {
        if (Creature* creature = GetCreature(creatureGuid))
            creature->Respawn();
        else
            SummonCreature(creatureGuid.GetEntry(), pos);
    }, respawnTimer);
}

/// Send a packet to all players (or players selected team) in the zone (except self if mentioned)
bool Map::SendZoneMessage(uint32 zone, WorldPacket const* packet, WorldSession const* self, TeamId teamId) const
{
    bool foundPlayerToSend = false;

    for (MapReference const& ref : GetPlayers())
    {
        Player* player = ref.GetSource();
        if (player->IsInWorld() &&
            player->GetZoneId() == zone &&
            player->GetSession() != self &&
            (teamId == TEAM_NEUTRAL || player->GetTeamId() == teamId))
        {
            player->SendDirectMessage(packet);
            foundPlayerToSend = true;
        }
    }

    return foundPlayerToSend;
}

/// Send a System Message to all players in the zone (except self if mentioned)
void Map::SendZoneText(uint32 zoneId, char const* text, WorldSession const* self, TeamId teamId) const
{
    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_SYSTEM, LANG_UNIVERSAL, nullptr, nullptr, text);
    SendZoneMessage(zoneId, &data, self, teamId);
}

void Map::SendZoneDynamicInfo(uint32 zoneId, Player* player) const
{
    ZoneDynamicInfoMap::const_iterator itr = _zoneDynamicInfo.find(zoneId);
    if (itr == _zoneDynamicInfo.end())
        return;

    if (uint32 music = itr->second.MusicId)
        player->SendDirectMessage(WorldPackets::Misc::PlayMusic(music).Write());

    SendZoneWeather(itr->second, player);

    if (uint32 overrideLight = itr->second.OverrideLightId)
    {
        WorldPacket data(SMSG_OVERRIDE_LIGHT, 4 + 4 + 4);
        data << uint32(_defaultLight);
        data << uint32(overrideLight);
        data << uint32(itr->second.LightFadeInTime);
        player->SendDirectMessage(&data);
    }
}

void Map::SendZoneWeather(uint32 zoneId, Player* player) const
{
    ZoneDynamicInfoMap::const_iterator itr = _zoneDynamicInfo.find(zoneId);
    if (itr == _zoneDynamicInfo.end())
        return;

    SendZoneWeather(itr->second, player);
}

void Map::SendZoneWeather(ZoneDynamicInfo const& zoneDynamicInfo, Player* player) const
{
    if (WeatherState weatherId = zoneDynamicInfo.WeatherId)
    {
        WorldPackets::Misc::Weather weather(weatherId, zoneDynamicInfo.WeatherGrade);
        player->SendDirectMessage(weather.Write());
    }
    else if (zoneDynamicInfo.DefaultWeather)
        zoneDynamicInfo.DefaultWeather->SendWeatherUpdateToPlayer(player);
    else
        Weather::SendFineWeatherUpdateToPlayer(player);
}

void Map::UpdateWeather(uint32 const diff)
{
    _weatherUpdateTimer.Update(diff);
    if (!_weatherUpdateTimer.Passed())
        return;

    for (auto&& zoneInfo : _zoneDynamicInfo)
        if (zoneInfo.second.DefaultWeather && !zoneInfo.second.DefaultWeather->Update(_weatherUpdateTimer.GetInterval()))
            zoneInfo.second.DefaultWeather.reset();

    _weatherUpdateTimer.Reset();
}

void Map::PlayDirectSoundToMap(uint32 soundId, uint32 zoneId)
{
    Map::PlayerList const& players = GetPlayers();
    if (!players.IsEmpty())
    {
        WorldPacket data(SMSG_PLAY_SOUND, 4);
        data << uint32(soundId);

        for (Map::PlayerList::const_iterator itr = players.begin(); itr != players.end(); ++itr)
            if (Player* player = itr->GetSource())
                if (!zoneId || player->GetZoneId() == zoneId)
                    player->SendDirectMessage(&data);
    }
}

void Map::SetZoneMusic(uint32 zoneId, uint32 musicId)
{
    _zoneDynamicInfo[zoneId].MusicId = musicId;

    WorldPackets::Misc::PlayMusic playMusic(musicId);
    SendZoneMessage(zoneId, WorldPackets::Misc::PlayMusic(musicId).Write());
}

Weather* Map::GetOrGenerateZoneDefaultWeather(uint32 zoneId)
{
    WeatherData const* weatherData = WeatherMgr::GetWeatherData(zoneId);
    if (!weatherData)
        return nullptr;

    ZoneDynamicInfo& info = _zoneDynamicInfo[zoneId];

    if (!info.DefaultWeather)
    {
        info.DefaultWeather = std::make_unique<Weather>(this, zoneId, weatherData);
        info.DefaultWeather->ReGenerate();
        info.DefaultWeather->UpdateWeather();
    }

    return info.DefaultWeather.get();
}

void Map::SetZoneWeather(uint32 zoneId, WeatherState weatherId, float weatherGrade)
{
    ZoneDynamicInfo& info = _zoneDynamicInfo[zoneId];
    info.WeatherId = weatherId;
    info.WeatherGrade = weatherGrade;

    SendZoneMessage(zoneId, WorldPackets::Misc::Weather(weatherId, weatherGrade).Write());
}

void Map::SetZoneOverrideLight(uint32 zoneId, uint32 lightId, Milliseconds fadeInTime)
{
    ZoneDynamicInfo& info = _zoneDynamicInfo[zoneId];
    info.OverrideLightId = lightId;
    info.LightFadeInTime = static_cast<uint32>(fadeInTime.count());

    WorldPacket data(SMSG_OVERRIDE_LIGHT, 4 + 4 + 4);
    data << uint32(_defaultLight);
    data << uint32(lightId);
    data << uint32(static_cast<uint32>(fadeInTime.count()));
    SendZoneMessage(zoneId, &data);
}

void Map::DoForAllPlayers(std::function<void(Player*)> exec)
{
    for (auto const& it : GetPlayers())
    {
        if (Player* player = it.GetSource())
        {
            exec(player);
        }
    }
}

/**
 * @brief Check if a given source can reach a specific point following a path
 * and normalize the coords. Use this method for long paths, otherwise use the
 * overloaded method with the start coords when you need to do a quick check on small segments
 *
 */
bool Map::CanReachPositionAndGetValidCoords(WorldObject const* source, PathGenerator *path, float &destX, float &destY, float &destZ, bool failOnCollision, bool failOnSlopes) const
{
    G3D::Vector3 prevPath = path->GetStartPosition();
    for (auto& vector : path->GetPath())
    {
        float x = vector.x;
        float y = vector.y;
        float z = vector.z;

        if (!CanReachPositionAndGetValidCoords(source, prevPath.x, prevPath.y, prevPath.z, x, y, z, failOnCollision, failOnSlopes))
        {
            destX = x;
            destY = y;
            destZ = z;
            return false;
        }

        prevPath = vector;
    }

    destX = prevPath.x;
    destY = prevPath.y;
    destZ = prevPath.z;

    return true;
}

/**
 * @brief validate the new destination and set reachable coords
 * Check if a given unit can reach a specific point on a segment
 * and set the correct dest coords
 * NOTE: use this method with small segments.
 *
 * @param failOnCollision if true, the methods will return false when a collision occurs
 * @param failOnSlopes if true, the methods will return false when a non walkable slope is found
 *
 * @return true if the destination is valid, false otherwise
 *
 **/

bool Map::CanReachPositionAndGetValidCoords(WorldObject const* source, float& destX, float& destY, float& destZ, bool failOnCollision, bool failOnSlopes) const
{
    return CanReachPositionAndGetValidCoords(source, source->GetPositionX(), source->GetPositionY(), source->GetPositionZ(), destX, destY, destZ, failOnCollision, failOnSlopes);
}

bool Map::CanReachPositionAndGetValidCoords(WorldObject const* source, float startX, float startY, float startZ, float &destX, float &destY, float &destZ, bool failOnCollision, bool failOnSlopes) const
{
    if (!CheckCollisionAndGetValidCoords(source, startX, startY, startZ, destX, destY, destZ, failOnCollision))
    {
        return false;
    }

    Unit const* unit = source->ToUnit();
    // if it's not an unit (Object) then we do not have to continue
    // with walkable checks
    if (!unit)
    {
        return true;
    }

    /*
     * Walkable checks
     */
    bool isWaterNext = HasEnoughWater(unit, destX, destY, destZ);
    Creature const* creature = unit->ToCreature();
    bool cannotEnterWater = isWaterNext && (creature && !creature->CanEnterWater());
    bool cannotWalkOrFly = !isWaterNext && !source->ToPlayer() && !unit->CanFly() && (creature && !creature->CanWalk());
    if (cannotEnterWater || cannotWalkOrFly ||
        (failOnSlopes && !PathGenerator::IsWalkableClimb(startX, startY, startZ, destX, destY, destZ, source->GetCollisionHeight())))
    {
        return false;
    }

    return true;
}

/**
 * @brief validate the new destination and set coords
 * Check if a given unit can face collisions in a specific segment
 *
 * @return true if the destination is valid, false otherwise
 *
 **/
bool Map::CheckCollisionAndGetValidCoords(WorldObject const* source, float startX, float startY, float startZ, float &destX, float &destY, float &destZ, bool failOnCollision) const
{
    // Prevent invalid coordinates here, position is unchanged
    if (!Acore::IsValidMapCoord(startX, startY, startZ) || !Acore::IsValidMapCoord(destX, destY, destZ))
    {
        LOG_FATAL("maps", "Map::CheckCollisionAndGetValidCoords invalid coordinates startX: {}, startY: {}, startZ: {}, destX: {}, destY: {}, destZ: {}", startX, startY, startZ, destX, destY, destZ);
        return false;
    }

    bool isWaterNext = IsInWater(source->GetPhaseMask(), destX, destY, destZ, source->GetCollisionHeight());

    PathGenerator path(source);

    // Use a detour raycast to get our first collision point
    path.SetUseRaycast(true);
    bool result = path.CalculatePath(startX, startY, startZ, destX, destY, destZ, false);

    Unit const* unit = source->ToUnit();
    bool notOnGround = path.GetPathType() & PATHFIND_NOT_USING_PATH
        || isWaterNext || (unit && unit->IsFlying());

    // Check for valid path types before we proceed
    if (!result || (!notOnGround && path.GetPathType() & ~(PATHFIND_NORMAL | PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE | PATHFIND_FARFROMPOLY_END)))
    {
        return false;
    }

    G3D::Vector3 endPos = path.GetPath().back();
    destX = endPos.x;
    destY = endPos.y;
    destZ = endPos.z;

    // collision check
    bool collided = false;

    // check static LOS
    float halfHeight = source->GetCollisionHeight() * 0.5f;

    // Unit is not on the ground, check for potential collision via vmaps
    if (notOnGround)
    {
        bool col = _mapCollisionData.GetStaticTree().GetObjectHitPos(startX, startY, startZ + halfHeight,
            destX, destY, destZ + halfHeight,
            destX, destY, destZ, -CONTACT_DISTANCE);

        destZ -= halfHeight;

        // Collided with static LOS object, move back to collision point
        if (col)
        {
            collided = true;
        }
    }

    // check dynamic collision
    bool col = _mapCollisionData.GetDynamicTree().GetObjectHitPos(source->GetPhaseMask(),
        startX, startY, startZ + halfHeight,
        destX, destY, destZ + halfHeight,
        destX, destY, destZ, -CONTACT_DISTANCE);

    destZ -= halfHeight;

    // Collided with a gameobject, move back to collision point
    if (col)
    {
        collided = true;
    }

    float groundZ = VMAP_INVALID_HEIGHT_VALUE;
    source->UpdateAllowedPositionZ(destX, destY, destZ, &groundZ);

    // position has no ground under it (or is too far away)
    if (groundZ <= INVALID_HEIGHT && unit && !unit->CanFly())
    {
        // fall back to gridHeight if any
        float gridHeight = GetGridHeight(destX, destY);
        if (gridHeight > INVALID_HEIGHT)
        {
            destZ = gridHeight + unit->GetHoverHeight();
        }
        else
        {
            return false;
        }
    }

    return !failOnCollision || !collided;
}

void Map::LoadCorpseData()
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_CORPSES);
    stmt->SetData(0, GetId());
    stmt->SetData(1, GetInstanceId());

    //        0     1     2     3            4      5          6          7       8       9        10     11        12    13          14          15         16
    // SELECT posX, posY, posZ, orientation, mapId, displayId, itemCache, bytes1, bytes2, guildId, flags, dynFlags, time, corpseType, instanceId, phaseMask, guid FROM corpse WHERE mapId = ? AND instanceId = ?
    PreparedQueryResult result = CharacterDatabase.Query(stmt);
    if (!result)
        return;

    do
    {
        Field* fields = result->Fetch();
        CorpseType type = CorpseType(fields[13].Get<uint8>());
        uint32 guid = fields[16].Get<uint32>();
        if (type >= MAX_CORPSE_TYPE || type == CORPSE_BONES)
        {
            LOG_ERROR("maps", "Corpse (guid: {}) have wrong corpse type ({}), not loading.", guid, type);
            continue;
        }

        Corpse* corpse = new Corpse(type);

        if (!corpse->LoadCorpseFromDB(GenerateLowGuid<HighGuid::Corpse>(), fields))
        {
            delete corpse;
            continue;
        }

        AddCorpse(corpse);

        corpse->UpdatePositionData();
    } while (result->NextRow());
}

void Map::DeleteCorpseData()
{
    // DELETE FROM corpse WHERE mapId = ? AND instanceId = ?
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CORPSES_FROM_MAP);
    stmt->SetData(0, GetId());
    stmt->SetData(1, GetInstanceId());
    CharacterDatabase.Execute(stmt);
}

std::string Map::GetDebugInfo() const
{
    std::stringstream sstr;
    sstr << std::boolalpha
        << "Id: " << GetId() << " InstanceId: " << GetInstanceId() << " Difficulty: " << std::to_string(GetDifficulty())
        << " HasPlayers: " << HavePlayers();
    return sstr.str();
}

uint32 Map::GetCreatedGridsCount()
{
    return _mapGridManager.GetCreatedGridsCount();
}

uint32 Map::GetLoadedGridsCount()
{
    return _mapGridManager.GetLoadedGridsCount();
}

uint32 Map::GetCreatedCellsInGridCount(uint16 const x, uint16 const y)
{
    return _mapGridManager.GetCreatedCellsInGridCount(x, y);
}

uint32 Map::GetCreatedCellsInMapCount()
{
    return _mapGridManager.GetCreatedCellsInMapCount();
}

std::string InstanceMap::GetDebugInfo() const
{
    std::stringstream sstr;
    sstr << Map::GetDebugInfo() << "\n"
        << std::boolalpha
        << "ScriptId: " << GetScriptId() << " ScriptName: " << GetScriptName();
    return sstr.str();
}
