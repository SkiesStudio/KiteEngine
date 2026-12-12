#include "EditorServicePreamble.hpp"
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/MaterialInstance.hpp>

void EditorLayer::OpenUICanvasDesigner(const std::filesystem::path& path) {
    if (!path.empty()) {
        const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
        if (auto* existing = FindWorkspaceTabByPath(WorkspaceTabKind::CanvasStudio, resolved)) {
            m_ActiveWorkspaceTabID = existing->TabID;
            m_LastActiveStudioTabID = existing->TabID;
            if (existing->CanvasPanel) existing->CanvasPanel->SetOpen(true);
            return;
        }
        WorkspaceTab& targetTab = AcquireTargetCanvasStudioTab();
        if (targetTab.CanvasPanel) {
            targetTab.CanvasPanel->OpenDocument(resolved);
        }
        return;
    }
    AcquireTargetCanvasStudioTab();
}


namespace {
    struct WorkspaceTabVisualTraits {
        const char* DomainLabel;
        Kite::EditorIconId IconId;
        ImVec4 AccentColor;
        const char* DocumentKeyPrefix;
    };

    WorkspaceTabVisualTraits GetWorkspaceTabTraits(EditorLayer::WorkspaceTabKind kind) {
        switch (kind) {
            case EditorLayer::WorkspaceTabKind::Scene:
                return {"Scene", Kite::EditorIconId::Globe, Kite::EditorTheme::AccentPrimary, "scene"};
            case EditorLayer::WorkspaceTabKind::MaterialGraph:
                return {"Material Graph", Kite::EditorIconId::Material, Kite::EditorTheme::AccentPrimary, "material-graph"};
            case EditorLayer::WorkspaceTabKind::CanvasStudio:
                return {"UI Canvas", Kite::EditorIconId::UICanvas, Kite::EditorTheme::AccentPrimary, "canvas-studio"};
            case EditorLayer::WorkspaceTabKind::VFX:
                return {"VFX", Kite::EditorIconId::VFX, Kite::EditorTheme::AccentPrimary, "vfx-studio"};
            case EditorLayer::WorkspaceTabKind::Animation:
                return {"Animation", Kite::EditorIconId::Animation, Kite::EditorTheme::AccentPrimary, "animation-studio"};
        }
        return {"Studio", Kite::EditorIconId::Layout, Kite::EditorTheme::AccentPrimary, "studio"};
    }
}

EditorLayer::WorkspaceTab* EditorLayer::FindWorkspaceTab(uint64_t tabID) {
    if (tabID == 0) return nullptr;
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.TabID == tabID) return &tab;
    }
    return nullptr;
}

const EditorLayer::WorkspaceTab* EditorLayer::FindWorkspaceTab(uint64_t tabID) const {
    if (tabID == 0) return nullptr;
    for (const auto& tab : m_WorkspaceTabs) {
        if (tab.TabID == tabID) return &tab;
    }
    return nullptr;
}

EditorLayer::WorkspaceTab* EditorLayer::FindWorkspaceTabByPath(WorkspaceTabKind kind, const std::filesystem::path& path) {
    if (path.empty()) return nullptr;
    std::error_code ec1, ec2, ecEq;
    const auto targetCanon = std::filesystem::weakly_canonical(path, ec1);
    const auto targetNorm = ec1 ? path.lexically_normal() : targetCanon;

    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind != kind) continue;
        if (kind == WorkspaceTabKind::Animation && tab.AnimationPanel && tab.AnimationPanel->HasOpenAssetPath(path)) {
            return &tab;
        }
        const auto current = GetWorkspaceTabPath(tab);
        if (!current.has_value() || current->empty()) continue;
        if (std::filesystem::equivalent(*current, path, ecEq) && !ecEq) {
            return &tab;
        }
        const auto curCanon = std::filesystem::weakly_canonical(*current, ec2);
        const auto curNorm = ec2 ? current->lexically_normal() : curCanon;
        if (curNorm == targetNorm) {
            return &tab;
        }
    }
    return nullptr;
}

EditorLayer::WorkspaceTab* EditorLayer::FindCompatibleAnimationTab(const std::filesystem::path& path) {
    const std::string pathStr = Kite::PathToUtf8(path);
    const auto kind = Kite::AssetDSL::PeekAssetKindFromFile(pathStr);
    std::string skelRef;
    std::string rigSig;
    if (kind == Kite::AssetKind::Skeleton) {
        Kite::SkeletonDefinition def;
        if (Kite::AnimationAssetCodec::LoadSkeleton(pathStr, def)) {
            for (auto& tab : m_WorkspaceTabs) {
                if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel &&
                    tab.AnimationPanel->MatchesRigContext(path, def.CompatibilitySignature)) {
                    return &tab;
                }
            }
        }
        return nullptr;
    } else if (kind == Kite::AssetKind::SkeletalMesh) {
        Kite::SkeletalMeshDefinition def;
        if (Kite::AnimationAssetCodec::LoadSkeletalMesh(pathStr, def)) skelRef = def.SkeletonRef;
    } else if (kind == Kite::AssetKind::AnimationClip) {
        Kite::AnimationClipDefinition def;
        if (Kite::AnimationAssetCodec::LoadAnimationClip(pathStr, def)) {
            skelRef = def.SkeletonRef;
            rigSig = def.CompatibilitySignature;
        }
    } else if (kind == Kite::AssetKind::AnimatorController) {
        Kite::AnimatorControllerDefinition def;
        if (Kite::AnimationAssetCodec::LoadAnimatorController(pathStr, def)) {
            skelRef = def.SkeletonRef;
            rigSig = def.CompatibilitySignature;
        }
    } else if (kind == Kite::AssetKind::AnimationRetargetProfile) {
        Kite::AnimationRetargetProfileDefinition def;
        if (Kite::AnimationAssetCodec::LoadRetargetProfile(pathStr, def)) {
            skelRef = def.TargetSkeletonRef;
            rigSig = def.TargetRigSignature;
        }
    }
    if (skelRef.empty() && rigSig.empty()) return nullptr;
    const std::string resolvedSkel = skelRef.empty() ? std::string{} : Kite::ResolveAnimationReference(skelRef, pathStr);
    const std::filesystem::path skelPath = resolvedSkel.empty()
        ? (skelRef.empty() ? std::filesystem::path{} : Kite::FileSystem::ResolveAssetPath(Kite::PathFromUtf8(skelRef)))
        : Kite::PathFromUtf8(resolvedSkel);
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel &&
            tab.AnimationPanel->MatchesRigContext(skelPath, rigSig)) {
            return &tab;
        }
    }
    return nullptr;
}

EditorLayer::WorkspaceTab& EditorLayer::CreateMaterialGraphTab(bool activate) {
    WorkspaceTab tab;
    tab.TabID = m_NextWorkspaceTabID++;
    tab.Kind = WorkspaceTabKind::MaterialGraph;
    tab.MaterialPanel = std::make_unique<Kite::MaterialGraphStudioPanel>();
    if (m_ImGuiLayer) {
        tab.MaterialPanel->InitRHI(m_ImGuiLayer);
    }
    tab.MaterialPanel->SetSceneContext(m_Scene.get(), &m_SerializerContext);
    tab.MaterialPanel->SetSceneRenderSettings(m_LastRenderSettings);
    tab.MaterialPanel->SetOnPublishedCallback([this](const std::filesystem::path&) {
        m_ContentBrowserPanel.RefreshThumbnails();
        if (!m_AssetPreviewPanel.GetCurrentAsset().empty()) {
            m_AssetPreviewPanel.SetAsset(m_AssetPreviewPanel.GetCurrentAsset());
        }
    });
    tab.MaterialPanel->SetOpen(true);

    m_WorkspaceTabs.push_back(std::move(tab));
    auto& ref = m_WorkspaceTabs.back();
    if (activate) {
        m_ActiveWorkspaceTabID = ref.TabID;
        m_LastActiveStudioTabID = ref.TabID;
    }
    return ref;
}

EditorLayer::WorkspaceTab& EditorLayer::AcquireTargetMaterialGraphTab() {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::MaterialGraph && tab.MaterialPanel &&
            !tab.MaterialPanel->GetCurrentPath().has_value() && !tab.MaterialPanel->IsDirty() &&
            tab.MaterialPanel->Session().WorkingRevision() == 0) {
            m_ActiveWorkspaceTabID = tab.TabID;
            m_LastActiveStudioTabID = tab.TabID;
            tab.MaterialPanel->SetOpen(true);
            return tab;
        }
    }
    return CreateMaterialGraphTab(true);
}

