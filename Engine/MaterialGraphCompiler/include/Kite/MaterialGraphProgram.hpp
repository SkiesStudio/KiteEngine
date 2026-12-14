#pragma once
#include <Kite/Export.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/ShaderPropertyReflection.hpp>
#include <Kite/MaterialBindingPlan.hpp>
#include <array>
#include <functional>
#include <map>
#include <span>

namespace Kite {
    enum class MaterialGraphCompilerBackend : uint8_t { DXC, Slang };
    struct CompiledMaterialGraphProgram {
        MaterialGraphCompilerBackend Compiler = MaterialGraphCompilerBackend::DXC;
        MaterialHLSLSource Graph;
        std::string HLSL;
        RHI::RHIShaderBytecode Vertex;
        RHI::RHIShaderBytecode SkinnedVertex;
        RHI::RHIShaderBytecode ParticleBillboardVertex;
        RHI::RHIShaderBytecode ParticleRibbonVertex;
        RHI::RHIShaderBytecode ParticleMeshVertex;
        RHI::RHIShaderBytecode Fragment;
        // Companion fragment entry point used by the screen-space normal pass.
        // It is generated from the same graph and TBN path as Fragment.
        RHI::RHIShaderBytecode NormalFragment;
        RHI::RHIShaderBytecode ReflectionFragment;
        RHI::RHIShaderBytecode SSSFragment;
        RHI::RHIShaderBytecode ReflectionSSSFragment;
        RHI::RHIShaderBytecode ReceiverPrepFragment;
        RHI::RHIShaderBytecode DepthOnlyFragment;
        RHI::RHIShaderBytecode ParticleFragment;
        RHI::RHIShaderBytecode ParticleReactiveFragment;
        RHI::RHIShaderBytecode ParticleNormalFragment;
        RHI::RHIShaderReflection Reflection;
        RHI::RHIShaderReflection SkinnedReflection;
        RHI::RHIShaderReflection ReceiverPrepReflection;
        RHI::RHIShaderReflection SkinnedReceiverPrepReflection;
        RHI::RHIShaderReflection DepthOnlyReflection;
        RHI::RHIShaderReflection SkinnedDepthOnlyReflection;
        RHI::RHIShaderReflection ParticleBillboardReflection;
        RHI::RHIShaderReflection ParticleRibbonReflection;
        RHI::RHIShaderReflection ParticleMeshReflection;
        std::vector<ShaderPropertyInstance> DefaultProperties;
        std::vector<MaterialGraphParameter> ParameterSchema;
        MaterialBindingPlan BindingPlan;
        std::string ShaderKey;
        std::string LayoutKey;
        std::string SurfaceType = "Opaque";
        std::string CullMode;
        bool DepthWrite = true;

        // M23-G3.2: Validated dynamic space9 bindless MaterialGraph variant (empty if ineligible)
        MaterialGraphBindlessEligibility BindlessEligibility;
        MaterialHLSLSource BindlessGraph;
        std::string BindlessHLSL;
        RHI::RHIShaderBytecode BindlessVertex;
        RHI::RHIShaderBytecode BindlessIndirectVertex;
        RHI::RHIShaderBytecode BindlessFragment;
        RHI::RHIShaderBytecode BindlessNormalFragment;
        RHI::RHIShaderBytecode BindlessReflectionFragment;
        RHI::RHIShaderBytecode BindlessSSSFragment;
        RHI::RHIShaderBytecode BindlessReflectionSSSFragment;
        RHI::RHIShaderReflection BindlessReflection;
        std::string BindlessLayoutKey;
        RHI::RHIShaderBytecode BindlessReceiverPrepFragment;
        RHI::RHIShaderReflection BindlessReceiverPrepReflection;
        RHI::RHIShaderBytecode BindlessDepthOnlyFragment;
        RHI::RHIShaderReflection BindlessDepthOnlyReflection;

        // M26-B1.2: Bindless Compute VisBuffer Material Evaluation variant
        MaterialGraphBindlessEligibility VisMaterialEvalEligibility;
        MaterialHLSLSource VisMaterialEvalGraph;
        std::string VisMaterialEvalHLSL;
        RHI::RHIShaderBytecode VisMaterialEvalCS;
        RHI::RHIShaderReflection VisMaterialEvalReflection;
        std::string VisMaterialEvalLayoutKey;
        uint64_t VisMaterialEvalLayoutHash = 0ull;
        uint32_t VisMaterialEvalLayoutHash32 = 0u;
        std::string VisMaterialEvalLayoutHashHex;

        // M26-B2.2a: Programmable WPO VisBuffer Vertex & Mesh shader variants
        bool HasVisWPO = false;
        std::string VisWPORasterHLSL;
        std::string VisWPOMeshHLSL;
        std::string VisStage1ExtractWPOHLSL;
        RHI::RHIShaderBytecode VisWPORasterVS;
        RHI::RHIShaderBytecode VisWPOMeshMS;
        RHI::RHIShaderBytecode VisStage1ExtractWPOCS;

        // M36-C1.2: Cutout MaterialGraph VisBuffer PS & VSM WPO Shadow Parity VS/MS
        bool HasVisCutout = false;
        std::string VisCutoutGraphHLSL;
        RHI::RHIShaderBytecode VisCutoutGraphPS;
        RHI::RHIShaderBytecode VisCutoutMeshGraphPS;
        std::string VSMWPORasterHLSL;
        RHI::RHIShaderBytecode VSMWPORasterVS;
        RHI::RHIShaderBytecode VSMWPOMeshMS;
    };

