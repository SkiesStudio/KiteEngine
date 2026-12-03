#include <Kite/UI/UIDocument.hpp>
#include <Kite/UI/UILayoutEngine.hpp>
#include <Kite/UI/UIParser.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <functional>

namespace Kite {

    UIDocument::UIDocument() {
        m_DefaultFont = std::make_shared<UIFont>();
    }

    UINodeUID UIDocument::AllocateNodeUID() {
        while (m_NextNodeUID == kInvalidNodeUID || m_UIDMap.contains(m_NextNodeUID)) {
            ++m_NextNodeUID;
        }
        return m_NextNodeUID++;
    }

    void UIDocument::Clear() {
        m_RootNode = nullptr;
        m_NodeArena.clear();
        m_IDMap.clear();
        m_UIDMap.clear();
        m_DisplayOrder.clear();
        m_Bindings.clear();
        m_NextNodeUID = 1;
        m_LayoutDirty = true;
        m_LastMapping = UICanvasMapping{};
    }

    void UIDocument::RebuildIDMap() {
        m_IDMap.clear();
        m_UIDMap.clear();
        for (const auto& node : m_NodeArena) {
            if (!node) continue;
            if (node->UID == kInvalidNodeUID) {
                node->UID = AllocateNodeUID();
            } else {
                m_NextNodeUID = std::max(m_NextNodeUID, node->UID + 1);
            }
            m_UIDMap[node->UID] = node.get();
            if (!node->ID.empty()) {
                m_IDMap[node->ID] = node.get();
            }
        }
    }

    UINode* UIDocument::FindNodeByID(const std::string& id) const {
        auto it = m_IDMap.find(id);
        return (it != m_IDMap.end()) ? it->second : nullptr;
    }

    UINode* UIDocument::FindNodeByUID(UINodeUID uid) const {
        auto it = m_UIDMap.find(uid);
        return (it != m_UIDMap.end()) ? it->second : nullptr;
    }

