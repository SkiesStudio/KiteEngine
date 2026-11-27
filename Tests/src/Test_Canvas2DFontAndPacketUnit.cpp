#include <Axle/CanvasRenderPacket.hpp>
#include <Axle/Components.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/DecodedImage.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/FontRasterizer.hpp>
#include <Axle/Log.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/SceneUISystem.hpp>
#include <Axle/UI/Canvas2D.hpp>
#include <Axle/UI/UIFont.hpp>
#include <Axle/UI/UIInstance.hpp>
#include <Axle/UI/UIParser.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false;                                                                  \
        }                                                                                  \
    } while (0)

namespace {

    struct TempAssetSandbox {
        std::filesystem::path PreviousAssetDir;
        std::filesystem::path Root;

        TempAssetSandbox()
            : PreviousAssetDir(Axle::FileSystem::GetAssetDirectory()) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / ("axle_m18_c1_test_" + std::to_string(stamp));
            std::filesystem::create_directories(Root / "Fonts");
            std::filesystem::create_directories(Root / "Textures");
            Axle::FileSystem::SetAssetDirectory(Root);
        }

        ~TempAssetSandbox() {
            Axle::FileSystem::UnmountPackage();
            Axle::FileSystem::SetAssetDirectory(PreviousAssetDir);
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    std::filesystem::path LocateRepoRobotoFont() {
        std::filesystem::path probe = std::filesystem::current_path();
        for (int i = 0; i < 6; ++i) {
            const auto candidate = probe / "Engine" / "Resources" / "Fonts" / "Roboto-Medium.ttf";
            if (std::filesystem::exists(candidate)) {
                return candidate;
            }
            if (!probe.has_parent_path()) break;
            probe = probe.parent_path();
        }
        return {};
    }

    std::vector<uint8_t> ReadFileBytes(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in.is_open()) return {};
        const auto size = in.tellg();
        if (size <= 0) return {};
        std::vector<uint8_t> data(static_cast<size_t>(size));
        in.seekg(0, std::ios::beg);
        in.read(reinterpret_cast<char*>(data.data()), size);
        return data;
    }

    bool WriteFileBytes(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        if (!data.empty()) {
            out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        }
        return out.good();
    }

    // Minimal valid 2x2 uncompressed 32-bit TGA (Blue/White)
    std::vector<uint8_t> MakeTinyTGA() {
        std::vector<uint8_t> tga(18 + 2 * 2 * 4, 0);
        tga[2] = 2;
        tga[12] = 2;
        tga[14] = 2;
        tga[16] = 32;
        tga[17] = 0x28;
        for (size_t i = 0; i < 4; ++i) {
            tga[18 + i * 4 + 0] = 255;
            tga[18 + i * 4 + 1] = 200;
            tga[18 + i * 4 + 2] = 50;
            tga[18 + i * 4 + 3] = 255;
        }
        return tga;
    }

    bool TestUTF8Decoding() {
        const std::string sample = "A\xC3\xA9\xE2\x80\x94\xF0\x9F\x98\x80\xFF\xFE";
        size_t idx = 0;
        CHECK(Axle::DecodeNextUTF8(sample, idx) == 'A', "ASCII decode");
        CHECK(Axle::DecodeNextUTF8(sample, idx) == 0x00E9u, "2-byte UTF-8 U+00E9 decode");
        CHECK(Axle::DecodeNextUTF8(sample, idx) == 0x2014u, "3-byte UTF-8 U+2014 decode");
        CHECK(Axle::DecodeNextUTF8(sample, idx) == 0x1F600u, "4-byte UTF-8 U+1F600 decode");
        CHECK(Axle::DecodeNextUTF8(sample, idx) == 0xFFFDu, "malformed byte 1 -> U+FFFD");
        CHECK(Axle::DecodeNextUTF8(sample, idx) == 0xFFFDu, "malformed byte 2 -> U+FFFD");
        CHECK(idx == sample.size(), "UTF-8 cursor ends cleanly");
        return true;
    }

