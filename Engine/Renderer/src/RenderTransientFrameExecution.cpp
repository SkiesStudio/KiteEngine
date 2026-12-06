#include "RenderTransientFrameInternal.hpp"

namespace Kite {
    struct RenderTransientFrame::Storage {
        uint64_t Epoch = 0;
        RHI::RHITransientResources OwnedResources;
        RHI::RHICommandBuffer OwnedCommands;
        std::shared_ptr<CachedEntry> CachedPlanEntry;
        std::shared_ptr<CachedSlot> CachedAllocationSlot;
        std::vector<RHI::RHITransientView> Views;
        std::vector<uint32_t> Slots;
        Graph::Plan Plan;
        Diagnostics Info;
        std::string FirstError;
        size_t NextPass = 0;
        bool Begun = false, Failed = false, Poisoned = false, CallbackActive = false;

        ~Storage() {
            if (CachedAllocationSlot) CachedAllocationSlot->PendingActive = false;
        }
        RHI::RHITransientResources& ActiveResources() {
            return CachedAllocationSlot ? CachedAllocationSlot->Resources : OwnedResources;
        }
        RHI::RHICommandBuffer& ActiveCommands() {
            return CachedAllocationSlot ? CachedAllocationSlot->Commands : OwnedCommands;
        }
    };
    RenderTransientFrame::RenderTransientFrame() = default;
    RenderTransientFrame::~RenderTransientFrame() = default;
    bool RenderTransientFrame::Fail(std::string error) {
        if (m_Pending && (m_Pending->Failed || m_Pending->Poisoned)) {
            if (m_Pending->FirstError.empty()) m_Pending->FirstError = error;
            m_Error = m_Pending->FirstError;
        } else m_Error = std::move(error);
        return false;
    }
    bool RenderTransientFrame::Prepare(const Graph::Plan& declarations, const std::vector<Import>& imports, AllocationMode mode) {
        return PrepareInternal(declarations, imports, mode, nullptr, nullptr, 0, 0);
    }
    bool RenderTransientFrame::PrepareCached(RenderTransientCache& cache,
                                             const RHI::RHIViewTargetDesc& targetDesc,
                                             uint64_t targetGeneration,
                                             const Graph::Plan& declarations,
                                             const std::vector<Import>& imports,
                                             AllocationMode mode,
                                             uint64_t graphSignature) {
        return PrepareInternal(declarations, imports, mode, &cache, &targetDesc, targetGeneration, graphSignature);
    }
    bool RenderTransientFrame::PrepareInternal(const Graph::Plan& declarations,
                                               const std::vector<Import>& imports,
                                               AllocationMode mode,
                                               RenderTransientCache* cache,
                                               const RHI::RHIViewTargetDesc* targetDesc,
                                               uint64_t targetGeneration,
                                               uint64_t graphSignature) {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || m_Pending || m_Generation == UINT64_MAX ||
            (mode != AllocationMode::Committed && mode != AllocationMode::PlacedUnaliased && mode != AllocationMode::AliasingIfValidated))
            return Fail("Cannot prepare transient frame in current owner/state");
        const bool pack = mode == AllocationMode::AliasingIfValidated && device.GetCapabilities().SupportsTransientResourceAliasing;
        const bool committed = mode == AllocationMode::Committed || (mode == AllocationMode::AliasingIfValidated && !pack);

        if (cache && (!targetDesc || !cache->m_Impl)) return Fail("Invalid transient cache or target description");

        auto candidate = std::make_unique<Storage>(); candidate->Epoch = device.GetEpoch();
        std::vector<RHI::RHITransientDesc> descriptions;
        std::vector<Graph::Resource> transientIds;
        std::vector<RHI::RHITransientPlacement> placements;
        bool fromPlanCache = false;
        bool fromAllocationCache = false;

