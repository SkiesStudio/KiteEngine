#include <Kite/VirtualSplatPagePool.hpp>

#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite {
namespace {

bool UploadRGBA8Texture2D(uint32_t width,
                          uint32_t height,
                          const std::vector<uint8_t>& rgba,
                          const char* debugName,
                          std::shared_ptr<RHI::RHITexture>& inOutTex) {
    if (width == 0u || height == 0u || rgba.size() < static_cast<size_t>(width) * height * 4ull) {
        return false;
    }
    if (!inOutTex || !inOutTex->IsValid() || inOutTex->GetWidth() != width || inOutTex->GetHeight() != height) {
        RHI::RHITextureDesc td{};
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1u;
        td.Format = RHI::RHITextureFormat::RGBA8_UNORM;
        td.Usage = RHI::RHITextureUsage::ShaderResource;
        td.DebugName = debugName ? debugName : "VirtualSplatTex";
        auto created = std::make_shared<RHI::RHITexture>();
        if (!created->Init(td)) {
            return false;
        }
        inOutTex = std::move(created);
    }
    const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(RHI::RHITextureFormat::RGBA8_UNORM, width);
    const uint64_t sliceBytes = RHI::ComputeTextureSliceSizeBytes(RHI::RHITextureFormat::RGBA8_UNORM, width, height);
    if (rowPitch == 0u || sliceBytes > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    nri::TextureSubresourceUploadDesc sub{};
    sub.slices = rgba.data();
    sub.sliceNum = 1u;
    sub.rowPitch = rowPitch;
    sub.slicePitch = static_cast<uint32_t>(sliceBytes);
    nri::TextureUploadDesc upload{};
    upload.texture = inOutTex->GetNative();
    upload.subresources = &sub;
    upload.planes = nri::PlaneBits::COLOR;
    upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
    return RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) == nri::Result::SUCCESS;
}

} // namespace

VirtualSplatPagePool& VirtualSplatPagePool::Get() {
    static VirtualSplatPagePool s_Pool;
    return s_Pool;
}

bool VirtualSplatPagePool::Init(const VirtualSplatPagePoolDesc& desc) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Desc.IndirectionWidth = std::clamp(desc.IndirectionWidth, 8u, 256u);
    m_Desc.IndirectionHeight = std::clamp(desc.IndirectionHeight, 8u, 256u);
    m_Desc.PhysicalSlotsPerAxis = std::clamp(desc.PhysicalSlotsPerAxis, 2u, 32u);
    m_Desc.PageResolution = std::clamp(desc.PageResolution, 4u, 256u);

    const uint32_t totalSlots = m_Desc.PhysicalSlotsPerAxis * m_Desc.PhysicalSlotsPerAxis;
    const uint32_t totalIndir = m_Desc.IndirectionWidth * m_Desc.IndirectionHeight;
    const uint32_t atlasSide = m_Desc.PhysicalSlotsPerAxis * m_Desc.PageResolution;
    const size_t atlasBytes = static_cast<size_t>(atlasSide) * atlasSide * 4ull;
    const size_t indirBytes = static_cast<size_t>(totalIndir) * 4ull;

    m_Slots.assign(totalSlots, PhysicalSlot{});
    m_TileToSlot.clear();
    m_IndirToSlot.assign(totalIndir, UINT32_MAX);
    m_SplatAtlas0RGBA.assign(atlasBytes, 0u);
    m_SplatAtlas1RGBA.assign(atlasBytes, 0u);
    m_IndirectionRGBA.assign(indirBytes, 0u);
    for (size_t i = 0u; i < totalIndir; ++i) {
        m_IndirectionRGBA[i * 4u + 3u] = 255u;
    }

    m_AtlasDirty = true;
    m_IndirDirty = true;
    m_Clock = 1ull;
    m_UpsertCount = 0ull;
    m_EvictionCount = 0ull;
    ++m_ContentRevision;
    m_SplatAtlas0Tex.reset();
    m_SplatAtlas1Tex.reset();
    m_IndirectionTex.reset();
    m_DeviceEpoch = 0ull;
    m_Initialized = true;

    const uint64_t totalBytes = static_cast<uint64_t>(atlasBytes) * 2ull + indirBytes;
    MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::VirtualSplatPool, totalBytes);
    return true;
}

void VirtualSplatPagePool::Shutdown() {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SplatAtlas0Tex.reset();
    m_SplatAtlas1Tex.reset();
    m_IndirectionTex.reset();
    m_Slots.clear();
    m_TileToSlot.clear();
    m_IndirToSlot.clear();
    m_SplatAtlas0RGBA.clear();
    m_SplatAtlas1RGBA.clear();
    m_IndirectionRGBA.clear();
    m_Initialized = false;
    MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::VirtualSplatPool, 0ull);
}

