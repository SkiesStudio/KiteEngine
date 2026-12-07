#include "VFXTranslucentPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    bool VFXTranslucentPass::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;

        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreateSharedResources(device)) {
            Shutdown();
            return false;
        }

        // Pre-create common pipelines across all 5 blend modes + reactive
        for (uint8_t bm = 0; bm <= static_cast<uint8_t>(VFXBlendMode::PremultipliedAlpha); ++bm) {
            const auto mode = static_cast<VFXBlendMode>(bm);
            if (!GetOrCreatePipeline(mode, nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT, 1, false) ||
                !GetOrCreatePipeline(mode, nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1, false)) {
                Shutdown();
                return false;
            }
        }
        if (!GetOrCreatePipeline(VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, nri::Format::D32_SFLOAT, 1, true)) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void VFXTranslucentPass::Shutdown() {
        m_PreTransparentStage.ClearFrameInputs();
        m_PostTransparentStage.ClearFrameInputs();
        m_PreparedDraws.clear();
        for (auto& slot : m_Slots) {
            if (slot.TrackedGpuBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, slot.TrackedGpuBytes);
                slot.TrackedGpuBytes = 0ull;
            }
        }
        m_Slots.clear();
        for (auto& off : m_OffscreenTargets) {
            off.ColorTex.Shutdown();
            off.LinearDepthTex.Shutdown();
            off.DepthTex.Shutdown();
            off.Width = 0u;
            off.Height = 0u;
        }
        m_GraphPolicySamplers.clear();
        m_GraphShadowSampler.Shutdown();
        m_GraphDefaultSampler.Shutdown();
        m_DummyDecalHashTexture.Shutdown();
        m_DisabledProbeCBV.Shutdown();
        m_DisabledDDGICBV.Shutdown();
        m_DisabledFogCBV.Shutdown();
        m_DummyClusterLightsBuffer.Shutdown();
        m_DummyClusterIndicesBuffer.Shutdown();
        m_DummyClusterGridBuffer.Shutdown();
        m_DummyClusterHeaderBuffer.Shutdown();
        m_DummyCustomDataBuffer.Shutdown();
        m_DummyRibbonBuffer.Shutdown();
        m_QuadIndexBuffer.Shutdown();
        m_OffscreenLayout.Shutdown();
        m_VelocityParticlePipelineLayout.Shutdown();
        m_PipelineLayout.Shutdown();
        m_VertexShader = {};
        m_RibbonVertexShader = {};
        m_MeshVertexShader = {};
        m_PixelShader = {};
        m_ReactivePixelShader = {};
        m_NormalPixelShader = {};
        m_ReceiverPrepPixelShader = {};
        m_VelocityMeshVertexShader = {};
        m_VelocityMeshPixelShader = {};
        m_OffscreenFullscreenVS = {};
        m_OffscreenDepthDownsamplePS = {};
        m_OffscreenBilateralCompositePS = {};
        m_ReflectionAudit = {};
        m_ActiveSlot = 0;
        m_LastDrawCallCount = 0;
        m_LastRenderedParticleCount = 0;
        m_LastOffscreenDrawCount = 0;
        m_LastFullResDrawCount = 0;
        m_PreparedThisView = false;
        m_PreparedGeometryThisView = false;
        m_Device = nullptr;
        m_Initialized = false;
    }

    bool VFXTranslucentPass::CompileShaders(RHIDevice& device) {
        std::string source;
        std::filesystem::path sourcePath;
        if (!LoadSceneShaderSource("VFXParticleUber.hlsl", sourcePath, source, "VFXTranslucentPass")) {
            return false;
        }

        RHIShaderReflection vsRefl;
        RHIShaderReflection psRefl;
        if (!CompileSceneShaderEntry(device, source, sourcePath, "VSMain", RHIShaderStage::Vertex,
                                     m_VertexShader, "VFXTranslucentPass VS", {}, &vsRefl) ||
            !CompileSceneShaderEntry(device, source, sourcePath, "VSMainRibbon", RHIShaderStage::Vertex,
                                     m_RibbonVertexShader, "VFXTranslucentPass VSRibbon") ||
            !CompileSceneShaderEntry(device, source, sourcePath, "VSMainMesh", RHIShaderStage::Vertex,
                                     m_MeshVertexShader, "VFXTranslucentPass VSMesh") ||
            !CompileSceneShaderEntry(device, source, sourcePath, "PSMain", RHIShaderStage::Fragment,
                                     m_PixelShader, "VFXTranslucentPass PS", {}, &psRefl) ||
            !CompileSceneShaderEntry(device, source, sourcePath, "PSReactive", RHIShaderStage::Fragment,
                                     m_ReactivePixelShader, "VFXTranslucentPass PSReactive") ||
            !CompileSceneShaderEntry(device, source, sourcePath, "PSNormal", RHIShaderStage::Fragment,
                                     m_NormalPixelShader, "VFXTranslucentPass PSNormal") ||
            !CompileSceneShaderEntry(device, source, sourcePath, "PSReceiverPrep", RHIShaderStage::Fragment,
                                     m_ReceiverPrepPixelShader, "VFXTranslucentPass PSReceiverPrep")) {
            return false;
        }

        std::filesystem::path velPath;
        std::string velSource;
        if (!LoadSceneShaderSource("Velocity.hlsl", velPath, velSource, "VFXTranslucentPass::Velocity") ||
            !CompileSceneShaderEntry(device, velSource, velPath, "VSMeshParticle", RHIShaderStage::Vertex,
                                     m_VelocityMeshVertexShader, "VFXTranslucentPass Velocity Mesh VS",
                                     {{"KITE_PARTICLE_MESH_VERTEX", "1"}}) ||
            !CompileSceneShaderEntry(device, velSource, velPath, "PSMesh", RHIShaderStage::Fragment,
                                     m_VelocityMeshPixelShader, "VFXTranslucentPass Velocity Mesh PS")) {
            return false;
        }

        std::filesystem::path offPath;
        std::string offSource;
        if (!LoadSceneShaderSource("VFXOffscreenComposite.hlsl", offPath, offSource, "VFXTranslucentPass::Offscreen") ||
            !CompileSceneShaderEntry(device, offSource, offPath, "VSMainFullscreen", RHIShaderStage::Vertex,
                                     m_OffscreenFullscreenVS, "VFXTranslucentPass Offscreen VS") ||
            !CompileSceneShaderEntry(device, offSource, offPath, "PSDownsampleDepth", RHIShaderStage::Fragment,
                                     m_OffscreenDepthDownsamplePS, "VFXTranslucentPass Offscreen DepthDS PS") ||
            !CompileSceneShaderEntry(device, offSource, offPath, "PSBilateralComposite", RHIShaderStage::Fragment,
                                     m_OffscreenBilateralCompositePS, "VFXTranslucentPass Offscreen Composite PS")) {
            return false;
        }

        // Reflect & audit space7 contract and root signature DWORD budget (<= 64 DWORDs, 0 push constants)
        m_ReflectionAudit = {};
        m_ReflectionAudit.RootConstantCount = 0;
        m_ReflectionAudit.RootDescriptorCount = 6; // b0, b1, b2, b6, b7, b8
        m_ReflectionAudit.DescriptorSetCount = 5;  // space1, space2, space5, space7, space3
        m_ReflectionAudit.TotalRootSignatureDwords =
            m_ReflectionAudit.RootConstantCount +
            m_ReflectionAudit.RootDescriptorCount * 2u +
            m_ReflectionAudit.DescriptorSetCount * 1u;

        auto inspectBindings = [&](const RHIShaderReflection& refl) {
            for (const auto& res : refl.Resources) {
                if (res.Space == 7u && res.Type == RHIResourceType::StructuredBuffer) {
                    if (res.BindPoint == 0u) m_ReflectionAudit.HasSpace7Particles = true;
                    else if (res.BindPoint == 1u) m_ReflectionAudit.HasSpace7DrawIndices = true;
                    else if (res.BindPoint == 2u) m_ReflectionAudit.HasSpace7RibbonNodes = true;
                    else if (res.BindPoint == 3u) m_ReflectionAudit.HasSpace7EmitterHeaders = true;
                }
            }
        };
        inspectBindings(vsRefl);
        inspectBindings(psRefl);

        m_ReflectionAudit.Valid =
            m_ReflectionAudit.TotalRootSignatureDwords <= 64u &&
            m_ReflectionAudit.HasSpace7Particles &&
            m_ReflectionAudit.HasSpace7DrawIndices &&
            m_ReflectionAudit.HasSpace7EmitterHeaders;
        if (!m_ReflectionAudit.Valid) {
            m_ReflectionAudit.Error = "VFXTranslucentPass: space7 reflection or root signature audit failed";
            KITE_CORE_ERROR("{0}", m_ReflectionAudit.Error);
            return false;
        }
        return true;
    }

    bool VFXTranslucentPass::CreatePipelineLayout() {
        // Zero Push Constants (0/128B Vulkan limit).
        // 6 Root CBVs on space0 -> 12 DWORDs
        nri::RootDescriptorDesc rootDescs[6]{};
        rootDescs[0] = {0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::ALL};             // b0: VFXDrawConstants
        rootDescs[1] = {1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::ALL};             // b1: SceneConstants
        rootDescs[2] = {2u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b2: MultiLightBuffer
        rootDescs[3] = {6u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b6: ReflectionProbeBuffer
        rootDescs[4] = {7u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b7: VolumetricFogConstants
        rootDescs[5] = {8u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b8: DDGIConstants

        nri::RootSamplerDesc rootSamplers[2]{};
        rootSamplers[0].registerIndex = 0u;
        rootSamplers[0].desc = RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();
        rootSamplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootSamplers[1].registerIndex = 1u;
        rootSamplers[1].desc = RHISamplerDesc::Bilinear(RHIAddressMode::Repeat).ToNRIDesc();
        rootSamplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;

        // Set 0 -> space1 (Particle textures t0..t1)
        nri::DescriptorRangeDesc space1Range{};
        space1Range.baseRegisterIndex = 0u;
        space1Range.descriptorNum = 2u;
        space1Range.descriptorType = nri::DescriptorType::TEXTURE;
        space1Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space1Range.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        // Set 1 -> space2 (IBL t0..t2 + OpaqueSceneColor/Depth t5..t6)
        nri::DescriptorRangeDesc space2Ranges[2]{};
        space2Ranges[0].baseRegisterIndex = 0u;
        space2Ranges[0].descriptorNum = 3u;
        space2Ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        space2Ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space2Ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        space2Ranges[1].baseRegisterIndex = 5u;
        space2Ranges[1].descriptorNum = 2u;
        space2Ranges[1].descriptorType = nri::DescriptorType::TEXTURE;
        space2Ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space2Ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        // Set 2 -> space5 (FroxelFog t0..t1 + CloudShadowMap t2)
        nri::DescriptorRangeDesc space5Range{};
        space5Range.baseRegisterIndex = 0u;
        space5Range.descriptorNum = 3u;
        space5Range.descriptorType = nri::DescriptorType::TEXTURE;
        space5Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space5Range.flags = nri::DescriptorRangeBits::NONE;

        // Set 3 -> space7 (Vertex-pulling buffers t0..t4)
        nri::DescriptorRangeDesc space7Range{};
        space7Range.baseRegisterIndex = 0u;
        space7Range.descriptorNum = 5u;
        space7Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        space7Range.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        space7Range.flags = nri::DescriptorRangeBits::NONE;

        // Set 4 -> space3 (Clustered lighting SRVs t1..t4)
        nri::DescriptorRangeDesc space3Range{};
        space3Range.baseRegisterIndex = 1u;
        space3Range.descriptorNum = 4u;
        space3Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        space3Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space3Range.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorSetDesc sets[5]{};
        sets[0] = {1u, &space1Range, 1u};
        sets[1] = {2u, space2Ranges, 2u};
        sets[2] = {5u, &space5Range, 1u};
        sets[3] = {7u, &space7Range, 1u};
        sets[4] = {3u, &space3Range, 1u};

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootConstants = nullptr;
        layoutDesc.rootConstantNum = 0u;
        layoutDesc.rootDescriptors = rootDescs;
        layoutDesc.rootDescriptorNum = 6u;
        layoutDesc.rootSamplers = rootSamplers;
        layoutDesc.rootSamplerNum = 2u;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 5u;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_PipelineLayout.Init(layoutDesc)) {
            return false;
        }

        // Dedicated pipeline layout for 64B indexed mesh particle motion vectors (Velocity.hlsl)
        // Uses matching space1 (Set 0) and space7 (Set 1) layouts so FrameSlot::DescriptorPool binds directly.
        nri::RootDescriptorDesc velRoots[3]{};
        velRoots[0] = {1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER}; // b1: VelocitySceneConstants
        velRoots[1] = {3u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b3: MaterialConstants
        velRoots[2] = {11u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER};  // b11: VFXDrawConstants

        nri::RootSamplerDesc velSampler{};
        velSampler.registerIndex = 0u;
        velSampler.desc = RHISamplerDesc::Anisotropic16x().ToNRIDesc();
        velSampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorRangeDesc velSpace2Range{};
        velSpace2Range.baseRegisterIndex = 0u;
        velSpace2Range.descriptorNum = 2u;
        velSpace2Range.descriptorType = nri::DescriptorType::TEXTURE;
        velSpace2Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        velSpace2Range.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc velSets[3]{};
        velSets[0] = {1u, &space1Range, 1u};
        velSets[1] = {7u, &space7Range, 1u};
        velSets[2] = {2u, &velSpace2Range, 1u};

        nri::PipelineLayoutDesc velLayoutDesc{};
        velLayoutDesc.rootRegisterSpace = 0u;
        velLayoutDesc.rootConstants = nullptr;
        velLayoutDesc.rootConstantNum = 0u;
        velLayoutDesc.rootDescriptors = velRoots;
        velLayoutDesc.rootDescriptorNum = 3u;
        velLayoutDesc.rootSamplers = &velSampler;
        velLayoutDesc.rootSamplerNum = 1u;
        velLayoutDesc.descriptorSets = velSets;
        velLayoutDesc.descriptorSetNum = 3u;
        velLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_VelocityParticlePipelineLayout.Init(velLayoutDesc)) {
            return false;
        }

        // Dedicated pipeline layout for Half/Quarter-Res DepthDownsample & Bilateral Composite
        nri::RootDescriptorDesc offRoot{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER };
        nri::DescriptorRangeDesc offSpace1Range{};
        offSpace1Range.baseRegisterIndex = 0u;
        offSpace1Range.descriptorNum = 3u; // t0=OffColor, t1=FullDepth, t2=OffLinearDepth
        offSpace1Range.descriptorType = nri::DescriptorType::TEXTURE;
        offSpace1Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        offSpace1Range.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        nri::DescriptorSetDesc offSet{ 1u, &offSpace1Range, 1u };
        nri::PipelineLayoutDesc offLayoutDesc{};
        offLayoutDesc.rootRegisterSpace = 0u;
        offLayoutDesc.rootDescriptors = &offRoot;
        offLayoutDesc.rootDescriptorNum = 1u;
        offLayoutDesc.descriptorSets = &offSet;
        offLayoutDesc.descriptorSetNum = 1u;
        offLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_OffscreenLayout.Init(offLayoutDesc);
    }

    bool VFXTranslucentPass::CreateSharedResources(RHIDevice& device) {
        const std::array<uint16_t, 6> quadIndices = {0u, 1u, 2u, 2u, 3u, 0u};
        if (!m_QuadIndexBuffer.Init(RHIBufferDesc::Index(
                sizeof(quadIndices), RHIMemoryLocation::HostUpload, "VFX_QuadIndexBuffer"), quadIndices.data())) {
            return false;
        }
        const VFXRibbonNode dummyRibbon{};
        if (!m_DummyRibbonBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXRibbonNode), false, RHIMemoryLocation::HostUpload, "VFX_DummyRibbon"), &dummyRibbon)) {
            return false;
        }
        const glm::vec4 dummyCustom{0.0f};
        if (!m_DummyCustomDataBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(glm::vec4), false, RHIMemoryLocation::HostUpload, "VFX_DummyCustomData"), &dummyCustom)) {
            return false;
        }
        const ClusterLightHeader disabledClusterHdr{};
        const uint32_t disabledClusterCell[4]{ 0u, 0u, kClusterNoOverflow, 0u };
        const uint32_t disabledClusterIndex = 0u;
        const ClusteredLightRecord disabledClusterLight{};
        if (!m_DummyClusterHeaderBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(ClusterLightHeader), false, RHIMemoryLocation::HostUpload, "VFX_DummyClusterHdr"), &disabledClusterHdr) ||
            !m_DummyClusterGridBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(ClusterGridCell), false, RHIMemoryLocation::HostUpload, "VFX_DummyClusterGrid"), disabledClusterCell) ||
            !m_DummyClusterIndicesBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHIMemoryLocation::HostUpload, "VFX_DummyClusterIdx"), &disabledClusterIndex) ||
            !m_DummyClusterLightsBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(ClusteredLightRecord), false, RHIMemoryLocation::HostUpload, "VFX_DummyClusterLights"), &disabledClusterLight)) {
            return false;
        }
        const RHIVolumetricFogConstants disabledFog{};
        if (!m_DisabledFogCBV.Init(RHIBufferDesc::Constant(
                sizeof(disabledFog), RHIMemoryLocation::HostUpload, "VFX_DisabledFogCBV"), &disabledFog)) {
            return false;
        }
        const RHIDDGIConstants disabledDDGI{};
        if (!m_DisabledDDGICBV.Init(RHIBufferDesc::Constant(
                sizeof(disabledDDGI), RHIMemoryLocation::HostUpload, "VFX_DisabledDDGICBV"), &disabledDDGI)) {
            return false;
        }
        const RHIReflectionProbeBufferData disabledProbes{};
        if (!m_DisabledProbeCBV.Init(RHIBufferDesc::Constant(
                sizeof(disabledProbes), RHIMemoryLocation::HostUpload, "VFX_DisabledProbeCBV"), &disabledProbes)) {
            return false;
        }
        {
            RHITextureDesc hashDesc{};
            hashDesc.Width = 1u;
            hashDesc.Height = 1u;
            hashDesc.Format = RHITextureFormat::R32_UINT;
            hashDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            hashDesc.DebugName = "VFX_DummyDecalHash";
            if (!m_DummyDecalHashTexture.Init(hashDesc)) {
                return false;
            }
            uint32_t zeroHash = 0u;
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = &zeroHash;
            sub.sliceNum = 1u;
            sub.rowPitch = sizeof(uint32_t);
            sub.slicePitch = sizeof(uint32_t);
            nri::TextureUploadDesc upload{};
            upload.subresources = &sub;
            upload.texture = m_DummyDecalHashTexture.GetNative();
            upload.planes = nri::PlaneBits::COLOR;
            upload.after.access = nri::AccessBits::SHADER_RESOURCE;
            upload.after.layout = nri::Layout::SHADER_RESOURCE;
            upload.after.stages = nri::StageBits::FRAGMENT_SHADER;
            if (RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                return false;
            }
        }

        if (!m_GraphDefaultSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::Repeat)) ||
            !m_GraphShadowSampler.Init(RHISamplerDesc::ShadowPCF())) {
            return false;
        }
        for (const ShaderSamplerPolicy policy : {
                ShaderSamplerPolicy::LinearRepeat,
                ShaderSamplerPolicy::LinearClamp,
                ShaderSamplerPolicy::PointRepeat,
                ShaderSamplerPolicy::PointClamp}) {
            const auto desc = MaterialSamplerDescription(policy);
            if (!desc || !m_GraphPolicySamplers[policy].Init(*desc)) {
                return false;
            }
        }

        m_Slots.resize(4);
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (!InitSlot(i)) {
                return false;
            }
        }
        (void)device;
        return true;
    }

    bool VFXTranslucentPass::InitSlot(size_t idx) {
        auto& slot = m_Slots[idx];
        const std::string suffix = "Slot" + std::to_string(idx);

        slot.ParticleCapacity = 256u;
        slot.IndexCapacity = 256u;
        slot.HeaderCapacity = 32u;
        slot.CustomDataCapacity = 16u;
        slot.DrawSliceCapacity = 32u;
        slot.RibbonNodeCapacity = 64u;
        slot.RibbonIndexCapacity = 128u;
        slot.VelocityMatSliceCapacity = 16u;

        if (!slot.ParticlesBuffer.Init(RHIBufferDesc::Structured(
                slot.ParticleCapacity, sizeof(VFXRenderParticle), false,
                RHIMemoryLocation::HostUpload, "VFX_Particles_" + suffix)) ||
            !slot.IndicesBuffer.Init(RHIBufferDesc::Structured(
                slot.IndexCapacity, sizeof(uint32_t), false,
                RHIMemoryLocation::HostUpload, "VFX_DrawIndices_" + suffix)) ||
            !slot.HeadersBuffer.Init(RHIBufferDesc::Structured(
                slot.HeaderCapacity, sizeof(VFXEmitterHeader), false,
                RHIMemoryLocation::HostUpload, "VFX_Headers_" + suffix)) ||
            !slot.CustomDataBuffer.Init(RHIBufferDesc::Structured(
                slot.CustomDataCapacity, sizeof(glm::vec4), false,
                RHIMemoryLocation::HostUpload, "VFX_CustomData_" + suffix)) ||
            !slot.DrawCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                slot.DrawSliceCapacity, sizeof(VFXDrawConstants),
                RHIMemoryLocation::HostUpload, "VFX_DrawCBV_" + suffix)) ||
            !slot.RibbonNodesBuffer.Init(RHIBufferDesc::Structured(
                slot.RibbonNodeCapacity, sizeof(VFXRibbonNode), false,
                RHIMemoryLocation::HostUpload, "VFX_RibbonNodes_" + suffix)) ||
            !slot.RibbonIndexBuffer.Init(RHIBufferDesc::Index(
                slot.RibbonIndexCapacity * sizeof(uint32_t),
                RHIMemoryLocation::HostUpload, "VFX_RibbonIB_" + suffix)) ||
            !slot.VelocityMatBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                slot.VelocityMatSliceCapacity, sizeof(RHIMaterialConstants),
                RHIMemoryLocation::HostUpload, "VFX_VelMat_" + suffix))) {
            return false;
        }

        RHIDescriptorPoolDesc poolDesc = RHIDescriptorPoolDesc::Tier2Bindless(1024u, 256u);
        poolDesc.MaxStructuredBuffers = 512u;
        poolDesc.MaxSamplers = 0u;
        poolDesc.DebugName = "VFXDescriptorPool_" + suffix;
        if (!slot.DescriptorPool.Init(poolDesc)) {
            return false;
        }

        RHIDescriptorPoolDesc graphPoolDesc = RHIDescriptorPoolDesc::Tier2Bindless(1024u, 512u);
        graphPoolDesc.MaxStructuredBuffers = 512u;
        graphPoolDesc.MaxSamplers = 128u;
        graphPoolDesc.MaxConstantBuffers = 256u;
        graphPoolDesc.DebugName = "VFXGraphDescriptorPool_" + suffix;
        if (!slot.GraphDescriptorPool.Init(graphPoolDesc)) {
            return false;
        }

        slot.Space2Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1u);
        slot.Space5Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2u);
        slot.Space7Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 3u);
        slot.Space3Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 4u);
        slot.VelocitySpace2Set = slot.DescriptorPool.AllocateDescriptorSet(m_VelocityParticlePipelineLayout, 2u);
        if (!slot.Space2Set || !slot.Space3Set || !slot.Space5Set || !slot.Space7Set || !slot.VelocitySpace2Set ||
            !slot.DescriptorPool.UpdateTextureRange(slot.VelocitySpace2Set, 0u, 0u,
                { m_DummyDecalHashTexture.GetSRV(), m_DummyDecalHashTexture.GetSRV() }) ||
            !slot.DescriptorPool.UpdateBufferRange(slot.Space3Set, 0u, 0u, {
                m_DummyClusterHeaderBuffer.GetSRV(),
                m_DummyClusterGridBuffer.GetSRV(),
                m_DummyClusterIndicesBuffer.GetSRV(),
                m_DummyClusterLightsBuffer.GetSRV() })) {
            return false;
        }
        if (!slot.OffscreenCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                8u, sizeof(VFXOffscreenCompositeConstants), RHIMemoryLocation::HostUpload,
                "VFX_OffscreenCBV_" + suffix))) {
            return false;
        }
        {
            RHIDescriptorPoolDesc offPoolDesc{};
            offPoolDesc.MaxDescriptorSets = 8u;
            offPoolDesc.MaxTextures = 24u;
            offPoolDesc.DebugName = "VFXOffscreenDescPool_" + suffix;
            if (!slot.OffscreenDescPool.Init(offPoolDesc)) {
                return false;
            }
            for (size_t oi = 0u; oi < 4u; ++oi) {
                slot.OffscreenDSSets[oi] = slot.OffscreenDescPool.AllocateDescriptorSet(m_OffscreenLayout, 0u);
                slot.OffscreenCompSets[oi] = slot.OffscreenDescPool.AllocateDescriptorSet(m_OffscreenLayout, 0u);
                if (!slot.OffscreenDSSets[oi] || !slot.OffscreenCompSets[oi]) {
                    return false;
                }
            }
        }
        UpdateSlotTelemetry(slot);
        return RefreshSpace7Set(slot);
    }

    void VFXTranslucentPass::UpdateSlotTelemetry(FrameSlot& slot) {
        const uint64_t newBytes =
            slot.ParticlesBuffer.GetSize() +
            slot.IndicesBuffer.GetSize() +
            slot.HeadersBuffer.GetSize() +
            slot.CustomDataBuffer.GetSize() +
            slot.DrawCBVBuffer.GetSize() +
            slot.RibbonNodesBuffer.GetSize() +
            slot.RibbonIndexBuffer.GetSize() +
            slot.VelocityMatBuffer.GetSize();
        if (newBytes > slot.TrackedGpuBytes) {
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VFXPools, newBytes - slot.TrackedGpuBytes);
        } else if (slot.TrackedGpuBytes > newBytes) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, slot.TrackedGpuBytes - newBytes);
        }
        slot.TrackedGpuBytes = newBytes;
    }

    bool VFXTranslucentPass::UpdateSpace3Set(FrameSlot& slot, const SceneFrameState& fs) {
        if (!m_Device || !slot.Space3Set) {
            return false;
        }
        const bool hasSceneSRVs = fs.ClusterHeaderSRV && fs.ClusterGridSRV &&
                                  fs.ClusterIndicesSRV && fs.ClusterLightsSRV;
        nri::Descriptor* hdrSRV = hasSceneSRVs ? fs.ClusterHeaderSRV : m_DummyClusterHeaderBuffer.GetSRV();
        nri::Descriptor* gridSRV = hasSceneSRVs ? fs.ClusterGridSRV : m_DummyClusterGridBuffer.GetSRV();
        nri::Descriptor* idxSRV = hasSceneSRVs ? fs.ClusterIndicesSRV : m_DummyClusterIndicesBuffer.GetSRV();
        nri::Descriptor* lightsSRV = hasSceneSRVs ? fs.ClusterLightsSRV : m_DummyClusterLightsBuffer.GetSRV();
        if (!hdrSRV || !gridSRV || !idxSRV || !lightsSRV) {
            return false;
        }

        const std::array<RHIResourceHandle, 4> handles = {
            m_Device->GetResources().AcquireNative(hdrSRV).GetHandle(),
            m_Device->GetResources().AcquireNative(gridSRV).GetHandle(),
            m_Device->GetResources().AcquireNative(idxSRV).GetHandle(),
            m_Device->GetResources().AcquireNative(lightsSRV).GetHandle()
        };
        if (handles == slot.BoundSpace3SRVs) {
            return true;
        }
        if (!slot.DescriptorPool.UpdateBufferRange(slot.Space3Set, 0u, 0u, {
                hdrSRV, gridSRV, idxSRV, lightsSRV })) {
            return false;
        }
        slot.BoundSpace3SRVs = handles;
        return true;
    }

    bool VFXTranslucentPass::DeclareSpace3Reads(RenderGraph& graph,
                                                  const char* passName,
                                                  const SceneFrameState& fs,
                                                  const FrameSlot& activeSlot) const {
        if (!activeSlot.Space3Set || !graph.DeclareRead(passName, activeSlot.Space3Set)) {
            return false;
        }
        if (fs.ClusterCuller && fs.ClusterHeaderSRV && fs.ClusterGridSRV &&
            fs.ClusterIndicesSRV && fs.ClusterLightsSRV) {
            return fs.ClusterCuller->DeclareConsumerReads(graph, passName, fs.UseClusteredLighting);
        }
        return graph.DeclareBuffer(passName, m_DummyClusterHeaderBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, m_DummyClusterGridBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, m_DummyClusterIndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, m_DummyClusterLightsBuffer.AcquireLease(), RHIAccess::ShaderResourceRead);
    }

    bool VFXTranslucentPass::RefreshSpace7Set(FrameSlot& slot) {
        if (!slot.Space7Set ||
            !slot.ParticlesBuffer.IsValid() || !slot.IndicesBuffer.IsValid() ||
            !slot.HeadersBuffer.IsValid() ||
            !m_DummyRibbonBuffer.IsValid() || !m_DummyCustomDataBuffer.IsValid()) {
            return false;
        }
        nri::Descriptor* ribbonSRV = slot.RibbonNodesBuffer.IsValid()
            ? slot.RibbonNodesBuffer.GetSRV()
            : m_DummyRibbonBuffer.GetSRV();
        nri::Descriptor* customSRV = slot.CustomDataBuffer.IsValid()
            ? slot.CustomDataBuffer.GetSRV()
            : m_DummyCustomDataBuffer.GetSRV();
        return slot.DescriptorPool.UpdateBufferRange(slot.Space7Set, 0u, 0u, {
            slot.ParticlesBuffer.GetSRV(),
            slot.IndicesBuffer.GetSRV(),
            ribbonSRV,
            slot.HeadersBuffer.GetSRV(),
            customSRV
        });
    }

    bool VFXTranslucentPass::IsSlotBusy(RHIDevice& device, const FrameSlot& slot) const {
        if (!slot.DescriptorPool.IsValid() || !slot.GraphDescriptorPool.IsValid()) return true;
        if (slot.LastUsedToken && !device.IsCompleted(slot.LastUsedToken)) return true;
        return slot.DescriptorPool.IsInUse() ||
               slot.GraphDescriptorPool.IsInUse() ||
               device.GetResources().IsInUse(slot.ParticlesBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.IndicesBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.HeadersBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.CustomDataBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.DrawCBVBuffer.AcquireLease()) ||
               (slot.RibbonNodesBuffer.IsValid() && device.GetResources().IsInUse(slot.RibbonNodesBuffer.AcquireLease())) ||
               (slot.RibbonIndexBuffer.IsValid() && device.GetResources().IsInUse(slot.RibbonIndexBuffer.AcquireLease())) ||
               (slot.VelocityMatBuffer.IsValid() && device.GetResources().IsInUse(slot.VelocityMatBuffer.AcquireLease()));
    }

    bool VFXTranslucentPass::BeginFrame() {
        m_PreparedThisView = false;
        m_PreparedGeometryThisView = false;
        m_PreparedDraws.clear();
        m_LastDrawCallCount = 0;
        m_LastRenderedParticleCount = 0;
        m_LastOffscreenDrawCount = 0;
        m_LastFullResDrawCount = 0;
        if (!m_Initialized || !m_Device || m_Slots.empty()) return false;

        m_Device->PollCompletedSubmissions();
        for (size_t offset = 0; offset < m_Slots.size(); ++offset) {
            const size_t idx = (m_ActiveSlot + offset) % m_Slots.size();
            if (!IsSlotBusy(*m_Device, m_Slots[idx])) {
                m_ActiveSlot = idx;
                return true;
            }
        }

        // Grow slot ring cleanly if more overlapping views are active
        if (m_Slots.size() < 8u) {
            const size_t newIdx = m_Slots.size();
            m_Slots.emplace_back();
            if (!InitSlot(newIdx)) {
                m_Slots.pop_back();
                return false;
            }
            m_ActiveSlot = newIdx;
            return true;
        }

        const size_t fallbackIdx = (m_ActiveSlot + 1u) % m_Slots.size();
        if (m_Slots[fallbackIdx].LastUsedToken) {
            m_Device->WaitForCompletion(m_Slots[fallbackIdx].LastUsedToken);
        }
        m_ActiveSlot = fallbackIdx;
        return !IsSlotBusy(*m_Device, m_Slots[m_ActiveSlot]);
    }

    void VFXTranslucentPass::StampCompletion(RHICompletionToken token) {
        m_PreparedThisView = false;
        m_PreparedGeometryThisView = false;
        m_PreparedDraws.clear();
        if (!m_Initialized || !token || m_ActiveSlot >= m_Slots.size()) return;
        auto& slot = m_Slots[m_ActiveSlot];
        if (slot.NeedsCompletionStamp) {
            slot.LastUsedToken = token;
            slot.NeedsCompletionStamp = false;
        }
        m_ActiveSlot = (m_ActiveSlot + 1u) % m_Slots.size();
    }

    bool VFXTranslucentPass::EnsureSlotParticleCapacity(FrameSlot& slot, uint32_t requiredCount, bool& outAllocFailed) {
        outAllocFailed = false;
        if (requiredCount <= slot.ParticleCapacity && slot.ParticlesBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 256u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXRenderParticle), false,
                RHIMemoryLocation::HostUpload,
                "VFX_Particles_Slot" + std::to_string(m_ActiveSlot)))) {
            outAllocFailed = true;
            return false;
        }
        slot.ParticlesBuffer = std::move(replacement);
        slot.ParticleCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotIndexCapacity(FrameSlot& slot, uint32_t requiredCount) {
        if (requiredCount <= slot.IndexCapacity && slot.IndicesBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 256u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(uint32_t), false,
                RHIMemoryLocation::HostUpload,
                "VFX_DrawIndices_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.IndicesBuffer = std::move(replacement);
        slot.IndexCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotHeaderCapacity(FrameSlot& slot, uint32_t requiredCount) {
        if (requiredCount <= slot.HeaderCapacity && slot.HeadersBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 32u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXEmitterHeader), false,
                RHIMemoryLocation::HostUpload,
                "VFX_Headers_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.HeadersBuffer = std::move(replacement);
        slot.HeaderCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotCustomDataCapacity(FrameSlot& slot, uint32_t requiredCount) {
        if (requiredCount <= slot.CustomDataCapacity && slot.CustomDataBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 16u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(glm::vec4), false,
                RHIMemoryLocation::HostUpload,
                "VFX_CustomData_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.CustomDataBuffer = std::move(replacement);
        slot.CustomDataCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotDrawCBCapacity(FrameSlot& slot, uint32_t requiredSlices) {
        if (requiredSlices <= slot.DrawSliceCapacity && slot.DrawCBVBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredSlices, 32u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::DynamicConstantPool(
                newCap, sizeof(VFXDrawConstants),
                RHIMemoryLocation::HostUpload,
                "VFX_DrawCBV_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.DrawCBVBuffer = std::move(replacement);
        slot.DrawSliceCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return true;
    }

    bool VFXTranslucentPass::EnsureSlotRibbonNodeCapacity(FrameSlot& slot, uint32_t requiredNodes) {
        if (requiredNodes <= slot.RibbonNodeCapacity && slot.RibbonNodesBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredNodes, 64u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXRibbonNode), false,
                RHIMemoryLocation::HostUpload,
                "VFX_RibbonNodes_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.RibbonNodesBuffer = std::move(replacement);
        slot.RibbonNodeCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotRibbonIndexCapacity(FrameSlot& slot, uint32_t requiredIndices) {
        if (requiredIndices <= slot.RibbonIndexCapacity && slot.RibbonIndexBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredIndices, 128u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Index(
                static_cast<size_t>(newCap) * sizeof(uint32_t),
                RHIMemoryLocation::HostUpload,
                "VFX_RibbonIB_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.RibbonIndexBuffer = std::move(replacement);
        slot.RibbonIndexCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return true;
    }

    bool VFXTranslucentPass::EnsureSlotVelocityMatCapacity(FrameSlot& slot, uint32_t requiredSlices) {
        if (requiredSlices <= slot.VelocityMatSliceCapacity && slot.VelocityMatBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredSlices, 16u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::DynamicConstantPool(
                newCap, sizeof(RHIMaterialConstants),
                RHIMemoryLocation::HostUpload,
                "VFX_VelMat_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.VelocityMatBuffer = std::move(replacement);
        slot.VelocityMatSliceCapacity = newCap;
        UpdateSlotTelemetry(slot);
        return true;
    }

    nri::Pipeline* VFXTranslucentPass::GetOrCreatePipeline(VFXBlendMode blendMode,
                                                             nri::Format colorFormat,
                                                             nri::Format depthFormat,
                                                             uint8_t sampleCount,
                                                             bool reactivePass,
                                                             VFXGeometryMode geometryMode,
                                                             bool normalPass,
                                                             CullMode cull,
                                                             bool depthWrite,
                                                             bool reflectionTerms,
                                                             bool sssTerms,
                                                             bool reverseWinding,
                                                             bool receiverPrepPass,
                                                             bool depthEqual,
                                                             bool offscreenAccum) {
        const RHIShaderBytecode* vsBytecode = &m_VertexShader;
        if (geometryMode == VFXGeometryMode::Ribbon) {
            vsBytecode = &m_RibbonVertexShader;
        } else if (geometryMode == VFXGeometryMode::Mesh) {
            vsBytecode = &m_MeshVertexShader;
        }
        const RHIShaderBytecode& psBytecode = receiverPrepPass
            ? m_ReceiverPrepPixelShader
            : (normalPass
                ? m_NormalPixelShader
                : (reactivePass ? m_ReactivePixelShader : m_PixelShader));

        if (!m_PipelineLayout.IsValid() || !vsBytecode->IsValid() || !psBytecode.IsValid()) {
            return nullptr;
        }

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        gfxDesc.Shaders = {*vsBytecode, psBytecode};

        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        if (geometryMode == VFXGeometryMode::Mesh) {
            if (cull == CullMode::Back) gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            else if (cull == CullMode::Front) gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
            else gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        } else {
            gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gfxDesc.Rasterizer.FrontCounterClockwise = false;
        }

        gfxDesc.DepthStencil.DepthTestEnable = true;
        if (receiverPrepPass) {
            gfxDesc.DepthStencil.DepthWriteEnable = true;
            gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
        } else if (normalPass) {
            gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
            gfxDesc.DepthStencil.DepthCompareOp = depthWrite ? nri::CompareOp::GREATER : nri::CompareOp::GREATER_EQUAL;
        } else if (depthEqual && !reactivePass) {
            gfxDesc.DepthStencil.DepthWriteEnable = false;
            gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::EQUAL;
        } else {
            const bool writeDepth = !reactivePass && (blendMode == VFXBlendMode::Cutout || depthWrite);
            gfxDesc.DepthStencil.DepthWriteEnable = writeDepth;
            gfxDesc.DepthStencil.DepthCompareOp = (geometryMode == VFXGeometryMode::Mesh && writeDepth)
                ? nri::CompareOp::GREATER
                : nri::CompareOp::GREATER_EQUAL;
        }
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;

        if (receiverPrepPass) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
            gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT, nri::Format::R32_UINT };
            gfxDesc.SampleCount = sampleCount;
            gfxDesc.VertexInput = (geometryMode == VFXGeometryMode::Mesh)
                ? VertexLayoutContract::GetCanonicalVertexInputDesc()
                : RHIVertexInputDesc{};
            return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        }

        RHIBlendAttachmentDesc blendDesc;
        if (normalPass) {
            blendDesc = RHIBlendAttachmentDesc::Opaque();
        } else if (reactivePass) {
            blendDesc.BlendEnabled = true;
            blendDesc.SrcColor = nri::BlendFactor::ONE;
            blendDesc.DstColor = nri::BlendFactor::ONE;
            blendDesc.ColorOp = nri::BlendOp::MAX;
            blendDesc.SrcAlpha = nri::BlendFactor::ONE;
            blendDesc.DstAlpha = nri::BlendFactor::ONE;
            blendDesc.AlphaOp = nri::BlendOp::MAX;
        } else {
            switch (blendMode) {
                case VFXBlendMode::Additive:
                    if (offscreenAccum) {
                        blendDesc.BlendEnabled = true;
                        blendDesc.SrcColor = nri::BlendFactor::SRC_ALPHA;
                        blendDesc.DstColor = nri::BlendFactor::ONE;
                        blendDesc.ColorOp = nri::BlendOp::ADD;
                        blendDesc.SrcAlpha = nri::BlendFactor::ZERO;
                        blendDesc.DstAlpha = nri::BlendFactor::ONE;
                        blendDesc.AlphaOp = nri::BlendOp::ADD;
                    } else {
                        blendDesc = RHIBlendAttachmentDesc::Additive();
                    }
                    break;
                case VFXBlendMode::PremultipliedAlpha:
                    blendDesc = RHIBlendAttachmentDesc::PremultipliedAlpha();
                    if (offscreenAccum) {
                        blendDesc.SrcAlpha = nri::BlendFactor::ZERO;
                    }
                    break;
                case VFXBlendMode::Multiply:
                    blendDesc.BlendEnabled = true;
                    blendDesc.SrcColor = nri::BlendFactor::DST_COLOR;
                    blendDesc.DstColor = nri::BlendFactor::ZERO;
                    blendDesc.ColorOp = nri::BlendOp::ADD;
                    blendDesc.SrcAlpha = nri::BlendFactor::DST_ALPHA;
                    blendDesc.DstAlpha = nri::BlendFactor::ZERO;
                    blendDesc.AlphaOp = nri::BlendOp::ADD;
                    break;
                case VFXBlendMode::Cutout:
                    blendDesc = RHIBlendAttachmentDesc::Opaque();
                    break;
                case VFXBlendMode::AlphaBlend:
                default:
                    blendDesc = RHIBlendAttachmentDesc::AlphaBlend();
                    if (offscreenAccum) {
                        blendDesc.SrcAlpha = nri::BlendFactor::ZERO;
                    }
                    break;
            }
        }

        gfxDesc.ColorAttachments = {blendDesc};
        gfxDesc.ColorAttachmentFormats = {colorFormat};
        if (!normalPass && !reactivePass) {
            RHIBlendAttachmentDesc unusedMRT = RHIBlendAttachmentDesc::Opaque();
            unusedMRT.ColorWriteMask = nri::ColorWriteBits::NONE;
            if (reflectionTerms) {
                for (int i = 0; i < 2; ++i) {
                    gfxDesc.ColorAttachments.push_back(unusedMRT);
                    gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
                }
            }
            if (sssTerms) {
                for (int i = 0; i < 3; ++i) {
                    gfxDesc.ColorAttachments.push_back(unusedMRT);
                    gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
                }
            }
        }
        gfxDesc.SampleCount = sampleCount;
        // Billboard & Ribbon pull from space7 StructuredBuffers; Mesh uses canonical 64B RHIVertex3D
        gfxDesc.VertexInput = (geometryMode == VFXGeometryMode::Mesh)
            ? VertexLayoutContract::GetCanonicalVertexInputDesc()
            : RHIVertexInputDesc{};
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* VFXTranslucentPass::GetOrCreateVelocityMeshPipeline(nri::Format depthFormat,
                                                                       CullMode cull,
                                                                       bool reverseWinding) {
        if (!m_VelocityParticlePipelineLayout.IsValid() ||
            !m_VelocityMeshVertexShader.IsValid() || !m_VelocityMeshPixelShader.IsValid()) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_VelocityParticlePipelineLayout;
        gfxDesc.Shaders = {m_VelocityMeshVertexShader, m_VelocityMeshPixelShader};
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        if (cull == CullMode::Back) gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
        else if (cull == CullMode::Front) gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
        else gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER_EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = {
            RHIBlendAttachmentDesc::Opaque(),
            RHIBlendAttachmentDesc::Opaque()
        };
        gfxDesc.ColorAttachmentFormats = {
            nri::Format::RG16_SFLOAT,
            nri::Format::R32_SFLOAT
        };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool VFXTranslucentPass::EnsureOffscreenTierTargets(VFXRenderResolution res, uint32_t fullW, uint32_t fullH) {
        if (res == VFXRenderResolution::Full || fullW == 0u || fullH == 0u) return false;
        const size_t tierIdx = (res == VFXRenderResolution::Quarter) ? 1u : 0u;
        const uint32_t div = (res == VFXRenderResolution::Quarter) ? 4u : 2u;
        const uint32_t offW = std::max(1u, fullW / div);
        const uint32_t offH = std::max(1u, fullH / div);
        auto& t = m_OffscreenTargets[tierIdx];
        if (t.ColorTex.IsValid() && t.LinearDepthTex.IsValid() && t.DepthTex.IsValid() &&
            t.Width == offW && t.Height == offH) {
            return true;
        }
        t.ColorTex.Shutdown();
        t.LinearDepthTex.Shutdown();
        t.DepthTex.Shutdown();

        auto colDesc = RHITextureDesc::RenderTarget2D(offW, offH, RHITextureFormat::RGBA16_FLOAT,
            tierIdx == 0u ? "VFX_HalfColor" : "VFX_QuarterColor");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource;
        auto linDesc = RHITextureDesc::RenderTarget2D(offW, offH, RHITextureFormat::RGBA16_FLOAT,
            tierIdx == 0u ? "VFX_HalfLinearDepth" : "VFX_QuarterLinearDepth");
        linDesc.Usage = linDesc.Usage | RHITextureUsage::ShaderResource;
        auto depDesc = RHITextureDesc::DepthStencil2D(offW, offH, RHITextureFormat::D32_FLOAT,
            tierIdx == 0u ? "VFX_HalfDepth" : "VFX_QuarterDepth");
        if (!t.ColorTex.Init(colDesc) || !t.LinearDepthTex.Init(linDesc) || !t.DepthTex.Init(depDesc)) {
            t.ColorTex.Shutdown();
            t.LinearDepthTex.Shutdown();
            t.DepthTex.Shutdown();
            t.Width = 0u;
            t.Height = 0u;
            return false;
        }
        t.Width = offW;
        t.Height = offH;
        return true;
    }

    nri::Pipeline* VFXTranslucentPass::GetOrCreateOffscreenDepthDownsamplePipeline() {
        if (!m_OffscreenLayout.IsValid() ||
            !m_OffscreenFullscreenVS.IsValid() ||
            !m_OffscreenDepthDownsamplePS.IsValid()) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc{};
        gfxDesc.Layout = &m_OffscreenLayout;
        gfxDesc.Shaders = { m_OffscreenFullscreenVS, m_OffscreenDepthDownsamplePS };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::ALWAYS;
        gfxDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT };
        gfxDesc.SampleCount = 1u;
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* VFXTranslucentPass::GetOrCreateOffscreenCompositePipeline(nri::Format colorFormat) {
        if (!m_OffscreenLayout.IsValid() ||
            !m_OffscreenFullscreenVS.IsValid() ||
            !m_OffscreenBilateralCompositePS.IsValid()) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc{};
        gfxDesc.Layout = &m_OffscreenLayout;
        gfxDesc.Shaders = { m_OffscreenFullscreenVS, m_OffscreenBilateralCompositePS };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.DepthStencil.DepthTestEnable = false;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
        RHIBlendAttachmentDesc blend = RHIBlendAttachmentDesc::PremultipliedAlpha();
        blend.SrcColor = nri::BlendFactor::ONE;
        blend.DstColor = nri::BlendFactor::SRC_ALPHA;
        blend.ColorOp = nri::BlendOp::ADD;
        blend.SrcAlpha = nri::BlendFactor::ZERO;
        blend.DstAlpha = nri::BlendFactor::ONE;
        blend.AlphaOp = nri::BlendOp::ADD;
        gfxDesc.ColorAttachments = { blend };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        gfxDesc.SampleCount = 1u;
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

} // namespace Kite::Passes
