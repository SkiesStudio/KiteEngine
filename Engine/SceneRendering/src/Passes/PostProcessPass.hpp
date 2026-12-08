#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/TemporalService.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <array>
#include <filesystem>
#include <glm/mat4x4.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::Passes {
    struct SceneFrameState;
    struct PostProcessResources {
        RenderGraph::Resource SceneColor, SceneDepth, Output, HDR, FXAA;
        RenderGraph::Resource BloomInput, ExposureInput, ExposureHistogram, ExposureOutput;
        RenderGraph::Resource TAAColor, TAADepth, TAAVelocity, TAAReactive, TAAHistoryRead, TAAHistoryWrite;
        RenderGraph::Resource TAAHistoryDepth, TAAMotionPreviousDepth;
        std::array<RenderGraph::Resource, 6> Bloom;
        bool UseBloom = false, UseAutoExposure = false, UseTAA = false, UseVelocity = false, UseReactive = false;
        bool UseToneMap = false, UseFXAA = false, ResetExposure = false;
        bool ExplicitTargets = false;
        bool AutoExposureNeedsCopy = false;
        bool BloomNeedsCopy = true;
        bool TAANeedsSourceCopy = false;
        bool TAANeedsDepthCopy = true;
        bool TAACopyColorToScene = true;
        RenderGraph::Resource BloomOutput{}, TAAInput{}, TAADepthInput{}, ToneMapInput{};
        bool UseDOF = false, UseMotionBlur = false;
        bool DOFNeedsDepthCopy = false, MotionBlurNeedsDepthCopy = false;
        RenderGraph::Resource DOFInput{}, DOFDepth{}, DOFOutput{};
        RenderGraph::Resource MotionBlurInput{}, MotionBlurDepth{}, MotionBlurOutput{};
        AtmoDebugViewMode AtmoDebugView = AtmoDebugViewMode::None;
        RenderGraph::Resource AtmoTransLUT = UINT32_MAX;
        RenderGraph::Resource AtmoSkyViewLUT = UINT32_MAX;
        RenderGraph::Resource AtmoAerialLUT = UINT32_MAX;
        RenderGraph::Resource AtmoIBLCube = UINT32_MAX;
    };

    struct PostProcessRecordInputs {
        const SceneRenderSettings& Settings;
        const std::shared_ptr<RHI::RHIViewTargets>& Targets;
        const TemporalHistorySelection& TemporalSelection;
        const glm::mat4& ViewProjectionZO;
        const glm::mat4& UnjitteredViewProjectionZO;
        const glm::mat4& PreviousUnjitteredViewProjectionZO;
        nri::Texture* SceneTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* ColorTarget = nullptr;
        nri::Descriptor* ColorRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format ColorOutputFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0, Height = 0;
        uint32_t OutputWidth = 0, OutputHeight = 0;
        float JitterX = 0.0f, JitterY = 0.0f, DeltaTime = 0.0f;
        bool ResetAutoExposure = false;
        bool UseBloom = false, UseAutoExposure = false, UseTAA = false, UseVelocity = false, UseReactive = false;
        bool UseToneMap = false, UseFXAA = false;
        RHI::RHITexture* HistoryRead = nullptr, *HistoryWrite = nullptr;
        RHI::RHITexture* VelocityTexture = nullptr, *ReactiveTexture = nullptr;
        RHI::RHITexture* HistoryDepth = nullptr, *MotionPreviousDepth = nullptr;
        RHI::RHITexture* OpaqueColor = nullptr, *OpaqueDepth = nullptr;
        RHI::RHITexture* IntermediateHDRTarget = nullptr, *IntermediateFXAATarget = nullptr;
        nri::Texture* TAADepthTarget = nullptr;
        uint32_t& DispatchCount;
        uint32_t& DrawCallCount;
        bool ExplicitTargets = false;
        bool AutoExposureNeedsCopy = false;
        bool BloomNeedsCopy = true;
        bool TAANeedsSourceCopy = false;
        bool TAANeedsDepthCopy = true;
        bool TAACopyColorToScene = true;
        RHI::RHITexture* ExposureInputTarget = nullptr;
        RHI::RHITexture* BloomInputTarget = nullptr;
        RHI::RHITexture* BloomOutputTarget = nullptr;
        RHI::RHITexture* TAAInputTarget = nullptr;
        RHI::RHITexture* TAADepthInputTarget = nullptr;
        RHI::RHITexture* ToneMapInputTarget = nullptr;
        std::array<RHI::RHITexture*, 6> BloomTargets{};
        bool UseDOF = false, UseMotionBlur = false;
        bool DOFNeedsDepthCopy = false, MotionBlurNeedsDepthCopy = false;
        glm::mat4 ProjectionZO{1.0f};
        uint32_t FrameIndex = 0u;
        RHI::RHITexture* DOFInputTarget = nullptr;
        RHI::RHITexture* DOFDepthTarget = nullptr;
        RHI::RHITexture* DOFOutputTarget = nullptr;
        RHI::RHITexture* MotionBlurInputTarget = nullptr;
        RHI::RHITexture* MotionBlurDepthTarget = nullptr;
        RHI::RHITexture* MotionBlurOutputTarget = nullptr;
        RHI::RHITexture* AtmoTransLUTTarget = nullptr;
        RHI::RHITexture* AtmoSkyViewLUTTarget = nullptr;
        RHI::RHITexture* AtmoAerialLUTTarget = nullptr;
        RHI::RHITexture* AtmoIBLCubeTarget = nullptr;
    };

    struct PostProcessFrameBinding {
        PostProcessResources Resources;
        const SceneRenderSettings* Settings = nullptr;
        std::shared_ptr<RHI::RHIViewTargets> Targets;
        TemporalHistorySelection TemporalSelection{};
        glm::mat4 ViewProjectionZO{1.0f};
        glm::mat4 UnjitteredViewProjectionZO{1.0f};
        glm::mat4 PreviousUnjitteredViewProjectionZO{1.0f};
        nri::Texture* SceneTarget = nullptr;
        nri::Descriptor* SceneTargetRTV = nullptr;
        nri::Texture* ColorTarget = nullptr;
        nri::Descriptor* ColorRTV = nullptr;
        nri::Format SceneTargetFormat = nri::Format::RGBA8_UNORM;
        nri::Format ColorOutputFormat = nri::Format::RGBA8_UNORM;
        uint32_t Width = 0, Height = 0;
        uint32_t OutputWidth = 0, OutputHeight = 0;
        float JitterX = 0.0f, JitterY = 0.0f, DeltaTime = 0.0f;
        bool ResetAutoExposure = false;
        bool UseBloom = false, UseAutoExposure = false, UseTAA = false, UseVelocity = false, UseReactive = false;
        bool UseToneMap = false, UseFXAA = false;
        RHI::RHITexture* HistoryRead = nullptr, *HistoryWrite = nullptr;
        RHI::RHITexture* VelocityTexture = nullptr, *ReactiveTexture = nullptr;
        RHI::RHITexture* HistoryDepth = nullptr, *MotionPreviousDepth = nullptr;
        RHI::RHITexture* OpaqueColor = nullptr, *OpaqueDepth = nullptr;
        RHI::RHITexture* IntermediateHDRTarget = nullptr, *IntermediateFXAATarget = nullptr;
        nri::Texture* TAADepthTarget = nullptr;
        uint32_t* DispatchCount = nullptr;
        uint32_t* DrawCallCount = nullptr;
        SceneFrameState* FrameState = nullptr;
        bool ExplicitTargets = false;
        bool AutoExposureNeedsCopy = false;
        bool BloomNeedsCopy = true;
        bool TAANeedsSourceCopy = false;
        bool TAANeedsDepthCopy = true;
        bool TAACopyColorToScene = true;
        RHI::RHITexture* ExposureInputTarget = nullptr;
        RHI::RHITexture* BloomInputTarget = nullptr;
        RHI::RHITexture* BloomOutputTarget = nullptr;
        RHI::RHITexture* TAAInputTarget = nullptr;
        RHI::RHITexture* TAADepthInputTarget = nullptr;
        RHI::RHITexture* ToneMapInputTarget = nullptr;
        std::array<RHI::RHITexture*, 6> BloomTargets{};
        bool UseDOF = false, UseMotionBlur = false;
        bool DOFNeedsDepthCopy = false, MotionBlurNeedsDepthCopy = false;
        glm::mat4 ProjectionZO{1.0f};
        uint32_t FrameIndex = 0u;
        RHI::RHITexture* DOFInputTarget = nullptr;
        RHI::RHITexture* DOFDepthTarget = nullptr;
        RHI::RHITexture* DOFOutputTarget = nullptr;
        RHI::RHITexture* MotionBlurInputTarget = nullptr;
        RHI::RHITexture* MotionBlurDepthTarget = nullptr;
        RHI::RHITexture* MotionBlurOutputTarget = nullptr;
        RHI::RHITexture* AtmoTransLUTTarget = nullptr;
        RHI::RHITexture* AtmoSkyViewLUTTarget = nullptr;
        RHI::RHITexture* AtmoAerialLUTTarget = nullptr;
        RHI::RHITexture* AtmoIBLCubeTarget = nullptr;
    };

    class PostProcessPass final : public IRenderPass {
    public:
        PostProcessPass() = default;
        ~PostProcessPass() override { Shutdown(); }

        PostProcessPass(const PostProcessPass&) = delete;
        PostProcessPass& operator=(const PostProcessPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();

        bool IsInitialized() const {
            return m_Initialized && IsToneMappingReady() && IsFXAAReady();
        }
        bool IsAutoExposureReady() const {
            return m_AutoExposureClearPipeline != nullptr && m_AutoExposureHistogramPipeline != nullptr &&
                   m_AutoExposurePipeline != nullptr && m_AutoExposureHistogram.IsValid() &&
                   m_AutoExposureHistogram.GetUAV() != nullptr && m_AutoExposureHistogram.GetSRV() != nullptr;
        }
        bool IsBloomReady() const {
            return m_BloomComputePipeline != nullptr && m_BloomUpsamplePipelineHDR != nullptr &&
                   m_BloomApplyPipelineHDR != nullptr && m_BloomApplyPipelineSDR != nullptr &&
                   m_BloomDescriptorRing.IsValid();
        }
        bool IsTAAReady() const {
            return m_TAAPipelineLayout.IsValid() && m_TAAPipelineSDR != nullptr && m_TAAPipelineHDR != nullptr &&
                   m_TAALinearSampler.IsValid() && m_TAAPointSampler.IsValid();
        }
        bool IsDOFReady() const {
            return m_DOFPipelineLayout.IsValid() && m_DOFPipelineSDR != nullptr && m_DOFPipelineHDR != nullptr &&
                   m_DOFLinearSampler.IsValid() && m_DOFPointSampler.IsValid() && m_DOFDescriptorRing.IsValid();
        }
        bool IsMotionBlurReady() const {
            return m_MotionBlurPipelineLayout.IsValid() && m_MotionBlurPipelineSDR != nullptr && m_MotionBlurPipelineHDR != nullptr &&
                   m_MotionBlurLinearSampler.IsValid() && m_MotionBlurPointSampler.IsValid() && m_MotionBlurDescriptorRing.IsValid();
        }
        RHI::RHITexture* EnsureFallbackDOFTarget(uint32_t width, uint32_t height);
        RHI::RHITexture* EnsureFallbackMotionBlurTarget(uint32_t width, uint32_t height);
        bool IsToneMappingReady() const {
            return m_ToneMappingPipelineLayout.IsValid() && m_ToneMappingPipelineSDR != nullptr &&
                   m_ToneMappingPipelineHDR != nullptr && m_ToneMappingDescriptorRing.IsValid() &&
                   m_ToneMappingDescriptorRing.GetActiveSet(0) != nullptr && m_ToneMappingConstantRing.IsValid() &&
                   m_IdentityColorLUT.IsValid() && m_IdentityColorLUT.GetSRV() != nullptr;
        }

        static RHIToneMappingConstants BuildToneMappingConstants(const SceneRenderSettings& settings,
                                                                 bool useAutoExposure,
                                                                 bool hasColorLUT);

        bool SetColorGradingLUTFromCubeText(std::string_view cubeText, std::string* outError = nullptr);
        bool LoadColorGradingLUTFile(const std::filesystem::path& path, std::string* outError = nullptr);
        bool SyncColorGradingLUT(const std::string& path);
        void ClearColorGradingLUT();
        nri::Descriptor* GetActiveColorLUTSRV() const;
        bool HasCustomColorGradingLUT() const { return m_CustomColorLUT.IsValid(); }
        const std::string& GetLastColorLUTDiagnostic() const { return m_LastColorLUTDiagnostic; }
        bool IsFXAAReady() const {
            return m_FXAAPipelineLayout.IsValid() && m_FXAAPipelineSDR != nullptr &&
                   m_FXAAPipelineHDR != nullptr && m_FXAADescriptorRing.IsValid() &&
                   m_FXAADescriptorRing.GetActiveSet(0) != nullptr && m_FXAAConstantRing.IsValid();
        }
        void StampCompletion(RHI::RHICompletionToken token) {
            m_ToneMappingDescriptorRing.StampAllActiveInUse(token);
            m_FXAADescriptorRing.StampAllActiveInUse(token);
            m_BloomDescriptorRing.StampAllActiveInUse(token);
            m_AutoExposureDescriptorRing.StampAllActiveInUse(token);
            m_TAADescriptorRing.StampAllActiveInUse(token);
            m_DOFDescriptorRing.StampAllActiveInUse(token);
            m_MotionBlurDescriptorRing.StampAllActiveInUse(token);
            m_ToneMappingConstantRing.StampAllActiveInUse(token);
            m_FXAAConstantRing.StampAllActiveInUse(token);
        }

        RHI::RHITexture& GetAutoExposureHistogram() { return m_AutoExposureHistogram; }
        const RHI::RHITexture& GetAutoExposureHistogram() const { return m_AutoExposureHistogram; }

        bool PrepareTAADescriptorSet();
        bool PrepareTAADescriptors(nri::Descriptor* currentSRV,
                                   nri::Descriptor* depthSRV,
                                   nri::Descriptor* historyReadSRV,
                                   nri::Descriptor* velocitySRV,
                                   nri::Descriptor* reactiveSRV,
                                   nri::Descriptor* historyDepthSRV,
                                   nri::Descriptor* motionPrevDepthSRV);
        nri::DescriptorSet* GetTAADescriptorSet() const { return m_TAADescriptorRing.GetActiveSet(0); }

        nri::Pipeline* GetOrCreateBloomApplyPipeline(nri::Format colorFormat);
        nri::Pipeline* GetOrCreateTAAPipeline(nri::Format colorFormat);
        nri::Pipeline* GetOrCreateDOFPipeline(nri::Format colorFormat);
        nri::Pipeline* GetOrCreateMotionBlurPipeline(nri::Format colorFormat);
        nri::Pipeline* GetOrCreateToneMappingPipeline(nri::Format colorFormat);
        nri::Pipeline* GetOrCreateFXAAPipeline(nri::Format colorFormat);

        nri::Pipeline* GetToneMappingPipeline() const { return m_ToneMappingPipelineSDR; }
        nri::Pipeline* GetHDRToneMappingPipeline() const { return m_ToneMappingPipelineHDR; }
        RHI::RHIPipelineLayout& GetToneMappingPipelineLayout() { return m_ToneMappingPipelineLayout; }
        RHI::RHIBuffer& GetToneMappingConstantBuffer() { return m_ToneMappingConstantRing.GetActiveRef(); }

        nri::Pipeline* GetFXAAPipeline() const { return m_FXAAPipelineSDR; }
        nri::Pipeline* GetHDRFXAAPipeline() const { return m_FXAAPipelineHDR; }
        RHI::RHIPipelineLayout& GetFXAAPipelineLayout() { return m_FXAAPipelineLayout; }
        RHI::RHIBuffer& GetFXAAConstantBuffer() { return m_FXAAConstantRing.GetActiveRef(); }

        bool RenderToneMapping(RHI::RHICommandBuffer& cmd,
                               nri::Descriptor* inputHDR_SRV,
                               nri::Texture* outputTarget,
                               nri::Descriptor* outputRTV,
                               uint32_t width, uint32_t height,
                               nri::Format outFormat,
                               const RHIToneMappingConstants& constants,
                               RHI::RHIBuffer* frameConstants = nullptr,
                               nri::Descriptor* exposureSRV = nullptr,
                               nri::Descriptor* colorLUTSRV = nullptr,
                               nri::Descriptor* atmoTransSRV = nullptr,
                               nri::Descriptor* atmoSkyViewSRV = nullptr,
                               nri::Descriptor* atmoAerialSRV = nullptr,
                               nri::Descriptor* atmoIBLCubeSRV = nullptr);
        bool RenderFXAA(RHI::RHICommandBuffer& cmd,
                        nri::Descriptor* inputSRV,
                        nri::Texture* outputTarget,
                        nri::Descriptor* outputRTV,
                        uint32_t width, uint32_t height,
                        nri::Format outFormat,
                        const RHIFXAAConstants& constants,
                        nri::Descriptor* depthSRV = nullptr,
                        RHI::RHIBuffer* frameConstants = nullptr);

        const char* GetName() const override { return "PostProcessPass"; }
        void SetFrameInputs(const PostProcessFrameBinding& binding) { m_Frame = binding; }
        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        static void Declare(RenderGraph& graph, const PostProcessResources& resources);
        bool Record(RHI::RHICommandBuffer& commands,
                    const PostProcessRecordInputs& inputs,
                    PassRecorder& recorder);

    private:
        bool InitToneMapping(const RHI::RHIDevice& device);
        bool InitFXAA(const RHI::RHIDevice& device);
        bool InitBloom(const RHI::RHIDevice& device);
        bool InitAutoExposure(const RHI::RHIDevice& device);
        bool InitTAA(const RHI::RHIDevice& device);
        bool InitDOF(const RHI::RHIDevice& device);
        bool InitMotionBlur(const RHI::RHIDevice& device);

        // Tone Mapping
        RHI::RHIPipelineLayout m_ToneMappingPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_ToneMappingPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_ToneMappingPipelineHDR;
        RHI::RHIBufferRing m_ToneMappingConstantRing;
        RHI::RHIShaderBytecode m_ToneMappingVertexShader;
        RHI::RHIShaderBytecode m_ToneMappingPixelShader;
        RHI::RHISampler m_ToneMappingSampler;
        RHI::RHIDescriptorRing m_ToneMappingDescriptorRing;
        RHI::RHITexture m_IdentityColorLUT;
        RHI::RHITexture m_CustomColorLUT;
        std::shared_ptr<RHI::RHITexture> m_AtmoFallback2D;
        std::shared_ptr<RHI::RHITexture> m_AtmoFallback3D;
        std::shared_ptr<RHI::RHITexture> m_AtmoFallbackCube;
        std::string m_LoadedColorLUTPath;
        std::string m_LastColorLUTDiagnostic;
        bool m_HasProgrammaticColorLUT = false;

        // FXAA
        RHI::RHIPipelineLayout m_FXAAPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_FXAAPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_FXAAPipelineHDR;
        RHI::RHIBufferRing m_FXAAConstantRing;
        RHI::RHIShaderBytecode m_FXAAVertexShader;
        RHI::RHIShaderBytecode m_FXAAPixelShader;
        RHI::RHISampler m_FXAASampler;
        RHI::RHIDescriptorRing m_FXAADescriptorRing;

        // Bloom
        RHI::RHIPipelineLayout m_BloomComputePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_BloomComputePipeline;
        RHI::RHIPipelineLayout m_BloomApplyPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_BloomUpsamplePipelineHDR;
        RHI::RHIResourceRef<nri::Pipeline> m_BloomApplyPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_BloomApplyPipelineHDR;
        RHI::RHIShaderBytecode m_BloomComputeShader;
        RHI::RHIShaderBytecode m_BloomApplyVertexShader;
        RHI::RHIShaderBytecode m_BloomUpsamplePixelShader;
        RHI::RHIShaderBytecode m_BloomApplyPixelShader;
        RHI::RHISampler m_BloomSampler;
        RHI::RHIDescriptorRing m_BloomDescriptorRing;

        // Auto Exposure
        RHI::RHIPipelineLayout m_AutoExposureHistPipelineLayout;
        RHI::RHIPipelineLayout m_AutoExposurePipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_AutoExposureClearPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_AutoExposureHistogramPipeline;
        RHI::RHIResourceRef<nri::Pipeline> m_AutoExposurePipeline;
        RHI::RHITexture m_AutoExposureHistogram;
        RHI::RHIShaderBytecode m_AutoExposureClearShader;
        RHI::RHIShaderBytecode m_AutoExposureHistogramShader;
        RHI::RHIShaderBytecode m_AutoExposureComputeShader;
        RHI::RHISampler m_AutoExposureSampler;
        RHI::RHIDescriptorRing m_AutoExposureDescriptorRing;

        // TAA
        RHI::RHIPipelineLayout m_TAAPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_TAAPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_TAAPipelineHDR;
        RHI::RHIShaderBytecode m_TAAVertexShader;
        RHI::RHIShaderBytecode m_TAAPixelShader;
        RHI::RHISampler m_TAALinearSampler;
        RHI::RHISampler m_TAAPointSampler;
        RHI::RHIDescriptorRing m_TAADescriptorRing;

        // Bokeh Depth of Field
        RHI::RHIPipelineLayout m_DOFPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_DOFPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_DOFPipelineHDR;
        RHI::RHIShaderBytecode m_DOFVertexShader;
        RHI::RHIShaderBytecode m_DOFPixelShader;
        RHI::RHISampler m_DOFLinearSampler;
        RHI::RHISampler m_DOFPointSampler;
        RHI::RHIDescriptorRing m_DOFDescriptorRing;
        RHI::RHITexture m_FallbackDOFTarget;

        // Per-Object & Camera Motion Blur
        RHI::RHIPipelineLayout m_MotionBlurPipelineLayout;
        RHI::RHIResourceRef<nri::Pipeline> m_MotionBlurPipelineSDR;
        RHI::RHIResourceRef<nri::Pipeline> m_MotionBlurPipelineHDR;
        RHI::RHIShaderBytecode m_MotionBlurVertexShader;
        RHI::RHIShaderBytecode m_MotionBlurPixelShader;
        RHI::RHISampler m_MotionBlurLinearSampler;
        RHI::RHISampler m_MotionBlurPointSampler;
        RHI::RHIDescriptorRing m_MotionBlurDescriptorRing;
        RHI::RHITexture m_FallbackMotionBlurTarget;

        bool m_Initialized = false;
        std::optional<PostProcessFrameBinding> m_Frame;
        PassRecorder m_Recorder;
    };
}
