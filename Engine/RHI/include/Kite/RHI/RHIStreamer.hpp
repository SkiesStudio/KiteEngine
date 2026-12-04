#pragma once
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <NRI.h>
#include <Extensions/NRIStreamer.h>

#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>
#include <string>
#include <memory>

#ifdef _WIN32
#undef min
#undef max
#endif

namespace Kite::RHI {

    class RHICommandBuffer;

    // Identifier for a batch of destination copy requests scoped to an RHIStreamer (0 is invalid)
    using RHICopyBatch = uint64_t;

    struct RHIStreamerDesc {
        // Statically allocated ring-buffer for dynamic uniforms / constants
        RHIMemoryLocation ConstantMemoryLocation = RHIMemoryLocation::HostUpload;
        uint64_t ConstantBufferSize = 16 * 1024 * 1024; // 16 MB ring buffer for uniform constants

        // Dynamically grown ring-buffer for staging uploads, immediate drawing, and indirect arguments
        RHIMemoryLocation DynamicMemoryLocation = RHIMemoryLocation::HostUpload;
        RHIBufferUsage DynamicBufferUsage = RHIBufferUsage::Vertex | RHIBufferUsage::Index | RHIBufferUsage::ShaderResource | RHIBufferUsage::Argument;
        uint32_t QueuedFrameNum = 3; // Frames-in-flight (matches swapchain synchronization)

        // Statically allocated read/write ring-buffer for generic CPU data
        uint64_t HostDataCapacity = 4 * 1024 * 1024; // 4 MB CPU host data ring
    };

    struct RHIStreamedBuffer {
        nri::Buffer* Buffer = nullptr;
        uint64_t Offset = 0;

        bool IsValid() const { return Buffer != nullptr; }
        operator bool() const { return IsValid(); }
    };

    struct RHIStreamChunk {
        const void* Data = nullptr;
        uint64_t Size = 0;
    };

    struct RHIStreamTextureDesc {
        const void* Data = nullptr;
        uint32_t DataRowPitch = 0;
        uint32_t DataSlicePitch = 0;

        RHICopyBatch CopyBatch = 0;
        nri::Texture* DstTexture = nullptr;

        uint16_t MipOffset = 0;
        uint16_t LayerOffset = 0;
        uint32_t X = 0;
        uint32_t Y = 0;
        uint32_t Z = 0;
        uint32_t Width = 0;  // 0 = full texture mip width (WHOLE_SIZE)
        uint32_t Height = 0; // 0 = full texture mip height (WHOLE_SIZE)
        uint32_t Depth = 1;
    };

    class RHIStreamer {
    public:
        RHIStreamer() = default;
        KITE_API ~RHIStreamer();

        RHIStreamer(const RHIStreamer&) = delete;
        RHIStreamer& operator=(const RHIStreamer&) = delete;

        KITE_API RHIStreamer(RHIStreamer&& other) noexcept;
        KITE_API RHIStreamer& operator=(RHIStreamer&& other) noexcept;

        // Initialize streamer with active RHIDevice singleton
        KITE_API bool Init(const RHIStreamerDesc& desc = RHIStreamerDesc());

        // Initialize streamer with custom RHIDevice
        KITE_API bool Init(RHIDevice& device, const RHIStreamerDesc& desc = RHIStreamerDesc());

        // Release streamer resources
        KITE_API void Shutdown();

        bool IsValid() const { return m_Streamer && m_Lease.IsLive(); }
        nri::Streamer* GetNative() const { return IsValid() ? m_Streamer : nullptr; }
        operator nri::Streamer*() const { return GetNative(); }
        RHIResourceLease AcquireLease() const { return m_Lease; }
        const RHIStreamerDesc& GetDesc() const { return m_Desc; }

        // Statically allocated constant ring-buffer
        KITE_API nri::Buffer* GetConstantBuffer() const;

        // Returns a byte offset, or UINT32_MAX under pressure. Never wraps onto
        // ranges returned in the current frame; EndFrame requires checked drain.
        KITE_API uint32_t StreamConstantData(const void* data, uint32_t size);

        template <typename T>
        uint32_t StreamConstant(const T& val) {
            return StreamConstantData(&val, static_cast<uint32_t>(sizeof(T)));
        }

