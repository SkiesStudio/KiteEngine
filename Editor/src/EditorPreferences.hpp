#pragma once

#include <functional>
#include <string>

namespace Kite {
    class Window;

    class EditorPreferences {
    public:
        using AsyncRenderChangedCallback = std::function<void(bool)>;

        static bool LoadVSync();
        static bool LoadUseAsyncRenderThread();

        void Open() { m_Open = true; }
        void SetAsyncRenderThread(bool enabled) { m_UseAsyncRenderThread = enabled; }
        bool GetUseAsyncRenderThread() const { return m_UseAsyncRenderThread; }
        void SetAsyncRenderChangedCallback(AsyncRenderChangedCallback cb) { m_OnAsyncRenderChanged = std::move(cb); }
        void Draw(Window& window);
        void Save(const Window& window);

    private:

        bool m_Open = false;
        bool m_UseAsyncRenderThread = true;
        AsyncRenderChangedCallback m_OnAsyncRenderChanged;
        std::string m_SaveError;
    };
}
