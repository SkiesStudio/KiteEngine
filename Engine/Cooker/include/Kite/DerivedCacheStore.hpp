#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/Project.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct DerivedProductKeyInput {
        uint64_t CanonicalAssetUUID = 0;
        std::string NormalizedPath;
        SHA256Digest SourceContentHash{};
        SHA256Digest TransitiveDepsHash{};
        SHA256Digest CookProfileHash{};
        std::string ProducerTag;
        uint32_t ProducerSchemaVersion = 1;
        uint32_t ProducerToolVersion = 1;
    };

    struct DerivedCacheStatsSnapshot {
        uint64_t Hits = 0;
        uint64_t Misses = 0;
        uint64_t CorruptAutoRebuilds = 0;
        uint64_t Writes = 0;
    };

    class DerivedCacheStore {
    public:
        explicit DerivedCacheStore(std::filesystem::path cacheRoot);

        const std::filesystem::path& GetCacheRoot() const { return m_CacheRoot; }
        static std::filesystem::path DefaultCacheRootForProject(const std::filesystem::path& projectPath);

        static SHA256Digest ComputeProductKey(const DerivedProductKeyInput& input);
        static SHA256Digest ComputeCookProfileHash(const ProjectCookProfileConfig& profile);

        std::filesystem::path GetEntryPath(const SHA256Digest& key) const;

        bool TryGet(const SHA256Digest& key,
                    const char expectedDomainFourCC[4],
                    std::vector<uint8_t>& outBytes,
                    bool* outWasCorrupt = nullptr);

        bool Put(const SHA256Digest& key,
                 const char expectedDomainFourCC[4],
                 std::span<const uint8_t> bytes,
                 std::string* outError = nullptr);

        bool GetOrBuild(const SHA256Digest& key,
                        const char expectedDomainFourCC[4],
                        const std::function<bool(std::vector<uint8_t>&, std::string&)>& producer,
                        std::vector<uint8_t>& outBytes,
                        bool* outFromCache = nullptr,
                        std::string* outError = nullptr);

        DerivedCacheStatsSnapshot GetStats() const;

    private:
        std::filesystem::path m_CacheRoot;
        std::atomic<uint64_t> m_Hits{ 0 };
        std::atomic<uint64_t> m_Misses{ 0 };
        std::atomic<uint64_t> m_CorruptAutoRebuilds{ 0 };
        std::atomic<uint64_t> m_Writes{ 0 };
    };

} // namespace Kite
