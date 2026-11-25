#include <Axle/UI/UIParser.hpp>
#include <Axle/BlockText.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <unordered_set>

namespace Axle {

    namespace {
        std::string_view TrimView(std::string_view s) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
            return s;
        }

        bool FailAt(UIValidationDiagnostic* outError, std::string message, const TextSourceLocation& loc, UINodeUID uid = kInvalidNodeUID) {
            if (outError) {
                outError->Message = std::move(message);
                outError->Line = loc.Line;
                outError->Column = loc.Column;
                outError->NodeUID = uid;
                outError->IsWarning = false;
            }
            return false;
        }

        bool IsQuotedString(std::string_view raw) {
            return raw.size() >= 2 && raw.front() == '"' && raw.back() == '"';
        }

        bool UnescapeQuotedString(std::string_view raw, std::string& out) {
            if (!IsQuotedString(raw)) return false;
            out.clear();
            out.reserve(raw.size() - 2);
            const std::string_view inner = raw.substr(1, raw.size() - 2);
            for (size_t i = 0; i < inner.size(); ++i) {
                if (inner[i] == '\\') {
                    if (i + 1 >= inner.size()) return false;
                    const char esc = inner[++i];
                    switch (esc) {
                        case '"': out.push_back('"'); break;
                        case '\\': out.push_back('\\'); break;
                        case '/': out.push_back('/'); break;
                        case 'n': out.push_back('\n'); break;
                        case 'r': out.push_back('\r'); break;
                        case 't': out.push_back('\t'); break;
                        case 'b': out.push_back('\b'); break;
                        case 'f': out.push_back('\f'); break;
                        default: return false;
                    }
                } else {
                    out.push_back(inner[i]);
                }
            }
            return true;
        }

        bool ParseStrictFloat(std::string_view raw, float& outVal) {
            raw = TrimView(raw);
            if (raw.empty()) return false;
            std::string s(raw);
            try {
                size_t idx = 0;
                const float v = std::stof(s, &idx);
                if (idx != s.size() || !std::isfinite(v)) return false;
                outVal = v;
                return true;
            } catch (...) {
                return false;
            }
        }

        bool ParseStrictUInt64(std::string_view raw, uint64_t& outVal) {
            raw = TrimView(raw);
            if (raw.empty()) return false;
            for (char c : raw) {
                if (!std::isdigit(static_cast<unsigned char>(c))) return false;
            }
            try {
                size_t idx = 0;
                const uint64_t v = std::stoull(std::string(raw), &idx);
                if (idx != raw.size() || v == 0) return false;
                outVal = v;
                return true;
            } catch (...) {
                return false;
            }
        }

        bool ParseStrictBool(std::string_view raw, bool& outVal) {
            raw = TrimView(raw);
            if (raw == "true") { outVal = true; return true; }
            if (raw == "false") { outVal = false; return true; }
            return false;
        }

        bool ParseFloatArray(std::string_view raw, size_t expectedCount, float* outValues) {
            raw = TrimView(raw);
            if (raw.size() < 2 || raw.front() != '[' || raw.back() != ']') return false;
            std::string_view inner = raw.substr(1, raw.size() - 2);
            size_t count = 0;
            size_t start = 0;
            while (start <= inner.size()) {
                const size_t comma = inner.find(',', start);
                const std::string_view token = (comma == std::string_view::npos)
                    ? inner.substr(start)
                    : inner.substr(start, comma - start);
                if (count >= expectedCount) return false;
                if (!ParseStrictFloat(token, outValues[count++])) return false;
                if (comma == std::string_view::npos) break;
                start = comma + 1;
            }
            return count == expectedCount;
        }

        bool ParseColorProperty(std::string_view strVal, glm::vec4& outColor) {
            return UINode::TryParseHexColor(TrimView(strVal), outColor);
        }

        bool TryExtractBinding(UINodeUID uid, std::string_view propName, std::string_view textVal,
                               UIBindingDef& outBinding, bool& outApplyInitialString, std::string& outInitialString) {
            outApplyInitialString = false;
            const size_t openBrace = textVal.find('{');
            const size_t closeBrace = textVal.rfind('}');
            if (openBrace == std::string_view::npos || closeBrace == std::string_view::npos || closeBrace <= openBrace) {
                return false;
            }

            // Reject multiple braces mixed strangely inside single direct binding; inspect every {...} span
            std::vector<std::string_view> spans;
            size_t pos = 0;
            while (pos < textVal.size()) {
                const size_t o = textVal.find('{', pos);
                if (o == std::string_view::npos) break;
                const size_t c = textVal.find('}', o + 1);
                if (c == std::string_view::npos) return false;
                spans.push_back(textVal.substr(o + 1, c - o - 1));
                pos = c + 1;
            }
            if (spans.empty()) return false;

            outBinding = UIBindingDef{};
            outBinding.TargetNodeUID = uid;
            outBinding.PropertyName = std::string(propName);

            if (spans.size() == 1 && openBrace == 0 && closeBrace == textVal.size() - 1) {
                std::string_view inner = TrimView(spans[0]);
                const size_t qmark = inner.find('?');
                const size_t colon = inner.find(':');
                if (qmark != std::string_view::npos && colon != std::string_view::npos && colon > qmark) {
                    outBinding.Type = UIBindingType::Ternary;
                    outBinding.SourceKey = std::string(TrimView(inner.substr(0, qmark)));
                    outBinding.SourceKeys = { outBinding.SourceKey };
                    outBinding.TrueValue = std::string(TrimView(inner.substr(qmark + 1, colon - qmark - 1)));
                    outBinding.FalseValue = std::string(TrimView(inner.substr(colon + 1)));
                    outApplyInitialString = true;
                    outInitialString = outBinding.FalseValue;
                    return !outBinding.SourceKey.empty();
                }

                const size_t nullCoalesce = inner.find("??");
                outBinding.Type = UIBindingType::Direct;
                if (nullCoalesce != std::string_view::npos) {
                    outBinding.SourceKey = std::string(TrimView(inner.substr(0, nullCoalesce)));
                    outBinding.DefaultValue = std::string(TrimView(inner.substr(nullCoalesce + 2)));
                } else {
                    outBinding.SourceKey = std::string(inner);
                }
                outBinding.SourceKeys = { outBinding.SourceKey };
                return !outBinding.SourceKey.empty();
            }

            outBinding.Type = UIBindingType::Interpolated;
            outBinding.TemplateText = std::string(textVal);
            for (std::string_view span : spans) {
                std::string_view clean = TrimView(span);
                const size_t nullCoalesce = clean.find("??");
                std::string key = std::string(TrimView(nullCoalesce != std::string_view::npos ? clean.substr(0, nullCoalesce) : clean));
                if (!key.empty()) {
                    if (outBinding.SourceKey.empty()) outBinding.SourceKey = key;
                    outBinding.SourceKeys.push_back(std::move(key));
                }
            }
            outApplyInitialString = true;
            outInitialString = std::string(textVal);
            return !outBinding.SourceKey.empty();
        }

