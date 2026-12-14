#include "CustomMaterialProgramInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;

    namespace {
        uint64_t MakeCustomPipelineVariantKey(uint8_t kind, std::initializer_list<uint64_t> fields) {
            uint64_t key = 0xcbf29ce484222325ULL;
            RHI::HashCombine64(key, static_cast<uint64_t>(kind));
            for (const uint64_t f : fields) {
                RHI::HashCombine64(key, f);
            }
            return key;
        }

        nri::Pipeline* LookupCachedCustomGraphicsPipeline(const CustomReadyGeneration& generation, uint64_t variantKey) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanCreateResources()) return nullptr;
            const uint64_t epoch = device.GetEpoch();
            uint64_t psoHash = 0ull;
            bool found = false;
            {
                std::lock_guard lock(generation.CachedGraphicsPipelineMutex);
                if (generation.CachedGraphicsPipelineEpoch != epoch) {
                    generation.CachedGraphicsPipelineHashes.clear();
                    generation.CachedGraphicsPipelineEpoch = epoch;
                    return nullptr;
                }
                const auto it = generation.CachedGraphicsPipelineHashes.find(variantKey);
                if (it != generation.CachedGraphicsPipelineHashes.end()) {
                    psoHash = it->second;
                    found = true;
                }
            }
            if (!found) return nullptr;
            return RHI::RHIPipelineCache::Get().FindCachedGraphicsPipeline(psoHash);
        }

        void StoreCachedCustomGraphicsPipeline(const CustomReadyGeneration& generation, uint64_t variantKey, uint64_t psoHash) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanCreateResources()) return;
            const uint64_t epoch = device.GetEpoch();
            std::lock_guard lock(generation.CachedGraphicsPipelineMutex);
            if (generation.CachedGraphicsPipelineEpoch != epoch) {
                generation.CachedGraphicsPipelineHashes.clear();
                generation.CachedGraphicsPipelineEpoch = epoch;
            }
            generation.CachedGraphicsPipelineHashes[variantKey] = psoHash;
        }
    } // namespace

    nri::Pipeline* CreateCustomMaterialPipeline(const CustomReadyGeneration& generation,
        nri::Format colorFormat, nri::Format depthFormat, uint8_t sampleCount,
        SurfaceType surfaceType, CullMode cullMode, bool depthWrite, bool normalPass, bool reflectionTerms,
        bool reverseWinding, bool sssTerms, bool skinned, bool bindless, bool stage1DepthEqual,
        bool indirectInstanceStream) {
        using namespace RHI;
        if (bindless && (skinned || !generation.HasBindlessPass)) {
            return nullptr;
        }
        if (indirectInstanceStream && (!bindless || !generation.HasBindlessIndirectVS ||
                                       !generation.BindlessIndirectVSBytecode.IsValid())) {
            return nullptr;
        }
        const auto& layout = bindless ? generation.BindlessPipelineLayout
                                      : (skinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
        const auto& vsBytecode = bindless
            ? (indirectInstanceStream
                ? generation.BindlessIndirectVSBytecode
                : (generation.BindlessVSBytecode.IsValid() ? generation.BindlessVSBytecode : generation.VSBytecode))
            : (skinned ? generation.SkinnedVSBytecode : generation.VSBytecode);
        if (skinned && !generation.HasSkinnedPass) return nullptr;
        if (!layout || !layout->IsValid() || !vsBytecode.IsValid()) return nullptr;
        if ((reflectionTerms || sssTerms) && normalPass) return nullptr;
        if (bindless) {
            if (normalPass && (!generation.HasBindlessNormalPass || !generation.BindlessNormalPSBytecode.IsValid())) return nullptr;
            if (sssTerms && (!generation.HasBindlessSSSTerms ||
                             (reflectionTerms ? !generation.BindlessReflectionSSSPSBytecode.IsValid()
                                              : !generation.BindlessSSSPSBytecode.IsValid()))) {
                return nullptr;
            }
            if (reflectionTerms && !sssTerms && (!generation.HasBindlessReflectionTerms || !generation.BindlessReflectionPSBytecode.IsValid())) {
                return nullptr;
            }
            if (!normalPass && !reflectionTerms && !sssTerms && !generation.BindlessPSBytecode.IsValid()) {
                return nullptr;
            }
        } else {
            if (normalPass && (!generation.HasNormalPass || !generation.NormalPSBytecode.IsValid())) return nullptr;
            if (sssTerms && (!generation.HasSSSTerms || (reflectionTerms ? !generation.ReflectionSSSPSBytecode.IsValid() : !generation.SSSPSBytecode.IsValid()))) {
                return nullptr;
            }
            if ((reflectionTerms && !generation.HasReflectionTerms) || (sssTerms && !generation.HasSSSTerms)) return nullptr;
        }

        const uint64_t variantKey = MakeCustomPipelineVariantKey(0u, {
            static_cast<uint64_t>(colorFormat),
            static_cast<uint64_t>(depthFormat),
            static_cast<uint64_t>(sampleCount),
            static_cast<uint64_t>(surfaceType),
            static_cast<uint64_t>(cullMode),
            depthWrite ? 1ull : 0ull,
            normalPass ? 1ull : 0ull,
            reflectionTerms ? 1ull : 0ull,
            reverseWinding ? 1ull : 0ull,
            sssTerms ? 1ull : 0ull,
            skinned ? 1ull : 0ull,
            bindless ? 1ull : 0ull,
            stage1DepthEqual ? 1ull : 0ull,
            indirectInstanceStream ? 1ull : 0ull
        });
        if (nri::Pipeline* cached = LookupCachedCustomGraphicsPipeline(generation, variantKey)) {
            return cached;
        }

        const auto& psBytecode = bindless
            ? (normalPass ? generation.BindlessNormalPSBytecode
                : (sssTerms && reflectionTerms) ? generation.BindlessReflectionSSSPSBytecode
                : sssTerms ? generation.BindlessSSSPSBytecode
                : reflectionTerms ? generation.BindlessReflectionPSBytecode
                : generation.BindlessPSBytecode)
            : (normalPass ? generation.NormalPSBytecode
                : (sssTerms && reflectionTerms) ? generation.ReflectionSSSPSBytecode
                : sssTerms ? generation.SSSPSBytecode
                : reflectionTerms ? generation.ReflectionPSBytecode
                : generation.PSBytecode);
        (void)vsBytecode.GetBytecodeHash();
        (void)psBytecode.GetBytecodeHash();

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout.get();
        gfxDesc.Shaders = { vsBytecode, psBytecode };

        ConfigureCustomRasterAndVertexInput(generation, cullMode, reverseWinding, skinned, gfxDesc, indirectInstanceStream);

        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
        gfxDesc.DepthStencil.DepthCompareOp = (normalPass || stage1DepthEqual) && !depthWrite
            ? nri::CompareOp::EQUAL
            : (!depthWrite && surfaceType < SurfaceType::Transparent
                ? nri::CompareOp::GREATER_EQUAL
                : nri::CompareOp::GREATER);
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;

        if (surfaceType == Kite::SurfaceType::Transparent) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::AlphaBlend() };
        } else if (surfaceType == Kite::SurfaceType::Additive) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Additive() };
        } else {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        }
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

        const uint64_t psoHash = ComputeGraphicsPipelineHash(gfxDesc);
        nri::Pipeline* pipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (pipeline) {
            StoreCachedCustomGraphicsPipeline(generation, variantKey, psoHash);
        }
        return pipeline;
    }

    nri::Pipeline* CreateCustomReceiverPrepPipeline(const CustomReadyGeneration& generation,
        nri::Format depthFormat, uint8_t sampleCount, CullMode cullMode,
        bool reverseWinding, bool skinned, bool bindless, bool indirectInstanceStream) {
        using namespace RHI;
        if (bindless && (skinned || !generation.HasBindlessReceiverPrepPass ||
                         !generation.BindlessReceiverPrepPSBytecode.IsValid())) {
            return nullptr;
        }
        if (indirectInstanceStream && (!bindless || !generation.HasBindlessIndirectVS ||
                                       !generation.BindlessIndirectVSBytecode.IsValid())) {
            return nullptr;
        }
        if (!bindless && (!generation.HasReceiverPrepPass || !generation.ReceiverPrepPSBytecode.IsValid())) {
            return nullptr;
        }
        if (skinned && !generation.HasSkinnedPass) return nullptr;
        const auto& layout = bindless
            ? generation.BindlessReceiverPrepPipelineLayout
            : (skinned ? generation.SkinnedReceiverPrepPipelineLayout : generation.ReceiverPrepPipelineLayout);
        const auto& vsBytecode = bindless
            ? (indirectInstanceStream
                ? generation.BindlessIndirectVSBytecode
                : (generation.BindlessVSBytecode.IsValid() ? generation.BindlessVSBytecode : generation.VSBytecode))
            : (skinned ? generation.SkinnedVSBytecode : generation.VSBytecode);
        if (!layout || !layout->IsValid() || !vsBytecode.IsValid()) {
            return nullptr;
        }
        const uint64_t variantKey = MakeCustomPipelineVariantKey(1u, {
            static_cast<uint64_t>(depthFormat),
            static_cast<uint64_t>(sampleCount),
            static_cast<uint64_t>(cullMode),
            reverseWinding ? 1ull : 0ull,
            skinned ? 1ull : 0ull,
            bindless ? 1ull : 0ull,
            indirectInstanceStream ? 1ull : 0ull
        });
        if (nri::Pipeline* cached = LookupCachedCustomGraphicsPipeline(generation, variantKey)) {
            return cached;
        }
        const auto& psBytecode = bindless ? generation.BindlessReceiverPrepPSBytecode : generation.ReceiverPrepPSBytecode;
        (void)vsBytecode.GetBytecodeHash();
        (void)psBytecode.GetBytecodeHash();

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout.get();
        gfxDesc.Shaders = { vsBytecode, psBytecode };
        ConfigureCustomRasterAndVertexInput(generation, cullMode, reverseWinding, skinned, gfxDesc, indirectInstanceStream);
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT, nri::Format::R32_UINT };
        gfxDesc.SampleCount = sampleCount;

        const uint64_t psoHash = ComputeGraphicsPipelineHash(gfxDesc);
        nri::Pipeline* pipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (pipeline) {
            StoreCachedCustomGraphicsPipeline(generation, variantKey, psoHash);
        }
        return pipeline;
    }

    nri::Pipeline* CreateCustomDepthOnlyPipeline(const CustomReadyGeneration& generation,
        nri::Format depthFormat, uint8_t sampleCount, SurfaceType surface, CullMode cullMode,
        bool reverseWinding, bool skinned, bool bindless, bool indirectInstanceStream) {
        using namespace RHI;
        if (skinned && !generation.HasSkinnedPass) return nullptr;
        if (indirectInstanceStream && (!bindless || !generation.HasBindlessIndirectVS ||
                                       !generation.BindlessIndirectVSBytecode.IsValid())) {
            return nullptr;
        }
        const auto& vsBytecode = bindless
            ? (indirectInstanceStream
                ? generation.BindlessIndirectVSBytecode
                : (generation.BindlessVSBytecode.IsValid() ? generation.BindlessVSBytecode : generation.VSBytecode))
            : (skinned ? generation.SkinnedVSBytecode : generation.VSBytecode);
        if (!vsBytecode.IsValid()) return nullptr;

        const bool isCutout = (surface == SurfaceType::Cutout);
        const auto& layout = isCutout
            ? (bindless ? generation.BindlessDepthOnlyPipelineLayout
                        : (skinned ? generation.SkinnedDepthOnlyPipelineLayout : generation.DepthOnlyPipelineLayout))
            : (bindless ? generation.BindlessPipelineLayout
                        : (skinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout));
        if (!layout || !layout->IsValid()) return nullptr;

        const RHIShaderBytecode* psBytecode = nullptr;
        if (isCutout) {
            if (bindless && (skinned || !generation.HasBindlessDepthOnlyPass ||
                             !generation.BindlessDepthOnlyPSBytecode.IsValid())) {
                return nullptr;
            }
            if (!bindless && (!generation.HasDepthOnlyPass || !generation.DepthOnlyPSBytecode.IsValid())) {
                return nullptr;
            }
            psBytecode = bindless ? &generation.BindlessDepthOnlyPSBytecode : &generation.DepthOnlyPSBytecode;
        }

        const uint64_t variantKey = MakeCustomPipelineVariantKey(2u, {
            static_cast<uint64_t>(depthFormat),
            static_cast<uint64_t>(sampleCount),
            static_cast<uint64_t>(surface),
            static_cast<uint64_t>(cullMode),
            reverseWinding ? 1ull : 0ull,
            skinned ? 1ull : 0ull,
            bindless ? 1ull : 0ull,
            indirectInstanceStream ? 1ull : 0ull
        });
        if (nri::Pipeline* cached = LookupCachedCustomGraphicsPipeline(generation, variantKey)) {
            return cached;
        }

        (void)vsBytecode.GetBytecodeHash();
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = layout.get();
        if (psBytecode) {
            (void)psBytecode->GetBytecodeHash();
            gfxDesc.Shaders = { vsBytecode, *psBytecode };
        } else {
            gfxDesc.Shaders = { vsBytecode };
        }
        ConfigureCustomRasterAndVertexInput(generation, cullMode, reverseWinding, skinned, gfxDesc, indirectInstanceStream);
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;
        gfxDesc.SampleCount = sampleCount;

        const uint64_t psoHash = ComputeGraphicsPipelineHash(gfxDesc);
        nri::Pipeline* pipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (pipeline) {
            StoreCachedCustomGraphicsPipeline(generation, variantKey, psoHash);
        }
        return pipeline;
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

        const uint64_t variantKey = MakeCustomPipelineVariantKey(3u, {
            static_cast<uint64_t>(blendMode),
            static_cast<uint64_t>(colorFormat),
            static_cast<uint64_t>(depthFormat),
            static_cast<uint64_t>(sampleCount),
            reactivePass ? 1ull : 0ull,
            static_cast<uint64_t>(geometryMode),
            normalPass ? 1ull : 0ull,
            static_cast<uint64_t>(cull),
            depthWrite ? 1ull : 0ull,
            reflectionTerms ? 1ull : 0ull,
            sssTerms ? 1ull : 0ull,
            reverseWinding ? 1ull : 0ull
        });
        if (nri::Pipeline* cached = LookupCachedCustomGraphicsPipeline(generation, variantKey)) {
            return cached;
        }

        (void)vsBytecode->GetBytecodeHash();
        (void)psBytecode.GetBytecodeHash();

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
            gfxDesc.DepthStencil.DepthCompareOp = depthWrite ? nri::CompareOp::GREATER : nri::CompareOp::GREATER_EQUAL;
        } else {
            const bool writeDepth = !reactivePass && (blendMode == VFXBlendMode::Cutout || depthWrite);
            gfxDesc.DepthStencil.DepthWriteEnable = writeDepth;
            gfxDesc.DepthStencil.DepthCompareOp = (geometryMode == VFXGeometryMode::Mesh && writeDepth)
                ? nri::CompareOp::GREATER
                : nri::CompareOp::GREATER_EQUAL;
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
        const uint64_t psoHash = ComputeGraphicsPipelineHash(gfxDesc);
        nri::Pipeline* pipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (pipeline) {
            StoreCachedCustomGraphicsPipeline(generation, variantKey, psoHash);
        }
        return pipeline;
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
        if (rawShaderPath.empty()) {
            key.ShaderPath = {};
        } else if (rawShaderPath.starts_with("builtin://")) {
            key.ShaderPath = rawShaderPath;
        } else {
            key.ShaderPath = PathToUtf8(FileSystem::ResolveAssetPath(PathFromUtf8(rawShaderPath)).lexically_normal());
        }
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

} // namespace Kite
