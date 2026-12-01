#include <Kite/AudioClip.hpp>
#include <Kite/AudioEngine.hpp>
#include <Kite/AudioSource.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphResources.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/UI/UIFont.hpp>
#include <Passes/PassShaderUtils.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace Kite;

namespace {

    bool CheckCond(bool cond, const char* desc, const char* file, int line) {
        if (!cond) {
            std::cerr << "\n[STRICT VFS & AUDIO TEST FAIL] " << desc << "\n  Source: " << file << ":" << line << "\n";
            return false;
        }
        return true;
    }

} // namespace

#define STRICT_CHECK(cond, desc) \
    do { \
        if (!CheckCond((cond), (desc), __FILE__, __LINE__)) { \
            return false; \
        } \
    } while (0)

namespace {

    std::vector<uint8_t> MakeTestTga2x2(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::vector<uint8_t> bytes(18 + 2 * 2 * 4, 0);
        bytes[2] = 2; // Uncompressed true-color
        bytes[12] = 2;
        bytes[14] = 2;
        bytes[16] = 32;
        bytes[17] = 0x28; // top-left origin, 8-bit alpha
        for (size_t i = 0; i < 4; ++i) {
            bytes[18 + i * 4 + 0] = b;
            bytes[18 + i * 4 + 1] = g;
            bytes[18 + i * 4 + 2] = r;
            bytes[18 + i * 4 + 3] = a;
        }
        return bytes;
    }

    std::vector<uint8_t> MakeTestSineWavBytes(uint32_t sampleRate = 48000, uint32_t durationMs = 250, float freqHz = 440.0f) {
        const uint32_t numSamples = (sampleRate * durationMs) / 1000u;
        const uint32_t dataSize = numSamples * sizeof(int16_t);
        const uint32_t riffSize = 36u + dataSize;

        std::vector<uint8_t> wav(44u + dataSize, 0);
        auto writeU32 = [&](size_t off, uint32_t v) { std::memcpy(wav.data() + off, &v, 4); };
        auto writeU16 = [&](size_t off, uint16_t v) { std::memcpy(wav.data() + off, &v, 2); };

        std::memcpy(wav.data() + 0, "RIFF", 4);
        writeU32(4, riffSize);
        std::memcpy(wav.data() + 8, "WAVE", 4);
        std::memcpy(wav.data() + 12, "fmt ", 4);
        writeU32(16, 16u);
        writeU16(20, 1u); // PCM
        writeU16(22, 1u); // mono
        writeU32(24, sampleRate);
        writeU32(28, sampleRate * 2u);
        writeU16(32, 2u);
        writeU16(34, 16u);
        std::memcpy(wav.data() + 36, "data", 4);
        writeU32(40, dataSize);

        for (uint32_t i = 0; i < numSamples; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(sampleRate);
            const float sample = std::sin(2.0f * 3.14159265f * freqHz * t);
            const int16_t s16 = static_cast<int16_t>(sample * 24000.0f);
            std::memcpy(wav.data() + 44u + i * 2u, &s16, sizeof(s16));
        }
        return wav;
    }

    const char* kValidKiteFontText =
        "# Kite MSDF Font Asset File\n"
        "LineHeight: 1.2\n"
        "Ascent: 0.9\n"
        "TextureIndex: 0\n"
        "GlyphCount: 1\n"
        "Glyphs:\n"
        "  - Codepoint: 65\n"
        "    AdvanceX: 0.6\n"
        "    PlaneBounds: [0, 0, 0.5, 0.8]\n"
        "    AtlasBounds: [0, 0, 0.1, 0.1]\n";

