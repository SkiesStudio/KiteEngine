#include <Kite/EditorIconAtlas.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#ifndef KITE_SOURCE_DIR
#define KITE_SOURCE_DIR "."
#endif

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    bool VerifyAtlas(const Kite::EditorIconCpuAtlas& atlas, float expectedDpi) {
        bool ok = true;
        ok &= Check(atlas.Width > 0 && atlas.Height > 0, "Atlas dimensions must be non-zero");
        ok &= Check(std::abs(atlas.DpiScale - expectedDpi) < 1e-3f, "Atlas DPI scale must match requested DPI");
        ok &= Check(atlas.Pixels.size() == static_cast<size_t>(atlas.Width) * atlas.Height * 4u,
                    "Atlas pixel buffer size must match RGBA8 layout");

        constexpr size_t kCount = static_cast<size_t>(Kite::EditorIconId::Count);
        ok &= Check(kCount == 61u, "Expected 61 canonical core EditorIconId entries");

        for (size_t b = 0; b < atlas.Buckets.size(); ++b) {
            ok &= Check(atlas.Buckets[b].size() == kCount, "Every bucket must contain all icons");
            const uint32_t expectedPx = std::max(8u, static_cast<uint32_t>(std::lround(
                static_cast<float>(Kite::EditorIconCpuAtlas::kLogicalBuckets[b]) * expectedDpi)));

            for (size_t i = 0; i < kCount; ++i) {
                const auto& g = atlas.Buckets[b][i];
                if (!Check(g.Valid, Kite::GetEditorIconFilename(static_cast<Kite::EditorIconId>(i)))) {
                    return false;
                }
                ok &= Check(g.PixelSize == expectedPx, "Glyph pixel size must match rounded logical * DPI");

                const uint32_t x0 = static_cast<uint32_t>(std::lround(g.UV0.x * static_cast<float>(atlas.Width)));
                const uint32_t y0 = static_cast<uint32_t>(std::lround(g.UV0.y * static_cast<float>(atlas.Height)));
                const uint32_t x1 = static_cast<uint32_t>(std::lround(g.UV1.x * static_cast<float>(atlas.Width)));
                const uint32_t y1 = static_cast<uint32_t>(std::lround(g.UV1.y * static_cast<float>(atlas.Height)));

                uint32_t nonZeroAlpha = 0;
                std::unordered_set<uint8_t> distinctAlphas;
                for (uint32_t y = y0; y < y1; ++y) {
                    for (uint32_t x = x0; x < x1; ++x) {
                        const size_t off = (static_cast<size_t>(y) * atlas.Width + x) * 4u;
                        ok &= Check(atlas.Pixels[off + 0u] == 255u &&
                                    atlas.Pixels[off + 1u] == 255u &&
                                    atlas.Pixels[off + 2u] == 255u,
                                    "White-mask pixels must keep RGB=255 for clean bilinear tinting");
                        const uint8_t a = atlas.Pixels[off + 3u];
                        if (a > 0u) {
                            ++nonZeroAlpha;
                            distinctAlphas.insert(a);
                        }
                    }
                }
                ok &= Check(nonZeroAlpha > 0u, Kite::GetEditorIconFilename(static_cast<Kite::EditorIconId>(i)));

                // Verify mesh.svg preserves multiple fill-opacity levels (.88/.44/.34) in the 24px bucket.
                if (b == 3u && i == static_cast<size_t>(Kite::EditorIconId::Mesh)) {
                    ok &= Check(distinctAlphas.size() >= 3u,
                                "mesh.svg must preserve multiple alpha levels from fill-opacity shading");
                }
            }
        }
        return ok;
    }

} // namespace

