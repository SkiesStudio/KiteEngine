#include "VFXTranslucentPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "VFXSimulationPass.hpp"
#include "VFXViewPreparePass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/ClusteredLightData.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialBindingPlan.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <array>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t NextPow2(uint32_t v, uint32_t minCap) {
            uint32_t cap = std::max(minCap, 1u);
            while (cap < v && cap < (1u << 28)) {
                cap *= 2u;
            }
            return std::max(cap, v);
        }

        uint32_t PackRenderFlags(const RenderVFXEmitterBatch& batch,
                                 nri::Descriptor* texSRV,
                                 nri::Descriptor* normSRV,
                                 bool softEnabled,
                                 bool softDepthAvailable) {
            uint32_t flags = 0u;
            if (texSRV && batch.UseTexture) flags |= VFXDrawFlag_HasTexture;
            if (batch.SubFrameBlending) flags |= VFXDrawFlag_SubFrameBlending;
            if (normSRV && batch.UseNormalMap) flags |= VFXDrawFlag_HasNormalMap;
            if (batch.LightingEnabled) flags |= VFXDrawFlag_LightingEnabled;
            if (batch.NearFadeEnabled) flags |= VFXDrawFlag_NearFadeEnabled;
            if (batch.FarFadeEnabled) flags |= VFXDrawFlag_FarFadeEnabled;
            if (softEnabled && batch.SoftnessDistance > 0.0f) flags |= VFXDrawFlag_SoftParticles;
            if (softDepthAvailable) flags |= VFXDrawFlag_SoftDepthAvailable;
            if (batch.GeometryMode == VFXGeometryMode::Billboard) flags |= VFXDrawFlag_IsBillboard;
            flags |= (static_cast<uint32_t>(batch.ShadingModel) & 3u) << 7u;
            flags |= (static_cast<uint32_t>(batch.BlendMode) & 7u) << 9u;
            return flags;
        }

        CullMode ParseGraphCull(std::string_view mode) {
            if (mode == "Back") return CullMode::Back;
            if (mode == "Front") return CullMode::Front;
            return CullMode::None;
        }

        void RecordGeometryDraw(RHICommandBuffer& commands,
                                const VFXPreparedDrawItem& draw,
                                const RHIBuffer& quadIndexBuffer,
                                const RHIBuffer& ribbonIndexBuffer,
                                nri::Buffer*& boundQuadOrRibbonIB,
                                nri::IndexType& boundIndexType) {
            if (draw.IsGpuIndirect) {
                if (!draw.GpuIndirectArgsBuffer || !draw.GpuIndirectArgsBuffer->IsValid()) return;
                if (draw.GeometryMode == VFXGeometryMode::Mesh) {
                    if (!draw.MeshView || !draw.MeshView->IsValid()) return;
                    boundQuadOrRibbonIB = nullptr;
                    draw.MeshView->Bind(commands);
                } else {
                    if (!quadIndexBuffer.IsValid()) return;
                    if (boundQuadOrRibbonIB != quadIndexBuffer.GetNative() || boundIndexType != nri::IndexType::UINT16) {
                        commands.SetIndexBuffer(quadIndexBuffer, 0u, nri::IndexType::UINT16);
                        boundQuadOrRibbonIB = quadIndexBuffer.GetNative();
                        boundIndexType = nri::IndexType::UINT16;
                    }
                }
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
                return;
            }
            if (draw.GeometryMode == VFXGeometryMode::Mesh) {
                if (!draw.MeshView || !draw.MeshView->IsValid() || draw.ParticleCount == 0u) return;
                boundQuadOrRibbonIB = nullptr;
                draw.MeshView->Bind(commands);
                draw.MeshView->Draw(commands, draw.ParticleCount);
                return;
            }
            if (draw.GeometryMode == VFXGeometryMode::Ribbon) {
                if (draw.RibbonIndexCount == 0u || !ribbonIndexBuffer.IsValid()) return;
                if (boundQuadOrRibbonIB != ribbonIndexBuffer.GetNative() || boundIndexType != nri::IndexType::UINT32) {
                    commands.SetIndexBuffer(ribbonIndexBuffer, 0u, nri::IndexType::UINT32);
                    boundQuadOrRibbonIB = ribbonIndexBuffer.GetNative();
                    boundIndexType = nri::IndexType::UINT32;
                }
                commands.DrawIndexed(draw.RibbonIndexCount, 1u, draw.RibbonIndexOffset, 0, 0u);
                return;
            }
            if (draw.ParticleCount == 0u || !quadIndexBuffer.IsValid()) return;
            if (boundQuadOrRibbonIB != quadIndexBuffer.GetNative() || boundIndexType != nri::IndexType::UINT16) {
                commands.SetIndexBuffer(quadIndexBuffer, 0u, nri::IndexType::UINT16);
                boundQuadOrRibbonIB = quadIndexBuffer.GetNative();
                boundIndexType = nri::IndexType::UINT16;
            }
            commands.DrawIndexed(6u, draw.ParticleCount, 0u, 0, 0u);
        }
    } // namespace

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
        m_ReflectionAudit = {};
        m_ActiveSlot = 0;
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

        // Set 2 -> space5 (FroxelFog t0..t1)
        nri::DescriptorRangeDesc space5Range{};
        space5Range.baseRegisterIndex = 0u;
        space5Range.descriptorNum = 2u;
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
        return m_VelocityParticlePipelineLayout.Init(velLayoutDesc);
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
                                                             bool depthEqual) {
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
            gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        } else if (normalPass) {
            gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
            gfxDesc.DepthStencil.DepthCompareOp = depthWrite ? nri::CompareOp::LESS : nri::CompareOp::LESS_EQUAL;
        } else if (depthEqual && !reactivePass) {
            gfxDesc.DepthStencil.DepthWriteEnable = false;
            gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::EQUAL;
        } else {
            const bool writeDepth = !reactivePass && (blendMode == VFXBlendMode::Cutout || depthWrite);
            gfxDesc.DepthStencil.DepthWriteEnable = writeDepth;
            gfxDesc.DepthStencil.DepthCompareOp = (geometryMode == VFXGeometryMode::Mesh && writeDepth)
                ? nri::CompareOp::LESS
                : nri::CompareOp::LESS_EQUAL;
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
                    blendDesc = RHIBlendAttachmentDesc::Additive();
                    break;
                case VFXBlendMode::PremultipliedAlpha:
                    blendDesc = RHIBlendAttachmentDesc::PremultipliedAlpha();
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
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS_EQUAL;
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

    bool VFXTranslucentPass::PrepareSharedGeometryAndDraws(SceneFrameState& fs,
                                                             bool useSoftDepth,
                                                             bool useFog,
                                                             RHITexture* softDepthTex,
                                                             uint32_t width,
                                                             uint32_t height,
                                                             ViewContext& viewCtx,
                                                             std::string& outError) {
        if (!m_Initialized || !fs.World || !fs.Camera || !fs.ForwardPass || !fs.EnvCoordinator) {
            outError = "VFXTranslucentPass: missing active frame state";
            return false;
        }
        if (m_PreparedGeometryThisView) {
            return true;
        }

        if (!m_PreparedThisView) {
            if (!BeginFrame()) {
                outError = "VFXTranslucentPass: failed to acquire idle frame slot";
                return false;
            }
            m_PreparedThisView = true;
            m_PreparedDraws.clear();
            m_ScratchParticles.clear();
            m_ScratchRibbonNodes.clear();
            m_ScratchRibbonIndices.clear();
            m_ScratchSortedIndices.clear();
            m_ScratchHeaders.clear();
            m_ScratchCustomData.clear();
            m_ScratchDrawCBBytes.clear();
            m_ScratchVelocityMatBytes.clear();
            m_Slots[m_ActiveSlot].RetainedMeshes.clear();
            m_Slots[m_ActiveSlot].GraphDescriptorPool.Reset();
            for (auto& gdraw : m_Slots[m_ActiveSlot].GraphDraws) {
                gdraw.Generation.reset();
                gdraw.Pipeline = nullptr;
                gdraw.PipelineLease = {};
                gdraw.ReactivePipeline = nullptr;
                gdraw.ReactivePipelineLease = {};
                gdraw.NormalPipeline = nullptr;
                gdraw.NormalPipelineLease = {};
                gdraw.Layout = nullptr;
                gdraw.Textures.clear();
                gdraw.Sets.clear();
            }
        }

        FrameSlot& activeSlot = m_Slots[m_ActiveSlot];
        const auto& vfx = fs.World->VFX;

        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto flatNormal = RHIMaterial::GetDefaultFlatNormalTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlackTex = RHIMaterial::GetDefaultTransparentBlackTexture();
        auto defaultIrr = fs.EnvCoordinator->ActiveIrradiance();
        if (!defaultIrr) defaultIrr = RHIMaterial::GetDefaultIrradianceCubemap();
        auto defaultPref = fs.EnvCoordinator->ActivePrefilter();
        if (!defaultPref) defaultPref = RHIMaterial::GetDefaultPrefilterCubemap();
        auto defaultBRDF = fs.EnvCoordinator->ActiveBRDF();
        if (!defaultBRDF) defaultBRDF = RHIMaterial::GetDefaultBRDFLUT();
        auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!whiteTex || !flatNormal || !blackTex || !transparentBlackTex || !defaultIrr || !defaultPref || !defaultBRDF || !emptyFog) {
            outError = "VFXTranslucentPass: default textures unavailable";
            return false;
        }

        nri::Descriptor* softDepthSRV = (useSoftDepth && softDepthTex && softDepthTex->IsValid())
            ? softDepthTex->GetSRV() : whiteTex->GetSRV();
        nri::Descriptor* opaqueColorSRV = blackTex->GetSRV();
        nri::Descriptor* fogIntSRV = (useFog && fs.FroxelIntegratedTex && fs.FroxelIntegratedTex->IsValid())
            ? fs.FroxelIntegratedTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogMediaSRV = (useFog && fs.ResolvedFogMediaTex && fs.ResolvedFogMediaTex->IsValid())
            ? fs.ResolvedFogMediaTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogCBV = (useFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

        if (!vfx.IsEmpty()) {
            if (fs.SampleCount > 1 && vfx.AnySoftParticles()) {
                viewCtx.Diagnostics().AddFallback("vfx_soft_particles_disabled_msaa");
            }

            // Order translucent batches in both stages (PreTransparent + PostTransparent),
            // then append opaque/cutout 64B mesh particle batches
            m_ScratchBatchOrder.clear();
            std::vector<uint32_t> preOrder, postOrder;
            VFXRenderPlanner::OrderBatchesForView(vfx, *fs.Camera, true, preOrder);
            VFXRenderPlanner::OrderBatchesForView(vfx, *fs.Camera, false, postOrder);
            m_ScratchBatchOrder.insert(m_ScratchBatchOrder.end(), preOrder.begin(), preOrder.end());
            m_ScratchBatchOrder.insert(m_ScratchBatchOrder.end(), postOrder.begin(), postOrder.end());
            for (uint32_t bi = 0; bi < static_cast<uint32_t>(vfx.Batches.size()); ++bi) {
                const auto& b = vfx.Batches[bi];
                if (b.IsOpaqueOrCutoutMesh && b.GeometryMode == VFXGeometryMode::Mesh &&
                    b.MeshView && b.MeshView->IsValid() && b.ParticleCount > 0 &&
                    VFXRenderPlanner::IsBatchVisibleForCamera(b, *fs.Camera)) {
                    m_ScratchBatchOrder.push_back(bi);
                }
            }

            const uint32_t batchCount = static_cast<uint32_t>(m_ScratchBatchOrder.size());
            if (batchCount > 0) {
                uint32_t totalParticlesRequested = 0;
                uint32_t totalRibbonNodesRequested = 0;
                uint32_t totalRibbonIndicesRequested = 0;
                uint32_t totalVelMatSlices = 0;
                for (uint32_t idx : m_ScratchBatchOrder) {
                    const auto& b = vfx.Batches[idx];
                    if (b.GeometryMode == VFXGeometryMode::Ribbon) {
                        totalRibbonNodesRequested += b.RibbonNodeCount;
                        totalRibbonIndicesRequested += b.RibbonIndexCount;
                    } else if (!b.IsGpuIndirect) {
                        totalParticlesRequested += b.ParticleCount;
                    }
                    if (b.IsOpaqueOrCutoutMesh) {
                        totalVelMatSlices += 1u;
                    }
                }

                bool allocFailed = false;
                if (!EnsureSlotParticleCapacity(activeSlot, std::max(1u, totalParticlesRequested), allocFailed)) {
                    if (!allocFailed) {
                        outError = "VFXTranslucentPass: particle buffer descriptor refresh failed";
                        return false;
                    }
                    viewCtx.Diagnostics().AddFallback("vfx_draw_skipped:buffer_growth_allocation_failed");
                }
                if (totalRibbonNodesRequested > 0 &&
                    (!EnsureSlotRibbonNodeCapacity(activeSlot, totalRibbonNodesRequested) ||
                     !EnsureSlotRibbonIndexCapacity(activeSlot, std::max(1u, totalRibbonIndicesRequested)))) {
                    outError = "VFXTranslucentPass: ribbon buffer allocation failed";
                    return false;
                }
                if (totalVelMatSlices > 0 && !EnsureSlotVelocityMatCapacity(activeSlot, totalVelMatSlices)) {
                    outError = "VFXTranslucentPass: velocity material buffer allocation failed";
                    return false;
                }

                const uint32_t maxFitParticles = activeSlot.ParticleCapacity;
                uint32_t particleCursor = 0;
                uint32_t indexCursor = 0;
                uint32_t ribbonNodeCursor = 0;
                uint32_t ribbonIndexCursor = 0;
                uint32_t headerCursor = 0;
                uint32_t customDataCursor = 0;
                uint32_t drawCursor = 0;
                uint32_t velMatCursor = 0;

                const glm::mat4& viewMat = fs.Camera->GetViewMatrix();
                const glm::vec4 camRight(viewMat[0][0], viewMat[1][0], viewMat[2][0], 0.0f);
                const glm::vec4 camUp(viewMat[0][1], viewMat[1][1], viewMat[2][1], 0.0f);
                const glm::vec4 camForward(-viewMat[0][2], -viewMat[1][2], -viewMat[2][2], 0.0f);
                const glm::vec4 camPosAndTime(fs.Camera->GetPosition(), 0.0f);
                const float rawDt = fs.ViewCtx ? fs.ViewCtx->GetInput().DeltaTime : (1.0f / 60.0f);
                const float frameDt = (rawDt > 0.0f && std::isfinite(rawDt)) ? rawDt : (1.0f / 60.0f);
                const bool softDepthAvailable = (useSoftDepth && softDepthTex && softDepthTex->IsValid());

                std::vector<uint32_t> localIndices;
                m_ScratchDrawCBBytes.resize(static_cast<size_t>(batchCount) * sizeof(VFXDrawConstants), 0);
                m_ScratchVelocityMatBytes.resize(static_cast<size_t>(std::max(1u, totalVelMatSlices)) * sizeof(RHIMaterialConstants), 0);

                for (uint32_t bOrderIdx : m_ScratchBatchOrder) {
                    const auto& batch = vfx.Batches[bOrderIdx];
                    if (batch.HeaderIndex >= vfx.EmitterHeaders.size()) continue;
                    const VFXEmitterHeader& batchHdr = vfx.EmitterHeaders[batch.HeaderIndex];

                    uint32_t batchBaseOffset = particleCursor;
                    uint32_t batchBaseIndexOffset = indexCursor;
                    uint32_t batchRibbonIndexCount = 0;
                    uint32_t batchRibbonIndexOffset = 0;
                    uint32_t batchCustomOffset = 0;
                    uint32_t batchCustomStride = 0;

                    const RHI::RHIBuffer* gpuParticlesBuf = nullptr;
                    const RHI::RHIBuffer* gpuAliveIndicesBuf = nullptr;
                    const RHI::RHIBuffer* gpuIndirectArgsBuf = nullptr;

                    if (batch.GeometryMode == VFXGeometryMode::Ribbon) {
                        if (batch.RibbonNodeCount == 0 || batch.RibbonIndexCount == 0 ||
                            batch.RibbonNodeOffset + batch.RibbonNodeCount > vfx.RibbonNodes.size() ||
                            batch.RibbonIndexOffset + batch.RibbonIndexCount > vfx.RibbonIndices.size()) {
                            continue;
                        }
                        batchBaseOffset = ribbonNodeCursor;
                        batchRibbonIndexOffset = ribbonIndexCursor;
                        batchRibbonIndexCount = batch.RibbonIndexCount;

                        const size_t prevNSize = m_ScratchRibbonNodes.size();
                        m_ScratchRibbonNodes.resize(prevNSize + batch.RibbonNodeCount);
                        std::memcpy(m_ScratchRibbonNodes.data() + prevNSize,
                                    vfx.RibbonNodes.data() + batch.RibbonNodeOffset,
                                    static_cast<size_t>(batch.RibbonNodeCount) * sizeof(VFXRibbonNode));

                        const size_t prevRSize = m_ScratchRibbonIndices.size();
                        m_ScratchRibbonIndices.resize(prevRSize + batch.RibbonIndexCount);
                        std::memcpy(m_ScratchRibbonIndices.data() + prevRSize,
                                    vfx.RibbonIndices.data() + batch.RibbonIndexOffset,
                                    static_cast<size_t>(batch.RibbonIndexCount) * sizeof(uint32_t));

                        ribbonNodeCursor += batch.RibbonNodeCount;
                        ribbonIndexCursor += batch.RibbonIndexCount;
                    } else if (batch.IsGpuIndirect) {
                        VFXGpuPoolRenderView gpuView{};
                        if (batch.RequiresViewSort && fs.VFXViewPass && fs.ActiveVFXViewKey != 0ull) {
                            gpuView = fs.VFXViewPass->GetViewEmitterRenderView(fs.ActiveVFXViewKey, batch.GpuPoolKey);
                        }
                        if ((!gpuView.RenderParticlesBuffer || !gpuView.AliveIndicesBuffer || !gpuView.IndirectArgsBuffer) &&
                            fs.VFXSimPass) {
                            gpuView = fs.VFXSimPass->GetEmitterRenderView(batch.GpuPoolKey);
                        }
                        if (!gpuView.RenderParticlesBuffer || !gpuView.RenderParticlesBuffer->IsValid() ||
                            !gpuView.AliveIndicesBuffer || !gpuView.AliveIndicesBuffer->IsValid() ||
                            !gpuView.IndirectArgsBuffer || !gpuView.IndirectArgsBuffer->IsValid()) {
                            continue;
                        }
                        if (batch.GeometryMode == VFXGeometryMode::Mesh &&
                            (!batch.MeshView || !batch.MeshView->IsValid())) {
                            continue;
                        }
                        batchBaseOffset = 0u;
                        batchBaseIndexOffset = 0u;
                        gpuParticlesBuf = gpuView.RenderParticlesBuffer;
                        gpuAliveIndicesBuf = gpuView.AliveIndicesBuffer;
                        gpuIndirectArgsBuf = gpuView.IndirectArgsBuffer;
                        if (batch.MeshView) {
                            activeSlot.RetainedMeshes.push_back(batch.MeshView);
                        }
                    } else {
                        if (batch.ParticleCount == 0 ||
                            batch.ParticleOffset + batch.ParticleCount > vfx.Particles.size()) {
                            continue;
                        }
                        if (batch.GeometryMode == VFXGeometryMode::Mesh &&
                            (!batch.MeshView || !batch.MeshView->IsValid())) {
                            continue;
                        }
                        if (particleCursor + batch.ParticleCount > maxFitParticles) {
                            viewCtx.Diagnostics().AddFallback("vfx_draw_skipped:buffer_growth_allocation_failed");
                            continue;
                        }

                        const VFXRenderParticle* batchSrcParticles = vfx.Particles.data() + batch.ParticleOffset;
                        if (batch.IsOpaqueOrCutoutMesh) {
                            localIndices.resize(batch.ParticleCount);
                            for (uint32_t k = 0; k < batch.ParticleCount; ++k) localIndices[k] = k;
                        } else {
                            VFXRenderPlanner::BuildSortedIndices(
                                batchSrcParticles, batchHdr, batch, *fs.Camera, m_ScratchSortKeys, localIndices);
                        }

                        const size_t prevPSize = m_ScratchParticles.size();
                        m_ScratchParticles.resize(prevPSize + batch.ParticleCount);
                        std::memcpy(m_ScratchParticles.data() + prevPSize,
                                    batchSrcParticles,
                                    static_cast<size_t>(batch.ParticleCount) * sizeof(VFXRenderParticle));

                        const size_t prevISize = m_ScratchSortedIndices.size();
                        m_ScratchSortedIndices.resize(prevISize + localIndices.size());
                        std::memcpy(m_ScratchSortedIndices.data() + prevISize,
                                    localIndices.data(),
                                    localIndices.size() * sizeof(uint32_t));

                        if (batch.CustomDataCount >= batch.ParticleCount &&
                            batch.CustomDataOffset + batch.ParticleCount <= vfx.CustomData.size()) {
                            batchCustomOffset = customDataCursor;
                            batchCustomStride = 16u;
                            const size_t prevCSize = m_ScratchCustomData.size();
                            m_ScratchCustomData.resize(prevCSize + batch.ParticleCount);
                            std::memcpy(m_ScratchCustomData.data() + prevCSize,
                                        vfx.CustomData.data() + batch.CustomDataOffset,
                                        static_cast<size_t>(batch.ParticleCount) * sizeof(glm::vec4));
                            customDataCursor += batch.ParticleCount;
                        }

                        if (batch.MeshView) {
                            activeSlot.RetainedMeshes.push_back(batch.MeshView);
                        }

                        particleCursor += batch.ParticleCount;
                        indexCursor += static_cast<uint32_t>(localIndices.size());
                    }

                    m_ScratchHeaders.push_back(batchHdr);

                    auto texPtr = (batch.Material.UseTexture && fs.MaterialTextures && !batch.Material.TexturePath.empty())
                        ? fs.MaterialTextures->Get(batch.Material.TexturePath, true) : nullptr;
                    auto normPtr = (batch.Material.UseNormalMap && fs.MaterialTextures && !batch.Material.NormalMapPath.empty())
                        ? fs.MaterialTextures->Get(batch.Material.NormalMapPath, false) : nullptr;
                    nri::Descriptor* texSRV = (texPtr && texPtr->IsValid()) ? texPtr->GetSRV() : nullptr;
                    nri::Descriptor* normSRV = (normPtr && normPtr->IsValid()) ? normPtr->GetSRV() : nullptr;

                    while (activeSlot.Space1Sets.size() <= drawCursor) {
                        nri::DescriptorSet* newSet = activeSlot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                        if (!newSet) {
                            outError = "VFXTranslucentPass: failed to allocate space1 descriptor set";
                            return false;
                        }
                        activeSlot.Space1Sets.push_back(newSet);
                    }
                    nri::DescriptorSet* matSet = activeSlot.Space1Sets[drawCursor];
                    if (!activeSlot.DescriptorPool.UpdateTextureRange(matSet, 0u, 0u, {
                            texSRV ? texSRV : whiteTex->GetSRV(),
                            normSRV ? normSRV : flatNormal->GetSRV()})) {
                        outError = "VFXTranslucentPass: failed to update space1 descriptor set";
                        return false;
                    }

                    const float invAtlasW = (texPtr && texPtr->IsValid() && texPtr->GetWidth() > 0)
                        ? (1.0f / static_cast<float>(texPtr->GetWidth())) : 0.0f;
                    const float invAtlasH = (texPtr && texPtr->IsValid() && texPtr->GetHeight() > 0)
                        ? (1.0f / static_cast<float>(texPtr->GetHeight())) : 0.0f;

                    VFXDrawConstants cb{};
                    cb.EmitterHeaderIdx = headerCursor;
                    cb.BaseParticleOffset = batchBaseOffset;
                    cb.BaseIndexOffset = batchBaseIndexOffset;
                    cb.RenderFlags = PackRenderFlags(batch, texSRV, normSRV, useSoftDepth, softDepthAvailable);
                    cb.FrameDeltaSeconds = frameDt;
                    cb.CustomDataStride = batchCustomStride;
                    cb.MaterialTint = batch.Material.BaseColor;
                    cb.MaterialEmission = glm::vec4(batch.Material.EmissiveColor, batch.Material.EmissiveIntensity);
                    cb.UVTransform = glm::vec4(batch.Material.UVScale, batch.Material.UVOffset);
                    cb.MaterialPBR = glm::vec4(
                        batch.Material.Roughness,
                        batch.Material.Metallic,
                        batch.Material.AO,
                        batch.Material.AlphaCutoff);
                    cb.CustomAxisAndSoft = glm::vec4(batch.CustomAxis, batch.SoftnessDistance);
                    cb.CameraNearFarScreen = glm::vec4(
                        fs.Camera->GetNearClip(),
                        fs.Camera->GetFarClip(),
                        1.0f / static_cast<float>(std::max(1u, width)),
                        1.0f / static_cast<float>(std::max(1u, height)));
                    cb.CameraRight = camRight;
                    cb.CameraUp = camUp;
                    cb.CameraForward = camForward;
                    cb.CameraPosAndTime = camPosAndTime;
                    cb.CustomDataInfo = glm::uvec4(batchCustomOffset, 0u, 0u, 0u);
                    cb.AtlasAndRibbonParams = glm::vec4(
                        invAtlasW, invAtlasH,
                        batch.MaxMiterRatio,
                        batch.RibbonAxial ? 1.0f : 0.0f);

                    const uint32_t cbOffset = drawCursor * static_cast<uint32_t>(sizeof(VFXDrawConstants));
                    std::memcpy(m_ScratchDrawCBBytes.data() + cbOffset, &cb, sizeof(VFXDrawConstants));

                    VFXPreparedDrawItem item{};
                    item.BatchIndex = bOrderIdx;
                    item.ParticleCount = batch.ParticleCount;
                    item.RibbonIndexCount = batchRibbonIndexCount;
                    item.RibbonIndexOffset = batchRibbonIndexOffset;
                    item.DrawCBOffsetBytes = cbOffset;
                    item.GeometryMode = batch.GeometryMode;
                    item.BlendMode = batch.BlendMode;
                    item.Cull = CullMode::None;
                    item.SortLayer = batch.SortLayer;
                    item.PreTransparent = !batch.IsOpaqueOrCutoutMesh && (batch.SortLayer < 0);
                    item.IsOpaqueOrCutoutMesh = batch.IsOpaqueOrCutoutMesh;
                    item.CastShadows = batch.CastShadows;
                    item.MeshView = batch.MeshView;
                    item.MaterialSet = matSet;
                    item.TextureSRV = texSRV ? texSRV : whiteTex->GetSRV();
                    item.NormalSRV = normSRV ? normSRV : flatNormal->GetSRV();
                    item.IsGpuIndirect = batch.IsGpuIndirect;
                    item.GpuPoolKey = batch.GpuPoolKey;
                    item.GpuParticlesBuffer = gpuParticlesBuf;
                    item.GpuAliveIndicesBuffer = gpuAliveIndicesBuf;
                    item.GpuIndirectArgsBuffer = gpuIndirectArgsBuf;
                    if (item.IsGpuIndirect) {
                        uint32_t gpuSetIdx = 0u;
                        for (const auto& existing : m_PreparedDraws) {
                            if (existing.IsGpuIndirect) ++gpuSetIdx;
                        }
                        while (activeSlot.GpuSpace7Sets.size() <= gpuSetIdx) {
                            nri::DescriptorSet* gset = activeSlot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 3u);
                            if (!gset) {
                                outError = "VFXTranslucentPass: failed to allocate GPU indirect space7 descriptor set";
                                return false;
                            }
                            activeSlot.GpuSpace7Sets.push_back(gset);
                        }
                        item.GpuSpace7Set = activeSlot.GpuSpace7Sets[gpuSetIdx];
                    }

                    if (batch.IsOpaqueOrCutoutMesh && velMatCursor < totalVelMatSlices) {
                        RHIMaterialConstants velMat{};
                        const bool hasCutout = (batch.Material.AlphaCutoff > 0.0f);
                        velMat.UVTransform = glm::vec4(batch.Material.UVScale, batch.Material.UVOffset);
                        velMat.Flags.x = (texSRV != nullptr) ? 1u : 0u;
                        velMat.Flags.y = 1u;
                        velMat.Reserved[2] = glm::vec4(batch.Material.UVOffset, 0.0f, 0.0f);
                        velMat.Reserved[3] = glm::vec4(
                            batch.Material.BaseColor.a,
                            batch.Material.AlphaCutoff,
                            hasCutout ? 1.0f : 0.0f,
                            1.0f);
                        item.VelocityMatSliceOffset = velMatCursor * static_cast<uint32_t>(sizeof(RHIMaterialConstants));
                        std::memcpy(m_ScratchVelocityMatBytes.data() + item.VelocityMatSliceOffset,
                                    &velMat, sizeof(RHIMaterialConstants));
                        ++velMatCursor;
                    }

                    m_PreparedDraws.push_back(std::move(item));

                    headerCursor += 1u;
                    drawCursor += 1u;
                }

                // Resolve M16 MaterialGraph draws BEFORE uploading DrawCBVBuffer so InvAtlasTexSize
                // resolved from graph texture bindings is visible to both Flat and Graph paths!
                std::unordered_map<std::string, std::string> graphFingerprints;
                uint32_t graphCursor = 0;
                for (auto& draw : m_PreparedDraws) {
                    const auto& batch = vfx.Batches[draw.BatchIndex];
                    if (!batch.Material.UseMaterialGraph) continue;

                    SelectedMaterialGraph selected;
                    if (fs.ViewOverrides && fs.ViewOverrides->MaterialGraphGenerationOverride &&
                        (batch.Material.MaterialPath == "__studio_private_preview__" || batch.Material.MaterialPath.empty())) {
                        auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(
                            fs.ViewOverrides->MaterialGraphGenerationOverride);
                        if (directGen && directGen->DeviceEpoch == m_Device->GetEpoch() && directGen->Native) {
                            selected.Generation = std::move(directGen);
                        } else {
                            selected.Diagnostic = "Preview Material Graph generation is not ready for the active device epoch.";
                        }
                    } else if (fs.ProgramCache && !batch.Material.MaterialPath.empty()) {
                        selected = fs.ProgramCache->SelectMaterialGraph(batch.Material.MaterialPath, *m_Device, graphFingerprints);
                    } else {
                        selected.Diagnostic = "Material Graph asset path is empty or program cache unavailable.";
                    }

                    const CustomReadyGeneration* nativePtr = selected.Generation ? selected.Generation->Native.get() : nullptr;
                    bool hasModePass = false;
                    const RHIPipelineLayout* modeLayout = nullptr;
                    const RHIAutoPipelineLayout* modeAutoLayout = nullptr;
                    const RHIShaderReflection* modeReflection = nullptr;
                    if (nativePtr) {
                        if (batch.GeometryMode == VFXGeometryMode::Ribbon) {
                            hasModePass = nativePtr->HasParticleRibbonPass;
                            modeLayout = nativePtr->ParticleRibbonPipelineLayout.get();
                            modeAutoLayout = &nativePtr->ParticleRibbonLayoutDescription;
                            modeReflection = &nativePtr->ParticleRibbonReflection;
                        } else if (batch.GeometryMode == VFXGeometryMode::Mesh) {
                            hasModePass = nativePtr->HasParticleMeshPass;
                            modeLayout = nativePtr->ParticleMeshPipelineLayout.get();
                            modeAutoLayout = &nativePtr->ParticleMeshLayoutDescription;
                            modeReflection = &nativePtr->ParticleMeshReflection;
                        } else {
                            hasModePass = nativePtr->HasParticleBillboardPass;
                            modeLayout = nativePtr->ParticleBillboardPipelineLayout.get();
                            modeAutoLayout = &nativePtr->ParticleBillboardLayoutDescription;
                            modeReflection = &nativePtr->ParticleBillboardReflection;
                        }
                    }

                    if (!selected.Generation || !nativePtr || !hasModePass || !modeLayout || !modeLayout->IsValid()) {
                        viewCtx.Diagnostics().AddFallback("vfx_material_graph_fallback: " +
                            (selected.Diagnostic.empty() ? "generation unavailable" : selected.Diagnostic));
                        continue;
                    }

                    const auto& generation = *selected.Generation;
                    const auto& native = *nativePtr;
                    const CullMode graphCull = ParseGraphCull(generation.Program.CullMode);
                    if (batch.IsOpaqueOrCutoutMesh) {
                        draw.Cull = graphCull;
                    }

                    EngineMaterialValues engineValues;
                    engineValues.Model = glm::mat4(1.0f);
                    engineValues.ViewProjection = fs.SceneConstants.ViewProjection;
                    engineValues.View = fs.SceneConstants.View;
                    engineValues.Projection = fs.SceneConstants.Projection;
                    engineValues.CameraPosition = fs.SceneConstants.CameraPosition;
                    engineValues.SunDirection = fs.SceneConstants.SunDirection;
                    engineValues.SunColor = fs.SceneConstants.SunColor;
                    engineValues.SubsurfaceObjectKey = 0.0f;

                    auto resolved = MaterialGraphRuntime::ResolveSurface(generation, MaterialGraphInstance{}, engineValues);
                    const auto* surface = std::get_if<ResolvedShaderSurface>(&resolved);
                    if (!surface) {
                        const auto& err = std::get<MaterialBindingError>(resolved);
                        viewCtx.Diagnostics().AddFallback("vfx_material_graph_fallback: " + err.Code + ": " + err.Message);
                        continue;
                    }

                    const bool opaqueMesh = draw.IsOpaqueOrCutoutMesh;
                    nri::Pipeline* graphPipe = CreateCustomMaterialParticlePipeline(
                        native, batch.BlendMode, fs.SceneTargetFormat, fs.DepthFormat, fs.SampleCount, false,
                        batch.GeometryMode, false, graphCull, opaqueMesh,
                        opaqueMesh && (fs.UseSSR || fs.UsePlanarResolve), opaqueMesh && fs.UseSSS, fs.ReverseWinding);
                    RHIResourceLease pipeLease = graphPipe ? m_Device->GetResources().AcquireNative(graphPipe) : RHIResourceLease{};
                    if (!graphPipe || !pipeLease.IsLive()) {
                        viewCtx.Diagnostics().AddFallback("vfx_material_graph_fallback: particle pipeline unavailable");
                        continue;
                    }

                    if (graphCursor == activeSlot.GraphDraws.size()) {
                        activeSlot.GraphDraws.emplace_back();
                    }
                    auto& gres = activeSlot.GraphDraws[graphCursor];
                    gres.Generation = generation.Native;
                    gres.Pipeline = graphPipe;
                    gres.PipelineLease = std::move(pipeLease);
                    gres.Layout = modeLayout;
                    gres.Textures.clear();
                    gres.Sets.clear();
                    gres.ReactivePipeline = nullptr;
                    gres.ReactivePipelineLease = {};
                    gres.NormalPipeline = nullptr;
                    gres.NormalPipelineLease = {};
                    if (!opaqueMesh && fs.UseTAA) {
                        nri::Pipeline* reactivePipe = CreateCustomMaterialParticlePipeline(
                            native, batch.BlendMode, nri::Format::R8_UNORM, fs.DepthFormat, fs.SampleCount, true,
                            batch.GeometryMode);
                        if (reactivePipe) {
                            gres.ReactivePipeline = reactivePipe;
                            gres.ReactivePipelineLease = m_Device->GetResources().AcquireNative(reactivePipe);
                        }
                    }
                    if (opaqueMesh && native.HasParticleNormalPass) {
                        nri::Pipeline* normPipe = CreateCustomMaterialParticlePipeline(
                            native, batch.BlendMode, nri::Format::RGBA16_SFLOAT, fs.DepthFormat, fs.SampleCount, false,
                            VFXGeometryMode::Mesh, true, graphCull, fs.UseGTAO, false, false, fs.ReverseWinding);
                        if (normPipe) {
                            gres.NormalPipeline = normPipe;
                            gres.NormalPipelineLease = m_Device->GetResources().AcquireNative(normPipe);
                        }
                    }

                    bool ok = true;
                    gres.Textures.reserve(surface->Textures.size());
                    glm::vec2 graphInvTexSize(0.0f);
                    for (const auto& req : surface->Textures) {
                        std::shared_ptr<const RHITexture> t = req.Native;
                        if (!t && fs.MaterialTextures && !req.ResolvedPath.empty()) {
                            t = fs.MaterialTextures->Get(req.ResolvedPath, req.Role == TextureRole::Color);
                        }
                        if (t && fs.FeedbackFilter.IsFeedbackTexture(*t)) {
                            t = t->GetDesc().IsCubeMap ? RHIMaterial::GetDefaultPrefilterCubemap() : RHIMaterial::GetDefaultBlackTexture();
                        }
                        if (!t) {
                            t = (req.Role == TextureRole::TangentNormal) ? flatNormal : whiteTex;
                        }
                        if (!t || !t->GetSRV()) {
                            ok = false;
                            break;
                        }
                        if (graphInvTexSize.x == 0.0f && !t->GetDesc().IsCubeMap &&
                            t->GetWidth() > 2u && t->GetHeight() > 2u) {
                            graphInvTexSize = glm::vec2(
                                1.0f / static_cast<float>(t->GetWidth()),
                                1.0f / static_cast<float>(t->GetHeight()));
                        }
                        gres.Textures.push_back(std::move(t));
                    }
                    if (!ok) {
                        viewCtx.Diagnostics().AddFallback("vfx_material_graph_fallback: texture binding failed");
                        continue;
                    }

                    if (graphInvTexSize.x > 0.0f && graphInvTexSize.y > 0.0f) {
                        VFXDrawConstants* cbPtr = reinterpret_cast<VFXDrawConstants*>(
                            m_ScratchDrawCBBytes.data() + draw.DrawCBOffsetBytes);
                        if (cbPtr->AtlasAndRibbonParams.x <= 0.0f) {
                            cbPtr->AtlasAndRibbonParams.x = graphInvTexSize.x;
                            cbPtr->AtlasAndRibbonParams.y = graphInvTexSize.y;
                        }
                    }

                    auto buffers = surface->Constants.Buffers;
                    for (const auto& reflected : modeReflection->ConstantBuffers) {
                        if (reflected.Name == "EngineRefraction" && reflected.Space == 0 && reflected.BindPoint == 9) {
                            const bool exists = std::any_of(buffers.begin(), buffers.end(), [](const auto& b) {
                                return b.Address == ShaderAddress{0, 9};
                            });
                            if (!exists) {
                                const glm::vec4 frameData(
                                    static_cast<float>(width),
                                    static_cast<float>(height),
                                    0.0f,
                                    static_cast<float>(static_cast<uint8_t>(batch.BlendMode == VFXBlendMode::Additive
                                        ? SurfaceType::Additive
                                        : batch.BlendMode == VFXBlendMode::Cutout ? SurfaceType::Cutout : SurfaceType::Transparent)));
                                std::vector<uint8_t> bytes(sizeof(frameData), 0);
                                std::memcpy(bytes.data(), &frameData, sizeof(frameData));
                                buffers.push_back({"EngineRefraction", ShaderAddress{0, 9}, std::move(bytes)});
                            }
                        } else if (reflected.Name == "VFXDrawConstantsBuffer" && reflected.Space == 0 && reflected.BindPoint == 11) {
                            std::vector<uint8_t> bytes(sizeof(VFXDrawConstants), 0);
                            std::memcpy(bytes.data(), m_ScratchDrawCBBytes.data() + draw.DrawCBOffsetBytes, sizeof(VFXDrawConstants));
                            buffers.push_back({"VFXDrawConstantsBuffer", ShaderAddress{0, 11}, std::move(bytes)});
                        }
                    }

                    gres.ConstantBuffers.resize(buffers.size());
                    for (size_t bi = 0; bi < buffers.size(); ++bi) {
                        const size_t aligned = (buffers[bi].Bytes.size() + 255u) & ~size_t(255u);
                        auto& buf = gres.ConstantBuffers[bi];
                        if ((!buf.IsValid() || buf.GetDesc().Size < aligned) &&
                            !buf.Init(RHIBufferDesc::Constant(aligned, RHIMemoryLocation::HostUpload, "VFXGraphCB"))) {
                            ok = false;
                            break;
                        }
                        if (!buf.UpdateData(buffers[bi].Bytes.data(), buffers[bi].Bytes.size())) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) {
                        viewCtx.Diagnostics().AddFallback("vfx_material_graph_fallback: cbuffer upload failed");
                        continue;
                    }

                    const auto& layoutDesc = *modeAutoLayout;
                    const auto& probePrefilters = fs.EnvCoordinator->GetActiveProbePrefilters();
                    const auto& probeOctahedrals = fs.EnvCoordinator->GetActiveProbeOctahedrals();
                    for (size_t setIndex = 0; setIndex < layoutDesc.DescriptorSets.size() && ok; ++setIndex) {
                        auto* set = activeSlot.GraphDescriptorPool.AllocateDescriptorSet(
                            *gres.Layout, static_cast<uint32_t>(setIndex));
                        if (!set) {
                            ok = false;
                            break;
                        }
                        gres.Sets.push_back(set);
                        const auto& setDesc = layoutDesc.DescriptorSets[setIndex];
                        for (size_t rangeIndex = 0; rangeIndex < setDesc.Ranges.size(); ++rangeIndex) {
                            const auto& range = setDesc.Ranges[rangeIndex];
                            nri::Descriptor* desc = nullptr;
                            const ShaderAddress address{setDesc.RegisterSpace, range.baseRegisterIndex};
                            if (range.descriptorType == nri::DescriptorType::CONSTANT_BUFFER) {
                                for (size_t bi = 0; bi < buffers.size(); ++bi) {
                                    if (buffers[bi].Address == address) desc = gres.ConstantBuffers[bi].GetCBV();
                                }
                                if (!desc && address == ShaderAddress{3, 0}) desc = fs.ForwardPass->GetLightBuffer().GetCBV();
                                if (!desc && address == ShaderAddress{0, 4}) desc = fs.ShadowsPass->GetCascadedShadows().GetConstantsCBV();
                                if (!desc && address == ShaderAddress{0, 5}) desc = fs.ShadowsPass->GetLocalShadows().GetConstantsCBV();
                                if (!desc && address == ShaderAddress{0, 6}) desc = fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV();
                                if (!desc && address == ShaderAddress{0, 7}) {
                                    desc = (batch.BlendMode == VFXBlendMode::Additive && fs.AdditiveFogCBV) ? fs.AdditiveFogCBV : fogCBV;
                                }
                                if (!desc && address == ShaderAddress{0, 8}) {
                                    desc = fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV();
                                }
                                if (!desc && address == ShaderAddress{0, 12}) {
                                    desc = fs.ForwardPass ? fs.ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
                                }
                            } else if (range.descriptorType == nri::DescriptorType::STRUCTURED_BUFFER && address.RegisterSpace == 3u) {
                                if (address.RegisterIndex == 1u) desc = fs.ClusterHeaderSRV;
                                else if (address.RegisterIndex == 2u) desc = fs.ClusterGridSRV;
                                else if (address.RegisterIndex == 3u) desc = fs.ClusterIndicesSRV;
                                else if (address.RegisterIndex == 4u) desc = fs.ClusterLightsSRV;
                            } else if (range.descriptorType == nri::DescriptorType::STRUCTURED_BUFFER && address.RegisterSpace == 7u) {
                                if (address.RegisterIndex == 0u) {
                                    desc = (draw.IsGpuIndirect && draw.GpuParticlesBuffer)
                                        ? draw.GpuParticlesBuffer->GetSRV()
                                        : activeSlot.ParticlesBuffer.GetSRV();
                                } else if (address.RegisterIndex == 1u) {
                                    desc = (draw.IsGpuIndirect && draw.GpuAliveIndicesBuffer)
                                        ? draw.GpuAliveIndicesBuffer->GetSRV()
                                        : activeSlot.IndicesBuffer.GetSRV();
                                } else if (address.RegisterIndex == 2u) {
                                    desc = activeSlot.RibbonNodesBuffer.IsValid()
                                        ? activeSlot.RibbonNodesBuffer.GetSRV()
                                        : m_DummyRibbonBuffer.GetSRV();
                                } else if (address.RegisterIndex == 3u) desc = activeSlot.HeadersBuffer.GetSRV();
                                else if (address.RegisterIndex == 4u) {
                                    desc = activeSlot.CustomDataBuffer.IsValid()
                                        ? activeSlot.CustomDataBuffer.GetSRV()
                                        : m_DummyCustomDataBuffer.GetSRV();
                                }
                            } else if (range.descriptorType == nri::DescriptorType::TEXTURE) {
                                for (size_t ti = 0; ti < surface->Textures.size(); ++ti) {
                                    if (surface->Textures[ti].Address == address) desc = gres.Textures[ti]->GetSRV();
                                }
                                if (!desc && address.RegisterSpace == 5u && address.RegisterIndex < 2u) {
                                    desc = (address.RegisterIndex == 0u) ? fogIntSRV : fogMediaSRV;
                                }
                                if (!desc && address.RegisterSpace == 4u) {
                                    if (address.RegisterIndex == 0u || address.RegisterIndex == 1u) {
                                        desc = whiteTex->GetSRV();
                                    } else if (address.RegisterIndex == 6u) {
                                        desc = fs.ForwardPass->GetAreaLightLTC().IsValid() ? fs.ForwardPass->GetAreaLightLTC().GetSRV() : nullptr;
                                    } else if (address.RegisterIndex == 7u) {
                                        desc = (fs.UseDDGI && fs.DDGIIrradTex && fs.DDGIIrradTex->IsValid())
                                            ? fs.DDGIIrradTex->GetSRV() : whiteTex->GetSRV();
                                    } else if (address.RegisterIndex == 8u) {
                                        desc = (fs.UseDDGI && fs.DDGIDistTex && fs.DDGIDistTex->IsValid())
                                            ? fs.DDGIDistTex->GetSRV() : whiteTex->GetSRV();
                                    } else if (address.RegisterIndex >= 9u && address.RegisterIndex <= 12u) {
                                        const uint32_t probeIdx = address.RegisterIndex - 9u;
                                        const auto& octTex = probeIdx < probeOctahedrals.size()
                                            ? probeOctahedrals[probeIdx] : std::shared_ptr<RHI::RHITexture>{};
                                        auto resolvedOct = (octTex && octTex->IsValid() && !fs.FeedbackFilter.IsFeedbackTexture(*octTex))
                                            ? octTex : std::shared_ptr<RHI::RHITexture>{};
                                        desc = resolvedOct ? resolvedOct->GetSRV() : blackTex->GetSRV();
                                    } else if (address.RegisterIndex >= 13u && address.RegisterIndex <= 15u) {
                                        desc = transparentBlackTex->GetSRV();
                                    } else if (address.RegisterIndex >= 2u && address.RegisterIndex < 2u + MaxActiveReflectionProbes) {
                                        const uint32_t probeIdx = address.RegisterIndex - 2u;
                                        const auto& probeTex = probeIdx < probePrefilters.size()
                                            ? probePrefilters[probeIdx] : std::shared_ptr<RHI::RHITexture>{};
                                        auto resolvedProbe = (probeTex && probeTex->IsValid() && !fs.FeedbackFilter.IsFeedbackTexture(*probeTex))
                                            ? probeTex : defaultPref;
                                        desc = resolvedProbe ? resolvedProbe->GetSRV() : nullptr;
                                    }
                                }
                                if (!desc && address.RegisterSpace == 2u) {
                                    if (address.RegisterIndex == 0u) desc = defaultIrr->GetSRV();
                                    else if (address.RegisterIndex == 1u) desc = defaultPref->GetSRV();
                                    else if (address.RegisterIndex == 2u) desc = defaultBRDF->GetSRV();
                                    else if (address.RegisterIndex == 3u) desc = fs.ShadowsPass->GetCascadedShadows().GetSRV();
                                    else if (address.RegisterIndex == 4u) desc = fs.ShadowsPass->GetLocalShadows().GetSRV();
                                    else if (address.RegisterIndex == 5u) desc = opaqueColorSRV;
                                    else if (address.RegisterIndex == 6u) desc = softDepthSRV;
                                }
                            } else if (range.descriptorType == nri::DescriptorType::SAMPLER) {
                                desc = m_GraphDefaultSampler.GetNative();
                                if (address.RegisterSpace == 2u && address.RegisterIndex == 1u) {
                                    desc = m_GraphShadowSampler.GetNative();
                                } else if (address.RegisterSpace == 2u && (address.RegisterIndex == 0u || address.RegisterIndex == 2u)) {
                                    desc = m_GraphPolicySamplers.at(ShaderSamplerPolicy::LinearClamp).GetNative();
                                }
                                for (const auto& samp : native.BindingPlan.Samplers) {
                                    if (samp.Address == address && samp.Policy != ShaderSamplerPolicy::Default) {
                                        const auto it = m_GraphPolicySamplers.find(samp.Policy);
                                        if (it == m_GraphPolicySamplers.end()) {
                                            ok = false;
                                            break;
                                        }
                                        desc = it->second.GetNative();
                                    }
                                }
                            }
                            if (!desc || range.descriptorNum != 1u) {
                                ok = false;
                                break;
                            }
                            const bool updated = (range.descriptorType == nri::DescriptorType::STRUCTURED_BUFFER)
                                ? activeSlot.GraphDescriptorPool.UpdateStructuredBuffer(set, static_cast<uint32_t>(rangeIndex), 0u, desc)
                                : activeSlot.GraphDescriptorPool.UpdateTexture(set, static_cast<uint32_t>(rangeIndex), 0u, desc);
                            if (!updated) {
                                ok = false;
                                break;
                            }
                        }
                    }

                    if (!ok) {
                        viewCtx.Diagnostics().AddFallback("vfx_material_graph_fallback: descriptor set binding failed");
                        continue;
                    }

                    draw.UseMaterialGraph = true;
                    draw.GraphDrawIndex = graphCursor++;
                }

                // Perform bulk GPU buffer uploads after all DrawCB/Graph adjustments
                if (!m_PreparedDraws.empty()) {
                    if (!EnsureSlotIndexCapacity(activeSlot, std::max<uint32_t>(1u, static_cast<uint32_t>(m_ScratchSortedIndices.size()))) ||
                        !EnsureSlotHeaderCapacity(activeSlot, std::max<uint32_t>(1u, static_cast<uint32_t>(m_ScratchHeaders.size()))) ||
                        !EnsureSlotCustomDataCapacity(activeSlot, std::max<uint32_t>(1u, static_cast<uint32_t>(m_ScratchCustomData.size()))) ||
                        !EnsureSlotDrawCBCapacity(activeSlot, std::max<uint32_t>(1u, drawCursor))) {
                        outError = "VFXTranslucentPass: failed to allocate index/header/CBV buffers";
                        return false;
                    }

                    if (!m_ScratchParticles.empty() &&
                        !activeSlot.ParticlesBuffer.UpdateData(
                            m_ScratchParticles.data(),
                            m_ScratchParticles.size() * sizeof(VFXRenderParticle))) {
                        outError = "VFXTranslucentPass: failed to upload GPU particle buffer";
                        return false;
                    }
                    if (!m_ScratchSortedIndices.empty() &&
                        !activeSlot.IndicesBuffer.UpdateData(
                            m_ScratchSortedIndices.data(),
                            m_ScratchSortedIndices.size() * sizeof(uint32_t))) {
                        outError = "VFXTranslucentPass: failed to upload GPU particle index buffer";
                        return false;
                    }
                    if (!m_ScratchRibbonNodes.empty() &&
                        !activeSlot.RibbonNodesBuffer.UpdateData(
                            m_ScratchRibbonNodes.data(),
                            m_ScratchRibbonNodes.size() * sizeof(VFXRibbonNode))) {
                        outError = "VFXTranslucentPass: failed to upload GPU ribbon node buffer";
                        return false;
                    }
                    if (!m_ScratchRibbonIndices.empty() &&
                        !activeSlot.RibbonIndexBuffer.UpdateData(
                            m_ScratchRibbonIndices.data(),
                            m_ScratchRibbonIndices.size() * sizeof(uint32_t))) {
                        outError = "VFXTranslucentPass: failed to upload GPU ribbon index buffer";
                        return false;
                    }
                    if (!m_ScratchHeaders.empty() &&
                        !activeSlot.HeadersBuffer.UpdateData(
                            m_ScratchHeaders.data(),
                            m_ScratchHeaders.size() * sizeof(VFXEmitterHeader))) {
                        outError = "VFXTranslucentPass: failed to upload GPU header buffer";
                        return false;
                    }
                    if (!activeSlot.DrawCBVBuffer.UpdateData(
                            m_ScratchDrawCBBytes.data(),
                            static_cast<size_t>(drawCursor) * sizeof(VFXDrawConstants))) {
                        outError = "VFXTranslucentPass: failed to upload GPU draw constant buffer";
                        return false;
                    }
                    if (!m_ScratchCustomData.empty() &&
                        !activeSlot.CustomDataBuffer.UpdateData(
                            m_ScratchCustomData.data(),
                            m_ScratchCustomData.size() * sizeof(glm::vec4))) {
                        outError = "VFXTranslucentPass: failed to upload GPU particle custom data";
                        return false;
                    }
                    if (velMatCursor > 0 &&
                        !activeSlot.VelocityMatBuffer.UpdateData(
                            m_ScratchVelocityMatBytes.data(),
                            static_cast<size_t>(velMatCursor) * sizeof(RHIMaterialConstants))) {
                        outError = "VFXTranslucentPass: failed to upload GPU velocity material buffer";
                        return false;
                    }

                    nri::Descriptor* dummyRibbonSRV = activeSlot.RibbonNodesBuffer.IsValid()
                        ? activeSlot.RibbonNodesBuffer.GetSRV()
                        : m_DummyRibbonBuffer.GetSRV();
                    nri::Descriptor* dummyCustomSRV = activeSlot.CustomDataBuffer.IsValid()
                        ? activeSlot.CustomDataBuffer.GetSRV()
                        : m_DummyCustomDataBuffer.GetSRV();
                    for (const auto& draw : m_PreparedDraws) {
                        if (!draw.IsGpuIndirect || !draw.GpuSpace7Set ||
                            !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer) {
                            continue;
                        }
                        if (!activeSlot.DescriptorPool.UpdateBufferRange(draw.GpuSpace7Set, 0u, 0u, {
                                draw.GpuParticlesBuffer->GetSRV(),
                                draw.GpuAliveIndicesBuffer->GetSRV(),
                                dummyRibbonSRV,
                                activeSlot.HeadersBuffer.GetSRV(),
                                dummyCustomSRV})) {
                            outError = "VFXTranslucentPass: failed to update GPU indirect space7 descriptor set";
                            return false;
                        }
                    }
                }

                // Update space2, space3, and space5 sets for active slot
                if (!activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space2Set, 0u, 0u, {
                        defaultIrr->GetSRV(), defaultPref->GetSRV(), defaultBRDF->GetSRV()}) ||
                    !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space2Set, 1u, 0u, {
                        opaqueColorSRV, softDepthSRV}) ||
                    !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space5Set, 0u, 0u, {
                        fogIntSRV, fogMediaSRV}) ||
                    !UpdateSpace3Set(activeSlot, fs)) {
                    outError = "VFXTranslucentPass: failed to update scene/fog/cluster descriptor sets";
                    return false;
                }

                activeSlot.NeedsCompletionStamp = true;
            }
        }

        m_PreparedGeometryThisView = true;
        return true;
    }

    bool VFXTranslucentPass::PrepareViewData(RenderGraph& graph,
                                               SceneFrameState& fs,
                                               const char* targetPassName,
                                               bool preTransparentStage,
                                               bool useSoftDepth,
                                               bool useFog,
                                               RHITexture* softDepthTex,
                                               uint32_t width,
                                               uint32_t height,
                                               ViewContext& viewCtx,
                                               std::string& outError) {
        if (!PrepareSharedGeometryAndDraws(fs, useSoftDepth, useFog, softDepthTex, width, height, viewCtx, outError)) {
            return false;
        }

        FrameSlot& activeSlot = m_Slots[m_ActiveSlot];
        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto defaultIrr = fs.EnvCoordinator->ActiveIrradiance();
        if (!defaultIrr) defaultIrr = RHIMaterial::GetDefaultIrradianceCubemap();
        auto defaultPref = fs.EnvCoordinator->ActivePrefilter();
        if (!defaultPref) defaultPref = RHIMaterial::GetDefaultPrefilterCubemap();
        auto defaultBRDF = fs.EnvCoordinator->ActiveBRDF();
        if (!defaultBRDF) defaultBRDF = RHIMaterial::GetDefaultBRDFLUT();
        auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!whiteTex || !blackTex || !defaultIrr || !defaultPref || !defaultBRDF || !emptyFog) {
            outError = "VFXTranslucentPass: default textures unavailable";
            return false;
        }

        nri::Descriptor* softDepthSRV = (useSoftDepth && softDepthTex && softDepthTex->IsValid())
            ? softDepthTex->GetSRV() : whiteTex->GetSRV();
        nri::Descriptor* opaqueColorSRV = blackTex->GetSRV();
        nri::Descriptor* fogIntSRV = (useFog && fs.FroxelIntegratedTex && fs.FroxelIntegratedTex->IsValid())
            ? fs.FroxelIntegratedTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogMediaSRV = (useFog && fs.ResolvedFogMediaTex && fs.ResolvedFogMediaTex->IsValid())
            ? fs.ResolvedFogMediaTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogCBV = (useFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

        // Ensure softDepth / fog SRVs are refreshed for translucent stages if Opaque/SurfaceNormal ran earlier
        bool hasStageDraws = false;
        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh && draw.PreTransparent == preTransparentStage) {
                hasStageDraws = true;
                break;
            }
        }
        if (!hasStageDraws) return true;

        if (!activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space2Set, 1u, 0u, {
                opaqueColorSRV, softDepthSRV}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space5Set, 0u, 0u, {
                fogIntSRV, fogMediaSRV}) ||
            !UpdateSpace3Set(activeSlot, fs)) {
            outError = "VFXTranslucentPass: failed to refresh translucent stage descriptor sets";
            return false;
        }

        if (!graph.DeclareRead(targetPassName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fs.ForwardPass->GetWindConstantBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fogCBV) ||
            !graph.DeclareRead(targetPassName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
            !graph.DeclareRead(targetPassName, activeSlot.DrawCBVBuffer.GetCBV()) ||
            !graph.DeclareBuffer(targetPassName, m_QuadIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer) ||
            !graph.DeclareRead(targetPassName, activeSlot.Space2Set) ||
            !graph.DeclareRead(targetPassName, activeSlot.Space5Set) ||
            !graph.DeclareRead(targetPassName, activeSlot.Space7Set) ||
            !DeclareSpace3Reads(graph, targetPassName, fs, activeSlot) ||
            !graph.DeclareRead(targetPassName, defaultIrr->GetSRV()) ||
            !graph.DeclareRead(targetPassName, defaultPref->GetSRV()) ||
            !graph.DeclareRead(targetPassName, defaultBRDF->GetSRV()) ||
            !graph.DeclareRead(targetPassName, opaqueColorSRV) ||
            !graph.DeclareRead(targetPassName, softDepthSRV) ||
            !graph.DeclareRead(targetPassName, fogIntSRV) ||
            !graph.DeclareRead(targetPassName, fogMediaSRV) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.RibbonNodesBuffer.IsValid() ? activeSlot.RibbonNodesBuffer.AcquireLease() : m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.CustomDataBuffer.IsValid() ? activeSlot.CustomDataBuffer.AcquireLease() : m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            outError = "VFXTranslucentPass: failed to declare RenderGraph reads";
            return false;
        }
        if (activeSlot.RibbonIndexBuffer.IsValid() && !m_ScratchRibbonIndices.empty()) {
            if (!graph.DeclareBuffer(targetPassName, activeSlot.RibbonIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer)) {
                outError = "VFXTranslucentPass: failed to declare ribbon index buffer read";
                return false;
            }
        }

        bool anyGraphDraw = false;
        for (const auto& draw : m_PreparedDraws) {
            if (draw.IsOpaqueOrCutoutMesh || draw.PreTransparent != preTransparentStage) continue;
            if (draw.IsGpuIndirect) {
                if (!draw.GpuSpace7Set || !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer || !draw.GpuIndirectArgsBuffer ||
                    !graph.DeclareRead(targetPassName, draw.GpuSpace7Set) ||
                    !graph.DeclareBuffer(targetPassName, draw.GpuParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(targetPassName, draw.GpuAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(targetPassName, draw.GpuIndirectArgsBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                    outError = "VFXTranslucentPass: failed to declare GPU indirect buffer reads";
                    return false;
                }
            }
            if (draw.GeometryMode == VFXGeometryMode::Mesh && draw.MeshView &&
                !SceneDrawListBuilder::DeclareMesh(graph, *m_Device, targetPassName, *draw.MeshView)) {
                outError = "VFXTranslucentPass: failed to declare translucent mesh buffers";
                return false;
            }
            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                anyGraphDraw = true;
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                for (const auto& buf : gres.ConstantBuffers) {
                    if (!graph.DeclareRead(targetPassName, buf.GetCBV())) {
                        outError = "VFXTranslucentPass: failed to declare graph cbuffer read";
                        return false;
                    }
                }
                for (auto* set : gres.Sets) {
                    if (!graph.DeclareRead(targetPassName, set)) {
                        outError = "VFXTranslucentPass: failed to declare graph descriptor set read";
                        return false;
                    }
                }
                for (const auto& tex : gres.Textures) {
                    if (tex && tex->GetSRV() && !graph.DeclareRead(targetPassName, tex->GetSRV())) {
                        outError = "VFXTranslucentPass: failed to declare graph texture read";
                        return false;
                    }
                }
            } else {
                if (!graph.DeclareRead(targetPassName, draw.MaterialSet) ||
                    !graph.DeclareRead(targetPassName, draw.TextureSRV) ||
                    !graph.DeclareRead(targetPassName, draw.NormalSRV)) {
                    outError = "VFXTranslucentPass: failed to declare material descriptor reads";
                    return false;
                }
            }
        }
        if (anyGraphDraw) {
            if ((fs.AdditiveFogCBV && !graph.DeclareRead(targetPassName, fs.AdditiveFogCBV)) ||
                !graph.DeclareRead(targetPassName, fs.ShadowsPass->GetCascadedShadows().GetConstantsCBV()) ||
                !graph.DeclareRead(targetPassName, fs.ShadowsPass->GetLocalShadows().GetConstantsCBV()) ||
                !graph.DeclareRead(targetPassName, fs.ShadowsPass->GetCascadedShadows().GetSRV()) ||
                !graph.DeclareRead(targetPassName, fs.ShadowsPass->GetLocalShadows().GetSRV()) ||
                (fs.ForwardPass->GetAreaLightLTC().IsValid() &&
                 !graph.DeclareRead(targetPassName, fs.ForwardPass->GetAreaLightLTC().GetSRV()))) {
                outError = "VFXTranslucentPass: failed to declare graph lighting reads";
                return false;
            }
            if (fs.UseDDGI) {
                if ((fs.DDGIIrradTex && fs.DDGIIrradTex->GetSRV() &&
                     !graph.DeclareRead(targetPassName, fs.DDGIIrradTex->GetSRV())) ||
                    (fs.DDGIDistTex && fs.DDGIDistTex->GetSRV() &&
                     !graph.DeclareRead(targetPassName, fs.DDGIDistTex->GetSRV()))) {
                    outError = "VFXTranslucentPass: failed to declare graph DDGI reads";
                    return false;
                }
            }
            for (const auto& probeTex : fs.EnvCoordinator->GetActiveProbePrefilters()) {
                if (probeTex && probeTex->IsValid() && !fs.FeedbackFilter.IsFeedbackTexture(*probeTex) &&
                    !graph.DeclareRead(targetPassName, probeTex->GetSRV())) {
                    outError = "VFXTranslucentPass: failed to declare graph probe reads";
                    return false;
                }
            }
            for (const auto& octTex : fs.EnvCoordinator->GetActiveProbeOctahedrals()) {
                if (octTex && octTex->IsValid() && !fs.FeedbackFilter.IsFeedbackTexture(*octTex) &&
                    !graph.DeclareRead(targetPassName, octTex->GetSRV())) {
                    outError = "VFXTranslucentPass: failed to declare graph octahedral probe reads";
                    return false;
                }
            }
        }

        return true;
    }

    bool VFXTranslucentPass::HasOpaqueMeshDraws() const {
        return std::any_of(m_PreparedDraws.begin(), m_PreparedDraws.end(), [](const VFXPreparedDrawItem& d) {
            return d.IsOpaqueOrCutoutMesh && d.ParticleCount > 0u && d.MeshView && d.MeshView->IsValid();
        });
    }

    bool VFXTranslucentPass::DeclareOpaqueMeshReads(RenderGraph& graph,
                                                      const char* passName,
                                                      const SceneFrameState& fs,
                                                      bool includeGraphDraws,
                                                      bool forVelocity) const {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !m_Device || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        const auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!activeSlot.Space7Set || !activeSlot.DrawCBVBuffer.IsValid()) return false;

        if (!graph.DeclareRead(passName, activeSlot.DrawCBVBuffer.GetCBV()) ||
            !graph.DeclareRead(passName, activeSlot.Space7Set) ||
            !graph.DeclareBuffer(passName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.RibbonNodesBuffer.IsValid() ? activeSlot.RibbonNodesBuffer.AcquireLease() : m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.CustomDataBuffer.IsValid() ? activeSlot.CustomDataBuffer.AcquireLease() : m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            return false;
        }
        if (forVelocity && activeSlot.VelocityMatBuffer.IsValid()) {
            if (!graph.DeclareRead(passName, activeSlot.VelocityMatBuffer.GetCBV())) return false;
            if (activeSlot.VelocitySpace2Set && !graph.DeclareRead(passName, activeSlot.VelocitySpace2Set)) return false;
            if (m_DummyDecalHashTexture.IsValid() && !graph.DeclareRead(passName, m_DummyDecalHashTexture.GetSRV())) return false;
        }
        if (!forVelocity) {
            if (!graph.DeclareRead(passName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.ForwardPass->GetWindConstantBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, m_DisabledFogCBV.GetCBV()) ||
                !graph.DeclareRead(passName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
                !graph.DeclareRead(passName, activeSlot.Space2Set) ||
                !graph.DeclareRead(passName, activeSlot.Space5Set) ||
                !DeclareSpace3Reads(graph, passName, fs, activeSlot)) {
                return false;
            }
        }

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || !draw.MeshView || !draw.MeshView->IsValid()) continue;
            if (draw.IsGpuIndirect) {
                if (!draw.GpuSpace7Set || !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer || !draw.GpuIndirectArgsBuffer ||
                    !graph.DeclareRead(passName, draw.GpuSpace7Set) ||
                    !graph.DeclareBuffer(passName, draw.GpuParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuIndirectArgsBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                    return false;
                }
            }
            if (!SceneDrawListBuilder::DeclareMesh(graph, *m_Device, passName, *draw.MeshView)) return false;
            if (includeGraphDraws && draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                for (const auto& buf : gres.ConstantBuffers) {
                    if (!graph.DeclareRead(passName, buf.GetCBV())) return false;
                }
                for (auto* set : gres.Sets) {
                    if (!graph.DeclareRead(passName, set)) return false;
                }
                for (const auto& tex : gres.Textures) {
                    if (tex && tex->GetSRV() && !graph.DeclareRead(passName, tex->GetSRV())) return false;
                }
            } else {
                if (!graph.DeclareRead(passName, draw.MaterialSet) ||
                    !graph.DeclareRead(passName, draw.TextureSRV) ||
                    !graph.DeclareRead(passName, draw.NormalSRV)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool VFXTranslucentPass::RecordOpaqueMeshDraws(RHICommandBuffer& commands,
                                                     PassRecorder& recorder,
                                                     SceneFrameState& fs,
                                                     nri::Format colorFormat,
                                                     nri::Format depthFormat,
                                                     uint8_t sampleCount,
                                                     bool reflectionTerms,
                                                     bool sssTerms,
                                                     bool reverseWinding,
                                                     uint32_t& drawCallCount,
                                                     bool depthEqual) {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        const RHIPipelineLayout* currentLayout = nullptr;
        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinOpaqueGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, m_DisabledFogCBV.GetCBV());
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
            currentLayout = &m_PipelineLayout;
            currentSpace7Set = activeSlot.Space7Set;
            return recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;

            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                nri::Pipeline* gpipe = (gres.Generation && gres.Layout)
                    ? CreateCustomMaterialParticlePipeline(
                        *gres.Generation, draw.BlendMode, colorFormat, depthFormat, sampleCount,
                        false, VFXGeometryMode::Mesh, false, draw.Cull, !depthEqual, reflectionTerms, sssTerms, reverseWinding)
                    : nullptr;
                if (gpipe && gres.Layout) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) {
                            return false;
                        }
                    }
                    commands.SetPipeline(gpipe);
                    draw.MeshView->Bind(commands);
                    if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                        (void)commands.RecordDrawIndexedIndirect(
                            *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
                    } else {
                        draw.MeshView->Draw(commands, draw.ParticleCount);
                    }
                    currentLayout = gres.Layout;
                    currentPipeline = gpipe;
                    drawCallCount += 1u;
                    m_LastDrawCallCount += 1u;
                    m_LastRenderedParticleCount += draw.ParticleCount;
                    continue;
                }
            }

            if (currentLayout != &m_PipelineLayout) {
                if (!bindBuiltinOpaqueGlobals()) return false;
                currentPipeline = nullptr;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreatePipeline(
                draw.BlendMode, colorFormat, depthFormat, sampleCount,
                false, VFXGeometryMode::Mesh, false, draw.Cull, !depthEqual,
                reflectionTerms, sssTerms, reverseWinding, false, depthEqual);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
            m_LastDrawCallCount += 1u;
            m_LastRenderedParticleCount += draw.ParticleCount;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::RecordOpaqueMeshReceiverPrepDraws(RHI::RHICommandBuffer& commands,
                                                                 PassRecorder& recorder,
                                                                 SceneFrameState& fs,
                                                                 nri::Format depthFormat,
                                                                 uint8_t sampleCount,
                                                                 bool reverseWinding,
                                                                 uint32_t& drawCallCount) {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        bool globalsBound = false;
        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;
            if (draw.UseMaterialGraph) continue;

            if (!globalsBound) {
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
                activeSlot.DescriptorPool.Bind(commands.GetNative());
                commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
                commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
                commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
                commands.SetRootDescriptor(4u, m_DisabledFogCBV.GetCBV());
                commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
                if (!recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS)) {
                    return false;
                }
                globalsBound = true;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreatePipeline(
                draw.BlendMode, nri::Format::RGBA16_SFLOAT, depthFormat, sampleCount,
                false, VFXGeometryMode::Mesh, false, draw.Cull, true,
                false, false, reverseWinding, true, false);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::RecordOpaqueMeshNormalDraws(RHICommandBuffer& commands,
                                                           PassRecorder& recorder,
                                                           SceneFrameState& fs,
                                                           nri::Format normalFormat,
                                                           nri::Format depthFormat,
                                                           uint8_t sampleCount,
                                                           bool useGTAO,
                                                           bool reverseWinding,
                                                           uint32_t& drawCallCount) {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        const RHIPipelineLayout* currentLayout = nullptr;
        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinNormalGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, m_DisabledFogCBV.GetCBV());
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
            currentLayout = &m_PipelineLayout;
            currentSpace7Set = activeSlot.Space7Set;
            return recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;

            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                nri::Pipeline* normPipe = (gres.Generation && gres.Layout && gres.Generation->HasParticleNormalPass)
                    ? CreateCustomMaterialParticlePipeline(
                        *gres.Generation, draw.BlendMode, normalFormat, depthFormat, sampleCount,
                        false, VFXGeometryMode::Mesh, true, draw.Cull, useGTAO, false, false, reverseWinding)
                    : nullptr;
                if (normPipe && gres.Layout) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) {
                            return false;
                        }
                    }
                    commands.SetPipeline(normPipe);
                    draw.MeshView->Bind(commands);
                    draw.MeshView->Draw(commands, draw.ParticleCount);
                    currentLayout = gres.Layout;
                    currentPipeline = normPipe;
                    drawCallCount += 1u;
                    continue;
                }
            }

            if (currentLayout != &m_PipelineLayout) {
                if (!bindBuiltinNormalGlobals()) return false;
                currentPipeline = nullptr;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreatePipeline(
                draw.BlendMode, normalFormat, depthFormat, sampleCount,
                false, VFXGeometryMode::Mesh, true, draw.Cull, useGTAO, false, false, reverseWinding);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::RecordOpaqueMeshVelocityDraws(RHICommandBuffer& commands,
                                                             PassRecorder& recorder,
                                                             SceneFrameState& fs,
                                                             nri::Descriptor* velocitySceneCBV,
                                                             nri::Format depthFormat,
                                                             bool reverseWinding,
                                                             uint32_t& drawCallCount) {
        (void)fs;
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !velocitySceneCBV || !m_VelocityParticlePipelineLayout.IsValid()) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityParticlePipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());
        commands.SetRootDescriptor(0u, velocitySceneCBV);
        if (!recorder.BindDescriptor(1u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(2u, activeSlot.VelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
            return false;
        }

        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(1u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreateVelocityMeshPipeline(depthFormat, draw.Cull, reverseWinding);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(1u, activeSlot.VelocityMatBuffer.GetCBV(), draw.VelocityMatSliceOffset);
            commands.SetRootDescriptor(2u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::DeclareReactiveReads(RenderGraph& graph,
                                                    const char* passName,
                                                    const SceneFrameState& fs) const {
        if (m_PreparedDraws.empty() || !m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return true;
        const auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!activeSlot.Space2Set || !activeSlot.Space5Set || !activeSlot.Space7Set) return true;

        nri::Descriptor* fogCBV = (fs.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

        if (!graph.DeclareRead(passName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fs.ForwardPass->GetWindConstantBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fogCBV) ||
            !graph.DeclareRead(passName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
            !graph.DeclareRead(passName, activeSlot.DrawCBVBuffer.GetCBV()) ||
            !graph.DeclareBuffer(passName, m_QuadIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer) ||
            !graph.DeclareRead(passName, activeSlot.Space2Set) ||
            !graph.DeclareRead(passName, activeSlot.Space5Set) ||
            !graph.DeclareRead(passName, activeSlot.Space7Set) ||
            !DeclareSpace3Reads(graph, passName, fs, activeSlot) ||
            !graph.DeclareBuffer(passName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.CustomDataBuffer.IsValid() ? activeSlot.CustomDataBuffer.AcquireLease() : m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            return false;
        }
        for (const auto& draw : m_PreparedDraws) {
            if (draw.IsOpaqueOrCutoutMesh) continue;
            if (draw.IsGpuIndirect) {
                if (!draw.GpuSpace7Set || !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer || !draw.GpuIndirectArgsBuffer ||
                    !graph.DeclareRead(passName, draw.GpuSpace7Set) ||
                    !graph.DeclareBuffer(passName, draw.GpuParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuIndirectArgsBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                    return false;
                }
            }
            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                if (gres.ReactivePipeline) {
                    for (const auto& buf : gres.ConstantBuffers) {
                        if (!graph.DeclareRead(passName, buf.GetCBV())) return false;
                    }
                    for (auto* set : gres.Sets) {
                        if (!graph.DeclareRead(passName, set)) return false;
                    }
                    for (const auto& tex : gres.Textures) {
                        if (tex && tex->GetSRV() && !graph.DeclareRead(passName, tex->GetSRV())) return false;
                    }
                    continue;
                }
            }
            if (!graph.DeclareRead(passName, draw.MaterialSet) ||
                !graph.DeclareRead(passName, draw.TextureSRV) ||
                !graph.DeclareRead(passName, draw.NormalSRV)) {
                return false;
            }
        }
        return true;
    }

    bool VFXTranslucentPass::RecordReactiveDraws(RHICommandBuffer& commands,
                                                   PassRecorder& recorder,
                                                   SceneFrameState& fs,
                                                   nri::Format depthFormat,
                                                   uint8_t sampleCount,
                                                   uint32_t& drawCallCount) {
        if (m_PreparedDraws.empty()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        nri::Pipeline* pipeline = GetOrCreatePipeline(
            VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, depthFormat, sampleCount, true);
        if (!pipeline) return false;

        commands.SetPipeline(pipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());

        nri::Descriptor* fogCBV = (fs.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();
        commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
        commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
        commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(4u, fogCBV);
        commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());

        if (!recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS)) {
            return false;
        }
        commands.SetIndexBuffer(m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);

        const RHIPipelineLayout* activeLayout = &m_PipelineLayout;
        nri::Pipeline* activePipeline = nullptr;
        nri::Buffer* boundIB = nullptr;
        nri::IndexType boundIT = nri::IndexType::UINT16;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, fogCBV);
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
            activeLayout = &m_PipelineLayout;
            currentSpace7Set = activeSlot.Space7Set;
            return recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };

        for (const auto& draw : m_PreparedDraws) {
            if (draw.IsOpaqueOrCutoutMesh) continue;
            const uint32_t itemCount = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
            if (itemCount == 0u) continue;
            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                nri::Pipeline* rPipe = gres.ReactivePipeline;
                if (draw.GeometryMode != VFXGeometryMode::Billboard && gres.Generation && gres.Layout) {
                    rPipe = CreateCustomMaterialParticlePipeline(
                        *gres.Generation, draw.BlendMode, nri::Format::R8_UNORM, depthFormat, sampleCount, true,
                        draw.GeometryMode);
                }
                if (rPipe && gres.Layout) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) return false;
                    }
                    commands.SetPipeline(rPipe);
                    RecordGeometryDraw(commands, draw, m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
                    activeLayout = gres.Layout;
                    activePipeline = rPipe;
                    drawCallCount += 1u;
                    continue;
                }
            }
            if (activeLayout != &m_PipelineLayout) {
                if (!bindBuiltinGlobals()) return false;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* reactivePipe = GetOrCreatePipeline(
                VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, depthFormat, sampleCount, true,
                draw.GeometryMode, false, draw.Cull, false);
            if (!reactivePipe) return false;
            if (activePipeline != reactivePipe) {
                commands.SetPipeline(reactivePipe);
                activePipeline = reactivePipe;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            RecordGeometryDraw(commands, draw, m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    RenderPassResult VFXTranslucentPass::StagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized()) {
            return RenderPassResult::Failed("VFXTranslucent: uninitialized");
        }
        if (!m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return {RenderPassStatus::Disabled, m_PreTransparent ? "VFXTranslucentPre: disabled" : "VFXTranslucent: disabled"};
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("VFXTranslucent: incomplete active frame context");
        }
        return {};
    }

    void VFXTranslucentPass::StagePass::Declare(RenderGraph& graph) {
        if (!m_Binding.has_value() || !m_Binding->Enabled) return;
        const auto& b = *m_Binding;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (b.CopyDepth) {
            graph.AddPass("VFXDepthCopy", {
                {b.SceneDepth, Layout::CopySource},
                {b.SoftDepth, Layout::CopyDest, Access::Write}});
        }

        std::vector<RenderGraph::Use> uses{{b.SceneColor, Layout::ColorAttachment, Access::Write, Load::Load}};
        if (b.SceneDepthDSV) {
            uses.push_back({b.SceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load});
        }
        if (b.UseSoftDepth) {
            uses.push_back({b.SoftDepth, Layout::ShaderResource});
        }
        if (b.UseFog) {
            uses.push_back({b.FogIntegrated, Layout::ShaderResource});
            uses.push_back({b.FogResolved, Layout::ShaderResource});
        }
        if (b.FrameState) {
            if (b.FrameState->Shadows.SampledCascadeAtlas) {
                uses.push_back({b.FrameState->Shadows.CascadeAtlas, Layout::ShaderResource});
            }
            if (b.FrameState->Shadows.SampledLocalAtlas) {
                uses.push_back({b.FrameState->Shadows.LocalShadowAtlas, Layout::ShaderResource});
            }
            if (b.FrameState->UseDDGI) {
                uses.push_back({b.DDGIOutput, Layout::ShaderResource});
                uses.push_back({b.DDGIDistanceOutput, Layout::ShaderResource});
            }
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VFXTranslucentPass::StagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return RenderPassResult::Failed("VFXTranslucent: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;

        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "VFXTranslucent: queue preparation failed"
                : fs.QueuesPrepareError);
        }

        std::string prepError;
        if (!m_Owner->PrepareViewData(
                *context.Graph, fs, GetName(), m_PreTransparent,
                b.UseSoftDepth, b.UseFog, b.SoftDepthTexture, b.Width, b.Height,
                *context.View, prepError)) {
            return RenderPassResult::Failed(prepError.empty() ? "VFXTranslucent: prepare failed" : prepError);
        }
        return {};
    }

    RenderPassResult VFXTranslucentPass::StagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->FrameState || !context.Commands) {
            return RenderPassResult::Failed("VFXTranslucent: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& commands = *context.Commands;

        if (b.CopyDepth) {
            if (!m_Recorder.BeginPass("VFXDepthCopy") || !b.SoftDepthTexture || !b.SceneDepthTexture) {
                return RenderPassResult::Failed("VFXDepthCopy: recording failed");
            }
            commands.CopyTexture(*b.SoftDepthTexture->GetNative(), nullptr, *b.SceneDepthTexture, nullptr);
        }

        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXTranslucent: begin pass failed");
        }

        bool anyForStage = false;
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            const uint32_t count = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
            if (!draw.IsOpaqueOrCutoutMesh && draw.PreTransparent == m_PreTransparent && count > 0u) {
                anyForStage = true;
                break;
            }
        }
        if (!anyForStage) {
            return {};
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = b.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAtt;
        renderDesc.colorNum = 1;
        nri::AttachmentDesc depthAtt{};
        if (b.SceneDepthDSV) {
            depthAtt.descriptor = b.SceneDepthDSV;
            depthAtt.loadOp = nri::LoadOp::LOAD;
            depthAtt.storeOp = nri::StoreOp::STORE;
            renderDesc.depth = depthAtt;
        }
        m_Recorder.BeginRendering(renderDesc);

        const ViewPixelRect vpRect = b.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, b.Width, b.Height}
            : b.ViewportPixelRect;
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        commands.SetScissor({
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)});

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());

        nri::Descriptor* fogCBV = (b.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_Owner->m_DisabledFogCBV.GetCBV();
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinStageGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, fogCBV);
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_Owner->m_DisabledDDGICBV.GetCBV());
            currentSpace7Set = activeSlot.Space7Set;
            return m_Recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   m_Recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   m_Recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   m_Recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };
        if (!bindBuiltinStageGlobals()) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("VFXTranslucent: descriptor binding failed");
        }
        commands.SetIndexBuffer(m_Owner->m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);

        const RHIPipelineLayout* currentLayout = &m_Owner->m_PipelineLayout;
        nri::Pipeline* currentPipeline = nullptr;
        nri::Buffer* boundIB = m_Owner->m_QuadIndexBuffer.GetNative();
        nri::IndexType boundIT = nri::IndexType::UINT16;
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            const uint32_t count = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
            if (draw.IsOpaqueOrCutoutMesh || draw.PreTransparent != m_PreTransparent || count == 0u) continue;

            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                if (gres.Layout && gres.Pipeline && gres.PipelineLease.IsLive()) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!m_Recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VFXTranslucent: graph descriptor bind failed");
                        }
                    }
                    commands.SetPipeline(gres.Pipeline);
                    RecordGeometryDraw(commands, draw, m_Owner->m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
                    currentLayout = gres.Layout;
                    currentPipeline = gres.Pipeline;
                    m_Owner->m_LastDrawCallCount += 1u;
                    m_Owner->m_LastRenderedParticleCount += (draw.GeometryMode == VFXGeometryMode::Ribbon) ? 1u : draw.ParticleCount;
                    if (b.DrawCallCount) *b.DrawCallCount += 1u;
                    continue;
                }
            }

            if (currentLayout != &m_Owner->m_PipelineLayout) {
                if (!bindBuiltinStageGlobals()) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXTranslucent: descriptor binding failed");
                }
                currentLayout = &m_Owner->m_PipelineLayout;
                currentPipeline = nullptr;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!m_Recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXTranslucent: gpu space7 descriptor bind failed");
                }
                currentSpace7Set = targetSpace7;
            }

            nri::Pipeline* pipeline = m_Owner->GetOrCreatePipeline(
                draw.BlendMode, b.SceneTargetFormat, b.DepthFormat, b.SampleCount, false,
                draw.GeometryMode, false, draw.Cull, false);
            if (!pipeline) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VFXTranslucent: pipeline creation failed");
            }
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!m_Recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VFXTranslucent: material descriptor bind failed");
            }
            RecordGeometryDraw(commands, draw, m_Owner->m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
            m_Owner->m_LastDrawCallCount += 1u;
            m_Owner->m_LastRenderedParticleCount += (draw.GeometryMode == VFXGeometryMode::Ribbon) ? 1u : draw.ParticleCount;
            if (b.DrawCallCount) *b.DrawCallCount += 1u;
        }

        m_Recorder.EndRendering();
        return commands.IsRecording()
            ? RenderPassResult{}
            : RenderPassResult::Failed("VFXTranslucent: command recording error");
    }

    void VFXTranslucentPass::StagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

} // namespace Kite::Passes
