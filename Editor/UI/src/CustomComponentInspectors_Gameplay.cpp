#include "EntityInspectorInternal.hpp"

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/CharacterVFX.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/VFXComponents.hpp>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace Kite {

    namespace {

        std::shared_ptr<const Skeleton> ResolveSkeletonForEntity(Scene* scene, Entity ent, UUID targetUUID) {
            auto tryExtract = [](Entity candidate) -> std::shared_ptr<const Skeleton> {
                if (!candidate) return nullptr;
                if (candidate.HasComponent<SkeletalMeshComponent>()) {
                    const auto& skm = candidate.GetComponent<SkeletalMeshComponent>();
                    if (skm.Mesh && skm.Mesh->GetSkeleton()) return skm.Mesh->GetSkeleton();
                }
                if (candidate.HasComponent<AnimatorComponent>()) {
                    const auto& ac = candidate.GetComponent<AnimatorComponent>();
                    if (ac.AnimatorInstance && ac.AnimatorInstance->GetSkeleton()) return ac.AnimatorInstance->GetSkeleton();
                }
                return nullptr;
            };
            if (targetUUID != 0 && scene) {
                if (auto skel = tryExtract(scene->GetEntityByUUID(targetUUID))) return skel;
            }
            Entity cur = ent;
            for (int depth = 0; depth < 32 && cur; ++depth) {
                if (auto skel = tryExtract(cur)) return skel;
                if (!scene || !cur.HasComponent<HierarchyComponent>()) break;
                entt::entity parent = cur.GetComponent<HierarchyComponent>().Parent;
                if (parent == entt::null || !scene->GetRegistry().valid(parent)) break;
                cur = Entity(parent, scene);
            }
            return nullptr;
        }

        bool DrawBoneCombo(const char* id, std::string& boneName, const std::shared_ptr<const Skeleton>& skel) {
            bool changed = false;
            const char* preview = boneName.empty() ? "<Select Joint>" : boneName.c_str();
            if (ImGui::BeginCombo(id, preview)) {
                if (skel) {
                    for (const auto& bone : skel->GetBones()) {
                        const bool sel = (bone.Name == boneName);
                        if (ImGui::Selectable(bone.Name.c_str(), sel)) {
                            boneName = bone.Name;
                            changed = true;
                        }
                    }
                }
                ImGui::EndCombo();
            }
            return changed;
        }

        void DrawScriptStackInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<ScriptStackComponent>("Script Stack", entity, [&](ScriptStackComponent& stack) {
                const auto& registeredScripts = ScriptRegistry::GetScripts();
                std::vector<std::string> scriptNames;
                scriptNames.reserve(registeredScripts.size());
                for (const auto& [name, _] : registeredScripts) scriptNames.push_back(name);
                std::sort(scriptNames.begin(), scriptNames.end());

                int slotIndexToRemove = -1;
                for (size_t slotIdx = 0; slotIdx < stack.Slots.size(); ++slotIdx) {
                    auto& slot = stack.Slots[slotIdx];
                    ImGui::PushID(static_cast<int>(slotIdx));
                    ImGui::Separator();
                    std::string header = "Slot " + std::to_string(slotIdx) + ": " + (slot.ScriptName.empty() ? "[ Unbound ]" : slot.ScriptName);
                    bool openSlot = ImGui::TreeNodeEx("##SlotHeader", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap, "%s", header.c_str());
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24.0f);
                    if (ImGui::SmallButton("X##RemoveSlot")) slotIndexToRemove = static_cast<int>(slotIdx);

                    if (openSlot) {
                        if (ImGui::Checkbox("Enabled", &slot.Enabled)) NotifyScriptSlotMutated();
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(120.0f);
                        if (ImGui::DragInt("Order", &slot.ExecutionOrder, 1.0f)) NotifyScriptSlotMutated();

                        std::string currentScript = slot.ScriptName.empty() ? "[ Unbound ]" : slot.ScriptName;
                        if (ImGui::BeginCombo("##ScriptClassCombo", currentScript.c_str())) {
                            for (const auto& name : scriptNames) {
                                const bool isSelected = (slot.ScriptName == name);
                                if (ImGui::Selectable(name.c_str(), isSelected)) {
                                    slot.Bind(name, false);
                                    NotifyScriptSlotMutated();
                                }
                            }
                            ImGui::EndCombo();
                        }

                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                                std::filesystem::path p(static_cast<const char*>(payload->Data));
                                std::string ext = p.extension().string();
                                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                                if (ext == ".hpp" || ext == ".h" || ext == ".cpp") {
                                    slot.Bind(ScriptRegistry::ResolveScriptNameFromSourceFile(p), false);
                                    NotifyScriptSlotMutated();
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }

                        const auto* meta = ScriptRegistry::GetMetadata(slot.ScriptName);
                        auto* liveInstance = slot.GetInstance();
                        if (meta && !meta->Fields.empty()) {
                            for (const auto& field : meta->Fields) {
                                std::string label = field.Name + "##" + field.Name;
                                switch (field.Type) {
                                    case ScriptFieldType::Float: {
                                        float val = slot.FloatFields[field.Name];
                                        if ((field.Min < field.Max ? ImGui::SliderFloat(label.c_str(), &val, field.Min, field.Max, "%.2f")
                                                                   : ImGui::DragFloat(label.c_str(), &val, 0.1f))) {
                                            slot.FloatFields[field.Name] = val;
                                            if (liveInstance) field.SetValue(liveInstance, val);
                                        }
                                        break;
                                    }
                                    case ScriptFieldType::Int: {
                                        int val = slot.IntFields[field.Name];
                                        if ((field.Min < field.Max ? ImGui::SliderInt(label.c_str(), &val, static_cast<int>(field.Min), static_cast<int>(field.Max))
                                                                   : ImGui::DragInt(label.c_str(), &val, 1.0f))) {
                                            slot.IntFields[field.Name] = val;
                                            if (liveInstance) field.SetValue(liveInstance, val);
                                        }
                                        break;
                                    }
                                    case ScriptFieldType::Bool: {
                                        bool val = slot.BoolFields[field.Name];
                                        if (ImGui::Checkbox(label.c_str(), &val)) {
                                            slot.BoolFields[field.Name] = val;
                                            if (liveInstance) field.SetValue(liveInstance, val);
                                        }
                                        break;
                                    }
                                    case ScriptFieldType::Vec3: {
                                        glm::vec3 val = slot.Vec3Fields[field.Name];
                                        if (ImGui::DragFloat3(label.c_str(), glm::value_ptr(val), 0.1f)) {
                                            slot.Vec3Fields[field.Name] = val;
                                            if (liveInstance) field.SetValue(liveInstance, val);
                                        }
                                        break;
                                    }
                                    case ScriptFieldType::String: {
                                        std::string& val = slot.StringFields[field.Name];
                                        char buf[256]{};
                                        std::strncpy(buf, val.c_str(), sizeof(buf) - 1);
                                        if (ImGui::InputText(label.c_str(), buf, sizeof(buf))) {
                                            val = buf;
                                            if (liveInstance) field.SetValue(liveInstance, val);
                                        }
                                        break;
                                    }
                                    case ScriptFieldType::EntityRef: {
                                        UUID targetUUID = slot.EntityFields[field.Name];
                                        std::string targetTag = "(None)";
                                        if (ctx.ScenePtr && static_cast<uint64_t>(targetUUID) != 0) {
                                            auto t = ctx.ScenePtr->GetEntityByUUID(targetUUID);
                                            targetTag = t ? (t.GetName() + " (" + std::to_string(static_cast<uint64_t>(targetUUID)) + ")")
                                                          : ("Missing (" + std::to_string(static_cast<uint64_t>(targetUUID)) + ")");
                                        }
                                        ImGui::Text("%s:", field.Name.c_str());
                                        ImGui::SameLine();
                                        ImGui::Button(targetTag.c_str(), ImVec2(-26.0f, 0.0f));
                                        if (ImGui::BeginDragDropTarget()) {
                                            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                                                uint64_t droppedUUID = *static_cast<const uint64_t*>(payload->Data);
                                                slot.EntityFields[field.Name] = droppedUUID;
                                                if (liveInstance) field.SetValue(liveInstance, UUID(droppedUUID));
                                            }
                                            ImGui::EndDragDropTarget();
                                        }
                                        ImGui::SameLine();
                                        if (ImGui::Button(("X##Clr" + field.Name).c_str(), ImVec2(20.0f, 0.0f))) {
                                            slot.EntityFields[field.Name] = 0;
                                            if (liveInstance) field.SetValue(liveInstance, UUID(0));
                                        }
                                        break;
                                    }
                                    default: break;
                                }
                            }
                            if (ImGui::Button("Reset Defaults")) {
                                slot.ResetFieldsToDefaults();
                                if (slot.GetInstance()) slot.SyncFieldsToInstance();
                            }
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }

                if (slotIndexToRemove >= 0 && static_cast<size_t>(slotIndexToRemove) < stack.Slots.size()) {
                    auto& removed = stack.Slots[static_cast<size_t>(slotIndexToRemove)];
                    if (auto* instance = removed.GetInstance()) {
                        if (removed.ActiveEnabled) instance->OnDisable();
                        instance->OnDestroy();
                        removed.DestroyInstance();
                    }
                    if (ctx.ScenePtr) ctx.ScenePtr->GetUIDataContext().UnregisterActionsByOwner(removed.SlotID);
                    stack.Slots.erase(stack.Slots.begin() + slotIndexToRemove);
                    NotifyScriptSlotMutated();
                }

                ImGui::Separator();
                if (ImGui::Button("+ Add Script Slot", ImVec2(-1.0f, 0.0f))) {
                    stack.AddScript(scriptNames.empty() ? "NativeScript" : scriptNames.front());
                }
            }, true, [&](ScriptStackComponent& stack) {
                for (auto& slot : stack.Slots) {
                    if (auto* instance = slot.GetInstance()) {
                        if (slot.ActiveEnabled) instance->OnDisable();
                        instance->OnDestroy();
                        slot.DestroyInstance();
                    }
                    if (ctx.ScenePtr) ctx.ScenePtr->GetUIDataContext().UnregisterActionsByOwner(slot.SlotID);
                }
            });
        }

        void DrawVFXInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<VFXComponent>("VFX Component", entity, [&](VFXComponent& vfx) {
                Scene* scene = entity.GetScene();
                auto* vfxSys = scene ? &scene->GetVFXSystem() : nullptr;

                if (ctx.Panel) {
                    auto& openVfx = InspectorAccess::OnOpenVFXEditor(*ctx.Panel);
                    if (ImGui::Button("Open in VFX Studio", ImVec2(-1.0f, 26.0f)) && openVfx) openVfx(entity);
                }

                if (ImGui::Button(vfx.Active ? "Pause Emitter" : "Play Emitter", ImVec2(100.0f, 24.0f))) {
                    vfx.Active = !vfx.Active;
                    if (vfxSys) {
                        vfxSys->EnsureInstance(*scene, static_cast<entt::entity>(entity));
                        if (vfx.Active) vfxSys->Play(vfx.RuntimeHandle);
                        else vfxSys->Stop(vfx.RuntimeHandle);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Reset", ImVec2(60.0f, 24.0f)) && vfxSys) vfxSys->Reset(vfx.RuntimeHandle);
                ImGui::SameLine();
                if (ImGui::Button("Burst 25", ImVec2(75.0f, 24.0f)) && vfxSys) {
                    vfxSys->EnsureInstance(*scene, static_cast<entt::entity>(entity));
                    vfxSys->EmitBurst(vfx.RuntimeHandle, 25);
                }

                if (ImGui::Checkbox("Active", &vfx.Active) && vfxSys) {
                    vfxSys->EnsureInstance(*scene, static_cast<entt::entity>(entity));
                    if (vfx.Active) vfxSys->Play(vfx.RuntimeHandle);
                    else vfxSys->Stop(vfx.RuntimeHandle);
                }
                ImGui::SameLine();
                ImGui::Checkbox("Auto Play on Start", &vfx.AutoPlay);
                ImGui::SameLine();
                ImGui::Checkbox("Visible", &vfx.Visible);
                if (ImGui::DragFloat("Max Render Distance", &vfx.MaxRenderDistance, 1.0f, 0.0f, 5000.0f, "%.1f m")) {
                    vfx.MaxRenderDistance = std::max(0.0f, vfx.MaxRenderDistance);
                }

                if (vfx.BindingMode == VFXBindingMode::Reference) {
                    ImGui::TextWrapped("Shared effect: %s (UUID %llu)", vfx.AssetPath.c_str(), static_cast<unsigned long long>(vfx.EffectAsset));
                    if (!vfx.LastDiagnostic.empty()) ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "%s", vfx.LastDiagnostic.c_str());
                    if (ImGui::Button("Make Unique")) {
                        ParticleEffectDefinition uniqueDef;
                        if (const auto* inst = vfxSys ? vfxSys->GetEntityInstance(*scene, static_cast<entt::entity>(entity)) : nullptr) {
                            uniqueDef = inst->EffectiveDefinition;
                        } else if (const auto rec = VFXResourceCache::GetShared().Acquire(vfx.EffectAsset, vfx.AssetPath)) {
                            uniqueDef = rec->Definition;
                        }
                        vfx.MakeUnique(uniqueDef);
                        if (vfxSys) vfxSys->RebuildInstance(*scene, static_cast<entt::entity>(entity));
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Reload Shared Effect") && vfxSys) vfxSys->ReloadAsset(*scene, vfx.EffectAsset, vfx.AssetPath);
                } else {
                    if (vfx.InlineDefinition.Emitters.empty()) {
                        EmitterDefinition base;
                        base.Id = "emitter-0";
                        base.Name = "Base Emitter";
                        base.Config = ParticleEmitterConfig::CreateNeutral();
                        vfx.InlineDefinition.Emitters.push_back(std::move(base));
                    }
                    auto& emitterDef = vfx.InlineDefinition.Emitters.front();
                    auto& cfg = emitterDef.Config;
                    const auto prevCfg = cfg;
                    const auto prevTex = emitterDef.Resources.TexturePath;

                    if (ImGui::TreeNodeEx("Lifecycle & Shape", ImGuiTreeNodeFlags_DefaultOpen)) {
                        int maxP = static_cast<int>(cfg.MaxParticles);
                        if (ImGui::DragInt("Max Particles", &maxP, 50, 10, 50000)) cfg.MaxParticles = static_cast<uint32_t>(std::max(10, maxP));
                        ImGui::DragFloat("Emission Rate", &cfg.EmissionRate, 1.0f, 0.0f, 2000.0f, "%.1f");
                        ImGui::DragFloatRange2("Lifetime", &cfg.Lifetime.Min, &cfg.Lifetime.Max, 0.05f, 0.05f, 30.0f);
                        ImGui::DragFloatRange2("Initial Speed", &cfg.InitialSpeed.Min, &cfg.InitialSpeed.Max, 0.1f, 0.0f, 100.0f);
                        ImGui::ColorEdit4("Start Color", glm::value_ptr(cfg.ColorOverLifetime.StartColor), ImGuiColorEditFlags_AlphaBar);
                        ImGui::ColorEdit4("End Color", glm::value_ptr(cfg.ColorOverLifetime.EndColor), ImGuiColorEditFlags_AlphaBar);
                        ImGui::TreePop();
                    }
                    if ((!ParticleEmitterConfigsEqual(prevCfg, cfg) || prevTex != emitterDef.Resources.TexturePath) && vfxSys) {
                        vfxSys->RebuildInstance(*scene, static_cast<entt::entity>(entity));
                    }
                }
            }, true);
        }

        void DrawCharacterVFXInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<CharacterVFXComponent>("Character Visual Effects (VFX)", entity, [&](CharacterVFXComponent& cvfx) {
                ImGui::Checkbox("VFX Enabled", &cvfx.Enabled);
                ImGui::SliderFloat("Stride Length", &cvfx.Config.StrideLength, 0.5f, 3.0f, "%.2f m");
                ImGui::SliderFloat("Footstep Min Speed", &cvfx.Config.FootstepMinSpeed, 0.1f, 2.0f, "%.2f m/s");
                ImGui::SliderFloat("Landing Impact Threshold", &cvfx.Config.LandingImpactThreshold, 1.0f, 10.0f, "%.1f m/s");
                ImGui::SliderFloat("Heavy Landing Threshold", &cvfx.Config.HeavyLandingThreshold, 4.0f, 20.0f, "%.1f m/s");
                if (Scene* scene = entity.GetScene()) {
                    ImGui::TextDisabled("Footstep: %u | Shockwave: %u",
                        scene->GetVFXSystem().GetActiveParticleCount(cvfx.FootstepHandle),
                        scene->GetVFXSystem().GetActiveParticleCount(cvfx.LandingHandle));
                }
            }, true);
        }

        void DrawUICanvasInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<UICanvasComponent>("UI Canvas Component", entity, [&](UICanvasComponent& uic) {
                std::string previewText = uic.AssetPath.empty() ? "[ None (Select Canvas .kiteasset) ]" : uic.AssetPath;
                if (ImGui::BeginCombo("Asset Path", previewText.c_str())) {
                    static char filterBuf[64] = "";
                    ImGui::InputTextWithHint("##FilterCanvasAsset", "Search Canvas .kiteasset...", filterBuf, sizeof(filterBuf));
                    if (ImGui::Selectable("[ None / Clear ]", uic.AssetPath.empty())) { uic.AssetPath.clear(); uic.AssetHandle = 0; }
                    for (const auto& assetPath : InspectorAccess::DiscoverCanvasAssets()) {
                        if (filterBuf[0] != '\0' && !InspectorAccess::ContainsIgnoreCase(assetPath, filterBuf)) continue;
                        if (ImGui::Selectable(assetPath.c_str(), uic.AssetPath == assetPath)) {
                            uic.AssetPath = assetPath;
                            if (!uic.Document) uic.Document = std::make_shared<UIDocument>();
                            std::filesystem::path fullPath = FileSystem::ResolveAssetPath(PathFromUtf8(assetPath));
                            if (FileSystem::Exists(fullPath) && uic.Document->LoadFromFile(PathToUtf8(fullPath))) {
                                const auto def = std::make_shared<const UIDocumentDef>(uic.Document->ToDefinition());
                                uic.Definition = def;
                                uic.Instance = std::make_shared<UIInstance>(def);
                                uic.Instance->SetDefaultFont(uic.Document->GetDefaultFont());
                                uint64_t id = def->FileIdentityUUID ? def->FileIdentityUUID : static_cast<uint64_t>(AssetManager::GetAssetUUID(fullPath));
                                uic.AssetHandle = UUID(id);
                            }
                        }
                    }
                    ImGui::EndCombo();
                }

                ImGui::DragInt("Sort Order", &uic.SortOrder, 1, -100, 100);
                ImGui::Checkbox("Visible", &uic.Visible);
                char rtBuf[128]{};
                std::strncpy(rtBuf, uic.RenderTargetId.c_str(), sizeof(rtBuf) - 1);
                if (ImGui::InputText("Render Target ID", rtBuf, sizeof(rtBuf))) uic.RenderTargetId = rtBuf;

                if (ctx.Panel && !uic.AssetPath.empty()) {
                    auto& openUi = InspectorAccess::OnOpenUICanvasDesigner(*ctx.Panel);
                    if (openUi && EditorWidgets::AccentButton(KITE_ICON_PALETTE " Open in Canvas Designer", EditorTheme::CatUI, ImVec2(-1.0f, 26.0f))) {
                        openUi(uic.AssetPath);
                    }
                }
            }, true);
        }

        void DrawSkeletalMeshInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<SkeletalMeshComponent>("SkeletalMeshComponent", entity, [&](SkeletalMeshComponent& skm) {
                bool needsRebind = false;
                char meshPathBuf[512]{};
                std::strncpy(meshPathBuf, skm.AssetPath.c_str(), sizeof(meshPathBuf) - 1);
                ImGui::SetNextItemWidth(-64.0f);
                if (ImGui::InputText("Skeletal Mesh", meshPathBuf, sizeof(meshPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    skm.AssetPath = meshPathBuf;
                    skm.Mesh.reset();
                    needsRebind = true;
                }
                if (ctx.Panel && !skm.AssetPath.empty()) {
                    ImGui::SameLine();
                    auto& openAnim = InspectorAccess::OnOpenAnimationStudio(*ctx.Panel);
                    if (ImGui::Button("Edit##OpenSkmStudio") && openAnim) openAnim(PathFromUtf8(skm.AssetPath));
                }

                char skelPathBuf[512]{};
                std::strncpy(skelPathBuf, skm.SkeletonPath.c_str(), sizeof(skelPathBuf) - 1);
                ImGui::SetNextItemWidth(-64.0f);
                if (ImGui::InputText("Skeleton", skelPathBuf, sizeof(skelPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    skm.SkeletonPath = skelPathBuf;
                    needsRebind = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Rebind##Skm")) { skm.Mesh.reset(); needsRebind = true; }

                ImGui::Checkbox("Visible##Skm", &skm.Visible);
                ImGui::SameLine();
                ImGui::Checkbox("Cast Shadows##Skm", &skm.CastShadows);
                const char* skinModes[] = { "LBS", "Dual Quaternion (DQS)", "Hybrid LBS/DQS" };
                int skinModeIdx = static_cast<int>(skm.Skinning);
                if (ImGui::Combo("Skinning Mode##SkmMode", &skinModeIdx, skinModes, IM_ARRAYSIZE(skinModes))) {
                    skm.Skinning = static_cast<SkinningMode>(std::clamp(skinModeIdx, 0, 2));
                    skm.OverrideMeshSkinningMode = true;
                }
                if (skm.Skinning == SkinningMode::HybridLBSDQS) {
                    if (ImGui::SliderFloat("Hybrid DQS Blend##SkmBlend", &skm.HybridDQSBlendFactor, 0.0f, 1.0f, "%.2f")) {
                        skm.OverrideMeshSkinningMode = true;
                    }
                }
                ImGui::Checkbox("Enable Nanite Deformation (Compute Arena)##SkmNanite", &skm.EnableNaniteDeformation);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                    ImGui::SetTooltip("Opt this skeletal rig into M29 ComputeSkinningArena -> VisibilityBuffer & VSM (requires cooked SCLU clusters).");
                }
                if (skm.EnableNaniteDeformation) {
                    const auto& st = RenderService::Get().GetLastFrameDiagnostics().SkeletalNaniteTelemetry;
                    ImGui::TextDisabled("  Skeletal Nanite: %s | Skins=%u Clusters=%u Arena=%.2f/%.2f MB",
                                        st.Active ? "Active" : "Standby / Fallback",
                                        st.ActiveSkinCount,
                                        st.DeformedClusterCount,
                                        static_cast<double>(st.DeformedArenaUsedBytes) / (1024.0 * 1024.0),
                                        static_cast<double>(st.DeformedArenaBudgetBytes) / (1024.0 * 1024.0));
                }
                ImGui::Checkbox("Receive Decals##Skm", &skm.ReceiveDecals);
                if (skm.ReceiveDecals) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(110.0f);
                    ImGui::InputScalar("Receiver Mask (Hex)##SkmDecalMask", ImGuiDataType_U32, &skm.DecalReceiverMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
                }
                ImGui::ColorEdit4("Tint Color##Skm", glm::value_ptr(skm.Color1));

                if (needsRebind) {
                    auto* ac = entity.HasComponent<AnimatorComponent>() ? &entity.GetComponent<AnimatorComponent>() : nullptr;
                    ResolveAnimationBinding(&skm, ac);
                }
                if (!skm.BindingDiagnostic.empty()) ImGui::TextColored(EditorTheme::StopRed, "%s", skm.BindingDiagnostic.c_str());
            }, true);
        }

        void DrawAnimatorInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<AnimatorComponent>("AnimatorComponent", entity, [&](AnimatorComponent& ac) {
                bool needsRebind = false;
                auto* skm = entity.HasComponent<SkeletalMeshComponent>() ? &entity.GetComponent<SkeletalMeshComponent>() : nullptr;
                char ctrlBuf[512]{};
                std::strncpy(ctrlBuf, ac.ControllerPath.c_str(), sizeof(ctrlBuf) - 1);
                if (ImGui::InputText("Controller", ctrlBuf, sizeof(ctrlBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    ac.ControllerPath = ctrlBuf;
                    ac.IsUnique = false;
                    ac.AnimatorInstance.reset();
                    needsRebind = true;
                }
                if (!ac.ControllerPath.empty()) {
                    if (ImGui::Button("Make Unique##AnimCtrl")) {
                        std::string newRef, err;
                        MakeUniqueAnimatorController(skm, ac, "", &newRef, &err);
                    }
                    if (ctx.Panel) {
                        ImGui::SameLine();
                        auto& openAnim = InspectorAccess::OnOpenAnimationStudio(*ctx.Panel);
                        if (ImGui::Button("Open Studio##AnimCtrl") && openAnim) openAnim(PathFromUtf8(ac.ControllerPath));
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Rebind##AnimCtrl")) { ac.AnimatorInstance.reset(); needsRebind = true; }
                }
                ImGui::Checkbox("Playing##Anim", &ac.Playing);
                ImGui::SameLine();
                ImGui::Checkbox("Apply Root Motion##Anim", &ac.ApplyRootMotion);
                ImGui::DragFloat("Playback Speed##Anim", &ac.PlaybackSpeed, 0.05f, 0.0f, 8.0f, "%.2fx");
                if (needsRebind) ResolveAnimationBinding(skm, &ac);
                if (!ac.BindingDiagnostic.empty()) ImGui::TextColored(EditorTheme::StopRed, "%s", ac.BindingDiagnostic.c_str());
            }, true);
        }

        void DrawBoneSocketInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<BoneSocketComponent>("BoneSocketComponent", entity, [&](BoneSocketComponent& socket) {
                ImGui::Checkbox("Enabled##Socket", &socket.Enabled);
                ImGui::SameLine();
                ImGui::Checkbox("Inherit Scale##Socket", &socket.InheritScale);
                char nameBuf[128]{};
                std::strncpy(nameBuf, socket.SocketName.c_str(), sizeof(nameBuf) - 1);
                if (ImGui::InputText("Socket Label", nameBuf, sizeof(nameBuf))) socket.SocketName = nameBuf;
                const auto skel = ResolveSkeletonForEntity(ctx.ScenePtr, entity, socket.TargetEntityUUID);
                DrawBoneCombo("Target Joint##Socket", socket.BoneName, skel);
                ImGui::DragFloat3("Joint Offset Pos", glm::value_ptr(socket.LocalPosition), 0.01f);
                glm::vec3 rotDeg = glm::degrees(glm::eulerAngles(socket.LocalRotation));
                if (ImGui::DragFloat3("Joint Offset Rot", glm::value_ptr(rotDeg), 0.5f)) socket.LocalRotation = glm::quat(glm::radians(rotDeg));
                ImGui::DragFloat3("Joint Offset Scale", glm::value_ptr(socket.LocalScale), 0.01f, 0.001f, 100.0f);
                ImGui::DragFloat3("Attach Offset Pos", glm::value_ptr(socket.AttachmentOffsetPosition), 0.01f);
                if (!socket.BindingDiagnostic.empty()) ImGui::TextColored(EditorTheme::StopRed, "%s", socket.BindingDiagnostic.c_str());
            }, true);
        }

        void DrawFootIKInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<FootIKComponent>("FootIKComponent", entity, [&](FootIKComponent& ik) {
                ImGui::Checkbox("Enabled##FootIK", &ik.Enabled);
                ImGui::SameLine();
                ImGui::Checkbox("Solver Active##FootIK", &ik.Config.Enabled);
                const auto skel = ResolveSkeletonForEntity(ctx.ScenePtr, entity, 0);
                DrawBoneCombo("Pelvis Joint##FootIK", ik.Config.PelvisBoneName, skel);
                ImGui::DragFloat("Max Step Down", &ik.Config.MaxPelvisStepDown, 0.01f, 0.0f, 2.0f);
                ImGui::DragFloat("Max Step Up", &ik.Config.MaxPelvisStepUp, 0.01f, 0.0f, 1.0f);
                ImGui::DragFloat("Pelvis Smooth Speed", &ik.Config.PelvisSmoothSpeed, 0.5f, 0.0f, 60.0f);
                ImGui::DragFloat("Foot Smooth Speed", &ik.Config.FootSmoothSpeed, 0.5f, 0.0f, 60.0f);
                ImGui::DragFloat("Max Reach Ratio", &ik.Config.MaxReachRatio, 0.002f, 0.5f, 1.0f);
                if (ImGui::Button("+ Add Foot Chain##FootIK")) {
                    TwoBoneIKChainConfig chain;
                    chain.Id = GenerateAnimationId();
                    chain.Label = "Foot_" + std::to_string(ik.Config.Feet.size());
                    ik.Config.Feet.push_back(std::move(chain));
                }
                int removeIdx = -1;
                for (size_t i = 0; i < ik.Config.Feet.size(); ++i) {
                    auto& chain = ik.Config.Feet[i];
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::TreeNode((chain.Label + "##ChainHdr").c_str())) {
                        DrawBoneCombo("Hip Joint", chain.HipBoneName, skel);
                        DrawBoneCombo("Knee Joint", chain.KneeBoneName, skel);
                        DrawBoneCombo("Ankle Joint", chain.AnkleBoneName, skel);
                        ImGui::DragFloat3("Pole Offset", glm::value_ptr(chain.PoleOffsetLocal), 0.05f);
                        ImGui::DragFloat("Foot Sole Height", &chain.FootSoleHeight, 0.005f, 0.0f, 0.5f);
                        ImGui::SliderFloat("Weight", &chain.Weight, 0.0f, 1.0f);
                        if (ImGui::SmallButton("Remove Chain")) removeIdx = static_cast<int>(i);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (removeIdx >= 0) ik.Config.Feet.erase(ik.Config.Feet.begin() + removeIdx);
                if (!ik.Diagnostic.empty()) ImGui::TextColored(EditorTheme::StopRed, "%s", ik.Diagnostic.c_str());
            }, true);
        }

        void DrawLocomotionWarpingInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<LocomotionWarpingComponent>("LocomotionWarpingComponent", entity, [&](LocomotionWarpingComponent& lw) {
                ImGui::Checkbox("Enabled##Loco", &lw.Enabled);
                ImGui::SameLine();
                ImGui::Checkbox("Solver Active##Loco", &lw.Config.Enabled);
                const auto skel = ResolveSkeletonForEntity(ctx.ScenePtr, entity, 0);
                DrawBoneCombo("Pelvis Joint##Loco", lw.Config.PelvisBoneName, skel);
                DrawBoneCombo("Spine Root Joint##Loco", lw.Config.SpineRootBoneName, skel);
                ImGui::DragFloat("Reference Clip Speed", &lw.Config.ReferenceClipSpeed, 0.05f, 0.05f, 20.0f);
                ImGui::DragFloat("Min Stride Scale", &lw.Config.MinStrideScale, 0.02f, 0.05f, 2.0f);
                ImGui::DragFloat("Max Stride Scale", &lw.Config.MaxStrideScale, 0.05f, 0.25f, 5.0f);
                ImGui::SliderFloat("Stride Weight", &lw.Config.StrideWeight, 0.0f, 1.0f);
                ImGui::SliderFloat("Orientation Weight", &lw.Config.OrientationWeight, 0.0f, 1.0f);
                ImGui::DragFloat("Max Orient Warp (rad)", &lw.Config.MaxOrientationWarpRadians, 0.02f, 0.0f, 3.14f);
                ImGui::Checkbox("Enable Foot Locking", &lw.Config.EnableFootLocking);
                if (lw.Config.EnableFootLocking) {
                    ImGui::DragFloat("Lock Curve Threshold", &lw.Config.LockCurveThreshold, 0.02f, 0.0f, 1.0f);
                }

                size_t lockedCount = 0;
                for (const auto& fs : lw.RuntimeState.FootStates) {
                    if (fs.Anchored && fs.LockWeight > 1e-3f) ++lockedCount;
                }
                ImGui::TextDisabled("Live: Stride=%.2f Yaw=%.2f rad LockedFeet=%zu",
                                    lw.RuntimeState.SmoothedStrideScale,
                                    lw.RuntimeState.SmoothedOrientationYaw,
                                    lockedCount);

                if (ImGui::Button("+ Add Warping Foot##Loco")) {
                    LocomotionFootConfig fc;
                    fc.Label = "Foot_" + std::to_string(lw.Config.Feet.size());
                    lw.Config.Feet.push_back(std::move(fc));
                }
                int removeIdx = -1;
                for (size_t i = 0; i < lw.Config.Feet.size(); ++i) {
                    auto& f = lw.Config.Feet[i];
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::TreeNode((f.Label + "##LocoFootHdr").c_str())) {
                        DrawBoneCombo("Hip Joint", f.HipBoneName, skel);
                        DrawBoneCombo("Knee Joint", f.KneeBoneName, skel);
                        DrawBoneCombo("Ankle Joint", f.AnkleBoneName, skel);
                        char curveBuf[128]{};
                        std::strncpy(curveBuf, f.LockCurveName.c_str(), sizeof(curveBuf) - 1);
                        if (ImGui::InputText("Lock Curve Name", curveBuf, sizeof(curveBuf))) {
                            f.LockCurveName = curveBuf;
                        }
                        ImGui::SliderFloat("Weight", &f.Weight, 0.0f, 1.0f);
                        if (ImGui::SmallButton("Remove Foot")) removeIdx = static_cast<int>(i);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (removeIdx >= 0) lw.Config.Feet.erase(lw.Config.Feet.begin() + removeIdx);
                if (!lw.Diagnostic.empty()) ImGui::TextColored(EditorTheme::StopRed, "%s", lw.Diagnostic.c_str());
            }, true);
        }

    } // namespace

    void RegisterBuiltinCustomInspectors_Gameplay() {
        auto& reg = ComponentInspectorRegistry::Get();

        CustomInspectorEntry ss; ss.DrawCardFn = DrawScriptStackInspector;
        reg.Register("ScriptStackComponent", std::move(ss));

        CustomInspectorEntry vfx; vfx.DrawCardFn = DrawVFXInspector;
        reg.Register("VFXComponent", std::move(vfx));

        CustomInspectorEntry cvfx; cvfx.DrawCardFn = DrawCharacterVFXInspector;
        reg.Register("CharacterVFXComponent", std::move(cvfx));

        CustomInspectorEntry ui; ui.DrawCardFn = DrawUICanvasInspector;
        reg.Register("UICanvasComponent", std::move(ui));

        CustomInspectorEntry skm; skm.DrawCardFn = DrawSkeletalMeshInspector;
        reg.Register("SkeletalMeshComponent", std::move(skm));

        CustomInspectorEntry anim; anim.DrawCardFn = DrawAnimatorInspector;
        reg.Register("AnimatorComponent", std::move(anim));

        CustomInspectorEntry sock; sock.DrawCardFn = DrawBoneSocketInspector;
        reg.Register("BoneSocketComponent", std::move(sock));

        CustomInspectorEntry fik; fik.DrawCardFn = DrawFootIKInspector;
        reg.Register("FootIKComponent", std::move(fik));

        CustomInspectorEntry loco; loco.DrawCardFn = DrawLocomotionWarpingInspector;
        reg.Register("LocomotionWarpingComponent", std::move(loco));

        CustomInspectorEntry sim;
        sim.OnEditedFn = [](const InspectorDrawContext& ctx, void*) {
            if (ctx.ScenePtr && ctx.SelectedEntity) {
                ctx.ScenePtr->GetRegistry().patch<SimulationPolicyComponent>(static_cast<entt::entity>(ctx.SelectedEntity));
            }
        };
        reg.Register("SimulationPolicyComponent", std::move(sim));

        CustomInspectorEntry pc;
        pc.PostReflectedDrawFn = [](const InspectorDrawContext& ctx, void* compPtr) {
            const auto& pcc = *static_cast<const PlayerControllerComponent*>(compPtr);
            if (static_cast<u64>(pcc.PossessedPawnUUID) != 0 && ctx.ScenePtr && ImGui::SmallButton("Clear Possessed Pawn##Pawn")) {
                ctx.ScenePtr->UnpossessPawn(ctx.SelectedEntity);
            }
        };
        reg.Register("PlayerControllerComponent", std::move(pc));
    }

} // namespace Kite
