#pragma once

#include <Axle/Components.hpp>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>

namespace Axle::detail {

    inline std::string_view TrimCameraYaml(std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    }

    inline glm::vec3 ParseCameraVec3(std::string_view raw, const glm::vec3& fallback) {
        std::string text(TrimCameraYaml(raw));
        if (!text.empty() && text.front() == '[' && text.back() == ']') {
            text = text.substr(1, text.size() - 2);
        }
        std::replace(text.begin(), text.end(), ',', ' ');
        std::istringstream iss(text);
        glm::vec3 out = fallback;
        if (iss >> out.x >> out.y >> out.z) return out;
        return fallback;
    }

    inline glm::vec4 ParseCameraVec4(std::string_view raw, const glm::vec4& fallback) {
        std::string text(TrimCameraYaml(raw));
        if (!text.empty() && text.front() == '[' && text.back() == ']') {
            text = text.substr(1, text.size() - 2);
        }
        std::replace(text.begin(), text.end(), ',', ' ');
        std::istringstream iss(text);
        glm::vec4 out = fallback;
        if (iss >> out.x >> out.y >> out.z >> out.w) return out;
        return fallback;
    }

    inline void WriteCameraComponent(std::ostream& out, const CameraComponent& cam) {
        out << "    CameraComponent:\n";
        out << "      Projection: " << (cam.Projection == CameraProjectionType::Orthographic ? "Orthographic" : "Perspective") << "\n";
        out << "      Primary: " << (cam.Primary ? "true" : "false") << "\n";
        out << "      Priority: " << cam.Priority << "\n";
        out << "      FOV: " << cam.FOV << "\n";
        out << "      OrthoSize: " << cam.OrthoSize << "\n";
        out << "      NearClip: " << cam.NearClip << "\n";
        out << "      FarClip: " << cam.FarClip << "\n";
        out << "      AspectMode: " << (cam.AspectMode == CameraAspectMode::FixedAspect ? "FixedAspect" : "MatchViewport") << "\n";
        out << "      FixedAspectRatio: " << cam.FixedAspectRatio << "\n";
        out << "      CullingMask: " << cam.CullingMask << "\n";
        out << "      ViewportRect: [" << cam.ViewportRect.x << ", " << cam.ViewportRect.y << ", " << cam.ViewportRect.z << ", " << cam.ViewportRect.w << "]\n";
        const char* clearName = "ClearColorAndDepth";
        if (cam.ClearMode == CameraClearMode::ClearDepthOnly) clearName = "ClearDepthOnly";
        else if (cam.ClearMode == CameraClearMode::DontClear) clearName = "DontClear";
        out << "      ClearMode: " << clearName << "\n";
        out << "      TargetTextureId: " << cam.TargetTextureId << "\n";
        out << "      TargetTextureWidth: " << cam.TargetTextureWidth << "\n";
        out << "      TargetTextureHeight: " << cam.TargetTextureHeight << "\n";
        out << "      BlendTime: " << cam.BlendTime << "\n";
        const char* curveName = "SmoothStep";
        if (cam.BlendCurve == CameraBlendCurve::Linear) curveName = "Linear";
        else if (cam.BlendCurve == CameraBlendCurve::EaseInOut) curveName = "EaseInOut";
        out << "      BlendCurve: " << curveName << "\n";
        out << "      OverridePostProcess: " << (cam.OverridePostProcess ? "true" : "false") << "\n";
        out << "      OverrideExposure: " << (cam.PostProcess.OverrideExposure ? "true" : "false") << "\n";
        out << "      Exposure: " << cam.PostProcess.Exposure << "\n";
        out << "      OverrideToneMappingMode: " << (cam.PostProcess.OverrideToneMappingMode ? "true" : "false") << "\n";
        out << "      ToneMappingMode: " << cam.PostProcess.ToneMappingMode << "\n";
        out << "      OverrideBloomIntensity: " << (cam.PostProcess.OverrideBloomIntensity ? "true" : "false") << "\n";
        out << "      BloomIntensity: " << cam.PostProcess.BloomIntensity << "\n";
        out << "      OverrideBloomThreshold: " << (cam.PostProcess.OverrideBloomThreshold ? "true" : "false") << "\n";
        out << "      BloomThreshold: " << cam.PostProcess.BloomThreshold << "\n";
        out << "      OverrideBloomTint: " << (cam.PostProcess.OverrideBloomTint ? "true" : "false") << "\n";
        out << "      BloomTint: [" << cam.PostProcess.BloomTint.x << ", " << cam.PostProcess.BloomTint.y << ", " << cam.PostProcess.BloomTint.z << "]\n";
        out << "      OverrideGamma: " << (cam.PostProcess.OverrideGamma ? "true" : "false") << "\n";
        out << "      Gamma: " << cam.PostProcess.Gamma << "\n";
        out << "      OverrideWhitePoint: " << (cam.PostProcess.OverrideWhitePoint ? "true" : "false") << "\n";
        out << "      WhitePoint: " << cam.PostProcess.WhitePoint << "\n";
    }

