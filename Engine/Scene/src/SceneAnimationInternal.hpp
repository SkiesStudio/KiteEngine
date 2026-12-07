#pragma once

#include <Kite/AnimationComponents.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/SceneData.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>

namespace Kite::SceneAnimationDetail {

    bool IsFiniteVec3(const glm::vec3& v);
    bool IsFiniteMatrix(const glm::mat4& m);
    bool DecomposeTRS(const glm::mat4& mat, glm::vec3& outTranslation, glm::quat& outRotation, glm::vec3& outScale);
    glm::mat4 InterpolateMatrixTRS(const glm::mat4& prevMat, const glm::mat4& currMat, float alpha);
    glm::mat4 StripMatrixScale(const glm::mat4& mat);

    entt::entity ResolveSocketTargetEntityConst(const SceneData& scene,
                                                entt::entity socketEntity,
                                                const BoneSocketComponent& socket,
                                                std::string* outDiag = nullptr);

    void ExecuteWave2LocomotionWarping(SceneData& scene,
                                       float dt,
                                       bool isRuntime,
                                       bool forceSerial);

    void ExecuteWave1ProceduralIKAndSprings(SceneData& scene,
                                            float dt,
                                            bool isRuntime,
                                            bool forceSerial);

    void RegisterLocomotionWarpingCodec(ComponentCodecRegistry& codecs);
    void RegisterAnimationWave1ComponentCodecs(ComponentCodecRegistry& codecs);

} // namespace Kite::SceneAnimationDetail
