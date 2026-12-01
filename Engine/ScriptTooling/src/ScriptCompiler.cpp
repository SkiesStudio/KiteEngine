#include <Kite/ScriptCompiler.hpp>
#include <Kite/BuildEnvironment.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
#endif

namespace Kite {

    namespace {

        bool IsSafeCmakeIdentifier(const std::string& value) {
            return !value.empty() &&
                   value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == std::string::npos;
        }

        bool WriteFileIfChanged(const std::filesystem::path& path, const std::string& content, bool* outChanged = nullptr) {
            std::error_code ec;
            if (std::filesystem::exists(path, ec)) {
                std::ifstream existing(path, std::ios::binary);
                if (existing) {
                    std::string current((std::istreambuf_iterator<char>(existing)), std::istreambuf_iterator<char>());
                    if (current == content) {
                        if (outChanged) *outChanged = false;
                        return true;
                    }
                }
            }
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) return false;
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            out.close();
            if (!out) return false;
            if (outChanged) *outChanged = true;
            return true;
        }

        std::string QuoteCmakeArg(const std::string& raw) {
            std::string escaped;
            escaped.reserve(raw.size() + 2);
            escaped.push_back('"');
            for (char ch : raw) {
                if (ch == '"' || ch == '\\') escaped.push_back('\\');
                escaped.push_back(ch);
            }
            escaped.push_back('"');
            return escaped;
        }

        std::wstring QuoteWinArg(const std::wstring& raw) {
            std::wstring out = L"\"";
            size_t backslashes = 0;
            for (wchar_t ch : raw) {
                if (ch == L'\\') {
                    ++backslashes;
                } else if (ch == L'"') {
                    out.append(backslashes * 2 + 1, L'\\');
                    out.push_back(L'"');
                    backslashes = 0;
                } else {
                    out.append(backslashes, L'\\');
                    backslashes = 0;
                    out.push_back(ch);
                }
            }
            out.append(backslashes * 2, L'\\');
            out.push_back(L'"');
            return out;
        }

