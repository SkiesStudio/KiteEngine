#include "SceneAnimationInternal.hpp"

#include <Kite/AnimationComponents.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/ReflectedComponentCodec.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneRagdollBridge.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::SceneAnimationDetail {

    namespace {

        struct LocomotionWorkItem {
            AnimatorComponent* AC = nullptr;
            LocomotionWarpingComponent* Comp = nullptr;
            LocomotionWarpingInput Input;
        };

        void ExecuteLocomotionItem(LocomotionWorkItem& item, float dt) {
            if (!item.AC || !item.AC->AnimatorInstance || !item.AC->AnimatorInstance->GetSkeleton() || !item.Comp) {
                return;
            }
            const auto& animPtr = item.AC->AnimatorInstance;
            item.Input.SampleCurveFn = [&animPtr](const std::string& curveName) -> float {
                return animPtr->GetCurveValue(curveName, 0.0f);
            };
            item.AC->AnimatorInstance->ApplyPostEvaluationModifier(
                [&](AnimationPose& ioPose, const Skeleton& skeleton, const std::vector<size_t>& evalOrder) -> bool {
                    std::string diag;
                    const bool ok = LocomotionWarpingSolver::Solve(
                        ioPose, skeleton, evalOrder, item.Comp->Config, item.Input, dt, item.Comp->RuntimeState, &diag);
                    item.Comp->Diagnostic = std::move(diag);
                    return ok;
                });
        }

        const PropertyValue* FindTreeProp(const ComponentPropertyTree& tree, std::string_view key) {
            const auto it = tree.Properties.find(std::string(key));
            return it == tree.Properties.end() ? nullptr : &it->second;
        }

        template<typename T>
        T& EnsureComp(entt::registry& registry, entt::entity entity) {
            if (registry.all_of<T>(entity)) return registry.get<T>(entity);
            return registry.emplace<T>(entity);
        }

    } // namespace

    void ExecuteWave2LocomotionWarping(SceneData& scene,
                                       float dt,
                                       bool isRuntime,
                                       bool forceSerial) {
        if (dt <= 1e-6f) {
            return;
        }

        auto& registry = scene.GetRegistry();
        thread_local std::vector<entt::entity> entities;
        entities.clear();
        for (auto entityID : registry.view<LocomotionWarpingComponent, AnimatorComponent>()) {
            entities.push_back(entityID);
        }
        if (entities.empty()) {
            return;
        }
        std::sort(entities.begin(), entities.end(), [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        });

        thread_local std::vector<LocomotionWorkItem> workItems;
        workItems.clear();
        workItems.reserve(entities.size());

        for (entt::entity entityID : entities) {
            auto& ac = registry.get<AnimatorComponent>(entityID);
            auto& lw = registry.get<LocomotionWarpingComponent>(entityID);

            const bool activeEntity = IsEntityActive(registry, entityID, isRuntime);
            const bool ragdollFull = SceneRagdollBridge::IsEntityDrivenByFullRagdoll(scene, entityID);
            const bool validAnim = ac.Playing && ac.AnimatorInstance && ac.AnimatorInstance->GetSkeleton();

            if (!activeEntity || ragdollFull || !validAnim || !lw.Enabled || !lw.Config.Enabled) {
                lw.RuntimeState.Reset();
                lw.Diagnostic = (!validAnim && activeEntity && lw.Enabled)
                    ? "LocomotionWarping requires AnimatorComponent with a valid Skeleton."
                    : std::string{};
                continue;
            }

            const glm::mat4 worldMat = scene.RecomputeWorldTransform(entityID);
            glm::dvec3 actorWorldPosD(worldMat[3]);
            if (const auto* tc = registry.try_get<TransformComponent>(entityID)) {
                actorWorldPosD = tc->GetWorldTranslationD();
            }

            glm::vec3 velWorld(0.0f);
            bool isGrounded = true;
            if (lw.UseExplicitVelocityOverride) {
                velWorld = lw.ExplicitGroundVelocityWorld;
            } else if (const auto* cc = registry.try_get<CharacterControllerComponent>(entityID)) {
                velWorld = cc->Velocity;
                isGrounded = cc->IsGrounded;
            } else if (const auto* nav = registry.try_get<NavAgentComponent>(entityID);
                       nav && !nav->DormantDetached && nav->LastState.Active) {
                velWorld = nav->LastState.Velocity;
            } else if (lw.RuntimeState.Initialized) {
                const glm::dvec3 deltaD = actorWorldPosD - lw.RuntimeState.PrevActorWorldPosD;
                velWorld = glm::vec3(deltaD / static_cast<double>(dt));
            }

            LocomotionWorkItem item;
            item.AC = &ac;
            item.Comp = &lw;
            item.Input.ActorWorldPosD = actorWorldPosD;
            item.Input.ActorWorldMatrix = worldMat;
            item.Input.GroundVelocityWorld = velWorld;
            item.Input.IsGrounded = isGrounded;
            workItems.push_back(std::move(item));
        }

        const uint32_t itemCount = static_cast<uint32_t>(workItems.size());
        if (itemCount == 0u) {
            return;
        }

        if (!forceSerial && itemCount > 1u && JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
            LocomotionWorkItem* itemsData = workItems.data();
            JobSystem::ParallelFor(itemCount, [itemsData, dt](uint32_t index, uint32_t /*threadNum*/) {
                ExecuteLocomotionItem(itemsData[index], dt);
            }, 1u);
        } else {
            for (uint32_t i = 0u; i < itemCount; ++i) {
                ExecuteLocomotionItem(workItems[i], dt);
            }
        }
    }

    void RegisterLocomotionWarpingCodec(ComponentCodecRegistry& codecs) {
        TypeDescriptor desc;
        desc.TypeName = "LocomotionWarpingComponent";
        desc.DisplayName = "Locomotion Warping";
        desc.Category = "Animation";
        desc.Tier = ReflectionTier::HookedReflected;
        desc.CustomInspectorId = "LocomotionWarpingComponent";
        desc.Properties = {
            MakeProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Enabled>("Enabled", PropertyType::Bool),
            MakeProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::UseExplicitVelocityOverride>(
                "UseExplicitVelocityOverride", PropertyType::Bool),
            MakeProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::ExplicitGroundVelocityWorld>(
                "ExplicitGroundVelocityWorld", PropertyType::Vec3),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::Enabled>(
                "ConfigEnabled", PropertyType::Bool),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::PelvisBoneName>(
                "PelvisBoneName", PropertyType::String),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::SpineRootBoneName>(
                "SpineRootBoneName", PropertyType::String),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::ReferenceClipSpeed>(
                "ReferenceClipSpeed", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::MinStrideScale>(
                "MinStrideScale", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::MaxStrideScale>(
                "MaxStrideScale", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::StrideWeight>(
                "StrideWeight", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::OrientationWeight>(
                "OrientationWeight", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::MaxOrientationWarpRadians>(
                "MaxOrientationWarpRadians", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::SpineCounterRotationRatio>(
                "SpineCounterRotationRatio", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::HipHeightCompensationScale>(
                "HipHeightCompensationScale", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::SpeedSmoothRate>(
                "SpeedSmoothRate", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::OrientationSmoothRate>(
                "OrientationSmoothRate", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::EnableFootLocking>(
                "EnableFootLocking", PropertyType::Bool),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::LockCurveThreshold>(
                "LockCurveThreshold", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::LockReleaseBlendRate>(
                "LockReleaseBlendRate", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::MaxFootLockDistance>(
                "MaxFootLockDistance", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::TeleportResetDistance>(
                "TeleportResetDistance", PropertyType::Float),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::LocalForwardAxis>(
                "LocalForwardAxis", PropertyType::Vec3),
            MakeSubProperty<LocomotionWarpingComponent, &LocomotionWarpingComponent::Config, &LocomotionWarpingConfig::LocalUpAxis>(
                "LocalUpAxis", PropertyType::Vec3)
        };
        desc.PostCopyFn = [](const ComponentCopyContext&, void* dstComponent) {
            auto& copy = *static_cast<LocomotionWarpingComponent*>(dstComponent);
            copy.RuntimeState.Reset();
            copy.Diagnostic.clear();
        };

        ReflectedCodecOverrides overrides;
        overrides.CustomWriteTreeFn = [](const ComponentWriteContext& ctx, ComponentPropertyTree& out) -> bool {
            const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LocomotionWarpingComponent");
            if (!d || !ctx.Registry.valid(ctx.Entity) || !ctx.Registry.all_of<LocomotionWarpingComponent>(ctx.Entity)) return false;
            const auto& comp = ctx.Registry.get<LocomotionWarpingComponent>(ctx.Entity);
            if (!ReflectedCodecDetail::WritePropertyTreeFromDescriptor(*d, &comp, out)) return false;
            out.Properties["FootCount"] = PropertyValue::FromUInt64(comp.Config.Feet.size());
            for (size_t i = 0; i < comp.Config.Feet.size(); ++i) {
                const auto& f = comp.Config.Feet[i];
                const std::string p = "Feet[" + std::to_string(i) + "].";
                out.Properties[p + "Label"] = PropertyValue::FromString(f.Label);
                out.Properties[p + "HipBoneName"] = PropertyValue::FromString(f.HipBoneName);
                out.Properties[p + "KneeBoneName"] = PropertyValue::FromString(f.KneeBoneName);
                out.Properties[p + "AnkleBoneName"] = PropertyValue::FromString(f.AnkleBoneName);
                out.Properties[p + "LockCurveName"] = PropertyValue::FromString(f.LockCurveName);
                out.Properties[p + "PoleOffsetLocal"] = PropertyValue::FromVec3(f.PoleOffsetLocal);
                out.Properties[p + "MaxReachRatio"] = PropertyValue::FromFloat(f.MaxReachRatio);
                out.Properties[p + "Weight"] = PropertyValue::FromFloat(f.Weight);
            }
            return true;
        };
        overrides.CustomReadTreeFn = [](const ComponentReadContext& ctx, const ComponentPropertyTree& tree) -> bool {
            const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LocomotionWarpingComponent");
            if (!d || !ctx.Registry.valid(ctx.Entity)) return false;
            auto& comp = EnsureComp<LocomotionWarpingComponent>(ctx.Registry, ctx.Entity);
            if (!ReflectedCodecDetail::ReadPropertyTreeToDescriptor(*d, ctx, &comp, tree)) return false;
            comp.Config.Feet.clear();
            if (const auto* p = FindTreeProp(tree, "FootCount")) {
                comp.Config.Feet.resize(static_cast<size_t>(std::min<uint64_t>(p->AsUInt64(0), 16ull)));
            }
            for (const auto& [path, val] : tree.Properties) {
                if (!path.starts_with("Feet[")) continue;
                const size_t cb = path.find("].", 5);
                if (cb == std::string::npos) continue;
                size_t idx = 0;
                try { idx = std::stoul(path.substr(5, cb - 5)); } catch (...) { continue; }
                if (idx >= 16) continue;
                if (idx >= comp.Config.Feet.size()) comp.Config.Feet.resize(idx + 1);
                auto& f = comp.Config.Feet[idx];
                const std::string_view rem = std::string_view(path).substr(cb + 2);
                if (rem == "Label") f.Label = val.AsString();
                else if (rem == "HipBoneName") f.HipBoneName = val.AsString();
                else if (rem == "KneeBoneName") f.KneeBoneName = val.AsString();
                else if (rem == "AnkleBoneName") f.AnkleBoneName = val.AsString();
                else if (rem == "LockCurveName") f.LockCurveName = val.AsString();
                else if (rem == "PoleOffsetLocal") f.PoleOffsetLocal = val.AsVec3(f.PoleOffsetLocal);
                else if (rem == "MaxReachRatio") f.MaxReachRatio = val.AsFloat(f.MaxReachRatio);
                else if (rem == "Weight") f.Weight = val.AsFloat(f.Weight);
            }
            return true;
        };
        overrides.CustomWriteYamlFn = [](const ComponentWriteContext&, const ComponentPropertyTree& tree, std::ostream& out) -> bool {
            const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LocomotionWarpingComponent");
            if (!d) return false;
            const LocomotionWarpingComponent defComp{};
            if (!ReflectedCodecDetail::WriteYamlSectionFromDescriptor(*d, tree, &defComp, out)) return false;
            const uint64_t cnt = FindTreeProp(tree, "FootCount") ? FindTreeProp(tree, "FootCount")->AsUInt64(0) : 0ull;
            out << "      FootCount: " << cnt << "\n";
            for (uint64_t i = 0; i < cnt; ++i) {
                const std::string p = "Feet[" + std::to_string(i) + "].", yp = "Foot" + std::to_string(i) + "_";
                auto sV = [&](const char* k) { const auto* q = FindTreeProp(tree, p + k); return q ? q->AsString() : std::string{}; };
                auto fV = [&](const char* k, float dv) { const auto* q = FindTreeProp(tree, p + k); return q ? q->AsFloat(dv) : dv; };
                out << "      " << yp << "Label: " << CodecYaml::EscapeQuotedString(sV("Label")) << "\n";
                out << "      " << yp << "HipBoneName: " << CodecYaml::EscapeQuotedString(sV("HipBoneName")) << "\n";
                out << "      " << yp << "KneeBoneName: " << CodecYaml::EscapeQuotedString(sV("KneeBoneName")) << "\n";
                out << "      " << yp << "AnkleBoneName: " << CodecYaml::EscapeQuotedString(sV("AnkleBoneName")) << "\n";
                out << "      " << yp << "LockCurveName: " << CodecYaml::EscapeQuotedString(sV("LockCurveName")) << "\n";
                const auto* pole = FindTreeProp(tree, p + "PoleOffsetLocal");
                CodecYaml::WriteVec3(out, yp + "PoleOffsetLocal", pole ? pole->AsVec3(glm::vec3(0, 0, 1)) : glm::vec3(0, 0, 1));
                out << "      " << yp << "MaxReachRatio: " << fV("MaxReachRatio", 0.995f) << "\n";
                out << "      " << yp << "Weight: " << fV("Weight", 1.0f) << "\n";
            }
            return true;
        };
        overrides.CustomReadYamlFn = [](const std::vector<std::string>& lines, ComponentPropertyTree& out) -> bool {
            const TypeDescriptor* d = ReflectionRegistry::Get().FindType("LocomotionWarpingComponent");
            if (!d || !ReflectedCodecDetail::ReadYamlLinesToDescriptor(*d, lines, out)) return false;
            for (const auto& line : lines) {
                const std::string trimmed = CodecYaml::Trim(line);
                if (trimmed.empty() || trimmed[0] == '#') continue;
                std::string key, val;
                std::string_view raw;
                if (!CodecYaml::TrySplitKeyValue(trimmed, key, val, &raw)) continue;
                if (key == "FootCount") {
                    try {
                        size_t pos = 0;
                        const uint64_t cnt = std::stoull(val, &pos, 0);
                        if (pos == val.size()) out.Properties["FootCount"] = PropertyValue::FromUInt64(cnt);
                    } catch (...) {}
                } else if (key.starts_with("Foot")) {
                    const size_t sep = key.find('_');
                    if (sep == std::string::npos || sep <= 4) continue;
                    size_t idx = 0;
                    try { idx = std::stoul(key.substr(4, sep - 4)); } catch (...) { continue; }
                    if (idx >= 16) continue;
                    const std::string suffix = key.substr(sep + 1);
                    const std::string propPath = "Feet[" + std::to_string(idx) + "]." + suffix;
                    if (suffix == "Label" || suffix == "HipBoneName" || suffix == "KneeBoneName" ||
                        suffix == "AnkleBoneName" || suffix == "LockCurveName") {
                        out.Properties[propPath] = PropertyValue::FromString(CodecYaml::UnescapeQuotedString(raw));
                    } else if (suffix == "PoleOffsetLocal") {
                        if (glm::vec3 v(0.0f); CodecYaml::ParseVec3(val, v)) out.Properties[propPath] = PropertyValue::FromVec3(v);
                    } else {
                        try {
                            size_t pos = 0;
                            const float fv = std::stof(val, &pos);
                            if (pos == val.size() && std::isfinite(fv)) out.Properties[propPath] = PropertyValue::FromFloat(fv);
                        } catch (...) {}
                    }
                }
            }
            return true;
        };
        RegisterReflectedCodec<LocomotionWarpingComponent>(codecs, std::move(desc), std::move(overrides));
    }

} // namespace Kite::SceneAnimationDetail
