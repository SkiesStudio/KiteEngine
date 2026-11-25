#include <Axle/AssetManager.hpp>
#include "RuntimeLayer.hpp"
#include <Axle/ProjectRenderSettingsSync.hpp>
#include <Axle/Application.hpp>
#include <Axle/Package.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/PrimitiveMesh.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/Path.hpp>
#include <stdexcept>
#include <Axle/RenderCommand.hpp>
#include <Axle/AudioEngine.hpp>
#include <GLFW/glfw3.h>
#include <algorithm>

namespace Axle {

    RuntimeLayer::RuntimeLayer(const std::filesystem::path& projectPath, std::shared_ptr<Project> preparedProject)
        : Layer("RuntimeLayer"), m_ProjectPath(projectPath), m_PreparedProject(std::move(preparedProject)), m_Camera(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f) {
    }

    void RuntimeLayer::OnAttach() {
        AXLE_INFO("RuntimeLayer attached - Initializing Axle Standalone Game Player (Zero-ImGui Shipping Runtime)");

        // Initialize Audio Subsystem
        AudioEngine::Init();

        auto& window = Application::Get().GetWindow();
        m_WindowWidth = window.GetWidth();
        m_WindowHeight = window.GetHeight();

        // 1. Sync GLFW input context and initialize gameplay scripts module
        ScriptHotReloadManager::Get().SyncInputContext(static_cast<GLFWwindow*>(window.GetNativeWindow()));
#if !defined(AXLE_STATIC_RUNTIME)
        ScriptHotReloadManager::Get().Initialize("AxleScripts.dll");
#endif
        InitializeCompiledScripts();
        m_Composition = std::make_unique<RuntimeComposition>();

        // 2. Initialize Hardware 2D Canvas for In-Game UI & HUD
        m_Canvas.Init();

        // 3. Initialize Physics Scene
        m_PhysicsScene = std::make_unique<PhysicsScene>();

        // 4. Initialize unified RenderService
        if (!RenderService::Get().Init()) throw std::runtime_error("Runtime render service initialization failed");

        // 4. Initial Perspective Camera
        const float aspect = (m_WindowHeight > 0) ? (static_cast<float>(m_WindowWidth) / static_cast<float>(m_WindowHeight)) : (16.0f / 9.0f);
        m_Camera.SetProjection(45.0f, aspect, 0.1f, 1000.0f);
        m_Camera.SetPosition(glm::vec3(0.0f, 6.0f, 18.0f));
        m_Camera.SetRotation(glm::vec3(-12.0f, 0.0f, 0.0f));

        // 5. Load Project and Startup Scene
        LoadProjectAndStartScene();
    }

