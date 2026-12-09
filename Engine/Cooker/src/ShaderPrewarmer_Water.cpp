#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <array>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace Kite {
namespace {

struct M48AuditStage {
    const char* EntryPoint = nullptr;
    RHI::RHIShaderStage Stage = RHI::RHIShaderStage::Compute;
    const char* ShaderModel = "6_0";
    std::vector<RHI::RHIShaderMacro> Macros{};
};

struct M48AuditGroup {
    const char* Filename = nullptr;
    std::vector<M48AuditStage> Stages{};
};

struct ScopedWaterAuditCompiler {
    bool DidInit = false;
    std::filesystem::path PreviousRoot;
    std::string PreviousPrewarmDir;
    bool PreviousAllowDXC = true;
    bool PreviousWritePrewarm = false;

    explicit ScopedWaterAuditCompiler(const std::filesystem::path& shaderDir) {
        auto& library = RHI::RHIShaderLibrary::Get();
        PreviousRoot = library.GetShaderRootDirectory();
        library.SetShaderRootDirectory(shaderDir);

        auto& compiler = RHI::RHIShaderCompiler::Get();
        PreviousAllowDXC = compiler.IsDXCFallbackAllowed();
        PreviousWritePrewarm = compiler.IsWritePrewarmOnCompile();
        PreviousPrewarmDir = compiler.GetPrewarmDirectory();

        compiler.SetAllowDXCFallback(true);
        compiler.SetWritePrewarmOnCompile(false);
        compiler.SetPrewarmDirectory("");
        if (!compiler.IsInitialized()) {
            DidInit = compiler.Init();
        }
    }

    ~ScopedWaterAuditCompiler() {
        auto& compiler = RHI::RHIShaderCompiler::Get();
        compiler.SetAllowDXCFallback(PreviousAllowDXC);
        compiler.SetWritePrewarmOnCompile(PreviousWritePrewarm);
        compiler.SetPrewarmDirectory(PreviousPrewarmDir);
        if (DidInit && compiler.IsInitialized()) {
            compiler.Shutdown();
        }
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(PreviousRoot);
    }
};

} // namespace