    bool TestTrueTypeAtlasAndDynamicUTF8() {
        auto data = Axle::GetDefaultTrueTypeFontData();
        CHECK(data != nullptr && data->Source.Image != nullptr && !data->Source.Image->Mips.empty(),
              "bundled embedded Roboto-Medium TrueType font rasterizes cross-platform");
        CHECK(data->Ascent > 0.5f && data->Ascent < data->LineHeight,
              "rasterized font computes physical Ascent < LineHeight");

        const auto& basePixels = data->Source.Image->Mips.front().Pixels;
        bool hasNonZeroAlpha = false;
        for (size_t i = 0; i + 3 < basePixels.size(); i += 4) {
            if (basePixels[i + 3] > 0) {
                hasNonZeroAlpha = true;
                CHECK(basePixels[i] == 255 && basePixels[i + 1] == 255 && basePixels[i + 2] == 255,
                      "TrueType atlas uses straight-alpha pure-white coverage pixels [255,255,255,A]");
            }
        }
        CHECK(hasNonZeroAlpha, "default TrueType atlas contains non-empty glyph coverage");

        auto font = std::make_shared<Axle::UIFont>();
        CHECK(font->GetGlyph('A') != nullptr && font->GetGlyph('?') != nullptr,
              "default UIFont pre-populates ASCII printable glyphs");

        const std::string utf8 = "Caf\xC3\xA9 \xE2\x80\x94 Ti\xE1\xBA\xBFng Vi\xE1\xBB\x87t \xCE\xA9 \xCE\x94";
        CHECK(font->GetGlyph(0x03A9u) == nullptr, "Greek Omega (U+03A9) is initially absent before dynamic expansion");
        CHECK(font->EnsureGlyphsForText(utf8), "dynamic glyph expansion handles multi-byte UTF-8 text");
        CHECK(font->EnsureGlyphsForText(utf8), "EnsureGlyphsForText stays idempotent and returns true when cached");
        CHECK(font->GetGlyph(0x00E9u) != nullptr, "glyph for 'é' (U+00E9) present in atlas");
        CHECK(font->GetGlyph(0x2014u) != nullptr, "glyph for em-dash '—' (U+2014) present in atlas");
        CHECK(font->GetGlyph(0x1EBFu) != nullptr, "glyph for 'ế' (U+1EBF) present in atlas");
        CHECK(font->GetGlyph(0x03A9u) != nullptr, "glyph for Greek 'Ω' (U+03A9) dynamically expanded into atlas");
        CHECK(font->GetGlyph(0x0394u) != nullptr, "glyph for Greek 'Δ' (U+0394) dynamically expanded into atlas");
        return true;
    }

