#include "VisibilityBufferPassInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    VisibilityBufferPass::VisibilityBufferPass() = default;

    VisibilityBufferPass::~VisibilityBufferPass() {
        Shutdown();
    }

    bool VisibilityBufferPass::IsValid() const {
        return m_Initialized &&
               m_RasterLayout.IsValid() &&
               m_MatEvalLayout.IsValid() &&
               m_MatEvalPSO != nullptr &&
               m_DeferredLightLayout.IsValid() &&
               m_DeferredLightPSO != nullptr &&
               m_DescriptorRing.IsValid() &&
               !m_Slots.empty();
    }

    bool VisibilityBufferPass::Init(const VisibilityBufferPassDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: RHI device unavailable.";
            return false;
        }

        m_Desc = desc;
        m_Desc.FrameSlotCount = std::clamp(m_Desc.FrameSlotCount, 1u, 8u);
        m_Desc.MaxDrawRecords = std::clamp(m_Desc.MaxDrawRecords, 64u, kVisBufferMaxDrawRecords);
        m_Desc.BinningTileCapacity = std::clamp(m_Desc.BinningTileCapacity, 64u, 262144u);

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxTextures2DArray = 16u;
            m_Space9Budget.MaxSamplers = RHI::kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }

        if (!CreateFallbackResources() || !CreatePipelineLayouts() || !CompileShaders() || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        m_PreparedFrame = false;
        m_PreparedBinning = false;
        m_PreparedDeferredBinning = false;
        m_HasResolvedDeferredTileTelemetry = false;
        m_LastResolvedDeferredTileTelemetry = {};
        m_Diagnostic.clear();

        if (m_Desc.EnableMaterialBinning && !EnsureBinnedResolveInitialized()) {
            Shutdown();
            return false;
        }
        (void)EnsureDeferredTileBinningInitialized();
        return true;
    }

    void VisibilityBufferPass::Shutdown() {
        m_PreparedFrame = false;
        m_PreparedBinning = false;
        m_PreparedDeferredBinning = false;
        m_HasResolvedDeferredTileTelemetry = false;
        m_PreparedRecordCount = 0u;
        m_PreparedBinTileCapacity = 0u;
        m_PreparedBinModeFlags = 0u;
        m_PreparedDeferredTileCapacity = 0u;
        m_LastResolvedDeferredTileTelemetry = {};
        m_MeshRasterAvailable = false;
        m_CutoutRasterAvailable = false;
        m_CutoutMeshRasterAvailable = false;
        m_WaveClearAvailable = false;
        m_BinningAvailable = false;
        m_DeferredBinningAvailable = false;
        m_MeshRasterDiagnostic.clear();
        m_BinningDiagnostic.clear();
        m_DeferredBinningDiagnostic.clear();
        m_ActiveInstancesLease.Reset();
        m_ActiveDrawRecordsLease.Reset();
        m_ActiveMeshArenaLease.Reset();
        m_ActiveMeshDeformedArenaLease.Reset();
        m_ActiveMeshVGPagePoolLease.Reset();
        m_ActiveMeshClustersLease.Reset();
        m_ActiveMeshTaskArgLease.Reset();
        for (auto& l : m_ActiveMeshVariantArgLeases) l.Reset();
        for (auto& l : m_ActiveMeshVariantVisibleIndicesLeases) l.Reset();
        for (auto& l : m_ActiveCutoutMeshVariantArgLeases) l.Reset();
        for (auto& l : m_ActiveCutoutMeshVariantVisibleIndicesLeases) l.Reset();
        for (auto& l : m_ActiveWPOMeshVariantArgLeases) l.Reset();
        for (auto& l : m_ActiveWPOMeshVariantVisibleIndicesLeases) l.Reset();
        m_ActiveTimeParams = glm::vec4(0.0f);
        m_ActiveInstancesSRV = nullptr;

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_RasterPSOs.clear();
        m_CutoutRasterPSOs.clear();
        m_MeshRasterPSOs.clear();
        m_CutoutMeshRasterPSOs.clear();
        m_WPORasterPSOs.clear();
        m_WPOMeshRasterPSOs.clear();
        m_MatGraphPSOs.clear();
        m_Stage1ExtractWPOPSOs.clear();
        m_MatEvalPSO = nullptr;
        m_DeferredLightPSO = nullptr;
        m_DeferredLightSimplePSO = nullptr;
        m_DeferredLightExtendedPSO = nullptr;
        m_Stage1ExtractPSO = nullptr;
        m_WaveClearPSO = nullptr;
        m_BinClearPSO = nullptr;
        m_BinClassifyPSO = nullptr;
        m_BinFinalizePSO = nullptr;
        m_DefBinClearPSO = nullptr;
        m_DefBinClassifyPSO = nullptr;
        m_DefBinFinalizePSO = nullptr;
        m_BinnedMatEvalPSOs.fill(nullptr);
        m_RasterVSDirect = {};
        m_RasterVSIndirect = {};
        m_RasterPS = {};
        m_CutoutRasterVSDirect = {};
        m_CutoutRasterVSIndirect = {};
        m_CutoutRasterPS = {};
        m_MeshRasterTS = {};
        m_MeshRasterMS = {};
        m_MeshRasterPS = {};
        m_CutoutMeshRasterTS = {};
        m_CutoutMeshRasterMS = {};
        m_CutoutMeshRasterPS = {};
        m_MatEvalCS = {};
        m_DeferredLightCS = {};
        m_DeferredLightSimpleCS = {};
        m_DeferredLightExtendedCS = {};
        m_Stage1ExtractCS = {};
        m_WaveClearCS = {};
        m_BinClearCS = {};
        m_BinClassifyCS = {};
        m_BinFinalizeCS = {};
        m_DefBinClearCS = {};
        m_DefBinClassifyCS = {};
        m_DefBinFinalizeCS = {};
        for (auto& cs : m_BinnedMatEvalCS) {
            cs = {};
        }
        m_RasterLayout.Shutdown();
        m_CutoutRasterLayout.Shutdown();
        m_MeshRasterLayout.Shutdown();
        m_CutoutMeshRasterLayout.Shutdown();
        m_MatEvalLayout.Shutdown();
        m_DeferredLightLayout.Shutdown();
        m_DeferredTileClassifyLayout.Shutdown();
        m_Stage1ExtractLayout.Shutdown();
        m_Stage1ExtractWPOLayout.Shutdown();
        m_BinningLayout.Shutdown();
        m_WaveClearLayout.Shutdown();

        m_FallbackSceneCB.Shutdown();
        m_FallbackLightCB.Shutdown();
        m_FallbackCascadeCB.Shutdown();
        m_FallbackLocalShadowCB.Shutdown();
        m_FallbackProbeCB.Shutdown();
        m_FallbackFroxelCB.Shutdown();
        m_FallbackDDGICB.Shutdown();
        m_FallbackVSMCB.Shutdown();
        m_FallbackZeroUIntBuf.Shutdown();
        m_FallbackFoliageMetaBuf.Shutdown();
        m_FallbackMeshArgBuf.Shutdown();
        m_FallbackFloatUAV.Shutdown();
        m_FallbackUIntSRV.Shutdown();
        m_FallbackUIntUAV.Shutdown();
        m_FallbackDepthSRV.Shutdown();
        m_FallbackLinearSampler.Shutdown();

        m_Initialized = false;
        m_DeviceEpoch = 0ull;
    }

    bool VisibilityBufferPass::CreateFallbackResources() {
        constexpr uint32_t kFallbackCBSize = 4096u;
        constexpr uint32_t kFallbackStructuredCount = 64u;
        constexpr uint32_t kFallbackStructuredStride = 256u;
        std::vector<uint8_t> zeros(
            std::max<size_t>(kFallbackCBSize, static_cast<size_t>(kFallbackStructuredCount) * kFallbackStructuredStride),
            0u);
        auto makeCB = [&](RHI::RHIBuffer& buf, const char* name) {
            return buf.Init(RHI::RHIBufferDesc::Constant(kFallbackCBSize, RHI::RHIMemoryLocation::HostUpload, name), zeros.data());
        };
        const GPUFoliageInstanceMeta dummyFoliageMeta{};
        if (!makeCB(m_FallbackSceneCB, "VisFallbackSceneCB") ||
            !makeCB(m_FallbackLightCB, "VisFallbackLightCB") ||
            !makeCB(m_FallbackCascadeCB, "VisFallbackCascadeCB") ||
            !makeCB(m_FallbackLocalShadowCB, "VisFallbackLocalShadowCB") ||
            !makeCB(m_FallbackProbeCB, "VisFallbackProbeCB") ||
            !makeCB(m_FallbackFroxelCB, "VisFallbackFroxelCB") ||
            !makeCB(m_FallbackDDGICB, "VisFallbackDDGICB") ||
            !makeCB(m_FallbackVSMCB, "VisFallbackVSMCB") ||
            !m_FallbackZeroUIntBuf.Init(RHI::RHIBufferDesc::Structured(
                kFallbackStructuredCount, kFallbackStructuredStride, false, RHI::RHIMemoryLocation::HostUpload, "VisFallbackStructured"), zeros.data()) ||
            !m_FallbackFoliageMetaBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUFoliageInstanceMeta), false, RHI::RHIMemoryLocation::HostUpload, "VisFallbackFoliageMeta"), &dummyFoliageMeta) ||
            !m_FallbackMeshArgBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUMeshTaskArg), false, RHI::RHIMemoryLocation::HostUpload, "VisFallbackMeshArg"), zeros.data())) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating fallback constant/structured buffers.";
            return false;
        }

        RHI::RHITextureDesc floatUAVDesc = RHI::RHITextureDesc::StorageTexture2D(
            1u, 1u, RHI::RHITextureFormat::RGBA16_FLOAT, "VisFallbackFloatUAV");

        RHI::RHITextureDesc uintUAVDesc = RHI::RHITextureDesc::StorageTexture2D(
            1u, 1u, RHI::RHITextureFormat::R32_UINT, "VisFallbackUIntUAV");

        RHI::RHITextureDesc uintSRVDesc{};
        uintSRVDesc.Width = 1u;
        uintSRVDesc.Height = 1u;
        uintSRVDesc.Format = RHI::RHITextureFormat::R32_UINT;
        uintSRVDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
        uintSRVDesc.DebugName = "VisFallbackUIntSRV";

        RHI::RHITextureDesc depthSRVDesc{};
        depthSRVDesc.Width = 1u;
        depthSRVDesc.Height = 1u;
        depthSRVDesc.Format = RHI::RHITextureFormat::D32_FLOAT;
        depthSRVDesc.Usage = RHI::RHITextureUsage::DepthStencil | RHI::RHITextureUsage::ShaderResource;
        depthSRVDesc.DebugName = "VisFallbackDepthSRV";

        if (!m_FallbackFloatUAV.Init(floatUAVDesc) ||
            !m_FallbackUIntUAV.Init(uintUAVDesc) ||
            !m_FallbackUIntSRV.Init(uintSRVDesc) ||
            !m_FallbackDepthSRV.Init(depthSRVDesc)) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating fallback textures.";
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed starting fallback transition cmd.";
            return false;
        }
        cmd.TransitionTexture(m_FallbackFloatUAV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
        cmd.TransitionTexture(m_FallbackUIntUAV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
        cmd.TransitionTexture(m_FallbackDepthSRV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed submitting fallback texture transitions.";
            return false;
        }

        uint32_t zeroHash = 0u;
        nri::TextureSubresourceUploadDesc uintSub{};
        uintSub.slices = &zeroHash;
        uintSub.sliceNum = 1u;
        uintSub.rowPitch = sizeof(uint32_t);
        uintSub.slicePitch = sizeof(uint32_t);
        nri::TextureUploadDesc uintUpload{};
        uintUpload.subresources = &uintSub;
        uintUpload.texture = m_FallbackUIntSRV.GetNative();
        uintUpload.planes = nri::PlaneBits::COLOR;
        uintUpload.after.access = nri::AccessBits::SHADER_RESOURCE;
        uintUpload.after.layout = nri::Layout::SHADER_RESOURCE;
        uintUpload.after.stages = nri::StageBits::COMPUTE_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (RHI::RHIDevice::Get().UploadData(&uintUpload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed uploading fallback R32_UINT zero texture.";
            return false;
        }

        if (!m_FallbackLinearSampler.Init(RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge))) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating fallback linear sampler.";
            return false;
        }

        return RHI::RHIMaterial::GetDefaultWhiteTexture() &&
               RHI::RHIMaterial::GetDefaultBlackTexture() &&
               RHI::RHIMaterial::GetDefaultTransparentBlackTexture() &&
               RHI::RHIMaterial::GetDefaultIrradianceCubemap() &&
               RHI::RHIMaterial::GetDefaultPrefilterCubemap() &&
               RHI::RHIMaterial::GetDefaultBRDFLUT() &&
               RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
    }

    bool VisibilityBufferPass::CreatePipelineLayouts() {
        // 1. Visibility Raster Graphics Layout (space0 + space8)
        {
            const nri::StageBits rasterStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            nri::RootConstantDesc rootConst{ 0u, 16u, rasterStages };
            nri::RootDescriptorDesc rootCamCB{ 1u, nri::DescriptorType::CONSTANT_BUFFER, rasterStages };
            nri::DescriptorRangeDesc space8Range{ 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, rasterStages, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc space8Set{ 8u, &space8Range, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootConst;
            pl.rootConstantNum = 1u;
            pl.rootDescriptors = &rootCamCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &space8Set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = rasterStages;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = rasterStages;
            autoCheck.RootConstants.push_back(rootConst);
            autoCheck.RootDescriptors.push_back(rootCamCB);
            RHI::RHIAutoPipelineLayout::DescriptorSetStorage s8{};
            s8.RegisterSpace = 8u;
            s8.Ranges.push_back(space8Range);
            autoCheck.DescriptorSets.push_back(std::move(s8));
            m_RasterValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityRasterIndexed);
            if (!m_RasterValidation.Valid) {
                m_Diagnostic = "VIS_RASTER_LAYOUT_INVALID: " + m_RasterValidation.Diagnostic;
                return false;
            }
            if (!m_RasterLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating raster pipeline layout.";
                return false;
            }

            // 1a-cutout/wpo. Programmable Visibility Raster Graphics Layout (space0 + space8 + space9 VS/PS)
            if (m_Space9Budget.Supported) {
                std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
                RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(
                    m_Space9Budget, s9Ranges, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER);
                nri::DescriptorSetDesc cutoutSets[2]{};
                cutoutSets[0] = { 8u, &space8Range, 1u };
                cutoutSets[1] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

                nri::RootDescriptorDesc rootWindCB{ 12u, nri::DescriptorType::CONSTANT_BUFFER, rasterStages };
                nri::RootDescriptorDesc cutoutRootCBs[2] = { rootCamCB, rootWindCB };

                nri::PipelineLayoutDesc cpl{};
                cpl.rootRegisterSpace = 0u;
                cpl.rootConstants = &rootConst;
                cpl.rootConstantNum = 1u;
                cpl.rootDescriptors = cutoutRootCBs;
                cpl.rootDescriptorNum = 2u;
                cpl.descriptorSets = cutoutSets;
                cpl.descriptorSetNum = 2u;
                cpl.shaderStages = rasterStages;

                RHI::RHIAutoPipelineLayout cAutoCheck = autoCheck;
                cAutoCheck.RootDescriptors.push_back(rootWindCB);
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage s9{};
                s9.RegisterSpace = 9u;
                s9.Ranges.assign(s9Ranges.begin(), s9Ranges.end());
                cAutoCheck.DescriptorSets.push_back(std::move(s9));
                const auto cutoutVal = ValidateM23PipelineRootSignature(cAutoCheck, M23PipelineFamily::VisibilityRasterIndexed);
                if (!cutoutVal.Valid || !m_CutoutRasterLayout.Init(cpl)) {
                    m_Diagnostic = cutoutVal.Valid
                        ? "VIS_BUFFER_PASS_INIT: failed creating cutout raster pipeline layout."
                        : ("VIS_CUTOUT_RASTER_LAYOUT_INVALID: " + cutoutVal.Diagnostic);
                    return false;
                }
            }
        }

        // 1b. Optional Task/Mesh Visibility Raster Graphics Layout (space0 + space8)
        m_MeshRasterValidation = {};
        m_MeshRasterDiagnostic.clear();
        if (RHI::RHIDevice::Get().GetCapabilities().SupportsMeshShaderInterface) {
            const nri::StageBits meshStages =
                nri::StageBits::TASK_SHADER | nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
            nri::RootConstantDesc rootConst{ 0u, 16u, meshStages };
            nri::RootDescriptorDesc rootCamCB{ 1u, nri::DescriptorType::CONSTANT_BUFFER, meshStages };
            nri::DescriptorRangeDesc space8Range{ 0u, 7u, nri::DescriptorType::STRUCTURED_BUFFER, meshStages, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc space8Set{ 8u, &space8Range, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootConst;
            pl.rootConstantNum = 1u;
            pl.rootDescriptors = &rootCamCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &space8Set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = meshStages;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = meshStages;
            autoCheck.RootConstants.push_back(rootConst);
            autoCheck.RootDescriptors.push_back(rootCamCB);
            RHI::RHIAutoPipelineLayout::DescriptorSetStorage s8{};
            s8.RegisterSpace = 8u;
            s8.Ranges.push_back(space8Range);
            autoCheck.DescriptorSets.push_back(std::move(s8));
            m_MeshRasterValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityRasterMeshShader);
            if (!m_MeshRasterValidation.Valid) {
                m_MeshRasterDiagnostic = "VIS_MESH_RASTER_LAYOUT_INVALID: " + m_MeshRasterValidation.Diagnostic;
            } else if (!m_MeshRasterLayout.Init(pl)) {
                m_MeshRasterDiagnostic = "VIS_MESH_RASTER_LAYOUT_INIT_FAILED: failed creating mesh raster pipeline layout.";
            } else if (m_Space9Budget.Supported) {
                std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
                RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(
                    m_Space9Budget, s9Ranges, nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER);
                nri::DescriptorSetDesc cutoutMeshSets[2]{};
                cutoutMeshSets[0] = { 8u, &space8Range, 1u };
                cutoutMeshSets[1] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

                nri::RootDescriptorDesc rootMeshWindCB{ 12u, nri::DescriptorType::CONSTANT_BUFFER, meshStages };
                nri::RootDescriptorDesc cutoutMeshRootCBs[2] = { rootCamCB, rootMeshWindCB };

                nri::PipelineLayoutDesc cmpl{};
                cmpl.rootRegisterSpace = 0u;
                cmpl.rootConstants = &rootConst;
                cmpl.rootConstantNum = 1u;
                cmpl.rootDescriptors = cutoutMeshRootCBs;
                cmpl.rootDescriptorNum = 2u;
                cmpl.descriptorSets = cutoutMeshSets;
                cmpl.descriptorSetNum = 2u;
                cmpl.shaderStages = meshStages;

                RHI::RHIAutoPipelineLayout cmAutoCheck = autoCheck;
                cmAutoCheck.RootDescriptors.push_back(rootMeshWindCB);
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage s9{};
                s9.RegisterSpace = 9u;
                s9.Ranges.assign(s9Ranges.begin(), s9Ranges.end());
                cmAutoCheck.DescriptorSets.push_back(std::move(s9));
                const auto cmVal = ValidateM23PipelineRootSignature(cmAutoCheck, M23PipelineFamily::VisibilityRasterMeshShader);
                if (cmVal.Valid) {
                    (void)m_CutoutMeshRasterLayout.Init(cmpl);
                }
            }
        } else {
            m_MeshRasterDiagnostic = "MeshShaderInterface unavailable on active RHI device; using VisibilityIndexedIndirect.";
        }

        // 2. Two-Stage Visibility Resolve Compute Layouts (shared root/range definitions)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCBs[8]{};
            rootCBs[0] = { 0u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b0 VisResolveConstants
            rootCBs[1] = { 1u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b1 SceneConstants
            rootCBs[2] = { 2u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b2 MultiLightBuffer
            rootCBs[3] = { 4u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b4 CascadeReceiver
            rootCBs[4] = { 5u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b5 LocalShadowArrayBuffer
            rootCBs[5] = { 6u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b6 ReflectionProbeBuffer
            rootCBs[6] = { 7u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b7 FroxelFogBuffer
            rootCBs[7] = { 8u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b8 DDGIVolumeBuffer

            nri::RootSamplerDesc rootSamplers[4]{};
            rootSamplers[0] = { 0u, RHI::RHISamplerDesc::Anisotropic16x().ToNRIDesc(), cs };
            rootSamplers[1] = { 1u, RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge).ToNRIDesc(), cs };
            rootSamplers[2] = { 2u, RHI::RHISamplerDesc::ShadowPCF().ToNRIDesc(), cs };
            rootSamplers[3] = { 3u, RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge).ToNRIDesc(), cs };

            nri::RootConstantDesc rootBinPush{ 9u, sizeof(VisResolveBinPushConstants), cs };

            nri::DescriptorRangeDesc s3Range{ 1u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorRangeDesc s4Range{ 0u, 17u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::PARTIALLY_BOUND };
            nri::DescriptorRangeDesc s5Range{ 0u, 3u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s8Ranges[4]{};
            s8Ranges[0] = { 0u, 3u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[1] = { 3u, 5u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[2] = { 8u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::PARTIALLY_BOUND };
            s8Ranges[3] = { 9u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
            RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, cs);

            // 2a. Two-Stage Stage 1 Material Evaluate Compute Layout (14 Root DWORDs: space0 + space2,4,8,9)
            {
                nri::RootDescriptorDesc meCBs[3] = {
                    rootCBs[0],
                    rootCBs[1],
                    { 12u, nri::DescriptorType::CONSTANT_BUFFER, cs }
                };
                nri::DescriptorRangeDesc meS2Ranges[2]{};
                meS2Ranges[0] = { 0u, 8u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                meS2Ranges[1] = { 10u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

                nri::DescriptorSetDesc meSets[4]{};
                meSets[0] = { 2u, meS2Ranges, 2u };
                meSets[1] = { 4u, &s4Range, 1u };
                meSets[2] = { 8u, s8Ranges, 4u };
                meSets[3] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

                nri::PipelineLayoutDesc mePl{};
                mePl.rootRegisterSpace = 0u;
                mePl.rootConstants = &rootBinPush;
                mePl.rootConstantNum = 1u;
                mePl.rootDescriptors = meCBs;
                mePl.rootDescriptorNum = 3u;
                mePl.rootSamplers = rootSamplers;
                mePl.rootSamplerNum = 4u;
                mePl.descriptorSets = meSets;
                mePl.descriptorSetNum = 4u;
                mePl.shaderStages = cs;

                RHI::RHIAutoPipelineLayout meAuto;
                meAuto.ShaderStages = cs;
                meAuto.RootConstants.push_back(rootBinPush);
                meAuto.RootDescriptors.assign(meCBs, meCBs + 3u);
                meAuto.RootSamplers.assign(rootSamplers, rootSamplers + 4u);
                for (const auto& ds : meSets) {
                    RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                    storage.RegisterSpace = ds.registerSpace;
                    storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                    meAuto.DescriptorSets.push_back(std::move(storage));
                }
                m_MatEvalValidation = ValidateM23PipelineRootSignature(meAuto, M23PipelineFamily::VisibilityResolveCompute);
                if (!m_MatEvalValidation.Valid) {
                    m_Diagnostic = "VIS_MAT_EVAL_LAYOUT_INVALID: " + m_MatEvalValidation.Diagnostic;
                    return false;
                }
                if (!m_MatEvalLayout.Init(mePl)) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating VisMaterialEvaluate pipeline layout.";
                    return false;
                }
            }

            // 2a-2. Two-Stage Stage 2 Deferred Lighting Compute Layout (26 Root DWORDs: b9 push + space0 CBVs + space2,3,4,5,8,9)
            {
                nri::RootConstantDesc dlPush{ 9u, sizeof(VisDeferredLightPushConstants), cs };
                nri::DescriptorRangeDesc dlS2Ranges[6]{};
                dlS2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[1] = { 11u, 2u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[2] = { 1u, 10u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[3] = { 13u, 1u, nri::DescriptorType::CONSTANT_BUFFER, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[4] = { 14u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[5] = { 15u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

                nri::DescriptorRangeDesc dlS8Ranges[2]{};
                dlS8Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS8Ranges[1] = { 4u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

                nri::DescriptorSetDesc dlSets[6]{};
                dlSets[0] = { 2u, dlS2Ranges, 6u };
                dlSets[1] = { 3u, &s3Range, 1u };
                dlSets[2] = { 4u, &s4Range, 1u };
                dlSets[3] = { 5u, &s5Range, 1u };
                dlSets[4] = { 8u, dlS8Ranges, 2u };
                dlSets[5] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

                nri::PipelineLayoutDesc dlPl{};
                dlPl.rootRegisterSpace = 0u;
                dlPl.rootConstants = &dlPush;
                dlPl.rootConstantNum = 1u;
                dlPl.rootDescriptors = rootCBs;
                dlPl.rootDescriptorNum = 8u;
                dlPl.rootSamplers = rootSamplers;
                dlPl.rootSamplerNum = 4u;
                dlPl.descriptorSets = dlSets;
                dlPl.descriptorSetNum = 6u;
                dlPl.shaderStages = cs;

                RHI::RHIAutoPipelineLayout dlAuto;
                dlAuto.ShaderStages = cs;
                dlAuto.RootConstants.push_back(dlPush);
                dlAuto.RootDescriptors.assign(rootCBs, rootCBs + 8u);
                dlAuto.RootSamplers.assign(rootSamplers, rootSamplers + 4u);
                for (const auto& ds : dlSets) {
                    RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                    storage.RegisterSpace = ds.registerSpace;
                    storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                    dlAuto.DescriptorSets.push_back(std::move(storage));
                }
                m_DeferredLightValidation = ValidateM23PipelineRootSignature(dlAuto, M23PipelineFamily::VisibilityResolveCompute);
                if (!m_DeferredLightValidation.Valid) {
                    m_Diagnostic = "VIS_DEFERRED_LIGHT_LAYOUT_INVALID: " + m_DeferredLightValidation.Diagnostic;
                    return false;
                }
                if (!m_DeferredLightLayout.Init(dlPl)) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating VisDeferredLighting pipeline layout.";
                    return false;
                }
            }

            // 2a-3. M37B-A0.1: Deferred Lighting 8x8 Tile Classify Compute Layout (4 Root DWORDs: b0 + space2 + space8)
            {
                nri::RootDescriptorDesc dcRootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

                nri::DescriptorRangeDesc dcS2Ranges[4]{};
                dcS2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dcS2Ranges[1] = { 11u, 2u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dcS2Ranges[2] = { 5u, 3u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
                dcS2Ranges[3] = { 3u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };

                nri::DescriptorRangeDesc dcS8Ranges[2]{};
                dcS8Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dcS8Ranges[1] = { 4u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

                nri::DescriptorSetDesc dcSets[2]{};
                dcSets[0] = { 2u, dcS2Ranges, 4u };
                dcSets[1] = { 8u, dcS8Ranges, 2u };

                nri::PipelineLayoutDesc dcPl{};
                dcPl.rootRegisterSpace = 0u;
                dcPl.rootDescriptors = &dcRootCB;
                dcPl.rootDescriptorNum = 1u;
                dcPl.descriptorSets = dcSets;
                dcPl.descriptorSetNum = 2u;
                dcPl.shaderStages = cs;

                RHI::RHIAutoPipelineLayout dcAuto;
                dcAuto.ShaderStages = cs;
                dcAuto.RootDescriptors.push_back(dcRootCB);
                for (const auto& ds : dcSets) {
                    RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                    storage.RegisterSpace = ds.registerSpace;
                    storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                    dcAuto.DescriptorSets.push_back(std::move(storage));
                }
                m_DeferredTileClassifyValidation = ValidateM23PipelineRootSignature(dcAuto, M23PipelineFamily::VisibilityResolveCompute);
                if (!m_DeferredTileClassifyValidation.Valid) {
                    m_Diagnostic = "VIS_DEFERRED_CLASSIFY_LAYOUT_INVALID: " + m_DeferredTileClassifyValidation.Diagnostic;
                    return false;
                }
                if (!m_DeferredTileClassifyLayout.Init(dcPl)) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating VisDeferredTileClassify pipeline layout.";
                    return false;
                }
            }
        }

        // 2b. Material Binning Compute Layout (space0 root CB0 + sets 0..2 = space2,8,9)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

            nri::DescriptorRangeDesc s2Ranges[4]{};
            s2Ranges[0] = { 0u, 5u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[1] = { 5u, 3u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[2] = { 11u, 2u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[3] = { 8u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s8Ranges[2]{};
            s8Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[1] = { 1u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s9Range{ 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorSetDesc sets[3]{};
            sets[0] = { 2u, s2Ranges, 4u };
            sets[1] = { 8u, s8Ranges, 2u };
            sets[2] = { 9u, &s9Range, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 3u;
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.push_back(rootCB);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                storage.RegisterSpace = ds.registerSpace;
                storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(storage));
            }
            m_BinningValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityResolveCompute);
            if (!m_BinningValidation.Valid) {
                m_Diagnostic = "VIS_BINNING_LAYOUT_INVALID: " + m_BinningValidation.Diagnostic;
                return false;
            }
            if (!m_BinningLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating binning pipeline layout.";
                return false;
            }
        }

        // 2c. Wave Telemetry Clear Compute Layout (space2 u10)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::DescriptorRangeDesc s2Range{ 10u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc s2Set{ 2u, &s2Range, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.descriptorSets = &s2Set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;
            if (!m_WaveClearLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating wave clear pipeline layout.";
                return false;
            }
        }

        // 2d. Stage 1 Geometric Normal & Layer Mask Extract Compute Layout (4 Root DWORDs)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };
            nri::DescriptorRangeDesc s8Ranges[2]{};
            s8Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[1] = { 3u, 5u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorRangeDesc s2Range{ 0u, 2u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc sets[2]{};
            sets[0] = { 8u, s8Ranges, 2u };
            sets[1] = { 2u, &s2Range, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 2u;
            pl.shaderStages = cs;
            if (!m_Stage1ExtractLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating stage1 extract pipeline layout.";
                return false;
            }

            // 2e. Stage 1 WPO Extract Compute Layout (11 Root DWORDs: b9 push + b0 + b12 WindCB + space8/2/9)
            if (m_Space9Budget.Supported) {
                nri::RootConstantDesc wpoPush{ 9u, 16u, cs };
                nri::RootDescriptorDesc wpoCBs[2] = {
                    rootCB,
                    { 12u, nri::DescriptorType::CONSTANT_BUFFER, cs }
                };
                std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> wpoS9Ranges{};
                RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, wpoS9Ranges, cs);
                nri::DescriptorSetDesc wpoSets[3]{};
                wpoSets[0] = { 8u, s8Ranges, 2u };
                wpoSets[1] = { 2u, &s2Range, 1u };
                wpoSets[2] = { 9u, wpoS9Ranges.data(), static_cast<uint32_t>(wpoS9Ranges.size()) };

                nri::PipelineLayoutDesc wpoPl{};
                wpoPl.rootRegisterSpace = 0u;
                wpoPl.rootConstants = &wpoPush;
                wpoPl.rootConstantNum = 1u;
                wpoPl.rootDescriptors = wpoCBs;
                wpoPl.rootDescriptorNum = 2u;
                wpoPl.descriptorSets = wpoSets;
                wpoPl.descriptorSetNum = 3u;
                wpoPl.shaderStages = cs;
                (void)m_Stage1ExtractWPOLayout.Init(wpoPl);
            }
        }
        return true;
    }

    bool VisibilityBufferPass::CompileShaders() {
        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;
        const std::string cubeCapacityStr = std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube));

        RHI::LoadedShaderSource rasterSrc;
        RHI::LoadedShaderSource matEvalSrc;
        RHI::LoadedShaderSource deferredLightSrc;
        RHI::LoadedShaderSource stage1ExtractSrc;
        RHI::LoadedShaderSource meshShaderSrc;
        std::string loadErr;

        auto loadRequired = [&](const char* path, RHI::LoadedShaderSource& outSrc) -> bool {
            if (!RHI::RHIShaderLibrary::Get().LoadShader(path, outSrc, &loadErr)) {
                m_Diagnostic = std::string("VIS_BUFFER_SHADER_LOAD(") + path + "): " + loadErr;
                return false;
            }
            return true;
        };

        if (!loadRequired("VisBufferRaster.hlsl", rasterSrc) ||
            !loadRequired("VisMaterialEvaluate.hlsl", matEvalSrc) ||
            !loadRequired("VisDeferredLighting.hlsl", deferredLightSrc) ||
            !loadRequired("VisBufferStage1Extract.hlsl", stage1ExtractSrc)) {
            return false;
        }

        const bool wantMeshShaders = RHI::RHIDevice::Get().GetCapabilities().SupportsMeshShaderInterface && m_MeshRasterLayout.IsValid();
        bool meshSourceLoaded = false;
        std::string meshLoadErr;
        if (wantMeshShaders) {
            meshSourceLoaded = RHI::RHIShaderLibrary::Get().LoadShader("VisBufferMeshShader.hlsl", meshShaderSrc, &meshLoadErr);
        }

        struct CompileJob {
            RHI::RHIShaderCompileDesc Desc;
            std::string PathLabel;
        };
        std::vector<CompileJob> jobs;
        jobs.reserve(16);

        auto pushJob = [&](const RHI::LoadedShaderSource& src,
                           const char* pathLabel,
                           const char* entry,
                           RHI::RHIShaderStage stage,
                           const char* sm = "6_0",
                           std::span<const RHI::RHIShaderMacro> extraMacros = {}) -> size_t {
            CompileJob job{};
            job.PathLabel = pathLabel;
            job.Desc.Source = src.Source;
            job.Desc.SourcePath = src.VirtualPath;
            job.Desc.IncludeDirs = src.IncludeDirs;
            job.Desc.EntryPoint = entry;
            job.Desc.Stage = stage;
            job.Desc.Format = fmt;
            job.Desc.ShaderModel = sm;
            job.Desc.HLSLVersion = "2021";
            job.Desc.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCapacityStr });
            job.Desc.Macros.push_back({ "KITE_VIS_WAVE_FAST_PATH", hasWaveOps ? "1" : "0" });
            for (const auto& m : extraMacros) {
                job.Desc.Macros.push_back(m);
            }
            const size_t index = jobs.size();
            jobs.push_back(std::move(job));
            return index;
        };

        const size_t idxRasterVSDirect = pushJob(rasterSrc, "VisBufferRaster.hlsl", "VSMain", RHI::RHIShaderStage::Vertex);
        const size_t idxRasterVSIndirect = pushJob(rasterSrc, "VisBufferRaster.hlsl", "VSIndirectMain", RHI::RHIShaderStage::Vertex);
        const size_t idxRasterPS = pushJob(rasterSrc, "VisBufferRaster.hlsl", "PSMain", RHI::RHIShaderStage::Fragment);
        const size_t idxMatEvalCS = pushJob(matEvalSrc, "VisMaterialEvaluate.hlsl", "CSMain", RHI::RHIShaderStage::Compute);
        const size_t idxDeferredCS = pushJob(deferredLightSrc, "VisDeferredLighting.hlsl", "CSMain", RHI::RHIShaderStage::Compute);
        const RHI::RHIShaderMacro simpleFastMacro{ "KITE_VIS_SIMPLE_PBR_FAST_PATH", "1" };
        const std::array<RHI::RHIShaderMacro, 1> simpleFastMacros{ simpleFastMacro };
        const RHI::RHIShaderMacro extendedMacro{ "KITE_VIS_SIMPLE_PBR_FAST_PATH", "0" };
        const std::array<RHI::RHIShaderMacro, 1> extendedMacros{ extendedMacro };
        const size_t idxDeferredSimpleCS = pushJob(deferredLightSrc, "VisDeferredLighting.hlsl", "CSMainSimplePBR", RHI::RHIShaderStage::Compute, "6_0", simpleFastMacros);
        const size_t idxDeferredExtendedCS = pushJob(deferredLightSrc, "VisDeferredLighting.hlsl", "CSMainFullExtended", RHI::RHIShaderStage::Compute, "6_0", extendedMacros);
        const size_t idxStage1CS = pushJob(stage1ExtractSrc, "VisBufferStage1Extract.hlsl", "CSMain", RHI::RHIShaderStage::Compute);

        const RHI::RHIShaderMacro cutoutMacro{ "KITE_VIS_CUTOUT", "1" };
        const std::array<RHI::RHIShaderMacro, 1> cutoutMacros{ cutoutMacro };

        size_t idxCutoutVSDirect = SIZE_MAX, idxCutoutVSIndirect = SIZE_MAX, idxCutoutPS = SIZE_MAX;
        if (m_CutoutRasterLayout.IsValid()) {
            idxCutoutVSDirect = pushJob(rasterSrc, "VisBufferRaster.hlsl", "VSMain", RHI::RHIShaderStage::Vertex, "6_0", cutoutMacros);
            idxCutoutVSIndirect = pushJob(rasterSrc, "VisBufferRaster.hlsl", "VSIndirectMain", RHI::RHIShaderStage::Vertex, "6_0", cutoutMacros);
            idxCutoutPS = pushJob(rasterSrc, "VisBufferRaster.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, "6_0", cutoutMacros);
        }

        size_t idxMeshTS = SIZE_MAX, idxMeshMS = SIZE_MAX, idxMeshPS = SIZE_MAX;
        size_t idxCutoutMeshTS = SIZE_MAX, idxCutoutMeshMS = SIZE_MAX, idxCutoutMeshPS = SIZE_MAX;
        if (wantMeshShaders && meshSourceLoaded) {
            idxMeshTS = pushJob(meshShaderSrc, "VisBufferMeshShader.hlsl", "TSMain", RHI::RHIShaderStage::Task, "6_5");
            idxMeshMS = pushJob(meshShaderSrc, "VisBufferMeshShader.hlsl", "MSMain", RHI::RHIShaderStage::Mesh, "6_5");
            idxMeshPS = pushJob(meshShaderSrc, "VisBufferMeshShader.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, "6_5");
            if (m_CutoutMeshRasterLayout.IsValid()) {
                idxCutoutMeshTS = pushJob(meshShaderSrc, "VisBufferMeshShader.hlsl", "TSMain", RHI::RHIShaderStage::Task, "6_5", cutoutMacros);
                idxCutoutMeshMS = pushJob(meshShaderSrc, "VisBufferMeshShader.hlsl", "MSMain", RHI::RHIShaderStage::Mesh, "6_5", cutoutMacros);
                idxCutoutMeshPS = pushJob(meshShaderSrc, "VisBufferMeshShader.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, "6_5", cutoutMacros);
            }
        }

        std::vector<RHI::RHIShaderCompileResult> results(jobs.size());
        const bool useParallel = jobs.size() > 1 &&
                                 JobSystem::IsInitialized() &&
                                 JobSystem::IsValidSchedulerContext() &&
                                 JobSystem::GetTotalThreadCount() > 1;
        if (useParallel) {
            JobSystem::ParallelFor(static_cast<u32>(jobs.size()), [&](u32 i) {
                results[i] = compiler.Compile(jobs[i].Desc);
            }, 1u);
        } else {
            for (size_t i = 0; i < jobs.size(); ++i) {
                results[i] = compiler.Compile(jobs[i].Desc);
            }
        }

        auto assignRequired = [&](size_t idx, RHI::RHIShaderBytecode& out) -> bool {
            if (!results[idx].Success || !results[idx].Bytecode.IsValid()) {
                m_Diagnostic = "VIS_BUFFER_SHADER(" + jobs[idx].PathLabel + ":" + jobs[idx].Desc.EntryPoint + "): " + results[idx].ErrorMessage;
                return false;
            }
            out = std::move(results[idx].Bytecode);
            return true;
        };

        if (!assignRequired(idxRasterVSDirect, m_RasterVSDirect) ||
            !assignRequired(idxRasterVSIndirect, m_RasterVSIndirect) ||
            !assignRequired(idxRasterPS, m_RasterPS) ||
            !assignRequired(idxMatEvalCS, m_MatEvalCS) ||
            !assignRequired(idxDeferredCS, m_DeferredLightCS) ||
            !assignRequired(idxStage1CS, m_Stage1ExtractCS)) {
            return false;
        }

        m_CutoutRasterAvailable = false;
        if (m_CutoutRasterLayout.IsValid()) {
            if (results[idxCutoutVSDirect].Success && results[idxCutoutVSDirect].Bytecode.IsValid() &&
                results[idxCutoutVSIndirect].Success && results[idxCutoutVSIndirect].Bytecode.IsValid() &&
                results[idxCutoutPS].Success && results[idxCutoutPS].Bytecode.IsValid()) {
                m_CutoutRasterVSDirect = std::move(results[idxCutoutVSDirect].Bytecode);
                m_CutoutRasterVSIndirect = std::move(results[idxCutoutVSIndirect].Bytecode);
                m_CutoutRasterPS = std::move(results[idxCutoutPS].Bytecode);
                m_CutoutRasterAvailable = true;
            } else {
                m_CutoutRasterVSDirect = {};
                m_CutoutRasterVSIndirect = {};
                m_CutoutRasterPS = {};
            }
        }

        m_MeshRasterAvailable = false;
        m_CutoutMeshRasterAvailable = false;
        if (wantMeshShaders) {
            if (!meshSourceLoaded) {
                m_MeshRasterTS = {};
                m_MeshRasterMS = {};
                m_MeshRasterPS = {};
                m_MeshRasterDiagnostic = meshLoadErr.empty()
                    ? "VIS_MESH_RASTER_SHADER_FAILED: downgrading to VisibilityIndexedIndirect."
                    : ("VIS_BUFFER_SHADER_LOAD(VisBufferMeshShader.hlsl): " + meshLoadErr);
            } else {
                auto firstFailure = [&](std::initializer_list<size_t> idxs) -> std::string {
                    for (size_t idx : idxs) {
                        if (!results[idx].Success || !results[idx].Bytecode.IsValid()) {
                            return "VIS_BUFFER_SHADER(" + jobs[idx].PathLabel + ":" + jobs[idx].Desc.EntryPoint + "): " + results[idx].ErrorMessage;
                        }
                    }
                    return {};
                };
                const std::string meshErr = firstFailure({ idxMeshTS, idxMeshMS, idxMeshPS });
                if (meshErr.empty()) {
                    m_MeshRasterTS = std::move(results[idxMeshTS].Bytecode);
                    m_MeshRasterMS = std::move(results[idxMeshMS].Bytecode);
                    m_MeshRasterPS = std::move(results[idxMeshPS].Bytecode);
                    m_MeshRasterAvailable = true;
                    m_MeshRasterDiagnostic.clear();
                    if (m_CutoutMeshRasterLayout.IsValid()) {
                        if (results[idxCutoutMeshTS].Success && results[idxCutoutMeshTS].Bytecode.IsValid() &&
                            results[idxCutoutMeshMS].Success && results[idxCutoutMeshMS].Bytecode.IsValid() &&
                            results[idxCutoutMeshPS].Success && results[idxCutoutMeshPS].Bytecode.IsValid()) {
                            m_CutoutMeshRasterTS = std::move(results[idxCutoutMeshTS].Bytecode);
                            m_CutoutMeshRasterMS = std::move(results[idxCutoutMeshMS].Bytecode);
                            m_CutoutMeshRasterPS = std::move(results[idxCutoutMeshPS].Bytecode);
                            m_CutoutMeshRasterAvailable = true;
                        } else {
                            m_CutoutMeshRasterTS = {};
                            m_CutoutMeshRasterMS = {};
                            m_CutoutMeshRasterPS = {};
                        }
                    }
                } else {
                    m_MeshRasterTS = {};
                    m_MeshRasterMS = {};
                    m_MeshRasterPS = {};
                    m_MeshRasterDiagnostic = meshErr;
                }
            }
        }

        RHI::RHIComputePipelineDesc mecp{};
        mecp.Layout = &m_MatEvalLayout;
        mecp.ComputeShader = m_MatEvalCS;
        m_MatEvalPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(mecp);
        if (!m_MatEvalPSO) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating VisMaterialEvaluate compute pipeline.";
            return false;
        }
        RHI::RHIComputePipelineDesc dlcp{};
        dlcp.Layout = &m_DeferredLightLayout;
        dlcp.ComputeShader = m_DeferredLightCS;
        m_DeferredLightPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(dlcp);
        if (!m_DeferredLightPSO) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating VisDeferredLighting compute pipeline.";
            return false;
        }
        m_DeferredLightSimplePSO = nullptr;
        m_DeferredLightExtendedPSO = nullptr;
        if (results[idxDeferredSimpleCS].Success && results[idxDeferredSimpleCS].Bytecode.IsValid() &&
            results[idxDeferredExtendedCS].Success && results[idxDeferredExtendedCS].Bytecode.IsValid()) {
            m_DeferredLightSimpleCS = std::move(results[idxDeferredSimpleCS].Bytecode);
            m_DeferredLightExtendedCS = std::move(results[idxDeferredExtendedCS].Bytecode);
            RHI::RHIComputePipelineDesc simpleCp{};
            simpleCp.Layout = &m_DeferredLightLayout;
            simpleCp.ComputeShader = m_DeferredLightSimpleCS;
            m_DeferredLightSimplePSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(simpleCp);

            RHI::RHIComputePipelineDesc extCp{};
            extCp.Layout = &m_DeferredLightLayout;
            extCp.ComputeShader = m_DeferredLightExtendedCS;
            m_DeferredLightExtendedPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(extCp);
        }
        RHI::RHIComputePipelineDesc s1cp{};
        s1cp.Layout = &m_Stage1ExtractLayout;
        s1cp.ComputeShader = m_Stage1ExtractCS;
        m_Stage1ExtractPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(s1cp);
        if (!m_Stage1ExtractPSO) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating stage1 extract compute pipeline.";
            return false;
        }
        return true;
    }

} // namespace Kite
