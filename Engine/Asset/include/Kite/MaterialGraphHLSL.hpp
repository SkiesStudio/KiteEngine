#pragma once
#include <Kite/Export.hpp>
#include <Kite/MaterialGraph.hpp>
#include <glm/glm.hpp>
#include <functional>
#include <map>
#include <string_view>
#include <unordered_map>

namespace Kite {
    inline constexpr uint32_t kMaxMaterialGraphBindlessTexturesTier2 = 8u;
    inline constexpr uint32_t kMaxMaterialGraphBindlessTexturesTier1 = 8u;

    struct MaterialGraphBindlessEligibility {
        bool Eligible = false;
        uint32_t TextureCount = 0u;
        uint32_t MinRequiredTier = 1u;
        std::string Reason;
    };

    struct MaterialHLSLParamField {
        std::string Name;
        std::string Symbol;
        MaterialValueType Type = MaterialValueType::Float;
        uint32_t ByteOffset = 0u;
        uint32_t ByteSize = 0u;
    };

    struct MaterialHLSLParameter {
        std::string Name;
        std::string Symbol;
        MaterialValue Default;
    };

    struct MaterialHLSLTexture {
        uint64_t NodeID = 0;
        std::string Path;
        std::string ColorSpace;
        std::string Sampler;
        std::string TextureSymbol;
        std::string SamplerSymbol;
        uint32_t Binding = 0;
        std::string Fallback = "Error";
        bool IsTextureArray = false;
        std::string SlotName;
        std::string ParameterName;
    };

    struct MaterialHLSLSource {
        std::string SurfaceType = "Opaque";
        std::string Declarations;
        std::string SurfaceFunction;
        std::string WPOFunction;
        std::string DisplacementFunction;
        std::vector<MaterialHLSLParameter> Parameters;
        std::vector<MaterialHLSLTexture> Textures;
        std::string SemanticKey;
        // Only participating definition/emitter revisions; excludes values and paths.
        std::string CompilerKey;
        std::vector<std::pair<uint64_t, std::string>> NodeSources;
        std::vector<MaterialGraphDiagnostic> Warnings;
        bool UsesRefraction = false;
        bool UsesSubsurface = false;
        bool UsesAbsorptionOrDispersion = false;
        bool UsesBindlessSpace9 = false;
        bool UsesBindlessCompute = false;
        bool UsesDualCoatAndSheen = false;
        bool UsesWPO = false;
        bool UsesDisplacement = false;
        float DisplacementMagnitudeHint = 0.0f;
        float DisplacementCenterHint = 0.5f;
        bool UsesSceneDepth = false;
        bool WritesPixelDepthOffset = false;
        std::vector<MaterialHLSLParamField> ComputeParamLayout;
        uint32_t ComputeParamPayloadBytes = 64u;
        uint64_t ComputeLayoutHash = 0ull;
        std::string ComputeLayoutHashHex;
    };

    struct MaterialHLSLTextureSlotSpec {
        std::string SlotName;
        std::string ColorSpace = "Linear";
        std::string Sampler = "LinearRepeat";
        std::string Fallback = "White";
        bool IsTextureArray = true;
    };

    struct MaterialHLSLNodeContext {
        const MaterialIRNode& Node;
        const MaterialNodeDefinition& Definition;
        const std::map<std::string, std::string>& Inputs;
        const std::map<std::string, std::string>& Parameters;
        const std::string* TextureSymbol = nullptr;
        const std::string* SamplerSymbol = nullptr;
        // Inputs and symbols are compiler-generated identifiers/expressions.
        std::string Temporary;
        bool UseBindlessSpace9 = false;
        uint32_t BindlessTextureSlot = 0u;
        bool UseBindlessCompute = false;
        const std::map<std::string, std::pair<std::string, std::string>>* InputUVGrads = nullptr;
        const std::map<std::string, std::pair<std::string, std::string>>* NamedTextureSlots = nullptr;
        bool IsDisplacementStage = false;
    };

    struct MaterialHLSLNodeEmission {
        std::string Statements;
        std::map<std::string, std::string> Outputs;
        // The surface-output lowerer supplies expressions for the six surface fields.
        std::map<std::string, std::string> Surface;
    };

    using MaterialHLSLEmit = std::function<bool(const MaterialHLSLNodeContext&, MaterialHLSLNodeEmission&, MaterialGraphDiagnostic&)>;

