#include <Kite/Window.hpp>
#include <Kite/Input.hpp>
#include <Kite/Log.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#endif
#endif
#include <GLFW/glfw3.h>
#ifdef _WIN32
#include <GLFW/glfw3native.h>
#endif

namespace Kite {

    static u32 s_GLFWWindowCount = 0;
    static bool s_GLFWInitialized = false;

    static void ApplyWin32DarkTitlebar(GLFWwindow* window) {
#ifdef _WIN32
        if (!window) return;
        HWND hwnd = glfwGetWin32Window(window);
        if (!hwnd) return;

        HMODULE dwmapi = LoadLibraryA("dwmapi.dll");
        if (!dwmapi) return;

        using PFN_DwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        auto setAttr = reinterpret_cast<PFN_DwmSetWindowAttribute>(
            GetProcAddress(dwmapi, "DwmSetWindowAttribute"));
        if (setAttr) {
            constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
            constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
            constexpr DWORD kDwmwaBorderColor = 34;
            constexpr DWORD kDwmwaCaptionColor = 35;

            BOOL enableDark = TRUE;
            if (FAILED(setAttr(hwnd, kDwmwaUseImmersiveDarkMode, &enableDark, sizeof(enableDark)))) {
                setAttr(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &enableDark, sizeof(enableDark));
            }

            // Windows 11 Build 22000+ custom graphite caption & border (ignored cleanly on Windows 10)
            COLORREF captionColor = RGB(16, 16, 16); // #101010
            COLORREF borderColor = RGB(36, 36, 36);  // #242424
            setAttr(hwnd, kDwmwaCaptionColor, &captionColor, sizeof(captionColor));
            setAttr(hwnd, kDwmwaBorderColor, &borderColor, sizeof(borderColor));
        }

        FreeLibrary(dwmapi);
#else
        (void)window;
#endif
    }

    static void GLFWErrorCallback(int error, const char* description) {
        KITE_CORE_ERROR("[GLFW Error] ({0}): {1}", error, description);
    }

    bool Window::IsGLFWInitialized() {
        return s_GLFWInitialized;
    }

    Window::Window(const WindowProps& props) {
        m_Data.Title = props.Title;
        m_Data.Width = props.Width;
        m_Data.Height = props.Height;
        m_Data.VSync = props.VSync;
        m_Data.GraphicsBackend = props.GraphicsBackend;

        if (s_GLFWWindowCount == 0) {
            glfwSetErrorCallback(GLFWErrorCallback);
            if (!glfwInit()) {
                KITE_CORE_CRITICAL("Failed to initialize GLFW!");
                return;
            }
            s_GLFWInitialized = true;
        }

        glfwDefaultWindowHints();
        // Direct3D 12 / Vulkan / NRI: do not create an OpenGL context
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);

        if (props.Maximized) {
            glfwWindowHint(GLFW_MAXIMIZED, GLFW_TRUE);
        }

        m_Window = glfwCreateWindow(
            static_cast<int>(m_Data.Width),
            static_cast<int>(m_Data.Height),
            m_Data.Title.c_str(),
            nullptr,
            nullptr
        );

        if (!m_Window) {
            KITE_CORE_CRITICAL("Failed to create GLFW window '{0}'!", m_Data.Title);
            if (s_GLFWWindowCount == 0) {
                glfwTerminate();
                s_GLFWInitialized = false;
            }
            return;
        }

        ApplyWin32DarkTitlebar(m_Window);

        int actualWidth = 0, actualHeight = 0;
        glfwGetFramebufferSize(m_Window, &actualWidth, &actualHeight);
        if (actualWidth > 0 && actualHeight > 0) {
            m_Data.Width = static_cast<u32>(actualWidth);
            m_Data.Height = static_cast<u32>(actualHeight);
        }

        KITE_CORE_INFO("Created window '{0}' ({1}x{2}) (Maximized: {3})", 
                       m_Data.Title, m_Data.Width, m_Data.Height, props.Maximized ? "Yes" : "No");

        ++s_GLFWWindowCount;

        // Bind WindowData pointer to GLFW window user pointer for callbacks
        glfwSetWindowUserPointer(m_Window, &m_Data);

        // Bind Input context
        Input::SetContext(m_Window);

        // ----------------- GLFW Callbacks Setup -----------------

        // Window size callback
        glfwSetWindowSizeCallback(m_Window, [](GLFWwindow* window, int width, int height) {
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));
            data->Width = static_cast<u32>(width);
            data->Height = static_cast<u32>(height);

