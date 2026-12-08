#include <Kite/Application.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/Input.hpp>
#include <Kite/Log.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Profiler.hpp>
#include <GLFW/glfw3.h>
#include <atomic>
#include <stdexcept>

namespace Kite {

    namespace {
        std::atomic<bool> s_ExternalShutdownRequested{false};
    }

    Application* Application::s_Instance = nullptr;

    Application& Application::Get() { return *s_Instance; }

    void Application::RequestExternalShutdown() noexcept {
        s_ExternalShutdownRequested.store(true, std::memory_order_release);
    }

    void Application::ResetExternalShutdown() noexcept {
        s_ExternalShutdownRequested.store(false, std::memory_order_release);
    }

    bool Application::IsExternalShutdownRequested() noexcept {
        return s_ExternalShutdownRequested.load(std::memory_order_acquire);
    }

    Application::Application(const ApplicationSpecification& spec)
        : m_Specification(spec) {
        s_Instance = this;

        // 1. Initialize logging
        Log::Init();

        // 2. Initialize unified Job System
        JobSystem::Init();
        KITE_PROFILE_THREAD("MainThread");

        // 3. Create platform window
        WindowProps props;
        props.Title = spec.Name;
        props.Width = spec.Width;
        props.Height = spec.Height;
        props.VSync = spec.VSync;
        props.Maximized = spec.Maximized;
        props.StartHidden = spec.StartHidden;
        props.CustomTitlebar = spec.CustomTitlebar;
        props.GraphicsBackend = spec.GraphicsBackend;

        try {
            m_Window = std::make_unique<Window>(props);
            if (!m_Window->GetNativeWindow()) throw std::runtime_error("Application window creation failed");

            // 4. Setup window resize callback
            m_Window->SetWindowResizeCallback([this](const WindowResizeEvent& e) {
                if (m_RenderContext) {
                    m_RenderContext->OnWindowResize(e.Width, e.Height);
                }
                if (e.Width > 0 && e.Height > 0) {
                    for (auto& layer : m_LayerStack) {
                        layer->OnWindowResize(e.Width, e.Height);
                    }
                }
            });

            // 5.1 Setup OS file drop callback
            m_Window->SetWindowDropCallback([this](const std::vector<std::string>& paths) {
                for (auto& layer : m_LayerStack) {
                    layer->OnFileDrop(paths);
                }
            });

            KITE_CORE_INFO("Application '{0}' initialized successfully ({1}x{2})", spec.Name, spec.Width, spec.Height);
        } catch (...) {
            if (m_Specification.RendererShutdownCallback) m_Specification.RendererShutdownCallback();
            m_Window.reset();
            JobSystem::Shutdown();
            s_Instance = nullptr;
            throw;
        }
    }

    Application::~Application() {
        // Admitted jobs may still use layer-owned scene, GPU or physics resources.
        JobSystem::WaitForAll();
        KITE_CORE_INFO("Application::~Application -> [1/6] Clear LayerStack");
        m_LayerStack.Clear();

        KITE_CORE_INFO("Application::~Application -> [2/6] Drain deferred completions");
        JobSystem::PumpMainThreadCompletions();

        KITE_CORE_INFO("Application::~Application -> [3/6] Shutdown UIContext");
        if (m_RenderContext) { m_RenderContext->Shutdown(); m_RenderContext.reset(); }
        if (m_UIContext) {
            m_UIContext->Shutdown();
            m_UIContext.reset();
        }

        KITE_CORE_INFO("Application::~Application -> [4/6] Shutdown Services in reverse registration order");
        for (auto it = m_Services.rbegin(); it != m_Services.rend(); ++it) {
            if (*it) {
                KITE_CORE_INFO("Application::~Application -> Shutdown service '{0}'", (*it)->GetName());
                (*it)->OnShutdown();
            }
        }
        m_Services.clear();

        if (m_Specification.RendererShutdownCallback) {
            m_Specification.RendererShutdownCallback();
        }

        KITE_CORE_INFO("Application::~Application -> [5/6] Shutdown Subsystems & JobSystem");
        KITE_CORE_INFO("Application::~Application -> [6/6] Complete ('{0}' shut down)", m_Specification.Name);
        EngineSubsystemRegistry::Get().ShutdownAll();
        if (JobSystem::IsInitialized()) {
            JobSystem::Shutdown();
        }
        s_Instance = nullptr;
    }

