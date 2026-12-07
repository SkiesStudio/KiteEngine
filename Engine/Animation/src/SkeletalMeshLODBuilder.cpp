#include <Kite/SkeletalMeshLOD.hpp>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <type_traits>
#include <unordered_set>

namespace Kite {

    namespace {

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsFiniteVec4(const glm::vec4& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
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

        bool NormalizeAndValidateSubmeshes(std::span<const SkeletalSubmesh> inputSubmeshes,
                                           uint32_t totalIndexCount,
                                           size_t materialSlotCount,
                                           std::vector<SkeletalSubmesh>& outSubmeshes,
                                           std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            outSubmeshes.clear();
            if (totalIndexCount == 0 || (totalIndexCount % 3u) != 0) {
                return fail("Total index count must be a non-zero multiple of 3");
            }
            const size_t effectiveSlotCount = std::max<size_t>(1u, materialSlotCount);
            if (inputSubmeshes.empty()) {
                outSubmeshes.push_back({ 0u, totalIndexCount, 0u });
                return true;
            }
            outSubmeshes.assign(inputSubmeshes.begin(), inputSubmeshes.end());
            std::sort(outSubmeshes.begin(), outSubmeshes.end(), [](const SkeletalSubmesh& a, const SkeletalSubmesh& b) {
                return std::tie(a.FirstIndex, a.MaterialSlot) < std::tie(b.FirstIndex, b.MaterialSlot);
            });
            uint32_t cursor = 0;
            for (const auto& s : outSubmeshes) {
                if (s.IndexCount == 0 || (s.FirstIndex % 3u) != 0 || (s.IndexCount % 3u) != 0) {
                    return fail("Skeletal submesh FirstIndex and IndexCount must be positive multiples of 3");
                }
                if (s.FirstIndex != cursor || s.IndexCount > totalIndexCount - s.FirstIndex) {
                    return fail("Skeletal submeshes must contiguously partition all indices without gaps or overlap");
                }
                if (static_cast<size_t>(s.MaterialSlot) >= effectiveSlotCount) {
                    return fail("Skeletal submesh MaterialSlot exceeds available material slot count");
                }
                cursor += s.IndexCount;
            }
            if (cursor != totalIndexCount) {
                return fail("Skeletal submeshes do not cover the complete index buffer");
            }
            return true;
        }

        void BuildVertexLocks(std::span<const SkeletalVertex> vertices,
                              std::span<const uint32_t> indices,
                              std::span<const SkeletalSubmesh> submeshes,
                              std::span<const uint8_t> callerLocks,
                              bool lockMaterialSeams,
                              std::vector<unsigned char>& outLocks) {
            const size_t vertexCount = vertices.size();
            outLocks.assign(vertexCount, 0u);
            for (size_t i = 0; i < vertexCount && i < callerLocks.size(); ++i) {
                if (callerLocks[i] != 0) {
                    outLocks[i] |= meshopt_SimplifyVertex_Lock;
                }
            }

            if (!lockMaterialSeams || submeshes.size() <= 1u) {
                return;
            }

            struct PosMaterialInfo {
                uint32_t FirstSlot = UINT32_MAX;
                bool SharedSeam = false;
            };
            std::map<QuantizedPosKey, PosMaterialInfo> posToMat;
            for (const auto& sub : submeshes) {
                const uint32_t end = sub.FirstIndex + sub.IndexCount;
                for (uint32_t idxPos = sub.FirstIndex; idxPos < end; ++idxPos) {
                    const uint32_t v = indices[idxPos];
                    const QuantizedPosKey key = MakePosKey(vertices[v].Position);
                    auto [it, inserted] = posToMat.emplace(key, PosMaterialInfo{ sub.MaterialSlot, false });
                    if (!inserted && it->second.FirstSlot != sub.MaterialSlot) {
                        it->second.SharedSeam = true;
                    }
                }
            }
            for (size_t v = 0; v < vertexCount; ++v) {
                const auto it = posToMat.find(MakePosKey(vertices[v].Position));
                if (it != posToMat.end() && it->second.SharedSeam) {
                    outLocks[v] |= meshopt_SimplifyVertex_Lock;
                }
            }
        }

        glm::vec4 EmbedJointIndex4D(uint32_t jointIndex) {
            const double j = static_cast<double>(jointIndex + 1u);
            const double a = j * 1.6180339887498948;
            const double b = j * 2.4142135623730950;
            const double c = j * 3.3027756377319946;
            const double d = j * 4.2360679774997897;
            glm::vec4 v(
                static_cast<float>(std::sin(a)),
                static_cast<float>(std::cos(b)),
                static_cast<float>(std::sin(c)),
                static_cast<float>(std::cos(d)));
            const float len = glm::length(v);
            return (len > 1e-6f) ? (v / len) : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        }

        struct PackedSkeletalAttributes {
            std::vector<float> Values;
            std::vector<float> Weights;
            size_t AttributeCount = 0;
            size_t FloatStride = 0;
        };

        PackedSkeletalAttributes PackSkeletalAttributes(std::span<const SkeletalVertex> vertices,
                                                        const SkeletalMeshLODProfile& profile) {
            PackedSkeletalAttributes packed;
            const size_t vCount = vertices.size();
            const bool useNormals = profile.NormalAttributeWeight > 0.0f;
            const bool useUVs = profile.UVAttributeWeight > 0.0f;
            const bool useSkin = profile.SkinWeightAttributeWeight > 0.0f;
            if (!useNormals && !useUVs && !useSkin) {
                return packed;
            }

            if (useNormals) {
                packed.AttributeCount += 3u;
                packed.Weights.push_back(profile.NormalAttributeWeight);
                packed.Weights.push_back(profile.NormalAttributeWeight);
                packed.Weights.push_back(profile.NormalAttributeWeight);
            }
            if (useUVs) {
                packed.AttributeCount += 2u;
                packed.Weights.push_back(profile.UVAttributeWeight);
                packed.Weights.push_back(profile.UVAttributeWeight);
            }
            if (useSkin) {
                packed.AttributeCount += 4u;
                packed.Weights.push_back(profile.SkinWeightAttributeWeight);
                packed.Weights.push_back(profile.SkinWeightAttributeWeight);
                packed.Weights.push_back(profile.SkinWeightAttributeWeight);
                packed.Weights.push_back(profile.SkinWeightAttributeWeight);
            }

            packed.FloatStride = packed.AttributeCount;
            packed.Values.resize(vCount * packed.FloatStride, 0.0f);

            for (size_t v = 0; v < vCount; ++v) {
                const auto& sv = vertices[v];
                float* dst = packed.Values.data() + v * packed.FloatStride;
                size_t cursor = 0;
                if (useNormals) {
                    const glm::vec3 rawN = sv.GetNormal();
                    const float len = glm::length(rawN);
                    const glm::vec3 n = (len > 1e-6f) ? (rawN / len) : glm::vec3(0.0f, 1.0f, 0.0f);
                    dst[cursor++] = n.x;
                    dst[cursor++] = n.y;
                    dst[cursor++] = n.z;
                }
                if (useUVs) {
                    const glm::vec2 uv = sv.GetTexCoord();
                    dst[cursor++] = uv.x;
                    dst[cursor++] = uv.y;
                }
                if (useSkin) {
                    glm::vec4 skinSig(0.0f);
                    for (int k = 0; k < 4; ++k) {
                        if (sv.JointWeights[k] > 0u) {
                            skinSig += EmbedJointIndex4D(sv.JointIndices[k]) * (static_cast<float>(sv.JointWeights[k]) / 255.0f);
                        }
                    }
                    const float sigLen = glm::length(skinSig);
                    if (sigLen > 1e-6f) {
                        skinSig /= sigLen;
                    }
                    dst[cursor++] = skinSig.x;
                    dst[cursor++] = skinSig.y;
                    dst[cursor++] = skinSig.z;
                    dst[cursor++] = skinSig.w;
                }
            }
            return packed;
        }

        size_t RunSimplifyCall(std::span<const SkeletalVertex> vertices,
                               const uint32_t* srcIndices,
                               size_t srcIndexCount,
                               const PackedSkeletalAttributes& attrs,
                               const unsigned char* vertexLock,
                               size_t targetIndexCount,
                               float targetError,
                               unsigned int options,
                               std::vector<uint32_t>& outIndices,
                               float& outRelativeError) {
            outIndices.resize(srcIndexCount);
            float relError = 0.0f;
            size_t resultCount = 0;
            const float* posPtr = &vertices[0].Position.x;
            const size_t vertexCount = vertices.size();
            constexpr size_t kVertexStride = sizeof(SkeletalVertex);

            if (attrs.AttributeCount > 0) {
                resultCount = meshopt_simplifyWithAttributes(
                    outIndices.data(),
                    srcIndices,
                    srcIndexCount,
                    posPtr,
                    vertexCount,
                    kVertexStride,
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
                    posPtr,
                    vertexCount,
                    kVertexStride,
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
                    posPtr,
                    vertexCount,
                    kVertexStride,
                    targetIndexCount,
                    targetError,
                    options,
                    &relError);
            }
            outIndices.resize(resultCount);
            outRelativeError = relError;
            return resultCount;
        }

        void OptimizeAndCompactLevel(std::span<const SkeletalVertex> sourceVertices,
                                     const Skeleton* skeleton,
                                     const std::vector<uint32_t>& rawIndices,
                                     const std::vector<SkeletalSubmesh>& rawSubmeshes,
                                     bool optimizeOrder,
                                     SkeletalMeshLODLevel& outLevel) {
            const size_t srcVertexCount = sourceVertices.size();
            const size_t totalIndices = rawIndices.size();

            outLevel.Indices = rawIndices;
            outLevel.Submeshes = rawSubmeshes;

            if (optimizeOrder && totalIndices > 0) {
                for (const auto& sub : outLevel.Submeshes) {
                    if (sub.IndexCount == 0) continue;
                    std::vector<uint32_t> tmp(
                        outLevel.Indices.begin() + sub.FirstIndex,
                        outLevel.Indices.begin() + sub.FirstIndex + sub.IndexCount);
                    meshopt_optimizeVertexCache(tmp.data(), tmp.data(), sub.IndexCount, srcVertexCount);
                    meshopt_optimizeOverdraw(tmp.data(), tmp.data(), sub.IndexCount,
                                             &sourceVertices[0].Position.x, srcVertexCount, sizeof(SkeletalVertex), 1.05f);
                    std::copy(tmp.begin(), tmp.end(), outLevel.Indices.begin() + sub.FirstIndex);
                }
            }

            std::vector<unsigned int> remap(srcVertexCount, ~0u);
            const size_t uniqueVerts = meshopt_optimizeVertexFetchRemap(
                remap.data(), outLevel.Indices.data(), totalIndices, srcVertexCount);

            outLevel.Vertices.resize(uniqueVerts);
            meshopt_remapVertexBuffer(
                outLevel.Vertices.data(), sourceVertices.data(), srcVertexCount, sizeof(SkeletalVertex), remap.data());

            meshopt_remapIndexBuffer(
                outLevel.Indices.data(), outLevel.Indices.data(), totalIndices, remap.data());

            outLevel.MaxReferencedJoint = SkeletalMeshLODBuilder::ComputeMaxReferencedJoint(outLevel.Vertices);
            if (skeleton && skeleton->GetBoneCount() > 0) {
                SkeletalMeshData::ComputeJointInfluenceBounds(*skeleton, outLevel.Vertices, outLevel.JointBounds);
            } else {
                outLevel.JointBounds.clear();
            }

            SkeletalMeshLODBuilder::ComputeBounds(
                outLevel.Vertices,
                outLevel.BoundsMin,
                outLevel.BoundsMax,
                outLevel.BoundingSphereCenter,
                outLevel.BoundingSphereRadius);
        }

        SkeletalMeshLODLevel CopyRetainedLevel(const SkeletalMeshLODLevel& prior,
                                               uint32_t levelIndex,
                                               float targetRatio,
                                               uint32_t targetTris,
                                               uint32_t sourceTris,
                                               float relativeError,
                                               float simplifyScale,
                                               SkeletalMeshLODStopReason reason) {
            SkeletalMeshLODLevel lvl = prior;
            lvl.LevelIndex = levelIndex;
            lvl.TargetRatio = targetRatio;
            lvl.TargetTriangleCount = targetTris;
            lvl.SourceTriangleCount = sourceTris;
            lvl.RelativeError = std::max(prior.RelativeError, relativeError);
            lvl.ObjectSpaceError = lvl.RelativeError * simplifyScale;
            lvl.StopReason = reason;
            return lvl;
        }

        struct CompactPrefixPlanCandidate {
            bool Enabled = false;
            uint32_t ActiveBoneCount = 0;
            uint64_t LayoutHash = 0;
            BoneLODPlan Plan;
            std::vector<SkeletalVertex> RemappedVertices;
            std::string Diagnostic;
        };

        CompactPrefixPlanCandidate TryBuildCompactPrefixCandidate(const Skeleton* skeleton,
                                                                  uint32_t requestedActiveBones,
                                                                  std::span<const uint32_t> requiredBones,
                                                                  std::span<const SkeletalVertex> srcVertices,
                                                                  uint32_t levelIndex) {
            CompactPrefixPlanCandidate out;
            if (!skeleton || skeleton->GetBoneCount() == 0 || requestedActiveBones == 0 ||
                requestedActiveBones >= skeleton->GetBoneCount()) {
                return out;
            }

            if (!skeleton->BuildPrefixBoneLODPlan(requestedActiveBones, requiredBones, out.Plan)) {
                out.Diagnostic = "LOD" + std::to_string(levelIndex) +
                    ": BuildPrefixBoneLODPlan failed for ActiveBoneCount=" + std::to_string(requestedActiveBones);
                return out;
            }

            if (!SkeletalMeshLODBuilder::IsContiguousPrefixPlan(out.Plan)) {
                out.Diagnostic = "LOD" + std::to_string(levelIndex) +
                    ": BoneLODPlan required bones made retained mask non-contiguous (" +
                    std::to_string(out.Plan.RetainedBoneCount) + " retained); keeping full skeleton indices";
                return out;
            }

            std::string remapErr;
            if (!SkeletalMeshLODBuilder::RemapVerticesToPrefixBoneLODPlan(
                    *skeleton, out.Plan, srcVertices, out.RemappedVertices, &remapErr)) {
                out.Diagnostic = "LOD" + std::to_string(levelIndex) + ": " + remapErr + "; keeping full skeleton indices";
                out.RemappedVertices.clear();
                return out;
            }

            out.Enabled = true;
            out.ActiveBoneCount = static_cast<uint32_t>(out.Plan.RetainedBoneCount);
            out.LayoutHash = out.Plan.LayoutHash;
            return out;
        }

        struct SkeletalLODSectionHeaderV1 {
            char Magic[4] = { 'L', 'O', 'D', 'S' };
            uint32_t SchemaVersion = kSkeletalMeshLODSchemaVersion;
            uint32_t MeshOptimizerVersion = 0;
            uint32_t DeformationSupport = 0;
            float SimplifyScale = 0.0f;
            uint32_t LevelCount = 0;
            uint32_t Flags = 0;
        };
        static_assert(sizeof(SkeletalLODSectionHeaderV1) == 28, "SkeletalLODSectionHeaderV1 must be 28 bytes");

        struct SkeletalLODLevelRecordV1 {
            uint32_t LevelIndex = 0;
            float TargetRatio = 1.0f;
            uint32_t TargetTriangleCount = 0;
            uint32_t SourceTriangleCount = 0;
            float RelativeError = 0.0f;
            float ObjectSpaceError = 0.0f;
            uint32_t StopReason = 0;
            uint32_t CompactPrefixPalette = 0;
            uint32_t ActiveBoneCount = 0;
            uint32_t MaxReferencedJoint = 0;
            uint64_t BoneLODLayoutHash = 0;
            float BoundsMin[3]{};
            float BoundsMax[3]{};
            float BoundingSphereCenter[3]{};
            float BoundingSphereRadius = 0.0f;
            uint32_t VertexCount = 0;
            uint32_t IndexCount = 0;
            uint32_t SubmeshCount = 0;
            uint32_t JointBoundCount = 0;
        };
        static_assert(sizeof(SkeletalLODLevelRecordV1) == 104, "SkeletalLODLevelRecordV1 must be 104 bytes");

        struct PackedJointBoundV1 {
            uint32_t Valid = 0;
            float Min[3]{};
            float Max[3]{};
        };
        static_assert(sizeof(PackedJointBoundV1) == 28, "PackedJointBoundV1 must be 28 bytes");

    } // namespace

