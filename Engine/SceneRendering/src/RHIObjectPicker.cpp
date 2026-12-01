#include <Kite/RHIObjectPicker.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/Log.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <algorithm>
#include <filesystem>
#include <span>
#include <unordered_set>

namespace Kite {
namespace {
    constexpr uint32_t kPickFlagCutout = 1u << 0;
    constexpr uint32_t kPickFlagHasAlbedoMap = 1u << 1;
    constexpr uint32_t kPickFlagAuthoredUVTransform = 1u << 2;

    size_t CullModeIndex(CullMode cull) {
        switch (cull) {
            case CullMode::Back: return 1u;
            case CullMode::Front: return 2u;
            case CullMode::None:
            default: return 0u;
        }
    }

    nri::CullMode ToNRICullMode(size_t index) {
        switch (index) {
            case 1u: return nri::CullMode::BACK;
            case 2u: return nri::CullMode::FRONT;
            case 0u:
            default: return nri::CullMode::NONE;
        }
    }

    struct PickDrawCmd {
        uint32_t PickSlot = 0;
        glm::mat4 WorldTransform{ 1.0f };
        std::shared_ptr<const RHI::RHIMeshView> Mesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> SkinnedMesh;
        uint32_t LODIndex = 0;
        uint32_t SubmeshIndex = 0;
        uint32_t SkinDrawCBOffset = 0;
        uint32_t VFXDrawCBOffset = 0;
        uint32_t ParticleCount = 1;
        size_t CullIdx = 0;
        uint32_t Flags = 0;
        float AlphaCutoff = 0.5f;
        float BaseAlpha = 1.0f;
        glm::vec4 UVScaleOffset{ 1.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 TileOffset{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 LODDitherParams{ 0.0f };
        nri::DescriptorSet* AlbedoSet = nullptr;
        bool IsSkinned = false;
        bool IsParticleMesh = false;
    };
} // namespace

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

        m_Initialized = true;
        KITE_CORE_INFO("RHIObjectPicker: Successfully initialized RenderWorld GPU Object ID picking pipeline (R32_UINT, skinned + cutout).");
        return true;
    }

