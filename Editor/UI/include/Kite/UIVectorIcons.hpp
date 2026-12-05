#pragma once

#include <Kite/EditorIconAtlas.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/Entity.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <imgui.h>
#include <string>

namespace Kite::UIIcons {

    // Compatibility facade forwarding legacy UIIcons calls to nanosvg-backed EditorIconAtlas.

    inline void DrawTransformIcon(ImDrawList* dl, ImVec2 pos, float size) {
        EditorIconAtlas::Get().Draw(dl, pos, size, EditorIconId::Transform,
            EditorTheme::ToU32(GetEditorIconSemanticColor(EditorIconId::Transform)));
    }

    inline void DrawPlayIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Play, col);
    }

    inline void DrawPauseIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Pause, col);
    }

    inline void DrawStepIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::StepForward, col);
    }

    inline void DrawStopIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(230, 235, 245, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Stop, col);
    }

    inline void DrawToolSelectIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Select, col);
    }

    inline void DrawToolMoveIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Move, col);
    }

    inline void DrawToolRotateIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Rotate, col);
    }

    inline void DrawToolScaleIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::Scale, col);
    }

    inline void DrawToolRectIcon(ImDrawList* dl, ImVec2 center, float size, ImU32 col = IM_COL32(225, 230, 240, 255)) {
        EditorIconAtlas::Get().DrawCentered(dl, center, size, EditorIconId::RectTool, col);
    }

    inline void DrawFolderVectorIcon(ImDrawList* dl, ImVec2 pos, float size, bool open = false, ImU32 color = IM_COL32(180, 180, 180, 255)) {
        EditorIconAtlas::Get().Draw(dl, pos, size, open ? EditorIconId::FolderOpen : EditorIconId::Folder, color);
    }

    inline void DrawComponentVectorIcon(ImDrawList* dl, ImVec2 pos, float size, const std::string& name) {
        const EditorIconId id = ResolveComponentEditorIcon(name);
        EditorIconAtlas::Get().Draw(dl, pos, size, id, EditorTheme::ToU32(GetEditorIconSemanticColor(id)));
    }

    inline void DrawEntityVectorIcon(ImDrawList* dl, ImVec2 pos, float size, Entity entity) {
        EditorIconId id = EditorIconId::Entity;
        if (entity.HasComponent<CameraComponent>()) id = EditorIconId::Camera;
        else if (entity.HasComponent<DirectionalLightComponent>()) id = EditorIconId::DirectionalLight;
        else if (entity.HasComponent<PointLightComponent>()) id = EditorIconId::PointLight;
        else if (entity.HasComponent<SpotLightComponent>()) id = EditorIconId::SpotLight;
        else if (entity.HasComponent<RectLightComponent>()) id = EditorIconId::AreaLight;
        else if (entity.HasComponent<VFXComponent>() || entity.HasComponent<CharacterVFXComponent>()) id = EditorIconId::VFX;
        else if (entity.HasComponent<AnimatorComponent>() || entity.HasComponent<SkeletalMeshComponent>()) id = EditorIconId::Animation;
        else if (entity.HasComponent<UICanvasComponent>()) id = EditorIconId::UICanvas;
        else if (entity.HasComponent<AudioSourceComponent>() || entity.HasComponent<AudioListenerComponent>()) id = EditorIconId::Audio;
        else if (entity.HasComponent<MeshInstance3D>()) id = EditorIconId::Mesh;
        else if (entity.HasComponent<RigidBodyComponent>() || entity.HasComponent<CollisionShape3D>()) id = EditorIconId::BoxCollider;
        else if (entity.HasComponent<ScriptStackComponent>()) id = EditorIconId::Script;
        EditorIconAtlas::Get().Draw(dl, pos, size, id, EditorTheme::ToU32(GetEditorIconSemanticColor(id)));
    }

    inline void DrawAssetTypeVectorIcon(ImDrawList* dl, ImVec2 pos, float size, const std::string& assetTypeOrExt) {
        const EditorIconId id = ResolveComponentEditorIcon(assetTypeOrExt);
        EditorIconAtlas::Get().Draw(dl, pos, size, id, EditorTheme::ToU32(GetEditorIconSemanticColor(id)));
    }

    inline void DrawLogSeverityIcon(ImDrawList* dl, ImVec2 pos, float size, int severity) {
        const EditorIconId id = (severity == 2) ? EditorIconId::Error : ((severity == 1) ? EditorIconId::Warning : EditorIconId::Info);
        const ImVec4 col = (severity == 2) ? EditorTheme::ErrorRed : ((severity == 1) ? EditorTheme::WarningAmber : EditorTheme::InfoBlue);
        EditorIconAtlas::Get().Draw(dl, pos, size, id, EditorTheme::ToU32(col));
    }

} // namespace Kite::UIIcons
