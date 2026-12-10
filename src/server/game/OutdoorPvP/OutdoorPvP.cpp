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

#include "OutdoorPvP.h"
#include "CellImpl.h"
#include "GridNotifiers.h"
#include "Group.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "OutdoorPvPMgr.h"
#include "Transport.h"
#include "World.h"
#include "WorldPacket.h"
#include <atomic>
#include <shared_mutex>
#include <unordered_set>

namespace
{
struct DynamicOutdoorPvPGridCell
{
    std::set<ObjectGuid::LowType> Creatures;
    std::set<ObjectGuid::LowType> GameObjects;
};

struct DynamicOutdoorPvPSpawnRegistry
{
    std::shared_mutex Lock;
    std::atomic<uint32> ActiveCount{ 0 };
    std::atomic<uint32> SuppressedCount{ 0 };
    std::unordered_map<ObjectGuid::LowType, CreatureData const*> Creatures;
    std::unordered_map<ObjectGuid::LowType, GameObjectData const*> GameObjects;
    std::unordered_map<uint32, std::unordered_map<uint32, DynamicOutdoorPvPGridCell>> GridSpawns;
    std::unordered_set<ObjectGuid::LowType> SuppressedCreatures;
    std::vector<std::unique_ptr<CreatureData>> DeferredRetiredCreatures;
    std::vector<std::unique_ptr<GameObjectData>> DeferredRetiredGameObjects;
};

DynamicOutdoorPvPSpawnRegistry& GetDynamicSpawnRegistry()
{
    static DynamicOutdoorPvPSpawnRegistry registry;
    return registry;
}

void RegisterDynamicCreatureGridLocked(DynamicOutdoorPvPSpawnRegistry& registry, ObjectGuid::LowType spawnId, CreatureData const* data)
{
    uint8 mask = data->spawnMask;
    for (uint8 i = 0; mask != 0; ++i, mask >>= 1)
    {
        if (mask & 1)
        {
            GridCoord gridCoord = Acore::ComputeGridCoord(data->posX, data->posY);
            registry.GridSpawns[MAKE_PAIR32(data->mapid, i)][gridCoord.GetId()].Creatures.insert(spawnId);
        }
    }
}

void UnregisterDynamicCreatureGridLocked(DynamicOutdoorPvPSpawnRegistry& registry, ObjectGuid::LowType spawnId, CreatureData const* data)
{
    uint8 mask = data->spawnMask;
    for (uint8 i = 0; mask != 0; ++i, mask >>= 1)
    {
        if (mask & 1)
        {
            auto mapItr = registry.GridSpawns.find(MAKE_PAIR32(data->mapid, i));
            if (mapItr == registry.GridSpawns.end())
                continue;

            GridCoord gridCoord = Acore::ComputeGridCoord(data->posX, data->posY);
            auto gridItr = mapItr->second.find(gridCoord.GetId());
            if (gridItr == mapItr->second.end())
                continue;

            gridItr->second.Creatures.erase(spawnId);
        }
    }
}

void RegisterDynamicGameObjectGridLocked(DynamicOutdoorPvPSpawnRegistry& registry, ObjectGuid::LowType spawnId, GameObjectData const* data)
{
    uint8 mask = data->spawnMask;
    for (uint8 i = 0; mask != 0; ++i, mask >>= 1)
    {
        if (mask & 1)
        {
            GridCoord gridCoord = Acore::ComputeGridCoord(data->posX, data->posY);
            registry.GridSpawns[MAKE_PAIR32(data->mapid, i)][gridCoord.GetId()].GameObjects.insert(spawnId);
        }
    }
}

void UnregisterDynamicGameObjectGridLocked(DynamicOutdoorPvPSpawnRegistry& registry, ObjectGuid::LowType spawnId, GameObjectData const* data)
{
    uint8 mask = data->spawnMask;
    for (uint8 i = 0; mask != 0; ++i, mask >>= 1)
    {
        if (mask & 1)
        {
            auto mapItr = registry.GridSpawns.find(MAKE_PAIR32(data->mapid, i));
            if (mapItr == registry.GridSpawns.end())
                continue;

            GridCoord gridCoord = Acore::ComputeGridCoord(data->posX, data->posY);
            auto gridItr = mapItr->second.find(gridCoord.GetId());
            if (gridItr == mapItr->second.end())
                continue;

            gridItr->second.GameObjects.erase(spawnId);
        }
    }
}
} // namespace

OPvPCapturePoint::OPvPCapturePoint(OutdoorPvP* pvp) :
    _pvp(pvp)
{
}

bool OPvPCapturePoint::HandlePlayerEnter(Player* player)
{
    if (_capturePoint)
    {
        player->SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldState1, 1);
        player->SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldstate2, (uint32)std::ceil((_value + _maxValue) / (2 * _maxValue) * 100.0f));
        player->SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldstate3, _neutralValuePct);
    }

    return _activePlayers[player->GetTeamId()].insert(player->GetGUID()).second;
}

void OPvPCapturePoint::HandlePlayerLeave(Player* player)
{
    if (_capturePoint)
    {
        player->SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldState1, 0);
    }

    _activePlayers[player->GetTeamId()].erase(player->GetGUID());
}

