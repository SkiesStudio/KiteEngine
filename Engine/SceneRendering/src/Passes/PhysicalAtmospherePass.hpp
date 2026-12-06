#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/LightingComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneLighting.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <optional>

namespace Kite::Passes {

    // 256-byte CBV aligned constants matching PhysicalAtmosphere.hlsl
    struct alignas(256) RHIPhysicalAtmosphereConstants {
        glm::mat4 InvViewProjection{ 1.0f };
        glm::vec4 CameraPosAndAltKm{ 0.0f, 0.0f, 0.0f, 0.01f };
        glm::vec4 SunDirAndIntensity{ 0.45f, 0.85f, 0.25f, 1.0f };
        glm::vec4 SunColorAndRadius{ 1.0f, 0.98f, 0.92f, 0.00462512f };
        glm::vec4 RayleighAndScaleH{ 0.005802f, 0.013558f, 0.033100f, 8.0f };
        glm::vec4 MieAndScaleH{ 0.003996f, 0.004440f, 1.2f, 0.8f };
        glm::vec4 OzoneAndBounds{ 0.000650f, 0.001881f, 0.000085f, 25.0f };
        glm::vec4 PlanetAndAerial{ 6360.0f, 100.0f, 15.0f, 32.0f };
        glm::vec4 GroundAlbedoAndWeather{ 0.3f, 0.3f, 0.3f, 1.0f };
        glm::vec4 SkyViewParams{ 1.0f, 1.0f, 256.0f, 64.0f };
        glm::vec4 Reserved[3]{};
    };
    static_assert(sizeof(RHIPhysicalAtmosphereConstants) == 256,
                  "RHIPhysicalAtmosphereConstants must be 256 bytes aligned");

    struct PhysicalAtmosphereFrameBinding {
        bool Enabled = false;
        bool RunAerialPerspective = true;
        RenderGraph::Resource TransmittanceRes = UINT32_MAX;
        RenderGraph::Resource MultiScatteringRes = UINT32_MAX;
        RenderGraph::Resource SkyViewRes = UINT32_MAX;
        RenderGraph::Resource AerialPerspectiveRes = UINT32_MAX;
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        SceneLighting Lighting{};
        glm::mat4 UnjitteredViewProjZO{ 1.0f };
        uint32_t* DispatchCount = nullptr;
    };

    class PhysicalAtmospherePass final : public IRenderPass {
    public:
        PhysicalAtmospherePass() = default;
        ~PhysicalAtmospherePass() override { Shutdown(); }

        PhysicalAtmospherePass(const PhysicalAtmospherePass&) = delete;
        PhysicalAtmospherePass& operator=(const PhysicalAtmospherePass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);

        bool IsInitialized() const {
            return m_Initialized &&
                   m_TransmittancePipeline &&
                   m_MultiScatteringPipeline &&
                   m_SkyViewPipeline &&
                   m_AerialPerspectivePipeline &&
                   m_TransmittanceLUT.IsValid() &&
                   m_MultiScatteringLUT.IsValid() &&
                   m_SkyViewLUT.IsValid() &&
                   m_AerialPerspectiveLUT.IsValid();
        }

        void SetFrameInputs(const PhysicalAtmosphereFrameBinding& binding);
        void ClearFrameInputs() { m_Frame.reset(); }
        void StampCompletion(RHI::RHICompletionToken token) { m_DescriptorRing.StampAllActiveInUse(token); }

        const char* GetName() const override { return "PhysicalAtmospherePass"; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        RHI::RHITexture* GetTransmittanceLUT() { return &m_TransmittanceLUT; }
        const RHI::RHITexture* GetTransmittanceLUT() const { return &m_TransmittanceLUT; }
        RHI::RHITexture* GetMultiScatteringLUT() { return &m_MultiScatteringLUT; }
        const RHI::RHITexture* GetMultiScatteringLUT() const { return &m_MultiScatteringLUT; }
        RHI::RHITexture* GetSkyViewLUT() { return &m_SkyViewLUT; }
        const RHI::RHITexture* GetSkyViewLUT() const { return &m_SkyViewLUT; }
        RHI::RHITexture* GetAerialPerspectiveLUT() { return &m_AerialPerspectiveLUT; }
        const RHI::RHITexture* GetAerialPerspectiveLUT() const { return &m_AerialPerspectiveLUT; }

        const RHI::RHITexture& GetFallbackWhite2D() const { return m_FallbackWhite2D; }
        const RHI::RHITexture& GetFallbackNeutralAerial3D() const { return m_FallbackNeutralAerial3D; }

        bool HasStaticLUTHistory() const { return m_StaticLUTsValid; }
        bool HasSkyViewHistory() const { return m_SkyViewValid; }
        bool HasAerialHistory() const { return m_AerialValid; }

        uint32_t GetMaxRootSignatureDwords() const { return m_RootSignatureDwords; }

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineLayout();
        bool CreatePipelines();
        bool CreatePersistentTextures();
        bool EnsureDescriptorSets();

        static uint64_t ComputeStaticParamsHash(const RenderSkyboxData& sky);
        RHIPhysicalAtmosphereConstants BuildConstants(const PhysicalAtmosphereFrameBinding& b) const;

        RHI::RHIPipelineLayout m_PipelineLayout;
        uint32_t m_RootSignatureDwords = 0u;
        RHI::RHIResourceRef<nri::Pipeline> m_TransmittancePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_MultiScatteringPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_SkyViewPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_AerialPerspectivePipeline;

        RHI::RHIShaderBytecode m_TransmittanceCS;
        RHI::RHIShaderBytecode m_MultiScatteringCS;
        RHI::RHIShaderBytecode m_SkyViewCS;
        RHI::RHIShaderBytecode m_AerialPerspectiveCS;

        RHI::RHISampler m_LinearClampSampler;
        RHI::RHIDescriptorRing m_DescriptorRing;

        RHI::RHITexture m_TransmittanceLUT;
        RHI::RHITexture m_MultiScatteringLUT;
        RHI::RHITexture m_SkyViewLUT;
        RHI::RHITexture m_AerialPerspectiveLUT;
        RHI::RHITexture m_FallbackWhite2D;
        RHI::RHITexture m_FallbackNeutralAerial3D;

        uint64_t m_LastStaticHash = 0ull;
        uint64_t m_LastDeviceEpoch = 0ull;
        bool m_StaticLUTsValid = false;
        bool m_SkyViewValid = false;
        bool m_AerialValid = false;
        bool m_RunStaticThisFrame = false;
        uint64_t m_PendingStaticHash = 0ull;

        std::optional<PhysicalAtmosphereFrameBinding> m_Frame;
        PassRecorder m_Recorder;
        bool m_Initialized = false;
    };

} // namespace Kite::Passes
