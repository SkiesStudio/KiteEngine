#pragma once

#include <Kite/Export.hpp>
#include <Kite/VFXSchemaTypes.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct VFXPooledSlotInfo {
        VFXInstanceHandle Handle{};
        uint64_t AssetKey = 0;
        int32_t Priority = 0;
        glm::vec3 WorldPosition{0.0f};
        bool Active = false;
        bool Evictable = true;
        uint64_t AcquireSeq = 0;
    };

    class VFXInstancePool {
    public:
        VFXInstancePool() = default;
        KITE_API ~VFXInstancePool();
        KITE_API VFXInstancePool(const VFXInstancePool& other);
        KITE_API VFXInstancePool& operator=(const VFXInstancePool& other);
        KITE_API VFXInstancePool(VFXInstancePool&& other) noexcept;
        KITE_API VFXInstancePool& operator=(VFXInstancePool&& other) noexcept;

        void SetMaxActiveInstances(uint32_t maxActive) { m_MaxActiveInstances = std::max(1u, maxActive); }
        uint32_t GetMaxActiveInstances() const { return m_MaxActiveInstances; }

        void SetMaxIdlePerAsset(uint32_t maxIdle) { m_MaxIdlePerAsset = maxIdle; }
        uint32_t GetMaxIdlePerAsset() const { return m_MaxIdlePerAsset; }

        KITE_API void Clear();

        KITE_API bool Acquire(
            uint64_t assetKey,
            int32_t priority,
            const glm::vec3& worldPos,
            const glm::vec3& observerPos,
            bool hasObserver,
            VFXInstanceHandle& outHandle,
            bool& outReusedExistingSlot,
            VFXInstanceHandle* outEvictedHandle = nullptr,
            bool evictable = true);

        bool Release(VFXInstanceHandle handle);
        void UpdatePosition(VFXInstanceHandle handle, const glm::vec3& worldPos);

        bool IsAlive(VFXInstanceHandle handle) const;
        const VFXPooledSlotInfo* GetSlotInfo(uint32_t slotIndex) const;

        uint32_t GetSlotCount() const { return static_cast<uint32_t>(m_Slots.size()); }
        uint32_t GetActiveCount() const { return m_ActiveCount; }
        uint32_t GetIdleCount() const;
        uint64_t GetDroppedAdmissions() const { return m_DroppedAdmissions; }
        uint64_t GetEvictedCount() const { return m_EvictedCount; }
        uint64_t GetRecycleCount() const { return m_RecycleCount; }

    private:
        void SyncMemoryTelemetry();
        uint32_t NextGeneration(uint32_t slotIdx);
        void PushIdleSlot(uint32_t slotIdx, uint64_t assetKey);

        uint32_t m_MaxActiveInstances = 256u;
        uint32_t m_MaxIdlePerAsset = 32u;
        uint32_t m_ActiveCount = 0u;
        uint64_t m_NextAcquireSeq = 1ull;
        uint64_t m_DroppedAdmissions = 0ull;
        uint64_t m_EvictedCount = 0ull;
        uint64_t m_RecycleCount = 0ull;
        uint64_t m_TrackedMemoryBytes = 0ull;

        std::vector<VFXPooledSlotInfo> m_Slots;
        std::unordered_map<uint64_t, std::vector<uint32_t>> m_IdleByAsset;
        std::vector<uint32_t> m_FreeUntypedSlots;
    };

} // namespace Kite
