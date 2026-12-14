#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/MaterialBindingPlan.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/CustomShaderInterface.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <functional>
#include <atomic>
#include <mutex>
#include <filesystem>

namespace Kite {

    struct MaterialGraphReadyGeneration;
    struct MaterialGraphCacheEntry;
    struct PendingAsyncMaterialCompile;
    class MaterialGraphRuntime;

    struct AsyncMaterialCompileStats {
        uint64_t QueuedCount = 0;
        uint64_t CompletedCount = 0;
        uint64_t FailedCount = 0;
        uint64_t PlaceholderReturns = 0;
        uint64_t InFlightCount = 0;
    };

    struct CustomProgramKey {
        std::string ShaderPath;
        std::string EntryPointVS = "VSMain";
        std::string EntryPointPS = "PSMain";
        RHI::RHIType Backend = RHI::RHIType::Direct3D12;
        uint32_t InterfaceRevision = 1;
        std::string PermutationKey;

        bool operator==(const CustomProgramKey& other) const = default;
    };

    struct CustomProgramKeyHash {
        size_t operator()(const CustomProgramKey& k) const noexcept {
            size_t h = std::hash<std::string>{}(k.ShaderPath);
            h ^= std::hash<std::string>{}(k.EntryPointVS) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<std::string>{}(k.EntryPointPS) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<int>{}(static_cast<int>(k.Backend)) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(k.InterfaceRevision) + 0x9e3779b9 + (h << 6) + (h >> 2);
            if (!k.PermutationKey.empty()) {
                h ^= std::hash<std::string>{}(k.PermutationKey) + 0x9e3779b9 + (h << 6) + (h >> 2);
            }
            return h;
        }
    };

    struct CustomReadyGeneration {
        uint64_t GenerationID = 0;
        std::string DependencyFingerprint;
        MaterialBindingPlan BindingPlan;
        RHI::RHIShaderBytecode VSBytecode;
        RHI::RHIShaderBytecode SkinnedVSBytecode;
        RHI::RHIShaderBytecode ParticleBillboardVSBytecode;
        RHI::RHIShaderBytecode ParticleRibbonVSBytecode;
        RHI::RHIShaderBytecode ParticleMeshVSBytecode;
        RHI::RHIShaderBytecode PSBytecode;
        RHI::RHIShaderBytecode NormalPSBytecode;
        RHI::RHIShaderBytecode ReflectionPSBytecode;
        RHI::RHIShaderBytecode SSSPSBytecode;
        RHI::RHIShaderBytecode ReflectionSSSPSBytecode;
        RHI::RHIShaderBytecode ParticlePSBytecode;
        RHI::RHIShaderBytecode ParticleReactivePSBytecode;
        RHI::RHIShaderBytecode ParticleNormalPSBytecode;
        bool HasNormalPass = false;
        bool HasReflectionTerms = false;
        bool HasSSSTerms = false;
        bool HasSkinnedPass = false;
        bool HasParticleBillboardPass = false;
        bool HasParticleRibbonPass = false;
        bool HasParticleMeshPass = false;
        bool HasParticleNormalPass = false;
        RHI::RHIShaderReflection Reflection;
        RHI::RHIShaderReflection ParticleBillboardReflection;
        RHI::RHIShaderReflection ParticleRibbonReflection;
        RHI::RHIShaderReflection ParticleMeshReflection;
        // Own range storage referenced by the native layout's descriptor descriptions.
        RHI::RHIAutoPipelineLayout LayoutDescription;
        RHI::RHIAutoPipelineLayout SkinnedLayoutDescription;
        RHI::RHIAutoPipelineLayout ParticleBillboardLayoutDescription;
        RHI::RHIAutoPipelineLayout ParticleRibbonLayoutDescription;
        RHI::RHIAutoPipelineLayout ParticleMeshLayoutDescription;

        // Shared ownership of pipeline layout if backend device is active
        std::shared_ptr<RHI::RHIPipelineLayout> PipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> SkinnedPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> ParticleBillboardPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> ParticleRibbonPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> ParticleMeshPipelineLayout;

