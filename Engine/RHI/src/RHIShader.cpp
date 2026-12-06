#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderCache.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <combaseapi.h>
#include <wrl/client.h>
#endif

#ifdef GetProfileString
#undef GetProfileString
#endif
#ifdef FindResource
#undef FindResource
#endif
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#include <dxcapi.h>
#include <d3d12shader.h>

#include <fstream>
#include <functional>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <span>

#include "RHIShaderInternal.hpp"

namespace Kite::RHI {
    // =========================================================================
    // RHIShaderBytecode Implementation
    // =========================================================================
    nri::ShaderDesc RHIShaderBytecode::ToNRIShaderDesc() const {
        nri::ShaderDesc desc = {};
        desc.stage = RHIShaderCompiler::StageToNRI(Stage);
        desc.bytecode = Data.data();
        desc.size = Data.size();
        desc.entryPointName = EntryPoint.c_str();
        return desc;
    }

    bool RHIShaderBytecode::SaveToFile(const std::filesystem::path& filepath) const {
        if (Data.empty()) return false;
        try {
            if (filepath.has_parent_path()) {
                std::filesystem::create_directories(filepath.parent_path());
            }
            std::ofstream out(filepath, std::ios::binary);
            if (!out.is_open()) return false;
            out.write(reinterpret_cast<const char*>(Data.data()), Data.size());
            return out.good();
        } catch (const std::exception& e) {
            KITE_CORE_ERROR("Failed to save shader bytecode to '{0}': {1}", PathToUtf8(filepath), e.what());
            return false;
        }
    }

    RHIShaderBytecode RHIShaderBytecode::LoadFromFile(const std::filesystem::path& filepath,
                                                      RHIShaderFormat format,
                                                      RHIShaderStage stage,
                                                      const std::string& entryPoint) {
        RHIShaderBytecode bc;
        bc.Format = format;
        bc.Stage = stage;
        bc.EntryPoint = entryPoint;

        if (!FileSystem::Exists(filepath)) return bc;

        bc.Data = FileSystem::ReadBinaryFile(filepath);
        return bc;
    }

    // =========================================================================
    // RHIShaderCompiler Implementation
    // =========================================================================
    RHIShaderCompiler& RHIShaderCompiler::Get() {
        static RHIShaderCompiler s_Instance;
        return s_Instance;
    }

    RHIShaderCompiler::RHIShaderCompiler() {
#ifdef _WIN32
        if (const wchar_t* disable = _wgetenv(L"KITE_DISABLE_SHADER_DISK_CACHE"); disable && wcscmp(disable, L"1") == 0) {
            m_DiskCacheEnabled = false;
        }
#else
        if (const char* disable = std::getenv("KITE_DISABLE_SHADER_DISK_CACHE"); disable && std::strcmp(disable, "1") == 0) {
            m_DiskCacheEnabled = false;
        }
#endif
    }

    RHIShaderCompiler::~RHIShaderCompiler() {
        Shutdown();
    }

    std::filesystem::path RHIShaderCompiler::GetDefaultDiskCacheDirectory() {
#ifdef _WIN32
        if (const wchar_t* overrideDir = _wgetenv(L"KITE_SHADER_CACHE_DIR"); overrideDir && *overrideDir) {
            return std::filesystem::path(overrideDir);
        }
        if (const wchar_t* localAppData = _wgetenv(L"LOCALAPPDATA"); localAppData && *localAppData) {
            return std::filesystem::path(localAppData) / L"KiteEngine" / L"ShaderCache";
        }
        if (const wchar_t* userProfile = _wgetenv(L"USERPROFILE"); userProfile && *userProfile) {
            return std::filesystem::path(userProfile) / L"AppData" / L"Local" / L"KiteEngine" / L"ShaderCache";
        }
#else
        if (const char* overrideDir = std::getenv("KITE_SHADER_CACHE_DIR"); overrideDir && *overrideDir) {
            return PathFromUtf8(overrideDir);
        }
        if (const char* xdgCache = std::getenv("XDG_CACHE_HOME"); xdgCache && *xdgCache) {
            return PathFromUtf8(xdgCache) / "KiteEngine" / "ShaderCache";
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
            return PathFromUtf8(home) / ".cache" / "KiteEngine" / "ShaderCache";
        }
#endif
        std::error_code ec;
        auto tempDir = std::filesystem::temp_directory_path(ec);
        if (!ec && !tempDir.empty()) {
            return tempDir / "KiteEngine" / "ShaderCache";
        }
        return std::filesystem::path("KiteEngine") / "ShaderCache";
    }

