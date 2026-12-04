#include <Kite/Package.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <lz4.h>
#include <lz4hc.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstring>
#include <fstream>
#include <limits>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Kite {

    namespace {
        bool SafeAddU64(uint64_t a, uint64_t b, uint64_t& out) {
            if (a > (std::numeric_limits<uint64_t>::max)() - b) {
                return false;
            }
            out = a + b;
            return true;
        }

        void SetErr(std::string* outError, const std::string& msg) {
            if (outError) {
                *outError = msg;
            }
        }

        template <typename T>
        void AppendPod(std::vector<uint8_t>& buf, const T& value) {
            const size_t offset = buf.size();
            buf.resize(offset + sizeof(T));
            std::memcpy(buf.data() + offset, &value, sizeof(T));
        }

        template <typename T>
        bool ReadPod(const std::vector<uint8_t>& buf, size_t& cursor, T& outValue) {
            if (cursor > buf.size() || sizeof(T) > buf.size() - cursor) {
                return false;
            }
            std::memcpy(&outValue, buf.data() + cursor, sizeof(T));
            cursor += sizeof(T);
            return true;
        }

#ifdef _WIN32
        HANDLE OpenNativeReadHandle(const std::filesystem::path& filepath, uint64_t& outFileSize, std::string* outError) {
            HANDLE h = CreateFileW(
                filepath.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_OVERLAPPED,
                nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                SetErr(outError, "Failed to open package file '" + PathToUtf8(filepath) + "' (Win32 error " + std::to_string(GetLastError()) + ")");
                return INVALID_HANDLE_VALUE;
            }
            LARGE_INTEGER li{};
            if (!GetFileSizeEx(h, &li) || li.QuadPart < 0) {
                SetErr(outError, "Failed to query package file size '" + PathToUtf8(filepath) + "'");
                CloseHandle(h);
                return INVALID_HANDLE_VALUE;
            }
            outFileSize = static_cast<uint64_t>(li.QuadPart);
            return h;
        }

        struct ThreadReadEvent {
            HANDLE Event = nullptr;
            ThreadReadEvent() : Event(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
            ~ThreadReadEvent() {
                if (Event) {
                    CloseHandle(Event);
                }
            }
        };

        bool ReadAllWin64(HANDLE handle, uint64_t offset, void* dst, uint64_t size, std::string* outError) {
            if (size == 0) {
                return true;
            }
            if (!dst || handle == INVALID_HANDLE_VALUE) {
                SetErr(outError, "Invalid read handle or destination buffer");
                return false;
            }
            thread_local ThreadReadEvent t_Event;
            if (!t_Event.Event) {
                SetErr(outError, "Failed to create thread-local OVERLAPPED event");
                return false;
            }

            uint8_t* outPtr = static_cast<uint8_t*>(dst);
            uint64_t remaining = size;
            uint64_t pos = offset;
            constexpr uint64_t kMaxChunkBytes = 32ULL * 1024ULL * 1024ULL;

            while (remaining > 0) {
                const DWORD chunkTarget = static_cast<DWORD>((std::min)(remaining, kMaxChunkBytes));
                OVERLAPPED ov{};
                ov.Offset = static_cast<DWORD>(pos & 0xFFFFFFFFULL);
                ov.OffsetHigh = static_cast<DWORD>((pos >> 32) & 0xFFFFFFFFULL);
                ov.hEvent = t_Event.Event;
                ResetEvent(ov.hEvent);

                DWORD bytesRead = 0;
                const BOOL ok = ReadFile(handle, outPtr, chunkTarget, &bytesRead, &ov);
                if (!ok) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_IO_PENDING) {
                        if (!GetOverlappedResult(handle, &ov, &bytesRead, TRUE)) {
                            SetErr(outError, "Overlapped read failed at offset " + std::to_string(pos) + " (Win32 error " + std::to_string(GetLastError()) + ")");
                            return false;
                        }
                    } else {
                        SetErr(outError, "ReadFile failed at offset " + std::to_string(pos) + " (Win32 error " + std::to_string(err) + ")");
                        return false;
                    }
                }
                if (bytesRead == 0) {
                    SetErr(outError, "Unexpected EOF while reading offset " + std::to_string(pos));
                    return false;
                }
                outPtr += bytesRead;
                pos += bytesRead;
                remaining -= bytesRead;
            }
            return true;
        }

        bool WriteAllWin64(HANDLE handle, const void* src, uint64_t size, std::string* outError) {
            if (size == 0) return true;
            if (!src || handle == INVALID_HANDLE_VALUE) {
                SetErr(outError, "Invalid write handle or buffer");
                return false;
            }
            const uint8_t* ptr = static_cast<const uint8_t*>(src);
            uint64_t remaining = size;
            constexpr uint64_t kMaxChunkBytes = 32ULL * 1024ULL * 1024ULL;
            while (remaining > 0) {
                const DWORD chunk = static_cast<DWORD>((std::min)(remaining, kMaxChunkBytes));
                DWORD written = 0;
                if (!WriteFile(handle, ptr, chunk, &written, nullptr) || written == 0) {
                    SetErr(outError, "WriteFile failed (Win32 error " + std::to_string(GetLastError()) + ")");
                    return false;
                }
                ptr += written;
                remaining -= written;
            }
            return true;
        }
