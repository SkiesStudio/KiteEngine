#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4244 4267 4996)
#endif
#define NANOSVG_IMPLEMENTATION
#include <nanosvg.h>
#define NANOSVGRAST_IMPLEMENTATION
#include <nanosvgrast.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>
#include <vector>

namespace Kite {

    namespace {
        struct IconMeta {
            EditorIconId Id;
            const char* Filename;
            ImVec4 SemanticColor;
        };

        // Neutral, Warm Gold (Lights/Anim/VFX), Sage Mint (Colliders/Material/Decal), Soft Lavender (Triggers/Joints/Audio/UI)
        constexpr ImVec4 kNeutralCol  = ImVec4(0.824f, 0.824f, 0.824f, 1.0f); // #D2D2D2
        constexpr ImVec4 kGoldCol     = ImVec4(0.890f, 0.725f, 0.467f, 1.0f); // #E3B977
        constexpr ImVec4 kSageCol     = ImVec4(0.494f, 0.800f, 0.671f, 1.0f); // #7ECCAB
        constexpr ImVec4 kLavenderCol = ImVec4(0.725f, 0.651f, 0.918f, 1.0f); // #B9A6EA

        constexpr IconMeta kIconTable[] = {
            { EditorIconId::Select,           "select.svg",           kNeutralCol },
            { EditorIconId::Move,             "move.svg",             kNeutralCol },
            { EditorIconId::Rotate,           "rotate.svg",           kNeutralCol },
            { EditorIconId::Scale,            "scale.svg",            kNeutralCol },
            { EditorIconId::Transform,        "transform.svg",        kNeutralCol },
            { EditorIconId::Space,            "space.svg",            kNeutralCol },
            { EditorIconId::Layout,           "layout.svg",           kNeutralCol },

            { EditorIconId::SkyLight,         "sky-light.svg",        kGoldCol },
            { EditorIconId::PointLight,       "point-light.svg",      kGoldCol },
            { EditorIconId::SpotLight,        "spot-light.svg",       kGoldCol },
            { EditorIconId::Controller,       "controller.svg",       kNeutralCol },
            { EditorIconId::Script,           "script.svg",           kNeutralCol },
            { EditorIconId::Camera,           "camera.svg",           kNeutralCol },
            { EditorIconId::Mesh,             "mesh.svg",             kNeutralCol },
            { EditorIconId::BoxCollider,      "box-collider.svg",     kSageCol },
            { EditorIconId::SphereCollider,   "sphere-collider.svg",  kSageCol },
            { EditorIconId::Trigger,          "trigger.svg",          kLavenderCol },
            { EditorIconId::Joint,            "joint.svg",            kLavenderCol },
            { EditorIconId::Entity,           "entity.svg",           kNeutralCol },
            { EditorIconId::Visible,          "visible.svg",          kNeutralCol },
            { EditorIconId::Hidden,           "hidden.svg",           kNeutralCol },

            { EditorIconId::Play,             "play.svg",             kNeutralCol },
            { EditorIconId::Pause,            "pause.svg",            kNeutralCol },
            { EditorIconId::Stop,             "stop.svg",             kNeutralCol },
            { EditorIconId::StepForward,      "step-forward.svg",     kNeutralCol },

            { EditorIconId::RectTool,         "rect-tool.svg",        kNeutralCol },
            { EditorIconId::Snap,             "snap.svg",             kNeutralCol },
            { EditorIconId::Grid,             "grid.svg",             kNeutralCol },
            { EditorIconId::Globe,            "globe.svg",            kNeutralCol },
            { EditorIconId::ResetView,        "reset-view.svg",       kNeutralCol },
            { EditorIconId::Sparkles,         "sparkles.svg",         kNeutralCol },

            { EditorIconId::DirectionalLight, "directional-light.svg",kGoldCol },
            { EditorIconId::AreaLight,        "area-light.svg",       kGoldCol },
            { EditorIconId::Audio,            "audio.svg",            kLavenderCol },
            { EditorIconId::VFX,              "vfx.svg",              kGoldCol },
            { EditorIconId::Decal,            "decal.svg",            kSageCol },
            { EditorIconId::Material,         "material.svg",         kSageCol },
            { EditorIconId::Animation,        "animation.svg",        kGoldCol },
            { EditorIconId::UICanvas,         "ui-canvas.svg",        kLavenderCol },
            { EditorIconId::Prefab,           "prefab.svg",           kNeutralCol },
            { EditorIconId::ReflectionProbe,  "reflection-probe.svg", kNeutralCol },
            { EditorIconId::RigidBody,        "rigidbody.svg",        kSageCol },

            { EditorIconId::MeshSphere,       "mesh-sphere.svg",      kNeutralCol },
            { EditorIconId::MeshCube,         "mesh-cube.svg",        kNeutralCol },
            { EditorIconId::MeshPlane,        "mesh-plane.svg",       kNeutralCol },
            { EditorIconId::LightKey,         "light-key.svg",        kGoldCol },
            { EditorIconId::LightFill,        "light-fill.svg",       kGoldCol },

            { EditorIconId::Save,             "save.svg",             kNeutralCol },
            { EditorIconId::Plus,             "plus.svg",             kNeutralCol },
            { EditorIconId::Compile,          "compile.svg",          kNeutralCol },
            { EditorIconId::Search,           "search.svg",           kNeutralCol },
            { EditorIconId::Folder,           "folder.svg",           kNeutralCol },
            { EditorIconId::FolderOpen,       "folder-open.svg",      kNeutralCol },
            { EditorIconId::Settings,         "settings.svg",         kNeutralCol },
            { EditorIconId::Plugins,          "plugins.svg",          kNeutralCol },
            { EditorIconId::Info,             "info.svg",             kNeutralCol },
            { EditorIconId::Warning,          "warning.svg",          kGoldCol },
            { EditorIconId::Error,            "error.svg",            kNeutralCol },
            { EditorIconId::Undo,             "undo.svg",             kNeutralCol },
            { EditorIconId::Lock,             "lock.svg",             kNeutralCol },
            { EditorIconId::Unlock,           "unlock.svg",           kNeutralCol },
        };

