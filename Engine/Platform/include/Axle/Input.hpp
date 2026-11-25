#pragma once
#include <Axle/KeyCodes.hpp>
#include <Axle/InputActionMap.hpp>
#include <string_view>
#include <utility>

struct GLFWwindow;

namespace Axle {

    struct InputContext {
        GLFWwindow* Window = nullptr;
        bool (*IsKeyPressedFn)(KeyCode key) = nullptr;
        bool (*IsMouseButtonPressedFn)(MouseCode button) = nullptr;
        std::pair<f32, f32> (*GetMousePositionFn)() = nullptr;
        f32 (*GetMouseScrollYFn)() = nullptr;
        void (*SetCursorModeFn)(CursorMode mode) = nullptr;
        CursorMode (*GetCursorModeFn)() = nullptr;
        void (*SetCursorPositionFn)(f32 x, f32 y) = nullptr;
        bool (*IsViewportHoveredFn)() = nullptr;
        void (*SetViewportHoveredFn)(bool) = nullptr;
        bool (*IsKeyJustPressedFn)(KeyCode key) = nullptr;
        bool (*IsKeyJustReleasedFn)(KeyCode key) = nullptr;
        bool (*IsMouseButtonJustPressedFn)(MouseCode button) = nullptr;
        bool (*IsMouseButtonJustReleasedFn)(MouseCode button) = nullptr;
        std::pair<f32, f32> (*GetMouseDeltaFn)() = nullptr;
        bool (*IsActionPressedFn)(const char* actionName, u8 playerIndex) = nullptr;
        bool (*IsActionJustPressedFn)(const char* actionName, u8 playerIndex) = nullptr;
        bool (*IsActionJustReleasedFn)(const char* actionName, u8 playerIndex) = nullptr;
        f32 (*GetAxis1DFn)(const char* axisName, u8 playerIndex) = nullptr;
        std::pair<f32, f32> (*GetAxis2DFn)(const char* axisName, u8 playerIndex) = nullptr;
        bool (*IsGameplayInputBlockedFn)() = nullptr;
        void (*SetGameplayInputBlockedFn)(bool blocked) = nullptr;
    };

    class Input {
    public:
        static void SetContext(GLFWwindow* window);
        static void SetInputContext(const InputContext* context);
        static const InputContext* GetInputContext();
        static GLFWwindow* GetContext();

        static bool IsKeyPressed(KeyCode key);
        static bool IsMouseButtonPressed(MouseCode button);
        static bool IsKeyJustPressed(KeyCode key);
        static bool IsKeyJustReleased(KeyCode key);
        static bool IsMouseButtonJustPressed(MouseCode button);
        static bool IsMouseButtonJustReleased(MouseCode button);

        static std::pair<f32, f32> GetMousePosition();
        static f32 GetMouseX();
        static f32 GetMouseY();
        static std::pair<f32, f32> GetMouseDelta();
        static void SetMouseDelta(f32 dx, f32 dy);
        static void UpdateMousePositionForDelta(f32 x, f32 y);
        static void ResetMouseDeltaSuppression();

        static f32 GetMouseScrollY();
        static void SetMouseScrollY(f32 scrollY);

        static void SetCursorMode(CursorMode mode);
        static CursorMode GetCursorMode();
        static void SetCursorPosition(f32 x, f32 y);

        static bool IsViewportHovered();
        static void SetViewportHovered(bool hovered);

        static void SetGameplayInputBlocked(bool blocked);
        static bool IsGameplayInputBlocked();
        static void SetLocalGameplayInputBlocked(bool blocked);
        static bool GetLocalGameplayInputBlocked();

        static InputActionMap& GetActionMap();
        static bool IsActionPressed(std::string_view actionName, u8 playerIndex = 0);
        static bool IsActionJustPressed(std::string_view actionName, u8 playerIndex = 0);
        static bool IsActionJustReleased(std::string_view actionName, u8 playerIndex = 0);
        static f32 GetAxis1D(std::string_view axisName, u8 playerIndex = 0);
        static std::pair<f32, f32> GetAxis2D(std::string_view axisName, u8 playerIndex = 0);

    private:
        inline static GLFWwindow* s_WindowContext = nullptr;
        inline static const InputContext* s_SharedContext = nullptr;
    };

}
