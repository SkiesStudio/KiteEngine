#include <Kite/AssetManager.hpp>
#include "RuntimeLayer.hpp"
#include "RuntimeRenderContext.hpp"
#include <Kite/ProjectRenderSettingsSync.hpp>
#include <Kite/Application.hpp>
#include <Kite/Package.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/WorldStream.hpp>
#include <Kite/SceneViewDispatcher.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/Path.hpp>
#include <stdexcept>
#include <Kite/AudioEngine.hpp>
#include <Kite/ApplicationUI.hpp>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace {
    uint32_t RuntimeCrc32(const uint8_t* data, size_t size) {
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = 0; i < size; ++i) {
            crc ^= data[i];
            for (int b = 0; b < 8; ++b)
                crc = (crc & 1u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
        }
        return crc ^ 0xFFFFFFFFu;
    }

    uint32_t RuntimeAdler32(const uint8_t* data, size_t size) {
        uint32_t s1 = 1u, s2 = 0u;
        for (size_t i = 0; i < size; ++i) {
            s1 = (s1 + data[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        return (s2 << 16u) | s1;
    }

    void RuntimeAppendBE32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void RuntimeAppendPngChunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* payload, size_t size) {
        RuntimeAppendBE32(out, static_cast<uint32_t>(size));
        const size_t typeOffset = out.size();
        out.insert(out.end(), tag, tag + 4);
        if (size) out.insert(out.end(), payload, payload + size);
        const uint32_t crc = RuntimeCrc32(out.data() + typeOffset, 4 + size);
        RuntimeAppendBE32(out, crc);
    }

    bool WriteRuntimePngRGBA8(const std::filesystem::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba8) {
        if (!width || !height || rgba8.size() < size_t(width) * height * 4u) return false;
        std::error_code ec;
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);
        const size_t stride = size_t(width) * 4u;
        const size_t rawSize = size_t(height) * (1u + stride);
        std::vector<uint8_t> raw(rawSize);
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* dst = raw.data() + size_t(y) * (1u + stride);
            dst[0] = 0;
            std::memcpy(dst + 1, rgba8.data() + size_t(y) * stride, stride);
        }
        std::vector<uint8_t> zlib;
        zlib.reserve(rawSize + (rawSize / 65535u + 1u) * 5u + 6u);
        zlib.push_back(0x78u); zlib.push_back(0x01u);
        size_t offset = 0;
        while (offset < rawSize) {
            const size_t block = (std::min<size_t>)(65535u, rawSize - offset);
            const bool last = (offset + block == rawSize);
            zlib.push_back(last ? 0x01u : 0x00u);
            zlib.push_back(static_cast<uint8_t>(block & 0xFFu));
            zlib.push_back(static_cast<uint8_t>((block >> 8u) & 0xFFu));
            const uint16_t nlen = static_cast<uint16_t>(~static_cast<uint16_t>(block));
            zlib.push_back(static_cast<uint8_t>(nlen & 0xFFu));
            zlib.push_back(static_cast<uint8_t>((nlen >> 8u) & 0xFFu));
            zlib.insert(zlib.end(), raw.data() + offset, raw.data() + offset + block);
            offset += block;
        }
        RuntimeAppendBE32(zlib, RuntimeAdler32(raw.data(), raw.size()));
        std::vector<uint8_t> png{ 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
        std::vector<uint8_t> ihdr;
        RuntimeAppendBE32(ihdr, width); RuntimeAppendBE32(ihdr, height);
        ihdr.push_back(8u); ihdr.push_back(6u); ihdr.push_back(0u); ihdr.push_back(0u); ihdr.push_back(0u);
        RuntimeAppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
        RuntimeAppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
        RuntimeAppendPngChunk(png, "IEND", nullptr, 0);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) return false;
        file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        file.close();
        return file.good();
    }
} // namespace

namespace Kite {

    RuntimeLayer::RuntimeLayer(const std::filesystem::path& projectPath, std::shared_ptr<Project> preparedProject)
        : Layer("RuntimeLayer"), m_ProjectPath(projectPath), m_PreparedProject(std::move(preparedProject)), m_Camera(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f) {
    }

    void RuntimeLayer::OnAttach() {
        KITE_INFO("RuntimeLayer attached - Initializing Kite Standalone Game Player (Zero-ImGui Shipping Runtime)");

        // Initialize Audio Subsystem
        AudioEngine::Init();

        auto& window = Application::Get().GetWindow();
        m_WindowWidth = window.GetWidth();
        m_WindowHeight = window.GetHeight();

        // 1. Sync GLFW input context and initialize gameplay scripts module
        ScriptHotReloadManager::Get().SyncInputContext(static_cast<GLFWwindow*>(window.GetNativeWindow()));
#if !defined(KITE_STATIC_RUNTIME)
        ScriptHotReloadManager::Get().Initialize("KiteScripts.dll");
#endif
        InitializeCompiledScripts();
        m_Composition = std::make_unique<RuntimeComposition>();

        // 2. Initialize Hardware 2D Canvas for In-Game UI & HUD
        m_Canvas.Init();

        // 3. Initialize Physics Scene
        m_PhysicsScene = std::make_unique<PhysicsScene>();

        // 4. Initialize unified RenderService (async RenderWorker initializes its own on worker thread)
        auto* rc = dynamic_cast<RuntimeRenderContext*>(Application::Get().GetRenderContext());
        if (!rc || !rc->IsAsyncWorkerActive()) {
            if (!RenderService::Get().Init()) throw std::runtime_error("Runtime render service initialization failed");
        }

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
            if (FileSystem::Exists("Sandbox.kiteproj")) {
                projPath = "Sandbox.kiteproj";
            } else if (FileSystem::Exists("Project.kiteproj")) {
                projPath = "Project.kiteproj";
            } else {
                auto resolved = FileSystem::ResolveAssetPath("Sandbox.kiteproj");
                if (FileSystem::Exists(resolved)) projPath = resolved;
            }
        }