void OPvPCapturePoint::SendChangePhase()
{
    if (!_capturePoint)
        return;

    // send this too, sometimes the slider disappears, dunno why :(
    SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldState1, 1);

    // send these updates to only the ones in this objective
    SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldstate2, (uint32)std::ceil((_value + _maxValue) / (2 * _maxValue) * 100.0f));

    // send this too, sometimes it resets :S
    SendUpdateWorldState(_capturePoint->GetGOInfo()->capturePoint.worldstate3, _neutralValuePct);
}

void OPvPCapturePoint::AddGO(uint32 type, ObjectGuid::LowType guid, uint32 entry)
{
    if (!entry)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(guid);
        if (!data)
        {
            return;
        }

        entry = data->id;
    }

    _objects[type] = guid;
    _objectTypes[_objects[type]] = type;
}

void OPvPCapturePoint::AddCre(uint32 type, ObjectGuid::LowType guid, uint32 entry)
{
    if (!entry)
    {
        CreatureData const* data = sObjectMgr->GetCreatureData(guid);
        if (!data)
        {
            return;
        }

        entry = data->id;
    }

    _creatures[type] = guid;
    _creatureTypes[_creatures[type]] = type;
}

bool OPvPCapturePoint::AddObject(uint32 type, uint32 entry, uint32 map, float x, float y, float z, float o, float rotation0, float rotation1, float rotation2, float rotation3)
{
    if (ObjectGuid::LowType guid = _pvp->AddDynamicGameObjectData(entry, map, x, y, z, o, 0, rotation0, rotation1, rotation2, rotation3))
    {
        AddGO(type, guid, entry);
        return true;
    }

    return false;
}

bool OPvPCapturePoint::AddCreature(uint32 type, uint32 entry, uint32 map, float x, float y, float z, float o, uint32 spawntimeDelay)
{
    if (ObjectGuid::LowType guid = _pvp->AddDynamicCreatureData(entry, map, x, y, z, o, spawntimeDelay))
    {
        AddCre(type, guid, entry);
        return true;
    }

    return false;
}

bool OPvPCapturePoint::SetCapturePointData(uint32 entry, uint32 map, float x, float y, float z, float o, float rotation0, float rotation1, float rotation2, float rotation3)
{
    LOG_DEBUG("outdoorpvp", "Creating capture point {}", entry);

    // check info existence
    GameObjectTemplate const* goinfo = sObjectMgr->GetGameObjectTemplate(entry);
    if (!goinfo || goinfo->type != GAMEOBJECT_TYPE_CAPTURE_POINT)
    {
        LOG_ERROR("outdoorpvp", "OutdoorPvP: GO {} is not capture point!", entry);
        return false;
    }

    m_capturePointSpawnId = _pvp->AddDynamicGameObjectData(entry, map, x, y, z, o, 0, rotation0, rotation1, rotation2, rotation3);
    if (!m_capturePointSpawnId)
        return false;

    // get the needed values from goinfo
    _maxValue = (float)goinfo->capturePoint.maxTime;
    _maxSpeed = _maxValue / float(goinfo->capturePoint.minTime ? goinfo->capturePoint.minTime : 60);
    _neutralValuePct = goinfo->capturePoint.neutralPercent;
    _minValue = CalculatePct(_maxValue, _neutralValuePct);
    return true;
}

bool OPvPCapturePoint::DelCreature(uint32 type)
{
    ObjectGuid::LowType spawnId = _creatures[type];
    if (!spawnId)
    {
        LOG_DEBUG("outdoorpvp", "OutdoorPvP: Creature type {} was already deleted", type);
        return false;
    }

    auto bounds = _pvp->GetMap()->GetCreatureBySpawnIdStore().equal_range(spawnId);
    for (auto itr = bounds.first; itr != bounds.second;)
    {
        // can happen when closing the core
        Creature* c = itr->second;
        ++itr;

        // Don't save respawn time
        c->SetRespawnTime(0);
        c->RemoveCorpse();
        c->AddObjectToRemoveList();
    }

    LOG_DEBUG("outdoorpvp", "OutdoorPvP: Deleting creature type {}", type);

    // explicit removal from map
    // beats me why this is needed, but with the recent removal "cleanup" some creatures stay in the map if "properly" deleted
    // so this is a big fat workaround, if AddObjectToRemoveList and DoDelayedMovesAndRemoves worked correctly, this wouldn't be needed
    //if (Map* map = sMapMgr->FindMap(cr->GetMapId()))
    //    map->Remove(cr, false);
    // delete respawn time for this creature
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CREATURE_RESPAWN);
    stmt->SetData(0, spawnId);
    stmt->SetData(1, _pvp->GetMap()->GetId());
    stmt->SetData(2, 0);  // instance id, always 0 for world maps
    CharacterDatabase.Execute(stmt);

    _pvp->DeleteDynamicCreatureData(spawnId);
    _creatureTypes[_creatures[type]] = 0;
    _creatures[type] = 0;
    return true;
}