    UIDocumentDef UIDocument::ToDefinition() const {
        UIDocumentDef def;
        def.FileIdentityUUID = m_FileIdentityUUID;
        def.NextNodeUID = std::max<uint64_t>(1, m_NextNodeUID);

        if (!m_RootNode) return def;

        std::unordered_map<const UINode*, UINodeUID> ptrToUid;
        UINodeUID syntheticUid = def.NextNodeUID;
        for (const auto& node : m_NodeArena) {
            if (!node) continue;
            UINodeUID uid = node->UID;
            if (uid == kInvalidNodeUID) uid = syntheticUid++;
            ptrToUid[node.get()] = uid;
            def.NextNodeUID = std::max(def.NextNodeUID, uid + 1);
        }

        def.RootUID = ptrToUid.at(m_RootNode);

        auto convertNode = [&](const UINode* node) -> UINodeDef {
            UINodeType type = UINodeType::Panel;
            ParseUINodeType(node->GetTypeName(), type);

            UINodeDef d = UINodeDef::CreateDefault(type, ptrToUid.at(node));
            d.ID = node->ID;
            d.ParentUID = node->Parent ? ptrToUid.at(node->Parent) : kInvalidNodeUID;
            d.ChildUIDs.reserve(node->Children.size());
            for (const UINode* child : node->Children) {
                if (child) d.ChildUIDs.push_back(ptrToUid.at(child));
            }
            d.Visible = node->Visible;
            d.Enabled = node->Enabled;
            d.RaycastTarget = node->RaycastTarget;
            d.ClipChildren = node->ClipChildren;
            d.ZIndex = node->ZIndex;
            d.Margin = node->Margin;
            d.Padding = node->Padding;
            d.MinSize = node->MinSize;
            d.MaxSize = node->MaxSize;
            d.Transform = node->Transform;

            if (const auto* canvas = dynamic_cast<const UICanvasNode*>(node)) {
                d.ReferenceResolution = canvas->ReferenceResolution;
                d.ScaleMode = canvas->ScaleMode;
                d.MatchWidthOrHeight = canvas->MatchWidthOrHeight;
            } else if (const auto* btn = dynamic_cast<const UIButtonNode*>(node)) {
                d.Style = btn->Style;
                d.NormalColor = btn->NormalColor;
                d.HoverColor = btn->HoverColor;
                d.PressedColor = btn->PressedColor;
                d.DisabledColor = btn->DisabledColor;
                d.OnClickAction = btn->OnClickAction;
                d.NavUp = btn->NavUp;
                d.NavDown = btn->NavDown;
                d.NavLeft = btn->NavLeft;
                d.NavRight = btn->NavRight;
            } else if (const auto* scroll = dynamic_cast<const UIScrollViewNode*>(node)) {
                d.Style = scroll->Style;
                d.HorizontalScroll = scroll->HorizontalScroll;
                d.VerticalScroll = scroll->VerticalScroll;
                d.ShowScrollbar = scroll->ShowScrollbar;
                d.ScrollSensitivity = scroll->ScrollSensitivity;
            } else if (const auto* rect = dynamic_cast<const UIRectangleNode*>(node)) {
                d.Style = rect->Style;
            } else if (const auto* text = dynamic_cast<const UITextNode*>(node)) {
                d.Text = text->Text;
                d.FontPath = text->FontPath;
                d.FontSize = text->FontSize;
                d.TextColor = text->Color;
                d.AutoSize = text->AutoSize;
                d.TextAlign = text->TextAlign;
                d.FontOptional = text->Optional;
            } else if (const auto* img = dynamic_cast<const UIImageNode*>(node)) {
                d.TexturePath = img->TexturePath;
                d.TintColor = img->TintColor;
                d.ImageOptional = img->Optional;
            } else if (const auto* bar = dynamic_cast<const UIProgressBarNode*>(node)) {
                d.ProgressValue = bar->Value;
                d.FillColor = bar->FillColor;
                d.BackgroundColor = bar->BackgroundColor;
                d.CornerRadius = bar->CornerRadius;
            } else if (const auto* gauge = dynamic_cast<const UIRadialGaugeNode*>(node)) {
                d.GaugeValue = gauge->Value;
                d.StartAngle = gauge->StartAngle;
                d.EndAngle = gauge->EndAngle;
                d.Thickness = gauge->Thickness;
                d.GaugeColor = gauge->Color;
                d.TrackColor = gauge->TrackColor;
                d.ShowTicks = gauge->ShowTicks;
                d.TickCount = gauge->TickCount;
                d.ThresholdValue = gauge->ThresholdValue;
                d.ThresholdColor = gauge->ThresholdColor;
            } else if (const auto* box = dynamic_cast<const UIBoxContainerNode*>(node)) {
                d.Spacing = box->Spacing;
            }
            return d;
        };

        std::function<void(const UINode*)> emitPreOrder = [&](const UINode* node) {
            if (!node) return;
            def.Nodes.push_back(convertNode(node));
            for (const UINode* child : node->Children) {
                emitPreOrder(child);
            }
        };
        emitPreOrder(m_RootNode);

        for (const auto& b : m_Bindings) {
            auto it = ptrToUid.find(b.TargetNode);
            if (it == ptrToUid.end()) continue;
            UIBindingDef bd;
            bd.TargetNodeUID = it->second;
            bd.PropertyName = b.PropertyName;
            bd.Type = b.Type;
            bd.SourceKey = b.SourceKey;
            bd.SourceKeys = b.SourceKeys;
            bd.TemplateText = b.TemplateText;
            bd.TrueValue = b.TrueValue;
            bd.FalseValue = b.FalseValue;
            bd.DefaultValue = b.DefaultValue;
            def.Bindings.push_back(std::move(bd));
        }

        return def;
    }

