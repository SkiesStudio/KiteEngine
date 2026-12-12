#pragma once
#include <Kite/Types.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace Kite {
    class PhysicsScene;

    enum class RenderViewKind : uint8_t {
        Main = 0,
        AssetPreview = 1,
        VFXPreview = 2,
        AssemblyPreview = 3,
        Thumbnail = 4,
        CameraPiP = 5,
        SecondaryCamera = 6,
        Count = 7
    };

    enum class ViewClearMode : uint8_t {
        ClearColorAndDepth = 0,
        ClearDepthOnly = 1,
        DontClear = 2
    };

    struct ViewPixelRect {
        uint32_t X = 0;
        uint32_t Y = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;

        bool IsEmpty() const { return Width == 0 || Height == 0; }
        bool IsFullTarget(uint32_t targetWidth, uint32_t targetHeight) const {
            return X == 0 && Y == 0 && Width == targetWidth && Height == targetHeight;
        }
        bool operator==(const ViewPixelRect&) const = default;
    };

    inline ViewPixelRect ResolveViewportPixelRect(const glm::vec4& normRect, uint32_t targetWidth, uint32_t targetHeight) {
        if (targetWidth == 0 || targetHeight == 0) return {};
        const float nx = std::isfinite(normRect.x) ? std::clamp(normRect.x, 0.0f, 1.0f) : 0.0f;
        const float ny = std::isfinite(normRect.y) ? std::clamp(normRect.y, 0.0f, 1.0f) : 0.0f;
        const float nw = std::isfinite(normRect.z) ? std::clamp(normRect.z, 0.0f, 1.0f - nx) : 0.0f;
        const float nh = std::isfinite(normRect.w) ? std::clamp(normRect.w, 0.0f, 1.0f - ny) : 0.0f;
        const uint32_t x0 = static_cast<uint32_t>(std::lround(static_cast<double>(nx) * targetWidth));
        const uint32_t y0 = static_cast<uint32_t>(std::lround(static_cast<double>(ny) * targetHeight));
        const uint32_t x1 = static_cast<uint32_t>(std::lround(static_cast<double>(nx + nw) * targetWidth));
        const uint32_t y1 = static_cast<uint32_t>(std::lround(static_cast<double>(ny + nh) * targetHeight));
        const uint32_t cx0 = std::min(x0, targetWidth);
        const uint32_t cy0 = std::min(y0, targetHeight);
        const uint32_t cx1 = std::min(std::max(x1, cx0), targetWidth);
        const uint32_t cy1 = std::min(std::max(y1, cy0), targetHeight);
        return { cx0, cy0, cx1 - cx0, cy1 - cy0 };
    }

    struct MeshCullScales {
        float Distance = 1.0f;
        float ScreenSize = 1.0f;
    };

    struct ViewRequest {
        RenderViewKind Kind = RenderViewKind::Main;
        uint32_t Width = 1280;
        uint32_t Height = 720;
        PerspectiveCamera Camera;
        SceneRenderSettings Settings;

        // Multi-view sub-rectangle & layering options (M17-D1)
        glm::vec4 ViewportRect{ 0.0f, 0.0f, 1.0f, 1.0f };
        ViewClearMode ClearMode = ViewClearMode::ClearColorAndDepth;
        uint32_t CullingMask = 0xFFFFFFFFu;
        bool IsGameplayView = false;
        uint64_t ViewInstanceKey = 0;
        std::string SkipTargetTextureId;

        // Modern RHI target destinations:
        std::shared_ptr<RHI::RHIViewTargets> ViewTargets;
        RHI::RHITexture* ColorTarget = nullptr;
        RHI::RHITexture* DepthTarget = nullptr;

        // Optional physics debug scene and editor/tool wireframe lines:
        PhysicsScene* PhysicsScene = nullptr;
        std::vector<RenderDebugLine> ExtraDebugLines;

        std::string Name = "DefaultView";
        bool CameraCut = false; // Set on the first request after a discontinuous camera change.
        bool TransformsCurrent = false; // Caller already ran Scene::UpdateWorldTransforms for this tick.
        float DeltaTime = 1.0f / 60.0f; // Real frame delta time in seconds for frame-rate invariant post passes.
        uint64_t ProfilerFrameIndex = 0;
        std::optional<RenderWorld::SceneIdentity> ReflectionCaptureSource;
        MeshCullScales MeshCulling;
    };

    struct RenderViewOverrides {
        bool OverrideReflectionCaptureSource = false;
        std::optional<RenderWorld::SceneIdentity> ReflectionCaptureSource;
        const std::vector<RenderDebugLine>* ExtraDebugLines = nullptr;
        // Opaque std::shared_ptr<const MaterialGraphReadyGeneration> for Engine/Scene callers
        // (e.g. Studio private preview rendering) without introducing a Renderer->Scene dependency.
        std::shared_ptr<const void> MaterialGraphGenerationOverride;

        glm::vec4 ViewportRect{ 0.0f, 0.0f, 1.0f, 1.0f };
        ViewClearMode ClearMode = ViewClearMode::ClearColorAndDepth;
        uint64_t ViewInstanceKey = 0;
        uint64_t ProfilerFrameIndex = 0;
        std::string SkipTargetTextureId;
        MeshCullScales MeshCulling;
    };

    struct RenderResult {
        bool Success = false;
        bool UsedFallback = false;
        RHI::RHICompletionToken CompletionToken;
        uint32_t DrawCallCount = 0;
        uint32_t RenderedEntityCount = 0;
        std::string ErrorMessage;
        std::vector<std::string> Fallbacks;
        SceneRenderSettings ResolvedSettings{};
        EffectiveRouteReport EffectiveRoute{};
    };
}
