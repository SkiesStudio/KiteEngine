#include <Axle/ShaderPrewarmer.hpp>
#include <Axle/CustomShaderInterface.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/MaterialGraphProgram.hpp>
#include <Axle/Path.hpp>
#include <Axle/RHI/RHIPresentationContext.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIShaderCache.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <Axle/VFXGraph.hpp>
#include <Axle/VFXHlslGenerator.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <regex>
#include <sstream>
#include <unordered_set>

namespace Axle {

    namespace {

        std::string ToLowerAscii(std::string_view s) {
            std::string out(s);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string TrimAscii(std::string_view s) {
            size_t b = 0;
            while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
            size_t e = s.size();
            while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
            return std::string(s.substr(b, e - b));
        }

        bool IsCancelled(const ShaderPrewarmRequest& req) {
            return req.CancelFlag && req.CancelFlag->load();
        }

        bool ReadFileTextRaw(const std::filesystem::path& path, std::string& outText) {
            outText.clear();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) {
                return false;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open()) {
                return false;
            }
            std::ostringstream ss;
            ss << in.rdbuf();
            outText = ss.str();
            return in.good() || in.eof();
        }

        void ReplaceAllInPlace(std::string& text, std::string_view from, std::string_view to) {
            if (from.empty()) return;
            size_t pos = 0;
            while ((pos = text.find(from, pos)) != std::string::npos) {
                text.replace(pos, from.size(), to);
                pos += to.size();
            }
        }

        const char* FormatTag(RHI::RHIShaderFormat fmt) {
            switch (fmt) {
                case RHI::RHIShaderFormat::DXIL: return "dx12";
                case RHI::RHIShaderFormat::SPIRV: return "vulkan";
                case RHI::RHIShaderFormat::DXBC: return "dxbc";
                default: return "unknown";
            }
        }

        struct EngineShaderEntrySpec {
            const char* EntryPoint;
            RHI::RHIShaderStage Stage;
            std::vector<RHI::RHIShaderMacro> Macros{};
        };

        struct EngineShaderFileSpec {
            const char* Filename;
            std::vector<EngineShaderEntrySpec> Entries;
        };

