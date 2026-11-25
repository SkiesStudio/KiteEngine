#pragma once
#include <Axle/CanvasRenderer.hpp>
#include <Axle/DecodedImage.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Axle {

    struct CanvasDrawBatch {
        uint32_t IndexStart = 0;
        uint32_t IndexCount = 0;
        uint32_t TextureIndex = 0;
        glm::vec4 ScissorRect{ 0.0f }; // x, y, width, height in physical pixels
    };

    /// @brief Immutable Canvas2D frame submission packet produced on CPU and consumed by CanvasRenderer.
    struct CanvasRenderPacket {
        uint64_t Generation = 0;
        glm::vec2 Extent{ 0.0f, 0.0f };
        std::vector<CanvasVertex> Vertices;
        std::vector<uint32_t> Indices;
        std::vector<ImageSourceData> Images;
        std::vector<std::string> RuntimeTargets;
        std::vector<CanvasDrawBatch> Batches;
        bool ClearTarget = false;
        glm::vec4 ClearColor{ 0.0f };
    };

    class UICanvasPacketBuilder {
    public:
        static glm::vec4 ClampScissorToExtent(const glm::vec4& rect, uint32_t extentW, uint32_t extentH) noexcept;

        /// @brief Coalesces adjacent quads with identical (TextureIndex, ClippedScissorRect) into contiguous batches.
        static std::vector<CanvasDrawBatch> BuildBatches(
            std::span<const CanvasVertex> vertices,
            std::span<const uint32_t> indices,
            std::span<const glm::vec4> quadClips,
            const glm::vec2& extent
        );

        static std::shared_ptr<const CanvasRenderPacket> BuildPacket(
            uint64_t generation,
            const glm::vec2& extent,
            std::vector<CanvasVertex> vertices,
            std::vector<uint32_t> indices,
            std::vector<ImageSourceData> images,
            std::vector<std::string> runtimeTargets,
            std::span<const glm::vec4> quadClips,
            bool clearTarget = false,
            const glm::vec4& clearColor = glm::vec4(0.0f)
        );
    };

} // namespace Axle
