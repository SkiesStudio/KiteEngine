#pragma once
#include <Kite/Types.hpp>
#include <Kite/Shader.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <glm/glm.hpp>
#include <vector>
#include <memory>

namespace Kite {

    class SceneData;
    class SkinningPipeline;
    class VertexArray;
    struct KiteMeshSource;

    std::shared_ptr<VertexArray> CreateVertexArrayFromMeshSource(const KiteMeshSource& source);

    class SceneRenderBridge {
    public:
        // Render geometry pass with active lighting, materials & shadow sampling
        static void RenderGeometryPass(SceneData& scene, const PerspectiveCamera& camera, Shader& shader,
                                       const glm::mat4& lightSpaceMatrix = glm::mat4(1.0f),
                                       const glm::vec3& lightDir = glm::vec3(0.45f, 1.0f, 0.65f),
                                       int shadowMapSlot = 1,
                                       const std::vector<glm::mat4>& cascadeMatrices = {},
                                       const std::vector<float>& cascadeSplitDistances = {});

        // Render shadow depth pass from light's perspective
        static void RenderShadowPass(SceneData& scene, Shader& shadowShader, const glm::mat4& lightSpaceMatrix);

        // Render skeletal/skinned mesh components (forward pass and shadow pass)
        static void RenderSkeletalMeshes(SceneData& scene, SkinningPipeline& skinningPipeline, const PerspectiveCamera& camera,
                                        const glm::mat4& lightSpaceMatrix = glm::mat4(1.0f),
                                        const glm::vec3& lightDir = glm::vec3(0.45f, 1.0f, 0.65f),
                                        bool shadowPass = false);
    };

}
