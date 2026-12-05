#pragma once

#include <Kite/AnimationPoseSIMD.hpp>

namespace Kite::Detail::AVX2 {

    void BlendPosesSoA_AVX2(const float* aPosX, const float* aPosY, const float* aPosZ,
                            const float* aRotX, const float* aRotY, const float* aRotZ, const float* aRotW,
                            const float* aScaleX, const float* aScaleY, const float* aScaleZ,
                            const float* bPosX, const float* bPosY, const float* bPosZ,
                            const float* bRotX, const float* bRotY, const float* bRotZ, const float* bRotW,
                            const float* bScaleX, const float* bScaleY, const float* bScaleZ,
                            float* oPosX, float* oPosY, float* oPosZ,
                            float* oRotX, float* oRotY, float* oRotZ, float* oRotW,
                            float* oScaleX, float* oScaleY, float* oScaleZ,
                            size_t paddedCount,
                            float factor) noexcept;

    void BlendPosesAoS_AVX2(const BoneTransform* a,
                            const BoneTransform* b,
                            size_t count,
                            float factor,
                            BoneTransform* out) noexcept;

    void ComputeLinearGlobalMatrices_AVX2(const BoneTransform* localTransforms,
                                         const int32_t* parentIndices,
                                         size_t totalBones,
                                         size_t activeBones,
                                         const glm::mat4* bindLocalMatrices,
                                         glm::mat4* outGlobals) noexcept;

    void ComputeLinearFKAndSkinningPacked_AVX2(const BoneTransform* localTransforms,
                                              const int32_t* parentIndices,
                                              const glm::mat4* invBindMatrices,
                                              size_t totalBones,
                                              size_t activeBones,
                                              const glm::mat4* bindLocalMatrices,
                                              glm::mat4* outGlobals,
                                              PackedBoneMatrix3x4* outPackedSkinning) noexcept;

    void ComputeLinearFKSoAAndSkinningPacked_AVX2(const AnimationPoseSoA& poseSoA,
                                                 const int32_t* parentIndices,
                                                 const glm::mat4* invBindMatrices,
                                                 size_t totalBones,
                                                 size_t activeBones,
                                                 const glm::mat4* bindLocalMatrices,
                                                 glm::mat4* outGlobals,
                                                 PackedBoneMatrix3x4* outPackedSkinning) noexcept;

    void ComputePackedSkinningMatrices_AVX2(const glm::mat4* globals,
                                           const glm::mat4* invBindMatrices,
                                           size_t count,
                                           PackedBoneMatrix3x4* outPacked) noexcept;

    void ComputeSkinningMatrices_AVX2(const glm::mat4* globals,
                                     const glm::mat4* invBindMatrices,
                                     size_t count,
                                     glm::mat4* outSkinning) noexcept;

} // namespace Kite::Detail::AVX2
