#include <Kite/RHI/RHIShader.hpp>
#include <Kite/Profiler.hpp>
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
    RHIShaderCompileResult RHIShaderCompiler::Compile(const RHIShaderCompileDesc& desc) {
        KITE_PROFILE_SCOPE_CAT("RHI::ShaderCompile", "Render");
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

        const bool isRayTracingLibrary =
            desc.Stage == RHIShaderStage::RayGen ||
            desc.Stage == RHIShaderStage::Miss ||
            desc.Stage == RHIShaderStage::ClosestHit ||
            desc.Stage == RHIShaderStage::AnyHit ||
            desc.Stage == RHIShaderStage::Intersection ||
            desc.Stage == RHIShaderStage::Callable;

        // Entry point: -E <entryPoint> (omitted for lib_6_x shader libraries)
        if (!isRayTracingLibrary && !desc.EntryPoint.empty()) {
            wargs.push_back(L"-E");
            wargs.push_back(ToWide(desc.EntryPoint));
        }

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
            }
            if (isRayTracingLibrary) {
                wargs.push_back(L"-fspv-extension=SPV_KHR_ray_tracing");
            }
            wargs.push_back(L"-fspv-extension=SPV_EXT_descriptor_indexing");
            {
                unsigned smMajor = 6, smMinor = 0;
                if (sscanf_s(desc.ShaderModel.c_str(), "%u_%u", &smMajor, &smMinor) == 2) {
                    if (smMajor > 6 || (smMajor == 6 && smMinor >= 5)) {
                        wargs.push_back(L"-fspv-extension=SPV_KHR_ray_query");
                    }
                    if (smMajor > 6 || (smMajor == 6 && smMinor >= 6)) {
                        wargs.push_back(L"-fspv-extension=SPV_EXT_shader_image_int64");
                    }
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
            case RHIShaderStage::Callable: {
                const bool needsUpgradeTo63 = (sm == "6_0" || sm == "6_1" || sm == "6_2");
                return "lib_" + (needsUpgradeTo63 ? std::string("6_3") : sm);
            }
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

} // namespace Kite::RHI
