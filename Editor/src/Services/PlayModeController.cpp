#include "EditorServicePreamble.hpp"
#include <Kite/MaterialParameterCollection.hpp>

void EditorLayer::OnScenePlay() {
    if (WorkFrozen()) return;
    if (m_SceneState == SceneState::Edit && m_PluginSession && !m_PluginSession->MatchesDesired()) {
        m_PluginsPanel.SetExternalError("Build and restart to activate the Desired plugin selection before Play.");
        m_ShowPluginsPanel = true; return;
    }
    if (m_SceneState == SceneState::Play) return;
    if (m_ActiveWorkspaceTabID != 0) {
        m_ActiveWorkspaceTabID = 0;
    }
    if (m_SceneState == SceneState::Pause) {
        m_SceneState = SceneState::Play;
    if (m_PluginSession && m_Scene) {
        m_PluginSession->RuntimeServices().SetViewportModeSuspendedForPlay(true, m_Scene->GetInstanceId(), 0ull);
    }
        m_SimulationDriver.Resume();
        return;
    }

    if (m_ConsolePanel.GetClearOnPlay()) {
        m_ConsolePanel.Clear();
    }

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

    CompileAndHotReloadAssets(false);

    std::vector<std::string> readiness;
    if (!m_EditorScene->ExtensionsReady(readiness)) {
        m_PluginsPanel.SetExternalError(readiness.empty() ? "Scene plugin data is not ready for Play" : readiness.front());
        m_ShowPluginsPanel = true; return;
    }
    // Stage the entire world before publishing Play or replacing edit physics.
    std::unique_ptr<Kite::PhysicsScene> candidatePhysics;
    std::shared_ptr<Kite::Scene> candidate;
    try {
        candidatePhysics = std::make_unique<Kite::PhysicsScene>(BuildProjectPhysicsSettings());
        ApplyProjectPhysicsSettingsToEditor();
        if (auto proj = Kite::Project::GetActive()) {
            const auto& cfg = proj->GetConfig();
            Kite::LayerCollisionMatrix matrix;
            matrix.Rows = cfg.LayerCollisionMatrix;
            candidatePhysics->SetLayerCollisionMatrix(matrix);
            if (!cfg.InputActions.empty() || !cfg.InputAxes.empty()) {
                auto& actionMap = Kite::Input::GetActionMap();
                actionMap.Clear();
                for (const auto& a : cfg.InputActions) {
                    Kite::InputActionDefinition def;
                    def.Name = a.Name;
                    for (const auto& b : a.Bindings) {
                        def.Bindings.push_back(Kite::InputActionBinding{ static_cast<Kite::InputBindingDevice>(b.Device), b.Code });
                    }
                    actionMap.RegisterAction(std::move(def));
                }
                for (const auto& ax : cfg.InputAxes) {
                    Kite::InputAxisDefinition def;
                    def.Name = ax.Name;
                    def.Deadzone = ax.Deadzone;
                    for (const auto& b : ax.Bindings) {
                        def.Bindings.push_back(Kite::InputAxisBinding{
                            static_cast<Kite::InputBindingDevice>(b.Device),
                            b.PositiveCode, b.NegativeCode, { b.ScaleX, b.ScaleY }, b.Scale
                        });
                    }
                    actionMap.RegisterAxis(std::move(def));
                }
            } else {
                Kite::Input::GetActionMap().LoadDefaultBindings();
            }
        }
        if (m_EditorScene) {
            m_EditorScene->CancelActiveNavMeshBake();
        }
        // A Play copy never borrows the preview registry's workers, tickets or journal.
        candidate = Kite::Scene::Copy(m_EditorScene);
        if (!candidate) { m_PluginsPanel.SetExternalError("Could not clone scene plugin data for Play"); m_ShowPluginsPanel = true; return; }
        Kite::ScriptHotReloadManager::Get().SyncInputContext(static_cast<GLFWwindow*>(Kite::Application::Get().GetWindow().GetNativeWindow()));
        candidate->SetRuntimeControl(Kite::SceneRuntimeControl{
            [this](bool paused) {
                if (paused) {
                    OnScenePause();
                } else if (m_SceneState == SceneState::Pause) {
                    m_SceneState = SceneState::Play;
    if (m_PluginSession && m_Scene) {
        m_PluginSession->RuntimeServices().SetViewportModeSuspendedForPlay(true, m_Scene->GetInstanceId(), 0ull);
    }
                    m_SimulationDriver.Resume();
                }
            },
            [this]() { return m_SceneState == SceneState::Pause; },
            [this]() { m_PendingStopFromScript = true; }
        });
        candidate->OnRuntimeStart(candidatePhysics.get());
        if (!candidate->IsRuntimeActive() || candidate->IsSimulationFaulted()) {
            candidate->OnRuntimeStop(candidatePhysics.get()); candidate->Clear();
            m_PluginsPanel.SetExternalError("Scene plugin initialization failed; the edit world was kept"); m_ShowPluginsPanel = true; return;
        }
    } catch (const std::exception& error) {
        if (candidate) { candidate->OnRuntimeStop(candidatePhysics.get()); candidate->Clear(); }
        m_PluginsPanel.SetExternalError(std::string("Play failed: ") + error.what()); m_ShowPluginsPanel = true; return;
    }
    m_RuntimeScene = std::move(candidate);
    m_EditorPhysicsScene = std::move(m_PhysicsScene);
    m_PhysicsScene = std::move(candidatePhysics);
    m_Scene = m_RuntimeScene;

    // Update panel contexts to point to the active runtime scene
    m_SceneHierarchyPanel.SetContext(m_Scene.get(), m_PhysicsScene.get());
    if (auto proj = Kite::Project::GetActive()) {
        m_SceneHierarchyPanel.SetLayerNames(proj->GetConfig().LayerNames);
    }
    m_UIPalettePanel.SetContext(m_Scene.get());
    m_SceneHierarchyPanel.SetSelectedEntity({});

    m_SceneState = SceneState::Play;
    if (m_PluginSession && m_Scene) {
        m_PluginSession->RuntimeServices().SetViewportModeSuspendedForPlay(true, m_Scene->GetInstanceId(), 0ull);
    }
    m_SimulationDriver.Reset();
    m_SimulationDriver.SetSpeed(m_SimulationSpeed);
    m_SimulationDriver.Resume();
    m_UseEditorCameraInPlay = false;
    KITE_INFO("Simulation started (Play Mode). Ephemeral Runtime Scene cloned from pristine Editor Scene.");
}


