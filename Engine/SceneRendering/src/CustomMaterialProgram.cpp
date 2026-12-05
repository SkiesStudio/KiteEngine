#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <sstream>
#include <algorithm>
#include <regex>

namespace Kite {
    namespace {
        void ConfigureCustomRasterAndVertexInput(const CustomReadyGeneration& generation,
                                                 Kite::CullMode cullMode,
                                                 bool reverseWinding,
                                                 bool skinned,
                                                 RHI::RHIGraphicsPipelineDesc& gfxDesc) {
            using namespace RHI;
            gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
            if (cullMode == Kite::CullMode::Back) {
                gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            } else if (cullMode == Kite::CullMode::Front) {
                gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
            } else {
                gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            }
            gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;

            if (skinned) {
                gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
            } else {
                RHIVertexInputDesc inputDesc;
                const uint32_t stride = generation.BindingPlan.VertexInput.Stride > 0
                    ? generation.BindingPlan.VertexInput.Stride
                    : static_cast<uint32_t>(sizeof(RHIVertex3D));
                inputDesc.Streams.push_back({ 0, static_cast<uint16_t>(stride), nri::VertexStreamStepRate::PER_VERTEX });

                if (!generation.BindingPlan.VertexInput.Attributes.empty()) {
                    for (const auto& attr : generation.BindingPlan.VertexInput.Attributes) {
                        inputDesc.Attributes.push_back({
                            attr.SemanticName,
                            attr.SemanticIndex,
                            attr.BackendLocation,
                            attr.Offset,
                            attr.Format,
                            static_cast<uint16_t>(attr.InputSlot)
                        });
                    }
                } else {
                    inputDesc = VertexLayoutContract::GetCanonicalVertexInputDesc();
                }
                gfxDesc.VertexInput = std::move(inputDesc);
            }
        }
    } // namespace

