#pragma once

#include <Kite/MemoryTelemetry.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace Kite {

    /**
     * @brief Fixed-capacity aligned linear bump scratch arena tracked under MemoryTelemetry.
     * Overflow allocations fall back cleanly to heap blocks freed on Reset() so extraction never fails.
     */
    class TrackedTempArena {
    public:
        static constexpr size_t kDefaultCapacityBytes = 4ull * 1024ull * 1024ull; // 4 MiB
        static constexpr size_t kBackingAlignment = 64ull;

        struct Scope {
            TrackedTempArena& Arena;
            explicit Scope(TrackedTempArena& arena) noexcept : Arena(arena) {
                Arena.Reset();
            }
            ~Scope() {
                Arena.Reset();
            }
            Scope(const Scope&) = delete;
            Scope& operator=(const Scope&) = delete;
        };

        explicit TrackedTempArena(size_t capacityBytes = kDefaultCapacityBytes,
                                  MemoryDomain domain = MemoryDomain::RenderExtractionScratch)
            : m_Domain(domain),
              m_Capacity(std::max<size_t>(kBackingAlignment, capacityBytes)) {
            m_Buffer = static_cast<uint8_t*>(::operator new(m_Capacity, std::align_val_t{ kBackingAlignment }));
            MemoryTelemetryRegistry::Get().RecordAlloc(m_Domain, static_cast<uint64_t>(m_Capacity));
        }

        ~TrackedTempArena() {
            FreeOverflowBlocks();
            if (m_Buffer) {
                ::operator delete(m_Buffer, std::align_val_t{ kBackingAlignment });
                m_Buffer = nullptr;
                MemoryTelemetryRegistry::Get().RecordFree(m_Domain, static_cast<uint64_t>(m_Capacity));
            }
        }

        TrackedTempArena(const TrackedTempArena&) = delete;
        TrackedTempArena& operator=(const TrackedTempArena&) = delete;
        TrackedTempArena(TrackedTempArena&&) = delete;
        TrackedTempArena& operator=(TrackedTempArena&&) = delete;

        void* Allocate(size_t bytes, size_t alignment = alignof(std::max_align_t)) {
            const size_t align = std::max<size_t>(alignof(std::max_align_t), alignment);
            const size_t size = std::max<size_t>(1u, bytes);
            const size_t alignedOffset = (m_Offset + align - 1u) & ~(align - 1u);
            if (alignedOffset <= m_Capacity && size <= (m_Capacity - alignedOffset)) {
                m_Offset = alignedOffset + size;
                if (m_Offset > m_PeakUsed) {
                    m_PeakUsed = m_Offset;
                }
                return m_Buffer + alignedOffset;
            }
            return AllocateOverflow(size, align);
        }

        template<typename T>
        T* AllocateArray(size_t count) {
            static_assert(std::is_trivially_destructible_v<T>, "TrackedTempArena arrays require trivially destructible elements");
            if (count == 0u) return nullptr;
            void* raw = Allocate(count * sizeof(T), std::max<size_t>(alignof(T), alignof(std::max_align_t)));
            T* ptr = static_cast<T*>(raw);
            if constexpr (!std::is_trivially_default_constructible_v<T>) {
                for (size_t i = 0; i < count; ++i) {
                    ::new (static_cast<void*>(ptr + i)) T();
                }
            }
            return ptr;
        }

        void Reset() noexcept {
            FreeOverflowBlocks();
            m_Offset = 0u;
            ++m_ResetCount;
        }

        size_t UsedBytes() const noexcept { return m_Offset; }
        size_t CapacityBytes() const noexcept { return m_Capacity; }
        size_t PeakUsedBytes() const noexcept { return m_PeakUsed; }
        uint64_t OverflowAllocCount() const noexcept { return m_OverflowCount; }
        uint64_t ResetCount() const noexcept { return m_ResetCount; }

    private:
        struct OverflowBlock {
            void* Ptr = nullptr;
            size_t Align = kBackingAlignment;
        };

        void* AllocateOverflow(size_t size, size_t align) {
            const size_t clampedAlign = std::max<size_t>(kBackingAlignment, align);
            void* ptr = ::operator new(size, std::align_val_t{ clampedAlign });
            m_OverflowBlocks.push_back({ ptr, clampedAlign });
            ++m_OverflowCount;
            const size_t effectiveUsage = m_Capacity + size;
            if (effectiveUsage > m_PeakUsed) {
                m_PeakUsed = effectiveUsage;
            }
            return ptr;
        }

        void FreeOverflowBlocks() noexcept {
            for (const auto& blk : m_OverflowBlocks) {
                ::operator delete(blk.Ptr, std::align_val_t{ blk.Align });
            }
            m_OverflowBlocks.clear();
        }

        MemoryDomain m_Domain = MemoryDomain::RenderExtractionScratch;
        size_t m_Capacity = 0u;
        size_t m_Offset = 0u;
        size_t m_PeakUsed = 0u;
        uint64_t m_OverflowCount = 0u;
        uint64_t m_ResetCount = 0u;
        uint8_t* m_Buffer = nullptr;
        std::vector<OverflowBlock> m_OverflowBlocks;
    };

    /**
     * @brief Open-addressed flat hash map backed cleanly by TrackedTempArena for per-frame deduplication.
     */
    template<typename Key, typename Value, typename Hash, typename Eq = std::equal_to<Key>>
    class TrackedArenaFlatMap {
        static_assert(std::is_trivially_destructible_v<Key>, "TrackedArenaFlatMap requires trivially destructible Key");
        static_assert(std::is_trivially_destructible_v<Value>, "TrackedArenaFlatMap requires trivially destructible Value");

        struct Entry {
            Key First{};
            Value Second{};
            size_t CachedHash = 0u;
            uint8_t Occupied = 0u;
        };

    public:
        explicit TrackedArenaFlatMap(TrackedTempArena& arena, size_t expectedEntries = 64u)
            : m_Arena(arena) {
            const size_t desired = std::max<size_t>(16u, expectedEntries * 2u);
            size_t cap = 16u;
            while (cap < desired) {
                cap <<= 1u;
            }
            AllocateTable(cap);
        }

        const Value* Find(const Key& key) const {
            if (m_Capacity == 0u || m_Count == 0u) return nullptr;
            const size_t h = Hash{}(key);
            const size_t mask = m_Capacity - 1u;
            size_t idx = h & mask;
            for (size_t step = 0u; step < m_Capacity; ++step) {
                const Entry& e = m_Entries[idx];
                if (e.Occupied == 0u) return nullptr;
                if (e.CachedHash == h && Eq{}(e.First, key)) {
                    return &e.Second;
                }
                idx = (idx + 1u) & mask;
            }
            return nullptr;
        }

        void Emplace(const Key& key, const Value& value) {
            if ((m_Count + 1u) * 10u >= m_Capacity * 7u) {
                Rehash(std::max<size_t>(32u, m_Capacity * 2u));
            }
            InsertInternal(key, value);
        }

        size_t Size() const noexcept { return m_Count; }

    private:
        void AllocateTable(size_t capacity) {
            m_Entries = static_cast<Entry*>(m_Arena.Allocate(capacity * sizeof(Entry), alignof(Entry)));
            for (size_t i = 0; i < capacity; ++i) {
                ::new (static_cast<void*>(m_Entries + i)) Entry{};
            }
            m_Capacity = capacity;
            m_Count = 0u;
        }

        void Rehash(size_t newCapacity) {
            Entry* oldEntries = m_Entries;
            const size_t oldCap = m_Capacity;
            AllocateTable(newCapacity);
            for (size_t i = 0; i < oldCap; ++i) {
                if (oldEntries[i].Occupied != 0u) {
                    InsertInternal(oldEntries[i].First, oldEntries[i].Second, oldEntries[i].CachedHash);
                }
            }
        }

        void InsertInternal(const Key& key, const Value& value) {
            InsertInternal(key, value, Hash{}(key));
        }

        void InsertInternal(const Key& key, const Value& value, size_t h) {
            const size_t mask = m_Capacity - 1u;
            size_t idx = h & mask;
            for (size_t step = 0u; step < m_Capacity; ++step) {
                Entry& e = m_Entries[idx];
                if (e.Occupied == 0u) {
                    e.First = key;
                    e.Second = value;
                    e.CachedHash = h;
                    e.Occupied = 1u;
                    ++m_Count;
                    return;
                }
                if (e.CachedHash == h && Eq{}(e.First, key)) {
                    e.Second = value;
                    return;
                }
                idx = (idx + 1u) & mask;
            }
        }

        TrackedTempArena& m_Arena;
        Entry* m_Entries = nullptr;
        size_t m_Capacity = 0u;
        size_t m_Count = 0u;
    };

} // namespace Kite
