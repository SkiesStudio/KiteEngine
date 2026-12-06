#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Types.hpp>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    enum class ShaderPrewarmBackend : u8 {
        DX12 = 0,
        Vulkan = 1
    };

    struct ShaderPrewarmArtifact {
        std::string VirtualPath;
        SHA256Digest ContentKey{};
        std::vector<u8> Bytes;
        std::string BackendTag;
        std::string Label;
    };

    struct ShaderPrewarmRequest {
        std::filesystem::path ShaderDirectory;
        std::filesystem::path AssetDirectory;
        std::string TargetBackends = "dx12,vulkan";
        std::vector<std::filesystem::path> MaterialGraphAssets;
        std::vector<std::filesystem::path> MaterialInstanceAssets;
        std::vector<std::filesystem::path> ParticleEmitterAssets;
        std::vector<std::filesystem::path> CustomShaderAssets;
        bool IncludeEngineShaders = true;
        bool StrictEngineInventory = false;
        DerivedCacheStore* DerivedCache = nullptr;
        SHA256Digest ProfileHash{};
        const std::atomic_bool* CancelFlag = nullptr;
    };

    struct ShaderPrewarmResult {
        bool Success = false;
        bool Cancelled = false;
        std::string ErrorMessage;
        std::vector<ShaderPrewarmArtifact> Artifacts;
        size_t CacheHits = 0;
        size_t CacheMisses = 0;
        size_t EngineShadersCompiled = 0;
        size_t InlineShadersCompiled = 0;
        size_t MaterialGraphBlobsCompiled = 0;
        size_t VFXGraphBlobsCompiled = 0;
        size_t CustomShadersCompiled = 0;
    };

    class ShaderPrewarmer {
    public:
        static bool ParseBackends(std::string_view spec,
                                  std::vector<ShaderPrewarmBackend>& outBackends,
                                  std::string& outError);

        static ShaderPrewarmResult Prewarm(const ShaderPrewarmRequest& request);
    };

} // namespace Kite