void EditorLayer::OnScenePause() {
    m_SceneState = SceneState::Pause;
    m_SimulationDriver.Pause();
    UnlockCursor();
    KITE_INFO("Simulation paused. Viewport Free-Fly inspection enabled.");
}

void EditorLayer::OnSceneStop() {
    if (m_SceneState == SceneState::Edit) return;

    UnlockCursor();
    Kite::Input::SetGameplayInputBlocked(false);
    m_PendingStopFromScript = false;
    m_PlayUIConsumedMouse = false;
    m_PrevPlayMouseDown = false;
    m_PendingPlayUIActions.clear();

    m_SceneState = SceneState::Edit;
    m_SimulationDriver.Reset();

    if (m_RuntimeScene) {
        m_RuntimeScene->ClearRuntimeControl();
        m_RuntimeScene->Clear();
        m_RuntimeScene.reset();
    }
    Kite::MaterialParameterCollectionRegistry::Get().ResetOverridesToDefaults();
    m_PhysicsScene.reset();
    m_PhysicsScene = std::move(m_EditorPhysicsScene);

    // Restore pristine EditorScene (Phase 18.2: Zero Physics Drift)
    m_Scene = m_EditorScene;
    if (m_PluginSession && m_Scene) {
        const auto selEnt = m_SceneHierarchyPanel.GetSelectedEntity();
        const std::uint64_t selUUID = selEnt ? static_cast<std::uint64_t>(selEnt.GetUUID()) : 0ull;
        m_PluginSession->RuntimeServices().SetViewportModeSuspendedForPlay(false, m_Scene->GetInstanceId(), selUUID);
    }

    // Zero-drift physics restoration to pristine editor transforms
    if (m_Scene && m_PhysicsScene) {
        m_Scene->RestorePhysicsBodies(m_PhysicsScene.get());
    }

    ResetSimulation();

    // Restore panel contexts to pristine EditorScene
    m_SceneHierarchyPanel.SetContext(m_Scene.get(), m_PhysicsScene.get());
    if (auto proj = Kite::Project::GetActive()) {
        m_SceneHierarchyPanel.SetLayerNames(proj->GetConfig().LayerNames);
    }
    m_UIPalettePanel.SetContext(m_Scene.get());
    m_SceneHierarchyPanel.SetSelectedEntity({});

    m_UseEditorCameraInPlay = false;
    m_GizmoTransactionActive = false;
    m_PilotTransactionActive = false;
    m_SceneHistory.SetRecordingSuspended(false);
    KITE_INFO("Simulation stopped (Edit Mode). Restored pristine Editor Scene with zero physics drift.");
}


