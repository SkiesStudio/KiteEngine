#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/UUID.hpp>

namespace Kite {

    const ProjectCookProfileConfig* ProjectConfig::FindCookProfile(std::string_view name) const {
        for (const auto& profile : CookProfiles) {
            if (profile.Name == name) return &profile;
        }
        return nullptr;
    }

    std::shared_ptr<Project> Project::s_ActiveProject;
    std::shared_ptr<Project> Project::GetActive() { return s_ActiveProject; }

    const std::filesystem::path& Project::GetProjectDirectory() {
        if (s_ActiveProject) {
            return s_ActiveProject->m_ProjectDirectory;
        }
        static std::filesystem::path empty;
        return empty;
    }

    std::filesystem::path Project::GetAssetDirectory() {
        if (s_ActiveProject) {
            const auto& configured = s_ActiveProject->m_Config.AssetDirectory;
            return configured.is_absolute() ? configured
                : (s_ActiveProject->m_ProjectDirectory / configured).lexically_normal();
        }
        return FileSystem::GetAssetDirectory();
    }

    std::filesystem::path Project::GetAssetFileSystemPath(const std::filesystem::path& path) {
        return GetAssetDirectory() / path;
    }

    std::filesystem::path Project::GetConfigDirectory() {
        if (s_ActiveProject) {
            return (s_ActiveProject->m_ProjectDirectory / "Config").lexically_normal();
        }
        return {};
    }

    std::filesystem::path Project::GetScriptDirectory() {
        if (s_ActiveProject) {
            const auto& configured = s_ActiveProject->m_Config.ScriptDirectory;
            const auto rel = configured.empty() ? std::filesystem::path("Source") : configured;
            return (rel.is_absolute() ? rel : (s_ActiveProject->m_ProjectDirectory / rel)).lexically_normal();
        }
        return (std::filesystem::current_path() / "Source").lexically_normal();
    }

    std::filesystem::path Project::GetPluginsDirectory() {
        if (s_ActiveProject) {
            return (s_ActiveProject->m_ProjectDirectory / "Plugins").lexically_normal();
        }
        return {};
    }

    std::filesystem::path Project::GetIntermediateDirectory() {
        if (s_ActiveProject) {
            return (s_ActiveProject->m_ProjectDirectory / "Intermediate").lexically_normal();
        }
        return {};
    }

    std::filesystem::path Project::GetScriptIntermediateDirectory() {
        if (s_ActiveProject) {
            return (s_ActiveProject->m_ProjectDirectory / "Intermediate" / "Scripts").lexically_normal();
        }
        return {};
    }

    std::filesystem::path Project::GetSavedDirectory() {
        if (s_ActiveProject) {
            return (s_ActiveProject->m_ProjectDirectory / "Saved").lexically_normal();
        }
        return {};
    }

    void Project::SetActive(std::shared_ptr<Project> project) {
        s_ActiveProject = project;
        if (project) {
            FileSystem::SetAssetDirectory(project->GetAssetDirectory());
            KITE_INFO("Project: Activated project '{0}' (Asset root: '{1}')", 
                project->GetConfig().Name, PathToUtf8(project->GetAssetDirectory()));
        }
    }

    std::shared_ptr<Project> Project::New(const std::filesystem::path& directory) {
        auto project = std::make_shared<Project>();
        project->m_Config.Name = "Untitled Project";
        project->m_Config.AssetDirectory = "Content";
        project->m_Config.ScriptDirectory = "Source";
        project->m_Config.StartScene.clear();
        project->m_ProjectDirectory = std::filesystem::absolute(directory.empty() ? std::filesystem::current_path() : directory);
        return project;
    }

    std::shared_ptr<Project> Project::CreateUntitled() {
        const auto directory = std::filesystem::temp_directory_path() / "KiteEngine" / "UntitledProjects"
            / std::to_string(static_cast<uint64_t>(UUID{}));
        auto project = New(directory);
        std::filesystem::create_directories(directory / project->m_Config.AssetDirectory);
        SetActive(project);
        return project;
    }

    std::shared_ptr<Project> Project::Load(const std::filesystem::path& path) {
        auto project = std::make_shared<Project>();
        ProjectSerializer serializer(project);
        if (serializer.Deserialize(std::filesystem::absolute(path))) {
            SetActive(project);
            return project;
        }
        return nullptr;
    }

