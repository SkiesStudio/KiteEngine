#pragma once

#include <Kite/Export.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Kite::RHI {

    struct RHIDescriptorRingDesc {
        RHIDescriptorPoolDesc PoolDesc;
        uint32_t MinSlots = 2;
        uint32_t MaxSlots = 8;
        bool LinearResetOnAcquire = false;
        std::string DebugName = "RHIDescriptorRing";
    };

    // Frame-token-indexed multi-slot descriptor arena ring (N >= 2).
    // Prevents in-place mutation or pool reset on descriptors referenced by
    // in-flight submissions or open command recordings.
    class RHIDescriptorRing {
    public:
        using PrepareSlotFn = std::function<bool(RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets)>;

        RHIDescriptorRing() = default;
        ~RHIDescriptorRing() { Shutdown(); }

        RHIDescriptorRing(const RHIDescriptorRing&) = delete;
        RHIDescriptorRing& operator=(const RHIDescriptorRing&) = delete;
        RHIDescriptorRing(RHIDescriptorRing&&) noexcept = default;
        RHIDescriptorRing& operator=(RHIDescriptorRing&&) noexcept = default;

        KITE_API bool Init(const RHIDescriptorRingDesc& desc, PrepareSlotFn prepareSlot = {});
        KITE_API void Shutdown();

        KITE_API bool IsValid() const;
        KITE_API bool EnsureIdleSlot(bool advanceEvenIfCurrentIdle = true);
        KITE_API bool EnsureActiveCapacity(uint32_t minSets, uint32_t minTextures);

        KITE_API RHIDescriptorPool* GetActivePool();
        KITE_API const RHIDescriptorPool* GetActivePool() const;
        KITE_API std::vector<nri::DescriptorSet*>& GetActiveSets();
        KITE_API const std::vector<nri::DescriptorSet*>& GetActiveSets() const;
        KITE_API nri::DescriptorSet* GetActiveSet(size_t index) const;

        size_t GetActiveSlotIndex() const { return m_ActiveSlot; }
        size_t GetSlotCount() const { return m_Slots.size(); }
        KITE_API RHICompletionToken GetSlotCompletion(size_t slotIndex) const;

        KITE_API void StampActiveCompletion(RHICompletionToken token);
        KITE_API void StampAllActiveInUse(RHICompletionToken token);

    private:
        struct Slot {
            RHIDescriptorPool Pool;
            std::vector<nri::DescriptorSet*> Sets;
            RHICompletionToken LastUsedToken{};
            bool NeedsCompletionStamp = false;
        };

        bool InitSlot(size_t slotIndex, const RHIDescriptorPoolDesc& poolDesc, Slot& outSlot);
        static bool IsSlotBusy(RHIDevice& device, const Slot& slot);

        RHIDescriptorRingDesc m_Desc{};
        PrepareSlotFn m_PrepareSlot{};
        std::vector<Slot> m_Slots;
        size_t m_ActiveSlot = 0;
        bool m_Initialized = false;
        static const std::vector<nri::DescriptorSet*> s_EmptySets;
    };

}
