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

#ifndef ACORE_OPEN_ADDRESSED_GUID_MAP_H
#define ACORE_OPEN_ADDRESSED_GUID_MAP_H

#include "Define.h"
#include "Errors.h"
#include "ObjectGuid.h"
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

// Zero-dependency flat open-addressed hash map keyed by ObjectGuid.
//
// Layout & invariants:
// - Contiguous dense storage of std::pair<ObjectGuid const, T> (keys are compile-time immutable,
//   matching std::unordered_map) for O(N) cache-dense iteration with zero empty-bucket skips.
// - Power-of-2 open-addressed index table (_index) storing 0 for empty slots or (denseIndex + 1)
//   for occupied slots, eliminating sentinel collisions even for ObjectGuid::Empty.
// - Lazy allocation: an empty default-constructed map allocates 0 heap bytes.
// - Tombstone-free backward-shift deletion in _index + swap-with-back in dense storage gives O(1)
//   erase without probe-length degradation and preserves forward-loop erase(itr) semantics (each
//   remaining element is visited exactly once without skipping or revisiting).
// - Iterator invalidation: insert/emplace/reserve/rehash may invalidate all iterators and references;
//   erase(itr) invalidates iterators at and after the erased position and returns the next valid
//   iterator (do not mutate the map from inside a range-for loop).
template <typename T>
class OpenAddressedGuidMap
{
    struct alignas(std::pair<ObjectGuid const, T>) RawSlot
    {
        std::byte Data[sizeof(std::pair<ObjectGuid const, T>)];

        std::pair<ObjectGuid const, T>* Ptr() noexcept
        {
            return std::launder(reinterpret_cast<std::pair<ObjectGuid const, T>*>(Data));
        }

        std::pair<ObjectGuid const, T> const* Ptr() const noexcept
        {
            return std::launder(reinterpret_cast<std::pair<ObjectGuid const, T> const*>(Data));
        }
    };

public:
    using key_type = ObjectGuid;
    using mapped_type = T;
    using value_type = std::pair<ObjectGuid const, T>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;

    template <bool IsConst>
    class IteratorImpl
    {
        using SlotPtr = std::conditional_t<IsConst, RawSlot const*, RawSlot*>;

    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = std::pair<ObjectGuid const, T>;
        using difference_type = std::ptrdiff_t;
        using pointer = std::conditional_t<IsConst, value_type const*, value_type*>;
        using reference = std::conditional_t<IsConst, value_type const&, value_type&>;

        IteratorImpl() noexcept = default;
        explicit IteratorImpl(SlotPtr slot) noexcept : _slot(slot) { }

        template <bool OtherConst, typename = std::enable_if_t<IsConst && !OtherConst>>
        IteratorImpl(IteratorImpl<OtherConst> const& other) noexcept : _slot(other._slot) { }

        [[nodiscard]] reference operator*() const noexcept { return *_slot->Ptr(); }
        [[nodiscard]] pointer operator->() const noexcept { return _slot->Ptr(); }
        [[nodiscard]] reference operator[](difference_type n) const noexcept { return *(_slot + n)->Ptr(); }

        IteratorImpl& operator++() noexcept { ++_slot; return *this; }
        IteratorImpl operator++(int) noexcept { IteratorImpl tmp(*this); ++_slot; return tmp; }
        IteratorImpl& operator--() noexcept { --_slot; return *this; }
        IteratorImpl operator--(int) noexcept { IteratorImpl tmp(*this); --_slot; return tmp; }
        IteratorImpl& operator+=(difference_type n) noexcept { _slot += n; return *this; }
        IteratorImpl& operator-=(difference_type n) noexcept { _slot -= n; return *this; }

        [[nodiscard]] IteratorImpl operator+(difference_type n) const noexcept { return IteratorImpl(_slot + n); }
        [[nodiscard]] IteratorImpl operator-(difference_type n) const noexcept { return IteratorImpl(_slot - n); }
        [[nodiscard]] difference_type operator-(IteratorImpl const& rhs) const noexcept { return _slot - rhs._slot; }

        friend IteratorImpl operator+(difference_type n, IteratorImpl const& it) noexcept
        {
            return IteratorImpl(it._slot + n);
        }