    uint32_t SkeletalMeshLODBuilder::GetMeshOptimizerVersion() {
        return MESHOPTIMIZER_VERSION;
    }

    const char* SkeletalMeshLODBuilder::GetMeshOptimizerPinTag() {
        return "v1.3";
    }

    const char* SkeletalMeshLODStopReasonName(SkeletalMeshLODStopReason reason) {
        switch (reason) {
            case SkeletalMeshLODStopReason::BaseLevel:              return "BaseLevel";
            case SkeletalMeshLODStopReason::TargetReached:          return "TargetReached";
            case SkeletalMeshLODStopReason::ErrorLimitReached:      return "ErrorLimitReached";
            case SkeletalMeshLODStopReason::TopologyLocked:         return "TopologyLocked";
            case SkeletalMeshLODStopReason::MinTrianglesReached:    return "MinTrianglesReached";
            case SkeletalMeshLODStopReason::InsufficientReduction:  return "InsufficientReduction";
            case SkeletalMeshLODStopReason::UnsupportedDeformation: return "UnsupportedDeformation";
            case SkeletalMeshLODStopReason::DegenerateInput:        return "DegenerateInput";
            default:                                                return "Unknown";
        }
    }

    const char* SkeletalDeformationSupportName(SkeletalDeformationSupport support) {
        switch (support) {
            case SkeletalDeformationSupport::RigidOrLinearBlendSkinning: return "RigidOrLinearBlendSkinning";
            case SkeletalDeformationSupport::UnsupportedMorphTargets:    return "UnsupportedMorphTargets";
            case SkeletalDeformationSupport::UnsupportedCustomDeformer:  return "UnsupportedCustomDeformer";
            case SkeletalDeformationSupport::MorphTargets:               return "MorphTargets";
            default:                                                     return "Unknown";
        }
    }

