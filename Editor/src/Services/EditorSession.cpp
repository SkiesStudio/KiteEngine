#include "EditorServicePreamble.hpp"
#include "WorldRegionSession.hpp"

void EditorLayer::CompileAndHotReloadAssets(bool forceRebakeAll) {
    if (WorkFrozen()) return;
    auto assetDir = Kite::FileSystem::GetAssetDirectory();
    auto result = Kite::AssetSerializer::CompileAssetDirectory(assetDir, forceRebakeAll);

    // Hot-reload all active entities in the Scene with MeshInstance3D
    size_t entitiesUpdated = 0;
    auto view = m_Scene->GetRegistry().view<Kite::MeshInstance3D>();
    for (auto entity : view) {
        auto& mc = view.get<Kite::MeshInstance3D>(entity);
        if (!mc.AssetPath.empty() && std::filesystem::exists(mc.AssetPath)) {
            auto loaded = Kite::AssetSerializer::LoadMesh(mc.AssetPath);
            if (loaded.Success) {
                mc.Source = std::make_shared<Kite::KiteMeshSource>(loaded.SourceData);
                mc.RHIMeshAsset.reset();
                mc.PatternMode = loaded.SourceData.PatternMode;
                mc.TileScale = loaded.SourceData.TileScale;
                mc.Color1 = loaded.SourceData.ColorPrimary;
                mc.Color2 = loaded.SourceData.ColorSecondary;
                entitiesUpdated++;
            }
        }
    }

    // Refresh Content Browser Thumbnails and Asset Preview Panel
    m_ContentBrowserPanel.RefreshThumbnails();
    if (!m_AssetPreviewPanel.GetCurrentAsset().empty()) {
        m_AssetPreviewPanel.SetAsset(m_AssetPreviewPanel.GetCurrentAsset());
    }

    m_CompileNotificationTimer = 3.5f;
    m_CompileNotificationMessage = "Compiled " + std::to_string(result.RecompiledCount) + " modified (" +
                                   std::to_string(result.UpToDateCount) + " up-to-date, " +
                                   std::to_string(entitiesUpdated) + " scene meshes reloaded)";
    m_ContentBrowserPanel.SetStatusNotification(m_CompileNotificationMessage);

    KITE_INFO("Asset Compiler: Finished! Recompiled {0} assets ({1} up-to-date). Hot-reloaded {2} active scene entities.",
        result.RecompiledCount, result.UpToDateCount, entitiesUpdated);
}

void EditorLayer::SyncProjectScriptEnvironment() {
    m_CompileOwner.Invalidate();
    Kite::ScriptCompiler::Get().Cancel();
    Kite::ScriptCompiler::Get().WaitForCompletion();
    m_CompileOwner.Reset();

    if (auto activeProject = Kite::Project::GetActive()) {
        const auto scriptsDir = Kite::Project::GetScriptDirectory();
        const auto intermediateDir = Kite::Project::GetScriptIntermediateDirectory();
        m_ContentBrowserPanel.SetScriptsDirectory(scriptsDir);

        const std::filesystem::path targetDll =
            intermediateDir / "bin" / KITE_RUNTIME_CONFIGURATION / "KiteScripts.dll";
        Kite::ScriptHotReloadManager::Get().SwitchProjectModule(targetDll);
    } else {
        m_ContentBrowserPanel.SetScriptsDirectory({});
        Kite::ScriptHotReloadManager::Get().SwitchProjectModule({});
    }

    if (auto* nativeWindow = Kite::Application::Get().GetWindow().GetNativeWindow()) {
        Kite::ScriptHotReloadManager::Get().SyncInputContext(static_cast<GLFWwindow*>(nativeWindow));
    }
}

void EditorLayer::TriggerScriptCompilationAndReload() {
    if (WorkFrozen()) return;
    auto& compiler = Kite::ScriptCompiler::Get();
    if (compiler.IsCompiling()) {
        return;
    }

    const auto runtimeReq = Kite::GetRuntimeBuildRequest();
    const auto scriptsDir = Kite::Project::GetScriptDirectory();
    std::error_code ec;
    std::filesystem::create_directories(scriptsDir, ec);

    std::filesystem::path intermediateDir = Kite::Project::GetScriptIntermediateDirectory();
    if (intermediateDir.empty()) {
        intermediateDir = scriptsDir.parent_path() / "Intermediate" / "Scripts";
    }

    Kite::CompileRequest request = compiler.CreateRequest(m_CompileOwner.GetToken());
    request.ProjectScriptsDirectory = scriptsDir;
    request.IntermediateBuildDirectory = intermediateDir;
    request.EngineSourceDirectory = runtimeReq.EngineSourceDirectory;
    request.EngineBuildDirectory = Kite::PathFromUtf8(KITE_RUNTIME_BUILD_DIRECTORY);
    request.CMakeExecutable = runtimeReq.CMake;
    request.Generator = runtimeReq.Generator;
    request.GeneratorToolset = runtimeReq.GeneratorToolset;
    request.GeneratorInstance = runtimeReq.GeneratorInstance;
    request.WindowsSDK = runtimeReq.WindowsSDK;
    request.BuildConfig = KITE_RUNTIME_CONFIGURATION;
    request.Target = "KiteScripts";

    m_ScriptCompileStatusText = "Compiling...";
    m_ScriptCompileStatusColor = ImVec4(0.95f, 0.75f, 0.15f, 1.0f);
    KITE_INFO("Editor: Starting background script compilation from '{0}' into '{1}' ({2})...",
        Kite::PathToUtf8(scriptsDir), Kite::PathToUtf8(intermediateDir), request.BuildConfig);

    compiler.CompileAsync(request, [this](const Kite::CompilationResult& result) {
        if (WorkFrozen()) return;
        if (result.Success) {
            Kite::HotReloadResult reloadResult;
            if (!result.OutputDllPath.empty() &&
                Kite::ScriptHotReloadManager::Get().GetSourceDllPath() != result.OutputDllPath) {
                if (Kite::ScriptHotReloadManager::Get().SwitchProjectModule(result.OutputDllPath)) {
                    reloadResult.Success = true;
                    reloadResult.ScriptCount = Kite::ScriptHotReloadManager::Get().GetLoadedScriptCount();
                } else {
                    reloadResult.Success = false;
                    reloadResult.Message = "Failed to switch project script module after compile";
                }
            } else {
                reloadResult = Kite::ScriptHotReloadManager::Get().Reload(m_Scene, m_SceneState == SceneState::Play);
            }
            if (reloadResult.Success) {
                char buf[64];
                snprintf(buf, sizeof(buf), "[OK] Reloaded in %.2fs", result.DurationSeconds);
                m_ScriptCompileStatusText = buf;
                m_ScriptCompileStatusColor = ImVec4(0.20f, 0.75f, 0.35f, 1.0f);
                m_CompileNotificationTimer = 4.0f;
                m_CompileNotificationMessage = m_ScriptCompileStatusText;
                KITE_INFO("Editor: C++ Scripts recompiled and hot-reloaded successfully in {0:.2f}s ({1} script(s) active).",
                    result.DurationSeconds, reloadResult.ScriptCount);
            } else {
                if (reloadResult.RequiresSimulationStop && m_SceneState == SceneState::Play) OnScenePause();
                m_ScriptCompileStatusText = "[!] Reload Failed";
                m_ScriptCompileStatusColor = ImVec4(0.95f, 0.35f, 0.20f, 1.0f);
                KITE_ERROR("Editor: Script reload failed: {0}", reloadResult.Message);
            }
        } else {
            char buf[64];
            snprintf(buf, sizeof(buf), "[X] Failed (%d errors)", result.ErrorCount);
            m_ScriptCompileStatusText = buf;
            m_ScriptCompileStatusColor = ImVec4(0.95f, 0.20f, 0.20f, 1.0f);
            KITE_ERROR("Editor: Script compilation failed with {0} errors, {1} warnings.",
                result.ErrorCount, result.WarningCount);
        }
        m_ScriptCompileStatusTimer = 5.0f;
    });
}

