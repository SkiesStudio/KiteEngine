#include <Kite/RenderService.hpp>
#include <Kite/SceneViewDispatcher.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <cmath>
#include <chrono>
#include <Kite/TextureDescriptor.hpp>
#include "EditorLayer.hpp"
#include "EditorRenderContext.hpp"
#include <Kite/EditorAssetSpawnHelper.hpp>
#include "RuntimeBuildConfig.hpp"
#include <Kite/ProjectRenderSettingsSync.hpp>
#include <Kite/Application.hpp>
#include <Kite/Input.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/MediaImporter.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInspectorControls.hpp>
#include <Kite/HeightFromNormalSolver.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Path.hpp>
#include <Kite/Log.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/RHI/RHISwitcher.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/SceneUISystem.hpp>
#include <Kite/RectTransformGizmo.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/UIVectorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorWidgets.hpp>
#include <filesystem>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
    #include <shellapi.h>
#endif

#include <imgui.h>
#include <imgui_internal.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <functional>

EditorLayer::EditorLayer(const std::filesystem::path& startupProject)
    : Layer("EditorLayer"), m_CurrentProjectPath(startupProject) {
}

void EditorLayer::OnAttach() {
    KITE_INFO("EditorLayer attached - Initializing Kite Editor Environment");

    auto reportStartup = [this](float fraction, std::string_view stage, std::string_view detail = {}) {
        if (m_StartupProgressCallback) {
            m_StartupProgressCallback(fraction, stage, detail);
        }
    };

    reportStartup(0.22f, "Initializing audio & physics...", "AudioEngine & Jolt PhysicsScene");

    // Initialize Audio Subsystem
    Kite::AudioEngine::Init();

    auto& window = Kite::Application::Get().GetWindow();
    Kite::ScriptHotReloadManager::Get().SyncInputContext(static_cast<GLFWwindow*>(window.GetNativeWindow()));

    // 1. Perspective Camera
    m_CameraController = std::make_unique<Kite::PerspectiveCameraController>(
        45.0f,
        static_cast<Kite::f32>(window.GetWidth()) / static_cast<Kite::f32>(window.GetHeight()),
        0.1f,
        1000.0f
    );
    m_CameraController->SetPosition(glm::vec3(0.0f, 6.0f, 18.0f));
    m_CameraController->SetRotation(glm::vec3(-12.0f, 0.0f, 0.0f));

    // 2. Jolt Physics Scene
    m_PhysicsScene = std::make_unique<Kite::PhysicsScene>(BuildProjectPhysicsSettings());
    ApplyProjectPhysicsSettingsToEditor();

    // 3. Decoupled Multi-Pass Scene Renderer (Phase 21)
    reportStartup(0.28f, "Initializing render pipeline & shaders...", {});
    struct RenderProgressGuard {
        ~RenderProgressGuard() { Kite::RenderService::Get().SetInitProgressCallback({}); }
    } renderProgressGuard;
    Kite::RenderService::Get().SetInitProgressCallback([this](float renderFrac, std::string_view stageLabel) {
        if (m_StartupProgressCallback) {
            const float mapped = 0.28f + std::clamp(renderFrac, 0.0f, 1.0f) * (0.82f - 0.28f);
            m_StartupProgressCallback(mapped, stageLabel, {});
        }
    });
    bool initOk = false;
    auto initRenderServiceFn = [&] { initOk = Kite::RenderService::Get().Init(); };
    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        if (!rc->ExecuteOnOwnerThread(initRenderServiceFn)) initOk = false;
    } else {
        initRenderServiceFn();
    }
    if (!initOk) throw std::runtime_error("Editor render service initialization failed");

    reportStartup(0.83f, "Creating editor viewport & panels...", {});

    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        m_EditorPreferences.SetAsyncRenderThread(rc->GetUseAsyncRenderThread());
        m_EditorPreferences.SetAsyncRenderChangedCallback([](bool enabled) {
            if (auto* ctx = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
                ctx->SetUseAsyncRenderThread(enabled);
            }
        });
    }


    // 4. Offscreen RHI Viewport Target (Direct3D 12 / Vulkan)
    m_ViewportWidth = window.GetWidth();
    m_ViewportHeight = window.GetHeight();

    {
        auto* uiContext = dynamic_cast<Kite::ImGuiLayer*>(Kite::Application::Get().GetUIContext());
        if (uiContext) {
            m_RHIViewport = std::make_unique<Kite::RHIViewportDescriptor>();
            Kite::RHIViewportDesc vpDesc;
            vpDesc.Width = m_ViewportWidth;
            vpDesc.Height = m_ViewportHeight;
            vpDesc.ColorFormat = Kite::RHI::RHITextureFormat::RGBA16_FLOAT;
            vpDesc.EnableDepth = true;
            vpDesc.DepthFormat = Kite::RHI::RHITextureFormat::D32_FLOAT;
            vpDesc.DebugName = "EditorMainViewport";
            if (!m_RHIViewport->Init(uiContext, vpDesc)) throw std::runtime_error("Editor viewport initialization failed");

            ClearRHIViewport();
        }
    }
    Kite::RenderService::Get().SetViewportSize(m_ViewportWidth, m_ViewportHeight);

    // Physics debug rendering is owned by the shared view service.

    // 7. ECS Scene Initialization (Phase 18.2: Safe Scene State Simulation)
    m_EditorScene = std::make_shared<Kite::Scene>();
    m_Scene = m_EditorScene;

    // Connect Editor Panels
    m_SceneHierarchyPanel.SetContext(m_Scene.get(), m_PhysicsScene.get());
    if (auto proj = Kite::Project::GetActive()) {
        m_SceneHierarchyPanel.SetLayerNames(proj->GetConfig().LayerNames);
    }
    m_UIPalettePanel.SetContext(m_Scene.get());
    m_SceneHierarchyPanel.SetAssetPreviewPanel(&m_AssetPreviewPanel);
    Kite::AssetManager::Init(Kite::FileSystem::GetAssetDirectory());
    m_ContentBrowserPanel.SetRootPath(Kite::FileSystem::GetAssetDirectory());
    m_AssetPreviewPanel.SetSceneContext(m_Scene.get(), m_PhysicsScene.get(), &m_SerializerContext);
    auto* imguiLayer = dynamic_cast<Kite::ImGuiLayer*>(Kite::Application::Get().GetUIContext());
    m_ImGuiLayer = imguiLayer;
    if (m_ImGuiLayer) {
        const float dpiScale = window.GetContentScale();
        if (dpiScale > 0.5f && std::abs(dpiScale - m_ImGuiLayer->GetCurrentDpiScale()) >= 0.01f) {
            m_ImGuiLayer->RebuildForDpiScale(dpiScale);
        }
    }
    m_AssetPreviewPanel.InitRHI(imguiLayer);
    m_PrefabStudioPanel.InitRHI(imguiLayer);
    m_MaterialInstancePanel.InitRHI(imguiLayer);
    m_PrefabStudioPanel.SetOpenPrefabCallback([this](const std::filesystem::path& path) {
        OpenPrefabDocument(path);
    });
    m_SceneHierarchyPanel.SetImGuiLayer(imguiLayer);
    m_ContentBrowserPanel.SetAssetPreviewPanel(&m_AssetPreviewPanel);
    m_ContentBrowserPanel.SetImGuiLayer(imguiLayer);
    m_EditorCanvas.Init();

    m_ContentBrowserPanel.SetOpenUICanvasCallback([this](const std::filesystem::path& path) {
        OpenUICanvasDesigner(path);
    });
    m_SceneHierarchyPanel.SetOpenUICanvasDesignerCallback([this](const std::filesystem::path& path) {
        OpenUICanvasDesigner(path);
    });
    m_SceneHierarchyPanel.SetOpenVFXEditorCallback([this](Kite::Entity entity) {
        OpenVFXEntity(entity);
    });
    m_SceneHierarchyPanel.SetOpenVFXAssetCallback([this](const std::filesystem::path& path) {
        OpenVFXDocument(path);
    });
    m_SceneHierarchyPanel.SetCameraPilotCallbacks(
        [this](Kite::Entity entity) { return IsPilotingEntity(entity); },
        [this](Kite::Entity entity) {
            if (IsPilotingEntity(entity)) StopPilotingCamera();
            else StartPilotingCamera(entity);
        });
    m_ContentBrowserPanel.SetOpenVFXCallback([this](const std::filesystem::path& path) {
        OpenVFXDocument(path);
    });
    m_ContentBrowserPanel.SetOpenMaterialGraphCallback([this](const std::filesystem::path& path) {
        OpenMaterialGraphDocument(path);
    });
    m_ContentBrowserPanel.SetOpenMaterialInstanceCallback([this](const std::filesystem::path& path) {
        OpenMaterialInstanceDocument(path);
    });
    m_ContentBrowserPanel.SetOpenFlatMaterialInStudioCallback([this](const std::filesystem::path& path) {
        OpenFlatMaterialInStudioTab(path, nullptr);
    });
    m_ContentBrowserPanel.SetConvertFlatMaterialToInstanceCallback([this](const std::filesystem::path& path) {
        ConvertFlatMaterialToStandardInstance(path, nullptr);
    });
    m_ContentBrowserPanel.SetOpenAnimationStudioCallback([this](const std::filesystem::path& path) {
        OpenAnimationDocument(path);
    });
    m_ContentBrowserPanel.SetImportModelCallback([this](const std::filesystem::path& path) {
        QueueAssetImport(path, -1);
    });
    m_ContentBrowserPanel.SetImportMaterialPackCallback([this](const std::filesystem::path& path) {
        QueueAssetImport(path, 3);
    });
    m_ContentBrowserPanel.SetImportAnimationCallback([this](const std::filesystem::path& path) {
        QueueAssetImport(path, 1);
    });
    m_ContentBrowserPanel.SetImportMediaCallback([this](const std::filesystem::path& path) {
        ImportMediaAssetViaImporter(path, m_ContentBrowserPanel.GetCurrentPath());
    });

    // Setup Serializer Context for scripts
    m_SerializerContext.ScriptBinder = [](Kite::Entity entity, const std::string& scriptName) {
        if (!entity.HasComponent<Kite::ScriptStackComponent>()) {
            entity.AddComponent<Kite::ScriptStackComponent>(scriptName);
        } else {
            auto& stack = entity.GetComponent<Kite::ScriptStackComponent>();
            if (auto* slot = stack.FindScript(scriptName)) {
                slot->Bind(scriptName, false);
            } else {
                stack.AddScript(scriptName);
            }
        }
    };
    m_SerializerContext.CustomEntitySerializer = nullptr;
    m_SerializerContext.CustomSectionDeserializer = nullptr;

    m_PrefabStudioPanel.SetSceneContext(m_Scene.get(), m_PhysicsScene.get(), &m_SerializerContext);

    m_ContentBrowserPanel.SetCompileAssetsCallback([this]() {
        CompileAndHotReloadAssets(false);
    });
    m_ContentBrowserPanel.SetOpenSceneCallback([this](const std::filesystem::path& path) {
        OpenScene(path);
    });
    m_ContentBrowserPanel.SetOpenProjectCallback([this](const std::filesystem::path& path) {
        OpenProject(path);
    });
    m_ContentBrowserPanel.SetOpenPrefabStudioCallback([this](const std::filesystem::path& path) {
        OpenPrefabDocument(path);
    });
    m_ContentBrowserPanel.SetOpenHLSLStudioCallback([this](const std::filesystem::path& path) {
        OpenShaderDocument(path);
    });
    m_ContentBrowserPanel.SetInstantiatePrefabCallback([this](const std::filesystem::path& path) {
        if (m_SceneState == SceneState::Edit && m_Scene && !WorkFrozen()) {
            m_SceneHistory.BeginTransaction(*m_Scene, "Instantiate Prefab", {}, m_PhysicsScene.get(), &m_SerializerContext);
        }
        auto ent = m_Scene->InstantiatePrefab(path, m_PhysicsScene.get(), glm::vec3(0.0f, 0.0f, 0.0f), &m_SerializerContext);
        if (ent) {
            m_SceneHierarchyPanel.SetSelectedEntity(ent);
            if (m_SceneState == SceneState::Edit && m_Scene) {
                m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
            }
        } else {
            m_SceneHistory.CancelTransaction();
        }
        UpdateWindowTitle();
    });

    // Asset Selection from Content Browser -> Properties Panel
    m_ContentBrowserPanel.SetSelectAssetCallback([this](const std::filesystem::path& path) {
        m_SceneHierarchyPanel.SetSelectedAsset(path);
    });

    // Flow 3: Package Entity from Scene Hierarchy to Content Browser as Prefab (.kiteasset)
    m_ContentBrowserPanel.SetPackageEntityCallback([this](uint32_t entityID, const std::filesystem::path& targetDir) {
        if (!m_Scene || !m_Scene->GetRegistry().valid((entt::entity)entityID)) return;
        Kite::Entity ent((entt::entity)entityID, m_Scene.get());
        std::string baseName = ent.GetName().empty() ? "Entity_Prefab" : ent.GetName();
        std::filesystem::path targetPath = targetDir / (baseName + ".kiteasset");
        int counter = 1;
        while (std::filesystem::exists(targetPath)) {
            targetPath = targetDir / (baseName + "_" + std::to_string(counter++) + ".kiteasset");
        }
        if (Kite::PrefabSerializer::Serialize(targetPath, ent, m_PhysicsScene.get(), &m_SerializerContext)) {
            Kite::AssetManager::GetOrCreateMetadata(targetPath);
            m_ContentBrowserPanel.SetStatusNotification("Packaged Prefab: " + Kite::PathToUtf8(targetPath.filename()));
            KITE_INFO("Packaged Entity '{0}' into Prefab '{1}'", ent.GetName(), Kite::PathToUtf8(targetPath));
        }
    });

    m_SceneHierarchyPanel.SetSpawnAssetCallback([this](const std::filesystem::path& path) {
        if (!m_Scene) return;
        const auto spawnRes = Kite::InstantiateSceneAsset(
            *m_Scene, m_PhysicsScene.get(), path, glm::vec3(0.0f, 0.0f, 0.0f), &m_SerializerContext, "Editor Spawn");
        if (spawnRes.SpawnedEntity) {
            m_SceneHierarchyPanel.SetSelectedEntity(spawnRes.SpawnedEntity);
        }
    });

    m_SceneHierarchyPanel.SetOpenPrefabStudioCallback([this](const std::filesystem::path& path) {
        OpenPrefabDocument(path);
    });
    m_SceneHierarchyPanel.SetOpenHLSLStudioCallback([this](const std::filesystem::path& path) {
        OpenShaderDocument(path);
    });
    m_SceneHierarchyPanel.SetOpenMaterialGraphCallback([this](const std::filesystem::path& path) {
        OpenMaterialGraphDocument(path);
    });
    m_SceneHierarchyPanel.SetOpenMaterialInstanceCallback([this](const std::filesystem::path& path) {
        OpenMaterialInstanceDocument(path);
    });
    m_MaterialInstancePanel.SetOnOpenMasterCallback([this](const std::filesystem::path& path) {
        OpenMaterialGraphDocument(path);
    });
    m_MaterialInstancePanel.SetOnOpenParentCallback([this](const std::filesystem::path& path) {
        m_MaterialInstancePanel.OpenFile(path);
    });
    m_MaterialInstancePanel.SetOnSavedCallback([this](const std::filesystem::path&) {
        m_ContentBrowserPanel.RefreshThumbnails();
    });
    m_SceneHierarchyPanel.SetOpenFlatMaterialInStudioCallback([this](const std::filesystem::path& path, const Kite::MaterialComponent* component) {
        OpenFlatMaterialInStudioTab(path, component);
    });
    m_SceneHierarchyPanel.SetOpenAnimationStudioCallback([this](const std::filesystem::path& path) {
        OpenAnimationDocument(path);
    });
    Kite::MaterialInspectorControls::SetGenerateHeightFromNormalHook(
        [](const std::filesystem::path& normalPath,
           const std::filesystem::path& optionalOrmPath,
           const std::filesystem::path& outHeightPath,
           std::string& outError) -> bool {
            return Kite::HeightSynthesis::SynthesizeHeightPngFromNormalFile(
                normalPath, optionalOrmPath, outHeightPath, 2048u, outError);
        });

    // Register Plugin Component Drawers (Dispatched via PluginSession / EditorServices)
    m_SceneHierarchyPanel.SetCustomComponentDrawer([this](Kite::Entity entity) {
        if (m_PluginSession && !WorkFrozen()) m_PluginSession->EditorServices().DrawComponents(entity);
    });

    m_SceneHierarchyPanel.SetCustomAddComponentDrawer([this](Kite::Entity entity) {
        if (m_PluginSession && !WorkFrozen()) m_PluginSession->EditorServices().DrawAddComponents(entity);
    });
    m_SceneHierarchyPanel.SetCustomCreateEntityDrawer([this]() {
        DrawPluginCreateEntityMenuItems();
    });
    m_SceneHierarchyPanel.SetSceneTransactionCallbacks(
        [this](const std::string& label, const std::string& coalesceKey, Kite::Entity targetEntity) {
            if (m_SceneState != SceneState::Edit || !m_Scene || WorkFrozen()) return;
            if (targetEntity) {
                m_SceneHistory.BeginEntityTransaction(*m_Scene, targetEntity, label, coalesceKey, m_PhysicsScene.get(), &m_SerializerContext);
            } else {
                m_SceneHistory.BeginTransaction(*m_Scene, label, coalesceKey, m_PhysicsScene.get(), &m_SerializerContext);
            }
        },
        [this](bool allowCoalesce) {
            if (m_SceneState == SceneState::Edit && m_Scene) {
                if (m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, allowCoalesce)) {
                    UpdateWindowTitle();
                }
            } else {
                m_SceneHistory.CancelTransaction();
            }
        },
        [this]() {
            m_SceneHistory.CancelTransaction();
        });

    // Default startup is an unsaved, empty project; reopening is always explicit.
    m_DocumentGuard.SetCollector([this] { return CollectDocuments(); });
    m_PluginsPanel.SetDocumentGuard([this](std::string& error) {
        const bool ready = CheckDocuments("apply-plugins", "Save or discard edits before applying plugin selections.",
            [this] { m_PluginsPanel.ApplyDraft(m_SceneState != SceneState::Edit); });
        error = m_DocumentGuard.Error(); return ready;
    });
    m_PluginsPanel.SetEnginePluginRoot(Kite::GetPluginSessionEnvironment().EnginePlugins);
    m_PluginsPanel.SetBuildCallback([this] { BuildSelectedPlugins(); });
    m_PluginsPanel.SetCancelBuildCallback([this] { if (m_PluginSession) m_PluginSession->CancelBuild(); });
    m_PluginsPanel.SetRefreshCallback([this] { RefreshPluginPanel(); });
    m_PluginsPanel.SetAppliedCallback([this] { RefreshPluginPanel(); });
    m_PluginsPanel.SetRestartCallback([this]() {
        const char* backendFlags[] = { "dx12", "vulkan" };
        const int idx = std::clamp(m_SelectedRHIBackendIndex, 0, 1);
        RestartEditorWithBackend(backendFlags[idx]);
    });
    m_PluginsPanel.SetActiveProject(Kite::Project::GetActive(), m_CurrentProjectPath);

    reportStartup(0.88f, "Loading project & startup scene...", Kite::PathToUtf8(m_CurrentProjectPath.filename()));
    if (!m_CurrentProjectPath.empty()) OpenProject(m_CurrentProjectPath);
    else {
        SyncProjectScriptEnvironment();
        NewScene();
        ApplyProjectRenderSettingsToEditor();
    }

    reportStartup(0.94f, "Loading project plugins...", {});
    m_PluginSession = std::make_unique<Kite::PluginProjectSession>(Kite::GetPluginSessionEnvironment());
    std::string pluginError;
    if (!m_PluginSession->Bind(pluginError)) throw std::runtime_error(pluginError);
    m_PluginSession->EditorServices().SetSceneHostCallbacks({
        [this](std::uint64_t sceneId, std::uint64_t entityUUID) -> bool {
            if (!m_Scene || m_Scene->GetInstanceId() != sceneId) return false;
            if (entityUUID == 0ull) {
                m_SceneHierarchyPanel.SetSelectedEntity({});
                return true;
            }
            Kite::Entity ent = m_Scene->GetEntityByUUID(Kite::UUID(entityUUID));
            if (!ent) return false;
            m_SceneHierarchyPanel.SetSelectedEntity(ent);
            return true;
        },
        [this](std::uint64_t owner, std::uint64_t sceneId, const char* displayName, const char* typeId, std::uint64_t* outUUID) -> bool {
            if (m_SceneState != SceneState::Edit || !m_Scene || m_Scene->GetInstanceId() != sceneId || !m_PluginSession || !typeId) {
                return false;
            }
            m_SceneHistory.BeginTransaction(*m_Scene,
                                            displayName ? std::string("Create ") + displayName : std::string("Create Plugin Entity"),
                                            {},
                                            m_PhysicsScene.get(),
                                            &m_SerializerContext);
            Kite::Entity ent = m_Scene->CreateEntity(displayName ? displayName : "PluginEntity");
            const std::uint64_t uuid = static_cast<std::uint64_t>(ent.GetUUID());
            const auto& rt = m_PluginSession->RuntimeServices().Services();
            const bool added = rt.SetComponent && rt.SetComponent(rt.User, owner, {sceneId, uuid}, typeId, nullptr, 0u);
            if (!added) {
                m_Scene->DestroyEntity(ent);
                m_SceneHistory.CancelTransaction();
                return false;
            }
            m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
            m_SceneHierarchyPanel.SetSelectedEntity(ent);
            if (outUUID) *outUUID = uuid;
            UpdateWindowTitle();
            return true;
        },
        [this](const char* assetPath) -> bool {
            if (!assetPath || assetPath[0] == '\0') return false;
            return SelectAssetByPath(Kite::PathFromUtf8(assetPath));
        }
    });
    if (!Kite::Application::IsExternalShutdownRequested()) {
        m_PluginSession->Open(
            Kite::Project::GetActive(),
            m_CurrentProjectPath,
            m_PluginsPanel.IsSafeMode(),
            m_ExpectedPluginSnapshot,
            [&reportStartup](const std::string& stage) {
                reportStartup(0.95f, "Building project plugins...", stage);
            },
            true);
    }
    if (Kite::Application::IsExternalShutdownRequested()) {
        m_Closing = true;
        Kite::Application::Get().Close();
    }
    m_PluginsPanel.SetCatalog(m_PluginSession->Catalog());
    m_PluginsPanel.SetActiveIds(m_PluginSession->ActiveIds());
    m_PluginsPanel.SetExternalError(m_PluginSession->Error());
    if (!m_PluginSession->LastBuild().LogPath.empty()) {
        const auto path = m_PluginSession->LastBuild().LogPath;
        m_PluginsPanel.SetBuildLog(path, [path] { ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
    }
    m_PluginsPanel.SetNeedsRestart(m_PluginSession->GetStatus() != Kite::PluginProjectSession::Status::Active);
    m_PluginsPanel.SetSafeMode(m_PluginSession->IsSafeMode());
    if (m_PluginSession->IsSafeMode() || m_PluginSession->GetStatus() == Kite::PluginProjectSession::Status::NeedsBuild) {
        m_ShowPluginsPanel = true;
    }
    m_PrefabStudioPanel.SetComponentDrawers(
        [this](Kite::Entity entity) { return !WorkFrozen() && m_PluginSession->EditorServices().DrawComponents(entity); },
        [this](Kite::Entity entity) { return !WorkFrozen() && m_PluginSession->EditorServices().DrawAddComponents(entity); });
    m_SceneSavedData = SerializeEditorScene();
    m_Attaching = false;
    reportStartup(0.97f, "Finalizing editor workspace...", {});
    Kite::Application::Get().GetWindow().SetWindowCloseCallback([this](const Kite::WindowCloseEvent&) {
        Kite::Application::Get().GetWindow().CancelCloseRequest(); RequestClose();
    });

    UpdateWindowTitle();

    KITE_INFO("Kite Editor initialized successfully");
}


void EditorLayer::OnDetach() {
    m_Closing = true;
    Kite::Application::Get().GetWindow().SetWindowCloseCallback({});
    m_PluginRestart.Cancel();
    if (m_PluginSession) m_PluginSession->Quiesce();
    m_CompileOwner.Invalidate();
    Kite::ScriptCompiler::Get().Cancel();
    Kite::ScriptCompiler::Get().WaitForCompletion();
    if (m_RuntimeBuildCancel) m_RuntimeBuildCancel->store(true);
    if (m_ExportCookCancel) m_ExportCookCancel->store(true);
    if (m_RuntimeBuildFuture.valid()) m_RuntimeBuildFuture.wait();
    if (m_ExportCookFuture.valid()) m_ExportCookFuture.wait();
    Kite::JobSystem::WaitForAll();
    KITE_INFO("EditorLayer::OnDetach -> [1/14] UnlockCursor");
    UnlockCursor();

    KITE_INFO("EditorLayer::OnDetach -> [2/14] Stop Simulation & Drain RenderWorker");
    if (m_SceneState != SceneState::Edit) {
        OnSceneStop();
    }
    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        rc->ReleaseWorkerForTeardown();
    }
    if (m_RuntimeScene) {
        m_RuntimeScene->Clear();
        m_RuntimeScene.reset();
    }

    KITE_INFO("EditorLayer::OnDetach -> [3/14] Detach and clear panel contexts");
    m_SceneHierarchyPanel.SetSelectedEntity({});
    m_SceneHierarchyPanel.ClearSelectedAsset();
    if (m_SceneState == SceneState::Edit && m_GizmoTransactionActive && m_Scene) {
        m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
        m_GizmoTransactionActive = false;
    }
    if (m_SceneHistory.IsTransactionOpen()) {
        m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
    }
    StopPilotingCamera();
    m_SceneHistory.SetRecordingSuspended(true);
    m_SceneHierarchyPanel.StopAudioPreview();
    m_SceneHierarchyPanel.SetContext(nullptr, nullptr);
    m_UIPalettePanel.SetContext(nullptr);
    m_AssetPreviewPanel.SetSceneContext(nullptr, nullptr, nullptr);
    m_PrefabStudioPanel.SetSceneContext(nullptr, nullptr, nullptr);
    m_AssetPreviewPanel.ShutdownPreview();
    m_PrefabStudioPanel.ShutdownPreview();
    m_MaterialInstancePanel.Shutdown();
    m_EditorCanvas.Shutdown();
    m_FpsOverlay.Shutdown();
    ShutdownWorkspaceTabs();
    m_ImGuiLayer = nullptr;

    KITE_INFO("EditorLayer::OnDetach -> [4/14] Clear and reset scenes");
    if (m_Scene) {
        m_Scene->Clear();
        m_Scene.reset();
    }
    if (m_EditorScene) {
        m_EditorScene->Clear();
        m_EditorScene.reset();
    }

    KITE_INFO("EditorLayer::OnDetach -> [5/14] ScriptHotReloadManager::Shutdown");
    Kite::ScriptHotReloadManager::Get().Shutdown();

    KITE_INFO("EditorLayer::OnDetach -> [6/14] AssetManager::Shutdown");
    Kite::AssetManager::Shutdown();

    KITE_INFO("EditorLayer::OnDetach -> [7/14] AudioEngine::Shutdown");
    Kite::AudioEngine::Shutdown();

    KITE_INFO("EditorLayer::OnDetach -> [9/14] Wait GPU idle");
    if (Kite::RHI::RHIDevice::Get().IsNativeReady()) {
        Kite::RHI::RHIDevice::Get().WaitIdle();
    }

    KITE_INFO("EditorLayer::OnDetach -> [10/14] Shutdown Renderers & Viewport");
    if (m_CameraPiPRHIViewport) {
        m_CameraPiPRHIViewport->Shutdown();
        m_CameraPiPRHIViewport.reset();
    }
    if (m_RHIViewport) {
        m_RHIViewport->Shutdown();
        m_RHIViewport.reset();
    }
    Kite::RenderService::Get().Shutdown();
    if (m_PluginSession) {
        if (m_Scene) {
            m_PluginSession->RuntimeServices().SetSceneTransactionHistory(m_Scene->GetInstanceId(), nullptr);
        }
        m_PluginSession->Shutdown();
        m_PluginSession.reset();
    }

    KITE_INFO("EditorLayer::OnDetach -> [11/14] Shutdown PhysicsScene");
    m_PhysicsScene.reset();

    KITE_INFO("EditorLayer::OnDetach -> [12/14] Reset camera");
    m_CameraController.reset();

    KITE_INFO("EditorLayer::OnDetach -> [13/14] Complete!");
}

