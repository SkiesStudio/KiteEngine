#include <Kite/RHIShadowDepthAtlas.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace Kite {
using namespace RHI;
    bool RHIShadowDepthAtlas::Init() {
        auto& device=RHIDevice::Get();
        const auto support=device.GetTextureFormatSupport(nri::Format::D32_SFLOAT);
        const auto required=nri::FormatSupportBits::TEXTURE|nri::FormatSupportBits::DEPTH_STENCIL_ATTACHMENT;
        m_Supported=(static_cast<uint32_t>(support)&static_cast<uint32_t>(required))==static_cast<uint32_t>(required);
        if (!m_Supported) return true;
        auto atlas=std::make_unique<RHITexture>();
        if (!atlas->Init(RHITextureDesc::DepthStencil2D(2,2,RHITextureFormat::D32_FLOAT,"CascadeAtlasDisabled"))) return false;
        // Initialize a tiny defined fallback once. Disabled views never clear
        // a retained full-resolution atlas, including after an Ultra view.
        RHICommandBuffer initialize;
        if (!initialize.Init() || !initialize.Begin()) return false;
        nri::RenderingDesc clear{};clear.depth.descriptor=atlas->GetDSV();
        clear.depth.loadOp=nri::LoadOp::CLEAR;clear.depth.storeOp=nri::StoreOp::STORE;
        clear.depth.clearValue.depthStencil.depth=1;
        initialize.BeginRendering(clear);initialize.EndRendering();
        initialize.TransitionTexture(atlas->GetNative(),RHIResourceLayout::Undefined,RHIResourceLayout::ShaderResource);
        if (!initialize.End() || !initialize.Submit() || !device.WaitIdle()) return false;
        m_DisabledAtlas=std::move(atlas);
        LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHIShaderLibrary::Get().LoadShader("CascadedShadowDepth.hlsl", loaded, &loadErr)) {
            KITE_CORE_ERROR("Cascade depth shader load failed: {0}", loadErr);
            return false;
        }
        auto& compiler=RHIShaderCompiler::Get();
        RHIShaderCompileDesc desc;
        desc.Source=std::move(loaded.Source);
        desc.SourcePath=std::move(loaded.VirtualPath);
        desc.IncludeDirs=std::move(loaded.IncludeDirs);
        desc.Format=device.GetBackend()==RHIType::Vulkan?RHIShaderFormat::SPIRV:RHIShaderFormat::DXIL;
        desc.EntryPoint="VSMain"; desc.Stage=RHIShaderStage::Vertex;
        const auto vs=compiler.Compile(desc);
        desc.EntryPoint="VSMainSkinned"; desc.Stage=RHIShaderStage::Vertex;
        desc.Macros={{"KITE_SKINNED_VERTEX","1"}};
        const auto vsSkinned=compiler.Compile(desc);
        desc.EntryPoint="VSMainParticleMesh"; desc.Stage=RHIShaderStage::Vertex;
        desc.Macros={{"KITE_PARTICLE_MESH_VERTEX","1"}};
        const auto vsParticleMesh=compiler.Compile(desc);
        desc.Macros.clear();
        desc.EntryPoint="PSMain"; desc.Stage=RHIShaderStage::Fragment;
        const auto ps=compiler.Compile(desc);
        desc.EntryPoint="VSMainIndirectArena"; desc.Stage=RHIShaderStage::Vertex;
        desc.Macros={{"KITE_INDIRECT_ARENA_SHADOW","1"}};
        const auto vsIndirect=compiler.Compile(desc);
        desc.EntryPoint="PSMainIndirectArena"; desc.Stage=RHIShaderStage::Fragment;
        const auto psIndirect=compiler.Compile(desc);
        if (!vs.Success || !vsSkinned.Success || !vsParticleMesh.Success || !ps.Success || !vsIndirect.Success || !psIndirect.Success) {
            KITE_CORE_ERROR("Cascade depth shader: {0} {1} {2} {3} {4} {5}",
                            vs.ErrorMessage,vsSkinned.ErrorMessage,vsParticleMesh.ErrorMessage,ps.ErrorMessage,
                            vsIndirect.ErrorMessage,psIndirect.ErrorMessage);
            return false;
        }
        nri::RootConstantDesc object{}; object.registerIndex=0; object.size=sizeof(RHIObjectPushConstants); object.shaderStages=nri::StageBits::ALL;
        nri::RootDescriptorDesc roots[4]{};
        roots[0].registerIndex=1; roots[0].descriptorType=nri::DescriptorType::CONSTANT_BUFFER; roots[0].shaderStages=nri::StageBits::ALL;
        roots[1].registerIndex=3; roots[1].descriptorType=nri::DescriptorType::CONSTANT_BUFFER; roots[1].shaderStages=nri::StageBits::ALL;
        roots[2].registerIndex=2; roots[2].descriptorType=nri::DescriptorType::CONSTANT_BUFFER; roots[2].shaderStages=nri::StageBits::VERTEX_SHADER;
        roots[3].registerIndex=11; roots[3].descriptorType=nri::DescriptorType::CONSTANT_BUFFER; roots[3].shaderStages=nri::StageBits::VERTEX_SHADER;
        nri::DescriptorRangeDesc range{};range.baseRegisterIndex=0;range.descriptorNum=1;
        range.descriptorType=nri::DescriptorType::TEXTURE;range.shaderStages=nri::StageBits::FRAGMENT_SHADER;
        nri::DescriptorRangeDesc skinRange{};skinRange.baseRegisterIndex=0;skinRange.descriptorNum=3;
        skinRange.descriptorType=nri::DescriptorType::STRUCTURED_BUFFER;skinRange.shaderStages=nri::StageBits::VERTEX_SHADER;
        nri::DescriptorRangeDesc vfxRange{};vfxRange.baseRegisterIndex=0;vfxRange.descriptorNum=5;
        vfxRange.descriptorType=nri::DescriptorType::STRUCTURED_BUFFER;vfxRange.shaderStages=nri::StageBits::VERTEX_SHADER;
        nri::DescriptorSetDesc sets[3]{};
        sets[0].registerSpace=1;sets[0].ranges=&range;sets[0].rangeNum=1;
        sets[1].registerSpace=6;sets[1].ranges=&skinRange;sets[1].rangeNum=1;
        sets[2].registerSpace=7;sets[2].ranges=&vfxRange;sets[2].rangeNum=1;
        nri::RootSamplerDesc sampler{};sampler.registerIndex=0;sampler.shaderStages=nri::StageBits::FRAGMENT_SHADER;
        sampler.desc=RHISamplerDesc::Anisotropic16x().ToNRIDesc();
        nri::PipelineLayoutDesc layout{};layout.rootRegisterSpace=0;layout.rootConstants=&object;layout.rootConstantNum=1;
        layout.rootDescriptors=roots;layout.rootDescriptorNum=4;layout.descriptorSets=sets;layout.descriptorSetNum=3;
        layout.rootSamplers=&sampler;layout.rootSamplerNum=1;layout.shaderStages=nri::StageBits::VERTEX_SHADER|nri::StageBits::FRAGMENT_SHADER;
        if (!m_Layout.Init(layout)) return false;

        {
            nri::RootDescriptorDesc indRoot{};
            indRoot.registerIndex = 1u;
            indRoot.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            indRoot.shaderStages = nri::StageBits::VERTEX_SHADER;

            nri::DescriptorRangeDesc space8Range{};
            space8Range.baseRegisterIndex = 0u;
            space8Range.descriptorNum = 1u;
            space8Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
            space8Range.shaderStages = nri::StageBits::VERTEX_SHADER;

            nri::DescriptorSetDesc indSet{};
            indSet.registerSpace = 8u;
            indSet.ranges = &space8Range;
            indSet.rangeNum = 1u;

            nri::PipelineLayoutDesc indLayout{};
            indLayout.rootRegisterSpace = 0u;
            indLayout.rootDescriptors = &indRoot;
            indLayout.rootDescriptorNum = 1u;
            indLayout.descriptorSets = &indSet;
            indLayout.descriptorSetNum = 1u;
            indLayout.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (!m_IndirectLayout.Init(indLayout)) return false;
        }

        GPUIndirectCullerDesc cullerDesc{};
        cullerDesc.MaxDrawCount = 16384u;
        cullerDesc.MaxViews = 48u;
        cullerDesc.MaxCandidatesPerView = 8192u;
        cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        cullerDesc.FrameSlotCount = 3u;
        cullerDesc.DebugName = "ShadowAtlasGPUCuller";
        if (!m_IndirectCuller.Init(cullerDesc)) return false;
        const VFXRibbonNode dummyRibbon{};
        const glm::vec4 dummyCustom{0.0f};
        if (!m_VFXDummyRibbonBuffer.Init(RHIBufferDesc::Structured(1u,sizeof(VFXRibbonNode),false,RHIMemoryLocation::HostUpload,"ShadowVFXDummyRibbon"),&dummyRibbon) ||
            !m_VFXDummyCustomDataBuffer.Init(RHIBufferDesc::Structured(1u,sizeof(glm::vec4),false,RHIMemoryLocation::HostUpload,"ShadowVFXDummyCustom"),&dummyCustom)) {
            return false;
        }
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets=4096+32;
        ringDesc.PoolDesc.MaxTextures=4096;
        ringDesc.PoolDesc.MaxStructuredBuffers=64;
        ringDesc.PoolDesc.MaxSamplers=0;
        ringDesc.MinSlots=3;
        ringDesc.MaxSlots=8;
        ringDesc.DebugName="ShadowAtlasDescriptorRing";
        if (!m_PoolRing.Init(ringDesc)) return false;
        m_SlotSets.resize(m_PoolRing.GetSlotCount());
        for (auto& slot : m_SlotSets) {
            if (!EnsureSlotCameras(slot)) return false;
        }
        for (int c=0;c<3;++c) {
            RHIGraphicsPipelineDesc pipeline;pipeline.Layout=&m_Layout;pipeline.Shaders={vs.Bytecode,ps.Bytecode};
            pipeline.VertexInput=VertexLayoutContract::GetCanonicalVertexInputDesc();
            pipeline.Rasterizer.FrontCounterClockwise=true;
            pipeline.Rasterizer.CullMode=c==0?nri::CullMode::NONE:c==1?nri::CullMode::BACK:nri::CullMode::FRONT;
            pipeline.DepthStencil.DepthCompareOp=nri::CompareOp::LESS;
            pipeline.DepthStencil.DepthStencilFormat=nri::Format::D32_SFLOAT;
            m_Pipelines[c]=RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(pipeline);
            if (!m_Pipelines[c]) return false;

            pipeline.Shaders={vsSkinned.Bytecode,ps.Bytecode};
            pipeline.VertexInput=VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
            m_SkinnedPipelines[c]=RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(pipeline);
            if (!m_SkinnedPipelines[c]) return false;

            pipeline.Shaders={vsParticleMesh.Bytecode,ps.Bytecode};
            pipeline.VertexInput=VertexLayoutContract::GetCanonicalVertexInputDesc();
            m_ParticleMeshPipelines[c]=RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(pipeline);
            if (!m_ParticleMeshPipelines[c]) return false;

            RHIGraphicsPipelineDesc indPipe;
            indPipe.Layout=&m_IndirectLayout;
            indPipe.Shaders={vsIndirect.Bytecode,psIndirect.Bytecode};
            indPipe.VertexInput=VertexLayoutContract::GetCanonicalVertexInputDesc();
            indPipe.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
            indPipe.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
            indPipe.Rasterizer.FrontCounterClockwise=true;
            indPipe.Rasterizer.CullMode=c==0?nri::CullMode::NONE:c==1?nri::CullMode::BACK:nri::CullMode::FRONT;
            indPipe.DepthStencil.DepthCompareOp=nri::CompareOp::LESS;
            indPipe.DepthStencil.DepthStencilFormat=nri::Format::D32_SFLOAT;
            m_IndirectPipelines[c]=RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(indPipe);
            if (!m_IndirectPipelines[c]) return false;
        }
        return true;
    }
    bool RHIShadowDepthAtlas::EnsureSlotCameras(PoolSlotData& slot) {
        if (slot.CamerasInitialized) return true;
        for (auto& camera : slot.Cameras) {
            if (!camera.Init(RHIBufferDesc::Constant(256, RHIMemoryLocation::HostUpload, "CascadeCamera"))) {
                return false;
            }
        }
        slot.CamerasInitialized = true;
        return true;
    }
    bool RHIShadowDepthAtlas::EnsureSlotVFXBuffers(PoolSlotData& slot, size_t slotIdx, uint32_t pCap, uint32_t iCap, uint32_t hCap, uint32_t dCap) {
        auto nextPow2 = [](uint32_t v, uint32_t minV) {
            uint32_t c = std::max(minV, 1u);
            while (c < v && c < (1u << 26)) c *= 2u;
            return std::max(c, v);
        };
        const std::string suffix = "Slot" + std::to_string(slotIdx);
        bool refreshed = false;
        if (pCap > slot.VFXParticleCapacity || !slot.VFXParticlesBuffer.IsValid()) {
            const uint32_t cap = nextPow2(pCap, 64u);
            RHIBuffer buf;
            if (!buf.Init(RHIBufferDesc::Structured(cap, sizeof(VFXRenderParticle), false, RHIMemoryLocation::HostUpload, "ShadowVFX_P_" + suffix))) return false;
            slot.VFXParticlesBuffer = std::move(buf);
            slot.VFXParticleCapacity = cap;
            refreshed = true;
        }
        if (iCap > slot.VFXIndexCapacity || !slot.VFXIndicesBuffer.IsValid()) {
            const uint32_t cap = nextPow2(iCap, 64u);
            RHIBuffer buf;
            if (!buf.Init(RHIBufferDesc::Structured(cap, sizeof(uint32_t), false, RHIMemoryLocation::HostUpload, "ShadowVFX_I_" + suffix))) return false;
            slot.VFXIndicesBuffer = std::move(buf);
            slot.VFXIndexCapacity = cap;
            refreshed = true;
        }
        if (hCap > slot.VFXHeaderCapacity || !slot.VFXHeadersBuffer.IsValid()) {
            const uint32_t cap = nextPow2(hCap, 16u);
            RHIBuffer buf;
            if (!buf.Init(RHIBufferDesc::Structured(cap, sizeof(VFXEmitterHeader), false, RHIMemoryLocation::HostUpload, "ShadowVFX_H_" + suffix))) return false;
            slot.VFXHeadersBuffer = std::move(buf);
            slot.VFXHeaderCapacity = cap;
            refreshed = true;
        }
        if (dCap > slot.VFXDrawSliceCapacity || !slot.VFXDrawCBVBuffer.IsValid()) {
            const uint32_t cap = nextPow2(dCap, 16u);
            RHIBuffer buf;
            if (!buf.Init(RHIBufferDesc::DynamicConstantPool(cap, sizeof(VFXDrawConstants), RHIMemoryLocation::HostUpload, "ShadowVFX_CB_" + suffix))) return false;
            slot.VFXDrawCBVBuffer = std::move(buf);
        }
        if (!slot.VFXSpace7Set) {
            auto* pool = m_PoolRing.GetActivePool();
            if (!pool) return false;
            slot.VFXSpace7Set = pool->AllocateDescriptorSet(m_Layout, 2);
            if (!slot.VFXSpace7Set) return false;
            refreshed = true;
        }
        if (refreshed) {
            auto* pool = m_PoolRing.GetActivePool();
            if (!pool || !pool->UpdateBufferRange(slot.VFXSpace7Set, 0, 0, {
                    slot.VFXParticlesBuffer.GetSRV(),
                    slot.VFXIndicesBuffer.GetSRV(),
                    m_VFXDummyRibbonBuffer.GetSRV(),
                    slot.VFXHeadersBuffer.GetSRV(),
                    m_VFXDummyCustomDataBuffer.GetSRV()})) {
                return false;
            }
        }
        return true;
    }
    void RHIShadowDepthAtlas::Shutdown() {
        m_IndirectCuller.Shutdown();
        m_Draws.clear();m_SlotSets.clear();m_Atlas.reset();m_DisabledAtlas.reset();m_PoolRing.Shutdown();m_Layout.Shutdown();m_IndirectLayout.Shutdown();
        m_VFXDummyRibbonBuffer.Shutdown();m_VFXDummyCustomDataBuffer.Shutdown();
        for (auto& pipeline:m_Pipelines) pipeline=nullptr;
        for (auto& pipeline:m_IndirectPipelines) pipeline=nullptr;
        for (auto& pipeline:m_SkinnedPipelines) pipeline=nullptr;
        for (auto& pipeline:m_ParticleMeshPipelines) pipeline=nullptr;
        m_Views.clear();m_LastKey.clear();m_PendingKey.clear();m_Supported=false;m_Diagnostic.clear();m_DrawCount=0;m_CasterCount=0;m_NeedsRender=false;
        m_IndirectBatchCount=0;m_IndirectStaticCasterCount=0;m_IndirectActiveCullMask=0;m_HasIndirectStaticCasters=false;m_GPUCullPreparedThisFrame=false;m_ActiveArena=nullptr;
        m_SkinDrawConstantsCBV=nullptr;m_HasSkinnedDraws=false;m_HasParticleMeshDraws=false;
    }
    nri::Descriptor* RHIShadowDepthAtlas::GetSRV() const {
        const auto* atlas=IsActive()?m_Atlas.get():m_DisabledAtlas.get();
        if (atlas) return atlas->GetSRV();
        const auto fallback=RHIMaterial::GetDefaultWhiteTexture();
        return fallback?fallback->GetSRV():nullptr;
    }
    void RHIShadowDepthAtlas::OnSubmitted(RHI::RHICompletionToken token) {
        if (m_NeedsRender) m_LastKey=m_PendingKey;
        if (m_GPUCullPreparedThisFrame) {
            m_IndirectCuller.StampCompletion(token);
            m_GPUCullPreparedThisFrame = false;
        }
        m_PoolRing.StampActiveCompletion(token);
    }
    bool RHIShadowDepthAtlas::ReleaseUnusedOwners() {
        auto* pool=m_PoolRing.GetActivePool();
        const size_t slot=m_PoolRing.GetActiveSlotIndex();
        const auto white=RHIMaterial::GetDefaultWhiteTexture();
        const auto whiteHandle=white?RHI::RHIDevice::Get().GetResources().AcquireNative(white->GetSRV()).GetHandle():RHI::RHIResourceHandle{};
        for (size_t i=m_CasterCount;i<m_Draws.size();++i) {
            auto& draw=m_Draws[i];draw.Mesh.reset();draw.SkinnedMesh.reset();draw.IsSkinned=false;draw.IsParticleMesh=false;draw.ParticleCount=1;
            if (draw.Albedo) {
                if (pool && slot<m_SlotSets.size() && i<m_SlotSets[slot].Draws.size() && m_SlotSets[slot].Draws[i].Set) {
                    if (!white || !white->GetSRV()) return false;
                    if (m_SlotSets[slot].Draws[i].BoundAlbedoSRV != whiteHandle) {
                        if (!pool->UpdateTexture(m_SlotSets[slot].Draws[i].Set,0,0,white->GetSRV())) return false;
                        m_SlotSets[slot].Draws[i].BoundAlbedoSRV=whiteHandle;
                    }
                }
                draw.Albedo.reset();
            }
        }
        return true;
    }
    bool RHIShadowDepthAtlas::Prepare(const RenderWorld& world,MaterialTextureCache& textures,
        const std::vector<ShadowDepthView>& views,uint32_t size,bool cullCasters,bool cache,const ShadowSkinningInputs* skinning,
        const ShadowLODSelectionPolicy& lodPolicy,const ShadowGPUIndirectInputs* gpuIndirect) {
        m_DrawCount=0;m_CasterCount=0;m_Diagnostic.clear();m_Views=views;m_NeedsRender=false;
        m_IndirectBatchCount=0u;m_IndirectStaticCasterCount=0u;m_IndirectActiveCullMask=0u;
        m_HasIndirectStaticCasters=false;m_GPUCullPreparedThisFrame=false;m_ActiveArena=nullptr;
        m_IndirectViewSlots.fill({ UINT32_MAX, UINT32_MAX, UINT32_MAX });
        m_HasSkinnedDraws=false;m_HasParticleMeshDraws=false;m_SkinDrawConstantsCBV=skinning?skinning->DrawConstantsCBV:nullptr;
        m_LastShadowLODStats={};
        for(auto& visible:m_Visible)visible.clear();
        if(!m_PoolRing.EnsureIdleSlot(false)){m_Diagnostic="SHADOW_DESCRIPTORS: failed to acquire idle descriptor slot";return false;}
        if(m_SlotSets.size()<m_PoolRing.GetSlotCount())m_SlotSets.resize(m_PoolRing.GetSlotCount());
        const size_t activePoolSlotPre = m_PoolRing.GetActiveSlotIndex();
        if (activePoolSlotPre >= m_SlotSets.size() || !EnsureSlotCameras(m_SlotSets[activePoolSlotPre])) {
            m_Diagnostic="SHADOW_DESCRIPTORS: failed to allocate slot camera buffers";return false;
        }
        auto& activeSlotData = m_SlotSets[activePoolSlotPre];
        if(views.size()>16||size>8192){m_Diagnostic="SHADOW_VIEWS: invalid atlas/view budget";return false;}
        if(!IsActive()||!m_Supported){m_Views.clear();return ReleaseUnusedOwners();}
        if(!m_Atlas||!m_Atlas->IsValid()||m_Atlas->GetWidth()!=size) {
            auto candidate=std::make_unique<RHITexture>();
            if(!candidate->Init(RHITextureDesc::DepthStencil2D(size,size,RHITextureFormat::D32_FLOAT,"ShadowDepthAtlas"))){m_Diagnostic="SHADOW_ALLOCATION: atlas replacement failed; old generation retained";return false;}
            m_Atlas=std::move(candidate);m_LastKey.clear();
        }
        m_PendingKey.clear();bool cacheable=cache;
        auto append=[&](const auto& value){m_PendingKey.append(reinterpret_cast<const char*>(&value),sizeof(value));};
        append(size);append(views.size());
        append(lodPolicy.Enabled);append(lodPolicy.MaxTexelError);append(lodPolicy.CutoutErrorScale);
        append(lodPolicy.CutoutCoverageBoost);append(lodPolicy.CutoutMaxLOD);append(lodPolicy.FarCascadeCoverageScale);
        append(lodPolicy.TexelDiameterThresholds);
        for(size_t v=0;v<views.size();++v) {
            const auto& view=views[v];
            if(!view.Size||uint64_t(view.X)+view.Size>size||uint64_t(view.Y)+view.Size>size)return false;
            append(view.Matrix);append(view.X);append(view.Y);append(view.Size);
            if(!activeSlotData.Cameras[v].UpdateData(&view.Matrix,sizeof(glm::mat4)))return false;
        }

        auto enqueueDraw = [&](const RenderMaterialData& materialData,
                               const glm::mat4& worldTransform,
                               const std::array<bool,16>& visible,
                               const std::shared_ptr<const RHIMeshView>& mesh,
                               const std::shared_ptr<const RHISkinnedMeshView>& skinnedMesh,
                               uint32_t submeshIndex,
                               uint32_t skinDrawCBOffset,
                               bool isSkinned,
                               std::span<const RenderSkinLODEntry> skinLODs = {},
                               bool lockSkinLOD = true) -> bool {
            const auto& material = materialData.RHIMaterialAsset;
            if (material && (material->GetSurfaceType()==SurfaceType::Transparent || material->GetSurfaceType()==SurfaceType::Additive)) return true;
            if(m_CasterCount>=4096){m_Diagnostic="SHADOW_CASTERS: descriptor budget exhausted";return false;}
            if (m_CasterCount==m_Draws.size()) m_Draws.emplace_back();
            auto& draw=m_Draws[m_CasterCount++];
            draw.Albedo.reset();draw.Object=RHIObjectPushConstants{};
            draw.IsSkinned=isSkinned;
            draw.Mesh=isSkinned?nullptr:mesh;
            draw.SkinnedMesh=isSkinned?skinnedMesh:nullptr;
            draw.SubmeshIndex=submeshIndex;
            draw.SkinDrawCBOffset=skinDrawCBOffset;
            draw.Object.Model=worldTransform;
            draw.Object.ColorPrimary=materialData.AlbedoColor;draw.Object.ColorSecondary=materialData.SecondaryColor;
            draw.Object.Params=glm::vec4(materialData.TileScale.x,materialData.PatternMode,.5f,0);
            // The push-constant union defaults to a legacy sun vector. With no
            // native material this is still an opaque caster, not surface 1.
            draw.Object.MaterialExtra=glm::vec4(0,0,.5f,float(SurfaceType::Opaque));
            RHIMaterialConstants constants;
            auto cull=CullMode::None;
            ResolvedSurface surface;
            if (material) {
                surface=MaterialResolver::Resolve(*material);
                if (!surface.Valid) {m_Diagnostic="SHADOW_MATERIAL_INVALID: "+surface.Diagnostic;return false;}
                surface.ApplyToPushConstants(draw.Object);constants=surface.ToMaterialConstants();cull=surface.Cull;
            }
            // ForwardPBR samples albedo only for its textured shading modes.
            const bool textured=(int(draw.Object.Params.y)==5 || int(draw.Object.Params.y)==6) && (constants.Flags.x&1u);
            if (textured) {
                draw.Albedo=surface.Textures[0].Native;
                if (!draw.Albedo) draw.Albedo=textures.Get(surface.Textures[0].Path,true);
            }
            if (!draw.Albedo) {constants.Flags.x&=~1u;draw.Albedo=RHIMaterial::GetDefaultWhiteTexture();}
            const size_t drawSlotIndex = m_CasterCount - 1u;
            const size_t activePoolSlot = m_PoolRing.GetActiveSlotIndex();
            auto* activePool = m_PoolRing.GetActivePool();
            if (!activePool || activePoolSlot >= m_SlotSets.size()) return false;
            auto& slotDraws = m_SlotSets[activePoolSlot].Draws;
            if (slotDraws.size() <= drawSlotIndex) slotDraws.resize(drawSlotIndex + 1u);
            auto& slotDraw = slotDraws[drawSlotIndex];
            if (!draw.Albedo || !draw.Albedo->GetSRV() ||
                (!slotDraw.Material.IsValid() && !slotDraw.Material.Init(RHIBufferDesc::Constant(sizeof(constants),RHIMemoryLocation::HostUpload,"CascadeMaterial")))) return false;
            if (!slotDraw.Material.UpdateData(&constants,sizeof(constants))) return false;
            if (!slotDraw.Set) slotDraw.Set = activePool->AllocateDescriptorSet(m_Layout,0);
            const auto albedoHandle = RHIDevice::Get().GetResources().AcquireNative(draw.Albedo->GetSRV()).GetHandle();
            if (!slotDraw.Set) return false;
            if (slotDraw.BoundAlbedoSRV != albedoHandle) {
                if (!activePool->UpdateTexture(slotDraw.Set,0,0,draw.Albedo->GetSRV())) return false;
                slotDraw.BoundAlbedoSRV = albedoHandle;
            }
            const size_t cullIdx = cull==CullMode::Back?1:cull==CullMode::Front?2:0;
            draw.Pipeline=isSkinned?m_SkinnedPipelines[cullIdx]:m_Pipelines[cullIdx];
            const size_t drawIndex=drawSlotIndex;
            const bool isCutout = (int(draw.Object.MaterialExtra.w) == int(SurfaceType::Cutout));
            const ShadowCasterMaterialPolicy matPolicy{ isCutout, false };
            append(draw.Object);append(constants);append(cull);
            if (isSkinned) {
                append(draw.SkinnedMesh->GetVertexHandle());append(draw.SkinnedMesh->GetIndexHandle());
                append(draw.SubmeshIndex);append(draw.SkinDrawCBOffset);
                const auto& lod0Subs = draw.SkinnedMesh->GetSubmeshes();
                const uint64_t lod0Tris = (submeshIndex < lod0Subs.size())
                    ? (lod0Subs[submeshIndex].IndexCount / 3u)
                    : (draw.SkinnedMesh->GetIndexCount() / 3u);
                const bool multiLODSkin = !lockSkinLOD && skinLODs.size() > 1u;
                std::array<LODLevelMetrics, kMaxDiscreteLODLevels> skinMetrics{};
                uint32_t skinMetricCount = 0u;
                ConservativeWorldSphere skinSphere{};
                if (multiLODSkin) {
                    skinMetricCount = static_cast<uint32_t>(std::min<size_t>(skinLODs.size(), kMaxDiscreteLODLevels));
                    for (uint32_t li = 0u; li < skinMetricCount; ++li) {
                        const auto& entry = skinLODs[li];
                        skinMetrics[li] = {
                            (entry.NativeView && entry.NativeView->IsValid()) ? entry.NativeView->GetIndexCount() : 0u,
                            entry.RelativeError,
                            entry.ObjectSpaceError
                        };
                    }
                    skinSphere = ComputeConservativeWorldSphere(
                        draw.SkinnedMesh->GetBoundingMin(), draw.SkinnedMesh->GetBoundingMax(), worldTransform);
                }
                for (size_t v = 0; v < m_Views.size(); ++v) {
                    if (!visible[v]) continue;
                    uint32_t chosenLOD = 0u;
                    std::shared_ptr<const RHISkinnedMeshView> activeSkin = draw.SkinnedMesh;
                    if (multiLODSkin) {
                        const ShadowLODSelectionResult sel = SelectShadowCasterLOD(
                            skinSphere, std::span<const LODLevelMetrics>(skinMetrics.data(), skinMetricCount),
                            m_Views[v], matPolicy, lodPolicy);
                        if (sel.SelectedLOD < skinLODs.size() &&
                            skinLODs[sel.SelectedLOD].NativeView &&
                            skinLODs[sel.SelectedLOD].NativeView->IsValid()) {
                            chosenLOD = sel.SelectedLOD;
                            activeSkin = skinLODs[sel.SelectedLOD].NativeView;
                        }
                    }
                    std::shared_ptr<const RHISkinnedMeshView> overrideView = (activeSkin != draw.SkinnedMesh) ? activeSkin : nullptr;
                    m_Visible[v].push_back({ drawIndex, chosenLOD, overrideView });
                    append(static_cast<uint32_t>(v));
                    append(chosenLOD);
                    append(activeSkin->GetVertexHandle());
                    append(activeSkin->GetIndexHandle());
                    const auto& activeSubs = activeSkin->GetSubmeshes();
                    const uint32_t clampedSub = !activeSubs.empty()
                        ? std::min(submeshIndex, static_cast<uint32_t>(activeSubs.size() - 1u))
                        : 0u;
                    const uint64_t selTris = !activeSubs.empty()
                        ? (activeSubs[clampedSub].IndexCount / 3u)
                        : (activeSkin->GetIndexCount() / 3u);
                    ++m_LastShadowLODStats.EvaluatedCasters;
                    m_LastShadowLODStats.SubmittedTriangles += selTris;
                    m_LastShadowLODStats.LOD0BaselineTriangles += lod0Tris;
                    if (chosenLOD < kMaxDiscreteLODLevels) ++m_LastShadowLODStats.PerLODDrawCounts[chosenLOD];
                    m_LastShadowLODStats.PerViewTriangles[v] += selTris;
                }
            } else {
                append(draw.Mesh->GetVertexHandle());append(draw.Mesh->GetIndexHandle());
                const auto& slices = draw.Mesh->GetLODSlices();
                const uint32_t metricCount = static_cast<uint32_t>(std::min<size_t>(slices.size(), kMaxDiscreteLODLevels));
                std::array<LODLevelMetrics, kMaxDiscreteLODLevels> meshMetrics{};
                for (uint32_t li = 0u; li < metricCount; ++li) {
                    meshMetrics[li] = { slices[li].IndexCount, slices[li].RelativeError, slices[li].ObjectSpaceError };
                }
                const uint64_t lod0Tris = (metricCount > 0u)
                    ? (meshMetrics[0].IndexCount / 3u)
                    : (draw.Mesh->GetIndexCount() / 3u);
                const ConservativeWorldSphere meshSphere = ComputeConservativeWorldSphere(
                    draw.Mesh->GetBoundingMin(), draw.Mesh->GetBoundingMax(), worldTransform);
                for (size_t v = 0; v < m_Views.size(); ++v) {
                    if (!visible[v]) continue;
                    uint32_t chosenLOD = 0u;
                    if (metricCount > 1u) {
                        const ShadowLODSelectionResult sel = SelectShadowCasterLOD(
                            meshSphere, std::span<const LODLevelMetrics>(meshMetrics.data(), metricCount),
                            m_Views[v], matPolicy, lodPolicy);
                        chosenLOD = (sel.SelectedLOD < metricCount) ? sel.SelectedLOD : 0u;
                    }
                    m_Visible[v].push_back({ drawIndex, chosenLOD, nullptr });
                    append(static_cast<uint32_t>(v));
                    append(chosenLOD);
                    const uint64_t selTris = (chosenLOD < metricCount)
                        ? (meshMetrics[chosenLOD].IndexCount / 3u)
                        : lod0Tris;
                    ++m_LastShadowLODStats.EvaluatedCasters;
                    m_LastShadowLODStats.SubmittedTriangles += selTris;
                    m_LastShadowLODStats.LOD0BaselineTriangles += lod0Tris;
                    if (chosenLOD < kMaxDiscreteLODLevels) ++m_LastShadowLODStats.PerLODDrawCounts[chosenLOD];
                    m_LastShadowLODStats.PerViewTriangles[v] += selTris;
                }
            }
            // Cutout textures may be written in place without a generation change.
            if(textured&&int(draw.Object.MaterialExtra.w)==1)cacheable=false;
            return true;
        };

        const bool canUseGPUIndirect =
            gpuIndirect &&
            gpuIndirect->EnableGPUIndirect &&
            gpuIndirect->Arena &&
            gpuIndirect->Arena->IsValid() &&
            gpuIndirect->InstanceSlice &&
            gpuIndirect->InstanceSlice->Valid &&
            gpuIndirect->InstanceSlice->InstanceCount > 0u &&
            m_IndirectCuller.IsValid();

        for (const auto& instance : world.Meshes) {
            const auto* meshRec = world.FindMeshRecord(instance);
            const auto& nativeView = meshRec ? meshRec->NativeView : nullptr;
            if (!nativeView || !nativeView->IsValid()) continue;
            const auto& matRec = world.GetMaterialRecord(instance);
            if (matRec.UseCustomShader) {
                m_Diagnostic = "SHADOW_CUSTOM_SHADER: arbitrary custom HLSL has no depth-caster interface; built-in PBR shadows remain active."; continue;
            }
            if (!instance.CastsShadows) continue;
            const auto& material = matRec.RHIMaterialAsset;
            const SurfaceType surf = material ? material->GetSurfaceType() : SurfaceType::Opaque;
            if (surf == SurfaceType::Transparent || surf == SurfaceType::Additive) continue;

            if (canUseGPUIndirect && surf == SurfaceType::Opaque &&
                gpuIndirect->Arena->IsMeshViewAdmitted(nativeView)) {
                const CullMode cull = material ? material->GetDesc().CullMode : CullMode::None;
                const uint32_t cullIdx = (cull == CullMode::Back) ? 1u : ((cull == CullMode::Front) ? 2u : 0u);
                m_HasIndirectStaticCasters = true;
                ++m_IndirectStaticCasterCount;
                m_IndirectActiveCullMask |= (1u << cullIdx);
                append(instance.WorldTransform);
                append(nativeView->GetVertexHandle());
                append(nativeView->GetIndexHandle());
                append(cullIdx);

                if (m_IndirectStaticCasterCount <= 512u) {
                    const auto& slices = nativeView->GetLODSlices();
                    const uint32_t metricCount = static_cast<uint32_t>(std::min<size_t>(slices.size(), kMaxDiscreteLODLevels));
                    std::array<LODLevelMetrics, kMaxDiscreteLODLevels> meshMetrics{};
                    for (uint32_t li = 0u; li < metricCount; ++li) {
                        meshMetrics[li] = { slices[li].IndexCount, slices[li].RelativeError, slices[li].ObjectSpaceError };
                    }
                    const uint64_t lod0Tris = (metricCount > 0u)
                        ? (meshMetrics[0].IndexCount / 3u)
                        : (nativeView->GetIndexCount() / 3u);
                    const ConservativeWorldSphere meshSphere = ComputeConservativeWorldSphere(
                        nativeView->GetBoundingMin(), nativeView->GetBoundingMax(), instance.WorldTransform);
                    for (size_t v = 0; v < m_Views.size(); ++v) {
                        if (!ShadowIntersects(m_Views[v].Matrix, instance.WorldTransform,
                                              nativeView->GetBoundingMin(), nativeView->GetBoundingMax())) {
                            continue;
                        }
                        uint32_t chosenLOD = 0u;
                        if (metricCount > 1u) {
                            const ShadowLODSelectionResult sel = SelectShadowCasterLOD(
                                meshSphere, std::span<const LODLevelMetrics>(meshMetrics.data(), metricCount),
                                m_Views[v], ShadowCasterMaterialPolicy{ false, false }, lodPolicy);
                            chosenLOD = (sel.SelectedLOD < metricCount) ? sel.SelectedLOD : 0u;
                        }
                        const uint64_t selTris = (chosenLOD < metricCount)
                            ? (meshMetrics[chosenLOD].IndexCount / 3u)
                            : lod0Tris;
                        ++m_LastShadowLODStats.EvaluatedCasters;
                        m_LastShadowLODStats.SubmittedTriangles += selTris;
                        m_LastShadowLODStats.LOD0BaselineTriangles += lod0Tris;
                        if (chosenLOD < kMaxDiscreteLODLevels) ++m_LastShadowLODStats.PerLODDrawCounts[chosenLOD];
                        m_LastShadowLODStats.PerViewTriangles[v] += selTris;
                    }
                }
                continue;
            }

            std::array<bool, 16> visible{}; bool any = false;
            for (size_t v = 0; v < m_Views.size(); ++v) {
                visible[v] = !cullCasters || ShadowIntersects(m_Views[v].Matrix, instance.WorldTransform, nativeView->GetBoundingMin(), nativeView->GetBoundingMax());
                any |= visible[v];
            }
            if (!any) continue;
            if (!enqueueDraw(matRec, instance.WorldTransform, visible, nativeView, nullptr, 0u, 0u, false)) return false;
        }

        if (skinning && skinning->PaletteSRV && skinning->DrawConstantsCBV) {
            for (size_t skinIdx=0; skinIdx<world.Skins.size(); ++skinIdx) {
                const auto& skin=world.Skins[skinIdx];
                if (!skin.Visible || !skin.CastsShadows || !skin.NativeView || !skin.NativeView->IsValid()) continue;
                if ((skin.CaptureSurfaceMask & RenderSkinInstance::kSurfaceMaskOpaqueCutout) == 0u) continue;
                if (skinIdx >= skinning->SkinAllocations.size() || !skinning->SkinAllocations[skinIdx].Valid) continue;
                std::array<bool,16> visible{};bool any=false;
                for(size_t v=0;v<m_Views.size();++v) {
                    visible[v]=!cullCasters || (skin.HasValidBounds
                        ? ShadowIntersects(m_Views[v].Matrix,glm::mat4(1.0f),skin.WorldBoundsMin,skin.WorldBoundsMax)
                        : ShadowIntersects(m_Views[v].Matrix,skin.WorldTransform,skin.NativeView->GetBoundingMin(),skin.NativeView->GetBoundingMax()));
                    any|=visible[v];
                }
                if(!any) continue;
                const auto& alloc=skinning->SkinAllocations[skinIdx];
                const size_t submeshCount=std::max<size_t>(1,skin.NativeView->GetSubmeshCount());
                RenderMaterialData fallbackMat{};
                if(!skin.SubmeshMaterials.empty()) fallbackMat=skin.SubmeshMaterials[0];
                else fallbackMat.AlbedoColor=skin.Color;
                for(size_t subIdx=0; subIdx<submeshCount; ++subIdx) {
                    const RenderMaterialData& subMat = subIdx < skin.SubmeshMaterials.size() ? skin.SubmeshMaterials[subIdx] : fallbackMat;
                    if(!m_HasSkinnedDraws) {
                        auto* activePool=m_PoolRing.GetActivePool();
                        if(!activePool) return false;
                        if(!activeSlotData.SkinningSet) {
                            activeSlotData.SkinningSet=activePool->AllocateDescriptorSet(m_Layout,1);
                            if(!activeSlotData.SkinningSet) return false;
                        }
                        const auto paletteHandle=RHIDevice::Get().GetResources().AcquireNative(skinning->PaletteSRV).GetHandle();
                        nri::Descriptor* morphDeltaSRV = skinning->MorphDeltaArenaSRV ? skinning->MorphDeltaArenaSRV : skinning->PaletteSRV;
                        nri::Descriptor* morphWeightsSRV = skinning->MorphActiveWeightsSRV ? skinning->MorphActiveWeightsSRV : skinning->PaletteSRV;
                        const auto morphDeltaHandle = RHIDevice::Get().GetResources().AcquireNative(morphDeltaSRV).GetHandle();
                        const auto morphWeightsHandle = RHIDevice::Get().GetResources().AcquireNative(morphWeightsSRV).GetHandle();
                        if(activeSlotData.BoundSkinningSRVs[0] != paletteHandle ||
                           activeSlotData.BoundSkinningSRVs[1] != morphDeltaHandle ||
                           activeSlotData.BoundSkinningSRVs[2] != morphWeightsHandle) {
                            if(!activePool->UpdateStructuredBuffer(activeSlotData.SkinningSet,0,0,skinning->PaletteSRV) ||
                               !activePool->UpdateStructuredBuffer(activeSlotData.SkinningSet,0,1,morphDeltaSRV) ||
                               !activePool->UpdateStructuredBuffer(activeSlotData.SkinningSet,0,2,morphWeightsSRV)) return false;
                            activeSlotData.BoundSkinningSRVs={paletteHandle, morphDeltaHandle, morphWeightsHandle};
                        }
                        m_HasSkinnedDraws=true;
                        cacheable=false;
                    }
                    if(!enqueueDraw(subMat,skin.WorldTransform,visible,nullptr,skin.NativeView,
                                    static_cast<uint32_t>(subIdx),alloc.DrawCBOffsetBytes,true,
                                    skin.LODEntries,skin.LockSelectedLOD)) {
                        return false;
                    }
                }
            }
        }
        if (world.VFX.HasShadowCastingMeshes()) {
            std::vector<VFXRenderParticle> vfxParticles;
            std::vector<uint32_t> vfxIndices;
            std::vector<VFXEmitterHeader> vfxHeaders;
            std::vector<VFXDrawConstants> vfxDrawCBs;
            uint32_t pCursor = 0, iCursor = 0, hCursor = 0;

            for (const auto& batch : world.VFX.Batches) {
                if (!batch.IsOpaqueOrCutoutMesh || !batch.CastShadows ||
                    batch.GeometryMode != VFXGeometryMode::Mesh ||
                    batch.ParticleCount == 0 || !batch.MeshView || !batch.MeshView->IsValid() ||
                    batch.HeaderIndex >= world.VFX.EmitterHeaders.size() ||
                    batch.ParticleOffset + batch.ParticleCount > world.VFX.Particles.size()) {
                    continue;
                }
                std::array<bool,16> visible{}; bool any = false;
                for (size_t v = 0; v < m_Views.size(); ++v) {
                    visible[v] = !cullCasters || ShadowIntersects(
                        m_Views[v].Matrix, glm::mat4(1.0f), batch.BoundsMin, batch.BoundsMax);
                    any |= visible[v];
                }
                if (!any) continue;
                if (m_CasterCount >= 4096) {
                    m_Diagnostic = "SHADOW_CASTERS: descriptor budget exhausted";
                    return false;
                }

                const uint32_t drawIdx = static_cast<uint32_t>(vfxDrawCBs.size());
                vfxParticles.insert(vfxParticles.end(),
                    world.VFX.Particles.begin() + batch.ParticleOffset,
                    world.VFX.Particles.begin() + batch.ParticleOffset + batch.ParticleCount);
                for (uint32_t k = 0; k < batch.ParticleCount; ++k) vfxIndices.push_back(k);
                vfxHeaders.push_back(world.VFX.EmitterHeaders[batch.HeaderIndex]);

                VFXDrawConstants cb{};
                cb.EmitterHeaderIdx = hCursor;
                cb.BaseParticleOffset = pCursor;
                cb.BaseIndexOffset = iCursor;
                vfxDrawCBs.push_back(cb);

                pCursor += batch.ParticleCount;
                iCursor += batch.ParticleCount;
                hCursor += 1u;

                if (m_CasterCount == m_Draws.size()) m_Draws.emplace_back();
                auto& draw = m_Draws[m_CasterCount++];
                draw.Albedo.reset();
                draw.Object = RHIObjectPushConstants{};
                draw.IsSkinned = false;
                draw.IsParticleMesh = true;
                draw.ParticleCount = batch.ParticleCount;
                draw.VFXDrawCBOffset = drawIdx * static_cast<uint32_t>(sizeof(VFXDrawConstants));
                draw.Mesh = batch.MeshView;
                draw.SkinnedMesh.reset();

                const bool isCutout = (batch.Material.AlphaCutoff > 0.0f);
                draw.Object.ColorPrimary = batch.Material.BaseColor;
                draw.Object.Params = glm::vec4(1.0f, 5.0f, 0.5f, 0.0f);
                draw.Object.MaterialExtra = glm::vec4(0.0f, 0.0f, batch.Material.AlphaCutoff,
                    isCutout ? float(SurfaceType::Cutout) : float(SurfaceType::Opaque));

                RHIMaterialConstants constants{};
                constants.UVTransform = glm::vec4(batch.Material.UVScale, batch.Material.UVOffset);
                if (isCutout && batch.Material.UseTexture && !batch.Material.TexturePath.empty()) {
                    draw.Albedo = textures.Get(batch.Material.TexturePath, true);
                }
                if (draw.Albedo && draw.Albedo->IsValid()) {
                    constants.Flags.x = 1u;
                } else {
                    draw.Albedo = RHIMaterial::GetDefaultWhiteTexture();
                }

                const size_t drawSlotIndex = m_CasterCount - 1u;
                const size_t activePoolSlot = m_PoolRing.GetActiveSlotIndex();
                auto* activePool = m_PoolRing.GetActivePool();
                if (!activePool || activePoolSlot >= m_SlotSets.size()) return false;
                auto& slotDraws = m_SlotSets[activePoolSlot].Draws;
                if (slotDraws.size() <= drawSlotIndex) slotDraws.resize(drawSlotIndex + 1u);
                auto& slotDraw = slotDraws[drawSlotIndex];
                if (!draw.Albedo || !draw.Albedo->GetSRV() ||
                    (!slotDraw.Material.IsValid() && !slotDraw.Material.Init(RHIBufferDesc::Constant(sizeof(constants), RHIMemoryLocation::HostUpload, "CascadeVFXMaterial")))) {
                    return false;
                }
                if (!slotDraw.Material.UpdateData(&constants, sizeof(constants))) return false;
                if (!slotDraw.Set) slotDraw.Set = activePool->AllocateDescriptorSet(m_Layout, 0);
                if (!slotDraw.Set) return false;
                const auto albedoHandle = RHIDevice::Get().GetResources().AcquireNative(draw.Albedo->GetSRV()).GetHandle();
                if (slotDraw.BoundAlbedoSRV != albedoHandle) {
                    if (!activePool->UpdateTexture(slotDraw.Set, 0, 0, draw.Albedo->GetSRV())) return false;
                    slotDraw.BoundAlbedoSRV = albedoHandle;
                }

                draw.Pipeline = m_ParticleMeshPipelines[0];
                for (size_t v = 0; v < m_Views.size(); ++v) {
                    if (visible[v]) m_Visible[v].push_back({ drawSlotIndex, 0u, nullptr });
                }
                m_HasParticleMeshDraws = true;
                cacheable = false;
            }

            if (m_HasParticleMeshDraws) {
                const size_t activePoolSlot = m_PoolRing.GetActiveSlotIndex();
                auto& slotData = m_SlotSets[activePoolSlot];
                if (!EnsureSlotVFXBuffers(slotData, activePoolSlot,
                        static_cast<uint32_t>(vfxParticles.size()),
                        static_cast<uint32_t>(vfxIndices.size()),
                        static_cast<uint32_t>(vfxHeaders.size()),
                        static_cast<uint32_t>(vfxDrawCBs.size())) ||
                    !slotData.VFXParticlesBuffer.UpdateData(vfxParticles.data(), vfxParticles.size() * sizeof(VFXRenderParticle)) ||
                    !slotData.VFXIndicesBuffer.UpdateData(vfxIndices.data(), vfxIndices.size() * sizeof(uint32_t)) ||
                    !slotData.VFXHeadersBuffer.UpdateData(vfxHeaders.data(), vfxHeaders.size() * sizeof(VFXEmitterHeader)) ||
                    !slotData.VFXDrawCBVBuffer.UpdateData(vfxDrawCBs.data(), vfxDrawCBs.size() * sizeof(VFXDrawConstants))) {
                    return false;
                }
            }
        }

        append(m_CasterCount);
        append(m_IndirectStaticCasterCount);
        append(m_IndirectActiveCullMask);
        m_LastShadowLODStats.GPUIndirectStaticCasters = m_IndirectStaticCasterCount;
        if(!ReleaseUnusedOwners())return false;
        m_NeedsRender=!cacheable||m_PendingKey!=m_LastKey;

        if (m_NeedsRender && m_HasIndirectStaticCasters && canUseGPUIndirect) {
            std::vector<GPUCullViewDesc> cullViews;
            uint32_t activeBucketCount = 0u;
            for (uint32_t c = 0u; c < 3u; ++c) {
                if ((m_IndirectActiveCullMask & (1u << c)) != 0u) ++activeBucketCount;
            }
            const uint32_t totalSlotsNeeded = static_cast<uint32_t>(m_Views.size()) * std::max(1u, activeBucketCount);
            const uint32_t maxDrawsPerSlot = std::max(
                1u, std::min<uint32_t>(gpuIndirect->InstanceSlice->InstanceCount, 16384u / std::max(1u, totalSlotsNeeded)));
            const uint32_t candCount = std::min<uint32_t>(gpuIndirect->InstanceSlice->InstanceCount, 8192u);
            uint32_t argCursor = 0u;
            uint32_t countSlotCursor = 0u;
            uint32_t decCursor = 0u;

            for (size_t v = 0; v < m_Views.size(); ++v) {
                for (uint32_t c = 0u; c < 3u; ++c) {
                    if ((m_IndirectActiveCullMask & (1u << c)) == 0u) continue;
                    const uint32_t slotId = static_cast<uint32_t>(cullViews.size());
                    m_IndirectViewSlots[v][c] = slotId;
                    cullViews.push_back(GPUIndirectCuller::BuildShadowCullView(
                        m_Views[v],
                        lodPolicy,
                        0u,
                        candCount,
                        argCursor,
                        maxDrawsPerSlot,
                        argCursor,
                        countSlotCursor,
                        countSlotCursor,
                        decCursor,
                        c,
                        kGPUInstanceFlagVisible | kGPUInstanceFlagCastsShadows | kGPUInstanceFlagArenaResident,
                        kGPUInstanceFlagCutout | kGPUInstanceFlagIsSkinned,
                        kGPUCullModeEnableFrustum | kGPUCullModeEnableGPUDiscreteLOD));
                    argCursor += maxDrawsPerSlot;
                    ++countSlotCursor;
                    decCursor += candCount;
                }
            }

            if (!m_IndirectCuller.Prepare(*gpuIndirect->InstanceSlice, *gpuIndirect->Arena, cullViews)) {
                m_Diagnostic = m_IndirectCuller.GetDiagnostic();
                return false;
            }

            auto* activePool = m_PoolRing.GetActivePool();
            if (!activePool) return false;
            if (!activeSlotData.IndirectSpace8Set) {
                activeSlotData.IndirectSpace8Set = activePool->AllocateDescriptorSet(m_IndirectLayout, 0u);
                if (!activeSlotData.IndirectSpace8Set) return false;
            }
            if (!activePool->UpdateStructuredBuffer(
                    activeSlotData.IndirectSpace8Set, 0u, 0u, gpuIndirect->InstanceSlice->Buffer->GetSRV())) {
                return false;
            }

            m_ActiveArena = gpuIndirect->Arena;
            m_GPUCullPreparedThisFrame = true;
            m_LastShadowLODStats.GPUIndirectBatchCount = static_cast<uint32_t>(cullViews.size());
        }
        return true;
    }

    bool RHIShadowDepthAtlas::DeclareCullPass(RenderGraph& graph, std::string_view pass) const {
        if (!NeedsGPUCull()) return true;
        return m_IndirectCuller.DeclareCullPass(graph, pass);
    }

    bool RHIShadowDepthAtlas::RecordCull(RHICommandBuffer& commands) {
        if (!NeedsGPUCull()) return true;
        return m_IndirectCuller.RecordCull(commands);
    }
    bool RHIShadowDepthAtlas::DeclareInputs(RenderGraph& graph, std::string_view pass) const {
        auto& resources = RHI::RHIDevice::Get().GetResources();
        const size_t activePoolSlot = m_PoolRing.GetActiveSlotIndex();
        if (activePoolSlot >= m_SlotSets.size()) return false;
        const auto& slotData = m_SlotSets[activePoolSlot];
        for (size_t i=0; i<m_Views.size(); ++i)
            if (!graph.DeclareRead(pass, slotData.Cameras[i].GetCBV())) return false;
        if (m_HasSkinnedDraws) {
            if (!slotData.SkinningSet || !m_SkinDrawConstantsCBV ||
                !graph.DeclareRead(pass, slotData.SkinningSet) ||
                !graph.DeclareRead(pass, m_SkinDrawConstantsCBV)) {
                return false;
            }
        }
        if (m_HasParticleMeshDraws) {
            if (!slotData.VFXSpace7Set || !slotData.VFXDrawCBVBuffer.IsValid() ||
                !graph.DeclareRead(pass, slotData.VFXSpace7Set) ||
                !graph.DeclareRead(pass, slotData.VFXDrawCBVBuffer.GetCBV()) ||
                !graph.DeclareBuffer(pass, slotData.VFXParticlesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(pass, slotData.VFXIndicesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(pass, m_VFXDummyRibbonBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(pass, slotData.VFXHeadersBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(pass, m_VFXDummyCustomDataBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                return false;
            }
        }
        auto packResKey = [](const RHIResourceHandle& h) -> uint64_t {
            return (static_cast<uint64_t>(h.Epoch & 0xFFFFu) << 48u) ^
                   (static_cast<uint64_t>(h.Slot & 0xFFFFFFu) << 24u) ^
                   static_cast<uint64_t>(h.Generation);
        };
        std::unordered_set<uint64_t> declaredBuffers;
        auto declareBuf = [&](const RHIResourceHandle& h, RHI::RHIAccess access) -> bool {
            const uint64_t key = (packResKey(h) << 1u) ^ (access == RHI::RHIAccess::IndexBuffer ? 1ull : 0ull);
            if (!declaredBuffers.insert(key).second) return true;
            return graph.DeclareBuffer(pass, resources.Acquire(h), access);
        };
        for (size_t i=0; i<m_CasterCount; ++i) {
            const auto& draw=m_Draws[i];
            nri::DescriptorSet* drawSet = i < slotData.Draws.size() ? slotData.Draws[i].Set : nullptr;
            nri::Descriptor* matCBV = i < slotData.Draws.size() ? slotData.Draws[i].Material.GetCBV() : nullptr;
            if (!matCBV || !graph.DeclareRead(pass, matCBV) || !graph.DeclareRead(pass, drawSet)) return false;
            if (draw.IsSkinned) {
                if (!draw.SkinnedMesh ||
                    !declareBuf(draw.SkinnedMesh->GetVertexHandle(), RHI::RHIAccess::VertexBuffer) ||
                    !declareBuf(draw.SkinnedMesh->GetIndexHandle(), RHI::RHIAccess::IndexBuffer)) {
                    return false;
                }
            } else {
                if (!draw.Mesh ||
                    !declareBuf(draw.Mesh->GetVertexHandle(), RHI::RHIAccess::VertexBuffer) ||
                    !declareBuf(draw.Mesh->GetIndexHandle(), RHI::RHIAccess::IndexBuffer)) {
                    return false;
                }
            }
        }
        for (size_t v = 0; v < m_Views.size(); ++v) {
            for (const auto& entry : m_Visible[v]) {
                if (entry.SkinnedOverride && entry.SkinnedOverride != m_Draws[entry.DrawIndex].SkinnedMesh) {
                    if (!declareBuf(entry.SkinnedOverride->GetVertexHandle(), RHI::RHIAccess::VertexBuffer) ||
                        !declareBuf(entry.SkinnedOverride->GetIndexHandle(), RHI::RHIAccess::IndexBuffer)) {
                        return false;
                    }
                }
            }
        }
        if (NeedsGPUCull() && !m_IndirectCuller.DeclareDrawPassReads(graph, pass)) {
            return false;
        }
        return true;
    }
    bool RHIShadowDepthAtlas::Record(RHICommandBuffer& commands) {
        if(!NeedsRender())return true;
        auto* activePool = m_PoolRing.GetActivePool();
        const size_t activePoolSlot = m_PoolRing.GetActiveSlotIndex();
        if (!activePool || activePoolSlot >= m_SlotSets.size()) return false;
        const auto& slotData = m_SlotSets[activePoolSlot];
        nri::RenderingDesc rendering{};rendering.depth.descriptor=m_Atlas->GetDSV();
        rendering.depth.loadOp=nri::LoadOp::CLEAR;rendering.depth.storeOp=nri::StoreOp::STORE;
        rendering.depth.clearValue.depthStencil.depth=1;
        for(size_t i=0;i<m_CasterCount;++i)commands.TransitionTexture(m_Draws[i].Albedo->GetNative(),RHIResourceLayout::Undefined,RHIResourceLayout::ShaderResource);
        commands.BeginRendering(rendering);

        if (NeedsGPUCull() && m_ActiveArena && slotData.IndirectSpace8Set) {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_IndirectLayout);
            activePool->Bind(commands.GetNative());
            RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slotData.IndirectSpace8Set, nri::BindPoint::GRAPHICS);
            if (!m_ActiveArena->BindVertexAndIndexBuffers(commands) ||
                !m_IndirectCuller.BindInstanceLookupVertexStream(commands, 1u)) {
                commands.EndRendering();
                return false;
            }
            for (size_t v = 0; v < m_Views.size(); ++v) {
                const auto& view = m_Views[v];
                commands.SetViewport({ float(view.X), float(view.Y), float(view.Size), float(view.Size), 0.0f, 1.0f });
                commands.SetScissor({ static_cast<int16_t>(view.X), static_cast<int16_t>(view.Y), static_cast<nri::Dim_t>(view.Size), static_cast<nri::Dim_t>(view.Size) });
                commands.SetRootDescriptor(0u, slotData.Cameras[v].GetCBV());
                for (uint32_t c = 0u; c < 3u; ++c) {
                    const uint32_t cullViewSlot = m_IndirectViewSlots[v][c];
                    if (cullViewSlot == UINT32_MAX) continue;
                    commands.SetPipeline(m_IndirectPipelines[c]);
                    if (!m_IndirectCuller.RecordDrawIndexed(commands, cullViewSlot)) {
                        commands.EndRendering();
                        return false;
                    }
                    ++m_DrawCount;
                    ++m_IndirectBatchCount;
                }
            }
        }

        if (m_CasterCount > 0u) {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS,m_Layout);activePool->Bind(commands.GetNative());
            if (m_HasSkinnedDraws && slotData.SkinningSet) {
                RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),1,slotData.SkinningSet);
            }
            if (m_HasParticleMeshDraws && slotData.VFXSpace7Set) {
                RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),2,slotData.VFXSpace7Set);
            }
            for(size_t v=0;v<m_Views.size();++v) {
                const auto& view=m_Views[v];
                commands.SetViewport({float(view.X),float(view.Y),float(view.Size),float(view.Size),0,1});
                commands.SetScissor({static_cast<int16_t>(view.X),static_cast<int16_t>(view.Y),static_cast<nri::Dim_t>(view.Size),static_cast<nri::Dim_t>(view.Size)});
                commands.SetRootDescriptor(0,slotData.Cameras[v].GetCBV());
                for(const auto& entry : m_Visible[v]) {
                    const auto& draw=m_Draws[entry.DrawIndex];commands.SetPipeline(draw.Pipeline);
                    const auto& slotDraw = slotData.Draws[entry.DrawIndex];
                    commands.SetRootDescriptor(1,slotDraw.Material.GetCBV());
                    RHIDescriptorPool::BindDescriptorSet(commands.GetNative(),0,slotDraw.Set);
                    commands.SetRootConstants(0,&draw.Object,sizeof(draw.Object));
                    if (draw.IsSkinned) {
                        const auto& activeSkin = entry.SkinnedOverride ? entry.SkinnedOverride : draw.SkinnedMesh;
                        const uint32_t subCount = static_cast<uint32_t>(std::max<size_t>(1, activeSkin->GetSubmeshCount()));
                        const uint32_t clampedSub = std::min(draw.SubmeshIndex, subCount - 1u);
                        commands.SetRootDescriptor(2,m_SkinDrawConstantsCBV,draw.SkinDrawCBOffset);
                        activeSkin->Bind(commands);activeSkin->DrawSubmesh(commands,clampedSub,1u);
                        m_DrawCount+=1u;
                    } else if (draw.IsParticleMesh) {
                        commands.SetRootDescriptor(3,slotData.VFXDrawCBVBuffer.GetCBV(),draw.VFXDrawCBOffset);
                        draw.Mesh->Bind(commands);draw.Mesh->Draw(commands,draw.ParticleCount);
                        m_DrawCount+=1u;
                    } else {
                        draw.Mesh->Bind(commands);draw.Mesh->DrawLOD(commands,entry.LODIndex);
                        m_DrawCount+=static_cast<uint32_t>(draw.Mesh->GetSubmeshCount());
                    }
                }
            }
        }
        commands.EndRendering();return commands.IsRecording();
    }
}