        static_assert(sizeof(kIconTable) / sizeof(kIconTable[0]) == static_cast<size_t>(EditorIconId::Count),
                      "EditorIconAtlas kIconTable must match EditorIconId::Count");

        bool ReadTextFile(const std::filesystem::path& path, std::string& outText) {
            std::ifstream file(path, std::ios::in | std::ios::binary);
            if (!file) return false;
            file.seekg(0, std::ios::end);
            const auto size = file.tellg();
            if (size <= 0) return false;
            outText.resize(static_cast<size_t>(size));
            file.seekg(0, std::ios::beg);
            file.read(outText.data(), size);
            return true;
        }

        // Normalize currentColor -> #FFFFFF in memory so nanosvg rasterizes a tintable white mask
        // while preserving fill-opacity / stroke-opacity shading (e.g., mesh.svg 3-face cube).
        std::string NormalizeSvgForWhiteMask(std::string svgText) {
            const std::string needle = "currentColor";
            const std::string replacement = "#FFFFFF";
            size_t pos = 0;
            while ((pos = svgText.find(needle, pos)) != std::string::npos) {
                svgText.replace(pos, needle.size(), replacement);
                pos += replacement.size();
            }
            return svgText;
        }

        size_t SelectBucketIndex(float logicalSize) {
            const auto& buckets = EditorIconCpuAtlas::kLogicalBuckets;
            for (size_t i = 0; i < buckets.size(); ++i) {
                if (logicalSize <= static_cast<float>(buckets[i]) + 0.5f) {
                    return i;
                }
            }
            return buckets.size() - 1;
        }
    } // namespace

