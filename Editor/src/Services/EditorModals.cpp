#include "EditorServicePreamble.hpp"

void EditorLayer::QueueAssetImport(const std::filesystem::path& path, int preferredKind) {
    if (path.empty()) return;
    m_PendingImportQueue.push_back({ path, preferredKind });
    if (!m_ShowImportModal) {
        SetupNextImportModal();
    }
}

void EditorLayer::ImportMediaAssetViaImporter(const std::filesystem::path& path, const std::filesystem::path& destFolder) {
    if (path.empty()) return;
    if (m_CurrentProjectPath.empty()) {
        KITE_ERROR("Media Import: Open or save a .kiteproj before importing external media assets.");
        return;
    }

    Kite::MediaImportRequest req{};
    req.ProjectPath = m_CurrentProjectPath;
    req.SourcePath = path;
    req.RunLint = false;

    const auto assetDir = Kite::FileSystem::GetAssetDirectory();
    if (!destFolder.empty() && !assetDir.empty()) {
        std::error_code relEc;
        const auto rel = std::filesystem::relative(destFolder, assetDir, relEc);
        const std::string relStr = Kite::PathToUtf8(rel);
        if (!relEc && !relStr.empty() && relStr.rfind("..", 0) != 0) {
            const std::filesystem::path subDir = (relStr == ".") ? std::filesystem::path{} : rel;
            req.OutputRelativePath = subDir / path.filename();
        }
    }

    const Kite::MediaImportResult res = Kite::MediaImporter::Import(req);
    if (!res.Success) {
        KITE_ERROR("Media Import FAIL '{0}': {1}", Kite::PathToUtf8(path.filename()), res.ErrorMessage);
        m_ContentBrowserPanel.SetStatusNotification("Media import failed: " + res.ErrorMessage);
        return;
    }

    m_ContentBrowserPanel.RefreshThumbnails();
    m_ContentBrowserPanel.SetStatusNotification("Imported " + res.ResolvedKind + ": " + res.DestinationVfs);
    KITE_INFO("Media Import PASS [{0}] -> {1}", res.ResolvedKind, res.DestinationVfs);
}

void EditorLayer::RefreshMaterialImportPreview() {
    m_ImportModalData.MaterialPreviewSlots.clear();
    m_ImportModalData.MaterialPreviewMode.clear();
    if (m_CurrentProjectPath.empty() || m_ImportModalData.SourcePath.empty()) return;

    Kite::MaterialImportRequest dryReq{};
    dryReq.ProjectPath = m_CurrentProjectPath;
    dryReq.SourcePath = m_ImportModalData.SourcePath;
    dryReq.AssetName = m_ImportModalData.OutputFileName;
    dryReq.MaxTextureResolution = m_ImportModalData.MaterialDownscale2K ? 2048u : 0u;
    dryReq.RunLint = false;
    dryReq.DryRun = true;
    const auto res = Kite::MaterialImporter::Import(dryReq);
    if (res.Success) {
        m_ImportModalData.MaterialPreviewMode = res.TextureMode;
        m_ImportModalData.MaterialPreviewSlots = res.Textures;
    }
}

void EditorLayer::SetupNextImportModal() {
    if (m_PendingImportQueue.empty()) {
        m_ShowImportModal = false;
        return;
    }

    m_ImportModalData = {};
    const PendingImportEntry entry = m_PendingImportQueue.front();
    m_ImportModalData.SourcePath = entry.Path;
    m_PendingImportQueue.erase(m_PendingImportQueue.begin());

    std::error_code ec;
    const bool isDir = std::filesystem::is_directory(m_ImportModalData.SourcePath, ec);
    const std::string stem = isDir
        ? Kite::AssetImportCommon::SanitizeIdentifier(Kite::PathToUtf8(m_ImportModalData.SourcePath.filename()))
        : Kite::PathToUtf8(m_ImportModalData.SourcePath.stem());
    std::string ext = isDir ? std::string() : Kite::PathToUtf8(m_ImportModalData.SourcePath.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (ext == ".fbx" || ext == ".gltf" || ext == ".glb") {
        m_ImportModalData.Probe = Kite::SkeletalMeshImporter::ProbeSource(m_ImportModalData.SourcePath);
    } else {
        m_ImportModalData.Probe = {};
    }

    m_ImportModalData.MaterialDownscale2K = true;
    m_ImportModalData.MaterialUVTiling = { 1.0f, 1.0f };
    m_ImportModalData.MaterialSurfaceIndex = 0;

    if (entry.PreferredKind == 3 || isDir) {
        m_ImportModalData.ImportKind = 3;
        strncpy_s(m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName), stem.c_str(), _TRUNCATE);
        if (m_ContentBrowserPanel.IsWindowHovered()) {
            m_ImportModalData.TargetFolder = m_ContentBrowserPanel.GetCurrentPath();
        } else {
            m_ImportModalData.TargetFolder = Kite::FileSystem::ResolveAssetPath("materials");
        }
        RefreshMaterialImportPreview();
        if (isDir && entry.PreferredKind < 0 && m_ImportModalData.MaterialPreviewSlots.empty()) {
            m_ImportModalData.ImportKind = 0; // Fallback to static 3D model if directory has no PBR maps
            m_ImportModalData.TargetFolder = Kite::FileSystem::ResolveAssetPath("models");
        }
    } else {
        if (m_ContentBrowserPanel.IsWindowHovered()) {
            m_ImportModalData.TargetFolder = m_ContentBrowserPanel.GetCurrentPath();
        } else {
            m_ImportModalData.TargetFolder = Kite::FileSystem::ResolveAssetPath("models");
        }

        if ((entry.PreferredKind == 1 && m_ImportModalData.Probe.Valid && m_ImportModalData.Probe.HasClips && !m_ImportModalData.Probe.HasSkinnedMesh) ||
            (m_ImportModalData.Probe.Valid && !m_ImportModalData.Probe.HasSkinnedMesh && m_ImportModalData.Probe.HasClips)) {
            m_ImportModalData.ImportKind = 2; // Meshless Motion
            strncpy_s(m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName), stem.c_str(), _TRUNCATE);
        } else if (entry.PreferredKind == 1 || (m_ImportModalData.Probe.Valid && m_ImportModalData.Probe.HasSkinnedMesh)) {
            m_ImportModalData.ImportKind = 1; // Skinned Character
            strncpy_s(m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName), stem.c_str(), _TRUNCATE);
        } else {
            m_ImportModalData.ImportKind = 0; // Static 3D Mesh
            const std::string outName = stem + ".kiteasset";
            strncpy_s(m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName), outName.c_str(), _TRUNCATE);
        }
    }

    // Collect existing Skeleton .kiteasset files for optional meshless motion attachment
    const auto assetRoot = Kite::FileSystem::GetAssetDirectory();
    if (!assetRoot.empty() && std::filesystem::exists(assetRoot, ec)) {
        for (const auto& skelEntry : std::filesystem::recursive_directory_iterator(assetRoot, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec || !skelEntry.is_regular_file(ec)) continue;
            if (skelEntry.path().extension() == ".kiteasset" &&
                Kite::AssetDSL::PeekAssetKindFromFile(Kite::PathToUtf8(skelEntry.path())) == Kite::AssetKind::Skeleton) {
                m_ImportModalData.AvailableSkeletons.push_back(skelEntry.path());
            }
        }
        std::sort(m_ImportModalData.AvailableSkeletons.begin(), m_ImportModalData.AvailableSkeletons.end());
        if (!m_ImportModalData.AvailableSkeletons.empty()) {
            m_ImportModalData.TargetSkeletonPath = m_ImportModalData.AvailableSkeletons.front();
        }
    }

    m_ImportModalData.SplitSubmeshes = true;
    m_ImportModalData.PatternMode = 1;
    m_ImportModalData.TileScale = 8.0f;
    m_ImportModalData.ColorPrimary = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f);
    m_ImportModalData.ColorSecondary = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f);
    m_ImportModalData.ErrorMessage.clear();

    m_ShowImportModal = true;
    m_OpenImportModalPopup = true;
}

