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

#include "Corpse.h"
#include "ByteConverter.h"
#include "CharacterCache.h"
#include "Common.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "UpdateMask.h"
#include "World.h"
#include <array>
#include <cstring>

Corpse::Corpse(CorpseType type) : WorldObject(), m_type(type)
{
    m_objectType |= TYPEMASK_CORPSE;
    m_objectTypeId = TYPEID_CORPSE;
    m_updateFlag = (UPDATEFLAG_LOWGUID | UPDATEFLAG_STATIONARY_POSITION | UPDATEFLAG_POSITION);
    m_valuesCount = CORPSE_END;
    m_time = GameTime::GetGameTime().count();
    lootRecipient = nullptr;
}

Corpse::~Corpse()
{
}

void Corpse::AddToWorld()
{
    ///- Register the corpse for guid lookup
    if (!IsInWorld())
        GetMap()->GetObjectsStore().Insert<Corpse>(GetGUID(), this);

    Object::AddToWorld();

    if (Map* map = FindMap())
        map->RegisterSpatialEntity(this);
}

void Corpse::RemoveFromWorld()
{
    ///- Remove the corpse from the accessor
    if (IsInWorld())
        GetMap()->GetObjectsStore().Remove<Corpse>(GetGUID());

    WorldObject::RemoveFromWorld();
}

uint32 Corpse::GetFaction() const
{
    // inherit faction from player race
    uint32 const race = GetByteValue(CORPSE_FIELD_BYTES_1, 1);

    ChrRacesEntry const* rEntry = sChrRacesStore.LookupEntry(race);
    return rEntry ? rEntry->FactionID : 0;
}

bool Corpse::Create(ObjectGuid::LowType guidlow)
{
    Object::_Create(guidlow, 0, HighGuid::Corpse);
    return true;
}

bool Corpse::Create(ObjectGuid::LowType guidlow, Player* owner)
{
    ASSERT(owner);

    Relocate(owner->GetPositionX(), owner->GetPositionY(), owner->GetPositionZ(), owner->GetOrientation());

    if (!IsPositionValid())
    {
        LOG_ERROR("entities.player", "Corpse (guidlow {}, owner {}) not created. Suggested coordinates isn't valid (X: {} Y: {})",
            guidlow, owner->GetName(), owner->GetPositionX(), owner->GetPositionY());
        return false;
    }

    WorldObject::_Create(guidlow, HighGuid::Corpse, owner->GetPhaseMask());

    SetObjectScale(1);
    SetGuidValue(CORPSE_FIELD_OWNER, owner->GetGUID());

    _cellCoord = Acore::ComputeCellCoord(GetPositionX(), GetPositionY());

    return true;
}

void Corpse::SaveToDB()
{
    // prevent DB data inconsistence problems and duplicates
    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    DeleteFromDB(trans);

    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_CORPSE);
    stmt->SetData(0, GetOwnerGUID().GetCounter());                            // guid
    stmt->SetData (1, GetPositionX());                                         // posX
    stmt->SetData (2, GetPositionY());                                         // posY
    stmt->SetData (3, GetPositionZ());                                         // posZ
    stmt->SetData (4, GetOrientation());                                       // orientation
    stmt->SetData(5, GetMapId());                                             // mapId
    stmt->SetData(6, GetUInt32Value(CORPSE_FIELD_DISPLAY_ID));                // displayId
    stmt->SetData(7, _ConcatFields(CORPSE_FIELD_ITEM, EQUIPMENT_SLOT_END));   // itemCache
    stmt->SetData(8, GetUInt32Value(CORPSE_FIELD_BYTES_1));                   // bytes1
    stmt->SetData(9, GetUInt32Value(CORPSE_FIELD_BYTES_2));                   // bytes2
    stmt->SetData(10, GetUInt32Value(CORPSE_FIELD_GUILD));                    // guildId
    stmt->SetData (11, GetUInt32Value(CORPSE_FIELD_FLAGS));                    // flags
    stmt->SetData (12, GetUInt32Value(CORPSE_FIELD_DYNAMIC_FLAGS));            // dynFlags
    stmt->SetData(13, uint32(m_time));                                        // time
    stmt->SetData (14, GetType());                                             // corpseType
    stmt->SetData(15, GetInstanceId());                                       // instanceId
    stmt->SetData(16, GetPhaseMask());                                        // phaseMask
    trans->Append(stmt);

    CharacterDatabase.CommitTransaction(trans);
}

