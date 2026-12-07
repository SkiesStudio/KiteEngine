#include "RHIObjectPickerInternal.hpp"
#include <Kite/RHI/RHIViewTargets.hpp>

namespace Kite {
    using namespace Kite::Detail;


    RHIObjectPicker::RHIObjectPicker() = default;

    RHIObjectPicker::~RHIObjectPicker() {
        Shutdown();
    }

    bool RHIObjectPicker::Init(RHI::RHIDevice& device) {
        if (m_Initialized) return true;

        m_Device = &device;
        if (!m_CommandBuffer.Init(device.GetGraphicsQueue())) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to initialize command buffer!");
            Shutdown();
            return false;
        }

        if (!CompileShaders(device)) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to compile picking shaders!");
            Shutdown();
            return false;
        }

        if (!CreatePipelineLayout(device)) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to create pipeline layout!");
            Shutdown();
            return false;
        }

        if (!CreateGraphicsPipeline(device)) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to create graphics pipeline!");
            Shutdown();
            return false;
        }

        RHI::RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 2048;
        poolDesc.MaxTextures = 2048;
        poolDesc.MaxStructuredBuffers = 64;
        poolDesc.MaxSamplers = 0;
        if (!m_DescriptorPool.Init(poolDesc)) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to create picking descriptor pool!");
            Shutdown();
            return false;
        }

        const VFXRibbonNode dummyRibbon{};
        const glm::vec4 dummyCustom{0.0f};
        if (!m_VFXDummyRibbonBuffer.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(VFXRibbonNode), false, RHI::RHIMemoryLocation::HostUpload, "PickerVFXDummyRibbon"), &dummyRibbon) ||
            !m_VFXDummyCustomDataBuffer.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(glm::vec4), false, RHI::RHIMemoryLocation::HostUpload, "PickerVFXDummyCustom"), &dummyCustom)) {
            Shutdown();
            return false;
        }

        m_DefaultAlbedoSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        m_SkinningPaletteSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
        m_VFXSpace7Set = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2);
        const auto defaultWhite = RHI::RHIMaterial::GetDefaultWhiteTexture();
        if (!m_DefaultAlbedoSet || !m_SkinningPaletteSet || !m_VFXSpace7Set || !defaultWhite || !defaultWhite->GetSRV() ||
            !m_DescriptorPool.UpdateTexture(m_DefaultAlbedoSet, 0, 0, defaultWhite->GetSRV())) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to initialize picking descriptor sets!");
            Shutdown();
            return false;
        }

        RHI::RHISkinningPalettePoolDesc skinPoolDesc{};
        skinPoolDesc.MinSlots = 2;
        skinPoolDesc.MaxSlots = 4;
        skinPoolDesc.InitialJointCapacity = 2048;
        skinPoolDesc.InitialDrawCapacity = 256;
        skinPoolDesc.DebugName = "ObjectPickerSkinningPool";
        if (!m_SkinningPalettePool.Init(skinPoolDesc)) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to initialize skinning palette pool!");
            Shutdown();
            return false;
        }
        if (!m_MorphDeltaArena.Init(64u, "ObjectPickerMorphDeltaArena")) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to initialize morph delta arena!");
            Shutdown();
            return false;
        }

        m_Initialized = true;
        KITE_CORE_INFO("RHIObjectPicker: Successfully initialized RenderWorld GPU Object ID picking pipeline (R32_UINT, skinned + cutout).");
        return true;
    }

    void RHIObjectPicker::Shutdown() {
        if (m_Device && m_Device->GetGraphicsQueue()) {
            m_Device->WaitIdle();
        }

        m_MorphDeltaArena.Shutdown();
        m_SkinningPalettePool.Shutdown();
        m_VFXDrawCBVBuffer.Shutdown();
        m_VFXHeadersBuffer.Shutdown();
        m_VFXIndicesBuffer.Shutdown();
        m_VFXParticlesBuffer.Shutdown();
        m_VFXDummyCustomDataBuffer.Shutdown();
        m_VFXDummyRibbonBuffer.Shutdown();
        m_VFXParticleCapacity = 0;
        m_VFXIndexCapacity = 0;
        m_VFXHeaderCapacity = 0;
        m_VFXDrawSliceCapacity = 0;
        m_DescriptorPool.Shutdown();
        m_DefaultAlbedoSet = nullptr;
        m_SkinningPaletteSet = nullptr;
        m_VFXSpace7Set = nullptr;
        m_BoundSkinningSRVs = {};
        m_AlbedoSlots.clear();

        m_PickingTexture.reset();
        m_DepthTexture.reset();
        m_PickingTextureLayout = RHI::RHIResourceLayout::ShaderResource;
        m_PipelineLayout.Shutdown();
        for (auto& pipeline : m_Pipelines) pipeline = nullptr;
        for (auto& pipeline : m_SkinnedPipelines) pipeline = nullptr;
        m_CommandBuffer.Shutdown();

        m_VertexShader = {};
        m_SkinnedVertexShader = {};
        m_ParticleMeshVertexShader = {};
        m_PixelShader = {};
        for (auto& p : m_Pipelines) p = nullptr;
        for (auto& p : m_SkinnedPipelines) p = nullptr;
        for (auto& p : m_ParticleMeshPipelines) p = nullptr;

        m_LastPickEntries.clear();
        m_LastContext = {};
        m_Width = 0;
        m_Height = 0;
        m_HasRendered = false;
        m_LastDrawCallCount = 0;
        m_LastRenderedEntityCount = 0;
        m_Initialized = false;
    }

    bool RHIObjectPicker::CompileShaders(RHI::RHIDevice& device) {
        auto& compiler = RHI::RHIShaderCompiler::Get();

        std::string shaderSource;
        auto shaderPath = FileSystem::ResolveAssetPath("shaders/ObjectID.hlsl");
        if (shaderPath.empty() || !FileSystem::Exists(shaderPath)) {
            shaderPath = PathFromUtf8("shaders/ObjectID.hlsl");
        }
        if (!FileSystem::IsStrictPackageMode()) {
            if (!FileSystem::Exists(shaderPath)) {
                shaderPath = std::filesystem::current_path() / "Engine" / "Resources" / "Shaders" / "ObjectID.hlsl";
            }
            if (!FileSystem::Exists(shaderPath)) {
                shaderPath = "Engine/Resources/Shaders/ObjectID.hlsl";
            }
        }

        if (!shaderPath.empty() && FileSystem::Exists(shaderPath)) shaderSource = FileSystem::ReadTextFile(shaderPath);

        if (shaderSource.empty()) {
            KITE_CORE_ERROR("RHIObjectPicker: Failed to locate ObjectID.hlsl at '{0}'", PathToUtf8(shaderPath));
            return false;
        }

        const RHI::RHIShaderFormat format = (device.GetCapabilities().ActiveBackend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        // Compile Static Vertex Shader
        RHI::RHIShaderCompileDesc vsDesc;
        vsDesc.Source = shaderSource;
        vsDesc.SourcePath = PathToUtf8(shaderPath);
        vsDesc.EntryPoint = "VSMain";
        vsDesc.Stage = RHI::RHIShaderStage::Vertex;
        vsDesc.HLSLVersion = "2021";
        vsDesc.ShaderModel = "6_0";
        vsDesc.Format = format;
        vsDesc.Optimization = true;
        if (shaderPath.has_parent_path()) {
            vsDesc.IncludeDirs = { PathToUtf8(shaderPath.parent_path()) };
        }

        auto vsRes = compiler.Compile(vsDesc);
        if (!vsRes.Success) {
            KITE_CORE_ERROR("RHIObjectPicker: VS compile failed: {0}", vsRes.ErrorMessage);
            return false;
        }
        m_VertexShader = vsRes.Bytecode;

        // Compile Skinned Vertex Shader
        RHI::RHIShaderCompileDesc vsSkinnedDesc = vsDesc;
        vsSkinnedDesc.EntryPoint = "VSMainSkinned";
        vsSkinnedDesc.Macros = { { "KITE_SKINNED_VERTEX", "1" } };
        if (shaderPath.has_parent_path()) {
            vsSkinnedDesc.IncludeDirs = { PathToUtf8(shaderPath.parent_path()) };
        }
        auto vsSkinnedRes = compiler.Compile(vsSkinnedDesc);
        if (!vsSkinnedRes.Success) {
            KITE_CORE_ERROR("RHIObjectPicker: Skinned VS compile failed: {0}", vsSkinnedRes.ErrorMessage);
            return false;
        }
        m_SkinnedVertexShader = vsSkinnedRes.Bytecode;

        RHI::RHIShaderCompileDesc vsParticleDesc = vsDesc;
        vsParticleDesc.EntryPoint = "VSMainParticleMesh";
        vsParticleDesc.Macros = { { "KITE_PARTICLE_MESH_VERTEX", "1" } };
        if (shaderPath.has_parent_path()) {
            vsParticleDesc.IncludeDirs = { PathToUtf8(shaderPath.parent_path()) };
        }
        auto vsParticleRes = compiler.Compile(vsParticleDesc);
        if (!vsParticleRes.Success) {
            KITE_CORE_ERROR("RHIObjectPicker: ParticleMesh VS compile failed: {0}", vsParticleRes.ErrorMessage);
            return false;
        }
        m_ParticleMeshVertexShader = vsParticleRes.Bytecode;

        // Compile Pixel Shader
        RHI::RHIShaderCompileDesc psDesc = vsDesc;
        psDesc.EntryPoint = "PSMain";
        psDesc.Stage = RHI::RHIShaderStage::Fragment;

        auto psRes = compiler.Compile(psDesc);
        if (!psRes.Success) {
            KITE_CORE_ERROR("RHIObjectPicker: PS compile failed: {0}", psRes.ErrorMessage);
            return false;
        }
        m_PixelShader = psRes.Bytecode;

        return true;
    }

    bool RHIObjectPicker::CreatePipelineLayout(RHI::RHIDevice& device) {
        (void)device;
        // Root Constant (b0, space 0): 128-byte per-entity push constants
        nri::RootConstantDesc rootConst = {};
        rootConst.registerIndex = 0;
        rootConst.size = sizeof(RHIObjectIDPushConstants); // 128 bytes
        rootConst.shaderStages = nri::StageBits::ALL;

        // Root Descriptors: b1 (SkinnedDrawConstants), b11 (VFXDrawConstants)
        nri::RootDescriptorDesc rootCBVs[2] = {};
        rootCBVs[0].registerIndex = 1;
        rootCBVs[0].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBVs[0].shaderStages = nri::StageBits::VERTEX_SHADER;
        rootCBVs[1].registerIndex = 11;
        rootCBVs[1].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBVs[1].shaderStages = nri::StageBits::VERTEX_SHADER;

        // Root Sampler (s0, space 0): Albedo alpha-cutout sampler
        nri::RootSamplerDesc albedoSampler = {};
        albedoSampler.registerIndex = 0;
        albedoSampler.desc = RHI::RHISamplerDesc::Anisotropic16x().ToNRIDesc();
        albedoSampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorRangeDesc albedoRange = {};
        albedoRange.baseRegisterIndex = 0;
        albedoRange.descriptorNum = 1;
        albedoRange.descriptorType = nri::DescriptorType::TEXTURE;
        albedoRange.shaderStages = nri::StageBits::FRAGMENT_SHADER;

        nri::DescriptorRangeDesc skinPaletteRange = {};
        skinPaletteRange.baseRegisterIndex = 0;
        skinPaletteRange.descriptorNum = 3;
        skinPaletteRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        skinPaletteRange.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorRangeDesc vfxRange = {};
        vfxRange.baseRegisterIndex = 0;
        vfxRange.descriptorNum = 5;
        vfxRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        vfxRange.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorSetDesc sets[3] = {};
        sets[0].registerSpace = 1; // Set 0: t0, space1
        sets[0].ranges = &albedoRange;
        sets[0].rangeNum = 1;
        sets[1].registerSpace = 6; // Set 1: t0, space6
        sets[1].ranges = &skinPaletteRange;
        sets[1].rangeNum = 1;
        sets[2].registerSpace = 7; // Set 2: t0..t4, space7
        sets[2].ranges = &vfxRange;
        sets[2].rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc = {};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1;
        layoutDesc.rootDescriptors = rootCBVs;
        layoutDesc.rootDescriptorNum = 2;
        layoutDesc.rootSamplers = &albedoSampler;
        layoutDesc.rootSamplerNum = 1;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 3;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        return m_PipelineLayout.Init(layoutDesc);
    }

    bool RHIObjectPicker::EnsureVFXBuffers(uint32_t pCap, uint32_t iCap, uint32_t hCap, uint32_t dCap) {
        auto nextPow2 = [](uint32_t v, uint32_t minV) {
            uint32_t c = std::max(minV, 1u);
            while (c < v && c < (1u << 26)) c *= 2u;
            return std::max(c, v);
        };
        bool refreshed = false;
        if (pCap > m_VFXParticleCapacity || !m_VFXParticlesBuffer.IsValid()) {
            const uint32_t cap = nextPow2(pCap, 64u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::Structured(cap, sizeof(VFXRenderParticle), false, RHI::RHIMemoryLocation::HostUpload, "PickerVFX_P"))) return false;
            m_VFXParticlesBuffer = std::move(buf);
            m_VFXParticleCapacity = cap;
            refreshed = true;
        }
        if (iCap > m_VFXIndexCapacity || !m_VFXIndicesBuffer.IsValid()) {
            const uint32_t cap = nextPow2(iCap, 64u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::Structured(cap, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload, "PickerVFX_I"))) return false;
            m_VFXIndicesBuffer = std::move(buf);
            m_VFXIndexCapacity = cap;
            refreshed = true;
        }
        if (hCap > m_VFXHeaderCapacity || !m_VFXHeadersBuffer.IsValid()) {
            const uint32_t cap = nextPow2(hCap, 16u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::Structured(cap, sizeof(VFXEmitterHeader), false, RHI::RHIMemoryLocation::HostUpload, "PickerVFX_H"))) return false;
            m_VFXHeadersBuffer = std::move(buf);
            m_VFXHeaderCapacity = cap;
            refreshed = true;
        }
        if (dCap > m_VFXDrawSliceCapacity || !m_VFXDrawCBVBuffer.IsValid()) {
            const uint32_t cap = nextPow2(dCap, 16u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::DynamicConstantPool(cap, sizeof(VFXDrawConstants), RHI::RHIMemoryLocation::HostUpload, "PickerVFX_CB"))) return false;
            m_VFXDrawCBVBuffer = std::move(buf);
            m_VFXDrawSliceCapacity = cap;
        }
        if (refreshed && m_VFXSpace7Set) {
            if (!m_DescriptorPool.UpdateBufferRange(m_VFXSpace7Set, 0, 0, {
                    m_VFXParticlesBuffer.GetSRV(),
                    m_VFXIndicesBuffer.GetSRV(),
                    m_VFXDummyRibbonBuffer.GetSRV(),
                    m_VFXHeadersBuffer.GetSRV(),
                    m_VFXDummyCustomDataBuffer.GetSRV()})) {
                return false;
            }
        }
        return true;
    }

    bool RHIObjectPicker::CreateGraphicsPipeline(RHI::RHIDevice& device) {
        (void)device;
        auto& cache = RHI::RHIPipelineCache::Get();
        for (size_t cullIdx = 0; cullIdx < m_Pipelines.size(); ++cullIdx) {
            RHI::RHIGraphicsPipelineDesc gfxDesc;
            gfxDesc.Layout = &m_PipelineLayout;
            gfxDesc.Shaders = { m_VertexShader, m_PixelShader };
            gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
            gfxDesc.Rasterizer.CullMode = ToNRICullMode(cullIdx);
            gfxDesc.Rasterizer.FrontCounterClockwise = true;
            gfxDesc.DepthStencil.DepthTestEnable = true;
            gfxDesc.DepthStencil.DepthWriteEnable = true;
            gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
            gfxDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
            gfxDesc.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
            gfxDesc.ColorAttachmentFormats = { nri::Format::R32_UINT };
            gfxDesc.SampleCount = 1;
            gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();

            m_Pipelines[cullIdx] = cache.GetOrCreateGraphicsPipeline(gfxDesc);
            if (!m_Pipelines[cullIdx]) return false;

            gfxDesc.Shaders = { m_SkinnedVertexShader, m_PixelShader };
            gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
            m_SkinnedPipelines[cullIdx] = cache.GetOrCreateGraphicsPipeline(gfxDesc);
            if (!m_SkinnedPipelines[cullIdx]) return false;

            gfxDesc.Shaders = { m_ParticleMeshVertexShader, m_PixelShader };
            gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
            m_ParticleMeshPipelines[cullIdx] = cache.GetOrCreateGraphicsPipeline(gfxDesc);
            if (!m_ParticleMeshPipelines[cullIdx]) return false;
        }
        return true;
    }

    void RHIObjectPicker::Resize(uint32_t width, uint32_t height) {
        if (width == 0 || height == 0) return;
        if (m_PickingTexture && m_PickingTexture->GetWidth() == width && m_PickingTexture->GetHeight() == height) {
            return;
        }

        if (m_Device && m_Device->GetGraphicsQueue()) {
            m_Device->WaitIdle();
        }

        auto color = std::make_unique<RHI::RHITexture>();
        auto depth = std::make_unique<RHI::RHITexture>();
        if (!color->Init(RHI::RHITextureDesc::IntegerTarget2D(width, height, "RHIObjectPicker_Target")) ||
            !depth->Init(RHI::RHITextureDesc::DepthStencil2D(width, height, RHI::RHITextureFormat::D32_FLOAT, "RHIObjectPicker_Depth"))) return;
        m_PickingTexture = std::move(color);
        m_DepthTexture = std::move(depth);
        m_PickingTextureLayout = RHI::RHIResourceLayout::ShaderResource;

        m_Width = width;
        m_Height = height;
        m_HasRendered = false;
        m_LastPickEntries.clear();
        m_LastContext = {};
    }

    bool RHIObjectPicker::ReadbackPickingSlot(uint32_t x, uint32_t y, uint32_t& outSlot) const {
        if (!m_PickingTexture || !m_PickingTexture->IsValid()) return false;
        if (x >= m_Width || y >= m_Height) return false;

        outSlot = 0u;
        nri::TextureRegionDesc region = {};
        region.x = static_cast<uint16_t>(x);
        region.y = static_cast<uint16_t>(y);
        region.z = 0;
        region.width = 1;
        region.height = 1;
        region.depth = 1;

        nri::ReadbackTextureToHostMemoryDesc readbackDesc = {};
        readbackDesc.srcTexture = m_PickingTexture->GetNative();
        readbackDesc.srcRegion = region;
        readbackDesc.dstData = &outSlot;
        readbackDesc.dstRowPitch = sizeof(uint32_t);
        readbackDesc.dstSlicePitch = sizeof(uint32_t);

        nri::Queue* queue = m_Device ? m_Device->GetGraphicsQueue() : nullptr;
        if (!queue) return false;
        const nri::Result res = m_Device->GetNRICore().ReadbackTextureToHostMemory(*queue, &readbackDesc, 1);
        if (res != nri::Result::SUCCESS) {
            KITE_CORE_ERROR("RHIObjectPicker: NRI Readback failed with error code {0}", static_cast<uint32_t>(res));
            return false;
        }
        return true;
    }

    uint32_t RHIObjectPicker::ReadPixel(uint32_t x, uint32_t y) const {
        if (!m_Initialized || !m_HasRendered || !m_Device) return InvalidEntityID;
        if (m_Device->GetEpoch() != m_LastContext.DeviceEpoch) return InvalidEntityID;

        uint32_t pixelValue = 0u;
        if (!ReadbackPickingSlot(x, y, pixelValue)) return InvalidEntityID;
        if (pixelValue == 0u || pixelValue == InvalidEntityID || pixelValue > m_LastPickEntries.size()) {
            return InvalidEntityID;
        }
        return m_LastPickEntries[pixelValue - 1u].EntityID;
    }

    ObjectPickResult RHIObjectPicker::ReadPixelValidated(uint32_t x, uint32_t y,
                                                         const ObjectPickContext& expectedContext,
                                                         const RenderEntityUUIDTable* liveEntityUUIDs) const {
        ObjectPickResult result{};
        if (!m_Initialized || !m_HasRendered || !m_Device) return result;
        if (m_Device->GetEpoch() != m_LastContext.DeviceEpoch) return result;
        if (expectedContext.DeviceEpoch != 0 && expectedContext.DeviceEpoch != m_LastContext.DeviceEpoch) return result;
        if (expectedContext.Width != m_Width || expectedContext.Height != m_Height) return result;
        if (expectedContext.SceneInstanceID != m_LastContext.SceneInstanceID ||
            expectedContext.SceneLifetimeEpoch != m_LastContext.SceneLifetimeEpoch ||
            expectedContext.SceneRevision != m_LastContext.SceneRevision) {
            return result;
        }

        uint32_t pixelValue = 0u;
        if (!ReadbackPickingSlot(x, y, pixelValue)) return result;
        if (pixelValue == 0u || pixelValue == InvalidEntityID || pixelValue > m_LastPickEntries.size()) {
            return result;
        }

        const PickEntry& entry = m_LastPickEntries[pixelValue - 1u];
        if (liveEntityUUIDs) {
            const auto foundUuid = liveEntityUUIDs->Find(entry.EntityID);
            if (!foundUuid.has_value()) return result;
            if (entry.StableUUID != 0 && *foundUuid != entry.StableUUID) return result;
        }

        result.EntityID = entry.EntityID;
        result.StableUUID = entry.StableUUID;
        result.Valid = true;
        return result;
    }

    void RHIObjectPicker::MapDisplayToInternalPixel(uint32_t displayX, uint32_t displayY,
                                                    uint32_t displayWidth, uint32_t displayHeight,
                                                    uint32_t internalWidth, uint32_t internalHeight,
                                                    uint32_t& outInternalX, uint32_t& outInternalY) {
        if (displayWidth == 0u || displayHeight == 0u || internalWidth == 0u || internalHeight == 0u) {
            outInternalX = 0u;
            outInternalY = 0u;
            return;
        }
        const uint64_t scaledX = (static_cast<uint64_t>(std::min(displayX, displayWidth - 1u)) * internalWidth) / displayWidth;
        const uint64_t scaledY = (static_cast<uint64_t>(std::min(displayY, displayHeight - 1u)) * internalHeight) / displayHeight;
        outInternalX = static_cast<uint32_t>(std::min<uint64_t>(scaledX, internalWidth - 1u));
        outInternalY = static_cast<uint32_t>(std::min<uint64_t>(scaledY, internalHeight - 1u));
    }

    uint32_t RHIObjectPicker::Pick(const RenderWorld& world,
                                   const PerspectiveCamera& camera,
                                   uint32_t width, uint32_t height,
                                   uint32_t x, uint32_t y,
                                   MaterialTextureCache* textures,
                                   const LODPickSnapshot* lodSnapshot) {
        RenderPickingPass(world, camera, width, height, textures, lodSnapshot);
        return ReadPixel(x, y);
    }

    uint32_t RHIObjectPicker::PickScaled(const RenderWorld& world,
                                         const PerspectiveCamera& camera,
                                         uint32_t displayWidth, uint32_t displayHeight,
                                         uint32_t displayX, uint32_t displayY,
                                         float renderScale,
                                         MaterialTextureCache* textures,
                                         const LODPickSnapshot* lodSnapshot) {
        uint32_t internalWidth = displayWidth;
        uint32_t internalHeight = displayHeight;
        RHI::RHIViewTargets::ComputeInternalRenderExtent(displayWidth, displayHeight, renderScale, internalWidth, internalHeight);
        if (internalWidth == 0u || internalHeight == 0u) {
            return InvalidEntityID;
        }
        uint32_t ix = 0u, iy = 0u;
        MapDisplayToInternalPixel(displayX, displayY, displayWidth, displayHeight, internalWidth, internalHeight, ix, iy);
        RenderPickingPass(world, camera, internalWidth, internalHeight, textures, lodSnapshot);
        return ReadPixel(ix, iy);
    }

    ObjectPickResult RHIObjectPicker::PickDetailed(const RenderWorld& world,
                                                   const PerspectiveCamera& camera,
                                                   uint32_t width, uint32_t height,
                                                   uint32_t x, uint32_t y,
                                                   MaterialTextureCache* textures,
                                                   const LODPickSnapshot* lodSnapshot) {
        RenderPickingPass(world, camera, width, height, textures, lodSnapshot);
        ObjectPickContext expected{};
        expected.Width = width;
        expected.Height = height;
        expected.SceneInstanceID = world.SceneInstanceID;
        expected.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        expected.SceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
        expected.DeviceEpoch = m_Device ? m_Device->GetEpoch() : 0ull;
        return ReadPixelValidated(x, y, expected, &world.EntityToStableUUID);
    }

} // namespace Kite
