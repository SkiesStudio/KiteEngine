#include "RenderGraphInternal.hpp"

namespace Kite {
    bool RenderGraph::RealizeTransients(bool strictPhysicalResources) {
        if (!m_Transient) return true;
        auto& ts = *m_Transient;
        ts.ClearRealized();

        const bool hasAnyTransient = std::any_of(m_Textures.begin(), m_Textures.end(), [](const Texture& t) { return t.IsTransient; }) ||
                                     std::any_of(ts.Buffers.begin(), ts.Buffers.end(), [](const TransientState::BufferEntry& b) { return b.IsTransient; });
        if (!hasAnyTransient) return true;

        auto& scratch = EnsureScratch();
        scratch.LiveTex.assign(m_Textures.size(), 0);
        scratch.LiveBuf.assign(ts.Buffers.size(), 0);
        auto& liveTex = scratch.LiveTex;
        auto& liveBuf = scratch.LiveBuf;
        for (uint32_t passIdx : m_LivePassOrder) {
            const auto& pass = m_Passes[passIdx];
            for (const auto& use : pass.Uses) {
                if (use.Texture < liveTex.size() && m_Textures[use.Texture].IsTransient) {
                    liveTex[use.Texture] = 1;
                }
            }
            for (const auto& buse : pass.Buffers) {
                if (buse.TransientBuffer < liveBuf.size() && ts.Buffers[buse.TransientBuffer].IsTransient) {
                    liveBuf[buse.TransientBuffer] = 1;
                }
            }
        }

        uint32_t liveTransients = 0;
        uint32_t culledTransients = 0;
        RenderTransientGraph tgraph;
        ts.TextureToTGraph.assign(ts.Textures.size(), UINT32_MAX);
        ts.BufferToTGraph.assign(ts.Buffers.size(), UINT32_MAX);

        auto& device = RHI::RHIDevice::Get();
        const bool canSubmit = device.CanSubmit();

        uint32_t maxW = 1, maxH = 1;
        for (size_t i = 0; i < ts.Textures.size(); ++i) {
            const auto& rec = ts.Textures[i];
            if (!liveTex[rec.GraphResource]) {
                ++culledTransients;
                continue;
            }
            ++liveTransients;
            maxW = std::max(maxW, rec.Desc.Width);
            maxH = std::max(maxH, rec.Desc.Height);
            uint64_t sizeBytes = EstimateTextureBytes(rec.Desc);
            uint64_t align = 1;
            uint64_t gran = 1;
            uint32_t memType = 0;
            bool mustDedicated = false;
            auto heapCat = RHI::RHITransientHeapCategory::Default;
            bool allowMsaa = rec.Desc.SampleCount > 1;
            if (canSubmit) {
                RHI::RHITransientRequirements req{};
                if (RHI::RHITransientResources::QueryRequirements(rec.Desc, req)) {
                    sizeBytes = req.SizeBytes;
                    align = req.Alignment;
                    gran = req.Granularity;
                    memType = req.MemoryType;
                    mustDedicated = req.MustBeDedicated;
                    heapCat = req.HeapCategory;
                    allowMsaa = req.AllowMultisample;
                }
            }
            ts.TextureToTGraph[i] = tgraph.AddResource({
                m_Textures[rec.GraphResource].Name,
                RenderTransientGraph::Kind::TransientTexture,
                rec.Desc,
                {sizeBytes, align, gran, memType, mustDedicated, heapCat, allowMsaa},
                false,
                rec.AllowAlias
            });
        }
        for (size_t i = 0; i < ts.Buffers.size(); ++i) {
            const auto& rec = ts.Buffers[i];
            if (!rec.IsTransient) continue;
            if (!liveBuf[i]) {
                ++culledTransients;
                continue;
            }
            ++liveTransients;
            uint64_t sizeBytes = rec.Desc.Size;
            uint64_t align = 1;
            uint64_t gran = 1;
            uint32_t memType = 0;
            bool mustDedicated = false;
            auto heapCat = RHI::RHITransientHeapCategory::Default;
            if (canSubmit) {
                RHI::RHITransientRequirements req{};
                if (RHI::RHITransientResources::QueryRequirements(rec.Desc, req)) {
                    sizeBytes = req.SizeBytes;
                    align = req.Alignment;
                    gran = req.Granularity;
                    memType = req.MemoryType;
                    mustDedicated = req.MustBeDedicated;
                    heapCat = req.HeapCategory;
                }
            }
            ts.BufferToTGraph[i] = tgraph.AddResource({
                rec.Name,
                RenderTransientGraph::Kind::TransientBuffer,
                rec.Desc,
                {sizeBytes, align, gran, memType, mustDedicated, heapCat, false},
                false,
                rec.AllowAlias
            });
        }

        m_CompileStats.LiveTransientResources = liveTransients;
        m_CompileStats.CulledTransientResources = culledTransients;
        if (liveTransients == 0) return true;

        RenderTransientGraph::PassId prevTPass = UINT32_MAX;
        for (uint32_t passIdx : m_LivePassOrder) {
            const auto& pass = m_Passes[passIdx];
            std::vector<RenderTransientGraph::Use> uses;
            for (const auto& use : pass.Uses) {
                const auto& tex = m_Textures[use.Texture];
                if (!tex.IsTransient) continue;
                const auto tgId = ts.TextureToTGraph[tex.TransientSlot];
                if (tgId == UINT32_MAX) continue;
                RenderTransientGraph::Usage tUsage{};
                if (!MapTextureUsage(use.Layout, tUsage)) {
                    return Fail(pass.Name + ": unsupported transient texture layout for " + tex.Name);
                }
                auto existing = std::find_if(uses.begin(), uses.end(), [&](const auto& u) { return u.Id == tgId; });
                if (existing != uses.end()) {
                    const auto nextAcc = MapAccess(use.Mode);
                    if (existing->Mode != nextAcc) {
                        existing->Mode = RenderTransientGraph::Access::ReadWrite;
                    }
                    if (use.Mode != Access::Read) {
                        existing->State = tUsage;
                        existing->LoadOp = MapLoad(use.LoadOp);
                        existing->StoreOp = MapStore(use.StoreOp);
                    }
                } else {
                    uses.push_back({tgId, tUsage, MapAccess(use.Mode), MapLoad(use.LoadOp), MapStore(use.StoreOp)});
                }
            }
            for (const auto& buse : pass.Buffers) {
                if (buse.TransientBuffer >= ts.Buffers.size() || !ts.Buffers[buse.TransientBuffer].IsTransient) continue;
                const auto tgId = ts.BufferToTGraph[buse.TransientBuffer];
                if (tgId == UINT32_MAX) continue;
                RenderTransientGraph::Usage bUsage{};
                if (!MapBufferUsage(buse.Access, bUsage)) {
                    return Fail(pass.Name + ": unsupported transient buffer access for " + buse.Name);
                }
                uses.push_back({tgId, bUsage, MapAccess(buse.Mode), RenderTransientGraph::Load::None, RenderTransientGraph::Store::Preserve});
            }
            std::vector<RenderTransientGraph::PassId> deps;
            if (prevTPass != UINT32_MAX) deps.push_back(prevTPass);
            prevTPass = tgraph.AddPass({pass.Name, std::move(uses), std::move(deps)});
        }

        RenderTransientGraph::Plan tplan{};
        std::string tErr;
        const uint32_t heapTier = canSubmit ? device.GetCapabilities().MemoryHeapTier : 1u;
        if (!tgraph.Compile(tplan, RenderTransientGraph::Options{true, heapTier}, &tErr)) {
            return Fail("Unified RDG transient plan failed: " + tErr);
        }

        if (!canSubmit) {
            if (strictPhysicalResources) {
                return Fail("Unified RDG strict realization requires live RHI device");
            }
            ts.LastStats.Valid = false;
            ts.LastStats.UsesPlacedMemory = false;
            ts.LastStats.UsesAliasing = !tplan.AliasEvents.empty();
            ts.LastStats.NativeRequestedBytes = tplan.RequestedBytes;
            ts.LastStats.AllocatedBackingBytes = tplan.PlannedAllocationBytes;
            ts.LastStats.EstimatedPlanBytes = tplan.PlannedAllocationBytes;
            ts.LastStats.HeapCount = tplan.BlockCount;
            ts.LastStats.AliasEventCount = static_cast<uint32_t>(tplan.AliasEvents.size());
            ts.LastStats.Diagnostic = tplan.Diagnostic;
            return true;
        }

        RenderTransientCache* cache = ts.ExternalCache;
        if (!cache) {
            if (!ts.OwnedCache) ts.OwnedCache = std::make_unique<RenderTransientCache>();
            cache = ts.OwnedCache.get();
        }
        RHI::RHIViewTargetDesc targetDesc = ts.TargetDesc;
        if (!ts.HasBoundCache) {
            targetDesc.Width = maxW;
            targetDesc.Height = maxH;
            targetDesc.UseTransientIntermediates = true;
        }
        uint64_t sig = ts.CallerSignature ? ts.CallerSignature : 0x29b0c110ull;
        MixPodSig(sig, m_ViewKindValue);
        for (uint32_t passIdx : m_LivePassOrder) {
            MixStrSig(sig, m_Passes[passIdx].Name);
        }

        if (!ts.Scope.Prepare(*cache, targetDesc, ts.TargetGeneration, tplan, MapAllocMode(ts.Mode), sig)) {
            return Fail("Unified RDG transient allocation failed: " + ts.Scope.GetError());
        }
        ts.ScopeActive = true;

        for (size_t i = 0; i < ts.Textures.size(); ++i) {
            const auto tgId = ts.TextureToTGraph[i];
            if (tgId == UINT32_MAX) continue;
            RHI::RHITexture* tex = ts.Scope.GetTexture(tgId);
            if (!tex || !tex->IsValid()) {
                ts.ClearRealized();
                return Fail("Unified RDG failed to retrieve realized transient texture");
            }
            auto& entry = m_Textures[ts.Textures[i].GraphResource];
            entry.Native = tex->GetNative();
            entry.Lease = tex->AcquireLease();
        }
        for (size_t i = 0; i < ts.Buffers.size(); ++i) {
            if (!ts.Buffers[i].IsTransient) continue;
            const auto tgId = ts.BufferToTGraph[i];
            if (tgId == UINT32_MAX) continue;
            RHI::RHIBuffer* buf = ts.Scope.GetBuffer(tgId);
            if (!buf || !buf->IsValid()) {
                ts.ClearRealized();
                return Fail("Unified RDG failed to retrieve realized transient buffer");
            }
            ts.Buffers[i].RealizedBuffer = buf;
        }
        for (uint32_t passIdx : m_LivePassOrder) {
            for (auto& buse : m_Passes[passIdx].Buffers) {
                if (buse.TransientBuffer < ts.Buffers.size()) {
                    const auto& bufEntry = ts.Buffers[buse.TransientBuffer];
                    if (bufEntry.IsTransient && bufEntry.RealizedBuffer) {
                        buse.Lease = bufEntry.RealizedBuffer->AcquireLease();
                    }
                }
            }
        }

        const auto scopeDiag = ts.Scope.GetDiagnostics();
        ts.LastStats.Valid = scopeDiag.Valid;
        ts.LastStats.UsesPlacedMemory = scopeDiag.UsesPlacedMemory;
        ts.LastStats.UsesAliasing = scopeDiag.UsesAliasing;
        ts.LastStats.FromPlanCache = scopeDiag.FromPlanCache;
        ts.LastStats.FromAllocationCache = scopeDiag.FromAllocationCache;
        ts.LastStats.NativeRequestedBytes = scopeDiag.NativeRequestedBytes;
        ts.LastStats.AllocatedBackingBytes = scopeDiag.AllocatedBackingBytes;
        ts.LastStats.EstimatedPlanBytes = scopeDiag.EstimatedPlanBytes;
        ts.LastStats.HeapCount = scopeDiag.BlockCount;
        ts.LastStats.AliasEventCount = scopeDiag.AliasEventCount;
        ts.LastStats.Diagnostic = scopeDiag.Diagnostic;
        return true;
    }

