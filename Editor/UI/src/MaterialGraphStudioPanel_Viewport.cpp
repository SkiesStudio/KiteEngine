#include "MaterialGraphStudioInternal.hpp"

#include "PreviewShadowView.hpp"
#include <chrono>

namespace Kite {
using namespace Kite::MaterialGraphStudioInternal;

    void MaterialGraphStudioPanel::SetPreviewMeshType(PreviewMeshType type) {
        if (m_PreviewMeshType != type) {
            const bool isFlatPlane = (type == PreviewMeshType::Plane || type == PreviewMeshType::SubdividedPlane);
            m_PreviewMeshType = type;
            m_PreviewObjectYaw = isFlatPlane ? 0.0f : 30.0f;
            m_PreviewObjectPitch = isFlatPlane ? 0.0f : -15.0f;
            m_PreviewZoom = 1.0f;
            m_PreviewPanOffset = glm::vec3(0.0f);
            if (type != PreviewMeshType::Custom) {
                m_PreviewCenter = glm::vec3(0.0f);
                m_PreviewMaxDim = 1.0f;
            }
            m_PreviewSceneDirty = true;
        }
    }

    bool MaterialGraphStudioPanel::LoadCustomPreviewMesh(const std::filesystem::path& meshPath) {
        if (meshPath.empty() || !std::filesystem::exists(meshPath)) {
            return false;
        }
        KiteLoadedPackage pkg = AssetSerializer::LoadPackage(meshPath);
        if (!pkg.Success || pkg.Parts.empty()) {
            return false;
        }
        glm::vec3 minBound(1e9f), maxBound(-1e9f);
        for (const auto& part : pkg.Parts) {
            if (!part.LoadedMesh.Success) continue;
            const glm::mat4 localMat = glm::translate(glm::mat4(1.0f), part.LocalTranslation)
                                     * glm::mat4_cast(part.LocalRotation)
                                     * glm::scale(glm::mat4(1.0f), part.LocalScale);
            for (const auto& v : part.LoadedMesh.SourceData.Vertices) {
                const glm::vec3 wv = glm::vec3(localMat * glm::vec4(v, 1.0f));
                minBound = glm::min(minBound, wv);
                maxBound = glm::max(maxBound, wv);
            }
        }
        if (minBound.x > maxBound.x) {
            minBound = glm::vec3(-0.5f);
            maxBound = glm::vec3(0.5f);
        }
        m_CustomMeshPath = meshPath;
        m_PreviewCenter = (minBound + maxBound) * 0.5f;
        const glm::vec3 size = maxBound - minBound;
        m_PreviewMaxDim = std::max({size.x, size.y, size.z, 0.05f});
        m_PreviewMeshType = PreviewMeshType::Custom;
        m_PreviewObjectYaw = 30.0f;
        m_PreviewObjectPitch = -15.0f;
        m_PreviewZoom = 1.0f;
        m_PreviewPanOffset = glm::vec3(0.0f);
        m_PreviewSceneDirty = true;
        return true;
    }

    void MaterialGraphStudioPanel::SetPreviewEnvironmentMode(PreviewEnvironmentMode mode) {
        if (m_PreviewEnvironmentMode != mode) {
            m_PreviewEnvironmentMode = mode;
            m_PreviewHistoryReset = true;
            m_PreviewSceneDirty = true;
        }
    }

    void MaterialGraphStudioPanel::SetPreviewUseHDRISkybox(bool enabled) {
        if (m_PreviewUseHDRISkybox != enabled) {
            m_PreviewUseHDRISkybox = enabled;
            m_PreviewHistoryReset = true;
            m_PreviewSceneDirty = true;
        }
    }

    void MaterialGraphStudioPanel::SetPreviewHDRIPath(const std::filesystem::path& hdriPath) {
        m_PreviewHDRIPath = hdriPath;
        if (!hdriPath.empty()) {
            m_PreviewUseHDRISkybox = true;
            m_PreviewEnvironmentMode = PreviewEnvironmentMode::Studio;
        }
        m_PreviewHistoryReset = true;
        m_PreviewSceneDirty = true;
    }

    void MaterialGraphStudioPanel::SetPreviewSun(float azimuthDeg, float elevationDeg) {
        m_PreviewSunAzimuth = azimuthDeg;
        m_PreviewSunElevation = std::clamp(elevationDeg, 5.0f, 85.0f);
    }

    void MaterialGraphStudioPanel::SetPreviewBackdropOverride(std::optional<bool> forceBackdrop) {
        m_PreviewBackdropOverride = forceBackdrop;
        m_PreviewSceneDirty = true;
    }

    bool MaterialGraphStudioPanel::IsPreviewBackdropActive() const noexcept {
        if (m_PreviewBackdropOverride.has_value()) {
            return *m_PreviewBackdropOverride;
        }
        if (m_ActivePreviewGeneration && m_ActivePreviewGeneration->Program.SurfaceType == "Transparent") {
            return true;
        }
        return m_Session.Document().SurfaceType == "Transparent";
    }

    void MaterialGraphStudioPanel::SetPreviewSize(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(1u, width);
        m_PreviewHeight = std::max(1u, height);
    }

