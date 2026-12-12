#include "ContentBrowserInternal.hpp"

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetPreviewPanel.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/EditorIcons.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/HLSLStudioPanel.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphSession.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/TerrainAsset.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/UIComponents.hpp>
#include <imgui.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cctype>
#include <fstream>

namespace Kite {

    namespace {
        std::filesystem::path MakeUniqueAssetPath(const std::filesystem::path& parentDir,
                                                  const std::string& baseName,
                                                  const std::string& ext,
                                                  bool* outStatError = nullptr,
                                                  std::string* outErrorMsg = nullptr) {
            std::filesystem::path candidate = parentDir / (baseName + ext);
            int counter = 1;
            for (;;) {
                std::error_code ec;
                const bool exists = std::filesystem::exists(candidate, ec);
                if (ec) {
                    if (outStatError) *outStatError = true;
                    if (outErrorMsg) *outErrorMsg = ec.message();
                    return {};
                }
                if (!exists) {
                    if (outStatError) *outStatError = false;
                    return candidate;
                }
                candidate = parentDir / (baseName + "_" + std::to_string(counter++) + ext);
            }
        }

        std::string LowerExt(const std::filesystem::path& path) {
            std::string ext = PathToUtf8(path.extension());
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return ext;
        }
    } // namespace

    std::filesystem::path ContentBrowserPanel::CreateNewFolder(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, "");
        if (!newPath.empty()) {
            std::error_code ec;
            std::filesystem::create_directory(newPath, ec);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewScene(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kitescene");
        std::ofstream fout(newPath);
        if (fout.is_open()) {
            fout << "# Kite Scene Definition File\nScene: " << PathToUtf8(newPath.stem()) << "\nEntities:\n";
            fout.close();
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewMaterial(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        Material mat(PathToUtf8(newPath.stem()));
        if (mat.Save(newPath)) {
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewMaterialGraph(const std::filesystem::path& parentDir, const std::string& baseName) {
        bool statErr = false;
        std::string errMsg;
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset", &statErr, &errMsg);
        if (statErr) {
            KITE_CORE_ERROR("Cannot create Material Graph asset in '{}': {}", PathToUtf8(parentDir), errMsg);
            return {};
        }
        MaterialGraphSession session;
        session.NewDocument(PathToUtf8(newPath.stem()));
        MaterialGraphDiagnostic diag;
        if (session.SaveAs(newPath, &diag)) {
            AssetManager::GetOrCreateMetadata(newPath);
            return newPath;
        }
        KITE_CORE_ERROR("Create Material Graph asset '{}': {}", PathToUtf8(newPath), diag.Message);
        return {};
    }

    bool ContentBrowserPanel::OpenAssetPath(const std::filesystem::path& path) {
        const std::string ext = LowerExt(path);
        if (ext == ".kitescene" && m_OnOpenSceneCallback) {
            m_OnOpenSceneCallback(path);
            SetStatusNotification("Loaded scene: " + PathToUtf8(path.filename()));
            return true;
        }
        if (ext == ".kiteproj" && m_OnOpenProjectCallback) {
            m_OnOpenProjectCallback(path);
            SetStatusNotification("Loaded project: " + PathToUtf8(path.filename()));
            return true;
        }
        if (ext == ".hlsl" && m_OnOpenHLSLStudioCallback) {
            m_OnOpenHLSLStudioCallback(path);
            SetStatusNotification("Opened HLSL Shader Studio: " + PathToUtf8(path.filename()));
            return true;
        }
        if (ext == ".kiteasset") {
            const AssetKind kind = AssetDSL::PeekAssetKindFromFile(PathToUtf8(path));
            if (kind == AssetKind::Canvas && m_OnOpenUICanvasCallback) {
                m_OnOpenUICanvasCallback(path);
                SetStatusNotification("Opened UI Designer: " + PathToUtf8(path.filename()));
                return true;
            }
            if (kind == AssetKind::ParticleEmitter && m_OnOpenVFXCallback) {
                m_OnOpenVFXCallback(path);
                SetStatusNotification("Opened VFX Studio: " + PathToUtf8(path.filename()));
                return true;
            }
            if (kind == AssetKind::Material &&
                MaterialGraphSession::InspectMaterialAssetFile(path) == MaterialAssetFormat::Graph) {
                if (m_OnOpenMaterialGraphCallback) {
                    m_OnOpenMaterialGraphCallback(path);
                    SetStatusNotification("Opened Material Graph Studio: " + PathToUtf8(path.filename()));
                    return true;
                }
                return false;
            }
            if (kind == AssetKind::MaterialInstance) {
                if (m_OnOpenMaterialInstanceCallback) {
                    m_OnOpenMaterialInstanceCallback(path);
                    SetStatusNotification("Opened Material Instance Editor: " + PathToUtf8(path.filename()));
                    return true;
                }
                return false;
            }
            if (kind == AssetKind::Prefab && m_OnOpenPrefabStudioCallback) {
                m_OnOpenPrefabStudioCallback(path);
                SetStatusNotification("Opened Prefab: " + PathToUtf8(path.filename()));
                return true;
            }
            if (kind == AssetKind::Skeleton || kind == AssetKind::SkeletalMesh ||
                kind == AssetKind::AnimationClip || kind == AssetKind::AnimatorController ||
                kind == AssetKind::AnimationRetargetProfile) {
                if (m_OnOpenAnimationStudioCallback) {
                    m_OnOpenAnimationStudioCallback(path);
                    SetStatusNotification("Opened Animation Studio: " + PathToUtf8(path.filename()));
                    return true;
                }
                return false;
            }
        }
        return false;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewMaterialInstance(
        const std::filesystem::path& parentDir,
        const std::string& parentMaterialPath,
        const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        if (newPath.empty()) return {};
        MaterialInstanceDocument doc = MaterialInstanceCodec::Create(PathToUtf8(newPath.stem()), parentMaterialPath);
        if (MaterialInstanceCodec::Save(newPath, doc)) {
            if (!AssetManager::GetAssetDirectory().empty()) {
                AssetManager::GetOrCreateMetadata(newPath);
            }
            return newPath;
        }
        return {};
    }

    std::filesystem::path ContentBrowserPanel::CreateNewTexture(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        TextureDescriptor desc;
        desc.Name = PathToUtf8(newPath.stem());
        desc.Type = "Color";
        desc.Filter = "Anisotropic16x";
        desc.WrapU = "Repeat";
        desc.WrapV = "Repeat";
        desc.GenerateMips = true;
        if (TextureDescriptor::Save(PathToUtf8(newPath), desc)) {
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewVFXAsset(const std::filesystem::path& parentDir, const std::string& baseName) {
        bool statErr = false;
        std::string errMsg;
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset", &statErr, &errMsg);
        if (statErr) {
            KITE_CORE_ERROR("Cannot create VFX asset in '{}': {}", PathToUtf8(parentDir), errMsg);
            return {};
        }
        ParticleEffectDefinition effectDef;
        effectDef.Name = PathToUtf8(newPath.stem());
        std::vector<VFXDiagnostic> diags;
        if (ParticleEffectSerializer::SerializeToFile(PathToUtf8(newPath), effectDef, &diags)) {
            AssetManager::GetOrCreateMetadata(newPath);
            return newPath;
        }
        for (const auto& diagnostic : diags) {
            KITE_CORE_ERROR("Create VFX asset '{}': {}", PathToUtf8(newPath), diagnostic.Message);
        }
        return {};
    }

    std::filesystem::path ContentBrowserPanel::CreateNewCanvas(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        UIDocument doc;
        auto* root = doc.CreateNode<UICanvasNode>(nullptr);
        root->ID = PathToUtf8(newPath.stem());
        root->ReferenceResolution = glm::vec2(1920.0f, 1080.0f);
        if (UIParser::SaveFile(PathToUtf8(newPath), doc)) {
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewMesh(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        KiteMeshSource mesh;
        mesh.Name = PathToUtf8(newPath.stem());
        mesh.BoundingSize = glm::vec3(1.0f);
        mesh.HalfExtent = glm::vec3(0.5f);
        mesh.Vertices = {
            { -0.5f, -0.5f,  0.5f }, {  0.5f, -0.5f,  0.5f }, {  0.5f,  0.5f,  0.5f }, { -0.5f,  0.5f,  0.5f },
            { -0.5f, -0.5f, -0.5f }, {  0.5f, -0.5f, -0.5f }, {  0.5f,  0.5f, -0.5f }, { -0.5f,  0.5f, -0.5f }
        };
        mesh.Indices = {
            0, 1, 2, 2, 3, 0,  1, 5, 6, 6, 2, 1,
            5, 4, 7, 7, 6, 5,  4, 0, 3, 3, 7, 4,
            3, 2, 6, 6, 7, 3,  4, 5, 1, 1, 0, 4
        };
        if (AssetSerializer::SaveToKiteText(newPath, mesh)) {
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewAnimationClip(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        if (newPath.empty()) return {};
        AnimationClipDefinition def;
        def.SchemaVersion = 1;
        def.Id = GenerateAnimationId();
        def.Name = PathToUtf8(newPath.stem());
        def.Duration = 1.0f;
        def.FrameRate = 30.0f;
        if (AnimationAssetCodec::SaveAnimationClip(PathToUtf8(newPath), def)) {
            AssetManager::GetOrCreateMetadata(newPath);
            return newPath;
        }
        return {};
    }

    std::filesystem::path ContentBrowserPanel::CreateNewAnimatorController(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        if (newPath.empty()) return {};
        AnimatorControllerDefinition def;
        def.SchemaVersion = 1;
        def.Id = GenerateAnimationId();
        def.Name = PathToUtf8(newPath.stem());
        if (AnimationAssetCodec::SaveAnimatorController(PathToUtf8(newPath), def)) {
            AssetManager::GetOrCreateMetadata(newPath);
            return newPath;
        }
        return {};
    }

    std::filesystem::path ContentBrowserPanel::CreateNewRetargetProfile(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        if (newPath.empty()) return {};
        AnimationRetargetProfileDefinition def;
        def.SchemaVersion = 1;
        def.Id = GenerateAnimationId();
        def.Name = PathToUtf8(newPath.stem());
        def.SourceSkeletonRef = "Source.kiteasset";
        def.TargetSkeletonRef = "Target.kiteasset";
        def.JointMappings.push_back({ GenerateAnimationId(), "Root", "", "Root", "", RetargetChainRole::Root, false });
        if (AnimationAssetCodec::SaveRetargetProfile(PathToUtf8(newPath), def)) {
            AssetManager::GetOrCreateMetadata(newPath);
            return newPath;
        }
        return {};
    }

    std::filesystem::path ContentBrowserPanel::CreateNewScript(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".hpp");
        const std::string className = PathToUtf8(newPath.stem());
        std::ofstream fout(newPath);
        if (fout.is_open()) {
            fout << "#pragma once\n#include <Kite/ScriptableEntity.hpp>\n#include <Kite/ScriptRegistry.hpp>\n"
                 << "#include <Kite/Components.hpp>\n#include <Kite/Input.hpp>\n#include <Kite/KeyCodes.hpp>\n\n"
                 << "class " << className << " : public Kite::ScriptableEntity {\npublic:\n"
                 << "    float Speed = 10.0f;\n    bool Enabled = true;\n\n"
                 << "    void OnCreate() override {}\n    void OnUpdate(Kite::Timestep ts) override { (void)ts; }\n"
                 << "    void OnDestroy() override {}\n\n"
                 << "    KITE_SCRIPT_FIELDS(" << className << ",\n"
                 << "        KITE_FIELD(Speed, 0.0f, 100.0f, \"Movement speed\"),\n"
                 << "        KITE_FIELD(Enabled, \"Enable script execution\")\n    )\n};\n\n"
                 << "KITE_REGISTER_SCRIPT(" << className << ");\n";
            fout.close();
        }
        return newPath;
    }

    std::pair<std::filesystem::path, std::filesystem::path> ContentBrowserPanel::CreateNewClass(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
        std::string className = baseName;
        std::filesystem::path hppPath = parentDir / (className + ".hpp");
        std::filesystem::path cppPath = parentDir / (className + ".cpp");
        int counter = 1;
        while (std::filesystem::exists(hppPath) || std::filesystem::exists(cppPath)) {
            className = baseName + "_" + std::to_string(counter++);
            hppPath = parentDir / (className + ".hpp");
            cppPath = parentDir / (className + ".cpp");
        }

        std::ofstream hppOut(hppPath);
        if (hppOut.is_open()) {
            hppOut << "#pragma once\n#include <Kite/ScriptableEntity.hpp>\n#include <Kite/ScriptRegistry.hpp>\n#include <Kite/Components.hpp>\n\n"
                   << "class " << className << " : public Kite::ScriptableEntity {\npublic:\n"
                   << "    float Speed = 10.0f;\n    bool Enabled = true;\n\n"
                   << "    void OnCreate() override;\n    void OnUpdate(Kite::Timestep ts) override;\n    void OnDestroy() override;\n\n"
                   << "    KITE_SCRIPT_FIELDS(" << className << ",\n"
                   << "        KITE_FIELD(Speed, 0.0f, 100.0f, \"Movement speed\"),\n"
                   << "        KITE_FIELD(Enabled, \"Enable script execution\")\n    )\n};\n";
            hppOut.close();
        }
        std::ofstream cppOut(cppPath);
        if (cppOut.is_open()) {
            cppOut << "#include \"" << className << ".hpp\"\n#include <Kite/Log.hpp>\n\n"
                   << "KITE_REGISTER_SCRIPT(" << className << ");\n\n"
                   << "void " << className << "::OnCreate() { KITE_INFO(\"" << className << "::OnCreate() called\"); }\n"
                   << "void " << className << "::OnUpdate(Kite::Timestep ts) { (void)ts; }\n"
                   << "void " << className << "::OnDestroy() { KITE_INFO(\"" << className << "::OnDestroy() called\"); }\n";
            cppOut.close();
        }
        return { hppPath, cppPath };
    }

    std::filesystem::path ContentBrowserPanel::CreateNewPhysicsMaterial(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        PhysicsMaterial defaultPhysMat;
        defaultPhysMat.Name = PathToUtf8(newPath.stem());
        defaultPhysMat.Friction = 0.85f;
        defaultPhysMat.Restitution = 0.05f;
        defaultPhysMat.Density = 1000.0f;
        if (PhysicsMaterial::Save(newPath, defaultPhysMat)) {
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewTerrain(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".kiteasset");
        TerrainAsset defaultTerrain;
        defaultTerrain.Name = PathToUtf8(newPath.stem());
        defaultTerrain.Size = glm::vec2(1024.0f, 1024.0f);
        defaultTerrain.HeightScale = 60.0f;
        if (TerrainAsset::Save(newPath, defaultTerrain)) {
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    std::filesystem::path ContentBrowserPanel::CreateNewHLSLShader(const std::filesystem::path& parentDir, const std::string& baseName) {
        std::filesystem::path newPath = MakeUniqueAssetPath(parentDir, baseName, ".hlsl");
        std::filesystem::create_directories(newPath.parent_path());
        std::ofstream fout(newPath);
        if (fout.is_open()) {
            fout << HLSLStudioPanel::GetDefaultPBRTemplate(PathToUtf8(newPath.stem()));
            fout.close();
            AssetManager::GetOrCreateMetadata(newPath);
        }
        return newPath;
    }

    void DrawContentBrowserCreateMenuItems(ContentBrowserPanel& panel,
                                           bool includeFolder,
                                           bool notifySelection,
                                           bool refreshOnCreate) {
        const auto& currentDir = ContentBrowserAccess::CurrentDir(panel);
        const auto& scriptsDir = ContentBrowserAccess::ScriptsDir(panel);
        const auto scriptTargetDir = !scriptsDir.empty() ? scriptsDir : currentDir;
        auto& onSelect = ContentBrowserAccess::OnSelectAsset(panel);
        auto& onOpenHLSL = ContentBrowserAccess::OnOpenHLSLStudio(panel);
        auto& onOpenPrefab = ContentBrowserAccess::OnOpenPrefabStudio(panel);

        auto finishCreate = [&](const std::filesystem::path& p, const char* label, bool selectIfAllowed, bool forceRefresh = false) {
            if (p.empty()) return;
            panel.SetStatusNotification(std::string("Created ") + label + ": " + PathToUtf8(p.filename()));
            if (selectIfAllowed && notifySelection && onSelect) onSelect(p);
            if (forceRefresh || refreshOnCreate) panel.RefreshThumbnails();
        };

        if (includeFolder) {
            if (ImGui::MenuItem("New Folder")) finishCreate(ContentBrowserPanel::CreateNewFolder(currentDir), "Folder", false);
            ImGui::Separator();
        } else {
            if (ImGui::MenuItem("Folder")) ContentBrowserPanel::CreateNewFolder(currentDir);
            ImGui::Separator();
            if (ImGui::MenuItem("C++ Script (ScriptableEntity)")) {
                auto p = ContentBrowserPanel::CreateNewScript(scriptTargetDir);
                panel.SetStatusNotification("Created C++ Script in Scripts/: " + PathToUtf8(p.filename()));
            }
            if (ImGui::MenuItem("C++ Class (.h & .cpp)")) {
                auto [hppP, cppP] = ContentBrowserPanel::CreateNewClass(scriptTargetDir);
                panel.SetStatusNotification("Created C++ Class in Scripts/: " + PathToUtf8(hppP.stem()));
            }
            ImGui::Separator();
        }

        if (ImGui::MenuItem("Scene (.kitescene)")) finishCreate(ContentBrowserPanel::CreateNewScene(currentDir), "Scene", false);
        if (ImGui::MenuItem("Material Asset (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewMaterial(currentDir), "Material Asset", true);
        if (ImGui::MenuItem("Material Graph (.kiteasset)")) {
            auto p = ContentBrowserPanel::CreateNewMaterialGraph(currentDir);
            if (p.empty()) panel.SetStatusNotification("Could not create Material Graph. See Console.");
            else finishCreate(p, "Material Graph", true, true);
        }
        if (ImGui::MenuItem("Texture Asset (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewTexture(currentDir), "Texture Asset", true);
        if (ImGui::MenuItem("VFX Asset (.kiteasset)")) {
            auto p = ContentBrowserPanel::CreateNewVFXAsset(currentDir);
            if (p.empty()) panel.SetStatusNotification("Could not create VFX asset. See Console.");
            else finishCreate(p, "VFX Asset", true, true);
        }
        if (ImGui::MenuItem("UI Canvas Asset (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewCanvas(currentDir), "UI Canvas Asset", true);
        if (ImGui::MenuItem("3D Mesh Asset (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewMesh(currentDir), "3D Mesh Asset", true);

        if (includeFolder && ImGui::BeginMenu("Animation")) {
            if (ImGui::MenuItem("Animation Clip (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewAnimationClip(currentDir), "Animation Clip", true, true);
            if (ImGui::MenuItem("Animator Controller (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewAnimatorController(currentDir), "Animator Controller", true, true);
            if (ImGui::MenuItem("Retarget Profile (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewRetargetProfile(currentDir), "Retarget Profile", true, true);
            ImGui::EndMenu();
        }

        if (includeFolder) {
            if (ImGui::MenuItem("C++ Script (Header-Only .hpp)")) finishCreate(ContentBrowserPanel::CreateNewScript(scriptTargetDir), "C++ Script", false, true);
            if (ImGui::MenuItem("C++ Class (.hpp + .cpp)")) {
                auto [hppP, cppP] = ContentBrowserPanel::CreateNewClass(scriptTargetDir);
                panel.SetStatusNotification("Created C++ Class: " + PathToUtf8(hppP.stem()) + " (.hpp & .cpp)");
                panel.RefreshThumbnails();
            }
        }

        if (ImGui::MenuItem("Physics Material Asset (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewPhysicsMaterial(currentDir), "Physics Material", false);
        if (ImGui::MenuItem("Terrain Asset (.kiteasset)")) finishCreate(ContentBrowserPanel::CreateNewTerrain(currentDir), "Terrain Asset", false);
        if (ImGui::BeginMenu("Advanced")) {
            if (ImGui::MenuItem("HLSL Shader (.hlsl)")) {
                auto p = ContentBrowserPanel::CreateNewHLSLShader(currentDir);
                finishCreate(p, "HLSL Shader", false);
                if (onOpenHLSL) onOpenHLSL(p);
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Prefab Asset (.kiteasset)")) {
            std::filesystem::path newPrefabPath = MakeUniqueAssetPath(currentDir, "New_Prefab", ".kiteasset");
            if (PrefabSerializer::CreateEmptyPrefab(newPrefabPath, PathToUtf8(newPrefabPath.stem()))) {
                AssetManager::GetOrCreateMetadata(newPrefabPath);
                finishCreate(newPrefabPath, "Prefab", false);
                if (onOpenPrefab) onOpenPrefab(newPrefabPath);
            }
        }
    }

    void DrawContentBrowserAssetContextMenu(ContentBrowserPanel& panel,
                                            const std::filesystem::path& path,
                                            const std::string& filenameStr,
                                            bool isDir) {
        ContentBrowserAccess::SelectedEntry(panel) = path;
        if (!isDir && ContentBrowserAccess::OnSelectAsset(panel)) {
            ContentBrowserAccess::OnSelectAsset(panel)(path);
        }
        const std::string ext = LowerExt(path);
        auto* previewPanel = ContentBrowserAccess::PreviewPanel(panel);
        if (previewPanel && !isDir) {
            const AssetKind dslKind = (ext == ".kiteasset") ? AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) : AssetKind::Unknown;
            if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx" ||
                (ext == ".kiteasset" && (dslKind == AssetKind::Prefab || dslKind == AssetKind::Mesh || dslKind == AssetKind::Material || PrefabSerializer::IsPrefabFile(path)))) {
                previewPanel->SetAsset(path);
            }
        }

        ImGui::TextColored(EditorTheme::AccentPrimaryHover, "%s", filenameStr.c_str());
        if (!isDir) {
            UUID uuid = AssetManager::GetAssetUUID(path);
            ImGui::TextDisabled("UUID: %llu", static_cast<unsigned long long>(static_cast<uint64_t>(uuid)));
        }
        ImGui::Separator();

        if (ext == ".hlsl" && ImGui::MenuItem("Open in HLSL Shader Studio")) {
            if (auto& fn = ContentBrowserAccess::OnOpenHLSLStudio(panel)) fn(path);
        }

        if (ext == ".kitescene") {
            if (ImGui::MenuItem("Open Scene in Viewport")) {
                if (auto& fn = ContentBrowserAccess::OnOpenScene(panel)) {
                    fn(path);
                    panel.SetStatusNotification("Loaded scene: " + filenameStr);
                }
            }
            ImGui::Separator();
        } else if (ext == ".kiteproj") {
            if (ImGui::MenuItem("Open Project")) {
                if (auto& fn = ContentBrowserAccess::OnOpenProject(panel)) {
                    fn(path);
                    panel.SetStatusNotification("Loaded project: " + filenameStr);
                }
            }
            ImGui::Separator();
        } else if (ext == ".kiteasset") {
            const auto assetKind = AssetDSL::PeekAssetKindFromFile(PathToUtf8(path));
            if (assetKind == AssetKind::Canvas) {
                if (ImGui::MenuItem("Open in UI Canvas Designer")) {
                    if (auto& fn = ContentBrowserAccess::OnOpenUICanvas(panel)) fn(path);
                }
                ImGui::Separator();
            } else if (assetKind == AssetKind::ParticleEmitter) {
                if (ImGui::MenuItem("Open in VFX Studio Tab")) {
                    if (auto& fn = ContentBrowserAccess::OnOpenVFX(panel)) fn(path);
                }
                ImGui::Separator();
            } else if (assetKind == AssetKind::Material) {
                const bool isGraph = MaterialGraphSession::InspectMaterialAssetFile(path) == MaterialAssetFormat::Graph;
                if (ImGui::MenuItem(isGraph ? KITE_ICON_PALETTE "  Open in Material Studio Tab"
                                            : KITE_ICON_PALETTE "  Open in Material Studio Tab (Convert to Graph)")) {
                    if (isGraph) {
                        if (auto& fn = ContentBrowserAccess::OnOpenMaterialGraph(panel)) fn(path);
                    } else if (auto& fn = ContentBrowserAccess::OnOpenFlatMaterialInStudio(panel)) {
                        fn(path);
                    }
                }
                if (!isGraph && ImGui::MenuItem("Convert to M_StandardPBR Instance")) {
                    if (auto& fn = ContentBrowserAccess::OnConvertFlatMaterialToInstance(panel)) fn(path);
                }
                if (isGraph && ImGui::MenuItem("Create Material Instance")) {
                    std::string storedRef = PathToUtf8(path);
                    FileSystem::MakeAssetReference(path, storedRef);
                    const auto instPath = ContentBrowserPanel::CreateNewMaterialInstance(
                        path.parent_path(), storedRef, PathToUtf8(path.stem()) + "_Inst");
                    if (!instPath.empty()) {
                        panel.SetStatusNotification("Created Material Instance: " + PathToUtf8(instPath.filename()));
                        panel.RefreshThumbnails();
                        if (auto& fn = ContentBrowserAccess::OnOpenMaterialInstance(panel)) fn(instPath);
                    }
                }
                ImGui::Separator();
            } else if (assetKind == AssetKind::MaterialInstance) {
                if (ImGui::MenuItem(KITE_ICON_PALETTE "  Open in Material Instance Editor")) {
                    if (auto& fn = ContentBrowserAccess::OnOpenMaterialInstance(panel)) fn(path);
                }
                if (ImGui::MenuItem("Create Child Material Instance")) {
                    std::string storedRef = PathToUtf8(path);
                    FileSystem::MakeAssetReference(path, storedRef);
                    const auto instPath = ContentBrowserPanel::CreateNewMaterialInstance(
                        path.parent_path(), storedRef, PathToUtf8(path.stem()) + "_Child");
                    if (!instPath.empty()) {
                        panel.SetStatusNotification("Created Child Instance: " + PathToUtf8(instPath.filename()));
                        panel.RefreshThumbnails();
                        if (auto& fn = ContentBrowserAccess::OnOpenMaterialInstance(panel)) fn(instPath);
                    }
                }
                ImGui::Separator();
            } else if (assetKind == AssetKind::Prefab) {
                if (ImGui::MenuItem("Open in Prefab Studio")) {
                    if (auto& fn = ContentBrowserAccess::OnOpenPrefabStudio(panel)) fn(path);
                }
                if (ImGui::MenuItem("Create Prefab Variant")) {
                    const auto varPath = MakeUniqueAssetPath(path.parent_path(), PathToUtf8(path.stem()) + "_Variant", ".kiteasset");
                    PrefabDocument variantDoc = PrefabComposer::CreateVariantDocument(path, PathToUtf8(varPath.stem()));
                    if (variantDoc.IsValid && PrefabSerializer::SavePrefabDocument(varPath, variantDoc)) {
                        if (!AssetManager::GetAssetDirectory().empty()) AssetManager::GetOrCreateMetadata(varPath);
                        panel.SetStatusNotification("Created Variant: " + PathToUtf8(varPath.filename()));
                        panel.RefreshThumbnails();
                        if (auto& fn = ContentBrowserAccess::OnOpenPrefabStudio(panel)) fn(varPath);
                    }
                }
                if (ImGui::MenuItem("Instantiate into Active Scene")) {
                    if (auto& fn = ContentBrowserAccess::OnInstantiatePrefab(panel)) {
                        fn(path);
                        panel.SetStatusNotification("Spawned Prefab: " + filenameStr);
                    }
                }
                ImGui::Separator();
            } else if (assetKind == AssetKind::Skeleton || assetKind == AssetKind::SkeletalMesh ||
                       assetKind == AssetKind::AnimationClip || assetKind == AssetKind::AnimatorController ||
                       assetKind == AssetKind::AnimationRetargetProfile) {
                if (ImGui::MenuItem(KITE_ICON_FILM "  Open in Animation Studio")) {
                    if (auto& fn = ContentBrowserAccess::OnOpenAnimationStudio(panel)) fn(path);
                }
                ImGui::Separator();
            }
        }

        const bool isExportableMesh =
            (ext == ".kitebin" ||
             (ext == ".kiteasset" && AssetDSL::PeekAssetKindFromFile(PathToUtf8(path)) == AssetKind::Mesh));
        if (isExportableMesh) {
            if (ImGui::MenuItem("Convert to Wavefront OBJ (.obj)")) {
                auto outObj = path.parent_path() / (PathToUtf8(path.stem()) + ".obj");
                if (AssetSerializer::ConvertKiteToOBJ(path, outObj)) {
                    panel.SetStatusNotification("Exported to " + PathToUtf8(outObj.filename()));
                }
            }
            ImGui::Separator();
        } else if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") {
            if (ext != ".obj" && ContentBrowserAccess::OnImportModel(panel)) {
                if (ImGui::MenuItem("Import Skinned Character / Motion...")) {
                    ContentBrowserAccess::OnImportModel(panel)(path);
                }
            }
            if (ImGui::MenuItem("Convert to Kite Mesh (.kiteasset)")) {
                auto outKite = path.parent_path() / (PathToUtf8(path.stem()) + ".kiteasset");
                if (AssetSerializer::AutoConvertModel(path, outKite)) {
                    panel.SetStatusNotification("Converted to " + PathToUtf8(outKite.filename()));
                }
            }
            ImGui::Separator();
        }

        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr") {
            std::filesystem::path descPath = path.parent_path() / (PathToUtf8(path.stem()) + ".kiteasset");
            std::error_code ec;
            if (!std::filesystem::exists(descPath, ec)) {
                if (ImGui::MenuItem("Create Texture Descriptor (.kiteasset)")) {
                    auto desc = TextureDescriptor::CreateFromImageFile(path, FileSystem::GetAssetDirectory());
                    if (TextureDescriptor::Save(PathToUtf8(descPath), desc)) {
                        AssetManager::GetOrCreateMetadata(descPath);
                        if (auto& fn = ContentBrowserAccess::OnSelectAsset(panel)) fn(descPath);
                        panel.SetStatusNotification("Created Texture Descriptor: " + PathToUtf8(descPath.filename()));
                    }
                }
            } else if (ImGui::MenuItem("Edit Texture Descriptor (.kiteasset)")) {
                if (auto& fn = ContentBrowserAccess::OnSelectAsset(panel)) fn(descPath);
            }
            ImGui::Separator();
        }

        if (!isDir && previewPanel) {
            if (ImGui::MenuItem("Inspect in 3D Asset Preview")) previewPanel->SetAsset(path);
            ImGui::Separator();
        }

        if (ImGui::MenuItem("Open in System Explorer")) {
#ifdef _WIN32
            ShellExecuteW(nullptr, L"open", ContentBrowserAccess::CurrentDir(panel).c_str(), nullptr, nullptr, SW_SHOWDEFAULT);
#endif
        }

        if (ImGui::MenuItem("Copy Relative Path")) {
            std::error_code relEc;
            auto rel = std::filesystem::relative(path, ContentBrowserAccess::RootDir(panel), relEc);
            if (!relEc) ImGui::SetClipboardText(PathToUtf8(rel).c_str());
        }
    }

    void DrawContentBrowserBlankContextMenu(ContentBrowserPanel& panel) {
        if (ImGui::BeginMenu("Create")) {
            DrawContentBrowserCreateMenuItems(panel, true, true, true);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Import External Asset")) {
            if (ImGui::MenuItem("3D Model (.fbx / .glb / .gltf / .obj)...")) {
                const std::string picked = FileDialogs::OpenFile(
                    "3D Models (*.fbx;*.glb;*.gltf;*.obj)\0*.fbx;*.glb;*.gltf;*.obj\0All Files (*.*)\0*.*\0");
                if (!picked.empty() && ContentBrowserAccess::OnImportModel(panel)) {
                    ContentBrowserAccess::OnImportModel(panel)(PathFromUtf8(picked));
                }
            }
            if (ImGui::MenuItem("PBR Material Pack (Folder)...")) {
                const std::string pickedDir = FileDialogs::OpenFolder();
                if (!pickedDir.empty() && ContentBrowserAccess::OnImportMaterialPack(panel)) {
                    ContentBrowserAccess::OnImportMaterialPack(panel)(PathFromUtf8(pickedDir));
                }
            }
            if (ImGui::MenuItem("Character / Animation (.fbx / .glb / .gltf)...")) {
                const std::string picked = FileDialogs::OpenFile(
                    "Animation Assets (*.fbx;*.glb;*.gltf)\0*.fbx;*.glb;*.gltf\0All Files (*.*)\0*.*\0");
                if (!picked.empty() && ContentBrowserAccess::OnImportAnimation(panel)) {
                    ContentBrowserAccess::OnImportAnimation(panel)(PathFromUtf8(picked));
                }
            }
            if (ImGui::MenuItem("Media (Audio / Texture / HDRI / IES / LUT / .fga)...")) {
                const std::string picked = FileDialogs::OpenFile(
                    "Media Files (*.wav;*.mp3;*.ogg;*.flac;*.png;*.jpg;*.jpeg;*.tga;*.bmp;*.hdr;*.exr;*.ies;*.cube;*.fga)\0"
                    "*.wav;*.mp3;*.ogg;*.flac;*.png;*.jpg;*.jpeg;*.tga;*.bmp;*.hdr;*.exr;*.ies;*.cube;*.fga\0All Files (*.*)\0*.*\0");
                if (!picked.empty() && ContentBrowserAccess::OnImportMedia(panel)) {
                    ContentBrowserAccess::OnImportMedia(panel)(PathFromUtf8(picked));
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Open in System Explorer")) {
#ifdef _WIN32
            ShellExecuteW(nullptr, L"open", ContentBrowserAccess::CurrentDir(panel).c_str(), nullptr, nullptr, SW_SHOWDEFAULT);
#endif
        }
    }

} // namespace Kite
