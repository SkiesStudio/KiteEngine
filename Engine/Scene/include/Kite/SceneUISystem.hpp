#pragma once
#include <Kite/Export.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/UI/Canvas2D.hpp>
#include <Kite/UI/UICanvasMapping.hpp>
#include <Kite/UI/UIDataContext.hpp>
#include <Kite/UI/UIInstance.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct SceneUIPointerState {
        glm::vec2 ViewportPos{ 0.0f, 0.0f };
        glm::vec2 ViewportOrigin{ 0.0f, 0.0f };
        bool PointerInsideViewport = true;
        bool MouseDown = false;
        bool MouseJustPressed = false;
        bool MouseJustReleased = false;
        float WheelDeltaY = 0.0f;
        bool NavUp = false;
        bool NavDown = false;
        bool NavLeft = false;
        bool NavRight = false;
        bool NavActivate = false;
    };

    struct PendingSceneUIAction {
        uint64_t SceneLifetimeEpoch = 0;
        u32 SceneGeneration = 0;
        UUID CanvasEntityUUID = 0;
        std::shared_ptr<const UIDocumentDef> SourceDef;
        UINodeUID SourceNodeUID = kInvalidNodeUID;
        std::string ActionName;
    };

    struct SceneUIFrameResult {
        bool ConsumedPointer = false;
        bool HandledKeyboardNav = false;
        size_t ActiveCanvasCount = 0;
    };

    /// @brief Shared runtime & editor-play UI evaluation, input arbitration, and deferred action dispatch.
    class SceneUISystem {
    public:
        struct CanvasEntry {
            int32_t SortOrder = 0;
            UUID EntityUUID = 0;
            entt::entity EntityHandle = entt::null;
            UICanvasComponent* Comp = nullptr;
            UICanvasMapping Mapping{};
        };

        /// @brief Hydrates UICanvasComponent::Definition and isolated ::Instance via VFS/AssetManager.
        KITE_API static bool EnsureCanvasLoaded(UICanvasComponent& comp, bool allowHotReload = false);

        /// @brief Validates resolved UI resources; returns false if any required resource fails to resolve.
        KITE_API static bool ValidateCanvasResources(
            const UICanvasComponent& comp,
            std::vector<UIValidationDiagnostic>* outDiagnostics = nullptr
        );

        /// @brief Validates all Canvas (.kiteasset) files under a loose asset tree or mounted .kitepak.
        KITE_API static bool ValidateProjectCanvasAssets(
            const std::filesystem::path& assetsRoot,
            std::string& outError,
            std::vector<UIValidationDiagnostic>* outDiagnostics = nullptr
        );

        /// @brief Collects visible UI canvases sorted stably back-to-front by SortOrder then Entity UUID.
        KITE_API static std::vector<CanvasEntry> CollectSortedCanvases(
            Scene& scene,
            const glm::vec2& viewportSize,
            const glm::vec2& viewportOrigin = { 0.0f, 0.0f },
            float dpiScale = 1.0f,
            bool isRuntimeView = true,
            bool allowHotReload = false,
            std::string_view renderTargetFilter = ""
        );

        /// @brief Populates a scoped UIDataContext with parent scene values plus DataSourceEntity script fields.
        KITE_API static void BuildScopedDataContext(
            Scene& scene,
            Entity canvasEntity,
            const UICanvasComponent& comp,
            UIDataContext& outScoped
        );

        /// @brief Arbitrates pointer & keyboard focus across sorted canvases and enqueues generation-stamped actions.
        KITE_API static SceneUIFrameResult ProcessInputAndQueueActions(
            Scene& scene,
            const SceneUIPointerState& input,
            const glm::vec2& viewportSize,
            float dpiScale,
            std::vector<PendingSceneUIAction>& outPendingActions,
            bool isRuntimeView = true,
            bool allowHotReload = false
        );

        /// @brief Executes queued actions only if the Scene epoch/generation and canvas entity remain valid.
        KITE_API static size_t DrainUIActions(Scene& scene, std::vector<PendingSceneUIAction>& queue);

        /// @brief Evaluates bindings, updates UICanvasMapping layouts, and submits sorted Canvas geometry into Canvas2D.
        KITE_API static bool EvaluateAndRender(
            Scene& scene,
            Canvas2D& canvas,
            const glm::vec2& viewportSize,
            float dpiScale = 1.0f,
            bool isRuntimeView = true,
            bool allowHotReload = false,
            std::string_view renderTargetFilter = ""
        );
    };

} // namespace Kite
