#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <algorithm>
#include <limits>

namespace Kite::RHI {

    const std::vector<nri::DescriptorSet*> RHIDescriptorRing::s_EmptySets{};

    bool RHIDescriptorRing::Init(const RHIDescriptorRingDesc& desc, PrepareSlotFn prepareSlot) {
        Shutdown();
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || desc.PoolDesc.MaxDescriptorSets == 0) {
            return false;
        }

        m_Desc = desc;
        m_Desc.MinSlots = std::max(2u, desc.MinSlots);
        m_Desc.MaxSlots = std::max(m_Desc.MinSlots, desc.MaxSlots);
        if (m_Desc.DebugName.empty()) {
            m_Desc.DebugName = desc.PoolDesc.DebugName.empty() ? "RHIDescriptorRing" : desc.PoolDesc.DebugName;
        }
        m_PrepareSlot = std::move(prepareSlot);

        m_Slots.resize(m_Desc.MinSlots);
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (!InitSlot(i, m_Desc.PoolDesc, m_Slots[i])) {
                Shutdown();
                return false;
            }
        }

        m_ActiveSlot = 0;
        m_Initialized = true;
        return true;
    }

    void RHIDescriptorRing::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.Sets.clear();
            slot.Pool.Shutdown();
            slot.LastUsedToken = {};
        }
        m_Slots.clear();
        m_PrepareSlot = {};
        m_ActiveSlot = 0;
        m_Initialized = false;
    }

    bool RHIDescriptorRing::IsValid() const {
        return m_Initialized && m_ActiveSlot < m_Slots.size() && m_Slots[m_ActiveSlot].Pool.IsValid();
    }

    bool RHIDescriptorRing::InitSlot(size_t slotIndex, const RHIDescriptorPoolDesc& baseDesc, Slot& outSlot) {
        outSlot.Sets.clear();
        outSlot.Pool.Shutdown();
        outSlot.LastUsedToken = {};
        outSlot.NeedsCompletionStamp = false;

        RHIDescriptorPoolDesc slotDesc = baseDesc;
        if (slotDesc.DebugName.empty() || slotDesc.DebugName == "RHIDescriptorPool") {
            slotDesc.DebugName = m_Desc.DebugName + "_Slot" + std::to_string(slotIndex);
        }
        if (!outSlot.Pool.Init(slotDesc)) {
            return false;
        }
        if (m_PrepareSlot && !m_PrepareSlot(outSlot.Pool, outSlot.Sets)) {
            outSlot.Sets.clear();
            outSlot.Pool.Shutdown();
            return false;
        }
        return true;
    }

    bool RHIDescriptorRing::IsSlotBusy(RHIDevice& device, const Slot& slot) {
        if (!slot.Pool.IsValid()) {
            return true;
        }
        if (slot.LastUsedToken && !device.IsCompleted(slot.LastUsedToken)) {
            return true;
        }
        return slot.Pool.IsInUse();
    }

    bool RHIDescriptorRing::EnsureIdleSlot(bool advanceEvenIfCurrentIdle) {
        if (!m_Initialized || m_Slots.empty()) {
            return false;
        }

        auto& device = RHIDevice::Get();
        const uint64_t epoch = device.GetEpoch();
        auto isSlotBusyCached = [&](const Slot& slot) -> bool {
            if (!slot.Pool.IsValid()) {
                return true;
            }
            if (slot.LastUsedToken && slot.LastUsedToken.Epoch == epoch &&
                slot.LastUsedToken.Value > device.GetCompletedSubmissionValue(slot.LastUsedToken.Queue)) {
                return true;
            }
            return slot.Pool.IsInUse();
        };

        auto tryAcquireCached = [&]() -> bool {
            if (!advanceEvenIfCurrentIdle && m_ActiveSlot < m_Slots.size() &&
                !isSlotBusyCached(m_Slots[m_ActiveSlot])) {
                auto& active = m_Slots[m_ActiveSlot];
                if (m_Desc.LinearResetOnAcquire && active.Pool.GetAllocatedSetCount() > 0) {
                    active.Pool.Reset();
                }
                if (!active.Pool.IsValid()) {
                    return false;
                }
                active.NeedsCompletionStamp = true;
                return true;
            }

            const size_t count = m_Slots.size();
            for (size_t offset = 1; offset <= count; ++offset) {
                const size_t idx = (m_ActiveSlot + offset) % count;
                if (!isSlotBusyCached(m_Slots[idx])) {
                    if (m_Desc.LinearResetOnAcquire && m_Slots[idx].Pool.GetAllocatedSetCount() > 0) {
                        m_Slots[idx].Pool.Reset();
                    }
                    if (m_Slots[idx].Pool.IsValid()) {
                        m_ActiveSlot = idx;
                        m_Slots[idx].NeedsCompletionStamp = true;
                        return true;
                    }
                }
            }
            return false;
        };

        if (tryAcquireCached()) {
            return true;
        }
        device.PollCompletedSubmissions();
        if (tryAcquireCached()) {
            return true;
        }

        if (m_Slots.size() < m_Desc.MaxSlots) {
            Slot growthSlot;
            if (InitSlot(m_Slots.size(), m_Desc.PoolDesc, growthSlot)) {
                growthSlot.NeedsCompletionStamp = true;
                m_Slots.push_back(std::move(growthSlot));
                m_ActiveSlot = m_Slots.size() - 1;
                return true;
            }
        }

        // Wait on the oldest uncompleted submitted slot when burst capacity is full.
        size_t oldestIdx = m_Slots.size();
        uint64_t oldestValue = (std::numeric_limits<uint64_t>::max)();
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            const auto& token = m_Slots[i].LastUsedToken;
            if (token && token.Epoch == epoch && !device.IsCompleted(token) && token.Value < oldestValue) {
                oldestValue = token.Value;
                oldestIdx = i;
            }
        }
        if (oldestIdx < m_Slots.size() &&
            device.WaitForCompletion(m_Slots[oldestIdx].LastUsedToken) &&
            !IsSlotBusy(device, m_Slots[oldestIdx])) {
            if (m_Desc.LinearResetOnAcquire && m_Slots[oldestIdx].Pool.GetAllocatedSetCount() > 0) {
                m_Slots[oldestIdx].Pool.Reset();
            }
            if (m_Slots[oldestIdx].Pool.IsValid()) {
                m_ActiveSlot = oldestIdx;
                m_Slots[oldestIdx].NeedsCompletionStamp = true;
                return true;
            }
        }

        return false;
    }

    bool RHIDescriptorRing::EnsureActiveCapacity(uint32_t minSets, uint32_t minTextures) {
        if (!EnsureIdleSlot(false)) {
            return false;
        }
        auto& active = m_Slots[m_ActiveSlot];
        const auto& current = active.Pool.GetDesc();
        if (current.MaxDescriptorSets >= minSets && current.MaxTextures >= minTextures) {
            return true;
        }
        RHIDescriptorPoolDesc grown = m_Desc.PoolDesc;
        grown.MaxDescriptorSets = std::max(grown.MaxDescriptorSets, minSets);
        grown.MaxTextures = std::max(grown.MaxTextures, minTextures);
        m_Desc.PoolDesc = grown;
        if (!InitSlot(m_ActiveSlot, grown, active)) {
            return false;
        }
        active.NeedsCompletionStamp = true;
        return true;
    }

    RHIDescriptorPool* RHIDescriptorRing::GetActivePool() {
        return (m_Initialized && m_ActiveSlot < m_Slots.size()) ? &m_Slots[m_ActiveSlot].Pool : nullptr;
    }

    const RHIDescriptorPool* RHIDescriptorRing::GetActivePool() const {
        return (m_Initialized && m_ActiveSlot < m_Slots.size()) ? &m_Slots[m_ActiveSlot].Pool : nullptr;
    }

    std::vector<nri::DescriptorSet*>& RHIDescriptorRing::GetActiveSets() {
        static std::vector<nri::DescriptorSet*> empty;
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size()) {
            empty.clear();
            return empty;
        }
        return m_Slots[m_ActiveSlot].Sets;
    }

    const std::vector<nri::DescriptorSet*>& RHIDescriptorRing::GetActiveSets() const {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size()) {
            return s_EmptySets;
        }
        return m_Slots[m_ActiveSlot].Sets;
    }

    nri::DescriptorSet* RHIDescriptorRing::GetActiveSet(size_t index) const {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size()) {
            return nullptr;
        }
        const auto& sets = m_Slots[m_ActiveSlot].Sets;
        return index < sets.size() ? sets[index] : nullptr;
    }

    RHICompletionToken RHIDescriptorRing::GetSlotCompletion(size_t slotIndex) const {
        return slotIndex < m_Slots.size() ? m_Slots[slotIndex].LastUsedToken : RHICompletionToken{};
    }

    void RHIDescriptorRing::StampActiveCompletion(RHICompletionToken token) {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size() || !token) {
            return;
        }
        auto& device = RHIDevice::Get();
        auto& slot = m_Slots[m_ActiveSlot];
        const bool alreadyPending = slot.LastUsedToken &&
            slot.LastUsedToken.Epoch == token.Epoch &&
            !device.IsCompleted(slot.LastUsedToken);
        if (slot.NeedsCompletionStamp || !alreadyPending) {
            slot.LastUsedToken = token;
            slot.NeedsCompletionStamp = false;
        }
    }

    void RHIDescriptorRing::StampAllActiveInUse(RHICompletionToken token) {
        if (!m_Initialized || !token) {
            return;
        }
        auto& device = RHIDevice::Get();
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            auto& slot = m_Slots[i];
            const bool alreadyPending = slot.LastUsedToken &&
                slot.LastUsedToken.Epoch == token.Epoch &&
                !device.IsCompleted(slot.LastUsedToken);
            if (slot.NeedsCompletionStamp || (!alreadyPending && slot.Pool.IsInUse())) {
                slot.LastUsedToken = token;
                slot.NeedsCompletionStamp = false;
            }
        }
    }

}