    inline void ReadCameraComponentLine(std::string_view trimmed, CameraComponent& cam) {
        auto valAfter = [&](std::string_view prefix) -> std::string_view {
            return TrimCameraYaml(trimmed.substr(prefix.size()));
        };
        if (trimmed.rfind("Projection:", 0) == 0) {
            const auto v = valAfter("Projection:");
            cam.Projection = (v == "Orthographic" || v == "1")
                ? CameraProjectionType::Orthographic
                : CameraProjectionType::Perspective;
        } else if (trimmed.rfind("Primary:", 0) == 0) {
            cam.Primary = (valAfter("Primary:") == "true");
        } else if (trimmed.rfind("Priority:", 0) == 0) {
            try { cam.Priority = std::stoi(std::string(valAfter("Priority:"))); } catch (...) {}
        } else if (trimmed.rfind("FOV:", 0) == 0) {
            try { cam.FOV = std::stof(std::string(valAfter("FOV:"))); } catch (...) {}
        } else if (trimmed.rfind("OrthoSize:", 0) == 0) {
            try { cam.OrthoSize = std::stof(std::string(valAfter("OrthoSize:"))); } catch (...) {}
        } else if (trimmed.rfind("NearClip:", 0) == 0) {
            try { cam.NearClip = std::stof(std::string(valAfter("NearClip:"))); } catch (...) {}
        } else if (trimmed.rfind("FarClip:", 0) == 0) {
            try { cam.FarClip = std::stof(std::string(valAfter("FarClip:"))); } catch (...) {}
        } else if (trimmed.rfind("AspectMode:", 0) == 0) {
            const auto v = valAfter("AspectMode:");
            cam.AspectMode = (v == "FixedAspect" || v == "1")
                ? CameraAspectMode::FixedAspect
                : CameraAspectMode::MatchViewport;
        } else if (trimmed.rfind("FixedAspectRatio:", 0) == 0) {
            try { cam.FixedAspectRatio = std::stof(std::string(valAfter("FixedAspectRatio:"))); } catch (...) {}
        } else if (trimmed.rfind("CullingMask:", 0) == 0) {
            try { cam.CullingMask = static_cast<uint32_t>(std::stoul(std::string(valAfter("CullingMask:")))); } catch (...) {}
        } else if (trimmed.rfind("ViewportRect:", 0) == 0) {
            cam.ViewportRect = ParseCameraVec4(valAfter("ViewportRect:"), cam.ViewportRect);
        } else if (trimmed.rfind("ClearMode:", 0) == 0) {
            const auto v = valAfter("ClearMode:");
            if (v == "ClearDepthOnly" || v == "1") cam.ClearMode = CameraClearMode::ClearDepthOnly;
            else if (v == "DontClear" || v == "2") cam.ClearMode = CameraClearMode::DontClear;
            else cam.ClearMode = CameraClearMode::ClearColorAndDepth;
        } else if (trimmed.rfind("TargetTextureId:", 0) == 0) {
            cam.TargetTextureId = std::string(valAfter("TargetTextureId:"));
        } else if (trimmed.rfind("TargetTextureWidth:", 0) == 0) {
            try { cam.TargetTextureWidth = static_cast<uint32_t>(std::max<unsigned long>(16ul, std::stoul(std::string(valAfter("TargetTextureWidth:"))))); } catch (...) {}
        } else if (trimmed.rfind("TargetTextureHeight:", 0) == 0) {
            try { cam.TargetTextureHeight = static_cast<uint32_t>(std::max<unsigned long>(16ul, std::stoul(std::string(valAfter("TargetTextureHeight:"))))); } catch (...) {}
        } else if (trimmed.rfind("BlendTime:", 0) == 0) {
            try { cam.BlendTime = std::max(0.0f, std::stof(std::string(valAfter("BlendTime:")))); } catch (...) {}
        } else if (trimmed.rfind("BlendCurve:", 0) == 0) {
            const auto v = valAfter("BlendCurve:");
            if (v == "Linear" || v == "0") cam.BlendCurve = CameraBlendCurve::Linear;
            else if (v == "EaseInOut" || v == "2") cam.BlendCurve = CameraBlendCurve::EaseInOut;
            else cam.BlendCurve = CameraBlendCurve::SmoothStep;
        } else if (trimmed.rfind("OverridePostProcess:", 0) == 0) {
            cam.OverridePostProcess = (valAfter("OverridePostProcess:") == "true");
        } else if (trimmed.rfind("OverrideExposure:", 0) == 0) {
            cam.PostProcess.OverrideExposure = (valAfter("OverrideExposure:") == "true");
        } else if (trimmed.rfind("Exposure:", 0) == 0) {
            try { cam.PostProcess.Exposure = std::stof(std::string(valAfter("Exposure:"))); } catch (...) {}
        } else if (trimmed.rfind("OverrideToneMappingMode:", 0) == 0) {
            cam.PostProcess.OverrideToneMappingMode = (valAfter("OverrideToneMappingMode:") == "true");
        } else if (trimmed.rfind("ToneMappingMode:", 0) == 0) {
            try { cam.PostProcess.ToneMappingMode = std::stoi(std::string(valAfter("ToneMappingMode:"))); } catch (...) {}
        } else if (trimmed.rfind("OverrideBloomIntensity:", 0) == 0) {
            cam.PostProcess.OverrideBloomIntensity = (valAfter("OverrideBloomIntensity:") == "true");
        } else if (trimmed.rfind("BloomIntensity:", 0) == 0) {
            try { cam.PostProcess.BloomIntensity = std::stof(std::string(valAfter("BloomIntensity:"))); } catch (...) {}
        } else if (trimmed.rfind("OverrideBloomThreshold:", 0) == 0) {
            cam.PostProcess.OverrideBloomThreshold = (valAfter("OverrideBloomThreshold:") == "true");
        } else if (trimmed.rfind("BloomThreshold:", 0) == 0) {
            try { cam.PostProcess.BloomThreshold = std::stof(std::string(valAfter("BloomThreshold:"))); } catch (...) {}
        } else if (trimmed.rfind("OverrideBloomTint:", 0) == 0) {
            cam.PostProcess.OverrideBloomTint = (valAfter("OverrideBloomTint:") == "true");
        } else if (trimmed.rfind("BloomTint:", 0) == 0) {
            cam.PostProcess.BloomTint = ParseCameraVec3(valAfter("BloomTint:"), cam.PostProcess.BloomTint);
        } else if (trimmed.rfind("OverrideGamma:", 0) == 0) {
            cam.PostProcess.OverrideGamma = (valAfter("OverrideGamma:") == "true");
        } else if (trimmed.rfind("Gamma:", 0) == 0) {
            try { cam.PostProcess.Gamma = std::stof(std::string(valAfter("Gamma:"))); } catch (...) {}
        } else if (trimmed.rfind("OverrideWhitePoint:", 0) == 0) {
            cam.PostProcess.OverrideWhitePoint = (valAfter("OverrideWhitePoint:") == "true");
        } else if (trimmed.rfind("WhitePoint:", 0) == 0) {
            try { cam.PostProcess.WhitePoint = std::stof(std::string(valAfter("WhitePoint:"))); } catch (...) {}
        }
    }

}