EditorLayer::WorkspaceTab& EditorLayer::CreateCanvasStudioTab(bool activate) {
    WorkspaceTab tab;
    tab.TabID = m_NextWorkspaceTabID++;
    tab.Kind = WorkspaceTabKind::CanvasStudio;
    tab.CanvasPanel = std::make_unique<Kite::UICanvasDesignerPanel>();
    if (m_ImGuiLayer) {
        tab.CanvasPanel->SetImGuiLayer(m_ImGuiLayer);
    }
    tab.CanvasPanel->SetOnSavedCallback([this](const std::filesystem::path& savedPath,
                                               const std::shared_ptr<const Kite::UIDocumentDef>& def) {
        SyncSavedCanvasToEditorScene(savedPath, def);
        m_ContentBrowserPanel.RefreshThumbnails();
    });
    auto& gizmoSettings = tab.CanvasPanel->GetGizmo().GetSettings();
    gizmoSettings.SnapToGrid = m_UI2DSnapEnabled;
    gizmoSettings.SnapIsPercentage = m_UI2DSnapIsPercentage;
    gizmoSettings.SnapIncrement = m_UI2DSnapPixel;
    gizmoSettings.SnapPercent = m_UI2DSnapPercent;
    tab.CanvasPanel->SetOpen(true);

    m_WorkspaceTabs.push_back(std::move(tab));
    auto& ref = m_WorkspaceTabs.back();
    if (activate) {
        m_ActiveWorkspaceTabID = ref.TabID;
        m_LastActiveStudioTabID = ref.TabID;
    }
    return ref;
}

EditorLayer::WorkspaceTab& EditorLayer::AcquireTargetCanvasStudioTab() {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::CanvasStudio && tab.CanvasPanel &&
            tab.CanvasPanel->GetCurrentPath().empty() && !tab.CanvasPanel->IsDirty() &&
            tab.CanvasPanel->GetSession().WorkingRevision() == 0) {
            m_ActiveWorkspaceTabID = tab.TabID;
            m_LastActiveStudioTabID = tab.TabID;
            tab.CanvasPanel->SetOpen(true);
            return tab;
        }
    }
    return CreateCanvasStudioTab(true);
}

EditorLayer::WorkspaceTab& EditorLayer::CreateAnimationStudioTab(bool activate) {
    WorkspaceTab tab;
    tab.TabID = m_NextWorkspaceTabID++;
    tab.Kind = WorkspaceTabKind::Animation;
    tab.AnimationPanel = std::make_unique<Kite::AnimationStudioPanel>();
    if (m_ImGuiLayer) {
        tab.AnimationPanel->InitRHI(m_ImGuiLayer);
    }
    tab.AnimationPanel->SetSceneContext(m_Scene.get(), &m_SerializerContext);
    tab.AnimationPanel->SetSceneRenderSettings(m_LastRenderSettings);
    tab.AnimationPanel->SetOnPublishedCallback([this](const std::filesystem::path&) {
        m_ContentBrowserPanel.RefreshThumbnails();
    });
    tab.AnimationPanel->SetOpen(true);

    m_WorkspaceTabs.push_back(std::move(tab));
    auto& ref = m_WorkspaceTabs.back();
    if (activate) {
        m_ActiveWorkspaceTabID = ref.TabID;
        m_LastActiveStudioTabID = ref.TabID;
    }
    return ref;
}

EditorLayer::WorkspaceTab& EditorLayer::AcquireTargetAnimationStudioTab() {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel &&
            tab.AnimationPanel->GetSkeleton() == nullptr &&
            !tab.AnimationPanel->GetActiveDocumentPath().has_value() &&
            !tab.AnimationPanel->IsDirty()) {
            m_ActiveWorkspaceTabID = tab.TabID;
            m_LastActiveStudioTabID = tab.TabID;
            tab.AnimationPanel->SetOpen(true);
            return tab;
        }
    }
    return CreateAnimationStudioTab(true);
}

EditorLayer::WorkspaceTab& EditorLayer::CreateVFXStudioTab(bool activate) {
    WorkspaceTab tab;
    tab.TabID = m_NextWorkspaceTabID++;
    tab.Kind = WorkspaceTabKind::VFX;
    tab.VFXPanel = std::make_unique<Kite::VFXStudioPanel>();
    if (m_ImGuiLayer) {
        tab.VFXPanel->InitRHI(m_ImGuiLayer);
    }
    tab.VFXPanel->SetSceneContext(m_Scene.get());
    tab.VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
    tab.VFXPanel->SetSceneRenderSettings(m_LastRenderSettings);
    tab.VFXPanel->SetOnPublishedCallback([this](const std::filesystem::path& savedPath) {
        m_ContentBrowserPanel.RefreshThumbnails();
        if (m_Scene && !savedPath.empty()) {
            std::string relPath;
            const std::string pathArg = Kite::FileSystem::MakeAssetReference(savedPath, relPath)
                ? relPath : Kite::PathToUtf8(savedPath);
            Kite::ParticleEffectDefinition reloadedDef;
            uint64_t identityUUID = 0;
            if (Kite::VFXAssetCodec::LoadFromFile(Kite::PathToUtf8(savedPath), reloadedDef, &identityUUID, nullptr, false)) {
                m_Scene->GetVFXSystem().ReloadAsset(
                    *m_Scene,
                    identityUUID != 0 ? Kite::UUID(identityUUID) : Kite::UUID(0),
                    pathArg,
                    nullptr);
            }
        }
    });
    tab.VFXPanel->SetOpen(true);

    m_WorkspaceTabs.push_back(std::move(tab));
    auto& ref = m_WorkspaceTabs.back();
    if (activate) {
        m_ActiveWorkspaceTabID = ref.TabID;
        m_LastActiveStudioTabID = ref.TabID;
    }
    return ref;
}

EditorLayer::WorkspaceTab& EditorLayer::AcquireTargetVFXStudioTab() {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::VFX && tab.VFXPanel &&
            !tab.VFXPanel->GetCurrentPath().has_value() &&
            !tab.VFXPanel->IsDirty()) {
            m_ActiveWorkspaceTabID = tab.TabID;
            m_LastActiveStudioTabID = tab.TabID;
            tab.VFXPanel->SetOpen(true);
            return tab;
        }
    }
    return CreateVFXStudioTab(true);
}

void EditorLayer::OpenVFXEntity(Kite::Entity entity) {
    if (!entity || !entity.HasComponent<Kite::VFXComponent>()) {
        return;
    }
    const auto& vfx = entity.GetComponent<Kite::VFXComponent>();
    if (vfx.BindingMode == Kite::VFXBindingMode::Reference && !vfx.AssetPath.empty()) {
        const auto resolved = Kite::FileSystem::ResolveAssetPath(Kite::PathFromUtf8(vfx.AssetPath));
        if (auto* existing = FindWorkspaceTabByPath(WorkspaceTabKind::VFX, resolved); existing && existing->VFXPanel) {
            m_ActiveWorkspaceTabID = existing->TabID;
            m_LastActiveStudioTabID = existing->TabID;
            existing->VFXPanel->SetSceneContext(m_Scene.get());
            existing->VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
            existing->VFXPanel->SetSelectedEntity(entity);
            return;
        }
        WorkspaceTab& targetTab = AcquireTargetVFXStudioTab();
        if (targetTab.VFXPanel) {
            targetTab.VFXPanel->OpenDocument(Kite::PathToUtf8(resolved));
            targetTab.VFXPanel->SetSelectedEntity(entity);
        }
        return;
    }
    WorkspaceTab& targetTab = AcquireTargetVFXStudioTab();
    if (targetTab.VFXPanel) {
        targetTab.VFXPanel->SetSceneContext(m_Scene.get());
        targetTab.VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
        targetTab.VFXPanel->OpenEntityEffect(entity);
    }
}

void EditorLayer::ActivateOrCreateWorkspaceTab(WorkspaceTabKind kind) {
    if (auto* lastTab = FindWorkspaceTab(m_LastActiveStudioTabID); lastTab && lastTab->Kind == kind) {
        m_ActiveWorkspaceTabID = lastTab->TabID;
        return;
    }
    for (const auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == kind) {
            m_ActiveWorkspaceTabID = tab.TabID;
            m_LastActiveStudioTabID = tab.TabID;
            return;
        }
    }
    if (kind == WorkspaceTabKind::MaterialGraph) {
        CreateMaterialGraphTab(true);
    } else if (kind == WorkspaceTabKind::CanvasStudio) {
        CreateCanvasStudioTab(true);
    } else if (kind == WorkspaceTabKind::Animation) {
        CreateAnimationStudioTab(true);
    } else if (kind == WorkspaceTabKind::VFX) {
        CreateVFXStudioTab(true);
    }
}