    const char* GetEditorIconFilename(EditorIconId id) {
        const size_t idx = static_cast<size_t>(id);
        if (idx >= static_cast<size_t>(EditorIconId::Count)) return "";
        return kIconTable[idx].Filename;
    }

    ImVec4 GetEditorIconSemanticColor(EditorIconId id) {
        const size_t idx = static_cast<size_t>(id);
        if (idx >= static_cast<size_t>(EditorIconId::Count)) return kNeutralCol;
        return kIconTable[idx].SemanticColor;
    }

    EditorIconId ResolveComponentEditorIcon(std::string_view componentName) {
        std::string lower(componentName);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        auto has = [&](const char* needle) { return lower.find(needle) != std::string::npos; };

        if (has("directional")) return EditorIconId::DirectionalLight;
        if (has("point") && has("light")) return EditorIconId::PointLight;
        if (has("spot")) return EditorIconId::SpotLight;
        if ((has("rect") || has("area")) && has("light")) return EditorIconId::AreaLight;
        if (has("sky") || has("fog") || has("ddgi")) return EditorIconId::SkyLight;
        if (has("camera")) return EditorIconId::Camera;
        if (has("skeletal") || has("animator") || has("animation")) return EditorIconId::Animation;
        if (has("mesh")) return EditorIconId::Mesh;
        if (has("transform") && !has("recttransform")) return EditorIconId::Transform;
        if (has("recttransform")) return EditorIconId::RectTool;
        if (has("material")) return EditorIconId::Material;
        if (has("rigidbody")) return EditorIconId::RigidBody;
        if (has("trigger")) return EditorIconId::Trigger;
        if (has("sphere") && (has("collider") || has("shape") || has("collision"))) return EditorIconId::SphereCollider;
        if (has("collider") || has("collision") || has("compound")) return EditorIconId::BoxCollider;
        if (has("joint") || has("ragdoll") || has("constraint")) return EditorIconId::Joint;
        if (has("script")) return EditorIconId::Script;
        if (has("audio")) return EditorIconId::Audio;
        if (has("vfx") || has("particle")) return EditorIconId::VFX;
        if (has("decal")) return EditorIconId::Decal;
        if (has("canvas") || has("uicanvas")) return EditorIconId::UICanvas;
        if (has("probe") || has("reflection") || has("planar")) return EditorIconId::ReflectionProbe;
        if (has("prefab")) return EditorIconId::Prefab;
        if (has("controller") || has("character")) return EditorIconId::Controller;
        return EditorIconId::Entity;
    }

    EditorIconId ResolveEditorIconByName(std::string_view iconName) {
        std::string lower(iconName);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (lower == "select")    return EditorIconId::Select;
        if (lower == "move")      return EditorIconId::Move;
        if (lower == "rotate")    return EditorIconId::Rotate;
        if (lower == "scale")     return EditorIconId::Scale;
        if (lower == "settings")  return EditorIconId::Settings;
        if (lower == "sparkles")  return EditorIconId::Sparkles;
        if (lower == "vfx")       return EditorIconId::VFX;
        if (lower == "decal")     return EditorIconId::Decal;
        if (lower == "camera")    return EditorIconId::Camera;
        if (lower == "mesh")      return EditorIconId::Mesh;
        if (lower == "entity")    return EditorIconId::Entity;
        if (lower == "script")    return EditorIconId::Script;
        if (lower == "audio")     return EditorIconId::Audio;
        if (lower == "animation") return EditorIconId::Animation;
        if (lower == "prefab")    return EditorIconId::Prefab;
        if (lower == "material")  return EditorIconId::Material;
        if (lower == "globe")     return EditorIconId::Globe;
        if (lower == "grid")      return EditorIconId::Grid;
        if (lower == "plugins")   return EditorIconId::Plugins;
        return EditorIconId::Plugins;
    }

    EditorIconAtlas& EditorIconAtlas::Get() {
        static EditorIconAtlas s_Instance;
        return s_Instance;
    }