        std::shared_ptr<Project> project = m_PreparedProject;
        if (project) Project::SetActive(project);
        else if (!projPath.empty() && FileSystem::Exists(projPath)) {
            project = Project::Load(projPath);
            if (project) {
                KITE_INFO("Runtime: Loaded project from '{0}'", PathToUtf8(projPath));
            }
        }

        AssetManager::Init(FileSystem::GetAssetDirectory());

        {
            const auto activeProj = Project::GetActive();
            const ProjectPhysicsSettings ps = activeProj
                ? activeProj->GetConfig().PhysicsSettings
                : ProjectPhysicsSettings{};
            PhysicsSettings physSettings;
            physSettings.MaxBodies = ps.MaxBodies;
            physSettings.MaxBodyPairs = ps.MaxBodyPairs;
            physSettings.MaxContactConstraints = ps.MaxContactConstraints;
            physSettings.TempAllocatorSizeMB = ps.TempAllocatorSizeMB;
            physSettings.Gravity = ps.Gravity;
            physSettings.DefaultCollisionSteps = ps.CollisionSteps;
            physSettings.NumVelocitySteps = ps.NumVelocitySteps;
            physSettings.NumPositionSteps = ps.NumPositionSteps;
            physSettings.BounceVelocityThreshold = ps.BounceVelocityThreshold;
            physSettings.PenetrationSlop = ps.PenetrationSlop;
            physSettings.AllowSleepingByDefault = ps.AllowSleepingByDefault;
            physSettings.DeterministicSimulation = ps.DeterministicSimulation;
            m_PhysicsScene = std::make_unique<PhysicsScene>(physSettings);
            if (activeProj) {
                LayerCollisionMatrix matrix;
                matrix.Rows = activeProj->GetConfig().LayerCollisionMatrix;
                m_PhysicsScene->SetLayerCollisionMatrix(matrix);
            }
            m_SimulationDriver.GetClock().SetFixedTimestep(ps.FixedTimestep);
            m_SimulationDriver.GetClock().SetMaxFixedSubsteps(ps.MaxFixedSubsteps);
        }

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