    void RHIShaderCompiler::SetDiskCacheEnabled(bool enable) {
        std::scoped_lock lock(m_Mutex);
        m_DiskCacheEnabled = enable;
    }

    bool RHIShaderCompiler::IsDiskCacheEnabled() const {
        std::scoped_lock lock(m_Mutex);
        return m_DiskCacheEnabled;
    }

    void RHIShaderCompiler::SetDiskCacheDirectory(const std::filesystem::path& dir) {
        std::scoped_lock lock(m_Mutex);
        m_DiskCacheDirectory = dir;
    }

    std::filesystem::path RHIShaderCompiler::GetDiskCacheDirectory() const {
        std::scoped_lock lock(m_Mutex);
        return m_DiskCacheDirectory.empty() ? GetDefaultDiskCacheDirectory() : m_DiskCacheDirectory;
    }

    void RHIShaderCompiler::SetCompileEventCallback(ShaderCompileEventCallback callback) {
        std::lock_guard<std::mutex> lock(m_EventCallbackMutex);
        m_CompileEventCallback = std::move(callback);
    }

    void RHIShaderCompiler::NotifyCompileEvent(std::string_view shaderName, std::string_view entryPoint, bool cacheHit) const {
        ShaderCompileEventCallback cb;
        {
            std::lock_guard<std::mutex> lock(m_EventCallbackMutex);
            cb = m_CompileEventCallback;
        }
        if (cb) {
            cb(shaderName, entryPoint, cacheHit);
        }
    }