        std::string LowercaseString(std::string value) {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return value;
        }

    } // namespace

    ScriptCompiler& ScriptCompiler::Get() {
        static ScriptCompiler s_Instance;
        return s_Instance;
    }

    ScriptCompiler::ScriptCompiler() {
        // Auto-detect workspace directory containing a build folder when running outside project-isolated mode
        std::filesystem::path current = std::filesystem::current_path();
        while (!current.empty() && current != current.root_path()) {
            if (std::filesystem::exists(current / "CMakeLists.txt") &&
                (std::filesystem::exists(current / "build") || std::filesystem::exists(current / "Engine"))) {
                m_WorkspaceDirectory = current;
                break;
            }
            current = current.parent_path();
        }

        if (m_WorkspaceDirectory.empty()) {
            m_WorkspaceDirectory = std::filesystem::current_path();
        }
    }

    ScriptCompiler::~ScriptCompiler() {
        Cancel();
        WaitForCompletion();
    }

    CompileRequest ScriptCompiler::CreateRequest(const OwnerToken& owner) const {
        CompileRequest request;
        {
            std::lock_guard<std::mutex> lock(m_ConfigMutex);
            request.WorkspaceDirectory = m_WorkspaceDirectory;
            request.BuildConfig = m_BuildConfig;
            request.Target = m_Target;
        }
        request.Owner = owner;
        request.RequestId = const_cast<ScriptCompiler*>(this)->m_NextRequestId.fetch_add(1, std::memory_order_relaxed);
        return request;
    }

    void ScriptCompiler::Cancel() {
        m_CancelRequested.store(true, std::memory_order_release);
#ifdef _WIN32
        std::lock_guard<std::mutex> lock(m_ProcessMutex);
        if (m_ProcessJobHandle) TerminateJobObject((HANDLE)m_ProcessJobHandle, 1);
#endif
    }

    void ScriptCompiler::WaitForCompletion() {
        if (std::this_thread::get_id() != m_OwnerThread) {
            KITE_ERROR("Compiler join rejected outside the operation owner thread");
            return;
        }
        if (m_WorkerThread.joinable()) {
            m_WorkerThread.join();
        }

        PollCompletion();
    }

    void ScriptCompiler::PollCompletion() {
        if (std::this_thread::get_id() != m_OwnerThread || JobSystem::GetActiveTaskDepth() > 0) return;
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(m_PendingMutex);
            cb = std::move(m_PendingCallback);
        }
        if (cb) cb();
    }

    CompilationResult ScriptCompiler::GetLastResult() const {
        std::lock_guard<std::mutex> lock(m_ResultMutex);
        return m_LastResult;
    }

    std::string ScriptCompiler::GetCurrentOutputLog() const {
        std::lock_guard<std::mutex> lock(m_ResultMutex);
        return m_LiveOutputLog;
    }

    CompilerDiagnostic ScriptCompiler::ParseDiagnosticLine(const std::string& line) {
        CompilerDiagnostic diag;
        diag.RawText = line;
        diag.Level = CompilerDiagnostic::Severity::Info;

        static const std::regex msvcFileDiagRegex(R"((.+?)\((\d+)(?:,(\d+))?\)\s*:\s*(error|fatal error|warning)\s*([A-Za-z0-9]+)?\s*:\s*(.*))");
        static const std::regex linkDiagRegex(R"(LINK\s*:\s*(fatal error|error|warning)\s*([A-Za-z0-9]+)?\s*:\s*(.*))");
        static const std::regex cmakeDiagRegex(R"(CMake (Error|Warning)(?: at (.+?):(\d+))?.*:\s*(.*))");

        std::smatch match;
        if (std::regex_search(line, match, msvcFileDiagRegex)) {
            diag.File = match[1].str();
            diag.Line = std::stoi(match[2].str());
            if (match[3].matched) {
                diag.Column = std::stoi(match[3].str());
            }
            std::string severityStr = match[4].str();
            diag.Level = (severityStr == "warning") ? CompilerDiagnostic::Severity::Warning : CompilerDiagnostic::Severity::Error;
            if (match[5].matched) diag.Code = match[5].str();
            diag.Message = match[6].str();
            return diag;
        }

        if (std::regex_search(line, match, linkDiagRegex)) {
            std::string severityStr = match[1].str();
            diag.Level = (severityStr == "warning") ? CompilerDiagnostic::Severity::Warning : CompilerDiagnostic::Severity::Error;
            if (match[2].matched) diag.Code = match[2].str();
            diag.Message = match[3].str();
            return diag;
        }

        if (std::regex_search(line, match, cmakeDiagRegex)) {
            std::string severityStr = match[1].str();
            diag.Level = (severityStr == "Warning") ? CompilerDiagnostic::Severity::Warning : CompilerDiagnostic::Severity::Error;
            if (match[2].matched) diag.File = match[2].str();
            if (match[3].matched) diag.Line = std::stoi(match[3].str());
            diag.Message = match[4].str();
            return diag;
        }

        if (line.find("error:") != std::string::npos || line.find("error C") != std::string::npos || line.find("fatal error") != std::string::npos) {
            diag.Level = CompilerDiagnostic::Severity::Error;
            diag.Message = line;
        } else if (line.find("warning:") != std::string::npos || line.find("warning C") != std::string::npos) {
            diag.Level = CompilerDiagnostic::Severity::Warning;
            diag.Message = line;
        }

        return diag;
    }

    bool ScriptCompiler::PrepareProjectScriptsBuild(
        const CompileRequest& request,
        std::filesystem::path& outGeneratedSourceDir,
        std::filesystem::path& outBuildDir,
        std::filesystem::path& outDllPath,
        bool& outNeedsConfigure,
        std::string& outError) {

        if (!IsSafeCmakeIdentifier(request.BuildConfig) || !IsSafeCmakeIdentifier(request.Target)) {
            outError = "Invalid compiler build configuration or target name.";
            return false;
        }
        if (request.ProjectScriptsDirectory.empty() || request.IntermediateBuildDirectory.empty() || request.EngineBuildDirectory.empty()) {
            outError = "Project script compilation requires ProjectScriptsDirectory, IntermediateBuildDirectory, and EngineBuildDirectory.";
            return false;
        }

        const std::filesystem::path sdkConfig =
            request.EngineBuildDirectory / "ScriptSDK" / request.BuildConfig / "ScriptSDKConfig.cmake";
        if (!std::filesystem::is_regular_file(sdkConfig)) {
            outError = "Missing generated ScriptSDKConfig.cmake at: " + PathToUtf8(sdkConfig);
            return false;
        }

        std::vector<std::filesystem::path> headers;
        std::vector<std::filesystem::path> sources;
        if (std::filesystem::is_directory(request.ProjectScriptsDirectory)) {
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(request.ProjectScriptsDirectory, ec), end; it != end && !ec; ++it) {
                if (!it->is_regular_file(ec)) continue;
                const std::string filename = PathToUtf8(it->path().filename());
                if (filename == "ScriptsModule.hpp" || filename == "ScriptsModule.cpp") continue;
                const std::string ext = LowercaseString(PathToUtf8(it->path().extension()));
                if (ext == ".hpp" || ext == ".h") {
                    headers.push_back(it->path().lexically_normal());
                } else if (ext == ".cpp") {
                    sources.push_back(it->path().lexically_normal());
                }
            }
            if (ec) {
                outError = "Failed while scanning project Scripts directory: " + ec.message();
                return false;
            }
        }

        auto sortByGeneric = [](const std::filesystem::path& a, const std::filesystem::path& b) {
            return PathToUtf8(a.generic_u8string()) < PathToUtf8(b.generic_u8string());
        };
        std::sort(headers.begin(), headers.end(), [](const auto& a, const auto& b) {
            return a.generic_string() < b.generic_string();
        });
        std::sort(sources.begin(), sources.end(), [](const auto& a, const auto& b) {
            return a.generic_string() < b.generic_string();
        });
        (void)sortByGeneric;

        outGeneratedSourceDir = (request.IntermediateBuildDirectory / "generated").lexically_normal();
        outBuildDir = (request.IntermediateBuildDirectory / "build").lexically_normal();
        const std::filesystem::path binDir = (request.IntermediateBuildDirectory / "bin").lexically_normal();
        outDllPath = (binDir / request.BuildConfig / (request.Target + ".dll")).lexically_normal();

        std::ostringstream autoInc;
        autoInc << "// Auto-generated script includes for project scripts\n#pragma once\n";
        for (const auto& header : headers) {
            autoInc << "#include " << QuoteCmakeArg(PathToUtf8(header.generic_string())) << "\n";
        }
        if (!WriteFileIfChanged(outGeneratedSourceDir / "AutoScripts.inc", autoInc.str())) {
            outError = "Failed to write generated AutoScripts.inc in " + PathToUtf8(outGeneratedSourceDir);
            return false;
        }

        std::ostringstream cmake;
        cmake << "cmake_minimum_required(VERSION 3.22)\n";
        cmake << "project(KiteProjectScripts LANGUAGES CXX)\n";
        cmake << "set(CMAKE_CXX_STANDARD 20)\n";
        cmake << "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n";
        cmake << "set(CMAKE_CXX_EXTENSIONS OFF)\n";
        cmake << "include(" << QuoteCmakeArg(PathToUtf8(sdkConfig.generic_string())) << ")\n";
        cmake << "add_library(" << request.Target << " SHARED\n";
        cmake << "    \"${KITE_SCRIPTS_MODULE_SOURCE}\"\n";
        for (const auto& src : sources) {
            cmake << "    " << QuoteCmakeArg(PathToUtf8(src.generic_string())) << "\n";
        }
        cmake << ")\n";
        cmake << "set_target_properties(" << request.Target << " PROPERTIES\n";
        cmake << "    OUTPUT_NAME " << QuoteCmakeArg(request.Target) << "\n";
        cmake << "    RUNTIME_OUTPUT_DIRECTORY " << QuoteCmakeArg(PathToUtf8(binDir.generic_string())) << "\n";
        cmake << ")\n";
        cmake << "target_include_directories(" << request.Target << " PRIVATE\n";
        cmake << "    " << QuoteCmakeArg(PathToUtf8(outGeneratedSourceDir.generic_string())) << "\n";
        cmake << "    " << QuoteCmakeArg(PathToUtf8(request.ProjectScriptsDirectory.generic_string())) << "\n";
        cmake << "    ${KITE_SCRIPTS_SDK_INCLUDE_DIRS}\n";
        cmake << ")\n";
        cmake << "target_compile_definitions(" << request.Target << " PRIVATE ${KITE_SCRIPTS_SDK_COMPILE_DEFS})\n";
        cmake << "target_link_libraries(" << request.Target << " PRIVATE ${KITE_SCRIPTS_SDK_LIBRARIES})\n";
        cmake << "if(MSVC)\n";
        cmake << "    target_compile_options(" << request.Target << " PRIVATE /FS)\n";
        cmake << "endif()\n";

        bool cmakeChanged = false;
        if (!WriteFileIfChanged(outGeneratedSourceDir / "CMakeLists.txt", cmake.str(), &cmakeChanged)) {
            outError = "Failed to write generated project script CMakeLists.txt in " + PathToUtf8(outGeneratedSourceDir);
            return false;
        }

        const std::string cachedGenerator = ReadCMakeCacheGenerator(outBuildDir);
        const bool generatorChanged =
            !cachedGenerator.empty() && !request.Generator.empty() && cachedGenerator != request.Generator;
        if (generatorChanged) {
            std::error_code removeEc;
            std::filesystem::remove(outBuildDir / "CMakeCache.txt", removeEc);
            std::filesystem::remove_all(outBuildDir / "CMakeFiles", removeEc);
        }

        outNeedsConfigure = cmakeChanged || generatorChanged || !std::filesystem::exists(outBuildDir / "CMakeCache.txt");
        return true;
    }

    bool ScriptCompiler::CompileAsync(const CompileRequest& request, OnCompleteCallback onComplete) {
        if (std::this_thread::get_id() != m_OwnerThread) return false;
        if (m_Status.load(std::memory_order_acquire) == CompilerStatus::Compiling) {
            KITE_WARN("ScriptCompiler: CompileAsync called while a build is already in progress!");
            return false;
        }

        WaitForCompletion();

        m_CancelRequested.store(false, std::memory_order_release);
        m_ActiveRequestId.store(request.RequestId, std::memory_order_release);
        m_Status.store(CompilerStatus::Compiling, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LiveOutputLog.clear();
            m_LastResult = CompilationResult();
        }

        m_WorkerThread = std::thread([this, request, onComplete]() {
            CompilationResult result = ExecuteCompileProcess(request);

            const bool wasCancelled = m_CancelRequested.load(std::memory_order_acquire);
            if (wasCancelled) {
                result.Cancelled = true;
                result.Success = false;
            }

            {
                std::lock_guard<std::mutex> lock(m_ResultMutex);
                m_LastResult = result;
                m_Status.store(
                    result.Success ? CompilerStatus::Success :
                    (result.Cancelled ? CompilerStatus::Cancelled : CompilerStatus::Failed),
                    std::memory_order_release
                );
            }

            if (onComplete) {
                auto delivered = std::make_shared<std::atomic<bool>>(false);
                auto delivery = [onComplete, result, owner = request.Owner, delivered]() {
                    if (!delivered->exchange(true, std::memory_order_acq_rel) && owner.IsValid()) onComplete(result);
                };
                {
                    std::lock_guard<std::mutex> lock(m_PendingMutex);
                    m_PendingCallback = delivery;
                }
                JobSystem::PostToMainThread(request.Owner, std::move(delivery));
            }
        });

        return true;
    }

    bool ScriptCompiler::CompileAsync(const OwnerToken& owner, OnCompleteCallback onComplete) {
        return CompileAsync(CreateRequest(owner), std::move(onComplete));
    }

    bool ScriptCompiler::CompileAsync(OnCompleteCallback onComplete) {
        return CompileAsync(OwnerToken::Global(), std::move(onComplete));
    }

    CompilationResult ScriptCompiler::CompileSync(const CompileRequest& request) {
        if (std::this_thread::get_id() != m_OwnerThread) return {};
        if (m_Status.load(std::memory_order_acquire) == CompilerStatus::Compiling) {
            WaitForCompletion();
            return GetLastResult();
        }

        m_CancelRequested.store(false, std::memory_order_release);
        m_ActiveRequestId.store(request.RequestId, std::memory_order_release);
        m_Status.store(CompilerStatus::Compiling, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LiveOutputLog.clear();
            m_LastResult = CompilationResult();
        }

        CompilationResult result = ExecuteCompileProcess(request);
        const bool wasCancelled = m_CancelRequested.load(std::memory_order_acquire);
        if (wasCancelled) {
            result.Cancelled = true;
            result.Success = false;
        }

        {
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LastResult = result;
            m_Status.store(
                result.Success ? CompilerStatus::Success :
                (result.Cancelled ? CompilerStatus::Cancelled : CompilerStatus::Failed),
                std::memory_order_release
            );
        }

        return result;
    }

    CompilationResult ScriptCompiler::CompileSync() {
        return CompileSync(CreateRequest());
    }

    bool ScriptCompiler::RunSubprocess(
        const std::wstring& commandLine,
        const std::filesystem::path& workingDir,
        CompilationResult& result,
        int& outExitCode,
        bool ensureMSVCEnvironment,
        const std::filesystem::path& msvcToolchainHint) {
        outExitCode = -1;
#ifdef _WIN32
        if (m_CancelRequested.load(std::memory_order_acquire)) {
            result.Cancelled = true;
            outExitCode = 1;
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LiveOutputLog += "Compilation cancelled before process creation.\n";
            return false;
        }

        std::vector<wchar_t> envBlock;
        if (ensureMSVCEnvironment) {
            std::string envError;
            envBlock = BuildMSVCChildEnvironmentBlock(msvcToolchainHint, &envError);
            if (envBlock.empty() && !envError.empty()) {
                std::lock_guard<std::mutex> lock(m_ResultMutex);
                m_LiveOutputLog += envError + "\n";
                return false;
            }
        }

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.bInheritHandle = TRUE;
        sa.lpSecurityDescriptor = nullptr;

        HANDLE hReadPipe = nullptr;
        HANDLE hWritePipe = nullptr;
        if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LiveOutputLog += "Failed to create I/O pipes for compiler execution.\n";
            return false;
        }
        SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{};
        si.cb = sizeof(STARTUPINFOW);
        si.hStdOutput = hWritePipe;
        si.hStdError = hWritePipe;
        si.dwFlags |= STARTF_USESTDHANDLES;

        PROCESS_INFORMATION pi{};
        std::wstring mutableCmd = commandLine;
        const std::wstring workingDirW = workingDir.empty() ? std::wstring{} : workingDir.wstring();

        const DWORD createFlags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (envBlock.empty() ? 0u : CREATE_UNICODE_ENVIRONMENT);
        BOOL processCreated = CreateProcessW(
            nullptr,
            mutableCmd.data(),
            nullptr,
            nullptr,
            TRUE,
            createFlags,
            envBlock.empty() ? nullptr : envBlock.data(),
            workingDirW.empty() ? nullptr : workingDirW.c_str(),
            &si,
            &pi
        );

        CloseHandle(hWritePipe);

        if (!processCreated) {
            DWORD err = GetLastError();
            CloseHandle(hReadPipe);
            outExitCode = static_cast<int>(err);
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LiveOutputLog += "Failed to spawn compile process: error code " + std::to_string(err) + "\n";
            return false;
        }

        HANDLE processJob = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!processJob || !SetInformationJobObject(processJob, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
            !AssignProcessToJobObject(processJob, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 1);
            if (processJob) CloseHandle(processJob);
            CloseHandle(hReadPipe);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            m_LiveOutputLog += "Failed to establish compiler process-tree ownership.\n";
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(m_ProcessMutex);
            m_ProcessHandle = pi.hProcess;
            m_ProcessJobHandle = processJob;
            if (m_CancelRequested.load(std::memory_order_acquire)) {
                TerminateJobObject(processJob, 1);
            } else if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
                TerminateJobObject(processJob, 1);
            }
        }

        char buffer[2048];
        DWORD bytesRead = 0;
        std::string lineAccumulator;

        for (;;) {
            DWORD available = 0;
            if (!PeekNamedPipe(hReadPipe, nullptr, 0, nullptr, &available, nullptr)) break;
            if (available == 0) {
                if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) break;
                continue;
            }
            if (!ReadFile(hReadPipe, buffer, std::min<DWORD>(available, sizeof(buffer) - 1), &bytesRead, nullptr) || bytesRead == 0) break;
            buffer[bytesRead] = '\0';
            std::string chunk(buffer, bytesRead);

            {
                std::lock_guard<std::mutex> lock(m_ResultMutex);
                m_LiveOutputLog += chunk;
            }

            lineAccumulator += chunk;
            size_t newlinePos = 0;
            while ((newlinePos = lineAccumulator.find('\n')) != std::string::npos) {
                std::string line = lineAccumulator.substr(0, newlinePos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                lineAccumulator.erase(0, newlinePos + 1);

                CompilerDiagnostic diag = ParseDiagnosticLine(line);
                if (diag.Level == CompilerDiagnostic::Severity::Error) {
                    result.ErrorCount++;
                    result.Diagnostics.push_back(std::move(diag));
                } else if (diag.Level == CompilerDiagnostic::Severity::Warning) {
                    result.WarningCount++;
                    result.Diagnostics.push_back(std::move(diag));
                }
            }
        }

        if (!lineAccumulator.empty()) {
            CompilerDiagnostic diag = ParseDiagnosticLine(lineAccumulator);
            if (diag.Level == CompilerDiagnostic::Severity::Error) {
                result.ErrorCount++;
                result.Diagnostics.push_back(std::move(diag));
            } else if (diag.Level == CompilerDiagnostic::Severity::Warning) {
                result.WarningCount++;
                result.Diagnostics.push_back(std::move(diag));
            }
        }

        WaitForSingleObject(pi.hProcess, INFINITE);

        DWORD exitCode = 0;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(hReadPipe);

        {
            std::lock_guard<std::mutex> lock(m_ProcessMutex);
            m_ProcessHandle = nullptr;
            m_ProcessJobHandle = nullptr;
            CloseHandle(processJob);
            CloseHandle(pi.hProcess);
        }
        CloseHandle(pi.hThread);

        outExitCode = static_cast<int>(exitCode);
        return outExitCode == 0 && !m_CancelRequested.load(std::memory_order_acquire);