        [[nodiscard]] bool operator==(IteratorImpl const& rhs) const noexcept { return _slot == rhs._slot; }
        [[nodiscard]] bool operator!=(IteratorImpl const& rhs) const noexcept { return _slot != rhs._slot; }
        [[nodiscard]] bool operator<(IteratorImpl const& rhs) const noexcept { return _slot < rhs._slot; }
        [[nodiscard]] bool operator<=(IteratorImpl const& rhs) const noexcept { return _slot <= rhs._slot; }
        [[nodiscard]] bool operator>(IteratorImpl const& rhs) const noexcept { return _slot > rhs._slot; }
        [[nodiscard]] bool operator>=(IteratorImpl const& rhs) const noexcept { return _slot >= rhs._slot; }

    private:
        friend class IteratorImpl<true>;
        friend class OpenAddressedGuidMap;

        SlotPtr _slot = nullptr;
    };

    using iterator = IteratorImpl<false>;
    using const_iterator = IteratorImpl<true>;

    OpenAddressedGuidMap() noexcept = default;

    OpenAddressedGuidMap(OpenAddressedGuidMap const& other)
    {
        if (other._size > 0)
        {
            _slots = std::make_unique<RawSlot[]>(other._size);
            _entriesCapacity = other._size;
            try
            {
                for (size_type i = 0; i < other._size; ++i)
                {
                    value_type const* src = other._slots[i].Ptr();
                    std::construct_at(reinterpret_cast<value_type*>(_slots[i].Data), src->first, src->second);
                    ++_size;
                }
            }
            catch (...)
            {
                DestroyEntries();
                throw;
            }
        }

        if (other._capacity > 0)
        {
            _index = std::make_unique<uint32[]>(other._capacity);
            std::copy_n(other._index.get(), other._capacity, _index.get());
            _capacity = other._capacity;
        }
    }

    OpenAddressedGuidMap& operator=(OpenAddressedGuidMap const& other)
    {
        if (this == &other)
            return *this;

        OpenAddressedGuidMap copy(other);
        swap(copy);
        return *this;
    }

    OpenAddressedGuidMap(OpenAddressedGuidMap&& other) noexcept :
        _slots(std::move(other._slots)),
        _size(other._size),
        _entriesCapacity(other._entriesCapacity),
        _index(std::move(other._index)),
        _capacity(other._capacity)
    {
        other._size = 0;
        other._entriesCapacity = 0;
        other._capacity = 0;
    }

    OpenAddressedGuidMap& operator=(OpenAddressedGuidMap&& other) noexcept
    {
        if (this == &other)
            return *this;

        DestroyEntries();
        _slots = std::move(other._slots);
        _size = other._size;
        _entriesCapacity = other._entriesCapacity;
        _index = std::move(other._index);
        _capacity = other._capacity;
        other._size = 0;
        other._entriesCapacity = 0;
        other._capacity = 0;
        return *this;
    }

    ~OpenAddressedGuidMap()
    {
        DestroyEntries();
    }

    [[nodiscard]] iterator begin() noexcept { return iterator(_slots.get()); }
    [[nodiscard]] iterator end() noexcept { return iterator(_slots.get() + _size); }
    [[nodiscard]] const_iterator begin() const noexcept { return const_iterator(_slots.get()); }
    [[nodiscard]] const_iterator end() const noexcept { return const_iterator(_slots.get() + _size); }
    [[nodiscard]] const_iterator cbegin() const noexcept { return const_iterator(_slots.get()); }
    [[nodiscard]] const_iterator cend() const noexcept { return const_iterator(_slots.get() + _size); }

    [[nodiscard]] bool empty() const noexcept { return _size == 0; }
    [[nodiscard]] size_type size() const noexcept { return _size; }
    [[nodiscard]] size_type capacity() const noexcept { return _capacity; }

    void clear() noexcept
    {
        DestroyEntries();
        if (_index)
            std::fill_n(_index.get(), _capacity, uint32(0));
    }

    void reserve(size_type count)
    {
        if (count == 0)
            return;

        ASSERT(count <= MAX_ELEMENTS);
        if (count > _entriesCapacity)
            GrowEntries(count);

        if (count > MaxLoadForCapacity(_capacity))
            Rehash(ComputeCapacityFor(count));
    }

    [[nodiscard]] iterator find(ObjectGuid key) noexcept
    {
        size_type const indexSlot = FindIndexSlot(key);
        if (indexSlot == INVALID_SLOT)
            return end();

        return iterator(_slots.get() + static_cast<size_type>(_index[indexSlot] - 1));
    }

