#include <Kite/SceneExtraction.hpp>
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
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <type_traits>
#include <unordered_map>

#include "SceneExtractionInternal.hpp"

namespace Kite::Detail::SceneExtract {

    void ExtractProceduralAndFoliage(const Scene& scene,
                                     const SceneExtractionOptions& options,
                                     bool isGameplayView,
                                     bool hasFrustumCullMatrix,
                                     const glm::mat4& cameraFrustumVPZO,
                                     const PresentationMotionResolver& motionResolver,
                                     RenderWorld& world) {
        const auto& registry = scene.GetRegistry();
        // 6b. Procedural plugin meshes & textures (active in both Edit and Play modes)
        {
            const auto procTextures = scene.ExtractExtensionProceduralTextures();
            const auto procMeshes = scene.ExtractExtensionProceduralMeshes();
            const bool nativeReady = RHI::RHIDevice::Get().IsNativeReady();
            const uint64_t deviceEpoch = nativeReady ? RHI::RHIDevice::Get().GetEpoch() : 0ull;

            auto& gpuCache = GetProceduralGPUCache();
            std::lock_guard<std::mutex> cacheLock(gpuCache.Mutex);
            if (!nativeReady || gpuCache.DeviceEpoch != deviceEpoch) {
                gpuCache.Meshes.clear();
                gpuCache.Textures.clear();
                gpuCache.DeviceEpoch = deviceEpoch;
            }
            const uint64_t currentTick = ++gpuCache.Tick;

            std::unordered_map<ProceduralTextureCacheKey, std::pair<std::shared_ptr<const RHI::RHITexture>, uint64_t>, ProceduralTextureCacheKeyHasher> resolvedProcTextures;
            if (nativeReady && !procTextures.empty()) {
                resolvedProcTextures.reserve(procTextures.size());
                for (const auto& pt : procTextures) {
                    const ProceduralTextureCacheKey key{ pt.OwnerId, pt.TextureId };
                    auto& cached = gpuCache.Textures[key];
                    if (!cached.Texture || !cached.Texture->IsValid() || cached.ContentRevision != pt.ContentRevision) {
                        uint64_t bytes = 0;
                        cached.Texture = BuildProceduralRHITexture(pt, bytes);
                        cached.ContentRevision = pt.ContentRevision;
                        cached.ByteSize = bytes;
                    }
                    cached.LastUsedTick = currentTick;
                    if (cached.Texture) {
                        resolvedProcTextures.emplace(key, std::make_pair(cached.Texture, pt.ContentRevision));
                    }
                }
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
                        rmi.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(pm.Position[0], pm.Position[1], pm.Position[2])) *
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

                    if (nativeReady) {
                        const ProceduralMeshCacheKey mkey{ pm.OwnerId, pm.ProxyId, chosenLOD };
                        auto& cachedMesh = gpuCache.Meshes[mkey];
                        const auto& lod = pm.LODs[chosenLOD];
                        if (!cachedMesh.Mesh || !cachedMesh.Mesh->IsValid() || !cachedMesh.View || !cachedMesh.View->IsValid() ||
                            cachedMesh.ContentRevision != pm.ContentRevision) {
                            CopyProceduralVerticesToRHI(*lod.Vertices, scratchVertices);
                            auto mesh = std::make_shared<RHI::RHIMesh>();
                            if (mesh->Init(scratchVertices, *lod.Indices, "ProceduralPluginMesh")) {
                                cachedMesh.Mesh = std::move(mesh);
                                cachedMesh.View = cachedMesh.Mesh->CaptureView();
                                cachedMesh.ByteSize = lod.Vertices->size() * sizeof(RHI::RHIVertex3D) +
                                    lod.Indices->size() * sizeof(uint32_t);
                            } else {
                                cachedMesh.Mesh.reset();
                                cachedMesh.View.reset();
                                cachedMesh.ByteSize = 0;
                            }
                            cachedMesh.ContentRevision = pm.ContentRevision;
                        }
                        cachedMesh.LastUsedTick = currentTick;
                        meshRec.NativeMesh = cachedMesh.Mesh;
                        meshRec.NativeView = cachedMesh.View;
                    }

                    meshRec.MeshURI = "procedural://" + std::to_string(pm.OwnerId) + "/" + std::to_string(pm.ProxyId);
                    rmi.CastsShadows = pm.CastsShadows;
                    matRec.MaterialPath = pm.MaterialPath;
                    if (!pm.MaterialPath.empty()) {
                        const auto resolvedMatPath = FileSystem::ResolveAssetPath(PathFromUtf8(pm.MaterialPath));
                        const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(resolvedMatPath);
                        if (fmt == MaterialAssetFormat::Graph) {
                            MaterialComponent matComp;
                            matComp.AssetPath = pm.MaterialPath;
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
                            matRec.UseMaterialGraph = true;
                            matRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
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
                                matRec.MaterialPath = resolvedInstance.RootMasterPath;
                                matRec.MaterialInstancePath = resolvedInstance.InstancePath;
                                matRec.GraphPermutationKey = resolvedInstance.PermutationKey;
                                matRec.UseMaterialGraph = true;
                                matRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                                for (const auto& [name, val] : resolvedInstance.EffectiveScalarOverrides) {
                                    RenderGraphOverride rgo;
                                    rgo.Name = name;
                                    rgo.Type = static_cast<RenderGraphOverrideType>(val.Type);
                                    for (size_t c = 0; c < 4 && c < val.Components.size(); ++c) rgo.Value[c] = val.Components[c];
                                    matRec.GraphOverrides.push_back(std::move(rgo));
                                }
                                for (const auto& [name, texPath] : resolvedInstance.EffectiveTextureOverrides) {
                                    matRec.GraphTextureOverrides.push_back({name, texPath, 0ull});
                                }
                            } else {
                                MaterialComponent matComp;
                                matComp.AlbedoColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
                                matComp.EmissionColor = glm::vec3(1.0f, 0.0f, 1.0f);
                                matComp.EmissionIntensity = 1.0f;
                                matComp.SyncToRHI();
                                matRec.MaterialInstanceError = true;
                                matRec.MaterialInstanceDiagnostic = instDiag.Code + ": " + instDiag.Message;
                                matRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                            }
                        } else {
                            MaterialComponent matComp;
                            matComp.AssetPath = pm.MaterialPath;
                            matComp.MaterialAsset = MaterialCache::GetMaterial(resolvedMatPath);
                            if (matComp.MaterialAsset) {
                                matComp.SyncFromAsset();
                            }
                            matComp.SyncToRHI();
                            matRec.MaterialAsset = matComp.MaterialAsset;
                            matRec.RHIMaterialAsset = matComp.RHIMaterialAsset;
                        }
                    } else {
                        float proceduralCheckerScale = 0.0f;
                        for (const auto& sov : pm.ScalarOverrides) {
                            if (sov.Name == "ProceduralWorldChecker" && sov.Value[0] > 0.0f) {
                                proceduralCheckerScale = sov.Value[0];
                                break;
                            }
                        }
                        if (proceduralCheckerScale > 0.0f) {
                            // Matte anti-aliased world checkerboard for unmaterialized procedural meshes.
                            matRec.RHIMaterialAsset.reset();
                            matRec.PatternMode = 0;
                            matRec.AlbedoColor = glm::vec4(0.36f, 0.36f, 0.38f, 1.0f);
                            matRec.SecondaryColor = glm::vec4(0.14f, 0.14f, 0.15f, 1.0f);
                            matRec.TileScale = glm::vec2(proceduralCheckerScale, proceduralCheckerScale);
                            matRec.Roughness = 0.88f;
                            matRec.Metallic = 0.0f;
                        } else {
                            MaterialComponent defaultMat;
                            defaultMat.SyncToRHI();
                            matRec.RHIMaterialAsset = defaultMat.RHIMaterialAsset;
                        }
                    }

                    matRec.GraphOverrides.reserve(pm.ScalarOverrides.size());
                    for (const auto& sov : pm.ScalarOverrides) {
                        RenderGraphOverride rgo;
                        rgo.Name = sov.Name;
                        const uint8_t count = std::clamp<uint8_t>(sov.ComponentCount, 1u, 4u);
                        rgo.Type = static_cast<RenderGraphOverrideType>(count - 1u);
                        rgo.Value = sov.Value;
                        matRec.GraphOverrides.push_back(std::move(rgo));
                    }
                    matRec.ContentRevision = pm.ContentRevision;
                    matRec.ProceduralTextureOverrides.reserve(pm.TextureBindings.size());
                    for (const auto& tb : pm.TextureBindings) {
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
                    world.EmplaceMeshInstance(rmi, std::move(meshRec), std::move(matRec));
                }
            }

