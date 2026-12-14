#include <Kite/SceneExtraction.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RuntimeRenderTargetRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/SimulationClock.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/VFXMaterialBinding.hpp>
#include <Kite/VFXRenderPlanner.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AnimationPose.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <type_traits>
#include <unordered_map>

#include "SceneExtractionInternal.hpp"

namespace Kite {

    namespace Detail::SceneExtract {

        static_assert(sizeof(RenderPackedBoneMatrix3x4) == sizeof(PackedBoneMatrix3x4),
                      "RenderPackedBoneMatrix3x4 must match PackedBoneMatrix3x4 size (48 bytes)");
        static_assert(offsetof(RenderPackedBoneMatrix3x4, Row0) == offsetof(PackedBoneMatrix3x4, Row0) &&
                      offsetof(RenderPackedBoneMatrix3x4, Row1) == offsetof(PackedBoneMatrix3x4, Row1) &&
                      offsetof(RenderPackedBoneMatrix3x4, Row2) == offsetof(PackedBoneMatrix3x4, Row2),
                      "RenderPackedBoneMatrix3x4 layout must match PackedBoneMatrix3x4");
        static_assert(sizeof(SkeletalVertex) == sizeof(RHI::RHISkinnedVertex3D) && sizeof(SkeletalVertex) == 48,
                      "SkeletalVertex must match RHISkinnedVertex3D size (48 bytes)");
        static_assert(offsetof(SkeletalVertex, Position) == offsetof(RHI::RHISkinnedVertex3D, Position) &&
                      offsetof(SkeletalVertex, NormalOct) == offsetof(RHI::RHISkinnedVertex3D, NormalOct) &&
                      offsetof(SkeletalVertex, TangentOct) == offsetof(RHI::RHISkinnedVertex3D, TangentOct) &&
                      offsetof(SkeletalVertex, TexCoord) == offsetof(RHI::RHISkinnedVertex3D, TexCoord) &&
                      offsetof(SkeletalVertex, Color) == offsetof(RHI::RHISkinnedVertex3D, Color) &&
                      offsetof(SkeletalVertex, JointIndices) == offsetof(RHI::RHISkinnedVertex3D, JointIndices) &&
                      offsetof(SkeletalVertex, JointWeights) == offsetof(RHI::RHISkinnedVertex3D, JointWeights) &&
                      offsetof(SkeletalVertex, TexCoord1) == offsetof(RHI::RHISkinnedVertex3D, TexCoord1) &&
                      offsetof(SkeletalVertex, MorphVertexIndexOrAux) == offsetof(RHI::RHISkinnedVertex3D, MorphVertexIndexOrAux),
                      "SkeletalVertex layout must match RHISkinnedVertex3D");

        struct SkinnedMeshCacheKey {
            std::uintptr_t MeshPtr = 0;
            uint32_t LODIndex = 0;
            uint64_t DeviceEpoch = 0;
            bool operator==(const SkinnedMeshCacheKey&) const = default;
        };

        struct SkinnedMeshCacheKeyHasher {
            size_t operator()(const SkinnedMeshCacheKey& k) const noexcept {
                const size_t h0 = static_cast<size_t>(k.MeshPtr);
                const size_t h1 = static_cast<size_t>(k.LODIndex) * 0x517cc1b727220a95ull;
                const size_t h2 = static_cast<size_t>(k.DeviceEpoch) * 0x9e3779b97f4a7c15ull;
                return h0 ^ h1 ^ h2;
            }
        };

        struct SkinnedMeshCacheEntry {
            std::weak_ptr<const SkeletalMesh> Owner;
            uint64_t DeviceEpoch = 0;
            std::shared_ptr<RHI::RHISkinnedMesh> Mesh;
        };

        std::mutex g_RHISkinnedMeshCacheMutex;
        std::unordered_map<SkinnedMeshCacheKey, SkinnedMeshCacheEntry, SkinnedMeshCacheKeyHasher> g_RHISkinnedMeshCache;

