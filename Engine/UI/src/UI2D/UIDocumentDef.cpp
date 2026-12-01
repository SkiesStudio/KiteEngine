#include <Kite/UI/UIDocumentDef.hpp>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <unordered_set>

namespace Kite {

    namespace {
        bool IsFiniteFloat(float v) { return std::isfinite(v); }
        bool IsFiniteVec2(const glm::vec2& v) { return std::isfinite(v.x) && std::isfinite(v.y); }
        bool IsFiniteVec4(const glm::vec4& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
        }

        bool IsBindingExpressionText(std::string_view value) {
            const size_t openBrace = value.find('{');
            const size_t closeBrace = value.rfind('}');
            return openBrace != std::string_view::npos && closeBrace != std::string_view::npos && closeBrace > openBrace;
        }
    } // namespace

    std::string UIValidationDiagnostic::Format() const {
        std::ostringstream ss;
        if (Line > 0) {
            ss << "Line " << Line;
            if (Column > 0) ss << ", column " << Column;
            ss << ": ";
        }
        ss << Message;
        return ss.str();
    }

    const char* UINodeTypeToString(UINodeType type) {
        switch (type) {
            case UINodeType::Canvas:      return "Canvas";
            case UINodeType::Panel:       return "Panel";
            case UINodeType::Text:        return "Text";
            case UINodeType::Image:       return "Image";
            case UINodeType::Button:      return "Button";
            case UINodeType::ProgressBar: return "ProgressBar";
            case UINodeType::RadialGauge: return "RadialGauge";
            case UINodeType::Row:         return "Row";
            case UINodeType::Column:      return "Column";
            case UINodeType::ScrollView:  return "ScrollView";
            default:                      return "Unknown";
        }
    }

    const char* UINodeTypeBlockName(UINodeType type) {
        switch (type) {
            case UINodeType::Panel: return "Rectangle";
            default:                return UINodeTypeToString(type);
        }
    }

    bool ParseUINodeType(std::string_view typeName, UINodeType& outType) {
        if (typeName == "Canvas") { outType = UINodeType::Canvas; return true; }
        if (typeName == "Panel" || typeName == "Rectangle") { outType = UINodeType::Panel; return true; }
        if (typeName == "Text") { outType = UINodeType::Text; return true; }
        if (typeName == "Image") { outType = UINodeType::Image; return true; }
        if (typeName == "Button") { outType = UINodeType::Button; return true; }
        if (typeName == "ProgressBar") { outType = UINodeType::ProgressBar; return true; }
        if (typeName == "RadialGauge") { outType = UINodeType::RadialGauge; return true; }
        if (typeName == "Row" || typeName == "HBox") { outType = UINodeType::Row; return true; }
        if (typeName == "Column" || typeName == "VBox") { outType = UINodeType::Column; return true; }
        if (typeName == "ScrollView") { outType = UINodeType::ScrollView; return true; }
        return false;
    }

    UINodeDef UINodeDef::CreateDefault(UINodeType type, UINodeUID uid) {
        UINodeDef def;
        def.UID = uid;
        def.Type = type;
        def.Transform.AnchorMin = { 0.0f, 0.0f };
        def.Transform.AnchorMax = { 0.0f, 0.0f };
        def.Transform.Pivot = { 0.0f, 0.0f };
        def.Transform.AnchoredPosition = { 0.0f, 0.0f };
        def.Transform.SizeDelta = { 100.0f, 100.0f };

        switch (type) {
            case UINodeType::Canvas:
                def.Transform.AnchorMin = { 0.0f, 0.0f };
                def.Transform.AnchorMax = { 1.0f, 1.0f };
                def.Transform.Pivot = { 0.5f, 0.5f };
                def.Transform.AnchoredPosition = { 0.0f, 0.0f };
                def.Transform.SizeDelta = { 0.0f, 0.0f };
                def.RaycastTarget = false;
                break;
            case UINodeType::Panel:
                def.RaycastTarget = true;
                break;
            case UINodeType::Text:
                def.Transform.SizeDelta = { 0.0f, 0.0f };
                def.RaycastTarget = false;
                break;
            case UINodeType::Image:
                def.RaycastTarget = true;
                break;
            case UINodeType::Button:
                def.RaycastTarget = true;
                break;
            case UINodeType::ProgressBar:
            case UINodeType::RadialGauge:
                def.RaycastTarget = false;
                break;
            case UINodeType::Row:
            case UINodeType::Column:
                def.Transform.SizeDelta = { 0.0f, 0.0f };
                def.RaycastTarget = false;
                break;
            case UINodeType::ScrollView:
                def.Transform.SizeDelta = { 320.0f, 240.0f };
                def.ClipChildren = true;
                def.RaycastTarget = true;
                def.Style.BackgroundColor = { 0.0f, 0.0f, 0.0f, 0.0f };
                break;
        }
        return def;
    }

    UINodeUID UIDocumentDef::AllocateNodeUID() {
        while (NextNodeUID == kInvalidNodeUID || FindNode(NextNodeUID) != nullptr) {
            ++NextNodeUID;
        }
        return NextNodeUID++;
    }