#else
        bool ReadAllPosix64(int fd, uint64_t offset, void* dst, uint64_t size, std::string* outError) {
            if (size == 0) return true;
            if (!dst || fd < 0) {
                SetErr(outError, "Invalid POSIX descriptor or destination buffer");
                return false;
            }
            uint8_t* outPtr = static_cast<uint8_t*>(dst);
            uint64_t remaining = size;
            uint64_t pos = offset;
            while (remaining > 0) {
                const size_t chunk = static_cast<size_t>((std::min<uint64_t>)(remaining, 32ULL * 1024ULL * 1024ULL));
                const ssize_t n = pread(fd, outPtr, chunk, static_cast<off_t>(pos));
                if (n < 0) {
                    if (errno == EINTR) continue;
                    SetErr(outError, "pread failed at offset " + std::to_string(pos));
                    return false;
                }
                if (n == 0) {
                    SetErr(outError, "Unexpected EOF while reading offset " + std::to_string(pos));
                    return false;
                }
                outPtr += n;
                pos += static_cast<uint64_t>(n);
                remaining -= static_cast<uint64_t>(n);
            }
            return true;
        }

        bool WriteAllPosix64(int fd, const void* src, uint64_t size, std::string* outError) {
            if (size == 0) return true;
            const uint8_t* ptr = static_cast<const uint8_t*>(src);
            uint64_t remaining = size;
            while (remaining > 0) {
                const size_t chunk = static_cast<size_t>((std::min<uint64_t>)(remaining, 32ULL * 1024ULL * 1024ULL));
                const ssize_t n = write(fd, ptr, chunk);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    SetErr(outError, "POSIX write failed");
                    return false;
                }
                if (n == 0) {
                    SetErr(outError, "POSIX write returned 0 bytes");
                    return false;
                }
                ptr += n;
                remaining -= static_cast<uint64_t>(n);
            }
            return true;
        }