void Corpse::DeleteFromDB(CharacterDatabaseTransaction trans)
{
    DeleteFromDB(GetOwnerGUID(), trans);
}

void Corpse::DeleteFromDB(ObjectGuid const& ownerGuid, CharacterDatabaseTransaction trans)
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_DEL_CORPSE);
    stmt->SetData(0, ownerGuid.GetCounter());
    CharacterDatabase.ExecuteOrAppend(trans, stmt);
}

bool Corpse::LoadCorpseFromDB(ObjectGuid::LowType guid, Field* fields)
{
    ObjectGuid::LowType ownerGuid = fields[16].Get<uint32>();

    //        0     1     2     3            4      5          6          7       8       9        10     11        12    13          14          15         16
    // SELECT posX, posY, posZ, orientation, mapId, displayId, itemCache, bytes1, bytes2, guildId, flags, dynFlags, time, corpseType, instanceId, phaseMask, guid FROM corpse WHERE mapId = ? AND instanceId = ?
    float posX   = fields[0].Get<float>();
    float posY   = fields[1].Get<float>();
    float posZ   = fields[2].Get<float>();
    float o      = fields[3].Get<float>();
    uint32 mapId = fields[4].Get<uint16>();

    Object::_Create(guid, 0, HighGuid::Corpse);

    SetObjectScale(1.0f);
    SetUInt32Value(CORPSE_FIELD_DISPLAY_ID, fields[5].Get<uint32>());

    if (!_LoadIntoDataField(fields[6].Get<std::string>(), CORPSE_FIELD_ITEM, EQUIPMENT_SLOT_END))
    {
        LOG_ERROR("entities.player", "Corpse ({}, owner: {}) is not created, given equipment info is not valid ('{}')",
            GetGUID().ToString(), GetOwnerGUID().ToString(), fields[6].Get<std::string>());
    }

    SetUInt32Value(CORPSE_FIELD_BYTES_1, fields[7].Get<uint32>());
    SetUInt32Value(CORPSE_FIELD_BYTES_2, fields[8].Get<uint32>());
    SetUInt32Value(CORPSE_FIELD_GUILD, fields[9].Get<uint32>());
    SetUInt32Value(CORPSE_FIELD_FLAGS, fields[10].Get<uint8>());
    SetUInt32Value(CORPSE_FIELD_DYNAMIC_FLAGS, fields[11].Get<uint8>());
    SetGuidValue(CORPSE_FIELD_OWNER, ObjectGuid::Create<HighGuid::Player>(ownerGuid));

    m_time = time_t(fields[12].Get<uint32>());

    uint32 instanceId  = fields[14].Get<uint32>();
    uint32 phaseMask   = fields[15].Get<uint32>();

    // place
    SetLocationInstanceId(instanceId);
    SetLocationMapId(mapId);
    SetPhaseMask(phaseMask, false);
    Relocate(posX, posY, posZ, o);

    if (!IsPositionValid())
    {
        LOG_ERROR("entities.player", "Corpse ( {}, owner: {}) is not created, given coordinates are not valid (X: {}, Y: {}, Z: {})",
            GetGUID().ToString(), GetOwnerGUID().ToString(), posX, posY, posZ);
        return false;
    }

    _cellCoord = Acore::ComputeCellCoord(GetPositionX(), GetPositionY());
    return true;
}

bool Corpse::IsExpired(time_t t) const
{
    // Deleted character
    if (!sCharacterCache->GetCharacterCacheByGuid(GetOwnerGUID()))
        return true;

    if (m_type == CORPSE_BONES)
        return m_time < t - 60 * MINUTE;
    else
        return m_time < t - 3 * DAY;
}

