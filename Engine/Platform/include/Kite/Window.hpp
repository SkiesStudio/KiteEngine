#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/Events.hpp>
#include <string>
#include <functional>

struct GLFWwindow;

namespace Kite {

    enum class GraphicsAPI {
        Direct3D12,
        Vulkan,
        None
    };

    struct WindowProps {
        std::string Title = "Kite Engine";
        u32 Width = 1280;
        u32 Height = 720;
        bool VSync = true;
        bool Maximized = true;
        bool StartHidden = false;
        bool CustomTitlebar = false;
#ifdef _WIN32
        GraphicsAPI GraphicsBackend = GraphicsAPI::Direct3D12;
#else
        GraphicsAPI GraphicsBackend = GraphicsAPI::Vulkan;
#endif
    };

    class Window {
    public:
        // Generic callback interface for dispatching any event
        using EventCallbackFn = std::function<void(
            // Window
            const WindowResizeEvent*,
            const WindowCloseEvent*,
            // Key
            const KeyPressedEvent*,
            const KeyReleasedEvent*,
            // Mouse
            const MouseMovedEvent*,
            const MouseScrolledEvent*,
            const MouseButtonPressedEvent*,
            const MouseButtonReleasedEvent*
        )>;

        KITE_API Window(const WindowProps& props = WindowProps());
        KITE_API ~Window();

        KITE_API void PollEvents();
        KITE_API bool ShouldClose() const;
        KITE_API void CancelCloseRequest();

        KITE_API void SetVSync(bool enabled);
        bool IsVSync() const { return m_Data.VSync; }

        KITE_API void Minimize();
        KITE_API void Maximize();
        KITE_API void Restore();
        KITE_API void Show();
        KITE_API void Hide();
        bool IsVisible() const { return m_Data.Visible; }
        KITE_API bool IsMaximized() const;
        KITE_API bool IsMinimized() const;
        KITE_API void GetFramebufferSize(u32& outWidth, u32& outHeight) const;
        KITE_API f32 GetContentScale() const;
        bool HasCustomTitlebar() const { return m_Data.CustomTitlebar; }
        KITE_API void SetCustomTitlebarMetrics(u32 heightPx, u32 leftExcludePx, u32 rightExcludePx, bool dragEnabled);

        KITE_API void SetTitle(const std::string& title);
        const std::string& GetTitle() const { return m_Data.Title; }

        KITE_API void SetCursorMode(CursorMode mode);
        CursorMode GetCursorMode() const { return m_Data.CurrentCursorMode; }
        KITE_API void SetCursorPosition(f32 x, f32 y);

        u32 GetWidth() const { return m_Data.Width; }
        u32 GetHeight() const { return m_Data.Height; }
        GLFWwindow* GetNativeWindow() const { return m_Window; }
        GraphicsAPI GetGraphicsBackend() const { return m_Data.GraphicsBackend; }

        KITE_API static bool IsGLFWInitialized();

        // Event callbacks
        void SetWindowResizeCallback(std::function<void(const WindowResizeEvent&)> callback) { m_Data.OnWindowResize = callback; }
        void SetWindowCloseCallback(std::function<void(const WindowCloseEvent&)> callback) { m_Data.OnWindowClose = callback; }
        void SetKeyPressedCallback(std::function<void(const KeyPressedEvent&)> callback) { m_Data.OnKeyPressed = callback; }
        void SetKeyReleasedCallback(std::function<void(const KeyReleasedEvent&)> callback) { m_Data.OnKeyReleased = callback; }
        void SetMouseMovedCallback(std::function<void(const MouseMovedEvent&)> callback) { m_Data.OnMouseMoved = callback; }
        void SetMouseScrolledCallback(std::function<void(const MouseScrolledEvent&)> callback) { m_Data.OnMouseScrolled = callback; }
        void SetMouseButtonPressedCallback(std::function<void(const MouseButtonPressedEvent&)> callback) { m_Data.OnMouseButtonPressed = callback; }
        void SetMouseButtonReleasedCallback(std::function<void(const MouseButtonReleasedEvent&)> callback) { m_Data.OnMouseButtonReleased = callback; }
        void SetWindowDropCallback(std::function<void(const std::vector<std::string>&)> callback) { m_Data.OnFileDrop = callback; }

    private:
        struct WindowData {
            std::string Title;
            u32 Width;
            u32 Height;
            bool VSync;
            bool StartMaximized = true;
            bool Visible = true;
            bool CustomTitlebar = false;
#ifdef _WIN32
            GraphicsAPI GraphicsBackend = GraphicsAPI::Direct3D12;
#else
            GraphicsAPI GraphicsBackend = GraphicsAPI::Vulkan;
#endif
            CursorMode CurrentCursorMode = CursorMode::Normal;

            std::function<void(const WindowResizeEvent&)> OnWindowResize;
            std::function<void(const WindowCloseEvent&)> OnWindowClose;
            std::function<void(const KeyPressedEvent&)> OnKeyPressed;
            std::function<void(const KeyReleasedEvent&)> OnKeyReleased;
            std::function<void(const MouseMovedEvent&)> OnMouseMoved;
            std::function<void(const MouseScrolledEvent&)> OnMouseScrolled;
            std::function<void(const MouseButtonPressedEvent&)> OnMouseButtonPressed;
            std::function<void(const MouseButtonReleasedEvent&)> OnMouseButtonReleased;
            std::function<void(const std::vector<std::string>&)> OnFileDrop;
        };

        GLFWwindow* m_Window = nullptr;
        WindowData m_Data;
        void* m_PlatformTitlebarState = nullptr;
    };

}
