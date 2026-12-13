#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/AssetThumbnailManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/Path.hpp>
#include <Kite/Window.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/AudioClip.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Application.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Extensions/NRIHelper.h>
#include <imgui.h>
#include <glm/gtc/type_ptr.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <functional>
#include <algorithm>
#include <cctype>

namespace Kite {

    void SceneHierarchyPanel::SetImGuiLayer(ImGuiLayer* layer) {
        m_ImGuiLayer = layer;
        m_TextureRegistrar = layer ? layer->GetTextureRegistrar() : GuiTextureRegistrar{};
        m_DeferredRelease = layer ? layer->GetDeferredReleaser() : GuiDeferredReleaser{};
    }

    void SceneHierarchyPanel::ClearTexturePreview() {
        m_TexturePreviewLease.Reset();
        m_RHITexturePreview.reset();
        m_TexturePreviewImGuiID = 0;
        m_LoadedTexturePath.clear();
        m_LoadedTextureWidth = m_LoadedTextureHeight = m_LoadedTextureChannels = 0;
    }

    void SceneHierarchyPanel::LoadTexturePreview(const std::filesystem::path& path) {
        ImageDecodeOptions options;
        const auto source = LoadImageSource(path, options);
        auto failure = [&] { if (m_LoadedTexturePath != path) ClearTexturePreview(); };
        if (!RHI::RHIDevice::Get().IsNativeReady()) {
            failure();
            return;
        }
        auto texture = ImageTextureCache::GetNative(source);
        if (!texture) { failure(); return; }
        if (m_LoadedTexturePath == path && m_RHITexturePreview == texture && m_TexturePreviewLease.IsValid()) return;
        auto token = m_TextureRegistrar ? m_TextureRegistrar(*texture) : GuiTextureLease{};
        if (!token.IsValid()) { failure(); return; }
        ClearTexturePreview(); m_RHITexturePreview = std::move(texture); m_TexturePreviewLease = std::move(token);
        m_TexturePreviewImGuiID = m_TexturePreviewLease.GetID();
        m_LoadedTextureWidth = m_RHITexturePreview->GetWidth(); m_LoadedTextureHeight = m_RHITexturePreview->GetHeight();
        m_LoadedTexturePath = path; m_LoadedTextureChannels = source.Image ? source.Image->SourceChannels : 4;
    }

    void SceneHierarchyPanel::DrawAssetProperties(const std::filesystem::path& path) {
        const uint64_t curFrame = ImGui::GetCurrentContext() ? static_cast<uint64_t>(ImGui::GetFrameCount()) : 0ull;
        const uint64_t srcGen = FileSystem::GetSourceGeneration();
        const bool needsMetadataRefresh =
            (m_CachedAssetMetadata.Path != path) ||
            !m_CachedAssetMetadata.HasStat ||
            (srcGen != m_CachedAssetMetadata.LastSourceGeneration) ||
            (curFrame >= m_CachedAssetMetadata.LastCheckFrame + 60ull);
        if (needsMetadataRefresh) {
            const auto st = FileSystem::StatFile(path);
            const bool fileUnchanged =
                (m_CachedAssetMetadata.Path == path) &&
                m_CachedAssetMetadata.HasStat &&
                st.Exists &&
                m_CachedAssetMetadata.Stat.Exists &&
                st.Size == m_CachedAssetMetadata.Stat.Size &&
                st.LastWriteTicks == m_CachedAssetMetadata.Stat.LastWriteTicks;
            m_CachedAssetMetadata.LastCheckFrame = curFrame;
            m_CachedAssetMetadata.LastSourceGeneration = srcGen;
            if (!fileUnchanged) {
                m_CachedAssetMetadata.Path = path;
                m_CachedAssetMetadata.Stat = st;
                m_CachedAssetMetadata.HasStat = true;
                m_CachedAssetMetadata.Filename = st.Exists ? path.filename().string() : std::string{};
                std::string ext = st.Exists ? path.extension().string() : std::string{};
                std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                m_CachedAssetMetadata.ExtLower = ext;

                std::filesystem::path relPath = path;
                if (st.Exists) {
                    std::error_code relEc;
                    const auto candidate = std::filesystem::relative(path, FileSystem::GetAssetDirectory(), relEc);
                    if (!relEc && !candidate.empty()) {
                        relPath = candidate;
                    }
                }
                m_CachedAssetMetadata.RelativePath = relPath.string();

                const uint64_t fileSize = st.Exists ? st.Size : 0ull;
                if (fileSize < 1024ull) {
                    m_CachedAssetMetadata.SizeStr = std::to_string(fileSize) + " B";
                } else if (fileSize < 1024ull * 1024ull) {
                    m_CachedAssetMetadata.SizeStr = std::to_string(fileSize / 1024ull) + " KB";
                } else {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "%.2f MB", (double)fileSize / (1024.0 * 1024.0));
                    m_CachedAssetMetadata.SizeStr = buf;
                }

                const AssetKind dslKind = (st.Exists && ext == ".kiteasset")
                    ? AssetDSL::PeekAssetKindFromFile(PathToUtf8(path))
                    : AssetKind::Unknown;
                m_CachedAssetMetadata.DslKind = dslKind;
                m_CachedAssetMetadata.IsMaterialGraph = (dslKind == AssetKind::Material) &&
                    (MaterialGraphSession::InspectMaterialAssetFile(path) == MaterialAssetFormat::Graph);
            }
        }

        if (!m_CachedAssetMetadata.Stat.Exists) {
            ImGui::Spacing();
            ImGui::TextDisabled("Selected asset no longer exists.");
            return;
        }