    void RuntimeLayer::LoadProjectAndStartScene() {
        // Step A: Locate project configuration
        std::filesystem::path projPath = m_ProjectPath;
        if (projPath.empty()) {
            if (FileSystem::Exists("Sandbox.axleproj")) {
                projPath = "Sandbox.axleproj";
            } else if (FileSystem::Exists("Project.axleproj")) {
                projPath = "Project.axleproj";
            } else {
                auto resolved = FileSystem::ResolveAssetPath("Sandbox.axleproj");
                if (FileSystem::Exists(resolved)) projPath = resolved;
            }
        }

        std::shared_ptr<Project> project = m_PreparedProject;
        if (project) Project::SetActive(project);
        else if (!projPath.empty() && FileSystem::Exists(projPath)) {
            project = Project::Load(projPath);
            if (project) {
                AXLE_INFO("Runtime: Loaded project from '{0}'", PathToUtf8(projPath));
            }
        }

        AssetManager::Init(FileSystem::GetAssetDirectory());

        // Step B: Locate start scene
        std::filesystem::path startScenePath;
        if (project && !project->GetConfig().StartScene.empty()) {
            startScenePath = Project::GetAssetFileSystemPath(project->GetConfig().StartScene);
        }
        m_Scene = std::make_shared<Scene>();

        // Step C: Deserialize scene if found
        bool sceneLoaded = false;
        if (!startScenePath.empty() && FileSystem::Exists(startScenePath)) {
            SceneSerializer serializer(m_Scene.get(), m_PhysicsScene.get());
            SceneSerializerContext ctx;
            ctx.CubeMesh = PrimitiveMesh::CreateCube();
            ctx.SphereMesh = PrimitiveMesh::CreateSphere(24, 32);
            ctx.CylinderMesh = PrimitiveMesh::CreateCylinder(32);
            ctx.ConeMesh = PrimitiveMesh::CreateCone(32);
            ctx.PlaneMesh = PrimitiveMesh::CreatePlane();
            ctx.ScriptBinder = [](Entity entity, const std::string& scriptName) {
                if (!scriptName.empty() && !ScriptRegistry::Has(scriptName)) throw std::runtime_error("Required project script is missing from this player: " + scriptName);
                if (!entity.HasComponent<ScriptStackComponent>()) {
                    entity.AddComponent<ScriptStackComponent>(scriptName);
                } else {
                    auto& stack = entity.GetComponent<ScriptStackComponent>();
                    if (auto* slot = stack.FindScript(scriptName)) {
                        slot->Bind(scriptName, false);
                    } else {
                        stack.AddScript(scriptName);
                    }
                }
            };
            serializer.SetContext(ctx);
            if (serializer.Deserialize(startScenePath)) {
                sceneLoaded = true;

                Application::Get().GetWindow().SetTitle("Axle Game - " + PathToUtf8(startScenePath.filename().stem()));
                AXLE_INFO("Runtime: Successfully loaded startup scene '{0}'", PathToUtf8(startScenePath));
            }
        }

        if (!sceneLoaded && !startScenePath.empty())
            throw std::runtime_error("Configured Runtime startup scene could not be loaded: " + PathToUtf8(startScenePath));
        if (!sceneLoaded) {
            AXLE_INFO("Runtime: No authored startup scene loaded; keeping an empty scene.");
            Application::Get().GetWindow().SetTitle("Axle Game - Standalone Player");
        }

        // Step E: Start simulation runtime
        std::vector<std::string> extensionErrors;
        if (!m_Scene->ExtensionsReady(extensionErrors))
            throw std::runtime_error(extensionErrors.empty()?"Required plugin data is unavailable in this player":extensionErrors.front());
        m_Scene->SetRuntimeControl(SceneRuntimeControl{
            [this](bool paused) {
                m_IsPaused = paused;
                m_SimulationDriver.SetPaused(paused);
                if (paused) Input::SetCursorMode(CursorMode::Normal);
            },
            [this]() { return m_IsPaused; },
            []() { Application::Get().Close(); }
        });
        m_SimulationDriver.Reset();
        m_SimulationDriver.Resume();
        if (m_PhysicsScene) {
            if (auto proj = Project::GetActive()) {
                LayerCollisionMatrix matrix;
                matrix.Rows = proj->GetConfig().LayerCollisionMatrix;
                m_PhysicsScene->SetLayerCollisionMatrix(matrix);
                const auto& cfg = proj->GetConfig();
                if (!cfg.InputActions.empty() || !cfg.InputAxes.empty()) {
                    auto& actionMap = Input::GetActionMap();
                    actionMap.Clear();
                    for (const auto& a : cfg.InputActions) {
                        InputActionDefinition def;
                        def.Name = a.Name;
                        for (const auto& b : a.Bindings) {
                            def.Bindings.push_back(InputActionBinding{ static_cast<InputBindingDevice>(b.Device), b.Code });
                        }
                        actionMap.RegisterAction(std::move(def));
                    }
                    for (const auto& ax : cfg.InputAxes) {
                        InputAxisDefinition def;
                        def.Name = ax.Name;
                        def.Deadzone = ax.Deadzone;
                        for (const auto& b : ax.Bindings) {
                            def.Bindings.push_back(InputAxisBinding{
                                static_cast<InputBindingDevice>(b.Device),
                                b.PositiveCode, b.NegativeCode, { b.ScaleX, b.ScaleY }, b.Scale
                            });
                        }
                        actionMap.RegisterAxis(std::move(def));
                    }
                } else {
                    Input::GetActionMap().LoadDefaultBindings();
                }
            }
        }
        m_Scene->OnRuntimeStart(m_PhysicsScene.get());
        if (!m_Scene->IsRuntimeActive()) throw std::runtime_error("Runtime simulation startup failed");
        AXLE_INFO("Runtime: Simulation lifecycle started successfully.");
    }

