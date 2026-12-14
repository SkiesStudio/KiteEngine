#include <Kite/SceneExtraction.hpp>
#include <Kite/ProceduralVirtualGeometryRegistry.hpp>
#include <Kite/VirtualSplatPagePool.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/SimulationClock.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AnimationPose.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <type_traits>
#include <unordered_map>

#include "SceneExtractionInternal.hpp"

namespace Kite {
namespace {
    struct ProcMatCacheDep {
        std::filesystem::path Path;
        int64_t WriteTicks = 0;
        uintmax_t Size = 0;
    };
    struct ProcMatCacheEntry {
        uint64_t Epoch = 0;
        int64_t WriteTicks = 0;
        uintmax_t Size = 0;
        bool IsBuiltin = false;
        std::vector<ProcMatCacheDep> ExtraDeps;
        RenderMaterialRecord BaseRecord;
    };
    struct ProcMatCacheState {
        std::mutex Mutex;
        uint64_t DeviceEpoch = 0;
        std::shared_ptr<RHI::RHIMaterial> DefaultRHIMaterial;
        std::unordered_map<std::string, ProcMatCacheEntry> Entries;
        std::atomic<uint64_t> Hits{ 0 };
        std::atomic<uint64_t> Misses{ 0 };
    };
    ProcMatCacheState& GetProcMatCache() {
        static ProcMatCacheState s_Cache;
        return s_Cache;
    }
    void StatFile(const std::filesystem::path& p, int64_t& outTicks, uintmax_t& outSize) noexcept {
        std::error_code ec;
        outTicks = std::filesystem::last_write_time(p, ec).time_since_epoch().count();
        if (ec) outTicks = 0;
        ec.clear();
        outSize = std::filesystem::file_size(p, ec);
        if (ec) outSize = 0;
    }
}

    ProceduralMaterialCacheStats GetProceduralMaterialCacheStats() {
        auto& c = GetProcMatCache();
        return { c.Hits.load(std::memory_order_relaxed), c.Misses.load(std::memory_order_relaxed) };
    }

    void ResetProceduralMaterialCacheForTest() {
        auto& c = GetProcMatCache();
        std::lock_guard<std::mutex> lock(c.Mutex);
        c.Entries.clear();
        c.DefaultRHIMaterial.reset();
        c.Hits.store(0, std::memory_order_relaxed);
        c.Misses.store(0, std::memory_order_relaxed);
    }
}

namespace Kite::Detail::SceneExtract {

