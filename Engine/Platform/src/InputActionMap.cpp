#include <Kite/InputActionMap.hpp>
#include <Kite/Input.hpp>
#include <algorithm>
#include <cmath>

namespace Kite {

    void InputActionMap::Clear() {
        m_Actions.clear();
        m_Axes.clear();
    }

    void InputActionMap::LoadDefaultBindings() {
        Clear();

        RegisterAction(InputActionDefinition{
            "Jump",
            {
                InputActionBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::Space) }
            }
        });
        RegisterAction(InputActionDefinition{
            "Sprint",
            {
                InputActionBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::LeftShift) }
            }
        });
        RegisterAction(InputActionDefinition{
            "Fire",
            {
                InputActionBinding{ InputBindingDevice::MouseButton, static_cast<int>(MouseCode::Button0) }
            }
        });
        RegisterAction(InputActionDefinition{
            "Interact",
            {
                InputActionBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::E) }
            }
        });

        RegisterAxis(InputAxisDefinition{
            "Move",
            0.01f,
            {
                InputAxisBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::D), static_cast<int>(KeyCode::A), { 1.0f, 0.0f }, 1.0f },
                InputAxisBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::W), static_cast<int>(KeyCode::S), { 0.0f, 1.0f }, 1.0f },
                InputAxisBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::Right), static_cast<int>(KeyCode::Left), { 1.0f, 0.0f }, 1.0f },
                InputAxisBinding{ InputBindingDevice::Keyboard, static_cast<int>(KeyCode::Up), static_cast<int>(KeyCode::Down), { 0.0f, 1.0f }, 1.0f }
            }
        });

        RegisterAxis(InputAxisDefinition{
            "Look",
            0.0f,
            {
                InputAxisBinding{ InputBindingDevice::MouseAxis, 0, 0, { 1.0f, 0.0f }, 1.0f },
                InputAxisBinding{ InputBindingDevice::MouseAxis, 1, 0, { 0.0f, 1.0f }, 1.0f }
            }
        });
    }

    void InputActionMap::RegisterAction(InputActionDefinition action) {
        for (auto& existing : m_Actions) {
            if (existing.Name == action.Name) {
                existing = std::move(action);
                return;
            }
        }
        m_Actions.push_back(std::move(action));
    }

    void InputActionMap::RegisterAxis(InputAxisDefinition axis) {
        for (auto& existing : m_Axes) {
            if (existing.Name == axis.Name) {
                existing = std::move(axis);
                return;
            }
        }
        m_Axes.push_back(std::move(axis));
    }

    const InputActionDefinition* InputActionMap::FindAction(std::string_view name) const {
        for (const auto& action : m_Actions) {
            if (action.Name == name) return &action;
        }
        return nullptr;
    }

    const InputAxisDefinition* InputActionMap::FindAxis(std::string_view name) const {
        for (const auto& axis : m_Axes) {
            if (axis.Name == name) return &axis;
        }
        return nullptr;
    }

    static bool IsGameplayBlocked(const InputContext* ctx, u8 playerIndex) {
        if (playerIndex != 0 || !ctx) return true;
        if (ctx->IsGameplayInputBlockedFn) return ctx->IsGameplayInputBlockedFn();
        return Input::GetLocalGameplayInputBlocked();
    }

    bool InputActionMap::IsActionPressed(std::string_view name, const InputContext* ctx, u8 playerIndex) const {
        if (IsGameplayBlocked(ctx, playerIndex)) return false;
        const auto* def = FindAction(name);
        if (!def) return false;
        for (const auto& b : def->Bindings) {
            if (b.Device == InputBindingDevice::Keyboard && ctx->IsKeyPressedFn &&
                ctx->IsKeyPressedFn(static_cast<KeyCode>(b.Code))) {
                return true;
            }
            if (b.Device == InputBindingDevice::MouseButton && ctx->IsMouseButtonPressedFn &&
                ctx->IsMouseButtonPressedFn(static_cast<MouseCode>(b.Code))) {
                return true;
            }
        }
        return false;
    }

    bool InputActionMap::IsActionJustPressed(std::string_view name, const InputContext* ctx, u8 playerIndex) const {
        if (IsGameplayBlocked(ctx, playerIndex)) return false;
        const auto* def = FindAction(name);
        if (!def) return false;
        for (const auto& b : def->Bindings) {
            if (b.Device == InputBindingDevice::Keyboard && ctx->IsKeyJustPressedFn &&
                ctx->IsKeyJustPressedFn(static_cast<KeyCode>(b.Code))) {
                return true;
            }
            if (b.Device == InputBindingDevice::MouseButton && ctx->IsMouseButtonJustPressedFn &&
                ctx->IsMouseButtonJustPressedFn(static_cast<MouseCode>(b.Code))) {
                return true;
            }
        }
        return false;
    }

    bool InputActionMap::IsActionJustReleased(std::string_view name, const InputContext* ctx, u8 playerIndex) const {
        if (IsGameplayBlocked(ctx, playerIndex)) return false;
        const auto* def = FindAction(name);
        if (!def) return false;
        for (const auto& b : def->Bindings) {
            if (b.Device == InputBindingDevice::Keyboard && ctx->IsKeyJustReleasedFn &&
                ctx->IsKeyJustReleasedFn(static_cast<KeyCode>(b.Code))) {
                return true;
            }
            if (b.Device == InputBindingDevice::MouseButton && ctx->IsMouseButtonJustReleasedFn &&
                ctx->IsMouseButtonJustReleasedFn(static_cast<MouseCode>(b.Code))) {
                return true;
            }
        }
        return false;
    }

    f32 InputActionMap::GetAxis1D(std::string_view name, const InputContext* ctx, u8 playerIndex) const {
        if (IsGameplayBlocked(ctx, playerIndex)) return 0.0f;
        const auto* def = FindAxis(name);
        if (!def) return 0.0f;

        f32 value = 0.0f;
        bool hasDigital = false;
        for (const auto& b : def->Bindings) {
            if (b.Device == InputBindingDevice::Keyboard) {
                hasDigital = true;
                f32 sign = 0.0f;
                if (b.PositiveCode != 0 && ctx->IsKeyPressedFn && ctx->IsKeyPressedFn(static_cast<KeyCode>(b.PositiveCode))) {
                    sign += 1.0f;
                }
                if (b.NegativeCode != 0 && ctx->IsKeyPressedFn && ctx->IsKeyPressedFn(static_cast<KeyCode>(b.NegativeCode))) {
                    sign -= 1.0f;
                }
                value += sign * b.Scale;
            } else if (b.Device == InputBindingDevice::MouseAxis && ctx->GetMouseDeltaFn) {
                const auto [dx, dy] = ctx->GetMouseDeltaFn();
                value += ((b.PositiveCode == 0) ? dx : dy) * b.Scale;
            }
        }
        if (hasDigital) {
            value = std::clamp(value, -1.0f, 1.0f);
        }
        if (std::abs(value) < def->Deadzone) return 0.0f;
        return value;
    }

    std::pair<f32, f32> InputActionMap::GetAxis2D(std::string_view name, const InputContext* ctx, u8 playerIndex) const {
        if (IsGameplayBlocked(ctx, playerIndex)) return { 0.0f, 0.0f };
        const auto* def = FindAxis(name);
        if (!def) return { 0.0f, 0.0f };

        f32 x = 0.0f;
        f32 y = 0.0f;
        bool hasDigital = false;
        for (const auto& b : def->Bindings) {
            if (b.Device == InputBindingDevice::Keyboard) {
                hasDigital = true;
                f32 sign = 0.0f;
                if (b.PositiveCode != 0 && ctx->IsKeyPressedFn && ctx->IsKeyPressedFn(static_cast<KeyCode>(b.PositiveCode))) {
                    sign += 1.0f;
                }
                if (b.NegativeCode != 0 && ctx->IsKeyPressedFn && ctx->IsKeyPressedFn(static_cast<KeyCode>(b.NegativeCode))) {
                    sign -= 1.0f;
                }
                x += sign * b.Scale2D.first * b.Scale;
                y += sign * b.Scale2D.second * b.Scale;
            } else if (b.Device == InputBindingDevice::MouseAxis && ctx->GetMouseDeltaFn) {
                const auto [dx, dy] = ctx->GetMouseDeltaFn();
                const f32 axisVal = (b.PositiveCode == 0) ? dx : dy;
                x += axisVal * b.Scale2D.first * b.Scale;
                y += axisVal * b.Scale2D.second * b.Scale;
            }
        }

        if (hasDigital) {
            const f32 lenSq = x * x + y * y;
            if (lenSq > 1.0f) {
                const f32 inv = 1.0f / std::sqrt(lenSq);
                x *= inv;
                y *= inv;
            }
        }
        if (std::sqrt(x * x + y * y) < def->Deadzone) return { 0.0f, 0.0f };
        return { x, y };
    }

}