    std::array<uint32_t, kSkeletalMeshMaxLODLevels> SkeletalMeshLODBuilder::ComputeDefaultActiveBoneTargets(
        size_t skeletonBoneCount) {
        std::array<uint32_t, kSkeletalMeshMaxLODLevels> targets = { 0u, 0u, 0u, 0u };
        if (skeletonBoneCount < 4u) {
            return targets;
        }
        auto clampTarget = [&](uint32_t candidate) -> uint32_t {
            const uint32_t bounded = std::max<uint32_t>(2u, candidate);
            return (bounded < skeletonBoneCount) ? bounded : 0u;
        };
        targets[1] = clampTarget(static_cast<uint32_t>((skeletonBoneCount * 3u) / 4u));
        targets[2] = clampTarget(static_cast<uint32_t>(skeletonBoneCount / 2u));
        targets[3] = clampTarget(static_cast<uint32_t>(skeletonBoneCount / 3u));
        return targets;
    }

    void SkeletalMeshLODBuilder::ComputeBounds(std::span<const SkeletalVertex> vertices,
                                               glm::vec3& outMin,
                                               glm::vec3& outMax,
                                               glm::vec3& outSphereCenter,
                                               float& outSphereRadius) {
        if (vertices.empty()) {
            outMin = outMax = outSphereCenter = glm::vec3(0.0f);
            outSphereRadius = 0.0f;
            return;
        }
        glm::vec3 bMin(std::numeric_limits<float>::max());
        glm::vec3 bMax(std::numeric_limits<float>::lowest());
        for (const auto& v : vertices) {
            bMin = glm::min(bMin, v.Position);
            bMax = glm::max(bMax, v.Position);
        }
        outMin = bMin;
        outMax = bMax;
        outSphereCenter = 0.5f * (bMin + bMax);
        float maxDistSq = 0.0f;
        for (const auto& v : vertices) {
            const glm::vec3 d = v.Position - outSphereCenter;
            maxDistSq = std::max(maxDistSq, glm::dot(d, d));
        }
        outSphereRadius = std::sqrt(maxDistSq);
    }

    uint32_t SkeletalMeshLODBuilder::ComputeMaxReferencedJoint(std::span<const SkeletalVertex> vertices) {
        uint32_t maxJoint = 0u;
        for (const auto& v : vertices) {
            for (int lane = 0; lane < 4; ++lane) {
                if (v.JointWeights[lane] > 0u) {
                    maxJoint = std::max(maxJoint, static_cast<uint32_t>(v.JointIndices[lane]));
                }
            }
        }
        return maxJoint;
    }

    bool SkeletalMeshLODBuilder::IsContiguousPrefixPlan(const BoneLODPlan& plan) {
        if (plan.TotalBoneCount == 0 || plan.RetainedBoneCount == 0 ||
            !plan.IsValidFor(plan.TotalBoneCount) ||
            plan.RetainedBoneCount > plan.TotalBoneCount) {
            return false;
        }
        for (size_t i = 0; i < plan.RetainedBoneCount; ++i) {
            if (plan.RetainedMask[i] == 0u) return false;
        }
        for (size_t i = plan.RetainedBoneCount; i < plan.TotalBoneCount; ++i) {
            if (plan.RetainedMask[i] != 0u) return false;
        }
        return true;
    }

