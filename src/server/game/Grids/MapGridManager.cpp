#include "MapGridManager.h"
#include "GridObjectLoader.h"
#include "GridTerrainLoader.h"
#include "Log.h"
#include "MapTileScope.h"

bool MapGridManager::CreateGrid(uint16 const x, uint16 const y)
{
    std::lock_guard<std::mutex> guard(_gridLock);
    if (IsGridCreated(x, y))
        return true;

    MapTileScope const* scope = _tileScope.load(std::memory_order_acquire);
    if (scope && scope->IsRestricted() && !scope->Contains(x, y))
    {
        if (IsValidGridCoordinates(x, y))
        {
            std::size_t const bit = static_cast<std::size_t>(y) * MAX_NUMBER_OF_GRIDS + x;
            if (!_loggedOutOfScopeGrids.test(bit))
            {
                _loggedOutOfScopeGrids.set(bit);
                LOG_WARN("maps", "MapGridManager::CreateGrid: rejecting out-of-scope tile [{}, {}] on map {}", x, y, _map->GetId());
            }
        }

        return false;
    }

    // If we are an instance, ensure parent map has already created the grid before proceeding.
    // Note: grid loading is locked and is safe across multiple map threads in the
    // event of multiple child maps attempting to create the same parent map grid
    if (_map->GetInstanceId() != 0)
    {
        Map* parentMap = const_cast<Map*>(_map->GetParent());
        if (!parentMap->EnsureGridCreated(GridCoord(x, y)))
            return false;
    }

    std::unique_ptr<MapGridType> grid = std::make_unique<MapGridType>(x, y);
    grid->link(_map);

    // Terrain is loading during create (should/can we move this to LoadGrid?)
    GridTerrainLoader loader(*grid, _map);
    loader.LoadTerrain();

    _mapGrid[x][y] = std::move(grid);

    ++_createdGridsCount;
    return true;
}

// Loads objects, terrain already loaded in CreateGrid
bool MapGridManager::LoadGrid(uint16 const x, uint16 const y)
{
    MapGridType* grid = GetGrid(x, y);
    if (!grid || grid->IsObjectDataLoaded())
        return false;

    // Must mark as loaded first, as GridObjectLoader spawning objects can attempt to recursively load the grid
    grid->SetObjectDataLoaded();

    GridObjectLoader loader(*grid, _map);
    loader.LoadAllCellsInGrid();

    ++_loadedGridsCount;
    return true;
}

void MapGridManager::UnloadGrid(uint16 const x, uint16 const y, bool force)
{
    MapTileScope const* scope = _tileScope.load(std::memory_order_acquire);
    if (!force && scope && scope->IsFrozen() && (!scope->IsRestricted() || scope->Contains(x, y)))
        return;

    MapGridType* grid = GetGrid(x, y);
    if (!grid)
        return;

    {
        GridObjectCleaner worker;
        TypeContainerVisitor<GridObjectCleaner, GridTypeMapContainer> visitor(worker);
        grid->VisitAllCells(visitor);
    }

    _map->RemoveAllObjectsInRemoveList();

    {
        GridObjectUnloader worker;
        TypeContainerVisitor<GridObjectUnloader, GridTypeMapContainer> visitor(worker);
        grid->VisitAllCells(visitor);
    }

    _mapGrid[x][y] = nullptr;
}

bool MapGridManager::IsGridCreated(uint16 const x, uint16 const y) const
{
    if (!MapGridManager::IsValidGridCoordinates(x, y))
        return false;

    return _mapGrid[x][y].get();
}

bool MapGridManager::IsGridLoaded(uint16 const x, uint16 const y) const
{
    if (!MapGridManager::IsValidGridCoordinates(x, y))
        return false;

    return _mapGrid[x][y].get() && _mapGrid[x][y]->IsObjectDataLoaded();
}

MapGridType* MapGridManager::GetGrid(uint16 const x, uint16 const y)
{
    if (!MapGridManager::IsValidGridCoordinates(x, y))
        return nullptr;

    return _mapGrid[x][y].get();
}

uint32 MapGridManager::GetCreatedGridsCount()
{
    return _createdGridsCount;
}

uint32 MapGridManager::GetLoadedGridsCount()
{
    return _loadedGridsCount;
}

uint32 MapGridManager::GetCreatedCellsInGridCount(uint16 const x, uint16 const y)
{
    MapGridType* grid = GetGrid(x, y);
    if (grid)
        return grid->GetCreatedCellsCount();

    return 0;
}

uint32 MapGridManager::GetCreatedCellsInMapCount()
{
    uint32 count = 0;
    for (uint32 gridX = 0; gridX < MAX_NUMBER_OF_GRIDS; ++gridX)
    {
        for (uint32 gridY = 0; gridY < MAX_NUMBER_OF_GRIDS; ++gridY)
        {
            if (MapGridType* grid = GetGrid(gridX, gridY))
                count += grid->GetCreatedCellsCount();
        }
    }
    return count;
}

bool MapGridManager::IsGridsFullyCreated() const
{
    MapTileScope const* scope = _tileScope.load(std::memory_order_acquire);
    uint32 const targetCount = (scope && scope->IsRestricted()) ? scope->AllowedTileCount() : (MAX_NUMBER_OF_GRIDS * MAX_NUMBER_OF_GRIDS);
    return _createdGridsCount >= targetCount;
}

bool MapGridManager::IsGridsFullyLoaded() const
{
    MapTileScope const* scope = _tileScope.load(std::memory_order_acquire);
    uint32 const targetCount = (scope && scope->IsRestricted()) ? scope->AllowedTileCount() : (MAX_NUMBER_OF_GRIDS * MAX_NUMBER_OF_GRIDS);
    return _loadedGridsCount >= targetCount;
}

void MapGridManager::SetTileScope(MapTileScope const* scope)
{
    std::lock_guard<std::mutex> guard(_gridLock);
    _tileScope.store(scope, std::memory_order_release);
    _loggedOutOfScopeGrids.reset();
}