    std::filesystem::path EditorIconAtlas::ResolveSvgDirectory() {
        std::error_code ec;
#ifdef _WIN32
        wchar_t executable[32768]{};
        const auto length = GetModuleFileNameW(nullptr, executable, 32768);
        if (length > 0 && length < 32768) {
            const auto exeCandidate = std::filesystem::path(executable).parent_path() / "Resources" / "Icons" / "svg";
            if (std::filesystem::exists(exeCandidate, ec) && std::filesystem::is_directory(exeCandidate, ec)) {
                return exeCandidate;
            }
        }
#endif
        if (auto resolved = FileSystem::ResolveAssetPath(std::filesystem::path("Icons") / "svg");
            !resolved.empty() && std::filesystem::exists(resolved, ec) && std::filesystem::is_directory(resolved, ec)) {
            return resolved;
        }

        std::filesystem::path probe = std::filesystem::current_path(ec);
        for (int depth = 0; depth < 6 && !probe.empty(); ++depth) {
            const auto direct = probe / "Resources" / "Icons" / "svg";
            if (std::filesystem::exists(direct, ec) && std::filesystem::is_directory(direct, ec)) return direct;
            const auto editorRes = probe / "Editor" / "Resources" / "Icons" / "svg";
            if (std::filesystem::exists(editorRes, ec) && std::filesystem::is_directory(editorRes, ec)) return editorRes;
            probe = probe.parent_path();
        }
        return {};
    }

