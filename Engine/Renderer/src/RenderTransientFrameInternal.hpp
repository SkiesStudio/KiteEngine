#pragma once
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace Kite {
    using Graph = RenderTransientGraph;
    using Graph = RenderTransientGraph;
        constexpr size_t MaxCachedPlanEntries = 16;
        constexpr size_t MaxCachedSlotsPerEntry = 3;

    inline void MixBytes(uint64_t& hash, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                hash ^= bytes[i];
                hash *= 1099511628211ull;
            }
        }

        template<typename T>
    inline void MixPod(uint64_t& hash, const T& value) {
            MixBytes(hash, &value, sizeof(T));
        }

    inline void MixString(uint64_t& hash, const std::string& str) {
            const uint64_t len = str.size();
            MixPod(hash, len);
            if (!str.empty()) MixBytes(hash, str.data(), str.size());
        }

    inline uint64_t ComputeDeclarationsSignature(const Graph::Plan& declarations, uint64_t callerSignature) {
            uint64_t h = 14695981039346656037ull ^ callerSignature;
            MixPod(h, declarations.Resources.size());
            for (const auto& res : declarations.Resources) {
                MixString(h, res.Name);
                MixPod(h, res.Type);
                MixPod(h, res.ContentsDefined);
                MixPod(h, res.AllowAlias);
                if (const auto* tex = std::get_if<RHI::RHITextureDesc>(&res.Description)) {
                    const uint8_t kind = 1;
                    MixPod(h, kind);
                    MixPod(h, tex->Width); MixPod(h, tex->Height); MixPod(h, tex->Depth);
                    MixPod(h, tex->MipLevels); MixPod(h, tex->ArrayLayers); MixPod(h, tex->SampleCount);
                    MixPod(h, tex->IsCubeMap); MixPod(h, tex->Format); MixPod(h, tex->Usage);
                    MixPod(h, tex->IsVolume);
                } else if (const auto* buf = std::get_if<RHI::RHIBufferDesc>(&res.Description)) {
                    const uint8_t kind = 2;
                    MixPod(h, kind);
                    MixPod(h, buf->Size); MixPod(h, buf->StructureStride); MixPod(h, buf->Usage);
                    MixPod(h, buf->MemoryLocation); MixPod(h, buf->ByteAddress);
                }
            }
            MixPod(h, declarations.Passes.size());
            for (const auto& pass : declarations.Passes) {
                MixString(h, pass.Name);
                MixPod(h, pass.ExecutionQueue);
                MixPod(h, pass.Uses.size());
                for (const auto& use : pass.Uses) {
                    MixPod(h, use.Id); MixPod(h, use.State); MixPod(h, use.Mode);
                    MixPod(h, use.LoadOp); MixPod(h, use.StoreOp);
                }
                MixPod(h, pass.Dependencies.size());
                for (const auto dep : pass.Dependencies) MixPod(h, dep);
            }
            return h ? h : 1ull;
        }

    inline bool CompileDeclarations(const std::vector<Graph::ResourceDesc>& resources, const std::vector<Graph::Pass>& passes,
                                 Graph::Plan& plan, std::string& error, bool allowAliasing = false) {
            Graph graph;
            for (const auto& resource : resources) graph.AddResource(resource);
            for (const auto& pass : passes) graph.AddPass(pass);
            const uint32_t heapTier = RHI::RHIDevice::Get().IsNativeReady()
                ? RHI::RHIDevice::Get().GetCapabilities().MemoryHeapTier
                : 0u;
            return graph.Compile(plan, {allowAliasing, heapTier}, &error);
        }

    inline RHI::RHIAccess AccessForUse(const Graph::Use& use) {
            using Usage = Graph::Usage;
            switch (use.State) {
                case Usage::ShaderResource: return RHI::RHIAccess::ShaderResourceRead;
                case Usage::Storage: return RHI::RHIAccess::ShaderResourceStorage;
                case Usage::ColorAttachment: return RHI::RHIAccess::ColorAttachment;
                case Usage::DepthAttachment:
                    return use.Mode == Graph::Access::Read
                        ? RHI::RHIAccess::DepthStencilAttachmentRead
                        : RHI::RHIAccess::DepthStencilAttachment;
                case Usage::CopySource: return RHI::RHIAccess::CopySource;
                case Usage::CopyDest: return RHI::RHIAccess::CopyDest;
                case Usage::ResolveSource: return RHI::RHIAccess::ResolveSource;
                case Usage::ResolveDest: return RHI::RHIAccess::ResolveDest;
                case Usage::VertexBuffer: return RHI::RHIAccess::VertexBuffer;
                case Usage::IndexBuffer: return RHI::RHIAccess::IndexBuffer;
                case Usage::ConstantBuffer: return RHI::RHIAccess::ConstantBuffer;
                case Usage::IndirectBuffer: return RHI::RHIAccess::ArgumentBuffer;
                default: return RHI::RHIAccess::None;
            }
        }

    inline RHI::RHIAccess AccessForLayout(RHI::RHIResourceLayout layout) {
            using Layout = RHI::RHIResourceLayout;
            using Access = RHI::RHIAccess;
            switch (layout) {
                case Layout::ShaderResource: return Access::ShaderResourceRead;
                case Layout::ShaderResourceStorage: return Access::ShaderResourceStorage;
                case Layout::ColorAttachment: return Access::ColorAttachment;
                case Layout::DepthStencilWrite: return Access::DepthStencilAttachment;
                case Layout::DepthStencilRead: return Access::DepthStencilAttachmentRead;
                case Layout::CopySource: return Access::CopySource;
                case Layout::CopyDest: return Access::CopyDest;
                case Layout::ResolveSource: return Access::ResolveSource;
                case Layout::ResolveDest: return Access::ResolveDest;
                default: return Access::None;
            }
        }

    inline bool AliasClassSupported(const Graph::Plan& plan, const Graph::Lifetime& life) {
            const auto& desc = plan.Resources[life.Id];
            if (!desc.AllowAlias || life.Key.MustBeDedicated) return false;
            const auto& first = plan.Passes[plan.PassOrder[life.FirstPass]].Uses;
            const auto& last = plan.Passes[plan.PassOrder[life.LastPass]].Uses;
            const auto initial = std::find_if(first.begin(), first.end(), [&](const auto& use) { return use.Id == life.Id; });
            const auto final = std::find_if(last.begin(), last.end(), [&](const auto& use) { return use.Id == life.Id; });
            if (initial == first.end() || final == last.end() || initial->Mode != Graph::Access::Write) return false;
            if (const auto* texture = std::get_if<RHI::RHITextureDesc>(&desc.Description)) {
                if (texture->MipLevels != 1 || texture->Depth != 1 || texture->ArrayLayers != 1 ||
                    texture->SampleCount != 1 || texture->IsCubeMap ||
                    (texture->Usage & RHI::RHITextureUsage::HostTransfer)) {
                    return false;
                }
                const bool colorOrStorageFormat =
                    texture->Format == RHI::RHITextureFormat::R8_UNORM ||
                    texture->Format == RHI::RHITextureFormat::R16_UNORM ||
                    texture->Format == RHI::RHITextureFormat::RGBA8_UNORM ||
                    texture->Format == RHI::RHITextureFormat::RGBA8_SRGB ||
                    texture->Format == RHI::RHITextureFormat::BGRA8_UNORM ||
                    texture->Format == RHI::RHITextureFormat::RG16_FLOAT ||
                    texture->Format == RHI::RHITextureFormat::R32_FLOAT ||
                    texture->Format == RHI::RHITextureFormat::R32_UINT ||
                    texture->Format == RHI::RHITextureFormat::RGBA16_FLOAT ||
                    texture->Format == RHI::RHITextureFormat::RG32_UINT ||
                    texture->Format == RHI::RHITextureFormat::R64_UINT ||
                    texture->Format == RHI::RHITextureFormat::RGBA32_FLOAT;
                const bool depthFormat = texture->Format == RHI::RHITextureFormat::D32_FLOAT ||
                    texture->Format == RHI::RHITextureFormat::D24_UNORM_S8_UINT;
                if (colorOrStorageFormat) {
                    if (initial->State == Graph::Usage::CopyDest) return true;
                    if (initial->State == Graph::Usage::ColorAttachment) {
                        return (texture->Usage & RHI::RHITextureUsage::ColorAttachment) &&
                            (initial->LoadOp == Graph::Load::Clear || initial->LoadOp == Graph::Load::Discard);
                    }
                    if (initial->State == Graph::Usage::Storage) {
                        return (texture->Usage & RHI::RHITextureUsage::Storage);
                    }
                    return false;
                }
                if (depthFormat && (texture->Usage & RHI::RHITextureUsage::DepthStencil)) {
                    return initial->State == Graph::Usage::DepthAttachment &&
                        (initial->LoadOp == Graph::Load::Clear || initial->LoadOp == Graph::Load::Discard);
                }
                return false;
            }
            return initial->State == Graph::Usage::CopyDest || initial->State == Graph::Usage::Storage;
        }

    inline bool Transition(RHI::RHICommandBuffer& commands, const RHI::RHITransientView& view, const Graph::Use& use) {
            using Usage = Graph::Usage;
            using Layout = RHI::RHIResourceLayout;
            using Access = RHI::RHIAccess;
            if (!commands.KeepAlive(view.Lease)) return false;
            if (view.Texture) {
                Layout layout;
                switch (use.State) {
                    case Usage::ShaderResource: layout = Layout::ShaderResource; break;
                    case Usage::Storage: layout = Layout::ShaderResourceStorage; break;
                    case Usage::ColorAttachment: layout = Layout::ColorAttachment; break;
                    case Usage::DepthAttachment: layout = use.Mode == Graph::Access::Read ? Layout::DepthStencilRead : Layout::DepthStencilWrite; break;
                    case Usage::CopySource: layout = Layout::CopySource; break;
                    case Usage::CopyDest: layout = Layout::CopyDest; break;
                    case Usage::ResolveSource: layout = Layout::ResolveSource; break;
                    case Usage::ResolveDest: layout = Layout::ResolveDest; break;
                    default: return false;
                }
                commands.TransitionTexture(view.Texture, Layout::Undefined, layout);
            } else if (view.Buffer) {
                Access access;
                switch (use.State) {
                    case Usage::ShaderResource: access = Access::ShaderResourceRead; break;
                    case Usage::Storage: access = Access::ShaderResourceStorage; break;
                    case Usage::CopySource: access = Access::CopySource; break;
                    case Usage::CopyDest: access = Access::CopyDest; break;
                    case Usage::VertexBuffer: access = Access::VertexBuffer; break;
                    case Usage::IndexBuffer: access = Access::IndexBuffer; break;
                    case Usage::ConstantBuffer: access = Access::ConstantBuffer; break;
                    case Usage::IndirectBuffer: access = Access::ArgumentBuffer; break;
                    default: return false;
                }
                commands.TransitionBuffer(view.Buffer, Access::None, access);
            } else return false;
            return commands.IsRecording();
        }

    inline bool ResolveAliasPreviousAccess(const Graph::Plan& plan,
                                        const Graph::AliasEvent& event,
                                        RHI::RHIAccess& outPrevAccess,
                                        std::string& outError) {
            const auto lifeIt = std::find_if(plan.Lifetimes.begin(), plan.Lifetimes.end(),
                [&](const auto& life) { return life.Id == event.Previous; });
            if (lifeIt == plan.Lifetimes.end()) {
                outError = "Transient alias previous lifetime metadata missing";
                return false;
            }
            const auto& prevUses = plan.Passes[plan.PassOrder[lifeIt->LastPass]].Uses;
            const auto finalUse = std::find_if(prevUses.begin(), prevUses.end(),
                [&](const auto& use) { return use.Id == event.Previous; });
            if (finalUse == prevUses.end()) {
                outError = "Transient alias previous final use missing";
                return false;
            }
            outPrevAccess = AccessForUse(*finalUse);
            return true;
        }

    inline RHI::RHIAccess InferAliasNextAccess(const Graph::Plan& plan,
                                            const Graph::AliasEvent& event) {
            const auto& nextUses = plan.Passes[plan.PassOrder[event.AfterPass]].Uses;
            const auto initial = std::find_if(nextUses.begin(), nextUses.end(),
                [&](const auto& use) { return use.Id == event.Next; });
            return (initial != nextUses.end()) ? AccessForUse(*initial) : RHI::RHIAccess::None;
        }

        struct CachedSlot {
            RHI::RHITransientResources Resources;
            RHI::RHICommandBuffer Commands;
            RHI::RHICompletionToken LastUsedToken{};
            uint64_t NativeRequestedBytes = 0;
            bool PendingActive = false;
            bool CommandsInitialized = false;
            bool CommandsNeedsReset = false;
        };

        struct CacheKey {
            RHI::RHIViewTargetDesc TargetDesc{};
            uint64_t TargetGeneration = 0;
            RenderTransientFrame::AllocationMode Mode = RenderTransientFrame::AllocationMode::AliasingIfValidated;
            uint64_t CombinedSignature = 0;
            bool operator==(const CacheKey&) const = default;
        };

        struct CachedEntry {
            CacheKey Key;
            Graph::Plan Plan;
            std::vector<RHI::RHITransientDesc> Descriptions;
            std::vector<Graph::Resource> TransientIds;
            std::vector<uint32_t> ResourceSlots;
            std::vector<RHI::RHITransientPlacement> Placements;
            bool Committed = false;
            bool Packed = false;
            std::vector<std::shared_ptr<CachedSlot>> Slots;
            uint64_t LastUsedOrder = 0;
        };


    struct RenderTransientCache::Impl {
        uint64_t Epoch = 0;
        bool AliasingSupported = false;
        uint64_t UseSeq = 0;
        CacheStats Stats{};
        std::vector<std::shared_ptr<CachedEntry>> Entries;
        std::unordered_set<uint64_t> RetiredGenerations;

        void PruneRetired(RHI::RHIDevice& device) {
            if (RetiredGenerations.empty()) return;
            device.PollCompletedSubmissions();
            for (auto it = Entries.begin(); it != Entries.end();) {
                if (RetiredGenerations.count((*it)->Key.TargetGeneration)) {
                    const bool busy = std::any_of((*it)->Slots.begin(), (*it)->Slots.end(), [&](const auto& s) {
                        return s->PendingActive || (s->LastUsedToken && !device.IsCompleted(s->LastUsedToken));
                    });
                    if (!busy) {
                        it = Entries.erase(it);
                        continue;
                    }
                }
                ++it;
            }
            for (auto git = RetiredGenerations.begin(); git != RetiredGenerations.end();) {
                const uint64_t gen = *git;
                const bool present = std::any_of(Entries.begin(), Entries.end(), [gen](const auto& e) {
                    return e->Key.TargetGeneration == gen;
                });
                git = present ? std::next(git) : RetiredGenerations.erase(git);
            }
        }

        bool Acquire(const RHI::RHIViewTargetDesc& targetDesc,
                     uint64_t targetGeneration,
                     const Graph::Plan& declarations,
                     RenderTransientFrame::AllocationMode mode,
                     uint64_t graphSignature,
                     bool needOwnedCommands,
                     Graph::Plan& outPlan,
                     std::vector<uint32_t>& outSlots,
                     std::shared_ptr<CachedEntry>& outEntry,
                     std::shared_ptr<CachedSlot>& outSlot,
                     bool& outFromPlanCache,
                     bool& outFromAllocationCache,
                     std::string& outError) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanSubmit()) {
                outError = "Cannot acquire transient allocation in current owner/state";
                return false;
            }
            const bool pack = mode == RenderTransientFrame::AllocationMode::AliasingIfValidated &&
                device.GetCapabilities().SupportsTransientResourceAliasing;
            const bool committed = mode == RenderTransientFrame::AllocationMode::Committed ||
                (mode == RenderTransientFrame::AllocationMode::AliasingIfValidated && !pack);

            if (Epoch != device.GetEpoch() || AliasingSupported != device.GetCapabilities().SupportsTransientResourceAliasing) {
                Entries.clear();
                RetiredGenerations.clear();
                Epoch = device.GetEpoch();
                AliasingSupported = device.GetCapabilities().SupportsTransientResourceAliasing;
            }
            if (targetGeneration != 0) RetiredGenerations.erase(targetGeneration);
            PruneRetired(device);

            const CacheKey key{targetDesc, targetGeneration, mode, ComputeDeclarationsSignature(declarations, graphSignature)};
            std::shared_ptr<CachedEntry> cachedEntry;
            bool fromPlanCache = false;
            bool fromAllocationCache = false;
            for (const auto& existing : Entries) {
                if (existing->Key == key) {
                    cachedEntry = existing;
                    fromPlanCache = true;
                    break;
                }
            }

            std::vector<RHI::RHITransientDesc> descriptions;
            std::vector<Graph::Resource> transientIds;
            std::vector<RHI::RHITransientPlacement> placements;

            if (cachedEntry) {
                outPlan = cachedEntry->Plan;
                outSlots = cachedEntry->ResourceSlots;
                descriptions = cachedEntry->Descriptions;
                transientIds = cachedEntry->TransientIds;
                placements = cachedEntry->Placements;
            } else {
                if (!CompileDeclarations(declarations.Resources, declarations.Passes, outPlan, outError)) return false;
                outSlots.assign(outPlan.Resources.size(), UINT32_MAX);
                for (Graph::Resource id = 0; id < outPlan.Resources.size(); ++id) {
                    const auto& desc = outPlan.Resources[id];
                    if (desc.Type != Graph::Kind::Imported) {
                        outSlots[id] = static_cast<uint32_t>(descriptions.size());
                        transientIds.push_back(id);
                        descriptions.push_back(desc.Description);
                    }
                }
                if (pack) {
                    auto actual = outPlan.Resources;
                    for (uint32_t i = 0; i < transientIds.size(); ++i) {
                        RHI::RHITransientRequirements req;
                        if (!RHI::RHITransientResources::QueryRequirements(descriptions[i], req)) {
                            outError = "Transient placement requirements unavailable";
                            return false;
                        }
                        actual[transientIds[i]].Memory = {
                            req.SizeBytes, req.Alignment, req.Granularity,
                            req.MemoryType, req.MustBeDedicated,
                            req.HeapCategory, req.AllowMultisample
                        };
                    }
                    for (const auto& life : outPlan.Lifetimes)
                        if (!AliasClassSupported(outPlan, life)) actual[life.Id].AllowAlias = false;
                    if (!CompileDeclarations(actual, outPlan.Passes, outPlan, outError, true)) return false;
                    for (const auto& allocation : outPlan.Allocations) {
                        placements.push_back({allocation.Block, allocation.OffsetBytes});
                    }
                }
            }

            std::shared_ptr<CachedSlot> selectedSlot;
            bool newlyAllocatedSlot = false;
            if (cachedEntry) {
                device.PollCompletedSubmissions();
                for (const auto& slot : cachedEntry->Slots) {
                    if (!slot->PendingActive && (!slot->LastUsedToken || device.IsCompleted(slot->LastUsedToken))) {
                        selectedSlot = slot;
                        break;
                    }
                }
                if (!selectedSlot && cachedEntry->Slots.size() >= MaxCachedSlotsPerEntry) {
                    std::shared_ptr<CachedSlot> oldest;
                    for (const auto& slot : cachedEntry->Slots) {
                        if (!slot->PendingActive && (!oldest || slot->LastUsedToken.Value < oldest->LastUsedToken.Value))
                            oldest = slot;
                    }
                    if (!oldest) {
                        outError = "All cached transient slots are actively recording";
                        return false;
                    }
                    if (oldest->LastUsedToken && !device.WaitForCompletion(oldest->LastUsedToken)) {
                        outError = "Timed out waiting for cached transient slot completion";
                        return false;
                    }
                    selectedSlot = oldest;
                }
                if (selectedSlot) {
                    if (!selectedSlot->Resources.ResetTrackedStates()) {
                        outError = "Failed to reset cached transient tracked resource states";
                        return false;
                    }
                    if (needOwnedCommands) {
                        if (!selectedSlot->CommandsInitialized) {
                            if (!selectedSlot->Commands.Init()) {
                                outError = "Failed to initialize cached transient command buffer";
                                return false;
                            }
                            selectedSlot->CommandsInitialized = true;
                        } else if (selectedSlot->CommandsNeedsReset) {
                            if (!selectedSlot->Commands.Reset(false)) {
                                outError = "Failed to reset cached transient command buffer";
                                return false;
                            }
                            selectedSlot->CommandsNeedsReset = false;
                        }
                    }
                    fromAllocationCache = true;
                }
            }

            if (!selectedSlot) {
                selectedSlot = std::make_shared<CachedSlot>();
                const bool allocated = committed
                    ? selectedSlot->Resources.InitCommitted(descriptions)
                    : (placements.empty()
                        ? selectedSlot->Resources.InitPlaced(descriptions, std::vector<uint32_t>{})
                        : selectedSlot->Resources.InitPlaced(descriptions, placements));
                if (!allocated) {
                    outError = "Transient cached native allocation failed";
                    return false;
                }
                if (needOwnedCommands) {
                    if (!selectedSlot->Commands.Init()) {
                        outError = "Transient cached command creation failed";
                        return false;
                    }
                    selectedSlot->CommandsInitialized = true;
                }
                for (uint32_t index = 0; index < transientIds.size(); ++index) {
                    const auto* req = selectedSlot->Resources.GetRequirements(index);
                    if (!req || selectedSlot->NativeRequestedBytes > UINT64_MAX - req->SizeBytes) {
                        outError = "Transient cached native request statistics invalid";
                        return false;
                    }
                    selectedSlot->NativeRequestedBytes += req->SizeBytes;
                }
                newlyAllocatedSlot = true;
            }

            if (!cachedEntry) {
                auto actual = outPlan.Resources;
                for (uint32_t index = 0; index < transientIds.size(); ++index) {
                    const auto id = transientIds[index];
                    const auto* req = selectedSlot->Resources.GetRequirements(index);
                    if (!req) {
                        outError = "Transient generation invalid after allocation";
                        return false;
                    }
                    actual[id].Memory = {
                        req->SizeBytes, req->Alignment, req->Granularity,
                        req->MemoryType, req->MustBeDedicated,
                        req->HeapCategory, req->AllowMultisample
                    };
                }
                if (!CompileDeclarations(actual, outPlan.Passes, outPlan, outError, pack)) return false;
                if (pack) {
                    for (uint32_t i = 0; i < placements.size(); ++i) {
                        if (outPlan.Allocations[i].Block != placements[i].HeapIndex ||
                            outPlan.Allocations[i].OffsetBytes != placements[i].OffsetBytes) {
                            outError = "Native alias requirements changed during preparation";
                            return false;
                        }
                    }
                }
                outPlan.Diagnostic = committed ? "CommittedTransient: native candidates; aliasing disabled" :
                    outPlan.AliasEvents.empty() ? "PlacedUnaliased: distinct native blocks" : "AliasedTransient: validated copy/clear/HDR/storage/depth class; owner alias barriers";
                if (mode == RenderTransientFrame::AllocationMode::AliasingIfValidated && !pack)
                    outPlan.Diagnostic += "; unverified/unsupported aliasing: committed fallback";

                cachedEntry = std::make_shared<CachedEntry>();
                cachedEntry->Key = key;
                cachedEntry->Plan = outPlan;
                cachedEntry->Descriptions = std::move(descriptions);
                cachedEntry->TransientIds = std::move(transientIds);
                cachedEntry->ResourceSlots = outSlots;
                cachedEntry->Placements = std::move(placements);
                cachedEntry->Committed = committed;
                cachedEntry->Packed = pack;

                if (Entries.size() >= MaxCachedPlanEntries) {
                    device.PollCompletedSubmissions();
                    auto evictIt = Entries.end();
                    uint64_t oldestOrder = UINT64_MAX;
                    for (auto it = Entries.begin(); it != Entries.end(); ++it) {
                        const bool busy = std::any_of((*it)->Slots.begin(), (*it)->Slots.end(), [&](const auto& s) {
                            return s->PendingActive || (s->LastUsedToken && !device.IsCompleted(s->LastUsedToken));
                        });
                        if (!busy && (*it)->LastUsedOrder < oldestOrder) {
                            oldestOrder = (*it)->LastUsedOrder;
                            evictIt = it;
                        }
                    }
                    if (evictIt != Entries.end()) Entries.erase(evictIt);
                }
                Entries.push_back(cachedEntry);
            }

            if (newlyAllocatedSlot) cachedEntry->Slots.push_back(selectedSlot);
            cachedEntry->LastUsedOrder = ++UseSeq;
            if (fromPlanCache) Stats.PlanCacheHits++;
            else Stats.PlanCompiles++;
            if (fromAllocationCache) Stats.AllocationCacheHits++;
            else Stats.AllocationCreates++;

            selectedSlot->PendingActive = true;
            outEntry = std::move(cachedEntry);
            outSlot = std::move(selectedSlot);
            outFromPlanCache = fromPlanCache;
            outFromAllocationCache = fromAllocationCache;
            return true;
        }
    };

} // namespace Kite