        // M23-G3.2: Validated space9 bindless MaterialGraph variant
        RHI::RHIShaderBytecode BindlessVSBytecode;
        RHI::RHIShaderBytecode BindlessIndirectVSBytecode;
        RHI::RHIShaderBytecode BindlessPSBytecode;
        RHI::RHIShaderBytecode BindlessNormalPSBytecode;
        RHI::RHIShaderBytecode BindlessReflectionPSBytecode;
        RHI::RHIShaderBytecode BindlessSSSPSBytecode;
        RHI::RHIShaderBytecode BindlessReflectionSSSPSBytecode;
        bool HasBindlessPass = false;
        bool HasBindlessIndirectVS = false;
        bool HasBindlessNormalPass = false;
        bool HasBindlessReflectionTerms = false;
        bool HasBindlessSSSTerms = false;
        bool HasBindlessReflectionSSSTerms = false;
        uint32_t BindlessTextureCount = 0u;
        uint32_t BindlessMinRequiredTier = 1u;
        uint64_t BindlessInitGeneration = 0ull;
        uint32_t BindlessParamPayloadBytes = 64u;
        std::vector<MaterialHLSLParamField> BindlessParamLayout;
        RHI::RHIShaderReflection BindlessReflection;
        RHI::RHIAutoPipelineLayout BindlessLayoutDescription;
        std::shared_ptr<RHI::RHIPipelineLayout> BindlessPipelineLayout;

        // M24-C1.1: Stage 1 Pre-Opaque Receiver Prep variants (GeometryNormal + LayerMask MRT)
        RHI::RHIShaderBytecode ReceiverPrepPSBytecode;
        RHI::RHIShaderBytecode BindlessReceiverPrepPSBytecode;
        bool HasReceiverPrepPass = false;
        bool HasBindlessReceiverPrepPass = false;
        RHI::RHIShaderReflection ReceiverPrepReflection;
        RHI::RHIShaderReflection BindlessReceiverPrepReflection;
        RHI::RHIAutoPipelineLayout ReceiverPrepLayoutDescription;
        RHI::RHIAutoPipelineLayout SkinnedReceiverPrepLayoutDescription;
        RHI::RHIAutoPipelineLayout BindlessReceiverPrepLayoutDescription;
        std::shared_ptr<RHI::RHIPipelineLayout> ReceiverPrepPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> SkinnedReceiverPrepPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> BindlessReceiverPrepPipelineLayout;

        // M29-A0.2: Decoupled depth-only pre-pass variants (Cutout alpha-test / VS-only Opaque)
        RHI::RHIShaderBytecode DepthOnlyPSBytecode;
        RHI::RHIShaderBytecode BindlessDepthOnlyPSBytecode;
        bool HasDepthOnlyPass = false;
        bool HasBindlessDepthOnlyPass = false;
        RHI::RHIShaderReflection DepthOnlyReflection;
        RHI::RHIShaderReflection BindlessDepthOnlyReflection;
        RHI::RHIAutoPipelineLayout DepthOnlyLayoutDescription;
        RHI::RHIAutoPipelineLayout SkinnedDepthOnlyLayoutDescription;
        RHI::RHIAutoPipelineLayout BindlessDepthOnlyLayoutDescription;
        std::shared_ptr<RHI::RHIPipelineLayout> DepthOnlyPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> SkinnedDepthOnlyPipelineLayout;
        std::shared_ptr<RHI::RHIPipelineLayout> BindlessDepthOnlyPipelineLayout;

        // M26-B1.2: Compute VisBuffer MaterialGraph evaluation variant
        RHI::RHIShaderBytecode VisMaterialEvalCSBytecode;
        bool HasVisMaterialEvalPass = false;
        uint64_t VisMaterialEvalLayoutHash = 0ull;
        uint32_t VisMaterialEvalLayoutHash32 = 0u;
        uint32_t VisMaterialEvalParamPayloadBytes = 64u;
        std::vector<MaterialHLSLParamField> VisMaterialEvalParamLayout;

        // M26-B2.2a: Programmable WPO VisBuffer Vertex & Mesh shader variants
        RHI::RHIShaderBytecode VisWPORasterVSBytecode;
        RHI::RHIShaderBytecode VisWPOMeshMSBytecode;
        RHI::RHIShaderBytecode VisStage1ExtractWPOCSBytecode;
        bool HasVisWPOPass = false;

        // M36-C1.2: Cutout MaterialGraph VisBuffer PS & VSM WPO Shadow Parity VS/MS
        RHI::RHIShaderBytecode VisCutoutGraphPSBytecode;
        RHI::RHIShaderBytecode VisCutoutMeshGraphPSBytecode;
        bool HasVisCutoutPass = false;
        RHI::RHIShaderBytecode VSMWPORasterVSBytecode;
        RHI::RHIShaderBytecode VSMWPOMeshMSBytecode;

        // M44-D1.1: MaterialGraph adaptive displacement metadata
        bool UsesDisplacement = false;
        float DisplacementMagnitudeHint = 0.0f;
        float DisplacementCenterHint = 0.5f;

        // Per-generation O(1) PSO hash cache keyed by variant parameters
        mutable std::mutex CachedGraphicsPipelineMutex;
        mutable uint64_t CachedGraphicsPipelineEpoch = 0ull;
        mutable std::unordered_map<uint64_t, uint64_t> CachedGraphicsPipelineHashes;

