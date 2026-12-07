#include "ContentBrowserInternal.hpp"

#include <Kite/Application.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/AssetThumbnailManager.hpp>
#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorWidgets.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/Path.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <imgui.h>

#include <algorithm>
#include <cctype>

namespace Kite {

    AssetVisualMeta GetAssetVisualMeta(const std::filesystem::directory_entry& entry) {
        if (entry.is_directory()) {
            return { CBAssetKind::Folder, EditorIconId::Folder, "Folder", "FOLDER", EditorTheme::ToU32(EditorTheme::CatFolder) };
        }

        auto ext = PathToUtf8(entry.path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });

        if (ext == ".kitemesh" || ext == ".kite") {
            return { CBAssetKind::Model3D, EditorIconId::Mesh, "3D Mesh", "MESH", EditorTheme::ToU32(EditorTheme::CatMesh) };
        }
        if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
            return { CBAssetKind::Model3D, EditorIconId::Mesh, "3D Mesh", "3D", EditorTheme::ToU32(EditorTheme::CatMesh) };
        }
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr") {
            return { CBAssetKind::Texture, EditorIconId::Material, "Texture", "TEXTURE", EditorTheme::ToU32(EditorTheme::CatTexture) };
        }
        if (ext == ".hlsl" || ext == ".vert" || ext == ".frag" || ext == ".glsl" || ext == ".comp") {
            return { CBAssetKind::Shader, EditorIconId::Sparkles, "Shader", "SHADER", EditorTheme::ToU32(EditorTheme::CatShader) };
        }
        if (ext == ".kitescene" || ext == ".scene") {
            return { CBAssetKind::Scene, EditorIconId::Globe, "Kite Scene", "SCENE", EditorTheme::ToU32(EditorTheme::CatScene) };
        }
        if (ext == ".kiteproj") {
            return { CBAssetKind::Project, EditorIconId::Layout, "Kite Project", "PROJECT", EditorTheme::ToU32(EditorTheme::AccentPrimary) };
        }
        if (ext == ".physmat") {
            return { CBAssetKind::PhysicsMaterial, EditorIconId::SphereCollider, "Physics Material", "PHYSMAT", EditorTheme::ToU32(EditorTheme::CatAnimation) };
        }
        if (ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".lua" || ext == ".py") {
            return { CBAssetKind::Script, EditorIconId::Script, "Source Code", "SCRIPT", EditorTheme::ToU32(EditorTheme::CatScript) };
        }
        if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") {
            return { CBAssetKind::Audio, EditorIconId::Audio, "Audio Clip", "AUDIO", EditorTheme::ToU32(EditorTheme::CatAudio) };
        }
        if (ext == ".fga" || ext == ".kitevfield") {
            return { CBAssetKind::Other, EditorIconId::VFX, "Vector Field", "VFLD", EditorTheme::ToU32(EditorTheme::CatVFX) };
        }
        if (ext == ".kiteasset") {
            auto dslKind = AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path()));
            switch (dslKind) {
                case Kite::AssetKind::Material:
                    if (MaterialGraphSession::InspectMaterialAssetFile(entry.path()) == MaterialAssetFormat::Graph) {
                        return { CBAssetKind::Material, EditorIconId::Material, "Material Graph", "MAT GRAPH", EditorTheme::ToU32(EditorTheme::CatMaterial) };
                    }
                    return { CBAssetKind::Material, EditorIconId::Material, "Material Asset", "MATERIAL", EditorTheme::ToU32(EditorTheme::CatMaterial) };
                case Kite::AssetKind::MaterialInstance:
                    return { CBAssetKind::Material, EditorIconId::Material, "Material Instance", "MAT INST", EditorTheme::ToU32(EditorTheme::CatMaterial) };
                case Kite::AssetKind::MaterialFunction:
                    return { CBAssetKind::Material, EditorIconId::Material, "Material Function", "MAT FUNC", EditorTheme::ToU32(EditorTheme::CatMaterial) };
                case Kite::AssetKind::Texture:
                    return { CBAssetKind::Texture, EditorIconId::Material, "Texture Asset", "TEXTURE", EditorTheme::ToU32(EditorTheme::CatTexture) };
                case Kite::AssetKind::Canvas:
                    return { CBAssetKind::Document, EditorIconId::UICanvas, "UI Canvas", "UI CANVAS", EditorTheme::ToU32(EditorTheme::CatUI) };
                case Kite::AssetKind::ParticleEmitter:
                    return { CBAssetKind::Other, EditorIconId::VFX, "Particle VFX", "VFX", EditorTheme::ToU32(EditorTheme::CatVFX) };
                case Kite::AssetKind::Mesh:
                    return { CBAssetKind::Model3D, EditorIconId::Mesh, "3D Mesh", "MESH", EditorTheme::ToU32(EditorTheme::CatMesh) };
                case Kite::AssetKind::Terrain:
                    return { CBAssetKind::Other, EditorIconId::MeshPlane, "Terrain", "TERRAIN", EditorTheme::ToU32(EditorTheme::CatMaterial) };
                case Kite::AssetKind::PhysicsMaterial:
                    return { CBAssetKind::PhysicsMaterial, EditorIconId::SphereCollider, "Physics Material", "PHYSMAT", EditorTheme::ToU32(EditorTheme::CatAnimation) };
                case Kite::AssetKind::Skeleton:
                    return { CBAssetKind::Other, EditorIconId::Animation, "Skeleton", "SKELETON", EditorTheme::ToU32(EditorTheme::CatAnimation) };
                case Kite::AssetKind::SkeletalMesh:
                    return { CBAssetKind::Model3D, EditorIconId::Animation, "Skeletal Mesh", "SKEL MESH", EditorTheme::ToU32(EditorTheme::CatAnimation) };
                case Kite::AssetKind::AnimationClip:
                    return { CBAssetKind::Other, EditorIconId::Animation, "Animation Clip", "ANIM CLIP", EditorTheme::ToU32(EditorTheme::CatAnimation) };
                case Kite::AssetKind::AnimatorController:
                    return { CBAssetKind::Other, EditorIconId::Animation, "Animator Controller", "ANIM CTRL", EditorTheme::ToU32(EditorTheme::CatAnimation) };
                case Kite::AssetKind::AnimationRetargetProfile:
                    return { CBAssetKind::Other, EditorIconId::Animation, "Retarget Profile", "RETARGET", EditorTheme::ToU32(EditorTheme::CatAnimation) };
                case Kite::AssetKind::Prefab:
                    return { CBAssetKind::Assembly, EditorIconId::Prefab, "Prefab Asset", "PREFAB", EditorTheme::ToU32(EditorTheme::CatPrefab) };
                case Kite::AssetKind::VectorField:
                    return { CBAssetKind::Other, EditorIconId::VFX, "Vector Field Asset", "VFLD", EditorTheme::ToU32(EditorTheme::CatVFX) };
                default:
                    return { CBAssetKind::Other, EditorIconId::Entity, "Kite Asset", "ASSET", EditorTheme::ToU32(EditorTheme::TextSecondary) };
            }
        }
        if (ext == ".md" || ext == ".txt" || ext == ".json" || ext == ".yaml") {
            return { CBAssetKind::Document, EditorIconId::Info, "Document", "DOC", EditorTheme::ToU32(EditorTheme::TextSecondary) };
        }

        return { CBAssetKind::Other, EditorIconId::Entity, "File", "FILE", EditorTheme::ToU32(EditorTheme::TextMuted) };
    }

    void DrawContentBrowserCard(ContentBrowserPanel& panel,
                                const std::filesystem::directory_entry& entry,
                                float thumbnailSize,
                                bool isSelected,
                                bool& outNavigatedToFolder) {
        outNavigatedToFolder = false;

        const auto& path = entry.path();
        const std::string filenameStr = PathToUtf8(path.filename());
        const bool isDir = entry.is_directory();
        const auto meta = GetAssetVisualMeta(entry);

        const ImVec2 cardSize(thumbnailSize, thumbnailSize * 1.16f);

        ImGui::InvisibleButton("##AssetCard", cardSize);
        const bool isHovered = ImGui::IsItemHovered();
        const bool isClicked = ImGui::IsItemClicked();
        const bool isDoubleClicked = isHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

        if (isClicked) {
            ContentBrowserAccess::SelectedEntry(panel) = path;
            if (auto& onSelect = ContentBrowserAccess::OnSelectAsset(panel)) {
                onSelect(isDir ? std::filesystem::path{} : path);
            }
        }

        if (isDoubleClicked) {
            if (isDir) {
                ContentBrowserAccess::CurrentDir(panel) /= path.filename();
                ContentBrowserAccess::SelectedEntry(panel).clear();
                outNavigatedToFolder = true;
            } else if (!panel.OpenAssetPath(path)) {
                std::string dblExt = PathToUtf8(path.extension());
                std::transform(dblExt.begin(), dblExt.end(), dblExt.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (dblExt == ".kiteasset" &&
                    AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) == AssetKind::Material &&
                    ContentBrowserAccess::OnOpenFlatMaterialInStudio(panel)) {
                    ContentBrowserAccess::OnOpenFlatMaterialInStudio(panel)(path);
                    panel.SetStatusNotification("Opened Material in Studio Tab: " + filenameStr);
                }
            }
        }

        if (ImGui::BeginPopupContextItem()) {
            DrawContentBrowserAssetContextMenu(panel, path, filenameStr, isDir);
            ImGui::EndPopup();
        }

        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            const std::string fullPathStr = PathToUtf8(path);
            ImGui::SetDragDropPayload("CONTENT_BROWSER_ITEM", fullPathStr.c_str(), fullPathStr.size() + 1);
            ImGui::Text("Asset: %s", filenameStr.c_str());
            ImGui::EndDragDropSource();
        }

        const ImVec2 cardMin = ImGui::GetItemRectMin();
        const ImVec2 cardMax = ImGui::GetItemRectMax();
        const float cardW = cardMax.x - cardMin.x;
        const float cardH = cardMax.y - cardMin.y;
        ImDrawList* drawList = ImGui::GetWindowDrawList();

        const ImVec4 cardBg = isSelected ? EditorTheme::BgElevated
                            : (isHovered ? EditorTheme::BgHover : EditorTheme::BgElevated);
        const ImVec4 cardBorder = isSelected ? EditorTheme::AccentPrimary
                                : (isHovered ? EditorTheme::BorderStrong : EditorTheme::BorderSubtle);
        EditorWidgets::DrawElevatedSurface(drawList, cardMin, cardMax, cardBg, 4.0f, true, true, &cardBorder);

        const float iconAreaH = cardH * 0.68f;
        const ImVec2 wellMin(cardMin.x + 3.0f, cardMin.y + 3.0f);
        const ImVec2 wellMax(cardMax.x - 3.0f, cardMin.y + iconAreaH);
        const ImVec2 iconCenter((wellMin.x + wellMax.x) * 0.5f, (wellMin.y + wellMax.y) * 0.5f);

        // Dark vertical gradient thumbnail well (Lucky Engine aesthetic)
        const ImU32 wellTopCol = IM_COL32(16, 16, 16, 255);
        const ImU32 wellBotCol = IM_COL32(28, 28, 28, 255);
        drawList->AddRectFilledMultiColor(wellMin, wellMax, wellTopCol, wellTopCol, wellBotCol, wellBotCol);

        auto* thumbManager = ContentBrowserAccess::ThumbManager(panel);
        if (!ContentBrowserAccess::GuiLayer(panel)) {
            auto* guiLayer = dynamic_cast<ImGuiLayer*>(Application::Get().GetUIContext());
            if (guiLayer) {
                ContentBrowserAccess::SetGuiLayerPtr(panel, guiLayer);
                if (thumbManager) {
                    thumbManager->SetImGuiLayer(guiLayer);
                }
            }
        }

        uint64_t thumbTex = 0;
        if ((meta.Kind == CBAssetKind::Model3D || meta.Kind == CBAssetKind::Assembly ||
             meta.Kind == CBAssetKind::Material || meta.Kind == CBAssetKind::Texture) && thumbManager) {
            thumbTex = thumbManager->GetOrCreateThumbnail(path);
        }

        if (thumbTex != 0) {
            const float availW = std::max(8.0f, (wellMax.x - wellMin.x) - 4.0f);
            const float availH = std::max(8.0f, (wellMax.y - wellMin.y) - 4.0f);
            const glm::vec2 texDim = thumbManager->GetThumbnailDimensions(path);
            float drawW = availW;
            float drawH = availH;
            if (texDim.x > 0.0f && texDim.y > 0.0f) {
                const float scale = (std::min)(availW / texDim.x, availH / texDim.y);
                drawW = texDim.x * scale;
                drawH = texDim.y * scale;
            }
            const float offX = (availW - drawW) * 0.5f;
            const float offY = (availH - drawH) * 0.5f;
            const ImVec2 thumbMin(wellMin.x + 2.0f + offX, wellMin.y + 2.0f + offY);
            const ImVec2 thumbMax(thumbMin.x + drawW, thumbMin.y + drawH);
            drawList->AddImage(
                static_cast<ImTextureID>(thumbTex),
                thumbMin, thumbMax,
                ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f)
            );
        } else {
            const float svgSize = std::clamp(iconAreaH * 0.44f, 20.0f, 30.0f);
            const ImVec4 semantic = isDir ? EditorTheme::CatFolder : GetEditorIconSemanticColor(meta.IconId);
            const ImU32 glyphTint = isDir
                ? EditorTheme::ToU32(semantic, isHovered ? 0.95f : 0.80f)
                : EditorTheme::ToU32(semantic, isHovered ? 1.00f : 0.88f);
            EditorIconAtlas::Get().DrawCentered(drawList, iconCenter, svgSize, meta.IconId, glyphTint);
        }

        // Lower Footer Area: Filename + Muted Uppercase Type Tag
        const float footerH = cardH - iconAreaH;
        const ImVec2 footerMin(cardMin.x + 1.0f, cardMin.y + iconAreaH);
        const ImVec2 footerMax(cardMax.x - 1.0f, cardMax.y - 1.0f);
        const ImU32 footerBg = isSelected ? EditorTheme::ToU32(EditorTheme::AccentPrimarySoft)
                             : (isHovered ? EditorTheme::ToU32(EditorTheme::BgHover)
                                          : EditorTheme::ToU32(EditorTheme::BgPanel));
        drawList->AddRectFilled(footerMin, footerMax, footerBg, 3.5f, ImDrawFlags_RoundBottom);
        drawList->AddLine(footerMin, ImVec2(footerMax.x, footerMin.y), EditorTheme::ToU32(EditorTheme::BorderSubtle), 1.0f);

        std::string label = filenameStr;
        const auto hashPos = label.find('#');
        if (hashPos != std::string::npos) {
            label = label.substr(0, hashPos);
        } else {
            const auto dotPos = label.rfind('.');
            if (dotPos != std::string::npos && dotPos > 0 && !isDir) {
                label = label.substr(0, dotPos);
            }
        }

        ImFont* regularFont = ImGuiLayer::GetRegularFont() ? ImGuiLayer::GetRegularFont() : ImGui::GetFont();
        ImFont* smallFont = ImGuiLayer::GetSmallFont() ? ImGuiLayer::GetSmallFont() : regularFont;
        const float nameFontSz = ImGui::GetFontSize();
        const float tagFontSz = smallFont ? std::min(11.5f, nameFontSz * 0.82f) : nameFontSz * 0.82f;

        ImVec2 textSize = regularFont ? regularFont->CalcTextSizeA(nameFontSz, FLT_MAX, -1.0f, label.c_str())
                                      : ImGui::CalcTextSize(label.c_str());
        const float textMaxW = cardW - 10.0f;
        if (textSize.x > textMaxW && label.length() > 4) {
            while (label.length() > 3) {
                const std::string probe = label + "..";
                const float probeW = regularFont ? regularFont->CalcTextSizeA(nameFontSz, FLT_MAX, -1.0f, probe.c_str()).x
                                                 : ImGui::CalcTextSize(probe.c_str()).x;
                if (probeW <= textMaxW) break;
                label.pop_back();
            }
            label += "..";
            textSize = regularFont ? regularFont->CalcTextSizeA(nameFontSz, FLT_MAX, -1.0f, label.c_str())
                                   : ImGui::CalcTextSize(label.c_str());
        }

        const ImVec2 tagSize = smallFont ? smallFont->CalcTextSizeA(tagFontSz, FLT_MAX, -1.0f, meta.Tag)
                                         : ImGui::CalcTextSize(meta.Tag);
        const float lineGap = 2.0f;
        const float blockH = textSize.y + lineGap + tagSize.y;
        const float startTextY = footerMin.y + std::max(2.0f, (footerH - blockH) * 0.5f);

        const ImU32 nameCol = (isSelected || isHovered)
            ? EditorTheme::ToU32(EditorTheme::TextPrimary)
            : EditorTheme::ToU32(EditorTheme::TextSecondary);
        drawList->AddText(regularFont, nameFontSz,
                          ImVec2(cardMin.x + (cardW - textSize.x) * 0.5f, startTextY),
                          nameCol, label.c_str());
        drawList->AddText(smallFont, tagFontSz,
                          ImVec2(cardMin.x + (cardW - tagSize.x) * 0.5f, startTextY + textSize.y + lineGap),
                          EditorTheme::ToU32(isSelected ? EditorTheme::AccentPrimaryHover : EditorTheme::TextMuted),
                          meta.Tag);

        if (isSelected || isHovered) {
            drawList->AddRect(cardMin, cardMax, EditorTheme::ToU32(cardBorder), 4.0f, 0, isSelected ? 1.5f : 1.0f);
        }

        if (isHovered) {
            ImGui::BeginTooltip();
            if (thumbTex != 0) {
                ImGui::Image(static_cast<ImTextureID>(thumbTex), ImVec2(140.0f, 140.0f), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
                ImGui::Spacing();
            }
            ImGui::TextColored(EditorTheme::TextPrimary, "%s", filenameStr.c_str());
            ImGui::Separator();
            ImGui::TextDisabled("Type: %s", meta.TypeLabel);

            if (thumbManager) {
                if (const auto* cachedMeta = thumbManager->GetCachedMeta(path)) {
                    ImGui::Text("Triangles: %zu", cachedMeta->TriangleCount);
                    ImGui::Text("Vertices: %zu", cachedMeta->VertexCount);
                    ImGui::Text("Dimensions: %.2fm x %.2fm x %.2fm",
                        cachedMeta->BoundingSize.x, cachedMeta->BoundingSize.y, cachedMeta->BoundingSize.z);
                    if (cachedMeta->SubPartCount > 1) {
                        ImGui::Text("Subparts: %zu components", cachedMeta->SubPartCount);
                    }
                }
            }

            if (!isDir) {
                std::error_code ec;
                const auto sz = std::filesystem::file_size(path, ec);
                if (!ec) {
                    if (sz < 1024) {
                        ImGui::Text("File Size: %llu B", sz);
                    } else if (sz < 1024 * 1024) {
                        ImGui::Text("File Size: %.1f KB", sz / 1024.0f);
                    } else {
                        ImGui::Text("File Size: %.2f MB", sz / (1024.0f * 1024.0f));
                    }
                }
            }

            std::error_code relEc;
            const auto rel = std::filesystem::relative(path, ContentBrowserAccess::RootDir(panel), relEc);
            if (!relEc) {
                ImGui::TextDisabled("Path: %s", PathToUtf8(rel).c_str());
            }

            ImGui::EndTooltip();
        }
    }

} // namespace Kite
