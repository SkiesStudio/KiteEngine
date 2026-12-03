#include <Kite/Input.hpp>
#include <GLFW/glfw3.h>

namespace Kite {

    GLFWwindow* Input::s_WindowContext = nullptr;
    const InputContext* Input::s_SharedContext = nullptr;

    static InputContext s_LocalContext;
    static f32 s_MouseScrollY = 0.0f;
    static std::pair<f32, f32> s_MouseDelta{ 0.0f, 0.0f };
    static f32 s_LastMouseX = 0.0f;
    static f32 s_LastMouseY = 0.0f;
    static bool s_HasLastMousePos = false;
    static bool s_SuppressNextMouseDelta = false;
    static CursorMode s_LastSetCursorMode = CursorMode::Normal;
    static bool s_ViewportHovered = true;
    static bool s_GameplayInputBlocked = false;
    static InputActionMap s_ActionMap;

    void Input::SetContext(GLFWwindow* window) {
        s_WindowContext = window;

        s_LocalContext.Window = window;
        s_LocalContext.IsKeyPressedFn = [](KeyCode key) -> bool {
            if (!s_LocalContext.Window) return false;
            const int state = glfwGetKey(s_LocalContext.Window, static_cast<int>(key));
            return state == GLFW_PRESS || state == GLFW_REPEAT;
        };
        s_LocalContext.IsMouseButtonPressedFn = [](MouseCode button) -> bool {
            if (!s_LocalContext.Window) return false;
            const int state = glfwGetMouseButton(s_LocalContext.Window, static_cast<int>(button));
            return state == GLFW_PRESS;
        };
        s_LocalContext.GetMousePositionFn = []() -> std::pair<f32, f32> {
            if (!s_LocalContext.Window) return { 0.0f, 0.0f };
            double xPos, yPos;
            glfwGetCursorPos(s_LocalContext.Window, &xPos, &yPos);
            return { static_cast<f32>(xPos), static_cast<f32>(yPos) };
        };
        s_LocalContext.GetMouseScrollYFn = []() -> f32 {
            return s_MouseScrollY;
        };
        s_LocalContext.SetCursorModeFn = [](CursorMode mode) {
            if (mode != s_LastSetCursorMode && (mode == CursorMode::Locked || s_LastSetCursorMode == CursorMode::Locked)) {
                s_MouseDelta = { 0.0f, 0.0f };
                s_SuppressNextMouseDelta = true;
            }
            s_LastSetCursorMode = mode;
            if (!s_LocalContext.Window) return;
            int glfwMode = GLFW_CURSOR_NORMAL;
            if (mode == CursorMode::Hidden) glfwMode = GLFW_CURSOR_HIDDEN;
            else if (mode == CursorMode::Locked) glfwMode = GLFW_CURSOR_DISABLED;
            glfwSetInputMode(s_LocalContext.Window, GLFW_CURSOR, glfwMode);
            if (glfwRawMouseMotionSupported()) {
                glfwSetInputMode(s_LocalContext.Window, GLFW_RAW_MOUSE_MOTION, (mode == CursorMode::Locked) ? GLFW_TRUE : GLFW_FALSE);
            }
        };
        s_LocalContext.GetCursorModeFn = []() -> CursorMode {
            if (!s_LocalContext.Window) return CursorMode::Normal;
            int glfwMode = glfwGetInputMode(s_LocalContext.Window, GLFW_CURSOR);
            if (glfwMode == GLFW_CURSOR_DISABLED) return CursorMode::Locked;
            if (glfwMode == GLFW_CURSOR_HIDDEN) return CursorMode::Hidden;
            return CursorMode::Normal;
        };
        s_LocalContext.SetCursorPositionFn = [](f32 x, f32 y) {
            s_LastMouseX = x;
            s_LastMouseY = y;
            s_HasLastMousePos = true;
            s_MouseDelta = { 0.0f, 0.0f };
            s_SuppressNextMouseDelta = true;
            if (!s_LocalContext.Window) return;
            glfwSetCursorPos(s_LocalContext.Window, static_cast<double>(x), static_cast<double>(y));
        };
        s_LocalContext.IsViewportHoveredFn = []() -> bool {
            return s_ViewportHovered;
        };
        s_LocalContext.SetViewportHoveredFn = [](bool hovered) {
            s_ViewportHovered = hovered;
        };
        s_LocalContext.GetMouseDeltaFn = []() -> std::pair<f32, f32> {
            return s_MouseDelta;
        };
        s_LocalContext.IsGameplayInputBlockedFn = []() -> bool {
            return s_GameplayInputBlocked;
        };
        s_LocalContext.SetGameplayInputBlockedFn = [](bool blocked) {
            s_GameplayInputBlocked = blocked;
        };
        s_LocalContext.IsActionPressedFn = [](const char* actionName, u8 playerIndex) -> bool {
            return s_ActionMap.IsActionPressed(actionName ? actionName : "", Input::GetInputContext(), playerIndex);
        };
        s_LocalContext.IsActionJustPressedFn = [](const char* actionName, u8 playerIndex) -> bool {
            return s_ActionMap.IsActionJustPressed(actionName ? actionName : "", Input::GetInputContext(), playerIndex);
        };
        s_LocalContext.IsActionJustReleasedFn = [](const char* actionName, u8 playerIndex) -> bool {
            return s_ActionMap.IsActionJustReleased(actionName ? actionName : "", Input::GetInputContext(), playerIndex);
        };
        s_LocalContext.GetAxis1DFn = [](const char* axisName, u8 playerIndex) -> f32 {
            return s_ActionMap.GetAxis1D(axisName ? axisName : "", Input::GetInputContext(), playerIndex);
        };
        s_LocalContext.GetAxis2DFn = [](const char* axisName, u8 playerIndex) -> std::pair<f32, f32> {
            return s_ActionMap.GetAxis2D(axisName ? axisName : "", Input::GetInputContext(), playerIndex);
        };

        s_SharedContext = &s_LocalContext;
    }