void EditorLayer::OpenInVisualStudio() {
    std::filesystem::path slnPath = std::filesystem::current_path() / "build" / "KiteEngine.sln";
    if (!std::filesystem::exists(slnPath)) {
        slnPath = std::filesystem::current_path() / "KiteEngine.sln";
    }
#ifdef _WIN32
    if (std::filesystem::exists(slnPath)) {
        ShellExecuteA(NULL, "open", Kite::PathToUtf8(slnPath).c_str(), NULL, NULL, SW_SHOWNORMAL);
        KITE_INFO("Editor: Opened Visual Studio solution '{0}'", Kite::PathToUtf8(slnPath));
    } else {
        ShellExecuteA(NULL, "open", std::filesystem::current_path().string().c_str(), NULL, NULL, SW_SHOWNORMAL);
        KITE_INFO("Editor: Opened project folder '{0}'", std::filesystem::current_path().string());
    }
#endif
}

void EditorLayer::OpenScriptsDirectory() {
    std::filesystem::path scriptsDir = Kite::Project::GetScriptDirectory();
    if (!std::filesystem::exists(scriptsDir)) {
        std::filesystem::create_directories(scriptsDir);
    }
#ifdef _WIN32
    ShellExecuteA(NULL, "open", Kite::PathToUtf8(scriptsDir).c_str(), NULL, NULL, SW_SHOWNORMAL);
    KITE_INFO("Editor: Opened scripts directory '{0}'", Kite::PathToUtf8(scriptsDir));
#endif
}

void EditorLayer::NewScene() {
    if (!CheckDocuments("new-scene", "Save or discard edits before creating a scene.", [this] { NewScene(); })) return;
    m_CompileOwner.Invalidate();
    Kite::ScriptCompiler::Get().Cancel();
    Kite::ScriptCompiler::Get().WaitForCompletion();
    m_CompileOwner.Reset();
    StopPilotingCamera();
    if (m_SceneState != SceneState::Edit) {
        OnSceneStop();
    }

    m_InitialDynamicStates.clear();
    m_SimulationDriver.Reset();

    m_Scene->Clear();
    m_PhysicsScene = std::make_unique<Kite::PhysicsScene>(BuildProjectPhysicsSettings());
    ApplyProjectPhysicsSettingsToEditor();
    m_CurrentScenePath.clear();

    m_SceneHierarchyPanel.SetContext(m_Scene.get(), m_PhysicsScene.get());
    if (auto proj = Kite::Project::GetActive()) {
        Kite::LayerCollisionMatrix matrix;
        matrix.Rows = proj->GetConfig().LayerCollisionMatrix;
        m_PhysicsScene->SetLayerCollisionMatrix(matrix);
        m_SceneHierarchyPanel.SetLayerNames(proj->GetConfig().LayerNames);
    }
    m_UIPalettePanel.SetContext(m_Scene.get());
    m_AssetPreviewPanel.SetSceneContext(m_Scene.get(), m_PhysicsScene.get(), &m_SerializerContext);
    m_PrefabStudioPanel.SetSceneContext(m_Scene.get(), m_PhysicsScene.get(), &m_SerializerContext);
    PropagateSceneContextToWorkspaceTabs();
    m_CompileNotificationMessage = "Created new empty scene";
    m_SceneSavedData = SerializeEditorScene();
    m_SceneHistory.Clear();
    m_SceneHistory.MarkSaved();
    m_CompileNotificationTimer = 3.5f;
    UpdateWindowTitle();
    KITE_INFO("Editor: Created new empty scene");
}