    void UIDocument::LoadFromDefinition(const UIDocumentDef& def) {
        Clear();
        m_FileIdentityUUID = def.FileIdentityUUID;
        m_NextNodeUID = std::max<uint64_t>(1, def.NextNodeUID);

        if (def.RootUID == kInvalidNodeUID) return;

        auto instantiate = [&](auto& self, const UINodeDef& src, UINode* parent) -> void {
            std::unique_ptr<UINode> created;
            switch (src.Type) {
                case UINodeType::Canvas: {
                    auto c = std::make_unique<UICanvasNode>();
                    c->ReferenceResolution = src.ReferenceResolution;
                    c->ScaleMode = src.ScaleMode;
                    c->MatchWidthOrHeight = src.MatchWidthOrHeight;
                    created = std::move(c);
                    break;
                }
                case UINodeType::Panel: {
                    auto p = std::make_unique<UIRectangleNode>();
                    p->Style = src.Style;
                    created = std::move(p);
                    break;
                }
                case UINodeType::Text: {
                    auto t = std::make_unique<UITextNode>();
                    t->Text = src.Text;
                    t->FontPath = src.FontPath;
                    t->FontSize = src.FontSize;
                    t->Color = src.TextColor;
                    t->AutoSize = src.AutoSize;
                    t->TextAlign = src.TextAlign;
                    t->Optional = src.FontOptional;
                    created = std::move(t);
                    break;
                }
                case UINodeType::Image: {
                    auto i = std::make_unique<UIImageNode>();
                    i->TexturePath = src.TexturePath;
                    i->TintColor = src.TintColor;
                    i->Optional = src.ImageOptional;
                    created = std::move(i);
                    break;
                }
                case UINodeType::Button: {
                    auto b = std::make_unique<UIButtonNode>();
                    b->Style = src.Style;
                    b->NormalColor = src.NormalColor;
                    b->HoverColor = src.HoverColor;
                    b->PressedColor = src.PressedColor;
                    b->DisabledColor = src.DisabledColor;
                    b->OnClickAction = src.OnClickAction;
                    b->NavUp = src.NavUp;
                    b->NavDown = src.NavDown;
                    b->NavLeft = src.NavLeft;
                    b->NavRight = src.NavRight;
                    created = std::move(b);
                    break;
                }
                case UINodeType::ProgressBar: {
                    auto pb = std::make_unique<UIProgressBarNode>();
                    pb->Value = src.ProgressValue;
                    pb->FillColor = src.FillColor;
                    pb->BackgroundColor = src.BackgroundColor;
                    pb->CornerRadius = src.CornerRadius;
                    created = std::move(pb);
                    break;
                }
                case UINodeType::RadialGauge: {
                    auto rg = std::make_unique<UIRadialGaugeNode>();
                    rg->Value = src.GaugeValue;
                    rg->StartAngle = src.StartAngle;
                    rg->EndAngle = src.EndAngle;
                    rg->Thickness = src.Thickness;
                    rg->Color = src.GaugeColor;
                    rg->TrackColor = src.TrackColor;
                    rg->ShowTicks = src.ShowTicks;
                    rg->TickCount = src.TickCount;
                    rg->ThresholdValue = src.ThresholdValue;
                    rg->ThresholdColor = src.ThresholdColor;
                    created = std::move(rg);
                    break;
                }
                case UINodeType::Row:
                case UINodeType::Column: {
                    auto box = std::make_unique<UIBoxContainerNode>(src.Type == UINodeType::Column);
                    box->Spacing = src.Spacing;
                    created = std::move(box);
                    break;
                }
                case UINodeType::ScrollView: {
                    auto sv = std::make_unique<UIScrollViewNode>();
                    sv->Style = src.Style;
                    sv->HorizontalScroll = src.HorizontalScroll;
                    sv->VerticalScroll = src.VerticalScroll;
                    sv->ShowScrollbar = src.ShowScrollbar;
                    sv->ScrollSensitivity = src.ScrollSensitivity;
                    created = std::move(sv);
                    break;
                }
            }

            created->UID = src.UID;
            created->ID = src.ID;
            created->Visible = src.Visible;
            created->Enabled = src.Enabled;
            created->RaycastTarget = src.RaycastTarget;
            created->ClipChildren = src.ClipChildren;
            created->ZIndex = src.ZIndex;
            created->Margin = src.Margin;
            created->Padding = src.Padding;
            created->MinSize = src.MinSize;
            created->MaxSize = src.MaxSize;
            created->Transform = src.Transform;

            UINode* rawPtr = created.get();
            if (parent) {
                rawPtr->Parent = parent;
                parent->Children.push_back(rawPtr);
            } else if (!m_RootNode) {
                m_RootNode = rawPtr;
            }
            m_NodeArena.push_back(std::move(created));

            for (UINodeUID childUID : src.ChildUIDs) {
                if (const UINodeDef* childDef = def.FindNode(childUID)) {
                    self(self, *childDef, rawPtr);
                }
            }
        };

        if (const UINodeDef* rootDef = def.FindNode(def.RootUID)) {
            instantiate(instantiate, *rootDef, nullptr);
        }

        RebuildIDMap();
        for (const auto& b : def.Bindings) {
            UINode* target = FindNodeByUID(b.TargetNodeUID);
            if (!target) continue;
            UIPropertyBinding runtimeBinding;
            runtimeBinding.TargetNode = target;
            runtimeBinding.PropertyName = b.PropertyName;
            runtimeBinding.Type = b.Type;
            runtimeBinding.SourceKey = b.SourceKey;
            runtimeBinding.SourceKeys = b.SourceKeys;
            runtimeBinding.TemplateText = b.TemplateText;
            runtimeBinding.TrueValue = b.TrueValue;
            runtimeBinding.FalseValue = b.FalseValue;
            runtimeBinding.DefaultValue = b.DefaultValue;
            m_Bindings.push_back(std::move(runtimeBinding));
        }

        m_IsDirty = false;
        m_LayoutDirty = true;
    }

