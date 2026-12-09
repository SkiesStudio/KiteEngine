#pragma once

#include "PassShaderUtils.hpp"
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <unordered_map>

namespace Kite::Passes {

    struct alignas(256) RHITerrainDeformConstants {
        glm::vec4 GridOriginAndSpan{ 0.0f };    // xy = GridOriginRelXZ, z = GridWorldSpan, w = bitcast(Resolution)
        glm::ivec4 ScrollAndStampMeta{ 0 };     // xy = ScrollDeltaTexels, z = StampCount, w = ResetGrid
        glm::vec4 ClampAndDecay{ -24.0f, 8.0f, 1.0f, 0.0f };
        glm::uvec4 ControlFlags{ 0u };
        glm::vec4 Padding[12]{};
    };
    static_assert(sizeof(RHITerrainDeformConstants) == 256, "RHITerrainDeformConstants must be 256B aligned");

    struct TerrainDeformStampGPU {
        glm::vec3 Position{ 0.0f };
        float     RadiusMeters = 1.0f;
        glm::vec3 PrevPosition{ 0.0f };
        float     DepthDeltaMeters = 0.0f;
        float     RimHeightMeters = 0.0f;
        float     ScorchOrMudFactor = 0.0f;
        uint32_t  Kind = 0u;
        uint32_t  Flags = 0u;
    };
    static_assert(sizeof(TerrainDeformStampGPU) == 48, "TerrainDeformStampGPU must be 48B");

    struct TerrainDeformationFrameOutput {
        RHI::RHITexture* DeformWriteTex = nullptr;
        RHI::RHITexture* DeformPrevReadTex = nullptr;
        glm::vec2 GridOriginRelXZ{ 0.0f };
        glm::vec2 PrevGridOriginRelXZ{ 0.0f };
        int32_t ScrollDeltaTexelsX = 0;
        int32_t ScrollDeltaTexelsZ = 0;
        float GridWorldSpan = 128.0f;
        uint32_t Resolution = 1024u;
        bool HasPrevGrid = false;
        bool ResetGrid = false;
    };

    struct TerrainDeformationBinding {
        bool Enabled = false;
        bool AllowAsyncCompute = false;
        bool CameraCut = false;
        uint64_t ViewKey = 0;
        uint32_t Resolution = 1024u;
        float GridWorldSpan = 128.0f;
        glm::vec2 GridOriginRelXZ{ 0.0f };
        int32_t ScrollDeltaTexelsX = 0;
        int32_t ScrollDeltaTexelsZ = 0;
        bool ResetGrid = false;
        uint32_t* ActiveStampCountOut = nullptr;
        RenderGraph::Resource DeformReadRes = UINT32_MAX;
        RenderGraph::Resource DeformWriteRes = UINT32_MAX;
        TerrainDeformationFrameOutput PreparedTargets{};
        const RenderWorld* World = nullptr;
        uint32_t* DispatchCount = nullptr;
    };

    class TerrainDeformationPass final : public IRenderPass {
    public:
        static constexpr uint32_t kDefaultResolution = 1024u;
        static constexpr uint32_t kMaxGPUStampsPerDispatch = 512u;
        static constexpr size_t   kMaxStampCacheEntries = 4096u;

        TerrainDeformationPass() = default;
        ~TerrainDeformationPass() override { Shutdown(); }

        const char* GetName() const override { return "TerrainDeformation"; }
        bool Init(const RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(const RHI::RHIDevice& device);
        bool IsInitialized() const noexcept { return m_Initialized; }
        uint32_t GetRootDwords() const noexcept { return m_RootDwords; }

        void RetireView(uint64_t viewKey);

        TerrainDeformationFrameOutput EnsureAndPrepareViewTargets(
            uint64_t viewKey,
            uint32_t resolution,
            const glm::dvec3& viewOriginD,
            const glm::vec3& cameraRelPos,
            double coverageMeters,
            bool cameraCut);

        void SetFrameInputs(TerrainDeformationBinding binding);
        void ClearFrameInputs() noexcept;
        void StampCompletion(RHI::RHICompletionToken completion);

        RenderPassResult Configure(const RenderPassContext& context) override;
        void Declare(RenderGraph& graph) override;
        RenderPassResult Prepare(const RenderPassContext& context) override;
        RenderPassResult Record(const RenderPassContext& context) override;
        void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

    private:
        struct ViewTargetState {
            std::array<std::unique_ptr<RHI::RHITexture>, 2> DeformGrid;
            uint32_t WriteIndex = 0u;
            bool HasInitializedGrid = false;
            glm::dvec2 AbsOriginXZ{ 0.0 };
            double CoverageMeters = 128.0;
            uint64_t DeviceEpoch = 0ull;
            std::unordered_map<uint64_t, uint64_t> AppliedStampSignatures;
            std::deque<uint64_t> AppliedStampOrder;
        };

        void UpdateMemoryTelemetry() const;
        bool CompileShaders(const RHI::RHIDevice& device);
        bool CreatePipelineAndRings();
        std::vector<TerrainDeformStampGPU> BuildPendingStampsForView(
            const TerrainDeformationBinding& f,
            ViewTargetState* viewState);

        PassRecorder m_Recorder;
        RHI::RHIShaderBytecode m_DeformCS;
        RHI::RHIPipelineLayout m_Layout;
        nri::Pipeline* m_Pipeline = nullptr;
        RHI::RHIDescriptorRing m_DescRing;
        RHI::RHIBufferRing m_ConstantRing;
        RHI::RHIBufferRing m_StampRing;
        RHI::RHITexture m_FallbackRG16FTex;

        RHI::RHIBuffer* m_PreparedCB = nullptr;
        RHI::RHIBuffer* m_PreparedStampBuf = nullptr;
        std::vector<TerrainDeformStampGPU> m_PreparedStamps;
        std::unordered_map<uint64_t, ViewTargetState> m_ViewTargets;
        std::optional<TerrainDeformationBinding> m_Frame;
        uint32_t m_RootDwords = 0u;
        bool m_Initialized = false;
    };

} // namespace Kite::Passes