        std::vector<EngineShaderFileSpec> BuildCanonicalEngineShaderSpecs() {
            using S = RHI::RHIShaderStage;
            const std::vector<RHI::RHIShaderMacro> fogNoShadow = { { "AXLE_FOG_SHADOWS_DISABLED", "1" } };

            return {
                { "ForwardPBR.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainSkinned", S::Vertex, { { "AXLE_SKINNED_VERTEX", "1" } } },
                    { "PSMain", S::Fragment },
                    { "PSReflectionMain", S::Fragment },
                    { "PSSSSMain", S::Fragment },
                    { "PSReflectionSSSMain", S::Fragment },
                    { "PSDDGICapture", S::Fragment }
                } },
                { "AtmosphericSkybox.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "SurfaceNormal.hlsl", {
                    { "PSMain", S::Fragment }
                } },
                { "Velocity.hlsl", {
                    { "VSBackground", S::Vertex },
                    { "PSBackground", S::Fragment },
                    { "VSMesh", S::Vertex },
                    { "VSMeshSkinned", S::Vertex, { { "AXLE_SKINNED_VERTEX", "1" } } },
                    { "VSMeshParticle", S::Vertex, { { "AXLE_PARTICLE_MESH_VERTEX", "1" } } },
                    { "PSMesh", S::Fragment },
                    { "PSReactive", S::Fragment }
                } },
                { "VFXParticleUber.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainRibbon", S::Vertex },
                    { "VSMainMesh", S::Vertex },
                    { "PSMain", S::Fragment },
                    { "PSReactive", S::Fragment },
                    { "PSNormal", S::Fragment }
                } },
                { "VFXGpuUberCS.hlsl", {
                    { "InitPoolCS", S::Compute },
                    { "PrepareTickCS", S::Compute },
                    { "UpdateAndCompactCS", S::Compute },
                    { "ReserveSpawnCS", S::Compute },
                    { "SpawnCS", S::Compute },
                    { "FinalizeIndirectCS", S::Compute }
                } },
                { "VFXViewPrepareCS.hlsl", {
                    { "ResetViewCountersCS", S::Compute },
                    { "ViewCullAndKeyCS", S::Compute },
                    { "BitonicSortLocalCS", S::Compute },
                    { "BitonicSortGlobalStepCS", S::Compute },
                    { "BitonicSortLocalMergeCS", S::Compute },
                    { "EmitSortedIndirectCS", S::Compute }
                } },
                { "DDGI.hlsl", {
                    { "CSSeedClear", S::Compute },
                    { "CSUpdateIrradiance", S::Compute },
                    { "CSUpdateDistanceMoments", S::Compute }
                } },
                { "GTAO.hlsl", {
                    { "CSMain", S::Compute },
                    { "CSUpsample", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "HiZ.hlsl", {
                    { "CSMain", S::Compute },
                    { "VisualizeVSMain", S::Vertex },
                    { "VisualizePSMain", S::Fragment }
                } },
                { "SSR.hlsl", {
                    { "CSMain", S::Compute },
                    { "DownsampleColorCS", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "SSS.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSBlurH", S::Fragment },
                    { "PSBlurVComposite", S::Fragment }
                } },
                { "VolumetricFog.hlsl", {
                    { "CSInjectMedia", S::Compute },
                    { "CSIntegrate", S::Compute },
                    { "CSReproject", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment },
                    { "CSInjectMedia", S::Compute, fogNoShadow },
                    { "CSIntegrate", S::Compute, fogNoShadow },
                    { "CSReproject", S::Compute, fogNoShadow },
                    { "VSMain", S::Vertex, fogNoShadow },
                    { "PSMain", S::Fragment, fogNoShadow }
                } },
                { "PlanarReflection.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment },
                    { "PSCopyMain", S::Fragment }
                } },
                { "CubemapCapture.hlsl", {
                    { "OrientFaceCS", S::Compute }
                } },
                { "CubemapPrefilter.hlsl", {
                    { "DownsampleCubeCS", S::Compute },
                    { "PrefilterCubeCS", S::Compute }
                } },
                { "ToneMapping.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "FXAA.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "Bloom.hlsl", {
                    { "CSMain", S::Compute },
                    { "VSMain", S::Vertex },
                    { "PSUpsample", S::Fragment },
                    { "PSApply", S::Fragment }
                } },
                { "AutoExposure.hlsl", {
                    { "CSClearHistogram", S::Compute },
                    { "CSBuildHistogram", S::Compute },
                    { "CSReduceExposure", S::Compute }
                } },
                { "TAA.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "ObjectID.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainSkinned", S::Vertex, { { "AXLE_SKINNED_VERTEX", "1" } } },
                    { "VSMainParticleMesh", S::Vertex, { { "AXLE_PARTICLE_MESH_VERTEX", "1" } } },
                    { "PSMain", S::Fragment }
                } },
                { "PhysicsWireframe.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "Canvas2D.hlsl", {
                    { "VSMain", S::Vertex },
                    { "PSMain", S::Fragment }
                } },
                { "CascadedShadowDepth.hlsl", {
                    { "VSMain", S::Vertex },
                    { "VSMainSkinned", S::Vertex, { { "AXLE_SKINNED_VERTEX", "1" } } },
                    { "VSMainParticleMesh", S::Vertex, { { "AXLE_PARTICLE_MESH_VERTEX", "1" } } },
                    { "PSMain", S::Fragment }
                } }
            };
        }

        struct CompilerPrewarmScopeGuard {
            RHI::RHIShaderCompiler& Compiler;
            bool PrevFallback;
            bool PrevWrite;
            std::string PrevPrewarmDir;

            explicit CompilerPrewarmScopeGuard(RHI::RHIShaderCompiler& compiler)
                : Compiler(compiler),
                  PrevFallback(compiler.IsDXCFallbackAllowed()),
                  PrevWrite(compiler.IsWritePrewarmOnCompile()),
                  PrevPrewarmDir(compiler.GetPrewarmDirectory()) {
                Compiler.SetWritePrewarmOnCompile(false);
                Compiler.SetAllowDXCFallback(true);
                Compiler.SetPrewarmDirectory("__axle_offline_cook_no_vfs_prewarm_hit__");
            }

            ~CompilerPrewarmScopeGuard() {
                Compiler.SetPrewarmDirectory(std::move(PrevPrewarmDir));
                Compiler.SetAllowDXCFallback(PrevFallback);
                Compiler.SetWritePrewarmOnCompile(PrevWrite);
            }
        };

    } // namespace

    bool ShaderPrewarmer::ParseBackends(std::string_view spec,
                                        std::vector<ShaderPrewarmBackend>& outBackends,
                                        std::string& outError) {
        outBackends.clear();
        outError.clear();

        std::string current;
        auto pushToken = [&](const std::string& rawTok) -> bool {
            const std::string tok = ToLowerAscii(TrimAscii(rawTok));
            if (tok.empty()) return true;
            if (tok == "none") return true;

            ShaderPrewarmBackend b{};
            if (tok == "dx12" || tok == "d3d12" || tok == "direct3d12" || tok == "dxil") {
                b = ShaderPrewarmBackend::DX12;
            } else if (tok == "vulkan" || tok == "vk" || tok == "spirv") {
                b = ShaderPrewarmBackend::Vulkan;
            } else if (tok == "opengl" || tok == "gl") {
                b = ShaderPrewarmBackend::OpenGL;
            } else {
                outError = "Unsupported target backend in --backends: '" + tok + "' (expected dx12, vulkan, opengl, or none)";
                return false;
            }
            if (std::find(outBackends.begin(), outBackends.end(), b) == outBackends.end()) {
                outBackends.push_back(b);
            }
            return true;
        };

        for (char c : spec) {
            if (c == ',' || c == ';') {
                if (!pushToken(current)) return false;
                current.clear();
            } else {
                current.push_back(c);
            }
        }
        return pushToken(current);
    }

    ShaderPrewarmResult ShaderPrewarmer::Prewarm(const ShaderPrewarmRequest& request) {
        ShaderPrewarmResult result;

        std::vector<ShaderPrewarmBackend> backends;
        if (!ParseBackends(request.TargetBackends, backends, result.ErrorMessage)) {
            return result;
        }

        std::vector<RHI::RHIShaderFormat> targetFormats;
        for (const auto b : backends) {
            if (b == ShaderPrewarmBackend::DX12) {
                targetFormats.push_back(RHI::RHIShaderFormat::DXIL);
            } else if (b == ShaderPrewarmBackend::Vulkan) {
                targetFormats.push_back(RHI::RHIShaderFormat::SPIRV);
            } else if (b == ShaderPrewarmBackend::OpenGL) {
                result.HasOpenGLBackend = true;
            }
        }

        if (targetFormats.empty()) {
            result.Success = true;
            return result;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        CompilerPrewarmScopeGuard guard(compiler);

        std::unordered_set<std::string> emittedVirtualPaths;

        auto compileAndCollect = [&](const RHI::RHIShaderCompileDesc& desc,
                                     const std::string& label,
                                     size_t* outCounter,
                                     RHI::RHIShaderReflection* outReflection = nullptr) -> bool {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return false;
            }

            const SHA256Digest contentKey = compiler.ComputeContentKey(desc);
            const std::string virtPath = "shaders/compiled/" + contentKey.ToHex() + ".axleshader";
            const bool alreadyEmitted = !emittedVirtualPaths.insert(virtPath).second;
            if (alreadyEmitted && outReflection == nullptr) {
                return true;
            }

            std::vector<u8> axdcBytes;
            std::string cacheErr;
            bool fromCache = false;

            auto produceShader = [&](std::vector<u8>& outBytes, std::string& outErr) -> bool {
                const RHI::RHIShaderCompileResult compRes = compiler.Compile(desc);
                if (!compRes.Success || !compRes.Bytecode.IsValid()) {
                    outErr = "ShaderCompileError [" + label + " (" + FormatTag(desc.Format) + ")]: " + compRes.ErrorMessage;
                    return false;
                }

                RHI::CookedShaderMetadata meta;
                meta.Format = desc.Format;
                meta.Stage = desc.Stage;
                meta.Optimization = desc.Optimization;
                meta.GenerateDebugInfo = desc.GenerateDebugInfo;
                meta.EnableVulkanDXLayout = desc.EnableVulkanDXLayout;
                meta.BytecodeSize = static_cast<uint32_t>(compRes.Bytecode.Data.size());
                meta.ContentKey = contentKey;
                meta.EntryPoint = desc.EntryPoint;
                meta.ShaderModel = desc.ShaderModel;
                meta.HLSLVersion = desc.HLSLVersion;
                meta.VulkanTargetEnv = desc.VulkanTargetEnv;
                meta.SourcePath = desc.SourcePath;

                std::string serErr;
                if (!RHI::CookedShaderCodec::Serialize(meta, compRes.Bytecode.Data, compRes.Reflection, outBytes, &serErr)) {
                    outErr = "ShaderSerializeError [" + label + "]: " + serErr;
                    return false;
                }
                if (outReflection) {
                    *outReflection = compRes.Reflection;
                }
                return true;
            };

            if (request.DerivedCache) {
                if (!request.DerivedCache->GetOrBuild(contentKey, "SHDR", produceShader, axdcBytes, &fromCache, &cacheErr)) {
                    result.ErrorMessage = cacheErr.empty() ? ("Failed shader prewarm: " + label) : cacheErr;
                    return false;
                }
                if (!alreadyEmitted) {
                    if (fromCache) ++result.CacheHits;
                    else ++result.CacheMisses;
                }
                if (outReflection && fromCache) {
                    RHI::CookedShaderMetadata tmpMeta;
                    RHI::RHIShaderBytecode tmpBc;
                    std::string deserErr;
                    if (!RHI::CookedShaderCodec::Deserialize(axdcBytes, tmpMeta, tmpBc, *outReflection, &deserErr)) {
                        result.ErrorMessage = "Corrupt cached .axleshader reflection [" + label + "]: " + deserErr;
                        return false;
                    }
                }
            } else {
                if (!produceShader(axdcBytes, cacheErr)) {
                    result.ErrorMessage = cacheErr;
                    return false;
                }
            }

            if (!alreadyEmitted) {
                ShaderPrewarmArtifact artifact;
                artifact.VirtualPath = virtPath;
                artifact.ContentKey = contentKey;
                artifact.Bytes = std::move(axdcBytes);
                artifact.BackendTag = FormatTag(desc.Format);
                artifact.Label = label;
                result.Artifacts.push_back(std::move(artifact));
                if (outCounter) {
                    ++(*outCounter);
                }
            }
            return true;
        };

        // -----------------------------------------------------------------
        // 1. Canonical Engine File Shaders + Embedded Inline HLSL Shaders
        // -----------------------------------------------------------------
        if (request.IncludeEngineShaders && !request.ShaderDirectory.empty()) {
            const auto specs = BuildCanonicalEngineShaderSpecs();
            for (const auto& fileSpec : specs) {
                const auto filePath = request.ShaderDirectory / fileSpec.Filename;
                std::string fileText;
                if (!ReadFileTextRaw(filePath, fileText)) {
                    if (request.StrictEngineInventory) {
                        result.ErrorMessage = "Missing required Engine shader for prewarm: " + PathToUtf8(filePath);
                        return result;
                    }
                    continue;
                }

                for (const auto& entrySpec : fileSpec.Entries) {
                    for (const auto fmt : targetFormats) {
                        RHI::RHIShaderCompileDesc desc;
                        desc.Source = fileText;
                        desc.SourcePath = PathToUtf8(filePath);
                        desc.EntryPoint = entrySpec.EntryPoint;
                        desc.Stage = entrySpec.Stage;
                        desc.Format = fmt;
                        desc.ShaderModel = "6_0";
                        desc.HLSLVersion = "2021";
                        desc.Optimization = true;
                        desc.EnableVulkanDXLayout = true;
                        desc.Macros = entrySpec.Macros;
                        desc.IncludeDirs = { PathToUtf8(request.ShaderDirectory) };
                        const std::string label = std::string(fileSpec.Filename) + ":" + entrySpec.EntryPoint;
                        if (!compileAndCollect(desc, label, &result.EngineShadersCompiled)) {
                            return result;
                        }
                    }
                }
            }

            // Inline Source A: RHIPresentationContext blit shader (sourcePath empty)
            {
                const char* blitSrc = RHI::RHIPresentationContext::GetBlitShaderSource();
                for (const auto fmt : targetFormats) {
                    for (const auto& [entry, stg] : {
                             std::pair{ "VSMain", RHI::RHIShaderStage::Vertex },
                             std::pair{ "PSMain", RHI::RHIShaderStage::Fragment } }) {
                        RHI::RHIShaderCompileDesc desc;
                        desc.Source = blitSrc;
                        desc.EntryPoint = entry;
                        desc.Stage = stg;
                        desc.Format = fmt;
                        if (!compileAndCollect(desc, std::string("RHIPresentationContext:") + entry, &result.InlineShadersCompiled)) {
                            return result;
                        }
                    }
                }
            }

            // Read include snippets once for CMake-expanded inline shaders
            auto readInc = [&](const char* name, std::string& out) -> bool {
                return ReadFileTextRaw(request.ShaderDirectory / name, out);
            };
            std::string skinningCommon, vfxPullCommon, surfaceLighting, pbrCommon, procChecker;
            std::string localShadows, occlusion, froxelFog, reflectionCommon, ddgiCommon;
            const bool hasIncludes =
                readInc("SkinningCommon.hlsli", skinningCommon) &&
                readInc("VFXVertexPullCommon.hlsli", vfxPullCommon) &&
                readInc("SurfaceLightingCommon.hlsli", surfaceLighting) &&
                readInc("PBRCommon.hlsli", pbrCommon) &&
                readInc("ProceduralChecker.hlsli", procChecker) &&
                readInc("LocalShadows.hlsli", localShadows) &&
                readInc("Occlusion.hlsli", occlusion) &&
                readInc("FroxelFogCommon.hlsli", froxelFog) &&
                readInc("ReflectionProbeCommon.hlsli", reflectionCommon) &&
                readInc("DDGICommon.hlsli", ddgiCommon);

            if (hasIncludes) {
                // Inline Source B: CascadeDepthSource.hpp.in (CascadedShadowDepth.hlsl inline fallback)
                std::string cascadeSrc;
                if (ReadFileTextRaw(request.ShaderDirectory / "CascadedShadowDepth.hlsl", cascadeSrc)) {
                    ReplaceAllInPlace(cascadeSrc, "#include \"SkinningCommon.hlsli\"", skinningCommon);
                    ReplaceAllInPlace(cascadeSrc, "#include \"VFXVertexPullCommon.hlsli\"", vfxPullCommon);
                    const auto cascadeEntries = BuildCanonicalEngineShaderSpecs().back().Entries;
                    for (const auto fmt : targetFormats) {
                        for (const auto& entry : cascadeEntries) {
                            RHI::RHIShaderCompileDesc desc;
                            desc.Source = cascadeSrc;
                            desc.SourcePath = "CascadedShadowDepth.hlsl";
                            desc.EntryPoint = entry.EntryPoint;
                            desc.Stage = entry.Stage;
                            desc.Format = fmt;
                            desc.Macros = entry.Macros;
                            if (!compileAndCollect(desc, std::string("InlineCascadeDepth:") + entry.EntryPoint,
                                                   &result.InlineShadersCompiled)) {
                                return result;
                            }
                        }
                    }
                }

                // Inline Source C: NativeForwardSource.hpp.in (ForwardPBR.hlsl inline fallback)
                std::string forwardSrc;
                if (ReadFileTextRaw(request.ShaderDirectory / "ForwardPBR.hlsl", forwardSrc)) {
                    ReplaceAllInPlace(forwardSrc, "#include \"SkinningCommon.hlsli\"", skinningCommon);
                    ReplaceAllInPlace(forwardSrc, "#include \"SurfaceLightingCommon.hlsli\"", surfaceLighting);
                    ReplaceAllInPlace(forwardSrc, "#include \"PBRCommon.hlsli\"", pbrCommon);
                    ReplaceAllInPlace(forwardSrc, "#include \"ProceduralChecker.hlsli\"", procChecker);
                    ReplaceAllInPlace(forwardSrc, "#include \"LocalShadows.hlsli\"", localShadows);
                    ReplaceAllInPlace(forwardSrc, "#include \"Occlusion.hlsli\"", occlusion);
                    ReplaceAllInPlace(forwardSrc, "#include \"FroxelFogCommon.hlsli\"", froxelFog);
                    ReplaceAllInPlace(forwardSrc, "#include \"ReflectionProbeCommon.hlsli\"", reflectionCommon);
                    ReplaceAllInPlace(forwardSrc, "#include \"DDGICommon.hlsli\"", ddgiCommon);
                    const auto forwardEntries = BuildCanonicalEngineShaderSpecs().front().Entries;
                    for (const auto fmt : targetFormats) {
                        for (const auto& entry : forwardEntries) {
                            RHI::RHIShaderCompileDesc desc;
                            desc.Source = forwardSrc;
                            desc.SourcePath = "ForwardPBR.hlsl";
                            desc.EntryPoint = entry.EntryPoint;
                            desc.Stage = entry.Stage;
                            desc.Format = fmt;
                            desc.Macros = entry.Macros;
                            if (!compileAndCollect(desc, std::string("InlineForwardPBR:") + entry.EntryPoint,
                                                   &result.InlineShadersCompiled)) {
                                return result;
                            }
                        }
                    }
                }

                // Inline Source D: NativeVFXShaderSource.hpp.in (VFXParticleUber.hlsl inline fallback)
                std::string vfxSrc;
                if (ReadFileTextRaw(request.ShaderDirectory / "VFXParticleUber.hlsl", vfxSrc)) {
                    ReplaceAllInPlace(vfxSrc, "#include \"VFXVertexPullCommon.hlsli\"", vfxPullCommon);
                    ReplaceAllInPlace(vfxSrc, "#include \"FroxelFogCommon.hlsli\"", froxelFog);
                    ReplaceAllInPlace(vfxSrc, "#include \"DDGICommon.hlsli\"", ddgiCommon);
                    const std::vector<EngineShaderEntrySpec> vfxEntries = {
                        { "VSMain", RHI::RHIShaderStage::Vertex },
                        { "VSMainRibbon", RHI::RHIShaderStage::Vertex },
                        { "VSMainMesh", RHI::RHIShaderStage::Vertex },
                        { "PSMain", RHI::RHIShaderStage::Fragment },
                        { "PSReactive", RHI::RHIShaderStage::Fragment },
                        { "PSNormal", RHI::RHIShaderStage::Fragment }
                    };
                    for (const auto fmt : targetFormats) {
                        for (const auto& entry : vfxEntries) {
                            RHI::RHIShaderCompileDesc desc;
                            desc.Source = vfxSrc;
                            desc.EntryPoint = entry.EntryPoint;
                            desc.Stage = entry.Stage;
                            desc.Format = fmt;
                            if (!compileAndCollect(desc, std::string("InlineVFXParticleUber:") + entry.EntryPoint,
                                                   &result.InlineShadersCompiled)) {
                                return result;
                            }
                        }
                    }
                }
            }
        }

        // -----------------------------------------------------------------
        // 2. Reachable MaterialGraph Assets (13 blobs + 5 merged reflections)
        // -----------------------------------------------------------------
        for (const auto& mgPath : request.MaterialGraphAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            MaterialGraphDocument doc;
            MaterialGraphDiagnostic diag;
            if (!MaterialGraph::Load(mgPath, doc, &diag)) {
                result.ErrorMessage = "ShaderCompileError [MaterialGraph " + PathToUtf8(mgPath) + "]: " + diag.Code + ": " + diag.Message;
                return result;
            }

            for (const auto fmt : targetFormats) {
                const RHI::RHIType backendType = (fmt == RHI::RHIShaderFormat::SPIRV)
                    ? RHI::RHIType::Vulkan : RHI::RHIType::Direct3D12;
                std::vector<RHI::RHIShaderCompileDesc> descs;
                if (!MaterialGraphProgram::EnumerateCompileDescs(
                        doc, fmt, descs, &diag,
                        MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backendType)) {
                    result.ErrorMessage = "ShaderCompileError [MaterialGraph " + PathToUtf8(mgPath) + "]: " + diag.Code + ": " + diag.Message;
                    return result;
                }

                std::vector<RHI::RHIShaderReflection> stageReflections(descs.size());
                for (size_t i = 0; i < descs.size(); ++i) {
                    const std::string label = PathToUtf8(mgPath.filename()) + ":" + descs[i].EntryPoint;
                    if (!compileAndCollect(descs[i], label, &result.MaterialGraphBlobsCompiled, &stageReflections[i])) {
                        return result;
                    }
                }

                if (!MaterialGraphProgram::ValidatePrewarmedReflections(
                        doc, fmt, stageReflections, &diag,
                        MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backendType)) {
                    result.ErrorMessage = "ShaderCompileError [MaterialGraph Validate " + PathToUtf8(mgPath) + "]: " + diag.Code + ": " + diag.Message;
                    return result;
                }
            }
        }

        // -----------------------------------------------------------------
        // 3. Reachable M20 Custom-Graph ParticleEmitters (SpawnCS + UpdateAndCompactCS)
        // -----------------------------------------------------------------
        for (const auto& vfxPath : request.ParticleEmitterAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            ParticleEffectDefinition def;
            uint64_t identityUUID = 0;
            std::vector<VFXDiagnostic> vfxDiags;
            if (!VFXAssetCodec::LoadFromFile(PathToUtf8(vfxPath), def, &identityUUID, &vfxDiags, false)) {
                result.ErrorMessage = "ShaderCompileError [VFXAsset " + PathToUtf8(vfxPath) + "]: failed loading particle asset";
                return result;
            }
            for (const auto& emitter : def.Emitters) {
                VFXCompiledEmitterIR ir;
                std::vector<VFXGraphDiagnostic> irDiags;
                if (!VFXEffectCompiler::CompileEmitter(def, emitter, 1ull, ir, irDiags)) {
                    std::string errMsg = "VFXCompileError [" + PathToUtf8(vfxPath) + "]";
                    if (!irDiags.empty()) {
                        errMsg += ": " + irDiags.front().Message;
                    }
                    result.ErrorMessage = std::move(errMsg);
                    return result;
                }
                if (!ir.UsesCustomShader) {
                    continue;
                }
                const VFXHlslGenerateResult gen = VFXHlslGenerator::GenerateComputeShader(ir);
                if (!gen.Success) {
                    result.ErrorMessage = "VFXHlslGenerateError [" + PathToUtf8(vfxPath) + "]: " + gen.Error;
                    return result;
                }
                for (const auto fmt : targetFormats) {
                    for (const char* entryName : { "SpawnCS", "UpdateAndCompactCS" }) {
                        RHI::RHIShaderCompileDesc desc{};
                        desc.Source = gen.HlslSource;
                        desc.SourcePath = "Generated/" + ir.PrewarmKey + ".hlsl";
                        desc.EntryPoint = entryName;
                        desc.Stage = RHI::RHIShaderStage::Compute;
                        desc.Format = fmt;
                        desc.ShaderModel = "6_0";
                        desc.HLSLVersion = "2021";
                        desc.EnableVulkanDXLayout = true;
                        const std::string label = PathToUtf8(vfxPath.filename()) + ":" + emitter.Id + ":" + entryName;
                        if (!compileAndCollect(desc, label, &result.VFXGraphBlobsCompiled)) {
                            return result;
                        }
                    }
                }
            }
        }

        // -----------------------------------------------------------------
        // 4. Reachable Custom .hlsl Shaders
        // -----------------------------------------------------------------
        static const std::regex kNormalMainRegex(R"(\bPSNormalMain\s*\()");
        static const std::regex kReflectionMainRegex(R"(ReflectionSurfaceOutput\s+PSReflectionMain\s*\()");
        static const std::regex kSssMainRegex(R"(SubsurfaceSurfaceOutput\s+PSSSSMain\s*\()");
        static const std::regex kReflectionSssMainRegex(R"(ReflectionSubsurfaceSurfaceOutput\s+PSReflectionSSSMain\s*\()");

        for (const auto& customPath : request.CustomShaderAssets) {
            if (IsCancelled(request)) {
                result.Cancelled = true;
                result.ErrorMessage = "Shader prewarm cancelled";
                return result;
            }
            std::string rawSource;
            if (!ReadFileTextRaw(customPath, rawSource) || rawSource.empty()) {
                result.ErrorMessage = "ShaderCompileError [CustomShader]: missing or empty file '" + PathToUtf8(customPath) + "'";
                return result;
            }
            const std::string normalizedSource = CustomShaderInterface::NormalizeLegacyBindings(rawSource);

            std::vector<std::string> includeDirs;
            if (customPath.has_parent_path()) {
                includeDirs.push_back(PathToUtf8(customPath.parent_path()));
            }
            if (!request.ShaderDirectory.empty()) {
                includeDirs.push_back(PathToUtf8(request.ShaderDirectory));
            }

            const bool hasNormalPass = std::regex_search(normalizedSource, kNormalMainRegex);
            const bool hasReflectionTerms = std::regex_search(normalizedSource, kReflectionMainRegex);
            const bool hasSssTerms =
                normalizedSource.find("u_SubsurfaceObjectKey") != std::string::npos &&
                std::regex_search(normalizedSource, kSssMainRegex) &&
                (!hasReflectionTerms || std::regex_search(normalizedSource, kReflectionSssMainRegex));

            std::vector<std::pair<const char*, RHI::RHIShaderStage>> customEntries = {
                { "VSMain", RHI::RHIShaderStage::Vertex },
                { "PSMain", RHI::RHIShaderStage::Fragment }
            };
            if (hasNormalPass) customEntries.push_back({ "PSNormalMain", RHI::RHIShaderStage::Fragment });
            if (hasReflectionTerms) customEntries.push_back({ "PSReflectionMain", RHI::RHIShaderStage::Fragment });
            if (hasSssTerms) {
                customEntries.push_back({ "PSSSSMain", RHI::RHIShaderStage::Fragment });
                if (hasReflectionTerms) customEntries.push_back({ "PSReflectionSSSMain", RHI::RHIShaderStage::Fragment });
            }

            for (const auto fmt : targetFormats) {
                for (const auto& [entryName, stg] : customEntries) {
                    RHI::RHIShaderCompileDesc desc{};
                    desc.Source = normalizedSource;
                    desc.SourcePath = PathToUtf8(customPath);
                    desc.EntryPoint = entryName;
                    desc.Stage = stg;
                    desc.Format = fmt;
                    desc.IncludeDirs = includeDirs;
                    const std::string label = PathToUtf8(customPath.filename()) + ":" + entryName;
                    if (!compileAndCollect(desc, label, &result.CustomShadersCompiled)) {
                        return result;
                    }
                }
            }
        }

        std::sort(result.Artifacts.begin(), result.Artifacts.end(), [](const ShaderPrewarmArtifact& a, const ShaderPrewarmArtifact& b) {
            return a.VirtualPath < b.VirtualPath;
        });

        result.Success = true;
        return result;
    }

} // namespace Axle