    bool SkeletalMeshLODBuilder::RemapVerticesToPrefixBoneLODPlan(const Skeleton& skeleton,
                                                                  const BoneLODPlan& plan,
                                                                  std::span<const SkeletalVertex> srcVertices,
                                                                  std::vector<SkeletalVertex>& outVertices,
                                                                  std::string* outDiagnostic) {
        auto fail = [&](std::string msg) {
            outVertices.clear();
            if (outDiagnostic) *outDiagnostic = std::move(msg);
            return false;
        };

        const size_t totalBones = skeleton.GetBoneCount();
        if (totalBones == 0 || !skeleton.IsValid()) {
            return fail("RemapVerticesToPrefixBoneLODPlan requires a valid non-empty Skeleton");
        }
        if (!plan.IsValidFor(totalBones) || !IsContiguousPrefixPlan(plan)) {
            return fail("BoneLODPlan is invalid or does not form a contiguous prefix palette");
        }
        if (srcVertices.empty()) {
            return fail("RemapVerticesToPrefixBoneLODPlan requires non-empty vertices");
        }

        const uint32_t prefixCount = static_cast<uint32_t>(plan.RetainedBoneCount);
        const int rootBoneIndex = (skeleton.GetRootBoneIndex() >= 0 &&
                                   skeleton.GetRootBoneIndex() < static_cast<int>(prefixCount))
            ? skeleton.GetRootBoneIndex()
            : 0;

        outVertices.assign(srcVertices.begin(), srcVertices.end());
        for (auto& v : outVertices) {
            struct LanePair {
                uint32_t Joint = 0;
                float Weight = 0.0f;
            };
            std::array<LanePair, 4> merged{};
            size_t activeSlots = 0;

            for (int lane = 0; lane < 4; ++lane) {
                const float w = static_cast<float>(v.JointWeights[lane]) / 255.0f;
                const uint32_t rawId = v.JointIndices[lane];
                if (!std::isfinite(w) || w <= 0.0f) continue;
                if (rawId >= totalBones) {
                    return fail("Vertex references out-of-range joint index during LOD remap");
                }

                uint32_t targetId = rawId;
                if (rawId >= prefixCount) {
                    const int32_t anc = plan.NearestRetainedAncestor[rawId];
                    if (anc < 0 || static_cast<uint32_t>(anc) >= prefixCount) {
                        return fail("Pruned joint " + std::to_string(rawId) +
                                    " lacks a valid retained prefix ancestor");
                    }
                    if (plan.DirectAncestorSkinning[rawId] == 0u) {
                        return fail("Pruned joint " + std::to_string(rawId) +
                                    " has non-direct ancestor bind transform; unsafe to remap vertex indices directly");
                    }
                    targetId = static_cast<uint32_t>(anc);
                }

                bool found = false;
                for (size_t s = 0; s < activeSlots; ++s) {
                    if (merged[s].Joint == targetId) {
                        merged[s].Weight += w;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    merged[activeSlots++] = { targetId, w };
                }
            }

            std::sort(merged.begin(), merged.begin() + activeSlots, [](const LanePair& a, const LanePair& b) {
                if (a.Weight != b.Weight) return a.Weight > b.Weight;
                return a.Joint < b.Joint;
            });

            glm::uvec4 packedIndices(0u);
            glm::vec4 packedWeights(0.0f);
            for (size_t s = 0; s < activeSlots; ++s) {
                packedIndices[static_cast<int>(s)] = merged[s].Joint;
                packedWeights[static_cast<int>(s)] = merged[s].Weight;
            }
            v.SetJointIndices(packedIndices);
            v.SetJointWeights(packedWeights);
            v.NormalizeWeights(rootBoneIndex);
        }

        return true;
    }

    bool SkeletalMeshLODBuilder::ValidateLevel(const SkeletalMeshLODLevel& level,
                                               const Skeleton* skeleton,
                                               size_t materialSlotCount,
                                               std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };

        if (level.Vertices.empty() || level.Indices.empty() || (level.Indices.size() % 3u) != 0) {
            return fail("Skeletal LOD level has empty vertices/indices or non-triangle index count");
        }
        if (skeleton && (!skeleton->IsValid() || skeleton->GetBoneCount() == 0 ||
                         skeleton->GetBoneCount() > Skeleton::MaxSupportedJoints)) {
            return fail("Skeletal LOD validation encountered invalid skeleton");
        }
        if (!std::isfinite(level.RelativeError) || !std::isfinite(level.ObjectSpaceError) ||
            !std::isfinite(level.BoundingSphereRadius) || !IsFiniteVec3(level.BoundsMin) ||
            !IsFiniteVec3(level.BoundsMax) || !IsFiniteVec3(level.BoundingSphereCenter)) {
            return fail("Skeletal LOD level contains non-finite bounds or error metadata");
        }

        const size_t skelBoneCount = skeleton ? skeleton->GetBoneCount() : Skeleton::MaxSupportedJoints;
        if (level.CompactPrefixPalette) {
            if (level.ActiveBoneCount == 0 || level.ActiveBoneCount > skelBoneCount) {
                return fail("CompactPrefixPalette skeletal LOD level has invalid ActiveBoneCount");
            }
            if (skeleton != nullptr) {
                BoneLODPlan checkPlan;
                if (!skeleton->BuildPrefixBoneLODPlan(level.ActiveBoneCount, {}, checkPlan) ||
                    !IsContiguousPrefixPlan(checkPlan) ||
                    checkPlan.RetainedBoneCount != level.ActiveBoneCount ||
                    checkPlan.LayoutHash != level.BoneLODLayoutHash) {
                    return fail("CompactPrefixPalette skeletal LOD BoneLODLayoutHash mismatches skeleton prefix plan");
                }
            }
        } else if (skeleton && level.ActiveBoneCount != 0 && level.ActiveBoneCount != skelBoneCount) {
            return fail("Non-compact skeletal LOD level has unexpected ActiveBoneCount");
        }

        const size_t jointLimit = level.CompactPrefixPalette
            ? static_cast<size_t>(level.ActiveBoneCount)
            : skelBoneCount;

        uint32_t observedMaxJoint = 0u;
        for (const auto& v : level.Vertices) {
            if (v.TangentOct[1] == 0) {
                return fail("Skeletal LOD level has invalid packed tangent handedness");
            }
            const glm::vec3 normal = v.GetNormal();
            const glm::vec4 tangent = v.GetTangent();
            const glm::vec2 uv = v.GetTexCoord();
            const glm::vec4 color = v.GetColor();
            if (!IsFiniteVec3(v.Position) || !IsFiniteVec3(normal) ||
                !IsFiniteVec4(tangent) || !IsFiniteVec2(uv) || !IsFiniteVec4(color)) {
                return fail("Skeletal LOD level contains non-finite vertex attributes");
            }
            if (glm::length(normal) < 1e-6f || glm::length(glm::vec3(tangent)) < 1e-6f) {
                return fail("Skeletal LOD level contains degenerate normal or tangent");
            }
            if (std::abs(std::abs(tangent.w) - 1.0f) > 1e-3f) {
                return fail("Skeletal LOD level tangent handedness must be +/-1");
            }
            if (v.Position.x < level.BoundsMin.x - 1e-4f || v.Position.y < level.BoundsMin.y - 1e-4f ||
                v.Position.z < level.BoundsMin.z - 1e-4f ||
                v.Position.x > level.BoundsMax.x + 1e-4f || v.Position.y > level.BoundsMax.y + 1e-4f ||
                v.Position.z > level.BoundsMax.z + 1e-4f) {
                return fail("Skeletal LOD level vertex lies outside recorded AABB bounds");
            }

            uint32_t weightSum = 0u;
            for (int lane = 0; lane < 4; ++lane) {
                const uint32_t id = v.JointIndices[lane];
                const uint8_t w = v.JointWeights[lane];
                if (w == 0u && id != 0u) {
                    return fail("Skeletal LOD zero-weight joint lane must use index 0");
                }
                if (w > 0u) {
                    if (static_cast<size_t>(id) >= jointLimit) {
                        return fail("Skeletal LOD vertex joint index exceeds palette limit");
                    }
                    observedMaxJoint = std::max(observedMaxJoint, id);
                    for (int prev = 0; prev < lane; ++prev) {
                        if (v.JointWeights[prev] > 0u && v.JointIndices[prev] == id) {
                            return fail("Skeletal LOD vertex has duplicate joint influence");
                        }
                    }
                }
                weightSum += w;
            }
            if (weightSum != 255u) {
                return fail("Skeletal LOD vertex skin weights do not sum to 255");
            }
        }

        if (level.MaxReferencedJoint < observedMaxJoint) {
            return fail("Skeletal LOD MaxReferencedJoint is smaller than actual vertex joint indices");
        }

        const uint32_t vCount = static_cast<uint32_t>(level.Vertices.size());
        for (uint32_t idx : level.Indices) {
            if (idx >= vCount) {
                return fail("Skeletal LOD index exceeds vertex count");
            }
        }

        std::vector<SkeletalSubmesh> dummySubs;
        if (!NormalizeAndValidateSubmeshes(
                level.Submeshes, static_cast<uint32_t>(level.Indices.size()), materialSlotCount, dummySubs, outError)) {
            return false;
        }

        if (skeleton && !level.JointBounds.empty() && level.JointBounds.size() != skeleton->GetBoneCount()) {
            return fail("Skeletal LOD JointBounds count mismatches skeleton bone count");
        }
        for (const auto& jb : level.JointBounds) {
            if (!jb.Valid) continue;
            if (!IsFiniteVec3(jb.Min) || !IsFiniteVec3(jb.Max) ||
                jb.Min.x > jb.Max.x || jb.Min.y > jb.Max.y || jb.Min.z > jb.Max.z) {
                return fail("Skeletal LOD contains invalid JointLocalBounds");
            }
        }
        return true;
    }