void EditorLayer::OpenScene(const std::filesystem::path& filepath) {
    if (!CheckDocuments("open-scene", "Save or discard edits before opening a scene.", [this, filepath] { OpenScene(filepath); })) return;
    std::filesystem::path targetPath = filepath;
    if (targetPath.empty()) {
        auto scenesDir = Kite::FileSystem::ResolveAssetPath("Scenes");
        if (!std::filesystem::exists(scenesDir)) {
            const auto legacyScenesDir = Kite::FileSystem::ResolveAssetPath("scenes");
            if (std::filesystem::exists(legacyScenesDir)) scenesDir = legacyScenesDir;
            else std::filesystem::create_directories(scenesDir);
        }
        std::string defaultPathStr = Kite::PathToUtf8(scenesDir);

        std::string selected = Kite::FileDialogs::OpenFile("Kite Scene (*.kitescene)\0*.kitescene\0All Files (*.*)\0*.*\0", defaultPathStr.c_str());
        if (selected.empty()) {
            return;
        }
        targetPath = Kite::PathFromUtf8(selected);
    }

    if (!std::filesystem::exists(targetPath)) {
        KITE_WARN("Editor: Scene file does not exist: '{0}'", Kite::PathToUtf8(targetPath));
        return;
    }

    StopPilotingCamera();
    if (m_SceneState != SceneState::Edit) {
        OnSceneStop();
    }

    m_CompileOwner.Invalidate();
    Kite::ScriptCompiler::Get().Cancel();
    Kite::ScriptCompiler::Get().WaitForCompletion();
    m_CompileOwner.Reset();
    m_InitialDynamicStates.clear();
    m_SimulationDriver.Reset();

    // 3. Create a fresh PhysicsScene; rendering remains owned by the view service
    m_Scene->Clear();
    m_PhysicsScene = std::make_unique<Kite::PhysicsScene>(BuildProjectPhysicsSettings());
    ApplyProjectPhysicsSettingsToEditor();
    if (auto proj = Kite::Project::GetActive()) {
        Kite::LayerCollisionMatrix matrix;
        matrix.Rows = proj->GetConfig().LayerCollisionMatrix;
        m_PhysicsScene->SetLayerCollisionMatrix(matrix);
    }

    Kite::SceneSerializer serializer(m_Scene.get(), m_PhysicsScene.get());
    serializer.SetContext(m_SerializerContext);

    if (serializer.Deserialize(targetPath)) {
        m_CurrentScenePath = targetPath;
        m_SceneSavedData = SerializeEditorScene();
        m_SceneHistory.Clear();
        m_SceneHistory.MarkSaved();

        // Cache initial dynamic states for ResetSimulation()
        auto rbView = m_Scene->GetRegistry().view<Kite::RigidBody3D, Kite::TransformComponent>();
        for (auto entityID : rbView) {
            const auto& rb = rbView.get<Kite::RigidBody3D>(entityID);
            const auto& tc = rbView.get<Kite::TransformComponent>(entityID);
            if (rb.IsDynamic && !rb.RuntimeBodyID.IsInvalid()) {
                m_InitialDynamicStates[rb.RuntimeBodyID.GetIndexAndSequenceNumber()] = { tc.Translation, tc.Rotation };
            }
        }


        m_SceneHierarchyPanel.SetContext(m_Scene.get(), m_PhysicsScene.get());
    if (auto proj = Kite::Project::GetActive()) {
        m_SceneHierarchyPanel.SetLayerNames(proj->GetConfig().LayerNames);
    }
        m_UIPalettePanel.SetContext(m_Scene.get());
        m_AssetPreviewPanel.SetSceneContext(m_Scene.get(), m_PhysicsScene.get(), &m_SerializerContext);
        m_PrefabStudioPanel.SetSceneContext(m_Scene.get(), m_PhysicsScene.get(), &m_SerializerContext);
        PropagateSceneContextToWorkspaceTabs();

        m_CompileNotificationMessage = "Loaded scene: " + Kite::PathToUtf8(targetPath.filename());
        m_CompileNotificationTimer = 3.5f;
        UpdateWindowTitle();
        KITE_INFO("Editor: Successfully loaded scene from '{0}'", Kite::PathToUtf8(targetPath));
    }
}

bool EditorLayer::SaveScene(const std::filesystem::path& filepath) {
    if (m_Closing || m_PluginRestart.IsWaiting() || (m_PluginSession && m_PluginSession->IsBuilding())) return false;
    try {
    if (filepath.empty() && m_CurrentScenePath.empty()) {
        return SaveSceneAs();
    }

    auto targetPath = filepath.empty() ? m_CurrentScenePath : filepath;

    std::string conflict;
    if (!Kite::DocumentGuard::ValidateSaveTargets(CollectDocuments(), conflict)) {
        m_PluginsPanel.SetExternalError(conflict); return false;
    }

    // Always serialize pristine EditorScene even if simulation is active (Phase 18.2)
    auto* authored = m_EditorScene ? m_EditorScene.get() : m_Scene.get();
    if (!authored) return false;
    if (auto* partition = Kite::WorldStream::Get(*authored); partition && partition->IsOpen()) {
        m_PluginsPanel.SetExternalError("Save the complete authoring document after closing the live preview.");
        return false;
    }
    Kite::SceneSerializer serializer(authored, EditorPhysics());
    serializer.SetContext(m_SerializerContext);

    bool saved = false;
    if (Kite::WorldPartitionDocument::Get(*authored)) {
        std::string error;
        saved = serializer.SaveCanvasDocuments(error) &&
                Kite::Editor::WorldRegionSession::Write(targetPath, serializer.SerializeToString(), error);
        if (!saved) m_PluginsPanel.SetExternalError(error);
    } else saved = serializer.Serialize(targetPath);
    if (saved) {
        m_CurrentScenePath = targetPath;
        m_SceneSavedData = SerializeEditorScene();
        m_SceneHistory.MarkSaved();
        m_CompileNotificationMessage = "Saved scene: " + Kite::PathToUtf8(targetPath.filename());
        m_CompileNotificationTimer = 3.5f;
        UpdateWindowTitle();
        KITE_INFO("Editor: Successfully saved scene to '{0}'", Kite::PathToUtf8(targetPath));
        return true;
    }
    } catch (const std::exception& error) { KITE_ERROR("Could not save scene: {0}", error.what()); }
    return false;
}

bool EditorLayer::SaveSceneAs() {
    auto scenesDir = Kite::FileSystem::ResolveAssetPath("Scenes");
    if (!std::filesystem::exists(scenesDir)) {
        const auto legacyScenesDir = Kite::FileSystem::ResolveAssetPath("scenes");
        if (std::filesystem::exists(legacyScenesDir)) scenesDir = legacyScenesDir;
        else std::filesystem::create_directories(scenesDir);
    }
    std::string defaultPathStr = Kite::PathToUtf8(scenesDir);

    std::string filepath = Kite::FileDialogs::SaveFile("Kite Scene (*.kitescene)\0*.kitescene\0All Files (*.*)\0*.*\0", defaultPathStr.c_str(), "kitescene");
    if (!filepath.empty()) {
        auto target = Kite::PathFromUtf8(filepath);
        if (target.extension() != ".kitescene") {
            target += ".kitescene";
        }
        return SaveScene(target);
    }
    return false;
}