void EditorLayer::OpenFlatMaterialInStudioTab(const std::filesystem::path& path, const Kite::MaterialComponent* component) {
    Kite::MaterialComponent resolvedMat;
    if (component) {
        resolvedMat = *component;
    } else if (!path.empty()) {
        Kite::SceneHierarchyPanel::LoadMaterialAsset(path, resolvedMat);
    }

    const std::string baseName = !path.empty() ? Kite::PathToUtf8(path.stem()) : "EntityMaterial";
    const std::string graphName = baseName + "_Graph";

    Kite::MaterialGraphSession seeder;
    seeder.NewDocument(graphName);
    seeder.SetDocumentSettings({
        graphName,
        "DefaultLit",
        Kite::SurfaceTypeToString(resolvedMat.SurfaceType),
        Kite::CullModeToString(resolvedMat.CullMode),
        resolvedMat.DepthWrite
    });

    const bool hasRelief =
        resolvedMat.UseHeightMap && !resolvedMat.HeightPath.empty() &&
        resolvedMat.ReliefMode != Kite::MaterialReliefMode::None;
    const bool hasDisplacement = hasRelief && resolvedMat.DisplacementMagnitude > 1e-5f;
    const bool needsOpacity = resolvedMat.SurfaceType != Kite::SurfaceType::Opaque;
    if (needsOpacity || hasRelief) {
        if (const auto* masterDef = seeder.Registry().Find("PBRMasterOutput")) {
            size_t bestSig = 0;
            size_t bestPinCount = SIZE_MAX;
            for (size_t i = 0; i < masterDef->Signatures.size(); ++i) {
                const auto& sig = masterDef->Signatures[i];
                auto hasPin = [&](std::string_view n) {
                    return std::any_of(sig.Inputs.begin(), sig.Inputs.end(),
                        [&](const auto& pin) { return pin.Name == n; });
                };
                if (needsOpacity && !hasPin("Opacity")) continue;
                if (hasRelief && (!hasPin("PixelDepthOffset") || !hasPin("Displacement"))) continue;
                if (sig.Inputs.size() < bestPinCount) {
                    bestPinCount = sig.Inputs.size();
                    bestSig = i;
                }
            }
            if (bestPinCount != SIZE_MAX) {
                seeder.SetNodeSignature(1, bestSig);
            }
        }
    }

    const bool usesORM =
        (resolvedMat.TextureMode == Kite::TextureMode::PackedORM || resolvedMat.UseORMMap) &&
        !resolvedMat.ORMPath.empty();
    const bool usesAlbedoMap = resolvedMat.UseAlbedoMap && !resolvedMat.AlbedoPath.empty();
    const bool usesNormalMap = resolvedMat.UseNormalMap && !resolvedMat.NormalPath.empty();
    const bool usesMetallicMap = !usesORM && resolvedMat.UseMetallicMap && !resolvedMat.MetallicPath.empty();
    const bool usesRoughnessMap = !usesORM && resolvedMat.UseRoughnessMap && !resolvedMat.RoughnessPath.empty();
    const bool usesAOMap = !usesORM && resolvedMat.UseAOMap && !resolvedMat.AOPath.empty();
    const bool hasEmission =
        resolvedMat.EmissionIntensity > 0.001f &&
        (resolvedMat.EmissionColor.r > 0.001f ||
         resolvedMat.EmissionColor.g > 0.001f ||
         resolvedMat.EmissionColor.b > 0.001f);
    const bool usesEmissiveMap = hasEmission && resolvedMat.UseEmissiveMap && !resolvedMat.EmissivePath.empty();
    const bool anyTexture =
        usesAlbedoMap || usesORM || usesMetallicMap || usesRoughnessMap || usesNormalMap || usesAOMap || usesEmissiveMap || hasRelief;

    constexpr float kSourceX = 160.0f;
    constexpr float kHelperX = 440.0f;
    constexpr float kPostHelperX = 650.0f;
    constexpr float kTextureStepY = 140.0f;
    constexpr float kConstStepY = 90.0f;

    std::optional<Kite::MaterialGraphEndpoint> baseUvPin;
    std::optional<Kite::MaterialGraphEndpoint> uvSourcePin;
    std::optional<Kite::MaterialGraphEndpoint> pomShadowPin;
    if (anyTexture) {
        const bool customUV =
            std::abs(resolvedMat.UVScale.x - 1.0f) > 1e-4f ||
            std::abs(resolvedMat.UVScale.y - 1.0f) > 1e-4f ||
            std::abs(resolvedMat.UVOffset.x) > 1e-4f ||
            std::abs(resolvedMat.UVOffset.y) > 1e-4f;
        const uint64_t uvNodeID = seeder.AddNode("InputUV", {customUV ? -340.0f : -200.0f, 200.0f});
        uvSourcePin = Kite::MaterialGraphEndpoint{uvNodeID, "uv"};
        if (customUV) {
            const uint64_t tilingID = seeder.AddNode("TilingAndOffset", {-180.0f, 200.0f});
            seeder.SetPinDefault(tilingID, "tiling", Kite::MaterialValue{
                Kite::MaterialValueType::Float2, {resolvedMat.UVScale.x, resolvedMat.UVScale.y}});
            seeder.SetPinDefault(tilingID, "offset", Kite::MaterialValue{
                Kite::MaterialValueType::Float2, {resolvedMat.UVOffset.x, resolvedMat.UVOffset.y}});
            seeder.ConnectPins(*uvSourcePin, {tilingID, "uv"});
            uvSourcePin = Kite::MaterialGraphEndpoint{tilingID, "uv"};
        }
        baseUvPin = uvSourcePin;
        if (hasRelief) {
            const uint64_t pomID = seeder.AddNode("ParallaxOcclusionMapping", {-20.0f, 200.0f});
            seeder.SetNodeProperty(pomID, "texturePath", resolvedMat.HeightPath);
            seeder.SetNodeProperty(pomID, "colorSpace", std::string("Linear"));
            seeder.SetNodeProperty(pomID, "sampler", std::string("LinearRepeat"));
            seeder.SetNodeProperty(pomID, "fallback", std::string("White"));
            seeder.SetPinDefault(pomID, "heightScale", Kite::MaterialValue{Kite::MaterialValueType::Float, {resolvedMat.HeightScale}});
            seeder.SetPinDefault(pomID, "minSteps", Kite::MaterialValue{Kite::MaterialValueType::Float, {static_cast<float>(resolvedMat.ParallaxMinSteps)}});
            seeder.SetPinDefault(pomID, "maxSteps", Kite::MaterialValue{Kite::MaterialValueType::Float, {static_cast<float>(resolvedMat.ParallaxMaxSteps)}});
            seeder.SetPinDefault(pomID, "referencePlane", Kite::MaterialValue{Kite::MaterialValueType::Float, {resolvedMat.ParallaxReferencePlane}});
            seeder.SetPinDefault(pomID, "selfShadowStrength", Kite::MaterialValue{Kite::MaterialValueType::Float, {resolvedMat.POMSelfShadowStrength}});
            seeder.ConnectPins(*uvSourcePin, {pomID, "uv"});
            seeder.ConnectPins({pomID, "worldDepthOffset"}, {1, "PixelDepthOffset"});
            uvSourcePin = Kite::MaterialGraphEndpoint{pomID, "uv"};
            pomShadowPin = Kite::MaterialGraphEndpoint{pomID, "shadowFactor"};
        }
    }

    bool usedPostHelperColumn = false;
    auto addFloatConst = [&](float val, float x, float y) -> uint64_t {
        const uint64_t id = seeder.AddNode("Constant", {x, y});
        seeder.SetNodeProperty(id, "value", Kite::MaterialValue{Kite::MaterialValueType::Float, {val}});
        return id;
    };
    auto addVec3Const = [&](const glm::vec3& val, float x, float y) -> uint64_t {
        const uint64_t id = seeder.AddNode("Constant", {x, y});
        seeder.SetNodeProperty(id, "value", Kite::MaterialValue{
            Kite::MaterialValueType::Float3, {val.x, val.y, val.z}});
        return id;
    };
    auto addTexture = [&](const std::string& texPath, const char* colorSpace, float y) -> uint64_t {
        const uint64_t id = seeder.AddNode("SampleTexture2D", {kSourceX, y});
        seeder.SetNodeProperty(id, "texturePath", texPath);
        seeder.SetNodeProperty(id, "colorSpace", std::string(colorSpace));
        seeder.SetNodeProperty(id, "sampler", std::string("LinearRepeat"));
        if (uvSourcePin) {
            seeder.ConnectPins(*uvSourcePin, {id, "uv"});
        }
        return id;
    };
    auto addGrayscaleTexture = [&](const std::string& texPath, float y) -> Kite::MaterialGraphEndpoint {
        const uint64_t texID = addTexture(texPath, "Linear", y);
        const uint64_t splitID = seeder.AddNode("Split", {kHelperX, y});
        seeder.ConnectPins({texID, "rgb"}, {splitID, "in"});
        return Kite::MaterialGraphEndpoint{splitID, "r"};
    };
    auto wireWeightedScalar = [&](const Kite::MaterialGraphEndpoint& srcPin, float weight, float helperX, float y,
                                  const char* masterPin) {
        if (std::abs(weight - 1.0f) <= 1e-3f) {
            seeder.ConnectPins(srcPin, {1, masterPin});
            return;
        }
        if (helperX >= kPostHelperX) usedPostHelperColumn = true;
        const uint64_t mulID = seeder.AddNode("Multiply", {helperX, y});
        seeder.ConnectPins(srcPin, {mulID, "a"});
        seeder.SetPinDefault(mulID, "b", Kite::MaterialValue{Kite::MaterialValueType::Float, {weight}});
        seeder.ConnectPins({mulID, "result"}, {1, masterPin});
    };
    auto wireWeightedAO = [&](const Kite::MaterialGraphEndpoint& srcPin, float aoStrength, float helperX, float y) {
        if (aoStrength >= 0.999f) {
            seeder.ConnectPins(srcPin, {1, "AO"});
            return;
        }
        if (helperX >= kPostHelperX) usedPostHelperColumn = true;
        const uint64_t lerpID = seeder.AddNode("Lerp", {helperX, y});
        seeder.SetPinDefault(lerpID, "a", Kite::MaterialValue{Kite::MaterialValueType::Float, {1.0f}});
        seeder.ConnectPins(srcPin, {lerpID, "b"});
        seeder.SetPinDefault(lerpID, "alpha", Kite::MaterialValue{Kite::MaterialValueType::Float, {aoStrength}});
        seeder.ConnectPins({lerpID, "result"}, {1, "AO"});
    };
    auto wireWeightedTint = [&](const Kite::MaterialGraphEndpoint& srcRgbPin, const glm::vec3& tint, float& y,
                                const char* masterPin) {
        if (std::abs(tint.r - 1.0f) <= 1e-3f &&
            std::abs(tint.g - 1.0f) <= 1e-3f &&
            std::abs(tint.b - 1.0f) <= 1e-3f) {
            seeder.ConnectPins(srcRgbPin, {1, masterPin});
            return;
        }
        const uint64_t mulID = seeder.AddNode("Multiply", {kHelperX, y});
        const uint64_t tintID = addVec3Const(tint, kSourceX, y + kConstStepY);
        seeder.ConnectPins(srcRgbPin, {mulID, "a"});
        seeder.ConnectPins({tintID, "value"}, {mulID, "b"});
        seeder.ConnectPins({mulID, "result"}, {1, masterPin});
        y += kConstStepY;
    };

    float nextY = 60.0f;

    if (usesAlbedoMap) {
        const uint64_t texID = addTexture(resolvedMat.AlbedoPath, "sRGB", nextY);
        wireWeightedTint({texID, "rgb"}, glm::vec3(resolvedMat.AlbedoColor), nextY, "BaseColor");
        if (resolvedMat.SurfaceType != Kite::SurfaceType::Opaque) {
            wireWeightedScalar({texID, "a"}, resolvedMat.AlbedoColor.a, kHelperX, nextY + 70.0f, "Opacity");
        }
        nextY += kTextureStepY;
    } else {
        const uint64_t albedoID = addVec3Const(glm::vec3(resolvedMat.AlbedoColor), kSourceX, nextY);
        seeder.ConnectPins({albedoID, "value"}, {1, "BaseColor"});
        nextY += kConstStepY;
        if (resolvedMat.SurfaceType != Kite::SurfaceType::Opaque && resolvedMat.AlbedoColor.a < 0.999f) {
            const uint64_t opacityID = addFloatConst(resolvedMat.AlbedoColor.a, kSourceX, nextY);
            seeder.ConnectPins({opacityID, "value"}, {1, "Opacity"});
            nextY += kConstStepY;
        }
    }

    if (usesORM) {
        const uint64_t ormTexID = addTexture(resolvedMat.ORMPath, "Linear", nextY);
        const uint64_t splitID = seeder.AddNode("Split", {kHelperX, nextY});
        seeder.ConnectPins({ormTexID, "rgb"}, {splitID, "in"});
        wireWeightedScalar({splitID, "b"}, resolvedMat.Metallic, kPostHelperX, nextY - 20.0f, "Metallic");
        wireWeightedScalar({splitID, "g"}, resolvedMat.Roughness, kPostHelperX, nextY + 60.0f, "Roughness");
        wireWeightedAO({splitID, "r"}, resolvedMat.AOStrength, kPostHelperX, nextY + 140.0f);
        nextY += kTextureStepY + (usedPostHelperColumn ? 80.0f : 0.0f);
    } else {
        if (usesMetallicMap) {
            const auto metallicPin = addGrayscaleTexture(resolvedMat.MetallicPath, nextY);
            wireWeightedScalar(metallicPin, resolvedMat.Metallic, kPostHelperX, nextY, "Metallic");
            nextY += kTextureStepY;
        } else {
            const uint64_t metallicID = addFloatConst(resolvedMat.Metallic, kSourceX, nextY);
            seeder.ConnectPins({metallicID, "value"}, {1, "Metallic"});
            nextY += kConstStepY;
        }

        if (usesRoughnessMap) {
            const auto roughnessPin = addGrayscaleTexture(resolvedMat.RoughnessPath, nextY);
            wireWeightedScalar(roughnessPin, resolvedMat.Roughness, kPostHelperX, nextY, "Roughness");
            nextY += kTextureStepY;
        } else {
            const uint64_t roughnessID = addFloatConst(resolvedMat.Roughness, kSourceX, nextY);
            seeder.ConnectPins({roughnessID, "value"}, {1, "Roughness"});
            nextY += kConstStepY;
        }

        if (usesAOMap) {
            const auto aoPin = addGrayscaleTexture(resolvedMat.AOPath, nextY);
            wireWeightedAO(aoPin, resolvedMat.AOStrength, kPostHelperX, nextY);
            nextY += kTextureStepY;
        } else if (resolvedMat.AOStrength < 0.999f) {
            const uint64_t aoID = addFloatConst(resolvedMat.AOStrength, kSourceX, nextY);
            seeder.ConnectPins({aoID, "value"}, {1, "AO"});
            nextY += kConstStepY;
        }
    }

    if (usesNormalMap) {
        const uint64_t normalTexID = addTexture(resolvedMat.NormalPath, "Linear", nextY);
        const uint64_t unpackID = seeder.AddNode("UnpackNormal", {kHelperX, nextY});
        seeder.ConnectPins({normalTexID, "rgb"}, {unpackID, "rgb"});
        if (resolvedMat.FlipNormalY) {
            usedPostHelperColumn = true;
            const uint64_t splitID = seeder.AddNode("Split", {kPostHelperX - 80.0f, nextY});
            const uint64_t negID = seeder.AddNode("Multiply", {kPostHelperX + 10.0f, nextY + 25.0f});
            const uint64_t combID = seeder.AddNode("Combine", {kPostHelperX + 95.0f, nextY});
            seeder.SetPinDefault(negID, "b", Kite::MaterialValue{Kite::MaterialValueType::Float, {-1.0f}});
            seeder.ConnectPins({unpackID, "normal"}, {splitID, "in"});
            seeder.ConnectPins({splitID, "g"}, {negID, "a"});
            seeder.ConnectPins({splitID, "r"}, {combID, "r"});
            seeder.ConnectPins({negID, "result"}, {combID, "g"});
            seeder.ConnectPins({splitID, "b"}, {combID, "b"});
            seeder.ConnectPins({combID, "rgb"}, {1, "Normal"});
        } else {
            seeder.ConnectPins({unpackID, "normal"}, {1, "Normal"});
        }
        nextY += kTextureStepY;
    }

    if (hasDisplacement && baseUvPin) {
        const uint64_t lodID = seeder.AddNode("SampleTexture2DLOD", {kSourceX, nextY});
        seeder.SetNodeProperty(lodID, "texturePath", resolvedMat.HeightPath);
        seeder.SetNodeProperty(lodID, "colorSpace", std::string("Linear"));
        seeder.SetNodeProperty(lodID, "sampler", std::string("LinearRepeat"));
        seeder.SetNodeProperty(lodID, "fallback", std::string("White"));
        seeder.ConnectPins(*baseUvPin, {lodID, "uv"});
        seeder.ConnectPins({lodID, "a"}, {1, "Displacement"});
        const uint64_t magID = addFloatConst(resolvedMat.DisplacementMagnitude, kHelperX, nextY);
        const uint64_t cenID = addFloatConst(resolvedMat.DisplacementCenter, kHelperX, nextY + 45.0f);
        seeder.ConnectPins({magID, "value"}, {1, "DisplacementMagnitude"});
        seeder.ConnectPins({cenID, "value"}, {1, "DisplacementCenter"});
        nextY += kTextureStepY;
    } else if (pomShadowPin && !usesAOMap && !usesORM) {
        seeder.ConnectPins(*pomShadowPin, {1, "AO"});
    }

    if (hasEmission) {
        const glm::vec3 emissionRgb = resolvedMat.EmissionColor * resolvedMat.EmissionIntensity;
        if (usesEmissiveMap) {
            const uint64_t emissiveTexID = addTexture(resolvedMat.EmissivePath, "sRGB", nextY);
            wireWeightedTint({emissiveTexID, "rgb"}, emissionRgb, nextY, "Emission");
        } else {
            const uint64_t emissiveID = addVec3Const(emissionRgb, kSourceX, nextY);
            seeder.ConnectPins({emissiveID, "value"}, {1, "Emission"});
        }
    }

    seeder.SetNodePosition(1, {usedPostHelperColumn ? 880.0f : 700.0f, 160.0f});

    WorkspaceTab& targetTab = AcquireTargetMaterialGraphTab();
    targetTab.MaterialPanel->OpenSeededDocument(
        seeder.Document(),
        "Converted Material '" + baseName + "' to Material Graph Studio draft (Save As to persist)");
}