bool OPvPCapturePoint::DelObject(uint32 type)
{
    ObjectGuid::LowType spawnId = _objects[type];
    if (!spawnId)
        return false;

    auto bounds = _pvp->GetMap()->GetGameObjectBySpawnIdStore().equal_range(spawnId);
    for (auto itr = bounds.first; itr != bounds.second;)
    {
        GameObject* go = itr->second;
        ++itr;
        // Don't save respawn time
        go->SetRespawnTime(0);
        go->Delete();
    }

    _pvp->DeleteDynamicGameObjectData(spawnId);
    _objectTypes[_objects[type]] = 0;
    _objects[type] = 0;
    return true;
}

bool OPvPCapturePoint::DelCapturePoint()
{
    if (_capturePoint)
    {
        _capturePoint->SetRespawnTime(0);                                 // not save respawn time
        _capturePoint->Delete();
    }

    _pvp->DeleteDynamicGameObjectData(m_capturePointSpawnId);
    m_capturePointSpawnId = 0;

    return true;
}

void OPvPCapturePoint::DeleteSpawns()
{
    for (auto const& [type, guid] : _objects)
    {
        DelObject(type);
    }

    for (auto const& [type, guid] : _creatures)
    {
        DelCreature(type);
    }

    DelCapturePoint();
}

void OutdoorPvP::DeleteSpawns()
{
    // Remove script from any registered gameobjects/creatures
    for (auto& itr : _goScriptStore)
    {
        if (GameObject* go = itr.second)
            go->ClearZoneScript();
    }

    _goScriptStore.clear();

    for (auto& itr : _creatureScriptStore)
    {
        if (Creature* creature = itr.second)
            creature->ClearZoneScript();
    }

    _creatureScriptStore.clear();

    for (auto& capturePoint : _capturePoints)
    {
        capturePoint.second->DeleteSpawns();
        delete capturePoint.second;
    }

    _capturePoints.clear();

    {
        std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);

        if (!_dynamicCreatureData.empty() || !_dynamicGameObjectData.empty() || !_suppressedGridCreatures.empty())
        {
            auto& registry = GetDynamicSpawnRegistry();
            std::unique_lock<std::shared_mutex> lock(registry.Lock);

            for (auto& [spawnId, data] : _dynamicCreatureData)
            {
                UnregisterDynamicCreatureGridLocked(registry, spawnId, data.get());
                registry.Creatures.erase(spawnId);
                _retiredCreatureData.push_back(std::move(data));
            }

            for (auto& [spawnId, data] : _dynamicGameObjectData)
            {
                UnregisterDynamicGameObjectGridLocked(registry, spawnId, data.get());
                registry.GameObjects.erase(spawnId);
                _retiredGameObjectData.push_back(std::move(data));
            }

            for (ObjectGuid::LowType spawnId : _suppressedGridCreatures)
                registry.SuppressedCreatures.erase(spawnId);

            registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
            registry.SuppressedCount.store(static_cast<uint32>(registry.SuppressedCreatures.size()), std::memory_order_release);
        }

        _dynamicCreatureData.clear();
        _dynamicGameObjectData.clear();
        _suppressedGridCreatures.clear();
    }
}

OutdoorPvP::OutdoorPvP() = default;

OutdoorPvP::~OutdoorPvP()
{
    DeleteSpawns();
    SweepRetiredDynamicData();

    std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
    if (!_retiredCreatureData.empty() || !_retiredGameObjectData.empty())
    {
        auto& registry = GetDynamicSpawnRegistry();
        std::unique_lock<std::shared_mutex> lock(registry.Lock);
        for (auto& data : _retiredCreatureData)
            registry.DeferredRetiredCreatures.push_back(std::move(data));

        for (auto& data : _retiredGameObjectData)
            registry.DeferredRetiredGameObjects.push_back(std::move(data));

        _retiredCreatureData.clear();
        _retiredGameObjectData.clear();
    }
}

void OutdoorPvP::HandlePlayerEnterZone(Player* player, uint32 /*zone*/)
{
    _players[player->GetTeamId()].insert(player->GetGUID());
}

void OutdoorPvP::HandlePlayerLeaveZone(Player* player, uint32 /*zone*/)
{
    // inform the objectives of the leaving
    for (auto& _capturePoint : _capturePoints)
    {
        _capturePoint.second->HandlePlayerLeave(player);
    }

    // remove the world state information from the player (we can't keep everyone up to date, so leave out those who are not in the concerning zones)
    if (!player->GetSession()->PlayerLogout())
    {
        SendRemoveWorldStates(player);
    }

    _players[player->GetTeamId()].erase(player->GetGUID());
    LOG_DEBUG("outdoorpvp", "OutdoorPvP: Player {} left an outdoorpvp zone", player->GetName());
}

void OutdoorPvP::HandlePlayerResurrects(Player* /*player*/, uint32 /*zone*/)
{
}

bool OutdoorPvP::Update(uint32 diff)
{
    SweepRetiredDynamicData();

    bool objective_changed = false;
    for (auto& capturePoint : _capturePoints)
    {
        if (capturePoint.second->Update(diff))
            objective_changed = true;
    }

    return objective_changed;
}

