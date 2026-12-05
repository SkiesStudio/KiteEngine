#include "SceneDrawListBuilder.hpp"
#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/ShaderSurface.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <algorithm>
#include <bit>
#include <cstring>

namespace Kite::Passes {
    using namespace RHI;
    static constexpr uint32_t kForwardTextureCount = static_cast<uint32_t>(RHITextureSlot::Count) + 7;

    bool SceneDrawListBuilder::Init(const RHIDevice&) {
        Shutdown();
        RHIDescriptorRingDesc customRing;
        customRing.PoolDesc.MaxDescriptorSets = 4096;
        customRing.PoolDesc.MaxConstantBuffers = 16384;
        customRing.PoolDesc.MaxTextures = 65536;
        customRing.PoolDesc.MaxSamplers = 1024;
        customRing.PoolDesc.MaxStructuredBuffers = 4096;
        customRing.MinSlots = 3;
        customRing.MaxSlots = 8;
        customRing.LinearResetOnAcquire = true;
        customRing.DebugName = "CustomMaterialDescriptorRing";
        if (!m_CustomDescriptorRing.Init(customRing) ||
            !m_CustomSampler.Init(RHISamplerDesc::Anisotropic16x()) ||
            !m_CustomShadowSampler.Init(RHISamplerDesc::ShadowPCF())) {
            Shutdown();
            return false;
        }
        m_CustomDrawSlots.resize(m_CustomDescriptorRing.GetSlotCount());
        m_CustomSpace9Sets.resize(m_CustomDescriptorRing.GetSlotCount());
        m_ForwardArenas.resize(1);
        m_ActiveForwardArena = 0;
        for (const auto policy : {
                 ShaderSamplerPolicy::LinearRepeat,
                 ShaderSamplerPolicy::LinearClamp,
                 ShaderSamplerPolicy::PointRepeat,
                 ShaderSamplerPolicy::PointClamp }) {
            if (!m_CustomPolicySamplers[policy].Init(*MaterialSamplerDescription(policy))) {
                Shutdown();
                return false;
            }
        }
        m_Initialized = true;
        return true;
    }

    void SceneDrawListBuilder::Shutdown() {
        m_ForwardArenas.clear();
        m_ActiveForwardArena = 0;
        m_CustomDrawSlots.clear();
        m_CustomSpace9Sets.clear();
        m_CustomDescriptorRing.Shutdown();
        m_CustomSampler.Shutdown();
        m_CustomShadowSampler.Shutdown();
        m_CustomPolicySamplers.clear();
        m_MaterialDiagnostics.clear();
        m_MaterialFeedback.clear();
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;
        m_Initialized = false;
    }

    std::vector<std::unique_ptr<MaterialDrawResources>>& SceneDrawListBuilder::ActiveMaterialDraws() {
        if (m_ForwardArenas.empty()) m_ForwardArenas.resize(1);
        if (m_ActiveForwardArena >= m_ForwardArenas.size()) m_ActiveForwardArena = 0;
        return m_ForwardArenas[m_ActiveForwardArena].MaterialDraws;
    }

    const std::vector<std::unique_ptr<MaterialDrawResources>>& SceneDrawListBuilder::ActiveMaterialDraws() const {
        static const std::vector<std::unique_ptr<MaterialDrawResources>> s_Empty;
        if (m_ForwardArenas.empty() || m_ActiveForwardArena >= m_ForwardArenas.size()) return s_Empty;
        return m_ForwardArenas[m_ActiveForwardArena].MaterialDraws;
    }

    std::vector<std::unique_ptr<MaterialDrawResources>>& SceneDrawListBuilder::ActiveDDGICaptureDraws() {
        if (m_ForwardArenas.empty()) m_ForwardArenas.resize(1);
        if (m_ActiveForwardArena >= m_ForwardArenas.size()) m_ActiveForwardArena = 0;
        return m_ForwardArenas[m_ActiveForwardArena].DDGICaptureDraws;
    }

    const std::vector<std::unique_ptr<MaterialDrawResources>>& SceneDrawListBuilder::ActiveDDGICaptureDraws() const {
        static const std::vector<std::unique_ptr<MaterialDrawResources>> s_Empty;
        if (m_ForwardArenas.empty() || m_ActiveForwardArena >= m_ForwardArenas.size()) return s_Empty;
        return m_ForwardArenas[m_ActiveForwardArena].DDGICaptureDraws;
    }

    std::vector<std::unique_ptr<CustomDrawResources>>& SceneDrawListBuilder::ActiveCustomDraws() {
        const size_t slot = m_CustomDescriptorRing.GetActiveSlotIndex();
        if (slot >= m_CustomDrawSlots.size()) m_CustomDrawSlots.resize(slot + 1u);
        return m_CustomDrawSlots[slot];
    }

    const std::vector<std::unique_ptr<CustomDrawResources>>& SceneDrawListBuilder::ActiveCustomDraws() const {
        static const std::vector<std::unique_ptr<CustomDrawResources>> s_Empty;
        const size_t slot = m_CustomDescriptorRing.GetActiveSlotIndex();
        return slot < m_CustomDrawSlots.size() ? m_CustomDrawSlots[slot] : s_Empty;
    }

    void SceneDrawListBuilder::SelectForwardSlot(size_t slotIndex, size_t minSlotCount) {
        if (m_ForwardArenas.size() < std::max(minSlotCount, slotIndex + 1u)) {
            m_ForwardArenas.resize(std::max(minSlotCount, slotIndex + 1u));
        }
        m_ActiveForwardArena = slotIndex;
        m_MaterialDrawCursor = 0;
    }

    void SceneDrawListBuilder::BeginView(bool clearDiagnosticsAndFeedback) {
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;
        if (clearDiagnosticsAndFeedback) {
            m_MaterialDiagnostics.clear();
            m_MaterialFeedback.clear();
        }
    }

    bool SceneDrawListBuilder::ResetCustomDescriptorPool() {
        m_CustomDrawCursor = 0;
        if (!m_CustomDescriptorRing.EnsureIdleSlot(true)) {
            return false;
        }
        if (m_CustomDrawSlots.size() < m_CustomDescriptorRing.GetSlotCount()) {
            m_CustomDrawSlots.resize(m_CustomDescriptorRing.GetSlotCount());
        }
        if (m_CustomSpace9Sets.size() < m_CustomDescriptorRing.GetSlotCount()) {
            m_CustomSpace9Sets.resize(m_CustomDescriptorRing.GetSlotCount());
        }
        const size_t activeSlot = m_CustomDescriptorRing.GetActiveSlotIndex();
        if (activeSlot < m_CustomSpace9Sets.size()) {
            m_CustomSpace9Sets[activeSlot].clear();
        }
        return true;
    }

    void SceneDrawListBuilder::StampCompletion(RHI::RHICompletionToken token) {
        m_CustomDescriptorRing.StampAllActiveInUse(token);
    }

    bool SceneDrawListBuilder::DeclareMesh(RenderGraph& graph, const RHIDevice& device, std::string_view pass, const RHIMeshView& mesh) {
        auto& resources = device.GetResources();
        return graph.DeclareBuffer(pass, resources.Acquire(mesh.GetVertexHandle()), RHIAccess::VertexBuffer) &&
               graph.DeclareBuffer(pass, resources.Acquire(mesh.GetIndexHandle()), RHIAccess::IndexBuffer);
    }

    bool SceneDrawListBuilder::DeclareSkinnedMesh(RenderGraph& graph, const RHIDevice& device, std::string_view pass, const RHISkinnedMeshView& mesh) {
        auto& resources = device.GetResources();
        return graph.DeclareBuffer(pass, resources.Acquire(mesh.GetVertexHandle()), RHIAccess::VertexBuffer) &&
               graph.DeclareBuffer(pass, resources.Acquire(mesh.GetIndexHandle()), RHIAccess::IndexBuffer);
    }

    void SceneDrawListBuilder::FilterCustomCapabilities(const RenderWorld& world,
                                                        CustomProgramCache& cache,
                                                        const RHIDevice& device,
                                                        bool& ioUseSSR,
                                                        bool& ioUsePlanarResolve,
                                                        bool& ioUseSSS,
                                                        bool& ioUseSurfaceNormal,
                                                        bool hasValidNormalTarget,
                                                        ViewContext& viewCtx,
                                                        const RenderViewOverrides* overrides) const {
        if (!ioUseSSR && !ioUsePlanarResolve && !ioUseSSS) return;
        std::unordered_map<std::string, std::string> graphFingerprints;
        auto applyCapabilities = [&](const CustomReadyGeneration& generation) {
            if (!generation.HasReflectionTerms) {
                if (ioUseSSR) {
                    ioUseSSR = false;
                    viewCtx.Diagnostics().AddFallback("ssr_unavailable: custom shader does not export reflection terms");
                }
                if (ioUsePlanarResolve) {
                    ioUsePlanarResolve = false;
                    viewCtx.Diagnostics().AddFallback("planar_reflection_unavailable: custom shader does not export reflection terms");
                }
            }
            if (ioUseSSS && !generation.HasSSSTerms) {
                ioUseSSS = false;
                viewCtx.Diagnostics().AddFallback("sss_unavailable: custom shader does not export subsurface terms");
            }
            ioUseSurfaceNormal = (ioUseSSR || ioUsePlanarResolve || ioUseSSS) && hasValidNormalTarget;
        };
        auto inspectMaterial = [&](const RenderMaterialData& mat) {
            if (!mat.UseCustomShader && !mat.UseMaterialGraph) return;
            const auto& native = mat.RHIMaterialAsset;
            if (native && native->GetDesc().SurfaceType >= SurfaceType::Transparent) return;
            if (mat.UseMaterialGraph) {
                SelectedMaterialGraph selected;
                if (overrides && overrides->MaterialGraphGenerationOverride) {
                    auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(overrides->MaterialGraphGenerationOverride);
                    if (directGen && directGen->DeviceEpoch == device.GetEpoch()) {
                        selected.Generation = std::move(directGen);
                    }
                } else {
                    selected = cache.SelectMaterialGraph(mat.MaterialPath, device, graphFingerprints);
                }
                if (selected.Generation && selected.Generation->Native) {
                    if (selected.Generation->Program.SurfaceType == "Transparent" ||
                        selected.Generation->Program.SurfaceType == "Additive") {
                        return;
                    }
                    applyCapabilities(*selected.Generation->Native);
                }
                return;
            }
            const CustomProgramKey key = CustomProgramCache::MakeProgramKey(mat.CustomShaderPath, device.GetBackend());
            const auto selected = cache.SelectProgram(true, key.ShaderPath, key, cache.ComputeFingerprint(key));
            if (selected.Kind == ProgramSelectionKind::Custom && selected.Generation) {
                applyCapabilities(*selected.Generation);
            }
        };
        for (const auto& mesh : world.Meshes) {
            inspectMaterial(mesh.Material);
            if (!ioUseSSR && !ioUsePlanarResolve && !ioUseSSS) break;
        }
        if (ioUseSSR || ioUsePlanarResolve || ioUseSSS) {
            for (const auto& skin : world.Skins) {
                for (const auto& mat : skin.SubmeshMaterials) {
                    inspectMaterial(mat);
                    if (!ioUseSSR && !ioUsePlanarResolve && !ioUseSSS) break;
                }
                if (!ioUseSSR && !ioUsePlanarResolve && !ioUseSSS) break;
            }
        }
    }

    namespace {
        struct MaterialDedupeKey {
            uint64_t Generation = 0;
            uint32_t TextureFlags = 0;
            uint32_t DecalReceiverMask = 0xFFFFFFFFu;
            bool IsSkinned = false;
            bool RefractionReady = false;
            float SubsurfaceObjectKey = 0.0f;
            glm::vec4 MaterialExtra{0.0f};
            glm::vec4 LODDitherParams{0.0f};
            float ColorPrimaryAlpha = 1.0f;
            float ParamsX = 1.0f;
            std::array<uint64_t, static_cast<size_t>(RHITextureSlot::Count)> TextureHandles{};
            std::array<std::string, static_cast<size_t>(RHITextureSlot::Count)> TexturePaths{};

            bool operator==(const MaterialDedupeKey& o) const {
                return Generation == o.Generation &&
                       TextureFlags == o.TextureFlags &&
                       DecalReceiverMask == o.DecalReceiverMask &&
                       IsSkinned == o.IsSkinned &&
                       RefractionReady == o.RefractionReady &&
                       SubsurfaceObjectKey == o.SubsurfaceObjectKey &&
                       std::memcmp(&MaterialExtra, &o.MaterialExtra, sizeof(MaterialExtra)) == 0 &&
                       std::memcmp(&LODDitherParams, &o.LODDitherParams, sizeof(LODDitherParams)) == 0 &&
                       std::memcmp(&ColorPrimaryAlpha, &o.ColorPrimaryAlpha, sizeof(float)) == 0 &&
                       std::memcmp(&ParamsX, &o.ParamsX, sizeof(float)) == 0 &&
                       TextureHandles == o.TextureHandles &&
                       TexturePaths == o.TexturePaths;
            }
        };

