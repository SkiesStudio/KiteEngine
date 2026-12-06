#include "RenderTransientFrameInternal.hpp"

namespace Kite {
    RenderTransientCache::RenderTransientCache() : m_Impl(std::make_unique<Impl>()) {}
    RenderTransientCache::~RenderTransientCache() = default;
    RenderTransientCache::RenderTransientCache(RenderTransientCache&&) noexcept = default;
    RenderTransientCache& RenderTransientCache::operator=(RenderTransientCache&&) noexcept = default;

    void RenderTransientCache::Clear() {
        if (!m_Impl) return;
        m_Impl->Entries.clear();
        m_Impl->RetiredGenerations.clear();
        m_Impl->Epoch = 0;
        m_Impl->AliasingSupported = false;
        m_Impl->UseSeq = 0;
        m_Impl->Stats = {};
    }

    void RenderTransientCache::RetireGeneration(uint64_t targetGeneration) {
        if (!targetGeneration || !m_Impl) return;
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsOwnerThread()) return;
        m_Impl->RetiredGenerations.insert(targetGeneration);
        m_Impl->PruneRetired(device);
    }

    RenderTransientCache::CacheStats RenderTransientCache::GetStats() const {
        if (!m_Impl) return {};
        auto stats = m_Impl->Stats;
        stats.DeviceEpoch = m_Impl->Epoch;
        stats.EntryCount = static_cast<uint32_t>(m_Impl->Entries.size());
        uint32_t slotTotal = 0;
        for (const auto& e : m_Impl->Entries) slotTotal += static_cast<uint32_t>(e->Slots.size());
        stats.SlotCount = slotTotal;
        return stats;
    }

    struct RenderTransientBorrowScope::Storage {
        uint64_t Epoch = 0;
        std::shared_ptr<CachedEntry> CachedPlanEntry;
        std::shared_ptr<CachedSlot> CachedAllocationSlot;
        std::vector<uint32_t> Slots;
        std::vector<bool> AliasEmitted;
        uint32_t RemainingAliases = 0u;
        Graph::Plan Plan;
        Diagnostics Info;
        ~Storage() {
            if (CachedAllocationSlot) CachedAllocationSlot->PendingActive = false;
        }
    };

    RenderTransientBorrowScope::RenderTransientBorrowScope() = default;
    RenderTransientBorrowScope::~RenderTransientBorrowScope() = default;

    bool RenderTransientBorrowScope::Prepare(RenderTransientCache& cache,
                                             const RHI::RHIViewTargetDesc& targetDesc,
                                             uint64_t targetGeneration,
                                             const Graph::Plan& declarations,
                                             RenderTransientFrame::AllocationMode mode,
                                             uint64_t graphSignature) {
        if (m_Pending) Abandon();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || !cache.m_Impl ||
            (mode != RenderTransientFrame::AllocationMode::Committed &&
             mode != RenderTransientFrame::AllocationMode::PlacedUnaliased &&
             mode != RenderTransientFrame::AllocationMode::AliasingIfValidated)) {
            m_Error = "Cannot prepare transient borrow scope in current owner/state";
            return false;
        }
        auto candidate = std::make_unique<Storage>();
        candidate->Epoch = device.GetEpoch();
        bool fromPlanCache = false, fromAllocationCache = false;
        if (!cache.m_Impl->Acquire(targetDesc, targetGeneration, declarations, mode, graphSignature, false,
                                    candidate->Plan, candidate->Slots, candidate->CachedPlanEntry,
                                    candidate->CachedAllocationSlot, fromPlanCache, fromAllocationCache, m_Error)) {
            return false;
        }
        candidate->AliasEmitted.assign(candidate->Plan.AliasEvents.size(), false);
        candidate->RemainingAliases = static_cast<uint32_t>(candidate->Plan.AliasEvents.size());
        const bool committed = mode == RenderTransientFrame::AllocationMode::Committed ||
            (mode == RenderTransientFrame::AllocationMode::AliasingIfValidated &&
             !device.GetCapabilities().SupportsTransientResourceAliasing);
        auto& info = candidate->Info;
        info.Valid = true;
        info.UsesPlacedMemory = !committed;
        info.UsesAliasing = !candidate->Plan.AliasEvents.empty();
        info.FromPlanCache = fromPlanCache;
        info.FromAllocationCache = fromAllocationCache;
        info.DeviceEpoch = device.GetEpoch();
        info.NativeRequestedBytes = candidate->CachedAllocationSlot->NativeRequestedBytes;
        info.AllocatedBackingBytes = candidate->CachedAllocationSlot->Resources.GetAllocatedBytes();
        info.EstimatedPlanBytes = candidate->Plan.PlannedAllocationBytes;
        info.ResourceCount = static_cast<uint32_t>(candidate->Plan.Resources.size());
        info.TransientCount = static_cast<uint32_t>(candidate->CachedPlanEntry->TransientIds.size());
        info.BlockCount = candidate->Plan.BlockCount;
        info.AliasEventCount = static_cast<uint32_t>(candidate->Plan.AliasEvents.size());
        info.Diagnostic = candidate->Plan.Diagnostic;
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::RHITransientUnaliased, candidate->Plan.UnaliasedAllocationBytes);
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::RHITransientAliased, info.AllocatedBackingBytes);
        m_Pending = std::move(candidate);
        m_Error.clear();
        return true;
    }

    RHI::RHITexture* RenderTransientBorrowScope::GetTexture(Graph::Resource resource) const {
        auto& device = RHI::RHIDevice::Get();
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        if (!device.IsOwnerThread() || !frame || frame->Epoch != device.GetEpoch() ||
            !frame->CachedAllocationSlot || resource >= frame->Slots.size() ||
            frame->Slots[resource] == UINT32_MAX) {
            return nullptr;
        }
        return frame->CachedAllocationSlot->Resources.GetTexture(frame->Slots[resource]);
    }

    RHI::RHIBuffer* RenderTransientBorrowScope::GetBuffer(Graph::Resource resource) const {
        auto& device = RHI::RHIDevice::Get();
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        if (!device.IsOwnerThread() || !frame || frame->Epoch != device.GetEpoch() ||
            !frame->CachedAllocationSlot || resource >= frame->Slots.size() ||
            frame->Slots[resource] == UINT32_MAX) {
            return nullptr;
        }
        return frame->CachedAllocationSlot->Resources.GetBuffer(frame->Slots[resource]);
    }

    bool RenderTransientBorrowScope::EmitAliasesForTextures(RHI::RHICommandBuffer& commands,
                                                            const std::vector<nri::Texture*>& textures,
                                                            const std::vector<RHI::RHIResourceLayout>& layouts,
                                                            bool* outEmittedAny) {
        if (outEmittedAny) *outEmittedAny = false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || !m_Pending || m_Pending->Epoch != device.GetEpoch() || !m_Pending->CachedAllocationSlot) {
            m_Error = "No active transient borrow scope for alias barriers";
            return false;
        }
        auto& frame = *m_Pending;
        if (frame.RemainingAliases == 0u) return true;
        auto& resources = frame.CachedAllocationSlot->Resources;
        auto emitRecursive = [&](Graph::Resource targetRes, RHI::RHIAccess nextAccess) -> bool {
            const uint32_t targetSlot = frame.Slots[targetRes];
            const auto* targetView = resources.Get(targetSlot);
            const auto* targetReq = resources.GetRequirements(targetSlot);
            const uint64_t targetOffset = resources.GetByteOffset(targetSlot);
            const uint32_t targetHeap = resources.GetHeapIndex(targetSlot);
            if (!targetView || !targetReq || targetHeap == UINT32_MAX) {
                m_Error = "Transient alias destination requirements missing";
                return false;
            }
            const uint64_t targetEnd = targetOffset + targetReq->SizeBytes;
            std::vector<Graph::Resource> worklist{targetRes};
            std::vector<bool> visited(frame.Plan.Resources.size(), false);
            visited[targetRes] = true;
            while (!worklist.empty()) {
                const Graph::Resource curNext = worklist.back();
                worklist.pop_back();
                for (size_t eventIndex = 0; eventIndex < frame.Plan.AliasEvents.size(); ++eventIndex) {
                    if (curNext == targetRes && frame.AliasEmitted[eventIndex]) continue;
                    const auto& event = frame.Plan.AliasEvents[eventIndex];
                    if (event.Next != curNext) continue;
                    const uint32_t prevSlot = frame.Slots[event.Previous];
                    const auto* prevView = resources.Get(prevSlot);
                    const auto* prevReq = resources.GetRequirements(prevSlot);
                    if (!prevView || !prevReq) {
                        m_Error = "Transient alias previous view missing";
                        return false;
                    }
                    const uint64_t prevOffset = resources.GetByteOffset(prevSlot);
                    const uint32_t prevHeap = resources.GetHeapIndex(prevSlot);
                    const bool overlapsTarget = prevHeap == targetHeap &&
                        prevOffset < targetEnd && targetOffset < (prevOffset + prevReq->SizeBytes);
                    if (overlapsTarget) {
                        if (device.GetResources().CanAliasAfterUse(commands.GetNative(), prevView->Lease, targetView->Lease)) {
                            RHI::RHIAccess prevAccess = RHI::RHIAccess::None;
                            if (!ResolveAliasPreviousAccess(frame.Plan, event, prevAccess, m_Error)) return false;
                            if (!resources.RecordAlias(commands, prevSlot, targetSlot, prevAccess, nextAccess)) {
                                m_Error = "Transient borrow scope alias barrier failed";
                                return false;
                            }
                            if (outEmittedAny) *outEmittedAny = true;
                        } else if (event.Previous < visited.size() && !visited[event.Previous]) {
                            visited[event.Previous] = true;
                            worklist.push_back(event.Previous);
                        }
                    }
                    if (curNext == targetRes && !frame.AliasEmitted[eventIndex]) {
                        frame.AliasEmitted[eventIndex] = true;
                        if (frame.RemainingAliases > 0u) --frame.RemainingAliases;
                    }
                }
            }
            return true;
        };

        for (size_t eventIndex = 0; eventIndex < frame.Plan.AliasEvents.size(); ++eventIndex) {
            if (frame.AliasEmitted[eventIndex]) continue;
            const auto& event = frame.Plan.AliasEvents[eventIndex];
            const uint32_t nextSlot = frame.Slots[event.Next];
            const auto* nextView = resources.Get(nextSlot);
            if (!nextView) {
                m_Error = "Transient alias destination view missing";
                return false;
            }
            if (!nextView->Texture) {
                if (nextView->Buffer) continue;
                m_Error = "Transient alias destination texture missing";
                return false;
            }
            size_t matchIndex = SIZE_MAX;
            for (size_t k = 0; k < textures.size(); ++k) {
                if (textures[k] == nextView->Texture) {
                    matchIndex = k;
                    break;
                }
            }
            if (matchIndex == SIZE_MAX) continue;

            RHI::RHIAccess nextAccess = RHI::RHIAccess::None;
            if (matchIndex < layouts.size() && layouts[matchIndex] != RHI::RHIResourceLayout::Undefined) {
                nextAccess = AccessForLayout(layouts[matchIndex]);
            }
            if (nextAccess == RHI::RHIAccess::None) nextAccess = InferAliasNextAccess(frame.Plan, event);
            if (nextAccess == RHI::RHIAccess::None) {
                m_Error = "Transient alias initial access metadata missing";
                return false;
            }
            if (!emitRecursive(event.Next, nextAccess)) return false;
        }
        return true;
    }

    bool RenderTransientBorrowScope::EmitAliasesForBuffers(RHI::RHICommandBuffer& commands,
                                                           const std::vector<nri::Buffer*>& buffers,
                                                           const std::vector<RHI::RHIAccess>& accesses,
                                                           bool* outEmittedAny) {
        if (outEmittedAny) *outEmittedAny = false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || !m_Pending || m_Pending->Epoch != device.GetEpoch() || !m_Pending->CachedAllocationSlot) {
            m_Error = "No active transient borrow scope for buffer alias barriers";
            return false;
        }
        auto& frame = *m_Pending;
        if (frame.RemainingAliases == 0u) return true;
        auto& resources = frame.CachedAllocationSlot->Resources;
        auto emitRecursive = [&](Graph::Resource targetRes, RHI::RHIAccess nextAccess) -> bool {
            const uint32_t targetSlot = frame.Slots[targetRes];
            const auto* targetView = resources.Get(targetSlot);
            const auto* targetReq = resources.GetRequirements(targetSlot);
            const uint64_t targetOffset = resources.GetByteOffset(targetSlot);
            const uint32_t targetHeap = resources.GetHeapIndex(targetSlot);
            if (!targetView || !targetReq || targetHeap == UINT32_MAX) {
                m_Error = "Transient alias destination buffer requirements missing";
                return false;
            }
            const uint64_t targetEnd = targetOffset + targetReq->SizeBytes;
            std::vector<Graph::Resource> worklist{targetRes};
            std::vector<bool> visited(frame.Plan.Resources.size(), false);
            visited[targetRes] = true;
            while (!worklist.empty()) {
                const Graph::Resource curNext = worklist.back();
                worklist.pop_back();
                for (size_t eventIndex = 0; eventIndex < frame.Plan.AliasEvents.size(); ++eventIndex) {
                    if (curNext == targetRes && frame.AliasEmitted[eventIndex]) continue;
                    const auto& event = frame.Plan.AliasEvents[eventIndex];
                    if (event.Next != curNext) continue;
                    const uint32_t prevSlot = frame.Slots[event.Previous];
                    const auto* prevView = resources.Get(prevSlot);
                    const auto* prevReq = resources.GetRequirements(prevSlot);
                    if (!prevView || !prevReq) {
                        m_Error = "Transient alias previous buffer view missing";
                        return false;
                    }
                    const uint64_t prevOffset = resources.GetByteOffset(prevSlot);
                    const uint32_t prevHeap = resources.GetHeapIndex(prevSlot);
                    const bool overlapsTarget = prevHeap == targetHeap &&
                        prevOffset < targetEnd && targetOffset < (prevOffset + prevReq->SizeBytes);
                    if (overlapsTarget) {
                        if (device.GetResources().CanAliasAfterUse(commands.GetNative(), prevView->Lease, targetView->Lease)) {
                            RHI::RHIAccess prevAccess = RHI::RHIAccess::None;
                            if (!ResolveAliasPreviousAccess(frame.Plan, event, prevAccess, m_Error)) return false;
                            if (!resources.RecordAlias(commands, prevSlot, targetSlot, prevAccess, nextAccess)) {
                                m_Error = "Transient borrow scope buffer alias barrier failed";
                                return false;
                            }
                            if (outEmittedAny) *outEmittedAny = true;
                        } else if (event.Previous < visited.size() && !visited[event.Previous]) {
                            visited[event.Previous] = true;
                            worklist.push_back(event.Previous);
                        }
                    }
                    if (curNext == targetRes && !frame.AliasEmitted[eventIndex]) {
                        frame.AliasEmitted[eventIndex] = true;
                        if (frame.RemainingAliases > 0u) --frame.RemainingAliases;
                    }
                }
            }
            return true;
        };

        for (size_t eventIndex = 0; eventIndex < frame.Plan.AliasEvents.size(); ++eventIndex) {
            if (frame.AliasEmitted[eventIndex]) continue;
            const auto& event = frame.Plan.AliasEvents[eventIndex];
            const uint32_t nextSlot = frame.Slots[event.Next];
            const auto* nextView = resources.Get(nextSlot);
            if (!nextView) {
                m_Error = "Transient alias destination buffer view missing";
                return false;
            }
            if (!nextView->Buffer) {
                if (nextView->Texture) continue;
                m_Error = "Transient alias destination buffer missing";
                return false;
            }
            size_t matchIndex = SIZE_MAX;
            for (size_t k = 0; k < buffers.size(); ++k) {
                if (buffers[k] == nextView->Buffer) {
                    matchIndex = k;
                    break;
                }
            }
            if (matchIndex == SIZE_MAX) continue;

            RHI::RHIAccess nextAccess = (matchIndex < accesses.size()) ? accesses[matchIndex] : RHI::RHIAccess::None;
            if (nextAccess == RHI::RHIAccess::None) nextAccess = InferAliasNextAccess(frame.Plan, event);
            if (nextAccess == RHI::RHIAccess::None) {
                m_Error = "Transient alias initial buffer access metadata missing";
                return false;
            }
            if (!emitRecursive(event.Next, nextAccess)) return false;
        }
        return true;
    }

    bool RenderTransientBorrowScope::KeepAliveAll(RHI::RHICommandBuffer& commands) const {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || !m_Pending || m_Pending->Epoch != device.GetEpoch() || !m_Pending->CachedAllocationSlot) {
            return false;
        }
        return m_Pending->CachedAllocationSlot->Resources.KeepAliveAll(commands);
    }

    bool RenderTransientBorrowScope::MarkSubmitted(const RHI::RHICompletionToken& token) {
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Pending || m_Pending->Epoch != device.GetEpoch()) {
            return false;
        }
        if (m_Pending->CachedAllocationSlot) {
            m_Pending->CachedAllocationSlot->LastUsedToken = token;
            m_Pending->CachedAllocationSlot->PendingActive = false;
        }
        m_Published = std::move(m_Pending);
        m_Error.clear();
        return true;
    }

    void RenderTransientBorrowScope::Abandon() {
        if (!RHI::RHIDevice::Get().IsOwnerThread() || !m_Pending) return;
        if (m_Pending->CachedAllocationSlot) {
            m_Pending->CachedAllocationSlot->PendingActive = false;
        }
        m_Pending.reset();
        m_Error.clear();
    }

    void RenderTransientBorrowScope::ClearPublished() {
        m_Pending.reset();
        m_Published.reset();
        m_Error.clear();
    }

    RenderTransientBorrowScope::Diagnostics RenderTransientBorrowScope::GetDiagnostics() const {
        auto& device = RHI::RHIDevice::Get();
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        if (!device.IsOwnerThread() || !frame || frame->Epoch != device.GetEpoch()) return {};
        return frame->Info;
    }

    const Graph::Plan* RenderTransientBorrowScope::GetPlan() const {
        auto& device = RHI::RHIDevice::Get();
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        return (device.IsOwnerThread() && frame && frame->Epoch == device.GetEpoch()) ? &frame->Plan : nullptr;
    }

} // namespace Kite