bool OPvPCapturePoint::Update(uint32 diff)
{
    if (!_capturePoint)
        return false;

    auto radius = (float)_capturePoint->GetGOInfo()->capturePoint.radius;

    for (auto const& activePlayer : _activePlayers)
    {
        for (auto itr = activePlayer.begin(); itr != activePlayer.end();)
        {
            ObjectGuid playerGuid = *itr;
            ++itr;

            if (Player* player = ObjectAccessor::FindPlayer(playerGuid))
                if (!_capturePoint->IsWithinDistInMap(player, radius) || !player->IsOutdoorPvPActive())
                    HandlePlayerLeave(player);
        }
    }

    std::list<Player*> players;
    Acore::AnyPlayerInObjectRangeCheck checker(_capturePoint, radius);
    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(_capturePoint, players, checker);
    Cell::VisitObjects(_capturePoint, searcher, radius);

    for (auto& itr : players)
    {
        Player* const player = itr;
        if (player->IsOutdoorPvPActive())
        {
            if (_activePlayers[player->GetTeamId()].insert(player->GetGUID()).second)
                HandlePlayerEnter(itr);
        }
    }

    // get the difference of numbers
    float factDiff = (((float)_activePlayers[0].size() - (float)_activePlayers[1].size()) * float(diff) / OUTDOORPVP_OBJECTIVE_UPDATE_INTERVAL) * sWorld->getFloatConfig(CONFIG_OUTDOOR_PVP_CAPTURE_RATE);
    if (factDiff == 0.f)
        return false;

    TeamId ChallengerId = TEAM_NEUTRAL;
    float maxDiff = (_maxSpeed * float(diff)) * sWorld->getFloatConfig(CONFIG_OUTDOOR_PVP_CAPTURE_RATE);

    if (factDiff < 0.f)
    {
        // horde is in majority, but it's already horde-controlled -> no change
        if (_state == OBJECTIVESTATE_HORDE && _value <= -_maxValue)
            return false;

        if (factDiff < -maxDiff)
            factDiff = -maxDiff;

        ChallengerId = TEAM_HORDE;
    }
    else
    {
        // ally is in majority, but it's already ally-controlled -> no change
        if (_state == OBJECTIVESTATE_ALLIANCE && _value >= _maxValue)
            return false;

        if (factDiff > maxDiff)
            factDiff = maxDiff;

        ChallengerId = TEAM_ALLIANCE;
    }

    float oldValue = _value;
    TeamId oldTeam = _team;

    _oldState = _state;
    _value += factDiff;

    if (_value < -_minValue) // red
    {
        if (_value < -_maxValue)
        {
            _value = -_maxValue;
        }

        _state = OBJECTIVESTATE_HORDE;
        _team = TEAM_HORDE;
    }
    else if (_value > _minValue) // blue
    {
        if (_value > _maxValue)
        {
            _value = _maxValue;
        }

        _state = OBJECTIVESTATE_ALLIANCE;
        _team = TEAM_ALLIANCE;
    }
    else if (oldValue * _value <= 0) // grey, go through mid-point
    {
        // if challenger is ally, then n->a challenge
        if (ChallengerId == TEAM_ALLIANCE)
        {
            _state = OBJECTIVESTATE_NEUTRAL_ALLIANCE_CHALLENGE;
        }
        else if (ChallengerId == TEAM_HORDE) // if challenger is horde, then n->h challenge
        {
            _state = OBJECTIVESTATE_NEUTRAL_HORDE_CHALLENGE;
        }

        _team = TEAM_NEUTRAL;
    }
    else // grey, did not go through mid-point
    {
        // old phase and current are on the same side, so one team challenges the other
        if (ChallengerId == TEAM_ALLIANCE && (_oldState == OBJECTIVESTATE_HORDE || _oldState == OBJECTIVESTATE_NEUTRAL_HORDE_CHALLENGE))
        {
            _state = OBJECTIVESTATE_HORDE_ALLIANCE_CHALLENGE;
        }
        else if (ChallengerId == TEAM_HORDE && (_oldState == OBJECTIVESTATE_ALLIANCE || _oldState == OBJECTIVESTATE_NEUTRAL_ALLIANCE_CHALLENGE))
        {
            _state = OBJECTIVESTATE_ALLIANCE_HORDE_CHALLENGE;
        }

        _team = TEAM_NEUTRAL;
    }

    if (_value != oldValue)
    {
        SendChangePhase();
    }

    if (_oldState != _state)
    {
        if (oldTeam != _team)
        {
            ChangeTeam(oldTeam);
        }

        ChangeState();
        return true;
    }

    return false;
}

void OutdoorPvP::SendUpdateWorldState(uint32 field, uint32 value)
{
    if (_sendUpdate)
        for (auto const& _player : _players)
            for (auto itr : _player)
                if (Player* const player = ObjectAccessor::FindPlayer(itr))
                    player->SendUpdateWorldState(field, value);
}

void OPvPCapturePoint::SendUpdateWorldState(uint32 field, uint32 value)
{
    for (auto const& activePlayer : _activePlayers)
    {
        // send to all players present in the area
        for (auto itr : activePlayer)
            if (Player* const player = ObjectAccessor::FindPlayer(itr))
                player->SendUpdateWorldState(field, value);
    }
}