void EditorLayer::ConvertFlatMaterialToStandardInstance(const std::filesystem::path& path, const Kite::MaterialComponent* component) {
    Kite::MaterialComponent resolvedMat;
    if (component) {
        resolvedMat = *component;
    } else if (!path.empty()) {
        Kite::SceneHierarchyPanel::LoadMaterialAsset(path, resolvedMat);
    }

    const auto* stdMaster = Kite::BuiltinMasterMaterials::FindBuiltin(Kite::BuiltinMasterMaterials::kStandardPBR);
    const std::string baseName = !path.empty() ? Kite::PathToUtf8(path.stem()) : "EntityMaterial";
    Kite::MaterialInstanceDocument inst = Kite::MaterialInstanceCodec::Create(
        baseName + "_MI",
        Kite::BuiltinMasterMaterials::kStandardPBR,
        stdMaster ? stdMaster->Identity : 0ull);
    inst.Identity = static_cast<uint64_t>(Kite::UUID());

    if (resolvedMat.SurfaceType != Kite::SurfaceType::Opaque) {
        inst.SurfaceTypeOverride = Kite::SurfaceTypeToString(resolvedMat.SurfaceType);
    }
    if (resolvedMat.CullMode != Kite::CullMode::Back) {
        inst.CullModeOverride = Kite::CullModeToString(resolvedMat.CullMode);
    }
    if (!resolvedMat.DepthWrite) {
        inst.DepthWriteOverride = false;
    }

    auto setF1 = [&](const char* k, float v) {
        inst.ScalarOverrides[k] = { Kite::MaterialValueType::Float, { v } };
    };
    auto setF2 = [&](const char* k, glm::vec2 v) {
        inst.ScalarOverrides[k] = { Kite::MaterialValueType::Float2, { v.x, v.y } };
    };
    auto setF3 = [&](const char* k, glm::vec3 v) {
        inst.ScalarOverrides[k] = { Kite::MaterialValueType::Float3, { v.x, v.y, v.z } };
    };

    if (resolvedMat.UseAlbedoMap && !resolvedMat.AlbedoPath.empty()) {
        inst.TextureOverrides["AlbedoMap"] = resolvedMat.AlbedoPath;
        inst.StaticSwitchOverrides["UseAlbedoMap"] = true;
        setF3("BaseColorTint", glm::vec3(resolvedMat.AlbedoColor));
    } else {
        setF3("BaseColor", glm::vec3(resolvedMat.AlbedoColor));
    }

    if (resolvedMat.UseNormalMap && !resolvedMat.NormalPath.empty()) {
        inst.TextureOverrides["NormalMap"] = resolvedMat.NormalPath;
        inst.StaticSwitchOverrides["UseNormalMap"] = true;
        inst.StaticSwitchOverrides["FlipNormalY"] = resolvedMat.FlipNormalY;
    }

    const bool usesORM =
        (resolvedMat.TextureMode == Kite::TextureMode::PackedORM || resolvedMat.UseORMMap) &&
        !resolvedMat.ORMPath.empty();
    if (usesORM) {
        inst.TextureOverrides["ORMMap"] = resolvedMat.ORMPath;
        inst.StaticSwitchOverrides["UseORMMap"] = true;
    }

    if (resolvedMat.UseEmissiveMap && !resolvedMat.EmissivePath.empty()) {
        inst.TextureOverrides["EmissiveMap"] = resolvedMat.EmissivePath;
        inst.StaticSwitchOverrides["UseEmissiveMap"] = true;
    }

    if (resolvedMat.UseHeightMap && !resolvedMat.HeightPath.empty()) {
        inst.TextureOverrides["HeightMap"] = resolvedMat.HeightPath;
        const bool wantPom = (resolvedMat.ReliefMode == Kite::MaterialReliefMode::ParallaxOcclusion ||
                              resolvedMat.ReliefMode == Kite::MaterialReliefMode::Auto);
        const bool wantDisp = (resolvedMat.ReliefMode == Kite::MaterialReliefMode::NaniteTessellation ||
                               (resolvedMat.ReliefMode == Kite::MaterialReliefMode::Auto && resolvedMat.DisplacementMagnitude > 1e-5f));
        inst.StaticSwitchOverrides["EnableParallaxOcclusion"] = wantPom;
        inst.StaticSwitchOverrides["EnableDisplacement"] = wantDisp;
    }

    setF2("UVTiling", resolvedMat.UVScale);
    setF2("UVOffset", resolvedMat.UVOffset);
    setF1("Roughness", resolvedMat.Roughness);
    setF1("Metallic", resolvedMat.Metallic);
    setF1("AOStrength", resolvedMat.AOStrength);
    setF1("NormalStrength", resolvedMat.NormalStrength);
    setF3("EmissiveColor", resolvedMat.EmissionColor);
    setF1("EmissiveIntensity", resolvedMat.EmissionIntensity);
    setF1("HeightScale", resolvedMat.HeightScale);
    setF1("ParallaxMinSteps", static_cast<float>(resolvedMat.ParallaxMinSteps));
    setF1("ParallaxMaxSteps", static_cast<float>(resolvedMat.ParallaxMaxSteps));
    setF1("ParallaxReferencePlane", resolvedMat.ParallaxReferencePlane);
    setF1("POMSelfShadowStrength", resolvedMat.POMSelfShadowStrength);
    setF1("DisplacementMagnitude", resolvedMat.DisplacementMagnitude);
    setF1("DisplacementCenter", resolvedMat.DisplacementCenter);

    std::filesystem::path outDir = !path.empty() ? path.parent_path() : (Kite::FileSystem::GetAssetDirectory() / "materials");
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    std::filesystem::path destPath = outDir / (baseName + "_MI.kiteasset");
    int suffix = 1;
    while (std::filesystem::exists(destPath, ec)) {
        destPath = outDir / (baseName + "_MI_" + std::to_string(suffix++) + ".kiteasset");
    }

    std::string err;
    if (Kite::MaterialInstanceCodec::Save(destPath, inst, &err)) {
        m_ContentBrowserPanel.RefreshThumbnails();
        OpenMaterialInstanceDocument(destPath);
    }
}

