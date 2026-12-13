#include "CustomMaterialProgramInternal.hpp"
#include <Kite/MaterialGraphCompileQueue.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>

namespace Kite {
    using namespace Kite::Detail;

    namespace {
        std::vector<std::pair<std::string, bool>> ParsePermutationSwitchKey(std::string_view key) {
            std::vector<std::pair<std::string, bool>> switches;
            size_t pos = 0;
            while (pos < key.size()) {
                size_t sep = key.find(';', pos);
                if (sep == std::string_view::npos) sep = key.size();
                std::string_view token = key.substr(pos, sep - pos);
                size_t eq = token.find('=');
                if (eq != std::string_view::npos && eq > 0) {
                    std::string name(token.substr(0, eq));
                    std::string_view valStr = token.substr(eq + 1);
                    switches.emplace_back(std::move(name), (valStr == "1" || valStr == "true"));
                }
                pos = sep + 1;
            }
            return switches;
        }
    }

    CustomProgramCache::~CustomProgramCache() {
        Clear();
    }

    void CustomProgramCache::Clear() {
        for (auto& job : m_PendingAsyncCompiles) {
            if (job && job->Handle.IsValid()) {
                job->Handle.Wait();
            }
        }
        m_PendingAsyncCompiles.clear();
        m_PlaceholderRuntime.reset();
        m_NeutralPlaceholder.reset();
        m_PlaceholderDeviceEpoch = 0ull;
        m_PlaceholderBindlessGen = 0ull;
        m_AsyncStats = {};
        m_Entries.clear();
        m_MaterialGraphEntries.clear();
        m_PublishedGraphOverrides.clear();
        m_FingerprintCache.clear();
        m_FingerprintScanCount = 0;
        m_MaterialGraphCompileCount = 0;
    }

    AsyncMaterialCompileStats CustomProgramCache::GetAsyncMaterialCompileStats() const {
        AsyncMaterialCompileStats out = m_AsyncStats;
        out.InFlightCount = m_PendingAsyncCompiles.size();
        return out;
    }

    void CustomProgramCache::ResetAsyncMaterialCompileStats() {
        m_AsyncStats = {};
    }

    std::shared_ptr<const MaterialGraphReadyGeneration> CustomProgramCache::GetOrCreateNeutralPlaceholderGeneration(
        const RHI::RHIDevice& device) {
        const uint64_t epoch = device.GetEpoch();
        const uint64_t bindlessGen = RHI::RHIBindlessRegistry::Get().IsInitialized()
            ? RHI::RHIBindlessRegistry::Get().GetInitGeneration()
            : 0ull;
        if (m_NeutralPlaceholder && m_PlaceholderDeviceEpoch == epoch && m_PlaceholderBindlessGen == bindlessGen) {
            return m_NeutralPlaceholder;
        }
        const auto* builtinDoc = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kStandardPBR);
        if (!builtinDoc) {
            return nullptr;
        }
        MaterialGraphTarget target;
        target.Backend = device.GetBackend();
        target.Native = (target.Backend == RHI::RHIType::Direct3D12 || target.Backend == RHI::RHIType::Vulkan);
        target.Format = (target.Backend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        if (!m_PlaceholderRuntime || m_PlaceholderDeviceEpoch != epoch) {
            m_PlaceholderRuntime = std::make_unique<MaterialGraphRuntime>(builtinDoc->Identity, target);
        }
        MaterialGraphDocument neutralDoc = *builtinDoc;
        neutralDoc.Name = "__M36_AsyncNeutralPlaceholder";
        if (m_PlaceholderRuntime->Reload(neutralDoc)) {
            m_NeutralPlaceholder = m_PlaceholderRuntime->Ready();
            m_PlaceholderDeviceEpoch = epoch;
            m_PlaceholderBindlessGen = bindlessGen;
            return m_NeutralPlaceholder;
        }
        return nullptr;
    }

