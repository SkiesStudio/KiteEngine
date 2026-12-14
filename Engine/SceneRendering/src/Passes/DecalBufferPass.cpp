#include "DecalBufferPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::Passes::Detail;


    DecalBufferPass::DecalBufferPass()
        : m_TileCullStage(*this), m_ProjectStage(*this), m_ClearCorrStage(*this) {}

    DecalBufferPass::~DecalBufferPass() {
        Shutdown();
    }

    bool DecalBufferPass::CreateFallbackResources() {
        auto makeTex = [](RHI::RHITexture& tex, RHI::RHITextureFormat fmt, const char* name) {
            RHI::RHITextureDesc desc{};
            desc.Width = 1u;
            desc.Height = 1u;
            desc.Format = fmt;
            desc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
            desc.DebugName = name;
            return tex.Init(desc);
        };
        if (!makeTex(m_FallbackFloatTex, RHI::RHITextureFormat::RGBA8_UNORM, "DecalFallbackFloatTex") ||
            !makeTex(m_FallbackUIntTex, RHI::RHITextureFormat::R32_UINT, "DecalFallbackUIntTex")) {
            return false;
        }
        RHI::RHITextureDesc depthDesc = RHI::RHITextureDesc::DepthStencil2D(
            1u, 1u, RHI::RHITextureFormat::D32_FLOAT, "DecalFallbackDepthTex");
        depthDesc.Usage = RHI::RHITextureUsage::DepthStencil | RHI::RHITextureUsage::ShaderResource;
        return m_FallbackDepthTex.Init(depthDesc);
    }

    bool DecalBufferPass::CreatePipelines(RHI::RHIDevice& device) {
        const auto policy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        if (!device.CanCreateResources() || !policy.GetPassCapabilities().NativeRHI) {
            m_Diagnostic = "DecalBufferPass: non-native backend; using FallbackBaseSurface";
            return true;
        }
        const auto budget = RHI::RHIBindlessRegistry::Get().IsInitialized()
            ? RHI::RHIBindlessRegistry::Get().GetTierBudget()
            : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!policy.Supports(BackendFeature::ProjectedDecals) || !budget.Supported) {
            m_Diagnostic = !policy.Supports(BackendFeature::ProjectedDecals)
                ? "DecalBufferPass: backend lacks ProjectedDecals feature; using FallbackBaseSurface"
                : "decal_requires_bindless_space9_tier1";
            return true;
        }
        m_Space9Budget = budget;

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        auto& compiler = RHI::RHIShaderCompiler::Get();

        {
            RHI::LoadedShaderSource loaded;
            std::string loadErr;
            if (!RHI::RHIShaderLibrary::Get().LoadShader("DecalTileCullCS.hlsl", loaded, &loadErr)) {
                m_Diagnostic = "DecalTileCullCS load failed: " + loadErr;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = "CSClearTelemetry";
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            auto clearRes = compiler.Compile(cd);
            if (!clearRes.Success) {
                m_Diagnostic = "DecalTileCullCS CSClearTelemetry compile failed: " + clearRes.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            m_ClearTelemetryCS = std::move(clearRes.Bytecode);

            cd.EntryPoint = "CSMain";
            auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = "DecalTileCullCS compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            m_TileCullCS = std::move(res.Bytecode);
        }
        {
            RHI::LoadedShaderSource loaded;
            std::string loadErr;
            if (!RHI::RHIShaderLibrary::Get().LoadShader("DecalProjectCS.hlsl", loaded, &loadErr)) {
                m_Diagnostic = "DecalProjectCS load failed: " + loadErr;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = std::move(loaded.Source);
            cd.SourcePath = std::move(loaded.VirtualPath);
            cd.IncludeDirs = std::move(loaded.IncludeDirs);
            cd.EntryPoint = "CSMain";
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube)) });
            auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = "DecalProjectCS compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            m_ProjectCS = std::move(res.Bytecode);
        }

        // Tile Cull pipeline layout (space0 root CB0 + sets 0..1 = space2, space8)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

            nri::DescriptorRangeDesc s2Ranges[2]{};
            s2Ranges[0] = { 0u, 3u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            s2Ranges[1] = { 3u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            nri::DescriptorRangeDesc s8Range{ 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorSetDesc sets[2]{};
            sets[0] = { 2u, s2Ranges, 2u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            sets[1] = { 8u, &s8Range, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 2u;
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck{};
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.push_back(rootCB);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage s{};
                s.RegisterSpace = ds.registerSpace;
                s.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(s));
            }
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::DecalTileCullCompute);
            if (!val.Valid || !m_TileCullLayout.Init(pl)) {
                m_Diagnostic = std::string("DecalTileCull layout invalid: ") + val.Diagnostic;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
        }

        // Project pipeline layout (space0 root CB0 + sets 0..2 = space2, space8, space9)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

            nri::DescriptorRangeDesc s2Ranges[2]{};
            s2Ranges[0] = { 0u, 4u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            s2Ranges[1] = { 4u, 4u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            nri::DescriptorRangeDesc s8Range{ 0u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
            RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, cs);

            nri::DescriptorSetDesc sets[3]{};
            sets[0] = { 2u, s2Ranges, 2u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            sets[1] = { 8u, &s8Range, 1u };
            sets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 3u;
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck{};
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.push_back(rootCB);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage s{};
                s.RegisterSpace = ds.registerSpace;
                s.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(s));
            }
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::DecalProjectCompute);
            if (!val.Valid || !m_ProjectLayout.Init(pl)) {
                m_Diagnostic = std::string("DecalProject layout invalid: ") + val.Diagnostic;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
        }

        auto createComputePSO = [&](RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& code, nri::Pipeline*& outPSO) {
            RHI::RHIComputePipelineDesc pdesc{};
            pdesc.Layout = &layout;
            pdesc.ComputeShader = code;
            outPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
            return outPSO != nullptr;
        };

        if (!createComputePSO(m_TileCullLayout, m_ClearTelemetryCS, m_ClearTelemetryPSO) ||
            !createComputePSO(m_TileCullLayout, m_TileCullCS, m_TileCullPSO) ||
            !createComputePSO(m_ProjectLayout, m_ProjectCS, m_ProjectPSO)) {
            m_Diagnostic = "DecalBufferPass: failed creating compute PSOs";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        if (!CreateFallbackResources()) {
            m_Diagnostic = "DecalBufferPass: failed creating fallback resources";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        m_ComputeReady = true;
        return CreateClearCorrespondencePipeline(device);
    }

    bool DecalBufferPass::CreateClearCorrespondencePipeline(RHI::RHIDevice& device) {
        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("DecalClearCorrespondenceCS.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "DecalClearCorrespondenceCS load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        auto& compiler = RHI::RHIShaderCompiler::Get();
        RHI::RHIShaderCompileDesc cd{};
        cd.Source = std::move(loaded.Source);
        cd.SourcePath = std::move(loaded.VirtualPath);
        cd.IncludeDirs = std::move(loaded.IncludeDirs);
        cd.EntryPoint = "CSClearCorrespondence";
        cd.Stage = RHI::RHIShaderStage::Compute;
        cd.Format = fmt;
        cd.ShaderModel = "6_0";
        auto res = compiler.Compile(cd);
        if (!res.Success) {
            m_Diagnostic = "DecalClearCorrespondenceCS compile failed: " + res.ErrorMessage;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        m_ClearCorrCS = std::move(res.Bytecode);

        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };
        nri::DescriptorRangeDesc s2Range{ 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
        nri::DescriptorSetDesc s2Set{ 2u, &s2Range, 1u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &rootCB;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = &s2Set;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = cs;
        if (!m_ClearCorrLayout.Init(pl)) {
            m_Diagnostic = "DecalClearCorrespondence layout init failed";
            return false;
        }

        RHI::RHIComputePipelineDesc pdesc{};
        pdesc.Layout = &m_ClearCorrLayout;
        pdesc.ComputeShader = m_ClearCorrCS;
        m_ClearCorrPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
        if (!m_ClearCorrPSO) {
            m_Diagnostic = "DecalClearCorrespondence PSO creation failed";
            return false;
        }
        m_ClearCorrReady = true;
        return true;
    }

    bool DecalBufferPass::Init(RHI::RHIDevice& device) {
        Shutdown();
        m_DeviceEpoch = device.GetEpoch();
        if (!CreatePipelines(device)) {
            Shutdown();
            return false;
        }
        m_Slots.resize(3u);
        m_Initialized = true;
        return true;
    }

    void DecalBufferPass::Shutdown() {
        RetireMaterialCache({});
        m_RetiredLeases.clear();
        m_ReportedDiagnostics.clear();
        m_ClearCorrFrame.reset();
        m_Frame.reset();
        m_ActivePrepared = false;
        m_PendingSlotIndices.clear();
        m_LastRecordedSlot = static_cast<size_t>(-1);
        m_ActiveSlot = 0u;
        m_Slots.clear();
        m_FallbackFloatTex.Shutdown();
        m_FallbackUIntTex.Shutdown();
        m_FallbackDepthTex.Shutdown();
        m_ClearTelemetryPSO = nullptr;
        m_TileCullPSO = nullptr;
        m_ProjectPSO = nullptr;
        m_ClearCorrPSO = nullptr;
        m_TileCullLayout.Shutdown();
        m_ProjectLayout.Shutdown();
        m_ClearCorrLayout.Shutdown();
        m_ClearTelemetryCS = {};
        m_TileCullCS = {};
        m_ProjectCS = {};
        m_ClearCorrCS = {};
        m_ComputeReady = false;
        m_ClearCorrReady = false;
        m_Initialized = false;
        m_DeviceEpoch = 0ull;
        m_CachedSourceGen = UINT64_MAX;
        m_CachedBindlessGen = 0ull;
        m_LatestTelemetry = {};
    }

    bool DecalBufferPass::EnsureSlotTileCapacity(SlotResources& slot, uint32_t tileCount) {
        const uint32_t needed = std::max(tileCount, 256u);
        if (slot.TileCapacity >= needed && slot.TileDecalCountsBuf.IsValid() && slot.TileDecalIndicesBuf.IsValid()) {
            return true;
        }
        uint32_t allocTiles = std::max(slot.TileCapacity, 256u);
        while (allocTiles < needed) {
            allocTiles *= 2u;
        }
        slot.TileDecalCountsBuf.Shutdown();
        slot.TileDecalIndicesBuf.Shutdown();
        if (!slot.TileDecalCountsBuf.Init(RHI::RHIBufferDesc::Structured(
                allocTiles, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "DecalTileCounts")) ||
            !slot.TileDecalIndicesBuf.Init(RHI::RHIBufferDesc::Structured(
                allocTiles * kMaxDecalsPerTile, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "DecalTileIndices"))) {
            return false;
        }
        slot.TileCapacity = allocTiles;
        return true;
    }

    bool DecalBufferPass::EnsureSlotInitialized(SlotResources& slot, uint32_t tileCount) {
        if (!slot.Pool.IsValid()) {
            RHI::RHIDescriptorPoolDesc poolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
                RHI::ComputeSpace9TextureDescriptorCount(m_Space9Budget) + 64u,
                8u);
            poolDesc.MaxStorageTextures = 8u;
            poolDesc.MaxStructuredBuffers = 16u;
            poolDesc.MaxStorageStructuredBuffers = 8u;
            poolDesc.MaxSamplers = std::max(64u, m_Space9Budget.MaxSamplers + 16u);
            poolDesc.Flags = nri::DescriptorPoolBits::ALLOW_UPDATE_AFTER_SET;
            poolDesc.DebugName = "DecalBufferSlotPool";
            if (!slot.Pool.Init(poolDesc)) {
                return false;
            }
            slot.CullSpace2Set = slot.Pool.AllocateDescriptorSet(m_TileCullLayout, 0u);
            slot.CullSpace8Set = slot.Pool.AllocateDescriptorSet(m_TileCullLayout, 1u);
            slot.ProjectSpace2Set = slot.Pool.AllocateDescriptorSet(m_ProjectLayout, 0u);
            slot.ProjectSpace8Set = slot.Pool.AllocateDescriptorSet(m_ProjectLayout, 1u);
            slot.ProjectSpace9Set = slot.Pool.AllocateDescriptorSet(m_ProjectLayout, 2u);
            slot.ClearCorrSpace2Set = m_ClearCorrLayout.IsValid() ? slot.Pool.AllocateDescriptorSet(m_ClearCorrLayout, 0u) : nullptr;
            if (!slot.CullSpace2Set || !slot.CullSpace8Set ||
                !slot.ProjectSpace2Set || !slot.ProjectSpace8Set || !slot.ProjectSpace9Set ||
                (m_ClearCorrLayout.IsValid() && !slot.ClearCorrSpace2Set)) {
                return false;
            }

            const std::array<uint32_t, 4> zeros{};
            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = sizeof(zeros);
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "DecalOverflowTelemetryRB";

            if (!slot.PassConstantsCB.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(DecalPassConstants), RHI::RHIMemoryLocation::HostUpload, "DecalPassCB")) ||
                !slot.DecalVolumesBuf.Init(RHI::RHIBufferDesc::Structured(
                    kMaxDecalsPerView, sizeof(GPUDecalVolume), false, RHI::RHIMemoryLocation::HostUpload, "DecalVolumesBuf")) ||
                !slot.DecalFadeParamsBuf.Init(RHI::RHIBufferDesc::Structured(
                    kMaxDecalsPerView, sizeof(glm::vec4), false, RHI::RHIMemoryLocation::HostUpload, "DecalFadeParamsBuf")) ||
                !slot.OverflowTelemetryBuf.Init(RHI::RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "DecalOverflowTelemetry")) ||
                !slot.OverflowTelemetryReadbackBuf.Init(rbDesc)) {
                return false;
            }
        }
        return EnsureSlotTileCapacity(slot, tileCount);
    }

    bool DecalBufferPass::AcquireActiveSlot(uint32_t tileCount) {
        auto& device = RHI::RHIDevice::Get();
        HarvestCompletedTelemetry();

        size_t chosen = m_Slots.size();
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& s = m_Slots[i];
            if (!s.InFlight) {
                chosen = i;
                break;
            }
            if (s.Completion && device.IsCompleted(s.Completion)) {
                s.InFlight = false;
                chosen = i;
                break;
            }
        }
        if (chosen == m_Slots.size()) {
            if (m_Slots.size() < 8u) {
                m_Slots.emplace_back();
                chosen = m_Slots.size() - 1u;
            } else {
                chosen = 0u;
                (void)device.WaitIdle();
                for (auto& s : m_Slots) {
                    s.InFlight = false;
                }
                HarvestCompletedTelemetry();
            }
        }
        if (!EnsureSlotInitialized(m_Slots[chosen], tileCount)) {
            return false;
        }
        m_ActiveSlot = chosen;
        return true;
    }

    void DecalBufferPass::HarvestCompletedTelemetry() const {
        auto& device = RHI::RHIDevice::Get();
        for (auto& s : m_Slots) {
            if (s.HasSubmittedReadback && s.Completion && device.IsCompleted(s.Completion)) {
                uint32_t words[4]{};
                if (void* mapped = s.OverflowTelemetryReadbackBuf.Map()) {
                    std::memcpy(words, mapped, sizeof(words));
                    s.OverflowTelemetryReadbackBuf.Unmap();
                    m_LatestTelemetry.TileOverflowCount = words[0];
                    m_LatestTelemetry.MaxTileDecalOccupancy = words[1];
                }
                s.HasSubmittedReadback = false;
                s.InFlight = false;
            }
        }
        std::erase_if(m_RetiredLeases, [&](const RetiredMaterialLease& retired) {
            return !retired.Token || device.IsCompleted(retired.Token);
        });
    }

    size_t DecalBufferPass::GetPendingRetiredLeaseCount() const {
        if (m_Initialized) {
            HarvestCompletedTelemetry();
        }
        return m_RetiredLeases.size();
    }

    uint32_t DecalBufferPass::GetCachedMaterialGeneration(const std::string& materialPath) const {
        const auto it = m_MaterialCache.find(materialPath);
        if (it == m_MaterialCache.end() || !it->second.Eligible) {
            return 0u;
        }
        return it->second.MaterialGeneration;
    }

    DecalOverflowTelemetry DecalBufferPass::GetLatestTelemetry() const {
        if (m_Initialized) {
            HarvestCompletedTelemetry();
        }
        return m_LatestTelemetry;
    }

    void DecalBufferPass::RetireMaterialEntry(CachedDecalMaterial& entry, RHI::RHICompletionToken token) {
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            if (entry.MaterialHandle.IsValid()) {
                (void)bindless.UnregisterMaterialRecord(entry.MaterialHandle, token);
            }
            for (const auto& texH : entry.TextureHandles) {
                if (texH.IsValid()) {
                    (void)bindless.UnregisterTextureDeferred(texH, token);
                }
            }
        }
        if (!entry.TextureLeases.empty()) {
            if (token) {
                m_RetiredLeases.push_back({ token, std::move(entry.TextureLeases) });
            } else {
                entry.TextureLeases.clear();
            }
        }
        entry.MaterialHandle = {};
        entry.TextureHandles.clear();
    }

    void DecalBufferPass::RetireMaterialCache(RHI::RHICompletionToken token) {
        for (auto& [key, entry] : m_MaterialCache) {
            (void)key;
            RetireMaterialEntry(entry, token);
        }
        m_MaterialCache.clear();
    }

    uint32_t DecalBufferPass::ResolveDecalMaterialIndex(const RenderDecalVolume& decal,
                                                        glm::vec2& outMatUVScale,
                                                        glm::vec2& outMatUVOffset,
                                                        uint32_t& outMatGeneration,
                                                        std::string& outDiagnostic) {
        outDiagnostic.clear();
        outMatUVScale = { 1.0f, 1.0f };
        outMatUVOffset = { 0.0f, 0.0f };
        outMatGeneration = 0u;

        if (decal.MaterialPath.empty()) {
            outDiagnostic = "DECAL_MAT_MISSING: decal has no MaterialPath; leaving base surface unchanged";
            return kInvalidDecalMaterialIndex;
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            outDiagnostic = "decal_requires_bindless_space9_tier1";
            return kInvalidDecalMaterialIndex;
        }

        const uint64_t srcGen = (FileSystem::GetSourceGeneration() * 1315423911ull) ^ FileSystem::GetContentRevision();
        const uint64_t bGen = bindless.GetInitGeneration();
        if (bGen != m_CachedBindlessGen) {
            RetireMaterialCache(m_LastSubmittedToken);
            m_ReportedDiagnostics.clear();
            m_CachedBindlessGen = bGen;
            m_CachedSourceGen = srcGen;
        } else if (srcGen != m_CachedSourceGen) {
            m_ReportedDiagnostics.clear();
            m_CachedSourceGen = srcGen;
        }

        auto statMatches = [](const FileSystem::FileStatResult& a, const FileSystem::FileStatResult& b) {
            return a.Exists == b.Exists && a.IsRegularFile == b.IsRegularFile &&
                   a.Size == b.Size && a.LastWriteTicks == b.LastWriteTicks &&
                   a.WriteRevision == b.WriteRevision;
        };

        auto existingIt = m_MaterialCache.find(decal.MaterialPath);
        if (existingIt != m_MaterialCache.end()) {
            bool unchanged = (existingIt->second.ResolvedSourceGen == srcGen);
            if (unchanged && !existingIt->second.ResolvedPath.empty()) {
                const auto curStat = FileSystem::StatFile(existingIt->second.ResolvedPath);
                unchanged = statMatches(curStat, existingIt->second.LastStat);
            }
            if (unchanged) {
                if (!existingIt->second.Eligible) {
                    outDiagnostic = existingIt->second.Diagnostic;
                    return kInvalidDecalMaterialIndex;
                }
                const uint32_t idx = bindless.ResolveMaterialIndex(existingIt->second.MaterialHandle);
                if (idx != 0u && existingIt->second.MaterialHandle.IsValid()) {
                    outMatUVScale = existingIt->second.MaterialUVScale;
                    outMatUVOffset = existingIt->second.MaterialUVOffset;
                    outMatGeneration = std::max(1u, existingIt->second.MaterialGeneration);
                    return idx;
                }
                RetireMaterialEntry(existingIt->second, m_LastSubmittedToken);
                m_MaterialCache.erase(existingIt);
                existingIt = m_MaterialCache.end();
            } else {
                m_ReportedDiagnostics.clear();
            }
        }

        std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(decal.MaterialPath));
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const auto rawPath = PathFromUtf8(decal.MaterialPath);
            if (FileSystem::Exists(rawPath)) {
                resolved = rawPath;
            }
        }
        const FileSystem::FileStatResult currentStat = (!resolved.empty())
            ? FileSystem::StatFile(resolved) : FileSystem::FileStatResult{};

        auto retainPriorOnReloadFailure = [&](const std::string& failureReason, uint32_t& outIdx) -> bool {
            if (existingIt == m_MaterialCache.end() || !existingIt->second.Eligible || !existingIt->second.MaterialHandle.IsValid()) {
                return false;
            }
            const uint32_t prevIdx = bindless.ResolveMaterialIndex(existingIt->second.MaterialHandle);
            if (prevIdx == 0u) {
                return false;
            }
            existingIt->second.ResolvedSourceGen = srcGen;
            if (!resolved.empty()) {
                existingIt->second.ResolvedPath = resolved;
                existingIt->second.LastStat = currentStat;
            } else {
                existingIt->second.LastStat = {};
            }
            outMatUVScale = existingIt->second.MaterialUVScale;
            outMatUVOffset = existingIt->second.MaterialUVOffset;
            outMatGeneration = std::max(1u, existingIt->second.MaterialGeneration);
            outDiagnostic = "DECAL_MAT_RELOAD_RETAINED: " + failureReason;
            outIdx = prevIdx;
            return true;
        };

        CachedDecalMaterial candidate{};
        candidate.ResolvedSourceGen = srcGen;
        candidate.ResolvedPath = resolved;
        candidate.LastStat = currentStat;
        if (resolved.empty() || !FileSystem::Exists(resolved)) {
            const std::string failDiag = "DECAL_MAT_MISSING: Material asset not found: " + decal.MaterialPath;
            uint32_t retainedIdx = kInvalidDecalMaterialIndex;
            if (retainPriorOnReloadFailure(failDiag, retainedIdx)) {
                return retainedIdx;
            }
            candidate.Eligible = false;
            candidate.Diagnostic = failDiag;
            outDiagnostic = candidate.Diagnostic;
            m_MaterialCache.insert_or_assign(decal.MaterialPath, std::move(candidate));
            return kInvalidDecalMaterialIndex;
        }

        const std::string sourceText = FileSystem::ReadTextFile(resolved);
        DecalExtractedMaterialRecord extracted{};
        MaterialGraphDiagnostic mgDiag{};
        uint32_t failedTexFlagMask = 0u;
        auto resolver = [&](const std::string& texPath, uint32_t slotIndex, uint32_t fallbackIdx) -> uint32_t {
            if (texPath.empty() || !m_Frame || !m_Frame->MaterialTextures) {
                return fallbackIdx;
            }
            std::string texDiag;
            const bool isSRGB = (slotIndex == 0u);
            auto tex = m_Frame->MaterialTextures->Get(texPath, isSRGB, &texDiag);
            if (!texDiag.empty()) {
                if (!candidate.Diagnostic.empty()) candidate.Diagnostic += "; ";
                candidate.Diagnostic += texDiag;
            }
            if (!tex || !tex->IsValid() || !texDiag.empty()) {
                if (slotIndex == 1u) failedTexFlagMask |= kVisMaterialFlagHasNormalTex;
                else if (slotIndex == 2u) failedTexFlagMask |= (kVisMaterialFlagHasRoughTex | kVisMaterialFlagPackedORM);
                else if (slotIndex == 3u) failedTexFlagMask |= kVisMaterialFlagHasMetalTex;
                else if (slotIndex == 4u) failedTexFlagMask |= kVisMaterialFlagHasAOTex;
                else if (slotIndex == 5u) failedTexFlagMask |= kVisMaterialFlagHasEmissiveTex;
                return fallbackIdx;
            }
            const auto h = bindless.RegisterTextureHandle(*tex);
            if (!h.IsValid()) {
                return fallbackIdx;
            }
            candidate.TextureHandles.push_back(h);
            candidate.TextureLeases.push_back(std::move(tex));
            return h.Index;
        };

        if (!MaterialGraphProgram::ExtractDecalMaterialRecord(
                sourceText,
                extracted,
                &mgDiag,
                resolver,
                bindless.GetFallbackWhiteIndex(),
                bindless.GetFallbackFlatNormalIndex(),
                bindless.GetFallbackHalfRoughnessIndex(),
                bindless.GetFallbackBlackIndex())) {
            const std::string failDiag = extracted.Eligibility.DiagnosticCode.empty()
                ? ("DECAL_MAT_INELIGIBLE: " + decal.MaterialPath + ": " + mgDiag.Message)
                : (extracted.Eligibility.DiagnosticCode + ": " + decal.MaterialPath + ": " + extracted.Eligibility.Reason);
            for (const auto& texH : candidate.TextureHandles) {
                if (texH.IsValid()) {
                    (void)bindless.UnregisterTextureDeferred(texH, m_LastSubmittedToken);
                }
            }
            candidate.TextureHandles.clear();
            candidate.TextureLeases.clear();

            uint32_t retainedIdx = kInvalidDecalMaterialIndex;
            if (retainPriorOnReloadFailure(failDiag, retainedIdx)) {
                return retainedIdx;
            }
            candidate.Eligible = false;
            candidate.Diagnostic = failDiag;
            outDiagnostic = candidate.Diagnostic;
            m_MaterialCache.insert_or_assign(decal.MaterialPath, std::move(candidate));
            return kInvalidDecalMaterialIndex;
        }

        if (failedTexFlagMask != 0u) {
            uint32_t meta = extracted.BindlessRecord.TextureIndices1AndMeta.z;
            const uint32_t sampler = meta & 0xFFu;
            const uint32_t mode = (meta >> 8u) & 0xFFu;
            const uint16_t flags = static_cast<uint16_t>(((meta >> 16u) & 0xFFFFu) & ~failedTexFlagMask);
            extracted.BindlessRecord.TextureIndices1AndMeta.z = RHI::PackBindlessMaterialMeta(
                static_cast<uint8_t>(sampler), static_cast<uint8_t>(mode), flags);
        }

        const auto matHandle = bindless.RegisterMaterialRecord(extracted.BindlessRecord);
        if (!matHandle.IsValid()) {
            const std::string failDiag = "DECAL_MAT_HEAP_FULL: failed allocating space9 GPUBindlessMaterialRecord";
            for (const auto& texH : candidate.TextureHandles) {
                if (texH.IsValid()) {
                    (void)bindless.UnregisterTextureDeferred(texH, m_LastSubmittedToken);
                }
            }
            candidate.TextureHandles.clear();
            candidate.TextureLeases.clear();

            uint32_t retainedIdx = kInvalidDecalMaterialIndex;
            if (retainPriorOnReloadFailure(failDiag, retainedIdx)) {
                return retainedIdx;
            }
            candidate.Eligible = false;
            candidate.Diagnostic = failDiag;
            outDiagnostic = candidate.Diagnostic;
            m_MaterialCache.insert_or_assign(decal.MaterialPath, std::move(candidate));
            return kInvalidDecalMaterialIndex;
        }

        uint32_t nextGen = 1u;
        if (existingIt != m_MaterialCache.end()) {
            if (existingIt->second.Eligible) {
                nextGen = std::max(1u, existingIt->second.MaterialGeneration + 1u);
            }
            RetireMaterialEntry(existingIt->second, m_LastSubmittedToken);
        }

        candidate.Eligible = true;
        candidate.MaterialHandle = matHandle;
        candidate.MaterialUVScale = extracted.Eligibility.Extracted.UVScale;
        candidate.MaterialUVOffset = extracted.Eligibility.Extracted.UVOffset;
        candidate.MaterialGeneration = nextGen;
        outMatUVScale = candidate.MaterialUVScale;
        outMatUVOffset = candidate.MaterialUVOffset;
        outMatGeneration = candidate.MaterialGeneration;
        outDiagnostic = candidate.Diagnostic;
        m_MaterialCache.insert_or_assign(decal.MaterialPath, std::move(candidate));
        return matHandle.Index;
    }

    void DecalBufferPass::SetClearCorrespondenceTarget(RHI::RHITexture* tex,
                                                       RenderGraph::Resource res,
                                                       uint32_t width,
                                                       uint32_t height,
                                                       uint32_t* dispatchCount) {
        if (tex && tex->IsValid() && tex->GetUAV() != nullptr && res != UINT32_MAX && width > 0u && height > 0u) {
            m_ClearCorrFrame = ClearCorrespondenceBinding{ tex, res, width, height, dispatchCount };
        } else {
            m_ClearCorrFrame.reset();
        }
    }

    void DecalBufferPass::ClearClearCorrespondenceTarget() {
        m_ClearCorrFrame.reset();
    }

    void DecalBufferPass::SetFrameInputs(DecalBufferFrameBinding binding) {
        m_Frame = std::move(binding);
        m_ActivePrepared = false;
        m_PreparedVolumes.clear();
        m_PreparedFadeParams.clear();
        m_ActiveDecalCount = 0u;
    }

    void DecalBufferPass::ClearFrameInputs() {
        m_Frame.reset();
        m_ActivePrepared = false;
        m_PreparedVolumes.clear();
        m_PreparedFadeParams.clear();
        m_ActiveDecalCount = 0u;
    }

    void DecalBufferPass::StampCompletion(RHI::RHICompletionToken token) {
        m_LastSubmittedToken = token;
        for (const size_t idx : m_PendingSlotIndices) {
            if (idx < m_Slots.size()) {
                m_Slots[idx].Completion = token;
            }
        }
        m_PendingSlotIndices.clear();
        HarvestCompletedTelemetry();
    }

    bool DecalBufferPass::ReadbackLastDispatchForTest(uint32_t width,
                                                      uint32_t height,
                                                      std::vector<uint32_t>& outTileCounts,
                                                      std::vector<uint32_t>& outTileIndices,
                                                      DecalOverflowTelemetry& outTelemetry) const {
        outTileCounts.clear();
        outTileIndices.clear();
        outTelemetry = {};
        if (!m_Initialized || !m_ComputeReady || m_LastRecordedSlot >= m_Slots.size()) {
            return false;
        }
        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) {
            return false;
        }
        const auto& slot = m_Slots[m_LastRecordedSlot];
        const uint32_t tilesX = std::max(1u, (width + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        const uint32_t tilesY = std::max(1u, (height + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        const uint32_t tileTotal = tilesX * tilesY;
        if (!slot.TileDecalCountsBuf.IsValid() || !slot.TileDecalIndicesBuf.IsValid() ||
            !slot.OverflowTelemetryBuf.IsValid() || slot.TileCapacity < tileTotal) {
            return false;
        }

        const uint64_t countsBytes = static_cast<uint64_t>(tileTotal) * sizeof(uint32_t);
        const uint64_t indicesBytes = static_cast<uint64_t>(tileTotal) * kMaxDecalsPerTile * sizeof(uint32_t);
        const uint64_t teleBytes = 16ull;

        auto makeRB = [](uint64_t sz, const char* name, RHI::RHIBuffer& rb) {
            RHI::RHIBufferDesc desc{};
            desc.Size = sz;
            desc.Usage = RHI::RHIBufferUsage::None;
            desc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            desc.DebugName = name;
            return rb.Init(desc);
        };
        RHI::RHIBuffer countsRB, indicesRB, teleRB;
        if (!makeRB(countsBytes, "DecalCountsRB", countsRB) ||
            !makeRB(indicesBytes, "DecalIndicesRB", indicesRB) ||
            !makeRB(teleBytes, "DecalTeleRB", teleRB)) {
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.TransitionBuffer(slot.TileDecalCountsBuf.GetNative(), RHI::RHIAccess::ShaderResourceRead, RHI::RHIAccess::CopySource);
        cmd.TransitionBuffer(slot.TileDecalIndicesBuf.GetNative(), RHI::RHIAccess::ShaderResourceRead, RHI::RHIAccess::CopySource);
        cmd.TransitionBuffer(slot.OverflowTelemetryBuf.GetNative(), RHI::RHIAccess::CopySource, RHI::RHIAccess::CopySource);
        cmd.CopyBuffer(*countsRB.GetNative(), 0ull, *slot.TileDecalCountsBuf.GetNative(), 0ull, countsBytes);
        cmd.CopyBuffer(*indicesRB.GetNative(), 0ull, *slot.TileDecalIndicesBuf.GetNative(), 0ull, indicesBytes);
        cmd.CopyBuffer(*teleRB.GetNative(), 0ull, *slot.OverflowTelemetryBuf.GetNative(), 0ull, teleBytes);
        cmd.TransitionBuffer(slot.TileDecalCountsBuf.GetNative(), RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceRead);
        cmd.TransitionBuffer(slot.TileDecalIndicesBuf.GetNative(), RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceRead);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        outTileCounts.resize(tileTotal);
        if (void* p = countsRB.Map()) {
            std::memcpy(outTileCounts.data(), p, countsBytes);
            countsRB.Unmap();
        } else {
            return false;
        }
        outTileIndices.resize(static_cast<size_t>(tileTotal) * kMaxDecalsPerTile);
        if (void* p = indicesRB.Map()) {
            std::memcpy(outTileIndices.data(), p, indicesBytes);
            indicesRB.Unmap();
        } else {
            return false;
        }
        uint32_t teleWords[4]{};
        if (void* p = teleRB.Map()) {
            std::memcpy(teleWords, p, sizeof(teleWords));
            teleRB.Unmap();
        } else {
            return false;
        }

        outTelemetry.ActiveViewDecals = m_LatestTelemetry.ActiveViewDecals;
        outTelemetry.OmittedViewDecals = m_LatestTelemetry.OmittedViewDecals;
        outTelemetry.TileOverflowCount = teleWords[0];
        outTelemetry.MaxTileDecalOccupancy = teleWords[1];
        return true;
    }

} // namespace Kite::Passes