    void Input::SetInputContext(const InputContext* context) {
        s_SharedContext = context;
        if (context) {
            s_WindowContext = context->Window;
        }
    }

    const InputContext* Input::GetInputContext() {
        return s_SharedContext ? s_SharedContext : &s_LocalContext;
    }

    GLFWwindow* Input::GetContext() {
        return s_SharedContext ? s_SharedContext->Window : s_WindowContext;
    }

    bool Input::IsKeyPressed(KeyCode key) {
        if (s_SharedContext && s_SharedContext->IsKeyPressedFn) {
            return s_SharedContext->IsKeyPressedFn(key);
        }
        if (!s_WindowContext) return false;
        const int state = glfwGetKey(s_WindowContext, static_cast<int>(key));
        return state == GLFW_PRESS || state == GLFW_REPEAT;
    }

    bool Input::IsMouseButtonPressed(MouseCode button) {
        if (s_SharedContext && s_SharedContext->IsMouseButtonPressedFn) {
            return s_SharedContext->IsMouseButtonPressedFn(button);
        }
        if (!s_WindowContext) return false;
        const int state = glfwGetMouseButton(s_WindowContext, static_cast<int>(button));
        return state == GLFW_PRESS;
    }

    bool Input::IsKeyJustPressed(KeyCode key) {
        return s_SharedContext && s_SharedContext->IsKeyJustPressedFn && s_SharedContext->IsKeyJustPressedFn(key);
    }
    bool Input::IsKeyJustReleased(KeyCode key) {
        return s_SharedContext && s_SharedContext->IsKeyJustReleasedFn && s_SharedContext->IsKeyJustReleasedFn(key);
    }
    bool Input::IsMouseButtonJustPressed(MouseCode button) {
        return s_SharedContext && s_SharedContext->IsMouseButtonJustPressedFn && s_SharedContext->IsMouseButtonJustPressedFn(button);
    }
    bool Input::IsMouseButtonJustReleased(MouseCode button) {
        return s_SharedContext && s_SharedContext->IsMouseButtonJustReleasedFn && s_SharedContext->IsMouseButtonJustReleasedFn(button);
    }

