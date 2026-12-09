#include "PluginServicesInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cstring>

namespace Kite::PluginServicesDetail {

namespace {

std::uint32_t GetTerrainStagingRingDomainId() {
    static const std::uint32_t s_DomainId =
        MemoryTelemetryRegistry::Get().RegisterCustomDomain("TerrainStagingRing", MemoryDomainKind::LogicalBreakdown);
    return s_DomainId;
}

std::size_t BytesPerPixelForFormat(ExtensionProceduralTextureFormat fmt) noexcept {
    switch (fmt) {
        case ExtensionProceduralTextureFormat::RGBA8_UNORM: return 4u;
        case ExtensionProceduralTextureFormat::R8_UNORM:    return 1u;
        case ExtensionProceduralTextureFormat::R16_UNORM:   return 2u;
        case ExtensionProceduralTextureFormat::RG16_FLOAT:  return 4u;
        case ExtensionProceduralTextureFormat::R32_FLOAT:   return 4u;
        default: return 0u;
    }
}

SDK::ProceduralGeometryStatus ValidateStagingScene(void* user,
                                                    std::uint64_t owner,
                                                    std::uint64_t sceneId,
                                                    PluginServiceSession::State*& outState,
                                                    PluginScene*& outScene) {
    outState = nullptr;
    outScene = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::ProceduralGeometryStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::ProceduralGeometryStatus::WrongThread;
    if (!state->Access(owner)) return SDK::ProceduralGeometryStatus::InactiveScope;
    PluginScene* scene = FindPluginScene(*state, sceneId);
    if (!scene) return SDK::ProceduralGeometryStatus::InvalidScene;
    outState = state;
    outScene = scene;
    return SDK::ProceduralGeometryStatus::Ok;
}

std::shared_ptr<std::vector<std::uint8_t>> AcquirePooledBuffer(OwnerProceduralBucket& bucket,
                                                               std::size_t requiredBytes) {
    for (auto it = bucket.StagingRecyclePool.begin(); it != bucket.StagingRecyclePool.end(); ++it) {
        if (*it && it->use_count() == 1 && (*it)->capacity() >= requiredBytes) {
            auto buf = std::move(*it);
            bucket.StagingRecyclePool.erase(it);
            buf->resize(requiredBytes);
            return buf;
        }
    }
    return std::make_shared<std::vector<std::uint8_t>>(requiredBytes);
}

void RecycleBuffer(OwnerProceduralBucket& bucket, std::shared_ptr<std::vector<std::uint8_t>>& buf) {
    if (!buf || buf.use_count() != 1) return;
    if (bucket.StagingRecyclePool.size() < 32u) {
        bucket.StagingRecyclePool.push_back(std::move(buf));
    }
}

} // namespace

void InitProceduralGeometryService_Staging(PluginServiceSession::State& state) {
    state.ProceduralApi.AcquireTextureStagingSlice = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                        std::uint64_t textureId, std::uint32_t layer,
                                                        std::uint32_t x, std::uint32_t y,
                                                        std::uint32_t width, std::uint32_t height,
                                                        SDK::TextureStagingSlicePOD* outSlice) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateStagingScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!outSlice) return SDK::ProceduralGeometryStatus::InvalidArgument;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        auto& bucket = bIt->second;
        if (!bucket.CodeLease) return SDK::ProceduralGeometryStatus::InactiveScope;

        const auto tIt = bucket.Textures.find(textureId);
        if (tIt == bucket.Textures.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto& tex = tIt->second;
        if (tex.FromAssets || width == 0u || height == 0u || layer >= tex.ArrayLayers ||
            x + width > tex.Width || y + height > tex.Height) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }

        const std::size_t bpp = BytesPerPixelForFormat(tex.Format);
        if (bpp == 0u) return SDK::ProceduralGeometryStatus::InvalidArgument;
        const std::uint64_t rowPitch = static_cast<std::uint64_t>(width) * bpp;
        const std::uint64_t totalBytes = rowPitch * height;
        if (rowPitch > std::numeric_limits<std::uint32_t>::max() ||
            totalBytes == 0ull || totalBytes > (64ull * 1024ull * 1024ull)) {
            return SDK::ProceduralGeometryStatus::ResourceLimit;
        }
        if (bucket.ActiveStagingSlices.size() >= 128u) {
            return SDK::ProceduralGeometryStatus::ResourceLimit;
        }

        auto buf = AcquirePooledBuffer(bucket, static_cast<std::size_t>(totalBytes));
        const std::uint64_t handle = bucket.NextStagingSliceHandle++;

        PendingTextureStagingSlice rec{};
        rec.SliceHandle = handle;
        rec.TextureId = textureId;
        rec.Layer = layer;
        rec.X = x;
        rec.Y = y;
        rec.Width = width;
        rec.Height = height;
        rec.RowPitchBytes = static_cast<std::uint32_t>(rowPitch);
        rec.BytesPerPixel = static_cast<std::uint32_t>(bpp);
        rec.CodeLease = bucket.CodeLease;
        rec.Buffer = buf;
        void* mappedPtr = rec.Buffer->data();
        bucket.ActiveStagingSlices.emplace(handle, std::move(rec));
        MemoryTelemetryRegistry::Get().RecordAlloc(GetTerrainStagingRingDomainId(), totalBytes);

        *outSlice = {};
        outSlice->StructSize = sizeof(SDK::TextureStagingSlicePOD);
        outSlice->Version = SDK::Version;
        outSlice->SliceHandle = handle;
        outSlice->MappedPtr = mappedPtr;
        outSlice->ByteSize = totalBytes;
        outSlice->RowPitchBytes = static_cast<std::uint32_t>(rowPitch);
        outSlice->BytesPerPixel = static_cast<std::uint32_t>(bpp);
        outSlice->Width = width;
        outSlice->Height = height;
        outSlice->Layer = layer;
        outSlice->OffsetX = x;
        outSlice->OffsetY = y;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.CommitTextureStagingSlice = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                       std::uint64_t sliceHandle) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateStagingScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (sliceHandle == 0ull) return SDK::ProceduralGeometryStatus::InvalidArgument;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        auto& bucket = bIt->second;
        const auto sIt = bucket.ActiveStagingSlices.find(sliceHandle);
        if (sIt == bucket.ActiveStagingSlices.end()) return SDK::ProceduralGeometryStatus::NotFound;

        PendingTextureStagingSlice slice = std::move(sIt->second);
        bucket.ActiveStagingSlices.erase(sIt);
        const std::uint64_t releasedBytes = slice.Buffer ? slice.Buffer->size() : 0ull;
        MemoryTelemetryRegistry::Get().RecordFree(GetTerrainStagingRingDomainId(), releasedBytes);

        const auto tIt = bucket.Textures.find(slice.TextureId);
        if (tIt == bucket.Textures.end() || tIt->second.FromAssets ||
            slice.Layer >= tIt->second.ArrayLayers ||
            slice.X + slice.Width > tIt->second.Width ||
            slice.Y + slice.Height > tIt->second.Height) {
            RecycleBuffer(bucket, slice.Buffer);
            return SDK::ProceduralGeometryStatus::NotFound;
        }
        auto& tex = tIt->second;
        const std::size_t bpp = BytesPerPixelForFormat(tex.Format);
        if (bpp != slice.BytesPerPixel || !slice.Buffer) {
            RecycleBuffer(bucket, slice.Buffer);
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }

        // Update owned CPU backing store without cloning the entire multi-megabyte atlas.
        if (tex.MutablePixels && tex.Pixels.get() == tex.MutablePixels.get()) {
            const std::size_t sliceStride = static_cast<std::size_t>(tex.Width) * tex.Height * bpp;
            const std::size_t dstRowStride = static_cast<std::size_t>(tex.Width) * bpp;
            std::uint8_t* dstSlice = tex.MutablePixels->data() + static_cast<std::size_t>(slice.Layer) * sliceStride;
            for (std::uint32_t row = 0u; row < slice.Height; ++row) {
                std::memcpy(dstSlice + static_cast<std::size_t>(slice.Y + row) * dstRowStride +
                                static_cast<std::size_t>(slice.X) * bpp,
                            slice.Buffer->data() + static_cast<std::size_t>(row) * slice.RowPitchBytes,
                            slice.RowPitchBytes);
            }
        }

        ++tex.LastUpdateSeq;
        ExtensionProceduralTextureSubrect patch{};
        patch.Layer = slice.Layer;
        patch.X = slice.X;
        patch.Y = slice.Y;
        patch.Width = slice.Width;
        patch.Height = slice.Height;
        patch.RowPitchBytes = slice.RowPitchBytes;
        patch.UpdateSeq = tex.LastUpdateSeq;
        patch.Pixels = std::move(slice.Buffer);
        if (tex.RecentSubrects.size() >= 128u) {
            tex.RecentSubrects.erase(tex.RecentSubrects.begin());
        }
        tex.RecentSubrects.push_back(std::move(patch));
        ++tex.ContentRevision;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.DiscardTextureStagingSlice = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                        std::uint64_t sliceHandle) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateStagingScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        auto& bucket = bIt->second;
        const auto sIt = bucket.ActiveStagingSlices.find(sliceHandle);
        if (sIt == bucket.ActiveStagingSlices.end()) return SDK::ProceduralGeometryStatus::NotFound;
        auto buf = std::move(sIt->second.Buffer);
        bucket.ActiveStagingSlices.erase(sIt);
        const std::uint64_t releasedBytes = buf ? buf->size() : 0ull;
        MemoryTelemetryRegistry::Get().RecordFree(GetTerrainStagingRingDomainId(), releasedBytes);
        RecycleBuffer(bucket, buf);
        return SDK::ProceduralGeometryStatus::Ok;
    };
}

} // namespace Kite::PluginServicesDetail