void Corpse::ResetGhostTime()
{
    m_time = GameTime::GetGameTime().count();
}

namespace
{
    struct CorpseBroadcastSlot
    {
        static constexpr std::size_t MaskBlocks =
            (static_cast<std::size_t>(CORPSE_END) + UpdateMask::CLIENT_UPDATE_MASK_BITS - 1) /
            UpdateMask::CLIENT_UPDATE_MASK_BITS;
        static constexpr std::size_t MaxBufferSize = 1 + MaskBlocks * sizeof(UpdateMask::ClientUpdateMaskType) + CORPSE_END * sizeof(uint32);

        Corpse const* ObjectPtr{nullptr};
        ObjectGuid Guid;
        uint32 VisibleFlag{0};
        uint16 FieldNotifyFlags{0};
        uint8 UpdateType{0};
        bool Valid{false};
        int32 Bytes1Pos{-1};
        int32 Bytes2Pos{-1};

        std::array<uint32, CORPSE_END> ValuesSnapshot{};
        std::array<UpdateMask::ClientUpdateMaskType, MaskBlocks> ChangesMaskWords{};

        std::array<uint8, MaxBufferSize> Buffer{};
        std::size_t Size{0};
    };

    inline void WriteCorpseUInt32LE(uint8* buf, std::size_t pos, uint32 val)
    {
        EndianConvert(val);
        std::memcpy(buf + pos, &val, sizeof(uint32));
    }
}

