#include <Kite/RHI/RHIDriverPipelineCache.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace Kite::RHI {

    namespace {
        const char* BackendCacheTag(nri::GraphicsAPI api) {
            switch (api) {
                case nri::GraphicsAPI::D3D12: return "dx12";
                case nri::GraphicsAPI::VK:    return "vulkan";
                default:                      return "rhi";
            }
        }

        bool ReadRawLocalFile(const std::filesystem::path& path, uint64_t maxBytes, std::vector<uint8_t>& outBytes) {
            outBytes.clear();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec) || ec) {
                return false;
            }
            const uint64_t fileSize = std::filesystem::file_size(path, ec);
            if (ec || fileSize == 0 || fileSize > maxBytes) {
                return false;
            }

            std::ifstream in(path, std::ios::binary);
            if (!in.is_open()) {
                return false;
            }
            outBytes.resize(static_cast<size_t>(fileSize));
            if (!in.read(reinterpret_cast<char*>(outBytes.data()), static_cast<std::streamsize>(fileSize))) {
                outBytes.clear();
                return false;
            }
            return true;
        }

        RHIDriverPipelineCache::Header BuildHeader(const nri::DeviceDesc& desc, uint64_t payloadSize, uint32_t payloadCRC32) {
            RHIDriverPipelineCache::Header hdr{};
            hdr.FormatVersion = RHIDriverPipelineCache::kFormatVersion;
            hdr.GraphicsAPI = static_cast<uint32_t>(desc.graphicsAPI);
            hdr.Vendor = static_cast<uint32_t>(desc.adapterDesc.vendor);
            hdr.DeviceId = desc.adapterDesc.deviceId;
            hdr.DriverVersion = desc.adapterDesc.driverVersion;
            hdr.NriVersion = static_cast<uint32_t>(desc.nriVersion);
            hdr.Architecture = static_cast<uint32_t>(desc.adapterDesc.architecture);
            hdr.AdapterUidLow = desc.adapterDesc.uid.low;
            hdr.AdapterUidHigh = desc.adapterDesc.uid.high;
            hdr.PayloadSize = payloadSize;
            hdr.PayloadCRC32 = payloadCRC32;
            hdr.HeaderFlags = static_cast<uint32_t>(sizeof(void*));
            return hdr;
        }
    } // namespace

    std::filesystem::path RHIDriverPipelineCache::GetDefaultDirectory() {
#ifdef _WIN32
        if (const wchar_t* overrideDir = _wgetenv(L"KITE_PSO_CACHE_DIR"); overrideDir && *overrideDir) {
            return std::filesystem::path(overrideDir);
        }
        if (const wchar_t* localAppData = _wgetenv(L"LOCALAPPDATA"); localAppData && *localAppData) {
            return std::filesystem::path(localAppData) / L"KiteEngine" / L"PSOCache";
        }
        if (const wchar_t* userProfile = _wgetenv(L"USERPROFILE"); userProfile && *userProfile) {
            return std::filesystem::path(userProfile) / L"AppData" / L"Local" / L"KiteEngine" / L"PSOCache";
        }
#else
        if (const char* overrideDir = std::getenv("KITE_PSO_CACHE_DIR"); overrideDir && *overrideDir) {
            return PathFromUtf8(overrideDir);
        }
        if (const char* xdgCache = std::getenv("XDG_CACHE_HOME"); xdgCache && *xdgCache) {
            return PathFromUtf8(xdgCache) / "KiteEngine" / "PSOCache";
        }
        if (const char* home = std::getenv("HOME"); home && *home) {
            return PathFromUtf8(home) / ".cache" / "KiteEngine" / "PSOCache";
        }
#endif
        std::error_code ec;
        auto tempDir = std::filesystem::temp_directory_path(ec);
        if (!ec && !tempDir.empty()) {
            return tempDir / "KiteEngine" / "PSOCache";
        }
        return std::filesystem::path("KiteEngine") / "PSOCache";
    }

    std::string RHIDriverPipelineCache::BuildCacheFilename(const nri::DeviceDesc& deviceDesc) {
        SHA256Hasher hasher;
        hasher.UpdateLengthFramed("KitePSOCacheV1");
        hasher.UpdateU32(static_cast<uint32_t>(deviceDesc.graphicsAPI));
        hasher.UpdateU32(static_cast<uint32_t>(deviceDesc.nriVersion));
        hasher.UpdateU32(static_cast<uint32_t>(deviceDesc.adapterDesc.vendor));
        hasher.UpdateU32(deviceDesc.adapterDesc.deviceId);
        hasher.UpdateU32(deviceDesc.adapterDesc.driverVersion);
        hasher.UpdateU32(static_cast<uint32_t>(deviceDesc.adapterDesc.architecture));
        hasher.UpdateU64(deviceDesc.adapterDesc.uid.low);
        hasher.UpdateU64(deviceDesc.adapterDesc.uid.high);
        hasher.UpdateU32(static_cast<uint32_t>(sizeof(void*)));
        const std::string hex16 = hasher.Finalize().ToHex().substr(0, 16);

        char deviceBuf[16]{};
        std::snprintf(deviceBuf, sizeof(deviceBuf), "%08x", static_cast<unsigned int>(deviceDesc.adapterDesc.deviceId));
        return std::string("pso_") + BackendCacheTag(deviceDesc.graphicsAPI) + "_" + deviceBuf + "_" + hex16 + ".kitepso";
    }

    bool RHIDriverPipelineCache::EncodeFile(const nri::DeviceDesc& deviceDesc, const void* payload, uint64_t payloadSize,
                                            std::vector<uint8_t>& outFileBytes, uint32_t* outPayloadCRC32) {
        outFileBytes.clear();
        if (!payload || payloadSize == 0 || payloadSize > kMaxPayloadBytes) {
            return false;
        }
        const uint32_t crc = ComputeCRC32(payload, static_cast<size_t>(payloadSize));
        if (outPayloadCRC32) {
            *outPayloadCRC32 = crc;
        }
        const Header hdr = BuildHeader(deviceDesc, payloadSize, crc);
        outFileBytes.resize(sizeof(Header) + static_cast<size_t>(payloadSize));
        std::memcpy(outFileBytes.data(), &hdr, sizeof(Header));
        std::memcpy(outFileBytes.data() + sizeof(Header), payload, static_cast<size_t>(payloadSize));
        return true;
    }

    bool RHIDriverPipelineCache::DecodeAndValidateFile(const std::vector<uint8_t>& fileBytes, const nri::DeviceDesc& expectedDesc,
                                                       std::span<const uint8_t>& outPayload, std::string* outReason,
                                                       uint32_t* outPayloadCRC32) {
        outPayload = {};
        if (outReason) outReason->clear();

        if (fileBytes.size() < sizeof(Header)) {
            if (outReason) *outReason = "PSO cache file truncated before header";
            return false;
        }

        Header hdr{};
        std::memcpy(&hdr, fileBytes.data(), sizeof(Header));
        if (std::memcmp(hdr.Magic, "APSO", 4) != 0) {
            if (outReason) *outReason = "PSO cache file magic mismatch";
            return false;
        }
        if (hdr.FormatVersion != kFormatVersion) {
            if (outReason) *outReason = "PSO cache format version mismatch";
            return false;
        }
        if (hdr.PayloadSize == 0 || hdr.PayloadSize > kMaxPayloadBytes) {
            if (outReason) *outReason = "PSO cache payload size out of bounds";
            return false;
        }
        if (fileBytes.size() != sizeof(Header) + static_cast<size_t>(hdr.PayloadSize)) {
            if (outReason) *outReason = "PSO cache payload size does not match file length";
            return false;
        }
        if (hdr.HeaderFlags != static_cast<uint32_t>(sizeof(void*))) {
            if (outReason) *outReason = "PSO cache pointer width mismatch";
            return false;
        }

        if (hdr.GraphicsAPI != static_cast<uint32_t>(expectedDesc.graphicsAPI) ||
            hdr.Vendor != static_cast<uint32_t>(expectedDesc.adapterDesc.vendor) ||
            hdr.DeviceId != expectedDesc.adapterDesc.deviceId ||
            hdr.DriverVersion != expectedDesc.adapterDesc.driverVersion ||
            hdr.NriVersion != static_cast<uint32_t>(expectedDesc.nriVersion) ||
            hdr.Architecture != static_cast<uint32_t>(expectedDesc.adapterDesc.architecture) ||
            hdr.AdapterUidLow != expectedDesc.adapterDesc.uid.low ||
            hdr.AdapterUidHigh != expectedDesc.adapterDesc.uid.high) {
            if (outReason) *outReason = "PSO cache hardware or driver identity mismatch";
            return false;
        }

        const auto payload = std::span<const uint8_t>(fileBytes.data() + sizeof(Header), static_cast<size_t>(hdr.PayloadSize));
        const uint32_t computedCRC = ComputeCRC32(payload.data(), payload.size());
        if (computedCRC != hdr.PayloadCRC32) {
            if (outReason) *outReason = "PSO cache payload CRC32 mismatch";
            return false;
        }

        if (outPayloadCRC32) {
            *outPayloadCRC32 = computedCRC;
        }
        outPayload = payload;
        return true;
    }

    bool RHIDriverPipelineCache::Init(nri::Device* device, const nri::CoreInterface& core, bool enabled,
                                      const std::filesystem::path& directoryOverride) {
        std::lock_guard lock(m_Mutex);
        m_Cache = nullptr;
        m_DeviceDesc = {};
        m_FilePath.clear();
        m_Stats = {};
        m_LoadedSize = 0;
        m_LoadedCRC32 = 0;
        m_Dirty.store(false, std::memory_order_release);

        if (!enabled) {
            m_Stats.Status = RHIDriverPipelineCacheStatus::Disabled;
            return true;
        }
        if (!device || !core.GetDeviceDesc || !core.CreatePipelineCache || !core.DestroyPipelineCache || !core.GetPipelineCacheData) {
            m_Stats.Status = RHIDriverPipelineCacheStatus::Unsupported;
            return true;
        }

        m_DeviceDesc = core.GetDeviceDesc(*device);
        if (!m_DeviceDesc.features.pipelineCache) {
            m_Stats.Status = RHIDriverPipelineCacheStatus::Unsupported;
            KITE_CORE_INFO("RHIDriverPipelineCache: native hardware pipeline cache unsupported on current adapter/backend");
            return true;
        }

        const std::filesystem::path dir = directoryOverride.empty() ? GetDefaultDirectory() : directoryOverride;
        if (dir.empty()) {
            m_Stats.Status = RHIDriverPipelineCacheStatus::Disabled;
            return true;
        }

        m_FilePath = dir / BuildCacheFilename(m_DeviceDesc);
        m_Stats.FilePath = PathToUtf8(m_FilePath);

        bool recreatedAfterInvalidation = false;
        std::error_code ec;
        if (std::filesystem::exists(m_FilePath, ec) && !ec) {
            std::vector<uint8_t> fileBytes;
            if (ReadRawLocalFile(m_FilePath, sizeof(Header) + kMaxPayloadBytes, fileBytes)) {
                std::span<const uint8_t> payload;
                std::string reason;
                uint32_t crc = 0;
                if (DecodeAndValidateFile(fileBytes, m_DeviceDesc, payload, &reason, &crc)) {
                    nri::PipelineCacheDesc cacheDesc{};
                    cacheDesc.data = payload.data();
                    cacheDesc.size = static_cast<uint64_t>(payload.size());
                    const nri::Result res = core.CreatePipelineCache(*device, cacheDesc, m_Cache);
                    if (res == nri::Result::SUCCESS && m_Cache) {
                        m_Stats.Status = RHIDriverPipelineCacheStatus::LoadedFromDisk;
                        m_Stats.LoadedPayloadBytes = static_cast<uint64_t>(payload.size());
                        m_LoadedSize = static_cast<uint64_t>(payload.size());
                        m_LoadedCRC32 = crc;
                        KITE_CORE_INFO("RHIDriverPipelineCache: loaded {0} bytes from '{1}'",
                                       m_Stats.LoadedPayloadBytes, m_Stats.FilePath);
                        return true;
                    }
                    m_Cache = nullptr;
                    recreatedAfterInvalidation = true;
                    m_Stats.InvalidationRecreateCount++;
                    m_Dirty.store(true, std::memory_order_release);
                    if (res == nri::Result::OUT_OF_DATE) {
                        m_Stats.DriverReturnedOutOfDate = true;
                        KITE_CORE_WARN("RHIDriverPipelineCache: driver reported OUT_OF_DATE for '{0}'; recreating empty cache",
                                       m_Stats.FilePath);
                    } else {
                        KITE_CORE_WARN("RHIDriverPipelineCache: CreatePipelineCache rejected cached blob in '{0}' (code {1}); recreating empty cache",
                                       m_Stats.FilePath, static_cast<uint32_t>(res));
                    }
                } else {
                    recreatedAfterInvalidation = true;
                    m_Stats.InvalidationRecreateCount++;
                    m_Dirty.store(true, std::memory_order_release);
                    KITE_CORE_WARN("RHIDriverPipelineCache: ignoring stale/corrupt file '{0}' ({1}); recreating empty cache",
                                   m_Stats.FilePath, reason);
                }
            } else {
                recreatedAfterInvalidation = true;
                m_Stats.InvalidationRecreateCount++;
                m_Dirty = true;
                KITE_CORE_WARN("RHIDriverPipelineCache: failed to read cache file '{0}'; recreating empty cache",
                               m_Stats.FilePath);
            }
        }

        nri::PipelineCacheDesc emptyDesc{};
        emptyDesc.data = nullptr;
        emptyDesc.size = 0;
        const nri::Result emptyRes = core.CreatePipelineCache(*device, emptyDesc, m_Cache);
        if (emptyRes != nri::Result::SUCCESS || !m_Cache) {
            m_Cache = nullptr;
            m_Stats.Status = RHIDriverPipelineCacheStatus::Failed;
            KITE_CORE_WARN("RHIDriverPipelineCache: failed to initialize empty nri::PipelineCache (code {0})",
                           static_cast<uint32_t>(emptyRes));
            return false;
        }

        m_Stats.Status = recreatedAfterInvalidation
            ? RHIDriverPipelineCacheStatus::RecreatedAfterInvalidation
            : RHIDriverPipelineCacheStatus::ColdEmpty;
        KITE_CORE_INFO("RHIDriverPipelineCache: initialized empty driver cache ({0}) at '{1}'",
                       recreatedAfterInvalidation ? "recreated" : "cold", m_Stats.FilePath);
        return true;
    }

    bool RHIDriverPipelineCache::Save(const nri::CoreInterface& core, bool force) {
        std::lock_guard lock(m_Mutex);
        if (!m_Cache || !core.GetPipelineCacheData || m_FilePath.empty()) {
            return false;
        }

        uint64_t blobSize = 0;
        nri::Result res = core.GetPipelineCacheData(*m_Cache, nullptr, blobSize);
        if (res != nri::Result::SUCCESS || blobSize == 0 || blobSize > kMaxPayloadBytes) {
            return false;
        }

        std::vector<uint8_t> payload(static_cast<size_t>(blobSize));
        uint64_t actualSize = blobSize;
        res = core.GetPipelineCacheData(*m_Cache, payload.data(), actualSize);
        if (res != nri::Result::SUCCESS || actualSize == 0 || actualSize > kMaxPayloadBytes) {
            return false;
        }
        payload.resize(static_cast<size_t>(actualSize));

        const uint32_t crc = ComputeCRC32(payload.data(), payload.size());
        std::error_code ec;
        const bool existsOnDisk = std::filesystem::is_regular_file(m_FilePath, ec) && !ec;
        if (!force && existsOnDisk && !m_Dirty.load(std::memory_order_acquire) &&
            actualSize == m_LoadedSize && crc == m_LoadedCRC32) {
            return true;
        }

        std::vector<uint8_t> fileBytes;
        if (!EncodeFile(m_DeviceDesc, payload.data(), payload.size(), fileBytes)) {
            return false;
        }

        std::string writeError;
        if (!FileSystem::WriteBinaryFileAtomically(m_FilePath, fileBytes.data(), fileBytes.size(), &writeError)) {
            KITE_CORE_WARN("RHIDriverPipelineCache: failed to save '{0}': {1}", m_Stats.FilePath, writeError);
            return false;
        }

        m_LoadedSize = actualSize;
        m_LoadedCRC32 = crc;
        m_Dirty.store(false, std::memory_order_release);
        m_Stats.SavedPayloadBytes = actualSize;
        m_Stats.SaveCount++;
        KITE_CORE_INFO("RHIDriverPipelineCache: saved {0} bytes to '{1}'", actualSize, m_Stats.FilePath);
        return true;
    }

    void RHIDriverPipelineCache::Shutdown(const nri::CoreInterface& core) {
        std::lock_guard lock(m_Mutex);
        if (m_Cache) {
            if (core.DestroyPipelineCache) {
                core.DestroyPipelineCache(m_Cache);
            }
            m_Cache = nullptr;
        }
    }

} // namespace Kite::RHI