        std::shared_ptr<RHI::RHISkinnedMesh> AcquireRHISkinnedMesh(const std::shared_ptr<const SkeletalMesh>& mesh,
                                                                   uint32_t lodIndex) {
            if (!mesh || !RHI::RHIDevice::Get().CanCreateResources()) {
                return nullptr;
            }
            const ResolvedSkeletalLODView resolved = mesh->ResolveLODLevel(lodIndex);
            const uint64_t deviceEpoch = RHI::RHIDevice::Get().GetEpoch();
            const SkinnedMeshCacheKey key{
                reinterpret_cast<std::uintptr_t>(mesh.get()),
                resolved.SelectedLOD,
                deviceEpoch
            };

            {
                std::lock_guard<std::mutex> lock(g_RHISkinnedMeshCacheMutex);
                for (auto it = g_RHISkinnedMeshCache.begin(); it != g_RHISkinnedMeshCache.end(); ) {
                    if (it->second.Owner.expired() ||
                        it->second.DeviceEpoch != deviceEpoch ||
                        !it->second.Mesh ||
                        !it->second.Mesh->IsValid() ||
                        it->second.Mesh->GetDeviceEpoch() != deviceEpoch) {
                        it = g_RHISkinnedMeshCache.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (const auto hit = g_RHISkinnedMeshCache.find(key); hit != g_RHISkinnedMeshCache.end()) {
                    return hit->second.Mesh;
                }
            }

            const auto srcVerts = resolved.Vertices;
            const auto srcIndices = resolved.Indices;
            if (srcVerts.empty() || srcIndices.empty()) {
                return nullptr;
            }

            std::vector<RHI::RHISkinnedVertex3D> rhiVerts(srcVerts.size());
            std::memcpy(rhiVerts.data(), srcVerts.data(), srcVerts.size() * sizeof(RHI::RHISkinnedVertex3D));

            const auto srcSubmeshes = resolved.Submeshes;
            const auto srcSlots = mesh->GetMaterialSlots();
            std::vector<RHI::RHISkinnedSubmesh> rhiSubmeshes;
            rhiSubmeshes.reserve(srcSubmeshes.size());
            for (size_t i = 0; i < srcSubmeshes.size(); ++i) {
                const auto& srcSub = srcSubmeshes[i];
                RHI::RHISkinnedSubmesh rSub;
                rSub.MaterialSlotIndex = srcSub.MaterialSlot;
                if (srcSub.MaterialSlot < srcSlots.size()) {
                    const auto& slot = srcSlots[srcSub.MaterialSlot];
                    rSub.SlotId = !slot.Id.empty() ? slot.Id : std::to_string(srcSub.MaterialSlot);
                    rSub.Name = !slot.Name.empty() ? slot.Name : (!slot.Id.empty() ? slot.Id : ("Submesh_" + std::to_string(i)));
                } else {
                    rSub.SlotId = std::to_string(srcSub.MaterialSlot);
                    rSub.Name = "Submesh_" + std::to_string(i);
                }
                rSub.IndexOffset = srcSub.FirstIndex;
                rSub.IndexCount = srcSub.IndexCount;
                rSub.VertexOffset = 0;
                rSub.VertexCount = static_cast<uint32_t>(srcVerts.size());

                glm::vec3 sMin(std::numeric_limits<float>::max());
                glm::vec3 sMax(std::numeric_limits<float>::lowest());
                bool hasVert = false;
                const size_t endIdx = std::min(srcIndices.size(),
                                               static_cast<size_t>(srcSub.FirstIndex) + static_cast<size_t>(srcSub.IndexCount));
                for (size_t k = srcSub.FirstIndex; k < endIdx; ++k) {
                    const uint32_t vIdx = srcIndices[k];
                    if (vIdx < srcVerts.size()) {
                        sMin = glm::min(sMin, srcVerts[vIdx].Position);
                        sMax = glm::max(sMax, srcVerts[vIdx].Position);
                        hasVert = true;
                    }
                }
                rSub.BoundingMin = hasVert ? sMin : resolved.BoundsMin;
                rSub.BoundingMax = hasVert ? sMax : resolved.BoundsMax;
                rhiSubmeshes.push_back(std::move(rSub));
            }

            auto uploaded = std::make_shared<RHI::RHISkinnedMesh>();
            const std::string baseDebugName = mesh->GetData().Name.empty() ? "SkeletalMesh" : mesh->GetData().Name;
            const std::string debugName = (resolved.SelectedLOD > 0u)
                ? (baseDebugName + "_LOD" + std::to_string(resolved.SelectedLOD))
                : baseDebugName;
            if (!uploaded->Init(rhiVerts, srcIndices, rhiSubmeshes, debugName)) {
                return nullptr;
            }
            if (resolved.SelectedLOD == 0u && mesh->HasClusterData()) {
                std::vector<uint8_t> scluBlob;
                std::string packErr;
                const auto* clusterData = mesh->GetClusterData();
                if (SkeletalClusterBuilder::PackGPUBlob(*clusterData, scluBlob, &packErr)) {
                    (void)uploaded->InitClusterMetadata(
                        scluBlob, static_cast<uint32_t>(clusterData->Clusters.size()));
                }
            }
            if (resolved.SelectedLOD == 0u && mesh->HasMorphTargets()) {
                const auto* morphData = mesh->GetMorphData();
                if (morphData && !morphData->CSRDeltas.empty()) {
                    static_assert(sizeof(SkeletalMorphCSRDelta) == sizeof(RHI::RHIMorphCSRDelta));
                    std::vector<RHI::RHIMorphCSRDelta> rhiDeltas(morphData->CSRDeltas.size());
                    std::memcpy(rhiDeltas.data(), morphData->CSRDeltas.data(),
                                morphData->CSRDeltas.size() * sizeof(RHI::RHIMorphCSRDelta));
                    uploaded->SetMorphDeltas(rhiDeltas);
                }
            }

            std::lock_guard<std::mutex> lock(g_RHISkinnedMeshCacheMutex);
            if (RHI::RHIDevice::Get().GetEpoch() != deviceEpoch) {
                return nullptr;
            }
            if (const auto hit = g_RHISkinnedMeshCache.find(key);
                hit != g_RHISkinnedMeshCache.end() && hit->second.Mesh && hit->second.Mesh->IsValid()) {
                return hit->second.Mesh;
            }
            g_RHISkinnedMeshCache[key] = SkinnedMeshCacheEntry{ mesh, deviceEpoch, uploaded };
            return uploaded;
        }

        void PackPaletteFromMatrices(const std::vector<glm::mat4>& matrices,
                                     std::vector<RenderPackedBoneMatrix3x4>& outPalette) {
            outPalette.resize(matrices.size());
            for (size_t i = 0; i < matrices.size(); ++i) {
                const glm::mat4& m = matrices[i];
                outPalette[i].Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
                outPalette[i].Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
                outPalette[i].Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
            }
        }

        uint32_t GetProceduralPluginGeometryDomainId() {
            static const uint32_t s_DomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                "ProceduralPluginGeometry", MemoryDomainKind::PhysicalBacking);
            return s_DomainId;
        }

        uint32_t GetFoliageInstancesDomainId() {
            static const uint32_t s_DomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                "FoliageInstances", MemoryDomainKind::PhysicalBacking);
            return s_DomainId;
        }

