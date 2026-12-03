#pragma once
#include <Kite/Export.hpp>
#include <Kite/Project.hpp>
#include <filesystem>
#include <iosfwd>
#include <memory>

namespace Kite {

    class ProjectSerializer {
    public:
        KITE_API ProjectSerializer(std::shared_ptr<Project> project);

        KITE_API std::string SerializeToString() const;
        KITE_API bool Serialize(const std::filesystem::path& filepath);
        KITE_API bool Deserialize(const std::filesystem::path& filepath);

        KITE_API static void AppendRenderSettingsYaml(std::ostream& out, const ProjectRenderSettings& settings);
        KITE_API static void AppendPhysicsSettingsYaml(std::ostream& out, const ProjectPhysicsSettings& settings);

    private:
        std::shared_ptr<Project> m_Project;
    };

}