void EditorLayer::NewProject() {
    if (m_SceneState != SceneState::Edit) { m_PluginsPanel.SetExternalError("Stop simulation before changing projects"); m_ShowPluginsPanel = true; return; }
    if (!CheckDocuments("new-project", "Save or discard edits before creating a project.", [this] { NewProject(); })) return;
    m_CompileOwner.Invalidate();
    Kite::ScriptCompiler::Get().Cancel();
    Kite::ScriptCompiler::Get().WaitForCompletion();
    m_CompileOwner.Reset();

    auto defaultDir = std::filesystem::current_path();
    std::string filepath = Kite::FileDialogs::SaveFile("Kite Project (*.kiteproj)\0*.kiteproj\0All Files (*.*)\0*.*\0", Kite::PathToUtf8(defaultDir).c_str(), "kiteproj");
    if (filepath.empty()) return;

    auto target = Kite::PathFromUtf8(filepath);
    if (target.extension() != ".kiteproj") {
        target += ".kiteproj";
    }

    auto projectDir = target.parent_path();
    auto assetDir = projectDir / "Content";
    std::filesystem::create_directories(projectDir / "Config");
    std::filesystem::create_directories(assetDir / "Scenes");
    std::filesystem::create_directories(assetDir / "Models");
    std::filesystem::create_directories(assetDir / "Materials");
    std::filesystem::create_directories(assetDir / "Textures");
    std::filesystem::create_directories(assetDir / "Shaders");
    std::filesystem::create_directories(projectDir / "Source");
    std::filesystem::create_directories(projectDir / "Plugins");
    std::filesystem::create_directories(projectDir / "Intermediate");
    std::filesystem::create_directories(projectDir / "Saved" / "Logs");
    std::filesystem::create_directories(projectDir / "Saved" / "Screenshots");

    auto project = Kite::Project::New(projectDir);
    project->GetConfig().Name = Kite::PathToUtf8(target.stem());
    project->GetConfig().AssetDirectory = "Content";
    project->GetConfig().ScriptDirectory = "Source";
    project->GetConfig().StartScene.clear();

    if (!m_Attaching) {
        Kite::ProjectSerializer serializer(project);
        if (serializer.Serialize(target)) LaunchProjectRestart(target, "dx12");
        return;
    }
    const auto previousProject = Kite::Project::GetActive();
    Kite::Project::SetActive(project);
    if (!Kite::Project::SaveActive(target)) {
        Kite::Project::SetActive(previousProject);
        return;
    }
    m_CurrentProjectPath = target;
    SyncProjectScriptEnvironment();

    // Create new scene in project's scenes directory
    NewScene();

    Kite::AssetManager::SetAssetDirectory(Kite::Project::GetAssetDirectory());
    m_ContentBrowserPanel.SetRootPath(Kite::Project::GetAssetDirectory());
    m_PluginsPanel.SetActiveProject(project, m_CurrentProjectPath);
    ApplyProjectRenderSettingsToEditor();
    ApplyProjectPhysicsSettingsToEditor();
    m_CompileNotificationMessage = "Created project: " + project->GetConfig().Name;
    m_CompileNotificationTimer = 4.0f;
    UpdateWindowTitle();
    KITE_INFO("Editor: Created and activated new project '{0}' at '{1}'", project->GetConfig().Name, Kite::PathToUtf8(target));
}

void EditorLayer::OpenProject(const std::filesystem::path& filepath) {
    if (m_SceneState != SceneState::Edit) { m_PluginsPanel.SetExternalError("Stop simulation before changing projects"); m_ShowPluginsPanel = true; return; }
    if (!CheckDocuments("open-project", "Save or discard edits before opening a project.", [this, filepath] { OpenProject(filepath); })) return;
    std::filesystem::path target = filepath;
    if (target.empty()) {
        auto currentDir = m_CurrentProjectPath.empty() ? std::filesystem::current_path() : m_CurrentProjectPath.parent_path();
        std::string selected = Kite::FileDialogs::OpenFile("Kite Project (*.kiteproj)\0*.kiteproj\0All Files (*.*)\0*.*\0", Kite::PathToUtf8(currentDir).c_str());
        if (selected.empty()) return;
        target = Kite::PathFromUtf8(selected);
    }

    if (!std::filesystem::exists(target)) {
        KITE_WARN("Editor: Project file does not exist: '{0}'", Kite::PathToUtf8(target));
        return;
    }

    if (!m_Attaching) {
        auto project = std::make_shared<Kite::Project>(); Kite::ProjectSerializer serializer(project);
        if (!serializer.Deserialize(target)) return;
        auto backend = project->GetConfig().RHIBackend;
        LaunchProjectRestart(target, backend == "Vulkan" ? "vulkan" : "dx12");
        return;
    }

    auto project = Kite::Project::Load(target);
    if (project) {
        m_CurrentProjectPath = target;
        Kite::AssetManager::SetAssetDirectory(Kite::Project::GetAssetDirectory());
        m_ContentBrowserPanel.SetRootPath(Kite::Project::GetAssetDirectory());
        SyncProjectScriptEnvironment();
        m_PluginsPanel.SetActiveProject(project, m_CurrentProjectPath);
        ApplyProjectRenderSettingsToEditor();
        ApplyProjectPhysicsSettingsToEditor();

        // Load project's StartScene if specified
        const auto& startSceneRel = project->GetConfig().StartScene;
        if (!startSceneRel.empty()) {
            auto startScenePath = Kite::Project::GetAssetDirectory() / startSceneRel;
            if (std::filesystem::exists(startScenePath)) {
                OpenScene(startScenePath);
            } else {
                NewScene();
            }
        } else {
            NewScene();
        }

        m_CompileNotificationMessage = "Loaded project: " + project->GetConfig().Name;
        m_CompileNotificationTimer = 4.0f;
        UpdateWindowTitle();
        KITE_INFO("Editor: Successfully opened project '{0}'", Kite::PathToUtf8(target));
    } else {
        KITE_ERROR("Editor: Failed to load project from '{0}'", Kite::PathToUtf8(target));
    }
}

void EditorLayer::SaveProject() {
    if (WorkFrozen()) return;
    if (m_CurrentProjectPath.empty()) {
        SaveProjectAs();
        return;
    }
    if (Kite::Project::SaveActive(m_CurrentProjectPath)) {
        m_CompileNotificationMessage = "Saved project configuration";
        m_CompileNotificationTimer = 3.5f;
        KITE_INFO("Editor: Saved project to '{0}'", Kite::PathToUtf8(m_CurrentProjectPath));
    }
}

void EditorLayer::SaveProjectAs() {
    if (m_SceneState != SceneState::Edit) { m_PluginsPanel.SetExternalError("Stop simulation before relocating the project"); m_ShowPluginsPanel = true; return; }
    if (!CheckDocuments("save-project-as", "Save or discard document edits before saving the project to a new location.", [this] { SaveProjectAs(); })) return;
    auto currentDir = m_CurrentProjectPath.empty() ? std::filesystem::current_path() : m_CurrentProjectPath.parent_path();
    std::string filepath = Kite::FileDialogs::SaveFile("Kite Project (*.kiteproj)\0*.kiteproj\0All Files (*.*)\0*.*\0", Kite::PathToUtf8(currentDir).c_str(), "kiteproj");
    if (!filepath.empty()) {
        auto target = Kite::PathFromUtf8(filepath);
        if (target.extension() != ".kiteproj") {
            target += ".kiteproj";
        }
        const auto project = Kite::Project::GetActive();
        if (!project) return;
        const auto previousName = project->GetConfig().Name;
        const auto previousAssets = Kite::Project::GetAssetDirectory();
        project->GetConfig().Name = Kite::PathToUtf8(target.stem());
        if (!Kite::Project::SaveActive(target)) {
            project->GetConfig().Name = previousName;
            return;
        }
        m_CurrentProjectPath = target;
        m_PluginsPanel.SetProjectPath(target);
        RelocateCleanDocuments(previousAssets, Kite::Project::GetAssetDirectory());
        if (m_PluginSession) { m_PluginSession->SetProjectFile(target); RefreshPluginPanel(false); }
        if (!m_CurrentScenePath.empty()) {
            const auto relativeScene = m_CurrentScenePath.lexically_relative(previousAssets);
            if (!relativeScene.empty() && *relativeScene.begin() != "..") {
                m_CurrentScenePath = Kite::Project::GetAssetDirectory() / relativeScene;
            }
        }
        Kite::AssetManager::SetAssetDirectory(Kite::Project::GetAssetDirectory());
        m_ContentBrowserPanel.SetRootPath(Kite::Project::GetAssetDirectory());
        SyncProjectScriptEnvironment();
        m_CompileNotificationMessage = "Saved project: " + project->GetConfig().Name;
        m_CompileNotificationTimer = 3.5f;
        UpdateWindowTitle();
    }
}