int main() {
    const std::filesystem::path sourceRoot(KITE_SOURCE_DIR);
    const std::filesystem::path iconsRoot = sourceRoot / "Editor" / "Resources" / "Icons";
    const std::filesystem::path svgDir = iconsRoot / "svg";

    bool ok = true;
    ok &= Check(std::filesystem::exists(svgDir) && std::filesystem::is_directory(svgDir),
                "Editor/Resources/Icons/svg directory must exist");

    // Verify zero legacy PNG icons remain under Editor/Resources/Icons
    size_t pngCount = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(iconsRoot, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".png") {
            ++pngCount;
        }
    }
    ok &= Check(pngCount == 0u, "Zero legacy .png icons may remain under Editor/Resources/Icons");

    for (const char* removedName : { "terrain.svg", "foliage.svg", "spline.svg", "vehicle.svg" }) {
        ok &= Check(!std::filesystem::exists(svgDir / removedName),
                    "Plugin SVG must not remain under Editor/Resources/Icons/svg");
    }

    for (float dpi : { 1.0f, 1.25f, 1.5f, 2.0f }) {
        Kite::EditorIconCpuAtlas atlas;
        ok &= Check(Kite::EditorIconAtlas::BuildCpuAtlas(dpi, svgDir, atlas),
                    "BuildCpuAtlas must succeed for all 61 core SVGs across DPI scales");
        ok &= VerifyAtlas(atlas, dpi);
    }

    ok &= Check(Kite::ResolveComponentEditorIcon("DirectionalLightComponent") == Kite::EditorIconId::DirectionalLight,
                "ResolveComponentEditorIcon DirectionalLight");
    ok &= Check(Kite::ResolveComponentEditorIcon("PointLightComponent") == Kite::EditorIconId::PointLight,
                "ResolveComponentEditorIcon PointLight");
    ok &= Check(Kite::ResolveComponentEditorIcon("RigidBody3D") == Kite::EditorIconId::RigidBody,
                "ResolveComponentEditorIcon RigidBody3D");
    ok &= Check(Kite::ResolveComponentEditorIcon("HingeJoint3D") == Kite::EditorIconId::Joint,
                "ResolveComponentEditorIcon HingeJoint3D");
    ok &= Check(Kite::ResolveComponentEditorIcon("UnknownComponent") == Kite::EditorIconId::Entity,
                "ResolveComponentEditorIcon fallback Entity");
    ok &= Check(Kite::ResolveEditorIconByName("select") == Kite::EditorIconId::Select &&
                Kite::ResolveEditorIconByName("globe") == Kite::EditorIconId::Globe &&
                Kite::ResolveEditorIconByName("terrain") == Kite::EditorIconId::Plugins &&
                Kite::ResolveEditorIconByName("Foliage") == Kite::EditorIconId::Plugins &&
                Kite::ResolveEditorIconByName("SPLINE") == Kite::EditorIconId::Plugins &&
                Kite::ResolveEditorIconByName("vehicle") == Kite::EditorIconId::Plugins &&
                Kite::ResolveEditorIconByName("unknown_plugin_icon") == Kite::EditorIconId::Plugins,
                "ResolveEditorIconByName must map core icons and fall back to Plugins for plugin/unknown icons");

    const std::filesystem::path kPluginSvgPaths[] = {
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "terrain.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "raise.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "smooth.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "flatten.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "ramp.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "paint.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "holes.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "noise.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "stamp.svg",
        sourceRoot / "Plugins" / "Terrain" / "Resources" / "Icons" / "layers.svg",
        sourceRoot / "Plugins" / "Foliage" / "Resources" / "Icons" / "foliage.svg",
        sourceRoot / "Plugins" / "Spline" / "Resources" / "Icons" / "spline.svg",
        sourceRoot / "Plugins" / "Vehicle" / "Resources" / "Icons" / "vehicle.svg",
    };

    for (const auto& svgPath : kPluginSvgPaths) {
        std::ifstream in(svgPath, std::ios::binary);
        ok &= Check(static_cast<bool>(in), svgPath.generic_string().c_str());
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string svgText = ss.str();
        std::vector<uint8_t> pixels;
        ok &= Check(Kite::EditorIconAtlas::RasterizeSingleSvgCpu(svgText, 48u, pixels) &&
                        pixels.size() == 48u * 48u * 4u,
                    "RasterizeSingleSvgCpu must rasterize plugin SVG to 48x48 RGBA8");
        uint32_t nonZeroAlpha = 0;
        for (size_t p = 0; p < pixels.size(); p += 4u) {
            ok &= Check(pixels[p + 0u] == 255u && pixels[p + 1u] == 255u && pixels[p + 2u] == 255u,
                        "Dynamic plugin white-mask pixels must keep RGB=255");
            if (pixels[p + 3u] > 0u) ++nonZeroAlpha;
        }
        ok &= Check(nonZeroAlpha > 0u, svgPath.filename().generic_string().c_str());
    }

    auto& atlas = Kite::EditorIconAtlas::Get();
    ok &= Check(!atlas.RegisterDynamicIconSvg("kite.test/bad", "not-an-svg"),
                "RegisterDynamicIconSvg must reject invalid SVG content");
    ok &= Check(atlas.RegisterDynamicIconSvg("kite.test/ok", "<svg viewBox=\"0 0 24 24\"><rect x=\"2\" y=\"2\" width=\"20\" height=\"20\"/></svg>"),
                "RegisterDynamicIconSvg must accept valid SVG");
    ok &= Check(atlas.HasDynamicIcon("kite.test/ok"), "HasDynamicIcon must find registered dynamic icon");
    atlas.UnregisterDynamicIcon("kite.test/ok");
    ok &= Check(!atlas.HasDynamicIcon("kite.test/ok"), "UnregisterDynamicIcon must remove dynamic icon");
    atlas.ClearDynamicIcons();

    if (!ok) {
        return 1;
    }
    std::cout << "KiteM40EditorIconRasterTests: PASS (61 core + 13 plugin SVGs rasterized)\n";
    return 0;
}
