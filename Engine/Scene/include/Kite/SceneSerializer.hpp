#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/Scene.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/MeshResourceResolver.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <functional>
#include <vector>
#include <ostream>

namespace Kite {

    struct SceneSerializerContext {
        std::function<void(Entity, const std::string&)> ScriptBinder;
        std::function<void(Entity, std::ostream&)> CustomEntitySerializer;
        std::function<bool(Entity, const std::string&, const std::vector<std::string>&)> CustomSectionDeserializer;
    };

    class SceneSerializer {
    public:
        KITE_API SceneSerializer(Scene* scene, PhysicsScene* physicsScene = nullptr);
        KITE_API SceneSerializer(SceneData* scene, PhysicsScene* physicsScene = nullptr);
        ~SceneSerializer() = default;

        void SetContext(const SceneSerializerContext& context) { m_Context = context; }

        KITE_API bool Serialize(const std::filesystem::path& filepath);
        KITE_API bool SaveCanvasDocuments(std::string& error);
        KITE_API static std::filesystem::path CanvasDocumentPath(Entity entity);
        KITE_API bool Deserialize(const std::filesystem::path& filepath);

        KITE_API std::string SerializeToString();
        KITE_API bool DeserializeFromString(const std::string& data);

    private:
        SceneData* m_Scene = nullptr;
        PhysicsScene* m_PhysicsScene = nullptr;
        SceneSerializerContext m_Context;
        std::string m_ResourceOwnerPath;
    };

}
