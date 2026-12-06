#include "EditorLayer.hpp"
#include "PluginSDKConfig.hpp"
#include "EditorStartupConfig.hpp"
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/Application.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/PlatformUtils.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/Log.hpp>
#include <Kite/ScriptCompiler.hpp>
#include <set>
#include <windows.h>
#include <Kite/UIComponents.hpp>

Kite::PluginSessionEnvironment Kite::GetPluginSessionEnvironment() {
    return {KITE_ENGINE_PLUGIN_ROOT, KITE_PLUGIN_SDK_DIRECTORY, GetRuntimeBuildRequest().CMake,
        KITE_PLUGIN_BUILD_CONFIGURATION, KITE_PLUGIN_SDK_FINGERPRINT, KITE_PLUGIN_TOOLCHAIN_FINGERPRINT,
        KITE_PLUGIN_CMAKE_GENERATOR, KITE_PLUGIN_CMAKE_TOOLSET, KITE_PLUGIN_CMAKE_INSTANCE};
}

bool Kite::InspectEditorAssetDependencies(const std::filesystem::path& path,
                                          AssetDependencyClosure& outClosure,
                                          std::string& outError) {
    if (AssetDSL::PeekAssetKindFromFile(path) != AssetKind::ParticleEmitter) {
        return true;
    }
    ParticleEffectDefinition def;
    uint64_t identityUUID = 0;
    std::vector<VFXDiagnostic> diags;
    if (!VFXAssetCodec::LoadFromFile(PathToUtf8(path), def, &identityUUID, &diags, false)) {
        for (const auto& d : diags) {
            if (!outError.empty()) outError += "; ";
            outError += d.Message;
        }
        if (outError.empty()) outError = "Failed loading VFX asset for dependency closure";
        return false;
    }
    const auto deps = VFXAssetCodec::EnumerateVFXDependencies(def);
    for (const auto& dep : deps) {
        if (dep.Path.empty()) continue;
        if (dep.Role == VFXDependencyRole::RequiredForRuntime) {
            outClosure.RequiredRuntimeRefs.push_back(dep.Path);
        } else {
            outClosure.EditorOnlyRefs.push_back(dep.Path);
        }
    }
    return true;
}