        // Lifetime tracker for CPU testing observable destruction
        std::shared_ptr<int> LifetimeTracker;
    };

    struct CustomPipelineKey {
        uint64_t GenerationID = 0;
        nri::Format ColorFormat = nri::Format::RGBA8_UNORM;
        nri::Format DepthFormat = nri::Format::D32_SFLOAT;
        uint8_t SampleCount = 1;
        Kite::SurfaceType SurfaceType = Kite::SurfaceType::Opaque;
        Kite::CullMode CullMode = Kite::CullMode::None;
        bool DepthWrite = true;
        bool operator==(const CustomPipelineKey& other) const = default;
    };

    struct CustomPipelineKeyHash {
        size_t operator()(const CustomPipelineKey& k) const noexcept {
            size_t h = std::hash<uint64_t>{}(k.GenerationID);
            h ^= std::hash<uint32_t>{}(static_cast<uint32_t>(k.ColorFormat)) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(static_cast<uint32_t>(k.DepthFormat)) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint8_t>{}(k.SampleCount) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint8_t>{}(static_cast<uint8_t>(k.SurfaceType)) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint8_t>{}(static_cast<uint8_t>(k.CullMode)) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<bool>{}(k.DepthWrite) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };

    nri::Pipeline* CreateCustomMaterialPipeline(const CustomReadyGeneration& generation,
        nri::Format colorFormat, nri::Format depthFormat, uint8_t samples,
        SurfaceType surface, CullMode cull, bool depthWrite, bool normalPass = false, bool reflectionTerms = false,
        bool reverseWinding = false, bool sssTerms = false, bool skinned = false, bool bindless = false,
        bool stage1DepthEqual = false, bool indirectInstanceStream = false);

    nri::Pipeline* CreateCustomReceiverPrepPipeline(const CustomReadyGeneration& generation,
        nri::Format depthFormat, uint8_t samples, CullMode cull,
        bool reverseWinding = false, bool skinned = false, bool bindless = false,
        bool indirectInstanceStream = false);

    nri::Pipeline* CreateCustomDepthOnlyPipeline(const CustomReadyGeneration& generation,
        nri::Format depthFormat, uint8_t samples, SurfaceType surface, CullMode cull,
        bool reverseWinding = false, bool skinned = false, bool bindless = false,
        bool indirectInstanceStream = false);

    nri::Pipeline* CreateCustomMaterialParticlePipeline(const CustomReadyGeneration& generation,
        VFXBlendMode blendMode, nri::Format colorFormat, nri::Format depthFormat,
        uint8_t sampleCount, bool reactivePass = false,
        VFXGeometryMode geometryMode = VFXGeometryMode::Billboard,
        bool normalPass = false, CullMode cull = CullMode::None, bool depthWrite = false,
        bool reflectionTerms = false, bool sssTerms = false, bool reverseWinding = false);

    enum class ProgramSelectionKind : uint8_t {
        BuiltIn = 0,
        Custom
    };

    struct SelectedProgram {
        ProgramSelectionKind Kind = ProgramSelectionKind::BuiltIn;
        std::shared_ptr<const CustomReadyGeneration> Generation;
        std::string Diagnostic;
    };

    struct SelectedMaterialGraph {
        std::shared_ptr<const MaterialGraphReadyGeneration> Generation;
        std::string Diagnostic;
    };

    struct CandidateBuildResult {
        bool Success = false;
        std::shared_ptr<CustomReadyGeneration> Generation;
        std::string Diagnostic;
        std::vector<std::filesystem::path> Dependencies;
    };

    using CandidateBuilderFunc = std::function<CandidateBuildResult(const CustomProgramKey& key, const std::string& fingerprint)>;

    struct ProgramEntry {
        std::string LastAttemptFingerprint;
        std::shared_ptr<const CustomReadyGeneration> ReadyGeneration;
        std::string Diagnostic;
        std::vector<std::filesystem::path> Dependencies;
    };

    class CustomProgramCache {
    public:
        KITE_API CustomProgramCache();
        KITE_API ~CustomProgramCache();

        // Set injected candidate builder (for CPU testing or RHI compilation hook)
        void SetCandidateBuilder(CandidateBuilderFunc builder) { m_CandidateBuilder = std::move(builder); }

        // Compute fingerprint for shader file and its dependencies
        static std::string ComputeFingerprint(const std::filesystem::path& shaderPath,
            const std::vector<std::filesystem::path>& dependencies = {});
        std::string ComputeFingerprint(const CustomProgramKey& key) const;
        static CustomProgramKey MakeProgramKey(const std::string& rawShaderPath, RHI::RHIType backend);

        // Refresh cache entry for the key
        ProgramEntry& RefreshEntry(const CustomProgramKey& key, const std::string& fingerprint);