bool ShaderPrewarmer::AuditM48WaterShaders(const std::filesystem::path& shaderDirectory,
                                           std::vector<M37ShaderAuditIssue>& outIssues,
                                           const std::unordered_set<std::string>* prewarmedVirtualPaths) {
    outIssues.clear();
    if (shaderDirectory.empty() || !std::filesystem::is_directory(shaderDirectory)) {
        outIssues.push_back(M37ShaderAuditIssue{
            "Engine/Resources/Shaders",
            "",
            "missing_shader",
            "Shader directory for M48 Physical Water prewarm audit is missing: " + PathToUtf8(shaderDirectory),
            0u
        });
        return false;
    }

    const std::vector<M48AuditGroup> auditGroups = {
        {
            "WaterSurface.hlsl",
            {
                { "VSWaterMain", RHI::RHIShaderStage::Vertex, "6_0", {} },
                { "PSWaterMain", RHI::RHIShaderStage::Fragment, "6_0", {} },
                { "PSWaterVelocityReactive", RHI::RHIShaderStage::Fragment, "6_0", {} }
            }
        },
        {
            "WaterReflection.hlsl",
            {
                { "CSWaterReflect", RHI::RHIShaderStage::Compute, "6_0", {} }
            }
        },
        {
            "WaterReflectionRayQuery.hlsl",
            {
                { "CSTraceWaterRT", RHI::RHIShaderStage::Compute, "6_6", { { "KITE_BINDLESS_CUBE_CAPACITY", "64" } } }
            }
        },
        {
            "WaterFFTSpectrumCS.hlsl",
            {
                { "CSWaterFFT", RHI::RHIShaderStage::Compute, "6_0", {} }
            }
        },
        {
            "WaterShallowWaveCS.hlsl",
            {
                { "CSShallowWaveStep", RHI::RHIShaderStage::Compute, "6_0", {} }
            }
        },
        {
            "WaterCaustics.hlsl",
            {
                { "VSCausticsMain", RHI::RHIShaderStage::Vertex, "6_0", {} },
                { "PSCausticsMain", RHI::RHIShaderStage::Fragment, "6_0", {} }
            }
        },
        {
            "UnderwaterPost.hlsl",
            {
                { "VSUnderwaterMain", RHI::RHIShaderStage::Vertex, "6_0", {} },
                { "PSUnderwaterMain", RHI::RHIShaderStage::Fragment, "6_0", {} }
            }
        }
    };

    static std::mutex s_WaterAuditMutex;
    std::lock_guard<std::mutex> lock(s_WaterAuditMutex);
    ScopedWaterAuditCompiler scope(shaderDirectory);

    auto& compiler = RHI::RHIShaderCompiler::Get();
    if (!compiler.IsInitialized()) {
        outIssues.push_back(M37ShaderAuditIssue{
            "RHIShaderCompiler",
            "",
            "prewarm_compile_failed",
            "Failed to initialize DXC RHIShaderCompiler for M48 Water audit",
            0u
        });
        return false;
    }

    auto& library = RHI::RHIShaderLibrary::Get();
    constexpr std::array<RHI::RHIShaderFormat, 2> kFormats = {
        RHI::RHIShaderFormat::DXIL,
        RHI::RHIShaderFormat::SPIRV
    };

    for (const auto& group : auditGroups) {
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!library.LoadShader(group.Filename, loaded, &loadErr)) {
            outIssues.push_back(M37ShaderAuditIssue{
                group.Filename,
                "",
                "missing_shader",
                "Missing M48 Water shader '" + std::string(group.Filename) + "'" +
                    (loadErr.empty() ? std::string{} : (": " + loadErr)),
                0u
            });
            continue;
        }

        for (const auto& stage : group.Stages) {
            for (const RHI::RHIShaderFormat fmt : kFormats) {
                RHI::RHIShaderCompileDesc desc;
                desc.Source = loaded.Source;
                desc.SourcePath = group.Filename;
                desc.EntryPoint = stage.EntryPoint;
                desc.Stage = stage.Stage;
                desc.Format = fmt;
                desc.ShaderModel = stage.ShaderModel;
                desc.HLSLVersion = "2021";
                desc.Optimization = true;
                desc.EnableVulkanDXLayout = true;
                desc.Macros = stage.Macros;
                desc.IncludeDirs = loaded.IncludeDirs;

                const char* backendTag = (fmt == RHI::RHIShaderFormat::SPIRV) ? "vulkan" : "dx12";
                const RHI::RHIShaderCompileResult compRes = compiler.Compile(desc);
                if (!compRes.Success || !compRes.Bytecode.IsValid()) {
                    outIssues.push_back(M37ShaderAuditIssue{
                        group.Filename,
                        stage.EntryPoint,
                        "prewarm_compile_failed",
                        "Failed to compile M48 Water shader " + std::string(group.Filename) + ":" +
                            stage.EntryPoint + " (" + backendTag + " SM " + stage.ShaderModel + "): " +
                            compRes.ErrorMessage,
                        0u
                    });
                    continue;
                }

                if (fmt == RHI::RHIShaderFormat::DXIL) {
                    const uint32_t dwords = EstimateD3D12RootSignatureDwords(compRes.Reflection);
                    if (dwords > 64u) {
                        outIssues.push_back(M37ShaderAuditIssue{
                            group.Filename,
                            stage.EntryPoint,
                            "root_signature_overflow",
                            "M48 Water shader " + std::string(group.Filename) + ":" + stage.EntryPoint +
                                " exceeds 64-DWORD D3D12 root signature ceiling (" +
                                std::to_string(dwords) + " DWORDs)",
                            dwords
                        });
                    }
                }

                if (prewarmedVirtualPaths != nullptr) {
                    const SHA256Digest contentKey = compiler.ComputeContentKey(desc);
                    const std::string virtPath = "shaders/compiled/" + contentKey.ToHex() + ".kiteshader";
                    if (prewarmedVirtualPaths->find(virtPath) == prewarmedVirtualPaths->end()) {
                        outIssues.push_back(M37ShaderAuditIssue{
                            group.Filename,
                            stage.EntryPoint,
                            "prewarm_artifact_missing",
                            "M48 Water shader " + std::string(group.Filename) + ":" + stage.EntryPoint +
                                " (" + backendTag + ") missing prewarm artifact '" + virtPath + "'",
                            0u
                        });
                    }
                }
            }
        }
    }

    return outIssues.empty();
}

} // namespace Kite
