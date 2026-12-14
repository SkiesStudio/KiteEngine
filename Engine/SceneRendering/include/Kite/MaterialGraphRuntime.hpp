#pragma once
#include <Kite/Export.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/MaterialGraphResources.hpp>
#include <Kite/ShaderSurface.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <deque>
#include <map>
#include <span>

namespace Kite {
    struct MaterialGraphTarget {
        RHI::RHIShaderFormat Format = RHI::RHIShaderFormat::DXIL;
        // Native targets require a physical/explicitly selected active device.
        // CPU compilation is device-independent when Native is false.
        bool Native = false;
        nri::Format Color = nri::Format::RGBA8_UNORM;
        nri::Format Depth = nri::Format::D32_SFLOAT;
        uint8_t Samples = 1;
        MaterialGraphCompilerBackend Compiler = MaterialGraphCompilerBackend::DXC;
        // None means a device-independent CPU target. OpenGL is deliberately
        // rejected until a dedicated GLSL graph lowering exists.
        RHI::RHIType Backend = RHI::RHIType::None;

        bool operator==(const MaterialGraphTarget&) const = default;
    };

    struct MaterialGraphNativeTexture {
        std::string Symbol, Key, SlotName;
        ShaderAddress Address;
        bool IsTextureArray = false;
        std::shared_ptr<const RHI::RHITexture> Texture;
    };
    struct MaterialGraphNativeSampler {
        std::string Symbol;
        ShaderAddress Address;
        ShaderSamplerPolicy Policy = ShaderSamplerPolicy::Default;
        std::shared_ptr<const RHI::RHISampler> Sampler;
    };
    struct MaterialGraphReadyGeneration {
        uint64_t ID = 0;
        uint64_t DeviceEpoch = 0;
        CompiledMaterialGraphProgram Program;
        MaterialGraphTarget Target;
        std::string PipelineKey;
        std::shared_ptr<const CustomReadyGeneration> Native;
        MaterialGraphResourceSet Resources;
        std::vector<MaterialGraphNativeTexture> Textures;
        std::vector<MaterialGraphNativeSampler> Samplers;
    };

    struct MaterialGraphRuntimeStats {
        uint64_t ShaderCompiles = 0; // One VS+PS attempt, not a DXC disk-cache count.
        uint64_t ShaderCacheHits = 0;
        uint64_t LayoutBuilds = 0;
    };

