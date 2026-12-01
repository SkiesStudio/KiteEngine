#include <Kite/StaticMeshLOD.hpp>
#include <Kite/AssetSerializer.hpp>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>

namespace Kite {

    namespace {

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteVec2(const glm::vec2& v) {
            return std::isfinite(v.x) && std::isfinite(v.y);
        }

        struct QuantizedPosKey {
            int64_t X = 0;
            int64_t Y = 0;
            int64_t Z = 0;

            bool operator<(const QuantizedPosKey& o) const {
                return std::tie(X, Y, Z) < std::tie(o.X, o.Y, o.Z);
            }
        };

        QuantizedPosKey MakePosKey(const glm::vec3& p) {
            auto quant = [](float v) -> int64_t {
                const double clean = (std::fabs(static_cast<double>(v)) < 1e-12) ? 0.0 : static_cast<double>(v);
                return static_cast<int64_t>(std::llround(clean * 100000.0));
            };
            return { quant(p.x), quant(p.y), quant(p.z) };
        }

        bool NormalizeAndValidateRanges(const std::vector<StaticMeshMaterialRange>& inputRanges,
                                        uint32_t totalIndexCount,
                                        std::vector<StaticMeshMaterialRange>& outRanges,
                                        std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            outRanges.clear();
            if (totalIndexCount == 0 || (totalIndexCount % 3u) != 0) {
                return fail("Total index count must be a non-zero multiple of 3");
            }
            if (inputRanges.empty()) {
                outRanges.push_back({ 0u, 0u, totalIndexCount });
                return true;
            }
            outRanges = inputRanges;
            std::sort(outRanges.begin(), outRanges.end(), [](const StaticMeshMaterialRange& a, const StaticMeshMaterialRange& b) {
                return std::tie(a.IndexOffset, a.MaterialSlot) < std::tie(b.IndexOffset, b.MaterialSlot);
            });
            uint32_t cursor = 0;
            for (const auto& r : outRanges) {
                if (r.IndexCount == 0 || (r.IndexOffset % 3u) != 0 || (r.IndexCount % 3u) != 0) {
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

        void BuildVertexLocks(const KiteMeshSource& source,
                              const std::vector<StaticMeshMaterialRange>& ranges,
                              const std::vector<uint8_t>& callerLocks,
                              bool lockMaterialSeams,
                              std::vector<unsigned char>& outLocks) {
            const size_t vertexCount = source.Vertices.size();
            outLocks.assign(vertexCount, 0u);
            for (size_t i = 0; i < vertexCount && i < callerLocks.size(); ++i) {
                if (callerLocks[i] != 0) {
                    outLocks[i] |= meshopt_SimplifyVertex_Lock;
                }
            }

            if (!lockMaterialSeams || ranges.size() <= 1u) {
                return;
            }

            struct PosMaterialInfo {
                uint32_t FirstSlot = UINT32_MAX;
                bool SharedSeam = false;
            };
            std::map<QuantizedPosKey, PosMaterialInfo> posToMat;
            for (const auto& range : ranges) {
                const uint32_t end = range.IndexOffset + range.IndexCount;
                for (uint32_t idxPos = range.IndexOffset; idxPos < end; ++idxPos) {
                    const uint32_t v = source.Indices[idxPos];
                    const QuantizedPosKey key = MakePosKey(source.Vertices[v]);
                    auto [it, inserted] = posToMat.emplace(key, PosMaterialInfo{ range.MaterialSlot, false });
                    if (!inserted && it->second.FirstSlot != range.MaterialSlot) {
                        it->second.SharedSeam = true;
                    }
                }
            }
            for (size_t v = 0; v < vertexCount; ++v) {
                const auto it = posToMat.find(MakePosKey(source.Vertices[v]));
                if (it != posToMat.end() && it->second.SharedSeam) {
                    outLocks[v] |= meshopt_SimplifyVertex_Lock;
                }
            }
        }

        struct PackedAttributes {
            std::vector<float> Values;
            std::vector<float> Weights;
            size_t AttributeCount = 0;
            size_t FloatStride = 0;
        };

        PackedAttributes PackSourceAttributes(const KiteMeshSource& source, const StaticMeshLODProfile& profile) {
            PackedAttributes packed;
            const size_t vCount = source.Vertices.size();
            const bool hasNormals = (source.Normals.size() == vCount && profile.NormalAttributeWeight > 0.0f);
            const bool hasUVs = (source.UVs.size() == vCount && profile.UVAttributeWeight > 0.0f);

            if (!hasNormals && !hasUVs) {
                return packed;
            }

            if (hasNormals) {
                packed.AttributeCount += 3u;
                packed.Weights.push_back(profile.NormalAttributeWeight);
                packed.Weights.push_back(profile.NormalAttributeWeight);
                packed.Weights.push_back(profile.NormalAttributeWeight);
            }
            if (hasUVs) {
                packed.AttributeCount += 2u;
                packed.Weights.push_back(profile.UVAttributeWeight);
                packed.Weights.push_back(profile.UVAttributeWeight);
            }

            packed.FloatStride = packed.AttributeCount;
            packed.Values.resize(vCount * packed.FloatStride, 0.0f);

            for (size_t v = 0; v < vCount; ++v) {
                float* dst = packed.Values.data() + v * packed.FloatStride;
                size_t cursor = 0;
                if (hasNormals) {
                    glm::vec3 n = source.Normals[v];
                    const float len = glm::length(n);
                    if (len > 1e-6f) {
                        n /= len;
                    } else {
                        n = glm::vec3(0.0f, 1.0f, 0.0f);
                    }
                    dst[cursor++] = n.x;
                    dst[cursor++] = n.y;
                    dst[cursor++] = n.z;
                }
                if (hasUVs) {
                    dst[cursor++] = source.UVs[v].x;
                    dst[cursor++] = source.UVs[v].y;
                }
            }
            return packed;
        }

        size_t RunSimplifyCall(const KiteMeshSource& source,
                               const uint32_t* srcIndices,
                               size_t srcIndexCount,
                               const PackedAttributes& attrs,
                               const unsigned char* vertexLock,
                               size_t targetIndexCount,
                               float targetError,
                               unsigned int options,
                               std::vector<uint32_t>& outIndices,
                               float& outRelativeError) {
            outIndices.resize(srcIndexCount);
            float relError = 0.0f;
            size_t resultCount = 0;
            if (attrs.AttributeCount > 0) {
                resultCount = meshopt_simplifyWithAttributes(
                    outIndices.data(),
                    srcIndices,
                    srcIndexCount,
                    &source.Vertices[0].x,
                    source.Vertices.size(),
                    sizeof(glm::vec3),
                    attrs.Values.data(),
                    attrs.FloatStride * sizeof(float),
                    attrs.Weights.data(),
                    attrs.AttributeCount,
                    vertexLock,
                    targetIndexCount,
                    targetError,
                    options,
                    &relError);
            } else if (vertexLock != nullptr) {
                resultCount = meshopt_simplifyWithAttributes(
                    outIndices.data(),
                    srcIndices,
                    srcIndexCount,
                    &source.Vertices[0].x,
                    source.Vertices.size(),
                    sizeof(glm::vec3),
                    nullptr,
                    0u,
                    nullptr,
                    0u,
                    vertexLock,
                    targetIndexCount,
                    targetError,
                    options,
                    &relError);
            } else {
                resultCount = meshopt_simplify(
                    outIndices.data(),
                    srcIndices,
                    srcIndexCount,
                    &source.Vertices[0].x,
                    source.Vertices.size(),
                    sizeof(glm::vec3),
                    targetIndexCount,
                    targetError,
                    options,
                    &relError);
            }
            outIndices.resize(resultCount);
            outRelativeError = relError;
            return resultCount;
        }

        void OptimizeAndCompactLevel(const KiteMeshSource& source,
                                     const std::vector<uint32_t>& rawIndices,
                                     const std::vector<StaticMeshMaterialRange>& rawRanges,
                                     bool optimizeOrder,
                                     StaticMeshLODLevel& outLevel) {
            const size_t srcVertexCount = source.Vertices.size();
            const size_t totalIndices = rawIndices.size();

            outLevel.Indices = rawIndices;
            outLevel.MaterialRanges = rawRanges;

            if (optimizeOrder && totalIndices > 0) {
                for (const auto& range : outLevel.MaterialRanges) {
                    if (range.IndexCount == 0) continue;
                    std::vector<uint32_t> tmp(
                        outLevel.Indices.begin() + range.IndexOffset,
                        outLevel.Indices.begin() + range.IndexOffset + range.IndexCount);
                    meshopt_optimizeVertexCache(tmp.data(), tmp.data(), range.IndexCount, srcVertexCount);
                    meshopt_optimizeOverdraw(tmp.data(), tmp.data(), range.IndexCount,
                                             &source.Vertices[0].x, srcVertexCount, sizeof(glm::vec3), 1.05f);
                    std::copy(tmp.begin(), tmp.end(), outLevel.Indices.begin() + range.IndexOffset);
                }
            }

            std::vector<unsigned int> remap(srcVertexCount, ~0u);
            const size_t uniqueVerts = meshopt_optimizeVertexFetchRemap(
                remap.data(), outLevel.Indices.data(), totalIndices, srcVertexCount);

            outLevel.Positions.resize(uniqueVerts);
            meshopt_remapVertexBuffer(
                outLevel.Positions.data(), source.Vertices.data(), srcVertexCount, sizeof(glm::vec3), remap.data());

            if (source.Normals.size() == srcVertexCount) {
                outLevel.Normals.resize(uniqueVerts);
                meshopt_remapVertexBuffer(
                    outLevel.Normals.data(), source.Normals.data(), srcVertexCount, sizeof(glm::vec3), remap.data());
            } else {
                outLevel.Normals.clear();
            }

            if (source.UVs.size() == srcVertexCount) {
                outLevel.UVs.resize(uniqueVerts);
                meshopt_remapVertexBuffer(
                    outLevel.UVs.data(), source.UVs.data(), srcVertexCount, sizeof(glm::vec2), remap.data());
            } else {
                outLevel.UVs.clear();
            }

            meshopt_remapIndexBuffer(
                outLevel.Indices.data(), outLevel.Indices.data(), totalIndices, remap.data());

            StaticMeshLODBuilder::ComputeBounds(
                outLevel.Positions,
                outLevel.BoundsMin,
                outLevel.BoundsMax,
                outLevel.BoundingSphereCenter,
                outLevel.BoundingSphereRadius);
        }

        StaticMeshLODLevel CopyRetainedLevel(const StaticMeshLODLevel& prior,
                                             uint32_t levelIndex,
                                             float targetRatio,
                                             uint32_t targetTris,
                                             uint32_t sourceTris,
                                             float relativeError,
                                             float simplifyScale,
                                             StaticMeshLODStopReason reason) {
            StaticMeshLODLevel lvl = prior;
            lvl.LevelIndex = levelIndex;
            lvl.TargetRatio = targetRatio;
            lvl.TargetTriangleCount = targetTris;
            lvl.SourceTriangleCount = sourceTris;
            lvl.RelativeError = std::max(prior.RelativeError, relativeError);
            lvl.ObjectSpaceError = lvl.RelativeError * simplifyScale;
            lvl.StopReason = reason;
            return lvl;
        }

    } // namespace

    uint32_t GetMeshOptimizerVersion() {
        return MESHOPTIMIZER_VERSION;
    }

    const char* GetMeshOptimizerPinTag() {
        return "v1.3";
    }

    const char* StaticMeshLODStopReasonName(StaticMeshLODStopReason reason) {
        switch (reason) {
            case StaticMeshLODStopReason::BaseLevel:             return "BaseLevel";
            case StaticMeshLODStopReason::TargetReached:         return "TargetReached";
            case StaticMeshLODStopReason::ErrorLimitReached:     return "ErrorLimitReached";
            case StaticMeshLODStopReason::TopologyLocked:        return "TopologyLocked";
            case StaticMeshLODStopReason::MinTrianglesReached:   return "MinTrianglesReached";
            case StaticMeshLODStopReason::InsufficientReduction: return "InsufficientReduction";
            case StaticMeshLODStopReason::DegenerateInput:       return "DegenerateInput";
            default:                                             return "Unknown";
        }
    }

    void StaticMeshLODBuilder::ComputeBounds(const std::vector<glm::vec3>& positions,
                                             glm::vec3& outMin,
                                             glm::vec3& outMax,
                                             glm::vec3& outSphereCenter,
                                             float& outSphereRadius) {
        if (positions.empty()) {
            outMin = outMax = outSphereCenter = glm::vec3(0.0f);
            outSphereRadius = 0.0f;
            return;
        }
        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        for (const auto& p : positions) {
            bMin = glm::min(bMin, p);
            bMax = glm::max(bMax, p);
        }
        outMin = bMin;
        outMax = bMax;
        outSphereCenter = 0.5f * (bMin + bMax);
        float maxDistSq = 0.0f;
        for (const auto& p : positions) {
            const glm::vec3 d = p - outSphereCenter;
            maxDistSq = std::max(maxDistSq, glm::dot(d, d));
        }
        outSphereRadius = std::sqrt(maxDistSq);
    }

    bool StaticMeshLODBuilder::ValidateLevel(const StaticMeshLODLevel& level, std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };
        if (level.Positions.empty() || level.Indices.empty() || (level.Indices.size() % 3u) != 0) {
            return fail("LOD level has empty positions/indices or non-triangle index count");
        }
        if (!level.Normals.empty() && level.Normals.size() != level.Positions.size()) {
            return fail("LOD level normal count mismatches vertex count");
        }
        if (!level.UVs.empty() && level.UVs.size() != level.Positions.size()) {
            return fail("LOD level UV count mismatches vertex count");
        }
        if (!std::isfinite(level.RelativeError) || !std::isfinite(level.ObjectSpaceError) ||
            !std::isfinite(level.BoundingSphereRadius) || !IsFiniteVec3(level.BoundsMin) ||
            !IsFiniteVec3(level.BoundsMax) || !IsFiniteVec3(level.BoundingSphereCenter)) {
            return fail("LOD level contains non-finite bounds or error metadata");
        }
        for (size_t v = 0; v < level.Positions.size(); ++v) {
            if (!IsFiniteVec3(level.Positions[v])) {
                return fail("LOD level vertex position is non-finite");
            }
            if (!level.Normals.empty() && !IsFiniteVec3(level.Normals[v])) {
                return fail("LOD level vertex normal is non-finite");
            }
            if (!level.UVs.empty() && !IsFiniteVec2(level.UVs[v])) {
                return fail("LOD level vertex UV is non-finite");
            }
            const auto& p = level.Positions[v];
            if (p.x < level.BoundsMin.x - 1e-4f || p.y < level.BoundsMin.y - 1e-4f || p.z < level.BoundsMin.z - 1e-4f ||
                p.x > level.BoundsMax.x + 1e-4f || p.y > level.BoundsMax.y + 1e-4f || p.z > level.BoundsMax.z + 1e-4f) {
                return fail("LOD level vertex lies outside recorded AABB bounds");
            }
        }
        const uint32_t vCount = static_cast<uint32_t>(level.Positions.size());
        for (uint32_t idx : level.Indices) {
            if (idx >= vCount) {
                return fail("LOD level index out of vertex bounds");
            }
        }
        std::vector<StaticMeshMaterialRange> dummy;
        if (!NormalizeAndValidateRanges(level.MaterialRanges, static_cast<uint32_t>(level.Indices.size()), dummy, outError)) {
            return false;
        }
        return true;
    }

    bool StaticMeshLODBuilder::ValidateChain(const StaticMeshLODChain& chain, std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };
        if (chain.SchemaVersion != kStaticMeshLODSchemaVersion) {
            return fail("Unexpected StaticMeshLODChain schema version");
        }
        if (chain.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("Mismatched meshoptimizer version in StaticMeshLODChain");
        }
        if (chain.Levels.empty() || chain.Levels.size() > kStaticMeshMaxLODLevels) {
            return fail("LOD chain level count out of [1..4] range");
        }
        for (size_t i = 0; i < chain.Levels.size(); ++i) {
            if (chain.Levels[i].LevelIndex != i) {
                return fail("LOD chain level index sequence mismatch");
            }
            if (!ValidateLevel(chain.Levels[i], outError)) {
                return false;
            }
            if (i > 0 && chain.Levels[i].TriangleCount() > chain.Levels[i - 1].TriangleCount()) {
                return fail("LOD triangle counts must be monotonically non-increasing");
            }
        }
        return true;
    }

