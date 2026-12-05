#include <Kite/CurveEditorWidget.hpp>
#include <imgui.h>
#include <algorithm>
#include <vector>
#include <cmath>
#include <string>
#include <unordered_map>

namespace Kite {

    namespace {
        struct CurveWidgetState {
            int ActiveHandle = -1;
        };

        struct AnimFloatCurveWidgetState {
            int SelectedKey = -1;
            int ActiveKey = -1;
            int ActiveTangent = 0; // 0 = keyframe diamond, -1 = inTangent, +1 = outTangent
            bool Dragging = false;
            bool HadMotion = false;
        };

        struct GradientWidgetState {
            int SelectedColorKey = -1;
            int SelectedAlphaKey = -1;
            bool ActiveTrackIsAlpha = false;
        };

        static std::unordered_map<ImGuiID, CurveWidgetState> s_CurveStates;
        static std::unordered_map<ImGuiID, AnimFloatCurveWidgetState> s_AnimCurveStates;
        static std::unordered_map<ImGuiID, GradientWidgetState> s_GradientStates;
    }

    bool CurveEditorWidget::DrawCurveEditor(const char* label, FloatCurve& curve, float height) {
        bool modified = false;

        ImGuiID widgetId = ImGui::GetID(label);
        CurveWidgetState& state = s_CurveStates[widgetId];

        ImGui::PushID(label);
        ImGui::Text("%s", label);
        ImGui::SameLine();

        // Preset shortcuts
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 2));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3, 2));
        if (ImGui::SmallButton("Lin")) {
            curve.SetLinear(1.0f, 0.0f);
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("EaseIn")) {
            curve.SetEaseIn(1.0f, 0.0f);
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("EaseOut")) {
            curve.SetEaseOut(1.0f, 0.0f);
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("EaseInOut")) {
            curve.SetEaseInOut(1.0f, 0.0f);
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Bell")) {
            curve.SetBell(0.0f, 1.0f, 0.0f);
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Flat")) {
            curve.SetConstant(1.0f);
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) {
            curve.SetLinear(1.0f, 0.0f);
            modified = true;
        }
        ImGui::PopStyleVar(2);

        float width = ImGui::GetContentRegionAvail().x;
        if (width < 50.0f) width = 50.0f;

        ImVec2 canvasPos = ImGui::GetCursorScreenPos();
        ImVec2 canvasSize = ImVec2(width, height);
        ImDrawList* drawList = ImGui::GetWindowDrawList();

        // Background
        ImVec2 p0 = canvasPos;
        ImVec2 p1 = ImVec2(p0.x + canvasSize.x, p0.y + canvasSize.y);
        drawList->AddRectFilled(p0, p1, IM_COL32(20, 22, 26, 255), 4.0f);
        drawList->AddRect(p0, p1, IM_COL32(50, 55, 65, 255), 4.0f);

        // Grid lines (horizontal: 0.25, 0.5, 0.75; vertical: 0.25, 0.5, 0.75)
        for (float g = 0.25f; g <= 0.75f; g += 0.25f) {
            float y = p1.y - g * canvasSize.y;
            drawList->AddLine(ImVec2(p0.x, y), ImVec2(p1.x, y), IM_COL32(35, 40, 48, 180));
            float x = p0.x + g * canvasSize.x;
            drawList->AddLine(ImVec2(x, p0.y), ImVec2(x, p1.y), IM_COL32(35, 40, 48, 180));
        }

        // Invisible button to capture mouse interaction
        ImGui::InvisibleButton("##CurveCanvas", canvasSize);
        bool isHovered = ImGui::IsItemHovered();

        auto ValueToScreen = [&](const glm::vec2& pt) -> ImVec2 {
            float sx = p0.x + std::clamp(pt.x, 0.0f, 1.0f) * canvasSize.x;
            float sy = p1.y - std::clamp(pt.y, 0.0f, 1.0f) * canvasSize.y;
            return ImVec2(sx, sy);
        };

        auto ScreenToValue = [&](const ImVec2& s) -> glm::vec2 {
            float vx = (canvasSize.x > 0.0f) ? (s.x - p0.x) / canvasSize.x : 0.0f;
            float vy = (canvasSize.y > 0.0f) ? (p1.y - s.y) / canvasSize.y : 0.0f;
            return glm::vec2(std::clamp(vx, 0.0f, 1.0f), std::clamp(vy, 0.0f, 1.0f));
        };

        ImVec2 sp0 = ValueToScreen(curve.P0);
        ImVec2 sp1 = ValueToScreen(curve.P1);
        ImVec2 sp2 = ValueToScreen(curve.P2);
        ImVec2 sp3 = ValueToScreen(curve.P3);

        // Tangent handles lines
        drawList->AddLine(sp0, sp1, IM_COL32(200, 180, 50, 160), 1.0f);
        drawList->AddLine(sp3, sp2, IM_COL32(200, 180, 50, 160), 1.0f);

        // Polyline curve preview
        const int numSegments = 32;
        ImVec2 polyPoints[numSegments + 1];
        for (int i = 0; i <= numSegments; ++i) {
            float t = static_cast<float>(i) / static_cast<float>(numSegments);
            float v = curve.Evaluate(t);
            polyPoints[i] = ValueToScreen(glm::vec2(t, v));
        }
        drawList->AddPolyline(polyPoints, numSegments + 1, IM_COL32(60, 200, 255, 255), false, 2.0f);

        // Control point handles interaction
        ImVec2 mousePos = ImGui::GetIO().MousePos;

        if (ImGui::IsMouseClicked(0) && isHovered) {
            state.ActiveHandle = -1;
            auto CheckHandle = [&](const ImVec2& hp, int idx) {
                float distSq = (hp.x - mousePos.x) * (hp.x - mousePos.x) + (hp.y - mousePos.y) * (hp.y - mousePos.y);
                if (distSq <= 100.0f) state.ActiveHandle = idx;
            };
            CheckHandle(sp0, 0);
            if (state.ActiveHandle == -1) CheckHandle(sp1, 1);
            if (state.ActiveHandle == -1) CheckHandle(sp2, 2);
            if (state.ActiveHandle == -1) CheckHandle(sp3, 3);
        }

        if (ImGui::IsMouseReleased(0)) {
            state.ActiveHandle = -1;
        }

        if (state.ActiveHandle >= 0 && ImGui::IsMouseDragging(0)) {
            glm::vec2 val = ScreenToValue(mousePos);
            curve.Type = CurveType::CubicBezier;
            if (state.ActiveHandle == 0) {
                curve.P0.y = val.y;
            } else if (state.ActiveHandle == 1) {
                curve.P1 = val;
            } else if (state.ActiveHandle == 2) {
                curve.P2 = val;
            } else if (state.ActiveHandle == 3) {
                curve.P3.y = val.y;
            }
            modified = true;
        }

        // Draw handle dots
        auto DrawHandle = [&](const ImVec2& pt, ImU32 col, bool isCtrl) {
            drawList->AddCircleFilled(pt, isCtrl ? 4.0f : 5.0f, col);
            drawList->AddCircle(pt, isCtrl ? 4.0f : 5.0f, IM_COL32(255, 255, 255, 220), 0, 1.2f);
        };

        DrawHandle(sp0, IM_COL32(50, 220, 100, 255), false);
        DrawHandle(sp1, IM_COL32(240, 200, 60, 255), true);
        DrawHandle(sp2, IM_COL32(240, 200, 60, 255), true);
        DrawHandle(sp3, IM_COL32(230, 80, 80, 255), false);

        // Numeric entry row for control points
        ImGui::PushItemWidth(70.0f);
        if (ImGui::DragFloat("P0 Y", &curve.P0.y, 0.01f, 0.0f, 1.0f, "%.2f")) {
            curve.Type = CurveType::CubicBezier;
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::DragFloat2("P1 (T,V)", &curve.P1.x, 0.01f, 0.0f, 1.0f, "%.2f")) {
            curve.P1 = glm::clamp(curve.P1, glm::vec2(0.0f), glm::vec2(1.0f));
            curve.Type = CurveType::CubicBezier;
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::DragFloat2("P2 (T,V)", &curve.P2.x, 0.01f, 0.0f, 1.0f, "%.2f")) {
            curve.P2 = glm::clamp(curve.P2, glm::vec2(0.0f), glm::vec2(1.0f));
            curve.Type = CurveType::CubicBezier;
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::DragFloat("P3 Y", &curve.P3.y, 0.01f, 0.0f, 1.0f, "%.2f")) {
            curve.Type = CurveType::CubicBezier;
            modified = true;
        }
        ImGui::PopItemWidth();

        if (modified)
            curve.Keyframes
                .clear(); // Editing a Bezier control explicitly switches away from keyed interpolation.
        if (ImGui::TreeNode("Linear Keyframes")) {
            ImGui::TextWrapped("Keys override Bezier interpolation. Editing a Bezier control switches back.");
            if (ImGui::SmallButton("Add Key")) {
                float value = curve.Evaluate(0.5f);
                curve.Keyframes.push_back({0.5f, value});
                modified = true;
            }
            for (size_t i = 0; i < curve.Keyframes.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                auto &key = curve.Keyframes[i];
                modified |= ImGui::SliderFloat("Time", &key.Time, 0, 1);
                modified |= ImGui::DragFloat("Value", &key.Value, 0.01f);
                bool remove = ImGui::SmallButton("Remove Key");
                ImGui::PopID();
                if (remove) {
                    curve.Keyframes.erase(curve.Keyframes.begin() + i);
                    modified = true;
                    break;
                }
            }
            if (modified)
                std::stable_sort(curve.Keyframes.begin(), curve.Keyframes.end(),
                                 [](const auto &x, const auto &y) { return x.Time < y.Time; });
            ImGui::TreePop();
        }

        ImGui::PopID();
        return modified;
    }

    AnimationCurveEditResult CurveEditorWidget::DrawAnimationFloatCurve(
        const char* label,
        AnimationFloatCurve& curve,
        float duration,
        float currentTime,
        float height,
        bool snapToFrames,
        float frameRate,
        int* inOutSelectedKey) {
        AnimationCurveEditResult result;
        const float safeDur = std::max(0.001f, duration);
        const float safeFps = std::max(1.0f, frameRate);
        constexpr float kCollisionEps = 1e-4f;

        ImGui::PushID(label);
        const ImGuiID widgetId = ImGui::GetID("##AnimFloatCurveCanvas");
        AnimFloatCurveWidgetState& state = s_AnimCurveStates[widgetId];
        if (inOutSelectedKey) {
            state.SelectedKey = *inOutSelectedKey;
        }
        if (state.SelectedKey >= static_cast<int>(curve.Keys.size())) {
            state.SelectedKey = curve.Keys.empty() ? -1 : static_cast<int>(curve.Keys.size()) - 1;
        }
        if (state.ActiveKey >= static_cast<int>(curve.Keys.size())) {
            state.ActiveKey = -1;
            state.Dragging = false;
            state.HadMotion = false;
        }

        // Compute Y value bounds across keys with comfortable vertical padding
        float minVal = 0.0f;
        float maxVal = 1.0f;
        if (!curve.Keys.empty()) {
            minVal = maxVal = curve.Keys.front().Value;
            for (const auto& k : curve.Keys) {
                minVal = std::min(minVal, k.Value);
                maxVal = std::max(maxVal, k.Value);
            }
            const float span = maxVal - minVal;
            if (span < 1e-3f) {
                minVal -= 0.5f;
                maxVal += 0.5f;
            } else {
                const float pad = span * 0.15f;
                minVal -= pad;
                maxVal += pad;
            }
        } else {
            minVal = -0.1f;
            maxVal = 1.1f;
        }

        const float width = std::max(80.0f, ImGui::GetContentRegionAvail().x);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 canvasSize(width, std::max(60.0f, height));
        const ImVec2 p1(p0.x + canvasSize.x, p0.y + canvasSize.y);
        ImDrawList* drawList = ImGui::GetWindowDrawList();

        drawList->AddRectFilled(p0, p1, IM_COL32(18, 20, 26, 255), 4.0f);
        drawList->AddRect(p0, p1, IM_COL32(55, 62, 74, 255), 4.0f);

        auto TimeValueToScreen = [&](float t, float v) -> ImVec2 {
            const float nx = std::clamp(t / safeDur, 0.0f, 1.0f);
            const float ny = std::clamp((v - minVal) / std::max(1e-5f, maxVal - minVal), 0.0f, 1.0f);
            return ImVec2(p0.x + nx * canvasSize.x, p1.y - ny * canvasSize.y);
        };
        auto ScreenToTime = [&](float sx) -> float {
            return std::clamp(((sx - p0.x) / std::max(1.0f, canvasSize.x)) * safeDur, 0.0f, safeDur);
        };
        auto ScreenToValue = [&](float sy) -> float {
            const float ny = (p1.y - sy) / std::max(1.0f, canvasSize.y);
            return minVal + ny * (maxVal - minVal);
        };

        // Gridlines (4x4)
        for (int g = 1; g <= 3; ++g) {
            const float f = static_cast<float>(g) * 0.25f;
            const float gx = p0.x + f * canvasSize.x;
            const float gy = p1.y - f * canvasSize.y;
            drawList->AddLine(ImVec2(gx, p0.y), ImVec2(gx, p1.y), IM_COL32(36, 40, 48, 180));
            drawList->AddLine(ImVec2(p0.x, gy), ImVec2(p1.x, gy), IM_COL32(36, 40, 48, 180));
        }

        // Zero value baseline when inside range
        if (minVal <= 0.0f && maxVal >= 0.0f) {
            const float zeroY = TimeValueToScreen(0.0f, 0.0f).y;
            drawList->AddLine(ImVec2(p0.x, zeroY), ImVec2(p1.x, zeroY), IM_COL32(75, 82, 96, 180), 1.0f);
        }

        // Evaluated polyline
        constexpr int kCurveSamples = 96;
        ImVec2 poly[kCurveSamples + 1];
        for (int i = 0; i <= kCurveSamples; ++i) {
            const float t = (static_cast<float>(i) / static_cast<float>(kCurveSamples)) * safeDur;
            poly[i] = TimeValueToScreen(t, curve.Evaluate(t));
        }
        drawList->AddPolyline(poly, kCurveSamples + 1, IM_COL32(70, 200, 255, 255), ImDrawFlags_None, 2.0f);

        // Axis bounds overlay
        char rangeBuf[64];
        std::snprintf(rangeBuf, sizeof(rangeBuf), "%.2f", maxVal);
        drawList->AddText(ImVec2(p0.x + 4.0f, p0.y + 2.0f), IM_COL32(150, 160, 175, 200), rangeBuf);
        std::snprintf(rangeBuf, sizeof(rangeBuf), "%.2f", minVal);
        drawList->AddText(ImVec2(p0.x + 4.0f, p1.y - 16.0f), IM_COL32(150, 160, 175, 200), rangeBuf);

        // Playhead
        const float playheadX = TimeValueToScreen(currentTime, 0.0f).x;
        drawList->AddLine(ImVec2(playheadX, p0.y), ImVec2(playheadX, p1.y), IM_COL32(235, 75, 75, 220), 1.5f);

        ImGui::InvisibleButton("##AnimFloatCurveCanvas", canvasSize);
        const bool isHovered = ImGui::IsItemHovered();
        const ImVec2 mousePos = ImGui::GetIO().MousePos;

        // Tangent handle geometry for selected CubicSpline key
        const float handleDt = std::max(0.05f, safeDur * 0.12f);
        auto GetTangentHandlePos = [&](int keyIdx, int dir) -> ImVec2 {
            const auto& k = curve.Keys[keyIdx];
            const float slope = (dir < 0) ? k.InTangent.x : k.OutTangent.x;
            const float ht = (dir < 0) ? std::max(0.0f, k.TimeStamp - handleDt) : std::min(safeDur, k.TimeStamp + handleDt);
            const float dtUsed = std::abs(ht - k.TimeStamp);
            const float hv = k.Value + ((dir < 0) ? (-slope * dtUsed) : (slope * dtUsed));
            return TimeValueToScreen(ht, hv);
        };

        // Mouse down: hit-test selected key tangent handles first, then keyframe diamonds
        if (isHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            state.ActiveKey = -1;
            state.ActiveTangent = 0;
            state.Dragging = false;
            state.HadMotion = false;

            if (curve.Interpolation == AnimationInterpolation::CubicSpline &&
                state.SelectedKey >= 0 && state.SelectedKey < static_cast<int>(curve.Keys.size())) {
                for (int dir : {-1, 1}) {
                    const ImVec2 hp = GetTangentHandlePos(state.SelectedKey, dir);
                    const float dx = hp.x - mousePos.x;
                    const float dy = hp.y - mousePos.y;
                    if (dx * dx + dy * dy <= 64.0f) {
                        state.ActiveKey = state.SelectedKey;
                        state.ActiveTangent = dir;
                        break;
                    }
                }
            }

            if (state.ActiveKey == -1) {
                float bestDistSq = 100.0f;
                for (size_t i = 0; i < curve.Keys.size(); ++i) {
                    const ImVec2 kp = TimeValueToScreen(curve.Keys[i].TimeStamp, curve.Keys[i].Value);
                    const float dx = kp.x - mousePos.x;
                    const float dy = kp.y - mousePos.y;
                    const float d2 = dx * dx + dy * dy;
                    if (d2 <= bestDistSq) {
                        bestDistSq = d2;
                        state.ActiveKey = static_cast<int>(i);
                        state.SelectedKey = static_cast<int>(i);
                        state.ActiveTangent = 0;
                    }
                }
            }
        }

        // Mouse drag on selected key or tangent handle
        if (state.ActiveKey >= 0 && state.ActiveKey < static_cast<int>(curve.Keys.size()) &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.5f)) {
            if (!state.Dragging) {
                state.Dragging = true;
                result.DragStarted = true;
            }
            auto& key = curve.Keys[state.ActiveKey];
            if (state.ActiveTangent == 0) {
                float newT = ScreenToTime(mousePos.x);
                if (snapToFrames) {
                    newT = std::round(newT * safeFps) / safeFps;
                }
                const float minT = (state.ActiveKey > 0) ? (curve.Keys[state.ActiveKey - 1].TimeStamp + kCollisionEps) : 0.0f;
                const float maxT = (state.ActiveKey + 1 < static_cast<int>(curve.Keys.size()))
                    ? (curve.Keys[state.ActiveKey + 1].TimeStamp - kCollisionEps)
                    : safeDur;
                newT = (minT <= maxT) ? std::clamp(newT, minT, maxT) : key.TimeStamp;
                const float newV = ScreenToValue(mousePos.y);
                if (std::isfinite(newT) && std::isfinite(newV)) {
                    key.TimeStamp = newT;
                    key.Value = newV;
                    state.HadMotion = true;
                    result.Dragging = true;
                    result.Modified = true;
                }
            } else {
                const float dtMouse = (state.ActiveTangent < 0)
                    ? std::max(1e-3f, key.TimeStamp - ScreenToTime(mousePos.x))
                    : std::max(1e-3f, ScreenToTime(mousePos.x) - key.TimeStamp);
                const float vMouse = ScreenToValue(mousePos.y);
                const float slope = (state.ActiveTangent < 0)
                    ? (key.Value - vMouse) / dtMouse
                    : (vMouse - key.Value) / dtMouse;
                if (std::isfinite(slope)) {
                    if (state.ActiveTangent < 0) key.InTangent.x = std::clamp(slope, -1000.0f, 1000.0f);
                    else key.OutTangent.x = std::clamp(slope, -1000.0f, 1000.0f);
                    state.HadMotion = true;
                    result.Dragging = true;
                    result.Modified = true;
                }
            }
        }

        // Mouse release closes continuous drag transaction
        if (state.ActiveKey >= 0 && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (state.Dragging && state.HadMotion) {
                result.DragFinished = true;
            }
            state.ActiveKey = -1;
            state.ActiveTangent = 0;
            state.Dragging = false;
            state.HadMotion = false;
        }

        // Double click canvas to insert a new keyframe (rejecting time collisions)
        if (isHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && state.ActiveKey == -1) {
            float insertT = ScreenToTime(mousePos.x);
            if (snapToFrames) {
                insertT = std::clamp(std::round(insertT * safeFps) / safeFps, 0.0f, safeDur);
            }
            bool collides = false;
            for (const auto& k : curve.Keys) {
                if (std::abs(k.TimeStamp - insertT) <= kCollisionEps) {
                    collides = true;
                    break;
                }
            }
            if (collides) {
                result.Diagnostic = "Cannot insert curve key: timestamp collides with existing key.";
            } else {
                Keyframe<float> nk;
                nk.TimeStamp = insertT;
                nk.Value = curve.Evaluate(insertT);
                const auto it = std::upper_bound(curve.Keys.begin(), curve.Keys.end(), insertT,
                    [](float t, const Keyframe<float>& existing) { return t < existing.TimeStamp; });
                const int insertedIdx = static_cast<int>(it - curve.Keys.begin());
                curve.Keys.insert(it, nk);
                state.SelectedKey = insertedIdx;
                result.Modified = true;
                result.DragFinished = true;
            }
        }

        // Draw tangent handles & keyframe diamonds
        for (size_t i = 0; i < curve.Keys.size(); ++i) {
            const ImVec2 kp = TimeValueToScreen(curve.Keys[i].TimeStamp, curve.Keys[i].Value);
            const bool selected = (static_cast<int>(i) == state.SelectedKey);
            if (selected && curve.Interpolation == AnimationInterpolation::CubicSpline) {
                for (int dir : {-1, 1}) {
                    const ImVec2 hp = GetTangentHandlePos(static_cast<int>(i), dir);
                    drawList->AddLine(kp, hp, IM_COL32(235, 195, 70, 210), 1.2f);
                    drawList->AddCircleFilled(hp, 4.0f, IM_COL32(245, 205, 75, 255));
                }
            }
            const float r = selected ? 5.5f : 4.5f;
            const ImU32 fill = selected ? IM_COL32(255, 215, 70, 255) : IM_COL32(80, 215, 255, 255);
            drawList->AddQuadFilled(
                ImVec2(kp.x, kp.y - r),
                ImVec2(kp.x + r, kp.y),
                ImVec2(kp.x, kp.y + r),
                ImVec2(kp.x - r, kp.y),
                fill);
            drawList->AddQuad(
                ImVec2(kp.x, kp.y - r),
                ImVec2(kp.x + r, kp.y),
                ImVec2(kp.x, kp.y + r),
                ImVec2(kp.x - r, kp.y),
                IM_COL32(15, 18, 22, 240), 1.2f);
        }

        result.SelectedKeyIndex = state.SelectedKey;
        if (inOutSelectedKey) {
            *inOutSelectedKey = state.SelectedKey;
        }
        ImGui::PopID();
        return result;
    }

    bool CurveEditorWidget::DrawGradientEditor(const char* label, ColorGradient& gradient, float height) {
        bool modified = false;

        ImGuiID widgetId = ImGui::GetID(label);
        GradientWidgetState& state = s_GradientStates[widgetId];

        ImGui::PushID(label);
        ImGui::Text("%s", label);
        ImGui::SameLine();

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 2));
        if (ImGui::SmallButton("Reverse")) {
            for (auto& key : gradient.ColorKeys) key.Time = 1.0f - key.Time;
            for (auto& key : gradient.AlphaKeys) key.Time = 1.0f - key.Time;
            std::reverse(gradient.ColorKeys.begin(), gradient.ColorKeys.end());
            std::reverse(gradient.AlphaKeys.begin(), gradient.AlphaKeys.end());
            std::swap(gradient.StartColor, gradient.EndColor);
            state.SelectedColorKey = state.SelectedAlphaKey = -1;
            modified = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) {
            gradient.SetSimple(glm::vec4(1), glm::vec4(1));
            state.SelectedColorKey = state.SelectedAlphaKey = -1;
            modified = true;
        }
        ImGui::PopStyleVar();

        float width = ImGui::GetContentRegionAvail().x;
        if (width < 50.0f) width = 50.0f;

        const float alphaTrackHeight = 12.0f;
        const float rampHeight = height;
        const float colorTrackHeight = 12.0f;
        const float totalHeight = alphaTrackHeight + rampHeight + colorTrackHeight;

        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 pAlphaEnd = ImVec2(p0.x + width, p0.y + alphaTrackHeight);
        ImVec2 pRampStart = ImVec2(p0.x, pAlphaEnd.y);
        ImVec2 pRampEnd = ImVec2(p0.x + width, pRampStart.y + rampHeight);
        ImVec2 pColorStart = ImVec2(p0.x, pRampEnd.y);
        ImVec2 pColorEnd = ImVec2(p0.x + width, pColorStart.y + colorTrackHeight);

        ImDrawList* drawList = ImGui::GetWindowDrawList();

        // 1. Draw Alpha Track Background
        drawList->AddRectFilled(p0, pAlphaEnd, IM_COL32(30, 32, 38, 255));
        drawList->AddRect(p0, pAlphaEnd, IM_COL32(50, 55, 65, 255));

        // 2. Draw Checkerboard background for the gradient ramp
        const float checkSize = 6.0f;
        for (float y = pRampStart.y; y < pRampEnd.y; y += checkSize) {
            for (float x = pRampStart.x; x < pRampEnd.x; x += checkSize) {
                int cx = static_cast<int>((x - pRampStart.x) / checkSize);
                int cy = static_cast<int>((y - pRampStart.y) / checkSize);
                ImU32 col = ((cx + cy) % 2 == 0) ? IM_COL32(40, 40, 45, 255) : IM_COL32(60, 60, 68, 255);
                drawList->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + checkSize, pRampEnd.x), std::min(y + checkSize, pRampEnd.y)), col);
            }
        }

        // 3. Draw gradient ramp slices
        const int numSlices = 64;
        float sliceWidth = width / static_cast<float>(numSlices);
        for (int i = 0; i < numSlices; ++i) {
            float t0 = static_cast<float>(i) / static_cast<float>(numSlices);
            float t1 = static_cast<float>(i + 1) / static_cast<float>(numSlices);
            glm::vec4 c0 = gradient.Evaluate(t0);
            glm::vec4 c1 = gradient.Evaluate(t1);

            ImU32 col0 = IM_COL32(static_cast<int>(c0.r * 255), static_cast<int>(c0.g * 255), static_cast<int>(c0.b * 255), static_cast<int>(c0.a * 255));
            ImU32 col1 = IM_COL32(static_cast<int>(c1.r * 255), static_cast<int>(c1.g * 255), static_cast<int>(c1.b * 255), static_cast<int>(c1.a * 255));

            ImVec2 sp0 = ImVec2(pRampStart.x + i * sliceWidth, pRampStart.y);
            ImVec2 sp1 = ImVec2(pRampStart.x + (i + 1) * sliceWidth, pRampEnd.y);

            drawList->AddRectFilledMultiColor(sp0, sp1, col0, col1, col1, col0);
        }
        drawList->AddRect(pRampStart, pRampEnd, IM_COL32(80, 85, 95, 255), 1.0f);

        // 4. Draw Color Track Background
        drawList->AddRectFilled(pColorStart, pColorEnd, IM_COL32(30, 32, 38, 255));
        drawList->AddRect(pColorStart, pColorEnd, IM_COL32(50, 55, 65, 255));

        // 5. Draw Alpha Markers (downward pointing triangles in alpha track)
        for (size_t k = 0; k < gradient.AlphaKeys.size(); ++k) {
            float kx = p0.x + gradient.AlphaKeys[k].Time * width;
            ImVec2 tip = ImVec2(kx, pRampStart.y);
            ImVec2 tl = ImVec2(kx - 5.0f, p0.y + 1.0f);
            ImVec2 tr = ImVec2(kx + 5.0f, p0.y + 1.0f);

            float a = gradient.AlphaKeys[k].Alpha;
            int gray = static_cast<int>(a * 255.0f);
            ImU32 acol = IM_COL32(gray, gray, gray, 255);

            drawList->AddTriangleFilled(tip, tl, tr, acol);
            bool isSelected = state.ActiveTrackIsAlpha && (state.SelectedAlphaKey == static_cast<int>(k));
            drawList->AddTriangle(tip, tl, tr, isSelected ? IM_COL32(255, 220, 50, 255) : IM_COL32(0, 0, 0, 220), isSelected ? 1.5f : 1.0f);
        }

        // 6. Draw Color Markers (upward pointing triangles in color track)
        for (size_t k = 0; k < gradient.ColorKeys.size(); ++k) {
            float kx = p0.x + gradient.ColorKeys[k].Time * width;
            ImVec2 tip = ImVec2(kx, pRampEnd.y);
            ImVec2 bl = ImVec2(kx - 5.0f, pColorEnd.y - 1.0f);
            ImVec2 br = ImVec2(kx + 5.0f, pColorEnd.y - 1.0f);

            const auto& rgb = gradient.ColorKeys[k].Color;
            ImU32 kcol = IM_COL32(static_cast<int>(rgb.r * 255), static_cast<int>(rgb.g * 255), static_cast<int>(rgb.b * 255), 255);

            drawList->AddTriangleFilled(tip, bl, br, kcol);
            bool isSelected = !state.ActiveTrackIsAlpha && (state.SelectedColorKey == static_cast<int>(k));
            drawList->AddTriangle(tip, bl, br, isSelected ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 220), isSelected ? 1.5f : 1.0f);
        }

        // Invisible button capturing the whole widget area
        ImGui::InvisibleButton("##GradientWidget", ImVec2(width, totalHeight));
        bool isHovered = ImGui::IsItemHovered();
        ImVec2 mousePos = ImGui::GetIO().MousePos;

        // Interaction: Selecting Keys
        if (ImGui::IsMouseClicked(0) && isHovered) {
            if (mousePos.y <= pRampStart.y + (rampHeight * 0.4f)) {
                // Alpha track or upper ramp clicked
                state.ActiveTrackIsAlpha = true;
                state.SelectedAlphaKey = -1;
                for (size_t k = 0; k < gradient.AlphaKeys.size(); ++k) {
                    float kx = p0.x + gradient.AlphaKeys[k].Time * width;
                    if (std::abs(mousePos.x - kx) <= 8.0f) {
                        state.SelectedAlphaKey = static_cast<int>(k);
                        break;
                    }
                }
            } else {
                // Color track or lower ramp clicked
                state.ActiveTrackIsAlpha = false;
                state.SelectedColorKey = -1;
                for (size_t k = 0; k < gradient.ColorKeys.size(); ++k) {
                    float kx = p0.x + gradient.ColorKeys[k].Time * width;
                    if (std::abs(mousePos.x - kx) <= 8.0f) {
                        state.SelectedColorKey = static_cast<int>(k);
                        break;
                    }
                }
            }
        }

        // Interaction: Dragging
        if (ImGui::IsMouseDragging(0)) {
            float newT = std::clamp((mousePos.x - p0.x) / width, 0.0f, 1.0f);
            if (state.ActiveTrackIsAlpha && state.SelectedAlphaKey >= 0 && state.SelectedAlphaKey < static_cast<int>(gradient.AlphaKeys.size())) {
                gradient.AlphaKeys[state.SelectedAlphaKey].Time = newT;
                modified = true;
            } else if (!state.ActiveTrackIsAlpha && state.SelectedColorKey >= 0 && state.SelectedColorKey < static_cast<int>(gradient.ColorKeys.size())) {
                gradient.ColorKeys[state.SelectedColorKey].Time = newT;
                modified = true;
            }
        }

        // Interaction: Double click to add key
        if (ImGui::IsMouseDoubleClicked(0) && isHovered) {
            float newT = std::clamp((mousePos.x - p0.x) / width, 0.0f, 1.0f);
            if (mousePos.y <= pRampStart.y + (rampHeight * 0.4f)) {
                // Add Alpha Key
                float sampleA = gradient.Evaluate(newT).a;
                gradient.AddAlphaKey(newT, sampleA);
                for (size_t k = 0; k < gradient.AlphaKeys.size(); ++k) {
                    if (std::abs(gradient.AlphaKeys[k].Time - newT) < 1e-4f) {
                        state.SelectedAlphaKey = static_cast<int>(k);
                        break;
                    }
                }
                state.ActiveTrackIsAlpha = true;
                modified = true;
            } else {
                // Add Color Key
                glm::vec3 sampleCol = glm::vec3(gradient.Evaluate(newT));
                gradient.AddColorKey(newT, sampleCol);
                for (size_t k = 0; k < gradient.ColorKeys.size(); ++k) {
                    if (std::abs(gradient.ColorKeys[k].Time - newT) < 1e-4f) {
                        state.SelectedColorKey = static_cast<int>(k);
                        break;
                    }
                }
                state.ActiveTrackIsAlpha = false;
                modified = true;
            }
        }

        // Re-sort keys on mouse release if dragging was done
        if (ImGui::IsMouseReleased(0) && modified) {
            if (state.ActiveTrackIsAlpha && state.SelectedAlphaKey >= 0 && state.SelectedAlphaKey < static_cast<int>(gradient.AlphaKeys.size())) {
                float curT = gradient.AlphaKeys[state.SelectedAlphaKey].Time;
                float curA = gradient.AlphaKeys[state.SelectedAlphaKey].Alpha;
                std::stable_sort(gradient.AlphaKeys.begin(), gradient.AlphaKeys.end(), [](const auto& a, const auto& b) {
                    return a.Time < b.Time;
                });
                for (size_t k = 0; k < gradient.AlphaKeys.size(); ++k) {
                    if (gradient.AlphaKeys[k].Time == curT && gradient.AlphaKeys[k].Alpha == curA) {
                        state.SelectedAlphaKey = static_cast<int>(k);
                        break;
                    }
                }
            } else if (!state.ActiveTrackIsAlpha && state.SelectedColorKey >= 0 && state.SelectedColorKey < static_cast<int>(gradient.ColorKeys.size())) {
                float curT = gradient.ColorKeys[state.SelectedColorKey].Time;
                glm::vec3 curC = gradient.ColorKeys[state.SelectedColorKey].Color;
                std::stable_sort(gradient.ColorKeys.begin(), gradient.ColorKeys.end(), [](const auto& a, const auto& b) {
                    return a.Time < b.Time;
                });
                for (size_t k = 0; k < gradient.ColorKeys.size(); ++k) {
                    if (gradient.ColorKeys[k].Time == curT && gradient.ColorKeys[k].Color == curC) {
                        state.SelectedColorKey = static_cast<int>(k);
                        break;
                    }
                }
            }
            if (!gradient.ColorKeys.empty()) {
                gradient.StartColor = glm::vec4(gradient.ColorKeys.front().Color, gradient.AlphaKeys.empty() ? 1.0f : gradient.AlphaKeys.front().Alpha);
                gradient.EndColor = glm::vec4(gradient.ColorKeys.back().Color, gradient.AlphaKeys.empty() ? 0.0f : gradient.AlphaKeys.back().Alpha);
            }
        }

        // Key Inspector & Numerical Controls
        if (state.ActiveTrackIsAlpha && state.SelectedAlphaKey >= 0 && state.SelectedAlphaKey < static_cast<int>(gradient.AlphaKeys.size())) {
            ImGui::Spacing();
            ImGui::PushItemWidth(140.0f);
            if (ImGui::SliderFloat("Alpha Value", &gradient.AlphaKeys[state.SelectedAlphaKey].Alpha, 0.0f, 1.0f, "%.2f")) {
                modified = true;
            }
            ImGui::SameLine();
            if (ImGui::SliderFloat("Alpha Time", &gradient.AlphaKeys[state.SelectedAlphaKey].Time, 0.0f, 1.0f, "%.2f")) {
                modified = true;
            }
            ImGui::SameLine();
            if (gradient.AlphaKeys.size() > 1 && ImGui::SmallButton("Delete Alpha Key")) {
                gradient.AlphaKeys.erase(gradient.AlphaKeys.begin() + state.SelectedAlphaKey);
                state.SelectedAlphaKey = -1;
                modified = true;
            }
            ImGui::PopItemWidth();
        } else if (!state.ActiveTrackIsAlpha && state.SelectedColorKey >= 0 && state.SelectedColorKey < static_cast<int>(gradient.ColorKeys.size())) {
            ImGui::Spacing();
            ImGui::PushItemWidth(180.0f);
            if (ImGui::ColorEdit3("Key Color", &gradient.ColorKeys[state.SelectedColorKey].Color.r,
                                  ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float)) {
                modified = true;
            }
            ImGui::SameLine();
            if (ImGui::SliderFloat("Key Time", &gradient.ColorKeys[state.SelectedColorKey].Time, 0.0f, 1.0f, "%.2f")) {
                modified = true;
            }
            ImGui::SameLine();
            if (gradient.ColorKeys.size() > 1 && ImGui::SmallButton("Delete Color Key")) {
                gradient.ColorKeys.erase(gradient.ColorKeys.begin() + state.SelectedColorKey);
                state.SelectedColorKey = -1;
                modified = true;
            }
            ImGui::PopItemWidth();
        }

        ImGui::PopID();
        return modified;
    }

}
