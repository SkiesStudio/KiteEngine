#pragma once
#include <Kite/Layer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Input.hpp>
#include <Kite/KeyCodes.hpp>
#include <Kite/UI/Canvas2D.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/SceneUISystem.hpp>
#include <Kite/SimulationDriver.hpp>
#include <Kite/RenderWorker.hpp>
#include "RuntimeComposition.hpp"

#include <atomic>
#include <memory>
#include <filesystem>
#include <optional>
#include <vector>

namespace Kite {

    class RuntimeLayer : public Layer {
    public:
        RuntimeLayer(const std::filesystem::path& projectPath = {}, std::shared_ptr<Project> preparedProject = {});
        ~RuntimeLayer() override = default;

        void OnAttach() override;
        void OnDetach() override;
        void OnUpdate(Timestep ts) override;
        void OnImGuiRender() override {}
        void OnWindowResize(u32 width, u32 height) override;

        SimulationDriver& GetSimulationDriver() { return m_SimulationDriver; }
        const SimulationDriver& GetSimulationDriver() const { return m_SimulationDriver; }
        bool IsPaused() const { return m_IsPaused; }
        const std::shared_ptr<Scene>& GetScene() const { return m_Scene; }
        void VerifySimulationContract();
        void VerifyWorldPartition(int mode);

        void SetVerifyUISequence(bool enabled) { m_VerifyUISequence = enabled; }
        bool WasUISequenceVerified() const { return m_UISequenceVerified; }
        void SetFixedStepDelta(float dtSeconds) { m_FixedStepDelta = dtSeconds; }
        void SetTraceOutputPath(std::filesystem::path outputPath) { m_TraceOutputPath = std::move(outputPath); }
        size_t GetLoadedEditorOnlyCount() const { return m_LoadedEditorOnlyCount; }
        size_t GetRuntimeEditorOnlyCount() const { return m_RuntimeEditorOnlyCount; }
        void SetCaptureFramePath(std::filesystem::path outputPath, uint32_t targetFrame) {
            m_CaptureFramePath = std::move(outputPath);
            m_CaptureTargetFrame = targetFrame;
        }
        bool WasCaptureCompleted() const { return m_CaptureCompleted.load(std::memory_order_acquire); }

    private:
        void LoadProjectAndStartScene();
        void PruneEditorOnlyEntitiesBeforeRuntimeStart();
        void RecordInitialSceneTrace();
        void RecordFrameTrace();
        void FlushTraceFile();
        void RenderUI();

    private:
        std::filesystem::path m_ProjectPath;
        std::shared_ptr<Project> m_PreparedProject;
        std::unique_ptr<RuntimeComposition> m_Composition;
        std::shared_ptr<Scene> m_Scene;
        std::unique_ptr<PhysicsScene> m_PhysicsScene;
        SimulationDriver m_SimulationDriver;

        PerspectiveCamera m_Camera;
        bool m_HadDirectorCamera = false;
        Canvas2D m_Canvas;
        std::vector<PendingSceneUIAction> m_PendingUIActions;
        bool m_IsPaused = false;
        bool m_PrevMouseDown = false;
        bool m_PrevNavUp = false;
        bool m_PrevNavDown = false;
        bool m_PrevNavLeft = false;
        bool m_PrevNavRight = false;
        bool m_PrevNavActivate = false;
        bool m_F11KeyWasPressed = false;
        u32 m_WindowWidth = 1280;
        u32 m_WindowHeight = 720;
        uint32_t m_RenderFrameCount = 0;
        bool m_VerifyUISequence = false;
        bool m_UISequenceVerified = false;
        size_t m_PointerActionsTriggered = 0;
        size_t m_KeyboardActionsTriggered = 0;
        std::filesystem::path m_CaptureFramePath;
        uint32_t m_CaptureTargetFrame = 0;
        bool m_CaptureRequested = false;
        std::atomic<bool> m_CaptureCompleted{false};
        std::optional<RenderWorkerFrame> m_PendingWorkerFrame;
        float m_FixedStepDelta = 0.0f;
        std::filesystem::path m_TraceOutputPath;
        std::vector<std::string> m_TraceLines;
        size_t m_LoadedEditorOnlyCount = 0;
        size_t m_RuntimeEditorOnlyCount = 0;
        uint32_t m_VerifyUIActionCount = 0;
    };

}