#else
        (void)commandLine;
        (void)workingDir;
        (void)result;
        (void)ensureMSVCEnvironment;
        (void)msvcToolchainHint;
        return false;
#endif
    }

    CompilationResult ScriptCompiler::ExecuteCompileProcess(const CompileRequest& request) {
        auto startTime = std::chrono::high_resolution_clock::now();
        CompilationResult result;

#ifdef _WIN32
        if (!IsSafeCmakeIdentifier(request.BuildConfig) || !IsSafeCmakeIdentifier(request.Target)) {
            result.OutputLog = "Invalid compiler configuration or target.";
            return result;
        }

        const std::wstring cmakeExe = request.CMakeExecutable.empty()
            ? std::wstring(L"cmake.exe")
            : QuoteWinArg(request.CMakeExecutable.wstring());

        bool success = false;
        int exitCode = -1;

        if (!request.ProjectScriptsDirectory.empty()) {
            std::filesystem::path generatedDir;
            std::filesystem::path buildDir;
            std::filesystem::path dllPath;
            bool needsConfigure = false;
            std::string prepError;
            if (!PrepareProjectScriptsBuild(request, generatedDir, buildDir, dllPath, needsConfigure, prepError)) {
                result.OutputLog = prepError;
                std::lock_guard<std::mutex> lock(m_ResultMutex);
                m_LiveOutputLog = prepError;
                return result;
            }

            const bool isVisualStudioGenerator =
                request.Generator.empty() || request.Generator.rfind("Visual Studio", 0) == 0;
            const std::string effectiveGenerator = !request.Generator.empty()
                ? request.Generator
                : ReadCMakeCacheGenerator(buildDir);
            const bool needsMSVCEnv = GeneratorRequiresMSVCEnvironment(effectiveGenerator);

            if (needsConfigure) {
                std::wstring configCmd = cmakeExe + L" -S " + QuoteWinArg(generatedDir.wstring()) +
                                         L" -B " + QuoteWinArg(buildDir.wstring());
                if (!request.Generator.empty()) {
                    configCmd += L" -G " + QuoteWinArg(PathFromUtf8(request.Generator).wstring());
                }
                if (isVisualStudioGenerator && !request.GeneratorToolset.empty()) {
                    configCmd += L" -T " + QuoteWinArg(PathFromUtf8(request.GeneratorToolset).wstring());
                }
                if (isVisualStudioGenerator && !request.GeneratorInstance.empty()) {
                    configCmd += L" -DCMAKE_GENERATOR_INSTANCE=" + QuoteWinArg(request.GeneratorInstance.wstring());
                }
                if (!request.WindowsSDK.empty()) {
                    configCmd += L" -DCMAKE_SYSTEM_VERSION=" + QuoteWinArg(PathFromUtf8(request.WindowsSDK).wstring());
                }
                success = RunSubprocess(configCmd, request.IntermediateBuildDirectory, result, exitCode,
                    needsMSVCEnv, request.GeneratorInstance);
            } else {
                success = true;
                exitCode = 0;
            }

            if (success && !m_CancelRequested.load(std::memory_order_acquire)) {
                const bool sanitizeUnicodeNinja = needsMSVCEnv &&
                    (PathContainsNonAscii(buildDir) || PathContainsNonAscii(generatedDir) ||
                     PathContainsNonAscii(request.ProjectScriptsDirectory));
                if (sanitizeUnicodeNinja) {
                    std::error_code depsEc;
                    std::filesystem::remove(buildDir / ".ninja_deps", depsEc);
                }
                std::wstring buildCmd = cmakeExe + L" --build " + QuoteWinArg(buildDir.wstring()) +
                                        L" --config " + PathFromUtf8(request.BuildConfig).wstring() +
                                        L" --target " + PathFromUtf8(request.Target).wstring();
                if (sanitizeUnicodeNinja) {
                    buildCmd += L" --clean-first";
                }
                success = RunSubprocess(buildCmd, request.IntermediateBuildDirectory, result, exitCode,
                    needsMSVCEnv, request.GeneratorInstance);
            }

            if (success) {
                result.OutputDllPath = dllPath;
            }
        } else {
            const std::filesystem::path buildDir = !request.IntermediateBuildDirectory.empty()
                ? request.IntermediateBuildDirectory
                : std::filesystem::path("build");
            const std::string effectiveGenerator = !request.Generator.empty()
                ? request.Generator
                : ReadCMakeCacheGenerator(buildDir);
            const bool needsMSVCEnv = GeneratorRequiresMSVCEnvironment(effectiveGenerator);
            std::wstring buildCmd = cmakeExe + L" --build " + QuoteWinArg(buildDir.wstring()) +
                                    L" --config " + PathFromUtf8(request.BuildConfig).wstring() +
                                    L" --target " + PathFromUtf8(request.Target).wstring();
            success = RunSubprocess(buildCmd, request.WorkspaceDirectory, result, exitCode,
                needsMSVCEnv, request.GeneratorInstance);
        }

        auto endTime = std::chrono::high_resolution_clock::now();
        std::chrono::duration<double> duration = endTime - startTime;

        result.ExitCode = exitCode;
        result.Cancelled = m_CancelRequested.load(std::memory_order_acquire);
        result.Success = success && !result.Cancelled;
        result.DurationSeconds = duration.count();

        {
            std::lock_guard<std::mutex> lock(m_ResultMutex);
            result.OutputLog = m_LiveOutputLog;
        }

        if (result.Success) {
            KITE_INFO("ScriptCompiler: [OK] Compiled target '{0}' successfully in {1:.2f}s ({2} warnings)",
                request.Target, result.DurationSeconds, result.WarningCount);
        } else if (result.Cancelled) {
            KITE_WARN("ScriptCompiler: [CANCELLED] Target '{0}' compilation was cancelled", request.Target);
        } else {
            KITE_ERROR("ScriptCompiler: [FAILED] Target '{0}' failed with exit code {1} ({2} errors, {3} warnings)",
                request.Target, result.ExitCode, result.ErrorCount, result.WarningCount);
        }

        return result;
#else
        result.Success = false;
        result.OutputLog = "ScriptCompiler is currently supported on Windows only.";
        return result;
#endif
    }

}