        struct MaterialDedupeKeyHash {
            size_t operator()(const MaterialDedupeKey& k) const {
                uint64_t h = 1469598103934665603ull;
                const auto mix = [&](uint64_t v) {
                    h = (h ^ v) * 1099511628211ull;
                };
                mix(k.Generation);
                mix(k.TextureFlags);
                mix(k.DecalReceiverMask);
                mix(k.IsSkinned ? 1ull : 0ull);
                mix(k.RefractionReady ? 1ull : 0ull);
                mix(std::bit_cast<uint32_t>(k.SubsurfaceObjectKey));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.x));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.y));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.z));
                mix(std::bit_cast<uint32_t>(k.MaterialExtra.w));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.x));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.y));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.z));
                mix(std::bit_cast<uint32_t>(k.LODDitherParams.w));
                mix(std::bit_cast<uint32_t>(k.ColorPrimaryAlpha));
                mix(std::bit_cast<uint32_t>(k.ParamsX));
                for (const uint64_t handle : k.TextureHandles) mix(handle);
                for (const auto& p : k.TexturePaths) {
                    mix(std::hash<std::string>{}(p));
                }
                return static_cast<size_t>(h);
            }
        };

        struct CachedBuiltinSlot {
            uint32_t DrawResourceIndex = 0;
            bool Fallback = false;
            std::string Diagnostic;
            std::array<std::shared_ptr<const RHITexture>, static_cast<size_t>(RHITextureSlot::Count)> Textures;
            uint32_t FinalTextureFlags = 0;
            uint64_t FinalizedGeneration = 0;
        };

        /// Resolves built-in PBR texture slots and finalizes surface generation identically for visible and culled items.
        bool ResolveBuiltinTextureBindings(ResolvedSurface& surface,
                                           MaterialTextureCache* materialTextures,
                                           const CaptureFeedbackFilter& feedbackFilter,
                                           std::array<std::shared_ptr<const RHITexture>, static_cast<size_t>(RHITextureSlot::Count)>& outTextures,
                                           uint32_t& outEffectiveFlags) {
            outEffectiveFlags = surface.TextureFlags;
            for (uint32_t slot = 0; slot < static_cast<uint32_t>(RHITextureSlot::Count); ++slot) {
                std::shared_ptr<const RHITexture> texture;
                if (outEffectiveFlags & (1u << slot)) {
                    const auto& binding = surface.Textures[slot];
                    texture = binding.Native;
                    if (!texture && materialTextures) {
                        std::string diagnostic;
                        texture = materialTextures->Get(binding.Path, slot == 0 || slot == 5, &diagnostic);
                        if (!diagnostic.empty()) {
                            surface.Fallback = true;
                            surface.Diagnostic = std::move(diagnostic);
                        }
                    }
                }
                if (texture && feedbackFilter.IsFeedbackTexture(*texture)) texture.reset();
                if (!texture) {
                    outEffectiveFlags &= ~(1u << slot);
                    texture = RHIMaterial::GetFallbackTexture(static_cast<RHITextureSlot>(slot));
                }
                if (!texture || !texture->GetSRV()) return false;
                outTextures[slot] = std::move(texture);
                surface.Textures[slot].Native = outTextures[slot];
            }
            return FinalizeSurfaceTextureBindings(surface, outTextures, outEffectiveFlags);
        }

        /// Resolves custom-shader texture requests and finalizes surface generation identically for visible and culled items.
        bool ResolveCustomTextureRequests(ResolvedSurface& surface,
                                          std::span<const TextureRequest> requests,
                                          MaterialTextureCache* materialTextures,
                                          const CaptureFeedbackFilter& feedbackFilter,
                                          ViewContext& viewCtx,
                                          std::vector<std::shared_ptr<const RHITexture>>& outTextures) {
            outTextures.clear();
            outTextures.reserve(requests.size());
            for (const auto& request : requests) {
                std::shared_ptr<const RHITexture> texture = request.Native;
                if (!texture && materialTextures) {
                    std::string diagnostic;
                    texture = materialTextures->Get(request.ResolvedPath, request.Role == TextureRole::Color, &diagnostic);
                    if (!diagnostic.empty()) {
                        surface.Fallback = true;
                        surface.Diagnostic = std::move(diagnostic);
                    }
                }
                if (texture && feedbackFilter.IsFeedbackTexture(*texture)) {
                    texture = texture->GetDesc().IsCubeMap
                        ? RHIMaterial::GetDefaultPrefilterCubemap()
                        : RHIMaterial::GetDefaultBlackTexture();
                    viewCtx.Diagnostics().AddFallback("capture_feedback_suppressed: dynamic cubemap material input");
                }
                if (!texture) {
                    texture = request.IsTextureArray
                        ? (request.Role == TextureRole::TangentNormal
                            ? RHIMaterial::GetDefaultFlatNormalTexture2DArray()
                            : RHIMaterial::GetDefaultWhiteTexture2DArray())
                        : (request.Role == TextureRole::TangentNormal
                            ? RHIMaterial::GetDefaultFlatNormalTexture()
                            : RHIMaterial::GetDefaultWhiteTexture());
                }
                if (!texture || !texture->GetSRV()) return false;
                outTextures.push_back(std::move(texture));
            }
            return FinalizeSurfaceTextureBindings(surface, outTextures, requests, surface.TextureFlags);
        }

        MaterialDedupeKey MakeMaterialDedupeKey(const DrawItem& item, bool refractionReady) {
            MaterialDedupeKey key;
            key.Generation = item.Surface.Generation;
            key.TextureFlags = item.Surface.TextureFlags;
            key.DecalReceiverMask = item.DecalReceiverMask;
            key.IsSkinned = item.IsSkinned;
            key.RefractionReady = refractionReady;
            key.SubsurfaceObjectKey = item.SubsurfaceObjectKey;
            key.MaterialExtra = item.PushConsts.MaterialExtra;
            key.LODDitherParams = item.LODDitherParams;
            key.ColorPrimaryAlpha = item.PushConsts.ColorPrimary.a;
            key.ParamsX = item.PushConsts.Params.x;
            for (size_t s = 0; s < key.TextureHandles.size(); ++s) {
                const auto& binding = item.Surface.Textures[s];
                if ((item.Surface.TextureFlags & (1u << s)) != 0u) {
                    if (binding.Native) {
                        const auto h = binding.Native->GetHandle();
                        key.TextureHandles[s] = (static_cast<uint64_t>(h.Slot) << 32) | h.Generation;
                    }
                    key.TexturePaths[s] = binding.Path;
                }
            }
            return key;
        }

        bool CanShareInstanceBatch(const DrawItem& a, const DrawItem& b, uint32_t currentCount) {
            if (currentCount >= MaxInstancedBatchCount) return false;
            if (a.IsSkinned || b.IsSkinned) return false;
            if (a.UseCustomShader || b.UseCustomShader) return false;
            if (a.HandledByVisibilityBuffer != b.HandledByVisibilityBuffer) return false;
            if (a.HandledByGPUIndirect != b.HandledByGPUIndirect) return false;
            if (!a.PreparedPipeline || a.PreparedPipeline != b.PreparedPipeline) return false;
            if (a.DrawResourceIndex != b.DrawResourceIndex) return false;
            if (a.LODIndex != b.LODIndex) return false;
            if (std::abs(a.LODDitherParams.x) > 0.5f || std::abs(b.LODDitherParams.x) > 0.5f) return false;
            if (a.RenderQueue != b.RenderQueue || a.SurfaceType != b.SurfaceType ||
                a.CullMode != b.CullMode || a.DepthWrite != b.DepthWrite ||
                a.DecalReceiverMask != b.DecalReceiverMask || a.SubmeshIndex != b.SubmeshIndex) {
                return false;
            }
            if (a.SubsurfaceObjectKey != 0.0f || b.SubsurfaceObjectKey != 0.0f) return false;
            if (!a.Mesh || !b.Mesh ||
                a.Mesh->GetVertexHandle() != b.Mesh->GetVertexHandle() ||
                a.Mesh->GetIndexHandle() != b.Mesh->GetIndexHandle()) {
                return false;
            }
            return std::memcmp(&a.PushConsts.ColorPrimary, &b.PushConsts.ColorPrimary, sizeof(glm::vec4)) == 0 &&
                   std::memcmp(&a.PushConsts.ColorSecondary, &b.PushConsts.ColorSecondary, sizeof(glm::vec4)) == 0 &&
                   std::memcmp(&a.PushConsts.Params, &b.PushConsts.Params, sizeof(glm::vec4)) == 0 &&
                   std::memcmp(&a.PushConsts.MaterialExtra, &b.PushConsts.MaterialExtra, sizeof(glm::vec4)) == 0;
        }

        struct ForwardBindTracker {
            const RHIPipelineLayout* Layout = nullptr;
            nri::Pipeline* Pipeline = nullptr;
            nri::Descriptor* MaterialCBV = nullptr;
            nri::DescriptorSet* MaterialSet = nullptr;
            nri::Descriptor* InstanceCBV = nullptr;
            uint32_t InstanceCBOffset = 0;
            bool SkinningSetBound = false;
            const RHIMeshView* Mesh = nullptr;
            const RHISkinnedMeshView* SkinnedMesh = nullptr;
            bool OcclusionAndFogBound = false;

            void BindForwardLayoutAndGlobals(RHICommandBuffer& commands, const ForwardDrawBindState& state) {
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *state.ForwardPipelineLayout);
                state.ForwardDescriptorPool->Bind(commands.GetNative());
                commands.SetRootDescriptor(0, state.SceneCBV);
                commands.SetRootDescriptor(1, state.LightCBV);
                commands.SetRootDescriptor(3, state.CascadeShadowCBV);
                commands.SetRootDescriptor(4, state.LocalShadowCBV);
                commands.SetRootDescriptor(5, state.ReflectionProbeCBV);
                commands.SetRootDescriptor(6, state.ActiveForwardFogCBV);
                commands.SetRootDescriptor(7, state.ActiveForwardDDGICBV);
                if (state.DefaultInstanceCBV) {
                    commands.SetRootDescriptor(8, state.DefaultInstanceCBV, 0);
                }
                Layout = state.ForwardPipelineLayout;
                Pipeline = nullptr;
                MaterialCBV = nullptr;
                MaterialSet = nullptr;
                InstanceCBV = state.DefaultInstanceCBV;
                InstanceCBOffset = 0;
                SkinningSetBound = false;
                Mesh = nullptr;
                SkinnedMesh = nullptr;
                OcclusionAndFogBound = false;
            }
        };
    } // namespace

    bool SceneDrawListBuilder::BuildQueues(const RenderWorld& world,
                                           const PerspectiveCamera& camera,
                                           const RHISceneConstants& sceneConstants,
                                           bool useSSS,
                                           bool retainCulledForDDGI,
                                           CustomProgramCache& cache,
                                           const RHIDevice& device,
                                           ViewContext& viewCtx,
                                           SceneDrawList& outList,
                                           std::string* outFailureDiagnostic,
                                           const RenderViewOverrides* overrides,
                                           const SkinningFrameData* skinning) {
        outList.OpaqueQueue.clear();
        outList.TransparentQueue.clear();
        outList.DDGIOpaqueCulledQueue.clear();
        outList.CulledMaterialRecords.clear();
        outList.OpaqueBatches.clear();
        outList.Stats = {};
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;

        const auto& viewInput = viewCtx.GetInput();
        const LODSelectionPolicy lodPolicy = LODSelectionPolicy::FromSettings(viewInput.Settings);
        viewCtx.BeginLODSelectionFrame(lodPolicy, viewInput.Settings.EnableTAA);
        const uint32_t viewW = std::max(1u, viewInput.Width);
        const uint32_t viewH = std::max(1u, viewInput.Height);
        const float deltaTime = viewInput.DeltaTime;

        std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> customFingerprints;
        std::unordered_map<std::string, std::string> graphFingerprints;
        const glm::vec3 camPos = camera.GetPosition();
        const glm::mat4 frustumVP = camera.GetViewProjectionMatrixZO();
        uint32_t nextSubsurfaceKey = 0;

        auto resolveItemMaterial = [&](uint32_t entityID,
                                       const RenderMaterialData& sourceMat,
                                       const glm::mat4& worldMat,
                                       bool isSkinned,
                                       DrawItem& item) -> bool {
            item.Surface = MaterialResolver::Resolve(sourceMat);
            item.BaseSurfaceGeneration = item.Surface.Generation;
            if (!item.Surface.Valid) {
                m_MaterialDiagnostics[entityID] = item.Surface.Diagnostic;
                viewCtx.Diagnostics().AddMaterial(entityID, item.Surface);
                if (outFailureDiagnostic) *outFailureDiagnostic = item.Surface.Diagnostic;
                return false;
            }

            if (sourceMat.RHIMaterialAsset || sourceMat.UseMaterialGraph) {
                auto mat = sourceMat;
                auto diagnostic = [&](std::string message) {
                    if (!message.empty()) {
                        m_MaterialDiagnostics[entityID] = std::move(message);
                    }
                };
                auto makeEngineValues = [&]() {
                    EngineMaterialValues engine;
                    engine.Model = worldMat;
                    engine.ViewProjection = sceneConstants.ViewProjection;
                    engine.View = sceneConstants.View;
                    engine.Projection = sceneConstants.Projection;
                    engine.CameraPosition = sceneConstants.CameraPosition;
                    engine.SunDirection = sceneConstants.SunDirection;
                    engine.SunColor = sceneConstants.SunColor;
                    engine.SubsurfaceObjectKey = item.SubsurfaceObjectKey;
                    engine.Time = world.SceneTime;
                    engine.PrevTime = world.PrevSceneTime;
                    engine.DeltaTime = deltaTime;
                    return engine;
                };
                if (mat.UseMaterialGraph) {
                    SelectedMaterialGraph selected;
                    if (overrides && overrides->MaterialGraphGenerationOverride) {
                        auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(overrides->MaterialGraphGenerationOverride);
                        if (directGen && directGen->DeviceEpoch == device.GetEpoch() && directGen->Native) {
                            selected.Generation = std::move(directGen);
                        } else {
                            selected.Diagnostic = "Preview Material Graph generation is not ready for the active device epoch.";
                        }
                    } else {
                        selected = cache.SelectMaterialGraph(mat.MaterialPath, device, graphFingerprints);
                    }
                    diagnostic(selected.Diagnostic);
                    if (selected.Generation && selected.Generation->Native) {
                        const auto& generation = *selected.Generation;
                        if (isSkinned && (!generation.Native->HasSkinnedPass || !generation.Native->SkinnedPipelineLayout ||
                                          !generation.Native->SkinnedPipelineLayout->IsValid())) {
                            item.Surface.Fallback = true;
                            item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                            item.Surface.ShaderGeneration = 0;
                            item.CustomGeneration.reset();
                            item.UseCustomShader = false;
                            item.Surface.Diagnostic = "SKINNING_CUSTOM_SHADER_UNSUPPORTED: Material Graph generation lacks skinned vertex ABI; using built-in PBR";
                            diagnostic(item.Surface.Diagnostic);
                            viewCtx.Diagnostics().AddFallback(item.Surface.Diagnostic);
                        } else {
                            MaterialGraphInstance instance;
                            for (const auto& ov : mat.GraphOverrides) {
                                MaterialValue val;
                                val.Type = static_cast<MaterialValueType>(ov.Type);
                                const size_t count = static_cast<size_t>(ov.Type) + 1u;
                                val.Components.assign(ov.Value.begin(), ov.Value.begin() + count);
                                instance.Overrides.emplace(ov.Name, std::move(val));
                            }
                            item.Surface.Surface = StringToSurfaceType(generation.Program.SurfaceType);
                            item.Surface.RenderQueue = (item.Surface.Surface == Kite::SurfaceType::Transparent) ? 3000
                                : (item.Surface.Surface == Kite::SurfaceType::Additive) ? 3100
                                : (item.Surface.Surface == Kite::SurfaceType::Cutout) ? 2450 : 2000;
                            auto resolved = MaterialGraphRuntime::ResolveSurface(
                                generation, item.Surface, instance, makeEngineValues(), mat.ProceduralTextureOverrides);
                            if (auto* surface = std::get_if<ResolvedShaderSurface>(&resolved)) {
                                if (surface->Surface.Fallback) {
                                    item.Surface.Fallback = true;
                                    item.Surface.UnsupportedFeatures = surface->Surface.UnsupportedFeatures;
                                    item.Surface.Diagnostic = surface->Surface.Diagnostic;
                                    item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                                    item.Surface.ShaderGeneration = 0;
                                    item.CustomGeneration.reset();
                                    item.UseCustomShader = false;
                                    diagnostic(item.Surface.Diagnostic);
                                } else {
                                    item.Surface = std::move(surface->Surface);
                                    item.PackedConstants = std::move(surface->Constants);
                                    item.TextureRequests = std::move(surface->Textures);
                                    item.CustomGeneration = generation.Native;
                                    item.UseCustomShader = true;
                                    if (!selected.Diagnostic.empty()) {
                                        item.Surface.Diagnostic = selected.Diagnostic;
                                        diagnostic(selected.Diagnostic);
                                    } else {
                                        m_MaterialFeedback[entityID] = { {}, generation.ID };
                                    }
                                }
                            } else {
                                const auto& error = std::get<MaterialBindingError>(resolved);
                                item.Surface.Fallback = true;
                                item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                                item.Surface.ShaderGeneration = 0;
                                item.CustomGeneration.reset();
                                item.UseCustomShader = false;
                                diagnostic(error.Code + ": " + error.Message);
                            }
                        }
                    }
                } else if (mat.UseCustomShader) {
                    if (isSkinned) {
                        item.Surface.Fallback = true;
                        item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                        item.Surface.ShaderGeneration = 0;
                        item.CustomGeneration.reset();
                        item.UseCustomShader = false;
                        item.Surface.Diagnostic = "SKINNING_CUSTOM_SHADER_UNSUPPORTED: custom shader path has no skinned vertex ABI; using built-in PBR";
                        m_MaterialDiagnostics[entityID] = item.Surface.Diagnostic;
                        viewCtx.Diagnostics().AddFallback(item.Surface.Diagnostic);
                    } else {
                        auto selected = cache.SelectDrawProgram(mat.CustomShaderPath, device.GetBackend(), customFingerprints);
                        diagnostic(selected.Diagnostic);
                        if (selected.Kind == ProgramSelectionKind::Custom && selected.Generation) {
                            const auto& plan = selected.Generation->BindingPlan;
                            mat.CustomProperties = SynchronizeCustomProperties(plan.PropertySchema, mat.CustomProperties);
                            m_MaterialFeedback[entityID] = { mat.CustomProperties, selected.Generation->GenerationID };
                            auto resolved = ResolveShaderSurface(item.Surface, SurfaceEvaluation::CustomShader,
                                selected.Generation->GenerationID, plan, makeEngineValues(), mat.CustomProperties);
                            if (auto* surface = std::get_if<ResolvedShaderSurface>(&resolved)) {
                                if (surface->Surface.Fallback) {
                                    const auto unsupported = surface->Surface.UnsupportedFeatures;
                                    const auto message = surface->Surface.Diagnostic;
                                    item.Surface.Fallback = true;
                                    item.Surface.UnsupportedFeatures = unsupported;
                                    item.Surface.Diagnostic = message;
                                    item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                                    item.Surface.ShaderGeneration = 0;
                                    item.CustomGeneration.reset();
                                    item.UseCustomShader = false;
                                    diagnostic(item.Surface.Diagnostic);
                                    m_MaterialFeedback[entityID].Generation = 0;
                                } else {
                                    item.Surface = std::move(surface->Surface);
                                    item.PackedConstants = std::move(surface->Constants);
                                    item.TextureRequests = std::move(surface->Textures);
                                    item.CustomGeneration = selected.Generation;
                                    item.UseCustomShader = true;
                                    if (!item.Surface.Diagnostic.empty()) diagnostic(item.Surface.Diagnostic);
                                }
                            } else {
                                const auto& error = std::get<MaterialBindingError>(resolved);
                                diagnostic(error.Code + ": " + error.Message);
                                m_MaterialFeedback[entityID].Generation = 0;
                            }
                        }
                    }
                }
            } else if (sourceMat.UseCustomShader) {
                if (isSkinned) {
                    item.Surface.Diagnostic = "SKINNING_CUSTOM_SHADER_UNSUPPORTED: custom shader path has no skinned vertex ABI; using built-in PBR";
                    viewCtx.Diagnostics().AddFallback(item.Surface.Diagnostic);
                } else {
                    item.Surface.Diagnostic = "CUSTOM_SURFACE_INPUT_MISSING: native material input unavailable; using procedural adapter";
                }
                m_MaterialDiagnostics[entityID] = item.Surface.Diagnostic;
            }

            if (const auto diagnostic = m_MaterialDiagnostics.find(entityID);
                diagnostic != m_MaterialDiagnostics.end() && !diagnostic->second.empty() && item.Surface.Diagnostic.empty()) {
                item.Surface.Diagnostic = diagnostic->second;
            }
            if (!item.Surface.Diagnostic.empty()) item.Surface.Fallback = true;

            item.Surface.ApplyToPushConstants(item.PushConsts);
            item.PushConsts.Model = worldMat;
            item.SurfaceType = item.Surface.Surface;
            item.CullMode = item.Surface.Cull;
            item.DepthWrite = item.Surface.DepthWrite;
            item.RenderQueue = item.Surface.RenderQueue;
            return true;
        };

        for (size_t meshIdx = 0u; meshIdx < world.Meshes.size(); ++meshIdx) {
            const auto& meshInst = world.Meshes[meshIdx];
            const auto entityID = static_cast<entt::entity>(meshInst.EntityID);
            auto mesh = meshInst.NativeView;
            if (!mesh || !mesh->IsValid()) continue;

            m_MaterialDiagnostics[meshInst.EntityID] = "";
            glm::mat4 worldMat = meshInst.WorldTransform;
            const size_t submeshMatCount = meshInst.SubmeshMaterials.empty() ? 1u : meshInst.SubmeshMaterials.size();
            const glm::vec3 diff = glm::vec3(worldMat[3]) - camPos;
            const float distSq = glm::dot(diff, diff);

            std::optional<LODSelectionResult> staticSelection;
            uint32_t selectedLOD = 0u;
            if (mesh->GetLODCount() > 1u) {
                const auto& slices = mesh->GetLODSlices();
                const uint32_t count = static_cast<uint32_t>(std::min<size_t>(slices.size(), kMaxDiscreteLODLevels));
                std::array<LODLevelMetrics, kMaxDiscreteLODLevels> metrics{};
                for (uint32_t li = 0u; li < count; ++li) {
                    metrics[li] = { slices[li].IndexCount, slices[li].RelativeError, slices[li].ObjectSpaceError };
                }
                staticSelection = viewCtx.EvaluateObjectLOD(
                    meshInst.EntityID, meshInst.StableUUID,
                    mesh->GetBoundingMin(), mesh->GetBoundingMax(), worldMat,
                    std::span<const LODLevelMetrics>(metrics.data(), count),
                    mesh->GetGeometryGeneration(), camera, sceneConstants.Projection,
                    viewW, viewH, deltaTime);
                selectedLOD = staticSelection->PrimaryLOD;
            }
            const float minAxisScale = std::max(1e-4f, std::min({
                glm::length(glm::vec3(worldMat[0])),
                glm::length(glm::vec3(worldMat[1])),
                glm::length(glm::vec3(worldMat[2]))
            }));
            const float localWpoMargin = std::max(0.0f, meshInst.MaxWPOExtent) / minAxisScale;
            const glm::vec3 frustumMin = mesh->GetBoundingMin() - glm::vec3(localWpoMargin);
            const glm::vec3 frustumMax = mesh->GetBoundingMax() + glm::vec3(localWpoMargin);
            const bool frustumVisible = FrustumIntersectsBounds(frustumVP, worldMat, frustumMin, frustumMax);
            const float actorSubsurfaceKey = (useSSS && nextSubsurfaceKey < (1u << 22) - 1u)
                ? static_cast<float>(++nextSubsurfaceKey)
                : 0.0f;

            for (size_t subIdx = 0u; subIdx < submeshMatCount; ++subIdx) {
                const RenderMaterialData& subMat = meshInst.SubmeshMaterials.empty()
                    ? meshInst.Material
                    : meshInst.SubmeshMaterials[subIdx];

                DrawItem item;
                item.WorldMeshIndex = static_cast<uint32_t>(meshIdx);
                item.SubmeshIndex = static_cast<uint32_t>(subIdx);
                item.DiagnosticEntity = entityID;
                item.SubsurfaceObjectKey = actorSubsurfaceKey;
                item.StableUUID = meshInst.StableUUID;
                item.Mesh = mesh;
                item.LODIndex = selectedLOD;
                item.DecalReceiverMask = meshInst.DecalReceiverMask;
                item.PushConsts.Model = worldMat;
                if (!resolveItemMaterial(meshInst.EntityID, subMat, worldMat, false, item)) {
                    return false;
                }
                item.DistanceSq = distSq;

                const bool isTransparent = (item.SurfaceType == Kite::SurfaceType::Transparent ||
                                            item.SurfaceType == Kite::SurfaceType::Additive);
                if (isTransparent) {
                    ++outList.Stats.TotalTransparentCandidates;
                } else {
                    ++outList.Stats.TotalOpaqueCandidates;
                }

                if (!frustumVisible) {
                    if (isTransparent) {
                        ++outList.Stats.CulledTransparentCount;
                    } else {
                        ++outList.Stats.CulledOpaqueCount;
                    }
                    if (!isTransparent && retainCulledForDDGI) {
                        outList.CulledMaterialRecords.push_back({entityID, false, item.UseCustomShader, item.Surface, item.TextureRequests});
                        outList.DDGIOpaqueCulledQueue.push_back(std::move(item));
                    } else {
                        outList.CulledMaterialRecords.push_back({entityID, isTransparent, item.UseCustomShader, std::move(item.Surface), std::move(item.TextureRequests)});
                    }
                    continue;
                }

                std::optional<DrawItem> outgoingCompanion;
                if (staticSelection.has_value() && staticSelection->IsTransitioning && lodPolicy.EnableTemporalDither) {
                    const bool allowComplementaryDither = !item.UseCustomShader &&
                        (!isTransparent || lodPolicy.BlendedPolicy == BlendedLODTransitionPolicy::ComplementaryScreenDither);
                    if (allowComplementaryDither) {
                        const float temporalPhase = viewCtx.GetCurrentLODTemporalPhase();
                        const float seedF = static_cast<float>(staticSelection->TransitionSeed & 255u);
                        item.LODDitherParams = glm::vec4(1.0f, staticSelection->TransitionProgress, seedF, temporalPhase);
                        DrawItem companion = item;
                        companion.LODIndex = staticSelection->OutgoingLOD;
                        companion.LODDitherParams = glm::vec4(-1.0f, staticSelection->TransitionProgress, seedF, temporalPhase);
                        outgoingCompanion = std::move(companion);
                    } else {
                        item.LODIndex = (staticSelection->TransitionProgress >= 0.5f)
                            ? staticSelection->PrimaryLOD
                            : staticSelection->OutgoingLOD;
                        item.LODDitherParams = glm::vec4(0.0f);
                    }
                }

                if (isTransparent) {
                    outList.TransparentQueue.push_back(std::move(item));
                    if (outgoingCompanion) outList.TransparentQueue.push_back(std::move(*outgoingCompanion));
                } else {
                    outList.OpaqueQueue.push_back(std::move(item));
                    if (outgoingCompanion) outList.OpaqueQueue.push_back(std::move(*outgoingCompanion));
                }
            }
        }

        for (size_t skinIdx = 0; skinIdx < world.Skins.size(); ++skinIdx) {
            const auto& skin = world.Skins[skinIdx];
            if (!skin.Visible) continue;
            std::shared_ptr<const RHI::RHISkinnedMeshView> skinnedMesh = skin.NativeView;
            std::shared_ptr<const RHI::RHISkinnedMeshView> outgoingSkinnedMesh;
            uint32_t skinLODIndex = skin.SelectedLOD;
            std::optional<LODSelectionResult> skinSelection;
            if (!skin.LockSelectedLOD && skin.LODEntries.size() > 1u &&
                skinning && skinIdx < skinning->LODSelections.size()) {
                skinSelection = skinning->LODSelections[skinIdx];
                const uint32_t chosenLOD = skinSelection->PrimaryLOD;
                if (chosenLOD < skin.LODEntries.size() &&
                    skin.LODEntries[chosenLOD].NativeView &&
                    skin.LODEntries[chosenLOD].NativeView->IsValid()) {
                    skinnedMesh = skin.LODEntries[chosenLOD].NativeView;
                    skinLODIndex = chosenLOD;
                }
                if (skinSelection->IsTransitioning && lodPolicy.EnableTemporalDither &&
                    skinSelection->OutgoingLOD < skin.LODEntries.size()) {
                    const auto& outView = skin.LODEntries[skinSelection->OutgoingLOD].NativeView;
                    if (outView && outView->IsValid()) {
                        outgoingSkinnedMesh = outView;
                    }
                }
            }
            if (!skinnedMesh || !skinnedMesh->IsValid()) continue;
            if (!skinning || skinIdx >= skinning->SkinAllocations.size() || !skinning->SkinAllocations[skinIdx].Valid) {
                continue;
            }
            const auto& alloc = skinning->SkinAllocations[skinIdx];
            const auto entityID = static_cast<entt::entity>(skin.EntityID);
            m_MaterialDiagnostics[skin.EntityID] = "";

            const bool visibleInFrustum = skin.HasValidBounds
                ? FrustumIntersectsBounds(frustumVP, glm::mat4(1.0f), skin.WorldBoundsMin, skin.WorldBoundsMax)
                : FrustumIntersectsBounds(frustumVP, skin.WorldTransform, skinnedMesh->GetBoundingMin(), skinnedMesh->GetBoundingMax());
            const glm::vec3 diff = glm::vec3(skin.WorldTransform[3]) - camPos;
            const float distanceSq = glm::dot(diff, diff);

            const size_t submeshCount = std::max<size_t>(1, skinnedMesh->GetSubmeshCount());
            RenderMaterialData fallbackMat{};
            if (!skin.SubmeshMaterials.empty()) {
                fallbackMat = skin.SubmeshMaterials[0];
            } else {
                fallbackMat.AlbedoColor = skin.Color;
            }
            const float actorSubsurfaceKey = (useSSS && nextSubsurfaceKey < (1u << 22) - 1u)
                ? static_cast<float>(++nextSubsurfaceKey)
                : 0.0f;
            const bool hasSkinMotion = alloc.Valid && skinIdx < skinning->MotionHistory.size() &&
                skinning->MotionHistory[skinIdx].Valid;
            const glm::mat4 prevSkinWorld = hasSkinMotion
                ? skinning->MotionHistory[skinIdx].PrevWorldTransform
                : glm::mat4(0.0f);

            for (size_t subIdx = 0; subIdx < submeshCount; ++subIdx) {
                const RenderMaterialData& subMat = (subIdx < skin.SubmeshMaterials.size())
                    ? skin.SubmeshMaterials[subIdx]
                    : fallbackMat;

                DrawItem item;
                item.IsSkinned = true;
                item.SkinnedMesh = skinnedMesh;
                item.LODIndex = skinLODIndex;
                item.SubmeshIndex = static_cast<uint32_t>(subIdx);
                item.SkinIndex = static_cast<uint32_t>(skinIdx);
                item.SkinDrawCBOffset = alloc.DrawCBOffsetBytes;
                item.SkinCurrPaletteOffset = alloc.CurrJointOffset;
                item.SkinPrevPaletteOffset = alloc.PrevJointOffset;
                item.SkinJointCount = alloc.JointCount;
                item.SkinFlags = RHISkinningPalettePool::kSkinFlagEnabled |
                    (hasSkinMotion ? RHISkinningPalettePool::kSkinFlagHasMotionHistory : 0u);
                item.DiagnosticEntity = entityID;
                item.DecalReceiverMask = skin.DecalReceiverMask;
                item.SubsurfaceObjectKey = actorSubsurfaceKey;
                item.StableUUID = skin.StableUUID;
                item.PushConsts.Model = skin.WorldTransform;
                item.PrevWorldTransform = prevSkinWorld;
                item.ContinuityEpoch = skin.ContinuityEpoch;
                item.HasSkinMotionHistory = hasSkinMotion;
                item.DistanceSq = distanceSq;

                if (!resolveItemMaterial(skin.EntityID, subMat, skin.WorldTransform, true, item)) {
                    return false;
                }

                const bool isTransparent = (item.SurfaceType == Kite::SurfaceType::Transparent ||
                                            item.SurfaceType == Kite::SurfaceType::Additive);
                const uint8_t subMask = isTransparent
                    ? RenderSkinInstance::kSurfaceMaskTransparent
                    : RenderSkinInstance::kSurfaceMaskOpaqueCutout;
                if ((skin.CaptureSurfaceMask & subMask) == 0u) {
                    continue;
                }
                if (isTransparent) {
                    ++outList.Stats.TotalTransparentCandidates;
                } else {
                    ++outList.Stats.TotalOpaqueCandidates;
                }

                if (!visibleInFrustum) {
                    if (isTransparent) {
                        ++outList.Stats.CulledTransparentCount;
                    } else {
                        ++outList.Stats.CulledOpaqueCount;
                    }
                    if (!isTransparent && retainCulledForDDGI) {
                        outList.CulledMaterialRecords.push_back({entityID, false, item.UseCustomShader, item.Surface, item.TextureRequests});
                        outList.DDGIOpaqueCulledQueue.push_back(std::move(item));
                    } else {
                        outList.CulledMaterialRecords.push_back({entityID, isTransparent, item.UseCustomShader, std::move(item.Surface), std::move(item.TextureRequests)});
                    }
                    continue;
                }

                std::optional<DrawItem> outgoingCompanion;
                if (skinSelection.has_value() && skinSelection->IsTransitioning && lodPolicy.EnableTemporalDither &&
                    outgoingSkinnedMesh && outgoingSkinnedMesh->IsValid()) {
                    const bool allowComplementaryDither = !item.UseCustomShader &&
                        (!isTransparent || lodPolicy.BlendedPolicy == BlendedLODTransitionPolicy::ComplementaryScreenDither);
                    if (allowComplementaryDither) {
                        const float temporalPhase = viewCtx.GetCurrentLODTemporalPhase();
                        const float seedF = static_cast<float>(skinSelection->TransitionSeed & 255u);
                        item.LODDitherParams = glm::vec4(1.0f, skinSelection->TransitionProgress, seedF, temporalPhase);
                        DrawItem companion = item;
                        companion.SkinnedMesh = outgoingSkinnedMesh;
                        companion.LODIndex = skinSelection->OutgoingLOD;
                        const size_t outSubCount = std::max<size_t>(1, outgoingSkinnedMesh->GetSubmeshCount());
                        companion.SubmeshIndex = static_cast<uint32_t>(std::min(subIdx, outSubCount - 1u));
                        companion.LODDitherParams = glm::vec4(-1.0f, skinSelection->TransitionProgress, seedF, temporalPhase);
                        outgoingCompanion = std::move(companion);
                    } else if (skinSelection->TransitionProgress < 0.5f) {
                        item.SkinnedMesh = outgoingSkinnedMesh;
                        item.LODIndex = skinSelection->OutgoingLOD;
                        const size_t outSubCount = std::max<size_t>(1, outgoingSkinnedMesh->GetSubmeshCount());
                        item.SubmeshIndex = static_cast<uint32_t>(std::min(subIdx, outSubCount - 1u));
                    }
                }

                if (isTransparent) {
                    outList.TransparentQueue.push_back(std::move(item));
                    if (outgoingCompanion) outList.TransparentQueue.push_back(std::move(*outgoingCompanion));
                } else {
                    outList.OpaqueQueue.push_back(std::move(item));
                    if (outgoingCompanion) outList.OpaqueQueue.push_back(std::move(*outgoingCompanion));
                }
            }
        }
        return true;
    }

    void SceneDrawListBuilder::SortOpaqueQueue(SceneDrawList& list) {
        std::sort(list.OpaqueQueue.begin(), list.OpaqueQueue.end(), [](const DrawItem& a, const DrawItem& b) {
            if (a.HandledByVisibilityBuffer != b.HandledByVisibilityBuffer) return !a.HandledByVisibilityBuffer;
            if (a.RenderQueue != b.RenderQueue) return a.RenderQueue < b.RenderQueue;
            if (a.UseCustomShader != b.UseCustomShader) return !a.UseCustomShader;
            if (a.IsSkinned != b.IsSkinned) return !a.IsSkinned;
            if (a.PreparedPipeline != b.PreparedPipeline) {
                return reinterpret_cast<uintptr_t>(a.PreparedPipeline) < reinterpret_cast<uintptr_t>(b.PreparedPipeline);
            }
            if (a.UseCustomShader) {
                const uint64_t aGen = a.CustomGeneration ? a.CustomGeneration->GenerationID : 0ull;
                const uint64_t bGen = b.CustomGeneration ? b.CustomGeneration->GenerationID : 0ull;
                if (aGen != bGen) return aGen < bGen;
            }
            if (a.DrawResourceIndex != b.DrawResourceIndex) return a.DrawResourceIndex < b.DrawResourceIndex;
            const auto aVert = a.IsSkinned ? (a.SkinnedMesh ? a.SkinnedMesh->GetVertexHandle().Slot : UINT32_MAX) : (a.Mesh ? a.Mesh->GetVertexHandle().Slot : UINT32_MAX);
            const auto bVert = b.IsSkinned ? (b.SkinnedMesh ? b.SkinnedMesh->GetVertexHandle().Slot : UINT32_MAX) : (b.Mesh ? b.Mesh->GetVertexHandle().Slot : UINT32_MAX);
            if (aVert != bVert) return aVert < bVert;
            const auto aIdx = a.IsSkinned ? (a.SkinnedMesh ? a.SkinnedMesh->GetIndexHandle().Slot : UINT32_MAX) : (a.Mesh ? a.Mesh->GetIndexHandle().Slot : UINT32_MAX);
            const auto bIdx = b.IsSkinned ? (b.SkinnedMesh ? b.SkinnedMesh->GetIndexHandle().Slot : UINT32_MAX) : (b.Mesh ? b.Mesh->GetIndexHandle().Slot : UINT32_MAX);
            if (aIdx != bIdx) return aIdx < bIdx;
            if (!a.IsSkinned && a.LODIndex != b.LODIndex) return a.LODIndex < b.LODIndex;
            if (a.SubmeshIndex != b.SubmeshIndex) return a.SubmeshIndex < b.SubmeshIndex;
            if (a.DistanceSq != b.DistanceSq) return a.DistanceSq < b.DistanceSq;
            return static_cast<uint32_t>(a.DiagnosticEntity) < static_cast<uint32_t>(b.DiagnosticEntity);
        });
    }

    void SceneDrawListBuilder::SortTransparentQueue(SceneDrawList& list) {
        std::sort(list.TransparentQueue.begin(), list.TransparentQueue.end(), [](const DrawItem& a, const DrawItem& b) {
            if (a.RenderQueue != b.RenderQueue) return a.RenderQueue < b.RenderQueue;
            if (a.DistanceSq != b.DistanceSq) return a.DistanceSq > b.DistanceSq;
            if (a.UseCustomShader != b.UseCustomShader) return !a.UseCustomShader;
            if (a.IsSkinned != b.IsSkinned) return !a.IsSkinned;
            if (a.PreparedPipeline != b.PreparedPipeline) {
                return reinterpret_cast<uintptr_t>(a.PreparedPipeline) < reinterpret_cast<uintptr_t>(b.PreparedPipeline);
            }
            if (a.DrawResourceIndex != b.DrawResourceIndex) return a.DrawResourceIndex < b.DrawResourceIndex;
            if (a.SubmeshIndex != b.SubmeshIndex) return a.SubmeshIndex < b.SubmeshIndex;
            return static_cast<uint32_t>(a.DiagnosticEntity) < static_cast<uint32_t>(b.DiagnosticEntity);
        });
    }

    bool SceneDrawListBuilder::PrepareOpaqueBatches(ViewContext& viewCtx, SceneDrawList& list) {
        list.OpaqueBatches.clear();
        list.Stats.OpaqueBatchCount = 0;
        list.Stats.OpaqueInstancedDrawsSaved = 0;
        const size_t total = list.OpaqueQueue.size();
        size_t i = 0;
        uint32_t batchBufferSlot = 0;
        while (i < total) {
            const auto& first = list.OpaqueQueue[i];
            if (first.HandledByVisibilityBuffer || first.HandledByGPUIndirect) {
                ++i;
                continue;
            }
            size_t end = i + 1;
            while (end < total && CanShareInstanceBatch(first, list.OpaqueQueue[end], static_cast<uint32_t>(end - i))) {
                ++end;
            }
            const uint32_t count = static_cast<uint32_t>(end - i);
            RHIBuffer* instanceCB = nullptr;
            if (count > 1) {
                instanceCB = viewCtx.PreparePassUniform("InstanceBatch_" + std::to_string(batchBufferSlot++), sizeof(RHIBatchInstanceConstants));
                if (!instanceCB) return false;
                RHIBatchInstanceConstants data{};
                data.BatchInfo.x = count;
                for (uint32_t inst = 0; inst < count; ++inst) {
                    data.Models[inst] = list.OpaqueQueue[i + inst].PushConsts.Model;
                }
                if (!instanceCB->UpdateData(&data, sizeof(data))) return false;
                list.Stats.OpaqueInstancedDrawsSaved += (count - 1u);
            }
            list.OpaqueBatches.push_back({static_cast<uint32_t>(i), count, instanceCB});
            i = end;
        }
        list.Stats.OpaqueBatchCount = static_cast<uint32_t>(list.OpaqueBatches.size());
        return true;
    }

    bool SceneDrawListBuilder::DeclareOpaqueBatches(RenderGraph& graph, std::string_view passName, const SceneDrawList& list) {
        for (const auto& batch : list.OpaqueBatches) {
            if (batch.InstanceCB && !graph.DeclareRead(passName, batch.InstanceCB->GetCBV())) {
                return false;
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::DeclarePreOpaqueBatches(RenderGraph& graph, std::string_view passName, const SceneDrawList& list) {
        return DeclareOpaqueBatches(graph, passName, list);
    }

    bool SceneDrawListBuilder::PopulateBuiltinMaterialResource(ResolvedSurface& surface,
                                                             MaterialDrawResources& resource,
                                                             bool refractionReady,
                                                             const BuiltinMaterialBindContext& ctx,
                                                             const RHIObjectPushConstants* cutoutParams,
                                                             float subsurfaceObjectKey,
                                                             const glm::vec4& lodDitherParams,
                                                             uint32_t decalReceiverMask,
                                                             bool isSkinned) const {
        if (!ctx.ForwardDescriptorPool || !ctx.MaterialTextures ||
            !ctx.IrradianceSRV || !ctx.PrefilterSRV || !ctx.BrdfLUTSRV ||
            !ctx.CascadeShadowSRV || !ctx.LocalShadowSRV) {
            return false;
        }
        RHIMaterialConstants materialData = surface.ToMaterialConstants();
        materialData.Reserved[0] = lodDitherParams;
        std::memcpy(&materialData.Reserved[1].x, &decalReceiverMask, sizeof(uint32_t));
        materialData.Reserved[1].y = isSkinned ? 2.0f : 1.0f;
        const float emissiveStrength =
            glm::max(surface.EmissionColor.r, std::max(surface.EmissionColor.g, surface.EmissionColor.b)) *
            surface.EmissionIntensity;
        if (cutoutParams) {
            materialData.Reserved[2] = glm::vec4(cutoutParams->MaterialExtra.x, cutoutParams->MaterialExtra.y, emissiveStrength, 0.0f);
            materialData.Reserved[3] = glm::vec4(cutoutParams->ColorPrimary.a, cutoutParams->MaterialExtra.z,
                                                 cutoutParams->MaterialExtra.w, cutoutParams->Params.x);
        } else {
            materialData.Reserved[2] = glm::vec4(0.0f, 0.0f, emissiveStrength, 0.0f);
            materialData.Reserved[3] = glm::vec4(surface.BaseColor.a, surface.AlphaCutoff,
                                                 static_cast<float>(surface.Surface), 1.0f);
        }
        materialData.Reserved[2].w = subsurfaceObjectKey;
        resource.IsReactive = (surface.Surface == SurfaceType::Transparent ||
                               surface.Surface == SurfaceType::Additive ||
                               emissiveStrength > 1.0f ||
                               std::abs(lodDitherParams.x) > 0.5f);

        std::vector<nri::Descriptor*> srvs(kForwardTextureCount);
        uint32_t effectiveFlags = materialData.Flags.x;
        if (!ResolveBuiltinTextureBindings(surface, ctx.MaterialTextures, ctx.FeedbackFilter, resource.Textures, effectiveFlags)) {
            return false;
        }
        materialData.Flags.x = effectiveFlags;
        for (uint32_t slot = 0; slot < static_cast<uint32_t>(RHITextureSlot::Count); ++slot) {
            srvs[slot < 6 ? slot : slot + 3] = resource.Textures[slot]->GetSRV();
        }
        srvs[6] = ctx.IrradianceSRV;
        srvs[7] = ctx.PrefilterSRV;
        srvs[8] = ctx.BrdfLUTSRV;
        srvs[13] = (refractionReady && ctx.OpaqueSceneColor) ? ctx.OpaqueSceneColor->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
        srvs[14] = (refractionReady && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
        srvs[15] = ctx.CascadeShadowSRV;
        srvs[16] = ctx.LocalShadowSRV;
        materialData.RefractionFrame = glm::vec4(static_cast<float>(ctx.Width), static_cast<float>(ctx.Height),
                                                 refractionReady ? 1.0f : 0.0f, 0.0f);
        if (!ctx.ForwardDescriptorPool->UpdateTextureRange(resource.Set, 0, 0, srvs)) return false;
        if (!resource.Constants.UpdateData(&materialData, sizeof(materialData))) return false;
        return true;
    }

    bool SceneDrawListBuilder::PrepareQueueResources(RenderGraph& graph,
                                                     std::string_view passName,
                                                     std::vector<DrawItem>& queue,
                                                     bool refractionReady,
                                                     const SceneDrawPrepareContext& ctx,
                                                     ViewContext& viewCtx,
                                                     std::string* outError) {
        if (!ctx.Device || !ctx.ForwardPipelineLayout || !ctx.ForwardDescriptorPool ||
            !ctx.MaterialTextures || !ctx.CreateBuiltinPipeline) {
            if (outError) *outError = "invalid scene draw preparation context";
            return false;
        }
        BuiltinMaterialBindContext builtinCtx;
        builtinCtx.MaterialTextures = ctx.MaterialTextures;
        builtinCtx.FeedbackFilter = ctx.FeedbackFilter;
        builtinCtx.ForwardDescriptorPool = ctx.ForwardDescriptorPool;
        builtinCtx.IrradianceSRV = ctx.IrradianceSRV;
        builtinCtx.PrefilterSRV = ctx.PrefilterSRV;
        builtinCtx.BrdfLUTSRV = ctx.BrdfLUTSRV;
        builtinCtx.OpaqueSceneColor = ctx.OpaqueSceneColor;
        builtinCtx.OpaqueSceneDepth = ctx.OpaqueSceneDepth;
        builtinCtx.CascadeShadowSRV = ctx.CascadeShadowSRV;
        builtinCtx.LocalShadowSRV = ctx.LocalShadowSRV;
        builtinCtx.Width = ctx.Width;
        builtinCtx.Height = ctx.Height;

        const bool reflectionMRT = ctx.UseSSR || ctx.UsePlanarResolve;
        const bool transparent = (passName == "Transparent");
        const bool stage1PassActive = (ctx.Stage1PreOpaqueActive || ctx.DepthPrepassActive) && !transparent;
        const std::string_view kStage1PassName = ctx.Stage1PreOpaqueActive
            ? std::string_view("PreOpaqueReceiverPrep")
            : std::string_view("ForwardDepthPrepass");
        std::unordered_map<MaterialDedupeKey, CachedBuiltinSlot, MaterialDedupeKeyHash> builtinCache;

        for (auto& item : queue) {
            item.Stage1PreparedPipeline = nullptr;
            item.Stage1PipelineLease = {};
            item.Stage1FallbackBuiltinResourceIndex = UINT32_MAX;
            item.SkipStage1OrDepthPrepass = false;
            const bool useStage1Item = stage1PassActive && item.DepthWrite;

            if (item.IsSkinned) {
                if (!item.SkinnedMesh || !DeclareSkinnedMesh(graph, *ctx.Device, passName, *item.SkinnedMesh) ||
                    (useStage1Item && !DeclareSkinnedMesh(graph, *ctx.Device, kStage1PassName, *item.SkinnedMesh))) {
                    if (outError) *outError = graph.GetError().empty() ? "skinned mesh unavailable" : graph.GetError();
                    return false;
                }
            } else if (!item.Mesh || !DeclareMesh(graph, *ctx.Device, passName, *item.Mesh) ||
                       (useStage1Item && !DeclareMesh(graph, *ctx.Device, kStage1PassName, *item.Mesh))) {
                if (outError) *outError = graph.GetError().empty() ? "mesh unavailable" : graph.GetError();
                return false;
            }

            bool customReady = false;
            if (item.UseCustomShader && item.CustomGeneration) {
                auto prepareCustom = [&](bool forceFixedSlot) -> bool {
                    const auto& generation = *item.CustomGeneration;
                    const bool supportsFog = std::any_of(generation.Reflection.ConstantBuffers.begin(),
                        generation.Reflection.ConstantBuffers.end(), [](const auto& buffer) {
                            return buffer.Name == "VolumetricFogConstants" && IsMaterialSurfaceEngineBuffer(buffer);
                        });
                    if (ctx.UseFog && transparent && !supportsFog) {
                        viewCtx.Diagnostics().AddFallback("froxel_custom_transparency_unsupported: custom shader has no fog surface contract");
                    }
                    const bool sssMRT = ctx.UseSSS && item.SurfaceType < SurfaceType::Transparent;

                    auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
                    bool tryBindless = !forceFixedSlot && ctx.EnableBindlessMaterials && bindlessReg.IsInitialized() &&
                        generation.HasBindlessPass && !item.IsSkinned &&
                        item.SurfaceType != SurfaceType::Additive && !reflectionMRT && !sssMRT;
                    if (!forceFixedSlot && ctx.EnableBindlessMaterials &&
                        item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph && !item.IsSkinned &&
                        item.SurfaceType != SurfaceType::Additive && !tryBindless) {
                        viewCtx.Diagnostics().AddFallback(
                            "BINDLESS_GRAPH_INELIGIBLE: Material Graph routed to fixed-slot space1 Forward path");
                    } else if (tryBindless) {
                        const uint32_t maxAllowed = RHI::RHIBindlessRegistry::MaxMaterialGraphTexturesForTier(
                            bindlessReg.GetTierBudget().Tier);
                        if (item.TextureRequests.size() > maxAllowed || item.TextureRequests.size() > 8u) {
                            tryBindless = false;
                            viewCtx.Diagnostics().AddFallback(
                                "BINDLESS_TIER_DOWNGRADE: Material Graph texture count exceeds active bindless tier; using fixed-slot space1");
                        }
                    }

                    std::vector<std::shared_ptr<const RHITexture>> resolvedTextures;
                    if (!ResolveCustomTextureRequests(item.Surface, item.TextureRequests, ctx.MaterialTextures,
                                                      ctx.FeedbackFilter, viewCtx, resolvedTextures)) {
                        return false;
                    }

                    struct alignas(16) BindlessGraphIndicesCBData {
                        uint32_t Tex[8]{};
                        uint32_t Smp[8]{};
                    } bindlessIndices{};
                    if (tryBindless && !item.TextureRequests.empty()) {
                        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
                        nri::Descriptor* whiteSRV = whiteTex ? whiteTex->GetSRV() : nullptr;
                        for (size_t ti = 0; ti < item.TextureRequests.size() && ti < 8u; ++ti) {
                            const auto& req = item.TextureRequests[ti];
                            const auto& texPtr = resolvedTextures[ti];
                            const uint32_t prevExh = bindlessReg.GetDiagnostics().CapacityExhaustions;
                            const auto handle = (texPtr && texPtr->IsValid())
                                ? bindlessReg.RegisterTextureHandle(*texPtr)
                                : RHI::BindlessResourceHandle{};
                            const uint32_t postExh = bindlessReg.GetDiagnostics().CapacityExhaustions;
                            if (!handle.IsValid() || postExh > prevExh ||
                                (texPtr && texPtr->GetSRV() != whiteSRV && handle.Index == RHI::RHIBindlessRegistry::FallbackWhiteIndex)) {
                                tryBindless = false;
                                viewCtx.Diagnostics().AddFallback(
                                    "BINDLESS_SLOT_EXHAUSTION: space9 texture slots exhausted; falling back to fixed-slot space1");
                                break;
                            }
                            const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
                            bindlessIndices.Tex[slot] = handle.Index;
                            uint32_t smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex;
                            for (const auto& sp : generation.BindingPlan.Samplers) {
                                if (sp.Address == ShaderAddress{ 1u, req.Address.RegisterIndex }) {
                                    switch (sp.Policy) {
                                        case ShaderSamplerPolicy::LinearClamp:  smpIdx = RHI::RHIBindlessRegistry::SamplerLinearClampIndex; break;
                                        case ShaderSamplerPolicy::LinearRepeat: smpIdx = RHI::RHIBindlessRegistry::SamplerLinearRepeatIndex; break;
                                        case ShaderSamplerPolicy::PointClamp:   smpIdx = RHI::RHIBindlessRegistry::SamplerPointClampIndex; break;
                                        case ShaderSamplerPolicy::PointRepeat:  smpIdx = RHI::RHIBindlessRegistry::SamplerPointRepeatIndex; break;
                                        default:                                smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex; break;
                                    }
                                    break;
                                }
                            }
                            bindlessIndices.Smp[slot] = smpIdx;
                        }
                    }

                    nri::Pipeline* prepPipeline = nullptr;
                    std::shared_ptr<RHI::RHIPipelineLayout> prepLayout;
                    const RHI::RHIAutoPipelineLayout* prepLayoutDesc = nullptr;
                    bool prepUseBindless = false;
                    if (useStage1Item) {
                        if (ctx.Stage1PreOpaqueActive) {
                            if (tryBindless && generation.HasBindlessReceiverPrepPass &&
                                generation.BindlessReceiverPrepPipelineLayout &&
                                generation.BindlessReceiverPrepPipelineLayout->IsValid()) {
                                prepPipeline = CreateCustomReceiverPrepPipeline(
                                    generation, ctx.DepthFormat, ctx.SampleCount, item.CullMode,
                                    ctx.ReverseWinding, false, true);
                                if (prepPipeline) {
                                    prepLayout = generation.BindlessReceiverPrepPipelineLayout;
                                    prepLayoutDesc = &generation.BindlessReceiverPrepLayoutDescription;
                                    prepUseBindless = true;
                                }
                            }
                            if (!prepPipeline && generation.HasReceiverPrepPass) {
                                const auto& candidatePrepLayout = item.IsSkinned
                                    ? generation.SkinnedReceiverPrepPipelineLayout
                                    : generation.ReceiverPrepPipelineLayout;
                                if (candidatePrepLayout && candidatePrepLayout->IsValid()) {
                                    prepPipeline = CreateCustomReceiverPrepPipeline(
                                        generation, ctx.DepthFormat, ctx.SampleCount, item.CullMode,
                                        ctx.ReverseWinding, item.IsSkinned, false);
                                    if (prepPipeline) {
                                        prepLayout = candidatePrepLayout;
                                        prepLayoutDesc = item.IsSkinned
                                            ? &generation.SkinnedReceiverPrepLayoutDescription
                                            : &generation.ReceiverPrepLayoutDescription;
                                        prepUseBindless = false;
                                    }
                                }
                            }
                        } else if (ctx.DepthPrepassActive) {
                            const bool isCutout = (item.SurfaceType == SurfaceType::Cutout);
                            if (tryBindless) {
                                const bool hasBindlessDepth = !isCutout
                                    ? (generation.HasBindlessPass &&
                                       generation.BindlessPipelineLayout &&
                                       generation.BindlessPipelineLayout->IsValid())
                                    : (generation.HasBindlessDepthOnlyPass &&
                                       generation.BindlessDepthOnlyPipelineLayout &&
                                       generation.BindlessDepthOnlyPipelineLayout->IsValid());
                                if (hasBindlessDepth) {
                                    prepPipeline = CreateCustomDepthOnlyPipeline(
                                        generation, ctx.DepthFormat, ctx.SampleCount, item.SurfaceType,
                                        item.CullMode, ctx.ReverseWinding, false, true);
                                    if (prepPipeline) {
                                        prepLayout = isCutout
                                            ? generation.BindlessDepthOnlyPipelineLayout
                                            : generation.BindlessPipelineLayout;
                                        prepLayoutDesc = isCutout
                                            ? &generation.BindlessDepthOnlyLayoutDescription
                                            : &generation.BindlessLayoutDescription;
                                        prepUseBindless = true;
                                    }
                                }
                            }
                            if (!prepPipeline) {
                                const bool hasNonBindlessDepth = !isCutout
                                    ? (!item.IsSkinned || generation.HasSkinnedPass)
                                    : generation.HasDepthOnlyPass;
                                const auto& candidatePrepLayout = isCutout
                                    ? (item.IsSkinned ? generation.SkinnedDepthOnlyPipelineLayout : generation.DepthOnlyPipelineLayout)
                                    : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
                                if (hasNonBindlessDepth && candidatePrepLayout && candidatePrepLayout->IsValid()) {
                                    prepPipeline = CreateCustomDepthOnlyPipeline(
                                        generation, ctx.DepthFormat, ctx.SampleCount, item.SurfaceType,
                                        item.CullMode, ctx.ReverseWinding, item.IsSkinned, false);
                                    if (prepPipeline) {
                                        prepLayout = candidatePrepLayout;
                                        prepLayoutDesc = isCutout
                                            ? (item.IsSkinned
                                                ? &generation.SkinnedDepthOnlyLayoutDescription
                                                : &generation.DepthOnlyLayoutDescription)
                                            : (item.IsSkinned
                                                ? &generation.SkinnedLayoutDescription
                                                : &generation.LayoutDescription);
                                        prepUseBindless = false;
                                    }
                                }
                            }
                        }
                    }

                    nri::Pipeline* pipeline = nullptr;
                    bool useBindlessGraph = false;
                    const bool stage1Equal = useStage1Item && prepPipeline != nullptr;
                    if (tryBindless) {
                        nri::Pipeline* candidateBindless = CreateCustomMaterialPipeline(
                            generation, ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                            item.SurfaceType, item.CullMode, useStage1Item ? false : item.DepthWrite,
                            false, false, ctx.ReverseWinding, false, false, true, stage1Equal);
                        if (candidateBindless && generation.BindlessPipelineLayout && generation.BindlessPipelineLayout->IsValid()) {
                            pipeline = candidateBindless;
                            useBindlessGraph = true;
                        }
                    }
                    if (!useBindlessGraph) {
                        pipeline = CreateCustomMaterialPipeline(
                            generation, ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                            item.SurfaceType, item.CullMode, useStage1Item ? false : item.DepthWrite,
                            false, reflectionMRT && item.SurfaceType < SurfaceType::Transparent,
                            ctx.ReverseWinding, sssMRT, item.IsSkinned, false, stage1Equal);
                    }
                    const auto& customLayout = useBindlessGraph ? generation.BindlessPipelineLayout
                                                                : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
                    const auto& customLayoutDesc = useBindlessGraph ? generation.BindlessLayoutDescription
                                                                    : (item.IsSkinned ? generation.SkinnedLayoutDescription : generation.LayoutDescription);
                    const auto& customReflection = useBindlessGraph ? generation.BindlessReflection : generation.Reflection;
                    if (!pipeline || !customLayout || !customLayout->IsValid()) return false;

                    auto& customDraws = ActiveCustomDraws();
                    if (m_CustomDrawCursor == customDraws.size()) {
                        customDraws.push_back(std::make_unique<CustomDrawResources>());
                    }
                    item.DrawResourceIndex = static_cast<uint32_t>(m_CustomDrawCursor);
                    auto& resource = *customDraws[m_CustomDrawCursor++];
                    auto* customPool = m_CustomDescriptorRing.GetActivePool();
                    if (!customPool || !customPool->IsValid()) return false;
                    resource.Generation = item.CustomGeneration;
                    resource.Textures = std::move(resolvedTextures);
                    resource.Sets.clear();
                    resource.Stage1Sets.clear();
                    resource.Stage1Pipeline = nullptr;
                    resource.Stage1Layout = nullptr;
                    resource.Stage1PipelineLease = {};
                    resource.Stage1UsesFallback = false;

                    auto buffers = item.PackedConstants.Buffers;
                    for (const auto& reflected : customReflection.ConstantBuffers) {
                        if (reflected.Name == "EngineRefraction" && reflected.Space == 0 && reflected.BindPoint == 9) {
                            const bool exists = std::any_of(buffers.begin(), buffers.end(), [](const auto& b) {
                                return b.Address == ShaderAddress{0, 9};
                            });
                            if (!exists) {
                                const glm::vec4 frameData(static_cast<float>(ctx.Width), static_cast<float>(ctx.Height),
                                                          refractionReady ? 1.0f : 0.0f,
                                                          static_cast<float>(static_cast<uint8_t>(item.SurfaceType)));
                                std::vector<uint8_t> bytes(sizeof(frameData), 0);
                                std::memcpy(bytes.data(), &frameData, sizeof(frameData));
                                buffers.push_back({"EngineRefraction", ShaderAddress{0, 9}, std::move(bytes)});
                            }
                            break;
                        }
                    }
                    if (item.IsSkinned) {
                        const bool hasSkinCB = std::any_of(buffers.begin(), buffers.end(), [](const auto& b) {
                            return b.Address == ShaderAddress{0, 10};
                        });
                        if (!hasSkinCB) {
                            RHI::RHISkinnedDrawConstants skinCB{};
                            skinCB.CurrPaletteOffset = item.SkinCurrPaletteOffset;
                            skinCB.PrevPaletteOffset = item.SkinPrevPaletteOffset;
                            skinCB.JointCount = item.SkinJointCount;
                            skinCB.Flags = item.SkinFlags;
                            std::vector<uint8_t> bytes(sizeof(skinCB), 0);
                            std::memcpy(bytes.data(), &skinCB, sizeof(skinCB));
                            buffers.push_back({"SkinnedDrawConstants", ShaderAddress{0, 10}, std::move(bytes)});
                        }
                    }
                    resource.ConstantBuffers.resize(buffers.size());
                    for (size_t i = 0; i < buffers.size(); ++i) {
                        const auto size = (buffers[i].Bytes.size() + 255u) & ~size_t(255u);
                        auto& buffer = resource.ConstantBuffers[i];
                        if ((!buffer.IsValid() || buffer.GetDesc().Size < size) &&
                            !buffer.Init(RHIBufferDesc::Constant(size, RHIMemoryLocation::HostUpload, "CustomMaterialBuffer"))) {
                            return false;
                        }
                        if (!buffer.UpdateData(buffers[i].Bytes.data(), buffers[i].Bytes.size())) return false;
                    }
                    if ((useBindlessGraph || prepUseBindless) && !item.TextureRequests.empty()) {
                        if ((!resource.BindlessIndicesCB.IsValid() || resource.BindlessIndicesCB.GetDesc().Size < 256u) &&
                            !resource.BindlessIndicesCB.Init(RHIBufferDesc::Constant(256u, RHIMemoryLocation::HostUpload, "BindlessGraphIndices"))) {
                            return false;
                        }
                        if (!resource.BindlessIndicesCB.UpdateData(&bindlessIndices, sizeof(bindlessIndices))) return false;
                    }
                    if (ctx.Stage1PreOpaqueActive && useStage1Item && prepPipeline) {
                        if ((!resource.DecalReceiverCB.IsValid() || resource.DecalReceiverCB.GetDesc().Size < 256u) &&
                            !resource.DecalReceiverCB.Init(RHIBufferDesc::Constant(256u, RHIMemoryLocation::HostUpload, "CustomDecalReceiverCB"))) {
                            return false;
                        }
                        const glm::uvec4 receiverData(item.DecalReceiverMask, item.IsSkinned ? 2u : 1u, 0u, 0u);
                        if (!resource.DecalReceiverCB.UpdateData(&receiverData, sizeof(receiverData))) return false;
                    }

                    auto populateSets = [&](const RHIPipelineLayout& targetLayout,
                                            const RHIAutoPipelineLayout& targetLayoutDesc,
                                            std::vector<nri::DescriptorSet*>& outSets,
                                            bool targetUsesBindless,
                                            bool forStage1,
                                            bool safePrepassSpace4,
                                            const std::vector<nri::DescriptorSet*>* reuseNonSpace4 = nullptr) -> bool {
                        for (size_t setIndex = 0; setIndex < targetLayoutDesc.DescriptorSets.size(); ++setIndex) {
                            const auto& description = targetLayoutDesc.DescriptorSets[setIndex];
                            if (reuseNonSpace4 && description.RegisterSpace != 4u &&
                                !(forStage1 && description.RegisterSpace == 2u) &&
                                setIndex < reuseNonSpace4->size()) {
                                outSets.push_back((*reuseNonSpace4)[setIndex]);
                                continue;
                            }
                            if (description.RegisterSpace == 9u && targetUsesBindless) {
                                const size_t ringSlot = m_CustomDescriptorRing.GetActiveSlotIndex();
                                if (ringSlot >= m_CustomSpace9Sets.size()) m_CustomSpace9Sets.resize(ringSlot + 1u);
                                auto& cached = m_CustomSpace9Sets[ringSlot][&targetLayout];
                                const uint32_t currentTexCount = bindlessReg.GetDiagnostics().ActiveTextures2D;
                                if (!cached.Set) {
                                    cached.Set = customPool->AllocateDescriptorSet(targetLayout, static_cast<uint32_t>(setIndex));
                                    if (!cached.Set) {
                                        return false;
                                    }
                                    cached.ActiveTexCount = UINT32_MAX;
                                }
                                if (cached.ActiveTexCount != currentTexCount) {
                                    if (!bindlessReg.PopulateSpace9DescriptorSet(*customPool, cached.Set)) {
                                        return false;
                                    }
                                    cached.ActiveTexCount = currentTexCount;
                                }
                                outSets.push_back(cached.Set);
                                continue;
                            }
                            auto* set = customPool->AllocateDescriptorSet(targetLayout, static_cast<uint32_t>(setIndex));
                            if (!set) return false;
                            outSets.push_back(set);
                            for (size_t rangeIndex = 0; rangeIndex < description.Ranges.size(); ++rangeIndex) {
                                const auto& range = description.Ranges[rangeIndex];
                                nri::Descriptor* descriptor = nullptr;
                                const ShaderAddress address{ description.RegisterSpace, range.baseRegisterIndex };
                                if (range.descriptorType == nri::DescriptorType::CONSTANT_BUFFER) {
                                    if (forStage1 && address == ShaderAddress{0, 9}) {
                                        descriptor = resource.DecalReceiverCB.GetCBV();
                                    } else {
                                        for (size_t i = 0; i < buffers.size(); ++i) {
                                            if (buffers[i].Address == address) descriptor = resource.ConstantBuffers[i].GetCBV();
                                        }
                                    }
                                    if (!descriptor && targetUsesBindless && address == ShaderAddress{0, 3}) {
                                        descriptor = resource.BindlessIndicesCB.GetCBV();
                                    }
                                    if (!descriptor && address == ShaderAddress{3, 0}) descriptor = ctx.LightCBV;
                                    if (!descriptor && address == ShaderAddress{0, 4}) descriptor = ctx.CascadeShadowCBV;
                                    if (!descriptor && address == ShaderAddress{0, 5}) descriptor = ctx.LocalShadowCBV;
                                    if (!descriptor && address == ShaderAddress{0, 6}) descriptor = ctx.ReflectionProbeCBV;
                                    if (!descriptor && address == ShaderAddress{0, 8}) descriptor = ctx.ActiveForwardDDGICBV;
                                    if (!descriptor && address == ShaderAddress{0, 12}) descriptor = ctx.WindCBV;
                                    if (!descriptor && address == ShaderAddress{2, 13}) {
                                        descriptor = forStage1 ? ctx.FallbackVSMCBV : ctx.VSMReceiverCBV;
                                    }
                                    if (!descriptor && supportsFog && address == ShaderAddress{0, 7}) {
                                        descriptor = !transparent ? ctx.DisabledFogCBV
                                            : (item.SurfaceType == SurfaceType::Additive ? ctx.AdditiveFogCBV : ctx.TransparentFogCBV);
                                    }
                                } else if (range.descriptorType == nri::DescriptorType::STRUCTURED_BUFFER) {
                                    if (item.IsSkinned && address == ShaderAddress{6, 0}) {
                                        descriptor = ctx.SkinningPaletteSRV;
                                    } else if (address.RegisterSpace == 3) {
                                        if (address.RegisterIndex == 1) descriptor = ctx.ClusterHeaderSRV;
                                        else if (address.RegisterIndex == 2) descriptor = ctx.ClusterGridSRV;
                                        else if (address.RegisterIndex == 3) descriptor = ctx.ClusterIndicesSRV;
                                        else if (address.RegisterIndex == 4) descriptor = ctx.ClusterLightsSRV;
                                    } else if (address == ShaderAddress{2, 15}) {
                                        descriptor = forStage1 ? ctx.FallbackVSMBufferSRV : ctx.VSMPageTableSRV;
                                    } else if (address == ShaderAddress{2, 16}) {
                                        descriptor = forStage1 ? ctx.FallbackVSMBufferSRV : ctx.VSMViewsSRV;
                                    }
                                } else if (range.descriptorType == nri::DescriptorType::TEXTURE) {
                                    for (size_t i = 0; i < item.TextureRequests.size(); ++i) {
                                        if (item.TextureRequests[i].Address == address) descriptor = resource.Textures[i]->GetSRV();
                                    }
                                    if (!descriptor && supportsFog && address.RegisterSpace == 5 && address.RegisterIndex < 2) {
                                        if (transparent && ctx.UseFog) {
                                            descriptor = address.RegisterIndex == 0 ? ctx.FroxelIntegratedSRV : ctx.FroxelResolvedSRV;
                                        } else {
                                            const auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
                                            descriptor = emptyFog ? emptyFog->GetSRV() : nullptr;
                                        }
                                    }
                                    if (!descriptor && address.RegisterSpace == 4) {
                                        if (address.RegisterIndex == 0) descriptor = (!safePrepassSpace4 && ctx.UseGTAO) ? ctx.GTAOResolvedSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex == 1) descriptor = (!safePrepassSpace4 && ctx.UseGTAO && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex == 6) descriptor = ctx.AreaLightLTC ? ctx.AreaLightLTC->GetSRV() : nullptr;
                                        else if (address.RegisterIndex == 7) descriptor = ctx.UseDDGI ? ctx.DDGIIrradianceSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex == 8) descriptor = ctx.UseDDGI ? ctx.DDGIDistanceSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex >= 9 && address.RegisterIndex <= 12) {
                                            const uint32_t probeIdx = address.RegisterIndex - 9u;
                                            const auto& octTex = probeIdx < ctx.ActiveReflectionProbeOctahedrals.size()
                                                ? ctx.ActiveReflectionProbeOctahedrals[probeIdx]
                                                : std::shared_ptr<RHI::RHITexture>{};
                                            auto resolvedOct = (octTex && octTex->IsValid() && !ctx.FeedbackFilter.IsFeedbackTexture(*octTex))
                                                ? octTex : std::shared_ptr<RHI::RHITexture>{};
                                            descriptor = resolvedOct ? resolvedOct->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
                                        }
                                        else if (address.RegisterIndex == 13) descriptor = (!safePrepassSpace4 && ctx.DecalDBufferBaseColorSRV) ? ctx.DecalDBufferBaseColorSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 14) descriptor = (!safePrepassSpace4 && ctx.DecalDBufferNormalSRV) ? ctx.DecalDBufferNormalSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 15) descriptor = (!safePrepassSpace4 && ctx.DecalDBufferRoughMetalSRV) ? ctx.DecalDBufferRoughMetalSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex >= 2 && address.RegisterIndex < 2u + MaxActiveReflectionProbes) {
                                            const uint32_t probeIdx = address.RegisterIndex - 2u;
                                            const auto& probeTex = probeIdx < ctx.ActiveReflectionProbePrefilters.size()
                                                ? ctx.ActiveReflectionProbePrefilters[probeIdx]
                                                : std::shared_ptr<RHI::RHITexture>{};
                                            auto resolvedProbe = (probeTex && probeTex->IsValid() && !ctx.FeedbackFilter.IsFeedbackTexture(*probeTex))
                                                ? probeTex : RHIMaterial::GetDefaultPrefilterCubemap();
                                            descriptor = resolvedProbe ? resolvedProbe->GetSRV() : nullptr;
                                        }
                                    }
                                    if (!descriptor && address.RegisterSpace == 2) {
                                        if (address.RegisterIndex == 0) descriptor = ctx.IrradianceSRV;
                                        else if (address.RegisterIndex == 1) descriptor = ctx.PrefilterSRV;
                                        else if (address.RegisterIndex == 2) descriptor = ctx.BrdfLUTSRV;
                                        else if (address.RegisterIndex == 3) descriptor = ctx.CascadeShadowSRV;
                                        else if (address.RegisterIndex == 4) descriptor = ctx.LocalShadowSRV;
                                        else if (address.RegisterIndex == 5) descriptor = (!forStage1 && refractionReady && ctx.OpaqueSceneColor) ? ctx.OpaqueSceneColor->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 6) descriptor = (!forStage1 && refractionReady && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : ctx.CascadeShadowSRV;
                                        else if (address.RegisterIndex == 14) descriptor = forStage1 ? ctx.FallbackVSMPhysicalPagesSRV : ctx.VSMPhysicalPagesSRV;
                                    }
                                } else if (range.descriptorType == nri::DescriptorType::SAMPLER) {
                                    descriptor = m_CustomSampler.GetNative();
                                    if (address.RegisterSpace == 2 && address.RegisterIndex == 1) {
                                        descriptor = m_CustomShadowSampler.GetNative();
                                    } else if (address.RegisterSpace == 2 && (address.RegisterIndex == 0 || address.RegisterIndex == 2)) {
                                        descriptor = m_CustomPolicySamplers.at(ShaderSamplerPolicy::LinearClamp).GetNative();
                                    }
                                    for (const auto& sampler : generation.BindingPlan.Samplers) {
                                        if (sampler.Address == address && sampler.Policy != ShaderSamplerPolicy::Default) {
                                            const auto found = m_CustomPolicySamplers.find(sampler.Policy);
                                            if (found == m_CustomPolicySamplers.end()) return false;
                                            descriptor = found->second.GetNative();
                                        }
                                    }
                                }
                                if (!descriptor || range.descriptorNum != 1) return false;
                                const bool updated = (range.descriptorType == nri::DescriptorType::STRUCTURED_BUFFER)
                                    ? customPool->UpdateStructuredBuffer(set, static_cast<uint32_t>(rangeIndex), 0, descriptor)
                                    : customPool->UpdateTexture(set, static_cast<uint32_t>(rangeIndex), 0, descriptor);
                                if (!updated) return false;
                            }
                        }
                        return true;
                    };

                    if (!populateSets(*customLayout, customLayoutDesc, resource.Sets, useBindlessGraph, false, false)) {
                        return false;
                    }
                    if (!useStage1Item && !transparent && !useBindlessGraph && ctx.UseGTAO &&
                        generation.HasNormalPass && item.DepthWrite && item.SurfaceType < SurfaceType::Transparent) {
                        if (!populateSets(*customLayout, customLayoutDesc, resource.Stage1Sets, false, false, true, &resource.Sets)) {
                            return false;
                        }
                    }
                    if (useStage1Item) {
                        if (prepPipeline && prepLayout && prepLayoutDesc) {
                            const bool reuseMainSets = !ctx.Stage1PreOpaqueActive &&
                                prepLayout.get() == customLayout.get() &&
                                prepUseBindless == useBindlessGraph;
                            if (!populateSets(*prepLayout, *prepLayoutDesc, resource.Stage1Sets, prepUseBindless,
                                    ctx.Stage1PreOpaqueActive, true, reuseMainSets ? &resource.Sets : nullptr)) {
                                return false;
                            }
                            resource.Stage1Pipeline = prepPipeline;
                            resource.Stage1Layout = prepLayout.get();
                            resource.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(prepPipeline);
                            if (!resource.Stage1PipelineLease.IsLive()) return false;
                            if (ctx.Stage1PreOpaqueActive &&
                                !graph.DeclareRead(kStage1PassName, resource.DecalReceiverCB.GetCBV())) {
                                return false;
                            }
                            if (prepUseBindless && resource.BindlessIndicesCB.IsValid() &&
                                !graph.DeclareRead(kStage1PassName, resource.BindlessIndicesCB.GetCBV())) {
                                return false;
                            }
                            for (const auto& buffer : resource.ConstantBuffers) {
                                if (!graph.DeclareRead(kStage1PassName, buffer.GetCBV())) return false;
                            }
                            for (auto* set : resource.Stage1Sets) {
                                if (!graph.DeclareRead(kStage1PassName, set)) return false;
                            }
                        } else if (!ctx.Stage1PreOpaqueActive) {
                            item.SkipStage1OrDepthPrepass = true;
                        } else {
                            if (!ctx.Stage1CreateBuiltinPipeline) return false;
                            nri::Pipeline* stage1FallbackPipe = ctx.Stage1CreateBuiltinPipeline(
                                ctx.DepthFormat, ctx.SampleCount, item.CullMode, ctx.ReverseWinding, item.IsSkinned);
                            if (!stage1FallbackPipe) return false;
                            auto& materialDraws = ActiveMaterialDraws();
                            if (m_MaterialDrawCursor == materialDraws.size()) {
                                auto fbRes = std::make_unique<MaterialDrawResources>();
                                if (!fbRes->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "MaterialConstants"))) {
                                    return false;
                                }
                                fbRes->Set = ctx.ForwardDescriptorPool->AllocateDescriptorSet(*ctx.ForwardPipelineLayout, 0);
                                if (!fbRes->Set) return false;
                                materialDraws.push_back(std::move(fbRes));
                            }
                            item.Stage1FallbackBuiltinResourceIndex = static_cast<uint32_t>(m_MaterialDrawCursor);
                            auto& fbRes = *materialDraws[m_MaterialDrawCursor++];
                            if (!PopulateBuiltinMaterialResource(
                                    item.Surface, fbRes, false, builtinCtx, &item.PushConsts,
                                    0.0f, item.LODDitherParams, item.DecalReceiverMask, item.IsSkinned)) {
                                return false;
                            }
                            resource.Stage1UsesFallback = true;
                            item.Stage1PreparedPipeline = stage1FallbackPipe;
                            item.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(stage1FallbackPipe);
                            if (!item.Stage1PipelineLease.IsLive() ||
                                !graph.DeclareRead(kStage1PassName, fbRes.Constants.GetCBV()) ||
                                !graph.DeclareRead(kStage1PassName, fbRes.Set)) {
                                return false;
                            }
                        }
                    }

                    item.UseBindlessMaterialGraph = useBindlessGraph;
                    item.PreparedPipeline = pipeline;
                    item.PipelineLease = ctx.Device->GetResources().AcquireNative(pipeline);
                    if (!item.HandledByVisibilityBuffer) {
                        if (useBindlessGraph) {
                            if (ctx.AnyBindlessGraphDraws) *ctx.AnyBindlessGraphDraws = true;
                            if (ctx.BindlessGraphDrawCount) ++(*ctx.BindlessGraphDrawCount);
                        } else if (ctx.EnableBindlessMaterials && item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph) {
                            if (ctx.BindlessGraphFallbackCount) ++(*ctx.BindlessGraphFallbackCount);
                        }
                    }
                    if (useBindlessGraph && resource.BindlessIndicesCB.IsValid() &&
                        !graph.DeclareRead(passName, resource.BindlessIndicesCB.GetCBV())) {
                        return false;
                    }
                    for (const auto& buffer : resource.ConstantBuffers) {
                        if (!graph.DeclareRead(passName, buffer.GetCBV())) return false;
                    }
                    for (auto* set : resource.Sets) {
                        if (!graph.DeclareRead(passName, set)) return false;
                    }
                    return item.PipelineLease.IsLive();
                };

                const size_t savedCustomCursor = m_CustomDrawCursor;
                const size_t savedMaterialCursor = m_MaterialDrawCursor;
                customReady = prepareCustom(false);
                if (!customReady && ctx.EnableBindlessMaterials && item.CustomGeneration->HasBindlessPass && graph.GetError().empty()) {
                    m_CustomDrawCursor = savedCustomCursor;
                    m_MaterialDrawCursor = savedMaterialCursor;
                    customReady = prepareCustom(true);
                }
                if (!customReady) {
                    m_CustomDrawCursor = savedCustomCursor;
                    m_MaterialDrawCursor = savedMaterialCursor;
                }
                if (!customReady) {
                    if (!graph.GetError().empty()) {
                        if (outError) *outError = graph.GetError();
                        return false;
                    }
                    item.UseCustomShader = false;
                    item.Surface.Valid = true;
                    item.Surface.Fallback = true;
                    item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                    item.Surface.ShaderGeneration = 0;
                    item.Surface.UnsupportedFeatures = 0;
                    item.Surface.Generation = item.BaseSurfaceGeneration;
                    item.Surface.Diagnostic = "CUSTOM_DRAW_FALLBACK: pipeline/resource preparation failed; using built-in material";
                    const auto entity = static_cast<uint32_t>(item.DiagnosticEntity);
                    m_MaterialDiagnostics[entity] = item.Surface.Diagnostic;
                    if (auto feedback = m_MaterialFeedback.find(entity); feedback != m_MaterialFeedback.end()) {
                        feedback->second.Generation = 0;
                    }
                }
            }
            if (customReady) continue;

            const bool sssMRT = ctx.UseSSS && item.SurfaceType < SurfaceType::Transparent;
            const bool mainDepthWrite = useStage1Item ? false : item.DepthWrite;
            const bool mainStage1Equal = useStage1Item;
            nri::Pipeline* needed =
                (!useStage1Item && !item.IsSkinned && !ctx.ReverseWinding && !reflectionMRT && !sssMRT && ctx.SceneTargetFormat == nri::Format::RGBA16_SFLOAT &&
                 item.SurfaceType == Kite::SurfaceType::Opaque && item.CullMode == Kite::CullMode::None && item.DepthWrite &&
                 ctx.SampleCount == 1 && ctx.DefaultPipelineHDR)
                    ? ctx.DefaultPipelineHDR
                    : (!useStage1Item && !item.IsSkinned && !ctx.ReverseWinding && !reflectionMRT && !sssMRT && ctx.SceneTargetFormat == nri::Format::RGBA8_UNORM &&
                       item.SurfaceType == Kite::SurfaceType::Opaque && item.CullMode == Kite::CullMode::None && item.DepthWrite &&
                       ctx.SampleCount == 1 && ctx.DefaultPipelineSDR)
                        ? ctx.DefaultPipelineSDR
                        : ctx.CreateBuiltinPipeline(ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                              item.SurfaceType, item.CullMode, mainDepthWrite,
                              reflectionMRT && item.SurfaceType < SurfaceType::Transparent, ctx.ReverseWinding, sssMRT, item.IsSkinned,
                              mainStage1Equal);

            if (!needed) {
                if (outError) *outError = "built-in pipeline creation failed";
                return false;
            }
            nri::Pipeline* neededStage1 = nullptr;
            if (useStage1Item) {
                if (ctx.Stage1PreOpaqueActive) {
                    if (!ctx.Stage1CreateBuiltinPipeline ||
                        !(neededStage1 = ctx.Stage1CreateBuiltinPipeline(
                              ctx.DepthFormat, ctx.SampleCount, item.CullMode, ctx.ReverseWinding, item.IsSkinned))) {
                        if (outError) *outError = "built-in Stage 1 receiver prep pipeline creation failed";
                        return false;
                    }
                } else if (ctx.DepthPrepassActive) {
                    if (!ctx.DepthOnlyCreateBuiltinPipeline ||
                        !(neededStage1 = ctx.DepthOnlyCreateBuiltinPipeline(
                              ctx.DepthFormat, ctx.SampleCount, item.CullMode, ctx.ReverseWinding, item.IsSkinned))) {
                        if (outError) *outError = "built-in depth prepass pipeline creation failed";
                        return false;
                    }
                }
            }
            const MaterialDedupeKey dedupeKey = MakeMaterialDedupeKey(item, refractionReady);
            if (const auto cached = builtinCache.find(dedupeKey); cached != builtinCache.end()) {
                item.DrawResourceIndex = cached->second.DrawResourceIndex;
                for (size_t slot = 0; slot < cached->second.Textures.size(); ++slot) {
                    item.Surface.Textures[slot].Native = cached->second.Textures[slot];
                }
                item.Surface.TextureFlags = cached->second.FinalTextureFlags;
                item.Surface.Generation = cached->second.FinalizedGeneration;
                if (cached->second.Fallback && item.Surface.Diagnostic.empty()) {
                    item.Surface.Fallback = true;
                    item.Surface.Diagnostic = cached->second.Diagnostic;
                }
                item.PreparedPipeline = needed;
                item.PipelineLease = ctx.Device->GetResources().AcquireNative(needed);
                if (!item.PipelineLease.IsLive()) {
                    if (outError) *outError = "pipeline lease expired";
                    return false;
                }
                if (useStage1Item) {
                    const auto& cachedRes = *ActiveMaterialDraws()[item.DrawResourceIndex];
                    item.Stage1PreparedPipeline = neededStage1;
                    item.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(neededStage1);
                    if (!item.Stage1PipelineLease.IsLive() ||
                        !graph.DeclareRead(kStage1PassName, cachedRes.Constants.GetCBV()) ||
                        !graph.DeclareRead(kStage1PassName, cachedRes.Set)) {
                        if (outError) *outError = graph.GetError().empty() ? "Stage 1 cached pipeline/resource lease failed" : graph.GetError();
                        return false;
                    }
                }
                continue;
            }

            auto& materialDraws = ActiveMaterialDraws();
            if (m_MaterialDrawCursor == materialDraws.size()) {
                auto resource = std::make_unique<MaterialDrawResources>();
                if (!resource->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "MaterialConstants"))) {
                    if (outError) *outError = "material constant buffer init failed";
                    return false;
                }
                resource->Set = ctx.ForwardDescriptorPool->AllocateDescriptorSet(*ctx.ForwardPipelineLayout, 0);
                if (!resource->Set) {
                    KITE_CORE_ERROR("Material descriptor capacity exhausted; view rejected.");
                    if (outError) *outError = "material descriptor capacity exhausted";
                    return false;
                }
                materialDraws.push_back(std::move(resource));
            }
            item.DrawResourceIndex = static_cast<uint32_t>(m_MaterialDrawCursor);
            auto& resource = *materialDraws[m_MaterialDrawCursor++];
            if (!PopulateBuiltinMaterialResource(item.Surface, resource, refractionReady, builtinCtx, &item.PushConsts, item.SubsurfaceObjectKey, item.LODDitherParams, item.DecalReceiverMask, item.IsSkinned)) {
                if (outError) *outError = "built-in material descriptor update failed";
                return false;
            }
            item.PreparedPipeline = needed;
            item.PipelineLease = ctx.Device->GetResources().AcquireNative(needed);
            if (!item.PipelineLease.IsLive() ||
                !graph.DeclareRead(passName, resource.Constants.GetCBV()) ||
                !graph.DeclareRead(passName, resource.Set)) {
                if (outError) *outError = graph.GetError();
                return false;
            }
            if (useStage1Item) {
                item.Stage1PreparedPipeline = neededStage1;
                item.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(neededStage1);
                if (!item.Stage1PipelineLease.IsLive() ||
                    !graph.DeclareRead(kStage1PassName, resource.Constants.GetCBV()) ||
                    !graph.DeclareRead(kStage1PassName, resource.Set)) {
                    if (outError) *outError = graph.GetError().empty() ? "Stage 1 pipeline/resource lease failed" : graph.GetError();
                    return false;
                }
            }
            builtinCache.emplace(dedupeKey, CachedBuiltinSlot{
                item.DrawResourceIndex, item.Surface.Fallback, item.Surface.Diagnostic,
                resource.Textures, item.Surface.TextureFlags, item.Surface.Generation});
        }
        return true;
    }

    bool SceneDrawListBuilder::FinalizeCulledMaterialRecords(SceneDrawList& list,
                                                           bool includeTransparent,
                                                           const SceneDrawPrepareContext& ctx,
                                                           ViewContext& viewCtx) const {
        if (!ctx.MaterialTextures) return false;
        std::array<std::shared_ptr<const RHITexture>, static_cast<size_t>(RHITextureSlot::Count)> builtinTextures;
        std::vector<std::shared_ptr<const RHITexture>> customTextures;
        for (auto& culled : list.CulledMaterialRecords) {
            if (culled.Transparent && !includeTransparent) continue;
            if (culled.UseCustomShader) {
                if (!ResolveCustomTextureRequests(culled.Surface, culled.TextureRequests, ctx.MaterialTextures,
                                                  ctx.FeedbackFilter, viewCtx, customTextures)) {
                    return false;
                }
            } else {
                uint32_t effectiveFlags = culled.Surface.TextureFlags;
                if (!ResolveBuiltinTextureBindings(culled.Surface, ctx.MaterialTextures, ctx.FeedbackFilter,
                                                   builtinTextures, effectiveFlags)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::BuildDDGICaptureDraws(std::span<DrawItem> opaqueQueue,
                                                     std::span<DrawItem> culledOpaqueQueue,
                                                     const BuiltinMaterialBindContext& ctx,
                                                     const RHIPipelineLayout& forwardLayout,
                                                     RHIDescriptorPool& forwardPool,
                                                     std::vector<DDGICaptureDraw>& outDraws,
                                                     std::string* outError) {
        outDraws.clear();
        outDraws.reserve(opaqueQueue.size() + culledOpaqueQueue.size());
        size_t captureCustomDrawIdx = 0;
        const auto& materialDraws = ActiveMaterialDraws();
        auto& ddgiCaptureDraws = ActiveDDGICaptureDraws();
        auto appendDraws = [&](std::span<DrawItem> source, bool allowPreparedMaterial) -> bool {
            for (auto& item : source) {
                if (item.LODDitherParams.x < -0.5f) continue;
                if (item.IsSkinned) {
                    if (!item.SkinnedMesh || !item.SkinnedMesh->IsValid()) continue;
                } else if (!item.Mesh || !item.Mesh->IsValid()) {
                    continue;
                }
                DDGICaptureDraw draw{};
                draw.IsSkinned = item.IsSkinned;
                if (item.IsSkinned) {
                    draw.SkinnedMesh = item.SkinnedMesh.get();
                    draw.SubmeshIndex = item.SubmeshIndex;
                    draw.SkinDrawCBOffset = item.SkinDrawCBOffset;
                } else {
                    draw.Mesh = item.Mesh.get();
                    draw.LODIndex = item.LODIndex;
                }
                std::memcpy(draw.PushConstants.data(), &item.PushConsts, sizeof(RHIObjectPushConstants));
                if (allowPreparedMaterial && !item.UseCustomShader && item.DrawResourceIndex < materialDraws.size()) {
                    const auto& res = *materialDraws[item.DrawResourceIndex];
                    draw.MaterialCBV = res.Constants.GetCBV();
                    draw.MaterialSet = res.Set;
                } else {
                    if (captureCustomDrawIdx == ddgiCaptureDraws.size()) {
                        auto res = std::make_unique<MaterialDrawResources>();
                        if (!res->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "DDGICaptureMaterial")) ||
                            !(res->Set = forwardPool.AllocateDescriptorSet(forwardLayout, 0))) {
                            if (outError) *outError = "DDGICapture material allocation failed";
                            return false;
                        }
                        ddgiCaptureDraws.push_back(std::move(res));
                    }
                    auto& capRes = *ddgiCaptureDraws[captureCustomDrawIdx++];
                    if (!PopulateBuiltinMaterialResource(item.Surface, capRes, false, ctx)) {
                        if (outError) *outError = "DDGICapture material binding preparation failed";
                        return false;
                    }
                    draw.MaterialCBV = capRes.Constants.GetCBV();
                    draw.MaterialSet = capRes.Set;
                }
                outDraws.push_back(draw);
            }
            return true;
        };
        return appendDraws(opaqueQueue, true) && appendDraws(culledOpaqueQueue, false);
    }

    bool SceneDrawListBuilder::RenderDrawItem(RHICommandBuffer& commands,
                                              const DrawItem& item,
                                              const ForwardDrawBindState& state,
                                              PassRecorder& recorder,
                                              uint32_t& ioDrawCallCount,
                                              uint32_t& ioRenderedEntityCount,
                                              uint64_t& ioStreamedTransformBytes) const {
        if (item.UseCustomShader) {
            const auto& generation = *item.CustomGeneration;
            const auto& customLayout = item.UseBindlessMaterialGraph
                ? generation.BindlessPipelineLayout
                : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
            const auto& resource = *ActiveCustomDraws()[item.DrawResourceIndex];
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
            const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
            for (size_t i = 0; i < resource.Sets.size(); ++i) {
                if (!recorder.BindDescriptor(static_cast<uint32_t>(i), resource.Sets[i], nri::BindPoint::GRAPHICS)) return false;
            }
            commands.SetPipeline(item.PreparedPipeline);
            if (item.IsSkinned) {
                item.SkinnedMesh->Bind(commands);
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                ioDrawCallCount += 1u;
            } else {
                item.Mesh->Bind(commands);
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }

            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *state.ForwardPipelineLayout);
            state.ForwardDescriptorPool->Bind(commands.GetNative());
            commands.SetRootDescriptor(0, state.SceneCBV);
            commands.SetRootDescriptor(1, state.LightCBV);
            commands.SetRootDescriptor(3, state.CascadeShadowCBV);
            commands.SetRootDescriptor(4, state.LocalShadowCBV);
            commands.SetRootDescriptor(5, state.ReflectionProbeCBV);
            commands.SetRootDescriptor(6, state.ActiveForwardFogCBV);
            commands.SetRootDescriptor(7, state.ActiveForwardDDGICBV);
            if (state.DefaultInstanceCBV) {
                commands.SetRootDescriptor(8, state.DefaultInstanceCBV, 0);
            }
        } else {
            const auto& resource = *ActiveMaterialDraws()[item.DrawResourceIndex];
            commands.SetPipeline(item.PreparedPipeline);
            commands.SetRootDescriptor(2, resource.Constants.GetCBV());
            if (!recorder.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS) ||
                !recorder.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                !recorder.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS) ||
                (state.ClusteredLightSet && !recorder.BindDescriptor(4, state.ClusteredLightSet, nri::BindPoint::GRAPHICS)) ||
                (state.VSMDescriptorSet && !recorder.BindDescriptor(5, state.VSMDescriptorSet, nri::BindPoint::GRAPHICS))) {
                return false;
            }
            if (item.IsSkinned) {
                if (!state.SkinningPaletteSet || !state.SkinDrawConstantsCBV) return false;
                if (!recorder.BindDescriptor(3, state.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                commands.SetRootDescriptor(8, state.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
            } else if (state.DefaultInstanceCBV) {
                commands.SetRootDescriptor(8, state.DefaultInstanceCBV, 0);
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += sizeof(item.PushConsts);
            if (item.IsSkinned) {
                item.SkinnedMesh->Bind(commands);
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                ioDrawCallCount += 1u;
            } else {
                item.Mesh->Bind(commands);
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }
        }
        if (!commands.IsRecording()) return false;
        ++ioRenderedEntityCount;
        return true;
    }

    namespace {
        bool ShouldSkipOpaqueItem(const DrawItem& item, bool stage1PreOpaque) {
            return item.HandledByVisibilityBuffer ||
                   item.HandledByGPUIndirect ||
                   (stage1PreOpaque && (!item.DepthWrite || item.SkipStage1OrDepthPrepass));
        }
    }

    bool SceneDrawListBuilder::RenderOpaqueBatches(RHICommandBuffer& commands,
                                                   const SceneDrawList& list,
                                                   const ForwardDrawBindState& state,
                                                   PassRecorder& recorder,
                                                   uint32_t& ioDrawCallCount,
                                                   uint32_t& ioRenderedEntityCount,
                                                   uint64_t& ioStreamedTransformBytes) const {
        return RenderOpaqueBatchesInternal(commands, list, state, recorder, false, ioDrawCallCount, ioRenderedEntityCount, ioStreamedTransformBytes);
    }

    bool SceneDrawListBuilder::RenderPreOpaqueBatches(RHICommandBuffer& commands,
                                                      const SceneDrawList& list,
                                                      const ForwardDrawBindState& state,
                                                      PassRecorder& recorder,
                                                      uint32_t& ioDrawCallCount,
                                                      uint32_t& ioRenderedEntityCount,
                                                      uint64_t& ioStreamedTransformBytes) const {
        return RenderOpaqueBatchesInternal(commands, list, state, recorder, true, ioDrawCallCount, ioRenderedEntityCount, ioStreamedTransformBytes);
    }

    bool SceneDrawListBuilder::RenderDepthPrepassBatches(RHICommandBuffer& commands,
                                                         const SceneDrawList& list,
                                                         const ForwardDrawBindState& state,
                                                         PassRecorder& recorder,
                                                         uint32_t& ioDrawCallCount,
                                                         uint32_t& ioRenderedEntityCount,
                                                         uint64_t& ioStreamedTransformBytes) const {
        return RenderOpaqueBatchesInternal(commands, list, state, recorder, true, ioDrawCallCount, ioRenderedEntityCount, ioStreamedTransformBytes);
    }

    bool SceneDrawListBuilder::RenderOpaqueBatchesInternal(RHICommandBuffer& commands,
                                                           const SceneDrawList& list,
                                                           const ForwardDrawBindState& state,
                                                           PassRecorder& recorder,
                                                           bool stage1PreOpaque,
                                                           uint32_t& ioDrawCallCount,
                                                           uint32_t& ioRenderedEntityCount,
                                                           uint64_t& ioStreamedTransformBytes) const {
        ForwardBindTracker tracker;
        tracker.Layout = state.ForwardPipelineLayout;
        tracker.InstanceCBV = state.DefaultInstanceCBV;

        auto drawBuiltinItemOrBatch = [&](const DrawItem& item, uint32_t instanceCount, RHIBuffer* instanceCB) -> bool {
            if (tracker.Layout != state.ForwardPipelineLayout) {
                tracker.BindForwardLayoutAndGlobals(commands, state);
            }
            if (!tracker.OcclusionAndFogBound) {
                if (!recorder.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS) ||
                    (state.ClusteredLightSet && !recorder.BindDescriptor(4, state.ClusteredLightSet, nri::BindPoint::GRAPHICS)) ||
                    (state.VSMDescriptorSet && !recorder.BindDescriptor(5, state.VSMDescriptorSet, nri::BindPoint::GRAPHICS))) {
                    return false;
                }
                tracker.OcclusionAndFogBound = true;
            }
            if (item.IsSkinned && !tracker.SkinningSetBound) {
                if (!state.SkinningPaletteSet || !state.SkinDrawConstantsCBV) return false;
                if (!recorder.BindDescriptor(3, state.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                tracker.SkinningSetBound = true;
            }
            const uint32_t resourceIndex = (stage1PreOpaque && item.UseCustomShader)
                ? item.Stage1FallbackBuiltinResourceIndex
                : item.DrawResourceIndex;
            const auto& resource = *ActiveMaterialDraws()[resourceIndex];
            auto* const targetPipeline = stage1PreOpaque ? item.Stage1PreparedPipeline : item.PreparedPipeline;
            if (tracker.Pipeline != targetPipeline) {
                commands.SetPipeline(targetPipeline);
                tracker.Pipeline = targetPipeline;
            }
            if (tracker.MaterialCBV != resource.Constants.GetCBV()) {
                commands.SetRootDescriptor(2, resource.Constants.GetCBV());
                tracker.MaterialCBV = resource.Constants.GetCBV();
            }
            if (tracker.MaterialSet != resource.Set) {
                if (!recorder.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS)) return false;
                tracker.MaterialSet = resource.Set;
            }
            nri::Descriptor* desiredInstanceCBV = item.IsSkinned
                ? state.SkinDrawConstantsCBV
                : (instanceCB ? instanceCB->GetCBV() : state.DefaultInstanceCBV);
            const uint32_t desiredOffset = item.IsSkinned ? item.SkinDrawCBOffset : 0u;
            if ((tracker.InstanceCBV != desiredInstanceCBV || tracker.InstanceCBOffset != desiredOffset) && desiredInstanceCBV) {
                commands.SetRootDescriptor(8, desiredInstanceCBV, desiredOffset);
                tracker.InstanceCBV = desiredInstanceCBV;
                tracker.InstanceCBOffset = desiredOffset;
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += instanceCB
                ? (sizeof(item.PushConsts) + sizeof(RHIBatchInstanceConstants))
                : sizeof(item.PushConsts);
            if (item.IsSkinned) {
                if (tracker.SkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    tracker.SkinnedMesh = item.SkinnedMesh.get();
                    tracker.Mesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                if (!commands.IsRecording()) return false;
                ioDrawCallCount += 1u;
                ioRenderedEntityCount += 1u;
            } else {
                if (tracker.Mesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    tracker.Mesh = item.Mesh.get();
                    tracker.SkinnedMesh = nullptr;
                }
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, instanceCount);
                    if (!commands.IsRecording()) return false;
                    ioDrawCallCount += 1u;
                    ioRenderedEntityCount += instanceCount;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex, instanceCount);
                    if (!commands.IsRecording()) return false;
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                    ioRenderedEntityCount += instanceCount;
                }
            }
            return true;
        };

        auto drawCustomItem = [&](const DrawItem& item) -> bool {
            const auto& resource = *ActiveCustomDraws()[item.DrawResourceIndex];
            if (stage1PreOpaque) {
                if (resource.Stage1UsesFallback) {
                    return drawBuiltinItemOrBatch(item, 1u, nullptr);
                }
                if (!resource.Stage1Pipeline || !resource.Stage1Layout) {
                    return false;
                }
            }
            const auto& generation = *item.CustomGeneration;
            auto* const customLayout = stage1PreOpaque
                ? &(*resource.Stage1Layout)
                : (item.UseBindlessMaterialGraph
                    ? generation.BindlessPipelineLayout.get()
                    : (item.IsSkinned ? generation.SkinnedPipelineLayout.get() : generation.PipelineLayout.get()));
            const auto& sets = stage1PreOpaque ? resource.Stage1Sets : resource.Sets;
            auto* const customPipeline = stage1PreOpaque ? &(*resource.Stage1Pipeline) : item.PreparedPipeline;
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
            const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
            for (size_t i = 0; i < sets.size(); ++i) {
                if (!recorder.BindDescriptor(static_cast<uint32_t>(i), sets[i], nri::BindPoint::GRAPHICS)) return false;
            }
            commands.SetPipeline(customPipeline);
            if (item.IsSkinned) {
                item.SkinnedMesh->Bind(commands);
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                ioDrawCallCount += 1u;
            } else {
                item.Mesh->Bind(commands);
                if (!item.Mesh->GetSubmeshes().empty() && item.SubmeshIndex < item.Mesh->GetSubmeshes().size() &&
                    (item.SubmeshIndex > 0u || item.Mesh->GetSubmeshCount() > 1u)) {
                    item.Mesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }
            if (!commands.IsRecording()) return false;
            ++ioRenderedEntityCount;
            tracker.Layout = customLayout;
            tracker.Pipeline = nullptr;
            tracker.MaterialCBV = nullptr;
            tracker.MaterialSet = nullptr;
            tracker.InstanceCBV = nullptr;
            tracker.InstanceCBOffset = 0;
            tracker.SkinningSetBound = false;
            tracker.Mesh = nullptr;
            tracker.SkinnedMesh = nullptr;
            tracker.OcclusionAndFogBound = false;
            return true;
        };

        if (!list.OpaqueBatches.empty()) {
            for (const auto& batch : list.OpaqueBatches) {
                if (batch.Count == 0) continue;
                uint32_t unhandledCount = 0u;
                for (uint32_t offset = 0u; offset < batch.Count; ++offset) {
                    const auto& item = list.OpaqueQueue[batch.StartIndex + offset];
                    if (!ShouldSkipOpaqueItem(item, stage1PreOpaque)) {
                        ++unhandledCount;
                    }
                }
                if (unhandledCount == 0u) continue;
                const auto& first = list.OpaqueQueue[batch.StartIndex];
                if (first.UseCustomShader) {
                    for (uint32_t offset = 0; offset < batch.Count; ++offset) {
                        const auto& item = list.OpaqueQueue[batch.StartIndex + offset];
                        if (ShouldSkipOpaqueItem(item, stage1PreOpaque)) continue;
                        if (!drawCustomItem(item)) return false;
                    }
                    continue;
                }
                if (unhandledCount == batch.Count) {
                    if (!drawBuiltinItemOrBatch(first, batch.Count, batch.InstanceCB)) return false;
                } else {
                    for (uint32_t offset = 0; offset < batch.Count; ++offset) {
                        const auto& item = list.OpaqueQueue[batch.StartIndex + offset];
                        if (ShouldSkipOpaqueItem(item, stage1PreOpaque)) continue;
                        if (!drawBuiltinItemOrBatch(item, 1u, nullptr)) return false;
                    }
                }
            }
        } else {
            for (const auto& item : list.OpaqueQueue) {
                if (ShouldSkipOpaqueItem(item, stage1PreOpaque)) continue;
                if (item.UseCustomShader) {
                    if (!drawCustomItem(item)) return false;
                } else {
                    if (!drawBuiltinItemOrBatch(item, 1u, nullptr)) return false;
                }
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::RenderTransparentQueue(RHICommandBuffer& commands,
                                                      const SceneDrawList& list,
                                                      const ForwardDrawBindState& state,
                                                      PassRecorder& recorder,
                                                      uint32_t& ioDrawCallCount,
                                                      uint32_t& ioRenderedEntityCount,
                                                      uint64_t& ioStreamedTransformBytes) const {
        ForwardBindTracker tracker;
        tracker.Layout = state.ForwardPipelineLayout;
        tracker.InstanceCBV = state.DefaultInstanceCBV;

        for (const auto& item : list.TransparentQueue) {
            if (item.UseCustomShader) {
                const auto& generation = *item.CustomGeneration;
                const auto& customLayout = item.UseBindlessMaterialGraph
                    ? generation.BindlessPipelineLayout
                    : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
                const auto& resource = *ActiveCustomDraws()[item.DrawResourceIndex];
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *customLayout);
                const_cast<RHIDescriptorPool*>(m_CustomDescriptorRing.GetActivePool())->Bind(commands.GetNative());
                for (size_t i = 0; i < resource.Sets.size(); ++i) {
                    if (!recorder.BindDescriptor(static_cast<uint32_t>(i), resource.Sets[i], nri::BindPoint::GRAPHICS)) return false;
                }
                commands.SetPipeline(item.PreparedPipeline);
                if (item.IsSkinned) {
                    item.SkinnedMesh->Bind(commands);
                    item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    ioDrawCallCount += 1u;
                } else {
                    item.Mesh->Bind(commands);
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
                if (!commands.IsRecording()) return false;
                ++ioRenderedEntityCount;
                tracker.Layout = customLayout.get();
                tracker.Pipeline = nullptr;
                tracker.MaterialCBV = nullptr;
                tracker.MaterialSet = nullptr;
                tracker.InstanceCBV = nullptr;
                tracker.InstanceCBOffset = 0;
                tracker.SkinningSetBound = false;
                tracker.Mesh = nullptr;
                tracker.SkinnedMesh = nullptr;
                tracker.OcclusionAndFogBound = false;
                continue;
            }
            if (tracker.Layout != state.ForwardPipelineLayout) {
                tracker.BindForwardLayoutAndGlobals(commands, state);
            }
            if (!tracker.OcclusionAndFogBound) {
                if (!recorder.BindDescriptor(1, state.ForwardOcclusionSet, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(2, state.ActiveForwardFogSet, nri::BindPoint::GRAPHICS) ||
                    (state.ClusteredLightSet && !recorder.BindDescriptor(4, state.ClusteredLightSet, nri::BindPoint::GRAPHICS)) ||
                    (state.VSMDescriptorSet && !recorder.BindDescriptor(5, state.VSMDescriptorSet, nri::BindPoint::GRAPHICS))) {
                    return false;
                }
                tracker.OcclusionAndFogBound = true;
            }
            if (item.IsSkinned && !tracker.SkinningSetBound) {
                if (!state.SkinningPaletteSet || !state.SkinDrawConstantsCBV) return false;
                if (!recorder.BindDescriptor(3, state.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                tracker.SkinningSetBound = true;
            }
            const auto& resource = *ActiveMaterialDraws()[item.DrawResourceIndex];
            if (tracker.Pipeline != item.PreparedPipeline) {
                commands.SetPipeline(item.PreparedPipeline);
                tracker.Pipeline = item.PreparedPipeline;
            }
            if (tracker.MaterialCBV != resource.Constants.GetCBV()) {
                commands.SetRootDescriptor(2, resource.Constants.GetCBV());
                tracker.MaterialCBV = resource.Constants.GetCBV();
            }
            if (tracker.MaterialSet != resource.Set) {
                if (!recorder.BindDescriptor(0, resource.Set, nri::BindPoint::GRAPHICS)) return false;
                tracker.MaterialSet = resource.Set;
            }
            nri::Descriptor* desiredInstanceCBV = item.IsSkinned ? state.SkinDrawConstantsCBV : state.DefaultInstanceCBV;
            const uint32_t desiredOffset = item.IsSkinned ? item.SkinDrawCBOffset : 0u;
            if ((tracker.InstanceCBV != desiredInstanceCBV || tracker.InstanceCBOffset != desiredOffset) && desiredInstanceCBV) {
                commands.SetRootDescriptor(8, desiredInstanceCBV, desiredOffset);
                tracker.InstanceCBV = desiredInstanceCBV;
                tracker.InstanceCBOffset = desiredOffset;
            }
            commands.SetRootConstants(0, &item.PushConsts, sizeof(item.PushConsts));
            ioStreamedTransformBytes += sizeof(item.PushConsts);
            if (item.IsSkinned) {
                if (tracker.SkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    tracker.SkinnedMesh = item.SkinnedMesh.get();
                    tracker.Mesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                if (!commands.IsRecording()) return false;
                ioDrawCallCount += 1u;
            } else {
                if (tracker.Mesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    tracker.Mesh = item.Mesh.get();
                    tracker.SkinnedMesh = nullptr;
                }
                item.Mesh->DrawLOD(commands, item.LODIndex);
                if (!commands.IsRecording()) return false;
                ioDrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
            }
            ++ioRenderedEntityCount;
        }
        return true;
    }

    bool SceneDrawListBuilder::UpdateAllMaterialTextures(RHIDescriptorPool& forwardPool,
                                                         nri::DescriptorSet* defaultSet,
                                                         uint32_t rangeIndex,
                                                         uint32_t baseSlot,
                                                         const std::vector<nri::Descriptor*>& descriptors) const {
        if (defaultSet && !forwardPool.UpdateTextureRange(defaultSet, rangeIndex, baseSlot, descriptors)) return false;
        for (const auto& draw : ActiveMaterialDraws()) {
            if (!forwardPool.UpdateTextureRange(draw->Set, rangeIndex, baseSlot, descriptors)) return false;
        }
        return true;
    }

    bool SceneDrawListBuilder::UpdateAllMaterialTexture(RHIDescriptorPool& forwardPool,
                                                        nri::DescriptorSet* defaultSet,
                                                        uint32_t rangeIndex,
                                                        uint32_t slot,
                                                        nri::Descriptor* srv) const {
        if (defaultSet && !forwardPool.UpdateTexture(defaultSet, rangeIndex, slot, srv)) return false;
        for (const auto& draw : ActiveMaterialDraws()) {
            if (!forwardPool.UpdateTexture(draw->Set, rangeIndex, slot, srv)) return false;
        }
        return true;
    }

    void SceneDrawListBuilder::ObserveMaterialGeneration(const SceneDrawList& list,
                                                         bool includeTransparent,
                                                         ViewContext& viewCtx,
                                                         bool useTAA,
                                                         float jitterX,
                                                         float jitterY,
                                                         TemporalHistorySelection& ioTemporalSelection) {
        std::vector<std::pair<uint32_t, uint64_t>> identities;
        auto collect = [&](const std::vector<DrawItem>& queue) {
            for (const auto& item : queue) {
                const auto entity = static_cast<uint32_t>(item.DiagnosticEntity);
                identities.emplace_back(entity, item.Surface.Generation);
                viewCtx.Diagnostics().AddMaterial(entity, item.Surface);
                if (item.Surface.Fallback) {
                    viewCtx.Diagnostics().AddFallback(item.Surface.Diagnostic);
                    m_MaterialDiagnostics[entity] = item.Surface.Diagnostic;
                }
            }
        };
        collect(list.OpaqueQueue);
        if (includeTransparent) collect(list.TransparentQueue);
        for (const auto& culled : list.CulledMaterialRecords) {
            if (culled.Transparent && !includeTransparent) continue;
            const auto entity = static_cast<uint32_t>(culled.DiagnosticEntity);
            identities.emplace_back(entity, culled.Surface.Generation);
            viewCtx.Diagnostics().AddMaterial(entity, culled.Surface);
            if (culled.Surface.Fallback) {
                viewCtx.Diagnostics().AddFallback(culled.Surface.Diagnostic);
                m_MaterialDiagnostics[entity] = culled.Surface.Diagnostic;
            }
        }
        std::sort(identities.begin(), identities.end());
        uint64_t materialGeneration = 1469598103934665603ull;
        for (const auto& [entity, generation] : identities) {
            materialGeneration ^= entity;
            materialGeneration *= 1099511628211ull;
            materialGeneration ^= generation;
            materialGeneration *= 1099511628211ull;
        }
        if (viewCtx.ObserveMaterialGeneration(materialGeneration)) {
            ioTemporalSelection = viewCtx.Temporal().Begin(useTAA ? 2 : 0, { jitterX, jitterY });
        }
    }

    void SceneDrawListBuilder::PublishMaterialFeedback(Scene& scene, const RenderWorld& world) const {
        if (!scene.CanMutate()) return;
        auto& registry = scene.GetRegistry();
        for (const auto& [id, diagnostic] : m_MaterialDiagnostics) {
            const auto found = world.FindStableUUID(id);
            const auto entity = static_cast<entt::entity>(id);
            if (!found || !registry.valid(entity) || !registry.all_of<IDComponent>(entity) ||
                registry.get<IDComponent>(entity).ID != *found) {
                continue;
            }
            if (auto* material = registry.try_get<MaterialComponent>(entity)) {
                material->CustomShaderDiagnostic = diagnostic;
                material->CustomShaderGeneration = 0;
                if (material->MaterialAsset) material->MaterialAsset->SetCustomShaderDiagnostic(diagnostic);
                if (const auto feedback = m_MaterialFeedback.find(id); feedback != m_MaterialFeedback.end()) {
                    if (!material->UseMaterialGraph) {
                        material->CustomProperties = feedback->second.Properties;
                    }
                    material->CustomShaderGeneration = feedback->second.Generation;
                    if (material->MaterialAsset) material->MaterialAsset->SetCustomProperties(feedback->second.Properties);
                }
            }
        }
    }

    nri::DescriptorSet* SceneDrawListBuilder::GetMaterialSet(const DrawItem& item) const {
        const auto& materialDraws = ActiveMaterialDraws();
        if (!item.UseCustomShader && item.DrawResourceIndex < materialDraws.size()) {
            return materialDraws[item.DrawResourceIndex]->Set;
        }
        return nullptr;
    }
}
