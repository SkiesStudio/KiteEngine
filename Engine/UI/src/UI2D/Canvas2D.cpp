#include <Axle/UI/Canvas2D.hpp>
#include <Axle/UI/UIFont.hpp>
#include <Axle/FontRasterizer.hpp>
#include <Axle/CanvasRenderer.hpp>
#include <Axle/ImageTextureCache.hpp>
#include <Axle/Path.hpp>
#include <Axle/RuntimeRenderTargetRegistry.hpp>
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {

    Canvas2D::Canvas2D() {
        m_Vertices.reserve(MaxVertices);
        m_Indices.reserve(MaxIndices);
    }

    Canvas2D::~Canvas2D() {
        Shutdown();
    }

    void Canvas2D::Init() {
        m_Initialized = true;
    }

    void Canvas2D::Shutdown() {
        m_Vertices.clear();
        m_Indices.clear();
        m_ClipStack.clear();
        m_Images.clear(); m_RuntimeTargets.clear(); m_QuadClips.clear();
        m_BuiltPacket.reset();
        m_Stats = Canvas2DStats{};
        m_Renderer.reset();
        m_Initialized = false;
    }

    void Canvas2D::BeginCanvas(const glm::vec2& viewportSize, float dpiScale) {
        m_ViewportSize = viewportSize;
        m_DPIScale = (dpiScale > 0.0f) ? dpiScale : 1.0f;
        m_Vertices.clear();
        m_Indices.clear();
        m_ClipStack.clear();
        m_Images.clear(); m_RuntimeTargets.clear(); m_QuadClips.clear();
        m_BuiltPacket.reset();
        m_Stats = Canvas2DStats{};
    }

    void Canvas2D::EndCanvas() {
        m_Stats.DrawCalls = 0;
        if (m_Vertices.empty()) {
            m_Stats.BatchCount = 0;
            m_BuiltPacket.reset();
            return;
        }
        m_BuiltPacket = BuildPacket(false, glm::vec4(0.0f));
        m_Stats.BatchCount = m_BuiltPacket ? static_cast<uint32_t>(m_BuiltPacket->Batches.size()) : 0u;
    }

    std::shared_ptr<const CanvasRenderPacket> Canvas2D::BuildPacket(bool clearTarget, const glm::vec4& clearColor) const {
        std::vector<glm::vec4> clips;
        clips.reserve(m_QuadClips.size());
        for (const auto& clip : m_QuadClips) {
            clips.emplace_back(clip.X, clip.Y, clip.Width, clip.Height);
        }
        return UICanvasPacketBuilder::BuildPacket(
            m_PacketGeneration + 1,
            m_ViewportSize,
            m_Vertices,
            m_Indices,
            m_Images,
            m_RuntimeTargets,
            clips,
            clearTarget,
            clearColor);
    }

    bool Canvas2D::Submit(RHI::RHITexture* target, bool clearTarget, const glm::vec4& clearColor) {
        m_Stats.DrawCalls = 0;
        if (!m_Initialized) return false;
        if (m_Vertices.empty() && !clearTarget) return true;
        const auto packet = BuildPacket(clearTarget, clearColor);
        return packet ? Submit(*packet, target) : false;
    }

    bool Canvas2D::Submit(const CanvasRenderPacket& packet, RHI::RHITexture* target) {
        m_Stats.DrawCalls = 0;
        if (!m_Initialized) return false;
        if (packet.Batches.empty() && !packet.ClearTarget) return true;
        if (!m_Renderer) m_Renderer = std::make_unique<CanvasRenderer>();
        const auto draws = m_Renderer->Submit(packet, target);
        if (!draws.Success) return false;
        m_Stats.BatchCount = static_cast<uint32_t>(packet.Batches.size());
        m_Stats.DrawCalls = draws.DrawCalls;
        return true;
    }
    uint32_t Canvas2D::RegisterImage(const ImageSourceData& image) {
        if (!image.Image) return 0;
        for (size_t i=0;i<m_Images.size();++i)
            if (m_Images[i].SourceKey==image.SourceKey && m_Images[i].Revision==image.Revision) return static_cast<uint32_t>(i+1);
        m_Images.push_back(image); return static_cast<uint32_t>(m_Images.size());
    }
    uint32_t Canvas2D::RegisterRuntimeTarget(std::string_view targetId) {
        const std::string normalized = RuntimeRenderTargetRegistry::NormalizeTargetId(targetId);
        if (normalized.empty()) return 0;
        for (size_t i = 0; i < m_RuntimeTargets.size(); ++i) {
            if (m_RuntimeTargets[i] == normalized) {
                return kCanvasRuntimeTargetFlag | static_cast<uint32_t>(i);
            }
        }
        m_RuntimeTargets.push_back(normalized);
        return kCanvasRuntimeTargetFlag | static_cast<uint32_t>(m_RuntimeTargets.size() - 1);
    }
    void Canvas2D::DrawImage(const UIRect& rect, const std::string& path, const glm::vec4& tint) {
        if (RuntimeRenderTargetRegistry::IsRuntimeTargetPath(path)) {
            DrawSprite(rect, RegisterRuntimeTarget(path), tint);
            return;
        }
        DrawSprite(rect, RegisterImage(ImageTextureCache::Resolve(PathFromUtf8(path), {})), tint);
    }

    void Canvas2D::PushClipRect(const UIRect& clipRect) {
        UIRect scaledClip{
            clipRect.X * m_DPIScale,
            clipRect.Y * m_DPIScale,
            clipRect.Width * m_DPIScale,
            clipRect.Height * m_DPIScale
        };

        if (m_ClipStack.empty()) {
            if (m_ViewportSize.x > 0.0f && m_ViewportSize.y > 0.0f) {
                const UIRect viewportClip{ 0.0f, 0.0f, m_ViewportSize.x, m_ViewportSize.y };
                m_ClipStack.push_back(viewportClip.Intersect(scaledClip));
            } else {
                m_ClipStack.push_back(scaledClip);
            }
        } else {
            m_ClipStack.push_back(m_ClipStack.back().Intersect(scaledClip));
        }
    }

    void Canvas2D::PopClipRect() {
        if (!m_ClipStack.empty()) {
            m_ClipStack.pop_back();
        }
    }

    UIRect Canvas2D::GetCurrentClipRect() const {
        if (!m_ClipStack.empty()) {
            return m_ClipStack.back();
        }
        return UIRect{ 0.0f, 0.0f, m_ViewportSize.x, m_ViewportSize.y };
    }

    void Canvas2D::DrawRect(const UIRect& rect, const UIStyle& style) {
        EmitQuad(rect, glm::vec4(0.0f, 0.0f, 1.0f, 1.0f),
                 style.BackgroundColor, style.BorderColor,
                 style.CornerRadius, style.BorderWidth,
                 glm::vec2(0.0f), 0, UIPrimitiveType::SDF_Rect);
    }

    void Canvas2D::DrawSprite(const UIRect& rect, uint32_t bindlessTexIndex, const glm::vec4& tint,
                              const glm::vec4& uvBounds) {
        EmitQuad(rect, uvBounds, tint, glm::vec4(0.0f),
                 0.0f, 0.0f, glm::vec2(0.0f),
                 bindlessTexIndex, UIPrimitiveType::Sprite);
    }

    void Canvas2D::DrawRadialArc(const UIRect& rect, float startAngleDeg, float endAngleDeg, float valueNormalized,
                                 float thicknessPx, const glm::vec4& fillColor, const glm::vec4& trackColor) {
        float startRad = glm::radians(startAngleDeg);
        float endRad = glm::radians(endAngleDeg);
        float valueClamped = std::clamp(valueNormalized, 0.0f, 1.0f);

        const float TWO_PI = glm::two_pi<float>();
        float totalSpan = std::fmod(std::fmod(endRad - startRad, TWO_PI) + TWO_PI, TWO_PI);
        if (totalSpan <= 0.0001f) totalSpan = TWO_PI;
        float activeRad = startRad + totalSpan * valueClamped;

        EmitQuad(rect, glm::vec4(0.0f, 0.0f, 1.0f, 1.0f),
                 fillColor, trackColor,
                 thicknessPx, activeRad,
                 glm::vec2(startRad, endRad), 0, UIPrimitiveType::SDF_RadialArc);
    }

    void Canvas2D::DrawTextString(std::string_view text, const std::shared_ptr<UIFont>& font,
                                  const UIRect& rect, float fontSize, const glm::vec4& color) {
        if (text.empty() || !font || fontSize <= 0.0f) return;

        font->EnsureGlyphsForText(text);

        float cursorX = rect.X;
        float cursorY = rect.Y;
        uint32_t prevCodepoint = 0;
        const uint32_t texIdx = font->GetAtlas().Image ? RegisterImage(font->GetAtlas()) : font->GetBindlessTextureIndex();
        const UIPrimitiveType primType = font->GetAtlas().Image ? UIPrimitiveType::BitmapText : UIPrimitiveType::MSDF_Text;

        size_t i = 0;
        while (i < text.size()) {
            const uint32_t cp = DecodeNextUTF8(text, i);
            if (cp == '\r') continue;
            if (cp == '\n') {
                cursorX = rect.X;
                cursorY += fontSize * font->GetLineHeight();
                prevCodepoint = 0;
                continue;
            }

            const GlyphMetrics* glyph = font->GetGlyph(cp);
            if (!glyph) {
                glyph = (cp == '\t' || cp == 0x00A0u) ? font->GetGlyph(' ') : font->GetGlyph('?');
                if (!glyph) continue;
            }

            const float kerning = prevCodepoint ? font->GetKerning(prevCodepoint, cp) : 0.0f;
            cursorX += kerning * fontSize;

            const bool hasAtlasQuad = (glyph->AtlasBounds.z > glyph->AtlasBounds.x) &&
                                      (glyph->AtlasBounds.w > glyph->AtlasBounds.y);
            if (hasAtlasQuad) {
                const float gx = cursorX + glyph->PlaneBounds.x * fontSize;
                const float gy = cursorY + (font->GetAscent() - glyph->PlaneBounds.w) * fontSize;
                const float gw = (glyph->PlaneBounds.z - glyph->PlaneBounds.x) * fontSize;
                const float gh = (glyph->PlaneBounds.w - glyph->PlaneBounds.y) * fontSize;

                if (gw > 0.0f && gh > 0.0f) {
                    EmitQuad(UIRect{ gx, gy, gw, gh }, glyph->AtlasBounds,
                             color, glm::vec4(0.0f),
                             0.0f, 0.0f, glm::vec2(0.0f),
                             texIdx, primType);
                }
            }

            cursorX += glyph->AdvanceX * fontSize;
            prevCodepoint = cp;
        }
    }

    void Canvas2D::EmitQuad(const UIRect& unscaledRect, const glm::vec4& uvBounds,
                            const glm::vec4& color, const glm::vec4& borderColor,
                            float cornerRadius, float borderWidth, const glm::vec2& angleRange,
                            uint32_t texIndex, UIPrimitiveType type) {
        if (m_Vertices.size() + 4 > MaxVertices || m_Indices.size() + 6 > MaxIndices) {
            return;
        }

        float scaledX = unscaledRect.X * m_DPIScale;
        float scaledY = unscaledRect.Y * m_DPIScale;
        float scaledW = unscaledRect.Width * m_DPIScale;
        float scaledH = unscaledRect.Height * m_DPIScale;
        float scaledRadius = (type == UIPrimitiveType::SDF_RadialArc) ? (cornerRadius * m_DPIScale) : (cornerRadius * m_DPIScale);
        float scaledBorder = (type == UIPrimitiveType::SDF_RadialArc) ? borderWidth : (borderWidth * m_DPIScale);

        // Hardware scissor clipping culling test
        if (!m_ClipStack.empty()) {
            UIRect quadRect{ scaledX, scaledY, scaledW, scaledH };
            UIRect isect = quadRect.Intersect(GetCurrentClipRect());
            if (isect.Width <= 0.0f || isect.Height <= 0.0f) {
                return; // Culled by active clip rect!
            }
        }

        uint32_t baseIdx = static_cast<uint32_t>(m_Vertices.size());
        glm::vec2 quadSize{ scaledW, scaledH };

        // Top-Left (0)
        m_Vertices.push_back(UIVertex{
            .ScreenPos = glm::vec2(scaledX, scaledY),
            .UV = glm::vec2(uvBounds.x, uvBounds.y),
            .Color = color,
            .BorderColor = borderColor,
            .QuadSize = quadSize,
            .CornerRadius = scaledRadius,
            .BorderWidth = scaledBorder,
            .AngleRange = angleRange,
            .TextureIndex = texIndex,
            .PrimitiveType = static_cast<uint32_t>(type)
        });

        // Top-Right (1)
        m_Vertices.push_back(UIVertex{
            .ScreenPos = glm::vec2(scaledX + scaledW, scaledY),
            .UV = glm::vec2(uvBounds.z, uvBounds.y),
            .Color = color,
            .BorderColor = borderColor,
            .QuadSize = quadSize,
            .CornerRadius = scaledRadius,
            .BorderWidth = scaledBorder,
            .AngleRange = angleRange,
            .TextureIndex = texIndex,
            .PrimitiveType = static_cast<uint32_t>(type)
        });

        // Bottom-Right (2)
        m_Vertices.push_back(UIVertex{
            .ScreenPos = glm::vec2(scaledX + scaledW, scaledY + scaledH),
            .UV = glm::vec2(uvBounds.z, uvBounds.w),
            .Color = color,
            .BorderColor = borderColor,
            .QuadSize = quadSize,
            .CornerRadius = scaledRadius,
            .BorderWidth = scaledBorder,
            .AngleRange = angleRange,
            .TextureIndex = texIndex,
            .PrimitiveType = static_cast<uint32_t>(type)
        });

        // Bottom-Left (3)
        m_Vertices.push_back(UIVertex{
            .ScreenPos = glm::vec2(scaledX, scaledY + scaledH),
            .UV = glm::vec2(uvBounds.x, uvBounds.w),
            .Color = color,
            .BorderColor = borderColor,
            .QuadSize = quadSize,
            .CornerRadius = scaledRadius,
            .BorderWidth = scaledBorder,
            .AngleRange = angleRange,
            .TextureIndex = texIndex,
            .PrimitiveType = static_cast<uint32_t>(type)
        });

        // Standard counter-clockwise quad triangulation (TL -> TR -> BR, BR -> BL -> TL)
        m_Indices.push_back(baseIdx + 0);
        m_Indices.push_back(baseIdx + 1);
        m_Indices.push_back(baseIdx + 2);
        m_Indices.push_back(baseIdx + 2);
        m_Indices.push_back(baseIdx + 3);
        m_Indices.push_back(baseIdx + 0);

        m_QuadClips.push_back(GetCurrentClipRect());
        m_Stats.QuadCount++;
        m_Stats.VertexCount += 4;
        m_Stats.IndexCount += 6;
    }

} // namespace Axle