        PersistentGrassBendState& GetPersistentGrassBendState() {
            static PersistentGrassBendState s_BendState;
            return s_BendState;
        }

        ProceduralGPUCacheState& GetProceduralGPUCache() {
            static ProceduralGPUCacheState s_Cache;
            return s_Cache;
        }

        void CopyProceduralVerticesToRHI(const std::vector<ExtensionProceduralVertex>& src,
                                         std::vector<RHI::RHIVertex3D>& dst) {
            static_assert(sizeof(ExtensionProceduralVertex) == sizeof(RHI::RHIVertex3D) &&
                          offsetof(ExtensionProceduralVertex, Position) == offsetof(RHI::RHIVertex3D, Position) &&
                          offsetof(ExtensionProceduralVertex, Normal) == offsetof(RHI::RHIVertex3D, Normal) &&
                          offsetof(ExtensionProceduralVertex, Tangent) == offsetof(RHI::RHIVertex3D, Tangent) &&
                          offsetof(ExtensionProceduralVertex, TexCoord) == offsetof(RHI::RHIVertex3D, TexCoord) &&
                          offsetof(ExtensionProceduralVertex, Color) == offsetof(RHI::RHIVertex3D, Color),
                          "ExtensionProceduralVertex must match RHIVertex3D binary layout");
            dst.resize(src.size());
            if (!src.empty()) {
                std::memcpy(dst.data(), src.data(), src.size() * sizeof(RHI::RHIVertex3D));
            }
        }

        bool IsRGBA8Format(CookedPixelFormat fmt) {
            return fmt == CookedPixelFormat::RGBA8_UNORM || fmt == CookedPixelFormat::RGBA8_SRGB;
        }

        std::shared_ptr<const DecodedImage> ResampleRGBA8SliceWithMips(
            const DecodedImage& src,
            uint32_t dstWidth,
            uint32_t dstHeight,
            CookedPixelFormat dstFmt,
            const ImageDecodeOptions& opt) {
            if (src.Mips.empty() || dstWidth == 0u || dstHeight == 0u) return nullptr;

            // Use the smallest existing source mip >= target size so downsampling avoids aliasing.
            size_t srcMipIdx = 0;
            for (size_t m = 0; m < src.Mips.size(); ++m) {
                const auto& cand = src.Mips[m];
                if (cand.Width >= dstWidth && cand.Height >= dstHeight &&
                    cand.Pixels.size() >= static_cast<size_t>(cand.Width) * cand.Height * 4u) {
                    srcMipIdx = m;
                } else {
                    break;
                }
            }
            const auto& srcMip = src.Mips[srcMipIdx];
            if (srcMip.Width == 0u || srcMip.Height == 0u ||
                srcMip.Pixels.size() < static_cast<size_t>(srcMip.Width) * srcMip.Height * 4u) {
                return nullptr;
            }

            auto out = std::make_shared<DecodedImage>();
            out->HDR = false;
            out->Format = dstFmt;
            out->SourceChannels = 4u;
            out->Options = opt;

            ImageMipData mip0{};
            mip0.Width = dstWidth;
            mip0.Height = dstHeight;
            mip0.Depth = 1u;
            mip0.Pixels.resize(static_cast<size_t>(dstWidth) * dstHeight * 4u);

            if (srcMip.Width == dstWidth && srcMip.Height == dstHeight) {
                std::memcpy(mip0.Pixels.data(), srcMip.Pixels.data(), mip0.Pixels.size());
            } else {
                const float scaleX = static_cast<float>(srcMip.Width) / static_cast<float>(dstWidth);
                const float scaleY = static_cast<float>(srcMip.Height) / static_cast<float>(dstHeight);
                const uint32_t maxSX = srcMip.Width - 1u;
                const uint32_t maxSY = srcMip.Height - 1u;
                for (uint32_t y = 0; y < dstHeight; ++y) {
                    const float fy = std::clamp((static_cast<float>(y) + 0.5f) * scaleY - 0.5f, 0.0f, static_cast<float>(maxSY));
                    const uint32_t y0 = static_cast<uint32_t>(fy);
                    const uint32_t y1 = std::min(y0 + 1u, maxSY);
                    const float wy = fy - static_cast<float>(y0);
                    const uint8_t* row0 = srcMip.Pixels.data() + static_cast<size_t>(y0) * srcMip.Width * 4u;
                    const uint8_t* row1 = srcMip.Pixels.data() + static_cast<size_t>(y1) * srcMip.Width * 4u;
                    uint8_t* dstRow = mip0.Pixels.data() + static_cast<size_t>(y) * dstWidth * 4u;
                    for (uint32_t x = 0; x < dstWidth; ++x) {
                        const float fx = std::clamp((static_cast<float>(x) + 0.5f) * scaleX - 0.5f, 0.0f, static_cast<float>(maxSX));
                        const uint32_t x0 = static_cast<uint32_t>(fx);
                        const uint32_t x1 = std::min(x0 + 1u, maxSX);
                        const float wx = fx - static_cast<float>(x0);
                        const float w00 = (1.0f - wx) * (1.0f - wy);
                        const float w10 = wx * (1.0f - wy);
                        const float w01 = (1.0f - wx) * wy;
                        const float w11 = wx * wy;
                        const uint8_t* p00 = row0 + static_cast<size_t>(x0) * 4u;
                        const uint8_t* p10 = row0 + static_cast<size_t>(x1) * 4u;
                        const uint8_t* p01 = row1 + static_cast<size_t>(x0) * 4u;
                        const uint8_t* p11 = row1 + static_cast<size_t>(x1) * 4u;
                        uint8_t* d = dstRow + static_cast<size_t>(x) * 4u;
                        for (uint32_t c = 0; c < 4u; ++c) {
                            const float val = w00 * p00[c] + w10 * p10[c] + w01 * p01[c] + w11 * p11[c];
                            d[c] = static_cast<uint8_t>(std::clamp(val + 0.5f, 0.0f, 255.0f));
                        }
                    }
                }
            }
            out->Mips.push_back(std::move(mip0));

            while (out->Mips.back().Width > 1u || out->Mips.back().Height > 1u) {
                const auto& prev = out->Mips.back();
                ImageMipData next{};
                next.Width = std::max(1u, prev.Width / 2u);
                next.Height = std::max(1u, prev.Height / 2u);
                next.Depth = 1u;
                next.Pixels.resize(static_cast<size_t>(next.Width) * next.Height * 4u);
                for (uint32_t y = 0; y < next.Height; ++y) {
                    const uint32_t sy0 = std::min(y * 2u, prev.Height - 1u);
                    const uint32_t sy1 = std::min(y * 2u + 1u, prev.Height - 1u);
                    for (uint32_t x = 0; x < next.Width; ++x) {
                        const uint32_t sx0 = std::min(x * 2u, prev.Width - 1u);
                        const uint32_t sx1 = std::min(x * 2u + 1u, prev.Width - 1u);
                        const uint8_t* p00 = prev.Pixels.data() + (static_cast<size_t>(sy0) * prev.Width + sx0) * 4u;
                        const uint8_t* p10 = prev.Pixels.data() + (static_cast<size_t>(sy0) * prev.Width + sx1) * 4u;
                        const uint8_t* p01 = prev.Pixels.data() + (static_cast<size_t>(sy1) * prev.Width + sx0) * 4u;
                        const uint8_t* p11 = prev.Pixels.data() + (static_cast<size_t>(sy1) * prev.Width + sx1) * 4u;
                        uint8_t* d = next.Pixels.data() + (static_cast<size_t>(y) * next.Width + x) * 4u;
                        for (uint32_t c = 0; c < 4u; ++c) {
                            const uint32_t sum = static_cast<uint32_t>(p00[c]) + p10[c] + p01[c] + p11[c] + 2u;
                            d[c] = static_cast<uint8_t>(sum >> 2u);
                        }
                    }
                }
                out->Mips.push_back(std::move(next));
            }
            return out;
        }

