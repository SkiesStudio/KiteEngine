#include <Kite/RenderTransientFrame.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace Kite {
    using Graph = RenderTransientGraph;
    namespace {
        constexpr size_t MaxCachedPlanEntries = 16;
        constexpr size_t MaxCachedSlotsPerEntry = 3;

        void MixBytes(uint64_t& hash, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                hash ^= bytes[i];
                hash *= 1099511628211ull;
            }
        }

        template<typename T>
        void MixPod(uint64_t& hash, const T& value) {
            MixBytes(hash, &value, sizeof(T));
        }

        void MixString(uint64_t& hash, const std::string& str) {
            const uint64_t len = str.size();
            MixPod(hash, len);
            if (!str.empty()) MixBytes(hash, str.data(), str.size());
        }

        uint64_t ComputeDeclarationsSignature(const Graph::Plan& declarations, uint64_t callerSignature) {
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

        bool CompileDeclarations(const std::vector<Graph::ResourceDesc>& resources, const std::vector<Graph::Pass>& passes,
                                 Graph::Plan& plan, std::string& error, bool allowAliasing = false) {
            Graph graph;
            for (const auto& resource : resources) graph.AddResource(resource);
            for (const auto& pass : passes) graph.AddPass(pass);
            const uint32_t heapTier = RHI::RHIDevice::Get().IsNativeReady()
                ? RHI::RHIDevice::Get().GetCapabilities().MemoryHeapTier
                : 0u;
            return graph.Compile(plan, {allowAliasing, heapTier}, &error);
        }

        RHI::RHIAccess AccessForUse(const Graph::Use& use) {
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

        RHI::RHIAccess AccessForLayout(RHI::RHIResourceLayout layout) {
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

        bool AliasClassSupported(const Graph::Plan& plan, const Graph::Lifetime& life) {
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

        bool Transition(RHI::RHICommandBuffer& commands, const RHI::RHITransientView& view, const Graph::Use& use) {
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

        bool ResolveAliasPreviousAccess(const Graph::Plan& plan,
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

        RHI::RHIAccess InferAliasNextAccess(const Graph::Plan& plan,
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
    }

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
