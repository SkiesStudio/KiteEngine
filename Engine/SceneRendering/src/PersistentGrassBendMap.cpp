#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Kite {

bool PersistentGrassBendMap::Init(const PersistentGrassBendMapDesc& desc) {
    Shutdown();
    if (desc.Resolution == 0u || !std::isfinite(desc.CoverageMeters) || desc.CoverageMeters <= 0.0f) {
        return false;
    }
    m_Resolution = std::min<uint32_t>(desc.Resolution, 2048u);
    m_CoverageMeters = desc.CoverageMeters;
    m_RecoveryRate = std::max(0.05f, desc.RecoveryRate);
    m_Texels.assign(static_cast<size_t>(m_Resolution) * m_Resolution, glm::vec2(0.0f));
    m_ScratchTexels.resize(m_Texels.size(), glm::vec2(0.0f));
    m_HalfScratch.resize(m_Texels.size() * 2ull, 0u);
    m_HasOrigin = false;
    m_ContentRevision = 1u;
    return true;
}

void PersistentGrassBendMap::Shutdown() {
    m_Texture.reset();
    m_Texels.clear();
    m_ScratchTexels.clear();
    m_HalfScratch.clear();
    m_Resolution = 0u;
    m_HasOrigin = false;
    m_ContentRevision = 0u;
    m_DeviceEpoch = 0u;
}

void PersistentGrassBendMap::Reset() {
    std::fill(m_Texels.begin(), m_Texels.end(), glm::vec2(0.0f));
    m_HasOrigin = false;
    ++m_ContentRevision;
}

void PersistentGrassBendMap::ScrollToCenter(const glm::vec2& centerXZ) {
    if (m_Resolution == 0u) return;
    const float texelSize = m_CoverageMeters / static_cast<float>(m_Resolution);
    const glm::vec2 desiredOrigin = centerXZ - glm::vec2(0.5f * m_CoverageMeters);
    const glm::vec2 snappedOrigin(
        std::floor(desiredOrigin.x / texelSize) * texelSize,
        std::floor(desiredOrigin.y / texelSize) * texelSize);

    if (!m_HasOrigin) {
        m_WorldOriginXZ = snappedOrigin;
        m_HasOrigin = true;
        return;
    }

    const int32_t shiftX = static_cast<int32_t>(std::lround((snappedOrigin.x - m_WorldOriginXZ.x) / texelSize));
    const int32_t shiftY = static_cast<int32_t>(std::lround((snappedOrigin.y - m_WorldOriginXZ.y) / texelSize));
    if (shiftX == 0 && shiftY == 0) {
        return;
    }

    const int32_t res = static_cast<int32_t>(m_Resolution);
    if (std::abs(shiftX) >= res || std::abs(shiftY) >= res) {
        std::fill(m_Texels.begin(), m_Texels.end(), glm::vec2(0.0f));
        m_WorldOriginXZ = snappedOrigin;
        return;
    }

    std::fill(m_ScratchTexels.begin(), m_ScratchTexels.end(), glm::vec2(0.0f));
    for (int32_t y = 0; y < res; ++y) {
        const int32_t oldY = y + shiftY;
        if (oldY < 0 || oldY >= res) continue;
        for (int32_t x = 0; x < res; ++x) {
            const int32_t oldX = x + shiftX;
            if (oldX < 0 || oldX >= res) continue;
            m_ScratchTexels[static_cast<size_t>(y) * m_Resolution + static_cast<size_t>(x)] =
                m_Texels[static_cast<size_t>(oldY) * m_Resolution + static_cast<size_t>(oldX)];
        }
    }
    m_Texels.swap(m_ScratchTexels);
    m_WorldOriginXZ = snappedOrigin;
}

