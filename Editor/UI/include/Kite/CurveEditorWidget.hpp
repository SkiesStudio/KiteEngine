#pragma once

#include <Kite/AnimationClip.hpp>
#include <Kite/VFXCommon.hpp>
#include <string>

namespace Kite {

    struct AnimationCurveEditResult {
        bool DragStarted = false;
        bool Dragging = false;
        bool DragFinished = false;
        bool Modified = false;
        int SelectedKeyIndex = -1;
        std::string Diagnostic;
    };

    class CurveEditorWidget {
    public:
        // Draws an interactive cubic Bezier curve editor with grid, polyline, and draggable control handles
        // Returns true if modified
        static bool DrawCurveEditor(const char* label, FloatCurve& curve, float height = 80.0f);

        // Draws an interactive multi-keyframe animation float curve editor (Step, Linear, CubicSpline, StepNext)
        // Emits DragStarted/Dragging/DragFinished so callers can wrap continuous drags in one undo transaction.
        static AnimationCurveEditResult DrawAnimationFloatCurve(
            const char* label,
            AnimationFloatCurve& curve,
            float duration,
            float currentTime,
            float height = 140.0f,
            bool snapToFrames = false,
            float frameRate = 30.0f,
            int* inOutSelectedKey = nullptr);

        // Draws an interactive multi-key gradient ramp editor with color & alpha key markers
        // Returns true if modified
        static bool DrawGradientEditor(const char* label, ColorGradient& gradient, float height = 28.0f);
    };

}
