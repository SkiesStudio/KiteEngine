#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <string>
#include <filesystem>
#include <memory>
#include <vector>
#include <atomic>

namespace Kite {

    class Scene;

    struct HotReloadResult {
        bool Success = false;
        bool RequiresSimulationStop = false;
        std::string Message;
        uint32_t ScriptCount = 0;
        double DurationSeconds = 0.0;
    };

    /**
     * @brief Manages dynamic loading and zero-lock hot-reloading of KiteScripts.dll.
     * 
     * Uses the Shadow-Copy / Timestamp DLL pattern (Unreal Engine / Hazel style):
     * The compiler writes to KiteScripts.dll without ever being locked by Windows (LNK1104).
     * The engine copies KiteScripts.dll -> KiteScripts_Runtime_<timestamp>.dll and loads the copy.
     * Before reload, active scene entity fields are serialized into buffers, instances recreated,
     * and re-bound with new class code without any lost parameters.
     */
    class ScriptHotReloadManager {
    public:
        KITE_API static ScriptHotReloadManager& Get();

        /**
         * @brief Initialize the hot-reload manager with the source DLL path.
         * If empty, auto-detects KiteScripts.dll relative to executable.
         */
        KITE_API bool Initialize(const std::filesystem::path& sourceDllPath = {});
        KITE_API bool SwitchProjectModule(const std::filesystem::path& projectDllPath);
        bool IsStrictProjectMode() const { return m_StrictProjectMode; }

        /**
         * @brief Perform complete hot-reload:
         * 1. Preserves scene script states & field buffers
         * 2. Unloads old runtime DLL (FreeLibrary)
         * 3. Creates new timestamped shadow copy
         * 4. Loads new shadow copy (LoadLibrary)
         * 5. Re-registers scripts in ScriptRegistry
         * 6. Re-binds scene entities & restores fields to new instances
         */
        KITE_API HotReloadResult Reload(std::shared_ptr<Scene> activeScene = nullptr, bool isRuntimeActive = false);

        /**
         * @brief Unloads current module and deletes temporary shadow copies.
         */
        KITE_API void Shutdown();

        bool IsLoaded() const { return m_ModuleHandle != nullptr; }
        uint64_t GetModuleGeneration() const { return m_ModuleGeneration.load(std::memory_order_acquire); }
        const std::filesystem::path& GetSourceDllPath() const { return m_SourceDllPath; }
        const std::filesystem::path& GetCurrentRuntimeDllPath() const { return m_CurrentRuntimeDllPath; }
        KITE_API uint32_t GetLoadedScriptCount() const;

        KITE_API void SyncInputContext(void* windowContext = nullptr);

        void SetActiveScene(std::shared_ptr<Scene> scene) { m_ActiveScene = scene; }
        KITE_API void RegisterScene(Scene* scene);
        KITE_API void UnregisterScene(Scene* scene);

    private:
        ScriptHotReloadManager() = default;
        KITE_API ~ScriptHotReloadManager();

        ScriptHotReloadManager(const ScriptHotReloadManager&) = delete;
        ScriptHotReloadManager& operator=(const ScriptHotReloadManager&) = delete;

        KITE_API void CleanupOldShadowCopies();
        KITE_API std::filesystem::path ResolveSourceDllPath(const std::filesystem::path& requestedPath) const;

    private:
        std::atomic<uint64_t> m_ModuleGeneration{ 1 };
        void* m_ModuleHandle = nullptr;
        void* m_WindowContext = nullptr;
        std::filesystem::path m_SourceDllPath;
        std::filesystem::path m_CurrentRuntimeDllPath;
        std::vector<std::filesystem::path> m_OldRuntimeDlls;
        std::weak_ptr<Scene> m_ActiveScene;
        std::vector<Scene*> m_Scenes;
        bool m_Reloading = false;
        bool m_StrictProjectMode = false;
    };

}
