#include "EntityInspectorInternal.hpp"

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AtmosphereMath.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalProjectionHelper.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/ScenePhysicsBridge.hpp>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Kite {

    namespace {

        void DrawTransformInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<TransformComponent>("Transform", entity, [&](TransformComponent& tc) {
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
                if (changed && ctx.PhysicsPtr && ctx.ScenePtr) {
                    auto syncPhysicsBody = [&](Entity e) {
                        if (e.HasComponent<RigidBody3D>()) {
                            if (scaleChanged) {
                                ScenePhysicsBridge::RebuildBodyForEntity(*ctx.ScenePtr, static_cast<entt::entity>(e), ctx.PhysicsPtr);
                            } else {
                                ScenePhysicsBridge::SyncBodyTransformFromECS(*ctx.ScenePtr, static_cast<entt::entity>(e), ctx.PhysicsPtr);
                            }
                        }
                    };
                    syncPhysicsBody(entity);
                    entity.ForEachChild(syncPhysicsBody, true);
                }
            }, false);
        }

        void DrawMeshInstanceInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<MeshInstance3D>("MeshInstance3D", entity, [&](MeshInstance3D& mc) {
                ImGui::Text("Model Asset:");
                ImGui::SameLine();
                std::string assetDisplayName = mc.AssetPath.empty()
                    ? "[ Built-in Primitive (Drop .obj here) ]"
                    : std::filesystem::path(mc.AssetPath).filename().string();

                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::BgElevated);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
                ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::BorderStrong);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                ImGui::Button(assetDisplayName.c_str(), ImVec2(-1.0f, 26.0f));
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(3);

                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const char* pathStr = static_cast<const char*>(payload->Data);
                        std::filesystem::path p(pathStr);
                        std::string ext = p.extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        if (ext == ".kitemesh" || ext == ".kite" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
                            mc.AssetPath = p.string();
                            if (ext == ".kitemesh" || ext == ".kite") {
                                auto loaded = AssetSerializer::LoadMesh(p);
                                if (loaded.Success) {
                                    mc.Source = std::make_shared<KiteMeshSource>(loaded.SourceData);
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
                                    mc.Source = std::make_shared<KiteMeshSource>(loaded.SourceData);
                                    mc.PatternMode = loaded.SourceData.PatternMode;
                                    mc.TileScale = loaded.SourceData.TileScale;
                                    mc.Color1 = loaded.SourceData.ColorPrimary;
                                    mc.Color2 = loaded.SourceData.ColorSecondary;
                                    mc.AssetPath = kitePath.string();
                                }
                            }
                            KITE_INFO("Assigned 3D model '{0}' to Entity '{1}'", p.filename().string(), entity.GetComponent<TagComponent>().Tag);
                        }
                    }
                    ImGui::EndDragDropTarget();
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
                    mc.Color1 = { 0.85f, 0.88f, 0.92f, 1.0f };
                    mc.Color2 = { 0.65f, 0.70f, 0.76f, 1.0f };
                    mc.TileScale = 8.0f;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Slate Graphite")) {
                    mc.Color1 = { 0.35f, 0.38f, 0.42f, 1.0f };
                    mc.Color2 = { 0.20f, 0.22f, 0.26f, 1.0f };
                    mc.TileScale = 8.0f;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Arctic Navy")) {
                    mc.Color1 = { 0.22f, 0.28f, 0.38f, 1.0f };
                    mc.Color2 = { 0.14f, 0.18f, 0.25f, 1.0f };
                    mc.TileScale = 8.0f;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Ceramic White")) {
                    mc.Color1 = { 0.92f, 0.92f, 0.94f, 1.0f };
                    mc.Color2 = { 0.80f, 0.82f, 0.85f, 1.0f };
                    mc.TileScale = 8.0f;
                }

                ImGui::ColorEdit4("Color Primary", glm::value_ptr(mc.Color1));
                ImGui::ColorEdit4("Color Secondary", glm::value_ptr(mc.Color2));
                ImGui::Checkbox("Receive Decals##Mesh", &mc.ReceiveDecals);
                if (mc.ReceiveDecals) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(110.0f);
                    ImGui::InputScalar("Receiver Mask (Hex)##MeshDecalMask", ImGuiDataType_U32,
                        &mc.DecalReceiverMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
                }
                ImGui::SetNextItemWidth(110.0f);
                ImGui::InputScalar("Light Channel Mask (Hex)##MeshLightMask", ImGuiDataType_U32,
                    &mc.LightChannelMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);

                if (ctx.ScenePtr && entity.HasComponent<HierarchyComponent>() && !entity.GetComponent<HierarchyComponent>().Children.empty()) {
                    ImGui::Spacing();
                    if (ImGui::Button("Apply Material & Scale to All Child Parts", ImVec2(-1.0f, 26.0f))) {
                        auto children = entity.GetComponent<HierarchyComponent>().Children;
                        for (auto childId : children) {
                            if (ctx.ScenePtr->GetRegistry().valid(childId) && ctx.ScenePtr->GetRegistry().all_of<MeshInstance3D>(childId)) {
                                auto& childMc = ctx.ScenePtr->GetRegistry().get<MeshInstance3D>(childId);
                                childMc.Color1 = mc.Color1;
                                childMc.Color2 = mc.Color2;
                                childMc.TileScale = mc.TileScale;
                                childMc.PatternMode = mc.PatternMode;
                            }
                        }
                    }
                }
            }, true);
        }

        void DrawMaterialInspector(const InspectorDrawContext& ctx) {
            if (!ctx.Panel) return;
            auto& panel = *ctx.Panel;
            auto& graphCache = InspectorAccess::EntityGraphCache(panel);
            auto& shaderPicker = InspectorAccess::CustomShaderPickerRef(panel);
            auto& matControls = InspectorAccess::MaterialControls(panel);

            DrawCustomComponentCard<MaterialComponent>("PBR Material", ctx.SelectedEntity, [&](MaterialComponent& mat) {
                ImGui::Text("Material Asset:");
                ImGui::SameLine();
                if (mat.HasAsset()) {
                    std::string matName;
                    if (mat.MaterialAsset && !mat.MaterialAsset->GetName().empty()) matName = mat.MaterialAsset->GetName();
                    else if (!mat.AssetPath.empty()) matName = PathToUtf8(PathFromUtf8(mat.AssetPath).stem());
                    if (matName.empty()) matName = mat.UseMaterialGraph ? "MaterialGraph" : "Material";
                    std::string label = (mat.UseMaterialGraph ? "[Graph] " : "") + matName;
                    const ImVec4 btnCol = mat.UseMaterialGraph
                        ? EditorTheme::WithAlpha(EditorTheme::CatMaterial, 0.24f)
                        : EditorTheme::AccentPrimarySoft;
                    const ImVec4 btnHover = mat.UseMaterialGraph
                        ? EditorTheme::WithAlpha(EditorTheme::CatMaterial, 0.34f)
                        : EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.30f);
                    const ImVec4 borderCol = mat.UseMaterialGraph
                        ? EditorTheme::WithAlpha(EditorTheme::CatMaterial, 0.55f)
                        : EditorTheme::WithAlpha(EditorTheme::AccentPrimary, 0.55f);
                    ImGui::PushStyleColor(ImGuiCol_Button, btnCol);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, btnHover);
                    ImGui::PushStyleColor(ImGuiCol_Border, borderCol);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                    ImGui::Button(label.c_str(), ImVec2(ImGui::GetContentRegionAvail().x - 65.0f, 24.0f));
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor(3);
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::BgElevated);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::BgHover);
                    ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::BorderStrong);
                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                    ImGui::Button("None (Local Instance)", ImVec2(ImGui::GetContentRegionAvail().x - 65.0f, 24.0f));
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor(3);
                }

                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const char* pathStr = static_cast<const char*>(payload->Data);
                        std::filesystem::path droppedPath = PathFromUtf8(pathStr ? pathStr : "");
                        std::string ext = PathToUtf8(droppedPath.extension());
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                        const auto droppedKind = (ext == ".kiteasset") ? AssetDSL::PeekAssetKindFromFile(PathToUtf8(droppedPath)) : AssetKind::Unknown;
                        if (droppedKind == AssetKind::Material || droppedKind == AssetKind::MaterialInstance) {
                            SceneHierarchyPanel::ApplyMaterialAssetToComponent(droppedPath, mat);
                        }
                    }
                    ImGui::EndDragDropTarget();
                }

                ImGui::SameLine();
                if (mat.HasAsset()) {
                    if (ImGui::Button("Unlink", ImVec2(60.0f, 24.0f))) mat.MakeUnique();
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
                    if (!mat.AssetPath.empty()) resolvedGraphPath = FileSystem::ResolveAssetPath(PathFromUtf8(mat.AssetPath));
                    else if (mat.MaterialHandle != 0) {
                        const auto byUuid = AssetManager::GetAssetPath(mat.MaterialHandle);
                        if (!byUuid.empty()) resolvedGraphPath = FileSystem::ResolveAssetPath(byUuid);
                    }
                    const std::string canonicalKey = resolvedGraphPath.empty() ? std::string{} : PathToUtf8(resolvedGraphPath.lexically_normal());
                    const auto currentStat = canonicalKey.empty() ? FileSystem::FileStatResult{} : FileSystem::StatFile(resolvedGraphPath);
                    if (graphCache.CanonicalPath != canonicalKey || graphCache.Stat.WriteRevision != currentStat.WriteRevision ||
                        graphCache.Stat.LastWriteTicks != currentStat.LastWriteTicks) {
                        graphCache.CanonicalPath = canonicalKey;
                        graphCache.Stat = currentStat;
                        graphCache.Document = MaterialGraphDocument();
                        graphCache.Loaded = false;
                        graphCache.Error.clear();
                        if (!canonicalKey.empty() && currentStat.Exists) {
                            MaterialGraphDiagnostic diag;
                            const auto fmt = MaterialGraphSession::InspectMaterialAssetFile(resolvedGraphPath);
                            if (fmt == MaterialAssetFormat::Instance) {
                                ResolvedMaterialInstance resolvedInst;
                                if (MaterialInstanceResolver::ResolveFromPath(resolvedGraphPath, resolvedInst, &diag)) {
                                    graphCache.Document = std::move(resolvedInst.EffectiveMasterGraph);
                                    graphCache.Loaded = true;
                                } else {
                                    graphCache.Error = diag.Code + ": " + diag.Message;
                                }
                            } else if (MaterialGraph::Load(resolvedGraphPath, graphCache.Document, &diag)) {
                                graphCache.Loaded = true;
                            } else {
                                graphCache.Error = diag.Code + ": " + diag.Message;
                            }
                        } else {
                            graphCache.Error = "Material Graph asset file missing: " + mat.AssetPath;
                        }
                    }

                    if (mat.HasAsset()) {
                        const auto assetFmt = MaterialGraphSession::InspectMaterialAssetFile(resolvedGraphPath);
                        ImGui::TextColored(ImVec4(0.22f, 0.80f, 0.68f, 1.0f),
                            assetFmt == MaterialAssetFormat::Instance ? "[MATERIAL INSTANCE]" : "[MATERIAL GRAPH]");
                    } else {
                        ImGui::TextColored(ImVec4(0.22f, 0.80f, 0.68f, 1.0f), "[MATERIAL GRAPH]");
                    }
                    if (graphCache.Loaded) {
                        const auto& doc = graphCache.Document;
                        auto& openGraph = InspectorAccess::OnOpenMaterialGraph(panel);
                        if (!resolvedGraphPath.empty() && ImGui::Button("Open in Material Studio Tab", ImVec2(-1.0f, 24.0f)) && openGraph) {
                            openGraph(resolvedGraphPath);
                        }
                        if (ImGui::CollapsingHeader("Material Graph Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
                            for (const auto& param : doc.Parameters) {
                                ImGui::PushID(param.Name.c_str());
                                const size_t expectedCount = static_cast<size_t>(param.Default.Type) + 1u;
                                const auto ovIt = mat.GraphInstance.Overrides.find(param.Name);
                                const bool hasOv = ovIt != mat.GraphInstance.Overrides.end() && ovIt->second.Type == param.Default.Type;
                                MaterialValue current = hasOv ? ovIt->second : param.Default;
                                current.Components.resize(expectedCount, 0.0f);
                                ImGui::TextUnformatted(param.Name.c_str());
                                bool edited = false;
                                if (param.Default.Type == MaterialValueType::Float) edited |= ImGui::DragFloat("##Value", &current.Components[0], 0.01f);
                                else if (param.Default.Type == MaterialValueType::Float2) edited |= ImGui::DragFloat2("##Value", current.Components.data(), 0.01f);
                                else if (param.Default.Type == MaterialValueType::Float3) edited |= ImGui::ColorEdit3("##Value", current.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                                else if (param.Default.Type == MaterialValueType::Float4) edited |= ImGui::ColorEdit4("##Value", current.Components.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                                if (edited) {
                                    current.Type = param.Default.Type;
                                    mat.GraphInstance.Overrides[param.Name] = current;
                                }
                                ImGui::PopID();
                            }
                        }
                    } else if (!graphCache.Error.empty()) {
                        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.35f, 1.0f), "%s", graphCache.Error.c_str());
                    }
                    return;
                }

                if (ImGui::CollapsingHeader("Advanced (Legacy Custom HLSL)", mat.UseCustomShader ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
                    std::string shaderName = mat.AssetPath.empty() ? "CustomShader" : std::filesystem::path(mat.AssetPath).stem().string();
                    if (shaderPicker.Draw("EntityMaterialShader", mat, shaderName, InspectorAccess::OnOpenHLSLStudio(panel))) {
                        if (mat.HasAsset()) mat.SyncToAsset();
                        mat.SyncToRHI();
                    }
                }
                if (matControls.Draw(mat, InspectorAccess::HasActiveRenderSettings(panel) ? &InspectorAccess::ActiveRenderSettings(panel) : nullptr)) {
                    if (mat.HasAsset()) mat.SyncToAsset();
                    mat.SyncToRHI();
                }
            }, true, nullptr, true, [](MaterialComponent& mat) {
                mat.ResetToDefault();
                if (mat.HasAsset() && !mat.UseMaterialGraph) mat.SyncToAsset();
            });
        }

        void DrawSkyboxInspector(const InspectorDrawContext& ctx) {
            DrawCustomComponentCard<SkyboxComponent>("Skybox & Environment", ctx.SelectedEntity, [&](SkyboxComponent& sbc) {
                ImGui::Checkbox("Enable Skybox", &sbc.Enabled);
                ImGui::Checkbox("Environment Lighting", &sbc.EnvironmentLighting);
                const char* skyboxTypes[] = { "Procedural Atmospheric", "HDR Cubemap (IBL)", "Physical Atmosphere (Hillaire 2020)" };
                int currentType = static_cast<int>(sbc.Type);
                if (currentType < 0 || currentType > 2) currentType = static_cast<int>(SkyboxType::PhysicalAtmosphere);
                if (ImGui::Combo("Skybox Type", &currentType, skyboxTypes, IM_ARRAYSIZE(skyboxTypes))) {
                    sbc.Type = static_cast<SkyboxType>(currentType);
                }
                if (sbc.Type == SkyboxType::HDRCubemap) {
                    char hdrBuf[260]{};
                    std::strncpy(hdrBuf, sbc.HDRPath.c_str(), sizeof(hdrBuf) - 1);
                    if (ImGui::InputText("##HDRPath", hdrBuf, sizeof(hdrBuf))) sbc.HDRPath = hdrBuf;
                    ImGui::SameLine();
                    if (ImGui::Button("Browse...")) {
                        std::string selected = FileDialogs::OpenFile("Radiance HDR (*.hdr)\0*.hdr\0All Files (*.*)\0*.*\0");
                        if (!selected.empty()) sbc.HDRPath = selected;
                    }
                    ImGui::SliderFloat("Radiance / Intensity", &sbc.Intensity, 0.0f, 5.0f, "%.2f");
                    ImGui::SliderFloat("Exposure", &sbc.Exposure, 0.1f, 5.0f, "%.2f");
                    ImGui::SliderFloat("Environment Rotation", &sbc.EnvironmentRotation, -360.0f, 360.0f, "%.1f deg");
                } else if (sbc.Type == SkyboxType::PhysicalAtmosphere) {
                    ImGui::SliderFloat("Radiance / Intensity", &sbc.Intensity, 0.0f, 5.0f, "%.2f");
                    ImGui::SliderFloat("Exposure", &sbc.Exposure, 0.1f, 5.0f, "%.2f");
                    ImGui::SliderFloat("Sun Disk Size (rad)", &sbc.PhysicalSunAngularRadius, 0.001f, 0.15f, "%.5f rad");
                    ImGui::Checkbox("Sync with Directional Sun Light", &sbc.SyncWithSun);
                    if (!sbc.SyncWithSun) {
                        ImGui::SliderFloat("Custom Sun Azimuth", &sbc.CustomAzimuth, 0.0f, 360.0f, "%.1f deg");
                        ImGui::SliderFloat("Custom Sun Elevation", &sbc.CustomElevation, -10.0f, 89.0f, "%.1f deg");
                    }
                    if (ImGui::CollapsingHeader("Atmosphere Scattering (Hillaire 2020)", ImGuiTreeNodeFlags_DefaultOpen)) {
                        ImGui::DragFloat("Planet Radius (km)", &sbc.PlanetRadiusKm, 10.0f, 100.0f, 20000.0f, "%.1f");
                        ImGui::DragFloat("Atmosphere Height (km)", &sbc.AtmosphereHeightKm, 1.0f, 10.0f, 300.0f, "%.1f");
                        ImGui::DragFloat("Rayleigh Scale Height (km)", &sbc.RayleighScaleHeightKm, 0.1f, 0.5f, 30.0f, "%.2f");
                        ImGui::DragFloat("Mie Scattering (1/km)", &sbc.MieScattering, 0.0002f, 0.0f, 0.05f, "%.5f");
                        ImGui::SliderFloat("Mie Anisotropy (g)", &sbc.MieAnisotropy, 0.0f, 0.95f, "%.2f");
                        ImGui::SliderFloat("Weather Turbidity", &sbc.AtmosphericWeatherTurbidity, 0.1f, 5.0f, "%.2f");
                        ImGui::DragFloat("Aerial Perspective Distance (km)", &sbc.AerialPerspectiveDistanceKm, 0.5f, 1.0f, 128.0f, "%.1f");
                        ImGui::SliderFloat("Aerial Perspective Intensity", &sbc.AerialPerspectiveIntensity, 0.0f, 2.0f, "%.2f");
                    }
                } else {
                    ImGui::Checkbox("Hemisphere Ambient Lighting", &sbc.HemisphereAmbient);
                    ImGui::ColorEdit3("Zenith Color", glm::value_ptr(sbc.ZenithColor));
                    ImGui::ColorEdit3("Horizon Color", glm::value_ptr(sbc.HorizonColor));
                    ImGui::ColorEdit3("Ground Color", glm::value_ptr(sbc.GroundColor));
                    ImGui::SliderFloat("Turbidity (Haze)", &sbc.Turbidity, 0.2f, 4.0f, "%.2f");
                    ImGui::SliderFloat("Sun Disk Size", &sbc.SunSize, 0.01f, 0.15f, "%.3f");
                    ImGui::SliderFloat("Sun Glow (Corona)", &sbc.SunGlow, 0.02f, 0.80f, "%.2f");
                    ImGui::Checkbox("Sync with Directional Sun Light", &sbc.SyncWithSun);
                    if (!sbc.SyncWithSun) {
                        ImGui::SliderFloat("Custom Sun Azimuth", &sbc.CustomAzimuth, 0.0f, 360.0f, "%.1f deg");
                        ImGui::SliderFloat("Custom Sun Elevation", &sbc.CustomElevation, 1.0f, 89.0f, "%.1f deg");
                    }
                    if (ImGui::SmallButton("Clear Noon")) sbc.SetPresetNoon();
                    ImGui::SameLine(); if (ImGui::SmallButton("Golden Sunset")) sbc.SetPresetSunset();
                    ImGui::SameLine(); if (ImGui::SmallButton("Starry Night")) sbc.SetPresetNight();
                    ImGui::SameLine(); if (ImGui::SmallButton("Overcast")) sbc.SetPresetOvercast();
                    ImGui::SameLine(); if (ImGui::SmallButton("Mars Sky")) sbc.SetPresetAlienMars();
                }
            }, true, nullptr, true);
        }

        void DrawReflectionProbeInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<ReflectionProbeComponent>("Reflection Probe", entity, [&](ReflectionProbeComponent& rpc) {
                ImGui::Checkbox("Enabled", &rpc.Enabled);
                const char* shapeItems[] = { "Box", "Sphere" };
                int shapeIdx = (rpc.Shape == ProbeShape::Sphere) ? 1 : 0;
                if (ImGui::Combo("Volume Shape", &shapeIdx, shapeItems, 2)) {
                    rpc.Shape = (shapeIdx == 1) ? ProbeShape::Sphere : ProbeShape::Box;
                }
                if (rpc.Shape == ProbeShape::Box) ImGui::DragFloat3("Box Extents (m)", glm::value_ptr(rpc.BoxExtents), 0.1f, 0.1f, 5000.0f, "%.2f");
                else ImGui::DragFloat("Radius (m)", &rpc.Radius, 0.1f, 0.1f, 5000.0f, "%.2f");
                ImGui::DragFloat3("Local Offset (m)", glm::value_ptr(rpc.BoxOffset), 0.05f, -5000.0f, 5000.0f, "%.2f");
                ImGui::DragFloat("Blend Distance (m)", &rpc.BlendDistance, 0.05f, 0.0f, 500.0f, "%.2f");
                ImGui::SliderFloat("Intensity", &rpc.Intensity, 0.0f, 20.0f, "%.2f");
                ImGui::Checkbox("Parallax Corrected", &rpc.ParallaxCorrected);
                ImGui::Checkbox("Dynamic Capture", &rpc.DynamicCapture);
                if (rpc.DynamicCapture) {
                    static constexpr uint32_t kResValues[] = { 32u, 64u, 128u, 256u, 512u };
                    const char* resLabels[] = { "32 x 32", "64 x 64", "128 x 128", "256 x 256", "512 x 512" };
                    int resIdx = 2;
                    for (int i = 0; i < 5; ++i) { if (rpc.CaptureResolution <= kResValues[i]) { resIdx = i; break; } }
                    if (ImGui::Combo("Capture Resolution", &resIdx, resLabels, 5)) rpc.CaptureResolution = kResValues[resIdx];
                    ImGui::Checkbox("Capture Shadows", &rpc.CaptureShadows);
                    ImGui::DragFloat("Capture Near", &rpc.CaptureNearPlane, 0.01f, 0.01f, 10.0f, "%.3f");
                    ImGui::DragFloat("Capture Far", &rpc.CaptureFarPlane, 1.0f, 1.0f, 10000.0f, "%.1f");
                    const uint64_t keyId = static_cast<uint64_t>(static_cast<uint32_t>(entity));
                    const UUID uuid = entity.GetUUID();
                    auto& rs = RenderService::Get();
                    if (ImGui::Button("Capture Now##ProbeCaptureNow")) rs.RequestDynamicReflectionCapture(keyId, uuid);
                    ImGui::SameLine();
                    if (ImGui::Button("Invalidate##ProbeInvalidate")) rs.InvalidateDynamicReflectionProbe(keyId, uuid, "inspector_manual_invalidate");
                }
            }, true, nullptr, true);
        }

        void DrawDecalVolumeInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<DecalVolumeComponent>("Decal Volume", entity, [&](DecalVolumeComponent& dvc) {
                ImGui::Checkbox("Enabled##DecalEnabled", &dvc.Enabled);
                ImGui::SameLine();
                ImGui::Checkbox("Editor Only##DecalEditorOnly", &dvc.EditorOnly);

                auto assignMaterialPath = [&](const std::filesystem::path& chosenPath) {
                    const std::filesystem::path resolved = FileSystem::ResolveAssetPath(chosenPath);
                    std::string ref;
                    dvc.MaterialPath = (!resolved.empty() && FileSystem::MakeAssetReference(resolved, ref)) ? ref : PathToUtf8(chosenPath);
                    dvc.MaterialHandle = (!resolved.empty() && FileSystem::Exists(resolved)) ? AssetManager::GetAssetUUID(resolved) : UUID(0);
                };

                char matPathBuf[512]{};
                std::strncpy(matPathBuf, dvc.MaterialPath.c_str(), sizeof(matPathBuf) - 1);
                ImGui::Text("Decal Material");
                ImGui::SetNextItemWidth(-96.0f);
                if (ImGui::InputText("##DecalMaterialPath", matPathBuf, sizeof(matPathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    assignMaterialPath(PathFromUtf8(matPathBuf));
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) assignMaterialPath(PathFromUtf8(matPathBuf));
                ImGui::SameLine();
                if (ImGui::Button("...##BrowseDecalMat")) {
                    const std::string selected = FileDialogs::OpenFile("Kite Material Asset (*.kiteasset;*.kitemat)\0*.kiteasset;*.kitemat\0All Files (*.*)\0*.*\0");
                    if (!selected.empty()) assignMaterialPath(PathFromUtf8(selected));
                }
                ImGui::SameLine();
                if (ImGui::Button("Clear##ClearDecalMat")) { dvc.MaterialPath.clear(); dvc.MaterialHandle = UUID(0); }

                std::string diagMsg, diagCode;
                DecalMaterialEligibility diagElig{};
                const bool matEligible = SceneHierarchyPanel::ValidateDecalMaterialDiagnostic(dvc, &diagMsg, &diagCode, &diagElig);
                dvc.BindingDiagnostic = matEligible ? std::string{} : (diagCode + ": " + diagMsg);
                if (matEligible) ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "Material Status: %s", diagMsg.c_str());
                else ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.34f, 1.0f), "%s: %s", diagCode.c_str(), diagMsg.c_str());

                if (ImGui::DragFloat3("Box Extents (m)##DecalExtents", glm::value_ptr(dvc.BoxExtents), 0.05f, 0.01f, 500.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);
                if (ImGui::DragInt("Priority##DecalPriority", &dvc.Priority, 1.0f, -32768, 32767)) SanitizeDecalVolumeComponent(dvc);
                if (ImGui::DragInt("Sort Order##DecalSort", &dvc.SortOrder, 1.0f, -32768, 32767)) SanitizeDecalVolumeComponent(dvc);
                ImGui::ColorEdit4("Tint Color##DecalTint", glm::value_ptr(dvc.TintColor));
                if (ImGui::SliderFloat("Opacity##DecalOpacity", &dvc.Opacity, 0.0f, 1.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);

                ImGui::Text("Channel Mask");
                auto channelToggle = [&](const char* label, DecalChannelMask bit) {
                    bool enabled = HasDecalChannel(dvc.ChannelMask, bit);
                    if (ImGui::Checkbox(label, &enabled)) {
                        dvc.ChannelMask = enabled ? (dvc.ChannelMask | bit) : (dvc.ChannelMask & ~bit);
                        SanitizeDecalVolumeComponent(dvc);
                    }
                };
                channelToggle("BaseColor##DecalChBase", DecalChannelMask::BaseColor);
                ImGui::SameLine();
                channelToggle("Normal##DecalChNorm", DecalChannelMask::Normal);
                ImGui::SameLine();
                channelToggle("Roughness##DecalChRough", DecalChannelMask::Roughness);
                ImGui::SameLine();
                channelToggle("Metallic##DecalChMetal", DecalChannelMask::Metallic);

                int normalMode = (dvc.NormalBlendMode == DecalNormalBlendMode::LinearBlend) ? 1 : 0;
                const char* normalModes[] = { "ReorientedNormalMapping", "LinearBlend" };
                if (ImGui::Combo("Normal Blend##DecalNormBlend", &normalMode, normalModes, 2)) {
                    dvc.NormalBlendMode = (normalMode == 1)
                        ? DecalNormalBlendMode::LinearBlend
                        : DecalNormalBlendMode::ReorientedNormalMapping;
                }
                if (ImGui::SliderFloat("Normal Strength##DecalNormStr", &dvc.NormalStrength, 0.0f, 4.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);

                ImGui::Checkbox("Override Roughness##DecalOvRough", &dvc.OverrideRoughness);
                if (dvc.OverrideRoughness) {
                    ImGui::SameLine();
                    if (ImGui::SliderFloat("##DecalRoughVal", &dvc.RoughnessOverride, 0.04f, 1.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);
                }
                ImGui::Checkbox("Override Metallic##DecalOvMetal", &dvc.OverrideMetallic);
                if (dvc.OverrideMetallic) {
                    ImGui::SameLine();
                    if (ImGui::SliderFloat("##DecalMetalVal", &dvc.MetallicOverride, 0.0f, 1.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);
                }

                if (ImGui::DragFloat("Fade Distance##DecalFadeDist", &dvc.FadeDistance, 0.5f, 0.0f, 1000.0f, "%.1f")) SanitizeDecalVolumeComponent(dvc);
                if (ImGui::DragFloat("Fade Range##DecalFadeRange", &dvc.FadeRange, 0.25f, 0.0f, 500.0f, "%.1f")) SanitizeDecalVolumeComponent(dvc);
                if (ImGui::SliderFloat("Angle Fade Start##DecalAngleStart", &dvc.AngleFadeStart, 0.0f, 1.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);
                if (ImGui::SliderFloat("Angle Fade End##DecalAngleEnd", &dvc.AngleFadeEnd, 0.0f, 1.0f, "%.2f")) SanitizeDecalVolumeComponent(dvc);

                ImGui::DragFloat2("UV Scale##DecalUVScale", glm::value_ptr(dvc.UVScale), 0.05f, -32.0f, 32.0f, "%.2f");
                ImGui::DragFloat2("UV Offset##DecalUVOffset", glm::value_ptr(dvc.UVOffset), 0.02f, -32.0f, 32.0f, "%.2f");
                ImGui::InputScalar("Layer Mask (Hex)##DecalLayerMask", ImGuiDataType_U32, &dvc.LayerMask, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
                ImGui::Checkbox("Affect Static Meshes##DecalStatic", &dvc.AffectStaticMeshes);
                ImGui::SameLine();
                ImGui::Checkbox("Affect Skeletal Meshes##DecalSkel", &dvc.AffectSkeletalMeshes);
                if (entity.HasComponent<TransformComponent>()) {
                    if (ImGui::SmallButton("Orient -Z Down (-Y)##DecalOrientDown")) {
                        DecalProjectionHelper::ApplyToEntity(entity, entity.GetComponent<TransformComponent>().Translation, glm::vec3(0.0f, 1.0f, 0.0f), dvc.BoxExtents * 0.5f);
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Orient -Z Forward##DecalOrientFwd")) {
                        DecalProjectionHelper::ApplyToEntity(entity, entity.GetComponent<TransformComponent>().Translation, glm::vec3(0.0f, 0.0f, 1.0f), dvc.BoxExtents * 0.5f);
                    }
                }
            }, true, nullptr, true);
        }

        void DrawVolumetricCloudInspector(const InspectorDrawContext& ctx) {
            DrawCustomComponentCard<VolumetricCloudComponent>("Volumetric Clouds", ctx.SelectedEntity, [&](VolumetricCloudComponent& vc) {
                ImGui::Checkbox("Enabled", &vc.Enabled);
                ImGui::DragFloat("Bottom Altitude (km)", &vc.BottomAltitudeKm, 0.1f, 0.1f, 30.0f, "%.2f");
                ImGui::DragFloat("Top Altitude (km)", &vc.TopAltitudeKm, 0.1f, vc.BottomAltitudeKm + 0.25f, 60.0f, "%.2f");
                ImGui::SliderFloat("Coverage", &vc.Coverage, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Density", &vc.Density, 0.0f, 0.25f, "%.4f");
                ImGui::SliderFloat("Detail Erosion", &vc.DetailErosion, 0.0f, 1.0f, "%.2f");
                ImGui::ColorEdit3("Albedo", glm::value_ptr(vc.Albedo));
                ImGui::SliderFloat("Silver Lining Intensity", &vc.SilverLiningIntensity, 0.0f, 4.0f, "%.2f");
                ImGui::SliderFloat("Silver Lining Spread", &vc.SilverLiningSpread, 0.05f, 1.0f, "%.2f");
                ImGui::SliderFloat("Multi-Scatter", &vc.MultiScatterContribution, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Wind Speed Scale", &vc.WindSpeedScale, 0.0f, 5.0f, "%.2f");
                ImGui::DragFloat("Shadow Extent (m)", &vc.ShadowExtentMeters, 100.0f, 500.0f, 50000.0f, "%.0f");
                ImGui::SliderFloat("Shadow Intensity", &vc.ShadowIntensity, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Temporal Blend", &vc.TemporalBlendFactor, 0.0f, 0.96f, "%.2f");
                int steps = static_cast<int>(vc.MaxRaymarchSteps);
                if (ImGui::SliderInt("Max Raymarch Steps", &steps, 16, 128)) {
                    vc.MaxRaymarchSteps = static_cast<uint32_t>(std::clamp(steps, 16, 128));
                }
            }, true, nullptr, true);
        }

        void DrawVsmTelemetrySummary() {
            const auto& vt = RenderService::Get().GetLastFrameDiagnostics().VSMTelemetry;
            ImGui::Separator();
            ImGui::TextDisabled("Shadow Route: %s | VSM: %s",
                                vt.EffectiveShadowRoute.c_str(),
                                vt.Active ? "Active" : "Inactive");
            if (vt.Active) {
                ImGui::TextDisabled("Clipmaps: %u | Local Views: %u | Cache Hit: %.1f%% (%u/%u pages, %.2f MB)",
                                    vt.ActiveDirectionalClipmaps,
                                    vt.ActiveLocalVSMViews,
                                    vt.CacheHitRate * 100.0f,
                                    vt.PhysicalPagesAllocated,
                                    vt.PhysicalPoolCapacityPages,
                                    static_cast<double>(vt.PhysicalPoolBytes) / (1024.0 * 1024.0));
            }
        }

        void DrawDirectionalLightInspector(const InspectorDrawContext& ctx) {
            Entity entity = ctx.SelectedEntity;
            DrawCustomComponentCard<DirectionalLightComponent>("Directional Light", entity, [&](DirectionalLightComponent& dlc) {
                ImGui::ColorEdit3("Color", glm::value_ptr(dlc.Color));
                ImGui::Checkbox("Use Temperature (Kelvin)", &dlc.UseTemperature);
                if (dlc.UseTemperature) {
                    ImGui::SliderFloat("Temperature (K)", &dlc.TemperatureK, 1500.0f, 15000.0f, "%.0f K");
                    dlc.TemperatureK = std::clamp(dlc.TemperatureK, 1500.0f, 15000.0f);
                    const glm::vec3 kRgb = KelvinToLinearRGB(dlc.TemperatureK);
                    ImGui::SameLine();
                    ImGui::ColorButton("##KelvinSwatch", ImVec4(kRgb.r, kRgb.g, kRgb.b, 1.0f),
                                       ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(22.0f, 18.0f));
                    if (ImGui::SmallButton("2700K Warm##Temp2700")) dlc.TemperatureK = 2700.0f;
                    ImGui::SameLine();
                    if (ImGui::SmallButton("5500K Daylight##Temp5500")) dlc.TemperatureK = 5500.0f;
                    ImGui::SameLine();
                    if (ImGui::SmallButton("6500K Noon##Temp6500")) dlc.TemperatureK = 6500.0f;
                    ImGui::SameLine();
                    if (ImGui::SmallButton("9000K Blue##Temp9000")) dlc.TemperatureK = 9000.0f;
                }

                ImGui::DragFloat("Intensity", &dlc.Intensity, 0.02f, 0.0f, 100.0f, "%.2f");
                ImGui::TextDisabled("  ~%.0f lx nominal", static_cast<double>(std::max(dlc.Intensity, 0.0f)) * 100000.0);
                if (ImGui::SmallButton("Sun 1.0##Int1")) dlc.Intensity = 1.0f;
                ImGui::SameLine();
                if (ImGui::SmallButton("Direct 1.3##Int13")) dlc.Intensity = 1.3f;
                ImGui::SameLine();
                if (ImGui::SmallButton("Overcast 0.25##Int025")) dlc.Intensity = 0.25f;
                ImGui::SameLine();
                if (ImGui::SmallButton("Moon 0.04##Int004")) dlc.Intensity = 0.04f;

                ImGui::SliderFloat("Ambient Intensity", &dlc.AmbientIntensity, 0.0f, 2.0f, "%.2f");
                if (ImGui::DragFloat("Source Angle (deg)", &dlc.SourceAngleDeg, 0.02f, 0.0f, 15.0f, "%.2f deg")) {
                    dlc.SourceAngleDeg = std::clamp(dlc.SourceAngleDeg, 0.0f, 15.0f);
                }
                ImGui::TextDisabled("  Solar angular half-radius: %.5f rad (0.53 deg = Earth sun)",
                                    dlc.GetSolarAngularRadiusRad());

                ImGui::Separator();
                ImGui::Checkbox("Atmosphere Sun Light", &dlc.AtmosphereSunLight);
                if (dlc.AtmosphereSunLight) {
                    const char* sunIdxLabels[] = { "Sun 0 (Primary Daytime)", "Moon / Secondary 1 (Night Takeover)" };
                    int idx = std::clamp(dlc.AtmosphereSunIndex, 0, 1);
                    if (ImGui::Combo("Atmosphere Sun Index", &idx, sunIdxLabels, 2)) {
                        dlc.AtmosphereSunIndex = idx;
                    }
                }
                const char* dirModeLabels[] = { "Azimuth & Elevation", "Transform Rotation (+Z)" };
                int dirModeIdx = (dlc.DirectionMode == SunDirectionMode::TransformRotation) ? 1 : 0;
                if (ImGui::Combo("Direction Mode", &dirModeIdx, dirModeLabels, 2)) {
                    dlc.DirectionMode = (dirModeIdx == 1)
                        ? SunDirectionMode::TransformRotation
                        : SunDirectionMode::AzimuthElevation;
                }
                if (dlc.DirectionMode == SunDirectionMode::AzimuthElevation) {
                    ImGui::SliderFloat("Azimuth (deg)", &dlc.Azimuth, 0.0f, 360.0f, "%.1f");
                    ImGui::SliderFloat("Elevation (deg)", &dlc.Elevation, -90.0f, 90.0f, "%.1f");
                    ImGui::TextDisabled("Tip: Hold Ctrl + L + drag mouse in Viewport to orbit light.");
                } else {
                    ImGui::TextDisabled("Driven by entity Transform Rotation (+Z axis -> toward light).");
                }

                if (ImGui::CollapsingHeader("Shadows & Cascaded Maps", ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::Checkbox("Cast Shadows", &dlc.CastShadows);
                    const char* sqLabels[] = { "Medium (1024)", "High (2048)", "Ultra (4096)" };
                    int sq = std::clamp(dlc.ShadowQuality, 0, 2);
                    if (ImGui::Combo("Shadow Quality", &sq, sqLabels, 3)) {
                        dlc.ShadowQuality = sq;
                    }
                    ImGui::DragFloat("Max Shadow Distance (m)", &dlc.MaxShadowDistance, 1.0f, 10.0f, 2000.0f, "%.1f");
                    ImGui::SliderFloat("Cascade Split Lambda", &dlc.CascadeSplitLambda, 0.0f, 1.0f, "%.2f");
                    ImGui::DragFloat("Shadow Bias", &dlc.ShadowBias, 0.0001f, 0.0f, 0.05f, "%.5f");
                    ImGui::DragFloat("Shadow Slope Bias", &dlc.ShadowSlopeBias, 0.0001f, 0.0f, 0.05f, "%.5f");
                    ImGui::DragFloat("Shadow Normal Bias", &dlc.ShadowNormalBias, 0.001f, 0.0f, 0.25f, "%.4f");
                    ImGui::DragFloat("Shadow Filter Radius", &dlc.ShadowFilterRadius, 0.05f, 0.0f, 8.0f, "%.2f");
                    ImGui::DragFloat("Cookie Scale", &dlc.CookieScale, 0.5f, 0.1f, 500.0f, "%.1f");
                }
                DrawVsmTelemetrySummary();
            }, true, nullptr, true);
        }

    } // namespace

    void RegisterBuiltinCustomInspectors_Rendering() {
        auto& reg = ComponentInspectorRegistry::Get();

        CustomInspectorEntry tr; tr.DrawCardFn = DrawTransformInspector;
        reg.Register("TransformComponent", std::move(tr));

        CustomInspectorEntry mesh; mesh.DrawCardFn = DrawMeshInstanceInspector;
        reg.Register("MeshInstance3D", std::move(mesh));

        CustomInspectorEntry mat; mat.DrawCardFn = DrawMaterialInspector;
        reg.Register("MaterialComponent", std::move(mat));

        CustomInspectorEntry sky; sky.DrawCardFn = DrawSkyboxInspector;
        reg.Register("SkyboxComponent", std::move(sky));

        CustomInspectorEntry cloud; cloud.DrawCardFn = DrawVolumetricCloudInspector;
        reg.Register("VolumetricCloudComponent", std::move(cloud));

        CustomInspectorEntry probe; probe.DrawCardFn = DrawReflectionProbeInspector;
        reg.Register("ReflectionProbeComponent", std::move(probe));

        CustomInspectorEntry decal; decal.DrawCardFn = DrawDecalVolumeInspector;
        reg.Register("DecalVolumeComponent", std::move(decal));

        CustomInspectorEntry planar;
        planar.PostReflectedDrawFn = [](const InspectorDrawContext& ctx, void*) {
            const uint64_t keyId = static_cast<uint64_t>(static_cast<uint32_t>(ctx.SelectedEntity));
            const UUID uuid = ctx.SelectedEntity.GetUUID();
            auto& rs = RenderService::Get();
            if (const auto status = rs.GetPlanarReflectionStatus(keyId, uuid)) {
                ImGui::TextDisabled("Gen %llu | %ux%u", static_cast<unsigned long long>(status->ActiveGenerationID), status->TargetWidth, status->TargetHeight);
            }
            if (ImGui::Button("Capture Now")) rs.RequestPlanarReflectionCapture(keyId, uuid);
            ImGui::SameLine();
            if (ImGui::Button("Invalidate")) rs.InvalidatePlanarReflection(keyId, uuid, "inspector_manual_invalidate");
        };
        reg.Register("PlanarReflectionComponent", std::move(planar));

        CustomInspectorEntry ddgi;
        ddgi.PostReflectedDrawFn = [](const InspectorDrawContext&, void* compPtr) {
            auto& d = *static_cast<DDGIProbeGridComponent*>(compPtr);
            d.CascadeCount = std::clamp(d.CascadeCount, 1, static_cast<int>(DDGIContract::MaxCascades));
            d.MaxProbesPerFrame = std::clamp(d.MaxProbesPerFrame, 1, static_cast<int>(DDGIContract::HardMaxProbesPerFrame));

            ImGui::Separator();
            ImGui::TextDisabled("DDGI 2.0 Cascade Presets:");
            if (ImGui::SmallButton("Indoor 1x (2m)##DDGIIndoor1x")) {
                d.CascadeCount = 1;
                d.GridDimensions = { 8, 4, 8 };
                d.GridSpacing = { 2.0f, 2.0f, 2.0f };
                d.FollowCamera = false;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Open-World 3x (2/6/18m)##DDGIOpen3x")) {
                d.CascadeCount = 3;
                d.GridDimensions = { 8, 4, 8 };
                d.GridSpacing = { 2.0f, 2.0f, 2.0f };
                d.CascadeSpacingScale = 3.0f;
                d.FollowCamera = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Wide 3x (3/9/27m)##DDGIWide3x")) {
                d.CascadeCount = 3;
                d.GridDimensions = { 8, 4, 8 };
                d.GridSpacing = { 3.0f, 3.0f, 3.0f };
                d.CascadeSpacingScale = 3.0f;
                d.FollowCamera = true;
            }

            const uint32_t cascades = static_cast<uint32_t>(d.CascadeCount);
            const auto budget = DDGIContract::EstimateMemoryBudget(
                d.GridDimensions, static_cast<uint32_t>(d.MaxProbesPerFrame), false, cascades);
            if (budget.Extent.Valid) {
                ImGui::TextDisabled("Cascades: %u | Probes: %u (%u/cascade) | DDGICascadeAtlas Est: %.2f MiB",
                                    budget.Extent.CascadeCount,
                                    budget.Extent.ProbeCount,
                                    budget.Extent.ProbesPerCascade,
                                    static_cast<double>(budget.TotalLogicalBytes) / (1024.0 * 1024.0));
                const float scale = std::clamp(d.CascadeSpacingScale, 1.5f, 8.0f);
                const glm::vec3 baseSpacing = glm::max(d.GridSpacing, glm::vec3(0.05f));
                const glm::vec3 spanCount = glm::vec3(glm::max(d.GridDimensions - 1, glm::ivec3(1)));
                for (uint32_t c = 0u; c < budget.Extent.CascadeCount; ++c) {
                    const float mult = std::pow(scale, static_cast<float>(c));
                    const glm::vec3 cSpan = baseSpacing * mult * spanCount;
                    ImGui::TextDisabled("  C%u: spacing=%.1fm, span=(%.0fx%.0fx%.0fm)",
                                        c, baseSpacing.x * mult, cSpan.x, cSpan.y, cSpan.z);
                }
            }

            const auto& dt = RenderService::Get().GetLastFrameDiagnostics().DDGITelemetry;
            if (dt.Active) {
                ImGui::TextDisabled("Live: Backend=%s | Active=%u Reloc=%u Inact=%u Dirty=%u | CoarseLOD=%s",
                                    dt.EffectiveBackend.c_str(),
                                    dt.ActiveProbeCount,
                                    dt.RelocatedProbeCount,
                                    dt.InactiveProbeCount,
                                    dt.PendingDirtyCount,
                                    dt.CoarseLODCaptureEnabled ? "On" : "Off");
            }
            if (d.BackendMode == DDGIBackendMode::RTDDGI || dt.RTRequestedFallbackActive) {
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.25f, 1.0f),
                                   "RTDDGI is deferred to M16 Ray Tracing; deterministically falling back to RasterCapture.");
            }
        };
        reg.Register("DDGIProbeGridComponent", std::move(ddgi));

        auto drawVsmLightTelemetry = [](const InspectorDrawContext&, void*) {
            DrawVsmTelemetrySummary();
        };
        CustomInspectorEntry dirEntry;
        dirEntry.DrawCardFn = DrawDirectionalLightInspector;
        reg.Register("DirectionalLightComponent", std::move(dirEntry));

        for (const char* lightCompName : { "PointLightComponent", "SpotLightComponent" }) {
            CustomInspectorEntry lightEntry;
            lightEntry.PostReflectedDrawFn = drawVsmLightTelemetry;
            reg.Register(lightCompName, std::move(lightEntry));
        }
    }

} // namespace Kite
