#pragma once
#include <Axle/Types.hpp>
#include <Axle/JobSystem.hpp>
#include <string>
#include <vector>
#include <functional>
#include <memory>
#include <thread>
#include <mutex>
#include <atomic>
#include <filesystem>

namespace Axle {

    enum class CompilerStatus {
        Idle,
        Compiling,
        Success,
        Failed,
        Cancelled
    };

    struct CompilerDiagnostic {
        enum class Severity { Info, Warning, Error };
        Severity Level = Severity::Info;
        std::string File;
        int Line = 0;
        int Column = 0;
        std::string Code;    // e.g. "C2065" or "LNK1104"
        std::string Message; // e.g. "'myVar': undeclared identifier"
        std::string RawText;
    };

    struct CompilationResult {
        bool Success = false;
        bool Cancelled = false;
        int ExitCode = -1;
        double DurationSeconds = 0.0;
        std::string OutputLog;
        std::vector<CompilerDiagnostic> Diagnostics;
        int ErrorCount = 0;
        int WarningCount = 0;
        std::filesystem::path OutputDllPath;
    };

    // Immutable snapshot of compile parameters submitted to the compiler
    struct CompileRequest {
        std::filesystem::path WorkspaceDirectory;
        std::filesystem::path ProjectScriptsDirectory;
        std::filesystem::path IntermediateBuildDirectory;
        std::filesystem::path EngineSourceDirectory;
        std::filesystem::path EngineBuildDirectory;
        std::filesystem::path CMakeExecutable;
        std::string Generator;
        std::string GeneratorToolset;
        std::filesystem::path GeneratorInstance;
        std::string WindowsSDK;
#ifdef NDEBUG
        std::string BuildConfig = "Release";
#else
        std::string BuildConfig = "Debug";
#endif
        std::string Target = "AxleScripts";
        OwnerToken Owner = OwnerToken::Global();
        u64 RequestId = 0;
    };

    /**
     * @brief Editor-only asynchronous C++ script compiler (Axle::ScriptTooling).
     *
     * Supports both isolated per-project `<ProjectRoot>/Intermediate/Scripts/` CMake builds
     * and generic CMake build workspaces. Never linked into shipping AxleRuntime binaries.
     */
    class ScriptCompiler {
    public:
        using OnCompleteCallback = std::function<void(const CompilationResult&)>;

        static ScriptCompiler& Get();

        void SetWorkspaceDirectory(const std::filesystem::path& path) {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            m_WorkspaceDirectory = path;
        }
        std::filesystem::path GetWorkspaceDirectory() const {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            return m_WorkspaceDirectory;
        }

        void SetBuildConfig(const std::string& config) {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            m_BuildConfig = config;
        }
        std::string GetBuildConfig() const {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            return m_BuildConfig;
        }

        void SetTarget(const std::string& target) {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            m_Target = target;
        }
        std::string GetTarget() const {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            return m_Target;
        }

        // Prepare generated CMakeLists.txt & AutoScripts.inc for a project-local script build.
        static bool PrepareProjectScriptsBuild(
            const CompileRequest& request,
            std::filesystem::path& outGeneratedSourceDir,
            std::filesystem::path& outBuildDir,
            std::filesystem::path& outDllPath,
            bool& outNeedsConfigure,
            std::string& outError);

        // Snapshot current configuration into an immutable CompileRequest
        CompileRequest CreateRequest(const OwnerToken& owner = OwnerToken::Global()) const;

        bool CompileAsync(const CompileRequest& request, OnCompleteCallback onComplete = nullptr);
        bool CompileAsync(const OwnerToken& owner, OnCompleteCallback onComplete = nullptr);
        bool CompileAsync(OnCompleteCallback onComplete = nullptr);

        CompilationResult CompileSync(const CompileRequest& request);
        CompilationResult CompileSync();

        bool IsCompiling() const { return m_Status.load(std::memory_order_acquire) == CompilerStatus::Compiling; }

        CompilerStatus GetStatus() const { return m_Status.load(std::memory_order_acquire); }
        CompilationResult GetLastResult() const;
        std::string GetCurrentOutputLog() const;

        u64 GetActiveRequestId() const { return m_ActiveRequestId.load(std::memory_order_acquire); }

        static CompilerDiagnostic ParseDiagnosticLine(const std::string& line);

        void Cancel();
        void WaitForCompletion();
        void PollCompletion();

    private:
        ScriptCompiler();
        ~ScriptCompiler();

        ScriptCompiler(const ScriptCompiler&) = delete;
        ScriptCompiler& operator=(const ScriptCompiler&) = delete;

        bool RunSubprocess(const std::wstring& commandLine,
                           const std::filesystem::path& workingDir,
                           CompilationResult& result,
                           int& outExitCode,
                           bool ensureMSVCEnvironment = false,
                           const std::filesystem::path& msvcToolchainHint = {});
        CompilationResult ExecuteCompileProcess(const CompileRequest& request);

    private:
        mutable std::mutex m_ConfigMutex;
        std::filesystem::path m_WorkspaceDirectory;
#ifdef NDEBUG
        std::string m_BuildConfig = "Release";
#else
        std::string m_BuildConfig = "Debug";
#endif
        std::string m_Target = "AxleScripts";

        std::atomic<u64> m_NextRequestId{ 1 };
        std::atomic<u64> m_ActiveRequestId{ 0 };

        std::atomic<CompilerStatus> m_Status{ CompilerStatus::Idle };
        mutable std::mutex m_ResultMutex;
        CompilationResult m_LastResult;
        std::string m_LiveOutputLog;

        std::thread m_WorkerThread;
        std::atomic<bool> m_CancelRequested{ false };

        std::mutex m_ProcessMutex;
        void* m_ProcessHandle = nullptr;
        void* m_ProcessJobHandle = nullptr;
        std::thread::id m_OwnerThread = std::this_thread::get_id();

        std::mutex m_PendingMutex;
        std::function<void()> m_PendingCallback;
    };

}
