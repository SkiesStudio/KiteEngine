#include "PluginServicesInternal.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite::PluginServicesDetail {

namespace {

std::size_t BytesPerPixelForProceduralFormat(ExtensionProceduralTextureFormat fmt) {
    switch (fmt) {
        case ExtensionProceduralTextureFormat::RGBA8_UNORM: return 4u;
        case ExtensionProceduralTextureFormat::R8_UNORM:    return 1u;
        case ExtensionProceduralTextureFormat::R16_UNORM:   return 2u;
        case ExtensionProceduralTextureFormat::RG16_FLOAT:  return 4u;
        case ExtensionProceduralTextureFormat::R32_FLOAT:   return 4u;
        default: return 0u;
    }
}

bool TryToExtensionTextureFormat(SDK::ProceduralTextureFormat fmt, ExtensionProceduralTextureFormat& outFmt) {
    switch (fmt) {
        case SDK::ProceduralTextureFormat::RGBA8_UNORM: outFmt = ExtensionProceduralTextureFormat::RGBA8_UNORM; return true;
        case SDK::ProceduralTextureFormat::R8_UNORM:    outFmt = ExtensionProceduralTextureFormat::R8_UNORM; return true;
        case SDK::ProceduralTextureFormat::R16_UNORM:   outFmt = ExtensionProceduralTextureFormat::R16_UNORM; return true;
        case SDK::ProceduralTextureFormat::RG16_FLOAT:  outFmt = ExtensionProceduralTextureFormat::RG16_FLOAT; return true;
        case SDK::ProceduralTextureFormat::R32_FLOAT:   outFmt = ExtensionProceduralTextureFormat::R32_FLOAT; return true;
        default: return false;
    }
}

SDK::ProceduralGeometryStatus ValidateProceduralScene(void* user,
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

OwnerProceduralBucket* EnsureOwnerProceduralBucket(PluginServiceSession::State& state,
                                                   PluginScene& scene,
                                                   std::uint64_t owner) {
    auto ctx = state.EnsureOwner(owner);
    if (!ctx || !ctx->Code) return nullptr;
    auto& bucket = scene.ProceduralBuckets[owner];
    if (!bucket.CodeLease) bucket.CodeLease = ctx->Code;
    return &bucket;
}

bool ValidateAndCopyLOD(const SDK::ProceduralMeshLODDescPOD& src, ExtensionProceduralLODLevel& outLOD,
                        SDK::ProceduralGeometryStatus& outStatus) {
    if (src.StructSize != sizeof(SDK::ProceduralMeshLODDescPOD)) {
        outStatus = SDK::ProceduralGeometryStatus::InvalidArgument;
        return false;
    }
    if (src.Version != SDK::Version) {
        outStatus = SDK::ProceduralGeometryStatus::UnsupportedVersion;
        return false;
    }
    if (!src.Vertices || src.VertexCount == 0u || !src.Indices || src.IndexCount == 0u ||
        !std::isfinite(src.MaxDistance) || src.MaxDistance < 0.0f) {
        outStatus = SDK::ProceduralGeometryStatus::InvalidArgument;
        return false;
    }
    auto verts = std::make_shared<std::vector<ExtensionProceduralVertex>>(src.VertexCount);
    static_assert(sizeof(ExtensionProceduralVertex) == sizeof(SDK::ProceduralVertexPOD));
    std::memcpy(verts->data(), src.Vertices, static_cast<std::size_t>(src.VertexCount) * sizeof(ExtensionProceduralVertex));
    auto indices = std::make_shared<std::vector<std::uint32_t>>(src.Indices, src.Indices + src.IndexCount);
    outLOD.Vertices = std::move(verts);
    outLOD.Indices = std::move(indices);
    outLOD.MaxDistance = src.MaxDistance;
    outStatus = SDK::ProceduralGeometryStatus::Ok;
    return true;
}

SDK::ProceduralGeometryStatus UpsertMeshProxyLODImpl(void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                     std::uint64_t proxyId, std::uint32_t lodIndex,
                                                     const SDK::ProceduralMeshLODDescPOD* lod) {
    PluginServiceSession::State* st = nullptr;
    PluginScene* scene = nullptr;
    if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
        return s;
    if (!lod || lodIndex >= 4u) return SDK::ProceduralGeometryStatus::InvalidArgument;
    const auto bIt = scene->ProceduralBuckets.find(owner);
    if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
    const auto pIt = bIt->second.Proxies.find(proxyId);
    if (pIt == bIt->second.Proxies.end()) return SDK::ProceduralGeometryStatus::NotFound;

    ExtensionProceduralLODLevel built;
    SDK::ProceduralGeometryStatus status = SDK::ProceduralGeometryStatus::Ok;
    if (!ValidateAndCopyLOD(*lod, built, status)) return status;

    pIt->second.LODs[lodIndex] = std::move(built);
    pIt->second.LODCount = std::max(pIt->second.LODCount, lodIndex + 1u);
    ++pIt->second.ContentRevision;
    return SDK::ProceduralGeometryStatus::Ok;
}

} // namespace

void InitProceduralGeometryService(PluginServiceSession::State& state) {
    state.ProceduralApi = {};
    state.ProceduralApi.StructSize = sizeof(SDK::ProceduralGeometryService);
    state.ProceduralApi.Version = SDK::Version;
    state.ProceduralApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    state.ProceduralApi.User = &state;

    state.ProceduralApi.CreateMeshProxy = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                             const SDK::ProceduralMeshProxyDescPOD* desc,
                                             std::uint64_t* outProxyId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!desc || !outProxyId || desc->StructSize != sizeof(SDK::ProceduralMeshProxyDescPOD))
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(desc->Position) || !IsFiniteQuat4(desc->RotationWxyz) || !IsFiniteFloat3(desc->Scale) ||
            !IsFiniteFloat3(desc->LocalBoundsMin) || !IsFiniteFloat3(desc->LocalBoundsMax)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        if (desc->AttachedEntity.Scene != 0ull && desc->AttachedEntity.Scene != sceneId) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t proxyId = scene->NextProceduralProxyId++;
        StoredProceduralProxy proxy;
        proxy.ProxyId = proxyId;
        proxy.EntityHandle = desc->AttachedEntity.Entity;
        std::copy_n(desc->Position, 3, proxy.Position.begin());
        std::copy_n(desc->RotationWxyz, 4, proxy.RotationWxyz.begin());
        std::copy_n(desc->Scale, 3, proxy.Scale.begin());
        std::copy_n(desc->LocalBoundsMin, 3, proxy.LocalBoundsMin.begin());
        std::copy_n(desc->LocalBoundsMax, 3, proxy.LocalBoundsMax.begin());
        proxy.UseEntityTransform = (desc->UseEntityTransform != 0u);
        proxy.Visible = (desc->Visible != 0u);
        proxy.CastsShadows = (desc->CastsShadows != 0u);
        if (desc->MaterialPath) proxy.MaterialPath = desc->MaterialPath;
        bucket->Proxies.emplace(proxyId, std::move(proxy));
        *outProxyId = proxyId;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UpdateMeshProxy = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                             std::uint64_t proxyId, const SDK::ProceduralMeshLODDescPOD* lod0) -> SDK::ProceduralGeometryStatus {
        return UpsertMeshProxyLODImpl(user, owner, sceneId, proxyId, 0u, lod0);
    };

    state.ProceduralApi.UpsertMeshProxyLOD = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                std::uint64_t proxyId, std::uint32_t lodIndex,
                                                const SDK::ProceduralMeshLODDescPOD* lod) -> SDK::ProceduralGeometryStatus {
        return UpsertMeshProxyLODImpl(user, owner, sceneId, proxyId, lodIndex, lod);
    };

    state.ProceduralApi.SetProxyLODChain = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                              std::uint64_t proxyId, const SDK::ProceduralMeshLODDescPOD* lods,
                                              std::uint32_t lodCount) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!lods || lodCount == 0u || lodCount > 4u) return SDK::ProceduralGeometryStatus::InvalidArgument;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto pIt = bIt->second.Proxies.find(proxyId);
        if (pIt == bIt->second.Proxies.end()) return SDK::ProceduralGeometryStatus::NotFound;

        std::array<ExtensionProceduralLODLevel, 4> staged;
        for (std::uint32_t i = 0; i < lodCount; ++i) {
            SDK::ProceduralGeometryStatus status = SDK::ProceduralGeometryStatus::Ok;
            if (!ValidateAndCopyLOD(lods[i], staged[i], status)) return status;
        }
        pIt->second.LODs = std::move(staged);
        pIt->second.LODCount = lodCount;
        ++pIt->second.ContentRevision;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.DestroyMeshProxy = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                              std::uint64_t proxyId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        if (bIt->second.Proxies.erase(proxyId) == 0u) return SDK::ProceduralGeometryStatus::NotFound;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UpsertProceduralTexture = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                     std::uint64_t textureId, const SDK::ProceduralTextureDescPOD* desc,
                                                     std::uint64_t* outTextureId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!desc || desc->StructSize != sizeof(SDK::ProceduralTextureDescPOD))
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        ExtensionProceduralTextureFormat extFmt = ExtensionProceduralTextureFormat::RGBA8_UNORM;
        if (!TryToExtensionTextureFormat(desc->Format, extFmt))
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        const std::uint32_t layers = std::max(1u, desc->ArrayLayers);
        const std::size_t bpp = BytesPerPixelForProceduralFormat(extFmt);
        if (desc->Width == 0u || desc->Height == 0u || desc->Width > 8192u || desc->Height > 8192u || layers > 2048u || bpp == 0u)
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        const std::uint64_t expectedBytes = static_cast<std::uint64_t>(desc->Width) * desc->Height * layers * bpp;
        if (!desc->PixelData || desc->ByteSize < expectedBytes)
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (textureId == 0ull && !outTextureId)
            return SDK::ProceduralGeometryStatus::InvalidArgument;

        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t assignedId = (textureId != 0ull) ? textureId : scene->NextProceduralTextureId++;
        auto& tex = bucket->Textures[assignedId];
        tex.TextureId = assignedId;
        tex.Width = desc->Width;
        tex.Height = desc->Height;
        tex.ArrayLayers = layers;
        tex.IsTextureArray = (desc->IsTextureArray != 0u) || layers > 1u;
        tex.FromAssets = false;
        tex.Format = extFmt;
        tex.SRGB = (desc->SRGB != 0u);
        tex.AssetPaths.clear();
        auto copy = std::make_shared<std::vector<std::uint8_t>>(expectedBytes);
        std::memcpy(copy->data(), desc->PixelData, static_cast<std::size_t>(expectedBytes));
        tex.MutablePixels = copy;
        tex.Pixels = std::move(copy);
        tex.RecentSubrects.clear();
        ++tex.ContentRevision;
        if (outTextureId) *outTextureId = assignedId;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.CreateTextureArrayFromAssets = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                          std::uint64_t textureId, const char* const* assetPaths,
                                                          std::uint32_t layerCount, bool srgb,
                                                          std::uint64_t* outTextureId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!assetPaths || layerCount == 0u || layerCount > 64u)
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (textureId == 0ull && !outTextureId)
            return SDK::ProceduralGeometryStatus::InvalidArgument;

        std::vector<std::string> copiedPaths;
        copiedPaths.reserve(layerCount);
        for (std::uint32_t i = 0; i < layerCount; ++i) {
            if (!assetPaths[i] || assetPaths[i][0] == '\0')
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            copiedPaths.emplace_back(assetPaths[i]);
        }

        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t assignedId = (textureId != 0ull) ? textureId : scene->NextProceduralTextureId++;
        auto& tex = bucket->Textures[assignedId];
        tex.TextureId = assignedId;
        tex.Width = 0;
        tex.Height = 0;
        tex.ArrayLayers = layerCount;
        tex.IsTextureArray = true;
        tex.FromAssets = true;
        tex.Format = ExtensionProceduralTextureFormat::RGBA8_UNORM;
        tex.SRGB = srgb;
        tex.MutablePixels.reset();
        tex.Pixels.reset();
        tex.RecentSubrects.clear();
        tex.AssetPaths = std::move(copiedPaths);
        ++tex.ContentRevision;
        if (outTextureId) *outTextureId = assignedId;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UpdateTextureRegion = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                 std::uint64_t textureId, std::uint32_t layer,
                                                 std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height,
                                                 const void* pixelData, std::uint64_t byteSize) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto tIt = bIt->second.Textures.find(textureId);
        if (tIt == bIt->second.Textures.end()) return SDK::ProceduralGeometryStatus::NotFound;

        auto& tex = tIt->second;
        if (tex.FromAssets || !tex.Pixels) return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (layer >= tex.ArrayLayers || width == 0u || height == 0u ||
            x + width > tex.Width || y + height > tex.Height) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        const std::size_t bpp = BytesPerPixelForProceduralFormat(tex.Format);
        const std::uint64_t srcRowBytes = static_cast<std::uint64_t>(width) * bpp;
        const std::uint64_t requiredBytes = srcRowBytes * height;
        if (!pixelData || byteSize < requiredBytes) return SDK::ProceduralGeometryStatus::InvalidArgument;

        const std::size_t sliceStride = static_cast<std::size_t>(tex.Width) * tex.Height * bpp;
        const std::size_t dstRowStride = static_cast<std::size_t>(tex.Width) * bpp;
        const auto* src = static_cast<const std::uint8_t*>(pixelData);
        if (tex.MutablePixels && tex.Pixels.get() == tex.MutablePixels.get()) {
            std::uint8_t* dstSlice = tex.MutablePixels->data() + static_cast<std::size_t>(layer) * sliceStride;
            for (std::uint32_t row = 0; row < height; ++row) {
                std::memcpy(dstSlice + (static_cast<std::size_t>(y + row) * dstRowStride) + static_cast<std::size_t>(x) * bpp,
                            src + static_cast<std::size_t>(row) * srcRowBytes,
                            static_cast<std::size_t>(srcRowBytes));
            }
        }
        auto patchBytes = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(requiredBytes));
        std::memcpy(patchBytes->data(), src, static_cast<std::size_t>(requiredBytes));
        ++tex.LastUpdateSeq;
        ExtensionProceduralTextureSubrect patch{};
        patch.Layer = layer;
        patch.X = x;
        patch.Y = y;
        patch.Width = width;
        patch.Height = height;
        patch.RowPitchBytes = static_cast<std::uint32_t>(srcRowBytes);
        patch.UpdateSeq = tex.LastUpdateSeq;
        patch.Pixels = std::move(patchBytes);
        if (tex.RecentSubrects.size() >= 128u) {
            tex.RecentSubrects.erase(tex.RecentSubrects.begin());
        }
        tex.RecentSubrects.push_back(std::move(patch));
        ++tex.ContentRevision;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.DestroyProceduralTexture = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                      std::uint64_t textureId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        if (bIt->second.Textures.erase(textureId) == 0u) return SDK::ProceduralGeometryStatus::NotFound;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.SetProxyMaterialAndOverrides = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                          std::uint64_t proxyId, const char* materialPath,
                                                          const SDK::ProceduralScalarOverridePOD* scalars, std::uint32_t scalarCount,
                                                          const SDK::ProceduralTextureBindingPOD* textures, std::uint32_t textureCount) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if ((scalarCount > 0u && !scalars) || (textureCount > 0u && !textures) ||
            scalarCount > 64u || textureCount > 16u) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto pIt = bIt->second.Proxies.find(proxyId);
        if (pIt == bIt->second.Proxies.end()) return SDK::ProceduralGeometryStatus::NotFound;

        std::vector<ExtensionProceduralScalarOverride> nextScalars;
        nextScalars.reserve(scalarCount);
        for (std::uint32_t i = 0; i < scalarCount; ++i) {
            const auto& sc = scalars[i];
            if (sc.StructSize != sizeof(SDK::ProceduralScalarOverridePOD))
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            if (sc.Version != SDK::Version) return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            if (!sc.Name || sc.Name[0] == '\0' || sc.ComponentCount < 1u || sc.ComponentCount > 4u)
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            ExtensionProceduralScalarOverride dst;
            dst.Name = sc.Name;
            dst.ComponentCount = sc.ComponentCount;
            std::copy_n(sc.Value, 4, dst.Value.begin());
            nextScalars.push_back(std::move(dst));
        }

        std::vector<ExtensionProceduralTextureBinding> nextTextures;
        nextTextures.reserve(textureCount);
        for (std::uint32_t i = 0; i < textureCount; ++i) {
            const auto& tb = textures[i];
            if (tb.StructSize != sizeof(SDK::ProceduralTextureBindingPOD))
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            if (tb.Version != SDK::Version) return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            if (!tb.SlotName || tb.SlotName[0] == '\0')
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            ExtensionProceduralTextureBinding dst;
            dst.SlotName = tb.SlotName;
            dst.OwnerId = owner;
            dst.TextureId = tb.TextureId;
            nextTextures.push_back(std::move(dst));
        }

        pIt->second.MaterialPath = materialPath ? materialPath : "";
        pIt->second.ScalarOverrides = std::move(nextScalars);
        pIt->second.TextureBindings = std::move(nextTextures);
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.SetProxyTransformAndBounds = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                        std::uint64_t proxyId, const float* pos3, const float* rotWxyz4,
                                                        const float* scale3, const float* boundsMin3, const float* boundsMax3,
                                                        bool useEntityTransform) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if ((pos3 && !IsFiniteFloat3(pos3)) || (rotWxyz4 && !IsFiniteQuat4(rotWxyz4)) ||
            (scale3 && !IsFiniteFloat3(scale3)) || (boundsMin3 && !IsFiniteFloat3(boundsMin3)) ||
            (boundsMax3 && !IsFiniteFloat3(boundsMax3))) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto pIt = bIt->second.Proxies.find(proxyId);
        if (pIt == bIt->second.Proxies.end()) return SDK::ProceduralGeometryStatus::NotFound;

        if (pos3) std::copy_n(pos3, 3, pIt->second.Position.begin());
        if (rotWxyz4) std::copy_n(rotWxyz4, 4, pIt->second.RotationWxyz.begin());
        if (scale3) std::copy_n(scale3, 3, pIt->second.Scale.begin());
        if (boundsMin3) std::copy_n(boundsMin3, 3, pIt->second.LocalBoundsMin.begin());
        if (boundsMax3) std::copy_n(boundsMax3, 3, pIt->second.LocalBoundsMax.begin());
        pIt->second.UseEntityTransform = useEntityTransform;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.SetProxyVisibility = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                std::uint64_t proxyId, bool visible, bool castsShadows) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto pIt = bIt->second.Proxies.find(proxyId);
        if (pIt == bIt->second.Proxies.end()) return SDK::ProceduralGeometryStatus::NotFound;
        pIt->second.Visible = visible;
        pIt->second.CastsShadows = castsShadows;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UpsertInstancedBatch = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   std::uint64_t batchId, const SDK::InstancedBatchDescPOD* desc,
                                                   std::uint64_t* outBatchId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!desc || desc->StructSize != sizeof(SDK::InstancedBatchDescPOD))
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (desc->Version != SDK::Version)
            return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        if (!IsFiniteFloat3(desc->BoundsMin) || !IsFiniteFloat3(desc->BoundsMax) ||
            desc->InlineLODCount > 4u || (desc->InlineLODCount > 0u && !desc->InlineLODs) ||
            (desc->InstanceCount > 0u && !desc->Instances) ||
            !std::isfinite(desc->CullDistance) || !std::isfinite(desc->ScaleToZeroStart) ||
            !std::isfinite(desc->DitherTransitionWidth)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        OwnerProceduralBucket* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t assignedId = (batchId != 0u) ? batchId : scene->NextInstancedBatchId++;
        if (batchId != 0u && assignedId >= scene->NextInstancedBatchId) {
            scene->NextInstancedBatchId = assignedId + 1u;
        }

        StoredInstancedBatch stored{};
        if (const auto prev = bucket->InstancedBatches.find(assignedId); prev != bucket->InstancedBatches.end()) {
            stored.ContentRevision = prev->second.ContentRevision + 1u;
        }
        stored.BatchId = assignedId;
        std::copy_n(desc->BoundsMin, 3, stored.BoundsMin.begin());
        std::copy_n(desc->BoundsMax, 3, stored.BoundsMax.begin());
        stored.ShadowPolicy = static_cast<ExtensionFoliageShadowPolicy>(desc->ShadowPolicy);
        stored.Visible = (desc->Visible != 0u);
        stored.EnableNanite = (desc->RenderFlags & SDK::kInstancedBatchFlagDisableNanite) == 0u;
        stored.CullDistance = desc->CullDistance;
        stored.ScaleToZeroStart = desc->ScaleToZeroStart;
        stored.DitherTransitionWidth = desc->DitherTransitionWidth;
        stored.SpeciesId = desc->SpeciesId ? desc->SpeciesId : "";
        stored.MaterialPath = desc->MaterialPath ? desc->MaterialPath : "";
        stored.LODCount = std::min<std::uint32_t>(std::max<std::uint32_t>(1u, desc->LODCount), 4u);
        for (std::uint32_t li = 0; li < stored.LODCount; ++li) {
            if (desc->MeshPaths && desc->MeshPaths[li]) stored.MeshPaths[li] = desc->MeshPaths[li];
            if (desc->LODDistances && std::isfinite(desc->LODDistances[li])) stored.LODDistances[li] = desc->LODDistances[li];
        }
        stored.ImpostorAlbedoPath = desc->ImpostorAlbedoPath ? desc->ImpostorAlbedoPath : "";
        stored.ImpostorNormalPath = desc->ImpostorNormalPath ? desc->ImpostorNormalPath : "";
        stored.ImpostorDepthPath = desc->ImpostorDepthPath ? desc->ImpostorDepthPath : "";

        stored.InlineLODCount = desc->InlineLODCount;
        for (std::uint32_t li = 0; li < desc->InlineLODCount; ++li) {
            SDK::ProceduralGeometryStatus lodStatus = SDK::ProceduralGeometryStatus::Ok;
            if (!ValidateAndCopyLOD(desc->InlineLODs[li], stored.InlineLODs[li], lodStatus)) {
                return lodStatus;
            }
        }

        auto copied = std::make_shared<std::vector<ExtensionFoliageInstancePOD>>(desc->InstanceCount);
        if (desc->InstanceCount > 0u) {
            static_assert(sizeof(ExtensionFoliageInstancePOD) == sizeof(SDK::FoliageInstancePOD));
            std::memcpy(copied->data(), desc->Instances,
                        static_cast<std::size_t>(desc->InstanceCount) * sizeof(ExtensionFoliageInstancePOD));
        }
        stored.Instances = std::move(copied);
        const std::size_t wordCount = (static_cast<std::size_t>(desc->InstanceCount) + 63u) / 64u;
        stored.VisibilityBitmask.assign(wordCount, ~0ull);
        for (std::size_t idx = 0; idx < desc->InstanceCount; ++idx) {
            if (((*stored.Instances)[idx].DensityAndMaskFlags & 0x1u) == 0u) {
                stored.VisibilityBitmask[idx >> 6u] &= ~(1ull << (idx & 63u));
            }
        }

        bucket->InstancedBatches[assignedId] = std::move(stored);
        if (outBatchId) *outBatchId = assignedId;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UpdateInstancedMask = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                  std::uint64_t batchId, const std::uint64_t* bitmaskWords,
                                                  std::uint32_t wordCount) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (wordCount > 0u && !bitmaskWords) return SDK::ProceduralGeometryStatus::InvalidArgument;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        const auto batchIt = bIt->second.InstancedBatches.find(batchId);
        if (batchIt == bIt->second.InstancedBatches.end()) return SDK::ProceduralGeometryStatus::NotFound;

        auto& batch = batchIt->second;
        if (wordCount > 0u) {
            batch.VisibilityBitmask.assign(bitmaskWords, bitmaskWords + wordCount);
        } else {
            batch.VisibilityBitmask.clear();
        }
        if (batch.Instances) {
            const std::size_t n = batch.Instances->size();
            for (std::size_t i = 0; i < n; ++i) {
                const std::size_t w = i >> 6u;
                const bool visible = (w < batch.VisibilityBitmask.size())
                    ? (((batch.VisibilityBitmask[w] >> (i & 63u)) & 1ull) != 0ull)
                    : true;
                auto& flags = (*batch.Instances)[i].DensityAndMaskFlags;
                if (visible) flags |= 0x1u;
                else flags &= ~0x1u;
            }
        }
        ++batch.ContentRevision;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.DestroyInstancedBatch = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                    std::uint64_t batchId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        if (bIt->second.InstancedBatches.erase(batchId) == 0u) return SDK::ProceduralGeometryStatus::NotFound;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.SetFoliageInteractionStamps = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                          const SDK::FoliageBendStampPOD* stamps,
                                                          std::uint32_t stampCount) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (stampCount > 0u && !stamps) return SDK::ProceduralGeometryStatus::InvalidArgument;
        OwnerProceduralBucket* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        std::vector<StoredFoliageBendStamp> next;
        next.reserve(stampCount);
        for (std::uint32_t i = 0; i < stampCount; ++i) {
            const auto& stPod = stamps[i];
            if (stPod.StructSize != sizeof(SDK::FoliageBendStampPOD))
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            if (stPod.Version != SDK::Version)
                return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            if (!IsFiniteFloat3(stPod.Position) || !IsFiniteFloat3(stPod.Velocity) ||
                !std::isfinite(stPod.Radius) || stPod.Radius < 0.0f ||
                !std::isfinite(stPod.Strength) || stPod.Strength < 0.0f) {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            StoredFoliageBendStamp dst;
            dst.StampId = i + 1u;
            std::copy_n(stPod.Position, 3, dst.Position.begin());
            dst.Radius = stPod.Radius;
            std::copy_n(stPod.Velocity, 3, dst.Velocity.begin());
            dst.Strength = stPod.Strength;
            next.push_back(std::move(dst));
        }
        bucket->BendStamps = std::move(next);
        return SDK::ProceduralGeometryStatus::Ok;
    };

    InitProceduralGeometryService_Nanite(state);
    InitProceduralGeometryService_Staging(state);

    state.ProceduralApi.UpsertWaterBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                             std::uint64_t waterId, const SDK::WaterBodyDescPOD* desc,
                                             std::uint64_t* outWaterId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!desc || desc->StructSize != sizeof(SDK::WaterBodyDescPOD))
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        if (!std::isfinite(desc->WorldOriginD[0]) || !std::isfinite(desc->WorldOriginD[1]) ||
            !std::isfinite(desc->WorldOriginD[2]) || !IsFiniteFloat3(desc->BoundsMin) ||
            !IsFiniteFloat3(desc->BoundsMax) || !IsFiniteFloat3(desc->AbsorptionRGB) ||
            !IsFiniteFloat3(desc->ScatterRGB) || !std::isfinite(desc->SwellAmplitude) ||
            !std::isfinite(desc->SwellWavelength) || !std::isfinite(desc->FlowSpeed) ||
            !std::isfinite(desc->FluidDensity)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t resolvedId = (waterId != 0ull) ? waterId : scene->NextWaterBodyId++;
        StoredWaterBody body;
        body.WaterId = resolvedId;
        body.EntityHandle = desc->EntityHandle;
        body.MeshProxyId = desc->MeshProxyId;
        if (desc->ContentRevision != 0ull) {
            body.ContentRevision = desc->ContentRevision;
        } else if (const auto prev = bucket->WaterBodies.find(resolvedId); prev != bucket->WaterBodies.end()) {
            body.ContentRevision = prev->second.ContentRevision + 1ull;
        }
        body.Kind = static_cast<ExtensionWaterBodyKind>(static_cast<std::uint8_t>(desc->Kind));
        body.Flags = desc->Flags;
        std::copy_n(desc->WorldOriginD, 3, body.WorldOriginD.begin());
        std::copy_n(desc->BoundsMin, 3, body.BoundsMin.begin());
        std::copy_n(desc->BoundsMax, 3, body.BoundsMax.begin());
        body.SwellAmplitude = desc->SwellAmplitude;
        body.SwellWavelength = desc->SwellWavelength;
        body.SwellSteepness = desc->SwellSteepness;
        body.Choppiness = desc->Choppiness;
        body.WindCoupling = desc->WindCoupling;
        body.WindDirectionDeg = desc->WindDirectionDeg;
        body.WaveOctaves = desc->WaveOctaves;
        body.ClipmapRadiusMeters = desc->ClipmapRadiusMeters;
        body.ClipmapBaseCellMeters = desc->ClipmapBaseCellMeters;
        body.ClipmapRingCount = desc->ClipmapRingCount;
        body.DepthMeters = desc->DepthMeters;
        body.ShorelineWidth = desc->ShorelineWidth;
        body.FlowSpeed = desc->FlowSpeed;
        body.FluidDensity = desc->FluidDensity;
        std::copy_n(desc->AbsorptionRGB, 3, body.AbsorptionRGB.begin());
        std::copy_n(desc->ScatterRGB, 3, body.ScatterRGB.begin());
        body.Turbidity = desc->Turbidity;
        body.SubsurfaceStrength = desc->SubsurfaceStrength;
        body.IndexOfRefraction = desc->IndexOfRefraction;
        body.RefractionDistortion = desc->RefractionDistortion;
        body.NormalStrength = desc->NormalStrength;
        body.Roughness = desc->Roughness;
        body.FoamDepthFadeMeters = desc->FoamDepthFadeMeters;
        body.FoamCrestThreshold = desc->FoamCrestThreshold;
        body.CausticsIntensity = desc->CausticsIntensity;
        body.ShorelineWetnessHeight = desc->ShorelineWetnessHeight;
        body.MaterialPath = desc->MaterialPath ? desc->MaterialPath : "";

        bucket->WaterBodies[resolvedId] = std::move(body);
        if (outWaterId) *outWaterId = resolvedId;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.DestroyWaterBody = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                              std::uint64_t waterId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        if (bIt->second.WaterBodies.erase(waterId) == 0u) return SDK::ProceduralGeometryStatus::NotFound;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.SetWaterWakeStamps = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                const SDK::WaterWakeStampPOD* stamps,
                                                std::uint32_t stampCount) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (stampCount > 0u && !stamps) return SDK::ProceduralGeometryStatus::InvalidArgument;
        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        std::vector<StoredWaterWakeStamp> next;
        next.reserve(stampCount);
        for (std::uint32_t i = 0; i < stampCount; ++i) {
            const auto& ws = stamps[i];
            if (ws.StructSize != sizeof(SDK::WaterWakeStampPOD))
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            if (ws.Version != SDK::Version)
                return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            if (!std::isfinite(ws.WorldPositionD[0]) || !std::isfinite(ws.WorldPositionD[1]) ||
                !std::isfinite(ws.WorldPositionD[2]) || !std::isfinite(ws.RadiusMeters) ||
                ws.RadiusMeters < 0.0f || !std::isfinite(ws.VelocityXZ[0]) ||
                !std::isfinite(ws.VelocityXZ[1]) || !std::isfinite(ws.Strength) ||
                !std::isfinite(ws.TurbidityDeposit)) {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            StoredWaterWakeStamp dst;
            dst.StampId = i + 1u;
            std::copy_n(ws.WorldPositionD, 3, dst.WorldPositionD.begin());
            dst.RadiusMeters = ws.RadiusMeters;
            std::copy_n(ws.VelocityXZ, 2, dst.VelocityXZ.begin());
            dst.Strength = ws.Strength;
            dst.TurbidityDeposit = ws.TurbidityDeposit;
            dst.Flags = ws.Flags;
            next.push_back(std::move(dst));
        }
        bucket->WaterWakeStamps = std::move(next);
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.SetTerrainClipmap = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                               std::uint64_t clipmapId, const SDK::TerrainClipmapDescPOD* desc,
                                               std::uint64_t* outClipmapId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (!desc || desc->StructSize != sizeof(SDK::TerrainClipmapDescPOD))
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        if (desc->Version != SDK::Version) return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        if (!std::isfinite(desc->WorldOriginD[0]) || !std::isfinite(desc->WorldOriginD[1]) ||
            !std::isfinite(desc->WorldOriginD[2]) || !IsFiniteFloat3(desc->BoundsMin) ||
            !IsFiniteFloat3(desc->BoundsMax) || !std::isfinite(desc->SpacingMeters) ||
            desc->SpacingMeters <= 0.0f || !std::isfinite(desc->BaseCellMeters) ||
            desc->BaseCellMeters <= 0.0f || !std::isfinite(desc->ClipmapRadiusMeters) ||
            desc->ClipmapRadiusMeters <= 0.0f || !std::isfinite(desc->ElevationMeters) ||
            !std::isfinite(desc->MinHeightMeters) || !std::isfinite(desc->MaxHeightMeters) ||
            !std::isfinite(desc->DeformGridMeters) || desc->DeformGridMeters <= 0.0f ||
            !std::isfinite(desc->CollisionDeformThreshold) || !std::isfinite(desc->RTProxyRadiusMeters)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t resolvedId = (clipmapId != 0ull) ? clipmapId : scene->NextTerrainClipmapId++;
        StoredTerrainClipmap dst;
        dst.ClipmapId = resolvedId;
        dst.EntityHandle = desc->EntityHandle;
        if (desc->ContentRevision != 0ull) {
            dst.ContentRevision = desc->ContentRevision;
        } else if (const auto prev = bucket->TerrainClipmaps.find(resolvedId); prev != bucket->TerrainClipmaps.end()) {
            dst.ContentRevision = prev->second.ContentRevision + 1ull;
        }
        dst.Flags = desc->Flags;
        dst.ClipmapRings = std::clamp(desc->ClipmapRings, 1u, 16u);
        dst.HeightmapAtlasTexId = desc->HeightmapAtlasTexId;
        dst.Splat0AtlasTexId = desc->Splat0AtlasTexId;
        dst.Splat1AtlasTexId = desc->Splat1AtlasTexId;
        dst.HoleMaskTexId = desc->HoleMaskTexId;
        dst.AlbedoArrayTexId = desc->AlbedoArrayTexId;
        dst.NormalArrayTexId = desc->NormalArrayTexId;
        dst.ORMArrayTexId = desc->ORMArrayTexId;
        std::copy_n(desc->WorldOriginD, 3, dst.WorldOriginD.begin());
        std::copy_n(desc->BoundsMin, 3, dst.BoundsMin.begin());
        std::copy_n(desc->BoundsMax, 3, dst.BoundsMax.begin());
        dst.SpacingMeters = desc->SpacingMeters;
        dst.BaseCellMeters = desc->BaseCellMeters;
        dst.ClipmapRadiusMeters = desc->ClipmapRadiusMeters;
        dst.ElevationMeters = desc->ElevationMeters;
        dst.MinHeightMeters = desc->MinHeightMeters;
        dst.MaxHeightMeters = desc->MaxHeightMeters;
        dst.TileVertsPerSide = (desc->TileVertsPerSide > 0u) ? desc->TileVertsPerSide : 129u;
        dst.AtlasGridTilesX = (desc->AtlasGridTilesX > 0u) ? desc->AtlasGridTilesX : 1u;
        dst.AtlasGridTilesZ = (desc->AtlasGridTilesZ > 0u) ? desc->AtlasGridTilesZ : 1u;
        dst.AtlasTexWidth = (desc->AtlasTexWidth > 0u) ? desc->AtlasTexWidth : 1u;
        dst.AtlasTexHeight = (desc->AtlasTexHeight > 0u) ? desc->AtlasTexHeight : 1u;
        dst.DeformGridMeters = desc->DeformGridMeters;
        dst.DeformResolution = (desc->DeformResolution > 0u) ? desc->DeformResolution : 1024u;
        dst.CollisionDeformThreshold = desc->CollisionDeformThreshold;
        dst.RTProxyRadiusMeters = desc->RTProxyRadiusMeters;
        dst.LayerCount = (desc->LayerCount > 0u) ? desc->LayerCount : 1u;
        dst.MaterialPath = desc->MaterialPath ? desc->MaterialPath : "";
        for (size_t i = 0u; i < 8u; ++i) {
            const float tv = desc->LayerTiling[i];
            dst.LayerTiling[i] = (std::isfinite(tv) && tv > 1e-4f) ? tv : 0.25f;
        }
        dst.POMHeightScale = (std::isfinite(desc->POMHeightScale) && desc->POMHeightScale >= 0.0f)
            ? std::clamp(desc->POMHeightScale, 0.0f, 0.5f) : 0.05f;

        bucket->TerrainClipmaps[resolvedId] = std::move(dst);
        UpdateTerrainClipmapTelemetry(*st);
        if (outClipmapId) *outClipmapId = resolvedId;
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.DestroyTerrainClipmap = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                   std::uint64_t clipmapId) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        if (bIt->second.TerrainClipmaps.erase(clipmapId) == 0u) return SDK::ProceduralGeometryStatus::NotFound;
        UpdateTerrainClipmapTelemetry(*st);
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.PushTerrainDeformStamps = [](void* user, std::uint64_t owner, std::uint64_t sceneId,
                                                     const SDK::TerrainDeformStampPOD* stamps,
                                                     std::uint32_t stampCount) -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateProceduralScene(user, owner, sceneId, st, scene); s != SDK::ProceduralGeometryStatus::Ok)
            return s;
        if (stampCount > 0u && !stamps) return SDK::ProceduralGeometryStatus::InvalidArgument;
        auto* bucket = EnsureOwnerProceduralBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        std::vector<StoredTerrainDeformStamp> next;
        next.reserve(stampCount);
        for (std::uint32_t i = 0; i < stampCount; ++i) {
            const auto& td = stamps[i];
            if (td.StructSize != sizeof(SDK::TerrainDeformStampPOD))
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            if (td.Version != SDK::Version)
                return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            if (!std::isfinite(td.WorldPositionD[0]) || !std::isfinite(td.WorldPositionD[1]) ||
                !std::isfinite(td.WorldPositionD[2]) || !std::isfinite(td.PrevWorldPositionD[0]) ||
                !std::isfinite(td.PrevWorldPositionD[1]) || !std::isfinite(td.PrevWorldPositionD[2]) ||
                !std::isfinite(td.RadiusMeters) || td.RadiusMeters <= 0.0f ||
                !std::isfinite(td.DepthDeltaMeters) || !std::isfinite(td.RimHeightMeters) ||
                !std::isfinite(td.ScorchOrMudFactor)) {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            StoredTerrainDeformStamp dst;
            dst.StampId = i + 1u;
            std::copy_n(td.WorldPositionD, 3, dst.WorldPositionD.begin());
            std::copy_n(td.PrevWorldPositionD, 3, dst.PrevWorldPositionD.begin());
            dst.RadiusMeters = td.RadiusMeters;
            dst.DepthDeltaMeters = td.DepthDeltaMeters;
            dst.RimHeightMeters = td.RimHeightMeters;
            dst.ScorchOrMudFactor = td.ScorchOrMudFactor;
            dst.Kind = static_cast<ExtensionTerrainDeformKind>(static_cast<std::uint8_t>(td.Kind));
            dst.Flags = td.Flags;
            next.push_back(std::move(dst));
        }
        bucket->TerrainDeformStamps = std::move(next);

        if (Scene* rtScene = scene->Scene.GetRuntimeScene()) {
            auto& vfx = rtScene->GetVFXSystem();
            constexpr std::size_t kMaxDebrisHashCache = 2048u;
            for (const auto& dst : bucket->TerrainDeformStamps) {
                if (dst.Kind != ExtensionTerrainDeformKind::Crater ||
                    (dst.Flags & static_cast<std::uint32_t>(SDK::TerrainDeformFlagSpawnDebris)) == 0u) {
                    continue;
                }
                const auto qmm = [](double v) -> std::uint64_t {
                    return static_cast<std::uint64_t>(static_cast<std::int64_t>(std::llround(v * 20.0)));
                };
                std::uint64_t h = 14695981039346656037ull;
                auto mix = [&](std::uint64_t v) {
                    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                };
                mix(qmm(dst.WorldPositionD[0]));
                mix(qmm(dst.WorldPositionD[1]));
                mix(qmm(dst.WorldPositionD[2]));
                mix(qmm(dst.RadiusMeters));
                mix(qmm(dst.DepthDeltaMeters));
                if (!bucket->TriggeredDebrisHashes.insert(h).second) {
                    continue;
                }
                bucket->TriggeredDebrisOrder.push_back(h);
                if (bucket->TriggeredDebrisOrder.size() > kMaxDebrisHashCache) {
                    const std::uint64_t evict = bucket->TriggeredDebrisOrder.front();
                    bucket->TriggeredDebrisOrder.pop_front();
                    bucket->TriggeredDebrisHashes.erase(evict);
                }
                const glm::vec3 worldPos(
                    static_cast<float>(dst.WorldPositionD[0]),
                    static_cast<float>(dst.WorldPositionD[1]),
                    static_cast<float>(dst.WorldPositionD[2]));
                (void)vfx.TriggerTerrainDeformDebrisBurst(
                    worldPos, dst.RadiusMeters, std::abs(dst.DepthDeltaMeters),
                    dst.ScorchOrMudFactor, rtScene->GetPhysicsScene());
            }
        }
        return SDK::ProceduralGeometryStatus::Ok;
    };
}

void UpdateTerrainClipmapTelemetry(const PluginServiceSession::State& state) {
    std::uint64_t clipBytes = 0ull;
    for (const auto& weak : state.Scenes) {
        if (const auto scene = std::dynamic_pointer_cast<PluginScene>(weak.lock())) {
            for (const auto& [ownerId, bucket] : scene->ProceduralBuckets) {
                (void)ownerId;
                for (const auto& [cid, tc] : bucket.TerrainClipmaps) {
                    (void)cid;
                    auto addTex = [&](std::uint64_t tid) {
                        if (tid == 0u) return;
                        if (const auto tIt = bucket.Textures.find(tid);
                            tIt != bucket.Textures.end() && tIt->second.Pixels) {
                            clipBytes += tIt->second.Pixels->size();
                        }
                    };
                    addTex(tc.HeightmapAtlasTexId);
                    addTex(tc.HoleMaskTexId);
                    addTex(tc.Splat0AtlasTexId);
                    addTex(tc.Splat1AtlasTexId);
                }
            }
        }
    }
    MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::TerrainClipmap, clipBytes);
}

} // namespace Kite::PluginServicesDetail
