#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/VisBufferInlineShaders.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/JobSystem.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_set>

namespace Kite {
    namespace {
        uint64_t MakeRasterPSOKey(nri::Format depthFormat, CullMode cullMode, bool reverseWinding, bool indirectLookupStream) {
            uint64_t key = static_cast<uint64_t>(depthFormat);
            key |= (static_cast<uint64_t>(cullMode) << 16u);
            key |= (static_cast<uint64_t>(reverseWinding ? 1u : 0u) << 24u);
            key |= (static_cast<uint64_t>(indirectLookupStream ? 1u : 0u) << 25u);
            return key;
        }

        uint64_t MakeMeshRasterPSOKey(nri::Format depthFormat, CullMode cullMode, bool reverseWinding) {
            uint64_t key = static_cast<uint64_t>(depthFormat);
            key |= (static_cast<uint64_t>(cullMode) << 16u);
            key |= (static_cast<uint64_t>(reverseWinding ? 1u : 0u) << 24u);
            return key;
        }
    } // namespace

    VisibilityBufferPass::~VisibilityBufferPass() {
        Shutdown();
    }

    bool VisibilityBufferPass::IsValid() const {
        return m_Initialized &&
               m_RasterLayout.IsValid() &&
               m_ResolveLayout.IsValid() &&
               m_ResolvePSO != nullptr &&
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
        m_Diagnostic.clear();

        if (m_Desc.EnableMaterialBinning && !EnsureBinnedResolveInitialized()) {
            Shutdown();
            return false;
        }
        return true;
    }

