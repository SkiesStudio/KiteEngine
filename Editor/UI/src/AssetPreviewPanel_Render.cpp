#include "AssetPreviewPanelInternal.hpp"

#include <Kite/AssetDSL.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialPreviewEnvironment.hpp>
#include <Kite/MaterialFrameTrace.hpp>
#include <Kite/Path.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>

#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

#include "PreviewShadowView.hpp"

namespace Kite {
    using namespace AssetPreviewInternal;

    SceneRenderSettings AssetPreviewPanel::BuildEffectivePreviewSettings(bool isMaterial, bool wantsSSS) const {
        const bool wantsTess = isMaterial &&
                               MaterialPreviewEnvironment::ResolveEffectiveTessellation(m_LookDevConfig, &m_ActiveMaterial);
        const bool isTransparent = isMaterial &&
                                 (MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(m_ActiveMaterial) ||
                                  UsesRefractionPreview(m_ActiveMaterial));
        const SceneRenderSettings* matched = m_HasSceneRenderSettings ? &m_SceneRenderSettings : nullptr;
        auto settings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            m_LookDevConfig,
            isMaterial,
            wantsTess,
            wantsSSS,
            isTransparent,
            m_HasMatchedSceneLights,
            m_MatchSceneRenderPolicy,
            m_PreviewScene.get(),
            matched);
        if (m_DepthVerification) settings.MSAASamples = 1;
        return settings;
    }

    SceneRenderSettings AssetPreviewPanel::VerificationSettings() const {
        auto settings = BuildEffectivePreviewSettings(true, false);
        return BuildEffectivePreviewSettings(true, m_PreviewScene &&
            SceneRequiresSubsurfacePass(*m_PreviewScene, settings, 1u));
    }

    void AssetPreviewPanel::RebuildPreviewScene() {
        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
        }
        ClearMatchedSceneLighting();
        m_PreviewLight = {};
        m_PreviewFillLight = {};
        m_PreviewSky = {};
        m_PreviewScene->Clear();
        // Mesh parts share one transform. Lights remain outside this hierarchy.
        m_PreviewEntity = m_PreviewScene->CreateEntity("PreviewObject");

        bool isMaterial = IsMaterialPreview();
        if (isMaterial) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(0.0f);
            tc.Scale = glm::vec3(1.0f);

            auto& mc = m_PreviewEntity.AddComponent<MeshInstance3D>();
            switch (m_PreviewMeshType) {
                case PreviewMeshType::Sphere:
                    mc.AssetPath = "builtin://sphere";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                    break;
                case PreviewMeshType::Cube:
                    mc.AssetPath = "builtin://cube";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                    break;
                case PreviewMeshType::Cylinder:
                    mc.AssetPath = "builtin://cylinder";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetCylinder();
                    break;
                case PreviewMeshType::Plane:
                    mc.AssetPath = "builtin://plane";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetPlane();
                    break;
                case PreviewMeshType::SubdividedPlane:
                    mc.AssetPath = "builtin://subdivided_plane";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSubdividedPlane();
                    break;
                case PreviewMeshType::Custom:
                    if (!m_CustomMeshPath.empty()) {
                        mc.AssetPath = PathToUtf8(m_CustomMeshPath);
                        mc.RHIMeshAsset.reset();
                    }
                    break;
            }

            MaterialComponent effectiveMat = MaterialPreviewEnvironment::BuildEffectivePreviewMaterial(m_ActiveMaterial, m_LookDevConfig, m_PreviewMeshType);
            auto& matComp = m_PreviewEntity.AddComponent<MaterialComponent>(
                m_TexturePreloadPending ? StripPreviewTextureMaps(std::move(effectiveMat)) : std::move(effectiveMat));
            matComp.SyncToRHI();
            if (UsesRefractionPreview(matComp)) {
                auto addBackdrop = [&](const char* name, glm::vec3 position, glm::vec3 size, float luminance) {
                    auto part = m_PreviewScene->CreateEntity(name);
                    auto& transform = part.GetComponent<TransformComponent>();
                    transform.Translation = position;
                    transform.Scale = size;
                    part.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                    auto& material = part.AddComponent<MaterialComponent>();
                    material.AlbedoColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                    material.EnableSpecularHighlights = false;
                    material.EmissionColor = glm::vec3(luminance);
                    material.EmissionIntensity = 1.0f;
                };
                addBackdrop("Refraction backdrop", {0.0f, 0.0f, -4.5f}, {32.0f, 10.0f, 0.1f}, 0.14f);
                for (int stripe = -4; stripe <= 4; ++stripe) {
                    addBackdrop("Refraction stripe", {stripe * 0.8f, 0.0f, -4.4f}, {0.36f, 10.0f, 0.04f}, 0.7f);
                }
            }
        } else if (m_IsPrefab) {
            auto centeredRoot = m_PreviewScene->CreateEntity("Prefab origin");
            centeredRoot.SetParent(m_PreviewEntity, false);
            centeredRoot.GetComponent<TransformComponent>().Translation = -m_Center;
            Entity prefabRoot = PrefabSerializer::InstantiateDocument(
                m_CurrentPrefab, m_PreviewScene.get(), nullptr, glm::vec3(0.0f), m_SerializerContext, true, false);
            if (prefabRoot) {
                prefabRoot.SetParent(centeredRoot, false);
            }
        } else {
            for (size_t i = 0; i < m_CurrentPackage.Parts.size(); ++i) {
                const auto& part = m_CurrentPackage.Parts[i];
                auto partEnt = m_PreviewScene->CreateEntity(part.Name.empty() ? "Part" : part.Name);
                partEnt.SetParent(m_PreviewEntity, false);
                auto& ptc = partEnt.GetComponent<TransformComponent>();
                ptc.Translation = part.LocalTranslation - m_Center;
                ptc.Rotation = part.LocalRotation;
                ptc.Scale = part.LocalScale;

                auto& pmc = partEnt.AddComponent<MeshInstance3D>();
                if (!m_CurrentAssetPath.empty()) {
                    auto partFullPath = m_CurrentAssetPath.parent_path() / part.RelativePath;
                    pmc.AssetPath = PathToUtf8(partFullPath);
                }
                pmc.Source = std::make_shared<KiteMeshSource>(part.LoadedMesh.SourceData);
                pmc.Color1 = part.LoadedMesh.SourceData.ColorPrimary;
                pmc.Color2 = part.LoadedMesh.SourceData.ColorSecondary;
                pmc.PatternMode = part.LoadedMesh.SourceData.PatternMode;
                pmc.TileScale = part.LoadedMesh.SourceData.TileScale;
            }
        }

        SyncMatchedSceneLighting();
        m_SceneNeedsRebuild = false;
    }

    bool AssetPreviewPanel::RenderPreviewCore(float width,
                                              float height,
                                              RHI::RHITexture* colorTarget,
                                              RHI::RHITexture* depthTarget,
                                              const std::shared_ptr<RHI::RHIViewTargets>& viewTargets) {
        if (!m_HasAsset) return false;
        KITE_PROFILE_SCOPE_CAT("Editor::AssetPreview", "Render");
        PollMaterialTexturePreload();

        if (m_SceneNeedsRebuild || !m_PreviewScene) {
            RebuildPreviewScene();
        }
        if (!m_PreviewScene) return false;

        if (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            SyncMatchedSceneLighting();
        } else {
            UpdatePreviewLighting();
        }

        if (m_PreviewEntity && m_PreviewEntity.HasComponent<TransformComponent>()) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            tc.Translation = m_PanOffset;
            tc.Rotation = GetPreviewRotation();
            tc.Scale = glm::vec3(GetPreviewScale());
        }

        const float pitchRad = glm::radians(m_Pitch);
        const float yawRad = glm::radians(m_Yaw);
        const bool isMaterial = IsMaterialPreview();
        const float distance = m_GroundDistance > 0.f ? m_GroundDistance : m_MaxDim * (isMaterial ? 3.0f : 2.2f);
        const glm::vec3 camPos(
            distance * std::cos(pitchRad) * std::sin(yawRad),
            distance * std::sin(pitchRad),
            distance * std::cos(pitchRad) * std::cos(yawRad));

        const float aspect = (height > 0.0f) ? (width / height) : 1.0f;
        PerspectiveCamera camera(45.0f, aspect, 0.05f, distance * 8.0f);
        const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        camera.SetViewMatrix(view, camPos);
        m_LastPreviewProjection = camera.GetProjectionMatrixZO();

        SceneRenderSettings settings = BuildEffectivePreviewSettings(isMaterial, false);
        const uint32_t probeSampleCount = (settings.EnableNaniteTessellation || !m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings || isMaterial)
            ? 1u : settings.MSAASamples;
        const bool wantsSSS = m_PreviewScene &&
            Kite::SceneRequiresSubsurfacePass(*m_PreviewScene, settings, probeSampleCount);
        settings = BuildEffectivePreviewSettings(isMaterial, wantsSSS);
        m_LastEffectiveSettings = settings;

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
#if KITE_ENABLE_PROFILER
        if (MaterialFrameTrace::WantsPreview())
            request.ProfilerFrameIndex = ProfilerSession::Get().GetCurrentFrameIndex();