    StaticMeshLODBuildResult StaticMeshLODBuilder::Build(const KiteMeshSource& source,
                                                         const StaticMeshLODProfile& profile,
                                                         const std::vector<StaticMeshMaterialRange>& materialRanges,
                                                         const std::vector<uint8_t>& lockedVertexMask) {
        StaticMeshLODBuildResult res;
        auto fail = [&](std::string msg) {
            res.Success = false;
            res.ErrorMessage = std::move(msg);
            return res;
        };

        if (profile.LevelCount == 0 || profile.LevelCount > kStaticMeshMaxLODLevels) {
            return fail("StaticMeshLODProfile::LevelCount must be in [1..4]");
        }
        if (source.Vertices.empty() || source.Indices.empty() || (source.Indices.size() % 3u) != 0) {
            return fail("Source mesh must have non-empty vertices and triangle-aligned indices");
        }
        const uint32_t vertexCount = static_cast<uint32_t>(source.Vertices.size());
        const uint32_t totalIndexCount = static_cast<uint32_t>(source.Indices.size());
        const uint32_t sourceTris = totalIndexCount / 3u;

        if (!source.Normals.empty() && source.Normals.size() != vertexCount) {
            return fail("Source mesh Normals size does not match Vertices size");
        }
        if (!source.UVs.empty() && source.UVs.size() != vertexCount) {
            return fail("Source mesh UVs size does not match Vertices size");
        }
        if (!lockedVertexMask.empty() && lockedVertexMask.size() != vertexCount) {
            return fail("Caller lockedVertexMask size does not match Vertices size");
        }
        for (uint32_t i = 0; i < vertexCount; ++i) {
            if (!IsFiniteVec3(source.Vertices[i])) {
                return fail("Source mesh contains non-finite vertex position");
            }
            if (!source.Normals.empty() && !IsFiniteVec3(source.Normals[i])) {
                return fail("Source mesh contains non-finite normal");
            }
            if (!source.UVs.empty() && !IsFiniteVec2(source.UVs[i])) {
                return fail("Source mesh contains non-finite UV");
            }
        }
        for (uint32_t idx : source.Indices) {
            if (idx >= vertexCount) {
                return fail("Source mesh index out of vertex bounds");
            }
        }

        std::vector<StaticMeshMaterialRange> baseRanges;
        std::string rangeErr;
        if (!NormalizeAndValidateRanges(materialRanges, totalIndexCount, baseRanges, &rangeErr)) {
            return fail(std::move(rangeErr));
        }

        res.Chain.SchemaVersion = kStaticMeshLODSchemaVersion;
        res.Chain.MeshOptimizerVersion = GetMeshOptimizerVersion();
        res.Chain.SimplifyScale = meshopt_simplifyScale(
            &source.Vertices[0].x, vertexCount, sizeof(glm::vec3));

        // LOD0 preserves authored geometry, vertices, attributes, and material ranges verbatim.
        StaticMeshLODLevel lod0;
        lod0.LevelIndex = 0;
        lod0.TargetRatio = 1.0f;
        lod0.TargetTriangleCount = sourceTris;
        lod0.SourceTriangleCount = sourceTris;
        lod0.RelativeError = 0.0f;
        lod0.ObjectSpaceError = 0.0f;
        lod0.StopReason = StaticMeshLODStopReason::BaseLevel;
        lod0.Positions = source.Vertices;
        lod0.Normals = source.Normals;
        lod0.UVs = source.UVs;
        lod0.Indices = source.Indices;
        lod0.MaterialRanges = baseRanges;
        ComputeBounds(lod0.Positions, lod0.BoundsMin, lod0.BoundsMax,
                      lod0.BoundingSphereCenter, lod0.BoundingSphereRadius);

        std::string valErr;
        if (!ValidateLevel(lod0, &valErr)) {
            return fail("LOD0 failed validation: " + valErr);
        }
        res.Chain.Levels.push_back(std::move(lod0));

        if (profile.LevelCount == 1u) {
            res.Success = true;
            return res;
        }

        std::vector<unsigned char> vertexLock;
        BuildVertexLocks(source, baseRanges, lockedVertexMask, profile.LockMaterialSeams, vertexLock);
        const bool hasAnyLocks = std::any_of(vertexLock.begin(), vertexLock.end(), [](unsigned char c) { return c != 0; });
        const unsigned char* lockPtr = hasAnyLocks ? vertexLock.data() : nullptr;

        const PackedAttributes packedAttrs = PackSourceAttributes(source, profile);
        unsigned int baseOptions = 0u;
        if (profile.LockOpenBorders) {
            baseOptions |= meshopt_SimplifyLockBorder;
        }

        for (uint32_t level = 1u; level < profile.LevelCount; ++level) {
            const StaticMeshLODLevel& prev = res.Chain.Levels.back();
            const uint32_t prevTris = prev.TriangleCount();
            const float ratio = std::clamp(profile.TargetRatios[level], 0.01f, 1.0f);
            const float maxRelError = std::max(0.0f, profile.MaxRelativeErrors[level]);
            const uint32_t minFloor = std::min(sourceTris, std::max<uint32_t>(1u, profile.MinTriangleCount));
            uint32_t targetTris = static_cast<uint32_t>(std::lround(static_cast<double>(sourceTris) * static_cast<double>(ratio)));
            targetTris = std::clamp(targetTris, minFloor, prevTris);

            if (prevTris <= minFloor) {
                res.Chain.Levels.push_back(CopyRetainedLevel(
                    prev, level, ratio, targetTris, sourceTris, 0.0f, res.Chain.SimplifyScale,
                    StaticMeshLODStopReason::MinTrianglesReached));
                res.Diagnostics.push_back("LOD" + std::to_string(level) + ": MinTrianglesReached (retained " +
                                          std::to_string(prevTris) + " tris)");
                continue;
            }

            // Simplify per material range from LOD0 to preserve exact material slot assignments.
            std::vector<uint32_t> combinedIndices;
            combinedIndices.reserve(totalIndexCount);
            std::vector<StaticMeshMaterialRange> newRanges;
            newRanges.reserve(baseRanges.size());

            float maxLevelRelError = 0.0f;
            bool probeCanReduceFurtherWithLooseError = false;

            const std::vector<StaticMeshMaterialRange> singleRangeStub = { { 0u, 0u, totalIndexCount } };
            const auto& simplifyRanges = profile.PreserveMaterialAssignments ? baseRanges : singleRangeStub;

            for (const auto& range : simplifyRanges) {
                const uint32_t rangeTris = range.IndexCount / 3u;
                const uint32_t proportionalTarget = std::max<uint32_t>(
                    1u,
                    static_cast<uint32_t>(std::lround(
                        static_cast<double>(targetTris) * static_cast<double>(rangeTris) / static_cast<double>(sourceTris))));
                const uint32_t rangeTargetTris = std::min(rangeTris, proportionalTarget);
                const size_t rangeTargetIndices = static_cast<size_t>(rangeTargetTris) * 3u;

                std::vector<uint32_t> simpRange;
                float rangeErr = 0.0f;
                const size_t outCount = RunSimplifyCall(
                    source,
                    source.Indices.data() + range.IndexOffset,
                    range.IndexCount,
                    packedAttrs,
                    lockPtr,
                    rangeTargetIndices,
                    maxRelError,
                    baseOptions,
                    simpRange,
                    rangeErr);

                if (outCount == 0 || (outCount % 3u) != 0) {
                    // Fallback to full source range indices if simplifier emitted zero triangles
                    simpRange.assign(source.Indices.begin() + range.IndexOffset,
                                     source.Indices.begin() + range.IndexOffset + range.IndexCount);
                }

                maxLevelRelError = std::max(maxLevelRelError, rangeErr);

                // If simplification stopped short of this range's target, probe with error=1.0f to distinguish
                // error-bound stopping from topological/seam lock.
                const uint32_t actualRangeTris = static_cast<uint32_t>(simpRange.size() / 3u);
                if (actualRangeTris > rangeTargetTris && maxRelError < 0.999f) {
                    std::vector<uint32_t> probeOut;
                    float probeErr = 0.0f;
                    const size_t probeCount = RunSimplifyCall(
                        source,
                        source.Indices.data() + range.IndexOffset,
                        range.IndexCount,
                        packedAttrs,
                        lockPtr,
                        rangeTargetIndices,
                        1.0f,
                        baseOptions,
                        probeOut,
                        probeErr);
                    if (probeCount > 0 && probeCount < simpRange.size()) {
                        probeCanReduceFurtherWithLooseError = true;
                    }
                }

                StaticMeshMaterialRange newRange;
                newRange.MaterialSlot = range.MaterialSlot;
                newRange.IndexOffset = static_cast<uint32_t>(combinedIndices.size());
                newRange.IndexCount = static_cast<uint32_t>(simpRange.size());
                newRanges.push_back(newRange);
                combinedIndices.insert(combinedIndices.end(), simpRange.begin(), simpRange.end());
            }

            const uint32_t actualTris = static_cast<uint32_t>(combinedIndices.size() / 3u);
            if (actualTris == 0 || actualTris >= prevTris) {
                StaticMeshLODStopReason stopReason = StaticMeshLODStopReason::InsufficientReduction;
                if (probeCanReduceFurtherWithLooseError) {
                    stopReason = StaticMeshLODStopReason::ErrorLimitReached;
                } else if (actualTris > targetTris) {
                    stopReason = StaticMeshLODStopReason::TopologyLocked;
                }
                res.Chain.Levels.push_back(CopyRetainedLevel(
                    prev, level, ratio, targetTris, sourceTris, maxLevelRelError,
                    res.Chain.SimplifyScale, stopReason));
                res.Diagnostics.push_back(
                    "LOD" + std::to_string(level) + ": " + StaticMeshLODStopReasonName(stopReason) +
                    " (retained " + std::to_string(prevTris) + " tris, relErr=" + std::to_string(maxLevelRelError) + ")");
                continue;
            }

            StaticMeshLODLevel built;
            built.LevelIndex = level;
            built.TargetRatio = ratio;
            built.TargetTriangleCount = targetTris;
            built.SourceTriangleCount = sourceTris;
            built.RelativeError = maxLevelRelError;
            built.ObjectSpaceError = maxLevelRelError * res.Chain.SimplifyScale;

            const uint32_t tolTris = std::max<uint32_t>(2u, targetTris / 20u);
            if (actualTris <= targetTris + tolTris) {
                built.StopReason = StaticMeshLODStopReason::TargetReached;
            } else if (probeCanReduceFurtherWithLooseError) {
                built.StopReason = StaticMeshLODStopReason::ErrorLimitReached;
            } else {
                built.StopReason = StaticMeshLODStopReason::TopologyLocked;
            }

            OptimizeAndCompactLevel(
                source, combinedIndices, newRanges, profile.OptimizeVertexCacheAndFetch, built);

            if (!ValidateLevel(built, &valErr)) {
                return fail("LOD" + std::to_string(level) + " validation failed: " + valErr);
            }
            res.Chain.Levels.push_back(std::move(built));
        }

        if (!ValidateChain(res.Chain, &valErr)) {
            return fail("StaticMeshLODChain validation failed: " + valErr);
        }
        res.Success = true;
        return res;
    }

