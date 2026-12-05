#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/GeometryTangents.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Kite {

    void SkeletalVertex::AddBoneData(int boneID, float weight) {
        if (weight <= 1e-6f || boneID < 0 || !std::isfinite(weight)) return;
        const uint32_t joint = static_cast<uint32_t>(boneID);

        // Merge repeated joint influences on already active lanes
        for (int i = 0; i < 4; ++i) {
            if (JointWeights[i] > 0.0f && JointIndices[i] == joint) {
                JointWeights[i] += weight;
                return;
            }
        }

        // Insert into first unused lane
        for (int i = 0; i < 4; ++i) {
            if (JointWeights[i] <= 0.0f) {
                JointIndices[i] = joint;
                JointWeights[i] = weight;
                return;
            }
        }

        // Replace the weakest influence if all 4 lanes are active
        int minIdx = 0;
        float minWeight = JointWeights[0];
        for (int i = 1; i < 4; ++i) {
            if (JointWeights[i] < minWeight) {
                minWeight = JointWeights[i];
                minIdx = i;
            }
        }

        if (weight > minWeight) {
            JointIndices[minIdx] = joint;
            JointWeights[minIdx] = weight;
        }
    }

    void SkeletalVertex::NormalizeWeights(int rootBoneIndex) {
        float sum = 0.0f;
        for (int i = 0; i < 4; ++i) {
            if (std::isfinite(JointWeights[i]) && JointWeights[i] > 0.0f) {
                sum += JointWeights[i];
            } else {
                JointIndices[i] = 0u;
                JointWeights[i] = 0.0f;
            }
        }

        if (sum > 1e-6f) {
            for (int i = 0; i < 4; ++i) {
                if (JointWeights[i] > 0.0f) {
                    JointWeights[i] /= sum;
                    if (JointWeights[i] <= 0.0f) {
                        JointIndices[i] = 0u;
                        JointWeights[i] = 0.0f;
                    }
                }
            }
        } else {
            // Truly unweighted vertex: fallback to root joint with canonical zero-weight unused lanes
            const uint32_t fallback = static_cast<uint32_t>(std::max(0, rootBoneIndex));
            JointIndices = glm::uvec4(fallback, 0u, 0u, 0u);
            JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        }
    }

    void SkeletalMeshData::Normalize(int rootBoneIndex) {
        for (auto& v : Vertices) {
            v.NormalizeWeights(rootBoneIndex);
        }
    }

    void SkeletalMeshData::ComputeTangents() {
        Geometry::ComputeTriangleMeshTangents(Vertices, Indices);
    }

    void SkeletalMeshData::ComputeJointInfluenceBounds(const Skeleton& skeleton,
                                                       std::span<const SkeletalVertex> vertices,
                                                       std::vector<JointLocalBounds>& outBounds) {
        outBounds.clear();
        const size_t boneCount = skeleton.GetBoneCount();
        if (boneCount == 0) {
            return;
        }
        outBounds.resize(boneCount);
        for (const auto& vertex : vertices) {
            const glm::vec4 pos4(vertex.Position, 1.0f);
            for (int k = 0; k < 4; ++k) {
                const float w = vertex.JointWeights[k];
                const uint32_t j = vertex.JointIndices[k];
                if (w <= 1e-4f || j >= boneCount) continue;
                const Bone* bone = skeleton.GetBone(static_cast<int>(j));
                if (!bone) continue;
                const glm::vec3 localPos = glm::vec3(bone->InverseBindMatrix * pos4);
                auto& jb = outBounds[j];
                if (!jb.Valid) {
                    jb.Min = localPos;
                    jb.Max = localPos;
                    jb.Valid = true;
                } else {
                    jb.Min = glm::min(jb.Min, localPos);
                    jb.Max = glm::max(jb.Max, localPos);
                }
            }
        }
    }

    void SkeletalMeshData::ComputeJointInfluenceBounds() {
        JointBounds.clear();
        if (!SkeletonRef || SkeletonRef->GetBoneCount() == 0) {
            return;
        }
        ComputeJointInfluenceBounds(*SkeletonRef, Vertices, JointBounds);
    }

    bool SkeletalMeshData::Validate(std::string* diagnostic) const {
        auto fail = [&](const char* text) { if (diagnostic) *diagnostic = text; return false; };
        if (Vertices.empty() || Vertices.size() > 10000000 || Indices.empty() || Indices.size() > 30000000 || Indices.size() % 3)
            return fail("Invalid geometry vertex/triangle counts");
        if (SkeletonRef && (!SkeletonRef->IsValid() || SkeletonRef->GetBoneCount() > Skeleton::MaxSupportedJoints)) return fail("Invalid or oversized rig");
        for (auto index : Indices) if (index >= Vertices.size()) return fail("Geometry index exceeds vertex count");
        const size_t bones = SkeletonRef ? SkeletonRef->GetBoneCount() : Skeleton::MaxSupportedJoints;
        for (const auto& vertex : Vertices) {
            for (int axis = 0; axis < 3; ++axis)
                if (!std::isfinite(vertex.Position[axis]) || !std::isfinite(vertex.Normal[axis])) return fail("Nonfinite vertex attributes");
            for (int axis = 0; axis < 4; ++axis)
                if (!std::isfinite(vertex.Tangent[axis]) || !std::isfinite(vertex.Color[axis])) return fail("Nonfinite vertex tangent or color");
            if (!std::isfinite(vertex.TexCoord.x) || !std::isfinite(vertex.TexCoord.y) ||
                glm::length(vertex.Normal) < 1e-6f || glm::length(glm::vec3(vertex.Tangent)) < 1e-6f)
                return fail("Invalid UVs, tangent, or zero normal");
            if (std::abs(std::abs(vertex.Tangent.w) - 1.0f) > 1e-3f)
                return fail("Tangent handedness must be +/-1");
            float sum = 0;
            for (int i = 0; i < 4; ++i) {
                const uint32_t id = vertex.JointIndices[i];
                const float weight = vertex.JointWeights[i];
                if (!std::isfinite(weight) || weight < 0.0f)
                    return fail("Invalid vertex joint weight");
                if (weight == 0.0f && id != 0u)
                    return fail("Zero-weight joint lane must use index 0");
                if (weight > 0.0f && size_t(id) >= bones)
                    return fail("Invalid vertex joint index");
                for (int j = 0; j < i; ++j)
                    if (weight > 0.0f && vertex.JointWeights[j] > 0.0f && id == vertex.JointIndices[j])
                        return fail("Duplicate vertex joint influence");
                sum += weight;
            }
            if (std::abs(sum - 1.0f) > 1e-4f) return fail("Vertex weights are not normalized");
        }
        std::unordered_set<std::string> seenSlotIds;
        for (const auto& slot : MaterialSlots) {
            if (slot.Id.empty() || slot.Name.empty())
                return fail("Material slot must define non-empty Id and Name");
            if (!seenSlotIds.insert(slot.Id).second)
                return fail("Duplicate material slot Id");
        }
        if (!Submeshes.empty()) {
            uint64_t cursor = 0;
            for (const auto& range : Submeshes) {
                if (range.FirstIndex != cursor || range.IndexCount == 0 || range.IndexCount % 3 ||
                    uint64_t(range.FirstIndex) + range.IndexCount > Indices.size() || range.MaterialSlot >= MaterialSlots.size())
                    return fail("Invalid submesh partition or material slot");
                cursor += range.IndexCount;
            }
            if (cursor != Indices.size()) return fail("Submeshes do not cover geometry");
        }
        if (SkeletonRef && !JointBounds.empty() && JointBounds.size() != SkeletonRef->GetBoneCount()) {
            return fail("Joint influence bounds count must match skeleton bone count");
        }
        for (const auto& jb : JointBounds) {
            if (!jb.Valid) continue;
            for (int axis = 0; axis < 3; ++axis) {
                if (!std::isfinite(jb.Min[axis]) || !std::isfinite(jb.Max[axis]) || jb.Min[axis] > jb.Max[axis]) {
                    return fail("Invalid per-joint local influence bounds");
                }
            }
        }
        return true;
    }

    namespace {
        bool PrepareValidatedMeshData(SkeletalMeshData& meshData, std::string* diagnostic) {
            const int rootIndex = meshData.SkeletonRef ? meshData.SkeletonRef->GetRootBoneIndex() : 0;
            meshData.Normalize(rootIndex >= 0 ? rootIndex : 0);
            if (meshData.SkeletonRef && meshData.JointBounds.empty()) {
                meshData.ComputeJointInfluenceBounds();
            }
            if (meshData.LODChain) {
                meshData.LODChain = std::make_shared<SkeletalMeshLODChain>(*meshData.LODChain);
            }
            if (meshData.ClusterData) {
                meshData.ClusterData = std::make_shared<SkeletalClusterData>(*meshData.ClusterData);
            }
            if (!meshData.Validate(diagnostic)) return false;
            meshData.BoundsMin = meshData.BoundsMax = meshData.Vertices.front().Position;
            for (const auto& vertex : meshData.Vertices) {
                meshData.BoundsMin = glm::min(meshData.BoundsMin, vertex.Position);
                meshData.BoundsMax = glm::max(meshData.BoundsMax, vertex.Position);
            }
            return true;
        }
    }

    std::shared_ptr<SkeletalMesh> SkeletalMesh::Create(SkeletalMeshData meshData, std::string* diagnostic) {
        if (diagnostic) diagnostic->clear();
        if (meshData.SkeletonRef) {
            auto ownedRig = std::make_shared<Skeleton>(*meshData.SkeletonRef);
            std::vector<std::string> errors;
            if (!ownedRig->RebuildDerivedData(&errors)) {
                if (diagnostic) *diagnostic = errors.empty() ? "Invalid skeletal rig" : errors.front();
                return nullptr;
            }
            meshData.SkeletonRef = std::move(ownedRig);
        }
        if (!PrepareValidatedMeshData(meshData, diagnostic)) return nullptr;
        // Only validated, detached CPU data can reach this private constructor.
        return std::shared_ptr<SkeletalMesh>(new SkeletalMesh(std::move(meshData)));
    }

    std::shared_ptr<const SkeletalMesh> SkeletalMesh::CreateWithPublishedRig(
        SkeletalMeshData meshData,
        std::shared_ptr<const Skeleton> publishedRig,
        std::string* diagnostic) {
        if (diagnostic) diagnostic->clear();
        if (!publishedRig || !publishedRig->IsValid()) {
            if (diagnostic) *diagnostic = "Invalid published skeletal rig";
            return nullptr;
        }
        meshData.SkeletonRef = std::move(publishedRig);
        if (!PrepareValidatedMeshData(meshData, diagnostic)) return nullptr;
        return std::shared_ptr<const SkeletalMesh>(new SkeletalMesh(std::move(meshData)));
    }

    SkeletalMesh::SkeletalMesh(SkeletalMeshData validatedData)
        : m_Data(std::move(validatedData)) {
    }

    uint32_t SkeletalMesh::GetLODCount() const {
        if (!m_Data.LODChain || m_Data.LODChain->Levels.empty()) {
            return 1u;
        }
        return static_cast<uint32_t>(m_Data.LODChain->Levels.size());
    }

    ResolvedSkeletalLODView SkeletalMesh::ResolveLODLevel(uint32_t requestedLOD,
                                                          const BoneLODPlan* activeBoneLODPlan) const {
        ResolvedSkeletalLODView baseView;
        baseView.SelectedLOD = 0u;
        baseView.FellBackToBase = false;
        baseView.CompactPrefixPalette = false;
        baseView.ActiveBoneCount = static_cast<uint32_t>(GetBoneCount());
        baseView.MaxReferencedJoint = SkeletalMeshLODBuilder::ComputeMaxReferencedJoint(m_Data.Vertices);
        baseView.BoneLODLayoutHash = 0ull;
        baseView.Vertices = m_Data.Vertices;
        baseView.Indices = m_Data.Indices;
        baseView.Submeshes = m_Data.Submeshes;
        baseView.JointBounds = m_Data.JointBounds;
        baseView.BoundsMin = m_Data.BoundsMin;
        baseView.BoundsMax = m_Data.BoundsMax;

        if (requestedLOD == 0u) {
            return baseView;
        }

        if (m_Data.DeformationSupport != SkeletalDeformationSupport::RigidOrLinearBlendSkinning) {
            baseView.FellBackToBase = true;
            baseView.Diagnostic = "SKELETAL_LOD_FALLBACK_UNSUPPORTED_DEFORMATION: " +
                std::string(SkeletalDeformationSupportName(m_Data.DeformationSupport)) +
                "; using base LOD0 representation";
            return baseView;
        }

        if (!m_Data.LODChain || requestedLOD >= m_Data.LODChain->Levels.size()) {
            baseView.FellBackToBase = true;
            baseView.Diagnostic = "SKELETAL_LOD_FALLBACK_UNAVAILABLE: requested LOD" +
                std::to_string(requestedLOD) + " not present (count=" +
                std::to_string(GetLODCount()) + "); using base LOD0 representation";
            return baseView;
        }

        const SkeletalMeshLODLevel& level = m_Data.LODChain->Levels[requestedLOD];
        std::string valErr;
        if (!SkeletalMeshLODBuilder::ValidateLevel(
                level, m_Data.SkeletonRef.get(), m_Data.MaterialSlots.size(), &valErr)) {
            baseView.FellBackToBase = true;
            baseView.Diagnostic = "SKELETAL_LOD_FALLBACK_INCOMPATIBLE: LOD" +
                std::to_string(requestedLOD) + " invalid (" + valErr + "); using base LOD0 representation";
            return baseView;
        }

        if (activeBoneLODPlan != nullptr && m_Data.SkeletonRef &&
            activeBoneLODPlan->IsValidFor(m_Data.SkeletonRef->GetBoneCount()) &&
            level.CompactPrefixPalette &&
            level.ActiveBoneCount > activeBoneLODPlan->TotalBoneCount) {
            baseView.FellBackToBase = true;
            baseView.Diagnostic = "SKELETAL_LOD_FALLBACK_INCOMPATIBLE: LOD" +
                std::to_string(requestedLOD) + " ActiveBoneCount exceeds skeleton BoneLODPlan";
            return baseView;
        }

        ResolvedSkeletalLODView view;
        view.SelectedLOD = requestedLOD;
        view.FellBackToBase = false;
        view.CompactPrefixPalette = level.CompactPrefixPalette;
        view.ActiveBoneCount = level.ActiveBoneCount > 0 ? level.ActiveBoneCount : static_cast<uint32_t>(GetBoneCount());
        view.MaxReferencedJoint = level.MaxReferencedJoint;
        view.BoneLODLayoutHash = level.BoneLODLayoutHash;
        view.Vertices = level.Vertices;
        view.Indices = level.Indices;
        view.Submeshes = level.Submeshes;
        view.JointBounds = level.JointBounds;
        view.BoundsMin = level.BoundsMin;
        view.BoundsMax = level.BoundsMax;
        return view;
    }

}