void OPvPCapturePoint::SendObjectiveComplete(uint32 id, ObjectGuid guid)
{
    uint32 team;
    switch (_state)
    {
        case OBJECTIVESTATE_ALLIANCE:
            team = 0;
            break;
        case OBJECTIVESTATE_HORDE:
            team = 1;
            break;
        default:
            return;
    }

    // send to all players present in the area
    for (auto itr : _activePlayers[team])
        if (Player* const player = ObjectAccessor::FindPlayer(itr))
            player->KilledMonsterCredit(id, guid);
}

void OutdoorPvP::HandleKill(Player* killer, Unit* killed)
{
    ASSERT(killer);

    if (Group* group = killer->GetGroup())
    {
        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* groupGuy = itr->GetSource();
            if (!groupGuy)
                continue;

            // skip if too far away
            if (!groupGuy->IsAtGroupRewardDistance(killed) && killer != groupGuy)
                continue;

            // creature kills must be notified, even if not inside objective / not outdoor pvp active
            // player kills only count if active and inside objective
            if ((groupGuy->IsOutdoorPvPActive() && IsInsideObjective(groupGuy)) || killed->IsCreature())
            {
                HandleKillImpl(groupGuy, killed);
            }
        }
    }
    else
    {
        // creature kills must be notified, even if not inside objective / not outdoor pvp active
        if ((killer->IsOutdoorPvPActive() && IsInsideObjective(killer)) || killed->IsCreature())
        {
            HandleKillImpl(killer, killed);
        }
    }
}

bool OutdoorPvP::IsInsideObjective(Player* player) const
{
    for (auto& capturePoint : _capturePoints)
        if (capturePoint.second->IsInsideObjective(player))
            return true;

    return false;
}

bool OPvPCapturePoint::IsInsideObjective(Player* player) const
{
    PlayerSet const& plSet = _activePlayers[player->GetTeamId()];
    return plSet.find(player->GetGUID()) != plSet.end();
}

bool OutdoorPvP::HandleCustomSpell(Player* player, uint32 spellId, GameObject* go)
{
    for (auto& capturePoint : _capturePoints)
        if (capturePoint.second->HandleCustomSpell(player, spellId, go))
            return true;

    return false;
}

bool OPvPCapturePoint::HandleCustomSpell(Player* /*player*/, uint32 /*spellId*/, GameObject* /*go*/)
{
    return false;
}

bool OutdoorPvP::HandleOpenGo(Player* player, GameObject* go)
{
    for (auto& capturePoint : _capturePoints)
        if (capturePoint.second->HandleOpenGo(player, go) >= 0)
            return true;

    return false;
}

bool OutdoorPvP::HandleGossipOption(Player* player, Creature* creature, uint32 id)
{
    for (auto& capturePoint : _capturePoints)
        if (capturePoint.second->HandleGossipOption(player, creature, id))
            return true;

    return false;
}

bool OutdoorPvP::CanTalkTo(Player* player, Creature* c, GossipMenuItems const& gso)
{
    for (auto& capturePoint : _capturePoints)
        if (capturePoint.second->CanTalkTo(player, c, gso))
            return true;

    return false;
}

bool OutdoorPvP::HandleDropFlag(Player* player, uint32 id)
{
    for (auto& capturePoint : _capturePoints)
        if (capturePoint.second->HandleDropFlag(player, id))
            return true;

    return false;
}

bool OPvPCapturePoint::HandleGossipOption(Player* /*player*/, Creature* /*creature*/, uint32 /*id*/)
{
    return false;
}

bool OPvPCapturePoint::CanTalkTo(Player* /*player*/, Creature* /*c*/, GossipMenuItems const& /*gso*/)
{
    return false;
}

bool OPvPCapturePoint::HandleDropFlag(Player* /*player*/, uint32 /*id*/)
{
    return false;
}

int32 OPvPCapturePoint::HandleOpenGo(Player* /*player*/, GameObject* go)
{
    auto const itr = _objectTypes.find(go->GetSpawnId());
    if (itr != _objectTypes.end())
    {
        return (int32)itr->second;
    }

    return -1;
}

void OPvPCapturePoint::SetSlider(float slider)
{
    _value = std::clamp<float>(slider, -_maxValue, _maxValue);
}

bool OutdoorPvP::HandleAreaTrigger(Player* /*player*/, uint32 /*trigger*/)
{
    return false;
}

void OutdoorPvP::BroadcastPacket(WorldPacket& data) const
{
    // This is faster than sWorld->SendZoneMessage
    for (auto const& playerSet : _players)
        for (auto itr : playerSet)
            if (Player* const player = ObjectAccessor::FindPlayer(itr))
                player->SendDirectMessage(&data);
}

void OutdoorPvP::RegisterZone(uint32 zoneId)
{
    sOutdoorPvPMgr->AddZone(zoneId, this);
}

bool OutdoorPvP::HasPlayer(Player const* player) const
{
    PlayerSet const& plSet = _players[player->GetTeamId()];
    return plSet.find(player->GetGUID()) != plSet.end();
}

