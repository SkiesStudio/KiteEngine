#include <Axle/RHIObjectPicker.hpp>
#include <Axle/MaterialTextureCache.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/ResolvedSurface.hpp>
#include <Axle/Log.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/RHI/RHIBarrier.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHISkinnedMesh.hpp>
#include <algorithm>
#include <filesystem>
#include <span>
#include <unordered_set>

namespace Axle {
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
        uint32_t SubmeshIndex = 0;
        uint32_t SkinDrawCBOffset = 0;
        size_t CullIdx = 0;
        uint32_t Flags = 0;
        float AlphaCutoff = 0.5f;
        float BaseAlpha = 1.0f;
        glm::vec4 UVScaleOffset{ 1.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 TileOffset{ 1.0f, 0.0f, 0.0f, 0.0f };
        nri::DescriptorSet* AlbedoSet = nullptr;
        bool IsSkinned = false;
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
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to initialize command buffer!");
            Shutdown();
            return false;
        }

        if (!CompileShaders(device)) {
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to compile picking shaders!");
            Shutdown();
            return false;
        }

        if (!CreatePipelineLayout(device)) {
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to create pipeline layout!");
            Shutdown();
            return false;
        }

        if (!CreateGraphicsPipeline(device)) {
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to create graphics pipeline!");
            Shutdown();
            return false;
        }

        RHI::RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 2048;
        poolDesc.MaxTextures = 2048;
        poolDesc.MaxStructuredBuffers = 16;
        poolDesc.MaxSamplers = 0;
        if (!m_DescriptorPool.Init(poolDesc)) {
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to create picking descriptor pool!");
            Shutdown();
            return false;
        }