    void RuntimeLayer::OnUpdate(Timestep ts) {
        if (m_Composition) m_Composition->Drain();
        // 0. Update Audio Subsystem
        AudioEngine::Update();

        // 1. Hotkey Controls
        if (Input::IsKeyPressed(KeyCode::F11)) {
            if (!m_F11KeyWasPressed) {
                auto& win = Application::Get().GetWindow();
                if (win.IsMaximized()) {
                    win.Restore();
                } else {
                    win.Maximize();
                }
                m_F11KeyWasPressed = true;
            }
        } else {
            m_F11KeyWasPressed = false;
        }

        if (Input::IsKeyPressed(KeyCode::Escape)) {
            if (!m_EscapeKeyWasPressed) {
                m_IsPaused = !m_IsPaused;
                m_SimulationDriver.SetPaused(m_IsPaused);
                AXLE_INFO("Runtime: Simulation {0}", m_IsPaused ? "PAUSED" : "RESUMED");
                if (m_IsPaused) {
                    Input::SetCursorMode(CursorMode::Normal);
                }
                m_EscapeKeyWasPressed = true;
            }
        } else {
            m_EscapeKeyWasPressed = false;
        }

        // 2. Shared Simulation Driver Execution (EJ-14)
        m_SimulationDriver.SetPaused(m_IsPaused);
        if (m_Scene) {
            m_SimulationDriver.AdvanceFrame(ts.GetSeconds(), *m_Scene, m_PhysicsScene.get());
        }

        // 3. Resolve Primary Game Camera
        PerspectiveCamera activeCamera = m_Camera;
        entt::entity viewCamera = entt::null;
        if (m_Scene) {
            Entity camEntity = m_Scene->GetPrimaryCameraEntity();
            if (camEntity && camEntity.HasComponent<CameraComponent>()) {
                viewCamera = static_cast<entt::entity>(camEntity);
                const auto& camComp = camEntity.GetComponent<CameraComponent>();
                glm::mat4 worldMat = m_Scene->GetWorldTransform((entt::entity)camEntity);
                const float aspect = (m_WindowHeight > 0) ? (static_cast<float>(m_WindowWidth) / static_cast<float>(m_WindowHeight)) : (16.0f / 9.0f);
                activeCamera.SetProjection(camComp.FOV, aspect, camComp.NearClip, camComp.FarClip);
                activeCamera.SetWorldTransform(worldMat);
            }
        }

        // 4. Render Scene via unified RenderService
        if (m_Scene) {
            const auto authoredFog = ExtractVolumetricFog(*m_Scene);
            const auto authoredDDGI = ExtractDDGIProbeGrid(*m_Scene);
            const auto activeProject = m_PreparedProject ? m_PreparedProject : Project::GetActive();
            const ProjectRenderSettings projectRender = activeProject
                ? activeProject->GetConfig().RenderSettings
                : ProjectRenderSettings{};
            SceneRenderSettings settings;
            RenderSettingsSync::ApplyToSceneSettings(
                projectRender,
                settings,
                std::nullopt,
                authoredFog && authoredFog->Enabled,
                std::nullopt,
                authoredDDGI && authoredDDGI->Enabled,
                std::nullopt);
            settings.ShowPhysicsDebug = false;

            ViewRequest request;
            request.Kind = RenderViewKind::Main;
            request.Width = m_WindowWidth;
            request.Height = m_WindowHeight;
            request.Camera = activeCamera;
            request.Settings = settings;
            request.PhysicsScene = m_PhysicsScene.get();
            request.GLTargetFBO = nullptr;
            request.Name = "RuntimeGameView";
            request.CameraCut = viewCamera != m_LastViewCamera;
            request.TransformsCurrent = true;
            request.DeltaTime = ts.GetSeconds();

            const auto result = RenderService::Get().RenderView(*m_Scene, request);
            if (!result.Success) throw std::runtime_error("Runtime view failed: " + result.ErrorMessage);
            m_LastViewCamera = viewCamera;
        }

        // 5. Render In-Game UI & HUD via Hardware Canvas2D (Zero-ImGui Shipping Runtime)
        RenderUI();
    }

    void RuntimeLayer::RenderUI() {
        if (!m_Scene) return;

        auto& uiCtx = m_Scene->GetUIDataContext();

        const glm::vec2 viewportSize(static_cast<float>(m_WindowWidth), static_cast<float>(m_WindowHeight));
        if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f) return;