    bool TestStrictVFSAndBypasses(const std::filesystem::path& workDir) {
        const std::filesystem::path assetDir = workDir / "assets";
        std::error_code ec;
        std::filesystem::create_directories(assetDir / "shaders", ec);
        std::filesystem::create_directories(assetDir / "fonts", ec);
        std::filesystem::create_directories(assetDir / "textures", ec);
        std::filesystem::create_directories(assetDir / "audio", ec);

        const std::string looseText = "loose-disk-text-should-be-blocked";
        const std::string looseIdText = "# KiteFileIdentity: 1 999888777\nName: LooseOnly\n";
        const std::string looseShader = "float4 PSMain() : SV_Target0 { return float4(1, 0, 0, 1); }\n";
        const auto looseTex = MakeTestTga2x2(255, 0, 0, 255);
        const auto looseWav = MakeTestSineWavBytes();

        STRICT_CHECK(FileSystem::WriteTextFileAtomically(assetDir / "loose_only.txt", looseText), "Write loose txt");
        STRICT_CHECK(FileSystem::WriteBinaryFileAtomically(assetDir / "loose_only.bin", looseTex.data(), looseTex.size()), "Write loose bin");
        STRICT_CHECK(FileSystem::WriteTextFileAtomically(assetDir / "loose_id.kiteasset", looseIdText), "Write loose id");
        STRICT_CHECK(FileSystem::WriteTextFileAtomically(assetDir / "shaders/LooseOnly.hlsl", looseShader), "Write loose shader");
        STRICT_CHECK(FileSystem::WriteTextFileAtomically(assetDir / "fonts/LooseFont.kitefont", kValidKiteFontText), "Write loose font");
        STRICT_CHECK(FileSystem::WriteBinaryFileAtomically(assetDir / "textures/loose_only.tga", looseTex.data(), looseTex.size()), "Write loose tga");
        STRICT_CHECK(FileSystem::WriteBinaryFileAtomically(assetDir / "audio/loose_only.wav", looseWav.data(), looseWav.size()), "Write loose wav");

        const std::filesystem::path pakPath = workDir / "StrictOnly.kitepak";
        const std::string packedText = "packed-only-text-value";
        const std::string packedIdText = "# KiteFileIdentity: 1 111222333\nName: PackedOnly\n";
        const std::string packedShader = "float4 PSMain() : SV_Target0 { return float4(0, 1, 0, 1); }\n";
        const auto packedTex = MakeTestTga2x2(0, 255, 0, 255);
        const auto packedWav = MakeTestSineWavBytes(48000, 300, 523.25f);

        {
            PackageWriter writer;
            STRICT_CHECK(writer.Begin(pakPath), "Begin strict test pak");
            STRICT_CHECK(writer.AddData("packed.txt", packedText.data(), packedText.size()), "Pack packed.txt");
            STRICT_CHECK(writer.AddData("packed_id.kiteasset", packedIdText.data(), packedIdText.size()), "Pack packed_id");
            STRICT_CHECK(writer.AddData("shaders/PackedShader.hlsl", packedShader.data(), packedShader.size()), "Pack shader");
            STRICT_CHECK(writer.AddData("fonts/PackedFont.kitefont", kValidKiteFontText, std::strlen(kValidKiteFontText)), "Pack font");
            STRICT_CHECK(writer.AddData("textures/packed_tex.tga", packedTex.data(), packedTex.size()), "Pack tga");
            STRICT_CHECK(writer.AddData("audio/packed_tone.wav", packedWav.data(), packedWav.size()), "Pack wav");
            STRICT_CHECK(writer.Finish(), "Finish strict test pak");
        }

        const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
        FileSystem::SetAssetDirectory(assetDir);
        STRICT_CHECK(FileSystem::MountPackage(pakPath), "Mount StrictOnly.kitepak");
        FileSystem::SetStrictPackageMode(true);
        STRICT_CHECK(FileSystem::IsStrictPackageMode(), "Strict package mode enabled");

        // 1. Core FileSystem API strict enforcement
        STRICT_CHECK(FileSystem::Exists("packed.txt"), "Packed exists via relative ref");
        STRICT_CHECK(FileSystem::Exists(assetDir / "packed.txt"), "Packed exists via assetDir-rooted path");
        STRICT_CHECK(!FileSystem::Exists("loose_only.txt"), "Loose relative txt blocked in strict mode");
        STRICT_CHECK(!FileSystem::Exists(assetDir / "loose_only.txt"), "Loose absolute txt blocked in strict mode");
        STRICT_CHECK(!FileSystem::Exists("Engine/Resources/Shaders/ForwardPBR.hlsl"), "Loose Engine/Resources shader blocked when absent from pak");

        STRICT_CHECK(FileSystem::StatFile("packed.txt").Exists, "StatFile finds packed entry");
        STRICT_CHECK(!FileSystem::StatFile(assetDir / "loose_only.txt").Exists, "StatFile blocks loose file in strict mode");

        STRICT_CHECK(FileSystem::ReadTextFile("packed.txt") == packedText, "ReadTextFile reads packed entry");
        STRICT_CHECK(FileSystem::ReadTextFile(assetDir / "loose_only.txt").empty(), "ReadTextFile blocks loose file in strict mode");
        STRICT_CHECK(FileSystem::ReadBinaryFile(assetDir / "loose_only.bin").empty(), "ReadBinaryFile blocks loose binary in strict mode");

        uint64_t idVal = 0;
        std::string idErr;
        STRICT_CHECK(FileSystem::ReadFileIdentity("packed_id.kiteasset", idVal, &idErr) && idVal == 111222333ULL,
                     "ReadFileIdentity reads packed asset");
        idVal = 0;
        STRICT_CHECK(!FileSystem::ReadFileIdentity(assetDir / "loose_id.kiteasset", idVal, &idErr) && idVal == 0,
                     "ReadFileIdentity blocks loose file in strict mode");

        STRICT_CHECK(!FileSystem::ResolveAssetPath("shaders/PackedShader.hlsl").empty(), "ResolveAssetPath returns packed shader");
        STRICT_CHECK(FileSystem::ResolveAssetPath("shaders/LooseOnly.hlsl").empty(), "ResolveAssetPath returns empty for loose shader");
        STRICT_CHECK(FileSystem::ResolveAssetPath(assetDir / "loose_only.txt").empty(), "ResolveAssetPath returns empty for loose assetDir file");

        // 2. Direct-disk bypass callers routed through VFS cleanly
        // 2a. PassShaderUtils
        {
            std::filesystem::path foundPath;
            std::string foundSource;
            STRICT_CHECK(Passes::LoadSceneShaderSource("PackedShader.hlsl", foundPath, foundSource, "StrictTest") &&
                             foundSource == packedShader,
                         "PassShaderUtils reads packed shader in strict mode");
            STRICT_CHECK(!Passes::LoadSceneShaderSource("LooseOnly.hlsl", foundPath, foundSource, "StrictTest"),
                         "PassShaderUtils rejects loose-only shader in strict mode");
            STRICT_CHECK(Passes::FindSceneShaderPath("ForwardPBR.hlsl").empty(),
                         "PassShaderUtils blocks Engine/Resources disk shader scan when strict mode is active");
        }

        // 2b. MaterialGraphResources
        {
            MaterialGraphDocument doc = MaterialGraph::Create("StrictTex");
            MaterialHLSLSource src;
            src.Textures.push_back({ 1, "textures/packed_tex.tga", "sRGB", "LinearRepeat", "u_Packed", "s_Packed", 0, "Error" });
            MaterialGraphResourceSet resSet;
            MaterialGraphDiagnostic diag;
            STRICT_CHECK(MaterialGraphResources::Resolve(doc, src, resSet, &diag),
                         "MaterialGraphResources resolves packed texture in strict mode");

            MaterialHLSLSource looseSrc;
            looseSrc.Textures.push_back({ 1, "textures/loose_only.tga", "sRGB", "LinearRepeat", "u_Loose", "s_Loose", 0, "Error" });
            MaterialGraphResourceSet looseSet;
            STRICT_CHECK(!MaterialGraphResources::Resolve(doc, looseSrc, looseSet, &diag),
                         "MaterialGraphResources rejects loose-only disk texture in strict mode");
        }

        // 2c. UIFont
        {
            UIFont packedFont;
            STRICT_CHECK(packedFont.LoadFromKiteFont("fonts/PackedFont.kitefont") && packedFont.GetGlyph(65) != nullptr,
                         "UIFont::LoadFromKiteFont loads packed font in strict mode");
            UIFont looseFont;
            STRICT_CHECK(!looseFont.LoadFromKiteFont("fonts/LooseFont.kitefont"),
                         "UIFont::LoadFromKiteFont rejects loose-only font in strict mode");
            std::string ttfErr;
            STRICT_CHECK(!looseFont.LoadFromTTF("fonts/MissingRoboto.ttf", &ttfErr),
                         "UIFont::LoadFromTTF rejects missing font in strict mode");
        }

        // 2d. RHIShaderCompiler::LoadOrCompileFromFile strict miss on loose-only
        {
            RHI::RHIShaderCompileDesc desc;
            desc.EntryPoint = "PSMain";
            desc.Stage = RHI::RHIShaderStage::Fragment;
            desc.Format = RHI::RHIShaderFormat::DXIL;
            auto looseRes = RHI::RHIShaderCompiler::Get().LoadOrCompileFromFile(assetDir / "shaders/LooseOnly.hlsl", desc, workDir / "sh_cache");
            STRICT_CHECK(!looseRes.Success, "RHIShaderCompiler rejects loose-only shader file under strict mode");
        }

        // 3. VFS AudioClip + AudioSource + AudioEngine (ma_vfs NoDevice PCM rendering)
        {
            AudioEngineSpecification spec;
            spec.SampleRate = 48000;
            spec.Channels = 2;
            spec.HeadlessSafe = false;
            spec.NoDevice = true;
            STRICT_CHECK(AudioEngine::Init(spec) && !AudioEngine::IsHeadless(),
                         "AudioEngine initializes deterministic NoDevice miniaudio engine with ma_vfs");

            // Loose-only audio must fail strictly even though assets/audio/loose_only.wav is on disk
            auto looseClip = AudioClip::Create("audio/loose_only.wav", false);
            STRICT_CHECK(looseClip && !looseClip->IsLoaded(),
                         "AudioClip blocks loose-only .wav under strict mode");
            AudioSource looseSource;
            STRICT_CHECK(!looseSource.Load("audio/loose_only.wav", false),
                         "AudioSource blocks loose-only decoded .wav under strict mode");
            STRICT_CHECK(!looseSource.Load("audio/loose_only.wav", true),
                         "AudioSource blocks loose-only streaming .wav under strict mode");

            // Packed audio must load, play, and mix non-zero PCM frames via ma_vfs in BOTH decode & stream modes
            for (bool stream : { false, true }) {
                AudioSource packedSource;
                STRICT_CHECK(packedSource.Load("audio/packed_tone.wav", stream),
                             "AudioSource loads packed .wav from Data.kitepak via ma_vfs");
                STRICT_CHECK(packedSource.GetClip() && packedSource.GetClip()->IsLoaded() &&
                                 packedSource.GetClip()->GetSampleRate() == 48000,
                             "AudioClip reports exact packed WAV sample rate");
                packedSource.SetSpatial(false);
                packedSource.SetVolume(1.0f);
                packedSource.SetLooping(true);
                packedSource.Play();

                std::vector<float> pcm(4096u * 2u, 0.0f);
                uint64_t framesRead = 0;
                STRICT_CHECK(AudioEngine::ReadPCMFrames(pcm.data(), 4096u, &framesRead) && framesRead == 4096u,
                             "ReadPCMFrames mixes audio frames from VFS ma_sound");
                float maxAbs = 0.0f;
                for (float v : pcm) maxAbs = std::max(maxAbs, std::abs(v));
                STRICT_CHECK(maxAbs > 0.05f,
                             "Rendered PCM buffer contains non-silent sine signal from Data.kitepak");
                packedSource.Stop();
            }

            AudioEngine::Shutdown();
        }

        FileSystem::UnmountPackage();
        STRICT_CHECK(!FileSystem::IsStrictPackageMode(), "UnmountPackage resets strict package mode");
        FileSystem::SetAssetDirectory(prevAssetDir);
        return true;
    }