                Application::Get().GetWindow().SetTitle("Kite Game - " + PathToUtf8(startScenePath.filename().stem()));
                KITE_INFO("Runtime: Successfully loaded startup scene '{0}'", PathToUtf8(startScenePath));
            }
        }

        if (!sceneLoaded && !startScenePath.empty())
            throw std::runtime_error("Configured Runtime startup scene could not be loaded: " + PathToUtf8(startScenePath));
        if (!sceneLoaded) {
            KITE_INFO("Runtime: No authored startup scene loaded; keeping an empty scene.");
            Application::Get().GetWindow().SetTitle("Kite Game - Standalone Player");
        }

        // Strip EditorOnly subtrees before runtime systems & physics start (mirrors cooked pak stripping).
        PruneEditorOnlyEntitiesBeforeRuntimeStart();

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
        if (auto activeProj = Project::GetActive()) {
            const auto& ps = activeProj->GetConfig().PhysicsSettings;
            m_SimulationDriver.GetClock().SetFixedTimestep(ps.FixedTimestep);
            m_SimulationDriver.GetClock().SetMaxFixedSubsteps(ps.MaxFixedSubsteps);
        }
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
        if (FileSystem::IsStrictPackageMode()) {
            std::string error;
            if (!WorldStream::Mount(*m_Scene, error)) throw std::runtime_error(error);
        }
        m_Scene->OnRuntimeStart(m_PhysicsScene.get());
        if (!m_Scene->IsRuntimeActive()) throw std::runtime_error("Runtime simulation startup failed");
        if (m_VerifyUISequence) {
            auto& uiCtx = m_Scene->GetUIDataContext();
            if (!uiCtx.Has("Hud.Status")) uiCtx.SetString("Hud.Status", "STANDBY");
            uiCtx.SetInt("Hud.ActionCount", static_cast<int32_t>(m_VerifyUIActionCount));
            uiCtx.RegisterAction("RuntimeVerify.Primary", [this]() {
                ++m_VerifyUIActionCount;
                if (m_Scene) {
                    m_Scene->GetUIDataContext().SetString("Hud.Status", "ACTION_PRIMARY");
                    m_Scene->GetUIDataContext().SetInt("Hud.ActionCount", static_cast<int32_t>(m_VerifyUIActionCount));
                }
                KITE_INFO("RUNTIME_UI_ACTION_EXECUTED action=RuntimeVerify.Primary count={0}", m_VerifyUIActionCount);
            });
            uiCtx.RegisterAction("RuntimeVerify.Secondary", [this]() {
                ++m_VerifyUIActionCount;
                if (m_Scene) {
                    m_Scene->GetUIDataContext().SetString("Hud.Status", "ACTION_SECONDARY");
                    m_Scene->GetUIDataContext().SetInt("Hud.ActionCount", static_cast<int32_t>(m_VerifyUIActionCount));
                }
                KITE_INFO("RUNTIME_UI_ACTION_EXECUTED action=RuntimeVerify.Secondary count={0}", m_VerifyUIActionCount);
            });
        }
        if (!m_TraceOutputPath.empty()) {
            RecordInitialSceneTrace();
        }
        KITE_INFO("Runtime: Simulation lifecycle started successfully.");
    }

    void RuntimeLayer::PruneEditorOnlyEntitiesBeforeRuntimeStart() {
        m_LoadedEditorOnlyCount = 0;
        m_RuntimeEditorOnlyCount = 0;
        if (!m_Scene) return;
        auto& reg = m_Scene->GetRegistry();
        std::unordered_set<uint64_t> prunedUUIDs;
        for (auto ent : reg.view<IDComponent, EntityStateComponent>()) {
            if (reg.get<EntityStateComponent>(ent).EditorOnly) {
                ++m_LoadedEditorOnlyCount;
                prunedUUIDs.insert(static_cast<uint64_t>(reg.get<IDComponent>(ent).ID));
            }
        }
        if (prunedUUIDs.empty()) return;

        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (auto ent : reg.view<IDComponent, HierarchyComponent>()) {
                const uint64_t selfId = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
                const entt::entity parentEnt = reg.get<HierarchyComponent>(ent).Parent;
                if (parentEnt != entt::null && reg.valid(parentEnt) && reg.all_of<IDComponent>(parentEnt)) {
                    const uint64_t parentId = static_cast<uint64_t>(reg.get<IDComponent>(parentEnt).ID);
                    if (prunedUUIDs.contains(parentId) && prunedUUIDs.insert(selfId).second) {
                        expanded = true;
                    }
                }
            }
        }

        std::vector<Entity> toDestroy;
        for (auto ent : reg.view<IDComponent>()) {
            const uint64_t id = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
            if (prunedUUIDs.contains(id)) {
                toDestroy.emplace_back(ent, m_Scene.get());
            }
        }
        for (Entity e : toDestroy) {
            if (e && reg.valid(static_cast<entt::entity>(e))) m_Scene->DestroyEntity(e, m_PhysicsScene.get());
        }
        m_Scene->UpdateWorldTransforms();
        for (auto ent : reg.view<EntityStateComponent>()) {
            if (reg.get<EntityStateComponent>(ent).EditorOnly) {
                ++m_RuntimeEditorOnlyCount;
            }
        }
        KITE_INFO("Runtime: Pruned {0} EditorOnly subtree entity(ies) before startup (remaining={1})",
                  toDestroy.size(), m_RuntimeEditorOnlyCount);
    }

    namespace {
        std::string FormatTraceFloat(float v) {
            if (std::abs(v) < 0.0005f) v = 0.0f;
            std::ostringstream ss;
            ss << std::fixed << std::setprecision(3) << v;
            return ss.str();
        }
    }

    void RuntimeLayer::RecordInitialSceneTrace() {
        m_TraceLines.clear();
        m_TraceLines.push_back(std::string("mode=") + (FileSystem::HasMountedPackage() ? "packaged" : "loose"));
        m_TraceLines.push_back(std::string("strict_package_mode=") + (FileSystem::IsStrictPackageMode() ? "1" : "0"));
        m_TraceLines.push_back("loaded_editor_only=" + std::to_string(m_LoadedEditorOnlyCount));
        m_TraceLines.push_back("runtime_editor_only=" + std::to_string(m_RuntimeEditorOnlyCount));

        if (!m_Scene) return;
        const auto& reg = m_Scene->GetRegistry();
        struct Row {
            uint64_t UUID = 0;
            std::string Line;
        };
        std::vector<Row> rows;
        for (auto ent : reg.view<IDComponent, TagComponent, TransformComponent>()) {
            const uint64_t id = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
            const auto& tag = reg.get<TagComponent>(ent).Tag;
            const auto& xf = reg.get<TransformComponent>(ent);
            std::ostringstream ss;
            ss << "entity uuid=" << id
               << " tag=" << tag
               << " pos=" << FormatTraceFloat(xf.Translation.x) << ","
                          << FormatTraceFloat(xf.Translation.y) << ","
                          << FormatTraceFloat(xf.Translation.z)
               << " prefab=" << (reg.all_of<PrefabInstanceComponent>(ent) ? 1 : 0)
               << " skel=" << (reg.all_of<SkeletalMeshComponent>(ent) ? 1 : 0)
               << " anim=" << (reg.all_of<AnimatorComponent>(ent) ? 1 : 0)
               << " vfx=" << (reg.all_of<VFXComponent>(ent) ? 1 : 0)
               << " ui=" << (reg.all_of<UICanvasComponent>(ent) ? 1 : 0);
            rows.push_back({ id, ss.str() });
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.UUID < b.UUID; });
        m_TraceLines.push_back("entity_count=" + std::to_string(rows.size()));
        for (auto& r : rows) {
            m_TraceLines.push_back(std::move(r.Line));
        }
    }

    void RuntimeLayer::RecordFrameTrace() {
        if (!m_Scene) return;
        const auto& reg = m_Scene->GetRegistry();
        {
            std::ostringstream ss;
            ss << "frame=" << m_RenderFrameCount
               << " ticks=" << m_SimulationDriver.GetClock().GetDiagnostics().TotalTicksExecuted
               << " ui_ptr=" << m_PointerActionsTriggered
               << " ui_kbd=" << m_KeyboardActionsTriggered
               << " ui_verified=" << (m_UISequenceVerified ? 1 : 0)
               << " ui_actions=" << m_VerifyUIActionCount;
            m_TraceLines.push_back(ss.str());
        }

        struct TraceRow {
            uint64_t UUID = 0;
            std::string Line;
        };
        std::vector<TraceRow> animRows;
        for (auto ent : reg.view<IDComponent, TagComponent, AnimatorComponent>()) {
            const uint64_t id = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
            const auto& tag = reg.get<TagComponent>(ent).Tag;
            const auto& anim = reg.get<AnimatorComponent>(ent);
            const float bone1Y = (anim.CurrTickPose.Transforms.size() > 1)
                ? anim.CurrTickPose.Transforms[1].Translation.y
                : 0.0f;
            std::ostringstream ss;
            ss << "anim uuid=" << id
               << " tag=" << tag
               << " tick=" << anim.CurrTickIndex
               << " bones=" << anim.ActiveBoneCount
               << " bone1_y=" << FormatTraceFloat(bone1Y);
            animRows.push_back({ id, ss.str() });
        }
        std::sort(animRows.begin(), animRows.end(), [](const TraceRow& a, const TraceRow& b) { return a.UUID < b.UUID; });
        for (auto& r : animRows) m_TraceLines.push_back(std::move(r.Line));

        std::vector<TraceRow> vfxRows;
        const auto& vfxSys = m_Scene->GetVFXSystem();
        for (auto ent : reg.view<IDComponent, TagComponent, VFXComponent>()) {
            const uint64_t id = static_cast<uint64_t>(reg.get<IDComponent>(ent).ID);
            const auto& tag = reg.get<TagComponent>(ent).Tag;
            const auto& vfx = reg.get<VFXComponent>(ent);
            const auto* inst = vfxSys.GetInstance(vfx.RuntimeHandle);
            const size_t emitters = inst ? inst->Emitters.size() : 0;
            const uint32_t alive = vfxSys.GetActiveParticleCount(vfx.RuntimeHandle);
            std::ostringstream ss;
            ss << "vfx uuid=" << id
               << " tag=" << tag
               << " playing=" << ((inst && inst->Playing) ? 1 : 0)
               << " emitters=" << emitters
               << " alive=" << alive;
            vfxRows.push_back({ id, ss.str() });
        }
        std::sort(vfxRows.begin(), vfxRows.end(), [](const TraceRow& a, const TraceRow& b) { return a.UUID < b.UUID; });
        for (auto& r : vfxRows) m_TraceLines.push_back(std::move(r.Line));
    }

    void RuntimeLayer::FlushTraceFile() {
        if (m_TraceOutputPath.empty()) return;
        std::ostringstream out;
        for (const auto& line : m_TraceLines) {
            out << line << '\n';
        }
        FileSystem::WriteTextFileAtomically(m_TraceOutputPath, out.str());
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

        // 2. Shared Simulation Driver Execution (EJ-14) & CameraDirector dispatch
        const float aspect = (m_WindowHeight > 0)
            ? (static_cast<float>(m_WindowWidth) / static_cast<float>(m_WindowHeight))
            : (16.0f / 9.0f);
        m_Camera.SetProjection(45.0f, aspect, 0.1f, 1000.0f);

        m_SimulationDriver.SetPaused(m_IsPaused);
        const float stepDt = (m_FixedStepDelta > 0.0f) ? m_FixedStepDelta : ts.GetSeconds();
        if (m_Scene) {
            m_Scene->GetCameraDirector().SetDefaultViewportAspect(aspect);
            m_SimulationDriver.AdvanceFrame(stepDt, *m_Scene, m_PhysicsScene.get());
        }

        // 3. Stage RenderWorkerFrame via CameraDirector (pipelined async worker or --sync-render)
        auto* rc = dynamic_cast<RuntimeRenderContext*>(Application::Get().GetRenderContext());
        m_PendingWorkerFrame.reset();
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

            auto& director = m_Scene->GetCameraDirector();
            const bool hasDirectorCam = director.HasActiveCamera();
            const float deltaTime = (m_FixedStepDelta > 0.0f) ? m_FixedStepDelta : ts.GetSeconds();
            const bool forceCut = (hasDirectorCam != m_HadDirectorCamera);
            const bool directorCut = director.ConsumeCameraCut();
            const uint64_t profilerFrameIdx = Application::Get().GetProfilerFrameIndex();

            if (rc) {
                RenderWorkerFrame frame{};
                (void)rc->AcquireRecycledWorld(frame.World);

                const PerspectiveCamera mainCam = hasDirectorCam ? director.GetBlendedCamera() : m_Camera;
                SceneExtractionOptions extractOpts{};
                extractOpts.CameraOverride = &mainCam;
                extractOpts.Settings = &settings;
                extractOpts.SharedCameraSnapshot = !director.GetTargetTextureViews().empty() ||
                    !director.GetViewportOverlayViews().empty();
                extractOpts.UpdateTransforms = false;
                extractOpts.FallbackAspectRatio = aspect;
                extractOpts.CullingMask = hasDirectorCam ? director.GetMainCullingMask() : 0xFFFFFFFFu;
                extractOpts.IsGameplayViewOverride = true;
                ExtractRenderWorldInto(*m_Scene, frame.World, extractOpts);

                const auto& targetTextureViews = director.GetTargetTextureViews();
                if (!targetTextureViews.empty()) {
                    for (const auto& rtView : targetTextureViews) {
                        RenderWorkerAuxView aux{};
                        aux.Request.Kind = RenderViewKind::SecondaryCamera;
                        aux.Request.Width = rtView.TargetTextureWidth;
                        aux.Request.Height = rtView.TargetTextureHeight;
                        aux.Request.Camera = rtView.Camera;
                        aux.Request.Settings = settings;
                        aux.Request.Settings.ShowPhysicsDebug = false;
                        aux.Request.Settings.DebugDraw = ViewportDebugDrawSettings::Disabled();
                        if (rtView.OverridePostProcess) rtView.PostProcess.ApplyTo(aux.Request.Settings);
                        aux.Request.ViewportRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                        aux.Request.ClearMode = rtView.ClearMode;
                        aux.Request.CullingMask = rtView.CullingMask;
                        aux.Request.IsGameplayView = true;
                        aux.Request.ViewInstanceKey = static_cast<uint64_t>(rtView.CameraUUID) ^ 0x525443414D000000ull;
                        aux.Request.SkipTargetTextureId = rtView.TargetTextureId;
                        aux.Request.PhysicsScene = nullptr;
                        aux.Request.Name = "RenderTarget:" + rtView.TargetTextureId;
                        aux.Request.CameraCut = forceCut;
                        aux.Request.TransformsCurrent = true;
                        aux.Request.DeltaTime = deltaTime;
                        aux.TargetTextureId = rtView.TargetTextureId;
                        frame.PreMainViews.push_back(std::move(aux));
                    }
                }

                ViewRequest& mainReq = frame.Request;
                mainReq.Kind = RenderViewKind::Main;
                mainReq.Width = m_WindowWidth;
                mainReq.Height = m_WindowHeight;
                mainReq.Camera = mainCam;
                mainReq.Settings = settings;
                if (hasDirectorCam && director.HasMainPostProcessOverride()) {
                    director.GetMainPostProcessOverrides().ApplyTo(mainReq.Settings);
                }
                mainReq.ViewportRect = hasDirectorCam ? director.GetMainViewportRect() : glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                mainReq.ClearMode = hasDirectorCam ? director.GetMainClearMode() : ViewClearMode::ClearColorAndDepth;
                mainReq.CullingMask = hasDirectorCam ? director.GetMainCullingMask() : 0xFFFFFFFFu;
                mainReq.IsGameplayView = true;
                mainReq.ViewInstanceKey = 0;
                mainReq.PhysicsScene = nullptr;
                mainReq.Name = "MainView";
                mainReq.CameraCut = forceCut || (hasDirectorCam && directorCut);
                mainReq.TransformsCurrent = true;
                mainReq.DeltaTime = deltaTime;
                mainReq.ProfilerFrameIndex = profilerFrameIdx;
                frame.SkipMainView = (m_WindowWidth == 0 || m_WindowHeight == 0);

                if (hasDirectorCam) {
                    const auto& overlayViews = director.GetViewportOverlayViews();
                    for (const auto& ov : overlayViews) {
                        RenderWorkerAuxView aux{};
                        aux.Request.Kind = RenderViewKind::SecondaryCamera;
                        aux.Request.Width = m_WindowWidth;
                        aux.Request.Height = m_WindowHeight;
                        aux.Request.Camera = ov.Camera;
                        aux.Request.Settings = settings;
                        aux.Request.Settings.ShowPhysicsDebug = false;
                        aux.Request.Settings.DebugDraw = ViewportDebugDrawSettings::Disabled();
                        if (ov.OverridePostProcess) ov.PostProcess.ApplyTo(aux.Request.Settings);
                        aux.Request.ViewportRect = ov.ViewportRect;
                        aux.Request.ClearMode = ov.ClearMode;
                        aux.Request.CullingMask = ov.CullingMask;
                        aux.Request.IsGameplayView = true;
                        aux.Request.ViewInstanceKey = static_cast<uint64_t>(ov.CameraUUID) ^ 0x4F564C5900000000ull;
                        aux.Request.PhysicsScene = nullptr;
                        aux.Request.Name = "OverlayCamera";
                        aux.Request.CameraCut = forceCut;
                        aux.Request.TransformsCurrent = true;
                        aux.Request.DeltaTime = deltaTime;
                        frame.PostMainViews.push_back(std::move(aux));
                    }
                }

                m_PendingWorkerFrame = std::move(frame);
            } else {
                ViewDispatchParams dispatch;
                dispatch.Width = m_WindowWidth;
                dispatch.Height = m_WindowHeight;
                dispatch.BaseSettings = settings;
                dispatch.Physics = m_PhysicsScene.get();
                dispatch.IsGameplayView = true;
                dispatch.TransformsCurrent = true;
                dispatch.DeltaTime = deltaTime;
                dispatch.ProfilerFrameIndex = profilerFrameIdx;
                dispatch.MainCameraOverride = hasDirectorCam ? nullptr : &m_Camera;
                dispatch.ForceMainCameraCut = forceCut;

                const auto result = SceneViewDispatcher::SubmitViews(*m_Scene, dispatch);
                if (!result.Success) throw std::runtime_error("Runtime view failed: " + result.ErrorMessage);
            }

            if (m_PhysicsScene) {
                m_PhysicsScene->TickDebugDraws(stepDt);
            }
            m_HadDirectorCamera = hasDirectorCam;
        }

        // 5. Render In-Game UI & HUD via Hardware Canvas2D (Zero-ImGui Shipping Runtime)
        RenderUI();
        if (!m_TraceOutputPath.empty()) {
            RecordFrameTrace();
        }
    }

    void RuntimeLayer::RenderUI() {
        if (!m_Scene) return;
        ++m_RenderFrameCount;

        const glm::vec2 viewportSize(static_cast<float>(m_WindowWidth), static_cast<float>(m_WindowHeight));
        if (viewportSize.x <= 0.0f || viewportSize.y <= 0.0f) return;

        auto [mx, my] = Input::GetMousePosition();
        const bool isDown = Input::IsMouseButtonPressed(MouseCode::Button0);
        const bool isJustPressed = isDown && !m_PrevMouseDown;
        const bool isJustReleased = !isDown && m_PrevMouseDown;
        m_PrevMouseDown = isDown;

        const bool upNow = Input::IsKeyPressed(KeyCode::Up);
        const bool downNow = Input::IsKeyPressed(KeyCode::Down);
        const bool leftNow = Input::IsKeyPressed(KeyCode::Left);
        const bool rightNow = Input::IsKeyPressed(KeyCode::Right);
        const bool activateNow = Input::IsKeyPressed(KeyCode::Enter) || Input::IsKeyPressed(KeyCode::Space);

        SceneUIPointerState uiInput;
        uiInput.ViewportPos = { mx, my };
        uiInput.PointerInsideViewport = (mx >= 0.0f && mx < viewportSize.x && my >= 0.0f && my < viewportSize.y);
        uiInput.MouseDown = isDown;
        uiInput.MouseJustPressed = isJustPressed;
        uiInput.MouseJustReleased = isJustReleased;
        uiInput.WheelDeltaY = Input::GetMouseScrollY();
        uiInput.NavUp = upNow && !m_PrevNavUp;
        uiInput.NavDown = downNow && !m_PrevNavDown;
        uiInput.NavLeft = leftNow && !m_PrevNavLeft;
        uiInput.NavRight = rightNow && !m_PrevNavRight;
        uiInput.NavActivate = activateNow && !m_PrevNavActivate;

        m_PrevNavUp = upNow;
        m_PrevNavDown = downNow;
        m_PrevNavLeft = leftNow;
        m_PrevNavRight = rightNow;
        m_PrevNavActivate = activateNow;

        if (m_VerifyUISequence && m_RenderFrameCount == 2) {
            auto canvases = SceneUISystem::CollectSortedCanvases(*m_Scene, viewportSize, { 0.0f, 0.0f }, 1.0f, true, false);
            for (auto& entry : canvases) {
                if (!entry.Comp || !entry.Comp->Instance) continue;
                entry.Comp->Instance->UpdateLayout(entry.Mapping);
                const UINodeInstance* targetBtn = entry.Comp->Instance->FindNodeByID("btn_boost");
                if (!targetBtn) targetBtn = entry.Comp->Instance->FindNodeByID("btn_action");
                if (targetBtn) {
                    const glm::vec2 logicalCenter{
                        targetBtn->ComputedRect.X + targetBtn->ComputedRect.Width * 0.5f,
                        targetBtn->ComputedRect.Y + targetBtn->ComputedRect.Height * 0.5f
                    };
                    const glm::vec2 vpPos = entry.Mapping.LogicalToViewport(logicalCenter);
                    SceneUIPointerState pressState;
                    pressState.ViewportPos = vpPos;
                    pressState.PointerInsideViewport = true;
                    pressState.MouseDown = true;
                    pressState.MouseJustPressed = true;
                    SceneUISystem::ProcessInputAndQueueActions(*m_Scene, pressState, viewportSize, 1.0f, m_PendingUIActions, true, false);
                    SceneUIPointerState relState;
                    relState.ViewportPos = vpPos;
                    relState.PointerInsideViewport = true;
                    relState.MouseDown = false;
                    relState.MouseJustReleased = true;
                    SceneUISystem::ProcessInputAndQueueActions(*m_Scene, relState, viewportSize, 1.0f, m_PendingUIActions, true, false);
                    m_PointerActionsTriggered = SceneUISystem::DrainUIActions(*m_Scene, m_PendingUIActions);
                    break;
                }
            }
        } else if (m_VerifyUISequence && m_RenderFrameCount == 3) {
            SceneUIPointerState navDown;
            navDown.PointerInsideViewport = true;
            navDown.NavDown = true;
            SceneUISystem::ProcessInputAndQueueActions(*m_Scene, navDown, viewportSize, 1.0f, m_PendingUIActions, true, false);
            SceneUIPointerState navAct;
            navAct.PointerInsideViewport = true;
            navAct.NavActivate = true;
            SceneUISystem::ProcessInputAndQueueActions(*m_Scene, navAct, viewportSize, 1.0f, m_PendingUIActions, true, false);
            m_KeyboardActionsTriggered = SceneUISystem::DrainUIActions(*m_Scene, m_PendingUIActions);
            m_UISequenceVerified = (m_PointerActionsTriggered > 0 && m_KeyboardActionsTriggered > 0);
            if (m_UISequenceVerified) {
                KITE_INFO("[RUNTIME_UI_VERIFY] PASS pointer_actions={0} keyboard_actions={1}",
                          m_PointerActionsTriggered, m_KeyboardActionsTriggered);
            }
        }

        const auto uiResult = SceneUISystem::ProcessInputAndQueueActions(
            *m_Scene, uiInput, viewportSize, 1.0f, m_PendingUIActions, true, false);
        Input::SetGameplayInputBlocked(uiResult.ConsumedPointer || uiResult.HandledKeyboardNav);
        SceneUISystem::DrainUIActions(*m_Scene, m_PendingUIActions);

        const bool hasUI = SceneUISystem::EvaluateAndRender(*m_Scene, m_Canvas, viewportSize, 1.0f, true, false);
        auto* rc = dynamic_cast<RuntimeRenderContext*>(Application::Get().GetRenderContext());

        if (!m_CaptureFramePath.empty() && !m_CaptureCompleted.load(std::memory_order_acquire) && !m_CaptureRequested &&
            (m_CaptureTargetFrame == 0 || m_RenderFrameCount >= m_CaptureTargetFrame)) {
            if (rc) {
                m_CaptureRequested = true;
                rc->RequestNextFrameCapture([this](uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba8) {
                    const bool ok = WriteRuntimePngRGBA8(m_CaptureFramePath, w, h, rgba8);
                    m_CaptureCompleted.store(ok, std::memory_order_release);
                    KITE_INFO("RUNTIME_FRAME_CAPTURED path={0} size={1}x{2} ok={3}",
                              PathToUtf8(m_CaptureFramePath), w, h, ok);
                });
            }
        }

        if (rc) {
            std::shared_ptr<const CanvasRenderPacket> canvasPacket;
            if (hasUI) {
                canvasPacket = m_Canvas.BuildPacket(false, glm::vec4(0.0f));
            }
            RenderWorkerFrame frame;
            if (m_PendingWorkerFrame) {
                frame = std::move(*m_PendingWorkerFrame);
                m_PendingWorkerFrame.reset();
            } else {
                frame.SkipMainView = true;
            }
            rc->StageFrame(std::move(frame), std::move(canvasPacket));
        } else {
            auto* target = RHI::RHIDevice::Get().IsNativeReady() ? RenderService::Get().GetDefaultMainColorTarget() : nullptr;
            if (hasUI) {
                if (!m_Canvas.Submit(target)) throw std::runtime_error("Runtime Canvas submission failed");
            }
        }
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
        KITE_INFO("RuntimeLayer detached - Shutting down Game Player");
        auto* rc = dynamic_cast<RuntimeRenderContext*>(Application::Get().GetRenderContext());
        if (rc) {
            rc->DrainAndWait(5000u, true);
        }
        m_PendingWorkerFrame.reset();
        FlushTraceFile();
        Input::SetCursorMode(CursorMode::Normal);
        m_SimulationDriver.Reset();
        m_Canvas.Shutdown();
        if (!rc || !rc->IsAsyncWorkerActive()) {
            RenderService::Get().Shutdown();
        }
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

#include <chrono>
#include <thread>

namespace Kite {
void RuntimeLayer::VerifyWorldPartition(int mode) {
    auto* stream = WorldStream::Get(*m_Scene);
    if (!stream || !FileSystem::IsStrictPackageMode() || stream->Planner().Manifest().Cells.size() != 26)
        throw std::runtime_error("Expected the packaged 5 by 5 fixture");
    const auto file = Project::GetSavedDirectory() / "PartitionVerification" / "fixture-88.kws";
    std::string error;
    if (stream->Planner().Manifest().Document.WorldUUID != 88)
        throw std::runtime_error("Wrong verification world");
    if (mode == 3 && !stream->Restore(file, error)) throw std::runtime_error(error);
    size_t visits = 0;
    const auto& cells = stream->Planner().Manifest().Cells;
    const size_t count = mode == 1 ? 25 : 400;
    for (size_t step = 0; step < count; ++step) {
        size_t index = step % 25;
        if ((step / 25) % 2) index = 24 - index;
        if ((index / 5) % 2) index = index / 5 * 5 + (4 - index % 5);
        const auto& cell = cells[index];
        auto ticket = stream->RequestDestination(cell.Key, 5000);
        auto source = stream->SetSource({8001, cell.Min});
        if (!source || !ticket) throw std::runtime_error("Destination reservation failed");
        for (int tick = 0; tick < 5000 && stream->Poll(ticket) == DestinationState::Pending; ++tick) {
            stream->FixedTick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto status = stream->Status(cell.Key);
        if (stream->Poll(ticket) != DestinationState::Ready)
            throw std::runtime_error("World read failed " + cell.Path + " " + status.Reason);
        const uint64_t id = 100 + index;
        auto entity = stream->Resolve(88, id);
        if (!entity || cell.Roots.size() != 1 || cell.Roots.front() != id)
            throw std::runtime_error("Missing group after cell read");
        if (mode > 1) {
            if (!entity.HasComponent<RigidBody3D>() ||
                !m_PhysicsScene->IsBodyAlive(entity.GetComponent<RigidBody3D>().RuntimeBodyID))
                throw std::runtime_error("Missing collision support");
            if (m_Scene->GetRegistry().view<IDComponent>().size() != 1 || m_PhysicsScene->GetNumBodies() != 1)
                throw std::runtime_error("Unexpected live inventory");
            auto& tag = entity.GetComponent<TagComponent>().Tag;
            if (mode == 2 && step == 0) tag = "persisted";
            if (id == 100 && tag != "persisted") throw std::runtime_error("Lost game state");
        }
        stream->Release(ticket);
        ++visits;
    }
    if (mode > 1) {
        if (mode == 2 && !stream->Save(file, error)) throw std::runtime_error(error);
        for (double x : {-50000.0, 50000.0}) {
            stream->SetSource({8001, {x,0,0}});
            stream->FixedTick();
            if (stream->Planner().Bytes() || m_Scene->GetRegistry().view<IDComponent>().size() ||
                m_PhysicsScene->GetNumBodies())
                throw std::runtime_error("Partition did not drain");
        }
        KITE_INFO("WORLD_RECOVERY visits={0} generation={1} drained=1 mode={2}", visits, stream->SaveGeneration(), mode);
    }
    if (mode == 1) {
        const auto key = cells.back().Key;
        if (key.Tile.X != 8 || !stream->SetSource({8001,{2051,0,5}}))
            throw std::runtime_error("Missing HLOD district");
        for (int i=0; i<5000 && !stream->Ready(key); ++i) {
            stream->FixedTick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!stream->Ready(key)) throw std::runtime_error("World read failed " + stream->Status(key).Reason);
        if (!stream->Resolve(88,200) || !stream->Resolve(88,201))
            throw std::runtime_error("Missing detail fallback");
        const bool hasProxy = stream->ProxyFor(200) && stream->ProxyFor(201);
        ViewRequest request;
        request.Name = "PartitionVerification";
        request.IsGameplayView = true;
        request.Width = m_WindowWidth;
        request.Height = m_WindowHeight;
        request.Camera = PerspectiveCamera(60.f,float(m_WindowWidth)/m_WindowHeight,0.1f,1000.f);
        auto submit = [&](double z,bool proxy) {
            request.Camera.SetPositionD({2051,0,z});
            SceneExtractionOptions options;
            options.CameraOverride = &request.Camera;
            options.Settings = &request.Settings;
            auto frame = ExtractRenderWorld(*m_Scene,options);
            if (frame.Meshes.size()!=(proxy ? 1 : 2) ||
                std::any_of(frame.Meshes.begin(),frame.Meshes.end(),[&](auto& m){return m.IsHLODProxy!=proxy;}) ||
                (hasProxy && !frame.CoverageReceipt))
                throw std::runtime_error("Wrong HLOD coverage at z=" + std::to_string(z) +
                                         " count=" + std::to_string(frame.Meshes.size()));
            auto result = RenderService::Get().RenderView(std::move(frame),request);
            if (!result.Success || !RHI::RHIDevice::Get().WaitIdle())
                throw std::runtime_error("Partition frame failed " + result.ErrorMessage);
        };
        submit(15,false);
        if (!hasProxy) throw std::runtime_error("Missing packaged proxy after successful detail fallback");
        submit(115,true);
        // The hysteresis band holds the submitted representation in both directions.
        submit(87,true);
        submit(15,false);
        submit(87,false);
        KITE_INFO("WORLD_HLOD detail=2 proxy=1 reverse=2");
    }
    KITE_INFO("WORLD_PARTITION strict=1 cells={0} store_only=1", visits);
}

void RuntimeLayer::VerifySimulationContract() {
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
        if (FileSystem::IsStrictPackageMode()) {
            std::string error;
            if (!WorldStream::Mount(*m_Scene, error)) throw std::runtime_error(error);
        }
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
        KITE_INFO("PRODUCT_SIM_PASS Runtime rate={0} ticks=60 held=60 x={1}", rate, x);
    }
    m_Scene->Clear();
    Kite::Input::SetInputContext(previousInput);
}
}