    SHA256Digest StaticMeshLODBuilder::ComputeProfileHash(const StaticMeshLODProfile& profile) {
        auto floatBits = [](float v) -> uint32_t {
            uint32_t bits = 0;
            const float clean = (v == 0.0f) ? 0.0f : v;
            std::memcpy(&bits, &clean, sizeof(bits));
            return bits;
        };
        SHA256Hasher hasher;
        hasher.Update("KITE_STATIC_LOD_PROFILE_V1");
        hasher.UpdateU32(kStaticMeshLODSchemaVersion);
        hasher.UpdateU32(GetMeshOptimizerVersion());
        hasher.UpdateU32(profile.LevelCount);
        hasher.UpdateU32(profile.MinTriangleCount);
        for (uint32_t i = 0; i < kStaticMeshMaxLODLevels; ++i) {
            hasher.UpdateU32(floatBits(profile.TargetRatios[i]));
            hasher.UpdateU32(floatBits(profile.MaxRelativeErrors[i]));
        }
        hasher.UpdateU32(floatBits(profile.NormalAttributeWeight));
        hasher.UpdateU32(floatBits(profile.UVAttributeWeight));
        hasher.UpdateU32(profile.LockOpenBorders ? 1u : 0u);
        hasher.UpdateU32(profile.LockMaterialSeams ? 1u : 0u);
        hasher.UpdateU32(profile.PreserveMaterialAssignments ? 1u : 0u);
        hasher.UpdateU32(profile.OptimizeVertexCacheAndFetch ? 1u : 0u);
        return hasher.Finalize();
    }

