#include <Kite/CookManifest.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/TextureCooker.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/UUID.hpp>
#include <kite_bcn_decode.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <vector>

#define TC_CHECK(cond, msg) do { if (!(cond)) { std::cerr << "[FAIL " << __LINE__ << "] " << (msg) << "\n"; return false; } } while (0)

namespace {
    using namespace Kite;

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const char* prefix) {
            Root = std::filesystem::absolute(std::filesystem::path("TempTest") / (std::string(prefix) + "_" + std::to_string(static_cast<uint64_t>(UUID()))));
            std::filesystem::create_directories(Root);
        }
        ~ScopedTempDir() {
            FileSystem::UnmountPackage();
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    std::vector<uint8_t> MakeRGBA_TGA(uint16_t w, uint16_t h, const std::vector<uint8_t>& rgba) {
        std::vector<uint8_t> out(18 + size_t(w) * h * 4, 0);
        out[2] = 2;
        out[12] = static_cast<uint8_t>(w & 0xFF);
        out[13] = static_cast<uint8_t>(w >> 8);
        out[14] = static_cast<uint8_t>(h & 0xFF);
        out[15] = static_cast<uint8_t>(h >> 8);
        out[16] = 32;
        out[17] = 0x28; // Top-down origin
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            out[18 + i * 4 + 0] = rgba[i * 4 + 2];
            out[18 + i * 4 + 1] = rgba[i * 4 + 1];
            out[18 + i * 4 + 2] = rgba[i * 4 + 0];
            out[18 + i * 4 + 3] = rgba[i * 4 + 3];
        }
        return out;
    }

    std::vector<uint8_t> MakeGray_TGA(uint16_t w, uint16_t h, uint8_t v) {
        std::vector<uint8_t> out(18 + size_t(w) * h, 0);
        out[2] = 3; // Uncompressed grayscale (1 channel)
        out[12] = static_cast<uint8_t>(w & 0xFF);
        out[13] = static_cast<uint8_t>(w >> 8);
        out[14] = static_cast<uint8_t>(h & 0xFF);
        out[15] = static_cast<uint8_t>(h >> 8);
        out[16] = 8;
        out[17] = 0x20;
        std::fill(out.begin() + 18, out.end(), v);
        return out;
    }

    std::vector<uint8_t> MakeRadianceHDR(uint32_t w, uint32_t h, float r, float g, float b) {
        std::ostringstream hdr;
        hdr << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " << h << " +X " << w << "\n";
        const std::string header = hdr.str();
        std::vector<uint8_t> out(header.begin(), header.end());

        const float maxC = (std::max)({ r, g, b });
        uint8_t rgbe[4]{ 0, 0, 0, 0 };
        if (maxC >= 1e-32f) {
            int exp = 0;
            const float v = std::frexp(maxC, &exp) * 256.0f / maxC;
            rgbe[0] = static_cast<uint8_t>(std::clamp(static_cast<int>(r * v), 0, 255));
            rgbe[1] = static_cast<uint8_t>(std::clamp(static_cast<int>(g * v), 0, 255));
            rgbe[2] = static_cast<uint8_t>(std::clamp(static_cast<int>(b * v), 0, 255));
            rgbe[3] = static_cast<uint8_t>(std::clamp(exp + 128, 0, 255));
        }

        for (uint32_t i = 0; i < w * h; ++i) {
            out.insert(out.end(), rgbe, rgbe + 4);
        }
        return out;
    }

    bool TestFormatSelectionAndCodecs() {
        ProjectCookProfileConfig bcnProf{ "Shipping", 2048, "BCn", 9, false };
        ProjectCookProfileConfig rawProf{ "DevRaw", 2048, "Uncompressed", 3, false };

        TC_CHECK(TextureCooker::SelectTargetFormat("Color_sRGB", "", bcnProf, 64, 64, 4, false, false) == CookedPixelFormat::BC7_SRGB,
                 "Color_sRGB opaque defaults to BC7_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("Color_sRGB", "BC1", bcnProf, 64, 64, 4, false, false) == CookedPixelFormat::BC1_SRGB,
                 "Color_sRGB opaque BC1 hint -> BC1_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("Color_sRGB", "BC1", bcnProf, 64, 64, 4, true, false) == CookedPixelFormat::BC7_SRGB,
                 "Color_sRGB alpha rejects BC1 -> BC7_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("Color_sRGB", "BC3", bcnProf, 64, 64, 4, true, false) == CookedPixelFormat::BC3_SRGB,
                 "Color_sRGB BC3 hint -> BC3_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("NormalMap", "", bcnProf, 64, 64, 4, false, false) == CookedPixelFormat::BC5_UNORM,
                 "NormalMap -> BC5_UNORM");
        TC_CHECK(TextureCooker::SelectTargetFormat("Data_Linear", "", bcnProf, 64, 64, 1, false, false) == CookedPixelFormat::BC4_UNORM,
                 "1-ch Data_Linear -> BC4_UNORM");
        TC_CHECK(TextureCooker::SelectTargetFormat("Data_Linear", "", bcnProf, 64, 64, 4, false, false) == CookedPixelFormat::BC7_UNORM,
                 "4-ch Data_Linear -> BC7_UNORM");
        TC_CHECK(TextureCooker::SelectTargetFormat("UI", "", bcnProf, 64, 64, 4, true, false) == CookedPixelFormat::RGBA8_SRGB,
                 "UI stays uncompressed RGBA8_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("Color_sRGB", "", bcnProf, 6, 6, 4, false, false) == CookedPixelFormat::RGBA8_SRGB,
                 "Non-4x4 stays RGBA8_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("Color_sRGB", "", bcnProf, 2, 2, 4, false, false) == CookedPixelFormat::RGBA8_SRGB,
                 "< 4x4 stays RGBA8_SRGB");
        TC_CHECK(TextureCooker::SelectTargetFormat("Data_Linear", "", rawProf, 64, 64, 4, false, false) == CookedPixelFormat::RGBA8_UNORM,
                 "Uncompressed profile policy forces RGBA8_UNORM");
        TC_CHECK(TextureCooker::SelectTargetFormat("HDR", "", bcnProf, 64, 32, 3, false, true) == CookedPixelFormat::RGBA16_FLOAT,
                 "HDR -> RGBA16_FLOAT");

        // Linear-light sRGB mip parity (8x8 alternating 0 / 255 -> linear avg 0.5 -> sRGB ~188, NOT 127)
        {
            std::vector<uint8_t> checker(8 * 8 * 4, 255);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const uint8_t v = ((x + y) & 1) ? 255 : 0;
                    const size_t i = (static_cast<size_t>(y) * 8 + x) * 4;
                    checker[i + 0] = v; checker[i + 1] = v; checker[i + 2] = v; checker[i + 3] = 255;
                }
            }
            const auto tga = MakeRGBA_TGA(8, 8, checker);
            TextureCookRequest req;
            req.AuthoredRef = "textures/checker.tga";
            req.UsageTag = "Color_sRGB";
            req.GenerateMips = true;
            req.Profile = bcnProf;
            const auto res = TextureCooker::CookImageBytes(tga, req);
            TC_CHECK(res.Success && res.PixelFormat == CookedPixelFormat::BC7_SRGB && res.MipCount == 4,
                     "BC7_SRGB checkerboard cook succeeds with 4 mips");

            std::shared_ptr<DecodedImage> img;
            std::string err;
            TC_CHECK(CookedTextureCodec::Deserialize(res.KiteTexBytes, img, &err) && img && img->Mips.size() == 4,
                     "Cooked BC7_SRGB deserializes cleanly");
            std::vector<uint8_t> mip1RGBA;
            TC_CHECK(BCn::DecodeSurfaceToRGBA8(BCn::DecodeFormat::BC7, img->Mips[1].Width, img->Mips[1].Height,
                                               img->Mips[1].Pixels.data(), img->Mips[1].Pixels.size(), mip1RGBA),
                     "Decode BC7_SRGB mip 1");
            TC_CHECK(std::abs(static_cast<int>(mip1RGBA[0]) - 188) <= 6,
                     "sRGB linear-light mip 1 converges near ~188, not naive 127");
        }

        // BC5_UNORM normal map mip renormalization
        {
            std::vector<uint8_t> normPx(8 * 8 * 4, 255);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    const float nx = (x & 1) ? 0.6f : -0.6f;
                    const size_t i = (static_cast<size_t>(y) * 8 + x) * 4;
                    normPx[i + 0] = static_cast<uint8_t>(std::lround((nx * 0.5f + 0.5f) * 255.0f));
                    normPx[i + 1] = 128; // ny = 0
                    normPx[i + 2] = 230;
                    normPx[i + 3] = 255;
                }
            }
            TextureCookRequest req;
            req.AuthoredRef = "textures/norm.tga";
            req.UsageTag = "NormalMap";
            req.GenerateMips = true;
            req.Profile = bcnProf;
            const auto res = TextureCooker::CookImageBytes(MakeRGBA_TGA(8, 8, normPx), req);
            TC_CHECK(res.Success && res.PixelFormat == CookedPixelFormat::BC5_UNORM, "NormalMap cooked to BC5_UNORM");

            std::shared_ptr<DecodedImage> img;
            TC_CHECK(CookedTextureCodec::Deserialize(res.KiteTexBytes, img) && img->Mips.size() == 4,
                     "NormalMap BC5 deserializes cleanly");
            std::vector<uint8_t> mip1RGBA;
            TC_CHECK(BCn::DecodeSurfaceToRGBA8(BCn::DecodeFormat::BC5, 4, 4, img->Mips[1].Pixels.data(), img->Mips[1].Pixels.size(), mip1RGBA),
                     "Decode BC5 mip 1");
            const float avgNx = (mip1RGBA[0] / 255.0f) * 2.0f - 1.0f;
            const float avgNy = (mip1RGBA[1] / 255.0f) * 2.0f - 1.0f;
            TC_CHECK(std::abs(avgNx) < 0.05f && std::abs(avgNy) < 0.05f, "NormalMap mip 1 averages to straight +Z");
        }

        // BC1_SRGB, BC3_SRGB, BC4_UNORM, HDR RGBA16_FLOAT + RejectOversizedTextures + corrupt CRC
        {
            std::vector<uint8_t> opaquePx(16 * 16 * 4);
            for (size_t i = 0; i < 16 * 16; ++i) {
                opaquePx[i * 4 + 0] = 180;
                opaquePx[i * 4 + 1] = 140;
                opaquePx[i * 4 + 2] = 90;
                opaquePx[i * 4 + 3] = 255;
            }
            const auto tga16 = MakeRGBA_TGA(16, 16, opaquePx);
            TextureCookRequest r1; r1.AuthoredRef = "t.tga"; r1.UsageTag = "Color_sRGB"; r1.CompressionHint = "BC1";
            r1.Profile = ProjectCookProfileConfig{ "Ship", 8, "BCn", 9, false };
            const auto outResize = TextureCooker::CookImageBytes(tga16, r1);
            TC_CHECK(outResize.Success && outResize.Width == 8 && outResize.Height == 8 && outResize.PixelFormat == CookedPixelFormat::BC1_SRGB,
                     "MaxTextureResolution=8 downscales 16x16 to 8x8 and encodes BC1_SRGB");

            r1.Profile.RejectOversizedTextures = true;
            const auto outReject = TextureCooker::CookImageBytes(tga16, r1);
            TC_CHECK(!outReject.Success && outReject.ErrorMessage.find("TEXTURE_OVERSIZED") != std::string::npos,
                     "RejectOversizedTextures fails oversized texture cleanly");

            TextureCookRequest r4; r4.AuthoredRef = "g.tga"; r4.UsageTag = "Data_Linear"; r4.Profile = bcnProf;
            const auto outBc4 = TextureCooker::CookImageBytes(MakeGray_TGA(8, 8, 210), r4);
            TC_CHECK(outBc4.Success && outBc4.PixelFormat == CookedPixelFormat::BC4_UNORM, "Grayscale Data -> BC4_UNORM");

            TextureCookRequest rHdr; rHdr.AuthoredRef = "sky.hdr"; rHdr.UsageTag = "HDR"; rHdr.Profile = bcnProf;
            auto outHdr = TextureCooker::CookImageBytes(MakeRadianceHDR(16, 8, 3.0f, 1.5f, 0.25f), rHdr);
            TC_CHECK(outHdr.Success && outHdr.PixelFormat == CookedPixelFormat::RGBA16_FLOAT, "HDR -> RGBA16_FLOAT");

            // Corrupt .kitetex CRC must fail deserialization
            auto badTex = outHdr.KiteTexBytes;
            badTex.back() ^= 0x55;
            std::shared_ptr<DecodedImage> badImg;
            std::string badErr;
            TC_CHECK(!CookedTextureCodec::Deserialize(badTex, badImg, &badErr), "Corrupt .kitetex section CRC rejected");
        }
        return true;
    }

    bool TestDualUsageManifestAndIncrementalProjectCooker() {
        ScopedTempDir sandbox("kite_texcooker");
        const auto projPath = sandbox.Root / "TexTest.kiteproj";
        const auto assets = sandbox.Root / "assets";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures");

        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: TexTest\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n"
            "  DefaultCookProfile: Shipping\n"
            "  CookProfiles:\n"
            "    - Name: Shipping\n"
            "      MaxTextureResolution: 2048\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 9\n"
            "      RejectOversizedTextures: false\n");

        FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
            "# KiteFileIdentity: 1 1001\n"
            "Scene: Start\n"
            "Entities:\n"
            "  - Entity: 10\n"
            "    TagComponent:\n"
            "      Tag: Quad\n"
            "    MaterialComponent:\n"
            "      AssetPath: materials/ColorMat.kiteasset\n"
            "  - Entity: 11\n"
            "    TagComponent:\n"
            "      Tag: Quad2\n"
            "    MaterialComponent:\n"
            "      AssetPath: materials/DataMat.kiteasset\n");

        // Same raw image used via TWO explicit TextureDescriptors (Color vs Data) AND a dedicated normal map
        const auto sharedTga = MakeRGBA_TGA(8, 8, std::vector<uint8_t>(8 * 8 * 4, 160));
        TC_CHECK(FileSystem::WriteBinaryFileAtomically(assets / "textures" / "shared.tga", sharedTga.data(), sharedTga.size()), "Write shared.tga");
        const auto normTga = MakeRGBA_TGA(8, 8, std::vector<uint8_t>(8 * 8 * 4, 128));
        TC_CHECK(FileSystem::WriteBinaryFileAtomically(assets / "textures" / "normal.tga", normTga.data(), normTga.size()), "Write normal.tga");

        FileSystem::WriteTextFile(assets / "textures" / "shared_color.kiteasset",
            "# KiteFileIdentity: 1 2001\nTexture {\n  name: \"shared_color\"\n  source: \"textures/shared.tga\"\n  type: \"Color\"\n}\n");
        FileSystem::WriteTextFile(assets / "textures" / "shared_data.kiteasset",
            "# KiteFileIdentity: 1 2002\nTexture {\n  name: \"shared_data\"\n  source: \"textures/shared.tga\"\n  type: \"Data\"\n}\n");

        FileSystem::WriteTextFile(assets / "materials" / "ColorMat.kiteasset",
            "# KiteFileIdentity: 1 3001\nMaterial {\n  schemaVersion: 1\n  albedoMap: \"textures/shared_color.kiteasset\"\n  normalMap: \"textures/normal.tga\"\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "DataMat.kiteasset",
            "# KiteFileIdentity: 1 3002\nMaterial {\n  schemaVersion: 1\n  roughnessMap: \"textures/shared_data.kiteasset\"\n}\n");

        CookSettings settings;
        settings.ProjectPath = projPath;
        settings.AssetDirectory = assets;
        settings.OutputDirectory = sandbox.Root / "Export";
        settings.Profile = CookProfile::Shipping;
        settings.BakeMeshesToBinary = false;
        settings.CookTextures = true;
        settings.StripRawCookedTextures = true;
        settings.IncludeShaders = false;
        settings.CopyExecutables = false;
        settings.EnableDerivedCache = true;

        const CookResult r1 = ProjectCooker::CookProject(settings);
        TC_CHECK(r1.Success && r1.TexturesCooked >= 3 && r1.DerivedCacheMisses >= 3 && r1.DerivedCacheHits == 0,
                 "Cold texture cook produces derived .kitetex entries with misses: " + r1.ErrorMessage);

        const CookResult r2 = ProjectCooker::CookProject(settings);
        TC_CHECK(r2.Success && r2.DerivedCacheHits >= 3 && r2.DerivedCacheMisses == 0,
                 "Warm incremental cook reuses all cooked .kitetex from DerivedCacheStore");

        // Verify CookManifest isolation + stripped raw textures
        Package pkg;
        TC_CHECK(pkg.Open(r2.PackagePath), "Open cooked Data.kitepak");
        TC_CHECK(!pkg.HasEntry("textures/shared.tga") && !pkg.HasEntry("textures/normal.tga"),
                 "StripRawCookedTextures omits raw .tga files from Data.kitepak");
        TC_CHECK(pkg.HasEntry(CookManifest::CanonicalPackagePath), "Data.kitepak contains CookManifest");
        const std::string manifestTxt = pkg.ReadEntryAsText(CookManifest::CanonicalPackagePath);
        CookManifest manifest;
        TC_CHECK(CookManifest::Deserialize(manifestTxt, manifest), "Deserialize CookManifest");
        const auto* eColor = manifest.FindTexture("textures/shared_color.kiteasset", "Color_sRGB");
        const auto* eData = manifest.FindTexture("textures/shared_data.kiteasset", "Data_Linear");
        const auto* eNorm = manifest.FindTexture("textures/normal.tga", "NormalMap");
        TC_CHECK(eColor && eData && eNorm, "Manifest contains Color_sRGB, Data_Linear, and NormalMap entries");
        TC_CHECK(eColor->DerivedPath != eData->DerivedPath &&
                 eColor->PixelFormat == "BC7_SRGB" &&
                 eData->PixelFormat == "BC7_UNORM" &&
                 eNorm->PixelFormat == "BC5_UNORM",
                 "Same raw image under different usages cooks to isolated formats and derived paths");
        pkg.Close();

        // Remove source assets and confirm LoadImageSource resolves exclusively from mounted Data.kitepak
        std::filesystem::remove_all(assets);
        FileSystem::SetAssetDirectory(assets);
        TC_CHECK(FileSystem::MountPackage(r2.PackagePath), "Mount cooked Data.kitepak");
        const auto loadedColor = LoadImageSource("textures/shared_color.kiteasset", { .FlipVertically = true, .SRGB = true, .GenerateMips = true });
        const auto loadedData = LoadImageSource("textures/shared_data.kiteasset", { .FlipVertically = true, .SRGB = false, .GenerateMips = true });
        const auto loadedNorm = LoadImageSource("textures/normal.tga", { .FlipVertically = true, .SRGB = false, .GenerateMips = true, .RenormalizeNormals = true });
        TC_CHECK(loadedColor.Image && loadedColor.Image->Format == CookedPixelFormat::BC7_SRGB,
                 "LoadImageSource resolves BC7_SRGB from CookManifest without disk assets");
        TC_CHECK(loadedData.Image && loadedData.Image->Format == CookedPixelFormat::BC7_UNORM,
                 "LoadImageSource resolves BC7_UNORM from CookManifest without disk assets");
        TC_CHECK(loadedNorm.Image && loadedNorm.Image->Format == CookedPixelFormat::BC5_UNORM,
                 "LoadImageSource resolves BC5_UNORM normal map from CookManifest without disk assets");
        FileSystem::UnmountPackage();
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();

    bool ok = true;
    ok &= TestFormatSelectionAndCodecs();
    ok &= TestDualUsageManifestAndIncrementalProjectCooker();

    if (!ok) {
        std::cerr << "TextureCookerUnitTests FAILED\n";
        return 1;
    }
    std::cout << "TextureCookerUnitTests PASSED\n";
    return 0;
}