        m_DefaultAlbedoSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0);
        m_SkinningPaletteSet = m_DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1);
        const auto defaultWhite = RHI::RHIMaterial::GetDefaultWhiteTexture();
        if (!m_DefaultAlbedoSet || !m_SkinningPaletteSet || !defaultWhite || !defaultWhite->GetSRV() ||
            !m_DescriptorPool.UpdateTexture(m_DefaultAlbedoSet, 0, 0, defaultWhite->GetSRV())) {
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to initialize picking descriptor sets!");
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
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to initialize skinning palette pool!");
            Shutdown();
            return false;
        }

        m_Initialized = true;
        AXLE_CORE_INFO("RHIObjectPicker: Successfully initialized RenderWorld GPU Object ID picking pipeline (R32_UINT, skinned + cutout).");
        return true;
    }

    void RHIObjectPicker::Shutdown() {
        if (m_Device && m_Device->GetGraphicsQueue()) {
            m_Device->WaitIdle();
        }

        m_SkinningPalettePool.Shutdown();
        m_DescriptorPool.Shutdown();
        m_DefaultAlbedoSet = nullptr;
        m_SkinningPaletteSet = nullptr;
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
        m_PixelShader = {};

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
        if (!compiler.IsInitialized()) {
            compiler.Init();
        }

        std::string shaderSource;
        auto shaderPath = FileSystem::ResolveAssetPath("shaders/ObjectID.hlsl");
        if (!FileSystem::Exists(shaderPath)) {
            shaderPath = std::filesystem::current_path() / "Engine" / "Resources" / "Shaders" / "ObjectID.hlsl";
        }
        if (!FileSystem::Exists(shaderPath)) {
            shaderPath = "Engine/Resources/Shaders/ObjectID.hlsl";
        }

        if (FileSystem::Exists(shaderPath)) shaderSource = FileSystem::ReadTextFile(shaderPath);

        if (shaderSource.empty()) {
            AXLE_CORE_ERROR("RHIObjectPicker: Failed to locate ObjectID.hlsl at '{0}'", PathToUtf8(shaderPath));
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

        auto vsRes = compiler.Compile(vsDesc);
        if (!vsRes.Success) {
            AXLE_CORE_ERROR("RHIObjectPicker: VS compile failed: {0}", vsRes.ErrorMessage);
            return false;
        }
        m_VertexShader = vsRes.Bytecode;

        // Compile Skinned Vertex Shader
        RHI::RHIShaderCompileDesc vsSkinnedDesc = vsDesc;
        vsSkinnedDesc.EntryPoint = "VSMainSkinned";
        vsSkinnedDesc.Macros = { { "AXLE_SKINNED_VERTEX", "1" } };
        if (shaderPath.has_parent_path()) {
            vsSkinnedDesc.IncludeDirs = { PathToUtf8(shaderPath.parent_path()) };
        }
        auto vsSkinnedRes = compiler.Compile(vsSkinnedDesc);
        if (!vsSkinnedRes.Success) {
            AXLE_CORE_ERROR("RHIObjectPicker: Skinned VS compile failed: {0}", vsSkinnedRes.ErrorMessage);
            return false;
        }
        m_SkinnedVertexShader = vsSkinnedRes.Bytecode;

        // Compile Pixel Shader
        RHI::RHIShaderCompileDesc psDesc = vsDesc;
        psDesc.EntryPoint = "PSMain";
        psDesc.Stage = RHI::RHIShaderStage::Fragment;

        auto psRes = compiler.Compile(psDesc);
        if (!psRes.Success) {
            AXLE_CORE_ERROR("RHIObjectPicker: PS compile failed: {0}", psRes.ErrorMessage);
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

        // Root Descriptor (b1, space 0): SkinnedDrawConstants dynamic root CBV
        nri::RootDescriptorDesc skinRootCBV = {};
        skinRootCBV.registerIndex = 1;
        skinRootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        skinRootCBV.shaderStages = nri::StageBits::VERTEX_SHADER;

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

        nri::DescriptorSetDesc sets[2] = {};
        sets[0].registerSpace = 1; // Set 0: t0, space1
        sets[0].ranges = &albedoRange;
        sets[0].rangeNum = 1;
        sets[1].registerSpace = 6; // Set 1: t0, space6
        sets[1].ranges = &skinPaletteRange;
        sets[1].rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc = {};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1;
        layoutDesc.rootDescriptors = &skinRootCBV;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.rootSamplers = &albedoSampler;
        layoutDesc.rootSamplerNum = 1;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 2;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        return m_PipelineLayout.Init(layoutDesc);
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
                                           MaterialTextureCache* textures) {
        m_HasRendered = false;
        m_LastPickEntries.clear();
        m_LastContext = {};
        m_LastDrawCallCount = 0;
        m_LastRenderedEntityCount = 0;

        if (!m_Initialized || !m_Pipelines[0] || !m_SkinnedPipelines[0] || !m_DescriptorPool.IsValid() || !m_Device) return;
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

        for (const auto& meshInst : world.Meshes) {
            if (!meshInst.NativeView || !meshInst.NativeView->IsValid()) continue;
            m_LastPickEntries.push_back({ meshInst.EntityID, meshInst.StableUUID });
            const uint32_t pickSlot = static_cast<uint32_t>(m_LastPickEntries.size());

            PickDrawCmd cmd;
            cmd.PickSlot = pickSlot;
            cmd.WorldTransform = meshInst.WorldTransform;
            cmd.Mesh = meshInst.NativeView;
            cmd.IsSkinned = false;
            resolveMaterialPickState(meshInst.Material, cmd.CullIdx, cmd.Flags, cmd.AlphaCutoff, cmd.BaseAlpha,
                                     cmd.UVScaleOffset, cmd.TileOffset, cmd.AlbedoSet);
            drawCommands.push_back(std::move(cmd));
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

                const size_t submeshCount = std::max<size_t>(1, skin.NativeView->GetSubmeshCount());
                RenderMaterialData fallbackMat{};
                if (!skin.SubmeshMaterials.empty()) fallbackMat = skin.SubmeshMaterials[0];
                else fallbackMat.AlbedoColor = skin.Color;

                for (size_t subIdx = 0; subIdx < submeshCount; ++subIdx) {
                    const RenderMaterialData& subMat = (subIdx < skin.SubmeshMaterials.size())
                        ? skin.SubmeshMaterials[subIdx]
                        : fallbackMat;

                    PickDrawCmd cmd;
                    cmd.PickSlot = pickSlot;
                    cmd.WorldTransform = skin.WorldTransform;
                    cmd.SkinnedMesh = skin.NativeView;
                    cmd.SubmeshIndex = static_cast<uint32_t>(subIdx);
                    cmd.SkinDrawCBOffset = alloc.DrawCBOffsetBytes;
                    cmd.IsSkinned = true;
                    resolveMaterialPickState(subMat, cmd.CullIdx, cmd.Flags, cmd.AlphaCutoff, cmd.BaseAlpha,
                                             cmd.UVScaleOffset, cmd.TileOffset, cmd.AlbedoSet);
                    drawCommands.push_back(std::move(cmd));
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

        const glm::mat4 vpZO = camera.GetViewProjectionMatrixZO();
        nri::Pipeline* boundPipeline = nullptr;
        nri::DescriptorSet* boundAlbedoSet = nullptr;
        uint32_t boundSkinCBOffset = UINT32_MAX;
        const RHI::RHIMeshView* boundMesh = nullptr;
        const RHI::RHISkinnedMeshView* boundSkinnedMesh = nullptr;

        for (const auto& cmd : drawCommands) {
            nri::Pipeline* targetPipeline = cmd.IsSkinned ? m_SkinnedPipelines[cmd.CullIdx] : m_Pipelines[cmd.CullIdx];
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
            pushConsts.ModelViewProjection = vpZO * cmd.WorldTransform;
            pushConsts.EntityID = cmd.PickSlot;
            pushConsts.Flags = cmd.Flags;
            pushConsts.AlphaCutoff = cmd.AlphaCutoff;
            pushConsts.BaseAlpha = cmd.BaseAlpha;
            pushConsts.UVScaleOffset = cmd.UVScaleOffset;
            pushConsts.TileOffset = cmd.TileOffset;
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
            } else {
                if (boundMesh != cmd.Mesh.get()) {
                    cmd.Mesh->Bind(m_CommandBuffer);
                    boundMesh = cmd.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                cmd.Mesh->Draw(m_CommandBuffer);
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
            AXLE_CORE_ERROR("RHIObjectPicker: NRI Readback failed with error code {0}", static_cast<uint32_t>(res));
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
                                   MaterialTextureCache* textures) {
        RenderPickingPass(world, camera, width, height, textures);
        return ReadPixel(x, y);
    }

    ObjectPickResult RHIObjectPicker::PickDetailed(const RenderWorld& world,
                                                   const PerspectiveCamera& camera,
                                                   uint32_t width, uint32_t height,
                                                   uint32_t x, uint32_t y,
                                                   MaterialTextureCache* textures) {
        RenderPickingPass(world, camera, width, height, textures);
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
