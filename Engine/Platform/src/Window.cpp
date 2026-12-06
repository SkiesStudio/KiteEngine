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

#ifdef _WIN32
    struct Win32CustomTitlebarState {
        WNDPROC OriginalWndProc = nullptr;
        u32 TitlebarHeight = 32;
        u32 LeftExclude = 0;
        u32 RightExclude = 0;
        bool DragEnabled = true;
    };

    static constexpr const wchar_t* kCustomTitlebarPropName = L"KiteCustomTitlebarState";

    static LRESULT CALLBACK Win32CustomTitlebarWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        auto* state = reinterpret_cast<Win32CustomTitlebarState*>(GetPropW(hwnd, kCustomTitlebarPropName));
        if (!state || !state->OriginalWndProc) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        switch (msg) {
            case WM_NCCALCSIZE: {
                if (wParam == TRUE) {
                    if (IsZoomed(hwnd)) {
                        auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                        MONITORINFO mi{};
                        mi.cbSize = sizeof(mi);
                        if (monitor && GetMonitorInfoW(monitor, &mi)) {
                            params->rgrc[0] = mi.rcWork;
                        } else {
                            const int frameX = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                            const int frameY = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                            params->rgrc[0].left += frameX;
                            params->rgrc[0].top += frameY;
                            params->rgrc[0].right -= frameX;
                            params->rgrc[0].bottom -= frameY;
                        }
                    }
                    return 0;
                }
                break;
            }
            case WM_NCACTIVATE: {
                // Prevent DefWindowProc from drawing standard Win32 non-client caption strips on focus change
                return CallWindowProcW(state->OriginalWndProc, hwnd, msg, wParam, -1);
            }
            case WM_ERASEBKGND: {
                return 1;
            }
            case WM_NCHITTEST: {
                POINT pt{
                    static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
                    static_cast<LONG>(static_cast<short>(HIWORD(lParam)))
                };
                if (ScreenToClient(hwnd, &pt)) {
                    RECT rc{};
                    if (GetClientRect(hwnd, &rc)) {
                        if (!IsZoomed(hwnd)) {
                            constexpr LONG kBorderX = 6;
                            constexpr LONG kBorderTop = 4;
                            constexpr LONG kBorderBottom = 6;

                            const bool onLeft = pt.x >= 0 && pt.x < kBorderX;
                            const bool onRight = pt.x >= (rc.right - kBorderX) && pt.x < rc.right;
                            const bool onTop = pt.y >= 0 && pt.y < kBorderTop;
                            const bool onBottom = pt.y >= (rc.bottom - kBorderBottom) && pt.y < rc.bottom;

                            if (onTop && onLeft) return HTTOPLEFT;
                            if (onTop && onRight) return HTTOPRIGHT;
                            if (onBottom && onLeft) return HTBOTTOMLEFT;
                            if (onBottom && onRight) return HTBOTTOMRIGHT;
                            if (onLeft) return HTLEFT;
                            if (onRight) return HTRIGHT;
                            if (onTop) return HTTOP;
                            if (onBottom) return HTBOTTOM;
                        }

                        if (state->DragEnabled &&
                            pt.y >= 0 && pt.y < static_cast<LONG>(state->TitlebarHeight) &&
                            pt.x >= static_cast<LONG>(state->LeftExclude) &&
                            pt.x < (rc.right - static_cast<LONG>(state->RightExclude))) {
                            return HTCAPTION;
                        }

                        if (PtInRect(&rc, pt)) {
                            return HTCLIENT;
                        }
                    }
                }
                break;
            }
            default:
                break;
        }

        return CallWindowProcW(state->OriginalWndProc, hwnd, msg, wParam, lParam);
    }
#endif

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

    static void ApplyWin32CustomTitlebar(GLFWwindow* window, void** outState) {
        ApplyWin32DarkTitlebar(window);
#ifdef _WIN32
        if (!window || !outState) return;
        HWND hwnd = glfwGetWin32Window(window);
        if (!hwnd) return;

        if (HMODULE dwmapi = LoadLibraryA("dwmapi.dll")) {
            struct KiteDwmMargins {
                int cxLeftWidth;
                int cxRightWidth;
                int cyTopHeight;
                int cyBottomHeight;
            };
            using PFN_DwmExtendFrameIntoClientArea = HRESULT(WINAPI*)(HWND, const KiteDwmMargins*);
            auto extendFrame = reinterpret_cast<PFN_DwmExtendFrameIntoClientArea>(
                GetProcAddress(dwmapi, "DwmExtendFrameIntoClientArea"));
            if (extendFrame) {
                const KiteDwmMargins margins{ 0, 0, 1, 0 };
                extendFrame(hwnd, &margins);
            }
            FreeLibrary(dwmapi);
        }

        auto* state = new Win32CustomTitlebarState{};
        SetPropW(hwnd, kCustomTitlebarPropName, state);
        state->OriginalWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Win32CustomTitlebarWndProc)));
        *outState = state;

        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