void EditorLayer::OnWindowResize(Kite::u32 width, Kite::u32 height) {
    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        rc->DrainAndWait(5000u, width == 0u || height == 0u);
        rc->ExecuteOnOwnerThread([width, height] {
            Kite::RenderService::Get().SetViewportSize(width, height);
        });
    } else {
        Kite::RenderService::Get().SetViewportSize(width, height);
    }
    if (m_CameraController) {
        m_CameraController->OnResize(width, height);
    }
}

void EditorLayer::OnFileDrop(const std::vector<std::string>& filepaths) {
    if (WorkFrozen()) return;
    if (filepaths.empty()) return;

    // 1. Determine destination directory based on UI hover state
    std::filesystem::path destFolder;
    if (m_ContentBrowserPanel.IsWindowHovered()) {
        destFolder = m_ContentBrowserPanel.GetCurrentPath();
    } else {
        destFolder = Kite::FileSystem::ResolveAssetPath("models");
    }

    std::error_code ec;
    if (!std::filesystem::exists(destFolder, ec)) {
        std::filesystem::create_directories(destFolder, ec);
    }

    for (const auto& filepathStr : filepaths) {
        std::filesystem::path srcPath(filepathStr);
        if (!std::filesystem::exists(srcPath, ec)) continue;

        std::string ext = Kite::PathToUtf8(srcPath.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });
        std::string stem = Kite::PathToUtf8(srcPath.stem());

        if (std::filesystem::is_directory(srcPath, ec)) {
            m_PendingImportQueue.push_back({ srcPath, -1 });
        } else if (ext == ".kitescene") {
            OpenScene(srcPath);
        } else if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
            // Queue 3D/animation asset for conversion confirmation modal
            m_PendingImportQueue.push_back({ srcPath, -1 });
        } else if (ext == ".kiteasset" && Kite::AssetDSL::PeekAssetKindFromFile(filepathStr) == Kite::AssetKind::Mesh) {
            std::filesystem::path destKitePath = destFolder / srcPath.filename();
            if (srcPath != destKitePath) {
                std::filesystem::copy_file(srcPath, destKitePath, std::filesystem::copy_options::overwrite_existing, ec);
            }
            auto loaded = Kite::AssetSerializer::LoadMesh(destKitePath);
            KITE_INFO("Asset Pipeline: Ingested .kiteasset mesh '{0}' (Cache: {1})",
                Kite::PathToUtf8(destKitePath.filename()), loaded.LoadedFromCache ? "HIT" : "MISS");

            if (m_ViewportHovered && loaded.Success) {
                glm::mat4 invVP = glm::inverse(m_CameraController->GetCamera().GetViewProjectionMatrix());
                glm::vec4 nearPointNDC(0.0f, 0.0f, -1.0f, 1.0f);
                glm::vec4 farPointNDC(0.0f, 0.0f, 1.0f, 1.0f);

                glm::vec4 nearW = invVP * nearPointNDC;
                glm::vec4 farW = invVP * farPointNDC;
                if (std::abs(nearW.w) > 1e-6f) nearW /= nearW.w;
                if (std::abs(farW.w) > 1e-6f) farW /= farW.w;

                glm::vec3 rayOrigin = glm::vec3(nearW);
                glm::vec3 rayDir = glm::normalize(glm::vec3(farW - nearW));

                glm::vec3 spawnPos(0.0f, 0.0f, 0.0f);
                Kite::RayCastHit hit;
                if (m_PhysicsScene && m_PhysicsScene->CastRay(rayOrigin, rayDir, 500.0f, hit)) {
                    spawnPos = hit.Position;
                } else {
                    if (std::abs(rayDir.y) > 1e-4f) {
                        float t = -rayOrigin.y / rayDir.y;
                        if (t > 0.0f && t < 150.0f) {
                            glm::vec3 groundHit = rayOrigin + rayDir * t;
                            spawnPos = groundHit;
                        } else {
                            spawnPos = rayOrigin + rayDir * 10.0f;
                        }
                    } else {
                        spawnPos = rayOrigin + rayDir * 10.0f;
                    }
                }

                auto entity = m_Scene->CreateEntity(stem);
                entity.AddComponent<Kite::TransformComponent>(spawnPos, glm::vec3(1.0f));
                auto& mc = entity.AddComponent<Kite::MeshInstance3D>(
                    Kite::PathToUtf8(destKitePath),
                    loaded.SourceData.PatternMode, loaded.SourceData.TileScale,
                    loaded.SourceData.ColorPrimary, loaded.SourceData.ColorSecondary
                );
                mc.Source = std::make_shared<Kite::KiteMeshSource>(loaded.SourceData);

                m_SceneHierarchyPanel.SetSelectedEntity(entity);
            }
        } else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" ||
                   ext == ".webp" || ext == ".hdr" || ext == ".exr" || ext == ".ies" || ext == ".cube" || ext == ".fga" ||
                   ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") {
            const std::filesystem::path explicitFolder = m_ContentBrowserPanel.IsWindowHovered()
                ? m_ContentBrowserPanel.GetCurrentPath()
                : std::filesystem::path{};
            ImportMediaAssetViaImporter(srcPath, explicitFolder);
        } else if (ext == ".mp4" || ext == ".mkv" || ext == ".avi" || ext == ".webm") {
            std::filesystem::path videoDestFolder;
            if (m_ContentBrowserPanel.IsWindowHovered()) {
                videoDestFolder = m_ContentBrowserPanel.GetCurrentPath();
            } else {
                videoDestFolder = Kite::FileSystem::ResolveAssetPath("video");
            }
            if (!std::filesystem::exists(videoDestFolder, ec)) {
                std::filesystem::create_directories(videoDestFolder, ec);
            }
            std::filesystem::path destVideoPath = videoDestFolder / srcPath.filename();
            if (srcPath != destVideoPath) {
                std::filesystem::copy_file(srcPath, destVideoPath, std::filesystem::copy_options::overwrite_existing, ec);
            }
            KITE_INFO("Asset Pipeline: Ingested video '{0}' into '{1}' (Zero-companion raw media)",
                Kite::PathToUtf8(destVideoPath.filename()), Kite::PathToUtf8(videoDestFolder));
        } else {
            // General asset file copy (textures, shaders, scenes, documents)
            std::filesystem::path destPath = destFolder / srcPath.filename();
            if (srcPath != destPath) {
                std::filesystem::copy_file(srcPath, destPath, std::filesystem::copy_options::overwrite_existing, ec);
                KITE_INFO("Asset Pipeline: Ingested file '{0}' into '{1}'",
                    Kite::PathToUtf8(srcPath.filename()), Kite::PathToUtf8(destFolder));
            }
        }
    }

    // Trigger conversion confirmation modal if 3D assets were queued
    if (!m_PendingImportQueue.empty() && !m_ShowImportModal) {
        SetupNextImportModal();
    }
}