            if (data->OnWindowResize) {
                data->OnWindowResize({ data->Width, data->Height });
            }
        });

        // Window close callback
        glfwSetWindowCloseCallback(m_Window, [](GLFWwindow* window) {
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));
            if (data->OnWindowClose) {
                data->OnWindowClose({});
            }
        });

        // Key callback
        glfwSetKeyCallback(m_Window, [](GLFWwindow* window, int key, int scancode, int action, int mods) {
            (void)scancode;
            (void)mods;
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));

            switch (action) {
                case GLFW_PRESS: {
                    if (data->OnKeyPressed) data->OnKeyPressed({ static_cast<KeyCode>(key), false });
                    break;
                }
                case GLFW_RELEASE: {
                    if (data->OnKeyReleased) data->OnKeyReleased({ static_cast<KeyCode>(key) });
                    break;
                }
                case GLFW_REPEAT: {
                    if (data->OnKeyPressed) data->OnKeyPressed({ static_cast<KeyCode>(key), true });
                    break;
                }
                default: break;
            }
        });

        // Mouse button callback
        glfwSetMouseButtonCallback(m_Window, [](GLFWwindow* window, int button, int action, int mods) {
            (void)mods;
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));

            switch (action) {
                case GLFW_PRESS: {
                    if (data->OnMouseButtonPressed) data->OnMouseButtonPressed({ static_cast<MouseCode>(button) });
                    break;
                }
                case GLFW_RELEASE: {
                    if (data->OnMouseButtonReleased) data->OnMouseButtonReleased({ static_cast<MouseCode>(button) });
                    break;
                }
                default: break;
            }
        });

        // Mouse scroll callback
        glfwSetScrollCallback(m_Window, [](GLFWwindow* window, double xOffset, double yOffset) {
            Input::SetMouseScrollY(Input::GetMouseScrollY() + static_cast<f32>(yOffset));
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));
            if (data->OnMouseScrolled) {
                data->OnMouseScrolled({ static_cast<f32>(xOffset), static_cast<f32>(yOffset) });
            }
        });

        // Cursor position callback
        glfwSetCursorPosCallback(m_Window, [](GLFWwindow* window, double xPos, double yPos) {
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));
            if (data->OnMouseMoved) {
                data->OnMouseMoved({ static_cast<f32>(xPos), static_cast<f32>(yPos) });
            }
        });

        // Window drag-and-drop callback from OS
        glfwSetDropCallback(m_Window, [](GLFWwindow* window, int count, const char** paths) {
            auto* data = static_cast<WindowData*>(glfwGetWindowUserPointer(window));
            if (data && data->OnFileDrop) {
                std::vector<std::string> droppedPaths;
                droppedPaths.reserve(count);
                for (int i = 0; i < count; ++i) {
                    droppedPaths.emplace_back(paths[i]);
                }
                data->OnFileDrop(droppedPaths);
            }
        });
    }

    Window::~Window() {
        if (m_Window) {
            if (Input::GetContext() == m_Window) Input::SetContext(nullptr);
            glfwDestroyWindow(m_Window);
            --s_GLFWWindowCount;
        }

        if (s_GLFWWindowCount == 0) {
            glfwSetErrorCallback(nullptr);
            glfwTerminate();
            s_GLFWInitialized = false;
        }
    }

    void Window::PollEvents() {
        glfwPollEvents();
    }

    bool Window::ShouldClose() const {
        return glfwWindowShouldClose(m_Window);
    }
    void Window::CancelCloseRequest() { glfwSetWindowShouldClose(m_Window, GLFW_FALSE); }

    void Window::SetVSync(bool enabled) {
        m_Data.VSync = enabled;
    }

    void Window::Maximize() {
        if (m_Window) {
            glfwMaximizeWindow(m_Window);
        }
    }

    void Window::Restore() {
        if (m_Window) {
            glfwRestoreWindow(m_Window);
        }
    }

    bool Window::IsMaximized() const {
        if (m_Window) {
            return glfwGetWindowAttrib(m_Window, GLFW_MAXIMIZED) == GLFW_TRUE;
        }
        return false;
    }

    void Window::SetTitle(const std::string& title) {
        m_Data.Title = title;
        if (m_Window) {
            glfwSetWindowTitle(m_Window, title.c_str());
        }
    }

    void Window::SetCursorMode(CursorMode mode) {
        if (!m_Window) return;
        m_Data.CurrentCursorMode = mode;
        int glfwMode = GLFW_CURSOR_NORMAL;
        switch (mode) {
            case CursorMode::Normal: glfwMode = GLFW_CURSOR_NORMAL; break;
            case CursorMode::Hidden: glfwMode = GLFW_CURSOR_HIDDEN; break;
            case CursorMode::Locked: glfwMode = GLFW_CURSOR_DISABLED; break;
        }
        glfwSetInputMode(m_Window, GLFW_CURSOR, glfwMode);

        if (glfwRawMouseMotionSupported()) {
            glfwSetInputMode(m_Window, GLFW_RAW_MOUSE_MOTION, (mode == CursorMode::Locked) ? GLFW_TRUE : GLFW_FALSE);
        }
    }

    void Window::SetCursorPosition(f32 x, f32 y) {
        if (!m_Window) return;
        glfwSetCursorPos(m_Window, static_cast<double>(x), static_cast<double>(y));
    }

}