        const std::string& filenameStr = m_CachedAssetMetadata.Filename;
        const std::string& ext = m_CachedAssetMetadata.ExtLower;
        const std::string& sizeStr = m_CachedAssetMetadata.SizeStr;
        const AssetKind dslKind = m_CachedAssetMetadata.DslKind;
        bool isPrefab = (dslKind == AssetKind::Prefab);
        bool isMaterial = (dslKind == AssetKind::Material || dslKind == AssetKind::MaterialInstance || dslKind == AssetKind::MaterialFunction);
        bool isMaterialGraph = m_CachedAssetMetadata.IsMaterialGraph;
        bool isMaterialInstance = (dslKind == AssetKind::MaterialInstance);
        bool isMaterialFunction = (dslKind == AssetKind::MaterialFunction);
        bool isAnimationAsset = (dslKind == AssetKind::Skeleton || dslKind == AssetKind::SkeletalMesh ||
                                 dslKind == AssetKind::AnimationClip || dslKind == AssetKind::AnimatorController ||
                                 dslKind == AssetKind::AnimationRetargetProfile || dslKind == AssetKind::PoseSearchDatabase);
        bool isVFXAsset = (dslKind == AssetKind::ParticleEmitter);
        bool isVectorFieldAsset = (dslKind == AssetKind::VectorField || ext == ".fga");
        bool isMesh = (dslKind == AssetKind::Mesh || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx");
        bool isTexture = (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr");

        // Top Asset Header Card (UE5 Category Icon + Bold Name + Category Badge + File Info)
        const ImVec4 catCol = isAnimationAsset
            ? EditorTheme::CatAnimation
            : ((isVFXAsset || isVectorFieldAsset) ? EditorTheme::CatVFX
                          : (isPrefab ? EditorTheme::CatPrefab
                                      : EditorTheme::GetAssetCategoryColor(isMaterial ? "material" : (isMesh ? "mesh" : ext))));
        const char* badgeLabel = "ASSET";
        if (isPrefab) badgeLabel = "PREFAB";
        else if (isVFXAsset) badgeLabel = "VFX EFFECT";
        else if (isVectorFieldAsset) badgeLabel = "VECTOR FIELD";
        else if (isMaterialFunction) badgeLabel = "MAT FUNC";
        else if (isMaterialInstance) badgeLabel = "MAT INSTANCE";
        else if (isMaterialGraph) badgeLabel = "MAT GRAPH";
        else if (isMaterial) badgeLabel = "MATERIAL";
        else if (dslKind == AssetKind::Skeleton) badgeLabel = "SKELETON";
        else if (dslKind == AssetKind::SkeletalMesh) badgeLabel = "SKEL MESH";
        else if (dslKind == AssetKind::AnimationClip) badgeLabel = "ANIM CLIP";
        else if (dslKind == AssetKind::AnimatorController) badgeLabel = "ANIM CTRL";
        else if (dslKind == AssetKind::AnimationRetargetProfile) badgeLabel = "RETARGET";
        else if (dslKind == AssetKind::PoseSearchDatabase) badgeLabel = "POSE DB";
        else if (isMesh) badgeLabel = "3D MESH";
        else if (isTexture) badgeLabel = "TEXTURE";
        else if (ext == ".kitescene") badgeLabel = "SCENE";
        else if (dslKind == AssetKind::PhysicsMaterial) badgeLabel = "PHYSMAT";

        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::BgElevated);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
        ImGui::BeginChild("AssetHeaderCard", ImVec2(0.0f, 62.0f), true, ImGuiWindowFlags_NoScrollbar);
        {
            const ImVec2 iconPos = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(22.0f, 22.0f));
            EditorIconId assetIcon = EditorIconId::Entity;
            if (isPrefab) assetIcon = EditorIconId::Prefab;
            else if (isVFXAsset) assetIcon = EditorIconId::VFX;
            else if (isMaterial) assetIcon = EditorIconId::Material;
            else if (dslKind == AssetKind::Canvas) assetIcon = EditorIconId::UICanvas;
            else if (isAnimationAsset) assetIcon = EditorIconId::Animation;
            else if (isMesh) assetIcon = EditorIconId::Mesh;
            else if (isTexture) assetIcon = EditorIconId::Material;
            else if (ext == ".kitescene") assetIcon = EditorIconId::Globe;
            else if (ext == ".hlsl") assetIcon = EditorIconId::Sparkles;
            else if (ext == ".wav" || ext == ".mp3" || ext == ".ogg") assetIcon = EditorIconId::Audio;
            else if (ext == ".hpp" || ext == ".h" || ext == ".cpp" || ext == ".lua") assetIcon = EditorIconId::Script;
            else if (dslKind == AssetKind::PhysicsMaterial) assetIcon = EditorIconId::SphereCollider;
            EditorIconAtlas::Get().Draw(ImGui::GetWindowDrawList(), iconPos, 20.0f, assetIcon,
                                        EditorTheme::ToU32(GetEditorIconSemanticColor(assetIcon)));

            ImGui::SameLine(0.0f, 8.0f);
            ImFont* bold = ImGuiLayer::GetBoldFont();
            if (bold) ImGui::PushFont(bold);
            ImGui::TextUnformatted(filenameStr.c_str());
            if (bold) ImGui::PopFont();

            ImGui::SameLine(0.0f, 8.0f);
            EditorWidgets::CategoryBadge(badgeLabel, catCol, false);

            ImGui::TextColored(EditorTheme::TextMuted, "%s  |  %s", m_CachedAssetMetadata.RelativePath.c_str(), sizeStr.c_str());
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::Spacing();

        // 1. Material Asset: Render 3D preview sphere turntable + interactive PBR controls
        if (isMaterial) {
            if (m_AssetPreviewPanel) {
                if (m_AssetPreviewPanel->GetCurrentAsset() != path) {
                    m_AssetPreviewPanel->SetAsset(path);
                }
                if (m_AssetPreviewPanel->HasAsset()) {
                    m_AssetPreviewPanel->RenderPreviewViewport();
                    ImGui::Spacing();
                }
            }
            DrawMaterialAssetProperties(path);
            return;
        }

        // 2. 2D Texture Asset: Render image preview with resolution metadata
        if (isTexture) {
            LoadTexturePreview(path);
            if (m_LoadedTextureWidth > 0 && m_LoadedTextureHeight > 0) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.11f, 0.14f, 1.0f));
                ImGui::BeginChild("TexturePreviewViewport", ImVec2(0.0f, 220.0f), true);
                {
                    float availW = ImGui::GetContentRegionAvail().x;
                    float availH = 200.0f;
                    float texW = (float)m_LoadedTextureWidth;
                    float texH = (float)m_LoadedTextureHeight;
                    float scale = std::min(availW / texW, availH / texH);
                    float dispW = texW * scale;
                    float dispH = texH * scale;

                    float padX = (availW - dispW) * 0.5f;
                    float padY = (availH - dispH) * 0.5f;
                    if (padX > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
                    if (padY > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + padY);

                    ImVec2 uv0 = (m_RHITexturePreview != nullptr) ? ImVec2(0.0f, 0.0f) : ImVec2(0.0f, 1.0f);
                    ImVec2 uv1 = (m_RHITexturePreview != nullptr) ? ImVec2(1.0f, 1.0f) : ImVec2(1.0f, 0.0f);

                    const auto imageID = m_RHITexturePreview ? m_TexturePreviewLease.GetID() : m_TexturePreviewImGuiID;
                    if (imageID != 0) {
                        ImGui::Image((ImTextureID)(intptr_t)imageID, ImVec2(dispW, dispH), uv0, uv1);
                    } else {
                        ImGui::TextDisabled("Preview unavailable");
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (ImGui::CollapsingHeader("Texture Metadata", ImGuiTreeNodeFlags_DefaultOpen)) {
                    ImGui::Columns(2, "TexMetaCols", false);
                    ImGui::SetColumnWidth(0, 120.0f);

                    ImGui::TextDisabled("Dimensions:");
                    ImGui::NextColumn();
                    ImGui::Text("%u x %u px", m_LoadedTextureWidth, m_LoadedTextureHeight);
                    ImGui::NextColumn();

                    ImGui::TextDisabled("Aspect Ratio:");
                    ImGui::NextColumn();
                    ImGui::Text("%.2f:1", (float)m_LoadedTextureWidth / (float)std::max(1u, m_LoadedTextureHeight));
                    ImGui::NextColumn();

                    ImGui::TextDisabled("Channels:");
                    ImGui::NextColumn();
                    std::string chanStr = (m_LoadedTextureChannels == 4) ? "RGBA (4)" : ((m_LoadedTextureChannels == 3) ? "RGB (3)" : std::to_string(m_LoadedTextureChannels));
                    ImGui::Text("%s", chanStr.c_str());
                    ImGui::NextColumn();

                    ImGui::TextDisabled("Renderer ID:");
                    ImGui::NextColumn();
                    if (m_TexturePreviewImGuiID != 0) {
                        ImGui::Text("0x%llX", (unsigned long long)m_TexturePreviewImGuiID);
                    } else {
                        ImGui::TextDisabled("0");
                    }
                    ImGui::NextColumn();

                    ImGui::Columns(1);
                }
            }
            return;
        }

        // 3. Physics Material: Interactive surface controls (.kiteasset AssetKind::PhysicsMaterial)
        if (dslKind == AssetKind::PhysicsMaterial) {
            PhysicsMaterial physMat;
            if (PhysicsMaterial::Load(path, physMat)) {
                bool changed = false;
                if (ImGui::CollapsingHeader("Physics Surface Properties", ImGuiTreeNodeFlags_DefaultOpen)) {
                    if (ImGui::SliderFloat("Friction (Grip)", &physMat.Friction, 0.0f, 2.0f, "%.2f")) changed = true;
                    if (ImGui::SliderFloat("Restitution (Bounciness)", &physMat.Restitution, 0.0f, 1.0f, "%.2f")) changed = true;
                    if (ImGui::DragFloat("Density (kg/m3)", &physMat.Density, 10.0f, 1.0f, 50000.0f, "%.1f")) changed = true;
                    char tagBuf[128] = {};
                    std::snprintf(tagBuf, sizeof(tagBuf), "%s", physMat.SurfaceTag.c_str());
                    if (ImGui::InputText("Surface Tag", tagBuf, sizeof(tagBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                        physMat.SurfaceTag = tagBuf[0] ? std::string(tagBuf) : std::string("Default");
                        changed = true;
                    }
                    const char* combineNames[] = { "Average", "Min", "Max", "Multiply" };
                    int fc = static_cast<int>(physMat.FrictionCombine);
                    if (ImGui::Combo("Friction Combine", &fc, combineNames, IM_ARRAYSIZE(combineNames))) {
                        physMat.FrictionCombine = static_cast<PhysicsCombineMode>(fc);
                        changed = true;
                    }
                    int rc = static_cast<int>(physMat.RestitutionCombine);
                    if (ImGui::Combo("Restitution Combine", &rc, combineNames, IM_ARRAYSIZE(combineNames))) {
                        physMat.RestitutionCombine = static_cast<PhysicsCombineMode>(rc);
                        changed = true;
                    }
                }
                if (changed) {
                    PhysicsMaterial::Save(path, physMat);
                }
            }
            return;
        }

        if (isVFXAsset) {
            const std::string pathStr = PathToUtf8(path);
            if (ImGui::CollapsingHeader("VFX Effect Summary", ImGuiTreeNodeFlags_DefaultOpen)) {
                ParticleEffectDefinition def;
                uint64_t identityUUID = 0;
                std::vector<VFXDiagnostic> diags;
                if (VFXAssetCodec::LoadFromFile(pathStr, def, &identityUUID, &diags, false)) {
                    ImGui::Text("Name: %s  (Schema v%u)", def.Name.c_str(), def.SchemaVersion);
                    ImGui::Text("Identity UUID: %llu", static_cast<unsigned long long>(identityUUID));
                    ImGui::Text("Mode: %s  |  Duration: %.2fs  |  %s",
                        def.AuthoringMode == VFXAuthoringMode::VisualGraph ? "VisualGraph" : "ModuleStack",
                        def.Duration,
                        def.Looping ? "Looping" : "OneShot");
                    ImGui::Text("Emitters: %zu  |  Exposed Params: %zu  |  Event Links: %zu",
                        def.Emitters.size(), def.ExposedParameters.size(), def.EventLinks.size());
                    const auto deps = VFXAssetCodec::EnumerateVFXDependencies(def);
                    size_t runtimeDeps = 0, editorDeps = 0;
                    for (const auto& dep : deps) {
                        if (dep.Role == VFXDependencyRole::RequiredForRuntime) ++runtimeDeps;
                        else ++editorDeps;
                    }
                    ImGui::Text("Dependencies: %zu Runtime / %zu EditorOnly", runtimeDeps, editorDeps);
                    auto routeStr = [](VFXExecutionRoute r) -> const char* {
                        switch (r) {
                            case VFXExecutionRoute::Auto: return "Auto";
                            case VFXExecutionRoute::CPU:  return "CPU";
                            case VFXExecutionRoute::GPU:  return "GPU";
                        }
                        return "CPU";
                    };
                    auto outStr = [](VFXOutputKind k) -> const char* {
                        switch (k) {
                            case VFXOutputKind::Billboard: return "Billboard";
                            case VFXOutputKind::Ribbon:    return "Ribbon";
                            case VFXOutputKind::Mesh:      return "Mesh";
                        }
                        return "Billboard";
                    };
                    for (const auto& em : def.Emitters) {
                        ImGui::BulletText("%s [%s | %s]", em.Name.c_str(), routeStr(em.RequestedRoute), outStr(em.OutputKind));
                    }
                } else {
                    for (const auto& diag : diags) {
                        ImGui::TextColored(EditorTheme::StopRed, "%s", diag.Message.c_str());
                    }
                    if (diags.empty()) {
                        ImGui::TextColored(EditorTheme::StopRed, "Failed to load VFX asset.");
                    }
                }
            }
            if (m_OnOpenVFXAssetCallback) {
                ImGui::Spacing();
                if (EditorWidgets::AccentButton(KITE_ICON_SPARKLES "  Open in VFX Studio", EditorTheme::CatVFX,
                                                ImVec2(ImGui::GetContentRegionAvail().x, 28.0f))) {
                    m_OnOpenVFXAssetCallback(path);
                }
            }
            return;
        }

        if (isAnimationAsset) {
            const std::string pathStr = PathToUtf8(path);
            if (ImGui::CollapsingHeader("Animation Asset Summary", ImGuiTreeNodeFlags_DefaultOpen)) {
                if (dslKind == AssetKind::Skeleton) {
                    SkeletonDefinition def;
                    std::string err;
                    if (AnimationAssetCodec::LoadSkeleton(pathStr, def, &err)) {
                        ImGui::Text("Name: %s", def.Name.c_str());
                        ImGui::Text("Joints: %zu / %zu", def.Bones.size(), Skeleton::MaxSupportedJoints);
                        ImGui::TextDisabled("Signature: %s", def.CompatibilitySignature.c_str());
                    } else {
                        ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
                    }
                } else if (dslKind == AssetKind::SkeletalMesh) {
                    SkeletalMeshDefinition def;
                    std::string err;
                    if (AnimationAssetCodec::LoadSkeletalMesh(pathStr, def, &err)) {
                        ImGui::Text("Name: %s", def.Name.c_str());
                        ImGui::Text("Skeleton: %s", def.SkeletonRef.c_str());
                        ImGui::Text("Geometry: %s", def.GeometryRef.c_str());
                        ImGui::Text("Material Slots: %zu", def.MaterialSlots.size());
                        if (!def.SourceImportPath.empty()) {
                            ImGui::TextDisabled("Source (EditorOnly): %s", def.SourceImportPath.c_str());
                        }
                    } else {
                        ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
                    }
                } else if (dslKind == AssetKind::AnimationClip) {
                    AnimationClipDefinition def;
                    std::string err;
                    if (AnimationAssetCodec::LoadAnimationClip(pathStr, def, &err)) {
                        ImGui::Text("Name: %s", def.Name.c_str());
                        ImGui::Text("Duration: %.3f s  |  FPS: %.1f", def.Duration, def.FrameRate);
                        ImGui::Text("Channels: %zu  |  Float Curves: %zu", def.Channels.size(), def.Curves.size());
                        ImGui::Text("Events: %zu  |  SyncMarkers: %zu", def.Events.size(), def.SyncMarkers.size());
                        ImGui::TextDisabled("Skeleton: %s", def.SkeletonRef.c_str());
                    } else {
                        ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
                    }
                } else if (dslKind == AssetKind::AnimatorController) {
                    AnimatorControllerDefinition def;
                    std::string err;
                    if (AnimationAssetCodec::LoadAnimatorController(pathStr, def, &err)) {
                        ImGui::Text("Name: %s", def.Name.c_str());
                        ImGui::Text("States: %zu  |  Transitions: %zu", def.States.size(), def.Transitions.size());
                        ImGui::Text("Parameters: %zu  |  Layers: %zu  |  Actions: %zu",
                                    def.Parameters.size(), def.Layers.size(), def.Actions.size());
                        ImGui::TextDisabled("Skeleton: %s", def.SkeletonRef.c_str());
                    } else {
                        ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
                    }
                } else if (dslKind == AssetKind::AnimationRetargetProfile) {
                    AnimationRetargetProfileDefinition def;
                    std::string err;
                    if (AnimationAssetCodec::LoadRetargetProfile(pathStr, def, &err)) {
                        ImGui::Text("Name: %s", def.Name.c_str());
                        ImGui::Text("Mappings: %zu (EditorOnly Asset)", def.JointMappings.size());
                        ImGui::TextDisabled("Source Rig: %s", def.SourceSkeletonRef.c_str());
                        ImGui::TextDisabled("Target Rig: %s", def.TargetSkeletonRef.c_str());
                    } else {
                        ImGui::TextColored(EditorTheme::StopRed, "%s", err.c_str());
                    }
                }
            }
            if (m_OnOpenAnimationStudioCallback) {
                ImGui::Spacing();
                if (EditorWidgets::AccentButton(KITE_ICON_FILM "  Open in Animation Studio", EditorTheme::CatAnimation,
                                                ImVec2(ImGui::GetContentRegionAvail().x, 28.0f))) {
                    m_OnOpenAnimationStudioCallback(path);
                }
            }
            return;
        }

        // 4. Embedded Interactive 3D Asset Preview Viewport (Mesh & Prefab)
        if (m_AssetPreviewPanel && (isPrefab || isMesh)) {
            if (m_AssetPreviewPanel->GetCurrentAsset() != path) {
                m_AssetPreviewPanel->SetAsset(path);
            }
            if (m_AssetPreviewPanel->HasAsset()) {
                m_AssetPreviewPanel->RenderPreviewViewport();
                ImGui::Spacing();
            }
        }

        ImGui::Separator();
        ImGui::Spacing();

        if (isPrefab && m_AssetPreviewPanel && m_AssetPreviewPanel->HasAsset() && m_AssetPreviewPanel->IsPrefab()) {
            const auto& prefabDoc = m_AssetPreviewPanel->GetPrefabDocument();

            size_t totalParts = 0;
            float totalMass = 0.0f;

            std::function<void(const PrefabNode&)> countRecursive = [&](const PrefabNode& node) {
                totalParts++;
                if (const auto* massProp = node.FindProperty("RigidBody3D", "Mass")) {
                    totalMass += massProp->AsFloat(0.0f);
                }
                for (const auto& child : node.Children) {
                    countRecursive(child);
                }
            };
            countRecursive(prefabDoc.RootNode);

            if (ImGui::CollapsingHeader("Prefab Specifications", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::Columns(2, "PrefabSpecsColumns", false);
                ImGui::SetColumnWidth(0, 130.0f);

                ImGui::TextDisabled("Prefab Name:");
                ImGui::NextColumn();
                ImGui::Text("%s", prefabDoc.Name.empty() ? filenameStr.c_str() : prefabDoc.Name.c_str());
                ImGui::NextColumn();

                ImGui::TextDisabled("Root Node:");
                ImGui::NextColumn();
                ImGui::Text("%s", prefabDoc.RootNode.Tag.c_str());
                ImGui::NextColumn();

                ImGui::TextDisabled("Total Nodes:");
                ImGui::NextColumn();
                ImGui::Text("%zu nodes", totalParts);
                ImGui::NextColumn();

                ImGui::TextDisabled("Total Mass:");
                ImGui::NextColumn();
                ImGui::Text("%.1f kg", totalMass);
                ImGui::NextColumn();

                ImGui::TextDisabled("Status:");
                ImGui::NextColumn();
                ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.55f, 1.0f), "Valid Prefab");
                ImGui::NextColumn();

                ImGui::Columns(1);
            }

            ImGui::Spacing();

            if (ImGui::CollapsingHeader("Node Structure Hierarchy", ImGuiTreeNodeFlags_DefaultOpen)) {
                std::function<void(const PrefabNode&, int)> drawPartTree = [&](const PrefabNode& node, int depth) {
                    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
                    if (node.Children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
                    else flags |= ImGuiTreeNodeFlags_DefaultOpen;

                    ImGui::PushID(&node);
                    bool opened = ImGui::TreeNodeEx("PartNode", flags, "%s", node.Tag.c_str());
                    if (opened) {
                        if (const auto* massProp = node.FindProperty("RigidBody3D", "Mass")) {
                            ImGui::SameLine();
                            ImGui::TextDisabled("(%.1fkg)", massProp->AsFloat(0.0f));
                        }
                        if (const auto* meshProp = node.FindProperty("MeshInstance3D", "AssetPath");
                            meshProp && !meshProp->AsString().empty()) {
                            ImGui::SameLine();
                            ImGui::TextDisabled("[%s]", meshProp->AsString().c_str());
                        }
                        for (const auto& child : node.Children) {
                            drawPartTree(child, depth + 1);
                        }
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                };
                drawPartTree(prefabDoc.RootNode, 0);
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Quick Actions
            float availW = ImGui::GetContentRegionAvail().x;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.55f, 0.30f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.68f, 0.38f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.10f, 0.45f, 0.22f, 1.0f));
            if (ImGui::Button("+ Spawn into Active Scene", ImVec2(availW, 30.0f))) {
                if (m_OnSpawnAssetCallback) {
                    m_OnSpawnAssetCallback(path);
                } else if (m_Scene) {
                    SceneSerializerContext ctx;
                    auto ent = m_Scene->InstantiatePrefab(path, m_PhysicsScene, glm::vec3(0.0f, 0.0f, 0.0f), &ctx);
                    if (ent) m_SelectedEntity = ent;
                }
            }
            ImGui::PopStyleColor(3);

            ImGui::Spacing();
            if (ImGui::Button("Open in Prefab Studio", ImVec2(availW, 26.0f))) {
                if (m_OnOpenPrefabStudioCallback) {
                    m_OnOpenPrefabStudioCallback(path);
                }
            }
            if (ImGui::Button("Create Prefab Variant", ImVec2(availW, 26.0f))) {
                std::filesystem::path varPath = path.parent_path() / (PathToUtf8(path.stem()) + "_Variant.kiteasset");
                int counter = 1;
                while (FileSystem::Exists(varPath)) {
                    varPath = path.parent_path() / (PathToUtf8(path.stem()) + "_Variant_" + std::to_string(counter++) + ".kiteasset");
                }
                PrefabDocument variantDoc = PrefabComposer::CreateVariantDocument(path, PathToUtf8(varPath.stem()));
                if (variantDoc.IsValid && PrefabSerializer::SavePrefabDocument(varPath, variantDoc)) {
                    if (!AssetManager::GetAssetDirectory().empty()) {
                        AssetManager::GetOrCreateMetadata(varPath);
                    }
                    if (m_OnOpenPrefabStudioCallback) {
                        m_OnOpenPrefabStudioCallback(varPath);
                    }
                }
            }
        } else if (isMesh && m_AssetPreviewPanel && m_AssetPreviewPanel->HasAsset()) {
            const auto& pkg = m_AssetPreviewPanel->GetPackageData();
            size_t totalVertices = m_AssetPreviewPanel->GetTotalVertices();
            size_t totalTriangles = m_AssetPreviewPanel->GetTotalTriangles();
            glm::vec3 boundsSize = m_AssetPreviewPanel->GetBoundsSize();

            if (ImGui::CollapsingHeader("Mesh Geometry & Bounds", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::Columns(2, "MeshGeomColumns", false);
                ImGui::SetColumnWidth(0, 130.0f);

                ImGui::TextDisabled("Format:");
                ImGui::NextColumn();
                ImGui::Text("%s", pkg.IsPackage ? "Multi-Part Package" : "Single Mesh Asset");
                ImGui::NextColumn();

                ImGui::TextDisabled("Submeshes:");
                ImGui::NextColumn();
                ImGui::Text("%zu submesh%s", pkg.Parts.size(), pkg.Parts.size() == 1 ? "" : "es");
                ImGui::NextColumn();

                ImGui::TextDisabled("Vertices:");
                ImGui::NextColumn();
                ImGui::Text("%zu", totalVertices);
                ImGui::NextColumn();

                ImGui::TextDisabled("Triangles:");
                ImGui::NextColumn();
                ImGui::Text("%zu", totalTriangles);
                ImGui::NextColumn();

                ImGui::TextDisabled("Bounding Size:");
                ImGui::NextColumn();
                ImGui::Text("%.2fm x %.2fm x %.2fm", boundsSize.x, boundsSize.y, boundsSize.z);
                ImGui::NextColumn();

                ImGui::Columns(1);
            }

            if (!pkg.Parts.empty()) {
                ImGui::Spacing();
                if (ImGui::CollapsingHeader("Submesh Breakdown", ImGuiTreeNodeFlags_DefaultOpen)) {
                    for (size_t i = 0; i < pkg.Parts.size(); ++i) {
                        const auto& part = pkg.Parts[i];
                        ImGui::BulletText("%s (%zu verts, %zu tris)", part.Name.c_str(),
                            part.LoadedMesh.SourceData.Vertices.size(),
                            part.LoadedMesh.SourceData.Indices.size() / 3);
                    }
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            float availW = ImGui::GetContentRegionAvail().x;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.78f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.58f, 0.90f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12f, 0.40f, 0.68f, 1.0f));
            if (ImGui::Button("+ Spawn into Active Scene", ImVec2(availW, 30.0f))) {
                if (m_OnSpawnAssetCallback) {
                    m_OnSpawnAssetCallback(path);
                }
            }
            ImGui::PopStyleColor(3);
        } else if (isPrefab || isMesh) {
            ImGui::TextDisabled("Loading 3D asset metadata...");
        } else {
            ImGui::TextDisabled("File Type: %s", ext.c_str());
            ImGui::TextDisabled("File Size: %s", sizeStr.c_str());
            ImGui::Spacing();
            ImGui::TextWrapped("Click any entity in Scene Hierarchy to inspect its components.");
        }
    }

    namespace {
        std::string FormatGraphParameterDefault(const MaterialValue& val) {
            char buf[96]{};
            switch (val.Type) {
                case MaterialValueType::Float:
                    snprintf(buf, sizeof(buf), "%.3f", val.Components.empty() ? 0.0f : val.Components[0]);
                    return buf;
                case MaterialValueType::Float2:
                    snprintf(buf, sizeof(buf), "(%.3f, %.3f)",
                             val.Components.size() > 0 ? val.Components[0] : 0.0f,
                             val.Components.size() > 1 ? val.Components[1] : 0.0f);
                    return buf;
                case MaterialValueType::Float3:
                    snprintf(buf, sizeof(buf), "(%.3f, %.3f, %.3f)",
                             val.Components.size() > 0 ? val.Components[0] : 0.0f,
                             val.Components.size() > 1 ? val.Components[1] : 0.0f,
                             val.Components.size() > 2 ? val.Components[2] : 0.0f);
                    return buf;
                case MaterialValueType::Float4:
                    snprintf(buf, sizeof(buf), "(%.3f, %.3f, %.3f, %.3f)",
                             val.Components.size() > 0 ? val.Components[0] : 0.0f,
                             val.Components.size() > 1 ? val.Components[1] : 0.0f,
                             val.Components.size() > 2 ? val.Components[2] : 0.0f,
                             val.Components.size() > 3 ? val.Components[3] : 0.0f);
                    return buf;
            }
            return {};
        }

        const char* GraphValueTypeLabel(MaterialValueType type) {
            switch (type) {
                case MaterialValueType::Float:  return "Float";
                case MaterialValueType::Float2: return "Float2";
                case MaterialValueType::Float3: return "Float3";
                case MaterialValueType::Float4: return "Float4";
            }
            return "Float";
        }

        std::string ResolveStoredMaterialPath(const std::filesystem::path& resolvedPath, UUID handle) {
            if (handle != 0) {
                const auto rel = AssetManager::GetRelativeAssetPath(handle);
                if (!rel.empty()) return rel.generic_string();
            }
            return PathToUtf8(resolvedPath.lexically_normal());
        }

        void PopulateGraphComponentMetadata(MaterialComponent& mat,
                                              const MaterialGraphDocument& doc,
                                              UUID handle,
                                              const std::string& storedPath) {
            mat.SetMaterialGraphAsset(handle, storedPath);
            mat.SurfaceType = StringToSurfaceType(doc.SurfaceType);
            mat.CullMode = StringToCullMode(doc.CullMode);
            mat.DepthWrite = doc.DepthWrite;
            mat.RenderQueue = (mat.SurfaceType == SurfaceType::Transparent) ? 3000
                : (mat.SurfaceType == SurfaceType::Additive) ? 3100
                : (mat.SurfaceType == SurfaceType::Cutout) ? 2450 : 2000;
            mat.SyncToRHI();
        }
    } // namespace

    bool SceneHierarchyPanel::SaveMaterialAsset(const std::filesystem::path& path, const MaterialComponent& mat) {
        const auto resolved = FileSystem::ResolveAssetPath(path);
        if (mat.UseMaterialGraph || MaterialGraphSession::InspectMaterialAssetFile(resolved) == MaterialAssetFormat::Graph) {
            return false;
        }
        auto m = std::make_shared<Material>(PathToUtf8(path.stem()));
        // Save through the same complete mapping used by entity materials.
        MaterialComponent snapshot = mat;
        snapshot.MaterialAsset = m;
        snapshot.SyncToAsset();
        return m->Save(path);
    }

    bool SceneHierarchyPanel::LoadMaterialAsset(const std::filesystem::path& path, MaterialComponent& mat) {
        const auto resolved = FileSystem::ResolveAssetPath(path);
        if (MaterialGraphSession::InspectMaterialAssetFile(resolved) == MaterialAssetFormat::Graph) {
            MaterialGraphDocument doc;
            if (!MaterialGraph::Load(resolved, doc)) return false;
            UUID handle = doc.Identity ? UUID(doc.Identity) : AssetManager::GetAssetUUID(resolved);
            PopulateGraphComponentMetadata(mat, doc, handle, ResolveStoredMaterialPath(resolved, handle));
            return true;
        }
        auto m = std::make_shared<Material>(PathToUtf8(path.stem()));
        if (!m->Load(path)) return false;
        mat.SetAsset(0, m);
        return true;
    }

    bool SceneHierarchyPanel::ApplyMaterialAssetToComponent(const std::filesystem::path& path,
                                                            MaterialComponent& mat,
                                                            std::string* outError) {
        if (outError) outError->clear();
        const auto resolved = FileSystem::ResolveAssetPath(path);
        const MaterialAssetFormat format = MaterialGraphSession::InspectMaterialAssetFile(resolved);
        if (format == MaterialAssetFormat::Graph) {
            MaterialGraphDocument doc;
            MaterialGraphDiagnostic diag;
            if (!MaterialGraph::Load(resolved, doc, &diag)) {
                if (outError) *outError = diag.Code + ": " + diag.Message;
                return false;
            }
            UUID handle = AssetManager::GetAssetUUID(resolved);
            if (handle == 0 && doc.Identity != 0) handle = UUID(doc.Identity);
            PopulateGraphComponentMetadata(mat, doc, handle, ResolveStoredMaterialPath(resolved, handle));
            return true;
        }
        if (format == MaterialAssetFormat::Instance) {
            ResolvedMaterialInstance resolvedInst;
            MaterialGraphDiagnostic diag;
            if (!MaterialInstanceResolver::ResolveFromPath(resolved, resolvedInst, &diag)) {
                if (outError) *outError = diag.Code + ": " + diag.Message;
                return false;
            }
            UUID handle = AssetManager::GetAssetUUID(resolved);
            PopulateGraphComponentMetadata(mat, resolvedInst.EffectiveMasterGraph, handle,
                                           ResolveStoredMaterialPath(resolved, handle));
            return true;
        }
        auto asset = MaterialCache::GetMaterial(resolved);
        if (!asset) {
            auto direct = std::make_shared<Material>(PathToUtf8(resolved.stem()));
            if (direct->Load(resolved)) {
                asset = std::move(direct);
            }
        }
        if (!asset) {
            if (outError) *outError = "Failed to load flat material asset: " + PathToUtf8(resolved);
            return false;
        }
        UUID handle = AssetManager::GetAssetUUID(resolved);
        if (handle == 0) handle = asset->GetHandle();
        mat.SetAsset(handle, asset);
        mat.AssetPath = ResolveStoredMaterialPath(resolved, handle);
        return true;
    }

    void SceneHierarchyPanel::DrawMaterialAssetProperties(const std::filesystem::path& path) {
        if (m_LoadedMaterialPath != path) {
            m_ActiveMaterialAsset = MaterialComponent();
            m_ActiveMaterialGraphAsset = MaterialGraphDocument();
            m_ActiveMaterialInstanceAsset = MaterialInstanceDocument();
            m_ActiveResolvedMaterialInstance = ResolvedMaterialInstance();
            m_MaterialGraphError.clear();
            m_LoadedMaterialFormat = MaterialGraphSession::InspectMaterialAssetFile(path);
            if (m_LoadedMaterialFormat == MaterialAssetFormat::Graph) {
                MaterialGraphDiagnostic diag;
                if (MaterialGraph::Load(path, m_ActiveMaterialGraphAsset, &diag)) {
                    UUID handle = m_ActiveMaterialGraphAsset.Identity
                        ? UUID(m_ActiveMaterialGraphAsset.Identity)
                        : AssetManager::GetAssetUUID(path);
                    PopulateGraphComponentMetadata(m_ActiveMaterialAsset, m_ActiveMaterialGraphAsset, handle,
                                                   ResolveStoredMaterialPath(FileSystem::ResolveAssetPath(path), handle));
                    m_MaterialAssetLoaded = true;
                } else {
                    m_MaterialAssetLoaded = false;
                    m_MaterialGraphError = diag.Code.empty() ? "Failed to load Material Graph asset." : (diag.Code + ": " + diag.Message);
                }
            } else if (m_LoadedMaterialFormat == MaterialAssetFormat::Instance) {
                MaterialGraphDiagnostic diag;
                if (MaterialInstanceCodec::Load(path, m_ActiveMaterialInstanceAsset, &diag) &&
                    MaterialInstanceResolver::ResolveFromPath(path, m_ActiveResolvedMaterialInstance, &diag)) {
                    UUID handle = m_ActiveMaterialInstanceAsset.Identity
                        ? UUID(m_ActiveMaterialInstanceAsset.Identity)
                        : AssetManager::GetAssetUUID(path);
                    PopulateGraphComponentMetadata(m_ActiveMaterialAsset, m_ActiveResolvedMaterialInstance.EffectiveMasterGraph,
                                                   handle, ResolveStoredMaterialPath(FileSystem::ResolveAssetPath(path), handle));
                    m_MaterialAssetLoaded = true;
                } else {
                    m_MaterialAssetLoaded = false;
                    m_MaterialGraphError = diag.Code.empty() ? "Failed to resolve Material Instance asset." : (diag.Code + ": " + diag.Message);
                }
            } else {
                m_MaterialAssetLoaded = LoadMaterialAsset(path, m_ActiveMaterialAsset);
            }
            m_LoadedMaterialPath = path;
            // The renderer publishes reflected schema and diagnostics into this
            // material instance. Share it from the first frame, before any edit.
            if (m_MaterialAssetLoaded && m_AssetPreviewPanel) m_AssetPreviewPanel->UpdateMaterialPreview(m_ActiveMaterialAsset);
        }
        if (!m_MaterialAssetLoaded) {
            if ((m_LoadedMaterialFormat == MaterialAssetFormat::Graph || m_LoadedMaterialFormat == MaterialAssetFormat::Instance) &&
                !m_MaterialGraphError.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.35f, 1.0f), "%s", m_MaterialGraphError.c_str());
            } else {
                ImGui::TextWrapped("This material format cannot be edited here yet, or the file could not be read.");
            }
            if (ImGui::Button("Retry Loading Material")) {
                m_LoadedMaterialPath.clear();
                m_CachedAssetMetadata.HasStat = false;
            }
            return;
        }

        if (m_LoadedMaterialFormat == MaterialAssetFormat::Instance) {
            float availW = ImGui::GetContentRegionAvail().x;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.48f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.68f, 0.58f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.11f, 0.44f, 0.38f, 1.0f));
            if (ImGui::Button(KITE_ICON_PALETTE "  Open in Material Instance Editor", ImVec2(availW, 28.0f))) {
                if (m_OnOpenMaterialInstanceCallback) {
                    m_OnOpenMaterialInstanceCallback(path);
                }
            }
            ImGui::PopStyleColor(3);
            ImGui::Spacing();
            if (ImGui::CollapsingHeader("Material Instance Summary", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("Name: %s", m_ActiveMaterialInstanceAsset.Name.c_str());
                ImGui::TextDisabled("Root Master: %s", m_ActiveResolvedMaterialInstance.RootMasterPath.c_str());
                ImGui::Text("Scalar overrides: %zu | Texture overrides: %zu | Switch overrides: %zu",
                            m_ActiveResolvedMaterialInstance.EffectiveScalarOverrides.size(),
                            m_ActiveResolvedMaterialInstance.EffectiveTextureOverrides.size(),
                            m_ActiveResolvedMaterialInstance.EffectiveStaticSwitchOverrides.size());
            }
            if (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity)) {
                ImGui::Spacing();
                if (ImGui::Button("Apply to Selected Entity", ImVec2(availW, 26.0f))) {
                    auto& mc = m_SelectedEntity.HasComponent<MaterialComponent>()
                        ? m_SelectedEntity.GetComponent<MaterialComponent>()
                        : m_SelectedEntity.AddComponent<MaterialComponent>();
                    ApplyMaterialAssetToComponent(path, mc);
                }
            }
            return;
        }