    [[nodiscard]] const_iterator find(ObjectGuid key) const noexcept
    {
        size_type const indexSlot = FindIndexSlot(key);
        if (indexSlot == INVALID_SLOT)
            return end();

        return const_iterator(_slots.get() + static_cast<size_type>(_index[indexSlot] - 1));
    }

    [[nodiscard]] T& at(ObjectGuid key)
    {
        iterator const itr = find(key);
        if (itr == end())
            throw std::out_of_range("OpenAddressedGuidMap::at");

        return itr->second;
    }

    [[nodiscard]] T const& at(ObjectGuid key) const
    {
        const_iterator const itr = find(key);
        if (itr == end())
            throw std::out_of_range("OpenAddressedGuidMap::at");

        return itr->second;
    }

    [[nodiscard]] bool contains(ObjectGuid key) const noexcept
    {
        return FindIndexSlot(key) != INVALID_SLOT;
    }

    [[nodiscard]] size_type count(ObjectGuid key) const noexcept
    {
        return contains(key) ? 1 : 0;
    }

    std::pair<iterator, bool> insert(value_type const& value)
    {
        return try_emplace(value.first, value.second);
    }

    std::pair<iterator, bool> insert(value_type&& value)
    {
        return try_emplace(value.first, std::move(value.second));
    }

    template <typename P, typename = std::enable_if_t<std::is_constructible_v<value_type, P&&>>>
    std::pair<iterator, bool> insert(P&& value)
    {
        value_type pairValue(std::forward<P>(value));
        return try_emplace(pairValue.first, std::move(pairValue.second));
    }

    std::pair<iterator, bool> emplace(value_type const& value)
    {
        return try_emplace(value.first, value.second);
    }

    std::pair<iterator, bool> emplace(value_type&& value)
    {
        return try_emplace(value.first, std::move(value.second));
    }

    template <typename U, typename = std::enable_if_t<std::is_constructible_v<T, U const&>>>
    std::pair<iterator, bool> emplace(std::pair<ObjectGuid, U> const& value)
    {
        return try_emplace(value.first, value.second);
    }

    template <typename U, typename = std::enable_if_t<std::is_constructible_v<T, U&&>>>
    std::pair<iterator, bool> emplace(std::pair<ObjectGuid, U>&& value)
    {
        return try_emplace(value.first, std::move(value.second));
    }

    template <typename... Args>
    std::pair<iterator, bool> emplace(ObjectGuid key, Args&&... args)
    {
        return try_emplace(key, std::forward<Args>(args)...);
    }

    template <typename... Args>
    std::pair<iterator, bool> try_emplace(ObjectGuid key, Args&&... args)
    {
        size_type const existingSlot = FindIndexSlot(key);
        if (existingSlot != INVALID_SLOT)
            return std::make_pair(iterator(_slots.get() + static_cast<size_type>(_index[existingSlot] - 1)), false);

        EnsureCapacityForInsert();
        ASSERT(_size < MAX_ELEMENTS);

        size_type const mask = _capacity - 1;
        size_type slot = HashRawGuid(key.GetRawValue()) & mask;
        while (_index[slot] != 0)
            slot = (slot + 1) & mask;

        size_type const denseIdx = _size;
        std::construct_at(reinterpret_cast<value_type*>(_slots[denseIdx].Data),
                          std::piecewise_construct,
                          std::forward_as_tuple(key),
                          std::forward_as_tuple(std::forward<Args>(args)...));
        ++_size;
        _index[slot] = static_cast<uint32>(denseIdx + 1);
        return std::make_pair(iterator(_slots.get() + denseIdx), true);
    }

    template <typename M>
    std::pair<iterator, bool> insert_or_assign(ObjectGuid key, M&& obj)
    {
        size_type const existingSlot = FindIndexSlot(key);
        if (existingSlot != INVALID_SLOT)
        {
            iterator const itr(_slots.get() + static_cast<size_type>(_index[existingSlot] - 1));
            itr->second = std::forward<M>(obj);
            return std::make_pair(itr, false);
        }

        return try_emplace(key, std::forward<M>(obj));
    }

    T& operator[](ObjectGuid key)
    {
        std::pair<iterator, bool> result = try_emplace(key);
        return result.first->second;
    }