    // Explicitly owned, synchronous, single-thread owner. No file watcher/global
    // registration. Hold shared immutable generations while recording/submitting.
    // RHI leases protect submitted native resources; stale device epochs cannot draw.
    class MaterialGraphRuntime {
    public:
        KITE_API MaterialGraphRuntime(uint64_t assetIdentity, MaterialGraphTarget target, size_t shaderCapacity = 16);
        KITE_API bool Reload(std::string_view source, const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                    const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API bool Reload(const MaterialGraphDocument& document, const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                    const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool CompileProgramForAsync(const MaterialGraphDocument& document,
                                                    const MaterialGraphTarget& target,
                                                    CompiledMaterialGraphProgram& outProgram,
                                                    MaterialGraphDiagnostic* outDiagnostic = nullptr,
                                                    const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                                    const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API bool CommitAsyncProgram(const MaterialGraphDocument& document,
                                         CompiledMaterialGraphProgram&& compiledProgram);
        const std::shared_ptr<const MaterialGraphReadyGeneration>& Ready() const { return m_Ready; }
        const MaterialGraphDiagnostic& Diagnostic() const { return m_Diagnostic; }
        const MaterialGraphRuntimeStats& Stats() const { return m_Stats; }
        size_t ShaderCacheSize() const { return m_Shaders.size(); }
        KITE_API void Clear();
        // Returns an RHI-cache pipeline for immediate recording; never retain the raw
        // pointer across cache eviction/device reset. Commands retain native leases.
        KITE_API static nri::Pipeline* GetPipeline(const MaterialGraphReadyGeneration& generation);
        // Canonical CPU inputs/bindings and explicit GPU-evaluation identity.
        // Surface numeric fields are not a CPU evaluation of graph expressions.
        KITE_API static ShaderSurfaceResult ResolveSurface(const MaterialGraphReadyGeneration& generation,
            const MaterialGraphInstance& instance = {}, const EngineMaterialValues& view = {});
        KITE_API static ShaderSurfaceResult ResolveSurface(const MaterialGraphReadyGeneration& generation,
            const ResolvedSurface& baseSurface,
            const MaterialGraphInstance& instance = {}, const EngineMaterialValues& view = {},
            std::span<const RenderProceduralTextureOverride> textureOverrides = {},
            std::span<const RenderGraphTextureOverride> instanceTextureOverrides = {});
        // Populate the texture/sampler ranges of fresh caller-owned descriptor sets.
        // Caller packs/binds cbuffers and retains the generation while recording.
        KITE_API static bool WriteResourceDescriptors(const MaterialGraphReadyGeneration& generation,
                                             RHI::RHIDescriptorPool& pool, std::span<nri::DescriptorSet*> sets);
    private:
        friend class MaterialGraphCompileQueue;
        struct ShaderCode {
            RHI::RHIShaderBytecode Vertex, SkinnedVertex, ParticleBillboardVertex, ParticleRibbonVertex, ParticleMeshVertex;
            RHI::RHIShaderBytecode Fragment, NormalFragment, ReflectionFragment, SSSFragment, ReflectionSSSFragment, ReceiverPrepFragment;
            RHI::RHIShaderBytecode ParticleFragment, ParticleReactiveFragment, ParticleNormalFragment;
            RHI::RHIShaderBytecode BindlessVertex, BindlessIndirectVertex, BindlessFragment, BindlessNormalFragment,
                BindlessReflectionFragment, BindlessSSSFragment, BindlessReflectionSSSFragment,
                BindlessReceiverPrepFragment, BindlessDepthOnlyFragment;
            RHI::RHIShaderBytecode VisMaterialEvalCS, VisWPORasterVS, VisWPOMeshMS, VisStage1ExtractWPOCS;
            RHI::RHIShaderBytecode VisCutoutGraphPS, VisCutoutMeshGraphPS, VSMWPORasterVS, VSMWPOMeshMS;
            bool HasVisWPO = false;
            bool HasVisCutout = false;
            RHI::RHIShaderReflection Reflection, SkinnedReflection, ReceiverPrepReflection, SkinnedReceiverPrepReflection;
            RHI::RHIShaderReflection ParticleBillboardReflection, ParticleRibbonReflection, ParticleMeshReflection;
            RHI::RHIShaderReflection BindlessReflection, BindlessReceiverPrepReflection, BindlessDepthOnlyReflection, VisMaterialEvalReflection;
        };
        uint64_t m_Identity;
        MaterialGraphTarget m_Target;
        size_t m_ShaderCapacity;
        std::map<std::string, ShaderCode> m_Shaders;
        std::deque<std::string> m_ShaderOrder;
        std::shared_ptr<const MaterialGraphReadyGeneration> m_Ready;
        MaterialGraphDiagnostic m_Diagnostic;
        MaterialGraphRuntimeStats m_Stats;
        bool PrepareResources(const MaterialGraphDocument&, MaterialGraphReadyGeneration&);
        static bool FinalizeNativeGeneration(const MaterialGraphDocument& document,
                                             MaterialGraphReadyGeneration& candidate,
                                             const MaterialGraphReadyGeneration* previousReady,
                                             bool resolveCpuResources,
                                             MaterialGraphDiagnostic* error,
                                             uint64_t* layoutBuilds = nullptr);
        static bool UploadNativeResources(const MaterialGraphDocument& document,
                                          MaterialGraphReadyGeneration& candidate,
                                          const MaterialGraphReadyGeneration* previousReady,
                                          MaterialGraphDiagnostic* error);
        static std::string BuildPipelineKey(const CompiledMaterialGraphProgram& program, const MaterialGraphTarget& target);
    };
}