        if (cache) {
            std::string cacheError;
            if (!cache->m_Impl->Acquire(*targetDesc, targetGeneration, declarations, mode, graphSignature, true,
                                         candidate->Plan, candidate->Slots, candidate->CachedPlanEntry,
                                         candidate->CachedAllocationSlot, fromPlanCache, fromAllocationCache,
                                         cacheError)) {
                return Fail(cacheError.empty() ? "Transient cache preparation failed" : cacheError);
            }
        } else {
            if (!CompileDeclarations(declarations.Resources, declarations.Passes, candidate->Plan, m_Error)) return false;
            candidate->Slots.resize(candidate->Plan.Resources.size(), UINT32_MAX);
            for (Graph::Resource id = 0; id < candidate->Plan.Resources.size(); ++id) {
                const auto& desc = candidate->Plan.Resources[id];
                if (desc.Type != Graph::Kind::Imported) {
                    candidate->Slots[id] = static_cast<uint32_t>(descriptions.size());
                    transientIds.push_back(id);
                    descriptions.push_back(desc.Description);
                }
            }
            if (pack) {
                auto actual = candidate->Plan.Resources;
                for (uint32_t i = 0; i < transientIds.size(); ++i) {
                    RHI::RHITransientRequirements req;
                    if (!RHI::RHITransientResources::QueryRequirements(descriptions[i], req))
                        return Fail("Transient placement requirements unavailable");
                    actual[transientIds[i]].Memory = {
                        req.SizeBytes, req.Alignment, req.Granularity,
                        req.MemoryType, req.MustBeDedicated,
                        req.HeapCategory, req.AllowMultisample
                    };
                }
                for (const auto& life : candidate->Plan.Lifetimes)
                    if (!AliasClassSupported(candidate->Plan, life)) actual[life.Id].AllowAlias = false;
                if (!CompileDeclarations(actual, candidate->Plan.Passes, candidate->Plan, m_Error, true)) return false;
                for (const auto& allocation : candidate->Plan.Allocations) {
                    placements.push_back({allocation.Block, allocation.OffsetBytes});
                }
            }
        }

        candidate->Views.resize(candidate->Plan.Resources.size());
        std::unordered_set<const void*> nativeImports;
        for (const auto& import : imports) {
            if (import.Id >= candidate->Views.size() || candidate->Plan.Resources[import.Id].Type != Graph::Kind::Imported ||
                candidate->Views[import.Id].IsLive() || !RHI::ValidateTransientView(import.View) ||
                !RHI::SameTransientDescription(import.View.Description, candidate->Plan.Resources[import.Id].Description))
                return Fail("Invalid/stale transient graph import");
            const void* native = import.View.Texture ? static_cast<const void*>(import.View.Texture) : import.View.Buffer;
            if (!native || !nativeImports.insert(native).second ||
                device.GetResources().AcquireNative(native).GetHandle() != import.View.Lease.GetHandle())
                return Fail("Imported native generation mismatch or duplicate alias");
            candidate->Views[import.Id] = import.View;
        }
        for (Graph::Resource id = 0; id < candidate->Plan.Resources.size(); ++id) {
            if (candidate->Plan.Resources[id].Type == Graph::Kind::Imported && !candidate->Views[id].IsLive())
                return Fail("Missing transient graph import");
        }

        if (cache) {
            candidate->Info.NativeRequestedBytes = candidate->CachedAllocationSlot->NativeRequestedBytes;
            for (uint32_t index = 0; index < candidate->CachedPlanEntry->TransientIds.size(); ++index) {
                const auto id = candidate->CachedPlanEntry->TransientIds[index];
                const auto* view = candidate->CachedAllocationSlot->Resources.Get(index);
                if (!view) return Fail("Cached transient view invalid after preparation");
                candidate->Views[id] = *view;
            }
        } else {
            const bool allocated = committed
                ? candidate->OwnedResources.InitCommitted(descriptions)
                : (placements.empty()
                    ? candidate->OwnedResources.InitPlaced(descriptions, std::vector<uint32_t>{})
                    : candidate->OwnedResources.InitPlaced(descriptions, placements));
            if (!allocated) return Fail("Transient native allocation failed");
            auto actual = candidate->Plan.Resources;
            for (uint32_t index = 0; index < transientIds.size(); ++index) {
                const auto id = transientIds[index];
                const auto* view = candidate->OwnedResources.Get(index);
                const auto* req = candidate->OwnedResources.GetRequirements(index);
                if (!view || !req) return Fail("Transient generation invalid after allocation");
                candidate->Views[id] = *view;
                actual[id].Memory = {
                    req->SizeBytes, req->Alignment, req->Granularity,
                    req->MemoryType, req->MustBeDedicated,
                    req->HeapCategory, req->AllowMultisample
                };
                if (candidate->Info.NativeRequestedBytes > UINT64_MAX - req->SizeBytes)
                    return Fail("Native request statistics overflow");
                candidate->Info.NativeRequestedBytes += req->SizeBytes;
            }
            if (!CompileDeclarations(actual, candidate->Plan.Passes, candidate->Plan, m_Error, pack) || !candidate->OwnedCommands.Init())
                return Fail("Transient native plan/command creation failed");
            if (pack) for (uint32_t i = 0; i < placements.size(); ++i)
                if (candidate->Plan.Allocations[i].Block != placements[i].HeapIndex ||
                    candidate->Plan.Allocations[i].OffsetBytes != placements[i].OffsetBytes)
                    return Fail("Native alias requirements changed during preparation");
            candidate->Plan.Diagnostic = committed ? "CommittedTransient: native candidates; aliasing disabled" :
                candidate->Plan.AliasEvents.empty() ? "PlacedUnaliased: distinct native blocks" : "AliasedTransient: validated copy/clear/HDR/storage/depth class; owner alias barriers";
            if (mode == AllocationMode::AliasingIfValidated && !pack)
                candidate->Plan.Diagnostic += "; unverified/unsupported aliasing: committed fallback";
        }