        bool ReserveExplicitUIDs(const BlockTextNode& block,
                                 std::unordered_set<UINodeUID>& reservedUIDs,
                                 UIValidationDiagnostic* outError) {
            for (const auto& prop : block.Properties) {
                if (prop.Key == "uid") {
                    UINodeUID explicitUid = kInvalidNodeUID;
                    if (!ParseStrictUInt64(prop.RawValue, explicitUid)) {
                        return FailAt(outError, "Invalid 'uid' property (must be positive uint64)", prop.Source);
                    }
                    if (!reservedUIDs.insert(explicitUid).second) {
                        return FailAt(outError, "Duplicate 'uid' value: " + std::to_string(explicitUid), prop.Source, explicitUid);
                    }
                }
            }
            for (const auto& child : block.Children) {
                if (!ReserveExplicitUIDs(*child, reservedUIDs, outError)) return false;
            }
            return true;
        }

        std::string NormalizePropertyKey(std::string_view key) {
            if (key == "pos") return "position";
            if (key == "anchoredPos") return "anchoredPosition";
            if (key == "source" || key == "texturePath") return "texture";
            if (key == "fontPath") return "font";
            if (key == "action" || key == "onClickAction") return "onClick";
            if (key == "tint") return "tintColor";
            if (key == "radius") return "cornerRadius";
            if (key == "border") return "borderWidth";
            return std::string(key);
        }