void EditorLayer::UpdateWindowTitle() {
    std::string projName = "No Project";
    if (auto active = Kite::Project::GetActive()) {
        projName = active->GetConfig().Name;
    }
    std::string sceneName = m_CurrentScenePath.empty() ? "Untitled" : Kite::PathToUtf8(m_CurrentScenePath.filename());
    if (m_SceneHistory.IsDirty()) {
        sceneName += "*";
    }
    Kite::Application::Get().GetWindow().SetTitle("Kite Engine - " + projName + " - [" + sceneName + "]");
}

bool EditorLayer::UndoSceneEdit() {
    if (m_SceneState != SceneState::Edit || !m_Scene || WorkFrozen()) return false;
    if (m_GizmoTransactionActive || m_PilotTransactionActive || m_SceneHistory.IsTransactionOpen()) {
        m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
        m_GizmoTransactionActive = false;
        m_PilotTransactionActive = false;
    }
    Kite::UUID selectedUUID{ 0 };
    if (const auto sel = m_SceneHierarchyPanel.GetSelectedEntity(); sel && sel.HasComponent<Kite::IDComponent>()) {
        selectedUUID = sel.GetUUID();
    }
    if (!m_SceneHistory.Undo(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext)) {
        return false;
    }
    m_SceneHierarchyPanel.SetSelectedEntity(
        static_cast<Kite::u64>(selectedUUID) != 0 ? m_Scene->GetEntityByUUID(selectedUUID) : Kite::Entity{});
    UpdateWindowTitle();
    return true;
}

bool EditorLayer::RedoSceneEdit() {
    if (m_SceneState != SceneState::Edit || !m_Scene || WorkFrozen()) return false;
    if (m_GizmoTransactionActive || m_PilotTransactionActive || m_SceneHistory.IsTransactionOpen()) {
        m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
        m_GizmoTransactionActive = false;
        m_PilotTransactionActive = false;
    }
    Kite::UUID selectedUUID{ 0 };
    if (const auto sel = m_SceneHierarchyPanel.GetSelectedEntity(); sel && sel.HasComponent<Kite::IDComponent>()) {
        selectedUUID = sel.GetUUID();
    }
    if (!m_SceneHistory.Redo(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext)) {
        return false;
    }
    m_SceneHierarchyPanel.SetSelectedEntity(
        static_cast<Kite::u64>(selectedUUID) != 0 ? m_Scene->GetEntityByUUID(selectedUUID) : Kite::Entity{});
    UpdateWindowTitle();
    return true;
}


Kite::ProjectRenderSettings EditorLayer::BuildEditorProjectRenderSettings() const {
    Kite::ProjectRenderSettings ps;
    ps.EnableShadows = m_EnableShadows;
    ps.EnableSkybox = m_EnableSkybox;
    ps.EnableGTAO = m_EnableGTAO;
    ps.EnableContactShadows = m_EnableContactShadows;
    ps.EnableBloom = m_EnableBloom;
    ps.EnableSubsurfaceScattering = m_EnableSubsurfaceScattering;
    ps.EnableVolumetricFog = m_EnableSceneFog;
    ps.EnableDDGI = m_EnableSceneDDGI;
    ps.FogOverride = m_ViewportFogOverride.has_value() ? (*m_ViewportFogOverride ? 1 : 0) : -1;
    ps.FogQuality = m_FogQuality;
    ps.QualityPreset = m_QualityPreset;
    ps.GTAOSliceCount = m_GTAOSliceCount;
    ps.GTAOStepCount = m_GTAOStepCount;
    ps.ContactShadowSteps = m_ContactShadowSteps;
    ps.SSRMaxSteps = m_SSRMaxSteps;
    ps.RenderScale = m_RenderScale;
    ps.FogTemporalWeight = m_FogTemporalWeight;
    ps.DDGIOverride = m_ViewportDDGIOverride.has_value() ? (*m_ViewportDDGIOverride ? 1 : 0) : -1;
    ps.EnableToneMapping = m_EnableToneMapping;
    ps.ToneMappingMode = m_ToneMappingMode;
    ps.Exposure = m_Exposure;
    ps.Gamma = m_Gamma;
    ps.WhitePoint = m_WhitePoint;
    ps.AgXPunchy = m_AgXPunchy;
    ps.UseExactSRGBOETF = m_UseExactSRGBOETF;
    ps.ColorContrast = m_ColorContrast;
    ps.ColorSaturation = m_ColorSaturation;
    ps.VignetteIntensity = m_VignetteIntensity;
    ps.WhiteBalanceTemperature = m_WhiteBalanceTemperature;
    ps.WhiteBalanceTint = m_WhiteBalanceTint;
    ps.ColorLift = m_ColorLift;
    ps.ColorGamma = m_ColorGamma;
    ps.ColorGain = m_ColorGain;
    ps.ColorLUTIntensity = m_ColorLUTIntensity;
    ps.ColorLUTPath = m_ColorLUTPath;
    ps.UsePhysicalCameraExposure = m_UsePhysicalCameraExposure;
    ps.CameraAperture = m_CameraAperture;
    ps.CameraShutterSpeed = m_CameraShutterSpeed;
    ps.CameraISO = m_CameraISO;
    ps.ExposureCompensationEV = m_ExposureCompensationEV;
    ps.AutoExposureMinEV100 = m_AutoExposureMinEV100;
    ps.AutoExposureMaxEV100 = m_AutoExposureMaxEV100;
    ps.EnableDepthOfField = m_EnableDepthOfField;
    ps.DOFFocusDistance = m_DOFFocusDistance;
    ps.DOFFocalLengthMm = m_DOFFocalLengthMm;
    ps.DOFAperture = m_DOFAperture;
    ps.DOFSensorHeightMm = m_DOFSensorHeightMm;
    ps.DOFMaxBlurRadiusPx = m_DOFMaxBlurRadiusPx;
    ps.DOFSampleCount = m_DOFSampleCount;
    ps.EnableMotionBlur = m_EnableMotionBlur;
    ps.MotionBlurIntensity = m_MotionBlurIntensity;
    ps.MotionBlurMaxVelocityPx = m_MotionBlurMaxVelocityPx;
    ps.MotionBlurSampleCount = m_MotionBlurSampleCount;
    ps.EnableAutoExposure = m_EnableAutoExposure;
    ps.AutoExposureMin = m_AutoExposureMin;
    ps.AutoExposureMax = m_AutoExposureMax;
    ps.AutoExposureSpeed = m_AutoExposureSpeed;
    ps.AutoExposureKeyValue = m_AutoExposureKeyValue;
    ps.EnableFXAA = m_EnableFXAA;
    ps.EnableTAA = m_EnableTAA;
    ps.MSAASamples = m_MSAASamples;
    ps.EnableSSR = m_EnableSSR;
    ps.EnablePlanarReflections = m_EnablePlanarReflections;
    ps.PlanarReflectionResolutionScale = m_PlanarReflectionResolutionScale;
    ps.PlanarReflectionStrength = m_PlanarReflectionStrength;
    ps.PlanarReflectionMaxRoughness = m_PlanarReflectionMaxRoughness;
    ps.ReflectionCaptureMaxProbesPerFrame = m_ReflectionCaptureMaxProbesPerFrame;
    ps.ReflectionCaptureMaxFacesPerFrame = m_ReflectionCaptureMaxFacesPerFrame;
    ps.ReflectionCaptureCacheBudgetBytes = static_cast<uint64_t>(std::clamp(m_ReflectionCaptureCacheBudgetMB, 8, 512)) * 1024ull * 1024ull;
    ps.EnableVirtualShadowMaps = m_EnableVirtualShadowMaps;
    ps.VSMFilterMode = m_VSMFilterMode;
    ps.VSMDirectionalClipmapCount = m_VSMDirectionalClipmapCount;
    ps.VSMPhysicalPoolBudgetMB = m_VSMPhysicalPoolBudgetMB;
    ps.VSMLocalLightMaxResolution = m_VSMLocalLightMaxResolution;
    ps.EnableClusteredLighting = m_EnableClusteredLighting;
    ps.EnableBindlessMaterials = m_EnableBindlessMaterials;
    ps.EnableDecals = m_EnableDecals;
    ps.EnableRayTracing = m_EnableRayTracing;
    ps.RTQualityPreset = m_RTQualityPreset;
    ps.EnableRTShadows = m_EnableRTShadows;
    ps.EnableRTReflections = m_EnableRTReflections;
    ps.SSRBackend = m_SSRBackend;
    ps.RTShadowSamplesPerPixel = m_RTShadowSamples;
    ps.RayTracingMaxDistance = m_RayTracingMaxDistance;
    ps.EnableWater = m_EnableWater;
    ps.WaterQuality = m_WaterQuality;
    ps.TerrainQuality = m_TerrainQuality;
    Kite::RenderSettingsSync::ClampProjectRenderSettings(ps);
    return ps;
}