    void ResolveProceduralMaterialRecord(
        const std::string& materialPath,
        const std::vector<ExtensionProceduralScalarOverride>& scalarOverrides,
        const std::vector<ExtensionProceduralTextureBinding>& textureBindings,
        uint64_t contentRevision,
        const ResolvedProceduralTextureMap& resolvedProcTextures,
        RenderMaterialRecord& matRec) {
        auto& pmc = GetProcMatCache();
        const uint64_t epoch = RHI::RHIDevice::Get().IsNativeReady() ? RHI::RHIDevice::Get().GetEpoch() : 0ull;
        if (!materialPath.empty()) {
            const auto* builtinDoc = BuiltinMasterMaterials::FindBuiltin(materialPath);
            std::filesystem::path resolvedMatPath;
            int64_t writeTicks = 0;
            uintmax_t fileSize = 0;
            if (!builtinDoc) {
                resolvedMatPath = FileSystem::ResolveAssetPath(PathFromUtf8(materialPath));
                StatFile(resolvedMatPath, writeTicks, fileSize);
            }
            bool cacheHit = false;
            {
                std::lock_guard<std::mutex> lock(pmc.Mutex);
                if (pmc.DeviceEpoch != epoch) {
                    pmc.Entries.clear();
                    pmc.DefaultRHIMaterial.reset();
                    pmc.DeviceEpoch = epoch;
                }
                if (auto it = pmc.Entries.find(materialPath); it != pmc.Entries.end()) {
                    const auto& e = it->second;
                    if (e.Epoch == epoch && e.IsBuiltin == (builtinDoc != nullptr) &&
                        (e.IsBuiltin || (e.WriteTicks == writeTicks && e.Size == fileSize))) {
                        bool depsValid = true;
                        for (const auto& dep : e.ExtraDeps) {
                            int64_t dt = 0;
                            uintmax_t ds = 0;
                            StatFile(dep.Path, dt, ds);
                            if (dt != dep.WriteTicks || ds != dep.Size) { depsValid = false; break; }
                        }
                        if (depsValid) {
                            matRec = e.BaseRecord;
                            cacheHit = true;
                        }
                    }
                }
            }
            if (cacheHit) {
                pmc.Hits.fetch_add(1, std::memory_order_relaxed);
            } else {
                pmc.Misses.fetch_add(1, std::memory_order_relaxed);
                RenderMaterialRecord baseRec;
                baseRec.MaterialPath = materialPath;
                std::vector<ProcMatCacheDep> extraDeps;
                if (builtinDoc) {
                    MaterialComponent matComp;
                    matComp.AssetPath = materialPath;
                    matComp.UseMaterialGraph = true;
                    matComp.SurfaceType = StringToSurfaceType(builtinDoc->SurfaceType);
                    matComp.CullMode = StringToCullMode(builtinDoc->CullMode);
                    matComp.DepthWrite = builtinDoc->DepthWrite;
                    matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                        : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                        : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                    matComp.SyncToRHI();
                    baseRec.UseMaterialGraph = true;
                    baseRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                } else {
                    const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(resolvedMatPath);
                    if (fmt == MaterialAssetFormat::Graph) {
                        MaterialComponent matComp;
                        matComp.AssetPath = materialPath;
                        matComp.UseMaterialGraph = true;
                        MaterialGraphDocument doc;
                        if (MaterialGraph::Load(resolvedMatPath, doc)) {
                            matComp.SurfaceType = StringToSurfaceType(doc.SurfaceType);
                            matComp.CullMode = StringToCullMode(doc.CullMode);
                            matComp.DepthWrite = doc.DepthWrite;
                            matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                        }
                        matComp.SyncToRHI();
                        baseRec.UseMaterialGraph = true;
                        baseRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                    } else if (fmt == MaterialAssetFormat::Instance) {
                        ResolvedMaterialInstance resolvedInstance;
                        MaterialGraphDiagnostic instDiag;
                        if (MaterialInstanceResolver::ResolveFromPath(resolvedMatPath, resolvedInstance, &instDiag)) {
                            MaterialComponent matComp;
                            matComp.AssetPath = resolvedInstance.RootMasterPath;
                            matComp.UseMaterialGraph = true;
                            matComp.SurfaceType = StringToSurfaceType(resolvedInstance.EffectiveMasterGraph.SurfaceType);
                            matComp.CullMode = StringToCullMode(resolvedInstance.EffectiveMasterGraph.CullMode);
                            matComp.DepthWrite = resolvedInstance.EffectiveMasterGraph.DepthWrite;
                            matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
                            matComp.SyncToRHI();
                            baseRec.MaterialPath = resolvedInstance.HasLayerStack
                                ? resolvedInstance.InstancePath
                                : resolvedInstance.RootMasterPath;
                            baseRec.MaterialInstancePath = resolvedInstance.InstancePath;
                            baseRec.GraphPermutationKey = resolvedInstance.HasLayerStack
                                ? std::string{}
                                : resolvedInstance.PermutationKey;
                            baseRec.UseMaterialGraph = true;
                            baseRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                            for (const auto& [name, val] : resolvedInstance.EffectiveScalarOverrides) {
                                RenderGraphOverride rgo;
                                rgo.Name = name;
                                rgo.Type = static_cast<RenderGraphOverrideType>(val.Type);
                                for (size_t c = 0; c < 4 && c < val.Components.size(); ++c) rgo.Value[c] = val.Components[c];
                                baseRec.GraphOverrides.push_back(std::move(rgo));
                            }
                            for (const auto& [name, texPath] : resolvedInstance.EffectiveTextureOverrides) {
                                baseRec.GraphTextureOverrides.push_back({name, texPath, 0ull});
                            }
                            if (!resolvedInstance.RootMasterPath.empty() && !BuiltinMasterMaterials::FindBuiltin(resolvedInstance.RootMasterPath)) {
                                ProcMatCacheDep dep{ FileSystem::ResolveAssetPath(PathFromUtf8(resolvedInstance.RootMasterPath)), 0, 0 };
                                StatFile(dep.Path, dep.WriteTicks, dep.Size);
                                extraDeps.push_back(std::move(dep));
                            }
                        } else {
                            MaterialComponent matComp;
                            matComp.AlbedoColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
                            matComp.EmissionColor = glm::vec3(1.0f, 0.0f, 1.0f);
                            matComp.EmissionIntensity = 1.0f;
                            matComp.SyncToRHI();
                            baseRec.MaterialInstanceError = true;
                            baseRec.MaterialInstanceDiagnostic = instDiag.Code + ": " + instDiag.Message;
                            baseRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                        }
                    } else {
                        MaterialComponent matComp;
                        matComp.AssetPath = materialPath;
                        matComp.MaterialAsset = MaterialCache::GetMaterial(resolvedMatPath);
                        if (matComp.MaterialAsset) {
                            matComp.SyncFromAsset();
                        }
                        matComp.SyncToRHI();
                        baseRec.MaterialAsset = matComp.MaterialAsset;
                        baseRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                    }
                }
                matRec = baseRec;
                {
                    std::lock_guard<std::mutex> lock(pmc.Mutex);
                    if (pmc.Entries.size() >= 512u) pmc.Entries.clear();
                    pmc.Entries[materialPath] = ProcMatCacheEntry{
                        epoch, writeTicks, fileSize, builtinDoc != nullptr, std::move(extraDeps), std::move(baseRec)
                    };
                }
            }
        } else {
            matRec.MaterialPath.clear();
            float proceduralCheckerScale = 0.0f;
            for (const auto& sov : scalarOverrides) {
                if (sov.Name == "ProceduralWorldChecker" && sov.Value[0] > 0.0f) {
                    proceduralCheckerScale = sov.Value[0];
                    break;
                }
            }
            if (proceduralCheckerScale > 0.0f) {
                matRec.RHIMaterialAsset.reset();
                matRec.PatternMode = 0;
                matRec.AlbedoColor = glm::vec4(0.36f, 0.36f, 0.38f, 1.0f);
                matRec.SecondaryColor = glm::vec4(0.14f, 0.14f, 0.15f, 1.0f);
                matRec.TileScale = glm::vec2(proceduralCheckerScale, proceduralCheckerScale);
                matRec.Roughness = 0.88f;
                matRec.Metallic = 0.0f;
            } else {
                std::lock_guard<std::mutex> lock(pmc.Mutex);
                if (pmc.DeviceEpoch != epoch) {
                    pmc.Entries.clear();
                    pmc.DefaultRHIMaterial.reset();
                    pmc.DeviceEpoch = epoch;
                }
                if (!pmc.DefaultRHIMaterial) {
                    MaterialComponent defaultMat;
                    defaultMat.SyncToRHI();
                    pmc.DefaultRHIMaterial = defaultMat.RHIMaterialAsset;
                }
                matRec.RHIMaterialAsset = pmc.DefaultRHIMaterial;
            }
        }

            matRec.GraphOverrides.reserve(matRec.GraphOverrides.size() + scalarOverrides.size());
            float scalarDispMag = 0.0f;
            float scalarDispCenter = 0.5f;
            bool hasScalarDispMag = false;
            bool hasScalarDispCenter = false;
            for (const auto& sov : scalarOverrides) {
                if (sov.Name == "TerrainLayerTiling0") {
                    matRec.HasTerrainTessMetadata = true;
                    matRec.TerrainLayerTiling0 = { sov.Value[0], sov.Value[1], sov.Value[2], sov.Value[3] };
                    continue;
                }
                if (sov.Name == "TerrainLayerTiling1") {
                    matRec.HasTerrainTessMetadata = true;
                    matRec.TerrainLayerTiling1 = { sov.Value[0], sov.Value[1], sov.Value[2], sov.Value[3] };
                    continue;
                }
                if (sov.Name == "TerrainChunkSplatRect") {
                    matRec.HasTerrainTessMetadata = true;
                    matRec.TerrainChunkSplatRect = { sov.Value[0], sov.Value[1], sov.Value[2], sov.Value[3] };
                    continue;
                }
                if (sov.Name == "DisplacementMagnitude") {
                    scalarDispMag = std::clamp(std::abs(sov.Value[0]), 0.0f, MaterialParameterBounds::MaxDisplacementMagnitude);
                    hasScalarDispMag = true;
                } else if (sov.Name == "DisplacementCenter") {
                    scalarDispCenter = std::clamp(sov.Value[0], MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter);
                    hasScalarDispCenter = true;
                }
                RenderGraphOverride rgo;
                rgo.Name = sov.Name;
                const uint8_t count = std::clamp<uint8_t>(sov.ComponentCount, 1u, 4u);
                rgo.Type = static_cast<RenderGraphOverrideType>(count - 1u);
                rgo.Value = sov.Value;
                matRec.GraphOverrides.push_back(std::move(rgo));
            }
            if (hasScalarDispMag && scalarDispMag > 1e-5f) {
                matRec.UsesDisplacement = true;
                matRec.MaxDisplacementExtent = scalarDispMag;
                matRec.DisplacementCenter = hasScalarDispCenter ? scalarDispCenter : 0.5f;
            } else if (!matRec.UseMaterialGraph && matRec.RHIMaterialAsset) {
                const auto& rmd = matRec.RHIMaterialAsset->GetDesc();
                const bool wantsTess = (rmd.ReliefMode == MaterialReliefMode::NaniteTessellation) ||
                                       (rmd.ReliefMode == MaterialReliefMode::Auto && rmd.DisplacementMagnitude > 1e-5f);
                const bool hasHeightSrc = rmd.UseHeightMap || rmd.PackORMHeightInAlpha ||
                                          matRec.RHIMaterialAsset->HasTexture(RHI::RHITextureSlot::Height) ||
                                          matRec.RHIMaterialAsset->HasTexture(RHI::RHITextureSlot::Roughness);
                if (wantsTess && hasHeightSrc && rmd.DisplacementMagnitude > 1e-5f) {
                    matRec.UsesDisplacement = true;
                    matRec.MaxDisplacementExtent = std::clamp(rmd.DisplacementMagnitude,
                        MaterialParameterBounds::MinDisplacementMagnitude, MaterialParameterBounds::MaxDisplacementMagnitude);
                    matRec.DisplacementCenter = std::clamp(rmd.DisplacementCenter,
                        MaterialParameterBounds::MinDisplacementCenter, MaterialParameterBounds::MaxDisplacementCenter);
                }
            }
            matRec.ContentRevision = contentRevision;
            matRec.ProceduralTextureOverrides.reserve(textureBindings.size());
            for (const auto& tb : textureBindings) {
                const ProceduralTextureCacheKey tkey{ tb.OwnerId, tb.TextureId };
                if (const auto texIt = resolvedProcTextures.find(tkey); texIt != resolvedProcTextures.end()) {
                    RenderProceduralTextureOverride rtov;
                    rtov.SlotName = tb.SlotName;
                    rtov.Texture = texIt->second.first;
                    rtov.ContentRevision = texIt->second.second;
                    matRec.ContentRevision ^= (rtov.ContentRevision + 0x9e3779b97f4a7c15ull);
                    matRec.ProceduralTextureOverrides.push_back(std::move(rtov));
                }
            }
    }