    StaticMeshLODChain StaticMeshLODBuilder::BuildLOD0FallbackChain(
        const KiteMeshSource& source,
        const std::vector<StaticMeshMaterialRange>& materialRanges) {
        StaticMeshLODChain chain;
        chain.SchemaVersion = kStaticMeshLODSchemaVersion;
        chain.MeshOptimizerVersion = GetMeshOptimizerVersion();

        if (source.Vertices.empty() || source.Indices.empty() || (source.Indices.size() % 3u) != 0) {
            return chain;
        }
        const uint32_t vertexCount = static_cast<uint32_t>(source.Vertices.size());
        const uint32_t totalIndexCount = static_cast<uint32_t>(source.Indices.size());
        if (!source.Normals.empty() && source.Normals.size() != vertexCount) {
            return chain;
        }
        if (!source.UVs.empty() && source.UVs.size() != vertexCount) {
            return chain;
        }
        for (uint32_t idx : source.Indices) {
            if (idx >= vertexCount) {
                return chain;
            }
        }
        std::vector<StaticMeshMaterialRange> normRanges;
        if (!NormalizeAndValidateRanges(materialRanges, totalIndexCount, normRanges, nullptr)) {
            return chain;
        }

        chain.SimplifyScale = meshopt_simplifyScale(&source.Vertices[0].x, vertexCount, sizeof(glm::vec3));

        StaticMeshLODLevel lod0;
        lod0.LevelIndex = 0;
        lod0.TargetRatio = 1.0f;
        lod0.TargetTriangleCount = totalIndexCount / 3u;
        lod0.SourceTriangleCount = lod0.TargetTriangleCount;
        lod0.RelativeError = 0.0f;
        lod0.ObjectSpaceError = 0.0f;
        lod0.StopReason = StaticMeshLODStopReason::BaseLevel;
        lod0.Positions = source.Vertices;
        lod0.Normals = source.Normals;
        lod0.UVs = source.UVs;
        lod0.Indices = source.Indices;
        lod0.MaterialRanges = std::move(normRanges);
        ComputeBounds(lod0.Positions, lod0.BoundsMin, lod0.BoundsMax,
                      lod0.BoundingSphereCenter, lod0.BoundingSphereRadius);

        if (!ValidateLevel(lod0)) {
            return StaticMeshLODChain{};
        }
        chain.Levels.push_back(std::move(lod0));
        return chain;
    }