            std::erase_if(gpuCache.Meshes, [&](const auto& kv) {
                return (currentTick - kv.second.LastUsedTick) > 240ull;
            });
            std::erase_if(gpuCache.Textures, [&](const auto& kv) {
                return (currentTick - kv.second.LastUsedTick) > 240ull;
            });
            uint64_t totalBytes = 0;
            for (const auto& kv : gpuCache.Meshes) totalBytes += kv.second.ByteSize;
            for (const auto& kv : gpuCache.Textures) totalBytes += kv.second.ByteSize;
            MemoryTelemetryRegistry::Get().SetGauge(GetProceduralPluginGeometryDomainId(), totalBytes);

            // 6c. Instanced foliage batches & Persistent Grass Bend Map (M35-A0.1)
            const auto instBatches = scene.ExtractExtensionInstancedBatches();
            const auto bendStamps = scene.ExtractExtensionFoliageBendStamps();

            world.FoliageBendStamps.reserve(bendStamps.size());
            for (const auto& st : bendStamps) {
                RenderFoliageBendStamp rbs;
                rbs.OwnerId = st.OwnerId;
                rbs.StampId = st.StampId;
                rbs.Position = glm::vec3(st.Position[0], st.Position[1], st.Position[2]);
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
                                   nativeReady);
                world.GrassBendMap.WorldOriginXZ = bendState.Map.GetWorldOriginXZ();
                world.GrassBendMap.CoverageMeters = bendState.Map.GetCoverageMeters();
                world.GrassBendMap.Resolution = bendState.Map.GetResolution();
                world.GrassBendMap.RecoveryRate = bendState.Map.GetRecoveryRate();
                world.GrassBendMap.Texture = bendState.Map.GetTexture();
                world.GrassBendMap.ContentRevision = bendState.Map.GetContentRevision();
            }

            uint64_t foliageInstanceBytes = 0ull;
            world.InstancedBatches.reserve(instBatches.size());
            for (const auto& ib : instBatches) {
                if (!ib.Visible || !ib.Instances || ib.Instances->empty()) continue;
                RenderInstancedBatch rib;
                rib.OwnerId = ib.OwnerId;
                rib.BatchId = ib.BatchId;
                rib.ContentRevision = ib.ContentRevision;
                rib.BoundsMin = glm::vec3(ib.BoundsMin[0], ib.BoundsMin[1], ib.BoundsMin[2]);
                rib.BoundsMax = glm::vec3(ib.BoundsMax[0], ib.BoundsMax[1], ib.BoundsMax[2]);
                rib.ShadowPolicy = static_cast<RenderFoliageShadowPolicy>(ib.ShadowPolicy);
                rib.Visible = ib.Visible;
                rib.CullDistance = ib.CullDistance;
                rib.ScaleToZeroStart = ib.ScaleToZeroStart;
                rib.DitherTransitionWidth = ib.DitherTransitionWidth;
                rib.SpeciesId = ib.SpeciesId;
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
                foliageInstanceBytes += static_cast<uint64_t>(copiedInstances->size()) * sizeof(RenderFoliageInstancePOD);
                rib.Instances = std::move(copiedInstances);

                if (nativeReady && ib.InlineLODCount > 0u && ib.InlineLODs[0].Vertices && !ib.InlineLODs[0].Vertices->empty() &&
                    ib.InlineLODs[0].Indices && !ib.InlineLODs[0].Indices->empty()) {
                    const ProceduralMeshCacheKey key{ ib.OwnerId, ib.BatchId ^ 0x464F4C4900000000ull, 0u };
                    auto& cached = gpuCache.Meshes[key];
                    if (!cached.Mesh || !cached.Mesh->IsValid() || !cached.View || !cached.View->IsValid() ||
                        cached.ContentRevision != ib.ContentRevision) {
                        std::vector<RHI::RHIVertex3D> scratchVertices;
                        CopyProceduralVerticesToRHI(*ib.InlineLODs[0].Vertices, scratchVertices);
                        auto rhiMesh = std::make_shared<RHI::RHIMesh>();
                        if (rhiMesh->Init(scratchVertices, *ib.InlineLODs[0].Indices,
                                          "FoliageBatch_" + std::to_string(ib.BatchId))) {
                            cached.Mesh = std::move(rhiMesh);
                            cached.View = cached.Mesh->CaptureView();
                            cached.ByteSize = static_cast<uint64_t>(scratchVertices.size() * sizeof(RHI::RHIVertex3D) +
                                                                    ib.InlineLODs[0].Indices->size() * sizeof(uint32_t));
                        } else {
                            cached.Mesh.reset();
                            cached.View.reset();
                            cached.ByteSize = 0u;
                        }
                        cached.ContentRevision = ib.ContentRevision;
                    }
                    cached.LastUsedTick = currentTick;
                    rib.NativeMesh = cached.Mesh;
                    rib.NativeView = cached.View;
                }

                world.InstancedBatches.push_back(std::move(rib));
            }
            if (!world.InstancedBatches.empty() || !world.FoliageBendStamps.empty()) {
                foliageInstanceBytes += GetPersistentGrassBendState().Map.GetBackingBytes();
            }
            MemoryTelemetryRegistry::Get().SetGauge(GetFoliageInstancesDomainId(), foliageInstanceBytes);
        }
    }

    void ExtractSkeletalAndVFX(const Scene& scene,
                               const SceneExtractionOptions& options,
                               bool isGameplayView,
                               float presentationAlpha,
                               const PresentationMotionResolver& motionResolver,
                               RenderWorld& world) {
        const auto& registry = scene.GetRegistry();
        // Extract skinned instances strictly on CPU (GPU upload occurs in ResolveRenderWorldResources).
        for (auto entity : registry.view<TransformComponent, SkeletalMeshComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& mesh = registry.get<SkeletalMeshComponent>(entity);
            if (!mesh.Visible || !mesh.Mesh) continue;

            auto* animator = registry.try_get<AnimatorComponent>(entity);
            const bool lockSelectedLOD = options.SkeletalLODOverride.has_value() || mesh.ForcedLOD >= 0;
            const uint32_t requestedLOD = options.SkeletalLODOverride.value_or(
                mesh.ForcedLOD >= 0
                    ? static_cast<uint32_t>(mesh.ForcedLOD)
                    : ((animator && animator->AnimatorInstance) ? static_cast<uint32_t>(animator->CurrentLOD) : 0u));
            const BoneLODPlan* activePlan = (animator && animator->ActiveLODPlan.TotalBoneCount > 0)
                ? &animator->ActiveLODPlan
                : nullptr;
            const ResolvedSkeletalLODView resolvedLOD = mesh.Mesh->ResolveLODLevel(requestedLOD, activePlan);

            RenderSkinInstance skin;
            skin.EntityID = static_cast<uint32_t>(entity);
            if (registry.all_of<IDComponent>(entity)) {
                skin.StableUUID = registry.get<IDComponent>(entity).ID;
            }
            world.EntityToStableUUID.Set(skin.EntityID, skin.StableUUID);
            if (registry.all_of<TagComponent>(entity)) {
                skin.Tag = registry.get<TagComponent>(entity).Tag;
            }
            skin.MeshURI = mesh.AssetPath;
            skin.RequestedLOD = requestedLOD;
            skin.SelectedLOD = resolvedLOD.SelectedLOD;
            skin.LockSelectedLOD = lockSelectedLOD;
            skin.CompactPrefixPalette = resolvedLOD.CompactPrefixPalette;
            skin.ActiveBoneCount = resolvedLOD.ActiveBoneCount;
            skin.UsedLODFallback = resolvedLOD.FellBackToBase;
            skin.LODDiagnostic = resolvedLOD.Diagnostic;
            skin.RoutePolicy = options.SkinningRouteOverride.value_or(SkinningRoutePolicy::VertexShader);
            skin.SourceSkinnedMesh = mesh.Mesh;
            skin.Color = mesh.Color1;
            skin.CastsShadows = mesh.CastShadows;
            const uint32_t entityLayerBit = 1u << (GetEntityLayerIndex(registry, entity) & 31u);
            skin.DecalReceiverMask = mesh.ReceiveDecals ? (mesh.DecalReceiverMask & entityLayerBit) : 0u;
            skin.Selected = options.SelectedEntities && (options.SelectedEntities->find(skin.EntityID) != options.SelectedEntities->end());
            skin.Visible = mesh.Visible;
            skin.EnableNaniteDeformation = mesh.EnableNaniteDeformation;

            const auto submeshes = resolvedLOD.Submeshes;
            const auto slots = mesh.Mesh->GetMaterialSlots();
            const size_t submeshCount = std::max<size_t>(1, submeshes.size());
            skin.SubmeshMaterials.reserve(submeshCount);
            for (size_t s = 0; s < submeshCount; ++s) {
                const uint32_t slotIdx = submeshes.empty() ? 0u : submeshes[s].MaterialSlot;
                const std::string slotId = (slotIdx < slots.size() && !slots[slotIdx].Id.empty())
                    ? slots[slotIdx].Id
                    : std::to_string(slotIdx);
                std::string matRef;
                if (const auto ovIt = mesh.MaterialOverrides.find(slotId);
                    ovIt != mesh.MaterialOverrides.end() && !ovIt->second.empty()) {
                    matRef = ovIt->second;
                } else if (slotIdx < slots.size()) {
                    matRef = slots[slotIdx].DefaultMaterialRef;
                }
                RenderMaterialData subMat = BuildSkinSubmeshMaterialSnapshot(mesh, matRef);
                if (matRef.empty() && registry.all_of<MaterialComponent>(entity)) {
                    MeshInstance3D dummyMc;
                    dummyMc.TileScale = mesh.TileScale;
                    dummyMc.PatternMode = mesh.PatternMode;
                    subMat = BuildMaterialSnapshotUncached(registry.get<MaterialComponent>(entity), dummyMc);
                }
                skin.SubmeshMaterials.push_back(std::move(subMat));
            }

            const bool multiLODViewDynamic = !lockSelectedLOD && mesh.Mesh->GetLODCount() > 1u;
            const uint32_t compactPrefix = (!multiLODViewDynamic && resolvedLOD.CompactPrefixPalette)
                ? resolvedLOD.ActiveBoneCount
                : 0u;
            const std::span<const JointLocalBounds> jointBoundsForLOD = !resolvedLOD.JointBounds.empty()
                ? resolvedLOD.JointBounds
                : mesh.Mesh->GetJointBounds();

            skin.WorldTransform = motionResolver.ResolveWorld(entity);
            if (animator && animator->AnimatorInstance) {
                skin.InstanceGeneration = animator->AnimatorInstance->GetInstanceGeneration();
                skin.ContinuityEpoch = animator->ContinuityEpoch;

                const auto skel = animator->AnimatorInstance->GetSkeleton();
                const CachedPresentationPose* cachedPose =
                    SceneAnimationSystem::GetOrSamplePresentationPose(scene, entity, presentationAlpha, compactPrefix);
                const std::vector<glm::mat4>* globalsForBounds = nullptr;

                if (cachedPose) {
                    skin.WorldTransform = cachedPose->WorldTransform;
                    skin.BoneMatrices = cachedPose->SkinningMatrices;
                    skin.CurrPalette.resize(cachedPose->CurrPackedPalette.size());
                    if (!cachedPose->CurrPackedPalette.empty()) {
                        std::memcpy(skin.CurrPalette.data(), cachedPose->CurrPackedPalette.data(),
                                    cachedPose->CurrPackedPalette.size() * sizeof(RenderPackedBoneMatrix3x4));
                    }
                    skin.PrevPalette.resize(cachedPose->PrevPackedPalette.size());
                    if (!cachedPose->PrevPackedPalette.empty()) {
                        std::memcpy(skin.PrevPalette.data(), cachedPose->PrevPackedPalette.data(),
                                    cachedPose->PrevPackedPalette.size() * sizeof(RenderPackedBoneMatrix3x4));
                    }
                    skin.PrevWorldTransform = cachedPose->PrevWorldTransform;
                    skin.HasMotionHistory = cachedPose->HasMotionHistory;
                    globalsForBounds = &cachedPose->GlobalMatrices;
                } else {
                    skin.BoneMatrices = animator->AnimatorInstance->GetSkinningMatrices();
                    if (compactPrefix > 0u && compactPrefix < skin.BoneMatrices.size()) {
                        skin.BoneMatrices.resize(compactPrefix);
                    }
                    PackPaletteFromMatrices(skin.BoneMatrices, skin.CurrPalette);
                    skin.PrevPalette = skin.CurrPalette;
                    skin.PrevWorldTransform = skin.WorldTransform;
                    skin.HasMotionHistory = false;
                    globalsForBounds = &animator->AnimatorInstance->GetGlobalMatrices();
                }

                glm::vec3 localMin = resolvedLOD.BoundsMin;
                glm::vec3 localMax = resolvedLOD.BoundsMax;
                if (skel && !jointBoundsForLOD.empty() && globalsForBounds && !globalsForBounds->empty()) {
                    glm::vec3 defMin(0.0f), defMax(0.0f);
                    if (AnimationPose::ComputeDeformedBounds(*skel, jointBoundsForLOD,
                                                             *globalsForBounds, defMin, defMax)) {
                        localMin = defMin;
                        localMax = defMax;
                    }
                }
                TransformLocalAABBToWorld(localMin, localMax, skin.WorldTransform,
                                          skin.WorldBoundsMin, skin.WorldBoundsMax);
                skin.HasValidBounds = true;
            } else {
                const auto skel = mesh.Mesh->GetSkeleton();
                const size_t totalBoneCount = std::max<size_t>(1, mesh.Mesh->GetBoneCount());
                const size_t emitBoneCount = (compactPrefix > 0u && compactPrefix < totalBoneCount)
                    ? static_cast<size_t>(compactPrefix)
                    : totalBoneCount;
                std::vector<glm::mat4> bindGlobals;
                glm::vec3 localMin = resolvedLOD.BoundsMin;
                glm::vec3 localMax = resolvedLOD.BoundsMax;
                if (skel && skel->ComputeBindPoseGlobalTransforms(bindGlobals)) {
                    // Apply bind-pose skinning so rigs carrying unit-conversion root transforms
                    // (where GlobalBind * InverseBindMatrix != I) render at posed scale/orientation.
                    const auto& bones = skel->GetBones();
                    const size_t activeBones = std::min({ emitBoneCount, bindGlobals.size(), bones.size() });
                    skin.BoneMatrices.assign(emitBoneCount, glm::mat4(1.0f));
                    for (size_t i = 0; i < activeBones; ++i) {
                        skin.BoneMatrices[i] = bindGlobals[i] * bones[i].InverseBindMatrix;
                    }
                    if (!jointBoundsForLOD.empty()) {
                        glm::vec3 defMin(0.0f), defMax(0.0f);
                        if (AnimationPose::ComputeDeformedBounds(*skel, jointBoundsForLOD,
                                                                 bindGlobals, defMin, defMax)) {
                            localMin = defMin;
                            localMax = defMax;
                        }
                    }
                    PackPaletteFromMatrices(skin.BoneMatrices, skin.CurrPalette);
                } else {
                    skin.BoneMatrices.assign(emitBoneCount, glm::mat4(1.0f));
                    skin.CurrPalette.assign(emitBoneCount, RenderPackedBoneMatrix3x4{});
                }
                skin.PrevPalette = skin.CurrPalette;
                skin.PrevWorldTransform = skin.WorldTransform;
                skin.HasMotionHistory = false;
                TransformLocalAABBToWorld(localMin, localMax,
                                          skin.WorldTransform, skin.WorldBoundsMin, skin.WorldBoundsMax);
                skin.HasValidBounds = true;
            }

            world.Skins.push_back(std::move(skin));
        }
        const auto& vfxSystem = scene.GetVFXSystem();
        uint32_t nextStableOrder = 0;
        auto appendStack = [&](uint32_t entityId,
                               const VFXRuntimeInstance* parentInst,
                               const VFXRuntimeEmitterStack& stack,
                               const glm::vec3& pos,
                               const glm::quat& rot,
                               const glm::vec3& scale,
                               float maxRenderDistance) {
            const bool isGpuIndirect = (stack.ResolvedRoute == VFXExecutionRoute::GPU &&
                                        stack.GpuPoolKey != 0ull &&
                                        stack.GpuPoolCapacity > 0u);
            if (!stack.Visible || !stack.Enabled || (!isGpuIndirect && !stack.System)) return;
            const auto& ribbonOut = stack.RibbonBuilder.GetOutput();
            const bool isRibbon = (stack.OutputKind == VFXOutputKind::Ribbon);
            if (!isGpuIndirect) {
                const auto& pool = stack.System->GetPool();
                const uint32_t activeCount = pool.GetActiveCount();
                if (isRibbon ? ribbonOut.Indices.empty() : (activeCount == 0)) return;
            } else if (isRibbon) {
                return;
            }

            EmitterResources resources = stack.Resources;
            if (resources.MaterialPath.empty()) resources.MaterialPath = stack.Config.MaterialPath;

            RenderVFXEmitterBatch batch{};
            batch.EntityID = entityId;
            if (entityId != static_cast<uint32_t>(entt::null)) {
                if (const auto foundUuid = world.EntityToStableUUID.Find(entityId)) {
                    batch.EntityUUID = static_cast<uint64_t>(*foundUuid);
                }
            }
            batch.EmitterStableOrder = nextStableOrder++;
            batch.HeaderIndex = static_cast<uint32_t>(world.VFX.EmitterHeaders.size());
            batch.MaxRenderDistance = maxRenderDistance;
            const auto transform = stack.GetWorldTransform(pos, rot, scale);
            if (parentInst && VFXBounds::ValidateLocalBounds(parentInst->WorldBoundsMin, parentInst->WorldBoundsMax)) {
                batch.BoundsMin = parentInst->WorldBoundsMin;
                batch.BoundsMax = parentInst->WorldBoundsMax;
                batch.HasValidBounds = true;
            }
            if (isRibbon) {
                batch.GeometryMode = VFXGeometryMode::Ribbon;
                batch.RibbonAxial = (stack.Config.Ribbon.Alignment == VFXRibbonAlignment::Axial);
                batch.MaxMiterRatio = stack.Config.Ribbon.MaxMiterRatio;
                batch.CustomAxis = batch.RibbonAxial ? stack.Config.Ribbon.AxialAxis : stack.Config.CustomAxis;
                VFXRenderPlanner::PackRibbonOutput(
                    ribbonOut, world.VFX.RibbonNodes, world.VFX.RibbonIndices,
                    batch.RibbonNodeOffset, batch.RibbonNodeCount,
                    batch.RibbonIndexOffset, batch.RibbonIndexCount);
                if (batch.RibbonIndexCount == 0u) return;
                if (ribbonOut.HasBounds) {
                    if (batch.HasValidBounds) {
                        batch.BoundsMin = glm::min(batch.BoundsMin, ribbonOut.BoundsMin);
                        batch.BoundsMax = glm::max(batch.BoundsMax, ribbonOut.BoundsMax);
                    } else {
                        batch.BoundsMin = ribbonOut.BoundsMin;
                        batch.BoundsMax = ribbonOut.BoundsMax;
                        batch.HasValidBounds = true;
                    }
                }
            } else {
                uint32_t particleOffset = 0u;
                uint32_t packedCount = 0u;
                if (isGpuIndirect) {
                    batch.IsGpuIndirect = true;
                    batch.RequiresViewSort = false;
                    batch.GpuPoolKey = stack.GpuPoolKey;
                    batch.GpuPoolCapacity = stack.GpuPoolCapacity;
                    batch.ParticleOffset = 0u;
                    batch.ParticleCount = 1u;
                    batch.CustomDataOffset = 0u;
                    batch.CustomDataCount = 0u;
                } else {
                    const auto& pool = stack.System->GetPool();
                    particleOffset = static_cast<uint32_t>(world.VFX.Particles.size());
                    const uint32_t customOffset = static_cast<uint32_t>(world.VFX.CustomData.size());
                    packedCount = VFXRenderPlanner::PackPoolParticles(pool, stack.Config, world.VFX.Particles, &world.VFX.CustomData);
                    if (packedCount == 0) return;

                    batch.ParticleOffset = particleOffset;
                    batch.ParticleCount = packedCount;
                    batch.CustomDataOffset = customOffset;
                    batch.CustomDataCount = packedCount;
                }
                batch.GeometryMode = (stack.OutputKind == VFXOutputKind::Mesh)
                    ? VFXGeometryMode::Mesh
                    : VFXGeometryMode::Billboard;
                batch.CustomAxis = stack.Config.CustomAxis;
                batch.MeshPath = stack.MeshRef;
                batch.CastShadows = stack.Config.CastShadows;
                if (batch.GeometryMode == VFXGeometryMode::Mesh &&
                    RHI::RHIDevice::Get().IsNativeReady() &&
                    !batch.MeshPath.empty()) {
                    batch.MeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(batch.MeshPath);
                    if (batch.MeshAsset && batch.MeshAsset->IsValid()) {
                        batch.MeshView = batch.MeshAsset->CaptureView();
                    }
                }

                // Expand conservative bounds around live particles in world space so manually placed
                // particles are retained even if beyond default local BoundsMin/Max, while preserving
                // authored bounds when no particle has strayed outside.
                const bool simLocal = (stack.Config.SimulationSpace == ParticleSimulationSpace::Local);
                const glm::mat4 l2w = glm::translate(glm::mat4(1.0f), transform.Translation) *
                                      glm::mat4_cast(transform.Rotation) *
                                      glm::scale(glm::mat4(1.0f), transform.Scale);
                if (isGpuIndirect) {
                    const glm::vec3 halfExt(5.0f);
                    const glm::vec3 pMin = transform.Translation - halfExt;
                    const glm::vec3 pMax = transform.Translation + halfExt;
                    if (!batch.HasValidBounds) {
                        batch.BoundsMin = pMin;
                        batch.BoundsMax = pMax;
                        batch.HasValidBounds = true;
                    } else {
                        batch.BoundsMin = glm::min(batch.BoundsMin, pMin);
                        batch.BoundsMax = glm::max(batch.BoundsMax, pMax);
                    }
                } else {
                    for (uint32_t pi = 0; pi < packedCount; ++pi) {
                        const VFXRenderParticle& rp = world.VFX.Particles[particleOffset + pi];
                        const glm::vec3 wp = simLocal ? glm::vec3(l2w * glm::vec4(rp.Position, 1.0f)) : rp.Position;
                        const float pad = std::max({std::abs(rp.ScaleX), std::abs(rp.ScaleY), std::abs(rp.ScaleZ), 0.1f});
                        const glm::vec3 pMin = wp - glm::vec3(pad);
                        const glm::vec3 pMax = wp + glm::vec3(pad);
                        if (!batch.HasValidBounds) {
                            batch.BoundsMin = pMin;
                            batch.BoundsMax = pMax;
                            batch.HasValidBounds = true;
                        } else {
                            batch.BoundsMin = glm::min(batch.BoundsMin, pMin);
                            batch.BoundsMax = glm::max(batch.BoundsMax, pMax);
                        }
                    }
                }
            }

            batch.Orientation = ToVFXOrientationMode(stack.Config.Orientation);
            batch.SimulationSpace = ToVFXSimulationSpaceMode(stack.Config.SimulationSpace);
            batch.SortLayer = stack.SortLayer != 0 ? stack.SortLayer : stack.Config.SortLayer;
            batch.SortOrder = stack.SortOrder != 0 ? stack.SortOrder : stack.Config.SortOrder;
            batch.IncludeInReflectionCaptures = stack.Config.IncludeInReflectionCaptures;
            batch.HasLocalWorldRaycast = false;
            batch.SubFrameBlending = stack.Config.SubFrameBlending;
            batch.NearFadeEnabled = stack.Config.NearFadeEnabled;
            batch.NearFadeStart = stack.Config.NearFadeStart;
            batch.NearFadeEnd = stack.Config.NearFadeEnd;
            batch.FarFadeEnabled = stack.Config.FarFadeEnabled;
            batch.FarFadeStart = stack.Config.FarFadeStart;
            batch.FarFadeEnd = stack.Config.FarFadeEnd;
            batch.SoftnessDistance = stack.Config.SoftnessDistance;
            batch.VelocityStretch = stack.Config.VelocityStretch;
            batch.TextureCols = stack.Config.TextureCols;
            batch.TextureRows = stack.Config.TextureRows;
            batch.EmitterName = stack.Name;
            batch.MaterialPath = resources.MaterialPath;
            batch.TexturePath = resources.TexturePath;
            batch.NormalMapPath = resources.NormalMapPath;
            batch.UseTexture = resources.UseTexture;
            batch.UseNormalMap = resources.UseNormalMap;

            batch.Position = transform.Translation;
            batch.Rotation = transform.Rotation;
            batch.Scale = transform.Scale;

            VFXEmitterHeader header{};
            ResolveBatchMaterialAndHeader(batch, header, stack.Config, resources);
            batch.IsOpaqueOrCutoutMesh = (batch.GeometryMode == VFXGeometryMode::Mesh && batch.Material.DepthWrite);
            batch.RequiresViewSort = batch.IsGpuIndirect && !batch.IsOpaqueOrCutoutMesh &&
                (batch.BlendMode == VFXBlendMode::AlphaBlend ||
                 batch.BlendMode == VFXBlendMode::PremultipliedAlpha ||
                 batch.BlendMode == VFXBlendMode::Multiply);
            const uint32_t batchIndex = static_cast<uint32_t>(world.VFX.Batches.size());
            const bool emitGpuStep = batch.IsGpuIndirect;
            const bool batchRequiresSort = batch.RequiresViewSort;
            world.VFX.EmitterHeaders.push_back(header);
            world.VFX.Batches.push_back(std::move(batch));

            if (emitGpuStep) {
                RenderVFXGpuEmitterStep step{};
                step.RequiresViewSort = batchRequiresSort;
                step.PersistentPoolKey = stack.GpuPoolKey;
                step.CustomShaderKey = stack.GpuCustomShaderKey;
                step.LogicalTickID = stack.GpuLogicalTickID;
                step.PoolCapacity = stack.GpuPoolCapacity;
                step.BatchIndex = batchIndex;
                step.BridgeSpawnOffset = static_cast<uint32_t>(world.VFX.GpuBridgeSpawns.size());
                step.BridgeSpawnCount = static_cast<uint32_t>(stack.GpuBridgePositionsAndScales.size());
                for (size_t bi = 0; bi < step.BridgeSpawnCount; ++bi) {
                    VFXGpuBridgeSpawn bs{};
                    const glm::vec4 ps = stack.GpuBridgePositionsAndScales[bi];
                    const glm::vec4 vs = stack.GpuBridgeVelocitiesAndSalts[bi];
                    bs.Position = glm::vec3(ps);
                    bs.Scale = ps.w;
                    bs.Velocity = glm::vec3(vs);
                    std::memcpy(&bs.SeedSalt, &vs.w, sizeof(uint32_t));
                    bs.Color = stack.GpuBridgeColors[bi];
                    world.VFX.GpuBridgeSpawns.push_back(bs);
                }
                step.ResetPool = stack.GpuResetPending;
                step.SimulateStep = (step.ResetPool ||
                                     stack.GpuLogicalTickID > stack.GpuConsumedTickID ||
                                     stack.GpuPendingDeltaTime > 0.0f ||
                                     stack.GpuPendingSpawns > 0u ||
                                     step.BridgeSpawnCount > 0u);

                auto& params = step.Params;
                params.LocalToWorld = header.LocalToWorld;
                params.ConstantAccelAndGravity = glm::vec4(
                    stack.Config.Modules.Forces ? stack.Config.ConstantAcceleration : glm::vec3(0.0f),
                    stack.Config.Modules.Forces ? (stack.Config.GravityModifier * -9.81f) : 0.0f);
                params.TimeAndDrag = glm::vec4(
                    stack.GpuPendingDeltaTime,
                    stack.GpuSimulationTime,
                    stack.Config.Modules.Forces ? std::max(0.0f, stack.Config.Drag) : 0.0f,
                    stack.Config.EmissionRate);
                params.Ranges0 = glm::vec4(
                    std::max(0.01f, stack.Config.Lifetime.Min),
                    std::max(std::max(0.01f, stack.Config.Lifetime.Min), stack.Config.Lifetime.Max),
                    stack.Config.InitialSpeed.Min,
                    std::max(stack.Config.InitialSpeed.Min, stack.Config.InitialSpeed.Max));
                params.Ranges1 = glm::vec4(
                    stack.Config.StartSize.Min,
                    std::max(stack.Config.StartSize.Min, stack.Config.StartSize.Max),
                    stack.Config.EndSize.Min,
                    std::max(stack.Config.EndSize.Min, stack.Config.EndSize.Max));
                params.RotRanges = glm::vec4(
                    stack.Config.StartRotation.Min,
                    std::max(stack.Config.StartRotation.Min, stack.Config.StartRotation.Max),
                    stack.Config.AngularVelocity.Min,
                    std::max(stack.Config.AngularVelocity.Min, stack.Config.AngularVelocity.Max));
                params.StartColor = stack.Config.Modules.Color
                    ? (stack.Config.ColorOverLifetime.ColorKeys.empty()
                        ? stack.Config.StartColor
                        : glm::vec4(stack.Config.ColorOverLifetime.Evaluate(0.0f)))
                    : glm::vec4(1.0f);
                params.EndColor = stack.Config.Modules.Color
                    ? stack.Config.ColorOverLifetime.Evaluate(1.0f)
                    : glm::vec4(1.0f);

                const glm::vec3 rawDir = stack.Config.Shape.Direction;
                const float dirLen = glm::length(rawDir);
                const glm::vec3 normDir = (dirLen > 1e-5f) ? (rawDir / dirLen) : glm::vec3(0.0f, 1.0f, 0.0f);
                if (stack.Config.Shape.Type == ParticleEmitterShapeType::Box) {
                    params.ShapeParams = glm::vec4(stack.Config.Shape.BoxExtents, stack.Config.Shape.LineLength);
                } else {
                    params.ShapeParams = glm::vec4(
                        stack.Config.Shape.Radius,
                        stack.Config.Shape.Radius,
                        stack.Config.Shape.ConeAngle,
                        stack.Config.Shape.LineLength);
                }
                params.ShapeDirAndSurface = glm::vec4(normDir, stack.Config.Shape.SurfaceOnly ? 1.0f : 0.0f);

                const std::string& eid = stack.Id.empty() ? stack.Name : stack.Id;
                const uint32_t emitterSalt = VFXHashPRNG::HashString32(eid);
                params.CountsAndSeed = glm::uvec4(
                    stack.GpuPoolCapacity,
                    stack.GpuPendingSpawns,
                    parentInst ? parentInst->Seed : 1u,
                    emitterSalt);

                uint32_t simFlags = 0u;
                if (stack.Config.Modules.Size) simFlags |= 1u;
                if (stack.Config.Modules.Color || stack.Config.Modules.Alpha) simFlags |= 2u;
                if (step.ResetPool) simFlags |= 4u;
                if (stack.Config.FollowSceneWind && stack.Config.Modules.Forces) simFlags |= 16u;
                const uint32_t packedWindInf = static_cast<uint32_t>(
                    std::clamp(stack.Config.WindInfluence, 0.0f, 16.0f) * 4095.0f + 0.5f);
                simFlags |= (packedWindInf & 0xFFFFu) << 16u;
                params.FlagsAndBridge = glm::uvec4(
                    (stack.Config.SimulationSpace == ParticleSimulationSpace::Local) ? 1u : 0u,
                    static_cast<uint32_t>(stack.Config.Shape.Type),
                    step.BridgeSpawnCount,
                    simFlags);

                uint32_t flipFlags = (std::max(1u, stack.Config.TextureCols) & 0xFFu) |
                                     ((std::max(1u, stack.Config.TextureRows) & 0xFFu) << 8u);
                if (stack.Config.FlipbookLoopMode == ParticleFlipbookLoopMode::Clamp) flipFlags |= (1u << 16u);
                if (stack.Config.SubFrameBlending) flipFlags |= (1u << 17u);
                params.IndirectAndFlipbook = glm::uvec4(
                    6u,
                    std::max(1u, stack.Config.TotalFrames),
                    static_cast<uint32_t>(std::max(0.0f, stack.Config.AnimationCycles) * 1000.0f),
                    flipFlags);

                uint32_t exposedCount = 0u;
                if (parentInst) {
                    const auto bindings = VFXEffectCompiler::BuildExposedParamBindings(parentInst->EffectiveDefinition);
                    exposedCount = static_cast<uint32_t>(std::min<size_t>(bindings.size(), kVFXMaxExposedParamSlots));
                    for (uint32_t bi = 0u; bi < exposedCount; ++bi) {
                        const auto& binding = bindings[bi];
                        glm::vec4 packedVal = binding.DefaultPacked;
                        VFXTypedValue resolvedVal;
                        if (parentInst->ResolvedBlackboard.GetValue(binding.ParamId, resolvedVal)) {
                            packedVal = VFXEffectCompiler::PackExposedParamValue(resolvedVal);
                        }
                        if (binding.SlotIndex < kVFXMaxExposedParamSlots) {
                            params.ExposedParams[binding.SlotIndex] = packedVal;
                        }
                    }
                }
                params.BridgeSliceAndReserved = glm::uvec4(step.BridgeSpawnOffset, exposedCount, 0u, 0u);

                world.VFX.GpuEmitters.push_back(std::move(step));
            }
        };
        auto appendSystem = [&](uint32_t entityId, const std::shared_ptr<ParticleSystem>& system) {
            if (!system) return;
            const auto& pool = system->GetPool();
            const uint32_t activeCount = pool.GetActiveCount();
            if (activeCount == 0) return;

            const auto& cfg = system->GetConfig();
            const uint32_t particleOffset = static_cast<uint32_t>(world.VFX.Particles.size());
            const uint32_t customOffset = static_cast<uint32_t>(world.VFX.CustomData.size());
            const uint32_t packedCount = VFXRenderPlanner::PackPoolParticles(pool, cfg, world.VFX.Particles, &world.VFX.CustomData);
            if (packedCount == 0) return;

            RenderVFXEmitterBatch batch{};
            batch.EntityID = entityId;
            if (const auto foundUuid = world.EntityToStableUUID.Find(entityId)) {
                batch.EntityUUID = static_cast<uint64_t>(*foundUuid);
            }
            batch.EmitterStableOrder = nextStableOrder++;
            batch.ParticleOffset = particleOffset;
            batch.ParticleCount = packedCount;
            batch.HeaderIndex = static_cast<uint32_t>(world.VFX.EmitterHeaders.size());
            batch.CustomDataOffset = customOffset;
            batch.CustomDataCount = packedCount;
            batch.GeometryMode = VFXGeometryMode::Billboard;
            batch.Orientation = ToVFXOrientationMode(cfg.Orientation);
            batch.SimulationSpace = ToVFXSimulationSpaceMode(cfg.SimulationSpace);
            batch.SortLayer = cfg.SortLayer;
            batch.SortOrder = cfg.SortOrder;
            batch.IncludeInReflectionCaptures = cfg.IncludeInReflectionCaptures;
            batch.HasLocalWorldRaycast = false;
            batch.SubFrameBlending = cfg.SubFrameBlending;
            batch.NearFadeEnabled = cfg.NearFadeEnabled;
            batch.NearFadeStart = cfg.NearFadeStart;
            batch.NearFadeEnd = cfg.NearFadeEnd;
            batch.FarFadeEnabled = cfg.FarFadeEnabled;
            batch.FarFadeStart = cfg.FarFadeStart;
            batch.FarFadeEnd = cfg.FarFadeEnd;
            batch.SoftnessDistance = cfg.SoftnessDistance;
            batch.VelocityStretch = cfg.VelocityStretch;
            batch.TextureCols = cfg.TextureCols;
            batch.TextureRows = cfg.TextureRows;
            batch.CustomAxis = cfg.CustomAxis;
            batch.EmitterName = cfg.Name;

            EmitterResources res;
            res.MaterialPath = cfg.MaterialPath;
            VFXEmitterHeader header{};
            ResolveBatchMaterialAndHeader(batch, header, cfg, res);
            world.VFX.EmitterHeaders.push_back(header);
            world.VFX.Batches.push_back(std::move(batch));
        };
        for (auto entity : registry.view<TransformComponent, VFXComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& vfx = registry.get<VFXComponent>(entity);
            if (!vfx.Visible) continue;
            const auto* inst = vfxSystem.GetInstance(vfx.RuntimeHandle);
            if (!inst) continue;
            if (registry.all_of<IDComponent>(entity)) {
                world.EntityToStableUUID.Set(static_cast<uint32_t>(entity), registry.get<IDComponent>(entity).ID);
            }
            const auto owner = motionResolver.ResolveWorld(entity);
            glm::vec3 scale(glm::length(glm::vec3(owner[0])), glm::length(glm::vec3(owner[1])), glm::length(glm::vec3(owner[2])));
            auto axes = glm::mat3(owner);
            for (int a = 0; a < 3; ++a) axes[a] /= std::max(scale[a], 0.0001f);
            const glm::quat ownerRot = glm::quat_cast(axes);
            const glm::vec3 ownerPos = glm::vec3(owner[3]);
            for (const auto& stack : inst->Emitters) {
                appendStack(static_cast<uint32_t>(entity), inst, stack, ownerPos, ownerRot, scale, vfx.MaxRenderDistance);
            }
        }
        for (const auto& tInst : vfxSystem.GetTransientInstances()) {
            if (!tInst.Handle.IsValid() || !tInst.Playing) continue;
            for (const auto& stack : tInst.Emitters) {
                appendStack(static_cast<uint32_t>(entt::null), &tInst, stack,
                            tInst.LastWorldPosition, tInst.LastWorldRotation, tInst.LastWorldScale,
                            tInst.MaxRenderDistance);
            }
        }
        for (auto entity : registry.view<CharacterVFXComponent>()) {
            if (!IsEntityVisible(registry, entity, isGameplayView)) continue;
            if (!PassesCullingMask(registry, entity, options.CullingMask)) continue;
            const auto& vfx = registry.get<CharacterVFXComponent>(entity);
            if (!vfx.Enabled) continue;
            if (registry.all_of<IDComponent>(entity)) {
                world.EntityToStableUUID.Set(static_cast<uint32_t>(entity), registry.get<IDComponent>(entity).ID);
            }
            for (VFXInstanceHandle h : {vfx.FootstepHandle, vfx.LandingHandle}) {
                const auto* inst = vfxSystem.GetInstance(h);
                if (!inst) continue;
                for (const auto& stack : inst->Emitters) {
                    if (stack.Enabled) appendSystem(static_cast<uint32_t>(entity), stack.System);
                }
            }
        }
    }

} // namespace Kite::Detail::SceneExtract