    void Application::RegisterService(std::shared_ptr<IApplicationService> service) {
        if (!service) return;
        service->OnInit();
        m_Services.push_back(std::move(service));
    }

    void Application::UnregisterService(std::string_view name) {
        for (auto it = m_Services.begin(); it != m_Services.end(); ++it) {
            if (*it && (*it)->GetName() == name) {
                (*it)->OnShutdown();
                m_Services.erase(it);
                return;
            }
        }
    }

    std::shared_ptr<IApplicationService> Application::GetService(std::string_view name) const {
        for (const auto& svc : m_Services) {
            if (svc && svc->GetName() == name) {
                return svc;
            }
        }
        return nullptr;
    }

    void Application::SetUIContext(std::unique_ptr<ApplicationUIContext> uiContext) {
        if (m_RenderContext) { m_RenderContext->Shutdown(); m_RenderContext.reset(); }
        if (m_UIContext) {
            m_UIContext->Shutdown();
        }
        m_UIContext = std::move(uiContext);
        if (m_UIContext && m_Window) {
            m_UIContext->Init(m_Window->GetNativeWindow());
        }
    }

    void Application::SetRenderContext(std::unique_ptr<ApplicationRenderContext> context) {
        if (m_RenderContext) m_RenderContext->Shutdown();
        m_RenderContext = std::move(context);
    }

    void Application::Close() {
        m_Running.store(false, std::memory_order_release);
    }

    void Application::PushLayer(std::shared_ptr<Layer> layer) {
        m_LayerStack.PushLayer(layer);
    }

    void Application::PopLayer(std::shared_ptr<Layer> layer) {
        m_LayerStack.PopLayer(layer);
    }

    bool Application::Run(uint32_t frameLimit) {
        uint32_t frames = 0;
        while (m_Running.load(std::memory_order_acquire) &&
               !IsExternalShutdownRequested() &&
               !m_Window->ShouldClose() &&
               (!frameLimit || frames < frameLimit)) {
            ++m_ProfilerFrameIndex;
            KITE_PROFILE_FRAME(m_ProfilerFrameIndex);
            Input::SetMouseScrollY(0.0f);
            {
                KITE_PROFILE_SCOPE_CAT("Window::PollEvents", "Platform");
                m_Window->PollEvents();
            }
            JobSystem::RunPinnedTasks();
            JobSystem::PumpMainThreadCompletions();

            const auto time = static_cast<f32>(glfwGetTime());
            Timestep ts = time - m_LastFrameTime;
            m_LastFrameTime = time;

            // Update registered application services
            {
                KITE_PROFILE_SCOPE_CAT("Application::ServicesOnUpdate", "Engine");
                for (auto& service : m_Services) {
                    service->OnUpdate(ts);
                }
            }

            // Update layers
            {
                KITE_PROFILE_SCOPE_CAT("Application::LayersOnUpdate", "Engine");
                for (auto& layer : m_LayerStack) {
                    layer->OnUpdate(ts);
                }
            }

            // Render UI overlay if present
            if (m_UIContext) {
                KITE_PROFILE_SCOPE_CAT("Application::ImGuiRender", "UI");
                m_UIContext->Begin();
                for (auto& layer : m_LayerStack) {
                    layer->OnImGuiRender();
                }
                m_UIContext->End();
                if (!m_UIContext->IsOperational()) {
#if KITE_ENABLE_PROFILER
                    ProfilerSession::Get().EndFrame();
#endif
                    m_Running.store(false, std::memory_order_release);
                    return false;
                }
            }

            if (m_RenderContext) {
                KITE_PROFILE_SCOPE_CAT("Application::Present", "Render");
                if (!m_RenderContext->Present(*m_Window)) {
#if KITE_ENABLE_PROFILER
                    ProfilerSession::Get().EndFrame();
#endif
                    m_Running.store(false, std::memory_order_release);
                    return false;
                }
            }

#if KITE_ENABLE_PROFILER
            ProfilerSession::Get().EndFrame();
#endif
            ++m_CompletedFrames;
            ++frames;
        }
        if (m_RenderContext && !m_RenderContext->Flush()) {
            return false;
        }
        return true;
    }

}
