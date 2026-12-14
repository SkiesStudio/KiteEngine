#include "SceneDrawListBuilderInternal.hpp"
#include <Kite/MeshCulling.hpp>
#include <Kite/Profiler.hpp>
#include <array>
#include <cmath>
#include <unordered_map>

namespace Kite::Passes {
    using namespace RHI;
    using namespace Kite::Passes::Detail;

    SceneDrawListBuilder::SceneDrawListBuilder() = default;
    SceneDrawListBuilder::~SceneDrawListBuilder() { Shutdown(); }

    SceneDrawListBuilder::FrameScratch& SceneDrawListBuilder::GetFrameScratch() {
        if (!m_FrameScratch) {
            m_FrameScratch = std::make_unique<FrameScratch>();
        }
        return *m_FrameScratch;
    }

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
        customRing.LinearResetOnAcquire = false;
        customRing.DebugName = "CustomMaterialDescriptorRing";
        if (!m_CustomDescriptorRing.Init(customRing) ||
            !m_CustomSampler.Init(RHISamplerDesc::Anisotropic16x()) ||
            !m_CustomShadowSampler.Init(RHISamplerDesc::ShadowPCF())) {
            Shutdown();
            return false;
        }
        m_CustomDrawSlots.resize(m_CustomDescriptorRing.GetSlotCount());
        m_CustomSpace9Sets.resize(m_CustomDescriptorRing.GetSlotCount());
        m_CustomReusableSets.resize(m_CustomDescriptorRing.GetSlotCount());
        m_CustomSpace1Sets.resize(m_CustomDescriptorRing.GetSlotCount());
        m_CustomPoolDeviceEpoch = RHIDevice::Get().GetEpoch();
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
        m_CustomReusableSets.clear();
        m_CustomSpace1Sets.clear();
        m_CustomPoolDeviceEpoch = 0ull;
        m_CustomDescriptorRing.Shutdown();
        m_CustomSampler.Shutdown();
        m_CustomShadowSampler.Shutdown();
        m_CustomPolicySamplers.clear();
        m_MaterialDiagnostics.clear();
        m_MaterialFeedback.clear();
        m_CustomCapabilityCache = {};
        m_FrameScratch.reset();
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;
        m_GeometryArena = nullptr;
        CleanupBindlessCustomParamCache(false);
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
        m_LastBindlessCustomSpace0Updates = 0u;
        m_BindlessIndirectArgCursor = 0u;
        ++m_BindlessParamFrameSeq;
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
        if (m_CustomReusableSets.size() < m_CustomDescriptorRing.GetSlotCount()) {
            m_CustomReusableSets.resize(m_CustomDescriptorRing.GetSlotCount());
        }
        if (m_CustomSpace1Sets.size() < m_CustomDescriptorRing.GetSlotCount()) {
            m_CustomSpace1Sets.resize(m_CustomDescriptorRing.GetSlotCount());
        }
        const size_t activeSlot = m_CustomDescriptorRing.GetActiveSlotIndex();
        const uint64_t devEpoch = RHIDevice::Get().GetEpoch();
        auto* pool = m_CustomDescriptorRing.GetActivePool();
        const bool needHardReset =
            !pool || !pool->IsValid() || m_CustomPoolDeviceEpoch != devEpoch ||
            pool->GetAllocatedSetCount() > 2048u ||
            m_CustomSpace9Sets[activeSlot].size() > 64u ||
            m_CustomReusableSets[activeSlot].size() > 256u;
        if (needHardReset) {
            if (m_CustomPoolDeviceEpoch != devEpoch) {
                for (auto& m : m_CustomSpace9Sets) m.clear();
                for (auto& m : m_CustomReusableSets) m.clear();
                for (auto& m : m_CustomSpace1Sets) m.clear();
                m_CustomPoolDeviceEpoch = devEpoch;
            } else {
                if (pool && pool->IsValid()) {
                    pool->Reset();
                }
                m_CustomSpace9Sets[activeSlot].clear();
                m_CustomReusableSets[activeSlot].clear();
                m_CustomSpace1Sets[activeSlot].clear();
            }
            return pool && pool->IsValid();
        }
        if (activeSlot < m_CustomSpace1Sets.size()) {
            m_CustomSpace1Sets[activeSlot].clear();
        }
        if (activeSlot < m_CustomReusableSets.size()) {
            for (auto& [key, bucket] : m_CustomReusableSets[activeSlot]) {
                (void)key;
                bucket.Cursor = 0u;
            }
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
        const uint64_t devEpoch = device.GetEpoch();
        const uint64_t viewSceneRev = world.ViewSceneRevision.value_or(0ull);
        const uint64_t srcGen = FileSystem::GetSourceGeneration();
        const uint64_t contentRev = FileSystem::GetContentRevision();
        const uintptr_t overridePtr = (overrides && overrides->MaterialGraphGenerationOverride)
            ? reinterpret_cast<uintptr_t>(overrides->MaterialGraphGenerationOverride.get())
            : 0u;

        bool disablesReflection = false;
        bool disablesSSS = false;
        const bool cacheHit = m_CustomCapabilityCache.Valid &&
            world.SceneInstanceID != 0ull &&
            m_CustomCapabilityCache.DeviceEpoch == devEpoch &&
            m_CustomCapabilityCache.SceneInstanceID == world.SceneInstanceID &&
            m_CustomCapabilityCache.SceneLifetimeEpoch == world.SceneLifetimeEpoch &&
            m_CustomCapabilityCache.SceneRevision == world.SceneRevision &&
            m_CustomCapabilityCache.ViewSceneRevision == viewSceneRev &&
            m_CustomCapabilityCache.SourceGeneration == srcGen &&
            m_CustomCapabilityCache.ContentRevision == contentRev &&
            m_CustomCapabilityCache.MaterialCount == world.MaterialTable.size() &&
            m_CustomCapabilityCache.SkinCount == world.Skins.size() &&
            m_CustomCapabilityCache.OverridePtr == overridePtr;

        if (cacheHit) {
            disablesReflection = m_CustomCapabilityCache.HasCustomDisablingReflection;
            disablesSSS = m_CustomCapabilityCache.HasCustomDisablingSSS;
        } else {
            bool hasCustomMaterials = false;
            std::unordered_map<std::string, std::string> graphFingerprints;
            std::unordered_map<std::string, SelectedMaterialGraph> selectedGraphCache;
            auto inspectMaterial = [&](const RenderMaterialData& mat) {
                if (!mat.UseCustomShader && !mat.UseMaterialGraph) return;
                hasCustomMaterials = true;
                const auto& native = mat.RHIMaterialAsset;
                if (native && native->GetDesc().SurfaceType >= SurfaceType::Transparent) return;
                const CustomReadyGeneration* readyGen = nullptr;
                std::shared_ptr<const CustomReadyGeneration> keptCustomGen;
                std::shared_ptr<const MaterialGraphReadyGeneration> keptGraphGen;
                if (mat.UseMaterialGraph) {
                    SelectedMaterialGraph selected;
                    if (overrides && overrides->MaterialGraphGenerationOverride) {
                        auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(overrides->MaterialGraphGenerationOverride);
                        if (directGen && directGen->DeviceEpoch == devEpoch) {
                            selected.Generation = std::move(directGen);
                        }
                    } else {
                        std::string permKey;
                        const std::string* cacheKeyPtr = &mat.MaterialPath;
                        if (!mat.GraphPermutationKey.empty()) {
                            permKey = mat.MaterialPath + "|" + mat.GraphPermutationKey;
                            cacheKeyPtr = &permKey;
                        }
                        if (auto it = selectedGraphCache.find(*cacheKeyPtr); it != selectedGraphCache.end()) {
                            selected = it->second;
                        } else {
                            selected = cache.SelectMaterialGraph(mat.MaterialPath, device, graphFingerprints, mat.GraphPermutationKey);
                            selectedGraphCache.emplace(*cacheKeyPtr, selected);
                        }
                    }
                    if (selected.Generation && selected.Generation->Native) {
                        if (selected.Generation->Program.SurfaceType == "Transparent" ||
                            selected.Generation->Program.SurfaceType == "Additive") {
                            return;
                        }
                        keptGraphGen = selected.Generation;
                        readyGen = keptGraphGen->Native.get();
                    }
                } else {
                    const CustomProgramKey key = CustomProgramCache::MakeProgramKey(mat.CustomShaderPath, device.GetBackend());
                    const auto selected = cache.SelectProgram(true, key.ShaderPath, key, cache.ComputeFingerprint(key));
                    if (selected.Kind == ProgramSelectionKind::Custom && selected.Generation) {
                        keptCustomGen = selected.Generation;
                        readyGen = keptCustomGen.get();
                    }
                }
                if (readyGen) {
                    if (!readyGen->HasReflectionTerms) disablesReflection = true;
                    if (!readyGen->HasSSSTerms) disablesSSS = true;
                }
            };
            for (const auto& mat : world.MaterialTable) {
                inspectMaterial(mat);
                if (disablesReflection && disablesSSS) break;
            }
            if (!(disablesReflection && disablesSSS)) {
                for (const auto& skin : world.Skins) {
                    for (const auto& mat : skin.SubmeshMaterials) {
                        inspectMaterial(mat);
                        if (disablesReflection && disablesSSS) break;
                    }
                    if (disablesReflection && disablesSSS) break;
                }
            }
            if (world.SceneInstanceID != 0ull) {
                m_CustomCapabilityCache = {
                    true, devEpoch, world.SceneInstanceID, world.SceneLifetimeEpoch,
                    world.SceneRevision, viewSceneRev, srcGen, contentRev,
                    world.MaterialTable.size(), world.Skins.size(), overridePtr,
                    hasCustomMaterials, disablesReflection, disablesSSS
                };
            }
        }

        if (disablesReflection) {
            if (ioUseSSR) {
                ioUseSSR = false;
                viewCtx.Diagnostics().AddFallback("ssr_unavailable: custom shader does not export reflection terms");
            }
            if (ioUsePlanarResolve) {
                ioUsePlanarResolve = false;
                viewCtx.Diagnostics().AddFallback("planar_reflection_unavailable: custom shader does not export reflection terms");
            }
        }
        if (disablesSSS && ioUseSSS) {
            ioUseSSS = false;
            viewCtx.Diagnostics().AddFallback("sss_unavailable: custom shader does not export subsurface terms");
        }
        if (disablesReflection || disablesSSS) {
            ioUseSurfaceNormal = (ioUseSSR || ioUsePlanarResolve || ioUseSSS) && hasValidNormalTarget;
        }
    }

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
                                           const SkinningFrameData* skinning,
                                           bool captureActive) {
        KITE_PROFILE_SCOPE_CAT("DrawList::BuildQueues", "Render");
        outList.OpaqueQueue.clear();
        outList.TransparentQueue.clear();
        outList.DDGIOpaqueCulledQueue.clear();
        outList.CulledMaterialRecords.clear();
        outList.OpaqueBatches.clear();
        outList.Stats = {};
        auto& meshStats = outList.Stats.MeshCulling;
        meshStats = BeginMeshCullStats(world);
        m_MaterialDrawCursor = 0;
        m_CustomDrawCursor = 0;

        const auto& viewInput = viewCtx.GetInput();
        const LODSelectionPolicy lodPolicy = LODSelectionPolicy::FromSettings(viewInput.Settings);
        viewCtx.BeginLODSelectionFrame(lodPolicy, viewInput.Settings.EnableTAA);
        const uint32_t viewW = std::max(1u, viewInput.Width);
        const uint32_t viewH = std::max(1u, viewInput.Height);
        const float deltaTime = viewInput.DeltaTime;

        FrameScratch& scratch = GetFrameScratch();
        auto& customFingerprints = scratch.CustomFingerprints;
        auto& graphFingerprints = scratch.GraphFingerprints;
        auto& selectedGraphCache = scratch.SelectedGraphCache;
        customFingerprints.clear();
        graphFingerprints.clear();
        selectedGraphCache.clear();
        const glm::vec3 camPos = camera.GetPosition();
        const glm::mat4 frustumVP = camera.GetViewProjectionMatrixZO();
        MeshCullView cullView;
        cullView.ClipZO = glm::dmat4(frustumVP);
        cullView.Camera = glm::dvec3(camPos);
        cullView.Viewport = {viewInput.Width, viewInput.Height};
        cullView.Orthographic = camera.IsOrthographic();
        cullView.PreserveContributors = captureActive;
        if (viewInput.Settings.EnableSmallFeatureInstanceCull)
            cullView.DefaultMinScreenSizePx = viewInput.Settings.DefaultMinScreenSizePx;
        if (overrides) {
            cullView.DistanceScale = overrides->MeshCulling.Distance;
            cullView.ScreenSizeScale = overrides->MeshCulling.ScreenSize;
        }
        uint32_t nextSubsurfaceKey = 0;

        const uint64_t devEpoch = device.GetEpoch();
        if (scratch.ParamPatchDeviceEpoch != devEpoch ||
            scratch.ParamPatchCacheOwner != &cache ||
            scratch.ParamPatchTables.size() > 256u) {
            scratch.ParamPatchTables.clear();
            scratch.ParamPatchDeviceEpoch = devEpoch;
            scratch.ParamPatchCacheOwner = &cache;
        }
        auto& paramPatchTables = scratch.ParamPatchTables;

        auto getParamPatchTable = [&](const MaterialGraphReadyGeneration& generation) -> const FrameScratch::ParamPatchTable& {
            auto [it, inserted] = paramPatchTables.try_emplace(generation.ID);
            if (!inserted) return it->second;
            auto& tbl = it->second;
            const auto& plan = generation.Program.BindingPlan;
            for (const auto& unif : plan.Uniforms) {
                if (std::holds_alternative<EngineUniform>(unif.Source)) {
                    if (std::get<EngineUniform>(unif.Source) == EngineUniform::Model &&
                        unif.Kind == UniformKind::Matrix4x4 &&
                        unif.BufferIndex < plan.Buffers.size() &&
                        static_cast<size_t>(unif.Offset) + sizeof(glm::mat4) <= plan.Buffers[unif.BufferIndex].LogicalSize) {
                        tbl.ModelSlots.push_back({ unif.BufferIndex, unif.Offset });
                    }
                }
            }
            for (const auto& param : generation.Program.Graph.Parameters) {
                std::vector<FrameScratch::ParamPatchSlot> slots;
                bool ok = (param.Default.Type >= MaterialValueType::Float &&
                           param.Default.Type <= MaterialValueType::Float4);
                UniformKind expectedKind = UniformKind::Float32;
                switch (param.Default.Type) {
                    case MaterialValueType::Float:  expectedKind = UniformKind::Float32; break;
                    case MaterialValueType::Float2: expectedKind = UniformKind::Float2; break;
                    case MaterialValueType::Float3: expectedKind = UniformKind::Float3; break;
                    case MaterialValueType::Float4: expectedKind = UniformKind::Float4; break;
                    default: ok = false; break;
                }
                const uint32_t byteSize = static_cast<uint32_t>(static_cast<size_t>(param.Default.Type) + 1u) * sizeof(float);
                if (ok) {
                    for (const auto& unif : plan.Uniforms) {
                        if (!std::holds_alternative<PropertyKey>(unif.Source)) continue;
                        const auto& pk = std::get<PropertyKey>(unif.Source);
                        if (pk.VariableName == param.Symbol) {
                            if (unif.Kind != expectedKind ||
                                (unif.ReflectedSize > 0u && byteSize > unif.ReflectedSize) ||
                                unif.BufferIndex >= plan.Buffers.size() ||
                                static_cast<size_t>(unif.Offset) + byteSize > plan.Buffers[unif.BufferIndex].LogicalSize) {
                                ok = false;
                                break;
                            }
                            slots.push_back({ unif.BufferIndex, unif.Offset, unif.Kind, param.Default.Type });
                        }
                    }
                }
                if (ok) {
                    tbl.Params.emplace(param.Name, std::move(slots));
                }
            }
            return tbl;
        };

        auto& graphTemplateCache = scratch.GraphTemplateCache;
        graphTemplateCache.clear();
        std::optional<ResolvedSurface> defaultMaterialGraphBaseSurface;

        auto& resolvedMaterialCache = scratch.ResolvedMaterialCache;
        resolvedMaterialCache.clear();
        resolvedMaterialCache.resize(world.MaterialTable.size());
        auto resolveItemMaterial = [&](uint32_t entityID,
                                       const RenderMaterialData& sourceMat,
                                       uint32_t materialTableIndex,
                                       const glm::mat4& worldMat,
                                       bool isSkinned,
                                       DrawItem& item) -> bool {
            if (!sourceMat.UseCustomShader && materialTableIndex < resolvedMaterialCache.size()) {
                auto& cachedSurface = resolvedMaterialCache[materialTableIndex];
                if (!cachedSurface.has_value()) {
                    cachedSurface = MaterialResolver::Resolve(sourceMat);
                }
                item.Surface = *cachedSurface;
            } else if (sourceMat.UseMaterialGraph && !sourceMat.RHIMaterialAsset && !sourceMat.UseCustomShader &&
                       sourceMat.PatternMode == 0 && sourceMat.ContentRevision == 0ull &&
                       sourceMat.Roughness <= 0.51f &&
                       sourceMat.AlbedoColor == glm::vec4(0.85f, 0.88f, 0.92f, 1.0f) &&
                       sourceMat.SecondaryColor == glm::vec4(0.45f, 0.48f, 0.52f, 1.0f) &&
                       sourceMat.TileScale == glm::vec2(4.0f, 1.0f)) {
                if (!defaultMaterialGraphBaseSurface.has_value()) {
                    defaultMaterialGraphBaseSurface = MaterialResolver::Resolve(sourceMat);
                }
                item.Surface = *defaultMaterialGraphBaseSurface;
            } else {
                item.Surface = MaterialResolver::Resolve(sourceMat);
            }
            item.BaseSurfaceGeneration = item.Surface.Generation;
            if (!item.Surface.Valid) {
                m_MaterialDiagnostics[entityID] = item.Surface.Diagnostic;
                viewCtx.Diagnostics().AddMaterial(entityID, item.Surface);
                if (outFailureDiagnostic) *outFailureDiagnostic = item.Surface.Diagnostic;
                return false;
            }

            if (sourceMat.RHIMaterialAsset || sourceMat.UseMaterialGraph) {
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
                if (sourceMat.MaterialInstanceError && !sourceMat.MaterialInstanceDiagnostic.empty()) {
                    diagnostic(sourceMat.MaterialInstanceDiagnostic);
                }
                if (sourceMat.UseMaterialGraph) {
                    const auto& mat = sourceMat;
                    SelectedMaterialGraph selected;
                    if (overrides && overrides->MaterialGraphGenerationOverride) {
                        auto directGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(overrides->MaterialGraphGenerationOverride);
                        if (directGen && directGen->DeviceEpoch == device.GetEpoch() && directGen->Native) {
                            selected.Generation = std::move(directGen);
                        } else {
                            selected.Diagnostic = "Preview Material Graph generation is not ready for the active device epoch.";
                        }
                    } else {
                        const std::string* cacheKeyPtr = &mat.MaterialPath;
                        if (!mat.GraphPermutationKey.empty()) {
                            scratch.TempGraphCacheKey.assign(mat.MaterialPath);
                            scratch.TempGraphCacheKey.push_back('|');
                            scratch.TempGraphCacheKey.append(mat.GraphPermutationKey);
                            cacheKeyPtr = &scratch.TempGraphCacheKey;
                        }
                        if (auto it = selectedGraphCache.find(*cacheKeyPtr); it != selectedGraphCache.end()) {
                            selected = it->second;
                        } else {
                            selected = cache.SelectMaterialGraph(mat.MaterialPath, device, graphFingerprints, mat.GraphPermutationKey);
                            selectedGraphCache.emplace(*cacheKeyPtr, selected);
                        }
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
                            uint64_t texKeyHash = 0ull;
                            if (!mat.GraphTextureOverrides.empty() || !mat.ProceduralTextureOverrides.empty()) {
                                texKeyHash = 14695981039346656037ull;
                                auto mix = [&](std::string_view sv) {
                                    for (unsigned char c : sv) texKeyHash = (texKeyHash ^ c) * 1099511628211ull;
                                    texKeyHash = (texKeyHash ^ 0xFFu) * 1099511628211ull;
                                };
                                for (const auto& tov : mat.GraphTextureOverrides) {
                                    mix(tov.ParameterName);
                                    mix(tov.TexturePath);
                                }
                                for (const auto& pov : mat.ProceduralTextureOverrides) {
                                    mix(pov.SlotName);
                                    texKeyHash = (texKeyHash ^ pov.ContentRevision) * 1099511628211ull;
                                }
                            }
                            const auto surfaceTypeResolved = StringToSurfaceType(generation.Program.SurfaceType);
                            item.Surface.Surface = surfaceTypeResolved;
                            item.Surface.RenderQueue = (surfaceTypeResolved == Kite::SurfaceType::Transparent) ? 3000
                                : (surfaceTypeResolved == Kite::SurfaceType::Additive) ? 3100
                                : (surfaceTypeResolved == Kite::SurfaceType::Cutout) ? 2450 : 2000;

                            // Non-SSS MaterialGraph surfaces share SubsurfaceObjectKey == 0 so EngineScene
                            // CBVs and space0 descriptor sets can be shared and instanced/batched across draws.
                            const bool graphUsesSubsurface =
                                generation.Program.Graph.UsesSubsurface ||
                                generation.Program.BindlessGraph.UsesSubsurface;
                            if (!graphUsesSubsurface) {
                                item.SubsurfaceObjectKey = 0.0f;
                            }

                            const FrameScratch::GraphTemplateKey tmplKey{
                                generation.ID,
                                item.BaseSurfaceGeneration,
                                texKeyHash,
                                std::bit_cast<uint32_t>(item.SubsurfaceObjectKey),
                                isSkinned
                            };
                            auto [tmplIt, tmplInserted] = graphTemplateCache.try_emplace(tmplKey);
                            if (tmplInserted) {
                                MaterialGraphInstance emptyInstance;
                                auto baseResolved = MaterialGraphRuntime::ResolveSurface(
                                    generation, item.Surface, emptyInstance, makeEngineValues(),
                                    mat.ProceduralTextureOverrides, mat.GraphTextureOverrides);
                                if (auto* baseSurf = std::get_if<ResolvedShaderSurface>(&baseResolved)) {
                                    if (!baseSurf->Surface.Fallback) {
                                        tmplIt->second.Surface = std::move(baseSurf->Surface);
                                        tmplIt->second.PackedConstants = std::move(baseSurf->Constants);
                                        tmplIt->second.TextureRequests = std::move(baseSurf->Textures);
                                        tmplIt->second.WorldMat = worldMat;
                                        tmplIt->second.Valid = true;
                                    }
                                }
                            }

                            bool patchedTemplate = false;
                            if (tmplIt->second.Valid) {
                                const auto& patchTbl = getParamPatchTable(generation);
                                bool allPatchable = true;
                                for (const auto& ov : mat.GraphOverrides) {
                                    const auto pIt = patchTbl.Params.find(ov.Name);
                                    if (pIt == patchTbl.Params.end()) {
                                        allPatchable = false;
                                        break;
                                    }
                                    const auto ovType = static_cast<MaterialValueType>(ov.Type);
                                    const size_t count = static_cast<size_t>(ov.Type) + 1u;
                                    if (count == 0u || count > ov.Value.size()) {
                                        allPatchable = false;
                                        break;
                                    }
                                    for (size_t ci = 0u; ci < count; ++ci) {
                                        if (!std::isfinite(ov.Value[ci])) {
                                            allPatchable = false;
                                            break;
                                        }
                                    }
                                    if (!allPatchable) break;
                                    for (const auto& slot : pIt->second) {
                                        if (slot.ValueType != ovType) {
                                            allPatchable = false;
                                            break;
                                        }
                                    }
                                    if (!allPatchable) break;
                                }
                                if (allPatchable) {
                                    const auto& tmpl = tmplIt->second;
                                    item.Surface = tmpl.Surface;
                                    item.PackedConstants = tmpl.PackedConstants;
                                    item.TextureRequests = tmpl.TextureRequests;
                                    if (worldMat != tmpl.WorldMat) {
                                        for (const auto& ms : patchTbl.ModelSlots) {
                                            if (ms.BufferIndex < item.PackedConstants.Buffers.size() &&
                                                static_cast<size_t>(ms.Offset) + sizeof(glm::mat4) <= item.PackedConstants.Buffers[ms.BufferIndex].Bytes.size()) {
                                                std::memcpy(item.PackedConstants.Buffers[ms.BufferIndex].Bytes.data() + ms.Offset,
                                                            &worldMat, sizeof(glm::mat4));
                                            }
                                        }
                                    }
                                    if (!mat.GraphOverrides.empty()) {
                                        uint64_t ovGen = item.Surface.Generation ? item.Surface.Generation : 1ull;
                                        for (const auto& ov : mat.GraphOverrides) {
                                            for (unsigned char c : ov.Name) {
                                                ovGen = (ovGen ^ c) * 1099511628211ull;
                                            }
                                            ovGen = (ovGen ^ static_cast<uint64_t>(ov.Type)) * 1099511628211ull;
                                            const size_t count = static_cast<size_t>(ov.Type) + 1u;
                                            const uint32_t byteSize = static_cast<uint32_t>(count * sizeof(float));
                                            for (size_t ci = 0u; ci < count; ++ci) {
                                                ovGen = (ovGen ^ static_cast<uint64_t>(std::bit_cast<uint32_t>(ov.Value[ci]))) * 1099511628211ull;
                                            }
                                            const auto& slots = patchTbl.Params.at(ov.Name);
                                            for (const auto& slot : slots) {
                                                std::memcpy(item.PackedConstants.Buffers[slot.BufferIndex].Bytes.data() + slot.Offset,
                                                            ov.Value.data(), byteSize);
                                            }
                                        }
                                        item.Surface.Generation = ovGen ? ovGen : 1ull;
                                    }
                                    item.CustomGeneration = generation.Native;
                                    item.UseCustomShader = true;
                                    item.TextureOverrideKey = texKeyHash;
                                    if (!selected.Diagnostic.empty()) {
                                        item.Surface.Diagnostic = selected.Diagnostic;
                                        diagnostic(selected.Diagnostic);
                                    } else {
                                        m_MaterialFeedback[entityID] = { {}, generation.ID };
                                    }
                                    patchedTemplate = true;
                                }
                            }

                            if (!patchedTemplate) {
                                MaterialGraphInstance instance;
                                for (const auto& ov : mat.GraphOverrides) {
                                    MaterialValue val;
                                    val.Type = static_cast<MaterialValueType>(ov.Type);
                                    const size_t count = static_cast<size_t>(ov.Type) + 1u;
                                    val.Components.assign(ov.Value.begin(), ov.Value.begin() + count);
                                    instance.Overrides.emplace(ov.Name, std::move(val));
                                }
                                auto resolved = MaterialGraphRuntime::ResolveSurface(
                                    generation, item.Surface, instance, makeEngineValues(),
                                    mat.ProceduralTextureOverrides, mat.GraphTextureOverrides);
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
                                        item.TextureOverrideKey = texKeyHash;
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
                    }
                } else if (sourceMat.UseCustomShader) {
                    auto mat = sourceMat;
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
            const auto* meshRec = world.FindMeshRecord(meshInst);
            auto mesh = meshRec ? meshRec->NativeView : nullptr;
            const bool authored = meshIdx < world.MeshExtraction.Candidates;
            if (!mesh || !mesh->IsValid()) {
                if (authored) ++meshStats.InstancesUnresolved;
                continue;
            }

            if (!m_MaterialDiagnostics.empty()) m_MaterialDiagnostics.erase(meshInst.EntityID);
            glm::mat4 worldMat = meshInst.WorldTransform;
            const size_t submeshMatCount = std::max<size_t>(1u, world.GetSubmeshMaterialCount(meshInst));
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
            MeshCullBounds expanded;
            const bool known = ResolvedMeshBounds(world, meshIdx, mesh->GetBoundingMin(), mesh->GetBoundingMax(), expanded);
            const auto policy = known ? EvaluateMeshCulling(cullView, expanded,
                meshInst.MaxDrawDistance, meshInst.MinScreenSizePx) : MeshCullReason::Keep;
            bool frustumVisible = policy == MeshCullReason::Keep;
            if (frustumVisible && known) {
                glm::vec3 lo(expanded.Min), hi(expanded.Max);
                for (int axis = 0; axis < 3; ++axis) {
                    lo[axis] = std::nextafter(lo[axis], -std::numeric_limits<float>::infinity());
                    hi[axis] = std::nextafter(hi[axis], std::numeric_limits<float>::infinity());
                }
                frustumVisible = FrustumIntersectsBounds(frustumVP, glm::mat4(1.0f), lo, hi);
            }
            if (authored) meshStats.Record(policy, frustumVisible);
            // Preserve material records for other passes, even for rejected main-view geometry.
            if (policy != MeshCullReason::Keep && !retainCulledForDDGI && !viewInput.Settings.EnableShadows &&
                !viewInput.Settings.EnableRayTracing && world.ReflectionProbes.empty() && world.PlanarReflectors.empty())
                continue;
            const float actorSubsurfaceKey = (useSSS && nextSubsurfaceKey < (1u << 22) - 1u)
                ? static_cast<float>(++nextSubsurfaceKey)
                : 0.0f;

            for (size_t subIdx = 0u; subIdx < submeshMatCount; ++subIdx) {
                uint32_t subMatIdx = meshInst.MaterialIndex;
                if (subIdx < meshInst.SubmeshMaterialCount) {
                    const size_t entryOffset = static_cast<size_t>(meshInst.SubmeshMaterialOffset) + subIdx;
                    if (entryOffset < world.SubmeshMaterialIndices.size()) {
                        subMatIdx = world.SubmeshMaterialIndices[entryOffset];
                    }
                }
                const RenderMaterialData& subMat = world.GetSubmeshMaterialRecord(meshInst, subIdx);

                DrawItem item;
                item.WorldMeshIndex = static_cast<uint32_t>(meshIdx);
                item.ResetStaticMotion = !meshInst.HasMotionHistory;
                item.SubmeshIndex = static_cast<uint32_t>(subIdx);
                item.DiagnosticEntity = entityID;
                item.SubsurfaceObjectKey = actorSubsurfaceKey;
                item.StableUUID = meshInst.StableUUID;
                item.Mesh = mesh;
                item.LODIndex = selectedLOD;
                item.DecalReceiverMask = meshInst.DecalReceiverMask;
                item.LightChannelMask = meshInst.LightChannelMask;
                item.PushConsts.Model = worldMat;
                if (!resolveItemMaterial(meshInst.EntityID, subMat, subMatIdx, worldMat, false, item)) {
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
            if (!m_MaterialDiagnostics.empty()) m_MaterialDiagnostics.erase(skin.EntityID);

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
                item.SkinFlags = alloc.Flags;
                item.DiagnosticEntity = entityID;
                item.DecalReceiverMask = skin.DecalReceiverMask;
                item.LightChannelMask = skin.LightChannelMask;
                item.SubsurfaceObjectKey = actorSubsurfaceKey;
                item.StableUUID = skin.StableUUID;
                item.PushConsts.Model = skin.WorldTransform;
                item.PrevWorldTransform = prevSkinWorld;
                item.ContinuityEpoch = skin.ContinuityEpoch;
                item.HasSkinMotionHistory = hasSkinMotion;
                item.DistanceSq = distanceSq;

                if (!resolveItemMaterial(skin.EntityID, subMat, kInvalidRenderTableIndex, skin.WorldTransform, true, item)) {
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

} // namespace Kite::Passes
