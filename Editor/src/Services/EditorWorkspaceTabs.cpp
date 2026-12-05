#include "EditorServicePreamble.hpp"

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

    auto cullStr = [](Kite::CullMode cm) -> std::string {
        switch (cm) {
            case Kite::CullMode::Front: return "Front";
            case Kite::CullMode::None:  return "None";
            case Kite::CullMode::Back:
            default:                    return "Back";
        }
    };

    Kite::MaterialGraphSession seeder;
    seeder.NewDocument(graphName);
    seeder.SetDocumentSettings({
        graphName,
        "DefaultLit",
        "Opaque",
        cullStr(resolvedMat.CullMode),
        resolvedMat.DepthWrite
    });

    float nextY = 80.0f;
    constexpr float kNodeX = 180.0f;
    constexpr float kStepY = 125.0f;

    if (resolvedMat.UseAlbedoMap && !resolvedMat.AlbedoPath.empty()) {
        const uint64_t texID = seeder.AddNode("SampleTexture2D", {kNodeX, nextY});
        seeder.SetNodeProperty(texID, "texturePath", resolvedMat.AlbedoPath);
        seeder.SetNodeProperty(texID, "colorSpace", std::string("sRGB"));
        seeder.SetNodeProperty(texID, "sampler", std::string("LinearRepeat"));
        seeder.ConnectPins({texID, "rgb"}, {1, "BaseColor"});
    } else {
        const uint64_t albedoID = seeder.AddNode("Constant", {kNodeX, nextY});
        seeder.SetNodeProperty(albedoID, "value", Kite::MaterialValue{
            Kite::MaterialValueType::Float3,
            {resolvedMat.AlbedoColor.r, resolvedMat.AlbedoColor.g, resolvedMat.AlbedoColor.b}});
        seeder.ConnectPins({albedoID, "value"}, {1, "BaseColor"});
    }
    nextY += kStepY;

    const uint64_t metallicID = seeder.AddNode("Constant", {kNodeX, nextY});
    seeder.SetNodeProperty(metallicID, "value", Kite::MaterialValue{Kite::MaterialValueType::Float, {resolvedMat.Metallic}});
    seeder.ConnectPins({metallicID, "value"}, {1, "Metallic"});
    nextY += kStepY;

    const uint64_t roughnessID = seeder.AddNode("Constant", {kNodeX, nextY});
    seeder.SetNodeProperty(roughnessID, "value", Kite::MaterialValue{Kite::MaterialValueType::Float, {resolvedMat.Roughness}});
    seeder.ConnectPins({roughnessID, "value"}, {1, "Roughness"});
    nextY += kStepY;

    if (resolvedMat.UseNormalMap && !resolvedMat.NormalPath.empty()) {
        const uint64_t normalID = seeder.AddNode("SampleTexture2D", {kNodeX, nextY});
        seeder.SetNodeProperty(normalID, "texturePath", resolvedMat.NormalPath);
        seeder.SetNodeProperty(normalID, "colorSpace", std::string("Linear"));
        seeder.SetNodeProperty(normalID, "sampler", std::string("LinearRepeat"));
        seeder.ConnectPins({normalID, "rgb"}, {1, "Normal"});
        nextY += kStepY;
    }

    if (resolvedMat.AOStrength < 0.999f) {
        const uint64_t aoID = seeder.AddNode("Constant", {kNodeX, nextY});
        seeder.SetNodeProperty(aoID, "value", Kite::MaterialValue{Kite::MaterialValueType::Float, {resolvedMat.AOStrength}});
        seeder.ConnectPins({aoID, "value"}, {1, "AO"});
        nextY += kStepY;
    }

    if (resolvedMat.EmissionIntensity > 0.001f &&
        (resolvedMat.EmissionColor.r > 0.001f || resolvedMat.EmissionColor.g > 0.001f || resolvedMat.EmissionColor.b > 0.001f)) {
        const uint64_t emissiveID = seeder.AddNode("Constant", {kNodeX, nextY});
        seeder.SetNodeProperty(emissiveID, "value", Kite::MaterialValue{
            Kite::MaterialValueType::Float3,
            {resolvedMat.EmissionColor.r * resolvedMat.EmissionIntensity,
             resolvedMat.EmissionColor.g * resolvedMat.EmissionIntensity,
             resolvedMat.EmissionColor.b * resolvedMat.EmissionIntensity}});
        seeder.ConnectPins({emissiveID, "value"}, {1, "Emission"});
    }

    WorkspaceTab& targetTab = AcquireTargetMaterialGraphTab();
    targetTab.MaterialPanel->OpenSeededDocument(
        seeder.Document(),
        "Converted Material '" + baseName + "' to Material Graph Studio draft (Save As to persist)");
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