void OutdoorPvP::TeamCastSpell(TeamId team, int32 spellId, Player* sameMapPlr)
{
    if (spellId > 0)
    {
        for (auto itr : _players[team])
            if (Player* const player = ObjectAccessor::FindPlayer(itr))
                if (!sameMapPlr || sameMapPlr->FindMap() == player->FindMap())
                    player->CastSpell(player, (uint32)spellId, true);
    }
    else
    {
        for (auto itr : _players[team])
            if (Player* const player = ObjectAccessor::FindPlayer(itr))
                if (!sameMapPlr || sameMapPlr->FindMap() == player->FindMap())
                    player->RemoveAura((uint32) - spellId); // by stack?
    }
}

void OutdoorPvP::TeamApplyBuff(TeamId teamId, uint32 spellId, uint32 spellId2, Player* sameMapPlr)
{
    TeamCastSpell(teamId, (int32)spellId, sameMapPlr);
    TeamCastSpell(teamId == TEAM_ALLIANCE ? TEAM_HORDE : TEAM_ALLIANCE, spellId2 ? -(int32)spellId2 : -(int32)spellId, sameMapPlr);
}

void OutdoorPvP::OnGameObjectCreate(GameObject* go)
{
    GoScriptPair sp(go->GetGUID().GetCounter(), go);
    _goScriptStore.insert(sp);

    if (go->GetGoType() != GAMEOBJECT_TYPE_CAPTURE_POINT)
    {
        return;
    }

    if (OPvPCapturePoint* cp = GetCapturePoint(go->GetSpawnId()))
    {
        cp->_capturePoint = go;
    }
}

void OutdoorPvP::OnGameObjectRemove(GameObject* go)
{
    _goScriptStore.erase(go->GetGUID().GetCounter());

    if (go->GetGoType() != GAMEOBJECT_TYPE_CAPTURE_POINT)
    {
        return;
    }

    if (OPvPCapturePoint* cp = GetCapturePoint(go->GetSpawnId()))
    {
        cp->_capturePoint = nullptr;
    }
}

void OutdoorPvP::OnCreatureCreate(Creature* creature)
{
    CreatureScriptPair sp(creature->GetGUID().GetCounter(), creature);
    _creatureScriptStore.insert(sp);
}

void OutdoorPvP::OnCreatureRemove(Creature* creature)
{
    _creatureScriptStore.erase(creature->GetGUID().GetCounter());
}

void OutdoorPvP::SetMapFromZone(uint32 zone)
{
    AreaTableEntry const* areaTable = sAreaTableStore.LookupEntry(zone);
    ASSERT(areaTable);

    Map* map = sMapMgr->CreateBaseMap(areaTable->mapid);
    ASSERT(!map->Instanceable());
    _map = map;
}

OPvPCapturePoint* OutdoorPvP::GetCapturePoint(ObjectGuid::LowType spawnId) const
{
    auto const itr = _capturePoints.find(spawnId);
    if (itr != _capturePoints.end())
    {
        return itr->second;
    }

    return nullptr;
}

ObjectGuid::LowType OutdoorPvP::AddDynamicGameObjectData(uint32 entry, uint32 mapId, float x, float y, float z, float o,
    uint32 spawntimeDelay, float rotation0, float rotation1, float rotation2, float rotation3)
{
    GameObjectTemplate const* goinfo = sObjectMgr->GetGameObjectTemplate(entry);
    if (!goinfo)
        return 0;

    Map* map = _map && _map->GetId() == mapId ? _map : sMapMgr->CreateBaseMap(mapId);
    if (!map)
        return 0;

    ObjectGuid::LowType const spawnId = sObjectMgr->GenerateGameObjectSpawnId();

    std::unique_ptr<GameObjectData> data = std::make_unique<GameObjectData>();
    data->spawnId       = spawnId;
    data->id            = entry;
    data->mapid         = mapId;
    data->posX          = x;
    data->posY          = y;
    data->posZ          = z;
    data->orientation   = o;
    data->rotation.x    = rotation0;
    data->rotation.y    = rotation1;
    data->rotation.z    = rotation2;
    data->rotation.w    = rotation3;
    data->spawntimesecs = spawntimeDelay;
    data->animprogress  = 100;
    data->spawnMask     = 1;
    data->go_state      = GO_STATE_READY;
    data->phaseMask     = PHASEMASK_NORMAL;
    data->artKit        = goinfo->type == GAMEOBJECT_TYPE_CAPTURE_POINT ? 21 : 0;
    data->dbData        = false;
    data->spawnGroupId  = 0;

    GameObjectData const* rawData = data.get();
    {
        std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
        _dynamicGameObjectData[spawnId] = std::move(data);
    }

    {
        auto& registry = GetDynamicSpawnRegistry();
        std::unique_lock<std::shared_mutex> lock(registry.Lock);
        registry.GameObjects[spawnId] = rawData;
        RegisterDynamicGameObjectGridLocked(registry, spawnId, rawData);
        registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
    }

    if (!map->Instanceable() && map->IsGridLoaded(x, y))
    {
        GameObject* go = sObjectMgr->IsGameObjectStaticTransport(rawData->id) ? new StaticTransport() : new GameObject();
        if (!go->LoadGameObjectFromDB(spawnId, map))
        {
            LOG_ERROR("sql.sql", "OutdoorPvP::AddDynamicGameObjectData: cannot add gameobject entry {} to map", entry);
            delete go;

            {
                auto& registry = GetDynamicSpawnRegistry();
                std::unique_lock<std::shared_mutex> lock(registry.Lock);
                UnregisterDynamicGameObjectGridLocked(registry, spawnId, rawData);
                registry.GameObjects.erase(spawnId);
                registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
            }

            {
                std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
                _dynamicGameObjectData.erase(spawnId);
            }

            return 0;
        }
    }

    LOG_DEBUG("outdoorpvp", "OutdoorPvP::AddDynamicGameObjectData: spawnId {} entry {} map {} x {} y {} z {} o {}",
        spawnId, entry, mapId, x, y, z, o);

    return spawnId;
}

