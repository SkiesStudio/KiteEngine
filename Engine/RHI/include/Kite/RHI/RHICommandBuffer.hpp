#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIDevice.hpp>

#include <NRI.h>
#include <vector>
#include <cstdint>

#ifdef _WIN32
#undef min
#undef max
#endif

namespace Kite::RHI {

    class RHIBuffer;
    class RHIAccelerationStructure;
    struct RHIBottomLevelGeometryDesc;
    struct RHIStreamedBuffer;

    struct RHICommandCounters {
        uint32_t DrawCalls = 0;
        uint32_t IndirectDrawCalls = 0;
        uint32_t Dispatches = 0;
        uint64_t TrianglesSubmitted = 0;
        uint64_t PrimitivesSubmitted = 0;
    };

    class RHICommandBuffer {
    public:
        RHICommandBuffer() = default;
        KITE_API ~RHICommandBuffer();

        RHICommandBuffer(const RHICommandBuffer&) = delete;
        RHICommandBuffer& operator=(const RHICommandBuffer&) = delete;

        KITE_API RHICommandBuffer(RHICommandBuffer&& other) noexcept;
        KITE_API RHICommandBuffer& operator=(RHICommandBuffer&& other) noexcept;

        // Initialize with an existing command allocator (e.g. from RHISwapChain or external frame pool)
        KITE_API bool Init(nri::CommandAllocator* allocator);

        // Initialize and allocate an internal dedicated command allocator for this command buffer
        KITE_API bool Init(nri::Queue* queue = nullptr);

        // Shutdown and release NRI resources
        KITE_API void Shutdown();

        // Begin command recording (single-use command list)
        KITE_API bool Begin(nri::DescriptorPool* descriptorPool = nullptr);

        // End command recording
        KITE_API bool End();

        // Synchronization & Barriers
        KITE_API void PipelineBarrier(const RHIBarrierGroup& barrierGroup);
        KITE_API void TransitionTexture(nri::Texture* texture, RHIResourceLayout before, RHIResourceLayout after);
        KITE_API bool TransitionTexture(RHIResourceStateTracker& tracker, nri::Texture* texture, RHIResourceLayout targetLayout);
        KITE_API void TransitionBuffer(nri::Buffer* buffer, RHIAccess beforeAccess, RHIAccess afterAccess,
                              RHIPipelineStage beforeStage = RHIPipelineStage::AllCommands,
                              RHIPipelineStage afterStage = RHIPipelineStage::AllCommands);
        KITE_API bool TransitionBuffer(RHIResourceStateTracker& tracker, nri::Buffer* buffer, RHIAccess targetAccess, RHIPipelineStage targetStage);

        // Staging & Dynamic Streamer
        KITE_API void CopyStreamedData(class RHIStreamer& streamer, uint64_t copyBatch);
        KITE_API void CopyBuffer(nri::Buffer& dst, uint64_t dstOffset, const nri::Buffer& src, uint64_t srcOffset, uint64_t size);
        KITE_API void CopyTexture(nri::Texture& dst, const nri::TextureRegionDesc* dstRegion, const nri::Texture& src, const nri::TextureRegionDesc* srcRegion);
        KITE_API void ReadbackTextureToBuffer(nri::Buffer& dst, const nri::TextureDataLayoutDesc& layout, const nri::Texture& src, const nri::TextureRegionDesc& region);
        KITE_API void UploadBufferToTexture(nri::Texture& dst, const nri::TextureRegionDesc& region, const nri::Buffer& src, const nri::TextureDataLayoutDesc& layout);

        // Pipeline & Resource Binding
        KITE_API void SetPipeline(nri::Pipeline* pipeline);
        KITE_API void SetPipelineLayout(nri::BindPoint bindPoint, const RHIPipelineLayout& layout);
        KITE_API void SetDescriptorPool(nri::DescriptorPool* descriptorPool);
        KITE_API void SetDescriptorSet(nri::BindPoint bindPoint, uint32_t setIndex, nri::DescriptorSet* descriptorSet);
        KITE_API void SetRootConstants(uint32_t rootConstantIndex, const void* data, uint32_t size, nri::BindPoint bindPoint = nri::BindPoint::INHERIT);
        KITE_API void SetRootDescriptor(uint32_t rootDescriptorIndex, nri::Descriptor* descriptor, uint32_t offset = 0, nri::BindPoint bindPoint = nri::BindPoint::INHERIT);

        // Vertex & Index Buffer Binding
        KITE_API void SetVertexBuffers(uint32_t baseSlot, const nri::VertexBufferDesc* vertexBufferDescs, uint32_t count);
        KITE_API void SetVertexBuffer(uint32_t slot, const nri::Buffer* buffer, uint64_t offset = 0, uint32_t stride = 0);
        KITE_API void SetVertexBuffer(uint32_t slot, const RHIBuffer& buffer, uint64_t offset = 0, uint32_t stride = 0);
        KITE_API void SetIndexBuffer(const nri::Buffer* buffer, uint64_t offset, nri::IndexType indexType);
        KITE_API void SetIndexBuffer(const RHIBuffer& buffer, uint64_t offset, nri::IndexType indexType);