        std::shared_ptr<const RHI::RHITexture> BuildProceduralRHITexture(const ExtensionProceduralTexture& desc,
                                                                         uint64_t& outBytes) {
            outBytes = 0;
            auto fallback = [&]() -> std::shared_ptr<const RHI::RHITexture> {
                return (desc.IsTextureArray || desc.ArrayLayers > 1u || desc.FromAssets)
                    ? RHI::RHIMaterial::GetDefaultWhiteTexture2DArray()
                    : RHI::RHIMaterial::GetDefaultWhiteTexture();
            };

            if (desc.FromAssets && !desc.AssetPaths.empty()) {
                std::vector<ImageSourceData> loadedSlices;
                loadedSlices.reserve(desc.AssetPaths.size());
                ImageDecodeOptions opt{};
                opt.FlipVertically = false;
                opt.SRGB = desc.SRGB;
                opt.GenerateMips = true;
                opt.UsageHint = desc.SRGB ? ImageUsageHint::Color_sRGB : ImageUsageHint::Data_Linear;

                bool allRGBA8 = true;
                for (size_t i = 0; i < desc.AssetPaths.size(); ++i) {
                    ImageSourceData src = LoadImageSource(PathFromUtf8(desc.AssetPaths[i]), opt);
                    if (!src.Image || src.Image->Mips.empty()) {
                        Log::LogFormatted(true, LogLevel::Warn, "ProceduralTextureArray: failed loading slice '{}'; falling back to 1x1x1", desc.AssetPaths[i]);
                        return fallback();
                    }
                    const auto& mip0 = src.Image->Mips[0];
                    if (mip0.Width == 0 || mip0.Height == 0) {
                        return fallback();
                    }
                    allRGBA8 = allRGBA8 && IsRGBA8Format(src.Image->EffectiveFormat());
                    loadedSlices.push_back(std::move(src));
                }

                uint32_t width = loadedSlices[0].Image->Mips[0].Width;
                uint32_t height = loadedSlices[0].Image->Mips[0].Height;
                const CookedPixelFormat fmt = loadedSlices[0].Image->EffectiveFormat();
                if (allRGBA8) {
                    uint64_t maxArea = static_cast<uint64_t>(width) * height;
                    for (size_t i = 1; i < loadedSlices.size(); ++i) {
                        const auto& mip0 = loadedSlices[i].Image->Mips[0];
                        const uint64_t area = static_cast<uint64_t>(mip0.Width) * mip0.Height;
                        if (area > maxArea) {
                            maxArea = area;
                            width = mip0.Width;
                            height = mip0.Height;
                        }
                    }
                }

                std::vector<std::shared_ptr<const DecodedImage>> slices;
                slices.reserve(loadedSlices.size());
                uint32_t commonMips = std::numeric_limits<uint32_t>::max();
                for (size_t i = 0; i < loadedSlices.size(); ++i) {
                    const auto& img = loadedSlices[i].Image;
                    const auto& mip0 = img->Mips[0];
                    const CookedPixelFormat sliceFmt = img->EffectiveFormat();
                    std::shared_ptr<const DecodedImage> resolved = img;
                    if (mip0.Width != width || mip0.Height != height || sliceFmt != fmt) {
                        if (!allRGBA8) {
                            Log::LogFormatted(true, LogLevel::Warn, "ProceduralTextureArray: slice '{}' dimensions/format mismatch; falling back to 1x1x1", desc.AssetPaths[i]);
                            return fallback();
                        }
                        resolved = ResampleRGBA8SliceWithMips(*img, width, height, fmt, opt);
                        if (!resolved || resolved->Mips.empty()) {
                            return fallback();
                        }
                    }
                    commonMips = std::min(commonMips, static_cast<uint32_t>(resolved->Mips.size()));
                    slices.push_back(std::move(resolved));
                }
                if (commonMips == 0 || commonMips == std::numeric_limits<uint32_t>::max()) {
                    return fallback();
                }

                const RHI::RHITextureFormat rhiFmt = ImageTextureCache::ToRHIFormat(fmt);
                const uint32_t layers = static_cast<uint32_t>(slices.size());
                RHI::RHITextureDesc texDesc = RHI::RHITextureDesc::Texture2DArray(
                    width, height, layers, commonMips, rhiFmt, "ProceduralAssetTextureArray");
                texDesc.IsTextureArray = true;
                auto texture = std::make_shared<RHI::RHITexture>();
                if (!texture->Init(texDesc)) {
                    return fallback();
                }

                std::vector<nri::TextureSubresourceUploadDesc> subresources;
                subresources.reserve(static_cast<size_t>(layers) * commonMips);
                uint64_t totalBytes = 0;
                for (uint32_t layer = 0; layer < layers; ++layer) {
                    const auto& mips = slices[layer]->Mips;
                    for (uint32_t mip = 0; mip < commonMips; ++mip) {
                        const auto& mipData = mips[mip];
                        const uint32_t rowPitch = ComputeRowPitchBytes(fmt, mipData.Width);
                        const uint64_t sliceBytes = ComputeSliceSizeBytes(fmt, mipData.Width, mipData.Height);
                        if (rowPitch == 0u || sliceBytes == 0ull || mipData.Pixels.size() < sliceBytes ||
                            sliceBytes > std::numeric_limits<uint32_t>::max()) {
                            return fallback();
                        }
                        nri::TextureSubresourceUploadDesc sub{};
                        sub.slices = mipData.Pixels.data();
                        sub.sliceNum = 1u;
                        sub.rowPitch = rowPitch;
                        sub.slicePitch = static_cast<uint32_t>(sliceBytes);
                        subresources.push_back(sub);
                        totalBytes += sliceBytes;
                    }
                }
                nri::TextureUploadDesc upload{};
                upload.texture = texture->GetNative();
                upload.subresources = subresources.data();
                upload.planes = nri::PlaneBits::COLOR;
                upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
                if (RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                    return fallback();
                }
                outBytes = totalBytes;
                return texture;
            }

            if (desc.Width == 0u || desc.Height == 0u || !desc.Pixels) {
                return fallback();
            }
            const uint32_t layers = std::max(1u, desc.ArrayLayers);
            RHI::RHITextureFormat rhiFmt = RHI::RHITextureFormat::RGBA8_UNORM;
            switch (desc.Format) {
                case ExtensionProceduralTextureFormat::RGBA8_UNORM:
                    rhiFmt = desc.SRGB ? RHI::RHITextureFormat::RGBA8_SRGB : RHI::RHITextureFormat::RGBA8_UNORM;
                    break;
                case ExtensionProceduralTextureFormat::R8_UNORM:   rhiFmt = RHI::RHITextureFormat::R8_UNORM; break;
                case ExtensionProceduralTextureFormat::R16_UNORM:  rhiFmt = RHI::RHITextureFormat::R16_UNORM; break;
                case ExtensionProceduralTextureFormat::RG16_FLOAT: rhiFmt = RHI::RHITextureFormat::RG16_FLOAT; break;
                case ExtensionProceduralTextureFormat::R32_FLOAT:  rhiFmt = RHI::RHITextureFormat::R32_FLOAT; break;
            }
            const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(rhiFmt, desc.Width);
            const uint64_t sliceBytes = RHI::ComputeTextureSliceSizeBytes(rhiFmt, desc.Width, desc.Height);
            if (rowPitch == 0u || sliceBytes == 0ull || sliceBytes > std::numeric_limits<uint32_t>::max() ||
                desc.Pixels->size() < sliceBytes * layers) {
                return fallback();
            }
            const bool isArray = desc.IsTextureArray || layers > 1u;
            RHI::RHITextureDesc texDesc{};
            if (isArray) {
                texDesc = RHI::RHITextureDesc::Texture2DArray(desc.Width, desc.Height, layers, 1u, rhiFmt, "ProceduralTextureArray");
            } else {
                texDesc.Width = desc.Width;
                texDesc.Height = desc.Height;
                texDesc.MipLevels = 1u;
                texDesc.ArrayLayers = 1u;
                texDesc.Format = rhiFmt;
                texDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
                texDesc.DebugName = "ProceduralTexture2D";
            }
            texDesc.IsTextureArray = isArray;
            texDesc.Usage = texDesc.Usage | RHI::RHITextureUsage::CopyDest;
            auto texture = std::make_shared<RHI::RHITexture>();
            if (!texture->Init(texDesc)) {
                return fallback();
            }
            std::vector<nri::TextureSubresourceUploadDesc> subresources(layers);
            for (uint32_t layer = 0; layer < layers; ++layer) {
                subresources[layer].slices = desc.Pixels->data() + layer * sliceBytes;
                subresources[layer].sliceNum = 1u;
                subresources[layer].rowPitch = rowPitch;
                subresources[layer].slicePitch = static_cast<uint32_t>(sliceBytes);
            }
            nri::TextureUploadDesc upload{};
            upload.texture = texture->GetNative();
            upload.subresources = subresources.data();
            upload.planes = nri::PlaneBits::COLOR;
            upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
            if (RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                return fallback();
            }
            outBytes = sliceBytes * layers;
            return texture;
        }

    } // namespace Detail::SceneExtract

