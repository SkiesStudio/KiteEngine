#pragma once
#include <Kite/Types.hpp>
#include <Kite/Shader.hpp>
#include <Kite/VertexArray.hpp>
#include <glm/glm.hpp>
#include <memory>
#include <vector>
#include <cstddef>
#include <cstdint>

namespace Kite {

    // Legacy 64-byte OpenGL skinned vertex matching SkeletalMesh.vert / SkeletalShadowDepth.vert attributes 0..4.
    struct GLSkinnedVertex {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        glm::vec2 TexCoords{ 0.0f };
        glm::ivec4 BoneIDs{ -1, -1, -1, -1 };
        glm::vec4 Weights{ 0.0f };
    };
    static_assert(sizeof(GLSkinnedVertex) == 64, "GLSkinnedVertex must match legacy 64-byte GL shader stride");

    class SkinningPipeline {
    public:
        static constexpr size_t MAX_BONES = 128;

        SkinningPipeline();
        ~SkinningPipeline() = default;

        void Init();

        // Get shader instances
        std::shared_ptr<Shader> GetShader() const { return m_Shader; }
        std::shared_ptr<Shader> GetShadowShader() const { return m_ShadowShader; }

        // Bind and upload bone matrices palette (up to 128 bones)
        void UploadBonePalette(Shader& shader, const std::vector<glm::mat4>& boneMatrices);
        void UploadBonePalette(Shader& shader, const glm::mat4* boneMatrices, size_t count);

        // Upload identity bone palette (fallback static pose)
        void UploadIdentityPalette(Shader& shader);

        // Render an animated skinned mesh draw call
        void RenderSkinned(Shader& shader,
                           const std::shared_ptr<VertexArray>& vao,
                           const glm::mat4& worldTransform,
                           const std::vector<glm::mat4>& boneMatrices);

        // Create a legacy OpenGL VAO from CPU-packed GLSkinnedVertex data under an active GL context.
        static std::shared_ptr<VertexArray> CreateSkinnedVAO(const GLSkinnedVertex* vertices, size_t vertexCount,
                                                             const uint32_t* indices, size_t indexCount);

    private:
        void LoadShaders();

    private:
        std::shared_ptr<Shader> m_Shader;
        std::shared_ptr<Shader> m_ShadowShader;
        bool m_Initialized = false;
    };

}
