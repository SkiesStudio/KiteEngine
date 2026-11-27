#pragma once

#include <Axle/UUID.hpp>
#include <Axle/UI/UIDocument.hpp>
#include <Axle/UI/UIInstance.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace Axle {

    class Scene;
    class Entity;

    struct UICanvasComponent {
        UUID AssetHandle = 0;
        std::string AssetPath;
        UUID DataSourceEntityID = 0; // 0 = Self (This Entity / Auto-detect), or explicit UUID of target entity
        int32_t SortOrder = 0;
        bool Visible = true;
        std::string RenderTargetId;
        std::shared_ptr<const UIDocumentDef> Definition = nullptr;
        std::shared_ptr<UIInstance> Instance = nullptr;
        std::shared_ptr<UIDocument> Document = nullptr;

        UICanvasComponent() = default;
        UICanvasComponent(const UICanvasComponent&) = default;
        explicit UICanvasComponent(const std::string& path) : AssetPath(path) {}

        Entity GetDataSourceEntity(Scene* scene, Entity currentEntity) const;
    };

} // namespace Axle
