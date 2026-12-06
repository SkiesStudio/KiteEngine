#pragma once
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

namespace Kite::RHI {
    inline std::wstring ToWide(const std::string& str) {
        if (str.empty()) return std::wstring();
        int sizeNeeded = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), NULL, 0);
        std::wstring wstr(sizeNeeded, 0);
        MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), &wstr[0], sizeNeeded);
        return wstr;
    }

    inline std::string FromWide(const wchar_t* wstr) {
        if (!wstr || !*wstr) return {};
        const int sizeNeeded = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
        if (sizeNeeded <= 1) return {};
        std::string out(static_cast<size_t>(sizeNeeded - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), sizeNeeded - 1, nullptr, nullptr);
        return out;
    }

    class VfsDxcIncludeHandler final : public IDxcIncludeHandler {
    public:
        VfsDxcIncludeHandler(IDxcUtils* utils,
                             IDxcIncludeHandler* fallback,
                             std::string sourcePath,
                             std::vector<std::string> includeDirs)
            : m_Utils(utils),
              m_Fallback(fallback),
              m_SourcePath(std::move(sourcePath)),
              m_IncludeDirs(std::move(includeDirs)) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
            if (!ppvObject) return E_POINTER;
            if (IsEqualIID(riid, __uuidof(IDxcIncludeHandler)) || IsEqualIID(riid, __uuidof(IUnknown))) {
                *ppvObject = static_cast<IDxcIncludeHandler*>(this);
                AddRef();
                return S_OK;
            }
            *ppvObject = nullptr;
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE AddRef() override {
            return m_RefCount.fetch_add(1, std::memory_order_relaxed) + 1;
        }

        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG count = m_RefCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
            if (count == 0) {
                delete this;
            }
            return count;
        }

        HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR pFilename, IDxcBlob** ppIncludeSource) override {
            if (!ppIncludeSource) return E_POINTER;
            *ppIncludeSource = nullptr;

            std::string req = FromWide(pFilename);
            std::replace(req.begin(), req.end(), '\\', '/');
            while (req.size() >= 2 && req[0] == '.' && req[1] == '/') {
                req.erase(0, 2);
            }

            const std::string baseName = std::filesystem::path(req).filename().generic_string();
            std::vector<std::filesystem::path> candidates;
            if (!m_SourcePath.empty()) {
                const auto srcParent = PathFromUtf8(m_SourcePath).parent_path();
                if (!srcParent.empty()) {
                    if (!req.empty()) candidates.push_back(srcParent / PathFromUtf8(req));
                    if (!baseName.empty()) candidates.push_back(srcParent / PathFromUtf8(baseName));
                }
            }
            for (const auto& dir : m_IncludeDirs) {
                const auto dirPath = PathFromUtf8(dir);
                if (!req.empty()) candidates.push_back(dirPath / PathFromUtf8(req));
                if (!baseName.empty()) candidates.push_back(dirPath / PathFromUtf8(baseName));
            }
            if (!FileSystem::IsStrictPackageMode()) {
                for (const auto& dir : RHIShaderLibrary::Get().GetIncludeDirectories()) {
                    const auto dirPath = PathFromUtf8(dir);
                    if (!req.empty()) candidates.push_back(dirPath / PathFromUtf8(req));
                    if (!baseName.empty()) candidates.push_back(dirPath / PathFromUtf8(baseName));
                }
            }
            if (!req.empty()) {
                candidates.push_back(PathFromUtf8(req));
                if (req.rfind("shaders/", 0) != 0) {
                    candidates.push_back(PathFromUtf8("shaders/" + req));
                }
            }
            if (!baseName.empty()) {
                candidates.push_back(PathFromUtf8("shaders/" + baseName));
            }

            if (m_Utils) {
                for (const auto& candidate : candidates) {
                    if (candidate.empty()) continue;
                    std::string text;
                    bool found = false;
                    if (candidate.is_absolute() && !FileSystem::IsStrictPackageMode()) {
                        const auto st = FileSystem::StatFile(candidate);
                        if (st.Exists && st.IsRegularFile) {
                            text = FileSystem::ReadTextFile(candidate);
                            found = !text.empty() || st.Size == 0;
                        }
                    }
                    if (!found) {
                        std::filesystem::path loadTarget;
                        if (FileSystem::Exists(candidate)) {
                            loadTarget = candidate;
                        } else {
                            const auto resolved = FileSystem::ResolveAssetPath(candidate);
                            if (!resolved.empty() && FileSystem::Exists(resolved)) {
                                loadTarget = resolved;
                            }
                        }
                        if (!loadTarget.empty()) {
                            text = FileSystem::ReadTextFile(loadTarget);
                            found = !text.empty() || FileSystem::StatFile(loadTarget).Exists;
                        }
                    }
                    if (!found) continue;
                    IDxcBlobEncoding* pEncoding = nullptr;
                    const HRESULT blobHr = m_Utils->CreateBlob(
                        text.empty() ? "" : text.data(),
                        static_cast<UINT32>(text.size()),
                        DXC_CP_UTF8,
                        &pEncoding);
                    if (SUCCEEDED(blobHr) && pEncoding) {
                        *ppIncludeSource = pEncoding;
                        return S_OK;
                    }
                }
            }

            if (m_Fallback && !FileSystem::IsStrictPackageMode()) {
                return m_Fallback->LoadSource(pFilename, ppIncludeSource);
            }
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }

    private:
        std::atomic<ULONG> m_RefCount{1};
        IDxcUtils* m_Utils = nullptr;
        IDxcIncludeHandler* m_Fallback = nullptr;
        std::string m_SourcePath;
        std::vector<std::string> m_IncludeDirs;
    };


    void ReconcileSPIRVDescriptorBindings(const RHIShaderBytecode& bytecode, RHIShaderReflection& reflection);

    inline bool ReadRawLocalDiskFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes) {
            outBytes.clear();
            if (path.empty()) {
                return false;
            }
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec) || ec) {
                return false;
            }
            const auto fileSize = std::filesystem::file_size(path, ec);
            if (ec || fileSize == 0) {
                return false;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open()) {
                return false;
            }
            outBytes.resize(static_cast<size_t>(fileSize));
            if (!in.read(reinterpret_cast<char*>(outBytes.data()), static_cast<std::streamsize>(fileSize))) {
                outBytes.clear();
                return false;
            }
            return true;
        }

    inline std::atomic<uint64_t>& GetTmpCounter() {
        static std::atomic<uint64_t> c{0};
        return c;
    }

    inline void WriteRawLocalDiskFileAtomically(const std::filesystem::path& target, std::span<const uint8_t> bytes) {
            if (target.empty() || bytes.empty()) {
                return;
            }
            std::error_code ec;
            if (target.has_parent_path()) {
                std::filesystem::create_directories(target.parent_path(), ec);
                if (ec) {
                    return;
                }
            }

            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            std::filesystem::path tempPath = target;
            tempPath += ".tmp." + std::to_string(now) + "." + std::to_string(GetTmpCounter().fetch_add(1, std::memory_order_relaxed));

            {
                std::ofstream out(tempPath, std::ios::binary);
                if (!out.is_open()) {
                    return;
                }
                out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                out.flush();
                if (!out.good()) {
                    out.close();
                    std::filesystem::remove(tempPath, ec);
                    return;
                }
                out.close();
                if (out.fail()) {
                    std::filesystem::remove(tempPath, ec);
                    return;
                }
            }

#ifdef _WIN32
            if (!MoveFileExW(tempPath.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                const DWORD err = GetLastError();
                std::filesystem::remove(tempPath, ec);
                if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION &&
                    !(std::filesystem::is_regular_file(target, ec) && !ec)) {
                    KITE_CORE_WARN("RHIShaderCompiler: Failed to persist shader disk cache '{}' (win32 error {})",
                                   PathToUtf8(target), static_cast<uint32_t>(err));
                }
            }
#else
            std::filesystem::rename(tempPath, target, ec);
            if (ec) {
                std::filesystem::remove(tempPath, ec);
            }
#endif
        }

    inline std::string NormalizePrewarmDirString(std::string dir) {
            std::replace(dir.begin(), dir.end(), '\\', '/');
            while (!dir.empty() && dir.back() == '/') {
                dir.pop_back();
            }
            return dir;
        }

    class RHIShaderCompiler::ScopedDxcWorker {
    public:
        explicit ScopedDxcWorker(RHIShaderCompiler& owner) : m_Owner(owner) {}
        ~ScopedDxcWorker() {
            if (m_Acquired) {
                std::lock_guard<std::mutex> lock(m_Owner.m_WorkerPoolMutex);
                m_Owner.m_IdleDxcWorkers.push_back(m_Worker);
                if (m_Owner.m_ActiveDxcWorkers > 0) {
                    --m_Owner.m_ActiveDxcWorkers;
                }
                m_Owner.m_WorkerIdleCv.notify_all();
            }
        }

        bool Acquire(DxcWorkerContext& outWorker) {
            {
                std::lock_guard<std::mutex> lock(m_Owner.m_WorkerPoolMutex);
                if (!m_Owner.m_IdleDxcWorkers.empty()) {
                    m_Worker = m_Owner.m_IdleDxcWorkers.back();
                    m_Owner.m_IdleDxcWorkers.pop_back();
                    ++m_Owner.m_ActiveDxcWorkers;
                    m_Acquired = true;
                    outWorker = m_Worker;
                    return true;
                }
                ++m_Owner.m_ActiveDxcWorkers;
            }

            DxcWorkerContext fresh{};
            if (!m_Owner.CreateWorkerContext(fresh)) {
                std::lock_guard<std::mutex> lock(m_Owner.m_WorkerPoolMutex);
                if (m_Owner.m_ActiveDxcWorkers > 0) {
                    --m_Owner.m_ActiveDxcWorkers;
                }
                m_Owner.m_WorkerIdleCv.notify_all();
                return false;
            }

            m_Worker = fresh;
            m_Acquired = true;
            outWorker = m_Worker;
            return true;
        }

    private:
        RHIShaderCompiler& m_Owner;
        DxcWorkerContext m_Worker{};
        bool m_Acquired = false;
    };

    inline bool ReadShaderTextAny(const std::filesystem::path& filepath, std::string& outText) {
            outText.clear();
            if (filepath.empty()) {
                return false;
            }
            if (FileSystem::Exists(filepath)) {
                outText = FileSystem::ReadTextFile(filepath);
                if (!outText.empty() || FileSystem::StatFile(filepath).Exists) {
                    return true;
                }
            }
            const auto resolved = FileSystem::ResolveAssetPath(filepath);
            if (!resolved.empty() && FileSystem::Exists(resolved)) {
                outText = FileSystem::ReadTextFile(resolved);
                if (!outText.empty() || FileSystem::StatFile(resolved).Exists) {
                    return true;
                }
            }
            return false;
        }

    inline bool ReadBinaryFileAny(const std::filesystem::path& filepath, std::vector<uint8_t>& outBytes) {
            outBytes.clear();
            if (filepath.empty()) {
                return false;
            }
            if (FileSystem::Exists(filepath)) {
                outBytes = FileSystem::ReadBinaryFile(filepath);
                if (!outBytes.empty()) {
                    return true;
                }
            }
            const auto resolved = FileSystem::ResolveAssetPath(filepath);
            if (!resolved.empty() && FileSystem::Exists(resolved)) {
                outBytes = FileSystem::ReadBinaryFile(resolved);
                if (!outBytes.empty()) {
                    return true;
                }
            }
            return false;
        }

} // namespace Kite::RHI