    bool TestCookerRetiresLooseAudioDirectory(const std::filesystem::path& workDir) {
        const std::filesystem::path projRoot = workDir / "CookAudioProject";
        const std::filesystem::path assetsDir = projRoot / "assets";
        const std::filesystem::path exportDir = workDir / "CookAudioExport";
        const std::filesystem::path dummyExeDir = workDir / "DummyExeDir";
        std::error_code ec;
        std::filesystem::remove_all(projRoot, ec);
        std::filesystem::remove_all(exportDir, ec);
        std::filesystem::remove_all(dummyExeDir, ec);
        std::filesystem::create_directories(assetsDir / "audio", ec);
        std::filesystem::create_directories(assetsDir / "scenes", ec);
        std::filesystem::create_directories(dummyExeDir, ec);

        const std::string projYaml =
            "SchemaVersion: 2\n"
            "Name: StrictAudioCookTest\n"
            "AssetDirectory: assets\n"
            "StartScene: scenes/Start.kitescene\n"
            "RHIBackend: Direct3D12\n";
        const std::string sceneYaml = "Scene: Start\nEntities:\n";
        const auto wavBytes = MakeTestSineWavBytes(48000, 200, 660.0f);

        STRICT_CHECK(FileSystem::WriteTextFileAtomically(projRoot / "StrictAudio.kiteproj", projYaml), "Write test project");
        STRICT_CHECK(FileSystem::WriteTextFileAtomically(assetsDir / "scenes/Start.kitescene", sceneYaml), "Write start scene");
        STRICT_CHECK(FileSystem::WriteBinaryFileAtomically(assetsDir / "audio/cook_tone.wav", wavBytes.data(), wavBytes.size()), "Write cook_tone.wav");
        STRICT_CHECK(FileSystem::WriteTextFileAtomically(dummyExeDir / "KiteRuntime.exe", "dummy"), "Write dummy KiteRuntime.exe");

        CookSettings settings;
        settings.ProjectPath = projRoot / "StrictAudio.kiteproj";
        settings.AssetDirectory = assetsDir;
        settings.OutputDirectory = exportDir;
        settings.ExecutableDirectory = dummyExeDir;
        settings.Profile = CookProfile::Shipping;
        settings.CopyExecutables = true;
        settings.IncludeShaders = false;
        settings.CookTextures = false;
        settings.EnableDerivedCache = false;
        settings.RunAssetLintPreflight = false;
        settings.RequireScriptsDll = false;
        settings.VerifyStagedRuntimeContent = false;

        const CookResult res = ProjectCooker::CookProject(settings);
        STRICT_CHECK(res.Success, "ProjectCooker succeeds on audio project");
        STRICT_CHECK(!std::filesystem::exists(exportDir / "assets"),
                     "Cooked export contains NO loose assets/ or assets/audio/ directory");

        // Verify audio plays straight from cooked Data.kitepak under strict mode
        const auto prevAsset = FileSystem::GetAssetDirectory();
        FileSystem::SetAssetDirectory(exportDir);
        STRICT_CHECK(FileSystem::MountPackage(res.PackagePath), "Mount cooked audio Data.kitepak");
        FileSystem::SetStrictPackageMode(true);

        AudioEngineSpecification spec;
        spec.SampleRate = 48000;
        spec.Channels = 2;
        spec.HeadlessSafe = false;
        spec.NoDevice = true;
        STRICT_CHECK(AudioEngine::Init(spec), "Init AudioEngine for cooked pak playback");
        AudioSource src;
        STRICT_CHECK(src.Load("audio/cook_tone.wav", false), "Play cooked audio/cook_tone.wav from Data.kitepak under strict mode");
        src.Play();
        std::vector<float> pcm(2048u * 2u, 0.0f);
        uint64_t readFrames = 0;
        STRICT_CHECK(AudioEngine::ReadPCMFrames(pcm.data(), 2048u, &readFrames) && readFrames == 2048u, "Read cooked audio PCM");
        float maxAbs = 0.0f;
        for (float v : pcm) maxAbs = std::max(maxAbs, std::abs(v));
        STRICT_CHECK(maxAbs > 0.05f, "Cooked pak audio produces non-zero PCM signal");
        src.Stop();
        AudioEngine::Shutdown();

        FileSystem::UnmountPackage();
        FileSystem::SetAssetDirectory(prevAsset);
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    const std::filesystem::path workDir = PathFromUtf8(KITE_TEST_WORKSPACE_DIR) / "StrictVFSAndAudio";
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);
    STRICT_CHECK(!ec, "Create StrictVFSAndAudio workspace");

    if (!TestStrictVFSAndBypasses(workDir)) return 1;
    if (!TestCookerRetiresLooseAudioDirectory(workDir)) return 1;

    std::cout << "[PASS] StrictVFSAndAudioTests\n";
    return 0;
}
