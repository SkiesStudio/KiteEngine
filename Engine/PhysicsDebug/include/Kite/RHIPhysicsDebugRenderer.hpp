#pragma once

#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>

#include <Jolt/Jolt.h>
#ifdef JPH_DEBUG_RENDERER
#include <Jolt/Renderer/DebugRenderer.h>
#include <Jolt/Renderer/DebugRendererSimple.h>
#endif

#include <glm/glm.hpp>
#include <vector>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace Kite {

    // =========================================================================
    // Vertex Format for Physics Line Wireframe Rendering (28 Bytes)
    // =========================================================================
    struct RHIDebugLineVertex {
        glm::vec3 Position = glm::vec3(0.0f); // 12 bytes
        glm::vec4 Color    = glm::vec4(1.0f); // 16 bytes -> Total 28 bytes
    };
    static_assert(sizeof(RHIDebugLineVertex) == 28, "RHIDebugLineVertex must be exactly 28 bytes!");

    // =========================================================================
    // Constant Buffer for Physics Debug Rendering (256 Bytes Hardware Aligned)
    // =========================================================================
    struct alignas(256) RHIPhysicsDebugConstants {
        glm::mat4 ViewProjection  = glm::mat4(1.0f); // 64 bytes (offset 0)
        glm::vec4 DepthBiasParams = glm::vec4(0.0001f, 1.0f, 0.0f, 0.0f); // 16 bytes (offset 64)
        glm::vec4 Reserved[11]{};                    // 176 bytes padding -> total 256 bytes (offset 80..256)
    };
    static_assert(sizeof(RHIPhysicsDebugConstants) == 256, "RHIPhysicsDebugConstants must be exactly 256 bytes (256-byte aligned)!");

    namespace Internal {
        struct JoltInitHelper {
            JoltInitHelper();
        };
    }

    // =========================================================================
    // RHIPhysicsDebugRenderer: Modern Cross-API Jolt Debug Wireframe Renderer
    // =========================================================================
    class RHIPhysicsDebugRenderer : private Internal::JoltInitHelper {
    public:
        static constexpr uint32_t INITIAL_VERTEX_CAPACITY = 100000; // Initial per-slot capacity (50,000 segments)
        static constexpr uint32_t MAX_VERTICES_PER_BATCH = 4000000; // Dynamic growth ceiling (2,000,000 segments)

        KITE_API RHIPhysicsDebugRenderer();
        KITE_API ~RHIPhysicsDebugRenderer();

        RHIPhysicsDebugRenderer(const RHIPhysicsDebugRenderer&) = delete;
        RHIPhysicsDebugRenderer& operator=(const RHIPhysicsDebugRenderer&) = delete;

        // Lifecycle
        bool Init(RHI::RHIDevice& device = RHI::RHIDevice::Get());
        void Shutdown();

        bool IsInitialized() const { return m_Initialized; }
        bool IsValid() const { return m_Initialized; }
        bool PrepareFrameSlot();
        void StampCompletion(RHI::RHICompletionToken token) {
            if (token && m_ActiveBufferSlot < m_BufferSlots.size()) {
                m_BufferSlots[m_ActiveBufferSlot].LastUsedToken = token;
            }
        }

        // Frame Batching Lifecycle
        void Begin(const glm::vec3& cameraPos,
                   const glm::mat4& viewProj,
                   nri::Format colorFormat = nri::Format::RGBA8_UNORM,
                   nri::Format depthFormat = nri::Format::D32_SFLOAT,
                   uint8_t sampleCount = 1,
                   bool depthTest = true,
                   float depthBias = 0.0001f,
                   float alphaMultiplier = 1.0f);

        bool Flush(RHI::RHICommandBuffer& cmd);
        bool End(RHI::RHICommandBuffer& cmd);
        bool UploadPreparedBatch();
        bool RecordPreparedBatch(RHI::RHICommandBuffer& cmd);
        uint32_t GetPreparedVertexCount() const { return m_PreparedVertexCount; }
        uint32_t GetDroppedVertexCount() const { return m_DroppedVertexCount; }
        uint32_t GetActiveSlotVertexCapacity() const {
            return m_ActiveBufferSlot < m_BufferSlots.size()
                ? m_BufferSlots[m_ActiveBufferSlot].VertexCapacity
                : INITIAL_VERTEX_CAPACITY;
        }

        KITE_API void Clear();

#ifdef JPH_DEBUG_RENDERER
        // Serializes and restores JPH::DebugRenderer::sInstance so multiple viewports coexist safely.
        class ScopedJoltBridge;
        void DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor);
        void DrawTriangle(JPH::RVec3Arg inV1, JPH::RVec3Arg inV2, JPH::RVec3Arg inV3, JPH::ColorArg inColor,
                          JPH::DebugRenderer::ECastShadow inCastShadow = JPH::DebugRenderer::ECastShadow::Off);
        void DrawText3D(JPH::RVec3Arg inPosition, const std::string_view& inString, JPH::ColorArg inColor, float inHeight);
