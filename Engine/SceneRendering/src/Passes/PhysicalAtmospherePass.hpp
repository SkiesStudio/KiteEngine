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

    // 512-byte CBV aligned constants matching PhysicalAtmosphere.hlsl & DynamicSkyIBL.hlsl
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
        glm::vec4 SkyViewParams{ 1.0f, 1.0f, 192.0f, 108.0f }; // x=skyInt, y=exposure, zw=activeSkyViewDims
        glm::vec4 MieScatteringAndStartDist{ 0.003996f, 0.003996f, 0.003996f, 0.0f }; // rgb=Mie scatter, w=aerialStartKm
        glm::vec4 MieExtinctionAndFlags{ 0.004440f, 0.004440f, 0.004440f, 0.0f };     // rgb=Mie ext, w=ultraFlag
        glm::vec4 LowerHemisphereAndSolid{ 0.025f, 0.028f, 0.035f, 0.0f };           // rgb=lowerHemiColor, w=isSolid
        glm::vec4 CloudDomeParams0{ 0.0f, 0.0f, 1.5f, 5.0f };                        // x=coverage, y=density, z=bottomKm, w=topKm
        glm::vec4 CloudDomeParams1{ 1.0f, 1.0f, 1.0f, 0.0f };                        // rgb=cloudAlbedo, w=multiScatter
    };
    static_assert(sizeof(RHIPhysicalAtmosphereConstants) == 512,
                  "RHIPhysicalAtmosphereConstants must be 512 bytes aligned");

    struct DynamicSkyIBLPushConstants {
        uint32_t DstSize = 64u;
        uint32_t FaceIndex = 0u;
        uint32_t MipIndex = 0u;
        float Roughness = 0.0f;
    };
    static_assert(sizeof(DynamicSkyIBLPushConstants) == 16u);

    inline constexpr uint32_t kAtmoTransmittanceWidth = 256u;
    inline constexpr uint32_t kAtmoTransmittanceHeight = 64u;
    inline constexpr uint32_t kAtmoMultiScatterSize = 32u;
    inline constexpr uint32_t kAtmoSkyViewStandardWidth = 192u;
    inline constexpr uint32_t kAtmoSkyViewStandardHeight = 108u;
    inline constexpr uint32_t kAtmoSkyViewUltraWidth = 256u;
    inline constexpr uint32_t kAtmoSkyViewUltraHeight = 144u;
    inline constexpr uint32_t kAtmoAerialSize = 32u;
    inline constexpr uint32_t kAtmoDynamicSkyCubeSize = 64u;
    inline constexpr uint32_t kAtmoDynamicIrradSize = 32u;
    inline constexpr uint32_t kAtmoDynamicPrefilterSize = 64u;
    inline constexpr uint32_t kAtmoDynamicPrefilterMips = 5u;

    struct PhysicalAtmosphereFrameBinding {
        bool Enabled = false;
        bool RunAerialPerspective = true;
        bool RunDynamicIBLCapture = false;
        bool RunDynamicIBLConvolve = false;
        bool UseUltraSkyView = false;
        RenderGraph::Resource TransmittanceRes = UINT32_MAX;
        RenderGraph::Resource MultiScatteringRes = UINT32_MAX;
        RenderGraph::Resource SkyViewRes = UINT32_MAX;
        RenderGraph::Resource AerialPerspectiveRes = UINT32_MAX;
        RenderGraph::Resource AerialTransmittanceRes = UINT32_MAX;
        RenderGraph::Resource DynamicSkyCubeRes = UINT32_MAX;
        RenderGraph::Resource DynamicIBLIrradRes = UINT32_MAX;
        RenderGraph::Resource DynamicIBLPrefilterRes = UINT32_MAX;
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
                   m_SkyViewLUTUltra.IsValid() &&
                   m_AerialPerspectiveLUT.IsValid() &&
                   m_AerialTransmittanceLUT.IsValid();
        }

        void PrepareFramePlan(const RenderWorld& world,
                              const SceneLighting& lighting,
                              const SceneRenderSettings& settings,
                              bool atmosphereEnabled,
                              bool allowIBLCycleAdvance,
                              uint64_t deviceEpoch);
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
        RHI::RHITexture* GetSkyViewLUT() { return m_UseUltraSkyView ? &m_SkyViewLUTUltra : &m_SkyViewLUT; }
        const RHI::RHITexture* GetSkyViewLUT() const { return m_UseUltraSkyView ? &m_SkyViewLUTUltra : &m_SkyViewLUT; }
        RHI::RHITexture* GetAerialPerspectiveLUT() { return &m_AerialPerspectiveLUT; }
        const RHI::RHITexture* GetAerialPerspectiveLUT() const { return &m_AerialPerspectiveLUT; }
        RHI::RHITexture* GetAerialTransmittanceLUT() { return &m_AerialTransmittanceLUT; }
        const RHI::RHITexture* GetAerialTransmittanceLUT() const { return &m_AerialTransmittanceLUT; }

        RHI::RHITexture* GetDynamicSkyCube() { return &m_DynamicSkyCube; }
        RHI::RHITexture* GetDynamicIBLWriteIrradiance() {
            return m_DynamicIrradiance[m_IBL.WriteSlot].get();
        }
        RHI::RHITexture* GetDynamicIBLWritePrefilter() {
            return m_DynamicPrefilter[m_IBL.WriteSlot].get();
        }
        std::shared_ptr<RHI::RHITexture> GetPublishedDynamicSkyIrradiance() const {
            return m_IBL.HasPublished ? m_DynamicIrradiance[m_IBL.PublishedSlot] : nullptr;
        }
        std::shared_ptr<RHI::RHITexture> GetPublishedDynamicSkyPrefilter() const {
            return m_IBL.HasPublished ? m_DynamicPrefilter[m_IBL.PublishedSlot] : nullptr;
        }

        bool HasDynamicIBLCaptureThisFrame() const { return m_IBLRunCaptureThisFrame; }
        bool HasDynamicIBLConvolveThisFrame() const { return m_IBLRunConvolveThisFrame; }
        bool HasPublishedDynamicSkyIBL() const { return m_IBL.HasPublished; }
        uint32_t GetDynamicSkyIBLGeneration() const { return m_IBL.Generation; }
        uint32_t GetDynamicSkyIBLRefreshCount() const { return m_IBL.RefreshCount; }
        uint32_t GetDynamicSkyIBLFacesUpdatedLastFrame() const { return m_IBL.FacesUpdatedLastFrame; }

        const RHI::RHITexture& GetFallbackWhite2D() const { return m_FallbackWhite2D; }
        const RHI::RHITexture& GetFallbackNeutralAerial3D() const { return m_FallbackNeutralAerial3D; }
        const RHI::RHITexture& GetFallbackWhite3D() const { return m_FallbackWhite3D; }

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
        bool IsDynamicIBLReady() const;

        static uint64_t ComputeStaticParamsHash(const RenderSkyboxData& sky);
        static uint64_t ComputeDynamicIBLHash(const RenderWorld& world,
                                              const SceneLighting& lighting,
                                              const SceneRenderSettings& settings);
        RHIPhysicalAtmosphereConstants BuildConstants(const PhysicalAtmosphereFrameBinding& b) const;

        struct DynamicIBLState {
            uint32_t Generation = 0u;
            uint32_t RefreshCount = 0u;
            uint32_t FacesUpdatedLastFrame = 0u;
            uint32_t PublishedSlot = 0u;
            uint32_t WriteSlot = 0u;
            uint32_t StageCursor = 0u; // 0..5 = SkyCube faces, 6..11 = Convolve+Prefilter faces
            bool HasPublished = false;
            bool CycleActive = false;
            bool PendingHashRestart = false;
            uint64_t ActiveCycleHash = 0ull;
            uint64_t LastPublishedHash = 0ull;
            uint64_t PendingRestartHash = 0ull;
            uint64_t LastDeviceEpoch = 0ull;
        };

        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIPipelineLayout m_AerialPipelineLayout;
        RHI::RHIPipelineLayout m_IBLPipelineLayout;
        uint32_t m_RootSignatureDwords = 0u;
        RHI::RHIResourceRef<nri::Pipeline> m_TransmittancePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_MultiScatteringPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_SkyViewPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_AerialPerspectivePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_CaptureSkyFacePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_ConvolveIrradiancePipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_PrefilterSpecularPipeline;

        RHI::RHIShaderBytecode m_TransmittanceCS;
        RHI::RHIShaderBytecode m_MultiScatteringCS;
        RHI::RHIShaderBytecode m_SkyViewCS;
        RHI::RHIShaderBytecode m_AerialPerspectiveCS;
        RHI::RHIShaderBytecode m_CaptureSkyFaceCS;
        RHI::RHIShaderBytecode m_ConvolveIrradianceCS;
        RHI::RHIShaderBytecode m_PrefilterSpecularCS;

        RHI::RHISampler m_LinearClampSampler;
        RHI::RHIDescriptorRing m_DescriptorRing;

        RHI::RHITexture m_TransmittanceLUT;
        RHI::RHITexture m_MultiScatteringLUT;
        RHI::RHITexture m_SkyViewLUT;
        RHI::RHITexture m_SkyViewLUTUltra;
        RHI::RHITexture m_AerialPerspectiveLUT;
        RHI::RHITexture m_AerialTransmittanceLUT;
        RHI::RHITexture m_DynamicSkyCube;
        std::array<std::shared_ptr<RHI::RHITexture>, 2> m_DynamicIrradiance;
        std::array<std::shared_ptr<RHI::RHITexture>, 2> m_DynamicPrefilter;
        RHI::RHITexture m_FallbackWhite2D;
        RHI::RHITexture m_FallbackNeutralAerial3D;
        RHI::RHITexture m_FallbackWhite3D;

        DynamicIBLState m_IBL{};
        bool m_IBLRunCaptureThisFrame = false;
        bool m_IBLRunConvolveThisFrame = false;
        bool m_UseUltraSkyView = false;
        uint32_t m_IBLStartStage = 0u;
        uint32_t m_IBLEndStage = 0u;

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