        bool ApplyNodeProperty(UINodeDef& node,
                               UIDocumentDef& doc,
                               const BlockTextProperty& prop,
                               UIValidationDiagnostic* outError) {
            const std::string& key = prop.Key;
            if (key == "uid") {
                return true; // Already consumed
            }

            std::string strVal;
            const bool isString = IsQuotedString(prop.RawValue);
            if (isString && !UnescapeQuotedString(prop.RawValue, strVal)) {
                return FailAt(outError, "Malformed escaped string for '" + key + "'", prop.Source, node.UID);
            }

            if (isString) {
                UIBindingDef binding;
                bool applyInitial = false;
                std::string initialStr;
                if (key != "id" && key != "name" && key != "onClick" && key != "onClickAction" && key != "action" &&
                    TryExtractBinding(node.UID, NormalizePropertyKey(key), strVal, binding, applyInitial, initialStr)) {
                    doc.Bindings.push_back(std::move(binding));
                    if (!applyInitial) return true;
                    strVal = std::move(initialStr);
                }
            }

            // Common properties
            if (key == "id" || key == "name") {
                if (!isString) return FailAt(outError, "'" + key + "' must be a string literal", prop.Source, node.UID);
                if (node.ID.empty() || key == "id") node.ID = strVal;
                return true;
            }
            if (key == "anchor" || key == "anchors.fill" || key == "anchors.center") {
                const std::string_view anchorStr = isString ? std::string_view(strVal) : TrimView(prop.RawValue);
                if (!TryParseUIAnchor(anchorStr, node.Anchor)) {
                    return FailAt(outError, "Unknown anchor '" + std::string(anchorStr) + "'", prop.Source, node.UID);
                }
                node.Transform.SetAnchorPreset(node.Anchor);
                return true;
            }
            if (key == "visible") {
                if (!ParseStrictBool(prop.RawValue, node.Visible)) {
                    return FailAt(outError, "'visible' expects true or false", prop.Source, node.UID);
                }
                return true;
            }
            if (key == "enabled") {
                if (!ParseStrictBool(prop.RawValue, node.Enabled)) {
                    return FailAt(outError, "'enabled' expects true or false", prop.Source, node.UID);
                }
                return true;
            }
            if (key == "raycastTarget") {
                if (!ParseStrictBool(prop.RawValue, node.RaycastTarget)) {
                    return FailAt(outError, "'raycastTarget' expects true or false", prop.Source, node.UID);
                }
                return true;
            }
            if (key == "clipChildren") {
                if (!ParseStrictBool(prop.RawValue, node.ClipChildren)) {
                    return FailAt(outError, "'clipChildren' expects true or false", prop.Source, node.UID);
                }
                return true;
            }
            if (key == "useRectTransform") {
                bool enable = false;
                if (!ParseStrictBool(prop.RawValue, enable)) {
                    return FailAt(outError, "'useRectTransform' expects true or false", prop.Source, node.UID);
                }
                node.UseRectTransform = enable;
                return true;
            }
            if (key == "optional") {
                bool opt = false;
                if (!ParseStrictBool(prop.RawValue, opt)) {
                    return FailAt(outError, "'optional' expects true or false", prop.Source, node.UID);
                }
                if (node.Type == UINodeType::Text) node.FontOptional = opt;
                else if (node.Type == UINodeType::Image) node.ImageOptional = opt;
                return true;
            }
            if (key == "fontOptional" && node.Type == UINodeType::Text) {
                if (!ParseStrictBool(prop.RawValue, node.FontOptional)) {
                    return FailAt(outError, "'fontOptional' expects true or false", prop.Source, node.UID);
                }
                return true;
            }
            if (key == "imageOptional" && node.Type == UINodeType::Image) {
                if (!ParseStrictBool(prop.RawValue, node.ImageOptional)) {
                    return FailAt(outError, "'imageOptional' expects true or false", prop.Source, node.UID);
                }
                return true;
            }

            auto parseVec2 = [&](glm::vec2& out) -> bool {
                float vals[2]{};
                if (!ParseFloatArray(prop.RawValue, 2, vals)) {
                    return FailAt(outError, "'" + key + "' expects a finite [x, y] array", prop.Source, node.UID);
                }
                out = { vals[0], vals[1] };
                return true;
            };

            if (key == "position" || key == "pos") {
                return parseVec2(node.Position);
            }
            if (key == "size") {
                return parseVec2(node.Size);
            }
            if (key == "minSize") return parseVec2(node.MinSize);
            if (key == "maxSize") return parseVec2(node.MaxSize);
            if (key == "anchorMin") { node.UseRectTransform = true; return parseVec2(node.Transform.AnchorMin); }
            if (key == "anchorMax") { node.UseRectTransform = true; return parseVec2(node.Transform.AnchorMax); }
            if (key == "pivot") { node.UseRectTransform = true; return parseVec2(node.Transform.Pivot); }
            if (key == "anchoredPosition" || key == "anchoredPos") { node.UseRectTransform = true; return parseVec2(node.Transform.AnchoredPosition); }
            if (key == "sizeDelta") { node.UseRectTransform = true; return parseVec2(node.Transform.SizeDelta); }
            if (key == "scale") return parseVec2(node.Transform.Scale);

            if (key == "x" || key == "y" || key == "width" || key == "height" || key == "rotation" || key == "zIndex") {
                float v = 0.0f;
                if (!ParseStrictFloat(prop.RawValue, v)) {
                    return FailAt(outError, "'" + key + "' expects a finite number", prop.Source, node.UID);
                }
                if (key == "x") node.Position.x = v;
                else if (key == "y") node.Position.y = v;
                else if (key == "width") node.Size.x = v;
                else if (key == "height") node.Size.y = v;
                else if (key == "rotation") node.Transform.Rotation = v;
                else if (key == "zIndex") node.ZIndex = static_cast<int32_t>(std::round(v));
                return true;
            }
            if (key == "margin" || key == "padding") {
                float vals[4]{};
                float scalar = 0.0f;
                if (ParseFloatArray(prop.RawValue, 4, vals)) {
                    if (key == "margin") node.Margin = { vals[0], vals[1], vals[2], vals[3] };
                    else node.Padding = { vals[0], vals[1], vals[2], vals[3] };
                    return true;
                }
                if (ParseStrictFloat(prop.RawValue, scalar)) {
                    if (key == "margin") node.Margin = glm::vec4(scalar);
                    else node.Padding = glm::vec4(scalar);
                    return true;
                }
                return FailAt(outError, "'" + key + "' expects scalar float or [l, t, r, b]", prop.Source, node.UID);
            }

            // Node-specific properties
            switch (node.Type) {
                case UINodeType::Canvas:
                    if (key == "referenceResolution") return parseVec2(node.ReferenceResolution);
                    if (key == "referenceWidth") {
                        float v = 0.0f;
                        if (!ParseStrictFloat(prop.RawValue, v)) return FailAt(outError, "Invalid referenceWidth", prop.Source, node.UID);
                        node.ReferenceResolution.x = v;
                        return true;
                    }
                    if (key == "referenceHeight") {
                        float v = 0.0f;
                        if (!ParseStrictFloat(prop.RawValue, v)) return FailAt(outError, "Invalid referenceHeight", prop.Source, node.UID);
                        node.ReferenceResolution.y = v;
                        return true;
                    }
                    if (key == "scaleMode") {
                        const std::string_view m = isString ? std::string_view(strVal) : TrimView(prop.RawValue);
                        if (!TryParseUICanvasScaleMode(m, node.ScaleMode)) {
                            return FailAt(outError, "Unknown canvas scaleMode '" + std::string(m) + "'", prop.Source, node.UID);
                        }
                        return true;
                    }
                    if (key == "matchWidthOrHeight") {
                        float v = 0.5f;
                        if (!ParseStrictFloat(prop.RawValue, v)) return FailAt(outError, "Invalid matchWidthOrHeight", prop.Source, node.UID);
                        node.MatchWidthOrHeight = v;
                        return true;
                    }
                    break;

                case UINodeType::Panel:
                    if (key == "color" || key == "backgroundColor") {
                        if (!ParseColorProperty(isString ? strVal : prop.RawValue, node.Style.BackgroundColor)) {
                            return FailAt(outError, "Invalid hex color for '" + key + "'", prop.Source, node.UID);
                        }
                        return true;
                    }
                    if (key == "borderColor") {
                        if (!ParseColorProperty(isString ? strVal : prop.RawValue, node.Style.BorderColor)) {
                            return FailAt(outError, "Invalid hex color for 'borderColor'", prop.Source, node.UID);
                        }
                        return true;
                    }
                    if (key == "cornerRadius" || key == "radius") {
                        return ParseStrictFloat(prop.RawValue, node.Style.CornerRadius) ||
                               FailAt(outError, "Invalid cornerRadius", prop.Source, node.UID);
                    }
                    if (key == "borderWidth" || key == "border") {
                        return ParseStrictFloat(prop.RawValue, node.Style.BorderWidth) ||
                               FailAt(outError, "Invalid borderWidth", prop.Source, node.UID);
                    }
                    break;

                case UINodeType::Text:
                    if (key == "text") {
                        if (!isString) return FailAt(outError, "'text' must be a string literal", prop.Source, node.UID);
                        node.Text = strVal;
                        return true;
                    }
                    if (key == "font" || key == "fontPath") {
                        if (!isString) return FailAt(outError, "'" + key + "' must be a string literal", prop.Source, node.UID);
                        node.FontPath = strVal;
                        return true;
                    }
                    if (key == "fontSize") {
                        return ParseStrictFloat(prop.RawValue, node.FontSize) ||
                               FailAt(outError, "Invalid fontSize", prop.Source, node.UID);
                    }
                    if (key == "color") {
                        if (!ParseColorProperty(isString ? strVal : prop.RawValue, node.TextColor)) {
                            return FailAt(outError, "Invalid hex color for 'color'", prop.Source, node.UID);
                        }
                        return true;
                    }
                    if (key == "autoSize") {
                        return ParseStrictBool(prop.RawValue, node.AutoSize) ||
                               FailAt(outError, "'autoSize' expects true or false", prop.Source, node.UID);
                    }
                    if (key == "textAlign") {
                        const std::string_view a = isString ? std::string_view(strVal) : TrimView(prop.RawValue);
                        return TryParseUITextAlign(a, node.TextAlign) ||
                               FailAt(outError, "Unknown textAlign '" + std::string(a) + "'", prop.Source, node.UID);
                    }
                    break;

                case UINodeType::Image:
                    if (key == "texture" || key == "source" || key == "texturePath") {
                        if (!isString) return FailAt(outError, "'" + key + "' must be a string literal", prop.Source, node.UID);
                        node.TexturePath = strVal;
                        return true;
                    }
                    if (key == "tint" || key == "tintColor" || key == "color") {
                        if (!ParseColorProperty(isString ? strVal : prop.RawValue, node.TintColor)) {
                            return FailAt(outError, "Invalid hex color for '" + key + "'", prop.Source, node.UID);
                        }
                        return true;
                    }
                    break;

                case UINodeType::Button:
                    if (key == "normalColor" || key == "color" || key == "backgroundColor") {
                        if (!ParseColorProperty(isString ? strVal : prop.RawValue, node.NormalColor)) {
                            return FailAt(outError, "Invalid hex color for '" + key + "'", prop.Source, node.UID);
                        }
                        node.Style.BackgroundColor = node.NormalColor;
                        return true;
                    }
                    if (key == "hoverColor") {
                        return ParseColorProperty(isString ? strVal : prop.RawValue, node.HoverColor) ||
                               FailAt(outError, "Invalid hoverColor", prop.Source, node.UID);
                    }
                    if (key == "pressedColor") {
                        return ParseColorProperty(isString ? strVal : prop.RawValue, node.PressedColor) ||
                               FailAt(outError, "Invalid pressedColor", prop.Source, node.UID);
                    }
                    if (key == "disabledColor") {
                        return ParseColorProperty(isString ? strVal : prop.RawValue, node.DisabledColor) ||
                               FailAt(outError, "Invalid disabledColor", prop.Source, node.UID);
                    }
                    if (key == "borderColor") {
                        return ParseColorProperty(isString ? strVal : prop.RawValue, node.Style.BorderColor) ||
                               FailAt(outError, "Invalid borderColor", prop.Source, node.UID);
                    }
                    if (key == "cornerRadius" || key == "radius") {
                        return ParseStrictFloat(prop.RawValue, node.Style.CornerRadius) ||
                               FailAt(outError, "Invalid cornerRadius", prop.Source, node.UID);
                    }
                    if (key == "borderWidth" || key == "border") {
                        return ParseStrictFloat(prop.RawValue, node.Style.BorderWidth) ||
                               FailAt(outError, "Invalid borderWidth", prop.Source, node.UID);
                    }
                    if (key == "onClick" || key == "onClickAction" || key == "action") {
                        if (!isString) return FailAt(outError, "'" + key + "' must be a string literal", prop.Source, node.UID);
                        node.OnClickAction = strVal;
                        return true;
                    }
                    if (key == "navUp" || key == "navDown" || key == "navLeft" || key == "navRight") {
                        if (!isString) return FailAt(outError, "'" + key + "' must be a string literal", prop.Source, node.UID);
                        if (key == "navUp") node.NavUp = strVal;
                        else if (key == "navDown") node.NavDown = strVal;
                        else if (key == "navLeft") node.NavLeft = strVal;
                        else node.NavRight = strVal;
                        return true;
                    }
                    break;

                case UINodeType::ProgressBar:
                    if (key == "value") {
                        float v = 0.0f;
                        if (!ParseStrictFloat(prop.RawValue, v)) return FailAt(outError, "Invalid ProgressBar value", prop.Source, node.UID);
                        node.ProgressValue = std::clamp(v, 0.0f, 1.0f);
                        return true;
                    }
                    if (key == "fillColor" || key == "color") {
                        return ParseColorProperty(isString ? strVal : prop.RawValue, node.FillColor) ||
                               FailAt(outError, "Invalid fillColor", prop.Source, node.UID);
                    }
                    if (key == "backgroundColor") {
                        return ParseColorProperty(isString ? strVal : prop.RawValue, node.BackgroundColor) ||
                               FailAt(outError, "Invalid backgroundColor", prop.Source, node.UID);
                    }
                    if (key == "cornerRadius" || key == "radius") {
                        return ParseStrictFloat(prop.RawValue, node.CornerRadius) ||
                               FailAt(outError, "Invalid cornerRadius", prop.Source, node.UID);
                    }
                    break;

                case UINodeType::RadialGauge:
                    if (key == "value") {
                        float v = 0.0f;
                        if (!ParseStrictFloat(prop.RawValue, v)) return FailAt(outError, "Invalid RadialGauge value", prop.Source, node.UID);
                        node.GaugeValue = std::clamp(v, 0.0f, 1.0f);
                        return true;
                    }
                    if (key == "startAngle") return ParseStrictFloat(prop.RawValue, node.StartAngle) || FailAt(outError, "Invalid startAngle", prop.Source, node.UID);
                    if (key == "endAngle") return ParseStrictFloat(prop.RawValue, node.EndAngle) || FailAt(outError, "Invalid endAngle", prop.Source, node.UID);
                    if (key == "thickness") return ParseStrictFloat(prop.RawValue, node.Thickness) || FailAt(outError, "Invalid thickness", prop.Source, node.UID);
                    if (key == "color" || key == "fillColor") return ParseColorProperty(isString ? strVal : prop.RawValue, node.GaugeColor) || FailAt(outError, "Invalid gauge color", prop.Source, node.UID);
                    if (key == "trackColor") return ParseColorProperty(isString ? strVal : prop.RawValue, node.TrackColor) || FailAt(outError, "Invalid trackColor", prop.Source, node.UID);
                    if (key == "thresholdColor") return ParseColorProperty(isString ? strVal : prop.RawValue, node.ThresholdColor) || FailAt(outError, "Invalid thresholdColor", prop.Source, node.UID);
                    if (key == "showTicks") return ParseStrictBool(prop.RawValue, node.ShowTicks) || FailAt(outError, "Invalid showTicks", prop.Source, node.UID);
                    if (key == "tickCount") {
                        float v = 16.0f;
                        if (!ParseStrictFloat(prop.RawValue, v) || v < 1.0f) return FailAt(outError, "Invalid tickCount", prop.Source, node.UID);
                        node.TickCount = static_cast<int32_t>(std::round(v));
                        return true;
                    }
                    if (key == "thresholdValue") {
                        float v = 1.0f;
                        if (!ParseStrictFloat(prop.RawValue, v)) return FailAt(outError, "Invalid thresholdValue", prop.Source, node.UID);
                        node.ThresholdValue = std::clamp(v, 0.0f, 1.0f);
                        return true;
                    }
                    break;

                case UINodeType::Row:
                case UINodeType::Column:
                    if (key == "spacing") return ParseStrictFloat(prop.RawValue, node.Spacing) || FailAt(outError, "Invalid spacing", prop.Source, node.UID);
                    break;

                case UINodeType::ScrollView:
                    if (key == "horizontalScroll") return ParseStrictBool(prop.RawValue, node.HorizontalScroll) || FailAt(outError, "Invalid horizontalScroll", prop.Source, node.UID);
                    if (key == "verticalScroll") return ParseStrictBool(prop.RawValue, node.VerticalScroll) || FailAt(outError, "Invalid verticalScroll", prop.Source, node.UID);
                    if (key == "showScrollbar") return ParseStrictBool(prop.RawValue, node.ShowScrollbar) || FailAt(outError, "Invalid showScrollbar", prop.Source, node.UID);
                    if (key == "scrollSensitivity") return ParseStrictFloat(prop.RawValue, node.ScrollSensitivity) || FailAt(outError, "Invalid scrollSensitivity", prop.Source, node.UID);
                    if (key == "color" || key == "backgroundColor") return ParseColorProperty(isString ? strVal : prop.RawValue, node.Style.BackgroundColor) || FailAt(outError, "Invalid backgroundColor", prop.Source, node.UID);
                    if (key == "borderColor") return ParseColorProperty(isString ? strVal : prop.RawValue, node.Style.BorderColor) || FailAt(outError, "Invalid borderColor", prop.Source, node.UID);
                    if (key == "cornerRadius" || key == "radius") return ParseStrictFloat(prop.RawValue, node.Style.CornerRadius) || FailAt(outError, "Invalid cornerRadius", prop.Source, node.UID);
                    if (key == "borderWidth" || key == "border") return ParseStrictFloat(prop.RawValue, node.Style.BorderWidth) || FailAt(outError, "Invalid borderWidth", prop.Source, node.UID);
                    break;
            }

            return FailAt(outError,
                          std::string("Unknown property '") + key + "' on " + UINodeTypeToString(node.Type),
                          prop.Source,
                          node.UID);
        }