    struct MaterialHLSLNodeLowering {
        std::string Type;
        uint32_t DefinitionRevision = 1;
        uint32_t LoweringRevision = 1;
        MaterialHLSLEmit Emit;
        // A node can request one texture/sampler pair using schema property keys.
        std::optional<std::string> TexturePathProperty;
        std::string ColorSpaceProperty;
        std::string SamplerProperty;
        std::optional<std::string> FallbackProperty;
        bool UsesTexture2DArray = false;
        std::vector<MaterialHLSLTextureSlotSpec> TextureSlots;
        std::optional<std::string> ParameterNameProperty;
    };

    // Trusted compiler extensions. Emit callbacks run synchronously; their owning
    // code/modules and any captures must remain alive for the duration of Lower.
    class MaterialHLSLRegistry {
    public:
        KITE_API bool Register(MaterialHLSLNodeLowering lowering, MaterialGraphDiagnostic* error = nullptr);
        KITE_API const MaterialHLSLNodeLowering* Find(std::string_view type) const;
        KITE_API static const MaterialHLSLRegistry& Builtins();
    private:
        std::map<std::string, MaterialHLSLNodeLowering, std::less<>> m_Lowerings;
    };

    struct DecalMaterialExtractedDesc {
        bool IsGraph = false;
        std::string SurfaceType = "Opaque";
        glm::vec4 BaseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec3 EmissionColor{ 0.0f, 0.0f, 0.0f };
        float EmissionIntensity = 0.0f;
        float Roughness = 0.5f;
        float Metallic = 0.0f;
        float AO = 1.0f;
        float NormalStrength = 1.0f;
        glm::vec2 UVScale{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        std::string AlbedoTexturePath;
        std::string NormalTexturePath;
        std::string RoughnessTexturePath;
        std::string MetallicTexturePath;
        std::string AOTexturePath;
        std::string EmissiveTexturePath;
        bool PackedORM = false;
        bool TwoSided = false;
    };

    struct DecalMaterialEligibility {
        bool Eligible = false;
        std::string DiagnosticCode;
        std::string Reason;
        DecalMaterialExtractedDesc Extracted;
    };

    class MaterialGraphHLSL {
    public:
        // Revalidates the document; no public mutable IR is trusted as compiler input.
        // Authored parameter names never become HLSL identifiers or source directives.
        // Publishes output only after every node has lowered successfully.
        KITE_API static bool Lower(const MaterialGraphDocument& document, MaterialHLSLSource& outSource,
                          MaterialGraphDiagnostic* error = nullptr,
                          const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                          const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool EvaluateBindlessEligibility(const MaterialGraphDocument& document,
                                                MaterialGraphBindlessEligibility& outEligibility,
                                                MaterialGraphDiagnostic* error = nullptr,
                                                const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                                const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool LowerBindless(const MaterialGraphDocument& document, MaterialHLSLSource& outSource,
                                  MaterialGraphBindlessEligibility* outEligibility = nullptr,
                                  MaterialGraphDiagnostic* error = nullptr,
                                  const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                  const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool EvaluateBindlessComputeEligibility(const MaterialGraphDocument& document,
                                                               MaterialGraphBindlessEligibility& outEligibility,
                                                               MaterialGraphDiagnostic* error = nullptr,
                                                               const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                                               const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool LowerBindlessCompute(const MaterialGraphDocument& document, MaterialHLSLSource& outSource,
                                                  MaterialGraphBindlessEligibility* outEligibility = nullptr,
                                                  MaterialGraphDiagnostic* error = nullptr,
                                                  const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                                  const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins());
        KITE_API static bool ValidateDecalMaterialEligibility(const MaterialGraphDocument& document,
                                                   DecalMaterialEligibility& outEligibility,
                                                   MaterialGraphDiagnostic* error = nullptr,
                                                   const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                                   const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins(),
                                                   const std::unordered_map<std::string, MaterialValue>* parameterOverrides = nullptr);
        KITE_API static bool ValidateDecalMaterialEligibility(std::string_view materialAssetSource,
                                                   DecalMaterialEligibility& outEligibility,
                                                   MaterialGraphDiagnostic* error = nullptr,
                                                   const MaterialNodeRegistry& definitions = MaterialNodeRegistry::Builtins(),
                                                   const MaterialHLSLRegistry& lowerings = MaterialHLSLRegistry::Builtins(),
                                                   const std::unordered_map<std::string, MaterialValue>* parameterOverrides = nullptr);
    };
}