void EditorLayer::CloseWorkspaceTab(uint64_t tabID) {
    auto it = std::find_if(m_WorkspaceTabs.begin(), m_WorkspaceTabs.end(),
        [tabID](const WorkspaceTab& tab) { return tab.TabID == tabID; });
    if (it == m_WorkspaceTabs.end()) return;

    const size_t closedIndex = static_cast<size_t>(std::distance(m_WorkspaceTabs.begin(), it));
    if (it->Kind == WorkspaceTabKind::MaterialGraph && it->MaterialPanel) {
        it->MaterialPanel->SetSceneContext(nullptr, nullptr);
        it->MaterialPanel->Shutdown();
    } else if (it->Kind == WorkspaceTabKind::CanvasStudio && it->CanvasPanel) {
        it->CanvasPanel->ShutdownPreview();
    } else if (it->Kind == WorkspaceTabKind::Animation && it->AnimationPanel) {
        it->AnimationPanel->SetSceneContext(nullptr, nullptr);
        it->AnimationPanel->Shutdown();
    } else if (it->Kind == WorkspaceTabKind::VFX && it->VFXPanel) {
        it->VFXPanel->SetSceneContext(nullptr);
        it->VFXPanel->Shutdown();
    }
    m_WorkspaceTabs.erase(it);

    if (m_LastActiveStudioTabID == tabID) {
        m_LastActiveStudioTabID = 0;
    }
    if (m_ActiveWorkspaceTabID == tabID) {
        if (m_WorkspaceTabs.empty()) {
            m_ActiveWorkspaceTabID = 0;
        } else {
            const size_t nextIndex = std::min(closedIndex, m_WorkspaceTabs.size() - 1);
            m_ActiveWorkspaceTabID = m_WorkspaceTabs[nextIndex].TabID;
            m_LastActiveStudioTabID = m_ActiveWorkspaceTabID;
        }
    }
}

