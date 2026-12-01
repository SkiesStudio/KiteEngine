#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/Entity.hpp>
namespace Kite {
    Entity::Entity(entt::entity handle, Scene* scene) : Entity(handle, static_cast<SceneData*>(scene)) {}
    Entity UICanvasComponent::GetDataSourceEntity(Scene* scene, Entity currentEntity) const {
        if (DataSourceEntityID == 0) {
            return currentEntity;
        }
        if (scene) {
            Entity target = scene->GetEntityByUUID(DataSourceEntityID);
            if (target) {
                return target;
            }
        }
        return currentEntity;
    }

}