    std::shared_ptr<UIDocument> UIDocument::CloneIsolated() const {
        auto cloned = std::make_shared<UIDocument>();
        cloned->m_DefaultFont = m_DefaultFont;
        cloned->LoadFromDefinition(ToDefinition());
        cloned->m_FilePath = m_FilePath;
        cloned->m_LastWriteTime = m_LastWriteTime;
        cloned->m_IsDirty = m_IsDirty;
        return cloned;
    }

    std::shared_ptr<UIDocument> UIDocument::FromDefinition(const std::shared_ptr<const UIDocumentDef>& def) {
        if (!def) return nullptr;
        auto doc = std::make_shared<UIDocument>();
        doc->LoadFromDefinition(*def);
        return doc;
    }

    void UIDocument::UpdateLayout(const glm::vec2& viewportSize, bool force) {
        UICanvasMappingDesc desc;
        if (const auto* canvasNode = dynamic_cast<const UICanvasNode*>(m_RootNode)) {
            desc.ReferenceResolution = canvasNode->ReferenceResolution;
            desc.ScaleMode = canvasNode->ScaleMode;
            desc.MatchWidthOrHeight = canvasNode->MatchWidthOrHeight;
        }
        desc.ViewportSize = viewportSize;
        UpdateLayout(UICanvasMapping::Build(desc), force);
    }

