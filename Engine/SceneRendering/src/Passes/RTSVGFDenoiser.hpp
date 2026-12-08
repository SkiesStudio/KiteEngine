#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace Kite::Passes {

    enum class RTSVGFMode : uint8_t {
        ShadowMask = 0u,
        ReflectionRadiance = 1u
    };

    struct alignas(256) RTSVGFConstants {
        glm::mat4 InvViewProj{ 1.0f };
        glm::mat4 PrevViewProj{ 1.0f };
        glm::vec4 ScreenSize{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec4 Params{ 0.0f, 1.0f, 16.0f, 0.06f };      // mode, stepWidth, maxHistory, alphaMin
        glm::vec4 EdgeParams{ 0.03f, 32.0f, 0.0f, 0.0f };  // depthSigma, normalPow, hasVelocity, hasHistory
        glm::vec4 ProjLinearize{ 0.0f, 0.0f, 0.0f, 4.0f }; // P22, P23, P32, phiLuminance
        glm::vec4 ClampParams{ 1.5f, 0.08f, 0.75f, 0.0f }; // clampSigma, relZTol, normalDotMin, reserved
        glm::vec4 Reserved[3]{};
    };
    static_assert(sizeof(RTSVGFConstants) == 256, "RTSVGFConstants must be 256 bytes aligned");

    struct RTSVGFPassNames {
        std::string Temporal = "RTSVGFTemporal";
        std::string Atrous0 = "RTSVGFAtrous0";
        std::string Atrous1 = "RTSVGFAtrous1";
        std::string Atrous2 = "RTSVGFAtrous2";
    };

    struct RTSVGFDeclareInputs {
        RTSVGFPassNames Passes{};
        RenderGraph::Resource SceneDepth = UINT32_MAX;
        RenderGraph::Resource SceneNormal = UINT32_MAX;
        RenderGraph::Resource Velocity = UINT32_MAX;
        bool HasVelocity = false;
        RenderGraph::Resource ExternalRawSignal = UINT32_MAX;
        bool UseExternalRawSignal = false;
    };

    struct RTSVGFRecordInputs {
        uint64_t ViewKey = 0ull;
        RTSVGFMode Mode = RTSVGFMode::ShadowMask;
        RTSVGFPassNames Passes{};
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint64_t FrameIndex = 0ull;
        glm::mat4 InvViewProj{ 1.0f };
        glm::mat4 ProjectionZO{ 1.0f };
        glm::mat4 CurrentUnjitteredViewProj{ 1.0f };
        bool ResetHistory = false;
        float MaxHistoryFrames = 16.0f;
        float TemporalAlphaMin = 0.06f;
        float DepthSigma = 0.03f;
        float NormalPower = 32.0f;
        float PhiLuminance = 4.0f;
        float ClampSigma = 1.5f;
        const RHI::RHITexture* SceneDepth = nullptr;
        const RHI::RHITexture* SceneNormal = nullptr;
        const RHI::RHITexture* Velocity = nullptr;
        const RHI::RHITexture* ExternalRawSignal = nullptr;
        uint32_t* DispatchCount = nullptr;
    };

    /**
     * @brief Reusable M47 Wave 2 SVGF Spatiotemporal Variance-Guided Denoiser.
     * Owns per-view ping-pong temporal + 3-level A-Trous textures and shared SM 6.0 pipelines,
     * shared across RayTracedShadowPass (C1.1) and RayTracedReflectionPass (C1.2).
     */
    class RTSVGFDenoiser final {
    public:
        struct ViewState {
            RHI::RHITexture RawSignal;
            RHI::RHITexture SignalPing;
            RHI::RHITexture SignalPong;
            RHI::RHITexture MomentsPing;
            RHI::RHITexture MomentsPong;
            std::array<RHI::RHITexture, 2> HistorySignal;
            std::array<RHI::RHITexture, 2> HistoryMoments;
            std::array<RHI::RHITexture, 2> HistoryDepth;
            std::array<RHI::RHITexture, 2> HistoryNormal;
            glm::mat4 PrevUnjitteredViewProj{ 1.0f };
            uint64_t LastUsedFrame = 0ull;
            uint64_t Epoch = 0ull;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            uint32_t WriteIndex = 0u;
            bool HasValidHistory = false;
        };

        struct FrameResources {
            RenderGraph::Resource RawSignal = UINT32_MAX;
            RenderGraph::Resource ResolvedSignal = UINT32_MAX;
            RenderGraph::Resource ResolvedMoments = UINT32_MAX;
        };

        RTSVGFDenoiser() = default;
        ~RTSVGFDenoiser() { Shutdown(); }

        RTSVGFDenoiser(const RTSVGFDenoiser&) = delete;
        RTSVGFDenoiser& operator=(const RTSVGFDenoiser&) = delete;

        bool Init(const RHI::RHIDevice& device, std::string_view debugPrefix);
        void Shutdown();
        bool IsInitialized() const {
            return m_Initialized && m_TemporalPipeline != nullptr && m_AtrousPipeline != nullptr;
        }
        uint32_t GetRootSignatureDwords() const { return m_RootSignatureDwords; }

        ViewState* EnsureViewState(uint64_t viewKey, uint32_t width, uint32_t height, uint64_t frameIndex);
        FrameResources Declare(RenderGraph& graph, ViewState& view, const RTSVGFDeclareInputs& inputs) const;
        bool Prepare(PassRecorder& recorder, const RTSVGFPassNames& passes) const;
        bool Record(const RTSVGFRecordInputs& inputs, ViewState& view, PassRecorder& recorder);
        void StampCompletion(RHI::RHICompletionToken token);

        RHI::RHITexture* GetRawSignalTexture(uint64_t viewKey) const;
        RHI::RHITexture* GetResolvedSignalTexture(uint64_t viewKey) const;
        RHI::RHITexture* GetResolvedMomentsTexture(uint64_t viewKey) const;

    private:
        static constexpr size_t kMaxCachedViews = 8u;
        bool AllocateViewTextures(ViewState& state, uint32_t width, uint32_t height, uint64_t epoch);
        void EvictExcessViews();

        std::string m_DebugPrefix = "RTSVGF";
        RHI::RHIShaderBytecode m_TemporalShader{};
        RHI::RHIShaderBytecode m_AtrousShader{};
        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHISampler m_LinearSampler;
        RHI::RHIDescriptorRing m_DescriptorRing;
        nri::Pipeline* m_TemporalPipeline = nullptr;
        nri::Pipeline* m_AtrousPipeline = nullptr;
        std::unordered_map<uint64_t, ViewState> m_Views;
        uint32_t m_RootSignatureDwords = 0u;
        bool m_Initialized = false;
    };

} // namespace Kite::Passes