    struct DecalExtractedMaterialRecord {
        DecalMaterialEligibility Eligibility;
        RHI::GPUBindlessMaterialRecord BindlessRecord{};
        std::array<std::string, 6> TexturePaths{}; // 0=Albedo, 1=Normal, 2=Roughness/ORM, 3=Metallic, 4=AO, 5=Emissive
        bool HasAlbedoTexture = false;
        bool HasNormalTexture = false;
        bool HasRoughnessTexture = false;
        bool HasMetallicTexture = false;
        bool HasAOTexture = false;
        bool HasEmissiveTexture = false;
        bool PackedORM = false;
    };

    using DecalBindlessTextureResolver =
        std::function<uint32_t(const std::string& texturePath, uint32_t slotIndex, uint32_t fallbackIndex)>;

    class MaterialGraphProgram {
    public:
        // Compiles both stages with existing DXC. No GPU device is needed. Formats
        // are explicitly DXIL or SPIR-V; GL/DXBC are not implicit fallbacks.
        // Failed lower/compile attempts preserve the previous output artifact.
        KITE_API static bool Compile(const MaterialGraphDocument& document, RHI::RHIShaderFormat format,
                            CompiledMaterialGraphProgram& outProgram, MaterialGraphDiagnostic* error = nullptr,
                            const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                            const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins(),
                            MaterialGraphCompilerBackend compiler = MaterialGraphCompilerBackend::DXC,
                            RHI::RHIType backend = RHI::RHIType::None);
        // Validates graph-specific reflected storage/resources, returning a canonical
        // backend-independent descriptor/storage compatibility key and packing plan.
        // All outputs remain unchanged on failure. No synthetic legacy metadata.
        KITE_API static bool BuildLayout(const MaterialHLSLSource& graph, const RHI::RHIShaderReflection& reflection,
                                MaterialBindingPlan& plan, std::string& key, MaterialGraphDiagnostic* error = nullptr);
        KITE_API static bool ValidateBindlessLayout(const MaterialHLSLSource& graph, const RHI::RHIShaderReflection& reflection,
                                           std::string& key, MaterialGraphDiagnostic* error = nullptr);
        KITE_API static bool ValidateVisMaterialEvalLayout(const MaterialHLSLSource& graph, const RHI::RHIShaderReflection& reflection,
                                                  std::string& key, MaterialGraphDiagnostic* error = nullptr);
        KITE_API static bool EnumerateCompileDescs(
            const MaterialGraphDocument& document,
            RHI::RHIShaderFormat format,
            std::vector<RHI::RHIShaderCompileDesc>& outDescs,
            MaterialGraphDiagnostic* error = nullptr,
            const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
            const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins(),
            RHI::RHIType backend = RHI::RHIType::None);
        KITE_API static bool ValidatePrewarmedReflections(
            const MaterialGraphDocument& document,
            RHI::RHIShaderFormat format,
            const std::vector<RHI::RHIShaderReflection>& stageReflections,
            MaterialGraphDiagnostic* error = nullptr,
            const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
            const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins(),
            RHI::RHIType backend = RHI::RHIType::None);
        KITE_API static bool ExtractDecalMaterialRecord(
            const MaterialGraphDocument& document,
            DecalExtractedMaterialRecord& outRecord,
            MaterialGraphDiagnostic* error = nullptr,
            const DecalBindlessTextureResolver& textureResolver = {},
            uint32_t fallbackWhiteIdx = 0u,
            uint32_t fallbackFlatNormalIdx = 1u,
            uint32_t fallbackHalfRoughIdx = 2u,
            uint32_t fallbackBlackIdx = 3u,
            const std::unordered_map<std::string, MaterialValue>* parameterOverrides = nullptr,
            const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
            const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool ExtractDecalMaterialRecord(
            std::string_view materialAssetSource,
            DecalExtractedMaterialRecord& outRecord,
            MaterialGraphDiagnostic* error = nullptr,
            const DecalBindlessTextureResolver& textureResolver = {},
            uint32_t fallbackWhiteIdx = 0u,
            uint32_t fallbackFlatNormalIdx = 1u,
            uint32_t fallbackHalfRoughIdx = 2u,
            uint32_t fallbackBlackIdx = 3u,
            const std::unordered_map<std::string, MaterialValue>* parameterOverrides = nullptr,
            const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
            const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
    private:
        friend class MaterialGraphRuntime;
        friend class MaterialGraphCompileQueue;
        KITE_API static bool Prepare(const MaterialGraphDocument&, RHI::RHIShaderFormat, CompiledMaterialGraphProgram&,
                            MaterialGraphDiagnostic*, const MaterialNodeRegistry&, const MaterialHLSLRegistry&,
                            MaterialGraphCompilerBackend, RHI::RHIType);
        KITE_API static bool CompilePrepared(const MaterialGraphDocument&, CompiledMaterialGraphProgram&, MaterialGraphDiagnostic*);
        KITE_API static bool Finalize(CompiledMaterialGraphProgram&, MaterialGraphDiagnostic*);
    };

    // Overrides retain authored, case-sensitive parameter names, never mg_pN symbols.
    struct MaterialGraphInstance {
        std::map<std::string, MaterialValue, std::less<>> Overrides;
        std::map<std::string, std::string, std::less<>> TextureOverrides;
        bool Resolve(const CompiledMaterialGraphProgram& program, std::vector<ShaderPropertyInstance>& properties,
                     MaterialGraphDiagnostic* error = nullptr) const;
    };

    // Atomic in-memory authoring transaction. All supported registry parameter
    // references and every supplied instance are updated together, or none are.
    // Disk persistence and discovering instances in projects are caller responsibilities.
    KITE_API bool RenameMaterialGraphParameter(MaterialGraphDocument& document, std::string_view oldName, std::string_view newName,
                                     std::span<MaterialGraphInstance> instances, MaterialGraphDiagnostic* error = nullptr,
                                     const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins());
}