void EditorLayer::SyncRenderWorkerCounters() {
    if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
        const uint64_t okCount = rc->GetSuccessfulMainViewCount();
        if (okCount > m_LastSyncedWorkerSuccessViews) {
            m_SuccessfulViewCount += (okCount - m_LastSyncedWorkerSuccessViews);
            m_LastSyncedWorkerSuccessViews = okCount;
            const auto lastRes = rc->GetLastMainRenderResult();
            m_LastMainViewFallbacks = lastRes.Fallbacks;
        }
        const uint64_t failCount = rc->GetFailedMainViewCount();
        if (failCount > m_LastSyncedWorkerFailedViews) {
            const uint64_t delta = failCount - m_LastSyncedWorkerFailedViews;
            m_FailedViewCount += delta;
            m_LastSyncedWorkerFailedViews = failCount;
            const auto lastRes = rc->GetLastMainRenderResult();
            if (!lastRes.ErrorMessage.empty()) {
                KITE_ERROR("Editor view failed: {0}", lastRes.ErrorMessage);
            }
        }
    }
}

void EditorLayer::PollAsyncViewportPick() {
    auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext());
    if (!rc) return;
    Kite::EditorRenderContext::AsyncPickResult pickRes{};
    while (rc->PollAsyncPickResult(pickRes)) {
        if (!pickRes.Valid) continue;
        if (pickRes.EntityId != Kite::RHIObjectPicker::InvalidEntityID && m_Scene &&
            m_Scene->GetRegistry().valid(static_cast<entt::entity>(pickRes.EntityId))) {
            Kite::Entity pickedEntity(static_cast<entt::entity>(pickRes.EntityId), m_Scene.get());
            std::string tag = pickedEntity.HasComponent<Kite::TagComponent>()
                ? pickedEntity.GetComponent<Kite::TagComponent>().Tag
                : "Unnamed";
            KITE_INFO("[GPU PICK] Selected Entity ID: {}, Tag: '{}'", pickRes.EntityId, tag);
            m_SceneHierarchyPanel.SetSelectedEntity(pickedEntity);
        } else {
            KITE_INFO("[GPU PICK] Clicked empty space, clearing selection");
            m_SceneHierarchyPanel.SetSelectedEntity({});
        }
    }
}

