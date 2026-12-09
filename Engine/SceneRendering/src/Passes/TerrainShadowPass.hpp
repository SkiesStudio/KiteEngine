#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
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
#include <optional>
#include <string>
#include <vector>

namespace Kite::Passes {

    struct alignas(256) RHITerrainShadowConstants {
        std::array<glm::mat4, 16> InvLightClipToWorld{};
        glm::vec4 AtlasOriginAndInvSpanXZ{ 0.0f };
        glm::vec4 AtlasSpanAndTexelXZ{ 1.0f };
        glm::vec4 HeightAndSpacing{ 0.0f };
        glm::vec4 DeformOriginAndInvSpan{ 0.0f };
        glm::vec4 RTProxyCenterAndRadius{ 0.0f, 0.0f, 128.0f, 33.0f };
        glm::uvec4 VSMConfig{ 0u, 128u, 16u, 0u };
        glm::uvec4 DirtyTileCountAndPad{ 0u, 8u, 0u, 0u };
        glm::vec4 Padding[2]{};
    };
    static_assert(sizeof(RHITerrainShadowConstants) == 1280, "RHITerrainShadowConstants must match HLSL CBV alignment");

    struct TerrainShadowBinding {
        bool Enabled = false;
        bool EnableVSMShadow = false;
        bool EnableRTProxy = false;
        bool HasDeformGrid = false;
        const RenderWorld* World = nullptr;
        VirtualShadowMapManager* VSMManager = nullptr;
        RHI::RHITexture* DeformGridTex = nullptr;
        RenderGraph::Resource DeformGridRes = UINT32_MAX;
        glm::vec2 DeformOriginRelXZ{ 0.0f };
        float DeformSpanMeters = 256.0f;
        uint32_t MaxRaySteps = 8u;
        std::vector<std::string> VSMAfterPasses;
        uint32_t* DispatchCount = nullptr;
    };

    struct TerrainRTProxyInfo {
        bool Valid = false;
        const RHI::RHIBuffer* VertexBuffer = nullptr;
        const RHI::RHIBuffer* IndexBuffer = nullptr;
        uint32_t VertexCount = 0u;
        uint32_t IndexCount = 0u;
        glm::vec3 CenterRel{ 0.0f };
        float RadiusMeters = 128.0f;
    };

    class TerrainShadowPass {
    public:
        static constexpr uint32_t kRTProxyGridDim = 33u;
        static constexpr uint32_t kRTProxyVertexCount = kRTProxyGridDim * kRTProxyGridDim;
        static constexpr uint32_t kRTProxyIndexCount = (kRTProxyGridDim - 1u) * (kRTProxyGridDim - 1u) * 6u;

        class VSMStagePass final : public IRenderPass {
        public:
            explicit VSMStagePass(TerrainShadowPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "TerrainShadowDepth"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
            void ResetRecorder() noexcept { m_Recorder.Reset(); }
        private:
            TerrainShadowPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        class RTProxyStagePass final : public IRenderPass {
        public:
            explicit RTProxyStagePass(TerrainShadowPass& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "TerrainRTProxyBuild"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;
            void ResetRecorder() noexcept { m_Recorder.Reset(); }
        private:
            TerrainShadowPass* m_Owner = nullptr;
            PassRecorder m_Recorder;
        };

        TerrainShadowPass();
        ~TerrainShadowPass() { Shutdown(); }

        TerrainShadowPass(const TerrainShadowPass&) = delete;
        TerrainShadowPass& operator=(const TerrainShadowPass&) = delete;

        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);
        bool IsInitialized() const noexcept { return m_Initialized; }

        void SetFrameInputs(TerrainShadowBinding binding);
        void ClearFrameInputs() noexcept;
        void StampCompletion(RHI::RHICompletionToken completion);

        VSMStagePass& VSMStage() noexcept { return m_VSMStage; }
        RTProxyStagePass& RTProxyStage() noexcept { return m_RTProxyStage; }
        TerrainRTProxyInfo GetRTProxyInfo() const noexcept;
        uint32_t GetRootDwords() const noexcept { return m_RootDwords; }

    private:
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreateLayoutAndBuffers();
        bool PrepareConstantsAndBindSpace1(const RenderPassContext& context,
                                           RHI::RHIDescriptorPool& pool,
                                           nri::DescriptorSet* s1Set,
                                           const RenderTerrainClipmap& tc,
                                           uint32_t dirtyTiles,
                                           RHI::RHIBuffer* cbTarget);
        bool DeclareSpace1Reads(RenderGraph& graph, const char* passName, const RenderTerrainClipmap& tc);
        bool EnsureFrameRingSlots();

        VSMStagePass m_VSMStage;
        RTProxyStagePass m_RTProxyStage;

        bool m_Initialized = false;
        uint64_t m_DeviceEpoch = 0ull;
        uint32_t m_RootDwords = 0u;
        bool m_FrameRingAcquired = false;

        RHI::RHIShaderBytecode m_CSVSMShadow;
        RHI::RHIShaderBytecode m_CSRTProxy;
        RHI::RHIPipelineLayout m_Layout;
        nri::Pipeline* m_VSMShadowPSO = nullptr;
        nri::Pipeline* m_RTProxyPSO = nullptr;

        RHI::RHISampler m_LinearClampSampler;
        RHI::RHISampler m_PointClampSampler;
        RHI::RHITexture m_FallbackRG16FTex;
        RHI::RHITexture m_FallbackVSMUIntTex;
        RHI::RHIBuffer m_FallbackUIntStructBuf;
        RHI::RHIBuffer m_FallbackRWFloat3Buf;

        RHI::RHIBuffer m_RTProxyVertexBuffer;
        RHI::RHIBuffer m_RTProxyIndexBuffer;
        RHI::RHIDescriptorRing m_DescRing;
        RHI::RHIBufferRing m_ConstantRing;
        RHI::RHIBufferRing m_VSMConstantRing;
        RHI::RHIBufferRing m_DirtyMetaRing;
        RHI::RHIBuffer* m_PreparedCB = nullptr;
        RHI::RHIBuffer* m_PreparedVSMCB = nullptr;
        RHI::RHIBuffer* m_PreparedDirtyMeta = nullptr;

        std::optional<TerrainShadowBinding> m_Frame;
        const RenderTerrainClipmap* m_ActiveClipmap = nullptr;
        const RenderTerrainClipmap* m_ActiveVSMClipmap = nullptr;
        glm::vec3 m_LastRTProxyCenterRel{ 0.0f };
        float m_LastRTProxyRadiusMeters = 128.0f;
        bool m_RTProxyReadyThisFrame = false;
        bool m_HasVSMClipmap = false;
    };

} // namespace Kite::Passes
