#include "GeometrySurfacePassInternal.hpp"
#include <unordered_set>

namespace Kite::Passes {
    using namespace RHI;
    using namespace Kite::Passes::Detail;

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


    nri::DescriptorSet* GeometrySurfacePass::AcquireReusableDescriptorSet(
        std::vector<CachedDescriptorSet>& cache,
        RHI::RHIDescriptorPool& pool,
        const RHI::RHIPipelineLayout& layout,
        uint32_t setIndex) const {
        if (!pool.IsValid() || !layout.IsValid()) {
            return nullptr;
        }

        auto& resources = RHI::RHIDevice::Get().GetResources();
        const RHI::RHIResourceHandle poolHandle = pool.AcquireLease().GetHandle();
        if (!poolHandle) {
            return nullptr;
        }

        for (size_t i = 0; i < cache.size();) {
            const auto& entry = cache[i];
            if (!entry.Set || !entry.SetHandle || entry.PoolHandle.Epoch != poolHandle.Epoch) {
                cache[i] = cache.back();
                cache.pop_back();
                continue;
            }
            const RHI::RHIResourceLease setLease = resources.Acquire(entry.SetHandle);
            if (!setLease.IsLive()) {
                cache[i] = cache.back();
                cache.pop_back();
                continue;
            }
            if (entry.PoolHandle == poolHandle && !resources.IsInUse(setLease)) {
                return entry.Set;
            }
            ++i;
        }

        nri::DescriptorSet* allocated = pool.AllocateDescriptorSet(layout, setIndex);
        if (!allocated) {
            return nullptr;
        }

        const RHI::RHIResourceHandle setHandle = resources.AcquireNative(allocated).GetHandle();
        if (!setHandle) {
            return nullptr;
        }

        cache.push_back(CachedDescriptorSet{
            .PoolHandle = poolHandle,
            .SetHandle = setHandle,
            .Set = allocated,
        });
        return allocated;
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
        m_MotionVectorsSpace2Sets.clear();
        m_VisCompositeSets.clear();
        m_ReactiveMaskSpace2Sets.clear();
        m_LocalPipelineCache.clear();
        m_LocalPipelineCacheEpoch = 0;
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
        skinRange.descriptorNum = 3;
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
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_LocalPipelineCacheEpoch) {
            m_LocalPipelineCache.clear();
            m_LocalPipelineCacheEpoch = epoch;
        }
        const uint64_t cacheKey =
            (0ull) |
            ((static_cast<uint64_t>(colorFormat) & 0xFFFull) << 2u) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFFull) << 14u) |
            ((static_cast<uint64_t>(cull) & 0x7ull) << 35u) |
            (reverseWinding ? (1ull << 40u) : 0ull) |
            (skinned ? (1ull << 42u) : 0ull) |
            (preLighting ? (1ull << 45u) : 0ull);
        if (const auto it = m_LocalPipelineCache.find(cacheKey); it != m_LocalPipelineCache.end()) {
            if (auto* cached = it->second.Get()) {
                return cached;
            }
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = const_cast<RHIPipelineLayout*>(m_ForwardPipelineLayout);
        gfxDesc.Shaders = { *vs, m_SurfaceNormalPixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = cull == CullMode::Back ? nri::CullMode::BACK : (cull == CullMode::Front ? nri::CullMode::FRONT : nri::CullMode::NONE);
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = preLighting;
        gfxDesc.DepthStencil.DepthCompareOp = preLighting ? nri::CompareOp::GREATER : nri::CompareOp::EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = skinned
            ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
            : VertexLayoutContract::GetCanonicalVertexInputDesc();
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (created) {
            m_LocalPipelineCache[cacheKey] = created;
        }
        return created;
    }

    nri::Pipeline* GeometrySurfacePass::GetOrCreateVelocityMeshPipeline(nri::Format depthFormat, CullMode cull, bool reverseWinding, bool skinned) {
        const auto& vs = skinned ? m_VelocityMeshSkinnedVertexShader : m_VelocityMeshVertexShader;
        if (!vs.IsValid() || !m_VelocityMeshPixelShader.IsValid()) return nullptr;
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_LocalPipelineCacheEpoch) {
            m_LocalPipelineCache.clear();
            m_LocalPipelineCacheEpoch = epoch;
        }
        const uint64_t cacheKey =
            (1ull) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFFull) << 14u) |
            ((static_cast<uint64_t>(cull) & 0x7ull) << 35u) |
            (reverseWinding ? (1ull << 40u) : 0ull) |
            (skinned ? (1ull << 42u) : 0ull);
        if (const auto it = m_LocalPipelineCache.find(cacheKey); it != m_LocalPipelineCache.end()) {
            if (auto* cached = it->second.Get()) {
                return cached;
            }
        }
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
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (created) {
            m_LocalPipelineCache[cacheKey] = created;
        }
        return created;
    }

    nri::Pipeline* GeometrySurfacePass::GetOrCreateReactiveMeshPipeline(nri::Format depthFormat, CullMode cull, bool reverseWinding, bool skinned) {
        const auto& vs = skinned ? m_VelocityMeshSkinnedVertexShader : m_VelocityMeshVertexShader;
        if (!vs.IsValid() || !m_ReactiveMeshPixelShader.IsValid()) return nullptr;
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_LocalPipelineCacheEpoch) {
            m_LocalPipelineCache.clear();
            m_LocalPipelineCacheEpoch = epoch;
        }
        const uint64_t cacheKey =
            (2ull) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFFull) << 14u) |
            ((static_cast<uint64_t>(cull) & 0x7ull) << 35u) |
            (reverseWinding ? (1ull << 40u) : 0ull) |
            (skinned ? (1ull << 42u) : 0ull);
        if (const auto it = m_LocalPipelineCache.find(cacheKey); it != m_LocalPipelineCache.end()) {
            if (auto* cached = it->second.Get()) {
                return cached;
            }
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_VelocityMeshPipelineLayout;
        gfxDesc.Shaders = { vs, m_ReactiveMeshPixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = cull == CullMode::Back ? nri::CullMode::BACK : (cull == CullMode::Front ? nri::CullMode::FRONT : nri::CullMode::NONE);
        gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER_EQUAL;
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
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (created) {
            m_LocalPipelineCache[cacheKey] = created;
        }
        return created;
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
        std::unordered_set<const void*> declaredReadSets;
        for (const auto& item : drawList.OpaqueQueue) {
            if (skipVisibilityBufferItems && item.HandledByVisibilityBuffer) {
                continue;
            }
            if (item.IsSkinned) {
                if (!item.SkinnedMesh || !SceneDrawListBuilder::DeclareSkinnedMesh(graph, device, passName, *item.SkinnedMesh)) return false;
            } else {
                if (!item.Mesh || !SceneDrawListBuilder::DeclareMesh(graph, device, passName, *item.Mesh)) return false;
            }
            const bool customNormalCapable = item.UseCustomShader && item.CustomGeneration &&
                (item.UseBindlessMaterialGraph ? item.CustomGeneration->HasBindlessNormalPass : item.CustomGeneration->HasNormalPass);
            if (customNormalCapable && item.SurfaceType < SurfaceType::Transparent && item.DepthWrite) {
                const auto* customRes = builder.GetCustomDraw(item.DrawResourceIndex);
                if (!customRes) continue;
                const auto& layoutDesc = item.UseBindlessMaterialGraph
                    ? item.CustomGeneration->BindlessLayoutDescription
                    : (item.IsSkinned ? item.CustomGeneration->SkinnedLayoutDescription : item.CustomGeneration->LayoutDescription);
                const auto& customSets = (preLighting && customRes->Stage1Sets.size() == customRes->Sets.size())
                    ? customRes->Stage1Sets : customRes->Sets;
                for (const auto& buffer : customRes->ConstantBuffers) {
                    nri::Descriptor* cbv = buffer.GetCBV();
                    if (cbv && declaredReadSets.insert(cbv).second && !graph.DeclareRead(passName, cbv)) return false;
                }
                for (size_t setIndex = 0; setIndex < customSets.size(); ++setIndex) {
                    if (setIndex < layoutDesc.DescriptorSets.size() &&
                        layoutDesc.DescriptorSets[setIndex].RegisterSpace != 3 &&
                        declaredReadSets.insert(customSets[setIndex]).second &&
                        !graph.DeclareRead(passName, customSets[setIndex])) {
                        return false;
                    }
                }
            } else if (!item.UseCustomShader) {
                if (const auto* matRes = builder.GetMaterialDraw(item.DrawResourceIndex)) {
                    if (!graph.DeclareRead(passName, matRes->Constants.GetCBV()) ||
                        (declaredReadSets.insert(matRes->Set).second && !graph.DeclareRead(passName, matRes->Set))) {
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
            const bool hasCustomNormal = item.CustomGeneration &&
                (item.UseBindlessMaterialGraph ? item.CustomGeneration->HasBindlessNormalPass : item.CustomGeneration->HasNormalPass);
            if (item.UseCustomShader && !hasCustomNormal) {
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
                    item.UseCustomShader && (!item.CustomGeneration ||
                        !(item.UseBindlessMaterialGraph ? item.CustomGeneration->HasBindlessNormalPass : item.CustomGeneration->HasNormalPass))) {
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
        normalDepthAttachment.clearValue.depthStencil.depth = 0.0f;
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
        const RHIPipelineLayout* boundLayout = m_ForwardPipelineLayout;
        bool customPoolBound = false;
        std::array<nri::DescriptorSet*, 8> boundCustomSets{};
        uint32_t boundCustomSetCount = 0u;
        nri::Pipeline* boundPipeline = normalPipeline;
        nri::Descriptor* boundMatCBV = nullptr;
        nri::DescriptorSet* boundMatSet = nullptr;
        nri::Descriptor* boundInstanceCBV = i.DefaultInstanceCBV;
        uint32_t boundInstanceCBOffset = 0;
        bool boundSkinningSet = false;
        const RHIMeshView* boundMesh = nullptr;
        const RHISkinnedMeshView* boundSkinnedMesh = nullptr;

        auto ensureForwardLayoutAndGlobals = [&]() -> bool {
            if (boundLayout == m_ForwardPipelineLayout) return true;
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
            boundLayout = m_ForwardPipelineLayout;
            customPoolBound = false;
            boundCustomSets.fill(nullptr);
            boundCustomSetCount = 0u;
            boundPipeline = nullptr;
            boundMatCBV = nullptr;
            boundMatSet = nullptr;
            boundInstanceCBV = i.DefaultInstanceCBV;
            boundInstanceCBOffset = 0;
            boundSkinningSet = false;
            return true;
        };

        auto drawSingleItem = [&](const DrawItem& item) -> bool {
            if (!item.DepthWrite ||
                (i.SkipVisibilityBufferItems && item.HandledByVisibilityBuffer) ||
                (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                                : (!item.Mesh || !item.Mesh->IsValid()))) {
                return true;
            }
            const bool customNormalCapable = item.CustomGeneration &&
                (item.UseBindlessMaterialGraph ? item.CustomGeneration->HasBindlessNormalPass : item.CustomGeneration->HasNormalPass);
            if (item.UseCustomShader && !customNormalCapable) {
                if (!i.PreserveExistingNormal) {
                    viewCtx.Diagnostics().AddFallback("screen_normal_unavailable: custom shader has no companion normal pass; excluded from occlusion guides");
                }
                return true;
            }
            if (item.UseCustomShader && customNormalCapable &&
                item.SurfaceType < SurfaceType::Transparent && item.DepthWrite) {
                const auto* customRes = i.Builder->GetCustomDraw(item.DrawResourceIndex);
                if (!customRes) return true;
                const auto& customLayout = item.UseBindlessMaterialGraph
                    ? item.CustomGeneration->BindlessPipelineLayout
                    : (item.IsSkinned ? item.CustomGeneration->SkinnedPipelineLayout : item.CustomGeneration->PipelineLayout);
                const auto& customLayoutDesc = item.UseBindlessMaterialGraph
                    ? item.CustomGeneration->BindlessLayoutDescription
                    : (item.IsSkinned ? item.CustomGeneration->SkinnedLayoutDescription : item.CustomGeneration->LayoutDescription);
                const bool preLighting = i.FrameState && i.FrameState->ForwardPass &&
                    i.ForwardOcclusionSet == i.FrameState->ForwardPass->GetDDGICaptureOcclusionSet();
                const auto& customSets = (preLighting && customRes->Stage1Sets.size() == customRes->Sets.size())
                    ? customRes->Stage1Sets : customRes->Sets;
                auto* customNormalPipeline = CreateCustomMaterialPipeline(
                    *item.CustomGeneration, normalFormat,
                    i.DepthFormat, i.SampleCount, item.SurfaceType, item.CullMode,
                    i.UseGTAO && item.DepthWrite, true, false, i.ReverseWinding, false, item.IsSkinned,
                    item.UseBindlessMaterialGraph);
                if (!customNormalPipeline || !customLayout || !customLayout->IsValid()) return false;
                if (boundLayout != customLayout.get()) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                    boundLayout = customLayout.get();
                    boundCustomSets.fill(nullptr);
                    boundCustomSetCount = 0u;
                    boundPipeline = nullptr;
                    boundMatCBV = nullptr;
                    boundMatSet = nullptr;
                    boundInstanceCBV = nullptr;
                    boundInstanceCBOffset = 0;
                    boundSkinningSet = false;
                }
                if (!customPoolBound) {
                    mutableCustomPool.Bind(commands.GetNative());
                    customPoolBound = true;
                }
                const size_t setCount = customSets.size();
                for (size_t setIndex = 0; setIndex < setCount; ++setIndex) {
                    if (setIndex < customLayoutDesc.DescriptorSets.size() &&
                        customLayoutDesc.DescriptorSets[setIndex].RegisterSpace != 3) {
                        if (setIndex >= boundCustomSetCount || setIndex >= boundCustomSets.size() || boundCustomSets[setIndex] != customSets[setIndex]) {
                            if (!recorder.BindDescriptor(static_cast<uint32_t>(setIndex), customSets[setIndex], nri::BindPoint::GRAPHICS)) {
                                return false;
                            }
                            if (setIndex < boundCustomSets.size()) {
                                boundCustomSets[setIndex] = customSets[setIndex];
                            }
                        }
                    }
                }
                boundCustomSetCount = static_cast<uint32_t>(std::min(setCount, boundCustomSets.size()));
                if (boundPipeline != customNormalPipeline) {
                    commands.SetPipeline(customNormalPipeline);
                    boundPipeline = customNormalPipeline;
                }
                if (item.UseBindlessMaterialGraph) {
                    CustomDrawResources::BindlessGraphPushConstants pushData{};
                    pushData.DrawMeta = glm::uvec4(item.BindlessInstanceRecordByteOffset, 0u, 0u, 0u);
                    commands.SetRootConstants(0u, &pushData, sizeof(pushData));
                }
                if (item.IsSkinned) {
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
            }
            if (!ensureForwardLayoutAndGlobals()) return false;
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
                if (batch.BindlessMode != BindlessCustomBatchMode::None && batch.Count > 1u &&
                    unhandledCount == batch.Count && first.UseCustomShader &&
                    first.UseBindlessMaterialGraph && first.DepthWrite &&
                    first.SurfaceType < SurfaceType::Transparent && first.CustomGeneration &&
                    first.CustomGeneration->HasBindlessNormalPass) {
                    const auto* customRes = i.Builder->GetCustomDraw(first.DrawResourceIndex);
                    const auto& customLayout = first.CustomGeneration->BindlessPipelineLayout;
                    const auto& customLayoutDesc = first.CustomGeneration->BindlessLayoutDescription;
                    const bool preLighting = i.FrameState && i.FrameState->ForwardPass &&
                        i.ForwardOcclusionSet == i.FrameState->ForwardPass->GetDDGICaptureOcclusionSet();
                    const auto& customSets = (preLighting && customRes && customRes->Stage1Sets.size() == customRes->Sets.size())
                        ? customRes->Stage1Sets : (customRes ? customRes->Sets : std::vector<nri::DescriptorSet*>{});
                    const bool useIndirect = (batch.BindlessMode == BindlessCustomBatchMode::IndirectArena);
                    auto* customNormalPipeline = (!useIndirect || (batch.GeometryArena && batch.IndirectArgBuffer && batch.InstanceSlotBuffer))
                        ? CreateCustomMaterialPipeline(
                              *first.CustomGeneration, normalFormat, i.DepthFormat, i.SampleCount,
                              first.SurfaceType, first.CullMode, i.UseGTAO && first.DepthWrite,
                              true, false, i.ReverseWinding, false, false, true, false, useIndirect)
                        : nullptr;
                    if (customRes && customLayout && customLayout->IsValid() && customNormalPipeline) {
                        if (boundLayout != customLayout.get()) {
                            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                            boundLayout = customLayout.get();
                            boundCustomSets.fill(nullptr);
                            boundCustomSetCount = 0u;
                            boundPipeline = nullptr;
                            boundMatCBV = nullptr;
                            boundMatSet = nullptr;
                            boundInstanceCBV = nullptr;
                            boundInstanceCBOffset = 0;
                            boundSkinningSet = false;
                        }
                        if (!customPoolBound) {
                            mutableCustomPool.Bind(commands.GetNative());
                            customPoolBound = true;
                        }
                        const size_t setCount = customSets.size();
                        for (size_t setIndex = 0; setIndex < setCount; ++setIndex) {
                            if (setIndex < customLayoutDesc.DescriptorSets.size() &&
                                customLayoutDesc.DescriptorSets[setIndex].RegisterSpace != 3) {
                                if (setIndex >= boundCustomSetCount || setIndex >= boundCustomSets.size() || boundCustomSets[setIndex] != customSets[setIndex]) {
                                    if (!recorder.BindDescriptor(static_cast<uint32_t>(setIndex), customSets[setIndex], nri::BindPoint::GRAPHICS)) {
                                        recorder.EndRendering();
                                        return false;
                                    }
                                    if (setIndex < boundCustomSets.size()) {
                                        boundCustomSets[setIndex] = customSets[setIndex];
                                    }
                                }
                            }
                        }
                        boundCustomSetCount = static_cast<uint32_t>(std::min(setCount, boundCustomSets.size()));
                        if (boundPipeline != customNormalPipeline) {
                            commands.SetPipeline(customNormalPipeline);
                            boundPipeline = customNormalPipeline;
                        }
                        CustomDrawResources::BindlessGraphPushConstants pushData{};
                        pushData.DrawMeta = glm::uvec4(batch.BindlessInstanceTableByteOffset, 0u, 0u, 0u);
                        commands.SetRootConstants(0u, &pushData, sizeof(pushData));
                        if (!useIndirect) {
                            if (boundMesh != first.Mesh.get()) {
                                first.Mesh->Bind(commands);
                                boundMesh = first.Mesh.get();
                                boundSkinnedMesh = nullptr;
                            }
                            if (!first.Mesh->GetSubmeshes().empty() && first.SubmeshIndex < first.Mesh->GetSubmeshes().size() &&
                                (first.SubmeshIndex > 0u || first.Mesh->GetSubmeshCount() > 1u)) {
                                first.Mesh->DrawSubmesh(commands, first.SubmeshIndex, batch.Count);
                                i.DrawCallCount += 1u;
                            } else {
                                first.Mesh->DrawLOD(commands, first.LODIndex, batch.Count);
                                i.DrawCallCount += static_cast<uint32_t>(first.Mesh->GetSubmeshCount());
                            }
                        } else {
                            if (!batch.GeometryArena->BindVertexAndIndexBuffers(commands)) {
                                recorder.EndRendering();
                                return false;
                            }
                            commands.SetVertexBuffer(1u, batch.InstanceSlotBuffer->GetNative(), 0ull, sizeof(uint32_t));
                            if (!commands.KeepAlive(batch.InstanceSlotBuffer->AcquireLease()) ||
                                !commands.KeepAlive(batch.IndirectArgBuffer->AcquireLease()) ||
                                !commands.RecordDrawIndexedIndirect(*batch.IndirectArgBuffer, 0ull, batch.Count)) {
                                recorder.EndRendering();
                                return false;
                            }
                            boundMesh = nullptr;
                            boundSkinnedMesh = nullptr;
                            i.DrawCallCount += 1u;
                        }
                        continue;
                    }
                }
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
                if (!ensureForwardLayoutAndGlobals()) {
                    recorder.EndRendering();
                    return false;
                }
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
            if (!ensureForwardLayoutAndGlobals()) {
                recorder.EndRendering();
                return false;
            }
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

} // namespace Kite::Passes