    bool EditorIconAtlas::BuildCpuAtlas(float dpiScale,
                                        const std::filesystem::path& svgDirectory,
                                        EditorIconCpuAtlas& outAtlas) {
        outAtlas = {};
        const float clampedScale = std::clamp(dpiScale, 0.5f, 4.0f);
        outAtlas.DpiScale = clampedScale;

        std::error_code ec;
        if (svgDirectory.empty() || !std::filesystem::exists(svgDirectory, ec)) {
            return false;
        }

        constexpr size_t kIconCount = static_cast<size_t>(EditorIconId::Count);
        constexpr size_t kBucketCount = EditorIconCpuAtlas::kLogicalBuckets.size();
        constexpr uint32_t kPadding = 1u;
        constexpr uint32_t kAtlasWidth = 1024u;

        // Parse each SVG once, then rasterize across all logical size buckets.
        std::vector<NSVGimage*> parsedIcons(kIconCount, nullptr);
        bool allLoaded = true;
        for (size_t i = 0; i < kIconCount; ++i) {
            std::string rawSvg;
            if (!ReadTextFile(svgDirectory / kIconTable[i].Filename, rawSvg)) {
                allLoaded = false;
                continue;
            }
            std::string normalized = NormalizeSvgForWhiteMask(std::move(rawSvg));
            parsedIcons[i] = nsvgParse(normalized.data(), "px", 96.0f);
            if (!parsedIcons[i] || parsedIcons[i]->width <= 0.0f || parsedIcons[i]->height <= 0.0f) {
                allLoaded = false;
            }
        }

        NSVGrasterizer* rast = nsvgCreateRasterizer();
        if (!rast) {
            for (NSVGimage* img : parsedIcons) {
                if (img) nsvgDelete(img);
            }
            return false;
        }

        struct PendingCell {
            size_t BucketIdx = 0;
            size_t IconIdx = 0;
            uint32_t X = 0;
            uint32_t Y = 0;
            uint32_t PixelSize = 0;
        };

        std::vector<PendingCell> placements;
        placements.reserve(kBucketCount * kIconCount);

        uint32_t cursorX = kPadding;
        uint32_t cursorY = kPadding;
        uint32_t rowHeight = 0;

        for (size_t b = 0; b < kBucketCount; ++b) {
            outAtlas.Buckets[b].resize(kIconCount);
            const uint32_t px = std::max(8u, static_cast<uint32_t>(std::lround(
                static_cast<float>(EditorIconCpuAtlas::kLogicalBuckets[b]) * clampedScale)));
            const uint32_t cellStride = px + kPadding * 2u;

            for (size_t i = 0; i < kIconCount; ++i) {
                if (!parsedIcons[i]) continue;
                if (cursorX + cellStride > kAtlasWidth) {
                    cursorX = kPadding;
                    cursorY += rowHeight + kPadding;
                    rowHeight = 0;
                }
                placements.push_back({ b, i, cursorX, cursorY, px });
                cursorX += cellStride;
                rowHeight = (std::max)(rowHeight, px);
            }
        }

        const uint32_t rawHeight = cursorY + rowHeight + kPadding * 2u;
        const uint32_t atlasHeight = ((rawHeight + 15u) / 16u) * 16u;

        outAtlas.Width = kAtlasWidth;
        outAtlas.Height = (std::max)(16u, atlasHeight);
        outAtlas.Pixels.resize(static_cast<size_t>(outAtlas.Width) * outAtlas.Height * 4u, 0u);

        // Initialize every pixel RGB=255, A=0 so bilinear texture filtering never introduces dark edge halos.
        for (size_t p = 0; p < outAtlas.Pixels.size(); p += 4u) {
            outAtlas.Pixels[p + 0u] = 255u;
            outAtlas.Pixels[p + 1u] = 255u;
            outAtlas.Pixels[p + 2u] = 255u;
            outAtlas.Pixels[p + 3u] = 0u;
        }

        std::vector<uint8_t> scratch;
        for (const PendingCell& cell : placements) {
            NSVGimage* img = parsedIcons[cell.IconIdx];
            if (!img) continue;

            const uint32_t px = cell.PixelSize;
            scratch.assign(static_cast<size_t>(px) * px * 4u, 0u);
            const float scale = static_cast<float>(px) / (std::max)(img->width, img->height);
            const float tx = (static_cast<float>(px) - img->width * scale) * 0.5f;
            const float ty = (static_cast<float>(px) - img->height * scale) * 0.5f;

            nsvgRasterize(rast, img, tx, ty, scale, scratch.data(),
                          static_cast<int>(px), static_cast<int>(px), static_cast<int>(px * 4u));

            for (uint32_t row = 0; row < px; ++row) {
                const uint32_t dstY = cell.Y + row;
                for (uint32_t col = 0; col < px; ++col) {
                    const uint32_t dstX = cell.X + col;
                    const uint8_t alpha = scratch[(static_cast<size_t>(row) * px + col) * 4u + 3u];
                    const size_t dstOff = (static_cast<size_t>(dstY) * outAtlas.Width + dstX) * 4u;
                    outAtlas.Pixels[dstOff + 3u] = alpha;
                }
            }

            auto& entry = outAtlas.Buckets[cell.BucketIdx][cell.IconIdx];
            entry.PixelSize = px;
            entry.UV0 = ImVec2(static_cast<float>(cell.X) / static_cast<float>(outAtlas.Width),
                               static_cast<float>(cell.Y) / static_cast<float>(outAtlas.Height));
            entry.UV1 = ImVec2(static_cast<float>(cell.X + px) / static_cast<float>(outAtlas.Width),
                               static_cast<float>(cell.Y + px) / static_cast<float>(outAtlas.Height));
            entry.Valid = true;
        }

        nsvgDeleteRasterizer(rast);
        for (NSVGimage* img : parsedIcons) {
            if (img) nsvgDelete(img);
        }

        return allLoaded && !placements.empty();
    }