void EditorLayer::RequestCloseWorkspaceTab(uint64_t tabID) {
    auto* tab = FindWorkspaceTab(tabID);
    if (!tab) return;
    if (!IsWorkspaceTabDirty(*tab)) {
        CloseWorkspaceTab(tabID);
        return;
    }
    m_ActiveWorkspaceTabID = tabID;
    m_LastActiveStudioTabID = tabID;
    const auto traits = GetWorkspaceTabTraits(tab->Kind);
    std::string docFilter = std::string(traits.DocumentKeyPrefix) + "/" + std::to_string(tabID);
    if (tab->Kind == WorkspaceTabKind::Animation) {
        docFilter += "/*";
    }
    CheckDocuments("close-workspace-tab",
        std::string("Save or discard ") + traits.DomainLabel + " edits before closing this tab.",
        [this, tabID] { CloseWorkspaceTab(tabID); },
        std::move(docFilter));
}

std::optional<std::filesystem::path> EditorLayer::GetWorkspaceTabPath(const WorkspaceTab& tab) const {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph:
            return tab.MaterialPanel ? tab.MaterialPanel->GetCurrentPath() : std::nullopt;
        case WorkspaceTabKind::CanvasStudio:
            if (tab.CanvasPanel && !tab.CanvasPanel->GetCurrentPath().empty()) {
                return tab.CanvasPanel->GetCurrentPath();
            }
            return std::nullopt;
        case WorkspaceTabKind::Animation:
            return tab.AnimationPanel ? tab.AnimationPanel->GetActiveDocumentPath() : std::nullopt;
        case WorkspaceTabKind::VFX:
            return tab.VFXPanel ? tab.VFXPanel->GetCurrentPath() : std::nullopt;
        case WorkspaceTabKind::Scene:
            return std::nullopt;
    }
    return std::nullopt;
}

std::string EditorLayer::GetWorkspaceTabTitle(const WorkspaceTab& tab) const {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph: {
            if (!tab.MaterialPanel) return "Material Graph";
            if (const auto path = tab.MaterialPanel->GetCurrentPath(); path.has_value() && !path->empty()) {
                return Kite::PathToUtf8(path->stem());
            }
            const auto& docName = tab.MaterialPanel->Session().Document().Name;
            return docName.empty() ? "Untitled Material" : docName;
        }
        case WorkspaceTabKind::CanvasStudio: {
            if (!tab.CanvasPanel) return "UI Canvas";
            if (!tab.CanvasPanel->GetCurrentPath().empty()) {
                return Kite::PathToUtf8(tab.CanvasPanel->GetCurrentPath().stem());
            }
            const auto& doc = tab.CanvasPanel->Document();
            if (const auto* root = doc.FindNode(doc.RootUID); root && !root->ID.empty()) {
                return root->ID;
            }
            return "Untitled Canvas";
        }
        case WorkspaceTabKind::VFX:
            return tab.VFXPanel ? tab.VFXPanel->GetWorkspaceTitle() : "Untitled VFX";
        case WorkspaceTabKind::Animation:
            return tab.AnimationPanel ? tab.AnimationPanel->GetWorkspaceTitle() : "Animation Studio";
        case WorkspaceTabKind::Scene:
            return "Scene";
    }
    return "Studio";
}

bool EditorLayer::IsWorkspaceTabDirty(const WorkspaceTab& tab) const {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph:
            return tab.MaterialPanel && tab.MaterialPanel->IsDirty();
        case WorkspaceTabKind::CanvasStudio:
            return tab.CanvasPanel && tab.CanvasPanel->IsDirty();
        case WorkspaceTabKind::Animation:
            return tab.AnimationPanel && tab.AnimationPanel->IsDirty();
        case WorkspaceTabKind::VFX:
            return tab.VFXPanel && tab.VFXPanel->IsDirty();
        case WorkspaceTabKind::Scene:
            return false;
    }
    return false;
}

bool EditorLayer::SaveWorkspaceTab(WorkspaceTab& tab, std::string& err) {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph: {
            if (!tab.MaterialPanel) return true;
            if (tab.MaterialPanel->GetCurrentPath()) return tab.MaterialPanel->SaveDocument(&err);
            const auto root = Kite::PathToUtf8(Kite::FileSystem::GetAssetDirectory());
            auto savePath = Kite::FileDialogs::SaveFile("Material Graph (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
            return !savePath.empty() && tab.MaterialPanel->SaveDocumentAs(Kite::PathFromUtf8(savePath), &err);
        }
        case WorkspaceTabKind::CanvasStudio: {
            if (!tab.CanvasPanel) return true;
            if (!tab.CanvasPanel->GetCurrentPath().empty()) {
                if (tab.CanvasPanel->SaveDocument()) return true;
                err = tab.CanvasPanel->GetStatusMessage().empty() ? "Failed saving UI Canvas document" : tab.CanvasPanel->GetStatusMessage();
                return false;
            }
            const auto root = Kite::PathToUtf8(Kite::FileSystem::GetAssetDirectory());
            auto savePath = Kite::FileDialogs::SaveFile("UI Canvas (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
            if (savePath.empty()) return false;
            if (tab.CanvasPanel->SaveDocumentAs(Kite::PathFromUtf8(savePath))) return true;
            err = tab.CanvasPanel->GetStatusMessage().empty() ? "Failed saving UI Canvas document" : tab.CanvasPanel->GetStatusMessage();
            return false;
        }
        case WorkspaceTabKind::Animation: {
            if (!tab.AnimationPanel) return true;
            return tab.AnimationPanel->SaveAllDocuments(&err);
        }
        case WorkspaceTabKind::VFX: {
            if (!tab.VFXPanel) return true;
            if (tab.VFXPanel->GetCurrentPath().has_value()) {
                return tab.VFXPanel->SaveDocument(&err);
            }
            const auto root = Kite::PathToUtf8(Kite::FileSystem::GetAssetDirectory());
            auto savePath = Kite::FileDialogs::SaveFile("VFX Effect (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
            return !savePath.empty() && tab.VFXPanel->SaveDocumentAs(savePath, &err);
        }
        case WorkspaceTabKind::Scene:
            return true;
    }
    return true;
}

bool EditorLayer::DiscardWorkspaceTab(WorkspaceTab& tab, std::string& err) {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph:
            return !tab.MaterialPanel || tab.MaterialPanel->DiscardChanges(&err);
        case WorkspaceTabKind::CanvasStudio:
            if (tab.CanvasPanel) {
                tab.CanvasPanel->DiscardChanges();
                if (tab.CanvasPanel->IsDirty()) {
                    err = tab.CanvasPanel->GetStatusMessage();
                    return false;
                }
            }
            return true;
        case WorkspaceTabKind::Animation:
            return !tab.AnimationPanel || tab.AnimationPanel->DiscardAllChanges(&err);
        case WorkspaceTabKind::VFX:
            return !tab.VFXPanel || tab.VFXPanel->DiscardChanges(&err);
        case WorkspaceTabKind::Scene:
            return true;
    }
    return true;
}

void EditorLayer::RelocateCleanWorkspaceTab(WorkspaceTab& tab, const std::filesystem::path& newPath) {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph:
            if (tab.MaterialPanel) tab.MaterialPanel->RelocateCleanDocument(newPath);
            break;
        case WorkspaceTabKind::CanvasStudio:
            if (tab.CanvasPanel) tab.CanvasPanel->RelocateCleanDocument(newPath);
            break;
        case WorkspaceTabKind::VFX:
            if (tab.VFXPanel) tab.VFXPanel->RelocateCleanDocument(newPath);
            break;
        case WorkspaceTabKind::Animation:
        case WorkspaceTabKind::Scene:
            break;
    }
}

void EditorLayer::RenderActiveWorkspaceTab(WorkspaceTab& tab, const ImVec2& pos, const ImVec2& size) {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph:
            if (tab.MaterialPanel) {
                const std::string windowID = "##MatGraphWorkspace_" + std::to_string(tab.TabID);
                tab.MaterialPanel->RenderWorkspaceView(pos, size, windowID);
            }
            break;
        case WorkspaceTabKind::CanvasStudio:
            if (tab.CanvasPanel) {
                const std::string windowID = std::to_string(tab.TabID);
                tab.CanvasPanel->RenderWorkspaceView(pos, size, windowID);
            }
            break;
        case WorkspaceTabKind::Animation:
            if (tab.AnimationPanel) {
                const std::string windowID = std::to_string(tab.TabID);
                tab.AnimationPanel->RenderWorkspaceView(pos, size, windowID);
            }
            break;
        case WorkspaceTabKind::VFX:
            if (tab.VFXPanel) {
                tab.VFXPanel->SetSceneContext(m_Scene.get());
                tab.VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
                tab.VFXPanel->SetSelectedEntity(m_SceneHierarchyPanel.GetSelectedEntity());
                const std::string windowID = std::to_string(tab.TabID);
                tab.VFXPanel->RenderWorkspaceView(pos, size, windowID);
            }
            break;
        case WorkspaceTabKind::Scene:
            break;
    }
}