    bool Project::SaveActive(const std::filesystem::path& path) {
        if (!s_ActiveProject) {
            KITE_WARN("Project: Cannot save project - no active project!");
            return false;
        }
        const auto target = std::filesystem::absolute(path);
        const auto oldAssets = GetAssetDirectory();
        const auto newAssets = s_ActiveProject->m_Config.AssetDirectory.is_absolute()
            ? oldAssets : target.parent_path() / s_ActiveProject->m_Config.AssetDirectory;
        const auto oldPlugins = s_ActiveProject->m_ProjectDirectory / "Plugins";
        const auto newPlugins = target.parent_path() / "Plugins";
        if (oldPlugins.lexically_normal() != newPlugins.lexically_normal() && std::filesystem::exists(oldPlugins)) {
            const auto relativeDestination = std::filesystem::weakly_canonical(newPlugins)
                .lexically_relative(std::filesystem::weakly_canonical(oldPlugins));
            if ((!relativeDestination.empty() && *relativeDestination.begin() != "..") ||
                (std::filesystem::exists(newPlugins) && !std::filesystem::is_empty(newPlugins))) {
                KITE_WARN("Project: Save As requires an empty plugin destination outside its source tree"); return false;
            }
        }
        const auto oldScripts = GetScriptDirectory();
        const auto scriptRel = s_ActiveProject->m_Config.ScriptDirectory.empty()
            ? std::filesystem::path("Source") : s_ActiveProject->m_Config.ScriptDirectory;
        const auto newScripts = scriptRel.is_absolute() ? oldScripts : (target.parent_path() / scriptRel);
        if (oldScripts.lexically_normal() != newScripts.lexically_normal() && std::filesystem::exists(oldScripts)) {
            const auto relativeDestination = std::filesystem::weakly_canonical(newScripts)
                .lexically_relative(std::filesystem::weakly_canonical(oldScripts));
            if (!relativeDestination.empty() && *relativeDestination.begin() != "..") {
                KITE_WARN("Project: Save As cannot copy scripts into their own subtree: {0}", PathToUtf8(newScripts));
                return false;
            }
            if (std::filesystem::exists(newScripts) && !std::filesystem::is_empty(newScripts)) {
                KITE_WARN("Project: Save As requires an empty destination script directory: {0}", PathToUtf8(newScripts));
                return false;
            }
        }
        const auto oldConfig = s_ActiveProject->m_ProjectDirectory / "Config";
        const auto newConfig = target.parent_path() / "Config";
        if (oldConfig.lexically_normal() != newConfig.lexically_normal() && std::filesystem::exists(oldConfig)) {
            const auto relativeDestination = std::filesystem::weakly_canonical(newConfig)
                .lexically_relative(std::filesystem::weakly_canonical(oldConfig));
            if ((!relativeDestination.empty() && *relativeDestination.begin() != "..") ||
                (std::filesystem::exists(newConfig) && !std::filesystem::is_empty(newConfig))) {
                KITE_WARN("Project: Save As requires an empty Config destination outside its source tree");
                return false;
            }
        }
        std::error_code error;
        if (oldAssets.lexically_normal() != newAssets.lexically_normal() && std::filesystem::exists(oldAssets)) {
            const auto relativeDestination = std::filesystem::weakly_canonical(newAssets)
                .lexically_relative(std::filesystem::weakly_canonical(oldAssets));
            if (!relativeDestination.empty() && *relativeDestination.begin() != "..") {
                KITE_WARN("Project: Save As cannot copy assets into their own subtree: {0}", PathToUtf8(newAssets));
                return false;
            }
            if (std::filesystem::exists(newAssets) && !std::filesystem::is_empty(newAssets)) {
                KITE_WARN("Project: Save As requires an empty destination asset directory: {0}", PathToUtf8(newAssets));
                return false;
            }
            std::filesystem::create_directories(newAssets.parent_path(), error);
            std::filesystem::copy(oldAssets, newAssets, std::filesystem::copy_options::recursive, error);
            if (error) {
                KITE_ERROR("Project: Failed to preserve assets on Save As: {0}", error.message());
                return false;
            }
        }
        if (oldPlugins.lexically_normal() != newPlugins.lexically_normal() && std::filesystem::exists(oldPlugins)) {
            std::filesystem::create_directories(newPlugins.parent_path(), error);
            std::filesystem::copy(oldPlugins, newPlugins, std::filesystem::copy_options::recursive, error);
            if (error) { KITE_ERROR("Project: Failed to preserve project plugins on Save As: {0}", error.message()); return false; }
        }
        if (oldScripts.lexically_normal() != newScripts.lexically_normal() && std::filesystem::exists(oldScripts)) {
            std::filesystem::create_directories(newScripts.parent_path(), error);
            std::filesystem::copy(oldScripts, newScripts, std::filesystem::copy_options::recursive, error);
            if (error) { KITE_ERROR("Project: Failed to preserve project scripts on Save As: {0}", error.message()); return false; }
        }
        if (oldConfig.lexically_normal() != newConfig.lexically_normal() && std::filesystem::exists(oldConfig)) {
            std::filesystem::create_directories(newConfig.parent_path(), error);
            std::filesystem::copy(oldConfig, newConfig, std::filesystem::copy_options::recursive, error);
            if (error) { KITE_ERROR("Project: Failed to preserve project Config on Save As: {0}", error.message()); return false; }
        }
        ProjectSerializer serializer(s_ActiveProject);
        if (serializer.Serialize(target)) {
            s_ActiveProject->m_ProjectDirectory = target.parent_path();
            FileSystem::SetAssetDirectory(GetAssetDirectory());
            return true;
        }
        return false;
    }

}