    const UINodeDef* UIDocumentDef::FindNode(UINodeUID uid) const {
        if (uid == kInvalidNodeUID) return nullptr;
        for (const auto& node : Nodes) {
            if (node.UID == uid) return &node;
        }
        return nullptr;
    }

    UINodeDef* UIDocumentDef::FindNodeMutable(UINodeUID uid) {
        if (uid == kInvalidNodeUID) return nullptr;
        for (auto& node : Nodes) {
            if (node.UID == uid) return &node;
        }
        return nullptr;
    }

    const UINodeDef* UIDocumentDef::FindNodeByID(std::string_view id) const {
        if (id.empty()) return nullptr;
        for (const auto& node : Nodes) {
            if (node.ID == id) return &node;
        }
        return nullptr;
    }

    bool UIDocumentDef::Validate(UIValidationDiagnostic* outError) const {
        auto fail = [&](std::string msg, UINodeUID uid = kInvalidNodeUID) -> bool {
            if (outError) {
                outError->Message = std::move(msg);
                outError->Line = 0;
                outError->Column = 0;
                outError->NodeUID = uid;
                outError->IsWarning = false;
            }
            return false;
        };

        if (RootUID == kInvalidNodeUID) {
            return fail("Canvas document has no root node");
        }

        std::unordered_map<UINodeUID, const UINodeDef*> byUid;
        byUid.reserve(Nodes.size());
        std::unordered_set<std::string_view> seenIDs;

        for (const auto& node : Nodes) {
            if (node.UID == kInvalidNodeUID) {
                return fail("UI node has invalid UID (0)", kInvalidNodeUID);
            }
            if (!byUid.emplace(node.UID, &node).second) {
                return fail("Duplicate UI node UID: " + std::to_string(node.UID), node.UID);
            }
            if (!node.ID.empty() && !seenIDs.insert(node.ID).second) {
                return fail("Duplicate symbolic UI node id '" + node.ID + "'", node.UID);
            }

            if (!IsFiniteVec4(node.Margin) || !IsFiniteVec4(node.Padding) ||
                !IsFiniteVec2(node.MinSize) || !IsFiniteVec2(node.MaxSize) ||
                !IsFiniteVec2(node.Transform.AnchorMin) || !IsFiniteVec2(node.Transform.AnchorMax) ||
                !IsFiniteVec2(node.Transform.Pivot) || !IsFiniteVec2(node.Transform.AnchoredPosition) ||
                !IsFiniteVec2(node.Transform.SizeDelta) || !IsFiniteFloat(node.Transform.Rotation) ||
                !IsFiniteVec2(node.Transform.Scale)) {
                return fail("UI node contains non-finite layout geometry", node.UID);
            }

            if (node.MinSize.x < 0.0f || node.MinSize.y < 0.0f || node.MaxSize.x < 0.0f || node.MaxSize.y < 0.0f) {
                return fail("UI node MinSize and MaxSize must be non-negative", node.UID);
            }
            if ((node.MaxSize.x > 0.0f && node.MaxSize.x < node.MinSize.x) ||
                (node.MaxSize.y > 0.0f && node.MaxSize.y < node.MinSize.y)) {
                return fail("UI node MaxSize cannot be less than MinSize", node.UID);
            }

            if (!IsFiniteVec4(node.Style.BackgroundColor) || !IsFiniteVec4(node.Style.BorderColor) ||
                !IsFiniteFloat(node.Style.CornerRadius) || !IsFiniteFloat(node.Style.BorderWidth) ||
                node.Style.CornerRadius < 0.0f || node.Style.BorderWidth < 0.0f) {
                return fail("UI node contains invalid style metrics or non-finite colors", node.UID);
            }

            if (node.Type == UINodeType::Canvas) {
                if (!IsFiniteVec2(node.ReferenceResolution) ||
                    node.ReferenceResolution.x <= 0.0f || node.ReferenceResolution.y <= 0.0f) {
                    return fail("Canvas referenceResolution must be strictly positive and finite", node.UID);
                }
                if (!IsFiniteFloat(node.MatchWidthOrHeight) || node.MatchWidthOrHeight < 0.0f || node.MatchWidthOrHeight > 1.0f) {
                    return fail("Canvas matchWidthOrHeight must be in [0, 1]", node.UID);
                }
            } else if (node.Type == UINodeType::Text) {
                if (!IsFiniteFloat(node.FontSize) || node.FontSize <= 0.0f || !IsFiniteVec4(node.TextColor)) {
                    return fail("Text fontSize must be > 0 and color must be finite", node.UID);
                }
            } else if (node.Type == UINodeType::Image) {
                if (!IsFiniteVec4(node.TintColor)) {
                    return fail("Image tintColor must be finite", node.UID);
                }
            } else if (node.Type == UINodeType::Button) {
                if (!IsFiniteVec4(node.NormalColor) || !IsFiniteVec4(node.HoverColor) ||
                    !IsFiniteVec4(node.PressedColor) || !IsFiniteVec4(node.DisabledColor)) {
                    return fail("Button colors must be finite", node.UID);
                }
            } else if (node.Type == UINodeType::ProgressBar) {
                if (!IsFiniteFloat(node.ProgressValue) || !IsFiniteFloat(node.CornerRadius) ||
                    node.CornerRadius < 0.0f ||
                    !IsFiniteVec4(node.FillColor) || !IsFiniteVec4(node.BackgroundColor)) {
                    return fail("ProgressBar properties must be finite", node.UID);
                }
            } else if (node.Type == UINodeType::RadialGauge) {
                if (!IsFiniteFloat(node.GaugeValue) || !IsFiniteFloat(node.StartAngle) ||
                    !IsFiniteFloat(node.EndAngle) || !IsFiniteFloat(node.Thickness) ||
                    node.Thickness < 0.0f || node.TickCount < 1 ||
                    !IsFiniteFloat(node.ThresholdValue) ||
                    !IsFiniteVec4(node.GaugeColor) || !IsFiniteVec4(node.TrackColor) ||
                    !IsFiniteVec4(node.ThresholdColor)) {
                    return fail("RadialGauge properties must be finite and valid", node.UID);
                }
            } else if (node.Type == UINodeType::Row || node.Type == UINodeType::Column) {
                if (!IsFiniteFloat(node.Spacing)) {
                    return fail("Container spacing must be finite", node.UID);
                }
            } else if (node.Type == UINodeType::ScrollView) {
                if (!IsFiniteFloat(node.ScrollSensitivity) || node.ScrollSensitivity <= 0.0f) {
                    return fail("ScrollView scrollSensitivity must be > 0 and finite", node.UID);
                }
            }
        }

        const auto rootIt = byUid.find(RootUID);
        if (rootIt == byUid.end() || rootIt->second->Type != UINodeType::Canvas) {
            return fail("Canvas root node must exist and have type Canvas", RootUID);
        }
        if (rootIt->second->ParentUID != kInvalidNodeUID) {
            return fail("Canvas root node cannot have a parent", RootUID);
        }

        // Verify symmetric tree structure, zero cycles, reachability, and bounded depth <= 64
        std::unordered_set<UINodeUID> visited;
        std::unordered_set<UINodeUID> activeStack;
        auto walk = [&](auto& self, const UINodeDef& node, size_t depth) -> bool {
            if (depth > kMaxTreeDepth) {
                return fail("UI tree exceeds maximum nesting depth of 64", node.UID);
            }
            if (!activeStack.insert(node.UID).second) {
                return fail("UI tree contains a parent/child cycle", node.UID);
            }
            visited.insert(node.UID);

            for (UINodeUID childUID : node.ChildUIDs) {
                const auto it = byUid.find(childUID);
                if (it == byUid.end()) {
                    return fail("Missing child UI node UID: " + std::to_string(childUID), node.UID);
                }
                if (it->second->Type == UINodeType::Canvas) {
                    return fail("Nested Canvas node is not allowed", childUID);
                }
                if (it->second->ParentUID != node.UID) {
                    return fail("Parent/child linkage mismatch on UI node", childUID);
                }
                if (!self(self, *it->second, depth + 1)) {
                    return false;
                }
            }
            activeStack.erase(node.UID);
            return true;
        };

        if (!walk(walk, *rootIt->second, 0)) {
            return false;
        }
        if (visited.size() != Nodes.size()) {
            return fail("Canvas document contains disconnected orphan UI nodes");
        }

        for (const auto& binding : Bindings) {
            if (binding.TargetNodeUID == kInvalidNodeUID || !byUid.contains(binding.TargetNodeUID)) {
                return fail("UI binding targets missing node UID: " + std::to_string(binding.TargetNodeUID), binding.TargetNodeUID);
            }
            if (binding.PropertyName.empty() || binding.SourceKey.empty()) {
                return fail("UI binding must specify non-empty property and source key", binding.TargetNodeUID);
            }
        }

        return true;
    }

    std::vector<UIDependency> UIDocumentDef::EnumerateDependencies() const {
        std::vector<UIDependency> deps;
        for (const auto& node : Nodes) {
            if (node.Type == UINodeType::Image && !node.TexturePath.empty() && !IsBindingExpressionText(node.TexturePath)) {
                const bool isRuntimeTarget = (node.TexturePath.rfind("rt://", 0) == 0);
                deps.push_back(UIDependency{
                    node.UID,
                    "texture",
                    isRuntimeTarget ? UIDependencyKind::RuntimeTarget : UIDependencyKind::Image,
                    node.TexturePath,
                    isRuntimeTarget ? false : !node.ImageOptional
                });
            } else if (node.Type == UINodeType::Text && !node.FontPath.empty() && !IsBindingExpressionText(node.FontPath)) {
                deps.push_back(UIDependency{
                    node.UID,
                    "font",
                    UIDependencyKind::Font,
                    node.FontPath,
                    !node.FontOptional
                });
            }
        }
        return deps;
    }

} // namespace Kite