void EditorLayer::ResetSimulation() {
    KITE_INFO("Resetting physics simulation state");
    m_SimulationDriver.Reset();

    // Reset all registered dynamic bodies (pyramid crates, cones, tires, demo shapes) to initial poses
    for (const auto& [bodyIDRaw, state] : m_InitialDynamicStates) {
        Kite::PhysicsBodyHandle bodyID(bodyIDRaw);
        if (!bodyID.IsInvalid() && m_PhysicsScene && m_PhysicsScene->IsBodyValid(bodyID)) {
            m_PhysicsScene->SetBodyPositionAndRotation(bodyID, state.Position, state.Rotation, true);
            m_PhysicsScene->SetLinearVelocity(bodyID, glm::vec3(0.0f));
            m_PhysicsScene->SetAngularVelocity(bodyID, glm::vec3(0.0f));
        }
    }

}


void EditorLayer::TickPlayMode(Kite::Timestep ts) {
    if (m_Scene && m_SceneState == SceneState::Edit) m_Scene->UpdateWorldTransforms();

    // C++ Native Scripting Runtime Execution & Shared Simulation Driver (EJ-13)
    if (m_SceneState == SceneState::Play || m_SceneState == SceneState::Pause) {
        if (m_StepSingleFrame) {
            m_SimulationDriver.RequestSingleStep();
            m_StepSingleFrame = false;
        }
        m_SimulationDriver.SetPaused(m_SceneState == SceneState::Pause);
        m_SimulationDriver.SetSpeed(m_SimulationSpeed);
        if (m_Scene) {
            const float simAspect = (m_ViewportHeight > 0)
                ? (static_cast<float>(m_ViewportWidth) / static_cast<float>(m_ViewportHeight))
                : (16.0f / 9.0f);
            m_Scene->GetCameraDirector().SetDefaultViewportAspect(simAspect);
            m_SimulationDriver.AdvanceFrame(ts.GetSeconds(), *m_Scene, m_PhysicsScene.get());
        }
    } else if (m_Scene) {
        // Live VFX Viewport Preview in Edit Mode (Phase 31 Step 6 / M20 SceneVFXSystem)
        m_Scene->GetVFXSystem().TickEditPreview(*m_Scene, ts, m_PhysicsScene.get());
    }

    if (auto* activeTab = FindWorkspaceTab(m_ActiveWorkspaceTabID);
        activeTab && activeTab->Kind == WorkspaceTabKind::VFX && activeTab->VFXPanel) {
        activeTab->VFXPanel->SetSceneContext(m_Scene.get());
        activeTab->VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
        activeTab->VFXPanel->OnUpdate(ts);
    }
}

