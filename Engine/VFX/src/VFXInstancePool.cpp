#include <Kite/VFXInstancePool.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <limits>

namespace Kite {

    VFXInstancePool::~VFXInstancePool() {
        if (m_TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, m_TrackedMemoryBytes);
            m_TrackedMemoryBytes = 0;
        }
    }

    VFXInstancePool::VFXInstancePool(const VFXInstancePool& other)
        : m_MaxActiveInstances(other.m_MaxActiveInstances),
          m_MaxIdlePerAsset(other.m_MaxIdlePerAsset),
          m_ActiveCount(other.m_ActiveCount),
          m_NextAcquireSeq(other.m_NextAcquireSeq),
          m_DroppedAdmissions(other.m_DroppedAdmissions),
          m_EvictedCount(other.m_EvictedCount),
          m_RecycleCount(other.m_RecycleCount),
          m_TrackedMemoryBytes(0),
          m_Slots(other.m_Slots),
          m_IdleByAsset(other.m_IdleByAsset),
          m_FreeUntypedSlots(other.m_FreeUntypedSlots) {
        SyncMemoryTelemetry();
    }

    VFXInstancePool& VFXInstancePool::operator=(const VFXInstancePool& other) {
        if (this == &other) return *this;
        m_MaxActiveInstances = other.m_MaxActiveInstances;
        m_MaxIdlePerAsset = other.m_MaxIdlePerAsset;
        m_ActiveCount = other.m_ActiveCount;
        m_NextAcquireSeq = other.m_NextAcquireSeq;
        m_DroppedAdmissions = other.m_DroppedAdmissions;
        m_EvictedCount = other.m_EvictedCount;
        m_RecycleCount = other.m_RecycleCount;
        m_Slots = other.m_Slots;
        m_IdleByAsset = other.m_IdleByAsset;
        m_FreeUntypedSlots = other.m_FreeUntypedSlots;
        SyncMemoryTelemetry();
        return *this;
    }

    VFXInstancePool::VFXInstancePool(VFXInstancePool&& other) noexcept
        : m_MaxActiveInstances(other.m_MaxActiveInstances),
          m_MaxIdlePerAsset(other.m_MaxIdlePerAsset),
          m_ActiveCount(other.m_ActiveCount),
          m_NextAcquireSeq(other.m_NextAcquireSeq),
          m_DroppedAdmissions(other.m_DroppedAdmissions),
          m_EvictedCount(other.m_EvictedCount),
          m_RecycleCount(other.m_RecycleCount),
          m_TrackedMemoryBytes(other.m_TrackedMemoryBytes),
          m_Slots(std::move(other.m_Slots)),
          m_IdleByAsset(std::move(other.m_IdleByAsset)),
          m_FreeUntypedSlots(std::move(other.m_FreeUntypedSlots)) {
        other.m_TrackedMemoryBytes = 0;
        other.m_ActiveCount = 0;
    }

    VFXInstancePool& VFXInstancePool::operator=(VFXInstancePool&& other) noexcept {
        if (this == &other) return *this;
        if (m_TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, m_TrackedMemoryBytes);
        }
        m_MaxActiveInstances = other.m_MaxActiveInstances;
        m_MaxIdlePerAsset = other.m_MaxIdlePerAsset;
        m_ActiveCount = other.m_ActiveCount;
        m_NextAcquireSeq = other.m_NextAcquireSeq;
        m_DroppedAdmissions = other.m_DroppedAdmissions;
        m_EvictedCount = other.m_EvictedCount;
        m_RecycleCount = other.m_RecycleCount;
        m_TrackedMemoryBytes = other.m_TrackedMemoryBytes;
        m_Slots = std::move(other.m_Slots);
        m_IdleByAsset = std::move(other.m_IdleByAsset);
        m_FreeUntypedSlots = std::move(other.m_FreeUntypedSlots);
        other.m_TrackedMemoryBytes = 0;
        other.m_ActiveCount = 0;
        return *this;
    }

    void VFXInstancePool::SyncMemoryTelemetry() {
        const uint64_t bytes =
            static_cast<uint64_t>(m_Slots.capacity()) * sizeof(VFXPooledSlotInfo) +
            static_cast<uint64_t>(m_FreeUntypedSlots.capacity()) * sizeof(uint32_t);
        if (bytes != m_TrackedMemoryBytes) {
            auto& memReg = MemoryTelemetryRegistry::Get();
            if (m_TrackedMemoryBytes > 0) {
                memReg.RecordFree(MemoryDomain::VFXPools, m_TrackedMemoryBytes);
            }
            if (bytes > 0) {
                memReg.RecordAlloc(MemoryDomain::VFXPools, bytes);
            }
            m_TrackedMemoryBytes = bytes;
        }
    }

    void VFXInstancePool::Clear() {
        m_Slots.clear();
        m_IdleByAsset.clear();
        m_FreeUntypedSlots.clear();
        m_ActiveCount = 0u;
        m_NextAcquireSeq = 1ull;
        m_DroppedAdmissions = 0ull;
        m_EvictedCount = 0ull;
        m_RecycleCount = 0ull;
        SyncMemoryTelemetry();
    }

    uint32_t VFXInstancePool::NextGeneration(uint32_t slotIdx) {
        uint32_t gen = m_Slots[slotIdx].Handle.Generation + 1u;
        if (gen == 0u) gen = 1u;
        m_Slots[slotIdx].Handle.Generation = gen;
        return gen;
    }

    void VFXInstancePool::PushIdleSlot(uint32_t slotIdx, uint64_t assetKey) {
        auto& bucket = m_IdleByAsset[assetKey];
        if (m_MaxIdlePerAsset == 0u || bucket.size() >= m_MaxIdlePerAsset) {
            m_Slots[slotIdx].AssetKey = 0u;
            m_FreeUntypedSlots.push_back(slotIdx);
            return;
        }
        bucket.push_back(slotIdx);
    }

    bool VFXInstancePool::Acquire(
        uint64_t assetKey,
        int32_t priority,
        const glm::vec3& worldPos,
        const glm::vec3& observerPos,
        bool hasObserver,
        VFXInstanceHandle& outHandle,
        bool& outReusedExistingSlot,
        VFXInstanceHandle* outEvictedHandle,
        bool evictable)
    {
        outHandle = {};
        outReusedExistingSlot = false;
        if (outEvictedHandle) {
            *outEvictedHandle = {};
        }

        auto distSqToObserver = [&](const glm::vec3& p) -> float {
            if (!hasObserver) return 0.0f;
            const glm::vec3 d = p - observerPos;
            return glm::dot(d, d);
        };

        uint32_t chosenSlot = UINT32_MAX;
        bool evictedAny = false;

        if (m_ActiveCount >= m_MaxActiveInstances) {
            uint32_t victimSlot = UINT32_MAX;
            int32_t worstPriority = std::numeric_limits<int32_t>::max();
            float worstDistSq = -1.0f;
            uint64_t worstSeq = std::numeric_limits<uint64_t>::max();

            for (uint32_t i = 0; i < static_cast<uint32_t>(m_Slots.size()); ++i) {
                const auto& slot = m_Slots[i];
                if (!slot.Active || !slot.Evictable) continue;
                const float dSq = distSqToObserver(slot.WorldPosition);
                const bool worseThanBest =
                    (slot.Priority < worstPriority) ||
                    (slot.Priority == worstPriority && dSq > worstDistSq + 1e-4f) ||
                    (slot.Priority == worstPriority && std::abs(dSq - worstDistSq) <= 1e-4f && slot.AcquireSeq < worstSeq);
                if (worseThanBest) {
                    victimSlot = i;
                    worstPriority = slot.Priority;
                    worstDistSq = dSq;
                    worstSeq = slot.AcquireSeq;
                }
            }

            if (victimSlot == UINT32_MAX) {
                ++m_DroppedAdmissions;
                return false;
            }

            const float incomingDistSq = distSqToObserver(worldPos);
            const bool incomingBeatsVictim =
                (priority > worstPriority) ||
                (priority == worstPriority && hasObserver && incomingDistSq + 1e-4f < worstDistSq);
            if (!incomingBeatsVictim) {
                ++m_DroppedAdmissions;
                return false;
            }

            auto& victim = m_Slots[victimSlot];
            if (outEvictedHandle) {
                *outEvictedHandle = victim.Handle;
            }
            victim.Active = false;
            NextGeneration(victimSlot);
            if (m_ActiveCount > 0u) {
                --m_ActiveCount;
            }
            ++m_EvictedCount;
            evictedAny = true;

            if (victim.AssetKey == assetKey) {
                chosenSlot = victimSlot;
                outReusedExistingSlot = true;
            } else {
                PushIdleSlot(victimSlot, victim.AssetKey);
            }
        }

        if (chosenSlot == UINT32_MAX) {
            auto it = m_IdleByAsset.find(assetKey);
            if (it != m_IdleByAsset.end() && !it->second.empty()) {
                chosenSlot = it->second.back();
                it->second.pop_back();
                outReusedExistingSlot = true;
            } else if (!m_FreeUntypedSlots.empty()) {
                chosenSlot = m_FreeUntypedSlots.back();
                m_FreeUntypedSlots.pop_back();
                outReusedExistingSlot = false;
            } else {
                for (auto& [k, bucket] : m_IdleByAsset) {
                    if (!bucket.empty()) {
                        chosenSlot = bucket.back();
                        bucket.pop_back();
                        outReusedExistingSlot = false;
                        break;
                    }
                }
            }
        }

        if (chosenSlot == UINT32_MAX) {
            chosenSlot = static_cast<uint32_t>(m_Slots.size());
            m_Slots.emplace_back();
            m_Slots[chosenSlot].Handle = {chosenSlot, 1u};
            outReusedExistingSlot = false;
        } else {
            NextGeneration(chosenSlot);
            if (!evictedAny) {
                ++m_RecycleCount;
            } else if (outReusedExistingSlot) {
                ++m_RecycleCount;
            }
        }

        auto& info = m_Slots[chosenSlot];
        info.Handle.Slot = chosenSlot;
        info.AssetKey = assetKey;
        info.Priority = priority;
        info.WorldPosition = worldPos;
        info.Active = true;
        info.Evictable = evictable;
        info.AcquireSeq = m_NextAcquireSeq++;
        ++m_ActiveCount;
        SyncMemoryTelemetry();

        outHandle = info.Handle;
        return true;
    }

    bool VFXInstancePool::Release(VFXInstanceHandle handle) {
        if (!handle.IsValid() || handle.Slot >= m_Slots.size()) {
            return false;
        }
        auto& info = m_Slots[handle.Slot];
        if (!info.Active || info.Handle != handle) {
            return false;
        }
        info.Active = false;
        NextGeneration(handle.Slot);
        if (m_ActiveCount > 0u) {
            --m_ActiveCount;
        }
        PushIdleSlot(handle.Slot, info.AssetKey);
        return true;
    }

    void VFXInstancePool::UpdatePosition(VFXInstanceHandle handle, const glm::vec3& worldPos) {
        if (!handle.IsValid() || handle.Slot >= m_Slots.size()) return;
        auto& info = m_Slots[handle.Slot];
        if (info.Active && info.Handle == handle) {
            info.WorldPosition = worldPos;
        }
    }

    bool VFXInstancePool::IsAlive(VFXInstanceHandle handle) const {
        if (!handle.IsValid() || handle.Slot >= m_Slots.size()) return false;
        const auto& info = m_Slots[handle.Slot];
        return info.Active && info.Handle == handle;
    }

    const VFXPooledSlotInfo* VFXInstancePool::GetSlotInfo(uint32_t slotIndex) const {
        return (slotIndex < m_Slots.size()) ? &m_Slots[slotIndex] : nullptr;
    }

    uint32_t VFXInstancePool::GetIdleCount() const {
        return static_cast<uint32_t>(m_Slots.size()) >= m_ActiveCount
            ? (static_cast<uint32_t>(m_Slots.size()) - m_ActiveCount)
            : 0u;
    }

} // namespace Kite