    bool EditorIconAtlas::RasterizeSingleSvgCpu(std::string_view svgContent,
                                                uint32_t pixelSize,
                                                std::vector<uint8_t>& outRgbaPixels) {
        outRgbaPixels.clear();
        if (svgContent.empty() || pixelSize < 4u || pixelSize > 512u) return false;

        std::string mutableSvg = NormalizeSvgForWhiteMask(std::string(svgContent));
        NSVGimage* img = nsvgParse(mutableSvg.data(), "px", 96.0f);
        if (!img || img->width <= 0.0f || img->height <= 0.0f) {
            if (img) nsvgDelete(img);
            return false;
        }

        NSVGrasterizer* rast = nsvgCreateRasterizer();
        if (!rast) {
            nsvgDelete(img);
            return false;
        }

        outRgbaPixels.assign(static_cast<size_t>(pixelSize) * pixelSize * 4u, 0u);
        const float scale = static_cast<float>(pixelSize) / (std::max)(img->width, img->height);
        const float tx = (static_cast<float>(pixelSize) - img->width * scale) * 0.5f;
        const float ty = (static_cast<float>(pixelSize) - img->height * scale) * 0.5f;
        nsvgRasterize(rast, img, tx, ty, scale, outRgbaPixels.data(),
                      static_cast<int>(pixelSize), static_cast<int>(pixelSize), static_cast<int>(pixelSize * 4u));

        nsvgDeleteRasterizer(rast);
        nsvgDelete(img);

        for (size_t p = 0; p < outRgbaPixels.size(); p += 4u) {
            outRgbaPixels[p + 0u] = 255u;
            outRgbaPixels[p + 1u] = 255u;
            outRgbaPixels[p + 2u] = 255u;
        }
        return true;
    }

    bool EditorIconAtlas::Initialize(ImGuiLayer* layer, float dpiScale) {
        m_Layer = layer;
        if (!m_Layer) return false;
        return RebuildForDpi(dpiScale);
    }

    bool EditorIconAtlas::RebuildForDpi(float dpiScale) {
        if (!m_Layer || !m_Layer->IsInitialized()) return false;
        const auto svgDir = ResolveSvgDirectory();
        if (svgDir.empty()) {
            KITE_CORE_WARN("EditorIconAtlas: Could not locate Editor/Resources/Icons/svg directory");
            return false;
        }

        EditorIconCpuAtlas cpuAtlas;
        if (!BuildCpuAtlas(dpiScale, svgDir, cpuAtlas)) {
            KITE_CORE_WARN("EditorIconAtlas: Failed to rasterize SVG atlas from '{0}'", svgDir.generic_string());
            return false;
        }

        m_CpuAtlas = std::move(cpuAtlas);
        const float clampedScale = std::clamp(m_CpuAtlas.DpiScale, 0.75f, 3.0f);
        const uint32_t dynPx = static_cast<uint32_t>(std::clamp(
            static_cast<int>(std::lround(48.0f * clampedScale)), 32, 96));
        for (auto& [name, glyph] : m_DynamicIcons) {
            std::vector<uint8_t> pixels;
            if (RasterizeSingleSvgCpu(glyph.SvgContent, dynPx, pixels)) {
                glyph.PixelSize = dynPx;
                glyph.Pixels = std::move(pixels);
                glyph.Revision = ++m_AtlasRevision;
                glyph.Lease = {};
                glyph.Texture.reset();
            }
        }
        return UploadCurrentAtlas();
    }