ObjectGuid::LowType OutdoorPvP::AddDynamicCreatureData(uint32 entry, uint32 mapId, float x, float y, float z, float o,
    uint32 spawntimeDelay)
{
    CreatureTemplate const* cInfo = sObjectMgr->GetCreatureTemplate(entry);
    if (!cInfo)
        return 0;

    uint32 const level = cInfo->minlevel == cInfo->maxlevel ? cInfo->minlevel : urand(cInfo->minlevel, cInfo->maxlevel);
    CreatureBaseStats const* stats = sObjectMgr->GetCreatureBaseStats(level, cInfo->unit_class);
    Map* map = _map && _map->GetId() == mapId ? _map : sMapMgr->CreateBaseMap(mapId);
    if (!map)
        return 0;

    ObjectGuid::LowType const spawnId = sObjectMgr->GenerateCreatureSpawnId();

    std::unique_ptr<CreatureData> data = std::make_unique<CreatureData>();
    data->spawnId         = spawnId;
    data->id              = entry;
    data->id2             = 0;
    data->id3             = 0;
    data->mapid           = mapId;
    data->displayid       = 0;
    data->equipmentId     = 0;
    data->posX            = x;
    data->posY            = y;
    data->posZ            = z;
    data->orientation     = o;
    data->spawntimesecs   = spawntimeDelay;
    data->wander_distance = 0;
    data->currentwaypoint = 0;
    data->curhealth       = stats->GenerateHealth(cInfo);
    data->curmana         = stats->GenerateMana(cInfo);
    data->movementType    = cInfo->MovementType;
    data->spawnMask       = 1;
    data->phaseMask       = PHASEMASK_NORMAL;
    data->dbData          = false;
    data->npcflag         = cInfo->npcflag;
    data->unit_flags      = cInfo->unit_flags;
    data->dynamicflags    = cInfo->dynamicflags;

    CreatureData const* rawData = data.get();
    {
        std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
        _dynamicCreatureData[spawnId] = std::move(data);
    }

    {
        auto& registry = GetDynamicSpawnRegistry();
        std::unique_lock<std::shared_mutex> lock(registry.Lock);
        registry.Creatures[spawnId] = rawData;
        RegisterDynamicCreatureGridLocked(registry, spawnId, rawData);
        registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
    }

    if (!map->Instanceable() && map->IsGridLoaded(x, y))
    {
        Creature* creature = new Creature();
        if (!creature->LoadCreatureFromDB(spawnId, map, true, true))
        {
            LOG_ERROR("sql.sql", "OutdoorPvP::AddDynamicCreatureData: Cannot add creature entry {} to map", entry);
            delete creature;

            {
                auto& registry = GetDynamicSpawnRegistry();
                std::unique_lock<std::shared_mutex> lock(registry.Lock);
                UnregisterDynamicCreatureGridLocked(registry, spawnId, rawData);
                registry.Creatures.erase(spawnId);
                registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
            }

            {
                std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
                _dynamicCreatureData.erase(spawnId);
            }

            return 0;
        }
    }

    return spawnId;
}

void OutdoorPvP::DeleteDynamicGameObjectData(ObjectGuid::LowType spawnId)
{
    if (!spawnId)
        return;

    std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
    auto itr = _dynamicGameObjectData.find(spawnId);
    if (itr == _dynamicGameObjectData.end())
        return;

    {
        auto& registry = GetDynamicSpawnRegistry();
        std::unique_lock<std::shared_mutex> lock(registry.Lock);
        UnregisterDynamicGameObjectGridLocked(registry, spawnId, itr->second.get());
        registry.GameObjects.erase(spawnId);
        registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
    }

    _retiredGameObjectData.push_back(std::move(itr->second));
    _dynamicGameObjectData.erase(itr);
}

void OutdoorPvP::DeleteDynamicCreatureData(ObjectGuid::LowType spawnId)
{
    if (!spawnId)
        return;

    std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
    auto itr = _dynamicCreatureData.find(spawnId);
    if (itr == _dynamicCreatureData.end())
        return;

    {
        auto& registry = GetDynamicSpawnRegistry();
        std::unique_lock<std::shared_mutex> lock(registry.Lock);
        UnregisterDynamicCreatureGridLocked(registry, spawnId, itr->second.get());
        registry.Creatures.erase(spawnId);
        registry.ActiveCount.store(static_cast<uint32>(registry.Creatures.size() + registry.GameObjects.size()), std::memory_order_release);
    }

    _retiredCreatureData.push_back(std::move(itr->second));
    _dynamicCreatureData.erase(itr);
}