    std::pair<f32, f32> Input::GetMouseDelta() {
        if (s_SharedContext && s_SharedContext->GetMouseDeltaFn) {
            return s_SharedContext->GetMouseDeltaFn();
        }
        return s_MouseDelta;
    }

    void Input::SetMouseDelta(f32 dx, f32 dy) {
        s_MouseDelta = { dx, dy };
    }

    void Input::UpdateMousePositionForDelta(f32 x, f32 y) {
        if (!s_HasLastMousePos || s_SuppressNextMouseDelta) {
            s_LastMouseX = x;
            s_LastMouseY = y;
            s_HasLastMousePos = true;
            s_SuppressNextMouseDelta = false;
            s_MouseDelta = { 0.0f, 0.0f };
            return;
        }
        s_MouseDelta.first += (x - s_LastMouseX);
        s_MouseDelta.second += (y - s_LastMouseY);
        s_LastMouseX = x;
        s_LastMouseY = y;
    }

    void Input::ResetMouseDeltaSuppression() {
        s_MouseDelta = { 0.0f, 0.0f };
        s_SuppressNextMouseDelta = true;
    }

    std::pair<f32, f32> Input::GetMousePosition() {
        if (s_SharedContext && s_SharedContext->GetMousePositionFn) {
            return s_SharedContext->GetMousePositionFn();
        }
        if (!s_WindowContext) return { 0.0f, 0.0f };
        double xPos, yPos;
        glfwGetCursorPos(s_WindowContext, &xPos, &yPos);
        return { static_cast<f32>(xPos), static_cast<f32>(yPos) };
    }

    f32 Input::GetMouseX() {
        return GetMousePosition().first;
    }

    f32 Input::GetMouseY() {
        return GetMousePosition().second;
    }

    f32 Input::GetMouseScrollY() {
        if (s_SharedContext && s_SharedContext->GetMouseScrollYFn) {
            return s_SharedContext->GetMouseScrollYFn();
        }
        return s_MouseScrollY;
    }

    void Input::SetMouseScrollY(f32 scrollY) {
        s_MouseScrollY = scrollY;
    }