    size_type erase(ObjectGuid key)
    {
        size_type const indexSlot = FindIndexSlot(key);
        if (indexSlot == INVALID_SLOT)
            return 0;

        size_type const denseIdx = static_cast<size_type>(_index[indexSlot] - 1);
        EraseSlotAndDenseEntry(indexSlot, denseIdx);
        return 1;
    }

    iterator erase(iterator pos)
    {
        return EraseAt(static_cast<size_type>(pos._slot - _slots.get()));
    }

    iterator erase(const_iterator pos)
    {
        return EraseAt(static_cast<size_type>(pos._slot - _slots.get()));
    }

    iterator erase(const_iterator first, const_iterator last)
    {
        if (first == last)
            return iterator(_slots.get() + static_cast<size_type>(first._slot - _slots.get()));

        size_type const startIdx = static_cast<size_type>(first._slot - _slots.get());
        size_type const endIdx = static_cast<size_type>(last._slot - _slots.get());
        ASSERT(startIdx <= endIdx && endIdx <= _size);

        // Erase from back to front so swap-with-back never perturbs untouched elements in [startIdx, idx).
        for (size_type idx = endIdx; idx > startIdx; --idx)
        {
            size_type const denseIdx = idx - 1;
            size_type const indexSlot = FindIndexSlot(_slots[denseIdx].Ptr()->first);
            ASSERT(indexSlot != INVALID_SLOT);
            EraseSlotAndDenseEntry(indexSlot, denseIdx);
        }

        return iterator(_slots.get() + startIdx);
    }

    void swap(OpenAddressedGuidMap& other) noexcept
    {
        _slots.swap(other._slots);
        std::swap(_size, other._size);
        std::swap(_entriesCapacity, other._entriesCapacity);
        _index.swap(other._index);
        std::swap(_capacity, other._capacity);
    }

    [[nodiscard]] bool operator==(OpenAddressedGuidMap const& other) const
    {
        if (_size != other._size)
            return false;

        for (size_type i = 0; i < _size; ++i)
        {
            value_type const* entry = _slots[i].Ptr();
            const_iterator const otherItr = other.find(entry->first);
            if (otherItr == other.end() || !(otherItr->second == entry->second))
                return false;
        }

        return true;
    }

    [[nodiscard]] bool operator!=(OpenAddressedGuidMap const& other) const
    {
        return !(*this == other);
    }

private:
    static constexpr size_type MIN_CAPACITY = 8;
    static constexpr size_type MAX_CAPACITY = size_type(1) << 31;
    static constexpr size_type INVALID_SLOT = std::numeric_limits<size_type>::max();

    static constexpr size_type MaxLoadForCapacity(size_type cap) noexcept
    {
        return (cap / 10) * 7 + ((cap % 10) * 7) / 10;
    }

    static constexpr size_type MAX_ELEMENTS = (MAX_CAPACITY / 10) * 7 + ((MAX_CAPACITY % 10) * 7) / 10;

    static size_type HashRawGuid(uint64 rawGuid) noexcept
    {
        rawGuid += UI64LIT(0x9E3779B97F4A7C15);
        rawGuid = (rawGuid ^ (rawGuid >> 30)) * UI64LIT(0xBF58476D1CE4E5B9);
        rawGuid = (rawGuid ^ (rawGuid >> 27)) * UI64LIT(0x94D049BB133111EB);
        return static_cast<size_type>(rawGuid ^ (rawGuid >> 31));
    }

    static size_type ComputeCapacityFor(size_type count) noexcept
    {
        ASSERT(count <= MAX_ELEMENTS);
        size_type cap = MIN_CAPACITY;
        while (count > MaxLoadForCapacity(cap))
            cap <<= 1;

        return cap;
    }

    void DestroyEntries() noexcept
    {
        for (size_type i = 0; i < _size; ++i)
            std::destroy_at(_slots[i].Ptr());

        _size = 0;
    }

    void GrowEntries(size_type newCap)
    {
        std::unique_ptr<RawSlot[]> newSlots = std::make_unique<RawSlot[]>(newCap);
        size_type constructed = 0;
        try
        {
            for (; constructed < _size; ++constructed)
            {
                value_type* src = _slots[constructed].Ptr();
                std::construct_at(reinterpret_cast<value_type*>(newSlots[constructed].Data),
                                  src->first,
                                  std::move(src->second));
            }
        }
        catch (...)
        {
            for (size_type i = 0; i < constructed; ++i)
                std::destroy_at(newSlots[i].Ptr());

            throw;
        }

        for (size_type i = 0; i < _size; ++i)
            std::destroy_at(_slots[i].Ptr());

        _slots = std::move(newSlots);
        _entriesCapacity = newCap;
    }

