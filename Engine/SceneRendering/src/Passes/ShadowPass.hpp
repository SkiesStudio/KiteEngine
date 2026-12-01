#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHICascadedShadows.hpp>
#include <Kite/RHILocalShadows.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <cstdint>
#include <optional>
#include <string>

namespace Kite::Passes {
    struct ShadowResources {
        RenderGraph::Resource CascadeAtlas{};
        RenderGraph::Resource LocalShadowAtlas{};
        RHI::RHITexture* SampledCascadeAtlas = nullptr;
        RHI::RHITexture* SampledLocalAtlas = nullptr;
    };

    struct ShadowFrameBinding {
        MaterialTextureCache* Textures = nullptr;
        uint32_t* DrawCallCount = nullptr;
    };

    class ShadowPass final : public IRenderPass {
    public:
        ShadowPass() = default;
        ~ShadowPass() override { Shutdown(); }

        ShadowPass(const ShadowPass&) = delete;
        ShadowPass& operator=(const ShadowPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const { return m_Initialized; }

        RHICascadedShadows& GetCascadedShadows() { return m_CascadedShadows; }
        const RHICascadedShadows& GetCascadedShadows() const { return m_CascadedShadows; }
        RHILocalShadows& GetLocalShadows() { return m_LocalShadows; }
        const RHILocalShadows& GetLocalShadows() const { return m_LocalShadows; }

        void SetFrameInputs(const ShadowFrameBinding& binding) { m_Frame = binding; }
        const ShadowResources& GetFrameResources() const { return m_FrameResources; }

        const char* GetName() const override { return "ShadowPass"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        bool PrepareShadowMaps(const RenderWorld& world,
                               const PerspectiveCamera& camera,
                               const SceneRenderSettings& settings,
                               MaterialTextureCache& textures,
                               std::string* outDiagnostic = nullptr,
                               const ShadowSkinningInputs* skinning = nullptr,
                               const ShadowGPUIndirectInputs* gpuIndirect = nullptr);
        ShadowResources DeclareShadowAtlases(RenderGraph& graph);
        bool Record(RHI::RHICommandBuffer& commands,
                    PassRecorder& recorder,
                    uint32_t& ioDrawCallCount,
                    std::string* outDiagnostic = nullptr);
        void OnSubmitted(RHI::RHICompletionToken token = RHI::RHIDevice::Get().GetLastSubmittedToken());

    private:
        RHICascadedShadows m_CascadedShadows;
        RHILocalShadows m_LocalShadows;
        ShadowResources m_FrameResources{};
        std::optional<ShadowFrameBinding> m_Frame;
        PassRecorder m_Recorder;
        bool m_Initialized = false;
    };
}