        // Viewport & Scissor Setup
        KITE_API void SetViewports(const nri::Viewport* viewports, uint32_t count);
        KITE_API void SetViewport(const nri::Viewport& viewport);
        KITE_API void SetScissors(const nri::Rect* rects, uint32_t count);
        KITE_API void SetScissor(const nri::Rect& rect);

        // Rendering Pass
        KITE_API void BeginRendering(const nri::RenderingDesc& renderingDesc);
        KITE_API void EndRendering();
        KITE_API void ClearAttachments(const nri::ClearAttachmentDesc* clearDescs, uint32_t clearDescNum, const nri::Rect* rects = nullptr, uint32_t rectNum = 0);
        KITE_API void ResolveTexture(nri::Texture* dstTexture, const nri::Texture* srcTexture, nri::ResolveOp resolveOp = nri::ResolveOp::AVERAGE);

        // Draw & Dispatch
        KITE_API void Draw(const nri::DrawDesc& drawDesc);
        KITE_API void Draw(uint32_t vertexNum, uint32_t instanceNum = 1, uint32_t baseVertex = 0, uint32_t baseInstance = 0);
        KITE_API void DrawIndexed(const nri::DrawIndexedDesc& drawIndexedDesc);
        KITE_API void DrawIndexed(uint32_t indexNum, uint32_t instanceNum = 1, uint32_t baseIndex = 0, int32_t baseVertex = 0, uint32_t baseInstance = 0);
        KITE_API void Dispatch(const nri::DispatchDesc& dispatchDesc);
        KITE_API void Dispatch(uint32_t x, uint32_t y = 1, uint32_t z = 1);

        // Indirect Draw & Dispatch
        KITE_API void DrawIndirect(const nri::Buffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride = sizeof(nri::DrawDesc), const nri::Buffer* countBuffer = nullptr, uint64_t countBufferOffset = 0);
        KITE_API void DrawIndirect(const RHIBuffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride = sizeof(nri::DrawDesc), const RHIBuffer* countBuffer = nullptr, uint64_t countBufferOffset = 0);
        KITE_API void DrawIndirect(const RHIStreamedBuffer& streamBuffer, uint32_t drawNum, uint32_t stride = sizeof(nri::DrawDesc));

        KITE_API void DrawIndexedIndirect(const nri::Buffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride = sizeof(nri::DrawIndexedDesc), const nri::Buffer* countBuffer = nullptr, uint64_t countBufferOffset = 0);
        KITE_API void DrawIndexedIndirect(const RHIBuffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride = sizeof(nri::DrawIndexedDesc), const RHIBuffer* countBuffer = nullptr, uint64_t countBufferOffset = 0);
        KITE_API void DrawIndexedIndirect(const RHIStreamedBuffer& streamBuffer, uint32_t drawNum, uint32_t stride = sizeof(nri::DrawIndexedDesc));

        KITE_API void DispatchIndirect(const nri::Buffer& buffer, uint64_t offset);
        KITE_API void DispatchIndirect(const RHIBuffer& buffer, uint64_t offset);
        KITE_API void DispatchIndirect(const RHIStreamedBuffer& streamBuffer);
        KITE_API bool DrawMeshTasks(uint32_t x, uint32_t y = 1, uint32_t z = 1);