void EditorLayer::RenderImportModal() {
    if (m_OpenImportModalPopup) {
        ImGui::OpenPopup("Import 3D Asset##Modal");
        m_OpenImportModalPopup = false;
    }

    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(580.0f, 0.0f), ImGuiCond_Appearing);

    bool modalOpen = m_ShowImportModal;
    if (ImGui::BeginPopupModal("Import 3D Asset##Modal", &modalOpen, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        m_ShowImportModal = modalOpen;

        // Detect model extension and format badge
        std::string ext = Kite::PathToUtf8(m_ImportModalData.SourcePath.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return std::tolower(c); });

        const char* formatName = "3D Asset";
        ImVec4 badgeColor = Kite::EditorTheme::AccentPrimaryHover;
        std::error_code srcEc{};
        const bool sourceIsDir = std::filesystem::is_directory(m_ImportModalData.SourcePath, srcEc);
        if (sourceIsDir) {
            formatName = "Asset Pack Folder";
            badgeColor = Kite::EditorTheme::CatMaterial;
        } else if (ext == ".obj") {
            formatName = "Wavefront OBJ (.obj)";
            badgeColor = Kite::EditorTheme::CatVFX;
        } else if (ext == ".gltf") {
            formatName = "glTF 2.0 Scene (.gltf)";
            badgeColor = Kite::EditorTheme::CatMaterial;
        } else if (ext == ".glb") {
            formatName = "glTF 2.0 Binary (.glb)";
            badgeColor = Kite::EditorTheme::CatMesh;
        } else if (ext == ".fbx") {
            formatName = "Autodesk FBX (.fbx)";
            badgeColor = Kite::EditorTheme::CatPrefab;
        }

        ImGui::TextColored(badgeColor, "[ %s ]", formatName);
        ImGui::SameLine();
        ImGui::TextDisabled("Modular Asset Ingestion Pipeline");
        ImGui::Separator();
        ImGui::Spacing();

        if (m_ImportModalData.Probe.Valid) {
            ImGui::TextColored(Kite::EditorTheme::CatAnimation,
                "Detected: %u joints, %u submeshes, %u animation clips%s",
                m_ImportModalData.Probe.BoneCount,
                m_ImportModalData.Probe.SubmeshCount,
                m_ImportModalData.Probe.ClipCount,
                m_ImportModalData.Probe.HasSkinnedMesh ? " (Skinned)" : " (Motion-Only)");
            ImGui::Spacing();
        }

        // Source details table
        if (ImGui::BeginTable("##ImportInfoTable", 2, ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 110.0f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Source File:");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(Kite::PathToUtf8(m_ImportModalData.SourcePath.filename()).c_str());

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Source Path:");
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", Kite::PathToUtf8(m_ImportModalData.SourcePath).c_str());

            std::error_code ec;
            auto sz = std::filesystem::file_size(m_ImportModalData.SourcePath, ec);
            if (!ec) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("File Size:");
                ImGui::TableNextColumn();
                if (sz < 1024) {
                    ImGui::Text("%llu Bytes", sz);
                } else if (sz < 1024 * 1024) {
                    ImGui::Text("%.1f KB", sz / 1024.0f);
                } else {
                    ImGui::Text("%.2f MB", sz / (1024.0f * 1024.0f));
                }
            }

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Target Folder:");
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", Kite::PathToUtf8(m_ImportModalData.TargetFolder).c_str());

            ImGui::EndTable();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (sourceIsDir || ext == ".fbx" || ext == ".gltf" || ext == ".glb") {
            ImGui::TextUnformatted("Import Pipeline:");
            if (ImGui::RadioButton("Static 3D Mesh (.kiteasset)", m_ImportModalData.ImportKind == 0)) {
                m_ImportModalData.ImportKind = 0;
            }
            if (ImGui::RadioButton("PBR Material (.kiteasset)", m_ImportModalData.ImportKind == 3)) {
                m_ImportModalData.ImportKind = 3;
                RefreshMaterialImportPreview();
            }
            if (!sourceIsDir) {
                ImGui::SameLine();
                if (ImGui::RadioButton("Skinned Character (.kiteasset + .skelgeom)", m_ImportModalData.ImportKind == 1)) {
                    m_ImportModalData.ImportKind = 1;
                }
                if (ImGui::RadioButton("Meshless Motion (.kiteasset Clips)", m_ImportModalData.ImportKind == 2)) {
                    m_ImportModalData.ImportKind = 2;
                }
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }

        if (m_ImportModalData.ImportKind == 0) {
            ImGui::TextUnformatted("Output Asset Name (.kiteasset):");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##OutputFileName", m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName));

            ImGui::Spacing();
            ImGui::Checkbox("Split into Separate Parts / Hierarchy", &m_ImportModalData.SplitSubmeshes);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("When enabled, decomposes distinct submesh parts (doors, wheels, body) into separate .kiteasset files organized in a dedicated folder.");
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Default Material & Procedural Surface Appearance");
            ImGui::Spacing();

            ImGui::TextDisabled("Quick Palettes:");
            ImGui::SameLine();
            if (ImGui::SmallButton("Titanium Silver")) {
                m_ImportModalData.ColorPrimary = glm::vec4(0.85f, 0.88f, 0.92f, 1.0f);
                m_ImportModalData.ColorSecondary = glm::vec4(0.65f, 0.70f, 0.76f, 1.0f);
                m_ImportModalData.TileScale = 8.0f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Slate Graphite")) {
                m_ImportModalData.ColorPrimary = glm::vec4(0.35f, 0.38f, 0.42f, 1.0f);
                m_ImportModalData.ColorSecondary = glm::vec4(0.20f, 0.22f, 0.26f, 1.0f);
                m_ImportModalData.TileScale = 8.0f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Arctic Navy")) {
                m_ImportModalData.ColorPrimary = glm::vec4(0.22f, 0.28f, 0.38f, 1.0f);
                m_ImportModalData.ColorSecondary = glm::vec4(0.14f, 0.18f, 0.25f, 1.0f);
                m_ImportModalData.TileScale = 8.0f;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Ceramic White")) {
                m_ImportModalData.ColorPrimary = glm::vec4(0.92f, 0.92f, 0.94f, 1.0f);
                m_ImportModalData.ColorSecondary = glm::vec4(0.80f, 0.82f, 0.85f, 1.0f);
                m_ImportModalData.TileScale = 8.0f;
            }

            ImGui::ColorEdit4("Primary Color", glm::value_ptr(m_ImportModalData.ColorPrimary));
            ImGui::ColorEdit4("Secondary Color", glm::value_ptr(m_ImportModalData.ColorSecondary));

            const char* patternNames[] = {
                "0: Solid Pure",
                "1: Checkerboard",
                "2: Cyber Grid",
                "3: Warning Stripes",
                "4: Carbon Fiber",
                "5: Hexagon Dots"
            };
            ImGui::Combo("Pattern Preset", &m_ImportModalData.PatternMode, patternNames, IM_ARRAYSIZE(patternNames));
            ImGui::SliderFloat("Pattern Scale", &m_ImportModalData.TileScale, 0.5f, 32.0f, "%.1fx");
        } else if (m_ImportModalData.ImportKind == 1) {
            ImGui::TextUnformatted("Base Character Name:");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##OutputFileName", m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName));
            ImGui::Checkbox("Import Animation Clips (.kiteasset)", &m_ImportModalData.ImportClips);
            ImGui::Checkbox("Create Starter Animator Controller (.kiteasset)", &m_ImportModalData.CreateStarterController);
            ImGui::Checkbox("Open Imported Character in Animation Studio", &m_ImportModalData.OpenInAnimationStudio);
            ImGui::PushStyleColor(ImGuiCol_Text, Kite::EditorTheme::TextSecondary);
            ImGui::TextWrapped("Publishes canonical AF-01 Skeleton, SkeletalMesh, .skelgeom v3 (96-byte vertices + per-joint AABBs), and AnimationClip .kiteasset products.");
            ImGui::PopStyleColor();
        } else if (m_ImportModalData.ImportKind == 3) {
            ImGui::TextUnformatted("Material Asset Name:");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##OutputFileName", m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName));

            if (ImGui::Checkbox("Downscale Oversized Textures (<= 2048px PNG)", &m_ImportModalData.MaterialDownscale2K)) {
                RefreshMaterialImportPreview();
            }
            ImGui::DragFloat2("UV Tiling", glm::value_ptr(m_ImportModalData.MaterialUVTiling), 0.1f, 0.01f, 64.0f, "%.2f");
            const char* surfTypes[] = { "Opaque", "Cutout", "Transparent" };
            ImGui::Combo("Surface Type", &m_ImportModalData.MaterialSurfaceIndex, surfTypes, IM_ARRAYSIZE(surfTypes));

            ImGui::Spacing();
            if (!m_ImportModalData.MaterialPreviewSlots.empty()) {
                ImGui::TextColored(Kite::EditorTheme::CatMaterial, "Detected Mode: %s (%zu texture slots)",
                    m_ImportModalData.MaterialPreviewMode.c_str(), m_ImportModalData.MaterialPreviewSlots.size());
                for (const auto& s : m_ImportModalData.MaterialPreviewSlots) {
                    ImGui::BulletText("%s -> %s", s.Slot.c_str(), s.VfsReference.c_str());
                }
            } else {
                ImGui::TextDisabled("Open a project or pick a PBR texture folder to preview mapped slots.");
            }
        } else {
            ImGui::TextUnformatted("Base Motion Name:");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##OutputFileName", m_ImportModalData.OutputFileName, sizeof(m_ImportModalData.OutputFileName));

            ImGui::Checkbox("Attach to Existing Compatible Skeleton (no new skeleton)", &m_ImportModalData.AttachToExistingSkeleton);
            if (m_ImportModalData.AttachToExistingSkeleton) {
                std::string curSkel = m_ImportModalData.TargetSkeletonPath.empty()
                    ? "<Select Target Skeleton>"
                    : Kite::PathToUtf8(m_ImportModalData.TargetSkeletonPath.filename());
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::BeginCombo("Target Skeleton##ModalSkel", curSkel.c_str())) {
                    for (const auto& candidate : m_ImportModalData.AvailableSkeletons) {
                        const bool sel = (candidate == m_ImportModalData.TargetSkeletonPath);
                        const std::string lbl = Kite::PathToUtf8(candidate.filename());
                        if (ImGui::Selectable(lbl.c_str(), sel)) {
                            m_ImportModalData.TargetSkeletonPath = candidate;
                        }
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                        const std::filesystem::path dropped = Kite::PathFromUtf8(static_cast<const char*>(payload->Data));
                        if (Kite::AssetDSL::PeekAssetKindFromFile(Kite::PathToUtf8(dropped)) == Kite::AssetKind::Skeleton) {
                            m_ImportModalData.TargetSkeletonPath = dropped;
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
            }
            ImGui::Checkbox("Open Imported Motion in Animation Studio", &m_ImportModalData.OpenInAnimationStudio);
            ImGui::PushStyleColor(ImGuiCol_Text, Kite::EditorTheme::TextSecondary);
            ImGui::TextWrapped("Publishes meshless AnimationClip .kiteasset takes (or a standalone source Skeleton + AnimationClips for offline Retargeting).");
            ImGui::PopStyleColor();
        }

        if (!m_ImportModalData.ErrorMessage.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(Kite::EditorTheme::ErrorRed, "%s", m_ImportModalData.ErrorMessage.c_str());
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Action Buttons
        ImGui::PushStyleColor(ImGuiCol_Button, Kite::EditorTheme::AccentPrimarySoft);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Kite::EditorTheme::WithAlpha(Kite::EditorTheme::AccentPrimary, 0.32f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Kite::EditorTheme::WithAlpha(Kite::EditorTheme::AccentPrimary, 0.45f));

        if (ImGui::Button("Convert & Import", ImVec2(160, 32))) {
            bool success = false;
            std::filesystem::path studioOpenPath;
            std::string errDiag;

            if (m_ImportModalData.ImportKind == 0) {
                std::string outNameStr = m_ImportModalData.OutputFileName;
                if (outNameStr.empty()) {
                    outNameStr = Kite::PathToUtf8(m_ImportModalData.SourcePath.stem()) + ".kiteasset";
                } else {
                    std::string lowerOut = outNameStr;
                    std::transform(lowerOut.begin(), lowerOut.end(), lowerOut.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    const std::string extDot = ".kiteasset";
                    if (lowerOut.size() < extDot.size() || lowerOut.compare(lowerOut.size() - extDot.size(), extDot.size(), extDot) != 0) {
                        outNameStr += extDot;
                    }
                }
                std::filesystem::path destKitePath = m_ImportModalData.TargetFolder / outNameStr;
                success = Kite::AssetSerializer::AutoConvertModel(
                    m_ImportModalData.SourcePath, destKitePath,
                    m_ImportModalData.SplitSubmeshes,
                    m_ImportModalData.PatternMode,
                    m_ImportModalData.TileScale,
                    m_ImportModalData.ColorPrimary,
                    m_ImportModalData.ColorSecondary
                );
                if (!success) errDiag = "Static model conversion failed! Check console logs.";
            } else if (m_ImportModalData.ImportKind == 1) {
                Kite::CharacterImportOptions opts;
                opts.BaseName = m_ImportModalData.OutputFileName;
                opts.ImportClips = m_ImportModalData.ImportClips;
                opts.CreateStarterController = m_ImportModalData.CreateStarterController;
                Kite::CharacterImportResult res;
                success = Kite::SkeletalMeshImporter::ImportCharacterToAssets(
                    m_ImportModalData.SourcePath, m_ImportModalData.TargetFolder, opts, res, &errDiag);
                if (success) {
                    studioOpenPath = !res.MeshPath.empty() ? res.MeshPath : res.SkeletonPath;
                    KITE_INFO("Animation Import: Published skinned character '{0}' ({1} joints, {2} clips)",
                        Kite::PathToUtf8(res.MeshPath.filename()), res.BoneCount, res.ClipCount);
                }
            } else if (m_ImportModalData.ImportKind == 3) {
                if (m_CurrentProjectPath.empty()) {
                    errDiag = "No active .kiteproj loaded! Open a project before importing a Material Pack.";
                } else {
                    const char* surfTypes[] = { "Opaque", "Cutout", "Transparent" };
                    Kite::MaterialImportRequest matReq{};
                    matReq.ProjectPath = m_CurrentProjectPath;
                    matReq.SourcePath = m_ImportModalData.SourcePath;
                    matReq.AssetName = m_ImportModalData.OutputFileName;
                    matReq.MaxTextureResolution = m_ImportModalData.MaterialDownscale2K ? 2048u : 0u;
                    matReq.UVTiling = m_ImportModalData.MaterialUVTiling;
                    matReq.SurfaceType = surfTypes[std::clamp(m_ImportModalData.MaterialSurfaceIndex, 0, 2)];
                    matReq.RunLint = false;

                    const auto assetRoot = Kite::FileSystem::GetAssetDirectory();
                    if (!assetRoot.empty() && !m_ImportModalData.TargetFolder.empty()) {
                        std::error_code relEc;
                        const auto relDir = std::filesystem::relative(m_ImportModalData.TargetFolder, assetRoot, relEc);
                        const std::string relStr = Kite::PathToUtf8(relDir);
                        if (!relEc && !relStr.empty() && relStr != "." && relStr.rfind("..", 0) != 0) {
                            const std::string cleanName = Kite::AssetImportCommon::SanitizeIdentifier(m_ImportModalData.OutputFileName);
                            matReq.MaterialRelativePath = relDir / (cleanName + ".kiteasset");
                        }
                    }

                    const auto matRes = Kite::MaterialImporter::Import(matReq);
                    success = matRes.Success;
                    if (!success) {
                        errDiag = matRes.ErrorMessage;
                    } else {
                        m_SceneHierarchyPanel.SetSelectedAsset(matRes.MaterialDestinationPath);
                        m_ContentBrowserPanel.SetStatusNotification("Imported Material: " + matRes.MaterialVfsReference);
                        KITE_INFO("Material Import PASS [{0}] ({1}, {2} textures) -> {3}",
                            matRes.ResolvedName, matRes.TextureMode, matRes.Textures.size(), matRes.MaterialVfsReference);
                    }
                }
            } else {
                Kite::MotionImportOptions opts;
                opts.BaseName = m_ImportModalData.OutputFileName;
                if (m_ImportModalData.AttachToExistingSkeleton) {
                    opts.TargetSkeletonPath = m_ImportModalData.TargetSkeletonPath;
                }
                Kite::MotionImportResult res;
                success = Kite::SkeletalMeshImporter::ImportMotionToAssets(
                    m_ImportModalData.SourcePath, m_ImportModalData.TargetFolder, opts, res, &errDiag);
                if (success) {
                    studioOpenPath = !res.ClipPaths.empty() ? res.ClipPaths.front() : res.SkeletonPath;
                    KITE_INFO("Animation Import: Published {0} meshless clip(s) from '{1}'",
                        res.ClipCount, Kite::PathToUtf8(m_ImportModalData.SourcePath.filename()));
                }
            }

            if (success) {
                m_ContentBrowserPanel.RefreshThumbnails();
                if (m_ImportModalData.ImportKind != 0 && m_ImportModalData.OpenInAnimationStudio && !studioOpenPath.empty()) {
                    OpenAnimationDocument(studioOpenPath);
                }

                ImGui::CloseCurrentPopup();
                if (!m_PendingImportQueue.empty()) {
                    SetupNextImportModal();
                } else {
                    m_ShowImportModal = false;
                }
            } else {
                m_ImportModalData.ErrorMessage = errDiag.empty() ? "Conversion failed! Check console logs." : errDiag;
                KITE_ERROR("Asset Pipeline: Failed to import '{0}': {1}",
                    Kite::PathToUtf8(m_ImportModalData.SourcePath), m_ImportModalData.ErrorMessage);
            }
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine();

        if (ImGui::Button("Cancel", ImVec2(100, 32))) {
            ImGui::CloseCurrentPopup();
            m_PendingImportQueue.clear();
            m_ShowImportModal = false;
        }

        ImGui::EndPopup();
    } else {
        if (!modalOpen) {
            m_PendingImportQueue.clear();
            m_ShowImportModal = false;
        }
    }
}

void EditorLayer::ApplyExportCookResult(const Kite::CookResult& res) {
    m_ExportStatusSuccess = res.Success;
    if (res.Cancelled) {
        m_ExportLastOutputDir.clear();
        m_ExportStatusMessage = "Export cancelled. Any previous valid export was kept intact.";
        KITE_WARN("Export Game: {0}", m_ExportStatusMessage);
    } else if (res.Success) {
        m_ExportLastOutputDir = Kite::PathToUtf8(res.PackagePath.parent_path());
        std::string extraBundle;
        if (res.RuntimeCopied && res.ScriptsCopied) {
            extraBundle = " + KiteRuntime.exe & KiteScripts.dll";
        } else if (res.RuntimeCopied) {
            extraBundle = " + KiteRuntime.exe";
        }
        m_ExportStatusMessage = "Succeeded! Created " + Kite::PathToUtf8(res.PackagePath.filename()) + " (" +
            std::to_string(res.TotalAssetsCooked) + " assets, " +
            std::to_string(res.PackageSizeBytes / 1024) + " KB)" + extraBundle +
            "\nReceipt: " + Kite::PathToUtf8(res.ReceiptPath.filename()) +
            "\nOutput Folder: " + m_ExportLastOutputDir;
        KITE_INFO("Export Game: {0}", m_ExportStatusMessage);
    } else {
        m_ExportLastOutputDir.clear();
        m_ExportStatusMessage = "Failed: " + res.ErrorMessage;
        KITE_ERROR("Export Game: {0}", m_ExportStatusMessage);
    }
}

void EditorLayer::FinishExportGame(const Kite::CookSettings& settings) {
    m_ExportStatusSuccess = false;
    m_ExportLastOutputDir.clear();
    m_ExportCookCancel = std::make_shared<std::atomic_bool>(false);
    m_ExportProgress = std::make_shared<ExportProgressState>();
    {
        std::lock_guard<std::mutex> lock(m_ExportProgress->Mutex);
        m_ExportProgress->Progress = 0.0f;
        m_ExportProgress->Stage = "Staging & cooking assets...";
    }
    try {
        m_ExportCookFuture = std::async(std::launch::async,
            [workerSettings = settings, cancel = m_ExportCookCancel, progress = m_ExportProgress]() mutable {
                workerSettings.CancelFlag = cancel.get();
                return Kite::ProjectCooker::CookProject(workerSettings,
                    [progress](const std::string& asset, float p) {
                        std::lock_guard<std::mutex> lock(progress->Mutex);
                        progress->Progress = std::clamp(p, 0.0f, 1.0f);
                        progress->Stage = asset;
                    });
            });
        m_ExportStatusMessage = "Cooking & packaging standalone game...";
    } catch (const std::exception& error) {
        m_ExportCookCancel.reset();
        m_ExportProgress.reset();
        m_ExportStatusSuccess = false;
        m_ExportStatusMessage = "Failed starting cook worker: " + std::string(error.what());
    }
}

void EditorLayer::PollExportWorkers() {
    if (m_RuntimeBuildFuture.valid() && m_RuntimeBuildFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto result = m_RuntimeBuildFuture.get();
            m_RuntimeBuildCancel.reset();
            if (result.Success && result.Request && Kite::BindRuntimeExport(*result.Request, result, m_PendingExportSettings, m_ExportStatusMessage)) {
                FinishExportGame(m_PendingExportSettings);
            } else {
                m_ExportStatusSuccess = false;
                if (!result.Error.empty()) m_ExportStatusMessage = result.Error;
                if (!result.LogPath.empty()) m_ExportStatusMessage += "\nBuild log: " + Kite::PathToUtf8(result.LogPath);
            }
        } catch (const std::exception& error) {
            m_RuntimeBuildCancel.reset();
            m_ExportStatusSuccess = false;
            m_ExportStatusMessage = "Runtime build failed: " + std::string(error.what());
        }
    }
    if (m_ExportCookFuture.valid() && m_ExportCookFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            const auto res = m_ExportCookFuture.get();
            m_ExportCookCancel.reset();
            m_ExportProgress.reset();
            ApplyExportCookResult(res);
        } catch (const std::exception& error) {
            m_ExportCookCancel.reset();
            m_ExportProgress.reset();
            m_ExportStatusSuccess = false;
            m_ExportStatusMessage = "Export cook worker failed: " + std::string(error.what());
        }
    }
}

void EditorLayer::RenderExportGameModal() {
    PollExportWorkers();
    const bool buildBusy = IsExportActive();
    if (m_ShowExportGameModal) {
        ImGui::OpenPopup("Export Standalone Game##Modal");
    }

    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(560.0f, 0.0f), ImGuiCond_Appearing);

    bool modalOpen = m_ShowExportGameModal;
    if (ImGui::BeginPopupModal("Export Standalone Game##Modal", buildBusy ? nullptr : &modalOpen, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Package Active Project into Standalone Distribution (.kitepak)");
        ImGui::TextDisabled("Builds the standalone player on demand, then cooks and bundles the game.");
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginDisabled(buildBusy);
        ImGui::TextUnformatted("Export Destination Directory:");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 90.0f);
        ImGui::InputText("##ExportDir", m_ExportDirectoryBuffer, sizeof(m_ExportDirectoryBuffer));
        ImGui::SameLine();
        if (ImGui::Button("Browse...", ImVec2(80.0f, 0.0f))) {
            std::string folder = Kite::FileDialogs::OpenFolder(m_ExportDirectoryBuffer);
            if (!folder.empty()) {
                strncpy_s(m_ExportDirectoryBuffer, sizeof(m_ExportDirectoryBuffer), folder.c_str(), _TRUNCATE);
            }
        }

        ImGui::Spacing();
        const char* cookProfiles[] = { "Development", "Shipping" };
        ImGui::Combo("Cook Profile", &m_ExportProfileIndex, cookProfiles, 2);
        ImGui::Checkbox("Pre-compile text meshes into binary .kitebin", &m_ExportBakeMeshes);
        ImGui::Checkbox("Bundle Engine Shaders (PBR & Atmospheric Skybox)", &m_ExportIncludeShaders);
        ImGui::Checkbox("Build and bundle standalone player", &m_ExportCopyExecutables);
        ImGui::EndDisabled();

        if (!m_ExportStatusMessage.empty()) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            if (buildBusy) {
                ImGui::TextWrapped("%s", m_ExportStatusMessage.c_str());
                if (m_ExportCookFuture.valid() && m_ExportProgress) {
                    float pct = 0.0f;
                    std::string stage;
                    {
                        std::lock_guard<std::mutex> lock(m_ExportProgress->Mutex);
                        pct = m_ExportProgress->Progress;
                        stage = m_ExportProgress->Stage;
                    }
                    ImGui::ProgressBar(pct, ImVec2(-1.0f, 0.0f), stage.empty() ? nullptr : stage.c_str());
                }
            } else if (m_ExportStatusSuccess) {
                ImGui::TextColored(Kite::EditorTheme::PlayGreen, "%s", m_ExportStatusMessage.c_str());
            } else {
                ImGui::TextColored(Kite::EditorTheme::ErrorRed, "%s", m_ExportStatusMessage.c_str());
                if (!m_LastExportLintReport.Diagnostics.empty()) {
                    ImGui::Spacing();
                    if (ImGui::BeginChild("##ExportLintDiagnostics", ImVec2(0.0f, 130.0f), true)) {
                        for (const auto& d : m_LastExportLintReport.Diagnostics) {
                            const char* sev = (d.Severity == Kite::CookGraphDiagnosticSeverity::Error) ? "[ERR]" : "[WARN]";
                            ImGui::TextWrapped("%s [%s] %s: %s", sev, d.Code.c_str(), d.SourcePath.c_str(), d.Message.c_str());
                            if (!d.ProvenanceChain.empty()) {
                                std::string chain = "  via: ";
                                for (size_t i = 0; i < d.ProvenanceChain.size(); ++i) {
                                    if (i > 0) chain += " -> ";
                                    chain += d.ProvenanceChain[i];
                                }
                                ImGui::TextDisabled("%s", chain.c_str());
                            }
                        }
                    }
                    ImGui::EndChild();
                }
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginDisabled(buildBusy);
        if (ImGui::Button("Export & Cook Game", ImVec2(180.0f, 32.0f))) {
            StartExportGame();
        }
        ImGui::EndDisabled();

        if (buildBusy) {
            ImGui::SameLine();
            if (ImGui::Button("Cancel Export", ImVec2(140.0f, 32.0f))) {
                if (m_RuntimeBuildCancel) *m_RuntimeBuildCancel = true;
                if (m_ExportCookCancel) *m_ExportCookCancel = true;
                m_ExportStatusMessage = "Cancelling export...";
            }
        } else if (m_ExportStatusSuccess && !m_ExportLastOutputDir.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Open Output Folder", ImVec2(160.0f, 32.0f))) {
#ifdef _WIN32
                ShellExecuteA(NULL, "open", m_ExportLastOutputDir.c_str(), NULL, NULL, SW_SHOWNORMAL);
#endif
            }
        }

        ImGui::SameLine();
        ImGui::BeginDisabled(buildBusy);
        if (ImGui::Button("Close", ImVec2(100.0f, 32.0f))) {
            m_ShowExportGameModal = false;
            m_ExportStatusMessage.clear();
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndDisabled();
        ImGui::EndPopup();
    } else {
        m_ShowExportGameModal = false;
    }
}


void EditorLayer::RenderProjectPhysicsSettingsUI() {
    auto activeProj = Kite::Project::GetActive();
    if (!activeProj) {
        ImGui::TextDisabled("Open a project to configure Physics simulation defaults.");
        return;
    }

    auto& cfg = activeProj->GetConfig();
    auto& ps = cfg.PhysicsSettings;
    bool changed = false;

    if (ImGui::CollapsingHeader("Physics Simulation Defaults (Editor & Runtime Parity)")) {
        if (ImGui::DragFloat3("Gravity##ProjPhysGravity", glm::value_ptr(ps.Gravity), 0.1f, -1000.0f, 1000.0f, "%.2f")) {
            ps.Gravity = glm::clamp(ps.Gravity, glm::vec3(-1000.0f), glm::vec3(1000.0f));
            changed = true;
        }
        float fixedHz = ps.FixedTimestep > 1e-4f ? (1.0f / ps.FixedTimestep) : 60.0f;
        if (ImGui::SliderFloat("Fixed Step Rate (Hz)##ProjPhysHz", &fixedHz, 15.0f, 240.0f, "%.0f Hz")) {
            ps.FixedTimestep = std::clamp(1.0f / fixedHz, 1.0f / 240.0f, 1.0f / 15.0f);
            changed = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(%.4f s)", ps.FixedTimestep);

        int maxSubsteps = static_cast<int>(ps.MaxFixedSubsteps);
        if (ImGui::SliderInt("Max Fixed Substeps##ProjPhysSubsteps", &maxSubsteps, 1, 16)) {
            ps.MaxFixedSubsteps = static_cast<Kite::u32>(std::clamp(maxSubsteps, 1, 16));
            changed = true;
        }
        int colSteps = static_cast<int>(ps.CollisionSteps);
        if (ImGui::SliderInt("Collision Substeps##ProjPhysColSteps", &colSteps, 1, 4)) {
            ps.CollisionSteps = std::clamp(colSteps, 1, 4);
            changed = true;
        }
        int velSteps = static_cast<int>(ps.NumVelocitySteps);
        if (ImGui::SliderInt("Velocity Solver Steps##ProjPhysVelSteps", &velSteps, 2, 64)) {
            ps.NumVelocitySteps = static_cast<Kite::u32>(std::clamp(velSteps, 2, 64));
            changed = true;
        }
        int posSteps = static_cast<int>(ps.NumPositionSteps);
        if (ImGui::SliderInt("Position Solver Steps##ProjPhysPosSteps", &posSteps, 1, 32)) {
            ps.NumPositionSteps = static_cast<Kite::u32>(std::clamp(posSteps, 1, 32));
            changed = true;
        }

        int maxBodies = static_cast<int>(ps.MaxBodies);
        if (ImGui::DragInt("Max Bodies##ProjPhysMaxBodies", &maxBodies, 256.0f, 256, 1048576)) {
            ps.MaxBodies = static_cast<Kite::u32>(std::clamp(maxBodies, 256, 1048576));
            changed = true;
        }
        int maxPairs = static_cast<int>(ps.MaxBodyPairs);
        if (ImGui::DragInt("Max Body Pairs##ProjPhysMaxPairs", &maxPairs, 256.0f, 512, 1048576)) {
            ps.MaxBodyPairs = static_cast<Kite::u32>(std::clamp(maxPairs, 512, 1048576));
            changed = true;
        }
        int maxConstraints = static_cast<int>(ps.MaxContactConstraints);
        if (ImGui::DragInt("Max Contact Constraints##ProjPhysMaxContacts", &maxConstraints, 256.0f, 512, 1048576)) {
            ps.MaxContactConstraints = static_cast<Kite::u32>(std::clamp(maxConstraints, 512, 1048576));
            changed = true;
        }
        int tempMB = static_cast<int>(ps.TempAllocatorSizeMB);
        if (ImGui::SliderInt("Temp Allocator (MB)##ProjPhysTempMB", &tempMB, 4, 256)) {
            ps.TempAllocatorSizeMB = static_cast<Kite::u32>(std::clamp(tempMB, 4, 256));
            changed = true;
        }
        if (ImGui::DragFloat("Bounce Velocity Threshold##ProjPhysBounce", &ps.BounceVelocityThreshold, 0.05f, 0.0f, 100.0f, "%.2f m/s")) {
            ps.BounceVelocityThreshold = std::clamp(ps.BounceVelocityThreshold, 0.0f, 100.0f);
            changed = true;
        }
        if (ImGui::DragFloat("Penetration Slop##ProjPhysSlop", &ps.PenetrationSlop, 0.002f, 0.0001f, 0.5f, "%.4f m")) {
            ps.PenetrationSlop = std::clamp(ps.PenetrationSlop, 0.0001f, 0.5f);
            changed = true;
        }
        changed |= ImGui::Checkbox("Allow Sleeping By Default##ProjPhysSleep", &ps.AllowSleepingByDefault);
        changed |= ImGui::Checkbox("Deterministic Simulation##ProjPhysDet", &ps.DeterministicSimulation);
        ImGui::SameLine();
        ImGui::TextDisabled(Kite::PhysicsScene::IsDoublePrecisionEnabled() ? "[Float64 Build]" : "[Float32 Build]");

        ImGui::Spacing();
        if (ImGui::Button("Reset Physics Defaults##ProjResetPhys")) {
            ResetPhysicsDefaults();
            changed = true;
        }
        ImGui::TextDisabled("Note: Capacity/Solver/Determinism changes take full effect on new Play session or Save & Restart.");
    }

    if (ImGui::CollapsingHeader("Physics Layers & Collision Matrix (32x32)")) {
        static bool showAll32Layers = false;
        ImGui::Checkbox("Show All 32 Layers##ProjPhysAllLayers", &showAll32Layers);
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset Layers & Matrix##ProjPhysResetMatrix")) {
            cfg.LayerNames = Kite::ProjectConfig::MakeDefaultLayerNames();
            cfg.LayerCollisionMatrix = Kite::ProjectConfig::MakeDefaultLayerCollisionMatrix();
            m_SceneHierarchyPanel.SetLayerNames(cfg.LayerNames);
            changed = true;
        }

        const size_t visibleCount = showAll32Layers ? Kite::ProjectConfig::NumPhysicsLayers : 8u;
        if (ImGui::BeginTable("##ProjPhysicsLayerNames", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV)) {
            for (size_t i = 0; i < visibleCount; ++i) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("Layer %zu", i);
                ImGui::TableSetColumnIndex(1);
                char buf[64] = {};
                std::snprintf(buf, sizeof(buf), "%s", cfg.LayerNames[i].c_str());
                std::string inputId = "##ProjLayerName" + std::to_string(i);
                if (ImGui::InputText(inputId.c_str(), buf, sizeof(buf))) {
                    cfg.LayerNames[i] = buf[0] ? std::string(buf) : ("Layer " + std::to_string(i));
                    m_SceneHierarchyPanel.SetLayerNames(cfg.LayerNames);
                    changed = true;
                }
            }
            ImGui::EndTable();
        }

        ImGui::Spacing();
        if (ImGui::BeginTable("##ProjPhysicsMatrixTable", static_cast<int>(visibleCount + 1),
                              ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("Layer");
            for (size_t c = 0; c < visibleCount; ++c) {
                std::string colLabel = std::to_string(c);
                ImGui::TableSetupColumn(colLabel.c_str());
            }
            ImGui::TableHeadersRow();

            for (size_t r = 0; r < visibleCount; ++r) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%zu: %s", r, cfg.LayerNames[r].c_str());
                for (size_t c = 0; c < visibleCount; ++c) {
                    ImGui::TableSetColumnIndex(static_cast<int>(c + 1));
                    if (c < r) {
                        ImGui::TextDisabled("-");
                        continue;
                    }
                    bool collides = ((cfg.LayerCollisionMatrix[r] & (1u << c)) != 0u);
                    std::string cellId = "##M_" + std::to_string(r) + "_" + std::to_string(c);
                    if (ImGui::Checkbox(cellId.c_str(), &collides)) {
                        if (collides) {
                            cfg.LayerCollisionMatrix[r] |= (1u << c);
                            cfg.LayerCollisionMatrix[c] |= (1u << r);
                        } else {
                            cfg.LayerCollisionMatrix[r] &= ~(1u << c);
                            cfg.LayerCollisionMatrix[c] &= ~(1u << r);
                        }
                        changed = true;
                    }
                }
            }
            ImGui::EndTable();
        }
    }

    if (changed) {
        cfg.HasAuthoredPhysicsSettings = true;
        ApplyProjectPhysicsSettingsToEditor();
    }
}


void EditorLayer::RenderProjectSettingsModal() {
    if (m_ShowProjectSettingsModal) {
        ImGui::OpenPopup("Project Settings##Modal");
        auto proj = Kite::Project::GetActive();
        if (proj) {
            const std::string& currentRHI = proj->GetConfig().RHIBackend;
            if (currentRHI == "Vulkan" || currentRHI == "vulkan" || currentRHI == "vk") {
                m_SelectedRHIBackendIndex = 1;
            } else {
                m_SelectedRHIBackendIndex = 0; // Direct3D 12
            }
        }
    }

    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(620.0f, 0.0f), ImGuiCond_Appearing);

    bool modalOpen = m_ShowProjectSettingsModal;
    if (ImGui::BeginPopupModal("Project Settings##Modal", &modalOpen, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Project Configuration & Hardware Graphics RHI Settings");
        ImGui::TextDisabled("Configure project metadata and choose the underlying modern RHI graphics backend.");
        ImGui::Separator();
        ImGui::Spacing();

        auto proj = Kite::Project::GetActive();
        if (proj) {
            auto& config = proj->GetConfig();
            char nameBuf[128];
            strncpy_s(nameBuf, sizeof(nameBuf), config.Name.c_str(), _TRUNCATE);
            if (ImGui::InputText("Project Name", nameBuf, sizeof(nameBuf))) {
                config.Name = nameBuf;
            }

            std::string startSceneStr = Kite::PathToUtf8(config.StartScene);
            char sceneBuf[260];
            strncpy_s(sceneBuf, sizeof(sceneBuf), startSceneStr.c_str(), _TRUNCATE);
            if (ImGui::InputText("Start Scene", sceneBuf, sizeof(sceneBuf))) {
                config.StartScene = sceneBuf;
            }

            std::string assetDirStr = Kite::PathToUtf8(config.AssetDirectory);
            char assetBuf[260];
            strncpy_s(assetBuf, sizeof(assetBuf), assetDirStr.c_str(), _TRUNCATE);
            if (ImGui::InputText("Asset Directory", assetBuf, sizeof(assetBuf))) {
                config.AssetDirectory = assetBuf;
            }

            ImGui::Spacing();
            if (ImGui::Button("Manage Plugins...", ImVec2(150.0f, 26.0f))) {
                m_ShowPluginsPanel = true;
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // Modern RHI Subsystem Selector
            ImGui::TextColored(Kite::EditorTheme::AccentPrimary, "Hardware Graphics RHI Subsystem");

            // Current Active Backend Info
            auto activeBackend = Kite::RHI::RHISwitcher::GetActiveBackend();
            std::string activeName = (activeBackend != Kite::RHI::RHIType::None)
                ? Kite::RHI::RHITypeToString(activeBackend)
                : "Unavailable";
            ImGui::BulletText("Active Running Backend: %s", activeName.c_str());
            const auto rollout = Kite::RenderService::Get().GetProductRollout();
            ImGui::BulletText("Product render owner: Synchronous | Native recording: Serial | Scene allocation: Persistent");
            for (const auto& reason : rollout.Reasons) ImGui::TextWrapped("%s", reason.c_str());

            if (Kite::RHI::RHIDevice::Get().IsNativeReady()) {
                const auto& caps = Kite::RHI::RHIDevice::Get().GetCapabilities();
                uint32_t vramMB = static_cast<uint32_t>(caps.DedicatedVideoMemory / (1024 * 1024));
                ImGui::BulletText("Active GPU Device: %s (Dedicated VRAM: %u MB)", caps.AdapterName.c_str(), vramMB);
                ImGui::BulletText("Hardware Ray Tracing: %s | Mesh Shaders: %s | Bindless Tier: %u",
                    caps.IsRayTracingSupported ? "YES" : "NO",
                    caps.IsMeshShaderSupported ? "YES" : "NO",
                    caps.BindlessTier);
            }

            ImGui::Spacing();
            const char* backendItems[] = {
                "Direct3D 12 (D3D12) [Native Windows / Ray Tracing / Mesh Shaders]",
#if defined(KITE_HAS_VULKAN)
                "Vulkan 1.3 (VK) [Modern Cross-Platform / High Efficiency]"
#else
                "Vulkan 1.3 (VK) [Headless RHI / Editor UI requires Vulkan SDK]"
#endif
            };

            m_SelectedRHIBackendIndex = std::clamp(m_SelectedRHIBackendIndex, 0, 1);
            int prevIndex = m_SelectedRHIBackendIndex;
            if (ImGui::Combo("Preferred RHI Backend", &m_SelectedRHIBackendIndex, backendItems, IM_ARRAYSIZE(backendItems))) {
                if (m_SelectedRHIBackendIndex != prevIndex) {
                    m_RHIRequiresRestart = true;
                }
            }

            const char* backendKeys[] = { "Direct3D12", "Vulkan" };
            const char* backendFlags[] = { "dx12", "vulkan" };
            config.RHIBackend = backendKeys[m_SelectedRHIBackendIndex];

#if !defined(KITE_HAS_VULKAN)
            if (m_SelectedRHIBackendIndex == 1) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, Kite::EditorTheme::ErrorRed);
                ImGui::TextWrapped("WARNING: The standalone Vulkan SDK is not installed on this system. While headless RHI compute/tests run via the driver's Vulkan library, the Editor UI requires the Vulkan SDK. Launching with Vulkan will safely fallback to Direct3D 12.");
                ImGui::PopStyleColor();
            }
#endif

            if (m_RHIRequiresRestart) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, Kite::EditorTheme::WarningAmber);
                ImGui::TextWrapped("NOTICE: Changing the Hardware Graphics RHI requires an Editor restart. Click 'Save & Restart Now' to automatically restart the editor with %s.", backendKeys[m_SelectedRHIBackendIndex]);
                ImGui::PopStyleColor();
            }

            ImGui::Spacing();
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Render Pipeline Defaults (Editor & Runtime Parity)", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("Saved into project Config/ and applied identically by both Editor Viewport and Runtime Player.");
                bool changed = false;

                static constexpr const char* kQualityPresetItems[] = { "Low", "Medium", "High", "Ultra", "Custom" };
                int projPreset = m_QualityPreset;
                if (ImGui::Combo("Quality Preset##ProjQualityPreset", &projPreset, kQualityPresetItems, 5) && projPreset != 4) {
                    RenderFXOverride fx;
                    fx.QualityPreset = projPreset;
                    ApplyRenderFXOverride(fx);
                    changed = true;
                }
                const auto projPolicy = Kite::RenderBackendPolicy::FromDevice(Kite::RHI::RHIDevice::Get().GetCapabilities());
                const auto projBudget = Kite::ComputeRenderQualityBudgetReport(m_ViewportWidth, m_ViewportHeight, m_LastRenderSettings, &projPolicy);
                ImGui::TextDisabled("Tier Budget: %s", projBudget.Summary.c_str());

                ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Environment & Lighting");
                changed |= ImGui::Checkbox("Shadows##ProjShadows", &m_EnableShadows);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Virtual Shadow Maps##ProjVSM", &m_EnableVirtualShadowMaps);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Skybox & IBL##ProjSkybox", &m_EnableSkybox);
                changed |= ImGui::Checkbox("GTAO##ProjGTAO", &m_EnableGTAO);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Contact Shadows##ProjContact", &m_EnableContactShadows);
                changed |= ImGui::Checkbox("Bloom##ProjBloom", &m_EnableBloom);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Subsurface Scattering##ProjSSS", &m_EnableSubsurfaceScattering);
                const char* fogQualLabels[] = { "Low (80x45x32)", "Medium (120x68x48)", "High (160x90x64)", "Ultra (200x112x96)" };
                changed |= ImGui::Combo("Volumetric Fog Quality##ProjFogQual", &m_FogQuality, fogQualLabels, 4);
                changed |= ImGui::SliderFloat("Fog Temporal Blend##ProjFogTemporal", &m_FogTemporalWeight, 0.0f, 0.9f, "%.2f");

                ImGui::Spacing();
                ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Exposure & Anti-Aliasing");
                changed |= ImGui::Checkbox("Tone Mapping##ProjToneMap", &m_EnableToneMapping);
                const char* tmLabels[] = { "ACES Filmic", "Reinhard", "Uncharted 2", "Linear Bypass", "AgX", "ACES 2.0" };
                changed |= ImGui::Combo("Tone Mapper##ProjToneMode", &m_ToneMappingMode, tmLabels, 6);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("ACES Filmic is the calibrated M30 Tier-A default (AgX & ACES 2.0 enabled in M37).");
                }
                changed |= ImGui::SliderFloat("Render Scale (DRS)##ProjRenderScale", &m_RenderScale,
                    Kite::RHI::RHIViewTargets::MinRenderScale, Kite::RHI::RHIViewTargets::MaxRenderScale, "%.2f");
                changed |= ImGui::SliderFloat("Manual Exposure##ProjExp", &m_Exposure, 0.05f, 16.0f, "%.2f");
                changed |= ImGui::Checkbox("Auto-Exposure##ProjAE", &m_EnableAutoExposure);
                if (m_EnableAutoExposure) {
                    changed |= ImGui::DragFloat("AE Min EV Scale##ProjAEMin", &m_AutoExposureMin, 0.02f, 0.001f, 16.0f, "%.3f");
                    changed |= ImGui::DragFloat("AE Max EV Scale##ProjAEMax", &m_AutoExposureMax, 0.1f, 0.05f, 64.0f, "%.2f");
                    changed |= ImGui::DragFloat("AE Adaptation Speed##ProjAESpeed", &m_AutoExposureSpeed, 0.1f, 0.05f, 32.0f, "%.2f");
                    changed |= ImGui::SliderFloat("AE Key Value##ProjAEKey", &m_AutoExposureKeyValue, 0.01f, 2.0f, "%.3f");
                }
                changed |= ImGui::Checkbox("FXAA (Single-Sample)##ProjFXAA", &m_EnableFXAA);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("TAA##ProjTAA", &m_EnableTAA);
                const int msaaVals[] = { 1, 2, 4, 8 };
                const char* msaaLabels[] = { "1x (Off)", "2x MSAA", "4x MSAA", "8x MSAA" };
                int msaaIdx = 0;
                for (int i = 0; i < 4; ++i) if (m_MSAASamples == msaaVals[i]) msaaIdx = i;
                if (ImGui::Combo("MSAA Samples##ProjMSAA", &msaaIdx, msaaLabels, 4)) {
                    m_MSAASamples = msaaVals[msaaIdx];
                    changed = true;
                }

                ImGui::Spacing();
                ImGui::TextColored(Kite::EditorTheme::AccentPrimaryHover, "Reflections & Probe Capture Scheduling");
                changed |= ImGui::Checkbox("Screen-Space Reflections (SSR)##ProjSSR", &m_EnableSSR);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Planar Reflections##ProjPlanar", &m_EnablePlanarReflections);
                changed |= ImGui::SliderFloat("Planar Resolution Scale##ProjPlanarScale", &m_PlanarReflectionResolutionScale,
                    Kite::RHI::RHIViewTargets::MinPlanarResolutionScale, Kite::RHI::RHIViewTargets::MaxPlanarResolutionScale, "%.2f");
                changed |= ImGui::SliderFloat("Planar Strength##ProjPlanarStrength", &m_PlanarReflectionStrength, 0.0f, 2.0f, "%.2f");
                changed |= ImGui::SliderFloat("Planar Max Roughness##ProjPlanarRough", &m_PlanarReflectionMaxRoughness, 0.02f, 1.0f, "%.2f");
                changed |= ImGui::SliderInt("Probe Max Probes / Frame##ProjProbeCount", &m_ReflectionCaptureMaxProbesPerFrame, 1, 8);
                changed |= ImGui::SliderInt("Probe Max Faces / Frame##ProjProbeFaces", &m_ReflectionCaptureMaxFacesPerFrame, 1, 48);
                changed |= ImGui::SliderInt("Probe Cache Budget (MB)##ProjProbeMB", &m_ReflectionCaptureCacheBudgetMB, 8, 512);

                if (ImGui::Button("Reset Render Defaults##ProjResetRender")) {
                    ResetRenderFXDefaults();
                    changed = true;
                }
                if (changed) {
                    SyncEditorRenderSettingsToProject();
                }
            }

            RenderProjectPhysicsSettingsUI();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (ImGui::Button("Save Project", ImVec2(120.0f, 32.0f))) {
                SyncEditorRenderSettingsToProject();
                SaveProject();
                m_ShowProjectSettingsModal = false;
                ImGui::CloseCurrentPopup();
            }

            ImGui::SameLine();
            if (ImGui::Button("Save & Restart Now", ImVec2(160.0f, 32.0f))) {
                SyncEditorRenderSettingsToProject();
                SaveProject();
                if (!m_CurrentScenePath.empty()) {
                    SaveScene(m_CurrentScenePath);
                }
                RestartEditorWithBackend(backendFlags[m_SelectedRHIBackendIndex]);
            }

            ImGui::SameLine();
            if (ImGui::Button("Close", ImVec2(90.0f, 32.0f))) {
                m_ShowProjectSettingsModal = false;
                ImGui::CloseCurrentPopup();
            }
        }

        ImGui::EndPopup();
    }

    if (!modalOpen) {
        m_ShowProjectSettingsModal = false;
    }
}

