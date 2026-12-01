#pragma once
#include <Kite/Project.hpp>
#include <filesystem>
#include <iosfwd>
#include <memory>

namespace Kite {

    class ProjectSerializer {
    public:
        ProjectSerializer(std::shared_ptr<Project> project);

        std::string SerializeToString() const;
        bool Serialize(const std::filesystem::path& filepath);
        bool Deserialize(const std::filesystem::path& filepath);

        static void AppendRenderSettingsYaml(std::ostream& out, const ProjectRenderSettings& settings);
        static void AppendPhysicsSettingsYaml(std::ostream& out, const ProjectPhysicsSettings& settings);

    private:
        std::shared_ptr<Project> m_Project;
    };

}