    bool RHIShaderCompiler::CreateWorkerContext(DxcWorkerContext& outWorker) {
        outWorker = {};
        if (!m_DxcCreateInstanceFn) {
            return false;
        }
        auto fnDxcCreateInstance = reinterpret_cast<DxcCreateInstanceProc>(m_DxcCreateInstanceFn);

        IDxcUtils* pUtils = nullptr;
        IDxcCompiler3* pCompiler = nullptr;
        IDxcIncludeHandler* pIncludeHandler = nullptr;
        HRESULT hr = S_OK;
        {
            // Serialize DXC factory creation; Compile() calls themselves run fully concurrently per worker.
            std::scoped_lock createLock(m_Mutex);
            if (!m_DxcCreateInstanceFn) {
                return false;
            }
            hr = fnDxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&pUtils));
            if (FAILED(hr) || !pUtils) {
                return false;
            }
            hr = fnDxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&pCompiler));
            if (FAILED(hr) || !pCompiler) {
                pUtils->Release();
                return false;
            }
            hr = pUtils->CreateDefaultIncludeHandler(&pIncludeHandler);
            if (FAILED(hr)) {
                pIncludeHandler = nullptr;
            }
        }

        outWorker.Utils = pUtils;
        outWorker.Compiler = pCompiler;
        outWorker.IncludeHandler = pIncludeHandler;
        return true;
    }

    void RHIShaderCompiler::DestroyWorkerContext(DxcWorkerContext& worker) {
        if (worker.IncludeHandler) {
            static_cast<IDxcIncludeHandler*>(worker.IncludeHandler)->Release();
            worker.IncludeHandler = nullptr;
        }
        if (worker.Compiler) {
            static_cast<IDxcCompiler3*>(worker.Compiler)->Release();
            worker.Compiler = nullptr;
        }
        if (worker.Utils) {
            static_cast<IDxcUtils*>(worker.Utils)->Release();
            worker.Utils = nullptr;
        }
    }

    bool RHIShaderCompiler::Init() {
        std::scoped_lock lock(m_Mutex);
        if (m_Initialized) return true;
        return LoadDXCLibrary();
    }

    void RHIShaderCompiler::Shutdown() {
        {
            std::unique_lock<std::mutex> poolLock(m_WorkerPoolMutex);
            m_WorkerIdleCv.wait(poolLock, [this]() { return m_ActiveDxcWorkers == 0; });
        }

        std::scoped_lock lock(m_Mutex);
        if (!m_Initialized && !m_DxcDll && !m_DxilDll) return;

        {
            std::lock_guard<std::mutex> poolLock(m_WorkerPoolMutex);
            for (auto& worker : m_IdleDxcWorkers) {
                DestroyWorkerContext(worker);
            }
            m_IdleDxcWorkers.clear();
        }

        m_DxcIncludeHandler = nullptr;
        m_DxcCompiler = nullptr;
        m_DxcUtils = nullptr;
        m_DxcCreateInstanceFn = nullptr;

        if (m_DxcDll) {
            FreeLibrary(static_cast<HMODULE>(m_DxcDll));
            m_DxcDll = nullptr;
        }

        if (m_DxilDll) {
            FreeLibrary(static_cast<HMODULE>(m_DxilDll));
            m_DxilDll = nullptr;
        }

        m_Initialized = false;
        KITE_CORE_INFO("RHIShaderCompiler successfully shut down.");
    }

    bool RHIShaderCompiler::LoadDXCLibrary() {
        if (m_DxcDll && m_Initialized) return true;

        std::vector<std::filesystem::path> searchPaths;

        wchar_t exePathBuf[MAX_PATH];
        if (GetModuleFileNameW(NULL, exePathBuf, MAX_PATH)) {
            std::filesystem::path exeDir = std::filesystem::path(exePathBuf).parent_path();
            searchPaths.push_back(exeDir / "dxcompiler.dll");
        }

        searchPaths.push_back("ThirdParty/dxc/bin/x64/dxcompiler.dll");
        searchPaths.push_back("../ThirdParty/dxc/bin/x64/dxcompiler.dll");
        searchPaths.push_back("../../ThirdParty/dxc/bin/x64/dxcompiler.dll");
        searchPaths.push_back("dxcompiler.dll");

        HMODULE hDxc = nullptr;
        for (const auto& path : searchPaths) {
            if (std::filesystem::exists(path)) {
                std::filesystem::path dxilPath = path.parent_path() / "dxil.dll";
                if (std::filesystem::exists(dxilPath) && !m_DxilDll) {
                    m_DxilDll = LoadLibraryW(dxilPath.c_str());
                }

                hDxc = LoadLibraryW(path.c_str());
                if (hDxc) {
                    KITE_CORE_INFO("RHIShaderCompiler: Loaded DXC library from '{0}'", PathToUtf8(path));
                    break;
                }
            }
        }

        if (!hDxc) {
            hDxc = LoadLibraryA("dxcompiler.dll");
        }

        if (!hDxc) {
            KITE_CORE_ERROR("RHIShaderCompiler: Failed to locate or load dxcompiler.dll!");
            return false;
        }

        m_DxcDll = hDxc;
        auto fnDxcCreateInstance = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(hDxc, "DxcCreateInstance"));
        if (!fnDxcCreateInstance) {
            KITE_CORE_ERROR("RHIShaderCompiler: Failed to resolve DxcCreateInstance symbol from dxcompiler.dll!");
            Shutdown();
            return false;
        }

        m_DxcCreateInstanceFn = reinterpret_cast<void*>(fnDxcCreateInstance);
        DxcWorkerContext initialWorker{};
        if (!CreateWorkerContext(initialWorker)) {
            KITE_CORE_ERROR("RHIShaderCompiler: Failed to create initial IDxcUtils/IDxcCompiler3 worker instance!");
            Shutdown();
            return false;
        }

        {
            std::lock_guard<std::mutex> poolLock(m_WorkerPoolMutex);
            m_IdleDxcWorkers.push_back(initialWorker);
        }

        m_Initialized = true;
        KITE_CORE_INFO("RHIShaderCompiler: Successfully initialized (Direct3D 12 DXIL & Vulkan 1.3 SPIR-V toolchain ready)");
        return true;
    }

} // namespace Kite::RHI