    void RHIObjectPicker::Shutdown() {
        if (m_Device && m_Device->GetGraphicsQueue()) {
            m_Device->WaitIdle();
        }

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
        m_BoundSkinningPaletteSRV = {};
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
        skinPaletteRange.descriptorNum = 1;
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
            gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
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

    void RHIObjectPicker::RenderPickingPass(const RenderWorld& world,
                                            const PerspectiveCamera& camera,
                                            uint32_t width, uint32_t height,
                                            MaterialTextureCache* textures,
                                            const LODPickSnapshot* lodSnapshot) {
        m_HasRendered = false;
        m_LastPickEntries.clear();
        m_LastContext = {};
        m_LastDrawCallCount = 0;
        m_LastRenderedEntityCount = 0;

        if (!m_Initialized || !m_Pipelines[0] || !m_SkinnedPipelines[0] || !m_ParticleMeshPipelines[0] || !m_DescriptorPool.IsValid() || !m_Device) return;
        if (width == 0 || height == 0) return;

        Resize(width, height);
        if (m_Width != width || m_Height != height) return;
        if (!m_PickingTexture || !m_PickingTexture->IsValid()) return;
        if (!m_DepthTexture || !m_DepthTexture->IsValid()) return;

        std::vector<std::shared_ptr<const RHI::RHITexture>> keepAliveTextures;
        std::vector<nri::Texture*> albedoTransitions;
        std::unordered_set<const nri::Texture*> seenAlbedoTransitions;
        std::unordered_map<uint64_t, nri::DescriptorSet*> frameAlbedoSets;
        size_t nextAlbedoSlot = 0;

        auto packHandleKey = [](const RHI::RHIResourceHandle& handle) -> uint64_t {
            return (static_cast<uint64_t>(handle.Epoch & 0xFFFFu) << 48u) ^
                   (static_cast<uint64_t>(handle.Slot & 0xFFFFFFu) << 24u) ^
                   static_cast<uint64_t>(handle.Generation);
        };

        auto resolveMaterialPickState = [&](const RenderMaterialData& matData,
                                            size_t& outCullIdx,
                                            uint32_t& outFlags,
                                            float& outAlphaCutoff,
                                            float& outBaseAlpha,
                                            glm::vec4& outUVScaleOffset,
                                            glm::vec4& outTileOffset,
                                            nri::DescriptorSet*& outAlbedoSet) {
            outCullIdx = CullModeIndex(CullMode::None);
            outFlags = 0u;
            outAlphaCutoff = 0.5f;
            outBaseAlpha = 1.0f;
            outUVScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
            outTileOffset = glm::vec4(matData.TileScale.x, 0.0f, 0.0f, 0.0f);
            outAlbedoSet = m_DefaultAlbedoSet;

            const ResolvedSurface surface = MaterialResolver::Resolve(matData);
            if (!surface.Valid) return;

            outCullIdx = CullModeIndex(surface.Cull);
            outBaseAlpha = surface.BaseColor.a;
            if (surface.AuthoredMaterial) {
                outFlags |= kPickFlagAuthoredUVTransform;
                outUVScaleOffset = glm::vec4(surface.UVScale, surface.UVOffset);
            }
            if (surface.Surface != SurfaceType::Cutout) {
                return;
            }

            outFlags |= kPickFlagCutout;
            outAlphaCutoff = surface.AlphaCutoff;
            if ((surface.TextureFlags & 1u) == 0u) {
                return;
            }

            std::shared_ptr<const RHI::RHITexture> albedo = surface.Textures[0].Native;
            if (!albedo && textures && !surface.Textures[0].Path.empty()) {
                albedo = textures->Get(surface.Textures[0].Path, true);
            }
            if (!albedo || !albedo->IsValid() || !albedo->GetSRV()) {
                return;
            }

            const RHI::RHIResourceHandle handle = albedo->GetHandle();
            const uint64_t key = packHandleKey(handle);
            nri::DescriptorSet* resolvedSet = nullptr;
            if (const auto found = frameAlbedoSets.find(key); found != frameAlbedoSets.end()) {
                resolvedSet = found->second;
            } else {
                const size_t slotIdx = nextAlbedoSlot++;
                if (slotIdx >= m_AlbedoSlots.size()) {
                    nri::DescriptorSet* allocSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
                    if (!allocSet) {
                        nextAlbedoSlot--;
                        return;
                    }
                    m_AlbedoSlots.push_back({ {}, allocSet });
                }
                auto& slot = m_AlbedoSlots[slotIdx];
                if (slot.BoundSRV != handle) {
                    if (!m_DescriptorPool.UpdateTexture(slot.Set, 0, 0, albedo->GetSRV())) {
                        return;
                    }
                    slot.BoundSRV = handle;
                }
                resolvedSet = slot.Set;
                frameAlbedoSets.emplace(key, resolvedSet);
            }

            if (resolvedSet) {
                outFlags |= kPickFlagHasAlbedoMap;
                outAlbedoSet = resolvedSet;
                if (seenAlbedoTransitions.insert(albedo->GetNative()).second) {
                    albedoTransitions.push_back(albedo->GetNative());
                }
                keepAliveTextures.push_back(std::move(albedo));
            }
        };

        std::vector<PickDrawCmd> drawCommands;
        drawCommands.reserve(world.Meshes.size() + world.Skins.size() * 2u);

        const LODSelectionPolicy defaultLODPolicy{};
        const glm::mat4 cameraView = camera.GetViewMatrix();
        const glm::mat4 cameraProjZO = camera.GetProjectionMatrixZO();
        const float cameraNearClip = camera.GetNearClip();

        for (const auto& meshInst : world.Meshes) {
            if (!meshInst.NativeView || !meshInst.NativeView->IsValid()) continue;
            m_LastPickEntries.push_back({ meshInst.EntityID, meshInst.StableUUID });
            const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());

            uint32_t primaryLOD = 0u;
            std::optional<uint32_t> outgoingLOD;
            glm::vec4 incomingDither(0.0f);
            glm::vec4 outgoingDither(0.0f);
            const uint32_t lodCount = meshInst.NativeView->GetLODCount();
            if (lodCount > 1u) {
                if (lodSnapshot) {
                    const TemporalObjectKey objKey = MakeTemporalObjectKey(meshInst.EntityID, meshInst.StableUUID);
                    if (const auto it = lodSnapshot->Objects.find(objKey); it != lodSnapshot->Objects.end()) {
                        const LODSelectionResult& sel = it->second;
                        primaryLOD = std::min(sel.PrimaryLOD, lodCount - 1u);
                        if (sel.IsTransitioning && lodSnapshot->TemporalDitherEnabled && sel.OutgoingLOD < lodCount) {
                            outgoingLOD = sel.OutgoingLOD;
                            const float seedF = static_cast<float>(sel.TransitionSeed & 255u);
                            incomingDither = glm::vec4(1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                            outgoingDither = glm::vec4(-1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                        }
                    }
                } else {
                    const auto& slices = meshInst.NativeView->GetLODSlices();
                    const uint32_t count = static_cast<uint32_t>(std::min<size_t>(slices.size(), kMaxDiscreteLODLevels));
                    std::array<LODLevelMetrics, kMaxDiscreteLODLevels> metrics{};
                    for (uint32_t li = 0u; li < count; ++li) {
                        metrics[li] = { slices[li].IndexCount, slices[li].RelativeError, slices[li].ObjectSpaceError };
                    }
                    const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                        meshInst.NativeView->GetBoundingMin(), meshInst.NativeView->GetBoundingMax(), meshInst.WorldTransform);
                    const LODCoverageMetrics coverage = ComputeProjectedLODCoverage(
                        sphere, cameraView, cameraProjZO, cameraNearClip, width, height, defaultLODPolicy);
                    primaryLOD = SelectLODTargetWithHysteresis(
                        coverage, sphere, std::span<const LODLevelMetrics>(metrics.data(), count),
                        cameraProjZO, height, std::nullopt, defaultLODPolicy);
                }
            }

            PickDrawCmd cmd;
            cmd.PickSlot = pickSlot;
            cmd.WorldTransform = meshInst.WorldTransform;
            cmd.Mesh = meshInst.NativeView;
            cmd.LODIndex = primaryLOD;
            cmd.LODDitherParams = incomingDither;
            cmd.IsSkinned = false;
            resolveMaterialPickState(meshInst.Material, cmd.CullIdx, cmd.Flags, cmd.AlphaCutoff, cmd.BaseAlpha,
                                     cmd.UVScaleOffset, cmd.TileOffset, cmd.AlbedoSet);
            if (outgoingLOD.has_value()) {
                PickDrawCmd companion = cmd;
                companion.LODIndex = *outgoingLOD;
                companion.LODDitherParams = outgoingDither;
                drawCommands.push_back(std::move(cmd));
                drawCommands.push_back(std::move(companion));
            } else {
                drawCommands.push_back(std::move(cmd));
            }
            ++m_LastRenderedEntityCount;
        }

        bool hasSkinnedDraws = false;
        std::vector<size_t> visibleSkinIndices;
        visibleSkinIndices.reserve(world.Skins.size());
        for (size_t skinIdx = 0; skinIdx < world.Skins.size(); ++skinIdx) {
            const auto& skin = world.Skins[skinIdx];
            if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid() || skin.CurrPalette.empty()) continue;
            visibleSkinIndices.push_back(skinIdx);
        }

        bool skinningPoolBegan = false;
        nri::Descriptor* activeSkinDrawCBV = nullptr;
        if (!visibleSkinIndices.empty()) {
            if (!m_SkinningPalettePool.IsValid() || !m_SkinningPalettePool.BeginFrame()) {
                return;
            }
            skinningPoolBegan = true;

            for (const size_t skinIdx : visibleSkinIndices) {
                const auto& skin = world.Skins[skinIdx];
                static_assert(sizeof(RenderPackedBoneMatrix3x4) == sizeof(glm::vec4) * 3u);
                const std::span<const glm::vec4> currRows(
                    &skin.CurrPalette[0].Row0, skin.CurrPalette.size() * 3u);
                const auto alloc = m_SkinningPalettePool.AppendActorPalette(
                    currRows, {}, static_cast<uint32_t>(skin.CurrPalette.size()), false, nullptr);
                if (!alloc.Valid) continue;

                m_LastPickEntries.push_back({ skin.EntityID, skin.StableUUID });
                const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());
                ++m_LastRenderedEntityCount;
                hasSkinnedDraws = true;

                std::shared_ptr<const RHI::RHISkinnedMeshView> primarySkinView = skin.NativeView;
                std::shared_ptr<const RHI::RHISkinnedMeshView> outgoingSkinView;
                glm::vec4 incomingDither(0.0f);
                glm::vec4 outgoingDither(0.0f);

                if (!skin.LockSelectedLOD && skin.LODEntries.size() > 1u) {
                    if (lodSnapshot) {
                        const TemporalObjectKey objKey = MakeTemporalObjectKey(skin.EntityID, skin.StableUUID);
                        if (const auto it = lodSnapshot->Objects.find(objKey); it != lodSnapshot->Objects.end()) {
                            const LODSelectionResult& sel = it->second;
                            if (sel.PrimaryLOD < skin.LODEntries.size() &&
                                skin.LODEntries[sel.PrimaryLOD].NativeView &&
                                skin.LODEntries[sel.PrimaryLOD].NativeView->IsValid()) {
                                primarySkinView = skin.LODEntries[sel.PrimaryLOD].NativeView;
                            }
                            if (sel.IsTransitioning && lodSnapshot->TemporalDitherEnabled &&
                                sel.OutgoingLOD < skin.LODEntries.size() &&
                                skin.LODEntries[sel.OutgoingLOD].NativeView &&
                                skin.LODEntries[sel.OutgoingLOD].NativeView->IsValid()) {
                                outgoingSkinView = skin.LODEntries[sel.OutgoingLOD].NativeView;
                                const float seedF = static_cast<float>(sel.TransitionSeed & 255u);
                                incomingDither = glm::vec4(1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                                outgoingDither = glm::vec4(-1.0f, sel.TransitionProgress, seedF, lodSnapshot->TemporalPhase);
                            }
                        }
                    } else {
                        const uint32_t count = static_cast<uint32_t>(std::min<size_t>(skin.LODEntries.size(), kMaxDiscreteLODLevels));
                        std::array<LODLevelMetrics, kMaxDiscreteLODLevels> metrics{};
                        for (uint32_t li = 0u; li < count; ++li) {
                            const auto& entry = skin.LODEntries[li];
                            metrics[li] = {
                                (entry.NativeView && entry.NativeView->IsValid()) ? entry.NativeView->GetIndexCount() : 0u,
                                entry.RelativeError,
                                entry.ObjectSpaceError
                            };
                        }
                        const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                            primarySkinView->GetBoundingMin(), primarySkinView->GetBoundingMax(), skin.WorldTransform);
                        const LODCoverageMetrics coverage = ComputeProjectedLODCoverage(
                            sphere, cameraView, cameraProjZO, cameraNearClip, width, height, defaultLODPolicy);
                        const uint32_t selectedLOD = SelectLODTargetWithHysteresis(
                            coverage, sphere, std::span<const LODLevelMetrics>(metrics.data(), count),
                            cameraProjZO, height, std::nullopt, defaultLODPolicy);
                        if (selectedLOD < skin.LODEntries.size() &&
                            skin.LODEntries[selectedLOD].NativeView &&
                            skin.LODEntries[selectedLOD].NativeView->IsValid()) {
                            primarySkinView = skin.LODEntries[selectedLOD].NativeView;
                        }
                    }
                }

                RenderMaterialData fallbackMat{};
                if (!skin.SubmeshMaterials.empty()) fallbackMat = skin.SubmeshMaterials[0];
                else fallbackMat.AlbedoColor = skin.Color;

                auto emitSkinView = [&](const std::shared_ptr<const RHI::RHISkinnedMeshView>& viewPtr, const glm::vec4& ditherParams) {
                    if (!viewPtr || !viewPtr->IsValid()) return;
                    const size_t submeshCount = std::max<size_t>(1, viewPtr->GetSubmeshCount());
                    for (size_t subIdx = 0; subIdx < submeshCount; ++subIdx) {
                        const RenderMaterialData& subMat = (subIdx < skin.SubmeshMaterials.size())
                            ? skin.SubmeshMaterials[subIdx]
                            : fallbackMat;

                        PickDrawCmd cmd;
                        cmd.PickSlot = pickSlot;
                        cmd.WorldTransform = skin.WorldTransform;
                        cmd.SkinnedMesh = viewPtr;
                        cmd.SubmeshIndex = static_cast<uint32_t>(subIdx);
                        cmd.SkinDrawCBOffset = alloc.DrawCBOffsetBytes;
                        cmd.LODDitherParams = ditherParams;
                        cmd.IsSkinned = true;
                        resolveMaterialPickState(subMat, cmd.CullIdx, cmd.Flags, cmd.AlphaCutoff, cmd.BaseAlpha,
                                                 cmd.UVScaleOffset, cmd.TileOffset, cmd.AlbedoSet);
                        drawCommands.push_back(std::move(cmd));
                    }
                };
                emitSkinView(primarySkinView, incomingDither);
                if (outgoingSkinView) {
                    emitSkinView(outgoingSkinView, outgoingDither);
                }
            }

            if (hasSkinnedDraws) {
                if (!m_SkinningPalettePool.FlushToGPU()) {
                    m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                    return;
                }
                nri::Descriptor* paletteSRV = m_SkinningPalettePool.GetActivePaletteSRV();
                activeSkinDrawCBV = m_SkinningPalettePool.GetActiveDrawConstantsCBV();
                if (!paletteSRV || !activeSkinDrawCBV) {
                    m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                    return;
                }
                const auto srvHandle = m_Device->GetResources().AcquireNative(paletteSRV).GetHandle();
                if (m_BoundSkinningPaletteSRV != srvHandle) {
                    if (!m_DescriptorPool.UpdateStructuredBuffer(m_SkinningPaletteSet, 0, 0, paletteSRV)) {
                        m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                        return;
                    }
                    m_BoundSkinningPaletteSRV = srvHandle;
                }
            } else {
                m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                skinningPoolBegan = false;
            }
        }

