#pragma once
#include <Kite/Types.hpp>
#include <Kite/Package.hpp>
#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Kite {

    enum class CookProfile : u8 {
        Development = 0,
        Shipping = 1
    };

    struct AssetDependencyClosure {
        std::vector<std::string> RequiredRuntimeRefs;
        std::vector<std::string> EditorOnlyRefs;
    };

    struct CookSettings {
        std::filesystem::path ProjectPath;                 // Path to active .kiteproj
        std::filesystem::path AssetDirectory;              // Path to assets root (if empty, auto-detected via FileSystem)
        std::filesystem::path OutputDirectory = "Export";  // Target export directory
        std::string PackageName = "Data.kitepak";          // Name of monolithic package archive
        bool BakeMeshesToBinary = true;                    // Pre-compile text .kiteasset meshes to fast binary .kitebin
        bool CookTextures = true;                          // Compress/cook textures into .kitetex + CookManifest
        bool CookPhysicsShapes = true;                     // Cook Mesh/ConvexHull colliders into derived/phys/*.kitephys + CookManifest
        bool CookNavMeshes = true;                         // Cook NavMeshVolumes into *.kitenav via DerivedCacheStore into Data.kitepak
        bool StripRawCookedTextures = false;               // Omit raw .png/.tga/.hdr from Data.kitepak when cooked
        bool IncludeShaders = true;                        // Bundle Engine shaders (Checkerboard, Skybox, etc.)
        bool PrewarmShaders = true;                        // Compile DXIL/SPIR-V .kiteshader blobs + REFL into Data.kitepak
        std::filesystem::path ShaderDirectory;             // Explicit product resources; no cwd fallback when supplied
        std::filesystem::path ExecutableDirectory;         // Explicit build output; no cross-config fallback when set
        bool CopyExecutables = true;                       // Bundle KiteRuntime.exe & KiteScripts.dll
        bool RequireScriptsDll = true;                     // Matched legacy development player only; shipping scripts are static
        CookProfile Profile = CookProfile::Development;    // Development vs Shipping cook profile
        std::string TargetBackends = "dx12,vulkan";        // Shader prewarm backends
        bool EnableDerivedCache = true;                    // Enable <ProjectRoot>/Intermediate/DerivedCache when active
        std::filesystem::path DerivedCacheDirectory;       // Optional explicit derived cache directory override
        bool RunAssetLintPreflight = false;                // Run AssetLinter before writing staging/output directories
        bool LintWarningsAsErrors = false;                 // Elevate lint warnings when RunAssetLintPreflight is true
        std::filesystem::path EnginePluginRoot;            // Engine Plugins root forwarded to AssetLinter / CookGraphBuilder
        bool VerifyStagedPackageIntegrity = true;          // Run Package::VerifyIntegrity on staged archive before publication
        bool VerifyStagedRuntimeContent = true;            // Run staged KiteRuntime --check-content when player is bundled
        std::string ToolchainInfo;                         // Optional deterministic toolchain metadata recorded in ExportReceipt.json
        const std::atomic_bool* CancelFlag = nullptr;      // Optional cooperative cancellation flag
        // Composition-owned validation runs before opening or modifying output.
        std::function<bool(std::string&)> Preflight;
        std::function<bool(const std::filesystem::path&, std::string&)> ValidatePluginDocument;
        std::function<bool(const std::filesystem::path&, AssetDependencyClosure&, std::string&)> InspectAssetDependencies;
    };

    struct CookResult {
        bool Success = false;
        bool Cancelled = false;
        std::filesystem::path PackagePath;
        std::filesystem::path ReceiptPath;
        std::string PackageSHA256;
        size_t PackageEntryCount = 0;
        size_t TotalAssetsCooked = 0;
        size_t TexturesCooked = 0;
        size_t PhysicsShapesCooked = 0;
        size_t NavMeshesCooked = 0;
        size_t ShadersPrewarmed = 0;
        size_t DerivedCacheHits = 0;
        size_t DerivedCacheMisses = 0;
        uint64_t PackageSizeBytes = 0;
        std::string ErrorMessage;
        bool RuntimeCopied = false;
        bool ScriptsCopied = false;
        bool VerifiedPackageIntegrity = false;
        bool VerifiedRuntimeContent = false;
    };

    class ProjectCooker {
    public:
        using ProgressCallback = std::function<void(const std::string& currentAsset, float progress)>;

        static CookResult CookProject(const CookSettings& settings, ProgressCallback progressCb = nullptr);
        static CookResult PackProject(const CookSettings& settings, ProgressCallback progressCb = nullptr);
    };

}
