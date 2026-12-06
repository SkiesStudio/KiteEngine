#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace Kite {

    class RenderGraph;

    namespace RHI {
        class RHICommandBuffer;
        class RHIDevice;
    }

    /**
     * @brief M45-D1.2 GPU Octahedral Impostor Pass for distant tree/shrub canopies.
     *        Evaluates 2x2 blended 8x8 hemi-octahedral albedo, normal, and depth atlases
     *        with Bayer dithered LOD cross-fade and directional/subsurface lighting.
     */
    class FoliageImpostorPass {
    public:
        struct alignas(16) GPUImpostorInstance {
            glm::vec3 WorldPos{ 0.0f };
            float Scale = 1.0f;
            uint32_t GroundTintRGBA8 = 0xFFFFFFFFu;
            float PerInstanceRandom = 0.0f;
            float ImpostorFade = 1.0f;
            uint32_t Flags = 0u;
        };
        static_assert(sizeof(GPUImpostorInstance) == 32);

        KITE_API FoliageImpostorPass();
        KITE_API ~FoliageImpostorPass();
        FoliageImpostorPass(const FoliageImpostorPass&) = delete;
        FoliageImpostorPass& operator=(const FoliageImpostorPass&) = delete;

        KITE_API bool Init(RHI::RHIDevice& device);
        KITE_API void Shutdown();
        KITE_API void BeginFrame();

        KITE_API bool HasEligibleImpostors(const RenderWorld& world) const;
        KITE_API bool PrepareImpostors(const RenderWorld& world,
                                       const PerspectiveCamera& camera,
                                       const glm::vec3* camPosOverride = nullptr);
        KITE_API bool DeclareGraphReads(RenderGraph& graph, const char* passName, const RenderWorld& world);

        KITE_API bool RenderImpostors(RHI::RHICommandBuffer& cmd,
                                      const RenderWorld& world,
                                      const PerspectiveCamera& camera,
                                      std::span<const nri::Format> colorAttachmentFormats,
                                      nri::Format depthFormat,
                                      uint8_t sampleCount,
                                      bool reversedZ,
                                      uint32_t& outDrawCalls,
                                      uint32_t& outInstanceCount,
                                      const glm::mat4* viewProjOverride = nullptr,
                                      const glm::vec3* camPosOverride = nullptr);

    private:
        struct PreparedBatch {
            uint32_t InstanceOffset = 0u;
            uint32_t InstanceCount = 0u;
            float ScaleToZeroStart = 200.0f;
            float CullDistance = 250.0f;
            float DitherTransitionWidth = 8.0f;
            float BillboardRadius = 3.0f;
            nri::DescriptorSet* DescriptorSet = nullptr;
        };

        struct RingSlot {
            RHI::RHIBuffer InstanceBuffer;
            uint32_t InstanceCapacity = 0u;
            uint32_t InstanceWriteOffset = 0u;
            RHI::RHIDescriptorPool DescriptorPool;
            std::vector<nri::DescriptorSet*> Sets;
            uint32_t SetCursor = 0u;
        };

        nri::Pipeline* GetOrCreatePipeline(std::span<const nri::Format> colorFormats,
                                           nri::Format depthFormat,
                                           uint8_t sampleCount,
                                           bool reversedZ);
        bool EnsureRingSlotCapacity(RingSlot& slot, uint32_t requiredInstances);
        nri::DescriptorSet* AllocateOrReuseSet(RingSlot& slot);

        RHI::RHIDevice* m_Device = nullptr;
        RHI::RHIPipelineLayout m_PipelineLayout;
        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_FragmentShader;
        RHI::RHISampler m_LinearSampler;
        std::array<RingSlot, 3> m_Slots{};
        uint32_t m_RingIndex = 0u;
        std::unordered_map<uint64_t, nri::Pipeline*> m_Pipelines;
        std::vector<GPUImpostorInstance> m_UploadScratch;
        std::vector<PreparedBatch> m_PreparedBatches;
        bool m_Initialized = false;
    };

} // namespace Kite
