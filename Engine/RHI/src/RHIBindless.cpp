#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <cstring>

namespace Kite::RHI {

    RHIBindlessRegistry& RHIBindlessRegistry::Get() {
        static RHIBindlessRegistry s_Instance;
        return s_Instance;
    }

    RHIBindlessRegistry::~RHIBindlessRegistry() {
        Shutdown();
    }

    BindlessTierBudget RHIBindlessRegistry::EvaluateTierBudget(const RHIDeviceCapabilities& caps,
                                                                   uint32_t requestedTex2D,
                                                                   uint32_t requestedCube,
                                                                   uint32_t requestedMaterials,
                                                                   bool forceDowngradeToTier1) {
        BindlessTierBudget out{};
        if (!caps.IsBindlessSupported || caps.BindlessTier == 0u) {
            out.Tier = 0u;
            out.Supported = false;
            out.Diagnostic = "BINDLESS_UNSUPPORTED: adapter lacks descriptor indexing; fixed-slot space1 fallback active.";
            return out;
        }
        const uint32_t effectiveTier = forceDowngradeToTier1 ? 1u : caps.BindlessTier;
        out.Tier = effectiveTier;
        out.Supported = true;
        if (effectiveTier <= 1u) {
            out.MaxTextures2D = std::clamp(requestedTex2D, 256u, 512u);
            out.MaxTexturesCube = std::clamp(requestedCube, 8u, 32u);
            // g_BindlessMaterials binds via a single t0, space9 StructuredBuffer descriptor;
            // allow >= 8192 material records across both Tier 1 and Tier 2 (`M26-A0.1`).
            out.MaxMaterials = std::clamp(requestedMaterials, 64u, kBindlessMaxMaterials);
            out.MaxSamplers = kBindlessMaxSamplers;
            out.Diagnostic = forceDowngradeToTier1
                ? "BINDLESS_TIER1_DOWNGRADE: forced Tier-1 descriptor budget active."
                : "BINDLESS_TIER1_BUDGET: capped dynamic resource heap for Tier-1 adapter.";
        } else {
            out.MaxTextures2D = std::clamp(requestedTex2D, 256u, kBindlessMaxTextures2D);
            out.MaxTexturesCube = std::clamp(requestedCube, 8u, kBindlessMaxTexturesCube);
            out.MaxMaterials = std::clamp(requestedMaterials, 64u, kBindlessMaxMaterials);
            out.MaxSamplers = kBindlessMaxSamplers;
            out.Diagnostic = "BINDLESS_TIER2_READY: full space9 typed bindless tables active.";
        }
        return out;
    }

    void RHIBindlessRegistry::FillSpace9DescriptorRanges(const BindlessTierBudget& budget,
                                                         std::array<nri::DescriptorRangeDesc, 4>& outRanges,
                                                         nri::StageBits stageBits) {
        const uint32_t tex2DNum = std::max(16u, budget.MaxTextures2D);
        const uint32_t cubeNum = std::max(4u, budget.MaxTexturesCube);
        const uint32_t sampNum = std::max(6u, budget.MaxSamplers);

        outRanges[0] = {};
        outRanges[0].baseRegisterIndex = kBindlessSpace9Tex2DBaseReg;
        outRanges[0].descriptorNum = tex2DNum;
        outRanges[0].descriptorType = nri::DescriptorType::TEXTURE;
        outRanges[0].shaderStages = stageBits;
        outRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND | nri::DescriptorRangeBits::ARRAY;

        outRanges[1] = {};
        outRanges[1].baseRegisterIndex = kBindlessSpace9TexCubeBaseReg;
        outRanges[1].descriptorNum = cubeNum;
        outRanges[1].descriptorType = nri::DescriptorType::TEXTURE;
        outRanges[1].shaderStages = stageBits;
        outRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND | nri::DescriptorRangeBits::ARRAY;

        outRanges[2] = {};
        outRanges[2].baseRegisterIndex = kBindlessSpace9MatHeapBaseReg;
        outRanges[2].descriptorNum = 3u;
        outRanges[2].descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        outRanges[2].shaderStages = stageBits;
        outRanges[2].flags = nri::DescriptorRangeBits::NONE;

        outRanges[3] = {};
        outRanges[3].baseRegisterIndex = kBindlessSpace9SamplerBaseReg;
        outRanges[3].descriptorNum = sampNum;
        outRanges[3].descriptorType = nri::DescriptorType::SAMPLER;
        outRanges[3].shaderStages = stageBits;
        outRanges[3].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND | nri::DescriptorRangeBits::ARRAY;
    }

    bool RHIBindlessRegistry::Init(uint32_t maxTextures) {
        RHIBindlessDesc desc{};
        desc.MaxTextures2D = std::max(256u, maxTextures);
        return InitWithDesc(desc);
    }

    bool RHIBindlessRegistry::InitWithDesc(const RHIBindlessDesc& desc) {
        if (IsInitialized()) return true;
        Shutdown();

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) {
            KITE_CORE_ERROR("RHIBindlessRegistry::Init failed: RHIDevice is not initialized!");
            return false;
        }

        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Desc = desc;
        m_Budget = EvaluateTierBudget(
            rhiDevice.GetCapabilities(),
            desc.MaxTextures2D,
            desc.MaxTexturesCube,
            desc.MaxMaterials,
            desc.ForceTier1Downgrade);
        if (!m_Budget.Supported) {
            m_Budget.MaxTextures2D = std::clamp(desc.MaxTextures2D, 256u, kBindlessMaxTextures2D);
            m_Budget.MaxTexturesCube = std::clamp(desc.MaxTexturesCube, 8u, kBindlessMaxTexturesCube);
            m_Budget.MaxSamplers = kBindlessMaxSamplers;
            m_Budget.MaxMaterials = std::clamp(desc.MaxMaterials, 64u, kBindlessMaxMaterials);
        }
        m_Capacity = m_Budget.MaxTextures2D;

        auto fail = [this] { ReleaseResources(); return false; };

