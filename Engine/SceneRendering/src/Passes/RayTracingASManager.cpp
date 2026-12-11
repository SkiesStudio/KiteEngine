#include <Kite/RayTracingASManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VertexPacking.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite {

    namespace {

        uint64_t HashBytesFNV1a(const void* data, size_t size, uint64_t seed = 14695981039346656037ull) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            uint64_t h = seed;
            for (size_t i = 0u; i < size; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
            return h;
        }

        uint32_t PackOctNormalUint(const glm::vec3& n) {
            int16_t oct[2]{};
            VertexPacking::PackOctahedralSnorm16(n, oct);
            uint32_t out = 0u;
            std::memcpy(&out, oct, sizeof(out));
            return out;
        }

        uint32_t PackRGBA8Uint(const glm::vec4& c) {
            uint8_t rgba[4]{};
            VertexPacking::PackUnorm8x4(c, rgba);
            uint32_t out = 0u;
            std::memcpy(&out, rgba, sizeof(out));
            return out;
        }

        uint32_t PackMaterialRecordHash32(const RHI::GPUBindlessMaterialRecord& rec) {
            const uint64_t h = HashBytesFNV1a(&rec, sizeof(rec));
            return static_cast<uint32_t>(h ^ (h >> 32u));
        }

        bool MaterialRecordEqual(const RHI::GPUBindlessMaterialRecord& a,
                                 const RHI::GPUBindlessMaterialRecord& b,
                                 const RHI::GPUMaterialReliefRecord& ra,
                                 const RHI::GPUMaterialReliefRecord& rb) {
            return std::memcmp(&a, &b, sizeof(RHI::GPUBindlessMaterialRecord)) == 0 &&
                   std::memcmp(&ra, &rb, sizeof(RHI::GPUMaterialReliefRecord)) == 0;
        }

    } // namespace

    RayTracingASManager::RayTracingASManager() = default;

    RayTracingASManager::~RayTracingASManager() {
        Shutdown();
    }

    bool RayTracingASManager::Init(RHI::RHIDevice& device) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();

        if (!device.IsNativeReady() || !device.HasRayTracingInterface() || !device.GetCapabilities().SupportsRayQuery) {
            m_Diagnostic = "Device does not expose Hardware RayQuery Tier >= 2 interface";
            return false;
        }

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        const auto& core = device.GetNRICore();
        if (core.CreateQueryPool) {
            nri::QueryPoolDesc qpDesc{};
            qpDesc.queryType = nri::QueryType::ACCELERATION_STRUCTURE_COMPACTED_SIZE;
            qpDesc.capacity = m_CompactionQueryCapacity;
            if (core.CreateQueryPool(*device.GetNRIDevice(), qpDesc, m_CompactionQueryPool) == nri::Result::SUCCESS &&
                m_CompactionQueryPool != nullptr) {
                RHI::RHIBufferDesc rbDesc{};
                rbDesc.Size = static_cast<uint64_t>(m_CompactionQueryCapacity) * sizeof(uint64_t);
                rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
                rbDesc.DebugName = "RTASCompactionSizeRB";
                if (!m_CompactionReadbackBuffer.Init(rbDesc)) {
                    core.DestroyQueryPool(m_CompactionQueryPool);
                    m_CompactionQueryPool = nullptr;
                }
            }
        }

        m_Initialized = true;
        m_FrameActive = false;
        m_FrameCounter = 0ull;
        m_NextCompactionQuerySlot = 0u;
        m_Diagnostic = "RayTracingASManager initialized (SM 6.6 RayQuery BLAS/TLAS Ready)";
        return true;
    }

    void RayTracingASManager::Shutdown() {
        if (m_Device && m_Device->IsNativeReady()) {
            auto& reg = RHI::RHIBindlessRegistry::Get();
            if (reg.IsInitialized()) {
                for (auto& [hash, bucket] : m_MaterialCache) {
                    for (auto& entry : bucket) {
                        if (entry.Handle.IsValid()) {
                            reg.UnregisterMaterialRecord(entry.Handle, {});
                        }
                    }
                }
            }
            if (m_CompactionQueryPool && m_Device->GetNRICore().DestroyQueryPool) {
                m_Device->GetNRICore().DestroyQueryPool(m_CompactionQueryPool);
            }
        }
        m_CompactionQueryPool = nullptr;
        m_CompactionReadbackBuffer.Shutdown();

        m_PendingCompactions.clear();
        m_CompactionsToCopyThisFrame.clear();
        for (auto& oldAS : m_PendingRetireOnStamp) {
            oldAS.Shutdown();
        }
        m_PendingRetireOnStamp.clear();
        m_ASRetireQueue.Flush();
        m_StaticBLASCache.clear();
        m_DynamicSkinBLASCache.clear();
        m_TerrainProxyBLAS.Shutdown();
        m_ExternalTerrainProxy = {};
        m_TerrainProxyBLASBuilt = false;
        m_TerrainProxyBLASUpdateOnly = false;
        m_TerrainProxyActiveThisFrame = false;
        m_MaterialCache.clear();
        m_CurrSkinSlice = {};
        m_DeformedWrittenInGraph = false;
        m_NeedCompactionReadbackInPass = false;

        for (auto& slot : m_Slots) {
            slot.TLAS.Shutdown();
            slot.InstanceBuffer.Shutdown();
            slot.MetaBuffer.Shutdown();
            slot.ScratchBuffer.Shutdown();
            slot = {};
        }
        m_GeoAttrVertexBuffer.Shutdown();
        m_GeoAttrIndexBuffer.Shutdown();
        m_SharedBuildScratch.Shutdown();
        m_SharedBuildScratchBytes = 0ull;
        m_HostAttrVertices.clear();
        m_HostAttrIndices.clear();
        m_StaticBLASBuildsThisFrame.clear();
        m_DynamicSkinBuildsThisFrame.clear();
        m_PlannedInstances.clear();

        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_Initialized = false;
        m_FrameActive = false;
        m_GeoAttrDirty = false;
        m_Telemetry = {};
    }

    uint64_t RayTracingASManager::ComputeStaticBLASKey(const RenderMeshRecord& rec, bool isCutout, bool preferRTPR) {
        uint64_t h = 14695981039346656037ull;
        if (rec.MeshSourceUUID != 0u) {
            h = HashBytesFNV1a(&rec.MeshSourceUUID, sizeof(rec.MeshSourceUUID), h);
        }
        if (rec.ProceduralAssetKey != 0ull) {
            h = HashBytesFNV1a(&rec.ProceduralAssetKey, sizeof(rec.ProceduralAssetKey), h);
            h = HashBytesFNV1a(&rec.ProceduralContentRevision, sizeof(rec.ProceduralContentRevision), h);
        }
        if (!rec.MeshURI.empty()) {
            h = HashBytesFNV1a(rec.MeshURI.data(), rec.MeshURI.size(), h);
        }
        if (rec.NativeView && rec.NativeView->IsValid()) {
            const uint64_t gen = rec.NativeView->GetGeometryGeneration();
            const uint32_t vc = rec.NativeView->GetVertexCount();
            const uint32_t ic = rec.NativeView->GetIndexCount();
            h = HashBytesFNV1a(&gen, sizeof(gen), h);
            h = HashBytesFNV1a(&vc, sizeof(vc), h);
            h = HashBytesFNV1a(&ic, sizeof(ic), h);
        } else if (rec.Source) {
            const uint32_t vc = static_cast<uint32_t>(rec.Source->Vertices.size());
            const uint32_t ic = static_cast<uint32_t>(rec.Source->Indices.size());
            h = HashBytesFNV1a(&vc, sizeof(vc), h);
            h = HashBytesFNV1a(&ic, sizeof(ic), h);
        }
        const uint8_t flagsByte = static_cast<uint8_t>((isCutout ? 1u : 0u) | (preferRTPR ? 2u : 0u));
        h = HashBytesFNV1a(&flagsByte, sizeof(flagsByte), h);
        return h == 0ull ? 1ull : h;
    }

    RayTracingResolvedMaterial RayTracingASManager::ResolveMaterial(const RenderMaterialData& mat,
                                                                    MaterialTextureCache* materialTextures) {
        RayTracingResolvedMaterial out{};
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (!reg.IsInitialized()) {
            return out;
        }

        const ResolvedSurface surf = MaterialResolver::Resolve(mat);
        out.IsCutout = (surf.Surface == SurfaceType::Cutout);
        out.IsTwoSided = (surf.Cull == CullMode::None);
        out.AlphaCutoff = std::clamp(surf.AlphaCutoff, 0.0f, 1.0f);

        uint32_t texFlags = 0u;
        auto resolveSlot = [&](RHI::RHITextureSlot slot, const std::string& path, bool isColor,
                               uint32_t flagBit, uint32_t fallbackIdx) -> uint32_t {
            const size_t idx = static_cast<size_t>(slot);
            std::shared_ptr<const RHI::RHITexture> tex;
            if (idx < surf.Textures.size() && surf.Textures[idx].Native && surf.Textures[idx].Native->IsValid()) {
                tex = surf.Textures[idx].Native;
            } else if (materialTextures && !path.empty()) {
                tex = materialTextures->Get(path, isColor);
            } else if (mat.RHIMaterialAsset) {
                if (auto rhiTex = mat.RHIMaterialAsset->GetTexture(slot); rhiTex && rhiTex->IsValid()) {
                    tex = rhiTex;
                }
            }
            if (tex && tex->IsValid() && tex->GetSRV() != nullptr) {
                const uint32_t bindlessIdx = reg.RegisterTexture(*tex);
                if (bindlessIdx != reg.GetFallbackWhiteIndex() || slot == RHI::RHITextureSlot::Albedo) {
                    texFlags |= flagBit;
                    return bindlessIdx;
                }
            }
            return fallbackIdx;
        };

        const uint32_t albedoIdx   = resolveSlot(RHI::RHITextureSlot::Albedo,    mat.AlbedoMapPath, true,  kVisMaterialFlagHasAlbedoTex,   reg.GetFallbackWhiteIndex());
        const uint32_t normalIdx   = resolveSlot(RHI::RHITextureSlot::Normal,    mat.NormalMapPath, false, kVisMaterialFlagHasNormalTex,   reg.GetFallbackFlatNormalIndex());
        const uint32_t roughIdx    = resolveSlot(RHI::RHITextureSlot::Roughness, mat.MetallicRoughnessMapPath, false, kVisMaterialFlagHasRoughTex, reg.GetFallbackHalfRoughnessIndex());
        const uint32_t metalIdx    = resolveSlot(RHI::RHITextureSlot::Metallic,  mat.MetallicRoughnessMapPath, false, kVisMaterialFlagHasMetalTex, reg.GetFallbackBlackIndex());
        const uint32_t emissiveIdx = resolveSlot(RHI::RHITextureSlot::Emissive,  mat.EmissiveMapPath, true,  kVisMaterialFlagHasEmissiveTex, reg.GetFallbackBlackIndex());
        const uint32_t aoIdx       = reg.GetFallbackWhiteIndex();
        const uint32_t heightIdx   = resolveSlot(
            RHI::RHITextureSlot::Height,
            surf.Textures[static_cast<size_t>(RHI::RHITextureSlot::Height)].Path,
            false,
            0u,
            reg.GetFallbackHalfRoughnessIndex());
        const bool hasHeightTex = ((surf.TextureFlags & (1u << static_cast<uint32_t>(RHI::RHITextureSlot::Height))) != 0u) &&
                                  (heightIdx >= 4u);

        if (!mat.MetallicRoughnessMapPath.empty() && (texFlags & kVisMaterialFlagHasRoughTex) != 0u) {
            texFlags |= kVisMaterialFlagPackedORM;
        }
        if (out.IsCutout) {
            texFlags |= kVisMaterialFlagCutout;
        }
        if (out.IsTwoSided) {
            texFlags |= kVisMaterialFlagTwoSided;
        }

        const uint8_t shadingMode = static_cast<uint8_t>(surf.ShadingModel);
        RHI::GPUBindlessMaterialRecord rec{};
        rec.BaseColor = surf.BaseColor;
        rec.SecondaryColor = glm::vec4(surf.EmissionColor, surf.EmissionIntensity);
        rec.PBRParams = glm::vec4(surf.Roughness, surf.Metallic, surf.AO, surf.NormalStrength);
        rec.UVAndCoat = glm::vec4(surf.UVScale.x, surf.UVScale.y, surf.UVOffset.x, surf.UVOffset.y);
        rec.ExtraMaterial = glm::vec4(
            surf.ClearcoatStrength,
            surf.ClearcoatRoughness,
            surf.AnisotropyStrength,
            surf.SheenEnabled ? surf.SheenRoughness : -1.0f);
        rec.SheenAndSSS = surf.SheenEnabled ? glm::vec4(surf.SheenColor, out.AlphaCutoff) : glm::vec4(0.0f, 0.0f, 0.0f, out.AlphaCutoff);
        rec.TextureIndices0 = glm::uvec4(albedoIdx, normalIdx, roughIdx, metalIdx);
        rec.TextureIndices1AndMeta = glm::uvec4(
            aoIdx,
            emissiveIdx,
            RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, static_cast<uint16_t>(texFlags)),
            1u);
        const RHI::GPUMaterialReliefRecord reliefRec = surf.ToBindlessReliefRecord(heightIdx, hasHeightTex);

        const uint64_t hash = HashBytesFNV1a(&rec, sizeof(rec)) ^
                              (HashBytesFNV1a(&reliefRec, sizeof(reliefRec)) * 1099511628211ull);
        auto& bucket = m_MaterialCache[hash];
        for (auto& cached : bucket) {
            if (cached.Handle.IsValid() && MaterialRecordEqual(cached.Record, rec, cached.ReliefRecord, reliefRec)) {
                cached.LastUsedFrame = m_FrameCounter;
                out.BindlessMaterialIndex = cached.Handle.Index;
                return out;
            }
        }

        const RHI::BindlessResourceHandle h = reg.RegisterMaterialRecord(rec, reliefRec);
        if (h.IsValid()) {
            bucket.push_back({ rec, reliefRec, h, m_FrameCounter, out.IsCutout, out.IsTwoSided, out.AlphaCutoff });
            out.BindlessMaterialIndex = h.Index;
        }
        return out;
    }

    RayTracingASManager::CachedStaticBLAS* RayTracingASManager::AcquireOrCreateStaticBLAS(
        const RenderMeshRecord& rec,
        bool isCutout,
        const RayTracingBuildConfig& config,
        bool& outBuiltNew)
    {
        outBuiltNew = false;
        if (!m_Initialized || !m_Device) {
            return nullptr;
        }

        const bool hasValidRTPR = config.PreferRTPRProxy && rec.Source && rec.Source->DerivedRTFallbackProxy.IsValid();
        const bool useRTPR = !isCutout && hasValidRTPR;
        const uint64_t key = ComputeStaticBLASKey(rec, isCutout, useRTPR);

        if (auto it = m_StaticBLASCache.find(key); it != m_StaticBLASCache.end()) {
            it->second.LastUsedFrame = m_FrameCounter;
            return &it->second;
        }

        CachedStaticBLAS entry{};
        entry.Key = key;
        entry.LastUsedFrame = m_FrameCounter;
        entry.UsedRTPRProxy = useRTPR;
        entry.IsCutout = isCutout;

        RHI::RHIBottomLevelGeometryDesc geom{};
        geom.Flags = isCutout ? RHI::RHIBottomLevelGeometryFlags::NoDuplicateAnyHit
                              : RHI::RHIBottomLevelGeometryFlags::Opaque;
        geom.Type = nri::BottomLevelGeometryType::TRIANGLES;

        if (useRTPR) {
            const auto& proxy = rec.Source->DerivedRTFallbackProxy;
            const uint64_t vbBytes = static_cast<uint64_t>(proxy.Positions.size()) * sizeof(glm::vec3);
            const uint64_t ibBytes = static_cast<uint64_t>(proxy.Indices.size()) * sizeof(uint32_t);
            if (!entry.OwnedProxyVB.Init(RHI::RHIBufferDesc::ASBuildInput(vbBytes, 0u, RHI::RHIMemoryLocation::DeviceUpload, "RTPR_ProxyVB"),
                                         proxy.Positions.data()) ||
                !entry.OwnedProxyIB.Init(RHI::RHIBufferDesc::ASBuildInput(ibBytes, 0u, RHI::RHIMemoryLocation::DeviceUpload, "RTPR_ProxyIB"),
                                         proxy.Indices.data())) {
                return nullptr;
            }
            entry.VertexCount = static_cast<uint32_t>(proxy.Positions.size());
            entry.IndexCount = static_cast<uint32_t>(proxy.Indices.size());
            entry.VertexStride = static_cast<uint32_t>(sizeof(glm::vec3));

            geom.Triangles.VertexBuffer = entry.OwnedProxyVB.GetNative();
            geom.Triangles.VertexCount = entry.VertexCount;
            geom.Triangles.VertexStride = static_cast<uint16_t>(sizeof(glm::vec3));
            geom.Triangles.VertexFormat = nri::Format::RGB32_SFLOAT;
            geom.Triangles.IndexBuffer = entry.OwnedProxyIB.GetNative();
            geom.Triangles.IndexCount = entry.IndexCount;
            geom.Triangles.IndexType = nri::IndexType::UINT32;

            entry.AttrVertices.resize(entry.VertexCount);
            const glm::vec3 defaultN(0.0f, 1.0f, 0.0f);
            const uint32_t defaultOct = PackOctNormalUint(defaultN);
            for (uint32_t vi = 0u; vi < entry.VertexCount; ++vi) {
                const glm::vec3& p = proxy.Positions[vi];
                entry.AttrVertices[vi] = { glm::vec2(p.x + p.z, p.y), defaultOct, 0xFFFFFFFFu };
            }
            entry.AttrIndices = proxy.Indices;
        } else if (rec.NativeView && rec.NativeView->IsValid() &&
                   (static_cast<uint32_t>(rec.NativeView->GetVertexHandle().Slot) != 0u || rec.NativeView->GetVertexBufferNative() != nullptr)) {
            const auto& lod0 = rec.NativeView->GetLODSlice(0u);
            const uint32_t vc = (lod0.IsValid() && lod0.VertexCount > 0u) ? lod0.VertexCount : rec.NativeView->GetVertexCount();
            const uint32_t ic = (lod0.IsValid() && lod0.IndexCount > 0u) ? lod0.IndexCount : rec.NativeView->GetIndexCount();
            const uint64_t vOff = static_cast<uint64_t>(lod0.IsValid() ? lod0.VertexOffset : 0u) * sizeof(RHI::RHIVertex3D);
            const uint64_t iOff = static_cast<uint64_t>(lod0.IsValid() ? lod0.IndexOffset : 0u) * sizeof(uint32_t);

            entry.RetainedMeshView = rec.NativeView;
            entry.VertexCount = vc;
            entry.IndexCount = ic;
            entry.VertexStride = static_cast<uint32_t>(sizeof(RHI::RHIVertex3D));

            geom.Triangles.VertexBuffer = rec.NativeView->GetVertexBufferNative();
            geom.Triangles.VertexOffset = vOff;
            geom.Triangles.VertexCount = vc;
            geom.Triangles.VertexStride = static_cast<uint16_t>(sizeof(RHI::RHIVertex3D));
            geom.Triangles.VertexFormat = nri::Format::RGB32_SFLOAT;
            geom.Triangles.IndexBuffer = rec.NativeView->GetIndexBufferNative();
            geom.Triangles.IndexOffset = iOff;
            geom.Triangles.IndexCount = ic;
            geom.Triangles.IndexType = nri::IndexType::UINT32;

            if (rec.Source && !rec.Source->Vertices.empty() && !rec.Source->Indices.empty()) {
                const uint32_t srcVCount = static_cast<uint32_t>(rec.Source->Vertices.size());
                entry.AttrVertices.resize(srcVCount);
                const bool hasN = rec.Source->Normals.size() == srcVCount;
                const bool hasUV = rec.Source->UVs.size() == srcVCount;
                const uint32_t defColor = PackRGBA8Uint(rec.Source->ColorPrimary);
                for (uint32_t vi = 0u; vi < srcVCount; ++vi) {
                    const glm::vec3 n = hasN ? rec.Source->Normals[vi] : glm::vec3(0.0f, 1.0f, 0.0f);
                    const glm::vec2 uv = hasUV ? rec.Source->UVs[vi] : glm::vec2(0.0f);
                    entry.AttrVertices[vi] = { uv, PackOctNormalUint(n), defColor };
                }
                entry.AttrIndices = rec.Source->Indices;
                entry.VertexCount = srcVCount;
                entry.IndexCount = static_cast<uint32_t>(entry.AttrIndices.size());
            }
        } else if (rec.Source && !rec.Source->Vertices.empty() && !rec.Source->Indices.empty()) {
            const auto& src = *rec.Source;
            std::vector<RHI::RHIVertex3D> verts(src.Vertices.size());
            const bool hasN = src.Normals.size() == src.Vertices.size();
            const bool hasUV = src.UVs.size() == src.Vertices.size();
            entry.AttrVertices.resize(src.Vertices.size());
            const uint32_t defColor = PackRGBA8Uint(src.ColorPrimary);
            for (size_t vi = 0u; vi < src.Vertices.size(); ++vi) {
                verts[vi].Position = src.Vertices[vi];
                verts[vi].Normal = hasN ? src.Normals[vi] : glm::vec3(0.0f, 1.0f, 0.0f);
                verts[vi].TexCoord = hasUV ? src.UVs[vi] : glm::vec2(0.0f);
                verts[vi].Color = src.ColorPrimary;
                entry.AttrVertices[vi] = { verts[vi].TexCoord, PackOctNormalUint(verts[vi].Normal), defColor };
            }
            entry.AttrIndices = src.Indices;
            const uint64_t vbBytes = static_cast<uint64_t>(verts.size()) * sizeof(RHI::RHIVertex3D);
            const uint64_t ibBytes = static_cast<uint64_t>(src.Indices.size()) * sizeof(uint32_t);
            if (!entry.OwnedProxyVB.Init(RHI::RHIBufferDesc::ASBuildInput(vbBytes, 0u, RHI::RHIMemoryLocation::DeviceUpload, "SourceRT_VB"),
                                         verts.data()) ||
                !entry.OwnedProxyIB.Init(RHI::RHIBufferDesc::ASBuildInput(ibBytes, 0u, RHI::RHIMemoryLocation::DeviceUpload, "SourceRT_IB"),
                                         src.Indices.data())) {
                return nullptr;
            }
            entry.VertexCount = static_cast<uint32_t>(verts.size());
            entry.IndexCount = static_cast<uint32_t>(src.Indices.size());
            geom.Triangles.VertexBuffer = entry.OwnedProxyVB.GetNative();
            geom.Triangles.VertexCount = entry.VertexCount;
            geom.Triangles.VertexStride = static_cast<uint16_t>(sizeof(RHI::RHIVertex3D));
            geom.Triangles.VertexFormat = nri::Format::RGB32_SFLOAT;
            geom.Triangles.IndexBuffer = entry.OwnedProxyIB.GetNative();
            geom.Triangles.IndexCount = entry.IndexCount;
            geom.Triangles.IndexType = nri::IndexType::UINT32;
        } else {
            return nullptr;
        }

        if (entry.VertexCount == 0u || entry.IndexCount < 3u || !geom.Triangles.VertexBuffer || !geom.Triangles.IndexBuffer) {
            return nullptr;
        }

        auto blasFlags = RHI::RHIAccelerationStructureFlags::PreferFastTrace;
        if (config.EnableCompaction && m_CompactionQueryPool != nullptr) {
            blasFlags |= RHI::RHIAccelerationStructureFlags::AllowCompaction;
        }

        const auto blasDesc = RHI::RHIAccelerationStructureDesc::BottomLevel(
            { geom }, blasFlags, useRTPR ? "RT_StaticBLAS_RTPR" : "RT_StaticBLAS_Base");
        if (!entry.BLAS.Init(blasDesc)) {
            return nullptr;
        }
        entry.GeomDesc = geom;

        if (!entry.AttrVertices.empty() && !entry.AttrIndices.empty()) {
            entry.TriVertexOffset = static_cast<uint32_t>(m_HostAttrVertices.size());
            entry.TriIndexOffset = static_cast<uint32_t>(m_HostAttrIndices.size());
            m_HostAttrVertices.insert(m_HostAttrVertices.end(), entry.AttrVertices.begin(), entry.AttrVertices.end());
            m_HostAttrIndices.insert(m_HostAttrIndices.end(), entry.AttrIndices.begin(), entry.AttrIndices.end());
            m_GeoAttrDirty = true;
        }

        auto [insIt, inserted] = m_StaticBLASCache.emplace(key, std::move(entry));
        if (!inserted) {
            return nullptr;
        }
        m_StaticBLASBuildsThisFrame.push_back(key);
        outBuiltNew = true;
        return &insIt->second;
    }

    bool RayTracingASManager::EnsureGeometryAttributeBuffers() {
        if (!m_Initialized) return false;
        if (!m_GeoAttrDirty && m_GeoAttrVertexBuffer.IsValid() && m_GeoAttrIndexBuffer.IsValid()) {
            return true;
        }

        if (m_HostAttrVertices.empty()) {
            m_HostAttrVertices.push_back({ glm::vec2(0.0f), PackOctNormalUint(glm::vec3(0.0f, 1.0f, 0.0f)), 0xFFFFFFFFu });
        }
        if (m_HostAttrIndices.size() < 3u) {
            m_HostAttrIndices = { 0u, 0u, 0u };
        }

        const uint32_t vCount = static_cast<uint32_t>(m_HostAttrVertices.size());
        const uint32_t iCount = static_cast<uint32_t>(m_HostAttrIndices.size());

        RHI::RHIBuffer vbCand;
        if (!vbCand.Init(RHI::RHIBufferDesc::Structured(vCount, static_cast<uint32_t>(sizeof(GPURayTracingVertexAttr)),
                                                        false, RHI::RHIMemoryLocation::HostUpload, "RTGeoAttrVertices"),
                         m_HostAttrVertices.data())) {
            return false;
        }
        RHI::RHIBuffer ibCand;
        if (!ibCand.Init(RHI::RHIBufferDesc::Structured(iCount, static_cast<uint32_t>(sizeof(uint32_t)),
                                                        false, RHI::RHIMemoryLocation::HostUpload, "RTGeoAttrIndices"),
                         m_HostAttrIndices.data())) {
            return false;
        }

        m_GeoAttrVertexBuffer = std::move(vbCand);
        m_GeoAttrIndexBuffer = std::move(ibCand);
        m_GeoAttrDirty = false;
        return true;
    }

    bool RayTracingASManager::EnsureSharedBuildScratch(uint64_t requiredBytes) {
        const uint64_t target = std::max<uint64_t>(requiredBytes, 65536ull);
        if (m_SharedBuildScratch.IsValid() && m_SharedBuildScratchBytes >= target) {
            return true;
        }
        RHI::RHIBuffer cand;
        if (!cand.Init(RHI::RHIBufferDesc::ScratchBuffer(target, "RT_ASBuildScratch"))) {
            return false;
        }
        m_SharedBuildScratch = std::move(cand);
        m_SharedBuildScratchBytes = target;
        return true;
    }

    bool RayTracingASManager::RecordStaticBLASBuildAndCompaction(RHI::RHICommandBuffer& cmd,
                                                                 const RayTracingBuildConfig& config) {
        if (!m_Initialized || !cmd.IsRecording()) return false;

        ProcessPendingCompactions(cmd, config);

        uint64_t maxScratch = 0ull;
        uint32_t buildCount = 0u;
        for (const uint64_t key : m_StaticBLASBuildsThisFrame) {
            auto it = m_StaticBLASCache.find(key);
            if (it == m_StaticBLASCache.end() || it->second.BuildRecorded) continue;
            if (buildCount >= config.MaxStaticBLASBuildsPerFrame) break;
            maxScratch = std::max(maxScratch, it->second.BLAS.GetBuildScratchSize());
            ++buildCount;
        }
        if (maxScratch > 0ull && !EnsureSharedBuildScratch(maxScratch)) {
            return false;
        }

        uint32_t builtThisPass = 0u;
        std::vector<const RHI::RHIAccelerationStructure*> queryTargets;
        std::vector<uint64_t> queryKeys;
        for (const uint64_t key : m_StaticBLASBuildsThisFrame) {
            auto it = m_StaticBLASCache.find(key);
            if (it == m_StaticBLASCache.end() || it->second.BuildRecorded) continue;
            if (builtThisPass >= config.MaxStaticBLASBuildsPerFrame) break;

            if (!cmd.BuildBottomLevelAccelerationStructure(it->second.BLAS, { &it->second.GeomDesc, 1u },
                                                           m_SharedBuildScratch, 0ull)) {
                return false;
            }
            it->second.BuildRecorded = true;
            ++builtThisPass;

            if (config.EnableCompaction && m_CompactionQueryPool &&
                ((it->second.BLAS.GetDesc().Flags & RHI::RHIAccelerationStructureFlags::AllowCompaction) !=
                 RHI::RHIAccelerationStructureFlags::None) &&
                m_PendingCompactions.size() < m_CompactionQueryCapacity) {
                queryTargets.push_back(&it->second.BLAS);
                queryKeys.push_back(key);
            }
        }
        m_Telemetry.StaticBLASBuildsThisFrame = builtThisPass;

        if (!queryTargets.empty() && m_CompactionQueryPool && m_CompactionReadbackBuffer.IsValid()) {
            const auto& core = m_Device->GetNRICore();
            const uint32_t count = static_cast<uint32_t>(queryTargets.size());
            if (m_NextCompactionQuerySlot + count > m_CompactionQueryCapacity) {
                m_NextCompactionQuerySlot = 0u;
            }
            const uint32_t baseSlot = m_NextCompactionQuerySlot;
            m_NextCompactionQuerySlot = (baseSlot + count) % m_CompactionQueryCapacity;

            core.CmdResetQueries(*cmd.GetNative(), *m_CompactionQueryPool, baseSlot, count);
            if (!cmd.WriteAccelerationStructureSizes(queryTargets, *m_CompactionQueryPool, baseSlot)) {
                m_Diagnostic = "WriteAccelerationStructureSizes failed during static BLAS compaction query";
                return false;
            }
            cmd.KeepAlive(m_CompactionReadbackBuffer.AcquireLease());
            core.CmdCopyQueries(*cmd.GetNative(), *m_CompactionQueryPool, baseSlot, count,
                                *m_CompactionReadbackBuffer.GetNative(),
                                static_cast<uint64_t>(baseSlot) * sizeof(uint64_t));
            for (uint32_t i = 0u; i < count; ++i) {
                auto it = m_StaticBLASCache.find(queryKeys[i]);
                if (it != m_StaticBLASCache.end()) {
                    it->second.CompactionRequested = true;
                    it->second.QuerySlot = baseSlot + i;
                    m_PendingCompactions.push_back({ queryKeys[i], baseSlot + i, {}, {}, false });
                }
            }
        }
        return true;
    }

    void RayTracingASManager::PrepareCompactions(const RayTracingBuildConfig& config) {
        m_CompactionsToCopyThisFrame.clear();
        if (!config.EnableCompaction || !m_CompactionQueryPool || !m_CompactionReadbackBuffer.IsValid() ||
            m_PendingCompactions.empty()) {
            return;
        }
        const uint64_t* sizesPtr = static_cast<const uint64_t*>(m_CompactionReadbackBuffer.Map());
        if (!sizesPtr) {
            return;
        }

        uint32_t copiesPlanned = 0u;
        std::deque<PendingCompaction> nextQueue;
        while (!m_PendingCompactions.empty()) {
            auto item = std::move(m_PendingCompactions.front());
            m_PendingCompactions.pop_front();

            auto it = m_StaticBLASCache.find(item.StaticBLASKey);
            if (it == m_StaticBLASCache.end() || it->second.Compacted || !it->second.BLAS.IsBuilt()) {
                continue;
            }
            if (static_cast<bool>(item.BuildToken) && !m_Device->IsCompleted(item.BuildToken)) {
                nextQueue.push_back(std::move(item));
                continue;
            }
            if (copiesPlanned >= config.MaxCompactionsPerFrame) {
                nextQueue.push_back(std::move(item));
                continue;
            }

            const uint64_t compactBytes = (item.QuerySlot < m_CompactionQueryCapacity) ? sizesPtr[item.QuerySlot] : 0ull;
            if (compactBytes == 0ull || compactBytes >= it->second.BLAS.GetAllocatedBytes()) {
                it->second.Compacted = true;
                continue;
            }

            RHI::RHIAccelerationStructure compacted;
            if (!compacted.InitCompactedFrom(it->second.BLAS, compactBytes, "RT_StaticBLAS_Compacted")) {
                continue;
            }
            item.CompactedCandidate = std::move(compacted);
            item.CopyPending = true;
            m_CompactionsToCopyThisFrame.push_back(std::move(item));
            ++copiesPlanned;
        }
        m_CompactionReadbackBuffer.Unmap();
        m_PendingCompactions = std::move(nextQueue);
    }

    uint64_t RayTracingASManager::GetEffectiveStaticBLASAddress(uint64_t staticKey,
                                                                const CachedStaticBLAS& entry) const {
        for (const auto& item : m_CompactionsToCopyThisFrame) {
            if (item.StaticBLASKey == staticKey && item.CopyPending && item.CompactedCandidate.IsValid()) {
                return item.CompactedCandidate.GetDeviceAddress();
            }
        }
        return entry.BLAS.GetDeviceAddress();
    }

    void RayTracingASManager::ProcessPendingCompactions(RHI::RHICommandBuffer& cmd, const RayTracingBuildConfig&) {
        std::vector<nri::Buffer*> compactedBackingBuffers;
        compactedBackingBuffers.reserve(m_CompactionsToCopyThisFrame.size());
        for (auto& item : m_CompactionsToCopyThisFrame) {
            if (!item.CopyPending || !item.CompactedCandidate.IsValid()) continue;
            auto it = m_StaticBLASCache.find(item.StaticBLASKey);
            if (it == m_StaticBLASCache.end() || it->second.Compacted || !it->second.BLAS.IsBuilt()) {
                continue;
            }
            if (!cmd.CopyAccelerationStructure(item.CompactedCandidate, it->second.BLAS, nri::CopyMode::COMPACT)) {
                continue;
            }
            if (auto* backing = item.CompactedCandidate.GetBackingBuffer()) {
                compactedBackingBuffers.push_back(backing);
            }
            RHI::RHIAccelerationStructure retiredOld = std::move(it->second.BLAS);
            it->second.BLAS = std::move(item.CompactedCandidate);
            it->second.Compacted = true;
            m_PendingRetireOnStamp.push_back(std::move(retiredOld));
            ++m_Telemetry.CompletedCompactionCount;
        }
        if (!compactedBackingBuffers.empty()) {
            RHI::RHIBarrierGroup barrier;
            for (nri::Buffer* buf : compactedBackingBuffers) {
                barrier.AddBuffer(buf,
                                  RHI::RHIAccess::AccelerationStructureWrite,
                                  RHI::RHIAccess::AccelerationStructureRead,
                                  RHI::RHIPipelineStage::AccelerationStructure,
                                  RHI::RHIPipelineStage::AccelerationStructure);
            }
            cmd.PipelineBarrier(barrier);
        }
        m_CompactionsToCopyThisFrame.clear();
    }

    void RayTracingASManager::FlushRetiredResources() {
        m_ASRetireQueue.Flush();
    }

    void RayTracingASManager::RetireStaleAndFlush(const RHI::RHICompletionToken& token) {
        if (!m_PendingCompactions.empty()) {
            for (auto& item : m_PendingCompactions) {
                if (!static_cast<bool>(item.BuildToken)) {
                    item.BuildToken = token;
                }
            }
        }
        m_ASRetireQueue.Flush();
    }

} // namespace Kite