    namespace {
        struct LODSectionHeaderV1 {
            char Magic[4] = { 'L', 'O', 'D', 'S' };
            uint32_t SchemaVersion = kStaticMeshLODSchemaVersion;
            uint32_t MeshOptimizerVersion = 0;
            float SimplifyScale = 0.0f;
            uint32_t LevelCount = 0;
            uint32_t Flags = 0;
        };
        static_assert(sizeof(LODSectionHeaderV1) == 24, "LODSectionHeaderV1 must be 24 bytes");

        struct LODLevelRecordV1 {
            uint32_t LevelIndex = 0;
            float TargetRatio = 1.0f;
            uint32_t TargetTriangleCount = 0;
            uint32_t SourceTriangleCount = 0;
            float RelativeError = 0.0f;
            float ObjectSpaceError = 0.0f;
            uint32_t StopReason = 0;
            float BoundsMin[3]{};
            float BoundsMax[3]{};
            float BoundingSphereCenter[3]{};
            float BoundingSphereRadius = 0.0f;
            uint32_t VertexCount = 0;
            uint32_t NormalCount = 0;
            uint32_t UVCount = 0;
            uint32_t IndexCount = 0;
            uint32_t MaterialRangeCount = 0;
        };
        static_assert(sizeof(LODLevelRecordV1) == 88, "LODLevelRecordV1 must be 88 bytes");
    } // namespace

