#pragma once

#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace Kite {

struct PersistentGrassBendMapDesc {
    uint32_t Resolution = 512u;
    float CoverageMeters = 64.0f;
    float RecoveryRate = 1.5f;
};

/**
 * @brief Camera-centered RG16_FLOAT Persistent Grass Bend Map with toroidal/rolling scroll
 *        and temporal exponential spring-back recovery (`M35-A0.1`).
 */
class PersistentGrassBendMap {
public:
    KITE_API bool Init(const PersistentGrassBendMapDesc& desc = {});
    KITE_API void Shutdown();
    KITE_API void Reset();

    KITE_API void Step(const glm::vec2& centerXZ,
                       float dtSeconds,
                       std::span<const RenderFoliageBendStamp> stamps,
                       bool uploadToGPU = true);

    KITE_API glm::vec2 SampleBilinear(float worldX, float worldZ) const;
    KITE_API std::vector<uint16_t> PackRG16FloatTexels() const;

    bool IsInitialized() const { return m_Resolution > 0u && !m_Texels.empty(); }
    uint32_t GetResolution() const { return m_Resolution; }
    float GetCoverageMeters() const { return m_CoverageMeters; }
    float GetRecoveryRate() const { return m_RecoveryRate; }
    glm::vec2 GetWorldOriginXZ() const { return m_WorldOriginXZ; }
    uint64_t GetContentRevision() const { return m_ContentRevision; }
    uint64_t GetBackingBytes() const {
        return static_cast<uint64_t>(m_Texels.size()) * sizeof(uint16_t) * 2ull;
    }
    std::shared_ptr<const RHI::RHITexture> GetTexture() const { return m_Texture; }

private:
    void ScrollToCenter(const glm::vec2& centerXZ);

    uint32_t m_Resolution = 0u;
    float m_CoverageMeters = 64.0f;
    float m_RecoveryRate = 1.5f;
    glm::vec2 m_WorldOriginXZ{ -32.0f, -32.0f };
    bool m_HasOrigin = false;
    uint64_t m_ContentRevision = 0u;
    uint64_t m_DeviceEpoch = 0u;

    std::vector<glm::vec2> m_Texels;
    std::vector<glm::vec2> m_ScratchTexels;
    std::vector<uint16_t> m_HalfScratch;
    std::shared_ptr<RHI::RHITexture> m_Texture;
};

} // namespace Kite
