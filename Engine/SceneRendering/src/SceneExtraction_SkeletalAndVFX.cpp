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
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/ParticleVectorField.hpp>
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
#include <glm/gtc/packing.hpp>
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
    void ExtractSkeletalAndVFX(const Scene& scene,
                               const SceneExtractionOptions& options,
                               bool isGameplayView,
                               float presentationAlpha,
                               const PresentationMotionResolver& motionResolver,
                               RenderWorld& world) {
        const auto& registry = scene.GetRegistry();
        std::unordered_map<uint32_t, int32_t> entityToSkinIndex;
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
            skin.RTParticipation = mesh.RTParticipation;
            skin.CastRTShadows = mesh.CastRTShadows;
            skin.VisibleInRTReflections = mesh.VisibleInRTReflections;
            const uint32_t entityLayerBit = 1u << (GetEntityLayerIndex(registry, entity) & 31u);
            skin.DecalReceiverMask = mesh.ReceiveDecals ? (mesh.DecalReceiverMask & entityLayerBit) : 0u;
            skin.LightChannelMask = mesh.LightChannelMask;
            skin.Selected = options.SelectedEntities && (options.SelectedEntities->find(skin.EntityID) != options.SelectedEntities->end());
            skin.Visible = mesh.Visible;
            skin.EnableNaniteDeformation = mesh.EnableNaniteDeformation;
            const bool useComponentSkinning = mesh.OverrideMeshSkinningMode || mesh.Skinning != SkinningMode::LBS;
            const SkinningMode resolvedSkinMode = useComponentSkinning ? mesh.Skinning : mesh.Mesh->GetPreferredSkinningMode();
            skin.SkinningMode = static_cast<uint8_t>(resolvedSkinMode);
            skin.HybridDQSBlendFactor = useComponentSkinning
                ? std::clamp(mesh.HybridDQSBlendFactor, 0.0f, 1.0f)
                : std::clamp(mesh.Mesh->GetDefaultHybridDQSBlendFactor(), 0.0f, 1.0f);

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

            const CachedPresentationPose* cachedPoseForMorph = nullptr;
            skin.WorldTransform = motionResolver.ResolveWorld(entity);
            if (animator && animator->AnimatorInstance) {
                skin.InstanceGeneration = animator->AnimatorInstance->GetInstanceGeneration();
                skin.ContinuityEpoch = animator->ContinuityEpoch;

                const auto skel = animator->AnimatorInstance->GetSkeleton();
                const CachedPresentationPose* cachedPose =
                    SceneAnimationSystem::GetOrSamplePresentationPose(scene, entity, presentationAlpha, compactPrefix);
                cachedPoseForMorph = cachedPose;
                const std::vector<glm::mat4>* globalsForBounds = nullptr;

                if (cachedPose) {
                    skin.WorldTransform = cachedPose->WorldTransform;
                    if (motionResolver.ApplyOrigin) {
                        skin.WorldTransform[3] = glm::vec4(
                            glm::vec3(motionResolver.ResolveWorldTranslationD(entity) - motionResolver.ViewOriginD), 1.0f);
                    }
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
                    if (motionResolver.ApplyOrigin) {
                        const glm::vec3 poseDelta = glm::vec3(cachedPose->WorldTransform[3]) - glm::vec3(cachedPose->PrevWorldTransform[3]);
                        skin.PrevWorldTransform[3] = glm::vec4(glm::vec3(skin.WorldTransform[3]) - poseDelta, 1.0f);
                    }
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

                ResolvedSkeletalMorphFrame morphFrame;
                if (SceneAnimationSystem::ResolveSkeletalMorphWeights(*mesh.Mesh, mesh, animator, cachedPoseForMorph, morphFrame)) {
                    skin.ActiveMorphWeights.reserve(morphFrame.ActiveWeights.size());
                    for (const auto& mw : morphFrame.ActiveWeights) {
                        skin.ActiveMorphWeights.push_back(RenderActiveMorphWeight{ mw.TargetIndex, mw.CurrWeight, mw.PrevWeight, 0u });
                    }
                    skin.MorphMaxAbsLocalDelta = morphFrame.ConservativeMaxAbsLocalDelta;
                    skin.HasPrevMorphWeights = morphFrame.HasPrevWeights;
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
                const float dqsPad = (skin.SkinningMode != 0u)
                    ? (0.08f * glm::length(glm::max(localMax - localMin, glm::vec3(0.0f))) + 0.02f)
                    : 0.0f;
                localMin -= skin.MorphMaxAbsLocalDelta + glm::vec3(dqsPad);
                localMax += skin.MorphMaxAbsLocalDelta + glm::vec3(dqsPad);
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

                ResolvedSkeletalMorphFrame morphFrame;
                if (SceneAnimationSystem::ResolveSkeletalMorphWeights(*mesh.Mesh, mesh, nullptr, nullptr, morphFrame)) {
                    skin.ActiveMorphWeights.reserve(morphFrame.ActiveWeights.size());
                    for (const auto& mw : morphFrame.ActiveWeights) {
                        skin.ActiveMorphWeights.push_back(RenderActiveMorphWeight{ mw.TargetIndex, mw.CurrWeight, mw.PrevWeight, 0u });
                    }
                    skin.MorphMaxAbsLocalDelta = morphFrame.ConservativeMaxAbsLocalDelta;
                    skin.HasPrevMorphWeights = morphFrame.HasPrevWeights;
                }
                const float dqsPad = (skin.SkinningMode != 0u)
                    ? (0.08f * glm::length(glm::max(localMax - localMin, glm::vec3(0.0f))) + 0.02f)
                    : 0.0f;
                localMin -= skin.MorphMaxAbsLocalDelta + glm::vec3(dqsPad);
                localMax += skin.MorphMaxAbsLocalDelta + glm::vec3(dqsPad);

                skin.PrevPalette = skin.CurrPalette;
                skin.PrevWorldTransform = skin.WorldTransform;
                skin.HasMotionHistory = false;
                TransformLocalAABBToWorld(localMin, localMax,
                                          skin.WorldTransform, skin.WorldBoundsMin, skin.WorldBoundsMax);
                skin.HasValidBounds = true;
            }

            entityToSkinIndex[skin.EntityID] = static_cast<int32_t>(world.Skins.size());
            world.Skins.push_back(std::move(skin));
        }
        const auto& vfxSystem = scene.GetVFXSystem();
        uint32_t nextStableOrder = 0;
        VFXLutAtlas frameCurveLut(128u);
        world.VFX.ViewOriginD = motionResolver.ViewOriginD;
        world.VFX.HasViewOriginD = motionResolver.ApplyOrigin;

        struct GpuEventWiring {
            uint8_t DeathChannel = 0xFFu;
            uint8_t CollisionChannel = 0xFFu;
            uint8_t BirthChannel = 0xFFu;
            uint8_t ListenChannel = 0xFFu;
            uint8_t DeathProb8 = 255u;
            uint8_t CollisionProb8 = 255u;
            uint8_t BirthProb8 = 255u;
            uint32_t EmitCount = 0u;
            uint32_t ListenFlags = 0u;
            float VelocityInheritScale = 1.0f;
            bool UsesEventRing = false;
            bool ListensToEventRing = false;
        };
        uint32_t nextGpuEventChannel = 0u;
        uint32_t vfxDecalsEmittedThisFrame = 0u;
        bool appendedVfxDecals = false;
        auto buildInstanceEventWiring = [&](const VFXRuntimeInstance& inst,
                                            std::vector<GpuEventWiring>& outWiring) {
            outWiring.assign(inst.Emitters.size(), GpuEventWiring{});
            auto findGpuStackIndex = [&](const std::string& targetName) -> size_t {
                if (targetName.empty()) return SIZE_MAX;
                for (size_t i = 0; i < inst.Emitters.size(); ++i) {
                    const auto& es = inst.Emitters[i];
                    if (es.Enabled && es.ResolvedRoute == VFXExecutionRoute::GPU &&
                        es.GpuPoolKey != 0ull && es.Id == targetName) {
                        return i;
                    }
                }
                for (size_t i = 0; i < inst.Emitters.size(); ++i) {
                    const auto& es = inst.Emitters[i];
                    if (es.Enabled && es.ResolvedRoute == VFXExecutionRoute::GPU &&
                        es.GpuPoolKey != 0ull && es.Name == targetName) {
                        return i;
                    }
                }
                return SIZE_MAX;
            };
            auto connectLink = [&](size_t srcIdx, size_t dstIdx, SubEmitterTrigger trigger,
                                   uint32_t emitCount, float prob,
                                   bool inheritVel, bool inheritCol, bool inheritPos, float velScale) {
                if (srcIdx >= outWiring.size() || dstIdx >= outWiring.size()) return;
                auto& dstW = outWiring[dstIdx];
                if (dstW.ListenChannel >= 64u) {
                    if (nextGpuEventChannel >= 64u) return;
                    dstW.ListenChannel = static_cast<uint8_t>(nextGpuEventChannel++);
                }
                const uint8_t ch = dstW.ListenChannel;
                dstW.EmitCount = std::max(dstW.EmitCount, std::clamp(emitCount, 1u, 200u));
                dstW.ListenFlags |= (inheritVel ? 1u : 0u) | (inheritCol ? 2u : 0u) | (inheritPos ? 4u : 0u);
                if (inheritVel) {
                    dstW.VelocityInheritScale = velScale;
                }
                dstW.UsesEventRing = true;
                dstW.ListensToEventRing = true;

                auto& srcW = outWiring[srcIdx];
                const uint8_t p8 = static_cast<uint8_t>(std::round(std::clamp(prob, 0.0f, 1.0f) * 255.0f));
                if (trigger == SubEmitterTrigger::Death) {
                    srcW.DeathChannel = ch;
                    srcW.DeathProb8 = p8;
                } else if (trigger == SubEmitterTrigger::Collision) {
                    srcW.CollisionChannel = ch;
                    srcW.CollisionProb8 = p8;
                } else if (trigger == SubEmitterTrigger::Birth) {
                    srcW.BirthChannel = ch;
                    srcW.BirthProb8 = p8;
                }
                srcW.UsesEventRing = true;
            };

            for (size_t si = 0; si < inst.Emitters.size(); ++si) {
                const auto& src = inst.Emitters[si];
                if (!src.Enabled || src.ResolvedRoute != VFXExecutionRoute::GPU || src.GpuPoolKey == 0ull) {
                    continue;
                }
                if (src.Config.Modules.SubEmitters) {
                    for (const auto& sub : src.Config.SubEmitters) {
                        const size_t ti = findGpuStackIndex(sub.TargetEmitterName);
                        if (ti != SIZE_MAX) {
                            connectLink(si, ti, sub.Trigger, sub.EmitCount, sub.Probability,
                                        sub.InheritVelocity, sub.InheritColor, true, sub.VelocityInheritance);
                        }
                    }
                }
            }
            for (const auto& link : inst.EffectiveDefinition.EventLinks) {
                const size_t si = findGpuStackIndex(link.SourceEmitterId);
                const size_t ti = findGpuStackIndex(link.TargetEmitterId);
                if (si != SIZE_MAX && ti != SIZE_MAX) {
                    connectLink(si, ti, link.Trigger, link.SpawnCount, link.Probability,
                                link.InheritVelocity, link.InheritColor, link.InheritPosition, 1.0f);
                }
            }
        };

        auto appendStack = [&](uint32_t entityId,
                               const VFXRuntimeInstance* parentInst,
                               const VFXRuntimeEmitterStack& stack,
                               const glm::vec3& pos,
                               const glm::quat& rot,
                               const glm::vec3& scale,
                               float maxRenderDistance,
                               const GpuEventWiring* evWiring) {
            const bool isRibbon = (stack.OutputKind == VFXOutputKind::Ribbon);
            const bool isBeam = (stack.OutputKind == VFXOutputKind::Beam);
            const bool isDecal = (stack.OutputKind == VFXOutputKind::Decal);
            const bool isStripOutput = (isRibbon || isBeam);
            const bool isGpuIndirect = (!isBeam && !isDecal &&
                                        stack.ResolvedRoute == VFXExecutionRoute::GPU &&
                                        stack.GpuPoolKey != 0ull &&
                                        stack.GpuPoolCapacity > 0u);
            if (!stack.Visible || !stack.Enabled || (!isGpuIndirect && !stack.System)) return;

            EmitterResources resources = stack.Resources;
            if (resources.MaterialPath.empty()) resources.MaterialPath = stack.Config.MaterialPath;

            if (isDecal) {
                const auto& decalCfg = stack.Config.Decal;
                const std::string& decalMatPath = !decalCfg.MaterialPath.empty()
                    ? decalCfg.MaterialPath
                    : resources.MaterialPath;
                if (decalMatPath.empty() || vfxDecalsEmittedThisFrame >= kVFXMaxDecalsPerFrame) {
                    return;
                }
                const auto& pool = stack.System->GetPool();
                const uint32_t activeCount = pool.GetActiveCount();
                if (activeCount == 0u) return;

                const uint32_t room = kVFXMaxDecalsPerFrame - vfxDecalsEmittedThisFrame;
                const uint32_t maxForEmitter = std::min(std::max(1u, decalCfg.MaxDecalsPerEmitter), room);
                const uint32_t emitCount = std::min(activeCount, maxForEmitter);

                const auto transform = stack.GetWorldTransform(pos, rot, scale);
                const bool simLocal = (stack.Config.SimulationSpace == ParticleSimulationSpace::Local);
                const glm::mat4 l2w = glm::translate(glm::mat4(1.0f), transform.Translation) *
                                      glm::mat4_cast(transform.Rotation) *
                                      glm::scale(glm::mat4(1.0f), transform.Scale);
                UUID baseUuid = 0;
                if (entityId != static_cast<uint32_t>(entt::null)) {
                    if (const auto foundUuid = world.EntityToStableUUID.Find(entityId)) {
                        baseUuid = *foundUuid;
                    }
                }
                const auto& positions = pool.GetPositions();
                const auto& velocities = pool.GetVelocities();
                const auto& colors = pool.GetColors();
                const auto& sizes = pool.GetSizes();
                const auto& rotations = pool.GetRotations();
                const auto& uids = pool.GetParticleUIDs();
                const glm::vec3 safeBoxExtents = glm::max(decalCfg.BoxExtents, glm::vec3(0.01f));

                for (uint32_t pi = 0u; pi < emitCount; ++pi) {
                    const glm::vec3 posWS = simLocal ? glm::vec3(l2w * glm::vec4(positions[pi], 1.0f)) : positions[pi];
                    const float rollRad = (pi < rotations.size()) ? rotations[pi] : 0.0f;
                    glm::mat4 rotMat = glm::mat4_cast(transform.Rotation) *
                                       glm::rotate(glm::mat4(1.0f), rollRad, glm::vec3(0.0f, 0.0f, 1.0f));
                    if (decalCfg.AlignToVelocity && pi < velocities.size()) {
                        const glm::vec3 velWS = simLocal
                            ? (glm::mat3(l2w) * velocities[pi])
                            : velocities[pi];
                        const float velLenSq = glm::dot(velWS, velWS);
                        if (velLenSq > 1e-8f && std::isfinite(velLenSq)) {
                            const glm::vec3 fwd = velWS * glm::inversesqrt(velLenSq);
                            const glm::vec3 upRef = (std::abs(fwd.y) < 0.99f)
                                ? glm::vec3(0.0f, 1.0f, 0.0f)
                                : glm::vec3(1.0f, 0.0f, 0.0f);
                            const glm::vec3 right = glm::normalize(glm::cross(fwd, upRef));
                            const glm::vec3 orthoUp = glm::normalize(glm::cross(right, fwd));
                            rotMat = glm::mat4(glm::mat3(right, orthoUp, -fwd));
                        }
                    }

                    const float pScale = (pi < sizes.size()) ? std::max(0.01f, sizes[pi]) : 1.0f;
                    const glm::vec3 scaledBox = glm::max(glm::vec3(0.01f), safeBoxExtents * pScale);
                    const glm::mat4 scaledWorld = glm::translate(glm::mat4(1.0f), posWS) *
                                                  rotMat *
                                                  glm::scale(glm::mat4(1.0f), scaledBox);
                    if (std::abs(glm::determinant(scaledWorld)) <= 1e-8f) continue;

                    RenderDecalVolume rdecal{};
                    rdecal.EntityID = entityId;
                    const uint64_t pUid = (pi < uids.size()) ? static_cast<uint64_t>(uids[pi]) : static_cast<uint64_t>(pi + 1u);
                    rdecal.StableUUID = UUID(static_cast<uint64_t>(baseUuid) ^ (pUid * 11400714819323198485ull));
                    rdecal.WorldTransform = scaledWorld;
                    rdecal.WorldToLocal = glm::inverse(scaledWorld);
                    rdecal.BoundsCenter = glm::vec3(scaledWorld[3]);
                    const glm::vec3 halfX = glm::vec3(scaledWorld[0]) * 0.5f;
                    const glm::vec3 halfY = glm::vec3(scaledWorld[1]) * 0.5f;
                    const glm::vec3 halfZ = glm::vec3(scaledWorld[2]) * 0.5f;
                    rdecal.BoundsRadius = glm::length(glm::abs(halfX) + glm::abs(halfY) + glm::abs(halfZ));
                    rdecal.MaterialPath = decalMatPath;
                    rdecal.MaterialHandle = 0;
                    rdecal.Priority = decalCfg.Priority;
                    rdecal.SortOrder = stack.SortOrder + decalCfg.SortOrder;
                    rdecal.LayerMask = decalCfg.LayerMask;
                    rdecal.ChannelMask = static_cast<DecalChannelMask>(decalCfg.ChannelMask);
                    rdecal.NormalBlendMode = DecalNormalBlendMode::ReorientedNormalMapping;
                    rdecal.FadeDistance = std::max(0.0f, decalCfg.FadeDistance);
                    rdecal.FadeRange = std::max(0.0f, decalCfg.FadeRange);
                    rdecal.AngleFadeStart = decalCfg.AngleFadeStart;
                    rdecal.AngleFadeEnd = decalCfg.AngleFadeEnd;
                    const glm::vec4 pCol = (pi < colors.size()) ? colors[pi] : glm::vec4(1.0f);
                    rdecal.TintColor = glm::vec4(glm::max(glm::vec3(pCol), glm::vec3(0.0f)), 1.0f);
                    rdecal.Opacity = std::clamp(pCol.a * decalCfg.Opacity, 0.0f, 1.0f);
                    rdecal.UVScale = decalCfg.UVScale;
                    rdecal.UVOffset = decalCfg.UVOffset;
                    rdecal.AffectStaticMeshes = decalCfg.AffectStaticMeshes;
                    rdecal.AffectSkeletalMeshes = decalCfg.AffectSkeletalMeshes;
                    rdecal.EditorOnly = false;
                    rdecal.Selected = false;
                    rdecal.DistanceToCamera = glm::distance(world.Camera.Position, rdecal.BoundsCenter);
                    world.Decals.push_back(std::move(rdecal));
                    ++vfxDecalsEmittedThisFrame;
                    appendedVfxDecals = true;
                }
                return;
            }

            const auto& ribbonOut = isBeam ? stack.BeamBuilder.GetOutput() : stack.RibbonBuilder.GetOutput();
            if (!isGpuIndirect) {
                const uint32_t activeCount = stack.System ? stack.System->GetPool().GetActiveCount() : 0u;
                if (isStripOutput ? ribbonOut.Indices.empty() : (activeCount == 0u)) return;
            }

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
            if (isStripOutput) {
                batch.GeometryMode = VFXGeometryMode::Ribbon;
                if (isBeam) {
                    batch.RibbonAxial = (stack.Config.Beam.Alignment == VFXRibbonAlignment::Axial);
                    batch.MaxMiterRatio = 2.0f;
                    batch.CustomAxis = batch.RibbonAxial ? stack.Config.Beam.AxialAxis : stack.Config.CustomAxis;
                } else {
                    batch.RibbonAxial = (stack.Config.Ribbon.Alignment == VFXRibbonAlignment::Axial);
                    batch.MaxMiterRatio = stack.Config.Ribbon.MaxMiterRatio;
                    batch.CustomAxis = batch.RibbonAxial ? stack.Config.Ribbon.AxialAxis : stack.Config.CustomAxis;
                }
                if (isGpuIndirect) {
                    batch.IsGpuIndirect = true;
                    batch.RequiresViewSort = false;
                    batch.GpuPoolKey = stack.GpuPoolKey;
                    batch.GpuPoolCapacity = stack.GpuPoolCapacity;
                    batch.RibbonNodeOffset = 0u;
                    batch.RibbonNodeCount = 0u;
                    batch.RibbonIndexOffset = 0u;
                    batch.RibbonIndexCount = 1u;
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

                    const auto& plCfg = stack.Config.ParticleLight;
                    if (plCfg.Enabled && plCfg.Ratio > 0.0f && plCfg.Range > 0.0f && plCfg.Intensity > 0.0f &&
                        packedCount > 0u && world.VFX.CpuParticleLights.size() < kVFXMaxParticleLightsPerFrame) {
                        const uint32_t maxForEmitter = std::min(
                            std::max(1u, plCfg.MaxLightsPerEmitter), kVFXMaxParticleLightsPerEmitter);
                        const float ratio = std::clamp(plCfg.Ratio, 0.0f, 1.0f);
                        const uint32_t wantCount = std::min(
                            maxForEmitter,
                            std::max(1u, static_cast<uint32_t>(std::ceil(static_cast<float>(packedCount) * ratio))));
                        for (uint32_t li = 0u; li < wantCount; ++li) {
                            if (world.VFX.CpuParticleLights.size() >= kVFXMaxParticleLightsPerFrame) break;
                            const uint32_t pi = std::min(packedCount - 1u, (li * packedCount) / wantCount);
                            const VFXRenderParticle& rp = world.VFX.Particles[particleOffset + pi];
                            const glm::vec2 rg = glm::unpackHalf2x16(rp.ColorRG_Half);
                            const glm::vec2 ba = glm::unpackHalf2x16(rp.ColorBA_Half);
                            const glm::vec3 posWS = simLocal
                                ? glm::vec3(l2w * glm::vec4(rp.Position, 1.0f))
                                : rp.Position;
                            const float maxScale = std::max({std::abs(rp.ScaleX), std::abs(rp.ScaleY), std::abs(rp.ScaleZ), 0.01f});
                            const float range = plCfg.Range * (plCfg.SizeAffectsRange ? maxScale : 1.0f);
                            const float intensity = plCfg.Intensity * (plCfg.AlphaAffectsIntensity ? std::clamp(ba.y, 0.0f, 1.0f) : 1.0f);
                            const glm::vec3 rgb = plCfg.ColorTint * (plCfg.UseParticleColor
                                ? glm::max(glm::vec3(rg.x, rg.y, ba.x), glm::vec3(0.0f))
                                : glm::vec3(1.0f));
                            if (range > 1e-4f && intensity > 1e-4f) {
                                VFXGpuParticleLight pl{};
                                pl.PositionAndRange = glm::vec4(posWS, range);
                                pl.ColorAndIntensity = glm::vec4(rgb, intensity);
                                world.VFX.CpuParticleLights.push_back(pl);
                            }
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
            batch.FlowMapPath = resources.FlowMapPath;
            batch.UseTexture = resources.UseTexture;
            batch.UseNormalMap = resources.UseNormalMap;
            batch.UseFlowMap = resources.UseFlowMap;
            batch.FlowMapStrength = stack.Config.FlowMapStrength;

            batch.Position = transform.Translation;
            batch.Rotation = transform.Rotation;
            batch.Scale = transform.Scale;

            VFXEmitterHeader header{};
            ResolveBatchMaterialAndHeader(batch, header, stack.Config, resources);
            batch.IsOpaqueOrCutoutMesh = (batch.GeometryMode == VFXGeometryMode::Mesh && batch.Material.DepthWrite);
            if (!batch.IsOpaqueOrCutoutMesh && batch.BlendMode != VFXBlendMode::Multiply) {
                if (stack.Config.OffscreenResolution == VFXOffscreenResolution::Half) {
                    batch.RenderResolution = VFXRenderResolution::Half;
                } else if (stack.Config.OffscreenResolution == VFXOffscreenResolution::Quarter) {
                    batch.RenderResolution = VFXRenderResolution::Quarter;
                } else {
                    batch.RenderResolution = VFXRenderResolution::Full;
                }
            } else {
                batch.RenderResolution = VFXRenderResolution::Full;
            }
            batch.RequiresViewSort = batch.IsGpuIndirect && !batch.IsOpaqueOrCutoutMesh &&
                (batch.GeometryMode != VFXGeometryMode::Ribbon) &&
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
                step.LightConfig.Enabled = stack.Config.ParticleLight.Enabled &&
                    stack.Config.ParticleLight.Ratio > 0.0f &&
                    stack.Config.ParticleLight.Range > 0.0f &&
                    stack.Config.ParticleLight.Intensity > 0.0f;
                step.LightConfig.MaxLights = std::min(
                    std::max(1u, stack.Config.ParticleLight.MaxLightsPerEmitter), kVFXMaxParticleLightsPerEmitter);
                step.LightConfig.Ratio = std::clamp(stack.Config.ParticleLight.Ratio, 0.0f, 1.0f);
                step.LightConfig.Range = stack.Config.ParticleLight.Range;
                step.LightConfig.Intensity = stack.Config.ParticleLight.Intensity;
                step.LightConfig.ColorTint = stack.Config.ParticleLight.ColorTint;
                step.LightConfig.UseParticleColor = stack.Config.ParticleLight.UseParticleColor;
                step.LightConfig.SizeAffectsRange = stack.Config.ParticleLight.SizeAffectsRange;
                step.LightConfig.AlphaAffectsIntensity = stack.Config.ParticleLight.AlphaAffectsIntensity;
                step.LightConfig.SimulationSpace = batch.SimulationSpace;
                step.LightConfig.LocalToWorld = header.LocalToWorld;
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
                step.PrewarmTickCount = std::min<uint32_t>(stack.GpuPendingPrewarmTicks, 600u);
                step.PrewarmStepDt = std::max(stack.GpuPrewarmStepDt, 1e-4f);
                const bool usesEventRing = (evWiring != nullptr && evWiring->UsesEventRing);
                const bool listensEventRing = (evWiring != nullptr && evWiring->ListensToEventRing);
                step.UsesEventRing = usesEventRing;
                step.ListensToEventRing = listensEventRing;
                step.SimulateStep = (step.ResetPool ||
                                     step.PrewarmTickCount > 0u ||
                                     stack.GpuLogicalTickID > stack.GpuConsumedTickID ||
                                     stack.GpuPendingDeltaTime > 0.0f ||
                                     stack.GpuPendingSpawns > 0u ||
                                     step.BridgeSpawnCount > 0u ||
                                     usesEventRing ||
                                     listensEventRing);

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
                params.StartColor = stack.Config.StartColor;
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
                if (stack.Config.Modules.Color) simFlags |= 2u;
                if (step.ResetPool) simFlags |= 4u;
                if (stack.Config.FollowSceneWind && stack.Config.Modules.Forces) simFlags |= 16u;
                if (stack.Config.VelocityOverLifetimeLocalSpace) simFlags |= 64u;
                if (stack.Config.ForceOverLifetimeLocalSpace) simFlags |= 128u;
                if (stack.Config.Modules.Forces) simFlags |= 256u;
                if (stack.Config.Modules.Speed) simFlags |= 512u;
                if (stack.Config.Modules.Alpha) simFlags |= 2048u;

                if (stack.Config.Modules.Size) {
                    const VFXFloatDistribution sizeDist = stack.Config.UseSizeDistribution
                        ? stack.Config.SizeDistribution
                        : VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromFloatCurve(stack.Config.SizeOverLifetime, 32u));
                    params.CurveLutRows0.x = frameCurveLut.AddDualCurveRow(sizeDist);
                }
                if (stack.Config.Modules.Color) {
                    const VFXColorAlphaGradient colorGrad = stack.Config.UseLinearColorGradient
                        ? stack.Config.LinearColorGradient
                        : VFXColorAlphaGradient::FromColorGradient(stack.Config.ColorOverLifetime, false);
                    params.CurveLutRows0.y = frameCurveLut.AddLinearGradientRow(colorGrad);
                }
                if (stack.Config.Modules.Alpha) {
                    const VFXFloatDistribution alphaDist = stack.Config.UseAlphaDistribution
                        ? stack.Config.AlphaDistribution
                        : VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromFloatCurve(stack.Config.AlphaOverLifetime, 32u));
                    params.CurveLutRows0.z = frameCurveLut.AddDualCurveRow(alphaDist);
                }
                if (stack.Config.Modules.Speed) {
                    const VFXFloatDistribution speedDist = stack.Config.UseSpeedDistribution
                        ? stack.Config.SpeedDistribution
                        : VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromFloatCurve(stack.Config.SpeedOverLifetime, 32u));
                    params.CurveLutRows0.w = frameCurveLut.AddDualCurveRow(speedDist);
                }
                if (stack.Config.UseVelocityOverLifetime) {
                    params.CurveLutRows1.x = frameCurveLut.AddScalarCurveRow(
                        stack.Config.VelocityOverLifetimeX,
                        &stack.Config.VelocityOverLifetimeY,
                        &stack.Config.VelocityOverLifetimeZ);
                }
                if (stack.Config.UseForceOverLifetime) {
                    params.CurveLutRows1.y = frameCurveLut.AddScalarCurveRow(
                        stack.Config.ForceOverLifetimeX,
                        &stack.Config.ForceOverLifetimeY,
                        &stack.Config.ForceOverLifetimeZ);
                }
                if (parentInst && stack.VisualGraph.Enabled && stack.VisualGraph.HasCustomExpressions()) {
                    uint32_t graphBaseRow = 0u;
                    (void)VFXEffectCompiler::AppendGraphLutAtlas(
                        parentInst->EffectiveDefinition, stack.VisualGraph, frameCurveLut, &graphBaseRow);
                    params.CurveLutRows1.w = graphBaseRow;
                }
                uint32_t ffOffset = static_cast<uint32_t>(world.VFX.GpuForceFields.size());
                uint32_t ffCount = 0u;
                if (stack.Config.Modules.Forces) {
                    const size_t maxFields = std::min<size_t>(stack.Config.ForceFields.size(), 32u);
                    const bool rebaseFieldPos =
                        (stack.Config.SimulationSpace == ParticleSimulationSpace::World) && motionResolver.ApplyOrigin;
                    for (size_t fi = 0u; fi < maxFields; ++fi) {
                        const auto& srcF = stack.Config.ForceFields[fi];
                        VFXGpuForceField dst{};
                        glm::vec3 fPos = srcF.Position;
                        if (rebaseFieldPos &&
                            (srcF.Type == ForceFieldType::PointAttractor || srcF.Type == ForceFieldType::Vortex)) {
                            fPos = glm::vec3(glm::dvec3(srcF.Position) - motionResolver.ViewOriginD);
                        }
                        const float dirLen = glm::length(srcF.Direction);
                        const glm::vec3 normDir = (dirLen > 1e-5f) ? (srcF.Direction / dirLen) : glm::vec3(0.0f, 1.0f, 0.0f);
                        dst.PositionAndRadius = glm::vec4(fPos, srcF.Radius);
                        dst.DirectionAndStrength = glm::vec4(normDir, srcF.Strength);
                        dst.Params0 = glm::vec4(srcF.WindInfluence, srcF.GustFrequency, srcF.GustAmplitude, srcF.RadialSuction);
                        dst.Type = static_cast<uint32_t>(srcF.Type);
                        dst.Falloff = static_cast<uint32_t>(srcF.Falloff);
                        dst.AxialLift = srcF.AxialLift;
                        world.VFX.GpuForceFields.push_back(dst);
                        ++ffCount;
                    }
                }
                params.CurveLutMeta = glm::uvec4(128u, 1u, ffOffset, ffCount);
                params.CurlNoiseParams0 = glm::vec4(
                    stack.Config.CurlNoise.Frequency,
                    stack.Config.CurlNoise.Strength,
                    stack.Config.CurlNoise.Lacunarity,
                    stack.Config.CurlNoise.Persistence);
                const float curlOctavesF =
                    (stack.Config.CurlNoise.Enabled && stack.Config.CurlNoise.Strength != 0.0f)
                        ? static_cast<float>(std::max(1u, stack.Config.CurlNoise.Octaves))
                        : 0.0f;
                params.CurlNoiseScrollAndOctaves = glm::vec4(stack.Config.CurlNoise.ScrollSpeed, curlOctavesF);
                const glm::vec3 prevPosRel = stack.GpuHasPrevWorldPos
                    ? (motionResolver.ApplyOrigin
                           ? glm::vec3(glm::dvec3(stack.GpuLastExtractedPrevWorldPos) - motionResolver.ViewOriginD)
                           : stack.GpuLastExtractedPrevWorldPos)
                    : pos;
                params.PrevEmitterPosAndDistance = glm::vec4(
                    prevPosRel, static_cast<float>(stack.GpuPendingDistanceSpawns));
                params.LwcOriginShiftAndBuoyancy = glm::vec4(
                    0.0f, 0.0f, 0.0f,
                    stack.Config.Modules.Forces ? stack.Config.Buoyancy : 0.0f);
                params.OrbitalVelAndRadial = glm::vec4(
                    stack.Config.OrbitalVelocity, stack.Config.OrbitalRadialVelocity);
                params.OrbitalCenterAndFlags = glm::vec4(
                    stack.Config.OrbitalCenterOffset,
                    stack.Config.OrbitalVelocityEnabled ? 1.0f : 0.0f);
                params.EmitterWorldVelocityAndFlags = glm::vec4(
                    stack.GpuEmitterWorldVelocity, stack.Config.EmitterVelocityInheritance);
                if (stack.Config.Modules.Forces && glm::length(stack.Config.Wind) > 1e-5f) {
                    params.EmitterWindAndInfluence = glm::vec4(stack.Config.Wind, stack.Config.WindInfluence);
                } else {
                    params.EmitterWindAndInfluence = glm::vec4(0.0f);
                }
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

                const auto& colCfg = stack.Config.Collision;
                uint32_t colOffset = static_cast<uint32_t>(world.VFX.GpuColliders.size());
                uint32_t colCount = 0u;
                uint32_t colFlags = 0u;
                bool usesDepthCollision = false;
                if (colCfg.Enabled) {
                    colFlags |= 1u;
                    if (colCfg.CollisionMode == ParticleCollisionMode::Floor) {
                        colFlags |= 2u;
                    }
                    if (colCfg.CollisionMode == ParticleCollisionMode::DepthBuffer || colCfg.EnableDepthCollision) {
                        colFlags |= 4u;
                        usesDepthCollision = true;
                    }
                    if (colCfg.PrimitivesInLocalSpace) {
                        colFlags |= 8u;
                    }
                    if (colCfg.KillOnCollision) {
                        colFlags |= 16u;
                    }
                    if (colCfg.FloorKill) {
                        colFlags |= 32u;
                    }
                    if (colCfg.CollisionMode == ParticleCollisionMode::PlanesAndBoxes ||
                        (!colCfg.Planes.empty() || !colCfg.Boxes.empty() || !colCfg.Spheres.empty())) {
                        if (colCfg.CollisionMode != ParticleCollisionMode::ScenePhysics) {
                            const bool rebaseCol = !colCfg.PrimitivesInLocalSpace && motionResolver.ApplyOrigin;
                            const uint32_t localBit = colCfg.PrimitivesInLocalSpace ? 2u : 0u;
                            for (const auto& plane : colCfg.Planes) {
                                if (colCount >= 32u) break;
                                const float nLen = glm::length(plane.Normal);
                                const glm::vec3 n = (nLen > 1e-5f) ? (plane.Normal / nLen) : glm::vec3(0.0f, 1.0f, 0.0f);
                                const float dRel = rebaseCol
                                    ? (plane.Distance + static_cast<float>(glm::dot(glm::dvec3(n), motionResolver.ViewOriginD)))
                                    : plane.Distance;
                                VFXGpuCollider gc{};
                                gc.Data0 = glm::vec4(n, dRel);
                                gc.Material = glm::vec4(plane.Restitution, plane.Friction, colCfg.MinBounceSpeed, 0.0f);
                                gc.Type = 0u;
                                gc.Flags = (plane.KillOnCollision ? 1u : 0u) | localBit;
                                world.VFX.GpuColliders.push_back(gc);
                                ++colCount;
                            }
                            for (const auto& box : colCfg.Boxes) {
                                if (colCount >= 32u) break;
                                const glm::vec3 bMin = rebaseCol
                                    ? glm::vec3(glm::dvec3(box.Min) - motionResolver.ViewOriginD)
                                    : box.Min;
                                const glm::vec3 bMax = rebaseCol
                                    ? glm::vec3(glm::dvec3(box.Max) - motionResolver.ViewOriginD)
                                    : box.Max;
                                VFXGpuCollider gc{};
                                gc.Data0 = glm::vec4(bMin, 0.0f);
                                gc.Data1 = glm::vec4(bMax, 0.0f);
                                gc.Material = glm::vec4(box.Restitution, box.Friction, colCfg.MinBounceSpeed,
                                                        box.CollideInside ? 1.0f : 0.0f);
                                gc.Type = 1u;
                                gc.Flags = (box.KillOnCollision ? 1u : 0u) | localBit;
                                world.VFX.GpuColliders.push_back(gc);
                                ++colCount;
                            }
                            for (const auto& sph : colCfg.Spheres) {
                                if (colCount >= 32u) break;
                                const glm::vec3 sCenter = rebaseCol
                                    ? glm::vec3(glm::dvec3(sph.Center) - motionResolver.ViewOriginD)
                                    : sph.Center;
                                VFXGpuCollider gc{};
                                gc.Data0 = glm::vec4(sCenter, sph.Radius);
                                gc.Material = glm::vec4(sph.Restitution, sph.Friction, colCfg.MinBounceSpeed,
                                                        sph.CollideInside ? 1.0f : 0.0f);
                                gc.Type = 2u;
                                gc.Flags = (sph.KillOnCollision ? 1u : 0u) | localBit;
                                world.VFX.GpuColliders.push_back(gc);
                                ++colCount;
                            }
                        }
                    }
                }
                const float rebasedFloorY = motionResolver.ApplyOrigin
                    ? static_cast<float>(static_cast<double>(colCfg.FloorHeight) - motionResolver.ViewOriginD.y)
                    : colCfg.FloorHeight;
                uint32_t packedEvCh = 0xFFFFFFFFu;
                float subVelScale = 1.0f;
                glm::uvec4 evSubMeta{0u, 0u, 0u, 0u};
                if (evWiring && evWiring->UsesEventRing) {
                    packedEvCh = static_cast<uint32_t>(evWiring->DeathChannel) |
                                 (static_cast<uint32_t>(evWiring->CollisionChannel) << 8u) |
                                 (static_cast<uint32_t>(evWiring->BirthChannel) << 16u) |
                                 (static_cast<uint32_t>(evWiring->ListenChannel) << 24u);
                    subVelScale = evWiring->VelocityInheritScale;
                    const uint32_t flagsAndProbs =
                        (evWiring->ListenFlags & 0xFFu) |
                        (static_cast<uint32_t>(evWiring->DeathProb8) << 8u) |
                        (static_cast<uint32_t>(evWiring->CollisionProb8) << 16u) |
                        (static_cast<uint32_t>(evWiring->BirthProb8) << 24u);
                    evSubMeta = glm::uvec4(evWiring->EmitCount, flagsAndProbs, 0u, 0u);
                }
                step.UsesDepthCollision = usesDepthCollision;
                params.CollisionAndEventMeta = glm::uvec4(colOffset, colCount, colFlags, packedEvCh);
                params.CollisionParams0 = glm::vec4(
                    colCfg.Restitution, colCfg.Friction, colCfg.MinBounceSpeed, colCfg.ParticleRadius);
                params.CollisionParams1 = glm::vec4(
                    rebasedFloorY, std::max(0.01f, colCfg.DepthThickness), subVelScale, 0.0f);
                params.EventSubEmitterMeta = evSubMeta;

                if (stack.Config.Modules.Forces &&
                    stack.Config.VectorField.Enabled &&
                    !stack.Config.VectorField.VectorFieldPath.empty()) {
                    const auto vfData = ParticleVectorFieldData::AcquireCached(stack.Config.VectorField.VectorFieldPath);
                    if (vfData && vfData->IsValid()) {
                        step.VectorFieldHash = vfData->ContentHash;
                        step.VectorFieldSizeX = vfData->SizeX;
                        step.VectorFieldSizeY = vfData->SizeY;
                        step.VectorFieldSizeZ = vfData->SizeZ;
                        step.VectorFieldRGBA16F = std::shared_ptr<const std::vector<uint16_t>>(vfData, &vfData->PackedRGBA16F);

                        const auto& vfCfg = stack.Config.VectorField;
                        glm::vec3 offsetPos = vfCfg.BoundsOffset;
                        if (!vfCfg.LocalSpace && motionResolver.ApplyOrigin) {
                            offsetPos = glm::vec3(glm::dvec3(vfCfg.BoundsOffset) - motionResolver.ViewOriginD);
                        }
                        uint32_t vfFlags = 1u;
                        if (vfCfg.LocalSpace) vfFlags |= 2u;
                        if (vfCfg.Tiled) vfFlags |= 4u;

                        params.VectorFieldBoundsMinAndIntensity = glm::vec4(vfData->BoundsMin, vfCfg.Intensity);
                        params.VectorFieldBoundsMaxAndTightness = glm::vec4(
                            vfData->BoundsMax, std::clamp(vfCfg.Tightness, 0.0f, 1.0f));
                        params.VectorFieldScaleAndReserved = glm::vec4(
                            glm::max(vfCfg.BoundsScale, glm::vec3(1e-5f)), 0.0f);
                        params.VectorFieldOffsetAndReserved = glm::vec4(offsetPos, 0.0f);
                        params.VectorFieldMeta = glm::uvec4(vfFlags, vfData->SizeX, vfData->SizeY, vfData->SizeZ);
                    }
                }

                if (stack.Config.Modules.Shape &&
                    stack.Config.Shape.Type == ParticleEmitterShapeType::MeshSurface) {
                    int32_t matchedSkinIdx = -1;
                    if (!stack.Config.Shape.MeshSampler && entityId != static_cast<uint32_t>(entt::null)) {
                        entt::entity cur = static_cast<entt::entity>(entityId);
                        for (int depth = 0; depth < 8 && registry.valid(cur); ++depth) {
                            auto sIt = entityToSkinIndex.find(static_cast<uint32_t>(cur));
                            if (sIt != entityToSkinIndex.end()) {
                                const int32_t cand = sIt->second;
                                if (cand >= 0 && static_cast<size_t>(cand) < world.Skins.size() &&
                                    world.Skins[cand].SourceSkinnedMesh &&
                                    (stack.Config.Shape.MeshPath.empty() ||
                                     stack.Config.Shape.MeshPath == world.Skins[cand].MeshURI)) {
                                    matchedSkinIdx = cand;
                                    break;
                                }
                            }
                            const auto* hc = registry.try_get<HierarchyComponent>(cur);
                            if (!hc || hc->Parent == entt::null) break;
                            cur = hc->Parent;
                        }
                    }

                    auto convertAliasEntries = [](const std::vector<ParticleMeshAliasEntry>& srcAlias) {
                        auto out = std::make_shared<std::vector<VFXGpuMeshAliasEntry>>();
                        out->reserve(srcAlias.size());
                        for (const auto& a : srcAlias) {
                            VFXGpuMeshAliasEntry e{};
                            e.ProbThreshold = a.ProbThreshold;
                            e.AliasIndex = a.AliasIndex;
                            e.I0 = a.I0;
                            e.I1 = a.I1;
                            e.I2 = a.I2;
                            e.Flags = a.Flags;
                            out->push_back(e);
                        }
                        return out;
                    };

                    if (matchedSkinIdx >= 0) {
                        const auto skelMesh = std::static_pointer_cast<const SkeletalMesh>(
                            world.Skins[matchedSkinIdx].SourceSkinnedMesh);
                        if (skelMesh) {
                            const auto verts = skelMesh->GetVertices();
                            const auto idxSpan = skelMesh->GetIndices();
                            if (!verts.empty() && idxSpan.size() >= 3u) {
                                static std::mutex s_SkelSamplerMutex;
                                static std::unordered_map<const SkeletalMesh*, std::pair<uint64_t, std::shared_ptr<const ParticleMeshSampler>>> s_SkelSamplerCache;
                                const uint64_t geomSig = (static_cast<uint64_t>(verts.size()) << 32u) |
                                                         static_cast<uint64_t>(idxSpan.size());
                                std::shared_ptr<const ParticleMeshSampler> skelSampler;
                                {
                                    std::scoped_lock lk(s_SkelSamplerMutex);
                                    auto it = s_SkelSamplerCache.find(skelMesh.get());
                                    if (it != s_SkelSamplerCache.end() && it->second.first == geomSig) {
                                        skelSampler = it->second.second;
                                    }
                                }
                                if (!skelSampler) {
                                    std::vector<glm::vec3> posVec(verts.size());
                                    std::vector<glm::vec3> nrmVec(verts.size());
                                    for (size_t vi = 0u; vi < verts.size(); ++vi) {
                                        posVec[vi] = verts[vi].Position;
                                        nrmVec[vi] = verts[vi].GetNormal();
                                    }
                                    std::vector<uint32_t> idxVec(idxSpan.begin(), idxSpan.end());
                                    auto built = std::make_shared<ParticleMeshSampler>();
                                    if (built->Build(posVec, idxVec, nrmVec) && built->IsValid()) {
                                        std::scoped_lock lk(s_SkelSamplerMutex);
                                        s_SkelSamplerCache[skelMesh.get()] = { geomSig, built };
                                        skelSampler = std::move(built);
                                    }
                                }
                                if (skelSampler && skelSampler->IsValid()) {
                                    step.MeshSurfaceAlias = convertAliasEntries(skelSampler->GetAliasTable());
                                    step.MeshSurfaceHash = skelSampler->GetContentHash();
                                    step.SkinnedWorldSkinIndex = matchedSkinIdx;
                                    step.UseSkinnedSurface = true;
                                    params.MeshSurfaceMeta = glm::uvec4(
                                        static_cast<uint32_t>(step.MeshSurfaceAlias->size()), 2u, 0u, 0u);
                                    params.MeshSurfaceScaleAndHybrid = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
                                }
                            }
                        }
                    } else {
                        std::shared_ptr<const ParticleMeshSampler> staticSampler;
                        if (stack.Config.Shape.MeshSampler && stack.Config.Shape.MeshSampler->IsValid()) {
                            staticSampler = stack.Config.Shape.MeshSampler;
                        } else if (!stack.Config.Shape.MeshPath.empty()) {
                            staticSampler = ParticleMeshSampler::AcquireCached(stack.Config.Shape.MeshPath);
                        }
                        if (staticSampler && staticSampler->IsValid()) {
                            step.MeshSurfaceAlias = convertAliasEntries(staticSampler->GetAliasTable());
                            const auto& srcVerts = staticSampler->GetVertices();
                            auto outVerts = std::make_shared<std::vector<VFXGpuMeshSurfaceVertex>>();
                            outVerts->reserve(srcVerts.size());
                            for (const auto& v : srcVerts) {
                                VFXGpuMeshSurfaceVertex gv{};
                                gv.Position = v.Position;
                                gv.Normal = v.Normal;
                                outVerts->push_back(gv);
                            }
                            step.MeshSurfaceVertices = std::move(outVerts);
                            step.MeshSurfaceHash = staticSampler->GetContentHash();
                            step.UseSkinnedSurface = false;
                            params.MeshSurfaceMeta = glm::uvec4(
                                static_cast<uint32_t>(step.MeshSurfaceAlias->size()), 1u, 0u, 0u);
                            params.MeshSurfaceScaleAndHybrid = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
                        }
                    }
                }

                step.IsRibbon = isRibbon;
                step.RibbonMaxNodesPerTrail = std::clamp(stack.Config.Ribbon.MaxNodesPerTrail, 2u, 64u);
                if (isRibbon) {
                    const auto& rc = stack.Config.Ribbon;
                    auto& rp = step.RibbonParams;
                    rp.PoolCapacity = stack.GpuPoolCapacity;
                    rp.MaxNodesPerTrail = step.RibbonMaxNodesPerTrail;
                    uint32_t rFlags = 0u;
                    if (rc.TaperTailWidth) rFlags |= 1u;
                    if (rc.FadeTailAlpha) rFlags |= 2u;
                    if (rc.Alignment == VFXRibbonAlignment::Axial) rFlags |= 4u;
                    if (rc.UVMode == VFXRibbonUVMode::Wrap) rFlags |= 8u;
                    rp.RibbonFlags = rFlags;
                    rp.ResetAllTrails = step.ResetPool ? 1u : 0u;
                    rp.CurrentTime = stack.GpuSimulationTime;
                    rp.DeltaTime = stack.GpuPendingDeltaTime;
                    const float minDist = std::max(0.0001f, rc.MinVertexDistance);
                    rp.MinVertexDistSq = minDist * minDist;
                    rp.MaxLifetime = std::max(0.01f, rc.MaxLifetime);
                    rp.DefaultHalfWidth = 0.5f * std::max(0.0f, rc.Width);
                    rp.MaxMiterRatio = std::max(1.0f, rc.MaxMiterRatio);
                    rp.InvUVTileLength = 1.0f / std::max(0.0001f, rc.UVTileLength);
                    rp.AxialAxis = glm::vec4(rc.AxialAxis, 0.0f);
                    rp.LwcOriginShift = glm::vec4(0.0f);
                }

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
            batch.FlowMapStrength = cfg.FlowMapStrength;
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
            std::vector<GpuEventWiring> evWirings;
            buildInstanceEventWiring(*inst, evWirings);
            for (size_t ei = 0; ei < inst->Emitters.size(); ++ei) {
                appendStack(static_cast<uint32_t>(entity), inst, inst->Emitters[ei],
                            ownerPos, ownerRot, scale, vfx.MaxRenderDistance,
                            ei < evWirings.size() ? &evWirings[ei] : nullptr);
            }
        }
        for (const auto& tInst : vfxSystem.GetTransientInstances()) {
            if (!tInst.Handle.IsValid() || !tInst.Playing) continue;
            const glm::vec3 relPos = motionResolver.ApplyOrigin
                ? glm::vec3(glm::dvec3(tInst.LastWorldPosition) - motionResolver.ViewOriginD)
                : tInst.LastWorldPosition;
            std::vector<GpuEventWiring> evWirings;
            buildInstanceEventWiring(tInst, evWirings);
            for (size_t ei = 0; ei < tInst.Emitters.size(); ++ei) {
                appendStack(static_cast<uint32_t>(entt::null), &tInst, tInst.Emitters[ei],
                            relPos, tInst.LastWorldRotation, tInst.LastWorldScale,
                            tInst.MaxRenderDistance,
                            ei < evWirings.size() ? &evWirings[ei] : nullptr);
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
        if (appendedVfxDecals) {
            std::sort(world.Decals.begin(), world.Decals.end(), [](const RenderDecalVolume& a, const RenderDecalVolume& b) {
                const int32_t orderA = GetEffectiveDecalSortOrder(a.Priority, a.SortOrder);
                const int32_t orderB = GetEffectiveDecalSortOrder(b.Priority, b.SortOrder);
                if (orderA != orderB) return orderA < orderB;
                if (a.StableUUID != b.StableUUID) return a.StableUUID < b.StableUUID;
                return a.EntityID < b.EntityID;
            });
        }
        if (frameCurveLut.GetRowCount() > 0u) {
            world.VFX.GpuCurveLutWidth = frameCurveLut.GetWidth();
            world.VFX.GpuCurveLutRowCount = frameCurveLut.GetRowCount();
            world.VFX.GpuCurveLutHash = frameCurveLut.ComputeHash();
            world.VFX.GpuCurveLutRGBA16F = frameCurveLut.GetRGBA16FData();
        }
    }

} // namespace Kite::Detail::SceneExtract