        // 1. Samplers for s2600[0..5]
        if (!m_AnisoSampler.Init(RHISamplerDesc::Anisotropic16x()) ||
            !m_LinearClampSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_TrilinearRepeatSampler.Init(RHISamplerDesc::Trilinear()) ||
            !m_LinearRepeatSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::Repeat)) ||
            !m_PointClampSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge)) ||
            !m_PointRepeatSampler.Init(RHISamplerDesc::Point(RHIAddressMode::Repeat))) {
            KITE_CORE_ERROR("RHIBindlessRegistry: Failed to create space9 samplers!");
            return fail();
        }

        // 2. Build space9 Pipeline Layout
        nri::RootConstantDesc rootConst{};
        rootConst.registerIndex = 0u;
        rootConst.size = 128u;
        rootConst.shaderStages = nri::StageBits::COMPUTE_SHADER | nri::StageBits::FRAGMENT_SHADER;

        std::array<nri::DescriptorRangeDesc, 4> ranges{};
        FillSpace9DescriptorRanges(
            m_Budget,
            ranges,
            nri::StageBits::COMPUTE_SHADER | nri::StageBits::FRAGMENT_SHADER);

        nri::DescriptorSetDesc setDesc{};
        setDesc.registerSpace = 9u;
        setDesc.ranges = ranges.data();
        setDesc.rangeNum = static_cast<uint32_t>(ranges.size());

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1u;
        layoutDesc.descriptorSets = &setDesc;
        layoutDesc.descriptorSetNum = 1u;
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER | nri::StageBits::FRAGMENT_SHADER;

        if (!m_Layout.Init(layoutDesc)) {
            KITE_CORE_ERROR("RHIBindlessRegistry: Failed to initialize space9 pipeline layout!");
            return fail();
        }

        // 3. Descriptor Pool matching Tier budget
        RHIDescriptorPoolDesc poolDesc = RHIDescriptorPoolDesc::Tier2Bindless(
            m_Budget.MaxTextures2D + m_Budget.MaxTexturesCube + 16u, 16u);
        poolDesc.MaxStructuredBuffers = 16u;
        poolDesc.MaxSamplers = std::max(64u, m_Budget.MaxSamplers + 16u);
        poolDesc.DebugName = "DescriptorPool_Space9Bindless";
        if (!m_Pool.Init(poolDesc)) {
            KITE_CORE_ERROR("RHIBindlessRegistry: Failed to initialize descriptor pool!");
            return fail();
        }

        // 4. Allocate Master space9 Descriptor Set
        m_DescriptorSet = m_Pool.AllocateDescriptorSet(m_Layout, 0u);
        if (!m_DescriptorSet) {
            KITE_CORE_ERROR("RHIBindlessRegistry: Failed to allocate master bindless descriptor set!");
            return fail();
        }

        // 5. Populate Samplers s2600[0..MaxSamplers-1] (Range 3)
        std::vector<nri::Descriptor*> samplerPtrs(m_Budget.MaxSamplers, m_AnisoSampler.GetNative());
        samplerPtrs[SamplerAniso16xIndex] = m_AnisoSampler.GetNative();
        samplerPtrs[SamplerLinearClampIndex] = m_LinearClampSampler.GetNative();
        samplerPtrs[SamplerLinearRepeatIndex] = m_LinearRepeatSampler.GetNative();
        samplerPtrs[SamplerPointClampIndex] = m_PointClampSampler.GetNative();
        samplerPtrs[SamplerTrilinearRepeatIndex] = m_TrilinearRepeatSampler.GetNative();
        samplerPtrs[SamplerPointRepeatIndex] = m_PointRepeatSampler.GetNative();
        if (!m_Pool.UpdateSamplerRange(m_DescriptorSet, 3u, 0u, samplerPtrs)) {
            return fail();
        }

        // 6. Initialize StructuredBuffer Material Heap (`t0, space9`), Param Heap (`t1, space9`) & Relief Heap (`t2, space9`)
        std::vector<GPUBindlessMaterialRecord> initMats(m_Budget.MaxMaterials);
        initMats[0].TextureIndices1AndMeta.w = 1u;
        if (!m_MaterialHeapBuffer.Init(RHIBufferDesc::Structured(
                m_Budget.MaxMaterials,
                sizeof(GPUBindlessMaterialRecord),
                false,
                RHIMemoryLocation::HostUpload,
                "BindlessMaterialHeap"),
                initMats.data())) {
            KITE_CORE_ERROR("RHIBindlessRegistry: Failed to create material heap buffer!");
            return fail();
        }
        std::vector<GPUMaterialReliefRecord> initReliefs(m_Budget.MaxMaterials);
        if (!m_MaterialReliefHeapBuffer.Init(RHIBufferDesc::Structured(
                m_Budget.MaxMaterials,
                sizeof(GPUMaterialReliefRecord),
                false,
                RHIMemoryLocation::HostUpload,
                "BindlessMaterialReliefHeap"),
                initReliefs.data())) {
            KITE_CORE_ERROR("RHIBindlessRegistry: Failed to create material relief heap buffer!");
            return fail();
        }
        const uint32_t paramHeapBytes = std::max(8192u, (desc.ParamHeapBytes + 255u) & ~255u);
        m_ParamHeapShadow.assign(paramHeapBytes, 0u);
        m_ParamHeapCursor = kMaterialCollectionHeaderBytes;
        m_ParamHeapDirty = false;
        m_ParamBlockRanges.clear();
        m_ParamBlockByOffset.clear();
        {
            RHIBufferDesc paramDesc{};
            paramDesc.Size = paramHeapBytes;
            paramDesc.StructureStride = 0u;
            paramDesc.ByteAddress = true;
            paramDesc.Usage = RHIBufferUsage::ShaderResource;
            paramDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
            paramDesc.DebugName = "BindlessMaterialGraphParamHeap";
            if (!m_MaterialGraphParamHeapBuffer.Init(paramDesc, m_ParamHeapShadow.data())) {
                KITE_CORE_ERROR("RHIBindlessRegistry: Failed to create MaterialGraph param heap buffer!");
                return fail();
            }
        }
        std::vector<nri::Descriptor*> space9HeapSRVs = {
            m_MaterialHeapBuffer.GetSRV(),
            m_MaterialGraphParamHeapBuffer.GetSRV(),
            m_MaterialReliefHeapBuffer.GetSRV()
        };
        if (!m_Pool.UpdateBufferRange(m_DescriptorSet, 2u, 0u, space9HeapSRVs)) {
            return fail();
        }

        // 7. Pre-populate Fallback Texture2D Slots 0..3 & Cubemap Fallback 0
        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto normalTex = RHIMaterial::GetDefaultFlatNormalTexture();
        auto roughTex = RHIMaterial::GetDefaultRoughnessTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto cubeFallback = RHIMaterial::GetDefaultPrefilterCubemap();

        m_Tex2DSlots.assign(m_Budget.MaxTextures2D, {});
        m_Tex2DFreeList.clear();
        for (uint32_t i = m_Budget.MaxTextures2D - 1u; i >= 4u; --i) {
            m_Tex2DFreeList.push_back(i);
        }

        const std::shared_ptr<RHITexture> defaults2D[] = { whiteTex, normalTex, roughTex, blackTex };
        for (uint32_t i = 0u; i < 4u; ++i) {
            if (!defaults2D[i] || !defaults2D[i]->IsValid() ||
                !m_Pool.UpdateTexture(m_DescriptorSet, 0u, i, defaults2D[i]->GetSRV())) {
                return fail();
            }
            m_Tex2DSlots[i].SRV = defaults2D[i]->GetSRV();
            m_Tex2DSlots[i].Lease = defaults2D[i]->AcquireLease();
            m_Tex2DSlots[i].Generation = 1u;
            m_Tex2DSlots[i].RefCount = 1u;
            m_Tex2DSlots[i].Occupied = true;
        }

        m_CubeSlots.assign(m_Budget.MaxTexturesCube, {});
        m_CubeFreeList.clear();
        for (uint32_t i = m_Budget.MaxTexturesCube - 1u; i >= 1u; --i) {
            m_CubeFreeList.push_back(i);
        }
        if (!cubeFallback || !cubeFallback->IsValid() ||
            !m_Pool.UpdateTexture(m_DescriptorSet, 1u, 0u, cubeFallback->GetSRV())) {
            return fail();
        }
        m_CubeSlots[0].SRV = cubeFallback->GetSRV();
        m_CubeSlots[0].Lease = cubeFallback->AcquireLease();
        m_CubeSlots[0].Generation = 1u;
        m_CubeSlots[0].RefCount = 1u;
        m_CubeSlots[0].Occupied = true;

        m_MaterialSlots.assign(m_Budget.MaxMaterials, {});
        m_MaterialSlots[0].Record = initMats[0];
        m_MaterialSlots[0].ReliefRecord = initReliefs[0];
        m_MaterialSlots[0].Generation = 1u;
        m_MaterialSlots[0].Occupied = true;
        m_MaterialFreeList.clear();
        for (uint32_t i = m_Budget.MaxMaterials - 1u; i >= 1u; --i) {
            m_MaterialFreeList.push_back(i);
        }

        m_Diagnostics = {};
        m_Diagnostics.ActiveTextures2D = 4u;
        m_Diagnostics.ActiveTexturesCube = 1u;
        m_Diagnostics.ActiveMaterials = 1u;
        m_MaterialHeapDirty = false;
        m_PopulatedSpace9Sets.clear();
        m_Initialized = true;
        ++m_InitGeneration;
        ++m_ResourceGeneration;
        KITE_CORE_INFO("RHIBindlessRegistry: Initialized space9 typed bindless tables (2D: {0}, Cube: {1}, Samplers: {2}, Materials: {3})",
                       m_Budget.MaxTextures2D, m_Budget.MaxTexturesCube, m_Budget.MaxSamplers, m_Budget.MaxMaterials);
        return true;
    }

    void RHIBindlessRegistry::ReleaseResources() {
        m_PendingRetirements.clear();
        m_PopulatedSpace9Sets.clear();
        m_Tex2DSlots.clear();
        m_Tex2DFreeList.clear();
        m_CubeSlots.clear();
        m_CubeFreeList.clear();
        m_MaterialSlots.clear();
        m_MaterialFreeList.clear();
        m_MaterialHeapBuffer.Shutdown();
        m_MaterialReliefHeapBuffer.Shutdown();
        m_MaterialGraphParamHeapBuffer.Shutdown();
        m_ParamHeapShadow.clear();
        m_ParamHeapCursor = kMaterialCollectionHeaderBytes;
        m_ParamHeapDirty = false;
        m_ParamBlockRanges.clear();
        m_ParamBlockByOffset.clear();
        m_Pool.Shutdown();
        m_Layout.Shutdown();
        m_AnisoSampler.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_LinearRepeatSampler.Shutdown();
        m_TrilinearRepeatSampler.Shutdown();
        m_PointClampSampler.Shutdown();
        m_PointRepeatSampler.Shutdown();
        m_DescriptorSet = nullptr;
        m_MaterialHeapDirty = false;
        m_Diagnostics = {};
        m_Initialized = false;
    }

    void RHIBindlessRegistry::Shutdown() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReleaseResources();
    }

    uint32_t RHIBindlessRegistry::GetRegisteredCount() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        uint32_t count = 4u;
        for (size_t i = 4u; i < m_Tex2DSlots.size(); ++i) {
            if (m_Tex2DSlots[i].Occupied && !m_Tex2DSlots[i].PendingRetire && m_Tex2DSlots[i].SRV != nullptr) {
                ++count;
            }
        }
        return count;
    }

    BindlessRegistryDiagnostics RHIBindlessRegistry::GetDiagnostics() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        BindlessRegistryDiagnostics snap = m_Diagnostics;
        snap.DeferredPendingRetirements = static_cast<uint32_t>(m_PendingRetirements.size());
        return snap;
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterTextureHandle(nri::Descriptor* srv) {
        if (!IsInitialized() || !srv) {
            return { FallbackWhiteIndex, 1u, BindlessResourceDomain::Texture2D };
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();

        for (uint32_t i = 0u; i < static_cast<uint32_t>(m_Tex2DSlots.size()); ++i) {
            if (m_Tex2DSlots[i].Occupied && !m_Tex2DSlots[i].PendingRetire && m_Tex2DSlots[i].SRV == srv) {
                if (i >= 4u) {
                    ++m_Tex2DSlots[i].RefCount;
                }
                return { i, m_Tex2DSlots[i].Generation, BindlessResourceDomain::Texture2D };
            }
        }

        if (m_Tex2DFreeList.empty()) {
            ++m_Diagnostics.CapacityExhaustions;
            KITE_CORE_WARN("RHIBindlessRegistry: 2D texture capacity full ({0}), falling back to slot 0", m_Capacity);
            return { FallbackWhiteIndex, 1u, BindlessResourceDomain::Texture2D };
        }

        const uint32_t index = m_Tex2DFreeList.back();
        if (!m_Pool.UpdateTexture(m_DescriptorSet, 0u, index, srv)) {
            return { FallbackWhiteIndex, 1u, BindlessResourceDomain::Texture2D };
        }
        m_Tex2DFreeList.pop_back();
        auto& slot = m_Tex2DSlots[index];
        slot.SRV = srv;
        slot.Lease = RHIDevice::Get().GetResources().AcquireNative(srv);
        slot.RefCount = 1u;
        slot.Occupied = true;
        slot.PendingRetire = false;
        ++m_Diagnostics.ActiveTextures2D;
        ++m_ResourceGeneration;
        return { index, slot.Generation, BindlessResourceDomain::Texture2D };
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterTextureHandle(const RHITexture& texture) {
        if (!texture.IsValid()) {
            return { FallbackWhiteIndex, 1u, BindlessResourceDomain::Texture2D };
        }
        return RegisterTextureHandle(texture.GetSRV());
    }

    uint32_t RHIBindlessRegistry::RegisterTexture(nri::Descriptor* srv) {
        return RegisterTextureHandle(srv).Index;
    }

    uint32_t RHIBindlessRegistry::RegisterTexture(const RHITexture& texture) {
        if (!texture.IsValid()) return FallbackWhiteIndex;
        return RegisterTexture(texture.GetSRV());
    }

    bool RHIBindlessRegistry::UpdateTextureSRV(BindlessResourceHandle handle, nri::Descriptor* newSRV, RHICompletionToken previousUseToken) {
        if (!IsInitialized() || !newSRV || handle.Domain != BindlessResourceDomain::Texture2D ||
            handle.Index < 4u || handle.Index >= m_Tex2DSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        TextureSlot& slot = m_Tex2DSlots[handle.Index];
        if (!slot.Occupied || slot.PendingRetire || slot.Generation != handle.Generation) {
            ++m_Diagnostics.StaleHandleLookups;
            return false;
        }
        if (slot.SRV == newSRV) {
            return true;
        }
        if (!m_Pool.UpdateTexture(m_DescriptorSet, 0u, handle.Index, newSRV)) {
            return false;
        }
        if (slot.Lease.IsLive()) {
            m_PendingRetirements.push_back({ BindlessResourceDomain::Texture2D, handle.Index, previousUseToken, std::move(slot.Lease), true });
        }
        slot.SRV = newSRV;
        slot.Lease = RHIDevice::Get().GetResources().AcquireNative(newSRV);
        ++m_ResourceGeneration;
        return true;
    }

    uint32_t RHIBindlessRegistry::ResolveTexture2DIndex(BindlessResourceHandle handle) {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Initialized || handle.Domain != BindlessResourceDomain::Texture2D || handle.Generation == 0u) {
            ++m_Diagnostics.MissingHandleLookups;
            return FallbackWhiteIndex;
        }
        if (handle.Index >= m_Tex2DSlots.size()) {
            ++m_Diagnostics.StaleHandleLookups;
            return FallbackWhiteIndex;
        }
        const TextureSlot& slot = m_Tex2DSlots[handle.Index];
        if (!slot.Occupied || slot.PendingRetire || slot.Generation != handle.Generation || !slot.SRV) {
            ++m_Diagnostics.StaleHandleLookups;
            return FallbackWhiteIndex;
        }
        return handle.Index;
    }

    bool RHIBindlessRegistry::UnregisterTexture(uint32_t index) {
        if (!IsInitialized() || index < 4u || index >= m_Tex2DSlots.size()) return false;
        std::lock_guard<std::mutex> lock(m_Mutex);
        TextureSlot& slot = m_Tex2DSlots[index];
        if (!slot.Occupied || !slot.SRV) return true;
        if (slot.RefCount > 1u) {
            --slot.RefCount;
            return true;
        }
        auto black = RHIMaterial::GetDefaultBlackTexture();
        if (!black || !m_Pool.UpdateTexture(m_DescriptorSet, 0u, index, black->GetSRV())) {
            return false;
        }
        slot.SRV = nullptr;
        slot.Lease.Reset();
        slot.RefCount = 0u;
        slot.Occupied = false;
        slot.PendingRetire = false;
        ++slot.Generation;
        if (m_Diagnostics.ActiveTextures2D > 4u) --m_Diagnostics.ActiveTextures2D;
        m_Tex2DFreeList.push_back(index);
        ++m_ResourceGeneration;
        return true;
    }

    bool RHIBindlessRegistry::UnregisterTextureDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::Texture2D ||
            handle.Index < 4u || handle.Index >= m_Tex2DSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        TextureSlot& slot = m_Tex2DSlots[handle.Index];
        if (!slot.Occupied || slot.Generation != handle.Generation || slot.PendingRetire) {
            ++m_Diagnostics.StaleHandleLookups;
            KITE_CORE_WARN("RHIBindlessRegistry: stale UnregisterTextureDeferred index={0} gen={1}", handle.Index, handle.Generation);
            return false;
        }
        if (slot.RefCount > 1u) {
            --slot.RefCount;
            return true;
        }
        auto& device = RHIDevice::Get();
        const bool tokenDone = !inFlightToken || device.IsCompleted(inFlightToken);
        if (tokenDone && !m_Pool.IsInUse()) {
            auto black = RHIMaterial::GetDefaultBlackTexture();
            if (black && m_Pool.UpdateTexture(m_DescriptorSet, 0u, handle.Index, black->GetSRV())) {
                slot.SRV = nullptr;
                slot.Lease.Reset();
                slot.RefCount = 0u;
                slot.Occupied = false;
                ++slot.Generation;
                if (m_Diagnostics.ActiveTextures2D > 4u) --m_Diagnostics.ActiveTextures2D;
                m_Tex2DFreeList.push_back(handle.Index);
                ++m_Diagnostics.ReclaimedRetirements;
                ++m_ResourceGeneration;
                return true;
            }
        }
        slot.RefCount = 0u;
        slot.PendingRetire = true;
        m_PendingRetirements.push_back({ BindlessResourceDomain::Texture2D, handle.Index, inFlightToken, std::move(slot.Lease) });
        ++m_ResourceGeneration;
        return true;
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterCubeTexture(nri::Descriptor* srv) {
        if (!IsInitialized() || !srv) {
            return { 0u, 1u, BindlessResourceDomain::TextureCube };
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        for (uint32_t i = 0u; i < static_cast<uint32_t>(m_CubeSlots.size()); ++i) {
            if (m_CubeSlots[i].Occupied && !m_CubeSlots[i].PendingRetire && m_CubeSlots[i].SRV == srv) {
                if (i >= 1u) {
                    ++m_CubeSlots[i].RefCount;
                }
                return { i, m_CubeSlots[i].Generation, BindlessResourceDomain::TextureCube };
            }
        }
        if (m_CubeFreeList.empty()) {
            ++m_Diagnostics.CapacityExhaustions;
            return { 0u, 1u, BindlessResourceDomain::TextureCube };
        }
        const uint32_t idx = m_CubeFreeList.back();
        if (!m_Pool.UpdateTexture(m_DescriptorSet, 1u, idx, srv)) {
            return { 0u, 1u, BindlessResourceDomain::TextureCube };
        }
        m_CubeFreeList.pop_back();
        auto& slot = m_CubeSlots[idx];
        slot.SRV = srv;
        slot.Lease = RHIDevice::Get().GetResources().AcquireNative(srv);
        slot.RefCount = 1u;
        slot.Occupied = true;
        slot.PendingRetire = false;
        ++m_Diagnostics.ActiveTexturesCube;
        ++m_ResourceGeneration;
        return { idx, slot.Generation, BindlessResourceDomain::TextureCube };
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterCubeTexture(const RHITexture& texture) {
        if (!texture.IsValid()) return { 0u, 1u, BindlessResourceDomain::TextureCube };
        return RegisterCubeTexture(texture.GetSRV());
    }

    uint32_t RHIBindlessRegistry::ResolveCubeTextureIndex(BindlessResourceHandle handle) {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Initialized || handle.Domain != BindlessResourceDomain::TextureCube || handle.Generation == 0u) {
            ++m_Diagnostics.MissingHandleLookups;
            return 0u;
        }
        if (handle.Index >= m_CubeSlots.size() || !m_CubeSlots[handle.Index].Occupied ||
            m_CubeSlots[handle.Index].PendingRetire || m_CubeSlots[handle.Index].Generation != handle.Generation) {
            ++m_Diagnostics.StaleHandleLookups;
            return 0u;
        }
        return handle.Index;
    }

    bool RHIBindlessRegistry::UnregisterCubeTextureDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::TextureCube ||
            handle.Index < 1u || handle.Index >= m_CubeSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        TextureSlot& slot = m_CubeSlots[handle.Index];
        if (!slot.Occupied || slot.Generation != handle.Generation || slot.PendingRetire) {
            ++m_Diagnostics.StaleHandleLookups;
            KITE_CORE_WARN("RHIBindlessRegistry: stale UnregisterCubeTextureDeferred index={0} gen={1}", handle.Index, handle.Generation);
            return false;
        }
        if (slot.RefCount > 1u) {
            --slot.RefCount;
            return true;
        }
        slot.RefCount = 0u;
        slot.PendingRetire = true;
        m_PendingRetirements.push_back({ BindlessResourceDomain::TextureCube, handle.Index, inFlightToken, std::move(slot.Lease) });
        ++m_ResourceGeneration;
        ReclaimRetiredSlotsLocked();
        return true;
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterMaterialRecord(const GPUBindlessMaterialRecord& record) {
        return RegisterMaterialRecord(record, GPUMaterialReliefRecord{});
    }

    BindlessResourceHandle RHIBindlessRegistry::RegisterMaterialRecord(const GPUBindlessMaterialRecord& record,
                                                                         const GPUMaterialReliefRecord& reliefRecord) {
        if (!IsInitialized()) return {};
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        if (m_MaterialFreeList.empty()) {
            ++m_Diagnostics.CapacityExhaustions;
            return { 0u, 1u, BindlessResourceDomain::MaterialRecord };
        }
        const uint32_t idx = m_MaterialFreeList.back();
        m_MaterialFreeList.pop_back();
        MaterialSlot& slot = m_MaterialSlots[idx];
        slot.Record = record;
        slot.Record.TextureIndices1AndMeta.w = slot.Generation;
        slot.ReliefRecord = reliefRecord;
        slot.Occupied = true;
        slot.PendingRetire = false;
        ++m_Diagnostics.ActiveMaterials;
        m_MaterialHeapDirty = true;
        return { idx, slot.Generation, BindlessResourceDomain::MaterialRecord };
    }

    bool RHIBindlessRegistry::UpdateMaterialRecord(BindlessResourceHandle handle, const GPUBindlessMaterialRecord& record) {
        return UpdateMaterialRecord(handle, record, GPUMaterialReliefRecord{});
    }

    bool RHIBindlessRegistry::UpdateMaterialRecord(BindlessResourceHandle handle,
                                                   const GPUBindlessMaterialRecord& record,
                                                   const GPUMaterialReliefRecord& reliefRecord) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialRecord ||
            handle.Index >= m_MaterialSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        MaterialSlot& slot = m_MaterialSlots[handle.Index];
        if (!slot.Occupied || slot.PendingRetire || slot.Generation != handle.Generation) {
            ++m_Diagnostics.StaleHandleLookups;
            return false;
        }
        slot.Record = record;
        slot.Record.TextureIndices1AndMeta.w = slot.Generation;
        slot.ReliefRecord = reliefRecord;
        m_MaterialHeapDirty = true;
        return true;
    }

    uint32_t RHIBindlessRegistry::ResolveMaterialIndex(BindlessResourceHandle handle) {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_Initialized || handle.Domain != BindlessResourceDomain::MaterialRecord || handle.Generation == 0u) {
            ++m_Diagnostics.MissingHandleLookups;
            return 0u;
        }
        if (handle.Index >= m_MaterialSlots.size() || !m_MaterialSlots[handle.Index].Occupied ||
            m_MaterialSlots[handle.Index].PendingRetire || m_MaterialSlots[handle.Index].Generation != handle.Generation) {
            ++m_Diagnostics.StaleHandleLookups;
            return 0u;
        }
        return handle.Index;
    }

    bool RHIBindlessRegistry::UnregisterMaterialRecord(BindlessResourceHandle handle, RHICompletionToken inFlightToken) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialRecord ||
            handle.Index < 1u || handle.Index >= m_MaterialSlots.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        MaterialSlot& slot = m_MaterialSlots[handle.Index];
        if (!slot.Occupied || slot.Generation != handle.Generation || slot.PendingRetire) {
            ++m_Diagnostics.StaleHandleLookups;
            KITE_CORE_WARN("RHIBindlessRegistry: stale UnregisterMaterialRecord index={0} gen={1}", handle.Index, handle.Generation);
            return false;
        }
        if (!inFlightToken || RHIDevice::Get().IsCompleted(inFlightToken)) {
            slot.Record = {};
            slot.ReliefRecord = {};
            slot.Occupied = false;
            ++slot.Generation;
            if (m_Diagnostics.ActiveMaterials > 1u) --m_Diagnostics.ActiveMaterials;
            m_MaterialFreeList.push_back(handle.Index);
            m_MaterialHeapDirty = true;
            ++m_Diagnostics.ReclaimedRetirements;
            return true;
        }
        slot.PendingRetire = true;
        m_PendingRetirements.push_back({ BindlessResourceDomain::MaterialRecord, handle.Index, inFlightToken, {} });
        return true;
    }

    BindlessResourceHandle RHIBindlessRegistry::AllocateMaterialGraphParamBlock(const void* data, uint32_t byteSize) {
        if (!IsInitialized() || byteSize == 0u || (!data && byteSize > 0u)) {
            return {};
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        const uint32_t alignedSize = std::max(16u, (byteSize + 15u) & ~15u);

        for (auto& range : m_ParamBlockRanges) {
            if (!range.Occupied && !range.PendingRetire && range.Size >= alignedSize) {
                range.Occupied = true;
                ++range.Generation;
                if (range.Generation == 0u) range.Generation = 1u;
                std::fill(m_ParamHeapShadow.begin() + range.Offset,
                          m_ParamHeapShadow.begin() + range.Offset + range.Size,
                          0u);
                std::memcpy(m_ParamHeapShadow.data() + range.Offset, data, byteSize);
                m_ParamHeapDirty = true;
                ++m_Diagnostics.ActiveParamBlocks;
                return { range.Offset, range.Generation, BindlessResourceDomain::MaterialGraphParamBlock };
            }
        }

        if (alignedSize > m_ParamHeapShadow.size() ||
            m_ParamHeapCursor > static_cast<uint32_t>(m_ParamHeapShadow.size()) - alignedSize) {
            ++m_Diagnostics.CapacityExhaustions;
            return {};
        }

        const uint32_t offset = m_ParamHeapCursor;
        m_ParamHeapCursor += alignedSize;
        std::memcpy(m_ParamHeapShadow.data() + offset, data, byteSize);
        const size_t rangeIdx = m_ParamBlockRanges.size();
        m_ParamBlockRanges.push_back({ offset, alignedSize, 1u, true, false });
        m_ParamBlockByOffset[offset] = rangeIdx;
        m_ParamHeapDirty = true;
        ++m_Diagnostics.ActiveParamBlocks;
        return { offset, 1u, BindlessResourceDomain::MaterialGraphParamBlock };
    }

    bool RHIBindlessRegistry::UpdateMaterialGraphParamBlock(BindlessResourceHandle handle, const void* data, uint32_t byteSize) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialGraphParamBlock ||
            !data || byteSize == 0u) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_ParamBlockByOffset.find(handle.Index);
        if (it == m_ParamBlockByOffset.end()) {
            ++m_Diagnostics.MissingHandleLookups;
            return false;
        }
        ParamBlockRange& range = m_ParamBlockRanges[it->second];
        if (!range.Occupied || range.PendingRetire || range.Generation != handle.Generation || byteSize > range.Size) {
            ++m_Diagnostics.StaleHandleLookups;
            return false;
        }
        std::fill(m_ParamHeapShadow.begin() + range.Offset,
                  m_ParamHeapShadow.begin() + range.Offset + range.Size,
                  0u);
        std::memcpy(m_ParamHeapShadow.data() + range.Offset, data, byteSize);
        m_ParamHeapDirty = true;
        return true;
    }

    bool RHIBindlessRegistry::FreeMaterialGraphParamBlock(BindlessResourceHandle handle, RHICompletionToken inFlightToken) {
        if (!IsInitialized() || handle.Domain != BindlessResourceDomain::MaterialGraphParamBlock) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_ParamBlockByOffset.find(handle.Index);
        if (it == m_ParamBlockByOffset.end()) {
            ++m_Diagnostics.MissingHandleLookups;
            return false;
        }
        const size_t rangeIdx = it->second;
        ParamBlockRange& range = m_ParamBlockRanges[rangeIdx];
        if (!range.Occupied || range.Generation != handle.Generation || range.PendingRetire) {
            ++m_Diagnostics.StaleHandleLookups;
            KITE_CORE_WARN("RHIBindlessRegistry: stale FreeMaterialGraphParamBlock offset={0} gen={1}", handle.Index, handle.Generation);
            return false;
        }
        if (!inFlightToken || RHIDevice::Get().IsCompleted(inFlightToken)) {
            std::fill(m_ParamHeapShadow.begin() + range.Offset,
                      m_ParamHeapShadow.begin() + range.Offset + range.Size,
                      0u);
            range.Occupied = false;
            ++range.Generation;
            if (range.Generation == 0u) range.Generation = 1u;
            if (m_Diagnostics.ActiveParamBlocks > 0u) --m_Diagnostics.ActiveParamBlocks;
            m_ParamHeapDirty = true;
            ++m_Diagnostics.ReclaimedRetirements;
            return true;
        }
        range.PendingRetire = true;
        m_PendingRetirements.push_back({ BindlessResourceDomain::MaterialGraphParamBlock, static_cast<uint32_t>(rangeIdx), inFlightToken, {} });
        return true;
    }

    bool RHIBindlessRegistry::UpdateMaterialCollectionHeader(const void* data, uint32_t byteSize) {
        if (!IsInitialized() || !data || byteSize == 0u ||
            byteSize > kMaterialCollectionHeaderBytes || byteSize > m_ParamHeapShadow.size()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (std::memcmp(m_ParamHeapShadow.data(), data, byteSize) != 0) {
            std::memcpy(m_ParamHeapShadow.data(), data, byteSize);
            m_ParamHeapDirty = true;
        }
        return true;
    }

    bool RHIBindlessRegistry::FlushMaterialHeapLocked() {
        bool ok = true;
        if (m_MaterialHeapDirty) {
            std::vector<GPUBindlessMaterialRecord> packed(m_MaterialSlots.size());
            std::vector<GPUMaterialReliefRecord> packedRelief(m_MaterialSlots.size());
            for (size_t i = 0u; i < m_MaterialSlots.size(); ++i) {
                packed[i] = m_MaterialSlots[i].Record;
                packedRelief[i] = m_MaterialSlots[i].ReliefRecord;
            }
            if (!m_MaterialHeapBuffer.UpdateData(packed.data(), packed.size() * sizeof(GPUBindlessMaterialRecord)) ||
                !m_MaterialReliefHeapBuffer.UpdateData(packedRelief.data(), packedRelief.size() * sizeof(GPUMaterialReliefRecord))) {
                ok = false;
            } else {
                m_MaterialHeapDirty = false;
                ++m_Diagnostics.MaterialHeapUploads;
            }
        }
        if (ok && m_ParamHeapDirty && m_ParamHeapCursor > 0u) {
            const uint32_t uploadBytes = std::min<uint32_t>(
                static_cast<uint32_t>(m_ParamHeapShadow.size()),
                std::max(256u, (m_ParamHeapCursor + 255u) & ~255u));
            // Partial HostUpload updates fail when a prior command list still holds m_Lease;
            // publishing the full shadow buffer creates an immutable next generation cleanly.
            if (!m_MaterialGraphParamHeapBuffer.UpdateData(m_ParamHeapShadow.data(), uploadBytes) &&
                !m_MaterialGraphParamHeapBuffer.UpdateData(m_ParamHeapShadow.data(),
                                                           static_cast<uint64_t>(m_ParamHeapShadow.size()))) {
                ok = false;
            } else {
                m_ParamHeapDirty = false;
                ++m_Diagnostics.ParamHeapUploads;
            }
        }
        return ok;
    }

    bool RHIBindlessRegistry::FlushMaterialHeap() {
        if (!IsInitialized()) return false;
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        return FlushMaterialHeapLocked();
    }

    bool RHIBindlessRegistry::PopulateSpace9DescriptorSet(RHIDescriptorPool& targetPool, nri::DescriptorSet* targetSet) {
        if (!IsInitialized() || !targetPool.IsValid() || !targetSet) return false;
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
        if (!FlushMaterialHeapLocked()) return false;

        const auto setLease = RHIDevice::Get().GetResources().AcquireNative(targetSet);
        if (!setLease.IsLive()) return false;
        const auto h = setLease.GetHandle();
        const uint64_t setKey = (static_cast<uint64_t>(h.Slot) << 32) | h.Generation;
        const RHIResourceHandle matHeapHandle = m_MaterialHeapBuffer.GetHandle();
        const RHIResourceHandle paramHeapHandle = m_MaterialGraphParamHeapBuffer.GetHandle();
        const RHIResourceHandle reliefHeapHandle = m_MaterialReliefHeapBuffer.GetHandle();
        if (!ScopedRHIFault::CurrentHook() && IsRHIOperationAllowed("UpdateDescriptorRanges")) {
            if (const auto it = m_PopulatedSpace9Sets.find(setKey);
                it != m_PopulatedSpace9Sets.end() &&
                it->second.Epoch == h.Epoch &&
                it->second.ResourceGeneration == m_ResourceGeneration &&
                it->second.MaterialHeapHandle == matHeapHandle &&
                it->second.ParamHeapHandle == paramHeapHandle &&
                it->second.MaterialReliefHeapHandle == reliefHeapHandle) {
                return true;
            }
        }

        auto black = RHIMaterial::GetDefaultBlackTexture();
        auto cubeFallback = RHIMaterial::GetDefaultPrefilterCubemap();
        if (!black || !black->IsValid() || !cubeFallback || !cubeFallback->IsValid()) {
            return false;
        }

        const uint32_t tex2DCount = static_cast<uint32_t>(m_Tex2DSlots.size());
        std::vector<nri::Descriptor*> tex2Ds(tex2DCount, black->GetSRV());
        for (uint32_t i = 0u; i < tex2DCount; ++i) {
            if (m_Tex2DSlots[i].Occupied && !m_Tex2DSlots[i].PendingRetire && m_Tex2DSlots[i].SRV != nullptr) {
                tex2Ds[i] = m_Tex2DSlots[i].SRV;
            }
        }
        if (!targetPool.UpdateTextureRange(targetSet, 0u, 0u, tex2Ds)) {
            return false;
        }

        const uint32_t cubeCount = static_cast<uint32_t>(m_CubeSlots.size());
        std::vector<nri::Descriptor*> cubes(cubeCount, cubeFallback->GetSRV());
        for (uint32_t i = 0u; i < cubeCount; ++i) {
            if (m_CubeSlots[i].Occupied && !m_CubeSlots[i].PendingRetire && m_CubeSlots[i].SRV != nullptr) {
                cubes[i] = m_CubeSlots[i].SRV;
            }
        }
        if (!targetPool.UpdateTextureRange(targetSet, 1u, 0u, cubes)) {
            return false;
        }

        std::vector<nri::Descriptor*> space9HeapSRVs = {
            m_MaterialHeapBuffer.GetSRV(),
            m_MaterialGraphParamHeapBuffer.GetSRV(),
            m_MaterialReliefHeapBuffer.GetSRV()
        };
        if (!targetPool.UpdateBufferRange(targetSet, 2u, 0u, space9HeapSRVs)) {
            return false;
        }

        const uint32_t sampCount = std::max(6u, m_Budget.MaxSamplers);
        std::vector<nri::Descriptor*> samplers(sampCount, m_AnisoSampler.GetNative());
        samplers[SamplerAniso16xIndex] = m_AnisoSampler.GetNative();
        samplers[SamplerLinearClampIndex] = m_LinearClampSampler.GetNative();
        samplers[SamplerLinearRepeatIndex] = m_LinearRepeatSampler.GetNative();
        samplers[SamplerPointClampIndex] = m_PointClampSampler.GetNative();
        samplers[SamplerTrilinearRepeatIndex] = m_TrilinearRepeatSampler.GetNative();
        samplers[SamplerPointRepeatIndex] = m_PointRepeatSampler.GetNative();
        if (!targetPool.UpdateSamplerRange(targetSet, 3u, 0u, samplers)) {
            return false;
        }
        m_PopulatedSpace9Sets[setKey] = { h.Epoch, m_ResourceGeneration, matHeapHandle, paramHeapHandle, reliefHeapHandle };
        return true;
    }

    std::vector<nri::Descriptor*> RHIBindlessRegistry::CollectActiveTextureSRVs() const {
        std::vector<nri::Descriptor*> srvs;
        if (!IsInitialized()) return srvs;
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto black = RHIMaterial::GetDefaultBlackTexture();
        auto cubeFallback = RHIMaterial::GetDefaultPrefilterCubemap();
        if (black && black->IsValid() && black->GetSRV()) srvs.push_back(black->GetSRV());
        if (cubeFallback && cubeFallback->IsValid() && cubeFallback->GetSRV()) srvs.push_back(cubeFallback->GetSRV());
        for (const auto& slot : m_Tex2DSlots) {
            if (slot.Occupied && !slot.PendingRetire && slot.SRV != nullptr) {
                srvs.push_back(slot.SRV);
            }
        }
        for (const auto& slot : m_CubeSlots) {
            if (slot.Occupied && !slot.PendingRetire && slot.SRV != nullptr) {
                srvs.push_back(slot.SRV);
            }
        }
        return srvs;
    }

    void RHIBindlessRegistry::ReclaimRetiredSlots() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        ReclaimRetiredSlotsLocked();
    }

    void RHIBindlessRegistry::ReclaimRetiredSlotsLocked() {
        if (!m_Initialized || m_PendingRetirements.empty()) return;
        auto& device = RHIDevice::Get();
        device.PollCompletedSubmissions();
        const bool poolInUse = m_Pool.IsInUse();
        auto black = RHIMaterial::GetDefaultBlackTexture();
        auto cubeFallback = RHIMaterial::GetDefaultPrefilterCubemap();

        size_t remaining = m_PendingRetirements.size();
        while (remaining-- > 0u) {
            DeferredRetirement item = std::move(m_PendingRetirements.front());
            m_PendingRetirements.pop_front();

            const bool tokenReady = !item.Token || device.IsCompleted(item.Token);
            if (!tokenReady || (item.Domain != BindlessResourceDomain::MaterialRecord &&
                                item.Domain != BindlessResourceDomain::MaterialGraphParamBlock && poolInUse)) {
                m_PendingRetirements.push_back(std::move(item));
                continue;
            }
            if (item.ReleaseLeaseOnly) {
                ++m_Diagnostics.ReclaimedRetirements;
                continue;
            }

            if (item.Domain == BindlessResourceDomain::Texture2D && item.Index >= 4u && item.Index < m_Tex2DSlots.size()) {
                if (black && m_Pool.UpdateTexture(m_DescriptorSet, 0u, item.Index, black->GetSRV())) {
                    TextureSlot& slot = m_Tex2DSlots[item.Index];
                    slot.SRV = nullptr;
                    slot.Lease.Reset();
                    slot.RefCount = 0u;
                    slot.Occupied = false;
                    slot.PendingRetire = false;
                    ++slot.Generation;
                    if (m_Diagnostics.ActiveTextures2D > 4u) --m_Diagnostics.ActiveTextures2D;
                    m_Tex2DFreeList.push_back(item.Index);
                    ++m_Diagnostics.ReclaimedRetirements;
                    ++m_ResourceGeneration;
                } else {
                    m_PendingRetirements.push_back(std::move(item));
                }
            } else if (item.Domain == BindlessResourceDomain::TextureCube && item.Index >= 1u && item.Index < m_CubeSlots.size()) {
                if (cubeFallback && m_Pool.UpdateTexture(m_DescriptorSet, 1u, item.Index, cubeFallback->GetSRV())) {
                    TextureSlot& slot = m_CubeSlots[item.Index];
                    slot.SRV = nullptr;
                    slot.Lease.Reset();
                    slot.RefCount = 0u;
                    slot.Occupied = false;
                    slot.PendingRetire = false;
                    ++slot.Generation;
                    if (m_Diagnostics.ActiveTexturesCube > 1u) --m_Diagnostics.ActiveTexturesCube;
                    m_CubeFreeList.push_back(item.Index);
                    ++m_Diagnostics.ReclaimedRetirements;
                    ++m_ResourceGeneration;
                } else {
                    m_PendingRetirements.push_back(std::move(item));
                }
            } else if (item.Domain == BindlessResourceDomain::MaterialRecord && item.Index >= 1u && item.Index < m_MaterialSlots.size()) {
                MaterialSlot& slot = m_MaterialSlots[item.Index];
                slot.Record = {};
                slot.ReliefRecord = {};
                slot.Occupied = false;
                slot.PendingRetire = false;
                ++slot.Generation;
                if (m_Diagnostics.ActiveMaterials > 1u) --m_Diagnostics.ActiveMaterials;
                m_MaterialFreeList.push_back(item.Index);
                m_MaterialHeapDirty = true;
                ++m_Diagnostics.ReclaimedRetirements;
            } else if (item.Domain == BindlessResourceDomain::MaterialGraphParamBlock && item.Index < m_ParamBlockRanges.size()) {
                ParamBlockRange& range = m_ParamBlockRanges[item.Index];
                std::fill(m_ParamHeapShadow.begin() + range.Offset,
                          m_ParamHeapShadow.begin() + range.Offset + range.Size,
                          0u);
                range.Occupied = false;
                range.PendingRetire = false;
                ++range.Generation;
                if (range.Generation == 0u) range.Generation = 1u;
                if (m_Diagnostics.ActiveParamBlocks > 0u) --m_Diagnostics.ActiveParamBlocks;
                m_ParamHeapDirty = true;
                ++m_Diagnostics.ReclaimedRetirements;
            }
        }
    }

    void RHIBindlessRegistry::Bind(nri::CommandBuffer* cmdBuffer, uint32_t setIndex) {
        if (!IsInitialized() || !cmdBuffer || !m_DescriptorSet) return;
        m_Pool.Bind(cmdBuffer);
        RHIDescriptorPool::BindDescriptorSet(cmdBuffer, setIndex, m_DescriptorSet, nri::BindPoint::GRAPHICS);
    }

    void RHIBindlessRegistry::BindCompute(nri::CommandBuffer* cmdBuffer, uint32_t setIndex) {
        if (!IsInitialized() || !cmdBuffer || !m_DescriptorSet) return;
        m_Pool.Bind(cmdBuffer);
        RHIDescriptorPool::BindDescriptorSet(cmdBuffer, setIndex, m_DescriptorSet, nri::BindPoint::COMPUTE);
    }

} // namespace Kite::RHI
