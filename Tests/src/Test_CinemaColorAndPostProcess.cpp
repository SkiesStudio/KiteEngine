#include <Kite/AssetLinter.hpp>
#include <Kite/ColorGradingLUT.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/Package.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TextureCooker.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    bool ApproxEq(float a, float b, float eps = 1e-3f) {
        return std::abs(a - b) <= eps;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM37W3_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets", ec);
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    struct ScopedStrictVFSMount {
        bool Mounted = false;

        ScopedStrictVFSMount(const std::filesystem::path& pakPath, bool strictMode) {
            Mounted = FileSystem::MountPackage(pakPath);
            if (Mounted) {
                FileSystem::SetStrictPackageMode(strictMode);
            }
        }

        ~ScopedStrictVFSMount() {
            FileSystem::SetStrictPackageMode(false);
            if (Mounted) {
                FileSystem::UnmountPackage();
            }
        }
    };

    std::filesystem::path ResolveShaderDir() {
#ifdef KITE_SOURCE_DIR
        return std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
#else
        return std::filesystem::path("Engine/Resources/Shaders");
#endif
    }

    constexpr const char* kTestIESText = R"(IESNA:LM-63-2002
[TEST] M37 Cinema & PostProcess IES Fixture
TILT=NONE
1 1000 1.0 5 1 1 2 0.1 0.1 0.1
1.0 1.0 10.0
0 15 30 60 180
0
1000 850 300 40 0
)";

    std::string BuildChannelSwapCubeLUTText(uint32_t size = 4u) {
        // Maps input (R, G, B) -> output (B, G, R) for an unmistakable color swap check.
        std::ostringstream oss;
        oss << "TITLE \"KiteSwapRB\"\n";
        oss << "LUT_3D_SIZE " << size << "\n";
        oss << "DOMAIN_MIN 0.0 0.0 0.0\n";
        oss << "DOMAIN_MAX 1.0 1.0 1.0\n";
        const float denom = static_cast<float>(size - 1u);
        for (uint32_t b = 0u; b < size; ++b) {
            for (uint32_t g = 0u; g < size; ++g) {
                for (uint32_t r = 0u; r < size; ++r) {
                    const float rf = static_cast<float>(r) / denom;
                    const float gf = static_cast<float>(g) / denom;
                    const float bf = static_cast<float>(b) / denom;
                    oss << bf << " " << gf << " " << rf << "\n";
                }
            }
        }
        return oss.str();
    }

    bool WriteFixtureProject(const std::filesystem::path& projPath,
                             const std::string& colorLUTPath = {},
                             bool shippingDefault = false) {
        auto project = std::make_shared<Project>();
        auto& cfg = project->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "M37W3LintFixture";
        cfg.StartScene = "Start.kitescene";
        cfg.AssetDirectory = "assets";
        cfg.DefaultCookProfile = shippingDefault ? "Shipping" : "Development";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        cfg.RenderSettings.ColorLUTPath = colorLUTPath;
        ProjectSerializer serializer(project);
        return serializer.Serialize(projPath);
    }

    bool HasDiag(const AssetLintReport& report,
                 std::string_view code,
                 std::optional<CookGraphDiagnosticSeverity> severity = std::nullopt) {
        for (const auto& d : report.Diagnostics) {
            if (d.Code == code && (!severity.has_value() || d.Severity == *severity)) {
                return true;
            }
        }
        return false;
    }

    bool RunCPUContractTests() {
        bool ok = true;

        // 1. ColorGradingLUT: .cube parse, trilinear sampling, RGBA16F baking, and malformed rejection
        {
            const std::string swapText = BuildChannelSwapCubeLUTText(4u);
            ColorGradingLUTData lut{};
            std::string err;
            ok &= Check(ParseCubeLUTText(swapText, lut, &err) && lut.IsValid() && lut.Size == 4u,
                        "CPU [C37-10]: ParseCubeLUTText must parse valid 4^3 swap .cube (" + err + ")");

            const glm::vec3 sampled = SampleColorGradingLUT(lut, glm::vec3(0.9f, 0.2f, 0.1f));
            ok &= Check(ApproxEq(sampled.r, 0.1f, 0.02f) &&
                        ApproxEq(sampled.g, 0.2f, 0.02f) &&
                        ApproxEq(sampled.b, 0.9f, 0.02f),
                        "CPU [C37-10]: SampleColorGradingLUT trilinear R<->B swap mismatch");

            std::vector<uint16_t> halfRGBA;
            ok &= Check(BakeColorGradingLUTToRGBA16F(lut, halfRGBA, kCanonicalColorLUTSize) &&
                        halfRGBA.size() == static_cast<size_t>(kCanonicalColorLUTSize) * kCanonicalColorLUTSize * kCanonicalColorLUTSize * 4u,
                        "CPU [C37-10]: BakeColorGradingLUTToRGBA16F must produce canonical 32x32x32 RGBA16F payload");

            const ColorGradingLUTData idLut = CreateIdentityColorGradingLUT(kCanonicalColorLUTSize);
            const glm::vec3 idSample = SampleColorGradingLUT(idLut, glm::vec3(0.35f, 0.65f, 0.15f));
            ok &= Check(idLut.IsValid() &&
                        ApproxEq(idSample.r, 0.35f, 0.01f) &&
                        ApproxEq(idSample.g, 0.65f, 0.01f) &&
                        ApproxEq(idSample.b, 0.15f, 0.01f),
                        "CPU [C37-10]: CreateIdentityColorGradingLUT mismatch");

            ColorGradingLUTData badLut{};
            std::string badErr;
            ok &= Check(!ParseCubeLUTText("LUT_3D_SIZE 4\nDOMAIN_MIN 1.0 1.0 1.0\nDOMAIN_MAX 0.0 0.0 0.0\n", badLut, &badErr) &&
                        !badErr.empty(),
                        "CPU [C37-10]: inverted DOMAIN_MIN/MAX must be rejected cleanly");
        }

        // 2. Physical Camera EV100 & Exact IEC 61966-2-1 sRGB OETF math
        {
            // Sunny 16 rule calibration at f/16, 1/125s, ISO 100 -> EV100 ~ log2(256 * 125) ~ 14.966
            const float evSunny = ComputePhysicalCameraEV100(16.0f, 1.0f / 125.0f, 100.0f);
            const float expectedEV = std::log2((16.0f * 16.0f) / (1.0f / 125.0f));
            ok &= Check(ApproxEq(evSunny, expectedEV, 1e-3f),
                        "CPU [C37-10]: ComputePhysicalCameraEV100 Sunny-16 check mismatch");

            const float evDark = ComputePhysicalCameraEV100(2.8f, 1.0f / 30.0f, 400.0f);
            const float multSunny = ComputePhysicalExposureMultiplier(evSunny, 0.0f);
            const float multDark = ComputePhysicalExposureMultiplier(evDark, 0.0f);
            const float multCompPlus1 = ComputePhysicalExposureMultiplier(evSunny, 1.0f);
            ok &= Check(multDark > multSunny && ApproxEq(multCompPlus1, multSunny * 2.0f, 1e-4f),
                        "CPU [C37-10]: ComputePhysicalExposureMultiplier monotonicity/EV+1 doubling check failed");

            const float roundTripEV = ComputeEV100FromExposureMultiplier(multSunny);
            ok &= Check(ApproxEq(roundTripEV, evSunny, 1e-2f),
                        "CPU [C37-10]: ComputeEV100FromExposureMultiplier round-trip failed");

            float minExp = 0.0f, maxExp = 0.0f;
            ComputeAutoExposureBoundsFromEV100(-2.0f, 14.0f, 0.0f, minExp, maxExp);
            ok &= Check(minExp > 0.0f && maxExp > minExp,
                        "CPU [C37-10]: ComputeAutoExposureBoundsFromEV100 must yield 0 < minExp < maxExp");

            // Exact IEC 61966-2-1 threshold (0.0031308) and curve continuity
            const float linSegment = ExactLinearToSRGB(0.002f);
            const float powSegment = ExactLinearToSRGB(0.5f);
            ok &= Check(ApproxEq(linSegment, 0.002f * 12.92f, 1e-5f) &&
                        ApproxEq(powSegment, 1.055f * std::pow(0.5f, 1.0f / 2.4f) - 0.055f, 1e-5f) &&
                        ApproxEq(ExactLinearToSRGB(1.0f), 1.0f, 1e-5f) &&
                        ApproxEq(ExactLinearToSRGB(0.0f), 0.0f, 1e-5f),
                        "CPU [C37-10]: ExactLinearToSRGB IEC 61966-2-1 curve mismatch");
        }

        // 3. RenderQualityPreset DOF & Motion Blur tier budgets
        {
            const auto& low = GetRenderQualityTierBudget(RenderQualityPreset::Low);
            const auto& med = GetRenderQualityTierBudget(RenderQualityPreset::Medium);
            const auto& high = GetRenderQualityTierBudget(RenderQualityPreset::High);
            const auto& ultra = GetRenderQualityTierBudget(RenderQualityPreset::Ultra);

            ok &= Check(!low.SupportsDOF && !low.SupportsMotionBlur &&
                        med.SupportsDOF && med.SupportsMotionBlur &&
                        high.SupportsDOF && high.SupportsMotionBlur &&
                        ultra.SupportsDOF && ultra.SupportsMotionBlur &&
                        med.DOFSampleCount <= high.DOFSampleCount &&
                        high.DOFSampleCount <= ultra.DOFSampleCount &&
                        med.MotionBlurSampleCount <= high.MotionBlurSampleCount &&
                        high.MotionBlurSampleCount <= ultra.MotionBlurSampleCount,
                        "CPU [C37-11]: RenderQualityPreset DOF/MotionBlur tier budgets mismatch");

            SceneRenderSettings presetSettings{};
            ApplyRenderQualityPreset(presetSettings, RenderQualityPreset::Low);
            const bool lowApplied = !presetSettings.EnableDepthOfField && !presetSettings.EnableMotionBlur;
            presetSettings.EnableDepthOfField = true;
            presetSettings.EnableMotionBlur = true;
            ApplyRenderQualityPreset(presetSettings, RenderQualityPreset::Ultra);
            ok &= Check(lowApplied &&
                        presetSettings.DOFSampleCount == ultra.DOFSampleCount &&
                        presetSettings.MotionBlurSampleCount == ultra.MotionBlurSampleCount,
                        "CPU [C37-11]: ApplyRenderQualityPreset did not apply DOF/MotionBlur budgets cleanly");
        }

        // 4. TextureCooker::CookIESBytes & CookCubeLUTBytes KTDC TEX2 serialization + Strict VFS KTPK v2 mount
        {
            TextureCookRequest iesReq{};
            iesReq.AuthoredRef = "lights/test_nadir.ies";
            iesReq.UsageTag = "IES_LUT";
            const auto iesCook = TextureCooker::CookIESBytes(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(kTestIESText), std::strlen(kTestIESText)),
                iesReq);
            ok &= Check(iesCook.Success &&
                        iesCook.Width == TextureCooker::kCookedIESLUTWidth &&
                        iesCook.Height == TextureCooker::kCookedIESLUTHeight &&
                        iesCook.Depth == 1u &&
                        !iesCook.KiteTexBytes.empty(),
                        "CPU [C37-12]: TextureCooker::CookIESBytes failed: " + iesCook.ErrorMessage);

            std::shared_ptr<DecodedImage> iesDecoded;
            std::string decErr;
            ok &= Check(CookedTextureCodec::Deserialize(iesCook.KiteTexBytes, iesDecoded, &decErr) &&
                        iesDecoded && iesDecoded->IsIESPhotometricLUT && !iesDecoded->IsVolume3D &&
                        !iesDecoded->Mips.empty() &&
                        iesDecoded->Mips[0].Width == 128u && iesDecoded->Mips[0].Height == 32u,
                        "CPU [C37-12]: Cooked IES KTDC Deserialize flag/dimension mismatch: " + decErr);

            const std::string swapCubeText = BuildChannelSwapCubeLUTText(32u);
            TextureCookRequest lutReq{};
            lutReq.AuthoredRef = "luts/test_swap.cube";
            lutReq.UsageTag = "ColorLUT_3D";
            const auto lutCook = TextureCooker::CookCubeLUTBytes(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(swapCubeText.data()), swapCubeText.size()),
                lutReq);
            ok &= Check(lutCook.Success &&
                        lutCook.Width == 32u && lutCook.Height == 32u && lutCook.Depth == 32u &&
                        !lutCook.KiteTexBytes.empty(),
                        "CPU [C37-12]: TextureCooker::CookCubeLUTBytes failed: " + lutCook.ErrorMessage);

            std::shared_ptr<DecodedImage> lutDecoded;
            ok &= Check(CookedTextureCodec::Deserialize(lutCook.KiteTexBytes, lutDecoded, &decErr) &&
                        lutDecoded && lutDecoded->IsVolume3D && !lutDecoded->IsIESPhotometricLUT &&
                        !lutDecoded->Mips.empty() &&
                        lutDecoded->Mips[0].Width == 32u && lutDecoded->Mips[0].Height == 32u &&
                        lutDecoded->Mips[0].Depth == 32u,
                        "CPU [C37-12]: Cooked 3D LUT KTDC Deserialize depth/flag mismatch: " + decErr);

            // Pack both cooked assets + CookManifest into store-only KTPK v2 and verify Strict VFS lookup
            ScopedTempDir tmpVfs("StrictVFS");
            const auto pakPath = tmpVfs.Root / "M37W3.kitepak";
            CookManifest manifest;
            manifest.AddTexture(CookManifestEntry{
                "lights/test_nadir.ies", "IES_LUT", iesCook.DerivedPath,
                CookedPixelFormatToString(iesCook.PixelFormat), iesCook.Width, iesCook.Height, iesCook.MipCount, 1u });
            manifest.AddTexture(CookManifestEntry{
                "luts/test_swap.cube", "ColorLUT_3D", lutCook.DerivedPath,
                CookedPixelFormatToString(lutCook.PixelFormat), lutCook.Width, lutCook.Height, lutCook.MipCount, 1u });
            std::string manifestText;
            manifest.Serialize(manifestText);

            PackageWriter writer;
            writer.SetCompressionEnabled(false);
            ok &= Check(writer.Begin(pakPath) &&
                        writer.AddData(CookManifest::CanonicalPackagePath, manifestText.data(), manifestText.size(), 0, 0, false) &&
                        writer.AddData(iesCook.DerivedPath, iesCook.KiteTexBytes.data(), iesCook.KiteTexBytes.size(), 0, 0, false) &&
                        writer.AddData(lutCook.DerivedPath, lutCook.KiteTexBytes.data(), lutCook.KiteTexBytes.size(), 0, 0, false) &&
                        writer.Finish(),
                        "CPU [C37-12]: PackageWriter store-only KTPK v2 pack failed: " + writer.GetLastError());

            {
                ScopedStrictVFSMount vfsGuard(pakPath, true);
                ok &= Check(vfsGuard.Mounted && FileSystem::IsStrictPackageMode(),
                            "CPU [C37-12]: ScopedStrictVFSMount failed to activate Strict VFS");

                ImageDecodeOptions iesOpts{};
                iesOpts.ForceFloat = true;
                iesOpts.UsageHint = ImageUsageHint::IES_LUT;
                ImageSourceData iesVfs{};
                std::string iesOutPath;
                ok &= Check(TryLoadCookedTexture("lights/test_nadir.ies", iesOpts, iesVfs, &iesOutPath) &&
                            iesVfs.Image && iesVfs.Image->IsIESPhotometricLUT && iesOutPath == iesCook.DerivedPath,
                            "CPU [C37-12]: Strict VFS TryLoadCookedTexture failed for cooked IES");

                ImageDecodeOptions lutOpts{};
                lutOpts.ForceFloat = true;
                lutOpts.UsageHint = ImageUsageHint::ColorLUT_3D;
                ImageSourceData lutVfs{};
                std::string lutOutPath;
                ok &= Check(TryLoadCookedTexture("luts/test_swap.cube", lutOpts, lutVfs, &lutOutPath) &&
                            lutVfs.Image && lutVfs.Image->IsVolume3D &&
                            lutVfs.Image->Mips[0].Depth == 32u && lutOutPath == lutCook.DerivedPath,
                            "CPU [C37-12]: Strict VFS TryLoadCookedTexture failed for cooked 3D LUT");
            }
            ok &= Check(!FileSystem::HasMountedPackage() && !FileSystem::IsStrictPackageMode(),
                        "CPU [C37-12]: ScopedStrictVFSMount destructor must cleanly restore unmounted non-strict VFS");
        }

        // 5. ShaderPrewarmer::AuditM37Shaders (D3D12 <= 64 DWORD + DXIL/SPIR-V completeness)
        {
            std::vector<M37ShaderAuditIssue> issues;
            const bool cleanAudit = ShaderPrewarmer::AuditM37Shaders(ResolveShaderDir(), issues);
            if (!cleanAudit || !issues.empty()) {
                for (const auto& issue : issues) {
                    std::cerr << "  [AUDIT] " << issue.Filename << " (" << issue.EntryPoint << "): "
                              << issue.ReasonCode << " - " << issue.Message << "\n";
                }
            }
            ok &= Check(cleanAudit && issues.empty(),
                        "CPU [C37-12]: ShaderPrewarmer::AuditM37Shaders reported issues against Engine/Resources/Shaders");
        }

        // 6. AssetLinter L001-L004 positive and negative fixture verification
        {
            // Clean M37 project fixture -> 0 L001..L004 diagnostics
            ScopedTempDir cleanDir("LintClean");
            const auto projPath = cleanDir.Root / "CleanM37.kiteproj";
            const auto assetRoot = cleanDir.Root / "assets";
            std::error_code ec;
            std::filesystem::create_directories(assetRoot / "lights", ec);
            std::filesystem::create_directories(assetRoot / "luts", ec);
            FileSystem::WriteTextFileAtomically(assetRoot / "lights/valid.ies", kTestIESText);
            FileSystem::WriteTextFileAtomically(assetRoot / "luts/valid.cube", BuildChannelSwapCubeLUTText(32u));

            const std::string cleanScene =
                "Scene: Start\nEntities:\n"
                "  - Entity: 1001\n"
                "    TagComponent:\n"
                "      Tag: SpotIES\n"
                "    TransformComponent:\n"
                "      Translation: [0, 3, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    SpotLightComponent:\n"
                "      IESProfilePath: \"lights/valid.ies\"\n"
                "  - Entity: 1002\n"
                "    TagComponent:\n"
                "      Tag: DDGIGrid\n"
                "    TransformComponent:\n"
                "      Translation: [0, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    DDGIProbeGridComponent:\n"
                "      Enabled: true\n"
                "      CascadeCount: 3\n"
                "      GridDimensions: [8, 4, 8]\n"
                "      GridSpacing: [2, 2, 2]\n"
                "      CascadeSpacingScale: 3.0\n"
                "      CascadeBlendFraction: 0.15\n";
            FileSystem::WriteTextFileAtomically(assetRoot / "Start.kitescene", cleanScene);
            ok &= Check(WriteFixtureProject(projPath, "luts/valid.cube", true),
                        "CPU [C37-12]: WriteFixtureProject clean fixture failed");

            AssetLintOptions cleanOpts{};
            cleanOpts.ProfileName = "Shipping";
            cleanOpts.ShaderDirectory = ResolveShaderDir();
            cleanOpts.ValidateLightingAndColorAssets = true;
            cleanOpts.ValidateM37ShaderPrewarm = true;
            const auto cleanReport = AssetLinter::LintProject(projPath, cleanOpts);
            ok &= Check(!HasDiag(cleanReport, "L001") && !HasDiag(cleanReport, "L002") &&
                        !HasDiag(cleanReport, "L003") && !HasDiag(cleanReport, "L004"),
                        "CPU [C37-12]: Clean M37 fixture must emit 0 L001..L004 diagnostics");

            // Negative L001/L002/L003/L004 fixture
            ScopedTempDir badDir("LintBad");
            const auto badProjPath = badDir.Root / "BadM37.kiteproj";
            const auto badAssets = badDir.Root / "assets";
            std::filesystem::create_directories(badAssets / "luts", ec);
            FileSystem::WriteTextFileAtomically(badAssets / "luts/wrong_size.cube", BuildChannelSwapCubeLUTText(17u));

            const std::string badScene =
                "Scene: Start\nEntities:\n"
                "  - Entity: 2001\n"
                "    TagComponent:\n"
                "      Tag: BadIES\n"
                "    TransformComponent:\n"
                "      Translation: [0, 3, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    SpotLightComponent:\n"
                "      IESProfilePath: \"lights/missing.ies\"\n"
                "  - Entity: 2002\n"
                "    TagComponent:\n"
                "      Tag: BadDDGI\n"
                "    TransformComponent:\n"
                "      Translation: [0, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    DDGIProbeGridComponent:\n"
                "      Enabled: true\n"
                "      CascadeCount: 5\n"
                "      GridDimensions: [8, 4, 8]\n"
                "      GridSpacing: [2, 2, 2]\n"
                "      CascadeSpacingScale: 3.0\n"
                "      CascadeBlendFraction: 0.15\n";
            FileSystem::WriteTextFileAtomically(badAssets / "Start.kitescene", badScene);
            ok &= Check(WriteFixtureProject(badProjPath, "luts/wrong_size.cube", true),
                        "CPU [C37-12]: WriteFixtureProject negative fixture failed");

            AssetLintOptions badOpts{};
            badOpts.ProfileName = "Shipping";
            badOpts.ShaderDirectory = badDir.Root / "missing_shaders_dir";
            badOpts.ValidateLightingAndColorAssets = true;
            badOpts.ValidateM37ShaderPrewarm = true;
            const auto badReport = AssetLinter::LintProject(badProjPath, badOpts);
            ok &= Check(HasDiag(badReport, "L001", CookGraphDiagnosticSeverity::Error),
                        "CPU [C37-12]: Missing IES under Shipping must emit L001 Error");
            ok &= Check(HasDiag(badReport, "L002", CookGraphDiagnosticSeverity::Error),
                        "CPU [C37-12]: Wrong-size 17^3 .cube LUT must emit L002 Error");
            ok &= Check(HasDiag(badReport, "L003", CookGraphDiagnosticSeverity::Warning),
                        "CPU [C37-12]: Out-of-range CascadeCount=5 DDGI must emit L003 Warning");
            ok &= Check(HasDiag(badReport, "L004", CookGraphDiagnosticSeverity::Error),
                        "CPU [C37-12]: Missing ShaderDirectory must emit L004 Error");
        }

        if (ok) {
            std::cout << "[PASS] CPU contracts: ColorGradingLUT, EV100/IEC sRGB, QualityPreset DOF/MB, TextureCooker IES/LUT + Strict VFS KTPK v2, ShaderPrewarmer Audit, and AssetLinter L001-L004 passed.\n";
        }
        return ok;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                    return RHIResourceLayout::Undefined;
        }
    }

    RHI::RHIResourceLayout GetTextureLayout(RHI::RHIDevice& device, RHI::RHITexture& tex) {
        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        return state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              RHI::RHITexture& tex,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37W3ReadbackRGBA8";
        if (!rb.Init(rbDesc)) return false;

        const auto currentLayout = GetTextureLayout(device, tex);
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        const uint32_t exp = (h >> 10u) & 0x1Fu;
        const uint32_t mant = h & 0x03FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                uint32_t m = mant;
                uint32_t e = 127u - 14u;
                while ((m & 0x0400u) == 0u) {
                    m <<= 1u;
                    --e;
                }
                bits = sign | (e << 23u) | ((m & 0x03FFu) << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    bool ReadbackRGBA16FTexture(RHI::RHIDevice& device,
                                RHI::RHITexture& tex,
                                std::vector<glm::vec4>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 8u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37W3ReadbackRGBA16F";
        if (!rb.Init(rbDesc)) return false;

        const auto currentLayout = GetTextureLayout(device, tex);
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(srcBytes + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint16_t* p = row + static_cast<size_t>(x) * 4u;
                outPixels[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(p[0]), HalfToFloat(p[1]), HalfToFloat(p[2]), HalfToFloat(p[3]));
            }
        }
        rb.Unmap();
        return true;
    }

    struct RGBStats {
        double MeanR = 0.0;
        double MeanG = 0.0;
        double MeanB = 0.0;
        double MeanLuma = 0.0;
    };

    RGBStats ComputeRegionStats(const std::vector<uint32_t>& pixels,
                                uint32_t w,
                                uint32_t x0, uint32_t y0,
                                uint32_t x1, uint32_t y1) {
        RGBStats stats{};
        uint64_t count = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t rgba = pixels[static_cast<size_t>(y) * w + x];
                const double r = static_cast<double>(rgba & 0xFFu);
                const double g = static_cast<double>((rgba >> 8u) & 0xFFu);
                const double b = static_cast<double>((rgba >> 16u) & 0xFFu);
                stats.MeanR += r;
                stats.MeanG += g;
                stats.MeanB += b;
                stats.MeanLuma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                ++count;
            }
        }
        if (count > 0u) {
            const double inv = 1.0 / static_cast<double>(count);
            stats.MeanR *= inv;
            stats.MeanG *= inv;
            stats.MeanB *= inv;
            stats.MeanLuma *= inv;
        }
        return stats;
    }

    double ComputeMeanAbsRGBDiff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double sum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const int dr = std::abs(static_cast<int>(a[i] & 0xFFu) - static_cast<int>(b[i] & 0xFFu));
            const int dg = std::abs(static_cast<int>((a[i] >> 8u) & 0xFFu) - static_cast<int>((b[i] >> 8u) & 0xFFu));
            const int db = std::abs(static_cast<int>((a[i] >> 16u) & 0xFFu) - static_cast<int>((b[i] >> 16u) & 0xFFu));
            sum += static_cast<double>(dr + dg + db) / 3.0;
        }
        return sum / static_cast<double>(a.size());
    }

    double ComputeHorizontalEdgeGradient(const std::vector<uint32_t>& pixels,
                                         uint32_t w,
                                         uint32_t x0, uint32_t x1,
                                         uint32_t y0, uint32_t y1) {
        double maxGrad = 0.0;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x + 1u < x1; ++x) {
                const uint32_t c0 = pixels[static_cast<size_t>(y) * w + x];
                const uint32_t c1 = pixels[static_cast<size_t>(y) * w + (x + 1u)];
                const double l0 = 0.2126 * (c0 & 0xFFu) + 0.7152 * ((c0 >> 8u) & 0xFFu) + 0.0722 * ((c0 >> 16u) & 0xFFu);
                const double l1 = 0.2126 * (c1 & 0xFFu) + 0.7152 * ((c1 >> 8u) & 0xFFu) + 0.0722 * ((c1 >> 16u) & 0xFFu);
                maxGrad = std::max(maxGrad, std::abs(l1 - l0));
            }
        }
        return maxGrad;
    }

    bool VerifyHDRFiniteNonNegative(const std::vector<glm::vec4>& pixels, const std::string& label) {
        if (pixels.empty()) return Check(false, label + ": empty HDR readback");
        for (size_t i = 0u; i < pixels.size(); ++i) {
            const auto& p = pixels[i];
            if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(p.a) ||
                p.r < 0.0f || p.g < 0.0f || p.b < 0.0f) {
                return Check(false, label + ": non-finite or negative HDR pixel at index " + std::to_string(i));
            }
        }
        return true;
    }

    SceneRenderSettings MakeBaseSettings() {
        SceneRenderSettings s{};
        s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        s.EnableBindlessMaterials = true;
        s.EnableSkybox = false;
        s.EnablePhysicalAtmosphere = false;
        s.EnableDynamicSkyIBL = false;
        s.EnableVolumetricClouds = false;
        s.EnableVolumetricFog = false;
        s.EnableShadows = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableDDGI = false;
        s.EnableBloom = false;
        s.EnableTAA = false;
        s.EnableFXAA = false;
        s.EnableAutoExposure = false;
        s.EnableToneMapping = true;
        s.ToneMappingMode = 4; // AgX default for Wave 3
        s.UseExactSRGBOETF = true;
        s.Exposure = 1.0f;
        return s;
    }

    bool RunBackendSuite(RHI::RHIType backend, uint32_t soakFrames, bool enableValidation) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(ResolveShaderDir().string());

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = enableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M37 Wave 3 GPU suite.\n";
            return true;
        }

        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        bool ok = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHI::RHITexture col8, colHDR, dep;
        auto col8Desc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M37W3Col8");
        col8Desc.Usage = col8Desc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto colHDRDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "M37W3ColHDR");
        colHDRDesc.Usage = colHDRDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col8.Init(col8Desc) &&
                   colHDR.Init(colHDRDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M37W3Dep")),
                   std::string(tag) + ": failed creating 256x256 render targets")) {
            return false;
        }

        auto cubeMesh = RHI::RHIMesh::CreateCube(2.0f);
        auto planeMesh = RHI::RHIMesh::CreatePlane(400.0f, 400.0f, 1u, 1u);
        if (!Check(cubeMesh && cubeMesh->IsValid() && planeMesh && planeMesh->IsValid(),
                   std::string(tag) + ": failed creating primitive test meshes")) {
            return false;
        }
        auto cubeView = cubeMesh->CaptureView();
        auto planeView = planeMesh->CaptureView();

        auto makeMat = [](const char* name, const glm::vec4& color, float rough, float metal) {
            RHI::RHIMaterialDesc desc{};
            desc.Name = name;
            desc.ShadingModel = RHI::RHIShadingModel::SolidColor;
            desc.BaseColor = color;
            desc.Roughness = rough;
            desc.Metallic = metal;
            return std::make_shared<RHI::RHIMaterial>(desc);
        };

        auto warmRedMat = makeMat("M37W3WarmRed", { 0.88f, 0.16f, 0.08f, 1.0f }, 0.55f, 0.0f);
        auto whiteMat = makeMat("M37W3BrightWhite", { 0.92f, 0.92f, 0.92f, 1.0f }, 0.45f, 0.0f);
        auto mirrorFloorMat = makeMat("M37W3Floor", { 0.45f, 0.45f, 0.48f, 1.0f }, 0.15f, 0.6f);

        auto addMesh = [](RenderWorld& world,
                          uint32_t id,
                          const std::shared_ptr<RHI::RHIMesh>& mesh,
                          const std::shared_ptr<const RHI::RHIMeshView>& view,
                          const std::shared_ptr<RHI::RHIMaterial>& mat,
                          uint64_t matUUID,
                          const glm::mat4& xform,
                          const glm::mat4& prevXform,
                          bool hasMotion = false,
                          bool castsShadow = true) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = static_cast<uint64_t>(id);
            inst.WorldTransform = xform;
            inst.PrevWorldTransform = prevXform;
            inst.HasMotionHistory = hasMotion;
            inst.CastsShadows = castsShadow;

            RenderMeshRecord mRec{};
            mRec.NativeMesh = mesh;
            mRec.NativeView = view;

            RenderMaterialRecord mtRec{};
            mtRec.RHIMaterialAsset = mat;
            mtRec.MaterialUUID = matUUID;
            mtRec.PatternMode = 3;
            mtRec.AlbedoColor = mat->GetDesc().BaseColor;
            mtRec.Roughness = mat->GetDesc().Roughness;
            mtRec.Metallic = mat->GetDesc().Metallic;
            mtRec.Emission = 0.0f;
            world.EmplaceMeshInstance(inst, mRec, mtRec);
        };

        auto renderAndRead8 = [&](const RenderWorld& world,
                                  const PerspectiveCamera& cam,
                                  const SceneRenderSettings& settings,
                                  bool cameraCut,
                                  std::vector<uint32_t>& outPixels,
                                  const std::string& label) -> bool {
            renderer.RenderWorldView(world, cam, &col8, &dep, settings, nullptr, {}, cameraCut);
            device.WaitIdle();
            bool rOk = Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + "]: RenderWorldView(8-bit) failed");
            rOk &= Check(ReadbackRGBA8Texture(device, col8, outPixels), std::string(tag) + " [" + label + "]: ReadbackRGBA8 failed");
            return rOk;
        };

        auto configureSun = [](RenderWorld& world, const glm::vec3& dir, float intensity) {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(dir);
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = intensity;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;
        };

        PerspectiveCamera frontCam;
        frontCam.SetPerspective(55.0f, 1.0f, 0.1f, 500.0f);
        frontCam.SetViewMatrix(
            glm::lookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            glm::vec3(0.0f, 1.0f, 5.0f));

        // G1: AgX Standard, AgX Punchy, ACES 2.0 vs ACES Filmic, and exact IEC 61966-2-1 sRGB OETF
        {
            RenderWorld world{};
            configureSun(world, glm::vec3(0.3f, 0.85f, 0.4f), 6.0f);
            addMesh(world, 1u, cubeMesh, cubeView, warmRedMat, 4001ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(2.2f)),
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(2.2f)));

            std::vector<uint32_t> acesFilmicPx, agxStdPx, agxPunchyPx, aces20Px;

            SceneRenderSettings sAcesF = MakeBaseSettings();
            sAcesF.ToneMappingMode = 0; // ACES Filmic
            ok &= renderAndRead8(world, frontCam, sAcesF, true, acesFilmicPx, "G1_ACESFilmic");

            SceneRenderSettings sAgxStd = MakeBaseSettings();
            sAgxStd.ToneMappingMode = 4; // AgX
            sAgxStd.AgXPunchy = false;
            ok &= renderAndRead8(world, frontCam, sAgxStd, true, agxStdPx, "G1_AgXStandard");

            SceneRenderSettings sAgxPunchy = sAgxStd;
            sAgxPunchy.AgXPunchy = true;
            ok &= renderAndRead8(world, frontCam, sAgxPunchy, true, agxPunchyPx, "G1_AgXPunchy");

            SceneRenderSettings sAces20 = MakeBaseSettings();
            sAces20.ToneMappingMode = 5; // ACES 2.0
            ok &= renderAndRead8(world, frontCam, sAces20, true, aces20Px, "G1_ACES20");

            const auto stdStats = ComputeRegionStats(agxStdPx, kW, 80u, 80u, 176u, 176u);
            const auto aces20Stats = ComputeRegionStats(aces20Px, kW, 80u, 80u, 176u, 176u);
            ok &= Check(stdStats.MeanR > 40.0 && aces20Stats.MeanR > 40.0,
                        std::string(tag) + " [G1]: AgX / ACES 2.0 produced unexpected dark output");
            ok &= Check(ComputeMeanAbsRGBDiff(agxStdPx, agxPunchyPx) > 1.0,
                        std::string(tag) + " [G1]: AgX Punchy must measurably differ from AgX Standard");
            ok &= Check(ComputeMeanAbsRGBDiff(acesFilmicPx, aces20Px) > 1.0,
                        std::string(tag) + " [G1]: ACES 2.0 must measurably differ from ACES Filmic");
        }

        // G2: Bradford White Balance, Lift/Gamma/Gain, 3D Color Grading LUT (raw .cube + cooked .kitetex Strict VFS + invalid diagnostic)
        {
            RenderWorld world{};
            configureSun(world, glm::vec3(0.2f, 0.9f, 0.5f), 2.5f);
            addMesh(world, 1u, cubeMesh, cubeView, warmRedMat, 4002ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(2.2f)),
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(2.2f)));

            // White Balance Warm vs Cool
            SceneRenderSettings sWarmWB = MakeBaseSettings();
            sWarmWB.WhiteBalanceTemperature = 3200.0f;
            SceneRenderSettings sCoolWB = MakeBaseSettings();
            sCoolWB.WhiteBalanceTemperature = 9500.0f;
            std::vector<uint32_t> warmPx, coolPx;
            ok &= renderAndRead8(world, frontCam, sWarmWB, true, warmPx, "G2_WBWarm");
            ok &= renderAndRead8(world, frontCam, sCoolWB, true, coolPx, "G2_WBCool");
            const auto warmStats = ComputeRegionStats(warmPx, kW, 80u, 80u, 176u, 176u);
            const auto coolStats = ComputeRegionStats(coolPx, kW, 80u, 80u, 176u, 176u);
            ok &= Check(ComputeMeanAbsRGBDiff(warmPx, coolPx) > 4.0 &&
                        (warmStats.MeanB - warmStats.MeanR) != (coolStats.MeanB - coolStats.MeanR),
                        std::string(tag) + " [G2_WB]: White balance temperature 3200K vs 9500K had no measurable shift");

            // Lift / Gamma / Gain shift
            SceneRenderSettings sGainBlue = MakeBaseSettings();
            sGainBlue.ColorGain = { 0.4f, 0.8f, 1.8f };
            std::vector<uint32_t> gainPx;
            ok &= renderAndRead8(world, frontCam, sGainBlue, true, gainPx, "G2_LGG");
            ok &= Check(ComputeMeanAbsRGBDiff(warmPx, gainPx) > 8.0,
                        std::string(tag) + " [G2_LGG]: ColorGain override produced insufficient shift");

            // Raw .cube swap LUT
            std::string lutErr;
            ok &= Check(renderer.SetColorGradingLUTFromCubeText(BuildChannelSwapCubeLUTText(32u), &lutErr) &&
                        renderer.HasCustomColorGradingLUT(),
                        std::string(tag) + " [G2_RawCube]: SetColorGradingLUTFromCubeText failed: " + lutErr);

            SceneRenderSettings sLut = MakeBaseSettings();
            sLut.ColorLUTIntensity = 1.0f;
            std::vector<uint32_t> swapRawPx;
            ok &= renderAndRead8(world, frontCam, sLut, true, swapRawPx, "G2_RawSwapLUT");
            const auto swapRawStats = ComputeRegionStats(swapRawPx, kW, 80u, 80u, 176u, 176u);
            ok &= Check(swapRawStats.MeanB > swapRawStats.MeanR + 20.0,
                        std::string(tag) + " [G2_RawSwapLUT]: R<->B swap 3D LUT should turn warm red cube strongly blue, got R=" +
                        std::to_string(swapRawStats.MeanR) + " B=" + std::to_string(swapRawStats.MeanB));

            renderer.ClearColorGradingLUT();
            ok &= Check(!renderer.HasCustomColorGradingLUT(),
                        std::string(tag) + " [G2_LUT]: ClearColorGradingLUT must reset HasCustomColorGradingLUT");

            // Invalid .cube diagnostic check (must not crash or clear prior error silently)
            std::string badLutErr;
            ok &= Check(!renderer.SetColorGradingLUTFromCubeText("TITLE \"Broken\"\nLUT_3D_SIZE 4\n0 0 0\n", &badLutErr) &&
                        !renderer.GetLastColorLUTDiagnostic().empty(),
                        std::string(tag) + " [G2_BadLUT]: malformed .cube must fail with diagnostic");

            // Cooked 3D LUT inside store-only KTPK v2 under Strict VFS
            const std::string cubeText32 = BuildChannelSwapCubeLUTText(32u);
            TextureCookRequest lutReq{};
            lutReq.AuthoredRef = "luts/cinema_swap.cube";
            lutReq.UsageTag = "ColorLUT_3D";
            const auto lutCook = TextureCooker::CookCubeLUTBytes(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(cubeText32.data()), cubeText32.size()),
                lutReq);
            ok &= Check(lutCook.Success, std::string(tag) + " [G2_CookedVFS]: CookCubeLUTBytes failed");

            ScopedTempDir pakDir(std::string("G2VFS_") + tag);
            const auto pakPath = pakDir.Root / "LutStrict.kitepak";
            CookManifest manifest;
            manifest.AddTexture(CookManifestEntry{
                "luts/cinema_swap.cube", "ColorLUT_3D", lutCook.DerivedPath,
                CookedPixelFormatToString(lutCook.PixelFormat), lutCook.Width, lutCook.Height, lutCook.MipCount, 1u });
            std::string manifestText;
            manifest.Serialize(manifestText);
            PackageWriter writer;
            writer.SetCompressionEnabled(false);
            ok &= Check(writer.Begin(pakPath) &&
                        writer.AddData(CookManifest::CanonicalPackagePath, manifestText.data(), manifestText.size(), 0, 0, false) &&
                        writer.AddData(lutCook.DerivedPath, lutCook.KiteTexBytes.data(), lutCook.KiteTexBytes.size(), 0, 0, false) &&
                        writer.Finish(),
                        std::string(tag) + " [G2_CookedVFS]: failed writing strict KTPK v2");

            std::vector<uint32_t> swapVfsPx;
            {
                ScopedStrictVFSMount vfsGuard(pakPath, true);
                std::string vfsLoadErr;
                ok &= Check(renderer.LoadColorGradingLUTFile("luts/cinema_swap.cube", &vfsLoadErr) &&
                            renderer.HasCustomColorGradingLUT(),
                            std::string(tag) + " [G2_CookedVFS]: LoadColorGradingLUTFile under Strict VFS failed: " + vfsLoadErr);
                SceneRenderSettings sLutVfs = sLut;
                sLutVfs.ColorLUTPath = "luts/cinema_swap.cube";
                ok &= renderAndRead8(world, frontCam, sLutVfs, true, swapVfsPx, "G2_CookedSwapLUT");
            }
            const auto swapVfsStats = ComputeRegionStats(swapVfsPx, kW, 80u, 80u, 176u, 176u);
            ok &= Check(swapVfsStats.MeanB > swapVfsStats.MeanR + 20.0,
                        std::string(tag) + " [G2_CookedVFS]: Strict VFS cooked 3D LUT did not apply R<->B swap on GPU");
            renderer.ClearColorGradingLUT();
        }

        // G3: Physical Camera EV100 (manual aperture/shutter/ISO + AutoExposure EV100 bounds)
        {
            RenderWorld world{};
            configureSun(world, glm::vec3(0.3f, 0.85f, 0.4f), 8.0f);
            addMesh(world, 1u, cubeMesh, cubeView, whiteMat, 4003ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(2.2f)),
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(2.2f)));

            SceneRenderSettings sBrightEV = MakeBaseSettings();
            sBrightEV.UsePhysicalCameraExposure = true;
            sBrightEV.CameraAperture = 2.8f;
            sBrightEV.CameraShutterSpeed = 1.0f / 60.0f;
            sBrightEV.CameraISO = 400.0f;
            sBrightEV.ExposureCompensationEV = 1.0f;

            SceneRenderSettings sDimEV = MakeBaseSettings();
            sDimEV.UsePhysicalCameraExposure = true;
            sDimEV.CameraAperture = 16.0f;
            sDimEV.CameraShutterSpeed = 1.0f / 1000.0f;
            sDimEV.CameraISO = 100.0f;
            sDimEV.ExposureCompensationEV = -1.0f;

            std::vector<uint32_t> brightPx, dimPx;
            ok &= renderAndRead8(world, frontCam, sBrightEV, true, brightPx, "G3_EVBright");
            ok &= renderAndRead8(world, frontCam, sDimEV, true, dimPx, "G3_EVDim");
            const auto brightStats = ComputeRegionStats(brightPx, kW, 80u, 80u, 176u, 176u);
            const auto dimStats = ComputeRegionStats(dimPx, kW, 80u, 80u, 176u, 176u);
            ok &= Check(brightStats.MeanLuma > dimStats.MeanLuma + 25.0,
                        std::string(tag) + " [G3_ManualEV100]: bright EV100 must exceed dim EV100 (bright=" +
                        std::to_string(brightStats.MeanLuma) + ", dim=" + std::to_string(dimStats.MeanLuma) + ")");

            // AutoExposure clamped EV100 window vs darker EV100 window
            SceneRenderSettings sAEHigh = MakeBaseSettings();
            sAEHigh.EnableAutoExposure = true;
            sAEHigh.UsePhysicalCameraExposure = true;
            sAEHigh.AutoExposureMinEV100 = -4.0f;
            sAEHigh.AutoExposureMaxEV100 = 0.0f;
            sAEHigh.AutoExposureSpeed = 25.0f;
            std::vector<uint32_t> aeHighPx;
            for (int f = 0; f < 4; ++f) {
                ok &= renderAndRead8(world, frontCam, sAEHigh, f == 0, aeHighPx, "G3_AE");
            }
            const auto aeStats = ComputeRegionStats(aeHighPx, kW, 80u, 80u, 176u, 176u);
            ok &= Check(aeStats.MeanLuma > 10.0,
                        std::string(tag) + " [G3_AutoExposure]: AutoExposure EV100 produced unexpected zero output");
        }

        // G4: Bokeh Depth of Field (in-focus sharp edge vs wide-aperture defocused blur)
        {
            RenderWorld world{};
            configureSun(world, glm::vec3(0.3f, 0.85f, 0.4f), 4.0f);
            // Thin bright foreground pillar at z = 0 (3m from camera at z = 3)
            addMesh(world, 1u, cubeMesh, cubeView, whiteMat, 4004ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.35f, 1.8f, 0.35f)),
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.35f, 1.8f, 0.35f)));

            PerspectiveCamera dofCam;
            dofCam.SetPerspective(50.0f, 1.0f, 0.1f, 500.0f);
            dofCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 1.0f, 3.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 1.0f, 3.0f));

            SceneRenderSettings sSharp = MakeBaseSettings();
            sSharp.EnableDepthOfField = true;
            sSharp.DOFFocusDistance = 3.0f;
            sSharp.DOFFocalLengthMm = 85.0f;
            sSharp.DOFAperture = 1.4f;
            sSharp.DOFMaxBlurRadiusPx = 16.0f;
            sSharp.DOFSampleCount = 24u;

            SceneRenderSettings sBlur = sSharp;
            sBlur.DOFFocusDistance = 60.0f; // foreground pillar now heavily defocused

            std::vector<uint32_t> sharpPx, blurPx;
            ok &= renderAndRead8(world, dofCam, sSharp, true, sharpPx, "G4_DOFSharp");
            ok &= renderAndRead8(world, dofCam, sBlur, true, blurPx, "G4_DOFDefocused");

            const double sharpGrad = ComputeHorizontalEdgeGradient(sharpPx, kW, 40u, 216u, 96u, 160u);
            const double blurGrad = ComputeHorizontalEdgeGradient(blurPx, kW, 40u, 216u, 96u, 160u);
            ok &= Check(ComputeMeanAbsRGBDiff(sharpPx, blurPx) > 2.0 && sharpGrad > blurGrad + 5.0,
                        std::string(tag) + " [G4_DOF]: expected in-focus edge gradient > defocused (sharpGrad=" +
                        std::to_string(sharpGrad) + ", blurGrad=" + std::to_string(blurGrad) + ")");
        }

        // G5: Per-Object Motion Blur (translating foreground mesh with TAA ON & TAA OFF)
        {
            const glm::mat4 prevXf = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(-1.8f, 1.0f, 0.0f)), glm::vec3(0.4f, 1.8f, 0.4f));
            const glm::mat4 currXf = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.8f, 1.0f, 0.0f)), glm::vec3(0.4f, 1.8f, 0.4f));

            PerspectiveCamera mbCam;
            mbCam.SetPerspective(55.0f, 1.0f, 0.1f, 500.0f);
            mbCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 1.0f, 5.0f));

            for (int taaIdx = 0; taaIdx < 2; ++taaIdx) {
                const bool taaOn = (taaIdx == 1);
                RenderWorld wPrev{};
                configureSun(wPrev, glm::vec3(0.3f, 0.85f, 0.4f), 4.0f);
                addMesh(wPrev, 1u, cubeMesh, cubeView, whiteMat, 4005ull, prevXf, prevXf, false);

                RenderWorld wCurr{};
                configureSun(wCurr, glm::vec3(0.3f, 0.85f, 0.4f), 4.0f);
                addMesh(wCurr, 1u, cubeMesh, cubeView, whiteMat, 4005ull, currXf, prevXf, true);

                SceneRenderSettings sStatic = MakeBaseSettings();
                sStatic.EnableTAA = taaOn;
                sStatic.EnableMotionBlur = false;

                SceneRenderSettings sMoving = MakeBaseSettings();
                sMoving.EnableTAA = taaOn;
                sMoving.EnableMotionBlur = true;
                sMoving.MotionBlurIntensity = 1.5f;
                sMoving.MotionBlurMaxVelocityPx = 48.0f;
                sMoving.MotionBlurSampleCount = 12u;

                std::vector<uint32_t> noMbPx, mbPx;
                // Record frame 0 at prevXf (populates ViewContext previous object transform), then frame 1 at currXf
                ok &= renderAndRead8(wPrev, mbCam, sStatic, true, noMbPx, taaOn ? "G5_NoMB_TAA_Prev" : "G5_NoMB_Prev");
                ok &= renderAndRead8(wCurr, mbCam, sStatic, false, noMbPx, taaOn ? "G5_NoMB_TAA_Curr" : "G5_NoMB_Curr");

                ok &= renderAndRead8(wPrev, mbCam, sMoving, true, mbPx, taaOn ? "G5_MB_TAA_Prev" : "G5_MB_Prev");
                ok &= renderAndRead8(wCurr, mbCam, sMoving, false, mbPx, taaOn ? "G5_MB_TAA_Curr" : "G5_MB_Curr");

                // Verify motion wake behind trailing edge and overall measurable streak
                const double diff = ComputeMeanAbsRGBDiff(noMbPx, mbPx);
                ok &= Check(diff > 1.0,
                            std::string(tag) + " [G5_MotionBlur " + (taaOn ? "TAA=ON" : "TAA=OFF") +
                            "]: per-object motion blur produced insufficient velocity streak (diff=" +
                            std::to_string(diff) + ")");
            }
        }

        // G6: Combined Open-World Soak (PhysicalAtmosphere + Clouds + 3-Cascade DDGI + Area VSM + Stochastic SSR + AgX + 3D LUT + EV100 + DOF + Motion Blur)
        {
            std::string soakLutErr;
            ok &= Check(renderer.SetColorGradingLUTFromCubeText(BuildChannelSwapCubeLUTText(32u), &soakLutErr),
                        std::string(tag) + " [G6_Soak]: SetColorGradingLUTFromCubeText failed: " + soakLutErr);

            SceneRenderSettings soakSettings = MakeBaseSettings();
            soakSettings.QualityPreset = RenderQualityPreset::High;
            soakSettings.EnableSkybox = true;
            soakSettings.EnablePhysicalAtmosphere = true;
            soakSettings.EnableDynamicSkyIBL = true;
            soakSettings.DynamicSkyIBLAmortizationFrames = 6u;
            soakSettings.EnableVolumetricClouds = true;
            soakSettings.EnableVolumetricFog = true;
            soakSettings.FogTemporalWeight = 0.8f;
            soakSettings.EnableDDGI = true;
            soakSettings.DDGIMaxCascades = 3u;
            soakSettings.DDGIMaxProbesPerFrame = 8u;
            soakSettings.EnableShadows = true;
            soakSettings.EnableVirtualShadowMaps = true;
            soakSettings.EnableSSR = true;
            soakSettings.SSRBackend = SSRBackendMode::StochasticHiZ;
            soakSettings.EnableTAA = true;
            soakSettings.EnableBloom = true;
            soakSettings.EnableToneMapping = true;
            soakSettings.ToneMappingMode = 4; // AgX
            soakSettings.UseExactSRGBOETF = true;
            soakSettings.ColorLUTIntensity = 0.25f;
            soakSettings.UsePhysicalCameraExposure = true;
            soakSettings.EnableAutoExposure = true;
            soakSettings.AutoExposureMinEV100 = -2.0f;
            soakSettings.AutoExposureMaxEV100 = 16.0f;
            soakSettings.EnableDepthOfField = true;
            soakSettings.DOFFocusDistance = 12.0f;
            soakSettings.DOFAperture = 2.8f;
            soakSettings.DOFMaxBlurRadiusPx = 10.0f;
            soakSettings.DOFSampleCount = 16u;
            soakSettings.EnableMotionBlur = true;
            soakSettings.MotionBlurIntensity = 0.6f;
            soakSettings.MotionBlurSampleCount = 12u;

            PerspectiveCamera soakCam;
            soakCam.SetPerspective(60.0f, 1.0f, 0.2f, 20000.0f);

            const auto soakStart = std::chrono::steady_clock::now();
            glm::mat4 prevMovingCubeXf = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.5f, 0.0f));

            for (uint32_t frame = 0u; frame < soakFrames; ++frame) {
                const float t = static_cast<float>(frame) * 0.016f;
                const float angle = t * 0.35f;

                RenderWorld world{};
                world.SceneTime = t;
                world.PrevSceneTime = (frame > 0u) ? (t - 0.016f) : 0.0f;

                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(std::sin(angle) * 0.5f, 0.45f + 0.35f * std::cos(angle * 0.5f), 0.55f));
                sun.Color = { 1.0f, 0.97f, 0.92f };
                sun.Intensity = 1.0f;
                sun.AmbientIntensity = 0.30f;
                sun.CastsShadows = true;
                world.DirectionalLight = sun;

                world.Skybox.Authored = true;
                world.Skybox.Enabled = true;
                world.Skybox.EnvironmentLighting = true;
                world.Skybox.SyncWithSun = true;
                world.Skybox.Type = 2; // PhysicalAtmosphere
                world.Skybox.Intensity = 1.0f;
                world.Skybox.Turbidity = 1.0f;

                world.VolumetricClouds.Authored = true;
                world.VolumetricClouds.Enabled = true;
                world.VolumetricClouds.Coverage = 0.52f;
                world.VolumetricClouds.MaxRaymarchSteps = 24u;

                RenderDDGIProbeGrid ddgi{};
                ddgi.Enabled = true;
                ddgi.CascadeCount = 3;
                ddgi.GridDimensions = { 8, 4, 8 };
                ddgi.GridSpacing = { 2.0f, 2.0f, 2.0f };
                ddgi.CascadeSpacingScale = 3.0f;
                ddgi.FollowCamera = true;
                ddgi.MaxProbesPerFrame = 8;
                ddgi.RaysPerProbe = 64;
                world.DDGIProbeGrid = ddgi;

                RenderRectLight rect{};
                rect.EntityID = 50u;
                rect.Position = { 0.0f, 4.0f, 2.0f };
                rect.Direction = { 0.0f, -1.0f, -0.3f };
                rect.Color = { 1.0f, 0.9f, 0.8f };
                rect.Intensity = 12.0f;
                rect.Width = 2.0f;
                rect.Height = 1.0f;
                rect.Range = 20.0f;
                rect.ShadowPolicy = AreaLightShadowPolicy::VSMSoftArea;
                rect.Shadows.CastShadows = true;
                world.RectLights.push_back(rect);

                RenderSpotLight spot{};
                spot.EntityID = 51u;
                spot.Position = { -2.5f, 3.5f, 1.0f };
                spot.Direction = glm::normalize(glm::vec3(0.5f, -1.0f, -0.3f));
                spot.Intensity = 10.0f;
                spot.LightChannelMask = 0x3u;
                world.SpotLights.push_back(spot);

                addMesh(world, 10u, planeMesh, planeView, mirrorFloorMat, 4010ull, glm::mat4(1.0f), glm::mat4(1.0f), false, false);
                const glm::mat4 currCubeXf = glm::translate(glm::mat4(1.0f), glm::vec3(std::sin(t * 2.0f) * 2.5f, 1.5f, -3.0f));
                addMesh(world, 11u, cubeMesh, cubeView, warmRedMat, 4011ull, currCubeXf, prevMovingCubeXf, frame > 0u, true);
                prevMovingCubeXf = currCubeXf;

                const glm::vec3 camPos(std::sin(angle * 0.25f) * 2.0f, 3.0f, 9.0f);
                soakCam.SetViewMatrix(
                    glm::lookAt(camPos, glm::vec3(0.0f, 1.5f, -3.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    camPos);

                renderer.RenderWorldView(world, soakCam, &col8, &dep, soakSettings, nullptr, {}, frame == 0u, RenderViewKind::Main, 1.0f / 60.0f);
                ok &= Check(renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [G6_Soak]: RenderWorldView failed at frame " + std::to_string(frame));
                if (!ok) break;

                if (((frame + 1u) % 100u) == 0u || (frame + 1u) == soakFrames) {
                    device.WaitIdle();
                    const auto now = std::chrono::steady_clock::now();
                    const double elapsedSec = std::chrono::duration<double>(now - soakStart).count();
                    std::cout << "[SOAK][" << tag << "] frame " << (frame + 1u) << "/" << soakFrames
                              << " elapsed=" << elapsedSec << "s draws=" << renderer.GetDrawCallCount() << "\n" << std::flush;
                }
            }

            device.WaitIdle();
            std::vector<uint32_t> final8;
            ok &= Check(ReadbackRGBA8Texture(device, col8, final8),
                        std::string(tag) + " [G6_Soak]: final RGBA8 readback failed");
            if (final8.size() == static_cast<size_t>(kW) * kH) {
                const auto stats = ComputeRegionStats(final8, kW, 16u, 16u, kW - 16u, kH - 16u);
                ok &= Check(stats.MeanLuma > 1.0,
                            std::string(tag) + " [G6_Soak]: final soaked frame is unexpectedly black");
            }
            renderer.ClearColorGradingLUT();
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << ": G1 (AgX/ACES2.0/sRGB), G2 (WB/LGG/3D LUT raw+StrictVFS), G3 (EV100/AutoExposure), G4 (Bokeh DOF), G5 (MotionBlur TAA ON/OFF), G6 (Open-World Soak x"
                      << soakFrames << ") passed with 0 validation errors.\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    uint32_t soakFrames = 12u;
    bool framesExplicit = false;
    bool enableValidation = true;
    bool runDX12 = true;
    bool runVulkan = true;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--frames" && (i + 1) < argc) {
            soakFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
            framesExplicit = true;
        } else if (arg == "--soak") {
            if (!framesExplicit) soakFrames = 1000u;
        } else if (arg == "--no-validation") {
            enableValidation = false;
        } else if (arg == "--backend" && (i + 1) < argc) {
            const std::string b = argv[++i];
            runDX12 = (b == "dx12" || b == "d3d12" || b == "Direct3D12");
            runVulkan = (b == "vulkan" || b == "vk" || b == "Vulkan");
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= RunCPUContractTests();
    if (runDX12) {
        ok &= RunBackendSuite(RHI::RHIType::Direct3D12, soakFrames, enableValidation);
    }
    if (runVulkan) {
        ok &= RunBackendSuite(RHI::RHIType::Vulkan, soakFrames, enableValidation);
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteCinemaColorAndPostProcessTests FAILED\n";
        return 1;
    }
    std::cout << "KiteCinemaColorAndPostProcessTests PASSED\n";
    return 0;
}