#endif
        request.Width = std::max(1u, static_cast<uint32_t>(width));
        request.Height = std::max(1u, static_cast<uint32_t>(height));
        request.Camera = camera;
        request.CameraCut = m_PendingHistoryReset;
        request.DeltaTime = ImGui::GetCurrentContext() ? std::max(1e-4f, ImGui::GetIO().DeltaTime) : (1.0f / 60.0f);
        request.Settings = settings;
        ConfigurePreviewShadows(request, this, m_LookDevConfig.Mapping.Physical);
        request.Name = "AssetPreview";
        if (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene && m_HasMatchedSceneLights && m_Scene) {
            const auto lifetime = m_Scene->GetLifetime();
            request.ReflectionCaptureSource = RenderWorld::SceneIdentity{
                m_Scene->GetInstanceId(), lifetime ? lifetime->Epoch.load(std::memory_order_relaxed) : 0};
        }

        const auto authoredFog = m_PreviewScene ? Kite::ExtractVolumetricFog(*m_PreviewScene) : std::nullopt;
        const auto authoredDDGI = m_PreviewScene ? Kite::ExtractDDGIProbeGrid(*m_PreviewScene) : std::nullopt;
        if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid() && colorTarget == m_RHIViewport->GetColorTexture()) {
            if (!m_RHIViewport->SetRenderOptions(settings, authoredFog ? &*authoredFog : nullptr,
                                                 authoredDDGI ? &*authoredDDGI : nullptr, wantsSSS)) {
                m_RenderDiagnostic = "Preview target reconfiguration failed";
                return false;
            }
            request.ColorTarget = m_RHIViewport->GetColorTexture();
            request.DepthTarget = m_RHIViewport->GetDepthTexture();
            request.ViewTargets = m_RHIViewport->GetTargets();
        } else if (RHI::RHIDevice::Get().IsNativeReady() && colorTarget != nullptr) {
            request.ColorTarget = colorTarget;
            request.DepthTarget = depthTarget;
            request.ViewTargets = viewTargets;
        } else {
            m_RenderDiagnostic = "Asset preview RHI target unavailable";
            return false;
        }

        RenderWorld previewWorld;
        RenderService::ExtractViewWorld(*m_PreviewScene, request, previewWorld);
        m_LastMaterialIndex = UINT32_MAX;
        if (m_PreviewEntity && isMaterial) {
            for (const auto& mesh : previewWorld.Meshes) {
                if (mesh.StableUUID == static_cast<uint64_t>(m_PreviewEntity.GetUUID())) {
                    m_LastMaterialIndex = mesh.MaterialIndex;
                    break;
                }
            }
        }

        RenderResult result{};
        auto renderFn = [&] {
            result = RenderService::Get().RenderView(std::move(previewWorld), request);
        };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderFn)) {
                m_RenderDiagnostic = "Asset preview owner-thread marshal failed";
                return false;
            }
        } else if (!ImGuiLayer::ExecuteOnActiveOwnerThread(renderFn)) {
            renderFn();
        }
        m_LastEffectiveRoute = result.EffectiveRoute;
        m_LastMicroTriangles = 0u;
        m_CachedTelemetryDirty = true;
        m_RenderDiagnostic = result.ErrorMessage;
        if (result.Success) {
            m_PendingHistoryReset = false;
            if (colorTarget == (m_RHIViewport ? m_RHIViewport->GetColorTexture() : nullptr)) {
                m_PreviewRenderDirty = false;
                m_HasValidPreviewFrame = true;
                m_LastPreviewDeviceEpoch = RHI::RHIDevice::Get().GetEpoch();
            }
        }
        std::vector<std::string> readiness;
        m_PreviewScene->ExtensionsReady(readiness);
        readiness.insert(readiness.end(), result.Fallbacks.begin(), result.Fallbacks.end());
        if (m_MatchSceneRenderPolicy && m_HasSceneRenderSettings) {
            if (m_SceneRenderSettings.EnablePlanarReflections)
                readiness.emplace_back("Planar reflections require a scene reflector and are disabled in Asset Preview.");
            if (settings.MSAASamples != m_SceneRenderSettings.MSAASamples && !settings.EnableNaniteTessellation)
                readiness.emplace_back("Asset Preview uses single-sample targets for material refraction or subsurface scattering.");
        }
        for (const auto& diagnostic : readiness) {
            if (!m_RenderDiagnostic.empty()) m_RenderDiagnostic += '\n';
            m_RenderDiagnostic += diagnostic;
        }
        if (!result.Success) KITE_CORE_WARN("Asset preview failed: {0}", m_RenderDiagnostic);
        return result.Success;
    }

    void AssetPreviewPanel::RenderPreview(float width, float height) {
        if (!m_HasAsset) return;
        if (!RHI::RHIDevice::Get().IsNativeReady() || !m_RHIViewport || !m_RHIViewport->IsValid()) {
            m_RenderDiagnostic = "Asset preview RHI target unavailable";
            return;
        }
        (void)RenderPreviewCore(width, height,
                                m_RHIViewport->GetColorTexture(),
                                m_RHIViewport->GetDepthTexture(),
                                m_RHIViewport->GetTargets());
    }

    bool AssetPreviewPanel::RenderHeadlessPreview(uint32_t width,
                                                  uint32_t height,
                                                  RHI::RHITexture* colorTarget,
                                                  RHI::RHITexture* depthTarget,
                                                  const std::shared_ptr<RHI::RHIViewTargets>& viewTargets) {
        m_ViewportWidth = std::max(1u, width);
        m_ViewportHeight = std::max(1u, height);
        return RenderPreviewCore(static_cast<float>(m_ViewportWidth),
                                 static_cast<float>(m_ViewportHeight),
                                 colorTarget,
                                 depthTarget,
                                 viewTargets);
    }

    void AssetPreviewPanel::RenderPreviewViewport() {
        if (!m_HasAsset) return;

        if (m_TurntableActive && !m_IsViewportHovered) {
            m_ObjectYaw += ImGui::GetIO().DeltaTime * m_TurntableSpeed * 30.0f;
            if (m_ObjectYaw > 360.0f) m_ObjectYaw -= 360.0f;
            MarkPreviewDirty();
        }

        const bool isMaterial = IsMaterialPreview();
        const float uiScale = ImGui::GetFontSize() / 15.5f;
        const float availW = ImGui::GetContentRegionAvail().x;
        const float viewportH = std::clamp(availW * 0.58f, 165.0f, 260.0f);

        if (isMaterial) {
            // Compact UE5-style Look-Dev toolbar above the preview viewport
            const char* meshNames[] = { "Sphere", "Cube", "Cyl", "Quad", "Subdiv", "Custom" };
            int meshIdx = std::clamp(static_cast<int>(m_PreviewMeshType), 0, 5);
            ImGui::SetNextItemWidth(74.0f * uiScale);
            if (ImGui::Combo("##APMesh", &meshIdx, meshNames, IM_ARRAYSIZE(meshNames))) {
                const auto chosen = static_cast<PreviewMeshType>(meshIdx);
                if (chosen == PreviewMeshType::Custom && m_CustomMeshPath.empty()) {
                    const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                    const std::string picked = FileDialogs::OpenFile("3D Mesh (*.kiteasset;*.obj;*.glb;*.gltf)\0*.kiteasset;*.obj;*.glb;*.gltf\0", root.c_str());
                    if (!picked.empty()) LoadCustomPreviewMesh(PathFromUtf8(picked));
                } else {
                    SetPreviewMeshType(chosen);
                }
            }
            ImGui::SameLine();
            const char* presetNames[] = { "Dark Studio", "Neutral Grey", "Outdoor Sky", "Match Scene", "Checker" };
            int presetIdx = std::clamp(static_cast<int>(m_LookDevConfig.Preset), 0, 4);
            ImGui::SetNextItemWidth(104.0f * uiScale);
            if (ImGui::Combo("##APPreset", &presetIdx, presetNames, IM_ARRAYSIZE(presetNames))) {
                SetPreviewPreset(static_cast<MaterialPreviewPreset>(presetIdx));
            }
            ImGui::SameLine();
            bool tessActive = IsTessellationEnabled();
            if (tessActive) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::AccentBlueSoft);
            }
            if (ImGui::Button("Tess##APTess")) {
                SetTessellationEnabled(!tessActive);
            }
            if (tessActive) {
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Toggle Nanite Displacement Tessellation in VisibilityBuffer (auto for Displacement materials)");
            }
            ImGui::SameLine();
            if (m_LookDevConfig.Mapping.Draw(m_PreviewMeshType)) ApplyPreviewMaterialToEntity();
            ImGui::SameLine();
            ImGui::BeginDisabled(m_LookDevConfig.Mapping.Physical);
            char uvBtn[16];
            std::snprintf(uvBtn, sizeof(uvBtn), "%dx##APUV", static_cast<int>(std::round(m_LookDevConfig.PreviewUVTiling)));
            if (ImGui::Button(uvBtn)) {
                const float nextTiling = (m_LookDevConfig.PreviewUVTiling < 1.5f) ? 2.0f
                    : ((m_LookDevConfig.PreviewUVTiling < 2.5f) ? 3.0f : 1.0f);
                SetPreviewUVTiling(nextTiling);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Cycle Preview UV Tiling (1x / 2x / 3x)");
            }
            ImGui::EndDisabled();
        }

        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + availW, p0.y + viewportH);
        ImDrawList* drawList = ImGui::GetWindowDrawList();

        // Poll async texture decode before deciding whether the preview viewport needs a re-render.
        PollMaterialTexturePreload();

        // Render 3D Scene only when preview state/viewport/lighting/camera changed.
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (!m_RHIViewport && m_ImGuiLayer) {
                InitRHI(m_ImGuiLayer);
            }
            if (m_RHIViewport && m_RHIViewport->IsValid()) {
                const auto width = static_cast<uint32_t>(std::max(1.0f, availW));
                const auto height = static_cast<uint32_t>(viewportH);
                const bool resized = (width != m_RHIViewport->GetWidth() || height != m_RHIViewport->GetHeight());
                if (!resized || m_RHIViewport->Resize(width, height)) {
                    m_ViewportWidth = width;
                    m_ViewportHeight = height;
                    const uint64_t deviceEpoch = RHI::RHIDevice::Get().GetEpoch();
                    const bool needsRender =
                        m_PreviewRenderDirty ||
                        !m_HasValidPreviewFrame ||
                        m_SceneNeedsRebuild ||
                        m_PendingHistoryReset ||
                        resized ||
                        (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) ||
                        (m_RHIViewport->GetImTextureID() == 0) ||
                        (deviceEpoch != m_LastPreviewDeviceEpoch);
                    if (needsRender) {
                        RenderPreview(availW, viewportH);
                    }
                } else {
                    m_RenderDiagnostic = "Preview target resize failed";
                }
            }
        }

        // Only draw alpha checkerboard behind transparent / explicit checkerboard previews
        const bool drawChecker = (m_LastEffectiveSettings.ClearColor.a < 0.5f);
        if (drawChecker) {
            const float tileSize = 24.0f * uiScale;
            for (float y = p0.y; y < p1.y; y += tileSize) {
                for (float x = p0.x; x < p1.x; x += tileSize) {
                    const int cx = static_cast<int>((x - p0.x) / tileSize);
                    const int cy = static_cast<int>((y - p0.y) / tileSize);
                    const ImU32 col = ((cx + cy) % 2 == 0) ? IM_COL32(118, 118, 118, 255) : IM_COL32(64, 64, 64, 255);
                    drawList->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + tileSize, p1.x), std::min(y + tileSize, p1.y)), col);
                }
            }
        } else {
            drawList->AddRectFilled(p0, p1, IM_COL32(20, 22, 26, 255));
        }

        if (RHI::RHIDevice::Get().IsNativeReady() && m_RHIViewport && m_RHIViewport->IsValid() && m_RHIViewport->GetImTextureID() != 0) {
            const glm::vec2 uv0 = m_RHIViewport->GetUV0();
            const glm::vec2 uv1 = m_RHIViewport->GetUV1();
            const ImVec2 imgMin = ImGui::GetCursorScreenPos();
            ImGui::Image((ImTextureID)(intptr_t)m_RHIViewport->GetImTextureID(), ImVec2(availW, viewportH),
                         ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
            if (m_TexturePreloadPending) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const char* loadingLabel = "Loading textures...";
                const ImVec2 txtSz = ImGui::CalcTextSize(loadingLabel);
                const ImVec2 pad(10.0f, 5.0f);
                const float badgeH = txtSz.y + pad.y * 2.0f;
                const ImVec2 boxMin(imgMin.x + 8.0f, imgMin.y + viewportH - badgeH - 8.0f);
                const ImVec2 boxMax(boxMin.x + txtSz.x + pad.x * 2.0f, boxMin.y + badgeH);
                dl->AddRectFilled(boxMin, boxMax, IM_COL32(20, 20, 20, 205), 4.0f);
                dl->AddText(ImVec2(boxMin.x + pad.x, boxMin.y + pad.y), IM_COL32(228, 168, 72, 255), loadingLabel);
            }
        } else {
            ImGui::Dummy(ImVec2(availW, viewportH));
        }

        m_IsViewportHovered = ImGui::IsItemHovered();

        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                const wchar_t* pathStr = (const wchar_t*)payload->Data;
                std::filesystem::path droppedPath(pathStr);
                std::string ext = PathToUtf8(droppedPath.extension());
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (ext == ".obj" || ext == ".glb" || ext == ".gltf" ||
                    (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(droppedPath)) == AssetKind::Mesh)) {
                    LoadCustomPreviewMesh(droppedPath);
                }
            }
            ImGui::EndDragDropTarget();
        }

        const float inset = 6.0f * uiScale;
        const float buttonSize = 26.0f * uiScale;
        const float rowStep = 30.0f * uiScale;
        const float iconSize = 15.0f * uiScale;
        drawList->PushClipRect(p0, p1, true);
        const ImVec2 savedCursor = ImGui::GetCursorScreenPos();
        auto DrawPreviewIcon = [&](const char* id, EditorIconId iconId, const char* fallback,
                                   ImVec2 position, bool enabled, const char* tooltip) {
            ImGui::SetCursorScreenPos(position);
            ImGui::PushID(id);
            bool clicked = ImGui::InvisibleButton("##button", ImVec2(buttonSize, buttonSize));
            bool hovered = ImGui::IsItemHovered();
            if (hovered || ImGui::IsItemActive()) m_IsViewportHovered = false;
            if (hovered) ImGui::SetTooltip("%s", tooltip);

            const ImVec2 pMax(position.x + buttonSize, position.y + buttonSize);
            const ImVec4 pillBg = enabled
                ? EditorTheme::AccentBlueSoft
                : (hovered ? EditorTheme::WithAlpha(EditorTheme::BgHover, 0.92f) : EditorTheme::BgFloatingHud);
            const ImVec4 pillBorder = enabled
                ? EditorTheme::AccentBlue
                : (hovered ? EditorTheme::BorderStrong : EditorTheme::BorderHud);
            drawList->AddRectFilled(position, pMax, EditorTheme::ToU32(pillBg), 5.0f * uiScale);
            drawList->AddRect(position, pMax, EditorTheme::ToU32(pillBorder), 5.0f * uiScale, 0, 1.0f);

            const ImU32 tint = enabled ? EditorTheme::ToU32(GetEditorIconSemanticColor(iconId))
                                       : (hovered ? IM_COL32(235, 235, 235, 245) : IM_COL32(190, 190, 190, 225));
            const ImVec2 iconPos(position.x + (buttonSize - iconSize) * 0.5f,
                                 position.y + (buttonSize - iconSize) * 0.5f);
            if (!EditorIconAtlas::Get().Draw(drawList, iconPos, iconSize, iconId, tint)) {
                const ImVec2 textSize = ImGui::CalcTextSize(fallback);
                drawList->AddText(ImVec2(position.x + (buttonSize - textSize.x) * 0.5f,
                                         position.y + (buttonSize - textSize.y) * 0.5f), tint, fallback);
            }
            ImGui::PopID();
            return clicked;
        };

        if (isMaterial) {
            const float right = p1.x - inset - buttonSize;
            if (DrawPreviewIcon("light1", EditorIconId::LightKey, "K", ImVec2(right, p0.y + inset),
                                m_EnableKeyLight, "Toggle Studio Key Light (L+Drag or Ctrl+Drag to orbit)")) {
                m_EnableKeyLight = !m_EnableKeyLight;
                m_LookDevConfig.EnableKeyLight = m_EnableKeyLight;
                UpdatePreviewLighting();
            }
            if (DrawPreviewIcon("light2", EditorIconId::LightFill, "R", ImVec2(right, p0.y + inset + rowStep),
                                m_EnableSecondaryLight, "Toggle Studio Rim Light")) {
                m_EnableSecondaryLight = !m_EnableSecondaryLight;
                m_LookDevConfig.EnableRimLight = m_EnableSecondaryLight;
                UpdatePreviewLighting();
            }

            // Live Look-Dev Telemetry Badge
            if (m_CachedTelemetryDirty) {
                const MaterialPreviewTelemetrySummary telem = GetTelemetrySummary();
                m_CachedTelemetryText = telem.RouteLabel + " | " + telem.IBLLabel + " | " + telem.ReliefLabel;
                if (telem.MicroTriangles > 0u) {
                    m_CachedTelemetryText += " | " + std::to_string(telem.MicroTriangles) + " tris";
                }
                m_CachedTelemetryDirty = false;
            }
            const ImVec2 badgeSz = ImGui::CalcTextSize(m_CachedTelemetryText.c_str());
            const ImVec2 bMin(p0.x + 6.0f * uiScale, p1.y - badgeSz.y - 10.0f * uiScale);
            const ImVec2 bMax(std::min(p1.x - 6.0f * uiScale, bMin.x + badgeSz.x + 10.0f * uiScale), p1.y - 4.0f * uiScale);
            drawList->AddRectFilled(bMin, bMax, IM_COL32(16, 18, 22, 200), 3.0f * uiScale);
            drawList->AddText(ImVec2(bMin.x + 5.0f * uiScale, bMin.y + 3.0f * uiScale),
                              IM_COL32(205, 218, 236, 240), m_CachedTelemetryText.c_str());
        }
        drawList->PopClipRect();
        ImGui::SetCursorScreenPos(savedCursor);
        ImGui::Dummy(ImVec2(0.0f, 0.0f));

        if (m_IsViewportHovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
            ImGui::OpenPopup("PreviewOptions");
        if (ImGui::BeginPopup("PreviewOptions")) {
            ImGui::MenuItem("Auto-rotate", nullptr, &m_TurntableActive);
            if (ImGui::BeginMenu("Preview mesh")) {
                if (ImGui::MenuItem("Sphere")) SetPreviewMeshType(PreviewMeshType::Sphere);
                if (ImGui::MenuItem("Cube")) SetPreviewMeshType(PreviewMeshType::Cube);
                if (ImGui::MenuItem("Quad")) SetPreviewMeshType(PreviewMeshType::Plane);
                if (ImGui::MenuItem("Subdivided Plane")) SetPreviewMeshType(PreviewMeshType::SubdividedPlane);
                if (ImGui::MenuItem("Cylinder")) SetPreviewMeshType(PreviewMeshType::Cylinder);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Studio Environment")) {
                for (int p = 0; p < 5; ++p) {
                    const auto preset = static_cast<MaterialPreviewPreset>(p);
                    if (ImGui::MenuItem(MaterialPreviewEnvironment::PresetLabel(preset), nullptr, m_LookDevConfig.Preset == preset)) {
                        SetPreviewPreset(preset);
                    }
                }
                ImGui::Separator();
                bool matchPolicy = m_MatchSceneRenderPolicy;
                if (ImGui::MenuItem("Match Scene/Runtime Render Policy", nullptr, &matchPolicy)) {
                    SetMatchSceneRenderPolicy(matchPolicy);
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Reset preview")) {
                const bool isFlatPlane =
                    m_PreviewMeshType == PreviewMeshType::Plane ||
                    m_PreviewMeshType == PreviewMeshType::SubdividedPlane;
                m_Pitch = isMaterial ? 0.0f : 20.0f;
                m_Yaw = isMaterial ? 0.0f : 35.0f;
                m_ObjectPitch = isMaterial && !isFlatPlane ? -15.0f : 0.0f;
                m_ObjectYaw = isMaterial && !isFlatPlane ? 30.0f : 0.0f;
                m_Zoom = 1.0f;
                m_PanOffset = glm::vec3(0.0f);
                SetSunAzimuth(38.0f);
                SetSunElevation(32.0f);
                m_EnableKeyLight = true;
                m_EnableSecondaryLight = true;
                m_LookDevConfig.EnableKeyLight = true;
                m_LookDevConfig.EnableRimLight = true;
                m_TessellationOverride.reset();
                m_LookDevConfig.EnableTessellation = false;
                m_LookDevConfig.AutoTessellation = true;
                m_LookDevConfig.Mapping = {};
                SetPreviewUVTiling(1.0f);
                m_SceneNeedsRebuild = true;
                MarkPreviewDirty();
            }
            ImGui::EndPopup();
        }
        if (ImGui::IsPopupOpen("PreviewOptions")) m_IsViewportHovered = false;

        if (!m_EnvironmentFallbackReason.empty()) {
            drawList->PushClipRect(p0, p1, true);
            const ImVec2 msgSize = ImGui::CalcTextSize(m_EnvironmentFallbackReason.c_str());
            const ImVec2 boxMin(p0.x + 8.0f * uiScale, p0.y + 8.0f * uiScale);
            const ImVec2 boxMax(boxMin.x + msgSize.x + 12.0f * uiScale, boxMin.y + msgSize.y + 8.0f * uiScale);
            drawList->AddRectFilled(boxMin, boxMax, IM_COL32(28, 24, 16, 215), 3.0f * uiScale);
            drawList->AddText(ImVec2(boxMin.x + 6.0f * uiScale, boxMin.y + 4.0f * uiScale),
                              IM_COL32(255, 200, 90, 255), m_EnvironmentFallbackReason.c_str());
            drawList->PopClipRect();
        }

        // Full-width resource type row with Slate Obsidian surface and border
        const float footerGap = 4.0f * uiScale;
        const float footerHeight = 30.0f * uiScale;
        const ImVec2 footer0(p0.x, p1.y + footerGap);
        const ImVec2 footer1(p1.x, footer0.y + footerHeight);
        drawList->AddRectFilled(footer0, footer1, EditorTheme::ToU32(EditorTheme::BgElevated), 4.0f * uiScale);
        drawList->AddRect(footer0, footer1, EditorTheme::ToU32(EditorTheme::BorderSubtle), 4.0f * uiScale, 0, 1.0f);
        std::string badgeText = isMaterial ? "BaseMaterial3D" : (m_IsPrefab ? "Prefab3D" : "MeshInstance3D");
        if (m_EnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            badgeText += m_HasMatchedSceneLights ? " [Match Scene]" : " [Studio Fallback]";
        }
        const ImVec2 textSize = ImGui::CalcTextSize(badgeText.c_str());
        const float labelWidth = textSize.x + iconSize + 6.0f * uiScale;
        const float labelX = p0.x + (availW - labelWidth) * 0.5f;
        const EditorIconId footerIcon = isMaterial ? EditorIconId::Material : (m_IsPrefab ? EditorIconId::Prefab : EditorIconId::Mesh);
        const ImVec2 iconPos(labelX, footer0.y + (footerHeight - iconSize) * 0.5f);
        EditorIconAtlas::Get().Draw(drawList, iconPos, iconSize, footerIcon,
                                    EditorTheme::ToU32(GetEditorIconSemanticColor(footerIcon)));
        drawList->AddText(ImVec2(labelX + iconSize + 6.0f * uiScale, footer0.y + (footerHeight - textSize.y) * 0.5f),
                          IM_COL32(210, 210, 210, 255), badgeText.c_str());
        ImGui::SetCursorScreenPos(footer0);
        ImGui::Dummy(ImVec2(availW, footerHeight));
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(PathToUtf8(m_CurrentAssetPath.filename()).c_str());
            if (!m_LastEffectiveRoute.EffectiveGeometryRoute.empty()) {
                ImGui::Separator();
                ImGui::Text("Route: %s | Lighting: %s | Material: %s",
                            m_LastEffectiveRoute.EffectiveGeometryRoute.c_str(),
                            m_LastEffectiveRoute.EffectiveLightingRoute.c_str(),
                            m_LastEffectiveRoute.EffectiveMaterialRoute.c_str());
                ImGui::Text("Probes: %s (%s) | Decals: %s",
                            m_LastEffectiveRoute.EffectiveProbeStorageMode.c_str(),
                            m_LastEffectiveRoute.ProbeStorageSummary.c_str(),
                            m_LastEffectiveRoute.EffectiveDecalRoute.c_str());
            }
            if (!m_LastMaterialDecalSummary.empty()) {
                ImGui::TextColored(
                    m_LastMaterialDecalEligible ? ImVec4(0.46f, 0.86f, 0.56f, 1.0f) : ImVec4(0.96f, 0.62f, 0.34f, 1.0f),
                    "Decal Eligibility: %s", m_LastMaterialDecalSummary.c_str());
            }
            if (!m_RenderDiagnostic.empty()) {
                ImGui::Separator();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
                ImGui::TextUnformatted(m_RenderDiagnostic.c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndTooltip();
        }

        if (m_IsViewportHovered) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.0f) {
                m_Zoom = std::clamp(m_Zoom - wheel * 0.12f, 0.25f, 4.0f);
                MarkPreviewDirty();
            }

            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                const ImVec2 delta = ImGui::GetIO().MouseDelta;
                if (delta.x != 0.0f || delta.y != 0.0f) {
                    const bool orbitLight = ImGui::IsKeyDown(ImGuiKey_L) || ImGui::GetIO().KeyCtrl;
                    if (orbitLight && m_EnvironmentMode == PreviewEnvironmentMode::Studio) {
                        SetSunAzimuth(m_SunAzimuth + delta.x * 0.75f);
                        SetSunElevation(m_SunElevation - delta.y * 0.55f);
                    } else {
                        m_ObjectYaw += delta.x * 0.75f;
                        m_ObjectPitch = std::clamp(m_ObjectPitch + delta.y * 0.75f, -85.0f, 85.0f);
                    }
                    MarkPreviewDirty();
                }
            }

            if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                const ImVec2 delta = ImGui::GetIO().MouseDelta;
                if (delta.x != 0.0f || delta.y != 0.0f) {
                    const float cameraYaw = glm::radians(m_Yaw);
                    const float cameraPitch = glm::radians(m_Pitch);
                    const glm::vec3 right(std::cos(cameraYaw), 0.0f, -std::sin(cameraYaw));
                    const glm::vec3 up(-std::sin(cameraPitch) * std::sin(cameraYaw), std::cos(cameraPitch),
                                       -std::sin(cameraPitch) * std::cos(cameraYaw));
                    m_PanOffset += (right * delta.x - up * delta.y) * 0.005f * m_MaxDim;
                    MarkPreviewDirty();
                }
            }
        }
    }

    void AssetPreviewPanel::OnImGuiRender(bool* p_open) {
        if (p_open && !*p_open) return;

        if (!ImGui::Begin("Asset Preview", p_open)) {
            ImGui::End();
            return;
        }

        if (!m_HasAsset) {
            ImGui::Spacing();
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.45f, 0.70f, 0.95f, 1.0f), "  No 3D Asset Selected");
            ImGui::Spacing();
            ImGui::TextDisabled("  Click any 3D model asset (.kiteasset, .glb, .obj)\n  in the Content Browser to inspect it in 3D.");
            ImGui::End();
            return;
        }

        RenderPreviewViewport();

        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.78f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.58f, 0.90f, 1.0f));
        if (ImGui::Button("+ Instantiate into Scene", ImVec2(-1.0f, 28.0f))) {
            SpawnCurrentAssetIntoScene();
        }
        ImGui::PopStyleColor(2);

        ImGui::End();
    }

} // namespace Kite
