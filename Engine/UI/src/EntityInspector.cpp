#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneJointBridge.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalProjectionHelper.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/PrimitiveMesh.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Texture2D.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/Path.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneRenderBridge.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Window.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/AudioClip.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/CharacterVFX.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/UIVectorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <fstream>
#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/type_ptr.hpp>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <functional>

namespace Kite {

    static bool ContainsIgnoreCase(const std::string& str, const std::string& query) {
        if (query.empty()) return true;
        auto it = std::search(
            str.begin(), str.end(),
            query.begin(), query.end(),
            [](char ch1, char ch2) { return std::tolower(ch1) == std::tolower(ch2); }
        );
        return it != str.end();
    }



    static std::vector<std::string> DiscoverCanvasAssets() {
        std::vector<std::string> result;
        const auto assetRoot = FileSystem::GetAssetDirectory();
        if (assetRoot.empty() || !std::filesystem::exists(assetRoot)) return result;
        std::unordered_set<std::string> seen;
        try {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(assetRoot)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".kiteasset") continue;
                if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path())) != AssetKind::Canvas) continue;
                std::string rel;
                if (!FileSystem::MakeAssetReference(entry.path(), rel)) {
                    rel = PathToUtf8(entry.path().lexically_normal());
                }
                if (seen.insert(rel).second) {
                    result.push_back(std::move(rel));
                }
            }
        } catch (...) {}
        std::sort(result.begin(), result.end());
        return result;
    }

    template<typename T, typename UIFunction>
    static void DrawComponent(
        const std::string& name,
        Entity entity,
        UIFunction uiFunction,
        bool canRemove = true,
        std::function<void(T&)> onRemove = nullptr,
        bool canReset = false,
        std::function<void(T&)> onReset = nullptr
    ) {
        if (!entity.HasComponent<T>()) {
            return;
        }

        auto& component = entity.GetComponent<T>();

        bool contextClicked = false;
        const bool open = EditorWidgets::BeginComponentCard(
            name.c_str(),
            name,
            /*defaultOpen=*/true,
            [&](ImDrawList* dl, ImVec2 iconPos, float iconSize) {
                UIIcons::DrawComponentVectorIcon(dl, iconPos, iconSize, name);
            },
            &contextClicked);

        const std::string settingsPopupId = "ComponentSettings##" + name;
        if (contextClicked) {
            ImGui::OpenPopup(settingsPopupId.c_str());
        }

        bool removeComponent = false;
        if (ImGui::BeginPopup(settingsPopupId.c_str())) {
            if (canReset) {
                if (ImGui::MenuItem("Reset")) {
                    if (onReset) onReset(component);
                    else component = T{};
                }
            } else {
                ImGui::BeginDisabled();
                ImGui::MenuItem("Reset");
                ImGui::EndDisabled();
            }
            ImGui::Separator();
            if (canRemove) {
                if (ImGui::MenuItem("Remove Component")) {
                    removeComponent = true;
                }
            } else {
                ImGui::TextDisabled("Cannot remove required component");
            }
            ImGui::EndPopup();
        }

        if (open) {
            uiFunction(component);
            EditorWidgets::EndComponentCard();
        }

        if (removeComponent) {
            if (onRemove) {
                onRemove(component);
            }
            entity.RemoveComponent<T>();
        }
    }

    bool SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(const DecalVolumeComponent& decal,
                                                              std::string* outMessage,
                                                              std::string* outCode,
                                                              DecalMaterialEligibility* outEligibility) {
        auto finish = [&](bool ok, const std::string& code, const std::string& msg, const DecalMaterialEligibility& elig) {
            if (outCode) *outCode = code;
            if (outMessage) *outMessage = msg;
            if (outEligibility) *outEligibility = elig;
            return ok;
        };

        DecalMaterialEligibility emptyElig{};
        if (decal.MaterialPath.empty() && static_cast<u64>(decal.MaterialHandle) == 0) {
            return finish(false, "DECAL_MAT_MISSING",
                "No decal material assigned; decal falls back to base surface.", emptyElig);
        }

        std::filesystem::path resolvedPath;
        if (!decal.MaterialPath.empty()) {
            resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(decal.MaterialPath));
        }
        if ((resolvedPath.empty() || !FileSystem::Exists(resolvedPath)) && static_cast<u64>(decal.MaterialHandle) != 0) {
            const auto byUuid = AssetManager::GetAssetPath(decal.MaterialHandle);
            if (!byUuid.empty()) {
                resolvedPath = FileSystem::ResolveAssetPath(byUuid);
            }
        }
        if (resolvedPath.empty() || !FileSystem::Exists(resolvedPath)) {
            const std::string refLabel = !decal.MaterialPath.empty()
                ? decal.MaterialPath
                : ("UUID:" + std::to_string(static_cast<u64>(decal.MaterialHandle)));
            return finish(false, "DECAL_MAT_MISSING",
                "Material asset missing: " + refLabel, emptyElig);
        }

        const std::string sourceText = FileSystem::ReadTextFile(resolvedPath);
        if (sourceText.empty()) {
            return finish(false, "DECAL_MAT_INVALID",
                "Failed to read decal material source: " + PathToUtf8(resolvedPath), emptyElig);
        }

        DecalMaterialEligibility eligibility{};
        MaterialGraphDiagnostic mgDiag{};
        if (!MaterialGraphHLSL::ValidateDecalMaterialEligibility(sourceText, eligibility, &mgDiag) || !eligibility.Eligible) {
            const std::string code = !eligibility.DiagnosticCode.empty()
                ? eligibility.DiagnosticCode
                : (!mgDiag.Code.empty() ? mgDiag.Code : "DECAL_MAT_INELIGIBLE");
            const std::string reason = !eligibility.Reason.empty()
                ? eligibility.Reason
                : (!mgDiag.Message.empty() ? mgDiag.Message : "Material is not eligible for projected decals.");
            return finish(false, code, reason, eligibility);
        }

        std::string summary = eligibility.Extracted.IsGraph ? "Eligible (MaterialGraph)" : "Eligible (Flat PBR)";
        summary += " | Maps: ";
        bool anyMap = false;
        auto addMap = [&](bool present, const char* label) {
            if (!present) return;
            if (anyMap) summary += "+";
            summary += label;
            anyMap = true;
        };
        addMap(!eligibility.Extracted.AlbedoTexturePath.empty(), "Albedo");
        addMap(!eligibility.Extracted.NormalTexturePath.empty(), "Normal");
        addMap(!eligibility.Extracted.RoughnessTexturePath.empty(), "Rough");
        addMap(!eligibility.Extracted.MetallicTexturePath.empty(), "Metal");
        if (!anyMap) summary += "ConstantsOnly";
        return finish(true, "", summary, eligibility);
    }


    void SceneHierarchyPanel::DrawComponents(Entity entity) {
        if (!entity || !m_Scene || !m_Scene->GetRegistry().valid((entt::entity)entity)) {
            if (m_InspectorWidgetTxOpen && m_OnCommitSceneTransaction) {
                m_OnCommitSceneTransaction(false);
                m_InspectorWidgetTxOpen = false;
            }
            return;
        }

        if (m_InspectorWidgetTxOpen && m_InspectorWidgetEntityUUID != entity.GetUUID()) {
            if (m_OnCommitSceneTransaction) m_OnCommitSceneTransaction(false);
            m_InspectorWidgetTxOpen = false;
        }

        if (!m_InspectorWidgetTxOpen && m_OnBeginSceneTransaction) {
            const bool interacting = ImGui::IsMouseClicked(0) ||
                                     ImGui::IsMouseDown(0) ||
                                     ImGui::IsMouseReleased(0) ||
                                     ImGui::IsAnyItemActive() ||
                                     ImGui::GetIO().WantTextInput;
            if (interacting) {
                Entity txScope = entity.HasComponent<PrefabInstanceComponent>() ? Entity{} : entity;
                m_OnBeginSceneTransaction(
                    "Inspector Edit",
                    "Inspector|" + std::to_string(static_cast<u64>(entity.GetUUID())),
                    txScope);
                m_InspectorWidgetTxOpen = true;
                m_InspectorWidgetEntityUUID = entity.GetUUID();
            }
        }

        // UE5 Details Entity Header Banner (Entity Icon + Editable Name + Type Badge + UUID)
        if (entity.HasComponent<TagComponent>()) {
            auto& tag = entity.GetComponent<TagComponent>().Tag;
            char buffer[256];
            std::memset(buffer, 0, sizeof(buffer));
            std::strncpy(buffer, tag.c_str(), sizeof(buffer) - 1);

            const char* entityKind = "Actor";
            ImVec4 kindColor = EditorTheme::AccentBlue;
            if (entity.HasComponent<CameraComponent>()) { entityKind = "Camera"; kindColor = EditorTheme::CatShader; }
            else if (entity.HasComponent<DirectionalLightComponent>() || entity.HasComponent<PointLightComponent>() ||
                     entity.HasComponent<SpotLightComponent>() || entity.HasComponent<RectLightComponent>()) { entityKind = "Light"; kindColor = EditorTheme::CatAnimation; }
            else if (entity.HasComponent<DecalVolumeComponent>()) { entityKind = "Decal"; kindColor = EditorTheme::CatVFX; }
            else if (entity.HasComponent<ReflectionProbeComponent>() || entity.HasComponent<PlanarReflectionComponent>()) { entityKind = "Reflection"; kindColor = EditorTheme::CatMesh; }
            else if (entity.HasComponent<UICanvasComponent>()) { entityKind = "UI Canvas"; kindColor = EditorTheme::CatUI; }
            else if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) { entityKind = "VFX"; kindColor = EditorTheme::CatVFX; }
            else if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) { entityKind = "Audio"; kindColor = EditorTheme::CatAudio; }
            else if (entity.HasComponent<SkeletalMeshComponent>() || entity.HasComponent<AnimatorComponent>()) { entityKind = "Skeletal Mesh"; kindColor = EditorTheme::CatAnimation; }
            else if (entity.HasComponent<MeshInstance3D>()) { entityKind = "Static Mesh"; kindColor = EditorTheme::CatMesh; }
            else if (entity.HasComponent<RigidBody3D>() || entity.HasComponent<CollisionShape3D>()) { entityKind = "Physics"; kindColor = EditorTheme::CatMaterial; }

            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::BgElevated);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
            ImGui::BeginChild("##EntityHeaderBanner", ImVec2(0.0f, 84.0f), true, ImGuiWindowFlags_NoScrollbar);
            {
                bool enabledSelf = entity.IsEnabledSelf();
                if (ImGui::Checkbox("##EnabledSelf", &enabledSelf)) {
                    entity.SetEnabled(enabledSelf);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Active in Hierarchy");

                ImGui::SameLine(0.0f, 6.0f);
                const ImVec2 iconPos = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(22.0f, 22.0f));
                UIIcons::DrawEntityVectorIcon(ImGui::GetWindowDrawList(), iconPos, 20.0f, entity);

                ImGui::SameLine(0.0f, 6.0f);
                ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 86.0f));
                ImFont* bold = ImGuiLayer::GetBoldFont();
                if (bold) ImGui::PushFont(bold);
                if (ImGui::InputText("##Tag", buffer, sizeof(buffer))) {
                    tag = std::string(buffer);
                }
                if (bold) ImGui::PopFont();

                ImGui::SameLine(0.0f, 6.0f);
                EditorWidgets::CategoryBadge(entityKind, kindColor, false);

                bool visibleSelf = entity.IsVisibleSelf();
                if (ImGui::Checkbox("Visible", &visibleSelf)) {
                    entity.SetVisible(visibleSelf);
                }
                ImGui::SameLine();
                bool hiddenInGame = entity.IsHiddenInGame();
                if (ImGui::Checkbox("HiddenInGame", &hiddenInGame)) {
                    entity.SetHiddenInGame(hiddenInGame);
                }
                ImGui::SameLine();
                bool editorOnly = entity.IsEditorOnly();
                if (ImGui::Checkbox("EditorOnly", &editorOnly)) {
                    entity.SetEditorOnly(editorOnly);
                }

                const u8 currentLayer = entity.GetLayer();
                const std::string layerLabelStr = m_LayerNames[currentLayer].empty()
                    ? ("Layer " + std::to_string(currentLayer))
                    : m_LayerNames[currentLayer];
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                if (ImGui::BeginCombo("##ActorLayer", layerLabelStr.c_str())) {
                    for (u8 i = 0; i <= LayerComponent::MaxLayerIndex; ++i) {
                        const std::string itemText = std::to_string(i) + ": " +
                            (m_LayerNames[i].empty() ? ("Layer " + std::to_string(i)) : m_LayerNames[i]);
                        const bool isSelected = (currentLayer == i);
                        if (ImGui::Selectable(itemText.c_str(), isSelected)) {
                            entity.SetLayer(i);
                        }
                        if (isSelected) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }

                if (entity.HasComponent<IDComponent>()) {
                    const uint64_t uuid = static_cast<uint64_t>(entity.GetComponent<IDComponent>().ID);
                    ImGui::TextColored(EditorTheme::TextMuted, "Entity ID: %llu", static_cast<unsigned long long>(uuid));
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            {
                char tagInputBuf[128] = "";
                std::string pendingRemoveTag;
                if (entity.HasComponent<GameplayTagComponent>()) {
                    const auto& gtc = entity.GetComponent<GameplayTagComponent>();
                    if (!gtc.Tags.empty()) {
                        ImGui::TextColored(EditorTheme::TextMuted, "Tags:");
                        for (size_t ti = 0; ti < gtc.Tags.size(); ++ti) {
                            ImGui::SameLine();
                            ImGui::PushID(static_cast<int>(ti));
                            const std::string btnLabel = gtc.Tags[ti] + " x";
                            if (ImGui::SmallButton(btnLabel.c_str())) {
                                pendingRemoveTag = gtc.Tags[ti];
                            }
                            ImGui::PopID();
                        }
                    }
                }
                if (!pendingRemoveTag.empty()) {
                    entity.RemoveGameplayTag(pendingRemoveTag);
                }
                ImGui::SetNextItemWidth(140.0f);
                const bool enterPressed = ImGui::InputTextWithHint("##AddGameplayTagInput", "Add gameplay tag...",
                    tagInputBuf, sizeof(tagInputBuf), ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                if (enterPressed || ImGui::SmallButton("+ Tag")) {
                    std::string trimmedTag(tagInputBuf);
                    const size_t f = trimmedTag.find_first_not_of(" \t\r\n");
                    const size_t l = trimmedTag.find_last_not_of(" \t\r\n");
                    if (f != std::string::npos) {
                        entity.AddGameplayTag(trimmedTag.substr(f, l - f + 1));
                    }
                }
            }

            if (entity.HasComponent<HierarchyComponent>()) {
                auto& hc = entity.GetComponent<HierarchyComponent>();
                if (hc.Parent != entt::null && m_Scene->GetRegistry().valid(hc.Parent)) {
                    Entity parentEntity{ hc.Parent, m_Scene };
                    std::string parentTag = parentEntity.HasComponent<TagComponent>() ? parentEntity.GetComponent<TagComponent>().Tag : "Parent";
                    ImGui::TextColored(EditorTheme::InfoBlue, KITE_ICON_ARROW_UP " Parent: %s", parentTag.c_str());
                    ImGui::SameLine();
                    ImGui::Checkbox("Inherit Transform", &hc.InheritTransform);
                    ImGui::SameLine();
                    ImGui::Checkbox("Inherit Scale", &hc.InheritScale);
                }
                if (!hc.Children.empty()) {
                    ImGui::TextColored(EditorTheme::PlayGreen, KITE_ICON_CHEVRON_DOWN " Children: %zu attached", hc.Children.size());
                }
            }
            ImGui::Spacing();
        }

        // Prefab Instance Identity Banner, Variant Overrides & Repair UI
        if (entity.HasComponent<PrefabInstanceComponent>()) {
            auto& pic = entity.GetComponent<PrefabInstanceComponent>();
            Entity instanceRoot = PrefabComposer::FindPrefabInstanceRoot(entity);

            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.2f, 1.0f));
            ImGui::Text(pic.IsRoot ? "[Prefab Instance]" : "[Prefab Member]");
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", std::filesystem::path(pic.SourceAssetPath).filename().string().c_str());

            std::filesystem::path sourceResolvedPath;
            if (static_cast<u64>(pic.SourceUUID) != 0) {
                sourceResolvedPath = AssetManager::GetAssetPath(pic.SourceUUID);
            }
            if (sourceResolvedPath.empty() && !pic.SourceAssetPath.empty()) {
                sourceResolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(pic.SourceAssetPath));
            }
            if (m_OnOpenPrefabStudioCallback && !sourceResolvedPath.empty() && FileSystem::Exists(sourceResolvedPath)) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Open Studio##Prefab")) {
                    m_OnOpenPrefabStudioCallback(sourceResolvedPath);
                }
            }

            PrefabInstanceComponent liveDelta;
            const bool hasDelta = instanceRoot && PrefabComposer::ComputeInstanceDelta(instanceRoot, liveDelta, m_PhysicsScene);
            const size_t totalDeltas = hasDelta
                ? (liveDelta.PropertyOverrides.size() + liveDelta.ComponentOverrides.size() + liveDelta.RemovedNodeUUIDs.size())
                : 0u;
            if (hasDelta) {
                ImGui::TextDisabled("Overrides: %zu prop(s), %zu comp(s), %zu removed",
                    liveDelta.PropertyOverrides.size(),
                    liveDelta.ComponentOverrides.size(),
                    liveDelta.RemovedNodeUUIDs.size());
            }

            if (instanceRoot) {
                if (totalDeltas > 0) {
                    if (ImGui::SmallButton("Apply to Base##Prefab")) {
                        PrefabComposer::ApplyOverridesToBase(instanceRoot, m_PhysicsScene);
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Revert All##Prefab")) {
                        PrefabComposer::RevertAllOverrides(instanceRoot, m_PhysicsScene, nullptr, true);
                    }
                    ImGui::SameLine();
                }
                if (ImGui::SmallButton("Unpack##Prefab")) {
                    PrefabComposer::UnpackPrefab(instanceRoot, true);
                }
            } else if (ImGui::SmallButton("Unpack")) {
                entity.RemoveComponent<PrefabInstanceComponent>();
            }

            // Selected entity's instance overrides + per-item revert
            if (hasDelta && entity.HasComponent<PrefabInstanceComponent>()) {
                const UUID nodeUUID = entity.GetComponent<PrefabInstanceComponent>().InstanceNodeUUID;
                size_t nodeOverrideCount = 0;
                for (const auto& co : liveDelta.ComponentOverrides) {
                    if (co.TargetNodeUUID == nodeUUID) ++nodeOverrideCount;
                }
                for (const auto& po : liveDelta.PropertyOverrides) {
                    if (po.TargetNodeUUID == nodeUUID) ++nodeOverrideCount;
                }
                if (nodeOverrideCount > 0) {
                    std::string header = "Instance Overrides (" + std::to_string(nodeOverrideCount) + ")###NodeInstOvs";
                    if (ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                        for (size_t i = 0; i < liveDelta.ComponentOverrides.size(); ++i) {
                            const auto& co = liveDelta.ComponentOverrides[i];
                            if (co.TargetNodeUUID != nodeUUID) continue;
                            ImGui::PushID(static_cast<int>(i));
                            ImGui::Text("[%s] %s", co.Added ? "Added" : "Removed", co.ComponentName.c_str());
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Revert##InstComp")) {
                                PrefabComposer::RevertComponent(entity, co.ComponentName, m_PhysicsScene);
                                ImGui::PopID();
                                break;
                            }
                            ImGui::PopID();
                        }
                        for (size_t i = 0; i < liveDelta.PropertyOverrides.size(); ++i) {
                            const auto& po = liveDelta.PropertyOverrides[i];
                            if (po.TargetNodeUUID != nodeUUID) continue;
                            ImGui::PushID(static_cast<int>(10000 + i));
                            const std::string valStr = CodecYaml::FormatPropertyValue(po.Value);
                            ImGui::TextWrapped("%s.%s = %s", po.ComponentName.c_str(), po.PropertyPath.c_str(), valStr.c_str());
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Revert##InstProp")) {
                                PrefabComposer::RevertProperty(entity, po.ComponentName, po.PropertyPath, m_PhysicsScene);
                                ImGui::PopID();
                                break;
                            }
                            ImGui::PopID();
                        }
                    }
                }
            }

            // Unresolved overrides repair UI on instance root
            if (instanceRoot && instanceRoot.HasComponent<PrefabInstanceComponent>()) {
                const auto& uos = instanceRoot.GetComponent<PrefabInstanceComponent>().UnresolvedOverrides;
                if (!uos.empty()) {
                    std::string unresLabel = "Unresolved Overrides (" + std::to_string(uos.size()) + ")###InstUnres";
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.25f, 1.0f));
                    const bool openUnres = ImGui::CollapsingHeader(unresLabel.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
                    ImGui::PopStyleColor();
                    if (openUnres) {
                        if (ImGui::SmallButton("Clear All Unresolved##Prefab")) {
                            PrefabComposer::ClearAllUnresolvedOverrides(instanceRoot);
                        }
                        for (size_t i = 0; i < uos.size(); ++i) {
                            const auto& uo = uos[i];
                            ImGui::PushID(static_cast<int>(20000 + i));
                            ImGui::BulletText("Node %llu | %s.%s | %s",
                                static_cast<unsigned long long>(static_cast<u64>(uo.TargetNodeUUID)),
                                uo.ComponentName.c_str(),
                                uo.PropertyPath.c_str(),
                                uo.Reason.c_str());
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Clear##InstUnresItem")) {
                                PrefabComposer::ClearUnresolvedOverride(instanceRoot, i);
                                ImGui::PopID();
                                break;
                            }
                            ImGui::PopID();
                        }
                    }
                }
            }

            if (entity.HasComponent<SkeletalMeshComponent>() || entity.HasComponent<AnimatorComponent>()) {
                const size_t slotOvCount = entity.HasComponent<SkeletalMeshComponent>()
                    ? entity.GetComponent<SkeletalMeshComponent>().MaterialOverrides.size() : 0u;
                size_t paramOvCount = 0u;
                bool isUnique = false;
                if (entity.HasComponent<AnimatorComponent>()) {
                    const auto& ac = entity.GetComponent<AnimatorComponent>();
                    paramOvCount = ac.FloatOverrides.size() + ac.IntOverrides.size() + ac.BoolOverrides.size();
                    isUnique = ac.IsUnique;
                }
                ImGui::TextDisabled("Anim Overrides: %zu slot(s), %zu param(s) | Controller: %s",
                    slotOvCount, paramOvCount, isUnique ? "Unique" : "Shared");
                if (ImGui::SmallButton("Rebind Anim##Prefab")) {
                    auto* skm = entity.HasComponent<SkeletalMeshComponent>() ? &entity.GetComponent<SkeletalMeshComponent>() : nullptr;
                    auto* ac = entity.HasComponent<AnimatorComponent>() ? &entity.GetComponent<AnimatorComponent>() : nullptr;
                    ResolveAnimationBinding(skm, ac, pic.SourceAssetPath);
                }
                if (slotOvCount > 0 || paramOvCount > 0) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Reset Anim Overrides##Prefab")) {
                        if (entity.HasComponent<SkeletalMeshComponent>()) {
                            entity.GetComponent<SkeletalMeshComponent>().MaterialOverrides.clear();
                        }
                        if (entity.HasComponent<AnimatorComponent>()) {
                            auto& ac = entity.GetComponent<AnimatorComponent>();
                            ac.FloatOverrides.clear();
                            ac.IntOverrides.clear();
                            ac.BoolOverrides.clear();
                            ac.AnimatorInstance.reset();
                        }
                        auto* skm = entity.HasComponent<SkeletalMeshComponent>() ? &entity.GetComponent<SkeletalMeshComponent>() : nullptr;
                        auto* ac = entity.HasComponent<AnimatorComponent>() ? &entity.GetComponent<AnimatorComponent>() : nullptr;
                        ResolveAnimationBinding(skm, ac, pic.SourceAssetPath);
                    }
                }
            }
            ImGui::Separator();
        }

        // Transform Component (Required - cannot be removed)
        DrawComponent<TransformComponent>("Transform", entity, [&](TransformComponent& tc) {
            glm::vec3 translation = tc.Translation;
            glm::vec3 rotationDegrees = glm::degrees(glm::eulerAngles(tc.Rotation));
            glm::vec3 scale = tc.Scale;

            ImGuiStorage* storage = ImGui::GetStateStorage();
            const ImGuiID lockId = ImGui::GetID("##TransformScaleLock");
            bool scaleLocked = storage->GetBool(lockId, false);

            bool changed = false;
            bool scaleChanged = false;
            if (EditorWidgets::BeginPropertyGrid("TransformGrid", 0.28f)) {
                EditorWidgets::PropertyRow("Location", "Local position (meters)");
                bool resetPos = false;
                if (EditorWidgets::DrawVec3Control("Pos", &translation.x, 0.0f, 0.05f, false, nullptr, &resetPos)) {
                    tc.Translation = translation;
                    changed = true;
                }

                EditorWidgets::PropertyRow("Rotation", "Local Euler rotation (degrees)");
                bool resetRot = false;
                if (EditorWidgets::DrawVec3Control("Rot", &rotationDegrees.x, 0.0f, 0.5f, false, nullptr, &resetRot)) {
                    tc.Rotation = glm::quat(glm::radians(rotationDegrees));
                    changed = true;
                }

                EditorWidgets::PropertyRow("Scale", "Local non-uniform or proportional scale");
                bool resetScale = false;
                if (EditorWidgets::DrawVec3Control("Scl", &scale.x, 1.0f, 0.02f, true, &scaleLocked, &resetScale)) {
                    tc.Scale = scale;
                    changed = true;
                    scaleChanged = true;
                }
                storage->SetBool(lockId, scaleLocked);

                EditorWidgets::EndPropertyGrid();
            }

            if (changed) {
                entity.RecomputeWorldTransform();
            }

            // If rigid body attached and user modified transform, sync to physics engine (using world transform)
            if (changed && m_PhysicsScene && m_Scene) {
                auto syncPhysicsBody = [&](Entity e) {
                    if (e.HasComponent<RigidBody3D>()) {
                        if (scaleChanged) {
                            ScenePhysicsBridge::RebuildBodyForEntity(*m_Scene, static_cast<entt::entity>(e), m_PhysicsScene);
                        } else {
                            ScenePhysicsBridge::SyncBodyTransformFromECS(*m_Scene, static_cast<entt::entity>(e), m_PhysicsScene);
                        }
                    }
                };
                syncPhysicsBody(entity);
                entity.ForEachChild(syncPhysicsBody, true);
            }
        }, /*canRemove=*/ false);

        // MeshInstance3D Component
        DrawComponent<MeshInstance3D>("MeshInstance3D", entity, [&](MeshInstance3D& mc) {
            // 3D Model Asset Assignment via Drag & Drop
            ImGui::Text("Model Asset:");
            ImGui::SameLine();
            std::string assetDisplayName = mc.AssetPath.empty()
                ? "[ Built-in Primitive (Drop .obj here) ]"
                : std::filesystem::path(mc.AssetPath).filename().string();

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.24f, 0.32f, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.35f, 0.48f, 1.0f));
            ImGui::Button(assetDisplayName.c_str(), ImVec2(-1.0f, 26.0f));
            ImGui::PopStyleColor(2);

            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    std::filesystem::path p(pathStr);
                    std::string ext = p.extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                    if (ext == ".kitemesh" || ext == ".kite" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
                        mc.AssetPath = p.string();
                        if (ext == ".kitemesh" || ext == ".kite") {
                            auto loaded = AssetSerializer::LoadMesh(p);
                            if (loaded.Success) {
                                mc.VAO = CreateVertexArrayFromMeshSource(loaded.SourceData);
                                mc.PatternMode = loaded.SourceData.PatternMode;
                                mc.TileScale = loaded.SourceData.TileScale;
                                mc.Color1 = loaded.SourceData.ColorPrimary;
                                mc.Color2 = loaded.SourceData.ColorSecondary;
                            }
                        } else if (ext == ".obj") {
                            std::filesystem::path kitePath = p.parent_path() / (p.stem().string() + ".kitemesh");
                            if (!std::filesystem::exists(kitePath)) {
                                AssetSerializer::ConvertOBJToKite(p, kitePath);
                            }
                            auto loaded = AssetSerializer::LoadMesh(kitePath);
                            if (loaded.Success) {
                                mc.VAO = CreateVertexArrayFromMeshSource(loaded.SourceData);
                                mc.PatternMode = loaded.SourceData.PatternMode;
                                mc.TileScale = loaded.SourceData.TileScale;
                                mc.Color1 = loaded.SourceData.ColorPrimary;
                                mc.Color2 = loaded.SourceData.ColorSecondary;
                                mc.AssetPath = kitePath.string();
                            } else {
                                auto loadedVao = PrimitiveMesh::LoadOBJ(p.string());
                                if (loadedVao) mc.VAO = loadedVao;
                            }
                        }
                        KITE_INFO("Assigned 3D model '{0}' to Entity '{1}'", p.filename().string(), entity.GetComponent<TagComponent>().Tag);
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Drag & Drop a 3D model (.obj) from Content Browser here to assign");
            }

            const char* patternNames[] = { "0: World XZ Caro (Floor)", "1: Local 3D Caro (Box/Cyl)", "2: Spherical Caro (Sphere)", "3: Solid Color (PBR Surface)" };
            int currentPattern = mc.PatternMode;
            if (ImGui::Combo("Pattern Mode", &currentPattern, patternNames, IM_ARRAYSIZE(patternNames))) {
                mc.PatternMode = currentPattern;
            }

            ImGui::DragFloat("Tile Scale", &mc.TileScale, 0.2f, 0.1f, 64.0f, "%.1f");

            ImGui::TextDisabled("Quick Palettes:");
            ImGui::SameLine();
            if (ImGui::SmallButton("Titanium Silver")) {
                mc.Color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f);
                mc.Color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f);
                mc.TileScale = 8.0f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Slate Graphite")) {
                mc.Color1 = glm::vec4(0.35f, 0.38f, 0.42f, 1.0f);
                mc.Color2 = glm::vec4(0.20f, 0.22f, 0.26f, 1.0f);
                mc.TileScale = 8.0f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Arctic Navy")) {
                mc.Color1 = glm::vec4(0.22f, 0.28f, 0.38f, 1.0f);
                mc.Color2 = glm::vec4(0.14f, 0.18f, 0.25f, 1.0f);
                mc.TileScale = 8.0f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Ceramic White")) {
                mc.Color1 = glm::vec4(0.92f, 0.92f, 0.94f, 1.0f);
                mc.Color2 = glm::vec4(0.80f, 0.82f, 0.85f, 1.0f);
                mc.TileScale = 8.0f;
            }

            ImGui::ColorEdit4("Color Primary", glm::value_ptr(mc.Color1));
            ImGui::ColorEdit4("Color Secondary", glm::value_ptr(mc.Color2));

            ImGui::Checkbox("Receive Decals##Mesh", &mc.ReceiveDecals);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Controls whether projected DBuffer decals render onto this mesh instance.");
            }
            if (mc.ReceiveDecals) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                ImGui::InputScalar("Receiver Mask (Hex)##MeshDecalMask", ImGuiDataType_U32,
                    &mc.DecalReceiverMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("Bitmask matched against DecalVolumeComponent::LayerMask (default FFFFFFFF).");
                }
            }

            if (entity.HasComponent<HierarchyComponent>() && !entity.GetComponent<HierarchyComponent>().Children.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.42f, 0.65f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.52f, 0.78f, 1.0f));
                if (ImGui::Button("Apply Material & Scale to All Child Parts", ImVec2(-1.0f, 26.0f))) {
                    auto children = entity.GetComponent<HierarchyComponent>().Children;
                    for (auto childId : children) {
                        if (m_Scene->GetRegistry().valid(childId) && m_Scene->GetRegistry().all_of<MeshInstance3D>(childId)) {
                            auto& childMc = m_Scene->GetRegistry().get<MeshInstance3D>(childId);
                            childMc.Color1 = mc.Color1;
                            childMc.Color2 = mc.Color2;
                            childMc.TileScale = mc.TileScale;
                            childMc.PatternMode = mc.PatternMode;
                        }
                    }
                }
                ImGui::PopStyleColor(2);
            }
        }, /*canRemove=*/ true);

        if (!entity.HasComponent<MeshInstance3D>()) {
            // Drop target when entity has no MeshInstance3D
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.18f, 0.24f, 0.65f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.30f, 0.42f, 0.90f));
            ImGui::Button("+ Drop 3D model (.obj) here to add Mesh", ImVec2(-1.0f, 28.0f));
            ImGui::PopStyleColor(2);

            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    std::filesystem::path p(pathStr);
                    std::string ext = p.extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                    if (ext == ".kite" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
                        int patternMode = 1;
                        float tileScale = 8.0f;
                        glm::vec4 color1(0.85f, 0.88f, 0.92f, 1.0f);
                        glm::vec4 color2(0.65f, 0.70f, 0.76f, 1.0f);
                        std::shared_ptr<VertexArray> loadedVao;

                        if (ext == ".kitemesh" || ext == ".kite") {
                            auto loaded = AssetSerializer::LoadMesh(p);
                            if (loaded.Success) {
                                loadedVao = CreateVertexArrayFromMeshSource(loaded.SourceData);
                                patternMode = loaded.SourceData.PatternMode;
                                tileScale = loaded.SourceData.TileScale;
                                color1 = loaded.SourceData.ColorPrimary;
                                color2 = loaded.SourceData.ColorSecondary;
                            }
                        } else if (ext == ".obj") {
                            std::filesystem::path kitePath = p.parent_path() / (p.stem().string() + ".kitemesh");
                            if (!std::filesystem::exists(kitePath)) {
                                AssetSerializer::ConvertOBJToKite(p, kitePath);
                            }
                            auto loaded = AssetSerializer::LoadMesh(kitePath);
                            if (loaded.Success) {
                                loadedVao = CreateVertexArrayFromMeshSource(loaded.SourceData);
                                patternMode = loaded.SourceData.PatternMode;
                                tileScale = loaded.SourceData.TileScale;
                                color1 = loaded.SourceData.ColorPrimary;
                                color2 = loaded.SourceData.ColorSecondary;
                                p = kitePath;
                            } else {
                                loadedVao = PrimitiveMesh::LoadOBJ(p.string());
                            }
                        }

                        if (!loadedVao) loadedVao = m_CubeMesh;
                        entity.AddComponent<MeshInstance3D>(
                            loadedVao, p.string(), patternMode, tileScale,
                            color1, color2
                        );
                        KITE_INFO("Added MeshInstance3D with 3D model '{0}' to Entity '{1}'", p.filename().string(), entity.GetComponent<TagComponent>().Tag);
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::Spacing();
        }

        // Material Component (PBR Textures & Parameters / Material Graph Overrides)
        DrawComponent<MaterialComponent>("PBR Material", entity, [&](MaterialComponent& mat) {
            // 0. Material Asset Slot (Flyweight Handle & Drag-Drop)
            ImGui::Text("Material Asset:");
            ImGui::SameLine();
            if (mat.HasAsset()) {
                std::string matName;
                if (mat.MaterialAsset && !mat.MaterialAsset->GetName().empty()) {
                    matName = mat.MaterialAsset->GetName();
                } else if (!mat.AssetPath.empty()) {
                    matName = PathToUtf8(PathFromUtf8(mat.AssetPath).stem());
                }
                if (matName.empty()) matName = mat.UseMaterialGraph ? "MaterialGraph" : "Material";

                std::string prefix = mat.UseMaterialGraph ? "[Graph] " : "";
                std::string idSuffix = mat.MaterialHandle != 0
                    ? (" [#" + std::to_string((uint64_t)mat.MaterialHandle).substr(0, 8) + "...]")
                    : std::string{};
                std::string label = prefix + matName + idSuffix;
                ImVec4 btnCol = mat.UseMaterialGraph
                    ? ImVec4(0.14f, 0.52f, 0.45f, 0.90f)
                    : ImVec4(0.20f, 0.40f, 0.65f, 0.85f);
                ImGui::PushStyleColor(ImGuiCol_Button, btnCol);
                ImGui::Button(label.c_str(), ImVec2(ImGui::GetContentRegionAvail().x - 65.0f, 24.0f));
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    if (mat.UseMaterialGraph) {
                        ImGui::SetTooltip("Shared Material Graph: %s\nPath: %s\nUUID: %llu\n(Graph nodes live in the asset; overrides below are per-entity)",
                            matName.c_str(), mat.AssetPath.c_str(), (unsigned long long)mat.MaterialHandle);
                    } else {
                        ImGui::SetTooltip("Shared Material Asset: %s\nUUID: %llu\n(Edits synchronize across all entities sharing this asset)",
                            matName.c_str(), (unsigned long long)mat.MaterialHandle);
                    }
                }
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.20f, 0.24f, 0.85f));
                ImGui::Button("None (Local Instance)", ImVec2(ImGui::GetContentRegionAvail().x - 65.0f, 24.0f));
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Local Material: values are stored directly on this entity.\nDrag an .kiteasset Material or Material Graph here to bind a shared asset.");
                }
            }

            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    std::filesystem::path droppedPath = PathFromUtf8(pathStr ? pathStr : "");
                    std::string ext = PathToUtf8(droppedPath.extension());
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(droppedPath)) == AssetKind::Material) {
                        ApplyMaterialAssetToComponent(droppedPath, mat);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::SameLine();
            if (mat.HasAsset()) {
                if (ImGui::Button("Unlink", ImVec2(60.0f, 24.0f))) {
                    mat.MakeUnique();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Make Unique: detach from shared asset and create independent instance");
                }
            } else {
                ImGui::BeginDisabled();
                ImGui::Button("Inline", ImVec2(60.0f, 24.0f));
                ImGui::EndDisabled();
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (mat.UseMaterialGraph) {
                std::filesystem::path resolvedGraphPath;
                if (!mat.AssetPath.empty()) {
                    resolvedGraphPath = FileSystem::ResolveAssetPath(PathFromUtf8(mat.AssetPath));
                } else if (mat.MaterialHandle != 0) {
                    const auto byUuid = AssetManager::GetAssetPath(mat.MaterialHandle);
                    if (!byUuid.empty()) resolvedGraphPath = FileSystem::ResolveAssetPath(byUuid);
                }

                const std::string canonicalKey = resolvedGraphPath.empty()
                    ? std::string{}
                    : PathToUtf8(resolvedGraphPath.lexically_normal());
                const FileSystem::FileStatResult currentStat = canonicalKey.empty()
                    ? FileSystem::FileStatResult{}
                    : FileSystem::StatFile(resolvedGraphPath);

                const bool statChanged =
                    m_EntityGraphCache.CanonicalPath != canonicalKey ||
                    m_EntityGraphCache.Stat.Exists != currentStat.Exists ||
                    m_EntityGraphCache.Stat.IsRegularFile != currentStat.IsRegularFile ||
                    m_EntityGraphCache.Stat.Size != currentStat.Size ||
                    m_EntityGraphCache.Stat.LastWriteTicks != currentStat.LastWriteTicks ||
                    m_EntityGraphCache.Stat.WriteRevision != currentStat.WriteRevision;

                if (statChanged) {
                    m_EntityGraphCache.CanonicalPath = canonicalKey;
                    m_EntityGraphCache.Stat = currentStat;
                    m_EntityGraphCache.Document = MaterialGraphDocument();
                    m_EntityGraphCache.Loaded = false;
                    m_EntityGraphCache.Error.clear();

                    if (canonicalKey.empty() || !currentStat.Exists) {
                        m_EntityGraphCache.Error = "Material Graph asset file missing: " + mat.AssetPath;
                    } else if (MaterialGraphSession::InspectMaterialAssetFile(resolvedGraphPath) != MaterialAssetFormat::Graph) {
                        m_EntityGraphCache.Error = "Referenced asset is not a type: \"Graph\" Material asset.";
                    } else {
                        MaterialGraphDiagnostic diag;
                        if (MaterialGraph::Load(resolvedGraphPath, m_EntityGraphCache.Document, &diag)) {
                            m_EntityGraphCache.Loaded = true;
                        } else {
                            m_EntityGraphCache.Error = diag.Code.empty() ? "Failed to load Material Graph." : (diag.Code + ": " + diag.Message);
                        }
                    }
                }

                ImGui::TextColored(ImVec4(0.22f, 0.80f, 0.68f, 1.0f), "[MATERIAL GRAPH]");
                if (m_EntityGraphCache.Loaded) {
                    const auto& doc = m_EntityGraphCache.Document;
                    ImGui::SameLine();
                    ImGui::TextDisabled("| %s | %s", doc.ShadingModel.c_str(), doc.SurfaceType.c_str());

                    if (!resolvedGraphPath.empty() && ImGui::Button("Open in Material Studio Tab", ImVec2(-1.0f, 24.0f))) {
                        if (m_OnOpenMaterialGraphCallback) {
                            m_OnOpenMaterialGraphCallback(resolvedGraphPath);
                        }
                    }

                    // Validate overrides against graph parameter schema
                    std::vector<std::string> invalidOverrides;
                    for (const auto& [name, val] : mat.GraphInstance.Overrides) {
                        const auto found = std::find_if(doc.Parameters.begin(), doc.Parameters.end(),
                            [&](const MaterialGraphParameter& p) { return p.Name == name; });
                        if (found == doc.Parameters.end() ||
                            found->Default.Type != val.Type ||
                            val.Components.size() != static_cast<size_t>(val.Type) + 1u ||
                            std::any_of(val.Components.begin(), val.Components.end(), [](float v) { return !std::isfinite(v); })) {
                            invalidOverrides.push_back(name);
                        }
                    }

                    if (!invalidOverrides.empty()) {
                        ImGui::Spacing();
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.35f, 1.0f));
                        ImGui::TextWrapped("Invalid/stale parameter overrides (%zu): will fail runtime resolve until repaired or removed.",
                                           invalidOverrides.size());
                        ImGui::PopStyleColor();
                        for (const auto& badName : invalidOverrides) {
                            ImGui::PushID(badName.c_str());
                            ImGui::BulletText("%s", badName.c_str());
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Remove")) {
                                mat.GraphInstance.Overrides.erase(badName);
                            }
                            ImGui::PopID();
                        }
                        if (ImGui::SmallButton("Prune All Invalid Overrides")) {
                            for (const auto& badName : invalidOverrides) {
                                mat.GraphInstance.Overrides.erase(badName);
                            }
                        }
                    }

                    ImGui::Spacing();
                    if (ImGui::CollapsingHeader("Material Graph Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
                        if (!mat.GraphInstance.Overrides.empty()) {
                            if (ImGui::SmallButton("Reset All to Graph Defaults")) {
                                mat.ResetGraphOverridesToDefault();
                            }
                            ImGui::Spacing();
                        }

                        if (doc.Parameters.empty()) {
                            ImGui::TextDisabled("No exposed parameters on this Material Graph.");
                        } else {
                            for (const auto& param : doc.Parameters) {
                                ImGui::PushID(param.Name.c_str());
                                const size_t expectedCount = static_cast<size_t>(param.Default.Type) + 1u;
                                const auto ovIt = mat.GraphInstance.Overrides.find(param.Name);
                                const bool hasValidOverride =
                                    ovIt != mat.GraphInstance.Overrides.end() &&
                                    ovIt->second.Type == param.Default.Type &&
                                    ovIt->second.Components.size() == expectedCount;

                                MaterialValue current = hasValidOverride ? ovIt->second : param.Default;
                                current.Components.resize(expectedCount, 0.0f);

                                ImGui::AlignTextToFramePadding();
                                if (hasValidOverride) {
                                    ImGui::TextColored(ImVec4(0.32f, 0.88f, 0.78f, 1.0f), "%s", param.Name.c_str());
                                } else {
                                    ImGui::TextUnformatted(param.Name.c_str());
                                }
                                if (ImGui::IsItemHovered()) {
                                    ImGui::SetTooltip(hasValidOverride
                                        ? "Per-entity override active (click Reset to restore graph default)"
                                        : "Using graph default value");
                                }

                                const float resetBtnW = 54.0f;
                                const float colorBtnW = (param.Default.Type == MaterialValueType::Float3 || param.Default.Type == MaterialValueType::Float4) ? 26.0f : 0.0f;
                                float dragW = ImGui::GetContentRegionAvail().x - resetBtnW - colorBtnW - ImGui::GetStyle().ItemSpacing.x * (colorBtnW > 0.0f ? 2.0f : 1.0f);
                                dragW = std::max(dragW, 80.0f);

                                bool edited = false;
                                ImGui::SetNextItemWidth(dragW);
                                switch (param.Default.Type) {
                                    case MaterialValueType::Float:
                                        edited |= ImGui::DragFloat("##Value", &current.Components[0], 0.01f);
                                        break;
                                    case MaterialValueType::Float2:
                                        edited |= ImGui::DragFloat2("##Value", current.Components.data(), 0.01f);
                                        break;
                                    case MaterialValueType::Float3: {
                                        edited |= ImGui::DragFloat3("##Value", current.Components.data(), 0.01f);
                                        ImGui::SameLine();
                                        edited |= ImGui::ColorEdit3("##Swatch", current.Components.data(),
                                            ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                                        break;
                                    }
                                    case MaterialValueType::Float4: {
                                        edited |= ImGui::DragFloat4("##Value", current.Components.data(), 0.01f);
                                        ImGui::SameLine();
                                        edited |= ImGui::ColorEdit4("##Swatch", current.Components.data(),
                                            ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                                        break;
                                    }
                                }
                                if (edited) {
                                    current.Type = param.Default.Type;
                                    mat.GraphInstance.Overrides[param.Name] = current;
                                }

                                ImGui::SameLine();
                                if (!hasValidOverride) ImGui::BeginDisabled();
                                if (ImGui::Button("Reset", ImVec2(resetBtnW, 0.0f))) {
                                    mat.GraphInstance.Overrides.erase(param.Name);
                                }
                                if (!hasValidOverride) ImGui::EndDisabled();

                                ImGui::PopID();
                            }
                        }
                    }
                } else {
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.35f, 1.0f), "%s",
                        m_EntityGraphCache.Error.empty() ? "Material Graph unavailable." : m_EntityGraphCache.Error.c_str());
                }

                if (!mat.CustomShaderDiagnostic.empty()) {
                    ImGui::Spacing();
                    ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.30f, 1.0f), "Runtime Diagnostic:");
                    ImGui::TextWrapped("%s", mat.CustomShaderDiagnostic.c_str());
                }
                return;
            }

            // 1. Material Classification & Summary Badges (Flat / Inline Material)
            bool isMetal = (mat.Metallic >= 0.8f);
            const char* typeBadge = isMetal ? "Conductor (Metallic)" : "Dielectric (Non-Metal)";
            ImVec4 typeColor = isMetal ? ImVec4(0.95f, 0.75f, 0.35f, 1.0f) : ImVec4(0.40f, 0.70f, 1.0f, 1.0f);

            const char* finishBadge = (mat.Roughness < 0.15f) ? "Mirror / Clearcoat" :
                                      (mat.Roughness < 0.40f) ? "Satin / Gloss" :
                                      (mat.Roughness < 0.70f) ? "Semi-Rough" : "Rough / Diffuse";

            const char* surfBadge = (mat.SurfaceType == Kite::SurfaceType::Opaque) ? "Opaque" :
                                    (mat.SurfaceType == Kite::SurfaceType::Cutout) ? "Cutout" :
                                    (mat.SurfaceType == Kite::SurfaceType::Transparent) ? "Transparent" : "Additive";

            ImGui::TextColored(typeColor, "[%s]", typeBadge);
            ImGui::SameLine();
            ImGui::TextDisabled("| %s", finishBadge);
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.2f, 0.8f, 0.6f, 1.0f), "| %s", surfBadge);
            if (mat.EmissionIntensity > 0.0f) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.2f, 1.0f), "| Luminous (%.1f)", mat.EmissionIntensity);
            }
            ImGui::Spacing();

            if (ImGui::CollapsingHeader("Advanced (Legacy Custom HLSL)",
                                        mat.UseCustomShader ? ImGuiTreeNodeFlags_DefaultOpen
                                                            : ImGuiTreeNodeFlags_None)) {
                std::string shaderName = mat.AssetPath.empty() ? "CustomShader" : std::filesystem::path(mat.AssetPath).stem().string();
                if (m_CustomShaderPicker.Draw("EntityMaterialShader", mat, shaderName, m_OnOpenHLSLStudioCallback)) {
                    if (mat.HasAsset()) mat.SyncToAsset();
                    mat.SyncToRHI();
                }
            }

            if (m_MaterialInspectorControls.Draw(mat, m_HasActiveRenderSettings ? &m_ActiveRenderSettings : nullptr)) {
                if (mat.HasAsset()) mat.SyncToAsset();
                mat.SyncToRHI();
            }
        }, /*canRemove=*/ true, /*onRemove=*/ nullptr, /*canReset=*/ true, [](MaterialComponent& mat) {
            mat.ResetToDefault();
            if (mat.HasAsset() && !mat.UseMaterialGraph) mat.SyncToAsset();
        });

        // Collision Shape 3D Component
        DrawComponent<CollisionShape3D>("CollisionShape3D", entity, [&](CollisionShape3D& cs) {
            bool shapeGeometryChanged = false;
            bool shapePropsChanged = false;

            const char* shapeTypeNames[] = { "Box", "Sphere", "Capsule", "Cylinder", "Cone", "Plane", "ConvexHull", "Mesh" };
            int currentShape = static_cast<int>(cs.ShapeType);
            if (ImGui::Combo("Shape Type", &currentShape, shapeTypeNames, IM_ARRAYSIZE(shapeTypeNames))) {
                cs.ShapeType = static_cast<CollisionShapeType>(currentShape);
                shapeGeometryChanged = true;
            }

            switch (cs.ShapeType) {
                case CollisionShapeType::Box:
                    if (ImGui::DragFloat3("Half Extents", glm::value_ptr(cs.HalfExtent), 0.05f, 0.005f, 1000.0f)) {
                        shapeGeometryChanged = true;
                    }
                    break;
                case CollisionShapeType::Sphere:
                    if (ImGui::DragFloat("Radius", &cs.Radius, 0.05f, 0.005f, 1000.0f)) {
                        shapeGeometryChanged = true;
                    }
                    break;
                case CollisionShapeType::Capsule: {
                    const char* axisNames[] = { "X Axis", "Y Axis", "Z Axis" };
                    int axisIdx = static_cast<int>(std::min<uint8_t>(cs.CapsuleAxis, 2u));
                    if (ImGui::Combo("Capsule Axis", &axisIdx, axisNames, IM_ARRAYSIZE(axisNames))) {
                        cs.CapsuleAxis = static_cast<uint8_t>(axisIdx);
                        shapeGeometryChanged = true;
                    }
                    if (ImGui::DragFloat("Half Height", &cs.HalfHeight, 0.05f, 0.005f, 1000.0f)) {
                        shapeGeometryChanged = true;
                    }
                    if (ImGui::DragFloat("Radius", &cs.Radius, 0.05f, 0.005f, 1000.0f)) {
                        shapeGeometryChanged = true;
                    }
                    break;
                }
                case CollisionShapeType::Cylinder:
                case CollisionShapeType::Cone:
                    if (ImGui::DragFloat("Half Height", &cs.HalfHeight, 0.05f, 0.005f, 1000.0f)) {
                        shapeGeometryChanged = true;
                    }
                    if (ImGui::DragFloat("Radius", &cs.Radius, 0.05f, 0.005f, 1000.0f)) {
                        shapeGeometryChanged = true;
                    }
                    break;
                case CollisionShapeType::Plane:
                    if (ImGui::DragFloat("Plane Half Extent", &cs.HalfExtent.x, 0.5f, 0.005f, 5000.0f)) {
                        cs.HalfExtent.z = cs.HalfExtent.x;
                        shapeGeometryChanged = true;
                    }
                    break;
                case CollisionShapeType::ConvexHull:
                case CollisionShapeType::Mesh: {
                    if (cs.ShapeType == CollisionShapeType::Mesh &&
                        entity.HasComponent<RigidBody3D>() &&
                        entity.GetComponent<RigidBody3D>().MotionType != BodyMotionType::Static) {
                        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f),
                            "[!] Static Mesh collider cannot be Dynamic/Kinematic.");
                    } else {
                        ImGui::TextDisabled("Uses active MeshInstance3D / CookedShapePath geometry");
                    }
                    char cookedBuf[512] = {};
                    std::snprintf(cookedBuf, sizeof(cookedBuf), "%s", cs.CookedShapePath.c_str());
                    if (ImGui::InputText("Cooked Shape", cookedBuf, sizeof(cookedBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                        cs.CookedShapePath = cookedBuf;
                        shapeGeometryChanged = true;
                    }
                    break;
                }
            }
            const entt::entity handle = static_cast<entt::entity>(entity);
            const bool canFitToMesh = (m_Scene != nullptr)
                ? EntityHasMeshSourceInHierarchy(*m_Scene, handle)
                : entity.HasComponent<MeshInstance3D>();
            auto runFitToMesh = [&]() -> bool {
                if (m_Scene) {
                    return FitColliderToEntityMeshBounds(*m_Scene, handle, cs);
                }
                if (entity.HasComponent<MeshInstance3D>()) {
                    if (auto src = ResolveMeshSourceCPU(entity.GetComponent<MeshInstance3D>())) {
                        return FitColliderToMeshSource(*src, cs);
                    }
                }
                return false;
            };
            if (cs.ShapeType != CollisionShapeType::ConvexHull &&
                cs.ShapeType != CollisionShapeType::Mesh &&
                cs.ShapeType != CollisionShapeType::Plane &&
                canFitToMesh) {
                if (ImGui::Checkbox("Auto Fit To Mesh", &cs.AutoFitToMesh)) {
                    if (cs.AutoFitToMesh) {
                        runFitToMesh();
                    }
                    shapeGeometryChanged = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Fit Collider to Mesh Bounds")) {
                    if (runFitToMesh()) {
                        shapeGeometryChanged = true;
                    }
                }
            }

            if (ImGui::DragFloat3("Offset", glm::value_ptr(cs.Offset), 0.05f)) {
                shapeGeometryChanged = true;
            }
            glm::vec3 colRotDeg = glm::degrees(glm::eulerAngles(cs.Rotation));
            if (ImGui::DragFloat3("Collider Rotation", glm::value_ptr(colRotDeg), 0.5f)) {
                cs.Rotation = glm::normalize(glm::quat(glm::radians(colRotDeg)));
                shapeGeometryChanged = true;
            }

            if (ImGui::SliderFloat("Friction", &cs.Friction, 0.0f, 2.0f, "%.2f")) {
                shapePropsChanged = true;
            }
            if (ImGui::SliderFloat("Restitution", &cs.Restitution, 0.0f, 1.0f, "%.2f")) {
                shapePropsChanged = true;
            }
            if (ImGui::DragFloat("Density (kg/m3)", &cs.Density, 10.0f, 1.0f, 50000.0f, "%.1f")) {
                shapePropsChanged = true;
            }
            {
                const char* combineNames[] = { "Average", "Min", "Max", "Multiply" };
                int fc = static_cast<int>(cs.FrictionCombine);
                if (ImGui::Combo("Friction Combine", &fc, combineNames, IM_ARRAYSIZE(combineNames))) {
                    cs.FrictionCombine = static_cast<PhysicsCombineMode>(fc);
                    shapePropsChanged = true;
                }
                int rc = static_cast<int>(cs.RestitutionCombine);
                if (ImGui::Combo("Restitution Combine", &rc, combineNames, IM_ARRAYSIZE(combineNames))) {
                    cs.RestitutionCombine = static_cast<PhysicsCombineMode>(rc);
                    shapePropsChanged = true;
                }
            }
            {
                char tagBuf[128] = {};
                std::snprintf(tagBuf, sizeof(tagBuf), "%s", cs.SurfaceTag.c_str());
                if (ImGui::InputText("Surface Tag", tagBuf, sizeof(tagBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    cs.SurfaceTag = tagBuf[0] ? std::string(tagBuf) : std::string("Default");
                    shapePropsChanged = true;
                }
                char matPathBuf[512] = {};
                std::snprintf(matPathBuf, sizeof(matPathBuf), "%s", cs.PhysicsMaterialPath.c_str());
                if (ImGui::InputText("Physics Material", matPathBuf, sizeof(matPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    cs.PhysicsMaterialPath = matPathBuf;
                    cs.PhysicsMaterialAsset = cs.PhysicsMaterialPath.empty()
                        ? UUID(0)
                        : AssetManager::GetAssetUUID(cs.PhysicsMaterialPath);
                    shapePropsChanged = true;
                }
            }
            if (ImGui::Checkbox("Is Trigger (Sensor)", &cs.IsTrigger)) {
                shapePropsChanged = true;
            }

            if (m_Scene && m_PhysicsScene) {
                const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>()
                    ? static_cast<entt::entity>(entity)
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(*m_Scene, static_cast<entt::entity>(entity));
                if (physicsTarget != entt::null) {
                    if (shapeGeometryChanged) {
                        ScenePhysicsBridge::RebuildBodyForEntity(*m_Scene, physicsTarget, m_PhysicsScene);
                    } else if (shapePropsChanged) {
                        ScenePhysicsBridge::SyncBodyProperties(*m_Scene, physicsTarget, m_PhysicsScene);
                    }
                }
            }
        }, /*canRemove=*/ true, [&](CollisionShape3D&) {
            if (m_Scene && m_PhysicsScene) {
                const entt::entity h = static_cast<entt::entity>(entity);
                const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>()
                    ? h
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(*m_Scene, h);
                if (physicsTarget == h) {
                    ScenePhysicsBridge::TeardownEntityPhysics(*m_Scene, h, m_PhysicsScene);
                } else if (physicsTarget != entt::null) {
                    ScenePhysicsBridge::RebuildBodyForEntity(*m_Scene, physicsTarget, m_PhysicsScene);
                }
            }
        });

        // Compound Collider 3D Component
        DrawComponent<CompoundCollider3D>("CompoundCollider3D", entity, [&](CompoundCollider3D& cc) {
            bool compoundChanged = false;
            if (ImGui::Checkbox("Allow Runtime Shape Mutation", &cc.AllowRuntimeShapeMutation)) {
                compoundChanged = true;
            }
            if (ImGui::Button("+ Add SubShape")) {
                cc.SubShapes.emplace_back();
                compoundChanged = true;
            }
            const char* shapeTypeNames[] = { "Box", "Sphere", "Capsule", "Cylinder", "Cone", "Plane", "ConvexHull", "Mesh" };
            int removeIndex = -1;
            for (size_t i = 0; i < cc.SubShapes.size(); ++i) {
                auto& sub = cc.SubShapes[i];
                ImGui::PushID(static_cast<int>(i));
                const std::string header = "SubShape #" + std::to_string(i) +
                    (sub.SubShapeTag.empty() ? std::string("") : (" [" + sub.SubShapeTag + "]"));
                if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    int currentType = static_cast<int>(sub.ShapeType);
                    if (ImGui::Combo("Type", &currentType, shapeTypeNames, IM_ARRAYSIZE(shapeTypeNames))) {
                        sub.ShapeType = static_cast<CollisionShapeType>(currentType);
                        compoundChanged = true;
                    }
                    if (sub.ShapeType == CollisionShapeType::Box) {
                        compoundChanged |= ImGui::DragFloat3("Half Extent", glm::value_ptr(sub.HalfExtent), 0.05f, 0.01f, 100.0f);
                    } else if (sub.ShapeType == CollisionShapeType::Sphere) {
                        compoundChanged |= ImGui::DragFloat("Radius", &sub.Radius, 0.05f, 0.01f, 100.0f);
                    } else if (sub.ShapeType == CollisionShapeType::Capsule ||
                               sub.ShapeType == CollisionShapeType::Cylinder ||
                               sub.ShapeType == CollisionShapeType::Cone) {
                        compoundChanged |= ImGui::DragFloat("Radius", &sub.Radius, 0.05f, 0.01f, 100.0f);
                        compoundChanged |= ImGui::DragFloat("Half Height", &sub.HalfHeight, 0.05f, 0.01f, 100.0f);
                        if (sub.ShapeType == CollisionShapeType::Capsule) {
                            const char* axisNames[] = { "X", "Y", "Z" };
                            int ax = static_cast<int>(sub.CapsuleAxis <= 2 ? sub.CapsuleAxis : 1);
                            if (ImGui::Combo("Capsule Axis", &ax, axisNames, IM_ARRAYSIZE(axisNames))) {
                                sub.CapsuleAxis = static_cast<uint8_t>(ax);
                                compoundChanged = true;
                            }
                        }
                    }
                    compoundChanged |= ImGui::DragFloat3("Offset", glm::value_ptr(sub.Offset), 0.05f);
                    glm::vec3 rotDeg = glm::degrees(glm::eulerAngles(sub.Rotation));
                    if (ImGui::DragFloat3("Rotation", glm::value_ptr(rotDeg), 0.5f)) {
                        sub.Rotation = glm::normalize(glm::quat(glm::radians(rotDeg)));
                        compoundChanged = true;
                    }
                    compoundChanged |= ImGui::SliderFloat("Friction", &sub.Friction, 0.0f, 2.0f, "%.2f");
                    compoundChanged |= ImGui::SliderFloat("Restitution", &sub.Restitution, 0.0f, 1.0f, "%.2f");
                    compoundChanged |= ImGui::DragFloat("Density (kg/m3)", &sub.Density, 10.0f, 1.0f, 50000.0f, "%.1f");
                    char surfaceBuf[128] = {};
                    std::snprintf(surfaceBuf, sizeof(surfaceBuf), "%s", sub.SurfaceTag.c_str());
                    if (ImGui::InputText("Surface Tag", surfaceBuf, sizeof(surfaceBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                        sub.SurfaceTag = surfaceBuf[0] ? std::string(surfaceBuf) : std::string("Default");
                        compoundChanged = true;
                    }
                    char tagBuf[128] = {};
                    std::snprintf(tagBuf, sizeof(tagBuf), "%s", sub.SubShapeTag.c_str());
                    if (ImGui::InputText("SubShape Tag", tagBuf, sizeof(tagBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                        sub.SubShapeTag = std::string(tagBuf);
                        compoundChanged = true;
                    }
                    compoundChanged |= ImGui::Checkbox("Is Trigger", &sub.IsTrigger);
                    if (ImGui::SmallButton("Remove SubShape")) {
                        removeIndex = static_cast<int>(i);
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (removeIndex >= 0 && static_cast<size_t>(removeIndex) < cc.SubShapes.size()) {
                cc.SubShapes.erase(cc.SubShapes.begin() + removeIndex);
                compoundChanged = true;
            }
            if (compoundChanged && m_Scene && m_PhysicsScene) {
                const entt::entity h = static_cast<entt::entity>(entity);
                const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>()
                    ? h
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(*m_Scene, h);
                if (physicsTarget != entt::null) {
                    ScenePhysicsBridge::RebuildBodyForEntity(*m_Scene, physicsTarget, m_PhysicsScene);
                }
            }
        }, /*canRemove=*/ true, [&](CompoundCollider3D&) {
            if (m_Scene && m_PhysicsScene) {
                const entt::entity h = static_cast<entt::entity>(entity);
                const entt::entity physicsTarget = entity.HasComponent<RigidBody3D>()
                    ? h
                    : ScenePhysicsBridge::FindOwningRigidBodyEntity(*m_Scene, h);
                if (physicsTarget != entt::null) {
                    ScenePhysicsBridge::RebuildBodyForEntity(*m_Scene, physicsTarget, m_PhysicsScene);
                }
            }
        });

        // Rigid Body 3D Component
        DrawComponent<RigidBody3D>("RigidBody3D", entity, [&](RigidBody3D& rb) {
            ImGui::Text("Body ID: %u", rb.RuntimeBodyID.GetIndexAndSequenceNumber());

            bool bodyPropsChanged = false;

            const char* motionNames[] = { "Static", "Kinematic", "Dynamic" };
            int currentMotion = static_cast<int>(rb.MotionType);
            if (ImGui::Combo("Motion Type", &currentMotion, motionNames, IM_ARRAYSIZE(motionNames))) {
                rb.MotionType = static_cast<BodyMotionType>(currentMotion);
                rb.IsDynamic = (rb.MotionType == BodyMotionType::Dynamic);
                bodyPropsChanged = true;
            }

            const char* ccdNames[] = { "Discrete", "LinearCast (CCD)" };
            int currentCCD = static_cast<int>(rb.CollisionDetection);
            if (ImGui::Combo("Collision Detection", &currentCCD, ccdNames, IM_ARRAYSIZE(ccdNames))) {
                rb.CollisionDetection = (currentCCD == 1) ? CollisionDetectionMode::LinearCast : CollisionDetectionMode::Discrete;
                bodyPropsChanged = true;
            }

            if (ImGui::Checkbox("Allow Sleeping", &rb.AllowSleeping)) {
                bodyPropsChanged = true;
            }
            if (ImGui::Checkbox("Auto Mass From Density", &rb.AutoMassFromDensity)) {
                bodyPropsChanged = true;
            }
            ImGui::BeginDisabled(rb.AutoMassFromDensity);
            if (ImGui::DragFloat("Mass (kg)", &rb.Mass, 1.0f, 0.001f, 100000.0f, "%.2f")) {
                bodyPropsChanged = true;
            }
            ImGui::EndDisabled();
            if (ImGui::DragFloat3("Center Of Mass Offset", &rb.CenterOfMassOffset.x, 0.01f, -100.0f, 100.0f, "%.3f")) {
                bodyPropsChanged = true;
            }
            if (ImGui::DragFloat("Linear Damping", &rb.LinearDamping, 0.01f, 0.0f, 10.0f, "%.2f")) {
                bodyPropsChanged = true;
            }
            if (ImGui::DragFloat("Angular Damping", &rb.AngularDamping, 0.01f, 0.0f, 10.0f, "%.2f")) {
                bodyPropsChanged = true;
            }
            if (ImGui::DragFloat("Gravity Scale", &rb.GravityFactor, 0.05f, -10.0f, 10.0f, "%.2f")) {
                bodyPropsChanged = true;
            }
            if (ImGui::DragFloat("Max Linear Velocity", &rb.MaxLinearVelocity, 1.0f, 0.0f, 10000.0f, "%.1f")) {
                bodyPropsChanged = true;
            }
            if (ImGui::DragFloat("Max Angular Velocity", &rb.MaxAngularVelocity, 0.5f, 0.0f, 1000.0f, "%.2f")) {
                bodyPropsChanged = true;
            }

            if (ImGui::TreeNodeEx("Constraints (Allowed DOFs)", ImGuiTreeNodeFlags_DefaultOpen)) {
                auto drawFreezeBit = [&](const char* label, uint8_t bitFlag) {
                    bool frozen = (rb.AllowedDOFs & bitFlag) == 0;
                    if (ImGui::Checkbox(label, &frozen)) {
                        if (frozen) rb.AllowedDOFs = static_cast<uint8_t>(rb.AllowedDOFs & ~bitFlag);
                        else rb.AllowedDOFs = static_cast<uint8_t>(rb.AllowedDOFs | bitFlag);
                        bodyPropsChanged = true;
                    }
                };
                ImGui::TextUnformatted("Freeze Position:");
                ImGui::SameLine(); drawFreezeBit("X##PosX", PhysicsDOFFlags::DOF_TranslationX);
                ImGui::SameLine(); drawFreezeBit("Y##PosY", PhysicsDOFFlags::DOF_TranslationY);
                ImGui::SameLine(); drawFreezeBit("Z##PosZ", PhysicsDOFFlags::DOF_TranslationZ);
                ImGui::TextUnformatted("Freeze Rotation:");
                ImGui::SameLine(); drawFreezeBit("X##RotX", PhysicsDOFFlags::DOF_RotationX);
                ImGui::SameLine(); drawFreezeBit("Y##RotY", PhysicsDOFFlags::DOF_RotationY);
                ImGui::SameLine(); drawFreezeBit("Z##RotZ", PhysicsDOFFlags::DOF_RotationZ);
                ImGui::TreePop();
            }

            // Warning if RigidBody3D has no collider shapes on self or descendants
            const bool hasColliderShapes = m_Scene
                ? ScenePhysicsBridge::HasAnyColliderShape(*m_Scene, static_cast<entt::entity>(entity))
                : (entity.HasComponent<CollisionShape3D>() || entity.HasComponent<CompoundCollider3D>());
            if (!hasColliderShapes) {
                ImGui::Spacing();
                ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "[!] No CollisionShape3D attached.");
                if (ImGui::Button("+ Add CollisionShape3D")) {
                    entity.AddComponent<CollisionShape3D>();
                    if (m_Scene && m_PhysicsScene) {
                        ScenePhysicsBridge::RebuildBodyForEntity(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
                    }
                }
            } else if (bodyPropsChanged && m_Scene && m_PhysicsScene) {
                ScenePhysicsBridge::SyncBodyProperties(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
            }

            if (m_PhysicsScene && !rb.RuntimeBodyID.IsInvalid() && m_PhysicsScene->IsBodyAlive(rb.RuntimeBodyID)) {
                const bool isActive = m_PhysicsScene->IsActive(rb.RuntimeBodyID);
                ImGui::Text("State: ");
                ImGui::SameLine();
                if (isActive) {
                    ImGui::TextColored(ImVec4(0.2f, 0.9f, 0.3f, 1.0f), "ACTIVE");
                } else {
                    ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "SLEEPING");
                }

                if (rb.MotionType == BodyMotionType::Dynamic) {
                    if (ImGui::Button("Wake Up")) {
                        m_PhysicsScene->ActivateBody(rb.RuntimeBodyID);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Put to Sleep")) {
                        m_PhysicsScene->DeactivateBody(rb.RuntimeBodyID);
                    }

                    const glm::vec3 vel = m_PhysicsScene->GetLinearVelocity(rb.RuntimeBodyID);
                    ImGui::Text("Velocity: (%.2f, %.2f, %.2f) m/s", vel.x, vel.y, vel.z);
                    ImGui::Text("Linear Speed: %.2f m/s", glm::length(vel));

                    if (ImGui::Button("Zero Velocity")) {
                        m_PhysicsScene->SetLinearVelocity(rb.RuntimeBodyID, glm::vec3(0.0f));
                    }
                }
            }
        }, /*canRemove=*/ true, [&](RigidBody3D&) {
            if (m_Scene && m_PhysicsScene) {
                ScenePhysicsBridge::TeardownEntityPhysics(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
            }
        });

        auto drawJointCommon = [&](const char* idTag, JointCommonSettings& j) {
            ImGui::PushID(idTag);
            uint64_t connId = static_cast<uint64_t>(j.ConnectedEntityUUID);
            if (ImGui::InputScalar("Connected Entity UUID", ImGuiDataType_U64, &connId)) {
                j.ConnectedEntityUUID = UUID(connId);
            }
            if (m_Scene) {
                std::string previewLabel = "World (0)";
                if (static_cast<uint64_t>(j.ConnectedEntityUUID) != 0) {
                    const Entity target = m_Scene->GetEntityByUUID(j.ConnectedEntityUUID);
                    previewLabel = target ? (target.GetName() + " (" + std::to_string(static_cast<uint64_t>(j.ConnectedEntityUUID)) + ")")
                                          : ("Missing (" + std::to_string(static_cast<uint64_t>(j.ConnectedEntityUUID)) + ")");
                }
                if (ImGui::BeginCombo("Connected Body", previewLabel.c_str())) {
                    if (ImGui::Selectable("World (0)", static_cast<uint64_t>(j.ConnectedEntityUUID) == 0)) {
                        j.ConnectedEntityUUID = UUID(0);
                    }
                    auto view = m_Scene->GetRegistry().view<RigidBody3D, TagComponent, IDComponent>();
                    for (auto candidate : view) {
                        if (candidate == static_cast<entt::entity>(entity)) continue;
                        const UUID cid = view.get<IDComponent>(candidate).ID;
                        const std::string& cname = view.get<TagComponent>(candidate).Tag;
                        const std::string label = cname + "##" + std::to_string(static_cast<uint64_t>(cid));
                        if (ImGui::Selectable(label.c_str(), j.ConnectedEntityUUID == cid)) {
                            j.ConnectedEntityUUID = cid;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
            ImGui::Checkbox("Auto Configure Anchor B", &j.AutoConfigureConnectedAnchor);
            ImGui::DragFloat3("Local Anchor A", &j.LocalAnchorA.x, 0.01f);
            ImGui::BeginDisabled(j.AutoConfigureConnectedAnchor);
            ImGui::DragFloat3("Local Anchor B", &j.LocalAnchorB.x, 0.01f);
            ImGui::EndDisabled();
            ImGui::Checkbox("Collide Connected", &j.CollideConnected);
            ImGui::DragFloat("Break Force (0 = Inf)", &j.BreakForce, 1.0f, 0.0f, 1000000.0f, "%.1f");
            ImGui::DragFloat("Break Torque (0 = Inf)", &j.BreakTorque, 1.0f, 0.0f, 1000000.0f, "%.1f");
            if (j.Broken) {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Status: BROKEN");
            } else if (j.RuntimeHandle.IsValid()) {
                ImGui::Text("Status: ACTIVE (#%u)", j.RuntimeHandle.Index);
            }
            ImGui::PopID();
        };

        auto teardownJointOnRemove = [&](entt::id_type typeHash) {
            if (m_Scene && m_PhysicsScene) {
                SceneJointBridge::TeardownJointComponent(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene, typeHash);
            }
        };

        DrawComponent<FixedJoint3D>("FixedJoint3D", entity, [&](FixedJoint3D& j) {
            drawJointCommon("Fixed", j);
            ImGui::DragFloat3("Local Axis A", &j.LocalAxisA.x, 0.01f);
            ImGui::DragFloat3("Local Axis B", &j.LocalAxisB.x, 0.01f);
        }, /*canRemove=*/ true, [&](FixedJoint3D&) {
            teardownJointOnRemove(entt::type_hash<FixedJoint3D>::value());
        });
        DrawComponent<HingeJoint3D>("HingeJoint3D", entity, [&](HingeJoint3D& j) {
            drawJointCommon("Hinge", j);
            ImGui::DragFloat3("Local Axis A", &j.LocalAxisA.x, 0.01f);
            ImGui::DragFloat3("Local Axis B", &j.LocalAxisB.x, 0.01f);
            ImGui::DragFloat3("Local Normal A", &j.LocalNormalA.x, 0.01f);
            ImGui::DragFloat3("Local Normal B", &j.LocalNormalB.x, 0.01f);
            ImGui::Checkbox("Use Limits", &j.UseLimits);
            ImGui::BeginDisabled(!j.UseLimits);
            ImGui::DragFloat("Limits Min (deg)", &j.LimitsMinDeg, 1.0f, -180.0f, 0.0f);
            ImGui::DragFloat("Limits Max (deg)", &j.LimitsMaxDeg, 1.0f, 0.0f, 180.0f);
            ImGui::EndDisabled();
            ImGui::DragFloat("Max Friction Torque", &j.MaxFrictionTorque, 0.1f, 0.0f, 10000.0f);
            const char* motorModes[] = { "Off", "Velocity", "Position" };
            int mode = static_cast<int>(j.MotorMode);
            if (ImGui::Combo("Motor Mode", &mode, motorModes, IM_ARRAYSIZE(motorModes))) {
                j.MotorMode = static_cast<JointMotorMode>(mode);
            }
            if (j.MotorMode == JointMotorMode::Velocity) {
                ImGui::DragFloat("Target Velocity (deg/s)", &j.TargetVelocityDegPerSec, 1.0f);
            } else if (j.MotorMode == JointMotorMode::Position) {
                ImGui::DragFloat("Target Angle (deg)", &j.TargetAngleDeg, 1.0f, -180.0f, 180.0f);
                ImGui::DragFloat("Spring Frequency", &j.SpringFrequency, 0.1f, 0.0f, 100.0f);
                ImGui::DragFloat("Spring Damping", &j.SpringDamping, 0.05f, 0.0f, 10.0f);
            }
            ImGui::DragFloat("Max Motor Torque", &j.MaxMotorTorque, 1.0f, 0.0f, 1000000.0f);
        }, /*canRemove=*/ true, [&](HingeJoint3D&) {
            teardownJointOnRemove(entt::type_hash<HingeJoint3D>::value());
        });
        DrawComponent<SliderJoint3D>("SliderJoint3D", entity, [&](SliderJoint3D& j) {
            drawJointCommon("Slider", j);
            ImGui::DragFloat3("Local Axis A", &j.LocalAxisA.x, 0.01f);
            ImGui::DragFloat3("Local Axis B", &j.LocalAxisB.x, 0.01f);
            ImGui::DragFloat3("Local Normal A", &j.LocalNormalA.x, 0.01f);
            ImGui::DragFloat3("Local Normal B", &j.LocalNormalB.x, 0.01f);
            ImGui::Checkbox("Use Limits", &j.UseLimits);
            ImGui::BeginDisabled(!j.UseLimits);
            ImGui::DragFloat("Limits Min (m)", &j.LimitsMin, 0.05f, -1000.0f, 0.0f);
            ImGui::DragFloat("Limits Max (m)", &j.LimitsMax, 0.05f, 0.0f, 1000.0f);
            ImGui::EndDisabled();
            ImGui::DragFloat("Max Friction Force", &j.MaxFrictionForce, 0.1f, 0.0f, 10000.0f);
            ImGui::Checkbox("Motor Enabled", &j.MotorEnabled);
            ImGui::BeginDisabled(!j.MotorEnabled);
            ImGui::Checkbox("Position Mode", &j.MotorPositionMode);
            if (j.MotorPositionMode) {
                ImGui::DragFloat("Target Position (m)", &j.TargetPosition, 0.05f);
                ImGui::DragFloat("Spring Frequency", &j.SpringFrequency, 0.1f, 0.0f, 100.0f);
                ImGui::DragFloat("Spring Damping", &j.SpringDamping, 0.05f, 0.0f, 10.0f);
            } else {
                ImGui::DragFloat("Target Velocity (m/s)", &j.TargetVelocity, 0.1f);
            }
            ImGui::DragFloat("Max Motor Force", &j.MaxMotorForce, 1.0f, 0.0f, 1000000.0f);
            ImGui::EndDisabled();
        }, /*canRemove=*/ true, [&](SliderJoint3D&) {
            teardownJointOnRemove(entt::type_hash<SliderJoint3D>::value());
        });
        DrawComponent<DistanceJoint3D>("DistanceJoint3D", entity, [&](DistanceJoint3D& j) {
            drawJointCommon("Distance", j);
            ImGui::DragFloat("Min Distance (<0 Auto)", &j.MinDistance, 0.05f, -1.0f, 1000.0f);
            ImGui::DragFloat("Max Distance (<0 Auto)", &j.MaxDistance, 0.05f, -1.0f, 1000.0f);
            ImGui::DragFloat("Spring Frequency (0 Rigid)", &j.SpringFrequency, 0.1f, 0.0f, 100.0f);
            ImGui::DragFloat("Spring Damping", &j.SpringDamping, 0.05f, 0.0f, 10.0f);
        }, /*canRemove=*/ true, [&](DistanceJoint3D&) {
            teardownJointOnRemove(entt::type_hash<DistanceJoint3D>::value());
        });
        DrawComponent<ConeTwistJoint3D>("ConeTwistJoint3D", entity, [&](ConeTwistJoint3D& j) {
            drawJointCommon("ConeTwist", j);
            ImGui::DragFloat3("Twist Axis A", &j.LocalTwistAxisA.x, 0.01f);
            ImGui::DragFloat3("Twist Axis B", &j.LocalTwistAxisB.x, 0.01f);
            ImGui::DragFloat3("Plane Axis A", &j.LocalPlaneAxisA.x, 0.01f);
            ImGui::DragFloat3("Plane Axis B", &j.LocalPlaneAxisB.x, 0.01f);
            ImGui::DragFloat("Half Cone Angle (deg)", &j.HalfConeAngleDeg, 0.5f, 0.0f, 180.0f);
            ImGui::DragFloat("Plane Half Cone (deg)", &j.PlaneHalfConeAngleDeg, 0.5f, 0.0f, 180.0f);
            ImGui::DragFloat("Twist Min (deg)", &j.TwistMinDeg, 0.5f, -180.0f, 180.0f);
            ImGui::DragFloat("Twist Max (deg)", &j.TwistMaxDeg, 0.5f, -180.0f, 180.0f);
            ImGui::DragFloat("Max Friction Torque", &j.MaxFrictionTorque, 0.1f, 0.0f, 10000.0f);
        }, /*canRemove=*/ true, [&](ConeTwistJoint3D&) {
            teardownJointOnRemove(entt::type_hash<ConeTwistJoint3D>::value());
        });
        DrawComponent<SixDOFJoint3D>("SixDOFJoint3D", entity, [&](SixDOFJoint3D& j) {
            drawJointCommon("SixDOF", j);
            const char* axisMotions[] = { "Locked", "Limited", "Free" };
            const char* axisNames[] = { "X", "Y", "Z" };
            for (int a = 0; a < 3; ++a) {
                int lm = static_cast<int>(j.LinearMotion[a]);
                std::string label = std::string("Linear Motion ") + axisNames[a];
                if (ImGui::Combo(label.c_str(), &lm, axisMotions, IM_ARRAYSIZE(axisMotions))) {
                    j.LinearMotion[a] = static_cast<SixDOFAxisMotion>(lm);
                }
            }
            for (int a = 0; a < 3; ++a) {
                int am = static_cast<int>(j.AngularMotion[a]);
                std::string label = std::string("Angular Motion ") + axisNames[a];
                if (ImGui::Combo(label.c_str(), &am, axisMotions, IM_ARRAYSIZE(axisMotions))) {
                    j.AngularMotion[a] = static_cast<SixDOFAxisMotion>(am);
                }
            }
            ImGui::DragFloat3("Linear Limit Min (m)", &j.LinearLimitMin.x, 0.05f);
            ImGui::DragFloat3("Linear Limit Max (m)", &j.LinearLimitMax.x, 0.05f);
            ImGui::DragFloat3("Angular Limit Min (deg)", &j.AngularLimitMinDeg.x, 0.5f, -180.0f, 180.0f);
            ImGui::DragFloat3("Angular Limit Max (deg)", &j.AngularLimitMaxDeg.x, 0.5f, -180.0f, 180.0f);
        }, /*canRemove=*/ true, [&](SixDOFJoint3D&) {
            teardownJointOnRemove(entt::type_hash<SixDOFJoint3D>::value());
        });


        // Directional Light Component
        DrawComponent<DirectionalLightComponent>("Directional Sun Light", entity, [&](DirectionalLightComponent& dlc) {
            const auto backendPolicy = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities());
            const auto resolvedView = backendPolicy.ResolveSettings(
                m_HasActiveRenderSettings ? m_ActiveRenderSettings : SceneRenderSettings{});
            auto tooltip = [](const char* text) {
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
            };
            // Light Color
            if (ImGui::ColorEdit3("Light Color", glm::value_ptr(dlc.Color))) {
                dlc.Color = glm::max(dlc.Color, glm::vec3(0.0f));
            }
            tooltip("Linear RGB directional light color.");

            // Intensity
            if (ImGui::SliderFloat("Intensity", &dlc.Intensity, 0.0f, 10.0f, "%.2f")) {
                dlc.Intensity = std::isfinite(dlc.Intensity) ? std::clamp(dlc.Intensity, 0.0f, 100.0f) : 1.0f;
            }
            tooltip("Sun illuminance multiplier [0..100]; 1.0 corresponds to nominal daylight reference.");

            // Ambient Intensity
            if (ImGui::SliderFloat("Ambient Fill", &dlc.AmbientIntensity, 0.0f, 1.0f, "%.2f")) {
                dlc.AmbientIntensity = std::isfinite(dlc.AmbientIntensity) ? std::clamp(dlc.AmbientIntensity, 0.0f, 1.0f) : 0.28f;
            }
            tooltip("Fallback indirect fill radiance weight [0..1] when IBL/GI is inactive.");

            // Sun Angles
            if (ImGui::SliderFloat("Azimuth (Heading)", &dlc.Azimuth, 0.0f, 360.0f, "%.1f deg")) {
                dlc.Azimuth = std::isfinite(dlc.Azimuth) ? std::clamp(dlc.Azimuth, 0.0f, 360.0f) : 45.0f;
            }
            tooltip("Horizontal compass bearing around world up (degrees).");
            if (ImGui::SliderFloat("Elevation (Altitude)", &dlc.Elevation, 5.0f, 89.0f, "%.1f deg")) {
                dlc.Elevation = std::isfinite(dlc.Elevation) ? std::clamp(dlc.Elevation, 5.0f, 89.0f) : 50.0f;
            }
            tooltip("Vertical angle above the horizon (degrees).");

            // Cast Shadows Toggle
            ImGui::Checkbox("Cast Real-Time Shadows", &dlc.CastShadows);
            tooltip("Enable 4-cascade directional shadow map generation.");
            if (dlc.CastShadows && !resolvedView.EnableShadows) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Viewport Render FX currently has Real-Time Shadows disabled.");
            } else if (dlc.CastShadows && backendPolicy.GetQualityTier() == BackendQualityTier::Compatibility) {
                ImGui::TextDisabled("OpenGL Compatibility: Cascaded sun shadows active (local point/spot shadows omitted).");
            }

            if (dlc.CastShadows) {
                ImGui::Indent(15.0f);
                ImGui::TextColored(ImVec4(0.4f, 0.8f, 0.4f, 1.0f), "Cascaded Shadow Settings (4 Splits):");

                const char* shadowQualities[] = { "Low (1024x1024)", "High (2048x2048)", "Ultra (4096x4096)" };
                int currentQuality = glm::clamp(dlc.ShadowQuality, 0, 2);
                if (ImGui::Combo("Shadow Quality", &currentQuality, shadowQualities, IM_ARRAYSIZE(shadowQualities))) {
                    dlc.ShadowQuality = currentQuality;
                }
                tooltip("Cascade tile resolution for each of the 4 directional splits.");

                if (ImGui::SliderFloat("Max Shadow Distance", &dlc.MaxShadowDistance, 20.0f, 500.0f, "%.1f m")) {
                    dlc.MaxShadowDistance = std::isfinite(dlc.MaxShadowDistance) ? std::clamp(dlc.MaxShadowDistance, 20.0f, 500.0f) : 150.0f;
                }
                tooltip("Maximum view-space distance across all 4 cascades.");

                if (ImGui::SliderFloat("Cascade Split Lambda", &dlc.CascadeSplitLambda, 0.50f, 0.95f, "%.2f")) {
                    dlc.CascadeSplitLambda = std::isfinite(dlc.CascadeSplitLambda) ? std::clamp(dlc.CascadeSplitLambda, 0.50f, 0.95f) : 0.85f;
                }
                tooltip("PSSM practical split weight (logarithmic vs linear distribution). Higher values give denser detail near the camera.");

                if (ImGui::SliderFloat("PCF 5x5 Softness", &dlc.ShadowFilterRadius, 0.5f, 3.0f, "%.2f")) {
                    dlc.ShadowFilterRadius = std::isfinite(dlc.ShadowFilterRadius) ? std::clamp(dlc.ShadowFilterRadius, 0.5f, 3.0f) : 2.0f;
                }
                tooltip("5x5 Percentage-Closer Filtering (25 hardware bilinear taps) spread multiplier.");

                ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.3f, 1.0f), "Anti-Acne Depth Biasing:");

                if (ImGui::DragFloat("Base Depth Bias", &dlc.ShadowBias, 0.0001f, 0.0001f, 0.0100f, "%.5f")) {
                    dlc.ShadowBias = std::isfinite(dlc.ShadowBias) ? std::clamp(dlc.ShadowBias, 0.0001f, 0.0100f) : 0.0012f;
                }
                tooltip("Constant depth bias offset.");

                if (ImGui::DragFloat("Slope-Scaled Bias", &dlc.ShadowSlopeBias, 0.0001f, 0.0001f, 0.0200f, "%.5f")) {
                    dlc.ShadowSlopeBias = std::isfinite(dlc.ShadowSlopeBias) ? std::clamp(dlc.ShadowSlopeBias, 0.0001f, 0.0200f) : 0.0020f;
                }
                tooltip("Slope-scaled depth bias proportional to tan(theta) to eliminate shadow acne on grazing angles.");

                if (ImGui::DragFloat("Normal Offset Bias", &dlc.ShadowNormalBias, 0.001f, 0.001f, 0.050f, "%.4f")) {
                    dlc.ShadowNormalBias = std::isfinite(dlc.ShadowNormalBias) ? std::clamp(dlc.ShadowNormalBias, 0.001f, 0.050f) : 0.0150f;
                }
                tooltip("World-space normal offset bias to prevent self-shadow acne on curved surfaces without Peter Panning.");

                ImGui::Unindent(15.0f);
            }

            // Quick Atmosphere Presets
            ImGui::Spacing();
            ImGui::TextDisabled("Atmosphere Presets:");
            if (ImGui::SmallButton("Noon Daylight")) {
                dlc.Color = glm::vec3(1.0f, 0.98f, 0.92f);
                dlc.Intensity = 1.2f;
                dlc.AmbientIntensity = 0.28f;
                dlc.Azimuth = 45.0f;
                dlc.Elevation = 65.0f;
                dlc.CastShadows = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Golden Hour / Sunset")) {
                dlc.Color = glm::vec3(1.0f, 0.58f, 0.25f);
                dlc.Intensity = 1.35f;
                dlc.AmbientIntensity = 0.22f;
                dlc.Azimuth = 240.0f;
                dlc.Elevation = 15.0f;
                dlc.CastShadows = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Night Moonlight")) {
                dlc.Color = glm::vec3(0.45f, 0.60f, 0.95f);
                dlc.Intensity = 0.40f;
                dlc.AmbientIntensity = 0.15f;
                dlc.Azimuth = 135.0f;
                dlc.Elevation = 45.0f;
                dlc.CastShadows = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Overcast Studio")) {
                dlc.Color = glm::vec3(0.95f, 0.95f, 1.0f);
                dlc.Intensity = 1.0f;
                dlc.AmbientIntensity = 0.45f;
                dlc.Azimuth = 45.0f;
                dlc.Elevation = 70.0f;
                dlc.CastShadows = true;
            }

            // --- PHOTOMETRIC POST-PROCESSING & TONE MAPPING (Phase 11: Sub-step 3.2) ---
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.3f, 0.7f, 1.0f, 1.0f), "HDR Filmic Tone Mapping & Gamma:");

            if (ImGui::SliderFloat("Exposure", &dlc.Exposure, 0.1f, 5.0f, "%.2f")) {
                dlc.Exposure = std::isfinite(dlc.Exposure) ? std::clamp(dlc.Exposure, 0.1f, 5.0f) : 1.0f;
            }
            tooltip("Manual HDR exposure multiplier [0.1..5.0] applied prior to tone mapping when Auto-Exposure is off.");

            const char* toneMappingNames[] = {
                "0: ACES Filmic (Cinematic)",
                "1: Reinhard (Standard)",
                "2: Uncharted 2 (Hable)",
                "3: None (Linear Bypass)"
            };
            int currentTM = std::clamp(dlc.ToneMappingMode, 0, 3);
            if (ImGui::Combo("Tone Mapping", &currentTM, toneMappingNames, IM_ARRAYSIZE(toneMappingNames))) {
                dlc.ToneMappingMode = currentTM;
            }
            tooltip("Select HDR-to-display tone mapping curve.");

            if (ImGui::SliderFloat("Display Gamma", &dlc.Gamma, 1.0f, 3.0f, "%.2f")) {
                dlc.Gamma = std::isfinite(dlc.Gamma) ? std::clamp(dlc.Gamma, 1.0f, 3.0f) : 2.2f;
            }
            tooltip("Display transfer gamma exponent (standard sRGB approximation: 2.2).");
            if (backendPolicy.GetQualityTier() == BackendQualityTier::Compatibility) {
                ImGui::TextDisabled("OpenGL Compatibility: Tone mapping passes use standard LDR output.");
            }

            ImGui::TextDisabled("Quick Looks:");
            ImGui::SameLine();
            if (ImGui::SmallButton("ACES Filmic")) {
                dlc.Exposure = 1.0f;
                dlc.ToneMappingMode = 0;
                dlc.Gamma = 2.2f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("High Exposure")) {
                dlc.Exposure = 1.6f;
                dlc.ToneMappingMode = 0;
                dlc.Gamma = 2.2f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reinhard")) {
                dlc.Exposure = 1.2f;
                dlc.ToneMappingMode = 1;
                dlc.Gamma = 2.2f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Raw Linear")) {
                dlc.Exposure = 1.0f;
                dlc.ToneMappingMode = 3;
                dlc.Gamma = 1.0f;
            }

            // Vector display
            glm::vec3 dir = dlc.GetDirection();
            ImGui::TextDisabled("Light Direction: (%.2f, %.2f, %.2f)", dir.x, dir.y, dir.z);
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Skybox Component (Procedural Atmospheric vs HDR Cubemap IBL)
        DrawComponent<SkyboxComponent>("Skybox & Environment", entity, [&](SkyboxComponent& sbc) {
            auto tooltip = [](const char* text) {
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
            };
            ImGui::Checkbox("Enable Skybox", &sbc.Enabled);
            tooltip("Render this sky in the background.");
            ImGui::Checkbox("Environment Lighting", &sbc.EnvironmentLighting);
            tooltip("Allow this sky to provide ambient and image-based lighting to scene geometry.");
            if (!sbc.EnvironmentLighting) {
                ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f),
                    "Background only: metallic surfaces need Environment Lighting or a direct light.");
            }

            const char* skyboxTypes[] = { "Procedural Atmospheric", "HDR Cubemap (IBL)" };
            int currentType = (sbc.Type == SkyboxType::HDRCubemap) ? 1 : 0;
            if (ImGui::Combo("Skybox Type", &currentType, skyboxTypes, IM_ARRAYSIZE(skyboxTypes))) {
                sbc.Type = (currentType == 1) ? SkyboxType::HDRCubemap : SkyboxType::ProceduralAtmospheric;
            }
            tooltip("Select procedural atmospheric sky or authored HDR equirectangular cubemap.");

            ImGui::Spacing();

            if (sbc.Type == SkyboxType::HDRCubemap) {
                ImGui::TextColored(ImVec4(0.3f, 0.7f, 1.0f, 1.0f), "HDR Environment Map (IBL):");

                char hdrBuf[260];
                strncpy(hdrBuf, sbc.HDRPath.c_str(), sizeof(hdrBuf));
                hdrBuf[sizeof(hdrBuf) - 1] = '\0';
                if (ImGui::InputText("##HDRPath", hdrBuf, sizeof(hdrBuf))) {
                    sbc.HDRPath = hdrBuf;
                }

                // Drag & Drop .hdr file from Content Browser
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const char* pathStr = static_cast<const char*>(payload->Data);
                        std::filesystem::path p(pathStr);
                        std::string ext = p.extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
                        if (ext == ".hdr" || ext == ".exr") {
                            sbc.HDRPath = p.string();
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                ImGui::SameLine();
                if (ImGui::Button("Browse...")) {
                    std::string selected = FileDialogs::OpenFile("Radiance HDR (*.hdr)\0*.hdr\0All Files (*.*)\0*.*\0");
                    if (!selected.empty()) {
                        sbc.HDRPath = selected;
                    }
                }

                if (ImGui::SliderFloat("Radiance / Intensity", &sbc.Intensity, 0.0f, 5.0f, "%.2f")) {
                    sbc.Intensity = std::isfinite(sbc.Intensity) ? std::clamp(sbc.Intensity, 0.0f, 20.0f) : 1.0f;
                }
                tooltip("Scales both background luminance and baked IBL radiance.");
                if (ImGui::SliderFloat("Exposure", &sbc.Exposure, 0.1f, 5.0f, "%.2f")) {
                    sbc.Exposure = std::isfinite(sbc.Exposure) ? std::clamp(sbc.Exposure, 0.1f, 10.0f) : 1.0f;
                }
                tooltip("Pre-baked exposure multiplier applied when decoding the HDR environment.");
                if (ImGui::SliderFloat("Environment Rotation", &sbc.EnvironmentRotation, -360.0f, 360.0f, "%.1f deg")) {
                    sbc.EnvironmentRotation = std::isfinite(sbc.EnvironmentRotation) ? std::clamp(sbc.EnvironmentRotation, -360.0f, 360.0f) : 0.0f;
                }
                tooltip("Rotate authored HDRI around world up; procedural sun azimuth/elevation remain independent.");
            } else {
                ImGui::Checkbox("Hemisphere Ambient Lighting", &sbc.HemisphereAmbient);
                tooltip("Compute realistic ambient irradiance gradients (Zenith, Horizon, Ground) from atmospheric sky.");
                ImGui::Spacing();

                // Atmosphere Colors
                if (ImGui::ColorEdit3("Zenith Color", glm::value_ptr(sbc.ZenithColor))) {
                    sbc.ZenithColor = glm::max(sbc.ZenithColor, glm::vec3(0.0f));
                }
                tooltip("Upper hemisphere sky color at zenith.");
                if (ImGui::ColorEdit3("Horizon Color", glm::value_ptr(sbc.HorizonColor))) {
                    sbc.HorizonColor = glm::max(sbc.HorizonColor, glm::vec3(0.0f));
                }
                tooltip("Atmospheric horizon scatter tint.");
                if (ImGui::ColorEdit3("Ground Color", glm::value_ptr(sbc.GroundColor))) {
                    sbc.GroundColor = glm::max(sbc.GroundColor, glm::vec3(0.0f));
                }
                tooltip("Lower hemisphere ground bounce tint.");
                ImGui::Spacing();

                // Atmospheric Properties
                if (ImGui::SliderFloat("Turbidity (Haze)", &sbc.Turbidity, 0.2f, 4.0f, "%.2f")) {
                    sbc.Turbidity = std::isfinite(sbc.Turbidity) ? std::clamp(sbc.Turbidity, 0.2f, 4.0f) : 1.0f;
                }
                tooltip("Atmospheric scattering density / haze strength.");
                if (ImGui::SliderFloat("Sun Disk Size", &sbc.SunSize, 0.01f, 0.15f, "%.3f")) {
                    sbc.SunSize = std::isfinite(sbc.SunSize) ? std::clamp(sbc.SunSize, 0.01f, 0.15f) : 0.04f;
                }
                tooltip("Angular radius of the procedural solar disk.");
                if (ImGui::SliderFloat("Sun Glow (Corona)", &sbc.SunGlow, 0.02f, 0.80f, "%.2f")) {
                    sbc.SunGlow = std::isfinite(sbc.SunGlow) ? std::clamp(sbc.SunGlow, 0.02f, 0.80f) : 0.2f;
                }
                tooltip("Forward-scattering atmospheric halo around the sun.");
                ImGui::Spacing();

                // Sun Alignment
                ImGui::Checkbox("Sync with Directional Sun Light", &sbc.SyncWithSun);
                tooltip("Follow the primary DirectionalLightComponent sun vector automatically.");
                if (!sbc.SyncWithSun) {
                    if (ImGui::SliderFloat("Custom Sun Azimuth", &sbc.CustomAzimuth, 0.0f, 360.0f, "%.1f deg")) {
                        sbc.CustomAzimuth = std::isfinite(sbc.CustomAzimuth) ? std::clamp(sbc.CustomAzimuth, 0.0f, 360.0f) : 45.0f;
                    }
                    if (ImGui::SliderFloat("Custom Sun Elevation", &sbc.CustomElevation, 1.0f, 89.0f, "%.1f deg")) {
                        sbc.CustomElevation = std::isfinite(sbc.CustomElevation) ? std::clamp(sbc.CustomElevation, 1.0f, 89.0f) : 50.0f;
                    }
                }
                ImGui::Spacing();

                // Atmosphere Presets
                ImGui::TextDisabled("Atmosphere Presets:");
                if (ImGui::SmallButton("Clear Noon")) {
                    sbc.SetPresetNoon();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Golden Sunset")) {
                    sbc.SetPresetSunset();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Starry Night")) {
                    sbc.SetPresetNight();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Overcast")) {
                    sbc.SetPresetOvercast();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Mars Sky")) {
                    sbc.SetPresetAlienMars();
                }
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        const auto lightPolicy = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities());
        const auto resolvedViewSettings = lightPolicy.ResolveSettings(
            m_HasActiveRenderSettings ? m_ActiveRenderSettings : SceneRenderSettings{});
        auto inspectTooltip = [](const char* text) {
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
        };

        // Point Light Component
        auto drawLocalShadows = [&](LocalShadowSettings& s) {
            ImGui::Checkbox("Cast Shadows", &s.CastShadows);
            inspectTooltip("Enable real-time local shadow map atlas allocation on D3D12/Vulkan.");
            if (lightPolicy.GetQualityTier() == BackendQualityTier::Compatibility) {
                ImGui::TextDisabled("Local shadows require D3D12 or Vulkan.");
            } else if (s.CastShadows && !resolvedViewSettings.EnableShadows) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Viewport Render FX currently has Real-Time Shadows disabled.");
            } else if (s.CastShadows) {
                ImGui::TextDisabled("Native local shadow budget: max %u Spot + %u Point lights within %.0f m.",
                    static_cast<unsigned>(resolvedViewSettings.MaxShadowedSpotLights),
                    static_cast<unsigned>(resolvedViewSettings.MaxShadowedPointLights),
                    resolvedViewSettings.LocalShadowDistance);
            }
            if (!s.CastShadows) return;
            if (ImGui::DragFloat("Shadow Bias (m)", &s.Bias, .0001f, 0.f, 1.f, "%.4f")) {
                s.Bias = std::isfinite(s.Bias) ? std::clamp(s.Bias, 0.0f, 1.0f) : 0.002f;
            }
            inspectTooltip("Constant world-space receiver depth offset against shadow acne.");
            if (ImGui::DragFloat("Shadow Slope Bias (m)", &s.SlopeBias, .0001f, 0.f, 1.f, "%.4f")) {
                s.SlopeBias = std::isfinite(s.SlopeBias) ? std::clamp(s.SlopeBias, 0.0f, 1.0f) : 0.005f;
            }
            inspectTooltip("Grazing-angle slope depth bias against shadow acne.");
            if (ImGui::DragFloat("Shadow Normal Bias (m)", &s.NormalBias, .0001f, 0.f, 1.f, "%.4f")) {
                s.NormalBias = std::isfinite(s.NormalBias) ? std::clamp(s.NormalBias, 0.0f, 1.0f) : 0.01f;
            }
            inspectTooltip("World-space surface normal offset applied when sampling local shadows.");
            if (ImGui::SliderFloat("Shadow Filter Radius", &s.FilterRadius, 0.f, 2.f)) {
                s.FilterRadius = std::isfinite(s.FilterRadius) ? std::clamp(s.FilterRadius, 0.0f, 2.0f) : 1.0f;
            }
            inspectTooltip("PCF filter kernel softness multiplier [0..2].");
            if (ImGui::DragFloat("Shadow Near Clip (m)", &s.NearPlane, .005f, .001f, 1.f, "%.3f")) {
                s.NearPlane = std::isfinite(s.NearPlane) ? std::clamp(s.NearPlane, 0.001f, 1.0f) : 0.05f;
            }
            inspectTooltip("Shadow projection near plane distance in meters.");
        };
        DrawComponent<PointLightComponent>("Point Light", entity, [&](PointLightComponent& plc) {
            if (EditorWidgets::BeginPropertyGrid("PointLightGrid", 0.36f)) {
                EditorWidgets::PropertyRow("Light Color", "Linear RGB omnidirectional light color.");
                if (ImGui::ColorEdit3("##LightColor", glm::value_ptr(plc.Color))) {
                    plc.Color = glm::max(plc.Color, glm::vec3(0.0f));
                }
                EditorWidgets::PropertyRow("Intensity", "Luminous intensity multiplier (>= 0).");
                if (ImGui::DragFloat("##Intensity", &plc.Intensity, 0.1f, 0.0f, 100.0f, "%.2f")) {
                    plc.Intensity = std::isfinite(plc.Intensity) ? std::clamp(plc.Intensity, 0.0f, 1000.0f) : 1.0f;
                }
                EditorWidgets::PropertyRow("Radius", "Effective attenuation cutoff radius in meters.");
                if (ImGui::DragFloat("##Radius", &plc.Radius, 0.5f, 0.1f, 500.0f, "%.1f m")) {
                    plc.Radius = std::isfinite(plc.Radius) ? std::clamp(plc.Radius, 0.1f, 500.0f) : 10.0f;
                }
                EditorWidgets::PropertyRow("Falloff", "Distance attenuation shaping exponent [0.1..10].");
                if (ImGui::DragFloat("##Falloff", &plc.Falloff, 0.05f, 0.1f, 10.0f, "%.2f")) {
                    plc.Falloff = std::isfinite(plc.Falloff) ? std::clamp(plc.Falloff, 0.1f, 10.0f) : 1.0f;
                }
                EditorWidgets::EndPropertyGrid();
            }
            drawLocalShadows(plc.Shadows);
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Spot Light Component
        DrawComponent<SpotLightComponent>("Spot Light", entity, [&](SpotLightComponent& slc) {
            if (EditorWidgets::BeginPropertyGrid("SpotLightGrid", 0.38f)) {
                EditorWidgets::PropertyRow("Enabled");
                ImGui::Checkbox("##Enabled", &slc.Enabled);
                EditorWidgets::PropertyRow("Light Color", "Linear RGB spotlight cone color.");
                if (ImGui::ColorEdit3("##LightColor", glm::value_ptr(slc.Color))) {
                    slc.Color = glm::max(slc.Color, glm::vec3(0.0f));
                }
                EditorWidgets::PropertyRow("Intensity", "Luminous intensity multiplier (>= 0).");
                if (ImGui::DragFloat("##Intensity", &slc.Intensity, 0.1f, 0.0f, 100.0f, "%.2f")) {
                    slc.Intensity = std::isfinite(slc.Intensity) ? std::clamp(slc.Intensity, 0.0f, 1000.0f) : 8.0f;
                }
                EditorWidgets::PropertyRow("Range", "Spotlight cutoff distance in meters.");
                if (ImGui::DragFloat("##Range", &slc.Range, 0.5f, 0.1f, 500.0f, "%.1f m")) {
                    slc.Range = std::isfinite(slc.Range) ? std::clamp(slc.Range, 0.1f, 500.0f) : 35.0f;
                }
                EditorWidgets::PropertyRow("Inner Cone", "Full-brightness inner cone half-angle in degrees.");
                if (ImGui::DragFloat("##InnerConeAngle", &slc.InnerConeAngle, 0.5f, 1.0f, 89.0f, "%.1f deg")) {
                    slc.InnerConeAngle = std::isfinite(slc.InnerConeAngle) ? std::clamp(slc.InnerConeAngle, 1.0f, 89.0f) : 18.0f;
                    slc.OuterConeAngle = std::max(slc.OuterConeAngle, slc.InnerConeAngle);
                }
                EditorWidgets::PropertyRow("Outer Cone", "Zero-falloff outer cone half-angle (>= Inner Cone Angle).");
                if (ImGui::DragFloat("##OuterConeAngle", &slc.OuterConeAngle, 0.5f, slc.InnerConeAngle, 89.0f, "%.1f deg")) {
                    slc.OuterConeAngle = std::isfinite(slc.OuterConeAngle) ? std::clamp(slc.OuterConeAngle, slc.InnerConeAngle, 89.0f) : 32.0f;
                }
                EditorWidgets::EndPropertyGrid();
            }
            drawLocalShadows(slc.Shadows);
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Rect / Area Light Component (LTC)
        DrawComponent<RectLightComponent>("Area Light (LTC)", entity, [&](RectLightComponent& rlc) {
            if (EditorWidgets::BeginPropertyGrid("RectLightGrid", 0.36f)) {
                EditorWidgets::PropertyRow("Enabled");
                ImGui::Checkbox("##Enabled", &rlc.Enabled);

                EditorWidgets::PropertyRow("Shape", "Analytic Linearly Transformed Cosines (LTC) emitter geometry.");
                const char* shapeLabels[] = { "Rectangle", "Disk" };
                int shapeIdx = (rlc.Shape == AreaLightShape::Disk) ? 1 : 0;
                if (ImGui::Combo("##Shape", &shapeIdx, shapeLabels, 2)) {
                    rlc.Shape = (shapeIdx == 1) ? AreaLightShape::Disk : AreaLightShape::Rectangle;
                }

                EditorWidgets::PropertyRow("Light Color", "Linear RGB area emitter color.");
                if (ImGui::ColorEdit3("##LightColor", glm::value_ptr(rlc.Color))) {
                    rlc.Color = glm::max(rlc.Color, glm::vec3(0.0f));
                }

                EditorWidgets::PropertyRow("Intensity", "Radiant intensity multiplier (>= 0).");
                if (ImGui::DragFloat("##Intensity", &rlc.Intensity, 0.1f, 0.0f, 100.0f, "%.2f")) {
                    rlc.Intensity = std::isfinite(rlc.Intensity) ? std::clamp(rlc.Intensity, 0.0f, 1000.0f) : 10.0f;
                }

                EditorWidgets::PropertyRow("Width", "Emitter full width in meters.");
                if (ImGui::DragFloat("##Width", &rlc.Width, 0.05f, 0.01f, 100.0f, "%.2f m")) {
                    rlc.Width = std::isfinite(rlc.Width) ? std::clamp(rlc.Width, 0.01f, 100.0f) : 2.0f;
                }

                EditorWidgets::PropertyRow("Height", "Emitter full height in meters (Disk uses Width/Height ellipsoid axes).");
                if (ImGui::DragFloat("##Height", &rlc.Height, 0.05f, 0.01f, 100.0f, "%.2f m")) {
                    rlc.Height = std::isfinite(rlc.Height) ? std::clamp(rlc.Height, 0.01f, 100.0f) : 1.0f;
                }

                EditorWidgets::PropertyRow("Range", "Smooth distance cutoff range in meters.");
                if (ImGui::DragFloat("##Range", &rlc.Range, 0.5f, 0.1f, 500.0f, "%.1f m")) {
                    rlc.Range = std::isfinite(rlc.Range) ? std::clamp(rlc.Range, 0.1f, 500.0f) : 20.0f;
                }

                EditorWidgets::PropertyRow("Two-Sided", "Emit radiance from both front and back faces of the area emitter.");
                ImGui::Checkbox("##TwoSided", &rlc.TwoSided);

                EditorWidgets::EndPropertyGrid();
            }
            ImGui::TextColored(EditorTheme::TextMuted, "Shadow Policy: Unshadowed Analytic LTC");
            if (lightPolicy.GetQualityTier() == BackendQualityTier::Compatibility) {
                ImGui::TextColored(EditorTheme::WarningAmber,
                    "OpenGL Compatibility: Area lights (LTC) execute on D3D12 or Vulkan.");
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Planar Reflection Component (M15-U5-46)
        DrawComponent<PlanarReflectionComponent>("Planar Reflection", entity, [&](PlanarReflectionComponent& prc) {
            ImGui::Checkbox("Enabled", &prc.Enabled);
            if (lightPolicy.GetQualityTier() == BackendQualityTier::Compatibility) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "OpenGL Compatibility: Planar reflections require D3D12 or Vulkan.");
            } else if (resolvedViewSettings.MSAASamples > 1) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Single-sample pass: Planar reflection resolve is disabled while viewport MSAA > 1x.");
            } else if (!resolvedViewSettings.EnablePlanarReflections) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Planar Reflections toggle is currently disabled in viewport Render FX.");
            }
            if (ImGui::DragFloat2("Half Extents (m)", glm::value_ptr(prc.HalfExtents), 0.1f, 0.05f, 500.0f, "%.2f")) {
                prc.HalfExtents = glm::clamp(glm::vec2(
                    std::isfinite(prc.HalfExtents.x) ? prc.HalfExtents.x : 5.0f,
                    std::isfinite(prc.HalfExtents.y) ? prc.HalfExtents.y : 5.0f), glm::vec2(0.05f), glm::vec2(500.0f));
            }
            inspectTooltip("Planar reflector plane half-width and half-length in meters.");
            if (ImGui::SliderFloat("Resolution Scale", &prc.ResolutionScale,
                    RHI::RHIViewTargets::MinPlanarResolutionScale, RHI::RHIViewTargets::MaxPlanarResolutionScale, "%.2f")) {
                prc.ResolutionScale = std::isfinite(prc.ResolutionScale)
                    ? std::clamp(prc.ResolutionScale, RHI::RHIViewTargets::MinPlanarResolutionScale, RHI::RHIViewTargets::MaxPlanarResolutionScale)
                    : 0.5f;
            }
            inspectTooltip("Offscreen reflection capture scale relative to main viewport [0.25..1.0].");
            if (ImGui::DragFloat("Clip Plane Offset", &prc.ClipPlaneOffset, 0.005f, -1.0f, 1.0f, "%.3f")) {
                prc.ClipPlaneOffset = std::isfinite(prc.ClipPlaneOffset) ? std::clamp(prc.ClipPlaneOffset, -1.0f, 1.0f) : 0.0f;
            }
            inspectTooltip("Oblique near-plane offset along reflector normal to avoid seam clipping artifacts.");
            if (ImGui::SliderFloat("Edge Fade (m)", &prc.EdgeFadeDistance, 0.0f, 5.0f, "%.2f")) {
                prc.EdgeFadeDistance = std::isfinite(prc.EdgeFadeDistance) ? std::clamp(prc.EdgeFadeDistance, 0.0f, 5.0f) : 0.15f;
            }
            inspectTooltip("Distance from extent border over which planar reflection fades into SSR/probe/sky fallback.");
            if (ImGui::SliderFloat("Max Roughness", &prc.MaxRoughness, 0.02f, 1.0f, "%.2f")) {
                prc.MaxRoughness = std::isfinite(prc.MaxRoughness) ? std::clamp(prc.MaxRoughness, 0.02f, 1.0f) : 0.45f;
            }
            inspectTooltip("Surface roughness cutoff above which planar reflections blend toward probe/sky fallback.");
            if (ImGui::SliderFloat("Intensity", &prc.Intensity, 0.0f, 2.0f, "%.2f")) {
                prc.Intensity = std::isfinite(prc.Intensity) ? std::clamp(prc.Intensity, 0.0f, 2.0f) : 1.0f;
            }
            inspectTooltip("Planar reflection radiance weight [0..2].");
            if (ImGui::DragFloat("Capture Near", &prc.CaptureNearPlane, 0.01f, 0.01f, 10.0f, "%.3f")) {
                prc.CaptureNearPlane = std::isfinite(prc.CaptureNearPlane) ? std::clamp(prc.CaptureNearPlane, 0.01f, 10.0f) : 0.1f;
                prc.CaptureFarPlane = std::max(prc.CaptureFarPlane, prc.CaptureNearPlane + 0.1f);
            }
            if (ImGui::DragFloat("Capture Far", &prc.CaptureFarPlane, 1.0f, 1.0f, 10000.0f, "%.1f")) {
                prc.CaptureFarPlane = std::isfinite(prc.CaptureFarPlane)
                    ? std::clamp(prc.CaptureFarPlane, std::max(1.0f, prc.CaptureNearPlane + 0.1f), 10000.0f)
                    : 1000.0f;
            }
            ImGui::Checkbox("Capture Shadows", &prc.CaptureShadows);
            ImGui::Checkbox("Capture Skybox", &prc.CaptureSkybox);
            ImGui::Checkbox("Clip To Extents", &prc.ClipToExtents);
            inspectTooltip("Restrict planar reflection influence to the authored reflector box extents.");

            const char* modeItems[] = { "Automatic", "Manual" };
            int modeIdx = (prc.CaptureMode == PlanarReflectionCaptureMode::Manual) ? 1 : 0;
            if (ImGui::Combo("Capture Mode", &modeIdx, modeItems, 2)) {
                prc.CaptureMode = (modeIdx == 1)
                    ? PlanarReflectionCaptureMode::Manual
                    : PlanarReflectionCaptureMode::Automatic;
            }
            inspectTooltip("Automatic recaptures when scene/camera changes; Manual updates only on Capture Now.");

            const uint64_t entityKeyID = static_cast<uint64_t>(static_cast<uint32_t>(entity));
            const UUID entityUUID = entity.GetUUID();
            auto& renderService = RenderService::Get();
            if (const auto status = renderService.GetPlanarReflectionStatus(entityKeyID, entityUUID)) {
                const char* stateLabel = "Idle";
                switch (status->State) {
                    case PlanarCaptureLifecycleState::Idle: stateLabel = "Idle"; break;
                    case PlanarCaptureLifecycleState::Ready: stateLabel = "Ready"; break;
                    case PlanarCaptureLifecycleState::Stale: stateLabel = "Stale"; break;
                    case PlanarCaptureLifecycleState::Failed: stateLabel = "Failed"; break;
                }
                ImGui::TextDisabled("Status: %s | Gen %llu | %ux%u",
                    stateLabel,
                    static_cast<unsigned long long>(status->ActiveGenerationID),
                    status->TargetWidth,
                    status->TargetHeight);
                if (status->PreservedPreviousGeneration) {
                    ImGui::TextDisabled("Fallback: Last-good capture preserved");
                }
                if (!status->LastDiagnostic.empty()) {
                    ImGui::TextDisabled("Note: %s", status->LastDiagnostic.c_str());
                }
            } else {
                ImGui::TextDisabled("Status: Idle (no active render status yet)");
            }

            if (ImGui::Button("Capture Now")) {
                renderService.RequestPlanarReflectionCapture(entityKeyID, entityUUID);
            }
            ImGui::SameLine();
            if (ImGui::Button("Invalidate")) {
                renderService.InvalidatePlanarReflection(entityKeyID, entityUUID, "inspector_manual_invalidate");
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Reflection Probe Component (M15-U5 / M15-U10-02.1..02.3)
        DrawComponent<ReflectionProbeComponent>("Reflection Probe", entity, [&](ReflectionProbeComponent& rpc) {
            ImGui::Checkbox("Enabled", &rpc.Enabled);
            inspectTooltip("Enables this reflection probe for local IBL specular and diffuse fallback.");

            if (lightPolicy.GetQualityTier() == BackendQualityTier::Compatibility) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "OpenGL Compatibility: Local reflection probes and dynamic probe captures execute on D3D12 or Vulkan.");
            } else if (rpc.DynamicCapture && !rpc.CubemapPath.empty()) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Static CubemapPath is assigned: Dynamic Capture stays idle until CubemapPath is cleared.");
            }

            const char* shapeItems[] = { "Box", "Sphere" };
            int shapeIdx = (rpc.Shape == ProbeShape::Sphere) ? 1 : 0;
            if (ImGui::Combo("Volume Shape", &shapeIdx, shapeItems, 2)) {
                rpc.Shape = (shapeIdx == 1) ? ProbeShape::Sphere : ProbeShape::Box;
            }
            inspectTooltip("Box uses oriented box extents + parallax proxy bounds; Sphere uses radial distance influence.");

            if (rpc.Shape == ProbeShape::Box) {
                if (ImGui::DragFloat3("Box Extents (m)", glm::value_ptr(rpc.BoxExtents), 0.1f, 0.1f, 5000.0f, "%.2f")) {
                    rpc.BoxExtents = glm::clamp(glm::vec3(
                        std::isfinite(rpc.BoxExtents.x) ? rpc.BoxExtents.x : 10.0f,
                        std::isfinite(rpc.BoxExtents.y) ? rpc.BoxExtents.y : 10.0f,
                        std::isfinite(rpc.BoxExtents.z) ? rpc.BoxExtents.z : 10.0f), glm::vec3(0.1f), glm::vec3(5000.0f));
                }
                inspectTooltip("Full axis extents (width, height, depth) of the probe influence volume in meters.");
            } else {
                if (ImGui::DragFloat("Radius (m)", &rpc.Radius, 0.1f, 0.1f, 5000.0f, "%.2f")) {
                    rpc.Radius = std::isfinite(rpc.Radius) ? std::clamp(rpc.Radius, 0.1f, 5000.0f) : 10.0f;
                }
                inspectTooltip("Inner core radius of the spherical probe influence volume in meters.");
            }

            if (ImGui::DragFloat3("Local Offset (m)", glm::value_ptr(rpc.BoxOffset), 0.05f, -5000.0f, 5000.0f, "%.2f")) {
                rpc.BoxOffset = glm::clamp(glm::vec3(
                    std::isfinite(rpc.BoxOffset.x) ? rpc.BoxOffset.x : 0.0f,
                    std::isfinite(rpc.BoxOffset.y) ? rpc.BoxOffset.y : 0.0f,
                    std::isfinite(rpc.BoxOffset.z) ? rpc.BoxOffset.z : 0.0f), glm::vec3(-5000.0f), glm::vec3(5000.0f));
            }
            inspectTooltip("Local-space offset of the capture origin and influence bounds relative to transform.");

            if (ImGui::DragFloat("Blend Distance (m)", &rpc.BlendDistance, 0.05f, 0.0f, 500.0f, "%.2f")) {
                rpc.BlendDistance = std::isfinite(rpc.BlendDistance) ? std::clamp(rpc.BlendDistance, 0.0f, 500.0f) : 0.0f;
            }
            inspectTooltip("Outer smoothstep falloff margin into neighboring probes/skybox (0 = auto margin).");

            if (ImGui::SliderFloat("Intensity", &rpc.Intensity, 0.0f, 20.0f, "%.2f")) {
                rpc.Intensity = std::isfinite(rpc.Intensity) ? std::clamp(rpc.Intensity, 0.0f, 20.0f) : 1.0f;
            }
            inspectTooltip("Probe radiance intensity multiplier [0..20].");

            ImGui::Checkbox("Parallax Corrected", &rpc.ParallaxCorrected);
            inspectTooltip("Reprojects specular sample directions against the probe bounds for localized reflections.");

            ImGui::Separator();
            std::string cubemapDisplay = rpc.CubemapPath.empty() ? "(None - Use Dynamic / Procedural)" : rpc.CubemapPath;
            ImGui::Text("Baked Cubemap");
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.19f, 0.22f, 1.0f));
            ImGui::Button((cubemapDisplay + "##ProbeCubemapSlot").c_str(), ImVec2(170.0f, 0.0f));
            ImGui::PopStyleColor();
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_BROWSER_ITEM")) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    std::filesystem::path droppedPath(pathStr ? pathStr : "");
                    std::string ext = droppedPath.extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                    if (ext == ".hdr" || ext == ".exr" || ext == ".png" || ext == ".jpg") {
                        auto assetDir = FileSystem::GetAssetDirectory();
                        if (!assetDir.empty()) {
                            std::error_code ec;
                            auto rel = std::filesystem::relative(droppedPath, assetDir, ec);
                            rpc.CubemapPath = (!ec && !rel.empty()) ? PathToUtf8(rel) : PathToUtf8(droppedPath);
                        } else {
                            rpc.CubemapPath = PathToUtf8(droppedPath);
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::SameLine();
            if (ImGui::Button("...##BrowseProbeCubemap")) {
                std::string selected = FileDialogs::OpenFile("Radiance HDR / Image (*.hdr;*.exr;*.png;*.jpg)\0*.hdr;*.exr;*.png;*.jpg\0All Files (*.*)\0*.*\0");
                if (!selected.empty()) {
                    auto assetDir = FileSystem::GetAssetDirectory();
                    auto chosen = PathFromUtf8(selected);
                    std::error_code ec;
                    auto rel = !assetDir.empty() ? std::filesystem::relative(chosen, assetDir, ec) : std::filesystem::path{};
                    rpc.CubemapPath = (!ec && !rel.empty() && rel.native().rfind(L"..", 0) != 0)
                        ? PathToUtf8(rel) : selected;
                }
            }
            if (!rpc.CubemapPath.empty()) {
                ImGui::SameLine();
                if (ImGui::Button("Clear##ClearProbeCubemap")) {
                    rpc.CubemapPath.clear();
                }
            }

            ImGui::Checkbox("Dynamic Capture", &rpc.DynamicCapture);
            inspectTooltip("Captures the live scene into a 6-face cubemap with GGX prefiltered mip levels.");

            if (rpc.DynamicCapture) {
                static constexpr uint32_t kResValues[] = { 32u, 64u, 128u, 256u, 512u };
                const char* resLabels[] = { "32 x 32", "64 x 64", "128 x 128", "256 x 256", "512 x 512" };
                int resIdx = 2;
                for (int i = 0; i < 5; ++i) {
                    if (rpc.CaptureResolution <= kResValues[i]) { resIdx = i; break; }
                    resIdx = 4;
                }
                if (ImGui::Combo("Capture Resolution", &resIdx, resLabels, 5)) {
                    rpc.CaptureResolution = kResValues[resIdx];
                }
                inspectTooltip("Per-face dynamic cubemap capture resolution [32..512].");

                ImGui::Checkbox("Capture Shadows", &rpc.CaptureShadows);
                inspectTooltip("Includes shadowed direct lighting while rendering probe faces.");

                if (ImGui::DragFloat("Capture Near", &rpc.CaptureNearPlane, 0.01f, 0.01f, 10.0f, "%.3f")) {
                    rpc.CaptureNearPlane = std::isfinite(rpc.CaptureNearPlane)
                        ? std::clamp(rpc.CaptureNearPlane, 0.01f, 10.0f) : 0.1f;
                    rpc.CaptureFarPlane = std::max(rpc.CaptureFarPlane, rpc.CaptureNearPlane + 0.1f);
                }
                if (ImGui::DragFloat("Capture Far", &rpc.CaptureFarPlane, 1.0f, 1.0f, 10000.0f, "%.1f")) {
                    rpc.CaptureFarPlane = std::isfinite(rpc.CaptureFarPlane)
                        ? std::clamp(rpc.CaptureFarPlane, std::max(1.0f, rpc.CaptureNearPlane + 0.1f), 10000.0f)
                        : 100.0f;
                }

                const char* probeModeItems[] = { "Automatic", "Manual" };
                int probeModeIdx = (rpc.CaptureMode == ReflectionProbeCaptureMode::Manual) ? 1 : 0;
                if (ImGui::Combo("Capture Mode", &probeModeIdx, probeModeItems, 2)) {
                    rpc.CaptureMode = (probeModeIdx == 1)
                        ? ReflectionProbeCaptureMode::Manual
                        : ReflectionProbeCaptureMode::Automatic;
                }
                inspectTooltip("Automatic schedules incremental recaptures on scene edits; Manual updates only on Capture Now.");

                const uint64_t entityKeyID = static_cast<uint64_t>(static_cast<uint32_t>(entity));
                const UUID entityUUID = entity.GetUUID();
                auto& renderService = RenderService::Get();
                const auto probeStatus = renderService.GetDynamicReflectionProbeStatus(entityKeyID, entityUUID);
                const auto cacheStats = renderService.GetDynamicReflectionCaptureCacheStats();

                if (probeStatus) {
                    const char* stateLabel = "Idle";
                    ImVec4 stateColor(0.70f, 0.72f, 0.76f, 1.0f);
                    switch (probeStatus->State) {
                        case DynamicCaptureLifecycleState::Idle:
                            stateLabel = "Idle";
                            break;
                        case DynamicCaptureLifecycleState::Pending:
                            stateLabel = "Pending";
                            stateColor = ImVec4(0.38f, 0.80f, 0.98f, 1.0f);
                            break;
                        case DynamicCaptureLifecycleState::Ready:
                            stateLabel = "Ready";
                            stateColor = ImVec4(0.35f, 0.90f, 0.45f, 1.0f);
                            break;
                        case DynamicCaptureLifecycleState::Stale:
                            stateLabel = "Stale";
                            stateColor = ImVec4(0.95f, 0.72f, 0.28f, 1.0f);
                            break;
                        case DynamicCaptureLifecycleState::Failed:
                            stateLabel = "Failed";
                            stateColor = ImVec4(0.95f, 0.35f, 0.35f, 1.0f);
                            break;
                    }
                    ImGui::TextColored(stateColor, "Status: %s (%u/%u faces) | Gen %llu | %.2f MB",
                        stateLabel,
                        probeStatus->CompletedFaces,
                        probeStatus->TotalFaces,
                        static_cast<unsigned long long>(probeStatus->ActiveGenerationID),
                        static_cast<double>(probeStatus->CachedBytes) / (1024.0 * 1024.0));

                    if (probeStatus->PendingInvalidation.Any()) {
                        std::string reasons;
                        auto appendReason = [&](bool flag, const char* label) {
                            if (!flag) return;
                            if (!reasons.empty()) reasons += ", ";
                            reasons += label;
                        };
                        appendReason(probeStatus->PendingInvalidation.TransformChanged, "Transform");
                        appendReason(probeStatus->PendingInvalidation.SceneRevisionChanged, "SceneRev");
                        appendReason(probeStatus->PendingInvalidation.GeometryChanged, "Geometry");
                        appendReason(probeStatus->PendingInvalidation.MaterialChanged, "Material");
                        appendReason(probeStatus->PendingInvalidation.LightingChanged, "Lighting");
                        appendReason(probeStatus->PendingInvalidation.AssetChanged, "Asset");
                        appendReason(probeStatus->PendingInvalidation.SettingsChanged, "Settings");
                        appendReason(probeStatus->PendingInvalidation.DeviceEpochChanged, "DeviceEpoch");
                        appendReason(probeStatus->PendingInvalidation.ManualRequested, "Manual");
                        ImGui::TextDisabled("Dirty Domains: %s", reasons.c_str());
                    }
                    if (probeStatus->ManualRefreshRequired) {
                        ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                            "Manual refresh pending — click Capture Now to recapture.");
                    }
                    if (probeStatus->Failed) {
                        ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f),
                            "Capture Failed (%u failure(s)): %s",
                            probeStatus->FailureCount,
                            probeStatus->LastDiagnostic.empty() ? "unknown capture failure" : probeStatus->LastDiagnostic.c_str());
                    } else if (!probeStatus->LastDiagnostic.empty()) {
                        ImGui::TextDisabled("Diagnostic: %s", probeStatus->LastDiagnostic.c_str());
                    }
                } else {
                    ImGui::TextDisabled("Status: Idle (render a frame or click Capture Now)");
                }

                ImGui::TextDisabled("Scheduler Cache: %u probes | %.1f / %.1f MB | Frame: %u probe(s), %u face(s) | Evictions: %llu",
                    cacheStats.CachedProbeCount,
                    static_cast<double>(cacheStats.UsedBytes) / (1024.0 * 1024.0),
                    static_cast<double>(cacheStats.BudgetBytes) / (1024.0 * 1024.0),
                    cacheStats.LastScheduledProbes,
                    cacheStats.LastScheduledFaces,
                    static_cast<unsigned long long>(cacheStats.EvictionCount));
                if (m_HasActiveRenderSettings) {
                    ImGui::TextDisabled("Frame Budget: %u probes/frame | %u faces/frame (Render FX / Project Settings)",
                        resolvedViewSettings.ReflectionCaptureMaxProbesPerFrame,
                        resolvedViewSettings.ReflectionCaptureMaxFacesPerFrame);
                }

                if (ImGui::Button("Capture Now##ProbeCaptureNow")) {
                    renderService.RequestDynamicReflectionCapture(entityKeyID, entityUUID);
                }
                ImGui::SameLine();
                if (ImGui::Button("Invalidate##ProbeInvalidate")) {
                    renderService.InvalidateDynamicReflectionProbe(entityKeyID, entityUUID, "inspector_manual_invalidate");
                }
                if (probeStatus && probeStatus->Failed) {
                    ImGui::SameLine();
                    if (ImGui::Button("Retry Capture##ProbeRetry")) {
                        renderService.RequestDynamicReflectionCapture(entityKeyID, entityUUID);
                    }
                }
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Decal Volume Component (M24-C2.2)
        DrawComponent<DecalVolumeComponent>("Decal Volume", entity, [&](DecalVolumeComponent& dvc) {
            ImGui::Checkbox("Enabled##DecalEnabled", &dvc.Enabled);
            inspectTooltip("Enables DBuffer projection onto eligible opaque, cutout, and skeletal surfaces.");

            ImGui::SameLine();
            ImGui::Checkbox("Editor Only##DecalEditorOnly", &dvc.EditorOnly);
            inspectTooltip("Excludes this decal volume from gameplay runtime extraction when checked.");

            auto assignMaterialPath = [&](const std::filesystem::path& chosenPath) {
                const std::filesystem::path resolved = FileSystem::ResolveAssetPath(chosenPath);
                std::string ref;
                if (!resolved.empty() && FileSystem::MakeAssetReference(resolved, ref)) {
                    dvc.MaterialPath = ref;
                } else {
                    dvc.MaterialPath = PathToUtf8(chosenPath);
                }
                if (!resolved.empty() && FileSystem::Exists(resolved)) {
                    dvc.MaterialHandle = AssetManager::GetAssetUUID(resolved);
                } else {
                    dvc.MaterialHandle = UUID(0);
                }
            };

            char matPathBuf[512]{};
            std::strncpy(matPathBuf, dvc.MaterialPath.c_str(), sizeof(matPathBuf) - 1);
            ImGui::Text("Decal Material");
            ImGui::SetNextItemWidth(-96.0f);
            if (ImGui::InputText("##DecalMaterialPath", matPathBuf, sizeof(matPathBuf),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
                assignMaterialPath(PathFromUtf8(matPathBuf));
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                assignMaterialPath(PathFromUtf8(matPathBuf));
            }
            if (ImGui::BeginDragDropTarget()) {
                auto acceptMaterialPayload = [&](const ImGuiPayload* payload) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    const std::filesystem::path dropped = PathFromUtf8(pathStr ? pathStr : "");
                    std::string ext = PathToUtf8(dropped.extension());
                    std::transform(ext.begin(), ext.end(), ext.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (ext == ".kiteasset" || ext == ".kitemat") {
                        assignMaterialPath(dropped);
                    }
                };
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    acceptMaterialPayload(payload);
                } else if (const ImGuiPayload* assetPayload = ImGui::AcceptDragDropPayload("ASSET_BROWSER_ITEM")) {
                    acceptMaterialPayload(assetPayload);
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::SameLine();
            if (ImGui::Button("...##BrowseDecalMat")) {
                const std::string selected = FileDialogs::OpenFile(
                    "Kite Material Asset (*.kiteasset;*.kitemat)\0*.kiteasset;*.kitemat\0All Files (*.*)\0*.*\0");
                if (!selected.empty()) {
                    assignMaterialPath(PathFromUtf8(selected));
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear##ClearDecalMat")) {
                dvc.MaterialPath.clear();
                dvc.MaterialHandle = UUID(0);
            }

            std::string diagMsg;
            std::string diagCode;
            DecalMaterialEligibility diagElig{};
            const bool matEligible = ValidateDecalMaterialDiagnostic(dvc, &diagMsg, &diagCode, &diagElig);
            dvc.BindingDiagnostic = matEligible ? std::string{} : (diagCode + ": " + diagMsg);
            if (matEligible) {
                ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "Material Status: %s", diagMsg.c_str());
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.42f, 0.34f, 1.0f));
                ImGui::TextWrapped("%s: %s", diagCode.c_str(), diagMsg.c_str());
                ImGui::PopStyleColor();
            }

            ImGui::Separator();
            if (ImGui::DragFloat3("Box Extents (m)##DecalExtents", glm::value_ptr(dvc.BoxExtents), 0.05f, 0.01f, 500.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            inspectTooltip("Full width, height, and -Z projection depth (m) of the decal oriented bounding box.");

            ImGui::DragInt("Priority##DecalPriority", &dvc.Priority, 1.0f, -32768, 32767);
            inspectTooltip("Higher-priority decals survive >32/tile & >256/view overflow and composite cleanly.");

            if (ImGui::DragInt("Sort Order##DecalSort", &dvc.SortOrder, 1.0f, -32768, 32767)) {
                SanitizeDecalVolumeComponent(dvc);
            }
            inspectTooltip("Deterministic ascending tie-break when Priority matches.");

            ImGui::TextDisabled("Write Channels");
            bool writeAlbedo = HasDecalChannel(dvc.ChannelMask, DecalChannelMask::BaseColor);
            bool writeNormal = HasDecalChannel(dvc.ChannelMask, DecalChannelMask::Normal);
            bool writeRough  = HasDecalChannel(dvc.ChannelMask, DecalChannelMask::Roughness);
            bool chanEdited = false;
            chanEdited |= ImGui::Checkbox("BaseColor##DecalChAlbedo", &writeAlbedo);
            ImGui::SameLine();
            chanEdited |= ImGui::Checkbox("Normal##DecalChNormal", &writeNormal);
            ImGui::SameLine();
            chanEdited |= ImGui::Checkbox("Roughness##DecalChRough", &writeRough);
            if (chanEdited) {
                DecalChannelMask mask = DecalChannelMask::None;
                if (writeAlbedo) mask = mask | DecalChannelMask::BaseColor;
                if (writeNormal) mask = mask | DecalChannelMask::Normal;
                if (writeRough)  mask = mask | DecalChannelMask::Roughness;
                dvc.ChannelMask = mask;
            }

            const char* blendItems[] = { "Reoriented Normal Mapping (RNM)", "Linear Blend" };
            int blendIdx = (dvc.NormalBlendMode == DecalNormalBlendMode::LinearBlend) ? 1 : 0;
            if (ImGui::Combo("Normal Blend##DecalNormalBlend", &blendIdx, blendItems, 2)) {
                dvc.NormalBlendMode = (blendIdx == 1)
                    ? DecalNormalBlendMode::LinearBlend
                    : DecalNormalBlendMode::ReorientedNormalMapping;
            }
            if (ImGui::SliderFloat("Normal Strength##DecalNormalStr", &dvc.NormalStrength, 0.0f, 4.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }

            ImGui::Separator();
            ImGui::ColorEdit4("Tint Color##DecalTint", glm::value_ptr(dvc.TintColor));
            if (ImGui::SliderFloat("Opacity##DecalOpacity", &dvc.Opacity, 0.0f, 1.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            if (ImGui::SliderFloat("Roughness Override##DecalRough", &dvc.RoughnessOverride, 0.04f, 1.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            if (ImGui::SliderFloat("Metallic Override##DecalMetal", &dvc.MetallicOverride, 0.0f, 1.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            ImGui::DragFloat2("UV Scale##DecalUVScale", glm::value_ptr(dvc.UVScale), 0.05f, -32.0f, 32.0f, "%.2f");
            ImGui::DragFloat2("UV Offset##DecalUVOffset", glm::value_ptr(dvc.UVOffset), 0.02f, -32.0f, 32.0f, "%.2f");

            if (ImGui::DragFloat("Fade Distance##DecalFadeDist", &dvc.FadeDistance, 0.5f, 0.0f, 5000.0f, "%.1f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            if (ImGui::DragFloat("Fade Range##DecalFadeRange", &dvc.FadeRange, 0.2f, 0.0f, 500.0f, "%.1f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            if (ImGui::SliderFloat("Angle Fade Start##DecalAngleStart", &dvc.AngleFadeStart, 0.0f, 1.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }
            if (ImGui::SliderFloat("Angle Fade End##DecalAngleEnd", &dvc.AngleFadeEnd, 0.0f, 1.0f, "%.2f")) {
                SanitizeDecalVolumeComponent(dvc);
            }

            ImGui::Separator();
            ImGui::SetNextItemWidth(-70.0f);
            ImGui::InputScalar("Layer Mask (Hex)##DecalLayerMask", ImGuiDataType_U32,
                &dvc.LayerMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
            ImGui::SameLine();
            if (ImGui::SmallButton("All##DecalLayerAll")) {
                dvc.LayerMask = kDefaultDecalLayerMask;
            }
            ImGui::Checkbox("Affect Static Meshes##DecalStatic", &dvc.AffectStaticMeshes);
            ImGui::SameLine();
            ImGui::Checkbox("Affect Skeletal Meshes##DecalSkel", &dvc.AffectSkeletalMeshes);

            if (entity.HasComponent<TransformComponent>()) {
                ImGui::Separator();
                if (ImGui::SmallButton("Orient -Z Down (-Y)##DecalOrientDown")) {
                    const glm::vec3 pos = entity.GetComponent<TransformComponent>().Translation;
                    DecalProjectionHelper::ApplyToEntity(
                        entity, pos, glm::vec3(0.0f, 1.0f, 0.0f), dvc.BoxExtents * 0.5f);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Orient -Z Forward##DecalOrientFwd")) {
                    const glm::vec3 pos = entity.GetComponent<TransformComponent>().Translation;
                    DecalProjectionHelper::ApplyToEntity(
                        entity, pos, glm::vec3(0.0f, 0.0f, 1.0f), dvc.BoxExtents * 0.5f);
                }
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Camera Component
        DrawComponent<CameraComponent>("Camera", entity, [&](CameraComponent& cam) {
            if (m_TogglePilotCameraCallback) {
                const bool isPiloting = m_IsPilotingCameraCallback && m_IsPilotingCameraCallback(entity);
                const char* pilotLabel = isPiloting ? (KITE_ICON_EYE " Eject Camera Pilot") : (KITE_ICON_VIDEO " Pilot Selected Camera");
                if (isPiloting) {
                    if (EditorWidgets::AccentButton(pilotLabel, EditorTheme::AccentBlue, ImVec2(-1.0f, 24.0f))) {
                        m_TogglePilotCameraCallback(entity);
                    }
                } else if (ImGui::Button(pilotLabel, ImVec2(-1.0f, 24.0f))) {
                    m_TogglePilotCameraCallback(entity);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("Look through and position this camera directly with viewport navigation (writes parent-local Transform).");
                }
                ImGui::Spacing();
            }
            if (EditorWidgets::BeginPropertyGrid("CameraGrid", 0.38f)) {
                EditorWidgets::PropertyRow("Projection");
                int projIdx = (cam.Projection == CameraProjectionType::Orthographic) ? 1 : 0;
                const char* projItems[] = { "Perspective", "Orthographic" };
                if (ImGui::Combo("##CameraProjection", &projIdx, projItems, 2)) {
                    cam.Projection = (projIdx == 1) ? CameraProjectionType::Orthographic : CameraProjectionType::Perspective;
                }

                if (cam.Projection == CameraProjectionType::Perspective) {
                    EditorWidgets::PropertyRow("Field of View");
                    if (ImGui::DragFloat("##FOV", &cam.FOV, 0.5f, 10.0f, 150.0f, "%.1f deg")) {
                        cam.FOV = std::isfinite(cam.FOV) ? std::clamp(cam.FOV, 10.0f, 150.0f) : 45.0f;
                    }
                } else {
                    EditorWidgets::PropertyRow("Ortho Size");
                    if (ImGui::DragFloat("##OrthoSize", &cam.OrthoSize, 0.25f, 0.1f, 5000.0f, "%.2f m")) {
                        cam.OrthoSize = std::isfinite(cam.OrthoSize) ? std::clamp(cam.OrthoSize, 0.1f, 5000.0f) : 10.0f;
                    }
                }

                EditorWidgets::PropertyRow("Near Clip");
                if (ImGui::DragFloat("##NearClip", &cam.NearClip, 0.01f, 0.001f, 10.0f, "%.3f m")) {
                    cam.NearClip = std::isfinite(cam.NearClip) ? std::clamp(cam.NearClip, 0.001f, 10.0f) : 0.1f;
                    cam.FarClip = std::max(cam.FarClip, cam.NearClip + 0.1f);
                }
                EditorWidgets::PropertyRow("Far Clip");
                if (ImGui::DragFloat("##FarClip", &cam.FarClip, 1.0f, 1.0f, 10000.0f, "%.1f m")) {
                    cam.FarClip = std::isfinite(cam.FarClip) ? std::clamp(cam.FarClip, std::max(1.0f, cam.NearClip + 0.1f), 10000.0f) : 1000.0f;
                }

                EditorWidgets::PropertyRow("Aspect Mode");
                int aspectIdx = (cam.AspectMode == CameraAspectMode::FixedAspect) ? 1 : 0;
                const char* aspectItems[] = { "Match Viewport", "Fixed Aspect" };
                if (ImGui::Combo("##AspectMode", &aspectIdx, aspectItems, 2)) {
                    cam.AspectMode = (aspectIdx == 1) ? CameraAspectMode::FixedAspect : CameraAspectMode::MatchViewport;
                }
                if (cam.AspectMode == CameraAspectMode::FixedAspect) {
                    EditorWidgets::PropertyRow("Fixed Aspect");
                    if (ImGui::DragFloat("##FixedAspectRatio", &cam.FixedAspectRatio, 0.02f, 0.1f, 10.0f, "%.3f")) {
                        cam.FixedAspectRatio = std::isfinite(cam.FixedAspectRatio)
                            ? std::clamp(cam.FixedAspectRatio, 0.1f, 10.0f)
                            : (16.0f / 9.0f);
                    }
                }

                EditorWidgets::PropertyRow("Primary Camera");
                ImGui::Checkbox("##Primary", &cam.Primary);

                EditorWidgets::PropertyRow("Priority");
                ImGui::DragInt("##Priority", &cam.Priority, 1.0f, -1000, 1000);

                EditorWidgets::PropertyRow("Culling Mask");
                const char* maskPreview = (cam.CullingMask == 0xFFFFFFFFu)
                    ? "Everything"
                    : (cam.CullingMask == 0u ? "Nothing" : "Mixed");
                if (ImGui::BeginCombo("##CullingMask", maskPreview)) {
                    if (ImGui::Selectable("Everything", cam.CullingMask == 0xFFFFFFFFu)) {
                        cam.CullingMask = 0xFFFFFFFFu;
                    }
                    if (ImGui::Selectable("Nothing", cam.CullingMask == 0u)) {
                        cam.CullingMask = 0u;
                    }
                    ImGui::Separator();
                    for (uint32_t i = 0; i < 32u; ++i) {
                        const uint32_t bit = 1u << i;
                        bool enabled = (cam.CullingMask & bit) != 0u;
                        const std::string layerLabel = std::to_string(i) + ": " +
                            (m_LayerNames[i].empty() ? ("Layer " + std::to_string(i)) : m_LayerNames[i]);
                        if (ImGui::Checkbox(layerLabel.c_str(), &enabled)) {
                            if (enabled) cam.CullingMask |= bit;
                            else cam.CullingMask &= ~bit;
                        }
                    }
                    ImGui::EndCombo();
                }

                EditorWidgets::PropertyRow("Viewport Rect");
                if (ImGui::DragFloat4("##ViewportRect", &cam.ViewportRect.x, 0.01f, 0.0f, 1.0f, "%.2f")) {
                    cam.ViewportRect.x = std::clamp(cam.ViewportRect.x, 0.0f, 1.0f);
                    cam.ViewportRect.y = std::clamp(cam.ViewportRect.y, 0.0f, 1.0f);
                    cam.ViewportRect.z = std::clamp(cam.ViewportRect.z, 0.0f, 1.0f - cam.ViewportRect.x);
                    cam.ViewportRect.w = std::clamp(cam.ViewportRect.w, 0.0f, 1.0f - cam.ViewportRect.y);
                }

                EditorWidgets::PropertyRow("Clear Mode");
                int clearIdx = static_cast<int>(cam.ClearMode);
                const char* clearItems[] = { "Color & Depth", "Depth Only", "Don't Clear" };
                if (ImGui::Combo("##ClearMode", &clearIdx, clearItems, 3)) {
                    cam.ClearMode = static_cast<CameraClearMode>(std::clamp(clearIdx, 0, 2));
                }

                EditorWidgets::PropertyRow("Target Texture Id");
                char rtBuf[128] = {};
                std::strncpy(rtBuf, cam.TargetTextureId.c_str(), sizeof(rtBuf) - 1);
                if (ImGui::InputText("##TargetTextureId", rtBuf, sizeof(rtBuf))) {
                    cam.TargetTextureId = rtBuf;
                }
                if (!cam.TargetTextureId.empty()) {
                    EditorWidgets::PropertyRow("Target Size");
                    int dims[2] = {
                        static_cast<int>(std::clamp<uint32_t>(cam.TargetTextureWidth, 16u, 4096u)),
                        static_cast<int>(std::clamp<uint32_t>(cam.TargetTextureHeight, 16u, 4096u))
                    };
                    if (ImGui::DragInt2("##TargetTexSize", dims, 16.0f, 16, 4096)) {
                        cam.TargetTextureWidth = static_cast<uint32_t>(std::clamp(dims[0], 16, 4096));
                        cam.TargetTextureHeight = static_cast<uint32_t>(std::clamp(dims[1], 16, 4096));
                    }
                }

                EditorWidgets::PropertyRow("Blend Time");
                if (ImGui::DragFloat("##BlendTime", &cam.BlendTime, 0.05f, 0.0f, 10.0f, "%.2f s")) {
                    cam.BlendTime = std::isfinite(cam.BlendTime) ? std::clamp(cam.BlendTime, 0.0f, 10.0f) : 0.5f;
                }
                EditorWidgets::PropertyRow("Blend Curve");
                int curveIdx = static_cast<int>(cam.BlendCurve);
                const char* curveItems[] = { "Linear", "SmoothStep", "EaseInOut" };
                if (ImGui::Combo("##BlendCurve", &curveIdx, curveItems, 3)) {
                    cam.BlendCurve = static_cast<CameraBlendCurve>(std::clamp(curveIdx, 0, 2));
                }

                EditorWidgets::PropertyRow("Override Post-Process");
                ImGui::Checkbox("##OverridePostProcess", &cam.OverridePostProcess);
                if (cam.OverridePostProcess) {
                    EditorWidgets::PropertyRow("Override Exposure");
                    ImGui::Checkbox("##OvExposure", &cam.PostProcess.OverrideExposure);
                    if (cam.PostProcess.OverrideExposure) {
                        EditorWidgets::PropertyRow("  Exposure");
                        ImGui::DragFloat("##CamExposure", &cam.PostProcess.Exposure, 0.05f, 0.01f, 32.0f, "%.2f");
                    }
                    EditorWidgets::PropertyRow("Override ToneMap");
                    ImGui::Checkbox("##OvToneMap", &cam.PostProcess.OverrideToneMappingMode);
                    if (cam.PostProcess.OverrideToneMappingMode) {
                        EditorWidgets::PropertyRow("  ToneMap Mode");
                        const char* tmItems[] = { "ACES Filmic", "Reinhard", "Uncharted 2", "Linear Bypass" };
                        int tm = std::clamp(cam.PostProcess.ToneMappingMode, 0, 3);
                        if (ImGui::Combo("##CamTM", &tm, tmItems, 4)) cam.PostProcess.ToneMappingMode = tm;
                    }
                    EditorWidgets::PropertyRow("Override Bloom Int.");
                    ImGui::Checkbox("##OvBloomInt", &cam.PostProcess.OverrideBloomIntensity);
                    if (cam.PostProcess.OverrideBloomIntensity) {
                        EditorWidgets::PropertyRow("  Bloom Intensity");
                        ImGui::DragFloat("##CamBloomInt", &cam.PostProcess.BloomIntensity, 0.05f, 0.0f, 10.0f, "%.2f");
                    }
                    EditorWidgets::PropertyRow("Override Gamma");
                    ImGui::Checkbox("##OvGamma", &cam.PostProcess.OverrideGamma);
                    if (cam.PostProcess.OverrideGamma) {
                        EditorWidgets::PropertyRow("  Gamma");
                        ImGui::DragFloat("##CamGamma", &cam.PostProcess.Gamma, 0.05f, 0.5f, 4.0f, "%.2f");
                    }
                }
                EditorWidgets::EndPropertyGrid();
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Spring Arm Component (UE5 Camera Boom)
        DrawComponent<SpringArmComponent>("Spring Arm", entity, [&](SpringArmComponent& arm) {
            if (EditorWidgets::BeginPropertyGrid("SpringArmGrid", 0.38f)) {
                EditorWidgets::PropertyRow("Target Length");
                if (ImGui::DragFloat("##ArmLen", &arm.TargetLength, 0.1f, 0.0f, 100.0f, "%.2f m")) {
                    arm.TargetLength = std::isfinite(arm.TargetLength) ? std::max(0.0f, arm.TargetLength) : 5.0f;
                    arm.MinLength = std::min(arm.MinLength, arm.TargetLength);
                }
                EditorWidgets::PropertyRow("Min Length");
                if (ImGui::DragFloat("##ArmMinLen", &arm.MinLength, 0.05f, 0.0f, 50.0f, "%.2f m")) {
                    arm.MinLength = std::isfinite(arm.MinLength) ? std::clamp(arm.MinLength, 0.0f, arm.TargetLength) : 0.5f;
                }
                EditorWidgets::PropertyRow("Probe Radius");
                if (ImGui::DragFloat("##ArmProbeRadius", &arm.ProbeRadius, 0.02f, 0.01f, 5.0f, "%.2f m")) {
                    arm.ProbeRadius = std::isfinite(arm.ProbeRadius) ? std::clamp(arm.ProbeRadius, 0.01f, 5.0f) : 0.25f;
                }
                EditorWidgets::PropertyRow("Target Offset");
                ImGui::DragFloat3("##ArmTargetOffset", glm::value_ptr(arm.TargetOffset), 0.05f, -50.0f, 50.0f, "%.2f");
                EditorWidgets::PropertyRow("Socket Offset");
                ImGui::DragFloat3("##ArmSocketOffset", glm::value_ptr(arm.SocketOffset), 0.05f, -50.0f, 50.0f, "%.2f");
                EditorWidgets::PropertyRow("Position Lag");
                if (ImGui::DragFloat("##ArmPosLag", &arm.PositionLagSpeed, 0.25f, 0.0f, 100.0f, "%.1f")) {
                    arm.PositionLagSpeed = std::isfinite(arm.PositionLagSpeed) ? std::max(0.0f, arm.PositionLagSpeed) : 12.0f;
                }
                EditorWidgets::PropertyRow("Rotation Lag");
                if (ImGui::DragFloat("##ArmRotLag", &arm.RotationLagSpeed, 0.25f, 0.0f, 100.0f, "%.1f")) {
                    arm.RotationLagSpeed = std::isfinite(arm.RotationLagSpeed) ? std::max(0.0f, arm.RotationLagSpeed) : 16.0f;
                }
                EditorWidgets::PropertyRow("Extend Rate");
                if (ImGui::DragFloat("##ArmExtendRate", &arm.ExtendRate, 0.1f, 0.0f, 100.0f, "%.2f m/s")) {
                    arm.ExtendRate = std::isfinite(arm.ExtendRate) ? std::max(0.0f, arm.ExtendRate) : 4.0f;
                }
                EditorWidgets::PropertyRow("Collision Test");
                ImGui::Checkbox("##ArmColTest", &arm.DoCollisionTest);
                EditorWidgets::PropertyRow("Collision Mask");
                const char* maskPreview = (arm.CollisionLayerMask == 0xFFFFFFFFu)
                    ? "Everything"
                    : (arm.CollisionLayerMask == 0u ? "Nothing" : "Mixed");
                if (ImGui::BeginCombo("##ArmColMask", maskPreview)) {
                    if (ImGui::Selectable("Everything", arm.CollisionLayerMask == 0xFFFFFFFFu)) {
                        arm.CollisionLayerMask = 0xFFFFFFFFu;
                    }
                    if (ImGui::Selectable("Nothing", arm.CollisionLayerMask == 0u)) {
                        arm.CollisionLayerMask = 0u;
                    }
                    ImGui::Separator();
                    for (uint32_t i = 0; i < 32u; ++i) {
                        const uint32_t bit = 1u << i;
                        bool enabled = (arm.CollisionLayerMask & bit) != 0u;
                        const std::string layerLabel = std::to_string(i) + ": " +
                            (m_LayerNames[i].empty() ? ("Layer " + std::to_string(i)) : m_LayerNames[i]);
                        if (ImGui::Checkbox(layerLabel.c_str(), &enabled)) {
                            if (enabled) arm.CollisionLayerMask |= bit;
                            else arm.CollisionLayerMask &= ~bit;
                        }
                    }
                    ImGui::EndCombo();
                }
                EditorWidgets::PropertyRow("Pawn Control Rot");
                ImGui::Checkbox("##ArmPawnRot", &arm.UsePawnControlRotation);
                EditorWidgets::PropertyRow("Inherit Pitch");
                ImGui::Checkbox("##ArmInhPitch", &arm.InheritPitch);
                EditorWidgets::PropertyRow("Inherit Yaw");
                ImGui::Checkbox("##ArmInhYaw", &arm.InheritYaw);
                EditorWidgets::PropertyRow("Inherit Roll");
                ImGui::Checkbox("##ArmInhRoll", &arm.InheritRoll);
                EditorWidgets::EndPropertyGrid();
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Camera Follow Component
        DrawComponent<CameraFollowComponent>("Camera Follow", entity, [&](CameraFollowComponent& follow) {
            if (EditorWidgets::BeginPropertyGrid("CameraFollowGrid", 0.38f)) {
                auto drawEntityPicker = [&](const char* label, const char* id, UUID& targetUUID) {
                    EditorWidgets::PropertyRow(label);
                    std::string preview = "None";
                    if (static_cast<u64>(targetUUID) != 0 && m_Scene) {
                        Entity target = m_Scene->GetEntityByUUID(targetUUID);
                        preview = target ? target.GetName() : ("Missing (" + std::to_string(static_cast<u64>(targetUUID)) + ")");
                    }
                    if (ImGui::BeginCombo(id, preview.c_str())) {
                        if (ImGui::Selectable("None", static_cast<u64>(targetUUID) == 0)) {
                            targetUUID = UUID(0);
                        }
                        if (m_Scene) {
                            auto view = m_Scene->GetRegistry().view<IDComponent>();
                            for (auto e : view) {
                                if (e == static_cast<entt::entity>(entity)) continue;
                                Entity candidate{ e, m_Scene };
                                const UUID cid = candidate.GetUUID();
                                const bool selected = (cid == targetUUID);
                                const std::string itemLabel = candidate.GetName() + "##" + std::to_string(static_cast<u64>(cid));
                                if (ImGui::Selectable(itemLabel.c_str(), selected)) {
                                    targetUUID = cid;
                                }
                            }
                        }
                        ImGui::EndCombo();
                    }
                };
                drawEntityPicker("Follow Target", "##FollowTarget", follow.FollowTarget);
                drawEntityPicker("Look-At Target", "##LookAtTarget", follow.LookAtTarget);
                EditorWidgets::PropertyRow("Offset");
                ImGui::DragFloat3("##FollowOffset", glm::value_ptr(follow.Offset), 0.1f, -500.0f, 500.0f, "%.2f");
                EditorWidgets::PropertyRow("Look-At Offset");
                ImGui::DragFloat3("##LookAtOffset", glm::value_ptr(follow.LookAtOffset), 0.1f, -500.0f, 500.0f, "%.2f");
                EditorWidgets::PropertyRow("Deadzone Extents");
                if (ImGui::DragFloat3("##Deadzone", glm::value_ptr(follow.DeadzoneExtents), 0.05f, 0.0f, 50.0f, "%.2f")) {
                    follow.DeadzoneExtents = glm::max(follow.DeadzoneExtents, glm::vec3(0.0f));
                }
                EditorWidgets::PropertyRow("Follow Damping");
                if (ImGui::DragFloat("##FollowDamp", &follow.FollowDamping, 0.25f, 0.0f, 100.0f, "%.1f")) {
                    follow.FollowDamping = std::isfinite(follow.FollowDamping) ? std::max(0.0f, follow.FollowDamping) : 8.0f;
                }
                EditorWidgets::PropertyRow("Look-At Damping");
                if (ImGui::DragFloat("##LookAtDamp", &follow.LookAtDamping, 0.25f, 0.0f, 100.0f, "%.1f")) {
                    follow.LookAtDamping = std::isfinite(follow.LookAtDamping) ? std::max(0.0f, follow.LookAtDamping) : 10.0f;
                }
                EditorWidgets::PropertyRow("Offset In Target Space");
                ImGui::Checkbox("##OffsetInTargetSpace", &follow.OffsetInTargetSpace);
                EditorWidgets::EndPropertyGrid();
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Camera Shake Component (Trauma-based Procedural Noise)
        DrawComponent<CameraShakeComponent>("Camera Shake", entity, [&](CameraShakeComponent& shake) {
            if (EditorWidgets::BeginPropertyGrid("CameraShakeGrid", 0.38f)) {
                EditorWidgets::PropertyRow("Trauma");
                ImGui::SliderFloat("##ShakeTrauma", &shake.Trauma, 0.0f, 1.0f, "%.2f");
                EditorWidgets::PropertyRow("Decay Rate");
                if (ImGui::DragFloat("##ShakeDecay", &shake.DecayRate, 0.05f, 0.0f, 20.0f, "%.2f /s")) {
                    shake.DecayRate = std::isfinite(shake.DecayRate) ? std::max(0.0f, shake.DecayRate) : 1.5f;
                }
                EditorWidgets::PropertyRow("Frequency");
                if (ImGui::DragFloat("##ShakeFreq", &shake.Frequency, 0.5f, 0.5f, 100.0f, "%.1f Hz")) {
                    shake.Frequency = std::isfinite(shake.Frequency) ? std::clamp(shake.Frequency, 0.5f, 100.0f) : 18.0f;
                }
                EditorWidgets::PropertyRow("Max Translation");
                if (ImGui::DragFloat("##ShakeTrans", &shake.MaxTranslation, 0.01f, 0.0f, 10.0f, "%.2f m")) {
                    shake.MaxTranslation = std::isfinite(shake.MaxTranslation) ? std::max(0.0f, shake.MaxTranslation) : 0.15f;
                }
                EditorWidgets::PropertyRow("Max Rotation");
                if (ImGui::DragFloat("##ShakeRot", &shake.MaxRotationDeg, 0.1f, 0.0f, 45.0f, "%.1f deg")) {
                    shake.MaxRotationDeg = std::isfinite(shake.MaxRotationDeg) ? std::max(0.0f, shake.MaxRotationDeg) : 2.5f;
                }
                EditorWidgets::PropertyRow("Max FOV Delta");
                ImGui::DragFloat("##ShakeFov", &shake.MaxFovDelta, 0.1f, -30.0f, 30.0f, "%.1f deg");
                EditorWidgets::PropertyRow("Test Impulse");
                if (ImGui::Button("Pulse Trauma (+0.5)##ShakeTest")) {
                    shake.AddTrauma(0.5f);
                }
                EditorWidgets::EndPropertyGrid();
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Volumetric Fog Component (3D Froxel Atmospheric Media)
        DrawComponent<VolumetricFogComponent>("Volumetric Fog", entity, [&](VolumetricFogComponent& vfc) {
            ImGui::Checkbox("Enabled", &vfc.Enabled);
            if (!lightPolicy.Supports(BackendFeature::Compute) ||
                !lightPolicy.Supports(BackendFeature::StorageTextures) ||
                !lightPolicy.Supports(BackendFeature::HDRFormats)) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "3D Froxel Volumetric Fog requires D3D12 or Vulkan with compute & linear HDR targets.");
            } else if (resolvedViewSettings.MSAASamples > 1) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Single-sample pass: Volumetric Fog is disabled while viewport MSAA > 1x.");
            } else if (m_HasActiveRenderSettings && !resolvedViewSettings.EnableVolumetricFog) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Viewport Render FX override currently disables Volumetric Fog.");
            }
            if (ImGui::DragFloat("Density", &vfc.Density, 0.002f, 0.0f, 5.0f, "%.4f 1/m")) {
                vfc.Density = std::isfinite(vfc.Density) ? std::clamp(vfc.Density, 0.0f, 5.0f) : 0.02f;
            }
            inspectTooltip("Base extinction density [0..5] in inverse meters.");
            if (ImGui::DragFloat("Height Falloff", &vfc.HeightFalloff, 0.005f, 0.0f, 5.0f, "%.3f 1/m")) {
                vfc.HeightFalloff = std::isfinite(vfc.HeightFalloff) ? std::clamp(vfc.HeightFalloff, 0.0f, 5.0f) : 0.1f;
            }
            inspectTooltip("Exponential vertical density decay above Y = 0.");
            if (ImGui::SliderFloat("Anisotropy (g)", &vfc.ScatteringAsymmetry, -0.95f, 0.95f, "%.2f")) {
                vfc.ScatteringAsymmetry = std::isfinite(vfc.ScatteringAsymmetry) ? std::clamp(vfc.ScatteringAsymmetry, -0.95f, 0.95f) : 0.7f;
            }
            inspectTooltip("Henyey-Greenstein phase asymmetry (-0.95=backscatter, 0=isotropic, +0.95=forward Mie).");
            if (ImGui::ColorEdit3("Albedo", glm::value_ptr(vfc.Color))) {
                vfc.Color = glm::clamp(vfc.Color, glm::vec3(0.0f), glm::vec3(1.0f));
            }
            inspectTooltip("Single-scattering particle albedo [0..1].");
            if (ImGui::DragFloat("Max Distance", &vfc.MaxDistance, 1.0f, 1.0f, 1000.0f, "%.1f m")) {
                vfc.MaxDistance = std::isfinite(vfc.MaxDistance) ? std::clamp(vfc.MaxDistance, 1.0f, 1000.0f) : 100.0f;
            }
            inspectTooltip("Far depth bound of the 3D froxel frustum grid in meters [1..1000].");
            if (ImGui::DragFloat("Intensity", &vfc.Intensity, 0.05f, 0.0f, 10.0f, "%.2f")) {
                vfc.Intensity = std::isfinite(vfc.Intensity) ? std::clamp(vfc.Intensity, 0.0f, 10.0f) : 1.0f;
            }
            inspectTooltip("Scales the density of the scene fog. The Editor viewport can override its visibility.");
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // DDGI Probe Grid Component (Experimental Dynamic Diffuse GI)
        DrawComponent<DDGIProbeGridComponent>("DDGI Probe Grid (Experimental)", entity, [&](DDGIProbeGridComponent& ddgi) {
            ImGui::Checkbox("Enabled", &ddgi.Enabled);
            if (!lightPolicy.Supports(BackendFeature::Compute) ||
                !lightPolicy.Supports(BackendFeature::StorageTextures)) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Experimental DDGI requires D3D12 or Vulkan with compute & storage textures.");
            } else if (resolvedViewSettings.MSAASamples > 1) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                    "Single-sample pass: DDGI diffuse GI is disabled while viewport MSAA > 1x.");
            } else if (m_HasActiveRenderSettings && !resolvedViewSettings.EnableDDGI) {
                ImGui::TextDisabled("Experimental DDGI is disabled by current viewport Render FX / preset.");
            }
            if (ImGui::DragInt3("Grid Dimensions", glm::value_ptr(ddgi.GridDimensions), 1.0f, 1, 64)) {
                ddgi.GridDimensions = glm::clamp(ddgi.GridDimensions, glm::ivec3(1), glm::ivec3(64));
            }
            inspectTooltip("Probe count along X, Y, Z axes (capped by 16384 total probes).");
            if (ImGui::DragFloat3("Grid Spacing", glm::value_ptr(ddgi.GridSpacing), 0.1f, 0.05f, 100.0f, "%.2f m")) {
                ddgi.GridSpacing = glm::clamp(ddgi.GridSpacing, glm::vec3(0.05f), glm::vec3(100.0f));
            }
            inspectTooltip("World-space interval between neighboring probes in meters.");
            ImGui::DragFloat3("Grid Origin", glm::value_ptr(ddgi.GridOrigin), 0.1f, -5000.0f, 5000.0f, "%.2f m");
            inspectTooltip("Local origin offset of probe (0,0,0) relative to this entity's transform.");
            if (ImGui::DragFloat("Energy Multiplier", &ddgi.EnergyMultiplier, 0.05f, 0.0f, 10.0f, "%.2f")) {
                ddgi.EnergyMultiplier = std::isfinite(ddgi.EnergyMultiplier) ? std::clamp(ddgi.EnergyMultiplier, 0.0f, 10.0f) : 1.0f;
            }
            inspectTooltip("Multi-bounce diffuse irradiance intensity scale [0..10].");
            if (ImGui::SliderFloat("Hysteresis", &ddgi.Hysteresis, 0.0f, 0.99f, "%.2f")) {
                ddgi.Hysteresis = std::isfinite(ddgi.Hysteresis) ? std::clamp(ddgi.Hysteresis, 0.0f, 0.99f) : 0.9f;
            }
            inspectTooltip("Temporal blend weight [0..0.99] suppressing irradiance flicker across recaptures.");
            if (ImGui::SliderFloat("Update Fraction", &ddgi.UpdateFraction, 0.01f, 1.0f, "%.2f")) {
                ddgi.UpdateFraction = std::isfinite(ddgi.UpdateFraction) ? std::clamp(ddgi.UpdateFraction, 0.01f, 1.0f) : 0.25f;
            }
            inspectTooltip("Target fraction of grid probes scheduled per update batch.");
            ddgi.MaxProbesPerFrame = std::clamp(
                ddgi.MaxProbesPerFrame, 1, static_cast<int>(DDGIContract::HardMaxProbesPerFrame));
            ImGui::SliderInt("Max Probes / Frame", &ddgi.MaxProbesPerFrame, 1,
                static_cast<int>(DDGIContract::HardMaxProbesPerFrame));
            inspectTooltip("Strict per-frame ceiling on recaptured probes.");
            if (ImGui::DragFloat("View Bias", &ddgi.ViewBias, 0.01f, 0.0f, 2.0f, "%.3f m")) {
                ddgi.ViewBias = std::isfinite(ddgi.ViewBias) ? std::clamp(ddgi.ViewBias, 0.0f, 2.0f) : 0.15f;
            }
            inspectTooltip("Sampling offset toward camera to mitigate light leaking through thin walls.");
            if (ImGui::DragFloat("Normal Bias", &ddgi.NormalBias, 0.01f, 0.0f, 2.0f, "%.3f m")) {
                ddgi.NormalBias = std::isfinite(ddgi.NormalBias) ? std::clamp(ddgi.NormalBias, 0.0f, 2.0f) : 0.08f;
            }
            inspectTooltip("Sampling offset along surface normal before Chebyshev visibility test.");
            const auto budget = DDGIContract::EstimateMemoryBudget(
                ddgi.GridDimensions, static_cast<uint32_t>(ddgi.MaxProbesPerFrame), false);
            if (budget.Extent.Valid) {
                const double mib = static_cast<double>(budget.TotalLogicalBytes) / (1024.0 * 1024.0);
                ImGui::TextDisabled("Probes: %u | Irradiance: %ux%u | Distance: %ux%u | Est: %.2f MiB",
                    budget.Extent.ProbeCount,
                    budget.Extent.IrradianceWidth, budget.Extent.IrradianceHeight,
                    budget.Extent.DistanceWidth, budget.Extent.DistanceHeight,
                    mib);
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                    "Invalid grid dimensions (max %u probes, max %u atlas extent).",
                    DDGIContract::MaxProbeCount, DDGIContract::MaxAtlasDimension);
            }
        }, /*canRemove=*/ true, nullptr, /*canReset=*/ true);

        // Script Stack Component
        DrawComponent<ScriptStackComponent>("Script Stack", entity, [&](ScriptStackComponent& stack) {
            const auto& registeredScripts = ScriptRegistry::GetScripts();
            std::vector<std::string> scriptNames;
            scriptNames.reserve(registeredScripts.size());
            for (const auto& [name, _] : registeredScripts) {
                scriptNames.push_back(name);
            }
            std::sort(scriptNames.begin(), scriptNames.end());

            int slotIndexToRemove = -1;
            for (size_t slotIdx = 0; slotIdx < stack.Slots.size(); ++slotIdx) {
                auto& slot = stack.Slots[slotIdx];
                ImGui::PushID(static_cast<int>(slotIdx));
                ImGui::Separator();

                std::string header = "Slot " + std::to_string(slotIdx) + ": " +
                                     (slot.ScriptName.empty() ? "[ Unbound ]" : slot.ScriptName);
                bool openSlot = ImGui::TreeNodeEx("##SlotHeader", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap, "%s", header.c_str());

                ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24.0f);
                if (ImGui::SmallButton("X##RemoveSlot")) {
                    slotIndexToRemove = static_cast<int>(slotIdx);
                }

                if (openSlot) {
                    if (ImGui::Checkbox("Enabled", &slot.Enabled)) {
                        NotifyScriptSlotMutated();
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(120.0f);
                    if (ImGui::DragInt("Order", &slot.ExecutionOrder, 1.0f)) {
                        NotifyScriptSlotMutated();
                    }

                    ImGui::Text("Script Class:");
                    ImGui::SameLine();
                    std::string currentScript = slot.ScriptName.empty() ? "[ Unbound ]" : slot.ScriptName;
                    if (ImGui::BeginCombo("##ScriptClassCombo", currentScript.c_str())) {
                        for (const auto& name : scriptNames) {
                            bool isSelected = (slot.ScriptName == name);
                            if (ImGui::Selectable(name.c_str(), isSelected)) {
                                slot.Bind(name, false);
                                NotifyScriptSlotMutated();
                            }
                            if (isSelected) {
                                ImGui::SetItemDefaultFocus();
                            }
                        }
                        ImGui::EndCombo();
                    }

                    // Drag & Drop Script Target Area
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.28f, 0.42f, 0.70f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.38f, 0.58f, 0.90f));
                    std::string dropBtnLabel = "Drop Script (.hpp) Here: " + (slot.ScriptName.empty() ? "None" : slot.ScriptName);
                    ImGui::Button(dropBtnLabel.c_str(), ImVec2(-1.0f, 24.0f));
                    ImGui::PopStyleColor(2);

                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                            const char* pathStr = static_cast<const char*>(payload->Data);
                            std::filesystem::path p(pathStr);
                            std::string ext = p.extension().string();
                            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                            if (ext == ".hpp" || ext == ".h" || ext == ".cpp") {
                                std::string scriptName = ScriptRegistry::ResolveScriptNameFromSourceFile(p);
                                slot.Bind(scriptName, false);
                                NotifyScriptSlotMutated();
                                KITE_INFO("Bound Script '{0}' to Entity via Inspector drop", scriptName);
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }

                    const auto* meta = ScriptRegistry::GetMetadata(slot.ScriptName);
                    auto* liveInstance = slot.GetInstance();
                    if (meta && !meta->Fields.empty()) {
                        ImGui::Spacing();
                        ImGui::TextColored(ImVec4(0.40f, 0.85f, 0.95f, 1.0f), "Exposed Fields (%zu):", meta->Fields.size());

                        for (const auto& field : meta->Fields) {
                            std::string label = field.Name + "##" + field.Name;
                            switch (field.Type) {
                            case ScriptFieldType::Float: {
                                float val = slot.FloatFields[field.Name];
                                bool changed = (field.Min < field.Max)
                                    ? ImGui::SliderFloat(label.c_str(), &val, field.Min, field.Max, "%.2f")
                                    : ImGui::DragFloat(label.c_str(), &val, 0.1f);
                                if (changed) {
                                    slot.FloatFields[field.Name] = val;
                                    if (liveInstance) field.SetValue(liveInstance, val);
                                }
                                if (!field.Tooltip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", field.Tooltip.c_str());
                                break;
                            }
                            case ScriptFieldType::Int: {
                                int val = slot.IntFields[field.Name];
                                bool changed = (field.Min < field.Max)
                                    ? ImGui::SliderInt(label.c_str(), &val, static_cast<int>(field.Min), static_cast<int>(field.Max))
                                    : ImGui::DragInt(label.c_str(), &val, 1.0f);
                                if (changed) {
                                    slot.IntFields[field.Name] = val;
                                    if (liveInstance) field.SetValue(liveInstance, val);
                                }
                                if (!field.Tooltip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", field.Tooltip.c_str());
                                break;
                            }
                            case ScriptFieldType::Bool: {
                                bool val = slot.BoolFields[field.Name];
                                if (ImGui::Checkbox(label.c_str(), &val)) {
                                    slot.BoolFields[field.Name] = val;
                                    if (liveInstance) field.SetValue(liveInstance, val);
                                }
                                if (!field.Tooltip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", field.Tooltip.c_str());
                                break;
                            }
                            case ScriptFieldType::Vec3: {
                                glm::vec3 val = slot.Vec3Fields[field.Name];
                                if (ImGui::DragFloat3(label.c_str(), glm::value_ptr(val), 0.1f)) {
                                    slot.Vec3Fields[field.Name] = val;
                                    if (liveInstance) field.SetValue(liveInstance, val);
                                }
                                if (!field.Tooltip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", field.Tooltip.c_str());
                                break;
                            }
                            case ScriptFieldType::String: {
                                std::string& val = slot.StringFields[field.Name];
                                char buf[256];
                                std::memset(buf, 0, sizeof(buf));
                                std::strncpy(buf, val.c_str(), sizeof(buf) - 1);
                                if (ImGui::InputText(label.c_str(), buf, sizeof(buf))) {
                                    val = buf;
                                    if (liveInstance) field.SetValue(liveInstance, val);
                                }
                                if (!field.Tooltip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", field.Tooltip.c_str());
                                break;
                            }
                            case ScriptFieldType::EntityRef: {
                                UUID targetUUID = slot.EntityFields[field.Name];
                                std::string targetTag = "(None)";
                                if (m_Scene && static_cast<uint64_t>(targetUUID) != 0) {
                                    auto targetEnt = m_Scene->GetEntityByUUID(targetUUID);
                                    if (targetEnt) {
                                        targetTag = targetEnt.GetName() + " (" + std::to_string(static_cast<uint64_t>(targetUUID)) + ")";
                                    } else {
                                        targetTag = "Missing Entity (" + std::to_string(static_cast<uint64_t>(targetUUID)) + ")";
                                    }
                                }

                                ImGui::Columns(2);
                                ImGui::SetColumnWidth(0, 100.0f);
                                ImGui::Text("%s", field.Name.c_str());
                                ImGui::NextColumn();

                                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.18f, 0.22f, 1.0f));
                                ImGui::Button(targetTag.c_str(), ImVec2(-25.0f, 0.0f));
                                ImGui::PopStyleColor();

                                if (ImGui::BeginDragDropTarget()) {
                                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                                        uint64_t droppedUUID = *static_cast<const uint64_t*>(payload->Data);
                                        slot.EntityFields[field.Name] = droppedUUID;
                                        if (liveInstance) field.SetValue(liveInstance, UUID(droppedUUID));
                                    }
                                    ImGui::EndDragDropTarget();
                                }

                                ImGui::SameLine();
                                if (ImGui::Button("X", ImVec2(20.0f, 0.0f))) {
                                    slot.EntityFields[field.Name] = 0;
                                    if (liveInstance) field.SetValue(liveInstance, UUID(0));
                                }
                                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clear entity reference");
                                ImGui::Columns(1);
                                if (!field.Tooltip.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", field.Tooltip.c_str());
                                break;
                            }
                            default:
                                break;
                            }
                        }

                        ImGui::Spacing();
                        if (ImGui::Button("Reset Defaults")) {
                            slot.ResetFieldsToDefaults();
                            if (slot.GetInstance()) {
                                slot.SyncFieldsToInstance();
                            }
                        }
                    } else if (!slot.ScriptName.empty()) {
                        ImGui::TextDisabled("No reflected fields registered for '%s'.", slot.ScriptName.c_str());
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
                if (m_Scene) {
                    m_Scene->GetUIDataContext().UnregisterActionsByOwner(removed.SlotID);
                }
                stack.Slots.erase(stack.Slots.begin() + slotIndexToRemove);
                NotifyScriptSlotMutated();
            }

            ImGui::Separator();
            if (ImGui::Button("+ Add Script Slot", ImVec2(-1.0f, 0.0f))) {
                const std::string defaultName = scriptNames.empty() ? "NativeScript" : scriptNames.front();
                stack.AddScript(defaultName);
            }
        }, /*canRemove=*/ true, [&](ScriptStackComponent& stack) {
            for (auto& slot : stack.Slots) {
                if (auto* instance = slot.GetInstance()) {
                    if (slot.ActiveEnabled) instance->OnDisable();
                    instance->OnDestroy();
                    slot.DestroyInstance();
                }
                if (m_Scene) {
                    m_Scene->GetUIDataContext().UnregisterActionsByOwner(slot.SlotID);
                }
            }
        });

        // Audio Listener Component
        DrawComponent<AudioListenerComponent>("Audio Listener", entity, [&](AudioListenerComponent& alc) {
            ImGui::Checkbox("Active Listener", &alc.Active);
            ImGui::SameLine();
            if (alc.Active) {
                ImGui::TextColored(ImVec4(0.25f, 0.85f, 0.45f, 1.0f), "[ Listening ]");
            } else {
                ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "[ Muted ]");
            }
            ImGui::TextDisabled("Listens to 3D spatial sounds from active camera/entity perspective.");
        }, /*canRemove=*/ true);

        // Audio Source Component
        DrawComponent<AudioSourceComponent>("Audio Source", entity, [&](AudioSourceComponent& asc) {
            // 1. Audio Asset Slot with Drag & Drop
            ImGui::Text("Audio Clip:");
            std::string displayName = asc.AssetPath.empty()
                ? "(None - Drop .wav / .mp3 here)"
                : std::filesystem::path(asc.AssetPath).filename().string();

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.22f, 0.28f, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.32f, 0.42f, 0.95f));
            ImGui::Button(displayName.c_str(), ImVec2(-32.0f, 26.0f));
            ImGui::PopStyleColor(2);

            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    std::filesystem::path p(pathStr);
                    std::string ext = p.extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return (char)std::tolower(c); });
                    if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") {
                        asc.AssetPath = p.string();
                        StopAudioPreview();
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImGui::SameLine();
            if (ImGui::Button("X##ClearAudio", ImVec2(24.0f, 26.0f))) {
                asc.AssetPath.clear();
                StopAudioPreview();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clear Audio Clip");

            // 2. Interactive Preview Controls (Play, Pause, Stop)
            ImGui::Spacing();
            ImGui::TextDisabled("Editor Preview Controls:");
            bool isPreviewing = m_EditorPreviewAudioSource && m_EditorPreviewAudioSource->IsPlaying() && m_EditorPreviewPath == asc.AssetPath;

            if (isPreviewing) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.2f, 0.7f, 0.4f, 1.0f));
            }
            if (ImGui::Button(isPreviewing ? "Playing..." : "Play Preview", ImVec2(100.0f, 24.0f))) {
                if (!asc.AssetPath.empty()) {
                    if (!m_EditorPreviewAudioSource) {
                        m_EditorPreviewAudioSource = std::make_shared<AudioSource>();
                    }
                    if (m_EditorPreviewPath != asc.AssetPath) {
                        if (m_EditorPreviewAudioSource->Load(asc.AssetPath)) {
                            m_EditorPreviewPath = asc.AssetPath;
                        }
                    }
                    if (m_EditorPreviewAudioSource) {
                        m_EditorPreviewAudioSource->SetVolume(asc.Volume);
                        m_EditorPreviewAudioSource->SetPitch(asc.Pitch);
                        m_EditorPreviewAudioSource->SetLooping(asc.Loop);
                        m_EditorPreviewAudioSource->Play();
                    }
                }
            }
            if (isPreviewing) {
                ImGui::PopStyleColor();
            }

            ImGui::SameLine();
            if (ImGui::Button("Pause", ImVec2(60.0f, 24.0f))) {
                if (m_EditorPreviewAudioSource) m_EditorPreviewAudioSource->Pause();
            }

            ImGui::SameLine();
            if (ImGui::Button("Stop", ImVec2(60.0f, 24.0f))) {
                StopAudioPreview();
            }

            // 3. Audio Parameters
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (ImGui::SliderFloat("Volume", &asc.Volume, 0.0f, 1.0f, "%.2f")) {
                if (m_EditorPreviewAudioSource && m_EditorPreviewPath == asc.AssetPath) {
                    m_EditorPreviewAudioSource->SetVolume(asc.Volume);
                }
                if (asc.Source) {
                    asc.Source->SetVolume(asc.Volume);
                }
            }

            if (ImGui::SliderFloat("Pitch", &asc.Pitch, 0.1f, 3.0f, "%.2f")) {
                if (m_EditorPreviewAudioSource && m_EditorPreviewPath == asc.AssetPath) {
                    m_EditorPreviewAudioSource->SetPitch(asc.Pitch);
                }
                if (asc.Source) {
                    asc.Source->SetPitch(asc.Pitch);
                }
            }

            ImGui::Checkbox("Looping", &asc.Loop);
            ImGui::SameLine();
            ImGui::Checkbox("Play On Awake", &asc.PlayOnAwake);

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // 4. 3D Spatial Audio Settings
            ImGui::Checkbox("3D Spatialized", &asc.Spatialized);
            if (asc.Spatialized) {
                const char* attenuationModels[] = { "Inverse", "Linear", "Exponential" };
                int currentModel = static_cast<int>(asc.Attenuation);
                if (ImGui::Combo("Attenuation Model", &currentModel, attenuationModels, IM_ARRAYSIZE(attenuationModels))) {
                    asc.Attenuation = static_cast<AttenuationModel>(currentModel);
                    if (asc.Source) asc.Source->SetAttenuationModel(asc.Attenuation);
                }

                if (ImGui::DragFloat("Min Distance", &asc.MinDistance, 0.2f, 0.1f, 100.0f, "%.1f m")) {
                    asc.MinDistance = glm::max(0.1f, asc.MinDistance);
                    if (asc.Source) asc.Source->SetMinDistance(asc.MinDistance);
                }
                if (ImGui::DragFloat("Max Distance", &asc.MaxDistance, 1.0f, asc.MinDistance + 0.1f, 1000.0f, "%.1f m")) {
                    asc.MaxDistance = glm::max(asc.MinDistance + 0.1f, asc.MaxDistance);
                    if (asc.Source) asc.Source->SetMaxDistance(asc.MaxDistance);
                }
                if (ImGui::DragFloat("Roll-Off Factor", &asc.RollOff, 0.05f, 0.0f, 10.0f, "%.2f")) {
                    if (asc.Source) asc.Source->SetRollOff(asc.RollOff);
                }

                if (ImGui::CollapsingHeader("Directional Cone Settings")) {
                    if (ImGui::SliderFloat("Inner Angle", &asc.InnerAngle, 0.0f, 360.0f, "%.0f deg") ||
                        ImGui::SliderFloat("Outer Angle", &asc.OuterAngle, 0.0f, 360.0f, "%.0f deg") ||
                        ImGui::SliderFloat("Outer Gain", &asc.OuterGain, 0.0f, 1.0f, "%.2f")) {
                        if (asc.Source) {
                            asc.Source->SetCone(glm::radians(asc.InnerAngle), glm::radians(asc.OuterAngle), asc.OuterGain);
                        }
                    }
                    if (ImGui::DragFloat("Doppler Factor", &asc.DopplerFactor, 0.05f, 0.0f, 5.0f, "%.2f")) {
                        if (asc.Source) asc.Source->SetDopplerFactor(asc.DopplerFactor);
                    }
                }
            }
        }, /*canRemove=*/ true);

        // VFX Component
        DrawComponent<VFXComponent>(
            "VFX Component", entity,
            [&](VFXComponent &vfx) {
                Scene* scene = entity.GetScene();
                auto* vfxSys = scene ? &scene->GetVFXSystem() : nullptr;

                // Open in VFX Studio Button
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.35f, 0.15f, 0.85f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.45f, 0.25f, 1.0f));
                if (ImGui::Button("Open in VFX Studio", ImVec2(ImGui::GetContentRegionAvail().x, 26.0f))) {
                    if (m_OnOpenVFXEditorCallback) {
                        m_OnOpenVFXEditorCallback(entity);
                    }
                }
                ImGui::PopStyleColor(2);
                ImGui::Spacing();

                // Live Playback & Testing Bar
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.2f, 0.5f, 0.8f, 0.8f));
                if (ImGui::Button(vfx.Active ? "Pause Emitter" : "Play Emitter", ImVec2(100.0f, 24.0f))) {
                    vfx.Active = !vfx.Active;
                    if (vfxSys) {
                        vfxSys->EnsureInstance(*scene, static_cast<entt::entity>(entity));
                        if (vfx.Active) vfxSys->Play(vfx.RuntimeHandle);
                        else vfxSys->Stop(vfx.RuntimeHandle);
                    }
                }
                ImGui::PopStyleColor();
                ImGui::SameLine();
                if (ImGui::Button("Reset", ImVec2(60.0f, 24.0f)) && vfxSys) {
                    vfxSys->Reset(vfx.RuntimeHandle);
                }
                ImGui::SameLine();
                if (ImGui::Button("Burst 25", ImVec2(75.0f, 24.0f)) && vfxSys) {
                    vfxSys->EnsureInstance(*scene, static_cast<entt::entity>(entity));
                    vfxSys->EmitBurst(vfx.RuntimeHandle, 25);
                }
                ImGui::SameLine();
                if (ImGui::Button("Burst 100", ImVec2(75.0f, 24.0f)) && vfxSys) {
                    vfxSys->EnsureInstance(*scene, static_cast<entt::entity>(entity));
                    vfxSys->EmitBurst(vfx.RuntimeHandle, 100);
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
                if (ImGui::DragFloat("Max Render Distance", &vfx.MaxRenderDistance, 1.0f, 0.0f, 5000.0f, "%.1f m (0=Default)")) {
                    vfx.MaxRenderDistance = std::max(0.0f, vfx.MaxRenderDistance);
                }
                const char* offscreenModes[] = { "Pause And Hold", "Sleep After Drain" };
                int offscreenIdx = static_cast<int>(vfx.OffscreenPolicy);
                if (ImGui::Combo("Offscreen Policy", &offscreenIdx, offscreenModes, IM_ARRAYSIZE(offscreenModes))) {
                    vfx.OffscreenPolicy = static_cast<VFXOffscreenPolicy>(offscreenIdx);
                }
                ImGui::DragInt("Priority", &vfx.Priority, 1, -100, 100);

                if (vfx.BindingMode == VFXBindingMode::Reference) {
                    ImGui::TextWrapped("Shared effect: %s (UUID %llu)", vfx.AssetPath.c_str(),
                                       static_cast<unsigned long long>(vfx.EffectAsset));
                    if (vfx.MissingAssetError && !vfx.LastDiagnostic.empty()) {
                        ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "%s", vfx.LastDiagnostic.c_str());
                    } else if (!vfx.LastDiagnostic.empty()) {
                        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.25f, 1.0f), "%s", vfx.LastDiagnostic.c_str());
                    }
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
                    if (ImGui::Button("Reload Shared Effect") && vfxSys) {
                        vfxSys->ReloadAsset(*scene, vfx.EffectAsset, vfx.AssetPath);
                    }
                }

                // Exposed Blackboard Parameters & Instance Overrides (M20-02.2)
                {
                    const auto* inst = vfxSys ? vfxSys->GetEntityInstance(*scene, static_cast<entt::entity>(entity)) : nullptr;
                    const ParticleEffectDefinition* authoredSrc = nullptr;
                    if (vfx.BindingMode == VFXBindingMode::Reference) {
                        if (inst && inst->SharedRecord) authoredSrc = &inst->SharedRecord->Definition;
                    } else {
                        authoredSrc = &vfx.InlineDefinition;
                    }
                    if (authoredSrc && !authoredSrc->ExposedParameters.empty() &&
                        ImGui::TreeNodeEx("Exposed Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
                        for (const auto& param : authoredSrc->ExposedParameters) {
                            ImGui::PushID(param.ParamId.c_str());
                            VFXTypedValue currentVal = param.DefaultValue;
                            bool isOverridden = false;
                            for (const auto& ov : vfx.ParameterOverrides) {
                                if (ov.ParamId == param.ParamId && ov.Value.Type == param.Type) {
                                    currentVal = ov.Value;
                                    isOverridden = true;
                                    break;
                                }
                            }
                            const char* label = param.DisplayName.empty() ? param.ParamId.c_str() : param.DisplayName.c_str();
                            bool edited = false;
                            switch (param.Type) {
                                case VFXValueType::Bool:
                                    edited = ImGui::Checkbox(label, &currentVal.BoolVal);
                                    break;
                                case VFXValueType::Int: {
                                    int v = currentVal.IntVal;
                                    if (param.HasRange)
                                        edited = ImGui::SliderInt(label, &v, static_cast<int>(param.MinRange), static_cast<int>(param.MaxRange));
                                    else
                                        edited = ImGui::DragInt(label, &v);
                                    if (edited) currentVal.IntVal = v;
                                    break;
                                }
                                case VFXValueType::Float:
                                    if (param.HasRange)
                                        edited = ImGui::SliderFloat(label, &currentVal.VecVal.x, param.MinRange, param.MaxRange);
                                    else
                                        edited = ImGui::DragFloat(label, &currentVal.VecVal.x, 0.05f);
                                    break;
                                case VFXValueType::Vec2:
                                    edited = ImGui::DragFloat2(label, &currentVal.VecVal.x, 0.05f);
                                    break;
                                case VFXValueType::Vec3:
                                    edited = ImGui::DragFloat3(label, &currentVal.VecVal.x, 0.05f);
                                    break;
                                case VFXValueType::Vec4:
                                    edited = ImGui::DragFloat4(label, &currentVal.VecVal.x, 0.05f);
                                    break;
                                case VFXValueType::Color:
                                    edited = ImGui::ColorEdit4(label, &currentVal.VecVal.x);
                                    break;
                            }
                            if (edited) {
                                if (vfxSys) vfxSys->SetParameterOverride(*scene, static_cast<entt::entity>(entity), param.ParamId, currentVal);
                                else vfx.SetParameterOverride(param.ParamId, currentVal);
                            }
                            if (isOverridden) {
                                ImGui::SameLine();
                                if (ImGui::SmallButton("Reset")) {
                                    if (vfxSys) vfxSys->ResetParameterOverride(*scene, static_cast<entt::entity>(entity), param.ParamId);
                                    else vfx.ClearParameterOverride(param.ParamId);
                                }
                            }
                            ImGui::PopID();
                        }
                        ImGui::TreePop();
                    }
                }

                const bool isReference = (vfx.BindingMode == VFXBindingMode::Reference);
                ImGui::BeginDisabled(isReference);
                if (!isReference && vfx.InlineDefinition.Emitters.empty()) {
                    EmitterDefinition base;
                    base.Id = "emitter-0";
                    base.Name = "Base Emitter";
                    base.Config = ParticleEmitterConfig::CreateNeutral();
                    vfx.InlineDefinition.Emitters.push_back(std::move(base));
                }
                if (!isReference && !vfx.InlineDefinition.Emitters.empty()) {
                    auto& emitterDef = vfx.InlineDefinition.Emitters.front();
                    auto& cfg = emitterDef.Config;
                    const auto previousConfig = cfg;
                    const auto previousTexture = emitterDef.Resources.TexturePath;

                    const char* spaceModes[] = {"World Space", "Local Space"};
                    int currentSpace = (cfg.SimulationSpace == ParticleSimulationSpace::Local) ? 1 : 0;
                    if (ImGui::Combo("Simulation Space", &currentSpace, spaceModes, IM_ARRAYSIZE(spaceModes))) {
                        cfg.SimulationSpace = (currentSpace == 1) ? ParticleSimulationSpace::Local
                                                                  : ParticleSimulationSpace::World;
                    }

                    if (ImGui::TreeNodeEx("Presets (Quick Setup)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        auto PresetBtn = [&](const char* label, const ParticleEmitterConfig& presetCfg) {
                            if (ImGui::Button(label, ImVec2(ImGui::GetContentRegionAvail().x * 0.48f, 24.0f))) {
                                cfg = presetCfg;
                                if (vfxSys) vfxSys->RebuildInstance(*scene, static_cast<entt::entity>(entity));
                            }
                        };
                        PresetBtn("Fire", ParticleEmitterConfig::CreateFire());
                        ImGui::SameLine();
                        PresetBtn("Smoke", ParticleEmitterConfig::CreateSmoke());
                        PresetBtn("Sparks", ParticleEmitterConfig::CreateSparks());
                        ImGui::SameLine();
                        PresetBtn("Tire Burnout", ParticleEmitterConfig::CreateTireBurnout());
                        PresetBtn("Dirt Rooster", ParticleEmitterConfig::CreateDustTrail());
                        ImGui::SameLine();
                        PresetBtn("Backfire", ParticleEmitterConfig::CreateExhaustBackfire());
                        ImGui::TreePop();
                    }

                    if (ImGui::TreeNodeEx("Lifecycle & Spawning", ImGuiTreeNodeFlags_DefaultOpen)) {
                        int maxP = static_cast<int>(cfg.MaxParticles);
                        if (ImGui::DragInt("Max Particles (Pool)", &maxP, 50, 10, 50000)) {
                            cfg.MaxParticles = static_cast<uint32_t>(std::max(10, maxP));
                        }
                        ImGui::DragFloat("Emission Rate (P/sec)", &cfg.EmissionRate, 1.0f, 0.0f, 2000.0f, "%.1f");
                        ImGui::DragFloatRange2("Lifetime (sec)", &cfg.Lifetime.Min, &cfg.Lifetime.Max, 0.05f, 0.05f, 30.0f, "Min: %.2f", "Max: %.2f");
                        ImGui::DragFloatRange2("Speed (m/s)", &cfg.InitialSpeed.Min, &cfg.InitialSpeed.Max, 0.1f, 0.0f, 100.0f, "Min: %.1f", "Max: %.1f");
                        ImGui::DragFloat("Gravity Modifier", &cfg.GravityModifier, 0.05f, -10.0f, 10.0f, "%.2fx");
                        ImGui::SliderFloat("Drag", &cfg.Drag, 0.0f, 1.0f, "%.2f");
                        ImGui::TreePop();
                    }

                    if (ImGui::TreeNodeEx("Emitter Shape", ImGuiTreeNodeFlags_DefaultOpen)) {
                        const char* shapeTypes[] = {"Point", "Sphere", "Box", "Cone", "Directional"};
                        int currentShape = static_cast<int>(cfg.Shape.Type);
                        if (ImGui::Combo("Shape Type", &currentShape, shapeTypes, IM_ARRAYSIZE(shapeTypes))) {
                            cfg.Shape.Type = static_cast<ParticleEmitterShapeType>(currentShape);
                        }
                        switch (cfg.Shape.Type) {
                        case ParticleEmitterShapeType::Sphere:
                            ImGui::DragFloat("Sphere Radius", &cfg.Shape.Radius, 0.05f, 0.01f, 50.0f, "%.2f m");
                            ImGui::Checkbox("Surface Shell Only", &cfg.Shape.SurfaceOnly);
                            break;
                        case ParticleEmitterShapeType::Box:
                            ImGui::DragFloat3("Box Half-Extents", glm::value_ptr(cfg.Shape.BoxExtents), 0.05f, 0.01f, 50.0f, "%.2f m");
                            ImGui::Checkbox("Surface Shell Only", &cfg.Shape.SurfaceOnly);
                            break;
                        case ParticleEmitterShapeType::Cone:
                            ImGui::DragFloat("Cone Angle (Rad)", &cfg.Shape.ConeAngle, 0.02f, 0.01f, 1.57f, "%.2f rad");
                            ImGui::DragFloat("Cone Base Radius", &cfg.Shape.Radius, 0.05f, 0.0f, 20.0f, "%.2f m");
                            break;
                        case ParticleEmitterShapeType::Line:
                            ImGui::DragFloat("Line Length", &cfg.Shape.LineLength, 0.05f, 0.01f, 50.0f, "%.2f m");
                            break;
                        default:
                            break;
                        }
                        ImGui::TreePop();
                    }

                    if (ImGui::TreeNodeEx("Curves (Size & Color/Alpha)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::DragFloatRange2("Start Size Range", &cfg.StartSize.Min, &cfg.StartSize.Max, 0.02f, 0.01f, 20.0f, "Min: %.2f", "Max: %.2f");
                        ImGui::DragFloatRange2("End Size Range", &cfg.EndSize.Min, &cfg.EndSize.Max, 0.02f, 0.01f, 20.0f, "Min: %.2f", "Max: %.2f");
                        ImGui::ColorEdit4("Start Color & Alpha", glm::value_ptr(cfg.ColorOverLifetime.StartColor), ImGuiColorEditFlags_AlphaBar);
                        ImGui::ColorEdit4("End Color & Alpha", glm::value_ptr(cfg.ColorOverLifetime.EndColor), ImGuiColorEditFlags_AlphaBar);
                        ImGui::DragFloatRange2("Angular Velocity", &cfg.AngularVelocity.Min, &cfg.AngularVelocity.Max, 0.1f, -20.0f, 20.0f, "Min: %.2f", "Max: %.2f");
                        ImGui::TreePop();
                    }

                    if (ImGui::TreeNodeEx("Texture & Flipbook")) {
                        std::string disp = emitterDef.Resources.TexturePath.empty()
                            ? "(None - Procedural Dot)"
                            : std::filesystem::path(emitterDef.Resources.TexturePath).filename().string();
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.22f, 0.28f, 0.85f));
                        ImGui::Button(disp.c_str(), ImVec2(-32.0f, 24.0f));
                        ImGui::PopStyleColor();
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                                const char* pathStr = static_cast<const char*>(payload->Data);
                                std::filesystem::path p(pathStr);
                                std::string ext = p.extension().string();
                                std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return static_cast<char>(std::tolower(c)); });
                                if (ext == ".png" || ext == ".jpg" || ext == ".tga" || ext == ".bmp") {
                                    emitterDef.Resources.TexturePath = p.string();
                                    emitterDef.Resources.UseTexture = true;
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("X##ClearVfxTex", ImVec2(24.0f, 24.0f))) {
                            emitterDef.Resources.TexturePath.clear();
                            emitterDef.Resources.UseTexture = false;
                        }
                        int rows = static_cast<int>(cfg.TextureRows);
                        int cols = static_cast<int>(cfg.TextureCols);
                        if (ImGui::DragInt("Flipbook Rows", &rows, 1, 1, 16)) {
                            cfg.TextureRows = static_cast<uint32_t>(std::max(1, rows));
                            cfg.TotalFrames = cfg.TextureRows * cfg.TextureCols;
                        }
                        if (ImGui::DragInt("Flipbook Columns", &cols, 1, 1, 16)) {
                            cfg.TextureCols = static_cast<uint32_t>(std::max(1, cols));
                            cfg.TotalFrames = cfg.TextureRows * cfg.TextureCols;
                        }
                        ImGui::Checkbox("Subframe Smooth Blending", &cfg.SubFrameBlending);
                        ImGui::TreePop();
                    }

                    if (!ParticleEmitterConfigsEqual(previousConfig, cfg) || previousTexture != emitterDef.Resources.TexturePath) {
                        if (vfxSys) vfxSys->RebuildInstance(*scene, static_cast<entt::entity>(entity));
                    }
                }
                ImGui::EndDisabled();

                // Live Telemetry
                if (vfxSys) {
                    const auto* inst = vfxSys->GetEntityInstance(*scene, static_cast<entt::entity>(entity));
                    const auto& sysTel = vfxSys->GetTelemetry();
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Live VFX Telemetry:");
                    if (inst && !inst->Emitters.empty() && inst->Emitters.front().System) {
                        const auto& sys = *inst->Emitters.front().System;
                        ImGui::Text("Active Particles: %u / %u", sys.GetActiveParticleCount(), sys.GetPool().GetCapacity());
                        ImGui::Text("Collisions Registered: %u", sys.GetCollisionCount());
                    }
                    const char* effRoute = sysTel.EffectiveRoute == VFXExecutionRoute::GPU ? "GPU" : "CPU";
                    ImGui::Text("Scene Route: %s | Scene Alive: %u | Culled: %u | Dropped: %llu",
                        effRoute, sysTel.AliveParticles, sysTel.CulledInstances,
                        static_cast<unsigned long long>(sysTel.DroppedSpawns));
                }
            },
            /*canRemove=*/true);

        // Character VFX Component
        DrawComponent<CharacterVFXComponent>("Character Visual Effects (VFX)", entity, [&](CharacterVFXComponent& cvfx) {
            ImGui::Checkbox("VFX Enabled", &cvfx.Enabled);

            ImGui::SliderFloat("Stride Length", &cvfx.Config.StrideLength, 0.5f, 3.0f, "%.2f m");
            ImGui::SliderFloat("Footstep Min Speed", &cvfx.Config.FootstepMinSpeed, 0.1f, 2.0f, "%.2f m/s");
            ImGui::SliderFloat("Landing Impact Threshold", &cvfx.Config.LandingImpactThreshold, 1.0f, 10.0f, "%.1f m/s");
            ImGui::SliderFloat("Heavy Landing Threshold", &cvfx.Config.HeavyLandingThreshold, 4.0f, 20.0f, "%.1f m/s");

            // Live Runtime Telemetry
            if (Scene* scene = entity.GetScene()) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Live Character VFX Telemetry:");
                const uint32_t footsteps = scene->GetVFXSystem().GetActiveParticleCount(cvfx.FootstepHandle);
                const uint32_t shockwave = scene->GetVFXSystem().GetActiveParticleCount(cvfx.LandingHandle);

                ImGui::Text("Footstep Dust Puffs: %u particles", footsteps);
                ImGui::Text("Landing Shockwave: %u particles", shockwave);
            }
        }, /*canRemove=*/ true);

        // UICanvasComponent (UI Canvas, Searchable .kiteasset Picker & Scoped MVVM Binding)
        DrawComponent<UICanvasComponent>("UI Canvas Component", entity, [&](UICanvasComponent& uic) {
            // 1. Searchable Asset Path Picker
            std::string previewText = uic.AssetPath.empty() ? "[ None (Select Canvas .kiteasset) ]" : uic.AssetPath;
            if (ImGui::BeginCombo("Asset Path", previewText.c_str())) {
                static char filterBuf[64] = "";
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputTextWithHint("##FilterCanvasAsset", "Search Canvas .kiteasset...", filterBuf, sizeof(filterBuf));
                ImGui::Separator();

                if (ImGui::Selectable("[ None / Clear ]", uic.AssetPath.empty())) {
                    uic.AssetPath = "";
                    uic.AssetHandle = 0;
                    filterBuf[0] = '\0';
                }

                auto availableAssets = DiscoverCanvasAssets();
                for (const auto& assetPath : availableAssets) {
                    if (filterBuf[0] != '\0' && !ContainsIgnoreCase(assetPath, filterBuf)) {
                        continue;
                    }
                    bool isSelected = (uic.AssetPath == assetPath);
                    if (ImGui::Selectable(assetPath.c_str(), isSelected)) {
                        uic.AssetPath = assetPath;
                        filterBuf[0] = '\0';
                        if (!uic.Document) {
                            uic.Document = std::make_shared<UIDocument>();
                        }
                        std::filesystem::path fullPath = FileSystem::ResolveAssetPath(PathFromUtf8(assetPath));
                        if (FileSystem::Exists(fullPath) && uic.Document->LoadFromFile(PathToUtf8(fullPath))) {
                            const auto def = std::make_shared<const UIDocumentDef>(uic.Document->ToDefinition());
                            uic.Definition = def;
                            uic.Instance = std::make_shared<UIInstance>(def);
                            uic.Instance->SetDefaultFont(uic.Document->GetDefaultFont());
                            uint64_t id = def->FileIdentityUUID;
                            if (id == 0) id = static_cast<uint64_t>(AssetManager::GetAssetUUID(fullPath));
                            uic.AssetHandle = UUID(id);
                        }
                    }
                    if (isSelected) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }

            // Drag-drop Canvas .kiteasset item into AssetPath
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const char* pathStr = static_cast<const char*>(payload->Data);
                    std::filesystem::path p = PathFromUtf8(pathStr);
                    if (p.extension() == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(p)) == AssetKind::Canvas) {
                        std::string rel;
                        uic.AssetPath = FileSystem::MakeAssetReference(p, rel) ? rel : PathToUtf8(p);
                        if (!uic.Document) {
                            uic.Document = std::make_shared<UIDocument>();
                        }
                        if (uic.Document->LoadFromFile(PathToUtf8(p))) {
                            const auto def = std::make_shared<const UIDocumentDef>(uic.Document->ToDefinition());
                            uic.Definition = def;
                            uic.Instance = std::make_shared<UIInstance>(def);
                            uic.Instance->SetDefaultFont(uic.Document->GetDefaultFont());
                            uint64_t id = def->FileIdentityUUID;
                            if (id == 0) id = static_cast<uint64_t>(AssetManager::GetAssetUUID(p));
                            uic.AssetHandle = UUID(id);
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            // 2. Scoped MVVM Data Source (Convention over Configuration + Retargeting)
            std::string dsLabel = "[ Self (This Entity) ]";
            Entity currentTarget = uic.GetDataSourceEntity(entity.GetScene(), entity);

            if (uic.DataSourceEntityID == 0) {
                if (entity.HasComponent<ScriptStackComponent>() && !entity.GetComponent<ScriptStackComponent>().Empty()) {
                    dsLabel = "[ Self (Script: " + entity.GetComponent<ScriptStackComponent>().PrimarySlot()->ScriptName + ") ]";
                } else {
                    dsLabel = "[ Self (This Entity) ]";
                }
            } else {
                if (currentTarget && currentTarget != entity) {
                    std::string targetTag = currentTarget.GetName();
                    if (currentTarget.HasComponent<ScriptStackComponent>() && !currentTarget.GetComponent<ScriptStackComponent>().Empty()) {
                        dsLabel = "[ " + targetTag + " (" + currentTarget.GetComponent<ScriptStackComponent>().PrimarySlot()->ScriptName + ") ]";
                    } else {
                        dsLabel = "[ " + targetTag + " ]";
                    }
                } else {
                    dsLabel = "[ Entity: " + std::to_string(static_cast<uint64_t>(uic.DataSourceEntityID)) + " ]";
                }
            }

            float availX = ImGui::GetContentRegionAvail().x;
            float btnW = 28.0f;
            float inputW = (uic.DataSourceEntityID != 0) ? (availX - btnW - 6.0f) : availX;

            ImGui::SetNextItemWidth(inputW);
            ImGui::PushStyleColor(ImGuiCol_Text, (uic.DataSourceEntityID == 0) ? ImVec4(0.4f, 0.85f, 1.0f, 1.0f) : ImVec4(0.95f, 0.75f, 0.35f, 1.0f));
            ImGui::InputText("Data Source", const_cast<char*>(dsLabel.c_str()), dsLabel.length(), ImGuiInputTextFlags_ReadOnly);
            ImGui::PopStyleColor();

            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Drag & Drop an Entity from Scene Hierarchy to retarget the UI Data Source.\nDefault is 'Self' (auto-binds to script co-located on this Entity).");
            }

            // Accept Drag & Drop of Entity from Scene Hierarchy
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_HIERARCHY_ENTITY")) {
                    uint32_t draggedID = *(const uint32_t*)payload->Data;
                    if (entity.GetScene()) {
                        Entity draggedEntity{ (entt::entity)draggedID, entity.GetScene() };
                        if (draggedEntity) {
                            if (draggedEntity == entity) {
                                uic.DataSourceEntityID = 0;
                            } else {
                                uic.DataSourceEntityID = draggedEntity.GetUUID();
                            }
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (uic.DataSourceEntityID != 0) {
                ImGui::SameLine();
                if (ImGui::Button("x##ClearDS", ImVec2(btnW, 0))) {
                    uic.DataSourceEntityID = 0; // Reset to Self (Auto)
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Reset Data Source back to Self (Auto)");
                }
            }

            ImGui::DragInt("Sort Order", &uic.SortOrder, 1, -100, 100);
            ImGui::Checkbox("Visible", &uic.Visible);

            char rtBuf[128]{};
            std::strncpy(rtBuf, uic.RenderTargetId.c_str(), sizeof(rtBuf) - 1);
            if (ImGui::InputText("Render Target ID", rtBuf, sizeof(rtBuf))) {
                uic.RenderTargetId = rtBuf;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Leave empty for main viewport overlay, or set e.g. 'rt://minimap' for offscreen RTT output.");
            }

            if (m_OnOpenUICanvasDesignerCallback && !uic.AssetPath.empty()) {
                if (EditorWidgets::AccentButton(KITE_ICON_PALETTE " Open in Canvas Designer",
                                                EditorTheme::CatUI, ImVec2(ImGui::GetContentRegionAvail().x, 26.0f))) {
                    m_OnOpenUICanvasDesignerCallback(uic.AssetPath);
                }
            }

            ImGui::Spacing();
            ImGui::Separator();

            if (uic.Document) {
                bool isDirty = uic.Document->IsDirty();
                if (isDirty) {
                    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "[*] Document has unsaved visual modifications");
                } else {
                    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "[OK] Document is clean & synchronized");
                }

                ImGui::Text("Nodes in DOM: %zu", uic.Document->GetNodeCount());
                if (auto* rootCanvas = dynamic_cast<UICanvasNode*>(uic.Document->GetRootNode())) {
                    ImGui::Text("Reference Resolution: %.0f x %.0f",
                        rootCanvas->ReferenceResolution.x, rootCanvas->ReferenceResolution.y);
                }

                ImGui::Spacing();
                if (ImGui::Button("Save Canvas .kiteasset")) {
                    std::string savePath = uic.AssetPath;
                    if (savePath.empty()) {
                        savePath = "ui/" + entity.GetName() + ".kiteasset";
                        uic.AssetPath = savePath;
                    }
                    std::filesystem::path fullPath = FileSystem::ResolveAssetPath(PathFromUtf8(savePath));
                    if (fullPath.has_parent_path() && !std::filesystem::exists(fullPath.parent_path())) {
                        std::filesystem::create_directories(fullPath.parent_path());
                    }
                    if (uic.Document->SaveToFile(PathToUtf8(fullPath))) {
                        const auto def = std::make_shared<const UIDocumentDef>(uic.Document->ToDefinition());
                        uic.Definition = def;
                        uic.Instance = std::make_shared<UIInstance>(def);
                        uic.Instance->SetDefaultFont(uic.Document->GetDefaultFont());
                        uint64_t id = uic.Document->GetFileIdentityUUID();
                        if (id == 0) id = static_cast<uint64_t>(AssetManager::GetAssetUUID(fullPath));
                        uic.AssetHandle = UUID(id);
                    }
                    KITE_INFO("Saved UI Canvas asset '{0}'", PathToUtf8(fullPath));
                }

                ImGui::SameLine();
                if (ImGui::Button("Reload from Disk")) {
                    std::filesystem::path fullPath = FileSystem::ResolveAssetPath(PathFromUtf8(uic.AssetPath));
                    if (FileSystem::Exists(fullPath) && uic.Document->LoadFromFile(PathToUtf8(fullPath))) {
                        const auto def = std::make_shared<const UIDocumentDef>(uic.Document->ToDefinition());
                        uic.Definition = def;
                        uic.Instance = std::make_shared<UIInstance>(def);
                        uic.Instance->SetDefaultFont(uic.Document->GetDefaultFont());
                        KITE_INFO("Reloaded UI Canvas asset '{0}'", PathToUtf8(fullPath));
                    }
                }
            } else {
                ImGui::TextColored(ImVec4(0.8f, 0.4f, 0.4f, 1.0f), "No UIDocument attached.");
                if (ImGui::Button("Initialize Empty Canvas Document")) {
                    uic.Document = std::make_shared<UIDocument>();
                    uic.Document->CreateNode<UICanvasNode>(nullptr);
                }
            }
        }, /*canRemove=*/ true);

        // Custom Plugin Components
        if (m_CustomComponentDrawer) {
            m_CustomComponentDrawer(entity);
        }

        DrawComponent<SimulationPolicyComponent>("Simulation Policy", entity, [&](SimulationPolicyComponent& policy) {
            bool changed = ImGui::Checkbox("Opt into simulation scaling", &policy.OptIn);
            changed |= ImGui::Checkbox("Pin full rate", &policy.PinnedFullRate);
            changed |= ImGui::Checkbox("Allow throttling", &policy.AllowThrottle);
            changed |= ImGui::Checkbox("Allow dormancy", &policy.AllowDormancy);
            changed |= ImGui::Checkbox("Allow physics detachment", &policy.AllowPhysicsDetachment);
            changed |= ImGui::Checkbox("Gameplay interest point", &policy.InterestPoint);
            int tier = static_cast<int>(policy.TierOverride);
            if (ImGui::Combo("Tier override", &tier, SimulationTierOverrideNames.data(),
                static_cast<int>(SimulationTierOverrideNames.size()))) {
                policy.TierOverride = static_cast<SimulationTierOverride>(tier);
                changed = true;
            }
            changed |= ImGui::InputScalar("Maximum deferral (ticks)", ImGuiDataType_U32, &policy.MaxDeferralTicks);
            changed |= ImGui::InputInt("Priority", &policy.Priority);
            if (changed) entity.GetSceneData()->GetRegistry().patch<SimulationPolicyComponent>(entity);
        });

        DrawComponent<PlayerControllerComponent>("Player Controller", entity, [&](PlayerControllerComponent& pcc) {
            if (EditorWidgets::BeginPropertyGrid("PlayerControllerGrid", 0.35f)) {
                EditorWidgets::PropertyRow("Auto Possess", "Possess target pawn when runtime starts");
                ImGui::Checkbox("##AutoPossess", &pcc.AutoPossessOnStart);

                EditorWidgets::PropertyRow("Consume Input", "Route InputActionMap into possessed pawn");
                ImGui::Checkbox("##ConsumeInput", &pcc.ConsumeInput);

                EditorWidgets::PropertyRow("Look Sensitivity", "Mouse look degrees per pixel");
                ImGui::DragFloat("##LookSens", &pcc.LookSensitivity, 0.01f, 0.01f, 5.0f, "%.2f");

                EditorWidgets::PropertyRow("Possessed Pawn", "Entity UUID of possessed pawn");
                if (static_cast<u64>(pcc.PossessedPawnUUID) != 0 && m_Scene) {
                    Entity pawn = m_Scene->GetEntityByUUID(pcc.PossessedPawnUUID);
                    const std::string pawnName = pawn ? pawn.GetName() : "<Missing>";
                    ImGui::Text("%s (%llu)", pawnName.c_str(), static_cast<unsigned long long>(static_cast<u64>(pcc.PossessedPawnUUID)));
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Clear##Pawn")) {
                        m_Scene->UnpossessPawn(entity);
                    }
                } else {
                    ImGui::TextDisabled("None");
                }
                EditorWidgets::EndPropertyGrid();
            }
        }, /*canRemove=*/ true);

        auto resolveSkeletonForEntity = [&](Entity ent, UUID targetUUID) -> std::shared_ptr<const Skeleton> {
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
            if (targetUUID != 0 && m_Scene) {
                Entity explicitTarget = m_Scene->GetEntityByUUID(targetUUID);
                if (auto skel = tryExtract(explicitTarget)) return skel;
            }
            Entity cur = ent;
            for (int depth = 0; depth < 32 && cur; ++depth) {
                if (auto skel = tryExtract(cur)) return skel;
                if (!m_Scene || !cur.HasComponent<HierarchyComponent>()) break;
                entt::entity parent = cur.GetComponent<HierarchyComponent>().Parent;
                if (parent == entt::null || !m_Scene->GetRegistry().valid(parent)) break;
                cur = Entity(parent, m_Scene);
            }
            return nullptr;
        };

        auto drawBoneCombo = [](const char* id, std::string& boneName, const std::shared_ptr<const Skeleton>& skel) -> bool {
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
        };

        // SkeletalMeshComponent
        DrawComponent<SkeletalMeshComponent>("SkeletalMeshComponent", entity, [&](SkeletalMeshComponent& skm) {
            bool needsRebind = false;
            char meshPathBuf[512]{};
            std::strncpy(meshPathBuf, skm.AssetPath.c_str(), sizeof(meshPathBuf) - 1);
            ImGui::Text("Skeletal Mesh Asset:");
            ImGui::SetNextItemWidth(-64.0f);
            if (ImGui::InputText("##SkmAssetPath", meshPathBuf, sizeof(meshPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                skm.AssetPath = meshPathBuf;
                skm.Mesh.reset();
                needsRebind = true;
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const std::filesystem::path dropped = PathFromUtf8(static_cast<const char*>(payload->Data));
                    if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(dropped)) == AssetKind::SkeletalMesh) {
                        std::string ref;
                        skm.AssetPath = FileSystem::MakeAssetReference(dropped, ref) ? ref : PathToUtf8(dropped);
                        skm.Mesh.reset();
                        needsRebind = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::SameLine();
            if (ImGui::Button("Edit##OpenSkmStudio") && !skm.AssetPath.empty() && m_OnOpenAnimationStudioCallback) {
                m_OnOpenAnimationStudioCallback(PathFromUtf8(skm.AssetPath));
            }

            char skelPathBuf[512]{};
            std::strncpy(skelPathBuf, skm.SkeletonPath.c_str(), sizeof(skelPathBuf) - 1);
            ImGui::Text("Skeleton Override:");
            ImGui::SetNextItemWidth(-64.0f);
            if (ImGui::InputText("##SkmSkelPath", skelPathBuf, sizeof(skelPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                skm.SkeletonPath = skelPathBuf;
                needsRebind = true;
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const std::filesystem::path dropped = PathFromUtf8(static_cast<const char*>(payload->Data));
                    if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(dropped)) == AssetKind::Skeleton) {
                        std::string ref;
                        skm.SkeletonPath = FileSystem::MakeAssetReference(dropped, ref) ? ref : PathToUtf8(dropped);
                        needsRebind = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::SameLine();
            if (ImGui::Button("Rebind##Skm")) {
                skm.Mesh.reset();
                needsRebind = true;
            }

            ImGui::Checkbox("Visible##Skm", &skm.Visible);
            ImGui::SameLine();
            ImGui::Checkbox("Cast Shadows##Skm", &skm.CastShadows);
            ImGui::Checkbox("Receive Decals##Skm", &skm.ReceiveDecals);
            inspectTooltip("Controls whether projected DBuffer decals render onto this skeletal mesh.");
            if (skm.ReceiveDecals) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                ImGui::InputScalar("Receiver Mask (Hex)##SkmDecalMask", ImGuiDataType_U32,
                    &skm.DecalReceiverMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
                inspectTooltip("Bitmask matched against DecalVolumeComponent::LayerMask (default FFFFFFFF).");
            }
            ImGui::ColorEdit4("Tint Color##Skm", glm::value_ptr(skm.Color1));

            if (skm.Mesh) {
                ImGui::TextDisabled("Vertices: %u | Joints: %zu | Slots: %zu",
                    skm.Mesh->GetVertexCount(), skm.Mesh->GetBoneCount(), skm.Mesh->GetMaterialSlots().size());
                if (ImGui::CollapsingHeader("Material Slot Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
                    const auto slots = skm.Mesh->GetMaterialSlots();
                    for (size_t i = 0; i < slots.size(); ++i) {
                        const std::string slotId = slots[i].Id.empty() ? std::to_string(i) : slots[i].Id;
                        std::string& curRef = skm.MaterialOverrides[slotId];
                        ImGui::PushID(slotId.c_str());
                        ImGui::Text("%s (%s):", slots[i].Name.c_str(), slotId.c_str());
                        char matBuf[512]{};
                        std::strncpy(matBuf, curRef.c_str(), sizeof(matBuf) - 1);
                        ImGui::SetNextItemWidth(-56.0f);
                        if (ImGui::InputText("##SlotMat", matBuf, sizeof(matBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                            curRef = matBuf;
                            if (curRef.empty()) skm.MaterialOverrides.erase(slotId);
                            needsRebind = true;
                        }
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                                const std::filesystem::path dropped = PathFromUtf8(static_cast<const char*>(payload->Data));
                                if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(dropped)) == AssetKind::Material) {
                                    std::string ref;
                                    curRef = FileSystem::MakeAssetReference(dropped, ref) ? ref : PathToUtf8(dropped);
                                    needsRebind = true;
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }
                        ImGui::SameLine();
                        if (ImGui::Button("Clear##SlotMat")) {
                            skm.MaterialOverrides.erase(slotId);
                            needsRebind = true;
                        }
                        ImGui::PopID();
                    }
                }
            }

            if (needsRebind) {
                auto* ac = entity.HasComponent<AnimatorComponent>() ? &entity.GetComponent<AnimatorComponent>() : nullptr;
                ResolveAnimationBinding(&skm, ac);
            }
            if (!skm.BindingDiagnostic.empty()) {
                ImGui::TextColored(EditorTheme::StopRed, "%s", skm.BindingDiagnostic.c_str());
            }
        }, /*canRemove=*/ true);

        // AnimatorComponent
        DrawComponent<AnimatorComponent>("AnimatorComponent", entity, [&](AnimatorComponent& ac) {
            bool needsRebind = false;
            auto* skm = entity.HasComponent<SkeletalMeshComponent>() ? &entity.GetComponent<SkeletalMeshComponent>() : nullptr;

            char ctrlBuf[512]{};
            std::strncpy(ctrlBuf, ac.ControllerPath.c_str(), sizeof(ctrlBuf) - 1);
            ImGui::Text("Animator Controller (%s):", ac.IsUnique ? "Unique" : "Shared");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##AnimCtrlPath", ctrlBuf, sizeof(ctrlBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                ac.ControllerPath = ctrlBuf;
                ac.IsUnique = false;
                ac.AnimatorInstance.reset();
                needsRebind = true;
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                    const std::filesystem::path dropped = PathFromUtf8(static_cast<const char*>(payload->Data));
                    if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(dropped)) == AssetKind::AnimatorController) {
                        std::string ref;
                        ac.ControllerPath = FileSystem::MakeAssetReference(dropped, ref) ? ref : PathToUtf8(dropped);
                        ac.IsUnique = false;
                        ac.AnimatorInstance.reset();
                        needsRebind = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }

            if (!ac.ControllerPath.empty()) {
                if (ImGui::Button("Make Unique##AnimCtrl")) {
                    std::string newRef, err;
                    MakeUniqueAnimatorController(skm, ac, "", &newRef, &err);
                }
                ImGui::SameLine();
                if (ImGui::Button("Open in Studio##AnimCtrl") && m_OnOpenAnimationStudioCallback) {
                    m_OnOpenAnimationStudioCallback(PathFromUtf8(ac.ControllerPath));
                }
                ImGui::SameLine();
                if (ImGui::Button("Rebind##AnimCtrl")) {
                    ac.AnimatorInstance.reset();
                    needsRebind = true;
                }
            }

            ImGui::Checkbox("Playing##Anim", &ac.Playing);
            ImGui::SameLine();
            ImGui::Checkbox("Apply Root Motion##Anim", &ac.ApplyRootMotion);
            ImGui::Checkbox("Dispatch Events##Anim", &ac.AllowSceneEventDispatch);
            ImGui::SameLine();
            ImGui::Checkbox("PrePhysics Pose##Anim", &ac.RequiresPrePhysicsPose);
            ImGui::DragFloat("Playback Speed##Anim", &ac.PlaybackSpeed, 0.05f, 0.0f, 8.0f, "%.2fx");

            if (ImGui::CollapsingHeader("M22 Animation LOD / URO")) {
                ImGui::Checkbox("Use Camera Presentation LOD##AnimCamLOD", &ac.UseCameraPresentationLOD);
                int activeBones = static_cast<int>(ac.ActiveBoneCount);
                if (ImGui::DragInt("Active Bone Count (0=Auto)##AnimBones", &activeBones, 1.0f, 0, 512)) {
                    ac.ActiveBoneCount = static_cast<uint32_t>(std::max(0, activeBones));
                    ac.CachedLODInputHash = 0;
                }
                int poseInterval = static_cast<int>(ac.PresentationPoseIntervalTicks);
                if (ImGui::DragInt("URO Pose Interval (0=Auto)##AnimURO", &poseInterval, 1.0f, 0, 60)) {
                    ac.PresentationPoseIntervalTicks = static_cast<uint32_t>(std::max(0, poseInterval));
                }
                ImGui::TextDisabled("Resolved: bones=%u (0=all) | URO=%ut | screen=%.3f | eval=%u skip=%u",
                    ac.ResolvedActiveBoneCount, ac.ResolvedPoseIntervalTicks,
                    ac.LastProjectedScreenFraction, ac.ExecutedPoseEvalCount, ac.SkippedPoseEvalCount);
            }

            if (needsRebind) {
                ResolveAnimationBinding(skm, &ac);
            }

            if (ac.AnimatorInstance) {
                const auto& prog = ac.AnimatorInstance->GetCompiledProgram();
                const auto snap = ac.AnimatorInstance->CaptureDebugSnapshot();
                ImGui::Separator();
                ImGui::Text("State: %s%s", snap.CurrentStateName.c_str(), snap.IsTransitioning ? (" -> " + snap.TargetStateName).c_str() : "");
                ImGui::TextDisabled("VM Ops: %u active, %u pruned, %u regs | Phase: %.2f",
                    snap.ActiveOpCount, snap.PrunedOpCount, snap.RequiredPoseRegisters, snap.NormalizedPhase);

                if (prog && !prog->Parameters.empty() && ImGui::CollapsingHeader("Parameter Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
                    for (const auto& p : prog->Parameters) {
                        ImGui::PushID(p.Id.c_str());
                        if (p.Type == AnimatorParameterType::Float) {
                            float val = ac.GetFloat(p.Name);
                            if (ImGui::DragFloat(p.Name.c_str(), &val, 0.05f)) ac.SetFloat(p.Name, val);
                        } else if (p.Type == AnimatorParameterType::Int) {
                            int val = ac.GetInt(p.Name);
                            if (ImGui::DragInt(p.Name.c_str(), &val)) ac.SetInt(p.Name, val);
                        } else if (p.Type == AnimatorParameterType::Bool) {
                            bool val = ac.GetBool(p.Name);
                            if (ImGui::Checkbox(p.Name.c_str(), &val)) ac.SetBool(p.Name, val);
                        } else if (p.Type == AnimatorParameterType::Trigger) {
                            if (ImGui::SmallButton(("Trigger " + p.Name).c_str())) ac.SetTrigger(p.Name);
                        }
                        ImGui::PopID();
                    }
                }
                if (prog && !prog->Actions.empty() && ImGui::CollapsingHeader("One-Shot Actions")) {
                    for (const auto& act : prog->Actions) {
                        ImGui::PushID(act.Id.c_str());
                        if (ImGui::SmallButton(("Play " + act.Name).c_str())) {
                            ac.PlayAction(act.Name);
                        }
                        ImGui::PopID();
                    }
                }
                if (!snap.ActiveCurves.empty() && ImGui::CollapsingHeader("Live Float Curves")) {
                    for (const auto& [curveName, curveVal] : snap.ActiveCurves) {
                        ImGui::Text("%s = %.4f", curveName.c_str(), curveVal);
                    }
                }
            }
            if (!ac.BindingDiagnostic.empty()) {
                ImGui::TextColored(EditorTheme::StopRed, "%s", ac.BindingDiagnostic.c_str());
            }
        }, /*canRemove=*/ true);

        // BoneSocketComponent
        DrawComponent<BoneSocketComponent>("BoneSocketComponent", entity, [&](BoneSocketComponent& socket) {
            ImGui::Checkbox("Enabled##Socket", &socket.Enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Inherit Scale##Socket", &socket.InheritScale);

            char nameBuf[128]{};
            std::strncpy(nameBuf, socket.SocketName.c_str(), sizeof(nameBuf) - 1);
            if (ImGui::InputText("Socket Label", nameBuf, sizeof(nameBuf))) {
                socket.SocketName = nameBuf;
            }

            if (m_Scene) {
                std::string targetLabel = socket.TargetEntityUUID == 0 ? "<Parent / Self>" : std::to_string(static_cast<u64>(socket.TargetEntityUUID));
                if (socket.TargetEntityUUID != 0) {
                    if (Entity tgt = m_Scene->GetEntityByUUID(socket.TargetEntityUUID)) targetLabel = tgt.GetName();
                }
                if (ImGui::BeginCombo("Target Character", targetLabel.c_str())) {
                    if (ImGui::Selectable("<Parent / Self>", socket.TargetEntityUUID == 0)) {
                        socket.TargetEntityUUID = 0;
                    }
                    for (auto candidateId : m_Scene->GetRegistry().view<SkeletalMeshComponent, TagComponent>()) {
                        Entity cand(candidateId, m_Scene);
                        const bool sel = (cand.GetUUID() == socket.TargetEntityUUID);
                        if (ImGui::Selectable(cand.GetName().c_str(), sel)) {
                            socket.TargetEntityUUID = cand.GetUUID();
                        }
                    }
                    ImGui::EndCombo();
                }
            }

            const auto skel = resolveSkeletonForEntity(entity, socket.TargetEntityUUID);
            drawBoneCombo("Target Joint##Socket", socket.BoneName, skel);

            ImGui::DragFloat3("Joint Offset Pos", glm::value_ptr(socket.LocalPosition), 0.01f);
            glm::vec3 rotDeg = glm::degrees(glm::eulerAngles(socket.LocalRotation));
            if (ImGui::DragFloat3("Joint Offset Rot", glm::value_ptr(rotDeg), 0.5f)) {
                socket.LocalRotation = glm::quat(glm::radians(rotDeg));
            }
            ImGui::DragFloat3("Joint Offset Scale", glm::value_ptr(socket.LocalScale), 0.01f, 0.001f, 100.0f);

            ImGui::DragFloat3("Attach Offset Pos", glm::value_ptr(socket.AttachmentOffsetPosition), 0.01f);
            if (!socket.BindingDiagnostic.empty()) {
                ImGui::TextColored(EditorTheme::StopRed, "%s", socket.BindingDiagnostic.c_str());
            }
        }, /*canRemove=*/ true);

        // FootIKComponent
        DrawComponent<FootIKComponent>("FootIKComponent", entity, [&](FootIKComponent& ik) {
            ImGui::Checkbox("Enabled##FootIK", &ik.Enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Solver Active##FootIK", &ik.Config.Enabled);

            const auto skel = resolveSkeletonForEntity(entity, 0);
            drawBoneCombo("Pelvis Joint##FootIK", ik.Config.PelvisBoneName, skel);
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
                const std::string header = (chain.Label.empty() ? ("Chain " + std::to_string(i)) : chain.Label) + "##ChainHdr";
                if (ImGui::TreeNode(header.c_str())) {
                    drawBoneCombo("Hip Joint", chain.HipBoneName, skel);
                    drawBoneCombo("Knee Joint", chain.KneeBoneName, skel);
                    drawBoneCombo("Ankle Joint", chain.AnkleBoneName, skel);
                    ImGui::DragFloat3("Pole Offset", glm::value_ptr(chain.PoleOffsetLocal), 0.05f);
                    ImGui::DragFloat("Foot Sole Height", &chain.FootSoleHeight, 0.005f, 0.0f, 0.5f);
                    ImGui::SliderFloat("Weight", &chain.Weight, 0.0f, 1.0f);
                    if (ImGui::SmallButton("Remove Chain")) removeIdx = static_cast<int>(i);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (removeIdx >= 0) {
                ik.Config.Feet.erase(ik.Config.Feet.begin() + removeIdx);
            }
            if (!ik.Diagnostic.empty()) {
                ImGui::TextColored(EditorTheme::StopRed, "%s", ik.Diagnostic.c_str());
            }
        }, /*canRemove=*/ true);

        // --- UNITY STYLE ADD COMPONENT BUTTON ---
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        float availWidth = ImGui::GetContentRegionAvail().x;
        float btnWidth = std::min(230.0f, availWidth * 0.85f);
        float offsetX = (availWidth - btnWidth) * 0.5f;
        if (offsetX > 0.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offsetX);
        }

        if (EditorWidgets::AccentButton(KITE_ICON_PLUS " Add Component", EditorTheme::AccentBlue, ImVec2(btnWidth, 28.0f))) {
            ImGui::OpenPopup("AddComponentPopup");
            m_ComponentSearchFilter[0] = '\0';
        }

        DrawAddComponentPopup(entity);

        if (m_InspectorWidgetTxOpen && !ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(0) &&
            !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen("AddComponentPopup")) {
            if (m_OnCommitSceneTransaction) {
                m_OnCommitSceneTransaction(false);
            }
            m_InspectorWidgetTxOpen = false;
        }
    }

    void SceneHierarchyPanel::DrawAddComponentPopup(Entity entity) {
        ImGui::SetNextWindowSize(ImVec2(320.0f, 0.0f));
        if (!ImGui::BeginPopup("AddComponentPopup")) {
            return;
        }

        // Search Input Bar
        EditorWidgets::SearchInput("##ComponentSearch", m_ComponentSearchFilter, sizeof(m_ComponentSearchFilter), "Search components...");
        ImGui::Separator();

        std::string searchQuery = m_ComponentSearchFilter;
        bool isSearching = !searchQuery.empty();

        struct AvailableItem {
            std::string Category;
            std::string Name;
            std::string Description;
            bool AlreadyAdded = false;
            bool Enabled = true;
            std::function<void()> OnAdd;
        };

        std::vector<AvailableItem> items;

        // --- RENDERING CATEGORY ---
        items.push_back({
            "Rendering", "MeshInstance3D", "3D mesh instance rendering with vertex array or asset model",
            entity.HasComponent<MeshInstance3D>(), true,
            [&]() { entity.AddComponent<MeshInstance3D>(); }
        });
        items.push_back({
            "Rendering", "MaterialComponent", "PBR material properties (Albedo, Normal, Roughness, Metallic)",
            entity.HasComponent<MaterialComponent>(), true,
            [&]() { entity.AddComponent<MaterialComponent>(); }
        });
        items.push_back({
            "Rendering", "DirectionalLightComponent", "Global sunlight with shadow casting and photometric tone mapping",
            entity.HasComponent<DirectionalLightComponent>(), true,
            [&]() { entity.AddComponent<DirectionalLightComponent>(); }
        });
        items.push_back({
            "Rendering", "PointLightComponent", "Omnidirectional local point light source",
            entity.HasComponent<PointLightComponent>(), true,
            [&]() { entity.AddComponent<PointLightComponent>(); }
        });
        items.push_back({
            "Rendering", "SpotLightComponent", "Directional cone spot light source",
            entity.HasComponent<SpotLightComponent>(), true,
            [&]() { entity.AddComponent<SpotLightComponent>(); }
        });
        items.push_back({
            "Rendering", "RectLightComponent", "LTC rectangular or disk area light source",
            entity.HasComponent<RectLightComponent>(), true,
            [&]() { entity.AddComponent<RectLightComponent>(); }
        });
        items.push_back({
            "Rendering", "PlanarReflectionComponent", "Single-sided real-time planar mirror reflection plane",
            entity.HasComponent<PlanarReflectionComponent>(), true,
            [&]() { entity.AddComponent<PlanarReflectionComponent>(); }
        });
        items.push_back({
            "Rendering", "ReflectionProbeComponent", "Local box/sphere cubemap reflection volume with dynamic or baked capture",
            entity.HasComponent<ReflectionProbeComponent>(), true,
            [&]() {
                auto& probe = entity.AddComponent<ReflectionProbeComponent>();
                probe.DynamicCapture = true;
            }
        });
        items.push_back({
            "Rendering", "DecalVolumeComponent", "Oriented -Z projected DBuffer decal volume with masks and MaterialGraph eligibility",
            entity.HasComponent<DecalVolumeComponent>(), true,
            [&]() {
                auto& decal = entity.AddComponent<DecalVolumeComponent>();
                decal.Enabled = true;
                decal.BoxExtents = glm::vec3(1.0f, 1.0f, 1.0f);
                SanitizeDecalVolumeComponent(decal);
            }
        });
        items.push_back({
            "Rendering", "SkyboxComponent", "Procedural atmospheric Rayleigh/Mie sky dome",
            entity.HasComponent<SkyboxComponent>(), true,
            [&]() {
                auto& skybox = entity.AddComponent<SkyboxComponent>();
                // An explicit Editor authoring action opts the new environment into
                // ambient fallback so metallic materials are immediately readable.
                skybox.EnvironmentLighting = true;
            }
        });
        items.push_back({
            "Rendering", "CameraComponent", "Perspective/Orthographic scene camera",
            entity.HasComponent<CameraComponent>(), true,
            [&]() { entity.AddComponent<CameraComponent>(); }
        });
        items.push_back({
            "Rendering", "SpringArmComponent", "UE5-style collision-aware spring arm camera boom",
            entity.HasComponent<SpringArmComponent>(), true,
            [&]() { entity.AddComponent<SpringArmComponent>(); }
        });
        items.push_back({
            "Rendering", "CameraFollowComponent", "Smooth camera follow & look-at target rig with deadzone",
            entity.HasComponent<CameraFollowComponent>(), true,
            [&]() { entity.AddComponent<CameraFollowComponent>(); }
        });
        items.push_back({
            "Rendering", "CameraShakeComponent", "Trauma-based procedural camera shake synthesizer",
            entity.HasComponent<CameraShakeComponent>(), true,
            [&]() { entity.AddComponent<CameraShakeComponent>(); }
        });
        items.push_back({
            "Rendering", "VolumetricFogComponent", "Exponential height-falloff 3D froxel volumetric fog & scattering media",
            entity.HasComponent<VolumetricFogComponent>(), true,
            [&]() { entity.AddComponent<VolumetricFogComponent>(); }
        });
        items.push_back({
            "Rendering", "DDGIProbeGridComponent", "Experimental dynamic diffuse GI probe lattice & octahedral atlas",
            entity.HasComponent<DDGIProbeGridComponent>(), true,
            [&]() { entity.AddComponent<DDGIProbeGridComponent>(); }
        });

        // --- PHYSICS CATEGORY ---
        items.push_back({
            "Physics", "CollisionShape3D", "Physics collision shape (Box, Sphere, Capsule, Cylinder, Cone, Plane, ConvexHull, Mesh)",
            entity.HasComponent<CollisionShape3D>(), true,
            [&]() {
                CollisionShapeType shape = CollisionShapeType::Box;
                glm::vec3 halfExtent(0.5f);
                if (entity.HasComponent<TransformComponent>()) {
                    halfExtent = glm::max(entity.GetComponent<TransformComponent>().Scale * 0.5f, glm::vec3(0.01f));
                }
                if (entity.HasComponent<MeshInstance3D>()) {
                    auto& mc = entity.GetComponent<MeshInstance3D>();
                    if (mc.VAO == m_SphereMesh || mc.AssetPath == "builtin://sphere") shape = CollisionShapeType::Sphere;
                    else if (mc.VAO == m_CylinderMesh || mc.AssetPath == "builtin://cylinder") shape = CollisionShapeType::Cylinder;
                    else if (mc.VAO == m_ConeMesh || mc.AssetPath == "builtin://cone") shape = CollisionShapeType::Cone;
                    else if (mc.VAO == m_PlaneMesh || mc.AssetPath == "builtin://plane") shape = CollisionShapeType::Plane;
                }
                entity.AddComponent<CollisionShape3D>(shape, halfExtent);
            }
        });
        items.push_back({
            "Physics", "CompoundCollider3D", "Multi-subshape Static or Mutable physics compound collider",
            entity.HasComponent<CompoundCollider3D>(), true,
            [&]() {
                auto& cc = entity.AddComponent<CompoundCollider3D>();
                cc.SubShapes.emplace_back();
            }
        });
        items.push_back({
            "Physics", "RigidBody3D", "Dynamic or static Jolt physics rigid body for collision & forces",
            entity.HasComponent<RigidBody3D>(), true,
            [&]() {
                if (!m_Scene) return;
                auto& tc = entity.GetComponent<TransformComponent>();
                if (!entity.HasComponent<CollisionShape3D>()) {
                    CollisionShapeType shape = CollisionShapeType::Box;
                    glm::vec3 halfExtent = glm::max(tc.Scale * 0.5f, glm::vec3(0.01f));
                    if (entity.HasComponent<MeshInstance3D>()) {
                        auto& mc = entity.GetComponent<MeshInstance3D>();
                        if (mc.VAO == m_SphereMesh || mc.AssetPath == "builtin://sphere") shape = CollisionShapeType::Sphere;
                        else if (mc.VAO == m_CylinderMesh || mc.AssetPath == "builtin://cylinder") shape = CollisionShapeType::Cylinder;
                        else if (mc.VAO == m_ConeMesh || mc.AssetPath == "builtin://cone") shape = CollisionShapeType::Cone;
                        else if (mc.VAO == m_PlaneMesh || mc.AssetPath == "builtin://plane") shape = CollisionShapeType::Plane;
                    }
                    entity.AddComponent<CollisionShape3D>(shape, halfExtent);
                }

                const auto& cs = entity.GetComponent<CollisionShape3D>();
                const bool isDynamic = (cs.ShapeType != CollisionShapeType::Plane);
                entity.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, isDynamic);
                if (m_PhysicsScene) {
                    ScenePhysicsBridge::CreateBodyForEntity(*m_Scene, static_cast<entt::entity>(entity), m_PhysicsScene);
                    m_PhysicsScene->OptimizeBroadPhase();
                }
            }
        });
        items.push_back({
            "Physics", "FixedJoint3D", "Welds two bodies or anchors to the static world",
            entity.HasComponent<FixedJoint3D>(), true,
            [&]() { entity.AddComponent<FixedJoint3D>(); }
        });
        items.push_back({
            "Physics", "HingeJoint3D", "Revolute door/wheel joint with limits and motor",
            entity.HasComponent<HingeJoint3D>(), true,
            [&]() { entity.AddComponent<HingeJoint3D>(); }
        });
        items.push_back({
            "Physics", "SliderJoint3D", "Prismatic piston joint with limits and motor",
            entity.HasComponent<SliderJoint3D>(), true,
            [&]() { entity.AddComponent<SliderJoint3D>(); }
        });
        items.push_back({
            "Physics", "DistanceJoint3D", "Rigid or spring distance constraint between two anchors",
            entity.HasComponent<DistanceJoint3D>(), true,
            [&]() { entity.AddComponent<DistanceJoint3D>(); }
        });
        items.push_back({
            "Physics", "ConeTwistJoint3D", "Ball/cone-and-twist limit constraint",
            entity.HasComponent<ConeTwistJoint3D>(), true,
            [&]() { entity.AddComponent<ConeTwistJoint3D>(); }
        });
        items.push_back({
            "Physics", "SixDOFJoint3D", "Configurable 6-axis linear and angular constraint",
            entity.HasComponent<SixDOFJoint3D>(), true,
            [&]() { entity.AddComponent<SixDOFJoint3D>(); }
        });

        // --- SCRIPTS CATEGORY ---
        items.push_back({
            "Scripts", "Script Stack Component", "Multi-slot C++ ScriptableEntity script container",
            entity.HasComponent<ScriptStackComponent>(), true,
            [&]() {
                auto& stack = entity.AddComponent<ScriptStackComponent>();
                const auto& registered = ScriptRegistry::GetScripts();
                if (!registered.empty()) {
                    stack.AddScript(registered.begin()->first);
                }
            }
        });
        items.push_back({
            "Scripts", "PlayerControllerComponent", "Routes InputActionMap into a possessed pawn entity",
            entity.HasComponent<PlayerControllerComponent>(), true,
            [&]() { entity.AddComponent<PlayerControllerComponent>(); }
        });
        items.push_back({
            "Scripts", "Simulation Policy", "Controls simulation cadence and gameplay interest",
            entity.HasComponent<SimulationPolicyComponent>(), true,
            [&]() { entity.AddComponent<SimulationPolicyComponent>(); }
        });

        const auto& registeredScripts = ScriptRegistry::GetScripts();
        for (const auto& [scriptName, scriptMeta] : registeredScripts) {
            bool hasThisScript = entity.HasComponent<ScriptStackComponent>() &&
                                 entity.GetComponent<ScriptStackComponent>().FindScript(scriptName) != nullptr;
            items.push_back({
                "Scripts", "Script: " + scriptName, "Directly attach registered script '" + scriptName + "'",
                hasThisScript, true,
                [&, sName = scriptName]() {
                    ScriptRegistry::BindByName(entity, sName);
                }
            });
        }

        // --- AUDIO / VFX CATEGORY ---
        items.push_back({
            "Audio/VFX", "AudioSourceComponent", "Positional 3D / 2D audio emitter with attenuation",
            entity.HasComponent<AudioSourceComponent>(), true,
            [&]() { entity.AddComponent<AudioSourceComponent>(); }
        });
        items.push_back({
            "Audio/VFX", "AudioListenerComponent", "3D microphone listener (attach to primary Camera)",
            entity.HasComponent<AudioListenerComponent>(), true,
            [&]() { entity.AddComponent<AudioListenerComponent>(true); }
        });
        items.push_back({
            "Audio/VFX", "VFXComponent", "Versioned visual effect binding (.kiteasset v3 Reference or Inline)",
            entity.HasComponent<VFXComponent>(), true,
            [&]() {
                auto& vfx = entity.AddComponent<VFXComponent>(ParticleEmitterConfig::CreateFire());
                vfx.Active = true;
                if (Scene* scene = entity.GetScene()) {
                    scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));
                    scene->GetVFXSystem().Play(vfx.RuntimeHandle);
                }
            }
        });
        items.push_back({
            "Audio/VFX", "CharacterVFXComponent", "Gameplay VFX: Ground footstep dust puffs & landing shockwave ripples",
            entity.HasComponent<CharacterVFXComponent>(), true,
            [&]() { entity.AddComponent<CharacterVFXComponent>(); }
        });

        // --- ANIMATION CATEGORY ---
        items.push_back({
            "Animation", "SkeletalMeshComponent", "Skinned 96-byte mesh asset with per-SlotId material overrides",
            entity.HasComponent<SkeletalMeshComponent>(), true,
            [&]() { entity.AddComponent<SkeletalMeshComponent>(); }
        });
        items.push_back({
            "Animation", "AnimatorComponent", "Compiled Pose Graph VM animator controller & C++ gameplay bridge",
            entity.HasComponent<AnimatorComponent>(), true,
            [&]() { entity.AddComponent<AnimatorComponent>(); }
        });
        items.push_back({
            "Animation", "BoneSocketComponent", "Attach entity transforms to a posed joint socket",
            entity.HasComponent<BoneSocketComponent>(), true,
            [&]() { entity.AddComponent<BoneSocketComponent>(); }
        });
        items.push_back({
            "Animation", "FootIKComponent", "Analytical two-bone ground foot IK & pelvis adjustment",
            entity.HasComponent<FootIKComponent>(), true,
            [&]() { entity.AddComponent<FootIKComponent>(); }
        });

        // --- USER INTERFACE CATEGORY ---
        items.push_back({
            "User Interface", "UICanvasComponent", "Hardware-accelerated 2D UI canvas with responsive layout & .kiteasset bindings",
            entity.HasComponent<UICanvasComponent>(), true,
            [&]() {
                auto& uic = entity.AddComponent<UICanvasComponent>();
                uic.Document = std::make_shared<UIDocument>();
                uic.Document->CreateNode<UICanvasNode>(nullptr);
            }
        });

        // Rendering logic:
        if (isSearching) {
            int matchCount = 0;
            for (const auto& item : items) {
                std::string fullSearchString = item.Category + " " + item.Name + " " + item.Description;
                if (!ContainsIgnoreCase(fullSearchString, searchQuery)) {
                    continue;
                }
                matchCount++;

                std::string displayLabel = item.Name + " [" + item.Category + "]";
                if (item.AlreadyAdded) {
                    displayLabel += " (Already added)";
                } else if (!item.Enabled) {
                    displayLabel += " (Coming Soon)";
                }

                bool canClick = (!item.AlreadyAdded && item.Enabled && item.OnAdd != nullptr);
                if (!canClick) {
                    ImGui::BeginDisabled();
                }
                if (ImGui::MenuItem(displayLabel.c_str())) {
                    if (item.OnAdd) item.OnAdd();
                    m_ComponentSearchFilter[0] = '\0';
                    ImGui::CloseCurrentPopup();
                }
                if (!canClick) {
                    ImGui::EndDisabled();
                }
                if (!item.Description.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip("%s", item.Description.c_str());
                }
            }

            if (matchCount == 0) {
                ImGui::TextDisabled("No components match '%s'", searchQuery.c_str());
            }
        } else {
            const std::vector<std::string> categories = { "Rendering", "Animation", "Physics", "Scripts", "Audio/VFX", "User Interface" };
            for (const auto& cat : categories) {
                if (ImGui::BeginMenu(cat.c_str())) {
                    for (const auto& item : items) {
                        if (item.Category != cat) continue;

                        std::string displayLabel = item.Name;
                        if (item.AlreadyAdded) {
                            displayLabel += " (Already added)";
                        } else if (!item.Enabled) {
                            displayLabel += " (Coming Soon)";
                        }

                        bool canClick = (!item.AlreadyAdded && item.Enabled && item.OnAdd != nullptr);
                        if (!canClick) {
                            ImGui::BeginDisabled();
                        }
                        if (ImGui::MenuItem(displayLabel.c_str())) {
                            if (item.OnAdd) item.OnAdd();
                            m_ComponentSearchFilter[0] = '\0';
                            ImGui::CloseCurrentPopup();
                        }
                        if (!canClick) {
                            ImGui::EndDisabled();
                        }
                        if (!item.Description.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            ImGui::SetTooltip("%s", item.Description.c_str());
                        }
                    }
                    ImGui::EndMenu();
                }
            }
        }

        if (m_CustomAddComponentDrawer) {
            ImGui::Separator();
            m_CustomAddComponentDrawer(entity);
        }

        ImGui::EndPopup();
    }


}
