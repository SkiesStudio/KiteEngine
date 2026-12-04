#include "PluginServicesInternal.hpp"
#include <algorithm>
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
        if (desc->Width == 0u || desc->Height == 0u || desc->Width > 8192u || desc->Height > 8192u || layers > 64u || bpp == 0u)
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
        tex.Pixels = std::move(copy);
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
        tex.Pixels.reset();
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

        auto nextPixels = std::make_shared<std::vector<std::uint8_t>>(*tex.Pixels);
        const std::size_t sliceStride = static_cast<std::size_t>(tex.Width) * tex.Height * bpp;
        const std::size_t dstRowStride = static_cast<std::size_t>(tex.Width) * bpp;
        const auto* src = static_cast<const std::uint8_t*>(pixelData);
        std::uint8_t* dstSlice = nextPixels->data() + static_cast<std::size_t>(layer) * sliceStride;
        for (std::uint32_t row = 0; row < height; ++row) {
            std::memcpy(dstSlice + (static_cast<std::size_t>(y + row) * dstRowStride) + static_cast<std::size_t>(x) * bpp,
                        src + static_cast<std::size_t>(row) * srcRowBytes,
                        static_cast<std::size_t>(srcRowBytes));
        }
        tex.Pixels = std::move(nextPixels);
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
}

} // namespace Kite::PluginServicesDetail