        if (m_LoadedMaterialFormat == MaterialAssetFormat::Graph) {
            float availW = ImGui::GetContentRegionAvail().x;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.48f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.68f, 0.58f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.11f, 0.44f, 0.38f, 1.0f));
            if (ImGui::Button(KITE_ICON_PALETTE "  Open in Material Studio Tab", ImVec2(availW, 28.0f))) {
                if (m_OnOpenMaterialGraphCallback) {
                    m_OnOpenMaterialGraphCallback(path);
                }
            }
            ImGui::PopStyleColor(3);

            ImGui::Spacing();
            if (ImGui::CollapsingHeader("Graph Asset Summary", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::Columns(2, "MaterialGraphAssetSummaryCols", false);
                ImGui::SetColumnWidth(0, 120.0f);

                ImGui::TextDisabled("Name:"); ImGui::NextColumn();
                ImGui::TextUnformatted(m_ActiveMaterialGraphAsset.Name.empty() ? PathToUtf8(path.stem()).c_str()
                                                                               : m_ActiveMaterialGraphAsset.Name.c_str());
                ImGui::NextColumn();

                ImGui::TextDisabled("Identity:"); ImGui::NextColumn();
                ImGui::Text("%llu", (unsigned long long)m_ActiveMaterialGraphAsset.Identity); ImGui::NextColumn();

                ImGui::TextDisabled("Shading Model:"); ImGui::NextColumn();
                ImGui::TextUnformatted(m_ActiveMaterialGraphAsset.ShadingModel.c_str()); ImGui::NextColumn();

                ImGui::TextDisabled("Surface Type:"); ImGui::NextColumn();
                ImGui::TextUnformatted(m_ActiveMaterialGraphAsset.SurfaceType.c_str()); ImGui::NextColumn();

                ImGui::TextDisabled("Cull Mode:"); ImGui::NextColumn();
                ImGui::TextUnformatted(m_ActiveMaterialGraphAsset.CullMode.c_str()); ImGui::NextColumn();

                ImGui::TextDisabled("Depth Write:"); ImGui::NextColumn();
                ImGui::TextUnformatted(m_ActiveMaterialGraphAsset.DepthWrite ? "true" : "false"); ImGui::NextColumn();

                ImGui::TextDisabled("Graph Size:"); ImGui::NextColumn();
                ImGui::Text("%zu nodes, %zu wires", m_ActiveMaterialGraphAsset.Nodes.size(),
                            m_ActiveMaterialGraphAsset.Connections.size());
                ImGui::NextColumn();

                ImGui::Columns(1);
            }

            ImGui::Spacing();
            if (ImGui::CollapsingHeader("Exposed Parameters (Defaults)", ImGuiTreeNodeFlags_DefaultOpen)) {
                if (m_ActiveMaterialGraphAsset.Parameters.empty()) {
                    ImGui::TextDisabled("No exposed parameters defined on this Material Graph.");
                } else {
                    ImGui::Columns(3, "MaterialGraphDefaultParamsCols", true);
                    ImGui::TextDisabled("Parameter"); ImGui::NextColumn();
                    ImGui::TextDisabled("Type"); ImGui::NextColumn();
                    ImGui::TextDisabled("Default"); ImGui::NextColumn();
                    ImGui::Separator();
                    for (const auto& param : m_ActiveMaterialGraphAsset.Parameters) {
                        ImGui::TextUnformatted(param.Name.c_str()); ImGui::NextColumn();
                        ImGui::TextDisabled("%s", GraphValueTypeLabel(param.Default.Type)); ImGui::NextColumn();
                        ImGui::TextUnformatted(FormatGraphParameterDefault(param.Default).c_str()); ImGui::NextColumn();
                    }
                    ImGui::Columns(1);
                }
                ImGui::Spacing();
                ImGui::TextDisabled("Edit defaults in Material Graph Studio; override per entity in Entity Inspector.");
            }

            if (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity)) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                if (ImGui::Button("Apply to Selected Entity", ImVec2(availW, 26.0f))) {
                    auto& mc = m_SelectedEntity.HasComponent<MaterialComponent>()
                        ? m_SelectedEntity.GetComponent<MaterialComponent>()
                        : m_SelectedEntity.AddComponent<MaterialComponent>();
                    ApplyMaterialAssetToComponent(path, mc);
                }
            }
            return;
        }

        bool changed = false;

        if (ImGui::CollapsingHeader("Advanced (Legacy Custom HLSL)",
                                    m_ActiveMaterialAsset.UseCustomShader ? ImGuiTreeNodeFlags_DefaultOpen
                                                                          : ImGuiTreeNodeFlags_None)) {
            changed |= m_CustomShaderPicker.Draw("MaterialAssetShader", m_ActiveMaterialAsset,
                                                 path.stem().string(), m_OnOpenHLSLStudioCallback);
        }

        changed |= m_MaterialInspectorControls.Draw(
            m_ActiveMaterialAsset, m_HasActiveRenderSettings ? &m_ActiveRenderSettings : nullptr);

        if (changed) m_ActiveMaterialAsset.SyncToAsset();

        // Live 3D Preview Synchronization
        if (changed && m_AssetPreviewPanel) {
            m_AssetPreviewPanel->UpdateMaterialPreview(m_ActiveMaterialAsset);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        float availW = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.40f, 0.65f, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.50f, 0.80f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.16f, 0.35f, 0.58f, 1.0f));
        if (ImGui::Button("Save Material Asset", ImVec2(availW, 26.0f)) || changed) {
            if (SaveMaterialAsset(path, m_ActiveMaterialAsset)) {
                m_CachedAssetMetadata.HasStat = false;
                AssetThumbnailManager::Invalidate(path);
                MaterialCache::ReloadMaterial(path);
            }
        }
        ImGui::PopStyleColor(3);

        if (m_OnOpenFlatMaterialInStudioCallback) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.48f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.68f, 0.58f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.11f, 0.44f, 0.38f, 1.0f));
            if (ImGui::Button(KITE_ICON_PALETTE "  Open in Material Studio Tab (Convert to Graph)", ImVec2(availW, 26.0f))) {
                m_OnOpenFlatMaterialInStudioCallback(path, &m_ActiveMaterialAsset);
            }
            ImGui::PopStyleColor(3);
        }

        if (m_SelectedEntity && m_Scene && m_Scene->GetRegistry().valid((entt::entity)m_SelectedEntity)) {
            ImGui::Spacing();
            if (ImGui::Button("Apply to Selected Entity", ImVec2(availW, 24.0f))) {
                auto& mc = m_SelectedEntity.HasComponent<MaterialComponent>()
                    ? m_SelectedEntity.GetComponent<MaterialComponent>()
                    : m_SelectedEntity.AddComponent<MaterialComponent>();
                ApplyMaterialAssetToComponent(path, mc);
            }
        }
    }


}
