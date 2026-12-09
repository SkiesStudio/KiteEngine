#pragma once
#include <Kite/Export.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/StaticRTFallbackProxy.hpp>
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KiteMeshSource {
        std::string Name = "UnnamedMesh";
        int PatternMode = 1;
        float TileScale = 8.0f;
        glm::vec4 ColorPrimary{ 0.85f, 0.88f, 0.92f, 1.0f };
        glm::vec4 ColorSecondary{ 0.65f, 0.70f, 0.76f, 1.0f };

        std::vector<glm::vec3> Vertices;
        std::vector<glm::vec3> Normals;
        std::vector<glm::vec2> UVs;
        std::vector<u32> Indices;

        glm::vec3 BoundingSize{ 1.0f };
        glm::vec3 HalfExtent{ 0.5f };

        StaticMeshLODChain DerivedLODs;
        StaticMeshletData DerivedMeshlets;
        StaticClusterDAGData DerivedClusterDAG;
        VirtualGeometryPageDirectory DerivedVirtualGeometryPages;
        StaticRTFallbackProxyData DerivedRTFallbackProxy;
    };

    struct KiteLoadedMesh {
        KiteMeshSource SourceData;
        bool LoadedFromCache = false;
        bool Success = false;
    };

    struct KiteSubmeshSource {
        std::string Name = "Submesh";
        glm::vec3 LocalTranslation{ 0.0f };
        glm::quat LocalRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 LocalScale{ 1.0f };

        int PatternMode = 1;
        float TileScale = 8.0f;
        glm::vec4 ColorPrimary{ 0.85f, 0.88f, 0.92f, 1.0f };
        glm::vec4 ColorSecondary{ 0.65f, 0.70f, 0.76f, 1.0f };

        std::vector<glm::vec3> Vertices;
        std::vector<glm::vec3> Normals;
        std::vector<glm::vec2> UVs;
        std::vector<u32> Indices;

        glm::vec3 BoundingSize{ 1.0f };
        glm::vec3 HalfExtent{ 0.5f };

        StaticMeshLODChain DerivedLODs;
        StaticMeshletData DerivedMeshlets;
        StaticClusterDAGData DerivedClusterDAG;
        VirtualGeometryPageDirectory DerivedVirtualGeometryPages;
        StaticRTFallbackProxyData DerivedRTFallbackProxy;
    };

    struct KitePackagePart {
        std::string Name;
        std::string RelativePath;
        glm::vec3 LocalTranslation{ 0.0f };
        glm::quat LocalRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 LocalScale{ 1.0f };
        KiteLoadedMesh LoadedMesh;
    };

    struct KiteLoadedPackage {
        std::string Name;
        std::vector<KitePackagePart> Parts;
        glm::vec3 BoundingSize{ 1.0f };
        glm::vec3 HalfExtent{ 0.5f };
        bool IsPackage = false;
        bool Success = false;
    };

    struct KiteBinaryLoadDiagnostics {
        uint32_t FormatVersion = 0;
        bool UsedOptionalFallback = false;
        bool HasDerivedLODs = false;
        uint32_t DerivedLODCount = 0;
        bool HasDerivedMeshlets = false;
        uint32_t DerivedMeshletCount = 0;
        bool MeshletFallbackToDiscreteLOD = false;
        std::string MeshletFallbackReason;
        bool HasDerivedClusterDAG = false;
        uint32_t DerivedClusterDAGNodeCount = 0;
        uint32_t DerivedClusterDAGGroupCount = 0;
        uint32_t DerivedClusterDAGLevelCount = 0;
        bool ClusterDAGFallbackToDiscreteLOD = false;
        std::string ClusterDAGFallbackReason;
        bool HasDerivedVirtualGeometryPages = false;
        uint32_t DerivedVPAGPageCount = 0;
        uint32_t DerivedVPAGRootPageCount = 0;
        uint32_t DerivedVPAGStreamingPageCount = 0;
        bool VirtualGeometryFallbackToNonStreaming = false;
        std::string VirtualGeometryFallbackReason;
        bool HasDerivedRTFallbackProxy = false;
        uint32_t DerivedRTFallbackProxyTriangleCount = 0;
        bool RTProxyFallbackToBase = false;
        std::string RTProxyFallbackReason;
        std::vector<std::string> Warnings;
    };

    enum class PhysicsMaterialCombineMode : uint8_t {
        Average = 0,
        Min = 1,
        Max = 2,
        Multiply = 3
    };

    struct KitePhysicsMaterialAsset {
        std::string Name = "PhysicsMaterial";
        float Friction = 0.5f;
        float Restitution = 0.0f;
        float Density = 1000.0f;
        std::string SurfaceTag = "Default";
        PhysicsMaterialCombineMode FrictionCombine = PhysicsMaterialCombineMode::Average;
        PhysicsMaterialCombineMode RestitutionCombine = PhysicsMaterialCombineMode::Max;
    };

    enum class RagdollBoneShapeKind : uint8_t {
        Capsule = 0,
        Box = 1,
        Sphere = 2
    };

    struct KitePhysicsRagdollBoneAsset {
        std::string BoneName;
        std::string ParentBoneName;
        RagdollBoneShapeKind Shape = RagdollBoneShapeKind::Capsule;
        glm::vec3 HalfExtents{ 0.08f, 0.18f, 0.08f };
        float Radius = 0.08f;
        float HalfHeight = 0.16f;
        glm::vec3 LocalOffset{ 0.0f };
        glm::quat LocalRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        float Mass = 6.0f;
        float Friction = 0.6f;
        float Restitution = 0.05f;
        std::string SurfaceTag = "Default";
        std::string PhysicsMaterialPath;
        float TwistMinDeg = -30.0f;
        float TwistMaxDeg = 30.0f;
        float NormalHalfConeDeg = 35.0f;
        float PlaneHalfConeDeg = 35.0f;
        glm::vec3 ConstraintTwistAxis{ 0.0f, 1.0f, 0.0f };
        glm::vec3 ConstraintPlaneAxis{ 1.0f, 0.0f, 0.0f };
    };

    struct KitePhysicsRagdollAsset {
        std::string Name = "PhysicsRagdoll";
        std::string SkeletonPath;
        float LinearDamping = 0.08f;
        float AngularDamping = 0.12f;
        std::vector<KitePhysicsRagdollBoneAsset> Bones;
    };

    class AssetSerializer {
    public:
        static constexpr uint32_t KITEBIN_BASE_SCHEMA_VERSION = 3;
        static constexpr uint32_t KITEBIN_M23_OPTIONAL_SCHEMA_VERSION = 1;

        // Structured text format (.kiteasset Mesh DSL) - AI & Human Editable
        KITE_API static bool SaveToKiteText(const std::filesystem::path& path, const KiteMeshSource& mesh);
        KITE_API static bool LoadFromKiteText(const std::filesystem::path& path, KiteMeshSource& outMesh);

        // Binary cache format (.kitebin KTDC v3) - Ultra-fast reading with M23 optional fallback
        KITE_API static bool SerializeKiteBinaryToMemory(
            const KiteMeshSource& mesh,
            std::vector<uint8_t>& outBytes,
            const SHA256Digest& productKey = {},
            const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections = {});
        KITE_API static bool SerializeKiteBinaryWithLODs(
            const KiteMeshSource& mesh,
            std::vector<uint8_t>& outBytes,
            const SHA256Digest& productKey = {},
            const StaticMeshLODProfile& lodProfile = {},
            bool generateLODs = true,
            const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections = {},
            StaticMeshLODChain* outBuiltChain = nullptr);
        KITE_API static bool SerializeKiteBinaryWithDerived(
            const KiteMeshSource& mesh,
            std::vector<uint8_t>& outBytes,
            const SHA256Digest& productKey = {},
            const StaticMeshLODProfile& lodProfile = {},
            bool generateLODs = true,
            const StaticMeshletProfile& meshletProfile = {},
            bool generateMeshlets = true,
            const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections = {},
            StaticMeshLODChain* outBuiltChain = nullptr,
            StaticMeshletData* outBuiltMeshlets = nullptr,
            const StaticClusterDAGProfile& clusterDAGProfile = {},
            bool generateClusterDAG = true,
            StaticClusterDAGData* outBuiltClusterDAG = nullptr,
            const VirtualGeometryPageProfile& vpagProfile = {},
            bool generateVirtualGeometryPages = true,
            VirtualGeometryPageData* outBuiltVPAG = nullptr);
        KITE_API static bool DeserializeKiteBinaryFromMemory(
            std::span<const uint8_t> bytes,
            KiteMeshSource& outMesh,
            KiteBinaryLoadDiagnostics* outDiagnostics = nullptr);
        KITE_API static bool SaveToKiteBinary(const std::filesystem::path& binaryPath, const KiteMeshSource& mesh);
        KITE_API static bool LoadFromKiteBinary(const std::filesystem::path& binaryPath,
                                       KiteMeshSource& outMesh,
                                       KiteBinaryLoadDiagnostics* outDiagnostics = nullptr);

        // High-level smart loader with automatic cache validation & re-baking
        KITE_API static KiteLoadedMesh LoadMesh(const std::filesystem::path& kiteTextPath);

        // Save multi-part package manifest (.kiteasset)
        KITE_API static bool SavePackageManifest(const std::filesystem::path& manifestPath,
                                        const std::string& packageName,
                                        const std::vector<KitePackagePart>& parts,
                                        const glm::vec3& boundingSize,
                                        const glm::vec3& halfExtent);

        // Smart loader supporting both single mesh and multi-part package
        KITE_API static KiteLoadedPackage LoadPackage(const std::filesystem::path& kitePath);

        // Export mesh data to .kiteasset text file & binary cache
        KITE_API static bool ExportMeshToKite(const std::filesystem::path& kiteTextPath,
                                     const std::string& name,
                                     const std::vector<glm::vec3>& vertices,
                                     const std::vector<u32>& indices,
                                     int patternMode = 1,
                                     float tileScale = 8.0f,
                                     const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                     const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f),
                                     const std::vector<glm::vec3>& normals = {},
                                     const std::vector<glm::vec2>& uvs = {});

        // Helper to locate or create cache path in .cache/ subfolder
        KITE_API static std::filesystem::path GetCachePathFor(const std::filesystem::path& kiteTextPath);

        // Convert an OBJ model into .kiteasset structured text + auto-baked .kitebin cache
        KITE_API static bool ConvertOBJToKite(const std::filesystem::path& objPath,
                                     const std::filesystem::path& outKitePath,
                                     bool splitSubmeshes = true,
                                     int patternMode = 1,
                                     float tileScale = 8.0f,
                                     const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                     const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        // Convert glTF 2.0 (.gltf / .glb) into .kiteasset structured text + auto-baked .kitebin cache
        KITE_API static bool ConvertGLTFToKite(const std::filesystem::path& gltfPath,
                                      const std::filesystem::path& outKitePath,
                                      bool splitSubmeshes = true,
                                      int patternMode = 1,
                                      float tileScale = 8.0f,
                                      const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                      const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        // Convert FBX model (.fbx) into .kiteasset structured text + auto-baked .kitebin cache
        KITE_API static bool ConvertFBXToKite(const std::filesystem::path& fbxPath,
                                     const std::filesystem::path& outKitePath,
                                     bool splitSubmeshes = true,
                                     int patternMode = 1,
                                     float tileScale = 8.0f,
                                     const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                     const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        // Unified 3D auto-converter supporting .obj, .gltf, .glb, and .fbx
        KITE_API static bool AutoConvertModel(const std::filesystem::path& modelPath,
                                     const std::filesystem::path& outKitePath,
                                     bool splitSubmeshes = true,
                                     int patternMode = 1,
                                     float tileScale = 8.0f,
                                     const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                     const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        struct AssetCompileResult {
            size_t RecompiledCount = 0;
            size_t UpToDateCount = 0;
            size_t FailedCount = 0;
        };

        // Recursively inspect and re-bake modified .kiteasset mesh assets in a directory
        KITE_API static AssetCompileResult CompileAssetDirectory(const std::filesystem::path& assetDirectory, bool forceRebakeAll = false);

        // Reverse Mesh Export: Export .kiteasset / .kitebin meshes back into Wavefront .obj format
        KITE_API static bool ConvertKiteToOBJ(const std::filesystem::path& kitePath,
                                     const std::filesystem::path& outObjPath = {});

        // Export multi-part package subparts into individual .obj files in a folder
        KITE_API static bool ConvertKitePackagePartsToOBJ(const std::filesystem::path& manifestPath,
                                                 const std::filesystem::path& outDir = {});

        // Canonical .kiteasset PhysicsMaterial serialization & parsing (AssetKind::PhysicsMaterial)
        KITE_API static std::string SerializePhysicsMaterial(const KitePhysicsMaterialAsset& material);
        KITE_API static bool DeserializePhysicsMaterial(std::string_view source,
                                               KitePhysicsMaterialAsset& outMaterial,
                                               std::string* outError = nullptr);
        KITE_API static bool SavePhysicsMaterial(const std::filesystem::path& path,
                                        const KitePhysicsMaterialAsset& material,
                                        std::string* outError = nullptr);
        KITE_API static bool LoadPhysicsMaterial(const std::filesystem::path& path,
                                        KitePhysicsMaterialAsset& outMaterial,
                                        std::string* outError = nullptr);

        // Canonical .kiteasset PhysicsRagdoll serialization & parsing (AssetKind::PhysicsRagdoll)
        KITE_API static std::string SerializePhysicsRagdoll(const KitePhysicsRagdollAsset& ragdoll);
        KITE_API static bool DeserializePhysicsRagdoll(std::string_view source,
                                              KitePhysicsRagdollAsset& outRagdoll,
                                              std::string* outError = nullptr);
        KITE_API static bool SavePhysicsRagdoll(const std::filesystem::path& path,
                                       const KitePhysicsRagdollAsset& ragdoll,
                                       std::string* outError = nullptr);
        KITE_API static bool LoadPhysicsRagdoll(const std::filesystem::path& path,
                                       KitePhysicsRagdollAsset& outRagdoll,
                                       std::string* outError = nullptr);
    };

}
