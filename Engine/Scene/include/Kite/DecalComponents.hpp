#pragma once

#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace Kite {

    inline constexpr uint32_t kDefaultDecalLayerMask = 0xFFFFFFFFu;

    inline std::string DecalChannelMaskToString(DecalChannelMask mask) {
        const uint32_t bits = static_cast<uint32_t>(mask) & static_cast<uint32_t>(DecalChannelMask::All);
        if (bits == 0u) return "None";
        if (bits == static_cast<uint32_t>(DecalChannelMask::All)) return "All";
        std::string out;
        auto append = [&](std::string_view token) {
            if (!out.empty()) out.push_back('|');
            out.append(token);
        };
        if (HasDecalChannel(mask, DecalChannelMask::BaseColor)) append("BaseColor");
        if (HasDecalChannel(mask, DecalChannelMask::Normal)) append("Normal");
        if (HasDecalChannel(mask, DecalChannelMask::Roughness)) append("Roughness");
        if (HasDecalChannel(mask, DecalChannelMask::Metallic)) append("Metallic");
        return out.empty() ? "None" : out;
    }

    inline DecalChannelMask StringToDecalChannelMask(std::string_view text) {
        auto trimView = [](std::string_view v) {
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) v.remove_prefix(1);
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) v.remove_suffix(1);
            return v;
        };
        const std::string_view trimmed = trimView(text);
        if (trimmed.empty() || trimmed == "All" || trimmed == "all") return DecalChannelMask::All;
        if (trimmed == "None" || trimmed == "none") return DecalChannelMask::None;

        if (trimmed.find('|') == std::string_view::npos && trimmed.find(',') == std::string_view::npos) {
            try {
                size_t idx = 0;
                const std::string s(trimmed);
                const unsigned long parsed = std::stoul(s, &idx, 0);
                if (idx == s.size()) {
                    return static_cast<DecalChannelMask>(static_cast<uint32_t>(parsed) & static_cast<uint32_t>(DecalChannelMask::All));
                }
            } catch (...) {}
        }

        DecalChannelMask out = DecalChannelMask::None;
        size_t start = 0;
        while (start < trimmed.size()) {
            size_t sep = trimmed.find_first_of("|,", start);
            const std::string_view tok = trimView(
                sep == std::string_view::npos ? trimmed.substr(start) : trimmed.substr(start, sep - start));
            if (tok == "BaseColor" || tok == "baseColor" || tok == "Albedo") out = out | DecalChannelMask::BaseColor;
            else if (tok == "Normal" || tok == "normal") out = out | DecalChannelMask::Normal;
            else if (tok == "Roughness" || tok == "roughness") out = out | DecalChannelMask::Roughness;
            else if (tok == "Metallic" || tok == "metallic") out = out | DecalChannelMask::Metallic;
            else if (tok == "All" || tok == "all") out = out | DecalChannelMask::All;
            if (sep == std::string_view::npos) break;
            start = sep + 1;
        }
        return out;
    }

    /**
     * @brief Pure-CPU scene authoring component defining an oriented decal projection box.
     */
    struct DecalVolumeComponent {
        bool Enabled = true;
        UUID MaterialHandle{ 0 };
        std::string MaterialPath;
        glm::vec3 BoxExtents{ 1.0f, 1.0f, 1.0f };
        int32_t Priority = 0;
        int32_t SortOrder = 0;
        uint32_t LayerMask = kDefaultDecalLayerMask;
        DecalChannelMask ChannelMask = DecalChannelMask::All;
        DecalNormalBlendMode NormalBlendMode = DecalNormalBlendMode::ReorientedNormalMapping;
        float FadeDistance = 100.0f;
        float FadeRange = 10.0f;
        float AngleFadeStart = 0.05f;
        float AngleFadeEnd = 0.25f;
        glm::vec4 TintColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        float Opacity = 1.0f;
        bool OverrideRoughness = false;
        float RoughnessOverride = 0.5f;
        bool OverrideMetallic = false;
        float MetallicOverride = 0.0f;
        float NormalStrength = 1.0f;
        glm::vec2 UVScale{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        bool AffectStaticMeshes = true;
        bool AffectSkeletalMeshes = true;
        bool EditorOnly = false;
        std::string BindingDiagnostic; // Transient runtime/asset validation status; never serialized.

        DecalVolumeComponent() = default;

        bool AuthoredEquals(const DecalVolumeComponent& other) const {
            return Enabled == other.Enabled &&
                   MaterialHandle == other.MaterialHandle &&
                   MaterialPath == other.MaterialPath &&
                   BoxExtents == other.BoxExtents &&
                   Priority == other.Priority &&
                   SortOrder == other.SortOrder &&
                   LayerMask == other.LayerMask &&
                   ChannelMask == other.ChannelMask &&
                   NormalBlendMode == other.NormalBlendMode &&
                   FadeDistance == other.FadeDistance &&
                   FadeRange == other.FadeRange &&
                   AngleFadeStart == other.AngleFadeStart &&
                   AngleFadeEnd == other.AngleFadeEnd &&
                   TintColor == other.TintColor &&
                   Opacity == other.Opacity &&
                   OverrideRoughness == other.OverrideRoughness &&
                   RoughnessOverride == other.RoughnessOverride &&
                   OverrideMetallic == other.OverrideMetallic &&
                   MetallicOverride == other.MetallicOverride &&
                   NormalStrength == other.NormalStrength &&
                   UVScale == other.UVScale &&
                   UVOffset == other.UVOffset &&
                   AffectStaticMeshes == other.AffectStaticMeshes &&
                   AffectSkeletalMeshes == other.AffectSkeletalMeshes &&
                   EditorOnly == other.EditorOnly;
        }
    };

    inline void SanitizeDecalVolumeComponent(DecalVolumeComponent& decal) {
        auto sanitizeFloat = [](float v, float fallback) {
            return std::isfinite(v) ? v : fallback;
        };
        decal.BoxExtents.x = std::max(0.01f, sanitizeFloat(decal.BoxExtents.x, 1.0f));
        decal.BoxExtents.y = std::max(0.01f, sanitizeFloat(decal.BoxExtents.y, 1.0f));
        decal.BoxExtents.z = std::max(0.01f, sanitizeFloat(decal.BoxExtents.z, 1.0f));
        decal.Priority = std::clamp(decal.Priority, -32768, 32767);
        decal.SortOrder = std::clamp(decal.SortOrder, -32768, 32767);
        decal.FadeDistance = std::max(0.0f, sanitizeFloat(decal.FadeDistance, 100.0f));
        decal.FadeRange = std::max(0.0f, sanitizeFloat(decal.FadeRange, 10.0f));
        decal.AngleFadeStart = std::clamp(sanitizeFloat(decal.AngleFadeStart, 0.05f), 0.0f, 1.0f);
        decal.AngleFadeEnd = std::clamp(sanitizeFloat(decal.AngleFadeEnd, 0.25f), decal.AngleFadeStart, 1.0f);
        decal.TintColor.r = std::max(0.0f, sanitizeFloat(decal.TintColor.r, 1.0f));
        decal.TintColor.g = std::max(0.0f, sanitizeFloat(decal.TintColor.g, 1.0f));
        decal.TintColor.b = std::max(0.0f, sanitizeFloat(decal.TintColor.b, 1.0f));
        decal.TintColor.a = std::clamp(sanitizeFloat(decal.TintColor.a, 1.0f), 0.0f, 1.0f);
        decal.Opacity = std::clamp(sanitizeFloat(decal.Opacity, 1.0f), 0.0f, 1.0f);
        decal.RoughnessOverride = std::clamp(sanitizeFloat(decal.RoughnessOverride, 0.5f), 0.04f, 1.0f);
        decal.MetallicOverride = std::clamp(sanitizeFloat(decal.MetallicOverride, 0.0f), 0.0f, 1.0f);
        decal.NormalStrength = std::clamp(sanitizeFloat(decal.NormalStrength, 1.0f), 0.0f, 4.0f);
        decal.UVScale.x = sanitizeFloat(decal.UVScale.x, 1.0f);
        decal.UVScale.y = sanitizeFloat(decal.UVScale.y, 1.0f);
        decal.UVOffset.x = sanitizeFloat(decal.UVOffset.x, 0.0f);
        decal.UVOffset.y = sanitizeFloat(decal.UVOffset.y, 0.0f);
        decal.ChannelMask = static_cast<DecalChannelMask>(
            static_cast<uint32_t>(decal.ChannelMask) & static_cast<uint32_t>(DecalChannelMask::All));
    }

    inline int32_t GetEffectiveDecalSortOrder(int32_t priority, int32_t sortOrder) {
        return (priority != 0) ? priority : sortOrder;
    }

    inline int32_t GetEffectiveDecalSortOrder(const DecalVolumeComponent& decal) {
        return GetEffectiveDecalSortOrder(decal.Priority, decal.SortOrder);
    }

} // namespace Kite