uint32_t VirtualSplatPagePool::WrapCoord(int32_t v, uint32_t mod) const noexcept {
    if (mod == 0u) return 0u;
    const int64_t m = static_cast<int64_t>(mod);
    const int64_t r = ((static_cast<int64_t>(v) % m) + m) % m;
    return static_cast<uint32_t>(r);
}

void VirtualSplatPagePool::SetIndirectionLocked(
    uint32_t ix,
    uint32_t iy,
    uint8_t slotX,
    uint8_t slotY,
    bool valid) {
    if (ix >= m_Desc.IndirectionWidth || iy >= m_Desc.IndirectionHeight) return;
    const size_t idx = (static_cast<size_t>(iy) * m_Desc.IndirectionWidth + ix) * 4ull;
    m_IndirectionRGBA[idx + 0ull] = slotX;
    m_IndirectionRGBA[idx + 1ull] = slotY;
    m_IndirectionRGBA[idx + 2ull] = valid ? 255u : 0u;
    m_IndirectionRGBA[idx + 3ull] = 255u;
    m_IndirDirty = true;
}

void VirtualSplatPagePool::WriteSlotPixelsLocked(
    uint32_t slotIdx,
    uint32_t srcRes,
    std::span<const uint8_t> splat0RGBA,
    std::span<const uint8_t> splat1RGBA) {
    const uint32_t slotsPerAxis = m_Desc.PhysicalSlotsPerAxis;
    const uint32_t pageRes = m_Desc.PageResolution;
    const uint32_t atlasSide = slotsPerAxis * pageRes;
    const uint32_t slotX = slotIdx % slotsPerAxis;
    const uint32_t slotY = slotIdx / slotsPerAxis;
    const uint32_t baseX = slotX * pageRes;
    const uint32_t baseY = slotY * pageRes;

    const size_t expectedSrc = static_cast<size_t>(srcRes) * srcRes * 4ull;
    const bool hasSplat0 = (srcRes > 0u && splat0RGBA.size() >= expectedSrc);
    const bool hasSplat1 = (srcRes > 0u && splat1RGBA.size() >= expectedSrc);

    for (uint32_t py = 0u; py < pageRes; ++py) {
        const uint32_t sy = hasSplat0 ? std::min(srcRes - 1u, (py * srcRes) / pageRes) : 0u;
        for (uint32_t px = 0u; px < pageRes; ++px) {
            const uint32_t sx = hasSplat0 ? std::min(srcRes - 1u, (px * srcRes) / pageRes) : 0u;
            const size_t srcOff = (static_cast<size_t>(sy) * srcRes + sx) * 4ull;
            const size_t dstOff = (static_cast<size_t>(baseY + py) * atlasSide + (baseX + px)) * 4ull;
            if (hasSplat0) {
                std::memcpy(&m_SplatAtlas0RGBA[dstOff], &splat0RGBA[srcOff], 4u);
            } else {
                m_SplatAtlas0RGBA[dstOff + 0ull] = 255u;
                m_SplatAtlas0RGBA[dstOff + 1ull] = 0u;
                m_SplatAtlas0RGBA[dstOff + 2ull] = 0u;
                m_SplatAtlas0RGBA[dstOff + 3ull] = 0u;
            }
            if (hasSplat1) {
                std::memcpy(&m_SplatAtlas1RGBA[dstOff], &splat1RGBA[srcOff], 4u);
            } else {
                std::memset(&m_SplatAtlas1RGBA[dstOff], 0, 4u);
            }
        }
    }
    m_AtlasDirty = true;
}