    bool EditorIconAtlas::UploadCurrentAtlas() {
        if (!m_Layer || m_CpuAtlas.Pixels.empty()) {
            return false;
        }

        bool uploaded = false;
        m_Layer->ExecuteOnOwnerThread([&] {
            if (!m_Layer || !RHI::RHIDevice::Get().CanCreateResources()) {
                return;
            }

            auto decoded = std::make_shared<DecodedImage>();
            decoded->Format = CookedPixelFormat::RGBA8_UNORM;
            decoded->SourceChannels = 4;
            decoded->Options.UsageHint = ImageUsageHint::UI;
            ImageMipData mip{};
            mip.Width = m_CpuAtlas.Width;
            mip.Height = m_CpuAtlas.Height;
            mip.Pixels = m_CpuAtlas.Pixels;
            decoded->Mips.push_back(std::move(mip));

            ImageSourceData src{};
            src.SourceKey = "KiteEditorIconAtlas";
            src.ImportKey = "nanosvg";
            src.RequestKey = "KiteEditorIconAtlas";
            src.Revision = ++m_AtlasRevision;
            src.Image = decoded;

            auto texture = ImageTextureCache::GetNative(src);
            if (!texture || !texture->IsValid()) {
                KITE_CORE_WARN("EditorIconAtlas: Failed to upload GPU texture");
                return;
            }

            auto lease = m_Layer->RegisterTexture(*texture);
            if (!lease.IsValid()) {
                KITE_CORE_WARN("EditorIconAtlas: Failed to register atlas descriptor lease");
                return;
            }

            m_Texture = std::move(texture);
            m_TextureLease = std::move(lease);

            for (auto& [name, glyph] : m_DynamicIcons) {
                if (!glyph.Lease.IsValid()) {
                    UploadDynamicGlyph(name, glyph);
                }
            }
            uploaded = true;
        });
        return uploaded;
    }

    bool EditorIconAtlas::UploadDynamicGlyph(const std::string& iconName, DynamicGlyph& glyph) {
        if (!m_Layer || !m_Layer->IsInitialized() || glyph.Pixels.empty() || glyph.PixelSize == 0u) {
            return false;
        }

        bool uploaded = false;
        m_Layer->ExecuteOnOwnerThread([&] {
            if (!m_Layer || !m_Layer->IsInitialized() || !RHI::RHIDevice::Get().CanCreateResources()) {
                return;
            }

            auto decoded = std::make_shared<DecodedImage>();
            decoded->Format = CookedPixelFormat::RGBA8_UNORM;
            decoded->SourceChannels = 4;
            decoded->Options.UsageHint = ImageUsageHint::UI;
            ImageMipData mip{};
            mip.Width = glyph.PixelSize;
            mip.Height = glyph.PixelSize;
            mip.Pixels = glyph.Pixels;
            decoded->Mips.push_back(std::move(mip));

            ImageSourceData src{};
            src.SourceKey = "KitePluginIcon/" + iconName;
            src.ImportKey = "nanosvg";
            src.RequestKey = src.SourceKey;
            src.Revision = glyph.Revision;
            src.Image = decoded;

            auto texture = ImageTextureCache::GetNative(src);
            if (!texture || !texture->IsValid()) {
                KITE_CORE_WARN("EditorIconAtlas: Failed to upload dynamic plugin icon '{0}'", iconName);
                return;
            }

            auto lease = m_Layer->RegisterTexture(*texture);
            if (!lease.IsValid()) {
                KITE_CORE_WARN("EditorIconAtlas: Failed to register lease for plugin icon '{0}'", iconName);
                return;
            }

            glyph.Texture = std::move(texture);
            glyph.Lease = std::move(lease);
            uploaded = true;
        });
        return uploaded;
    }

    bool EditorIconAtlas::RegisterDynamicIconSvg(std::string_view iconName, std::string_view svgContent) {
        if (iconName.empty() || svgContent.empty()) return false;
        const float clampedScale = m_CpuAtlas.DpiScale > 0.0f
            ? std::clamp(m_CpuAtlas.DpiScale, 0.75f, 3.0f)
            : 1.0f;
        const uint32_t px = static_cast<uint32_t>(std::clamp(
            static_cast<int>(std::lround(48.0f * clampedScale)), 32, 96));

        DynamicGlyph glyph{};
        if (!RasterizeSingleSvgCpu(svgContent, px, glyph.Pixels)) {
            return false;
        }
        glyph.SvgContent = std::string(svgContent);
        glyph.PixelSize = px;
        glyph.Revision = ++m_AtlasRevision;

        const std::string key(iconName);
        if (m_Layer && m_Layer->IsInitialized()) {
            UploadDynamicGlyph(key, glyph);
        }
        m_DynamicIcons[key] = std::move(glyph);
        return true;
    }