    void Input::SetCursorMode(CursorMode mode) {
        const CursorMode prev = GetCursorMode();
        if (mode != prev && (mode == CursorMode::Locked || prev == CursorMode::Locked)) {
            s_MouseDelta = { 0.0f, 0.0f };
            s_SuppressNextMouseDelta = true;
        }
        s_LastSetCursorMode = mode;
        if (s_SharedContext && s_SharedContext->SetCursorModeFn) {
            s_SharedContext->SetCursorModeFn(mode);
            return;
        }
        if (!s_WindowContext) return;
        int glfwMode = GLFW_CURSOR_NORMAL;
        if (mode == CursorMode::Hidden) glfwMode = GLFW_CURSOR_HIDDEN;
        else if (mode == CursorMode::Locked) glfwMode = GLFW_CURSOR_DISABLED;
        glfwSetInputMode(s_WindowContext, GLFW_CURSOR, glfwMode);
        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(s_WindowContext, GLFW_RAW_MOUSE_MOTION, (mode == CursorMode::Locked) ? GLFW_TRUE : GLFW_FALSE);
        }
    }

    CursorMode Input::GetCursorMode() {
        if (s_SharedContext && s_SharedContext->GetCursorModeFn) {
            return s_SharedContext->GetCursorModeFn();
        }
        if (!s_WindowContext) return CursorMode::Normal;
        int glfwMode = glfwGetInputMode(s_WindowContext, GLFW_CURSOR);
        if (glfwMode == GLFW_CURSOR_DISABLED) return CursorMode::Locked;
        if (glfwMode == GLFW_CURSOR_HIDDEN) return CursorMode::Hidden;
        return CursorMode::Normal;
    }

    void Input::SetCursorPosition(f32 x, f32 y) {
        if (s_SharedContext && s_SharedContext->SetCursorPositionFn) {
            s_SharedContext->SetCursorPositionFn(x, y);
            return;
        }
        if (!s_WindowContext) return;
        glfwSetCursorPos(s_WindowContext, static_cast<double>(x), static_cast<double>(y));
    }

    bool Input::IsViewportHovered() {
        if (s_SharedContext && s_SharedContext->IsViewportHoveredFn) {
            return s_SharedContext->IsViewportHoveredFn();
        }
        return s_ViewportHovered;
    }

    void Input::SetViewportHovered(bool hovered) {
        if (s_SharedContext && s_SharedContext->SetViewportHoveredFn) {
            s_SharedContext->SetViewportHoveredFn(hovered);
            return;
        }
        s_ViewportHovered = hovered;
    }

    void Input::SetGameplayInputBlocked(bool blocked) {
        s_GameplayInputBlocked = blocked;
        if (s_SharedContext && s_SharedContext->SetGameplayInputBlockedFn) {
            s_SharedContext->SetGameplayInputBlockedFn(blocked);
            return;
        }
    }

    bool Input::IsGameplayInputBlocked() {
        if (s_SharedContext && s_SharedContext->IsGameplayInputBlockedFn) {
            return s_SharedContext->IsGameplayInputBlockedFn();
        }
        return s_GameplayInputBlocked;
    }

    void Input::SetLocalGameplayInputBlocked(bool blocked) {
        s_GameplayInputBlocked = blocked;
    }

    bool Input::GetLocalGameplayInputBlocked() {
        return s_GameplayInputBlocked;
    }

    InputActionMap& Input::GetActionMap() {
        return s_ActionMap;
    }

    bool Input::IsActionPressed(std::string_view actionName, u8 playerIndex) {
        const std::string key(actionName);
        const InputContext* ctx = GetInputContext();
        if (ctx && ctx->IsActionPressedFn) {
            return ctx->IsActionPressedFn(key.c_str(), playerIndex);
        }
        return s_ActionMap.IsActionPressed(key, ctx, playerIndex);
    }

    bool Input::IsActionJustPressed(std::string_view actionName, u8 playerIndex) {
        const std::string key(actionName);
        const InputContext* ctx = GetInputContext();
        if (ctx && ctx->IsActionJustPressedFn) {
            return ctx->IsActionJustPressedFn(key.c_str(), playerIndex);
        }
        return s_ActionMap.IsActionJustPressed(key, ctx, playerIndex);
    }

    bool Input::IsActionJustReleased(std::string_view actionName, u8 playerIndex) {
        const std::string key(actionName);
        const InputContext* ctx = GetInputContext();
        if (ctx && ctx->IsActionJustReleasedFn) {
            return ctx->IsActionJustReleasedFn(key.c_str(), playerIndex);
        }
        return s_ActionMap.IsActionJustReleased(key, ctx, playerIndex);
    }

    f32 Input::GetAxis1D(std::string_view axisName, u8 playerIndex) {
        const std::string key(axisName);
        const InputContext* ctx = GetInputContext();
        if (ctx && ctx->GetAxis1DFn) {
            return ctx->GetAxis1DFn(key.c_str(), playerIndex);
        }
        return s_ActionMap.GetAxis1D(key, ctx, playerIndex);
    }

    std::pair<f32, f32> Input::GetAxis2D(std::string_view axisName, u8 playerIndex) {
        const std::string key(axisName);
        const InputContext* ctx = GetInputContext();
        if (ctx && ctx->GetAxis2DFn) {
            return ctx->GetAxis2DFn(key.c_str(), playerIndex);
        }
        return s_ActionMap.GetAxis2D(key, ctx, playerIndex);
    }

}