// Opt-in native acceptance probe: exercises this product's real update and controls.
void EditorLayer::VerifySimulationContract() {
    struct Probe final : Kite::ScriptableEntity {
        int Frames = 0, Ticks = 0, Late = 0, Held = 0;
        void OnUpdate(Kite::Timestep) override { ++Frames; }
        void OnFixedUpdate(Kite::Timestep) override {
            ++Ticks;
            const bool held = Kite::Input::IsKeyPressed(Kite::KeyCode::W);
            Held += held;
            auto& body = GetComponent<Kite::RigidBody3D>();
            GetEntity().GetScene()->GetPhysicsScene()->SetLinearVelocity(body.RuntimeBodyID, glm::vec3(held ? 2.0f : 0.0f, 0, 0));
        }
        void OnLateUpdate(Kite::Timestep) override { ++Late; }
    };
    const auto require = [](bool condition) { if (!condition) throw std::runtime_error("Product simulation contract failed"); };
    const auto* previousInput = Kite::Input::GetInputContext();
    Kite::InputContext hardware = *previousInput;
    struct RestoreInput {
        const Kite::InputContext* Previous;
        ~RestoreInput() { Kite::Input::SetInputContext(Previous); Kite::ScriptHotReloadManager::Get().SyncInputContext(); }
    } restoreInput{previousInput};
    hardware.IsKeyPressedFn = [](Kite::KeyCode key) { return key == Kite::KeyCode::W; };
    hardware.IsMouseButtonPressedFn = [](Kite::MouseCode) { return false; };
    Kite::Input::SetInputContext(&hardware);
    NewScene();
    auto actor = m_EditorScene->CreateEntity("SimulationAcceptance");
    actor.GetComponent<Kite::TransformComponent>().Translation.y = 20.0f;
    actor.AddComponent<Kite::CollisionShape3D>();
    actor.AddComponent<Kite::RigidBody3D>().GravityFactor = 0.0f;
    actor.AddComponent<Kite::ScriptStackComponent>().AddScript<Probe>();
    for (int rate : {30, 60, 144}) {
        OnScenePlay();
        auto runtimeActor = m_Scene->GetEntityByUUID(actor.GetUUID());
        auto* instance = runtimeActor.GetComponent<Kite::ScriptStackComponent>().GetScript<Probe>();
        require(instance != nullptr);
        for (int frame = 0; frame < rate; ++frame) OnUpdate(1.0f / rate);
        const float x = runtimeActor.GetWorldTransform()[3].x;
        require(m_SimulationDriver.GetClock().GetDiagnostics().TotalTicksExecuted == 60);
        require(instance->Ticks == 60 && instance->Held == 60 && instance->Frames == rate && instance->Late == rate);
        require(std::abs(x - 2.0f) < 0.01f);
        OnScenePause();
        m_StepSingleFrame = true;
        OnUpdate(0.0f);
        require(instance->Ticks == 61 && m_SceneState == SceneState::Pause);
        OnScenePlay(); // Resume must keep the same world and script instance.
        require(m_Scene->GetEntityByUUID(actor.GetUUID()).GetComponent<Kite::ScriptStackComponent>().GetScript<Probe>() == instance);
        m_SimulationSpeed = 0.0f;
        const auto framesBeforeZero = instance->Frames;
        OnUpdate(1.0f);
        require(instance->Ticks == 61 && instance->Frames == framesBeforeZero);
        m_SimulationSpeed = 1.0f;
        KITE_INFO("PRODUCT_SIM_PASS Editor rate={0} ticks=60 held=60 x={1}", rate, x);
        OnSceneStop();
        require(actor.GetComponent<Kite::TransformComponent>().Translation.x == 0.0f);
        require(m_PhysicsScene->GetNumBodies() == 0);
    }
    NewScene();
    Kite::Input::SetInputContext(previousInput);
}