        // Program selection decision according to guide matrix
        SelectedProgram SelectProgram(bool useCustomShader, const std::string& shaderPath, const CustomProgramKey& key, const std::string& fingerprint = "");
        SelectedProgram SelectDrawProgram(const std::string& rawShaderPath, RHI::RHIType backend,
            std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash>& frameFingerprints,
            CustomProgramKey* outKey = nullptr);

        KITE_API SelectedMaterialGraph SelectMaterialGraph(const std::string& rawAssetPath,
            const RHI::RHIDevice& device,
            std::unordered_map<std::string, std::string>& frameFingerprints,
            std::string_view permutationKey = {});
        bool PeekMaterialGraphFeatures(const std::string& rawAssetPath, RHI::RHIType backend,
            bool& outRefraction, bool& outSubsurface, bool& outAbsorptionOrDispersion) const;
        KITE_API void SetPublishedMaterialGraph(const std::string& rawAssetPath, const MaterialGraphDocument& document);
        KITE_API void ClearPublishedMaterialGraph(const std::string& rawAssetPath);
        std::string ComputeMaterialGraphFingerprint(const std::string& rawAssetPath, RHI::RHIType backend) const;

        KITE_API void SetAsyncMaterialGraphCompilation(bool enabled) { m_AsyncMaterialGraphCompilation = enabled; }
        bool IsAsyncMaterialGraphCompilationEnabled() const { return m_AsyncMaterialGraphCompilation; }
        KITE_API size_t PollAsyncMaterialGraphCompiles(const RHI::RHIDevice& device);
        KITE_API void WaitForPendingMaterialGraphCompiles(const RHI::RHIDevice& device);
        KITE_API AsyncMaterialCompileStats GetAsyncMaterialCompileStats() const;
        KITE_API void ResetAsyncMaterialCompileStats();

        const ProgramEntry* FindEntry(const CustomProgramKey& key) const;

        KITE_API void Clear();
        size_t GetEntryCount() const { return m_Entries.size(); }
        size_t GetMaterialGraphEntryCount() const { return m_MaterialGraphEntries.size(); }
        uint64_t GetMaterialGraphCompileCount() const { return m_MaterialGraphCompileCount; }
        void ResetMaterialGraphCompileTelemetry() { m_MaterialGraphCompileCount = 0; }
        size_t GetFingerprintScanCountForDiagnostics() const { return m_FingerprintScanCount; }

        static uint64_t AllocateGenerationID() { return s_NextGenerationID.fetch_add(1); }

    private:
        struct CachedFingerprintDep {
            std::filesystem::path Path;
            std::string Identity;
            bool LooseFile = false;
            FileSystem::FileStatResult Stat;
        };

        struct CachedFingerprintRecord {
            uint64_t SourceGeneration = 0;
            uint64_t GlobalContentRevision = 0;
            std::vector<CachedFingerprintDep> Dependencies;
            std::string Fingerprint;
        };

        CandidateBuildResult DefaultBuildCandidate(const CustomProgramKey& key, const std::string& fingerprint);
        std::shared_ptr<const MaterialGraphReadyGeneration> GetOrCreateNeutralPlaceholderGeneration(const RHI::RHIDevice& device);

    private:
        struct PublishedMaterialGraphOverride {
            MaterialGraphDocument Document;
            uint64_t Revision = 0;
        };
        std::unordered_map<CustomProgramKey, ProgramEntry, CustomProgramKeyHash> m_Entries;
        std::unordered_map<CustomProgramKey, std::shared_ptr<MaterialGraphCacheEntry>, CustomProgramKeyHash> m_MaterialGraphEntries;
        std::unordered_map<std::string, PublishedMaterialGraphOverride> m_PublishedGraphOverrides;
        uint64_t m_NextPublishedGraphRevision = 1;
        bool m_AsyncMaterialGraphCompilation = false;
        AsyncMaterialCompileStats m_AsyncStats{};
        std::vector<std::shared_ptr<PendingAsyncMaterialCompile>> m_PendingAsyncCompiles;
        std::unique_ptr<MaterialGraphRuntime> m_PlaceholderRuntime;
        std::shared_ptr<const MaterialGraphReadyGeneration> m_NeutralPlaceholder;
        uint64_t m_PlaceholderDeviceEpoch = 0ull;
        uint64_t m_PlaceholderBindlessGen = 0ull;
        mutable std::unordered_map<CustomProgramKey, CachedFingerprintRecord, CustomProgramKeyHash> m_FingerprintCache;
        mutable size_t m_FingerprintScanCount = 0;
        uint64_t m_MaterialGraphCompileCount = 0;
        CandidateBuilderFunc m_CandidateBuilder;
        static inline std::atomic<uint64_t> s_NextGenerationID{ 1 };
    };

} // namespace Kite