bool VirtualSplatPagePool::UpsertPage(
    int32_t tileX,
    int32_t tileZ,
    uint64_t revision,
    uint32_t srcPageRes,
    std::span<const uint8_t> splat0RGBA,
    std::span<const uint8_t> splat1RGBA,
    uint64_t frameTick) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Initialized) {
        m_Mutex.unlock();
        Init({});
        m_Mutex.lock();
    }
    if (srcPageRes == 0u || splat0RGBA.size() < static_cast<size_t>(srcPageRes) * srcPageRes * 4ull) {
        return false;
    }

    const uint64_t tick = (frameTick != 0ull) ? frameTick : (++m_Clock);
    m_Clock = std::max(m_Clock, tick);
    const TileKey tKey{ tileX, tileZ };
    const uint32_t ix = WrapCoord(tileX, m_Desc.IndirectionWidth);
    const uint32_t iy = WrapCoord(tileZ, m_Desc.IndirectionHeight);
    const uint32_t indirLinear = iy * m_Desc.IndirectionWidth + ix;

    auto existingIt = m_TileToSlot.find(tKey);
    if (existingIt != m_TileToSlot.end()) {
        const uint32_t slotIdx = existingIt->second;
        PhysicalSlot& s = m_Slots[slotIdx];
        s.LastUsedTick = tick;
        if (s.Revision == revision) {
            return true;
        }
        s.Revision = revision;
        WriteSlotPixelsLocked(slotIdx, srcPageRes, splat0RGBA, splat1RGBA);
        ++m_UpsertCount;
        ++m_ContentRevision;
        return true;
    }

    // If another logical tile wrapped into the same indirection cell, retire it cleanly first.
    if (m_IndirToSlot[indirLinear] != UINT32_MAX) {
        const uint32_t oldSlotIdx = m_IndirToSlot[indirLinear];
        PhysicalSlot& oldSlot = m_Slots[oldSlotIdx];
        if (oldSlot.Occupied) {
            m_TileToSlot.erase(TileKey{ oldSlot.TileX, oldSlot.TileZ });
            oldSlot.Occupied = false;
            ++m_EvictionCount;
        }
        m_IndirToSlot[indirLinear] = UINT32_MAX;
    }

    uint32_t chosenSlot = UINT32_MAX;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_Slots.size()); ++i) {
        if (!m_Slots[i].Occupied) {
            chosenSlot = i;
            break;
        }
    }
    if (chosenSlot == UINT32_MAX) {
        uint64_t oldestTick = UINT64_MAX;
        for (uint32_t i = 0u; i < static_cast<uint32_t>(m_Slots.size()); ++i) {
            if (m_Slots[i].LastUsedTick < oldestTick) {
                oldestTick = m_Slots[i].LastUsedTick;
                chosenSlot = i;
            }
        }
        if (chosenSlot != UINT32_MAX && m_Slots[chosenSlot].Occupied) {
            const PhysicalSlot& victim = m_Slots[chosenSlot];
            m_TileToSlot.erase(TileKey{ victim.TileX, victim.TileZ });
            const uint32_t victimIndir = victim.IndirY * m_Desc.IndirectionWidth + victim.IndirX;
            if (victimIndir < m_IndirToSlot.size() && m_IndirToSlot[victimIndir] == chosenSlot) {
                m_IndirToSlot[victimIndir] = UINT32_MAX;
                SetIndirectionLocked(victim.IndirX, victim.IndirY, 0u, 0u, false);
            }
            ++m_EvictionCount;
        }
    }
    if (chosenSlot == UINT32_MAX) {
        return false;
    }

    PhysicalSlot& slot = m_Slots[chosenSlot];
    slot.Occupied = true;
    slot.TileX = tileX;
    slot.TileZ = tileZ;
    slot.IndirX = ix;
    slot.IndirY = iy;
    slot.Revision = revision;
    slot.LastUsedTick = tick;

    m_TileToSlot[tKey] = chosenSlot;
    m_IndirToSlot[indirLinear] = chosenSlot;

    const uint8_t slotX = static_cast<uint8_t>(chosenSlot % m_Desc.PhysicalSlotsPerAxis);
    const uint8_t slotY = static_cast<uint8_t>(chosenSlot / m_Desc.PhysicalSlotsPerAxis);
    SetIndirectionLocked(ix, iy, slotX, slotY, true);
    WriteSlotPixelsLocked(chosenSlot, srcPageRes, splat0RGBA, splat1RGBA);

    ++m_UpsertCount;
    ++m_ContentRevision;
    return true;
}

bool VirtualSplatPagePool::LookupLogicalTile(
    int32_t tileX,
    int32_t tileZ,
    uint32_t& outSlotX,
    uint32_t& outSlotY,
    uint64_t* outRevision) const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    const auto it = m_TileToSlot.find(TileKey{ tileX, tileZ });
    if (it == m_TileToSlot.end() || it->second >= m_Slots.size()) {
        return false;
    }
    const PhysicalSlot& slot = m_Slots[it->second];
    if (!slot.Occupied) return false;
    outSlotX = it->second % m_Desc.PhysicalSlotsPerAxis;
    outSlotY = it->second / m_Desc.PhysicalSlotsPerAxis;
    if (outRevision) *outRevision = slot.Revision;
    return true;
}

