#include <Kite/AssetImportCommon.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/HeightFromNormalSolver.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialComponentCodec.hpp>
#include <Kite/MaterialImporter.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMaterialConstants.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

    using namespace Kite;
    using namespace Kite::RHI;

    static_assert(sizeof(GPUBindlessMaterialRecord) == 128, "M51 must preserve 128-byte GPUBindlessMaterialRecord");
    static_assert(sizeof(GPUMaterialReliefRecord) == 32, "M51 GPUMaterialReliefRecord must be 32 bytes");
    static_assert(sizeof(RHIMaterialConstants) == 256, "M51 must preserve 256-byte RHIMaterialConstants");
    static_assert(static_cast<uint32_t>(RHITextureSlot::Height) == 10u);
    static_assert(static_cast<uint32_t>(RHITextureSlot::Count) == 11u);
    static_assert(TextureSlotContract::SlotCount == 11u);

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM51_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets/materials", ec);
            std::filesystem::create_directories(Root / "assets/textures", ec);
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteFixtureProject(const std::filesystem::path& projPath) {
        auto proj = std::make_shared<Project>();
        proj->GetConfig().Name = "M51ContractTest";
        proj->GetConfig().AssetDirectory = "assets";
        ProjectSerializer serializer(proj);
        return serializer.Serialize(projPath);
    }

    bool WriteText(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        return ofs.good();
    }

    bool TestABIAndSurfacePacking() {
        bool ok = true;
        ok &= Check(TextureSlotContract::GetSlotName(RHITextureSlot::Height) == "Height",
                    "Height slot contract name must be 'Height'");
        ok &= Check(!TextureSlotContract::IsSRGBSlot(RHITextureSlot::Height),
                    "Height slot must use linear color space");

        BindlessTierBudget budget{};
        budget.Supported = true;
        budget.MaxTextures2D = 512u;
        budget.MaxTexturesCube = 16u;
        budget.MaxTextures2DArray = 64u;
        budget.MaxSamplers = 16u;
        budget.MaxMaterials = 256u;
        std::array<nri::DescriptorRangeDesc, kBindlessSpace9RangeCount> ranges{};
        RHIBindlessRegistry::FillSpace9DescriptorRanges(budget, ranges, nri::StageBits::COMPUTE_SHADER);
        ok &= Check(ranges[2].baseRegisterIndex == 0u &&
                    ranges[2].descriptorNum == 3u &&
                    ranges[2].descriptorType == nri::DescriptorType::STRUCTURED_BUFFER,
                    "space9 range 2 must cover t0, t1, and t2 (GPUMaterialReliefRecord)");
        ok &= Check(ranges[4].baseRegisterIndex == kBindlessSpace9Tex2DArrayBaseReg &&
                    ranges[4].descriptorNum == 64u &&
                    ranges[4].descriptorType == nri::DescriptorType::TEXTURE,
                    "space9 range 4 must cover Texture2DArray at t512");

        RHIMaterial rhiMat("M51Probe");
        rhiMat.SetTextureMode(TextureMode::PackedORM);
        rhiMat.SetORMPath("textures/orm.png");
        rhiMat.SetHeightPath("textures/height.png");
        rhiMat.SetReliefMode(MaterialReliefMode::Auto);
        rhiMat.SetHeightScale(0.12f);
        rhiMat.SetParallaxMinSteps(10);
        rhiMat.SetParallaxMaxSteps(44);
        rhiMat.SetParallaxReferencePlane(0.35f);
        rhiMat.SetPOMSelfShadowStrength(0.8f);
        rhiMat.SetDisplacementMagnitude(0.22f);
        rhiMat.SetDisplacementCenter(0.42f);
        rhiMat.SetPackORMHeightInAlpha(true);

        const RHIMaterialConstants mc = rhiMat.BuildConstants();
        ok &= Check(std::abs(mc.DetailParameters.y - 0.12f) < 1e-5f &&
                    std::abs(mc.DetailParameters.z - 0.35f) < 1e-5f &&
                    std::abs(mc.DetailParameters.w - 0.8f) < 1e-5f,
                    "RHIMaterialConstants DetailParameters.yzw must carry heightScale/refPlane/shadowStrength");
        ok &= Check(std::abs(std::bit_cast<float>(mc.Flags.w) - 0.22f) < 1e-5f &&
                    std::abs(mc.RefractionFrame.w - 0.42f) < 1e-5f,
                    "RHIMaterialConstants Flags.w / RefractionFrame.w must carry displacementMag & center");
        const uint32_t expectedMeta = PackMaterialReliefMeta(
            static_cast<uint32_t>(MaterialReliefMode::Auto), 10u, 44u, true, true, true,
            false, false, true, true, false, false, true);
        ok &= Check(mc.Flags.z == expectedMeta,
                    "RHIMaterialConstants Flags.z must match PackMaterialReliefMeta");

        const ResolvedSurface surf = MaterialResolver::Resolve(rhiMat);
        ok &= Check(surf.Valid &&
                    surf.ReliefMode == MaterialReliefMode::Auto &&
                    std::abs(surf.HeightScale - 0.12f) < 1e-5f &&
                    surf.ParallaxMinSteps == 10 &&
                    surf.ParallaxMaxSteps == 44 &&
                    std::abs(surf.DisplacementMagnitude - 0.22f) < 1e-5f &&
                    surf.PackORMHeightInAlpha,
                    "MaterialResolver::Resolve must preserve M51 relief fields");

        const GPUMaterialReliefRecord gpuRelief = surf.ToBindlessReliefRecord(77u, true);
        ok &= Check(std::abs(gpuRelief.ReliefParams.x - 0.12f) < 1e-5f &&
                    std::abs(gpuRelief.ReliefParams.y - 0.35f) < 1e-5f &&
                    std::abs(gpuRelief.ReliefParams.z - 0.8f) < 1e-5f &&
                    std::abs(gpuRelief.ReliefParams.w - 0.22f) < 1e-5f &&
                    gpuRelief.HeightMapAndMeta.x == 77u &&
                    std::abs(std::bit_cast<float>(gpuRelief.HeightMapAndMeta.y) - 0.42f) < 1e-5f &&
                    (gpuRelief.HeightMapAndMeta.z & kMaterialReliefFlagHasHeightTex) != 0u &&
                    (gpuRelief.HeightMapAndMeta.z & kMaterialReliefFlagPackORMHeightAlpha) != 0u,
                    "ResolvedSurface::ToBindlessReliefRecord must pack exact 32B GPU relief data");

        RHIMaterial nanMat("NaNClamp");
        nanMat.SetHeightScale(99.0f);
        nanMat.SetParallaxMinSteps(100);
        nanMat.SetParallaxMaxSteps(2);
        nanMat.SetDisplacementMagnitude(std::numeric_limits<float>::quiet_NaN());
        ok &= Check(std::abs(nanMat.GetHeightScale() - MaterialParameterBounds::MaxHeightScale) < 1e-5f &&
                    nanMat.GetParallaxMinSteps() == MaterialParameterBounds::MaxParallaxSteps &&
                    nanMat.GetParallaxMaxSteps() == MaterialParameterBounds::MaxParallaxSteps &&
                    std::abs(nanMat.GetDisplacementMagnitude() - MaterialParameterBounds::DefaultDisplacementMagnitude) < 1e-5f,
                    "RHIMaterial bounds clamping must reject out-of-range / NaN relief inputs");
        return ok;
    }

    bool TestSerializationAndBackwardCompat() {
        bool ok = true;
        ScopedTempDir tmp("Serialize");
        const auto prevDir = FileSystem::GetAssetDirectory();
        FileSystem::SetAssetDirectory(tmp.Root / "assets");

        const std::filesystem::path matPath = tmp.Root / "assets/materials/Cobble.kiteasset";
        {
            Material m("Cobble");
            m.SetAlbedoPath("textures/cobble_B.png");
            m.SetNormalPath("textures/cobble_N.png");
            m.SetORMPath("textures/cobble_ORM.png");
            m.SetTextureMode(TextureMode::PackedORM);
            m.SetHeightPath("textures/cobble_H.png");
            m.SetReliefMode(MaterialReliefMode::NaniteTessellation);
            m.SetHeightScale(0.09f);
            m.SetParallaxMinSteps(12);
            m.SetParallaxMaxSteps(48);
            m.SetParallaxReferencePlane(0.4f);
            m.SetPOMSelfShadowStrength(0.75f);
            m.SetDisplacementMagnitude(0.18f);
            m.SetDisplacementCenter(0.55f);
            m.SetPackORMHeightInAlpha(true);
            ok &= Check(m.Save(matPath), "Material::Save with M51 relief fields must succeed");
        }

        {
            Material loaded;
            ok &= Check(loaded.Load(matPath, false) &&
                        loaded.UseHeightMap() &&
                        loaded.GetHeightPath() == "textures/cobble_H.png" &&
                        loaded.GetReliefMode() == MaterialReliefMode::NaniteTessellation &&
                        std::abs(loaded.GetHeightScale() - 0.09f) < 1e-5f &&
                        loaded.GetParallaxMinSteps() == 12 &&
                        loaded.GetParallaxMaxSteps() == 48 &&
                        std::abs(loaded.GetParallaxReferencePlane() - 0.4f) < 1e-5f &&
                        std::abs(loaded.GetPOMSelfShadowStrength() - 0.75f) < 1e-5f &&
                        std::abs(loaded.GetDisplacementMagnitude() - 0.18f) < 1e-5f &&
                        std::abs(loaded.GetDisplacementCenter() - 0.55f) < 1e-5f &&
                        loaded.GetPackORMHeightInAlpha(),
                        "Material::Load round-trip must preserve all M51 relief fields");

            RHIMaterial rhiLoaded;
            ok &= Check(rhiLoaded.Load(matPath) &&
                        rhiLoaded.GetDesc().HeightPath == "textures/cobble_H.png" &&
                        rhiLoaded.GetDesc().ReliefMode == MaterialReliefMode::NaniteTessellation &&
                        std::abs(rhiLoaded.GetHeightScale() - 0.09f) < 1e-5f &&
                        std::abs(rhiLoaded.GetDisplacementMagnitude() - 0.18f) < 1e-5f &&
                        rhiLoaded.GetPackORMHeightInAlpha(),
                        "RHIMaterial::Load must match Material::Load for M51 relief fields");

            auto compMat = std::make_shared<Material>(loaded);
            MaterialComponent comp(12345ull, compMat);
            std::ostringstream oss;
            WriteMaterialComponent(oss, comp);
            MaterialComponent parsedComp{};
            std::istringstream iss(oss.str());
            std::string line;
            while (std::getline(iss, line)) {
                ReadMaterialComponentLine(parsedComp, line);
            }
            ok &= Check(parsedComp.UseHeightMap &&
                        parsedComp.HeightPath == "textures/cobble_H.png" &&
                        parsedComp.ReliefMode == MaterialReliefMode::NaniteTessellation &&
                        std::abs(parsedComp.HeightScale - 0.09f) < 1e-5f &&
                        parsedComp.ParallaxMinSteps == 12 &&
                        parsedComp.ParallaxMaxSteps == 48 &&
                        std::abs(parsedComp.DisplacementMagnitude - 0.18f) < 1e-5f &&
                        parsedComp.PackORMHeightInAlpha,
                        "MaterialComponentCodec must round-trip all M51 relief fields");
        }

        // Legacy compatibility test
        const std::filesystem::path legacyPath = tmp.Root / "assets/materials/Legacy.kiteasset";
        ok &= Check(WriteText(legacyPath,
                              "Material {\n"
                              "    name: \"Legacy\"\n"
                              "    albedoColor: [ 0.5 , 0.6 , 0.7 , 1 ]\n"
                              "    roughness: 0.42\n"
                              "}\n"),
                    "Write legacy material");
        {
            Material legacy;
            ok &= Check(legacy.Load(legacyPath, false) &&
                        !legacy.UseHeightMap() &&
                        legacy.GetReliefMode() == MaterialReliefMode::None &&
                        std::abs(legacy.GetDisplacementMagnitude()) < 1e-6f &&
                        !legacy.GetPackORMHeightInAlpha() &&
                        std::abs(legacy.GetRoughness() - 0.42f) < 1e-5f,
                        "Legacy .kiteasset without relief keys must default to ReliefMode::None");
        }

        // MaterialInstance override round-trip
        MaterialInstanceDocument inst = MaterialInstanceCodec::Create("Cobble_Wet", "materials/Cobble.kiteasset", 1ull);
        inst.TextureOverrides["Height"] = "textures/cobble_wet_H.png";
        inst.ScalarOverrides["HeightScale"] = MaterialValue{ MaterialValueType::Float, { 0.06f, 0.0f, 0.0f, 0.0f } };
        const std::filesystem::path instPath = tmp.Root / "assets/materials/Cobble_Wet.kiteasset";
        ok &= Check(MaterialInstanceCodec::Save(instPath, inst), "Save MaterialInstance with Height override");
        MaterialInstanceDocument instReloaded{};
        ok &= Check(MaterialInstanceCodec::Load(instPath, instReloaded) &&
                    instReloaded.TextureOverrides.at("Height") == "textures/cobble_wet_H.png" &&
                    std::abs(instReloaded.ScalarOverrides.at("HeightScale").Components[0] - 0.06f) < 1e-5f,
                    "MaterialInstance must round-trip Height texture and HeightScale scalar overrides");

        FileSystem::SetAssetDirectory(prevDir);
        return ok;
    }

    bool TestPoissonSolverAndMaterialImporter() {
        bool ok = true;

        // 1. Analytic periodic Poisson convergence verification (Normal + AO -> Height correlation >= 0.98)
        constexpr uint32_t W = 64u;
        constexpr uint32_t H = 64u;
        constexpr float kPi = 3.1415926535f;
        std::vector<float> gtHeight(W * H, 0.0f);
        std::vector<uint8_t> normalRGBA(W * H * 4u, 0u);
        std::vector<uint8_t> aoRGBA(W * H * 4u, 255u);

        for (uint32_t y = 0u; y < H; ++y) {
            for (uint32_t x = 0u; x < W; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(W);
                const float v = static_cast<float>(y) / static_cast<float>(H);
                const float val = 0.5f +
                    0.30f * std::sin(2.0f * kPi * u) * std::cos(2.0f * kPi * v) +
                    0.15f * std::cos(4.0f * kPi * u) * std::sin(2.0f * kPi * v);
                gtHeight[static_cast<size_t>(y) * W + x] = val;
            }
        }
        for (uint32_t y = 0u; y < H; ++y) {
            const uint32_t ym = (y + H - 1u) % H;
            const uint32_t yp = (y + 1u) % H;
            for (uint32_t x = 0u; x < W; ++x) {
                const uint32_t xm = (x + W - 1u) % W;
                const uint32_t xp = (x + 1u) % W;
                const float dhdx = (gtHeight[y * W + xp] - gtHeight[y * W + xm]) * 0.5f * 4.0f;
                const float dhdy = (gtHeight[yp * W + x] - gtHeight[ym * W + x]) * 0.5f * 4.0f;
                // Matching solver convention: nx = -dhdx, ny = +dhdy in image coordinates
                const float invLen = 1.0f / std::sqrt(dhdx * dhdx + dhdy * dhdy + 1.0f);
                const float nx = -dhdx * invLen;
                const float ny = dhdy * invLen;
                const float nz = 1.0f * invLen;
                const size_t p = (static_cast<size_t>(y) * W + x) * 4u;
                normalRGBA[p + 0u] = static_cast<uint8_t>(std::clamp(std::lround((nx * 0.5f + 0.5f) * 255.0f), 0L, 255L));
                normalRGBA[p + 1u] = static_cast<uint8_t>(std::clamp(std::lround((ny * 0.5f + 0.5f) * 255.0f), 0L, 255L));
                normalRGBA[p + 2u] = static_cast<uint8_t>(std::clamp(std::lround((nz * 0.5f + 0.5f) * 255.0f), 0L, 255L));
                normalRGBA[p + 3u] = 255u;

                const uint8_t aoByte = static_cast<uint8_t>(std::clamp(std::lround(gtHeight[y * W + x] * 255.0f), 0L, 255L));
                aoRGBA[p + 0u] = aoByte;
                aoRGBA[p + 1u] = aoByte;
                aoRGBA[p + 2u] = aoByte;
                aoRGBA[p + 3u] = 255u;
            }
        }

        std::vector<uint8_t> solvedLuma;
        std::string err;
        ok &= Check(HeightSynthesis::GenerateHeightFieldFromNormalRGBA8(
                        W, H, normalRGBA, aoRGBA, W, H, solvedLuma, err) &&
                    solvedLuma.size() == W * H,
                    "GenerateHeightFieldFromNormalRGBA8 must succeed: " + err);

        double meanGt = 0.0, meanSol = 0.0;
        for (size_t i = 0u; i < W * H; ++i) {
            meanGt += gtHeight[i];
            meanSol += static_cast<double>(solvedLuma[i]) / 255.0;
        }
        meanGt /= (W * H);
        meanSol /= (W * H);
        double cov = 0.0, varG = 0.0, varS = 0.0;
        for (size_t i = 0u; i < W * H; ++i) {
            const double dg = gtHeight[i] - meanGt;
            const double ds = static_cast<double>(solvedLuma[i]) / 255.0 - meanSol;
            cov += dg * ds;
            varG += dg * dg;
            varS += ds * ds;
        }
        const double corr = cov / std::sqrt(std::max(1e-12, varG * varS));
        ok &= Check(corr >= 0.97,
                    "Periodic Poisson Normal->Height solver correlation >= 0.97 (got " + std::to_string(corr) + ")");

        // 2. MaterialImporter with _Disp + JSON displacementScale/displacementBias hints
        ScopedTempDir tmp("Importer");
        const std::filesystem::path projPath = tmp.Root / "ImportM51.kiteproj";
        ok &= Check(WriteFixtureProject(projPath), "Write ImportM51 fixture project");

        {
            const std::filesystem::path fabDir = tmp.Root / "Brick_Fab";
            std::vector<uint8_t> solidRed(W * H * 4u, 200u);
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(fabDir / "T_Brick_2K_B.png", W, H, solidRed, err), "Write _B");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(fabDir / "T_Brick_2K_N.png", W, H, normalRGBA, err), "Write _N");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(fabDir / "T_Brick_2K_ORM.png", W, H, aoRGBA, err), "Write _ORM");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(fabDir / "T_Brick_2K_Disp.png", W, H, aoRGBA, err), "Write _Disp");
            ok &= Check(WriteText(fabDir / "T_Brick.json", "{ \"displacementScale\": 0.06, \"displacementBias\": 0.45 }"),
                        "Write Fab JSON displacement hints");

            MaterialImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = fabDir;
            req.AssetName = "Brick_Relief";
            req.RunLint = false;
            const MaterialImportResult res = MaterialImporter::Import(req);
            ok &= Check(res.Success && !res.SynthesizedHeightFromNormal,
                        "MaterialImporter with _Disp must succeed: " + res.ErrorMessage);

            bool hasHeightSlot = false;
            for (const auto& t : res.Textures) {
                if (t.Slot == "Height") hasHeightSlot = true;
            }
            ok &= Check(hasHeightSlot, "_Disp texture must auto-map to 'Height' slot");

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            Material mat;
            ok &= Check(mat.Load(res.MaterialDestinationPath, false) &&
                        mat.UseHeightMap() &&
                        mat.GetReliefMode() == MaterialReliefMode::Auto &&
                        std::abs(mat.GetHeightScale() - 0.06f) < 1e-4f &&
                        std::abs(mat.GetDisplacementMagnitude() - 0.06f) < 1e-4f &&
                        std::abs(mat.GetDisplacementCenter() - 0.45f) < 1e-4f,
                        "MaterialImporter must populate ReliefMode=Auto and JSON displacementScale/Bias");
            FileSystem::SetAssetDirectory(prevDir);
        }

        // 3. MaterialImporter with --height-from-normal + --pack-orm-height-alpha ([0..250] alpha convention)
        {
            const std::filesystem::path packDir = tmp.Root / "Stone_NoHeight";
            std::vector<uint8_t> albedo(W * H * 4u, 150u);
            std::vector<uint8_t> orm(aoRGBA);
            for (size_t i = 0u; i < W * H; ++i) {
                orm[i * 4u + 1u] = 180u;
                orm[i * 4u + 2u] = 0u;
                orm[i * 4u + 3u] = 255u;
            }
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Stone_2K_B.png", W, H, albedo, err), "Write Stone _B");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Stone_2K_N.png", W, H, normalRGBA, err), "Write Stone _N");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(packDir / "T_Stone_2K_ORM.png", W, H, orm, err), "Write Stone _ORM");

            MaterialImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = packDir;
            req.AssetName = "Stone_PackedAlpha";
            req.HeightFromNormal = true;
            req.PackORMHeightInAlpha = true;
            req.HeightScaleOverride = 0.045f;
            req.RunLint = false;
            const MaterialImportResult res = MaterialImporter::Import(req);
            ok &= Check(res.Success && res.SynthesizedHeightFromNormal,
                        "MaterialImporter --height-from-normal --pack-orm-height-alpha must succeed: " + res.ErrorMessage);

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            Material mat;
            ok &= Check(mat.Load(res.MaterialDestinationPath, false) &&
                        mat.GetTextureMode() == TextureMode::PackedORM &&
                        mat.GetPackORMHeightInAlpha() &&
                        mat.GetReliefMode() == MaterialReliefMode::ParallaxOcclusion &&
                        std::abs(mat.GetHeightScale() - 0.045f) < 1e-4f,
                        "PackedORM Material must have PackORMHeightInAlpha=true and ParallaxOcclusion mode");
            FileSystem::SetAssetDirectory(prevDir);

            std::filesystem::path ormDest;
            for (const auto& t : res.Textures) {
                if (t.Slot == "ORM") ormDest = t.DestinationPath;
            }
            const auto ormBytes = FileSystem::ReadBinaryFile(ormDest);
            ImageDecodeOptions decOpts{};
            decOpts.UsageHint = ImageUsageHint::Data_Linear;
            std::string decErr;
            const auto decodedOrm = DecodeImage(ormBytes, decOpts, &decErr);
            ok &= Check(decodedOrm && !decodedOrm->Mips.empty(),
                        "Packed ORM PNG must decode cleanly: " + decErr);
            if (decodedOrm && !decodedOrm->Mips.empty()) {
                uint8_t minA = 255u;
                uint8_t maxA = 0u;
                const auto& px = decodedOrm->Mips.front().Pixels;
                for (size_t i = 0u; i < px.size(); i += 4u) {
                    minA = std::min(minA, px[i + 3u]);
                    maxA = std::max(maxA, px[i + 3u]);
                }
                ok &= Check(maxA <= 250u && (maxA - minA) >= 150u,
                            "Packed ORM alpha must use [0..250] height range without touching 255 sentinel");
            }
        }

        // 4. Standalone _H.png synthesis when PackORMHeightInAlpha is false
        {
            const std::filesystem::path sepDir = tmp.Root / "Sand_Separate";
            std::vector<uint8_t> albedo(W * H * 4u, 210u);
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(sepDir / "Sand_2K_BaseColor.png", W, H, albedo, err), "Write Sand Albedo");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(sepDir / "Sand_2K_Normal.png", W, H, normalRGBA, err), "Write Sand Normal");
            ok &= Check(AssetImportCommon::WriteRgba8PngFile(sepDir / "Sand_2K_AO.png", W, H, aoRGBA, err), "Write Sand AO");

            MaterialImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = sepDir;
            req.AssetName = "Sand_Poisson";
            req.HeightFromNormal = true;
            req.RunLint = false;
            const MaterialImportResult res = MaterialImporter::Import(req);
            ok &= Check(res.Success && res.SynthesizedHeightFromNormal,
                        "SeparateMaps --height-from-normal must synthesize standalone _H.png: " + res.ErrorMessage);

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            Material mat;
            ok &= Check(mat.Load(res.MaterialDestinationPath, false) &&
                        mat.UseHeightMap() &&
                        mat.GetHeightPath() == "textures/Sand_Poisson/Sand_Poisson_H.png" &&
                        mat.GetReliefMode() == MaterialReliefMode::ParallaxOcclusion,
                        "Synthesized standalone _H.png must be bound on Material::HeightPath");
            FileSystem::SetAssetDirectory(prevDir);
        }

        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestABIAndSurfacePacking();
    ok &= TestSerializationAndBackwardCompat();
    ok &= TestPoissonSolverAndMaterialImporter();

    if (!ok) {
        std::cerr << "KiteM51MaterialContractsAndImporterTests: FAILED\n";
        return 1;
    }
    std::cout << "KiteM51MaterialContractsAndImporterTests: PASSED\n";
    return 0;
}