#else
        (void)outState;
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
        m_Data.StartMaximized = props.Maximized;
        m_Data.Visible = !props.StartHidden;
        m_Data.CustomTitlebar = props.CustomTitlebar;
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

        if (props.StartHidden) {
            glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        } else if (props.Maximized) {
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

        if (m_Data.CustomTitlebar) {
            ApplyWin32CustomTitlebar(m_Window, &m_PlatformTitlebarState);
        } else {
            ApplyWin32DarkTitlebar(m_Window);
        }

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
        if (m_PlatformTitlebarState) {
#ifdef _WIN32
            if (m_Window) {
                if (HWND hwnd = glfwGetWin32Window(m_Window)) {
                    auto* state = static_cast<Win32CustomTitlebarState*>(m_PlatformTitlebarState);
                    if (state->OriginalWndProc) {
                        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(state->OriginalWndProc));
                    }
                    RemovePropW(hwnd, kCustomTitlebarPropName);
                }
            }
            delete static_cast<Win32CustomTitlebarState*>(m_PlatformTitlebarState);
#endif
            m_PlatformTitlebarState = nullptr;
        }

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

    void Window::Minimize() {
        if (m_Window) {
            glfwIconifyWindow(m_Window);
        }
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

    void Window::Show() {
        if (!m_Window || m_Data.Visible) {
            return;
        }
        m_Data.Visible = true;
#ifdef _WIN32
        if (HWND hwnd = glfwGetWin32Window(m_Window)) {
            ShowWindow(hwnd, m_Data.StartMaximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
        } else {
            glfwShowWindow(m_Window);
            if (m_Data.StartMaximized) {
                glfwMaximizeWindow(m_Window);
            }
            glfwFocusWindow(m_Window);
        }
#else
        glfwShowWindow(m_Window);
        if (m_Data.StartMaximized) {
            glfwMaximizeWindow(m_Window);
        }
        glfwFocusWindow(m_Window);
#endif
        glfwPollEvents();
        int actualWidth = 0, actualHeight = 0;
        glfwGetFramebufferSize(m_Window, &actualWidth, &actualHeight);
        if (actualWidth > 0 && actualHeight > 0) {
            m_Data.Width = static_cast<u32>(actualWidth);
            m_Data.Height = static_cast<u32>(actualHeight);
        }
    }

    void Window::Hide() {
        if (!m_Window || !m_Data.Visible) {
            return;
        }
        m_Data.Visible = false;
        glfwHideWindow(m_Window);
    }

    bool Window::IsMaximized() const {
        if (m_Window) {
            return glfwGetWindowAttrib(m_Window, GLFW_MAXIMIZED) == GLFW_TRUE;
        }
        return false;
    }

    bool Window::IsMinimized() const {
        if (m_Window) {
            return glfwGetWindowAttrib(m_Window, GLFW_ICONIFIED) == GLFW_TRUE;
        }
        return false;
    }

    void Window::GetFramebufferSize(u32& outWidth, u32& outHeight) const {
        outWidth = 0;
        outHeight = 0;
        if (!m_Window || IsMinimized()) {
            return;
        }
        int w = 0, h = 0;
        glfwGetFramebufferSize(m_Window, &w, &h);
        outWidth = (w > 0) ? static_cast<u32>(w) : 0u;
        outHeight = (h > 0) ? static_cast<u32>(h) : 0u;
    }

    f32 Window::GetContentScale() const {
        if (!m_Window) return 1.0f;
        float xscale = 1.0f, yscale = 1.0f;
        glfwGetWindowContentScale(m_Window, &xscale, &yscale);
        return (xscale > 0.25f && yscale > 0.25f) ? std::max(xscale, yscale) : 1.0f;
    }

    void Window::SetCustomTitlebarMetrics(u32 heightPx, u32 leftExcludePx, u32 rightExcludePx, bool dragEnabled) {
#ifdef _WIN32
        if (auto* state = static_cast<Win32CustomTitlebarState*>(m_PlatformTitlebarState)) {
            state->TitlebarHeight = heightPx;
            state->LeftExclude = leftExcludePx;
            state->RightExclude = rightExcludePx;
            state->DragEnabled = dragEnabled;
        }
#else
        (void)heightPx;
        (void)leftExcludePx;
        (void)rightExcludePx;
        (void)dragEnabled;
#endif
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
