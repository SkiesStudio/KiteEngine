#pragma once

#include <Kite/RenderWorld.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace Kite::Passes {

    struct ClipmapRingInstance {
        glm::vec2 RingOriginRelXZ{ 0.0f };
        float RingCellMeters = 1.0f;
        float RingExtentMeters = 64.0f;
        float InnerHoleExtentMeters = 0.0f;
        uint32_t RingIndex = 0u;
        float GeomorphStartMeters = 44.0f;
        float GeomorphEndMeters = 62.0f;
        uint32_t FirstIndex = 0u;
        uint32_t IndexCount = 0u;
    };

    /**
     * @brief Shared LWC ViewOriginD-snapped concentric clipmap ring geometry builder (`M49-B1.1`).
     * Holds one static GPU mesh with solid Ring-0 center + hollow nested outer ring frames & edge skirts.
     */
    class ClipmapRingMesh {
    public:
        static constexpr uint32_t kDefaultGridQuads = 64u;

        bool Init(uint32_t gridQuads = kDefaultGridQuads);
        void Shutdown();
        bool IsValid() const noexcept;

        uint32_t GetGridQuads() const noexcept { return m_GridQuads; }
        uint32_t GetCenterFirstIndex() const noexcept { return m_CenterFirstIndex; }
        uint32_t GetCenterIndexCount() const noexcept { return m_CenterIndexCount; }
        uint32_t GetOuterRingFirstIndex() const noexcept { return m_OuterRingFirstIndex; }
        uint32_t GetOuterRingIndexCount() const noexcept { return m_OuterRingIndexCount; }

        const RHI::RHIMeshView* GetMeshView() const noexcept { return m_MeshView.get(); }
        uint64_t GetGPUBufferBytes() const noexcept;

        void BuildRingInstances(const RenderTerrainClipmap& clipmap,
                                const ViewContext& view,
                                std::vector<ClipmapRingInstance>& outRings) const;

    private:
        uint32_t m_GridQuads = kDefaultGridQuads;
        uint32_t m_CenterFirstIndex = 0u;
        uint32_t m_CenterIndexCount = 0u;
        uint32_t m_OuterRingFirstIndex = 0u;
        uint32_t m_OuterRingIndexCount = 0u;
        uint64_t m_GPUBufferBytes = 0ull;
        std::shared_ptr<RHI::RHIMesh> m_Mesh;
        std::shared_ptr<const RHI::RHIMeshView> m_MeshView;
    };

} // namespace Kite::Passes