void EditorLayer::OnUpdate(Kite::Timestep ts) {
    if (Kite::Application::IsExternalShutdownRequested()) {
        m_Closing = true;
        m_PluginRestart.Cancel();
        if (m_PluginSession && m_PluginSession->IsBuilding()) {
            m_PluginSession->CancelBuild();
        }
        Kite::Application::Get().Close();
        return;
    }
    if (m_ImGuiLayer) {
        const float dpiScale = Kite::Application::Get().GetWindow().GetContentScale();
        if (dpiScale > 0.5f && std::abs(dpiScale - m_ImGuiLayer->GetCurrentDpiScale()) >= 0.01f) {
            m_ImGuiLayer->RebuildForDpiScale(dpiScale);
        }
    }
    SyncRenderWorkerCounters();
    PollAsyncViewportPick();
    PollExportWorkers();
    if (m_PluginSession) {
        const bool wasBuilding = m_PluginSession->IsBuilding(); m_PluginSession->Pump();
        if (wasBuilding && !m_PluginSession->IsBuilding()) {
            m_PluginsPanel.SetExternalError(m_PluginSession->Error());
            m_PluginsPanel.SetNeedsRestart(m_PluginSession->GetStatus() == Kite::PluginProjectSession::Status::NeedsRestart || m_PluginSession->IsSafeMode());
            const auto path = m_PluginSession->LastBuild().LogPath;
            m_PluginsPanel.SetBuildLog(path, [path] { ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
        }
        m_PluginsPanel.SetCancelBuildCallback(m_PluginSession->IsBuilding() ? std::function<void()>([this] { m_PluginSession->CancelBuild(); }) : std::function<void()>{});
        const auto [stage, log] = m_PluginSession->BuildProgress();
        if (m_PluginSession->IsBuilding() && !log.empty()) m_PluginsPanel.SetBuildLog(log, [log] { ShellExecuteW(nullptr, L"open", log.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
        const auto status = m_PluginSession->GetStatus();
        m_PluginsPanel.SetBusy(m_PluginSession->IsBuilding() || IsExportActive() || m_PluginRestart.IsWaiting(),
            m_PluginSession->IsBuilding() ? stage : m_PluginRestart.IsWaiting() ? "Waiting for new Editor startup..." :
            m_RuntimeBuildFuture.valid() ? "Building Runtime..." : m_ExportCookFuture.valid() ? "Cooking & Packaging..." :
            status == Kite::PluginProjectSession::Status::NeedsRestart ? "Plugin build is ready. Restart to activate it." :
            status == Kite::PluginProjectSession::Status::NeedsBuild ? "Restart Editor to build and activate selected plugins (or click Build)." :
            status == Kite::PluginProjectSession::Status::Recovery ? "Native plugins are disabled for recovery." :
            m_PluginSession->LastBuild().Cancelled ? "Plugin build cancelled. The active session was kept." :
            status == Kite::PluginProjectSession::Status::Active ? "Active plugins are up to date." : "");
    }
    std::string restartError;
    const auto restart = m_PluginRestart.Poll(restartError, [this](std::string& error) {
        for (const auto& document : CollectDocuments()) if (document.IsDirty()) {
            error = "A document changed during restart; the current Editor was kept"; return false;
        }
        return true;
    });
    if (restart == Kite::PluginRestart::Result::Failed) m_PluginsPanel.SetExternalError(restartError);
    if (restart == Kite::PluginRestart::Result::Committed) { m_Closing = true; Kite::Application::Get().Close(); return; }
    if (m_CloseAfterWork && !IsExportActive() && (!m_PluginSession || !m_PluginSession->IsBuilding())) {
        m_CloseAfterWork = false; RequestClose();
    }
    if (WorkFrozen()) { UnlockCursor(); return; }
    if (m_PendingStopFromScript) {
        m_PendingStopFromScript = false;
        OnSceneStop();
    }
    if (m_PluginSession) m_PluginSession->ResumeJobs();
    Kite::ScriptCompiler::Get().PollCompletion();
    m_LastDeltaTime = ts.GetSeconds();
    m_FpsOverlay.RecordFrame(m_LastDeltaTime, Kite::RenderService::Get().GetLastFrameDiagnostics());

    m_ShaderHotReloadAccumSeconds += std::max(0.0f, m_LastDeltaTime);
    if (m_ShaderHotReloadAccumSeconds >= 1.0f) {
        m_ShaderHotReloadAccumSeconds = 0.0f;
        if (auto* rc = dynamic_cast<Kite::EditorRenderContext*>(Kite::Application::Get().GetRenderContext())) {
            rc->ExecuteOnOwnerThread([] { Kite::RenderService::Get().ReloadModifiedShaders(); });
        } else {
            Kite::RenderService::Get().ReloadModifiedShaders();
        }
    }

    // 0. Update Audio Subsystem
    Kite::AudioEngine::Update();


    HandleEditorShortcuts(ts);
    TickPlayMode(ts);
    UpdateSceneViewportRender(ts);
}

void EditorLayer::OnImGuiRender() {
    ImGuizmo::BeginFrame();
    ImGui::BeginDisabled(WorkFrozen());

    RenderMainMenuBar();

    m_EditorPreferences.Draw(Kite::Application::Get().GetWindow());

    // 2. Render UE5-style Extensible Workspace Tab Bar ([Scene] | [Studio Tabs...] [+])
    constexpr float kWorkspaceTabBarHeight = 30.0f;
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    RenderWorkspaceTabBar(mainViewport->WorkPos.y, kWorkspaceTabBarHeight);

    WorkspaceTab* activeStudioTab = FindWorkspaceTab(m_ActiveWorkspaceTabID);
    if (m_ActiveWorkspaceTabID != 0 && !activeStudioTab) {
        m_ActiveWorkspaceTabID = 0;
    }
    const bool materialWorkspaceActive = (activeStudioTab != nullptr);

    // Keep inactive Studio tabs compiling/validating without wasting GPU 3D preview passes
    for (auto& tab : m_WorkspaceTabs) {
        if (&tab != activeStudioTab) {
            TickBackgroundWorkspaceTab(tab);
        }
    }

    const float contentTopY = mainViewport->WorkPos.y + kWorkspaceTabBarHeight;
    const float toolbarHeight = 38.0f;
    const float statusBarHeight = 24.0f;

    // 2b. Render Fixed Toolbar directly beneath Workspace Tab Bar in Scene Workspace
    if (!materialWorkspaceActive) {
        RenderToolbar(contentTopY);
    }

    // 3. Fullscreen DockSpace Container (KeepAliveOnly preserves Scene layout behind active Studio tabs)
    const ImVec2 dockspacePos = materialWorkspaceActive
        ? ImVec2(mainViewport->WorkPos.x, contentTopY)
        : ImVec2(mainViewport->WorkPos.x, contentTopY + toolbarHeight);
    const ImVec2 dockspaceSize = materialWorkspaceActive
        ? ImVec2(mainViewport->WorkSize.x, std::max(1.0f, mainViewport->WorkSize.y - kWorkspaceTabBarHeight - statusBarHeight))
        : ImVec2(std::max(1.0f, mainViewport->WorkSize.x), std::max(1.0f, mainViewport->WorkSize.y - kWorkspaceTabBarHeight - toolbarHeight - statusBarHeight));

    ImGui::SetNextWindowPos(dockspacePos);
    ImGui::SetNextWindowSize(dockspaceSize);
    ImGui::SetNextWindowViewport(mainViewport->ID);

    ImGuiWindowFlags dockspaceWindowFlags = ImGuiWindowFlags_NoDocking
                                         | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
                                         | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                                         | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    if (materialWorkspaceActive) {
        dockspaceWindowFlags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

    ImGui::Begin("KiteEngineDockSpace", nullptr, dockspaceWindowFlags);
    ImGui::PopStyleVar(3);

    ImGuiID dockspaceID = ImGui::GetID("KiteMainDockspace");
    ImGuiDockNodeFlags dockspaceNodeFlags = ImGuiDockNodeFlags_NoWindowMenuButton;
    if (materialWorkspaceActive) {
        dockspaceNodeFlags |= ImGuiDockNodeFlags_KeepAliveOnly;
    }
    ImGui::DockSpace(dockspaceID, ImVec2(0.0f, 0.0f), dockspaceNodeFlags);

    // Build default docked layout if not yet configured or if reset requested
    ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspaceID);
    if (node == nullptr || node->IsEmpty() || !node->IsSplitNode() || m_ResetLayout) {
        m_ResetLayout = false;

        ImGui::DockBuilderRemoveNode(dockspaceID);
        ImGui::DockBuilderAddNode(dockspaceID, ImGuiDockNodeFlags_DockSpace | ImGuiDockNodeFlags_NoWindowMenuButton);
        ImGui::DockBuilderSetNodeSize(dockspaceID, dockspaceSize);

        ImGuiID dock_main = dockspaceID;
        ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.20f, nullptr, &dock_main);
        ImGuiID dock_right = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.28f, nullptr, &dock_main);
        ImGuiID dock_bottom = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.28f, nullptr, &dock_main);
        m_DockRightId = dock_right;
        m_DockBottomId = dock_bottom;
        m_PluginPanelHost.ResetDockCache();

        // Unity Standard Layout: Hierarchy & UI Library on Left, Project & Console on Bottom, Inspector on Right
        ImGui::DockBuilderDockWindow("Hierarchy", dock_left);
        ImGui::DockBuilderDockWindow("UI Library", dock_left);
        ImGui::DockBuilderDockWindow("Scene", dock_main);
        ImGui::DockBuilderDockWindow("Project", dock_bottom);
        ImGui::DockBuilderDockWindow("Console", dock_bottom);
        ImGui::DockBuilderDockWindow("Inspector", dock_right);
        ImGui::DockBuilderDockWindow("Profiler & Diagnostics", dock_right);
        ImGui::DockBuilderDockWindow("NavMesh Baker", dock_right);

        ImGui::DockBuilderFinish(dockspaceID);
    }
    ImGui::End(); // End KiteEngineDockSpace

    if (materialWorkspaceActive) {
        m_ViewportHovered = false;
        m_ViewportFocused = false;
        Kite::Input::SetViewportHovered(false);

        RenderActiveWorkspaceTab(*activeStudioTab, dockspacePos, dockspaceSize);
    } else {
        SyncContextualViewportMode();
        RenderSceneViewportWindow();

    // 5. Scene Hierarchy & Inspector Panels (Unity dock tabs without X close button)
    if (m_ShowSceneHierarchy || m_ShowProperties) {
        m_SceneHierarchyPanel.OnImGuiRender(m_ShowSceneHierarchy ? &m_ShowSceneHierarchy : nullptr,
                                            m_ShowProperties ? &m_ShowProperties : nullptr);
    }

    // 6. Console Log Panel
    if (m_ShowConsole) {
        m_ConsolePanel.OnImGuiRender(nullptr);
    }

    // 8. Content Browser Panel
    if (m_ShowContentBrowser) {
        m_ContentBrowserPanel.OnImGuiRender(nullptr);
    }

    // 9. UI Widget Palette Panel (Phase 34 Step 7.4)
    if (m_ShowUIPalette) {
        m_UIPalettePanel.SetContext(m_Scene.get());
        m_UIPalettePanel.OnImGuiRender(nullptr);
    }

    // 10. Prefab Studio Panel (M21-A0.4)
    m_PrefabStudioPanel.OnImGuiRender(&m_ShowPrefabStudio);

    // 10d. HLSL Shader Studio Panel (Phase 38.1 Step 4)
    if (m_ShowHLSLStudio) {
        m_HLSLStudioPanel.OnImGuiRender(&m_ShowHLSLStudio);
    }

    if (m_ShowMaterialInstanceEditor) {
        m_MaterialInstancePanel.OnImGuiRender(&m_ShowMaterialInstanceEditor);
    }

    // 10f. Plugin Dockable Utility Panels
    if (m_PluginSession && !WorkFrozen()) {
        const std::uint64_t activeSceneId = m_Scene ? m_Scene->GetInstanceId() : 0ull;
        const auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
        const std::uint64_t selUUID = selEnt ? static_cast<std::uint64_t>(selEnt.GetUUID()) : 0ull;
        const bool isPlay = (m_SceneState != SceneState::Edit);
        ImGuiID resolvedRight = m_DockRightId;
        ImGuiID resolvedBottom = m_DockBottomId;
        if (resolvedRight == 0) {
            if (ImGuiWindow* w = ImGui::FindWindowByName("Inspector")) resolvedRight = w->DockId;
        }
        if (resolvedBottom == 0) {
            if (ImGuiWindow* w = ImGui::FindWindowByName("Project")) resolvedBottom = w->DockId;
        }
        const Kite::u64 revBeforePanels = m_SceneHistory.GetWorkingRevision();
        m_PluginPanelHost.RenderUtilityPanels(
            m_PluginSession->RuntimeServices(),
            resolvedRight,
            resolvedBottom,
            activeSceneId,
            selUUID,
            isPlay);
        if (m_SceneHistory.GetWorkingRevision() != revBeforePanels) {
            UpdateWindowTitle();
        }
    }

    } // !materialWorkspaceActive

    // 10e. Plugins Panel (PLG-10)
    ImGui::EndDisabled();
    if (m_ShowPluginsPanel) {
        ImGui::BeginDisabled(m_DocumentGuard.IsPending() || m_PluginRestart.IsWaiting());
        m_PluginsPanel.OnImGuiRender(&m_ShowPluginsPanel, m_SceneState != SceneState::Edit);
        ImGui::EndDisabled();
    }
    ImGui::BeginDisabled(WorkFrozen());

    if (!materialWorkspaceActive) DrawWorldPartition();

    // 11. Profiler & Diagnostics Panel (M24-E2)
    if (!materialWorkspaceActive && m_ShowTelemetry) {
        const Kite::PhysicsStepTelemetry stepStats = m_PhysicsScene
            ? m_PhysicsScene->GetLastStepTelemetry()
            : Kite::PhysicsStepTelemetry{};
        const Kite::PhysicsShapeCacheStats cacheStats = m_PhysicsScene
            ? m_PhysicsScene->GetShapeCacheStats()
            : Kite::PhysicsShapeCacheStats{};
        const Kite::PhysicsTempAllocatorStats tempStats = m_PhysicsScene
            ? m_PhysicsScene->GetTempAllocatorStats()
            : Kite::PhysicsTempAllocatorStats{};

        Kite::ProfilerTelemetryData telemetry{
            .DeltaTime = m_LastDeltaTime,
            .FPS = m_LastDeltaTime > 0.0f ? 1.0f / m_LastDeltaTime : 0.0f,
            .CameraPosition = m_CameraController->GetCamera().GetPosition(),
            .CameraRotation = m_CameraController->GetCamera().GetRotation(),
            .HasPhysics = (m_PhysicsScene != nullptr),
            .TotalBodies = m_PhysicsScene ? m_PhysicsScene->GetNumBodies() : 0,
            .ActiveBodies = m_PhysicsScene ? m_PhysicsScene->GetNumActiveBodies() : 0,
            .PhysicsStepTimeMs = stepStats.LastStepTimeMs,
            .PhysicsTotalSteps = stepStats.TotalSteps,
            .PhysicsManifoldCacheFullCount = stepStats.ManifoldCacheFullCount,
            .PhysicsBodyPairCacheFullCount = stepStats.BodyPairCacheFullCount,
            .PhysicsContactConstraintsFullCount = stepStats.ContactConstraintsFullCount,
            .PhysicsCookedShapeRestores = stepStats.CookedShapeRestores,
            .PhysicsShapeCacheEntries = static_cast<Kite::u32>(cacheStats.EntryCount),
            .PhysicsShapeCacheHits = cacheStats.CacheHits,
            .PhysicsShapeCacheMisses = cacheStats.CacheMisses,
            .PhysicsJobHighWaterMark = m_PhysicsScene ? m_PhysicsScene->GetJobHighWaterMark() : 0,
            .PhysicsActiveDebugDraws = m_PhysicsScene ? m_PhysicsScene->GetActiveDebugDrawCount() : 0,
            .PhysicsDeterministic = Kite::PhysicsScene::IsDeterministicBuildEnabled() &&
                                    (!m_PhysicsScene || m_PhysicsScene->GetSettings().DeterministicSimulation),
            .PhysicsDoublePrecision = Kite::PhysicsScene::IsDoublePrecisionEnabled(),
            .PhysicsDebugToolsEnabled = Kite::PhysicsScene::IsDebugToolsEnabled(),
            .PhysicsActiveBroadPhaseQueries = m_PhysicsScene ? m_PhysicsScene->GetActiveBroadPhaseQueryCount() : 0,
            .PhysicsTempAllocatorCurrentBytes = tempStats.CurrentBytes,
            .PhysicsTempAllocatorPeakBytes = tempStats.PeakBytes,
            .PhysicsTempAllocatorCapacityBytes = tempStats.CapacityBytes,
            .PhysicsTempAllocatorMallocFallbackCount = tempStats.MallocFallbackCount,
            .ShowPhysicsWireframe = m_ShowPhysicsDebug,
            .DrawBoundingBoxes = m_PhysicsDrawSettings.DrawBoundingBoxes,
            .DrawVelocity = m_PhysicsDrawSettings.DrawVelocity,
            .DrawCenterOfMass = m_PhysicsDrawSettings.DrawCenterOfMass,
            .DrawWorldTransforms = m_PhysicsDrawSettings.DrawWorldTransforms,
            .DrawConstraints = m_PhysicsDrawSettings.DrawConstraints,
            .DrawConstraintLimits = m_PhysicsDrawSettings.DrawConstraintLimits,
            .DrawSleepState = m_PhysicsDrawSettings.DrawSleepState,
            .DrawMaterialColors = m_PhysicsDrawSettings.DrawMaterialColors,
            .DrawContacts = m_PhysicsDrawSettings.DrawContacts,
            .DrawQueryDebug = m_PhysicsDrawSettings.DrawQueryDebug,
            .DrawCollidersSelectedOnly = m_PhysicsDrawSettings.DrawCollidersSelectedOnly,
            .DebugLineCount = Kite::RenderService::Get().GetPhysicsDebugLineCount()
        };

        ProfileWorldPartition(telemetry);
        m_ProfilerPanel.OnImGuiRender(telemetry, &m_ShowTelemetry);

        m_ShowPhysicsDebug = telemetry.ShowPhysicsWireframe;
        m_PhysicsDrawSettings.DrawBoundingBoxes = telemetry.DrawBoundingBoxes;
        m_PhysicsDrawSettings.DrawVelocity = telemetry.DrawVelocity;
        m_PhysicsDrawSettings.DrawCenterOfMass = telemetry.DrawCenterOfMass;
        m_PhysicsDrawSettings.DrawWorldTransforms = telemetry.DrawWorldTransforms;
        m_PhysicsDrawSettings.DrawConstraints = telemetry.DrawConstraints;
        m_PhysicsDrawSettings.DrawConstraintLimits = telemetry.DrawConstraintLimits;
        m_PhysicsDrawSettings.DrawSleepState = telemetry.DrawSleepState;
        m_PhysicsDrawSettings.DrawMaterialColors = telemetry.DrawMaterialColors;
        m_PhysicsDrawSettings.DrawContacts = telemetry.DrawContacts;
        m_PhysicsDrawSettings.DrawQueryDebug = telemetry.DrawQueryDebug;
        m_PhysicsDrawSettings.DrawCollidersSelectedOnly = telemetry.DrawCollidersSelectedOnly;
    }

    // 11b. NavMesh Baker Panel (M31-C2.2a)
    if (!materialWorkspaceActive && m_ShowNavMeshBaker) {
        m_NavMeshBakerPanel.OnImGuiRender(m_Scene.get(), &m_ShowNavMeshBaker);
    }

    // 10. 3D Model Asset Ingestion Confirmation Modal
    RenderImportModal();

    // 11. Standalone Game Packaging & Export Modal (Phase 23)
    ImGui::EndDisabled();
    ImGui::BeginDisabled(m_DocumentGuard.IsPending() || m_PluginRestart.IsWaiting() || (m_PluginSession && m_PluginSession->IsBuilding()));
    RenderExportGameModal();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(WorkFrozen());

    // 12. Project Configuration & Hardware Graphics RHI Settings Modal (Phase 33 Step 6)
    RenderProjectSettingsModal();

    // 13. Unity Style Persistent Status Bar (Bottom edge)
    RenderStatusBar();
    if (m_ShowFpsOverlay && m_HasStatusBarFpsAnchor) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        bool vsyncEnabled = Kite::Application::Get().GetWindow().IsVSync();
        const bool prevVsync = vsyncEnabled;
        m_ViewportHudPerfRect = m_FpsOverlay.DrawAnchoredOverlay(
            m_StatusBarFpsAnchor,
            vp->WorkPos,
            ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
            &m_ShowFpsOverlay,
            &vsyncEnabled);
        if (vsyncEnabled != prevVsync) {
            Kite::Application::Get().GetWindow().SetVSync(vsyncEnabled);
            m_EditorPreferences.Save(Kite::Application::Get().GetWindow());
        }
    } else {
        m_FpsOverlay.SetHardwarePollingEnabled(false);
        m_ViewportHudPerfRect = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (!materialWorkspaceActive && m_PendingInspectorScroll.has_value()) {
        if (ImGui::Begin("Inspector", nullptr)) {
            ImGui::SetScrollY(std::clamp(*m_PendingInspectorScroll, 0.0f, 1.0f) * ImGui::GetScrollMaxY());
        }
        ImGui::End();
        m_PendingInspectorScroll.reset();
    }
    if (!m_PendingFocusWindow.empty()) {
        ImGui::SetWindowFocus(m_PendingFocusWindow.c_str());
        m_PendingFocusWindow.clear();
    }
    ImGui::EndDisabled();
    RenderDocumentDecision();
    if (m_PluginRestart.IsWaiting()) ImGui::OpenPopup("Restarting Editor");
    if (ImGui::BeginPopupModal("Restarting Editor", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!m_PluginRestart.IsWaiting()) ImGui::CloseCurrentPopup();
        else {
            ImGui::TextUnformatted("Waiting for the new Editor to acknowledge startup.");
            if (ImGui::Button("Cancel restart")) { m_PluginRestart.Cancel(); ImGui::CloseCurrentPopup(); }
        }
        ImGui::EndPopup();
    }
}

void EditorLayer::DrawPluginCreateEntityMenuItems() {
    if (!m_PluginSession || WorkFrozen() || !m_Scene || m_SceneState != SceneState::Edit) return;
    std::vector<Kite::RegisteredEntityTemplateInfo> templates;
    m_PluginSession->RuntimeServices().GetRegisteredEntityTemplates(templates);
    if (templates.empty()) return;

    ImGui::Separator();
    for (const auto& tmpl : templates) {
        if (!tmpl.Category.empty()) continue;
        if (ImGui::MenuItem(tmpl.DisplayName.c_str())) {
            SpawnPluginEntityTemplate(tmpl);
        }
    }

    std::vector<std::string> categories;
    for (const auto& tmpl : templates) {
        if (tmpl.Category.empty()) continue;
        if (std::find(categories.begin(), categories.end(), tmpl.Category) == categories.end()) {
            categories.push_back(tmpl.Category);
        }
    }
    for (const auto& cat : categories) {
        if (ImGui::BeginMenu(cat.c_str())) {
            for (const auto& tmpl : templates) {
                if (tmpl.Category != cat) continue;
                if (ImGui::MenuItem(tmpl.DisplayName.c_str())) {
                    SpawnPluginEntityTemplate(tmpl);
                }
            }
            ImGui::EndMenu();
        }
    }
}

void EditorLayer::SpawnPluginEntityTemplate(const Kite::RegisteredEntityTemplateInfo& tmpl) {
    if (m_SceneState != SceneState::Edit || !m_Scene || !m_PluginSession || WorkFrozen()) return;
    const std::uint64_t sceneId = m_Scene->GetInstanceId();
    const auto& rt = m_PluginSession->RuntimeServices().Services();
    if (!rt.SetComponent) return;

    m_SceneHistory.BeginTransaction(*m_Scene,
                                    "Create " + tmpl.DisplayName,
                                    {},
                                    m_PhysicsScene.get(),
                                    &m_SerializerContext);
    Kite::Entity ent = m_Scene->CreateEntity(tmpl.DisplayName);
    auto& tc = ent.GetComponent<Kite::TransformComponent>();
    tc.Translation = glm::vec3(tmpl.DefaultPosition[0], tmpl.DefaultPosition[1], tmpl.DefaultPosition[2]);
    const std::uint64_t uuid = static_cast<std::uint64_t>(ent.GetUUID());
    if (!rt.SetComponent(rt.User, tmpl.Owner, {sceneId, uuid}, tmpl.ComponentTypeId.c_str(), nullptr, 0u)) {
        m_Scene->DestroyEntity(ent);
        m_SceneHistory.CancelTransaction();
        return;
    }
    m_SceneHistory.CommitTransaction(*m_Scene, m_PhysicsScene.get(), &m_SerializerContext, false);
    m_SceneHierarchyPanel.SetSelectedEntity(ent);
    UpdateWindowTitle();

    m_LastContextualSelectionUUID = uuid;
    m_SuppressedContextualModeEntityUUID = 0ull;
    if (!tmpl.ActivatePanelId.empty()) {
        m_PluginSession->RuntimeServices().SetActiveViewportModePanel(
            tmpl.ActivatePanelId.c_str(), sceneId, uuid, false);
    }
}

void EditorLayer::SyncContextualViewportMode() {
    if (!m_PluginSession || !m_Scene || m_SceneState != SceneState::Edit || WorkFrozen()) {
        return;
    }
    const std::uint64_t sceneId = m_Scene->GetInstanceId();
    const auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
    const std::uint64_t selUUID = selEnt ? static_cast<std::uint64_t>(selEnt.GetUUID()) : 0ull;

    if (selUUID != m_LastContextualSelectionUUID) {
        m_SuppressedContextualModeEntityUUID = 0ull;
        m_LastContextualSelectionUUID = selUUID;
    }

    std::vector<Kite::RegisteredEditorPanelInfo> panels;
    m_PluginSession->RuntimeServices().GetRegisteredEditorPanels(panels);

    const Kite::RegisteredEditorPanelInfo* matchingToolbar = nullptr;
    if (selUUID != 0ull) {
        for (const auto& panel : panels) {
            if (panel.Kind == Kite::SDK::EditorPanelKind::ViewportMode &&
                panel.DefaultSlot == Kite::SDK::EditorPanelSlot::ViewportToolbar &&
                !panel.TargetComponentTypeId.empty() &&
                m_PluginSession->RuntimeServices().HasComponentOnEntity(
                    sceneId, selUUID, panel.TargetComponentTypeId.c_str())) {
                matchingToolbar = &panel;
                break;
            }
        }
    }

    const std::string activeModeId = m_PluginSession->RuntimeServices().GetActiveViewportModePanelId();
    const Kite::RegisteredEditorPanelInfo* activePanel = nullptr;
    for (const auto& panel : panels) {
        if (panel.PanelId == activeModeId) {
            activePanel = &panel;
            break;
        }
    }

    if (matchingToolbar) {
        if (activeModeId == matchingToolbar->PanelId) {
            m_SuppressedContextualModeEntityUUID = 0ull;
        } else if (selUUID != m_SuppressedContextualModeEntityUUID &&
                   (!activePanel || activePanel->DefaultSlot == Kite::SDK::EditorPanelSlot::ViewportToolbar)) {
            m_PluginSession->RuntimeServices().SetActiveViewportModePanel(
                matchingToolbar->PanelId.c_str(), sceneId, selUUID, false);
        }
    } else if (activePanel && activePanel->DefaultSlot == Kite::SDK::EditorPanelSlot::ViewportToolbar) {
        m_PluginSession->RuntimeServices().SetActiveViewportModePanel(nullptr, sceneId, selUUID, false);
    }
}