    bool StaticMeshLODBuilder::SerializeLODSection(const StaticMeshLODChain& chain,
                                                   std::vector<uint8_t>& outBytes,
                                                   std::string* outError) {
        outBytes.clear();
        if (!ValidateChain(chain, outError)) {
            return false;
        }

        auto appendBytes = [&](const void* src, size_t byteCount) {
            if (byteCount == 0) return;
            const auto* p = static_cast<const uint8_t*>(src);
            outBytes.insert(outBytes.end(), p, p + byteCount);
        };
        auto appendStruct = [&](const auto& v) {
            appendBytes(&v, sizeof(v));
        };

        LODSectionHeaderV1 hdr{};
        hdr.SchemaVersion = chain.SchemaVersion;
        hdr.MeshOptimizerVersion = chain.MeshOptimizerVersion;
        hdr.SimplifyScale = chain.SimplifyScale;
        hdr.LevelCount = static_cast<uint32_t>(chain.Levels.size());
        hdr.Flags = 0u;
        appendStruct(hdr);

        for (const auto& lvl : chain.Levels) {
            LODLevelRecordV1 rec{};
            rec.LevelIndex = lvl.LevelIndex;
            rec.TargetRatio = lvl.TargetRatio;
            rec.TargetTriangleCount = lvl.TargetTriangleCount;
            rec.SourceTriangleCount = lvl.SourceTriangleCount;
            rec.RelativeError = lvl.RelativeError;
            rec.ObjectSpaceError = lvl.ObjectSpaceError;
            rec.StopReason = static_cast<uint32_t>(lvl.StopReason);
            rec.BoundsMin[0] = lvl.BoundsMin.x; rec.BoundsMin[1] = lvl.BoundsMin.y; rec.BoundsMin[2] = lvl.BoundsMin.z;
            rec.BoundsMax[0] = lvl.BoundsMax.x; rec.BoundsMax[1] = lvl.BoundsMax.y; rec.BoundsMax[2] = lvl.BoundsMax.z;
            rec.BoundingSphereCenter[0] = lvl.BoundingSphereCenter.x;
            rec.BoundingSphereCenter[1] = lvl.BoundingSphereCenter.y;
            rec.BoundingSphereCenter[2] = lvl.BoundingSphereCenter.z;
            rec.BoundingSphereRadius = lvl.BoundingSphereRadius;
            rec.VertexCount = static_cast<uint32_t>(lvl.Positions.size());
            rec.NormalCount = static_cast<uint32_t>(lvl.Normals.size());
            rec.UVCount = static_cast<uint32_t>(lvl.UVs.size());
            rec.IndexCount = static_cast<uint32_t>(lvl.Indices.size());
            rec.MaterialRangeCount = static_cast<uint32_t>(lvl.MaterialRanges.size());
            appendStruct(rec);

            appendBytes(lvl.Positions.data(), lvl.Positions.size() * sizeof(glm::vec3));
            appendBytes(lvl.Normals.data(), lvl.Normals.size() * sizeof(glm::vec3));
            appendBytes(lvl.UVs.data(), lvl.UVs.size() * sizeof(glm::vec2));
            appendBytes(lvl.Indices.data(), lvl.Indices.size() * sizeof(uint32_t));
            appendBytes(lvl.MaterialRanges.data(), lvl.MaterialRanges.size() * sizeof(StaticMeshMaterialRange));
        }

        return true;
    }

