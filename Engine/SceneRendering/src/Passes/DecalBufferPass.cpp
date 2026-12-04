#include "DecalBufferPass.hpp"
#include "PassShaderUtils.hpp"
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIMaterial.hpp>

#include <algorithm>
#include <array>
#include <cstring>

namespace Kite::Passes {

    namespace {
        uint32_t HashDecalCorrespondenceSeed(const RenderDecalVolume& d, uint32_t fallbackIdx) {
            const uint64_t stableUuid = static_cast<uint64_t>(d.StableUUID);
            uint64_t h = (stableUuid != 0ull)
                ? stableUuid
                : (static_cast<uint64_t>(d.EntityID) | (static_cast<uint64_t>(fallbackIdx + 1u) << 32u));
            h ^= (h >> 33u);
            h *= 0xff51afd7ed558ccduLL;
            h ^= (h >> 33u);
            h *= 0xc4ceb9fe1a85ec53uLL;
            h ^= (h >> 33u);
            const uint32_t out = static_cast<uint32_t>(h ^ (h >> 32u));
            return out != 0u ? out : 1u;
        }
    } // namespace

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

            std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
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
                m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube + 64u,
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

    // -------------------------------------------------------------------------
    // TileCullStagePass
    // -------------------------------------------------------------------------
    RenderPassResult DecalBufferPass::TileCullStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner.m_Frame.has_value() || !m_Owner.m_Frame->Enabled ||
            m_Owner.m_Frame->ActiveDecalIndices.empty() || !m_Owner.m_Frame->World || !m_Owner.m_Frame->Camera) {
            return { RenderPassStatus::Disabled, "DecalTileCull: disabled or zero active decals" };
        }
        if (!m_Owner.m_Initialized || !m_Owner.m_ComputeReady || !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "DecalTileCull: compute decal pipeline unavailable" };
        }
        const auto& f = *m_Owner.m_Frame;
        if (!f.SceneDepthTex || !f.SceneDepthTex->IsValid() || !f.SceneDepthTex->GetSRV() ||
            !f.Stage1GeomNormalTex || !f.Stage1GeomNormalTex->IsValid() || !f.Stage1GeomNormalTex->GetSRV() ||
            !f.Stage1LayerMaskTex || !f.Stage1LayerMaskTex->IsValid() || !f.Stage1LayerMaskTex->GetSRV() ||
            !f.DBufferBaseColorTex || !f.DBufferBaseColorTex->IsValid() || !f.DBufferBaseColorTex->GetUAV() ||
            !f.DBufferNormalTex || !f.DBufferNormalTex->IsValid() || !f.DBufferNormalTex->GetUAV() ||
            !f.DBufferRoughMetalTex || !f.DBufferRoughMetalTex->IsValid() || !f.DBufferRoughMetalTex->GetUAV() ||
            !f.CorrespondenceHashTex || !f.CorrespondenceHashTex->IsValid() || !f.CorrespondenceHashTex->GetUAV()) {
            return RenderPassResult::Failed("DecalTileCull: missing Stage 1 inputs or Stage 2 DBuffer targets");
        }

        const uint32_t w = std::max(1u, f.Width);
        const uint32_t h = std::max(1u, f.Height);
        m_Owner.m_TileCountX = std::max(1u, (w + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        m_Owner.m_TileCountY = std::max(1u, (h + kDecalTileSizePx - 1u) / kDecalTileSizePx);
        const uint32_t totalTiles = m_Owner.m_TileCountX * m_Owner.m_TileCountY;

        if (!m_Owner.AcquireActiveSlot(totalTiles)) {
            return RenderPassResult::Failed("DecalTileCull: failed acquiring slot resources");
        }

        // Order active view decals by ascending retention priority so DecalTileCullCS's
        // highest-index bitmap filter deterministically retains the top 32 highest-priority decals.
        struct OrderedDecalCandidate {
            uint32_t SrcIdx = 0u;
            int32_t PriorityRank = 0;
            float DistanceSq = 0.0f;
            uint32_t StableKey = 0u;
        };
        const glm::vec3 camPos = f.Camera->GetPosition();
        std::vector<OrderedDecalCandidate> orderedCandidates;
        orderedCandidates.reserve(f.ActiveDecalIndices.size());
        for (const uint32_t srcIdx : f.ActiveDecalIndices) {
            if (srcIdx >= f.World->Decals.size()) {
                continue;
            }
            const RenderDecalVolume& d = f.World->Decals[srcIdx];
            if (!d.AffectStaticMeshes && !d.AffectSkeletalMeshes) {
                continue;
            }
            const glm::vec3 diff = d.BoundsCenter - camPos;
            const uint32_t stableKey = d.StableUUID != 0
                ? static_cast<uint32_t>((d.StableUUID ^ (d.StableUUID >> 32)) & 0xFFFFFFFFu)
                : (d.EntityID != 0 ? d.EntityID : srcIdx);
            const int32_t priorityRank = ComputeEffectiveDecalSortOrder(d.Priority, d.SortOrder);
            orderedCandidates.push_back({ srcIdx, priorityRank, glm::dot(diff, diff), stableKey });
        }
        std::sort(orderedCandidates.begin(), orderedCandidates.end(),
            [](const OrderedDecalCandidate& a, const OrderedDecalCandidate& b) {
                if (a.PriorityRank != b.PriorityRank) return a.PriorityRank < b.PriorityRank;
                if (a.DistanceSq != b.DistanceSq) return a.DistanceSq > b.DistanceSq;
                if (a.StableKey != b.StableKey) return a.StableKey > b.StableKey;
                return a.SrcIdx > b.SrcIdx;
            });

        // Resolve decal materials and build CPU staging arrays before Declare() so space9 textures enter RenderGraph cleanly.
        m_Owner.m_PreparedVolumes.clear();
        m_Owner.m_PreparedFadeParams.clear();
        const uint32_t cap = std::min<uint32_t>(static_cast<uint32_t>(orderedCandidates.size()), kMaxDecalsPerView);
        m_Owner.m_PreparedVolumes.reserve(cap);
        m_Owner.m_PreparedFadeParams.reserve(cap);

        for (uint32_t i = 0u; i < cap; ++i) {
            const uint32_t srcIdx = orderedCandidates[i].SrcIdx;
            const RenderDecalVolume& d = f.World->Decals[srcIdx];

            glm::vec2 matUVScale{ 1.0f, 1.0f };
            glm::vec2 matUVOffset{ 0.0f, 0.0f };
            uint32_t matGen = 0u;
            std::string matDiag;
            const uint32_t matIdx = m_Owner.ResolveDecalMaterialIndex(d, matUVScale, matUVOffset, matGen, matDiag);
            if (!matDiag.empty() && m_Owner.m_ReportedDiagnostics.insert(matDiag).second) {
                if (f.Diagnostics) {
                    f.Diagnostics->AddFallback(matDiag);
                } else {
                    context.View->Diagnostics().AddFallback(matDiag);
                }
            }

            // WorldToLocalRow0..3 store transposed columns = matrix rows matching dot(Row, worldPos) in HLSL.
            const glm::mat4 w2lT = glm::transpose(d.WorldToLocal);
            GPUDecalVolume gpu{};
            gpu.WorldToLocalRow0 = w2lT[0];
            gpu.WorldToLocalRow1 = w2lT[1];
            gpu.WorldToLocalRow2 = w2lT[2];
            gpu.WorldToLocalRow3 = w2lT[3];
            gpu.BoundsSphere = glm::vec4(d.BoundsCenter, d.BoundsRadius);
            gpu.AlbedoTintAndOpacity = glm::vec4(
                d.TintColor.r, d.TintColor.g, d.TintColor.b,
                std::clamp(d.Opacity * d.TintColor.a, 0.0f, 1.0f));
            gpu.MaterialAndFadeParams = glm::vec4(
                std::clamp(d.RoughnessOverride, 0.04f, 1.0f),
                std::clamp(d.MetallicOverride, 0.0f, 1.0f),
                std::max(d.NormalStrength, 0.0f),
                std::clamp(d.AngleFadeEnd, 0.0f, 1.0f));
            gpu.TextureHandlesAndFlags = glm::uvec4(
                matIdx,
                (matIdx != kInvalidDecalMaterialIndex) ? std::max(1u, matGen) : 0u,
                kInvalidDecalMaterialIndex,
                PackDecalGPUFlags(
                    d.ChannelMask,
                    d.NormalBlendMode,
                    ComputeEffectiveDecalSortOrder(d.Priority, d.SortOrder),
                    d.AffectStaticMeshes,
                    d.AffectSkeletalMeshes,
                    d.OverrideRoughness,
                    d.OverrideMetallic));
            gpu.MaskAndCorrespondence = glm::uvec4(
                d.LayerMask,
                HashDecalCorrespondenceSeed(d, orderedCandidates[i].StableKey),
                matIdx,
                d.EntityID);
            gpu.UVScaleOffset = glm::vec4(
                matUVScale.x * d.UVScale.x,
                matUVScale.y * d.UVScale.y,
                matUVOffset.x + d.UVOffset.x,
                matUVOffset.y + d.UVOffset.y);

            m_Owner.m_PreparedVolumes.push_back(gpu);
            m_Owner.m_PreparedFadeParams.emplace_back(
                std::clamp(d.AngleFadeStart, 0.0f, 1.0f),
                std::clamp(d.AngleFadeEnd, 0.0f, 1.0f),
                std::max(d.FadeDistance, 0.0f),
                std::max(d.FadeRange, 0.0f));
        }

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            (void)bindless.FlushMaterialHeap();
        }

        m_Owner.m_ActiveDecalCount = static_cast<uint32_t>(m_Owner.m_PreparedVolumes.size());
        m_Owner.m_LatestTelemetry.ActiveViewDecals = m_Owner.m_ActiveDecalCount;
        m_Owner.m_LatestTelemetry.OmittedViewDecals = f.OmittedViewDecalCount;

        m_Owner.m_PreparedConstants = {};
        m_Owner.m_PreparedConstants.InvViewProjection = f.InvViewProjectionZO;
        m_Owner.m_PreparedConstants.ViewProjection = f.ViewProjectionZO;
        m_Owner.m_PreparedConstants.CameraPosAndFade = glm::vec4(f.Camera->GetPosition(), 1.0f);
        m_Owner.m_PreparedConstants.ViewportAndTileParams = glm::vec4(
            static_cast<float>(w),
            static_cast<float>(h),
            1.0f / static_cast<float>(w),
            1.0f / static_cast<float>(h));
        m_Owner.m_PreparedConstants.TileGridAndCounts = glm::uvec4(
            m_Owner.m_TileCountX,
            m_Owner.m_TileCountY,
            m_Owner.m_ActiveDecalCount,
            0u);
        const glm::mat4& camView = f.Camera->GetViewMatrix();
        const glm::vec3 camForward(-camView[0][2], -camView[1][2], -camView[2][2]);
        m_Owner.m_PreparedConstants.ViewForwardAndBias = glm::vec4(camForward, 0.0005f);
        m_Owner.m_PreparedConstants.Reserved0 = glm::vec4(f.Jitter.x, f.Jitter.y, 0.0f, 0.0f);

        m_Owner.m_ActivePrepared = true;
        return {};
    }

    void DecalBufferPass::TileCullStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner.m_ActivePrepared || !m_Owner.m_Frame.has_value() || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return;
        }
        const auto& f = *m_Owner.m_Frame;
        const auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        graph.AddPass(GetName(), {
            { f.SceneDepthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read }
        });
        (void)graph.DeclareBuffer(GetName(), slot.PassConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        (void)graph.DeclareBuffer(GetName(), slot.DecalVolumesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalCountsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalIndicesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), slot.OverflowTelemetryBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
    }

    RenderPassResult DecalBufferPass::TileCullStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        if (!m_Owner.m_ActivePrepared || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return {};
        }
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        if (!slot.PassConstantsCB.UpdateData(&m_Owner.m_PreparedConstants, sizeof(DecalPassConstants))) {
            return RenderPassResult::Failed("DecalTileCull: failed updating DecalPassConstants CB");
        }
        if (!m_Owner.m_PreparedVolumes.empty()) {
            if (!slot.DecalVolumesBuf.UpdateData(
                    m_Owner.m_PreparedVolumes.data(),
                    m_Owner.m_PreparedVolumes.size() * sizeof(GPUDecalVolume)) ||
                !slot.DecalFadeParamsBuf.UpdateData(
                    m_Owner.m_PreparedFadeParams.data(),
                    m_Owner.m_PreparedFadeParams.size() * sizeof(glm::vec4))) {
                return RenderPassResult::Failed("DecalTileCull: failed uploading GPUDecalVolume buffers");
            }
        }
        const auto& f = *m_Owner.m_Frame;
        const std::vector<nri::Descriptor*> space2UAVs = {
            slot.TileDecalCountsBuf.GetUAV(),
            slot.TileDecalIndicesBuf.GetUAV(),
            slot.OverflowTelemetryBuf.GetUAV()
        };
        const std::vector<nri::Descriptor*> space2SRVs = { f.SceneDepthTex->GetSRV() };
        const std::vector<nri::Descriptor*> space8SRVs = { slot.DecalVolumesBuf.GetSRV() };
        if (!slot.Pool.UpdateBufferRange(slot.CullSpace2Set, 0u, 0u, space2UAVs) ||
            !slot.Pool.UpdateTextureRange(slot.CullSpace2Set, 1u, 0u, space2SRVs) ||
            !slot.Pool.UpdateBufferRange(slot.CullSpace8Set, 0u, 0u, space8SRVs)) {
            return RenderPassResult::Failed("DecalTileCull: failed updating descriptor sets");
        }
        return {};
    }

    RenderPassResult DecalBufferPass::TileCullStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner.m_ActivePrepared || !context.Commands || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return RenderPassResult::Failed("DecalTileCull: missing prepared inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("DecalTileCull: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        slot.InFlight = true;
        slot.Completion = {};
        if (std::find(m_Owner.m_PendingSlotIndices.begin(), m_Owner.m_PendingSlotIndices.end(), m_Owner.m_ActiveSlot) ==
            m_Owner.m_PendingSlotIndices.end()) {
            m_Owner.m_PendingSlotIndices.push_back(m_Owner.m_ActiveSlot);
        }

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.PassConstantsCB.AcquireLease());
        cmd.KeepAlive(slot.DecalVolumesBuf.AcquireLease());
        cmd.KeepAlive(slot.TileDecalCountsBuf.AcquireLease());
        cmd.KeepAlive(slot.TileDecalIndicesBuf.AcquireLease());
        cmd.KeepAlive(slot.OverflowTelemetryBuf.AcquireLease());

        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner.m_TileCullLayout);
        slot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.CullSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.CullSpace8Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, slot.PassConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // Zero atomic overflow telemetry counters cleanly in-pass via UAV clear compute shader.
        cmd.SetPipeline(m_Owner.m_ClearTelemetryPSO);
        cmd.Dispatch(1u, 1u, 1u);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });
        cmd.PipelineBarrier(uavBarrier);

        cmd.SetPipeline(m_Owner.m_TileCullPSO);
        cmd.Dispatch(m_Owner.m_TileCountX, m_Owner.m_TileCountY, 1u);

        if (m_Owner.m_Frame->DispatchCount) {
            ++(*m_Owner.m_Frame->DispatchCount);
        }
        return {};
    }

    void DecalBufferPass::TileCullStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // ProjectStagePass
    // -------------------------------------------------------------------------
    RenderPassResult DecalBufferPass::ProjectStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner.m_ActivePrepared || !m_Owner.m_Frame.has_value() || !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "DecalProject: disabled or DecalTileCull skipped" };
        }
        return {};
    }

    void DecalBufferPass::ProjectStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner.m_ActivePrepared || !m_Owner.m_Frame.has_value() || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return;
        }
        const auto& f = *m_Owner.m_Frame;
        const auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];

        graph.AddPass(GetName(), {
            { f.SceneDepthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.Stage1GeomNormalRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.Stage1LayerMaskRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.DBufferBaseColorRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve },
            { f.DBufferNormalRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve },
            { f.DBufferRoughMetalRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve },
            { f.CorrespondenceHashRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve }
        }, { "DecalTileCull" });

        (void)graph.DeclareBuffer(GetName(), slot.PassConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        (void)graph.DeclareBuffer(GetName(), slot.DecalVolumesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), slot.DecalFadeParamsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalCountsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.TileDecalIndicesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.OverflowTelemetryBuf.AcquireLease(), RHI::RHIAccess::CopySource, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.OverflowTelemetryReadbackBuf.AcquireLease(), RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false);
        (void)graph.DeclareRead(GetName(), m_Owner.m_FallbackFloatTex.GetSRV());
        if (auto black = RHI::RHIMaterial::GetDefaultBlackTexture(); black && black->IsValid()) {
            (void)graph.DeclareRead(GetName(), black->GetSRV());
        }
        if (auto white = RHI::RHIMaterial::GetDefaultWhiteTexture(); white && white->IsValid()) {
            (void)graph.DeclareRead(GetName(), white->GetSRV());
        }
        if (auto flatNrm = RHI::RHIMaterial::GetDefaultFlatNormalTexture(); flatNrm && flatNrm->IsValid()) {
            (void)graph.DeclareRead(GetName(), flatNrm->GetSRV());
        }
        if (auto halfR = RHI::RHIMaterial::GetDefaultRoughnessTexture(); halfR && halfR->IsValid()) {
            (void)graph.DeclareRead(GetName(), halfR->GetSRV());
        }
        if (auto cubePref = RHI::RHIMaterial::GetDefaultPrefilterCubemap(); cubePref && cubePref->IsValid()) {
            (void)graph.DeclareRead(GetName(), cubePref->GetSRV());
        }
    }

    RenderPassResult DecalBufferPass::ProjectStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        if (!m_Owner.m_ActivePrepared || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return {};
        }
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        const auto& f = *m_Owner.m_Frame;

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            return RenderPassResult::Failed("DecalProject: RHIBindlessRegistry uninitialized");
        }
        if (!context.Graph) {
            return RenderPassResult::Failed("DecalProject: missing RenderGraph");
        }
        if (!context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
            return RenderPassResult::Failed("DecalProject: failed declaring bindless material heap");
        }
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
            !context.Graph->DeclareBuffer(GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
            return RenderPassResult::Failed("DecalProject: failed declaring bindless material graph param heap");
        }
        for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
            if (srv && !context.Graph->DeclareRead(GetName(), srv)) {
                return RenderPassResult::Failed("DecalProject: failed declaring bindless texture read");
            }
        }

        const std::vector<nri::Descriptor*> space2UAVs = {
            f.DBufferBaseColorTex->GetUAV(),
            f.DBufferNormalTex->GetUAV(),
            f.DBufferRoughMetalTex->GetUAV(),
            f.CorrespondenceHashTex->GetUAV()
        };
        const std::vector<nri::Descriptor*> space2SRVs = {
            f.SceneDepthTex->GetSRV(),
            f.Stage1GeomNormalTex->GetSRV(),
            f.Stage1LayerMaskTex->GetSRV(),
            m_Owner.m_FallbackFloatTex.GetSRV()
        };
        const std::vector<nri::Descriptor*> space8SRVs = {
            slot.DecalVolumesBuf.GetSRV(),
            slot.TileDecalCountsBuf.GetSRV(),
            slot.TileDecalIndicesBuf.GetSRV(),
            slot.DecalFadeParamsBuf.GetSRV()
        };

        if (!slot.Pool.UpdateTextureRange(slot.ProjectSpace2Set, 0u, 0u, space2UAVs) ||
            !slot.Pool.UpdateTextureRange(slot.ProjectSpace2Set, 1u, 0u, space2SRVs) ||
            !slot.Pool.UpdateBufferRange(slot.ProjectSpace8Set, 0u, 0u, space8SRVs) ||
            !bindless.PopulateSpace9DescriptorSet(slot.Pool, slot.ProjectSpace9Set)) {
            return RenderPassResult::Failed("DecalProject: failed updating descriptor sets");
        }
        return {};
    }

    RenderPassResult DecalBufferPass::ProjectStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner.m_ActivePrepared || !context.Commands || m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size() || !m_Owner.m_Frame.has_value()) {
            return RenderPassResult::Failed("DecalProject: missing prepared inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("DecalProject: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.DecalFadeParamsBuf.AcquireLease());
        cmd.KeepAlive(slot.OverflowTelemetryReadbackBuf.AcquireLease());
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            cmd.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                cmd.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
            }
        }

        // Copy tile cull overflow telemetry into host readback for non-blocking next-frame diagnostics.
        cmd.CopyBuffer(*slot.OverflowTelemetryReadbackBuf.GetNative(), 0ull, *slot.OverflowTelemetryBuf.GetNative(), 0ull, 16ull);
        slot.HasSubmittedReadback = true;

        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner.m_ProjectLayout);
        slot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.ProjectSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.ProjectSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 2u, slot.ProjectSpace9Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, slot.PassConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner.m_ProjectPSO);
        cmd.Dispatch(m_Owner.m_TileCountX, m_Owner.m_TileCountY, 1u);
        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed(context.Graph && !context.Graph->GetError().empty()
                ? context.Graph->GetError()
                : "DecalProject: GPU command validation failed");
        }

        m_Owner.m_LastRecordedSlot = m_Owner.m_ActiveSlot;
        if (m_Owner.m_Frame->DispatchCount) {
            ++(*m_Owner.m_Frame->DispatchCount);
        }
        return {};
    }

    void DecalBufferPass::ProjectStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Owner.ClearFrameInputs();
    }

    // -------------------------------------------------------------------------
    // ClearCorrespondenceStagePass (1-frame 0u clear on >0 -> 0 decal transition)
    // -------------------------------------------------------------------------
    RenderPassResult DecalBufferPass::ClearCorrespondenceStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner.m_ClearCorrFrame.has_value() || !m_Owner.m_ClearCorrReady || !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "DecalCorrClear: not requested or compute unavailable" };
        }
        if (!m_Owner.AcquireActiveSlot(1u)) {
            return RenderPassResult::Failed("DecalCorrClear: failed acquiring slot resources");
        }
        return {};
    }

    void DecalBufferPass::ClearCorrespondenceStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner.m_ClearCorrFrame.has_value() || !m_Owner.m_ClearCorrReady ||
            m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return;
        }
        const auto& c = *m_Owner.m_ClearCorrFrame;
        const auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        graph.AddPass(GetName(), {
            { c.Res, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve }
        });
        (void)graph.DeclareBuffer(GetName(), slot.PassConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
    }

    RenderPassResult DecalBufferPass::ClearCorrespondenceStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        if (!m_Owner.m_ClearCorrFrame.has_value() || !m_Owner.m_ClearCorrReady ||
            m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return {};
        }
        const auto& c = *m_Owner.m_ClearCorrFrame;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        std::array<uint32_t, 64> sizeWords{};
        sizeWords[0] = c.Width;
        sizeWords[1] = c.Height;
        if (!slot.PassConstantsCB.UpdateData(sizeWords.data(), sizeof(sizeWords))) {
            return RenderPassResult::Failed("DecalCorrClear: failed updating ClearCorrConstants CB");
        }
        const std::vector<nri::Descriptor*> space2UAVs{ c.Tex->GetUAV() };
        if (!slot.ClearCorrSpace2Set ||
            !slot.Pool.UpdateTextureRange(slot.ClearCorrSpace2Set, 0u, 0u, space2UAVs)) {
            return RenderPassResult::Failed("DecalCorrClear: failed updating space2 UAV descriptor");
        }
        return {};
    }

    RenderPassResult DecalBufferPass::ClearCorrespondenceStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner.m_ClearCorrFrame.has_value() || !context.Commands ||
            m_Owner.m_ActiveSlot >= m_Owner.m_Slots.size()) {
            return RenderPassResult::Failed("DecalCorrClear: missing clear inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("DecalCorrClear: RenderGraph BeginPass failed");
        }
        const auto& c = *m_Owner.m_ClearCorrFrame;
        auto& cmd = *context.Commands;
        auto& slot = m_Owner.m_Slots[m_Owner.m_ActiveSlot];
        slot.InFlight = true;
        slot.Completion = {};
        if (std::find(m_Owner.m_PendingSlotIndices.begin(), m_Owner.m_PendingSlotIndices.end(), m_Owner.m_ActiveSlot) ==
            m_Owner.m_PendingSlotIndices.end()) {
            m_Owner.m_PendingSlotIndices.push_back(m_Owner.m_ActiveSlot);
        }

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.PassConstantsCB.AcquireLease());
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner.m_ClearCorrLayout);
        slot.Pool.Bind(cmd.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.ClearCorrSpace2Set, nri::BindPoint::COMPUTE);
        cmd.SetRootDescriptor(0u, slot.PassConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner.m_ClearCorrPSO);
        const uint32_t gx = (c.Width + kDecalTileSizePx - 1u) / kDecalTileSizePx;
        const uint32_t gy = (c.Height + kDecalTileSizePx - 1u) / kDecalTileSizePx;
        cmd.Dispatch(std::max(1u, gx), std::max(1u, gy), 1u);
        if (c.DispatchCount) {
            ++(*c.DispatchCount);
        }
        return {};
    }

    void DecalBufferPass::ClearCorrespondenceStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Owner.ClearClearCorrespondenceTarget();
    }

} // namespace Kite::Passes
