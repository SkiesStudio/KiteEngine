#include <Kite/CanvasRenderPacket.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {

    namespace {

        bool ScissorEqual(const glm::vec4& a, const glm::vec4& b) noexcept {
            return static_cast<int32_t>(a.x) == static_cast<int32_t>(b.x) &&
                   static_cast<int32_t>(a.y) == static_cast<int32_t>(b.y) &&
                   static_cast<int32_t>(a.z) == static_cast<int32_t>(b.z) &&
                   static_cast<int32_t>(a.w) == static_cast<int32_t>(b.w);
        }

    } // namespace

    glm::vec4 UICanvasPacketBuilder::ClampScissorToExtent(const glm::vec4& rect, uint32_t extentW, uint32_t extentH) noexcept {
        if (extentW == 0 || extentH == 0) return { 0.0f, 0.0f, 0.0f, 0.0f };
        const float w = static_cast<float>(extentW);
        const float h = static_cast<float>(extentH);
        const float x0 = std::floor(std::clamp(rect.x, 0.0f, w));
        const float y0 = std::floor(std::clamp(rect.y, 0.0f, h));
        const float x1 = std::ceil(std::clamp(rect.x + rect.z, 0.0f, w));
        const float y1 = std::ceil(std::clamp(rect.y + rect.w, 0.0f, h));
        const float rw = std::max(0.0f, x1 - x0);
        const float rh = std::max(0.0f, y1 - y0);
        if (rw <= 0.0f || rh <= 0.0f) return { 0.0f, 0.0f, 0.0f, 0.0f };
        return { x0, y0, rw, rh };
    }

    std::vector<CanvasDrawBatch> UICanvasPacketBuilder::BuildBatches(
        std::span<const CanvasVertex> vertices,
        std::span<const uint32_t> indices,
        std::span<const glm::vec4> quadClips,
        const glm::vec2& extent
    ) {
        std::vector<CanvasDrawBatch> batches;
        if (extent.x <= 0.0f || extent.y <= 0.0f || !std::isfinite(extent.x) || !std::isfinite(extent.y)) {
            return batches;
        }
        const size_t quadCount = quadClips.size();
        if (quadCount == 0 || vertices.size() != quadCount * 4u || indices.size() != quadCount * 6u) {
            return batches;
        }

        const uint32_t extW = static_cast<uint32_t>(extent.x);
        const uint32_t extH = static_cast<uint32_t>(extent.y);

        for (size_t q = 0; q < quadCount; ++q) {
            const glm::vec4 scissor = ClampScissorToExtent(quadClips[q], extW, extH);
            if (scissor.z <= 0.0f || scissor.w <= 0.0f) {
                continue;
            }
            const uint32_t texIndex = vertices[q * 4u].TextureIndex;
            const uint32_t idxStart = static_cast<uint32_t>(q * 6u);

            if (!batches.empty()) {
                auto& back = batches.back();
                if (back.IndexStart + back.IndexCount == idxStart &&
                    back.TextureIndex == texIndex &&
                    ScissorEqual(back.ScissorRect, scissor)) {
                    back.IndexCount += 6u;
                    continue;
                }
            }
            batches.push_back(CanvasDrawBatch{ idxStart, 6u, texIndex, scissor });
        }
        return batches;
    }

    std::shared_ptr<const CanvasRenderPacket> UICanvasPacketBuilder::BuildPacket(
        uint64_t generation,
        const glm::vec2& extent,
        std::vector<CanvasVertex> vertices,
        std::vector<uint32_t> indices,
        std::vector<ImageSourceData> images,
        std::vector<std::string> runtimeTargets,
        std::span<const glm::vec4> quadClips,
        bool clearTarget,
        const glm::vec4& clearColor
    ) {
        auto packet = std::make_shared<CanvasRenderPacket>();
        packet->Generation = generation;
        packet->Extent = extent;
        packet->Batches = BuildBatches(vertices, indices, quadClips, extent);
        packet->Vertices = std::move(vertices);
        packet->Indices = std::move(indices);
        packet->Images = std::move(images);
        packet->RuntimeTargets = std::move(runtimeTargets);
        packet->ClearTarget = clearTarget;
        packet->ClearColor = clearColor;
        return packet;
    }

} // namespace Kite