    bool SkeletalMeshLODBuilder::ValidateChain(const SkeletalMeshLODChain& chain,
                                               const Skeleton* skeleton,
                                               size_t materialSlotCount,
                                               std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };
        if (chain.SchemaVersion != kSkeletalMeshLODSchemaVersion) {
            return fail("Unexpected SkeletalMeshLODChain schema version");
        }
        if (chain.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("Mismatched meshoptimizer version in SkeletalMeshLODChain");
        }
        if (chain.DeformationSupport > SkeletalDeformationSupport::MorphTargets) {
            return fail("Invalid DeformationSupport in SkeletalMeshLODChain");
        }
        if (chain.Levels.empty() || chain.Levels.size() > kSkeletalMeshMaxLODLevels) {
            return fail("Skeletal LOD chain level count out of [1..4] range");
        }
        for (size_t i = 0; i < chain.Levels.size(); ++i) {
            if (chain.Levels[i].LevelIndex != i) {
                return fail("Skeletal LOD chain level index sequence mismatch");
            }
            if (!ValidateLevel(chain.Levels[i], skeleton, materialSlotCount, outError)) {
                return false;
            }
            if (i > 0 && chain.Levels[i].TriangleCount() > chain.Levels[i - 1].TriangleCount()) {
                return fail("Skeletal LOD triangle counts must be monotonically non-increasing");
            }
        }
        return true;
    }

    bool SkeletalMeshLODBuilder::ValidateChainAgainstBase(const SkeletalMeshData& base,
                                                          const SkeletalMeshLODChain& chain,
                                                          std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };
        if (!ValidateChain(chain, base.SkeletonRef.get(), base.MaterialSlots.size(), outError)) {
            return false;
        }
        const auto& lod0 = chain.Levels.front();
        if (lod0.Vertices.size() != base.Vertices.size() ||
            lod0.Indices != base.Indices ||
            std::memcmp(lod0.Vertices.data(), base.Vertices.data(),
                        base.Vertices.size() * sizeof(SkeletalVertex)) != 0) {
            return fail("Skeletal LOD0 vertices or indices do not match base geometry");
        }