        // Streams CPU data into bounded, append-only blocks valid until EndFrame.
        KITE_API void* StreamHostData(const void* data, uint64_t size, uint32_t alignment = 16);

        // Begin a batch of destination copy requests (consumed by CmdCopyStreamedData)
        KITE_API RHICopyBatch BeginCopyBatch();

        // Stream data to dynamic ring buffer for immediate drawing/binding without copy
        KITE_API RHIStreamedBuffer StreamBufferData(const void* data, uint64_t size, uint32_t alignment = 16);

        // Stream data into dynamic staging buffer and enqueue copy to destination buffer in copyBatch
        KITE_API RHIStreamedBuffer StreamBufferUpload(RHICopyBatch copyBatch, nri::Buffer* dstBuffer, uint64_t dstOffset, const void* data, uint64_t size, uint32_t alignment = 16);
        KITE_API RHIStreamedBuffer StreamBufferUpload(RHICopyBatch copyBatch, RHIBuffer& dstBuffer, uint64_t dstOffset, const void* data, uint64_t size, uint32_t alignment = 16);

        // Stream multiple data chunks concatenated into dynamic staging buffer and enqueue copy
        KITE_API RHIStreamedBuffer StreamBufferUploadChunks(RHICopyBatch copyBatch, nri::Buffer* dstBuffer, uint64_t dstOffset, const std::vector<RHIStreamChunk>& chunks, uint32_t alignment = 16);
        KITE_API RHIStreamedBuffer StreamBufferUploadChunks(RHICopyBatch copyBatch, RHIBuffer& dstBuffer, uint64_t dstOffset, const std::vector<RHIStreamChunk>& chunks, uint32_t alignment = 16);

        // Stream texture mipmap/subresource data into staging ring buffer and enqueue copy
        KITE_API static RHIStreamTextureDesc MakeStreamTextureDesc(RHICopyBatch copyBatch,
                                                          const RHITexture& dstTexture,
                                                          uint16_t mipLevel,
                                                          uint16_t arrayLayer,
                                                          const void* data,
                                                          uint32_t width = 0,
                                                          uint32_t height = 0,
                                                          uint32_t depth = 1);
        KITE_API RHIStreamedBuffer StreamTextureData(const RHIStreamTextureDesc& desc);
        KITE_API RHIStreamedBuffer StreamTextureMip(RHICopyBatch copyBatch,
                                           const RHITexture& dstTexture,
                                           uint16_t mipLevel,
                                           uint16_t arrayLayer,
                                           const void* data);

        // Record copies of all batched staging requests into command buffer (destinations must be in CopyDest state)
        KITE_API void CmdCopyStreamedData(nri::CommandBuffer& cmdBuffer, RHICopyBatch copyBatch);
        KITE_API void CmdCopyStreamedData(RHICommandBuffer& cmdBuffer, RHICopyBatch copyBatch);

        // Must be called once at the end of every frame (advances ring buffer slot & recycles garbage)
        KITE_API bool EndFrame();

        // Non-blocking check whether at least one internal NRIStreamer frame ring slot is available.
        KITE_API bool CanEndFrameAsync() const;

        // Non-blocking frame advance gated by RHICompletionToken (never calls WaitIdle).
        // Returns false under backpressure if all QueuedFrameNum ring slots are still in flight on GPU.
        KITE_API bool EndFrameAsync(RHICompletionToken submittedFrameToken);

    private:
        bool Build(RHIDevice& device, const RHIStreamerDesc& desc);
        bool RegisterBuffer(nri::Buffer* buffer) const;
        RHIResourceLease m_Lease;
        mutable std::unordered_map<nri::Buffer*, RHIResourceLease> m_Backings;
        std::unordered_map<RHICopyBatch, std::vector<RHIResourceLease>> m_CopyResources;
        nri::Streamer* m_Streamer = nullptr;
        RHIStreamerDesc m_Desc;
        RHIDevice* m_Device = nullptr;
        uint64_t m_ConstantEnd = 0, m_HostUsed = 0;
        bool m_CanWrapConstants = true;
        std::vector<std::unique_ptr<unsigned char[]>> m_HostBlocks;
        std::deque<RHICompletionToken> m_InFlightFrameTokens;
    };

}
