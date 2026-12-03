#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/KeyCodes.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite {

    struct InputContext;

    enum class InputBindingDevice : u8 {
        Keyboard = 0,
        MouseButton = 1,
        MouseAxis = 2
    };

    struct InputActionBinding {
        InputBindingDevice Device = InputBindingDevice::Keyboard;
        int Code = 0; // KeyCode or MouseCode
    };

    struct InputAxisBinding {
        InputBindingDevice Device = InputBindingDevice::Keyboard;
        int PositiveCode = 0; // KeyCode, MouseCode, or MouseAxis (0=X, 1=Y)
        int NegativeCode = 0;
        std::pair<f32, f32> Scale2D{ 1.0f, 0.0f };
        float Scale = 1.0f;
    };

    struct InputActionDefinition {
        std::string Name;
        std::vector<InputActionBinding> Bindings;
    };

    struct InputAxisDefinition {
        std::string Name;
        float Deadzone = 0.01f;
        std::vector<InputAxisBinding> Bindings;
    };

    class InputActionMap {
    public:
        InputActionMap() { LoadDefaultBindings(); }

        KITE_API void Clear();
        KITE_API void LoadDefaultBindings();

        KITE_API void RegisterAction(InputActionDefinition action);
        KITE_API void RegisterAxis(InputAxisDefinition axis);

        const std::vector<InputActionDefinition>& GetActions() const { return m_Actions; }
        const std::vector<InputAxisDefinition>& GetAxes() const { return m_Axes; }

        KITE_API bool IsActionPressed(std::string_view name, const InputContext* ctx, u8 playerIndex = 0) const;
        KITE_API bool IsActionJustPressed(std::string_view name, const InputContext* ctx, u8 playerIndex = 0) const;
        KITE_API bool IsActionJustReleased(std::string_view name, const InputContext* ctx, u8 playerIndex = 0) const;

        KITE_API f32 GetAxis1D(std::string_view name, const InputContext* ctx, u8 playerIndex = 0) const;
        KITE_API std::pair<f32, f32> GetAxis2D(std::string_view name, const InputContext* ctx, u8 playerIndex = 0) const;

    private:
        KITE_API const InputActionDefinition* FindAction(std::string_view name) const;
        KITE_API const InputAxisDefinition* FindAxis(std::string_view name) const;

        std::vector<InputActionDefinition> m_Actions;
        std::vector<InputAxisDefinition> m_Axes;
    };

}
