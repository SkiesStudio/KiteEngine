#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace Kite {

    namespace {

        std::atomic<uint64_t> s_TempCounter{ 0 };

        uint64_t CurrentProcessId() {
#ifdef _WIN32
            return static_cast<uint64_t>(GetCurrentProcessId());
#else
            return 0ull;
#endif
        }

        uint64_t CurrentThreadIdHash() {
            return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        }

        bool ReadAllBytes(const std::filesystem::path& p, std::vector<uint8_t>& outBytes) {
            outBytes.clear();
            for (int attempt = 0; attempt < 8; ++attempt) {
                std::ifstream in(p, std::ios::binary | std::ios::ate);
                if (in.is_open()) {
                    const std::streamoff size = in.tellg();
                    if (size < 0) return false;
                    outBytes.resize(static_cast<size_t>(size));
                    in.seekg(0, std::ios::beg);
                    if (size > 0 && !in.read(reinterpret_cast<char*>(outBytes.data()), size)) {
                        outBytes.clear();
                        return false;
                    }
                    return true;
                }
                std::error_code ec;
                if (!std::filesystem::exists(p, ec)) {
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        }

        bool ValidateContainerBytes(std::span<const uint8_t> bytes,
                                    const SHA256Digest& expectedKey,
                                    const char expectedDomainFourCC[4],
                                    std::string* outError) {
            SectionedBinaryReader reader;
            if (!reader.Parse(bytes, expectedDomainFourCC, outError)) {
                return false;
            }
            if (reader.ProductKey() != expectedKey) {
                if (outError) *outError = "KTDC ProductKey mismatch";
                return false;
            }
            if (!reader.ValidateAllSections(outError)) {
                return false;
            }
            return true;
        }

    } // namespace

    DerivedCacheStore::DerivedCacheStore(std::filesystem::path cacheRoot)
        : m_CacheRoot(std::move(cacheRoot)) {}

    std::filesystem::path DerivedCacheStore::DefaultCacheRootForProject(const std::filesystem::path& projectPath) {
        if (projectPath.empty()) return {};
        return projectPath.parent_path() / "Intermediate" / "DerivedCache";
    }

    SHA256Digest DerivedCacheStore::ComputeProductKey(const DerivedProductKeyInput& input) {
        SHA256Hasher hasher;
        hasher.Update("KITE_DERIVED_KEY_V1");
        hasher.UpdateU64(input.CanonicalAssetUUID);
        hasher.UpdateLengthFramed(input.NormalizedPath);
        hasher.Update(input.SourceContentHash.Bytes.data(), input.SourceContentHash.Bytes.size());
        hasher.Update(input.TransitiveDepsHash.Bytes.data(), input.TransitiveDepsHash.Bytes.size());
        hasher.Update(input.CookProfileHash.Bytes.data(), input.CookProfileHash.Bytes.size());
        hasher.UpdateLengthFramed(input.ProducerTag);
        hasher.UpdateU32(input.ProducerSchemaVersion);
        hasher.UpdateU32(input.ProducerToolVersion);
        return hasher.Finalize();
    }

    SHA256Digest DerivedCacheStore::ComputeCookProfileHash(const ProjectCookProfileConfig& profile) {
        SHA256Hasher hasher;
        hasher.Update("KITE_COOK_PROFILE_V1");
        hasher.UpdateLengthFramed(profile.Name);
        hasher.UpdateU32(profile.MaxTextureResolution);
        hasher.UpdateLengthFramed(profile.TextureCompressionPolicy);
        hasher.UpdateU32(static_cast<uint32_t>(profile.CompressionLevel));
        hasher.UpdateU32(profile.RejectOversizedTextures ? 1u : 0u);
        hasher.UpdateU32(profile.GenerateMeshLODs ? 1u : 0u);
        hasher.UpdateU32(profile.MaxMeshLODLevels);
        hasher.UpdateU32(profile.GenerateMeshlets ? 1u : 0u);
        hasher.UpdateU32(profile.GenerateVirtualGeometryPages ? 1u : 0u);
        return hasher.Finalize();
    }

    std::filesystem::path DerivedCacheStore::GetEntryPath(const SHA256Digest& key) const {
        const std::string hex = key.ToHex();
        return m_CacheRoot / hex.substr(0, 2) / (hex + ".ktdc");
    }

    bool DerivedCacheStore::TryGet(const SHA256Digest& key,
                                   const char expectedDomainFourCC[4],
                                   std::vector<uint8_t>& outBytes,
                                   bool* outWasCorrupt) {
        if (outWasCorrupt) *outWasCorrupt = false;
        outBytes.clear();

        if (m_CacheRoot.empty()) return false;
        const std::filesystem::path entryPath = GetEntryPath(key);

        std::error_code ec;
        if (!std::filesystem::is_regular_file(entryPath, ec)) {
            return false;
        }

        std::vector<uint8_t> bytes;
        if (!ReadAllBytes(entryPath, bytes)) {
            return false;
        }

        std::string validationErr;
        if (!ValidateContainerBytes(bytes, key, expectedDomainFourCC, &validationErr)) {
            KITE_WARN("DerivedCacheStore: Corrupt or mismatched entry '{0}' ({1}); auto-rebuilding",
                      PathToUtf8(entryPath), validationErr);
            std::filesystem::remove(entryPath, ec);
            if (outWasCorrupt) *outWasCorrupt = true;
            m_CorruptAutoRebuilds.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        outBytes = std::move(bytes);
        m_Hits.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool DerivedCacheStore::Put(const SHA256Digest& key,
                                const char expectedDomainFourCC[4],
                                std::span<const uint8_t> bytes,
                                std::string* outError) {
        if (outError) outError->clear();
        if (m_CacheRoot.empty()) {
            if (outError) *outError = "DerivedCacheStore cacheRoot is empty";
            return false;
        }

        if (!ValidateContainerBytes(bytes, key, expectedDomainFourCC, outError)) {
            return false;
        }

        const std::filesystem::path entryPath = GetEntryPath(key);
        std::error_code ec;
        std::filesystem::create_directories(entryPath.parent_path(), ec);
        if (ec) {
            if (outError) *outError = "Failed creating DerivedCache shard dir: " + ec.message();
            return false;
        }

        const uint64_t seq = s_TempCounter.fetch_add(1, std::memory_order_relaxed);
        std::ostringstream tmpSuffix;
        tmpSuffix << ".tmp." << CurrentProcessId() << "." << CurrentThreadIdHash() << "." << seq;
        std::filesystem::path tmpPath = entryPath;
        tmpPath += PathFromUtf8(tmpSuffix.str());

        {
            std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                if (outError) *outError = "Failed opening temp cache file: " + PathToUtf8(tmpPath);
                return false;
            }
            if (!bytes.empty()) {
                out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            }
            out.flush();
            if (!out.good()) {
                std::filesystem::remove(tmpPath, ec);
                if (outError) *outError = "Failed writing temp cache file: " + PathToUtf8(tmpPath);
                return false;
            }
        }

        bool renamed = false;
        for (int attempt = 0; attempt < 16 && !renamed; ++attempt) {
#ifdef _WIN32
            if (MoveFileExW(tmpPath.c_str(), entryPath.c_str(),
                            MOVEFILE_REPLACE_EXISTING) != 0) {
                renamed = true;
                break;
            }
#else
            std::filesystem::rename(tmpPath, entryPath, ec);
            if (!ec) {
                renamed = true;
                break;
            }
#endif
            // If another worker already committed a valid entry at entryPath, accept it cleanly.
            std::vector<uint8_t> existing;
            std::string existingErr;
            if (ReadAllBytes(entryPath, existing) &&
                ValidateContainerBytes(existing, key, expectedDomainFourCC, &existingErr)) {
                std::filesystem::remove(tmpPath, ec);
                m_Writes.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        if (!renamed) {
            std::filesystem::remove(tmpPath, ec);
            if (outError) *outError = "Failed atomic rename into DerivedCache: " + PathToUtf8(entryPath);
            return false;
        }

        m_Writes.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool DerivedCacheStore::GetOrBuild(const SHA256Digest& key,
                                       const char expectedDomainFourCC[4],
                                       const std::function<bool(std::vector<uint8_t>&, std::string&)>& producer,
                                       std::vector<uint8_t>& outBytes,
                                       bool* outFromCache,
                                       std::string* outError) {
        if (outFromCache) *outFromCache = false;
        if (outError) outError->clear();
        outBytes.clear();

        bool wasCorrupt = false;
        if (TryGet(key, expectedDomainFourCC, outBytes, &wasCorrupt)) {
            if (outFromCache) *outFromCache = true;
            return true;
        }

        m_Misses.fetch_add(1, std::memory_order_relaxed);
        if (!producer) {
            if (outError) *outError = "DerivedCacheStore producer callback is null";
            return false;
        }

        std::string produceErr;
        if (!producer(outBytes, produceErr)) {
            if (outError) *outError = produceErr.empty() ? "DerivedCache producer failed" : produceErr;
            outBytes.clear();
            return false;
        }

        std::string putErr;
        if (!Put(key, expectedDomainFourCC, outBytes, &putErr)) {
            if (outError) *outError = putErr;
            return false;
        }
        return true;
    }

    DerivedCacheStatsSnapshot DerivedCacheStore::GetStats() const {
        DerivedCacheStatsSnapshot snap;
        snap.Hits = m_Hits.load(std::memory_order_relaxed);
        snap.Misses = m_Misses.load(std::memory_order_relaxed);
        snap.CorruptAutoRebuilds = m_CorruptAutoRebuilds.load(std::memory_order_relaxed);
        snap.Writes = m_Writes.load(std::memory_order_relaxed);
        return snap;
    }

} // namespace Kite
