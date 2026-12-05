#include <Kite/Skeleton.hpp>
#include <Kite/AnimationPose.hpp>
#include <functional>
#include <queue>
#include <unordered_set>
#include <cmath>
#include <glm/gtc/matrix_inverse.hpp>

namespace Kite {

    namespace {
        uint64_t ComputeSkeletonStructureHash(const std::vector<Bone>& bones) {
            uint64_t h = 14695981039346656037ull;
            auto mixBytes = [&](const void* data, size_t size) {
                const auto* p = static_cast<const uint8_t*>(data);
                for (size_t i = 0; i < size; ++i) {
                    h ^= p[i];
                    h *= 1099511628211ull;
                }
            };
            const uint64_t count = bones.size();
            mixBytes(&count, sizeof(count));
            for (const auto& b : bones) {
                const uint64_t nameLen = b.Name.size();
                mixBytes(&nameLen, sizeof(nameLen));
                if (!b.Name.empty()) {
                    mixBytes(b.Name.data(), b.Name.size());
                }
                mixBytes(&b.ParentID, sizeof(b.ParentID));
                mixBytes(&b.LocalTransform[0][0], sizeof(b.LocalTransform));
            }
            return h != 0ull ? h : 1ull;
        }
    }

    int Skeleton::AddBone(const Bone& bone) {
        int index = static_cast<int>(m_Bones.size());
        Bone newBone = bone;
        newBone.ID = index;
        m_BoneNameToIndex[newBone.Name] = index;
        m_Bones.push_back(newBone);
        m_FlatParentIds.push_back(static_cast<int32_t>(newBone.ParentID));
        m_FlatInverseBindMatrices.push_back(newBone.InverseBindMatrix);
        m_FlatBindLocalMatrices.push_back(newBone.LocalTransform);

        if (newBone.ParentID >= 0 && newBone.ParentID < static_cast<int>(m_Bones.size()) - 1) {
            m_Bones[newBone.ParentID].Children.push_back(index);
        } else if (newBone.ParentID == -1 && m_RootBoneIndex == -1) {
            m_RootBoneIndex = index;
        }

        m_StructureHash = ComputeSkeletonStructureHash(m_Bones);
        return index;
    }

    int Skeleton::FindBoneIndex(const std::string& name) const {
        // Mutable legacy bone access must not make a stale name map authoritative.
        for (size_t i = 0; i < m_Bones.size(); ++i) if (m_Bones[i].Name == name) return static_cast<int>(i);
        return -1;
    }

    const Bone* Skeleton::GetBone(int index) const {
        if (index >= 0 && index < static_cast<int>(m_Bones.size())) {
            return &m_Bones[index];
        }
        return nullptr;
    }

    Bone* Skeleton::GetBone(int index) {
        if (index >= 0 && index < static_cast<int>(m_Bones.size())) {
            return &m_Bones[index];
        }
        return nullptr;
    }

    const Bone* Skeleton::GetBone(const std::string& name) const {
        int idx = FindBoneIndex(name);
        return idx != -1 ? &m_Bones[idx] : nullptr;
    }

    Bone* Skeleton::GetBone(const std::string& name) {
        int idx = FindBoneIndex(name);
        return idx != -1 ? &m_Bones[idx] : nullptr;
    }