        std::vector<SkeletalSubmesh> expectedSubs;
        if (!NormalizeAndValidateSubmeshes(
                base.Submeshes, static_cast<uint32_t>(base.Indices.size()), base.MaterialSlots.size(), expectedSubs, outError)) {
            return false;
        }
        if (lod0.Submeshes.size() != expectedSubs.size() ||
            std::memcmp(lod0.Submeshes.data(), expectedSubs.data(),
                        expectedSubs.size() * sizeof(SkeletalSubmesh)) != 0) {
            return fail("Skeletal LOD0 submeshes do not match base geometry");
        }
        return true;
    }

    SkeletalMeshLODBuildResult SkeletalMeshLODBuilder::Build(const SkeletalMeshData& source,
                                                             const SkeletalMeshLODProfile& profile,
                                                             const std::vector<uint8_t>& lockedVertexMask) {
        SkeletalMeshLODBuildResult res;
        auto fail = [&](std::string msg) {
            res.Success = false;
            res.ErrorMessage = std::move(msg);
            return res;
        };

        if (profile.LevelCount == 0 || profile.LevelCount > kSkeletalMeshMaxLODLevels) {
            return fail("SkeletalMeshLODProfile::LevelCount must be in [1..4]");
        }
        std::string baseErr;
        if (!source.Validate(&baseErr)) {
            return fail("Invalid base SkeletalMeshData: " + baseErr);
        }
        if (!lockedVertexMask.empty() && lockedVertexMask.size() != source.Vertices.size()) {
            return fail("Caller lockedVertexMask size mismatches Vertices size");
        }

        const uint32_t vertexCount = static_cast<uint32_t>(source.Vertices.size());
        const uint32_t totalIndexCount = static_cast<uint32_t>(source.Indices.size());
        const uint32_t sourceTris = totalIndexCount / 3u;
        const size_t boneCount = source.SkeletonRef ? source.SkeletonRef->GetBoneCount() : 0u;

        std::vector<SkeletalSubmesh> baseSubmeshes;
        if (!NormalizeAndValidateSubmeshes(
                source.Submeshes, totalIndexCount, source.MaterialSlots.size(), baseSubmeshes, &baseErr)) {
            return fail(baseErr);
        }

        res.Chain.SchemaVersion = kSkeletalMeshLODSchemaVersion;
        res.Chain.MeshOptimizerVersion = GetMeshOptimizerVersion();
        const SkeletalDeformationSupport effectiveSupport =
            (source.DeformationSupport != SkeletalDeformationSupport::RigidOrLinearBlendSkinning)
                ? source.DeformationSupport
                : profile.DeformationSupport;
        res.Chain.DeformationSupport = effectiveSupport;
        res.Chain.SimplifyScale = meshopt_simplifyScale(
            &source.Vertices[0].Position.x, vertexCount, sizeof(SkeletalVertex));

        SkeletalMeshLODLevel lod0;
        lod0.LevelIndex = 0;
        lod0.TargetRatio = 1.0f;
        lod0.TargetTriangleCount = sourceTris;
        lod0.SourceTriangleCount = sourceTris;
        lod0.RelativeError = 0.0f;
        lod0.ObjectSpaceError = 0.0f;
        lod0.StopReason = (effectiveSupport == SkeletalDeformationSupport::RigidOrLinearBlendSkinning ||
                           effectiveSupport == SkeletalDeformationSupport::MorphTargets)
            ? SkeletalMeshLODStopReason::BaseLevel
            : SkeletalMeshLODStopReason::UnsupportedDeformation;
        lod0.CompactPrefixPalette = false;
        lod0.ActiveBoneCount = static_cast<uint32_t>(boneCount);
        lod0.MaxReferencedJoint = ComputeMaxReferencedJoint(source.Vertices);
        lod0.BoneLODLayoutHash = 0ull;
        lod0.Vertices = source.Vertices;
        lod0.Indices = source.Indices;
        lod0.Submeshes = baseSubmeshes;
        if (!source.JointBounds.empty()) {
            lod0.JointBounds = source.JointBounds;
        } else if (source.SkeletonRef && boneCount > 0) {
            SkeletalMeshData::ComputeJointInfluenceBounds(*source.SkeletonRef, lod0.Vertices, lod0.JointBounds);
        }
        ComputeBounds(lod0.Vertices, lod0.BoundsMin, lod0.BoundsMax,
                      lod0.BoundingSphereCenter, lod0.BoundingSphereRadius);

        std::string valErr;
        if (!ValidateLevel(lod0, source.SkeletonRef.get(), source.MaterialSlots.size(), &valErr)) {
            return fail("Skeletal LOD0 failed validation: " + valErr);
        }
        res.Chain.Levels.push_back(std::move(lod0));

        if (effectiveSupport != SkeletalDeformationSupport::RigidOrLinearBlendSkinning) {
            const char* prefix = (effectiveSupport == SkeletalDeformationSupport::MorphTargets)
                ? "SKELETAL_LOD_MORPH_TARGETS_RETAINED_LOD0: "
                : "SKELETAL_LOD_UNSUPPORTED_DEFORMATION: ";
            res.Diagnostics.push_back(
                std::string(prefix) +
                SkeletalDeformationSupportName(effectiveSupport) +
                "; retaining valid base LOD0 representation");
            res.Success = true;
            return res;
        }

        if (profile.LevelCount == 1u) {
            res.Success = true;
            return res;
        }

        std::vector<unsigned char> vertexLock;
        BuildVertexLocks(source.Vertices, source.Indices, baseSubmeshes, lockedVertexMask, profile.LockMaterialSeams, vertexLock);
        const bool hasAnyLocks = std::any_of(vertexLock.begin(), vertexLock.end(), [](unsigned char c) { return c != 0; });
        const unsigned char* lockPtr = hasAnyLocks ? vertexLock.data() : nullptr;

        unsigned int baseOptions = 0u;
        if (profile.LockOpenBorders) {
            baseOptions |= meshopt_SimplifyLockBorder;
        }

        for (uint32_t level = 1u; level < profile.LevelCount; ++level) {
            const SkeletalMeshLODLevel& prev = res.Chain.Levels.back();
            const uint32_t prevTris = prev.TriangleCount();
            const float ratio = std::clamp(profile.TargetRatios[level], 0.01f, 1.0f);
            const float maxRelError = std::max(0.0f, profile.MaxRelativeErrors[level]);
            const uint32_t minFloor = std::min(sourceTris, std::max<uint32_t>(1u, profile.MinTriangleCount));
            uint32_t targetTris = static_cast<uint32_t>(std::lround(static_cast<double>(sourceTris) * static_cast<double>(ratio)));
            targetTris = std::clamp(targetTris, minFloor, prevTris);

            CompactPrefixPlanCandidate prefixCand = TryBuildCompactPrefixCandidate(
                source.SkeletonRef.get(),
                profile.ActiveBoneCountTargets[level],
                profile.RequiredBones,
                source.Vertices,
                level);
            if (!prefixCand.Diagnostic.empty()) {
                res.Diagnostics.push_back(prefixCand.Diagnostic);
            }

            if (prevTris <= minFloor) {
                SkeletalMeshLODLevel retained = CopyRetainedLevel(
                    prev, level, ratio, targetTris, sourceTris, 0.0f, res.Chain.SimplifyScale,
                    SkeletalMeshLODStopReason::MinTrianglesReached);
                if (prefixCand.Enabled &&
                    (!retained.CompactPrefixPalette || prefixCand.ActiveBoneCount < retained.ActiveBoneCount)) {
                    std::vector<SkeletalVertex> remappedRetained;
                    if (RemapVerticesToPrefixBoneLODPlan(
                            *source.SkeletonRef, prefixCand.Plan, retained.Vertices, remappedRetained)) {
                        retained.Vertices = std::move(remappedRetained);
                        retained.CompactPrefixPalette = true;
                        retained.ActiveBoneCount = prefixCand.ActiveBoneCount;
                        retained.BoneLODLayoutHash = prefixCand.LayoutHash;
                        retained.MaxReferencedJoint = ComputeMaxReferencedJoint(retained.Vertices);
                        SkeletalMeshData::ComputeJointInfluenceBounds(
                            *source.SkeletonRef, retained.Vertices, retained.JointBounds);
                    }
                }
                if (!ValidateLevel(retained, source.SkeletonRef.get(), source.MaterialSlots.size(), &valErr)) {
                    return fail("LOD" + std::to_string(level) + " retained fallback failed validation: " + valErr);
                }
                res.Chain.Levels.push_back(std::move(retained));
                res.Diagnostics.push_back("LOD" + std::to_string(level) + ": MinTrianglesReached (retained " +
                                          std::to_string(prevTris) + " tris)");
                continue;
            }

            const std::span<const SkeletalVertex> srcVertsSpan = prefixCand.Enabled
                ? std::span<const SkeletalVertex>(prefixCand.RemappedVertices)
                : std::span<const SkeletalVertex>(source.Vertices);
            const PackedSkeletalAttributes packedAttrs = PackSkeletalAttributes(srcVertsSpan, profile);

            std::vector<uint32_t> combinedIndices;
            combinedIndices.reserve(totalIndexCount);
            std::vector<SkeletalSubmesh> newSubmeshes;
            newSubmeshes.reserve(baseSubmeshes.size());

            float maxLevelRelError = 0.0f;
            bool probeCanReduceFurtherWithLooseError = false;

            const std::vector<SkeletalSubmesh> singleSubStub = { { 0u, totalIndexCount, 0u } };
            const auto& simplifySubmeshes = profile.PreserveMaterialAssignments ? baseSubmeshes : singleSubStub;

            for (const auto& sub : simplifySubmeshes) {
                const uint32_t rangeTris = sub.IndexCount / 3u;
                const uint32_t proportionalTarget = std::max<uint32_t>(
                    1u,
                    static_cast<uint32_t>(std::lround(
                        static_cast<double>(targetTris) * static_cast<double>(rangeTris) / static_cast<double>(sourceTris))));
                const uint32_t rangeTargetTris = std::min(rangeTris, proportionalTarget);
                const size_t rangeTargetIndices = static_cast<size_t>(rangeTargetTris) * 3u;

                std::vector<uint32_t> simpRange;
                float rangeErr = 0.0f;
                const size_t outCount = RunSimplifyCall(
                    srcVertsSpan,
                    source.Indices.data() + sub.FirstIndex,
                    sub.IndexCount,
                    packedAttrs,
                    lockPtr,
                    rangeTargetIndices,
                    maxRelError,
                    baseOptions,
                    simpRange,
                    rangeErr);

                if (outCount == 0 || (outCount % 3u) != 0) {
                    simpRange.assign(source.Indices.begin() + sub.FirstIndex,
                                     source.Indices.begin() + sub.FirstIndex + sub.IndexCount);
                }

                maxLevelRelError = std::max(maxLevelRelError, rangeErr);

                const uint32_t actualRangeTris = static_cast<uint32_t>(simpRange.size() / 3u);
                if (actualRangeTris > rangeTargetTris && maxRelError < 0.999f) {
                    std::vector<uint32_t> probeOut;
                    float probeErr = 0.0f;
                    const size_t probeCount = RunSimplifyCall(
                        srcVertsSpan,
                        source.Indices.data() + sub.FirstIndex,
                        sub.IndexCount,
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

                SkeletalSubmesh newSub;
                newSub.MaterialSlot = sub.MaterialSlot;
                newSub.FirstIndex = static_cast<uint32_t>(combinedIndices.size());
                newSub.IndexCount = static_cast<uint32_t>(simpRange.size());
                newSubmeshes.push_back(newSub);
                combinedIndices.insert(combinedIndices.end(), simpRange.begin(), simpRange.end());
            }

            const uint32_t actualTris = static_cast<uint32_t>(combinedIndices.size() / 3u);
            if (actualTris == 0 || actualTris >= prevTris) {
                SkeletalMeshLODStopReason stopReason = SkeletalMeshLODStopReason::InsufficientReduction;
                if (probeCanReduceFurtherWithLooseError) {
                    stopReason = SkeletalMeshLODStopReason::ErrorLimitReached;
                } else if (actualTris > targetTris) {
                    stopReason = SkeletalMeshLODStopReason::TopologyLocked;
                }
                SkeletalMeshLODLevel retained = CopyRetainedLevel(
                    prev, level, ratio, targetTris, sourceTris, maxLevelRelError,
                    res.Chain.SimplifyScale, stopReason);
                if (prefixCand.Enabled &&
                    (!retained.CompactPrefixPalette || prefixCand.ActiveBoneCount < retained.ActiveBoneCount)) {
                    std::vector<SkeletalVertex> remappedRetained;
                    if (RemapVerticesToPrefixBoneLODPlan(
                            *source.SkeletonRef, prefixCand.Plan, retained.Vertices, remappedRetained)) {
                        retained.Vertices = std::move(remappedRetained);
                        retained.CompactPrefixPalette = true;
                        retained.ActiveBoneCount = prefixCand.ActiveBoneCount;
                        retained.BoneLODLayoutHash = prefixCand.LayoutHash;
                        retained.MaxReferencedJoint = ComputeMaxReferencedJoint(retained.Vertices);
                        SkeletalMeshData::ComputeJointInfluenceBounds(
                            *source.SkeletonRef, retained.Vertices, retained.JointBounds);
                    }
                }
                if (!ValidateLevel(retained, source.SkeletonRef.get(), source.MaterialSlots.size(), &valErr)) {
                    return fail("LOD" + std::to_string(level) + " retained fallback failed validation: " + valErr);
                }
                res.Chain.Levels.push_back(std::move(retained));
                res.Diagnostics.push_back(
                    "LOD" + std::to_string(level) + ": " + SkeletalMeshLODStopReasonName(stopReason) +
                    " (retained " + std::to_string(prevTris) + " tris, relErr=" + std::to_string(maxLevelRelError) + ")");
                continue;
            }

            SkeletalMeshLODLevel built;
            built.LevelIndex = level;
            built.TargetRatio = ratio;
            built.TargetTriangleCount = targetTris;
            built.SourceTriangleCount = sourceTris;
            built.RelativeError = maxLevelRelError;
            built.ObjectSpaceError = maxLevelRelError * res.Chain.SimplifyScale;
            built.CompactPrefixPalette = prefixCand.Enabled;
            built.ActiveBoneCount = prefixCand.Enabled
                ? prefixCand.ActiveBoneCount
                : static_cast<uint32_t>(boneCount);
            built.BoneLODLayoutHash = prefixCand.Enabled ? prefixCand.LayoutHash : 0ull;

            const uint32_t tolTris = std::max<uint32_t>(2u, targetTris / 20u);
            if (actualTris <= targetTris + tolTris) {
                built.StopReason = SkeletalMeshLODStopReason::TargetReached;
            } else if (probeCanReduceFurtherWithLooseError) {
                built.StopReason = SkeletalMeshLODStopReason::ErrorLimitReached;
            } else {
                built.StopReason = SkeletalMeshLODStopReason::TopologyLocked;
            }

            OptimizeAndCompactLevel(
                srcVertsSpan,
                source.SkeletonRef.get(),
                combinedIndices,
                newSubmeshes,
                profile.OptimizeVertexCacheAndFetch,
                built);

            if (!ValidateLevel(built, source.SkeletonRef.get(), source.MaterialSlots.size(), &valErr)) {
                return fail("Skeletal LOD" + std::to_string(level) + " validation failed: " + valErr);
            }
            res.Chain.Levels.push_back(std::move(built));
        }

        if (!ValidateChain(res.Chain, source.SkeletonRef.get(), source.MaterialSlots.size(), &valErr)) {
            return fail("SkeletalMeshLODChain validation failed: " + valErr);
        }
        res.Success = true;
        return res;
    }

    SkeletalMeshLODChain SkeletalMeshLODBuilder::BuildLOD0FallbackChain(const SkeletalMeshData& source) {
        SkeletalMeshLODChain chain;
        if (!source.Validate(nullptr)) {
            return chain;
        }
        SkeletalMeshLODProfile p;
        p.LevelCount = 1u;
        p.DeformationSupport = source.DeformationSupport;
        SkeletalMeshLODBuildResult res = Build(source, p);
        return res.Success ? std::move(res.Chain) : SkeletalMeshLODChain{};
    }

    SHA256Digest SkeletalMeshLODBuilder::ComputeProfileHash(const SkeletalMeshLODProfile& profile) {
        auto floatBits = [](float v) -> uint32_t {
            uint32_t bits = 0;
            const float clean = (v == 0.0f) ? 0.0f : v;
            std::memcpy(&bits, &clean, sizeof(bits));
            return bits;
        };
        SHA256Hasher hasher;
        hasher.Update("KITE_SKELETAL_LOD_PROFILE_V1");
        hasher.UpdateU32(kSkeletalMeshLODSchemaVersion);
        hasher.UpdateU32(GetMeshOptimizerVersion());
        hasher.UpdateU32(profile.LevelCount);
        hasher.UpdateU32(profile.MinTriangleCount);
        for (uint32_t i = 0; i < kSkeletalMeshMaxLODLevels; ++i) {
            hasher.UpdateU32(floatBits(profile.TargetRatios[i]));
            hasher.UpdateU32(floatBits(profile.MaxRelativeErrors[i]));
            hasher.UpdateU32(profile.ActiveBoneCountTargets[i]);
        }
        hasher.UpdateU32(static_cast<uint32_t>(profile.RequiredBones.size()));
        for (uint32_t reqBone : profile.RequiredBones) {
            hasher.UpdateU32(reqBone);
        }
        hasher.UpdateU32(floatBits(profile.NormalAttributeWeight));
        hasher.UpdateU32(floatBits(profile.UVAttributeWeight));
        hasher.UpdateU32(floatBits(profile.SkinWeightAttributeWeight));
        hasher.UpdateU32(profile.LockOpenBorders ? 1u : 0u);
        hasher.UpdateU32(profile.LockMaterialSeams ? 1u : 0u);
        hasher.UpdateU32(profile.PreserveMaterialAssignments ? 1u : 0u);
        hasher.UpdateU32(profile.OptimizeVertexCacheAndFetch ? 1u : 0u);
        hasher.UpdateU32(static_cast<uint32_t>(profile.DeformationSupport));
        return hasher.Finalize();
    }

    bool SkeletalMeshLODBuilder::SerializeLODSection(const SkeletalMeshLODChain& chain,
                                                     std::vector<uint8_t>& outBytes,
                                                     std::string* outError) {
        outBytes.clear();
        if (!ValidateChain(chain, nullptr, 4096u, outError)) {
            return false;
        }
        static_assert(std::is_trivially_copyable_v<SkeletalVertex>, "SkeletalVertex must be trivially copyable");
        static_assert(std::is_trivially_copyable_v<SkeletalSubmesh>, "SkeletalSubmesh must be trivially copyable");
        static_assert(sizeof(SkeletalSubmesh) == 12, "SkeletalSubmesh must be packed 12 bytes");

        auto appendBytes = [&](const void* src, size_t byteCount) {
            if (byteCount == 0) return;
            const auto* p = static_cast<const uint8_t*>(src);
            outBytes.insert(outBytes.end(), p, p + byteCount);
        };
        auto appendStruct = [&](const auto& v) {
            appendBytes(&v, sizeof(v));
        };

        SkeletalLODSectionHeaderV1 hdr{};
        hdr.SchemaVersion = chain.SchemaVersion;
        hdr.MeshOptimizerVersion = chain.MeshOptimizerVersion;
        hdr.DeformationSupport = static_cast<uint32_t>(chain.DeformationSupport);
        hdr.SimplifyScale = chain.SimplifyScale;
        hdr.LevelCount = static_cast<uint32_t>(chain.Levels.size());
        hdr.Flags = 0u;
        appendStruct(hdr);

        for (const auto& lvl : chain.Levels) {
            SkeletalLODLevelRecordV1 rec{};
            rec.LevelIndex = lvl.LevelIndex;
            rec.TargetRatio = lvl.TargetRatio;
            rec.TargetTriangleCount = lvl.TargetTriangleCount;
            rec.SourceTriangleCount = lvl.SourceTriangleCount;
            rec.RelativeError = lvl.RelativeError;
            rec.ObjectSpaceError = lvl.ObjectSpaceError;
            rec.StopReason = static_cast<uint32_t>(lvl.StopReason);
            rec.CompactPrefixPalette = lvl.CompactPrefixPalette ? 1u : 0u;
            rec.ActiveBoneCount = lvl.ActiveBoneCount;
            rec.MaxReferencedJoint = lvl.MaxReferencedJoint;
            rec.BoneLODLayoutHash = lvl.BoneLODLayoutHash;
            rec.BoundsMin[0] = lvl.BoundsMin.x; rec.BoundsMin[1] = lvl.BoundsMin.y; rec.BoundsMin[2] = lvl.BoundsMin.z;
            rec.BoundsMax[0] = lvl.BoundsMax.x; rec.BoundsMax[1] = lvl.BoundsMax.y; rec.BoundsMax[2] = lvl.BoundsMax.z;
            rec.BoundingSphereCenter[0] = lvl.BoundingSphereCenter.x;
            rec.BoundingSphereCenter[1] = lvl.BoundingSphereCenter.y;
            rec.BoundingSphereCenter[2] = lvl.BoundingSphereCenter.z;
            rec.BoundingSphereRadius = lvl.BoundingSphereRadius;
            rec.VertexCount = static_cast<uint32_t>(lvl.Vertices.size());
            rec.IndexCount = static_cast<uint32_t>(lvl.Indices.size());
            rec.SubmeshCount = static_cast<uint32_t>(lvl.Submeshes.size());
            rec.JointBoundCount = static_cast<uint32_t>(lvl.JointBounds.size());
            appendStruct(rec);

            appendBytes(lvl.Vertices.data(), lvl.Vertices.size() * sizeof(SkeletalVertex));
            appendBytes(lvl.Indices.data(), lvl.Indices.size() * sizeof(uint32_t));
            appendBytes(lvl.Submeshes.data(), lvl.Submeshes.size() * sizeof(SkeletalSubmesh));
            for (const auto& jb : lvl.JointBounds) {
                PackedJointBoundV1 packedJb{};
                packedJb.Valid = jb.Valid ? 1u : 0u;
                packedJb.Min[0] = jb.Min.x; packedJb.Min[1] = jb.Min.y; packedJb.Min[2] = jb.Min.z;
                packedJb.Max[0] = jb.Max.x; packedJb.Max[1] = jb.Max.y; packedJb.Max[2] = jb.Max.z;
                appendStruct(packedJb);
            }
        }
        return true;
    }

    bool SkeletalMeshLODBuilder::DeserializeLODSection(std::span<const uint8_t> bytes,
                                                       SkeletalMeshLODChain& outChain,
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

        SkeletalLODSectionHeaderV1 hdr{};
        if (!readBytes(&hdr, sizeof(hdr))) {
            return fail("Skeletal LODS section smaller than 28-byte header");
        }
        if (std::memcmp(hdr.Magic, "LODS", 4) != 0) {
            return fail("Skeletal LODS section magic mismatch");
        }
        if (hdr.SchemaVersion != kSkeletalMeshLODSchemaVersion) {
            return fail("Skeletal LODS section schema version mismatch");
        }
        if (hdr.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("Skeletal LODS section meshoptimizer version mismatch");
        }
        if (hdr.DeformationSupport > static_cast<uint32_t>(SkeletalDeformationSupport::MorphTargets)) {
            return fail("Skeletal LODS section unsupported DeformationSupport value");
        }
        if (!std::isfinite(hdr.SimplifyScale) || hdr.SimplifyScale < 0.0f) {
            return fail("Skeletal LODS section SimplifyScale invalid");
        }
        if (hdr.LevelCount == 0 || hdr.LevelCount > kSkeletalMeshMaxLODLevels) {
            return fail("Skeletal LODS section level count out of range");
        }
        if (hdr.Flags != 0u) {
            return fail("Skeletal LODS section unsupported flags");
        }

        outChain.SchemaVersion = hdr.SchemaVersion;
        outChain.MeshOptimizerVersion = hdr.MeshOptimizerVersion;
        outChain.DeformationSupport = static_cast<SkeletalDeformationSupport>(hdr.DeformationSupport);
        outChain.SimplifyScale = hdr.SimplifyScale;
        outChain.Levels.reserve(hdr.LevelCount);

        auto checkedMul = [](uint32_t count, size_t elemSize, size_t& outBytes) -> bool {
            if (static_cast<uint64_t>(count) > std::numeric_limits<size_t>::max() / elemSize) return false;
            outBytes = static_cast<size_t>(count) * elemSize;
            return true;
        };

        for (uint32_t i = 0; i < hdr.LevelCount; ++i) {
            SkeletalLODLevelRecordV1 rec{};
            if (!readBytes(&rec, sizeof(rec))) {
                return fail("Skeletal LODS section truncated level header");
            }
            if (rec.LevelIndex != i ||
                rec.StopReason > static_cast<uint32_t>(SkeletalMeshLODStopReason::DegenerateInput) ||
                rec.CompactPrefixPalette > 1u ||
                rec.VertexCount == 0 || rec.IndexCount == 0 || (rec.IndexCount % 3u) != 0 ||
                rec.SubmeshCount == 0 || rec.JointBoundCount > Skeleton::MaxSupportedJoints) {
                return fail("Skeletal LODS level metadata invalid");
            }

            size_t vertBytes = 0, idxBytes = 0, subBytes = 0, jbBytes = 0;
            if (!checkedMul(rec.VertexCount, sizeof(SkeletalVertex), vertBytes) ||
                !checkedMul(rec.IndexCount, sizeof(uint32_t), idxBytes) ||
                !checkedMul(rec.SubmeshCount, sizeof(SkeletalSubmesh), subBytes) ||
                !checkedMul(rec.JointBoundCount, sizeof(PackedJointBoundV1), jbBytes)) {
                return fail("Skeletal LODS level byte size overflow");
            }
            if (vertBytes > remaining ||
                idxBytes > remaining - vertBytes ||
                subBytes > remaining - vertBytes - idxBytes ||
                jbBytes > remaining - vertBytes - idxBytes - subBytes) {
                return fail("Skeletal LODS level payload truncated or out of bounds");
            }

            SkeletalMeshLODLevel lvl;
            lvl.LevelIndex = rec.LevelIndex;
            lvl.TargetRatio = rec.TargetRatio;
            lvl.TargetTriangleCount = rec.TargetTriangleCount;
            lvl.SourceTriangleCount = rec.SourceTriangleCount;
            lvl.RelativeError = rec.RelativeError;
            lvl.ObjectSpaceError = rec.ObjectSpaceError;
            lvl.StopReason = static_cast<SkeletalMeshLODStopReason>(rec.StopReason);
            lvl.CompactPrefixPalette = (rec.CompactPrefixPalette != 0u);
            lvl.ActiveBoneCount = rec.ActiveBoneCount;
            lvl.MaxReferencedJoint = rec.MaxReferencedJoint;
            lvl.BoneLODLayoutHash = rec.BoneLODLayoutHash;
            lvl.BoundsMin = glm::vec3(rec.BoundsMin[0], rec.BoundsMin[1], rec.BoundsMin[2]);
            lvl.BoundsMax = glm::vec3(rec.BoundsMax[0], rec.BoundsMax[1], rec.BoundsMax[2]);
            lvl.BoundingSphereCenter = glm::vec3(rec.BoundingSphereCenter[0], rec.BoundingSphereCenter[1], rec.BoundingSphereCenter[2]);
            lvl.BoundingSphereRadius = rec.BoundingSphereRadius;

            lvl.Vertices.resize(rec.VertexCount);
            lvl.Indices.resize(rec.IndexCount);
            lvl.Submeshes.resize(rec.SubmeshCount);
            lvl.JointBounds.resize(rec.JointBoundCount);

            if (!readBytes(lvl.Vertices.data(), vertBytes) ||
                !readBytes(lvl.Indices.data(), idxBytes) ||
                !readBytes(lvl.Submeshes.data(), subBytes)) {
                return fail("Skeletal LODS level payload read failure");
            }
            for (uint32_t b = 0; b < rec.JointBoundCount; ++b) {
                PackedJointBoundV1 packedJb{};
                if (!readBytes(&packedJb, sizeof(packedJb)) || packedJb.Valid > 1u) {
                    return fail("Skeletal LODS invalid joint bound record");
                }
                lvl.JointBounds[b].Valid = (packedJb.Valid != 0u);
                lvl.JointBounds[b].Min = glm::vec3(packedJb.Min[0], packedJb.Min[1], packedJb.Min[2]);
                lvl.JointBounds[b].Max = glm::vec3(packedJb.Max[0], packedJb.Max[1], packedJb.Max[2]);
            }

            outChain.Levels.push_back(std::move(lvl));
        }

        if (remaining != 0) {
            return fail("Skeletal LODS section has trailing unconsumed bytes");
        }
        return ValidateChain(outChain, nullptr, 4096u, outError);
    }

    bool SkeletalMeshLODBuilder::MakeLODSectionInput(const SkeletalMeshLODChain& chain,
                                                     SectionedBinaryWriter::SectionInput& outSection,
                                                     std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, "LODS", 4);
        outSection.SchemaVersion = kSkeletalMeshLODSchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        return SerializeLODSection(chain, outSection.Data, outError);
    }

} // namespace Kite