        // Process mouse input for interactive UI
        auto [mx, my] = Input::GetMousePosition();
        bool isDown = Input::IsMouseButtonPressed(MouseCode::Button0);
        bool isClicked = isDown && !m_PrevMouseDown;
        m_PrevMouseDown = isDown;

        // Collect and sort canvas components
        auto canvasView = m_Scene->GetRegistry().view<UICanvasComponent>();
        struct CanvasItem {
            int32_t SortOrder;
            UICanvasComponent* Comp;
            entt::entity EntityHandle;
        };
        std::vector<CanvasItem> sortedCanvases;
        for (auto ent : canvasView) {
            if (!Axle::IsEntityVisible(m_Scene->GetRegistry(), ent, true)) continue;
            auto& comp = canvasView.get<UICanvasComponent>(ent);
            if (comp.Visible && (comp.Document || !comp.AssetPath.empty())) {
                sortedCanvases.push_back({ comp.SortOrder, &comp, ent });
            }
        }
        std::sort(sortedCanvases.begin(), sortedCanvases.end(), [](const CanvasItem& a, const CanvasItem& b) {
            return a.SortOrder < b.SortOrder;
        });

        // Reverse iterate for hit testing (topmost first, active in both paused & unpaused gameplay)
        bool uiConsumedInput = false;
        for (auto it = sortedCanvases.rbegin(); it != sortedCanvases.rend(); ++it) {
            auto* comp = it->Comp;
            if (comp->Document) {
                if (comp->Document->ProcessInput(glm::vec2(mx, my) / comp->Document->GetComputedDPIScale(), isDown, isClicked, uiCtx)) {
                    uiConsumedInput = true;
                    break;
                }
            }
        }
        Input::SetGameplayInputBlocked(uiConsumedInput);

        m_Canvas.BeginCanvas(viewportSize);

        for (auto& item : sortedCanvases) {
            auto* comp = item.Comp;
            if (!comp->Document && !comp->AssetPath.empty()) {
                comp->Document = std::make_shared<UIDocument>();
                comp->Document->LoadFromFile(comp->AssetPath);
            } else if (comp->Document && !comp->AssetPath.empty()) {
                comp->Document->CheckAndHotReload();
            }
            if (!comp->Document) continue;

            Axle::Entity canvasEntity{ item.EntityHandle, m_Scene.get() };
            Axle::Entity targetEntity = comp->GetDataSourceEntity(m_Scene.get(), canvasEntity);

            Axle::UIDataContext scopedCtx(&uiCtx);
            if (targetEntity) {
                if (targetEntity.HasComponent<Axle::ScriptStackComponent>()) {
                    auto& stack = targetEntity.GetComponent<Axle::ScriptStackComponent>();
                    for (auto& slot : stack.Slots) {
                        if (!slot.Enabled) continue;
                        if (slot.FloatFields.empty() && slot.IntFields.empty() && !slot.ScriptName.empty()) {
                            slot.Bind(slot.ScriptName, false);
                        }
                        slot.SyncFieldsFromInstance();
                        for (const auto& [name, val] : slot.FloatFields) scopedCtx.SetFloat(name, val);
                        for (const auto& [name, val] : slot.IntFields) scopedCtx.SetInt(name, val);
                        for (const auto& [name, val] : slot.BoolFields) scopedCtx.SetBool(name, val);
                        for (const auto& [name, val] : slot.StringFields) scopedCtx.SetString(name, val);
                    }
                }
            }

            comp->Document->EvaluateBindings(scopedCtx);
            comp->Document->UpdateLayout(viewportSize);
            m_Canvas.SetDPIScale(comp->Document->GetComputedDPIScale());
            comp->Document->Render(m_Canvas);
        }

        m_Canvas.EndCanvas();
        auto* target = RHI::RHIDevice::Get().IsNativeReady() ? RenderService::Get().GetDefaultMainColorTarget() : nullptr;
        if (!m_Canvas.Submit(target)) throw std::runtime_error("Runtime Canvas submission failed");
    }

    void RuntimeLayer::OnWindowResize(u32 width, u32 height) {
        if (width == 0 || height == 0) return;
        m_WindowWidth = width;
        m_WindowHeight = height;

        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        m_Camera.SetProjection(45.0f, aspect, 0.1f, 1000.0f);
    }

    void RuntimeLayer::OnDetach() {
        JobSystem::WaitForAll();
        AXLE_INFO("RuntimeLayer detached - Shutting down Game Player");
        Input::SetCursorMode(CursorMode::Normal);
        m_SimulationDriver.Reset();
        m_Canvas.Shutdown();
        RenderService::Get().Shutdown();
        if (m_Scene) {
            m_Scene->ClearRuntimeControl();
            m_Scene->OnRuntimeStop(m_PhysicsScene.get());
        }
        m_Scene.reset();
        m_Composition.reset();
        m_PhysicsScene.reset();
        ScriptHotReloadManager::Get().Shutdown();
        AudioEngine::Shutdown();
    }

}