void Corpse::BuildValuesUpdate(uint8 updateType, ByteBuffer* data, Player* target)
{
    if (!target || !data)
        return;

    ASSERT(m_valuesCount == CORPSE_END);

    uint32* flags = nullptr;
    uint32 const visibleFlag = GetUpdateFieldData(target, flags);

    thread_local std::array<CorpseBroadcastSlot, 2> s_corpseValuesCache{};
    CorpseBroadcastSlot& slot = s_corpseValuesCache[(visibleFlag & UF_FLAG_OWNER) ? 1 : 0];
    UpdateMask::ClientUpdateMaskType const* maskBlocks = _changesMask.GetBlocks();

    bool const cacheHit = slot.Valid &&
        slot.ObjectPtr == this &&
        slot.Guid == GetGUID() &&
        slot.UpdateType == updateType &&
        slot.VisibleFlag == visibleFlag &&
        slot.FieldNotifyFlags == _fieldNotifyFlags &&
        std::memcmp(slot.ChangesMaskWords.data(), maskBlocks, sizeof(UpdateMask::ClientUpdateMaskType) * CorpseBroadcastSlot::MaskBlocks) == 0 &&
        std::memcmp(slot.ValuesSnapshot.data(), m_uint32Values, sizeof(uint32) * CORPSE_END) == 0;

    if (!cacheHit)
    {
        UpdateMask updateMask;
        updateMask.SetCount(m_valuesCount);

        std::array<uint32, CORPSE_END> fieldValues{};
        std::size_t fieldCount = 0;
        int32 bytes1FieldOffset = -1;
        int32 bytes2FieldOffset = -1;

        for (uint16 index = 0; index < m_valuesCount; ++index)
        {
            if (_fieldNotifyFlags & flags[index] || ((updateType == UPDATETYPE_VALUES ? _changesMask.GetBit(index) : m_uint32Values[index]) && (flags[index] & visibleFlag)))
            {
                updateMask.SetBit(index);
                int32 const fieldPos = static_cast<int32>(fieldCount * sizeof(uint32));

                if (index == CORPSE_FIELD_BYTES_1)
                    bytes1FieldOffset = fieldPos;
                else if (index == CORPSE_FIELD_BYTES_2)
                    bytes2FieldOffset = fieldPos;

                uint32 val = m_uint32Values[index];
                EndianConvert(val);
                fieldValues[fieldCount++] = val;
            }
        }

        uint32 const blockCount = updateMask.GetBlockCount();
        std::size_t const maskBytes = sizeof(UpdateMask::ClientUpdateMaskType) * blockCount;
        std::size_t const headerBytes = 1 + maskBytes;
        std::size_t const fieldsBytes = sizeof(uint32) * fieldCount;

        slot.Buffer[0] = static_cast<uint8>(blockCount);
#if ACORE_ENDIAN == ACORE_LITTLEENDIAN
        std::memcpy(slot.Buffer.data() + 1, updateMask.GetBlocks(), maskBytes);
#else
        for (uint32 i = 0; i < blockCount; ++i)
            WriteCorpseUInt32LE(slot.Buffer.data(), 1 + i * sizeof(uint32), updateMask.GetBlocks()[i]);
#endif
        if (fieldsBytes)
            std::memcpy(slot.Buffer.data() + headerBytes, fieldValues.data(), fieldsBytes);

        slot.Size = headerBytes + fieldsBytes;
        slot.Bytes1Pos = bytes1FieldOffset >= 0 ? static_cast<int32>(headerBytes) + bytes1FieldOffset : -1;
        slot.Bytes2Pos = bytes2FieldOffset >= 0 ? static_cast<int32>(headerBytes) + bytes2FieldOffset : -1;
        slot.ObjectPtr = this;
        slot.Guid = GetGUID();
        slot.UpdateType = updateType;
        slot.VisibleFlag = visibleFlag;
        slot.FieldNotifyFlags = _fieldNotifyFlags;
        std::memcpy(slot.ChangesMaskWords.data(), maskBlocks, sizeof(UpdateMask::ClientUpdateMaskType) * CorpseBroadcastSlot::MaskBlocks);
        std::memcpy(slot.ValuesSnapshot.data(), m_uint32Values, sizeof(uint32) * CORPSE_END);
        slot.Valid = true;
    }

    if ((slot.Bytes1Pos < 0 && slot.Bytes2Pos < 0) || !sWorld->getBoolConfig(CONFIG_ALLOW_TWO_SIDE_INTERACTION_GROUP))
    {
        data->append(slot.Buffer.data(), slot.Size);
        return;
    }

    Player* owner = ObjectAccessor::GetPlayer(*this, GetOwnerGUID());
    if (!owner || owner == target || !owner->IsInRaidWith(target) || owner->GetTeamId() == target->GetTeamId())
    {
        data->append(slot.Buffer.data(), slot.Size);
        return;
    }

    std::array<uint8, CorpseBroadcastSlot::MaxBufferSize> scratch;
    std::memcpy(scratch.data(), slot.Buffer.data(), slot.Size);

    uint32 const playerBytes = target->GetUInt32Value(PLAYER_BYTES);
    uint32 const playerBytes2 = target->GetUInt32Value(PLAYER_BYTES_2);

    uint8 const race = target->getRace();
    uint8 const skin = static_cast<uint8>(playerBytes);
    uint8 const face = static_cast<uint8>(playerBytes >> 8);
    uint8 const hairstyle = static_cast<uint8>(playerBytes >> 16);
    uint8 const haircolor = static_cast<uint8>(playerBytes >> 24);
    uint8 const facialhair = static_cast<uint8>(playerBytes2);

    if (slot.Bytes1Pos >= 0)
    {
        uint32 const corpseBytes1 = ((0x00) | (race << 8) | (target->GetByteValue(PLAYER_BYTES_3, 0) << 16) | (skin << 24));
        WriteCorpseUInt32LE(scratch.data(), static_cast<std::size_t>(slot.Bytes1Pos), corpseBytes1);
    }

    if (slot.Bytes2Pos >= 0)
    {
        uint32 const corpseBytes2 = ((face) | (hairstyle << 8) | (haircolor << 16) | (facialhair << 24));
        WriteCorpseUInt32LE(scratch.data(), static_cast<std::size_t>(slot.Bytes2Pos), corpseBytes2);
    }

    data->append(scratch.data(), slot.Size);
}