    bool TestVFSAndPackageTTFAndAxleFontRoundTrip() {
        const auto robotoSrc = LocateRepoRobotoFont();
        CHECK(!robotoSrc.empty(), "Repository Engine/Resources/Fonts/Roboto-Medium.ttf located");
        const auto ttfBytes = ReadFileBytes(robotoSrc);
        CHECK(!ttfBytes.empty(), "Roboto-Medium.ttf bytes readable");

        TempAssetSandbox sandbox;
        Axle::UIFontCache::Clear();

        // 1. Loose VFS asset load
        CHECK(WriteFileBytes(sandbox.Root / "Fonts" / "LooseRoboto.ttf", ttfBytes),
              "write loose TTF into sandbox");
        Axle::UIFont looseFont;
        std::string err;
        CHECK(looseFont.LoadFromTTF("Fonts/LooseRoboto.ttf", &err), "load TTF from loose VFS path");
        CHECK(looseFont.GetGlyph('W') != nullptr && looseFont.GetGlyph('A') != nullptr,
              "loose VFS TTF contains ASCII metrics");

        // 2. .axlepak packaged VFS load (no loose copy at Fonts/PackedRoboto.ttf!)
        const auto packPath = sandbox.Root / "ui_test.axlepak";
        {
            Axle::PackageWriter writer;
            CHECK(writer.Begin(packPath), "begin UI test .axlepak");
            CHECK(writer.AddData("Fonts/PackedRoboto.ttf", ttfBytes.data(), ttfBytes.size()),
                  "pack TTF into .axlepak");
            CHECK(writer.Finish(), "finish UI test .axlepak");
        }
        CHECK(Axle::FileSystem::MountPackage(packPath), "mount UI test .axlepak");
        Axle::UIFont packedFont;
        CHECK(packedFont.LoadFromTTF("Fonts/PackedRoboto.ttf", &err), "load TTF directly from mounted .axlepak");
        CHECK(std::abs(packedFont.GetAscent() - looseFont.GetAscent()) <= 1e-5f &&
              std::abs(packedFont.GetLineHeight() - looseFont.GetLineHeight()) <= 1e-5f,
              "packaged .axlepak TTF matches loose TTF font metrics");

        // 3. MeasureText vs Canvas2D::DrawTextString quad parity
        const float fontSize = 32.0f;
        const std::string multiLine = "AX\nYg";
        const glm::vec2 measured = packedFont.MeasureText(multiLine, fontSize);
        CHECK(measured.x > 10.0f && measured.y > fontSize * 1.5f, "MeasureText computes positive multi-line bounds");

        Axle::Canvas2D canvas;
        canvas.Init();
        canvas.BeginCanvas({ 512.0f, 512.0f }, 1.0f);
        const Axle::UIRect box{ 20.0f, 30.0f, measured.x, measured.y };
        canvas.DrawTextString(multiLine, std::make_shared<Axle::UIFont>(packedFont), box, fontSize, { 1, 1, 1, 1 });
        canvas.EndCanvas();

        const auto packet = canvas.BuildPacket(false, {});
        CHECK(packet != nullptr && packet->Vertices.size() == 16 && canvas.GetStats().QuadCount == 4,
              "DrawTextString emits 4 glyph quads for 4 visible characters");

        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (const auto& v : packet->Vertices) {
            minX = std::min(minX, v.ScreenPos.x);
            minY = std::min(minY, v.ScreenPos.y);
            maxX = std::max(maxX, v.ScreenPos.x);
            maxY = std::max(maxY, v.ScreenPos.y);
        }
        CHECK(minX >= box.X - 2.0f && maxX <= box.X + measured.x + 2.0f &&
              minY >= box.Y - 2.0f && maxY <= box.Y + measured.y + 4.0f,
              "emitted glyph quads fit consistently inside MeasureText box via Ascent baseline");

        // 4. Lossless .axlefont save/load round-trip
        const auto fontAssetPath = sandbox.Root / "Fonts" / "SavedFont.axlefont";
        CHECK(packedFont.SaveToAxleFont(Axle::PathToUtf8(fontAssetPath)), "save .axlefont metadata");
        Axle::UIFont reloadedFont;
        CHECK(reloadedFont.LoadFromAxleFont(Axle::PathToUtf8(fontAssetPath)), "reload .axlefont metadata");
        CHECK(std::abs(reloadedFont.GetAscent() - packedFont.GetAscent()) <= 1e-4f &&
              reloadedFont.GetGlyph('A') != nullptr &&
              std::abs(reloadedFont.GetGlyph('A')->PlaneBounds.w - packedFont.GetGlyph('A')->PlaneBounds.w) <= 1e-4f &&
              std::abs(reloadedFont.GetGlyph('A')->AtlasBounds.z - packedFont.GetGlyph('A')->AtlasBounds.z) <= 1e-4f,
              "reloaded .axlefont preserves Ascent, PlaneBounds, and AtlasBounds losslessly");

        canvas.Shutdown();
        return true;
    }