        bool hasParticleMeshDraws = false;
        if (world.VFX.HasOpaqueMeshes()) {
            std::vector<VFXRenderParticle> vfxParticles;
            std::vector<uint32_t> vfxIndices;
            std::vector<VFXEmitterHeader> vfxHeaders;
            std::vector<VFXDrawConstants> vfxDrawCBs;
            uint32_t pCursor = 0, iCursor = 0, hCursor = 0;

            for (const auto& batch : world.VFX.Batches) {
                if (!batch.IsOpaqueOrCutoutMesh || batch.GeometryMode != VFXGeometryMode::Mesh ||
                    batch.ParticleCount == 0 || !batch.MeshView || !batch.MeshView->IsValid() ||
                    batch.HeaderIndex >= world.VFX.EmitterHeaders.size() ||
                    batch.ParticleOffset + batch.ParticleCount > world.VFX.Particles.size()) {
                    continue;
                }
                m_LastPickEntries.push_back({ batch.EntityID, UUID(batch.EntityUUID) });
                const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());
                ++m_LastRenderedEntityCount;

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

                PickDrawCmd cmd;
                cmd.PickSlot = pickSlot;
                cmd.WorldTransform = glm::mat4(1.0f);
                cmd.Mesh = batch.MeshView;
                cmd.IsParticleMesh = true;
                cmd.ParticleCount = batch.ParticleCount;
                cmd.VFXDrawCBOffset = drawIdx * static_cast<uint32_t>(sizeof(VFXDrawConstants));
                cmd.CullIdx = CullModeIndex(CullMode::None);
                cmd.BaseAlpha = batch.Material.BaseColor.a;
                cmd.UVScaleOffset = glm::vec4(batch.Material.UVScale, batch.Material.UVOffset);
                cmd.Flags |= kPickFlagAuthoredUVTransform;
                cmd.AlbedoSet = m_DefaultAlbedoSet;
                if (batch.Material.AlphaCutoff > 0.0f) {
                    cmd.Flags |= kPickFlagCutout;
                    cmd.AlphaCutoff = batch.Material.AlphaCutoff;
                    if (batch.Material.UseTexture && textures && !batch.Material.TexturePath.empty()) {
                        if (auto albedo = textures->Get(batch.Material.TexturePath, true);
                            albedo && albedo->IsValid() && albedo->GetSRV()) {
                            const size_t slotIdx = nextAlbedoSlot++;
                            if (slotIdx >= m_AlbedoSlots.size()) {
                                if (nri::DescriptorSet* allocSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0)) {
                                    m_AlbedoSlots.push_back({ {}, allocSet });
                                }
                            }
                            if (slotIdx < m_AlbedoSlots.size()) {
                                auto& slot = m_AlbedoSlots[slotIdx];
                                const auto handle = albedo->GetHandle();
                                if (slot.BoundSRV != handle) {
                                    if (m_DescriptorPool.UpdateTexture(slot.Set, 0, 0, albedo->GetSRV())) {
                                        slot.BoundSRV = handle;
                                    }
                                }
                                cmd.AlbedoSet = slot.Set;
                                cmd.Flags |= kPickFlagHasAlbedoMap;
                                if (seenAlbedoTransitions.insert(albedo->GetNative()).second) {
                                    albedoTransitions.push_back(albedo->GetNative());
                                }
                                keepAliveTextures.push_back(std::move(albedo));
                            }
                        }
                    }
                }
                drawCommands.push_back(std::move(cmd));
                hasParticleMeshDraws = true;
            }

