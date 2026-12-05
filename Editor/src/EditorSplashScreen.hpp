#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace Kite {

    // Native borderless startup splash screen running on its own Win32 message thread
    // so progress updates and animation remain smooth even during synchronous init.
    class EditorSplashScreen {
    public:
        EditorSplashScreen() = default;
        ~EditorSplashScreen();

        EditorSplashScreen(const EditorSplashScreen&) = delete;
        EditorSplashScreen& operator=(const EditorSplashScreen&) = delete;

        void Start(std::string_view projectName, std::string_view backendName);
        void SetProgress(float fraction, std::string_view stageText, std::string_view detailText = {});
        void RecordShaderEvent(std::string_view shaderName, std::string_view entryPoint, bool cacheHit);
        void Close();

    private:
        void ThreadMain();

        struct State {
            float TargetFraction = 0.0f;
            float DisplayedFraction = 0.0f;
            std::string ProjectLabel;
            std::string BackendLabel;
            std::string StageText = "Starting Kite Editor...";
            std::string DetailText = "Preparing subsystems...";
            uint64_t CacheHitCount = 0;
            uint64_t CompiledCount = 0;
            bool Closing = false;
        };

        std::mutex m_Mutex;
        std::condition_variable m_ReadyCv;
        State m_State{};
        void* m_Hwnd = nullptr;
        std::thread m_Thread;
        std::atomic<bool> m_Started{false};
        std::atomic<bool> m_ThreadReady{false};
    };

} // namespace Kite