    void UIDocument::UpdateLayout(const UICanvasMapping& mapping, bool force) {
        if (!m_RootNode) {
            m_DisplayOrder.clear();
            m_LastMapping = mapping;
            return;
        }

        const bool sameMapping =
            m_LastMapping.IsValid == mapping.IsValid &&
            m_LastMapping.ScaleMode == mapping.ScaleMode &&
            m_LastMapping.LogicalSize == mapping.LogicalSize &&
            m_LastMapping.ViewportSize == mapping.ViewportSize &&
            m_LastMapping.PhysicalSize == mapping.PhysicalSize &&
            m_LastMapping.ContentOrigin == mapping.ContentOrigin &&
            std::abs(m_LastMapping.LogicalToPhysicalScale - mapping.LogicalToPhysicalScale) <= 1e-6f &&
            std::abs(m_LastMapping.MatchWidthOrHeight - mapping.MatchWidthOrHeight) <= 1e-6f;
        if (!m_LayoutDirty && !force && sameMapping) {
            return;
        }

        std::vector<UINode*> nodePtrs;
        nodePtrs.reserve(m_NodeArena.size());
        std::vector<UINodeInstance> instances;
        instances.reserve(m_NodeArena.size());
        std::unordered_map<UINodeUID, size_t> uidToIndex;
        uidToIndex.reserve(m_NodeArena.size());

        for (const auto& up : m_NodeArena) {
            UINode* n = up.get();
            if (!n) continue;
            if (n->UID == kInvalidNodeUID) {
                n->UID = AllocateNodeUID();
            }
            const size_t idx = instances.size();
            nodePtrs.push_back(n);
            uidToIndex[n->UID] = idx;

            UINodeInstance inst;
            inst.UID = n->UID;
            ParseUINodeType(n->GetTypeName(), inst.Type);
            inst.ID = n->ID;
            inst.ParentUID = n->Parent ? n->Parent->UID : kInvalidNodeUID;
            inst.ChildUIDs.reserve(n->Children.size());
            for (const UINode* child : n->Children) {
                if (child) {
                    if (child->UID == kInvalidNodeUID) {
                        const_cast<UINode*>(child)->UID = AllocateNodeUID();
                    }
                    inst.ChildUIDs.push_back(child->UID);
                }
            }
            inst.Visible = n->Visible;
            inst.Enabled = n->Enabled;
            inst.RaycastTarget = n->RaycastTarget;
            inst.ClipChildren = n->ClipChildren;
            inst.ZIndex = n->ZIndex;
            inst.Margin = n->Margin;
            inst.Padding = n->Padding;
            inst.MinSize = n->MinSize;
            inst.MaxSize = n->MaxSize;
            inst.Transform = n->Transform;

            if (const auto* cn = dynamic_cast<const UICanvasNode*>(n)) {
                inst.ReferenceResolution = cn->ReferenceResolution;
                inst.ScaleMode = cn->ScaleMode;
                inst.MatchWidthOrHeight = cn->MatchWidthOrHeight;
            } else if (const auto* tn = dynamic_cast<const UITextNode*>(n)) {
                inst.Text = tn->Text;
                inst.FontPath = tn->FontPath;
                inst.FontSize = tn->FontSize;
                inst.AutoSize = tn->AutoSize;
                inst.FontOptional = tn->Optional;
                if (!tn->FontPath.empty()) {
                    inst.ResolvedFont = UIFontCache::ResolveFont(tn->FontPath, tn->Optional);
                }
            } else if (const auto* bn = dynamic_cast<const UIBoxContainerNode*>(n)) {
                inst.Spacing = bn->Spacing;
            } else if (const auto* sv = dynamic_cast<const UIScrollViewNode*>(n)) {
                inst.HorizontalScroll = sv->HorizontalScroll;
                inst.VerticalScroll = sv->VerticalScroll;
                inst.ScrollOffset = sv->ScrollOffset;
            }
            instances.push_back(std::move(inst));
        }

        std::vector<size_t> orderIndices;
        UILayoutEngine::Solve(instances, m_RootNode->UID, uidToIndex, mapping, m_DefaultFont, orderIndices);

        m_DisplayOrder.clear();
        m_DisplayOrder.reserve(orderIndices.size());
        for (size_t i = 0; i < instances.size(); ++i) {
            UINode* n = nodePtrs[i];
            const UINodeInstance& inst = instances[i];
            n->DesiredSize = inst.DesiredSize;
            n->ComputedRect = inst.ComputedRect;
            n->EffectiveClipRect = inst.EffectiveClipRect;
            n->HasClipRect = inst.HasClipRect;
            for (int c = 0; c < 4; ++c) n->WorldCorners[c] = inst.WorldCorners[c];
            n->VisibleInHierarchy = inst.VisibleInHierarchy;
            n->EnabledInHierarchy = inst.EnabledInHierarchy;
            n->DisplayOrder = inst.DisplayOrder;
            if (auto* sv = dynamic_cast<UIScrollViewNode*>(n)) {
                sv->ScrollOffset = inst.ScrollOffset;
                sv->ScrollContentSize = inst.ScrollContentSize;
            }
        }
        for (size_t idx : orderIndices) {
            if (idx < nodePtrs.size()) {
                m_DisplayOrder.push_back(nodePtrs[idx]->UID);
            }
        }

        m_LastMapping = mapping;
        m_ComputedDPIScale = mapping.IsValid ? mapping.LogicalToPhysicalScale : 1.0f;
        m_LayoutDirty = false;
    }

    void UIDocument::Render(Canvas2D& canvas) {
        if (!m_RootNode) return;
        for (UINodeUID uid : m_DisplayOrder) {
            UINode* node = FindNodeByUID(uid);
            if (!node || !node->VisibleInHierarchy) continue;
            if (node->HasClipRect) {
                if (node->EffectiveClipRect.Width <= 0.0f || node->EffectiveClipRect.Height <= 0.0f) {
                    continue;
                }
                canvas.PushClipRect(node->EffectiveClipRect);
            }
            node->OnDraw(canvas, m_DefaultFont);
            if (node->HasClipRect) {
                canvas.PopClipRect();
            }
        }
    }

