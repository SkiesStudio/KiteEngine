#include <Axle/SkeletalMesh.hpp>
#include <Axle/GeometryTangents.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Axle {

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

    bool SkeletalMeshData::Validate(std::string* diagnostic) const {
        auto fail = [&](const char* text) { if (diagnostic) *diagnostic = text; return false; };
        if (Vertices.empty() || Vertices.size() > 10000000 || Indices.empty() || Indices.size() > 30000000 || Indices.size() % 3)
            return fail("Invalid geometry vertex/triangle counts");
        if (SkeletonRef && (!SkeletonRef->IsValid() || SkeletonRef->GetBoneCount() > 128)) return fail("Invalid or oversized rig");
        for (auto index : Indices) if (index >= Vertices.size()) return fail("Geometry index exceeds vertex count");
        const size_t bones = SkeletonRef ? SkeletonRef->GetBoneCount() : 128;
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
        return true;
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
        const int rootIndex = meshData.SkeletonRef ? meshData.SkeletonRef->GetRootBoneIndex() : 0;
        meshData.Normalize(rootIndex >= 0 ? rootIndex : 0);
        if (!meshData.Validate(diagnostic)) return nullptr;
        meshData.BoundsMin = meshData.BoundsMax = meshData.Vertices.front().Position;
        for (const auto& vertex : meshData.Vertices) {
            meshData.BoundsMin = glm::min(meshData.BoundsMin, vertex.Position);
            meshData.BoundsMax = glm::max(meshData.BoundsMax, vertex.Position);
        }
        // Only validated, detached CPU data can reach this private constructor.
        return std::shared_ptr<SkeletalMesh>(new SkeletalMesh(std::move(meshData)));
    }

    SkeletalMesh::SkeletalMesh(SkeletalMeshData validatedData)
        : m_Data(std::move(validatedData)) {
    }

}
