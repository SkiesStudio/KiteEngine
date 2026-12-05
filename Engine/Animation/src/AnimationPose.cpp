#include <Kite/AnimationPose.hpp>
#include <Kite/AnimationPoseSIMD.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {

    bool Bone::GetBindTransform(BoneTransform& out) const {
        for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r)
            if (!std::isfinite(LocalTransform[c][r])) return false;
        if (!HasExplicitBindTRS) return BoneTransform::TryFromMatrix(LocalTransform, out);
        BoneTransform candidate(BindTranslation, BindRotation, BindScale);
        if (!candidate.IsValid()) return false;
        candidate.Rotation = glm::normalize(candidate.Rotation);
        const auto matrix = candidate.ToMatrix();
        for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r)
            if (std::abs(matrix[c][r] - LocalTransform[c][r]) > 1e-4f * std::max(1.0f, std::abs(LocalTransform[c][r]))) return false;
        out = candidate;
        return true;
    }

    glm::mat4 BoneTransform::ToMatrix() const {
        glm::mat4 t = glm::translate(glm::mat4(1.0f), Translation);
        glm::mat4 r = glm::mat4_cast(Rotation);
        glm::mat4 s = glm::scale(glm::mat4(1.0f), Scale);
        return t * r * s;
    }

    bool BoneTransform::IsValid() const {
        if (!std::isfinite(Translation.x) || !std::isfinite(Translation.y) || !std::isfinite(Translation.z))
            return false;
        if (!std::isfinite(Scale.x) || !std::isfinite(Scale.y) || !std::isfinite(Scale.z))
            return false;
        if (std::abs(Scale.x) < 1e-6f || std::abs(Scale.y) < 1e-6f || std::abs(Scale.z) < 1e-6f)
            return false;
        if (!std::isfinite(Rotation.x) || !std::isfinite(Rotation.y) || !std::isfinite(Rotation.z) || !std::isfinite(Rotation.w))
            return false;
        float qlen2 = glm::dot(Rotation, Rotation);
        if (!std::isfinite(qlen2) || qlen2 < 1e-6f)
            return false;
        return true;
    }

    bool BoneTransform::TryFromMatrix(const glm::mat4& mat, BoneTransform& out) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (!std::isfinite(mat[c][r])) return false;
            }
        }
        // Affine bottom row check [0, 0, 0, 1]
        if (std::abs(mat[0][3]) > 1e-4f || std::abs(mat[1][3]) > 1e-4f ||
            std::abs(mat[2][3]) > 1e-4f || std::abs(mat[3][3] - 1.0f) > 1e-4f) {
            return false;
        }

        glm::vec3 col0 = glm::vec3(mat[0]);
        glm::vec3 col1 = glm::vec3(mat[1]);
        glm::vec3 col2 = glm::vec3(mat[2]);

        float sx = glm::length(col0);
        float sy = glm::length(col1);
        float sz = glm::length(col2);

        if (sx < 1e-6f || sy < 1e-6f || sz < 1e-6f) return false;

        col0 /= sx;
        col1 /= sy;
        col2 /= sz;

        // Orthogonality check (reject sheared matrices)
        if (std::abs(glm::dot(col0, col1)) > 1e-3f ||
            std::abs(glm::dot(col1, col2)) > 1e-3f ||
            std::abs(glm::dot(col2, col0)) > 1e-3f) {
            return false;
        }

        // Signed determinant / handedness check
        float det = glm::dot(col0, glm::cross(col1, col2));
        if (std::abs(det) < 1e-6f) return false;

        if (det < 0.0f) {
            // Negative determinant indicates reflection: flip col0 and sx
            col0 = -col0;
            sx = -sx;
        }

        glm::mat3 rotMat(col0, col1, col2);
        out.Translation = glm::vec3(mat[3]);
        out.Rotation = glm::normalize(glm::quat_cast(rotMat));
        out.Scale = glm::vec3(sx, sy, sz);

        if (!out.IsValid()) return false;

        // Verify recompose against mat
        glm::mat4 recomposed = out.ToMatrix();
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (std::abs(recomposed[c][r] - mat[c][r]) > 1e-3f) {
                    return false;
                }
            }
        }

        return true;
    }

    BoneTransform BoneTransform::FromMatrix(const glm::mat4& mat) {
        BoneTransform result;
        if (TryFromMatrix(mat, result)) {
            return result;
        }

        // Fallback for non-strictly-affine matrices: best-effort extraction
        result.Translation = glm::vec3(mat[3]);
        glm::vec3 col0 = glm::vec3(mat[0]);
        glm::vec3 col1 = glm::vec3(mat[1]);
        glm::vec3 col2 = glm::vec3(mat[2]);

        result.Scale.x = glm::length(col0);
        result.Scale.y = glm::length(col1);
        result.Scale.z = glm::length(col2);

        if (result.Scale.x > 1e-6f) col0 /= result.Scale.x;
        if (result.Scale.y > 1e-6f) col1 /= result.Scale.y;
        if (result.Scale.z > 1e-6f) col2 /= result.Scale.z;

        float det = glm::dot(col0, glm::cross(col1, col2));
        if (det < 0.0f) {
            col0 = -col0;
            result.Scale.x = -result.Scale.x;
        }

        glm::mat3 rotMat(col0, col1, col2);
        result.Rotation = glm::normalize(glm::quat_cast(rotMat));
        return result;
    }

    BoneTransform BoneTransform::Blend(const BoneTransform& a, const BoneTransform& b, float weight) {
        float factor = std::clamp(weight, 0.0f, 1.0f);
        BoneTransform result;
        result.Translation = glm::mix(a.Translation, b.Translation, factor);

        glm::quat rotA = glm::normalize(a.Rotation);
        glm::quat rotB = glm::normalize(b.Rotation);
        // Shortest-path spherical linear interpolation (SLERP)
        if (glm::dot(rotA, rotB) < 0.0f) {
            rotB = -rotB;
        }
        result.Rotation = glm::normalize(glm::slerp(rotA, rotB, factor));
        result.Scale = glm::mix(a.Scale, b.Scale, factor);
        return result;
    }

    AnimationPose::AnimationPose(size_t boneCount) {
        Resize(boneCount);
    }

    void AnimationPose::Resize(size_t boneCount) {
        Transforms.resize(boneCount);
    }

    bool AnimationPose::InitFromSkeletonBindPose(const Skeleton& skeleton) {
        if (!skeleton.IsValid()) return false;
        size_t count = skeleton.GetBoneCount();
        Transforms.resize(count);
        for (size_t i = 0; i < count; ++i) {
            if (!skeleton.GetBones()[i].GetBindTransform(Transforms[i])) {
                Transforms[i] = BoneTransform::FromMatrix(skeleton.GetBones()[i].LocalTransform);
            }
        }
        BindSkeleton(skeleton);
        return true;
    }

    bool AnimationPose::Blend(const AnimationPose& a, const AnimationPose& b, float weight, AnimationPose& outPose) {
        return BlendInPlace(a, b, weight, outPose);
    }

    bool AnimationPose::BlendInPlace(const AnimationPose& a, const AnimationPose& b, float weight, AnimationPose& outPose) {
        if (a.Transforms.size() != b.Transforms.size() || a.Transforms.empty() ||
            a.m_SkeletonBinding != b.m_SkeletonBinding || !std::isfinite(weight)) {
            return false;
        }
        const size_t count = a.Transforms.size();
        for (size_t i = 0; i < count; ++i) {
            if (!a.Transforms[i].IsValid() || !b.Transforms[i].IsValid()) {
                return false;
            }
        }
        if (outPose.Transforms.size() != count) {
            outPose.Transforms.resize(count);
        }
        outPose.m_SkeletonBinding = a.m_SkeletonBinding;
        BlendPosesAoS(a.Transforms.data(), b.Transforms.data(), count, weight, outPose.Transforms.data());
        for (size_t i = 0; i < count; ++i) {
            if (!outPose.Transforms[i].IsValid()) {
                return false;
            }
        }
        return true;
    }

    bool AnimationPose::BlendInPlaceMasked(const AnimationPose& a, const AnimationPose& b, float weight,
                                           const BoneLODPlan& lodPlan, AnimationPose& outPose) {
        if (a.Transforms.size() != b.Transforms.size() || a.Transforms.empty() ||
            a.m_SkeletonBinding != b.m_SkeletonBinding || !std::isfinite(weight) ||
            !lodPlan.IsValidFor(a.Transforms.size())) {
            return false;
        }
        if (lodPlan.IsFullSkeleton()) {
            return BlendInPlace(a, b, weight, outPose);
        }
        const size_t count = a.Transforms.size();
        if (outPose.Transforms.size() != count) {
            outPose.Transforms = a.Transforms;
        }
        outPose.m_SkeletonBinding = a.m_SkeletonBinding;
        for (uint32_t idx : lodPlan.RetainedOrder) {
            const size_t i = static_cast<size_t>(idx);
            if (!a.Transforms[i].IsValid() || !b.Transforms[i].IsValid()) {
                return false;
            }
            outPose.Transforms[i] = BoneTransform::Blend(a.Transforms[i], b.Transforms[i], weight);
            if (!outPose.Transforms[i].IsValid()) {
                return false;
            }
        }
        return true;
    }

    void AnimationPose::ToLocalMatrices(std::vector<glm::mat4>& outLocalMatrices) const {
        outLocalMatrices.resize(Transforms.size());
        for (size_t i = 0; i < Transforms.size(); ++i) {
            outLocalMatrices[i] = Transforms[i].ToMatrix();
        }
    }

    bool AnimationPose::ComputeGlobalMatrices(const Skeleton& skeleton, std::vector<glm::mat4>& outGlobalMatrices) const {
        std::vector<size_t> order;
        if (!skeleton.BuildEvaluationOrder(order)) {
            outGlobalMatrices.clear();
            return false;
        }
        return ComputeGlobalMatricesWithOrder(skeleton, order, outGlobalMatrices);
    }

    bool AnimationPose::ComputeGlobalMatricesWithOrder(const Skeleton& skeleton, const std::vector<size_t>& order,
                                                       std::vector<glm::mat4>& outGlobalMatrices) const {
        const size_t count = skeleton.GetBoneCount();
        if (Transforms.size() != count || order.size() != count || (m_SkeletonBinding && m_SkeletonBinding != &skeleton)) {
            outGlobalMatrices.clear();
            return false;
        }

        if (outGlobalMatrices.size() != count) {
            outGlobalMatrices.resize(count);
        }

        if (skeleton.GetFlatParentIndices().size() == count) {
            for (size_t i : order) {
                if (i >= count || !Transforms[i].IsValid()) {
                    outGlobalMatrices.clear();
                    return false;
                }
            }
            ComputeGlobalMatricesWithOrderSIMD(Transforms.data(),
                                               skeleton.GetFlatParentIndices().data(),
                                               order.data(),
                                               count,
                                               outGlobalMatrices.data());
            return true;
        }

        for (size_t i : order) {
            const Bone& bone = skeleton.GetBones()[i];
            if (!Transforms[i].IsValid()) {
                outGlobalMatrices.clear();
                return false;
            }
            const glm::mat4 localMat = Transforms[i].ToMatrix();
            const int parentID = bone.ParentID;
            if (parentID >= 0 && parentID < static_cast<int>(count)) {
                outGlobalMatrices[i] = outGlobalMatrices[parentID] * localMat;
            } else {
                outGlobalMatrices[i] = localMat;
            }
        }
        return true;
    }

    bool AnimationPose::ComputeLinearGlobalMatrices(const Skeleton& skeleton, uint32_t activeBoneCount,
                                                    std::vector<glm::mat4>& outGlobalMatrices) const {
        const size_t totalCount = skeleton.GetBoneCount();
        if (Transforms.size() != totalCount || totalCount == 0 || (m_SkeletonBinding && m_SkeletonBinding != &skeleton)) {
            outGlobalMatrices.clear();
            return false;
        }
        const size_t evalCount = (activeBoneCount == 0 || activeBoneCount > totalCount)
            ? totalCount
            : static_cast<size_t>(activeBoneCount);

        if (!skeleton.IsTopologicallyOrdered()) {
            std::vector<size_t> order;
            if (!skeleton.BuildEvaluationOrder(order)) {
                outGlobalMatrices.clear();
                return false;
            }
            return ComputeGlobalMatricesWithOrder(skeleton, order, outGlobalMatrices);
        }

        if (outGlobalMatrices.size() != totalCount) {
            outGlobalMatrices.resize(totalCount);
        }
        if (skeleton.GetFlatParentIndices().size() == totalCount &&
            skeleton.GetFlatBindLocalMatrices().size() == totalCount) {
            for (size_t i = 0; i < evalCount; ++i) {
                if (!Transforms[i].IsValid()) {
                    outGlobalMatrices.clear();
                    return false;
                }
            }
            ComputeLinearGlobalMatricesSIMD(Transforms.data(),
                                            skeleton.GetFlatParentIndices().data(),
                                            totalCount,
                                            evalCount,
                                            skeleton.GetFlatBindLocalMatrices().data(),
                                            outGlobalMatrices.data());
            return true;
        }
        const auto& bones = skeleton.GetBones();
        for (size_t i = 0; i < evalCount; ++i) {
            if (!Transforms[i].IsValid()) {
                outGlobalMatrices.clear();
                return false;
            }
            const glm::mat4 localMat = Transforms[i].ToMatrix();
            const int parentID = bones[i].ParentID;
            if (parentID >= 0 && parentID < static_cast<int>(i)) {
                outGlobalMatrices[i] = outGlobalMatrices[parentID] * localMat;
            } else {
                outGlobalMatrices[i] = localMat;
            }
        }
        for (size_t i = evalCount; i < totalCount; ++i) {
            const int parentID = bones[i].ParentID;
            outGlobalMatrices[i] = (parentID >= 0 && parentID < static_cast<int>(i))
                ? outGlobalMatrices[parentID] * bones[i].LocalTransform
                : bones[i].LocalTransform;
        }
        return true;
    }

    bool AnimationPose::ComputeGlobalMatricesWithLOD(const Skeleton& skeleton, const BoneLODPlan& lodPlan,
                                                     std::vector<glm::mat4>& outGlobalMatrices) const {
        const size_t totalCount = skeleton.GetBoneCount();
        if (Transforms.size() != totalCount || totalCount == 0 ||
            (m_SkeletonBinding && m_SkeletonBinding != &skeleton) ||
            !lodPlan.IsValidFor(totalCount)) {
            outGlobalMatrices.clear();
            return false;
        }
        if (outGlobalMatrices.size() != totalCount) {
            outGlobalMatrices.resize(totalCount);
        }
        const auto& bones = skeleton.GetBones();
        for (uint32_t idx : lodPlan.RetainedOrder) {
            const size_t i = static_cast<size_t>(idx);
            if (!Transforms[i].IsValid()) {
                outGlobalMatrices.clear();
                return false;
            }
            const glm::mat4 localMat = Transforms[i].ToMatrix();
            const int parentID = bones[i].ParentID;
            if (parentID >= 0 && parentID < static_cast<int>(totalCount) &&
                lodPlan.RetainedMask[static_cast<size_t>(parentID)]) {
                outGlobalMatrices[i] = outGlobalMatrices[static_cast<size_t>(parentID)] * localMat;
            } else {
                outGlobalMatrices[i] = localMat;
            }
        }
        for (uint32_t j : lodPlan.PrunedOrder) {
            const int32_t ancestor = lodPlan.NearestRetainedAncestor[j];
            if (ancestor >= 0 && ancestor < static_cast<int32_t>(totalCount)) {
                outGlobalMatrices[j] = outGlobalMatrices[static_cast<size_t>(ancestor)] * lodPlan.PrunedToAncestorBind[j];
            } else {
                outGlobalMatrices[j] = bones[j].LocalTransform;
            }
        }
        return true;
    }

    bool AnimationPose::ComputeSkinningMatrices(const Skeleton& skeleton, std::vector<glm::mat4>& outSkinningMatrices) const {
        std::vector<size_t> order;
        if (!skeleton.BuildEvaluationOrder(order)) {
            outSkinningMatrices.clear();
            return false;
        }
        std::vector<glm::mat4> globalMatrices;
        return ComputeSkinningMatricesScratch(skeleton, order, globalMatrices, outSkinningMatrices);
    }

    bool AnimationPose::ComputeSkinningMatricesScratch(const Skeleton& skeleton, const std::vector<size_t>& evalOrder,
                                                       std::vector<glm::mat4>& scratchGlobals,
                                                       std::vector<glm::mat4>& outSkinningMatrices) const {
        if (!ComputeGlobalMatricesWithOrder(skeleton, evalOrder, scratchGlobals)) {
            outSkinningMatrices.clear();
            return false;
        }

        const size_t count = skeleton.GetBoneCount();
        if (outSkinningMatrices.size() != count) {
            outSkinningMatrices.resize(count);
        }
        if (skeleton.GetFlatInverseBindMatrices().size() == count) {
            ComputeSkinningMatricesSIMD(scratchGlobals.data(),
                                        skeleton.GetFlatInverseBindMatrices().data(),
                                        count,
                                        outSkinningMatrices.data());
        } else {
            for (size_t i = 0; i < count; ++i) {
                outSkinningMatrices[i] = scratchGlobals[i] * skeleton.GetBones()[i].InverseBindMatrix;
            }
        }
        return true;
    }

    bool AnimationPose::ComputePackedSkinningMatrices(const Skeleton& skeleton, uint32_t activeBoneCount,
                                                      std::vector<glm::mat4>& scratchGlobals,
                                                      std::vector<PackedBoneMatrix3x4>& outPacked) const {
        const size_t totalCount = skeleton.GetBoneCount();
        if (Transforms.size() != totalCount || totalCount == 0 || (m_SkeletonBinding && m_SkeletonBinding != &skeleton)) {
            outPacked.clear();
            return false;
        }
        const size_t packCount = (activeBoneCount == 0 || activeBoneCount > totalCount)
            ? totalCount
            : static_cast<size_t>(activeBoneCount);

        if (skeleton.IsTopologicallyOrdered() &&
            skeleton.GetFlatParentIndices().size() == totalCount &&
            skeleton.GetFlatInverseBindMatrices().size() == totalCount &&
            skeleton.GetFlatBindLocalMatrices().size() == totalCount) {
            for (size_t i = 0; i < packCount; ++i) {
                if (!Transforms[i].IsValid()) {
                    outPacked.clear();
                    return false;
                }
            }
            if (scratchGlobals.size() != totalCount) {
                scratchGlobals.resize(totalCount);
            }
            if (outPacked.size() != packCount) {
                outPacked.resize(packCount);
            }
            ComputeLinearFKAndSkinningPackedSIMD(Transforms.data(),
                                                 skeleton.GetFlatParentIndices().data(),
                                                 skeleton.GetFlatInverseBindMatrices().data(),
                                                 totalCount,
                                                 packCount,
                                                 skeleton.GetFlatBindLocalMatrices().data(),
                                                 scratchGlobals.data(),
                                                 outPacked.data());
            return true;
        }

        if (!ComputeLinearGlobalMatrices(skeleton, activeBoneCount, scratchGlobals)) {
            outPacked.clear();
            return false;
        }
        if (outPacked.size() != packCount) {
            outPacked.resize(packCount);
        }
        if (skeleton.GetFlatInverseBindMatrices().size() == totalCount) {
            ComputePackedSkinningMatricesSIMD(scratchGlobals.data(),
                                              skeleton.GetFlatInverseBindMatrices().data(),
                                              packCount,
                                              outPacked.data());
        } else {
            const auto& bones = skeleton.GetBones();
            for (size_t i = 0; i < packCount; ++i) {
                const glm::mat4 m = scratchGlobals[i] * bones[i].InverseBindMatrix;
                outPacked[i].Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
                outPacked[i].Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
                outPacked[i].Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
            }
        }
        return true;
    }

    bool AnimationPose::ComputeSkinningMatricesWithLOD(const Skeleton& skeleton, const BoneLODPlan& lodPlan,
                                                       std::vector<glm::mat4>& scratchGlobals,
                                                       std::vector<glm::mat4>& outSkinningMatrices) const {
        if (!ComputeGlobalMatricesWithLOD(skeleton, lodPlan, scratchGlobals)) {
            outSkinningMatrices.clear();
            return false;
        }
        const size_t totalCount = skeleton.GetBoneCount();
        if (outSkinningMatrices.size() != totalCount) {
            outSkinningMatrices.resize(totalCount);
        }
        const auto& bones = skeleton.GetBones();
        for (uint32_t idx : lodPlan.RetainedOrder) {
            const size_t i = static_cast<size_t>(idx);
            outSkinningMatrices[i] = scratchGlobals[i] * bones[i].InverseBindMatrix;
        }
        for (uint32_t j : lodPlan.PrunedOrder) {
            const int32_t ancestor = lodPlan.NearestRetainedAncestor[j];
            if (ancestor >= 0 && ancestor < static_cast<int32_t>(totalCount)) {
                const size_t a = static_cast<size_t>(ancestor);
                outSkinningMatrices[j] = lodPlan.DirectAncestorSkinning[j]
                    ? outSkinningMatrices[a]
                    : (scratchGlobals[a] * lodPlan.PrunedSkinningOffset[j]);
            } else {
                outSkinningMatrices[j] = glm::mat4(1.0f);
            }
        }
        return true;
    }

    bool AnimationPose::ComputePackedSkinningMatricesWithLOD(const Skeleton& skeleton, const BoneLODPlan& lodPlan,
                                                             std::vector<glm::mat4>& scratchGlobals,
                                                             std::vector<PackedBoneMatrix3x4>& outPacked,
                                                             bool allowPrefixTruncation) const {
        if (lodPlan.IsFullSkeleton()) {
            return ComputePackedSkinningMatrices(skeleton, 0u, scratchGlobals, outPacked);
        }
        if (!ComputeGlobalMatricesWithLOD(skeleton, lodPlan, scratchGlobals)) {
            outPacked.clear();
            return false;
        }
        const size_t totalCount = skeleton.GetBoneCount();
        bool contiguousPrefix = (lodPlan.RetainedBoneCount <= totalCount);
        for (size_t b = 0; b < lodPlan.RetainedBoneCount && contiguousPrefix; ++b) {
            if (!lodPlan.RetainedMask[b]) contiguousPrefix = false;
        }
        const size_t packCount = (allowPrefixTruncation && contiguousPrefix)
            ? lodPlan.RetainedBoneCount
            : totalCount;
        if (outPacked.size() != packCount) {
            outPacked.resize(packCount);
        }
        const auto& bones = skeleton.GetBones();
        auto packMat = [](const glm::mat4& m, PackedBoneMatrix3x4& dst) {
            dst.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
            dst.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
            dst.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        };
        for (uint32_t idx : lodPlan.RetainedOrder) {
            const size_t i = static_cast<size_t>(idx);
            if (i < packCount) {
                packMat(scratchGlobals[i] * bones[i].InverseBindMatrix, outPacked[i]);
            }
        }
        if (packCount == totalCount) {
            for (uint32_t j : lodPlan.PrunedOrder) {
                const int32_t ancestor = lodPlan.NearestRetainedAncestor[j];
                if (ancestor >= 0 && ancestor < static_cast<int32_t>(totalCount)) {
                    const size_t a = static_cast<size_t>(ancestor);
                    if (lodPlan.DirectAncestorSkinning[j] && a < packCount) {
                        outPacked[j] = outPacked[a];
                    } else {
                        packMat(scratchGlobals[a] * lodPlan.PrunedSkinningOffset[j], outPacked[j]);
                    }
                } else {
                    outPacked[j] = PackedBoneMatrix3x4{};
                }
            }
        }
        return true;
    }

    bool AnimationPose::ComputeDeformedBounds(const Skeleton& skeleton,
                                              std::span<const JointLocalBounds> jointBounds,
                                              std::span<const glm::mat4> globalMatrices,
                                              glm::vec3& outMin,
                                              glm::vec3& outMax) {
        const size_t count = std::min({ skeleton.GetBoneCount(), jointBounds.size(), globalMatrices.size() });
        bool hasBounds = false;
        glm::vec3 bMin(0.0f);
        glm::vec3 bMax(0.0f);
        for (size_t i = 0; i < count; ++i) {
            const auto& jb = jointBounds[i];
            if (!jb.Valid) continue;
            const glm::mat4& m = globalMatrices[i];
            const glm::vec3 center = 0.5f * (jb.Min + jb.Max);
            const glm::vec3 extent = 0.5f * (jb.Max - jb.Min);
            const glm::vec3 worldCenter = glm::vec3(m * glm::vec4(center, 1.0f));
            const glm::vec3 col0 = glm::abs(glm::vec3(m[0]));
            const glm::vec3 col1 = glm::abs(glm::vec3(m[1]));
            const glm::vec3 col2 = glm::abs(glm::vec3(m[2]));
            const glm::vec3 worldExtent = col0 * extent.x + col1 * extent.y + col2 * extent.z;
            const glm::vec3 jMin = worldCenter - worldExtent;
            const glm::vec3 jMax = worldCenter + worldExtent;
            if (!hasBounds) {
                bMin = jMin;
                bMax = jMax;
                hasBounds = true;
            } else {
                bMin = glm::min(bMin, jMin);
                bMax = glm::max(bMax, jMax);
            }
        }
        if (!hasBounds) {
            return false;
        }
        outMin = bMin;
        outMax = bMax;
        return true;
    }

}