    void UIDocument::EvaluateBindings(const UIDataContext& context) {
        for (auto& binding : m_Bindings) {
            if (!binding.TargetNode) continue;

            const UIDataValue* val = context.Get(binding.SourceKey);
            if (!val) continue;

            if (binding.HasEvaluated && (*val == binding.LastValue)) {
                continue;
            }

            binding.LastValue = *val;
            binding.HasEvaluated = true;

            if (binding.Type == UIBindingType::Direct) {
                std::visit([&](auto&& arg) {
                    using T = std::decay_t<decltype(arg)>;
                    if constexpr (std::is_same_v<T, float>) {
                        binding.TargetNode->SetPropertyFloat(binding.PropertyName, arg);
                    } else if constexpr (std::is_same_v<T, int32_t>) {
                        binding.TargetNode->SetPropertyFloat(binding.PropertyName, static_cast<float>(arg));
                        binding.TargetNode->SetProperty(binding.PropertyName, std::to_string(arg));
                    } else if constexpr (std::is_same_v<T, bool>) {
                        binding.TargetNode->SetPropertyBool(binding.PropertyName, arg);
                    } else if constexpr (std::is_same_v<T, std::string>) {
                        binding.TargetNode->SetProperty(binding.PropertyName, arg);
                    } else if constexpr (std::is_same_v<T, glm::vec4>) {
                        binding.TargetNode->SetPropertyVec4(binding.PropertyName, arg);
                    }
                }, *val);
            } else if (binding.Type == UIBindingType::Interpolated) {
                std::string result = binding.TemplateText;
                std::string placeholder = "{" + binding.SourceKey + "}";
                size_t pos = result.find(placeholder);
                if (pos != std::string::npos) {
                    std::string rep;
                    std::visit([&](auto&& arg) {
                        using T = std::decay_t<decltype(arg)>;
                        if constexpr (std::is_same_v<T, float>) {
                            char buf[32];
                            snprintf(buf, sizeof(buf), "%.1f", arg);
                            rep = buf;
                        } else if constexpr (std::is_same_v<T, int32_t>) {
                            rep = std::to_string(arg);
                        } else if constexpr (std::is_same_v<T, bool>) {
                            rep = arg ? "true" : "false";
                        } else if constexpr (std::is_same_v<T, std::string>) {
                            rep = arg;
                        }
                    }, *val);
                    result.replace(pos, placeholder.length(), rep);
                    binding.TargetNode->SetProperty(binding.PropertyName, result);
                }
            } else if (binding.Type == UIBindingType::Ternary) {
                bool cond = false;
                std::visit([&](auto&& arg) {
                    using T = std::decay_t<decltype(arg)>;
                    if constexpr (std::is_same_v<T, bool>) cond = arg;
                    else if constexpr (std::is_same_v<T, int32_t>) cond = (arg != 0);
                    else if constexpr (std::is_same_v<T, float>) cond = (arg > 0.0f);
                    else if constexpr (std::is_same_v<T, std::string>) cond = (arg == "true" || arg == "1");
                }, *val);
                binding.TargetNode->SetProperty(binding.PropertyName, cond ? binding.TrueValue : binding.FalseValue);
            }

            if (binding.PropertyName == "text" || binding.PropertyName == "visible") {
                MarkLayoutDirty();
            }
        }
    }

    static bool IsNodeVisibleInHierarchy(const UINode* node) {
        while (node) {
            if (!node->Visible) return false;
            node = node->Parent;
        }
        return true;
    }

