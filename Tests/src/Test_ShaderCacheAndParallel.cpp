#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const char* message) {
        if (!cond) {
            std::cerr << "[FAIL] " << message << "\n";
        }
        return cond;
    }

    bool WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return out.good();
    }

    struct TempDirGuard {
        std::filesystem::path Root;
        explicit TempDirGuard(std::string_view prefix) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(stamp));
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root, ec);
        }
        ~TempDirGuard() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    Kite::RHI::RHIShaderCompileDesc MakeTestComputeDesc(
        const std::filesystem::path& shaderPath,
        const std::filesystem::path& includeDir,
        const std::string& source,
        Kite::RHI::RHIShaderFormat format,
        std::vector<Kite::RHI::RHIShaderMacro> macros = {}) {
        Kite::RHI::RHIShaderCompileDesc desc{};
        desc.Source = source;
        desc.SourcePath = Kite::PathToUtf8(shaderPath);
        desc.IncludeDirs = { Kite::PathToUtf8(includeDir) };
        desc.EntryPoint = "CSMain";
        desc.Stage = Kite::RHI::RHIShaderStage::Compute;
        desc.Format = format;
        desc.ShaderModel = "6_0";
        desc.HLSLVersion = "2021";
        desc.Optimization = true;
        desc.Macros = std::move(macros);
        return desc;
    }

    bool TestDiskCacheHitAndParity(const std::filesystem::path& tempRoot) {
        bool ok = true;
        const std::filesystem::path incDir = tempRoot / "shaders";
        const std::filesystem::path cacheDir = tempRoot / "cache";
        const std::filesystem::path headerPath = incDir / "CacheTestCommon.hlsli";
        const std::filesystem::path shaderPath = incDir / "CacheTestKernel.hlsl";

        ok &= Check(WriteTextFile(headerPath,
            "cbuffer TestConstants : register(b0, space0) {\n"
            "    float4 u_ScaleOffset;\n"
            "    uint u_Variant;\n"
            "    uint3 u_Pad;\n"
            "};\n"
            "float4 ApplyScale(float4 v) { return v * u_ScaleOffset + float4(0.25f, 0.25f, 0.25f, 1.0f); }\n"),
            "Write test include header");

        const std::string hlslSource =
            "#include \"CacheTestCommon.hlsli\"\n"
            "Texture2D<float4> g_InputTex : register(t0, space0);\n"
            "SamplerState g_LinearSampler : register(s0, space0);\n"
            "RWTexture2D<float4> g_OutputTex : register(u0, space0);\n"
            "[numthreads(8, 8, 1)]\n"
            "void CSMain(uint3 tid : SV_DispatchThreadID) {\n"
            "    float4 s = g_InputTex.SampleLevel(g_LinearSampler, (float2(tid.xy) + 0.5f) / 64.0f, 0.0f);\n"
            "#ifdef KITE_TEST_VARIANT\n"
            "    s.rgb += float(KITE_TEST_VARIANT) * 0.01f;\n"
            "#endif\n"
            "    g_OutputTex[tid.xy] = ApplyScale(s);\n"
            "}\n";
        ok &= Check(WriteTextFile(shaderPath, hlslSource), "Write test HLSL shader");

        auto& compiler = Kite::RHI::RHIShaderCompiler::Get();
        compiler.SetDiskCacheEnabled(true);
        compiler.SetDiskCacheDirectory(cacheDir);

        for (auto fmt : { Kite::RHI::RHIShaderFormat::DXIL, Kite::RHI::RHIShaderFormat::SPIRV }) {
            compiler.ResetStats();
            const auto desc = MakeTestComputeDesc(shaderPath, incDir, hlslSource, fmt, { { "KITE_TEST_VARIANT", "1" } });

            const auto cold = compiler.Compile(desc);
            ok &= Check(cold.Success && cold.Bytecode.IsValid(), "Cold compile must succeed");
            ok &= Check(!cold.IsCacheHit, "Cold compile must report IsCacheHit=false");
            ok &= Check(compiler.GetDXCCompileCount() == 1, "Cold compile must invoke DXC once");
            ok &= Check(compiler.GetDiskCacheHitCount() == 0, "Cold compile must have 0 disk cache hits");
            ok &= Check(!cold.Reflection.Resources.empty(), "Cold reflection must retain bound resources");
            ok &= Check(!cold.Reflection.ConstantBuffers.empty(), "Cold reflection must retain constant buffer");

            const auto warm = compiler.Compile(desc);
            ok &= Check(warm.Success && warm.Bytecode.IsValid(), "Warm disk cache compile must succeed");
            ok &= Check(warm.IsCacheHit, "Warm compile must report IsCacheHit=true");
            ok &= Check(compiler.GetDXCCompileCount() == 1, "Warm cache hit must not invoke DXC again");
            ok &= Check(compiler.GetDiskCacheHitCount() == 1, "Warm cache hit must increment disk cache hits");
            ok &= Check(warm.Bytecode.Data == cold.Bytecode.Data, "Cached bytecode bytes must match cold compile");
            ok &= Check(warm.Reflection == cold.Reflection, "Cached reflection must match cold reflection");
        }

        // Modifying transitive #include header must invalidate cache key automatically.
        compiler.ResetStats();
        ok &= Check(WriteTextFile(headerPath,
            "cbuffer TestConstants : register(b0, space0) {\n"
            "    float4 u_ScaleOffset;\n"
            "    uint u_Variant;\n"
            "    uint3 u_Pad;\n"
            "};\n"
            "float4 ApplyScale(float4 v) { return v * u_ScaleOffset + float4(0.50f, 0.25f, 0.25f, 1.0f); }\n"),
            "Modify included header to trigger invalidation");
        const auto descAfterEdit = MakeTestComputeDesc(shaderPath, incDir, hlslSource, Kite::RHI::RHIShaderFormat::DXIL, { { "KITE_TEST_VARIANT", "1" } });
        const auto recompiled = compiler.Compile(descAfterEdit);
        ok &= Check(recompiled.Success && !recompiled.IsCacheHit, "Modified #include must miss disk cache");
        ok &= Check(compiler.GetDXCCompileCount() == 1, "Modified #include must recompile via DXC once");

        // Corrupt cached .kiteshader recovery.
        const auto warmBeforeCorrupt = compiler.Compile(descAfterEdit);
        ok &= Check(warmBeforeCorrupt.IsCacheHit && !warmBeforeCorrupt.CachedPath.empty(), "Recompiled shader must hit cache");
        {
            std::ofstream corruptOut(warmBeforeCorrupt.CachedPath, std::ios::binary | std::ios::trunc);
            const char junk[] = "CORRUPT_KTDC";
            corruptOut.write(junk, sizeof(junk));
        }
        compiler.ResetStats();
        const auto recovered = compiler.Compile(descAfterEdit);
        ok &= Check(recovered.Success && !recovered.IsCacheHit, "Corrupt .kiteshader must recover cleanly via DXC");
        ok &= Check(compiler.GetDXCCompileCount() == 1, "Corrupt recovery must invoke DXC once");
        const auto warmAfterRecover = compiler.Compile(descAfterEdit);
        ok &= Check(warmAfterRecover.Success && warmAfterRecover.IsCacheHit, "Recovered cache file must serve subsequent hits");

        // Verify StrictPackageMode and !AllowDXCFallback never touch local disk cache.
        compiler.ResetStats();
        compiler.SetAllowDXCFallback(false);
        const auto noFallbackRes = compiler.Compile(descAfterEdit);
        ok &= Check(!noFallbackRes.Success, "!AllowDXCFallback must ignore local disk cache");
        ok &= Check(compiler.GetDiskCacheHitCount() == 0, "!AllowDXCFallback must record 0 disk hits");
        compiler.SetAllowDXCFallback(true);

        Kite::FileSystem::SetStrictPackageMode(true);
        const auto strictRes = compiler.Compile(descAfterEdit);
        Kite::FileSystem::SetStrictPackageMode(false);
        ok &= Check(!strictRes.Success, "StrictPackageMode without mounted package must ignore local disk cache");
        ok &= Check(compiler.GetDiskCacheHitCount() == 0, "StrictPackageMode must record 0 disk hits");

        return ok;
    }

    bool TestParallelDxcCompilation(const std::filesystem::path& tempRoot) {
        bool ok = true;
        const std::filesystem::path incDir = tempRoot / "parallel_shaders";
        const std::filesystem::path cacheDir = tempRoot / "parallel_cache";
        const std::filesystem::path shaderPath = incDir / "ParallelKernel.hlsl";
        const std::filesystem::path headerPath = incDir / "ParallelCommon.hlsli";

        ok &= Check(WriteTextFile(headerPath,
            "cbuffer ParallelCB : register(b0, space0) {\n"
            "    float4 u_Param;\n"
            "};\n"
            "float4 ComputeTint(float x) { return float4(x, u_Param.y, u_Param.z, 1.0f); }\n"),
            "Write parallel include header");

        const std::string hlslSource =
            "#include \"ParallelCommon.hlsli\"\n"
            "RWStructuredBuffer<float4> g_Out : register(u0, space0);\n"
            "[numthreads(64, 1, 1)]\n"
            "void CSMain(uint3 tid : SV_DispatchThreadID) {\n"
            "    float acc = float(KITE_TEST_VARIANT) * 0.1f;\n"
            "    [loop] for (uint i = 0; i < 8; ++i) { acc += sin(acc + float(i + tid.x) * 0.01f); }\n"
            "    g_Out[tid.x] = ComputeTint(acc);\n"
            "}\n";
        ok &= Check(WriteTextFile(shaderPath, hlslSource), "Write parallel kernel shader");

        auto& compiler = Kite::RHI::RHIShaderCompiler::Get();
        compiler.Shutdown();
        compiler.SetDiskCacheEnabled(true);
        compiler.SetDiskCacheDirectory(cacheDir);
        compiler.ResetStats();

        Kite::JobSystem::Init(8);
        struct JobGuard {
            ~JobGuard() {
                if (Kite::JobSystem::IsInitialized()) {
                    Kite::JobSystem::Shutdown();
                }
            }
        } jobGuard;

        constexpr uint32_t kVariants = 16;
        std::vector<Kite::RHI::RHIShaderCompileDesc> descs;
        descs.reserve(kVariants);
        for (uint32_t i = 0; i < kVariants; ++i) {
            const auto fmt = (i % 4 == 3)
                ? Kite::RHI::RHIShaderFormat::SPIRV
                : Kite::RHI::RHIShaderFormat::DXIL;
            descs.push_back(MakeTestComputeDesc(shaderPath, incDir, hlslSource, fmt, { { "KITE_TEST_VARIANT", std::to_string(i + 1) } }));
        }

        std::vector<Kite::RHI::RHIShaderCompileResult> coldResults(kVariants);
        {
            std::vector<Kite::JobHandle> jobs;
            jobs.reserve(kVariants);
            for (uint32_t i = 0; i < kVariants; ++i) {
                jobs.push_back(Kite::JobSystem::Dispatch([&, i]() {
                    coldResults[i] = compiler.Compile(descs[i]);
                }));
            }
            for (auto& job : jobs) {
                job.Wait();
            }
        }

        for (uint32_t i = 0; i < kVariants; ++i) {
            ok &= Check(coldResults[i].Success && coldResults[i].Bytecode.IsValid(), "Parallel cold compile must succeed");
            ok &= Check(!coldResults[i].Reflection.Resources.empty(), "Parallel compile must produce reflection");
        }
        ok &= Check(compiler.GetDXCCompileCount() == kVariants, "Parallel cold compile must run all 16 permutations via DXC");

        compiler.ResetStats();
        std::vector<Kite::RHI::RHIShaderCompileResult> warmResults(kVariants);
        {
            std::vector<Kite::JobHandle> jobs;
            jobs.reserve(kVariants);
            for (uint32_t i = 0; i < kVariants; ++i) {
                jobs.push_back(Kite::JobSystem::Dispatch([&, i]() {
                    warmResults[i] = compiler.Compile(descs[i]);
                }));
            }
            for (auto& job : jobs) {
                job.Wait();
            }
        }

        for (uint32_t i = 0; i < kVariants; ++i) {
            ok &= Check(warmResults[i].Success && warmResults[i].IsCacheHit, "Parallel warm pass must hit disk cache");
            ok &= Check(warmResults[i].Bytecode.Data == coldResults[i].Bytecode.Data, "Parallel warm bytecode must match cold compile");
            ok &= Check(warmResults[i].Reflection == coldResults[i].Reflection, "Parallel warm reflection must match cold compile");
        }
        ok &= Check(compiler.GetDXCCompileCount() == 0, "Parallel warm pass must invoke DXC 0 times");
        ok &= Check(compiler.GetDiskCacheHitCount() == kVariants, "Parallel warm pass must count all 16 disk cache hits");

        compiler.Shutdown();
        return ok;
    }

} // namespace

int main() {
    Kite::Log::Init();
    TempDirGuard temp("KiteShaderCacheTest");

    struct CompilerResetGuard {
        ~CompilerResetGuard() {
            Kite::FileSystem::SetStrictPackageMode(false);
            auto& compiler = Kite::RHI::RHIShaderCompiler::Get();
            compiler.SetAllowDXCFallback(true);
            compiler.SetCompileEventCallback({});
            compiler.SetDiskCacheDirectory({});
            compiler.Shutdown();
        }
    } resetGuard;

    bool ok = true;
    ok &= TestDiskCacheHitAndParity(temp.Root);
    ok &= TestParallelDxcCompilation(temp.Root);

    if (!ok) {
        std::cerr << "[FAIL] KiteShaderCacheAndParallelTests FAILED\n";
        return 1;
    }
    std::cout << "[PASS] KiteShaderCacheAndParallelTests passed (disk cache + invalidation + corrupt recovery + strict mode + 16-way parallel DXC)\n";
    return 0;
}
