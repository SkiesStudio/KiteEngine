#include "GeometrySurfacePass.hpp"
#include "ForwardOpaquePass.hpp"
#include "SceneDrawListBuilder.hpp"
#include "SceneFrameState.hpp"
#include "VFXTranslucentPass.hpp"
#include <Kite/RenderContracts.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <algorithm>
#include <glm/gtc/matrix_inverse.hpp>

namespace Kite::Passes {
    using namespace RHI;
    static constexpr uint32_t kGeometryForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;

    bool GeometrySurfacePass::Init(const RHIDevice& device,
                                   const RHIPipelineLayout& forwardPipelineLayout,
                                   const RHIShaderBytecode& forwardVertexShader,
                                   const RHIShaderBytecode& forwardSkinnedVertexShader) {
        Shutdown();
        m_ForwardPipelineLayout = &forwardPipelineLayout;
        m_ForwardVertexShader = &forwardVertexShader;
        m_ForwardSkinnedVertexShader = &forwardSkinnedVertexShader;

        if (!CompileShaders(device) || !CreateVelocityPipelineLayout() || !CreateVelocityPipeline()) {
            Shutdown();
            return false;
        }
        if (!m_DefaultVelocityMaterialBuffer.Init(
                RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "VelocityDefaultMaterial")) ||
            !m_DefaultReactiveMaterialBuffer.Init(
                RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "ReactiveDefaultMaterial"))) {
            Shutdown();
            return false;
        }
        {
            RHITextureDesc hashDesc{};
            hashDesc.Width = 1u;
            hashDesc.Height = 1u;
            hashDesc.Format = RHITextureFormat::R32_UINT;
            hashDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            hashDesc.DebugName = "VelocityFallbackDecalHash";
            if (!m_FallbackDecalHashTexture.Init(hashDesc)) {
                Shutdown();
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
            upload.texture = m_FallbackDecalHashTexture.GetNative();
            upload.planes = nri::PlaneBits::COLOR;
            upload.after.access = nri::AccessBits::SHADER_RESOURCE;
            upload.after.layout = nri::Layout::SHADER_RESOURCE;
            upload.after.stages = nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER;
            if (RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                Shutdown();
                return false;
            }
            RHIDescriptorPoolDesc poolDesc = RHIDescriptorPoolDesc::Tier2Bindless(8u, 4u);
            poolDesc.MaxStructuredBuffers = 0u;
            poolDesc.MaxSamplers = 0u;
            poolDesc.DebugName = "GeometryVelocitySpace2FallbackPool";
            if (!m_FallbackVelocitySpace2Pool.Init(poolDesc)) {
                Shutdown();
                return false;
            }
            m_FallbackVelocitySpace2Set = m_FallbackVelocitySpace2Pool.AllocateDescriptorSet(m_VelocityMeshPipelineLayout, 2u);
            if (!m_FallbackVelocitySpace2Set ||
                !m_FallbackVelocitySpace2Pool.UpdateTextureRange(m_FallbackVelocitySpace2Set, 0u, 0u,
                    { m_FallbackDecalHashTexture.GetSRV(), m_FallbackDecalHashTexture.GetSRV() })) {
                Shutdown();
                return false;
            }
        }
        RHIMaterialConstants defaultVelMat{};
        defaultVelMat.Reserved[3] = glm::vec4(1.0f, 0.5f, 0.0f, 1.0f);
        if (!m_DefaultVelocityMaterialBuffer.UpdateData(&defaultVelMat, sizeof(defaultVelMat))) {
            Shutdown();
            return false;
        }
        RHIMaterialConstants defaultReactMat{};
        defaultReactMat.Reserved[3] = glm::vec4(0.85f, 0.5f, 2.0f, 1.0f);
        if (!m_DefaultReactiveMaterialBuffer.UpdateData(&defaultReactMat, sizeof(defaultReactMat))) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void GeometrySurfacePass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_VelocityBgPipeline = nullptr;
        m_VelVisCompositePipeline = nullptr;
        m_VelocityBgPipelineLayout.Shutdown();
        m_VelocityMeshPipelineLayout.Shutdown();
        m_VelVisCompositeLayout.Shutdown();
        m_DefaultVelocityMaterialBuffer.Shutdown();
        m_DefaultReactiveMaterialBuffer.Shutdown();
        m_FallbackVelocitySpace2Set = nullptr;
        m_FallbackVelocitySpace2Pool.Shutdown();
        m_FallbackDecalHashTexture.Shutdown();
        m_SurfaceNormalPixelShader = {};
        m_VelocityBgVertexShader = {};
        m_VelocityBgPixelShader = {};
        m_VelocityMeshVertexShader = {};
        m_VelocityMeshSkinnedVertexShader = {};
        m_VelocityMeshPixelShader = {};
        m_VelVisCompositeVertexShader = {};
        m_VelVisCompositePixelShader = {};
        m_ReactiveMeshPixelShader = {};
        m_ForwardPipelineLayout = nullptr;
        m_ForwardVertexShader = nullptr;
        m_ForwardSkinnedVertexShader = nullptr;
        m_Initialized = false;
    }

    bool GeometrySurfacePass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path normalPath;
        std::string normalSource;
        if (!LoadSceneShaderSource("SurfaceNormal.hlsl", normalPath, normalSource, "GeometrySurfacePass::SurfaceNormal")) {
            return false;
        }
        if (!CompileSceneShaderEntry(device, normalSource, normalPath, "PSMain",
                                     RHIShaderStage::Fragment, m_SurfaceNormalPixelShader, "GeometrySurfacePass SurfaceNormal PS")) {
            return false;
        }

        std::filesystem::path velPath;
        std::string velSource;
        if (!LoadSceneShaderSource("Velocity.hlsl", velPath, velSource, "GeometrySurfacePass::Velocity")) {
            return false;
        }
        std::filesystem::path visCompPath;
        std::string visCompSource;
        if (!LoadSceneShaderSource("MotionVectorsVisComposite.hlsl", visCompPath, visCompSource, "GeometrySurfacePass::MotionVectorsVisComposite")) {
            return false;
        }
        return CompileSceneShaderEntry(device, velSource, velPath, "VSBackground",
                                       RHIShaderStage::Vertex, m_VelocityBgVertexShader, "GeometrySurfacePass Velocity BG VS") &&
               CompileSceneShaderEntry(device, velSource, velPath, "PSBackground",
                                       RHIShaderStage::Fragment, m_VelocityBgPixelShader, "GeometrySurfacePass Velocity BG PS") &&
               CompileSceneShaderEntry(device, velSource, velPath, "VSMesh",
                                       RHIShaderStage::Vertex, m_VelocityMeshVertexShader, "GeometrySurfacePass Velocity Mesh VS") &&
               CompileSceneShaderEntry(device, velSource, velPath, "VSMeshSkinned",
                                       RHIShaderStage::Vertex, m_VelocityMeshSkinnedVertexShader, "GeometrySurfacePass Velocity Skinned Mesh VS", { { "KITE_SKINNED_VERTEX", "1" } }) &&
               CompileSceneShaderEntry(device, velSource, velPath, "PSMesh",
                                       RHIShaderStage::Fragment, m_VelocityMeshPixelShader, "GeometrySurfacePass Velocity Mesh PS") &&
               CompileSceneShaderEntry(device, visCompSource, visCompPath, "VSMain",
                                       RHIShaderStage::Vertex, m_VelVisCompositeVertexShader, "GeometrySurfacePass MotionVectorsVisComposite VS") &&
               CompileSceneShaderEntry(device, visCompSource, visCompPath, "PSMain",
                                       RHIShaderStage::Fragment, m_VelVisCompositePixelShader, "GeometrySurfacePass MotionVectorsVisComposite PS") &&
               CompileSceneShaderEntry(device, velSource, velPath, "PSReactive",
                                       RHIShaderStage::Fragment, m_ReactiveMeshPixelShader, "GeometrySurfacePass Reactive Mesh PS");
    }

    bool GeometrySurfacePass::CreateVelocityPipelineLayout() {
        nri::RootDescriptorDesc bgRoot{};
        bgRoot.registerIndex = 1;
        bgRoot.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        bgRoot.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        nri::PipelineLayoutDesc bgLayoutDesc{};
        bgLayoutDesc.rootRegisterSpace = 0;
        bgLayoutDesc.rootDescriptors = &bgRoot;
        bgLayoutDesc.rootDescriptorNum = 1;
        bgLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_VelocityBgPipelineLayout.Init(bgLayoutDesc)) return false;

        nri::RootConstantDesc meshRootConst{};
        meshRootConst.registerIndex = 0;
        meshRootConst.size = sizeof(RHIVelocityObjectConstants);
        meshRootConst.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::RootDescriptorDesc meshRootCBVs[3]{};
        meshRootCBVs[0].registerIndex = 1;
        meshRootCBVs[0].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        meshRootCBVs[0].shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        meshRootCBVs[1].registerIndex = 3;
        meshRootCBVs[1].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        meshRootCBVs[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        meshRootCBVs[2].registerIndex = 2;
        meshRootCBVs[2].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        meshRootCBVs[2].shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::RootSamplerDesc meshSampler{};
        meshSampler.registerIndex = 0;
        meshSampler.desc = RHISamplerDesc::Anisotropic16x().ToNRIDesc();
        meshSampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorRangeDesc meshRange{};
        meshRange.baseRegisterIndex = 0;
        meshRange.descriptorNum = kGeometryForwardTextureCount;
        meshRange.descriptorType = nri::DescriptorType::TEXTURE;
        meshRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        meshRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc skinRange{};
        skinRange.baseRegisterIndex = 0;
        skinRange.descriptorNum = 1;
        skinRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        skinRange.shaderStages = nri::StageBits::VERTEX_SHADER;
        skinRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorRangeDesc decalHashRange{};
        decalHashRange.baseRegisterIndex = 0;
        decalHashRange.descriptorNum = 2;
        decalHashRange.descriptorType = nri::DescriptorType::TEXTURE;
        decalHashRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        decalHashRange.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc meshSets[3]{};
        meshSets[0].registerSpace = 1;
        meshSets[0].ranges = &meshRange;
        meshSets[0].rangeNum = 1;
        meshSets[1].registerSpace = 6;
        meshSets[1].ranges = &skinRange;
        meshSets[1].rangeNum = 1;
        meshSets[2].registerSpace = 2;
        meshSets[2].ranges = &decalHashRange;
        meshSets[2].rangeNum = 1;

        nri::PipelineLayoutDesc meshLayoutDesc{};
        meshLayoutDesc.rootRegisterSpace = 0;
        meshLayoutDesc.rootConstants = &meshRootConst;
        meshLayoutDesc.rootConstantNum = 1;
        meshLayoutDesc.rootDescriptors = meshRootCBVs;
        meshLayoutDesc.rootDescriptorNum = 3;
        meshLayoutDesc.rootSamplers = &meshSampler;
        meshLayoutDesc.rootSamplerNum = 1;
        meshLayoutDesc.descriptorSets = meshSets;
        meshLayoutDesc.descriptorSetNum = 3;
        meshLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_VelocityMeshPipelineLayout.Init(meshLayoutDesc)) return false;

        nri::DescriptorRangeDesc compRange{};
        compRange.baseRegisterIndex = 0;
        compRange.descriptorNum = 1;
        compRange.descriptorType = nri::DescriptorType::TEXTURE;
        compRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        compRange.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorSetDesc compSet{};
        compSet.registerSpace = 1;
        compSet.ranges = &compRange;
        compSet.rangeNum = 1;

        nri::PipelineLayoutDesc compLayoutDesc{};
        compLayoutDesc.rootRegisterSpace = 0;
        compLayoutDesc.descriptorSets = &compSet;
        compLayoutDesc.descriptorSetNum = 1;
        compLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_VelVisCompositeLayout.Init(compLayoutDesc);
    }

    bool GeometrySurfacePass::CreateVelocityPipeline() {
        RHIGraphicsPipelineDesc bgDesc;
        bgDesc.Layout = &m_VelocityBgPipelineLayout;
        bgDesc.Shaders = { m_VelocityBgVertexShader, m_VelocityBgPixelShader };
        bgDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        bgDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        bgDesc.Rasterizer.FrontCounterClockwise = false;
        bgDesc.DepthStencil.DepthTestEnable = false;
        bgDesc.DepthStencil.DepthWriteEnable = false;
        bgDesc.DepthStencil.DepthCompareOp = nri::CompareOp::ALWAYS;
        bgDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
        bgDesc.ColorAttachmentFormats = { nri::Format::RG16_SFLOAT, nri::Format::R32_SFLOAT };
        bgDesc.VertexInput = RHIVertexInputDesc{};
        m_VelocityBgPipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(bgDesc);

        RHIGraphicsPipelineDesc visCompDesc = bgDesc;
        visCompDesc.Layout = &m_VelVisCompositeLayout;
        visCompDesc.Shaders = { m_VelVisCompositeVertexShader, m_VelVisCompositePixelShader };
        m_VelVisCompositePipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(visCompDesc);

        return m_VelocityBgPipeline != nullptr &&
               m_VelVisCompositePipeline != nullptr &&
               GetOrCreateVelocityMeshPipeline(nri::Format::D32_SFLOAT, CullMode::None, false, false) != nullptr &&
               GetOrCreateVelocityMeshPipeline(nri::Format::D32_SFLOAT, CullMode::None, false, true) != nullptr &&
               GetOrCreateReactiveMeshPipeline(nri::Format::D32_SFLOAT, CullMode::None, false, false) != nullptr &&
               GetOrCreateReactiveMeshPipeline(nri::Format::D32_SFLOAT, CullMode::None, false, true) != nullptr;
    }

    nri::Pipeline* GeometrySurfacePass::GetOrCreateSurfaceNormalPipeline(nri::Format colorFormat, nri::Format depthFormat,
                                                                       bool preLighting, CullMode cull, bool reverseWinding,
                                                                       bool skinned) {
        const auto* vs = skinned ? m_ForwardSkinnedVertexShader : m_ForwardVertexShader;
        if (!m_ForwardPipelineLayout || !m_ForwardPipelineLayout->IsValid() ||
            !m_SurfaceNormalPixelShader.IsValid() || !vs || !vs->IsValid()) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = const_cast<RHIPipelineLayout*>(m_ForwardPipelineLayout);
        gfxDesc.Shaders = { *vs, m_SurfaceNormalPixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = cull == CullMode::Back ? nri::CullMode::BACK : (cull == CullMode::Front ? nri::CullMode::FRONT : nri::CullMode::NONE);
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = preLighting;
        gfxDesc.DepthStencil.DepthCompareOp = preLighting ? nri::CompareOp::LESS : nri::CompareOp::EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = skinned
            ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
            : VertexLayoutContract::GetCanonicalVertexInputDesc();
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* GeometrySurfacePass::GetOrCreateVelocityMeshPipeline(nri::Format depthFormat, CullMode cull, bool reverseWinding, bool skinned) {
        const auto& vs = skinned ? m_VelocityMeshSkinnedVertexShader : m_VelocityMeshVertexShader;
        if (!vs.IsValid() || !m_VelocityMeshPixelShader.IsValid()) return nullptr;
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_VelocityMeshPipelineLayout;
        gfxDesc.Shaders = { vs, m_VelocityMeshPixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = cull == CullMode::Back ? nri::CullMode::BACK : (cull == CullMode::Front ? nri::CullMode::FRONT : nri::CullMode::NONE);
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RG16_SFLOAT, nri::Format::R32_SFLOAT };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = skinned
            ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
            : VertexLayoutContract::GetCanonicalVertexInputDesc();
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* GeometrySurfacePass::GetOrCreateReactiveMeshPipeline(nri::Format depthFormat, CullMode cull, bool reverseWinding, bool skinned) {
        const auto& vs = skinned ? m_VelocityMeshSkinnedVertexShader : m_VelocityMeshVertexShader;
        if (!vs.IsValid() || !m_ReactiveMeshPixelShader.IsValid()) return nullptr;
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_VelocityMeshPipelineLayout;
        gfxDesc.Shaders = { vs, m_ReactiveMeshPixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = cull == CullMode::Back ? nri::CullMode::BACK : (cull == CullMode::Front ? nri::CullMode::FRONT : nri::CullMode::NONE);
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS_EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        RHIBlendAttachmentDesc maxBlend{};
        maxBlend.BlendEnabled = true;
        maxBlend.SrcColor = nri::BlendFactor::ONE;
        maxBlend.DstColor = nri::BlendFactor::ONE;
        maxBlend.ColorOp = nri::BlendOp::MAX;
        maxBlend.SrcAlpha = nri::BlendFactor::ONE;
        maxBlend.DstAlpha = nri::BlendFactor::ONE;
        maxBlend.AlphaOp = nri::BlendOp::MAX;
        gfxDesc.ColorAttachments = { maxBlend };
        gfxDesc.ColorAttachmentFormats = { nri::Format::R8_UNORM };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = skinned
            ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
            : VertexLayoutContract::GetCanonicalVertexInputDesc();
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    void GeometrySurfacePass::DeclareSurfaceNormal(RenderGraph& graph,
                                                   const char* passName,
                                                   RenderGraph::Resource depthRes,
                                                   RenderGraph::Resource normalRes,
                                                   bool clearDepth,
                                                   bool preserveNormal,
                                                   RenderGraph::Resource decalDBufferBaseColor,
                                                   RenderGraph::Resource decalDBufferNormal,
                                                   RenderGraph::Resource decalDBufferRoughMetal) {
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        std::vector<RenderGraph::Use> uses{
            { depthRes, Layout::DepthStencilWrite, Access::Write, clearDepth ? Load::Clear : Load::Load },
            { normalRes, Layout::ColorAttachment, Access::Write, preserveNormal ? Load::Load : Load::Clear }
        };
        if (decalDBufferBaseColor != UINT32_MAX) {
            uses.push_back({ decalDBufferBaseColor, Layout::ShaderResource });
        }
        if (decalDBufferNormal != UINT32_MAX) {
            uses.push_back({ decalDBufferNormal, Layout::ShaderResource });
        }
        if (decalDBufferRoughMetal != UINT32_MAX) {
            uses.push_back({ decalDBufferRoughMetal, Layout::ShaderResource });
        }
        graph.AddPass(passName, std::move(uses));
    }

    bool GeometrySurfacePass::PrepareSurfaceNormal(RenderGraph& graph,
                                                   const RHIDevice& device,
                                                   const char* passName,
                                                   const SceneDrawList& drawList,
                                                   const SceneDrawListBuilder& builder,
                                                   nri::DescriptorSet* defaultDescriptorSet,
                                                   nri::Descriptor* sceneConstantCBV,
                                                   nri::Descriptor* defaultInstanceCBV,
                                                   nri::DescriptorSet* skinningPaletteSet,
                                                   nri::Descriptor* skinDrawConstantsCBV,
                                                   bool skipVisibilityBufferItems,
                                                   nri::DescriptorSet* forwardOcclusionSet,
                                                   bool preLighting) const {
        if (!defaultDescriptorSet || !sceneConstantCBV ||
            !graph.DeclareRead(passName, defaultDescriptorSet) ||
            (forwardOcclusionSet && !graph.DeclareRead(passName, forwardOcclusionSet)) ||
            !graph.DeclareRead(passName, sceneConstantCBV) ||
            (defaultInstanceCBV && !graph.DeclareRead(passName, defaultInstanceCBV)) ||
            (skinningPaletteSet && !graph.DeclareRead(passName, skinningPaletteSet)) ||
            (skinDrawConstantsCBV && !graph.DeclareRead(passName, skinDrawConstantsCBV))) {
            return false;
        }
        for (const auto& item : drawList.OpaqueQueue) {
            if (skipVisibilityBufferItems && item.HandledByVisibilityBuffer) {
                continue;
            }
            if (item.IsSkinned) {
                if (!item.SkinnedMesh || !SceneDrawListBuilder::DeclareSkinnedMesh(graph, device, passName, *item.SkinnedMesh)) return false;
            } else {
                if (!item.Mesh || !SceneDrawListBuilder::DeclareMesh(graph, device, passName, *item.Mesh)) return false;
            }
            if (item.UseCustomShader && !item.UseBindlessMaterialGraph && item.CustomGeneration && item.CustomGeneration->HasNormalPass &&
                item.SurfaceType < SurfaceType::Transparent && item.DepthWrite) {
                const auto* customRes = builder.GetCustomDraw(item.DrawResourceIndex);
                if (!customRes) continue;
                const auto& layoutDesc = item.IsSkinned ? item.CustomGeneration->SkinnedLayoutDescription : item.CustomGeneration->LayoutDescription;
                const auto& customSets = (preLighting && customRes->Stage1Sets.size() == customRes->Sets.size())
                    ? customRes->Stage1Sets : customRes->Sets;
                for (const auto& buffer : customRes->ConstantBuffers) {
                    if (!graph.DeclareRead(passName, buffer.GetCBV())) return false;
                }
                for (size_t setIndex = 0; setIndex < customSets.size(); ++setIndex) {
                    if (setIndex < layoutDesc.DescriptorSets.size() &&
                        layoutDesc.DescriptorSets[setIndex].RegisterSpace != 3 &&
                        !graph.DeclareRead(passName, customSets[setIndex])) {
                        return false;
                    }
                }
            } else if (!item.UseCustomShader) {
                if (const auto* matRes = builder.GetMaterialDraw(item.DrawResourceIndex)) {
                    if (!graph.DeclareRead(passName, matRes->Constants.GetCBV()) ||
                        !graph.DeclareRead(passName, matRes->Set)) {
                        return false;
                    }
                }
            }
        }
        return SceneDrawListBuilder::DeclareOpaqueBatches(graph, passName, drawList);
    }

    bool GeometrySurfacePass::RecordSurfaceNormal(RHICommandBuffer& commands,
                                                  ViewContext& viewCtx,
                                                  const SurfaceNormalRecordInputs& i,
                                                  PassRecorder& recorder) {
        if (!i.DrawList || !i.Builder || !i.OpaqueSceneNormal || !i.OpaqueSceneNormal->IsValid() ||
            !i.SceneDepthDSV || !m_ForwardPipelineLayout) {
            return false;
        }
        if (!recorder.BeginPass(i.PassName)) return false;

        auto shouldDrawOpaqueItem = [&](const DrawItem& item) -> bool {
            if (!item.DepthWrite || (i.SkipVisibilityBufferItems && item.HandledByVisibilityBuffer)) {
                return false;
            }
            if (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                               : (!item.Mesh || !item.Mesh->IsValid())) {
                return false;
            }
            if (item.UseCustomShader && (item.UseBindlessMaterialGraph || !item.CustomGeneration || !item.CustomGeneration->HasNormalPass)) {
                return false;
            }
            return true;
        };

        bool hasNonVisNormalWork = i.RenderParticles && i.VFXPass && i.FrameState && i.VFXPass->HasOpaqueMeshDraws();
        if (!hasNonVisNormalWork && i.PreserveExistingNormal) {
            for (const auto& item : i.DrawList->OpaqueQueue) {
                if (shouldDrawOpaqueItem(item)) {
                    hasNonVisNormalWork = true;
                    break;
                }
                if (item.DepthWrite && (!i.SkipVisibilityBufferItems || !item.HandledByVisibilityBuffer) &&
                    item.UseCustomShader && (item.UseBindlessMaterialGraph || !item.CustomGeneration || !item.CustomGeneration->HasNormalPass)) {
                    viewCtx.Diagnostics().AddFallback("screen_normal_unavailable: custom shader has no companion normal pass; excluded from occlusion guides");
                }
            }
            if (!hasNonVisNormalWork) {
                return true;
            }
        }

        nri::Pipeline* normalPipeline = GetOrCreateSurfaceNormalPipeline(
            ToNRIFormat(i.OpaqueSceneNormal->GetFormat()), i.DepthFormat, i.UseGTAO, CullMode::None, i.ReverseWinding, false);
        if (!normalPipeline) return false;

        nri::AttachmentDesc normalAttachment{};
        normalAttachment.descriptor = i.OpaqueSceneNormal->GetRTV();
        normalAttachment.loadOp = i.PreserveExistingNormal ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
        normalAttachment.storeOp = nri::StoreOp::STORE;
        normalAttachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

        nri::AttachmentDesc normalDepthAttachment{};
        normalDepthAttachment.descriptor = (i.UseGTAO && i.OpaqueSceneDepth) ? i.OpaqueSceneDepth->GetDSV() : i.SceneDepthDSV;
        normalDepthAttachment.loadOp = i.UseGTAO ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
        normalDepthAttachment.storeOp = nri::StoreOp::STORE;
        normalDepthAttachment.clearValue.depthStencil.depth = 1.0f;
        normalDepthAttachment.clearValue.depthStencil.stencil = 0;

        nri::RenderingDesc normalRenderingDesc{};
        normalRenderingDesc.colors = &normalAttachment;
        normalRenderingDesc.colorNum = 1;
        normalRenderingDesc.depth = normalDepthAttachment;

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f };
        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) };

        recorder.BeginRendering(normalRenderingDesc);
        commands.SetViewport(vp);
        commands.SetScissor(scissor);
        commands.SetPipeline(normalPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *m_ForwardPipelineLayout);
        commands.SetRootDescriptor(0, i.SceneConstantCBV);
        if (i.DefaultInstanceCBV) {
            commands.SetRootDescriptor(8, i.DefaultInstanceCBV, 0);
        }
        if (i.ForwardDescriptorPool && i.ForwardDescriptorPool->IsValid()) {
            i.ForwardDescriptorPool->Bind(commands.GetNative());
        }
        if (i.ForwardOcclusionSet && !recorder.BindDescriptor(1, i.ForwardOcclusionSet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }

        const nri::Format normalFormat = ToNRIFormat(i.OpaqueSceneNormal->GetFormat());
        auto& mutableCustomPool = const_cast<SceneDrawListBuilder*>(i.Builder)->GetCustomDescriptorPool();
        nri::Pipeline* boundPipeline = normalPipeline;
        nri::Descriptor* boundMatCBV = nullptr;
        nri::DescriptorSet* boundMatSet = nullptr;
        nri::Descriptor* boundInstanceCBV = i.DefaultInstanceCBV;
        uint32_t boundInstanceCBOffset = 0;
        bool boundSkinningSet = false;
        const RHIMeshView* boundMesh = nullptr;
        const RHISkinnedMeshView* boundSkinnedMesh = nullptr;

        auto drawSingleItem = [&](const DrawItem& item) -> bool {
            if (!item.DepthWrite ||
                (i.SkipVisibilityBufferItems && item.HandledByVisibilityBuffer) ||
                (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                                : (!item.Mesh || !item.Mesh->IsValid()))) {
                return true;
            }
            if (item.UseCustomShader && (item.UseBindlessMaterialGraph || !item.CustomGeneration || !item.CustomGeneration->HasNormalPass)) {
                if (!i.PreserveExistingNormal) {
                    viewCtx.Diagnostics().AddFallback("screen_normal_unavailable: custom shader has no companion normal pass; excluded from occlusion guides");
                }
                return true;
            }
            if (item.UseCustomShader && !item.UseBindlessMaterialGraph && item.CustomGeneration && item.CustomGeneration->HasNormalPass &&
                item.SurfaceType < SurfaceType::Transparent && item.DepthWrite) {
                const auto* customRes = i.Builder->GetCustomDraw(item.DrawResourceIndex);
                if (!customRes) return true;
                const auto& customLayout = item.IsSkinned ? item.CustomGeneration->SkinnedPipelineLayout : item.CustomGeneration->PipelineLayout;
                const auto& customLayoutDesc = item.IsSkinned ? item.CustomGeneration->SkinnedLayoutDescription : item.CustomGeneration->LayoutDescription;
                const bool preLighting = i.FrameState && i.FrameState->ForwardPass &&
                    i.ForwardOcclusionSet == i.FrameState->ForwardPass->GetDDGICaptureOcclusionSet();
                const auto& customSets = (preLighting && customRes->Stage1Sets.size() == customRes->Sets.size())
                    ? customRes->Stage1Sets : customRes->Sets;
                auto* customNormalPipeline = CreateCustomMaterialPipeline(
                    *item.CustomGeneration, normalFormat,
                    i.DepthFormat, i.SampleCount, item.SurfaceType, item.CullMode,
                    i.UseGTAO && item.DepthWrite, true, false, i.ReverseWinding, false, item.IsSkinned);
                if (!customNormalPipeline || !customLayout || !customLayout->IsValid()) return false;
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                mutableCustomPool.Bind(commands.GetNative());
                for (size_t setIndex = 0; setIndex < customSets.size(); ++setIndex) {
                    if (setIndex < customLayoutDesc.DescriptorSets.size() &&
                        customLayoutDesc.DescriptorSets[setIndex].RegisterSpace != 3 &&
                        !recorder.BindDescriptor(static_cast<uint32_t>(setIndex), customSets[setIndex], nri::BindPoint::GRAPHICS)) {
                        return false;
                    }
                }
                commands.SetPipeline(customNormalPipeline);
                if (item.IsSkinned) {
                    item.SkinnedMesh->Bind(commands);
                    item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    i.DrawCallCount += 1u;
                } else {
                    item.Mesh->Bind(commands);
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    i.DrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }

                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *m_ForwardPipelineLayout);
                if (i.ForwardDescriptorPool && i.ForwardDescriptorPool->IsValid()) {
                    i.ForwardDescriptorPool->Bind(commands.GetNative());
                }
                if (i.ForwardOcclusionSet && !recorder.BindDescriptor(1, i.ForwardOcclusionSet, nri::BindPoint::GRAPHICS)) {
                    return false;
                }
                commands.SetRootDescriptor(0, i.SceneConstantCBV);
                if (i.DefaultInstanceCBV) {
                    commands.SetRootDescriptor(8, i.DefaultInstanceCBV, 0);
                }
                boundPipeline = nullptr;
                boundMatCBV = nullptr;
                boundMatSet = nullptr;
                boundInstanceCBV = i.DefaultInstanceCBV;
                boundInstanceCBOffset = 0;
                boundSkinningSet = false;
                boundMesh = nullptr;
                boundSkinnedMesh = nullptr;
                return true;
            }
            auto* itemNormalPipeline = GetOrCreateSurfaceNormalPipeline(
                normalFormat, i.DepthFormat, i.UseGTAO, item.CullMode, i.ReverseWinding, item.IsSkinned);
            if (!itemNormalPipeline) return false;
            if (boundPipeline != itemNormalPipeline) {
                commands.SetPipeline(itemNormalPipeline);
                boundPipeline = itemNormalPipeline;
            }
            if (!item.UseCustomShader) {
                if (const auto* matRes = i.Builder->GetMaterialDraw(item.DrawResourceIndex)) {
                    if (boundMatCBV != matRes->Constants.GetCBV()) {
                        commands.SetRootDescriptor(2, matRes->Constants.GetCBV());
                        boundMatCBV = matRes->Constants.GetCBV();
                    }
                    if (boundMatSet != matRes->Set) {
                        if (!recorder.BindDescriptor(0, matRes->Set, nri::BindPoint::GRAPHICS)) return false;
                        boundMatSet = matRes->Set;
                    }
                } else if (i.DefaultDescriptorSet && boundMatSet != i.DefaultDescriptorSet) {
                    if (!recorder.BindDescriptor(0, i.DefaultDescriptorSet, nri::BindPoint::GRAPHICS)) return false;
                    boundMatSet = i.DefaultDescriptorSet;
                }
            } else if (i.DefaultDescriptorSet && boundMatSet != i.DefaultDescriptorSet) {
                if (!recorder.BindDescriptor(0, i.DefaultDescriptorSet, nri::BindPoint::GRAPHICS)) return false;
                boundMatSet = i.DefaultDescriptorSet;
            }
            if (item.IsSkinned) {
                if (!i.SkinningPaletteSet || !i.SkinDrawConstantsCBV) return false;
                if (!boundSkinningSet) {
                    if (!recorder.BindDescriptor(3, i.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                    boundSkinningSet = true;
                }
                if (boundInstanceCBV != i.SkinDrawConstantsCBV || boundInstanceCBOffset != item.SkinDrawCBOffset) {
                    commands.SetRootDescriptor(8, i.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
                    boundInstanceCBV = i.SkinDrawConstantsCBV;
                    boundInstanceCBOffset = item.SkinDrawCBOffset;
                }
                commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
                if (boundSkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    boundSkinnedMesh = item.SkinnedMesh.get();
                    boundMesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                i.DrawCallCount += 1u;
            } else {
                if ((boundInstanceCBV != i.DefaultInstanceCBV || boundInstanceCBOffset != 0) && i.DefaultInstanceCBV) {
                    commands.SetRootDescriptor(8, i.DefaultInstanceCBV, 0);
                    boundInstanceCBV = i.DefaultInstanceCBV;
                    boundInstanceCBOffset = 0;
                }
                commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
                if (boundMesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    boundMesh = item.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                item.Mesh->DrawLOD(commands, item.LODIndex);
                i.DrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
            }
            return true;
        };

        if (!i.DrawList->OpaqueBatches.empty()) {
            for (const auto& batch : i.DrawList->OpaqueBatches) {
                if (batch.Count == 0) continue;
                uint32_t unhandledCount = 0u;
                for (uint32_t offset = 0u; offset < batch.Count; ++offset) {
                    const auto& item = i.DrawList->OpaqueQueue[batch.StartIndex + offset];
                    if (!i.SkipVisibilityBufferItems || !item.HandledByVisibilityBuffer) {
                        ++unhandledCount;
                    }
                }
                if (unhandledCount == 0u) continue;
                const auto& first = i.DrawList->OpaqueQueue[batch.StartIndex];
                if (batch.Count == 1 || first.IsSkinned || first.UseCustomShader || !batch.InstanceCB ||
                    unhandledCount != batch.Count) {
                    for (uint32_t offset = 0; offset < batch.Count; ++offset) {
                        if (!drawSingleItem(i.DrawList->OpaqueQueue[batch.StartIndex + offset])) {
                            recorder.EndRendering();
                            return false;
                        }
                    }
                    continue;
                }
                if (!first.DepthWrite || !first.Mesh || !first.Mesh->IsValid()) continue;
                auto* itemNormalPipeline = GetOrCreateSurfaceNormalPipeline(
                    normalFormat, i.DepthFormat, i.UseGTAO, first.CullMode, i.ReverseWinding, false);
                if (!itemNormalPipeline) {
                    recorder.EndRendering();
                    return false;
                }
                if (boundPipeline != itemNormalPipeline) {
                    commands.SetPipeline(itemNormalPipeline);
                    boundPipeline = itemNormalPipeline;
                }
                if (const auto* matRes = i.Builder->GetMaterialDraw(first.DrawResourceIndex)) {
                    if (boundMatCBV != matRes->Constants.GetCBV()) {
                        commands.SetRootDescriptor(2, matRes->Constants.GetCBV());
                        boundMatCBV = matRes->Constants.GetCBV();
                    }
                    if (boundMatSet != matRes->Set) {
                        if (!recorder.BindDescriptor(0, matRes->Set, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMatSet = matRes->Set;
                    }
                }
                nri::Descriptor* batchCBV = batch.InstanceCB->GetCBV();
                if (boundInstanceCBV != batchCBV || boundInstanceCBOffset != 0) {
                    commands.SetRootDescriptor(8, batchCBV, 0);
                    boundInstanceCBV = batchCBV;
                    boundInstanceCBOffset = 0;
                }
                commands.SetRootConstants(0, &first.PushConsts, sizeof(first.PushConsts));
                if (boundMesh != first.Mesh.get()) {
                    first.Mesh->Bind(commands);
                    boundMesh = first.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                first.Mesh->DrawLOD(commands, first.LODIndex, batch.Count);
                i.DrawCallCount += static_cast<uint32_t>(first.Mesh->GetSubmeshCount());
            }
        } else {
            for (const auto& item : i.DrawList->OpaqueQueue) {
                if (!drawSingleItem(item)) {
                    recorder.EndRendering();
                    return false;
                }
            }
        }
        if (i.RenderParticles && i.VFXPass && i.FrameState && i.VFXPass->HasOpaqueMeshDraws()) {
            if (!i.VFXPass->RecordOpaqueMeshNormalDraws(
                    commands, recorder, *i.FrameState,
                    normalFormat, i.DepthFormat, i.SampleCount,
                    i.UseGTAO, i.ReverseWinding, i.DrawCallCount)) {
                recorder.EndRendering();
                return false;
            }
        }
        recorder.EndRendering();
        return true;
    }

    void GeometrySurfacePass::DeclareMotionVectors(RenderGraph& graph,
                                                   RenderGraph::Resource sceneDepth,
                                                   RenderGraph::Resource velocityTarget,
                                                   RenderGraph::Resource motionPreviousDepth,
                                                   RenderGraph::Resource currDecalHash,
                                                   RenderGraph::Resource prevDecalHash) {
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        std::vector<RenderGraph::Use> uses = {
            { sceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load },
            { velocityTarget, Layout::ColorAttachment, Access::Write, Load::Clear },
            { motionPreviousDepth, Layout::ColorAttachment, Access::Write, Load::Clear }
        };
        if (currDecalHash != UINT32_MAX) {
            uses.push_back({ currDecalHash, Layout::ShaderResource, Access::Read, Load::None });
        }
        if (prevDecalHash != UINT32_MAX && prevDecalHash != currDecalHash) {
            uses.push_back({ prevDecalHash, Layout::ShaderResource, Access::Read, Load::None });
        }
        graph.AddPass("MotionVectors", std::move(uses));
    }

    bool GeometrySurfacePass::PrepareMotionVectors(RenderGraph& graph,
                                                   const RHIDevice& device,
                                                   ViewContext& viewCtx,
                                                   const SceneDrawList& drawList,
                                                   const SceneDrawListBuilder& builder,
                                                   nri::DescriptorSet* defaultDescriptorSet,
                                                   RHIBuffer*& outPassUniform,
                                                   nri::DescriptorSet* skinningPaletteSet,
                                                   nri::Descriptor* skinDrawConstantsCBV,
                                                   bool skipVisibilityBufferItems) const {
        outPassUniform = viewCtx.PreparePassUniform("MotionVectors", sizeof(RHIVelocitySceneConstants));
        if (!outPassUniform || !graph.DeclareRead("MotionVectors", outPassUniform->GetCBV())) return false;
        if (defaultDescriptorSet &&
            (!graph.DeclareRead("MotionVectors", defaultDescriptorSet) ||
             !graph.DeclareRead("MotionVectors", m_DefaultVelocityMaterialBuffer.GetCBV()))) {
            return false;
        }
        if ((skinningPaletteSet && !graph.DeclareRead("MotionVectors", skinningPaletteSet)) ||
            (skinDrawConstantsCBV && !graph.DeclareRead("MotionVectors", skinDrawConstantsCBV))) {
            return false;
        }
        for (const auto& item : drawList.OpaqueQueue) {
            if (!item.DepthWrite || (skipVisibilityBufferItems && item.HandledByVisibilityBuffer)) continue;
            if (item.IsSkinned) {
                if (!item.SkinnedMesh || !item.SkinnedMesh->IsValid()) continue;
                if (!SceneDrawListBuilder::DeclareSkinnedMesh(graph, device, "MotionVectors", *item.SkinnedMesh)) return false;
            } else {
                if (!item.Mesh || !item.Mesh->IsValid()) continue;
                if (!SceneDrawListBuilder::DeclareMesh(graph, device, "MotionVectors", *item.Mesh)) return false;
            }
            if (!item.UseCustomShader) {
                if (const auto* matRes = builder.GetMaterialDraw(item.DrawResourceIndex)) {
                    if (!graph.DeclareRead("MotionVectors", matRes->Constants.GetCBV()) ||
                        !graph.DeclareRead("MotionVectors", matRes->Set)) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    bool GeometrySurfacePass::RecordMotionVectors(RHICommandBuffer& commands,
                                                  const ViewContext& viewCtx,
                                                  const MotionVectorsRecordInputs& i,
                                                  PassRecorder& recorder) {
        if (!i.DrawList || !i.Builder || !i.VelocityTexture || !i.MotionPreviousDepth ||
            !i.SceneDepthDSV) {
            return false;
        }
        if (!recorder.BeginPass("MotionVectors")) return false;

        RHIVelocitySceneConstants velScene{};
        velScene.CurrJitteredVP = i.ViewProjectionZO;
        velScene.CurrUnjitteredVP = i.UnjitteredViewProjectionZO;
        velScene.PrevUnjitteredVP = i.TemporalSelection.HistoryValid
            ? viewCtx.Temporal().GetPreviousUnjitteredViewProjection()
            : i.UnjitteredViewProjectionZO;
        velScene.InvCurrUnjitteredVP = glm::inverse(i.UnjitteredViewProjectionZO);
        velScene.VelocityParams = glm::vec4(
            i.TemporalSelection.HistoryValid ? 1.0f : 0.0f,
            static_cast<float>(i.Width),
            static_cast<float>(i.Height),
            i.EnableDecalCorrespondenceCheck ? 1.0f : 0.0f);
        auto& ubo = recorder.Uniform();
        if (!ubo.UpdateData(&velScene, sizeof(velScene))) return false;

        nri::AttachmentDesc velBgColorAttachment{};
        velBgColorAttachment.descriptor = i.VelocityTexture->GetRTV();
        velBgColorAttachment.loadOp = nri::LoadOp::CLEAR;
        velBgColorAttachment.storeOp = nri::StoreOp::STORE;
        velBgColorAttachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

        nri::AttachmentDesc velBgAttachments[2]{ velBgColorAttachment, velBgColorAttachment };
        velBgAttachments[1].descriptor = i.MotionPreviousDepth->GetRTV();
        velBgAttachments[1].clearValue.color.f = { 1.0f, 0.0f, 0.0f, 0.0f };
        nri::RenderingDesc velBgRendering{};
        velBgRendering.colors = velBgAttachments;
        velBgRendering.colorNum = 2;

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f };
        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) };

        recorder.BeginRendering(velBgRendering);
        commands.SetViewport(vp);
        commands.SetScissor(scissor);
        commands.SetPipeline(m_VelocityBgPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityBgPipelineLayout);
        commands.SetRootDescriptor(0, ubo.GetCBV());
        commands.Draw(3, 1, 0, 0);
        ++i.DrawCallCount;
        recorder.EndRendering();

        const bool hasOpaqueVFXMeshes = i.RenderParticles && i.VFXPass && i.FrameState && i.VFXPass->HasOpaqueMeshDraws();
        const bool anyMesh = hasOpaqueVFXMeshes || std::any_of(i.DrawList->OpaqueQueue.begin(), i.DrawList->OpaqueQueue.end(),
            [&](const DrawItem& item) {
                return item.DepthWrite &&
                    (!i.SkipVisibilityBufferItems || !item.HandledByVisibilityBuffer) &&
                    (item.IsSkinned ? (item.SkinnedMesh && item.SkinnedMesh->IsValid())
                                    : (item.Mesh && item.Mesh->IsValid()));
            });
        if (anyMesh) {
            nri::AttachmentDesc velMeshAttachments[2]{ velBgAttachments[0], velBgAttachments[1] };
            for (auto& attachment : velMeshAttachments) attachment.loadOp = nri::LoadOp::LOAD;

            nri::AttachmentDesc velDepthAttachment{};
            velDepthAttachment.descriptor = i.SceneDepthDSV;
            velDepthAttachment.loadOp = nri::LoadOp::LOAD;
            velDepthAttachment.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc velMeshRendering{};
            velMeshRendering.colors = velMeshAttachments;
            velMeshRendering.colorNum = 2;
            velMeshRendering.depth = velDepthAttachment;

            recorder.BeginRendering(velMeshRendering);
            commands.SetViewport(vp);
            commands.SetScissor(scissor);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityMeshPipelineLayout);
            commands.SetRootDescriptor(0, ubo.GetCBV());
            if (i.ForwardDescriptorPool && i.ForwardDescriptorPool->IsValid()) {
                i.ForwardDescriptorPool->Bind(commands.GetNative());
                if (i.PreparedVelocitySpace2Set) {
                    if (!recorder.BindDescriptor(2, i.PreparedVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                        recorder.EndRendering();
                        return false;
                    }
                }
            } else if (m_FallbackVelocitySpace2Set) {
                m_FallbackVelocitySpace2Pool.Bind(commands.GetNative());
                if (!recorder.BindDescriptor(2, m_FallbackVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                    recorder.EndRendering();
                    return false;
                }
            }
            nri::Pipeline* boundPipeline = nullptr;
            nri::Descriptor* boundMatCBV = nullptr;
            nri::DescriptorSet* boundMatSet = nullptr;
            bool boundSkinningSet = false;
            nri::Descriptor* boundSkinCBV = nullptr;
            uint32_t boundSkinCBOffset = UINT32_MAX;
            const RHIMeshView* boundMesh = nullptr;
            const RHISkinnedMeshView* boundSkinnedMesh = nullptr;
            for (const auto& item : i.DrawList->OpaqueQueue) {
                if (!item.DepthWrite ||
                    (i.SkipVisibilityBufferItems && item.HandledByVisibilityBuffer) ||
                    (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                                    : (!item.Mesh || !item.Mesh->IsValid()))) {
                    continue;
                }
                auto* meshPipeline = GetOrCreateVelocityMeshPipeline(i.DepthFormat, item.CullMode, i.ReverseWinding, item.IsSkinned);
                if (!meshPipeline) {
                    recorder.EndRendering();
                    return false;
                }
                if (boundPipeline != meshPipeline) {
                    commands.SetPipeline(meshPipeline);
                    boundPipeline = meshPipeline;
                }
                const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : i.Builder->GetMaterialDraw(item.DrawResourceIndex);
                if (matRes) {
                    if (boundMatCBV != matRes->Constants.GetCBV()) {
                        commands.SetRootDescriptor(1, matRes->Constants.GetCBV());
                        boundMatCBV = matRes->Constants.GetCBV();
                    }
                    if (boundMatSet != matRes->Set) {
                        if (!recorder.BindDescriptor(0, matRes->Set, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMatSet = matRes->Set;
                    }
                } else {
                    if (boundMatCBV != m_DefaultVelocityMaterialBuffer.GetCBV()) {
                        commands.SetRootDescriptor(1, m_DefaultVelocityMaterialBuffer.GetCBV());
                        boundMatCBV = m_DefaultVelocityMaterialBuffer.GetCBV();
                    }
                    if (i.DefaultDescriptorSet && boundMatSet != i.DefaultDescriptorSet) {
                        if (!recorder.BindDescriptor(0, i.DefaultDescriptorSet, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMatSet = i.DefaultDescriptorSet;
                    }
                }
                RHIVelocityObjectConstants objConsts{};
                objConsts.CurrModel = item.PushConsts.Model;
                if (i.TemporalSelection.HistoryValid) {
                    if (item.IsSkinned) {
                        objConsts.PrevModel = item.HasSkinMotionHistory ? item.PrevWorldTransform : glm::mat4(0.0f);
                    } else {
                        objConsts.PrevModel = viewCtx.FindPreviousObjectTransform(
                            static_cast<uint32_t>(item.DiagnosticEntity), item.StableUUID)
                            .value_or(glm::mat4(0.0f));
                    }
                } else {
                    objConsts.PrevModel = glm::mat4(0.0f);
                }
                commands.SetRootConstants(0, &objConsts, sizeof(objConsts));
                if (item.IsSkinned) {
                    if (!i.SkinningPaletteSet || !i.SkinDrawConstantsCBV) {
                        recorder.EndRendering();
                        return false;
                    }
                    if (!boundSkinningSet) {
                        if (!recorder.BindDescriptor(1, i.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundSkinningSet = true;
                    }
                    if (boundSkinCBV != i.SkinDrawConstantsCBV || boundSkinCBOffset != item.SkinDrawCBOffset) {
                        commands.SetRootDescriptor(2, i.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
                        boundSkinCBV = i.SkinDrawConstantsCBV;
                        boundSkinCBOffset = item.SkinDrawCBOffset;
                    }
                    if (boundSkinnedMesh != item.SkinnedMesh.get()) {
                        item.SkinnedMesh->Bind(commands);
                        boundSkinnedMesh = item.SkinnedMesh.get();
                        boundMesh = nullptr;
                    }
                    item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    i.DrawCallCount += 1u;
                } else {
                    if (boundMesh != item.Mesh.get()) {
                        item.Mesh->Bind(commands);
                        boundMesh = item.Mesh.get();
                        boundSkinnedMesh = nullptr;
                    }
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    i.DrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }
            if (hasOpaqueVFXMeshes) {
                if (!i.VFXPass->RecordOpaqueMeshVelocityDraws(
                        commands, recorder, *i.FrameState,
                        ubo.GetCBV(), i.DepthFormat, i.ReverseWinding, i.DrawCallCount)) {
                    recorder.EndRendering();
                    return false;
                }
            }
            recorder.EndRendering();
        }
        return true;
    }

    void GeometrySurfacePass::DeclareReactiveMask(RenderGraph& graph,
                                                  RenderGraph::Resource sceneDepth,
                                                  RenderGraph::Resource reactiveTarget) {
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        graph.AddPass("ReactiveMask", {
            { sceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load },
            { reactiveTarget, Layout::ColorAttachment, Access::Write, Load::Clear } });
    }

    bool GeometrySurfacePass::PrepareReactiveMask(RenderGraph& graph,
                                                  const RHIDevice& device,
                                                  ViewContext& viewCtx,
                                                  const SceneDrawList& drawList,
                                                  const SceneDrawListBuilder& builder,
                                                  nri::DescriptorSet* defaultDescriptorSet,
                                                  RHIBuffer*& outPassUniform,
                                                  nri::DescriptorSet* skinningPaletteSet,
                                                  nri::Descriptor* skinDrawConstantsCBV) const {
        outPassUniform = viewCtx.PreparePassUniform("ReactiveMask", sizeof(RHIVelocitySceneConstants));
        if (!outPassUniform || !graph.DeclareRead("ReactiveMask", outPassUniform->GetCBV())) return false;
        if ((skinningPaletteSet && !graph.DeclareRead("ReactiveMask", skinningPaletteSet)) ||
            (skinDrawConstantsCBV && !graph.DeclareRead("ReactiveMask", skinDrawConstantsCBV))) {
            return false;
        }
        auto declareReactiveQueue = [&](const std::vector<DrawItem>& queue, bool onlyReactiveFlagged) {
            for (const auto& item : queue) {
                if (item.IsSkinned) {
                    if (!item.SkinnedMesh || !item.SkinnedMesh->IsValid()) continue;
                } else if (!item.Mesh || !item.Mesh->IsValid()) {
                    continue;
                }
                const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : builder.GetMaterialDraw(item.DrawResourceIndex);
                if (matRes) {
                    if (onlyReactiveFlagged && !matRes->IsReactive) continue;
                    if (!graph.DeclareRead("ReactiveMask", matRes->Constants.GetCBV()) ||
                        !graph.DeclareRead("ReactiveMask", matRes->Set)) {
                        return false;
                    }
                } else if (!onlyReactiveFlagged) {
                    if (!graph.DeclareRead("ReactiveMask", m_DefaultReactiveMaterialBuffer.GetCBV()) ||
                        (defaultDescriptorSet && !graph.DeclareRead("ReactiveMask", defaultDescriptorSet))) {
                        return false;
                    }
                }
                if (item.IsSkinned) {
                    if (!SceneDrawListBuilder::DeclareSkinnedMesh(graph, device, "ReactiveMask", *item.SkinnedMesh)) return false;
                } else {
                    if (!SceneDrawListBuilder::DeclareMesh(graph, device, "ReactiveMask", *item.Mesh)) return false;
                }
            }
            return true;
        };
        return declareReactiveQueue(drawList.OpaqueQueue, true) &&
               declareReactiveQueue(drawList.TransparentQueue, false);
    }

    bool GeometrySurfacePass::RecordReactiveMask(RHICommandBuffer& commands,
                                                 const ReactiveMaskRecordInputs& i,
                                                 PassRecorder& recorder) {
        if (!i.DrawList || !i.Builder || !i.ReactiveTexture || !i.SceneDepthDSV) {
            return false;
        }
        if (!recorder.BeginPass("ReactiveMask")) return false;

        RHIVelocitySceneConstants velScene{};
        velScene.CurrJitteredVP = i.ViewProjectionZO;
        velScene.CurrUnjitteredVP = i.UnjitteredViewProjectionZO;
        velScene.PrevUnjitteredVP = i.UnjitteredViewProjectionZO;
        velScene.InvCurrUnjitteredVP = glm::inverse(i.UnjitteredViewProjectionZO);
        velScene.VelocityParams = glm::vec4(1.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f);
        auto& ubo = recorder.Uniform();
        if (!ubo.UpdateData(&velScene, sizeof(velScene))) return false;

        nri::AttachmentDesc reactColorAttachment{};
        reactColorAttachment.descriptor = i.ReactiveTexture->GetRTV();
        reactColorAttachment.loadOp = nri::LoadOp::CLEAR;
        reactColorAttachment.storeOp = nri::StoreOp::STORE;
        reactColorAttachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

        nri::AttachmentDesc reactDepthAttachment{};
        reactDepthAttachment.descriptor = i.SceneDepthDSV;
        reactDepthAttachment.loadOp = nri::LoadOp::LOAD;
        reactDepthAttachment.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc reactRendering{};
        reactRendering.colors = &reactColorAttachment;
        reactRendering.colorNum = 1;
        reactRendering.depth = reactDepthAttachment;

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f };
        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) };

        recorder.BeginRendering(reactRendering);
        commands.SetViewport(vp);
        commands.SetScissor(scissor);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityMeshPipelineLayout);
        commands.SetRootDescriptor(0, ubo.GetCBV());
        if (i.ForwardDescriptorPool && i.ForwardDescriptorPool->IsValid()) {
            i.ForwardDescriptorPool->Bind(commands.GetNative());
            if (i.PreparedVelocitySpace2Set &&
                !recorder.BindDescriptor(2, i.PreparedVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }
        } else if (m_FallbackVelocitySpace2Set) {
            m_FallbackVelocitySpace2Pool.Bind(commands.GetNative());
            if (!recorder.BindDescriptor(2, m_FallbackVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }
        }

        nri::Pipeline* boundPipeline = nullptr;
        nri::Descriptor* boundMatCBV = nullptr;
        nri::DescriptorSet* boundMatSet = nullptr;
        bool boundSkinningSet = false;
        nri::Descriptor* boundSkinCBV = nullptr;
        uint32_t boundSkinCBOffset = UINT32_MAX;
        const RHIMeshView* boundMesh = nullptr;
        const RHISkinnedMeshView* boundSkinnedMesh = nullptr;
        auto drawReactiveItem = [&](const DrawItem& item, bool defaultToTransparent) -> bool {
            if (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                               : (!item.Mesh || !item.Mesh->IsValid())) {
                return true;
            }
            auto* meshPipeline = GetOrCreateReactiveMeshPipeline(i.DepthFormat, item.CullMode, i.ReverseWinding, item.IsSkinned);
            if (!meshPipeline) return false;
            if (boundPipeline != meshPipeline) {
                commands.SetPipeline(meshPipeline);
                boundPipeline = meshPipeline;
            }
            const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : i.Builder->GetMaterialDraw(item.DrawResourceIndex);
            if (matRes) {
                if (boundMatCBV != matRes->Constants.GetCBV()) {
                    commands.SetRootDescriptor(1, matRes->Constants.GetCBV());
                    boundMatCBV = matRes->Constants.GetCBV();
                }
                if (boundMatSet != matRes->Set) {
                    if (!recorder.BindDescriptor(0, matRes->Set, nri::BindPoint::GRAPHICS)) return false;
                    boundMatSet = matRes->Set;
                }
            } else {
                nri::Descriptor* fallbackCBV = defaultToTransparent ? m_DefaultReactiveMaterialBuffer.GetCBV() : m_DefaultVelocityMaterialBuffer.GetCBV();
                if (boundMatCBV != fallbackCBV) {
                    commands.SetRootDescriptor(1, fallbackCBV);
                    boundMatCBV = fallbackCBV;
                }
                if (i.DefaultDescriptorSet && boundMatSet != i.DefaultDescriptorSet) {
                    if (!recorder.BindDescriptor(0, i.DefaultDescriptorSet, nri::BindPoint::GRAPHICS)) return false;
                    boundMatSet = i.DefaultDescriptorSet;
                }
            }
            RHIVelocityObjectConstants objConsts{};
            objConsts.CurrModel = item.PushConsts.Model;
            objConsts.PrevModel = item.PushConsts.Model;
            commands.SetRootConstants(0, &objConsts, sizeof(objConsts));
            if (item.IsSkinned) {
                if (!i.SkinningPaletteSet || !i.SkinDrawConstantsCBV) return false;
                if (!boundSkinningSet) {
                    if (!recorder.BindDescriptor(1, i.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                    boundSkinningSet = true;
                }
                if (boundSkinCBV != i.SkinDrawConstantsCBV || boundSkinCBOffset != item.SkinDrawCBOffset) {
                    commands.SetRootDescriptor(2, i.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
                    boundSkinCBV = i.SkinDrawConstantsCBV;
                    boundSkinCBOffset = item.SkinDrawCBOffset;
                }
                if (boundSkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    boundSkinnedMesh = item.SkinnedMesh.get();
                    boundMesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                i.DrawCallCount += 1u;
            } else {
                if (boundMesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    boundMesh = item.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                item.Mesh->DrawLOD(commands, item.LODIndex);
                i.DrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
            }
            return true;
        };

        for (const auto& item : i.DrawList->OpaqueQueue) {
            const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : i.Builder->GetMaterialDraw(item.DrawResourceIndex);
            if (matRes && matRes->IsReactive) {
                if (!drawReactiveItem(item, false)) {
                    recorder.EndRendering();
                    return false;
                }
            }
        }
        for (const auto& item : i.DrawList->TransparentQueue) {
            if (!drawReactiveItem(item, true)) {
                recorder.EndRendering();
                return false;
            }
        }
        if (i.RenderParticles && i.VFXPass && i.FrameState) {
            if (!i.VFXPass->RecordReactiveDraws(commands, recorder, *i.FrameState, i.DepthFormat, i.SampleCount, i.DrawCallCount)) {
                recorder.EndRendering();
                return false;
            }
        }
        recorder.EndRendering();
        return true;
    }

    RenderPassResult GeometrySurfacePass::ConfigureBinding(const RenderPassContext& context,
                                                           const std::optional<GeometrySurfaceFrameBinding>& binding) const {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("GeometrySurfacePass: GPU resources not initialized");
        }
        if (!binding.has_value() || !binding->Enabled) {
            return { RenderPassStatus::Disabled, "GeometrySurfacePass: disabled" };
        }
        if (binding->Mode == GeometrySurfaceMode::MotionVectorsVisComposite &&
            (!m_VelVisCompositePipeline || !m_VelVisCompositeLayout.IsValid() ||
             !binding->VisReceiverMotionValidityTex || !binding->VisReceiverMotionValidityTex->IsValid() ||
             binding->VisReceiverMotionValidity == UINT32_MAX ||
             !binding->VelocityTexture || !binding->MotionPreviousDepthTexture)) {
            return { RenderPassStatus::Disabled, "MotionVectorsVisComposite: missing VisReceiverMotionValidity or outputs" };
        }
        if (!context.Graph || !context.Commands || !context.Commands->IsRecording() || !context.View) {
            return RenderPassResult::Failed("GeometrySurfacePass: incomplete active frame context");
        }
        return {};
    }

    void GeometrySurfacePass::DeclareBinding(RenderGraph& graph,
                                             const std::optional<GeometrySurfaceFrameBinding>& binding) const {
        if (!binding.has_value() || !binding->Enabled) return;
        const auto& f = *binding;
        switch (f.Mode) {
            case GeometrySurfaceMode::SurfaceNormals: {
                if (f.CopyReceiverNormal && f.VisReceiverNormal != UINT32_MAX) {
                    graph.AddPass("SurfaceNormalVisCopy", {
                        { f.VisReceiverNormal, RHIResourceLayout::CopySource, RenderGraph::Access::Read, RenderGraph::Load::None },
                        { f.SurfaceNormal, RHIResourceLayout::CopyDest, RenderGraph::Access::Write, RenderGraph::Load::None }
                    });
                }
                const bool sampleDecals = !f.ClearDepth && f.FrameState && f.FrameState->UseDecals;
                DeclareSurfaceNormal(graph, f.SurfaceNormalPassName,
                                     f.ClearDepth ? f.TargetDepth : f.SceneDepth,
                                     f.SurfaceNormal, f.ClearDepth,
                                     f.PreserveExistingNormal || f.CopyReceiverNormal,
                                     sampleDecals ? f.FrameState->DecalDBufferBaseColorRes : UINT32_MAX,
                                     sampleDecals ? f.FrameState->DecalDBufferNormalRes : UINT32_MAX,
                                     sampleDecals ? f.FrameState->DecalDBufferRoughMetalRes : UINT32_MAX);
                break;
            }
            case GeometrySurfaceMode::MotionVectors:
                DeclareMotionVectors(graph, f.SceneDepth, f.Velocity, f.MotionPreviousDepth,
                                     f.CurrDecalHashRes, f.PrevDecalHashRes);
                break;
            case GeometrySurfaceMode::MotionVectorsVisComposite:
                if (f.VisReceiverMotionValidity != UINT32_MAX) {
                    graph.AddPass("MotionVectorsVisComposite", {
                        { f.VisReceiverMotionValidity, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
                        { f.Velocity, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load },
                        { f.MotionPreviousDepth, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
                    });
                }
                break;
            case GeometrySurfaceMode::ReactiveMask:
                DeclareReactiveMask(graph, f.SceneDepth, f.Reactive);
                break;
        }
    }

    RenderPassResult GeometrySurfacePass::PrepareBinding(const RenderPassContext& context,
                                                         std::optional<GeometrySurfaceFrameBinding>& binding,
                                                         PassRecorder& recorder) const {
        if (!binding.has_value() || !binding->Enabled) {
            return RenderPassResult::Failed("GeometrySurfacePass: missing frame inputs");
        }
        auto& f = *binding;
        if (f.FrameState && f.FrameState->ForwardPass) {
            f.ForwardDescriptorPool = &f.FrameState->ForwardPass->GetDescriptorPool();
            f.DefaultDescriptorSet = f.FrameState->ForwardPass->GetDefaultDescriptorSet();
            f.ForwardOcclusionSet = f.ClearDepth
                ? f.FrameState->ForwardPass->GetDDGICaptureOcclusionSet()
                : f.FrameState->ForwardPass->GetForwardOcclusionDescriptorSet();
            if (f.Mode == GeometrySurfaceMode::SurfaceNormals) {
                f.SceneConstantCBV = f.FrameState->ForwardPass->GetSceneConstantBuffer().GetCBV();
            }
            f.SkinningPaletteSet = f.FrameState->Skinning.ForwardSkinningSet;
            f.SkinDrawConstantsCBV = f.FrameState->Skinning.DrawConstantsCBV;
        }
        if (f.FrameState && !f.FrameState->PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(f.FrameState->QueuesPrepareError.empty()
                ? "GeometrySurfacePass: scene queue preparation failed"
                : f.FrameState->QueuesPrepareError);
        }
        if (f.Mode == GeometrySurfaceMode::ReactiveMask && f.RenderParticles && f.VFXPass && f.FrameState) {
            if (!f.VFXPass->DeclareReactiveReads(*context.Graph, "ReactiveMask", *f.FrameState)) {
                return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask VFX read declaration failed");
            }
        }
        if (!f.DrawList || !f.Builder || !context.Graph || !context.View) {
            return RenderPassResult::Failed("GeometrySurfacePass: missing frame inputs");
        }
        const auto& device = RHIDevice::Get();
        recorder.Reset(&context);
        switch (f.Mode) {
            case GeometrySurfaceMode::SurfaceNormals:
                if (f.RenderParticles && f.VFXPass && f.FrameState &&
                    context.World && context.World->VFX.HasOpaqueMeshes()) {
                    std::string vfxErr;
                    if (!f.VFXPass->PrepareSharedGeometryAndDraws(
                            *f.FrameState, false, false, nullptr, f.Width, f.Height, *context.View, vfxErr) ||
                        !f.VFXPass->DeclareOpaqueMeshReads(*context.Graph, f.SurfaceNormalPassName, *f.FrameState, true, false)) {
                        return RenderPassResult::Failed(vfxErr.empty()
                            ? "GeometrySurfacePass: SurfaceNormal VFX prepare failed"
                            : vfxErr);
                    }
                }
                return PrepareSurfaceNormal(*context.Graph, device, f.SurfaceNormalPassName,
                                            *f.DrawList, *f.Builder, f.DefaultDescriptorSet,
                                            f.SceneConstantCBV, f.DefaultInstanceCBV,
                                            f.SkinningPaletteSet, f.SkinDrawConstantsCBV,
                                            f.SkipVisibilityBufferItems,
                                            f.ForwardOcclusionSet, f.ClearDepth)
                    ? RenderPassResult{}
                    : RenderPassResult::Failed("GeometrySurfacePass: SurfaceNormal prepare failed");
            case GeometrySurfaceMode::MotionVectors: {
                auto& passGraph = *context.Graph;
                nri::Descriptor* currSRV = (f.CurrDecalCorrespondenceHash && f.CurrDecalCorrespondenceHash->IsValid())
                    ? f.CurrDecalCorrespondenceHash->GetSRV() : m_FallbackDecalHashTexture.GetSRV();
                nri::Descriptor* prevSRV = (f.PrevDecalCorrespondenceHash && f.PrevDecalCorrespondenceHash->IsValid())
                    ? f.PrevDecalCorrespondenceHash->GetSRV() : m_FallbackDecalHashTexture.GetSRV();
                if (f.ForwardDescriptorPool && f.ForwardDescriptorPool->IsValid()) {
                    f.PreparedVelocitySpace2Set = f.ForwardDescriptorPool->AllocateDescriptorSet(m_VelocityMeshPipelineLayout, 2u);
                    if (!f.PreparedVelocitySpace2Set ||
                        !f.ForwardDescriptorPool->UpdateTextureRange(f.PreparedVelocitySpace2Set, 0u, 0u, { currSRV, prevSRV }) ||
                        !passGraph.DeclareRead("MotionVectors", f.PreparedVelocitySpace2Set) ||
                        !passGraph.DeclareRead("MotionVectors", currSRV) ||
                        !passGraph.DeclareRead("MotionVectors", prevSRV)) {
                        return RenderPassResult::Failed("GeometrySurfacePass: MotionVectors space2 decal hash prepare failed");
                    }
                } else {
                    f.PreparedVelocitySpace2Set = m_FallbackVelocitySpace2Set;
                    if ((m_FallbackVelocitySpace2Set && !passGraph.DeclareRead("MotionVectors", m_FallbackVelocitySpace2Set)) ||
                        (m_FallbackDecalHashTexture.IsValid() && !passGraph.DeclareRead("MotionVectors", m_FallbackDecalHashTexture.GetSRV()))) {
                        return RenderPassResult::Failed("GeometrySurfacePass: MotionVectors fallback space2 prepare failed");
                    }
                }
                RHIBuffer* passUniform = nullptr;
                if (!PrepareMotionVectors(*context.Graph, device, *context.View, *f.DrawList, *f.Builder,
                                          f.DefaultDescriptorSet, passUniform,
                                          f.SkinningPaletteSet, f.SkinDrawConstantsCBV,
                                          f.SkipVisibilityBufferItems) ||
                    !passUniform) {
                    return RenderPassResult::Failed("GeometrySurfacePass: MotionVectors prepare failed");
                }
                if (f.RenderParticles && f.VFXPass && f.FrameState &&
                    context.World && context.World->VFX.HasOpaqueMeshes()) {
                    std::string vfxErr;
                    if (!f.VFXPass->PrepareSharedGeometryAndDraws(
                            *f.FrameState, false, false, nullptr, f.Width, f.Height, *context.View, vfxErr) ||
                        !f.VFXPass->DeclareOpaqueMeshReads(*context.Graph, "MotionVectors", *f.FrameState, false, true)) {
                        return RenderPassResult::Failed(vfxErr.empty()
                            ? "GeometrySurfacePass: MotionVectors VFX prepare failed"
                            : vfxErr);
                    }
                }
                return recorder.RegisterUniform("MotionVectors", passUniform)
                    ? RenderPassResult{}
                    : RenderPassResult::Failed("GeometrySurfacePass: MotionVectors register uniform failed");
            }
            case GeometrySurfaceMode::MotionVectorsVisComposite: {
                if (!f.ForwardDescriptorPool || !f.ForwardDescriptorPool->IsValid() ||
                    !f.VisReceiverMotionValidityTex || !f.VisReceiverMotionValidityTex->IsValid()) {
                    return RenderPassResult::Failed("GeometrySurfacePass: MotionVectorsVisComposite missing pool or ReceiverMotionValidity");
                }
                f.PreparedVisMotionCompositeSet = f.ForwardDescriptorPool->AllocateDescriptorSet(m_VelVisCompositeLayout, 0u);
                if (!f.PreparedVisMotionCompositeSet ||
                    !f.ForwardDescriptorPool->UpdateTextureRange(f.PreparedVisMotionCompositeSet, 0u, 0u,
                        { f.VisReceiverMotionValidityTex->GetSRV() }) ||
                    !context.Graph->DeclareRead("MotionVectorsVisComposite", f.PreparedVisMotionCompositeSet) ||
                    !context.Graph->DeclareRead("MotionVectorsVisComposite", f.VisReceiverMotionValidityTex->GetSRV())) {
                    return RenderPassResult::Failed("GeometrySurfacePass: MotionVectorsVisComposite prepare failed");
                }
                return {};
            }
            case GeometrySurfaceMode::ReactiveMask: {
                auto& passGraph = *context.Graph;
                nri::Descriptor* currSRV = m_FallbackDecalHashTexture.GetSRV();
                nri::Descriptor* prevSRV = m_FallbackDecalHashTexture.GetSRV();
                if (f.ForwardDescriptorPool && f.ForwardDescriptorPool->IsValid()) {
                    f.PreparedVelocitySpace2Set = f.ForwardDescriptorPool->AllocateDescriptorSet(m_VelocityMeshPipelineLayout, 2u);
                    if (!f.PreparedVelocitySpace2Set ||
                        !f.ForwardDescriptorPool->UpdateTextureRange(f.PreparedVelocitySpace2Set, 0u, 0u, { currSRV, prevSRV }) ||
                        !passGraph.DeclareRead("ReactiveMask", f.PreparedVelocitySpace2Set) ||
                        !passGraph.DeclareRead("ReactiveMask", currSRV)) {
                        return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask space2 decal hash prepare failed");
                    }
                } else {
                    f.PreparedVelocitySpace2Set = m_FallbackVelocitySpace2Set;
                    if ((m_FallbackVelocitySpace2Set && !passGraph.DeclareRead("ReactiveMask", m_FallbackVelocitySpace2Set)) ||
                        (m_FallbackDecalHashTexture.IsValid() && !passGraph.DeclareRead("ReactiveMask", m_FallbackDecalHashTexture.GetSRV()))) {
                        return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask fallback space2 prepare failed");
                    }
                }
                RHIBuffer* passUniform = nullptr;
                if (!PrepareReactiveMask(*context.Graph, device, *context.View, *f.DrawList, *f.Builder,
                                         f.DefaultDescriptorSet, passUniform,
                                         f.SkinningPaletteSet, f.SkinDrawConstantsCBV) ||
                    !passUniform) {
                    return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask prepare failed");
                }
                return recorder.RegisterUniform("ReactiveMask", passUniform)
                    ? RenderPassResult{}
                    : RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask register uniform failed");
            }
        }
        return RenderPassResult::Failed("GeometrySurfacePass: unknown mode");
    }

    RenderPassResult GeometrySurfacePass::RecordBinding(const RenderPassContext& context,
                                                        const std::optional<GeometrySurfaceFrameBinding>& binding,
                                                        PassRecorder& recorder) {
        if (!context.Commands || !context.View || !binding.has_value() || !binding->DrawList || !binding->Builder) {
            return RenderPassResult::Failed("GeometrySurfacePass: missing record inputs");
        }
        recorder.SetContext(&context);
        const auto& f = *binding;
        uint32_t localDraws = 0;
        uint32_t& drawRef = f.DrawCallCount ? *f.DrawCallCount : localDraws;
        bool ok = false;
        switch (f.Mode) {
            case GeometrySurfaceMode::SurfaceNormals:
                if (f.CopyReceiverNormal && f.VisReceiverNormal != UINT32_MAX) {
                    if (!f.VisReceiverNormalTex || !f.VisReceiverNormalTex->IsValid() ||
                        !f.OpaqueSceneNormal || !f.OpaqueSceneNormal->IsValid() ||
                        f.VisReceiverNormalTex->GetWidth() != f.OpaqueSceneNormal->GetWidth() ||
                        f.VisReceiverNormalTex->GetHeight() != f.OpaqueSceneNormal->GetHeight() ||
                        !recorder.BeginPass("SurfaceNormalVisCopy")) {
                        return RenderPassResult::Failed("SurfaceNormalVisCopy: invalid normal copy state");
                    }
                    context.Commands->CopyTexture(*f.OpaqueSceneNormal->GetNative(), nullptr,
                                                  *f.VisReceiverNormalTex->GetNative(), nullptr);
                }
                ok = RecordSurfaceNormal(*context.Commands, *context.View,
                    { f.DrawList, f.Builder, f.OpaqueSceneNormal, f.OpaqueSceneDepth,
                      f.SceneDepthDSV, f.DepthFormat, f.SampleCount, f.Width, f.Height,
                      f.UseGTAO, f.ReverseWinding, f.SurfaceNormalPassName,
                      f.RenderParticles, f.VFXPass, f.FrameState,
                      f.ForwardDescriptorPool, f.DefaultDescriptorSet, f.SceneConstantCBV,
                      f.DefaultInstanceCBV, f.SkinningPaletteSet, f.SkinDrawConstantsCBV, drawRef,
                      f.SkipVisibilityBufferItems, f.PreserveExistingNormal, f.ForwardOcclusionSet },
                    recorder);
                break;
            case GeometrySurfaceMode::MotionVectors:
                ok = RecordMotionVectors(*context.Commands, *context.View,
                    { f.DrawList, f.Builder, f.VelocityTexture, f.MotionPreviousDepthTexture,
                      f.SceneDepthDSV, f.DepthFormat, f.Width, f.Height, f.ReverseWinding,
                      f.RenderParticles, f.VFXPass, f.FrameState,
                      f.ViewProjectionZO, f.UnjitteredViewProjectionZO, f.TemporalSelection,
                      f.ForwardDescriptorPool, f.DefaultDescriptorSet, f.SkinningPaletteSet, f.SkinDrawConstantsCBV,
                      drawRef, f.PreparedVelocitySpace2Set, f.EnableDecalCorrespondenceCheck,
                      f.SkipVisibilityBufferItems },
                    recorder);
                break;
            case GeometrySurfaceMode::MotionVectorsVisComposite: {
                if (!m_VelVisCompositePipeline || !f.VelocityTexture || !f.MotionPreviousDepthTexture ||
                    !f.ForwardDescriptorPool || !f.PreparedVisMotionCompositeSet ||
                    !recorder.BeginPass("MotionVectorsVisComposite")) {
                    ok = false;
                    break;
                }
                nri::AttachmentDesc compAttachments[2]{};
                compAttachments[0].descriptor = f.VelocityTexture->GetRTV();
                compAttachments[0].loadOp = nri::LoadOp::LOAD;
                compAttachments[0].storeOp = nri::StoreOp::STORE;
                compAttachments[1].descriptor = f.MotionPreviousDepthTexture->GetRTV();
                compAttachments[1].loadOp = nri::LoadOp::LOAD;
                compAttachments[1].storeOp = nri::StoreOp::STORE;

                nri::RenderingDesc compDesc{};
                compDesc.colors = compAttachments;
                compDesc.colorNum = 2;

                const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(f.Width), static_cast<float>(f.Height), 0.0f, 1.0f };
                const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(f.Width), static_cast<nri::Dim_t>(f.Height) };

                recorder.BeginRendering(compDesc);
                context.Commands->SetViewport(vp);
                context.Commands->SetScissor(scissor);
                context.Commands->SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelVisCompositeLayout);
                f.ForwardDescriptorPool->Bind(context.Commands->GetNative());
                ok = recorder.BindDescriptor(0, f.PreparedVisMotionCompositeSet, nri::BindPoint::GRAPHICS);
                if (ok) {
                    context.Commands->SetPipeline(m_VelVisCompositePipeline);
                    context.Commands->Draw(3, 1, 0, 0);
                    ++drawRef;
                }
                recorder.EndRendering();
                break;
            }
            case GeometrySurfaceMode::ReactiveMask:
                ok = RecordReactiveMask(*context.Commands,
                    { f.DrawList, f.Builder, f.ReactiveTexture, f.SceneDepthDSV, f.DepthFormat,
                      f.SampleCount, f.Width, f.Height, f.ReverseWinding, f.RenderParticles,
                      f.VFXPass, f.FrameState, f.ViewProjectionZO,
                      f.UnjitteredViewProjectionZO, f.ForwardDescriptorPool, f.DefaultDescriptorSet,
                      f.SkinningPaletteSet, f.SkinDrawConstantsCBV, drawRef, f.PreparedVelocitySpace2Set },
                    recorder);
                break;
        }
        return ok ? RenderPassResult{} : RenderPassResult::Failed("GeometrySurfacePass: recording failed");
    }

    RenderPassResult GeometrySurfacePass::Configure(const RenderPassContext& context) {
        return ConfigureBinding(context, m_Frame);
    }

    void GeometrySurfacePass::Declare(RenderGraph& graph) {
        DeclareBinding(graph, m_Frame);
    }

    RenderPassResult GeometrySurfacePass::Prepare(const RenderPassContext& context) {
        return PrepareBinding(context, m_Frame, m_Recorder);
    }

    RenderPassResult GeometrySurfacePass::Record(const RenderPassContext& context) {
        return RecordBinding(context, m_Frame, m_Recorder);
    }

    void GeometrySurfacePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    RenderPassResult GeometrySurfacePass::StagePass::Configure(const RenderPassContext& context) {
        return m_Owner->ConfigureBinding(context, m_Binding);
    }

    void GeometrySurfacePass::StagePass::Declare(RenderGraph& graph) {
        m_Owner->DeclareBinding(graph, m_Binding);
    }

    RenderPassResult GeometrySurfacePass::StagePass::Prepare(const RenderPassContext& context) {
        return m_Owner->PrepareBinding(context, m_Binding, m_Recorder);
    }

    RenderPassResult GeometrySurfacePass::StagePass::Record(const RenderPassContext& context) {
        return m_Owner->RecordBinding(context, m_Binding, m_Recorder);
    }

    void GeometrySurfacePass::StagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }
}
