#pragma once
#include <Axle/Types.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/SceneRenderSettings.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Axle {
    class PhysicsScene;
    class Framebuffer;

    enum class RenderViewKind : uint8_t {
        Main,
        AssetPreview,
        VFXPreview,
        AssemblyPreview,
        Thumbnail
    };

    struct ViewRequest {
        RenderViewKind Kind = RenderViewKind::Main;
        uint32_t Width = 1280;
        uint32_t Height = 720;
        PerspectiveCamera Camera;
        SceneRenderSettings Settings;

        // Modern RHI target destinations:
        std::shared_ptr<RHI::RHIViewTargets> ViewTargets;
        RHI::RHITexture* ColorTarget = nullptr;
        RHI::RHITexture* DepthTarget = nullptr;

        // OpenGL target destination (for GL compatibility mode):
        std::shared_ptr<Framebuffer> GLTargetFBO;

        // Optional physics debug scene and editor/tool wireframe lines:
        PhysicsScene* PhysicsScene = nullptr;
        std::vector<RenderDebugLine> ExtraDebugLines;

        std::string Name = "DefaultView";
        bool CameraCut = false; // Set on the first request after a discontinuous camera change.
        bool TransformsCurrent = false; // Caller already ran Scene::UpdateWorldTransforms for this tick.
        float DeltaTime = 1.0f / 60.0f; // Real frame delta time in seconds for frame-rate invariant post passes.
        std::optional<RenderWorld::SceneIdentity> ReflectionCaptureSource;
    };

    struct RenderViewOverrides {
        bool OverrideReflectionCaptureSource = false;
        std::optional<RenderWorld::SceneIdentity> ReflectionCaptureSource;
        const std::vector<RenderDebugLine>* ExtraDebugLines = nullptr;
        // Opaque std::shared_ptr<const MaterialGraphReadyGeneration> for Engine/Scene callers
        // (e.g. Studio private preview rendering) without introducing a Renderer->Scene dependency.
        std::shared_ptr<const void> MaterialGraphGenerationOverride;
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
    };
}