void EditorLayer::ApplyProjectRenderSettingsToEditor() {
    const auto activeProj = Kite::Project::GetActive();
    Kite::ProjectRenderSettings ps = activeProj
        ? activeProj->GetConfig().RenderSettings
        : Kite::ProjectRenderSettings{};
    Kite::RenderSettingsSync::ClampProjectRenderSettings(ps);

    m_EnableShadows = ps.EnableShadows;
    m_EnableSkybox = ps.EnableSkybox;
    m_EnableGTAO = ps.EnableGTAO;
    m_EnableContactShadows = ps.EnableContactShadows;
    m_EnableBloom = ps.EnableBloom;
    m_EnableSubsurfaceScattering = ps.EnableSubsurfaceScattering;
    m_EnableSceneFog = ps.EnableVolumetricFog;
    m_EnableSceneDDGI = ps.EnableDDGI;
    if (ps.FogOverride < 0) m_ViewportFogOverride.reset();
    else m_ViewportFogOverride = (ps.FogOverride != 0);
    m_FogQuality = ps.FogQuality;
    m_QualityPreset = std::clamp(ps.QualityPreset, 0, 4);
    m_GTAOSliceCount = std::clamp(ps.GTAOSliceCount, 2, 8);
    m_GTAOStepCount = std::clamp(ps.GTAOStepCount, 2, 8);
    m_ContactShadowSteps = std::clamp(ps.ContactShadowSteps, 8, 32);
    m_SSRMaxSteps = std::clamp(ps.SSRMaxSteps, 16, 96);
    m_RenderScale = std::isfinite(ps.RenderScale) ? std::clamp(ps.RenderScale, 0.50f, 1.00f) : 1.0f;
    m_FogTemporalWeight = ps.FogTemporalWeight;
    if (ps.DDGIOverride < 0) m_ViewportDDGIOverride.reset();
    else m_ViewportDDGIOverride = (ps.DDGIOverride != 0);

    m_EnableToneMapping = ps.EnableToneMapping;
    m_ToneMappingMode = ps.ToneMappingMode;
    m_Exposure = ps.Exposure;
    m_Gamma = ps.Gamma;
    m_WhitePoint = ps.WhitePoint;
    m_AgXPunchy = ps.AgXPunchy;
    m_UseExactSRGBOETF = ps.UseExactSRGBOETF;
    m_ColorContrast = ps.ColorContrast;
    m_ColorSaturation = ps.ColorSaturation;
    m_VignetteIntensity = ps.VignetteIntensity;
    m_WhiteBalanceTemperature = ps.WhiteBalanceTemperature;
    m_WhiteBalanceTint = ps.WhiteBalanceTint;
    m_ColorLift = ps.ColorLift;
    m_ColorGamma = ps.ColorGamma;
    m_ColorGain = ps.ColorGain;
    m_ColorLUTIntensity = ps.ColorLUTIntensity;
    m_ColorLUTPath = ps.ColorLUTPath;
    m_UsePhysicalCameraExposure = ps.UsePhysicalCameraExposure;
    m_CameraAperture = ps.CameraAperture;
    m_CameraShutterSpeed = ps.CameraShutterSpeed;
    m_CameraISO = ps.CameraISO;
    m_ExposureCompensationEV = ps.ExposureCompensationEV;
    m_AutoExposureMinEV100 = ps.AutoExposureMinEV100;
    m_AutoExposureMaxEV100 = ps.AutoExposureMaxEV100;
    m_EnableDepthOfField = ps.EnableDepthOfField;
    m_DOFFocusDistance = ps.DOFFocusDistance;
    m_DOFFocalLengthMm = ps.DOFFocalLengthMm;
    m_DOFAperture = ps.DOFAperture;
    m_DOFSensorHeightMm = ps.DOFSensorHeightMm;
    m_DOFMaxBlurRadiusPx = ps.DOFMaxBlurRadiusPx;
    m_DOFSampleCount = ps.DOFSampleCount;
    m_EnableMotionBlur = ps.EnableMotionBlur;
    m_MotionBlurIntensity = ps.MotionBlurIntensity;
    m_MotionBlurMaxVelocityPx = ps.MotionBlurMaxVelocityPx;
    m_MotionBlurSampleCount = ps.MotionBlurSampleCount;
    m_EnableAutoExposure = ps.EnableAutoExposure;
    m_AutoExposureMin = ps.AutoExposureMin;
    m_AutoExposureMax = ps.AutoExposureMax;
    m_AutoExposureSpeed = ps.AutoExposureSpeed;
    m_AutoExposureKeyValue = ps.AutoExposureKeyValue;
    m_EnableFXAA = ps.EnableFXAA;
    m_EnableTAA = ps.EnableTAA;
    m_MSAASamples = ps.MSAASamples;

    m_EnableSSR = ps.EnableSSR;
    m_EnablePlanarReflections = ps.EnablePlanarReflections;
    m_PlanarReflectionResolutionScale = ps.PlanarReflectionResolutionScale;
    m_PlanarReflectionStrength = ps.PlanarReflectionStrength;
    m_PlanarReflectionMaxRoughness = ps.PlanarReflectionMaxRoughness;
    m_ReflectionCaptureMaxProbesPerFrame = ps.ReflectionCaptureMaxProbesPerFrame;
    m_ReflectionCaptureMaxFacesPerFrame = ps.ReflectionCaptureMaxFacesPerFrame;
    m_ReflectionCaptureCacheBudgetMB = static_cast<int>(std::clamp<uint64_t>(
        ps.ReflectionCaptureCacheBudgetBytes / (1024ull * 1024ull), 8ull, 512ull));
    m_EnableVirtualShadowMaps = ps.EnableVirtualShadowMaps;
    m_VSMFilterMode = ps.VSMFilterMode;
    m_VSMDirectionalClipmapCount = ps.VSMDirectionalClipmapCount;
    m_VSMPhysicalPoolBudgetMB = ps.VSMPhysicalPoolBudgetMB;
    m_VSMLocalLightMaxResolution = ps.VSMLocalLightMaxResolution;
    m_EnableClusteredLighting = ps.EnableClusteredLighting;
    m_EnableBindlessMaterials = ps.EnableBindlessMaterials;
    m_EnableDecals = ps.EnableDecals;
    m_EnableRayTracing = ps.EnableRayTracing;
    m_RTQualityPreset = ps.RTQualityPreset;
    m_EnableRTShadows = ps.EnableRTShadows;
    m_EnableRTReflections = ps.EnableRTReflections;
    m_SSRBackend = ps.SSRBackend;
    m_RTShadowSamples = ps.RTShadowSamplesPerPixel;
    m_RayTracingMaxDistance = ps.RayTracingMaxDistance;
    m_EnableWater = ps.EnableWater;
    m_WaterQuality = std::clamp(ps.WaterQuality, 0, 3);
    m_TerrainQuality = std::clamp(ps.TerrainQuality, 0, 3);
}