    void VisibilityBufferPass::Shutdown() {
        m_PreparedFrame = false;
        m_PreparedBinning = false;
        m_PreparedRecordCount = 0u;
        m_PreparedBinTileCapacity = 0u;
        m_PreparedBinModeFlags = 0u;
        m_MeshRasterAvailable = false;
        m_CutoutRasterAvailable = false;
        m_CutoutMeshRasterAvailable = false;
        m_WaveClearAvailable = false;
        m_BinningAvailable = false;
        m_MeshRasterDiagnostic.clear();
        m_BinningDiagnostic.clear();
        m_ActiveInstancesLease.Reset();
        m_ActiveDrawRecordsLease.Reset();
        m_ActiveMeshArenaLease.Reset();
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
        m_ResolvePSO = nullptr;
        m_MatEvalPSO = nullptr;
        m_DeferredLightPSO = nullptr;
        m_Stage1ExtractPSO = nullptr;
        m_WaveClearPSO = nullptr;
        m_BinClearPSO = nullptr;
        m_BinClassifyPSO = nullptr;
        m_BinFinalizePSO = nullptr;
        m_BinnedFamilyPSOs.fill(nullptr);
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
        m_ResolveCS = {};
        m_MatEvalCS = {};
        m_DeferredLightCS = {};
        m_Stage1ExtractCS = {};
        m_WaveClearCS = {};
        m_BinClearCS = {};
        m_BinClassifyCS = {};
        m_BinFinalizeCS = {};
        for (auto& cs : m_BinnedFamilyCS) {
            cs = {};
        }
        for (auto& cs : m_BinnedMatEvalCS) {
            cs = {};
        }
        m_RasterLayout.Shutdown();
        m_CutoutRasterLayout.Shutdown();
        m_MeshRasterLayout.Shutdown();
        m_CutoutMeshRasterLayout.Shutdown();
        m_ResolveLayout.Shutdown();
        m_MatEvalLayout.Shutdown();
        m_DeferredLightLayout.Shutdown();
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
        m_FallbackMeshArgBuf.Shutdown();
        m_FallbackFloatUAV.Shutdown();
        m_FallbackUIntSRV.Shutdown();
        m_FallbackUIntUAV.Shutdown();
        m_FallbackDepthSRV.Shutdown();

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
                std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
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
            nri::DescriptorRangeDesc space8Range{ 0u, 6u, nri::DescriptorType::STRUCTURED_BUFFER, meshStages, nri::DescriptorRangeBits::NONE };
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
                std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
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

        // 2. Visibility Resolve Compute Layout (space0 root + sets 0..5 = space2,3,4,5,8,9)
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

            nri::DescriptorRangeDesc s2Ranges[7]{};
            s2Ranges[0] = { 0u, 5u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[1] = { 5u, 5u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[2] = { 10u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[3] = { 11u, 2u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[4] = { 13u, 1u, nri::DescriptorType::CONSTANT_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[5] = { 14u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[6] = { 15u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s3Range{ 1u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorRangeDesc s4Range{ 0u, 16u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::PARTIALLY_BOUND };
            nri::DescriptorRangeDesc s5Range{ 0u, 2u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s8Ranges[4]{};
            s8Ranges[0] = { 0u, 3u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[1] = { 3u, 5u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[2] = { 8u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::PARTIALLY_BOUND };
            s8Ranges[3] = { 9u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
            RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, cs);

            nri::DescriptorSetDesc sets[6]{};
            sets[0] = { 2u, s2Ranges, 7u };
            sets[1] = { 3u, &s3Range, 1u };
            sets[2] = { 4u, &s4Range, 1u };
            sets[3] = { 5u, &s5Range, 1u };
            sets[4] = { 8u, s8Ranges, 4u };
            sets[5] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootBinPush;
            pl.rootConstantNum = 1u;
            pl.rootDescriptors = rootCBs;
            pl.rootDescriptorNum = 8u;
            pl.rootSamplers = rootSamplers;
            pl.rootSamplerNum = 4u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 6u;
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootConstants.push_back(rootBinPush);
            autoCheck.RootDescriptors.assign(rootCBs, rootCBs + 8u);
            autoCheck.RootSamplers.assign(rootSamplers, rootSamplers + 4u);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                storage.RegisterSpace = ds.registerSpace;
                storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(storage));
            }
            m_ResolveValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityResolveCompute);
            if (!m_ResolveValidation.Valid) {
                m_Diagnostic = "VIS_RESOLVE_LAYOUT_INVALID: " + m_ResolveValidation.Diagnostic;
                return false;
            }
            if (!m_ResolveLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating resolve pipeline layout.";
                return false;
            }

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

            // 2a-2. Two-Stage Stage 2 Deferred Lighting Compute Layout (20 Root DWORDs: space0 + space2,3,4,5)
            {
                nri::DescriptorRangeDesc dlS2Ranges[6]{};
                dlS2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[1] = { 11u, 2u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[2] = { 1u, 10u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[3] = { 13u, 1u, nri::DescriptorType::CONSTANT_BUFFER, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[4] = { 14u, 1u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
                dlS2Ranges[5] = { 15u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

                nri::DescriptorSetDesc dlSets[4]{};
                dlSets[0] = { 2u, dlS2Ranges, 6u };
                dlSets[1] = { 3u, &s3Range, 1u };
                dlSets[2] = { 4u, &s4Range, 1u };
                dlSets[3] = { 5u, &s5Range, 1u };

                nri::PipelineLayoutDesc dlPl{};
                dlPl.rootRegisterSpace = 0u;
                dlPl.rootDescriptors = rootCBs;
                dlPl.rootDescriptorNum = 8u;
                dlPl.rootSamplers = rootSamplers;
                dlPl.rootSamplerNum = 4u;
                dlPl.descriptorSets = dlSets;
                dlPl.descriptorSetNum = 4u;
                dlPl.shaderStages = cs;

                RHI::RHIAutoPipelineLayout dlAuto;
                dlAuto.ShaderStages = cs;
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
            s8Ranges[1] = { 3u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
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
                std::array<nri::DescriptorRangeDesc, 4> wpoS9Ranges{};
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
        RHI::LoadedShaderSource resolveSrc;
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
            !loadRequired("VisBufferResolve.hlsl", resolveSrc) ||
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
        const size_t idxResolveCS = pushJob(resolveSrc, "VisBufferResolve.hlsl", "CSMain", RHI::RHIShaderStage::Compute);
        const size_t idxMatEvalCS = pushJob(matEvalSrc, "VisMaterialEvaluate.hlsl", "CSMain", RHI::RHIShaderStage::Compute);
        const size_t idxDeferredCS = pushJob(deferredLightSrc, "VisDeferredLighting.hlsl", "CSMain", RHI::RHIShaderStage::Compute);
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
            !assignRequired(idxResolveCS, m_ResolveCS) ||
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

        RHI::RHIComputePipelineDesc cp{};
        cp.Layout = &m_ResolveLayout;
        cp.ComputeShader = m_ResolveCS;
        m_ResolvePSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        if (!m_ResolvePSO) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating resolve compute pipeline.";
            return false;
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

    bool VisibilityBufferPass::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
            5u * (m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube) + 256u,
            128u);
        ringDesc.PoolDesc.MaxStorageTextures = 48u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 512u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 24u;
        ringDesc.PoolDesc.MaxSamplers = std::max(160u, 6u * m_Space9Budget.MaxSamplers + 16u);
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed initializing descriptor ring.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        const uint32_t recCap = m_Desc.MaxDrawRecords;
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_DescriptorRing.EnsureIdleSlot(i > 0u)) return false;
            auto* pool = m_DescriptorRing.GetActivePool();
            if (!pool) return false;
            auto& s = m_Slots[m_DescriptorRing.GetActiveSlotIndex()];
            if (!s.DrawRecordsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    recCap, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DrawRecords_" + std::to_string(i))) ||
                !s.MeshClustersBuffer.Init(RHI::RHIBufferDesc::Structured(
                    recCap, sizeof(GPUSelectedCluster), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_MeshClusters_" + std::to_string(i))) ||
                !s.RasterCameraCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_RasterCamCB_" + std::to_string(i))) ||
                !s.WindCB.Init(RHI::RHIBufferDesc::Constant(
                    (sizeof(RenderWindEnvironment) + 255u) & ~255u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_WindCB_" + std::to_string(i))) ||
                !s.ResolveCB.Init(RHI::RHIBufferDesc::Constant(
                    512u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_ResolveCB_" + std::to_string(i))) ||
                !s.DeferredLightCB.Init(RHI::RHIBufferDesc::Constant(
                    512u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DeferredLightCB_" + std::to_string(i))) ||
                !s.WaveTelemetryBuffer.Init(RHI::RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_WaveTelemetry_" + std::to_string(i))) ||
                !s.Stage1ExtractCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Stage1ExtractCB_" + std::to_string(i)))) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating per-slot buffers.";
                return false;
            }
            {
                std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
                if (!s.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed initializing WindCB.";
                    return false;
                }
            }
            s.RasterSpace8Set = pool->AllocateDescriptorSet(m_RasterLayout, 0u);
            if (m_CutoutRasterLayout.IsValid()) {
                s.CutoutRasterSpace8Set = pool->AllocateDescriptorSet(m_CutoutRasterLayout, 0u);
                s.CutoutRasterSpace9Set = pool->AllocateDescriptorSet(m_CutoutRasterLayout, 1u);
                if (!s.CutoutRasterSpace8Set || !s.CutoutRasterSpace9Set) {
                    m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating cutout raster descriptor sets.";
                    return false;
                }
            }
            if (m_MeshRasterLayout.IsValid()) {
                s.MeshRasterSpace8Set = pool->AllocateDescriptorSet(m_MeshRasterLayout, 0u);
                for (auto& varSet : s.MeshRasterIndirectSpace8Sets) {
                    varSet = pool->AllocateDescriptorSet(m_MeshRasterLayout, 0u);
                    if (!varSet) {
                        m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating mesh indirect descriptor sets.";
                        return false;
                    }
                }
                if (m_CutoutMeshRasterLayout.IsValid()) {
                    s.CutoutMeshRasterSpace9Set = pool->AllocateDescriptorSet(m_CutoutMeshRasterLayout, 1u);
                    for (auto& varSet : s.CutoutMeshRasterIndirectSpace8Sets) {
                        varSet = pool->AllocateDescriptorSet(m_CutoutMeshRasterLayout, 0u);
                        if (!varSet || !s.CutoutMeshRasterSpace9Set) {
                            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating cutout mesh indirect descriptor sets.";
                            return false;
                        }
                    }
                    for (auto& wpoSet : s.WPOMeshRasterIndirectSpace8Sets) {
                        wpoSet = pool->AllocateDescriptorSet(m_CutoutMeshRasterLayout, 0u);
                        if (!wpoSet) {
                            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating WPO mesh indirect descriptor sets.";
                            return false;
                        }
                    }
                }
            }
            s.ResolveSpace2Set = pool->AllocateDescriptorSet(m_ResolveLayout, 0u);
            s.ResolveSpace3Set = pool->AllocateDescriptorSet(m_ResolveLayout, 1u);
            s.ResolveSpace4Set = pool->AllocateDescriptorSet(m_ResolveLayout, 2u);
            s.ResolveSpace5Set = pool->AllocateDescriptorSet(m_ResolveLayout, 3u);
            s.ResolveSpace8Set = pool->AllocateDescriptorSet(m_ResolveLayout, 4u);
            s.ResolveSpace9Set = pool->AllocateDescriptorSet(m_ResolveLayout, 5u);
            s.MatEvalSpace2Set = pool->AllocateDescriptorSet(m_MatEvalLayout, 0u);
            s.DeferredLightSpace2Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 0u);
            s.DeferredLightSpace3Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 1u);
            s.DeferredLightSpace4Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 2u);
            s.DeferredLightSpace5Set = pool->AllocateDescriptorSet(m_DeferredLightLayout, 3u);
            s.WaveClearSpace2Set = pool->AllocateDescriptorSet(m_WaveClearLayout, 0u);
            s.BinningSpace2Set = pool->AllocateDescriptorSet(m_BinningLayout, 0u);
            s.BinningSpace8Set = pool->AllocateDescriptorSet(m_BinningLayout, 1u);
            s.BinningSpace9Set = pool->AllocateDescriptorSet(m_BinningLayout, 2u);
            s.Stage1ExtractSpace8Set = pool->AllocateDescriptorSet(m_Stage1ExtractLayout, 0u);
            s.Stage1ExtractSpace2Set = pool->AllocateDescriptorSet(m_Stage1ExtractLayout, 1u);
            if (m_Stage1ExtractWPOLayout.IsValid()) {
                s.Stage1ExtractWPOSpace8Set = pool->AllocateDescriptorSet(m_Stage1ExtractWPOLayout, 0u);
                s.Stage1ExtractWPOSpace2Set = pool->AllocateDescriptorSet(m_Stage1ExtractWPOLayout, 1u);
                s.Stage1ExtractWPOSpace9Set = pool->AllocateDescriptorSet(m_Stage1ExtractWPOLayout, 2u);
            }
            if (!s.RasterSpace8Set || !s.ResolveSpace2Set || !s.ResolveSpace3Set ||
                !s.ResolveSpace4Set || !s.ResolveSpace5Set || !s.ResolveSpace8Set || !s.ResolveSpace9Set ||
                !s.MatEvalSpace2Set || !s.DeferredLightSpace2Set ||
                !s.DeferredLightSpace3Set || !s.DeferredLightSpace4Set || !s.DeferredLightSpace5Set ||
                !s.WaveClearSpace2Set || !s.BinningSpace2Set || !s.BinningSpace8Set || !s.BinningSpace9Set ||
                !s.Stage1ExtractSpace8Set || !s.Stage1ExtractSpace2Set ||
                (m_Stage1ExtractWPOLayout.IsValid() &&
                 (!s.Stage1ExtractWPOSpace8Set || !s.Stage1ExtractWPOSpace2Set || !s.Stage1ExtractWPOSpace9Set))) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating per-slot descriptor sets.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::IsTwoStageMaterialEvalAvailable() const {
        return IsValid() && m_MatEvalLayout.IsValid() && m_MatEvalPSO != nullptr;
    }

    bool VisibilityBufferPass::IsTwoStageResolveAvailable() const {
        return IsTwoStageMaterialEvalAvailable() && m_DeferredLightLayout.IsValid() && m_DeferredLightPSO != nullptr;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateMaterialGraphPipeline(uint64_t layoutHash,
                                                                          const RHI::RHIShaderBytecode& csBytecode) {
        if (!IsTwoStageMaterialEvalAvailable() || layoutHash == 0ull || !csBytecode.IsValid()) {
            return nullptr;
        }
        const uint64_t cacheKey = layoutHash ^ (static_cast<uint64_t>(csBytecode.Data.size()) * 0x9E3779B97F4A7C15ull);
        if (auto it = m_MatGraphPSOs.find(cacheKey); it != m_MatGraphPSOs.end()) {
            return it->second;
        }
        RHI::RHIComputePipelineDesc desc{};
        desc.Layout = &m_MatEvalLayout;
        desc.ComputeShader = csBytecode;
        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        if (pso) {
            m_MatGraphPSOs.emplace(cacheKey, pso);
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateStage1ExtractWPOPipeline(uint64_t layoutHash,
                                                                              const RHI::RHIShaderBytecode& csBytecode) {
        if (!IsStage1ExtractWPOAvailable() || layoutHash == 0ull || !csBytecode.IsValid()) {
            return nullptr;
        }
        const uint64_t cacheKey = layoutHash ^ (static_cast<uint64_t>(csBytecode.Data.size()) * 0x9E3779B97F4A7C15ull);
        if (auto it = m_Stage1ExtractWPOPSOs.find(cacheKey); it != m_Stage1ExtractWPOPSOs.end()) {
            return it->second;
        }
        RHI::RHIComputePipelineDesc desc{};
        desc.Layout = &m_Stage1ExtractWPOLayout;
        desc.ComputeShader = csBytecode;
        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        if (pso) {
            m_Stage1ExtractWPOPSOs.emplace(cacheKey, pso);
        }
        return pso;
    }

    uint32_t VisibilityBufferPass::GetSpecializedFamilyPipelineCount() const {
        uint32_t count = 0u;
        for (nri::Pipeline* p : m_BinnedFamilyPSOs) {
            if (p != nullptr) {
                ++count;
            }
        }
        return count;
    }

    bool VisibilityBufferPass::EnsureWaveClearInitialized() {
        if (m_WaveClearAvailable && m_WaveClearPSO) {
            return true;
        }
        if (!m_WaveClearLayout.IsValid()) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_INIT: wave clear pipeline layout unavailable.";
            return false;
        }
        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::RHIShaderCompileDesc cd{};
        cd.Source = kVisWaveClearShaderSource;
        cd.SourcePath = "VisWaveTelemetryClear.hlsl";
        cd.EntryPoint = "CSMain";
        cd.Stage = RHI::RHIShaderStage::Compute;
        cd.Format = fmt;
        cd.ShaderModel = "6_0";
        cd.HLSLVersion = "2021";
        const auto res = compiler.Compile(cd);
        if (!res.Success || !res.Bytecode.IsValid()) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_SHADER: " + res.ErrorMessage;
            return false;
        }
        m_WaveClearCS = res.Bytecode;

        RHI::RHIComputePipelineDesc cp{};
        cp.Layout = &m_WaveClearLayout;
        cp.ComputeShader = m_WaveClearCS;
        m_WaveClearPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        m_WaveClearAvailable = (m_WaveClearPSO != nullptr);
        if (!m_WaveClearAvailable) {
            m_BinningDiagnostic = "VIS_WAVE_CLEAR_PSO: failed creating wave telemetry clear PSO.";
        }
        return m_WaveClearAvailable;
    }

    bool VisibilityBufferPass::EnsureBinningSlotBuffers(SlotResources& slot, size_t slotIndex, uint32_t minTileCapacity) {
        const uint32_t targetCap = std::max(1u, minTileCapacity);
        if (!slot.BinCB.IsValid()) {
            if (!slot.BinCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_BinCB_" + std::to_string(slotIndex)))) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinCB.";
                return false;
            }
        }
        if (!slot.BinArgsBuffer.IsValid()) {
            RHI::RHIBufferDesc argsDesc = RHI::RHIBufferDesc::Structured(
                kVisBinTotalDispatchSlots, sizeof(VisBinDispatchArg), true,
                RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_BinArgs_" + std::to_string(slotIndex));
            argsDesc.Usage |= RHI::RHIBufferUsage::Argument;
            if (!slot.BinArgsBuffer.Init(argsDesc)) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinArgsBuffer.";
                return false;
            }
        }
        if (!slot.BinTelemetryBuffer.IsValid()) {
            if (!slot.BinTelemetryBuffer.Init(RHI::RHIBufferDesc::Structured(
                    16u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_BinTelemetry_" + std::to_string(slotIndex)))) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinTelemetryBuffer.";
                return false;
            }
        }
        if (!slot.BinTileListBuffer.IsValid() || slot.BinTileCapacity < targetCap) {
            slot.BinTileListBuffer.Shutdown();
            const uint32_t allocElems = kVisBinTotalDispatchSlots * targetCap;
            if (!slot.BinTileListBuffer.Init(RHI::RHIBufferDesc::Structured(
                    allocElems, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_BinTileList_" + std::to_string(slotIndex)))) {
                m_BinningDiagnostic = "VIS_BINNING_INIT: failed creating BinTileListBuffer.";
                return false;
            }
            slot.BinTileCapacity = targetCap;
        }
        return true;
    }

    bool VisibilityBufferPass::EnsureBinnedResolveInitialized() {
        if (m_BinningAvailable && m_BinClearPSO && m_BinClassifyPSO && m_BinFinalizePSO &&
            GetSpecializedFamilyPipelineCount() == kVisBinFamilyCount) {
            return true;
        }
        if (!m_BinningLayout.IsValid() || !m_ResolveLayout.IsValid()) {
            m_BinningDiagnostic = "VIS_BINNING_INIT: pipeline layouts unavailable.";
            return false;
        }
        if (!EnsureWaveClearInitialized()) {
            return false;
        }

        const uint32_t initTileCap = std::max(64u, m_Desc.BinningTileCapacity);
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!EnsureBinningSlotBuffers(m_Slots[i], i, initTileCap)) {
                return false;
            }
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_BinningDiagnostic = "VIS_BINNING_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;

        RHI::LoadedShaderSource binningLoaded;
        RHI::LoadedShaderSource resolveLoaded;
        RHI::LoadedShaderSource matEvalLoaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferBinning.hlsl", binningLoaded, &loadErr)) {
            m_BinningDiagnostic = "VIS_BINNING_LOAD: " + loadErr;
            return false;
        }
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferResolve.hlsl", resolveLoaded, &loadErr)) {
            m_BinningDiagnostic = "VIS_RESOLVE_LOAD: " + loadErr;
            return false;
        }
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisMaterialEvaluate.hlsl", matEvalLoaded, &loadErr)) {
            m_BinningDiagnostic = "VIS_MAT_EVAL_LOAD: " + loadErr;
            return false;
        }

        static_assert(kVisBinFamilyCount + 1u <= kVisBinMaxShaderPermutations,
                      "Resolve specialized permutations + generic PSO must fit within kVisBinMaxShaderPermutations");

        const std::string cubeCapacityStr = std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube));
        std::vector<RHI::RHIShaderCompileDesc> jobs;
        jobs.reserve(3u + 2u * kVisBinFamilyCount);

        auto pushBinJob = [&](const char* entry) {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = binningLoaded.Source;
            cd.SourcePath = binningLoaded.VirtualPath;
            cd.IncludeDirs = binningLoaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            jobs.push_back(std::move(cd));
        };
        pushBinJob("CSBinClear");
        pushBinJob("CSBinClassify");
        pushBinJob("CSBinFinalize");

        for (uint32_t fam = 0u; fam < kVisBinFamilyCount; ++fam) {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = resolveLoaded.Source;
            cd.SourcePath = resolveLoaded.VirtualPath;
            cd.IncludeDirs = resolveLoaded.IncludeDirs;
            cd.EntryPoint = "CSMain";
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            cd.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCapacityStr });
            cd.Macros.push_back({ "KITE_VIS_WAVE_FAST_PATH", hasWaveOps ? "1" : "0" });
            cd.Macros.push_back({ "KITE_VIS_FIXED_FAMILY", std::to_string(fam) });
            jobs.push_back(std::move(cd));

            RHI::RHIShaderCompileDesc meCd{};
            meCd.Source = matEvalLoaded.Source;
            meCd.SourcePath = matEvalLoaded.VirtualPath;
            meCd.IncludeDirs = matEvalLoaded.IncludeDirs;
            meCd.EntryPoint = "CSMain";
            meCd.Stage = RHI::RHIShaderStage::Compute;
            meCd.Format = fmt;
            meCd.ShaderModel = "6_0";
            meCd.HLSLVersion = "2021";
            meCd.Macros.push_back({ "KITE_BINDLESS_CUBE_CAPACITY", cubeCapacityStr });
            meCd.Macros.push_back({ "KITE_VIS_WAVE_FAST_PATH", hasWaveOps ? "1" : "0" });
            meCd.Macros.push_back({ "KITE_VIS_FIXED_FAMILY", std::to_string(fam) });
            jobs.push_back(std::move(meCd));
        }

        std::vector<RHI::RHIShaderCompileResult> results(jobs.size());
        const bool useParallel = jobs.size() > 1 &&
                                 JobSystem::IsInitialized() &&
                                 JobSystem::IsValidSchedulerContext() &&
                                 JobSystem::GetTotalThreadCount() > 1;
        if (useParallel) {
            JobSystem::ParallelFor(static_cast<u32>(jobs.size()), [&](u32 i) {
                results[i] = compiler.Compile(jobs[i]);
            }, 1u);
        } else {
            for (size_t i = 0; i < jobs.size(); ++i) {
                results[i] = compiler.Compile(jobs[i]);
            }
        }

        for (size_t idx = 0; idx < 3u; ++idx) {
            if (!results[idx].Success || !results[idx].Bytecode.IsValid()) {
                m_BinningDiagnostic = "VIS_BINNING_SHADER(" + jobs[idx].EntryPoint + "): " + results[idx].ErrorMessage;
                return false;
            }
        }
        m_BinClearCS = std::move(results[0].Bytecode);
        m_BinClassifyCS = std::move(results[1].Bytecode);
        m_BinFinalizeCS = std::move(results[2].Bytecode);

        auto makeBinPSO = [&](const RHI::RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc cp{};
            cp.Layout = &m_BinningLayout;
            cp.ComputeShader = cs;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        };
        m_BinClearPSO = makeBinPSO(m_BinClearCS);
        m_BinClassifyPSO = makeBinPSO(m_BinClassifyCS);
        m_BinFinalizePSO = makeBinPSO(m_BinFinalizeCS);
        if (!m_BinClearPSO || !m_BinClassifyPSO || !m_BinFinalizePSO) {
            m_BinningDiagnostic = "VIS_BINNING_PSO: failed creating binning compute pipelines.";
            return false;
        }

        for (uint32_t fam = 0u; fam < kVisBinFamilyCount; ++fam) {
            const size_t resolveIdx = 3u + fam * 2u;
            const size_t matEvalIdx = 3u + fam * 2u + 1u;

            if (!results[resolveIdx].Success || !results[resolveIdx].Bytecode.IsValid()) {
                m_BinningDiagnostic = "VIS_BINNED_RESOLVE_SHADER(fam=" + std::to_string(fam) + "): " + results[resolveIdx].ErrorMessage;
                return false;
            }
            m_BinnedFamilyCS[fam] = std::move(results[resolveIdx].Bytecode);
            RHI::RHIComputePipelineDesc cp{};
            cp.Layout = &m_ResolveLayout;
            cp.ComputeShader = m_BinnedFamilyCS[fam];
            m_BinnedFamilyPSOs[fam] = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
            if (!m_BinnedFamilyPSOs[fam]) {
                m_BinningDiagnostic = "VIS_BINNED_RESOLVE_PSO(fam=" + std::to_string(fam) + "): pipeline creation failed.";
                return false;
            }

            if (!results[matEvalIdx].Success || !results[matEvalIdx].Bytecode.IsValid()) {
                m_BinningDiagnostic = "VIS_BINNED_MAT_EVAL_SHADER(fam=" + std::to_string(fam) + "): " + results[matEvalIdx].ErrorMessage;
                return false;
            }
            m_BinnedMatEvalCS[fam] = std::move(results[matEvalIdx].Bytecode);
            RHI::RHIComputePipelineDesc meCp{};
            meCp.Layout = &m_MatEvalLayout;
            meCp.ComputeShader = m_BinnedMatEvalCS[fam];
            m_BinnedMatEvalPSOs[fam] = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(meCp);
            if (!m_BinnedMatEvalPSOs[fam]) {
                m_BinningDiagnostic = "VIS_BINNED_MAT_EVAL_PSO(fam=" + std::to_string(fam) + "): pipeline creation failed.";
                return false;
            }
        }

        m_BinningAvailable = true;
        m_BinningDiagnostic.clear();
        return true;
    }

    bool VisibilityBufferPass::BeginFrame() {
        if (!IsValid()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            m_Diagnostic = "VIS_BUFFER_BEGIN_FRAME: device unavailable or epoch changed.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) {
            m_Diagnostic = "VIS_BUFFER_BEGIN_FRAME: descriptor ring EnsureIdleSlot failed.";
            return false;
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        if (m_ActiveSlot < m_Slots.size()) {
            m_Slots[m_ActiveSlot].CutoutRasterSpace9Populated = false;
            m_Slots[m_ActiveSlot].CutoutMeshRasterSpace9Populated = false;
        }
        m_PreparedFrame = true;
        m_PreparedBinning = false;
        m_ActiveTimeParams = glm::vec4(0.0f);
        return m_ActiveSlot < m_Slots.size();
    }

    bool VisibilityBufferPass::SetWindEnvironment(const RenderWindEnvironment& wind) {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.WindCB.IsValid()) {
            return false;
        }
        std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
        std::memcpy(paddedWind.data(), &wind, sizeof(RenderWindEnvironment));
        return slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size());
    }

    bool VisibilityBufferPass::PrepareDrawData(const glm::mat4& viewProjection,
                                               const glm::vec3& cameraPos,
                                               std::span<const VisDrawRecord> records,
                                               const RHI::RHIBuffer* instancesBuffer) {
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (records.size() > m_Desc.MaxDrawRecords || !instancesBuffer || !instancesBuffer->IsValid()) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: invalid instances buffer or draw record count overflow.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = m_ActiveTimeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating RasterCameraCB.";
            return false;
        }
        if (!records.empty()) {
            if (!slot.DrawRecordsBuffer.UpdateData(records.data(), records.size() * sizeof(VisDrawRecord))) {
                m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating DrawRecordsBuffer.";
                return false;
            }
        }
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            slot.DrawRecordsBuffer.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating RasterSpace8Set.";
            return false;
        }
        if (slot.CutoutRasterSpace8Set &&
            !pool->UpdateBufferRange(slot.CutoutRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating CutoutRasterSpace8Set.";
            return false;
        }
        m_PreparedRecordCount = static_cast<uint32_t>(records.size());
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveDrawRecordsLease = slot.DrawRecordsBuffer.AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::PrepareIndirectDrawData(const glm::mat4& viewProjection,
                                                       const glm::vec3& cameraPos,
                                                       const RHI::RHIBuffer* instancesBuffer,
                                                       const RHI::RHIBuffer* gpuDrawRecordsBuffer,
                                                       const glm::vec4& timeParams) {
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!instancesBuffer || !instancesBuffer->IsValid() ||
            !gpuDrawRecordsBuffer || !gpuDrawRecordsBuffer->IsValid()) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: invalid instances or GPU draw records buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        m_ActiveTimeParams = timeParams;
        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = timeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating RasterCameraCB.";
            return false;
        }
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            gpuDrawRecordsBuffer->GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating RasterSpace8Set.";
            return false;
        }
        if (slot.CutoutRasterSpace8Set &&
            !pool->UpdateBufferRange(slot.CutoutRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating CutoutRasterSpace8Set.";
            return false;
        }
        m_PreparedRecordCount = m_Desc.MaxDrawRecords;
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveDrawRecordsLease = gpuDrawRecordsBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateRasterPipeline(nri::Format depthFormat,
                                                                   CullMode cullMode,
                                                                   bool reverseWinding,
                                                                   bool indirectLookupStream) {
        if (!IsValid()) return nullptr;
        const uint64_t key = MakeRasterPSOKey(depthFormat, cullMode, reverseWinding, indirectLookupStream);
        if (auto it = m_RasterPSOs.find(key); it != m_RasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_RasterLayout;
        gfx.Shaders = { indirectLookupStream ? m_RasterVSIndirect : m_RasterVSDirect, m_RasterPS };
        gfx.VertexInput.Streams.push_back({ 0u, static_cast<uint16_t>(sizeof(RHI::RHIVertex3D)), nri::VertexStreamStepRate::PER_VERTEX });
        gfx.VertexInput.Attributes = {
            { "POSITION", 0u, 0u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Position)), nri::Format::RGB32_SFLOAT,    0u },
            { "NORMAL",   0u, 1u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Normal)),   nri::Format::RGB32_SFLOAT,    0u },
            { "TANGENT",  0u, 2u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Tangent)),  nri::Format::RGBA32_SFLOAT,   0u },
            { "TEXCOORD", 0u, 3u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, TexCoord)), nri::Format::RG32_SFLOAT,     0u },
            { "COLOR",    0u, 4u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Color)),    nri::Format::RGBA32_SFLOAT,   0u }
        };
        if (indirectLookupStream) {
            gfx.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
            gfx.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
        }
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_RasterPSOs.emplace(key, pso);
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateCutoutRasterPipeline(nri::Format depthFormat,
                                                                         CullMode cullMode,
                                                                         bool reverseWinding,
                                                                         bool indirectLookupStream) {
        if (!IsValid() || !m_CutoutRasterAvailable || !m_CutoutRasterLayout.IsValid()) return nullptr;
        const uint64_t key = MakeRasterPSOKey(depthFormat, cullMode, reverseWinding, indirectLookupStream);
        if (auto it = m_CutoutRasterPSOs.find(key); it != m_CutoutRasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CutoutRasterLayout;
        gfx.Shaders = { indirectLookupStream ? m_CutoutRasterVSIndirect : m_CutoutRasterVSDirect, m_CutoutRasterPS };
        gfx.VertexInput.Streams.push_back({ 0u, static_cast<uint16_t>(sizeof(RHI::RHIVertex3D)), nri::VertexStreamStepRate::PER_VERTEX });
        gfx.VertexInput.Attributes = {
            { "POSITION", 0u, 0u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Position)), nri::Format::RGB32_SFLOAT,  0u },
            { "NORMAL",   0u, 1u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Normal)),   nri::Format::RGB32_SFLOAT,  0u },
            { "TANGENT",  0u, 2u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Tangent)),  nri::Format::RGBA32_SFLOAT, 0u },
            { "TEXCOORD", 0u, 3u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, TexCoord)), nri::Format::RG32_SFLOAT,   0u },
            { "COLOR",    0u, 4u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Color)),    nri::Format::RGBA32_SFLOAT, 0u }
        };
        if (indirectLookupStream) {
            gfx.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
            gfx.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
        }
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_CutoutRasterPSOs.emplace(key, pso);
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateWPORasterPipeline(uint32_t layoutHash32,
                                                                       const RHI::RHIShaderBytecode& wpoVS,
                                                                       nri::Format depthFormat,
                                                                       CullMode cullMode,
                                                                       bool reverseWinding) {
        if (!IsValid() || !m_CutoutRasterLayout.IsValid() || !m_RasterPS.IsValid() || !wpoVS.IsValid() || layoutHash32 == 0u) {
            return nullptr;
        }
        const uint64_t key =
            (static_cast<uint64_t>(layoutHash32) << 32u) |
            (static_cast<uint64_t>(depthFormat) & 0xFFFFu) |
            ((static_cast<uint64_t>(cullMode) & 0xFFu) << 16u) |
            (reverseWinding ? (1ull << 24u) : 0ull);
        if (auto it = m_WPORasterPSOs.find(key); it != m_WPORasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CutoutRasterLayout;
        gfx.Shaders = { wpoVS, m_RasterPS };
        gfx.VertexInput.Streams.push_back({ 0u, static_cast<uint16_t>(sizeof(RHI::RHIVertex3D)), nri::VertexStreamStepRate::PER_VERTEX });
        gfx.VertexInput.Attributes = {
            { "POSITION", 0u, 0u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Position)), nri::Format::RGB32_SFLOAT,  0u },
            { "NORMAL",   0u, 1u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Normal)),   nri::Format::RGB32_SFLOAT,  0u },
            { "TANGENT",  0u, 2u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Tangent)),  nri::Format::RGBA32_SFLOAT, 0u },
            { "TEXCOORD", 0u, 3u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, TexCoord)), nri::Format::RG32_SFLOAT,   0u },
            { "COLOR",    0u, 4u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Color)),    nri::Format::RGBA32_SFLOAT, 0u }
        };
        gfx.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
        gfx.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_WPORasterPSOs.emplace(key, pso);
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateMeshRasterPipeline(nri::Format depthFormat,
                                                                       CullMode cullMode,
                                                                       bool reverseWinding) {
        if (!IsValid() || !m_MeshRasterAvailable || !m_MeshRasterLayout.IsValid() ||
            !m_MeshRasterTS.IsValid() || !m_MeshRasterMS.IsValid() || !m_MeshRasterPS.IsValid()) {
            return nullptr;
        }
        const uint64_t key = MakeMeshRasterPSOKey(depthFormat, cullMode, reverseWinding);
        if (auto it = m_MeshRasterPSOs.find(key); it != m_MeshRasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_MeshRasterLayout;
        gfx.Shaders = { m_MeshRasterTS, m_MeshRasterMS, m_MeshRasterPS };
        gfx.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_MeshRasterPSOs.emplace(key, pso);
        } else {
            m_MeshRasterDiagnostic = "VIS_MESH_RASTER_PSO_FAILED: failed creating Task/Mesh PSO.";
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateCutoutMeshRasterPipeline(nri::Format depthFormat,
                                                                             CullMode cullMode,
                                                                             bool reverseWinding) {
        if (!IsValid() || !m_CutoutMeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() ||
            !m_CutoutMeshRasterTS.IsValid() || !m_CutoutMeshRasterMS.IsValid() || !m_CutoutMeshRasterPS.IsValid()) {
            return nullptr;
        }
        const uint64_t key = MakeMeshRasterPSOKey(depthFormat, cullMode, reverseWinding);
        if (auto it = m_CutoutMeshRasterPSOs.find(key); it != m_CutoutMeshRasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CutoutMeshRasterLayout;
        gfx.Shaders = { m_CutoutMeshRasterTS, m_CutoutMeshRasterMS, m_CutoutMeshRasterPS };
        gfx.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_CutoutMeshRasterPSOs.emplace(key, pso);
        }
        return pso;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateWPOMeshRasterPipeline(uint32_t layoutHash32,
                                                                           const RHI::RHIShaderBytecode& wpoMS,
                                                                           nri::Format depthFormat,
                                                                           CullMode cullMode,
                                                                           bool reverseWinding) {
        if (!IsValid() || !m_MeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() ||
            !m_MeshRasterTS.IsValid() || !m_MeshRasterPS.IsValid() || !wpoMS.IsValid() || layoutHash32 == 0u) {
            return nullptr;
        }
        const uint64_t key =
            (static_cast<uint64_t>(layoutHash32) << 32u) |
            (static_cast<uint64_t>(depthFormat) & 0xFFFFu) |
            ((static_cast<uint64_t>(cullMode) & 0xFFu) << 16u) |
            (reverseWinding ? (1ull << 24u) : 0ull);
        if (auto it = m_WPOMeshRasterPSOs.find(key); it != m_WPOMeshRasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CutoutMeshRasterLayout;
        gfx.Shaders = { m_MeshRasterTS, wpoMS, m_MeshRasterPS };
        gfx.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_WPOMeshRasterPSOs.emplace(key, pso);
        }
        return pso;
    }

    bool VisibilityBufferPass::DeclareRasterPass(RenderGraph& graph,
                                                 std::string_view passName,
                                                 const RHI::RHITexture& visBuffer,
                                                 const RHI::RHITexture& sceneDepth,
                                                 const RHI::RHIBuffer& geometryArena,
                                                 const RHI::RHIBuffer& instancesBuffer,
                                                 bool clearTargets) const {
        if (!IsValid() || !visBuffer.IsValid() || !sceneDepth.IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        std::string err;
        if (!M23GraphContract::ValidateVisibilityTextureDesc(visBuffer.GetDesc(), &err)) {
            return false;
        }
        const auto visRes = M23GraphContract::ImportVisibilityAttachment(
            graph, std::string(passName) + "_VisTarget", visBuffer, !clearTargets, &err);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthTarget", sceneDepth.GetNative(), !clearTargets);
        const RenderGraph::Load loadOp = clearTargets ? RenderGraph::Load::Clear : RenderGraph::Load::Load;
        graph.AddPass(std::string(passName), {
            { visRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, loadOp },
            { depthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, loadOp }
        });
        return DeclareRasterReads(graph, passName, geometryArena, instancesBuffer);
    }

    bool VisibilityBufferPass::DeclareRasterReads(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const RHI::RHIBuffer& geometryArena,
                                                  const RHI::RHIBuffer& instancesBuffer) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        return graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   geometryArena.AcquireLease(), RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                   RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].DrawRecordsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].RasterCameraCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
    }

    bool VisibilityBufferPass::RecordRasterDraws(RHI::RHICommandBuffer& commands,
                                                 nri::Format depthFormat,
                                                 std::span<const VisRasterDrawItem> draws,
                                                 uint32_t viewportWidth,
                                                 uint32_t viewportHeight) {
        if (!IsValid() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_RasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.RasterSpace8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });

        nri::Pipeline* lastPSO = nullptr;
        for (const auto& d : draws) {
            nri::Pipeline* pso = GetOrCreateRasterPipeline(depthFormat, d.Cull, d.ReverseWinding, false);
            if (!pso) return false;
            if (pso != lastPSO) {
                commands.SetPipeline(pso);
                lastPSO = pso;
            }
            const uint32_t pushConsts[4] = { d.DrawRecordIndex, 0u, 0u, 0u };
            commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
            commands.DrawIndexed(d.IndexCount, std::max(1u, d.InstanceCount), d.FirstIndex, d.BaseVertex, 0u);
        }
        return true;
    }

    bool VisibilityBufferPass::DeclareIndirectRasterPass(RenderGraph& graph,
                                                         std::string_view passName,
                                                         const RHI::RHITexture& visBuffer,
                                                         const RHI::RHITexture& sceneDepth,
                                                         const RHI::RHIBuffer& geometryArena,
                                                         const RHI::RHIBuffer& instancesBuffer,
                                                         const RHI::RHIBuffer& gpuDrawRecordsBuffer,
                                                         const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                         uint32_t batchSlot,
                                                         bool clearTargets) const {
        if (!IsValid() || !visBuffer.IsValid() || !sceneDepth.IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        std::string err;
        if (!M23GraphContract::ValidateVisibilityTextureDesc(visBuffer.GetDesc(), &err)) {
            return false;
        }
        const auto visRes = M23GraphContract::ImportVisibilityAttachment(
            graph, std::string(passName) + "_VisTarget", visBuffer, !clearTargets, &err);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthTarget", sceneDepth.GetNative(), !clearTargets);
        const RenderGraph::Load loadOp = clearTargets ? RenderGraph::Load::Clear : RenderGraph::Load::Load;
        graph.AddPass(std::string(passName), {
            { visRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, loadOp },
            { depthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, loadOp }
        });
        return DeclareIndirectRasterReads(graph, passName, geometryArena, instancesBuffer, gpuDrawRecordsBuffer, indirectBatch, batchSlot);
    }

    bool VisibilityBufferPass::DeclareIndirectRasterReads(RenderGraph& graph,
                                                          std::string_view passName,
                                                          const RHI::RHIBuffer& geometryArena,
                                                          const RHI::RHIBuffer& instancesBuffer,
                                                          const RHI::RHIBuffer& gpuDrawRecordsBuffer,
                                                          const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                          uint32_t batchSlot) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size() || !indirectBatch.IsValid() ||
            !indirectBatch.HasInstanceLookupBuffer() || batchSlot >= indirectBatch.GetFrameSlotCount()) {
            return false;
        }
        bool ok =
            graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                geometryArena.AcquireLease(), RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, gpuDrawRecordsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].RasterCameraCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                indirectBatch.AcquireArgumentLease(batchSlot), RHI::RHIAccess::ArgumentBuffer,
                                                RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, indirectBatch.AcquireInstanceLookupLease(batchSlot), RHI::RHIAccess::VertexBuffer,
                                RenderGraph::Access::Read, true);
        if (ok && indirectBatch.UsesHardwareCountBuffer()) {
            ok = M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                     indirectBatch.AcquireCountLease(batchSlot), RHI::RHIAccess::ArgumentBuffer,
                                                     RenderGraph::Access::Read, true);
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordIndirectRaster(RHI::RHICommandBuffer& commands,
                                                    nri::Format depthFormat,
                                                    const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                    uint32_t batchSlot,
                                                    uint32_t viewportWidth,
                                                    uint32_t viewportHeight,
                                                    CullMode cullMode,
                                                    bool reverseWinding,
                                                    uint32_t drawCapOverride) {
        if (!IsValid() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() ||
            !indirectBatch.IsValid() || !indirectBatch.HasInstanceLookupBuffer()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        const auto* lookupBuf = indirectBatch.GetInstanceLookupBuffer(batchSlot);
        if (!pool || !lookupBuf || !lookupBuf->IsValid()) return false;

        nri::Pipeline* pso = GetOrCreateRasterPipeline(depthFormat, cullMode, reverseWinding, true);
        if (!pso) return false;

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveDrawRecordsLease);
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(indirectBatch.AcquireInstanceLookupLease(batchSlot));

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_RasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.RasterSpace8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        const uint32_t pushConsts[4] = { 0u, 1u, 0u, 0u };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetVertexBuffer(1u, lookupBuf->GetNative(), 0ull, sizeof(uint32_t));
        commands.SetPipeline(pso);
        return indirectBatch.RecordDrawIndexed(commands, batchSlot, drawCapOverride);
    }

    bool VisibilityBufferPass::DeclareCutoutRasterBindlessReads(RenderGraph& graph, std::string_view passName) const {
        if (!IsValid()) return false;
        bool ok = true;
        if (m_ActiveSlot < m_Slots.size() && m_Slots[m_ActiveSlot].WindCB.IsValid()) {
            ok = graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].WindCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) return ok;
        ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
            if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordCutoutIndirectRaster(RHI::RHICommandBuffer& commands,
                                                          nri::Format depthFormat,
                                                          const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                          uint32_t batchSlot,
                                                          uint32_t viewportWidth,
                                                          uint32_t viewportHeight,
                                                          RHI::RHIBindlessRegistry& bindless,
                                                          CullMode cullMode,
                                                          bool reverseWinding,
                                                          uint32_t drawCapOverride) {
        if (!IsValid() || !m_CutoutRasterAvailable || !m_CutoutRasterLayout.IsValid() ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() ||
            !indirectBatch.IsValid() || !indirectBatch.HasInstanceLookupBuffer() || !bindless.IsInitialized()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        const auto* lookupBuf = indirectBatch.GetInstanceLookupBuffer(batchSlot);
        if (!pool || !lookupBuf || !lookupBuf->IsValid() || !slot.CutoutRasterSpace8Set || !slot.CutoutRasterSpace9Set) {
            return false;
        }
        nri::Pipeline* pso = GetOrCreateCutoutRasterPipeline(depthFormat, cullMode, reverseWinding, true);
        if (!pso) return false;

        if (!slot.CutoutRasterSpace9Populated) {
            if (!bindless.PopulateSpace9DescriptorSet(*pool, slot.CutoutRasterSpace9Set)) {
                return false;
            }
            slot.CutoutRasterSpace9Populated = true;
        }

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveDrawRecordsLease);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(slot.WindCB.AcquireLease());
        commands.KeepAlive(indirectBatch.AcquireInstanceLookupLease(batchSlot));

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_CutoutRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.CutoutRasterSpace8Set, nri::BindPoint::GRAPHICS);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.CutoutRasterSpace9Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetRootDescriptor(1u, slot.WindCB.GetCBV());
        const uint32_t pushConsts[4] = { 0u, 1u, 0u, 0u };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetVertexBuffer(1u, lookupBuf->GetNative(), 0ull, sizeof(uint32_t));
        commands.SetPipeline(pso);
        return indirectBatch.RecordDrawIndexed(commands, batchSlot, drawCapOverride);
    }

    bool VisibilityBufferPass::RecordWPOIndirectRaster(uint32_t layoutHash32,
                                                        const RHI::RHIShaderBytecode& wpoVS,
                                                        RHI::RHICommandBuffer& commands,
                                                        nri::Format depthFormat,
                                                        const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                        uint32_t batchSlot,
                                                        uint32_t viewportWidth,
                                                        uint32_t viewportHeight,
                                                        RHI::RHIBindlessRegistry& bindless,
                                                        CullMode cullMode,
                                                        bool reverseWinding,
                                                        uint32_t drawCapOverride) {
        if (!IsValid() || !m_CutoutRasterLayout.IsValid() || !m_RasterPS.IsValid() || !wpoVS.IsValid() ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() ||
            !indirectBatch.IsValid() || !indirectBatch.HasInstanceLookupBuffer() || !bindless.IsInitialized()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        const auto* lookupBuf = indirectBatch.GetInstanceLookupBuffer(batchSlot);
        if (!pool || !lookupBuf || !lookupBuf->IsValid() || !slot.CutoutRasterSpace8Set || !slot.CutoutRasterSpace9Set) {
            return false;
        }
        nri::Pipeline* pso = GetOrCreateWPORasterPipeline(layoutHash32, wpoVS, depthFormat, cullMode, reverseWinding);
        if (!pso) return false;

        if (!slot.CutoutRasterSpace9Populated) {
            if (!bindless.PopulateSpace9DescriptorSet(*pool, slot.CutoutRasterSpace9Set)) {
                return false;
            }
            slot.CutoutRasterSpace9Populated = true;
        }

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveDrawRecordsLease);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(slot.WindCB.AcquireLease());
        commands.KeepAlive(indirectBatch.AcquireInstanceLookupLease(batchSlot));

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_CutoutRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.CutoutRasterSpace8Set, nri::BindPoint::GRAPHICS);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.CutoutRasterSpace9Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetRootDescriptor(1u, slot.WindCB.GetCBV());
        const uint32_t pushConsts[4] = { 0u, 1u, 0u, 0u };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetVertexBuffer(1u, lookupBuf->GetNative(), 0ull, sizeof(uint32_t));
        commands.SetPipeline(pso);
        return indirectBatch.RecordDrawIndexed(commands, batchSlot, drawCapOverride);
    }

    bool VisibilityBufferPass::PrepareMeshDrawData(const glm::mat4& viewProjection,
                                                    const glm::vec3& cameraPos,
                                                    const RHI::RHIBuffer* geometryArena,
                                                    const RHI::RHIBuffer* instancesBuffer,
                                                    std::span<const VisDrawRecord> records,
                                                    std::span<const GPUSelectedCluster> selectedClusters,
                                                    const RHI::RHIBuffer* deformedArena) {
        if (!m_MeshRasterAvailable || !m_MeshRasterLayout.IsValid()) {
            m_Diagnostic = m_MeshRasterDiagnostic.empty() ? "VIS_MESH_RASTER_UNAVAILABLE" : m_MeshRasterDiagnostic;
            return false;
        }
        if (!PrepareDrawData(viewProjection, cameraPos, records, instancesBuffer)) {
            return false;
        }
        if (!geometryArena || !geometryArena->IsValid() || selectedClusters.size() > m_Desc.MaxDrawRecords) {
            m_Diagnostic = "VIS_MESH_PREPARE: invalid geometry arena or cluster count overflow.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.MeshRasterSpace8Set) {
            m_Diagnostic = "VIS_MESH_PREPARE: missing MeshRasterSpace8Set.";
            return false;
        }
        if (!selectedClusters.empty()) {
            if (!slot.MeshClustersBuffer.UpdateData(selectedClusters.data(), selectedClusters.size() * sizeof(GPUSelectedCluster))) {
                m_Diagnostic = "VIS_MESH_PREPARE: failed updating MeshClustersBuffer.";
                return false;
            }
        }
        const RHI::RHIBuffer& deformBuf = (deformedArena && deformedArena->IsValid()) ? *deformedArena : *geometryArena;
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            slot.MeshClustersBuffer.GetSRV(),
            geometryArena->GetSRV(),
            m_FallbackMeshArgBuf.GetSRV(),
            m_FallbackZeroUIntBuf.GetSRV(),
            deformBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.MeshRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_MESH_PREPARE: failed updating MeshRasterSpace8Set.";
            return false;
        }
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshClustersLease = slot.MeshClustersBuffer.AcquireLease();
        m_ActiveMeshTaskArgLease.Reset();
        return true;
    }

    bool VisibilityBufferPass::PrepareMeshIndirectDrawData(const glm::mat4& viewProjection,
                                                            const glm::vec3& cameraPos,
                                                            const RHI::RHIBuffer* geometryArena,
                                                            const RHI::RHIBuffer* instancesBuffer,
                                                            const RHI::RHIBuffer* selectedClustersBuffer,
                                                            const RHI::RHIBuffer* meshTaskArgBuffer,
                                                            const RHI::RHIBuffer* deformedArena) {
        if (!m_MeshRasterAvailable || !m_MeshRasterLayout.IsValid()) {
            m_Diagnostic = m_MeshRasterDiagnostic.empty() ? "VIS_MESH_RASTER_UNAVAILABLE" : m_MeshRasterDiagnostic;
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!geometryArena || !geometryArena->IsValid() ||
            !instancesBuffer || !instancesBuffer->IsValid() ||
            !selectedClustersBuffer || !selectedClustersBuffer->IsValid() ||
            !meshTaskArgBuffer || !meshTaskArgBuffer->IsValid()) {
            m_Diagnostic = "VIS_MESH_PREPARE_INDIRECT: missing arena/instances/selectedClusters/meshTaskArg buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.MeshRasterSpace8Set) return false;

        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = m_ActiveTimeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_MESH_PREPARE_INDIRECT: failed updating RasterCameraCB.";
            return false;
        }
        const RHI::RHIBuffer& deformBuf = (deformedArena && deformedArena->IsValid()) ? *deformedArena : *geometryArena;
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            m_FallbackZeroUIntBuf.GetSRV(),
            deformBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.MeshRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_MESH_PREPARE_INDIRECT: failed updating MeshRasterSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshClustersLease = selectedClustersBuffer->AcquireLease();
        m_ActiveMeshTaskArgLease = meshTaskArgBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::PrepareMeshIndirectSlot(uint32_t variantSlot,
                                                       const glm::mat4& viewProjection,
                                                       const glm::vec3& cameraPos,
                                                       const RHI::RHIBuffer* geometryArena,
                                                       const RHI::RHIBuffer* instancesBuffer,
                                                       const RHI::RHIBuffer* selectedClustersBuffer,
                                                       const RHI::RHIBuffer* meshTaskArgBuffer,
                                                       const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                                       const RHI::RHIBuffer* deformedArena) {
        if (!m_MeshRasterAvailable || !m_MeshRasterLayout.IsValid() || variantSlot >= 12u) {
            m_Diagnostic = m_MeshRasterDiagnostic.empty() ? "VIS_MESH_RASTER_UNAVAILABLE" : m_MeshRasterDiagnostic;
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!geometryArena || !geometryArena->IsValid() ||
            !instancesBuffer || !instancesBuffer->IsValid() ||
            !selectedClustersBuffer || !selectedClustersBuffer->IsValid() ||
            !meshTaskArgBuffer || !meshTaskArgBuffer->IsValid() ||
            !visibleClusterIndicesBuffer || !visibleClusterIndicesBuffer->IsValid()) {
            m_Diagnostic = "VIS_MESH_PREPARE_SLOT: missing required mesh indirect buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* targetSet = slot.MeshRasterIndirectSpace8Sets[variantSlot];
        if (!pool || !targetSet) return false;

        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = m_ActiveTimeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_MESH_PREPARE_SLOT: failed updating RasterCameraCB.";
            return false;
        }
        const RHI::RHIBuffer& deformBuf = (deformedArena && deformedArena->IsValid()) ? *deformedArena : *geometryArena;
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            visibleClusterIndicesBuffer->GetSRV(),
            deformBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(targetSet, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_MESH_PREPARE_SLOT: failed updating MeshRasterIndirectSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshClustersLease = selectedClustersBuffer->AcquireLease();
        m_ActiveMeshVariantArgLeases[variantSlot] = meshTaskArgBuffer->AcquireLease();
        m_ActiveMeshVariantVisibleIndicesLeases[variantSlot] = visibleClusterIndicesBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::PrepareCutoutMeshIndirectSlot(uint32_t cutoutVariantSlot,
                                                             const glm::mat4& viewProjection,
                                                             const glm::vec3& cameraPos,
                                                             const RHI::RHIBuffer* geometryArena,
                                                             const RHI::RHIBuffer* instancesBuffer,
                                                             const RHI::RHIBuffer* selectedClustersBuffer,
                                                             const RHI::RHIBuffer* meshTaskArgBuffer,
                                                             const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                                             const glm::vec4& timeParams,
                                                             const RHI::RHIBuffer* deformedArena) {
        if (!m_CutoutMeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() || cutoutVariantSlot >= 6u) {
            m_Diagnostic = "VIS_CUTOUT_MESH_UNAVAILABLE";
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!geometryArena || !geometryArena->IsValid() ||
            !instancesBuffer || !instancesBuffer->IsValid() ||
            !selectedClustersBuffer || !selectedClustersBuffer->IsValid() ||
            !meshTaskArgBuffer || !meshTaskArgBuffer->IsValid() ||
            !visibleClusterIndicesBuffer || !visibleClusterIndicesBuffer->IsValid()) {
            m_Diagnostic = "VIS_CUTOUT_MESH_PREPARE_SLOT: missing required mesh indirect buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* targetSet = slot.CutoutMeshRasterIndirectSpace8Sets[cutoutVariantSlot];
        if (!pool || !targetSet) return false;

        m_ActiveTimeParams = timeParams;
        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = timeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_CUTOUT_MESH_PREPARE_SLOT: failed updating RasterCameraCB.";
            return false;
        }
        const RHI::RHIBuffer& deformBuf = (deformedArena && deformedArena->IsValid()) ? *deformedArena : *geometryArena;
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            visibleClusterIndicesBuffer->GetSRV(),
            deformBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(targetSet, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_CUTOUT_MESH_PREPARE_SLOT: failed updating CutoutMeshRasterIndirectSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshClustersLease = selectedClustersBuffer->AcquireLease();
        m_ActiveCutoutMeshVariantArgLeases[cutoutVariantSlot] = meshTaskArgBuffer->AcquireLease();
        m_ActiveCutoutMeshVariantVisibleIndicesLeases[cutoutVariantSlot] = visibleClusterIndicesBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::PrepareWPOMeshIndirectSlot(uint32_t wpoVariantSlot,
                                                          const glm::mat4& viewProjection,
                                                          const glm::vec3& cameraPos,
                                                          const RHI::RHIBuffer* geometryArena,
                                                          const RHI::RHIBuffer* instancesBuffer,
                                                          const RHI::RHIBuffer* selectedClustersBuffer,
                                                          const RHI::RHIBuffer* meshTaskArgBuffer,
                                                          const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                                          const glm::vec4& timeParams,
                                                          const RHI::RHIBuffer* deformedArena) {
        if (!m_MeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() || wpoVariantSlot >= 8u) {
            m_Diagnostic = "VIS_WPO_MESH_UNAVAILABLE";
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!geometryArena || !geometryArena->IsValid() ||
            !instancesBuffer || !instancesBuffer->IsValid() ||
            !selectedClustersBuffer || !selectedClustersBuffer->IsValid() ||
            !meshTaskArgBuffer || !meshTaskArgBuffer->IsValid() ||
            !visibleClusterIndicesBuffer || !visibleClusterIndicesBuffer->IsValid()) {
            m_Diagnostic = "VIS_WPO_MESH_PREPARE_SLOT: missing required mesh indirect buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* targetSet = slot.WPOMeshRasterIndirectSpace8Sets[wpoVariantSlot];
        if (!pool || !targetSet) return false;

        m_ActiveTimeParams = timeParams;
        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        camCB.TimeParams = timeParams;
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_WPO_MESH_PREPARE_SLOT: failed updating RasterCameraCB.";
            return false;
        }
        const RHI::RHIBuffer& deformBuf = (deformedArena && deformedArena->IsValid()) ? *deformedArena : *geometryArena;
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            visibleClusterIndicesBuffer->GetSRV(),
            deformBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(targetSet, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_WPO_MESH_PREPARE_SLOT: failed updating WPOMeshRasterIndirectSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshClustersLease = selectedClustersBuffer->AcquireLease();
        m_ActiveWPOMeshVariantArgLeases[wpoVariantSlot] = meshTaskArgBuffer->AcquireLease();
        m_ActiveWPOMeshVariantVisibleIndicesLeases[wpoVariantSlot] = visibleClusterIndicesBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::DeclareMeshRasterPass(RenderGraph& graph,
                                                     std::string_view passName,
                                                     const RHI::RHITexture& visBuffer,
                                                     const RHI::RHITexture& sceneDepth,
                                                     bool clearTargets,
                                                     const RHI::RHIBuffer& geometryArena,
                                                     const RHI::RHIBuffer& instancesBuffer,
                                                     const RHI::RHIBuffer* selectedClustersBuffer,
                                                     const RHI::RHIBuffer* meshTaskArgBuffer,
                                                     const RHI::RHIBuffer* visibleClusterIndicesBuffer) const {
        if (!IsValid() || !m_MeshRasterAvailable || !visBuffer.IsValid() || !sceneDepth.IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        std::string err;
        if (!M23GraphContract::ValidateVisibilityTextureDesc(visBuffer.GetDesc(), &err)) {
            return false;
        }
        const auto visRes = M23GraphContract::ImportVisibilityAttachment(
            graph, std::string(passName) + "_VisTarget", visBuffer, !clearTargets, &err);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthTarget", sceneDepth.GetNative(), !clearTargets);
        const RenderGraph::Load loadOp = clearTargets ? RenderGraph::Load::Clear : RenderGraph::Load::Load;
        graph.AddPass(std::string(passName), {
            { visRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, loadOp },
            { depthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, loadOp }
        });
        return DeclareMeshRasterReads(graph, passName, geometryArena, instancesBuffer,
                                      selectedClustersBuffer, meshTaskArgBuffer, visibleClusterIndicesBuffer);
    }

    bool VisibilityBufferPass::DeclareMeshRasterReads(RenderGraph& graph,
                                                      std::string_view passName,
                                                      const RHI::RHIBuffer& geometryArena,
                                                      const RHI::RHIBuffer& instancesBuffer,
                                                      const RHI::RHIBuffer* selectedClustersBuffer,
                                                      const RHI::RHIBuffer* meshTaskArgBuffer,
                                                      const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                                      const RHI::RHIBuffer* deformedArena) const {
        if (!IsValid() || !m_MeshRasterAvailable || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        bool ok =
            graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                geometryArena.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, slot.RasterCameraCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);

        if (deformedArena && deformedArena->IsValid() && deformedArena != &geometryArena) {
            ok = ok && graph.DeclareBuffer(passName, deformedArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }

        if (selectedClustersBuffer && selectedClustersBuffer->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, selectedClustersBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        } else {
            ok = ok && graph.DeclareBuffer(passName, slot.MeshClustersBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            ok = ok && graph.DeclareBuffer(passName, slot.DrawRecordsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (meshTaskArgBuffer && meshTaskArgBuffer->IsValid()) {
            ok = ok && M23GraphContract::DeclareBufferRole(
                graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                meshTaskArgBuffer->AcquireLease(),
                RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead,
                RenderGraph::Access::Read, true);
        } else if (m_FallbackMeshArgBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, m_FallbackMeshArgBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        const RHI::RHIBuffer& visIndicesBuf = (visibleClusterIndicesBuffer && visibleClusterIndicesBuffer->IsValid())
            ? *visibleClusterIndicesBuffer
            : m_FallbackZeroUIntBuf;
        if (visIndicesBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, visIndicesBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordMeshShaderDraws(RHI::RHICommandBuffer& commands,
                                                     nri::Format depthFormat,
                                                     std::span<const VisRasterDrawItem> draws,
                                                     uint32_t viewportWidth,
                                                     uint32_t viewportHeight) {
        if (!IsValid() || !m_MeshRasterAvailable || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.MeshRasterSpace8Set) return false;
        if (draws.empty()) return true;

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveDrawRecordsLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        if (m_FallbackMeshArgBuf.IsValid()) {
            commands.KeepAlive(m_FallbackMeshArgBuf.AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_MeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.MeshRasterSpace8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });

        nri::Pipeline* lastPSO = nullptr;
        size_t i = 0u;
        while (i < draws.size()) {
            const CullMode cull = draws[i].Cull;
            const bool rev = draws[i].ReverseWinding;
            size_t end = i + 1u;
            while (end < draws.size() && draws[end].Cull == cull && draws[end].ReverseWinding == rev) {
                ++end;
            }
            nri::Pipeline* pso = GetOrCreateMeshRasterPipeline(depthFormat, cull, rev);
            if (!pso) return false;
            if (pso != lastPSO) {
                commands.SetPipeline(pso);
                lastPSO = pso;
            }
            const uint32_t batchStart = static_cast<uint32_t>(i);
            const uint32_t batchCount = static_cast<uint32_t>(end - i);
            const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
            const uint32_t shaderCull = (cull == CullMode::Back) ? 1u :
                                        (cull == CullMode::Front) ? 2u : 0u;
            const uint32_t packedCull = shaderCull | (rev ? 4u : 0u);
            const uint32_t pushConsts[4] = { batchStart, batchCount, packedViewport, packedCull };
            commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
            const uint32_t taskGroups = (batchCount + 31u) / 32u;
            commands.DrawMeshTasks(taskGroups, 1u, 1u);
            i = end;
        }
        return true;
    }

    bool VisibilityBufferPass::RecordMeshShaderIndirect(RHI::RHICommandBuffer& commands,
                                                        nri::Format depthFormat,
                                                        const RHI::RHIBuffer& meshTaskArgBuffer,
                                                        uint64_t argOffset,
                                                        uint32_t viewportWidth,
                                                        uint32_t viewportHeight,
                                                        CullMode cullMode,
                                                        bool reverseWinding,
                                                        bool useIndirectList,
                                                        uint32_t space8VariantSlot) {
        if (!IsValid() || !m_MeshRasterAvailable || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (useIndirectList && space8VariantSlot >= 12u) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* space8Set = useIndirectList
            ? slot.MeshRasterIndirectSpace8Sets[space8VariantSlot]
            : slot.MeshRasterSpace8Set;
        if (!pool || !space8Set) return false;

        nri::Pipeline* pso = GetOrCreateMeshRasterPipeline(depthFormat, cullMode, reverseWinding);
        if (!pso) return false;

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        if (useIndirectList) {
            commands.KeepAlive(m_ActiveMeshVariantArgLeases[space8VariantSlot]);
            commands.KeepAlive(m_ActiveMeshVariantVisibleIndicesLeases[space8VariantSlot]);
        } else {
            commands.KeepAlive(m_ActiveMeshTaskArgLease);
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_MeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, space8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
        const uint32_t shaderCull = (cullMode == CullMode::Back) ? 1u :
                                    (cullMode == CullMode::Front) ? 2u : 0u;
        const uint32_t packedCull = shaderCull | (reverseWinding ? 4u : 0u);
        const uint32_t pushConsts[4] = { 0u, useIndirectList ? kVisMeshModeIndirectList : 0u, packedViewport, packedCull };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetPipeline(pso);
        return commands.DrawMeshTasksIndirect(meshTaskArgBuffer, argOffset, 1u, sizeof(GPUMeshTaskArg), nullptr, 0ull);
    }

    bool VisibilityBufferPass::RecordCutoutMeshShaderIndirect(RHI::RHICommandBuffer& commands,
                                                              nri::Format depthFormat,
                                                              const RHI::RHIBuffer& meshTaskArgBuffer,
                                                              uint64_t argOffset,
                                                              uint32_t viewportWidth,
                                                              uint32_t viewportHeight,
                                                              RHI::RHIBindlessRegistry& bindless,
                                                              CullMode cullMode,
                                                              bool reverseWinding,
                                                              uint32_t cutoutSpace8VariantSlot) {
        if (!IsValid() || !m_CutoutMeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() || cutoutSpace8VariantSlot >= 6u ||
            !bindless.IsInitialized()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* space8Set = slot.CutoutMeshRasterIndirectSpace8Sets[cutoutSpace8VariantSlot];
        if (!pool || !space8Set || !slot.CutoutMeshRasterSpace9Set) return false;

        nri::Pipeline* pso = GetOrCreateCutoutMeshRasterPipeline(depthFormat, cullMode, reverseWinding);
        if (!pso) return false;

        if (!slot.CutoutMeshRasterSpace9Populated) {
            if (!bindless.PopulateSpace9DescriptorSet(*pool, slot.CutoutMeshRasterSpace9Set)) {
                return false;
            }
            slot.CutoutMeshRasterSpace9Populated = true;
        }

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        commands.KeepAlive(m_ActiveCutoutMeshVariantArgLeases[cutoutSpace8VariantSlot]);
        commands.KeepAlive(m_ActiveCutoutMeshVariantVisibleIndicesLeases[cutoutSpace8VariantSlot]);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(slot.WindCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_CutoutMeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, space8Set, nri::BindPoint::GRAPHICS);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.CutoutMeshRasterSpace9Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetRootDescriptor(1u, slot.WindCB.GetCBV());
        const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
        const uint32_t shaderCull = (cullMode == CullMode::Back) ? 1u :
                                    (cullMode == CullMode::Front) ? 2u : 0u;
        const uint32_t packedCull = shaderCull | (reverseWinding ? 4u : 0u);
        const uint32_t pushConsts[4] = { 0u, kVisMeshModeIndirectList, packedViewport, packedCull };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetPipeline(pso);
        return commands.DrawMeshTasksIndirect(meshTaskArgBuffer, argOffset, 1u, sizeof(GPUMeshTaskArg), nullptr, 0ull);
    }

    bool VisibilityBufferPass::RecordWPOMeshShaderIndirect(uint32_t layoutHash32,
                                                           const RHI::RHIShaderBytecode& wpoMS,
                                                           RHI::RHICommandBuffer& commands,
                                                           nri::Format depthFormat,
                                                           const RHI::RHIBuffer& meshTaskArgBuffer,
                                                           uint64_t argOffset,
                                                           uint32_t viewportWidth,
                                                           uint32_t viewportHeight,
                                                           RHI::RHIBindlessRegistry& bindless,
                                                           CullMode cullMode,
                                                           bool reverseWinding,
                                                           uint32_t wpoSpace8VariantSlot) {
        if (!IsValid() || !m_MeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() || !wpoMS.IsValid() ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() || wpoSpace8VariantSlot >= 8u ||
            !bindless.IsInitialized()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* space8Set = slot.WPOMeshRasterIndirectSpace8Sets[wpoSpace8VariantSlot];
        if (!pool || !space8Set || !slot.CutoutMeshRasterSpace9Set) return false;

        nri::Pipeline* pso = GetOrCreateWPOMeshRasterPipeline(layoutHash32, wpoMS, depthFormat, cullMode, reverseWinding);
        if (!pso) return false;

        if (!slot.CutoutMeshRasterSpace9Populated) {
            if (!bindless.PopulateSpace9DescriptorSet(*pool, slot.CutoutMeshRasterSpace9Set)) {
                return false;
            }
            slot.CutoutMeshRasterSpace9Populated = true;
        }

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        commands.KeepAlive(m_ActiveWPOMeshVariantArgLeases[wpoSpace8VariantSlot]);
        commands.KeepAlive(m_ActiveWPOMeshVariantVisibleIndicesLeases[wpoSpace8VariantSlot]);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(slot.WindCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_CutoutMeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, space8Set, nri::BindPoint::GRAPHICS);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.CutoutMeshRasterSpace9Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetRootDescriptor(1u, slot.WindCB.GetCBV());
        const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
        const uint32_t shaderCull = (cullMode == CullMode::Back) ? 1u :
                                    (cullMode == CullMode::Front) ? 2u : 0u;
        const uint32_t packedCull = shaderCull | (reverseWinding ? 4u : 0u);
        const uint32_t pushConsts[4] = { 0u, kVisMeshModeIndirectList, packedViewport, packedCull };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetPipeline(pso);
        return commands.DrawMeshTasksIndirect(meshTaskArgBuffer, argOffset, 1u, sizeof(GPUMeshTaskArg), nullptr, 0ull);
    }

    bool VisibilityBufferPass::DeclareResolvePass(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const VisResolveDispatchInputs& inputs,
                                                  const RHI::RHIBuffer* clusterHeaderBuf,
                                                  const RHI::RHIBuffer* clusterGridBuf,
                                                  const RHI::RHIBuffer* clusterIndicesBuf,
                                                  const RHI::RHIBuffer* clusterLightsBuf) const {
        return DeclareResolveCore(graph, passName, inputs, false,
                                  clusterHeaderBuf, clusterGridBuf, clusterIndicesBuf, clusterLightsBuf);
    }

    bool VisibilityBufferPass::DeclareResolveCore(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const VisResolveDispatchInputs& inputs,
                                                  bool preserveAllOutputs,
                                                  const RHI::RHIBuffer* clusterHeaderBuf,
                                                  const RHI::RHIBuffer* clusterGridBuf,
                                                  const RHI::RHIBuffer* clusterIndicesBuf,
                                                  const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsValid() || !inputs.VisBuffer || !inputs.SceneDepth || !inputs.GeometryArena ||
            !inputs.Instances || !inputs.OutHDRColor || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto visRes = graph.Import(std::string(passName) + "_VisSRV", inputs.VisBuffer->GetNative(), true);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthSRV", inputs.SceneDepth->GetNative(), true);
        const bool preserveColor = preserveAllOutputs ||
                                   ((inputs.ResolveConstants.ConfigParams.y & kVisResolveFlagDepthOwnerCheck) != 0u);
        const auto hdrRes = graph.Import(std::string(passName) + "_HDR", inputs.OutHDRColor->GetNative(), preserveColor);

        std::vector<RenderGraph::Use> usages = {
            { visRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { depthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHI::RHIResourceLayout::ShaderResourceStorage,
              preserveColor ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write, RenderGraph::Load::None }
        };
        std::unordered_set<nri::Texture*> declaredTextures;
        declaredTextures.insert(inputs.VisBuffer->GetNative());
        declaredTextures.insert(inputs.SceneDepth->GetNative());
        declaredTextures.insert(inputs.OutHDRColor->GetNative());

        auto addFallbackUAVIfNeeded = [&](const RHI::RHITexture* tex, const RHI::RHITexture& fallback, const char* suffix) {
            const RHI::RHITexture* target = (tex && tex->IsValid()) ? tex : &fallback;
            if (target->IsValid() && declaredTextures.insert(target->GetNative()).second) {
                const auto r = graph.Import(std::string(passName) + suffix, target->GetNative(), preserveAllOutputs);
                usages.push_back({ r, RHI::RHIResourceLayout::ShaderResourceStorage,
                                   preserveAllOutputs ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write,
                                   RenderGraph::Load::None });
            }
        };
        addFallbackUAVIfNeeded(inputs.OutReceiverNormal, m_FallbackFloatUAV, "_RecNrm");
        addFallbackUAVIfNeeded(inputs.OutReceiverMaterial, m_FallbackFloatUAV, "_RecMat");
        addFallbackUAVIfNeeded(inputs.OutReceiverMotionValidity, m_FallbackFloatUAV, "_RecMot");
        addFallbackUAVIfNeeded(inputs.OutCorrespondenceID, m_FallbackUIntUAV, "_CorrID");
        auto addReflectionUAVIfNeeded = [&](const RHI::RHITexture* tex, const char* suffix) {
            const RHI::RHITexture* target = (tex && tex->IsValid()) ? tex : &m_FallbackFloatUAV;
            if (target->IsValid() && declaredTextures.insert(target->GetNative()).second) {
                const bool preserveRefl = preserveColor;
                const auto r = graph.Import(std::string(passName) + suffix, target->GetNative(), preserveRefl);
                usages.push_back({ r, RHI::RHIResourceLayout::ShaderResourceStorage,
                                   preserveRefl ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write,
                                   RenderGraph::Load::None });
            }
        };
        addReflectionUAVIfNeeded(inputs.OutReflectionEnvironment, "_ReflEnv");
        addReflectionUAVIfNeeded(inputs.OutReflectionResponse, "_ReflResp");
        if (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid() &&
            declaredTextures.insert(inputs.PrevCorrespondence->GetNative()).second) {
            const auto prevR = graph.Import(std::string(passName) + "_PrevCorr", inputs.PrevCorrespondence->GetNative(), true);
            usages.push_back({ prevR, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid() &&
            declaredTextures.insert(inputs.DecalCorrespondenceHash->GetNative()).second) {
            const auto decR = graph.Import(std::string(passName) + "_DecalCorr", inputs.DecalCorrespondenceHash->GetNative(), true);
            usages.push_back({ decR, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
            declaredTextures.insert(inputs.VSMPhysicalPages->GetNative()).second) {
            const auto vsmR = graph.Import("VSMPhysicalPagePool", inputs.VSMPhysicalPages->GetNative(), true);
            usages.push_back({ vsmR, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }

        graph.AddPass(std::string(passName), usages);
        return DeclareResolveReads(graph, passName, inputs, clusterHeaderBuf, clusterGridBuf, clusterIndicesBuf, clusterLightsBuf);
    }

    bool VisibilityBufferPass::DeclareResolveReads(RenderGraph& graph,
                                                   std::string_view passName,
                                                   const VisResolveDispatchInputs& inputs,
                                                   const RHI::RHIBuffer* clusterHeaderBuf,
                                                   const RHI::RHIBuffer* clusterGridBuf,
                                                   const RHI::RHIBuffer* clusterIndicesBuf,
                                                   const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsValid() || !inputs.GeometryArena || !inputs.Instances || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                      inputs.GeometryArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                      inputs.Instances->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  graph.DeclareBuffer(passName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(passName, slot.ResolveCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(passName, slot.WaveTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisWaveTelemetry") &&
                  graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid() && inputs.DeformedArena != inputs.GeometryArena) {
            ok = ok && graph.DeclareBuffer(passName, inputs.DeformedArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto gtaoSRV = inputs.ForwardOcclusionSRV ? inputs.ForwardOcclusionSRV : white->GetSRV();
        auto gtaoDepthSRV = inputs.ForwardOcclusionDepthSRV ? inputs.ForwardOcclusionDepthSRV : white->GetSRV();
        auto probe0 = inputs.ReflectionProbeCubeSRVs[0] ? inputs.ReflectionProbeCubeSRVs[0] : pref;
        auto probe1 = inputs.ReflectionProbeCubeSRVs[1] ? inputs.ReflectionProbeCubeSRVs[1] : pref;
        auto probe2 = inputs.ReflectionProbeCubeSRVs[2] ? inputs.ReflectionProbeCubeSRVs[2] : pref;
        auto probe3 = inputs.ReflectionProbeCubeSRVs[3] ? inputs.ReflectionProbeCubeSRVs[3] : pref;
        auto oct0 = inputs.ReflectionProbeOctSRVs[0] ? inputs.ReflectionProbeOctSRVs[0] : black->GetSRV();
        auto oct1 = inputs.ReflectionProbeOctSRVs[1] ? inputs.ReflectionProbeOctSRVs[1] : black->GetSRV();
        auto oct2 = inputs.ReflectionProbeOctSRVs[2] ? inputs.ReflectionProbeOctSRVs[2] : black->GetSRV();
        auto oct3 = inputs.ReflectionProbeOctSRVs[3] ? inputs.ReflectionProbeOctSRVs[3] : black->GetSRV();
        auto ddgiIrrad = inputs.DDGIIrradianceSRV ? inputs.DDGIIrradianceSRV : white->GetSRV();
        auto ddgiDist = inputs.DDGIDistanceSRV ? inputs.DDGIDistanceSRV : white->GetSRV();
        auto prevCorrSRV = (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid())
            ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV();
        auto decCorrSRV = (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid())
            ? inputs.DecalCorrespondenceHash->GetSRV() : m_FallbackUIntSRV.GetSRV();
        auto decDBufBase = inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV();
        auto decDBufNorm = inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV();
        auto decDBufRough = inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV();

        const nri::Descriptor* readDescs[] = {
            inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(),
            inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(),
            inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(),
            inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(),
            inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(),
            inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(),
            inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(),
            irr, pref, lut, casDepth, locDepth,
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV(),
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc, ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            decDBufBase, decDBufNorm, decDBufRough, froxel, prevCorrSRV, decCorrSRV
        };
        for (const nri::Descriptor* d : readDescs) {
            if (d) ok = ok && graph.DeclareRead(passName, d);
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
            for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
            }
        }

        if (clusterHeaderBuf && clusterHeaderBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterHeaderBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterGridBuf && clusterGridBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterGridBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterIndicesBuf && clusterIndicesBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterIndicesBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterLightsBuf && clusterLightsBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterLightsBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        const bool hasLiveVSM = inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
                                inputs.VSMPageTable && inputs.VSMPageTable->IsValid() &&
                                inputs.VSMViewDescs && inputs.VSMViewDescs->IsValid() &&
                                inputs.VSMReceiverCBV != nullptr;
        if (hasLiveVSM) {
            ok = ok && graph.DeclareRead(passName, inputs.VSMReceiverCBV);
            ok = ok && graph.DeclareRead(passName, inputs.VSMPhysicalPages->GetSRV());
            ok = ok && graph.DeclareBuffer(passName, inputs.VSMPageTable->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            ok = ok && graph.DeclareBuffer(passName, inputs.VSMViewDescs->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        } else {
            ok = ok && graph.DeclareRead(passName, m_FallbackVSMCB.GetCBV());
            ok = ok && graph.DeclareRead(passName, m_FallbackUIntSRV.GetSRV());
        }
        return ok;
    }

    bool VisibilityBufferPass::UpdateCommonResolveBindings(SlotResources& slot,
                                                           RHI::RHIDescriptorPool& pool,
                                                           const VisResolveDispatchInputs& inputs,
                                                           RHI::RHIBindlessRegistry& bindless,
                                                           const RHI::RHIBuffer& tileListBuf,
                                                           const RHI::RHIBuffer& binTelemetryBuf) {
        if (!slot.ResolveCB.UpdateData(&inputs.ResolveConstants, sizeof(VisResolveConstants))) {
            m_Diagnostic = "VIS_BUFFER_RESOLVE: failed uploading VisResolveConstants.";
            return false;
        }

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto gtaoSRV = inputs.ForwardOcclusionSRV ? inputs.ForwardOcclusionSRV : white->GetSRV();
        auto gtaoDepthSRV = inputs.ForwardOcclusionDepthSRV ? inputs.ForwardOcclusionDepthSRV : white->GetSRV();
        auto probe0 = inputs.ReflectionProbeCubeSRVs[0] ? inputs.ReflectionProbeCubeSRVs[0] : pref;
        auto probe1 = inputs.ReflectionProbeCubeSRVs[1] ? inputs.ReflectionProbeCubeSRVs[1] : pref;
        auto probe2 = inputs.ReflectionProbeCubeSRVs[2] ? inputs.ReflectionProbeCubeSRVs[2] : pref;
        auto probe3 = inputs.ReflectionProbeCubeSRVs[3] ? inputs.ReflectionProbeCubeSRVs[3] : pref;
        auto oct0 = inputs.ReflectionProbeOctSRVs[0] ? inputs.ReflectionProbeOctSRVs[0] : black->GetSRV();
        auto oct1 = inputs.ReflectionProbeOctSRVs[1] ? inputs.ReflectionProbeOctSRVs[1] : black->GetSRV();
        auto oct2 = inputs.ReflectionProbeOctSRVs[2] ? inputs.ReflectionProbeOctSRVs[2] : black->GetSRV();
        auto oct3 = inputs.ReflectionProbeOctSRVs[3] ? inputs.ReflectionProbeOctSRVs[3] : black->GetSRV();
        auto ddgiIrrad = inputs.DDGIIrradianceSRV ? inputs.DDGIIrradianceSRV : white->GetSRV();
        auto ddgiDist = inputs.DDGIDistanceSRV ? inputs.DDGIDistanceSRV : white->GetSRV();
        auto decDBufBase = inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV();
        auto decDBufNorm = inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV();
        auto decDBufRough = inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV();
        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        std::vector<nri::Descriptor*> space2UAVs = {
            inputs.OutHDRColor->GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> space2SRVs = { irr, pref, lut, casDepth, locDepth };
        std::vector<nri::Descriptor*> space2UAVBufs = { slot.WaveTelemetryBuffer.GetUAV() };
        std::vector<nri::Descriptor*> space2ReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> space3SRVs = {
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV()
        };
        std::vector<nri::Descriptor*> space4SRVs = {
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc,
            ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            decDBufBase, decDBufNorm, decDBufRough
        };
        std::vector<nri::Descriptor*> space5SRVs = { froxel, froxel };
        std::vector<nri::Descriptor*> space8TexSRVs = {
            inputs.VisBuffer->GetSRV(),
            inputs.SceneDepth->GetSRV(),
            (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid()) ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> space8BufSRVs = {
            inputs.GeometryArena->GetSRV(),
            inputs.Instances->GetSRV(),
            recBuf.GetSRV(),
            tileListBuf.GetSRV(),
            binTelemetryBuf.GetSRV()
        };
        std::vector<nri::Descriptor*> space8DecCorrSRVs = {
            (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid()) ? inputs.DecalCorrespondenceHash->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> space8DeformSRVs = {
            (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? inputs.DeformedArena->GetSRV() : inputs.GeometryArena->GetSRV()
        };

        const bool hasLiveVSM = inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
                                inputs.VSMPageTable && inputs.VSMPageTable->IsValid() &&
                                inputs.VSMViewDescs && inputs.VSMViewDescs->IsValid() &&
                                inputs.VSMReceiverCBV != nullptr;
        std::vector<nri::Descriptor*> space2VsmCBVs = {
            hasLiveVSM ? inputs.VSMReceiverCBV : m_FallbackVSMCB.GetCBV()
        };
        std::vector<nri::Descriptor*> space2VsmTexSRVs = {
            hasLiveVSM ? inputs.VSMPhysicalPages->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> space2VsmBufSRVs = {
            hasLiveVSM ? inputs.VSMPageTable->GetSRV() : m_FallbackZeroUIntBuf.GetSRV(),
            hasLiveVSM ? inputs.VSMViewDescs->GetSRV() : m_FallbackZeroUIntBuf.GetSRV()
        };

        if (!pool.UpdateTextureRange(slot.ResolveSpace2Set, 0u, 0u, space2UAVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace2Set, 1u, 0u, space2SRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace2Set, 2u, 0u, space2UAVBufs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace2Set, 3u, 0u, space2ReflUAVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace2Set, 4u, 0u, space2VsmCBVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace2Set, 5u, 0u, space2VsmTexSRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace2Set, 6u, 0u, space2VsmBufSRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace3Set, 0u, 0u, space3SRVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace4Set, 0u, 0u, space4SRVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace5Set, 0u, 0u, space5SRVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace8Set, 0u, 0u, space8TexSRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace8Set, 1u, 0u, space8BufSRVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace8Set, 2u, 0u, space8DecCorrSRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace8Set, 3u, 0u, space8DeformSRVs) ||
            !bindless.PopulateSpace9DescriptorSet(pool, slot.ResolveSpace9Set)) {
            m_Diagnostic = "VIS_BUFFER_RESOLVE: failed updating resolve descriptor sets.";
            return false;
        }
        return true;
    }

    void VisibilityBufferPass::BindCommonResolveState(RHI::RHICommandBuffer& commands,
                                                      const SlotResources& slot,
                                                      RHI::RHIDescriptorPool& pool,
                                                      const VisResolveDispatchInputs& inputs) {
        commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid()) {
            commands.KeepAlive(inputs.DeformedArena->AcquireLease());
        }
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ResolveLayout);
        pool.Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.ResolveSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.ResolveSpace3Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.ResolveSpace4Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 3u, slot.ResolveSpace5Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 4u, slot.ResolveSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 5u, slot.ResolveSpace9Set, nri::BindPoint::COMPUTE);

        commands.SetRootDescriptor(0u, slot.ResolveCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1u, inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(2u, inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(3u, inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(4u, inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(5u, inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(6u, inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(7u, inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
    }

    bool VisibilityBufferPass::RecordResolve(RHI::RHICommandBuffer& commands,
                                             const VisResolveDispatchInputs& inputs,
                                             RHI::RHIBindlessRegistry& bindless) {
        if (!IsValid() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (!m_PreparedFrame && !BeginFrame()) return false;
        if (!inputs.VisBuffer || !inputs.SceneDepth || !inputs.GeometryArena ||
            !inputs.Instances || !inputs.OutHDRColor || !bindless.IsInitialized()) {
            m_Diagnostic = "VIS_BUFFER_RESOLVE: missing required resolve input or uninitialized bindless registry.";
            return false;
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;
        uint32_t modeFlags = inputs.HasBinModeFlagsOverride
            ? inputs.BinModeFlagsOverride
            : (hasWaveOps ? kVisResolveBinFlagEnableWave : 0u);
        modeFlags &= ~kVisResolveBinFlagBinnedDispatch;
        if (!hasWaveOps) {
            modeFlags &= ~kVisResolveBinFlagEnableWave;
        }

        if ((modeFlags & kVisResolveBinFlagRecordWaveStats) != 0u) {
            if (!EnsureWaveClearInitialized()) return false;
            std::vector<nri::Descriptor*> waveClearUAVs = { slot.WaveTelemetryBuffer.GetUAV() };
            if (!pool->UpdateBufferRange(slot.WaveClearSpace2Set, 0u, 0u, waveClearUAVs)) {
                m_Diagnostic = "VIS_BUFFER_RESOLVE: failed updating wave telemetry clear descriptor.";
                return false;
            }
            commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WaveClearLayout);
            pool->Bind(commands.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.WaveClearSpace2Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_WaveClearPSO);
            commands.Dispatch(1u, 1u, 1u);
            commands.TransitionBuffer(slot.WaveTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        if (!UpdateCommonResolveBindings(slot, *pool, inputs, bindless, m_FallbackZeroUIntBuf, m_FallbackZeroUIntBuf)) {
            return false;
        }

        BindCommonResolveState(commands, slot, *pool, inputs);
        commands.SetPipeline(m_ResolvePSO);

        VisResolveBinPushConstants push{};
        push.FamilySlot = kVisBinGenericSlot;
        push.TileListOffset = 0u;
        push.ModeFlags = modeFlags;
        push.TileCapacity = 0u;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        commands.Dispatch((w + kVisBinTileSize - 1u) / kVisBinTileSize,
                          (h + kVisBinTileSize - 1u) / kVisBinTileSize, 1u);
        return true;
    }

    bool VisibilityBufferPass::DeclareMaterialEvaluateReads(RenderGraph& graph,
                                                            std::string_view passName,
                                                            const VisResolveDispatchInputs& inputs) const {
        if (!IsTwoStageMaterialEvalAvailable() || !inputs.GeometryArena || !inputs.Instances || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                      inputs.GeometryArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                      inputs.Instances->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  graph.DeclareBuffer(passName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(passName, slot.ResolveCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(passName, slot.WaveTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisWaveTelemetry") &&
                  graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid() && inputs.DeformedArena != inputs.GeometryArena) {
            ok = ok && graph.DeclareBuffer(passName, inputs.DeformedArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }

        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        const nri::Descriptor* readDescs[] = {
            inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(),
            inputs.WindCBV ? inputs.WindCBV : slot.WindCB.GetCBV(),
            (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid()) ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV(),
            (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid()) ? inputs.DecalCorrespondenceHash->GetSRV() : m_FallbackUIntSRV.GetSRV(),
            inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV()
        };
        for (const nri::Descriptor* d : readDescs) {
            if (d) ok = ok && graph.DeclareRead(passName, d);
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
            for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
            }
        }
        return ok;
    }

    bool VisibilityBufferPass::UpdateMatEvalBindings(SlotResources& slot,
                                                     RHI::RHIDescriptorPool& pool,
                                                     const VisResolveDispatchInputs& inputs,
                                                     RHI::RHIBindlessRegistry& bindless,
                                                     const RHI::RHIBuffer& tileListBuf,
                                                     const RHI::RHIBuffer& binTelemetryBuf) {
        if (!slot.ResolveCB.UpdateData(&inputs.ResolveConstants, sizeof(VisResolveConstants))) {
            m_Diagnostic = "VIS_MAT_EVAL: failed uploading VisResolveConstants.";
            return false;
        }
        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        std::vector<nri::Descriptor*> space2UAVs = {
            (inputs.GBuffer[0] && inputs.GBuffer[0]->IsValid()) ? inputs.GBuffer[0]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.GBuffer[1] && inputs.GBuffer[1]->IsValid()) ? inputs.GBuffer[1]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.GBuffer[2] && inputs.GBuffer[2]->IsValid()) ? inputs.GBuffer[2]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.GBuffer[3] && inputs.GBuffer[3]->IsValid()) ? inputs.GBuffer[3]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> space2UAVBufs = { slot.WaveTelemetryBuffer.GetUAV() };
        std::vector<nri::Descriptor*> space4SRVs = {
            white->GetSRV(), white->GetSRV(),
            pref, pref, pref, pref,
            white->GetSRV(),
            white->GetSRV(), white->GetSRV(),
            black->GetSRV(), black->GetSRV(), black->GetSRV(), black->GetSRV(),
            inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV()
        };
        std::vector<nri::Descriptor*> space8TexSRVs = {
            inputs.VisBuffer->GetSRV(),
            inputs.SceneDepth->GetSRV(),
            (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid()) ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> space8BufSRVs = {
            inputs.GeometryArena->GetSRV(),
            inputs.Instances->GetSRV(),
            recBuf.GetSRV(),
            tileListBuf.GetSRV(),
            binTelemetryBuf.GetSRV()
        };
        std::vector<nri::Descriptor*> space8DecCorrSRVs = {
            (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid()) ? inputs.DecalCorrespondenceHash->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> space8DeformSRVs = {
            (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? inputs.DeformedArena->GetSRV() : inputs.GeometryArena->GetSRV()
        };

        if (!pool.UpdateTextureRange(slot.MatEvalSpace2Set, 0u, 0u, space2UAVs) ||
            !pool.UpdateBufferRange(slot.MatEvalSpace2Set, 1u, 0u, space2UAVBufs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace4Set, 0u, 0u, space4SRVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace8Set, 0u, 0u, space8TexSRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace8Set, 1u, 0u, space8BufSRVs) ||
            !pool.UpdateTextureRange(slot.ResolveSpace8Set, 2u, 0u, space8DecCorrSRVs) ||
            !pool.UpdateBufferRange(slot.ResolveSpace8Set, 3u, 0u, space8DeformSRVs) ||
            !bindless.PopulateSpace9DescriptorSet(pool, slot.ResolveSpace9Set)) {
            m_Diagnostic = "VIS_MAT_EVAL: failed updating descriptor sets.";
            return false;
        }
        return true;
    }

    void VisibilityBufferPass::BindMatEvalState(RHI::RHICommandBuffer& commands,
                                                const SlotResources& slot,
                                                RHI::RHIDescriptorPool& pool,
                                                const VisResolveDispatchInputs& inputs) {
        commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid()) {
            commands.KeepAlive(inputs.DeformedArena->AcquireLease());
        }
        commands.KeepAlive(slot.ResolveCB.AcquireLease());
        if (!inputs.WindCBV) {
            commands.KeepAlive(slot.WindCB.AcquireLease());
        }
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_MatEvalLayout);
        pool.Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.MatEvalSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.ResolveSpace4Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.ResolveSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 3u, slot.ResolveSpace9Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.ResolveCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1u, inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(2u, inputs.WindCBV ? inputs.WindCBV : slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
    }

    bool VisibilityBufferPass::RecordMaterialEvaluate(RHI::RHICommandBuffer& commands,
                                                      const VisResolveDispatchInputs& inputs,
                                                      RHI::RHIBindlessRegistry& bindless) {
        if (!IsTwoStageMaterialEvalAvailable() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (!m_PreparedFrame && !BeginFrame()) return false;
        if (!inputs.VisBuffer || !inputs.SceneDepth || !inputs.GeometryArena ||
            !inputs.Instances || !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3] ||
            !bindless.IsInitialized()) {
            m_Diagnostic = "VIS_MAT_EVAL: missing required GBuffer or scene input.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;
        uint32_t modeFlags = inputs.HasBinModeFlagsOverride
            ? inputs.BinModeFlagsOverride
            : (hasWaveOps ? kVisResolveBinFlagEnableWave : 0u);
        modeFlags &= ~kVisResolveBinFlagBinnedDispatch;
        if (!hasWaveOps) {
            modeFlags &= ~kVisResolveBinFlagEnableWave;
        }

        if ((modeFlags & kVisResolveBinFlagRecordWaveStats) != 0u) {
            if (!EnsureWaveClearInitialized()) return false;
            std::vector<nri::Descriptor*> waveClearUAVs = { slot.WaveTelemetryBuffer.GetUAV() };
            if (!pool->UpdateBufferRange(slot.WaveClearSpace2Set, 0u, 0u, waveClearUAVs)) {
                return false;
            }
            commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WaveClearLayout);
            pool->Bind(commands.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.WaveClearSpace2Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_WaveClearPSO);
            commands.Dispatch(1u, 1u, 1u);
            commands.TransitionBuffer(slot.WaveTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        if (!UpdateMatEvalBindings(slot, *pool, inputs, bindless, m_FallbackZeroUIntBuf, m_FallbackZeroUIntBuf)) {
            return false;
        }
        BindMatEvalState(commands, slot, *pool, inputs);
        commands.SetPipeline(m_MatEvalPSO);

        VisResolveBinPushConstants push{};
        push.FamilySlot = kVisBinGenericSlot;
        push.TileListOffset = 0u;
        push.ModeFlags = modeFlags;
        push.TileCapacity = 0u;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tilesX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tilesY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.Dispatch(tilesX, tilesY, 1u);

        for (const auto& mg : inputs.MaterialGraphDispatches) {
            if (!mg.Pipeline || mg.LayoutHash32 == 0u) continue;
            commands.KeepAlive(mg.PipelineLease);
            commands.SetPipeline(mg.Pipeline);
            VisResolveBinPushConstants mgPush = push;
            mgPush.FamilySlot = mg.LayoutHash32;
            mgPush.ModeFlags = modeFlags & ~kVisResolveBinFlagRecordWaveStats;
            commands.SetRootConstants(0u, &mgPush, sizeof(mgPush), nri::BindPoint::COMPUTE);
            commands.Dispatch(tilesX, tilesY, 1u);
        }
        return true;
    }

    bool VisibilityBufferPass::DeclareDeferredLightingReads(RenderGraph& graph,
                                                            std::string_view passName,
                                                            const VisResolveDispatchInputs& inputs,
                                                            const RHI::RHIBuffer* clusterHeaderBuf,
                                                            const RHI::RHIBuffer* clusterGridBuf,
                                                            const RHI::RHIBuffer* clusterIndicesBuf,
                                                            const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsTwoStageResolveAvailable() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        bool ok = graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(passName, slot.DeferredLightCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto gtaoSRV = inputs.ForwardOcclusionSRV ? inputs.ForwardOcclusionSRV : white->GetSRV();
        auto gtaoDepthSRV = inputs.ForwardOcclusionDepthSRV ? inputs.ForwardOcclusionDepthSRV : white->GetSRV();
        auto probe0 = inputs.ReflectionProbeCubeSRVs[0] ? inputs.ReflectionProbeCubeSRVs[0] : pref;
        auto probe1 = inputs.ReflectionProbeCubeSRVs[1] ? inputs.ReflectionProbeCubeSRVs[1] : pref;
        auto probe2 = inputs.ReflectionProbeCubeSRVs[2] ? inputs.ReflectionProbeCubeSRVs[2] : pref;
        auto probe3 = inputs.ReflectionProbeCubeSRVs[3] ? inputs.ReflectionProbeCubeSRVs[3] : pref;
        auto oct0 = inputs.ReflectionProbeOctSRVs[0] ? inputs.ReflectionProbeOctSRVs[0] : black->GetSRV();
        auto oct1 = inputs.ReflectionProbeOctSRVs[1] ? inputs.ReflectionProbeOctSRVs[1] : black->GetSRV();
        auto oct2 = inputs.ReflectionProbeOctSRVs[2] ? inputs.ReflectionProbeOctSRVs[2] : black->GetSRV();
        auto oct3 = inputs.ReflectionProbeOctSRVs[3] ? inputs.ReflectionProbeOctSRVs[3] : black->GetSRV();
        auto ddgiIrrad = inputs.DDGIIrradianceSRV ? inputs.DDGIIrradianceSRV : white->GetSRV();
        auto ddgiDist = inputs.DDGIDistanceSRV ? inputs.DDGIDistanceSRV : white->GetSRV();

        const nri::Descriptor* readDescs[] = {
            inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(),
            inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(),
            inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(),
            inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(),
            inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(),
            inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(),
            inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(),
            irr, pref, lut, casDepth, locDepth,
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV(),
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc, ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            transparentBlack->GetSRV(),
            froxel
        };
        for (const nri::Descriptor* d : readDescs) {
            if (d) ok = ok && graph.DeclareRead(passName, d);
        }
        if (clusterHeaderBuf && clusterHeaderBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterHeaderBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterGridBuf && clusterGridBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterGridBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterIndicesBuf && clusterIndicesBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterIndicesBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterLightsBuf && clusterLightsBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterLightsBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        const bool hasLiveVSM = inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
                                inputs.VSMPageTable && inputs.VSMPageTable->IsValid() &&
                                inputs.VSMViewDescs && inputs.VSMViewDescs->IsValid() &&
                                inputs.VSMReceiverCBV != nullptr;
        if (hasLiveVSM) {
            ok = ok && graph.DeclareRead(passName, inputs.VSMReceiverCBV);
            ok = ok && graph.DeclareRead(passName, inputs.VSMPhysicalPages->GetSRV());
            ok = ok && graph.DeclareBuffer(passName, inputs.VSMPageTable->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            ok = ok && graph.DeclareBuffer(passName, inputs.VSMViewDescs->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        } else {
            ok = ok && graph.DeclareRead(passName, m_FallbackVSMCB.GetCBV());
            ok = ok && graph.DeclareRead(passName, m_FallbackUIntSRV.GetSRV());
        }
        ok = ok && graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        return ok;
    }

    bool VisibilityBufferPass::RecordDeferredLighting(RHI::RHICommandBuffer& commands,
                                                      const VisResolveDispatchInputs& inputs) {
        if (!IsTwoStageResolveAvailable() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (!m_PreparedFrame && !BeginFrame()) return false;
        if (!inputs.SceneDepth || !inputs.OutHDRColor ||
            !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3]) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT: missing required GBuffer, depth, or HDR output.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!slot.DeferredLightCB.UpdateData(&inputs.ResolveConstants, sizeof(VisResolveConstants))) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT: failed uploading VisResolveConstants.";
            return false;
        }

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto gtaoSRV = inputs.ForwardOcclusionSRV ? inputs.ForwardOcclusionSRV : white->GetSRV();
        auto gtaoDepthSRV = inputs.ForwardOcclusionDepthSRV ? inputs.ForwardOcclusionDepthSRV : white->GetSRV();
        auto probe0 = inputs.ReflectionProbeCubeSRVs[0] ? inputs.ReflectionProbeCubeSRVs[0] : pref;
        auto probe1 = inputs.ReflectionProbeCubeSRVs[1] ? inputs.ReflectionProbeCubeSRVs[1] : pref;
        auto probe2 = inputs.ReflectionProbeCubeSRVs[2] ? inputs.ReflectionProbeCubeSRVs[2] : pref;
        auto probe3 = inputs.ReflectionProbeCubeSRVs[3] ? inputs.ReflectionProbeCubeSRVs[3] : pref;
        auto oct0 = inputs.ReflectionProbeOctSRVs[0] ? inputs.ReflectionProbeOctSRVs[0] : black->GetSRV();
        auto oct1 = inputs.ReflectionProbeOctSRVs[1] ? inputs.ReflectionProbeOctSRVs[1] : black->GetSRV();
        auto oct2 = inputs.ReflectionProbeOctSRVs[2] ? inputs.ReflectionProbeOctSRVs[2] : black->GetSRV();
        auto oct3 = inputs.ReflectionProbeOctSRVs[3] ? inputs.ReflectionProbeOctSRVs[3] : black->GetSRV();
        auto ddgiIrrad = inputs.DDGIIrradianceSRV ? inputs.DDGIIrradianceSRV : white->GetSRV();
        auto ddgiDist = inputs.DDGIDistanceSRV ? inputs.DDGIDistanceSRV : white->GetSRV();

        std::vector<nri::Descriptor*> dlHdrUAV = { inputs.OutHDRColor->GetUAV() };
        std::vector<nri::Descriptor*> dlReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> dlSRVs = {
            inputs.GBuffer[0]->GetSRV(),
            inputs.GBuffer[1]->GetSRV(),
            inputs.GBuffer[2]->GetSRV(),
            inputs.GBuffer[3]->GetSRV(),
            irr, pref, lut, casDepth, locDepth,
            inputs.SceneDepth->GetSRV()
        };
        std::vector<nri::Descriptor*> space3SRVs = {
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV()
        };
        std::vector<nri::Descriptor*> space4SRVs = {
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc,
            ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            transparentBlack->GetSRV(),
            transparentBlack->GetSRV(),
            transparentBlack->GetSRV()
        };
        std::vector<nri::Descriptor*> space5SRVs = { froxel, froxel };

        const bool hasLiveVSM = inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
                                inputs.VSMPageTable && inputs.VSMPageTable->IsValid() &&
                                inputs.VSMViewDescs && inputs.VSMViewDescs->IsValid() &&
                                inputs.VSMReceiverCBV != nullptr;
        std::vector<nri::Descriptor*> dlVsmCBVs = {
            hasLiveVSM ? inputs.VSMReceiverCBV : m_FallbackVSMCB.GetCBV()
        };
        std::vector<nri::Descriptor*> dlVsmTexSRVs = {
            hasLiveVSM ? inputs.VSMPhysicalPages->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> dlVsmBufSRVs = {
            hasLiveVSM ? inputs.VSMPageTable->GetSRV() : m_FallbackZeroUIntBuf.GetSRV(),
            hasLiveVSM ? inputs.VSMViewDescs->GetSRV() : m_FallbackZeroUIntBuf.GetSRV()
        };

        if (!pool->UpdateTextureRange(slot.DeferredLightSpace2Set, 0u, 0u, dlHdrUAV) ||
            !pool->UpdateTextureRange(slot.DeferredLightSpace2Set, 1u, 0u, dlReflUAVs) ||
            !pool->UpdateTextureRange(slot.DeferredLightSpace2Set, 2u, 0u, dlSRVs) ||
            !pool->UpdateBufferRange(slot.DeferredLightSpace2Set, 3u, 0u, dlVsmCBVs) ||
            !pool->UpdateTextureRange(slot.DeferredLightSpace2Set, 4u, 0u, dlVsmTexSRVs) ||
            !pool->UpdateBufferRange(slot.DeferredLightSpace2Set, 5u, 0u, dlVsmBufSRVs) ||
            !pool->UpdateBufferRange(slot.DeferredLightSpace3Set, 0u, 0u, space3SRVs) ||
            !pool->UpdateTextureRange(slot.DeferredLightSpace4Set, 0u, 0u, space4SRVs) ||
            !pool->UpdateTextureRange(slot.DeferredLightSpace5Set, 0u, 0u, space5SRVs)) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT: failed updating descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.DeferredLightCB.AcquireLease());
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_DeferredLightLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.DeferredLightSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.DeferredLightSpace3Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.DeferredLightSpace4Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 3u, slot.DeferredLightSpace5Set, nri::BindPoint::COMPUTE);

        commands.SetRootDescriptor(0u, slot.DeferredLightCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1u, inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(2u, inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(3u, inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(4u, inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(5u, inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(6u, inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(7u, inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        commands.SetPipeline(m_DeferredLightPSO);
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        commands.Dispatch((w + kVisBinTileSize - 1u) / kVisBinTileSize,
                          (h + kVisBinTileSize - 1u) / kVisBinTileSize, 1u);
        return true;
    }

    bool VisibilityBufferPass::RecordBinnedMaterialEvaluate(RHI::RHICommandBuffer& commands,
                                                            const VisResolveDispatchInputs& inputs,
                                                            RHI::RHIBindlessRegistry& bindless) {
        if (!IsTwoStageMaterialEvalAvailable() || !m_BinningAvailable || !m_PreparedBinning ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() || !inputs.VisBuffer || !inputs.SceneDepth ||
            !inputs.GeometryArena || !inputs.Instances ||
            !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3] ||
            !bindless.IsInitialized()) {
            m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: missing initialized binning state or GBuffer inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!UpdateMatEvalBindings(slot, *pool, inputs, bindless, slot.BinTileListBuffer, slot.BinTelemetryBuffer)) {
            return false;
        }

        commands.KeepAlive(slot.BinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTelemetryBuffer.AcquireLease());
        BindMatEvalState(commands, slot, *pool, inputs);

        const uint32_t modeFlags = inputs.HasBinModeFlagsOverride
            ? (inputs.BinModeFlagsOverride | kVisResolveBinFlagBinnedDispatch)
            : m_PreparedBinModeFlags;

        for (uint32_t s = 0u; s < kVisBinTotalDispatchSlots; ++s) {
            nri::Pipeline* pso = (s < kVisBinFamilyCount) ? m_BinnedMatEvalPSOs[s] : m_MatEvalPSO;
            if (!pso) {
                m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: null pipeline for slot " + std::to_string(s);
                return false;
            }
            VisResolveBinPushConstants push{};
            push.FamilySlot = s;
            push.TileListOffset = s * m_PreparedBinTileCapacity;
            push.ModeFlags = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute
                ? modeFlags
                : (modeFlags & ~kVisResolveBinFlagEnableWave);
            push.TileCapacity = m_PreparedBinTileCapacity;

            commands.SetPipeline(pso);
            commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.BinArgsBuffer, static_cast<uint64_t>(s) * sizeof(VisBinDispatchArg))) {
                m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: RecordDispatchIndirect failed for slot " + std::to_string(s);
                return false;
            }
        }

        for (const auto& mg : inputs.MaterialGraphDispatches) {
            if (!mg.Pipeline || mg.LayoutHash32 == 0u) continue;
            commands.KeepAlive(mg.PipelineLease);
            commands.SetPipeline(mg.Pipeline);
            VisResolveBinPushConstants mgPush{};
            mgPush.FamilySlot = mg.LayoutHash32;
            mgPush.TileListOffset = kVisBinGenericSlot * m_PreparedBinTileCapacity;
            mgPush.ModeFlags = (RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute
                ? modeFlags
                : (modeFlags & ~kVisResolveBinFlagEnableWave)) & ~kVisResolveBinFlagRecordWaveStats;
            mgPush.TileCapacity = m_PreparedBinTileCapacity;
            commands.SetRootConstants(0u, &mgPush, sizeof(mgPush), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.BinArgsBuffer, static_cast<uint64_t>(kVisBinGenericSlot) * sizeof(VisBinDispatchArg))) {
                m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: RecordDispatchIndirect failed for MaterialGraph dispatch.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::DeclareBinClassifyReads(RenderGraph& graph,
                                                       std::string_view classifyPassName,
                                                       const VisResolveDispatchInputs& inputs) const {
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BinArgsBuffer.IsValid() || !slot.BinTileListBuffer.IsValid() || !slot.BinTelemetryBuffer.IsValid()) {
            return false;
        }
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(classifyPassName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(classifyPassName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(classifyPassName, slot.BinCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(classifyPassName, slot.BinArgsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinArgs") &&
                  graph.DeclareBuffer(classifyPassName, slot.BinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinTileList") &&
                  graph.DeclareBuffer(classifyPassName, slot.BinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinTelemetry") &&
                  graph.DeclareBuffer(classifyPassName, slot.WaveTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisWaveTelemetry");
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        return ok;
    }

    bool VisibilityBufferPass::DeclareBinnedIndirectBufferReads(RenderGraph& graph,
                                                                std::string_view passName) const {
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        return graph.DeclareBuffer(passName, slot.BinArgsBuffer.AcquireLease(), RHI::RHIAccess::ArgumentBuffer,
                                   RenderGraph::Access::Read, true, "VisBinArgs") &&
               graph.DeclareBuffer(passName, slot.BinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisBinTileList") &&
               graph.DeclareBuffer(passName, slot.BinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisBinTelemetry");
    }

    bool VisibilityBufferPass::PrepareBinnedResolve(const VisResolveDispatchInputs& inputs,
                                                    uint32_t specializedBinCap,
                                                    uint32_t tileCapacityOverride,
                                                    uint32_t resolveBinModeFlags) {
        if (!IsValid() || !EnsureBinnedResolveInitialized()) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t totalTiles = std::max(1u, tileX * tileY);
        const uint32_t effectiveTileCap = (tileCapacityOverride > 0u)
            ? tileCapacityOverride
            : std::max(m_Desc.BinningTileCapacity, totalTiles);

        if (!EnsureBinningSlotBuffers(slot, m_ActiveSlot, effectiveTileCap)) {
            return false;
        }

        const uint32_t resolveFlags = inputs.ResolveConstants.ConfigParams.y;
        uint32_t binFlags = 0u;
        if ((resolveFlags & kVisResolveFlagWriteReceiverOutputs) != 0u) {
            binFlags |= kVisBinClassifyFlagWriteEmptyClear;
        }
        if ((resolveFlags & kVisResolveFlagHasPrevCorrespondence) != 0u) {
            binFlags |= kVisBinClassifyFlagHasPrevCorr;
        }
        if ((resolveFlags & kVisResolveFlagWriteScratchAlphaMask) != 0u) {
            binFlags |= kVisBinClassifyFlagScratchAlpha;
        }
        if ((resolveFlags & kVisResolveFlagDepthOwnerCheck) != 0u) {
            binFlags |= kVisBinClassifyFlagDepthOwnerCheck;
        }
        if ((resolveFlags & kVisResolveFlagWriteReflectionOutputs) != 0u) {
            binFlags |= kVisBinClassifyFlagWriteReflection;
        }

        VisBinConstants binCB{};
        binCB.Width = w;
        binCB.Height = h;
        binCB.TileCountX = tileX;
        binCB.TileCountY = tileY;
        binCB.DrawRecordCount = inputs.ResolveConstants.ConfigParams.x;
        binCB.SpecializedBinCap = (specializedBinCap > 0u) ? specializedBinCap : effectiveTileCap;
        binCB.TotalTileCapacity = effectiveTileCap;
        binCB.Flags = binFlags;
        if (!slot.BinCB.UpdateData(&binCB, sizeof(binCB))) {
            m_BinningDiagnostic = "VIS_BINNING_PREPARE: failed uploading VisBinConstants.";
            return false;
        }

        uint32_t effectiveModeFlags = resolveBinModeFlags | kVisResolveBinFlagBinnedDispatch;
        if (!RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute) {
            effectiveModeFlags &= ~kVisResolveBinFlagEnableWave;
        }
        m_PreparedBinTileCapacity = effectiveTileCap;
        m_PreparedBinModeFlags = effectiveModeFlags;
        m_PreparedBinning = true;
        return true;
    }

    bool VisibilityBufferPass::DeclareBinnedResolvePasses(RenderGraph& graph,
                                                          std::string_view classifyPassName,
                                                          std::string_view resolvePassName,
                                                          const VisResolveDispatchInputs& inputs,
                                                          const RHI::RHIBuffer* clusterHeaderBuf,
                                                          const RHI::RHIBuffer* clusterGridBuf,
                                                          const RHI::RHIBuffer* clusterIndicesBuf,
                                                          const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsValid() || !m_BinningAvailable || !inputs.VisBuffer || !inputs.SceneDepth ||
            !inputs.GeometryArena || !inputs.Instances || !inputs.OutHDRColor ||
            m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BinArgsBuffer.IsValid() || !slot.BinTileListBuffer.IsValid() || !slot.BinTelemetryBuffer.IsValid()) {
            return false;
        }

        // Pass 1: Tile Material Bin Classify + Empty Sky Clear
        {
            const auto visRes = graph.Import(std::string(classifyPassName) + "_VisSRV", inputs.VisBuffer->GetNative(), true);
            const bool preserveColor = (inputs.ResolveConstants.ConfigParams.y & kVisResolveFlagDepthOwnerCheck) != 0u;
            const auto hdrRes = graph.Import(std::string(classifyPassName) + "_HDR", inputs.OutHDRColor->GetNative(), preserveColor);

            std::vector<RenderGraph::Use> usages = {
                { visRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
                { hdrRes, RHI::RHIResourceLayout::ShaderResourceStorage,
                  preserveColor ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write, RenderGraph::Load::None }
            };
            std::unordered_set<nri::Texture*> declaredTextures;
            declaredTextures.insert(inputs.VisBuffer->GetNative());
            declaredTextures.insert(inputs.OutHDRColor->GetNative());

            auto addFallbackUAV = [&](const RHI::RHITexture* tex, const RHI::RHITexture& fallback, const char* suffix) {
                const RHI::RHITexture* target = (tex && tex->IsValid()) ? tex : &fallback;
                if (target->IsValid() && declaredTextures.insert(target->GetNative()).second) {
                    const auto r = graph.Import(std::string(classifyPassName) + suffix, target->GetNative(), false);
                    usages.push_back({ r, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
                }
            };
            addFallbackUAV(inputs.OutReceiverNormal, m_FallbackFloatUAV, "_RecNrm");
            addFallbackUAV(inputs.OutReceiverMaterial, m_FallbackFloatUAV, "_RecMat");
            addFallbackUAV(inputs.OutReceiverMotionValidity, m_FallbackFloatUAV, "_RecMot");
            addFallbackUAV(inputs.OutCorrespondenceID, m_FallbackUIntUAV, "_CorrID");
            auto addReflectionUAV = [&](const RHI::RHITexture* tex, const char* suffix) {
                const RHI::RHITexture* target = (tex && tex->IsValid()) ? tex : &m_FallbackFloatUAV;
                if (target->IsValid() && declaredTextures.insert(target->GetNative()).second) {
                    const auto r = graph.Import(std::string(classifyPassName) + suffix, target->GetNative(), preserveColor);
                    usages.push_back({ r, RHI::RHIResourceLayout::ShaderResourceStorage,
                                       preserveColor ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write,
                                       RenderGraph::Load::None });
                }
            };
            addReflectionUAV(inputs.OutReflectionEnvironment, "_ReflEnv");
            addReflectionUAV(inputs.OutReflectionResponse, "_ReflResp");

            graph.AddPass(std::string(classifyPassName), usages);
        }

        // Pass 2: Binned Visibility Resolve (Indirect Dispatch per Material Family)
        if (!DeclareResolveCore(graph, resolvePassName, inputs, true,
                                clusterHeaderBuf, clusterGridBuf, clusterIndicesBuf, clusterLightsBuf)) {
            return false;
        }
        return DeclareBinnedResolveReads(graph, classifyPassName, resolvePassName, inputs,
                                         clusterHeaderBuf, clusterGridBuf, clusterIndicesBuf, clusterLightsBuf);
    }

    bool VisibilityBufferPass::DeclareBinnedResolveReads(RenderGraph& graph,
                                                         std::string_view classifyPassName,
                                                         std::string_view resolvePassName,
                                                         const VisResolveDispatchInputs& inputs,
                                                         const RHI::RHIBuffer* clusterHeaderBuf,
                                                         const RHI::RHIBuffer* clusterGridBuf,
                                                         const RHI::RHIBuffer* clusterIndicesBuf,
                                                         const RHI::RHIBuffer* clusterLightsBuf) const {
        return DeclareBinClassifyReads(graph, classifyPassName, inputs) &&
               DeclareResolveReads(graph, resolvePassName, inputs,
                                   clusterHeaderBuf, clusterGridBuf, clusterIndicesBuf, clusterLightsBuf) &&
               DeclareBinnedIndirectBufferReads(graph, resolvePassName);
    }

    bool VisibilityBufferPass::RecordBinClassify(RHI::RHICommandBuffer& commands,
                                                 const VisResolveDispatchInputs& inputs,
                                                 RHI::RHIBindlessRegistry& bindless) {
        if (!IsValid() || !m_BinningAvailable || !m_PreparedBinning || !commands.IsRecording() ||
            m_ActiveSlot >= m_Slots.size() || !inputs.VisBuffer || !inputs.OutHDRColor || !bindless.IsInitialized()) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: missing initialized binning state or inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        std::vector<nri::Descriptor*> waveClearUAVs = { slot.WaveTelemetryBuffer.GetUAV() };
        if (!pool->UpdateBufferRange(slot.WaveClearSpace2Set, 0u, 0u, waveClearUAVs)) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: failed updating wave telemetry clear descriptor.";
            return false;
        }

        std::vector<nri::Descriptor*> binSpace2UAVs = {
            inputs.OutHDRColor->GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> binSpace2UAVBufs = {
            slot.BinArgsBuffer.GetUAV(),
            slot.BinTileListBuffer.GetUAV(),
            slot.BinTelemetryBuffer.GetUAV()
        };
        std::vector<nri::Descriptor*> binSpace2ReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> binSpace2GBuf2UAVs = {
            (inputs.GBuffer[2] && inputs.GBuffer[2]->IsValid()) ? inputs.GBuffer[2]->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> binSpace8Tex = { inputs.VisBuffer->GetSRV() };
        std::vector<nri::Descriptor*> binSpace8Buf = { recBuf.GetSRV() };

        if (!pool->UpdateTextureRange(slot.BinningSpace2Set, 0u, 0u, binSpace2UAVs) ||
            !pool->UpdateBufferRange(slot.BinningSpace2Set, 1u, 0u, binSpace2UAVBufs) ||
            !pool->UpdateTextureRange(slot.BinningSpace2Set, 2u, 0u, binSpace2ReflUAVs) ||
            !pool->UpdateTextureRange(slot.BinningSpace2Set, 3u, 0u, binSpace2GBuf2UAVs) ||
            !pool->UpdateTextureRange(slot.BinningSpace8Set, 0u, 0u, binSpace8Tex) ||
            !pool->UpdateBufferRange(slot.BinningSpace8Set, 1u, 0u, binSpace8Buf) ||
            !pool->UpdateStructuredBuffer(slot.BinningSpace9Set, 0u, 0u, bindless.GetMaterialHeapBuffer().GetSRV())) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: failed updating binning descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
        commands.KeepAlive(slot.BinCB.AcquireLease());
        commands.KeepAlive(slot.BinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTelemetryBuffer.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());

        // Clear wave telemetry buffer first
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WaveClearLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.WaveClearSpace2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_WaveClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_BinningLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.BinningSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.BinningSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.BinningSpace9Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.BinCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // 1. CSBinClear
        commands.SetPipeline(m_BinClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 2. CSBinClassify
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.SetPipeline(m_BinClassifyPSO);
        commands.Dispatch(tileX, tileY, 1u);

        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 3. CSBinFinalize
        commands.SetPipeline(m_BinFinalizePSO);
        commands.Dispatch(1u, 1u, 1u);
        return true;
    }

    bool VisibilityBufferPass::RecordBinnedResolveDispatch(RHI::RHICommandBuffer& commands,
                                                           const VisResolveDispatchInputs& inputs,
                                                           RHI::RHIBindlessRegistry& bindless) {
        if (!IsValid() || !m_BinningAvailable || !m_PreparedBinning || !commands.IsRecording() ||
            m_ActiveSlot >= m_Slots.size() || !inputs.VisBuffer || !inputs.SceneDepth ||
            !inputs.GeometryArena || !inputs.Instances || !inputs.OutHDRColor || !bindless.IsInitialized()) {
            m_BinningDiagnostic = "VIS_BIN_RESOLVE_DISPATCH: missing initialized binning state or resolve inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!UpdateCommonResolveBindings(slot, *pool, inputs, bindless, slot.BinTileListBuffer, slot.BinTelemetryBuffer)) {
            return false;
        }

        commands.KeepAlive(slot.BinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTelemetryBuffer.AcquireLease());
        BindCommonResolveState(commands, slot, *pool, inputs);

        const uint32_t modeFlags = inputs.HasBinModeFlagsOverride
            ? (inputs.BinModeFlagsOverride | kVisResolveBinFlagBinnedDispatch)
            : m_PreparedBinModeFlags;

        for (uint32_t s = 0u; s < kVisBinTotalDispatchSlots; ++s) {
            nri::Pipeline* pso = (s < kVisBinFamilyCount) ? m_BinnedFamilyPSOs[s] : m_ResolvePSO;
            if (!pso) {
                m_BinningDiagnostic = "VIS_BIN_RESOLVE_DISPATCH: null pipeline for slot " + std::to_string(s);
                return false;
            }
            VisResolveBinPushConstants push{};
            push.FamilySlot = s;
            push.TileListOffset = s * m_PreparedBinTileCapacity;
            push.ModeFlags = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute
                ? modeFlags
                : (modeFlags & ~kVisResolveBinFlagEnableWave);
            push.TileCapacity = m_PreparedBinTileCapacity;

            commands.SetPipeline(pso);
            commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.BinArgsBuffer, static_cast<uint64_t>(s) * sizeof(VisBinDispatchArg))) {
                m_BinningDiagnostic = "VIS_BIN_RESOLVE_DISPATCH: RecordDispatchIndirect failed for slot " + std::to_string(s);
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::RecordBinnedResolve(RHI::RHICommandBuffer& commands,
                                                   const VisResolveDispatchInputs& inputs,
                                                   RHI::RHIBindlessRegistry& bindless) {
        if (!RecordBinClassify(commands, inputs, bindless)) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ArgumentBuffer,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::Indirect);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ShaderResourceRead,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ShaderResourceRead,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.WaveTelemetryBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionTexture(inputs.OutHDRColor->GetNative(),
                                   RHI::RHIResourceLayout::ShaderResourceStorage,
                                   RHI::RHIResourceLayout::ShaderResourceStorage);
        auto transitionOptUAV = [&](const RHI::RHITexture* tex) {
            if (tex && tex->IsValid()) {
                commands.TransitionTexture(tex->GetNative(),
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
            }
        };
        transitionOptUAV(inputs.OutReceiverNormal);
        transitionOptUAV(inputs.OutReceiverMaterial);
        transitionOptUAV(inputs.OutReceiverMotionValidity);
        transitionOptUAV(inputs.OutCorrespondenceID);

        return RecordBinnedResolveDispatch(commands, inputs, bindless);
    }

    bool VisibilityBufferPass::ReadbackWaveTelemetry(uint32_t& outFastExecutions, uint32_t& outSlowFallbacks) const {
        outFastExecutions = 0u;
        outSlowFallbacks = 0u;
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.WaveTelemetryBuffer.IsValid()) {
            return false;
        }
        if (!RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = 16ull;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisWaveTelemetryReadback";
        RHI::RHIBuffer rb;
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *slot.WaveTelemetryBuffer.GetNative(), 0ull, 16ull);
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        uint32_t words[4]{};
        void* mapped = rb.Map();
        if (!mapped) {
            return false;
        }
        std::memcpy(words, mapped, sizeof(words));
        rb.Unmap();
        outFastExecutions = words[0];
        outSlowFallbacks = words[1];
        return true;
    }

    bool VisibilityBufferPass::ReadbackBinnedTelemetry(VisBinTelemetry& outTelemetry) const {
        outTelemetry = {};
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BinTelemetryBuffer.IsValid() || !slot.WaveTelemetryBuffer.IsValid()) {
            return false;
        }
        if (!RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = sizeof(VisBinTelemetry) + 16ull;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisBinTelemetryReadback";
        RHI::RHIBuffer rb;
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *slot.BinTelemetryBuffer.GetNative(), 0ull, sizeof(VisBinTelemetry));
        cmd.CopyBuffer(*rb.GetNative(), sizeof(VisBinTelemetry), *slot.WaveTelemetryBuffer.GetNative(), 0ull, 16ull);
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        const uint8_t* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) {
            return false;
        }
        std::memcpy(&outTelemetry, mapped, sizeof(VisBinTelemetry));
        uint32_t waveWords[4]{};
        std::memcpy(waveWords, mapped + sizeof(VisBinTelemetry), sizeof(waveWords));
        rb.Unmap();
        outTelemetry.WaveFastPathExecutions = waveWords[0];
        outTelemetry.WaveSlowFallbackExecutions = waveWords[1];
        return true;
    }

    void VisibilityBufferPass::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_PreparedFrame = false;
        m_PreparedBinning = false;
    }

    bool VisibilityBufferPass::DeclareStage1ExtractReads(RenderGraph& graph,
                                                          std::string_view passName,
                                                          const VisStage1ExtractDispatchInputs& inputs) const {
        if (!IsValid() || !IsStage1ExtractAvailable() || !inputs.VisBuffer || !inputs.VisBuffer->IsValid() ||
            m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        const auto& arenaBuf = (inputs.GeometryArena && inputs.GeometryArena->IsValid()) ? *inputs.GeometryArena : m_FallbackZeroUIntBuf;
        const auto& deformBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? *inputs.DeformedArena : m_FallbackZeroUIntBuf;
        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        bool ok = graph.DeclareBuffer(passName, slot.Stage1ExtractCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        if (arenaBuf.IsValid()) ok = ok && graph.DeclareBuffer(passName, arenaBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (deformBuf.IsValid() && &deformBuf != &arenaBuf) ok = ok && graph.DeclareBuffer(passName, deformBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (instBuf.IsValid()) ok = ok && graph.DeclareBuffer(passName, instBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (recBuf.IsValid()) ok = ok && graph.DeclareBuffer(passName, recBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (!inputs.WPOExtractDispatches.empty()) {
            if (inputs.WindCBV) {
                ok = ok && graph.DeclareRead(passName, inputs.WindCBV);
            } else if (slot.WindCB.IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, slot.WindCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
            }
            if (inputs.Bindless && inputs.Bindless->IsInitialized()) {
                ok = ok && graph.DeclareBuffer(passName, inputs.Bindless->GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                if (inputs.Bindless->GetMaterialGraphParamHeapBuffer().IsValid()) {
                    ok = ok && graph.DeclareBuffer(passName, inputs.Bindless->GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                }
                for (nri::Descriptor* texSRV : inputs.Bindless->CollectActiveTextureSRVs()) {
                    if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
                }
            }
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordStage1Extract(RHI::RHICommandBuffer& commands,
                                                   const VisStage1ExtractDispatchInputs& inputs) {
        if (!IsValid() || !IsStage1ExtractAvailable() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() ||
            !inputs.VisBuffer || !inputs.VisBuffer->IsValid() ||
            !inputs.OutReceiverGeometricNormal || !inputs.OutReceiverGeometricNormal->IsValid() ||
            !inputs.OutReceiverLayerMask || !inputs.OutReceiverLayerMask->IsValid() ||
            inputs.Width == 0u || inputs.Height == 0u) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) return false;
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.Stage1ExtractSpace8Set || !slot.Stage1ExtractSpace2Set) return false;

        struct alignas(16) Stage1ExtractCBData {
            glm::mat4 ViewProjection{ 1.0f };
            glm::uvec4 DimsAndCount{ 0u, 0u, 0u, 0u };
            glm::vec4 TimeParams{ 0.0f, 0.0f, 0.0f, 0.0f };
        } cbData{};
        cbData.ViewProjection = inputs.ViewProjection;
        cbData.DimsAndCount = glm::uvec4(inputs.Width, inputs.Height, inputs.DrawRecordCount, 0u);
        cbData.TimeParams = glm::vec4(inputs.TimeSeconds, inputs.TimeSeconds, 0.0f, 0.0f);
        if (!slot.Stage1ExtractCB.UpdateData(&cbData, sizeof(cbData))) {
            return false;
        }

        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        const auto& arenaBuf = (inputs.GeometryArena && inputs.GeometryArena->IsValid()) ? *inputs.GeometryArena : m_FallbackZeroUIntBuf;
        const auto& deformBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? *inputs.DeformedArena : m_FallbackZeroUIntBuf;
        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        const std::vector<nri::Descriptor*> space8TexSRVs = { inputs.VisBuffer->GetSRV() };
        const std::vector<nri::Descriptor*> space8BufSRVs = { arenaBuf.GetSRV(), instBuf.GetSRV(), recBuf.GetSRV(), deformBuf.GetSRV() };
        const std::vector<nri::Descriptor*> space2UAVs = {
            inputs.OutReceiverGeometricNormal->GetUAV(),
            inputs.OutReceiverLayerMask->GetUAV()
        };
        if (!pool->UpdateTextureRange(slot.Stage1ExtractSpace8Set, 0u, 0u, space8TexSRVs) ||
            !pool->UpdateBufferRange(slot.Stage1ExtractSpace8Set, 1u, 0u, space8BufSRVs) ||
            !pool->UpdateTextureRange(slot.Stage1ExtractSpace2Set, 0u, 0u, space2UAVs)) {
            return false;
        }

        commands.KeepAlive(slot.Stage1ExtractCB.AcquireLease());
        commands.KeepAlive(arenaBuf.AcquireLease());
        commands.KeepAlive(deformBuf.AcquireLease());
        commands.KeepAlive(instBuf.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Stage1ExtractLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Stage1ExtractSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Stage1ExtractSpace2Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.Stage1ExtractCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_Stage1ExtractPSO);
        const uint32_t gx = (inputs.Width + 7u) / 8u;
        const uint32_t gy = (inputs.Height + 7u) / 8u;
        commands.Dispatch(gx, gy, 1u);

        if (!inputs.WPOExtractDispatches.empty() && IsStage1ExtractWPOAvailable() &&
            inputs.Bindless && inputs.Bindless->IsInitialized() &&
            slot.Stage1ExtractWPOSpace8Set && slot.Stage1ExtractWPOSpace2Set && slot.Stage1ExtractWPOSpace9Set) {
            bool hasLiveWPOPipeline = false;
            for (const auto& wpo : inputs.WPOExtractDispatches) {
                if (wpo.Pipeline && wpo.LayoutHash32 != 0u) {
                    hasLiveWPOPipeline = true;
                    break;
                }
            }
            if (hasLiveWPOPipeline) {
                if (!pool->UpdateTextureRange(slot.Stage1ExtractWPOSpace8Set, 0u, 0u, space8TexSRVs) ||
                    !pool->UpdateBufferRange(slot.Stage1ExtractWPOSpace8Set, 1u, 0u, space8BufSRVs) ||
                    !pool->UpdateTextureRange(slot.Stage1ExtractWPOSpace2Set, 0u, 0u, space2UAVs) ||
                    !inputs.Bindless->PopulateSpace9DescriptorSet(*pool, slot.Stage1ExtractWPOSpace9Set)) {
                    return false;
                }

                commands.TransitionTexture(inputs.OutReceiverGeometricNormal->GetNative(),
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
                commands.TransitionTexture(inputs.OutReceiverLayerMask->GetNative(),
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);

                commands.KeepAlive(inputs.Bindless->GetMaterialHeapBuffer().AcquireLease());
                if (inputs.Bindless->GetMaterialGraphParamHeapBuffer().IsValid()) {
                    commands.KeepAlive(inputs.Bindless->GetMaterialGraphParamHeapBuffer().AcquireLease());
                }
                if (!inputs.WindCBV && slot.WindCB.IsValid()) {
                    commands.KeepAlive(slot.WindCB.AcquireLease());
                }

                commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Stage1ExtractWPOLayout);
                pool->Bind(commands.GetNative());
                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Stage1ExtractWPOSpace8Set, nri::BindPoint::COMPUTE);
                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Stage1ExtractWPOSpace2Set, nri::BindPoint::COMPUTE);
                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.Stage1ExtractWPOSpace9Set, nri::BindPoint::COMPUTE);
                commands.SetRootDescriptor(0u, slot.Stage1ExtractCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                commands.SetRootDescriptor(1u, inputs.WindCBV ? inputs.WindCBV : slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

                for (const auto& wpo : inputs.WPOExtractDispatches) {
                    if (!wpo.Pipeline || wpo.LayoutHash32 == 0u) continue;
                    const uint32_t wpoPush[4] = { wpo.LayoutHash32, 0u, 0u, 0u };
                    commands.KeepAlive(wpo.PipelineLease);
                    commands.SetPipeline(wpo.Pipeline);
                    commands.SetRootConstants(0u, wpoPush, sizeof(wpoPush), nri::BindPoint::COMPUTE);
                    commands.Dispatch(gx, gy, 1u);
                }
            }
        }
        return commands.IsRecording();
    }

} // namespace Kite