#endif
    } // namespace

    uint32_t PackageWriter::CalculateCRC32(const void* data, size_t size) {
        return Kite::ComputeCRC32(data, size);
    }

    std::string Package::NormalizePath(const std::string& path) {
        std::string p = path;
        std::replace(p.begin(), p.end(), '\\', '/');

        while (p.rfind("./", 0) == 0) {
            p = p.substr(2);
        }
        while (!p.empty() && p[0] == '/') {
            p = p.substr(1);
        }

        static const std::vector<std::string> prefixes = {
            "Editor/assets/",
            "Sandbox/assets/",
            "assets/",
            "Engine/Resources/",
            "Resources/"
        };

        for (const auto& prefix : prefixes) {
            if (p.rfind(prefix, 0) == 0) {
                p = p.substr(prefix.length());
                break;
            }
        }

        if (p.rfind("Shaders/", 0) == 0) {
            p = "shaders/" + p.substr(8);
        }

        return p;
    }

    bool Package::ValidateHeaderBounds(const PackageHeader& header, uint64_t fileSizeBytes, std::string* outError) {
        if (std::memcmp(header.Magic, "KTPK", 4) != 0) {
            SetErr(outError, "Invalid package magic header (expected 'KTPK')");
            return false;
        }
        if (header.Version != PackageLimits::kFormatVersion) {
            SetErr(outError, "Unsupported KTPK version " + std::to_string(header.Version) + " (expected v2)");
            return false;
        }
        if (header.Flags != 0 || header.Reserved != 0) {
            SetErr(outError, "Unsupported KTPK header flags or reserved bits");
            return false;
        }
        if (fileSizeBytes < sizeof(PackageHeader)) {
            SetErr(outError, "Package file smaller than KTPK v2 header");
            return false;
        }
        if (header.EntryCount > PackageLimits::kMaxEntryCount) {
            SetErr(outError, "Package entry count exceeds limit");
            return false;
        }
        if (header.DataOffset < sizeof(PackageHeader) || header.DataOffset > fileSizeBytes) {
            SetErr(outError, "Invalid DataOffset in KTPK v2 header");
            return false;
        }
        uint64_t dataEnd = 0;
        if (!SafeAddU64(header.DataOffset, header.TotalDataSize, dataEnd) || dataEnd > fileSizeBytes) {
            SetErr(outError, "Data section extends past end of package file");
            return false;
        }
        if (header.TableOfContentsOffset < dataEnd || header.TableOfContentsOffset > fileSizeBytes) {
            SetErr(outError, "Invalid TableOfContentsOffset or overlap with data section");
            return false;
        }
        if (header.TableOfContentsSize > PackageLimits::kMaxTOCBytes) {
            SetErr(outError, "Table of contents exceeds size limit");
            return false;
        }
        uint64_t tocEnd = 0;
        if (!SafeAddU64(header.TableOfContentsOffset, header.TableOfContentsSize, tocEnd) || tocEnd > fileSizeBytes) {
            SetErr(outError, "Table of contents extends past end of package file");
            return false;
        }
        if (header.EntryCount == 0) {
            if (header.TableOfContentsSize != 0 || header.TotalDataSize != 0) {
                SetErr(outError, "Empty archive must have zero TOC and data sizes");
                return false;
            }
        } else {
            const uint64_t minEntryBytes = static_cast<uint64_t>(header.EntryCount) * 44ULL;
            if (header.TableOfContentsSize < minEntryBytes) {
                SetErr(outError, "Truncated TOC: byte size smaller than minimum entry headers");
                return false;
            }
        }
        return true;
    }

    bool Package::ValidateEntryBounds(const PackageHeader& header, const PackageEntry& entry, uint64_t fileSizeBytes, std::string* outError) {
        if (entry.VirtualPath.empty() || entry.VirtualPath.size() > PackageLimits::kMaxVirtualPathBytes) {
            SetErr(outError, "Invalid empty or oversized virtual path in TOC");
            return false;
        }
        if (entry.Size > PackageLimits::kMaxEntryUncompressedBytes) {
            SetErr(outError, "Entry uncompressed size exceeds limit for '" + entry.VirtualPath + "'");
            return false;
        }
        if (entry.CompressedSize > PackageLimits::kMaxCompressedEntryBytes) {
            SetErr(outError, "Entry compressed size exceeds limit for '" + entry.VirtualPath + "'");
            return false;
        }

        if (entry.Compression == static_cast<uint32_t>(PackageCompressionCodec::None)) {
            if (entry.CompressedSize != entry.Size) {
                SetErr(outError, "Uncompressed entry CompressedSize != Size for '" + entry.VirtualPath + "'");
                return false;
            }
        } else if (entry.Compression == static_cast<uint32_t>(PackageCompressionCodec::LZ4_HC)) {
            if (entry.Size == 0 || entry.CompressedSize == 0 ||
                entry.Size > static_cast<uint64_t>((std::numeric_limits<int>::max)()) ||
                entry.CompressedSize > static_cast<uint64_t>((std::numeric_limits<int>::max)())) {
                SetErr(outError, "Invalid LZ4 entry sizes for '" + entry.VirtualPath + "'");
                return false;
            }
        } else {
            SetErr(outError, "Unsupported compression codec " + std::to_string(entry.Compression) + " for '" + entry.VirtualPath + "'");
            return false;
        }

        uint64_t dataEnd = 0;
        if (!SafeAddU64(header.DataOffset, header.TotalDataSize, dataEnd) || dataEnd > fileSizeBytes) {
            SetErr(outError, "Invalid package data bounds");
            return false;
        }
        if (entry.Offset < header.DataOffset || entry.Offset > dataEnd) {
            SetErr(outError, "Entry offset outside data region for '" + entry.VirtualPath + "'");
            return false;
        }
        uint64_t entryEnd = 0;
        if (!SafeAddU64(entry.Offset, entry.CompressedSize, entryEnd) || entryEnd > dataEnd) {
            SetErr(outError, "Entry payload extends outside data region for '" + entry.VirtualPath + "'");
            return false;
        }
        return true;
    }

    Package::~Package() {
        Close();
    }

    bool Package::ReadAtOffset(uint64_t offset, void* dst, uint64_t size, std::string* outError) const {
#ifdef _WIN32
        return ReadAllWin64(static_cast<HANDLE>(m_OsFileHandle), offset, dst, size, outError);
#else
        return ReadAllPosix64(m_OsFd, offset, dst, size, outError);
#endif
    }

    bool Package::Open(const std::filesystem::path& filepath, std::string* outError) {
        Close();
        if (outError) outError->clear();

        uint64_t fileSize = 0;
#ifdef _WIN32
        HANDLE osHandle = OpenNativeReadHandle(filepath, fileSize, outError);
        if (osHandle == INVALID_HANDLE_VALUE) {
            if (outError && !outError->empty()) {
                KITE_CORE_ERROR("Package: {0}", *outError);
            }
            return false;
        }
        m_OsFileHandle = static_cast<void*>(osHandle);
#else
        const int fd = open(filepath.c_str(), O_RDONLY);
        if (fd < 0) {
            const std::string msg = "Failed to open package file '" + PathToUtf8(filepath) + "'";
            SetErr(outError, msg);
            KITE_CORE_ERROR("Package: {0}", msg);
            return false;
        }
        struct stat st{};
        if (fstat(fd, &st) != 0 || st.st_size < 0) {
            close(fd);
            const std::string msg = "Failed to stat package file '" + PathToUtf8(filepath) + "'";
            SetErr(outError, msg);
            KITE_CORE_ERROR("Package: {0}", msg);
            return false;
        }
        fileSize = static_cast<uint64_t>(st.st_size);
        m_OsFd = fd;
#endif

        auto failOpen = [&](const std::string& msg) {
            SetErr(outError, msg);
            KITE_CORE_ERROR("Package: '{0}': {1}", PathToUtf8(filepath), msg);
            Close();
            return false;
        };

        if (fileSize < sizeof(PackageHeader)) {
            return failOpen("File smaller than KTPK v2 header");
        }

        PackageHeader header{};
        std::string readErr;
        if (!ReadAtOffset(0, &header, sizeof(PackageHeader), &readErr)) {
            return failOpen(readErr.empty() ? "Failed reading KTPK v2 header" : readErr);
        }

        std::string boundsErr;
        if (!ValidateHeaderBounds(header, fileSize, &boundsErr)) {
            return failOpen(boundsErr);
        }

        std::vector<uint8_t> tocBuf(static_cast<size_t>(header.TableOfContentsSize));
        if (header.TableOfContentsSize > 0) {
            if (!ReadAtOffset(header.TableOfContentsOffset, tocBuf.data(), tocBuf.size(), &readErr)) {
                return failOpen(readErr.empty() ? "Failed reading TOC" : readErr);
            }
        }
        const uint32_t computedTocCRC = ComputeCRC32(tocBuf.data(), tocBuf.size());
        if (computedTocCRC != header.TOCCRC32) {
            return failOpen("TOC CRC32 mismatch (expected 0x" + std::to_string(header.TOCCRC32) + ", got 0x" + std::to_string(computedTocCRC) + ")");
        }

        m_EntriesByPath.reserve(header.EntryCount);
        m_EntriesByUUID.reserve(header.EntryCount);
        m_SortedPaths.reserve(header.EntryCount);

        size_t cursor = 0;
        for (uint32_t i = 0; i < header.EntryCount; ++i) {
            PackageEntry entry{};
            uint64_t rawUUID = 0;
            uint16_t pathLen = 0;
            if (!ReadPod(tocBuf, cursor, rawUUID) ||
                !ReadPod(tocBuf, cursor, entry.Type) ||
                !ReadPod(tocBuf, cursor, pathLen)) {
                return failOpen("Truncated TOC entry header");
            }
            entry.AssetUUID = UUID(rawUUID);

            if (pathLen == 0 || pathLen > PackageLimits::kMaxVirtualPathBytes || pathLen > tocBuf.size() - cursor) {
                return failOpen("Invalid or truncated TOC entry virtual path");
            }
            entry.VirtualPath.assign(reinterpret_cast<const char*>(tocBuf.data() + cursor), pathLen);
            cursor += pathLen;

            if (!ReadPod(tocBuf, cursor, entry.Offset) ||
                !ReadPod(tocBuf, cursor, entry.Size) ||
                !ReadPod(tocBuf, cursor, entry.CompressedSize) ||
                !ReadPod(tocBuf, cursor, entry.Compression) ||
                !ReadPod(tocBuf, cursor, entry.Checksum)) {
                return failOpen("Truncated TOC entry metadata");
            }

            const std::string normPath = NormalizePath(entry.VirtualPath);
            if (normPath.empty() || normPath.size() > PackageLimits::kMaxVirtualPathBytes) {
                return failOpen("Normalized TOC path is empty or oversized");
            }
            entry.VirtualPath = normPath;

            if (!ValidateEntryBounds(header, entry, fileSize, &boundsErr)) {
                return failOpen(boundsErr);
            }

            if (m_EntriesByPath.contains(normPath)) {
                return failOpen("Duplicate normalized virtual path in TOC: '" + normPath + "'");
            }

            m_EntriesByPath.emplace(normPath, entry);
            m_SortedPaths.push_back(normPath);
            if (entry.AssetUUID != 0) {
                m_EntriesByUUID.emplace(entry.AssetUUID, entry);
            }
        }

        if (cursor != tocBuf.size()) {
            return failOpen("TOC length mismatch: trailing unparsed bytes detected");
        }

        std::sort(m_SortedPaths.begin(), m_SortedPaths.end());

        m_Header = header;
        m_FileSize = fileSize;
        m_FilePath = filepath;
        m_IsOpen = true;

        KITE_CORE_INFO("Package: Mounted KTPK v2 archive '{0}' ({1} entries, {2} KB data)",
            PathToUtf8(filepath.filename()), m_EntriesByPath.size(), m_Header.TotalDataSize / 1024);

        return true;
    }

    void Package::Close() {
#ifdef _WIN32
        if (m_OsFileHandle) {
            CloseHandle(static_cast<HANDLE>(m_OsFileHandle));
            m_OsFileHandle = nullptr;
        }
#else
        if (m_OsFd >= 0) {
            close(m_OsFd);
            m_OsFd = -1;
        }
#endif
        m_IsOpen = false;
        m_Header = {};
        m_FileSize = 0;
        m_EntriesByPath.clear();
        m_EntriesByUUID.clear();
        m_SortedPaths.clear();
        m_FilePath.clear();
    }

    bool Package::HasEntry(const std::string& virtualPath) const {
        if (!m_IsOpen) return false;
        return m_EntriesByPath.contains(NormalizePath(virtualPath));
    }

    bool Package::HasEntry(UUID uuid) const {
        if (!m_IsOpen || uuid == 0) return false;
        return m_EntriesByUUID.contains(uuid);
    }

    const PackageEntry* Package::GetEntry(const std::string& virtualPath) const {
        if (!m_IsOpen) return nullptr;
        auto it = m_EntriesByPath.find(NormalizePath(virtualPath));
        if (it != m_EntriesByPath.end()) {
            return &it->second;
        }
        return nullptr;
    }

    const PackageEntry* Package::GetEntry(UUID uuid) const {
        if (!m_IsOpen || uuid == 0) return nullptr;
        auto it = m_EntriesByUUID.find(uuid);
        if (it != m_EntriesByUUID.end()) {
            return &it->second;
        }
        return nullptr;
    }

    bool Package::TryReadEntry(const PackageEntry& entry, std::vector<uint8_t>& outBytes, std::string* outError) const {
        outBytes.clear();
        if (outError) outError->clear();

        if (!m_IsOpen) {
            SetErr(outError, "Package is not open");
            return false;
        }

        std::string boundsErr;
        if (!ValidateEntryBounds(m_Header, entry, m_FileSize, &boundsErr)) {
            SetErr(outError, boundsErr);
            KITE_CORE_ERROR("Package: {0}", boundsErr);
            return false;
        }

        if (entry.Size == 0) {
            if (entry.Checksum != 0) {
                const std::string msg = "Empty entry must have zero CRC32 for '" + entry.VirtualPath + "'";
                SetErr(outError, msg);
                KITE_CORE_ERROR("Package: {0}", msg);
                return false;
            }
            return true;
        }

        std::vector<uint8_t> storedBytes(static_cast<size_t>(entry.CompressedSize));
        std::string ioErr;
        if (!ReadAtOffset(entry.Offset, storedBytes.data(), storedBytes.size(), &ioErr)) {
            SetErr(outError, ioErr);
            KITE_CORE_ERROR("Package: Failed reading '{0}': {1}", entry.VirtualPath, ioErr);
            return false;
        }

        if (entry.Compression == static_cast<uint32_t>(PackageCompressionCodec::None)) {
            outBytes = std::move(storedBytes);
        } else if (entry.Compression == static_cast<uint32_t>(PackageCompressionCodec::LZ4_HC)) {
            outBytes.resize(static_cast<size_t>(entry.Size));
            const int decoded = LZ4_decompress_safe(
                reinterpret_cast<const char*>(storedBytes.data()),
                reinterpret_cast<char*>(outBytes.data()),
                static_cast<int>(entry.CompressedSize),
                static_cast<int>(entry.Size));
            if (decoded < 0 || static_cast<uint64_t>(decoded) != entry.Size) {
                outBytes.clear();
                const std::string msg = "LZ4 decompression failed or size mismatch for '" + entry.VirtualPath + "'";
                SetErr(outError, msg);
                KITE_CORE_ERROR("Package: {0}", msg);
                return false;
            }
        } else {
            const std::string msg = "Unsupported compression codec for '" + entry.VirtualPath + "'";
            SetErr(outError, msg);
            KITE_CORE_ERROR("Package: {0}", msg);
            return false;
        }

        const uint32_t calcCrc = ComputeCRC32(outBytes.data(), outBytes.size());
        if (calcCrc != entry.Checksum) {
            outBytes.clear();
            const std::string msg = "Entry CRC32 mismatch for '" + entry.VirtualPath + "' (expected 0x" + std::to_string(entry.Checksum) + ", got 0x" + std::to_string(calcCrc) + ")";
            SetErr(outError, msg);
            KITE_CORE_ERROR("Package: {0}", msg);
            return false;
        }

        return true;
    }

    bool Package::TryReadEntry(const std::string& virtualPath, std::vector<uint8_t>& outBytes, std::string* outError) const {
        const auto* entry = GetEntry(virtualPath);
        if (!entry) {
            outBytes.clear();
            SetErr(outError, "Entry not found: '" + virtualPath + "'");
            return false;
        }
        return TryReadEntry(*entry, outBytes, outError);
    }

    bool Package::TryReadEntry(UUID uuid, std::vector<uint8_t>& outBytes, std::string* outError) const {
        const auto* entry = GetEntry(uuid);
        if (!entry) {
            outBytes.clear();
            SetErr(outError, "Entry UUID not found");
            return false;
        }
        return TryReadEntry(*entry, outBytes, outError);
    }

    bool Package::TryReadEntryRangeInto(const PackageEntry& entry,
                                        uint64_t relativeOffset,
                                        void* dst,
                                        uint64_t byteCount,
                                        std::string* outError) const {
        if (outError) outError->clear();

        if (!m_IsOpen) {
            SetErr(outError, "Package is not open");
            return false;
        }

        std::string boundsErr;
        if (!ValidateEntryBounds(m_Header, entry, m_FileSize, &boundsErr)) {
            SetErr(outError, boundsErr);
            KITE_CORE_ERROR("Package: {0}", boundsErr);
            return false;
        }

        if (entry.Compression != static_cast<uint32_t>(PackageCompressionCodec::None)) {
            const std::string msg =
                "Range read requires uncompressed (PackageCompressionCodec::None) entry for '" + entry.VirtualPath + "'";
            SetErr(outError, msg);
            return false;
        }

        uint64_t rangeEnd = 0;
        if (!SafeAddU64(relativeOffset, byteCount, rangeEnd) || rangeEnd > entry.Size) {
            const std::string msg =
                "Entry range [" + std::to_string(relativeOffset) + ", +" + std::to_string(byteCount) +
                ") exceeds entry size " + std::to_string(entry.Size) + " for '" + entry.VirtualPath + "'";
            SetErr(outError, msg);
            return false;
        }

        if (byteCount == 0) {
            return true;
        }
        if (!dst) {
            SetErr(outError, "Range read destination buffer cannot be null");
            return false;
        }

        uint64_t absOffset = 0;
        uint64_t absEnd = 0;
        if (!SafeAddU64(entry.Offset, relativeOffset, absOffset) ||
            !SafeAddU64(absOffset, byteCount, absEnd) ||
            absEnd > m_FileSize) {
            SetErr(outError, "Computed physical package offset out of bounds for '" + entry.VirtualPath + "'");
            return false;
        }

        return ReadAtOffset(absOffset, dst, byteCount, outError);
    }

    bool Package::TryReadEntryRange(const PackageEntry& entry,
                                    uint64_t relativeOffset,
                                    uint64_t byteCount,
                                    std::vector<uint8_t>& outBytes,
                                    std::string* outError) const {
        outBytes.clear();
        if (byteCount > PackageLimits::kMaxEntryUncompressedBytes) {
            SetErr(outError, "Requested range exceeds PackageLimits::kMaxEntryUncompressedBytes");
            return false;
        }
        if (byteCount == 0) {
            return TryReadEntryRangeInto(entry, relativeOffset, nullptr, 0, outError);
        }
        outBytes.resize(static_cast<size_t>(byteCount));
        if (!TryReadEntryRangeInto(entry, relativeOffset, outBytes.data(), byteCount, outError)) {
            outBytes.clear();
            return false;
        }
        return true;
    }

    bool Package::TryReadEntryRange(const std::string& virtualPath,
                                    uint64_t relativeOffset,
                                    uint64_t byteCount,
                                    std::vector<uint8_t>& outBytes,
                                    std::string* outError) const {
        const auto* entry = GetEntry(virtualPath);
        if (!entry) {
            outBytes.clear();
            SetErr(outError, "Entry not found: '" + virtualPath + "'");
            return false;
        }
        return TryReadEntryRange(*entry, relativeOffset, byteCount, outBytes, outError);
    }

    bool Package::TryReadEntryRange(UUID uuid,
                                    uint64_t relativeOffset,
                                    uint64_t byteCount,
                                    std::vector<uint8_t>& outBytes,
                                    std::string* outError) const {
        const auto* entry = GetEntry(uuid);
        if (!entry) {
            outBytes.clear();
            SetErr(outError, "Entry UUID not found");
            return false;
        }
        return TryReadEntryRange(*entry, relativeOffset, byteCount, outBytes, outError);
    }

    std::vector<uint8_t> Package::ReadEntry(const PackageEntry& entry) const {
        std::vector<uint8_t> bytes;
        if (!TryReadEntry(entry, bytes, nullptr)) {
            return {};
        }
        return bytes;
    }

    std::vector<uint8_t> Package::ReadEntry(const std::string& virtualPath) const {
        const auto* entry = GetEntry(virtualPath);
        if (!entry) return {};
        return ReadEntry(*entry);
    }

    std::vector<uint8_t> Package::ReadEntry(UUID uuid) const {
        const auto* entry = GetEntry(uuid);
        if (!entry) return {};
        return ReadEntry(*entry);
    }

    std::string Package::ReadEntryAsText(const std::string& virtualPath) const {
        std::vector<uint8_t> buffer;
        if (!TryReadEntry(virtualPath, buffer, nullptr) || buffer.empty()) {
            return "";
        }
        return std::string(reinterpret_cast<const char*>(buffer.data()), buffer.size());
    }

    std::string Package::ReadEntryAsText(UUID uuid) const {
        std::vector<uint8_t> buffer;
        if (!TryReadEntry(uuid, buffer, nullptr) || buffer.empty()) {
            return "";
        }
        return std::string(reinterpret_cast<const char*>(buffer.data()), buffer.size());
    }

    bool Package::VerifyIntegrity(std::string* outError) const {
        if (outError) outError->clear();
        if (!m_IsOpen) {
            SetErr(outError, "Package is not open");
            return false;
        }
        if (!ValidateHeaderBounds(m_Header, m_FileSize, outError)) {
            return false;
        }
        std::vector<uint8_t> tocBuf(static_cast<size_t>(m_Header.TableOfContentsSize));
        if (m_Header.TableOfContentsSize > 0) {
            if (!ReadAtOffset(m_Header.TableOfContentsOffset, tocBuf.data(), tocBuf.size(), outError)) {
                return false;
            }
        }
        if (ComputeCRC32(tocBuf.data(), tocBuf.size()) != m_Header.TOCCRC32) {
            SetErr(outError, "TOC CRC32 verification failed");
            return false;
        }

        std::vector<uint8_t> entryBytes;
        for (const auto& normPath : m_SortedPaths) {
            auto it = m_EntriesByPath.find(normPath);
            if (it == m_EntriesByPath.end()) {
                SetErr(outError, "Internal TOC index inconsistency for '" + normPath + "'");
                return false;
            }
            if (!TryReadEntry(it->second, entryBytes, outError)) {
                return false;
            }
        }
        return true;
    }

    // -------------------------------------------------------------
    // PackageWriter Implementation
    // -------------------------------------------------------------

    PackageWriter::~PackageWriter() {
        m_PendingEntries.clear();
        m_SeenPaths.clear();
    }

    bool PackageWriter::Begin(const std::filesystem::path& outputPath) {
        m_OutputPath = outputPath;
        m_PendingEntries.clear();
        m_SeenPaths.clear();
        m_HasError = false;
        m_LastError.clear();
        m_IsWriting = false;

        if (outputPath.empty()) {
            m_LastError = "Package output path cannot be empty";
            m_HasError = true;
            return false;
        }

        if (outputPath.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(outputPath.parent_path(), ec);
            if (ec) {
                m_LastError = "Failed to create output directory: " + ec.message();
                m_HasError = true;
                return false;
            }
        }

        m_IsWriting = true;
        return true;
    }

    bool PackageWriter::AddFile(const std::string& virtualPath,
                                const std::filesystem::path& sourceDiskPath,
                                UUID uuid,
                                uint16_t type,
                                bool allowCompression) {
        if (!m_IsWriting) return false;

        const std::string norm = Package::NormalizePath(virtualPath);
        if (norm.empty() || norm.size() > PackageLimits::kMaxVirtualPathBytes) {
            m_LastError = "Invalid empty or oversized virtual path: '" + virtualPath + "'";
            m_HasError = true;
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }
        if (!m_SeenPaths.insert(norm).second) {
            m_LastError = "Duplicate normalized virtual path: '" + norm + "'";
            m_HasError = true;
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }

        std::error_code ec;
        if (!std::filesystem::is_regular_file(sourceDiskPath, ec) || ec) {
            m_LastError = "Source disk path does not exist or is not a regular file: '" + PathToUtf8(sourceDiskPath) + "'";
            m_HasError = true;
            KITE_CORE_WARN("PackageWriter: {0}", m_LastError);
            return false;
        }

        PendingEntry pending;
        pending.Entry.VirtualPath = norm;
        pending.Entry.AssetUUID = uuid;
        pending.Entry.Type = type;
        pending.SourceFilePath = sourceDiskPath;
        pending.IsFromDisk = true;
        pending.AllowCompression = allowCompression;

        m_PendingEntries.push_back(std::move(pending));
        return true;
    }

    bool PackageWriter::AddData(const std::string& virtualPath,
                                const void* data,
                                size_t size,
                                UUID uuid,
                                uint16_t type,
                                bool allowCompression) {
        if (!m_IsWriting) return false;

        if (size > PackageLimits::kMaxEntryUncompressedBytes || (size > 0 && !data)) {
            m_LastError = "Invalid data buffer or oversized entry for '" + virtualPath + "'";
            m_HasError = true;
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }

        const std::string norm = Package::NormalizePath(virtualPath);
        if (norm.empty() || norm.size() > PackageLimits::kMaxVirtualPathBytes) {
            m_LastError = "Invalid empty or oversized virtual path: '" + virtualPath + "'";
            m_HasError = true;
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }
        if (!m_SeenPaths.insert(norm).second) {
            m_LastError = "Duplicate normalized virtual path: '" + norm + "'";
            m_HasError = true;
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }

        PendingEntry pending;
        pending.Entry.VirtualPath = norm;
        pending.Entry.AssetUUID = uuid;
        pending.Entry.Type = type;
        pending.Entry.Size = size;
        pending.Entry.CompressedSize = size;
        pending.IsFromDisk = false;
        pending.AllowCompression = allowCompression;

        if (data && size > 0) {
            pending.Data.resize(size);
            std::memcpy(pending.Data.data(), data, size);
        }

        m_PendingEntries.push_back(std::move(pending));
        return true;
    }

    bool PackageWriter::Finish() {
        if (!m_IsWriting) return false;
        m_IsWriting = false;

        if (m_HasError) {
            KITE_CORE_ERROR("PackageWriter: Aborting Finish() due to prior error: {0}", m_LastError);
            return false;
        }
        if (m_PendingEntries.size() > PackageLimits::kMaxEntryCount) {
            m_LastError = "Entry count exceeds PackageLimits::kMaxEntryCount";
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }

        // Deterministic lexicographic sort by canonical normalized VirtualPath
        std::sort(m_PendingEntries.begin(), m_PendingEntries.end(),
            [](const PendingEntry& a, const PendingEntry& b) {
                return a.Entry.VirtualPath < b.Entry.VirtualPath;
            });

        static std::atomic<uint64_t> s_TmpCounter{0};
        const auto nowTicks = std::chrono::steady_clock::now().time_since_epoch().count();
        std::filesystem::path tempPath = m_OutputPath;
        tempPath += ".tmp." + std::to_string(nowTicks) + "." + std::to_string(s_TmpCounter.fetch_add(1));

        auto cleanupTemp = [&]() {
            std::error_code ec;
            std::filesystem::remove(tempPath, ec);
        };

#ifdef _WIN32
        HANDLE outHandle = CreateFileW(
            tempPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (outHandle == INVALID_HANDLE_VALUE) {
            m_LastError = "Could not create temporary package file '" + PathToUtf8(tempPath) + "' (Win32 error " + std::to_string(::GetLastError()) + ")";
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }
        auto closeOutHandle = [&]() {
            if (outHandle != INVALID_HANDLE_VALUE) {
                CloseHandle(outHandle);
                outHandle = INVALID_HANDLE_VALUE;
            }
        };
        auto writeOut = [&](const void* src, uint64_t sz) -> bool {
            return WriteAllWin64(outHandle, src, sz, &m_LastError);
        };
#else
        int outFd = open(tempPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (outFd < 0) {
            m_LastError = "Could not create temporary package file '" + PathToUtf8(tempPath) + "'";
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }
        auto closeOutHandle = [&]() {
            if (outFd >= 0) {
                close(outFd);
                outFd = -1;
            }
        };
        auto writeOut = [&](const void* src, uint64_t sz) -> bool {
            return WriteAllPosix64(outFd, src, sz, &m_LastError);
        };
#endif

        PackageHeader header{};
        std::memcpy(header.Magic, "KTPK", 4);
        header.Version = PackageLimits::kFormatVersion;
        header.Flags = 0;
        header.EntryCount = static_cast<uint32_t>(m_PendingEntries.size());
        header.DataOffset = sizeof(PackageHeader);

        if (!writeOut(&header, sizeof(PackageHeader))) {
            closeOutHandle();
            cleanupTemp();
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }

        uint64_t currentDataOffset = sizeof(PackageHeader);
        std::vector<uint8_t> scratchDisk;
        std::vector<uint8_t> compressedBuf;

        for (auto& pending : m_PendingEntries) {
            const uint8_t* rawData = nullptr;
            uint64_t rawSize = 0;

            if (pending.IsFromDisk) {
                std::error_code ec;
                const uint64_t fileSize = std::filesystem::file_size(pending.SourceFilePath, ec);
                if (ec || fileSize > PackageLimits::kMaxEntryUncompressedBytes) {
                    closeOutHandle();
                    cleanupTemp();
                    m_LastError = "Failed stating or entry exceeds limit: '" + PathToUtf8(pending.SourceFilePath) + "'";
                    KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
                    return false;
                }
                scratchDisk.resize(static_cast<size_t>(fileSize));
                if (fileSize > 0) {
                    std::ifstream srcFile(pending.SourceFilePath, std::ios::binary);
                    if (!srcFile.is_open() ||
                        !srcFile.read(reinterpret_cast<char*>(scratchDisk.data()), static_cast<std::streamsize>(fileSize))) {
                        closeOutHandle();
                        cleanupTemp();
                        m_LastError = "Failed reading disk input '" + PathToUtf8(pending.SourceFilePath) + "'";
                        KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
                        return false;
                    }
                }
                rawData = scratchDisk.data();
                rawSize = fileSize;
            } else {
                rawData = pending.Data.empty() ? nullptr : pending.Data.data();
                rawSize = pending.Data.size();
            }

            pending.Entry.Offset = currentDataOffset;
            pending.Entry.Size = rawSize;
            pending.Entry.CompressedSize = rawSize;
            pending.Entry.Compression = static_cast<uint32_t>(PackageCompressionCodec::None);
            pending.Entry.Checksum = (rawSize > 0) ? CalculateCRC32(rawData, static_cast<size_t>(rawSize)) : 0u;

            const uint8_t* writePtr = rawData;
            uint64_t writeSize = rawSize;

            // Keep VPAG .kitebin and TERR .kiteterrain containers uncompressed in KTPK v2 (PackageCompressionCodec::None)
            // to avoid double-LZ4 and allow O(1) direct random-access reads via Package::TryReadEntryRange.
            bool allowEntryCompression = m_CompressionEnabled && pending.AllowCompression;
            if (allowEntryCompression &&
                rawData != nullptr &&
                rawSize >= sizeof(KTDCHeader) &&
                std::memcmp(rawData, "KTDC", 4) == 0 &&
                (std::memcmp(rawData + 8, "TERR", 4) == 0 ||
                 SectionedBinaryReader::HasSectionInBuffer(
                     std::span<const uint8_t>(rawData, static_cast<size_t>(rawSize)), "VPAG", "MESH"))) {
                allowEntryCompression = false;
            }

            if (allowEntryCompression &&
                rawSize >= PackageLimits::kMinCompressionInputBytes &&
                rawSize <= static_cast<uint64_t>(LZ4_MAX_INPUT_SIZE)) {
                const int srcInt = static_cast<int>(rawSize);
                const int maxBound = LZ4_compressBound(srcInt);
                if (maxBound > 0) {
                    compressedBuf.resize(static_cast<size_t>(maxBound));
                    const int compInt = LZ4_compress_HC(
                        reinterpret_cast<const char*>(rawData),
                        reinterpret_cast<char*>(compressedBuf.data()),
                        srcInt,
                        maxBound,
                        LZ4HC_CLEVEL_DEFAULT);
                    if (compInt > 0) {
                        const uint64_t compSize = static_cast<uint64_t>(compInt);
                        // Retain LZ4_HC only if saving >= 2%
                        if (compSize <= PackageLimits::kMaxCompressedEntryBytes &&
                            compSize * 100ULL <= rawSize * 98ULL) {
                            pending.Entry.Compression = static_cast<uint32_t>(PackageCompressionCodec::LZ4_HC);
                            pending.Entry.CompressedSize = compSize;
                            writePtr = compressedBuf.data();
                            writeSize = compSize;
                        }
                    }
                }
            }

            if (writeSize > 0) {
                if (!writeOut(writePtr, writeSize)) {
                    closeOutHandle();
                    cleanupTemp();
                    KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
                    return false;
                }
                currentDataOffset += writeSize;
            }
        }

        header.TotalDataSize = currentDataOffset - header.DataOffset;
        header.TableOfContentsOffset = currentDataOffset;

        // Serialize TOC into contiguous buffer so TOCCRC32 covers exact written bytes
        std::vector<uint8_t> tocBuf;
        tocBuf.reserve(m_PendingEntries.size() * 96ULL);
        for (const auto& pending : m_PendingEntries) {
            const auto& e = pending.Entry;
            const uint64_t rawUUID = static_cast<uint64_t>(e.AssetUUID);
            const uint16_t pathLen = static_cast<uint16_t>(e.VirtualPath.size());
            AppendPod(tocBuf, rawUUID);
            AppendPod(tocBuf, e.Type);
            AppendPod(tocBuf, pathLen);
            tocBuf.insert(tocBuf.end(), e.VirtualPath.begin(), e.VirtualPath.end());
            AppendPod(tocBuf, e.Offset);
            AppendPod(tocBuf, e.Size);
            AppendPod(tocBuf, e.CompressedSize);
            AppendPod(tocBuf, e.Compression);
            AppendPod(tocBuf, e.Checksum);
        }

        if (tocBuf.size() > PackageLimits::kMaxTOCBytes) {
            closeOutHandle();
            cleanupTemp();
            m_LastError = "Serialized TOC exceeds PackageLimits::kMaxTOCBytes";
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }

        header.TableOfContentsSize = tocBuf.size();
        header.TOCCRC32 = tocBuf.empty() ? 0u : CalculateCRC32(tocBuf.data(), tocBuf.size());

        if (!tocBuf.empty()) {
            if (!writeOut(tocBuf.data(), tocBuf.size())) {
                closeOutHandle();
                cleanupTemp();
                KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
                return false;
            }
        }

        // Write finalized 56-byte header at offset 0 and flush
#ifdef _WIN32
        LARGE_INTEGER zeroOffset{};
        if (!SetFilePointerEx(outHandle, zeroOffset, nullptr, FILE_BEGIN) ||
            !WriteAllWin64(outHandle, &header, sizeof(PackageHeader), &m_LastError) ||
            !FlushFileBuffers(outHandle)) {
            closeOutHandle();
            cleanupTemp();
            KITE_CORE_ERROR("PackageWriter: Failed finalizing header: {0}", m_LastError);
            return false;
        }
        closeOutHandle();

        if (!MoveFileExW(tempPath.c_str(), m_OutputPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD moveErr = ::GetLastError();
            cleanupTemp();
            m_LastError = "Failed to atomically replace output archive (Win32 error " + std::to_string(moveErr) + ")";
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }
#else
        if (lseek(outFd, 0, SEEK_SET) != 0 ||
            !WriteAllPosix64(outFd, &header, sizeof(PackageHeader), &m_LastError) ||
            fsync(outFd) != 0) {
            closeOutHandle();
            cleanupTemp();
            KITE_CORE_ERROR("PackageWriter: Failed finalizing header: {0}", m_LastError);
            return false;
        }
        closeOutHandle();

        std::error_code ec;
        std::filesystem::rename(tempPath, m_OutputPath, ec);
        if (ec) {
            cleanupTemp();
            m_LastError = "Failed to atomically replace output archive: " + ec.message();
            KITE_CORE_ERROR("PackageWriter: {0}", m_LastError);
            return false;
        }
#endif

        KITE_CORE_INFO("PackageWriter: Finished KTPK v2 archive '{0}' ({1} entries, {2} KB total)",
            PathToUtf8(m_OutputPath.filename()), header.EntryCount, (header.TotalDataSize + header.TableOfContentsSize) / 1024);

        return true;
    }

}