Kite::PhysicsSettings EditorLayer::BuildProjectPhysicsSettings() const {
    const auto activeProj = Kite::Project::GetActive();
    const Kite::ProjectPhysicsSettings ps = activeProj
        ? activeProj->GetConfig().PhysicsSettings
        : Kite::ProjectPhysicsSettings{};
    Kite::PhysicsSettings out;
    out.MaxBodies = ps.MaxBodies;
    out.MaxBodyPairs = ps.MaxBodyPairs;
    out.MaxContactConstraints = ps.MaxContactConstraints;
    out.TempAllocatorSizeMB = ps.TempAllocatorSizeMB;
    out.Gravity = ps.Gravity;
    out.DefaultCollisionSteps = ps.CollisionSteps;
    out.NumVelocitySteps = ps.NumVelocitySteps;
    out.NumPositionSteps = ps.NumPositionSteps;
    out.BounceVelocityThreshold = ps.BounceVelocityThreshold;
    out.PenetrationSlop = ps.PenetrationSlop;
    out.AllowSleepingByDefault = ps.AllowSleepingByDefault;
    out.DeterministicSimulation = ps.DeterministicSimulation;
    return out;
}

void EditorLayer::ApplyProjectPhysicsSettingsToEditor() {
    const auto activeProj = Kite::Project::GetActive();
    const Kite::ProjectPhysicsSettings ps = activeProj
        ? activeProj->GetConfig().PhysicsSettings
        : Kite::ProjectPhysicsSettings{};
    m_SimulationDriver.GetClock().SetFixedTimestep(ps.FixedTimestep);
    m_SimulationDriver.GetClock().SetMaxFixedSubsteps(ps.MaxFixedSubsteps);
    if (m_PhysicsScene) {
        m_PhysicsScene->SetGravity(ps.Gravity);
        if (activeProj) {
            Kite::LayerCollisionMatrix matrix;
            matrix.Rows = activeProj->GetConfig().LayerCollisionMatrix;
            m_PhysicsScene->SetLayerCollisionMatrix(matrix);
        }
    }
}

void EditorLayer::ResetPhysicsDefaults() {
    auto activeProj = Kite::Project::GetActive();
    if (!activeProj) return;
    auto& cfg = activeProj->GetConfig();
    cfg.PhysicsSettings = Kite::ProjectPhysicsSettings{};
    cfg.HasAuthoredPhysicsSettings = true;
    cfg.LayerNames = Kite::ProjectConfig::MakeDefaultLayerNames();
    cfg.LayerCollisionMatrix = Kite::ProjectConfig::MakeDefaultLayerCollisionMatrix();
    m_SceneHierarchyPanel.SetLayerNames(cfg.LayerNames);
    ApplyProjectPhysicsSettingsToEditor();
}


void EditorLayer::SyncEditorRenderSettingsToProject() {
    const auto settings = BuildEditorProjectRenderSettings();
    if (auto activeProj = Kite::Project::GetActive()) {
        activeProj->GetConfig().RenderSettings = settings;
        activeProj->GetConfig().HasAuthoredRenderSettings = true;
    }
    Kite::SceneRenderSettings previewPolicy;
    const auto authoredFog = m_Scene ? Kite::ExtractVolumetricFog(*m_Scene) : std::nullopt;
    const auto authoredDDGI = m_Scene ? Kite::ExtractDDGIProbeGrid(*m_Scene) : std::nullopt;
    Kite::RenderSettingsSync::ApplyToSceneSettings(
        settings, previewPolicy, m_ViewportFogOverride, authoredFog.has_value(),
        m_ViewportDDGIOverride, authoredDDGI.has_value(), std::nullopt);
    m_AssetPreviewPanel.SetSceneRenderSettings(previewPolicy);
    PropagateRenderSettingsToWorkspaceTabs(previewPolicy);
}