    [[nodiscard]] size_type FindIndexSlot(ObjectGuid key) const noexcept
    {
        if (_capacity == 0)
            return INVALID_SLOT;

        size_type const mask = _capacity - 1;
        size_type slot = HashRawGuid(key.GetRawValue()) & mask;
        while (uint32 const entryTag = _index[slot])
        {
            if (_slots[entryTag - 1].Ptr()->first == key)
                return slot;

            slot = (slot + 1) & mask;
        }

        return INVALID_SLOT;
    }

    void EnsureCapacityForInsert()
    {
        size_type const needed = _size + 1;
        ASSERT(needed <= MAX_ELEMENTS);

        if (needed > _entriesCapacity)
        {
            size_type const nextEntriesCap = _entriesCapacity == 0
                ? MIN_CAPACITY
                : std::min(MAX_ELEMENTS, _entriesCapacity * 2);
            GrowEntries(std::max(needed, nextEntriesCap));
        }

        if (_capacity == 0 || needed > MaxLoadForCapacity(_capacity))
            Rehash(ComputeCapacityFor(needed));
    }

    void Rehash(size_type newCapacity)
    {
        ASSERT(newCapacity >= MIN_CAPACITY && newCapacity <= MAX_CAPACITY && (newCapacity & (newCapacity - 1)) == 0);
        std::unique_ptr<uint32[]> newIndex = std::make_unique<uint32[]>(newCapacity);
        size_type const mask = newCapacity - 1;

        for (size_type i = 0; i < _size; ++i)
        {
            size_type slot = HashRawGuid(_slots[i].Ptr()->first.GetRawValue()) & mask;
            while (newIndex[slot] != 0)
                slot = (slot + 1) & mask;

            newIndex[slot] = static_cast<uint32>(i + 1);
        }

        _index = std::move(newIndex);
        _capacity = newCapacity;
    }

    void EraseIndexSlot(size_type hole) noexcept
    {
        size_type const mask = _capacity - 1;
        size_type curr = (hole + 1) & mask;

        while (_index[curr] != 0)
        {
            uint32 const entryIdx = _index[curr] - 1;
            size_type const home = HashRawGuid(_slots[entryIdx].Ptr()->first.GetRawValue()) & mask;

            if (((hole - home) & mask) < ((curr - home) & mask))
            {
                _index[hole] = _index[curr];
                hole = curr;
            }

            curr = (curr + 1) & mask;
        }

        _index[hole] = 0;
    }

    void EraseSlotAndDenseEntry(size_type indexSlot, size_type denseIdx)
    {
        EraseIndexSlot(indexSlot);

        size_type const lastIdx = _size - 1;
        if (denseIdx != lastIdx)
        {
            value_type* lastEntry = _slots[lastIdx].Ptr();
            ObjectGuid const movedKey = lastEntry->first;
            size_type const movedSlot = FindIndexSlot(movedKey);
            ASSERT(movedSlot != INVALID_SLOT);

            std::destroy_at(_slots[denseIdx].Ptr());
            std::construct_at(reinterpret_cast<value_type*>(_slots[denseIdx].Data),
                              movedKey,
                              std::move(lastEntry->second));
            std::destroy_at(lastEntry);
            _index[movedSlot] = static_cast<uint32>(denseIdx + 1);
        }
        else
        {
            std::destroy_at(_slots[denseIdx].Ptr());
        }

        --_size;
    }

    iterator EraseAt(size_type denseIdx)
    {
        if (denseIdx >= _size)
            return end();

        size_type const indexSlot = FindIndexSlot(_slots[denseIdx].Ptr()->first);
        ASSERT(indexSlot != INVALID_SLOT);
        EraseSlotAndDenseEntry(indexSlot, denseIdx);
        return iterator(_slots.get() + denseIdx);
    }

    std::unique_ptr<RawSlot[]> _slots;
    size_type _size = 0;
    size_type _entriesCapacity = 0;
    std::unique_ptr<uint32[]> _index;
    size_type _capacity = 0;
};

#endif // ACORE_OPEN_ADDRESSED_GUID_MAP_H
