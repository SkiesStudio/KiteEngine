#include <Kite/RHI/RHIBufferRing.hpp>
#include <algorithm>
#include <limits>

namespace Kite::RHI {

    bool RHIBufferRing::Init(const RHIBufferRingDesc& desc, const void* initialData) {
        Shutdown();
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || desc.BufferDesc.Size == 0) {
            return false;
        }

        m_Desc = desc;
        m_Desc.MinSlots = std::max(1u, desc.MinSlots);
        m_Desc.MaxSlots = std::max(m_Desc.MinSlots, desc.MaxSlots);
        if (m_Desc.BufferDesc.DebugName.empty()) {
            m_Desc.BufferDesc.DebugName = "RHIBufferRing";
        }

        m_Slots.resize(m_Desc.MinSlots);
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (!InitSlot(i, m_Desc.BufferDesc.Size, initialData, m_Slots[i])) {
                Shutdown();
                return false;
            }
        }

        m_ActiveSlot = 0;
        m_Initialized = true;
        return true;
    }

    void RHIBufferRing::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.Buffer.Shutdown();
            slot.LastUsedToken = {};
        }
        m_Slots.clear();
        m_ActiveSlot = 0;
        m_Initialized = false;
    }

    bool RHIBufferRing::IsValid() const {
        return m_Initialized && m_ActiveSlot < m_Slots.size() && m_Slots[m_ActiveSlot].Buffer.IsValid();
    }

    bool RHIBufferRing::InitSlot(size_t /*slotIndex*/, uint64_t bytes, const void* initialData, Slot& outSlot) {
        RHIBufferDesc slotDesc = m_Desc.BufferDesc;
        slotDesc.Size = std::max(slotDesc.Size, bytes);
        RHIBuffer candidate;
        if (!candidate.Init(slotDesc, initialData)) {
            return false;
        }
        outSlot.Buffer = std::move(candidate);
        outSlot.LastUsedToken = {};
        outSlot.NeedsCompletionStamp = false;
        return true;
    }

    bool RHIBufferRing::IsSlotBusy(RHIDevice& device, const Slot& slot) {
        if (!slot.Buffer.IsValid()) {
            return false;
        }
        if (slot.LastUsedToken && !device.IsCompleted(slot.LastUsedToken)) {
            return true;
        }
        return device.GetResources().IsInUse(slot.Buffer.AcquireLease());
    }

    RHIBuffer* RHIBufferRing::AcquireIdle(uint64_t requiredBytes, const void* initialData) {
        if (!m_Initialized || m_Slots.empty()) {
            return nullptr;
        }

        auto& device = RHIDevice::Get();
        const uint64_t epoch = device.GetEpoch();
        const uint64_t neededSize = std::max(requiredBytes, m_Desc.BufferDesc.Size);

        auto isSlotBusyCached = [&](const Slot& slot) -> bool {
            if (!slot.Buffer.IsValid()) {
                return false;
            }
            if (slot.LastUsedToken && slot.LastUsedToken.Epoch == epoch &&
                slot.LastUsedToken.Value > device.GetCompletedSubmissionValue(slot.LastUsedToken.Queue)) {
                return true;
            }
            return device.GetResources().IsInUse(slot.Buffer.AcquireLease());
        };

        auto prepareSelected = [&](size_t idx) -> RHIBuffer* {
            auto& slot = m_Slots[idx];
            if (!slot.Buffer.IsValid() || slot.Buffer.GetSize() < neededSize) {
                if (!InitSlot(idx, neededSize, initialData, slot)) {
                    return nullptr;
                }
            }
            m_ActiveSlot = idx;
            slot.NeedsCompletionStamp = true;
            return &slot.Buffer;
        };

        // Prefer advancing off the active slot when multiple slots exist so an active
        // frame recording never touches the slot used by a prior submission unless idle.
        for (size_t step = 0; step < m_Slots.size(); ++step) {
            const size_t idx = (m_ActiveSlot + step) % m_Slots.size();
            if (!isSlotBusyCached(m_Slots[idx])) {
                return prepareSelected(idx);
            }
        }

        device.PollCompletedSubmissions();
        for (size_t step = 0; step < m_Slots.size(); ++step) {
            const size_t idx = (m_ActiveSlot + step) % m_Slots.size();
            if (!isSlotBusyCached(m_Slots[idx])) {
                return prepareSelected(idx);
            }
        }

        if (m_Slots.size() < m_Desc.MaxSlots) {
            Slot newSlot;
            if (!InitSlot(m_Slots.size(), neededSize, initialData, newSlot)) {
                return nullptr;
            }
            newSlot.NeedsCompletionStamp = true;
            m_Slots.push_back(std::move(newSlot));
            m_ActiveSlot = m_Slots.size() - 1;
            return &m_Slots[m_ActiveSlot].Buffer;
        }

        size_t oldestIdx = m_ActiveSlot;
        uint64_t oldestValue = std::numeric_limits<uint64_t>::max();
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            const uint64_t v = m_Slots[i].LastUsedToken ? m_Slots[i].LastUsedToken.Value : 0;
            if (v < oldestValue) {
                oldestValue = v;
                oldestIdx = i;
            }
        }

        if (m_Slots[oldestIdx].LastUsedToken &&
            !device.WaitForCompletion(m_Slots[oldestIdx].LastUsedToken)) {
            return nullptr;
        }
        device.PollCompletedSubmissions();
        if (IsSlotBusy(device, m_Slots[oldestIdx])) {
            return nullptr;
        }
        return prepareSelected(oldestIdx);
    }

    bool RHIBufferRing::UpdateActiveData(const void* data, uint64_t size, uint64_t offset) {
        if (!data || !size) {
            return false;
        }
        auto* buffer = AcquireIdle(offset + size);
        if (!buffer) {
            return false;
        }
        return buffer->UpdateData(data, size, offset);
    }

    RHIBuffer* RHIBufferRing::GetActiveBuffer() {
        if (!IsValid()) return nullptr;
        return &m_Slots[m_ActiveSlot].Buffer;
    }

    const RHIBuffer* RHIBufferRing::GetActiveBuffer() const {
        if (!IsValid()) return nullptr;
        return &m_Slots[m_ActiveSlot].Buffer;
    }

    RHIBuffer& RHIBufferRing::GetActiveRef() {
        return m_Slots[m_ActiveSlot].Buffer;
    }

    const RHIBuffer& RHIBufferRing::GetActiveRef() const {
        return m_Slots[m_ActiveSlot].Buffer;
    }

    void RHIBufferRing::StampActive(RHICompletionToken token) {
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

    void RHIBufferRing::StampAllActiveInUse(RHICompletionToken token) {
        if (!m_Initialized || !token) return;
        auto& device = RHIDevice::Get();
        const auto& resources = device.GetResources();
        for (auto& slot : m_Slots) {
            if (!slot.Buffer.IsValid()) continue;
            const bool alreadyPending = slot.LastUsedToken &&
                slot.LastUsedToken.Epoch == token.Epoch &&
                !device.IsCompleted(slot.LastUsedToken);
            if (slot.NeedsCompletionStamp || (!alreadyPending && resources.IsInUse(slot.Buffer.AcquireLease()))) {
                slot.LastUsedToken = token;
                slot.NeedsCompletionStamp = false;
            }
        }
    }

}
