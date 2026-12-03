#pragma once
#include <Kite/Export.hpp>
#include <Kite/UI/UITypes.hpp>
#include <Kite/CanvasRenderPacket.hpp>
#include <Kite/DecodedImage.hpp>
#include <functional>
#include <vector>
#include <memory>
#include <string_view>

namespace Kite {

    class UIFont;
    class CanvasRenderer;
    namespace RHI { class RHITexture; }

    struct Canvas2DStats {
        uint32_t QuadCount   = 0;
        uint32_t VertexCount = 0;
        uint32_t IndexCount  = 0;
        uint32_t BatchCount  = 0;
        uint32_t DrawCalls   = 0;
    };

    class Canvas2D {
    public:
        static constexpr uint32_t MaxQuads    = 10000;
        static constexpr uint32_t MaxVertices = MaxQuads * 4;
        static constexpr uint32_t MaxIndices  = MaxQuads * 6;

        KITE_API Canvas2D();
        KITE_API ~Canvas2D();

        KITE_API void Init();
        KITE_API void Shutdown();

        KITE_API void BeginCanvas(const glm::vec2& viewportSize, float dpiScale = 1.0f);
        KITE_API void EndCanvas();
        KITE_API bool Submit(RHI::RHITexture* target = nullptr, bool clearTarget = false, const glm::vec4& clearColor = glm::vec4(0.0f));
        KITE_API bool Submit(const CanvasRenderPacket& packet, RHI::RHITexture* target = nullptr);

        KITE_API std::shared_ptr<const CanvasRenderPacket> BuildPacket(bool clearTarget = false, const glm::vec4& clearColor = glm::vec4(0.0f)) const;
        const std::shared_ptr<const CanvasRenderPacket>& GetBuiltPacket() const { return m_BuiltPacket; }

        KITE_API uint32_t RegisterImage(const ImageSourceData& image);
        KITE_API uint32_t RegisterRuntimeTarget(std::string_view targetId);
        KITE_API void DrawImage(const UIRect& rect, const std::string& path, const glm::vec4& tint);
        const auto& GetImages() const { return m_Images; }
        const auto& GetQuadClips() const { return m_QuadClips; }

        KITE_API void DrawRect(const UIRect& rect, const UIStyle& style);
        KITE_API void DrawSprite(const UIRect& rect, uint32_t bindlessTexIndex, const glm::vec4& tint = glm::vec4(1.0f),
                        const glm::vec4& uvBounds = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
        KITE_API void DrawRadialArc(const UIRect& rect, float startAngleDeg, float endAngleDeg, float valueNormalized,
                           float thicknessPx, const glm::vec4& fillColor, const glm::vec4& trackColor);
        KITE_API void DrawTextString(std::string_view text, const std::shared_ptr<UIFont>& font,
                            const UIRect& rect, float fontSize, const glm::vec4& color);

        KITE_API void PushClipRect(const UIRect& clipRect);
        KITE_API void PopClipRect();
        KITE_API UIRect GetCurrentClipRect() const;

        const std::vector<UIVertex>& GetVertexBuffer() const { return m_Vertices; }
        const std::vector<uint32_t>& GetIndexBuffer() const { return m_Indices; }
        const Canvas2DStats& GetStats() const { return m_Stats; }
        glm::vec2 GetViewportSize() const { return m_ViewportSize; }
        float GetDPIScale() const { return m_DPIScale; }
        void SetDPIScale(float scale) { if (scale > 0) m_DPIScale = scale; }

    private:
        KITE_API void EmitQuad(const UIRect& unscaledRect, const glm::vec4& uvBounds,
                      const glm::vec4& color, const glm::vec4& borderColor,
                      float cornerRadius, float borderWidth, const glm::vec2& angleRange,
                      uint32_t texIndex, UIPrimitiveType type);

    private:
        bool m_Initialized = false;
        glm::vec2 m_ViewportSize{ 1920.0f, 1080.0f };
        float m_DPIScale = 1.0f;

        std::vector<UIVertex> m_Vertices;
        std::vector<uint32_t> m_Indices;
        std::vector<UIRect>   m_ClipStack;
        Canvas2DStats         m_Stats{};
        std::vector<ImageSourceData> m_Images;
        std::vector<std::string> m_RuntimeTargets;
        std::vector<UIRect> m_QuadClips;
        uint64_t m_PacketGeneration = 0;
        std::shared_ptr<const CanvasRenderPacket> m_BuiltPacket;
        std::unique_ptr<CanvasRenderer> m_Renderer;
    };

} // namespace Kite
