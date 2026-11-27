#include <Axle/ComponentCodec.hpp>
#include <Axle/Components.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/AudioComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/VFXComponents.hpp>

namespace Axle {

    template<typename T>
    static void RegisterSimpleCodec(ComponentCodecRegistry& codecs, std::string_view name) {
        codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<T, void(*)(const ComponentCopyContext&)>>(
            name,
            [](const ComponentCopyContext& ctx) {
                ctx.DstRegistry.emplace_or_replace<T>(ctx.DstEntity, ctx.SrcRegistry.get<T>(ctx.SrcEntity));
            }
        ));
    }

    void RegisterRuntimeComponentCodecs() {
        static bool registered = false;
        if (registered) return;
        registered = true;
        auto& m_Codecs = ComponentCodecRegistry::Get();
        // Visual / Rendering
        RegisterSimpleCodec<MeshInstance3D>(m_Codecs, "MeshInstance3D");
        RegisterSimpleCodec<MaterialComponent>(m_Codecs, "MaterialComponent");
        RegisterSimpleCodec<DirectionalLightComponent>(m_Codecs, "DirectionalLightComponent");
        RegisterSimpleCodec<PointLightComponent>(m_Codecs, "PointLightComponent");
        RegisterSimpleCodec<SpotLightComponent>(m_Codecs, "SpotLightComponent");
        RegisterSimpleCodec<ReflectionProbeComponent>(m_Codecs, "ReflectionProbeComponent");
        RegisterSimpleCodec<PlanarReflectionComponent>(m_Codecs, "PlanarReflectionComponent");
        RegisterSimpleCodec<RectLightComponent>(m_Codecs, "RectLightComponent");
        RegisterSimpleCodec<VolumetricFogComponent>(m_Codecs, "VolumetricFogComponent");
        RegisterSimpleCodec<DDGIProbeGridComponent>(m_Codecs, "DDGIProbeGridComponent");
        RegisterSimpleCodec<CameraComponent>(m_Codecs, "CameraComponent");
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<SpringArmComponent, void(*)(const ComponentCopyContext&)>>(
            "SpringArmComponent",
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<SpringArmComponent>(ctx.SrcEntity);
                copy.EffectiveLength = copy.TargetLength;
                copy.SmoothedWorldOrigin = glm::vec3(0.0f);
                copy.SmoothedWorldRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                copy.HasSmoothedState = false;
                ctx.DstRegistry.emplace_or_replace<SpringArmComponent>(ctx.DstEntity, copy);
            }));
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<CameraFollowComponent, void(*)(const ComponentCopyContext&)>>(
            "CameraFollowComponent",
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<CameraFollowComponent>(ctx.SrcEntity);
                auto remapTarget = [&](UUID& id) {
                    if (static_cast<u64>(id) == 0) return;
                    auto it = ctx.UUIDMap.find(id);
                    if (it != ctx.UUIDMap.end() &&
                        ctx.DstRegistry.valid(it->second) &&
                        ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                        id = ctx.DstRegistry.get<IDComponent>(it->second).ID;
                    }
                };
                remapTarget(copy.FollowTarget);
                remapTarget(copy.LookAtTarget);
                copy.CurrentFocusPoint = glm::vec3(0.0f);
                copy.HasFocusState = false;
                ctx.DstRegistry.emplace_or_replace<CameraFollowComponent>(ctx.DstEntity, copy);
            }));
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<CameraShakeComponent, void(*)(const ComponentCopyContext&)>>(
            "CameraShakeComponent",
            [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<CameraShakeComponent>(ctx.SrcEntity);
                copy.Phase = 0.0f;
                copy.CurrentOffset = glm::vec3(0.0f);
                copy.CurrentRotationDeg = glm::vec3(0.0f);
                copy.CurrentFovDelta = 0.0f;
                ctx.DstRegistry.emplace_or_replace<CameraShakeComponent>(ctx.DstEntity, copy);
            }));
        RegisterSimpleCodec<SkyboxComponent>(m_Codecs, "SkyboxComponent");

        // Physics
        RegisterSimpleCodec<CollisionShape3D>(m_Codecs, "CollisionShape3D");
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<RigidBody3D, void(*)(const ComponentCopyContext&)>>(
            "RigidBody3D", [](const ComponentCopyContext& ctx) {
                auto copy = ctx.SrcRegistry.get<RigidBody3D>(ctx.SrcEntity);
                copy.RuntimeBodyID = {};
                ctx.DstRegistry.emplace_or_replace<RigidBody3D>(ctx.DstEntity, copy);
            }));

        // ScriptStackComponent (copy-safe runtime handles, zero raw pointer aliasing, EntityRef UUID remap)
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<ScriptStackComponent, void(*)(const ComponentCopyContext&)>>(
            "ScriptStackComponent",
            [](const ComponentCopyContext& ctx) {
                const auto& srcStack = ctx.SrcRegistry.get<ScriptStackComponent>(ctx.SrcEntity);
                auto& dstStack = ctx.DstRegistry.emplace_or_replace<ScriptStackComponent>(ctx.DstEntity);
                dstStack.Slots = srcStack.Slots;
                for (auto& dstSlot : dstStack.Slots) {
                    dstSlot.Created = false;
                    dstSlot.ActiveEnabled = false;
                    for (auto& [fieldName, targetUUID] : dstSlot.EntityFields) {
                        if (static_cast<u64>(targetUUID) == 0) continue;
                        auto it = ctx.UUIDMap.find(targetUUID);
                        if (it != ctx.UUIDMap.end() &&
                            ctx.DstRegistry.valid(it->second) &&
                            ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                            targetUUID = ctx.DstRegistry.get<IDComponent>(it->second).ID;
                        }
                    }
                }
            }
        ));

        // Audio
        RegisterSimpleCodec<AudioListenerComponent>(m_Codecs, "AudioListenerComponent");
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<AudioSourceComponent, void(*)(const ComponentCopyContext&)>>(
            "AudioSourceComponent",
            [](const ComponentCopyContext& ctx) {
                const auto& srcAsc = ctx.SrcRegistry.get<AudioSourceComponent>(ctx.SrcEntity);
                auto& dstAsc = ctx.DstRegistry.emplace_or_replace<AudioSourceComponent>(ctx.DstEntity);
                dstAsc.AssetPath = srcAsc.AssetPath;
                dstAsc.Volume = srcAsc.Volume;
                dstAsc.Pitch = srcAsc.Pitch;
                dstAsc.Loop = srcAsc.Loop;
                dstAsc.PlayOnAwake = srcAsc.PlayOnAwake;
                dstAsc.Spatialized = srcAsc.Spatialized;
                dstAsc.Attenuation = srcAsc.Attenuation;
                dstAsc.MinDistance = srcAsc.MinDistance;
                dstAsc.MaxDistance = srcAsc.MaxDistance;
                dstAsc.RollOff = srcAsc.RollOff;
                dstAsc.InnerAngle = srcAsc.InnerAngle;
                dstAsc.OuterAngle = srcAsc.OuterAngle;
                dstAsc.OuterGain = srcAsc.OuterGain;
                dstAsc.DopplerFactor = srcAsc.DopplerFactor;
            }
        ));

        // Animation & Skeleton
        RegisterSimpleCodec<SkeletalMeshComponent>(m_Codecs, "SkeletalMeshComponent");
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<AnimatorComponent, void(*)(const ComponentCopyContext&)>>(
            "AnimatorComponent",
            [](const ComponentCopyContext& ctx) {
                const auto& srcAc = ctx.SrcRegistry.get<AnimatorComponent>(ctx.SrcEntity);
                auto& dstAc = ctx.DstRegistry.emplace_or_replace<AnimatorComponent>(ctx.DstEntity, srcAc);
                dstAc.LastTickIndex = 0;
                if (dstAc.AnimatorInstance) {
                    dstAc.AnimatorInstance->Reset();
                    dstAc.AnimatorInstance->Update(0.0f);
                }
            }
        ));
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<BoneSocketComponent, void(*)(const ComponentCopyContext&)>>(
            "BoneSocketComponent",
            [](const ComponentCopyContext& ctx) {
                auto bscCopy = ctx.SrcRegistry.get<BoneSocketComponent>(ctx.SrcEntity);
                bscCopy.TargetSceneInstanceId = 0;
                bscCopy.BindingDiagnostic.clear();
                bscCopy.HasValidWorldTransform = false;
                if (bscCopy.TargetEntityUUID != 0) {
                    const auto it = ctx.UUIDMap.find(bscCopy.TargetEntityUUID);
                    if (it != ctx.UUIDMap.end() && ctx.DstRegistry.valid(it->second) && ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                        bscCopy.TargetEntityUUID = ctx.DstRegistry.get<IDComponent>(it->second).ID;
                    }
                }
                ctx.DstRegistry.emplace_or_replace<BoneSocketComponent>(ctx.DstEntity, std::move(bscCopy));
            }
        ));
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<FootIKComponent, void(*)(const ComponentCopyContext&)>>(
            "FootIKComponent",
            [](const ComponentCopyContext& ctx) {
                auto ikCopy = ctx.SrcRegistry.get<FootIKComponent>(ctx.SrcEntity);
                ikCopy.AdditionalIgnoredBodies.clear();
                ikCopy.RuntimeState.Reset();
                ikCopy.Diagnostic.clear();
                ctx.DstRegistry.emplace_or_replace<FootIKComponent>(ctx.DstEntity, std::move(ikCopy));
            }
        ));

        // Character Controller
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<CharacterControllerComponent, void(*)(const ComponentCopyContext&)>>(
            "CharacterControllerComponent",
            [](const ComponentCopyContext& ctx) {
                auto cccCopy = ctx.SrcRegistry.get<CharacterControllerComponent>(ctx.SrcEntity);
                cccCopy.RuntimeController.reset();
                cccCopy.PurgePendingRootMotion();
                cccCopy.RootMotionDiagnostic.clear();
                ctx.DstRegistry.emplace_or_replace<CharacterControllerComponent>(ctx.DstEntity, cccCopy);
            }
        ));

        // Particles & VFX (clean authored data copied; live runtime instances re-created per scene)
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<VFXComponent, void(*)(const ComponentCopyContext&)>>(
            "VFXComponent",
            [](const ComponentCopyContext& ctx) {
                auto vfxCopy = ctx.SrcRegistry.get<VFXComponent>(ctx.SrcEntity);
                vfxCopy.ClearRuntimeState();
                ctx.DstRegistry.emplace_or_replace<VFXComponent>(ctx.DstEntity, std::move(vfxCopy));
            }
        ));

        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<CharacterVFXComponent, void(*)(const ComponentCopyContext&)>>(
            "CharacterVFXComponent",
            [](const ComponentCopyContext& ctx) {
                auto cvfxCopy = ctx.SrcRegistry.get<CharacterVFXComponent>(ctx.SrcEntity);
                cvfxCopy.ClearRuntimeState();
                ctx.DstRegistry.emplace_or_replace<CharacterVFXComponent>(ctx.DstEntity, std::move(cvfxCopy));
            }
        ));

        // UI 2D (deep per-scene isolated UIInstance + transitional UIDocument clone sharing immutable UIDocumentDef)
        m_Codecs.RegisterCodec(std::make_unique<FunctionalComponentCodec<UICanvasComponent, void(*)(const ComponentCopyContext&)>>(
            "UICanvasComponent",
            [](const ComponentCopyContext& ctx) {
                const auto& src = ctx.SrcRegistry.get<UICanvasComponent>(ctx.SrcEntity);
                auto& dst = ctx.DstRegistry.emplace_or_replace<UICanvasComponent>(ctx.DstEntity);
                dst.AssetHandle = src.AssetHandle;
                dst.AssetPath = src.AssetPath;
                dst.DataSourceEntityID = src.DataSourceEntityID;
                if (static_cast<u64>(dst.DataSourceEntityID) != 0) {
                    const auto it = ctx.UUIDMap.find(dst.DataSourceEntityID);
                    if (it != ctx.UUIDMap.end() &&
                        ctx.DstRegistry.valid(it->second) &&
                        ctx.DstRegistry.all_of<IDComponent>(it->second)) {
                        dst.DataSourceEntityID = ctx.DstRegistry.get<IDComponent>(it->second).ID;
                    }
                }
                dst.SortOrder = src.SortOrder;
                dst.Visible = src.Visible;
                dst.RenderTargetId = src.RenderTargetId;
                dst.Definition = src.Definition;
                if (src.Instance) {
                    dst.Instance = src.Instance->Clone();
                } else if (dst.Definition) {
                    dst.Instance = std::make_shared<UIInstance>(dst.Definition);
                }
                if (src.Document) {
                    dst.Document = src.Document->CloneIsolated();
                    if (!dst.Definition) {
                        dst.Definition = std::make_shared<const UIDocumentDef>(src.Document->ToDefinition());
                        if (!dst.Instance) {
                            dst.Instance = std::make_shared<UIInstance>(dst.Definition);
                            dst.Instance->SetDefaultFont(src.Document->GetDefaultFont());
                        }
                    }
                }
            }
        ));

        // Passive Extension Storage (unknown/plugin sections preserved across duplication & copy)

    }

}