void OutdoorPvP::SweepRetiredDynamicData()
{
    std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);

    if (!_retiredCreatureData.empty())
    {
        std::erase_if(_retiredCreatureData, [this](std::unique_ptr<CreatureData> const& data)
        {
            Map* targetMap = (_map && data->mapid == _map->GetId()) ? _map : sMapMgr->FindBaseMap(data->mapid);
            if (!targetMap)
                return true;

            auto const& creatureStore = targetMap->GetCreatureBySpawnIdStore();
            return creatureStore.find(data->spawnId) == creatureStore.end();
        });
    }

    if (!_retiredGameObjectData.empty())
    {
        std::erase_if(_retiredGameObjectData, [this](std::unique_ptr<GameObjectData> const& data)
        {
            Map* targetMap = (_map && data->mapid == _map->GetId()) ? _map : sMapMgr->FindBaseMap(data->mapid);
            if (!targetMap)
                return true;

            auto const& goStore = targetMap->GetGameObjectBySpawnIdStore();
            return goStore.find(data->spawnId) == goStore.end();
        });
    }
}

void OutdoorPvP::SuppressOwnedGridCreature(ObjectGuid::LowType spawnId)
{
    if (!spawnId)
        return;

    {
        std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
        _suppressedGridCreatures.insert(spawnId);
    }

    SuppressGridCreature(spawnId);
}

void OutdoorPvP::UnsuppressOwnedGridCreature(ObjectGuid::LowType spawnId)
{
    if (!spawnId)
        return;

    {
        std::lock_guard<std::mutex> dataGuard(_dynamicDataLock);
        _suppressedGridCreatures.erase(spawnId);
    }

    UnsuppressGridCreature(spawnId);
}

CreatureData const* OutdoorPvP::GetDynamicCreatureData(ObjectGuid::LowType spawnId)
{
    auto& registry = GetDynamicSpawnRegistry();
    if (registry.ActiveCount.load(std::memory_order_acquire) == 0)
        return nullptr;

    std::shared_lock<std::shared_mutex> lock(registry.Lock);
    auto itr = registry.Creatures.find(spawnId);
    return itr != registry.Creatures.end() ? itr->second : nullptr;
}

GameObjectData const* OutdoorPvP::GetDynamicGameObjectData(ObjectGuid::LowType spawnId)
{
    auto& registry = GetDynamicSpawnRegistry();
    if (registry.ActiveCount.load(std::memory_order_acquire) == 0)
        return nullptr;

    std::shared_lock<std::shared_mutex> lock(registry.Lock);
    auto itr = registry.GameObjects.find(spawnId);
    return itr != registry.GameObjects.end() ? itr->second : nullptr;
}

void OutdoorPvP::GetDynamicGridSpawns(uint16 mapId, uint8 spawnMode, uint32 gridId,
    std::set<ObjectGuid::LowType>& outCreatures, std::set<ObjectGuid::LowType>& outGameObjects)
{
    auto& registry = GetDynamicSpawnRegistry();
    if (registry.ActiveCount.load(std::memory_order_acquire) == 0)
        return;

    std::shared_lock<std::shared_mutex> lock(registry.Lock);
    auto mapItr = registry.GridSpawns.find(MAKE_PAIR32(mapId, spawnMode));
    if (mapItr == registry.GridSpawns.end())
        return;

    auto gridItr = mapItr->second.find(gridId);
    if (gridItr == mapItr->second.end())
        return;

    outCreatures.insert(gridItr->second.Creatures.begin(), gridItr->second.Creatures.end());
    outGameObjects.insert(gridItr->second.GameObjects.begin(), gridItr->second.GameObjects.end());
}

void OutdoorPvP::SuppressGridCreature(ObjectGuid::LowType spawnId)
{
    if (!spawnId)
        return;

    auto& registry = GetDynamicSpawnRegistry();
    std::unique_lock<std::shared_mutex> lock(registry.Lock);
    registry.SuppressedCreatures.insert(spawnId);
    registry.SuppressedCount.store(static_cast<uint32>(registry.SuppressedCreatures.size()), std::memory_order_release);
}

void OutdoorPvP::UnsuppressGridCreature(ObjectGuid::LowType spawnId)
{
    if (!spawnId)
        return;

    auto& registry = GetDynamicSpawnRegistry();
    std::unique_lock<std::shared_mutex> lock(registry.Lock);
    registry.SuppressedCreatures.erase(spawnId);
    registry.SuppressedCount.store(static_cast<uint32>(registry.SuppressedCreatures.size()), std::memory_order_release);
}

bool OutdoorPvP::IsGridCreatureSuppressed(ObjectGuid::LowType spawnId)
{
    auto& registry = GetDynamicSpawnRegistry();
    if (registry.SuppressedCount.load(std::memory_order_acquire) == 0)
        return false;

    std::shared_lock<std::shared_mutex> lock(registry.Lock);
    return registry.SuppressedCreatures.contains(spawnId);
}
