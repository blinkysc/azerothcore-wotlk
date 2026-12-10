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

#ifndef ACORE_GUIDMGR_H
#define ACORE_GUIDMGR_H

#include "Define.h"
#include "Errors.h"
#include "ObjectGuid.h"
#include <atomic>
#if !(defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L)
#include <mutex>
#endif

template<HighGuid high>
class alignas(64) AtomicObjectGuidGenerator final : public ObjectGuidGeneratorBase
{
public:
#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    static_assert(alignof(ObjectGuid::LowType) >= std::atomic_ref<ObjectGuid::LowType>::required_alignment,
        "ObjectGuid::LowType alignment must satisfy std::atomic_ref requirements");
#endif

    explicit AtomicObjectGuidGenerator(ObjectGuid::LowType start = 1)
        : ObjectGuidGeneratorBase(start)
    {
    }

    void Set(ObjectGuid::LowType val) override
    {
#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
        std::atomic_ref<ObjectGuid::LowType>(_nextGuid).store(val, std::memory_order_relaxed);
#else
        std::lock_guard<std::mutex> guard(_mutex);
        _nextGuid = val;
#endif
    }

    ObjectGuid::LowType Generate(uint16 realmId = DEFAULT_NON_CROSSREALM_REALM_ID) override
    {
        ObjectGuid::LowType clusterGuid = 0;
        if (GetClusterGuid(high, realmId, clusterGuid))
            return clusterGuid;

#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
        ObjectGuid::LowType next = std::atomic_ref<ObjectGuid::LowType>(_nextGuid).fetch_add(1, std::memory_order_relaxed);
#else
        ObjectGuid::LowType next;
        {
            std::lock_guard<std::mutex> guard(_mutex);
            next = _nextGuid++;
        }
#endif
        if (next >= ObjectGuid::GetMaxCounter(high) - 1)
            HandleCounterOverflow(high);

        return next;
    }

    ObjectGuid::LowType FetchAdd(uint32 count)
    {
        if (count == 0)
            return GetNextAfterMaxUsedAtomic();

        ObjectGuid::LowType clusterGuid = 0;
        if (GetClusterGuid(high, DEFAULT_NON_CROSSREALM_REALM_ID, clusterGuid))
        {
            if (count == 1)
                return clusterGuid;

            ABORT("Bulk {} guid reservation ({}) is unsupported in cluster mode.", ObjectGuid::GetTypeName(high), count);
        }

#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
        ObjectGuid::LowType prev = std::atomic_ref<ObjectGuid::LowType>(_nextGuid).fetch_add(count, std::memory_order_relaxed);
#else
        ObjectGuid::LowType prev;
        {
            std::lock_guard<std::mutex> guard(_mutex);
            prev = _nextGuid;
            _nextGuid += count;
        }
#endif
        ObjectGuid::LowType const maxCounter = ObjectGuid::GetMaxCounter(high);
        if (prev >= maxCounter - 1 || count > (maxCounter - 1) - prev)
            HandleCounterOverflow(high);

        return prev;
    }

    [[nodiscard]] ObjectGuid::LowType GetNextAfterMaxUsed() const override
    {
        return GetNextAfterMaxUsedAtomic();
    }

    [[nodiscard]] ObjectGuid::LowType GetNextAfterMaxUsedAtomic() const
    {
#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
        return std::atomic_ref<ObjectGuid::LowType>(const_cast<ObjectGuid::LowType&>(_nextGuid)).load(std::memory_order_relaxed);
#else
        std::lock_guard<std::mutex> guard(_mutex);
        return _nextGuid;
#endif
    }

private:
#if !(defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L)
    mutable std::mutex _mutex;
#endif
};

class GuidMgr
{
private:
    GuidMgr() = default;
    ~GuidMgr() = default;

public:
    static GuidMgr* instance();

    GuidMgr(GuidMgr const&) = delete;
    GuidMgr(GuidMgr&&) = delete;
    GuidMgr& operator=(GuidMgr const&) = delete;
    GuidMgr& operator=(GuidMgr&&) = delete;

