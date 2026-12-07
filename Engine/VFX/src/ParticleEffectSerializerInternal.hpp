#pragma once
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/Path.hpp>
#include <Kite/AssetDSL.hpp>
#include "ParticleAssetFileIO.hpp"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <chrono>
#include <cmath>
#include <algorithm>


namespace Kite {
    namespace VFXSerializerDetail {
        inline std::string ShapeTypeToString(ParticleEmitterShapeType shape) {
        switch (shape) {
            case ParticleEmitterShapeType::Point: return "Point";
            case ParticleEmitterShapeType::Sphere: return "Sphere";
            case ParticleEmitterShapeType::Hemisphere: return "Hemisphere";
            case ParticleEmitterShapeType::Box: return "Box";
            case ParticleEmitterShapeType::Cone: return "Cone";
            case ParticleEmitterShapeType::Line: return "Line";
            case ParticleEmitterShapeType::Circle: return "Circle";
            case ParticleEmitterShapeType::MeshSurface: return "MeshSurface";
            default: return "Point";
        }
    }

        inline ParticleEmitterShapeType StringToShapeType(std::string_view str) {
        if (str == "Point") return ParticleEmitterShapeType::Point;
        if (str == "Sphere") return ParticleEmitterShapeType::Sphere;
        if (str == "Hemisphere") return ParticleEmitterShapeType::Hemisphere;
        if (str == "Box") return ParticleEmitterShapeType::Box;
        if (str == "Cone") return ParticleEmitterShapeType::Cone;
        if (str == "Line") return ParticleEmitterShapeType::Line;
        if (str == "Circle") return ParticleEmitterShapeType::Circle;
        if (str == "MeshSurface") return ParticleEmitterShapeType::MeshSurface;
        return ParticleEmitterShapeType::Point;
    }

        inline std::string BlendModeToString(ParticleBlendMode mode) {
        switch (mode) {
            case ParticleBlendMode::Additive: return "Additive";
            case ParticleBlendMode::AlphaBlend: return "AlphaBlend";
            case ParticleBlendMode::Multiply: return "Multiply";
            case ParticleBlendMode::Cutout: return "Cutout";
            case ParticleBlendMode::PremultipliedAlpha: return "PremultipliedAlpha";
            default: return "AlphaBlend";
        }
    }

        inline ParticleBlendMode StringToBlendMode(std::string_view str) {
        if (str == "Additive") return ParticleBlendMode::Additive;
        if (str == "AlphaBlend") return ParticleBlendMode::AlphaBlend;
        if (str == "Multiply") return ParticleBlendMode::Multiply;
        if (str == "Cutout") return ParticleBlendMode::Cutout;
        if (str == "PremultipliedAlpha") return ParticleBlendMode::PremultipliedAlpha;
        return ParticleBlendMode::AlphaBlend;
    }

        inline std::string ShadingModelToString(ParticleShadingModel model) {
        switch (model) {
            case ParticleShadingModel::Unlit: return "Unlit";
            case ParticleShadingModel::StandardPBR: return "StandardPBR";
            case ParticleShadingModel::VolumetricWrap:
            default: return "VolumetricWrap";
        }
    }

        inline ParticleShadingModel StringToShadingModel(std::string_view str) {
        if (str == "Unlit") return ParticleShadingModel::Unlit;
        if (str == "StandardPBR") return ParticleShadingModel::StandardPBR;
        return ParticleShadingModel::VolumetricWrap;
    }

        inline std::string SimSpaceToString(ParticleSimulationSpace space) {
        return space == ParticleSimulationSpace::Local ? "Local" : "World";
    }

        inline ParticleSimulationSpace StringToSimSpace(std::string_view str) {
        return str == "Local" ? ParticleSimulationSpace::Local : ParticleSimulationSpace::World;
    }

        inline std::string OrientationToString(ParticleOrientation orient) {
        switch (orient) {
            case ParticleOrientation::CameraFacing: return "CameraFacing";
            case ParticleOrientation::AxialY: return "AxialY";
            case ParticleOrientation::VelocityAligned: return "VelocityAligned";
            case ParticleOrientation::CustomAxis: return "CustomAxis";
            default: return "CameraFacing";
        }
    }

        inline ParticleOrientation StringToOrientation(std::string_view str) {
        if (str == "CameraFacing") return ParticleOrientation::CameraFacing;
        if (str == "AxialY") return ParticleOrientation::AxialY;
        if (str == "VelocityAligned") return ParticleOrientation::VelocityAligned;
        if (str == "CustomAxis") return ParticleOrientation::CustomAxis;
        return ParticleOrientation::CameraFacing;
    }

        inline std::string ExecutionRouteToString(VFXExecutionRoute r) {
        switch (r) {
            case VFXExecutionRoute::CPU: return "CPU";
            case VFXExecutionRoute::GPU: return "GPU";
            case VFXExecutionRoute::Auto:
            default:                     return "Auto";
        }
    }

        inline VFXExecutionRoute StringToExecutionRoute(std::string_view s) {
        if (s == "CPU") return VFXExecutionRoute::CPU;
        if (s == "GPU") return VFXExecutionRoute::GPU;
        return VFXExecutionRoute::Auto;
    }

        inline std::string OutputKindToString(VFXOutputKind k) {
        switch (k) {
            case VFXOutputKind::Ribbon:    return "Ribbon";
            case VFXOutputKind::Mesh:      return "Mesh";
            case VFXOutputKind::Beam:      return "Beam";
            case VFXOutputKind::Decal:     return "Decal";
            case VFXOutputKind::Billboard:
            default:                       return "Billboard";
        }
    }

        inline VFXOutputKind StringToOutputKind(std::string_view s) {
        if (s == "Ribbon") return VFXOutputKind::Ribbon;
        if (s == "Mesh")   return VFXOutputKind::Mesh;
        if (s == "Beam")   return VFXOutputKind::Beam;
        if (s == "Decal")  return VFXOutputKind::Decal;
        return VFXOutputKind::Billboard;
    }

        inline FloatRange ParseFloatRange(const AssetBlock& block, const std::string& key, FloatRange defaultVal) {
        if (!block.HasProperty(key)) return defaultVal;
        auto prop = block.GetProperty(key);
        if (prop->RawValue.find('[') != std::string::npos) {
            glm::vec2 v = prop->AsVec2(glm::vec2(defaultVal.Min, defaultVal.Max));
            return FloatRange(v.x, v.y);
        }
        float val = prop->AsFloat(defaultVal.Min);
        return FloatRange(val, val);
    }

        inline void SerializeFloatRange(AssetBlock& block, const std::string& key, const FloatRange& range) {
        if (std::abs(range.Min - range.Max) < 0.0001f) {
            block.SetFloat(key, range.Min);
        } else {
            block.SetVec2(key, glm::vec2(range.Min, range.Max));
        }
    }
    } // namespace VFXSerializerDetail
} // namespace Kite