    bool TestPacketBuilderCoalescingAndCulling() {
        Axle::Canvas2D canvas;
        canvas.Init();
        canvas.BeginCanvas({ 400.0f, 300.0f }, 1.0f);

        // Batch 1: 4 SDF rects (tex = 0, full viewport clip)
        for (int i = 0; i < 4; ++i) {
            canvas.DrawRect({ float(10 + i * 25), 10.0f, 20.0f, 20.0f }, Axle::UIStyle{});
        }

        // Prepare two distinct textures
        auto imgA = std::make_shared<Axle::DecodedImage>();
        imgA->Mips.push_back({ 1, 1, { 255, 0, 0, 255 } });
        Axle::ImageSourceData srcA{ "texA", {}, "texA", 1, imgA, false };
        const uint32_t texA = canvas.RegisterImage(srcA);

        auto imgB = std::make_shared<Axle::DecodedImage>();
        imgB->Mips.push_back({ 1, 1, { 0, 255, 0, 255 } });
        Axle::ImageSourceData srcB{ "texB", {}, "texB", 1, imgB, false };
        const uint32_t texB = canvas.RegisterImage(srcB);

        // Batch 2: 3 consecutive sprites sharing texA + same unclipped scissor
        for (int i = 0; i < 3; ++i) {
            canvas.DrawSprite({ float(10 + i * 30), 60.0f, 24.0f, 24.0f }, texA);
        }

        // Batch 3: 2 consecutive sprites sharing texB + narrower clip rect
        canvas.PushClipRect({ 20.0f, 120.0f, 180.0f, 60.0f });
        canvas.DrawSprite({ 20.0f, 120.0f, 32.0f, 32.0f }, texB);
        canvas.DrawSprite({ 70.0f, 120.0f, 32.0f, 32.0f }, texB);
        canvas.PopClipRect();

        // Out-of-viewport clip should produce zero emitted quads / zero batches
        canvas.PushClipRect({ 500.0f, 500.0f, 50.0f, 50.0f });
        canvas.DrawRect({ 500.0f, 500.0f, 50.0f, 50.0f }, Axle::UIStyle{});
        canvas.PopClipRect();

        canvas.EndCanvas();
        CHECK(canvas.GetStats().QuadCount == 9, "9 visible quads emitted and 1 out-of-bounds quad culled");
        CHECK(canvas.GetStats().BatchCount == 3, "run-length packet builder merges 9 quads into 3 contiguous batches");

        // Also test UICanvasPacketBuilder::BuildBatches directly for zero-area scissor culling
        std::vector<Axle::CanvasVertex> rawVerts(8);
        std::vector<uint32_t> rawIdx = { 0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4 };
        for (int q = 0; q < 2; ++q) {
            for (int v = 0; v < 4; ++v) rawVerts[q * 4 + v].TextureIndex = 7;
        }
        std::vector<glm::vec4> rawClips = {
            { 600.0f, 600.0f, 40.0f, 40.0f }, // clamped to empty on 400x300
            { 10.0f, 10.0f, 80.0f, 40.0f }
        };
        const auto directBatches = Axle::UICanvasPacketBuilder::BuildBatches(rawVerts, rawIdx, rawClips, { 400.0f, 300.0f });
        CHECK(directBatches.size() == 1 && directBatches[0].IndexStart == 6 && directBatches[0].IndexCount == 6,
              "UICanvasPacketBuilder culls out-of-extent scissor batches cleanly");

        canvas.Shutdown();
        return true;
    }

    bool TestPerNodeFontAndResourceDiagnostics() {
        const auto robotoSrc = LocateRepoRobotoFont();
        CHECK(!robotoSrc.empty(), "Repository Roboto-Medium.ttf located");
        const auto ttfBytes = ReadFileBytes(robotoSrc);
        const auto tgaBytes = MakeTinyTGA();

        TempAssetSandbox sandbox;
        Axle::UIFontCache::Clear();
        CHECK(WriteFileBytes(sandbox.Root / "Fonts" / "Custom.ttf", ttfBytes), "write custom TTF");
        CHECK(WriteFileBytes(sandbox.Root / "Textures" / "Ok.tga", tgaBytes), "write ok TGA");

        // 1. Valid custom font + valid TGA + optional missing font + optional missing image -> passes strict check with warnings
        {
            const std::string dsl = R"(
                Canvas {
                    id: "Root"
                    Text {
                        id: "ValidCustomText"
                        text: "Telemetry OK"
                        font: "Fonts/Custom.ttf"
                        fontSize: 28
                        autoSize: true
                    }
                    Text {
                        id: "OptMissingText"
                        text: "Fallback Title"
                        font: "Fonts/DoesNotExist.ttf"
                        optional: true
                        fontSize: 20
                    }
                    Image {
                        id: "ValidImg"
                        texture: "Textures/Ok.tga"
                    }
                    Image {
                        id: "OptMissingImg"
                        texture: "Textures/MissingOpt.png"
                        optional: true
                    }
                }
            )";

            Axle::UIDocumentDef def;
            Axle::UIValidationDiagnostic diag;
            CHECK(Axle::UIParser::ParseDefinition(dsl, def, &diag), "parse valid+optional HUD DSL: " + diag.Format());

            Axle::UICanvasComponent comp;
            comp.Definition = std::make_shared<const Axle::UIDocumentDef>(def);
            CHECK(Axle::SceneUISystem::EnsureCanvasLoaded(comp, false), "EnsureCanvasLoaded succeeds");
            CHECK(comp.Instance != nullptr, "UIInstance instantiated");

            const auto* validTextNode = comp.Instance->FindNodeByID("ValidCustomText");
            CHECK(validTextNode != nullptr && validTextNode->ResolvedFont != nullptr,
                  "Text node resolves per-node FontPath from VFS");

            comp.Instance->UpdateLayout({ 1280.0f, 720.0f }, true);
            const glm::vec2 expectedSize = validTextNode->ResolvedFont->MeasureText("Telemetry OK", 28.0f);
            CHECK(std::abs(validTextNode->ComputedRect.Width - expectedSize.x) < 1.0f,
                  "AutoSize Text node uses ResolvedFont metrics for layout");

            std::vector<Axle::UIValidationDiagnostic> diags;
            CHECK(Axle::SceneUISystem::ValidateCanvasResources(comp, &diags),
                  "ValidateCanvasResources passes when only optional resources are missing");
            CHECK(!comp.Instance->HasMissingRequiredResources() && diags.size() == 2 &&
                  diags[0].IsWarning && diags[1].IsWarning,
                  "optional missing font and image emit warnings without hard failure");
        }