    size_t CustomProgramCache::PollAsyncMaterialGraphCompiles(const RHI::RHIDevice& device) {
        size_t finishedNow = 0u;
        const uint64_t epoch = device.GetEpoch();
        for (auto it = m_PendingAsyncCompiles.begin(); it != m_PendingAsyncCompiles.end();) {
            const auto& job = *it;
            if (!job) {
                it = m_PendingAsyncCompiles.erase(it);
                continue;
            }
            if (!job->InlineCompleted && !job->Handle.IsComplete()) {
                ++it;
                continue;
            }
            if (job->Handle.IsValid()) {
                job->Handle.Wait();
            }

            auto entryIt = m_MaterialGraphEntries.find(job->Key);
            if (entryIt != m_MaterialGraphEntries.end() && entryIt->second && epoch == job->Epoch) {
                auto& entry = *entryIt->second;
                const bool compileOk = job->Success && job->Success->load(std::memory_order_acquire) && job->CompiledProgram;
                if (compileOk) {
                    if (!entry.Runtime || entry.LastIdentity != job->Document.Identity) {
                        entry.Runtime = std::make_unique<MaterialGraphRuntime>(job->Document.Identity, job->Target);
                        entry.LastIdentity = job->Document.Identity;
                    }
                    if (entry.Runtime->CommitAsyncProgram(job->Document, std::move(*job->CompiledProgram))) {
                        ++m_MaterialGraphCompileCount;
                        entry.ReadyGeneration = entry.Runtime->Ready();
                        entry.Diagnostic.clear();
                        entry.Dependencies.clear();
                        if (entry.ReadyGeneration) {
                            for (const auto& tex : entry.ReadyGeneration->Program.Graph.Textures) {
                                if (!tex.Path.empty()) {
                                    entry.Dependencies.push_back(FileSystem::ResolveAssetPath(PathFromUtf8(tex.Path)).lexically_normal());
                                }
                            }
                        }
                        if (job->HasPublished) {
                            entry.LastAttemptFingerprint = job->CandidateFingerprint;
                            if (!entry.Dependencies.empty()) {
                                entry.LastAttemptFingerprint += ":" + ComputeFingerprint(entry.Dependencies.front(), entry.Dependencies);
                            }
                        } else {
                            entry.LastAttemptFingerprint = ComputeFingerprint(job->ResolvedNativePath, entry.Dependencies);
                        }
                        if (!job->Key.PermutationKey.empty() && !entry.LastAttemptFingerprint.empty()) {
                            entry.LastAttemptFingerprint += "|perm:" + job->Key.PermutationKey;
                        }
                        entry.LastCompiledSemanticFingerprint = job->SemanticFingerprint;
                        ++m_AsyncStats.CompletedCount;
                    } else {
                        const auto& err = entry.Runtime->Diagnostic();
                        entry.Diagnostic = err.Code.empty() ? "Async material graph commit failed." : (err.Code + ": " + err.Message);
                        ++m_AsyncStats.FailedCount;
                    }
                } else {
                    const auto err = job->AsyncDiagnostic ? *job->AsyncDiagnostic : MaterialGraphDiagnostic{};
                    entry.Diagnostic = err.Code.empty() ? "Async material graph compile failed." : (err.Code + ": " + err.Message);
                    ++m_AsyncStats.FailedCount;
                }
            }

            ++finishedNow;
            it = m_PendingAsyncCompiles.erase(it);
        }
        return finishedNow;
    }

    void CustomProgramCache::WaitForPendingMaterialGraphCompiles(const RHI::RHIDevice& device) {
        for (auto& job : m_PendingAsyncCompiles) {
            if (job && job->Handle.IsValid()) {
                job->Handle.Wait();
            }
        }
        (void)PollAsyncMaterialGraphCompiles(device);
    }

    void CustomProgramCache::SetPublishedMaterialGraph(const std::string& rawAssetPath, const MaterialGraphDocument& document) {
        const CustomProgramKey baseKey = MakeProgramKey(rawAssetPath, RHI::RHIType::None);
        if (baseKey.ShaderPath.empty()) return;
        const uint64_t rev = m_NextPublishedGraphRevision++;
        m_PublishedGraphOverrides.insert_or_assign(baseKey.ShaderPath, PublishedMaterialGraphOverride{document, rev});
        for (auto& [k, entryPtr] : m_MaterialGraphEntries) {
            if (k.ShaderPath == baseKey.ShaderPath && entryPtr) {
                entryPtr->LastAttemptFingerprint.clear();
            }
        }
    }

    void CustomProgramCache::ClearPublishedMaterialGraph(const std::string& rawAssetPath) {
        const CustomProgramKey baseKey = MakeProgramKey(rawAssetPath, RHI::RHIType::None);
        if (baseKey.ShaderPath.empty()) return;
        m_PublishedGraphOverrides.erase(baseKey.ShaderPath);
        for (auto& [k, entryPtr] : m_MaterialGraphEntries) {
            if (k.ShaderPath == baseKey.ShaderPath && entryPtr) {
                entryPtr->LastAttemptFingerprint.clear();
            }
        }
    }

    std::string CustomProgramCache::ComputeMaterialGraphFingerprint(const std::string& rawAssetPath, RHI::RHIType backend) const {
        if (rawAssetPath == "__studio_private_preview__") return {};
        const CustomProgramKey key = MakeProgramKey(rawAssetPath, backend);
        if (key.ShaderPath.empty()) return {};
        const auto it = m_MaterialGraphEntries.find(key);
        const auto resolved = FileSystem::ResolveAssetPath(PathFromUtf8(key.ShaderPath));
        const std::string diskFp = (it != m_MaterialGraphEntries.end() && it->second)
            ? ComputeFingerprint(resolved, it->second->Dependencies)
            : ComputeFingerprint(resolved);
        if (const auto pubIt = m_PublishedGraphOverrides.find(key.ShaderPath);
            pubIt != m_PublishedGraphOverrides.end()) {
            return "published:" + std::to_string(pubIt->second.Revision) + ":" + diskFp;
        }
        return diskFp;
    }

