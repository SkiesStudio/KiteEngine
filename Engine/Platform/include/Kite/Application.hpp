#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/Layer.hpp>
#include <Kite/LayerStack.hpp>
#include <Kite/Window.hpp>
#include <Kite/ApplicationUI.hpp>

#include <atomic>
#include <string>
#include <string_view>
#include <memory>
#include <vector>
#include <functional>

namespace Kite {

    class IApplicationService {
    public:
        virtual ~IApplicationService() = default;
        virtual const char* GetName() const = 0;
        virtual void OnInit() {}
        virtual void OnUpdate(Timestep ts) {}
        virtual void OnShutdown() {}
    };

    struct ApplicationSpecification {
        std::string Name = "Kite Application";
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

        // Optional host service callback for renderer shutdown
        std::function<void()> RendererShutdownCallback = nullptr;
    };

    class Application {
    public:
        KITE_API Application(const ApplicationSpecification& spec = ApplicationSpecification());
        KITE_API virtual ~Application();

        // Run the main game loop
        KITE_API bool Run(uint32_t frameLimit = 0);
        uint64_t GetCompletedFrameCount() const { return m_CompletedFrames; }
        uint64_t GetProfilerFrameIndex() const { return m_ProfilerFrameIndex; }

        // Request graceful shutdown
        KITE_API void Close();
        KITE_API static void RequestExternalShutdown() noexcept;
        KITE_API static void ResetExternalShutdown() noexcept;
        KITE_API static bool IsExternalShutdownRequested() noexcept;

        KITE_API void PushLayer(std::shared_ptr<Layer> layer);
        KITE_API void PopLayer(std::shared_ptr<Layer> layer);

        KITE_API void SetUIContext(std::unique_ptr<ApplicationUIContext> uiContext);
        ApplicationUIContext* GetUIContext() { return m_UIContext.get(); }
        KITE_API void SetRenderContext(std::unique_ptr<ApplicationRenderContext> context);
        ApplicationRenderContext* GetRenderContext() { return m_RenderContext.get(); }

        Window& GetWindow() { return *m_Window; }
        const Window& GetWindow() const { return *m_Window; }

        // Explicit service ownership
        KITE_API void RegisterService(std::shared_ptr<IApplicationService> service);
        KITE_API void UnregisterService(std::string_view name);
        KITE_API std::shared_ptr<IApplicationService> GetService(std::string_view name) const;

        template<typename T>
        std::shared_ptr<T> GetService() const {
            for (const auto& svc : m_Services) {
                if (auto casted = std::dynamic_pointer_cast<T>(svc)) {
                    return casted;
                }
            }
            return nullptr;
        }

        const std::vector<std::shared_ptr<IApplicationService>>& GetServices() const { return m_Services; }

        KITE_API static Application& Get();

    private:
        ApplicationSpecification m_Specification;
        std::unique_ptr<Window> m_Window;
        std::unique_ptr<ApplicationUIContext> m_UIContext;
        std::unique_ptr<ApplicationRenderContext> m_RenderContext;
        LayerStack m_LayerStack;
        std::vector<std::shared_ptr<IApplicationService>> m_Services;

        std::atomic<bool> m_Running{true};
        uint64_t m_CompletedFrames = 0;
        uint64_t m_ProfilerFrameIndex = 0;
        f32 m_LastFrameTime = 0.0f;

        static Application* s_Instance;
    };

}