        bool ConvertBlockRecursive(const BlockTextNode& block,
                                   UINodeUID parentUID,
                                   size_t depth,
                                   UIDocumentDef& doc,
                                   const std::unordered_set<UINodeUID>& reservedUIDs,
                                   UINodeUID& outCreatedUID,
                                   UIValidationDiagnostic* outError) {
            if (depth > UIDocumentDef::kMaxTreeDepth) {
                return FailAt(outError, "UI tree nesting exceeds maximum depth of 64", block.Source);
            }

            UINodeType nodeType = UINodeType::Panel;
            if (!ParseUINodeType(block.Type, nodeType)) {
                return FailAt(outError, "Unknown UI node type '" + block.Type + "'", block.Source);
            }
            if (depth > 0 && nodeType == UINodeType::Canvas) {
                return FailAt(outError, "Nested Canvas block is not permitted inside another Canvas", block.Source);
            }

            UINodeUID explicitUID = kInvalidNodeUID;
            for (const auto& prop : block.Properties) {
                if (prop.Key == "uid") {
                    ParseStrictUInt64(prop.RawValue, explicitUID);
                    break;
                }
            }

            UINodeUID uid = explicitUID;
            if (uid == kInvalidNodeUID) {
                while (doc.NextNodeUID == kInvalidNodeUID || reservedUIDs.contains(doc.NextNodeUID) || doc.FindNode(doc.NextNodeUID) != nullptr) {
                    ++doc.NextNodeUID;
                }
                uid = doc.NextNodeUID++;
            } else {
                doc.NextNodeUID = std::max(doc.NextNodeUID, uid + 1);
            }

            UINodeDef node = UINodeDef::CreateDefault(nodeType, uid);
            node.ParentUID = parentUID;

            for (const auto& prop : block.Properties) {
                if (!ApplyNodeProperty(node, doc, prop, outError)) {
                    return false;
                }
            }

            const size_t nodeIndex = doc.Nodes.size();
            doc.Nodes.push_back(std::move(node));

            for (const auto& childBlock : block.Children) {
                UINodeUID childUID = kInvalidNodeUID;
                if (!ConvertBlockRecursive(*childBlock, uid, depth + 1, doc, reservedUIDs, childUID, outError)) {
                    return false;
                }
                doc.Nodes[nodeIndex].ChildUIDs.push_back(childUID);
            }

            outCreatedUID = uid;
            return true;
        }