    SelectedMaterialGraph CustomProgramCache::SelectMaterialGraph(
        const std::string& rawAssetPath,
        const RHI::RHIDevice& device,
        std::unordered_map<std::string, std::string>& frameFingerprints,
        std::string_view permutationKey)
    {
        if (rawAssetPath.empty()) {
            return SelectedMaterialGraph{ nullptr, "Material graph enabled but no asset path specified." };
        }
        CustomProgramKey key = MakeProgramKey(rawAssetPath, device.GetBackend());
        key.PermutationKey = std::string(permutationKey);
        auto& entryPtr = m_MaterialGraphEntries[key];
        if (!entryPtr) entryPtr = std::make_shared<MaterialGraphCacheEntry>();
        auto& entry = *entryPtr;

        const bool isBuiltinMaster = BuiltinMasterMaterials::IsBuiltinPath(key.ShaderPath);
        const auto resolvedNative = isBuiltinMaster
            ? std::filesystem::path{}
            : FileSystem::ResolveAssetPath(PathFromUtf8(key.ShaderPath));
        const auto publishedIt = m_PublishedGraphOverrides.find(key.ShaderPath);
        const bool hasPublished = (publishedIt != m_PublishedGraphOverrides.end());
        const std::string fpCacheKey = key.PermutationKey.empty()
            ? key.ShaderPath
            : (key.ShaderPath + "|perm:" + key.PermutationKey);

        auto [fpIt, inserted] = frameFingerprints.try_emplace(fpCacheKey);
        if (inserted) {
            if (hasPublished) {
                fpIt->second = "published:" + std::to_string(publishedIt->second.Revision);
                if (!entry.Dependencies.empty()) {
                    fpIt->second += ":" + ComputeFingerprint(entry.Dependencies.front(), entry.Dependencies);
                }
            } else if (const auto* builtinDoc = BuiltinMasterMaterials::FindBuiltin(key.ShaderPath)) {
                fpIt->second = "builtin:" + std::to_string(builtinDoc->Identity) + ":" + builtinDoc->Name;
            } else {
                fpIt->second = ComputeFingerprint(resolvedNative, entry.Dependencies);
            }
            if (!key.PermutationKey.empty() && !fpIt->second.empty()) {
                fpIt->second += "|perm:" + key.PermutationKey;
            }
        }
        const std::string fp = fpIt->second;
        if (!hasPublished && fp.empty()) {
            entry.Diagnostic = "Material graph asset is missing or unreadable: " + key.ShaderPath;
            const auto ready = (entry.ReadyGeneration && entry.ReadyGeneration->DeviceEpoch == device.GetEpoch())
                ? entry.ReadyGeneration : nullptr;
            return SelectedMaterialGraph{ ready, entry.Diagnostic };
        }

        const uint64_t epoch = device.GetEpoch();
        const uint64_t bindlessGen = RHI::RHIBindlessRegistry::Get().IsInitialized()
            ? RHI::RHIBindlessRegistry::Get().GetInitGeneration()
            : 0ull;
        if (entry.LastDeviceEpoch != epoch ||
            (entry.ReadyGeneration && entry.ReadyGeneration->Native && entry.ReadyGeneration->Native->HasBindlessPass &&
             bindlessGen != 0ull && entry.ReadyGeneration->Native->BindlessInitGeneration != bindlessGen)) {
            entry.LastAttemptFingerprint.clear();
            entry.ReadyGeneration.reset();
        }

        if (fp != entry.LastAttemptFingerprint) {
            entry.LastAttemptFingerprint = fp;
            entry.LastDeviceEpoch = epoch;
            MaterialGraphDocument doc;
            bool parsedDoc = false;
            if (hasPublished) {
                doc = publishedIt->second.Document;
                parsedDoc = true;
            } else if (const auto* builtinDoc = BuiltinMasterMaterials::FindBuiltin(key.ShaderPath)) {
                doc = *builtinDoc;
                parsedDoc = true;
            } else {
                const std::string source = FileSystem::ReadTextFile(resolvedNative);
                const MaterialAssetFormat matFmt = MaterialGraphSession::InspectMaterialAssetSource(source);
                if (matFmt == MaterialAssetFormat::Instance) {
                    ResolvedMaterialInstance resolvedInst;
                    MaterialGraphDiagnostic diag;
                    if (MaterialInstanceResolver::ResolveFromPath(resolvedNative, resolvedInst, &diag)) {
                        doc = std::move(resolvedInst.EffectiveMasterGraph);
                        parsedDoc = true;
                    } else {
                        entry.Diagnostic = diag.Code + ": " + diag.Message;
                    }
                } else if (matFmt != MaterialAssetFormat::Graph) {
                    entry.Diagnostic = "MG_FORMAT: Asset is not a Material Graph (type: \"Graph\"): " + key.ShaderPath;
                } else {
                    MaterialGraphDiagnostic diag;
                    if (!MaterialGraph::Parse(source, doc, &diag)) {
                        entry.Diagnostic = diag.Code + ": " + diag.Message;
                    } else {
                        parsedDoc = true;
                    }
                }
            }
            if (parsedDoc) {
                if (!key.PermutationKey.empty()) {
                    doc = MaterialGraph::ApplyStaticSwitchOverrides(doc, ParsePermutationSwitchKey(key.PermutationKey));
                }
                const std::string semanticFp = MaterialGraphCompileQueue::ComputeSemanticFingerprint(doc);
                if (entry.ReadyGeneration && entry.ReadyGeneration->DeviceEpoch == epoch &&
                    !entry.LastCompiledSemanticFingerprint.empty() &&
                    semanticFp == entry.LastCompiledSemanticFingerprint) {
                    entry.LastAttemptFingerprint = fp;
                    entry.Diagnostic.clear();
                    return SelectedMaterialGraph{ entry.ReadyGeneration, entry.Diagnostic };
                }
                MaterialGraphTarget target;
                target.Backend = device.GetBackend();
                target.Native = (target.Backend == RHI::RHIType::Direct3D12 || target.Backend == RHI::RHIType::Vulkan);
                target.Format = (target.Backend == RHI::RHIType::Vulkan)
                    ? RHI::RHIShaderFormat::SPIRV
                    : RHI::RHIShaderFormat::DXIL;
                if (m_AsyncMaterialGraphCompilation) {
                    bool alreadyQueued = false;
                    for (const auto& existingJob : m_PendingAsyncCompiles) {
                        if (existingJob && existingJob->Key == key && existingJob->CandidateFingerprint == fp) {
                            alreadyQueued = true;
                            break;
                        }
                    }
                    if (!alreadyQueued) {
                        auto job = std::make_shared<PendingAsyncMaterialCompile>();
                        job->Key = key;
                        job->CandidateFingerprint = fp;
                        job->SemanticFingerprint = semanticFp;
                        job->FpCacheKey = fpCacheKey;
                        job->Document = doc;
                        job->Target = target;
                        job->ResolvedNativePath = resolvedNative;
                        job->HasPublished = hasPublished;
                        job->Epoch = epoch;
                        job->CompiledProgram = std::make_shared<CompiledMaterialGraphProgram>();
                        job->AsyncDiagnostic = std::make_shared<MaterialGraphDiagnostic>();
                        job->Success = std::make_shared<std::atomic<bool>>(false);

                        auto docCopy = job->Document;
                        auto targetCopy = job->Target;
                        auto progPtr = job->CompiledProgram;
                        auto diagPtr = job->AsyncDiagnostic;
                        auto okPtr = job->Success;
                        if (JobSystem::IsInitialized()) {
                            job->Handle = JobSystem::Dispatch([docCopy, targetCopy, progPtr, diagPtr, okPtr]() {
                                const bool ok = MaterialGraphRuntime::CompileProgramForAsync(
                                    docCopy, targetCopy, *progPtr, diagPtr.get());
                                okPtr->store(ok, std::memory_order_release);
                            });
                        } else {
                            const bool ok = MaterialGraphRuntime::CompileProgramForAsync(
                                docCopy, targetCopy, *progPtr, diagPtr.get());
                            okPtr->store(ok, std::memory_order_release);
                            job->InlineCompleted = true;
                        }
                        m_PendingAsyncCompiles.push_back(std::move(job));
                        ++m_AsyncStats.QueuedCount;
                    }
                    if (entry.ReadyGeneration && entry.ReadyGeneration->DeviceEpoch == epoch) {
                        return SelectedMaterialGraph{ entry.ReadyGeneration, entry.Diagnostic };
                    }
                    ++m_AsyncStats.PlaceholderReturns;
                    return SelectedMaterialGraph{ GetOrCreateNeutralPlaceholderGeneration(device), entry.Diagnostic };
                }
                if (!entry.Runtime || entry.LastIdentity != doc.Identity) {
                    entry.Runtime = std::make_unique<MaterialGraphRuntime>(doc.Identity, target);
                    entry.LastIdentity = doc.Identity;
                }
                const uint64_t prevCompiles = entry.Runtime->Stats().ShaderCompiles;
                if (entry.Runtime->Reload(doc)) {
                    m_MaterialGraphCompileCount += (entry.Runtime->Stats().ShaderCompiles - prevCompiles);
                    entry.ReadyGeneration = entry.Runtime->Ready();
                    entry.Diagnostic.clear();
                    entry.Dependencies.clear();
                    if (entry.ReadyGeneration) {
                        for (const auto& tex : entry.ReadyGeneration->Program.Graph.Textures) {
                            if (!tex.Path.empty()) {
                                entry.Dependencies.push_back(FileSystem::ResolveAssetPath(PathFromUtf8(tex.Path)).lexically_normal());
                            }
                        }
                    }
                    if (hasPublished) {
                        entry.LastAttemptFingerprint = "published:" + std::to_string(publishedIt->second.Revision);
                        if (!entry.Dependencies.empty()) {
                            entry.LastAttemptFingerprint += ":" + ComputeFingerprint(entry.Dependencies.front(), entry.Dependencies);
                        }
                    } else if (const auto* builtinDoc = BuiltinMasterMaterials::FindBuiltin(key.ShaderPath)) {
                        entry.LastAttemptFingerprint = "builtin:" + std::to_string(builtinDoc->Identity) + ":" + builtinDoc->Name;
                    } else {
                        entry.LastAttemptFingerprint = ComputeFingerprint(resolvedNative, entry.Dependencies);
                    }
                    if (!key.PermutationKey.empty() && !entry.LastAttemptFingerprint.empty()) {
                        entry.LastAttemptFingerprint += "|perm:" + key.PermutationKey;
                    }
                    entry.LastCompiledSemanticFingerprint = semanticFp;
                    fpIt->second = entry.LastAttemptFingerprint;
                } else {
                    m_MaterialGraphCompileCount += (entry.Runtime->Stats().ShaderCompiles - prevCompiles);
                    const auto& err = entry.Runtime->Diagnostic();
                    entry.Diagnostic = err.Code.empty() ? "Material graph compilation failed." : (err.Code + ": " + err.Message);
                    if (m_AsyncMaterialGraphCompilation) {
                        ++m_AsyncStats.FailedCount;
                    }
                }
            } else if (m_AsyncMaterialGraphCompilation) {
                ++m_AsyncStats.FailedCount;
            }
        }

        const auto ready = (entry.ReadyGeneration && entry.ReadyGeneration->DeviceEpoch == epoch)
            ? entry.ReadyGeneration : nullptr;
        if (m_AsyncMaterialGraphCompilation && !ready) {
            ++m_AsyncStats.PlaceholderReturns;
            return SelectedMaterialGraph{ GetOrCreateNeutralPlaceholderGeneration(device), entry.Diagnostic };
        }
        return SelectedMaterialGraph{ ready, entry.Diagnostic };
    }

