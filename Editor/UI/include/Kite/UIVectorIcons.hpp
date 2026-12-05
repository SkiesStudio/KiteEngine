#pragma once

#include <imgui.h>
#include <Kite/EditorTheme.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

namespace Kite::UIIcons {

    namespace detail {
        inline std::string ToLowerCopy(const std::string& s) {
            std::string out = s;
            std::transform(out.begin(), out.end(), out.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }
    } // namespace detail

    // =========================================================================
    // Transport & Gizmo Vector Icons
    // =========================================================================

    inline void DrawTransformIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 o(pos.x + size * 0.28f, pos.y + size * 0.72f);
        float len = size * 0.56f;
        float t = std::max(1.5f, size * 0.11f);
        // X axis (Red)
        dl->AddLine(o, ImVec2(o.x + len, o.y), IM_COL32(235, 76, 76, 255), t);
        dl->AddTriangleFilled(ImVec2(o.x + len + 2.5f, o.y), ImVec2(o.x + len - 2.0f, o.y - 2.4f), ImVec2(o.x + len - 2.0f, o.y + 2.4f), IM_COL32(235, 76, 76, 255));
        // Y axis (Green)
        dl->AddLine(o, ImVec2(o.x, o.y - len), IM_COL32(72, 200, 96, 255), t);
        dl->AddTriangleFilled(ImVec2(o.x, o.y - len - 2.5f), ImVec2(o.x - 2.4f, o.y - len + 2.0f), ImVec2(o.x + 2.4f, o.y - len + 2.0f), IM_COL32(72, 200, 96, 255));
        // Z axis (Blue)
        dl->AddLine(o, ImVec2(o.x - len * 0.36f, o.y + len * 0.32f), IM_COL32(70, 148, 245, 255), t);
        dl->AddCircleFilled(o, t * 1.15f, IM_COL32(242, 244, 248, 255));
    }