    using namespace Detail::SceneExtract;

    bool ResolveRenderWorldResources(RenderWorld& world) {
        KITE_PROFILE_SCOPE_CAT("Scene::ResolveResources", "Render");
        if (!world.ErrorMessage.empty()) return false;
        {
            KITE_PROFILE_SCOPE_CAT("Scene::ResolveResources::Procedural", "Render");
            if (!ResolvePendingProceduralResources(world)) return false;
        }
        for (auto& mesh : world.MeshTable) {
            if (RHI::RHIDevice::Get().IsNativeReady() && mesh.NativeView) {
                if (!mesh.NativeView->IsValid()) { world.ErrorMessage = "Stale captured mesh generation"; return false; }
                if (!mesh.CBVHBlob || mesh.CBVHBlob->empty()) {
                    std::string lookupURI = mesh.MeshURI;
                    if (lookupURI.empty() && mesh.NativeMesh) {
                        if (const char* builtinURI = RHIMeshRegistry::Get().FindBuiltinURI(mesh.NativeMesh.get())) {
                            lookupURI = builtinURI;
                        }
                    }
                    RHIMeshRegistry::Get().ResolveNanitePayload(
                        lookupURI, mesh.Source.get(), mesh.OptionalMeshlets, mesh.CBVHBlob, mesh.ProceduralAssetKey);
                }
                continue;
            }
            MeshInstance3D candidate;
            candidate.AssetPath = mesh.MeshURI; candidate.RHIMeshAsset = mesh.NativeMesh;
            candidate.Source = mesh.Source;
            if (!ResolveMeshResources(candidate)) { world.ErrorMessage = "Cannot resolve mesh: " + mesh.MeshURI; return false; }
            mesh.NativeMesh = candidate.RHIMeshAsset;
            if (mesh.NativeMesh) mesh.NativeView = mesh.NativeMesh->CaptureView();
            if (!mesh.CBVHBlob || mesh.CBVHBlob->empty()) {
                std::string lookupURI = mesh.MeshURI;
                if (lookupURI.empty() && mesh.NativeMesh) {
                    if (const char* builtinURI = RHIMeshRegistry::Get().FindBuiltinURI(mesh.NativeMesh.get())) {
                        lookupURI = builtinURI;
                    }
                }
                RHIMeshRegistry::Get().ResolveNanitePayload(
                    lookupURI, mesh.Source.get(), mesh.OptionalMeshlets, mesh.CBVHBlob, mesh.ProceduralAssetKey);
            }
        }
        for (auto& skin : world.Skins) {
            const auto sourceMesh = std::static_pointer_cast<const SkeletalMesh>(skin.SourceSkinnedMesh);
            if (sourceMesh && skin.RequestedLOD != 0u && skin.SelectedLOD == 0u && !skin.UsedLODFallback) {
                const ResolvedSkeletalLODView resolved = sourceMesh->ResolveLODLevel(skin.RequestedLOD);
                skin.SelectedLOD = resolved.SelectedLOD;
                skin.CompactPrefixPalette = resolved.CompactPrefixPalette;
                skin.ActiveBoneCount = resolved.ActiveBoneCount;
                skin.UsedLODFallback = resolved.FellBackToBase;
                skin.LODDiagnostic = resolved.Diagnostic;
                if (resolved.CompactPrefixPalette && resolved.ActiveBoneCount > 0u) {
                    if (skin.CurrPalette.size() > resolved.ActiveBoneCount) {
                        skin.CurrPalette.resize(resolved.ActiveBoneCount);
                    }
                    if (skin.PrevPalette.size() > resolved.ActiveBoneCount) {
                        skin.PrevPalette.resize(resolved.ActiveBoneCount);
                    }
                    if (skin.BoneMatrices.size() > resolved.ActiveBoneCount) {
                        skin.BoneMatrices.resize(resolved.ActiveBoneCount);
                    }
                }
            }
            const uint32_t targetLOD = skin.SelectedLOD;
            if (RHI::RHIDevice::Get().IsNativeReady()) {
                const uint64_t currentEpoch = RHI::RHIDevice::Get().GetEpoch();
                if (skin.NativeView) {
                    if (!skin.NativeView->IsValid() || skin.NativeView->GetDeviceEpoch() != currentEpoch) {
                        skin.NativeMesh.reset();
                        skin.NativeView.reset();
                    }
                }
                if (sourceMesh && !skin.NativeView) {
                    skin.NativeMesh = AcquireRHISkinnedMesh(sourceMesh, targetLOD);
                    if (!skin.NativeMesh || !skin.NativeMesh->IsValid()) {
                        world.ErrorMessage = "Cannot resolve native skinned mesh: " + skin.MeshURI;
                        return false;
                    }
                    skin.NativeView = skin.NativeMesh->CaptureView();
                }
                if (sourceMesh && !skin.LockSelectedLOD && sourceMesh->GetLODCount() > 1u) {
                    const uint32_t lodCount = sourceMesh->GetLODCount();
                    bool needsEntries = skin.LODEntries.size() != lodCount;
                    if (!needsEntries) {
                        for (const auto& e : skin.LODEntries) {
                            if (!e.NativeView || !e.NativeView->IsValid() || e.NativeView->GetDeviceEpoch() != currentEpoch) {
                                needsEntries = true;
                                break;
                            }
                        }
                    }
                    if (needsEntries) {
                        skin.LODEntries.clear();
                        skin.LODEntries.reserve(lodCount);
                        const auto& chain = sourceMesh->GetData().LODChain;
                        for (uint32_t lod = 0u; lod < lodCount; ++lod) {
                            RenderSkinLODEntry entry;
                            entry.NativeMesh = (lod == targetLOD && skin.NativeMesh && skin.NativeMesh->IsValid())
                                ? skin.NativeMesh
                                : AcquireRHISkinnedMesh(sourceMesh, lod);
                            if (!entry.NativeMesh || !entry.NativeMesh->IsValid()) {
                                world.ErrorMessage = "Cannot resolve native skinned LOD mesh: " + skin.MeshURI;
                                return false;
                            }
                            entry.NativeView = (lod == targetLOD && skin.NativeView && skin.NativeView->IsValid())
                                ? skin.NativeView
                                : entry.NativeMesh->CaptureView();
                            const ResolvedSkeletalLODView resolved = sourceMesh->ResolveLODLevel(lod);
                            entry.ActiveBoneCount = resolved.ActiveBoneCount;
                            entry.CompactPrefixPalette = resolved.CompactPrefixPalette;
                            if (chain && lod < chain->Levels.size()) {
                                entry.RelativeError = chain->Levels[lod].RelativeError;
                                entry.ObjectSpaceError = chain->Levels[lod].ObjectSpaceError;
                            }
                            skin.LODEntries.push_back(std::move(entry));
                        }
                    }
                } else {
                    skin.LODEntries.clear();
                }
                for (auto& mat : skin.SubmeshMaterials) {
                    if (!mat.MaterialPath.empty() && !mat.RHIMaterialAsset) {
                        const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(mat.MaterialPath));
                        if (!ApplyGraphMaterialToSkinSnapshot(resolvedPath, mat)) {
                            if (!mat.MaterialAsset) {
                                mat.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                            }
                            if (mat.MaterialAsset) {
                                ApplyLoadedMaterialToSkinSnapshot(*mat.MaterialAsset, mat);
                            }
                            mat.RHIMaterialAsset = MaterialCache::GetRHIMaterial(resolvedPath);
                        }
                    }
                }
            }
        }
        for (auto& batch : world.VFX.Batches) {
            if (!batch.MaterialResolved) {
                ParticleEmitterConfig cfg = ParticleEmitterConfig::CreateNeutral();
                cfg.BlendMode = static_cast<ParticleBlendMode>(static_cast<uint8_t>(batch.BlendMode));
                cfg.ShadingModel = static_cast<ParticleShadingModel>(static_cast<uint8_t>(batch.ShadingModel));
                cfg.LightingEnabled = batch.LightingEnabled;
                cfg.WrapLighting = batch.WrapLighting;
                cfg.ScatteringFactor = batch.ScatteringFactor;
                cfg.NormalMapStrength = batch.NormalMapStrength;
                cfg.NearFadeStart = batch.NearFadeStart;
                cfg.NearFadeEnd = batch.NearFadeEnd;
                cfg.FarFadeStart = batch.FarFadeStart;
                cfg.FarFadeEnd = batch.FarFadeEnd;
                cfg.SoftnessDistance = batch.SoftnessDistance;
                cfg.Orientation = static_cast<ParticleOrientation>(static_cast<uint8_t>(batch.Orientation));
                cfg.SimulationSpace = static_cast<ParticleSimulationSpace>(static_cast<uint8_t>(batch.SimulationSpace));
                cfg.TextureCols = batch.TextureCols;
                cfg.TextureRows = batch.TextureRows;
                cfg.VelocityStretch = batch.VelocityStretch;
                cfg.CustomAxis = batch.CustomAxis;
                EmitterResources res;
                res.MaterialPath = batch.MaterialPath;
                res.TexturePath = batch.TexturePath;
                res.NormalMapPath = batch.NormalMapPath;
                res.UseTexture = batch.UseTexture;
                res.UseNormalMap = batch.UseNormalMap;
                VFXEmitterHeader hdr{};
                ResolveBatchMaterialAndHeader(batch, hdr, cfg, res);
                if (batch.HeaderIndex < world.VFX.EmitterHeaders.size()) {
                    world.VFX.EmitterHeaders[batch.HeaderIndex] = hdr;
                }
            }
            if (RHI::RHIDevice::Get().IsNativeReady() &&
                batch.GeometryMode == VFXGeometryMode::Mesh &&
                !batch.MeshPath.empty() &&
                (!batch.MeshView || !batch.MeshView->IsValid())) {
                batch.MeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(batch.MeshPath);
                if (batch.MeshAsset && batch.MeshAsset->IsValid()) {
                    batch.MeshView = batch.MeshAsset->CaptureView();
                } else {
                    batch.Material.Diagnostics.push_back({
                        true,
                        "VFX_RESOURCE_MISSING",
                        "meshRef",
                        "Referenced mesh asset not found or invalid: " + batch.MeshPath
                    });
                }
            }
            batch.IsOpaqueOrCutoutMesh = (batch.GeometryMode == VFXGeometryMode::Mesh && batch.Material.DepthWrite);
        }