    bool RenderGraph::Compile(bool strictPhysicalResources, bool validateBindings) {
        m_ValidateBindings = validateBindings;
        if (!m_Error.empty()) return false;
        m_Compiled = false;
        m_NextPass = 0;
        m_LivePassOrder.clear();
        m_CrossQueueSyncs.clear();
        m_CompileStats = {};

        auto& scratch = EnsureScratch();
        scratch.HasSubresourceUse.assign(m_Textures.size(), 0);
        scratch.InferredMips.assign(m_Textures.size(), 1);
        scratch.InferredLayers.assign(m_Textures.size(), 1);
        scratch.TexMeta.resize(m_Textures.size());
        {
            for (const auto& pass : m_Passes) {
                for (const auto& use : pass.Uses) {
                    if (use.Texture >= m_Textures.size()) continue;
                    if (!use.Subresource.IsWholeResource()) {
                        scratch.HasSubresourceUse[use.Texture] = 1;
                    }
                    const uint16_t mEnd = use.Subresource.MipNum == nri::REMAINING
                        ? static_cast<uint16_t>(use.Subresource.MipOffset + 1u)
                        : static_cast<uint16_t>(use.Subresource.MipOffset + use.Subresource.MipNum);
                    const uint16_t lEnd = use.Subresource.LayerNum == nri::REMAINING
                        ? static_cast<uint16_t>(use.Subresource.LayerOffset + 1u)
                        : static_cast<uint16_t>(use.Subresource.LayerOffset + use.Subresource.LayerNum);
                    scratch.InferredMips[use.Texture] = std::max(scratch.InferredMips[use.Texture], mEnd);
                    scratch.InferredLayers[use.Texture] = std::max(scratch.InferredLayers[use.Texture], lEnd);
                }
            }
            const bool canQueryNative = RHI::RHIDevice::Get().IsNativeReady();
            uint32_t totalSubs = 0;
            for (size_t t = 0; t < m_Textures.size(); ++t) {
                auto& meta = scratch.TexMeta[t];
                meta.Mips = 1;
                meta.Layers = 1;
                meta.BaseSub = totalSubs;
                if (scratch.HasSubresourceUse[t]) {
                    uint16_t mips = scratch.InferredMips[t];
                    uint16_t layers = scratch.InferredLayers[t];
                    if (m_Textures[t].IsTransient && m_Transient && m_Textures[t].TransientSlot < m_Transient->Textures.size()) {
                        const auto& td = m_Transient->Textures[m_Textures[t].TransientSlot].Desc;
                        mips = std::max<uint16_t>(mips, static_cast<uint16_t>(std::max(1u, td.MipLevels)));
                        layers = std::max<uint16_t>(layers, static_cast<uint16_t>(std::max(1u, td.ArrayLayers)));
                    } else if (canQueryNative && m_Textures[t].Native) {
                        const auto& nd = RHI::RHIDevice::Get().GetNRICore().GetTextureDesc(*m_Textures[t].Native);
                        mips = std::max<uint16_t>(mips, std::max<uint16_t>(1u, nd.mipNum));
                        layers = std::max<uint16_t>(layers, std::max<uint16_t>(1u, nd.layerNum));
                    }
                    meta.Mips = mips;
                    meta.Layers = layers;
                }
                totalSubs += static_cast<uint32_t>(meta.Mips) * meta.Layers;
            }
            scratch.SubDefined.resize(totalSubs);
            scratch.SubWriter.assign(totalSubs, -1);
            scratch.SubReaderHead.assign(totalSubs, UINT32_MAX);
            scratch.ReaderPool.clear();
            for (size_t t = 0; t < m_Textures.size(); ++t) {
                const auto& meta = scratch.TexMeta[t];
                const uint32_t subCount = static_cast<uint32_t>(meta.Mips) * meta.Layers;
                const uint8_t defVal = m_Textures[t].Defined ? 1u : 0u;
                std::fill_n(scratch.SubDefined.begin() + meta.BaseSub, subCount, defVal);
            }
        }

        scratch.ResetPassNameTable(m_Passes.size());
        scratch.TexUseStamp.assign(m_Textures.size(), 0);
        scratch.TexUseRangeHead.assign(m_Textures.size(), UINT32_MAX);
        scratch.UsedRangePool.clear();

        scratch.BufferStates.clear();
        const size_t transientBufCount = m_Transient ? m_Transient->Buffers.size() : 0;
        scratch.TransientBufToState.assign(transientBufCount, UINT32_MAX);
        size_t totalBufferUses = 0;
        for (const auto& pass : m_Passes) {
            totalBufferUses += pass.Buffers.size();
        }
        scratch.ResetHandleTable(totalBufferUses);

        for (uint32_t p = 0; p < m_Passes.size(); ++p) {
            auto& pass = m_Passes[p];
            pass.Dependencies.clear();
            pass.DataDependencies.clear();
            pass.Culled = false;
            if (pass.NameHash == 0 && !pass.Name.empty()) {
                pass.NameHash = HashPassName(pass.Name);
            }

            if (pass.Name.empty() || !scratch.InsertPassName(m_Passes, pass.NameHash, pass.Name, p)) {
                return Fail("Duplicate or empty pass name: " + pass.Name);
            }
            if (m_BackendPolicy) {
                for (BackendFeature feature : pass.RequiredFeatures) {
                    if (!m_BackendPolicy->Supports(feature)) {
                        const auto decision = m_BackendPolicy->GetDecision(feature);
                        return Fail(pass.Name + ": required feature '" + BackendFeatureName(feature) +
                                    "' unavailable (" + decision.Reason + ")");
                    }
                }
            }
            auto depend = [&](uint32_t previous) {
                if (std::find(pass.Dependencies.begin(), pass.Dependencies.end(), previous) == pass.Dependencies.end())
                    pass.Dependencies.push_back(previous);
            };
            auto dataDepend = [&](uint32_t previous) {
                if (std::find(pass.DataDependencies.begin(), pass.DataDependencies.end(), previous) == pass.DataDependencies.end())
                    pass.DataDependencies.push_back(previous);
            };

            for (const auto& required : pass.Required) {
                const uint64_t reqHash = HashPassName(required);
                const uint32_t foundIdx = scratch.FindPassName(m_Passes, reqHash, required);
                if (foundIdx == UINT32_MAX || foundIdx == p) {
                    return Fail(pass.Name + ": dependency must precede its consumer: " + required);
                }
                depend(foundIdx);
                dataDepend(foundIdx);
            }

            scratch.UsedRangePool.clear();
            const uint32_t passStamp = p + 1u;
            for (const auto& use : pass.Uses) {
                if (use.Texture >= m_Textures.size()) return Fail(pass.Name + ": undefined resource");
                if (scratch.TexUseStamp[use.Texture] != passStamp) {
                    scratch.TexUseStamp[use.Texture] = passStamp;
                    scratch.TexUseRangeHead[use.Texture] = UINT32_MAX;
                } else {
                    uint32_t uIdx = scratch.TexUseRangeHead[use.Texture];
                    while (uIdx != UINT32_MAX) {
                        if (RHI::SubresourceRangesOverlap(scratch.UsedRangePool[uIdx].Range, use.Subresource)) {
                            return Fail(pass.Name + ": aliased or duplicate resource use");
                        }
                        uIdx = scratch.UsedRangePool[uIdx].Next;
                    }
                }
                scratch.UsedRangePool.push_back({use.Subresource, scratch.TexUseRangeHead[use.Texture]});
                scratch.TexUseRangeHead[use.Texture] = static_cast<uint32_t>(scratch.UsedRangePool.size() - 1);
                const auto& texture = m_Textures[use.Texture];

                const bool reads = use.Mode != Access::Write || use.LoadOp == Load::Load;
                const bool writes = use.Mode != Access::Read;
                const bool attachment = use.Layout == RHI::RHIResourceLayout::ColorAttachment ||
                                        use.Layout == RHI::RHIResourceLayout::DepthStencilWrite;
                if (use.Layout == RHI::RHIResourceLayout::Undefined) return Fail(pass.Name + ": undefined layout");
                const bool readLayout = use.Layout == RHI::RHIResourceLayout::ShaderResource ||
                    use.Layout == RHI::RHIResourceLayout::CopySource || use.Layout == RHI::RHIResourceLayout::ResolveSource ||
                    use.Layout == RHI::RHIResourceLayout::DepthStencilRead;
                const bool writeLayout = use.Layout == RHI::RHIResourceLayout::CopyDest || use.Layout == RHI::RHIResourceLayout::ResolveDest;
                if ((attachment || use.Layout == RHI::RHIResourceLayout::ShaderResourceStorage) && use.Mode == Access::Read)
                    return Fail(pass.Name + ": writable view requires explicit write access: " + texture.Name);
                if ((readLayout && use.Mode != Access::Read) || (writeLayout && use.Mode != Access::Write))
                    return Fail(pass.Name + ": layout/access mismatch: " + texture.Name);
                if ((use.LoadOp != Load::None && (!writes || !attachment)) ||
                    (writes && attachment && use.LoadOp == Load::None))
                    return Fail(pass.Name + ": invalid attachment load declaration: " + texture.Name);
                if (!writes && use.StoreOp == Store::Discard) return Fail(pass.Name + ": read cannot discard contents");

                const auto& meta = scratch.TexMeta[use.Texture];
                const uint16_t mipBegin = use.Subresource.MipOffset;
                const uint16_t mipCount = use.Subresource.MipNum == nri::REMAINING
                    ? (mipBegin < meta.Mips ? static_cast<uint16_t>(meta.Mips - mipBegin) : 0u)
                    : use.Subresource.MipNum;
                const uint16_t layerBegin = use.Subresource.LayerOffset;
                const uint16_t layerCount = use.Subresource.LayerNum == nri::REMAINING
                    ? (layerBegin < meta.Layers ? static_cast<uint16_t>(meta.Layers - layerBegin) : 0u)
                    : use.Subresource.LayerNum;
                if (mipCount == 0 || layerCount == 0 ||
                    mipBegin + mipCount > meta.Mips || layerBegin + layerCount > meta.Layers) {
                    return Fail(pass.Name + ": subresource range out of bounds: " + texture.Name);
                }

                for (uint16_t l = layerBegin; l < layerBegin + layerCount; ++l) {
                    for (uint16_t m = mipBegin; m < mipBegin + mipCount; ++m) {
                        const uint32_t subIdx = meta.BaseSub + static_cast<uint32_t>(l) * meta.Mips + m;
                        if (reads && !scratch.SubDefined[subIdx]) {
                            return Fail(pass.Name + ": read/LOAD before stored write: " + texture.Name);
                        }
                        if (scratch.SubWriter[subIdx] >= 0) {
                            depend(static_cast<uint32_t>(scratch.SubWriter[subIdx]));
                            if (reads) dataDepend(static_cast<uint32_t>(scratch.SubWriter[subIdx]));
                        }
                        if (writes) {
                            uint32_t rIdx = scratch.SubReaderHead[subIdx];
                            while (rIdx != UINT32_MAX) {
                                depend(scratch.ReaderPool[rIdx].PassIndex); // WAR as well as RAW/WAW.
                                rIdx = scratch.ReaderPool[rIdx].Next;
                            }
                            scratch.SubReaderHead[subIdx] = UINT32_MAX;
                            scratch.SubWriter[subIdx] = static_cast<int32_t>(p);
                            scratch.SubDefined[subIdx] = (use.StoreOp == Store::Preserve) ? 1u : 0u;
                        } else {
                            scratch.PushReader(scratch.SubReaderHead[subIdx], p);
                        }
                    }
                }
            }

            for (const auto& use : pass.Buffers) {
                auto makeTag = [&]() -> std::string {
                    return use.Name.empty() ? std::string{} : (" (" + use.Name + ")");
                };
                const bool isTransientBuf = (use.TransientBuffer != UINT32_MAX && m_Transient &&
                                             use.TransientBuffer < m_Transient->Buffers.size() &&
                                             m_Transient->Buffers[use.TransientBuffer].IsTransient);
                if (!isTransientBuf && !use.Lease.IsLive()) {
                    return Fail(pass.Name + ": missing buffer generation" + makeTag());
                }
                const auto writes = RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceStorage |
                    RHI::RHIAccess::AccelerationStructureWrite | RHI::RHIAccess::Scratch;
                if ((use.Mode == Access::Read) == ((use.Access & writes) != RHI::RHIAccess::None))
                    return Fail(pass.Name + ": buffer layout/access mismatch" + makeTag());

                const auto handle = use.Lease.GetHandle();
                uint32_t stateIdx = UINT32_MAX;
                if (use.TransientBuffer < scratch.TransientBufToState.size()) {
                    stateIdx = scratch.TransientBufToState[use.TransientBuffer];
                }
                if (stateIdx == UINT32_MAX && handle) {
                    stateIdx = scratch.FindHandle(HashResourceHandle(handle), handle);
                }
                if (stateIdx == UINT32_MAX) {
                    stateIdx = static_cast<uint32_t>(scratch.BufferStates.size());
                    scratch.BufferStates.push_back({use.TransientBuffer, handle, use.Defined, -1, UINT32_MAX});
                    if (use.TransientBuffer < scratch.TransientBufToState.size()) {
                        scratch.TransientBufToState[use.TransientBuffer] = stateIdx;
                    }
                    if (handle) {
                        scratch.InsertHandle(HashResourceHandle(handle), handle, stateIdx);
                    }
                }
                auto& bstate = scratch.BufferStates[stateIdx];
                if (use.Mode != Access::Write && !bstate.Defined) {
                    return Fail(pass.Name +
                                (use.IsAccelerationStructure ? ": unbuilt acceleration structure read" : ": buffer read before stored write") +
                                makeTag());
                }
                if (bstate.Writer >= 0) {
                    depend(static_cast<uint32_t>(bstate.Writer));
                    if (use.Mode != Access::Write) dataDepend(static_cast<uint32_t>(bstate.Writer));
                }
                if (use.Mode == Access::Read) {
                    scratch.PushReader(bstate.ReaderHead, p);
                } else {
                    uint32_t rIdx = bstate.ReaderHead;
                    while (rIdx != UINT32_MAX) {
                        depend(scratch.ReaderPool[rIdx].PassIndex);
                        rIdx = scratch.ReaderPool[rIdx].Next;
                    }
                    bstate.ReaderHead = UINT32_MAX;
                    bstate.Writer = static_cast<int32_t>(p);
                    bstate.Defined = true;
                }
            }
        }

        const bool cullingActive = m_EnableDeadPassCulling || !m_OutputTextures.empty() ||
                                   !m_OutputBuffers.empty() || !m_OutputBufferHandles.empty() ||
                                   !m_SideEffectPassNames.empty();
        if (cullingActive && !m_Passes.empty()) {
            scratch.KeepPass.assign(m_Passes.size(), 0);
            scratch.WorkQueue.clear();
            auto enqueuePass = [&](uint32_t idx) {
                if (idx < m_Passes.size() && !scratch.KeepPass[idx]) {
                    scratch.KeepPass[idx] = 1;
                    scratch.WorkQueue.push_back(idx);
                }
            };
            for (uint32_t p = 0; p < m_Passes.size(); ++p) {
                const auto& pass = m_Passes[p];
                bool isSideEffect = false;
                for (size_t s = 0; s < m_SideEffectPassNames.size(); ++s) {
                    if (pass.NameHash == m_SideEffectPassHashes[s] && pass.Name == m_SideEffectPassNames[s]) {
                        isSideEffect = true;
                        break;
                    }
                }
                if (isSideEffect) {
                    enqueuePass(p);
                    continue;
                }
                bool writesOutput = false;
                for (const auto& use : pass.Uses) {
                    if (use.Mode != Access::Read &&
                        std::find(m_OutputTextures.begin(), m_OutputTextures.end(), use.Texture) != m_OutputTextures.end()) {
                        writesOutput = true;
                        break;
                    }
                }
                if (!writesOutput) {
                    for (const auto& buse : pass.Buffers) {
                        if (buse.Mode == Access::Read) continue;
                        if ((buse.TransientBuffer != UINT32_MAX &&
                             std::find(m_OutputBuffers.begin(), m_OutputBuffers.end(), buse.TransientBuffer) != m_OutputBuffers.end()) ||
                            (buse.Lease.GetHandle() &&
                             std::find(m_OutputBufferHandles.begin(), m_OutputBufferHandles.end(), buse.Lease.GetHandle()) != m_OutputBufferHandles.end())) {
                            writesOutput = true;
                            break;
                        }
                    }
                }
                if (writesOutput) enqueuePass(p);
            }
            size_t queueHead = 0;
            while (queueHead < scratch.WorkQueue.size()) {
                const uint32_t cur = scratch.WorkQueue[queueHead++];
                for (uint32_t dep : m_Passes[cur].DataDependencies) {
                    enqueuePass(dep);
                }
            }
            for (uint32_t p = 0; p < m_Passes.size(); ++p) {
                m_Passes[p].Culled = !scratch.KeepPass[p];
                if (!m_Passes[p].Culled) {
                    m_LivePassOrder.push_back(p);
                } else {
                    ++m_CompileStats.CulledPasses;
                }
            }
        } else {
            m_LivePassOrder.reserve(m_Passes.size());
            for (uint32_t p = 0; p < m_Passes.size(); ++p) {
                m_Passes[p].Culled = false;
                m_LivePassOrder.push_back(p);
            }
        }

        m_CompileStats.TotalPasses = static_cast<uint32_t>(m_Passes.size());
        m_CompileStats.LivePasses = static_cast<uint32_t>(m_LivePassOrder.size());

        {
            const auto& rhiCaps = RHI::RHIDevice::Get().GetCapabilities();
            const bool allowAsyncCompute = m_AsyncComputeOverride.value_or(rhiCaps.SupportsAsyncCompute);
            const bool allowAsyncCopy = m_AsyncCopyOverride.value_or(rhiCaps.SupportsAsyncCopy);

            for (uint32_t p : m_LivePassOrder) {
                auto& pass = m_Passes[p];
                switch (pass.RequestedQueue) {
                    case PassQueue::AsyncCompute:
                        pass.EffectiveQueue = allowAsyncCompute ? PassQueue::AsyncCompute : PassQueue::Graphics;
                        break;
                    case PassQueue::AsyncCopy:
                        pass.EffectiveQueue = allowAsyncCopy ? PassQueue::AsyncCopy : PassQueue::Graphics;
                        break;
                    case PassQueue::Graphics:
                    default:
                        pass.EffectiveQueue = PassQueue::Graphics;
                        break;
                }
                if (pass.EffectiveQueue == PassQueue::AsyncCompute) {
                    ++m_CompileStats.AsyncComputePasses;
                } else if (pass.EffectiveQueue == PassQueue::AsyncCopy) {
                    ++m_CompileStats.AsyncCopyPasses;
                }
            }

            scratch.KnownQueuePass.assign(m_Passes.size(), std::array<int32_t, 3>{-1, -1, -1});
            auto& knownQueuePass = scratch.KnownQueuePass;
            for (uint32_t p : m_LivePassOrder) {
                const auto& pass = m_Passes[p];
                const size_t waitQIdx = static_cast<size_t>(pass.EffectiveQueue);
                std::array<int32_t, 3> latestDepOnQueue = {-1, -1, -1};
                for (uint32_t depIdx : pass.Dependencies) {
                    if (depIdx >= m_Passes.size() || m_Passes[depIdx].Culled) continue;
                    const size_t depQIdx = static_cast<size_t>(m_Passes[depIdx].EffectiveQueue);
                    for (size_t q = 0; q < 3; ++q) {
                        knownQueuePass[p][q] = std::max(knownQueuePass[p][q], knownQueuePass[depIdx][q]);
                    }
                    knownQueuePass[p][depQIdx] = std::max(knownQueuePass[p][depQIdx], static_cast<int32_t>(depIdx));
                    if (depQIdx != waitQIdx) {
                        latestDepOnQueue[depQIdx] = std::max(latestDepOnQueue[depQIdx], static_cast<int32_t>(depIdx));
                    }
                }
                for (size_t sq = 0; sq < 3; ++sq) {
                    if (sq == waitQIdx || latestDepOnQueue[sq] < 0) continue;
                    bool alreadyCoveredBySameQueue = false;
                    for (uint32_t depIdx : pass.Dependencies) {
                        if (depIdx >= m_Passes.size() || m_Passes[depIdx].Culled) continue;
                        if (static_cast<size_t>(m_Passes[depIdx].EffectiveQueue) == waitQIdx &&
                            knownQueuePass[depIdx][sq] >= latestDepOnQueue[sq]) {
                            alreadyCoveredBySameQueue = true;
                            break;
                        }
                    }
                    if (!alreadyCoveredBySameQueue) {
                        m_CrossQueueSyncs.push_back({
                            static_cast<uint32_t>(latestDepOnQueue[sq]),
                            p,
                            static_cast<PassQueue>(sq),
                            pass.EffectiveQueue
                        });
                    }
                }
            }
            m_CompileStats.CrossQueueSyncEdges = static_cast<uint32_t>(m_CrossQueueSyncs.size());
        }

        if (!RealizeTransients(strictPhysicalResources)) {
            return false;
        }

        if (strictPhysicalResources) {
            auto& resources = RHI::RHIDevice::Get().GetResources();
            const auto& core = RHI::RHIDevice::Get().GetNRICore();
            for (uint32_t p : m_LivePassOrder) {
                const auto& pass = m_Passes[p];
                for (const auto& use : pass.Uses) {
                    const auto& texture = m_Textures[use.Texture];
                    if (!texture.Native || !texture.Lease.IsLive()) {
                        return Fail(pass.Name + ": resource has no live physical generation: " + texture.Name);
                    }
                    const auto usage = core.GetTextureDesc(*texture.Native).usage;
                    const bool supported =
                        (use.Layout != RHI::RHIResourceLayout::ShaderResource || bool(usage & nri::TextureUsageBits::SHADER_RESOURCE)) &&
                        (use.Layout != RHI::RHIResourceLayout::ShaderResourceStorage || bool(usage & nri::TextureUsageBits::SHADER_RESOURCE_STORAGE)) &&
                        (use.Layout != RHI::RHIResourceLayout::ColorAttachment || bool(usage & nri::TextureUsageBits::COLOR_ATTACHMENT)) &&
                        ((use.Layout != RHI::RHIResourceLayout::DepthStencilWrite && use.Layout != RHI::RHIResourceLayout::DepthStencilRead) ||
                         bool(usage & nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT));
                    if (!supported) {
                        return Fail(pass.Name + ": physical texture usage does not support declaration: " + texture.Name);
                    }
                }
                for (const auto& use : pass.Buffers) {
                    auto makeTag = [&]() -> std::string {
                        return use.Name.empty() ? std::string{} : (" (" + use.Name + ")");
                    };
                    bool physical = false;
                    if (use.IsAccelerationStructure && !resources.IsAccelerationStructure(use.Lease)) {
                        return Fail(pass.Name + ": resource is not a physical acceleration structure" + makeTag());
                    }
                    for (nri::Buffer* buf : resources.GetCachedBuffers(use.Lease)) {
                        if (!buf) continue;
                        physical = true;
                        const auto usage = core.GetBufferDesc(*buf).usage;
                        const auto supports = [&](RHI::RHIAccess access, nri::BufferUsageBits flag) {
                            return (use.Access & access) == RHI::RHIAccess::None || bool(usage & flag);
                        };
                        const bool readInputSupported =
                            (use.Access & RHI::RHIAccess::ShaderResourceRead) == RHI::RHIAccess::None ||
                            bool(usage & (nri::BufferUsageBits::SHADER_RESOURCE | nri::BufferUsageBits::ACCELERATION_STRUCTURE_BUILD_INPUT));
                        if (!supports(RHI::RHIAccess::VertexBuffer, nri::BufferUsageBits::VERTEX) ||
                            !supports(RHI::RHIAccess::IndexBuffer, nri::BufferUsageBits::INDEX) ||
                            !supports(RHI::RHIAccess::ConstantBuffer, nri::BufferUsageBits::CONSTANT) ||
                            !readInputSupported ||
                            !supports(RHI::RHIAccess::ShaderResourceStorage, nri::BufferUsageBits::SHADER_RESOURCE_STORAGE) ||
                            !supports(RHI::RHIAccess::ArgumentBuffer, nri::BufferUsageBits::ARGUMENT) ||
                            !supports(RHI::RHIAccess::Scratch, nri::BufferUsageBits::SCRATCH) ||
                            !supports(RHI::RHIAccess::AccelerationStructureRead, nri::BufferUsageBits::ACCELERATION_STRUCTURE_STORAGE) ||
                            !supports(RHI::RHIAccess::AccelerationStructureWrite, nri::BufferUsageBits::ACCELERATION_STRUCTURE_STORAGE)) {
                            return Fail(pass.Name + ": physical buffer usage does not support declaration" + makeTag());
                        }
                    }
                    if (!use.Lease.IsLive() || !physical) {
                        return Fail(pass.Name + ": missing buffer generation" + makeTag());
                    }
                }
            }
        }

        m_Compiled = true;
        m_Sealed = true;
        return true;
    }

} // namespace Kite