void PersistentGrassBendMap::Step(const glm::vec2& centerXZ,
                                  float dtSeconds,
                                  std::span<const RenderFoliageBendStamp> stamps,
                                  bool uploadToGPU) {
    if (!IsInitialized()) {
        if (!Init()) return;
    }

    ScrollToCenter(centerXZ);

    const float clampedDt = std::max(0.0f, dtSeconds);
    const float decay = (clampedDt > 0.0f) ? std::exp(-clampedDt * m_RecoveryRate) : 1.0f;
    if (decay != 1.0f) {
        for (glm::vec2& v : m_Texels) {
            v *= decay;
            if (glm::dot(v, v) < 1e-8f) {
                v = glm::vec2(0.0f);
            }
        }
    }

    const float texelSize = m_CoverageMeters / static_cast<float>(m_Resolution);
    const int32_t res = static_cast<int32_t>(m_Resolution);

    for (const auto& stamp : stamps) {
        if (!std::isfinite(stamp.Radius) || stamp.Radius <= 0.01f || stamp.Strength <= 0.0f) {
            continue;
        }
        const float minX = stamp.Position.x - stamp.Radius;
        const float maxX = stamp.Position.x + stamp.Radius;
        const float minZ = stamp.Position.z - stamp.Radius;
        const float maxZ = stamp.Position.z + stamp.Radius;

        const int32_t px0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor((minX - m_WorldOriginXZ.x) / texelSize)));
        const int32_t px1 = std::min<int32_t>(res - 1, static_cast<int32_t>(std::ceil((maxX - m_WorldOriginXZ.x) / texelSize)));
        const int32_t py0 = std::max<int32_t>(0, static_cast<int32_t>(std::floor((minZ - m_WorldOriginXZ.y) / texelSize)));
        const int32_t py1 = std::min<int32_t>(res - 1, static_cast<int32_t>(std::ceil((maxZ - m_WorldOriginXZ.y) / texelSize)));
        if (px0 > px1 || py0 > py1) {
            continue;
        }

        const glm::vec2 velXZ(stamp.Velocity.x, stamp.Velocity.z);
        const float velLen = glm::length(velXZ);
        const glm::vec2 stampCenterXZ(stamp.Position.x, stamp.Position.z);

        for (int32_t py = py0; py <= py1; ++py) {
            const float wz = m_WorldOriginXZ.y + (static_cast<float>(py) + 0.5f) * texelSize;
            for (int32_t px = px0; px <= px1; ++px) {
                const float wx = m_WorldOriginXZ.x + (static_cast<float>(px) + 0.5f) * texelSize;
                const glm::vec2 radial = glm::vec2(wx, wz) - stampCenterXZ;
                const float dist = glm::length(radial);
                if (dist >= stamp.Radius) {
                    continue;
                }
                const float falloff = (1.0f - (dist / stamp.Radius)) * std::clamp(stamp.Strength, 0.0f, 4.0f);
                glm::vec2 dir = (dist > 1e-4f) ? (radial / dist) : glm::vec2(1.0f, 0.0f);
                if (velLen > 0.05f) {
                    const glm::vec2 velDir = velXZ / velLen;
                    dir = glm::normalize(dir * 0.45f + velDir * 0.55f);
                }
                glm::vec2& cell = m_Texels[static_cast<size_t>(py) * m_Resolution + static_cast<size_t>(px)];
                const glm::vec2 candidate = dir * std::min(1.0f, falloff);
                if (glm::dot(candidate, candidate) >= glm::dot(cell, cell)) {
                    cell = candidate;
                } else {
                    cell = glm::clamp(cell + candidate * 0.35f, glm::vec2(-1.0f), glm::vec2(1.0f));
                }
            }
        }
    }

    ++m_ContentRevision;

    if (uploadToGPU && RHI::RHIDevice::Get().CanCreateResources()) {
        const uint64_t epoch = RHI::RHIDevice::Get().GetEpoch();
        if (!m_Texture || !m_Texture->IsValid() || m_DeviceEpoch != epoch ||
            m_Texture->GetWidth() != m_Resolution || m_Texture->GetHeight() != m_Resolution) {
            RHI::RHITextureDesc td = RHI::RHITextureDesc::RenderTarget2D(
                m_Resolution, m_Resolution, RHI::RHITextureFormat::RG16_FLOAT, "PersistentGrassBendMap");
            auto tex = std::make_shared<RHI::RHITexture>();
            if (tex->Init(td)) {
                m_Texture = std::move(tex);
                m_DeviceEpoch = epoch;
            } else {
                m_Texture.reset();
            }
        }
        if (m_Texture && m_Texture->IsValid()) {
            const auto packed = PackRG16FloatTexels();
            const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(RHI::RHITextureFormat::RG16_FLOAT, m_Resolution);
            const uint64_t sliceBytes = RHI::ComputeTextureSliceSizeBytes(RHI::RHITextureFormat::RG16_FLOAT, m_Resolution, m_Resolution);
            if (rowPitch > 0u && sliceBytes <= std::numeric_limits<uint32_t>::max()) {
                nri::TextureSubresourceUploadDesc sub{};
                sub.slices = packed.data();
                sub.sliceNum = 1u;
                sub.rowPitch = rowPitch;
                sub.slicePitch = static_cast<uint32_t>(sliceBytes);
                nri::TextureUploadDesc upload{};
                upload.texture = m_Texture->GetNative();
                upload.subresources = &sub;
                upload.planes = nri::PlaneBits::COLOR;
                upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
                (void)RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u);
            }
        }
    }
}

std::vector<uint16_t> PersistentGrassBendMap::PackRG16FloatTexels() const {
    std::vector<uint16_t> out(m_Texels.size() * 2ull, 0u);
    for (size_t i = 0; i < m_Texels.size(); ++i) {
        out[i * 2ull + 0ull] = glm::packHalf1x16(m_Texels[i].x);
        out[i * 2ull + 1ull] = glm::packHalf1x16(m_Texels[i].y);
    }
    return out;
}

glm::vec2 PersistentGrassBendMap::SampleBilinear(float worldX, float worldZ) const {
    if (!IsInitialized() || !m_HasOrigin) return glm::vec2(0.0f);
    const float u = (worldX - m_WorldOriginXZ.x) / m_CoverageMeters;
    const float v = (worldZ - m_WorldOriginXZ.y) / m_CoverageMeters;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return glm::vec2(0.0f);

    const float fx = std::clamp(u * static_cast<float>(m_Resolution) - 0.5f, 0.0f, static_cast<float>(m_Resolution - 1u));
    const float fy = std::clamp(v * static_cast<float>(m_Resolution) - 0.5f, 0.0f, static_cast<float>(m_Resolution - 1u));
    const uint32_t x0 = static_cast<uint32_t>(std::floor(fx));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(fy));
    const uint32_t x1 = std::min(x0 + 1u, m_Resolution - 1u);
    const uint32_t y1 = std::min(y0 + 1u, m_Resolution - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const glm::vec2 c00 = m_Texels[static_cast<size_t>(y0) * m_Resolution + x0];
    const glm::vec2 c10 = m_Texels[static_cast<size_t>(y0) * m_Resolution + x1];
    const glm::vec2 c01 = m_Texels[static_cast<size_t>(y1) * m_Resolution + x0];
    const glm::vec2 c11 = m_Texels[static_cast<size_t>(y1) * m_Resolution + x1];
    return glm::mix(glm::mix(c00, c10, tx), glm::mix(c01, c11, tx), ty);
}

} // namespace Kite