void EditorLayer::TickBackgroundWorkspaceTab(WorkspaceTab& tab) {
    switch (tab.Kind) {
        case WorkspaceTabKind::MaterialGraph:
            if (tab.MaterialPanel) tab.MaterialPanel->TickBackground();
            break;
        case WorkspaceTabKind::Animation:
            if (tab.AnimationPanel) tab.AnimationPanel->TickBackground();
            break;
        case WorkspaceTabKind::VFX:
            if (tab.VFXPanel) tab.VFXPanel->TickBackground();
            break;
        case WorkspaceTabKind::Scene:
            break;
    }
}

void EditorLayer::PropagateSceneContextToWorkspaceTabs() {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::MaterialGraph && tab.MaterialPanel) {
            tab.MaterialPanel->SetSceneContext(m_Scene.get(), &m_SerializerContext);
        } else if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel) {
            tab.AnimationPanel->SetSceneContext(m_Scene.get(), &m_SerializerContext);
        } else if (tab.Kind == WorkspaceTabKind::VFX && tab.VFXPanel) {
            tab.VFXPanel->SetSceneContext(m_Scene.get());
            tab.VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
        }
    }
}

void EditorLayer::PropagateRenderSettingsToWorkspaceTabs(const Kite::SceneRenderSettings& settings) {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::MaterialGraph && tab.MaterialPanel) {
            tab.MaterialPanel->SetSceneRenderSettings(settings);
        } else if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel) {
            tab.AnimationPanel->SetSceneRenderSettings(settings);
        } else if (tab.Kind == WorkspaceTabKind::VFX && tab.VFXPanel) {
            tab.VFXPanel->SetSceneRenderSettings(settings);
        }
    }
}

void EditorLayer::ShutdownWorkspaceTabs() {
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::MaterialGraph && tab.MaterialPanel) {
            tab.MaterialPanel->SetSceneContext(nullptr, nullptr);
            tab.MaterialPanel->Shutdown();
        } else if (tab.Kind == WorkspaceTabKind::CanvasStudio && tab.CanvasPanel) {
            tab.CanvasPanel->ShutdownPreview();
        } else if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel) {
            tab.AnimationPanel->SetSceneContext(nullptr, nullptr);
            tab.AnimationPanel->Shutdown();
        } else if (tab.Kind == WorkspaceTabKind::VFX && tab.VFXPanel) {
            tab.VFXPanel->SetSceneContext(nullptr);
            tab.VFXPanel->Shutdown();
        }
    }
    m_WorkspaceTabs.clear();
    m_ActiveWorkspaceTabID = 0;
    m_LastActiveStudioTabID = 0;
}

Kite::MaterialGraphStudioPanel& EditorLayer::GetMaterialGraphStudioPanel() {
    if (auto* active = FindWorkspaceTab(m_ActiveWorkspaceTabID);
        active && active->Kind == WorkspaceTabKind::MaterialGraph && active->MaterialPanel) {
        return *active->MaterialPanel;
    }
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::MaterialGraph && tab.MaterialPanel) return *tab.MaterialPanel;
    }
    return *CreateMaterialGraphTab(false).MaterialPanel;
}

Kite::UICanvasDesignerPanel& EditorLayer::GetCanvasDesignerPanel() {
    if (auto* active = FindWorkspaceTab(m_ActiveWorkspaceTabID);
        active && active->Kind == WorkspaceTabKind::CanvasStudio && active->CanvasPanel) {
        return *active->CanvasPanel;
    }
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::CanvasStudio && tab.CanvasPanel) return *tab.CanvasPanel;
    }
    return *CreateCanvasStudioTab(false).CanvasPanel;
}

Kite::AnimationStudioPanel& EditorLayer::GetAnimationStudioPanel() {
    if (auto* active = FindWorkspaceTab(m_ActiveWorkspaceTabID);
        active && active->Kind == WorkspaceTabKind::Animation && active->AnimationPanel) {
        return *active->AnimationPanel;
    }
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel) return *tab.AnimationPanel;
    }
    return *CreateAnimationStudioTab(false).AnimationPanel;
}

Kite::VFXStudioPanel& EditorLayer::GetVFXStudioPanel() {
    if (auto* active = FindWorkspaceTab(m_ActiveWorkspaceTabID);
        active && active->Kind == WorkspaceTabKind::VFX && active->VFXPanel) {
        return *active->VFXPanel;
    }
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::VFX && tab.VFXPanel) return *tab.VFXPanel;
    }
    return *CreateVFXStudioTab(false).VFXPanel;
}