bool EditorLayer::WorkFrozen() const {
    return m_Closing || m_DocumentGuard.IsPending() || m_PluginRestart.IsWaiting() ||
        (m_PluginSession && m_PluginSession->IsBuilding()) || IsExportActive();
}
bool EditorLayer::CheckDocuments(std::string action, std::string title, std::function<void()> continuation, std::string document) {
    if (m_Attaching) return true;
    if (m_Closing || m_PluginRestart.IsWaiting() || IsExportActive() ||
        (m_PluginSession && m_PluginSession->IsBuilding())) return false;
    // Invalidate mutation-capable completion work before capturing documents.
    m_CompileOwner.Invalidate(); Kite::ScriptCompiler::Get().Cancel(); Kite::ScriptCompiler::Get().WaitForCompletion(); m_CompileOwner.Reset();
    if (m_PluginSession) m_PluginSession->Quiesce();
    return m_DocumentGuard.Check(std::move(action), std::move(title), std::move(continuation), std::move(document));
}
std::string EditorLayer::SerializeEditorScene() const {
    if (!m_EditorScene) return {};
    Kite::SceneSerializer serializer(m_EditorScene.get(), EditorPhysics());
    serializer.SetContext(m_SerializerContext);
    auto text = serializer.SerializeToString();
    if (text.empty()) throw std::runtime_error("Could not capture the scene document; plugin serialization failed");
    return text;
}
std::vector<Kite::GuardedDocument> EditorLayer::CollectDocuments() {
    using namespace Kite;
    std::vector<GuardedDocument> documents;
    documents.push_back({"prefab", "Prefab", m_PrefabStudioPanel.GetCurrentAsset(),
        [this] { return m_PrefabStudioPanel.IsDirty(); },
        [this](std::string&) { return m_PrefabStudioPanel.SaveDocument(); },
        [this](std::string&) { m_PrefabStudioPanel.DiscardChanges(); return !m_PrefabStudioPanel.IsDirty(); }});
    documents.push_back({"hlsl", "HLSL source", m_HLSLStudioPanel.GetCurrentFilePath(),
        [this] { return m_HLSLStudioPanel.IsDirty(); },
        [this](std::string&) { return m_HLSLStudioPanel.SaveFile(); },
        [this](std::string&) { m_HLSLStudioPanel.DiscardChanges(); return true; }});
    if (m_MaterialInstancePanel.IsLoaded()) {
        documents.push_back({"material-instance", "Material Instance",
            m_MaterialInstancePanel.CurrentPath().value_or(std::filesystem::path{}),
            [this] { return m_MaterialInstancePanel.IsDirty(); },
            [this](std::string& err) { return m_MaterialInstancePanel.Save(&err); },
            [this](std::string&) { m_MaterialInstancePanel.Clear(); return true; }});
    }
    for (const auto& tab : m_WorkspaceTabs) {
        const uint64_t tabID = tab.TabID;
        if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel) {
            const std::string tabTitle = GetWorkspaceTabTitle(tab);
            const auto addAnimSubDoc = [&](const char* subKey,
                                           const char* subLabel,
                                           const std::string& rawPath,
                                           auto isDirtyFn,
                                           auto saveFn,
                                           auto saveAsFn,
                                           auto discardFn) {
                const std::string docId = "animation-studio/" + std::to_string(tabID) + "/" + subKey;
                const std::string fullLabel = "Animation Studio (" + tabTitle + " - " + subLabel + ")";
                documents.push_back({docId, fullLabel, PathFromUtf8(rawPath),
                    [this, tabID, isDirtyFn] {
                        const auto* t = FindWorkspaceTab(tabID);
                        return t != nullptr && t->AnimationPanel && (t->AnimationPanel.get()->*isDirtyFn)();
                    },
                    [this, tabID, saveFn, saveAsFn](std::string& err) {
                        auto* t = FindWorkspaceTab(tabID);
                        if (!t || !t->AnimationPanel) return true;
                        if (t->AnimationPanel->ClipDocument().GetFilePath().empty() &&
                            saveFn == &Kite::AnimationStudioPanel::SaveClipDocument) {
                            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                            auto savePath = FileDialogs::SaveFile("Animation Clip (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
                            return !savePath.empty() && (t->AnimationPanel.get()->*saveAsFn)(PathFromUtf8(savePath), &err);
                        }
                        if (t->AnimationPanel->ControllerDocument().GetFilePath().empty() &&
                            saveFn == &Kite::AnimationStudioPanel::SaveControllerDocument) {
                            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                            auto savePath = FileDialogs::SaveFile("Animator Controller (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
                            return !savePath.empty() && (t->AnimationPanel.get()->*saveAsFn)(PathFromUtf8(savePath), &err);
                        }
                        if (t->AnimationPanel->RetargetDocument().GetFilePath().empty() &&
                            saveFn == &Kite::AnimationStudioPanel::SaveRetargetDocument) {
                            const auto root = PathToUtf8(FileSystem::GetAssetDirectory());
                            auto savePath = FileDialogs::SaveFile("Retarget Profile (*.kiteasset)\0*.kiteasset\0", root.c_str(), "kiteasset");
                            return !savePath.empty() && (t->AnimationPanel.get()->*saveAsFn)(PathFromUtf8(savePath), &err);
                        }
                        return (t->AnimationPanel.get()->*saveFn)(&err);
                    },
                    [this, tabID, discardFn](std::string& err) {
                        auto* t = FindWorkspaceTab(tabID);
                        return t == nullptr || !t->AnimationPanel || (t->AnimationPanel.get()->*discardFn)(&err);
                    }});
            };
            addAnimSubDoc("clip", "Clip", tab.AnimationPanel->ClipDocument().GetFilePath(),
                &Kite::AnimationStudioPanel::IsClipDirty,
                &Kite::AnimationStudioPanel::SaveClipDocument,
                &Kite::AnimationStudioPanel::SaveClipDocumentAs,
                &Kite::AnimationStudioPanel::DiscardClipChanges);
            addAnimSubDoc("controller", "Controller", tab.AnimationPanel->ControllerDocument().GetFilePath(),
                &Kite::AnimationStudioPanel::IsControllerDirty,
                &Kite::AnimationStudioPanel::SaveControllerDocument,
                &Kite::AnimationStudioPanel::SaveControllerDocumentAs,
                &Kite::AnimationStudioPanel::DiscardControllerChanges);
            addAnimSubDoc("retarget", "Retarget", tab.AnimationPanel->RetargetDocument().GetFilePath(),
                &Kite::AnimationStudioPanel::IsRetargetDirty,
                &Kite::AnimationStudioPanel::SaveRetargetDocument,
                &Kite::AnimationStudioPanel::SaveRetargetDocumentAs,
                &Kite::AnimationStudioPanel::DiscardRetargetChanges);
            continue;
        }
        std::string keyPrefix = "material-graph";
        std::string domainLabel = "Material Graph";
        if (tab.Kind == WorkspaceTabKind::CanvasStudio) {
            keyPrefix = "canvas-studio";
            domainLabel = "UI Canvas";
        } else if (tab.Kind == WorkspaceTabKind::VFX) {
            keyPrefix = "vfx-studio";
            domainLabel = "VFX Studio";
        }
        const std::string label = domainLabel + " (" + GetWorkspaceTabTitle(tab) + ")";
        documents.push_back({keyPrefix + "/" + std::to_string(tabID), label,
            GetWorkspaceTabPath(tab).value_or(std::filesystem::path{}),
            [this, tabID] {
                const auto* t = FindWorkspaceTab(tabID);
                return t != nullptr && IsWorkspaceTabDirty(*t);
            },
            [this, tabID](std::string& err) {
                auto* t = FindWorkspaceTab(tabID);
                return t == nullptr || SaveWorkspaceTab(*t, err);
            },
            [this, tabID](std::string& err) {
                auto* t = FindWorkspaceTab(tabID);
                return t == nullptr || DiscardWorkspaceTab(*t, err);
            }});
    }
    std::set<UIDocument*> seen;
    if (m_EditorScene) for (auto id : m_EditorScene->GetRegistry().view<UICanvasComponent>()) {
        auto& canvas = m_EditorScene->GetRegistry().get<UICanvasComponent>(id);
        auto document = canvas.Document;
        if (!document || !seen.insert(document.get()).second) continue;
        const bool newDocument = document->GetFilePath().empty() && canvas.AssetPath.empty();
        const auto path = SceneSerializer::CanvasDocumentPath(Entity{id, m_EditorScene.get()});
        const auto scene = m_EditorScene;
        documents.push_back({"canvas/" + std::to_string(static_cast<std::uint32_t>(id)), "Scene UI Canvas", path,
            [document] { return document->IsDirty(); },
            [document, path, scene, id](std::string& error) {
                std::string reference;
                if (!FileSystem::MakeAssetReference(path, reference)) { error = "UI document must be inside the active asset root"; return false; }
                if (!scene->GetRegistry().valid(id) || !scene->GetRegistry().all_of<UICanvasComponent>(id)) return false;
                std::filesystem::create_directories(path.parent_path());
                if (!document->SaveToFile(PathToUtf8(path))) return false;
                scene->GetRegistry().get<UICanvasComponent>(id).AssetPath = reference; return true;
            }, [document, path, newDocument](std::string& error) {
                if (newDocument) { *document = UIDocument{}; return true; }
                return document->LoadFromFile(PathToUtf8(path));
            }});
    }
    // Last: saving private documents may update references in this scene.
    documents.push_back({"scene", "Scene", m_CurrentScenePath,
        [this] { return SerializeEditorScene() != m_SceneSavedData; },
        [this](std::string&) { return SaveScene(); },
        [this](std::string& error) {
            if (!m_EditorScene) return true;
            m_SceneHierarchyPanel.SetSelectedEntity({});
            Kite::SceneSerializer serializer(m_EditorScene.get(), EditorPhysics());
            serializer.SetContext(m_SerializerContext);
            if (!serializer.DeserializeFromString(m_SceneSavedData)) { error = "Could not restore the saved scene"; return false; }
            m_SceneSavedData = SerializeEditorScene();
            m_SceneHistory.Clear();
            m_SceneHistory.MarkSaved();
            return true;
        }});
    return documents;
}
void EditorLayer::RenderDocumentDecision() {
    if (!m_DocumentGuard.IsPending()) return;
    ImGui::OpenPopup("Unsaved documents###PluginDocumentDecision");
    if (ImGui::BeginPopupModal("Unsaved documents###PluginDocumentDecision", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s", m_DocumentGuard.Title().c_str());
        for (const auto& document : m_DocumentGuard.Documents()) if (document.IsDirty()) ImGui::BulletText("%s", document.Label.c_str());
        if (!m_DocumentGuard.Error().empty()) ImGui::TextWrapped("%s", m_DocumentGuard.Error().c_str());
        if (ImGui::Button("Save all")) {
            m_DocumentGuard.Resolve(Kite::DocumentGuard::Choice::Save);
            if (!m_DocumentGuard.IsPending()) ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard edits")) {
            m_DocumentGuard.Resolve(Kite::DocumentGuard::Choice::Discard);
            if (!m_DocumentGuard.IsPending()) ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { m_DocumentGuard.Resolve(Kite::DocumentGuard::Choice::Cancel); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
}
void EditorLayer::RefreshPluginPanel(bool preserveDraft) {
    if (!m_PluginSession) return;
    m_PluginSession->Refresh();
    m_PluginsPanel.SetCatalog(m_PluginSession->Catalog(), preserveDraft);
    m_PluginsPanel.SetActiveIds(m_PluginSession->ActiveIds());
    m_PluginsPanel.SetExternalError(m_PluginSession->Error());
    m_PluginsPanel.SetNeedsRestart(m_PluginSession->ActiveFingerprint() != m_PluginSession->DesiredPlan().Fingerprint || m_PluginSession->IsSafeMode());
}
void EditorLayer::BuildSelectedPlugins() {
    if (m_SceneState != SceneState::Edit || !m_PluginSession) return;
    if (!CheckDocuments("build-plugins", "Save or discard edits before building plugins.", [this] { BuildSelectedPlugins(); })) return;
    if (!m_PluginSession->BeginBuild()) m_PluginsPanel.SetExternalError(m_PluginSession->Error());
}
void EditorLayer::StartExportGame() {
    using namespace Kite;
    if (m_SceneState != SceneState::Edit || IsExportActive() ||
        !CheckDocuments("export-game", "Save or discard document edits before exporting.", [this] { StartExportGame(); })) return;
    if (m_CurrentProjectPath.empty()) { m_ExportStatusMessage = "Save Project As before exporting"; return; }
    CookSettings settings;
    settings.ProjectPath = m_CurrentProjectPath; settings.AssetDirectory = Project::GetAssetDirectory();
    settings.OutputDirectory = PathFromUtf8(m_ExportDirectoryBuffer); settings.BakeMeshesToBinary = m_ExportBakeMeshes;
    settings.IncludeShaders = m_ExportIncludeShaders; settings.CopyExecutables = m_ExportCopyExecutables;
    settings.Profile = (m_ExportProfileIndex == 1) ? CookProfile::Shipping : CookProfile::Development;
    settings.EnginePluginRoot = GetPluginSessionEnvironment().EnginePlugins;
    settings.RunAssetLintPreflight = false; // Validated synchronously on the UI thread below before async dispatch.
    m_LastExportLintReport = AssetLintReport{};
    const auto runUiPreflight = [this, profile = settings.Profile, enginePlugins = settings.EnginePluginRoot](std::string& error) {
        if (!m_PluginSession || !m_PluginSession->MatchesDesired()) { error = "Build and restart to activate Desired plugins before exporting"; return false; }
        std::vector<std::string> errors;
        if (m_EditorScene && !m_EditorScene->ExtensionsReady(errors)) { error = errors.empty() ? "Scene plugin data is not ready" : errors.front(); return false; }
        if (!SceneUISystem::ValidateProjectCanvasAssets(Project::GetAssetDirectory(), error)) { return false; }
        AssetLintOptions lintOpts;
        lintOpts.ProfileName = (profile == CookProfile::Shipping) ? "Shipping" : "Development";
        lintOpts.GraphOptions.EnginePluginRoot = enginePlugins;
        if (!AssetLinter::RunExportPreflight(m_CurrentProjectPath, lintOpts, error, &m_LastExportLintReport)) {
            return false;
        }
        return true;
    };
    settings.ValidatePluginDocument = ValidatePluginAssetDocument;
    settings.InspectAssetDependencies = InspectEditorAssetDependencies;
    m_ExportStatusSuccess = false; m_ExportLastOutputDir.clear();
    if (!runUiPreflight(m_ExportStatusMessage)) return;
    auto request = GetRuntimeBuildRequest(); request.ProjectPath = m_CurrentProjectPath;
    request.Configuration = (settings.Profile == CookProfile::Shipping) ? "Release" : "Debug";
    if (!FreezeRuntimeBuildRequest(request, m_ExportStatusMessage)) return;
    if (!ValidateRuntimeBuildDocuments(request, settings.ValidatePluginDocument, m_ExportStatusMessage)) return;
    settings.OutputDirectory = std::filesystem::absolute(settings.OutputDirectory.is_absolute() ? settings.OutputDirectory : m_CurrentProjectPath.parent_path() / settings.OutputDirectory);
    if (settings.CopyExecutables) {
        m_PendingExportSettings = settings; m_RuntimeBuildCancel = std::make_shared<std::atomic_bool>(false);
        try {
            m_RuntimeBuildFuture = std::async(std::launch::async, [request, cancel = m_RuntimeBuildCancel] { return BuildRuntime(request, *cancel); });
            m_ExportStatusMessage = "Building standalone player... Export starts after the build succeeds.";
        } catch (const std::exception& error) { m_ExportStatusMessage = error.what(); }
    } else if (BindRuntimeCook(request, settings, m_ExportStatusMessage)) FinishExportGame(settings);
}
void EditorLayer::OpenPrefabDocument(const std::filesystem::path& path) {
    if (!CheckDocuments("open-prefab", "Save or discard Prefab edits before opening another file.", [this, path] { OpenPrefabDocument(path); }, "prefab")) return;
    m_PrefabStudioPanel.SetPrefab(path); m_ShowPrefabStudio = true;
}
void EditorLayer::OpenShaderDocument(const std::filesystem::path& path) {
    if (!CheckDocuments("open-hlsl", "Save or discard shader edits before opening another file.", [this, path] { OpenShaderDocument(path); }, "hlsl")) return;
    m_HLSLStudioPanel.OpenFile(path); m_ShowHLSLStudio = true; m_HLSLStudioPanel.SetOpen(true); m_HLSLStudioPanel.Focus();
}
void EditorLayer::OpenMaterialInstanceDocument(const std::filesystem::path& path) {
    if (m_MaterialInstancePanel.OpenFile(path)) {
        m_ShowMaterialInstanceEditor = true;
        m_MaterialInstancePanel.SetOpen(true);
    }
}
void EditorLayer::OpenVFXDocument(const std::filesystem::path& path) {
    const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    if (auto* existing = FindWorkspaceTabByPath(WorkspaceTabKind::VFX, resolved); existing && existing->VFXPanel) {
        m_ActiveWorkspaceTabID = existing->TabID;
        m_LastActiveStudioTabID = existing->TabID;
        existing->VFXPanel->SetSceneContext(m_Scene.get());
        existing->VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
        return;
    }
    WorkspaceTab& targetTab = AcquireTargetVFXStudioTab();
    if (targetTab.VFXPanel) {
        targetTab.VFXPanel->OpenDocument(Kite::PathToUtf8(resolved));
    }
}
bool EditorLayer::OpenVFXAssetForCapture(const std::filesystem::path& path) {
    const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    if (!std::filesystem::exists(resolved)) return false;
    if (auto* existing = FindWorkspaceTabByPath(WorkspaceTabKind::VFX, resolved); existing && existing->VFXPanel) {
        m_ActiveWorkspaceTabID = existing->TabID;
        m_LastActiveStudioTabID = existing->TabID;
        existing->VFXPanel->SetSceneContext(m_Scene.get());
        existing->VFXPanel->SetPhysicsScene(m_PhysicsScene.get());
        return true;
    }
    WorkspaceTab& targetTab = AcquireTargetVFXStudioTab();
    return targetTab.VFXPanel && targetTab.VFXPanel->OpenDocument(Kite::PathToUtf8(resolved));
}
bool EditorLayer::OpenMaterialGraphResolved(const std::filesystem::path& resolved) {
    if (auto* existing = FindWorkspaceTabByPath(WorkspaceTabKind::MaterialGraph, resolved)) {
        m_ActiveWorkspaceTabID = existing->TabID;
        m_LastActiveStudioTabID = existing->TabID;
        return true;
    }

    WorkspaceTab& targetTab = AcquireTargetMaterialGraphTab();
    return targetTab.MaterialPanel->OpenDocument(resolved);
}
void EditorLayer::OpenMaterialGraphDocument(const std::filesystem::path& path) {
    const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    (void)OpenMaterialGraphResolved(resolved);
}
void EditorLayer::OpenAnimationDocument(const std::filesystem::path& path) {
    const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    if (auto* exact = FindWorkspaceTabByPath(WorkspaceTabKind::Animation, resolved); exact && exact->AnimationPanel) {
        m_ActiveWorkspaceTabID = exact->TabID;
        m_LastActiveStudioTabID = exact->TabID;
        exact->AnimationPanel->OpenAsset(resolved);
        return;
    }
    const auto assetKind = Kite::AssetDSL::PeekAssetKindFromFile(Kite::PathToUtf8(resolved));
    if (auto* compat = FindCompatibleAnimationTab(resolved); compat && compat->AnimationPanel) {
        const uint64_t tabID = compat->TabID;
        std::string subKey;
        std::string subLabel;
        if (assetKind == Kite::AssetKind::AnimationClip && compat->AnimationPanel->IsClipDirty()) {
            subKey = "clip";
            subLabel = "Animation Clip";
        } else if (assetKind == Kite::AssetKind::AnimatorController && compat->AnimationPanel->IsControllerDirty()) {
            subKey = "controller";
            subLabel = "Animator Controller";
        } else if (assetKind == Kite::AssetKind::AnimationRetargetProfile && compat->AnimationPanel->IsRetargetDirty()) {
            subKey = "retarget";
            subLabel = "Retarget Profile";
        }
        if (!subKey.empty()) {
            const std::string docId = "animation-studio/" + std::to_string(tabID) + "/" + subKey;
            if (!CheckDocuments("open-animation-subdoc",
                    "Save or discard " + subLabel + " edits before opening another asset in this tab.",
                    [this, resolved] { OpenAnimationDocument(resolved); },
                    docId)) {
                return;
            }
        }
        m_ActiveWorkspaceTabID = tabID;
        m_LastActiveStudioTabID = tabID;
        compat->AnimationPanel->OpenAsset(resolved);
        return;
    }
    WorkspaceTab& targetTab = AcquireTargetAnimationStudioTab();
    if (targetTab.AnimationPanel) {
        targetTab.AnimationPanel->OpenAsset(resolved);
    }
}
bool EditorLayer::OpenMaterialGraphAssetForCapture(const std::filesystem::path& path) {
    const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    if (!std::filesystem::exists(resolved)) return false;
    return OpenMaterialGraphResolved(resolved);
}
bool EditorLayer::OpenAnimationAssetForCapture(const std::filesystem::path& path) {
    const auto resolved = path.is_absolute() ? path : Kite::FileSystem::ResolveAssetPath(path);
    if (!std::filesystem::exists(resolved)) return false;
    OpenAnimationDocument(resolved);
    return true;
}
void EditorLayer::RequestClose() {
    if (m_PluginRestart.IsWaiting()) m_PluginRestart.Cancel();
    if (m_PluginSession && m_PluginSession->IsBuilding()) { m_PluginSession->CancelBuild(); m_CloseAfterWork = true; return; }
    if (IsExportActive()) {
        if (m_RuntimeBuildCancel) *m_RuntimeBuildCancel = true;
        if (m_ExportCookCancel) *m_ExportCookCancel = true;
        m_CloseAfterWork = true;
        return;
    }
    if (!CheckDocuments("close-editor", "Save or discard edits before closing the Editor.", [this] { RequestClose(); })) return;
    m_Closing = true; Kite::Application::Get().Close();
}
void EditorLayer::RelocateCleanDocuments(const std::filesystem::path& oldAssets, const std::filesystem::path& newAssets) {
    if (oldAssets == newAssets) return;
    const auto rebase = [&](const std::filesystem::path& path) {
        if (path.empty()) return path;
        const auto relative = std::filesystem::weakly_canonical(path).lexically_relative(std::filesystem::weakly_canonical(oldAssets));
        return relative.empty() || relative.is_absolute() || *relative.begin() == ".." ? path : newAssets / relative;
    };
    if (m_EditorScene) for (auto id : m_EditorScene->GetRegistry().view<Kite::UICanvasComponent>()) {
        auto document = m_EditorScene->GetRegistry().get<Kite::UICanvasComponent>(id).Document;
        if (document) document->SetFilePath(Kite::PathToUtf8(rebase(Kite::PathFromUtf8(document->GetFilePath()))));
    }
    m_HLSLStudioPanel.RelocateCleanDocument(rebase(m_HLSLStudioPanel.GetCurrentFilePath()));
    m_PrefabStudioPanel.RelocateCleanDocument(rebase(m_PrefabStudioPanel.GetCurrentAsset()));
    for (auto& tab : m_WorkspaceTabs) {
        if (tab.Kind == WorkspaceTabKind::Animation && tab.AnimationPanel) {
            tab.AnimationPanel->RelocateCleanDocuments(oldAssets, newAssets);
        } else if (const auto path = GetWorkspaceTabPath(tab); path.has_value() && !path->empty()) {
            RelocateCleanWorkspaceTab(tab, rebase(*path));
        }
    }
}
void EditorLayer::LaunchProjectRestart(const std::filesystem::path& path, const std::string& backend) {
    using namespace Kite;
    if (m_SceneState != SceneState::Edit) { m_PluginsPanel.SetExternalError("Stop simulation before restarting the Editor"); return; }
    if (!CheckDocuments("restart-editor", "Save or discard edits before restarting the Editor.", [this, path, backend] { LaunchProjectRestart(path, backend); })) return;
    try {
        if (path.empty()) { m_PluginsPanel.SetExternalError("Save Project As before restarting the Editor"); return; }
        // Inspect the target without changing the canonical active Project.
        auto target = std::make_shared<Project>(); ProjectSerializer serializer(target);
        if (!serializer.Deserialize(path)) { m_PluginsPanel.SetExternalError("Could not read target project"); return; }
        auto environment = GetPluginSessionEnvironment();
        Plugin::DiscoveryOptions options;
        options.Roots = {environment.EnginePlugins, target->GetProjectDirectoryPath() / "Plugins"};
        options.ProjectRoots = {target->GetProjectDirectoryPath() / "Plugins"};
        auto catalog = Plugin::Discover(options);
        auto plan = Plugin::CreateBuildPlan(Plugin::Resolve(catalog, target->GetConfig().SelectedPlugins, Plugin::ProductKind::Editor),
            Plugin::ProductKind::Editor, environment.Configuration, environment.SdkFingerprint, environment.ToolchainFingerprint);
        PluginBuildRequest request; request.ProjectDirectory = target->GetProjectDirectoryPath(); request.Plan = plan;
        std::atomic_bool cancel{false}; auto built = BuildPlugins(request, cancel);
        // A retry clears only closed recovery markers; the live parent is retained.
        if (m_PluginSession && path == m_CurrentProjectPath && !m_PluginSession->ClearAbandonedSessions()) {
            m_PluginsPanel.SetExternalError("Could not clear abandoned plugin session markers"); return;
        }
        std::wstring executable(32768, L'\0'); const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!length || length >= executable.size()) throw std::runtime_error("Could not locate this Editor executable");
        executable.resize(length);
        const auto wideBackend = PathFromUtf8("--rhi=" + backend).wstring();
        std::vector<std::wstring> args{
            L"--project=" + std::filesystem::absolute(path).wstring(),
            wideBackend,
            L"--expected-plugin-plan=" + PathFromUtf8(plan.Fingerprint).wstring()
        };
        std::chrono::milliseconds restartTimeout = std::chrono::seconds(90);
        const char* busyMsg = "Waiting for the new Editor to acknowledge startup...";
        if (built.Success) {
            PluginRestartSnapshot snapshot; std::vector<std::string> modules;
            for (const auto& artifact : plan.Artifacts) if (artifact.Kind != Plugin::ModuleKind::Content) modules.push_back(artifact.ModuleName);
            std::string snapshotError;
            if (!CapturePluginRestartSnapshot(built.GenerationDirectory, modules, snapshot, snapshotError)) {
                m_PluginsPanel.SetExternalError(snapshotError); return;
            }
            args.push_back(L"--expected-plugin-generation=" + (snapshot.Generation.empty() ? L"none" : snapshot.Generation.wstring()));
            args.push_back(L"--expected-plugin-receipts=" + PathFromUtf8(snapshot.ReceiptSet).wstring());
        } else {
            args.push_back(L"--auto-build-plugins");
            restartTimeout = std::chrono::seconds(300);
            busyMsg = "Restarting Editor to build and activate plugins...";
        }
        std::string error;
        if (!m_PluginRestart.Launch(executable, std::move(args), error, restartTimeout))
            m_PluginsPanel.SetExternalError(error);
        else m_PluginsPanel.SetBusy(true, busyMsg);
    } catch (const std::exception& error) { m_PluginsPanel.SetExternalError(error.what()); }
}