void VirtualSplatPagePool::UploadDirtyToGPU(bool nativeReady, uint64_t deviceEpoch) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Initialized) return;
    if (!nativeReady || !RHI::RHIDevice::Get().CanCreateResources()) {
        return;
    }
    if (m_DeviceEpoch != deviceEpoch) {
        m_SplatAtlas0Tex.reset();
        m_SplatAtlas1Tex.reset();
        m_IndirectionTex.reset();
        m_AtlasDirty = true;
        m_IndirDirty = true;
        m_DeviceEpoch = deviceEpoch;
    }
    const uint32_t atlasSide = m_Desc.PhysicalSlotsPerAxis * m_Desc.PageResolution;
    if (m_AtlasDirty || !m_SplatAtlas0Tex || !m_SplatAtlas1Tex) {
        if (UploadRGBA8Texture2D(atlasSide, atlasSide, m_SplatAtlas0RGBA, "VirtualSplatAtlas0", m_SplatAtlas0Tex) &&
            UploadRGBA8Texture2D(atlasSide, atlasSide, m_SplatAtlas1RGBA, "VirtualSplatAtlas1", m_SplatAtlas1Tex)) {
            m_AtlasDirty = false;
        }
    }
    if (m_IndirDirty || !m_IndirectionTex) {
        if (UploadRGBA8Texture2D(
                m_Desc.IndirectionWidth, m_Desc.IndirectionHeight, m_IndirectionRGBA,
                "VirtualSplatIndirection", m_IndirectionTex)) {
            m_IndirDirty = false;
        }
    }
}

std::shared_ptr<const RHI::RHITexture> VirtualSplatPagePool::GetSplatAtlas0Texture() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_SplatAtlas0Tex;
}

std::shared_ptr<const RHI::RHITexture> VirtualSplatPagePool::GetSplatAtlas1Texture() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_SplatAtlas1Tex;
}

std::shared_ptr<const RHI::RHITexture> VirtualSplatPagePool::GetIndirectionTexture() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_IndirectionTex;
}

VirtualSplatPagePoolStats VirtualSplatPagePool::GetStats() const {
    std::lock_guard<std::mutex> lock(m_Mutex);
    VirtualSplatPagePoolStats s{};
    s.LogicalTileCapacity = m_Desc.IndirectionWidth * m_Desc.IndirectionHeight;
    s.PhysicalSlotCapacity = m_Desc.PhysicalSlotsPerAxis * m_Desc.PhysicalSlotsPerAxis;
    s.ResidentPageCount = static_cast<uint32_t>(m_TileToSlot.size());
    s.UpsertCount = m_UpsertCount;
    s.EvictionCount = m_EvictionCount;
    s.BackingBytes = static_cast<uint64_t>(m_SplatAtlas0RGBA.size() + m_SplatAtlas1RGBA.size() + m_IndirectionRGBA.size());
    s.ContentRevision = m_ContentRevision;
    return s;
}

void VirtualSplatPagePool::BuildLayer2DAtlasRGBA8(
    std::span<const LayerAtlasInput> layers,
    uint32_t cellSize,
    std::vector<uint8_t>& outRGBA,
    uint32_t& outWidth,
    uint32_t& outHeight) {
    const uint32_t clampedCell = std::clamp(cellSize, 8u, 512u);
    outWidth = clampedCell * 4u;
    outHeight = clampedCell * 2u;
    outRGBA.assign(static_cast<size_t>(outWidth) * outHeight * 4ull, 255u);

    for (uint32_t layerIdx = 0u; layerIdx < 8u; ++layerIdx) {
        const uint32_t cellX = layerIdx % 4u;
        const uint32_t cellY = layerIdx / 4u;
        const uint32_t dstBaseX = cellX * clampedCell;
        const uint32_t dstBaseY = cellY * clampedCell;

        const LayerAtlasInput input = (layerIdx < layers.size()) ? layers[layerIdx] : LayerAtlasInput{};
        const bool hasSrc = input.RGBA8 && input.Width > 0u && input.Height > 0u &&
                            input.RGBA8->size() >= static_cast<size_t>(input.Width) * input.Height * 4ull;

        for (uint32_t y = 0u; y < clampedCell; ++y) {
            const uint32_t sy = hasSrc ? std::min(input.Height - 1u, (y * input.Height) / clampedCell) : 0u;
            for (uint32_t x = 0u; x < clampedCell; ++x) {
                const size_t dstOff = (static_cast<size_t>(dstBaseY + y) * outWidth + (dstBaseX + x)) * 4ull;
                if (hasSrc) {
                    const uint32_t sx = std::min(input.Width - 1u, (x * input.Width) / clampedCell);
                    const size_t srcOff = (static_cast<size_t>(sy) * input.Width + sx) * 4ull;
                    std::memcpy(&outRGBA[dstOff], &(*input.RGBA8)[srcOff], 4u);
                } else {
                    std::memcpy(&outRGBA[dstOff], input.FallbackRGBA.data(), 4u);
                }
            }
        }
    }
}

} // namespace Kite