#endif

        // Geometry Primitive Helpers
        KITE_API void DrawLineSegment(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, bool depthTest = true);
        void DrawBox(const glm::vec3& min, const glm::vec3& max, const glm::vec4& color, bool depthTest = true);
        void DrawOrientedBox(const glm::mat4& transform, const glm::vec3& halfExtent, const glm::vec4& color, bool depthTest = true);
        void DrawTransform(const glm::mat4& transform, float scale = 1.0f, bool depthTest = true);
        void DrawCircle(const glm::vec3& center, float radius, const glm::vec3& normal, const glm::vec4& color, int segments = 24, bool depthTest = true);
        void DrawSphere(const glm::vec3& center, float radius, const glm::vec4& color, int segments = 16, bool depthTest = true);
        void DrawRay(const glm::vec3& origin, const glm::vec3& direction, float length, const glm::vec4& color, bool depthTest = true);

        // Pipeline Caching & Retrieval
        nri::Pipeline* GetOrCreatePipeline(nri::Format colorFormat,
                                           nri::Format depthFormat,
                                           uint8_t sampleCount,
                                           bool depthTest);

        // Accessors & Telemetry
        KITE_API uint32_t GetLineCount() const {
            return static_cast<uint32_t>((m_DepthTestedVertices.size() + m_XRayVertices.size()) / 2);
        }
        KITE_API uint32_t GetDepthTestedLineCount() const {
            return static_cast<uint32_t>(m_DepthTestedVertices.size() / 2);
        }
        KITE_API uint32_t GetXRayLineCount() const {
            return static_cast<uint32_t>(m_XRayVertices.size() / 2);
        }
        uint32_t GetVertexCount() const {
            return static_cast<uint32_t>(m_DepthTestedVertices.size() + m_XRayVertices.size());
        }
        uint32_t GetDrawCallCount() const { return m_DrawCallCount; }
        uint32_t GetFlushedVertexCount() const { return m_FlushedVertexCount; }

        RHI::RHIPipelineLayout& GetPipelineLayout() { return m_PipelineLayout; }
        RHI::RHIBuffer& GetConstantBuffer() { return m_BufferSlots[m_ActiveBufferSlot].ConstantBuffer; }
        RHI::RHIBuffer& GetVertexBuffer() { return m_BufferSlots[m_ActiveBufferSlot].VertexBuffer; }

    private:
        bool CompileShaders(RHI::RHIDevice& device);
        bool CreatePipelineLayout(RHI::RHIDevice& device);
        bool CreateBuffers(RHI::RHIDevice& device);
        bool EnsureSlotBuffers(size_t slotIndex);
        bool DrawPreparedBatch(RHI::RHICommandBuffer& cmd);

    private:
        struct FrameBufferSlot {
            RHI::RHIBuffer ConstantBuffer;
            RHI::RHIBuffer VertexBuffer;
            uint32_t VertexCapacity = INITIAL_VERTEX_CAPACITY;
            RHI::RHICompletionToken LastUsedToken{};
        };
        static constexpr size_t kMaxFrameBufferSlots = 8;

        RHI::RHIDevice* m_Device = nullptr;
        bool m_Initialized = false;
        bool m_InBatch = false;
        uint32_t m_DroppedVertexCount = 0;

        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_PixelShader;
        RHI::RHIPipelineLayout m_PipelineLayout;

        // Default PSOs (DepthTest On & Off for SDR & HDR)
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineSDR_Depth;
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineSDR_NoDepth;
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineHDR_Depth;
        RHI::RHIResourceRef<nri::Pipeline> m_PipelineHDR_NoDepth;

        // GPU Buffers (slot 0 eager, additional slots allocated on demand when overlapping frames pin prior slots)
        std::vector<FrameBufferSlot> m_BufferSlots;
        size_t m_ActiveBufferSlot = 0;

        // Active Batch State
        RHIPhysicsDebugConstants m_ActiveConstants{};
        nri::Format m_ActiveColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format m_ActiveDepthFormat = nri::Format::D32_SFLOAT;
        uint8_t m_ActiveSampleCount = 1;
        bool m_ActiveDepthTest = true;

        std::vector<RHIDebugLineVertex> m_DepthTestedVertices;
        std::vector<RHIDebugLineVertex> m_XRayVertices;
        uint32_t m_PreparedVertexCount = 0;
        uint32_t m_PreparedDepthTestedVertexCount = 0;
        uint32_t m_PreparedXRayVertexCount = 0;
        uint32_t m_DrawCallCount = 0;
        uint32_t m_FlushedVertexCount = 0;
    };

#ifdef JPH_DEBUG_RENDERER
    namespace Internal {
        struct ScopedJoltSingletonSuspend {
            std::unique_lock<std::mutex> Lock;
            JPH::DebugRenderer* PrevInstance = nullptr;
            ScopedJoltSingletonSuspend();
            ~ScopedJoltSingletonSuspend();
        };
    }

    class RHIPhysicsDebugRenderer::ScopedJoltBridge final
        : private Internal::ScopedJoltSingletonSuspend
        , public JPH::DebugRendererSimple {
    public:
        explicit ScopedJoltBridge(RHIPhysicsDebugRenderer& target, const glm::vec3& cameraPos = glm::vec3(0.0f));
        ~ScopedJoltBridge() override = default;

        void DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor) override;
        void DrawText3D(JPH::RVec3Arg inPosition, const std::string_view& inString, JPH::ColorArg inColor, float inHeight) override;

    private:
        RHIPhysicsDebugRenderer& m_Target;
    };
#endif

}