    void MaterialGraphStudioPanel::SetPreviewObjectAngles(float yawDeg, float pitchDeg) {
        m_PreviewObjectYaw = yawDeg;
        m_PreviewObjectPitch = std::clamp(pitchDeg, -85.0f, 85.0f);
    }

    void MaterialGraphStudioPanel::ResetPreviewCamera() {
        m_PreviewPitch = 0.0f;
        m_PreviewYaw = 0.0f;
        const bool isFlatPlane =
            m_PreviewMeshType == PreviewMeshType::Plane ||
            m_PreviewMeshType == PreviewMeshType::SubdividedPlane;
        m_PreviewObjectPitch = isFlatPlane ? 0.0f : -15.0f;
        m_PreviewObjectYaw = isFlatPlane ? 0.0f : 30.0f;
        m_PreviewZoom = 1.0f;
        m_PreviewPanOffset = glm::vec3(0.0f);
        m_PreviewHistoryReset = true;
    }

    void MaterialGraphStudioPanel::ShutdownPreviewScene() {
        RetirePreviewShadows(this);
        ClearMatchedSceneLighting();
        m_PreviewEntity = {};
        m_PreviewLight = {};
        m_PreviewFillLight = {};
        m_PreviewSky = {};
        if (m_PreviewScene) {
            m_PreviewScene->Clear();
            m_PreviewScene.reset();
        }
        if (m_PreviewRHIViewport) {
            m_PreviewRHIViewport->Shutdown();
            m_PreviewRHIViewport.reset();
        }
        m_HeadlessPreviewTargets.reset();
        m_PreviewSceneDirty = true;
    }

    void MaterialGraphStudioPanel::ClearMatchedSceneLighting() {
        MaterialPreviewEnvironment::ClearMatchedSceneLighting(
            m_PreviewScene.get(), m_MatchedEnvEntities, m_HasMatchedSceneLights);
    }

    PerspectiveCamera MaterialGraphStudioPanel::BuildPreviewCamera(float aspect) const {
        const float pitchRad = glm::radians(m_PreviewPitch);
        const float yawRad = glm::radians(m_PreviewYaw);
        const float distance = m_PreviewMaxDim * 3.0f;
        const glm::vec3 camPos(
            distance * std::cos(pitchRad) * std::sin(yawRad),
            distance * std::sin(pitchRad),
            distance * std::cos(pitchRad) * std::cos(yawRad));
        PerspectiveCamera camera(45.0f, std::max(0.01f, aspect), 0.05f, distance * 8.0f);
        const glm::mat4 view = glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        camera.SetViewMatrix(view, camPos);
        return camera;
    }

    glm::mat4 MaterialGraphStudioPanel::GetPreviewObjectTransform() const {
        const float cameraYaw = glm::radians(m_PreviewYaw);
        const glm::vec3 cameraRight(std::cos(cameraYaw), 0.0f, -std::sin(cameraYaw));
        glm::quat rotation = glm::angleAxis(glm::radians(m_PreviewObjectPitch), cameraRight)
                           * glm::angleAxis(glm::radians(m_PreviewObjectYaw), glm::vec3(0.0f, 1.0f, 0.0f));
        if (m_PreviewMeshType == PreviewMeshType::Plane || m_PreviewMeshType == PreviewMeshType::SubdividedPlane) {
            rotation *= glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        }
        const float meshScale = (m_PreviewMeshType == PreviewMeshType::Cube) ? (2.0f / 3.0f) : 1.0f;
        const float scale = meshScale / std::max(0.05f, m_PreviewZoom);
        const glm::vec3 translation = m_PreviewPanOffset -
            (m_PreviewMeshType == PreviewMeshType::Custom ? (rotation * (m_PreviewCenter * scale)) : glm::vec3(0.0f));
        return glm::translate(glm::mat4(1.0f), translation)
             * glm::mat4_cast(rotation)
             * glm::scale(glm::mat4(1.0f), glm::vec3(scale));
    }