    void EditorIconAtlas::UnregisterDynamicIcon(std::string_view iconName) {
        if (iconName.empty()) return;
        m_DynamicIcons.erase(std::string(iconName));
    }

    void EditorIconAtlas::ClearDynamicIcons() {
        m_DynamicIcons.clear();
    }

    bool EditorIconAtlas::HasDynamicIcon(std::string_view iconName) const {
        if (iconName.empty()) return false;
        return m_DynamicIcons.find(std::string(iconName)) != m_DynamicIcons.end();
    }

    void EditorIconAtlas::Shutdown() {
        m_DynamicIcons.clear();
        m_TextureLease = {};
        m_Texture.reset();
        m_Layer = nullptr;
    }

    bool EditorIconAtlas::IsReady() const {
        return m_TextureLease.IsValid() && m_TextureLease.GetID() != 0;
    }

    bool EditorIconAtlas::Draw(ImDrawList* dl,
                               ImVec2 pos,
                               float logicalSize,
                               EditorIconId id,
                               ImU32 tint) const {
        if (!dl || !m_TextureLease.IsValid()) return false;
        const uint64_t texID = m_TextureLease.GetID();
        if (texID == 0) return false;

        const size_t iconIdx = static_cast<size_t>(id);
        if (iconIdx >= static_cast<size_t>(EditorIconId::Count)) return false;

        const size_t bucketIdx = SelectBucketIndex(logicalSize);
        const auto& bucket = m_CpuAtlas.Buckets[bucketIdx];
        if (iconIdx >= bucket.size() || !bucket[iconIdx].Valid) return false;

        const auto& glyph = bucket[iconIdx];
        const ImVec2 snappedPos(std::floor(pos.x + 0.5f), std::floor(pos.y + 0.5f));
        const ImVec2 endPos(snappedPos.x + logicalSize, snappedPos.y + logicalSize);
        dl->AddImage(static_cast<ImTextureID>(texID),
                     snappedPos, endPos, glyph.UV0, glyph.UV1, tint);
        return true;
    }

    bool EditorIconAtlas::DrawCentered(ImDrawList* dl,
                                       ImVec2 center,
                                       float logicalSize,
                                       EditorIconId id,
                                       ImU32 tint) const {
        return Draw(dl,
                    ImVec2(center.x - logicalSize * 0.5f, center.y - logicalSize * 0.5f),
                    logicalSize, id, tint);
    }

    bool EditorIconAtlas::DrawByName(ImDrawList* dl,
                                     ImVec2 pos,
                                     float logicalSize,
                                     std::string_view iconName,
                                     ImU32 tint) const {
        if (!dl || iconName.empty()) return false;
        const auto it = m_DynamicIcons.find(std::string(iconName));
        if (it != m_DynamicIcons.end()) {
            if (!it->second.Lease.IsValid()) return false;
            const uint64_t texID = it->second.Lease.GetID();
            if (texID == 0) return false;
            const ImVec2 snappedPos(std::floor(pos.x + 0.5f), std::floor(pos.y + 0.5f));
            const ImVec2 endPos(snappedPos.x + logicalSize, snappedPos.y + logicalSize);
            dl->AddImage(static_cast<ImTextureID>(texID),
                         snappedPos, endPos, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), tint);
            return true;
        }
        return Draw(dl, pos, logicalSize, ResolveEditorIconByName(iconName), tint);
    }

    bool EditorIconAtlas::DrawCenteredByName(ImDrawList* dl,
                                             ImVec2 center,
                                             float logicalSize,
                                             std::string_view iconName,
                                             ImU32 tint) const {
        return DrawByName(dl,
                          ImVec2(center.x - logicalSize * 0.5f, center.y - logicalSize * 0.5f),
                          logicalSize, iconName, tint);
    }

} // namespace Kite