        // 2. Required missing font + required missing image -> explicit hard failure diagnostics
        {
            const std::string dslFail = R"(
                Canvas {
                    id: "Root"
                    Text {
                        id: "ReqMissingFont"
                        text: "Broken"
                        font: "Fonts/MissingRequired.ttf"
                    }
                    Image {
                        id: "ReqMissingImg"
                        texture: "Textures/MissingRequired.png"
                    }
                }
            )";

            Axle::UIDocumentDef def;
            Axle::UIValidationDiagnostic diag;
            CHECK(Axle::UIParser::ParseDefinition(dslFail, def, &diag), "parse required-missing DSL: " + diag.Format());

            Axle::UICanvasComponent comp;
            comp.Definition = std::make_shared<const Axle::UIDocumentDef>(def);
            CHECK(Axle::SceneUISystem::EnsureCanvasLoaded(comp, false), "EnsureCanvasLoaded hydrates safely");

            std::vector<Axle::UIValidationDiagnostic> diags;
            CHECK(!Axle::SceneUISystem::ValidateCanvasResources(comp, &diags),
                  "ValidateCanvasResources fails when required UI font or image is missing");
            CHECK(comp.Instance->HasMissingRequiredResources() && diags.size() == 2 &&
                  !diags[0].IsWarning && !diags[1].IsWarning,
                  "required missing font and image produce non-warning error diagnostics");
        }

        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();

    struct NamedTest {
        const char* Name;
        bool (*Fn)();
    };

    const NamedTest tests[] = {
        { "UTF8Decoding", TestUTF8Decoding },
        { "TrueTypeAtlasAndDynamicUTF8", TestTrueTypeAtlasAndDynamicUTF8 },
        { "VFSAndPackageTTFAndAxleFontRoundTrip", TestVFSAndPackageTTFAndAxleFontRoundTrip },
        { "PacketBuilderCoalescingAndCulling", TestPacketBuilderCoalescingAndCulling },
        { "PerNodeFontAndResourceDiagnostics", TestPerNodeFontAndResourceDiagnostics },
    };

    int passed = 0;
    const int total = static_cast<int>(sizeof(tests) / sizeof(tests[0]));
    for (const auto& t : tests) {
        if (!t.Fn()) {
            std::cerr << "[Test_Canvas2DFontAndPacketUnit] FAILED: " << t.Name << "\n";
            return 1;
        }
        std::cout << "[PASS] " << t.Name << "\n";
        ++passed;
    }

    std::cout << "[Test_Canvas2DFontAndPacketUnit] ALL " << passed << "/" << total << " PASSED\n";
    return 0;
}
