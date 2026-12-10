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

#include "GuidMgr.h"
#include "Errors.h"

GuidMgr* GuidMgr::instance()
{
    static GuidMgr instance;
    return &instance;
}

ObjectGuidGeneratorBase* GuidMgr::GetGenerator(HighGuid high)
{
    switch (high)
    {
        case HighGuid::Player:
            return &_playerGuidGenerator;
        case HighGuid::Item:
            return &_itemGuidGenerator;
        case HighGuid::Mo_Transport:
            return &_moTransportGuidGenerator;
        case HighGuid::Group:
            return &_groupGuidGenerator;
        case HighGuid::Instance:
            return &_instanceGuidGenerator;
        case HighGuid::Transport:
            return &_transportGuidGenerator;
        case HighGuid::Unit:
            return &_unitGuidGenerator;
        case HighGuid::Vehicle:
            return &_vehicleGuidGenerator;
        case HighGuid::Pet:
            return &_petGuidGenerator;
        case HighGuid::GameObject:
            return &_gameObjectGuidGenerator;
        case HighGuid::DynamicObject:
            return &_dynamicObjectGuidGenerator;
        case HighGuid::Corpse:
            return &_corpseGuidGenerator;
        default:
            return nullptr;
    }
}

uint32 GuidMgr::GenerateAuctionID()
{
    uint32 const id = _auctionId.fetch_add(1, std::memory_order_relaxed);
    if (id >= 0xFFFFFFFE)
        ABORT("Auctions ids overflow!! Can't continue, shutting down server.");

    return id;
}

uint64 GuidMgr::GenerateEquipmentSetGuid()
{
    uint64 const guid = _equipmentSetGuid.fetch_add(1, std::memory_order_relaxed);
    if (guid >= UI64LIT(0xFFFFFFFFFFFFFFFE))
        ABORT("EquipmentSet guid overflow!! Can't continue, shutting down server.");

    return guid;
}

uint32 GuidMgr::GenerateMailID()
{
    uint32 const id = _mailId.fetch_add(1, std::memory_order_relaxed);
    if (id >= 0xFFFFFFFE)
        ABORT("Mail ids overflow!! Can't continue, shutting down server.");

    return id;
}

uint32 GuidMgr::GeneratePetNumber()
{
    uint32 const id = _hiPetNumber.fetch_add(1, std::memory_order_relaxed);
    if (id >= 0xFFFFFFFE)
        ABORT("Pet number overflow!! Can't continue, shutting down server.");

    return id;
}

ObjectGuid::LowType GuidMgr::GenerateCreatureSpawnId()
{
    ObjectGuid::LowType const id = _creatureSpawnId.fetch_add(1, std::memory_order_relaxed);
    if (id >= uint32(0x00FFFFFF))
        ABORT("Creature spawn id overflow!! Can't continue, shutting down server.");

    return id;
}

ObjectGuid::LowType GuidMgr::GenerateGameObjectSpawnId()
{
    ObjectGuid::LowType const id = _gameObjectSpawnId.fetch_add(1, std::memory_order_relaxed);
    if (id >= uint32(0x00FFFFFF))
        ABORT("GameObject spawn id overflow!! Can't continue, shutting down server.");

    return id;
}

uint32 GuidMgr::FetchAddMailID(uint32 count)
{
    if (count == 0)
        return _mailId.load(std::memory_order_relaxed);

    uint32 const id = _mailId.fetch_add(count, std::memory_order_relaxed);
    if (id >= 0xFFFFFFFE || count > 0xFFFFFFFE - id)
        ABORT("Mail ids overflow!! Can't continue, shutting down server.");

    return id;
}

uint32 GuidMgr::FetchAddPetNumber(uint32 count)
{
    if (count == 0)
        return _hiPetNumber.load(std::memory_order_relaxed);

    uint32 const id = _hiPetNumber.fetch_add(count, std::memory_order_relaxed);
    if (id >= 0xFFFFFFFE || count > 0xFFFFFFFE - id)
        ABORT("Pet number overflow!! Can't continue, shutting down server.");

    return id;
}

uint64 GuidMgr::FetchAddEquipmentSetGuid(uint64 count)
{
    if (count == 0)
        return _equipmentSetGuid.load(std::memory_order_relaxed);

    uint64 const guid = _equipmentSetGuid.fetch_add(count, std::memory_order_relaxed);
    if (guid >= UI64LIT(0xFFFFFFFFFFFFFFFE) || count > UI64LIT(0xFFFFFFFFFFFFFFFE) - guid)
        ABORT("EquipmentSet guid overflow!! Can't continue, shutting down server.");

    return guid;
}
