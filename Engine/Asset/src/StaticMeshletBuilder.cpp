#include <Kite/StaticMeshlet.hpp>
#include <Kite/AssetSerializer.hpp>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        struct QuantizedPosKey {
            int64_t X = 0;
            int64_t Y = 0;
            int64_t Z = 0;

            bool operator==(const QuantizedPosKey&) const = default;
            bool operator<(const QuantizedPosKey& o) const {
                return std::tie(X, Y, Z) < std::tie(o.X, o.Y, o.Z);
            }
        };

        struct QuantizedPosKeyHash {
            size_t operator()(const QuantizedPosKey& k) const noexcept {
                uint64_t h = static_cast<uint64_t>(k.X) * 0x9e3779b97f4a7c15ull;
                h ^= static_cast<uint64_t>(k.Y) * 0xbf58476d1ce4e5b9ull;
                h ^= static_cast<uint64_t>(k.Z) * 0x94d049bb133111ebull;
                return static_cast<size_t>(h ^ (h >> 30u));
            }
        };

        QuantizedPosKey MakePosKey(const glm::vec3& p) {
            auto quant = [](float v) -> int64_t {
                const double clean = (std::fabs(static_cast<double>(v)) < 1e-12) ? 0.0 : static_cast<double>(v);
                return static_cast<int64_t>(std::llround(clean * 100000.0));
            };
            return { quant(p.x), quant(p.y), quant(p.z) };
        }

        struct TriKey {
            uint32_t A = 0u;
            uint32_t B = 0u;
            uint32_t C = 0u;
            bool operator==(const TriKey&) const = default;
        };

        uint64_t HashTriKeyU64(const TriKey& k) noexcept {
            uint64_t h = static_cast<uint64_t>(k.A) * 0x9e3779b97f4a7c15ull;
            h ^= static_cast<uint64_t>(k.B) * 0xbf58476d1ce4e5b9ull;
            h ^= static_cast<uint64_t>(k.C) * 0x94d049bb133111ebull;
            h ^= (h >> 30u);
            h *= 0xbf58476d1ce4e5b9ull;
            return h ^ (h >> 31u);
        }

        uint64_t MakeEdgeKeyU64(uint32_t a, uint32_t b) noexcept {
            const uint32_t lo = (a <= b) ? a : b;
            const uint32_t hi = (a <= b) ? b : a;
            return (static_cast<uint64_t>(lo) << 32u) | static_cast<uint64_t>(hi);
        }

        uint64_t HashEdgeU64(uint64_t k) noexcept {
            k ^= (k >> 30u);
            k *= 0xbf58476d1ce4e5b9ull;
            k ^= (k >> 27u);
            k *= 0x94d049bb133111ebull;
            return k ^ (k >> 31u);
        }

        template<typename TValue>
        class FlatEdgeMap {
        public:
            struct Slot {
                uint64_t Key = UINT64_MAX;
                TValue Value{};
            };

            explicit FlatEdgeMap(size_t expectedItems) {
                size_t cap = 64u;
                const size_t minCap = std::max<size_t>(64u, expectedItems * 2u);
                while (cap < minCap) cap <<= 1u;
                m_Mask = cap - 1u;
                m_Slots.resize(cap);
            }

            TValue& FindOrInsert(uint64_t key, bool& outInserted) {
                size_t idx = static_cast<size_t>(HashEdgeU64(key)) & m_Mask;
                for (;;) {
                    Slot& s = m_Slots[idx];
                    if (s.Key == key) {
                        outInserted = false;
                        return s.Value;
                    }
                    if (s.Key == UINT64_MAX) {
                        s.Key = key;
                        outInserted = true;
                        return s.Value;
                    }
                    idx = (idx + 1u) & m_Mask;
                }
            }

            const TValue* Find(uint64_t key) const {
                size_t idx = static_cast<size_t>(HashEdgeU64(key)) & m_Mask;
                for (;;) {
                    const Slot& s = m_Slots[idx];
                    if (s.Key == key) return &s.Value;
                    if (s.Key == UINT64_MAX) return nullptr;
                    idx = (idx + 1u) & m_Mask;
                }
            }

        private:
            std::vector<Slot> m_Slots;
            size_t m_Mask = 0u;
        };

        struct SrcEdgeInfo {
            uint32_t Count = 0u;
            uint32_t FirstSlot = UINT32_MAX;
            uint8_t MultiSlot = 0u;
        };

        struct EdgeMeshletInfo {
            uint32_t FirstMeshlet = UINT32_MAX;
            uint8_t MultiMeshlet = 0u;
        };

        bool NormalizeAndValidateRanges(const std::vector<StaticMeshMaterialRange>& inputRanges,
                                        uint32_t totalIndexCount,
                                        std::vector<StaticMeshMaterialRange>& outRanges,
                                        std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            outRanges.clear();
            if (totalIndexCount == 0u || (totalIndexCount % 3u) != 0u) {
                return fail("Total index count must be a positive multiple of 3");
            }
            if (inputRanges.empty()) {
                outRanges.push_back({ 0u, 0u, totalIndexCount });
                return true;
            }
            outRanges = inputRanges;
            std::sort(outRanges.begin(), outRanges.end(),
                      [](const StaticMeshMaterialRange& a, const StaticMeshMaterialRange& b) {
                          return std::tie(a.IndexOffset, a.MaterialSlot) < std::tie(b.IndexOffset, b.MaterialSlot);
                      });
            uint32_t cursor = 0u;
            for (const auto& r : outRanges) {
                if (r.IndexCount == 0u || (r.IndexOffset % 3u) != 0u || (r.IndexCount % 3u) != 0u) {
                    return fail("Material range offset and count must be positive multiples of 3");
                }
                if (r.IndexOffset != cursor || r.IndexCount > totalIndexCount - r.IndexOffset) {
                    return fail("Material ranges must contiguously partition all mesh indices without gaps or overlap");
                }
                cursor += r.IndexCount;
            }
            if (cursor != totalIndexCount) {
                return fail("Material ranges do not cover the complete index buffer");
            }
            return true;
        }

        struct MeshletSectionHeaderV1 {
            char Magic[4] = { 'M', 'S', 'H', 'L' };
            uint32_t SchemaVersion = kStaticMeshletSchemaVersion;
            uint32_t MeshOptimizerVersion = 0u;
            uint32_t MaxVertices = kStaticMeshletDefaultMaxVertices;
            uint32_t MaxTriangles = kStaticMeshletDefaultMaxTriangles;
            uint32_t SourceVertexCount = 0u;
            uint32_t SourceIndexCount = 0u;
            uint8_t SourceGeometryHash[32]{};
            uint8_t ProfileHash[32]{};
            uint32_t MaterialRangeCount = 0u;
            uint32_t MeshletCount = 0u;
            uint32_t MeshletVertexCount = 0u;
            uint32_t MeshletTriangleByteCount = 0u;
            uint32_t SourceTriangleCount = 0u;
            uint32_t MeshletVertexBoundaryFlagCount = 0u;
            uint32_t Flags = 0u;
        };
        static_assert(sizeof(MeshletSectionHeaderV1) == 120, "MeshletSectionHeaderV1 must be 120 bytes");

        struct MeshletDescriptorRecordV1 {
            uint64_t StableClusterID = 0ull;
            uint32_t MaterialSlot = 0u;
            uint32_t VertexOffset = 0u;
            uint32_t VertexCount = 0u;
            uint32_t TriangleOffset = 0u;
            uint32_t TriangleCount = 0u;
            uint32_t SourceTriangleOffset = 0u;
            uint32_t Flags = 0u;
            uint32_t LockedBoundaryVertexCount = 0u;
            uint32_t LockedBoundaryEdgeCount = 0u;
            uint32_t Reserved = 0u;
            uint64_t BoundaryVertexMask = 0ull;
            float BoundsMin[3]{};
            float BoundsMax[3]{};
            float BoundingSphereCenter[3]{};
            float BoundingSphereRadius = 0.0f;
            float ConeApex[3]{};
            float ConeAxis[3]{};
            float ConeCutoff = 1.0f;
            int8_t ConeAxisS8[3]{};
            int8_t ConeCutoffS8 = 127;
        };
        static_assert(sizeof(MeshletDescriptorRecordV1) == 128, "MeshletDescriptorRecordV1 must be 128 bytes");

    } // namespace

    void StaticMeshletData::BuildExpandedIndices(std::vector<uint32_t>& outIndices) const {
        outIndices.clear();
        outIndices.reserve(SourceIndexCount);
        for (const auto& m : Meshlets) {
            for (uint32_t t = 0u; t < m.TriangleCount; ++t) {
                const uint32_t tBase = m.TriangleOffset + t * 3u;
                outIndices.push_back(MeshletVertices[m.VertexOffset + MeshletTriangles[tBase + 0u]]);
                outIndices.push_back(MeshletVertices[m.VertexOffset + MeshletTriangles[tBase + 1u]]);
                outIndices.push_back(MeshletVertices[m.VertexOffset + MeshletTriangles[tBase + 2u]]);
            }
        }
    }

    SHA256Digest StaticMeshletBuilder::ComputeProfileHash(const StaticMeshletProfile& profile) {
        SHA256Hasher h;
        h.Update("KITE_STATIC_MESHLET_PROFILE_V1");
        h.UpdateU32(profile.MaxVertices);
        h.UpdateU32(profile.MaxTriangles);
        uint32_t coneWeightBits = 0u;
        std::memcpy(&coneWeightBits, &profile.ConeWeight, sizeof(coneWeightBits));
        h.UpdateU32(coneWeightBits);
        h.UpdateU32(profile.OptimizeMeshletLocality ? 1u : 0u);
        h.UpdateU32(profile.LockMaterialSeams ? 1u : 0u);
        h.UpdateU32(profile.LockOpenBorders ? 1u : 0u);
        return h.Finalize();
    }

    SHA256Digest StaticMeshletBuilder::ComputeSourceGeometryHash(const KiteMeshSource& source) {
        SHA256Hasher h;
        h.Update("KITE_STATIC_MESHLET_SRC_V1");
        const uint32_t vCount = static_cast<uint32_t>(source.Vertices.size());
        const uint32_t iCount = static_cast<uint32_t>(source.Indices.size());
        h.UpdateU32(vCount);
        h.UpdateU32(iCount);
        if (vCount > 0u) {
            h.Update(source.Vertices.data(), static_cast<size_t>(vCount) * sizeof(glm::vec3));
        }
        if (iCount > 0u) {
            h.Update(source.Indices.data(), static_cast<size_t>(iCount) * sizeof(uint32_t));
        }
        return h.Finalize();
    }

    bool StaticMeshletBuilder::Validate(const StaticMeshletData& data,
                                        const KiteMeshSource* optionalSource,
                                        std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };

        if (data.SchemaVersion != kStaticMeshletSchemaVersion) {
            return fail("Meshlet SchemaVersion mismatch");
        }
        if (data.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("Meshlet MeshOptimizerVersion mismatch");
        }
        if (data.MaxVertices < 3u || data.MaxVertices > kStaticMeshletHardMaxVertices ||
            data.MaxTriangles == 0u || data.MaxTriangles > kStaticMeshletHardMaxTriangles) {
            return fail("Meshlet vertex/triangle limits out of range");
        }
        if (data.SourceVertexCount == 0u || data.SourceIndexCount == 0u || (data.SourceIndexCount % 3u) != 0u) {
            return fail("Meshlet source vertex/index counts invalid");
        }
        const uint32_t totalSourceTris = data.SourceIndexCount / 3u;
        if (data.SourceTriangleIndices.size() != totalSourceTris) {
            return fail("SourceTriangleIndices size does not match source triangle count");
        }
        if (data.MeshletVertexBoundaryFlags.size() != data.MeshletVertices.size()) {
            return fail("MeshletVertexBoundaryFlags size does not match MeshletVertices");
        }

        std::vector<StaticMeshMaterialRange> normRanges;
        if (!NormalizeAndValidateRanges(data.MaterialRanges, data.SourceIndexCount, normRanges, outError)) {
            return false;
        }
        if (data.Meshlets.empty()) {
            return fail("Meshlet list cannot be empty");
        }

        if (optionalSource) {
            if (optionalSource->Vertices.size() != data.SourceVertexCount ||
                optionalSource->Indices.size() != data.SourceIndexCount) {
                return fail("Meshlet source counts do not match KiteMeshSource");
            }
            if (ComputeSourceGeometryHash(*optionalSource) != data.SourceGeometryHash) {
                return fail("Meshlet SourceGeometryHash does not match KiteMeshSource");
            }
        }

        std::vector<uint64_t> seenClusterIDs;
        seenClusterIDs.reserve(data.Meshlets.size());
        std::vector<uint8_t> seenSourceTris(totalSourceTris, 0u);
        std::vector<uint32_t> seenVertStamp(data.SourceVertexCount, 0u);
        uint32_t curVertStamp = 0u;

        uint32_t expectedVOff = 0u;
        uint32_t expectedTOff = 0u;
        uint32_t expectedSrcTriOff = 0u;

        for (size_t mi = 0; mi < data.Meshlets.size(); ++mi) {
            const auto& m = data.Meshlets[mi];
            seenClusterIDs.push_back(m.StableClusterID);
            if (m.VertexCount < 3u || m.VertexCount > data.MaxVertices) {
                return fail("Meshlet VertexCount violates profile bounds");
            }
            if (m.TriangleCount == 0u || m.TriangleCount > data.MaxTriangles) {
                return fail("Meshlet TriangleCount violates profile bounds");
            }
            if (m.VertexOffset != expectedVOff ||
                m.VertexOffset + m.VertexCount > data.MeshletVertices.size()) {
                return fail("Meshlet VertexOffset/VertexCount non-contiguous or out of bounds");
            }
            if (m.TriangleOffset != expectedTOff ||
                m.TriangleOffset + m.TriangleCount * 3u > data.MeshletTriangles.size()) {
                return fail("Meshlet TriangleOffset/TriangleCount non-contiguous or out of bounds");
            }
            if (m.SourceTriangleOffset != expectedSrcTriOff ||
                m.SourceTriangleOffset + m.TriangleCount > data.SourceTriangleIndices.size()) {
                return fail("Meshlet SourceTriangleOffset non-contiguous or out of bounds");
            }
            expectedVOff += m.VertexCount;
            expectedTOff += m.TriangleCount * 3u;
            expectedSrcTriOff += m.TriangleCount;

            if (!IsFiniteVec3(m.BoundsMin) || !IsFiniteVec3(m.BoundsMax) ||
                m.BoundsMin.x > m.BoundsMax.x || m.BoundsMin.y > m.BoundsMax.y || m.BoundsMin.z > m.BoundsMax.z) {
                return fail("Meshlet AABB bounds invalid");
            }
            if (!IsFiniteVec3(m.BoundingSphereCenter) || !std::isfinite(m.BoundingSphereRadius) || m.BoundingSphereRadius < 0.0f) {
                return fail("Meshlet bounding sphere invalid");
            }
            if (!IsFiniteVec3(m.ConeApex) || !IsFiniteVec3(m.ConeAxis) || !std::isfinite(m.ConeCutoff)) {
                return fail("Meshlet cone bounds non-finite");
            }

            ++curVertStamp;
            uint32_t actualBoundaryVerts = 0u;
            for (uint32_t lv = 0u; lv < m.VertexCount; ++lv) {
                const uint32_t gv = data.MeshletVertices[m.VertexOffset + lv];
                if (gv >= data.SourceVertexCount) {
                    return fail("Meshlet vertex index out of source vertex bounds");
                }
                if (seenVertStamp[gv] == curVertStamp) {
                    return fail("Meshlet contains duplicate global vertex indirection");
                }
                seenVertStamp[gv] = curVertStamp;
                if (data.MeshletVertexBoundaryFlags[m.VertexOffset + lv] != 0u) {
                    ++actualBoundaryVerts;
                }
                if (optionalSource) {
                    const glm::vec3& p = optionalSource->Vertices[gv];
                    if (glm::length(p - m.BoundingSphereCenter) > m.BoundingSphereRadius + 1e-3f) {
                        return fail("Meshlet bounding sphere does not enclose member vertex");
                    }
                }
            }
            if (actualBoundaryVerts != m.LockedBoundaryVertexCount) {
                return fail("Meshlet LockedBoundaryVertexCount mismatch");
            }

            for (uint32_t lt = 0u; lt < m.TriangleCount; ++lt) {
                const uint8_t i0 = data.MeshletTriangles[m.TriangleOffset + lt * 3u + 0u];
                const uint8_t i1 = data.MeshletTriangles[m.TriangleOffset + lt * 3u + 1u];
                const uint8_t i2 = data.MeshletTriangles[m.TriangleOffset + lt * 3u + 2u];
                if (i0 >= m.VertexCount || i1 >= m.VertexCount || i2 >= m.VertexCount) {
                    return fail("Meshlet local triangle index exceeds VertexCount");
                }
                const uint32_t origTri = data.SourceTriangleIndices[m.SourceTriangleOffset + lt];
                if (origTri >= totalSourceTris) {
                    return fail("Meshlet SourceTriangleIndex out of range");
                }
                if (seenSourceTris[origTri] != 0u) {
                    return fail("Source triangle referenced by multiple meshlets");
                }
                seenSourceTris[origTri] = 1u;

                const uint32_t srcIdxPos = origTri * 3u;
                bool triRangeOk = false;
                for (const auto& r : normRanges) {
                    if (srcIdxPos >= r.IndexOffset && srcIdxPos + 3u <= r.IndexOffset + r.IndexCount) {
                        triRangeOk = (r.MaterialSlot == m.MaterialSlot);
                        break;
                    }
                }
                if (!triRangeOk) {
                    return fail("Meshlet MaterialSlot disagrees with source triangle material range");
                }

                if (optionalSource) {
                    const uint32_t ga = data.MeshletVertices[m.VertexOffset + i0];
                    const uint32_t gb = data.MeshletVertices[m.VertexOffset + i1];
                    const uint32_t gc = data.MeshletVertices[m.VertexOffset + i2];
                    if (ga != optionalSource->Indices[srcIdxPos + 0u] ||
                        gb != optionalSource->Indices[srcIdxPos + 1u] ||
                        gc != optionalSource->Indices[srcIdxPos + 2u]) {
                        return fail("Meshlet triangle vertex indices do not match source triangle");
                    }
                }
            }
        }

        if (expectedVOff != data.MeshletVertices.size() ||
            expectedTOff != data.MeshletTriangles.size() ||
            expectedSrcTriOff != data.SourceTriangleIndices.size()) {
            return fail("Meshlet buffer lengths do not match sum of descriptors");
        }
        std::sort(seenClusterIDs.begin(), seenClusterIDs.end());
        for (size_t i = 1u; i < seenClusterIDs.size(); ++i) {
            if (seenClusterIDs[i] == seenClusterIDs[i - 1u]) {
                return fail("Duplicate StableClusterID in meshlet data");
            }
        }
        for (uint8_t seen : seenSourceTris) {
            if (seen == 0u) {
                return fail("Meshlets fail to cover all source triangles");
            }
        }
        return true;
    }

    StaticMeshletBuildResult StaticMeshletBuilder::Build(
        const KiteMeshSource& source,
        const StaticMeshletProfile& profile,
        const std::vector<StaticMeshMaterialRange>& materialRanges,
        const std::vector<uint8_t>& lockedVertexMask) {
        StaticMeshletBuildResult result;
        auto fail = [&](std::string msg) -> StaticMeshletBuildResult {
            result.Success = false;
            result.ErrorMessage = std::move(msg);
            return result;
        };

        if (profile.MaxVertices < 3u || profile.MaxVertices > kStaticMeshletHardMaxVertices) {
            return fail("Meshlet profile MaxVertices must be in [3, 256]");
        }
        if (profile.MaxTriangles == 0u || profile.MaxTriangles > kStaticMeshletHardMaxTriangles) {
            return fail("Meshlet profile MaxTriangles must be in [1, 512]");
        }
        if (!std::isfinite(profile.ConeWeight) || profile.ConeWeight < 0.0f || profile.ConeWeight > 1.0f) {
            return fail("Meshlet profile ConeWeight must be in [0.0, 1.0]");
        }

        const uint32_t vertexCount = static_cast<uint32_t>(source.Vertices.size());
        const uint32_t indexCount = static_cast<uint32_t>(source.Indices.size());
        if (vertexCount < 3u || indexCount == 0u || (indexCount % 3u) != 0u) {
            return fail("Source mesh must have >= 3 vertices and non-zero multiple-of-3 indices");
        }
        if (!lockedVertexMask.empty() && lockedVertexMask.size() != vertexCount) {
            return fail("lockedVertexMask size does not match vertex count");
        }
        for (uint32_t i = 0u; i < vertexCount; ++i) {
            if (!IsFiniteVec3(source.Vertices[i])) {
                return fail("Source mesh contains non-finite vertex position");
            }
        }
        for (uint32_t idx : source.Indices) {
            if (idx >= vertexCount) {
                return fail("Source mesh index exceeds vertex count");
            }
        }

        std::vector<StaticMeshMaterialRange> normRanges;
        std::string rangeErr;
        if (!NormalizeAndValidateRanges(materialRanges, indexCount, normRanges, &rangeErr)) {
            return fail(std::move(rangeErr));
        }

        StaticMeshletData data;
        data.SchemaVersion = kStaticMeshletSchemaVersion;
        data.MeshOptimizerVersion = GetMeshOptimizerVersion();
        data.MaxVertices = profile.MaxVertices;
        data.MaxTriangles = profile.MaxTriangles;
        data.SourceVertexCount = vertexCount;
        data.SourceIndexCount = indexCount;
        data.SourceGeometryHash = ComputeSourceGeometryHash(source);
        data.ProfileHash = ComputeProfileHash(profile);
        data.MaterialRanges = normRanges;

        std::unordered_map<uint32_t, uint32_t> slotOrdinals;

        // Precompute source edge and position-coincident material-seam metadata without per-edge heap allocations.
        FlatEdgeMap<SrcEdgeInfo> sourceEdgeInfo(indexCount / 2u + indexCount / 4u);
        for (const auto& range : normRanges) {
            for (uint32_t p = range.IndexOffset; p < range.IndexOffset + range.IndexCount; p += 3u) {
                const uint32_t v0 = source.Indices[p + 0u];
                const uint32_t v1 = source.Indices[p + 1u];
                const uint32_t v2 = source.Indices[p + 2u];
                const uint64_t edges[3] = {
                    MakeEdgeKeyU64(v0, v1),
                    MakeEdgeKeyU64(v1, v2),
                    MakeEdgeKeyU64(v2, v0)
                };
                for (uint64_t ek : edges) {
                    bool inserted = false;
                    SrcEdgeInfo& entry = sourceEdgeInfo.FindOrInsert(ek, inserted);
                    entry.Count += 1u;
                    if (inserted) {
                        entry.FirstSlot = range.MaterialSlot;
                    } else if (entry.FirstSlot != range.MaterialSlot) {
                        entry.MultiSlot = 1u;
                    }
                }
            }
        }

        std::vector<uint8_t> vertexPositionSeamFlag(vertexCount, 0u);
        if (profile.LockMaterialSeams && normRanges.size() > 1u) {
            struct PosSlotInfo {
                uint32_t FirstSlot = UINT32_MAX;
                bool SharedSeam = false;
            };
            std::unordered_map<QuantizedPosKey, PosSlotInfo, QuantizedPosKeyHash> posSlots;
            posSlots.reserve(vertexCount / 2u);
            for (const auto& range : normRanges) {
                for (uint32_t p = range.IndexOffset; p < range.IndexOffset + range.IndexCount; ++p) {
                    const uint32_t v = source.Indices[p];
                    const QuantizedPosKey pk = MakePosKey(source.Vertices[v]);
                    auto [it, inserted] = posSlots.emplace(pk, PosSlotInfo{ range.MaterialSlot, false });
                    if (!inserted && it->second.FirstSlot != range.MaterialSlot) {
                        it->second.SharedSeam = true;
                    }
                }
            }
            for (uint32_t v = 0u; v < vertexCount; ++v) {
                const auto it = posSlots.find(MakePosKey(source.Vertices[v]));
                if (it != posSlots.end() && it->second.SharedSeam) {
                    vertexPositionSeamFlag[v] = 1u;
                }
            }
        }

        for (const auto& range : normRanges) {
            const size_t maxMeshlets = meshopt_buildMeshletsBound(
                range.IndexCount, profile.MaxVertices, profile.MaxTriangles);
            if (maxMeshlets == 0u) {
                return fail("meshopt_buildMeshletsBound returned 0");
            }

            std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
            std::vector<unsigned int> mlVertices(std::max<size_t>(range.IndexCount, maxMeshlets * profile.MaxVertices));
            std::vector<unsigned char> mlTriangles(std::max<size_t>(range.IndexCount, maxMeshlets * profile.MaxTriangles * 3u));

            const size_t builtCount = meshopt_buildMeshlets(
                meshlets.data(),
                mlVertices.data(),
                mlTriangles.data(),
                source.Indices.data() + range.IndexOffset,
                range.IndexCount,
                &source.Vertices[0].x,
                vertexCount,
                sizeof(glm::vec3),
                profile.MaxVertices,
                profile.MaxTriangles,
                profile.ConeWeight);

            if (builtCount == 0u) {
                return fail("meshopt_buildMeshlets produced 0 meshlets");
            }

            // Build O(1) flat open-addressed triangle -> source-triangle FIFO mapping (zero per-tri allocations).
            const uint32_t rangeTriCount = range.IndexCount / 3u;
            const uint32_t rangeFirstTri = range.IndexOffset / 3u;
            struct TriHashSlot {
                TriKey Key{};
                uint32_t HeadLocalTri = UINT32_MAX;
            };
            size_t htCap = 64u;
            while (htCap < static_cast<size_t>(rangeTriCount) * 2u) htCap <<= 1u;
            const size_t htMask = htCap - 1u;
            std::vector<TriHashSlot> triTable(htCap);
            std::vector<uint32_t> triNext(rangeTriCount, UINT32_MAX);
            // Insert in reverse order so singly-linked list head pops in ascending FIFO source-triangle order.
            for (uint32_t rt = rangeTriCount; rt-- > 0u;) {
                const uint32_t p = range.IndexOffset + rt * 3u;
                const TriKey tk{ source.Indices[p + 0u], source.Indices[p + 1u], source.Indices[p + 2u] };
                size_t idx = static_cast<size_t>(HashTriKeyU64(tk)) & htMask;
                for (;;) {
                    TriHashSlot& slot = triTable[idx];
                    if (slot.HeadLocalTri == UINT32_MAX) {
                        slot.Key = tk;
                        slot.HeadLocalTri = rt;
                        break;
                    }
                    if (slot.Key == tk) {
                        triNext[rt] = slot.HeadLocalTri;
                        slot.HeadLocalTri = rt;
                        break;
                    }
                    idx = (idx + 1u) & htMask;
                }
            }
            auto popSourceTri = [&](const TriKey& tk, uint32_t& outSrcTri) -> bool {
                size_t idx = static_cast<size_t>(HashTriKeyU64(tk)) & htMask;
                for (;;) {
                    TriHashSlot& slot = triTable[idx];
                    if (slot.HeadLocalTri == UINT32_MAX) {
                        if (slot.Key == TriKey{}) return false;
                    } else if (slot.Key == tk) {
                        const uint32_t localTri = slot.HeadLocalTri;
                        slot.HeadLocalTri = triNext[localTri];
                        outSrcTri = rangeFirstTri + localTri;
                        return true;
                    }
                    idx = (idx + 1u) & htMask;
                }
            };

            uint32_t& slotOrdinal = slotOrdinals[range.MaterialSlot];

            for (size_t mi = 0u; mi < builtCount; ++mi) {
                meshopt_Meshlet gm = meshlets[mi];
                if (gm.triangle_count == 0u || gm.vertex_count < 3u) continue;

                unsigned int* vPtr = mlVertices.data() + gm.vertex_offset;
                unsigned char* tPtr = mlTriangles.data() + gm.triangle_offset;
                if (profile.OptimizeMeshletLocality) {
                    meshopt_optimizeMeshlet(vPtr, tPtr, gm.triangle_count, gm.vertex_count);
                }

                const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
                    vPtr, tPtr, gm.triangle_count, &source.Vertices[0].x, vertexCount, sizeof(glm::vec3));

                StaticMeshletDescriptor desc{};
                desc.MaterialSlot = range.MaterialSlot;
                desc.StableClusterID = (static_cast<uint64_t>(range.MaterialSlot) << 32u) | static_cast<uint64_t>(slotOrdinal++);
                desc.VertexOffset = static_cast<uint32_t>(data.MeshletVertices.size());
                desc.VertexCount = gm.vertex_count;
                desc.TriangleOffset = static_cast<uint32_t>(data.MeshletTriangles.size());
                desc.TriangleCount = gm.triangle_count;
                desc.SourceTriangleOffset = static_cast<uint32_t>(data.SourceTriangleIndices.size());

                glm::vec3 bMin(std::numeric_limits<float>::max());
                glm::vec3 bMax(std::numeric_limits<float>::lowest());
                for (uint32_t lv = 0u; lv < gm.vertex_count; ++lv) {
                    const uint32_t gv = vPtr[lv];
                    const glm::vec3& p = source.Vertices[gv];
                    bMin = glm::min(bMin, p);
                    bMax = glm::max(bMax, p);
                    data.MeshletVertices.push_back(gv);
                }
                desc.BoundsMin = bMin;
                desc.BoundsMax = bMax;
                desc.BoundingSphereCenter = glm::vec3(bounds.center[0], bounds.center[1], bounds.center[2]);
                desc.BoundingSphereRadius = std::max(0.0f, bounds.radius);
                for (uint32_t lv = 0u; lv < gm.vertex_count; ++lv) {
                    const float dist = glm::length(source.Vertices[vPtr[lv]] - desc.BoundingSphereCenter);
                    if (dist > desc.BoundingSphereRadius) {
                        desc.BoundingSphereRadius = dist * (1.0f + 1e-5f) + 1e-6f;
                    }
                }

                desc.ConeApex = glm::vec3(bounds.cone_apex[0], bounds.cone_apex[1], bounds.cone_apex[2]);
                desc.ConeAxis = glm::vec3(bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2]);
                desc.ConeCutoff = bounds.cone_cutoff;
                std::memcpy(desc.ConeAxisS8, bounds.cone_axis_s8, sizeof(desc.ConeAxisS8));
                desc.ConeCutoffS8 = bounds.cone_cutoff_s8;
                if (std::isfinite(desc.ConeCutoff) && desc.ConeCutoff < 0.9999f && glm::length(desc.ConeAxis) > 0.5f) {
                    desc.Flags |= kStaticMeshletFlagConeCullable;
                }

                for (uint32_t t = 0u; t < gm.triangle_count; ++t) {
                    const uint8_t l0 = tPtr[t * 3u + 0u];
                    const uint8_t l1 = tPtr[t * 3u + 1u];
                    const uint8_t l2 = tPtr[t * 3u + 2u];
                    data.MeshletTriangles.push_back(l0);
                    data.MeshletTriangles.push_back(l1);
                    data.MeshletTriangles.push_back(l2);

                    const TriKey tk{ vPtr[l0], vPtr[l1], vPtr[l2] };
                    uint32_t mappedSrcTri = 0u;
                    if (!popSourceTri(tk, mappedSrcTri)) {
                        return fail("Failed mapping emitted meshlet triangle back to source triangle");
                    }
                    data.SourceTriangleIndices.push_back(mappedSrcTri);
                }

                data.Meshlets.push_back(desc);
            }
        }

        // Compute inter-cluster, open-border, and material-seam locked boundary metadata with flat edge map.
        data.MeshletVertexBoundaryFlags.assign(data.MeshletVertices.size(), 0u);
        FlatEdgeMap<EdgeMeshletInfo> edgeToMeshlets(data.SourceIndexCount / 2u + data.SourceIndexCount / 4u);
        for (uint32_t mi = 0u; mi < static_cast<uint32_t>(data.Meshlets.size()); ++mi) {
            const auto& m = data.Meshlets[mi];
            for (uint32_t t = 0u; t < m.TriangleCount; ++t) {
                const uint32_t tBase = m.TriangleOffset + t * 3u;
                const uint32_t v0 = data.MeshletVertices[m.VertexOffset + data.MeshletTriangles[tBase + 0u]];
                const uint32_t v1 = data.MeshletVertices[m.VertexOffset + data.MeshletTriangles[tBase + 1u]];
                const uint32_t v2 = data.MeshletVertices[m.VertexOffset + data.MeshletTriangles[tBase + 2u]];
                const uint64_t edges[3] = {
                    MakeEdgeKeyU64(v0, v1),
                    MakeEdgeKeyU64(v1, v2),
                    MakeEdgeKeyU64(v2, v0)
                };
                for (uint64_t ek : edges) {
                    bool inserted = false;
                    EdgeMeshletInfo& info = edgeToMeshlets.FindOrInsert(ek, inserted);
                    if (inserted) {
                        info.FirstMeshlet = mi;
                    } else if (info.FirstMeshlet != mi) {
                        info.MultiMeshlet = 1u;
                    }
                }
            }
        }

        std::vector<uint32_t> boundaryLocalEdges;
        for (uint32_t mi = 0u; mi < static_cast<uint32_t>(data.Meshlets.size()); ++mi) {
            auto& m = data.Meshlets[mi];
            boundaryLocalEdges.clear();
            for (uint32_t t = 0u; t < m.TriangleCount; ++t) {
                const uint32_t tBase = m.TriangleOffset + t * 3u;
                const uint8_t lIdx[3] = {
                    data.MeshletTriangles[tBase + 0u],
                    data.MeshletTriangles[tBase + 1u],
                    data.MeshletTriangles[tBase + 2u]
                };
                for (uint32_t e = 0u; e < 3u; ++e) {
                    const uint8_t la = lIdx[e];
                    const uint8_t lb = lIdx[(e + 1u) % 3u];
                    const uint32_t ga = data.MeshletVertices[m.VertexOffset + la];
                    const uint32_t gb = data.MeshletVertices[m.VertexOffset + lb];
                    const uint64_t ek = MakeEdgeKeyU64(ga, gb);

                    uint8_t edgeVertFlags = 0u;
                    const EdgeMeshletInfo* meshletInfo = edgeToMeshlets.Find(ek);
                    if (meshletInfo && meshletInfo->MultiMeshlet != 0u) {
                        edgeVertFlags |= kStaticMeshletVertexBoundaryCluster;
                        m.Flags |= kStaticMeshletFlagHasClusterBoundary;
                    }
                    const SrcEdgeInfo* srcInfo = sourceEdgeInfo.Find(ek);
                    if (srcInfo) {
                        if (profile.LockOpenBorders && srcInfo->Count == 1u) {
                            edgeVertFlags |= kStaticMeshletVertexBoundaryOpenBorder;
                            m.Flags |= kStaticMeshletFlagHasOpenBorder;
                        }
                        if (profile.LockMaterialSeams &&
                            (srcInfo->MultiSlot != 0u ||
                             (vertexPositionSeamFlag[ga] != 0u && vertexPositionSeamFlag[gb] != 0u))) {
                            edgeVertFlags |= kStaticMeshletVertexBoundaryMaterialSeam;
                            m.Flags |= kStaticMeshletFlagHasMaterialSeam;
                        }
                    }

                    if (edgeVertFlags != 0u) {
                        data.MeshletVertexBoundaryFlags[m.VertexOffset + la] |= edgeVertFlags;
                        data.MeshletVertexBoundaryFlags[m.VertexOffset + lb] |= edgeVertFlags;
                        const uint32_t eMin = std::min<uint32_t>(la, lb);
                        const uint32_t eMax = std::max<uint32_t>(la, lb);
                        boundaryLocalEdges.push_back((eMin << 16u) | eMax);
                    }
                }
            }
            std::sort(boundaryLocalEdges.begin(), boundaryLocalEdges.end());
            boundaryLocalEdges.erase(std::unique(boundaryLocalEdges.begin(), boundaryLocalEdges.end()), boundaryLocalEdges.end());

            m.LockedBoundaryEdgeCount = static_cast<uint32_t>(boundaryLocalEdges.size());
            uint32_t bVertCount = 0u;
            uint64_t bMask = 0ull;
            for (uint32_t lv = 0u; lv < m.VertexCount; ++lv) {
                const uint32_t gv = data.MeshletVertices[m.VertexOffset + lv];
                if (!lockedVertexMask.empty() && lockedVertexMask[gv] != 0u) {
                    data.MeshletVertexBoundaryFlags[m.VertexOffset + lv] |= kStaticMeshletVertexBoundaryCallerLocked;
                }
                if (vertexPositionSeamFlag[gv] != 0u) {
                    data.MeshletVertexBoundaryFlags[m.VertexOffset + lv] |= kStaticMeshletVertexBoundaryMaterialSeam;
                    m.Flags |= kStaticMeshletFlagHasMaterialSeam;
                }
                if (data.MeshletVertexBoundaryFlags[m.VertexOffset + lv] != 0u) {
                    ++bVertCount;
                    if (lv < 64u) {
                        bMask |= (1ull << lv);
                    }
                }
            }
            m.LockedBoundaryVertexCount = bVertCount;
            m.BoundaryVertexMask = bMask;
        }

        std::string valErr;
        if (!Validate(data, &source, &valErr)) {
            return fail("Built meshlets failed validation: " + valErr);
        }

        result.Success = true;
        result.Data = std::move(data);
        result.Diagnostics.push_back(
            "Built " + std::to_string(result.Data.Meshlets.size()) + " meshlets (maxV=" +
            std::to_string(profile.MaxVertices) + ", maxT=" + std::to_string(profile.MaxTriangles) + ")");
        return result;
    }

    bool StaticMeshletBuilder::SerializeMeshletSection(const StaticMeshletData& data,
                                                       std::vector<uint8_t>& outBytes,
                                                       std::string* outError) {
        outBytes.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }

        auto appendBytes = [&](const void* src, size_t byteCount) {
            if (byteCount == 0u) return;
            const auto* p = static_cast<const uint8_t*>(src);
            outBytes.insert(outBytes.end(), p, p + byteCount);
        };
        auto appendStruct = [&](const auto& v) {
            appendBytes(&v, sizeof(v));
        };

        MeshletSectionHeaderV1 hdr{};
        hdr.SchemaVersion = data.SchemaVersion;
        hdr.MeshOptimizerVersion = data.MeshOptimizerVersion;
        hdr.MaxVertices = data.MaxVertices;
        hdr.MaxTriangles = data.MaxTriangles;
        hdr.SourceVertexCount = data.SourceVertexCount;
        hdr.SourceIndexCount = data.SourceIndexCount;
        std::memcpy(hdr.SourceGeometryHash, data.SourceGeometryHash.Bytes.data(), 32u);
        std::memcpy(hdr.ProfileHash, data.ProfileHash.Bytes.data(), 32u);
        hdr.MaterialRangeCount = static_cast<uint32_t>(data.MaterialRanges.size());
        hdr.MeshletCount = static_cast<uint32_t>(data.Meshlets.size());
        hdr.MeshletVertexCount = static_cast<uint32_t>(data.MeshletVertices.size());
        hdr.MeshletTriangleByteCount = static_cast<uint32_t>(data.MeshletTriangles.size());
        hdr.SourceTriangleCount = static_cast<uint32_t>(data.SourceTriangleIndices.size());
        hdr.MeshletVertexBoundaryFlagCount = static_cast<uint32_t>(data.MeshletVertexBoundaryFlags.size());
        hdr.Flags = 0u;
        appendStruct(hdr);

        appendBytes(data.MaterialRanges.data(), data.MaterialRanges.size() * sizeof(StaticMeshMaterialRange));

        for (const auto& m : data.Meshlets) {
            MeshletDescriptorRecordV1 rec{};
            rec.StableClusterID = m.StableClusterID;
            rec.MaterialSlot = m.MaterialSlot;
            rec.VertexOffset = m.VertexOffset;
            rec.VertexCount = m.VertexCount;
            rec.TriangleOffset = m.TriangleOffset;
            rec.TriangleCount = m.TriangleCount;
            rec.SourceTriangleOffset = m.SourceTriangleOffset;
            rec.Flags = m.Flags;
            rec.LockedBoundaryVertexCount = m.LockedBoundaryVertexCount;
            rec.LockedBoundaryEdgeCount = m.LockedBoundaryEdgeCount;
            rec.BoundaryVertexMask = m.BoundaryVertexMask;
            rec.BoundsMin[0] = m.BoundsMin.x; rec.BoundsMin[1] = m.BoundsMin.y; rec.BoundsMin[2] = m.BoundsMin.z;
            rec.BoundsMax[0] = m.BoundsMax.x; rec.BoundsMax[1] = m.BoundsMax.y; rec.BoundsMax[2] = m.BoundsMax.z;
            rec.BoundingSphereCenter[0] = m.BoundingSphereCenter.x;
            rec.BoundingSphereCenter[1] = m.BoundingSphereCenter.y;
            rec.BoundingSphereCenter[2] = m.BoundingSphereCenter.z;
            rec.BoundingSphereRadius = m.BoundingSphereRadius;
            rec.ConeApex[0] = m.ConeApex.x; rec.ConeApex[1] = m.ConeApex.y; rec.ConeApex[2] = m.ConeApex.z;
            rec.ConeAxis[0] = m.ConeAxis.x; rec.ConeAxis[1] = m.ConeAxis.y; rec.ConeAxis[2] = m.ConeAxis.z;
            rec.ConeCutoff = m.ConeCutoff;
            std::memcpy(rec.ConeAxisS8, m.ConeAxisS8, sizeof(rec.ConeAxisS8));
            rec.ConeCutoffS8 = m.ConeCutoffS8;
            appendStruct(rec);
        }

        appendBytes(data.MeshletVertices.data(), data.MeshletVertices.size() * sizeof(uint32_t));
        appendBytes(data.MeshletTriangles.data(), data.MeshletTriangles.size() * sizeof(uint8_t));
        appendBytes(data.SourceTriangleIndices.data(), data.SourceTriangleIndices.size() * sizeof(uint32_t));
        appendBytes(data.MeshletVertexBoundaryFlags.data(), data.MeshletVertexBoundaryFlags.size() * sizeof(uint8_t));
        return true;
    }

    bool StaticMeshletBuilder::DeserializeMeshletSection(std::span<const uint8_t> bytes,
                                                         StaticMeshletData& outData,
                                                         std::string* outError) {
        outData = {};
        auto fail = [&](std::string msg) {
            outData = {};
            if (outError) *outError = std::move(msg);
            return false;
        };

        const uint8_t* ptr = bytes.data();
        size_t remaining = bytes.size();
        auto readBytes = [&](void* dst, size_t n) -> bool {
            if (n > remaining) return false;
            if (n > 0u) std::memcpy(dst, ptr, n);
            ptr += n;
            remaining -= n;
            return true;
        };

        MeshletSectionHeaderV1 hdr{};
        if (!readBytes(&hdr, sizeof(hdr))) {
            return fail("MSHL section smaller than header");
        }
        if (std::memcmp(hdr.Magic, "MSHL", 4) != 0) {
            return fail("MSHL section magic mismatch");
        }
        if (hdr.SchemaVersion != kStaticMeshletSchemaVersion) {
            return fail("MSHL schema version mismatch");
        }
        if (hdr.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("MSHL meshoptimizer version mismatch");
        }
        if (hdr.Flags != 0u) {
            return fail("MSHL unsupported header flags");
        }
        if (hdr.MaterialRangeCount == 0u || hdr.MeshletCount == 0u ||
            hdr.MeshletVertexCount == 0u || hdr.MeshletTriangleByteCount == 0u ||
            hdr.SourceTriangleCount == 0u ||
            hdr.MeshletVertexBoundaryFlagCount != hdr.MeshletVertexCount) {
            return fail("MSHL section array counts invalid");
        }

        auto checkedMul = [](uint32_t count, size_t elemSize, size_t& outBytes) -> bool {
            if (static_cast<uint64_t>(count) > std::numeric_limits<size_t>::max() / elemSize) return false;
            outBytes = static_cast<size_t>(count) * elemSize;
            return true;
        };

        size_t rangeBytes = 0u, mlBytes = 0u, vBytes = 0u, tBytes = 0u, srcTriBytes = 0u, bfBytes = 0u;
        if (!checkedMul(hdr.MaterialRangeCount, sizeof(StaticMeshMaterialRange), rangeBytes) ||
            !checkedMul(hdr.MeshletCount, sizeof(MeshletDescriptorRecordV1), mlBytes) ||
            !checkedMul(hdr.MeshletVertexCount, sizeof(uint32_t), vBytes) ||
            !checkedMul(hdr.MeshletTriangleByteCount, sizeof(uint8_t), tBytes) ||
            !checkedMul(hdr.SourceTriangleCount, sizeof(uint32_t), srcTriBytes) ||
            !checkedMul(hdr.MeshletVertexBoundaryFlagCount, sizeof(uint8_t), bfBytes)) {
            return fail("MSHL payload byte size overflow");
        }

        size_t totalNeeded = 0u;
        auto checkedAdd = [&](size_t part) -> bool {
            if (part > std::numeric_limits<size_t>::max() - totalNeeded) return false;
            totalNeeded += part;
            return true;
        };
        if (!checkedAdd(rangeBytes) || !checkedAdd(mlBytes) || !checkedAdd(vBytes) ||
            !checkedAdd(tBytes) || !checkedAdd(srcTriBytes) || !checkedAdd(bfBytes) ||
            totalNeeded != remaining) {
            return fail("MSHL payload size mismatch or truncated");
        }

        outData.SchemaVersion = hdr.SchemaVersion;
        outData.MeshOptimizerVersion = hdr.MeshOptimizerVersion;
        outData.MaxVertices = hdr.MaxVertices;
        outData.MaxTriangles = hdr.MaxTriangles;
        outData.SourceVertexCount = hdr.SourceVertexCount;
        outData.SourceIndexCount = hdr.SourceIndexCount;
        std::memcpy(outData.SourceGeometryHash.Bytes.data(), hdr.SourceGeometryHash, 32u);
        std::memcpy(outData.ProfileHash.Bytes.data(), hdr.ProfileHash, 32u);

        outData.MaterialRanges.resize(hdr.MaterialRangeCount);
        if (!readBytes(outData.MaterialRanges.data(), rangeBytes)) {
            return fail("MSHL failed reading MaterialRanges");
        }

        outData.Meshlets.resize(hdr.MeshletCount);
        for (uint32_t i = 0u; i < hdr.MeshletCount; ++i) {
            MeshletDescriptorRecordV1 rec{};
            if (!readBytes(&rec, sizeof(rec))) {
                return fail("MSHL failed reading descriptor record");
            }
            StaticMeshletDescriptor& d = outData.Meshlets[i];
            d.StableClusterID = rec.StableClusterID;
            d.MaterialSlot = rec.MaterialSlot;
            d.VertexOffset = rec.VertexOffset;
            d.VertexCount = rec.VertexCount;
            d.TriangleOffset = rec.TriangleOffset;
            d.TriangleCount = rec.TriangleCount;
            d.SourceTriangleOffset = rec.SourceTriangleOffset;
            d.Flags = rec.Flags;
            d.LockedBoundaryVertexCount = rec.LockedBoundaryVertexCount;
            d.LockedBoundaryEdgeCount = rec.LockedBoundaryEdgeCount;
            d.BoundaryVertexMask = rec.BoundaryVertexMask;
            d.BoundsMin = glm::vec3(rec.BoundsMin[0], rec.BoundsMin[1], rec.BoundsMin[2]);
            d.BoundsMax = glm::vec3(rec.BoundsMax[0], rec.BoundsMax[1], rec.BoundsMax[2]);
            d.BoundingSphereCenter = glm::vec3(rec.BoundingSphereCenter[0], rec.BoundingSphereCenter[1], rec.BoundingSphereCenter[2]);
            d.BoundingSphereRadius = rec.BoundingSphereRadius;
            d.ConeApex = glm::vec3(rec.ConeApex[0], rec.ConeApex[1], rec.ConeApex[2]);
            d.ConeAxis = glm::vec3(rec.ConeAxis[0], rec.ConeAxis[1], rec.ConeAxis[2]);
            d.ConeCutoff = rec.ConeCutoff;
            std::memcpy(d.ConeAxisS8, rec.ConeAxisS8, sizeof(d.ConeAxisS8));
            d.ConeCutoffS8 = rec.ConeCutoffS8;
        }

        outData.MeshletVertices.resize(hdr.MeshletVertexCount);
        outData.MeshletTriangles.resize(hdr.MeshletTriangleByteCount);
        outData.SourceTriangleIndices.resize(hdr.SourceTriangleCount);
        outData.MeshletVertexBoundaryFlags.resize(hdr.MeshletVertexBoundaryFlagCount);
        if (!readBytes(outData.MeshletVertices.data(), vBytes) ||
            !readBytes(outData.MeshletTriangles.data(), tBytes) ||
            !readBytes(outData.SourceTriangleIndices.data(), srcTriBytes) ||
            !readBytes(outData.MeshletVertexBoundaryFlags.data(), bfBytes)) {
            return fail("MSHL failed reading payload arrays");
        }

        return Validate(outData, nullptr, outError);
    }

    bool StaticMeshletBuilder::MakeMeshletSectionInput(const StaticMeshletData& data,
                                                         SectionedBinaryWriter::SectionInput& outSection,
                                                         std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, "MSHL", 4);
        outSection.SchemaVersion = kStaticMeshletSchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        return SerializeMeshletSection(data, outSection.Data, outError);
    }

} // namespace Kite