namespace Axle {
void RuntimeLayer::VerifySimulationContract() {
    struct Probe final : Axle::ScriptableEntity {
        int Frames = 0, Ticks = 0, Late = 0, Held = 0;
        void OnUpdate(Axle::Timestep) override { ++Frames; }
        void OnFixedUpdate(Axle::Timestep) override {
            ++Ticks;
            const bool held = Axle::Input::IsKeyPressed(Axle::KeyCode::W);
            Held += held;
            auto& body = GetComponent<Axle::RigidBody3D>();
            GetEntity().GetScene()->GetPhysicsScene()->SetLinearVelocity(body.RuntimeBodyID, glm::vec3(held ? 2.0f : 0.0f, 0, 0));
        }
        void OnLateUpdate(Axle::Timestep) override { ++Late; }
    };
    const auto require = [](bool condition) { if (!condition) throw std::runtime_error("Product simulation contract failed"); };
    const auto* previousInput = Axle::Input::GetInputContext();
    Axle::InputContext hardware = *previousInput;
    struct RestoreInput {
        const Axle::InputContext* Previous;
        ~RestoreInput() { Axle::Input::SetInputContext(Previous); Axle::ScriptHotReloadManager::Get().SyncInputContext(); }
    } restoreInput{previousInput};
    hardware.IsKeyPressedFn = [](Axle::KeyCode key) { return key == Axle::KeyCode::W; };
    hardware.IsMouseButtonPressedFn = [](Axle::MouseCode) { return false; };
    Axle::Input::SetInputContext(&hardware);
    for (int rate : {30, 60, 144}) {
        m_Scene->OnRuntimeStop(m_PhysicsScene.get());
        m_Scene->Clear();
        m_PhysicsScene = std::make_unique<PhysicsScene>();
        m_Scene = std::make_shared<Scene>();
        auto actor = m_Scene->CreateEntity("SimulationAcceptance");
        actor.GetComponent<TransformComponent>().Translation.y = 20.0f;
        actor.AddComponent<CollisionShape3D>();
        actor.AddComponent<RigidBody3D>().GravityFactor = 0.0f;
        actor.AddComponent<ScriptStackComponent>().AddScript<Probe>();
        m_Scene->OnRuntimeStart(m_PhysicsScene.get());
        m_SimulationDriver.Reset();
        m_IsPaused = false;
        auto* instance = actor.GetComponent<ScriptStackComponent>().GetScript<Probe>();
        require(instance != nullptr);
        for (int frame = 0; frame < rate; ++frame) OnUpdate(1.0f / rate);
        const float x = actor.GetWorldTransform()[3].x;
        require(m_SimulationDriver.GetClock().GetDiagnostics().TotalTicksExecuted == 60);
        require(instance->Ticks == 60 && instance->Held == 60 && instance->Frames == rate && instance->Late == rate);
        require(std::abs(x - 2.0f) < 0.01f);
        m_IsPaused = true;
        OnUpdate(1.0f);
        require(instance->Ticks == 60);
        m_SimulationDriver.RequestSingleStep();
        OnUpdate(0.0f);
        require(instance->Ticks == 61 && m_IsPaused);
        m_IsPaused = false;
        m_SimulationDriver.SetSpeed(0.0f);
        const auto framesBeforeZero = instance->Frames;
        OnUpdate(1.0f);
        require(instance->Ticks == 61 && instance->Frames == framesBeforeZero);
        m_SimulationDriver.SetSpeed(1.0f);
        AXLE_INFO("PRODUCT_SIM_PASS Runtime rate={0} ticks=60 held=60 x={1}", rate, x);
    }
    m_Scene->Clear();
    Axle::Input::SetInputContext(previousInput);
}
}