    uint64_t MakeProceduralSubInstanceKey(uint64_t ownerId, uint64_t itemId) noexcept {
        uint64_t h = (ownerId ^ 0x9e3779b97f4a7c15ull) * 0xbf58476d1ce4e5b9ull;
        h ^= (itemId + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
        h ^= (h >> 30);
        h *= 0x94d049bb133111ebull;
        h ^= (h >> 31);
        return (h != 0ull) ? h : 1ull;
    }

    void EmitResolvedVirtualGeometryTiles(
        const std::vector<ResolvedVirtualGeometryTileOutput>& resolvedTiles,
        const glm::dvec3& originD,
        const std::shared_ptr<const RHI::RHITexture>& poolSplat0,
        const std::shared_ptr<const RHI::RHITexture>& poolSplat1,
        const std::shared_ptr<const RHI::RHITexture>& poolIndir,
        uint64_t poolRev,
        const ResolvedProceduralTextureMap& resolvedProcTextures,
        RenderWorld& world) {
        for (const auto& rt : resolvedTiles) {
            if (!rt.NativeView || !rt.NativeView->IsValid()) {
                continue;
            }
            RenderMeshInstance rmi{};
            rmi.SubInstanceKey = MakeProceduralSubInstanceKey(rt.OwnerId, rt.TileId);
            const glm::vec3 relPos = glm::vec3(rt.WorldOriginD - originD);
            rmi.WorldTransform = glm::translate(glm::mat4(1.0f), relPos);
            rmi.PrevWorldTransform = rmi.WorldTransform;
            rmi.HasMotionHistory = false;
            rmi.CastsShadows = ((rt.Flags & 0x2u) != 0u);

            RenderMeshRecord meshRec{};
            meshRec.MeshURI = "nanite_tile://" + std::to_string(rt.OwnerId) + "/" + std::to_string(rt.TileId);
            meshRec.StreamingKitebinPath = rt.CookedVPAGVfsPath;
            meshRec.NativeMesh = rt.NativeMesh;
            meshRec.NativeView = rt.NativeView;
            meshRec.OptionalMeshlets = rt.Meshlets;
            meshRec.CBVHBlob = rt.CBVHBlob;
            meshRec.InMemoryVPAG = rt.InMemoryVPAG;
            meshRec.ProceduralAssetKey = rt.ProceduralAssetKey;
            meshRec.ProceduralContentRevision = rt.ContentRevision;

            RenderMaterialRecord matRec{};
            ResolveProceduralMaterialRecord(
                rt.MaterialPath,
                rt.ScalarOverrides,
                rt.TextureBindings,
                rt.ContentRevision,
                resolvedProcTextures,
                matRec);
            auto appendSlotIfMissing = [&](const char* slotName, const std::shared_ptr<const RHI::RHITexture>& tex) {
                if (!tex || !tex->IsValid()) return;
                for (const auto& ov : matRec.ProceduralTextureOverrides) {
                    if (ov.SlotName == slotName) return;
                }
                matRec.ProceduralTextureOverrides.push_back({ slotName, tex, poolRev });
                matRec.ContentRevision ^= (poolRev + 0x9e3779b97f4a7c15ull);
            };
            appendSlotIfMissing("SplatAtlas0", poolSplat0);
            appendSlotIfMissing("SplatAtlas1", poolSplat1);
            appendSlotIfMissing("SplatIndirection", poolIndir);
            rmi.MaxDisplacementExtent = matRec.MaxDisplacementExtent;
            world.EmplaceMeshInstance(rmi, std::move(meshRec), std::move(matRec));
        }
    }

    void ExtractProceduralAndFoliage(const Scene& scene,
                                     const SceneExtractionOptions& options,
                                     bool isGameplayView,
                                     bool hasFrustumCullMatrix,
                                     const glm::mat4& cameraFrustumVPZO,
                                     const PresentationMotionResolver& motionResolver,
                                     RenderWorld& world) {
        const auto& registry = scene.GetRegistry();
        const auto extWaterBodies = scene.ExtractExtensionWaterBodies();
        struct WaterProxyResolved {
            std::shared_ptr<const RHI::RHIMesh> NativeMesh;
            std::shared_ptr<const RHI::RHIMeshView> NativeView;
            glm::mat4 WorldTransform{ 1.0f };
            glm::mat4 PrevWorldTransform{ 1.0f };
            bool Visible = true;
            bool Resolved = false;
        };
        auto makeWaterProxyKey = [](uint64_t ownerId, uint64_t proxyId) noexcept -> ProceduralMeshCacheKey {
            return { ownerId, proxyId, 0u };
        };
        std::unordered_map<ProceduralMeshCacheKey, WaterProxyResolved, ProceduralMeshCacheKeyHasher> waterProxyByKey;
        if (!extWaterBodies.empty()) {
            waterProxyByKey.reserve(extWaterBodies.size());
            for (const auto& wb : extWaterBodies) {
                if (wb.MeshProxyId != 0ull) {
                    waterProxyByKey.try_emplace(makeWaterProxyKey(wb.OwnerId, wb.MeshProxyId));
                }
            }
        }
        // 6b. Procedural plugin meshes & textures (active in both Edit and Play modes)
        {
            const auto procTextures = scene.ExtractExtensionProceduralTextures();
            const auto procMeshes = scene.ExtractExtensionProceduralMeshes();
            auto& device = RHI::RHIDevice::Get();
            const bool nativeReady = device.IsNativeReady();
            const bool canCreateGPU = nativeReady && device.CanCreateResources();
            const uint64_t deviceEpoch = nativeReady ? device.GetEpoch() : 0ull;

            auto& gpuCache = GetProceduralGPUCache();
            std::lock_guard<std::mutex> cacheLock(gpuCache.Mutex);
            if (!nativeReady || gpuCache.DeviceEpoch != deviceEpoch) {
                gpuCache.Meshes.clear();
                gpuCache.Textures.clear();
                gpuCache.DeviceEpoch = deviceEpoch;
            }
            const uint64_t currentTick = ++gpuCache.Tick;
            std::shared_ptr<PendingProceduralExtractionPayload> pendingPayload;
            auto ensurePending = [&]() -> PendingProceduralExtractionPayload& {
                if (!pendingPayload) {
                    pendingPayload = std::make_shared<PendingProceduralExtractionPayload>();
                    pendingPayload->DeviceEpoch = deviceEpoch;
                    pendingPayload->CacheTick = currentTick;
                }
                return *pendingPayload;
            };

            ResolvedProceduralTextureMap resolvedProcTextures;
            if (nativeReady && !procTextures.empty()) {
                uint64_t frameStagingBytes = 0ull;
                resolvedProcTextures.reserve(procTextures.size());
                if (canCreateGPU) {
                    for (const auto& pt : procTextures) {
                        std::shared_ptr<const RHI::RHITexture> builtTex;
                        SyncCachedProceduralTextureLocked(gpuCache, pt, currentTick, frameStagingBytes, builtTex);
                        if (builtTex) {
                            resolvedProcTextures.emplace(
                                ProceduralTextureCacheKey{ pt.OwnerId, pt.TextureId },
                                std::make_pair(std::move(builtTex), pt.ContentRevision));
                        }
                    }
                    const uint32_t stagingFrameDomain = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                        "TerrainStagingFrameUpload", MemoryDomainKind::LogicalBreakdown);
                    MemoryTelemetryRegistry::Get().SetGauge(stagingFrameDomain, frameStagingBytes);
                } else {
                    for (const auto& pt : procTextures) {
                        const ProceduralTextureCacheKey key{ pt.OwnerId, pt.TextureId };
                        if (const auto cit = gpuCache.Textures.find(key);
                            cit != gpuCache.Textures.end() &&
                            cit->second.Texture &&
                            cit->second.Texture->IsValid() &&
                            cit->second.ContentRevision == pt.ContentRevision) {
                            cit->second.LastUsedTick = currentTick;
                            resolvedProcTextures.emplace(key, std::make_pair(cit->second.Texture, pt.ContentRevision));
                        } else {
                            ensurePending().Textures.push_back(pt);
                        }
                    }
                }
            } else {
                const uint32_t stagingFrameDomain = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                    "TerrainStagingFrameUpload", MemoryDomainKind::LogicalBreakdown);
                MemoryTelemetryRegistry::Get().SetGauge(stagingFrameDomain, 0ull);
            }

            if (!procMeshes.empty()) {
                std::unordered_map<uint64_t, entt::entity> uuidToEntity;
                const auto idView = registry.view<IDComponent>();
                uuidToEntity.reserve(idView.size());
                for (const auto entity : idView) {
                    uuidToEntity.emplace(idView.get<IDComponent>(entity).ID, entity);
                }

                std::vector<RHI::RHIVertex3D> scratchVertices;
                for (const auto& pm : procMeshes) {
                    if (!pm.Visible || pm.LODCount == 0u) continue;

                    entt::entity linkedEntity = entt::null;
                    bool hasLinkedEntity = false;
                    if (pm.EntityHandle != 0ull) {
                        if (const auto entIt = uuidToEntity.find(pm.EntityHandle); entIt != uuidToEntity.end()) {
                            linkedEntity = entIt->second;
                            hasLinkedEntity = true;
                            if (!IsEntityVisible(registry, linkedEntity, isGameplayView) ||
                                !PassesCullingMask(registry, linkedEntity, options.CullingMask)) {
                                continue;
                            }
                        }
                    }

                    RenderMeshInstance rmi{};
                    rmi.SubInstanceKey = MakeProceduralSubInstanceKey(pm.OwnerId, pm.ProxyId);
                    RenderMeshRecord meshRec{};
                    RenderMaterialRecord matRec{};
                    if (hasLinkedEntity) {
                        rmi.EntityID = static_cast<uint32_t>(linkedEntity);
                        rmi.StableUUID = pm.EntityHandle;
                        world.EntityToStableUUID.Set(rmi.EntityID, rmi.StableUUID);
                        rmi.Selected = options.SelectedEntities &&
                            (options.SelectedEntities->find(rmi.EntityID) != options.SelectedEntities->end());
                    }

                    if (pm.UseEntityTransform && hasLinkedEntity && registry.all_of<TransformComponent>(linkedEntity)) {
                        motionResolver.ResolveMotion(linkedEntity, rmi.WorldTransform, rmi.PrevWorldTransform, rmi.HasMotionHistory);
                        rmi.TransformEpoch = registry.get<TransformComponent>(linkedEntity).TransformEpoch;
                    } else {
                        glm::quat q(pm.RotationWxyz[0], pm.RotationWxyz[1], pm.RotationWxyz[2], pm.RotationWxyz[3]);
                        if (glm::dot(q, q) > 1e-8f) {
                            q = glm::normalize(q);
                        } else {
                            q = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                        }
                        const glm::vec3 relProcPos = motionResolver.ApplyOrigin
                            ? glm::vec3(glm::dvec3(pm.Position[0], pm.Position[1], pm.Position[2]) - motionResolver.ViewOriginD)
                            : glm::vec3(pm.Position[0], pm.Position[1], pm.Position[2]);
                        rmi.WorldTransform = glm::translate(glm::mat4(1.0f), relProcPos) *
                            glm::mat4_cast(q) *
                            glm::scale(glm::mat4(1.0f), glm::vec3(pm.Scale[0], pm.Scale[1], pm.Scale[2]));
                        rmi.PrevWorldTransform = rmi.WorldTransform;
                        rmi.HasMotionHistory = false;
                    }

                    const uint32_t lodCount = std::min(pm.LODCount, static_cast<uint32_t>(pm.LODs.size()));
                    const glm::vec3 localCenter = 0.5f * (
                        glm::vec3(pm.LocalBoundsMin[0], pm.LocalBoundsMin[1], pm.LocalBoundsMin[2]) +
                        glm::vec3(pm.LocalBoundsMax[0], pm.LocalBoundsMax[1], pm.LocalBoundsMax[2]));
                    const glm::vec3 worldCenter = glm::vec3(rmi.WorldTransform * glm::vec4(localCenter, 1.0f));
                    const float viewDist = glm::length(worldCenter - world.Camera.Position);

                    uint32_t chosenLOD = UINT32_MAX;
                    uint32_t lastValidLOD = UINT32_MAX;
                    for (uint32_t li = 0; li < lodCount; ++li) {
                        const auto& lod = pm.LODs[li];
                        if (!lod.Vertices || lod.Vertices->empty() || !lod.Indices || lod.Indices->empty()) {
                            continue;
                        }
                        lastValidLOD = li;
                        if (lod.MaxDistance <= 0.0f || viewDist <= lod.MaxDistance) {
                            chosenLOD = li;
                            break;
                        }
                    }
                    if (chosenLOD == UINT32_MAX) {
                        chosenLOD = lastValidLOD;
                    }
                    if (chosenLOD == UINT32_MAX) {
                        continue;
                    }

                    bool deferMeshUpload = false;
                    const ProceduralMeshCacheKey mkey{ pm.OwnerId, pm.ProxyId, chosenLOD };
                    const auto& chosenLodData = pm.LODs[chosenLOD];
                    if (canCreateGPU) {
                        std::shared_ptr<RHI::RHIMesh> builtMesh;
                        std::shared_ptr<const RHI::RHIMeshView> builtView;
                        SyncCachedProceduralMeshLocked(
                            gpuCache,
                            mkey,
                            pm.ContentRevision,
                            *chosenLodData.Vertices,
                            *chosenLodData.Indices,
                            "ProceduralPluginMesh",
                            currentTick,
                            scratchVertices,
                            builtMesh,
                            builtView);
                        meshRec.NativeMesh = std::move(builtMesh);
                        meshRec.NativeView = std::move(builtView);
                    } else if (nativeReady) {
                        if (const auto cit = gpuCache.Meshes.find(mkey);
                            cit != gpuCache.Meshes.end() &&
                            cit->second.Mesh && cit->second.Mesh->IsValid() &&
                            cit->second.View && cit->second.View->IsValid() &&
                            cit->second.ContentRevision == pm.ContentRevision) {
                            cit->second.LastUsedTick = currentTick;
                            meshRec.NativeMesh = cit->second.Mesh;
                            meshRec.NativeView = cit->second.View;
                        } else {
                            deferMeshUpload = true;
                        }
                    }

                    meshRec.MeshURI = "procedural://" + std::to_string(pm.OwnerId) + "/" + std::to_string(pm.ProxyId);
                    if (auto wpIt = waterProxyByKey.find(makeWaterProxyKey(pm.OwnerId, pm.ProxyId));
                        wpIt != waterProxyByKey.end()) {
                        wpIt->second.NativeMesh = meshRec.NativeMesh;
                        wpIt->second.NativeView = meshRec.NativeView;
                        wpIt->second.WorldTransform = rmi.WorldTransform;
                        wpIt->second.PrevWorldTransform = rmi.PrevWorldTransform;
                        wpIt->second.Visible = true;
                        wpIt->second.Resolved = true;
                        if (deferMeshUpload) {
                            PendingProceduralMeshJob job;
                            job.CacheKey = mkey;
                            job.OwnerId = pm.OwnerId;
                            job.ProxyId = pm.ProxyId;
                            job.ContentRevision = pm.ContentRevision;
                            job.MeshIndex = kInvalidRenderTableIndex;
                            job.IsWaterProxy = true;
                            job.CodeLease = pm.CodeLease;
                            job.Vertices = chosenLodData.Vertices;
                            job.Indices = chosenLodData.Indices;
                            job.DebugName = "ProceduralPluginMesh";
                            ensurePending().MeshJobs.push_back(std::move(job));
                        }
                        continue;
                    }
                    rmi.CastsShadows = pm.CastsShadows;
                    ResolveProceduralMaterialRecord(
                        pm.MaterialPath,
                        pm.ScalarOverrides,
                        pm.TextureBindings,
                        pm.ContentRevision,
                        resolvedProcTextures,
                        matRec);
                    rmi.MaxDisplacementExtent = matRec.MaxDisplacementExtent;
                    const auto& pushedInst = world.EmplaceMeshInstance(rmi, std::move(meshRec), std::move(matRec));
                    if (deferMeshUpload) {
                        PendingProceduralMeshJob job;
                        job.CacheKey = mkey;
                        job.OwnerId = pm.OwnerId;
                        job.ProxyId = pm.ProxyId;
                        job.ContentRevision = pm.ContentRevision;
                        job.MeshIndex = pushedInst.MeshIndex;
                        job.IsWaterProxy = false;
                        job.CodeLease = pm.CodeLease;
                        job.Vertices = chosenLodData.Vertices;
                        job.Indices = chosenLodData.Indices;
                        job.DebugName = "ProceduralPluginMesh";
                        ensurePending().MeshJobs.push_back(std::move(job));
                    }
                    if (nativeReady && !canCreateGPU) {
                        for (const auto& tb : pm.TextureBindings) {
                            if (resolvedProcTextures.find({ tb.OwnerId, tb.TextureId }) == resolvedProcTextures.end()) {
                                ensurePending().MaterialTextureBindings.push_back({
                                    pushedInst.MaterialIndex, tb.SlotName, tb.OwnerId, tb.TextureId
                                });
                            }
                        }
                    }
                }
            }

            // 6b2. Nanite virtual geometry terrain tiles + virtual splat pages
            const auto extVGTiles = scene.ExtractExtensionVirtualGeometryTiles();
            const auto extSplatPages = scene.ExtractExtensionVirtualSplatPages();
            if (!extSplatPages.empty()) {
                auto& splatPool = VirtualSplatPagePool::Get();
                world.VirtualSplatPages.reserve(extSplatPages.size());
                for (const auto& sp : extSplatPages) {
                    RenderVirtualSplatPage dst{};
                    dst.TileX = sp.TileX;
                    dst.TileZ = sp.TileZ;
                    dst.ContentRevision = sp.ContentRevision;
                    dst.PageResolution = sp.PageResolution;
                    dst.Flags = sp.Flags;
                    dst.Splat0RGBA = sp.Splat0RGBA;
                    dst.Splat1RGBA = sp.Splat1RGBA;
                    if (sp.Splat0RGBA && !sp.Splat0RGBA->empty()) {
                        std::span<const uint8_t> s1 = sp.Splat1RGBA
                            ? std::span<const uint8_t>(*sp.Splat1RGBA)
                            : std::span<const uint8_t>{};
                        splatPool.UpsertPage(
                            sp.TileX, sp.TileZ, sp.ContentRevision, sp.PageResolution,
                            *sp.Splat0RGBA, s1, currentTick);
                    }
                    world.VirtualSplatPages.push_back(std::move(dst));
                }
                if (canCreateGPU) {
                    splatPool.UploadDirtyToGPU(true, deviceEpoch);
                } else if (nativeReady) {
                    ensurePending().HasPendingSplatPool = true;
                }
            }
            if (!extVGTiles.empty()) {
                const glm::dvec3 originD = motionResolver.ApplyOrigin ? motionResolver.ViewOriginD : glm::dvec3(0.0);
                if (canCreateGPU || !nativeReady) {
                    auto& splatPool = VirtualSplatPagePool::Get();
                    const auto poolSplat0 = splatPool.GetSplatAtlas0Texture();
                    const auto poolSplat1 = splatPool.GetSplatAtlas1Texture();
                    const auto poolIndir = splatPool.GetIndirectionTexture();
                    const uint64_t poolRev = splatPool.GetStats().ContentRevision;

                    std::vector<ResolvedVirtualGeometryTileOutput> resolvedTiles;
                    ProceduralVirtualGeometryRegistry::Get().SyncTiles(
                        extVGTiles, canCreateGPU, deviceEpoch, resolvedTiles);
                    EmitResolvedVirtualGeometryTiles(
                        resolvedTiles,
                        originD,
                        poolSplat0,
                        poolSplat1,
                        poolIndir,
                        poolRev,
                        resolvedProcTextures,
                        world);
                } else {
                    auto& pending = ensurePending();
                    pending.VGTiles = extVGTiles;
                    pending.VGOriginD = originD;
                }
            }

            std::erase_if(gpuCache.Meshes, [&](const auto& kv) {
                return (currentTick - kv.second.LastUsedTick) > 240ull;
            });
            std::erase_if(gpuCache.Textures, [&](const auto& kv) {
                return (currentTick - kv.second.LastUsedTick) > 240ull;
            });
            UpdateProceduralGeometryVRAMGauge(gpuCache);

            // 6c. Instanced foliage batches & Persistent Grass Bend Map (M35-A0.1)
            const auto instBatches = scene.ExtractExtensionInstancedBatches();
            const auto bendStamps = scene.ExtractExtensionFoliageBendStamps();

            world.FoliageBendStamps.reserve(bendStamps.size());
            const glm::dvec3 originD = motionResolver.ApplyOrigin ? motionResolver.ViewOriginD : glm::dvec3(0.0);
            for (const auto& st : bendStamps) {
                RenderFoliageBendStamp rbs;
                rbs.OwnerId = st.OwnerId;
                rbs.StampId = st.StampId;
                rbs.Position = glm::vec3(glm::dvec3(st.Position[0], st.Position[1], st.Position[2]) - originD);
                rbs.Radius = st.Radius;
                rbs.Velocity = glm::vec3(st.Velocity[0], st.Velocity[1], st.Velocity[2]);
                rbs.Strength = st.Strength;
                world.FoliageBendStamps.push_back(rbs);
            }

            {
                auto& bendState = GetPersistentGrassBendState();
                std::lock_guard<std::mutex> bendLock(bendState.Mutex);
                if (!bendState.Initialized) {
                    bendState.Map.Init(PersistentGrassBendMapDesc{});
                    bendState.Initialized = true;
                }
                const float dt = (bendState.LastSceneTime >= 0.0f && world.SceneTime >= bendState.LastSceneTime)
                    ? std::min(0.25f, world.SceneTime - bendState.LastSceneTime)
                    : 0.0f;
                bendState.LastSceneTime = world.SceneTime;
                bendState.Map.Step(glm::vec2(world.Camera.Position.x, world.Camera.Position.z),
                                   dt,
                                   world.FoliageBendStamps,
                                   canCreateGPU);
                world.GrassBendMap.WorldOriginXZ = bendState.Map.GetWorldOriginXZ();
                world.GrassBendMap.CoverageMeters = bendState.Map.GetCoverageMeters();
                world.GrassBendMap.Resolution = bendState.Map.GetResolution();
                world.GrassBendMap.RecoveryRate = bendState.Map.GetRecoveryRate();
                world.GrassBendMap.Texture = bendState.Map.GetTexture();
                world.GrassBendMap.ContentRevision = bendState.Map.GetContentRevision();
                if (nativeReady && !canCreateGPU &&
                    (!instBatches.empty() || !world.FoliageBendStamps.empty() || !world.GrassBendMap.Texture)) {
                    ensurePending().HasPendingGrassBendUpload = true;
                }
            }

            uint64_t foliageInstanceBytes = 0ull;
            world.InstancedBatches.reserve(instBatches.size());
            for (const auto& ib : instBatches) {
                if (!ib.Visible || !ib.Instances || ib.Instances->empty()) continue;
                RenderInstancedBatch rib;
                rib.OwnerId = ib.OwnerId;
                rib.BatchId = ib.BatchId;
                rib.ContentRevision = ib.ContentRevision;
                rib.BoundsMin = glm::vec3(glm::dvec3(ib.BoundsMin[0], ib.BoundsMin[1], ib.BoundsMin[2]) - originD);
                rib.BoundsMax = glm::vec3(glm::dvec3(ib.BoundsMax[0], ib.BoundsMax[1], ib.BoundsMax[2]) - originD);
                rib.ShadowPolicy = static_cast<RenderFoliageShadowPolicy>(ib.ShadowPolicy);
                rib.Visible = ib.Visible;
                rib.EnableNanite = ib.EnableNanite;
                rib.CullDistance = ib.CullDistance;
                rib.ScaleToZeroStart = ib.ScaleToZeroStart;
                rib.DitherTransitionWidth = ib.DitherTransitionWidth;
                rib.SpeciesId = ib.SpeciesId;
                rib.MaterialPath = ib.MaterialPath;
                rib.Material.MaterialPath = ib.MaterialPath;
                rib.MeshPaths = ib.MeshPaths;
                rib.LODDistances = ib.LODDistances;
                rib.LODCount = ib.LODCount;
                rib.ImpostorAlbedoPath = ib.ImpostorAlbedoPath;
                rib.ImpostorNormalPath = ib.ImpostorNormalPath;
                rib.ImpostorDepthPath = ib.ImpostorDepthPath;
                rib.VisibilityBitmask = ib.VisibilityBitmask;

                auto copiedInstances = std::make_shared<std::vector<RenderFoliageInstancePOD>>(ib.Instances->size());
                static_assert(sizeof(RenderFoliageInstancePOD) == sizeof(ExtensionFoliageInstancePOD));
                std::memcpy(copiedInstances->data(), ib.Instances->data(),
                            ib.Instances->size() * sizeof(RenderFoliageInstancePOD));
                if (motionResolver.ApplyOrigin) {
                    for (auto& pod : *copiedInstances) {
                        pod.TransformRow0[3] = static_cast<float>(static_cast<double>(pod.TransformRow0[3]) - originD.x);
                        pod.TransformRow1[3] = static_cast<float>(static_cast<double>(pod.TransformRow1[3]) - originD.y);
                        pod.TransformRow2[3] = static_cast<float>(static_cast<double>(pod.TransformRow2[3]) - originD.z);
                    }
                }
                foliageInstanceBytes += static_cast<uint64_t>(copiedInstances->size()) * sizeof(RenderFoliageInstancePOD);
                rib.Instances = std::move(copiedInstances);

                if (nativeReady && ib.InlineLODCount > 0u && ib.InlineLODs[0].Vertices && !ib.InlineLODs[0].Vertices->empty() &&
                    ib.InlineLODs[0].Indices && !ib.InlineLODs[0].Indices->empty()) {
                    const ProceduralMeshCacheKey key{ ib.OwnerId, ib.BatchId ^ 0x464F4C4900000000ull, 0u };
                    const std::string batchDebugName = "FoliageBatch_" + std::to_string(ib.BatchId);
                    if (canCreateGPU) {
                        std::vector<RHI::RHIVertex3D> scratchVertices;
                        std::shared_ptr<RHI::RHIMesh> builtMesh;
                        std::shared_ptr<const RHI::RHIMeshView> builtView;
                        SyncCachedProceduralMeshLocked(
                            gpuCache,
                            key,
                            ib.ContentRevision,
                            *ib.InlineLODs[0].Vertices,
                            *ib.InlineLODs[0].Indices,
                            batchDebugName,
                            currentTick,
                            scratchVertices,
                            builtMesh,
                            builtView);
                        rib.NativeMesh = std::move(builtMesh);
                        rib.NativeView = std::move(builtView);
                    } else if (const auto cit = gpuCache.Meshes.find(key);
                               cit != gpuCache.Meshes.end() &&
                               cit->second.Mesh && cit->second.Mesh->IsValid() &&
                               cit->second.View && cit->second.View->IsValid() &&
                               cit->second.ContentRevision == ib.ContentRevision) {
                        cit->second.LastUsedTick = currentTick;
                        rib.NativeMesh = cit->second.Mesh;
                        rib.NativeView = cit->second.View;
                    } else {
                        PendingInstancedBatchMeshJob job;
                        job.BatchIndex = static_cast<uint32_t>(world.InstancedBatches.size());
                        job.CacheKey = key;
                        job.ContentRevision = ib.ContentRevision;
                        job.CodeLease = ib.CodeLease;
                        job.Vertices = ib.InlineLODs[0].Vertices;
                        job.Indices = ib.InlineLODs[0].Indices;
                        job.DebugName = batchDebugName;
                        ensurePending().InstancedBatchMeshJobs.push_back(std::move(job));
                    }
                }

                world.InstancedBatches.push_back(std::move(rib));
            }
            if (!world.InstancedBatches.empty() || !world.FoliageBendStamps.empty()) {
                foliageInstanceBytes += GetPersistentGrassBendState().Map.GetBackingBytes();
            }
            MemoryTelemetryRegistry::Get().SetGauge(GetFoliageInstancesDomainId(), foliageInstanceBytes);

            // 6d. Physical Water bodies & SWE wake stamps (M48-A0.2, LWC ViewOriginD rebased)
            world.WaterBodies.reserve(extWaterBodies.size());
            for (const auto& wb : extWaterBodies) {
                RenderWaterBody dst;
                dst.OwnerId = wb.OwnerId;
                dst.WaterId = wb.WaterId;
                dst.EntityHandle = wb.EntityHandle;
                dst.MeshProxyId = wb.MeshProxyId;
                dst.ContentRevision = wb.ContentRevision;
                dst.Kind = static_cast<RenderWaterBodyKind>(static_cast<uint8_t>(wb.Kind));
                dst.Flags = wb.Flags;
                dst.AbsWorldOriginD = glm::dvec3(wb.WorldOriginD[0], wb.WorldOriginD[1], wb.WorldOriginD[2]);
                dst.Position = glm::vec3(dst.AbsWorldOriginD - originD);
                dst.BoundsMin = glm::vec3(wb.BoundsMin[0], wb.BoundsMin[1], wb.BoundsMin[2]);
                dst.BoundsMax = glm::vec3(wb.BoundsMax[0], wb.BoundsMax[1], wb.BoundsMax[2]);
                dst.SwellAmplitude = wb.SwellAmplitude;
                dst.SwellWavelength = wb.SwellWavelength;
                dst.SwellSteepness = wb.SwellSteepness;
                dst.Choppiness = wb.Choppiness;
                dst.WindCoupling = wb.WindCoupling;
                dst.WindDirectionDeg = wb.WindDirectionDeg;
                dst.WaveOctaves = wb.WaveOctaves;
                dst.ClipmapRadiusMeters = wb.ClipmapRadiusMeters;
                dst.ClipmapBaseCellMeters = wb.ClipmapBaseCellMeters;
                dst.ClipmapRingCount = wb.ClipmapRingCount;
                dst.DepthMeters = wb.DepthMeters;
                dst.ShorelineWidth = wb.ShorelineWidth;
                dst.FlowSpeed = wb.FlowSpeed;
                dst.FluidDensity = wb.FluidDensity;
                dst.AbsorptionRGB = glm::vec3(wb.AbsorptionRGB[0], wb.AbsorptionRGB[1], wb.AbsorptionRGB[2]);
                dst.ScatterRGB = glm::vec3(wb.ScatterRGB[0], wb.ScatterRGB[1], wb.ScatterRGB[2]);
                dst.Turbidity = wb.Turbidity;
                dst.SubsurfaceStrength = wb.SubsurfaceStrength;
                dst.IndexOfRefraction = wb.IndexOfRefraction;
                dst.RefractionDistortion = wb.RefractionDistortion;
                dst.NormalStrength = wb.NormalStrength;
                dst.Roughness = wb.Roughness;
                dst.FoamDepthFadeMeters = wb.FoamDepthFadeMeters;
                dst.FoamCrestThreshold = wb.FoamCrestThreshold;
                dst.CausticsIntensity = wb.CausticsIntensity;
                dst.ShorelineWetnessHeight = wb.ShorelineWetnessHeight;
                dst.MaterialPath = wb.MaterialPath;
                if (wb.MeshProxyId != 0ull) {
                    if (const auto wpIt = waterProxyByKey.find(makeWaterProxyKey(wb.OwnerId, wb.MeshProxyId));
                        wpIt != waterProxyByKey.end() && wpIt->second.Resolved) {
                        dst.NativeMesh = wpIt->second.NativeMesh;
                        dst.NativeView = wpIt->second.NativeView;
                        dst.MeshWorldTransform = wpIt->second.WorldTransform;
                        dst.PrevMeshWorldTransform = wpIt->second.PrevWorldTransform;
                        dst.HasMeshTransform = true;
                    }
                }
                world.WaterBodies.push_back(std::move(dst));
            }

            const auto extWaterWakes = scene.ExtractExtensionWaterWakeStamps();
            world.WaterWakeStamps.reserve(extWaterWakes.size());
            for (const auto& ws : extWaterWakes) {
                RenderWaterWakeStamp dst;
                dst.OwnerId = ws.OwnerId;
                dst.StampId = ws.StampId;
                dst.Position = glm::vec3(glm::dvec3(ws.WorldPositionD[0], ws.WorldPositionD[1], ws.WorldPositionD[2]) - originD);
                dst.RadiusMeters = ws.RadiusMeters;
                dst.VelocityXZ = glm::vec2(ws.VelocityXZ[0], ws.VelocityXZ[1]);
                dst.Strength = ws.Strength;
                dst.TurbidityDeposit = ws.TurbidityDeposit;
                dst.Flags = ws.Flags;
                world.WaterWakeStamps.push_back(dst);
            }

            // 6e. GPU Heightfield Terrain clipmaps & real-time deform stamps (M49-A0.1)
            const auto extTerrainClipmaps = scene.ExtractExtensionTerrainClipmaps();
            if (!extTerrainClipmaps.empty()) {
                world.TerrainClipmaps.reserve(extTerrainClipmaps.size());
                auto resolveTex = [&](uint64_t ownerId, uint64_t texId) -> std::shared_ptr<const RHI::RHITexture> {
                    if (texId == 0ull) return nullptr;
                    const ProceduralTextureCacheKey key{ ownerId, texId };
                    const auto it = resolvedProcTextures.find(key);
                    return (it != resolvedProcTextures.end()) ? it->second.first : nullptr;
                };
                for (const auto& tc : extTerrainClipmaps) {
                    RenderTerrainClipmap dst;
                    dst.OwnerId = tc.OwnerId;
                    dst.ClipmapId = tc.ClipmapId;
                    dst.EntityHandle = tc.EntityHandle;
                    dst.ContentRevision = tc.ContentRevision;
                    dst.Flags = tc.Flags;
                    dst.ClipmapRings = tc.ClipmapRings;
                    dst.AbsOriginD = glm::dvec3(tc.WorldOriginD[0], tc.WorldOriginD[1], tc.WorldOriginD[2]);
                    dst.Position = glm::vec3(dst.AbsOriginD - originD);
                    dst.BoundsMin = glm::vec3(tc.BoundsMin[0], tc.BoundsMin[1], tc.BoundsMin[2]);
                    dst.BoundsMax = glm::vec3(tc.BoundsMax[0], tc.BoundsMax[1], tc.BoundsMax[2]);
                    dst.SpacingMeters = tc.SpacingMeters;
                    dst.BaseCellMeters = tc.BaseCellMeters;
                    dst.ClipmapRadiusMeters = tc.ClipmapRadiusMeters;
                    dst.ElevationMeters = tc.ElevationMeters;
                    dst.MinHeightMeters = tc.MinHeightMeters;
                    dst.MaxHeightMeters = tc.MaxHeightMeters;
                    dst.TileVertsPerSide = tc.TileVertsPerSide;
                    dst.AtlasGridTilesX = tc.AtlasGridTilesX;
                    dst.AtlasGridTilesZ = tc.AtlasGridTilesZ;
                    dst.AtlasTexWidth = tc.AtlasTexWidth;
                    dst.AtlasTexHeight = tc.AtlasTexHeight;
                    dst.DeformGridMeters = tc.DeformGridMeters;
                    dst.DeformResolution = tc.DeformResolution;
                    dst.CollisionDeformThreshold = tc.CollisionDeformThreshold;
                    dst.RTProxyRadiusMeters = tc.RTProxyRadiusMeters;
                    dst.LayerCount = tc.LayerCount;
                    dst.MaterialPath = tc.MaterialPath;
                    dst.LayerTiling = tc.LayerTiling;
                    dst.POMHeightScale = tc.POMHeightScale;
                    dst.HeightmapAtlasTex = resolveTex(tc.OwnerId, tc.HeightmapAtlasTexId);
                    dst.Splat0AtlasTex = resolveTex(tc.OwnerId, tc.Splat0AtlasTexId);
                    dst.Splat1AtlasTex = resolveTex(tc.OwnerId, tc.Splat1AtlasTexId);
                    dst.HoleMaskTex = resolveTex(tc.OwnerId, tc.HoleMaskTexId);
                    dst.AlbedoArrayTex = resolveTex(tc.OwnerId, tc.AlbedoArrayTexId);
                    dst.NormalArrayTex = resolveTex(tc.OwnerId, tc.NormalArrayTexId);
                    dst.ORMArrayTex = resolveTex(tc.OwnerId, tc.ORMArrayTexId);
                    const uint32_t clipIdx = static_cast<uint32_t>(world.TerrainClipmaps.size());
                    if (nativeReady && !canCreateGPU) {
                        const bool missingTex =
                            (tc.HeightmapAtlasTexId != 0ull && !dst.HeightmapAtlasTex) ||
                            (tc.Splat0AtlasTexId != 0ull && !dst.Splat0AtlasTex) ||
                            (tc.Splat1AtlasTexId != 0ull && !dst.Splat1AtlasTex) ||
                            (tc.HoleMaskTexId != 0ull && !dst.HoleMaskTex) ||
                            (tc.AlbedoArrayTexId != 0ull && !dst.AlbedoArrayTex) ||
                            (tc.NormalArrayTexId != 0ull && !dst.NormalArrayTex) ||
                            (tc.ORMArrayTexId != 0ull && !dst.ORMArrayTex);
                        if (missingTex) {
                            PendingTerrainClipmapTexBindings cb{};
                            cb.ClipmapIndex = clipIdx;
                            cb.OwnerId = tc.OwnerId;
                            cb.HeightmapAtlasTexId = tc.HeightmapAtlasTexId;
                            cb.Splat0AtlasTexId = tc.Splat0AtlasTexId;
                            cb.Splat1AtlasTexId = tc.Splat1AtlasTexId;
                            cb.HoleMaskTexId = tc.HoleMaskTexId;
                            cb.AlbedoArrayTexId = tc.AlbedoArrayTexId;
                            cb.NormalArrayTexId = tc.NormalArrayTexId;
                            cb.ORMArrayTexId = tc.ORMArrayTexId;
                            ensurePending().ClipmapTextureBindings.push_back(cb);
                        }
                    }
                    world.TerrainClipmaps.push_back(std::move(dst));
                }
                UpdateTerrainClipmapVRAMGauge(world);
            } else {
                MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::TerrainClipmap, 0ull);
            }

