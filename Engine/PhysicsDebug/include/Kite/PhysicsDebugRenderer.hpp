#pragma once
#include <Kite/Types.hpp>
#include <Kite/Shader.hpp>
#include <Kite/VertexArray.hpp>
#include <Kite/Buffer.hpp>

#include <Jolt/Jolt.h>
#ifdef JPH_DEBUG_RENDERER
#include <Jolt/Renderer/DebugRendererSimple.h>
#endif

#include <glm/glm.hpp>
#include <vector>
#include <memory>
#include <string_view>

namespace Kite {

    struct DebugLineVertex {
        glm::vec3 Position;
        glm::vec4 Color;
    };

    /// PhysicsDebugRenderer bridges Jolt Physics debug visualization with OpenGL line rendering
#ifdef JPH_DEBUG_RENDERER
    class PhysicsDebugRenderer : public JPH::DebugRendererSimple {
#else
    class PhysicsDebugRenderer {
#endif
    public:
        PhysicsDebugRenderer();
#ifdef JPH_DEBUG_RENDERER
        ~PhysicsDebugRenderer() override;

        // JPH::DebugRendererSimple virtual overrides
        void DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor) override;
        void DrawText3D(JPH::RVec3Arg inPosition, const std::string_view& inString, JPH::ColorArg inColor, float inHeight) override;
#else
        ~PhysicsDebugRenderer();
#endif

        void DrawLineSegment(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color);

        // Frame batching cycle
        void Begin(const glm::vec3& cameraPos, float depthBias = 0.0001f, float alphaMultiplier = 1.0f);
        void End(const glm::mat4& viewProjection);

        void Clear();

        u32 GetLineCount() const { return static_cast<u32>(m_LineVertices.size() / 2); }

    private:
        void Flush(const glm::mat4& viewProjection);

    private:
        std::vector<DebugLineVertex> m_LineVertices;
        u32 m_MaxVertices = 100000;

        std::shared_ptr<VertexArray> m_VertexArray;
        std::shared_ptr<VertexBuffer> m_VertexBuffer;
        std::unique_ptr<Shader> m_Shader;
        float m_DepthBias = 0.0001f, m_AlphaMultiplier = 1.0f;
    };

}