void EditorLayer::ResetRenderFXDefaults() {
    Kite::ProjectRenderSettings defaults{};
    m_EnableShadows = defaults.EnableShadows;
    m_EnableSkybox = defaults.EnableSkybox;
    m_EnableGTAO = defaults.EnableGTAO;
    m_EnableContactShadows = defaults.EnableContactShadows;
    m_EnableBloom = defaults.EnableBloom;
    m_EnableSubsurfaceScattering = defaults.EnableSubsurfaceScattering;
    m_EnableSceneFog = defaults.EnableVolumetricFog;
    m_EnableSceneDDGI = defaults.EnableDDGI;
    m_ViewportFogOverride.reset();
    m_FogQuality = defaults.FogQuality;
    m_QualityPreset = defaults.QualityPreset;
    m_GTAOSliceCount = defaults.GTAOSliceCount;
    m_GTAOStepCount = defaults.GTAOStepCount;
    m_ContactShadowSteps = defaults.ContactShadowSteps;
    m_SSRMaxSteps = defaults.SSRMaxSteps;
    m_RenderScale = defaults.RenderScale;
    m_FogTemporalWeight = defaults.FogTemporalWeight;
    m_ViewportDDGIOverride.reset();
    m_EnableToneMapping = defaults.EnableToneMapping;
    m_ToneMappingMode = defaults.ToneMappingMode;
    m_Exposure = defaults.Exposure;
    m_Gamma = defaults.Gamma;
    m_WhitePoint = defaults.WhitePoint;
    m_AgXPunchy = defaults.AgXPunchy;
    m_UseExactSRGBOETF = defaults.UseExactSRGBOETF;
    m_ColorContrast = defaults.ColorContrast;
    m_ColorSaturation = defaults.ColorSaturation;
    m_VignetteIntensity = defaults.VignetteIntensity;
    m_WhiteBalanceTemperature = defaults.WhiteBalanceTemperature;
    m_WhiteBalanceTint = defaults.WhiteBalanceTint;
    m_ColorLift = defaults.ColorLift;
    m_ColorGamma = defaults.ColorGamma;
    m_ColorGain = defaults.ColorGain;
    m_ColorLUTIntensity = defaults.ColorLUTIntensity;
    m_ColorLUTPath = defaults.ColorLUTPath;
    m_UsePhysicalCameraExposure = defaults.UsePhysicalCameraExposure;
    m_CameraAperture = defaults.CameraAperture;
    m_CameraShutterSpeed = defaults.CameraShutterSpeed;
    m_CameraISO = defaults.CameraISO;
    m_ExposureCompensationEV = defaults.ExposureCompensationEV;
    m_AutoExposureMinEV100 = defaults.AutoExposureMinEV100;
    m_AutoExposureMaxEV100 = defaults.AutoExposureMaxEV100;
    m_EnableDepthOfField = defaults.EnableDepthOfField;
    m_DOFFocusDistance = defaults.DOFFocusDistance;
    m_DOFFocalLengthMm = defaults.DOFFocalLengthMm;
    m_DOFAperture = defaults.DOFAperture;
    m_DOFSensorHeightMm = defaults.DOFSensorHeightMm;
    m_DOFMaxBlurRadiusPx = defaults.DOFMaxBlurRadiusPx;
    m_DOFSampleCount = defaults.DOFSampleCount;
    m_EnableMotionBlur = defaults.EnableMotionBlur;
    m_MotionBlurIntensity = defaults.MotionBlurIntensity;
    m_MotionBlurMaxVelocityPx = defaults.MotionBlurMaxVelocityPx;
    m_MotionBlurSampleCount = defaults.MotionBlurSampleCount;
    m_EnableAutoExposure = defaults.EnableAutoExposure;
    m_AutoExposureMin = defaults.AutoExposureMin;
    m_AutoExposureMax = defaults.AutoExposureMax;
    m_AutoExposureSpeed = defaults.AutoExposureSpeed;
    m_AutoExposureKeyValue = defaults.AutoExposureKeyValue;
    m_EnableFXAA = defaults.EnableFXAA;
    m_EnableTAA = defaults.EnableTAA;
    m_MSAASamples = defaults.MSAASamples;
    m_EnableSSR = defaults.EnableSSR;
    m_EnablePlanarReflections = defaults.EnablePlanarReflections;
    m_PlanarReflectionResolutionScale = defaults.PlanarReflectionResolutionScale;
    m_PlanarReflectionStrength = defaults.PlanarReflectionStrength;
    m_PlanarReflectionMaxRoughness = defaults.PlanarReflectionMaxRoughness;
    m_ReflectionCaptureMaxProbesPerFrame = defaults.ReflectionCaptureMaxProbesPerFrame;
    m_ReflectionCaptureMaxFacesPerFrame = defaults.ReflectionCaptureMaxFacesPerFrame;
    m_ReflectionCaptureCacheBudgetMB = static_cast<int>(defaults.ReflectionCaptureCacheBudgetBytes / (1024ull * 1024ull));
    m_EnableVirtualShadowMaps = defaults.EnableVirtualShadowMaps;
    m_VSMFilterMode = defaults.VSMFilterMode;
    m_VSMDirectionalClipmapCount = defaults.VSMDirectionalClipmapCount;
    m_VSMPhysicalPoolBudgetMB = defaults.VSMPhysicalPoolBudgetMB;
    m_VSMLocalLightMaxResolution = defaults.VSMLocalLightMaxResolution;
    m_EnableClusteredLighting = defaults.EnableClusteredLighting;
    m_EnableBindlessMaterials = defaults.EnableBindlessMaterials;
    m_EnableDecals = defaults.EnableDecals;
    m_HiZVisualizationLevel = -1;
    m_NaniteVisualizeMode = Kite::NaniteVisualizeMode::None;
    m_FreezeNaniteLODCut = false;
    m_AtmoDebugView = Kite::AtmoDebugViewMode::None;
    m_EnableRayTracing = defaults.EnableRayTracing;
    m_RTQualityPreset = defaults.RTQualityPreset;
    m_EnableRTShadows = defaults.EnableRTShadows;
    m_EnableRTReflections = defaults.EnableRTReflections;
    m_SSRBackend = defaults.SSRBackend;
    m_RTShadowSamples = defaults.RTShadowSamplesPerPixel;
    m_RayTracingMaxDistance = defaults.RayTracingMaxDistance;
    m_ForceRayTracingRasterFallback = false;
    m_RTDebugView = Kite::RTDebugViewMode::None;
    m_EnableWater = defaults.EnableWater;
    m_WaterQuality = defaults.WaterQuality;
    m_WaterDebugView = Kite::WaterDebugViewMode::None;
    m_TerrainQuality = defaults.TerrainQuality;
    m_TerrainDebugView = Kite::TerrainDebugViewMode::None;
    SyncEditorRenderSettingsToProject();
}


void EditorLayer::RestartEditorWithBackend(const std::string& backendArg) {
    LaunchProjectRestart(m_CurrentProjectPath, backendArg);
}