            const auto extTerrainDeforms = scene.ExtractExtensionTerrainDeformStamps();
            if (!extTerrainDeforms.empty()) {
                world.TerrainDeformStamps.reserve(extTerrainDeforms.size());
                for (const auto& td : extTerrainDeforms) {
                    RenderTerrainDeformStamp dst;
                    dst.OwnerId = td.OwnerId;
                    dst.StampId = td.StampId;
                    dst.Position = glm::vec3(glm::dvec3(td.WorldPositionD[0], td.WorldPositionD[1], td.WorldPositionD[2]) - originD);
                    dst.PrevPosition = glm::vec3(glm::dvec3(td.PrevWorldPositionD[0], td.PrevWorldPositionD[1], td.PrevWorldPositionD[2]) - originD);
                    dst.RadiusMeters = td.RadiusMeters;
                    dst.DepthDeltaMeters = td.DepthDeltaMeters;
                    dst.RimHeightMeters = td.RimHeightMeters;
                    dst.ScorchOrMudFactor = td.ScorchOrMudFactor;
                    dst.Kind = static_cast<RenderTerrainDeformKind>(static_cast<uint8_t>(td.Kind));
                    dst.Flags = td.Flags;
                    world.TerrainDeformStamps.push_back(dst);
                }
            }
            if (pendingPayload) {
                world.PendingProceduralResources = std::move(pendingPayload);
            }
        }
    }

} // namespace Kite::Detail::SceneExtract