    nri::Pipeline* CreateCustomMaterialPipeline(const CustomReadyGeneration& generation,
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount,
        SurfaceType surfaceType, CullMode cullMode, bool depthWrite, bool normalPass, bool reflectionTerms,
        bool reverseWinding, bool sssTerms, bool skinned, bool bindless, bool stage1DepthEqual) {
        using namespace RHI;
        if (bindless && (skinned || normalPass || reflectionTerms || sssTerms || !generation.HasBindlessPass ||
                         !generation.BindlessPSBytecode.IsValid())) {
            return nullptr;
        }
        const auto& layout = bindless ? generation.BindlessPipelineLayout
                                      : (skinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
        const auto& vsBytecode = skinned ? generation.SkinnedVSBytecode : generation.VSBytecode;
        if (skinned && !generation.HasSkinnedPass) return nullptr;
        if (!layout || !layout->IsValid() || !vsBytecode.IsValid()) return nullptr;
        if (normalPass && (!generation.HasNormalPass || !generation.NormalPSBytecode.IsValid())) return nullptr;
        if (sssTerms && (!generation.HasSSSTerms || (reflectionTerms ? !generation.ReflectionSSSPSBytecode.IsValid() : !generation.SSSPSBytecode.IsValid()))) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout.get();
        gfxDesc.Shaders = { vsBytecode, bindless ? generation.BindlessPSBytecode :
            (normalPass ? generation.NormalPSBytecode :
            (sssTerms && reflectionTerms) ? generation.ReflectionSSSPSBytecode :
            sssTerms ? generation.SSSPSBytecode :
            reflectionTerms ? generation.ReflectionPSBytecode : generation.PSBytecode) };

        ConfigureCustomRasterAndVertexInput(generation, cullMode, reverseWinding, skinned, gfxDesc);

        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
        gfxDesc.DepthStencil.DepthCompareOp = (normalPass || stage1DepthEqual) && !depthWrite
            ? nri::CompareOp::EQUAL
            : (!depthWrite && surfaceType < SurfaceType::Transparent
                ? nri::CompareOp::LESS_EQUAL
                : nri::CompareOp::LESS);
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;

        if (surfaceType == Kite::SurfaceType::Transparent) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::AlphaBlend() };
        } else if (surfaceType == Kite::SurfaceType::Additive) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Additive() };
        } else {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        }
        if ((reflectionTerms && !generation.HasReflectionTerms) || (sssTerms && !generation.HasSSSTerms)) return nullptr;
        if ((reflectionTerms || sssTerms) && normalPass) return nullptr;
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        if (reflectionTerms) {
            for (int i = 0; i < 2; ++i) {
                gfxDesc.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        if (sssTerms) {
            for (int i = 0; i < 3; ++i) {
                gfxDesc.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        gfxDesc.SampleCount = sampleCount;

        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* CreateCustomReceiverPrepPipeline(const CustomReadyGeneration& generation,
        nri::Format depthFormat, uint8_t sampleCount, CullMode cullMode,
        bool reverseWinding, bool skinned, bool bindless) {
        using namespace RHI;
        if (bindless && (skinned || !generation.HasBindlessReceiverPrepPass ||
                         !generation.BindlessReceiverPrepPSBytecode.IsValid())) {
            return nullptr;
        }
        if (!bindless && (!generation.HasReceiverPrepPass || !generation.ReceiverPrepPSBytecode.IsValid())) {
            return nullptr;
        }
        if (skinned && !generation.HasSkinnedPass) return nullptr;
        const auto& layout = bindless
            ? generation.BindlessReceiverPrepPipelineLayout
            : (skinned ? generation.SkinnedReceiverPrepPipelineLayout : generation.ReceiverPrepPipelineLayout);
        const auto& vsBytecode = skinned ? generation.SkinnedVSBytecode : generation.VSBytecode;
        if (!layout || !layout->IsValid() || !vsBytecode.IsValid()) {
            return nullptr;
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout.get();
        gfxDesc.Shaders = {
            vsBytecode,
            bindless ? generation.BindlessReceiverPrepPSBytecode : generation.ReceiverPrepPSBytecode
        };
        ConfigureCustomRasterAndVertexInput(generation, cullMode, reverseWinding, skinned, gfxDesc);
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT, nri::Format::R32_UINT };
        gfxDesc.SampleCount = sampleCount;
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* CreateCustomDepthOnlyPipeline(const CustomReadyGeneration& generation,
        nri::Format depthFormat, uint8_t sampleCount, SurfaceType surface, CullMode cullMode,
        bool reverseWinding, bool skinned, bool bindless) {
        using namespace RHI;
        if (skinned && !generation.HasSkinnedPass) return nullptr;
        const auto& vsBytecode = skinned ? generation.SkinnedVSBytecode : generation.VSBytecode;
        if (!vsBytecode.IsValid()) return nullptr;

        RHIGraphicsPipelineDesc gfxDesc;
        if (surface == SurfaceType::Cutout) {
            if (bindless && (skinned || !generation.HasBindlessDepthOnlyPass ||
                             !generation.BindlessDepthOnlyPSBytecode.IsValid())) {
                return nullptr;
            }
            if (!bindless && (!generation.HasDepthOnlyPass || !generation.DepthOnlyPSBytecode.IsValid())) {
                return nullptr;
            }
            const auto& layout = bindless
                ? generation.BindlessDepthOnlyPipelineLayout
                : (skinned ? generation.SkinnedDepthOnlyPipelineLayout : generation.DepthOnlyPipelineLayout);
            if (!layout || !layout->IsValid()) return nullptr;
            gfxDesc.Layout = layout.get();
            gfxDesc.Shaders = {
                vsBytecode,
                bindless ? generation.BindlessDepthOnlyPSBytecode : generation.DepthOnlyPSBytecode
            };
        } else {
            const auto& layout = bindless
                ? generation.BindlessPipelineLayout
                : (skinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
            if (!layout || !layout->IsValid()) return nullptr;
            gfxDesc.Layout = layout.get();
            gfxDesc.Shaders = { vsBytecode };
        }
        ConfigureCustomRasterAndVertexInput(generation, cullMode, reverseWinding, skinned, gfxDesc);
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.SampleCount = sampleCount;
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    nri::Pipeline* CreateCustomMaterialParticlePipeline(const CustomReadyGeneration& generation,
        VFXBlendMode blendMode, nri::Format colorFormat, nri::Format depthFormat,
        uint8_t sampleCount, bool reactivePass,
        VFXGeometryMode geometryMode, bool normalPass, CullMode cull, bool depthWrite,
        bool reflectionTerms, bool sssTerms, bool reverseWinding) {
        using namespace RHI;
        const RHIShaderBytecode* vsBytecode = nullptr;
        const RHIPipelineLayout* layout = nullptr;
        if (geometryMode == VFXGeometryMode::Ribbon) {
            if (!generation.HasParticleRibbonPass || !generation.ParticleRibbonPipelineLayout ||
                !generation.ParticleRibbonPipelineLayout->IsValid() || !generation.ParticleRibbonVSBytecode.IsValid()) {
                return nullptr;
            }
            vsBytecode = &generation.ParticleRibbonVSBytecode;
            layout = generation.ParticleRibbonPipelineLayout.get();
        } else if (geometryMode == VFXGeometryMode::Mesh) {
            if (!generation.HasParticleMeshPass || !generation.ParticleMeshPipelineLayout ||
                !generation.ParticleMeshPipelineLayout->IsValid() || !generation.ParticleMeshVSBytecode.IsValid()) {
                return nullptr;
            }
            vsBytecode = &generation.ParticleMeshVSBytecode;
            layout = generation.ParticleMeshPipelineLayout.get();
        } else {
            if (!generation.HasParticleBillboardPass || !generation.ParticleBillboardPipelineLayout ||
                !generation.ParticleBillboardPipelineLayout->IsValid() || !generation.ParticleBillboardVSBytecode.IsValid()) {
                return nullptr;
            }
            vsBytecode = &generation.ParticleBillboardVSBytecode;
            layout = generation.ParticleBillboardPipelineLayout.get();
        }
        const auto& psBytecode = normalPass
            ? generation.ParticleNormalPSBytecode
            : (reactivePass ? generation.ParticleReactivePSBytecode : generation.ParticlePSBytecode);
        if (!psBytecode.IsValid()) {
            return nullptr;
        }

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout;
        gfxDesc.Shaders = { *vsBytecode, psBytecode };

        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        if (geometryMode == VFXGeometryMode::Mesh) {
            if (cull == CullMode::Back) gfxDesc.Rasterizer.CullMode = nri::CullMode::BACK;
            else if (cull == CullMode::Front) gfxDesc.Rasterizer.CullMode = nri::CullMode::FRONT;
            else gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gfxDesc.Rasterizer.FrontCounterClockwise = !reverseWinding;
        } else {
            gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gfxDesc.Rasterizer.FrontCounterClockwise = false;
        }

        gfxDesc.DepthStencil.DepthTestEnable = true;
        if (normalPass) {
            gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
            gfxDesc.DepthStencil.DepthCompareOp = depthWrite ? nri::CompareOp::LESS : nri::CompareOp::LESS_EQUAL;
        } else {
            const bool writeDepth = !reactivePass && (blendMode == VFXBlendMode::Cutout || depthWrite);
            gfxDesc.DepthStencil.DepthWriteEnable = writeDepth;
            gfxDesc.DepthStencil.DepthCompareOp = (geometryMode == VFXGeometryMode::Mesh && writeDepth)
                ? nri::CompareOp::LESS
                : nri::CompareOp::LESS_EQUAL;
        }
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;

        RHIBlendAttachmentDesc blendDesc;
        if (normalPass) {
            blendDesc = RHIBlendAttachmentDesc::Opaque();
        } else if (reactivePass) {
            blendDesc.BlendEnabled = true;
            blendDesc.SrcColor = nri::BlendFactor::ONE;
            blendDesc.DstColor = nri::BlendFactor::ONE;
            blendDesc.ColorOp = nri::BlendOp::MAX;
            blendDesc.SrcAlpha = nri::BlendFactor::ONE;
            blendDesc.DstAlpha = nri::BlendFactor::ONE;
            blendDesc.AlphaOp = nri::BlendOp::MAX;
        } else {
            switch (blendMode) {
                case VFXBlendMode::Additive:
                    blendDesc = RHIBlendAttachmentDesc::Additive();
                    break;
                case VFXBlendMode::PremultipliedAlpha:
                    blendDesc = RHIBlendAttachmentDesc::PremultipliedAlpha();
                    break;
                case VFXBlendMode::Multiply:
                    blendDesc.BlendEnabled = true;
                    blendDesc.SrcColor = nri::BlendFactor::DST_COLOR;
                    blendDesc.DstColor = nri::BlendFactor::ZERO;
                    blendDesc.ColorOp = nri::BlendOp::ADD;
                    blendDesc.SrcAlpha = nri::BlendFactor::DST_ALPHA;
                    blendDesc.DstAlpha = nri::BlendFactor::ZERO;
                    blendDesc.AlphaOp = nri::BlendOp::ADD;
                    break;
                case VFXBlendMode::Cutout:
                    blendDesc = RHIBlendAttachmentDesc::Opaque();
                    break;
                case VFXBlendMode::AlphaBlend:
                default:
                    blendDesc = RHIBlendAttachmentDesc::AlphaBlend();
                    break;
            }
        }
        gfxDesc.ColorAttachments = { blendDesc };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        if (!normalPass && !reactivePass) {
            RHIBlendAttachmentDesc unusedMRT = RHIBlendAttachmentDesc::Opaque();
            unusedMRT.ColorWriteMask = nri::ColorWriteBits::NONE;
            if (reflectionTerms) {
                for (int i = 0; i < 2; ++i) {
                    gfxDesc.ColorAttachments.push_back(unusedMRT);
                    gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
                }
            }
            if (sssTerms) {
                for (int i = 0; i < 3; ++i) {
                    gfxDesc.ColorAttachments.push_back(unusedMRT);
                    gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
                }
            }
        }
        gfxDesc.SampleCount = sampleCount;
        // Billboard & Ribbon pull vertices purely from space7 StructuredBuffers;
        // 64B indexed mesh particles use the canonical RHIVertex3D input layout.
        gfxDesc.VertexInput = (geometryMode == VFXGeometryMode::Mesh)
            ? VertexLayoutContract::GetCanonicalVertexInputDesc()
            : RHIVertexInputDesc{};
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    CustomProgramCache::CustomProgramCache() {
        m_CandidateBuilder = [this](const CustomProgramKey& key, const std::string& fingerprint) {
            return DefaultBuildCandidate(key, fingerprint);
        };
    }

    std::string CustomProgramCache::ComputeFingerprint(const std::filesystem::path& shaderPath,
        const std::vector<std::filesystem::path>& observedDependencies) {
        std::error_code ec;
        const bool looseSource = std::filesystem::is_regular_file(shaderPath, ec);
        if (!looseSource && !FileSystem::Exists(shaderPath)) {
            return "";
        }

        auto dependencies = looseSource ? RHI::RHIShaderCompiler::ExtractIncludeDependencies(shaderPath)
                                        : std::vector<std::filesystem::path>{};
        dependencies.insert(dependencies.end(),observedDependencies.begin(),observedDependencies.end());
        dependencies.push_back(shaderPath);
        std::sort(dependencies.begin(),dependencies.end());
        dependencies.erase(std::unique(dependencies.begin(),dependencies.end()),dependencies.end());
        // Include identities and contents, so same-size edits and include removal invalidate.
        uint64_t hash = 14695981039346656037ull;
        for (const auto& dependency : dependencies) {
            const auto identity=PathToUtf8(std::filesystem::absolute(dependency,ec).lexically_normal());
            for (unsigned char c : identity) { hash^=c; hash*=1099511628211ull; }
            if (!FileSystem::Exists(dependency)) { hash^=0xfe; hash*=1099511628211ull; continue; }
            const auto bytes = FileSystem::ReadBinaryFile(dependency);
            if (dependency == shaderPath && bytes.empty()) return "";
            for (auto byte : bytes) { hash^=byte; hash*=1099511628211ull; }
            hash^=0xff; hash*=1099511628211ull;
        }
        return std::to_string(hash);
    }

    std::string CustomProgramCache::ComputeFingerprint(const CustomProgramKey& key) const {
        if (key.ShaderPath.empty()) return "";
        const std::filesystem::path shaderPath = PathFromUtf8(key.ShaderPath);
        const ProgramEntry* entry = FindEntry(key);
        const uint64_t srcGen = FileSystem::GetSourceGeneration();
        const uint64_t globalRev = FileSystem::GetContentRevision();

        auto collectMatched = [&](const CachedFingerprintRecord& record) -> bool {
            if (record.SourceGeneration != srcGen) return false;
            const bool globalChanged = record.GlobalContentRevision != globalRev;
            if (entry) {
                for (const auto& obs : entry->Dependencies) {
                    const std::string obsId = PathToUtf8(std::filesystem::absolute(obs).lexically_normal());
                    const bool known = std::any_of(record.Dependencies.begin(), record.Dependencies.end(),
                        [&](const CachedFingerprintDep& dep) { return dep.Identity == obsId; });
                    if (!known) return false;
                }
            }
            for (const auto& dep : record.Dependencies) {
                const auto stat = FileSystem::StatFile(dep.Path);
                if (stat.Exists != dep.Stat.Exists ||
                    stat.IsRegularFile != dep.Stat.IsRegularFile ||
                    stat.Size != dep.Stat.Size ||
                    stat.LastWriteTicks != dep.Stat.LastWriteTicks) {
                    return false;
                }
                if (globalChanged && stat.WriteRevision != dep.Stat.WriteRevision) {
                    return false;
                }
            }
            return true;
        };

        if (const auto cached = m_FingerprintCache.find(key); cached != m_FingerprintCache.end()) {
            if (collectMatched(cached->second)) {
                cached->second.GlobalContentRevision = globalRev;
                return cached->second.Fingerprint;
            }
        }

        ++m_FingerprintScanCount;
        std::error_code ec;
        const auto mainStat = FileSystem::StatFile(shaderPath);
        const bool looseSource = mainStat.Exists && mainStat.IsRegularFile &&
            (!FileSystem::HasMountedPackage() || std::filesystem::is_regular_file(shaderPath, ec));
        std::vector<std::filesystem::path> rawDeps = looseSource
            ? RHI::RHIShaderCompiler::ExtractIncludeDependencies(shaderPath)
            : std::vector<std::filesystem::path>{};
        if (entry) {
            rawDeps.insert(rawDeps.end(), entry->Dependencies.begin(), entry->Dependencies.end());
        }
        rawDeps.push_back(shaderPath);

        struct CandidateDep {
            std::filesystem::path Path;
            std::string Identity;
        };
        std::vector<CandidateDep> ordered;
        ordered.reserve(rawDeps.size());
        for (const auto& dep : rawDeps) {
            ordered.push_back({dep, PathToUtf8(std::filesystem::absolute(dep, ec).lexically_normal())});
        }
        std::sort(ordered.begin(), ordered.end(),
            [](const CandidateDep& a, const CandidateDep& b) { return a.Identity < b.Identity; });
        ordered.erase(std::unique(ordered.begin(), ordered.end(),
            [](const CandidateDep& a, const CandidateDep& b) { return a.Identity == b.Identity; }), ordered.end());

        const std::string mainIdentity = PathToUtf8(std::filesystem::absolute(shaderPath, ec).lexically_normal());
        CachedFingerprintRecord record;
        record.SourceGeneration = srcGen;
        record.GlobalContentRevision = globalRev;
        record.Dependencies.reserve(ordered.size());

        bool mainMissingOrEmpty = false;
        uint64_t hash = 14695981039346656037ull;
        auto mixValue = [&hash](const void* ptr, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(ptr);
            for (size_t i = 0; i < size; ++i) {
                hash ^= bytes[i];
                hash *= 1099511628211ull;
            }
        };
        mixValue(&srcGen, sizeof(srcGen));

        for (const auto& cand : ordered) {
            CachedFingerprintDep depRecord;
            depRecord.Path = cand.Path;
            depRecord.Identity = cand.Identity;
            depRecord.Stat = FileSystem::StatFile(cand.Path);
            depRecord.LooseFile = depRecord.Stat.IsRegularFile;
            if (cand.Identity == mainIdentity && (!depRecord.Stat.Exists || !depRecord.Stat.IsRegularFile || depRecord.Stat.Size == 0)) {
                mainMissingOrEmpty = true;
            }
            mixValue(cand.Identity.data(), cand.Identity.size());
            mixValue(&depRecord.Stat.Exists, sizeof(depRecord.Stat.Exists));
            mixValue(&depRecord.Stat.IsRegularFile, sizeof(depRecord.Stat.IsRegularFile));
            mixValue(&depRecord.Stat.Size, sizeof(depRecord.Stat.Size));
            mixValue(&depRecord.Stat.LastWriteTicks, sizeof(depRecord.Stat.LastWriteTicks));
            mixValue(&depRecord.Stat.WriteRevision, sizeof(depRecord.Stat.WriteRevision));
            record.Dependencies.push_back(std::move(depRecord));
        }

        if (mainMissingOrEmpty) {
            record.Fingerprint.clear();
        } else {
            std::ostringstream oss;
            oss << std::hex << hash;
            record.Fingerprint = oss.str();
        }
        m_FingerprintCache.insert_or_assign(key, std::move(record));
        return m_FingerprintCache.at(key).Fingerprint;
    }

    CustomProgramKey CustomProgramCache::MakeProgramKey(const std::string& rawShaderPath, RHI::RHIType backend) {
        CustomProgramKey key;
        key.ShaderPath = rawShaderPath.empty()
            ? std::string{}
            : PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(rawShaderPath)).lexically_normal());
        key.Backend = backend;
        return key;
    }

    SelectedProgram CustomProgramCache::SelectDrawProgram(
        const std::string& rawShaderPath,
        RHI::RHIType backend,
        std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash>& frameFingerprints,
        CustomProgramKey* outKey)
    {
        CustomProgramKey key = MakeProgramKey(rawShaderPath, backend);
        auto [fingerprintIt, inserted] = frameFingerprints.try_emplace(key);
        if (inserted && !key.ShaderPath.empty()) {
            fingerprintIt->second = ComputeFingerprint(key);
        }
        const std::string fp = fingerprintIt->second;
        SelectedProgram selected = SelectProgram(true, key.ShaderPath, key, fp);
        if (const auto* updatedEntry = FindEntry(key)) {
            fingerprintIt->second = updatedEntry->LastAttemptFingerprint;
        }
        if (outKey) {
            *outKey = std::move(key);
        }
        return selected;
    }

    ProgramEntry& CustomProgramCache::RefreshEntry(const CustomProgramKey& key, const std::string& fingerprint) {
        auto& entry = m_Entries[key];

        // Unchanged fingerprint suppresses duplicate compilation and duplicate diagnostic logging
        if (!fingerprint.empty() && fingerprint == entry.LastAttemptFingerprint) {
            return entry;
        }

        if (!m_CandidateBuilder) {
            entry.Diagnostic = "No candidate builder configured.";
            return entry;
        }

        CandidateBuildResult candidate = m_CandidateBuilder(key, fingerprint);
        entry.LastAttemptFingerprint = fingerprint;
        if (!candidate.Dependencies.empty()) {
            entry.Dependencies=std::move(candidate.Dependencies);
            entry.LastAttemptFingerprint=ComputeFingerprint(key);
        }

        if (candidate.Success && candidate.Generation) {
            if (candidate.Generation->GenerationID == 0) {
                candidate.Generation->GenerationID = AllocateGenerationID();
            }
            candidate.Generation->DependencyFingerprint = fingerprint;
            entry.ReadyGeneration = candidate.Generation;
            entry.Diagnostic.clear();
        } else {
            entry.Diagnostic = candidate.Diagnostic.empty() ? "Shader compilation or layout creation failed." : candidate.Diagnostic;
            // Retain last known good readyGeneration!
        }

        return entry;
    }

    SelectedProgram CustomProgramCache::SelectProgram(
        bool useCustomShader,
        const std::string& shaderPath,
        const CustomProgramKey& key,
        const std::string& fingerprint)
    {
        if (!useCustomShader) {
            return SelectedProgram{ ProgramSelectionKind::BuiltIn, nullptr, "" };
        }

        if (shaderPath.empty()) {
            return SelectedProgram{ ProgramSelectionKind::BuiltIn, nullptr, "Custom shader enabled but no shader path specified." };
        }

        if (fingerprint.empty())
            return {ProgramSelectionKind::BuiltIn,nullptr,"Custom shader is missing or unreadable: "+shaderPath};
        RefreshEntry(key, fingerprint);

        auto it = m_Entries.find(key);
        if (it != m_Entries.end() && it->second.ReadyGeneration) {
            return SelectedProgram{ ProgramSelectionKind::Custom, it->second.ReadyGeneration, it->second.Diagnostic };
        }

        std::string diag = (it != m_Entries.end()) ? it->second.Diagnostic : "Shader not compiled.";
        return SelectedProgram{ ProgramSelectionKind::BuiltIn, nullptr, diag };
    }

    const ProgramEntry* CustomProgramCache::FindEntry(const CustomProgramKey& key) const {
        auto it = m_Entries.find(key);
        if (it != m_Entries.end()) return &it->second;
        return nullptr;
    }

    struct MaterialGraphCacheEntry {
        std::string LastAttemptFingerprint;
        uint64_t LastIdentity = 0;
        uint64_t LastDeviceEpoch = 0;
        std::unique_ptr<MaterialGraphRuntime> Runtime;
        std::shared_ptr<const MaterialGraphReadyGeneration> ReadyGeneration;
        std::string Diagnostic;
        std::vector<std::filesystem::path> Dependencies;
    };

    void CustomProgramCache::Clear() {
        m_Entries.clear();
        m_MaterialGraphEntries.clear();
        m_PublishedGraphOverrides.clear();
        m_FingerprintCache.clear();
        m_FingerprintScanCount = 0;
    }

    void CustomProgramCache::SetPublishedMaterialGraph(const std::string& rawAssetPath, const MaterialGraphDocument& document) {
        const CustomProgramKey baseKey = MakeProgramKey(rawAssetPath, RHI::RHIType::None);
        if (baseKey.ShaderPath.empty()) return;
        const uint64_t rev = m_NextPublishedGraphRevision++;
        m_PublishedGraphOverrides.insert_or_assign(baseKey.ShaderPath, PublishedMaterialGraphOverride{document, rev});
        for (const RHI::RHIType backend : {RHI::RHIType::Direct3D12, RHI::RHIType::Vulkan, RHI::RHIType::None}) {
            const auto it = m_MaterialGraphEntries.find(MakeProgramKey(rawAssetPath, backend));
            if (it != m_MaterialGraphEntries.end() && it->second) {
                it->second->LastAttemptFingerprint.clear();
            }
        }
    }

    void CustomProgramCache::ClearPublishedMaterialGraph(const std::string& rawAssetPath) {
        const CustomProgramKey baseKey = MakeProgramKey(rawAssetPath, RHI::RHIType::None);
        if (baseKey.ShaderPath.empty()) return;
        m_PublishedGraphOverrides.erase(baseKey.ShaderPath);
        for (const RHI::RHIType backend : {RHI::RHIType::Direct3D12, RHI::RHIType::Vulkan, RHI::RHIType::None}) {
            const auto it = m_MaterialGraphEntries.find(MakeProgramKey(rawAssetPath, backend));
            if (it != m_MaterialGraphEntries.end() && it->second) {
                it->second->LastAttemptFingerprint.clear();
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
        std::unordered_map<std::string, std::string>& frameFingerprints)
    {
        if (rawAssetPath.empty()) {
            return SelectedMaterialGraph{ nullptr, "Material graph enabled but no asset path specified." };
        }
        const CustomProgramKey key = MakeProgramKey(rawAssetPath, device.GetBackend());
        auto& entryPtr = m_MaterialGraphEntries[key];
        if (!entryPtr) entryPtr = std::make_shared<MaterialGraphCacheEntry>();
        auto& entry = *entryPtr;

        const auto resolvedNative = FileSystem::ResolveAssetPath(PathFromUtf8(key.ShaderPath));
        const auto publishedIt = m_PublishedGraphOverrides.find(key.ShaderPath);
        const bool hasPublished = (publishedIt != m_PublishedGraphOverrides.end());

        auto [fpIt, inserted] = frameFingerprints.try_emplace(key.ShaderPath);
        if (inserted) {
            if (hasPublished) {
                fpIt->second = "published:" + std::to_string(publishedIt->second.Revision);
                if (!entry.Dependencies.empty()) {
                    fpIt->second += ":" + ComputeFingerprint(entry.Dependencies.front(), entry.Dependencies);
                }
            } else {
                fpIt->second = ComputeFingerprint(resolvedNative, entry.Dependencies);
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
            } else {
                const std::string source = FileSystem::ReadTextFile(resolvedNative);
                if (MaterialGraphSession::InspectMaterialAssetSource(source) != MaterialAssetFormat::Graph) {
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
                MaterialGraphTarget target;
                target.Backend = device.GetBackend();
                target.Native = (target.Backend == RHI::RHIType::Direct3D12 || target.Backend == RHI::RHIType::Vulkan);
                target.Format = (target.Backend == RHI::RHIType::Vulkan)
                    ? RHI::RHIShaderFormat::SPIRV
                    : RHI::RHIShaderFormat::DXIL;
                if (!entry.Runtime || entry.LastIdentity != doc.Identity) {
                    entry.Runtime = std::make_unique<MaterialGraphRuntime>(doc.Identity, target);
                    entry.LastIdentity = doc.Identity;
                }
                if (entry.Runtime->Reload(doc)) {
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
                    } else {
                        entry.LastAttemptFingerprint = ComputeFingerprint(resolvedNative, entry.Dependencies);
                    }
                    fpIt->second = entry.LastAttemptFingerprint;
                } else {
                    const auto& err = entry.Runtime->Diagnostic();
                    entry.Diagnostic = err.Code.empty() ? "Material graph compilation failed." : (err.Code + ": " + err.Message);
                }
            }
        }

        const auto ready = (entry.ReadyGeneration && entry.ReadyGeneration->DeviceEpoch == epoch)
            ? entry.ReadyGeneration : nullptr;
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
