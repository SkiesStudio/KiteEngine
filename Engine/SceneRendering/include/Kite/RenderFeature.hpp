#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderPass.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class RHISceneRenderer;
    class ViewContext;
    class RenderGraph;
    struct RenderWorld;
    struct SceneRenderSettings;
    class RenderBackendPolicy;

    enum class RenderFeatureStage : uint8_t {
        Shadow = 0,
        VisibilityGeometry = 1,
        ForwardOpaque = 2,
        LightingReflections = 3,
        AtmospherePost = 4,
        VFX = 5,
        Water = 6,
        Count
    };

    enum class RenderFrameSchedulePhase : uint8_t {
        EarlyVFXCompute = 0,
        WaterSimulation = 1,
        EarlyLightingCull = 2,
        PrePassAOAndGI = 3,
        VisibilityAndSkinning = 4,
        CameraIndirectAndPreOpaque = 5,
        DecalAndForwardDepthPrepass = 6,
        VirtualShadow = 7,
        OpaqueForward = 8,
        VisibilityResolve = 9,
        PostOpaqueSurfaceNormal = 10,
        LightingAndReflections = 11,
        VolumetricsFog = 12,
        PreTransparentVFX = 13,
        WaterSurface = 14,
        TransparentAndRefraction = 15,
        PostTransparentVFX = 16,
        ParticlesAndPost = 17,
        WaterPostReactive = 18,
        PostProcess = 19,
        NaniteVisualize = 20,
        PhysicsDebugAndCapture = 21,
        Export = 22,
        Count
    };

    struct RenderFeatureContext {
        RHISceneRenderer* Renderer = nullptr;
        ViewContext* View = nullptr;
        RenderGraph* Graph = nullptr;
        const RenderWorld* World = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        const RenderBackendPolicy* Policy = nullptr;
        RenderFrameBlackboard* Blackboard = nullptr;
    };

    class IRenderFeature {
    public:
        virtual ~IRenderFeature() = default;

        virtual const char* GetName() const = 0;
        virtual RenderFeatureStage GetStage() const = 0;
        virtual bool IsEnabled(const RenderFeatureContext& ctx) const = 0;
        virtual void DeclareTransients(RenderFeatureContext& ctx) { (void)ctx; }
        virtual void BindRealizedTransients(RenderFeatureContext& ctx) { (void)ctx; }
        virtual void Setup(RenderFeatureContext& ctx) = 0;
        virtual void RegisterPhasePasses(RenderFrameSchedulePhase phase,
                                         RenderFeatureContext& ctx,
                                         RenderPassScheduler& scheduler) = 0;
        virtual void RegisterPasses(RenderFeatureContext& ctx, RenderPassScheduler& scheduler) {
            for (uint8_t p = 0; p < static_cast<uint8_t>(RenderFrameSchedulePhase::Count); ++p) {
                RegisterPhasePasses(static_cast<RenderFrameSchedulePhase>(p), ctx, scheduler);
            }
        }
        virtual void PublishDiagnostics(RenderFeatureContext& ctx) { (void)ctx; }
    };

    class RenderFeatureRegistry {
    public:
        KITE_API RenderFeatureRegistry() = default;
        KITE_API ~RenderFeatureRegistry() = default;

        RenderFeatureRegistry(const RenderFeatureRegistry&) = delete;
        RenderFeatureRegistry& operator=(const RenderFeatureRegistry&) = delete;
        RenderFeatureRegistry(RenderFeatureRegistry&&) noexcept = default;
        RenderFeatureRegistry& operator=(RenderFeatureRegistry&&) noexcept = default;

        KITE_API void Register(std::unique_ptr<IRenderFeature> feature);
        KITE_API void Clear();
        KITE_API size_t Size() const;
        KITE_API const IRenderFeature* FindByName(std::string_view name) const;
        KITE_API std::vector<std::string> GetRegisteredFeatureNames() const;

        KITE_API void DeclareAllTransients(RenderFeatureContext& ctx) const;
        KITE_API void BindAllTransients(RenderFeatureContext& ctx) const;
        KITE_API void SetupAll(RenderFeatureContext& ctx) const;
        KITE_API void RegisterAllPasses(RenderFeatureContext& ctx, RenderPassScheduler& scheduler) const;
        KITE_API void PublishAllDiagnostics(RenderFeatureContext& ctx) const;

    private:
        struct Entry {
            uint32_t Order = 0;
            std::unique_ptr<IRenderFeature> Feature;
        };
        std::vector<Entry> m_Entries;
        uint32_t m_NextOrder = 0;
    };

    KITE_API void RegisterBuiltInRenderFeatures(RenderFeatureRegistry& registry);

} // namespace Kite
