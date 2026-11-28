#include <Axle/CryptoHash.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

using namespace Axle;

namespace {

    bool CheckCond(bool cond, const char* desc, const char* file, int line) {
        if (!cond) {
            std::cerr << "\n[PACKAGE V2 TEST FAIL] " << desc << "\n  Source: " << file << ":" << line << "\n";
            return false;
        }
        return true;
    }

} // namespace

#define PKG_CHECK(cond, desc) \
    do { \
        if (!CheckCond((cond), (desc), __FILE__, __LINE__)) { \
            return false; \
        } \
    } while (0)

namespace {

    std::vector<uint8_t> MakeCompressibleData(size_t size, uint32_t seed) {
        std::vector<uint8_t> out(size);
        const char* pattern = "AxleEngine_AXPK_v2_Compressible_Block_Header_";
        const size_t patLen = std::strlen(pattern);
        for (size_t i = 0; i < size; ++i) {
            out[i] = (i % 64 < patLen) ? static_cast<uint8_t>(pattern[i % 64]) : static_cast<uint8_t>('A' + ((i + seed) % 4));
        }
        return out;
    }

    std::vector<uint8_t> MakeIncompressibleData(size_t size, uint32_t seed) {
        std::vector<uint8_t> out(size);
        uint32_t x = seed ^ 0x9E3779B9u;
        for (size_t i = 0; i < size; ++i) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            out[i] = static_cast<uint8_t>((x >> 16) ^ (x & 0xFFu));
        }
        return out;
    }

    bool WriteBinaryRaw(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        if (!bytes.empty()) {
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        out.flush();
        return out.good();
    }

    std::vector<uint8_t> ReadBinaryRaw(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in.is_open()) return {};
        const auto sz = static_cast<size_t>(in.tellg());
        in.seekg(0, std::ios::beg);
        std::vector<uint8_t> out(sz);
        if (sz > 0) {
            in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
        }
        return out;
    }

    void AppendTocEntry(std::vector<uint8_t>& toc,
                        uint64_t uuid,
                        uint16_t type,
                        const std::string& path,
                        uint64_t offset,
                        uint64_t size,
                        uint64_t compSize,
                        uint32_t comp,
                        uint32_t crc) {
        auto push = [&](const void* p, size_t n) {
            const size_t off = toc.size();
            toc.resize(off + n);
            std::memcpy(toc.data() + off, p, n);
        };
        const uint16_t pathLen = static_cast<uint16_t>(path.size());
        push(&uuid, sizeof(uuid));
        push(&type, sizeof(type));
        push(&pathLen, sizeof(pathLen));
        toc.insert(toc.end(), path.begin(), path.end());
        push(&offset, sizeof(offset));
        push(&size, sizeof(size));
        push(&compSize, sizeof(compSize));
        push(&comp, sizeof(comp));
        push(&crc, sizeof(crc));
    }

    bool TestHeaderAndLZ4Policy(const std::filesystem::path& workDir) {
        static_assert(sizeof(PackageHeader) == 56);
        const std::filesystem::path pakPath = workDir / "lz4_policy.axlepak";

        const auto compPayload = MakeCompressibleData(16384, 1);
        const auto rawPayload = MakeIncompressibleData(4096, 77);
        const std::vector<uint8_t> tinyPayload = { 't', 'i', 'n', 'y', '!' };
        const std::vector<uint8_t> emptyPayload = {};

        PackageWriter writer;
        PKG_CHECK(writer.Begin(pakPath), "Begin lz4 policy package");
        PKG_CHECK(writer.AddData("meshes/compressible.bin", compPayload.data(), compPayload.size(), UUID(101), 2), "Add compressible entry");
        PKG_CHECK(writer.AddData("textures/noise.bin", rawPayload.data(), rawPayload.size(), UUID(102), 3), "Add incompressible entry");
        PKG_CHECK(writer.AddData("cfg/tiny.txt", tinyPayload.data(), tinyPayload.size(), UUID(103), 1), "Add tiny entry");
        PKG_CHECK(writer.AddData("cfg/empty.txt", emptyPayload.data(), emptyPayload.size(), UUID(104), 1), "Add 0-byte empty entry");
        PKG_CHECK(writer.Finish(), "Finish lz4 policy package");

        Package pkg;
        std::string err;
        PKG_CHECK(pkg.Open(pakPath, &err), "Open AXPK v2 archive");
        PKG_CHECK(pkg.GetHeader().Version == 2, "Archive header reports AXPK v2");
        PKG_CHECK(pkg.GetEntryCount() == 4, "Archive contains 4 entries");
        PKG_CHECK(pkg.VerifyIntegrity(&err), "VerifyIntegrity succeeds on clean v2 archive");

        const auto* eComp = pkg.GetEntry("meshes/compressible.bin");
        const auto* eRaw = pkg.GetEntry("textures/noise.bin");
        const auto* eTiny = pkg.GetEntry("cfg/tiny.txt");
        const auto* eEmpty = pkg.GetEntry("cfg/empty.txt");
        PKG_CHECK(eComp && eRaw && eTiny && eEmpty, "All 4 entries found");
        PKG_CHECK(eComp->Compression == static_cast<uint32_t>(PackageCompressionCodec::LZ4_HC) &&
                      eComp->CompressedSize * 100ULL <= eComp->Size * 98ULL,
                  "Compressible entry uses LZ4_HC with >= 2% savings");
        PKG_CHECK(eRaw->Compression == static_cast<uint32_t>(PackageCompressionCodec::None) &&
                      eRaw->CompressedSize == eRaw->Size,
                  "Incompressible entry falls back to None (< 2% savings)");
        PKG_CHECK(eTiny->Compression == static_cast<uint32_t>(PackageCompressionCodec::None),
                  "Sub-64B entry stored uncompressed");
        PKG_CHECK(eEmpty->Compression == static_cast<uint32_t>(PackageCompressionCodec::None) &&
                      eEmpty->Size == 0 && eEmpty->CompressedSize == 0,
                  "Empty 0-byte entry stored uncompressed");

        std::vector<uint8_t> out;
        PKG_CHECK(pkg.TryReadEntry(*eComp, out, &err) && out == compPayload, "Round-trip LZ4_HC entry exact match");
        PKG_CHECK(pkg.TryReadEntry(*eRaw, out, &err) && out == rawPayload, "Round-trip incompressible entry exact match");
        PKG_CHECK(pkg.TryReadEntry(*eTiny, out, &err) && out == tinyPayload, "Round-trip tiny entry exact match");
        PKG_CHECK(pkg.TryReadEntry(*eEmpty, out, &err) && out.empty(), "Round-trip empty entry exact match");
        return true;
    }

    bool TestConcurrentPread(const std::filesystem::path& workDir) {
        const std::filesystem::path pakPath = workDir / "concurrent_pread.axlepak";
        constexpr size_t kEntryNum = 64;
        std::vector<std::string> keys;
        std::vector<std::vector<uint8_t>> payloads;
        keys.reserve(kEntryNum);
        payloads.reserve(kEntryNum);

        PackageWriter writer;
        PKG_CHECK(writer.Begin(pakPath), "Begin concurrent pread archive");
        for (size_t i = 0; i < kEntryNum; ++i) {
            std::string key = "data/item_" + std::to_string(i) + ".bin";
            auto bytes = (i % 2 == 0)
                ? MakeCompressibleData(2048 + i * 173, static_cast<uint32_t>(i + 1))
                : MakeIncompressibleData(1024 + i * 97, static_cast<uint32_t>(i + 100));
            PKG_CHECK(writer.AddData(key, bytes.data(), bytes.size(), UUID(1000 + i), 0), "Add concurrent entry");
            keys.push_back(std::move(key));
            payloads.push_back(std::move(bytes));
        }
        PKG_CHECK(writer.Finish(), "Finish concurrent archive");

        Package pkg;
        std::string openErr;
        PKG_CHECK(pkg.Open(pakPath, &openErr), "Open concurrent archive");

        constexpr int kThreads = 8;
        constexpr int kIters = 80;
        std::atomic<bool> failed{false};
        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t]() {
                std::vector<uint8_t> readBuf;
                std::string readErr;
                for (int it = 0; it < kIters; ++it) {
                    const size_t idx = static_cast<size_t>((t * 13 + it * 7) % kEntryNum);
                    if (!pkg.TryReadEntry(keys[idx], readBuf, &readErr) || readBuf != payloads[idx]) {
                        failed.store(true);
                        return;
                    }
                }
            });
        }
        for (auto& w : workers) w.join();
        PKG_CHECK(!failed.load(), "8-thread lock-free pread reads match all 64 compressed/raw entries");
        return true;
    }

    bool Test64BitOffsetsAndSparse4GiB(const std::filesystem::path& workDir) {
        // 1. ValidateHeaderBounds & ValidateEntryBounds > 4 GiB arithmetic & overflow guards
        const uint64_t fileSize6GiB = 6ULL * 1024ULL * 1024ULL * 1024ULL;
        PackageHeader validHdr{};
        validHdr.Version = 2;
        validHdr.EntryCount = 2;
        validHdr.DataOffset = sizeof(PackageHeader);
        validHdr.TotalDataSize = 5ULL * 1024ULL * 1024ULL * 1024ULL;
        validHdr.TableOfContentsOffset = validHdr.DataOffset + validHdr.TotalDataSize;
        validHdr.TableOfContentsSize = 512ULL;
        std::string err;
        PKG_CHECK(Package::ValidateHeaderBounds(validHdr, fileSize6GiB, &err),
                  "ValidateHeaderBounds accepts valid > 4 GiB offsets");

        PackageEntry validHighEntry{};
        validHighEntry.VirtualPath = "big/chunk_above_4gb.bin";
        validHighEntry.Offset = 4800ULL * 1024ULL * 1024ULL;
        validHighEntry.Size = 1024ULL * 1024ULL;
        validHighEntry.CompressedSize = 1024ULL * 1024ULL;
        validHighEntry.Compression = static_cast<uint32_t>(PackageCompressionCodec::None);
        PKG_CHECK(Package::ValidateEntryBounds(validHdr, validHighEntry, fileSize6GiB, &err),
                  "ValidateEntryBounds accepts valid entry past 4 GiB");

        // Overflow wrap-around rejection
        PackageHeader wrapHdr = validHdr;
        wrapHdr.TableOfContentsOffset = (std::numeric_limits<uint64_t>::max)() - 16ULL;
        wrapHdr.TableOfContentsSize = 64ULL;
        PKG_CHECK(!Package::ValidateHeaderBounds(wrapHdr, fileSize6GiB, &err),
                  "Reject uint64_t TOC offset wrap-around");

        PackageEntry wrapEntry = validHighEntry;
        wrapEntry.Offset = (std::numeric_limits<uint64_t>::max)() - 16ULL;
        wrapEntry.CompressedSize = 64ULL;
        PKG_CHECK(!Package::ValidateEntryBounds(validHdr, wrapEntry, fileSize6GiB, &err),
                  "Reject uint64_t entry offset wrap-around");

        PackageEntry oversizeEntry = validHighEntry;
        oversizeEntry.Size = PackageLimits::kMaxEntryUncompressedBytes + 1ULL;
        PKG_CHECK(!Package::ValidateEntryBounds(validHdr, oversizeEntry, fileSize6GiB, &err),
                  "Reject entry exceeding MaxEntryUncompressedBytes");

        PackageEntry badCodecEntry = validHighEntry;
        badCodecEntry.Compression = 99u;
        PKG_CHECK(!Package::ValidateEntryBounds(validHdr, badCodecEntry, fileSize6GiB, &err),
                  "Reject unknown compression codec");

#ifdef _WIN32
        // 2. Real Win32 NTFS sparse > 4 GiB AXPK v2 read test
        const std::filesystem::path sparsePath = workDir / "sparse_over_4gb.axlepak";
        std::filesystem::remove(sparsePath);
        HANDLE hFile = CreateFileW(sparsePath.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        PKG_CHECK(hFile != INVALID_HANDLE_VALUE, "Create sparse test file");
        DWORD bytesRet = 0;
        const BOOL sparseOk = DeviceIoControl(hFile, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytesRet, nullptr);
        if (!sparseOk) {
            CloseHandle(hFile);
            std::filesystem::remove(sparsePath);
            std::cout << "[Info] Filesystem does not support sparse files; skipping real 4 GiB sparse I/O test\n";
            return true;
        }

        const uint64_t highOffset = 0x100010000ULL; // 4 GiB + 64 KiB
        const auto highPayload = MakeCompressibleData(4096, 555);
        const uint32_t highCRC = PackageWriter::CalculateCRC32(highPayload.data(), highPayload.size());

        std::vector<uint8_t> tocBuf;
        AppendTocEntry(tocBuf, 777ULL, 1, "high/above_4gb.txt", highOffset,
                       highPayload.size(), highPayload.size(),
                       static_cast<uint32_t>(PackageCompressionCodec::None), highCRC);

        const uint64_t tocOffset = highOffset + highPayload.size();
        PackageHeader hdr{};
        std::memcpy(hdr.Magic, "AXPK", 4);
        hdr.Version = 2;
        hdr.EntryCount = 1;
        hdr.DataOffset = sizeof(PackageHeader);
        hdr.TotalDataSize = tocOffset - hdr.DataOffset;
        hdr.TableOfContentsOffset = tocOffset;
        hdr.TableOfContentsSize = tocBuf.size();
        hdr.TOCCRC32 = PackageWriter::CalculateCRC32(tocBuf.data(), tocBuf.size());

        DWORD written = 0;
        PKG_CHECK(WriteFile(hFile, &hdr, sizeof(hdr), &written, nullptr) && written == sizeof(hdr),
                  "Write sparse AXPK v2 header");

        LARGE_INTEGER seekPos{};
        seekPos.QuadPart = static_cast<LONGLONG>(highOffset);
        PKG_CHECK(SetFilePointerEx(hFile, seekPos, nullptr, FILE_BEGIN), "Seek past 4 GiB in sparse file");
        PKG_CHECK(WriteFile(hFile, highPayload.data(), static_cast<DWORD>(highPayload.size()), &written, nullptr) &&
                      written == highPayload.size(),
                  "Write payload past 4 GiB");
        PKG_CHECK(WriteFile(hFile, tocBuf.data(), static_cast<DWORD>(tocBuf.size()), &written, nullptr) &&
                      written == tocBuf.size(),
                  "Write TOC past 4 GiB");
        CloseHandle(hFile);

        Package sparsePkg;
        PKG_CHECK(sparsePkg.Open(sparsePath, &err), "Open sparse > 4 GiB AXPK v2 archive");
        PKG_CHECK(sparsePkg.VerifyIntegrity(&err), "VerifyIntegrity on sparse > 4 GiB archive");
        std::vector<uint8_t> readBack;
        PKG_CHECK(sparsePkg.TryReadEntry("high/above_4gb.txt", readBack, &err) && readBack == highPayload,
                  "Read entry above 4 GiB boundary cleanly via Win32 OVERLAPPED pread");
        sparsePkg.Close();
        std::filesystem::remove(sparsePath);
#endif
        return true;
    }

    bool TestCorruptionTruncationAndBombs(const std::filesystem::path& workDir) {
        const std::filesystem::path basePak = workDir / "fault_base.axlepak";
        const auto compData = MakeCompressibleData(8192, 9);
        const auto rawData = MakeIncompressibleData(512, 19);
        {
            PackageWriter writer;
            PKG_CHECK(writer.Begin(basePak), "Begin fault base pak");
            PKG_CHECK(writer.AddData("a/comp.bin", compData.data(), compData.size(), UUID(1), 0), "Add comp");
            PKG_CHECK(writer.AddData("b/raw.bin", rawData.data(), rawData.size(), UUID(2), 0), "Add raw");
            PKG_CHECK(writer.Finish(), "Finish fault base pak");
        }
        const std::vector<uint8_t> cleanBytes = ReadBinaryRaw(basePak);
        PKG_CHECK(cleanBytes.size() > sizeof(PackageHeader), "Clean pak non-empty");

        // 1. Legacy Version = 1 rejection
        {
            std::vector<uint8_t> v1 = cleanBytes;
            PackageHeader hdr{};
            std::memcpy(&hdr, v1.data(), sizeof(hdr));
            hdr.Version = 1;
            std::memcpy(v1.data(), &hdr, sizeof(hdr));
            const auto p = workDir / "bad_v1.axlepak";
            WriteBinaryRaw(p, v1);
            Package pkg;
            std::string err;
            PKG_CHECK(!pkg.Open(p, &err), "Reject legacy AXPK v1 header");
        }

        // 2. Truncated archive rejection
        {
            std::vector<uint8_t> trunc(cleanBytes.begin(), cleanBytes.end() - 10);
            const auto p = workDir / "truncated.axlepak";
            WriteBinaryRaw(p, trunc);
            Package pkg;
            std::string err;
            PKG_CHECK(!pkg.Open(p, &err), "Reject truncated TOC / file");
        }

        // 3. Tampered TOC byte (TOCCRC32 mismatch)
        {
            std::vector<uint8_t> badToc = cleanBytes;
            badToc[badToc.size() - 5] ^= 0x55;
            const auto p = workDir / "tampered_toc.axlepak";
            WriteBinaryRaw(p, badToc);
            Package pkg;
            std::string err;
            PKG_CHECK(!pkg.Open(p, &err), "Reject TOC CRC32 mismatch");
        }

        // 4. Tampered compressed payload -> hard fail TryReadEntry & VerifyIntegrity
        {
            Package cleanPkg;
            PKG_CHECK(cleanPkg.Open(basePak), "Open clean pak to locate entry offset");
            const auto* compEntry = cleanPkg.GetEntry("a/comp.bin");
            const auto* rawEntry = cleanPkg.GetEntry("b/raw.bin");
            PKG_CHECK(compEntry && rawEntry, "Locate fault target entries");
            const uint64_t compOff = compEntry->Offset + 4;
            const uint64_t rawOff = rawEntry->Offset + 4;
            cleanPkg.Close();

            std::vector<uint8_t> badComp = cleanBytes;
            badComp[static_cast<size_t>(compOff)] ^= 0xFF;
            const auto pComp = workDir / "tampered_comp.axlepak";
            WriteBinaryRaw(pComp, badComp);
            Package pkgComp;
            std::string err;
            PKG_CHECK(pkgComp.Open(pComp, &err), "Open pak with tampered payload still checks TOC ok");
            std::vector<uint8_t> out;
            PKG_CHECK(!pkgComp.TryReadEntry("a/comp.bin", out, &err) && out.empty(),
                      "Tampered LZ4 payload hard-fails TryReadEntry");
            PKG_CHECK(pkgComp.ReadEntry("a/comp.bin").empty(),
                      "Tampered LZ4 payload returns empty from ReadEntry");
            PKG_CHECK(!pkgComp.VerifyIntegrity(&err),
                      "VerifyIntegrity rejects tampered LZ4 payload");

            std::vector<uint8_t> badRaw = cleanBytes;
            badRaw[static_cast<size_t>(rawOff)] ^= 0xFF;
            const auto pRaw = workDir / "tampered_raw.axlepak";
            WriteBinaryRaw(pRaw, badRaw);
            Package pkgRaw;
            PKG_CHECK(pkgRaw.Open(pRaw, &err), "Open pak with tampered raw payload");
            PKG_CHECK(!pkgRaw.TryReadEntry("b/raw.bin", out, &err) && out.empty(),
                      "Tampered uncompressed payload hard-fails CRC32 check");
            PKG_CHECK(!pkgRaw.VerifyIntegrity(&err),
                      "VerifyIntegrity rejects tampered raw payload");
        }

        // 5. Crafted LZ4 bomb & duplicate normalized TOC key (valid TOCCRC32)
        {
            const std::filesystem::path cleanOne = workDir / "bomb_src.axlepak";
            {
                PackageWriter w;
                PKG_CHECK(w.Begin(cleanOne), "Begin bomb base");
                PKG_CHECK(w.AddData("payload.bin", compData.data(), compData.size()), "Add payload");
                PKG_CHECK(w.Finish(), "Finish bomb base");
            }
            Package pSrc;
            PKG_CHECK(pSrc.Open(cleanOne), "Open bomb base");
            const PackageEntry legit = *pSrc.GetEntry("payload.bin");
            const PackageHeader baseHdr = pSrc.GetHeader();
            pSrc.Close();
            std::vector<uint8_t> fileBytes = ReadBinaryRaw(cleanOne);

            // 5a. Declared Size > MaxEntryUncompressedBytes in valid-CRC TOC -> rejected on Open
            {
                std::vector<uint8_t> toc;
                AppendTocEntry(toc, 0, 0, "payload.bin", legit.Offset,
                               PackageLimits::kMaxEntryUncompressedBytes + 1ULL,
                               legit.CompressedSize, legit.Compression, legit.Checksum);
                std::vector<uint8_t> crafted(fileBytes.begin(), fileBytes.begin() + baseHdr.TableOfContentsOffset);
                crafted.insert(crafted.end(), toc.begin(), toc.end());
                PackageHeader hdr = baseHdr;
                hdr.TableOfContentsSize = toc.size();
                hdr.TOCCRC32 = PackageWriter::CalculateCRC32(toc.data(), toc.size());
                std::memcpy(crafted.data(), &hdr, sizeof(hdr));
                const auto p = workDir / "bomb_oversize.axlepak";
                WriteBinaryRaw(p, crafted);
                Package pkg;
                std::string err;
                PKG_CHECK(!pkg.Open(p, &err), "Reject crafted TOC entry exceeding MaxEntryUncompressedBytes");
            }

            // 5b. Declared Size within limit but inflated vs actual LZ4 stream -> rejected on TryReadEntry
            {
                std::vector<uint8_t> toc;
                AppendTocEntry(toc, 0, 0, "payload.bin", legit.Offset,
                               legit.Size + 4096ULL,
                               legit.CompressedSize, legit.Compression, legit.Checksum);
                std::vector<uint8_t> crafted(fileBytes.begin(), fileBytes.begin() + baseHdr.TableOfContentsOffset);
                crafted.insert(crafted.end(), toc.begin(), toc.end());
                PackageHeader hdr = baseHdr;
                hdr.TableOfContentsSize = toc.size();
                hdr.TOCCRC32 = PackageWriter::CalculateCRC32(toc.data(), toc.size());
                std::memcpy(crafted.data(), &hdr, sizeof(hdr));
                const auto p = workDir / "bomb_inflated.axlepak";
                WriteBinaryRaw(p, crafted);
                Package pkg;
                std::string err;
                PKG_CHECK(pkg.Open(p, &err), "Open inflated-size bomb test archive");
                std::vector<uint8_t> out;
                PKG_CHECK(!pkg.TryReadEntry("payload.bin", out, &err) && out.empty(),
                          "LZ4_decompress_safe rejects mismatched/inflated uncompressed size");
            }

            // 5c. Duplicate normalized key in TOC -> rejected on Open
            {
                std::vector<uint8_t> toc;
                AppendTocEntry(toc, 0, 0, "assets/dup.bin", legit.Offset,
                               legit.Size, legit.CompressedSize, legit.Compression, legit.Checksum);
                AppendTocEntry(toc, 0, 0, "Resources/dup.bin", legit.Offset,
                               legit.Size, legit.CompressedSize, legit.Compression, legit.Checksum);
                std::vector<uint8_t> crafted(fileBytes.begin(), fileBytes.begin() + baseHdr.TableOfContentsOffset);
                crafted.insert(crafted.end(), toc.begin(), toc.end());
                PackageHeader hdr = baseHdr;
                hdr.EntryCount = 2;
                hdr.TableOfContentsSize = toc.size();
                hdr.TOCCRC32 = PackageWriter::CalculateCRC32(toc.data(), toc.size());
                std::memcpy(crafted.data(), &hdr, sizeof(hdr));
                const auto p = workDir / "dup_toc.axlepak";
                WriteBinaryRaw(p, crafted);
                Package pkg;
                std::string err;
                PKG_CHECK(!pkg.Open(p, &err), "Reject duplicate normalized path key in TOC on Open");
            }
        }

        return true;
    }

    bool TestDuplicateWriterKeyAndDeterminism(const std::filesystem::path& workDir) {
        // 1. Writer duplicate normalized key rejection
        {
            const auto pDup = workDir / "dup_writer.axlepak";
            PackageWriter writer;
            PKG_CHECK(writer.Begin(pDup), "Begin dup writer");
            PKG_CHECK(writer.AddData("assets/textures/dup.png", "abc", 3), "First key succeeds");
            PKG_CHECK(!writer.AddData("textures\\dup.png", "def", 3), "Duplicate normalized path fails AddData");
            PKG_CHECK(!writer.Finish(), "Finish fails after duplicate normalized key error");
        }

        // 2. Bit-exact SHA-256 determinism across reversed insertion order
        struct Item {
            std::string Path;
            std::vector<uint8_t> Data;
            uint64_t UUIDVal;
        };
        std::vector<Item> items;
        for (int i = 0; i < 16; ++i) {
            items.push_back({
                "folder_" + std::to_string(i % 4) + "/asset_" + std::to_string(15 - i) + ".dat",
                (i % 2 == 0) ? MakeCompressibleData(2048 + i * 31, static_cast<uint32_t>(i))
                             : MakeIncompressibleData(512 + i * 19, static_cast<uint32_t>(i + 50)),
                static_cast<uint64_t>(5000 + i)
            });
        }

        const auto pakA = workDir / "determinism_a.axlepak";
        const auto pakB = workDir / "determinism_b.axlepak";

        {
            PackageWriter wA;
            PKG_CHECK(wA.Begin(pakA), "Begin determinism A");
            for (const auto& it : items) {
                PKG_CHECK(wA.AddData(it.Path, it.Data.data(), it.Data.size(), UUID(it.UUIDVal), 1), "Add A");
            }
            PKG_CHECK(wA.Finish(), "Finish determinism A");
        }
        {
            PackageWriter wB;
            PKG_CHECK(wB.Begin(pakB), "Begin determinism B");
            for (auto it = items.rbegin(); it != items.rend(); ++it) {
                PKG_CHECK(wB.AddData("assets/" + it->Path, it->Data.data(), it->Data.size(), UUID(it->UUIDVal), 1), "Add B");
            }
            PKG_CHECK(wB.Finish(), "Finish determinism B");
        }

        bool okA = false, okB = false;
        const SHA256Digest digA = SHA256Hasher::ComputeFile(pakA, &okA);
        const SHA256Digest digB = SHA256Hasher::ComputeFile(pakB, &okB);
        PKG_CHECK(okA && okB && digA == digB, "Reversed-order builds produce bit-identical AXPK v2 SHA-256");

        Package checkA;
        PKG_CHECK(checkA.Open(pakA), "Open deterministic archive");
        const auto& sorted = checkA.GetSortedPaths();
        PKG_CHECK(std::is_sorted(sorted.begin(), sorted.end()), "TOC sorted paths are lexicographically ordered");
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    const std::filesystem::path workDir = PathFromUtf8(AXLE_TEST_WORKSPACE_DIR) / "PackageV2Unit";
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);
    PKG_CHECK(!ec, "Create PackageV2Unit workspace");

    if (!TestHeaderAndLZ4Policy(workDir)) return 1;
    if (!TestConcurrentPread(workDir)) return 1;
    if (!Test64BitOffsetsAndSparse4GiB(workDir)) return 1;
    if (!TestCorruptionTruncationAndBombs(workDir)) return 1;
    if (!TestDuplicateWriterKeyAndDeterminism(workDir)) return 1;

    std::cout << "[PASS] PackageV2UnitTests\n";
    return 0;
}