    bool UIDocument::ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context) {
        if (m_LayoutDirty && m_LastMapping.IsValid) {
            UpdateLayout(m_LastMapping, true);
        }
        bool handled = false;
        for (auto it = m_DisplayOrder.rbegin(); it != m_DisplayOrder.rend(); ++it) {
            UINode* node = FindNodeByUID(*it);
            auto* btn = dynamic_cast<UIButtonNode*>(node);
            if (!btn) continue;
            if (!IsNodeVisibleInHierarchy(btn) || !btn->EnabledInHierarchy) {
                btn->IsHovered = false;
                btn->IsPressed = false;
                continue;
            }
            const bool insideClip = !btn->HasClipRect ||
                (btn->EffectiveClipRect.Width > 0.0f &&
                 btn->EffectiveClipRect.Height > 0.0f &&
                 btn->EffectiveClipRect.Contains(mousePos));
            const bool insideOBB = insideClip &&
                UILayoutEngine::ContainsPointOBB(btn->ComputedRect, btn->Transform, mousePos);
            if (!handled && insideOBB) {
                btn->IsHovered = true;
                btn->IsPressed = mouseDown;
                if (mouseClicked && !btn->OnClickAction.empty()) {
                    context.TriggerAction(btn->OnClickAction);
                }
                handled = true;
            } else {
                btn->IsHovered = false;
                btn->IsPressed = false;
            }
        }
        return handled;
    }

    bool UIDocument::NavigateFocus(std::string_view direction) {
        UIButtonNode* currentFocus = nullptr;
        UIButtonNode* firstButton = nullptr;

        for (const auto& node : m_NodeArena) {
            auto* btn = dynamic_cast<UIButtonNode*>(node.get());
            if (!btn || !IsNodeVisibleInHierarchy(btn) || !btn->Enabled) continue;
            if (!firstButton) firstButton = btn;
            if (btn->IsFocused) {
                currentFocus = btn;
                break;
            }
        }

        if (!currentFocus) {
            if (firstButton) {
                firstButton->IsFocused = true;
                return true;
            }
            return false;
        }

        std::string targetID;
        if (direction == "Up") targetID = currentFocus->NavUp;
        else if (direction == "Down") targetID = currentFocus->NavDown;
        else if (direction == "Left") targetID = currentFocus->NavLeft;
        else if (direction == "Right") targetID = currentFocus->NavRight;

        if (targetID.empty()) return false;

        UINode* targetNode = FindNodeByID(targetID);
        auto* targetBtn = dynamic_cast<UIButtonNode*>(targetNode);
        if (targetBtn && IsNodeVisibleInHierarchy(targetBtn) && targetBtn->Enabled) {
            currentFocus->IsFocused = false;
            targetBtn->IsFocused = true;
            return true;
        }

        return false;
    }

    bool UIDocument::ActivateFocusedButton(const UIDataContext& context) {
        for (const auto& node : m_NodeArena) {
            auto* btn = dynamic_cast<UIButtonNode*>(node.get());
            if (btn && IsNodeVisibleInHierarchy(btn) && btn->Enabled && btn->IsFocused) {
                if (!btn->OnClickAction.empty()) {
                    return context.TriggerAction(btn->OnClickAction);
                }
                return true;
            }
        }
        return false;
    }

    void UIDocument::SetFilePath(const std::string& path) {
        m_FilePath = path;
        std::error_code error;
        const auto time = std::filesystem::last_write_time(PathFromUtf8(m_FilePath), error);
        if (!error) m_LastWriteTime = time;
    }

    bool UIDocument::CheckAndHotReload() {
        if (m_IsDirty || m_FilePath.empty()) return false;
        std::error_code error;
        auto currentWriteTime = std::filesystem::last_write_time(PathFromUtf8(m_FilePath), error);
        if (error) return false;
        if (currentWriteTime > m_LastWriteTime) {
            bool ok = LoadFromFile(m_FilePath);
            if (ok) m_LayoutDirty = true;
            return ok;
        }
        return false;
    }

    std::string UIDocument::Serialize() const {
        return UIParser::SerializeDefinition(ToDefinition());
    }

    bool UIDocument::SaveToFile(const std::string& path) {
        std::string targetPath = path.empty() ? m_FilePath : path;
        if (targetPath.empty()) return false;

        UIValidationDiagnostic diag;
        UIDocumentDef def = ToDefinition();
        if (!UIParser::SaveDefinition(PathFromUtf8(targetPath), def, &diag, m_FileIdentityUUID)) {
            return false;
        }
        m_FilePath = targetPath;
        uint64_t savedID = 0;
        if (FileSystem::ReadFileIdentity(PathFromUtf8(targetPath), savedID, nullptr)) {
            m_FileIdentityUUID = savedID;
        }
        std::error_code error;
        const auto time = std::filesystem::last_write_time(PathFromUtf8(m_FilePath), error);
        if (!error) m_LastWriteTime = time;
        m_IsDirty = false;
        return true;
    }

    bool UIDocument::LoadFromFile(const std::string& path) {
        if (path.empty()) return false;
        std::string err;
        UIDocument candidate;
        candidate.m_DefaultFont = m_DefaultFont;
        if (!UIParser::ParseFile(path, candidate, &err)) {
            return false;
        }
        *this = std::move(candidate);
        m_IsDirty = false;
        m_LayoutDirty = true;
        return true;
    }

} // namespace Kite