    bool CustomProgramCache::PeekMaterialGraphFeatures(const std::string& rawAssetPath, RHI::RHIType backend,
        bool& outRefraction, bool& outSubsurface, bool& outAbsorptionOrDispersion) const {
        if (rawAssetPath.empty()) return false;
        const auto it = m_MaterialGraphEntries.find(MakeProgramKey(rawAssetPath, backend));
        if (it == m_MaterialGraphEntries.end() || !it->second || !it->second->ReadyGeneration) return false;
        const auto& hlsl = it->second->ReadyGeneration->Program.Graph;
        outRefraction = hlsl.UsesRefraction;
        outSubsurface = hlsl.UsesSubsurface;
        outAbsorptionOrDispersion = hlsl.UsesAbsorptionOrDispersion;
        return true;
    }

    CandidateBuildResult CustomProgramCache::DefaultBuildCandidate(const CustomProgramKey& key, const std::string& fingerprint) {
        CandidateBuildResult result;
        (void)fingerprint;

        const auto resolvedNative = FileSystem::ResolveAssetPath(PathFromUtf8(key.ShaderPath));
        const auto resolvedPath = PathToUtf8(resolvedNative);
        std::error_code ec;
        if (!FileSystem::Exists(resolvedNative)) {
            result.Success = false;
            result.Diagnostic = "Shader file does not exist: " + key.ShaderPath;
            return result;
        }

        // Real DXC compilation hook when RHI device is initialized
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) {
            result.Success = false;
            result.Diagnostic = "RHI device not initialized for shader compilation.";
            return result;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();

        std::string source = FileSystem::ReadTextFile(resolvedNative);
        if (source.empty()) {
            result.Success = false;
            result.Diagnostic = "Shader file is empty: " + key.ShaderPath;
            return result;
        }

        const std::string rawNormalized = CustomShaderInterface::NormalizeLegacyBindings(source);
        RHI::RHIShaderCompileDesc vsDesc;
        vsDesc.Source = rawNormalized;
        vsDesc.SourcePath = resolvedPath;
        vsDesc.EntryPoint = key.EntryPointVS;
        vsDesc.Stage = RHI::RHIShaderStage::Vertex;
        vsDesc.Format = (key.Backend == RHI::RHIType::Vulkan) ? RHI::RHIShaderFormat::SPIRV : RHI::RHIShaderFormat::DXIL;

        RHI::RHIShaderCompileResult vsResult;
        bool vsPrewarmed = compiler.TryLoadPrewarmed(vsDesc, vsResult);
        if (!vsPrewarmed) {
            RHI::RHIShaderCompileDesc rawVsDesc = vsDesc;
            rawVsDesc.Source = source;
            if (compiler.TryLoadPrewarmed(rawVsDesc, vsResult)) {
                vsDesc.Source = std::move(rawVsDesc.Source);
                vsPrewarmed = true;
            }
        }

        std::string inspectSource = vsDesc.Source;
        if (vsPrewarmed) {
            result.Dependencies = RHI::RHIShaderCompiler::ExtractIncludeDependencies(resolvedNative, vsDesc.IncludeDirs);
            std::sort(result.Dependencies.begin(), result.Dependencies.end());
            result.Dependencies.erase(std::unique(result.Dependencies.begin(), result.Dependencies.end()), result.Dependencies.end());
        } else {
            if (!compiler.IsDXCFallbackAllowed()) {
                result.Success = false;
                result.Diagnostic = "Prewarmed vertex shader cache miss and runtime DXC fallback is disabled.";
                return result;
            }
            RHI::RHIShaderCompileDesc preprocessDesc = vsDesc;
            preprocessDesc.Source = source;
            std::string expanded, preprocessError;
            if (!compiler.Preprocess(preprocessDesc, expanded, preprocessError)) {
                static const std::regex missingInclude(R"deps(['"]([^'"]+)['"] file not found)deps");
                std::smatch missing;
                if(std::regex_search(preprocessError,missing,missingInclude))
                    result.Dependencies.push_back((resolvedNative.parent_path()/PathFromUtf8(missing[1].str())).lexically_normal());
                result.Diagnostic=preprocessError; return result;
            }
            // DXC reports active includes after macro expansion, including nested includes.
            static const std::regex lineDirective(R"deps(^\s*#\s*(?:line\s+)?\d+\s+"([^"]+)")deps");
            std::istringstream preprocessed(expanded);
            std::string line;
            while(std::getline(preprocessed,line)) {
                std::smatch match;
                if(!std::regex_search(line,match,lineDirective))continue;
                auto dependency=PathFromUtf8(match[1].str());
                if(dependency.is_relative())dependency=resolvedNative.parent_path()/dependency;
                dependency=std::filesystem::weakly_canonical(dependency,ec);
                if(!ec && std::filesystem::is_regular_file(dependency,ec))result.Dependencies.push_back(dependency);
            }
            std::sort(result.Dependencies.begin(),result.Dependencies.end());
            result.Dependencies.erase(std::unique(result.Dependencies.begin(),result.Dependencies.end()),result.Dependencies.end());
            const std::string expandedNormalized = CustomShaderInterface::NormalizeLegacyBindings(expanded);
            vsDesc.Source = (expandedNormalized == expanded) ? rawNormalized : expandedNormalized;
            inspectSource = expandedNormalized;

            vsResult = compiler.Compile(vsDesc);
            if (!vsResult.Success) {
                result.Success = false;
                result.Diagnostic = "Vertex shader compilation failed: " + vsResult.ErrorMessage;
                return result;
            }
        }

        RHI::RHIShaderCompileDesc psDesc;
        psDesc.Source = vsDesc.Source;
        psDesc.SourcePath = resolvedPath;
        psDesc.EntryPoint = key.EntryPointPS;
        psDesc.Stage = RHI::RHIShaderStage::Fragment;
        psDesc.Format = vsDesc.Format;

        auto psResult = compiler.Compile(psDesc);
        if (!psResult.Success) {
            result.Success = false;
            result.Diagnostic = "Pixel shader compilation failed: " + psResult.ErrorMessage;
            return result;
        }

        RHI::RHIShaderCompileResult normalResult;
        static const std::regex normalMainRegex(R"(\bPSNormalMain\s*\()");
        const bool hasNormalPass = std::regex_search(inspectSource, normalMainRegex);
        if (hasNormalPass) {
            auto normalDesc = psDesc;
            normalDesc.EntryPoint = "PSNormalMain";
            normalResult = compiler.Compile(normalDesc);
            if (!normalResult.Success) {
                result.Diagnostic = "Normal companion compilation failed: " + normalResult.ErrorMessage;
                return result;
            }
        }
        RHI::RHIShaderCompileResult receiverPrepResult;
        static const std::regex receiverPrepRegex(R"(\bPSReceiverPrepMain\s*\()");
        const bool hasReceiverPrepPass = std::regex_search(inspectSource, receiverPrepRegex);
        if (hasReceiverPrepPass) {
            auto prepDesc = psDesc;
            prepDesc.EntryPoint = "PSReceiverPrepMain";
            prepDesc.Macros.push_back({ "KITE_STAGE1_RECEIVER_PREP", "1" });
            receiverPrepResult = compiler.Compile(prepDesc);
            if (!receiverPrepResult.Success) {
                result.Diagnostic = "Receiver prep companion compilation failed: " + receiverPrepResult.ErrorMessage;
                return result;
            }
        }
        RHI::RHIShaderCompileResult depthOnlyResult;
        static const std::regex depthOnlyRegex(R"(\bPSDepthOnlyMain\s*\()");
        const bool hasDepthOnlyPass = std::regex_search(inspectSource, depthOnlyRegex);
        if (hasDepthOnlyPass) {
            auto depthDesc = psDesc;
            depthDesc.EntryPoint = "PSDepthOnlyMain";
            depthDesc.Macros.push_back({ "KITE_DEPTH_ONLY_PREPASS", "1" });
            depthOnlyResult = compiler.Compile(depthDesc);
            if (!depthOnlyResult.Success) {
                result.Diagnostic = "Depth-only companion compilation failed: " + depthOnlyResult.ErrorMessage;
                return result;
            }
        }
        static const std::regex reflectionMainRegex(R"(ReflectionSurfaceOutput\s+PSReflectionMain\s*\()");
        const bool hasReflectionTerms = key.EntryPointPS == "PSMain" && std::regex_search(inspectSource, reflectionMainRegex);
        RHI::RHIShaderCompileResult reflectionResult;
        if (hasReflectionTerms) {
            auto reflectionDesc = psDesc;
            reflectionDesc.EntryPoint = "PSReflectionMain";
            reflectionResult = compiler.Compile(reflectionDesc);
            if (!reflectionResult.Success) {
                result.Diagnostic = "Reflection companion compilation failed: " + reflectionResult.ErrorMessage;
                return result;
            }
        }
        static const std::regex sssMainRegex(R"(SubsurfaceSurfaceOutput\s+PSSSSMain\s*\()");
        static const std::regex reflectionSSSMainRegex(R"(ReflectionSubsurfaceSurfaceOutput\s+PSReflectionSSSMain\s*\()");
        const bool hasSSSTerms = key.EntryPointPS == "PSMain" &&
            inspectSource.find("u_SubsurfaceObjectKey") != std::string::npos &&
            std::regex_search(inspectSource, sssMainRegex) &&
            (!hasReflectionTerms || std::regex_search(inspectSource, reflectionSSSMainRegex));
        RHI::RHIShaderCompileResult sssResult;
        RHI::RHIShaderCompileResult reflectionSSSResult;
        if (hasSSSTerms) {
            auto sssDesc = psDesc;
            sssDesc.EntryPoint = "PSSSSMain";
            sssResult = compiler.Compile(sssDesc);
            if (!sssResult.Success) {
                result.Diagnostic = "SSS companion compilation failed: " + sssResult.ErrorMessage;
                return result;
            }
            if (hasReflectionTerms) {
                auto reflectionSSSDesc = psDesc;
                reflectionSSSDesc.EntryPoint = "PSReflectionSSSMain";
                reflectionSSSResult = compiler.Compile(reflectionSSSDesc);
                if (!reflectionSSSResult.Success) {
                    result.Diagnostic = "Reflection SSS companion compilation failed: " + reflectionSSSResult.ErrorMessage;
                    return result;
                }
            }
        }
        std::vector<RHI::RHIShaderReflection> interfaces{vsResult.Reflection, psResult.Reflection};
        if (hasNormalPass) interfaces.push_back(normalResult.Reflection);
        if (hasReflectionTerms) interfaces.push_back(reflectionResult.Reflection);
        if (hasSSSTerms) {
            interfaces.push_back(sssResult.Reflection);
            if (hasReflectionTerms) interfaces.push_back(reflectionSSSResult.Reflection);
        }
        auto mergedReflection = RHI::RHIShaderReflection::Merge(interfaces);
        auto validation=CustomShaderInterface::Validate(mergedReflection);
        std::string collision;
        if (!validation.IsValid || CustomShaderInterface::HasVulkanBindingCollision(mergedReflection,collision)) {
            result.Diagnostic=validation.IsValid?collision:validation.Diagnostic; return result;
        }
        ValidatedShaderInterface iface;
        iface.InterfaceRevision = key.InterfaceRevision;

        std::string annotatedSource=source;
        for(const auto& dependency:result.Dependencies)annotatedSource+="\n"+FileSystem::ReadTextFile(dependency);
        auto editableReflection = mergedReflection;
        if (!ValidateMaterialSurfaceEngineBuffers(mergedReflection, result.Diagnostic)) return result;
        StripMaterialSurfaceEngineBindings(editableReflection);
        auto properties = ShaderPropertyParser::ParseFromHLSL(annotatedSource+"\n"+vsDesc.Source, &editableReflection);
        auto planResult = BuildMaterialBindingPlan(editableReflection, iface, properties);
        if (std::holds_alternative<MaterialBindingError>(planResult)) {
            const auto& err = std::get<MaterialBindingError>(planResult);
            result.Success = false;
            result.Diagnostic = "Binding plan creation failed [" + err.Code + "]: " + err.Message;
            return result;
        }
        auto builtPlan = std::get<MaterialBindingPlan>(planResult);
        static const std::regex evalMaterialRegex(R"(MaterialSurface\s+KiteEvaluateMaterial\s*\()");
        const bool isMaterialSurfaceContract = hasNormalPass && hasReflectionTerms &&
            std::regex_search(annotatedSource + "\n" + vsDesc.Source, evalMaterialRegex);
        if (isMaterialSurfaceContract) {
            builtPlan.SupportedFeatures = static_cast<uint32_t>(SurfaceFeature::Clearcoat) |
                                          static_cast<uint32_t>(SurfaceFeature::Sheen) |
                                          static_cast<uint32_t>(SurfaceFeature::Emission);
            if (hasSSSTerms) builtPlan.SupportedFeatures |= static_cast<uint32_t>(SurfaceFeature::Subsurface);
        }

        auto generation = std::make_shared<CustomReadyGeneration>();
        generation->VSBytecode = vsResult.Bytecode;
        generation->PSBytecode = psResult.Bytecode;
        if (hasNormalPass) generation->NormalPSBytecode = normalResult.Bytecode;
        generation->HasNormalPass = hasNormalPass;
        generation->HasReflectionTerms = hasReflectionTerms;
        if (hasReflectionTerms) generation->ReflectionPSBytecode = reflectionResult.Bytecode;
        generation->HasSSSTerms = hasSSSTerms;
        if (hasSSSTerms) {
            generation->SSSPSBytecode = sssResult.Bytecode;
            if (hasReflectionTerms) generation->ReflectionSSSPSBytecode = reflectionSSSResult.Bytecode;
        }
        generation->Reflection = mergedReflection;
        generation->BindingPlan = std::move(builtPlan);

        // Build pipeline layout from merged reflection
        uint32_t rootSpace=0;
        for (const auto& resource:mergedReflection.Resources) rootSpace=std::max(rootSpace,resource.Space+1);
        generation->LayoutDescription=mergedReflection.BuildPipelineLayoutDesc(rootSpace);
        if (!generation->LayoutDescription.RootConstants.empty()) {
            result.Diagnostic="Custom material cbuffers must be descriptor-bound, not push/root constants.";return result;
        }
        generation->PipelineLayout = std::make_shared<RHI::RHIPipelineLayout>();
        if (!generation->PipelineLayout->Init(generation->LayoutDescription)) {
            result.Success = false;
            result.Diagnostic = "Pipeline layout creation failed.";
            return result;
        }
        if (hasReceiverPrepPass && receiverPrepResult.Bytecode.IsValid()) {
            generation->ReceiverPrepPSBytecode = receiverPrepResult.Bytecode;
            generation->ReceiverPrepReflection = RHI::RHIShaderReflection::Merge({ vsResult.Reflection, receiverPrepResult.Reflection });
            uint32_t prepRootSpace = 0;
            for (const auto& resource : generation->ReceiverPrepReflection.Resources) {
                prepRootSpace = std::max(prepRootSpace, resource.Space + 1);
            }
            generation->ReceiverPrepLayoutDescription = generation->ReceiverPrepReflection.BuildPipelineLayoutDesc(prepRootSpace);
            if (generation->ReceiverPrepLayoutDescription.RootConstants.empty()) {
                auto prepLayout = std::make_shared<RHI::RHIPipelineLayout>();
                if (prepLayout->Init(generation->ReceiverPrepLayoutDescription)) {
                    generation->ReceiverPrepPipelineLayout = std::move(prepLayout);
                    generation->HasReceiverPrepPass = true;
                }
            }
        }
        if (hasDepthOnlyPass && depthOnlyResult.Bytecode.IsValid()) {
            generation->DepthOnlyPSBytecode = depthOnlyResult.Bytecode;
            generation->DepthOnlyReflection = RHI::RHIShaderReflection::Merge({ vsResult.Reflection, depthOnlyResult.Reflection });
            uint32_t depthRootSpace = 0;
            for (const auto& resource : generation->DepthOnlyReflection.Resources) {
                depthRootSpace = std::max(depthRootSpace, resource.Space + 1);
            }
            generation->DepthOnlyLayoutDescription = generation->DepthOnlyReflection.BuildPipelineLayoutDesc(depthRootSpace);
            if (generation->DepthOnlyLayoutDescription.RootConstants.empty()) {
                auto depthLayout = std::make_shared<RHI::RHIPipelineLayout>();
                if (depthLayout->Init(generation->DepthOnlyLayoutDescription)) {
                    generation->DepthOnlyPipelineLayout = std::move(depthLayout);
                    generation->HasDepthOnlyPass = true;
                }
            }
        }

        if (!CreateCustomMaterialPipeline(*generation,nri::Format::RGBA8_UNORM,nri::Format::D32_SFLOAT,1,SurfaceType::Opaque,CullMode::None,true)) {
            result.Diagnostic="Custom material pipeline validation failed.";return result;
        }
        if (hasNormalPass &&
            (!CreateCustomMaterialPipeline(*generation,nri::Format::RGBA16_SFLOAT,nri::Format::D32_SFLOAT,1,SurfaceType::Opaque,CullMode::None,true,true) ||
             !CreateCustomMaterialPipeline(*generation,nri::Format::RGBA16_SFLOAT,nri::Format::D32_SFLOAT,1,SurfaceType::Opaque,CullMode::None,false,true))) {
            result.Diagnostic="Custom material normal pipeline validation failed.";return result;
        }
        if (hasReflectionTerms && !CreateCustomMaterialPipeline(*generation,nri::Format::RGBA16_SFLOAT,
                nri::Format::D32_SFLOAT,1,SurfaceType::Opaque,CullMode::None,true,false,true)) {
            result.Diagnostic="Custom material reflection pipeline validation failed.";return result;
        }
        result.Success = true;
        result.Generation = generation;
        return result;
    }

} // namespace Kite
