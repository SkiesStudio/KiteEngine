#pragma once

#include <Kite/Project.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

    enum class AssetEdgeRequirement : u8 {
        RequiredRuntime = 0,
        OptionalWithFallback = 1,
        EditorOnly = 2,
        DynamicRuntimeTarget = 3
    };

    enum class CookTargetKind : u8 {
        Unknown = 0,
        Scene,
        Prefab,
        Material,
        MaterialInstance,
        MaterialFunction,
        MaterialParameterCollection,
        MaterialLayer,
        MaterialLayerBlend,
        MaterialGraph,
        Texture,
        TextureDescriptor,
        Canvas,
        Skeleton,
        SkeletalMesh,
        SkeletalGeometry,
        AnimationClip,
        AnimatorController,
        AnimationRetargetProfile,
        PoseSearchDatabase,
        ParticleEmitter,
        VectorField,
        Mesh,
        PhysicsMaterial,
        CookedPhysicsShape,
        PhysicsRagdoll,
        NavMesh,
        Audio,
        Font,
        Shader,
        ScriptSymbol,
        PluginOverlay,
        RawImportSource
    };

    enum class TextureUsageTag : u8 {
        None = 0,
        Color_sRGB = 1,
        NormalMap = 2,
        Data_Linear = 3,
        HDR = 4,
        IES_LUT = 5,
        ColorLUT_3D = 6
    };

    struct PhysicsShapeUsageRecord {
        std::string RawMeshRef;
        std::string ShapeKindTag; // "Mesh" or "ConvexHull"
        std::string SourcePath;
        std::string EntityLabel;
    };

    struct TypedAssetEdge {
        UUID SourceUUID{ 0 };
        std::string SourcePath;
        std::string SourceFieldOrNode;
        UUID TargetUUID{ 0 };
        std::string TargetPath;
        CookTargetKind TargetKind = CookTargetKind::Unknown;
        AssetEdgeRequirement Requirement = AssetEdgeRequirement::RequiredRuntime;
        TextureUsageTag TextureUsage = TextureUsageTag::None;
        bool ViaDescriptor = false;

        bool operator==(const TypedAssetEdge&) const = default;
    };

    enum class CookGraphDiagnosticSeverity : u8 {
        Warning = 0,
        Error = 1
    };

    struct CookGraphDiagnostic {
        CookGraphDiagnosticSeverity Severity = CookGraphDiagnosticSeverity::Error;
        std::string Code;
        std::string SourcePath;
        std::string FieldOrNode;
        std::string TargetPath;
        std::string Message;
        std::vector<std::string> ProvenanceChain;

        bool operator==(const CookGraphDiagnostic&) const = default;
    };

    struct CookSnapshotFile {
        std::string NormalizedPath;
        std::string RelativePath;
        std::filesystem::path AbsolutePath;
        UUID EmbeddedUUID{ 0 };
        bool IsPluginOverlay = false;
        std::string PluginId;
        u64 ByteSize = 0;
    };

    struct CookSnapshot {
        std::filesystem::path ProjectPath;
        std::filesystem::path ProjectDirectory;
        std::filesystem::path AssetDirectory;
        std::filesystem::path ScriptDirectory;
        std::filesystem::path EnginePluginRoot;
        ProjectConfig Config{};

        std::vector<CookSnapshotFile> Files;
        std::unordered_map<std::string, size_t> FileIndexByKey;
        std::unordered_map<u64, size_t> FileIndexByUUID;
        std::set<std::string> DiscoveredScriptSymbols;
        std::vector<CookGraphDiagnostic> CaptureDiagnostics;
    };

    struct TextureUsageRecord {
        std::string RawTextureKey;
        TextureUsageTag Usage = TextureUsageTag::None;
        bool ViaDescriptor = false;
        std::string DescriptorPath;
        std::string SourcePath;
        std::string FieldOrNode;
        std::vector<std::string> ProvenanceChain;
    };

    struct CookGraph {
        std::vector<std::string> EntryRoots;
        std::vector<std::string> ReachableRuntimeAssets;
        std::vector<std::string> EditorOnlyExcludedAssets;
        std::vector<std::string> ReferencedScriptSymbols;
        std::vector<TypedAssetEdge> Edges;
        std::map<std::string, std::vector<TextureUsageRecord>> TextureUsagesByRawPath;
        std::vector<PhysicsShapeUsageRecord> RuntimePhysicsShapeUsages;
        std::map<std::string, std::vector<std::string>> ProvenanceByAsset;
        std::vector<CookGraphDiagnostic> Diagnostics;
        size_t PrunedEditorOnlyEntityCount = 0;

        bool HasErrors() const {
            for (const auto& d : Diagnostics) {
                if (d.Severity == CookGraphDiagnosticSeverity::Error) return true;
            }
            return false;
        }
    };

    struct CookGraphBuildOptions {
        std::filesystem::path EnginePluginRoot;
        std::set<std::string> KnownRuntimeScriptSymbols;
        bool ValidateScriptSymbols = true;
    };

    class CookGraphBuilder {
    public:
        static constexpr size_t MaxPrefabInheritanceDepth = 16;

        static bool CaptureSnapshot(const std::filesystem::path& projectPath,
                                    CookSnapshot& outSnapshot,
                                    const CookGraphBuildOptions& options = {});

        static bool BuildGraph(const CookSnapshot& snapshot,
                               CookGraph& outGraph,
                               const CookGraphBuildOptions& options = {});

        static bool BuildFromProject(const std::filesystem::path& projectPath,
                                     CookSnapshot& outSnapshot,
                                     CookGraph& outGraph,
                                     const CookGraphBuildOptions& options = {});
    };

} // namespace Kite
