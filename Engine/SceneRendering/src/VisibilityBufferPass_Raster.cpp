#include "VisibilityBufferPassInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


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
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
                                                                       bool reverseWinding,
                                                                       const RHI::RHIShaderBytecode& cutoutPS) {
        const RHI::RHIShaderBytecode& vsShader = wpoVS.IsValid() ? wpoVS : m_CutoutRasterVSIndirect;
        const RHI::RHIShaderBytecode& psShader = cutoutPS.IsValid() ? cutoutPS : m_RasterPS;
        if (!IsValid() || !m_CutoutRasterLayout.IsValid() || !psShader.IsValid() || !vsShader.IsValid() || layoutHash32 == 0u) {
            return nullptr;
        }
        const uint64_t key =
            (static_cast<uint64_t>(layoutHash32) << 32u) |
            (static_cast<uint64_t>(depthFormat) & 0xFFFFu) |
            ((static_cast<uint64_t>(cullMode) & 0xFFu) << 16u) |
            (reverseWinding ? (1ull << 24u) : 0ull) |
            (wpoVS.IsValid() ? (1ull << 25u) : 0ull) |
            (cutoutPS.IsValid() ? (1ull << 26u) : 0ull);
        if (auto it = m_WPORasterPSOs.find(key); it != m_WPORasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CutoutRasterLayout;
        gfx.Shaders = { vsShader, psShader };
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
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
                                                                           bool reverseWinding,
                                                                           const RHI::RHIShaderBytecode& cutoutMeshPS) {
        const RHI::RHIShaderBytecode& tsShader = wpoMS.IsValid() ? m_MeshRasterTS : m_CutoutMeshRasterTS;
        const RHI::RHIShaderBytecode& msShader = wpoMS.IsValid() ? wpoMS : m_CutoutMeshRasterMS;
        const RHI::RHIShaderBytecode& psShader = cutoutMeshPS.IsValid() ? cutoutMeshPS : m_MeshRasterPS;
        if (!IsValid() || !m_MeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() ||
            !tsShader.IsValid() || !psShader.IsValid() || !msShader.IsValid() || layoutHash32 == 0u) {
            return nullptr;
        }
        const uint64_t key =
            (static_cast<uint64_t>(layoutHash32) << 32u) |
            (static_cast<uint64_t>(depthFormat) & 0xFFFFu) |
            ((static_cast<uint64_t>(cullMode) & 0xFFu) << 16u) |
            (reverseWinding ? (1ull << 24u) : 0ull) |
            (wpoMS.IsValid() ? (1ull << 25u) : 0ull) |
            (cutoutMeshPS.IsValid() ? (1ull << 26u) : 0ull);
        if (auto it = m_WPOMeshRasterPSOs.find(key); it != m_WPOMeshRasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CutoutMeshRasterLayout;
        gfx.Shaders = { tsShader, msShader, psShader };
        gfx.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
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
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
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
                                                        uint32_t drawCapOverride,
                                                        const RHI::RHIShaderBytecode& cutoutPS) {
        if (!IsValid() || !m_CutoutRasterLayout.IsValid() || (!wpoVS.IsValid() && !cutoutPS.IsValid()) ||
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
        nri::Pipeline* pso = GetOrCreateWPORasterPipeline(layoutHash32, wpoVS, depthFormat, cullMode, reverseWinding, cutoutPS);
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
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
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
                                                    const RHI::RHIBuffer* deformedArena,
                                                    const RHI::RHIBuffer* vgPagePool) {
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
        const RHI::RHIBuffer& vgBuf = (vgPagePool && vgPagePool->IsValid()) ? *vgPagePool : *geometryArena;
        const std::array<nri::Descriptor*, 7> space8SRVs = {
            instancesBuffer->GetSRV(),
            slot.MeshClustersBuffer.GetSRV(),
            geometryArena->GetSRV(),
            m_FallbackMeshArgBuf.GetSRV(),
            m_FallbackZeroUIntBuf.GetSRV(),
            deformBuf.GetSRV(),
            vgBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.MeshRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_MESH_PREPARE: failed updating MeshRasterSpace8Set.";
            return false;
        }
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshVGPagePoolLease = vgBuf.AcquireLease();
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
                                                            const RHI::RHIBuffer* deformedArena,
                                                            const RHI::RHIBuffer* vgPagePool) {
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
        const RHI::RHIBuffer& vgBuf = (vgPagePool && vgPagePool->IsValid()) ? *vgPagePool : *geometryArena;
        const std::array<nri::Descriptor*, 7> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            m_FallbackZeroUIntBuf.GetSRV(),
            deformBuf.GetSRV(),
            vgBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.MeshRasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_MESH_PREPARE_INDIRECT: failed updating MeshRasterSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshVGPagePoolLease = vgBuf.AcquireLease();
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
                                                       const RHI::RHIBuffer* deformedArena,
                                                       const RHI::RHIBuffer* vgPagePool) {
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
        const RHI::RHIBuffer& vgBuf = (vgPagePool && vgPagePool->IsValid()) ? *vgPagePool : *geometryArena;
        const std::array<nri::Descriptor*, 7> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            visibleClusterIndicesBuffer->GetSRV(),
            deformBuf.GetSRV(),
            vgBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(targetSet, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_MESH_PREPARE_SLOT: failed updating MeshRasterIndirectSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshVGPagePoolLease = vgBuf.AcquireLease();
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
                                                             const RHI::RHIBuffer* deformedArena,
                                                             const RHI::RHIBuffer* vgPagePool) {
        if (!m_CutoutMeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() || cutoutVariantSlot >= 12u) {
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
        const RHI::RHIBuffer& vgBuf = (vgPagePool && vgPagePool->IsValid()) ? *vgPagePool : *geometryArena;
        const std::array<nri::Descriptor*, 7> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            visibleClusterIndicesBuffer->GetSRV(),
            deformBuf.GetSRV(),
            vgBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(targetSet, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_CUTOUT_MESH_PREPARE_SLOT: failed updating CutoutMeshRasterIndirectSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshVGPagePoolLease = vgBuf.AcquireLease();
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
                                                          const RHI::RHIBuffer* deformedArena,
                                                          const RHI::RHIBuffer* vgPagePool) {
        if (!m_MeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() ||
            wpoVariantSlot >= kMaxActiveWPOPassSlots * 2u) {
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
        const RHI::RHIBuffer& vgBuf = (vgPagePool && vgPagePool->IsValid()) ? *vgPagePool : *geometryArena;
        const std::array<nri::Descriptor*, 7> space8SRVs = {
            instancesBuffer->GetSRV(),
            selectedClustersBuffer->GetSRV(),
            geometryArena->GetSRV(),
            meshTaskArgBuffer->GetSRV(),
            visibleClusterIndicesBuffer->GetSRV(),
            deformBuf.GetSRV(),
            vgBuf.GetSRV()
        };
        if (!pool->UpdateBufferRange(targetSet, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_WPO_MESH_PREPARE_SLOT: failed updating WPOMeshRasterIndirectSpace8Set.";
            return false;
        }
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveMeshArenaLease = geometryArena->AcquireLease();
        m_ActiveMeshDeformedArenaLease = deformBuf.AcquireLease();
        m_ActiveMeshVGPagePoolLease = vgBuf.AcquireLease();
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
                                                     const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                                     const RHI::RHIBuffer* deformedArena,
                                                     const RHI::RHIBuffer* vgPagePool) const {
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
                                      selectedClustersBuffer, meshTaskArgBuffer, visibleClusterIndicesBuffer,
                                      deformedArena, vgPagePool);
    }

    bool VisibilityBufferPass::DeclareMeshRasterReads(RenderGraph& graph,
                                                      std::string_view passName,
                                                      const RHI::RHIBuffer& geometryArena,
                                                      const RHI::RHIBuffer& instancesBuffer,
                                                      const RHI::RHIBuffer* selectedClustersBuffer,
                                                      const RHI::RHIBuffer* meshTaskArgBuffer,
                                                      const RHI::RHIBuffer* visibleClusterIndicesBuffer,
                                                      const RHI::RHIBuffer* deformedArena,
                                                      const RHI::RHIBuffer* vgPagePool) const {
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
        if (vgPagePool && vgPagePool->IsValid() && vgPagePool != &geometryArena) {
            ok = ok && graph.DeclareBuffer(passName, vgPagePool->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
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

} // namespace Kite