        std::string FormatFloat(float val) {
            if (std::abs(val) < 1e-6f) val = 0.0f;
            if (std::abs(val - std::round(val)) < 1e-4f) {
                return std::to_string(static_cast<long long>(std::round(val)));
            }
            char buf[32];
            snprintf(buf, sizeof(buf), "%.3f", val);
            std::string s(buf);
            while (s.find('.') != std::string::npos && (s.back() == '0' || s.back() == '.')) {
                const bool wasDot = (s.back() == '.');
                s.pop_back();
                if (wasDot) break;
            }
            return s;
        }

        std::string FormatBindingExpr(const UIBindingDef& b) {
            if (b.Type == UIBindingType::Direct) {
                if (!b.DefaultValue.empty()) return "{" + b.SourceKey + " ?? " + b.DefaultValue + "}";
                return "{" + b.SourceKey + "}";
            }
            if (b.Type == UIBindingType::Interpolated) {
                return b.TemplateText;
            }
            return "{" + b.SourceKey + " ? " + b.TrueValue + " : " + b.FalseValue + "}";
        }

        void SerializeNodeDefRecursive(const UINodeDef& node, const UIDocumentDef& doc, int level, std::stringstream& ss) {
            const std::string ind(static_cast<size_t>(level) * 4, ' ');
            const std::string propInd = ind + "    ";

            ss << ind << UINodeTypeBlockName(node.Type) << " {\n";
            if (node.UID != kInvalidNodeUID) {
                ss << propInd << "uid: " << node.UID << "\n";
            }
            if (!node.ID.empty()) {
                ss << propInd << "id: " << BlockText::QuoteString(node.ID) << "\n";
            }

            auto getBindingExpr = [&](std::string_view propName) -> std::string {
                for (const auto& b : doc.Bindings) {
                    if (b.TargetNodeUID == node.UID && b.PropertyName == propName) {
                        return FormatBindingExpr(b);
                    }
                }
                return {};
            };

            if (const std::string visBinding = getBindingExpr("visible"); !visBinding.empty()) {
                ss << propInd << "visible: " << BlockText::QuoteString(visBinding) << "\n";
            } else if (!node.Visible) {
                ss << propInd << "visible: false\n";
            }

            if (const std::string enabledBinding = getBindingExpr("enabled"); !enabledBinding.empty()) {
                ss << propInd << "enabled: " << BlockText::QuoteString(enabledBinding) << "\n";
            } else if (!node.Enabled) {
                ss << propInd << "enabled: false\n";
            }

            const UINodeDef defaults = UINodeDef::CreateDefault(node.Type, node.UID);
            if (node.RaycastTarget != defaults.RaycastTarget) {
                ss << propInd << "raycastTarget: " << (node.RaycastTarget ? "true" : "false") << "\n";
            }
            if (node.ClipChildren != defaults.ClipChildren) {
                ss << propInd << "clipChildren: " << (node.ClipChildren ? "true" : "false") << "\n";
            }
            if (node.ZIndex != 0) {
                ss << propInd << "zIndex: " << node.ZIndex << "\n";
            }

            if (node.UseRectTransform) {
                ss << propInd << "useRectTransform: true\n";
                ss << propInd << "anchorMin: [" << FormatFloat(node.Transform.AnchorMin.x) << ", " << FormatFloat(node.Transform.AnchorMin.y) << "]\n";
                ss << propInd << "anchorMax: [" << FormatFloat(node.Transform.AnchorMax.x) << ", " << FormatFloat(node.Transform.AnchorMax.y) << "]\n";
                ss << propInd << "pivot: [" << FormatFloat(node.Transform.Pivot.x) << ", " << FormatFloat(node.Transform.Pivot.y) << "]\n";
                ss << propInd << "anchoredPosition: [" << FormatFloat(node.Transform.AnchoredPosition.x) << ", " << FormatFloat(node.Transform.AnchoredPosition.y) << "]\n";
                ss << propInd << "sizeDelta: [" << FormatFloat(node.Transform.SizeDelta.x) << ", " << FormatFloat(node.Transform.SizeDelta.y) << "]\n";
                if (std::abs(node.Transform.Rotation) > 1e-4f) {
                    ss << propInd << "rotation: " << FormatFloat(node.Transform.Rotation) << "\n";
                }
                if (std::abs(node.Transform.Scale.x - 1.0f) > 1e-4f || std::abs(node.Transform.Scale.y - 1.0f) > 1e-4f) {
                    ss << propInd << "scale: [" << FormatFloat(node.Transform.Scale.x) << ", " << FormatFloat(node.Transform.Scale.y) << "]\n";
                }
            } else {
                ss << propInd << "position: [" << FormatFloat(node.Position.x) << ", " << FormatFloat(node.Position.y) << "]\n";
                ss << propInd << "size: [" << FormatFloat(node.Size.x) << ", " << FormatFloat(node.Size.y) << "]\n";
                if (node.Anchor != defaults.Anchor) {
                    ss << propInd << "anchor: " << BlockText::QuoteString(UIAnchorToString(node.Anchor)) << "\n";
                }
            }

            if (node.Margin != glm::vec4(0.0f)) {
                ss << propInd << "margin: [" << FormatFloat(node.Margin.x) << ", " << FormatFloat(node.Margin.y)
                   << ", " << FormatFloat(node.Margin.z) << ", " << FormatFloat(node.Margin.w) << "]\n";
            }
            if (node.Padding != glm::vec4(0.0f)) {
                ss << propInd << "padding: [" << FormatFloat(node.Padding.x) << ", " << FormatFloat(node.Padding.y)
                   << ", " << FormatFloat(node.Padding.z) << ", " << FormatFloat(node.Padding.w) << "]\n";
            }
            if (node.MinSize != glm::vec2(0.0f)) {
                ss << propInd << "minSize: [" << FormatFloat(node.MinSize.x) << ", " << FormatFloat(node.MinSize.y) << "]\n";
            }
            if (node.MaxSize != glm::vec2(0.0f)) {
                ss << propInd << "maxSize: [" << FormatFloat(node.MaxSize.x) << ", " << FormatFloat(node.MaxSize.y) << "]\n";
            }

            switch (node.Type) {
                case UINodeType::Canvas:
                    ss << propInd << "referenceResolution: [" << FormatFloat(node.ReferenceResolution.x) << ", " << FormatFloat(node.ReferenceResolution.y) << "]\n";
                    if (node.ScaleMode != UICanvasScaleMode::ScaleWithScreenSize) {
                        ss << propInd << "scaleMode: " << BlockText::QuoteString(UICanvasScaleModeToString(node.ScaleMode)) << "\n";
                    }
                    if (std::abs(node.MatchWidthOrHeight - 0.5f) > 1e-4f) {
                        ss << propInd << "matchWidthOrHeight: " << FormatFloat(node.MatchWidthOrHeight) << "\n";
                    }
                    break;

                case UINodeType::Button:
                    if (const std::string colBinding = getBindingExpr("color"); !colBinding.empty()) {
                        ss << propInd << "normalColor: " << BlockText::QuoteString(colBinding) << "\n";
                    } else {
                        ss << propInd << "normalColor: " << BlockText::QuoteString(UINode::ToHexColor(node.NormalColor)) << "\n";
                    }
                    ss << propInd << "hoverColor: " << BlockText::QuoteString(UINode::ToHexColor(node.HoverColor)) << "\n";
                    ss << propInd << "pressedColor: " << BlockText::QuoteString(UINode::ToHexColor(node.PressedColor)) << "\n";
                    if (node.DisabledColor != defaults.DisabledColor) {
                        ss << propInd << "disabledColor: " << BlockText::QuoteString(UINode::ToHexColor(node.DisabledColor)) << "\n";
                    }
                    if (node.Style.CornerRadius > 0.0f) {
                        ss << propInd << "cornerRadius: " << FormatFloat(node.Style.CornerRadius) << "\n";
                    }
                    if (node.Style.BorderWidth > 0.0f) {
                        ss << propInd << "borderWidth: " << FormatFloat(node.Style.BorderWidth) << "\n";
                        ss << propInd << "borderColor: " << BlockText::QuoteString(UINode::ToHexColor(node.Style.BorderColor)) << "\n";
                    }
                    if (!node.OnClickAction.empty()) ss << propInd << "onClick: " << BlockText::QuoteString(node.OnClickAction) << "\n";
                    if (!node.NavUp.empty()) ss << propInd << "navUp: " << BlockText::QuoteString(node.NavUp) << "\n";
                    if (!node.NavDown.empty()) ss << propInd << "navDown: " << BlockText::QuoteString(node.NavDown) << "\n";
                    if (!node.NavLeft.empty()) ss << propInd << "navLeft: " << BlockText::QuoteString(node.NavLeft) << "\n";
                    if (!node.NavRight.empty()) ss << propInd << "navRight: " << BlockText::QuoteString(node.NavRight) << "\n";
                    break;

                case UINodeType::Panel:
                    if (const std::string colBinding = getBindingExpr("color"); !colBinding.empty()) {
                        ss << propInd << "color: " << BlockText::QuoteString(colBinding) << "\n";
                    } else {
                        ss << propInd << "color: " << BlockText::QuoteString(UINode::ToHexColor(node.Style.BackgroundColor)) << "\n";
                    }
                    if (node.Style.CornerRadius > 0.0f) ss << propInd << "cornerRadius: " << FormatFloat(node.Style.CornerRadius) << "\n";
                    if (node.Style.BorderWidth > 0.0f) {
                        ss << propInd << "borderWidth: " << FormatFloat(node.Style.BorderWidth) << "\n";
                        ss << propInd << "borderColor: " << BlockText::QuoteString(UINode::ToHexColor(node.Style.BorderColor)) << "\n";
                    }
                    break;

                case UINodeType::Text:
                    if (const std::string textBinding = getBindingExpr("text"); !textBinding.empty()) {
                        ss << propInd << "text: " << BlockText::QuoteString(textBinding) << "\n";
                    } else {
                        ss << propInd << "text: " << BlockText::QuoteString(node.Text) << "\n";
                    }
                    if (!node.FontPath.empty()) ss << propInd << "font: " << BlockText::QuoteString(node.FontPath) << "\n";
                    ss << propInd << "fontSize: " << FormatFloat(node.FontSize) << "\n";
                    if (const std::string colBinding = getBindingExpr("color"); !colBinding.empty()) {
                        ss << propInd << "color: " << BlockText::QuoteString(colBinding) << "\n";
                    } else {
                        ss << propInd << "color: " << BlockText::QuoteString(UINode::ToHexColor(node.TextColor)) << "\n";
                    }
                    ss << propInd << "autoSize: " << (node.AutoSize ? "true" : "false") << "\n";
                    if (node.TextAlign != UITextAlign::Left) ss << propInd << "textAlign: " << BlockText::QuoteString(UITextAlignToString(node.TextAlign)) << "\n";
                    if (node.FontOptional) ss << propInd << "optional: true\n";
                    break;

                case UINodeType::Image:
                    if (!node.TexturePath.empty()) ss << propInd << "texture: " << BlockText::QuoteString(node.TexturePath) << "\n";
                    ss << propInd << "tintColor: " << BlockText::QuoteString(UINode::ToHexColor(node.TintColor)) << "\n";
                    if (node.ImageOptional) ss << propInd << "optional: true\n";
                    break;

                case UINodeType::ProgressBar:
                    if (const std::string valBinding = getBindingExpr("value"); !valBinding.empty()) {
                        ss << propInd << "value: " << BlockText::QuoteString(valBinding) << "\n";
                    } else {
                        ss << propInd << "value: " << FormatFloat(node.ProgressValue) << "\n";
                    }
                    ss << propInd << "fillColor: " << BlockText::QuoteString(UINode::ToHexColor(node.FillColor)) << "\n";
                    ss << propInd << "backgroundColor: " << BlockText::QuoteString(UINode::ToHexColor(node.BackgroundColor)) << "\n";
                    if (node.CornerRadius > 0.0f) ss << propInd << "cornerRadius: " << FormatFloat(node.CornerRadius) << "\n";
                    break;

                case UINodeType::RadialGauge:
                    if (const std::string valBinding = getBindingExpr("value"); !valBinding.empty()) {
                        ss << propInd << "value: " << BlockText::QuoteString(valBinding) << "\n";
                    } else {
                        ss << propInd << "value: " << FormatFloat(node.GaugeValue) << "\n";
                    }
                    ss << propInd << "startAngle: " << FormatFloat(node.StartAngle) << "\n";
                    ss << propInd << "endAngle: " << FormatFloat(node.EndAngle) << "\n";
                    ss << propInd << "thickness: " << FormatFloat(node.Thickness) << "\n";
                    if (const std::string colBinding = getBindingExpr("color"); !colBinding.empty()) {
                        ss << propInd << "color: " << BlockText::QuoteString(colBinding) << "\n";
                    } else {
                        ss << propInd << "color: " << BlockText::QuoteString(UINode::ToHexColor(node.GaugeColor)) << "\n";
                    }
                    ss << propInd << "trackColor: " << BlockText::QuoteString(UINode::ToHexColor(node.TrackColor)) << "\n";
                    if (node.ShowTicks) {
                        ss << propInd << "showTicks: true\n";
                        ss << propInd << "tickCount: " << node.TickCount << "\n";
                    }
                    if (node.ThresholdValue < 1.0f) {
                        ss << propInd << "thresholdValue: " << FormatFloat(node.ThresholdValue) << "\n";
                        ss << propInd << "thresholdColor: " << BlockText::QuoteString(UINode::ToHexColor(node.ThresholdColor)) << "\n";
                    }
                    break;

                case UINodeType::Row:
                case UINodeType::Column:
                    if (node.Spacing > 0.0f) ss << propInd << "spacing: " << FormatFloat(node.Spacing) << "\n";
                    break;

                case UINodeType::ScrollView:
                    if (node.HorizontalScroll) ss << propInd << "horizontalScroll: true\n";
                    if (!node.VerticalScroll) ss << propInd << "verticalScroll: false\n";
                    if (!node.ShowScrollbar) ss << propInd << "showScrollbar: false\n";
                    if (std::abs(node.ScrollSensitivity - 24.0f) > 1e-4f) {
                        ss << propInd << "scrollSensitivity: " << FormatFloat(node.ScrollSensitivity) << "\n";
                    }
                    if (node.Style.BackgroundColor.a > 0.0f) {
                        ss << propInd << "backgroundColor: " << BlockText::QuoteString(UINode::ToHexColor(node.Style.BackgroundColor)) << "\n";
                    }
                    if (node.Style.CornerRadius > 0.0f) ss << propInd << "cornerRadius: " << FormatFloat(node.Style.CornerRadius) << "\n";
                    if (node.Style.BorderWidth > 0.0f) {
                        ss << propInd << "borderWidth: " << FormatFloat(node.Style.BorderWidth) << "\n";
                        ss << propInd << "borderColor: " << BlockText::QuoteString(UINode::ToHexColor(node.Style.BorderColor)) << "\n";
                    }
                    break;
            }

            for (UINodeUID childUID : node.ChildUIDs) {
                if (const auto* child = doc.FindNode(childUID)) {
                    ss << "\n";
                    SerializeNodeDefRecursive(*child, doc, level + 1, ss);
                }
            }

            ss << ind << "}\n";
        }
    } // namespace

    bool UIParser::ParseDefinition(std::string_view source, UIDocumentDef& outDocument, UIValidationDiagnostic* outError) {
        outDocument = UIDocumentDef{};
        if (source.rfind("# AxleFileIdentity:", 0) == 0) {
            std::string idErr;
            if (!FileSystem::ParseFileIdentity(source, outDocument.FileIdentityUUID, &idErr)) {
                return FailAt(outError, idErr, TextSourceLocation{ 0, 1, 1 });
            }
        }

        std::shared_ptr<BlockTextNode> rootBlock;
        std::string btError;
        TextSourceLocation btLoc{};
        if (!BlockText::Parse(source, rootBlock, &btError, &btLoc) || !rootBlock) {
            return FailAt(outError, btError.empty() ? "Failed to parse Canvas BlockText" : std::move(btError), btLoc);
        }
        if (rootBlock->Type != "Canvas") {
            return FailAt(outError, "Canvas asset root block must be 'Canvas', got '" + rootBlock->Type + "'", rootBlock->Source);
        }

        std::unordered_set<UINodeUID> reservedUIDs;
        if (!ReserveExplicitUIDs(*rootBlock, reservedUIDs, outError)) {
            return false;
        }

        UINodeUID rootUID = kInvalidNodeUID;
        if (!ConvertBlockRecursive(*rootBlock, kInvalidNodeUID, 0, outDocument, reservedUIDs, rootUID, outError)) {
            return false;
        }
        outDocument.RootUID = rootUID;

        return outDocument.Validate(outError);
    }

    bool UIParser::ParseFileDefinition(const std::filesystem::path& filepath, UIDocumentDef& outDocument, UIValidationDiagnostic* outError) {
        if (filepath.empty()) {
            return FailAt(outError, "Canvas file path cannot be empty", TextSourceLocation{});
        }

        std::filesystem::path resolved = filepath;
        if (resolved.extension() != ".axleasset") {
            return FailAt(outError, "Canvas asset files must use the '.axleasset' extension", TextSourceLocation{});
        }

        std::string source = FileSystem::ReadTextFile(resolved);
        if (source.empty()) {
            const auto candidate = FileSystem::ResolveAssetPath(filepath);
            if (!candidate.empty() && candidate.extension() != ".axleasset") {
                return FailAt(outError, "Canvas asset files must use the '.axleasset' extension", TextSourceLocation{});
            }
            if (FileSystem::Exists(candidate)) {
                source = FileSystem::ReadTextFile(candidate);
                resolved = candidate;
            }
        }
        if (source.empty()) {
            return FailAt(outError, "Failed to open Canvas asset file: " + PathToUtf8(filepath), TextSourceLocation{});
        }

        return ParseDefinition(source, outDocument, outError);
    }

    std::string UIParser::SerializeDefinition(const UIDocumentDef& document) {
        std::stringstream ss;
        if (const auto* root = document.FindNode(document.RootUID)) {
            SerializeNodeDefRecursive(*root, document, 0, ss);
        }
        return ss.str();
    }

    bool UIParser::SaveDefinition(const std::filesystem::path& filepath,
                                  const UIDocumentDef& document,
                                  UIValidationDiagnostic* outError,
                                  uint64_t requestedUUID) {
        if (filepath.empty()) {
            return FailAt(outError, "Target file path cannot be empty", TextSourceLocation{});
        }
        if (filepath.extension() != ".axleasset") {
            return FailAt(outError, "Canvas asset files must use the '.axleasset' extension", TextSourceLocation{});
        }
        if (!document.Validate(outError)) {
            return false;
        }
        std::string fsErr;
        const uint64_t identity = requestedUUID ? requestedUUID : document.FileIdentityUUID;
        if (!FileSystem::WriteIdentifiedTextFile(filepath, SerializeDefinition(document), &fsErr, identity)) {
            return FailAt(outError, fsErr, TextSourceLocation{});
        }
        return true;
    }

    bool UIParser::ParseSource(std::string_view source, UIDocument& outDocument, std::string* outError) {
        UIDocumentDef def;
        UIValidationDiagnostic diag;
        if (!ParseDefinition(source, def, &diag)) {
            if (outError) *outError = diag.Format();
            return false;
        }
        outDocument.LoadFromDefinition(def);
        return true;
    }

    bool UIParser::ParseFile(const std::string& filepath, UIDocument& outDocument, std::string* outError) {
        std::filesystem::path p = PathFromUtf8(filepath);
        std::filesystem::path usedPath = p;
        if (!FileSystem::Exists(usedPath)) {
            auto candidate = FileSystem::ResolveAssetPath(p);
            if (FileSystem::Exists(candidate)) {
                usedPath = candidate;
            }
        }
        UIDocumentDef def;
        UIValidationDiagnostic diag;
        if (!ParseFileDefinition(usedPath, def, &diag)) {
            if (outError) *outError = diag.Format();
            return false;
        }
        outDocument.LoadFromDefinition(def);
        outDocument.SetFilePath(PathToUtf8(usedPath));
        outDocument.SetDirty(false);
        return true;
    }

    std::string UIParser::SerializeDocument(const UIDocument& document) {
        return SerializeDefinition(document.ToDefinition());
    }

    bool UIParser::SaveFile(const std::string& filepath, const UIDocument& document, std::string* outError) {
        UIValidationDiagnostic diag;
        UIDocumentDef def = document.ToDefinition();
        if (!SaveDefinition(PathFromUtf8(filepath), def, &diag, document.GetFileIdentityUUID())) {
            if (outError) *outError = diag.Format();
            return false;
        }
        return true;
    }

} // namespace Axle
