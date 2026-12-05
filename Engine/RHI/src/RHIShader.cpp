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

    static std::wstring ToWide(const std::string& str) {
        if (str.empty()) return std::wstring();
        int sizeNeeded = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), NULL, 0);
        std::wstring wstr(sizeNeeded, 0);
        MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), &wstr[0], sizeNeeded);
        return wstr;
    }

    static std::string FromWide(const wchar_t* wstr) {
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

    // Ensures every descriptor binding retained in a compiled SPIR-V module is
    // declared in RHIShaderReflection even when DXIL reflection dead-code strips it.
    static void ReconcileSPIRVDescriptorBindings(const RHIShaderBytecode& bytecode, RHIShaderReflection& reflection) {
        if (bytecode.Format != RHIShaderFormat::SPIRV || bytecode.Data.size() < 20 || (bytecode.Data.size() % 4) != 0) {
            return;
        }
        const auto wordCountTotal = bytecode.Data.size() / 4;
        std::vector<uint32_t> words(wordCountTotal);
        std::memcpy(words.data(), bytecode.Data.data(), bytecode.Data.size());
        if (words[0] != 0x07230203u) {
            return;
        }

        struct SpirvTypeInfo {
            uint32_t Opcode = 0;
            uint32_t ElemType = 0;
            uint32_t Count = 0;
            uint32_t WidthBits = 0;
            uint32_t Dim = 0;
            uint32_t Arrayed = 0;
            uint32_t Sampled = 0;
            uint32_t ImageFormat = 0;
            uint32_t StorageClass = 0;
            std::vector<uint32_t> Members;
        };
        struct SpirvVar {
            uint32_t PtrType = 0;
            uint32_t StorageClass = 0;
        };

        std::unordered_map<uint32_t, std::string> names;
        std::unordered_map<uint32_t, uint32_t> sets, bindings, arrayStrides;
        std::unordered_set<uint32_t> bufferBlocks;
        std::unordered_set<uint32_t> nonWritable;
        std::unordered_map<uint32_t, uint32_t> uintConsts;
        std::unordered_map<uint32_t, SpirvTypeInfo> types;
        std::unordered_map<uint32_t, SpirvVar> vars;
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> memberOff;

        size_t idx = 5;
        while (idx < wordCountTotal) {
            const uint32_t opWord = words[idx];
            const uint32_t wc = opWord >> 16;
            const uint32_t op = opWord & 0xFFFFu;
            if (wc == 0 || idx + wc > wordCountTotal) break;

            if (op == 5 && wc >= 3) { // OpName
                const char* raw = reinterpret_cast<const char*>(&words[idx + 2]);
                const size_t maxBytes = (wc - 2) * 4;
                names[words[idx + 1]] = std::string(raw, strnlen(raw, maxBytes));
            } else if (op == 71 && wc >= 3) { // OpDecorate
                const uint32_t id = words[idx + 1];
                const uint32_t dec = words[idx + 2];
                if (dec == 33 && wc >= 4) bindings[id] = words[idx + 3];
                else if (dec == 34 && wc >= 4) sets[id] = words[idx + 3];
                else if (dec == 6 && wc >= 4) arrayStrides[id] = words[idx + 3];
                else if (dec == 3) bufferBlocks.insert(id);
                else if (dec == 24) nonWritable.insert(id); // DecorationNonWritable
            } else if (op == 72 && wc >= 4) { // OpMemberDecorate
                if (words[idx + 3] == 35 && wc >= 5) memberOff[{words[idx + 1], words[idx + 2]}] = words[idx + 4];
                else if (words[idx + 3] == 24) nonWritable.insert(words[idx + 1]); // Struct member NonWritable -> read-only buffer
            } else if (op == 21 && wc >= 4) { // OpTypeInt
                types[words[idx + 1]] = { op, 0, 0, words[idx + 2] };
            } else if (op == 22 && wc >= 3) { // OpTypeFloat
                types[words[idx + 1]] = { op, 0, 0, words[idx + 2] };
            } else if (op == 23 && wc >= 4) { // OpTypeVector
                types[words[idx + 1]] = { op, words[idx + 2], words[idx + 3] };
            } else if (op == 24 && wc >= 4) { // OpTypeMatrix
                types[words[idx + 1]] = { op, words[idx + 2], words[idx + 3] };
            } else if (op == 25 && wc >= 9) { // OpTypeImage
                SpirvTypeInfo info{};
                info.Opcode = op;
                info.ElemType = words[idx + 2];
                info.Dim = words[idx + 3];
                info.Arrayed = words[idx + 5];
                info.Sampled = words[idx + 7];
                info.ImageFormat = words[idx + 8]; // 40 = R64ui, 35 = R32ui, etc.
                types[words[idx + 1]] = info;
            } else if (op == 26 && wc >= 2) { // OpTypeSampler
                types[words[idx + 1]] = { op };
            } else if (op == 27 && wc >= 3) { // OpTypeSampledImage
                types[words[idx + 1]] = { op, words[idx + 2] };
            } else if (op == 28 && wc >= 4) { // OpTypeArray
                types[words[idx + 1]] = { op, words[idx + 2], words[idx + 3] };
            } else if (op == 30 && wc >= 2) { // OpTypeStruct
                SpirvTypeInfo info{}; info.Opcode = op;
                for (uint32_t m = 2; m < wc; ++m) info.Members.push_back(words[idx + m]);
                types[words[idx + 1]] = std::move(info);
            } else if (op == 32 && wc >= 4) { // OpTypePointer
                SpirvTypeInfo info{}; info.Opcode = op; info.StorageClass = words[idx + 2]; info.ElemType = words[idx + 3];
                types[words[idx + 1]] = info;
            } else if (op == 43 && wc >= 4) { // OpConstant
                uintConsts[words[idx + 2]] = words[idx + 3];
            } else if (op == 59 && wc >= 4) { // OpVariable
                vars[words[idx + 2]] = { words[idx + 1], words[idx + 3] };
            }
            idx += wc;
        }

        std::function<uint32_t(uint32_t)> byteSize = [&](uint32_t typeId) -> uint32_t {
            const auto it = types.find(typeId);
            if (it == types.end()) return 0u;
            const auto& t = it->second;
            if (t.Opcode == 21 || t.Opcode == 22) return t.WidthBits / 8u;
            if (t.Opcode == 23 || t.Opcode == 24) return byteSize(t.ElemType) * t.Count;
            if (t.Opcode == 28) {
                const uint32_t len = uintConsts.contains(t.Count) ? uintConsts[t.Count] : 1u;
                const uint32_t stride = arrayStrides.contains(typeId) ? arrayStrides[typeId] : byteSize(t.ElemType);
                return stride * len;
            }
            if (t.Opcode == 30 && !t.Members.empty()) {
                const uint32_t lastIdx = static_cast<uint32_t>(t.Members.size() - 1);
                const uint32_t lastOff = memberOff.contains({typeId, lastIdx}) ? memberOff[{typeId, lastIdx}] : 0u;
                const uint32_t raw = lastOff + byteSize(t.Members.back());
                return (raw + 15u) & ~15u;
            }
            return 0u;
        };

        for (const auto& [varId, var] : vars) {
            if (!sets.contains(varId) || !bindings.contains(varId)) continue;
            if (var.StorageClass != 0u && var.StorageClass != 2u && var.StorageClass != 12u) continue;
            const uint32_t space = sets[varId];
            uint32_t slot = bindings[varId];
            const auto ptrIt = types.find(var.PtrType);
            if (ptrIt == types.end()) continue;
            uint32_t baseTypeId = ptrIt->second.ElemType;
            uint32_t bindCount = 1u;
            if (auto baseIt = types.find(baseTypeId); baseIt != types.end() && baseIt->second.Opcode == 28) {
                bindCount = uintConsts.contains(baseIt->second.Count) ? uintConsts[baseIt->second.Count] : 1u;
                baseTypeId = baseIt->second.ElemType;
            }
            const auto baseIt = types.find(baseTypeId);
            if (baseIt == types.end()) continue;
            const auto& bt = baseIt->second;

            RHIResourceType resType = RHIResourceType::Unknown;
            uint32_t texDim = 0u;
            if (var.StorageClass == 0u) { // UniformConstant
                if (bt.Opcode == 26) resType = RHIResourceType::Sampler;
                else if (bt.Opcode == 25) {
                    if (bt.Dim == 5) resType = bt.Sampled == 2 ? RHIResourceType::StorageTexture : RHIResourceType::Texture;
                    else resType = bt.Sampled == 2 ? RHIResourceType::StorageTexture : RHIResourceType::Texture;
                    texDim = (bt.Dim == 1) ? (bt.Arrayed ? kRHITextureDimension2DArray : kRHITextureDimension2D) : 0xffffffffu;
                } else if (bt.Opcode == 27) {
                    resType = RHIResourceType::Texture;
                }
            } else if (var.StorageClass == 2u && !bufferBlocks.contains(baseTypeId)) {
                resType = RHIResourceType::ConstantBuffer;
            } else if (var.StorageClass == 12u || (var.StorageClass == 2u && bufferBlocks.contains(baseTypeId))) {
                const bool isReadOnly = nonWritable.contains(varId) || nonWritable.contains(baseTypeId);
                resType = isReadOnly ? RHIResourceType::StructuredBuffer : RHIResourceType::StorageBuffer;
            }
            if (resType == RHIResourceType::Unknown) continue;
            // Undo DXC -fvk-s-shift 128 applied during SPIR-V compilation so BindPoint stays in HLSL register space.
            if (resType == RHIResourceType::Sampler && slot >= 128u) {
                slot -= 128u;
            }

            std::string resName = names.contains(varId) ? names[varId] : ("SPIRV_" + std::to_string(space) + "_" + std::to_string(slot));
            const bool exists = std::any_of(reflection.Resources.begin(), reflection.Resources.end(), [&](const auto& r) {
                return (r.Space == space && r.BindPoint == slot && r.Type == resType) || r.Name == resName;
            });
            if (exists) continue;
            RHIShaderResourceBinding b;
            b.Name = resName;
            b.Type = resType;
            b.BindPoint = slot;
            b.BindCount = bindCount;
            b.Space = space;
            b.Stage = reflection.Stage;
            b.TextureDimension = texDim;
            reflection.Resources.push_back(std::move(b));

            if (resType == RHIResourceType::ConstantBuffer && !reflection.FindConstantBuffer(resName)) {
                RHIShaderConstantBuffer cb;
                cb.Name = std::move(resName);
                cb.BindPoint = slot;
                cb.Space = space;
                cb.Size = byteSize(baseTypeId);
                reflection.ConstantBuffers.push_back(std::move(cb));
            }
        }
    }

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

    namespace {
        bool ReadRawLocalDiskFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes) {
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

        void WriteRawLocalDiskFileAtomically(const std::filesystem::path& target, std::span<const uint8_t> bytes) {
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

            static std::atomic<uint64_t> s_TmpCounter{0};
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            std::filesystem::path tempPath = target;
            tempPath += ".tmp." + std::to_string(now) + "." + std::to_string(s_TmpCounter.fetch_add(1, std::memory_order_relaxed));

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

        std::string NormalizePrewarmDirString(std::string dir) {
            std::replace(dir.begin(), dir.end(), '\\', '/');
            while (!dir.empty() && dir.back() == '/') {
                dir.pop_back();
            }
            return dir;
        }
    } // namespace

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

    RHIShaderCompileResult RHIShaderCompiler::Compile(const RHIShaderCompileDesc& desc) {
        RHIShaderCompileResult result;

        if (desc.Source.empty()) {
            result.ErrorMessage = "Shader compilation failed: source code is empty.";
            return result;
        }

        bool allowDXCFallback = true;
        bool writePrewarmOnCompile = false;
        bool diskCacheEnabled = true;
        std::string prewarmDir;
        std::filesystem::path diskCacheDir;
        {
            std::scoped_lock lock(m_Mutex);
            allowDXCFallback = m_AllowDXCFallback;
            writePrewarmOnCompile = m_WritePrewarmOnCompile;
            diskCacheEnabled = m_DiskCacheEnabled;
            prewarmDir = m_PrewarmDirectory;
            diskCacheDir = m_DiskCacheDirectory.empty() ? GetDefaultDiskCacheDirectory() : m_DiskCacheDirectory;
        }

        const SHA256Digest contentKey = ComputeContentKey(desc);
        const std::string shaderLabel = desc.SourcePath.empty()
            ? std::string("inline")
            : std::filesystem::path(desc.SourcePath).filename().generic_string();

        if (TryLoadPrewarmedWithKey(desc, contentKey, prewarmDir, result)) {
            NotifyCompileEvent(shaderLabel, desc.EntryPoint, true);
            return result;
        }

        if (!allowDXCFallback) {
            const std::string normPrewarm = NormalizePrewarmDirString(prewarmDir);
            const std::string hex = contentKey.ToHex();
            const std::string expectedVirtPath = normPrewarm.empty() ? (hex + ".kiteshader") : (normPrewarm + "/" + hex + ".kiteshader");
            result.ErrorMessage = "Prewarmed shader cache miss and runtime DXC fallback is disabled (" +
                expectedVirtPath + ").";
            return result;
        }

        const bool useLocalDiskCache = diskCacheEnabled && !FileSystem::IsStrictPackageMode();
        if (useLocalDiskCache && TryLoadDiskCacheWithKey(desc, contentKey, diskCacheDir, result)) {
            NotifyCompileEvent(shaderLabel, desc.EntryPoint, true);
            return result;
        }

        if (!IsInitialized()) {
            if (!Init()) {
                result.ErrorMessage = "RHIShaderCompiler is not initialized and dxcompiler.dll could not be loaded.";
                return result;
            }
        }

        ScopedDxcWorker workerScope(*this);
        DxcWorkerContext worker{};
        if (!workerScope.Acquire(worker) || !worker.Compiler || !worker.Utils) {
            result.ErrorMessage = "RHIShaderCompiler: Failed to acquire DXC compiler worker context.";
            return result;
        }

        m_DXCCompileCount.fetch_add(1, std::memory_order_relaxed);

        auto* pCompiler = static_cast<IDxcCompiler3*>(worker.Compiler);
        Microsoft::WRL::ComPtr<VfsDxcIncludeHandler> vfsIncludeHandler(
            new VfsDxcIncludeHandler(static_cast<IDxcUtils*>(worker.Utils),
                                     static_cast<IDxcIncludeHandler*>(worker.IncludeHandler),
                                     desc.SourcePath,
                                     desc.IncludeDirs));
        auto* pIncludeHandler = vfsIncludeHandler.Get();

        DxcBuffer sourceBuffer = {};
        sourceBuffer.Ptr = desc.Source.data();
        sourceBuffer.Size = desc.Source.size();
        sourceBuffer.Encoding = DXC_CP_UTF8;

        std::vector<std::wstring> wargs;

        // Entry point: -E <entryPoint>
        wargs.push_back(L"-E");
        wargs.push_back(ToWide(desc.EntryPoint));

        // Target profile: -T <profile>
        std::string profile = GetProfileTarget(desc.Stage, desc.ShaderModel);
        wargs.push_back(L"-T");
        wargs.push_back(ToWide(profile));

        // HLSL standard version: -HV <version> (e.g. 2021)
        if (!desc.HLSLVersion.empty()) {
            wargs.push_back(L"-HV");
            wargs.push_back(ToWide(desc.HLSLVersion));
        }

        // Optimization level
        if (desc.Optimization) {
            wargs.push_back(L"-O3");
        } else {
            wargs.push_back(L"-O0");
        }

        // Debug information
        if (desc.GenerateDebugInfo) {
            wargs.push_back(L"-Zi");
            wargs.push_back(L"-Qembed_debug");
        }

        // Column major packing by default
        wargs.push_back(L"-Zpc");

        // Target format configuration
        if (desc.Format == RHIShaderFormat::SPIRV) {
            wargs.push_back(L"-spirv");
            if (desc.EnableVulkanDXLayout) {
                wargs.push_back(L"-fvk-use-dx-layout");
            }
            std::wstring vkEnv = L"-fspv-target-env=" + ToWide(desc.VulkanTargetEnv);
            wargs.push_back(vkEnv);

            // Shift sampler bindings to 128 to match NRI vkBindingOffsets.sRegister = 128
            wargs.push_back(L"-fvk-s-shift");
            wargs.push_back(L"128");
            wargs.push_back(L"all");

            if (desc.Stage == RHIShaderStage::Task || desc.Stage == RHIShaderStage::Mesh) {
                wargs.push_back(L"-fspv-extension=SPV_EXT_mesh_shader");
                wargs.push_back(L"-fspv-extension=SPV_EXT_descriptor_indexing");
            }
            {
                unsigned smMajor = 6, smMinor = 0;
                if (sscanf_s(desc.ShaderModel.c_str(), "%u_%u", &smMajor, &smMinor) == 2 &&
                    (smMajor > 6 || (smMajor == 6 && smMinor >= 6))) {
                    wargs.push_back(L"-fspv-extension=SPV_EXT_shader_image_int64");
                }
            }

            // Preprocessor defines for Vulkan/SPIR-V
            wargs.push_back(L"-D");
            wargs.push_back(L"__spirv__=1");
        } else {
            // Direct3D 12 DXIL defines
            wargs.push_back(L"-D");
            wargs.push_back(L"__directx__=1");
            wargs.push_back(L"-D");
            wargs.push_back(L"_DX12=1");
        }

        // Custom user preprocessor macros
        for (const auto& macro : desc.Macros) {
            std::wstring def = ToWide(macro.Name);
            if (!macro.Definition.empty()) {
                def += L"=" + ToWide(macro.Definition);
            }
            wargs.push_back(L"-D");
            wargs.push_back(def);
        }

        // Include directories
        for (const auto& incDir : desc.IncludeDirs) {
            wargs.push_back(L"-I");
            wargs.push_back(ToWide(incDir));
        }

        if (!desc.SourcePath.empty()) {
            auto p = PathFromUtf8(desc.SourcePath);
            if (p.has_parent_path()) {
                wargs.push_back(L"-I");
                wargs.push_back(ToWide(PathToUtf8(p.parent_path())));
            }
        }

        // Add standard NRI HLSL include directories
        std::vector<std::string> nriIncludes = {
            "ThirdParty/NRI/Include",
            "../ThirdParty/NRI/Include",
            "../../ThirdParty/NRI/Include",
            "../../../ThirdParty/NRI/Include",
            "../../../../ThirdParty/NRI/Include"
        };
        for (const auto& nriInc : nriIncludes) {
            if (std::filesystem::exists(nriInc)) {
                wargs.push_back(L"-I");
                wargs.push_back(ToWide(nriInc));
                break;
            }
        }

        std::vector<LPCWSTR> pszArgs;
        pszArgs.reserve(wargs.size());
        for (const auto& w : wargs) {
            pszArgs.push_back(w.c_str());
        }

        IDxcResult* pCompileResult = nullptr;
        HRESULT hr = pCompiler->Compile(
            &sourceBuffer,
            pszArgs.data(),
            static_cast<UINT32>(pszArgs.size()),
            pIncludeHandler,
            IID_PPV_ARGS(&pCompileResult)
        );

        if (FAILED(hr) || !pCompileResult) {
            result.ErrorMessage = "IDxcCompiler3::Compile failed with HRESULT 0x" + std::to_string(hr);
            return result;
        }

        HRESULT hrStatus = S_OK;
        pCompileResult->GetStatus(&hrStatus);

        // Retrieve error / warning messages
        IDxcBlobUtf8* pErrors = nullptr;
        if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&pErrors), nullptr)) && pErrors) {
            if (pErrors->GetStringLength() > 0) {
                if (FAILED(hrStatus)) {
                    result.ErrorMessage = pErrors->GetStringPointer();
                } else {
                    result.WarningMessage = pErrors->GetStringPointer();
                }
            }
            pErrors->Release();
        }

        // Retrieve compiled bytecode blob
        if (SUCCEEDED(hrStatus)) {
            IDxcBlob* pBytecodeBlob = nullptr;
            if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&pBytecodeBlob), nullptr)) && pBytecodeBlob) {
                const uint8_t* pData = static_cast<const uint8_t*>(pBytecodeBlob->GetBufferPointer());
                size_t dataSize = pBytecodeBlob->GetBufferSize();

                result.Bytecode.Data.assign(pData, pData + dataSize);
                result.Bytecode.Format = desc.Format;
                result.Bytecode.Stage = desc.Stage;
                result.Bytecode.EntryPoint = desc.EntryPoint;
                result.Bytecode.SourceName = std::filesystem::path(desc.SourcePath).filename().generic_string();
                result.Success = true;

                pBytecodeBlob->Release();

                KITE_CORE_INFO("RHIShaderCompiler: Compiled {0} shader '{1}' to {2} ({3} bytes)",
                    StageToString(desc.Stage), desc.EntryPoint, FormatToString(desc.Format), dataSize);
            }

            // Extract reflection metadata using this worker's own DXC instances (lock-free).
            if (desc.Format == RHIShaderFormat::SPIRV) {
                result.Reflection = ReflectFromSourceWithWorker(worker, desc);
                ReconcileSPIRVDescriptorBindings(result.Bytecode, result.Reflection);
            } else {
                IDxcBlob* pReflBlob = nullptr;
                if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_REFLECTION, IID_PPV_ARGS(&pReflBlob), nullptr)) && pReflBlob) {
                    result.Reflection = ReflectWithUtils(worker.Utils, pReflBlob->GetBufferPointer(), pReflBlob->GetBufferSize(), desc.Stage, desc.Format, desc.EntryPoint);
                    pReflBlob->Release();
                } else if (!result.Bytecode.Data.empty()) {
                    result.Reflection = ReflectWithUtils(worker.Utils, result.Bytecode.GetData(), result.Bytecode.GetSize(), desc.Stage, desc.Format, desc.EntryPoint);
                }
            }
        } else {
            KITE_CORE_ERROR("RHIShaderCompiler compilation failed for {0} shader '{1}':\n{2}",
                StageToString(desc.Stage), desc.EntryPoint, result.ErrorMessage);
        }

        pCompileResult->Release();

        if (result.Success && result.Bytecode.IsValid()) {
            if (useLocalDiskCache) {
                SaveDiskCacheWithKey(desc, contentKey, diskCacheDir, result.Bytecode, result.Reflection);
            }

            if (writePrewarmOnCompile) {
                CookedShaderMetadata meta;
                meta.Format = desc.Format;
                meta.Stage = desc.Stage;
                meta.Optimization = desc.Optimization;
                meta.GenerateDebugInfo = desc.GenerateDebugInfo;
                meta.EnableVulkanDXLayout = desc.EnableVulkanDXLayout;
                meta.BytecodeSize = static_cast<uint32_t>(result.Bytecode.Data.size());
                meta.ContentKey = contentKey;
                meta.EntryPoint = desc.EntryPoint;
                meta.ShaderModel = desc.ShaderModel;
                meta.HLSLVersion = desc.HLSLVersion;
                meta.VulkanTargetEnv = desc.VulkanTargetEnv;
                meta.SourcePath = desc.SourcePath;

                std::vector<uint8_t> cookedBytes;
                std::string serErr;
                if (CookedShaderCodec::Serialize(meta, result.Bytecode.Data, result.Reflection, cookedBytes, &serErr)) {
                    const std::string normDir = NormalizePrewarmDirString(prewarmDir);
                    const std::string hex = contentKey.ToHex();
                    const std::string virtPath = normDir.empty() ? (hex + ".kiteshader") : (normDir + "/" + hex + ".kiteshader");
                    std::string ioErr;
                    if (!FileSystem::WriteBinaryFileAtomically(PathFromUtf8(virtPath), cookedBytes.data(), cookedBytes.size(), &ioErr)) {
                        KITE_CORE_WARN("RHIShaderCompiler: Failed to persist prewarmed shader '{}': {}", virtPath, ioErr);
                    }
                } else {
                    KITE_CORE_WARN("RHIShaderCompiler: Failed to serialize prewarmed shader: {}", serErr);
                }
            }

            NotifyCompileEvent(shaderLabel, desc.EntryPoint, false);
        }

        return result;
    }

    namespace {
        bool ReadShaderTextAny(const std::filesystem::path& filepath, std::string& outText) {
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

        bool ReadBinaryFileAny(const std::filesystem::path& filepath, std::vector<uint8_t>& outBytes) {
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

        void CollectIncludeHashesRecursive(
            std::string_view sourceText,
            const std::string& currentSourcePath,
            const std::vector<std::string>& includeDirs,
            std::unordered_set<std::string>& visited,
            SHA256Hasher& hasher)
        {
            std::istringstream stream{std::string(sourceText)};
            std::string line;
            while (std::getline(stream, line)) {
                const size_t start = line.find_first_not_of(" \t\r");
                if (start == std::string::npos || line.compare(start, 8, "#include") != 0) {
                    continue;
                }
                const size_t quoteStart = line.find_first_of("\"<", start + 8);
                if (quoteStart == std::string::npos) {
                    continue;
                }
                const char closeQuote = (line[quoteStart] == '\"') ? '\"' : '>';
                const size_t quoteEnd = line.find_first_of(closeQuote, quoteStart + 1);
                if (quoteEnd == std::string::npos) {
                    continue;
                }

                std::string req = line.substr(quoteStart + 1, quoteEnd - quoteStart - 1);
                std::replace(req.begin(), req.end(), '\\', '/');
                while (req.size() >= 2 && req[0] == '.' && req[1] == '/') {
                    req.erase(0, 2);
                }
                if (req.empty()) {
                    continue;
                }

                const std::string baseName = std::filesystem::path(req).filename().generic_string();
                std::vector<std::filesystem::path> candidates;
                if (!currentSourcePath.empty()) {
                    const auto srcParent = PathFromUtf8(currentSourcePath).parent_path();
                    if (!srcParent.empty()) {
                        candidates.push_back(srcParent / PathFromUtf8(req));
                        if (!baseName.empty()) {
                            candidates.push_back(srcParent / PathFromUtf8(baseName));
                        }
                    }
                }
                for (const auto& dir : includeDirs) {
                    const auto dirPath = PathFromUtf8(dir);
                    candidates.push_back(dirPath / PathFromUtf8(req));
                    if (!baseName.empty()) {
                        candidates.push_back(dirPath / PathFromUtf8(baseName));
                    }
                }
                if (!FileSystem::IsStrictPackageMode()) {
                    for (const auto& dir : RHIShaderLibrary::Get().GetIncludeDirectories()) {
                        const auto dirPath = PathFromUtf8(dir);
                        candidates.push_back(dirPath / PathFromUtf8(req));
                        if (!baseName.empty()) {
                            candidates.push_back(dirPath / PathFromUtf8(baseName));
                        }
                    }
                }
                candidates.push_back(PathFromUtf8(req));
                if (req.rfind("shaders/", 0) != 0) {
                    candidates.push_back(PathFromUtf8("shaders/" + req));
                }
                if (!baseName.empty()) {
                    candidates.push_back(PathFromUtf8("shaders/" + baseName));
                }

                for (const auto& candidate : candidates) {
                    if (candidate.empty()) {
                        continue;
                    }
                    std::filesystem::path resolvedTarget;
                    std::string incText;
                    if (candidate.is_absolute() && !FileSystem::IsStrictPackageMode()) {
                        const auto st = FileSystem::StatFile(candidate);
                        if (st.Exists && st.IsRegularFile) {
                            resolvedTarget = candidate.lexically_normal();
                            incText = FileSystem::ReadTextFile(candidate);
                        }
                    }
                    if (resolvedTarget.empty()) {
                        if (FileSystem::Exists(candidate)) {
                            resolvedTarget = candidate.lexically_normal();
                            incText = FileSystem::ReadTextFile(candidate);
                        } else {
                            const auto vfsResolved = FileSystem::ResolveAssetPath(candidate);
                            if (!vfsResolved.empty() && FileSystem::Exists(vfsResolved)) {
                                resolvedTarget = vfsResolved.lexically_normal();
                                incText = FileSystem::ReadTextFile(vfsResolved);
                            }
                        }
                    }
                    if (resolvedTarget.empty()) {
                        continue;
                    }

                    const std::string visitKey = req + "|" + NormalizeShaderTextLineEndings(incText);
                    if (!visited.insert(visitKey).second) {
                        break;
                    }

                    const std::string normalizedInc = NormalizeShaderTextLineEndings(incText);
                    const SHA256Digest incDigest = SHA256Hasher::ComputeString(normalizedInc);
                    hasher.UpdateLengthFramed(req);
                    hasher.Update(incDigest.Bytes.data(), incDigest.Bytes.size());

                    CollectIncludeHashesRecursive(normalizedInc,
                                                  PathToUtf8(resolvedTarget),
                                                  includeDirs,
                                                  visited,
                                                  hasher);
                    break;
                }
            }
        }
    } // namespace

    SHA256Digest RHIShaderCompiler::ComputeIncludesHash(const RHIShaderCompileDesc& desc) const {
        SHA256Hasher hasher;
        std::unordered_set<std::string> visited;
        CollectIncludeHashesRecursive(desc.Source, desc.SourcePath, desc.IncludeDirs, visited, hasher);
        return hasher.Finalize();
    }

    SHA256Digest RHIShaderCompiler::ComputeContentKey(const RHIShaderCompileDesc& desc) const {
        const std::string normalizedSource = NormalizeShaderTextLineEndings(desc.Source);
        const SHA256Digest includesHash = ComputeIncludesHash(desc);

        std::vector<RHIShaderMacro> sortedMacros = desc.Macros;
        std::sort(sortedMacros.begin(), sortedMacros.end(), [](const RHIShaderMacro& a, const RHIShaderMacro& b) {
            if (a.Name != b.Name) {
                return a.Name < b.Name;
            }
            return a.Definition < b.Definition;
        });

        SHA256Hasher hasher;
        hasher.UpdateLengthFramed("AXSHDR_V1");
        hasher.UpdateLengthFramed(normalizedSource);
        hasher.UpdateLengthFramed(desc.EntryPoint);
        hasher.UpdateU32(static_cast<uint32_t>(desc.Stage));
        hasher.UpdateU32(static_cast<uint32_t>(desc.Format));
        hasher.UpdateLengthFramed(desc.ShaderModel);
        hasher.UpdateLengthFramed(desc.HLSLVersion);
        hasher.UpdateU32(desc.Optimization ? 1u : 0u);
        hasher.UpdateU32(desc.GenerateDebugInfo ? 1u : 0u);
        hasher.UpdateU32(desc.EnableVulkanDXLayout ? 1u : 0u);
        hasher.UpdateLengthFramed(desc.VulkanTargetEnv);
        hasher.UpdateU32(static_cast<uint32_t>(sortedMacros.size()));
        for (const auto& macro : sortedMacros) {
            hasher.UpdateLengthFramed(macro.Name);
            hasher.UpdateLengthFramed(macro.Definition);
        }
        hasher.Update(includesHash.Bytes.data(), includesHash.Bytes.size());
        return hasher.Finalize();
    }

    std::string RHIShaderCompiler::GetPrewarmedVirtualPath(const RHIShaderCompileDesc& desc) const {
        std::string dir;
        {
            std::scoped_lock lock(m_Mutex);
            dir = m_PrewarmDirectory;
        }
        dir = NormalizePrewarmDirString(std::move(dir));
        const std::string hex = ComputeContentKey(desc).ToHex();
        return dir.empty() ? (hex + ".kiteshader") : (dir + "/" + hex + ".kiteshader");
    }

    bool RHIShaderCompiler::TryLoadPrewarmedWithKey(const RHIShaderCompileDesc& desc,
                                                    const SHA256Digest& contentKey,
                                                    const std::string& prewarmDir,
                                                    RHIShaderCompileResult& outResult) const {
        if (desc.Source.empty()) {
            return false;
        }

        const std::string normDir = NormalizePrewarmDirString(prewarmDir);
        const std::string hex = contentKey.ToHex();
        const std::string virtPath = normDir.empty() ? (hex + ".kiteshader") : (normDir + "/" + hex + ".kiteshader");

        std::vector<uint8_t> cookedBytes;
        if (!ReadBinaryFileAny(PathFromUtf8(virtPath), cookedBytes) || cookedBytes.empty()) {
            return false;
        }

        CookedShaderMetadata meta;
        RHIShaderBytecode bytecode;
        RHIShaderReflection reflection;
        std::string error;
        if (!CookedShaderCodec::Deserialize(cookedBytes, meta, bytecode, reflection, &error)) {
            KITE_CORE_WARN("RHIShaderCompiler: Corrupt prewarmed shader '{}': {}", virtPath, error);
            return false;
        }

        if (meta.ContentKey != contentKey ||
            meta.Format != desc.Format ||
            meta.Stage != desc.Stage ||
            meta.EntryPoint != desc.EntryPoint) {
            KITE_CORE_WARN("RHIShaderCompiler: Metadata/key mismatch in prewarmed shader '{}'", virtPath);
            return false;
        }

        outResult = RHIShaderCompileResult{};
        outResult.Success = true;
        outResult.IsCacheHit = true;
        outResult.CachedPath = PathFromUtf8(virtPath);
        if (bytecode.SourceName.empty()) {
            const std::string& srcRef = !desc.SourcePath.empty() ? desc.SourcePath : meta.SourcePath;
            bytecode.SourceName = std::filesystem::path(srcRef).filename().generic_string();
        }
        outResult.Bytecode = std::move(bytecode);
        outResult.Reflection = std::move(reflection);

        m_PrewarmHitCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool RHIShaderCompiler::TryLoadPrewarmed(const RHIShaderCompileDesc& desc, RHIShaderCompileResult& outResult) const {
        if (desc.Source.empty()) {
            return false;
        }
        std::string prewarmDir;
        {
            std::scoped_lock lock(m_Mutex);
            prewarmDir = m_PrewarmDirectory;
        }
        const SHA256Digest contentKey = ComputeContentKey(desc);
        return TryLoadPrewarmedWithKey(desc, contentKey, prewarmDir, outResult);
    }

    bool RHIShaderCompiler::TryLoadDiskCacheWithKey(const RHIShaderCompileDesc& desc,
                                                    const SHA256Digest& contentKey,
                                                    const std::filesystem::path& diskCacheDir,
                                                    RHIShaderCompileResult& outResult) const {
        if (desc.Source.empty() || diskCacheDir.empty()) {
            return false;
        }

        const std::filesystem::path cachePath = diskCacheDir / (contentKey.ToHex() + ".kiteshader");
        std::vector<uint8_t> cookedBytes;
        if (!ReadRawLocalDiskFile(cachePath, cookedBytes)) {
            return false;
        }

        CookedShaderMetadata meta;
        RHIShaderBytecode bytecode;
        RHIShaderReflection reflection;
        std::string error;
        if (!CookedShaderCodec::Deserialize(cookedBytes, meta, bytecode, reflection, &error)) {
            KITE_CORE_WARN("RHIShaderCompiler: Ignoring corrupt disk cache shader '{}': {}", PathToUtf8(cachePath), error);
            return false;
        }

        if (meta.ContentKey != contentKey ||
            meta.Format != desc.Format ||
            meta.Stage != desc.Stage ||
            meta.EntryPoint != desc.EntryPoint) {
            KITE_CORE_WARN("RHIShaderCompiler: Metadata/key mismatch in disk cache shader '{}'", PathToUtf8(cachePath));
            return false;
        }

        outResult = RHIShaderCompileResult{};
        outResult.Success = true;
        outResult.IsCacheHit = true;
        outResult.CachedPath = cachePath;
        if (bytecode.SourceName.empty()) {
            const std::string& srcRef = !desc.SourcePath.empty() ? desc.SourcePath : meta.SourcePath;
            bytecode.SourceName = std::filesystem::path(srcRef).filename().generic_string();
        }
        outResult.Bytecode = std::move(bytecode);
        outResult.Reflection = std::move(reflection);

        m_DiskCacheHitCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void RHIShaderCompiler::SaveDiskCacheWithKey(const RHIShaderCompileDesc& desc,
                                                 const SHA256Digest& contentKey,
                                                 const std::filesystem::path& diskCacheDir,
                                                 const RHIShaderBytecode& bytecode,
                                                 const RHIShaderReflection& reflection) const {
        if (diskCacheDir.empty() || !bytecode.IsValid()) {
            return;
        }

        CookedShaderMetadata meta;
        meta.Format = desc.Format;
        meta.Stage = desc.Stage;
        meta.Optimization = desc.Optimization;
        meta.GenerateDebugInfo = desc.GenerateDebugInfo;
        meta.EnableVulkanDXLayout = desc.EnableVulkanDXLayout;
        meta.BytecodeSize = static_cast<uint32_t>(bytecode.Data.size());
        meta.ContentKey = contentKey;
        meta.EntryPoint = desc.EntryPoint;
        meta.ShaderModel = desc.ShaderModel;
        meta.HLSLVersion = desc.HLSLVersion;
        meta.VulkanTargetEnv = desc.VulkanTargetEnv;
        meta.SourcePath = desc.SourcePath;

        std::vector<uint8_t> cookedBytes;
        std::string serErr;
        if (!CookedShaderCodec::Serialize(meta, bytecode.Data, reflection, cookedBytes, &serErr)) {
            KITE_CORE_WARN("RHIShaderCompiler: Failed to serialize disk cache shader: {}", serErr);
            return;
        }

        const std::filesystem::path cachePath = diskCacheDir / (contentKey.ToHex() + ".kiteshader");
        WriteRawLocalDiskFileAtomically(cachePath, cookedBytes);
    }

    RHIShaderCompileResult RHIShaderCompiler::CompileFromFile(const std::filesystem::path& filepath, const RHIShaderCompileDesc& desc) {
        RHIShaderCompileResult result;
        std::string source;
        if (!ReadShaderTextAny(filepath, source)) {
            result.ErrorMessage = "Shader file does not exist or failed to open: " + PathToUtf8(filepath);
            return result;
        }

        RHIShaderCompileDesc fullDesc = desc;
        fullDesc.Source = std::move(source);
        fullDesc.SourcePath = PathToUtf8(filepath);

        return Compile(fullDesc);
    }

    RHIShaderCompileResult RHIShaderCompiler::CompileForActiveBackend(const RHIShaderCompileDesc& desc) {
        RHIShaderCompileDesc activeDesc = desc;
        auto backend = RHIDevice::Get().GetBackend();
        if (backend == RHIType::Vulkan) {
            activeDesc.Format = RHIShaderFormat::SPIRV;
        } else {
            activeDesc.Format = RHIShaderFormat::DXIL;
        }
        return Compile(activeDesc);
    }

    bool RHIShaderCompiler::Preprocess(const RHIShaderCompileDesc& desc, std::string& source, std::string& error) {
        source.clear(); error.clear();
        if (!IsInitialized() && !Init()) { error="DXC initialization failed."; return false; }
        ScopedDxcWorker workerScope(*this);
        DxcWorkerContext worker{};
        if (!workerScope.Acquire(worker) || !worker.Compiler || !worker.Utils) {
            error = "Failed to acquire DXC compiler worker context.";
            return false;
        }
        std::vector<std::wstring> arguments{L"-P",L"-HV",ToWide(desc.HLSLVersion)};
        arguments.push_back(L"-D"); arguments.push_back(desc.Format==RHIShaderFormat::SPIRV?L"__spirv__=1":L"__directx__=1");
        if (desc.Format!=RHIShaderFormat::SPIRV) {arguments.push_back(L"-D");arguments.push_back(L"_DX12=1");}
        if (!desc.SourcePath.empty()) {arguments.push_back(L"-I");arguments.push_back(PathFromUtf8(desc.SourcePath).parent_path().wstring());}
        for (const auto& dir:desc.IncludeDirs) {arguments.push_back(L"-I");arguments.push_back(ToWide(dir));}
        for (const auto& macro:desc.Macros) {arguments.push_back(L"-D");arguments.push_back(ToWide(macro.Name+"="+macro.Definition));}
        std::vector<LPCWSTR> raw;
        for (auto& argument:arguments) raw.push_back(argument.c_str());
        DxcBuffer buffer{desc.Source.data(),desc.Source.size(),DXC_CP_UTF8};
        Microsoft::WRL::ComPtr<VfsDxcIncludeHandler> vfsIncludeHandler(
            new VfsDxcIncludeHandler(static_cast<IDxcUtils*>(worker.Utils),
                                     static_cast<IDxcIncludeHandler*>(worker.IncludeHandler),
                                     desc.SourcePath,
                                     desc.IncludeDirs));
        Microsoft::WRL::ComPtr<IDxcResult> result;
        HRESULT hr=static_cast<IDxcCompiler3*>(worker.Compiler)->Compile(&buffer,raw.data(),static_cast<UINT32>(raw.size()),vfsIncludeHandler.Get(),IID_PPV_ARGS(&result));
        if (FAILED(hr) || !result) {error="DXC preprocessing failed.";return false;}
        HRESULT status; result->GetStatus(&status);
        Microsoft::WRL::ComPtr<IDxcBlobUtf8> messages,output;
        result->GetOutput(DXC_OUT_ERRORS,IID_PPV_ARGS(&messages),nullptr);
        if (FAILED(status)) {error=messages?messages->GetStringPointer():"DXC preprocessing failed.";return false;}
        result->GetOutput(DXC_OUT_HLSL,IID_PPV_ARGS(&output),nullptr);
        if (!output) {error="DXC did not return preprocessed source.";return false;}
        source.assign(output->GetStringPointer(),output->GetStringLength());
        return true;
    }

    static uint32_t FNV1aHash(const std::string& str, uint32_t seed = 2166136261u) {
        uint32_t hash = seed;
        for (char c : str) {
            hash ^= static_cast<uint8_t>(c);
            hash *= 16777619u;
        }
        return hash;
    }

    std::filesystem::path RHIShaderCompiler::ComputeCachePath(
        const std::filesystem::path& sourcePath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir) const
    {
        std::scoped_lock lock(m_Mutex);
        std::filesystem::path targetDir = cacheDir.empty() ? m_DefaultCacheDirectory : cacheDir;
        std::string ext = (desc.Format == RHIShaderFormat::SPIRV) ? ".spv" : ".dxil";
        std::string formatTag = (desc.Format == RHIShaderFormat::SPIRV) ? "spv" : "dxil";

        // Build deterministic configuration hash
        uint32_t hash = 2166136261u;
        hash = FNV1aHash(desc.EntryPoint, hash);
        hash = FNV1aHash(GetProfileTarget(desc.Stage, desc.ShaderModel), hash);
        hash = FNV1aHash(desc.ShaderModel, hash);
        hash = FNV1aHash(desc.HLSLVersion, hash);
        hash = FNV1aHash(desc.Optimization ? "O3" : "O0", hash);
        hash = FNV1aHash(desc.EnableVulkanDXLayout ? "dxlayout" : "stdlayout", hash);
        hash = FNV1aHash(desc.VulkanTargetEnv, hash);

        // Sort macros for deterministic hash
        auto sortedMacros = desc.Macros;
        std::sort(sortedMacros.begin(), sortedMacros.end(), [](const RHIShaderMacro& a, const RHIShaderMacro& b) {
            return a.Name < b.Name;
        });
        for (const auto& macro : sortedMacros) {
            hash = FNV1aHash(macro.Name + "=" + macro.Definition + ";", hash);
        }

        std::stringstream ss;
        ss << std::hex << std::setfill('0') << std::setw(8) << hash;
        std::string hashStr = ss.str();

        std::string stem = PathToUtf8(sourcePath.stem());
        std::string stageTag = StageToString(desc.Stage);
        std::string filename = stem + "_" + desc.EntryPoint + "_" + stageTag + "_" + formatTag + "_" + hashStr + ext;

        return targetDir / PathFromUtf8(filename);
    }

    static void ExtractDependenciesInternal(
        const std::filesystem::path& filepath,
        const std::vector<std::string>& includeDirs,
        std::unordered_set<std::string>& visited,
        std::vector<std::filesystem::path>& result)
    {
        std::string canonicalKey = PathToUtf8(filepath.lexically_normal());
        if (visited.count(canonicalKey)) return;
        visited.insert(canonicalKey);

        if (!FileSystem::Exists(filepath)) return;

        const std::string text = FileSystem::ReadTextFile(filepath);
        if (text.empty()) return;
        std::istringstream file(text);

        std::vector<std::filesystem::path> searchDirs;
        if (filepath.has_parent_path()) {
            searchDirs.push_back(filepath.parent_path());
        }
        for (const auto& inc : includeDirs) {
            searchDirs.push_back(PathFromUtf8(inc));
        }
        if (!FileSystem::IsStrictPackageMode()) {
            searchDirs.push_back("ThirdParty/NRI/Include");
            searchDirs.push_back("../ThirdParty/NRI/Include");
            searchDirs.push_back("../../ThirdParty/NRI/Include");
            searchDirs.push_back("../../../ThirdParty/NRI/Include");
            searchDirs.push_back("../../../../ThirdParty/NRI/Include");
        }

        std::string line;
        while (std::getline(file, line)) {
            size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos) continue;

            if (line.compare(start, 8, "#include") == 0) {
                size_t quoteStart = line.find_first_of("\"<", start + 8);
                if (quoteStart == std::string::npos) continue;
                char closeQuote = (line[quoteStart] == '\"') ? '\"' : '>';
                size_t quoteEnd = line.find_first_of(closeQuote, quoteStart + 1);
                if (quoteEnd == std::string::npos) continue;

                std::string incName = line.substr(quoteStart + 1, quoteEnd - quoteStart - 1);
                for (const auto& searchDir : searchDirs) {
                    std::filesystem::path candidate = searchDir / PathFromUtf8(incName);
                    if (FileSystem::Exists(candidate)) {
                        std::filesystem::path normCandidate = candidate.lexically_normal();
                        result.push_back(normCandidate);
                        ExtractDependenciesInternal(normCandidate, includeDirs, visited, result);
                        break;
                    }
                }
            }
        }
    }

    std::vector<std::filesystem::path> RHIShaderCompiler::ExtractIncludeDependencies(
        const std::filesystem::path& filepath,
        const std::vector<std::string>& includeDirs)
    {
        std::vector<std::filesystem::path> dependencies;
        std::unordered_set<std::string> visited;
        ExtractDependenciesInternal(filepath, includeDirs, visited, dependencies);
        return dependencies;
    }

    RHIShaderCompileResult RHIShaderCompiler::LoadOrCompileFromFile(
        const std::filesystem::path& filepath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir,
        bool forceRecompile)
    {
        std::scoped_lock lock(m_Mutex);
        RHIShaderCompileResult result;

        std::string sourceText;
        const bool hasSource = ReadShaderTextAny(filepath, sourceText);
        if (!forceRecompile && hasSource) {
            RHIShaderCompileDesc fullDesc = desc;
            fullDesc.Source = sourceText;
            fullDesc.SourcePath = PathToUtf8(filepath);
            if (TryLoadPrewarmed(fullDesc, result)) {
                return result;
            }
        }

        if (!hasSource) {
            result.ErrorMessage = "Shader source file does not exist: " + PathToUtf8(filepath);
            return result;
        }

        std::filesystem::path cachePath = ComputeCachePath(filepath, desc, cacheDir);
        result.CachedPath = cachePath;

        bool needsCompile = forceRecompile;

        if (!needsCompile && !FileSystem::IsStrictPackageMode() && std::filesystem::exists(cachePath)) {
            std::error_code ec;
            auto cacheTime = std::filesystem::last_write_time(cachePath, ec);
            auto sourceTime = std::filesystem::last_write_time(filepath, ec);

            if (!ec && sourceTime <= cacheTime) {
                // Validate all include dependencies
                auto deps = ExtractIncludeDependencies(filepath, desc.IncludeDirs);
                bool depStale = false;
                for (const auto& dep : deps) {
                    if (std::filesystem::exists(dep)) {
                        auto depTime = std::filesystem::last_write_time(dep, ec);
                        if (!ec && depTime > cacheTime) {
                            depStale = true;
                            KITE_CORE_INFO("RHIShaderCompiler: Dependency '{0}' is newer than cache for '{1}'. Triggering recompile.",
                                PathToUtf8(dep.filename()), PathToUtf8(filepath.filename()));
                            break;
                        }
                    }
                }

                if (!depStale) {
                    // CACHE HIT!
                    auto cachedBytecode = RHIShaderBytecode::LoadFromFile(cachePath, desc.Format, desc.Stage, desc.EntryPoint);
                    if (cachedBytecode.IsValid()) {
                        result.Success = true;
                        result.Bytecode = std::move(cachedBytecode);
                        result.IsCacheHit = true;

                        // Populate reflection metadata
                        if (desc.Format == RHIShaderFormat::SPIRV) {
                            RHIShaderCompileDesc reflDesc = desc;
                            reflDesc.Source = sourceText;
                            reflDesc.SourcePath = PathToUtf8(filepath);
                            result.Reflection = ReflectFromSource(reflDesc);
                            ReconcileSPIRVDescriptorBindings(result.Bytecode, result.Reflection);
                        } else {
                            result.Reflection = Reflect(result.Bytecode);
                        }

                        KITE_CORE_INFO("RHIShaderCompiler: Cache hit for {0} shader '{1}' ({2} bytes) from '{3}'",
                            StageToString(desc.Stage), desc.EntryPoint, result.Bytecode.GetSize(), PathToUtf8(cachePath));
                        return result;
                    }
                }
            }
        }

        // Cache Miss, Stale, or Forced Recompile
        KITE_CORE_INFO("RHIShaderCompiler: Cache miss for {0} shader '{1}'. Compiling from source '{2}'...",
            StageToString(desc.Stage), desc.EntryPoint, PathToUtf8(filepath));

        result = CompileFromFile(filepath, desc);
        result.CachedPath = cachePath;
        result.IsCacheHit = false;

        if (result.Success) {
            if (result.Bytecode.SaveToFile(cachePath)) {
                KITE_CORE_INFO("RHIShaderCompiler: Successfully cached bytecode to '{0}'", PathToUtf8(cachePath));
            } else {
                KITE_CORE_WARN("RHIShaderCompiler: Failed to write bytecode cache to '{0}'", PathToUtf8(cachePath));
            }
        }

        return result;
    }

    RHIShaderCompileResult RHIShaderCompiler::LoadOrCompileForActiveBackend(
        const std::filesystem::path& filepath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir,
        bool forceRecompile)
    {
        std::scoped_lock lock(m_Mutex);
        RHIShaderCompileDesc activeDesc = desc;
        auto backend = RHIDevice::Get().GetBackend();
        if (backend == RHIType::Vulkan) {
            activeDesc.Format = RHIShaderFormat::SPIRV;
        } else {
            activeDesc.Format = RHIShaderFormat::DXIL;
        }
        return LoadOrCompileFromFile(filepath, activeDesc, cacheDir, forceRecompile);
    }

    bool RHIShaderCompiler::InvalidateCache(
        const std::filesystem::path& sourcePath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir)
    {
        std::scoped_lock lock(m_Mutex);
        std::filesystem::path cachePath = ComputeCachePath(sourcePath, desc, cacheDir);
        if (std::filesystem::exists(cachePath)) {
            std::error_code ec;
            return std::filesystem::remove(cachePath, ec);
        }
        return false;
    }

    size_t RHIShaderCompiler::ClearCache(const std::filesystem::path& cacheDir) {
        std::scoped_lock lock(m_Mutex);
        std::filesystem::path targetDir = cacheDir.empty() ? m_DefaultCacheDirectory : cacheDir;
        if (!std::filesystem::exists(targetDir)) return 0;

        size_t count = 0;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(targetDir, ec)) {
            if (entry.is_regular_file()) {
                std::string ext = PathToUtf8(entry.path().extension());
                if (ext == ".dxil" || ext == ".spv" || ext == ".bin") {
                    if (std::filesystem::remove(entry.path(), ec)) {
                        count++;
                    }
                }
            }
        }
        return count;
    }

    std::string RHIShaderCompiler::GetProfileTarget(RHIShaderStage stage, const std::string& shaderModel) {
        std::string sm = shaderModel.empty() ? "6_0" : shaderModel;
        switch (stage) {
            case RHIShaderStage::Vertex:       return "vs_" + sm;
            case RHIShaderStage::Fragment:     return "ps_" + sm;
            case RHIShaderStage::Compute:      return "cs_" + sm;
            case RHIShaderStage::Geometry:     return "gs_" + sm;
            case RHIShaderStage::Hull:         return "hs_" + sm;
            case RHIShaderStage::Domain:       return "ds_" + sm;
            case RHIShaderStage::Mesh:
            case RHIShaderStage::Task: {
                const bool needsUpgradeTo65 =
                    sm == "6_0" || sm == "6_1" || sm == "6_2" || sm == "6_3" || sm == "6_4";
                const std::string meshSm = needsUpgradeTo65 ? "6_5" : sm;
                return (stage == RHIShaderStage::Mesh ? "ms_" : "as_") + meshSm;
            }
            case RHIShaderStage::RayGen:
            case RHIShaderStage::Miss:
            case RHIShaderStage::ClosestHit:
            case RHIShaderStage::AnyHit:
            case RHIShaderStage::Intersection:
            case RHIShaderStage::Callable:     return "lib_" + (sm == "6_0" ? "6_3" : sm);
            default:                           return "vs_" + sm;
        }
    }

    nri::StageBits RHIShaderCompiler::StageToNRI(RHIShaderStage stage) {
        switch (stage) {
            case RHIShaderStage::Vertex:       return nri::StageBits::VERTEX_SHADER;
            case RHIShaderStage::Fragment:     return nri::StageBits::FRAGMENT_SHADER;
            case RHIShaderStage::Compute:      return nri::StageBits::COMPUTE_SHADER;
            case RHIShaderStage::Geometry:     return nri::StageBits::GEOMETRY_SHADER;
            case RHIShaderStage::Hull:         return nri::StageBits::TESS_CONTROL_SHADER;
            case RHIShaderStage::Domain:       return nri::StageBits::TESS_EVALUATION_SHADER;
            case RHIShaderStage::Task:         return nri::StageBits::TASK_SHADER;
            case RHIShaderStage::Mesh:         return nri::StageBits::MESH_SHADER;
            case RHIShaderStage::RayGen:       return nri::StageBits::RAYGEN_SHADER;
            case RHIShaderStage::Miss:         return nri::StageBits::MISS_SHADER;
            case RHIShaderStage::ClosestHit:   return nri::StageBits::CLOSEST_HIT_SHADER;
            case RHIShaderStage::AnyHit:       return nri::StageBits::ANY_HIT_SHADER;
            case RHIShaderStage::Intersection: return nri::StageBits::INTERSECTION_SHADER;
            case RHIShaderStage::Callable:     return nri::StageBits::CALLABLE_SHADER;
            default:                           return nri::StageBits::ALL;
        }
    }

    const char* RHIShaderCompiler::FormatToString(RHIShaderFormat format) {
        switch (format) {
            case RHIShaderFormat::DXIL:  return "Direct3D 12 DXIL";
            case RHIShaderFormat::SPIRV: return "Vulkan 1.3 SPIR-V";
            case RHIShaderFormat::DXBC:  return "Legacy DXBC";
            default:                     return "Unknown";
        }
    }

    const char* RHIShaderCompiler::StageToString(RHIShaderStage stage) {
        switch (stage) {
            case RHIShaderStage::Vertex:       return "Vertex";
            case RHIShaderStage::Fragment:     return "Fragment";
            case RHIShaderStage::Compute:      return "Compute";
            case RHIShaderStage::Geometry:     return "Geometry";
            case RHIShaderStage::Hull:         return "Hull";
            case RHIShaderStage::Domain:       return "Domain";
            case RHIShaderStage::Task:         return "Task";
            case RHIShaderStage::Mesh:         return "Mesh";
            case RHIShaderStage::RayGen:       return "RayGen";
            case RHIShaderStage::Miss:         return "Miss";
            case RHIShaderStage::ClosestHit:   return "ClosestHit";
            case RHIShaderStage::AnyHit:       return "AnyHit";
            case RHIShaderStage::Intersection: return "Intersection";
            case RHIShaderStage::Callable:     return "Callable";
            default:                           return "Unknown";
        }
    }

    // =========================================================================
    // Shader Reflection & Pipeline Layout Implementation
    // =========================================================================

    nri::PipelineLayoutDesc RHIAutoPipelineLayout::GetDesc() const {
        NRIDescriptorSets.clear();
        NRIDescriptorSets.reserve(DescriptorSets.size());
        for (const auto& setStorage : DescriptorSets) {
            nri::DescriptorSetDesc setDesc = {};
            setDesc.registerSpace = setStorage.RegisterSpace;
            setDesc.ranges = setStorage.Ranges.data();
            setDesc.rangeNum = static_cast<uint32_t>(setStorage.Ranges.size());
            setDesc.flags = nri::DescriptorSetBits::NONE;
            NRIDescriptorSets.push_back(setDesc);
        }

        nri::PipelineLayoutDesc desc = {};
        desc.rootRegisterSpace = RootRegisterSpace;
        desc.rootConstants = RootConstants.empty() ? nullptr : RootConstants.data();
        desc.rootConstantNum = static_cast<uint32_t>(RootConstants.size());
        desc.rootDescriptors = RootDescriptors.empty() ? nullptr : RootDescriptors.data();
        desc.rootDescriptorNum = static_cast<uint32_t>(RootDescriptors.size());
        desc.rootSamplers = RootSamplers.empty() ? nullptr : RootSamplers.data();
        desc.rootSamplerNum = static_cast<uint32_t>(RootSamplers.size());
        desc.descriptorSets = NRIDescriptorSets.empty() ? nullptr : NRIDescriptorSets.data();
        desc.descriptorSetNum = static_cast<uint32_t>(NRIDescriptorSets.size());
        desc.shaderStages = ShaderStages;
        desc.flags = Flags;
        return desc;
    }

    const RHIShaderResourceBinding* RHIShaderReflection::FindResource(const std::string& name) const {
        for (const auto& res : Resources) {
            if (res.Name == name) return &res;
        }
        return nullptr;
    }

    const RHIShaderConstantBuffer* RHIShaderReflection::FindConstantBuffer(const std::string& name) const {
        for (const auto& cb : ConstantBuffers) {
            if (cb.Name == name) return &cb;
        }
        return nullptr;
    }

    RHIAutoPipelineLayout RHIShaderReflection::BuildPipelineLayoutDesc(uint32_t rootRegisterSpace) const {
        RHIAutoPipelineLayout layout;
        // NRI 190's ALL is zero and is only a lazy barrier/visibility default.
        // Pipeline layouts must contain the concrete stages of their shaders,
        // including stages that expose no reflected resources.
        layout.ShaderStages = RHIShaderCompiler::StageToNRI(Stage) | AdditionalStages;

        auto isPushConstantName = [](const std::string& name) {
            std::string lower = name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return (lower.find("pushconstant") != std::string::npos || lower.find("rootconstant") != std::string::npos ||
                    lower.find("push_constant") != std::string::npos || lower.find("root_constant") != std::string::npos);
        };

        std::map<uint32_t, std::vector<nri::DescriptorRangeDesc>> setMap;
        uint32_t maxSpace = 0;

        for (const auto& res : Resources) {
            if (res.Space > maxSpace) {
                maxSpace = res.Space;
            }

            // Check if this resource is a Root/Push Constant
            if (res.Type == RHIResourceType::ConstantBuffer && isPushConstantName(res.Name)) {
                const auto* cb = FindConstantBuffer(res.Name);
                uint32_t size = cb ? cb->Size : 128;
                if (size == 0) size = 128;
                size = (size + 3) & ~3; // multiple of 4

                bool found = false;
                for (auto& existingRc : layout.RootConstants) {
                    if (existingRc.registerIndex == res.BindPoint) {
                        existingRc.shaderStages |= RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                        existingRc.size = std::max(existingRc.size, size);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    nri::RootConstantDesc rc = {};
                    rc.registerIndex = res.BindPoint;
                    rc.size = size;
                    rc.shaderStages = RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                    layout.RootConstants.push_back(rc);
                }
                continue;
            }

            // Map resource type to NRI DescriptorType
            nri::DescriptorType nriType = nri::DescriptorType::CONSTANT_BUFFER;
            switch (res.Type) {
                case RHIResourceType::ConstantBuffer:
                    nriType = nri::DescriptorType::CONSTANT_BUFFER;
                    break;
                case RHIResourceType::Texture:
                    nriType = nri::DescriptorType::TEXTURE;
                    break;
                case RHIResourceType::Sampler:
                    nriType = nri::DescriptorType::SAMPLER;
                    break;
                case RHIResourceType::StorageTexture:
                    nriType = nri::DescriptorType::STORAGE_TEXTURE;
                    break;
                case RHIResourceType::StructuredBuffer:
                    nriType = nri::DescriptorType::STRUCTURED_BUFFER;
                    break;
                case RHIResourceType::StorageBuffer:
                    nriType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
                    break;
                case RHIResourceType::AccelerationStructure:
                    nriType = nri::DescriptorType::ACCELERATION_STRUCTURE;
                    break;
                default:
                    nriType = nri::DescriptorType::CONSTANT_BUFFER;
                    break;
            }

            auto& ranges = setMap[res.Space];
            bool mergedRange = false;
            for (auto& existingRange : ranges) {
                if (existingRange.baseRegisterIndex == res.BindPoint && existingRange.descriptorType == nriType) {
                    existingRange.shaderStages |= RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                    existingRange.descriptorNum = std::max(existingRange.descriptorNum, res.BindCount);
                    mergedRange = true;
                    break;
                }
            }

            if (!mergedRange) {
                nri::DescriptorRangeDesc range = {};
                range.baseRegisterIndex = res.BindPoint;
                range.descriptorNum = res.BindCount;
                range.descriptorType = nriType;
                range.shaderStages = RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                range.flags = nri::DescriptorRangeBits::NONE;
                ranges.push_back(range);
            }
        }

        // NRI requires rootRegisterSpace to avoid collisions with descriptor set spaces
        if (rootRegisterSpace == 0 && !layout.RootConstants.empty() && setMap.find(0) != setMap.end()) {
            layout.RootRegisterSpace = maxSpace + 1;
        } else {
            layout.RootRegisterSpace = rootRegisterSpace;
        }

        for (auto& [space, ranges] : setMap) {
            RHIAutoPipelineLayout::DescriptorSetStorage setStorage;
            setStorage.RegisterSpace = space;
            setStorage.Ranges = std::move(ranges);
            layout.DescriptorSets.push_back(std::move(setStorage));
        }

        return layout;
    }

    RHIShaderReflection RHIShaderReflection::Merge(const std::vector<RHIShaderReflection>& reflections) {
        RHIShaderReflection merged;
        if (reflections.empty()) return merged;

        merged.Format = reflections.front().Format;
        merged.Stage = reflections.front().Stage;
        merged.EntryPoint = reflections.front().EntryPoint;

        for (const auto& refl : reflections) {
            merged.AdditionalStages |= RHIShaderCompiler::StageToNRI(refl.Stage) | refl.AdditionalStages;
            // Merge Resources
            for (const auto& res : refl.Resources) {
                bool found = false;
                for (auto& existing : merged.Resources) {
                    if (existing.Name == res.Name && existing.Space == res.Space && existing.BindPoint == res.BindPoint) {
                        existing.AdditionalStages |= RHIShaderCompiler::StageToNRI(res.Stage) | res.AdditionalStages;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    merged.Resources.push_back(res);
                }
            }

            // Merge Constant Buffers
            for (const auto& cb : refl.ConstantBuffers) {
                bool found = false;
                for (auto& existingCb : merged.ConstantBuffers) {
                    if (existingCb.Name == cb.Name) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    merged.ConstantBuffers.push_back(cb);
                }
            }

            // Merge Vertex Inputs (from Vertex Shader)
            if (refl.Stage == RHIShaderStage::Vertex && !refl.VertexInputs.empty()) {
                merged.VertexInputs = refl.VertexInputs;
            }

            // Thread group dimensions for graphics stages are stage-specific.
            if (refl.Stage == RHIShaderStage::Compute) {
                merged.ThreadGroupSizeX = refl.ThreadGroupSizeX;
                merged.ThreadGroupSizeY = refl.ThreadGroupSizeY;
                merged.ThreadGroupSizeZ = refl.ThreadGroupSizeZ;
            }
        }

        return merged;
    }

    RHIShaderReflection RHIShaderCompiler::ReflectWithUtils(
        void* dxcUtils,
        const void* reflectionData,
        size_t reflectionSize,
        RHIShaderStage stage,
        RHIShaderFormat format,
        const std::string& entryPoint) const
    {
        RHIShaderReflection reflection;
        reflection.Stage = stage;
        reflection.Format = format;
        reflection.EntryPoint = entryPoint;

        auto* pUtils = static_cast<IDxcUtils*>(dxcUtils);
        if (!pUtils || !reflectionData || reflectionSize == 0) return reflection;

        DxcBuffer buffer = {};
        buffer.Ptr = reflectionData;
        buffer.Size = reflectionSize;
        buffer.Encoding = 0;

        static const GUID IID_ID3D12ShaderReflection_Val = {
            0x5A58797D, 0xA72C, 0x478D, { 0x8B, 0xA2, 0xEF, 0xC6, 0xB0, 0xEF, 0xE8, 0x8E }
        };

        ID3D12ShaderReflection* pShaderReflection = nullptr;
        HRESULT hr = pUtils->CreateReflection(&buffer, IID_ID3D12ShaderReflection_Val, reinterpret_cast<void**>(&pShaderReflection));
        if (FAILED(hr) || !pShaderReflection) {
            KITE_CORE_WARN("RHIShaderCompiler::Reflect: CreateReflection failed with HRESULT 0x{0:x}", static_cast<uint32_t>(hr));
            return reflection;
        }

        D3D12_SHADER_DESC shaderDesc = {};
        if (SUCCEEDED(pShaderReflection->GetDesc(&shaderDesc))) {
            // 1. Thread group size (for compute, amplification and mesh shaders)
            pShaderReflection->GetThreadGroupSize(
                &reflection.ThreadGroupSizeX,
                &reflection.ThreadGroupSizeY,
                &reflection.ThreadGroupSizeZ
            );

            // 2. Bound resources (SRV, UAV, CBV, Sampler)
            for (UINT i = 0; i < shaderDesc.BoundResources; ++i) {
                D3D12_SHADER_INPUT_BIND_DESC bindDesc = {};
                if (FAILED(pShaderReflection->GetResourceBindingDesc(i, &bindDesc))) continue;

                RHIShaderResourceBinding binding;
                binding.Name = bindDesc.Name ? bindDesc.Name : "";
                binding.BindPoint = bindDesc.BindPoint;
                binding.BindCount = bindDesc.BindCount;
                binding.Space = bindDesc.Space;
                binding.Stage = stage;
                if (bindDesc.Type == D3D_SIT_TEXTURE) {
                    if (bindDesc.Dimension == D3D_SRV_DIMENSION_TEXTURE2D) {
                        binding.TextureDimension = kRHITextureDimension2D;
                    } else if (bindDesc.Dimension == D3D_SRV_DIMENSION_TEXTURE2DARRAY) {
                        binding.TextureDimension = kRHITextureDimension2DArray;
                    } else {
                        binding.TextureDimension = 0xffffffffu;
                    }
                }

                switch (bindDesc.Type) {
                    case D3D_SIT_CBUFFER:
                    case D3D_SIT_TBUFFER:
                        binding.Type = RHIResourceType::ConstantBuffer;
                        break;
                    case D3D_SIT_TEXTURE:
                        binding.Type = RHIResourceType::Texture;
                        break;
                    case D3D_SIT_SAMPLER:
                        binding.Type = RHIResourceType::Sampler;
                        break;
                    case D3D_SIT_UAV_RWTYPED:
                        binding.Type = RHIResourceType::StorageTexture;
                        break;
                    case D3D_SIT_STRUCTURED:
                    case D3D_SIT_BYTEADDRESS:
                        binding.Type = RHIResourceType::StructuredBuffer;
                        break;
                    case D3D_SIT_UAV_RWSTRUCTURED:
                    case D3D_SIT_UAV_RWBYTEADDRESS:
                    case D3D_SIT_UAV_APPEND_STRUCTURED:
                    case D3D_SIT_UAV_CONSUME_STRUCTURED:
                    case D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER:
                        binding.Type = RHIResourceType::StorageBuffer;
                        break;
                    case D3D_SIT_RTACCELERATIONSTRUCTURE:
                        binding.Type = RHIResourceType::AccelerationStructure;
                        break;
                    default:
                        binding.Type = RHIResourceType::Unknown;
                        break;
                }

                reflection.Resources.push_back(std::move(binding));
            }

            // 3. Constant buffers and their variables
            for (UINT i = 0; i < shaderDesc.ConstantBuffers; ++i) {
                ID3D12ShaderReflectionConstantBuffer* pCb = pShaderReflection->GetConstantBufferByIndex(i);
                if (!pCb) continue;

                D3D12_SHADER_BUFFER_DESC cbDesc = {};
                if (FAILED(pCb->GetDesc(&cbDesc))) continue;
                if (cbDesc.Type != D3D_CT_CBUFFER && cbDesc.Type != D3D_CT_TBUFFER) continue;

                RHIShaderConstantBuffer cb;
                cb.Name = cbDesc.Name ? cbDesc.Name : "";
                cb.Size = cbDesc.Size;

                // Match with bound resources to extract bind point & space
                for (const auto& res : reflection.Resources) {
                    if (res.Type == RHIResourceType::ConstantBuffer && res.Name == cb.Name) {
                        cb.BindPoint = res.BindPoint;
                        cb.Space = res.Space;
                        break;
                    }
                }

                for (UINT v = 0; v < cbDesc.Variables; ++v) {
                    ID3D12ShaderReflectionVariable* pVar = pCb->GetVariableByIndex(v);
                    if (!pVar) continue;

                    D3D12_SHADER_VARIABLE_DESC varDesc = {};
                    if (FAILED(pVar->GetDesc(&varDesc))) continue;

                    RHIShaderVariable var;
                    var.Name = varDesc.Name ? varDesc.Name : "";
                    var.Offset = varDesc.StartOffset;
                    var.Size = varDesc.Size;
                    D3D12_SHADER_TYPE_DESC type{};
                    if (auto* reflectedType = pVar->GetType(); reflectedType && SUCCEEDED(reflectedType->GetDesc(&type))) {
                        switch (type.Type) {
                            case D3D_SVT_FLOAT: var.ScalarType = RHIShaderScalarType::Float; break;
                            case D3D_SVT_INT: var.ScalarType = RHIShaderScalarType::Int; break;
                            case D3D_SVT_UINT: var.ScalarType = RHIShaderScalarType::UInt; break;
                            case D3D_SVT_BOOL: var.ScalarType = RHIShaderScalarType::Bool; break;
                            default: break;
                        }
                        var.Rows = type.Rows;
                        var.Columns = type.Columns;
                        var.Elements = type.Elements;
                        var.RowMajor = type.Class == D3D_SVC_MATRIX_ROWS;
                        if (type.Class == D3D_SVC_STRUCT) var.ScalarType = RHIShaderScalarType::Unknown;
                    }
                    cb.Variables.push_back(std::move(var));
                }

                reflection.ConstantBuffers.push_back(std::move(cb));
            }

            // 4. Vertex inputs (Input Parameters)
            for (UINT i = 0; i < shaderDesc.InputParameters; ++i) {
                D3D12_SIGNATURE_PARAMETER_DESC paramDesc = {};
                if (FAILED(pShaderReflection->GetInputParameterDesc(i, &paramDesc))) continue;
                if (paramDesc.SystemValueType != D3D_NAME_UNDEFINED ||
                    (paramDesc.SemanticName &&
                     (paramDesc.SemanticName[0] == 'S' || paramDesc.SemanticName[0] == 's') &&
                     (paramDesc.SemanticName[1] == 'V' || paramDesc.SemanticName[1] == 'v') &&
                     paramDesc.SemanticName[2] == '_')) {
                    continue;
                }

                RHIVertexAttribute attr;
                attr.SemanticName = paramDesc.SemanticName ? paramDesc.SemanticName : "";
                attr.SemanticIndex = paramDesc.SemanticIndex;
                attr.Register = paramDesc.Register;

                uint32_t count = 0;
                BYTE mask = paramDesc.Mask;
                while (mask > 0) {
                    if (mask & 1) count++;
                    mask >>= 1;
                }
                attr.ComponentCount = count > 0 ? count : 4;

                reflection.VertexInputs.push_back(std::move(attr));
            }
        }

        pShaderReflection->Release();
        return reflection;
    }

    RHIShaderReflection RHIShaderCompiler::Reflect(
        const void* reflectionData,
        size_t reflectionSize,
        RHIShaderStage stage,
        RHIShaderFormat format,
        const std::string& entryPoint)
    {
        if (!IsInitialized() && !Init()) {
            RHIShaderReflection reflection;
            reflection.Stage = stage;
            reflection.Format = format;
            reflection.EntryPoint = entryPoint;
            return reflection;
        }
        if (!reflectionData || reflectionSize == 0) {
            RHIShaderReflection reflection;
            reflection.Stage = stage;
            reflection.Format = format;
            reflection.EntryPoint = entryPoint;
            return reflection;
        }
        ScopedDxcWorker workerScope(*this);
        DxcWorkerContext worker{};
        if (!workerScope.Acquire(worker) || !worker.Utils) {
            RHIShaderReflection reflection;
            reflection.Stage = stage;
            reflection.Format = format;
            reflection.EntryPoint = entryPoint;
            return reflection;
        }
        return ReflectWithUtils(worker.Utils, reflectionData, reflectionSize, stage, format, entryPoint);
    }

    RHIShaderReflection RHIShaderCompiler::Reflect(const RHIShaderBytecode& bytecode) {
        if (!bytecode.IsValid()) return RHIShaderReflection{};
        return Reflect(bytecode.GetData(), bytecode.GetSize(), bytecode.Stage, bytecode.Format, bytecode.EntryPoint);
    }

    RHIShaderReflection RHIShaderCompiler::ReflectFromSourceWithWorker(const DxcWorkerContext& worker, const RHIShaderCompileDesc& desc) const {
        auto* pCompiler = static_cast<IDxcCompiler3*>(worker.Compiler);
        Microsoft::WRL::ComPtr<VfsDxcIncludeHandler> vfsIncludeHandler(
            new VfsDxcIncludeHandler(static_cast<IDxcUtils*>(worker.Utils),
                                     static_cast<IDxcIncludeHandler*>(worker.IncludeHandler),
                                     desc.SourcePath,
                                     desc.IncludeDirs));
        auto* pIncludeHandler = vfsIncludeHandler.Get();
        if (!pCompiler) return RHIShaderReflection{};

        DxcBuffer sourceBuffer = {};
        sourceBuffer.Ptr = desc.Source.data();
        sourceBuffer.Size = desc.Source.size();
        sourceBuffer.Encoding = DXC_CP_UTF8;

        std::vector<std::wstring> wargs;
        wargs.push_back(L"-E");
        wargs.push_back(ToWide(desc.EntryPoint));
        wargs.push_back(L"-T");
        wargs.push_back(ToWide(GetProfileTarget(desc.Stage, desc.ShaderModel)));
        if (!desc.HLSLVersion.empty()) {
            wargs.push_back(L"-HV");
            wargs.push_back(ToWide(desc.HLSLVersion));
        }
        wargs.push_back(L"-O0");
        wargs.push_back(L"-Zpc");
        wargs.push_back(L"-D");
        wargs.push_back(L"__directx__=1");
        wargs.push_back(L"-D");
        wargs.push_back(L"_DX12=1");

        for (const auto& macro : desc.Macros) {
            std::wstring def = ToWide(macro.Name);
            if (!macro.Definition.empty()) {
                def += L"=" + ToWide(macro.Definition);
            }
            wargs.push_back(L"-D");
            wargs.push_back(def);
        }
        for (const auto& incDir : desc.IncludeDirs) {
            wargs.push_back(L"-I");
            wargs.push_back(ToWide(incDir));
        }
        if (!desc.SourcePath.empty()) {
            auto p = PathFromUtf8(desc.SourcePath);
            if (p.has_parent_path()) {
                wargs.push_back(L"-I");
                wargs.push_back(ToWide(PathToUtf8(p.parent_path())));
            }
        }

        std::vector<LPCWSTR> pszArgs;
        pszArgs.reserve(wargs.size());
        for (const auto& w : wargs) {
            pszArgs.push_back(w.c_str());
        }

        IDxcResult* pCompileResult = nullptr;
        HRESULT hr = pCompiler->Compile(
            &sourceBuffer,
            pszArgs.data(),
            static_cast<UINT32>(pszArgs.size()),
            pIncludeHandler,
            IID_PPV_ARGS(&pCompileResult)
        );

        RHIShaderReflection reflection;
        reflection.Stage = desc.Stage;
        reflection.Format = desc.Format;
        reflection.EntryPoint = desc.EntryPoint;

        if (SUCCEEDED(hr) && pCompileResult) {
            IDxcBlob* pReflBlob = nullptr;
            if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_REFLECTION, IID_PPV_ARGS(&pReflBlob), nullptr)) && pReflBlob) {
                reflection = ReflectWithUtils(worker.Utils, pReflBlob->GetBufferPointer(), pReflBlob->GetBufferSize(), desc.Stage, desc.Format, desc.EntryPoint);
                pReflBlob->Release();
            } else {
                IDxcBlob* pObjBlob = nullptr;
                if (SUCCEEDED(pCompileResult->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&pObjBlob), nullptr)) && pObjBlob) {
                    reflection = ReflectWithUtils(worker.Utils, pObjBlob->GetBufferPointer(), pObjBlob->GetBufferSize(), desc.Stage, desc.Format, desc.EntryPoint);
                    pObjBlob->Release();
                }
            }
            pCompileResult->Release();
        }

        return reflection;
    }

    RHIShaderReflection RHIShaderCompiler::ReflectFromSource(const RHIShaderCompileDesc& desc) {
        if (!IsInitialized() && !Init()) return RHIShaderReflection{};
        ScopedDxcWorker workerScope(*this);
        DxcWorkerContext worker{};
        if (!workerScope.Acquire(worker) || !worker.Compiler || !worker.Utils) {
            return RHIShaderReflection{};
        }
        return ReflectFromSourceWithWorker(worker, desc);
    }

}