    inline void DrawPlayIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        if (!dl) return;
        float r = size * 0.44f;
        dl->AddTriangleFilled(
            ImVec2(center.x - r * 0.55f, center.y - r * 0.90f),
            ImVec2(center.x - r * 0.55f, center.y + r * 0.90f),
            ImVec2(center.x + r * 1.00f, center.y), col);
    }

    inline void DrawPauseIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        if (!dl) return;
        float w = std::max(2.0f, size * 0.22f);
        float h = size * 0.72f;
        float gap = size * 0.16f;
        dl->AddRectFilled(ImVec2(center.x - gap - w, center.y - h * 0.5f), ImVec2(center.x - gap, center.y + h * 0.5f), col, 1.2f);
        dl->AddRectFilled(ImVec2(center.x + gap, center.y - h * 0.5f), ImVec2(center.x + gap + w, center.y + h * 0.5f), col, 1.2f);
    }

    inline void DrawStepIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        if (!dl) return;
        float r = size * 0.36f;
        float barW = std::max(2.0f, size * 0.16f);
        dl->AddTriangleFilled(
            ImVec2(center.x - r * 1.15f, center.y - r * 0.92f),
            ImVec2(center.x - r * 1.15f, center.y + r * 0.92f),
            ImVec2(center.x + r * 0.45f, center.y), col);
        dl->AddRectFilled(
            ImVec2(center.x + r * 0.58f, center.y - r * 0.90f),
            ImVec2(center.x + r * 0.58f + barW, center.y + r * 0.90f), col, 1.0f);
    }

    inline void DrawStopIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        if (!dl) return;
        float h = size * 0.34f;
        dl->AddRectFilled(ImVec2(center.x - h, center.y - h), ImVec2(center.x + h, center.y + h), col, 1.8f);
    }

    inline void DrawToolSelectIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        if (!dl) return;
        float r = size * 0.44f;
        ImVec2 tip(center.x - r * 0.65f, center.y - r * 0.85f);
        ImVec2 p2(center.x - r * 0.65f, center.y + r * 0.72f);
        ImVec2 p3(center.x - r * 0.12f, center.y + r * 0.30f);
        ImVec2 p4(center.x + r * 0.72f, center.y + r * 0.25f);
        dl->AddTriangleFilled(tip, p2, p3, col);
        dl->AddTriangleFilled(tip, p3, p4, col);
        ImVec2 tailStart(center.x - r * 0.10f, center.y + r * 0.25f);
        ImVec2 tailEnd(center.x + r * 0.32f, center.y + r * 0.92f);
        dl->AddLine(tailStart, tailEnd, col, std::max(1.6f, size * 0.14f));
    }

    inline void DrawToolMoveIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        if (!dl) return;
        float r = size * 0.44f;
        float a = size * 0.19f;
        float t = std::max(1.4f, size * 0.10f);
        dl->AddLine(ImVec2(center.x - r, center.y), ImVec2(center.x + r, center.y), col, t);
        dl->AddLine(ImVec2(center.x, center.y - r), ImVec2(center.x, center.y + r), col, t);
        dl->AddTriangleFilled(ImVec2(center.x, center.y - r - 1.5f), ImVec2(center.x - a, center.y - r + a), ImVec2(center.x + a, center.y - r + a), col);
        dl->AddTriangleFilled(ImVec2(center.x, center.y + r + 1.5f), ImVec2(center.x - a, center.y + r - a), ImVec2(center.x + a, center.y + r - a), col);
        dl->AddTriangleFilled(ImVec2(center.x - r - 1.5f, center.y), ImVec2(center.x - r + a, center.y - a), ImVec2(center.x - r + a, center.y + a), col);
        dl->AddTriangleFilled(ImVec2(center.x + r + 1.5f, center.y), ImVec2(center.x + r - a, center.y - a), ImVec2(center.x + r - a, center.y + a), col);
    }

    inline void DrawToolRotateIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        if (!dl) return;
        float r = size * 0.40f;
        float t = std::max(1.5f, size * 0.12f);
        dl->PathArcTo(center, r, 0.35f, 5.20f, 18);
        dl->PathStroke(col, 0, t);
        ImVec2 tip(center.x + r * std::cos(5.38f), center.y + r * std::sin(5.38f));
        dl->AddTriangleFilled(
            ImVec2(tip.x + size * 0.16f, tip.y + size * 0.04f),
            ImVec2(tip.x - size * 0.14f, tip.y - size * 0.18f),
            ImVec2(tip.x - size * 0.10f, tip.y + size * 0.14f), col);
    }

    inline void DrawToolScaleIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        if (!dl) return;
        float r = size * 0.40f;
        float t = std::max(1.3f, size * 0.10f);
        dl->AddRect(ImVec2(center.x - r, center.y - r * 0.25f), ImVec2(center.x + r * 0.25f, center.y + r), col, 1.0f, 0, t);
        dl->AddRectFilled(ImVec2(center.x + r * 0.22f, center.y - r), ImVec2(center.x + r, center.y - r * 0.22f), col, 1.0f);
        dl->AddLine(ImVec2(center.x - r * 0.2f, center.y + r * 0.2f), ImVec2(center.x + r * 0.35f, center.y - r * 0.35f), col, t);
    }

    inline void DrawToolRectIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        if (!dl) return;
        float r = size * 0.38f;
        float t = std::max(1.3f, size * 0.10f);
        float c = size * 0.12f;
        dl->AddRect(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), col, 1.0f, 0, t);
        dl->AddRectFilled(ImVec2(center.x - r - c * 0.5f, center.y - r - c * 0.5f), ImVec2(center.x - r + c * 0.5f, center.y - r + c * 0.5f), col);
        dl->AddRectFilled(ImVec2(center.x + r - c * 0.5f, center.y - r - c * 0.5f), ImVec2(center.x + r + c * 0.5f, center.y - r + c * 0.5f), col);
        dl->AddRectFilled(ImVec2(center.x - r - c * 0.5f, center.y + r - c * 0.5f), ImVec2(center.x - r + c * 0.5f, center.y + r + c * 0.5f), col);
        dl->AddRectFilled(ImVec2(center.x + r - c * 0.5f, center.y + r - c * 0.5f), ImVec2(center.x + r + c * 0.5f, center.y + r + c * 0.5f), col);
    }

    inline void DrawGizmoSpaceIcon(ImDrawList* dl, ImVec2 pos, float size, bool isWorld) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        if (isWorld) {
            float r = size * 0.38f;
            ImU32 col = IM_COL32(110, 195, 245, 240);
            dl->AddCircle(c, r, col, 16, 1.3f);
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, 1.1f);
            dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), col, 1.1f);
        } else {
            float d = size * 0.30f;
            ImU32 col = IM_COL32(235, 185, 85, 245);
            dl->AddQuad(ImVec2(c.x, c.y - d), ImVec2(c.x + d, c.y), ImVec2(c.x, c.y + d), ImVec2(c.x - d, c.y), col, 1.4f);
            dl->AddCircleFilled(c, 1.8f, col);
        }
    }

    inline void DrawSnapIcon(ImDrawList* dl, ImVec2 pos, float size, bool active) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float r = size * 0.30f;
        ImU32 col = active ? IM_COL32(82, 165, 255, 255) : IM_COL32(165, 172, 188, 220);
        // Horseshoe magnet facing down
        dl->PathArcTo(ImVec2(c.x, c.y - size * 0.04f), r, 3.14159f, 6.28318f, 12);
        dl->PathStroke(col, 0, std::max(1.8f, size * 0.14f));
        float t = std::max(1.8f, size * 0.14f);
        dl->AddLine(ImVec2(c.x - r, c.y - size * 0.04f), ImVec2(c.x - r, c.y + r * 0.85f), col, t);
        dl->AddLine(ImVec2(c.x + r, c.y - size * 0.04f), ImVec2(c.x + r, c.y + r * 0.85f), col, t);
        dl->AddLine(ImVec2(c.x - r, c.y + r * 0.55f), ImVec2(c.x - r, c.y + r * 0.88f), IM_COL32(240, 244, 250, 255), t);
        dl->AddLine(ImVec2(c.x + r, c.y + r * 0.55f), ImVec2(c.x + r, c.y + r * 0.88f), IM_COL32(240, 244, 250, 255), t);
    }

    inline void DrawEyeIcon(ImDrawList* dl, ImVec2 pos, float size, bool visible) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float rx = size * 0.42f;
        float ry = size * 0.25f;
        ImU32 col = visible ? IM_COL32(205, 212, 226, 235) : IM_COL32(105, 112, 128, 175);
        dl->AddBezierCubic(ImVec2(c.x - rx, c.y), ImVec2(c.x - rx * 0.4f, c.y - ry * 1.4f), ImVec2(c.x + rx * 0.4f, c.y - ry * 1.4f), ImVec2(c.x + rx, c.y), col, 1.3f);
        dl->AddBezierCubic(ImVec2(c.x - rx, c.y), ImVec2(c.x - rx * 0.4f, c.y + ry * 1.4f), ImVec2(c.x + rx * 0.4f, c.y + ry * 1.4f), ImVec2(c.x + rx, c.y), col, 1.3f);
        if (visible) {
            dl->AddCircleFilled(c, size * 0.14f, col);
        } else {
            dl->AddLine(ImVec2(c.x - rx * 0.8f, c.y + ry * 1.1f), ImVec2(c.x + rx * 0.8f, c.y - ry * 1.1f), IM_COL32(190, 95, 95, 220), 1.4f);
        }
    }

    // =========================================================================
    // Entity & Component Multi-Color Vector Icons (13-16px crisp silhouettes)
    // =========================================================================

    inline void DrawCameraIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        float pad = size * 0.12f;
        ImVec2 bMin(pos.x + pad, pos.y + size * 0.26f);
        ImVec2 bMax(pos.x + size * 0.70f, pos.y + size * 0.78f);
        dl->AddRectFilled(bMin, bMax, IM_COL32(72, 162, 248, 255), 2.0f);
        dl->AddRect(bMin, bMax, IM_COL32(190, 226, 255, 210), 2.0f, 0, 1.0f);
        dl->AddTriangleFilled(
            ImVec2(pos.x + size * 0.68f, pos.y + size * 0.52f),
            ImVec2(pos.x + size - pad, pos.y + size * 0.27f),
            ImVec2(pos.x + size - pad, pos.y + size * 0.77f),
            IM_COL32(120, 198, 255, 255));
        dl->AddCircleFilled(ImVec2(pos.x + size * 0.34f, pos.y + size * 0.52f), size * 0.11f, IM_COL32(25, 42, 65, 220));
    }

    inline void DrawLightIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float rCore = size * 0.21f;
        float rIn = size * 0.31f;
        float rOut = size * 0.45f;
        ImU32 rayCol = IM_COL32(250, 212, 82, 245);
        for (int i = 0; i < 8; ++i) {
            float ang = i * 0.785398f;
            dl->AddLine(
                ImVec2(c.x + std::cos(ang) * rIn, c.y + std::sin(ang) * rIn),
                ImVec2(c.x + std::cos(ang) * rOut, c.y + std::sin(ang) * rOut),
                rayCol, 1.4f);
        }
        dl->AddCircleFilled(c, rCore, IM_COL32(255, 234, 130, 255));
        dl->AddCircle(c, rCore, IM_COL32(235, 165, 35, 255), 12, 1.1f);
    }

    inline void DrawMeshIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float rx = size * 0.38f;
        float ry = size * 0.21f;
        float h = size * 0.26f;
        ImVec2 top(c.x, c.y - h - ry * 0.5f);
        ImVec2 topR(c.x + rx, c.y - ry * 0.5f);
        ImVec2 mid(c.x, c.y + ry * 0.35f);
        ImVec2 topL(c.x - rx, c.y - ry * 0.5f);
        ImVec2 botL(c.x - rx, c.y + h);
        ImVec2 bot(c.x, c.y + h + ry * 0.65f);
        ImVec2 botR(c.x + rx, c.y + h);

        dl->AddQuadFilled(top, topR, mid, topL, IM_COL32(118, 224, 246, 255));
        dl->AddQuadFilled(topL, mid, bot, botL, IM_COL32(62, 178, 212, 255));
        dl->AddQuadFilled(mid, topR, botR, bot, IM_COL32(42, 136, 174, 255));
        dl->AddLine(topL, mid, IM_COL32(215, 248, 255, 180), 1.0f);
        dl->AddLine(mid, topR, IM_COL32(215, 248, 255, 180), 1.0f);
        dl->AddLine(mid, bot, IM_COL32(215, 248, 255, 180), 1.0f);
    }

    inline void DrawAudioIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImU32 col = IM_COL32(170, 118, 248, 255);
        dl->AddRectFilled(ImVec2(pos.x + size * 0.14f, pos.y + size * 0.36f), ImVec2(pos.x + size * 0.36f, pos.y + size * 0.64f), col, 1.0f);
        dl->AddTriangleFilled(
            ImVec2(pos.x + size * 0.32f, pos.y + size * 0.36f),
            ImVec2(pos.x + size * 0.32f, pos.y + size * 0.64f),
            ImVec2(pos.x + size * 0.56f, pos.y + size * 0.18f), col);
        dl->AddTriangleFilled(
            ImVec2(pos.x + size * 0.32f, pos.y + size * 0.64f),
            ImVec2(pos.x + size * 0.56f, pos.y + size * 0.82f),
            ImVec2(pos.x + size * 0.56f, pos.y + size * 0.18f), col);
        ImVec2 arcCenter(pos.x + size * 0.54f, pos.y + size * 0.50f);
        dl->PathArcTo(arcCenter, size * 0.22f, -0.78f, 0.78f, 8);
        dl->PathStroke(IM_COL32(205, 170, 255, 245), 0, 1.3f);
        dl->PathArcTo(arcCenter, size * 0.36f, -0.82f, 0.82f, 8);
        dl->PathStroke(IM_COL32(180, 138, 248, 200), 0, 1.2f);
    }

    inline void DrawUIIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        float pad = size * 0.13f;
        dl->AddRectFilled(ImVec2(pos.x + pad, pos.y + pad), ImVec2(pos.x + size - pad, pos.y + size - pad), IM_COL32(217, 91, 181, 45), 2.0f);
        dl->AddRect(ImVec2(pos.x + pad, pos.y + pad), ImVec2(pos.x + size - pad, pos.y + size - pad), IM_COL32(230, 118, 198, 255), 2.0f, 0, 1.3f);
        dl->AddRectFilled(ImVec2(pos.x + pad + 2.0f, pos.y + pad + 2.0f), ImVec2(pos.x + size - pad - 2.0f, pos.y + pad + size * 0.24f), IM_COL32(236, 136, 208, 245), 1.0f);
        dl->AddRectFilled(ImVec2(pos.x + pad + 2.0f, pos.y + size * 0.52f), ImVec2(pos.x + size * 0.56f, pos.y + size - pad - 2.0f), IM_COL32(205, 110, 178, 200), 1.0f);
    }

    inline void DrawVFXIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.48f, pos.y + size * 0.52f);
        float r = size * 0.34f;
        ImU32 flame = IM_COL32(246, 142, 48, 255);
        dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r * 0.72f, c.y + r * 0.1f), ImVec2(c.x - r * 0.72f, c.y + r * 0.1f), flame);
        dl->AddTriangleFilled(ImVec2(c.x, c.y + r), ImVec2(c.x - r * 0.72f, c.y - r * 0.1f), ImVec2(c.x + r * 0.72f, c.y - r * 0.1f), flame);
        dl->AddCircleFilled(c, size * 0.12f, IM_COL32(255, 228, 150, 255));
        dl->AddCircleFilled(ImVec2(pos.x + size * 0.80f, pos.y + size * 0.24f), size * 0.08f, IM_COL32(255, 195, 92, 240));
    }

    inline void DrawPhysicsIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        float pad = size * 0.15f;
        ImVec2 mn(pos.x + pad, pos.y + pad);
        ImVec2 mx(pos.x + size - pad, pos.y + size - pad);
        dl->AddRectFilled(mn, mx, IM_COL32(76, 198, 118, 45), 2.5f);
        dl->AddRect(mn, mx, IM_COL32(84, 214, 128, 255), 2.5f, 0, 1.4f);
        dl->AddLine(ImVec2(mn.x, (mn.y + mx.y) * 0.5f), ImVec2(mx.x, (mn.y + mx.y) * 0.5f), IM_COL32(84, 214, 128, 175), 1.0f);
        dl->AddLine(ImVec2((mn.x + mx.x) * 0.5f, mn.y), ImVec2((mn.x + mx.x) * 0.5f, mx.y), IM_COL32(84, 214, 128, 175), 1.0f);
    }

    inline void DrawScriptIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        float pad = size * 0.14f;
        dl->AddRectFilled(ImVec2(pos.x + pad, pos.y + pad), ImVec2(pos.x + size - pad, pos.y + size - pad), IM_COL32(95, 150, 215, 45), 2.0f);
        dl->AddRect(ImVec2(pos.x + pad, pos.y + pad), ImVec2(pos.x + size - pad, pos.y + size - pad), IM_COL32(126, 180, 238, 255), 2.0f, 0, 1.2f);
        dl->AddLine(ImVec2(pos.x + size * 0.28f, pos.y + size * 0.36f), ImVec2(pos.x + size * 0.72f, pos.y + size * 0.36f), IM_COL32(150, 204, 255, 255), 1.3f);
        dl->AddLine(ImVec2(pos.x + size * 0.28f, pos.y + size * 0.54f), ImVec2(pos.x + size * 0.62f, pos.y + size * 0.54f), IM_COL32(150, 204, 255, 220), 1.3f);
        dl->AddLine(ImVec2(pos.x + size * 0.28f, pos.y + size * 0.71f), ImVec2(pos.x + size * 0.50f, pos.y + size * 0.71f), IM_COL32(150, 204, 255, 200), 1.3f);
    }

    inline void DrawReflectionPlaneIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float rx = size * 0.38f;
        float ry = size * 0.24f;
        dl->AddQuadFilled(
            ImVec2(c.x, c.y - ry), ImVec2(c.x + rx, c.y),
            ImVec2(c.x, c.y + ry), ImVec2(c.x - rx, c.y),
            IM_COL32(90, 215, 245, 195));
        dl->AddQuad(
            ImVec2(c.x, c.y - ry), ImVec2(c.x + rx, c.y),
            ImVec2(c.x, c.y + ry), ImVec2(c.x - rx, c.y),
            IM_COL32(180, 242, 255, 255), 1.2f);
        dl->AddCircleFilled(ImVec2(c.x, c.y - size * 0.26f), size * 0.11f, IM_COL32(205, 248, 255, 255));
    }

    inline void DrawMaterialBallIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float r = size * 0.38f;
        dl->AddCircleFilled(c, r, IM_COL32(45, 181, 103, 255));
        dl->AddCircleFilled(ImVec2(c.x - r * 0.28f, c.y - r * 0.28f), r * 0.36f, IM_COL32(142, 240, 182, 230));
        dl->AddCircle(c, r, IM_COL32(180, 245, 205, 220), 16, 1.1f);
    }

    inline void DrawAtmosphereIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.52f);
        float r = size * 0.34f;
        dl->AddCircleFilled(c, r * 0.72f, IM_COL32(95, 185, 255, 210));
        dl->AddCircle(c, r, IM_COL32(150, 215, 255, 245), 16, 1.2f);
        dl->AddLine(ImVec2(c.x - r * 1.1f, c.y + r * 0.5f), ImVec2(c.x + r * 1.1f, c.y + r * 0.5f), IM_COL32(210, 236, 255, 220), 1.2f);
    }

    inline void DrawAnimatorIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float r = size * 0.36f;
        dl->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), IM_COL32(228, 174, 62, 255));
        dl->AddQuad(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), IM_COL32(255, 224, 150, 255), 1.1f);
    }

    inline void DrawDefaultEntityIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        float rx = size * 0.34f;
        float ry = size * 0.19f;
        float h = size * 0.23f;
        ImVec2 top(c.x, c.y - h - ry * 0.4f);
        ImVec2 topR(c.x + rx, c.y - ry * 0.4f);
        ImVec2 mid(c.x, c.y + ry * 0.3f);
        ImVec2 topL(c.x - rx, c.y - ry * 0.4f);
        ImVec2 botL(c.x - rx, c.y + h);
        ImVec2 bot(c.x, c.y + h + ry * 0.55f);
        ImVec2 botR(c.x + rx, c.y + h);

        dl->AddQuadFilled(top, topR, mid, topL, IM_COL32(170, 180, 198, 255));
        dl->AddQuadFilled(topL, mid, bot, botL, IM_COL32(128, 138, 156, 255));
        dl->AddQuadFilled(mid, topR, botR, bot, IM_COL32(98, 106, 122, 255));
    }

    inline void DrawDecalIcon(ImDrawList* dl, ImVec2 pos, float size) {
        if (!dl) return;
        const float pad = size * 0.16f;
        const ImVec2 bmin(pos.x + pad, pos.y + pad);
        const ImVec2 bmax(pos.x + size - pad, pos.y + size - pad * 1.45f);
        dl->AddRectFilled(bmin, bmax, IM_COL32(64, 188, 224, 52), 2.0f);
        dl->AddRect(bmin, bmax, IM_COL32(72, 210, 245, 255), 2.0f, 0, 1.4f);
        const float cx = pos.x + size * 0.5f;
        const float arrowTop = pos.y + size * 0.40f;
        const float arrowBot = pos.y + size * 0.88f;
        dl->AddLine(ImVec2(cx, arrowTop), ImVec2(cx, arrowBot), IM_COL32(250, 196, 84, 255), std::max(1.5f, size * 0.10f));
        dl->AddTriangleFilled(
            ImVec2(cx, arrowBot + 1.0f),
            ImVec2(cx - size * 0.16f, arrowBot - size * 0.18f),
            ImVec2(cx + size * 0.16f, arrowBot - size * 0.18f),
            IM_COL32(250, 196, 84, 255));
    }

    inline void DrawEntityVectorIcon(ImDrawList* dl, ImVec2 pos, float size, Entity entity) {
        if (!dl || !entity) return;

        if (entity.HasComponent<CameraComponent>()) {
            DrawCameraIcon(dl, pos, size);
        } else if (entity.HasComponent<DirectionalLightComponent>() || entity.HasComponent<PointLightComponent>() ||
                   entity.HasComponent<SpotLightComponent>() || entity.HasComponent<RectLightComponent>()) {
            DrawLightIcon(dl, pos, size);
        } else if (entity.HasComponent<DecalVolumeComponent>()) {
            DrawDecalIcon(dl, pos, size);
        } else if (entity.HasComponent<ReflectionProbeComponent>() || entity.HasComponent<PlanarReflectionComponent>()) {
            DrawReflectionPlaneIcon(dl, pos, size);
        } else if (entity.HasComponent<SkyboxComponent>() || entity.HasComponent<VolumetricFogComponent>() ||
                   entity.HasComponent<DDGIProbeGridComponent>()) {
            DrawAtmosphereIcon(dl, pos, size);
        } else if (entity.HasComponent<UICanvasComponent>()) {
            DrawUIIcon(dl, pos, size);
        } else if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) {
            DrawAudioIcon(dl, pos, size);
        } else if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) {
            DrawVFXIcon(dl, pos, size);
        } else if (entity.HasComponent<AnimatorComponent>() || entity.HasComponent<SkeletalMeshComponent>()) {
            DrawAnimatorIcon(dl, pos, size);
        } else if (entity.HasComponent<MeshInstance3D>()) {
            DrawMeshIcon(dl, pos, size);
        } else if (entity.HasComponent<RigidBodyComponent>() || entity.HasComponent<CharacterControllerComponent>()) {
            DrawPhysicsIcon(dl, pos, size);
        } else if (entity.HasComponent<ScriptStackComponent>()) {
            DrawScriptIcon(dl, pos, size);
        } else {
            DrawDefaultEntityIcon(dl, pos, size);
        }
    }

    inline void DrawComponentVectorIcon(ImDrawList* dl, ImVec2 pos, float size, const std::string& name) {
        if (!dl) return;
        const std::string lower = detail::ToLowerCopy(name);
        if (lower.find("transform") != std::string::npos && lower.find("rect") == std::string::npos) {
            DrawTransformIcon(dl, pos, size);
        } else if (lower.find("camera") != std::string::npos) {
            DrawCameraIcon(dl, pos, size);
        } else if (lower.find("light") != std::string::npos) {
            DrawLightIcon(dl, pos, size);
        } else if (lower.find("decal") != std::string::npos) {
            DrawDecalIcon(dl, pos, size);
        } else if (lower.find("planar") != std::string::npos || lower.find("reflection") != std::string::npos) {
            DrawReflectionPlaneIcon(dl, pos, size);
        } else if (lower.find("sky") != std::string::npos || lower.find("fog") != std::string::npos ||
                   lower.find("ddgi") != std::string::npos || lower.find("atmosphere") != std::string::npos) {
            DrawAtmosphereIcon(dl, pos, size);
        } else if (lower.find("material") != std::string::npos) {
            DrawMaterialBallIcon(dl, pos, size);
        } else if (lower.find("anim") != std::string::npos || lower.find("skeletal") != std::string::npos) {
            DrawAnimatorIcon(dl, pos, size);
        } else if (lower.find("mesh") != std::string::npos) {
            DrawMeshIcon(dl, pos, size);
        } else if (lower.find("audio") != std::string::npos) {
            DrawAudioIcon(dl, pos, size);
        } else if (lower.find("ui") != std::string::npos || lower.find("canvas") != std::string::npos ||
                   lower.find("recttransform") != std::string::npos) {
            DrawUIIcon(dl, pos, size);
        } else if (lower.find("particle") != std::string::npos || lower.find("vfx") != std::string::npos) {
            DrawVFXIcon(dl, pos, size);
        } else if (lower.find("physics") != std::string::npos || lower.find("body") != std::string::npos ||
                   lower.find("collid") != std::string::npos || lower.find("character") != std::string::npos) {
            DrawPhysicsIcon(dl, pos, size);
        } else if (lower.find("script") != std::string::npos) {
            DrawScriptIcon(dl, pos, size);
        } else {
            DrawDefaultEntityIcon(dl, pos, size);
        }
    }

    // =========================================================================
    // Asset Type & Console Severity Vector Icons
    // =========================================================================

    inline void DrawFolderVectorIcon(ImDrawList* dl, ImVec2 pos, float size, bool open = false, ImU32 color = IM_COL32(212, 164, 74, 255)) {
        if (!dl) return;
        float w = size;
        float h = size * 0.78f;
        float topY = pos.y + size * 0.14f;
        dl->AddRectFilled(ImVec2(pos.x + w * 0.06f, topY), ImVec2(pos.x + w * 0.44f, topY + h * 0.30f), color, 2.0f);
        dl->AddRectFilled(ImVec2(pos.x + w * 0.06f, topY + h * 0.16f), ImVec2(pos.x + w * 0.94f, topY + h), color, 2.5f);
        if (open) {
            dl->AddRectFilled(ImVec2(pos.x + w * 0.10f, topY + h * 0.36f), ImVec2(pos.x + w * 0.90f, topY + h * 0.96f), IM_COL32(236, 192, 102, 255), 2.0f);
        }
    }

    inline void DrawAssetTypeVectorIcon(ImDrawList* dl, ImVec2 pos, float size, const std::string& assetTypeOrExt) {
        if (!dl) return;
        const std::string k = detail::ToLowerCopy(assetTypeOrExt);
        if (k.find("folder") != std::string::npos || k == "dir" || k == "directory") {
            DrawFolderVectorIcon(dl, pos, size, false);
        } else if (k.find("material") != std::string::npos || k == ".kitemat" || k == "mat") {
            DrawMaterialBallIcon(dl, pos, size);
        } else if (k.find("mesh") != std::string::npos || k.find("model") != std::string::npos ||
                   k == ".obj" || k == ".fbx" || k == ".gltf" || k == ".glb" || k == ".kitemesh") {
            DrawMeshIcon(dl, pos, size);
        } else if (k.find("audio") != std::string::npos || k == ".wav" || k == ".ogg" || k == ".mp3") {
            DrawAudioIcon(dl, pos, size);
        } else if (k.find("vfx") != std::string::npos || k.find("particle") != std::string::npos) {
            DrawVFXIcon(dl, pos, size);
        } else if (k.find("ui") != std::string::npos) {
            DrawUIIcon(dl, pos, size);
        } else if (k.find("anim") != std::string::npos || k == ".kiteanim") {
            DrawAnimatorIcon(dl, pos, size);
        } else if (k.find("scene") != std::string::npos || k == ".kitescene") {
            DrawAtmosphereIcon(dl, pos, size);
        } else if (k.find("shader") != std::string::npos || k.find("script") != std::string::npos ||
                   k == ".hlsl" || k == ".lua" || k == ".cpp" || k == ".hpp" || k == ".json") {
            DrawScriptIcon(dl, pos, size);
        } else if (k.find("texture") != std::string::npos || k.find("image") != std::string::npos ||
                   k == ".png" || k == ".jpg" || k == ".jpeg" || k == ".tga" || k == ".dds" || k == ".hdr") {
            float pad = size * 0.14f;
            dl->AddRectFilled(ImVec2(pos.x + pad, pos.y + pad), ImVec2(pos.x + size - pad, pos.y + size - pad), IM_COL32(217, 75, 92, 65), 2.0f);
            dl->AddRect(ImVec2(pos.x + pad, pos.y + pad), ImVec2(pos.x + size - pad, pos.y + size - pad), IM_COL32(235, 96, 112, 255), 2.0f, 0, 1.3f);
            dl->AddCircleFilled(ImVec2(pos.x + size * 0.36f, pos.y + size * 0.38f), size * 0.09f, IM_COL32(255, 200, 120, 255));
            dl->AddTriangleFilled(
                ImVec2(pos.x + pad + 1.5f, pos.y + size - pad - 1.5f),
                ImVec2(pos.x + size * 0.48f, pos.y + size * 0.48f),
                ImVec2(pos.x + size * 0.72f, pos.y + size - pad - 1.5f), IM_COL32(235, 110, 126, 220));
        } else {
            DrawDefaultEntityIcon(dl, pos, size);
        }
    }

    // severity: 0=Info, 1=Warning, 2=Error
    inline void DrawLogSeverityIcon(ImDrawList* dl, ImVec2 pos, float size, int severity) {
        if (!dl) return;
        ImVec2 c(pos.x + size * 0.5f, pos.y + size * 0.5f);
        if (severity == 2) {
            float r = size * 0.40f;
            dl->AddCircleFilled(c, r, EditorTheme::ToU32(EditorTheme::ErrorRed));
            float k = r * 0.46f;
            dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), IM_COL32(255, 255, 255, 245), 1.6f);
            dl->AddLine(ImVec2(c.x + k, c.y - k), ImVec2(c.x - k, c.y + k), IM_COL32(255, 255, 255, 245), 1.6f);
        } else if (severity == 1) {
            float r = size * 0.42f;
            dl->AddTriangleFilled(
                ImVec2(c.x, c.y - r),
                ImVec2(c.x + r * 0.95f, c.y + r * 0.85f),
                ImVec2(c.x - r * 0.95f, c.y + r * 0.85f),
                EditorTheme::ToU32(EditorTheme::WarningAmber));
            dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.25f), IM_COL32(24, 24, 28, 255), 1.7f);
            dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.55f), 1.1f, IM_COL32(24, 24, 28, 255));
        } else {
            float r = size * 0.40f;
            dl->AddCircleFilled(c, r, EditorTheme::ToU32(EditorTheme::InfoBlue));
            dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.36f), 1.15f, IM_COL32(255, 255, 255, 245));
            dl->AddLine(ImVec2(c.x, c.y - r * 0.08f), ImVec2(c.x, c.y + r * 0.45f), IM_COL32(255, 255, 255, 245), 1.7f);
        }
    }

} // namespace Kite::UIIcons