    RHI::RHITexture* MaterialGraphStudioPanel::GetPreviewColorTexture() const {
        if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
            return m_PreviewRHIViewport->GetColorTexture();
        }
        if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
            return m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
        }
        return nullptr;
    }

    void MaterialGraphStudioPanel::SyncPreviewMaterialComponent() {
        if (!m_PreviewScene || !m_PreviewEntity || !m_PreviewScene->GetRegistry().valid(static_cast<entt::entity>(m_PreviewEntity))) {
            return;
        }
        if (!m_PreviewEntity.HasComponent<MaterialComponent>()) {
            m_PreviewEntity.AddComponent<MaterialComponent>();
        }
        auto& matComp = m_PreviewEntity.GetComponent<MaterialComponent>();
        const auto& doc = m_Session.Document();
        if (m_ActivePreviewGeneration && m_ActivePreviewGeneration->Native) {
            // Private preview uses the synthetic path key + direct MaterialGraphReadyGeneration override;
            // it never queries or mutates the disk-backed CustomProgramCache entry for m_Session.FilePath().
            matComp.SetMaterialGraphAsset(UUID(doc.Identity), "__studio_private_preview__");
            const std::string& surf = m_ActivePreviewGeneration->Program.SurfaceType;
            matComp.SurfaceType = (surf == "Transparent") ? SurfaceType::Transparent
                                : (surf == "Additive") ? SurfaceType::Additive
                                : (surf == "Cutout" || surf == "AlphaCutout") ? SurfaceType::Cutout
                                : SurfaceType::Opaque;
            matComp.RenderQueue = (matComp.SurfaceType == SurfaceType::Transparent) ? 3000
                                : (matComp.SurfaceType == SurfaceType::Additive) ? 3100
                                : (matComp.SurfaceType == SurfaceType::Cutout) ? 2450
                                : 2000;
            const std::string& cull = m_ActivePreviewGeneration->Program.CullMode;
            matComp.CullMode = (cull == "Front") ? CullMode::Front
                             : (cull == "None") ? CullMode::None
                             : CullMode::Back;
            matComp.DepthWrite = m_ActivePreviewGeneration->Program.DepthWrite;
            if (!m_PreviewInstances.empty()) {
                matComp.GraphInstance = m_PreviewInstances.front();
            } else {
                matComp.GraphInstance.Overrides.clear();
            }
            for (const auto& param : doc.Parameters) {
                if (param.Name == "UVTiling" && param.Default.Type == MaterialValueType::Float2)
                    m_PreviewMapping.Apply(matComp, m_PreviewMeshType);
            }
        } else {
            matComp.SetAsset(0, nullptr);
            matComp.AlbedoColor = glm::vec4(0.45f, 0.45f, 0.48f, 1.0f);
            matComp.Roughness = 0.5f;
            matComp.Metallic = 0.0f;
            matComp.UseMaterialGraph = false;
            matComp.SyncToRHI();
        }
    }

    void MaterialGraphStudioPanel::SyncPreviewEnvironment() {
        if (!m_PreviewScene) return;

        auto makeLookDevConfig = [&]() {
            MaterialPreviewLookDevConfig cfg{};
            if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene) {
                cfg.Preset = MaterialPreviewPreset::MatchScene;
            } else if (m_PreviewUseHDRISkybox && m_PreviewHDRIPath.empty()) {
                cfg.Preset = MaterialPreviewPreset::OutdoorSky;
            } else if (IsPreviewBackdropActive()) {
                cfg.Preset = MaterialPreviewPreset::Checkerboard;
            } else {
                cfg.Preset = MaterialPreviewPreset::DarkStudio;
            }
            cfg.KeyAzimuthDeg = m_PreviewSunAzimuth;
            cfg.KeyElevationDeg = m_PreviewSunElevation;
            cfg.EnableTessellation = m_PreviewEnableTessellation;
            cfg.ForceCheckerboardBackdrop = m_PreviewBackdropOverride;
            if (!m_PreviewHDRIPath.empty()) {
                std::string rel;
                if (!FileSystem::MakeAssetReference(m_PreviewHDRIPath, rel)) {
                    rel = PathToUtf8(m_PreviewHDRIPath);
                }
                cfg.CustomHDRIPath = std::move(rel);
            }
            return cfg;
        };

        auto applyStudio = [&]() {
            const MaterialPreviewLookDevConfig cfg = makeLookDevConfig();
            MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(
                *m_PreviewScene, cfg, IsPreviewBackdropActive(), m_PreviewLight, m_PreviewFillLight, m_PreviewSky);
        };

        if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::Studio) {
            ClearMatchedSceneLighting();
            m_PreviewEnvironmentFallbackReason.clear();
            applyStudio();
            return;
        }

        if (!MaterialPreviewEnvironment::SyncMatchedSceneLighting(
                m_PreviewScene.get(), m_Scene, m_MatchedEnvEntities, m_HasMatchedSceneLights, m_PreviewEnvironmentFallbackReason)) {
            applyStudio();
            return;
        }
        MaterialPreviewEnvironment::DestroyStudioEnvironmentEntities(
            *m_PreviewScene, m_PreviewLight, m_PreviewFillLight, m_PreviewSky);
    }

    namespace {
        bool DocumentRequestsSubsurface(const MaterialGraphDocument& doc) {
            if (doc.SurfaceType == "Transparent" || doc.SurfaceType == "Additive") return false;
            for (const auto& node : doc.Nodes) {
                if (node.Type != "PBRMasterOutput") continue;
                for (const auto& conn : doc.Connections) {
                    if (conn.To.NodeID == node.ID && conn.To.Pin == "SubsurfaceRadius") {
                        return true;
                    }
                }
                for (const auto& inp : node.Inputs) {
                    if (inp.Name != "SubsurfaceRadius") continue;
                    if (inp.Default && !inp.Default->Components.empty() && inp.Default->Components[0] > 0.0f) {
                        return true;
                    }
                }
            }
            return false;
        }
    }

    SceneRenderSettings MaterialGraphStudioPanel::BuildEffectivePreviewSettings(bool wantsSSS) const {
        MaterialPreviewLookDevConfig cfg{};
        if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene) {
            cfg.Preset = MaterialPreviewPreset::MatchScene;
        } else if (m_PreviewUseHDRISkybox && m_PreviewHDRIPath.empty()) {
            cfg.Preset = MaterialPreviewPreset::OutdoorSky;
        } else if (IsPreviewBackdropActive()) {
            cfg.Preset = MaterialPreviewPreset::Checkerboard;
        } else {
            cfg.Preset = MaterialPreviewPreset::DarkStudio;
        }
        cfg.KeyAzimuthDeg = m_PreviewSunAzimuth;
        cfg.KeyElevationDeg = m_PreviewSunElevation;
        cfg.EnableTessellation = m_PreviewEnableTessellation;
        cfg.AutoTessellation = false;
        cfg.ForceCheckerboardBackdrop = m_PreviewBackdropOverride;
        const SceneRenderSettings* matched = m_HasSceneRenderSettings ? &m_SceneRenderSettings : nullptr;
        SceneRenderSettings settings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            cfg,
            true,
            m_PreviewEnableTessellation,
            wantsSSS,
            IsPreviewBackdropActive(),
            m_HasMatchedSceneLights,
            m_MatchSceneRenderPolicy,
            m_PreviewScene.get(),
            matched);
        if (wantsSSS) {
            settings.EnableSubsurfaceScattering = true;
        }
        return settings;
    }

    void MaterialGraphStudioPanel::RebuildPreviewScene() {
        if (!m_PreviewScene) {
            m_PreviewScene = std::make_shared<Scene>();
        }
        ClearMatchedSceneLighting();
        m_PreviewLight = {};
        m_PreviewFillLight = {};
        m_PreviewSky = {};
        m_PreviewScene->Clear();

        m_PreviewEntity = m_PreviewScene->CreateEntity("StudioPreviewMesh");
        auto& mc = m_PreviewEntity.AddComponent<MeshInstance3D>();
        auto marshalMesh = [&](auto fn) {
            if (m_ImGuiLayer) m_ImGuiLayer->ExecuteOnOwnerThread(std::move(fn));
            else ImGuiLayer::ExecuteOnActiveOwnerThread(std::move(fn));
        };
        marshalMesh([&] {
            switch (m_PreviewMeshType) {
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
                        mc.RHIMeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(mc.AssetPath);
                        break;
                    }
                    [[fallthrough]];
                case PreviewMeshType::Sphere:
                default:
                    mc.AssetPath = "builtin://sphere";
                    mc.RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
                    break;
            }
        });

        SyncPreviewMaterialComponent();

        m_BuiltPreviewBackdrop = IsPreviewBackdropActive();
        if (m_BuiltPreviewBackdrop) {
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

        SyncPreviewEnvironment();
        m_PreviewSceneDirty = false;
    }

    static bool ConfigureHeadlessPreviewTargets(
        std::shared_ptr<RHI::RHIViewTargets>& targets,
        uint32_t width,
        uint32_t height,
        const SceneRenderSettings& settings,
        bool wantsSSS,
        const RenderVolumetricFog* authoredFog,
        const RenderDDGIProbeGrid* authoredDDGI) {
        const auto resolved = RenderBackendPolicy::FromDevice(RHI::RHIDevice::Get().GetCapabilities())
            .ResolveSettings(settings);
        const RenderVolumetricFog* activeFog = (resolved.EnableVolumetricFog && authoredFog && authoredFog->Enabled)
            ? authoredFog : nullptr;
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(resolved, false, true, activeFog);
        ViewTargetContract::ViewTargetPolicyInput targetInput;
        targetInput.Width = width;
        targetInput.Height = height;
        targetInput.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        targetInput.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        targetInput.EnableDepth = true;
        targetInput.OwnPrimary = true;
        targetInput.IsSubCapture = false;
        targetInput.WantsSubsurface = wantsSSS;
        targetInput.VolumetricFog = activeFog;
        targetInput.DDGIProbeGrid = (effective.EnableDDGI && authoredDDGI && authoredDDGI->Enabled)
            ? authoredDDGI : nullptr;
        const RHI::RHIViewTargetDesc targetDesc = ViewTargetContract::BuildViewTargetDesc(effective, targetInput);
        if (!targets || !targets->IsValid() || targets->GetDesc() != targetDesc) {
            auto candidate = std::make_shared<RHI::RHIViewTargets>();
            bool ok = false;
            auto configFn = [&] { ok = candidate->Configure(targetDesc); };
            if (!ImGuiLayer::ExecuteOnActiveOwnerThread(configFn)) {
                ok = candidate->Configure(targetDesc);
            }
            if (!ok) {
                return false;
            }
            targets = std::move(candidate);
        }
        return true;
    }

    void MaterialGraphStudioPanel::EnsurePreviewResources(uint32_t width, uint32_t height) {
        m_PreviewWidth = std::max(1u, width);
        m_PreviewHeight = std::max(1u, height);
        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_ImGuiLayer) {
                if (!m_PreviewRHIViewport) {
                    InitRHI(m_ImGuiLayer);
                } else if (m_PreviewRHIViewport->GetWidth() != m_PreviewWidth ||
                           m_PreviewRHIViewport->GetHeight() != m_PreviewHeight) {
                    m_PreviewRHIViewport->Resize(m_PreviewWidth, m_PreviewHeight);
                }
            } else {
                const auto settings = BuildEffectivePreviewSettings(false);
                const auto authoredFog = m_PreviewScene ? Kite::ExtractVolumetricFog(*m_PreviewScene) : std::nullopt;
                const auto authoredDDGI = m_PreviewScene ? Kite::ExtractDDGIProbeGrid(*m_PreviewScene) : std::nullopt;
                ConfigureHeadlessPreviewTargets(
                    m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings, false,
                    authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr);
            }
        }
    }

    bool MaterialGraphStudioPanel::RenderPreviewToTarget() {
        if (m_PreviewSceneDirty || !m_PreviewScene || m_BuiltPreviewBackdrop != IsPreviewBackdropActive()) {
            RebuildPreviewScene();
        }
        if (!m_PreviewScene) return false;

        SyncPreviewMaterialComponent();
        SyncPreviewEnvironment();

        if (m_PreviewEntity && m_PreviewEntity.HasComponent<TransformComponent>()) {
            auto& tc = m_PreviewEntity.GetComponent<TransformComponent>();
            const glm::mat4 obj = GetPreviewObjectTransform();
            tc.Translation = glm::vec3(obj[3]);
            const glm::vec3 sx(glm::length(glm::vec3(obj[0])),
                               glm::length(glm::vec3(obj[1])),
                               glm::length(glm::vec3(obj[2])));
            tc.Scale = sx;
            const glm::mat3 rot(glm::vec3(obj[0]) / sx.x, glm::vec3(obj[1]) / sx.y, glm::vec3(obj[2]) / sx.z);
            tc.Rotation = glm::normalize(glm::quat_cast(rot));
        }

        const float aspect = (m_PreviewHeight > 0)
            ? (static_cast<float>(m_PreviewWidth) / static_cast<float>(m_PreviewHeight))
            : 1.0f;
        const PerspectiveCamera camera = BuildPreviewCamera(aspect);

        const bool graphWantsSSS = DocumentRequestsSubsurface(m_Session.Document());
        SceneRenderSettings settings = BuildEffectivePreviewSettings(false);
        if (graphWantsSSS) settings.EnableSubsurfaceScattering = true;
        const uint32_t probeSamples = (graphWantsSSS || !m_MatchSceneRenderPolicy || !m_HasSceneRenderSettings)
            ? 1u
            : settings.MSAASamples;
        const bool wantsSSS = graphWantsSSS ||
            (m_MatchSceneRenderPolicy && m_HasSceneRenderSettings && !settings.EnableSubsurfaceScattering
                ? false
                : Kite::SceneRequiresSubsurfacePass(*m_PreviewScene, settings, probeSamples));
        settings = BuildEffectivePreviewSettings(wantsSSS);
        m_LastEffectivePreviewSettings = settings;

        const auto authoredFog = Kite::ExtractVolumetricFog(*m_PreviewScene);
        const auto authoredDDGI = Kite::ExtractDDGIProbeGrid(*m_PreviewScene);

        EnsurePreviewResources(m_PreviewWidth, m_PreviewHeight);

        ViewRequest request;
        request.Kind = RenderViewKind::AssetPreview;
        request.Width = m_PreviewWidth;
        request.Height = m_PreviewHeight;
        request.Camera = camera;
        request.CameraCut = m_PreviewHistoryReset;
        request.DeltaTime = ImGui::GetCurrentContext() ? std::max(1e-4f, ImGui::GetIO().DeltaTime) : (1.0f / 60.0f);
        request.Settings = settings;
        ConfigurePreviewShadows(request, this, m_PreviewMapping.Physical);
        request.Name = "MaterialGraphStudioPreview";
        if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene && m_HasMatchedSceneLights && m_Scene) {
            const auto lifetime = m_Scene->GetLifetime();
            request.ReflectionCaptureSource = RenderWorld::SceneIdentity{
                m_Scene->GetInstanceId(), lifetime ? lifetime->Epoch.load(std::memory_order_relaxed) : 0};
        }

        if (RHI::RHIDevice::Get().IsNativeReady()) {
            if (m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid()) {
                if (!m_PreviewRHIViewport->SetRenderOptions(
                        settings, authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr, wantsSSS)) {
                    m_PreviewDiagnostic = "Studio preview target reconfiguration failed";
                    return false;
                }
                request.ColorTarget = m_PreviewRHIViewport->GetColorTexture();
                request.DepthTarget = m_PreviewRHIViewport->GetDepthTexture();
                request.ViewTargets = m_PreviewRHIViewport->GetTargets();
            } else if (m_HeadlessPreviewTargets && m_HeadlessPreviewTargets->IsValid()) {
                if (!ConfigureHeadlessPreviewTargets(
                        m_HeadlessPreviewTargets, m_PreviewWidth, m_PreviewHeight, settings, wantsSSS,
                        authoredFog ? &*authoredFog : nullptr, authoredDDGI ? &*authoredDDGI : nullptr)) {
                    m_PreviewDiagnostic = "Studio headless preview target reconfiguration failed";
                    return false;
                }
                request.ColorTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Color);
                request.DepthTarget = m_HeadlessPreviewTargets->Get(RHI::RHIViewTarget::Depth);
                request.ViewTargets = m_HeadlessPreviewTargets;
            } else {
                m_PreviewDiagnostic = "Studio preview RHI target unavailable";
                return false;
            }
        } else {
            m_PreviewDiagnostic = "No GPU rendering context available";
            return false;
        }

        RenderWorld previewWorld;
        RenderService::ExtractViewWorld(*m_PreviewScene, request, previewWorld);

        m_LastPreviewResult = {};
        double measuredCpuMs = 0.0;
        auto renderFn = [&] {
            const auto t0 = std::chrono::steady_clock::now();
            m_LastPreviewResult = RenderService::Get().RenderView(std::move(previewWorld), request, m_ActivePreviewGeneration);
            const auto t1 = std::chrono::steady_clock::now();
            measuredCpuMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        };
        if (m_ImGuiLayer) {
            if (!m_ImGuiLayer->ExecuteOnOwnerThread(renderFn)) {
                m_PreviewDiagnostic = "Studio preview owner-thread marshal failed";
                m_LastPreviewRenderCpuMs.reset();
                return false;
            }
        } else if (!ImGuiLayer::ExecuteOnActiveOwnerThread(renderFn)) {
            renderFn();
        }
        m_PreviewDiagnostic = m_LastPreviewResult.ErrorMessage;
        if (m_LastPreviewResult.Success) {
            m_LastPreviewRenderCpuMs = measuredCpuMs;
            m_PreviewHistoryReset = false;
            StampPreviewCompletionToken(m_LastPreviewResult.CompletionToken);
        } else {
            m_LastPreviewRenderCpuMs.reset();
        }
        return m_LastPreviewResult.Success;
    }

    void MaterialGraphStudioPanel::RenderFloatingPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax) {
        const float canvasW = std::max(1.0f, canvasMax.x - canvasMin.x);
        const float canvasH = std::max(1.0f, canvasMax.y - canvasMin.y);
        const float margin = 10.0f;
        const float maxAllowedW = std::max(140.0f, canvasW - margin * 2.0f);
        const float maxAllowedH = std::max(34.0f, canvasH - margin * 2.0f);

        const ImVec2 targetSize = m_PreviewCollapsed
            ? ImVec2(std::min(220.0f, maxAllowedW), std::min(34.0f, maxAllowedH))
            : ImVec2(std::min(288.0f, maxAllowedW), std::min(342.0f, maxAllowedH));
        const ImVec2 overlayPos(std::max(canvasMin.x + margin, canvasMax.x - margin - targetSize.x),
                                std::max(canvasMin.y + margin, canvasMax.y - margin - targetSize.y));

        ImGui::SetCursorScreenPos(overlayPos);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::WithAlpha(EditorTheme::BgElevated, 0.94f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(7.0f, 6.0f));
        if (ImGui::BeginChild("##MGStudioPreviewOverlay", targetSize, ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("3D Preview");
            ImGui::SameLine();
            if (m_IsCompiling) {
                ImGui::TextColored(EditorTheme::AccentPrimaryHover, "[Rev %llu...]",
                                   static_cast<unsigned long long>(m_PendingCompileRevision));
            } else if (m_ActivePreviewGeneration) {
                ImGui::TextColored(m_LastFailedRevision ? EditorTheme::WarningAmber : EditorTheme::PlayGreen,
                                   "[Rev %llu]", static_cast<unsigned long long>(m_ActivePreviewRevision));
            } else if (m_LastFailedRevision) {
                ImGui::TextColored(EditorTheme::ErrorRed, "[Failed rev %llu]",
                                   static_cast<unsigned long long>(*m_LastFailedRevision));
            } else {
                ImGui::TextDisabled("[Idle]");
            }
            const float btnW = 24.0f;
            ImGui::SameLine(std::max(100.0f, ImGui::GetWindowContentRegionMax().x - btnW));
            if (ImGui::Button(m_PreviewCollapsed ? "+##MGPvToggle" : "-##MGPvToggle", ImVec2(btnW, 0.0f))) {
                m_PreviewCollapsed = !m_PreviewCollapsed;
            }

            if (!m_PreviewCollapsed) {
                if (m_PreviewMapping.Draw(m_PreviewMeshType)) m_PreviewSceneDirty = true;
                ImGui::SameLine();
                const char* meshNames[] = {"Sphere", "Cube", "Cylinder", "Plane", "Custom", "Subdiv Plane"};
                int meshIdx = static_cast<int>(m_PreviewMeshType);
                ImGui::SetNextItemWidth(92.0f);
                if (ImGui::Combo("##MGPvMesh", &meshIdx, meshNames, IM_ARRAYSIZE(meshNames))) {
                    const auto nextMesh = static_cast<PreviewMeshType>(meshIdx);
                    if (nextMesh == PreviewMeshType::Custom && m_CustomMeshPath.empty()) {
                        const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                        const std::string picked = FileDialogs::OpenFile("3D Mesh (*.kiteasset;*.obj;*.glb;*.gltf)\0*.kiteasset;*.obj;*.glb;*.gltf\0", root.c_str());
                        if (!picked.empty()) {
                            LoadCustomPreviewMesh(PathFromUtf8(picked));
                        }
                    } else {
                        SetPreviewMeshType(nextMesh);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("...##MGPvMeshPick", ImVec2(24.0f, 0.0f))) {
                    const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                    const std::string picked = FileDialogs::OpenFile("3D Mesh (*.kiteasset;*.obj;*.glb;*.gltf)\0*.kiteasset;*.obj;*.glb;*.gltf\0", root.c_str());
                    if (!picked.empty()) {
                        LoadCustomPreviewMesh(PathFromUtf8(picked));
                    }
                }
                ImGui::SameLine();
                const char* envNames[] = {"Studio", "Sky IBL", "HDRI", "Match Scene"};
                int envIdx = 0;
                if (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene) envIdx = 3;
                else if (m_PreviewUseHDRISkybox && !m_PreviewHDRIPath.empty()) envIdx = 2;
                else if (m_PreviewUseHDRISkybox) envIdx = 1;
                ImGui::SetNextItemWidth(std::max(72.0f, ImGui::GetContentRegionAvail().x - 28.0f));
                if (ImGui::Combo("##MGPvEnv", &envIdx, envNames, 4)) {
                    if (envIdx == 3) {
                        SetPreviewEnvironmentMode(PreviewEnvironmentMode::MatchScene);
                    } else if (envIdx == 2) {
                        const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                        const std::string picked = FileDialogs::OpenFile("HDR Environment (*.hdr;*.exr)\0*.hdr;*.exr\0", root.c_str());
                        if (!picked.empty()) {
                            SetPreviewHDRIPath(PathFromUtf8(picked));
                        } else {
                            SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                            SetPreviewUseHDRISkybox(true);
                        }
                    } else if (envIdx == 1) {
                        m_PreviewHDRIPath.clear();
                        SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                        SetPreviewUseHDRISkybox(true);
                    } else {
                        SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);
                        SetPreviewUseHDRISkybox(false);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("R##MGPvReset", ImVec2(22.0f, 0.0f))) {
                    ResetPreviewCamera();
                }

                bool backdrop = IsPreviewBackdropActive();
                if (ImGui::Checkbox("Backdrop##MGPvBackdrop", &backdrop)) {
                    SetPreviewBackdropOverride(backdrop);
                }
                ImGui::SameLine();
                ImGui::Checkbox("Auto##MGPvAuto", &m_PreviewTurntable);
                ImGui::SameLine();
                ImGui::Checkbox("Tess##MGPvTess", &m_PreviewEnableTessellation);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Enable Nanite micropolygon tessellation for Displacement preview (use Subdiv Plane or Sphere).");
                }

                if (m_PreviewTurntable && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    m_PreviewObjectYaw += ImGui::GetIO().DeltaTime * 30.0f;
                    if (m_PreviewObjectYaw > 360.0f) m_PreviewObjectYaw -= 360.0f;
                }

                const float footerH = 18.0f;
                const ImVec2 availVP = ImGui::GetContentRegionAvail();
                const float vpW = std::max(64.0f, availVP.x);
                const float vpH = std::max(80.0f, availVP.y - footerH - 4.0f);
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const ImVec2 p1(p0.x + vpW, p0.y + vpH);
                ImDrawList* drawList = ImGui::GetWindowDrawList();

                SetPreviewSize(static_cast<uint32_t>(vpW), static_cast<uint32_t>(vpH));
                const bool rendered = (RenderService::Get().IsInitialized() && RenderPreviewToTarget());

                if (m_LastEffectivePreviewSettings.ClearColor.a < 0.5f) {
                    const float tile = 16.0f;
                    for (float y = p0.y; y < p1.y; y += tile) {
                        for (float x = p0.x; x < p1.x; x += tile) {
                            const int cx = static_cast<int>((x - p0.x) / tile);
                            const int cy = static_cast<int>((y - p0.y) / tile);
                            const ImU32 col = ((cx + cy) % 2 == 0) ? IM_COL32(118, 118, 118, 255) : IM_COL32(64, 64, 64, 255);
                            drawList->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + tile, p1.x), std::min(y + tile, p1.y)), col);
                        }
                    }
                } else {
                    drawList->AddRectFilled(p0, p1, IM_COL32(20, 22, 26, 255));
                }

                if (rendered && RHI::RHIDevice::Get().IsNativeReady() &&
                    m_PreviewRHIViewport && m_PreviewRHIViewport->IsValid() &&
                    m_PreviewRHIViewport->GetImTextureID() != 0) {
                    const glm::vec2 uv0 = m_PreviewRHIViewport->GetUV0();
                    const glm::vec2 uv1 = m_PreviewRHIViewport->GetUV1();
                    drawList->AddImage(
                        static_cast<ImTextureID>(m_PreviewRHIViewport->GetImTextureID()),
                        p0, p1, ImVec2(uv0.x, uv0.y), ImVec2(uv1.x, uv1.y));
                } else {
                    const char* msg = RHI::RHIDevice::Get().IsNativeReady() ? "Preview initializing..." : "GPU Preview unavailable";
                    const ImVec2 sz = ImGui::CalcTextSize(msg);
                    drawList->AddText(ImVec2(p0.x + (vpW - sz.x) * 0.5f, p0.y + (vpH - sz.y) * 0.5f),
                                      IM_COL32(215, 220, 228, 255), msg);
                }

                ImGui::SetCursorScreenPos(p0);
                ImGui::InvisibleButton("##MGPreviewSurface", ImVec2(vpW, vpH),
                                       ImGuiButtonFlags_MouseButtonLeft |
                                       ImGuiButtonFlags_MouseButtonMiddle |
                                       ImGuiButtonFlags_MouseButtonRight);
                const bool hovered = ImGui::IsItemHovered();
                const bool active = ImGui::IsItemActive();
                if (hovered) {
                    const float wheel = ImGui::GetIO().MouseWheel;
                    if (wheel != 0.0f) {
                        m_PreviewZoom = std::clamp(m_PreviewZoom - wheel * 0.12f, 0.25f, 4.0f);
                    }
                }
                if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                    const ImVec2 delta = ImGui::GetIO().MouseDelta;
                    const bool orbitLight = ImGui::IsKeyDown(ImGuiKey_L) || ImGui::GetIO().KeyCtrl;
                    if (orbitLight && m_PreviewEnvironmentMode == PreviewEnvironmentMode::Studio) {
                        SetPreviewSun(m_PreviewSunAzimuth + delta.x * 0.75f, m_PreviewSunElevation - delta.y * 0.55f);
                    } else {
                        m_PreviewObjectYaw += delta.x * 0.75f;
                        m_PreviewObjectPitch = std::clamp(m_PreviewObjectPitch + delta.y * 0.75f, -85.0f, 85.0f);
                    }
                }
                if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                    const ImVec2 delta = ImGui::GetIO().MouseDelta;
                    const float cy = glm::radians(m_PreviewYaw);
                    const float cp = glm::radians(m_PreviewPitch);
                    const glm::vec3 right(std::cos(cy), 0.0f, -std::sin(cy));
                    const glm::vec3 up(-std::sin(cp) * std::sin(cy), std::cos(cp), -std::sin(cp) * std::cos(cy));
                    m_PreviewPanOffset += (right * delta.x - up * delta.y) * 0.005f * m_PreviewMaxDim;
                }

                const std::string& statusNote = !m_PreviewEnvironmentFallbackReason.empty()
                    ? m_PreviewEnvironmentFallbackReason
                    : m_PreviewDiagnostic;
                if (!statusNote.empty()) {
                    ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.35f, 1.0f), "%s", statusNote.c_str());
                } else {
                    const auto& er = m_LastPreviewResult.EffectiveRoute;
                    MaterialPreviewLookDevConfig cfg{};
                    cfg.Preset = (m_PreviewEnvironmentMode == PreviewEnvironmentMode::MatchScene)
                        ? MaterialPreviewPreset::MatchScene
                        : (m_PreviewUseHDRISkybox && m_PreviewHDRIPath.empty() ? MaterialPreviewPreset::OutdoorSky : MaterialPreviewPreset::DarkStudio);
                    if (!m_PreviewHDRIPath.empty()) cfg.CustomHDRIPath = PathToUtf8(m_PreviewHDRIPath);
                    const auto telem = MaterialPreviewEnvironment::BuildTelemetrySummary(
                        cfg, m_PreviewEnableTessellation, nullptr, er, m_HasMatchedSceneLights, 0u);
                    ImGui::TextDisabled("%s | %s | %s",
                                        telem.RouteLabel.c_str(),
                                        telem.IBLLabel.c_str(),
                                        telem.ReliefLabel.c_str());
                }
                if (ImGui::IsItemHovered()) {
                    const auto& er = m_LastPreviewResult.EffectiveRoute;
                    ImGui::BeginTooltip();
                    if (!er.EffectiveGeometryRoute.empty()) {
                        ImGui::Text("Route: %s | Lighting: %s | Material: %s",
                                    er.EffectiveGeometryRoute.c_str(),
                                    er.EffectiveLightingRoute.c_str(),
                                    er.EffectiveMaterialRoute.c_str());
                        ImGui::Text("Probes: %s (%s) | Decals: %s",
                                    er.EffectiveProbeStorageMode.c_str(),
                                    er.ProbeStorageSummary.c_str(),
                                    er.EffectiveDecalRoute.c_str());
                    }
                    DecalMaterialEligibility elig{};
                    std::string decalSummary;
                    const bool eligOk = EvaluateCurrentDecalEligibility(elig, &decalSummary);
                    ImGui::TextColored(
                        eligOk ? ImVec4(0.46f, 0.86f, 0.56f, 1.0f) : ImVec4(0.96f, 0.62f, 0.34f, 1.0f),
                        "Decal: %s", decalSummary.c_str());
                    ImGui::EndTooltip();
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }


} // namespace Kite
