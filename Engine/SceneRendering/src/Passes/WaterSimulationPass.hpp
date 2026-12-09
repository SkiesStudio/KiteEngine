#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>

namespace Kite {
    struct SceneLighting;
    struct SceneRenderSettings;
}

namespace Kite::Passes {

    inline constexpr uint32_t kMaxWaterWakeStampsGPU = 32u;

    struct alignas(256) RHIWaterFFTSimConstants {
        glm::vec4 WindDirAndSpeed{ 0.8f, 0.6f, 4.0f, 0.0f };
        glm::vec4 CascadeParams{ 64.0f, 0.45f, 0.65f, 32.0f };
        glm::uvec4 GridDimsAndSeeds{ 256u, 16u, 0u, 0u };
        glm::vec4 Padding[13]{};
    };
    static_assert(sizeof(RHIWaterFFTSimConstants) == 256);

    struct alignas(16) RHIWaterWakeStampGPU {
        glm::vec4 WorldRelPosXZAndRadius{ 0.0f, 0.0f, 1.0f, 0.0f };
        glm::vec4 VelocityXZAndTurbidity{ 0.0f, 0.0f, 0.0f, 0.0f };
    };
    static_assert(sizeof(RHIWaterWakeStampGPU) == 32);

    struct alignas(256) RHIWaterShallowWaveConstants {
        glm::vec4 GridOriginAndSize{ 0.0f, 0.0f, 96.0f, 1.0f / 96.0f };
        glm::ivec4 ShiftAndGridInfo{ 0, 0, 512, 0 };
        glm::vec4 SimParams{ 0.016f, 0.22f, 0.015f, 0.0f };
        glm::vec4 BodyBoundsXZ{ -10000.0f, -10000.0f, 10000.0f, 10000.0f };
        std::array<RHIWaterWakeStampGPU, kMaxWaterWakeStampsGPU> Stamps{};
        glm::vec4 Padding[12]{};
    };
    static_assert(sizeof(RHIWaterShallowWaveConstants) == 1280);

    struct WaterSimulationViewTargets {
        std::shared_ptr<RHI::RHITexture> FFTDisplacement;
        std::shared_ptr<RHI::RHITexture> FFTNormalJacobian;
        std::array<std::shared_ptr<RHI::RHITexture>, 2> WakeGrid{};
        uint32_t WakeReadIndex = 0u;
        uint32_t FFTResolution = 0u;
        uint32_t WakeResolution = 0u;
        uint64_t DeviceEpoch = 0ull;
        bool WakeValid = false;
        glm::dvec2 SnappedOriginXZ{ 0.0, 0.0 };
        bool HasOrigin = false;
    };

    struct WaterSimulationFrameOutput {
        RHI::RHITexture* FFTDisplacementTex = nullptr;
        RHI::RHITexture* FFTNormalJacobianTex = nullptr;
        RHI::RHITexture* WakePrevReadTex = nullptr;
        RHI::RHITexture* WakeWriteTex = nullptr;
        bool HasPrevWake = false;
        bool ResetWake = false;
        glm::ivec2 ScrollDeltaTexels{ 0, 0 };
        glm::vec2 WakeGridOriginRelXZ{ 0.0f, 0.0f };
        float WakeGridWorldSpan = 96.0f;
    };

    struct WaterSimulationBinding {
        bool Enabled = false;
        bool RunFFT = false;
        bool RunWake = false;
        bool AllowAsyncCompute = false;
        bool CameraCut = false;
        uint64_t ViewKey = 0ull;
        uint32_t FFTResolution = 256u;
        uint32_t WakeResolution = 512u;
        float DeltaTime = 0.016f;
        float SimTime = 0.0f;
        float PrimaryWaterSurfaceY = 0.0f;
        float PrimarySwellAmp = 0.45f;
        float PrimarySwellWavelength = 32.0f;
        float PrimaryChoppiness = 0.65f;
        float FFTDomainMeters = 64.0f;
        float WakeWorldSpanMeters = 96.0f;
        glm::vec2 WindXZ{ 2.0f, 1.5f };

        RenderGraph::Resource FFTDisplacementRes = UINT32_MAX;
        RenderGraph::Resource FFTNormalJacobianRes = UINT32_MAX;
        RenderGraph::Resource WakeReadRes = UINT32_MAX;
        RenderGraph::Resource WakeWriteRes = UINT32_MAX;

        WaterSimulationFrameOutput PreparedTargets{};
        const RenderWorld* World = nullptr;
        uint32_t* DispatchCount = nullptr;
    };

    class WaterSimulationPass final : public IRenderPass {
    public:
        WaterSimulationPass() = default;
        ~WaterSimulationPass() override = default;

        const char* GetName() const override { return "WaterSimulation"; }

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);

        WaterSimulationFrameOutput EnsureAndPrepareViewTargets(
            uint64_t viewKey,
            uint32_t fftRes,
            uint32_t wakeRes,
            const glm::dvec3& viewOriginD,
            const glm::vec3& cameraRelPos,
            double wakeWorldSpanMeters,
            bool cameraCut,
            bool needFFT,
            bool needWake);

        void SetFrameInputs(WaterSimulationBinding binding) { m_Frame = std::move(binding); }
        void ClearFrameInputs() { m_Frame.reset(); }
        void RetireView(uint64_t viewKey) { m_ViewTargets.erase(viewKey); }
        void StampCompletion(RHI::RHICompletionToken token);

        bool IsInitialized() const { return m_Initialized; }
        uint32_t GetFFTRootDwords() const { return m_FFTRootDwords; }
        uint32_t GetWakeRootDwords() const { return m_WakeRootDwords; }

        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelines();

        bool m_Initialized = false;
        uint32_t m_FFTRootDwords = 0u;
        uint32_t m_WakeRootDwords = 0u;

        RHI::RHISampler m_PointSampler;
        RHI::RHIShaderBytecode m_FFTShader;
        RHI::RHIShaderBytecode m_ShallowWaveShader;
        RHI::RHIPipelineLayout m_FFTLayout;
        RHI::RHIPipelineLayout m_WakeLayout;
        nri::Pipeline* m_FFTPipeline = nullptr;
        nri::Pipeline* m_WakePipeline = nullptr;

        RHI::RHIDescriptorRing m_FFTRing;
        RHI::RHIDescriptorRing m_WakeRing;
        RHI::RHIBufferRing m_FFTConstantRing;
        RHI::RHIBufferRing m_WakeConstantRing;

        std::unordered_map<uint64_t, WaterSimulationViewTargets> m_ViewTargets;
        std::optional<WaterSimulationBinding> m_Frame;
        RHI::RHIBuffer* m_PreparedFFTCBuf = nullptr;
        RHI::RHIBuffer* m_PreparedWakeCBuf = nullptr;
        PassRecorder m_Recorder;
    };

} // namespace Kite::Passes
