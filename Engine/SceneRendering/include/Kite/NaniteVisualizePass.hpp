#pragma once

#include <Kite/Export.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kNaniteVisFlagHasAtomicOverdraw = 1u << 0;
    inline constexpr uint32_t kNaniteVisFlagShowBorders       = 1u << 1;
    inline constexpr uint32_t kNaniteVisFlagLinearOutput      = 1u << 2;
    inline constexpr uint32_t kNaniteVisFlagHasVSM            = 1u << 3;
    inline constexpr uint32_t kNaniteVisFlagHasDeformedArena  = 1u << 4;

    /// Byte-locked 128-byte constant buffer (`b0, space0` in `NaniteVisualize.hlsl`).
    struct alignas(16) NaniteVisualizeConstants {
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t Mode = 0u;
        uint32_t Flags = 0u;

        uint32_t DrawRecordCount = 0u;
        uint32_t SelectedClusterCount = 0u;
        uint32_t InstanceCount = 0u;
        uint32_t ArenaTotalBytes = 0u;

        uint32_t PageStateCount = 0u;
        uint32_t ClustersPerPage = 16u;
        float    OverdrawScale = 12.0f;
        float    BackgroundDim = 0.72f;

        glm::mat4 InvViewProjection{ 1.0f };

        uint32_t DeformedArenaTotalBytes = 0u;
        uint32_t VSMDirectionalViewCount = 0u;
        uint32_t VSMTotalViewCount = 0u;
        uint32_t VSMPageTableEntryCount = 0u;
    };
    static_assert(sizeof(NaniteVisualizeConstants) == 128, "NaniteVisualizeConstants must be 128 bytes");

    struct NaniteVisualizePassDesc {
        uint32_t FrameSlotCount = 3u;
        std::string DebugName = "NaniteVisualizePass";
    };

    struct NaniteVisualizeDispatchInputs {
        NaniteVisualizeMode Mode = NaniteVisualizeMode::None;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t DrawRecordCount = 0u;
        uint32_t SelectedClusterCount = 0u;
        uint32_t InstanceCount = 0u;
        uint32_t ArenaTotalBytes = 0u;
        uint32_t PageStateCount = 0u;
        uint32_t ClustersPerPage = 16u;
        float    OverdrawScale = 12.0f;
        float    BackgroundDim = 0.72f;
        bool     ShowBorders = true;
        bool     LinearOutput = false;
        glm::mat4 InvViewProjection{ 1.0f };
        uint32_t DeformedArenaTotalBytes = 0u;
        uint32_t VSMDirectionalViewCount = 0u;
        uint32_t VSMTotalViewCount = 0u;
        uint32_t VSMPageTableEntryCount = 0u;

        const RHI::RHITexture* VisBuffer = nullptr;            // Required R32_UINT SRV
        const RHI::RHITexture* OverdrawTexture = nullptr;      // Optional R32_UINT atomic overdraw SRV
        const RHI::RHITexture* SceneDepth = nullptr;           // Optional R32_FLOAT / D32_FLOAT SRV (t10, space8)
        const RHI::RHIBuffer*  VisDrawRecords = nullptr;       // Optional StructuredBuffer<VisDrawRecord>
        const RHI::RHIBuffer*  SelectedClusters = nullptr;     // Optional StructuredBuffer<GPUSelectedCluster>
        const RHI::RHIBuffer*  GeometryArena = nullptr;        // Optional ByteAddressBuffer
        const RHI::RHIBuffer*  Instances = nullptr;            // Optional StructuredBuffer<GPUInstanceData>
        const RHI::RHIBuffer*  PageStates = nullptr;           // Optional StructuredBuffer<uint>
        const RHI::RHIBuffer*  DeformedArena = nullptr;        // Optional ByteAddressBuffer (t7, space8)
        const RHI::RHIBuffer*  VGPagePool = nullptr;           // Optional ByteAddressBuffer (t11, space8)
        const RHI::RHIBuffer*  VSMPageTable = nullptr;         // Optional StructuredBuffer<uint> (t8, space8)
        const RHI::RHIBuffer*  VSMViews = nullptr;             // Optional StructuredBuffer<VSMViewDesc> (t9, space8)

        const RHI::RHITexture* TargetColor = nullptr;          // Used when TargetColorRTVOverride is null
        nri::Descriptor*       TargetColorRTVOverride = nullptr;
        nri::Format            TargetColorFormat = nri::Format::RGBA8_UNORM;
    };

    /**
     * @brief M26-F1.1 Fullscreen Nanite Virtual Geometry diagnostic visualizer pass.
     *        Consumes `R32_UINT` VisBuffer + `GPUSelectedCluster` / `VisDrawRecord` / `GeometryArena` / `PageStates`
     *        in `space8` and composites false-color diagnostic modes onto the scene color target.
     */
    class NaniteVisualizePass {
    public:
        NaniteVisualizePass() = default;
        KITE_API ~NaniteVisualizePass();

        NaniteVisualizePass(const NaniteVisualizePass&) = delete;
        NaniteVisualizePass& operator=(const NaniteVisualizePass&) = delete;

        KITE_API bool Init(const NaniteVisualizePassDesc& desc = {});
        KITE_API void Shutdown();
        KITE_API bool IsValid() const;

        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RootSignatureValidationResult& GetLayoutValidation() const { return m_LayoutValidation; }
        uint32_t GetActiveSlotIndex() const { return static_cast<uint32_t>(m_ActiveSlot); }

        KITE_API bool BeginFrame();
        KITE_API bool Prepare(const NaniteVisualizeDispatchInputs& inputs);

        KITE_API bool DeclarePass(RenderGraph& graph,
                                  std::string_view passName,
                                  RenderGraph::Resource visBufferRes,
                                  RenderGraph::Resource targetColorRes,
                                  const NaniteVisualizeDispatchInputs& inputs,
                                  RenderGraph::Resource overdrawRes = UINT32_MAX,
                                  std::vector<std::string> dependencies = {}) const;

        KITE_API bool DeclareReads(RenderGraph& graph,
                                   std::string_view passName,
                                   const NaniteVisualizeDispatchInputs& inputs) const;

        KITE_API bool Record(RHI::RHICommandBuffer& commands,
                             const NaniteVisualizeDispatchInputs& inputs,
                             bool manageRenderingPass = true);

        KITE_API void StampCompletion(RHI::RHICompletionToken token);

    private:
        struct SlotResources {
            RHI::RHIBuffer ConstantsBuffer;
            nri::DescriptorSet* Space8Set = nullptr;
        };

        bool CreatePipeline();
        bool InitFallbacks();
        bool InitSlots();
        nri::Pipeline* GetOrCreatePipeline(nri::Format colorFormat);

        NaniteVisualizePassDesc m_Desc{};
        std::string m_Diagnostic;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_Prepared = false;
        size_t m_ActiveSlot = 0u;

        RootSignatureValidationResult m_LayoutValidation{};
        RHI::RHIPipelineLayout m_Layout;
        RHI::RHIShaderBytecode m_VS;
        RHI::RHIShaderBytecode m_PS;
        std::unordered_map<uint32_t, nri::Pipeline*> m_PSOs;

        RHI::RHIDescriptorRing m_DescriptorRing;
        std::vector<SlotResources> m_Slots;

        RHI::RHITexture m_DummyOverdrawTex;
        RHI::RHITexture m_DummySceneDepthTex;
        RHI::RHIBuffer  m_DummyVisDrawRecBuf;
        RHI::RHIBuffer  m_DummySelectedClusterBuf;
        RHI::RHIBuffer  m_DummyArenaBuf;
        RHI::RHIBuffer  m_DummyInstanceBuf;
        RHI::RHIBuffer  m_DummyPageStateBuf;
        RHI::RHIBuffer  m_DummyVSMPageTableBuf;
        RHI::RHIBuffer  m_DummyVSMViewsBuf;

        RHI::RHIResourceLease m_ActiveVisBufferLease;
        RHI::RHIResourceLease m_ActiveOverdrawLease;
        RHI::RHIResourceLease m_ActiveSceneDepthLease;
        RHI::RHIResourceLease m_ActiveDrawRecLease;
        RHI::RHIResourceLease m_ActiveSelectedClusterLease;
        RHI::RHIResourceLease m_ActiveArenaLease;
        RHI::RHIResourceLease m_ActiveInstancesLease;
        RHI::RHIResourceLease m_ActivePageStatesLease;
        RHI::RHIResourceLease m_ActiveDeformedArenaLease;
        RHI::RHIResourceLease m_ActiveVGPagePoolLease;
        RHI::RHIResourceLease m_ActiveVSMPageTableLease;
        RHI::RHIResourceLease m_ActiveVSMViewsLease;
    };

} // namespace Kite