    bool Skeleton::BuildEvaluationOrder(std::vector<size_t>& order, std::vector<std::string>* errors) const {
        order.clear();
        if (errors) errors->clear();
        bool valid = !m_Bones.empty();
        auto fail = [&](const std::string& text) { valid = false; if (errors) errors->push_back(text); };
        if (!valid) fail("A skeleton requires at least one bone.");
        std::unordered_set<std::string> names;
        std::vector<std::vector<size_t>> children(m_Bones.size());
        std::vector<unsigned> degrees(m_Bones.size(), 0);
        for (size_t i = 0; i < m_Bones.size(); ++i) {
            const auto& bone = m_Bones[i];
            if (bone.Name.empty() || !names.insert(bone.Name).second) fail("Empty or duplicate bone name at index " + std::to_string(i));
            BoneTransform local;
            if (!bone.GetBindTransform(local)) fail("Unsupported local bind TRS: " + bone.Name);
            bool finite = true;
            for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r)
                finite &= std::isfinite(bone.InverseBindMatrix[c][r]);
            const float determinant = glm::determinant(bone.InverseBindMatrix);
            if (!finite || !std::isfinite(determinant) || std::abs(determinant) < 1e-12f) fail("Invalid inverse bind: " + bone.Name);
            if (bone.ParentID < -1 || bone.ParentID >= static_cast<int>(m_Bones.size()) || bone.ParentID == static_cast<int>(i)) {
                fail("Invalid parent: " + bone.Name); continue;
            }
            if (bone.ParentID >= 0) { children[bone.ParentID].push_back(i); degrees[i] = 1; }
        }
        if (!valid) return false;
        std::queue<size_t> ready;
        for (size_t i = 0; i < degrees.size(); ++i) if (degrees[i] == 0) ready.push(i);
        while (!ready.empty()) {
            const auto parent = ready.front(); ready.pop(); order.push_back(parent);
            for (const auto child : children[parent]) if (--degrees[child] == 0) ready.push(child);
        }
        if (order.size() != m_Bones.size()) { fail("Skeleton parent graph contains a cycle."); order.clear(); }
        return valid;
    }

    bool Skeleton::IsValid() const {
        std::vector<size_t> order;
        return BuildEvaluationOrder(order);
    }

    bool Skeleton::IsTopologicallyOrdered() const {
        if (m_Bones.empty()) return false;
        for (size_t i = 0; i < m_Bones.size(); ++i) {
            if (m_Bones[i].ParentID >= static_cast<int>(i)) {
                return false;
            }
        }
        return true;
    }

    bool Skeleton::SortBonesTopologically(std::vector<Bone>& bones, std::vector<int>* outOldToNew) {
        const size_t n = bones.size();
        if (n == 0) {
            if (outOldToNew) outOldToNew->clear();
            return false;
        }
        bool alreadyOrdered = true;
        std::vector<std::vector<size_t>> children(n);
        std::vector<unsigned> inDegree(n, 0);
        for (size_t i = 0; i < n; ++i) {
            const int parent = bones[i].ParentID;
            if (parent < -1 || parent >= static_cast<int>(n) || parent == static_cast<int>(i)) {
                return false;
            }
            if (parent >= static_cast<int>(i)) {
                alreadyOrdered = false;
            }
            if (parent >= 0) {
                children[static_cast<size_t>(parent)].push_back(i);
                inDegree[i] = 1;
            }
        }

        if (alreadyOrdered) {
            if (outOldToNew) {
                outOldToNew->resize(n);
                for (size_t i = 0; i < n; ++i) (*outOldToNew)[i] = static_cast<int>(i);
            }
            for (size_t i = 0; i < n; ++i) {
                bones[i].ID = static_cast<int>(i);
                bones[i].Children.clear();
            }
            for (size_t i = 0; i < n; ++i) {
                if (bones[i].ParentID >= 0) {
                    bones[static_cast<size_t>(bones[i].ParentID)].Children.push_back(static_cast<int>(i));
                }
            }
            return true;
        }

        std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
        for (size_t i = 0; i < n; ++i) {
            if (inDegree[i] == 0) ready.push(i);
        }

        std::vector<size_t> order;
        order.reserve(n);
        while (!ready.empty()) {
            const size_t idx = ready.top();
            ready.pop();
            order.push_back(idx);
            for (size_t child : children[idx]) {
                if (--inDegree[child] == 0) {
                    ready.push(child);
                }
            }
        }
        if (order.size() != n) return false;

        std::vector<int> oldToNew(n, -1);
        for (size_t newIdx = 0; newIdx < n; ++newIdx) {
            oldToNew[order[newIdx]] = static_cast<int>(newIdx);
        }

        std::vector<Bone> sorted(n);
        for (size_t newIdx = 0; newIdx < n; ++newIdx) {
            sorted[newIdx] = std::move(bones[order[newIdx]]);
            sorted[newIdx].ID = static_cast<int>(newIdx);
            const int oldParent = sorted[newIdx].ParentID;
            sorted[newIdx].ParentID = (oldParent >= 0) ? oldToNew[static_cast<size_t>(oldParent)] : -1;
            sorted[newIdx].Children.clear();
        }
        for (size_t newIdx = 0; newIdx < n; ++newIdx) {
            const int parent = sorted[newIdx].ParentID;
            if (parent >= 0) {
                sorted[static_cast<size_t>(parent)].Children.push_back(static_cast<int>(newIdx));
            }
        }
        bones = std::move(sorted);
        if (outOldToNew) *outOldToNew = std::move(oldToNew);
        return true;
    }

    void Skeleton::SyncFlatCache() {
        const size_t n = m_Bones.size();
        m_FlatParentIds.resize(n);
        m_FlatInverseBindMatrices.resize(n);
        m_FlatBindLocalMatrices.resize(n);
        for (size_t i = 0; i < n; ++i) {
            m_FlatParentIds[i] = static_cast<int32_t>(m_Bones[i].ParentID);
            m_FlatInverseBindMatrices[i] = m_Bones[i].InverseBindMatrix;
            m_FlatBindLocalMatrices[i] = m_Bones[i].LocalTransform;
        }
    }

    bool Skeleton::RebuildDerivedData(std::vector<std::string>* errors) {
        std::vector<size_t> order;
        if (!BuildEvaluationOrder(order, errors)) return false;
        m_BoneNameToIndex.clear(); m_RootBoneIndex = -1;
        for (size_t i = 0; i < m_Bones.size(); ++i) {
            m_Bones[i].ID = static_cast<int>(i);
            m_Bones[i].Children.clear();
            m_BoneNameToIndex[m_Bones[i].Name] = static_cast<int>(i);
        }
        for (size_t i = 0; i < m_Bones.size(); ++i) {
            const auto parent = m_Bones[i].ParentID;
            if (parent >= 0) m_Bones[parent].Children.push_back(static_cast<int>(i));
            else if (m_RootBoneIndex < 0) m_RootBoneIndex = static_cast<int>(i);
        }
        SyncFlatCache();
        m_StructureHash = ComputeSkeletonStructureHash(m_Bones);
        return true;
    }

    bool Skeleton::ComputeBindPoseGlobalTransforms(std::vector<glm::mat4>& out) const {
        std::vector<size_t> order;
        if (!BuildEvaluationOrder(order)) { out.clear(); return false; }
        out.assign(m_Bones.size(), glm::mat4(1));
        for (const auto i : order) {
            const auto parent = m_Bones[i].ParentID;
            out[i] = parent < 0 ? m_Bones[i].LocalTransform : out[parent] * m_Bones[i].LocalTransform;
        }
        return true;
    }

    bool Skeleton::ComputeInverseBindMatrices() {
        std::vector<glm::mat4> globals;
        if (!ComputeBindPoseGlobalTransforms(globals)) return false;
        for (size_t i = 0; i < m_Bones.size(); ++i) m_Bones[i].InverseBindMatrix = glm::affineInverse(globals[i]);
        SyncFlatCache();
        return true;
    }

    namespace {
        bool MatrixNearlyEqual(const glm::mat4& a, const glm::mat4& b, float eps = 1e-4f) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (std::abs(a[c][r] - b[c][r]) > eps * std::max(1.0f, std::abs(b[c][r]))) {
                        return false;
                    }
                }
            }
            return true;
        }
    }

    bool Skeleton::BuildBoneLODPlan(std::span<const uint32_t> desiredRetainedBones, BoneLODPlan& outPlan) const {
        outPlan = BoneLODPlan{};
        const size_t n = m_Bones.size();
        if (n == 0) return false;

        std::vector<size_t> evalOrder;
        if (!BuildEvaluationOrder(evalOrder)) return false;
        std::vector<glm::mat4> bindGlobals;
        if (!ComputeBindPoseGlobalTransforms(bindGlobals) || bindGlobals.size() != n) return false;

        outPlan.TotalBoneCount = n;
        outPlan.RetainedMask.assign(n, 0u);
        outPlan.NearestRetainedAncestor.assign(n, -1);
        outPlan.PrunedToAncestorBind.assign(n, glm::mat4(1.0f));
        outPlan.PrunedSkinningOffset.assign(n, glm::mat4(1.0f));
        outPlan.DirectAncestorSkinning.assign(n, 0u);

        auto markWithAncestors = [&](int idx) {
            int cur = idx;
            for (size_t step = 0; step < n && cur >= 0 && cur < static_cast<int>(n); ++step) {
                if (outPlan.RetainedMask[static_cast<size_t>(cur)]) break;
                outPlan.RetainedMask[static_cast<size_t>(cur)] = 1u;
                cur = m_Bones[static_cast<size_t>(cur)].ParentID;
            }
        };

        // Roots are always retained so every pruned bone has a valid retained ancestor.
        for (size_t i = 0; i < n; ++i) {
            if (m_Bones[i].ParentID < 0) {
                outPlan.RetainedMask[i] = 1u;
            }
        }
        if (m_RootBoneIndex >= 0 && m_RootBoneIndex < static_cast<int>(n)) {
            markWithAncestors(m_RootBoneIndex);
        }
        for (uint32_t idx : desiredRetainedBones) {
            if (idx < n) markWithAncestors(static_cast<int>(idx));
        }

        outPlan.RetainedOrder.reserve(n);
        for (size_t idx : evalOrder) {
            if (outPlan.RetainedMask[idx]) {
                outPlan.RetainedOrder.push_back(static_cast<uint32_t>(idx));
            } else {
                outPlan.PrunedOrder.push_back(static_cast<uint32_t>(idx));
            }
        }
        outPlan.RetainedBoneCount = outPlan.RetainedOrder.size();

        for (uint32_t j : outPlan.PrunedOrder) {
            int cur = m_Bones[j].ParentID;
            int ancestor = -1;
            for (size_t step = 0; step < n && cur >= 0 && cur < static_cast<int>(n); ++step) {
                if (outPlan.RetainedMask[static_cast<size_t>(cur)]) {
                    ancestor = cur;
                    break;
                }
                cur = m_Bones[static_cast<size_t>(cur)].ParentID;
            }
            if (ancestor < 0) return false;
            outPlan.NearestRetainedAncestor[j] = ancestor;
            const glm::mat4 ancInvGlobal = glm::affineInverse(bindGlobals[static_cast<size_t>(ancestor)]);
            outPlan.PrunedToAncestorBind[j] = ancInvGlobal * bindGlobals[j];
            outPlan.PrunedSkinningOffset[j] = outPlan.PrunedToAncestorBind[j] * m_Bones[j].InverseBindMatrix;
            outPlan.DirectAncestorSkinning[j] = MatrixNearlyEqual(
                outPlan.PrunedSkinningOffset[j], m_Bones[static_cast<size_t>(ancestor)].InverseBindMatrix) ? 1u : 0u;
        }

        uint64_t h = 14695981039346656037ull;
        auto hashBytes = [&](const void* ptr, size_t len) {
            const auto* bytes = static_cast<const uint8_t*>(ptr);
            for (size_t i = 0; i < len; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
        };
        hashBytes(&n, sizeof(n));
        hashBytes(outPlan.RetainedMask.data(), outPlan.RetainedMask.size());
        outPlan.LayoutHash = h ? h : 1ull;
        return true;
    }

    bool Skeleton::BuildPrefixBoneLODPlan(uint32_t prefixBoneCount,
                                          std::span<const uint32_t> requiredBones,
                                          BoneLODPlan& outPlan) const {
        const size_t n = m_Bones.size();
        if (n == 0) {
            outPlan = BoneLODPlan{};
            return false;
        }
        const size_t prefix = (prefixBoneCount == 0 || prefixBoneCount > n) ? n : static_cast<size_t>(prefixBoneCount);
        std::vector<uint32_t> desired;
        desired.reserve(prefix + requiredBones.size());
        for (size_t i = 0; i < prefix; ++i) {
            desired.push_back(static_cast<uint32_t>(i));
        }
        for (uint32_t req : requiredBones) {
            if (req < n) desired.push_back(req);
        }
        return BuildBoneLODPlan(desired, outPlan);
    }

}