void EditorLayer::RenderWorkspaceTabBar(float yPos, float height) {
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();

    ImGui::SetNextWindowPos(ImVec2(mainViewport->WorkPos.x, yPos));
    ImGui::SetNextWindowSize(ImVec2(mainViewport->WorkSize.x, height));
    ImGui::SetNextWindowViewport(mainViewport->ID);

    ImGuiWindowFlags tabBarFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar
                                 | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                                 | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                                 | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoNavFocus
                                 | ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Kite::EditorTheme::BgVoid);

    ImGui::Begin("##KiteWorkspaceTabBar", nullptr, tabBarFlags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    draw->AddLine(
        ImVec2(winPos.x, winPos.y + winSize.y - 1.0f),
        ImVec2(winPos.x + winSize.x, winPos.y + winSize.y - 1.0f),
        Kite::EditorTheme::ToU32(Kite::EditorTheme::BorderSubtle));

    const float tabH = height - 4.0f;
    const float tabY = winPos.y + 3.0f;
    const float textOffsetY = (tabH - ImGui::GetTextLineHeight()) * 0.5f;
    uint64_t pendingCloseTabID = 0;

    auto drawWorkspaceTab = [&](const char* idStr, Kite::EditorIconId iconId, const std::string& title,
                                bool active, bool dirty, bool closable, const ImVec4& accentCol,
                                const char* tooltip, bool& outActivate, bool& outClose) {
        outActivate = false;
        outClose = false;

        std::string displayTitle = title;
        if (displayTitle.size() > 24) {
            displayTitle = displayTitle.substr(0, 21) + "...";
        }
        const float iconSize = 14.0f;
        const float textW = ImGui::CalcTextSize(displayTitle.c_str()).x;
        const float dirtyW = dirty ? ImGui::CalcTextSize("*").x + 3.0f : 0.0f;
        const float closeW = closable ? 20.0f : 0.0f;
        const float bodyW = std::clamp(12.0f + iconSize + 6.0f + textW + dirtyW + 10.0f, 82.0f, 220.0f);
        const float totalW = bodyW + closeW;

        const ImVec2 tabMin(ImGui::GetCursorScreenPos().x, tabY);
        const ImVec2 tabMax(tabMin.x + totalW, tabMin.y + tabH);

        ImGui::PushID(idStr);
        ImGui::SetCursorScreenPos(tabMin);
        if (ImGui::InvisibleButton("##TabBody", ImVec2(bodyW, tabH))) {
            outActivate = true;
        }
        const bool bodyHovered = ImGui::IsItemHovered();
        if (closable && bodyHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
            outClose = true;
        }
        if (bodyHovered && tooltip && tooltip[0] != '\0') {
            ImGui::SetTooltip("%s", tooltip);
        }

        bool closeHovered = false;
        if (closable) {
            ImGui::SetCursorScreenPos(ImVec2(tabMin.x + bodyW, tabMin.y));
            if (ImGui::InvisibleButton("##TabClose", ImVec2(closeW, tabH))) {
                outClose = true;
            }
            closeHovered = ImGui::IsItemHovered();
            if (closeHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                outClose = true;
            }
        }

        const bool anyHovered = bodyHovered || closeHovered;
        const ImVec4 bgCol = active
            ? Kite::EditorTheme::BgElevated
            : (anyHovered ? Kite::EditorTheme::BgHover : Kite::EditorTheme::BgPanel);
        const ImVec4 borderCol = active ? Kite::EditorTheme::BorderStrong : Kite::EditorTheme::BorderSubtle;

        draw->AddRectFilled(tabMin, tabMax, Kite::EditorTheme::ToU32(bgCol), 4.0f, ImDrawFlags_RoundCornersTop);
        draw->AddRect(tabMin, tabMax, Kite::EditorTheme::ToU32(borderCol), 4.0f, ImDrawFlags_RoundCornersTop);

        if (active) {
            draw->AddRectFilled(
                ImVec2(tabMin.x + 1.0f, tabMin.y),
                ImVec2(tabMax.x - 1.0f, tabMin.y + 2.0f),
                Kite::EditorTheme::ToU32(accentCol),
                3.0f, ImDrawFlags_RoundCornersTop);
            draw->AddLine(
                ImVec2(tabMin.x + 1.0f, tabMax.y),
                ImVec2(tabMax.x - 1.0f, tabMax.y),
                Kite::EditorTheme::ToU32(Kite::EditorTheme::BgElevated), 2.0f);
        }

        float cursorX = tabMin.x + 10.0f;
        const float textY = tabMin.y + textOffsetY;
        const float iconY = tabMin.y + (tabH - iconSize) * 0.5f;
        const ImVec4 iconColor = active ? Kite::EditorTheme::AccentPrimaryHover : Kite::EditorTheme::IconMuted;
        Kite::EditorIconAtlas::Get().Draw(draw, ImVec2(cursorX, iconY), iconSize, iconId, Kite::EditorTheme::ToU32(iconColor));
        cursorX += iconSize + 6.0f;

        const ImVec4 labelColor = active ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary;
        draw->AddText(ImVec2(cursorX, textY), Kite::EditorTheme::ToU32(labelColor), displayTitle.c_str());
        cursorX += textW;

        if (dirty) {
            draw->AddText(ImVec2(cursorX + 2.0f, textY), Kite::EditorTheme::ToU32(Kite::EditorTheme::WarningAmber), "*");
        }

        if (closable) {
            const float btnSize = 15.0f;
            const ImVec2 btnMin(tabMax.x - closeW + (closeW - btnSize) * 0.5f - 2.0f,
                                tabMin.y + (tabH - btnSize) * 0.5f);
            const ImVec2 btnMax(btnMin.x + btnSize, btnMin.y + btnSize);
            if (closeHovered) {
                draw->AddRectFilled(btnMin, btnMax,
                    Kite::EditorTheme::ToU32(Kite::EditorTheme::WithAlpha(Kite::EditorTheme::StopRed, 0.35f)), 3.0f);
            }
            const ImVec2 xSz = ImGui::CalcTextSize(KITE_ICON_CLOSE);
            const ImVec4 xCol = closeHovered
                ? Kite::EditorTheme::TextPrimary
                : (active ? Kite::EditorTheme::TextSecondary : Kite::EditorTheme::TextMuted);
            draw->AddText(
                ImVec2(btnMin.x + (btnSize - xSz.x) * 0.5f, btnMin.y + (btnSize - xSz.y) * 0.5f),
                Kite::EditorTheme::ToU32(xCol),
                KITE_ICON_CLOSE);
        }

        ImGui::PopID();
        ImGui::SameLine(0.0f, 4.0f);
    };

    // Tab 0: Level / Scene Workspace
    {
        const auto sceneTraits = GetWorkspaceTabTraits(WorkspaceTabKind::Scene);
        bool activateScene = false;
        bool unusedClose = false;
        drawWorkspaceTab("ws_scene", sceneTraits.IconId, sceneTraits.DomainLabel,
            m_ActiveWorkspaceTabID == 0, false, false,
            sceneTraits.AccentColor,
            "Active 3D Level & Scene Workspace",
            activateScene, unusedClose);
        if (activateScene) {
            m_ActiveWorkspaceTabID = 0;
        }
    }

    // Domain Studio Document Tabs (Material Graph now; VFX & Animation ready)
    for (const auto& tab : m_WorkspaceTabs) {
        const auto traits = GetWorkspaceTabTraits(tab.Kind);
        const std::string title = GetWorkspaceTabTitle(tab);
        const auto pathOpt = GetWorkspaceTabPath(tab);
        const std::string tooltip = (pathOpt.has_value() && !pathOpt->empty())
            ? (std::string(traits.DomainLabel) + ": " + Kite::PathToUtf8(*pathOpt))
            : (std::string(traits.DomainLabel) + " (Unsaved)");
        const std::string tabId = "ws_tab_" + std::to_string(tab.TabID);

        bool activate = false;
        bool close = false;
        drawWorkspaceTab(tabId.c_str(), traits.IconId, title,
            m_ActiveWorkspaceTabID == tab.TabID, IsWorkspaceTabDirty(tab), true,
            traits.AccentColor, tooltip.c_str(),
            activate, close);
        if (activate) {
            m_ActiveWorkspaceTabID = tab.TabID;
            m_LastActiveStudioTabID = tab.TabID;
        }
        if (close) {
            pendingCloseTabID = tab.TabID;
        }
    }

    // "+" button to open a new Studio tab (left-click: Material Graph; right-click: domain selector)
    {
        const ImVec2 plusMin(ImGui::GetCursorScreenPos().x + 2.0f, tabY + 1.0f);
        const ImVec2 plusSize(24.0f, tabH - 2.0f);
        ImGui::SetCursorScreenPos(plusMin);
        if (ImGui::InvisibleButton("##NewStudioWorkspaceTab", plusSize)) {
            CreateMaterialGraphTab(true);
        }
        const bool plusHovered = ImGui::IsItemHovered();
        const bool plusHeld = ImGui::IsItemActive();
        if (plusHovered || plusHeld) {
            draw->AddRectFilled(plusMin, ImVec2(plusMin.x + plusSize.x, plusMin.y + plusSize.y),
                                Kite::EditorTheme::ToU32(plusHeld ? Kite::EditorTheme::BgActive : Kite::EditorTheme::BgHover), 4.0f);
        }
        Kite::EditorIconAtlas::Get().DrawCentered(
            draw,
            ImVec2(plusMin.x + plusSize.x * 0.5f, plusMin.y + plusSize.y * 0.5f),
            14.0f, Kite::EditorIconId::Plus,
            Kite::EditorTheme::ToU32(plusHovered ? Kite::EditorTheme::TextPrimary : Kite::EditorTheme::TextSecondary));
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("New Material Graph tab\nRight-click for Studio tab types (Material / UI Canvas / VFX / Animation)");
    }
    if (ImGui::BeginPopupContextItem("##WorkspaceNewTabDomains")) {
        if (ImGui::MenuItem(KITE_ICON_PALETTE "  New Material Graph Tab")) {
            CreateMaterialGraphTab(true);
        }
        if (ImGui::MenuItem(KITE_ICON_LAYOUT_GRID "  New UI Canvas Tab")) {
            CreateCanvasStudioTab(true);
        }
        if (ImGui::MenuItem(KITE_ICON_FILM "  New Animation Studio Tab")) {
            CreateAnimationStudioTab(true);
        }
        if (ImGui::MenuItem(KITE_ICON_SPARKLES "  New VFX Studio Tab")) {
            CreateVFXStudioTab(true);
        }
        ImGui::EndPopup();
    }

    if (!m_WorkspaceTabs.empty()) {
        const std::string badgeText = std::to_string(m_WorkspaceTabs.size()) +
            (m_WorkspaceTabs.size() == 1 ? " Studio Tab" : " Studio Tabs");
        const float badgeW = ImGui::CalcTextSize(badgeText.c_str()).x + 14.0f;
        if (ImGui::GetCursorScreenPos().x + badgeW < winPos.x + winSize.x - 10.0f) {
            ImGui::SameLine();
            ImGui::SetCursorScreenPos(ImVec2(winPos.x + winSize.x - badgeW - 8.0f, tabY + 3.0f));
            Kite::EditorWidgets::CategoryBadge(badgeText.c_str(), Kite::EditorTheme::TextSecondary, false);
        }
    }

    ImGui::End();

    if (pendingCloseTabID != 0) {
        RequestCloseWorkspaceTab(pendingCloseTabID);
    }
}

void EditorLayer::SyncSavedCanvasToEditorScene(const std::filesystem::path& savedPath,
                                               const std::shared_ptr<const Kite::UIDocumentDef>& def) {
    if (!m_EditorScene || !def) return;
    std::error_code ec;
    const auto canonicalSaved = std::filesystem::weakly_canonical(savedPath, ec);
    const std::string normalizedSaved = (ec ? savedPath : canonicalSaved).lexically_normal().generic_string();

    auto view = m_EditorScene->GetRegistry().view<Kite::UICanvasComponent>();
    for (auto entityId : view) {
        auto& comp = view.get<Kite::UICanvasComponent>(entityId);
        bool matches = false;
        if (def->FileIdentityUUID != 0 && static_cast<uint64_t>(comp.AssetHandle) == def->FileIdentityUUID) {
            matches = true;
        } else if (!comp.AssetPath.empty()) {
            const auto resolved = Kite::FileSystem::ResolveAssetPath(Kite::PathFromUtf8(comp.AssetPath));
            std::error_code rec;
            const auto canonComp = std::filesystem::weakly_canonical(resolved, rec);
            const std::string normalizedComp = (rec ? resolved : canonComp).lexically_normal().generic_string();
            if (normalizedComp == normalizedSaved) {
                matches = true;
            }
        }
        if (!matches) continue;

        comp.Definition = def;
        comp.Instance = std::make_shared<Kite::UIInstance>(def);
        comp.Document = Kite::UIDocument::FromDefinition(def);
        if (comp.Document) {
            comp.Document->SetFilePath(Kite::PathToUtf8(savedPath));
            comp.Document->SetDirty(false);
        }
        if (def->FileIdentityUUID != 0) {
            comp.AssetHandle = Kite::UUID(def->FileIdentityUUID);
        }
    }
}
