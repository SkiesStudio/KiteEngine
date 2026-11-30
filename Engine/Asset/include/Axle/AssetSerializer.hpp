#pragma once
#include <Axle/CryptoHash.hpp>
#include <Axle/SectionedBinaryContainer.hpp>
#include <Axle/StaticMeshLOD.hpp>
#include <Axle/StaticMeshlet.hpp>
#include <Axle/StaticClusterDAG.hpp>
#include <Axle/Types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Axle {

    struct AxleMeshSource {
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
    };

    struct AxleLoadedMesh {
        AxleMeshSource SourceData;
        bool LoadedFromCache = false;
        bool Success = false;
    };

    struct AxleSubmeshSource {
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
    };

    struct AxlePackagePart {
        std::string Name;
        std::string RelativePath;
        glm::vec3 LocalTranslation{ 0.0f };
        glm::quat LocalRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 LocalScale{ 1.0f };
        AxleLoadedMesh LoadedMesh;
    };

    struct AxleLoadedPackage {
        std::string Name;
        std::vector<AxlePackagePart> Parts;
        glm::vec3 BoundingSize{ 1.0f };
        glm::vec3 HalfExtent{ 0.5f };
        bool IsPackage = false;
        bool Success = false;
    };

    struct AxleBinaryLoadDiagnostics {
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
        std::vector<std::string> Warnings;
    };

    class AssetSerializer {
    public:
        static constexpr uint32_t AXLEBIN_BASE_SCHEMA_VERSION = 3;
        static constexpr uint32_t AXLEBIN_M23_OPTIONAL_SCHEMA_VERSION = 1;

        // Structured text format (.axle) - AI & Human Editable
        static bool SaveToAxleText(const std::filesystem::path& path, const AxleMeshSource& mesh);
        static bool LoadFromAxleText(const std::filesystem::path& path, AxleMeshSource& outMesh);

        // Binary cache format (.axlebin AXDC v3) - Ultra-fast reading with M23 optional fallback
        static bool SerializeAxleBinaryToMemory(
            const AxleMeshSource& mesh,
            std::vector<uint8_t>& outBytes,
            const SHA256Digest& productKey = {},
            const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections = {});
        static bool SerializeAxleBinaryWithLODs(
            const AxleMeshSource& mesh,
            std::vector<uint8_t>& outBytes,
            const SHA256Digest& productKey = {},
            const StaticMeshLODProfile& lodProfile = {},
            bool generateLODs = true,
            const std::vector<SectionedBinaryWriter::SectionInput>& extraOptionalSections = {},
            StaticMeshLODChain* outBuiltChain = nullptr);
        static bool SerializeAxleBinaryWithDerived(
            const AxleMeshSource& mesh,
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
            StaticClusterDAGData* outBuiltClusterDAG = nullptr);
        static bool DeserializeAxleBinaryFromMemory(
            std::span<const uint8_t> bytes,
            AxleMeshSource& outMesh,
            AxleBinaryLoadDiagnostics* outDiagnostics = nullptr);
        static bool SaveToAxleBinary(const std::filesystem::path& binaryPath, const AxleMeshSource& mesh);
        static bool LoadFromAxleBinary(const std::filesystem::path& binaryPath,
                                       AxleMeshSource& outMesh,
                                       AxleBinaryLoadDiagnostics* outDiagnostics = nullptr);

        // High-level smart loader with automatic cache validation & re-baking
        static AxleLoadedMesh LoadMesh(const std::filesystem::path& axleTextPath);

        // Save multi-part package manifest (.axle)
        static bool SavePackageManifest(const std::filesystem::path& manifestPath,
                                        const std::string& packageName,
                                        const std::vector<AxlePackagePart>& parts,
                                        const glm::vec3& boundingSize,
                                        const glm::vec3& halfExtent);

        // Smart loader supporting both single mesh and multi-part package
        static AxleLoadedPackage LoadPackage(const std::filesystem::path& axlePath);

        // Export mesh data to .axle text file & binary cache
        static bool ExportMeshToAxle(const std::filesystem::path& axleTextPath,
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
        static std::filesystem::path GetCachePathFor(const std::filesystem::path& axleTextPath);

        // Convert an OBJ model into .axle structured text + auto-baked .axlebin cache
        static bool ConvertOBJToAxle(const std::filesystem::path& objPath,
                                     const std::filesystem::path& outAxlePath,
                                     bool splitSubmeshes = true,
                                     int patternMode = 1,
                                     float tileScale = 8.0f,
                                     const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                     const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        // Convert glTF 2.0 (.gltf / .glb) into .axle structured text + auto-baked .axlebin cache
        static bool ConvertGLTFToAxle(const std::filesystem::path& gltfPath,
                                      const std::filesystem::path& outAxlePath,
                                      bool splitSubmeshes = true,
                                      int patternMode = 1,
                                      float tileScale = 8.0f,
                                      const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                      const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        // Convert FBX model (.fbx) into .axle structured text + auto-baked .axlebin cache
        static bool ConvertFBXToAxle(const std::filesystem::path& fbxPath,
                                     const std::filesystem::path& outAxlePath,
                                     bool splitSubmeshes = true,
                                     int patternMode = 1,
                                     float tileScale = 8.0f,
                                     const glm::vec4& color1 = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f),
                                     const glm::vec4& color2 = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f));

        // Unified 3D auto-converter supporting .obj, .gltf, .glb, and .fbx
        static bool AutoConvertModel(const std::filesystem::path& modelPath,
                                     const std::filesystem::path& outAxlePath,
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

        // Recursively inspect and re-bake modified .axle assets in a directory
        static AssetCompileResult CompileAssetDirectory(const std::filesystem::path& assetDirectory, bool forceRebakeAll = false);

        // Reverse Mesh Export: Export .axle / .axlebin meshes back into Wavefront .obj format
        static bool ConvertAxleToOBJ(const std::filesystem::path& axlePath,
                                     const std::filesystem::path& outObjPath = {});

        // Export multi-part package subparts into individual .obj files in a folder
        static bool ConvertAxlePackagePartsToOBJ(const std::filesystem::path& manifestPath,
                                                 const std::filesystem::path& outDir = {});
    };

}