        // M45-C1.1: Resolve MeshPaths[0..3], MaterialPath, and optional Impostor textures for world.InstancedBatches
        const bool nativeReady = RHI::RHIDevice::Get().IsNativeReady();
        const uint64_t currentEpoch = nativeReady ? RHI::RHIDevice::Get().GetEpoch() : 0ull;
        for (auto& batch : world.InstancedBatches) {
            if (!batch.Visible || !batch.Instances || batch.Instances->empty()) {
                continue;
            }
            if (nativeReady) {
                if (batch.NativeView && !batch.NativeView->IsValid()) {
                    batch.NativeMesh.reset();
                    batch.NativeView.reset();
                }
                const uint32_t maxLod = std::min<uint32_t>(std::max(1u, batch.LODCount), 4u);
                for (uint32_t lod = 0u; lod < maxLod; ++lod) {
                    if (batch.LODNativeViews[lod] && !batch.LODNativeViews[lod]->IsValid()) {
                        batch.LODNativeMeshes[lod].reset();
                        batch.LODNativeViews[lod].reset();
                    }
                    if (!batch.LODNativeViews[lod] && !batch.MeshPaths[lod].empty()) {
                        if (lod == 0u && batch.NativeView && batch.NativeView->IsValid()) {
                            batch.LODNativeMeshes[0] = batch.NativeMesh;
                            batch.LODNativeViews[0] = batch.NativeView;
                            continue;
                        }
                        MeshInstance3D cand{};
                        cand.AssetPath = batch.MeshPaths[lod];
                        if (ResolveMeshResources(cand) && cand.RHIMeshAsset && cand.RHIMeshAsset->IsValid()) {
                            batch.LODNativeMeshes[lod] = cand.RHIMeshAsset;
                            batch.LODNativeViews[lod] = cand.RHIMeshAsset->CaptureView();
                        } else if (auto cachedMesh = RHIMeshRegistry::Get().GetOrCreateMesh(batch.MeshPaths[lod])) {
                            if (cachedMesh->IsValid()) {
                                batch.LODNativeMeshes[lod] = cachedMesh;
                                batch.LODNativeViews[lod] = cachedMesh->CaptureView();
                            }
                        }
                    }
                }
                if (!batch.NativeView && batch.LODNativeViews[0] && batch.LODNativeViews[0]->IsValid()) {
                    batch.NativeMesh = batch.LODNativeMeshes[0];
                    batch.NativeView = batch.LODNativeViews[0];
                } else if (batch.NativeView && batch.NativeView->IsValid() && !batch.LODNativeViews[0]) {
                    batch.LODNativeMeshes[0] = batch.NativeMesh;
                    batch.LODNativeViews[0] = batch.NativeView;
                }
                if (batch.StreamingKitebinPath.empty() && !batch.MeshPaths[0].empty()) {
                    const std::string& p0 = batch.MeshPaths[0];
                    auto endsWithKitebin = [](std::string_view s) {
                        return s.size() >= 8u &&
                               (s.substr(s.size() - 8u) == ".kitebin" || s.substr(s.size() - 8u) == ".KITEBIN");
                    };
                    if (endsWithKitebin(p0)) {
                        batch.StreamingKitebinPath = p0;
                    } else {
                        const auto cachePath = AssetSerializer::GetCachePathFor(PathFromUtf8(p0));
                        if (!cachePath.empty() && FileSystem::Exists(cachePath)) {
                            batch.StreamingKitebinPath = PathToUtf8(cachePath);
                        }
                    }
                }
            }

            if (!batch.MaterialPath.empty()) {
                if (batch.Material.MaterialPath.empty()) {
                    batch.Material.MaterialPath = batch.MaterialPath;
                }
                if (!batch.Material.RHIMaterialAsset && !batch.Material.UseMaterialGraph) {
                    const auto resolvedPath = FileSystem::ResolveAssetPath(PathFromUtf8(batch.MaterialPath));
                    if (!resolvedPath.empty() && FileSystem::Exists(resolvedPath)) {
                        if (!ApplyGraphMaterialToSkinSnapshot(resolvedPath, batch.Material)) {
                            if (!batch.Material.MaterialAsset) {
                                batch.Material.MaterialAsset = MaterialCache::GetMaterial(resolvedPath);
                            }
                            if (batch.Material.MaterialAsset) {
                                ApplyLoadedMaterialToSkinSnapshot(*batch.Material.MaterialAsset, batch.Material);
                            }
                            batch.Material.RHIMaterialAsset = MaterialCache::GetRHIMaterial(resolvedPath);
                        }
                    }
                }
            }

            if (nativeReady) {
                auto tryResolveImpostorTex = [&](const std::string& assetPath,
                                                 bool srgb,
                                                 std::shared_ptr<const RHI::RHITexture>& inOutTex) {
                    if (assetPath.empty() || (inOutTex && inOutTex->IsValid() && currentEpoch != 0ull)) {
                        return;
                    }
                    const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(assetPath));
                    if (resolved.empty() || !FileSystem::Exists(resolved)) {
                        return;
                    }
                    ImageDecodeOptions opt{};
                    opt.SRGB = srgb;
                    opt.GenerateMips = true;
                    opt.UsageHint = srgb ? ImageUsageHint::Color_sRGB : ImageUsageHint::Data_Linear;
                    ImageSourceData src = LoadImageSource(resolved, opt);
                    if (src.Image && !src.Image->Mips.empty()) {
                        if (auto tex = ImageTextureCache::GetNative(src); tex && tex->IsValid()) {
                            inOutTex = std::move(tex);
                        }
                    }
                };
                tryResolveImpostorTex(batch.ImpostorAlbedoPath, true, batch.ImpostorAlbedoTexture);
                tryResolveImpostorTex(batch.ImpostorNormalPath, false, batch.ImpostorNormalTexture);
                tryResolveImpostorTex(batch.ImpostorDepthPath, false, batch.ImpostorDepthTexture);
            }
        }
        return true;
    }

} // namespace Kite