        auto& info = candidate->Info;
        info.Valid = true; info.RequestedMode = mode; info.UsesPlacedMemory = !committed; info.UsesAliasing = !candidate->Plan.AliasEvents.empty();
        info.FromPlanCache = fromPlanCache; info.FromAllocationCache = fromAllocationCache;
        info.DeviceEpoch = device.GetEpoch(); info.Generation = m_Generation + 1;
        info.EstimatedPlanBytes = candidate->Plan.PlannedAllocationBytes; info.AllocatedBackingBytes = candidate->ActiveResources().GetAllocatedBytes();
        info.ResourceCount = static_cast<uint32_t>(candidate->Plan.Resources.size());
        info.TransientCount = static_cast<uint32_t>(candidate->CachedPlanEntry ? candidate->CachedPlanEntry->TransientIds.size() : transientIds.size());
        info.BlockCount = candidate->Plan.BlockCount;
        info.AliasEventCount = static_cast<uint32_t>(candidate->Plan.AliasEvents.size()); info.Diagnostic = candidate->Plan.Diagnostic;
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::RHITransientUnaliased, candidate->Plan.UnaliasedAllocationBytes);
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::RHITransientAliased, info.AllocatedBackingBytes);
        m_Pending = std::move(candidate); m_Error.clear();
        return true;
    }
    bool RenderTransientFrame::Record(Graph::PassId passId, const Recorder& recorder) {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || !m_Pending || m_Pending->Epoch != device.GetEpoch()) return Fail("No live pending transient generation");
        auto& frame = *m_Pending;
        if (frame.Failed || frame.Poisoned || frame.CallbackActive || !recorder || frame.NextPass >= frame.Plan.PassOrder.size() ||
            frame.Plan.PassOrder[frame.NextPass] != passId) {
            frame.Failed = true; return Fail("Transient pass differs from compiled order");
        }
        auto& commands = frame.ActiveCommands();
        if (!frame.Begun) {
            if (!commands.Begin()) { frame.Failed = true; return Fail("Transient recording Begin failed"); }
            frame.Begun = true;
            if (frame.CachedAllocationSlot) frame.CachedAllocationSlot->CommandsNeedsReset = true;
        }
        for (const auto& event : frame.Plan.AliasEvents) if (event.AfterPass == frame.NextPass) {
            const auto& uses = frame.Plan.Passes[passId].Uses;
            const auto initial = std::find_if(uses.begin(), uses.end(), [&](const auto& use) { return use.Id == event.Next; });
            const auto lifeIt = std::find_if(frame.Plan.Lifetimes.begin(), frame.Plan.Lifetimes.end(),
                [&](const auto& life) { return life.Id == event.Previous; });
            if (initial == uses.end() || lifeIt == frame.Plan.Lifetimes.end()) {
                frame.Failed = true; return Fail("Transient alias metadata missing");
            }
            const auto& prevUses = frame.Plan.Passes[frame.Plan.PassOrder[lifeIt->LastPass]].Uses;
            const auto finalUse = std::find_if(prevUses.begin(), prevUses.end(),
                [&](const auto& use) { return use.Id == event.Previous; });
            if (finalUse == prevUses.end()) {
                frame.Failed = true; return Fail("Transient alias previous lifetime missing");
            }
            const auto prevAccess = AccessForUse(*finalUse);
            const auto nextAccess = AccessForUse(*initial);
            const bool sameKind = bool(frame.Views[event.Previous].Texture) == bool(frame.Views[event.Next].Texture);
            const bool recorded = (sameKind && prevAccess == RHI::RHIAccess::CopySource &&
                (nextAccess == RHI::RHIAccess::CopyDest || (frame.Views[event.Next].Texture && nextAccess == RHI::RHIAccess::ColorAttachment)))
                ? frame.ActiveResources().RecordAlias(commands, frame.Slots[event.Previous], frame.Slots[event.Next], nextAccess)
                : frame.ActiveResources().RecordAlias(commands, frame.Slots[event.Previous], frame.Slots[event.Next], prevAccess, nextAccess);
            if (!recorded) {
                frame.Failed = true; return Fail("Transient alias barrier failed");
            }
        }
        for (const auto& use : frame.Plan.Passes[passId].Uses) {
            if (!Transition(commands, frame.Views[use.Id], use)) {
                frame.Failed = true; return Fail("Transient use/transition failed");
            }
        }
        frame.CallbackActive = true;
        try {
            const bool recorded = recorder(commands);
            frame.CallbackActive = false;
            if (!recorded || frame.Failed || !commands.IsRecording()) {
                frame.Failed = true; return Fail("Transient pass recording failed");
            }
        } catch (...) { frame.CallbackActive = false; frame.Failed = true; return Fail("Transient pass callback threw"); }
        ++frame.NextPass;
        return true;
    }
    bool RenderTransientFrame::Submit() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanSubmit() || !m_Pending || m_Pending->Epoch != device.GetEpoch()) return Fail("No live pending transient submission");
        auto& frame = *m_Pending;
        auto& commands = frame.ActiveCommands();
        if (frame.CallbackActive) { frame.Failed = true; return Fail("Cannot submit inside a recording callback"); }
        if (frame.Failed || frame.Poisoned || frame.NextPass != frame.Plan.PassOrder.size()) return Fail("Incomplete transient frame");
        if (!frame.Begun && !commands.Begin()) { frame.Failed = true; return Fail("Empty transient Begin failed"); }
        if (frame.CachedAllocationSlot) frame.CachedAllocationSlot->CommandsNeedsReset = true;
        if (!commands.End()) { frame.Failed = true; return Fail("Transient recording End failed"); }
        if (!commands.Submit()) {
            frame.Poisoned = true;
            if (frame.CachedPlanEntry && frame.CachedAllocationSlot) {
                auto& slots = frame.CachedPlanEntry->Slots;
                slots.erase(std::remove(slots.begin(), slots.end(), frame.CachedAllocationSlot), slots.end());
                frame.CachedAllocationSlot->PendingActive = false;
            }
            return Fail("Transient submit failed; generation quarantined");
        }
        m_Completion = device.GetLastSubmittedToken();
        if (frame.CachedAllocationSlot) {
            frame.CachedAllocationSlot->LastUsedToken = m_Completion;
            frame.CachedAllocationSlot->PendingActive = false;
        }
        m_Published = std::move(m_Pending); ++m_Generation; m_Error.clear();
        return true;
    }
    bool RenderTransientFrame::Abandon() {
        if (!RHI::RHIDevice::Get().IsOwnerThread() || (m_Pending && m_Pending->Poisoned)) return false;
        if (m_Pending && m_Pending->CallbackActive) { m_Pending->Failed = true; return false; }
        if (m_Pending && m_Pending->CachedAllocationSlot) {
            m_Pending->CachedAllocationSlot->PendingActive = false;
        }
        m_Pending.reset(); m_Error.clear(); return true;
    }
    const RHI::RHITransientView* RenderTransientFrame::Get(Graph::Resource resource) const {
        auto& device = RHI::RHIDevice::Get();
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        if (!device.IsOwnerThread() || !frame || frame->Epoch != device.GetEpoch() || resource >= frame->Views.size()) return nullptr;
        if (frame->Plan.Mode == Graph::AllocationKind::IntervalPacked && frame->Plan.Resources[resource].Type != Graph::Kind::Imported) {
            if (!m_Pending || frame->NextPass >= frame->Plan.PassOrder.size()) return nullptr;
            const auto& uses = frame->Plan.Passes[frame->Plan.PassOrder[frame->NextPass]].Uses;
            if (std::none_of(uses.begin(), uses.end(), [&](const auto& use) { return use.Id == resource; })) return nullptr;
        }
        return frame->Views[resource].IsLive() ? &frame->Views[resource] : nullptr;
    }
    const Graph::Plan* RenderTransientFrame::GetPlan() const {
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        return RHI::RHIDevice::Get().IsOwnerThread() && frame && frame->Epoch == RHI::RHIDevice::Get().GetEpoch() ? &frame->Plan : nullptr;
    }
    bool RenderTransientFrame::IsPoisoned() const { return m_Pending && m_Pending->Poisoned; }
    RenderTransientFrame::Diagnostics RenderTransientFrame::GetDiagnostics() const {
        auto& device = RHI::RHIDevice::Get();
        const auto* frame = m_Pending ? m_Pending.get() : m_Published.get();
        if (!device.IsOwnerThread() || !frame || frame->Epoch != device.GetEpoch()) return {};
        auto info = frame->Info;
        info.LastPublishedGeneration = m_Generation; info.FirstError = frame->FirstError;
        if (!m_Pending) { info.Lifecycle = State::Submitted; info.Completion = m_Completion; }
        else {
            info.RetainedPublishedBackingBytes = m_Published ? m_Published->Info.AllocatedBackingBytes : 0;
            info.Lifecycle = frame->Poisoned ? State::Poisoned : frame->Failed ? State::Failed :
                frame->NextPass == frame->Plan.PassOrder.size() && frame->Begun ? State::Ready :
                frame->Begun ? State::Recording : State::Prepared;
        }
        return info;
    }
}