        // Graph-validated indirect recording (zero mid-renderpass barriers; pre-pass buffer
        // barriers must already be declared and emitted via RenderGraph::BeginPass).
        KITE_API bool RecordDrawIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                uint32_t stride = sizeof(nri::DrawDesc),
                                const RHIBuffer* countBuffer = nullptr, uint64_t countOffset = 0);
        KITE_API bool RecordDrawIndexedIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                       uint32_t stride = sizeof(nri::DrawIndexedDesc),
                                       const RHIBuffer* countBuffer = nullptr, uint64_t countOffset = 0);
        KITE_API bool DrawMeshTasksIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum = 1,
                                   uint32_t stride = sizeof(nri::DrawMeshTasksDesc),
                                   const RHIBuffer* countBuffer = nullptr, uint64_t countOffset = 0);
        KITE_API bool RecordDispatchIndirect(const RHIBuffer& argBuffer, uint64_t argOffset = 0);

        // Ray Tracing Acceleration Structure & Pipeline Commands
        KITE_API bool BuildBottomLevelAccelerationStructure(RHIAccelerationStructure& dst,
                                                            std::span<const RHIBottomLevelGeometryDesc> geometries,
                                                            const RHIBuffer& scratchBuffer,
                                                            uint64_t scratchOffset = 0,
                                                            const RHIAccelerationStructure* srcForUpdate = nullptr);
        KITE_API bool BuildTopLevelAccelerationStructure(RHIAccelerationStructure& dst,
                                                         const RHIBuffer& instanceBuffer,
                                                         uint64_t instanceOffset,
                                                         uint32_t instanceCount,
                                                         const RHIBuffer& scratchBuffer,
                                                         uint64_t scratchOffset = 0,
                                                         const RHIAccelerationStructure* srcForUpdate = nullptr);
        KITE_API bool CopyAccelerationStructure(RHIAccelerationStructure& dst,
                                                const RHIAccelerationStructure& src,
                                                nri::CopyMode mode = nri::CopyMode::COMPACT);
        KITE_API bool WriteAccelerationStructureSizes(std::span<const RHIAccelerationStructure* const> srcAS,
                                                    nri::QueryPool& queryPool,
                                                    uint32_t queryOffset = 0);
        KITE_API bool DispatchRays(const nri::DispatchRaysDesc& desc);

        // Submission helper (submits this command buffer to the target queue)
        KITE_API bool Submit(nri::Queue* queue = nullptr, nri::Fence* waitFence = nullptr, uint64_t waitValue = 0, nri::Fence* signalFence = nullptr, uint64_t signalValue = 0);
        KITE_API bool SubmitAsync(RHICompletionToken& outToken, nri::Queue* queue = nullptr);

        // Batch submission helper (submits an array of recorded command buffers in a single atomic queue submit)
        KITE_API static bool SubmitBatch(const std::vector<RHICommandBuffer*>& commandBuffers,
                                nri::Queue* queue = nullptr,
                                nri::Fence* waitFence = nullptr, uint64_t waitValue = 0,
                                nri::Fence* signalFence = nullptr, uint64_t signalValue = 0);

        KITE_API static bool SubmitBatch(const nri::CommandBuffer* const* commandBuffers, uint32_t count,
                                nri::Queue* queue = nullptr,
                                nri::Fence* waitFence = nullptr, uint64_t waitValue = 0,
                                nri::Fence* signalFence = nullptr, uint64_t signalValue = 0);

        // Reset underlying command allocator for frame-to-frame recycling
        KITE_API bool Reset(bool waitForIdle = true);

        bool IsValid() const { return m_CommandBuffer && m_Lease.IsLive(); }
        bool IsRecording() const { return IsValid() && m_IsRecording && RHIDevice::Get().GetResources().IsRecording(m_Lease); }
        bool IsExecutable() const { return IsValid() && m_IsExecutable && RHIDevice::Get().GetResources().IsExecutable(m_Lease); }
        const RHICommandCounters& GetCounters() const { return m_Counters; }
        void ResetCounters() { m_Counters = {}; }
        RHIResourceLease AcquireLease() const { return m_Lease; }
        KITE_API bool KeepAlive(const RHIResourceLease& resource);
        // Retain the transitive resources referenced by a descriptor set and
        // transition them to shader-readable state for graph-backed passes.
        KITE_API bool DeclareDescriptorRead(const void* descriptor);

        nri::CommandBuffer* GetNative() const { return IsValid() ? m_CommandBuffer : nullptr; }
        operator nri::CommandBuffer*() const { return GetNative(); }
        nri::CommandAllocator* GetCommandAllocator() const { return IsValid() ? m_CommandAllocator : nullptr; }
        nri::Queue* GetQueue() const { return m_Queue; }
        RHIQueueType GetQueueType() const { return m_QueueType; }
        KITE_API static void SanitizeBarriersForQueue(RHIQueueType queueType,
                                                     std::vector<nri::GlobalBarrierDesc>& globals,
                                                     std::vector<nri::BufferBarrierDesc>& buffers,
                                                     std::vector<nri::TextureBarrierDesc>& textures);

    private:
        bool CanRecord() const { return IsRecording() && RHIDevice::Get().CanSubmit(); }
        KITE_API bool RetainNative(const void* native);
        KITE_API void TransitionRegion(nri::Texture* texture, RHIResourceLayout layout, const nri::TextureRegionDesc* region);
        KITE_API bool Publish();
        RHIResourceLease m_Lease;
        nri::CommandBuffer* m_CommandBuffer = nullptr;
        nri::CommandAllocator* m_CommandAllocator = nullptr;
        nri::Queue* m_Queue = nullptr;
        RHIQueueType m_QueueType = RHIQueueType::Graphics;
        bool m_OwnsAllocator = false;
        bool m_IsRecording = false;
        bool m_IsExecutable = false;
        bool m_NeedsRecreation = false;
        RHICommandCounters m_Counters{};
        std::vector<nri::GlobalBarrierDesc> m_ScratchGlobalBarriers;
        std::vector<nri::BufferBarrierDesc> m_ScratchBufferBarriers;
        std::vector<nri::TextureBarrierDesc> m_ScratchTextureBarriers;
        std::vector<nri::Texture*> m_ScratchReadTextures;
        std::vector<nri::Buffer*> m_ScratchReadBuffers;
        RHIBarrierGroup m_ScratchBarrierGroup;
    };

}