    template<HighGuid high>
    ObjectGuidGeneratorBase& GetGenerator()
    {
        if constexpr (high == HighGuid::Player)
            return _playerGuidGenerator;
        else if constexpr (high == HighGuid::Item)
            return _itemGuidGenerator;
        else if constexpr (high == HighGuid::Mo_Transport)
            return _moTransportGuidGenerator;
        else if constexpr (high == HighGuid::Group)
            return _groupGuidGenerator;
        else if constexpr (high == HighGuid::Instance)
            return _instanceGuidGenerator;
        else if constexpr (high == HighGuid::Transport)
            return _transportGuidGenerator;
        else if constexpr (high == HighGuid::Unit)
            return _unitGuidGenerator;
        else if constexpr (high == HighGuid::Vehicle)
            return _vehicleGuidGenerator;
        else if constexpr (high == HighGuid::Pet)
            return _petGuidGenerator;
        else if constexpr (high == HighGuid::GameObject)
            return _gameObjectGuidGenerator;
        else if constexpr (high == HighGuid::DynamicObject)
            return _dynamicObjectGuidGenerator;
        else if constexpr (high == HighGuid::Corpse)
            return _corpseGuidGenerator;
        else
        {
            static_assert(high == HighGuid::Player, "Unsupported HighGuid type");
            return _playerGuidGenerator;
        }
    }

    ObjectGuidGeneratorBase* GetGenerator(HighGuid high);

    uint32 GenerateAuctionID();
    uint64 GenerateEquipmentSetGuid();
    uint32 GenerateMailID();
    uint32 GeneratePetNumber();
    ObjectGuid::LowType GenerateCreatureSpawnId();
    ObjectGuid::LowType GenerateGameObjectSpawnId();

    uint32 FetchAddMailID(uint32 count);
    uint32 FetchAddPetNumber(uint32 count);
    uint64 FetchAddEquipmentSetGuid(uint64 count);

    void SetNextAuctionID(uint32 id) { _auctionId.store(id, std::memory_order_relaxed); }
    void SetNextEquipmentSetGuid(uint64 guid) { _equipmentSetGuid.store(guid, std::memory_order_relaxed); }
    void SetNextMailID(uint32 id) { _mailId.store(id, std::memory_order_relaxed); }
    void SetNextPetNumber(uint32 petNumber) { _hiPetNumber.store(petNumber, std::memory_order_relaxed); }
    void SetNextCreatureSpawnId(ObjectGuid::LowType id) { _creatureSpawnId.store(id, std::memory_order_relaxed); }
    void SetNextGameObjectSpawnId(ObjectGuid::LowType id) { _gameObjectSpawnId.store(id, std::memory_order_relaxed); }

    [[nodiscard]] uint32 GetNextAuctionID() const { return _auctionId.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64 GetNextEquipmentSetGuid() const { return _equipmentSetGuid.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32 GetNextMailID() const { return _mailId.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32 GetNextPetNumber() const { return _hiPetNumber.load(std::memory_order_relaxed); }
    [[nodiscard]] ObjectGuid::LowType GetNextCreatureSpawnId() const { return _creatureSpawnId.load(std::memory_order_relaxed); }
    [[nodiscard]] ObjectGuid::LowType GetNextGameObjectSpawnId() const { return _gameObjectSpawnId.load(std::memory_order_relaxed); }

    std::atomic<uint32>& MailIdCounter() { return _mailId; }
    std::atomic<uint32>& PetNumberCounter() { return _hiPetNumber; }
    std::atomic<uint64>& EquipmentSetGuidCounter() { return _equipmentSetGuid; }

private:
    AtomicObjectGuidGenerator<HighGuid::Player> _playerGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Item> _itemGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Mo_Transport> _moTransportGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Group> _groupGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Instance> _instanceGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Transport> _transportGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Unit> _unitGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Vehicle> _vehicleGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Pet> _petGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::GameObject> _gameObjectGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::DynamicObject> _dynamicObjectGuidGenerator;
    AtomicObjectGuidGenerator<HighGuid::Corpse> _corpseGuidGenerator;

    alignas(64) std::atomic<uint32> _auctionId{ 1 };
    alignas(64) std::atomic<uint64> _equipmentSetGuid{ 1 };
    alignas(64) std::atomic<uint32> _mailId{ 1 };
    alignas(64) std::atomic<uint32> _hiPetNumber{ 1 };
    alignas(64) std::atomic<ObjectGuid::LowType> _creatureSpawnId{ 1 };
    alignas(64) std::atomic<ObjectGuid::LowType> _gameObjectSpawnId{ 1 };
};

#define sGuidMgr GuidMgr::instance()

#endif // ACORE_GUIDMGR_H
