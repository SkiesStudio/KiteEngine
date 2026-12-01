#pragma once
#include <Kite/Types.hpp>
#include <Kite/VertexArray.hpp>
#include <glm/glm.hpp>
#include <memory>

namespace Kite {

    using GLProcAddressFn = void* (*)(const char*);

    class RenderCommand {
    public:
        static bool Init(GLProcAddressFn procAddressLoader);

        static void SetViewport(u32 x, u32 y, u32 width, u32 height);
        static void SetScissor(u32 x, u32 y, u32 width, u32 height);
        static void SetScissorEnabled(bool enabled);
        static void SetClearColor(const glm::vec4& color);
        static void Clear();
        static void ClearDepth();
        static void BindDefaultFramebuffer();

        static void SetDepthMask(bool writeEnabled);
        static void SetDepthFuncLEqual();
        static void SetDepthFuncLess();
        static void SetCullFace(bool enabled);
        static void SetMaterialState(SurfaceType surface, CullMode cull, bool depthWrite);

        // Submit indexed draw call from a VertexArray
        static void DrawIndexed(const std::shared_ptr<VertexArray>& vertexArray);

        // Submit instanced indexed draw call from a VertexArray
        static void DrawIndexedInstanced(const std::shared_ptr<VertexArray>& vertexArray, u32 instanceCount);

        // Submit non-indexed line draw call
        static void DrawLines(const std::shared_ptr<VertexArray>& vertexArray, u32 vertexCount);
        static void DrawDebugLines(const std::shared_ptr<VertexArray>& vertexArray, u32 vertexCount);
        static void SetLineWidth(f32 width);
        static void SetWireframeMode(bool enabled);

        // Blending controls
        static void SetBlendEnabled(bool enabled);
        static void SetBlendAdditive();
        static void SetBlendAlpha();
        static void SetBlendPremultiplied();
        static void SetBlendMultiply();

        // Texture helpers for OpenGL compatibility adapters
        static bool CopyTexture2D(u32 sourceTextureId, u32 width, u32 height,
                                  u32& inOutCopyTextureId, u32& inOutWidth, u32& inOutHeight, i32& inOutFormat);
        static void BindTexture2D(u32 slot, u32 textureId);
        static void DeleteTexture(u32& textureId);
    };

}