    bool StaticMeshLODBuilder::DeserializeLODSection(std::span<const uint8_t> bytes,
                                                     StaticMeshLODChain& outChain,
                                                     std::string* outError) {
        outChain = {};
        auto fail = [&](std::string msg) {
            outChain = {};
            if (outError) *outError = std::move(msg);
            return false;
        };

        const uint8_t* ptr = bytes.data();
        size_t remaining = bytes.size();

        auto readBytes = [&](void* dst, size_t n) -> bool {
            if (n > remaining) return false;
            if (n > 0) std::memcpy(dst, ptr, n);
            ptr += n;
            remaining -= n;
            return true;
        };

        LODSectionHeaderV1 hdr{};
        if (!readBytes(&hdr, sizeof(hdr))) {
            return fail("LODS section smaller than 24-byte header");
        }
        if (std::memcmp(hdr.Magic, "LODS", 4) != 0) {
            return fail("LODS section magic mismatch");
        }
        if (hdr.SchemaVersion != kStaticMeshLODSchemaVersion) {
            return fail("LODS section schema version mismatch");
        }
        if (hdr.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("LODS section meshoptimizer version mismatch");
        }
        if (!std::isfinite(hdr.SimplifyScale) || hdr.SimplifyScale < 0.0f) {
            return fail("LODS section SimplifyScale invalid");
        }
        if (hdr.LevelCount == 0 || hdr.LevelCount > kStaticMeshMaxLODLevels) {
            return fail("LODS section level count out of range");
        }
        if (hdr.Flags != 0u) {
            return fail("LODS section unsupported flags");
        }

        outChain.SchemaVersion = hdr.SchemaVersion;
        outChain.MeshOptimizerVersion = hdr.MeshOptimizerVersion;
        outChain.SimplifyScale = hdr.SimplifyScale;
        outChain.Levels.reserve(hdr.LevelCount);

        for (uint32_t i = 0; i < hdr.LevelCount; ++i) {
            LODLevelRecordV1 rec{};
            if (!readBytes(&rec, sizeof(rec))) {
                return fail("LODS section truncated level header");
            }
            if (rec.LevelIndex != i || rec.StopReason > static_cast<uint32_t>(StaticMeshLODStopReason::DegenerateInput)) {
                return fail("LODS level index or stop reason invalid");
            }
            if (rec.VertexCount == 0 || rec.IndexCount == 0 || (rec.IndexCount % 3u) != 0 ||
                rec.MaterialRangeCount == 0 ||
                (rec.NormalCount != 0 && rec.NormalCount != rec.VertexCount) ||
                (rec.UVCount != 0 && rec.UVCount != rec.VertexCount)) {
                return fail("LODS level array counts invalid");
            }

            auto checkedMul = [](uint32_t count, size_t elemSize, size_t& outBytes) -> bool {
                if (static_cast<uint64_t>(count) > std::numeric_limits<size_t>::max() / elemSize) return false;
                outBytes = static_cast<size_t>(count) * elemSize;
                return true;
            };
            size_t posBytes = 0, normBytes = 0, uvBytes = 0, idxBytes = 0, rangeBytes = 0;
            if (!checkedMul(rec.VertexCount, sizeof(glm::vec3), posBytes) ||
                !checkedMul(rec.NormalCount, sizeof(glm::vec3), normBytes) ||
                !checkedMul(rec.UVCount, sizeof(glm::vec2), uvBytes) ||
                !checkedMul(rec.IndexCount, sizeof(uint32_t), idxBytes) ||
                !checkedMul(rec.MaterialRangeCount, sizeof(StaticMeshMaterialRange), rangeBytes)) {
                return fail("LODS level array byte size overflow");
            }
            if (posBytes > remaining ||
                normBytes > remaining - posBytes ||
                uvBytes > remaining - posBytes - normBytes ||
                idxBytes > remaining - posBytes - normBytes - uvBytes ||
                rangeBytes > remaining - posBytes - normBytes - uvBytes - idxBytes) {
                return fail("LODS level payload truncated or out of bounds");
            }

            StaticMeshLODLevel lvl;
            lvl.LevelIndex = rec.LevelIndex;
            lvl.TargetRatio = rec.TargetRatio;
            lvl.TargetTriangleCount = rec.TargetTriangleCount;
            lvl.SourceTriangleCount = rec.SourceTriangleCount;
            lvl.RelativeError = rec.RelativeError;
            lvl.ObjectSpaceError = rec.ObjectSpaceError;
            lvl.StopReason = static_cast<StaticMeshLODStopReason>(rec.StopReason);
            lvl.BoundsMin = glm::vec3(rec.BoundsMin[0], rec.BoundsMin[1], rec.BoundsMin[2]);
            lvl.BoundsMax = glm::vec3(rec.BoundsMax[0], rec.BoundsMax[1], rec.BoundsMax[2]);
            lvl.BoundingSphereCenter = glm::vec3(rec.BoundingSphereCenter[0], rec.BoundingSphereCenter[1], rec.BoundingSphereCenter[2]);
            lvl.BoundingSphereRadius = rec.BoundingSphereRadius;

            lvl.Positions.resize(rec.VertexCount);
            lvl.Normals.resize(rec.NormalCount);
            lvl.UVs.resize(rec.UVCount);
            lvl.Indices.resize(rec.IndexCount);
            lvl.MaterialRanges.resize(rec.MaterialRangeCount);

            if (!readBytes(lvl.Positions.data(), posBytes) ||
                !readBytes(lvl.Normals.data(), normBytes) ||
                !readBytes(lvl.UVs.data(), uvBytes) ||
                !readBytes(lvl.Indices.data(), idxBytes) ||
                !readBytes(lvl.MaterialRanges.data(), rangeBytes)) {
                return fail("LODS level payload read failure");
            }

            outChain.Levels.push_back(std::move(lvl));
        }

        if (remaining != 0) {
            return fail("LODS section has trailing unconsumed bytes");
        }
        return ValidateChain(outChain, outError);
    }

    bool StaticMeshLODBuilder::MakeLODSectionInput(const StaticMeshLODChain& chain,
                                                   SectionedBinaryWriter::SectionInput& outSection,
                                                   std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, "LODS", 4);
        outSection.SchemaVersion = kStaticMeshLODSchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        return SerializeLODSection(chain, outSection.Data, outError);
    }

} // namespace Kite
