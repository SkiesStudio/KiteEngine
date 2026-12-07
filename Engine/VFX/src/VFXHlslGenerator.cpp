#include <Kite/VFXHlslGenerator.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace Kite {

    namespace {
        const char* HlslTypeName(VFXGraphPinType t) {
            switch (t) {
                case VFXGraphPinType::Vec2:  return "float2";
                case VFXGraphPinType::Vec3:  return "float3";
                case VFXGraphPinType::Vec4:  return "float4";
                case VFXGraphPinType::Bool:  return "bool";
                case VFXGraphPinType::Int:   return "int";
                case VFXGraphPinType::Float:
                default:                     return "float";
            }
        }

        std::string FormatFloat(float v) {
            if (!std::isfinite(v)) v = 0.0f;
            if (v == 0.0f) v = 0.0f;
            std::ostringstream ss;
            ss.imbue(std::locale::classic());
            ss << std::fixed << std::setprecision(6) << v;
            return ss.str();
        }

        std::string FormatVecExpr(VFXGraphPinType t, const glm::vec4& v, bool bVal, int32_t iVal) {
            switch (t) {
                case VFXGraphPinType::Bool:
                    return bVal ? "true" : "false";
                case VFXGraphPinType::Int:
                    return std::to_string(iVal);
                case VFXGraphPinType::Vec2:
                    return "float2(" + FormatFloat(v.x) + ", " + FormatFloat(v.y) + ")";
                case VFXGraphPinType::Vec3:
                    return "float3(" + FormatFloat(v.x) + ", " + FormatFloat(v.y) + ", " + FormatFloat(v.z) + ")";
                case VFXGraphPinType::Vec4:
                    return "float4(" + FormatFloat(v.x) + ", " + FormatFloat(v.y) + ", " + FormatFloat(v.z) + ", " + FormatFloat(v.w) + ")";
                case VFXGraphPinType::Float:
                default:
                    return FormatFloat(v.x);
            }
        }

        std::string RegRef(int32_t reg, const char* fallback = "0.0") {
            return (reg >= 0) ? ("r" + std::to_string(reg)) : std::string(fallback);
        }

        std::string CastScalarIfNeeded(const std::string& expr, VFXGraphPinType srcType, VFXGraphPinType dstType) {
            if (srcType == dstType) return expr;
            if (srcType == VFXGraphPinType::Float) {
                switch (dstType) {
                    case VFXGraphPinType::Vec2: return "float2((" + expr + "), (" + expr + "))";
                    case VFXGraphPinType::Vec3: return "float3((" + expr + "), (" + expr + "), (" + expr + "))";
                    case VFXGraphPinType::Vec4: return "float4((" + expr + "), (" + expr + "), (" + expr + "), (" + expr + "))";
                    default: break;
                }
            }
            return expr;
        }

        void EmitStageFunctionBody(std::ostringstream& out,
                                   const VFXIrStageProgram& stage,
                                   bool isUpdateStage) {
            out.imbue(std::locale::classic());
            for (const VFXIrInstruction& ins : stage.Instructions) {
                const std::string rName = "r" + std::to_string(ins.Reg);
                const char* typeStr = HlslTypeName(ins.OutType);
                out << "    " << typeStr << " " << rName << " = ";

                switch (ins.Op) {
                    case VFXGraphNodeKind::Constant:
                        out << FormatVecExpr(ins.OutType, ins.ConstVec, ins.ConstBool, ins.ConstInt);
                        break;
                    case VFXGraphNodeKind::ExposedParam: {
                        const uint32_t slot = std::min(ins.SubIndex, 15u);
                        const std::string regExpr = "u_VFXExposedParams[" + std::to_string(slot) + "]";
                        switch (ins.OutType) {
                            case VFXGraphPinType::Bool:
                                out << "(" << regExpr << ".x != 0.0)";
                                break;
                            case VFXGraphPinType::Int:
                                out << "int(round(" << regExpr << ".x))";
                                break;
                            case VFXGraphPinType::Vec2:
                                out << regExpr << ".xy";
                                break;
                            case VFXGraphPinType::Vec3:
                                out << regExpr << ".xyz";
                                break;
                            case VFXGraphPinType::Vec4:
                                out << regExpr;
                                break;
                            case VFXGraphPinType::Float:
                            default:
                                out << regExpr << ".x";
                                break;
                        }
                        break;
                    }
                    case VFXGraphNodeKind::ParticleAge:
                        if (ins.SubIndex == 1u) {
                            out << (isUpdateStage ? "s.Age" : "0.0");
                        } else {
                            out << (isUpdateStage ? "clamp(s.Age / max(s.Lifetime, 1e-4), 0.0, 1.0)" : "0.0");
                        }
                        break;
                    case VFXGraphNodeKind::ParticleRandom:
                        out << "VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_CUSTOM_DATA, " << ins.SubIndex << "u)";
                        break;
                    case VFXGraphNodeKind::ParticlePosition:
                        out << "s.Position";
                        break;
                    case VFXGraphNodeKind::ParticleVelocity:
                        out << "s.Velocity";
                        break;
                    case VFXGraphNodeKind::ParticleSize:
                        out << "s.StartSize";
                        break;
                    case VFXGraphNodeKind::ParticleColor:
                        out << "s.StartColor";
                        break;
                    case VFXGraphNodeKind::SimTime:
                        out << "u_TimeAndDrag.y";
                        break;
                    case VFXGraphNodeKind::DeltaTime:
                        out << (isUpdateStage ? "dt" : "0.0");
                        break;
                    case VFXGraphNodeKind::Add:
                        out << "(" << CastScalarIfNeeded(RegRef(ins.SrcA), ins.InTypeA, ins.OutType)
                            << " + " << CastScalarIfNeeded(RegRef(ins.SrcB), ins.InTypeB, ins.OutType) << ")";
                        break;
                    case VFXGraphNodeKind::Sub:
                        out << "(" << CastScalarIfNeeded(RegRef(ins.SrcA), ins.InTypeA, ins.OutType)
                            << " - " << CastScalarIfNeeded(RegRef(ins.SrcB), ins.InTypeB, ins.OutType) << ")";
                        break;
                    case VFXGraphNodeKind::Mul:
                        out << "(" << CastScalarIfNeeded(RegRef(ins.SrcA), ins.InTypeA, ins.OutType)
                            << " * " << CastScalarIfNeeded(RegRef(ins.SrcB), ins.InTypeB, ins.OutType) << ")";
                        break;
                    case VFXGraphNodeKind::Div:
                        out << "VFXSafeDiv(" << CastScalarIfNeeded(RegRef(ins.SrcA), ins.InTypeA, ins.OutType)
                            << ", " << CastScalarIfNeeded(RegRef(ins.SrcB), ins.InTypeB, ins.OutType) << ")";
                        break;
                    case VFXGraphNodeKind::Lerp:
                        out << "lerp(" << CastScalarIfNeeded(RegRef(ins.SrcA), ins.InTypeA, ins.OutType)
                            << ", " << CastScalarIfNeeded(RegRef(ins.SrcB), ins.InTypeB, ins.OutType)
                            << ", " << RegRef(ins.SrcC, "0.5") << ")";
                        break;
                    case VFXGraphNodeKind::Clamp:
                        out << "clamp(" << RegRef(ins.SrcA, "0.0")
                            << ", " << CastScalarIfNeeded(RegRef(ins.SrcB, "0.0"), VFXGraphPinType::Float, ins.OutType)
                            << ", " << CastScalarIfNeeded(RegRef(ins.SrcC, "1.0"), VFXGraphPinType::Float, ins.OutType) << ")";
                        break;
                    case VFXGraphNodeKind::Sin:
                        out << "sin(" << RegRef(ins.SrcA, "0.0") << ")";
                        break;
                    case VFXGraphNodeKind::Cos:
                        out << "cos(" << RegRef(ins.SrcA, "0.0") << ")";
                        break;
                    case VFXGraphNodeKind::Dot:
                        out << "dot(" << RegRef(ins.SrcA, "float3(0,0,0)") << ", " << RegRef(ins.SrcB, "float3(0,0,0)") << ")";
                        break;
                    case VFXGraphNodeKind::Cross:
                        out << "cross(" << RegRef(ins.SrcA, "float3(0,1,0)") << ", " << RegRef(ins.SrcB, "float3(1,0,0)") << ")";
                        break;
                    case VFXGraphNodeKind::Normalize: {
                        const std::string v = RegRef(ins.SrcA, "float3(0,1,0)");
                        out << "normalize(dot(" << v << ", " << v << ") > 1e-12 ? " << v << " : float3(0.0, 1.0, 0.0))";
                        break;
                    }
                    case VFXGraphNodeKind::Length:
                        out << "length(" << RegRef(ins.SrcA, "float3(0,0,0)") << ")";
                        break;
                    case VFXGraphNodeKind::VectorSplit: {
                        static constexpr const char* kComps[4] = {".x", ".y", ".z", ".w"};
                        const uint32_t c = std::min(ins.SubIndex, 3u);
                        if (ins.InTypeA == VFXGraphPinType::Vec2 && c >= 2u) {
                            out << "0.0";
                        } else if (ins.InTypeA == VFXGraphPinType::Vec3 && c >= 3u) {
                            out << "0.0";
                        } else {
                            out << RegRef(ins.SrcA, "float4(0,0,0,0)") << kComps[c];
                        }
                        break;
                    }
                    case VFXGraphNodeKind::VectorCombine:
                        if (ins.OutType == VFXGraphPinType::Vec2) {
                            out << "float2(" << RegRef(ins.SrcA) << ", " << RegRef(ins.SrcB) << ")";
                        } else if (ins.OutType == VFXGraphPinType::Vec3) {
                            out << "float3(" << RegRef(ins.SrcA) << ", " << RegRef(ins.SrcB) << ", " << RegRef(ins.SrcC) << ")";
                        } else {
                            out << "float4(" << RegRef(ins.SrcA) << ", " << RegRef(ins.SrcB) << ", " << RegRef(ins.SrcC) << ", " << RegRef(ins.SrcD) << ")";
                        }
                        break;
                    case VFXGraphNodeKind::CurlNoise3D:
                        out << "VFXSampleCurlNoise3D(" << RegRef(ins.SrcA, "s.Position") << " * " << RegRef(ins.SrcB, "1.0") << ")";
                        break;
                    case VFXGraphNodeKind::SampleCurve:
                        out << "VFXSampleLutRow(u_CurveLutRows1.w + " << ins.SubIndex << "u, " << RegRef(ins.SrcA, "0.0") << ").x";
                        break;
                    case VFXGraphNodeKind::SampleGradient:
                        out << "VFXSampleLutRow(u_CurveLutRows1.w + " << ins.SubIndex << "u, " << RegRef(ins.SrcA, "0.0") << ")";
                        break;
                    case VFXGraphNodeKind::JoltRaycast:
                    default:
                        out << "false";
                        break;
                }
                out << ";\n";
            }
        }
    } // namespace

    VFXHlslGenerateResult VFXHlslGenerator::GenerateComputeShader(const VFXCompiledEmitterIR& ir) {
        VFXHlslGenerateResult res;
        res.PrewarmKey = ir.PrewarmKey;
        res.StructuralHash = ir.StructuralHash;
        if (!ir.Valid) {
            res.Error = "Cannot generate HLSL from invalid VFXCompiledEmitterIR.";
            return res;
        }

        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << "// =============================================================================\n"
            << "// Kite Engine - Generated VFXGpuCustomGraphCS (" << ir.PrewarmKey << ")\n"
            << "// Self-contained SM 6.0 Compute Shader for D3D12 DXIL & Vulkan 1.3 SPIR-V\n"
            << "// =============================================================================\n\n"
            << "#define VFX_SALT_SHAPE               1u\n"
            << "#define VFX_SALT_INITIAL_SPEED       2u\n"
            << "#define VFX_SALT_LIFETIME            3u\n"
            << "#define VFX_SALT_START_SIZE          4u\n"
            << "#define VFX_SALT_END_SIZE            5u\n"
            << "#define VFX_SALT_START_ROTATION      6u\n"
            << "#define VFX_SALT_ANGULAR_VELOCITY    7u\n"
            << "#define VFX_SALT_SIZE_CURVE_FRAC     8u\n"
            << "#define VFX_SALT_SPEED_CURVE_FRAC    9u\n"
            << "#define VFX_SALT_ALPHA_CURVE_FRAC    10u\n"
            << "#define VFX_SALT_COLOR_FRAC          11u\n"
            << "#define VFX_SALT_SUB_EMITTER_PROB    12u\n"
            << "#define VFX_SALT_CUSTOM_DATA         15u\n\n"
            << "uint VFXMixU32(uint h, uint k) {\n"
            << "    k *= 0xCC9E2D51u;\n"
            << "    k = (k << 15) | (k >> 17);\n"
            << "    k *= 0x1B873593u;\n"
            << "    h ^= k;\n"
            << "    h = (h << 13) | (h >> 19);\n"
            << "    h = h * 5u + 0xE6546B64u;\n"
            << "    return h;\n"
            << "}\n\n"
            << "uint VFXFinalizeU32(uint h) {\n"
            << "    h ^= h >> 16;\n"
            << "    h *= 0x85EBCA6Bu;\n"
            << "    h ^= h >> 13;\n"
            << "    h *= 0xC2B2AE35u;\n"
            << "    h ^= h >> 16;\n"
            << "    return h;\n"
            << "}\n\n"
            << "uint VFXHash5(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStream) {\n"
            << "    uint h = 0x9E3779B9u;\n"
            << "    h = VFXMixU32(h, instanceSeed);\n"
            << "    h = VFXMixU32(h, emitterSalt);\n"
            << "    h = VFXMixU32(h, particleUID);\n"
            << "    h = VFXMixU32(h, paramSalt);\n"
            << "    h = VFXMixU32(h, subStream);\n"
            << "    return VFXFinalizeU32(h);\n"
            << "}\n\n"
            << "float VFXRandFloat01(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStream) {\n"
            << "    uint bits = VFXHash5(instanceSeed, emitterSalt, particleUID, paramSalt, subStream);\n"
            << "    return float(bits >> 8) * (1.0 / 16777216.0);\n"
            << "}\n\n"
            << "float VFXRandRange(float minVal, float maxVal, uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStream) {\n"
            << "    if (minVal >= maxVal) return minVal;\n"
            << "    float u = VFXRandFloat01(instanceSeed, emitterSalt, particleUID, paramSalt, subStream);\n"
            << "    return minVal + u * (maxVal - minVal);\n"
            << "}\n\n"
            << "float3 VFXRandUnitVector(uint instanceSeed, uint emitterSalt, uint particleUID, uint paramSalt, uint subStreamBase) {\n"
            << "    float z = VFXRandRange(-1.0, 1.0, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase);\n"
            << "    float phi = VFXRandRange(0.0, 6.28318530718, instanceSeed, emitterSalt, particleUID, paramSalt, subStreamBase + 1u);\n"
            << "    float r = sqrt(max(0.0, 1.0 - z * z));\n"
            << "    return float3(r * cos(phi), r * sin(phi), z);\n"
            << "}\n\n"
            << "float VFXSafeDiv(float a, float b) { return a / ((abs(b) > 1e-6) ? b : (b < 0.0 ? -1e-6 : 1e-6)); }\n"
            << "float2 VFXSafeDiv(float2 a, float2 b) { return float2(VFXSafeDiv(a.x, b.x), VFXSafeDiv(a.y, b.y)); }\n"
            << "float3 VFXSafeDiv(float3 a, float3 b) { return float3(VFXSafeDiv(a.x, b.x), VFXSafeDiv(a.y, b.y), VFXSafeDiv(a.z, b.z)); }\n"
            << "float4 VFXSafeDiv(float4 a, float4 b) { return float4(VFXSafeDiv(a.x, b.x), VFXSafeDiv(a.y, b.y), VFXSafeDiv(a.z, b.z), VFXSafeDiv(a.w, b.w)); }\n\n"
            << "struct VFXGpuForceField {\n"
            << "    float4 PositionAndRadius;\n"
            << "    float4 DirectionAndStrength;\n"
            << "    float4 Params0;\n"
            << "    uint   Type;\n"
            << "    uint   Falloff;\n"
            << "    float  AxialLift;\n"
            << "    float  Pad;\n"
            << "};\n\n"
            << "float3 VFXMod289_3(float3 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }\n"
            << "float4 VFXMod289_4(float4 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }\n"
            << "float4 VFXPermute4(float4 x) { return VFXMod289_4(((x * 34.0) + 1.0) * x); }\n"
            << "float4 VFXTaylorInvSqrt4(float4 r) { return 1.79284291400159 - 0.85373472095314 * r; }\n\n"
            << "float VFXSimplexNoise3D(float3 v) {\n"
            << "    const float2 C = float2(1.0 / 6.0, 1.0 / 3.0);\n"
            << "    const float4 D = float4(0.0, 0.5, 1.0, 2.0);\n"
            << "    float3 i  = floor(v + dot(v, C.yyy));\n"
            << "    float3 x0 = v - i + dot(i, C.xxx);\n"
            << "    float3 g  = step(x0.yzx, x0.xyz);\n"
            << "    float3 l  = 1.0 - g;\n"
            << "    float3 i1 = min(g.xyz, l.zxy);\n"
            << "    float3 i2 = max(g.xyz, l.zxy);\n"
            << "    float3 x1 = x0 - i1 + C.xxx;\n"
            << "    float3 x2 = x0 - i2 + C.yyy;\n"
            << "    float3 x3 = x0 - D.yyy;\n"
            << "    i = VFXMod289_3(i);\n"
            << "    float4 p = VFXPermute4(VFXPermute4(VFXPermute4(i.z + float4(0.0, i1.z, i2.z, 1.0)) + i.y + float4(0.0, i1.y, i2.y, 1.0)) + i.x + float4(0.0, i1.x, i2.x, 1.0));\n"
            << "    const float n_ = 0.142857142857;\n"
            << "    const float3 ns = n_ * D.wyz - D.xzx;\n"
            << "    float4 j = p - 49.0 * floor(p * ns.z * ns.z);\n"
            << "    float4 x_ = floor(j * ns.z);\n"
            << "    float4 y_ = floor(j - 7.0 * x_);\n"
            << "    float4 x = x_ * ns.x + ns.yyyy;\n"
            << "    float4 y = y_ * ns.x + ns.yyyy;\n"
            << "    float4 h = 1.0 - abs(x) - abs(y);\n"
            << "    float4 b0 = float4(x.xy, y.xy);\n"
            << "    float4 b1 = float4(x.zw, y.zw);\n"
            << "    float4 s0 = floor(b0) * 2.0 + 1.0;\n"
            << "    float4 s1 = floor(b1) * 2.0 + 1.0;\n"
            << "    float4 sh = -step(h, float4(0.0, 0.0, 0.0, 0.0));\n"
            << "    float4 a0 = b0.xzyw + s0.xzyw * sh.xxyy;\n"
            << "    float4 a1 = b1.xzyw + s1.xzyw * sh.zzww;\n"
            << "    float3 p0 = float3(a0.xy, h.x);\n"
            << "    float3 p1 = float3(a0.zw, h.y);\n"
            << "    float3 p2 = float3(a1.xy, h.z);\n"
            << "    float3 p3 = float3(a1.zw, h.w);\n"
            << "    float4 norm = VFXTaylorInvSqrt4(float4(dot(p0, p0), dot(p1, p1), dot(p2, p2), dot(p3, p3)));\n"
            << "    p0 *= norm.x; p1 *= norm.y; p2 *= norm.z; p3 *= norm.w;\n"
            << "    float4 m = max(0.6 - float4(dot(x0, x0), dot(x1, x1), dot(x2, x2), dot(x3, x3)), 0.0);\n"
            << "    m = m * m;\n"
            << "    return 42.0 * dot(m * m, float4(dot(p0, x0), dot(p1, x1), dot(p2, x2), dot(p3, x3)));\n"
            << "}\n\n"
            << "float VFXCurlFBM(float3 p, uint octaves, float lacunarity, float persistence) {\n"
            << "    if (octaves <= 1u) return VFXSimplexNoise3D(p);\n"
            << "    float total = 0.0; float amplitude = 1.0; float maxAmp = 0.0; float3 freqPos = p;\n"
            << "    uint cap = min(octaves, 8u);\n"
            << "    [loop]\n"
            << "    for (uint i = 0u; i < cap; ++i) {\n"
            << "        total += VFXSimplexNoise3D(freqPos) * amplitude;\n"
            << "        maxAmp += amplitude;\n"
            << "        amplitude *= persistence;\n"
            << "        freqPos *= lacunarity;\n"
            << "    }\n"
            << "    return (maxAmp > 0.0) ? (total / maxAmp) : 0.0;\n"
            << "}\n\n"
            << "float3 VFXCurlVectorPotential(float3 p, uint octaves, float lacunarity, float persistence) {\n"
            << "    const float3 offsetY = float3(31.4159265, -47.8530718, 12.9876543);\n"
            << "    const float3 offsetZ = float3(-61.1234567, 73.4567891, -89.0123456);\n"
            << "    if (octaves <= 1u) return float3(VFXSimplexNoise3D(p), VFXSimplexNoise3D(p + offsetY), VFXSimplexNoise3D(p + offsetZ));\n"
            << "    return float3(VFXCurlFBM(p, octaves, lacunarity, persistence), VFXCurlFBM(p + offsetY, octaves, lacunarity, persistence), VFXCurlFBM(p + offsetZ, octaves, lacunarity, persistence));\n"
            << "}\n\n"
            << "float3 VFXEvaluateCurlNoise(float3 pos, float frequency, float strength, uint octaves, float lacunarity, float persistence) {\n"
            << "    if (strength == 0.0) return float3(0.0, 0.0, 0.0);\n"
            << "    float3 p = pos * frequency;\n"
            << "    const float eps = 0.001; const float inv2Eps = 1.0 / (2.0 * eps);\n"
            << "    float3 pxPlus  = VFXCurlVectorPotential(p + float3(eps, 0.0, 0.0), octaves, lacunarity, persistence);\n"
            << "    float3 pxMinus = VFXCurlVectorPotential(p - float3(eps, 0.0, 0.0), octaves, lacunarity, persistence);\n"
            << "    float3 pyPlus  = VFXCurlVectorPotential(p + float3(0.0, eps, 0.0), octaves, lacunarity, persistence);\n"
            << "    float3 pyMinus = VFXCurlVectorPotential(p - float3(0.0, eps, 0.0), octaves, lacunarity, persistence);\n"
            << "    float3 pzPlus  = VFXCurlVectorPotential(p + float3(0.0, 0.0, eps), octaves, lacunarity, persistence);\n"
            << "    float3 pzMinus = VFXCurlVectorPotential(p - float3(0.0, 0.0, eps), octaves, lacunarity, persistence);\n"
            << "    return float3((pyPlus.z - pyMinus.z - (pzPlus.y - pzMinus.y)) * inv2Eps,\n"
            << "                  (pzPlus.x - pzMinus.x - (pxPlus.z - pxMinus.z)) * inv2Eps,\n"
            << "                  (pxPlus.y - pxMinus.y - (pyPlus.x - pyMinus.x)) * inv2Eps) * strength;\n"
            << "}\n\n"
            << "float3 VFXEvaluateCurlNoiseAnimated(float3 pos, float time, float frequency, float strength, float3 scrollSpeed, uint octaves, float lacunarity, float persistence) {\n"
            << "    if (strength == 0.0) return float3(0.0, 0.0, 0.0);\n"
            << "    return VFXEvaluateCurlNoise(pos + scrollSpeed * time, frequency, strength, octaves, lacunarity, persistence);\n"
            << "}\n\n"
            << "float3 VFXSampleCurlNoise3D(float3 p) {\n"
            << "    return VFXEvaluateCurlNoise(p, 1.0, 1.0, 1u, 2.0, 0.5);\n"
            << "}\n\n"
            << "float3 KiteEvalForceField(VFXGpuForceField f, float3 p, float3 v, float time) {\n"
            << "    if (f.Type == 0u) {\n"
            << "        float spd = f.DirectionAndStrength.w;\n"
            << "        if (f.Params0.y > 0.0 && f.Params0.z > 0.0) spd *= (1.0 + f.Params0.z * sin(f.Params0.y * time));\n"
            << "        return (f.DirectionAndStrength.xyz * spd - v) * f.Params0.x;\n"
            << "    }\n"
            << "    if (f.Type == 1u) return float3(0.0, f.DirectionAndStrength.w, 0.0);\n"
            << "    if (f.Type == 2u) {\n"
            << "        float3 d = f.PositionAndRadius.xyz - p; float dist = length(d); float rad = f.PositionAndRadius.w;\n"
            << "        if (dist < 1e-4 || (rad > 0.0 && dist > rad)) return float3(0.0, 0.0, 0.0);\n"
            << "        float fall = 1.0;\n"
            << "        if (rad > 0.0) { if (f.Falloff == 1u) fall = 1.0 - dist / rad; else if (f.Falloff == 2u) fall = 1.0 / (1.0 + dist * dist); }\n"
            << "        return (d / dist) * (f.DirectionAndStrength.w * fall);\n"
            << "    }\n"
            << "    if (f.Type == 3u) {\n"
            << "        float axLen = length(f.DirectionAndStrength.xyz);\n"
            << "        float3 axis = (axLen > 1e-5) ? (f.DirectionAndStrength.xyz / axLen) : float3(0.0, 1.0, 0.0);\n"
            << "        float3 d = p - f.PositionAndRadius.xyz; float3 rVec = d - axis * dot(d, axis); float r = length(rVec); float rad = f.PositionAndRadius.w;\n"
            << "        if (r < 1e-4 || (rad > 0.0 && r > rad)) return float3(0.0, 0.0, 0.0);\n"
            << "        float3 rDir = rVec / r; float3 tRaw = cross(axis, rDir); float tLen = length(tRaw);\n"
            << "        float3 tDir = (tLen > 1e-5) ? (tRaw / tLen) : float3(1.0, 0.0, 0.0);\n"
            << "        float fall = (rad > 0.0) ? (1.0 - r / rad) : 1.0;\n"
            << "        return (tDir * f.DirectionAndStrength.w - rDir * f.Params0.w + axis * f.AxialLift) * fall;\n"
            << "    }\n"
            << "    return float3(0.0, 0.0, 0.0);\n"
            << "}\n\n"
            << "inline bool KiteIsValidSceneDepth(float rawDepth) { return isfinite(rawDepth) && rawDepth > 1e-6f && rawDepth <= 1.0f; }\n"
            << "float KiteLinearizeSceneDepth(float rawDepth, float4x4 projMatrix) {\n"
            << "    if (abs(projMatrix[3][2]) > 1e-4) {\n"
            << "        float denom = rawDepth + projMatrix[2][2];\n"
            << "        float safeDenom = (abs(denom) < 1e-6) ? (denom < 0.0 ? -1e-6 : 1e-6) : denom;\n"
            << "        return max(0.0, projMatrix[2][3] / safeDenom);\n"
            << "    }\n"
            << "    float orthoScale = (abs(projMatrix[2][2]) > 1e-6) ? projMatrix[2][2] : -1.0;\n"
            << "    return max(0.0, abs((rawDepth - projMatrix[2][3]) / orthoScale));\n"
            << "}\n\n"
            << "struct VFXGpuCollider {\n"
            << "    float4 Data0;\n"
            << "    float4 Data1;\n"
            << "    float4 Material;\n"
            << "    uint   Type;\n"
            << "    uint   Flags;\n"
            << "    float  Pad0;\n"
            << "    float  Pad1;\n"
            << "};\n\n"
            << "struct VFXGpuEventRecord {\n"
            << "    float3 Position;\n"
            << "    float  Scale;\n"
            << "    float3 Velocity;\n"
            << "    uint   SeedSalt;\n"
            << "    float4 Color;\n"
            << "};\n\n"
            << "void VFXBounceVelocity(float3 normal, float effRest, float effFric, float minBounceSpeed, inout float3 vel) {\n"
            << "    float vn = dot(vel, normal);\n"
            << "    if (vn < 0.0) {\n"
            << "        float bounceSpeed = -vn * effRest;\n"
            << "        if (bounceSpeed < minBounceSpeed) bounceSpeed = 0.0;\n"
            << "        float3 vt = vel - (vn * normal);\n"
            << "        vt *= clamp(1.0 - effFric, 0.0, 1.0);\n"
            << "        vel = (normal * bounceSpeed) + vt;\n"
            << "    }\n"
            << "}\n\n"
            << "bool VFXResolveFloorCollision(float floorY, float radius, float effRest, float effFric, float minBounceSpeed, inout float3 pos, inout float3 vel, out float3 outNormal) {\n"
            << "    outNormal = float3(0.0, 1.0, 0.0);\n"
            << "    if (pos.y - radius < floorY) { pos.y = floorY + radius; VFXBounceVelocity(outNormal, effRest, effFric, minBounceSpeed, vel); return true; }\n"
            << "    return false;\n"
            << "}\n\n"
            << "bool VFXResolveAnalyticCollider(VFXGpuCollider c, inout float3 pos, inout float3 vel, float radius, float defRest, float defFric, float minBounceSpeed, out float3 outNormal) {\n"
            << "    outNormal = float3(0.0, 1.0, 0.0);\n"
            << "    float effRest = (c.Material.x >= 0.0) ? c.Material.x : defRest;\n"
            << "    float effFric = (c.Material.y >= 0.0) ? c.Material.y : defFric;\n"
            << "    bool collideInside = (c.Material.w > 0.5);\n"
            << "    if (c.Type == 0u) {\n"
            << "        float nLen = length(c.Data0.xyz); float3 n = (nLen > 1e-5) ? (c.Data0.xyz / nLen) : float3(0.0, 1.0, 0.0);\n"
            << "        float dist = dot(n, pos) + c.Data0.w;\n"
            << "        if (dist >= radius) return false;\n"
            << "        pos += n * (radius - dist); VFXBounceVelocity(n, effRest, effFric, minBounceSpeed, vel); outNormal = n; return true;\n"
            << "    }\n"
            << "    if (c.Type == 1u) {\n"
            << "        if (collideInside) {\n"
            << "            float3 effMin = c.Data0.xyz + float3(radius, radius, radius); float3 effMax = c.Data1.xyz - float3(radius, radius, radius); bool hit = false;\n"
            << "            if (pos.x < effMin.x) { pos.x = effMin.x; if (vel.x < 0.0) { float b = -vel.x * effRest; vel.x = (b < minBounceSpeed) ? 0.0 : b; vel.yz *= clamp(1.0 - effFric, 0.0, 1.0); } outNormal = float3(1.0, 0.0, 0.0); hit = true; }\n"
            << "            else if (pos.x > effMax.x) { pos.x = effMax.x; if (vel.x > 0.0) { float b = -vel.x * effRest; vel.x = (-b < minBounceSpeed) ? 0.0 : b; vel.yz *= clamp(1.0 - effFric, 0.0, 1.0); } outNormal = float3(-1.0, 0.0, 0.0); hit = true; }\n"
            << "            if (pos.y < effMin.y) { pos.y = effMin.y; if (vel.y < 0.0) { float b = -vel.y * effRest; vel.y = (b < minBounceSpeed) ? 0.0 : b; vel.xz *= clamp(1.0 - effFric, 0.0, 1.0); } outNormal = float3(0.0, 1.0, 0.0); hit = true; }\n"
            << "            else if (pos.y > effMax.y) { pos.y = effMax.y; if (vel.y > 0.0) { float b = -vel.y * effRest; vel.y = (-b < minBounceSpeed) ? 0.0 : b; vel.xz *= clamp(1.0 - effFric, 0.0, 1.0); } outNormal = float3(0.0, -1.0, 0.0); hit = true; }\n"
            << "            if (pos.z < effMin.z) { pos.z = effMin.z; if (vel.z < 0.0) { float b = -vel.z * effRest; vel.z = (b < minBounceSpeed) ? 0.0 : b; vel.xy *= clamp(1.0 - effFric, 0.0, 1.0); } outNormal = float3(0.0, 0.0, 1.0); hit = true; }\n"
            << "            else if (pos.z > effMax.z) { pos.z = effMax.z; if (vel.z > 0.0) { float b = -vel.z * effRest; vel.z = (-b < minBounceSpeed) ? 0.0 : b; vel.xy *= clamp(1.0 - effFric, 0.0, 1.0); } outNormal = float3(0.0, 0.0, -1.0); hit = true; }\n"
            << "            return hit;\n"
            << "        } else {\n"
            << "            float3 expMin = c.Data0.xyz - float3(radius, radius, radius); float3 expMax = c.Data1.xyz + float3(radius, radius, radius);\n"
            << "            if (pos.x >= expMin.x && pos.x <= expMax.x && pos.y >= expMin.y && pos.y <= expMax.y && pos.z >= expMin.z && pos.z <= expMax.z) {\n"
            << "                float dMinX = pos.x - expMin.x; float dMaxX = expMax.x - pos.x; float dMinY = pos.y - expMin.y; float dMaxY = expMax.y - pos.y; float dMinZ = pos.z - expMin.z; float dMaxZ = expMax.z - pos.z;\n"
            << "                float minD = min(min(dMinX, dMaxX), min(min(dMinY, dMaxY), min(dMinZ, dMaxZ)));\n"
            << "                if (minD == dMinX) { outNormal = float3(-1.0, 0.0, 0.0); pos.x = expMin.x; } else if (minD == dMaxX) { outNormal = float3(1.0, 0.0, 0.0); pos.x = expMax.x; }\n"
            << "                else if (minD == dMinY) { outNormal = float3(0.0, -1.0, 0.0); pos.y = expMin.y; } else if (minD == dMaxY) { outNormal = float3(0.0, 1.0, 0.0); pos.y = expMax.y; }\n"
            << "                else if (minD == dMinZ) { outNormal = float3(0.0, 0.0, -1.0); pos.z = expMin.z; } else { outNormal = float3(0.0, 0.0, 1.0); pos.z = expMax.z; }\n"
            << "                VFXBounceVelocity(outNormal, effRest, effFric, minBounceSpeed, vel); return true;\n"
            << "            }\n"
            << "            return false;\n"
            << "        }\n"
            << "    }\n"
            << "    if (c.Type == 2u) {\n"
            << "        float sRad = c.Data0.w; if (sRad <= 0.0) return false;\n"
            << "        float3 rel = pos - c.Data0.xyz; float dist = length(rel);\n"
            << "        if (collideInside) {\n"
            << "            float limit = max(0.0, sRad - radius); if (dist <= limit) return false;\n"
            << "            float3 n = (dist > 1e-6) ? (-rel / dist) : float3(0.0, 1.0, 0.0); pos = c.Data0.xyz - n * limit;\n"
            << "            VFXBounceVelocity(n, effRest, effFric, minBounceSpeed, vel); outNormal = n; return true;\n"
            << "        } else {\n"
            << "            float minAllowed = sRad + radius; if (dist >= minAllowed) return false;\n"
            << "            float3 n = (dist > 1e-6) ? (rel / dist) : float3(0.0, 1.0, 0.0); pos = c.Data0.xyz + n * minAllowed;\n"
            << "            VFXBounceVelocity(n, effRest, effFric, minBounceSpeed, vel); outNormal = n; return true;\n"
            << "        }\n"
            << "    }\n"
            << "    return false;\n"
            << "}\n\n"
            << "float3 VFXReconstructWorldFromDepth(float2 uvCoord, float rawD, float4x4 invVP) {\n"
            << "    float2 ndc = float2(uvCoord.x * 2.0 - 1.0, 1.0 - uvCoord.y * 2.0);\n"
            << "    float4 h = mul(invVP, float4(ndc, rawD, 1.0));\n"
            << "    float safeW = (abs(h.w) > 1e-6) ? h.w : (h.w < 0.0 ? -1e-6 : 1e-6);\n"
            << "    return h.xyz / safeW;\n"
            << "}\n\n"
            << "bool VFXResolveDepthCollision(Texture2D<float> depthTex, SamplerState ptSampler, float4x4 prevVP, float4x4 prevInvVP, float4x4 prevProj, float4 depthDims, float4 camPosAndFlags, float radius, float thickness, float effRest, float effFric, float minBounceSpeed, inout float3 posWS, inout float3 velWS, out float3 outNormal) {\n"
            << "    outNormal = float3(0.0, 1.0, 0.0); if (camPosAndFlags.w <= 0.5) return false;\n"
            << "    float4 clip = mul(prevVP, float4(posWS, 1.0)); if (clip.w <= 1e-4) return false;\n"
            << "    float2 ndc = clip.xy / clip.w; float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);\n"
            << "    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return false;\n"
            << "    float pNDCz = clip.z / clip.w; if (pNDCz <= 0.0 || pNDCz > 1.0) return false;\n"
            << "    float dC = depthTex.SampleLevel(ptSampler, uv, 0.0); if (!KiteIsValidSceneDepth(dC)) return false;\n"
            << "    float sceneLinZ = KiteLinearizeSceneDepth(dC, prevProj); float particleLinZ = KiteLinearizeSceneDepth(pNDCz, prevProj);\n"
            << "    float pen = (particleLinZ + radius) - sceneLinZ;\n"
            << "    if (pen <= 0.0 || pen > max(thickness, radius + 0.05)) return false;\n"
            << "    float3 pC = VFXReconstructWorldFromDepth(uv, dC, prevInvVP); float2 texel = depthDims.zw;\n"
            << "    float2 uvL = saturate(uv - float2(texel.x, 0.0)); float2 uvR = saturate(uv + float2(texel.x, 0.0));\n"
            << "    float2 uvU = saturate(uv - float2(0.0, texel.y)); float2 uvD = saturate(uv + float2(0.0, texel.y));\n"
            << "    float dL = depthTex.SampleLevel(ptSampler, uvL, 0.0); float dR = depthTex.SampleLevel(ptSampler, uvR, 0.0);\n"
            << "    float dU = depthTex.SampleLevel(ptSampler, uvU, 0.0); float dD = depthTex.SampleLevel(ptSampler, uvD, 0.0);\n"
            << "    bool validL = KiteIsValidSceneDepth(dL); bool validR = KiteIsValidSceneDepth(dR); bool validU = KiteIsValidSceneDepth(dU); bool validD = KiteIsValidSceneDepth(dD);\n"
            << "    float errL = validL ? abs(KiteLinearizeSceneDepth(dL, prevProj) - sceneLinZ) : 1e30;\n"
            << "    float errR = validR ? abs(KiteLinearizeSceneDepth(dR, prevProj) - sceneLinZ) : 1e30;\n"
            << "    float errU = validU ? abs(KiteLinearizeSceneDepth(dU, prevProj) - sceneLinZ) : 1e30;\n"
            << "    float errD = validD ? abs(KiteLinearizeSceneDepth(dD, prevProj) - sceneLinZ) : 1e30;\n"
            << "    float3 dPosX = float3(0.0, 0.0, 0.0); if (validR || validL) { if (errR <= errL) dPosX = VFXReconstructWorldFromDepth(uvR, dR, prevInvVP) - pC; else dPosX = pC - VFXReconstructWorldFromDepth(uvL, dL, prevInvVP); }\n"
            << "    float3 dPosY = float3(0.0, 0.0, 0.0); if (validD || validU) { if (errD <= errU) dPosY = VFXReconstructWorldFromDepth(uvD, dD, prevInvVP) - pC; else dPosY = pC - VFXReconstructWorldFromDepth(uvU, dU, prevInvVP); }\n"
            << "    float3 viewDir = camPosAndFlags.xyz - pC; float viewLen = length(viewDir);\n"
            << "    float3 fallbackN = (viewLen > 1e-5) ? (viewDir / viewLen) : float3(0.0, 1.0, 0.0);\n"
            << "    float3 nRaw = cross(dPosY, dPosX); float nLen = length(nRaw);\n"
            << "    float3 normal = (nLen > 1e-5) ? (nRaw / nLen) : fallbackN;\n"
            << "    if (dot(normal, fallbackN) < 0.0) normal = -normal;\n"
            << "    float signedDist = dot(posWS - pC, normal); if (signedDist < radius) posWS += normal * (radius - signedDist);\n"
            << "    VFXBounceVelocity(normal, effRest, effFric, minBounceSpeed, velWS); outNormal = normal; return true;\n"
            << "}\n\n"
            << "struct VFXGpuParticleState {\n"
            << "    float3 Position;\n"
            << "    float  Age;\n"
            << "    float3 Velocity;\n"
            << "    float  Lifetime;\n"
            << "    float  StartSize;\n"
            << "    float  EndSize;\n"
            << "    float  Rotation;\n"
            << "    float  AngularVelocity;\n"
            << "    float4 StartColor;\n"
            << "    float4 CustomData;\n"
            << "    uint   SeedUID;\n"
            << "    uint   AliveFlags;\n"
            << "    uint   Pad0;\n"
            << "    uint   Pad1;\n"
            << "};\n\n"
            << "struct VFXGpuBridgeSpawn {\n"
            << "    float3 Position;\n"
            << "    float  Scale;\n"
            << "    float3 Velocity;\n"
            << "    uint   SeedSalt;\n"
            << "    float4 Color;\n"
            << "};\n\n"
            << "struct VFXRenderParticle {\n"
            << "    float3 Position;         float ScaleX;\n"
            << "    float3 Velocity;         float ScaleY;\n"
            << "    float  ScaleZ;           uint  QuatSnorm16_XY;\n"
            << "    uint   QuatSnorm16_ZW;   uint  ParticleUID;\n"
            << "    uint   ColorRG_Half;     uint  ColorBA_Half;\n"
            << "    uint   FlipbookFrames16; uint  AgeAndSubBlend_Half2;\n"
            << "};\n\n"
            << "struct DrawIndexedCommand {\n"
            << "    uint indexNum;\n"
            << "    uint instanceNum;\n"
            << "    uint baseIndex;\n"
            << "    int  baseVertex;\n"
            << "    uint baseInstance;\n"
            << "};\n\n"
            << "cbuffer VFXGpuUberParams : register(b0, space0) {\n"
            << "    float4x4 u_LocalToWorld;\n"
            << "    float4   u_ConstantAccelAndGravity;\n"
            << "    float4   u_TimeAndDrag;\n"
            << "    float4   u_Ranges0;\n"
            << "    float4   u_Ranges1;\n"
            << "    float4   u_RotRanges;\n"
            << "    float4   u_StartColor;\n"
            << "    float4   u_EndColor;\n"
            << "    float4   u_ShapeParams;\n"
            << "    float4   u_ShapeDirAndSurface;\n"
            << "    uint4    u_CountsAndSeed;\n"
            << "    uint4    u_FlagsAndBridge;\n"
            << "    uint4    u_IndirectAndFlipbook;\n"
            << "    uint4    u_BridgeSliceAndReserved;\n"
            << "    float4   u_VFXExposedParams[16];\n"
            << "    uint4    u_CurveLutRows0;\n"
            << "    uint4    u_CurveLutRows1;\n"
            << "    uint4    u_CurveLutMeta;\n"
            << "    float4   u_CurlNoiseParams0;\n"
            << "    float4   u_CurlNoiseScrollAndOctaves;\n"
            << "    float4   u_PrevEmitterPosAndDistance;\n"
            << "    float4   u_LwcOriginShiftAndBuoyancy;\n"
            << "    float4   u_OrbitalVelAndRadial;\n"
            << "    float4   u_OrbitalCenterAndFlags;\n"
            << "    float4   u_EmitterWorldVelocityAndFlags;\n"
            << "    float4   u_EmitterWindAndInfluence;\n"
            << "    uint4    u_CollisionAndEventMeta;\n"
            << "    float4   u_CollisionParams0;\n"
            << "    float4   u_CollisionParams1;\n"
            << "    uint4    u_EventSubEmitterMeta;\n"
            << "    float4   u_VectorFieldBoundsMinAndIntensity;\n"
            << "    float4   u_VectorFieldBoundsMaxAndTightness;\n"
            << "    float4   u_VectorFieldScaleAndReserved;\n"
            << "    float4   u_VectorFieldOffsetAndReserved;\n"
            << "    uint4    u_VectorFieldMeta;\n"
            << "    uint4    u_MeshSurfaceMeta;\n"
            << "    uint4    u_MeshSurfaceMorph;\n"
            << "    float4   u_MeshSurfaceScaleAndHybrid;\n"
            << "    float4   u_ReservedM39[8];\n"
            << "};\n\n"
            << "struct VFXGpuMeshAliasEntry {\n"
            << "    float ProbThreshold; uint AliasIndex; uint I0; uint I1; uint I2; uint Flags; uint Pad0; uint Pad1;\n"
            << "};\n"
            << "struct VFXGpuMeshSurfaceVertex {\n"
            << "    float3 Position; float Pad0; float3 Normal; float Pad1;\n"
            << "};\n"
            << "struct VFXGpuSkeletalVertex {\n"
            << "    float3 Position; uint NormalOctXY; uint TangentOctXY; uint UV0_Half2; uint ColorRGBA8;\n"
            << "    uint JointIndices01; uint JointIndices23; uint JointWeightsUnorm8x4; uint UV1_Half2; uint MorphVertexIndexOrAux;\n"
            << "};\n"
            << "struct VFXMorphCSRDelta {\n"
            << "    float3 DeltaPos; uint TargetIndexAndFlags; uint DeltaNormalXY; uint DeltaNormalZTangentX; uint DeltaTangentYZ; uint Reserved;\n"
            << "};\n"
            << "struct VFXMorphActiveWeight {\n"
            << "    uint TargetIndex; float CurrWeight; float PrevWeight; uint Reserved;\n"
            << "};\n\n"
            << "#define KITE_MAX_RENDER_WIND_ZONES 16\n"
            << "struct KiteWindZoneGPU {\n"
            << "    float4 WorldPosAndRadius;\n"
            << "    float4 WorldDirAndStrength;\n"
            << "    float4 HalfExtentsAndTurb;\n"
            << "    float GustFrequency;\n"
            << "    float GustAmplitude;\n"
            << "    uint PackedFlags;\n"
            << "    uint AffectLayerMask;\n"
            << "};\n"
            << "cbuffer EngineWind : register(b12, space0) {\n"
            << "    float4 g_WindGlobalDirAndSpeed;\n"
            << "    float4 g_WindGlobalGustAndTurb;\n"
            << "    uint   g_WindEnabled;\n"
            << "    uint   g_WindZoneCount;\n"
            << "    float  g_WindSimTime;\n"
            << "    float  g_WindPad0;\n"
            << "    KiteWindZoneGPU g_WindZones[KITE_MAX_RENDER_WIND_ZONES];\n"
            << "};\n\n"
            << "float3 KiteWindSafeNormalize(float3 v, float3 fallback) {\n"
            << "    float lenSq = dot(v, v);\n"
            << "    return (lenSq > 1e-8) ? (v * rsqrt(lenSq)) : fallback;\n"
            << "}\n"
            << "float KiteComputeAnalyticGust(float tSec, float gustFreq) {\n"
            << "    if (gustFreq <= 0.0) return 0.0;\n"
            << "    float phase = tSec * gustFreq * 6.28318530718;\n"
            << "    return 0.5 + 0.5 * sin(phase + sin(phase * 0.37) * 0.5);\n"
            << "}\n"
            << "float3 KiteComputeAnalyticTurbulence(float3 worldPos, float3 dir, float tSec, float freq) {\n"
            << "    if (freq <= 0.0) return float3(0.0, 0.0, 0.0);\n"
            << "    float t = tSec * freq;\n"
            << "    float3 p = worldPos * 0.35 + dir * (t * 1.7);\n"
            << "    return float3(sin(p.y * 1.9 + p.z * 1.3 + t * 2.1), sin(p.z * 2.3 - p.x * 1.1 + t * 1.7) * 0.25, cos(p.x * 1.7 + p.y * 1.5 - t * 2.3));\n"
            << "}\n"
            << "float KiteComputeWindZoneWeight(KiteWindZoneGPU zone, float3 worldPos) {\n"
            << "    float3 delta = worldPos - zone.WorldPosAndRadius.xyz;\n"
            << "    uint shape = zone.PackedFlags & 3u;\n"
            << "    uint falloff = (zone.PackedFlags >> 4u) & 3u;\n"
            << "    float normalizedDist = 0.0;\n"
            << "    if (shape == 1u) {\n"
            << "        float r = max(zone.WorldPosAndRadius.w, 1e-3); float d = length(delta);\n"
            << "        if (d > r) return 0.0; normalizedDist = d / r;\n"
            << "    } else if (shape == 2u) {\n"
            << "        float3 he = max(abs(zone.HalfExtentsAndTurb.xyz), float3(1e-3, 1e-3, 1e-3));\n"
            << "        float3 ad = abs(delta) / he; float m = max(ad.x, max(ad.y, ad.z));\n"
            << "        if (m > 1.0) return 0.0; normalizedDist = m;\n"
            << "    }\n"
            << "    if (falloff == 0u) return 1.0;\n"
            << "    if (falloff == 1u) return saturate(1.0 - normalizedDist);\n"
            << "    return (1.0 / (1.0 + normalizedDist * normalizedDist * 8.0)) * saturate(1.0 - normalizedDist * normalizedDist);\n"
            << "}\n"
            << "float3 KiteSampleEngineWind(float3 worldPos, float evalTime) {\n"
            << "    float3 totalVel = float3(0.0, 0.0, 0.0);\n"
            << "    if (g_WindEnabled != 0u) {\n"
            << "        float3 dir = KiteWindSafeNormalize(g_WindGlobalDirAndSpeed.xyz, float3(1.0, 0.0, 0.0));\n"
            << "        float gust = KiteComputeAnalyticGust(evalTime, g_WindGlobalGustAndTurb.y) * g_WindGlobalGustAndTurb.x;\n"
            << "        float3 turb = KiteComputeAnalyticTurbulence(worldPos, dir, evalTime, g_WindGlobalGustAndTurb.w) * g_WindGlobalGustAndTurb.z;\n"
            << "        totalVel += dir * (g_WindGlobalDirAndSpeed.w + gust) + turb;\n"
            << "    }\n"
            << "    uint zoneCount = min(g_WindZoneCount, (uint)KITE_MAX_RENDER_WIND_ZONES);\n"
            << "    for (uint i = 0u; i < zoneCount; ++i) {\n"
            << "        KiteWindZoneGPU zone = g_WindZones[i];\n"
            << "        float weight = KiteComputeWindZoneWeight(zone, worldPos);\n"
            << "        if (weight <= 1e-5) continue;\n"
            << "        float3 zDir = KiteWindSafeNormalize(zone.WorldDirAndStrength.xyz, float3(1.0, 0.0, 0.0));\n"
            << "        float gust = 1.0 + KiteComputeAnalyticGust(evalTime, zone.GustFrequency) * zone.GustAmplitude;\n"
            << "        float3 turb = KiteComputeAnalyticTurbulence(worldPos, zDir, evalTime, 1.0) * zone.HalfExtentsAndTurb.w;\n"
            << "        uint mode = (zone.PackedFlags >> 2u) & 3u;\n"
            << "        if (mode == 2u) {\n"
            << "            float3 axis = KiteWindSafeNormalize(zDir, float3(0.0, 1.0, 0.0));\n"
            << "            float3 radial = worldPos - zone.WorldPosAndRadius.xyz;\n"
            << "            float3 planar = radial - axis * dot(radial, axis);\n"
            << "            float3 tangent = KiteWindSafeNormalize(cross(axis, planar), float3(1.0, 0.0, 0.0));\n"
            << "            totalVel += (tangent * (zone.WorldDirAndStrength.w * gust) + turb) * weight;\n"
            << "        } else {\n"
            << "            float3 zoneVel = (zDir * (zone.WorldDirAndStrength.w * gust) + turb) * weight;\n"
            << "            totalVel = (mode == 1u) ? lerp(totalVel, zoneVel, weight) : (totalVel + zoneVel);\n"
            << "        }\n"
            << "    }\n"
            << "    return totalVel;\n"
            << "}\n\n"
            << "RWStructuredBuffer<VFXGpuParticleState> g_StateBuffer     : register(u0, space1);\n"
            << "RWStructuredBuffer<uint>                g_FreeStack       : register(u1, space1);\n"
            << "RWStructuredBuffer<uint>                g_FreeCount       : register(u2, space1);\n"
            << "RWStructuredBuffer<uint>                g_AliveA          : register(u3, space1);\n"
            << "RWStructuredBuffer<uint>                g_AliveB          : register(u4, space1);\n"
            << "RWStructuredBuffer<uint>                g_Counters        : register(u5, space1);\n"
            << "RWStructuredBuffer<VFXRenderParticle>   g_RenderParticles : register(u6, space1);\n"
            << "RWStructuredBuffer<DrawIndexedCommand>  g_IndirectArgs    : register(u7, space1);\n"
            << "StructuredBuffer<VFXGpuBridgeSpawn>     g_BridgeSpawns    : register(t0, space2);\n"
            << "StructuredBuffer<VFXGpuForceField>      g_ForceFields     : register(t1, space2);\n"
            << "StructuredBuffer<VFXGpuCollider>        g_Colliders       : register(t2, space2);\n"
            << "StructuredBuffer<VFXGpuEventRecord>     g_PrevEventRing   : register(t3, space2);\n"
            << "Texture2D<float4>                       g_VFXCurveLutAtlas       : register(t4, space2);\n"
            << "Texture2D<float>                        g_PrevSceneDepth         : register(t5, space2);\n"
            << "Texture3D<float4>                       g_VectorField3D          : register(t6, space2);\n"
            << "StructuredBuffer<VFXGpuMeshAliasEntry>    g_MeshSurfaceAlias       : register(t13, space2);\n"
            << "StructuredBuffer<VFXGpuMeshSurfaceVertex> g_MeshSurfaceVertices    : register(t14, space2);\n"
            << "StructuredBuffer<VFXGpuSkeletalVertex>    g_SkeletalSourceVertices : register(t15, space2);\n"
            << "cbuffer VFXGpuFrameSimCB : register(b8, space2) {\n"
            << "    float4x4 u_DepthPrevViewProj;\n"
            << "    float4x4 u_DepthPrevInvViewProj;\n"
            << "    float4x4 u_DepthPrevProj;\n"
            << "    float4   u_DepthDimsAndFlags;\n"
            << "    float4   u_DepthCamPosAndFlags;\n"
            << "    uint4    u_EventRingConfig;\n"
            << "    float4   u_FrameSimPad;\n"
            << "};\n"
            << "SamplerState                            g_VFXLutSampler          : register(s0, space2);\n"
            << "SamplerState                            g_VFXPointSampler        : register(s1, space2);\n"
            << "SamplerState                            g_VFXWrapSampler         : register(s2, space2);\n"
            << "RWStructuredBuffer<VFXGpuEventRecord>   g_CurrEventRing          : register(u10, space2);\n"
            << "RWStructuredBuffer<VFXGpuEventRecord>   g_NextEventRing          : register(u11, space2);\n"
            << "RWStructuredBuffer<uint>                g_EventCounters          : register(u12, space2);\n"
            << "StructuredBuffer<float4>                g_SkinBonePalette        : register(t0, space6);\n"
            << "StructuredBuffer<VFXMorphCSRDelta>      g_MorphDeltaArena        : register(t1, space6);\n"
            << "StructuredBuffer<VFXMorphActiveWeight>  g_MorphActiveWeights     : register(t2, space6);\n\n"
            << "float3 VFXWorldToLocalPos(float3 pWS) {\n"
            << "    float3 t = float3(u_LocalToWorld[0][3], u_LocalToWorld[1][3], u_LocalToWorld[2][3]);\n"
            << "    float3 d = pWS - t;\n"
            << "    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);\n"
            << "    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);\n"
            << "    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);\n"
            << "    return float3(dot(d, c0) / max(dot(c0, c0), 1e-8), dot(d, c1) / max(dot(c1, c1), 1e-8), dot(d, c2) / max(dot(c2, c2), 1e-8));\n"
            << "}\n\n"
            << "float3 VFXWorldToLocalDir(float3 vWS) {\n"
            << "    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);\n"
            << "    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);\n"
            << "    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);\n"
            << "    return float3(dot(vWS, c0) / max(dot(c0, c0), 1e-8), dot(vWS, c1) / max(dot(c1, c1), 1e-8), dot(vWS, c2) / max(dot(c2, c2), 1e-8));\n"
            << "}\n\n"
            << "float VFXGetLocalToWorldMaxScale() {\n"
            << "    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);\n"
            << "    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);\n"
            << "    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);\n"
            << "    return max(length(c0), max(length(c1), length(c2)));\n"
            << "}\n\n"
            << "void VFXEmitGpuEventCurr(uint channel, uint probByte, uint subStream, float3 posWS, float3 velWS, uint seedUID, float4 col) {\n"
            << "    if (channel >= u_EventRingConfig.x || probByte == 0u) return;\n"
            << "    if (probByte < 255u) {\n"
            << "        float roll = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, seedUID, VFX_SALT_SUB_EMITTER_PROB, subStream);\n"
            << "        if (roll > (float(probByte) / 255.0)) return;\n"
            << "    }\n"
            << "    uint evIdx = 0u; InterlockedAdd(g_EventCounters[channel], 1u, evIdx); uint evCap = max(1u, u_EventRingConfig.y);\n"
            << "    if (evIdx < evCap) {\n"
            << "        VFXGpuEventRecord rec; rec.Position = posWS; rec.Scale = 1.0; rec.Velocity = velWS;\n"
            << "        rec.SeedSalt = seedUID ^ 0xA3C59AC3u ^ (subStream * 0x9E3779B9u); rec.Color = col;\n"
            << "        g_CurrEventRing[channel * evCap + evIdx] = rec;\n"
            << "    }\n"
            << "}\n\n"
            << "void VFXEmitGpuEventNext(uint channel, uint probByte, uint subStream, float3 posWS, float3 velWS, uint seedUID, float4 col) {\n"
            << "    if (channel >= u_EventRingConfig.x || probByte == 0u) return;\n"
            << "    if (probByte < 255u) {\n"
            << "        float roll = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, seedUID, VFX_SALT_SUB_EMITTER_PROB, subStream);\n"
            << "        if (roll > (float(probByte) / 255.0)) return;\n"
            << "    }\n"
            << "    uint evIdx = 0u; InterlockedAdd(g_EventCounters[128u + channel], 1u, evIdx); uint evCap = max(1u, u_EventRingConfig.y);\n"
            << "    if (evIdx < evCap) {\n"
            << "        VFXGpuEventRecord rec; rec.Position = posWS; rec.Scale = 1.0; rec.Velocity = velWS;\n"
            << "        rec.SeedSalt = seedUID ^ 0xA3C59AC3u ^ (subStream * 0x9E3779B9u); rec.Color = col;\n"
            << "        g_NextEventRing[channel * evCap + evIdx] = rec;\n"
            << "    }\n"
            << "}\n\n"
            << "float4 VFXSampleLutRow(uint rowIdx, float t) {\n"
            << "    float w = max(2.0, float(u_CurveLutMeta.x));\n"
            << "    float h = max(1.0, float(u_CurveLutMeta.y));\n"
            << "    float u = (0.5 + saturate(t) * (w - 1.0)) / w;\n"
            << "    float v = (float(rowIdx) + 0.5) / h;\n"
            << "    return g_VFXCurveLutAtlas.SampleLevel(g_VFXLutSampler, float2(u, v), 0.0);\n"
            << "}\n\n"
            << "float3 VFXTransformVecSpace(float3 vec, bool vecIsLocal, bool simIsLocal) {\n"
            << "    if (vecIsLocal == simIsLocal) return vec;\n"
            << "    float3 c0 = normalize(float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]) + float3(1e-8, 0.0, 0.0));\n"
            << "    float3 c1 = normalize(float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]) + float3(0.0, 1e-8, 0.0));\n"
            << "    float3 c2 = normalize(float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]) + float3(0.0, 0.0, 1e-8));\n"
            << "    if (vecIsLocal) return c0 * vec.x + c1 * vec.y + c2 * vec.z;\n"
            << "    return float3(dot(vec, c0), dot(vec, c1), dot(vec, c2));\n"
            << "}\n\n"
            << "float3 VFXSampleVectorField(float3 simPos, bool isLocalSim) {\n"
            << "    if ((u_VectorFieldMeta.x & 1u) == 0u) return float3(0.0, 0.0, 0.0);\n"
            << "    bool vfLocal = (u_VectorFieldMeta.x & 2u) != 0u;\n"
            << "    bool vfTiled = (u_VectorFieldMeta.x & 4u) != 0u;\n"
            << "    float3 samplePos = simPos;\n"
            << "    if (vfLocal && !isLocalSim) samplePos = VFXWorldToLocalPos(simPos);\n"
            << "    else if (!vfLocal && isLocalSim) samplePos = mul(u_LocalToWorld, float4(simPos, 1.0)).xyz;\n"
            << "    float3 vfScale = max(u_VectorFieldScaleAndReserved.xyz, float3(1e-5, 1e-5, 1e-5));\n"
            << "    float3 normPos = (samplePos - u_VectorFieldOffsetAndReserved.xyz) / vfScale;\n"
            << "    float3 bMin = u_VectorFieldBoundsMinAndIntensity.xyz;\n"
            << "    float3 bMax = u_VectorFieldBoundsMaxAndTightness.xyz;\n"
            << "    float3 extent = max(bMax - bMin, float3(1e-5, 1e-5, 1e-5));\n"
            << "    float3 uvw = (normPos - bMin) / extent;\n"
            << "    float3 sampled = float3(0.0, 0.0, 0.0);\n"
            << "    if (vfTiled) {\n"
            << "        uvw = frac(uvw);\n"
            << "        sampled = g_VectorField3D.SampleLevel(g_VFXWrapSampler, uvw, 0.0).xyz;\n"
            << "    } else {\n"
            << "        if (any(uvw < 0.0) || any(uvw > 1.0)) return float3(0.0, 0.0, 0.0);\n"
            << "        sampled = g_VectorField3D.SampleLevel(g_VFXLutSampler, uvw, 0.0).xyz;\n"
            << "    }\n"
            << "    return VFXTransformVecSpace(sampled * u_VectorFieldBoundsMinAndIntensity.w, vfLocal, isLocalSim);\n"
            << "}\n\n"
            << "uint PackHalf2(float2 v) {\n"
            << "    uint lo = f32tof16(v.x) & 0xFFFFu;\n"
            << "    uint hi = f32tof16(v.y) & 0xFFFFu;\n"
            << "    return lo | (hi << 16u);\n"
            << "}\n\n"
            << "uint PackSnorm16Pair(float a, float b) {\n"
            << "    int qa = int(round(clamp(a, -1.0, 1.0) * 32767.0));\n"
            << "    int qb = int(round(clamp(b, -1.0, 1.0) * 32767.0));\n"
            << "    return (uint(qa) & 0xFFFFu) | ((uint(qb) & 0xFFFFu) << 16u);\n"
            << "}\n\n"
            << "VFXRenderParticle PackRenderParticleWithMod(VFXGpuParticleState s, float sizeScale, float4 colorMul) {\n"
            << "    float normAge = clamp(s.Age / max(s.Lifetime, 1e-4), 0.0, 1.0);\n"
            << "    float size = (((u_FlagsAndBridge.w & 1u) != 0u) ? lerp(s.StartSize, s.EndSize, normAge) : s.StartSize);\n"
            << "    if ((u_FlagsAndBridge.w & 1u) != 0u && u_CurveLutRows0.x != 0xFFFFFFFFu) {\n"
            << "        float fracSize = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, s.SeedUID, VFX_SALT_SIZE_CURVE_FRAC, 0u);\n"
            << "        float2 szPair = VFXSampleLutRow(u_CurveLutRows0.x, normAge).xy;\n"
            << "        size *= lerp(szPair.x, szPair.y, fracSize);\n"
            << "    }\n"
            << "    size = max(size * max(sizeScale, 0.0), 0.0);\n"
            << "    float4 col = s.StartColor;\n"
            << "    if ((u_FlagsAndBridge.w & 2u) != 0u) {\n"
            << "        if (u_CurveLutRows0.y != 0xFFFFFFFFu) {\n"
            << "            col = s.StartColor * VFXSampleLutRow(u_CurveLutRows0.y, normAge);\n"
            << "        } else {\n"
            << "            col = lerp(s.StartColor, float4(u_EndColor.rgb * (s.StartColor.rgb / max(u_StartColor.rgb, float3(1e-4, 1e-4, 1e-4))), u_EndColor.a), normAge);\n"
            << "            if (max(u_StartColor.r, max(u_StartColor.g, u_StartColor.b)) <= 1e-4) {\n"
            << "                col = lerp(s.StartColor, u_EndColor, normAge);\n"
            << "            }\n"
            << "        }\n"
            << "    }\n"
            << "    if ((u_FlagsAndBridge.w & 2048u) != 0u && u_CurveLutRows0.z != 0xFFFFFFFFu) {\n"
            << "        float fracAlpha = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, s.SeedUID, VFX_SALT_ALPHA_CURVE_FRAC, 0u);\n"
            << "        float2 alPair = VFXSampleLutRow(u_CurveLutRows0.z, normAge).xy;\n"
            << "        col.a *= lerp(alPair.x, alPair.y, fracAlpha);\n"
            << "    }\n"
            << "    col *= colorMul;\n"
            << "    float halfRot = s.Rotation * 0.5;\n"
            << "    float qz = sin(halfRot);\n"
            << "    float qw = cos(halfRot);\n"
            << "    uint totalFrames = max(1u, u_IndirectAndFlipbook.y);\n"
            << "    float animCycles = float(u_IndirectAndFlipbook.z) * 0.001;\n"
            << "    bool clampFlip = (u_IndirectAndFlipbook.w & (1u << 16u)) != 0u;\n"
            << "    float rawFrame = normAge * animCycles * float(totalFrames);\n"
            << "    float fFrame = clampFlip ? clamp(rawFrame, 0.0, float(totalFrames - 1u)) : fmod(max(rawFrame, 0.0), float(totalFrames));\n"
            << "    uint frame0 = min(uint(floor(fFrame)), totalFrames - 1u);\n"
            << "    uint frame1 = clampFlip ? min(frame0 + 1u, totalFrames - 1u) : ((frame0 + 1u) % totalFrames);\n"
            << "    float subBlend = frac(fFrame);\n"
            << "    VFXRenderParticle rp;\n"
            << "    rp.Position = s.Position;\n"
            << "    rp.ScaleX = size;\n"
            << "    rp.Velocity = s.Velocity;\n"
            << "    rp.ScaleY = size;\n"
            << "    rp.ScaleZ = size;\n"
            << "    rp.QuatSnorm16_XY = PackSnorm16Pair(0.0, 0.0);\n"
            << "    rp.QuatSnorm16_ZW = PackSnorm16Pair(qz, qw);\n"
            << "    rp.ParticleUID = s.SeedUID;\n"
            << "    rp.ColorRG_Half = PackHalf2(col.rg);\n"
            << "    rp.ColorBA_Half = PackHalf2(col.ba);\n"
            << "    rp.FlipbookFrames16 = (frame0 & 0xFFFFu) | ((frame1 & 0xFFFFu) << 16u);\n"
            << "    rp.AgeAndSubBlend_Half2 = PackHalf2(float2(s.Age, subBlend));\n"
            << "    return rp;\n"
            << "}\n\n"
            << "void BuildBasis(float3 n, out float3 t, out float3 b) {\n"
            << "    float3 up = (abs(n.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);\n"
            << "    t = normalize(cross(up, n));\n"
            << "    b = cross(n, t);\n"
            << "}\n\n"
            << "float2 VFXUnpackSnorm16x2(uint packed) {\n"
            << "    int lo = int(packed << 16) >> 16;\n"
            << "    int hi = int(packed) >> 16;\n"
            << "    return clamp(float2(float(lo), float(hi)) / 32767.0, -1.0, 1.0);\n"
            << "}\n"
            << "float3 VFXDecodeOctahedral(float2 oct) {\n"
            << "    float3 n = float3(oct.x, oct.y, 1.0 - abs(oct.x) - abs(oct.y));\n"
            << "    float t = max(-n.z, 0.0);\n"
            << "    n.x += (n.x >= 0.0) ? -t : t;\n"
            << "    n.y += (n.y >= 0.0) ? -t : t;\n"
            << "    float lenSq = dot(n, n);\n"
            << "    return (lenSq > 1e-12) ? (n * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0);\n"
            << "}\n"
            << "float4 VFXUnpackUnorm8x4(uint packed) {\n"
            << "    return float4(float((packed >> 0u) & 0xFFu), float((packed >> 8u) & 0xFFu), float((packed >> 16u) & 0xFFu), float((packed >> 24u) & 0xFFu)) / 255.0;\n"
            << "}\n"
            << "float VFXLookupActiveMorphWeight(uint targetIndex) {\n"
            << "    uint count = min(u_MeshSurfaceMorph.z, 32u); uint lo = 0u; uint hi = count;\n"
            << "    while (lo < hi) {\n"
            << "        uint mid = (lo + hi) >> 1u; VFXMorphActiveWeight entry = g_MorphActiveWeights[u_MeshSurfaceMorph.y + mid];\n"
            << "        if (entry.TargetIndex == targetIndex) return entry.CurrWeight;\n"
            << "        if (entry.TargetIndex < targetIndex) lo = mid + 1u; else hi = mid;\n"
            << "    }\n"
            << "    return 0.0;\n"
            << "}\n"
            << "float3 VFXQuatRotate(float4 q, float3 v) { float3 t = 2.0 * cross(q.xyz, v); return v + q.w * t + cross(q.xyz, t); }\n"
            << "float3 VFXDualQuatTranslation(float4 qr, float4 qd) { return 2.0 * (-qd.w * qr.xyz + qr.w * qd.xyz + cross(qr.xyz, qd.xyz)); }\n"
            << "void VFXLoadSkinRows(uint paletteOffset, uint jointCount, uint jointIndex, out float4 r0, out float4 r1, out float4 r2) {\n"
            << "    uint clamped = (jointCount > 0u) ? min(jointIndex, jointCount - 1u) : 0u;\n"
            << "    uint baseIdx = (paletteOffset + clamped) * 3u;\n"
            << "    r0 = g_SkinBonePalette[baseIdx + 0u]; r1 = g_SkinBonePalette[baseIdx + 1u]; r2 = g_SkinBonePalette[baseIdx + 2u];\n"
            << "}\n"
            << "void VFXEvalSkinnedSurfaceVertex(uint vIdx, out float3 outPos, out float3 outNormal) {\n"
            << "    VFXGpuSkeletalVertex sv = g_SkeletalSourceVertices[vIdx];\n"
            << "    float3 pos = sv.Position;\n"
            << "    float3 nrm = VFXDecodeOctahedral(VFXUnpackSnorm16x2(sv.NormalOctXY));\n"
            << "    uint skinFlags = u_MeshSurfaceMorph.w;\n"
            << "    if ((u_MeshSurfaceMeta.y & 4u) != 0u && (skinFlags & 4u) != 0u && u_MeshSurfaceMorph.z > 0u) {\n"
            << "        uint spanCount = (sv.MorphVertexIndexOrAux >> 24u) & 0xFFu;\n"
            << "        uint spanStart = u_MeshSurfaceMorph.x + (sv.MorphVertexIndexOrAux & 0x00FFFFFFu);\n"
            << "        float3 deltaPos = float3(0.0, 0.0, 0.0); float3 deltaNrm = float3(0.0, 0.0, 0.0); bool anyNrm = false;\n"
            << "        for (uint mi = 0u; mi < spanCount; ++mi) {\n"
            << "            VFXMorphCSRDelta d = g_MorphDeltaArena[spanStart + mi];\n"
            << "            float w = VFXLookupActiveMorphWeight(d.TargetIndexAndFlags & 0xFFFFu);\n"
            << "            if (abs(w) > 1e-6) {\n"
            << "                deltaPos += d.DeltaPos * w;\n"
            << "                if ((d.TargetIndexAndFlags & (1u << 16u)) != 0u) {\n"
            << "                    float2 nxy = VFXUnpackSnorm16x2(d.DeltaNormalXY) * 2.0;\n"
            << "                    float2 nzt = VFXUnpackSnorm16x2(d.DeltaNormalZTangentX) * 2.0;\n"
            << "                    deltaNrm += float3(nxy.x, nxy.y, nzt.x) * w; anyNrm = true;\n"
            << "                }\n"
            << "            }\n"
            << "        }\n"
            << "        pos += deltaPos;\n"
            << "        if (anyNrm) { float3 nn = nrm + deltaNrm; float nl = dot(nn, nn); if (nl > 1e-12) nrm = nn * rsqrt(nl); }\n"
            << "    }\n"
            << "    uint paletteOffset = u_MeshSurfaceMeta.z; uint jointCount = u_MeshSurfaceMeta.w;\n"
            << "    uint4 jIdx = uint4(sv.JointIndices01 & 0xFFFFu, sv.JointIndices01 >> 16u, sv.JointIndices23 & 0xFFFFu, sv.JointIndices23 >> 16u);\n"
            << "    float4 jW = VFXUnpackUnorm8x4(sv.JointWeightsUnorm8x4); float wSum = jW.x + jW.y + jW.z + jW.w;\n"
            << "    if ((skinFlags & 2u) == 0u || jointCount == 0u || wSum <= 1e-6) { outPos = pos; outNormal = nrm; return; }\n"
            << "    float4 w = jW / wSum;\n"
            << "    if ((skinFlags & 48u) == 0u) {\n"
            << "        float4 r0 = float4(0.0, 0.0, 0.0, 0.0), r1 = r0, r2 = r0;\n"
            << "        [unroll] for (uint bi = 0u; bi < 4u; ++bi) { if (w[bi] > 0.0) {\n"
            << "            float4 jr0, jr1, jr2; VFXLoadSkinRows(paletteOffset, jointCount, jIdx[bi], jr0, jr1, jr2);\n"
            << "            r0 += jr0 * w[bi]; r1 += jr1 * w[bi]; r2 += jr2 * w[bi];\n"
            << "        } }\n"
            << "        float4 p4 = float4(pos, 1.0); outPos = float3(dot(r0, p4), dot(r1, p4), dot(r2, p4));\n"
            << "        float3 sn = float3(dot(r0.xyz, nrm), dot(r1.xyz, nrm), dot(r2.xyz, nrm));\n"
            << "        float snLenSq = dot(sn, sn); outNormal = (snLenSq > 1e-12) ? (sn * rsqrt(snLenSq)) : nrm; return;\n"
            << "    }\n"
            << "    float4 qRef = float4(0.0, 0.0, 0.0, 1.0); bool hasRef = false;\n"
            << "    float4 qr = float4(0.0, 0.0, 0.0, 0.0); float4 qd = float4(0.0, 0.0, 0.0, 0.0);\n"
            << "    float3 sc = float3(0.0, 0.0, 0.0); float blendAlpha = 0.0;\n"
            << "    [unroll] for (uint di = 0u; di < 4u; ++di) { if (w[di] > 0.0) {\n"
            << "        float4 jqr, jqd, jsc; VFXLoadSkinRows(paletteOffset, jointCount, jIdx[di], jqr, jqd, jsc);\n"
            << "        if (!hasRef) { qRef = jqr; hasRef = true; } else if (dot(qRef, jqr) < 0.0) { jqr = -jqr; jqd = -jqd; }\n"
            << "        qr += jqr * w[di]; qd += jqd * w[di]; sc += jsc.xyz * w[di]; blendAlpha += jsc.w * w[di];\n"
            << "    } }\n"
            << "    float qrLenSq = dot(qr, qr); float invLen = (qrLenSq > 1e-12) ? rsqrt(qrLenSq) : 1.0;\n"
            << "    qr = (qrLenSq > 1e-12) ? (qr * invLen) : float4(0.0, 0.0, 0.0, 1.0);\n"
            << "    qd *= invLen; qd -= qr * dot(qr, qd);\n"
            << "    float3 posDQS = VFXQuatRotate(qr, pos * sc) + VFXDualQuatTranslation(qr, qd);\n"
            << "    float3 nrmDQS = VFXQuatRotate(qr, nrm);\n"
            << "    if ((skinFlags & 32u) == 0u) { outPos = posDQS; float nl = dot(nrmDQS, nrmDQS); outNormal = (nl > 1e-12) ? (nrmDQS * rsqrt(nl)) : nrm; return; }\n"
            << "    float3 posLBS = float3(0.0, 0.0, 0.0); float3 nrmLBS = float3(0.0, 0.0, 0.0);\n"
            << "    [unroll] for (uint hi = 0u; hi < 4u; ++hi) { if (w[hi] > 0.0) {\n"
            << "        float4 jr0, jr1, jr2; VFXLoadSkinRows(paletteOffset, jointCount, jIdx[hi], jr0, jr1, jr2);\n"
            << "        posLBS += (VFXQuatRotate(jr0, pos * jr2.xyz) + VFXDualQuatTranslation(jr0, jr1)) * w[hi];\n"
            << "        nrmLBS += VFXQuatRotate(jr0, nrm) * w[hi];\n"
            << "    } }\n"
            << "    outPos = lerp(posLBS, posDQS, saturate(blendAlpha));\n"
            << "    float3 bn = lerp(nrmLBS, nrmDQS, saturate(blendAlpha)); float bnl = dot(bn, bn);\n"
            << "    outNormal = (bnl > 1e-12) ? (bn * rsqrt(bnl)) : nrm;\n"
            << "}\n\n"
            << "void SampleEmitterShape(uint seed, uint emitterSalt, uint uid, out float3 outOffset, out float3 outDir) {\n"
            << "    uint shapeType = u_FlagsAndBridge.y;\n"
            << "    float3 axis = normalize(u_ShapeDirAndSurface.xyz);\n"
            << "    bool surfaceOnly = u_ShapeDirAndSurface.w > 0.5;\n"
            << "    outOffset = float3(0.0, 0.0, 0.0);\n"
            << "    outDir = axis;\n"
            << "    if (shapeType == 0u) {\n"
            << "        outDir = axis;\n"
            << "    } else if (shapeType == 1u) {\n"
            << "        float3 d = VFXRandUnitVector(seed, emitterSalt, uid, VFX_SALT_SHAPE, 1u);\n"
            << "        float rScale = surfaceOnly ? 1.0 : pow(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 2u), 1.0 / 3.0);\n"
            << "        outOffset = d * (u_ShapeParams.x * rScale);\n"
            << "        outDir = d;\n"
            << "    } else if (shapeType == 2u) {\n"
            << "        float3 d = VFXRandUnitVector(seed, emitterSalt, uid, VFX_SALT_SHAPE, 3u);\n"
            << "        if (dot(d, axis) < 0.0) d = -d;\n"
            << "        float rScale = surfaceOnly ? 1.0 : pow(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 4u), 1.0 / 3.0);\n"
            << "        outOffset = d * (u_ShapeParams.x * rScale);\n"
            << "        outDir = d;\n"
            << "    } else if (shapeType == 3u) {\n"
            << "        float3 u = float3(\n"
            << "            VFXRandRange(-1.0, 1.0, seed, emitterSalt, uid, VFX_SALT_SHAPE, 5u),\n"
            << "            VFXRandRange(-1.0, 1.0, seed, emitterSalt, uid, VFX_SALT_SHAPE, 6u),\n"
            << "            VFXRandRange(-1.0, 1.0, seed, emitterSalt, uid, VFX_SALT_SHAPE, 7u));\n"
            << "        outOffset = u * (u_ShapeParams.xyz * 0.5);\n"
            << "        outDir = axis;\n"
            << "    } else if (shapeType == 4u) {\n"
            << "        float3 t, b;\n"
            << "        BuildBasis(axis, t, b);\n"
            << "        float phi = VFXRandRange(0.0, 6.28318530718, seed, emitterSalt, uid, VFX_SALT_SHAPE, 8u);\n"
            << "        float rad = surfaceOnly ? u_ShapeParams.x : (u_ShapeParams.x * sqrt(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 9u)));\n"
            << "        float cosTheta = lerp(cos(clamp(u_ShapeParams.z, 0.0, 1.56)), 1.0, VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 10u));\n"
            << "        float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));\n"
            << "        outOffset = (cos(phi) * t + sin(phi) * b) * rad;\n"
            << "        outDir = normalize(axis * cosTheta + (cos(phi) * t + sin(phi) * b) * sinTheta);\n"
            << "    } else if (shapeType == 5u) {\n"
            << "        float st = VFXRandRange(-0.5, 0.5, seed, emitterSalt, uid, VFX_SALT_SHAPE, 11u);\n"
            << "        outOffset = axis * (st * u_ShapeParams.w);\n"
            << "        outDir = VFXRandUnitVector(seed, emitterSalt, uid, VFX_SALT_SHAPE, 12u);\n"
            << "    } else if (shapeType == 6u) {\n"
            << "        float3 t, b;\n"
            << "        BuildBasis(axis, t, b);\n"
            << "        float phi = VFXRandRange(0.0, 6.28318530718, seed, emitterSalt, uid, VFX_SALT_SHAPE, 13u);\n"
            << "        float rad = surfaceOnly ? u_ShapeParams.x : (u_ShapeParams.x * sqrt(VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 14u)));\n"
            << "        outOffset = (cos(phi) * t + sin(phi) * b) * rad;\n"
            << "        outDir = axis;\n"
            << "    } else if (shapeType == 7u) {\n"
            << "        uint triCount = u_MeshSurfaceMeta.x; uint msFlags = u_MeshSurfaceMeta.y;\n"
            << "        if (triCount > 0u && ((msFlags & 3u) != 0u)) {\n"
            << "            float uTri  = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 15u);\n"
            << "            float uCoin = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 16u);\n"
            << "            float b1    = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 17u);\n"
            << "            float b2    = VFXRandFloat01(seed, emitterSalt, uid, VFX_SALT_SHAPE, 18u);\n"
            << "            uint bucket = min(triCount - 1u, uint(clamp(uTri, 0.0, 0.9999999) * float(triCount)));\n"
            << "            VFXGpuMeshAliasEntry bEntry = g_MeshSurfaceAlias[bucket];\n"
            << "            uint chosenIdx = (uCoin < bEntry.ProbThreshold) ? bucket : bEntry.AliasIndex;\n"
            << "            VFXGpuMeshAliasEntry chosen = g_MeshSurfaceAlias[min(chosenIdx, triCount - 1u)];\n"
            << "            float3 p0 = float3(0.0, 0.0, 0.0), p1 = p0, p2 = p0;\n"
            << "            float3 n0 = float3(0.0, 1.0, 0.0), n1 = n0, n2 = n0;\n"
            << "            if ((msFlags & 2u) != 0u) {\n"
            << "                VFXEvalSkinnedSurfaceVertex(chosen.I0, p0, n0);\n"
            << "                VFXEvalSkinnedSurfaceVertex(chosen.I1, p1, n1);\n"
            << "                VFXEvalSkinnedSurfaceVertex(chosen.I2, p2, n2);\n"
            << "            } else {\n"
            << "                VFXGpuMeshSurfaceVertex v0 = g_MeshSurfaceVertices[chosen.I0];\n"
            << "                VFXGpuMeshSurfaceVertex v1 = g_MeshSurfaceVertices[chosen.I1];\n"
            << "                VFXGpuMeshSurfaceVertex v2 = g_MeshSurfaceVertices[chosen.I2];\n"
            << "                p0 = v0.Position; n0 = v0.Normal; p1 = v1.Position; n1 = v1.Normal; p2 = v2.Position; n2 = v2.Normal;\n"
            << "            }\n"
            << "            float sqrtU1 = sqrt(clamp(b1, 0.0, 1.0)); float bu = 1.0 - sqrtU1; float bv = clamp(b2, 0.0, 1.0) * sqrtU1; float bw = 1.0 - bu - bv;\n"
            << "            outOffset = (bu * p0 + bv * p1 + bw * p2) * u_MeshSurfaceScaleAndHybrid.xyz;\n"
            << "            if ((chosen.Flags & 1u) != 0u) {\n"
            << "                float3 interpN = bu * n0 + bv * n1 + bw * n2; float nLenSq = dot(interpN, interpN);\n"
            << "                if (nLenSq > 1e-8) { outDir = interpN * rsqrt(nLenSq); return; }\n"
            << "            }\n"
            << "            float3 fn = cross(p1 - p0, p2 - p0); float fnLenSq = dot(fn, fn);\n"
            << "            outDir = (fnLenSq > 1e-8) ? (fn * rsqrt(fnLenSq)) : axis;\n"
            << "        }\n"
            << "    }\n"
            << "}\n\n";

        out << "void VFXGraphApplyInit(inout VFXGpuParticleState s, uint seed, uint emitterSalt, uint uid) {\n";
        EmitStageFunctionBody(out, ir.InitStage, false);
        if (ir.InitStage.RegPositionOffset >= 0) {
            out << "    s.Position += r" << ir.InitStage.RegPositionOffset << ";\n";
        }
        if (ir.InitStage.RegVelocityOffset >= 0) {
            out << "    s.Velocity += r" << ir.InitStage.RegVelocityOffset << ";\n";
        }
        if (ir.InitStage.RegSizeOverride >= 0) {
            out << "    s.StartSize = max(0.0, r" << ir.InitStage.RegSizeOverride << ");\n";
            out << "    s.EndSize = s.StartSize;\n";
        }
        if (ir.InitStage.RegColorOverride >= 0) {
            out << "    s.StartColor = r" << ir.InitStage.RegColorOverride << ";\n";
        }
        out << "}\n\n";

        out << "void VFXGraphApplyUpdate(inout VFXGpuParticleState s, float dt, float simTime, uint seed, uint emitterSalt, inout bool killParticle, inout float outSizeScale, inout float4 outColorMul) {\n"
            << "    uint uid = s.SeedUID;\n";
        EmitStageFunctionBody(out, ir.UpdateStage, true);
        if (ir.UpdateStage.RegAccelOffset >= 0) {
            out << "    s.Velocity += r" << ir.UpdateStage.RegAccelOffset << " * dt;\n";
        }
        if (ir.UpdateStage.RegSizeScale >= 0) {
            out << "    outSizeScale = r" << ir.UpdateStage.RegSizeScale << ";\n";
        }
        if (ir.UpdateStage.RegColorMultiply >= 0) {
            out << "    outColorMul = r" << ir.UpdateStage.RegColorMultiply << ";\n";
        }
        if (ir.UpdateStage.RegKillCondition >= 0) {
            out << "    if (r" << ir.UpdateStage.RegKillCondition << ") killParticle = true;\n";
        }
        if (ir.UpdateStage.RegCustomData >= 0) {
            out << "    s.CustomData = r" << ir.UpdateStage.RegCustomData << ";\n";
        }
        out << "}\n\n";

        out << "#if defined(KITE_VFX_NO_WAVE_INTRINSICS)\n"
            << "groupshared uint s_UpdateDiedFlags[64];\n"
            << "groupshared uint s_UpdateSurvFlags[64];\n"
            << "groupshared uint s_UpdateDiedBase;\n"
            << "groupshared uint s_UpdateSurvBase;\n"
            << "groupshared uint s_SpawnActiveFlags[64];\n"
            << "groupshared uint s_SpawnAliveBase;\n"
            << "#endif\n\n"
            << "[numthreads(64, 1, 1)]\n"
            << "void UpdateAndCompactCS(uint3 tid : SV_DispatchThreadID, uint gtid : SV_GroupIndex) {\n"
            << "    uint idx = tid.x;\n"
            << "    uint prevAlive = g_Counters[2];\n"
            << "    bool inBounds = (idx < prevAlive);\n"
            << "    uint slot = inBounds ? g_AliveA[idx] : 0xFFFFFFFFu;\n"
            << "    bool valid = inBounds && (slot < u_CountsAndSeed.x);\n"
            << "    bool died = false;\n"
            << "    bool survived = false;\n"
            << "    bool collidedEvent = false;\n"
            << "    float3 colEventPosWS = float3(0.0, 0.0, 0.0);\n"
            << "    float3 colEventVelWS = float3(0.0, 0.0, 0.0);\n"
            << "    bool isLocalSim = (u_FlagsAndBridge.x != 0u);\n"
            << "    VFXGpuParticleState s = (VFXGpuParticleState)0;\n"
            << "    float graphSizeScale = 1.0;\n"
            << "    float4 graphColorMul = float4(1.0, 1.0, 1.0, 1.0);\n"
            << "    if (valid) {\n"
            << "        s = g_StateBuffer[slot];\n"
            << "        if ((s.AliveFlags & 1u) != 0u) {\n"
            << "            float dt = max(u_TimeAndDrag.x, 0.0);\n"
            << "            s.Age += dt;\n"
            << "            if (s.Age >= s.Lifetime) {\n"
            << "                died = true;\n"
            << "            } else {\n"
            << "                bool graphKill = false;\n"
            << "                VFXGraphApplyUpdate(s, dt, u_TimeAndDrag.y, u_CountsAndSeed.z, u_CountsAndSeed.w, graphKill, graphSizeScale, graphColorMul);\n"
            << "                if (graphKill) {\n"
            << "                    died = true;\n"
            << "                } else {\n"
            << "                    float normAge = clamp(s.Age / max(s.Lifetime, 1e-4), 0.0, 1.0);\n"
            << "                    if (!isLocalSim) s.Position += u_LwcOriginShiftAndBuoyancy.xyz;\n"
            << "                    float3 accel = float3(u_ConstantAccelAndGravity.x, u_ConstantAccelAndGravity.y + u_ConstantAccelAndGravity.w + u_LwcOriginShiftAndBuoyancy.w, u_ConstantAccelAndGravity.z);\n"
            << "                    if (dot(u_EmitterWindAndInfluence.xyz, u_EmitterWindAndInfluence.xyz) > 1e-10) {\n"
            << "                        accel += (u_EmitterWindAndInfluence.xyz - s.Velocity) * u_EmitterWindAndInfluence.w;\n"
            << "                    }\n"
            << "                    if ((u_FlagsAndBridge.w & 16u) != 0u) {\n"
            << "                        float windInf = float(u_FlagsAndBridge.w >> 16u) / 4095.0;\n"
            << "                        float3 pWorld = isLocalSim ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position;\n"
            << "                        float3 windWS = KiteSampleEngineWind(pWorld, g_WindSimTime);\n"
            << "                        float3 windSim = windWS;\n"
            << "                        if (isLocalSim) {\n"
            << "                            float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);\n"
            << "                            float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);\n"
            << "                            float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);\n"
            << "                            windSim = float3(dot(windWS, c0) / max(dot(c0, c0), 1e-6), dot(windWS, c1) / max(dot(c1, c1), 1e-6), dot(windWS, c2) / max(dot(c2, c2), 1e-6));\n"
            << "                        }\n"
            << "                        accel += (windSim - s.Velocity) * windInf;\n"
            << "                    }\n"
            << "                    uint ffCount = min(u_CurveLutMeta.w, 32u);\n"
            << "                    [loop]\n"
            << "                    for (uint fi = 0u; fi < ffCount; ++fi) {\n"
            << "                        accel += KiteEvalForceField(g_ForceFields[u_CurveLutMeta.z + fi], s.Position, s.Velocity, u_TimeAndDrag.y);\n"
            << "                    }\n"
            << "                    if (u_CurlNoiseScrollAndOctaves.w > 0.5 && u_CurlNoiseParams0.y != 0.0) {\n"
            << "                        uint oct = max(1u, uint(u_CurlNoiseScrollAndOctaves.w + 0.5));\n"
            << "                        accel += VFXEvaluateCurlNoiseAnimated(s.Position, u_TimeAndDrag.y, u_CurlNoiseParams0.x, u_CurlNoiseParams0.y, u_CurlNoiseScrollAndOctaves.xyz, oct, u_CurlNoiseParams0.z, u_CurlNoiseParams0.w);\n"
            << "                    }\n"
            << "                    if (u_CurveLutRows1.y != 0xFFFFFFFFu) {\n"
            << "                        float3 forceVec = VFXSampleLutRow(u_CurveLutRows1.y, normAge).xyz;\n"
            << "                        bool forceLocal = (u_FlagsAndBridge.w & 128u) != 0u;\n"
            << "                        accel += VFXTransformVecSpace(forceVec, forceLocal, isLocalSim);\n"
            << "                    }\n"
            << "                    float dragFactor = max(0.0, 1.0 - u_TimeAndDrag.z * dt);\n"
            << "                    s.Velocity *= dragFactor;\n"
            << "                    s.Velocity += accel * dt;\n"
            << "                    if ((u_VectorFieldMeta.x & 1u) != 0u) {\n"
            << "                        float3 vfForce = VFXSampleVectorField(s.Position, isLocalSim);\n"
            << "                        float vfTight = clamp(u_VectorFieldBoundsMaxAndTightness.w, 0.0, 1.0);\n"
            << "                        s.Velocity += vfForce * (1.0 - vfTight) * dt;\n"
            << "                        s.Velocity = lerp(s.Velocity, vfForce, vfTight);\n"
            << "                    }\n"
            << "                    float3 currentVel = s.Velocity;\n"
            << "                    if ((u_FlagsAndBridge.w & 512u) != 0u && u_CurveLutRows0.w != 0xFFFFFFFFu) {\n"
            << "                        float fracSpeed = VFXRandFloat01(u_CountsAndSeed.z, u_CountsAndSeed.w, s.SeedUID, VFX_SALT_SPEED_CURVE_FRAC, 0u);\n"
            << "                        float2 spPair = VFXSampleLutRow(u_CurveLutRows0.w, normAge).xy;\n"
            << "                        currentVel *= lerp(spPair.x, spPair.y, fracSpeed);\n"
            << "                    }\n"
            << "                    if (u_CurveLutRows1.x != 0xFFFFFFFFu) {\n"
            << "                        float3 velVec = VFXSampleLutRow(u_CurveLutRows1.x, normAge).xyz;\n"
            << "                        bool velLocal = (u_FlagsAndBridge.w & 64u) != 0u;\n"
            << "                        currentVel += VFXTransformVecSpace(velVec, velLocal, isLocalSim);\n"
            << "                    }\n"
            << "                    if (u_OrbitalCenterAndFlags.w > 0.5) {\n"
            << "                        float3 centerSim = isLocalSim ? u_OrbitalCenterAndFlags.xyz : mul(u_LocalToWorld, float4(u_OrbitalCenterAndFlags.xyz, 1.0)).xyz;\n"
            << "                        float3 radialVec = s.Position - centerSim;\n"
            << "                        float3 omegaSim = VFXTransformVecSpace(u_OrbitalVelAndRadial.xyz, true, isLocalSim);\n"
            << "                        currentVel += cross(omegaSim, radialVec);\n"
            << "                        float rLen = length(radialVec);\n"
            << "                        if (rLen > 1e-5 && u_OrbitalVelAndRadial.w != 0.0) currentVel += (radialVec / rLen) * u_OrbitalVelAndRadial.w;\n"
            << "                    }\n"
            << "                    s.Position += currentVel * dt;\n"
            << "                    s.Rotation += s.AngularVelocity * dt;\n"
            << "                    bool killCol = false;\n"
            << "                    if ((u_CollisionAndEventMeta.z & 1u) != 0u) {\n"
            << "                        uint colFlags = u_CollisionAndEventMeta.z;\n"
            << "                        float rest = u_CollisionParams0.x;\n"
            << "                        float fric = u_CollisionParams0.y;\n"
            << "                        float minBounce = u_CollisionParams0.z;\n"
            << "                        float rawRadius = max(u_CollisionParams0.w, 0.0);\n"
            << "                        float maxScale = isLocalSim ? VFXGetLocalToWorldMaxScale() : 1.0;\n"
            << "                        float radiusWS = isLocalSim ? (rawRadius * maxScale) : rawRadius;\n"
            << "                        float3 colPosWS = isLocalSim ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position;\n"
            << "                        float3 colVelWS = isLocalSim ? mul((float3x3)u_LocalToWorld, s.Velocity) : s.Velocity;\n"
            << "                        bool collided = false;\n"
            << "                        float3 hitN = float3(0.0, 1.0, 0.0);\n"
            << "                        if ((colFlags & 2u) != 0u) {\n"
            << "                            if (VFXResolveFloorCollision(u_CollisionParams1.x, radiusWS, rest, fric, minBounce, colPosWS, colVelWS, hitN)) {\n"
            << "                                collided = true;\n"
            << "                                if ((colFlags & (16u | 32u)) != 0u) killCol = true;\n"
            << "                            }\n"
            << "                        }\n"
            << "                        uint colCnt = min(u_CollisionAndEventMeta.y, 32u);\n"
            << "                        if (!killCol && colCnt > 0u) {\n"
            << "                            bool evalLocal = (colFlags & 8u) != 0u;\n"
            << "                            float3 evalPos = evalLocal ? VFXWorldToLocalPos(colPosWS) : colPosWS;\n"
            << "                            float3 evalVel = evalLocal ? VFXWorldToLocalDir(colVelWS) : colVelWS;\n"
            << "                            float evalRad = evalLocal ? rawRadius : radiusWS;\n"
            << "                            bool primHit = false;\n"
            << "                            [loop]\n"
            << "                            for (uint ci = 0u; ci < colCnt; ++ci) {\n"
            << "                                VFXGpuCollider col = g_Colliders[u_CollisionAndEventMeta.x + ci];\n"
            << "                                float3 cN = float3(0.0, 1.0, 0.0);\n"
            << "                                if (VFXResolveAnalyticCollider(col, evalPos, evalVel, evalRad, rest, fric, minBounce, cN)) {\n"
            << "                                    primHit = true;\n"
            << "                                    hitN = cN;\n"
            << "                                    if ((col.Flags & 1u) != 0u || (colFlags & 16u) != 0u) { killCol = true; break; }\n"
            << "                                }\n"
            << "                            }\n"
            << "                            if (primHit) {\n"
            << "                                collided = true;\n"
            << "                                if (evalLocal) { colPosWS = mul(u_LocalToWorld, float4(evalPos, 1.0)).xyz; colVelWS = mul((float3x3)u_LocalToWorld, evalVel); }\n"
            << "                                else { colPosWS = evalPos; colVelWS = evalVel; }\n"
            << "                            }\n"
            << "                        }\n"
            << "                        if (!killCol && (colFlags & 4u) != 0u && u_DepthCamPosAndFlags.w > 0.5) {\n"
            << "                            float3 depthN = float3(0.0, 1.0, 0.0);\n"
            << "                            if (VFXResolveDepthCollision(g_PrevSceneDepth, g_VFXPointSampler, u_DepthPrevViewProj, u_DepthPrevInvViewProj, u_DepthPrevProj, u_DepthDimsAndFlags, u_DepthCamPosAndFlags, radiusWS, u_CollisionParams1.y, rest, fric, minBounce, colPosWS, colVelWS, depthN)) {\n"
            << "                                collided = true;\n"
            << "                                hitN = depthN;\n"
            << "                                if ((colFlags & 16u) != 0u) killCol = true;\n"
            << "                            }\n"
            << "                        }\n"
            << "                        if (collided) {\n"
            << "                            collidedEvent = true; colEventPosWS = colPosWS; colEventVelWS = colVelWS;\n"
            << "                            if (isLocalSim) { s.Position = VFXWorldToLocalPos(colPosWS); s.Velocity = VFXWorldToLocalDir(colVelWS); }\n"
            << "                            else { s.Position = colPosWS; s.Velocity = colVelWS; }\n"
            << "                        }\n"
            << "                    }\n"
            << "                    if (killCol) { died = true; survived = false; }\n"
            << "                    else { survived = true; }\n"
            << "                }\n"
            << "            }\n"
            << "        }\n"
            << "    }\n"
            << "    if (collidedEvent) {\n"
            << "        uint chCol = (u_CollisionAndEventMeta.w >> 8u) & 0xFFu;\n"
            << "        uint colProb = (u_EventSubEmitterMeta.y >> 16u) & 0xFFu;\n"
            << "        VFXEmitGpuEventCurr(chCol, colProb, 1u, colEventPosWS, colEventVelWS, s.SeedUID, s.StartColor);\n"
            << "    }\n"
            << "    if (died) {\n"
            << "        uint chDeath = u_CollisionAndEventMeta.w & 0xFFu;\n"
            << "        if (chDeath < u_EventRingConfig.x) {\n"
            << "            uint deathProb = (u_EventSubEmitterMeta.y >> 8u) & 0xFFu;\n"
            << "            float3 dPosWS = collidedEvent ? colEventPosWS : (isLocalSim ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position);\n"
            << "            float3 dVelWS = collidedEvent ? colEventVelWS : (isLocalSim ? mul((float3x3)u_LocalToWorld, s.Velocity) : s.Velocity);\n"
            << "            VFXEmitGpuEventCurr(chDeath, deathProb, 0u, dPosWS, dVelWS, s.SeedUID, s.StartColor);\n"
            << "        }\n"
            << "        s.AliveFlags = 0u;\n"
            << "        g_StateBuffer[slot] = s;\n"
            << "    } else if (survived) {\n"
            << "        g_StateBuffer[slot] = s;\n"
            << "        g_RenderParticles[slot] = PackRenderParticleWithMod(s, graphSizeScale, graphColorMul);\n"
            << "    }\n"
            << "#if defined(KITE_VFX_NO_WAVE_INTRINSICS)\n"
            << "    s_UpdateDiedFlags[gtid] = died ? 1u : 0u;\n"
            << "    s_UpdateSurvFlags[gtid] = survived ? 1u : 0u;\n"
            << "    GroupMemoryBarrierWithGroupSync();\n"
            << "    uint diedRank = 0u;\n"
            << "    uint survRank = 0u;\n"
            << "    for (uint j = 0u; j < gtid; ++j) {\n"
            << "        diedRank += s_UpdateDiedFlags[j];\n"
            << "        survRank += s_UpdateSurvFlags[j];\n"
            << "    }\n"
            << "    if (gtid == 63u) {\n"
            << "        uint totalDied = diedRank + s_UpdateDiedFlags[63];\n"
            << "        uint totalSurv = survRank + s_UpdateSurvFlags[63];\n"
            << "        uint dBase = 0u;\n"
            << "        uint aBase = 0u;\n"
            << "        if (totalDied > 0u) InterlockedAdd(g_FreeCount[0], totalDied, dBase);\n"
            << "        if (totalSurv > 0u) InterlockedAdd(g_Counters[1], totalSurv, aBase);\n"
            << "        s_UpdateDiedBase = dBase;\n"
            << "        s_UpdateSurvBase = aBase;\n"
            << "    }\n"
            << "    GroupMemoryBarrierWithGroupSync();\n"
            << "    uint pushIdx = s_UpdateDiedBase + diedRank;\n"
            << "    uint outIdx = s_UpdateSurvBase + survRank;\n"
            << "#else\n"
            << "    uint waveDiedCount = WaveActiveCountBits(died);\n"
            << "    uint diedRank = WavePrefixCountBits(died);\n"
            << "    uint waveDiedBase = 0u;\n"
            << "    if (WaveIsFirstLane() && waveDiedCount > 0u) InterlockedAdd(g_FreeCount[0], waveDiedCount, waveDiedBase);\n"
            << "    waveDiedBase = WaveReadLaneFirst(waveDiedBase);\n"
            << "    uint pushIdx = waveDiedBase + diedRank;\n"
            << "    uint waveSurvCount = WaveActiveCountBits(survived);\n"
            << "    uint survRank = WavePrefixCountBits(survived);\n"
            << "    uint waveSurvBase = 0u;\n"
            << "    if (WaveIsFirstLane() && waveSurvCount > 0u) InterlockedAdd(g_Counters[1], waveSurvCount, waveSurvBase);\n"
            << "    waveSurvBase = WaveReadLaneFirst(waveSurvBase);\n"
            << "    uint outIdx = waveSurvBase + survRank;\n"
            << "#endif\n"
            << "    if (died && pushIdx < u_CountsAndSeed.x) g_FreeStack[pushIdx] = slot;\n"
            << "    if (survived && outIdx < u_CountsAndSeed.x) g_AliveB[outIdx] = slot;\n"
            << "}\n\n"
            << "[numthreads(64, 1, 1)]\n"
            << "void SpawnCS(uint3 tid : SV_DispatchThreadID, uint gtid : SV_GroupIndex) {\n"
            << "    uint spawnIdx = tid.x;\n"
            << "    uint actualSpawns = g_Counters[3];\n"
            << "    uint popIdx = g_Counters[2] + spawnIdx;\n"
            << "    bool inRange = (spawnIdx < actualSpawns) && (popIdx < u_CountsAndSeed.x);\n"
            << "    uint slot = inRange ? g_FreeStack[popIdx] : 0xFFFFFFFFu;\n"
            << "    bool activeSpawn = inRange && (slot < u_CountsAndSeed.x);\n"
            << "    if (activeSpawn) {\n"
            << "        uint uid = g_FreeCount[1] + spawnIdx;\n"
            << "        uint seed = u_CountsAndSeed.z;\n"
            << "        uint salt = u_CountsAndSeed.w;\n"
            << "        bool simLocal = (u_FlagsAndBridge.x != 0u);\n"
            << "        uint bridgeCount = u_FlagsAndBridge.z;\n"
            << "        uint evCap = max(1u, u_EventRingConfig.y);\n"
            << "        uint listenCh = (u_CollisionAndEventMeta.w >> 24u) & 0xFFu;\n"
            << "        uint currEvCnt = 0u; uint prevEvCnt = 0u; uint emitPerEvent = max(1u, u_EventSubEmitterMeta.x); uint evSpawns = 0u;\n"
            << "        if (listenCh < u_EventRingConfig.x) {\n"
            << "            currEvCnt = min(g_EventCounters[listenCh], evCap);\n"
            << "            prevEvCnt = min(g_EventCounters[64u + listenCh], evCap);\n"
            << "            evSpawns = min((currEvCnt + prevEvCnt) * emitPerEvent, u_CountsAndSeed.x);\n"
            << "        }\n"
            << "        float3 localOffset = float3(0.0, 0.0, 0.0);\n"
            << "        float3 localDir = float3(0.0, 1.0, 0.0);\n"
            << "        SampleEmitterShape(seed, salt, uid, localOffset, localDir);\n"
            << "        float speed = VFXRandRange(u_Ranges0.z, u_Ranges0.w, seed, salt, uid, VFX_SALT_INITIAL_SPEED, 0u);\n"
            << "        float life = max(0.01, VFXRandRange(u_Ranges0.x, u_Ranges0.y, seed, salt, uid, VFX_SALT_LIFETIME, 0u));\n"
            << "        float startSize = VFXRandRange(u_Ranges1.x, u_Ranges1.y, seed, salt, uid, VFX_SALT_START_SIZE, 0u);\n"
            << "        float endSize = VFXRandRange(u_Ranges1.z, u_Ranges1.w, seed, salt, uid, VFX_SALT_END_SIZE, 0u);\n"
            << "        float startRot = VFXRandRange(u_RotRanges.x, u_RotRanges.y, seed, salt, uid, VFX_SALT_START_ROTATION, 0u);\n"
            << "        float angVel = VFXRandRange(u_RotRanges.z, u_RotRanges.w, seed, salt, uid, VFX_SALT_ANGULAR_VELOCITY, 0u);\n"
            << "        VFXGpuParticleState s;\n"
            << "        s.Age = 0.0;\n"
            << "        s.Lifetime = life;\n"
            << "        s.StartSize = startSize;\n"
            << "        s.EndSize = endSize;\n"
            << "        s.Rotation = startRot;\n"
            << "        s.AngularVelocity = angVel;\n"
            << "        s.StartColor = u_StartColor;\n"
            << "        s.CustomData = float4(0.0, 0.0, 0.0, 0.0);\n"
            << "        s.SeedUID = uid;\n"
            << "        s.AliveFlags = 1u;\n"
            << "        s.Pad0 = 0u;\n"
            << "        s.Pad1 = 0u;\n"
            << "        if (spawnIdx < bridgeCount) {\n"
            << "            VFXGpuBridgeSpawn b = g_BridgeSpawns[u_BridgeSliceAndReserved.x + spawnIdx];\n"
            << "            uint bridgeUid = uid ^ b.SeedSalt;\n"
            << "            SampleEmitterShape(seed, salt ^ 0x9E37u, bridgeUid, localOffset, localDir);\n"
            << "            float bSpeed = VFXRandRange(u_Ranges0.z, u_Ranges0.w, seed, salt ^ 0x9E37u, bridgeUid, VFX_SALT_INITIAL_SPEED, 0u);\n"
            << "            s.Position = b.Position + localOffset;\n"
            << "            s.Velocity = b.Velocity + localDir * bSpeed;\n"
            << "            s.StartColor = b.Color * u_StartColor;\n"
            << "            s.StartSize *= max(b.Scale, 0.01);\n"
            << "            s.EndSize *= max(b.Scale, 0.01);\n"
            << "        } else if (spawnIdx < bridgeCount + evSpawns) {\n"
            << "            uint evLocal = spawnIdx - bridgeCount; uint eIdx = evLocal / emitPerEvent; uint subCopy = evLocal % emitPerEvent;\n"
            << "            VFXGpuEventRecord ev;\n"
            << "            if (eIdx < currEvCnt) { ev = g_CurrEventRing[listenCh * evCap + eIdx]; }\n"
            << "            else { ev = g_PrevEventRing[listenCh * evCap + (eIdx - currEvCnt)]; }\n"
            << "            uint evUid = uid ^ ev.SeedSalt ^ (subCopy * 0x9E3779B9u);\n"
            << "            SampleEmitterShape(seed, salt ^ 0x9E37u, evUid, localOffset, localDir);\n"
            << "            float eSpeed = VFXRandRange(u_Ranges0.z, u_Ranges0.w, seed, salt ^ 0x9E37u, evUid, VFX_SALT_INITIAL_SPEED, 0u);\n"
            << "            uint evFlags = u_EventSubEmitterMeta.y; bool inheritVel = (evFlags & 1u) != 0u; bool inheritCol = (evFlags & 2u) != 0u; bool inheritPos = (evFlags & 4u) != 0u;\n"
            << "            if (simLocal) {\n"
            << "                s.Position = inheritPos ? (VFXWorldToLocalPos(ev.Position) + localOffset) : localOffset;\n"
            << "                s.Velocity = localDir * eSpeed; if (inheritVel) s.Velocity += VFXWorldToLocalDir(ev.Velocity * u_CollisionParams1.z);\n"
            << "            } else {\n"
            << "                s.Position = inheritPos ? (ev.Position + localOffset) : mul(u_LocalToWorld, float4(localOffset, 1.0)).xyz;\n"
            << "                float3 shapeDirWS = inheritPos ? localDir : mul((float3x3)u_LocalToWorld, localDir);\n"
            << "                s.Velocity = shapeDirWS * eSpeed; if (inheritVel) s.Velocity += ev.Velocity * u_CollisionParams1.z;\n"
            << "            }\n"
            << "            if (inheritCol) s.StartColor = ev.Color * u_StartColor;\n"
            << "            s.StartSize *= max(ev.Scale, 0.01); s.EndSize *= max(ev.Scale, 0.01);\n"
            << "        } else {\n"
            << "            uint nonBridgeBase = min(actualSpawns, bridgeCount + evSpawns);\n"
            << "            uint nonBridgeTotal = actualSpawns - nonBridgeBase;\n"
            << "            uint nonBridgeIdx = spawnIdx - nonBridgeBase;\n"
            << "            uint distCount = min(uint(max(0.0, u_PrevEmitterPosAndDistance.w + 0.5)), nonBridgeTotal);\n"
            << "            uint rateCount = nonBridgeTotal - distCount;\n"
            << "            if (simLocal) {\n"
            << "                s.Position = localOffset;\n"
            << "                s.Velocity = localDir * speed;\n"
            << "                if (u_EmitterWorldVelocityAndFlags.w != 0.0) {\n"
            << "                    float3 c0 = float3(u_LocalToWorld[0][0], u_LocalToWorld[1][0], u_LocalToWorld[2][0]);\n"
            << "                    float3 c1 = float3(u_LocalToWorld[0][1], u_LocalToWorld[1][1], u_LocalToWorld[2][1]);\n"
            << "                    float3 c2 = float3(u_LocalToWorld[0][2], u_LocalToWorld[1][2], u_LocalToWorld[2][2]);\n"
            << "                    float3 inhWS = u_EmitterWorldVelocityAndFlags.xyz * u_EmitterWorldVelocityAndFlags.w;\n"
            << "                    s.Velocity += float3(dot(inhWS, c0) / max(dot(c0, c0), 1e-6), dot(inhWS, c1) / max(dot(c1, c1), 1e-6), dot(inhWS, c2) / max(dot(c2, c2), 1e-6));\n"
            << "                }\n"
            << "            } else {\n"
            << "                s.Position = mul(u_LocalToWorld, float4(localOffset, 1.0)).xyz;\n"
            << "                if (distCount > 0u && nonBridgeIdx >= rateCount) {\n"
            << "                    uint dk = nonBridgeIdx - rateCount;\n"
            << "                    float alpha = (float(dk) + 0.5) / float(distCount);\n"
            << "                    float3 currOrigin = mul(u_LocalToWorld, float4(0.0, 0.0, 0.0, 1.0)).xyz;\n"
            << "                    float3 subOrigin = lerp(u_PrevEmitterPosAndDistance.xyz, currOrigin, alpha);\n"
            << "                    s.Position += (subOrigin - currOrigin);\n"
            << "                }\n"
            << "                s.Velocity = mul((float3x3)u_LocalToWorld, localDir * speed);\n"
            << "                if (u_EmitterWorldVelocityAndFlags.w != 0.0) s.Velocity += u_EmitterWorldVelocityAndFlags.xyz * u_EmitterWorldVelocityAndFlags.w;\n"
            << "            }\n"
            << "        }\n"
            << "        VFXGraphApplyInit(s, seed, salt, uid);\n"
            << "        uint chBirth = (u_CollisionAndEventMeta.w >> 16u) & 0xFFu;\n"
            << "        if (chBirth < u_EventRingConfig.x) {\n"
            << "            uint birthProb = (u_EventSubEmitterMeta.y >> 24u) & 0xFFu;\n"
            << "            float3 bPosWS = simLocal ? mul(u_LocalToWorld, float4(s.Position, 1.0)).xyz : s.Position;\n"
            << "            float3 bVelWS = simLocal ? mul((float3x3)u_LocalToWorld, s.Velocity) : s.Velocity;\n"
            << "            VFXEmitGpuEventNext(chBirth, birthProb, 2u, bPosWS, bVelWS, s.SeedUID, s.StartColor);\n"
            << "        }\n"
            << "        g_StateBuffer[slot] = s;\n"
            << "        g_RenderParticles[slot] = PackRenderParticleWithMod(s, 1.0, float4(1.0, 1.0, 1.0, 1.0));\n"
            << "    }\n"
            << "#if defined(KITE_VFX_NO_WAVE_INTRINSICS)\n"
            << "    s_SpawnActiveFlags[gtid] = activeSpawn ? 1u : 0u;\n"
            << "    GroupMemoryBarrierWithGroupSync();\n"
            << "    uint spawnRank = 0u;\n"
            << "    for (uint j = 0u; j < gtid; ++j) spawnRank += s_SpawnActiveFlags[j];\n"
            << "    if (gtid == 63u) {\n"
            << "        uint totalSpawn = spawnRank + s_SpawnActiveFlags[63];\n"
            << "        uint base = 0u;\n"
            << "        if (totalSpawn > 0u) InterlockedAdd(g_Counters[1], totalSpawn, base);\n"
            << "        s_SpawnAliveBase = base;\n"
            << "    }\n"
            << "    GroupMemoryBarrierWithGroupSync();\n"
            << "    uint outIdx = s_SpawnAliveBase + spawnRank;\n"
            << "#else\n"
            << "    uint waveSpawnCount = WaveActiveCountBits(activeSpawn);\n"
            << "    uint spawnRank = WavePrefixCountBits(activeSpawn);\n"
            << "    uint waveSpawnBase = 0u;\n"
            << "    if (WaveIsFirstLane() && waveSpawnCount > 0u) InterlockedAdd(g_Counters[1], waveSpawnCount, waveSpawnBase);\n"
            << "    waveSpawnBase = WaveReadLaneFirst(waveSpawnBase);\n"
            << "    uint outIdx = waveSpawnBase + spawnRank;\n"
            << "#endif\n"
            << "    if (activeSpawn && outIdx < u_CountsAndSeed.x) g_AliveB[outIdx] = slot;\n"
            << "}\n";

        res.HlslSource = out.str();
        res.Success = true;
        return res;
    }

    std::vector<VFXShaderPrewarmDescriptor> VFXHlslGenerator::ExportPrewarmDescriptors(
        const ParticleEffectDefinition& effect,
        std::vector<VFXGraphDiagnostic>* outDiagnostics) {
        std::vector<VFXShaderPrewarmDescriptor> out;
        const uint64_t semHash = effect.ComputeSemanticHash();
        for (const auto& emitter : effect.Emitters) {
            if (!emitter.Enabled) continue;
            VFXCompiledEmitterIR ir;
            std::vector<VFXGraphDiagnostic> diags;
            const bool ok = VFXEffectCompiler::CompileEmitter(effect, emitter, semHash, ir, diags);
            if (outDiagnostics && !diags.empty()) {
                outDiagnostics->insert(outDiagnostics->end(), diags.begin(), diags.end());
            }
            if (!ok) continue;

            VFXShaderPrewarmDescriptor desc;
            desc.PrewarmKey = ir.PrewarmKey;
            desc.StructuralHash = ir.StructuralHash;
            desc.EmitterId = emitter.Id;
            desc.RequiresCustomShader = ir.UsesCustomShader;
            desc.EntryPoints = ir.UsesCustomShader
                ? std::vector<std::string>{"SpawnCS", "UpdateAndCompactCS"}
                : std::vector<std::string>{"InitPoolCS", "PrepareTickCS", "UpdateAndCompactCS", "ReserveSpawnCS", "SpawnCS", "FinalizeIndirectCS"};
            if (ir.UsesCustomShader) {
                const auto gen = GenerateComputeShader(ir);
                if (gen.Success) {
                    desc.HlslSource = gen.HlslSource;
                }
            }
            out.push_back(std::move(desc));
        }
        return out;
    }

} // namespace Kite