            if (hasParticleMeshDraws) {
                if (!EnsureVFXBuffers(static_cast<uint32_t>(vfxParticles.size()),
                        static_cast<uint32_t>(vfxIndices.size()),
                        static_cast<uint32_t>(vfxHeaders.size()),
                        static_cast<uint32_t>(vfxDrawCBs.size())) ||
                    !m_VFXParticlesBuffer.UpdateData(vfxParticles.data(), vfxParticles.size() * sizeof(VFXRenderParticle)) ||
                    !m_VFXIndicesBuffer.UpdateData(vfxIndices.data(), vfxIndices.size() * sizeof(uint32_t)) ||
                    !m_VFXHeadersBuffer.UpdateData(vfxHeaders.data(), vfxHeaders.size() * sizeof(VFXEmitterHeader)) ||
                    !m_VFXDrawCBVBuffer.UpdateData(vfxDrawCBs.data(), vfxDrawCBs.size() * sizeof(VFXDrawConstants))) {
                    if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
                    return;
                }
            }
        }

        if (!m_CommandBuffer.Begin()) {
            if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
            return;
        }

        // Transition picking color/depth targets and sampled cutout albedo textures cleanly before BeginRendering
        for (nri::Texture* albedoNative : albedoTransitions) {
            m_CommandBuffer.TransitionTexture(albedoNative, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
        }
        m_CommandBuffer.TransitionTexture(m_PickingTexture->GetNative(),
            m_PickingTextureLayout, RHI::RHIResourceLayout::ColorAttachment);
        m_CommandBuffer.TransitionTexture(m_DepthTexture->GetNative(),
            RHI::RHIResourceLayout::DepthStencilRead,
            RHI::RHIResourceLayout::DepthStencilWrite);

        nri::AttachmentDesc colorAttachment = {};
        colorAttachment.descriptor = m_PickingTexture->GetRTV();
        colorAttachment.loadOp = nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        colorAttachment.clearValue.color.ui = { 0u, 0u, 0u, 0u };

        nri::AttachmentDesc depthAttachment = {};
        depthAttachment.descriptor = m_DepthTexture->GetDSV();
        depthAttachment.loadOp = nri::LoadOp::CLEAR;
        depthAttachment.storeOp = nri::StoreOp::STORE;
        depthAttachment.clearValue.depthStencil.depth = 1.0f;
        depthAttachment.clearValue.depthStencil.stencil = 0;

        nri::RenderingDesc renderingDesc = {};
        renderingDesc.colors = &colorAttachment;
        renderingDesc.colorNum = 1;
        renderingDesc.depth = depthAttachment;

        m_CommandBuffer.BeginRendering(renderingDesc);

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
        m_CommandBuffer.SetViewport(vp);

        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(width), static_cast<nri::Dim_t>(height) };
        m_CommandBuffer.SetScissors(&scissor, 1);

        m_CommandBuffer.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        m_DescriptorPool.Bind(m_CommandBuffer.GetNative());
        if (hasSkinnedDraws && m_SkinningPaletteSet) {
            RHI::RHIDescriptorPool::BindDescriptorSet(m_CommandBuffer.GetNative(), 1, m_SkinningPaletteSet);
        }
        if (hasParticleMeshDraws && m_VFXSpace7Set) {
            RHI::RHIDescriptorPool::BindDescriptorSet(m_CommandBuffer.GetNative(), 2, m_VFXSpace7Set);
        }

        const glm::mat4 vpZO = camera.GetViewProjectionMatrixZO();
        nri::Pipeline* boundPipeline = nullptr;
        nri::DescriptorSet* boundAlbedoSet = nullptr;
        uint32_t boundSkinCBOffset = UINT32_MAX;
        uint32_t boundVFXCBOffset = UINT32_MAX;
        const RHI::RHIMeshView* boundMesh = nullptr;
        const RHI::RHISkinnedMeshView* boundSkinnedMesh = nullptr;

        for (const auto& cmd : drawCommands) {
            nri::Pipeline* targetPipeline = cmd.IsSkinned
                ? m_SkinnedPipelines[cmd.CullIdx]
                : (cmd.IsParticleMesh ? m_ParticleMeshPipelines[cmd.CullIdx] : m_Pipelines[cmd.CullIdx]);
            if (!targetPipeline) continue;
            if (boundPipeline != targetPipeline) {
                m_CommandBuffer.SetPipeline(targetPipeline);
                boundPipeline = targetPipeline;
            }
            if (cmd.AlbedoSet && boundAlbedoSet != cmd.AlbedoSet) {
                RHI::RHIDescriptorPool::BindDescriptorSet(m_CommandBuffer.GetNative(), 0, cmd.AlbedoSet);
                boundAlbedoSet = cmd.AlbedoSet;
            }

            RHIObjectIDPushConstants pushConsts;
            pushConsts.ModelViewProjection = cmd.IsParticleMesh ? vpZO : (vpZO * cmd.WorldTransform);
            pushConsts.EntityID = cmd.PickSlot;
            pushConsts.Flags = cmd.Flags;
            pushConsts.AlphaCutoff = cmd.AlphaCutoff;
            pushConsts.BaseAlpha = cmd.BaseAlpha;
            pushConsts.UVScaleOffset = cmd.UVScaleOffset;
            pushConsts.TileOffset = cmd.TileOffset;
            pushConsts.Reserved = cmd.LODDitherParams;
            m_CommandBuffer.SetRootConstants(0, &pushConsts, sizeof(pushConsts));

            if (cmd.IsSkinned) {
                if (!activeSkinDrawCBV) continue;
                if (boundSkinCBOffset != cmd.SkinDrawCBOffset) {
                    m_CommandBuffer.SetRootDescriptor(0, activeSkinDrawCBV, cmd.SkinDrawCBOffset);
                    boundSkinCBOffset = cmd.SkinDrawCBOffset;
                }
                if (boundSkinnedMesh != cmd.SkinnedMesh.get()) {
                    cmd.SkinnedMesh->Bind(m_CommandBuffer);
                    boundSkinnedMesh = cmd.SkinnedMesh.get();
                    boundMesh = nullptr;
                }
                cmd.SkinnedMesh->DrawSubmesh(m_CommandBuffer, cmd.SubmeshIndex, 1u);
                ++m_LastDrawCallCount;
            } else if (cmd.IsParticleMesh) {
                if (boundVFXCBOffset != cmd.VFXDrawCBOffset) {
                    m_CommandBuffer.SetRootDescriptor(1, m_VFXDrawCBVBuffer.GetCBV(), cmd.VFXDrawCBOffset);
                    boundVFXCBOffset = cmd.VFXDrawCBOffset;
                }
                if (boundMesh != cmd.Mesh.get()) {
                    cmd.Mesh->Bind(m_CommandBuffer);
                    boundMesh = cmd.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                cmd.Mesh->Draw(m_CommandBuffer, cmd.ParticleCount);
                ++m_LastDrawCallCount;
            } else {
                if (boundMesh != cmd.Mesh.get()) {
                    cmd.Mesh->Bind(m_CommandBuffer);
                    boundMesh = cmd.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                cmd.Mesh->DrawLOD(m_CommandBuffer, cmd.LODIndex);
                m_LastDrawCallCount += static_cast<uint32_t>(cmd.Mesh->GetSubmeshCount());
            }
        }

        m_CommandBuffer.EndRendering();

        // NRI host-image readback requires GENERAL/HOST_READ on every backend.
        RHI::RHIBarrierGroup hostRead;
        hostRead.AddTexture(RHI::RHITextureBarrier(m_PickingTexture->GetNative(),
            RHI::RHIResourceLayout::ColorAttachment, RHI::RHIResourceLayout::General,
            RHI::RHIAccess::ColorAttachment, RHI::RHIAccess::HostRead,
            RHI::RHIPipelineStage::ColorAttachment, RHI::RHIPipelineStage::Host));
        m_CommandBuffer.PipelineBarrier(hostRead);
        m_CommandBuffer.TransitionTexture(m_DepthTexture->GetNative(),
            RHI::RHIResourceLayout::DepthStencilWrite, RHI::RHIResourceLayout::DepthStencilRead);

        if (!m_CommandBuffer.End()) {
            if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
            return;
        }
        auto* queue = m_Device->GetGraphicsQueue();
        if (!m_CommandBuffer.Submit(queue) || !m_Device->WaitIdle()) {
            if (skinningPoolBegan) m_SkinningPalettePool.EndFrame(RHI::RHICompletionToken{});
            return;
        }
        if (skinningPoolBegan) {
            m_SkinningPalettePool.EndFrame(m_Device->GetLastSubmittedToken());
        }

        if (!m_CommandBuffer.Reset()) return;

        m_PickingTextureLayout = RHI::RHIResourceLayout::General;
        m_LastContext.Width = width;
        m_LastContext.Height = height;
        m_LastContext.SceneInstanceID = world.SceneInstanceID;
        m_LastContext.SceneLifetimeEpoch = world.SceneLifetimeEpoch;
        m_LastContext.SceneRevision = world.ViewSceneRevision.value_or(world.SceneRevision);
        m_LastContext.DeviceEpoch = m_Device->GetEpoch();
        m_HasRendered = true;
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
                                                         const std::unordered_map<uint32_t, UUID>* liveEntityUUIDs) const {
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
            const auto it = liveEntityUUIDs->find(entry.EntityID);
            if (it == liveEntityUUIDs->end()) return result;
            if (entry.StableUUID != 0 && it->second != entry.StableUUID) return result;
        }

        result.EntityID = entry.EntityID;
        result.StableUUID = entry.StableUUID;
        result.Valid = true;
        return result;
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

}
