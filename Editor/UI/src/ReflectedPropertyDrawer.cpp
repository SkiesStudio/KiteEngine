#include "EntityInspectorInternal.hpp"

#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/PrefabComposer.hpp>

#include <glm/gtc/type_ptr.hpp>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace Kite {

    namespace {

        int64_t ReadSignedScalar(const void* ptr, size_t sizeBytes) {
            switch (sizeBytes) {
                case 1: return static_cast<int64_t>(*static_cast<const int8_t*>(ptr));
                case 2: return static_cast<int64_t>(*static_cast<const int16_t*>(ptr));
                case 8: return *static_cast<const int64_t*>(ptr);
                case 4:
                default: return static_cast<int64_t>(*static_cast<const int32_t*>(ptr));
            }
        }

        void WriteSignedScalar(void* ptr, size_t sizeBytes, int64_t value) {
            switch (sizeBytes) {
                case 1: *static_cast<int8_t*>(ptr) = static_cast<int8_t>(value); break;
                case 2: *static_cast<int16_t*>(ptr) = static_cast<int16_t>(value); break;
                case 8: *static_cast<int64_t*>(ptr) = value; break;
                case 4:
                default: *static_cast<int32_t*>(ptr) = static_cast<int32_t>(value); break;
            }
        }

        uint64_t ReadUnsignedScalar(const void* ptr, size_t sizeBytes) {
            switch (sizeBytes) {
                case 1: return static_cast<uint64_t>(*static_cast<const uint8_t*>(ptr));
                case 2: return static_cast<uint64_t>(*static_cast<const uint16_t*>(ptr));
                case 8: return *static_cast<const uint64_t*>(ptr);
                case 4:
                default: return static_cast<uint64_t>(*static_cast<const uint32_t*>(ptr));
            }
        }

        void WriteUnsignedScalar(void* ptr, size_t sizeBytes, uint64_t value) {
            switch (sizeBytes) {
                case 1: *static_cast<uint8_t*>(ptr) = static_cast<uint8_t>(value); break;
                case 2: *static_cast<uint16_t*>(ptr) = static_cast<uint16_t>(value); break;
                case 8: *static_cast<uint64_t*>(ptr) = value; break;
                case 4:
                default: *static_cast<uint32_t*>(ptr) = static_cast<uint32_t>(value); break;
            }
        }

        PropertyValue ReadPropValue(const PropertyMeta& prop, const void* componentPtr) {
            if (prop.CustomGet) {
                return prop.CustomGet(componentPtr);
            }
            if (!prop.ConstMemberPtr || !componentPtr) {
                return PropertyValue::Null();
            }
            const void* ptr = prop.ConstMemberPtr(componentPtr);
            switch (prop.Type) {
                case PropertyType::Bool: return PropertyValue::FromBool(*static_cast<const bool*>(ptr));
                case PropertyType::Int32: return PropertyValue::FromInt(ReadSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4));
                case PropertyType::Int64: return PropertyValue::FromInt(*static_cast<const int64_t*>(ptr));
                case PropertyType::UInt32: return PropertyValue::FromUInt64(ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4));
                case PropertyType::UInt64:
                case PropertyType::AssetUUID:
                case PropertyType::EntityUUID:
                    return PropertyValue::FromUInt64(*static_cast<const uint64_t*>(ptr));
                case PropertyType::Float: return PropertyValue::FromFloat(*static_cast<const float*>(ptr));
                case PropertyType::Double: return PropertyValue::FromDouble(*static_cast<const double*>(ptr));
                case PropertyType::Vec2: return PropertyValue::FromVec2(*static_cast<const glm::vec2*>(ptr));
                case PropertyType::Vec3:
                case PropertyType::Color3:
                    return PropertyValue::FromVec3(*static_cast<const glm::vec3*>(ptr));
                case PropertyType::Vec4:
                case PropertyType::Color4:
                    return PropertyValue::FromVec4(*static_cast<const glm::vec4*>(ptr));
                case PropertyType::Quat: return PropertyValue::FromQuat(*static_cast<const glm::quat*>(ptr));
                case PropertyType::IVec3: return PropertyValue::FromIVec3(*static_cast<const glm::ivec3*>(ptr));
                case PropertyType::String: return PropertyValue::FromString(*static_cast<const std::string*>(ptr));
                case PropertyType::StringList: return PropertyValue::FromStringList(*static_cast<const std::vector<std::string>*>(ptr));
                case PropertyType::Enum: {
                    const uint64_t raw = prop.IsSigned
                        ? static_cast<uint64_t>(ReadSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4))
                        : ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4);
                    if (prop.EnumToString) {
                        return PropertyValue::FromString(prop.EnumToString(raw));
                    }
                    if (!prop.EnumNames.empty()) {
                        const size_t idx = static_cast<size_t>(raw);
                        return PropertyValue::FromString(idx < prop.EnumNames.size() ? prop.EnumNames[idx] : prop.EnumNames.front());
                    }
                    return prop.IsSigned ? PropertyValue::FromInt(static_cast<int64_t>(raw)) : PropertyValue::FromUInt64(raw);
                }
                case PropertyType::Bitmask: {
                    const uint64_t raw = ReadUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4);
                    if (prop.EnumToString) {
                        return PropertyValue::FromString(prop.EnumToString(raw));
                    }
                    return PropertyValue::FromUInt64(raw);
                }
                case PropertyType::SubStruct:
                    return PropertyValue::Null();
            }
            return PropertyValue::Null();
        }

        bool WritePropValue(const PropertyMeta& prop, void* componentPtr, const PropertyValue& val) {
            if (prop.CustomSet) {
                return prop.CustomSet(componentPtr, val);
            }
            if (!prop.MemberPtr || !componentPtr) {
                return false;
            }
            void* ptr = prop.MemberPtr(componentPtr);
            switch (prop.Type) {
                case PropertyType::Bool:
                    *static_cast<bool*>(ptr) = val.AsBool();
                    return true;
                case PropertyType::Int32:
                    WriteSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, val.AsInt());
                    return true;
                case PropertyType::Int64:
                    *static_cast<int64_t*>(ptr) = val.AsInt();
                    return true;
                case PropertyType::UInt32:
                    WriteUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, val.AsUInt64());
                    return true;
                case PropertyType::UInt64:
                case PropertyType::AssetUUID:
                case PropertyType::EntityUUID:
                    *static_cast<uint64_t*>(ptr) = val.AsUInt64();
                    return true;
                case PropertyType::Float:
                    *static_cast<float*>(ptr) = val.AsFloat();
                    return true;
                case PropertyType::Double:
                    *static_cast<double*>(ptr) = val.AsDouble();
                    return true;
                case PropertyType::Vec2:
                    *static_cast<glm::vec2*>(ptr) = val.AsVec2();
                    return true;
                case PropertyType::Vec3:
                case PropertyType::Color3:
                    *static_cast<glm::vec3*>(ptr) = val.AsVec3();
                    return true;
                case PropertyType::Vec4:
                case PropertyType::Color4:
                    *static_cast<glm::vec4*>(ptr) = val.AsVec4();
                    return true;
                case PropertyType::Quat:
                    *static_cast<glm::quat*>(ptr) = val.AsQuat();
                    return true;
                case PropertyType::IVec3:
                    *static_cast<glm::ivec3*>(ptr) = val.AsIVec3();
                    return true;
                case PropertyType::String:
                    *static_cast<std::string*>(ptr) = val.AsString();
                    return true;
                case PropertyType::StringList:
                    *static_cast<std::vector<std::string>*>(ptr) = val.AsStringList();
                    return true;
                case PropertyType::Enum: {
                    uint64_t parsed = 0;
                    if (val.Kind == PropertyValueKind::String) {
                        if (prop.StringToEnum) {
                            if (!prop.StringToEnum(val.AsString(), parsed)) return false;
                        } else {
                            const auto& s = val.AsString();
                            const auto it = std::find(prop.EnumNames.begin(), prop.EnumNames.end(), s);
                            if (it == prop.EnumNames.end()) return false;
                            parsed = static_cast<uint64_t>(std::distance(prop.EnumNames.begin(), it));
                        }
                    } else {
                        parsed = val.AsUInt64(0);
                    }
                    if (prop.IsSigned) WriteSignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, static_cast<int64_t>(parsed));
                    else WriteUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, parsed);
                    return true;
                }
                case PropertyType::Bitmask: {
                    uint64_t parsed = val.AsUInt64(0);
                    if (val.Kind == PropertyValueKind::String && prop.StringToEnum) {
                        if (!prop.StringToEnum(val.AsString(), parsed)) return false;
                    }
                    WriteUnsignedScalar(ptr, prop.SizeBytes ? prop.SizeBytes : 4, parsed);
                    return true;
                }
                case PropertyType::SubStruct:
                    return false;
            }
            return false;
        }

        struct ComponentInspectorStorage {
            std::unordered_map<std::string, CustomInspectorEntry> Entries;
            bool BuiltinsRegistered = false;
        };

        ComponentInspectorStorage& GetInspectorStorage() {
            static ComponentInspectorStorage s_Storage;
            return s_Storage;
        }

        bool DrawSinglePropertyWidget(const InspectorDrawContext& ctx,
                                      const TypeDescriptor& desc,
                                      const PropertyMeta& prop,
                                      void* componentPtr) {
            const bool isOverridden = ReflectedPropertyDrawer::IsPropertyOverridden(ctx, desc.TypeName, prop.Name);
            const bool isReadOnly = HasPropertyFlag(prop.Flags, PropertyFlags::ReadOnly) ||
                                    !HasPropertyFlag(prop.Flags, PropertyFlags::Editable) ||
                                    (prop.ReadOnlyIf && prop.ReadOnlyIf(componentPtr));

            const std::string displayStr(prop.EffectiveDisplayName());
            const char* tooltip = prop.Tooltip.empty() ? nullptr : prop.Tooltip.c_str();
            const std::string widgetId = "##" + prop.Name;

            if (isOverridden) {
                const ImVec2 cursorPos = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(cursorPos.x - 4.0f, cursorPos.y + 2.0f),
                    ImVec2(cursorPos.x - 1.5f, cursorPos.y + ImGui::GetFrameHeight() - 2.0f),
                    ImGui::ColorConvertFloat4ToU32(EditorTheme::AccentBlue));
                if (ImFont* bold = ImGuiLayer::GetBoldFont()) {
                    ImGui::PushFont(bold);
                    EditorWidgets::PropertyRow(displayStr.c_str(), tooltip, true);
                    ImGui::PopFont();
                } else {
                    EditorWidgets::PropertyRow(displayStr.c_str(), tooltip, true);
                }
            } else {
                EditorWidgets::PropertyRow(displayStr.c_str(), tooltip);
            }

            if (isOverridden && ctx.SelectedEntity && ctx.ScenePtr) {
                const std::string popupId = "PropOvPopup##" + desc.TypeName + "." + prop.Name;
                if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
                    ImGui::OpenPopup(popupId.c_str());
                }
                if (ImGui::BeginPopup(popupId.c_str())) {
                    if (ImGui::MenuItem("Revert Property")) {
                        PrefabComposer::RevertProperty(ctx.SelectedEntity, desc.TypeName, prop.Name, ctx.PhysicsPtr);
                    }
                    ImGui::EndPopup();
                }
            }

            bool edited = false;
            PropertyValue cur = ReadPropValue(prop, componentPtr);

            if (isReadOnly) ImGui::BeginDisabled(true);
            ImGui::PushID(prop.Name.c_str());
            ImGui::SetNextItemWidth(-1.0f);

            switch (prop.Type) {
                case PropertyType::Bool: {
                    bool v = cur.AsBool(false);
                    if (ImGui::Checkbox(widgetId.c_str(), &v)) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromBool(v));
                    }
                    break;
                }
                case PropertyType::Int32: {
                    int v = static_cast<int>(cur.AsInt(0));
                    int minV = prop.HasBounds ? static_cast<int>(prop.MinValue) : 0;
                    int maxV = prop.HasBounds ? static_cast<int>(prop.MaxValue) : 0;
                    const float step = std::max(1.0f, prop.Step);
                    if (ImGui::DragInt(widgetId.c_str(), &v, step, minV, maxV)) {
                        if (prop.HasBounds && minV < maxV) {
                            v = std::clamp(v, minV, maxV);
                        }
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromInt(v));
                    }
                    break;
                }
                case PropertyType::Int64: {
                    int64_t v = cur.AsInt(0);
                    if (ImGui::InputScalar(widgetId.c_str(), ImGuiDataType_S64, &v)) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromInt(v));
                    }
                    break;
                }
                case PropertyType::UInt32: {
                    uint32_t v = static_cast<uint32_t>(cur.AsUInt64(0));
                    uint32_t minV = prop.HasBounds ? static_cast<uint32_t>(std::max(0.0f, prop.MinValue)) : 0u;
                    uint32_t maxV = prop.HasBounds ? static_cast<uint32_t>(std::max(0.0f, prop.MaxValue)) : 0u;
                    const float step = std::max(1.0f, prop.Step);
                    if (ImGui::DragScalar(widgetId.c_str(), ImGuiDataType_U32, &v, step,
                                          prop.HasBounds ? &minV : nullptr,
                                          prop.HasBounds ? &maxV : nullptr)) {
                        if (prop.HasBounds && minV <= maxV) {
                            v = std::clamp(v, minV, maxV);
                        }
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(v));
                    }
                    break;
                }
                case PropertyType::UInt64: {
                    uint64_t v = cur.AsUInt64(0);
                    if (ImGui::InputScalar(widgetId.c_str(), ImGuiDataType_U64, &v)) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(v));
                    }
                    break;
                }
                case PropertyType::Float: {
                    float v = cur.AsFloat(0.0f);
                    const char* fmt = HasPropertyFlag(prop.Flags, PropertyFlags::AngleDegrees) ? "%.1f deg" : "%.3f";
                    const bool useSlider = prop.HasBounds &&
                                           (prop.MaxValue > prop.MinValue) &&
                                           (prop.MaxValue - prop.MinValue) <= 100.0f &&
                                           prop.MinValue >= -360.0f && prop.MaxValue <= 360.0f;
                    bool changed = useSlider
                        ? ImGui::SliderFloat(widgetId.c_str(), &v, prop.MinValue, prop.MaxValue, fmt)
                        : ImGui::DragFloat(widgetId.c_str(), &v, prop.Step > 0.0f ? prop.Step : 0.1f,
                                           prop.HasBounds ? prop.MinValue : 0.0f,
                                           prop.HasBounds ? prop.MaxValue : 0.0f, fmt);
                    if (changed) {
                        if (!std::isfinite(v)) v = 0.0f;
                        if (prop.HasBounds && prop.MaxValue > prop.MinValue) {
                            v = std::clamp(v, prop.MinValue, prop.MaxValue);
                        }
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromFloat(v));
                    }
                    break;
                }
                case PropertyType::Double: {
                    double v = cur.AsDouble(0.0);
                    if (ImGui::InputDouble(widgetId.c_str(), &v, 0.0, 0.0, "%.4f")) {
                        if (!std::isfinite(v)) v = 0.0;
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromDouble(v));
                    }
                    break;
                }
                case PropertyType::Vec2: {
                    glm::vec2 v = cur.AsVec2();
                    if (ImGui::DragFloat2(widgetId.c_str(), glm::value_ptr(v),
                                          prop.Step > 0.0f ? prop.Step : 0.05f,
                                          prop.HasBounds ? prop.MinValue : 0.0f,
                                          prop.HasBounds ? prop.MaxValue : 0.0f)) {
                        if (prop.HasBounds && prop.MaxValue > prop.MinValue) {
                            v = glm::clamp(v, glm::vec2(prop.MinValue), glm::vec2(prop.MaxValue));
                        }
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromVec2(v));
                    }
                    break;
                }
                case PropertyType::Vec3: {
                    glm::vec3 v = cur.AsVec3();
                    if (ImGui::DragFloat3(widgetId.c_str(), glm::value_ptr(v),
                                          prop.Step > 0.0f ? prop.Step : 0.05f,
                                          prop.HasBounds ? prop.MinValue : 0.0f,
                                          prop.HasBounds ? prop.MaxValue : 0.0f)) {
                        if (prop.HasBounds && prop.MaxValue > prop.MinValue) {
                            v = glm::clamp(v, glm::vec3(prop.MinValue), glm::vec3(prop.MaxValue));
                        }
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromVec3(v));
                    }
                    break;
                }
                case PropertyType::Vec4: {
                    glm::vec4 v = cur.AsVec4();
                    if (ImGui::DragFloat4(widgetId.c_str(), glm::value_ptr(v),
                                          prop.Step > 0.0f ? prop.Step : 0.05f)) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromVec4(v));
                    }
                    break;
                }
                case PropertyType::Quat: {
                    glm::vec3 deg = glm::degrees(glm::eulerAngles(cur.AsQuat()));
                    if (ImGui::DragFloat3(widgetId.c_str(), glm::value_ptr(deg), 0.5f)) {
                        const glm::quat q = glm::normalize(glm::quat(glm::radians(deg)));
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromQuat(q));
                    }
                    break;
                }
                case PropertyType::IVec3: {
                    glm::ivec3 v = cur.AsIVec3();
                    const int minV = prop.HasBounds ? static_cast<int>(prop.MinValue) : 0;
                    const int maxV = prop.HasBounds ? static_cast<int>(prop.MaxValue) : 0;
                    if (ImGui::DragInt3(widgetId.c_str(), glm::value_ptr(v), 1.0f, minV, maxV)) {
                        if (prop.HasBounds && minV <= maxV) {
                            v = glm::clamp(v, glm::ivec3(minV), glm::ivec3(maxV));
                        }
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromIVec3(v));
                    }
                    break;
                }
                case PropertyType::Color3: {
                    glm::vec3 v = cur.AsVec3();
                    if (ImGui::ColorEdit3(widgetId.c_str(), glm::value_ptr(v))) {
                        v = glm::max(v, glm::vec3(0.0f));
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromVec3(v));
                    }
                    break;
                }
                case PropertyType::Color4: {
                    glm::vec4 v = cur.AsVec4();
                    if (ImGui::ColorEdit4(widgetId.c_str(), glm::value_ptr(v))) {
                        v = glm::max(v, glm::vec4(0.0f));
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromVec4(v));
                    }
                    break;
                }
                case PropertyType::String: {
                    std::string s = cur.AsString();
                    char buf[512]{};
                    std::strncpy(buf, s.c_str(), sizeof(buf) - 1);
                    if (ImGui::InputText(widgetId.c_str(), buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromString(buf));
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit() && buf != s) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromString(buf));
                    }
                    if (!isReadOnly && (HasPropertyFlag(prop.Flags, PropertyFlags::AssetRef) || !prop.AssetKindFilter.empty())) {
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("CONTENT_BROWSER_ITEM")) {
                                const char* pathStr = static_cast<const char*>(payload->Data);
                                std::filesystem::path dropped = PathFromUtf8(pathStr ? pathStr : "");
                                std::string ref;
                                std::string finalPath = FileSystem::MakeAssetReference(dropped, ref) ? ref : PathToUtf8(dropped);
                                edited = WritePropValue(prop, componentPtr, PropertyValue::FromString(finalPath));
                            }
                            ImGui::EndDragDropTarget();
                        }
                    }
                    break;
                }
                case PropertyType::StringList: {
                    const auto& items = cur.AsStringList();
                    if (items.empty()) {
                        ImGui::TextDisabled("(Empty)");
                    } else {
                        std::string joined;
                        for (size_t i = 0; i < items.size(); ++i) {
                            if (i > 0) joined += ", ";
                            joined += items[i];
                        }
                        ImGui::TextWrapped("%s", joined.c_str());
                    }
                    break;
                }
                case PropertyType::Enum: {
                    if (!prop.EnumNames.empty()) {
                        int currentIdx = 0;
                        if (cur.Kind == PropertyValueKind::String) {
                            const auto& s = cur.AsString();
                            const auto it = std::find(prop.EnumNames.begin(), prop.EnumNames.end(), s);
                            if (it != prop.EnumNames.end()) {
                                currentIdx = static_cast<int>(std::distance(prop.EnumNames.begin(), it));
                            }
                        } else {
                            currentIdx = std::clamp(static_cast<int>(cur.AsUInt64(0)), 0, static_cast<int>(prop.EnumNames.size()) - 1);
                        }
                        std::vector<const char*> labels;
                        labels.reserve(prop.EnumNames.size());
                        for (const auto& name : prop.EnumNames) labels.push_back(name.c_str());
                        if (ImGui::Combo(widgetId.c_str(), &currentIdx, labels.data(), static_cast<int>(labels.size()))) {
                            edited = WritePropValue(prop, componentPtr,
                                PropertyValue::FromString(prop.EnumNames[static_cast<size_t>(currentIdx)]));
                        }
                    } else {
                        int64_t v = cur.AsInt(0);
                        if (ImGui::InputScalar(widgetId.c_str(), ImGuiDataType_S64, &v)) {
                            edited = WritePropValue(prop, componentPtr, PropertyValue::FromInt(v));
                        }
                    }
                    break;
                }
                case PropertyType::Bitmask: {
                    uint32_t mask = static_cast<uint32_t>(cur.AsUInt64(0));
                    if (prop.Name == "AllowedDOFs") {
                        bool modified = false;
                        auto drawFreezeBit = [&](const char* label, uint8_t bitFlag) {
                            bool frozen = (mask & bitFlag) == 0;
                            if (ImGui::Checkbox(label, &frozen)) {
                                if (frozen) mask &= ~static_cast<uint32_t>(bitFlag);
                                else mask |= static_cast<uint32_t>(bitFlag);
                                modified = true;
                            }
                        };
                        drawFreezeBit("PX", PhysicsDOFFlags::DOF_TranslationX);
                        ImGui::SameLine(); drawFreezeBit("PY", PhysicsDOFFlags::DOF_TranslationY);
                        ImGui::SameLine(); drawFreezeBit("PZ", PhysicsDOFFlags::DOF_TranslationZ);
                        ImGui::SameLine(); drawFreezeBit("RX", PhysicsDOFFlags::DOF_RotationX);
                        ImGui::SameLine(); drawFreezeBit("RY", PhysicsDOFFlags::DOF_RotationY);
                        ImGui::SameLine(); drawFreezeBit("RZ", PhysicsDOFFlags::DOF_RotationZ);
                        if (modified) {
                            edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(mask));
                        }
                    } else if (prop.Name == "CullingMask" || prop.Name == "CollisionLayerMask" || prop.Name == "LayerMask") {
                        const char* preview = (mask == 0xFFFFFFFFu) ? "Everything" : (mask == 0u ? "Nothing" : "Mixed");
                        if (ImGui::BeginCombo(widgetId.c_str(), preview)) {
                            if (ImGui::Selectable("Everything", mask == 0xFFFFFFFFu)) {
                                mask = 0xFFFFFFFFu;
                                edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(mask));
                            }
                            if (ImGui::Selectable("Nothing", mask == 0u)) {
                                mask = 0u;
                                edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(mask));
                            }
                            ImGui::Separator();
                            for (uint32_t i = 0; i < 32u; ++i) {
                                const uint32_t bit = 1u << i;
                                bool enabled = (mask & bit) != 0u;
                                const std::string layerLabel = (ctx.LayerNames && !(*ctx.LayerNames)[i].empty())
                                    ? (std::to_string(i) + ": " + (*ctx.LayerNames)[i])
                                    : (std::to_string(i) + ": Layer " + std::to_string(i));
                                if (ImGui::Checkbox(layerLabel.c_str(), &enabled)) {
                                    if (enabled) mask |= bit;
                                    else mask &= ~bit;
                                    edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(mask));
                                }
                            }
                            ImGui::EndCombo();
                        }
                    } else {
                        if (ImGui::InputScalar(widgetId.c_str(), ImGuiDataType_U32, &mask, nullptr, nullptr, "%08X",
                                               ImGuiInputTextFlags_CharsHexadecimal)) {
                            edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(mask));
                        }
                    }
                    break;
                }
                case PropertyType::EntityUUID: {
                    const uint64_t targetId = cur.AsUInt64(0);
                    std::string preview = "None (0)";
                    if (targetId != 0 && ctx.ScenePtr) {
                        Entity target = ctx.ScenePtr->GetEntityByUUID(UUID(targetId));
                        preview = target
                            ? (target.GetName() + " (" + std::to_string(targetId) + ")")
                            : ("Missing (" + std::to_string(targetId) + ")");
                    }
                    if (ImGui::BeginCombo(widgetId.c_str(), preview.c_str())) {
                        if (ImGui::Selectable("None (0)", targetId == 0)) {
                            edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(0));
                        }
                        if (ctx.ScenePtr) {
                            auto view = ctx.ScenePtr->GetRegistry().view<IDComponent>();
                            for (auto candidate : view) {
                                if (candidate == static_cast<entt::entity>(ctx.SelectedEntity)) continue;
                                Entity candEnt{ candidate, ctx.ScenePtr };
                                const uint64_t cid = static_cast<uint64_t>(candEnt.GetUUID());
                                const std::string itemLabel = candEnt.GetName() + "##" + std::to_string(cid);
                                if (ImGui::Selectable(itemLabel.c_str(), cid == targetId)) {
                                    edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(cid));
                                }
                            }
                        }
                        ImGui::EndCombo();
                    }
                    break;
                }
                case PropertyType::AssetUUID: {
                    uint64_t aid = cur.AsUInt64(0);
                    if (ImGui::InputScalar(widgetId.c_str(), ImGuiDataType_U64, &aid)) {
                        edited = WritePropValue(prop, componentPtr, PropertyValue::FromUInt64(aid));
                    }
                    break;
                }
                case PropertyType::SubStruct:
                    break;
            }

            ImGui::PopID();
            if (isReadOnly) ImGui::EndDisabled();
            return edited;
        }

    } // namespace

    bool InspectorAccess::ContainsIgnoreCase(std::string_view str, std::string_view query) {
        if (query.empty()) return true;
        auto it = std::search(
            str.begin(), str.end(),
            query.begin(), query.end(),
            [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            });
        return it != str.end();
    }

    bool InspectorAccess::MatchesFilter(std::string_view text, std::string_view filter) {
        return filter.empty() || ContainsIgnoreCase(text, filter);
    }

    std::vector<std::string> InspectorAccess::DiscoverCanvasAssets() {
        std::vector<std::string> result;
        const auto assetRoot = FileSystem::GetAssetDirectory();
        if (assetRoot.empty() || !std::filesystem::exists(assetRoot)) return result;
        std::unordered_set<std::string> seen;
        try {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(assetRoot)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".kiteasset") continue;
                if (AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path())) != AssetKind::Canvas) continue;
                std::string rel;
                if (!FileSystem::MakeAssetReference(entry.path(), rel)) {
                    rel = PathToUtf8(entry.path().lexically_normal());
                }
                if (seen.insert(rel).second) {
                    result.push_back(std::move(rel));
                }
            }
        } catch (...) {}
        std::sort(result.begin(), result.end());
        return result;
    }

    ComponentInspectorRegistry& ComponentInspectorRegistry::Get() {
        static ComponentInspectorRegistry s_Instance;
        return s_Instance;
    }

    void ComponentInspectorRegistry::Register(std::string_view typeName, CustomInspectorEntry entry) {
        if (typeName.empty()) return;
        GetInspectorStorage().Entries[std::string(typeName)] = std::move(entry);
    }

    const CustomInspectorEntry* ComponentInspectorRegistry::Find(std::string_view typeName) const {
        const auto& entries = GetInspectorStorage().Entries;
        const auto it = entries.find(std::string(typeName));
        return it != entries.end() ? &it->second : nullptr;
    }

    void ComponentInspectorRegistry::EnsureBuiltinInspectorsRegistered() {
        auto& storage = GetInspectorStorage();
        if (storage.BuiltinsRegistered) {
            return;
        }
        storage.BuiltinsRegistered = true;
        RegisterBuiltinCustomInspectors_Rendering();
        RegisterBuiltinCustomInspectors_PhysicsAudio();
        RegisterBuiltinCustomInspectors_Gameplay();
    }

    bool ReflectedPropertyDrawer::IsPropertyOverridden(const InspectorDrawContext& ctx,
                                                       std::string_view componentName,
                                                       std::string_view propertyPath) {
        if (!ctx.CachedLiveDelta || static_cast<uint64_t>(ctx.SelectedNodeUUID) == 0) {
            return false;
        }
        for (const auto& po : ctx.CachedLiveDelta->PropertyOverrides) {
            if (po.TargetNodeUUID == ctx.SelectedNodeUUID &&
                po.ComponentName == componentName &&
                po.PropertyPath == propertyPath) {
                return true;
            }
        }
        return false;
    }

    bool ReflectedPropertyDrawer::DrawProperties(const InspectorDrawContext& ctx,
                                                 const TypeDescriptor& desc,
                                                 void* componentPtr) {
        if (!componentPtr) return false;

        std::vector<std::string> categories;
        std::vector<const PropertyMeta*> visibleProps;
        visibleProps.reserve(desc.Properties.size());

        const bool filterComponentMatched = InspectorAccess::MatchesFilter(desc.DisplayName, ctx.SearchFilter) ||
                                            InspectorAccess::MatchesFilter(desc.TypeName, ctx.SearchFilter);

        for (const auto& prop : desc.Properties) {
            if (HasPropertyFlag(prop.Flags, PropertyFlags::HiddenInInspector)) continue;
            if (prop.VisibleIf && !prop.VisibleIf(componentPtr)) continue;
            if (!ctx.SearchFilter.empty() && !filterComponentMatched &&
                !InspectorAccess::MatchesFilter(prop.EffectiveDisplayName(), ctx.SearchFilter) &&
                !InspectorAccess::MatchesFilter(prop.Name, ctx.SearchFilter)) {
                continue;
            }
            visibleProps.push_back(&prop);
            if (std::find(categories.begin(), categories.end(), prop.Category) == categories.end()) {
                categories.push_back(prop.Category);
            }
        }

        if (visibleProps.empty()) {
            return false;
        }

        bool anyEdited = false;
        for (const auto& cat : categories) {
            const bool namedCat = !cat.empty();
            bool catOpen = true;
            if (namedCat) {
                catOpen = ImGui::TreeNodeEx(cat.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
            }
            if (catOpen) {
                const std::string gridId = desc.TypeName + "_" + (namedCat ? cat : std::string("Main")) + "_Grid";
                if (EditorWidgets::BeginPropertyGrid(gridId.c_str(), 0.38f)) {
                    for (const PropertyMeta* prop : visibleProps) {
                        if (prop->Category != cat) continue;
                        anyEdited |= DrawSinglePropertyWidget(ctx, desc, *prop, componentPtr);
                    }
                    EditorWidgets::EndPropertyGrid();
                }
                if (namedCat) {
                    ImGui::TreePop();
                }
            }
        }
        return anyEdited;
    }

    bool ReflectedPropertyDrawer::DrawComponentCard(const InspectorDrawContext& ctx,
                                                    const TypeDescriptor& desc,
                                                    const CustomInspectorEntry* customEntry) {
        if (!ctx.ScenePtr || !ctx.SelectedEntity || !desc.HasComponentFn || !desc.GetComponentMutableFn) {
            return false;
        }
        auto& registry = ctx.ScenePtr->GetRegistry();
        const entt::entity handle = static_cast<entt::entity>(ctx.SelectedEntity);
        if (!desc.HasComponentFn(registry, handle)) {
            return false;
        }

        if (!ctx.SearchFilter.empty()) {
            bool match = InspectorAccess::MatchesFilter(desc.DisplayName, ctx.SearchFilter) ||
                         InspectorAccess::MatchesFilter(desc.TypeName, ctx.SearchFilter);
            if (!match) {
                for (const auto& p : desc.Properties) {
                    if (InspectorAccess::MatchesFilter(p.EffectiveDisplayName(), ctx.SearchFilter)) {
                        match = true;
                        break;
                    }
                }
            }
            if (!match) return false;
        }

        void* compPtr = desc.GetComponentMutableFn(registry, handle);
        if (!compPtr) return false;

        const std::string title = desc.DisplayName.empty() ? desc.TypeName : desc.DisplayName;
        bool contextClicked = false;
        const bool open = EditorWidgets::BeginComponentCard(
            desc.TypeName.c_str(),
            title,
            true,
            [&](ImDrawList* dl, ImVec2 iconPos, float iconSize) {
                UIIcons::DrawComponentVectorIcon(dl, iconPos, iconSize, desc.TypeName);
            },
            &contextClicked);

        const std::string popupId = "ComponentSettings##" + desc.TypeName;
        if (contextClicked) {
            ImGui::OpenPopup(popupId.c_str());
        }

        bool removeRequested = false;
        if (ImGui::BeginPopup(popupId.c_str())) {
            if (desc.CanReset && desc.ResetToDefaultFn) {
                if (ImGui::MenuItem("Reset")) {
                    if (customEntry && customEntry->OnResetFn) {
                        customEntry->OnResetFn(ctx, compPtr);
                    } else {
                        desc.ResetToDefaultFn(registry, handle);
                        compPtr = desc.GetComponentMutableFn(registry, handle);
                    }
                    if (customEntry && customEntry->OnEditedFn && compPtr) {
                        customEntry->OnEditedFn(ctx, compPtr);
                    }
                }
            } else {
                ImGui::BeginDisabled();
                ImGui::MenuItem("Reset");
                ImGui::EndDisabled();
            }
            ImGui::Separator();
            if (desc.CanRemove && desc.RemoveComponentFn) {
                if (ImGui::MenuItem("Remove Component")) {
                    removeRequested = true;
                }
            } else {
                ImGui::TextDisabled("Cannot remove required component");
            }
            ImGui::EndPopup();
        }

        bool edited = false;
        if (open) {
            edited = DrawProperties(ctx, desc, compPtr);
            if (edited && customEntry && customEntry->OnEditedFn) {
                customEntry->OnEditedFn(ctx, compPtr);
            }
            if (customEntry && customEntry->PostReflectedDrawFn) {
                customEntry->PostReflectedDrawFn(ctx, compPtr);
            }
            EditorWidgets::EndComponentCard();
        }

        if (removeRequested) {
            if (customEntry && customEntry->OnRemovedFn) {
                customEntry->OnRemovedFn(ctx, compPtr);
            }
            desc.RemoveComponentFn(registry, handle);
        }
        return edited;
    }

} // namespace Kite
