#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace {
    using namespace Kite;

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    MaterialGraphPin MakePin(std::string name, MaterialValueType type, std::vector<float> def = {}) {
        MaterialGraphPin pin;
        pin.Name = std::move(name);
        pin.Type = type;
        if (!def.empty()) {
            pin.Default = MaterialValue{type, std::move(def)};
        }
        return pin;
    }

    MaterialGraphNode MakeMasterNode(uint64_t id, bool withWPO = false) {
        MaterialGraphNode n;
        n.ID = id;
        n.Type = "PBRMasterOutput";
        n.Inputs = {
            MakePin("BaseColor", MaterialValueType::Float3, {0.5f, 0.5f, 0.5f}),
            MakePin("Metallic", MaterialValueType::Float, {0.0f}),
            MakePin("Roughness", MaterialValueType::Float, {0.5f}),
            MakePin("Normal", MaterialValueType::Float3, {0.0f, 0.0f, 1.0f}),
            MakePin("Emission", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
            MakePin("AO", MaterialValueType::Float, {1.0f})
        };
        if (withWPO) {
            n.Inputs.push_back(MakePin("WorldPositionOffset", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}));
        }
        return n;
    }

    bool CompileBothBackends(const MaterialGraphDocument& doc, const char* label) {
        MaterialGraphDiagnostic diag;
        CompiledMaterialGraphProgram dxilProg, spirvProg;
        if (!MaterialGraphProgram::Compile(doc, RHI::RHIShaderFormat::DXIL, dxilProg, &diag)) {
            std::cerr << "[FAIL] " << label << " DXIL compile failed: " << diag.Code << " " << diag.Message << "\n";
            return false;
        }
        if (!MaterialGraphProgram::Compile(doc, RHI::RHIShaderFormat::SPIRV, spirvProg, &diag)) {
            std::cerr << "[FAIL] " << label << " SPIR-V compile failed: " << diag.Code << " " << diag.Message << "\n";
            return false;
        }
        const uint32_t dxilDwords = ComputeAutoPipelineLayoutRootDwords(
            dxilProg.Reflection.BuildPipelineLayoutDesc(10u));
        if (dxilDwords >= 64u) {
            std::cerr << "[FAIL] " << label << " root signature exceeded 64 DWORDs: " << dxilDwords << "\n";
            return false;
        }
        if (dxilProg.BindlessEligibility.Eligible && !dxilProg.BindlessFragment.IsValid()) {
            std::cerr << "[FAIL] " << label << " bindless-eligible graph missed BindlessFragment\n";
            return false;
        }
        if (dxilProg.VisMaterialEvalEligibility.Eligible && !dxilProg.VisMaterialEvalCS.IsValid()) {
            std::cerr << "[FAIL] " << label << " vis-compute-eligible graph missed VisMaterialEvalCS\n";
            return false;
        }
        return true;
    }

    bool TestRegistryCompleteness() {
        const auto& defs = MaterialNodeRegistry::Builtins().Definitions();
        const auto& lowerings = MaterialHLSLRegistry::Builtins();
        std::cout << "[INFO] Registered MaterialGraph node count: " << defs.size() << "\n";
        if (!Check(defs.size() >= 70u, "Built-in node registry must expose at least 70 nodes")) return false;
        for (const auto& [name, def] : defs) {
            const auto* l = lowerings.Find(name);
            if (!l) {
                std::cerr << "[FAIL] Missing HLSL lowering for node: " << name << "\n";
                return false;
            }
            if (l->DefinitionRevision != def.Revision) {
                std::cerr << "[FAIL] Revision mismatch for node: " << name << "\n";
                return false;
            }
        }
        return true;
    }

    bool TestContextGeometryInputNodes() {
        auto doc = MaterialGraph::Create("ContextNodes");
        doc.Nodes.clear();
        doc.Nodes.push_back(MakeMasterNode(1));

        MaterialGraphNode vc; vc.ID = 2; vc.Type = "VertexColor";
        vc.Outputs = {
            MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3),
            MakePin("r", MaterialValueType::Float), MakePin("g", MaterialValueType::Float),
            MakePin("b", MaterialValueType::Float), MakePin("a", MaterialValueType::Float)
        };
        MaterialGraphNode uv1; uv1.ID = 3; uv1.Type = "UV1";
        uv1.Outputs = {MakePin("uv", MaterialValueType::Float2)};
        MaterialGraphNode wn; wn.ID = 4; wn.Type = "WorldNormal";
        wn.Outputs = {MakePin("normal", MaterialValueType::Float3)};
        MaterialGraphNode wt; wt.ID = 5; wt.Type = "WorldTangent";
        wt.Outputs = {MakePin("tangent", MaterialValueType::Float3), MakePin("sign", MaterialValueType::Float)};
        MaterialGraphNode vd; vd.ID = 6; vd.Type = "ViewDirection";
        vd.Outputs = {MakePin("direction", MaterialValueType::Float3)};
        MaterialGraphNode cp; cp.ID = 7; cp.Type = "CameraPosition";
        cp.Outputs = {MakePin("position", MaterialValueType::Float3)};
        MaterialGraphNode op; op.ID = 8; op.Type = "ObjectPosition";
        op.Outputs = {MakePin("position", MaterialValueType::Float3)};
        MaterialGraphNode ob; ob.ID = 9; ob.Type = "ObjectBounds";
        ob.Outputs = {MakePin("center", MaterialValueType::Float3), MakePin("extent", MaterialValueType::Float3), MakePin("radius", MaterialValueType::Float)};
        MaterialGraphNode irnd; irnd.ID = 10; irnd.Type = "InstanceRandom";
        irnd.Outputs = {MakePin("value", MaterialValueType::Float)};
        MaterialGraphNode sp; sp.ID = 11; sp.Type = "ScreenPosition";
        sp.Outputs = {MakePin("uv", MaterialValueType::Float2), MakePin("pixel", MaterialValueType::Float2), MakePin("xyzw", MaterialValueType::Float4)};
        MaterialGraphNode sd; sd.ID = 12; sd.Type = "SceneDepth";
        sd.Outputs = {MakePin("depth", MaterialValueType::Float)};
        MaterialGraphNode pd; pd.ID = 13; pd.Type = "PixelDepth";
        pd.Outputs = {MakePin("depth", MaterialValueType::Float)};
        MaterialGraphNode iff; iff.ID = 14; iff.Type = "IsFrontFace";
        iff.Outputs = {MakePin("isFrontFace", MaterialValueType::Float)};

        // Blend them cleanly into BaseColor/Roughness/Metallic/AO/Emission
        MaterialGraphNode dot1; dot1.ID = 15; dot1.Type = "Dot";
        dot1.Inputs = {MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3)};
        dot1.Outputs = {MakePin("result", MaterialValueType::Float)};

        MaterialGraphNode add1; add1.ID = 16; add1.Type = "Add";
        add1.Inputs = {MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3)};
        add1.Outputs = {MakePin("result", MaterialValueType::Float3)};

        MaterialGraphNode comb; comb.ID = 17; comb.Type = "Combine";
        comb.Inputs = {
            MakePin("r", MaterialValueType::Float), MakePin("g", MaterialValueType::Float),
            MakePin("b", MaterialValueType::Float), MakePin("a", MaterialValueType::Float, {1.0f})
        };
        comb.Outputs = {
            MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3),
            MakePin("rg", MaterialValueType::Float2)
        };

        MaterialGraphNode splitUV1; splitUV1.ID = 22; splitUV1.Type = "Split";
        splitUV1.Inputs = {MakePin("in", MaterialValueType::Float2)};
        splitUV1.Outputs = {MakePin("r", MaterialValueType::Float), MakePin("g", MaterialValueType::Float)};

        MaterialGraphNode splitSP; splitSP.ID = 23; splitSP.Type = "Split";
        splitSP.Inputs = {MakePin("in", MaterialValueType::Float2)};
        splitSP.Outputs = {MakePin("r", MaterialValueType::Float), MakePin("g", MaterialValueType::Float)};

        MaterialGraphNode subD; subD.ID = 18; subD.Type = "Subtract";
        subD.Inputs = {MakePin("a", MaterialValueType::Float), MakePin("b", MaterialValueType::Float)};
        subD.Outputs = {MakePin("result", MaterialValueType::Float)};

        MaterialGraphNode satR; satR.ID = 19; satR.Type = "Saturate";
        satR.Inputs = {MakePin("x", MaterialValueType::Float)};
        satR.Outputs = {MakePin("result", MaterialValueType::Float)};

        MaterialGraphNode mulAO; mulAO.ID = 20; mulAO.Type = "Multiply";
        mulAO.Inputs = {MakePin("a", MaterialValueType::Float), MakePin("b", MaterialValueType::Float)};
        mulAO.Outputs = {MakePin("result", MaterialValueType::Float)};

        MaterialGraphNode addVec; addVec.ID = 21; addVec.Type = "Add";
        addVec.Inputs = {MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3)};
        addVec.Outputs = {MakePin("result", MaterialValueType::Float3)};

        MaterialGraphNode addVec2; addVec2.ID = 24; addVec2.Type = "Add";
        addVec2.Inputs = {MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3)};
        addVec2.Outputs = {MakePin("result", MaterialValueType::Float3)};

        doc.Nodes.insert(doc.Nodes.end(), {vc, uv1, wn, wt, vd, cp, op, ob, irnd, sp, sd, pd, iff, dot1, add1, comb, subD, satR, mulAO, addVec, splitUV1, splitSP, addVec2});
        doc.Connections = {
            {{4, "normal"}, {15, "a"}},
            {{6, "direction"}, {15, "b"}},
            {{2, "rgb"}, {16, "a"}},
            {{5, "tangent"}, {16, "b"}},
            {{16, "result"}, {1, "BaseColor"}},
            {{12, "depth"}, {18, "a"}},
            {{13, "depth"}, {18, "b"}},
            {{18, "result"}, {19, "x"}},
            {{19, "result"}, {1, "Roughness"}},
            {{10, "value"}, {1, "Metallic"}},
            {{14, "isFrontFace"}, {20, "a"}},
            {{15, "result"}, {20, "b"}},
            {{20, "result"}, {1, "AO"}},
            {{3, "uv"}, {22, "in"}},
            {{11, "uv"}, {23, "in"}},
            {{22, "r"}, {17, "r"}},
            {{23, "g"}, {17, "g"}},
            {{9, "radius"}, {17, "b"}},
            {{7, "position"}, {21, "a"}},
            {{8, "position"}, {21, "b"}},
            {{21, "result"}, {24, "a"}},
            {{17, "rgb"}, {24, "b"}},
            {{24, "result"}, {1, "Emission"}}
        };
        // Also touch uv1, sp, ob, wt.sign by routing sp.uv -> uv+ob.radius -> Metallic chain
        return CompileBothBackends(doc, "ContextGeometryInputNodes");
    }

    bool TestMathVectorAndControlNodes() {
        auto doc = MaterialGraph::Create("MathAndControl");
        doc.SurfaceType = "Cutout";
        doc.Nodes.clear();
        doc.Nodes.push_back(MakeMasterNode(1));
        doc.Nodes[0].Inputs.push_back(MakePin("Opacity", MaterialValueType::Float, {1.0f}));

        // Exercise Divide, Modulo, Abs, Sign, Floor, Ceil, Round, Frac, Min, Max, Saturate, Step, Smoothstep, Remap,
        // Dot, Cross, Normalize, Length, Distance, Reflect, Refract, Sqrt, Exp, Log, Atan2, TransformVector, Branch, StaticSwitch, DitherTemporalAA
        MaterialGraphNode wp; wp.ID = 2; wp.Type = "InputWorldPosition"; wp.Outputs = {MakePin("position", MaterialValueType::Float3)};
        MaterialGraphNode wn; wn.ID = 3; wn.Type = "WorldNormal"; wn.Outputs = {MakePin("normal", MaterialValueType::Float3)};
        MaterialGraphNode vd; vd.ID = 4; vd.Type = "ViewDirection"; vd.Outputs = {MakePin("direction", MaterialValueType::Float3)};

        MaterialGraphNode nrm; nrm.ID = 5; nrm.Type = "Normalize";
        nrm.Inputs = {MakePin("x", MaterialValueType::Float3)}; nrm.Outputs = {MakePin("result", MaterialValueType::Float3)};
        MaterialGraphNode crs; crs.ID = 6; crs.Type = "Cross";
        crs.Inputs = {MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3)}; crs.Outputs = {MakePin("result", MaterialValueType::Float3)};
        MaterialGraphNode rfl; rfl.ID = 7; rfl.Type = "Reflect";
        rfl.Inputs = {MakePin("incident", MaterialValueType::Float3), MakePin("normal", MaterialValueType::Float3)}; rfl.Outputs = {MakePin("result", MaterialValueType::Float3)};
        MaterialGraphNode rfr; rfr.ID = 8; rfr.Type = "Refract";
        rfr.Inputs = {MakePin("incident", MaterialValueType::Float3), MakePin("normal", MaterialValueType::Float3), MakePin("ior", MaterialValueType::Float, {1.33f})};
        rfr.Outputs = {MakePin("result", MaterialValueType::Float3)};
        MaterialGraphNode tv; tv.ID = 9; tv.Type = "TransformVector";
        tv.Properties = {{"fromSpace", std::string("Object")}, {"toSpace", std::string("World")}};
        tv.Inputs = {MakePin("vector", MaterialValueType::Float3)}; tv.Outputs = {MakePin("result", MaterialValueType::Float3)};

        MaterialGraphNode distN; distN.ID = 10; distN.Type = "Distance";
        distN.Inputs = {MakePin("a", MaterialValueType::Float3), MakePin("b", MaterialValueType::Float3)}; distN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode lenN; lenN.ID = 11; lenN.Type = "Length";
        lenN.Inputs = {MakePin("x", MaterialValueType::Float3)}; lenN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode divN; divN.ID = 12; divN.Type = "Divide";
        divN.Inputs = {MakePin("a", MaterialValueType::Float), MakePin("b", MaterialValueType::Float)}; divN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode modN; modN.ID = 13; modN.Type = "Modulo";
        modN.Inputs = {MakePin("a", MaterialValueType::Float), MakePin("b", MaterialValueType::Float, {2.0f})}; modN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode absN; absN.ID = 14; absN.Type = "Abs"; absN.Inputs = {MakePin("x", MaterialValueType::Float)}; absN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode sgnN; sgnN.ID = 15; sgnN.Type = "Sign"; sgnN.Inputs = {MakePin("x", MaterialValueType::Float)}; sgnN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode flrN; flrN.ID = 16; flrN.Type = "Floor"; flrN.Inputs = {MakePin("x", MaterialValueType::Float)}; flrN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode cilN; cilN.ID = 17; cilN.Type = "Ceil"; cilN.Inputs = {MakePin("x", MaterialValueType::Float)}; cilN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode rndN; rndN.ID = 18; rndN.Type = "Round"; rndN.Inputs = {MakePin("x", MaterialValueType::Float)}; rndN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode frcN; frcN.ID = 19; frcN.Type = "Frac"; frcN.Inputs = {MakePin("x", MaterialValueType::Float)}; frcN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode minN; minN.ID = 20; minN.Type = "Min"; minN.Inputs = {MakePin("a", MaterialValueType::Float), MakePin("b", MaterialValueType::Float)}; minN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode maxN; maxN.ID = 21; maxN.Type = "Max"; maxN.Inputs = {MakePin("a", MaterialValueType::Float), MakePin("b", MaterialValueType::Float)}; maxN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode sqtN; sqtN.ID = 22; sqtN.Type = "Sqrt"; sqtN.Inputs = {MakePin("x", MaterialValueType::Float)}; sqtN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode expN; expN.ID = 23; expN.Type = "Exp"; expN.Inputs = {MakePin("x", MaterialValueType::Float)}; expN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode logN; logN.ID = 24; logN.Type = "Log"; logN.Inputs = {MakePin("x", MaterialValueType::Float)}; logN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode at2N; at2N.ID = 25; at2N.Type = "Atan2"; at2N.Inputs = {MakePin("y", MaterialValueType::Float), MakePin("x", MaterialValueType::Float)}; at2N.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode stpN; stpN.ID = 26; stpN.Type = "Step"; stpN.Inputs = {MakePin("edge", MaterialValueType::Float, {0.5f}), MakePin("x", MaterialValueType::Float)}; stpN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode smtN; smtN.ID = 27; smtN.Type = "Smoothstep"; smtN.Inputs = {MakePin("min", MaterialValueType::Float, {0.1f}), MakePin("max", MaterialValueType::Float, {0.9f}), MakePin("x", MaterialValueType::Float)}; smtN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode rmpN; rmpN.ID = 28; rmpN.Type = "Remap";
        rmpN.Inputs = {MakePin("x", MaterialValueType::Float), MakePin("inMin", MaterialValueType::Float, {0.0f}), MakePin("inMax", MaterialValueType::Float, {1.0f}), MakePin("outMin", MaterialValueType::Float, {0.2f}), MakePin("outMax", MaterialValueType::Float, {0.8f})};
        rmpN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode satN; satN.ID = 29; satN.Type = "Saturate"; satN.Inputs = {MakePin("x", MaterialValueType::Float)}; satN.Outputs = {MakePin("result", MaterialValueType::Float)};
        MaterialGraphNode brN; brN.ID = 30; brN.Type = "Branch";
        brN.Inputs = {MakePin("condition", MaterialValueType::Float), MakePin("true", MaterialValueType::Float3, {1.0f, 0.2f, 0.2f}), MakePin("false", MaterialValueType::Float3, {0.2f, 0.2f, 1.0f})};
        brN.Outputs = {MakePin("result", MaterialValueType::Float3)};
        MaterialGraphNode swN; swN.ID = 31; swN.Type = "StaticSwitch";
        swN.Properties = {{"name", std::string("USE_ALT")}, {"defaultValue", true}};
        swN.Inputs = {MakePin("true", MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}), MakePin("false", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f})};
        swN.Outputs = {MakePin("result", MaterialValueType::Float3)};
        MaterialGraphNode dtN; dtN.ID = 32; dtN.Type = "DitherTemporalAA";
        dtN.Inputs = {MakePin("alpha", MaterialValueType::Float, {0.6f}), MakePin("offset", MaterialValueType::Float, {0.0f})};
        dtN.Outputs = {MakePin("result", MaterialValueType::Float)};

        doc.Nodes.insert(doc.Nodes.end(), {
            wp, wn, vd, nrm, crs, rfl, rfr, tv, distN, lenN, divN, modN, absN, sgnN,
            flrN, cilN, rndN, frcN, minN, maxN, sqtN, expN, logN, at2N, stpN, smtN, rmpN, satN,
            brN, swN, dtN
        });
        doc.Connections = {
            {{2, "position"}, {5, "x"}},
            {{5, "result"}, {6, "a"}},
            {{3, "normal"}, {6, "b"}},
            {{4, "direction"}, {7, "incident"}},
            {{3, "normal"}, {7, "normal"}},
            {{7, "result"}, {8, "incident"}},
            {{3, "normal"}, {8, "normal"}},
            {{8, "result"}, {9, "vector"}},
            {{2, "position"}, {10, "a"}},
            {{6, "result"}, {10, "b"}},
            {{9, "result"}, {11, "x"}},
            {{10, "result"}, {12, "a"}},
            {{11, "result"}, {12, "b"}},
            {{12, "result"}, {13, "a"}},
            {{13, "result"}, {14, "x"}},
            {{14, "result"}, {15, "x"}},
            {{14, "result"}, {16, "x"}},
            {{15, "result"}, {17, "x"}},
            {{16, "result"}, {18, "x"}},
            {{17, "result"}, {19, "x"}},
            {{18, "result"}, {20, "a"}},
            {{19, "result"}, {20, "b"}},
            {{20, "result"}, {21, "a"}},
            {{19, "result"}, {21, "b"}},
            {{21, "result"}, {22, "x"}},
            {{22, "result"}, {23, "x"}},
            {{23, "result"}, {24, "x"}},
            {{24, "result"}, {25, "y"}},
            {{22, "result"}, {25, "x"}},
            {{25, "result"}, {26, "x"}},
            {{26, "result"}, {27, "x"}},
            {{27, "result"}, {28, "x"}},
            {{28, "result"}, {29, "x"}},
            {{29, "result"}, {30, "condition"}},
            {{9, "result"}, {30, "true"}},
            {{30, "result"}, {31, "true"}},
            {{31, "result"}, {1, "BaseColor"}},
            {{29, "result"}, {1, "Roughness"}},
            {{29, "result"}, {32, "alpha"}},
            {{32, "result"}, {1, "Opacity"}}
        };
        return CompileBothBackends(doc, "MathVectorAndControlNodes");
    }

    bool TestTextureUVAndProceduralNodes() {
        auto doc = MaterialGraph::Create("TexUVProcedural");
        doc.Nodes.clear();
        doc.Nodes.push_back(MakeMasterNode(1));

        MaterialGraphNode uv; uv.ID = 2; uv.Type = "InputUV"; uv.Outputs = {MakePin("uv", MaterialValueType::Float2)};
        MaterialGraphNode rot; rot.ID = 3; rot.Type = "RotateUV";
        rot.Inputs = {MakePin("uv", MaterialValueType::Float2), MakePin("center", MaterialValueType::Float2, {0.5f, 0.5f}), MakePin("angle", MaterialValueType::Float, {0.75f})};
        rot.Outputs = {MakePin("uv", MaterialValueType::Float2)};
        MaterialGraphNode pan; pan.ID = 4; pan.Type = "Panner";
        pan.Properties = {{"useEngineTime", true}};
        pan.Inputs = {MakePin("uv", MaterialValueType::Float2), MakePin("speed", MaterialValueType::Float2, {0.2f, 0.1f}), MakePin("time", MaterialValueType::Float, {0.0f})};
        pan.Outputs = {MakePin("uv", MaterialValueType::Float2)};

        MaterialGraphNode tp; tp.ID = 5; tp.Type = "TextureParameter2D";
        tp.Properties = {
            {"parameterName", std::string("AlbedoParam")},
            {"texturePath", std::string("textures/albedo.png")},
            {"colorSpace", std::string("sRGB")},
            {"sampler", std::string("LinearRepeat")},
            {"fallback", std::string("White")}
        };
        tp.Inputs = {MakePin("uv", MaterialValueType::Float2)};
        tp.Outputs = {MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3), MakePin("a", MaterialValueType::Float)};

        MaterialGraphNode tri; tri.ID = 6; tri.Type = "TriplanarSample";
        tri.Properties = {
            {"parameterName", std::string("DetailTriplanar")},
            {"texturePath", std::string("textures/detail_nrm.png")},
            {"colorSpace", std::string("Linear")},
            {"sampler", std::string("LinearRepeat")},
            {"fallback", std::string("FlatNormal")},
            {"isNormalMap", true},
            {"useWorldContext", true}
        };
        tri.Inputs = {
            MakePin("position", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
            MakePin("normal", MaterialValueType::Float3, {0.0f, 1.0f, 0.0f}),
            MakePin("tiling", MaterialValueType::Float, {1.5f}),
            MakePin("blendSharpness", MaterialValueType::Float, {4.0f})
        };
        tri.Outputs = {MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3), MakePin("normalWS", MaterialValueType::Float3)};

        MaterialGraphNode pom; pom.ID = 7; pom.Type = "ParallaxOcclusionMapping";
        pom.Properties = {
            {"parameterName", std::string("HeightMap")},
            {"texturePath", std::string("textures/height.png")},
            {"colorSpace", std::string("Linear")},
            {"sampler", std::string("LinearRepeat")},
            {"fallback", std::string("White")}
        };
        pom.Inputs = {
            MakePin("uv", MaterialValueType::Float2),
            MakePin("heightScale", MaterialValueType::Float, {0.04f}),
            MakePin("minSteps", MaterialValueType::Float, {4.0f}),
            MakePin("maxSteps", MaterialValueType::Float, {16.0f}),
            MakePin("referencePlane", MaterialValueType::Float, {0.5f})
        };
        pom.Outputs = {MakePin("uv", MaterialValueType::Float2), MakePin("parallaxDepth", MaterialValueType::Float)};

        MaterialGraphNode swz; swz.ID = 8; swz.Type = "Swizzle";
        swz.Properties = {{"mask", std::string("bgr")}};
        swz.Inputs = {MakePin("in", MaterialValueType::Float4)};
        swz.Outputs = {MakePin("out", MaterialValueType::Float3)};

        MaterialGraphNode smp; smp.ID = 9; smp.Type = "SimplexNoise";
        smp.Inputs = {MakePin("position", MaterialValueType::Float2), MakePin("scale", MaterialValueType::Float, {4.0f})};
        smp.Outputs = {MakePin("value", MaterialValueType::Float)};

        MaterialGraphNode vor; vor.ID = 10; vor.Type = "VoronoiNoise";
        vor.Inputs = {MakePin("position", MaterialValueType::Float2), MakePin("scale", MaterialValueType::Float, {3.0f}), MakePin("jitter", MaterialValueType::Float, {0.8f})};
        vor.Outputs = {MakePin("distance", MaterialValueType::Float), MakePin("cellId", MaterialValueType::Float)};

        MaterialGraphNode fbm; fbm.ID = 11; fbm.Type = "FBM";
        fbm.Properties = {{"octaves", MaterialValue{MaterialValueType::Float, {5.0f}}}};
        fbm.Inputs = {MakePin("position", MaterialValueType::Float2), MakePin("scale", MaterialValueType::Float, {2.0f}), MakePin("lacunarity", MaterialValueType::Float, {2.0f}), MakePin("gain", MaterialValueType::Float, {0.5f})};
        fbm.Outputs = {MakePin("value", MaterialValueType::Float)};

        doc.Nodes.insert(doc.Nodes.end(), {uv, rot, pan, tp, tri, pom, swz, smp, vor, fbm});
        doc.Connections = {
            {{2, "uv"}, {3, "uv"}},
            {{3, "uv"}, {4, "uv"}},
            {{4, "uv"}, {7, "uv"}},
            {{7, "uv"}, {5, "uv"}},
            {{5, "rgba"}, {8, "in"}},
            {{8, "out"}, {1, "BaseColor"}},
            {{6, "rgb"}, {1, "Normal"}},
            {{4, "uv"}, {9, "position"}},
            {{4, "uv"}, {10, "position"}},
            {{4, "uv"}, {11, "position"}},
            {{9, "value"}, {1, "Roughness"}},
            {{10, "distance"}, {1, "Metallic"}},
            {{11, "value"}, {1, "AO"}}
        };
        return CompileBothBackends(doc, "TextureUVAndProceduralNodes");
    }

    bool TestStaticSwitchPruning() {
        auto doc = MaterialGraph::Create("StaticSwitchPrune");
        doc.Nodes.clear();
        doc.Nodes.push_back(MakeMasterNode(1));

        MaterialGraphNode uv; uv.ID = 2; uv.Type = "InputUV"; uv.Outputs = {MakePin("uv", MaterialValueType::Float2)};
        MaterialGraphNode texUsed; texUsed.ID = 3; texUsed.Type = "TextureParameter2D";
        texUsed.Properties = {{"parameterName", std::string("MainTex")}, {"texturePath", std::string("a.png")}, {"colorSpace", std::string("sRGB")}, {"sampler", std::string("LinearRepeat")}, {"fallback", std::string("White")}};
        texUsed.Inputs = {MakePin("uv", MaterialValueType::Float2)};
        texUsed.Outputs = {MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3), MakePin("a", MaterialValueType::Float)};

        MaterialGraphNode texPruned; texPruned.ID = 4; texPruned.Type = "TextureParameter2D";
        texPruned.Properties = {{"parameterName", std::string("OptionalTex")}, {"texturePath", std::string("b.png")}, {"colorSpace", std::string("sRGB")}, {"sampler", std::string("LinearRepeat")}, {"fallback", std::string("White")}};
        texPruned.Inputs = {MakePin("uv", MaterialValueType::Float2)};
        texPruned.Outputs = {MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3), MakePin("a", MaterialValueType::Float)};

        MaterialGraphNode sw; sw.ID = 5; sw.Type = "StaticSwitch";
        sw.Properties = {{"name", std::string("USE_OPT")}, {"defaultValue", false}};
        sw.Inputs = {MakePin("true", MaterialValueType::Float3), MakePin("false", MaterialValueType::Float3)};
        sw.Outputs = {MakePin("result", MaterialValueType::Float3)};

        doc.Nodes.insert(doc.Nodes.end(), {uv, texUsed, texPruned, sw});
        doc.Connections = {
            {{2, "uv"}, {3, "uv"}},
            {{2, "uv"}, {4, "uv"}},
            {{4, "rgb"}, {5, "true"}},
            {{3, "rgb"}, {5, "false"}},
            {{5, "result"}, {1, "BaseColor"}}
        };

        MaterialHLSLSource hlslFalse, hlslTrue;
        MaterialGraphDiagnostic diag;
        if (!MaterialGraphHLSL::Lower(doc, hlslFalse, &diag)) {
            std::cerr << "[FAIL] StaticSwitch false lower failed: " << diag.Message << "\n";
            return false;
        }
        if (!Check(hlslFalse.Textures.size() == 1u && hlslFalse.Textures[0].ParameterName == "MainTex",
                   "StaticSwitch=false must prune dead OptionalTex from lowered HLSL textures")) {
            return false;
        }
        auto docTrue = MaterialGraph::ApplyStaticSwitchOverrides(doc, {{"USE_OPT", true}});
        if (!MaterialGraphHLSL::Lower(docTrue, hlslTrue, &diag)) {
            std::cerr << "[FAIL] StaticSwitch true lower failed: " << diag.Message << "\n";
            return false;
        }
        if (!Check(hlslTrue.Textures.size() == 1u && hlslTrue.Textures[0].ParameterName == "OptionalTex",
                   "StaticSwitch=true must prune dead MainTex from lowered HLSL textures")) {
            return false;
        }
        if (!Check(hlslFalse.SemanticKey != hlslTrue.SemanticKey, "StaticSwitch toggle must produce distinct SemanticKeys")) {
            return false;
        }
        return true;
    }

    bool TestWPOValidationAndVisWPO() {
        // 1) Pixel-only node in WPO must fail cleanly with MG_WPO_PIXEL_ONLY_NODE
        {
            auto badDoc = MaterialGraph::Create("BadWPO");
            badDoc.Nodes.clear();
            badDoc.Nodes.push_back(MakeMasterNode(1, true));
            MaterialGraphNode sd; sd.ID = 2; sd.Type = "SceneDepth"; sd.Outputs = {MakePin("depth", MaterialValueType::Float)};
            badDoc.Nodes.push_back(sd);
            badDoc.Connections = {{{2, "depth"}, {1, "WorldPositionOffset"}}};

            MaterialHLSLSource dummy;
            MaterialGraphDiagnostic diag;
            const bool ok = MaterialGraphHLSL::Lower(badDoc, dummy, &diag);
            if (!Check(!ok && diag.Code == "MG_WPO_PIXEL_ONLY_NODE",
                       "SceneDepth feeding WorldPositionOffset must fail with MG_WPO_PIXEL_ONLY_NODE")) {
                return false;
            }
        }
        // 2) VertexColor + InstanceRandom + SimplexNoise + FoliageWindBend in WPO must compile DXIL & SPIR-V for Forward+ and VisWPO
        {
            auto goodDoc = MaterialGraph::Create("GoodWPO");
            goodDoc.Nodes.clear();
            goodDoc.Nodes.push_back(MakeMasterNode(1, true));
            MaterialGraphNode vc; vc.ID = 2; vc.Type = "VertexColor";
            vc.Outputs = {
                MakePin("rgba", MaterialValueType::Float4), MakePin("rgb", MaterialValueType::Float3),
                MakePin("r", MaterialValueType::Float), MakePin("g", MaterialValueType::Float),
                MakePin("b", MaterialValueType::Float), MakePin("a", MaterialValueType::Float)
            };
            MaterialGraphNode irnd; irnd.ID = 3; irnd.Type = "InstanceRandom";
            irnd.Outputs = {MakePin("value", MaterialValueType::Float)};
            MaterialGraphNode fwb; fwb.ID = 4; fwb.Type = "FoliageWindBend";
            fwb.Inputs = {
                MakePin("baseColor", MaterialValueType::Float3, {0.2f, 0.5f, 0.2f}),
                MakePin("groundColorTint", MaterialValueType::Float3, {0.3f, 0.3f, 0.2f}),
                MakePin("rootTintBlend", MaterialValueType::Float, {0.3f}),
                MakePin("vertexWeights", MaterialValueType::Float3),
                MakePin("windStrength", MaterialValueType::Float, {1.0f}),
                MakePin("windFrequency", MaterialValueType::Float, {1.5f}),
                MakePin("grassMode", MaterialValueType::Float, {0.0f}),
                MakePin("grassBendDir", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f}),
                MakePin("subsurfaceTint", MaterialValueType::Float3, {0.4f, 0.7f, 0.2f}),
                MakePin("backlightStrength", MaterialValueType::Float, {0.5f})
            };
            fwb.Outputs = {
                MakePin("worldPositionOffset", MaterialValueType::Float3),
                MakePin("baseColor", MaterialValueType::Float3),
                MakePin("subsurfaceColor", MaterialValueType::Float3),
                MakePin("bendMask", MaterialValueType::Float)
            };
            goodDoc.Nodes.insert(goodDoc.Nodes.end(), {vc, irnd, fwb});
            goodDoc.Connections = {
                {{2, "rgb"}, {4, "vertexWeights"}},
                {{3, "value"}, {4, "windStrength"}},
                {{4, "worldPositionOffset"}, {1, "WorldPositionOffset"}},
                {{4, "baseColor"}, {1, "BaseColor"}}
            };
            CompiledMaterialGraphProgram prog;
            MaterialGraphDiagnostic diag;
            if (!MaterialGraphProgram::Compile(goodDoc, RHI::RHIShaderFormat::DXIL, prog, &diag)) {
                std::cerr << "[FAIL] GoodWPO DXIL compile failed: " << diag.Message << "\n";
                return false;
            }
            if (!Check(prog.HasVisWPO && prog.VisWPORasterVS.IsValid() && prog.VisWPOMeshMS.IsValid(),
                       "GoodWPO must generate valid VisBuffer WPO VS & MS bytecodes")) {
                return false;
            }
            CompiledMaterialGraphProgram spirvProg;
            if (!MaterialGraphProgram::Compile(goodDoc, RHI::RHIShaderFormat::SPIRV, spirvProg, &diag)) {
                std::cerr << "[FAIL] GoodWPO SPIR-V compile failed: " << diag.Message << "\n";
                return false;
            }
        }
        return true;
    }

    bool TestKiteDepthCommonCompilation() {
        auto& compiler = RHI::RHIShaderCompiler::Get();
        const std::string src =
            "#include \"KiteDepthCommon.hlsli\"\n"
            "RWStructuredBuffer<float> Out : register(u0, space0);\n"
            "[numthreads(1,1,1)] void CSMain() {\n"
            "    float4x4 pStd = float4x4(1,0,0,0, 0,1,0,0, 0,0,-1.001,-0.1001, 0,0,-1,0);\n"
            "    float4x4 pRev = float4x4(1,0,0,0, 0,1,0,0, 0,0,0.001,0.1001, 0,0,-1,0);\n"
            "    Out[0] = KiteLinearizeSceneDepth(0.5, pStd) + KiteLinearizeSceneDepth(0.5, pRev);\n"
            "}\n";
        for (auto fmt : {RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV}) {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = src;
            cd.SourcePath = "TestKiteDepthCommon.hlsl";
            cd.IncludeDirs = RHI::RHIShaderLibrary::Get().GetIncludeDirectories();
            cd.EntryPoint = "CSMain";
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                std::cerr << "[FAIL] KiteDepthCommon compile failed: " << res.ErrorMessage << "\n";
                return false;
            }
        }
        return true;
    }

    bool TestCommentAndNamedRerouteNodes() {
        auto makeConstFloat3 = [](uint64_t id, std::vector<float> rgb) {
            MaterialGraphNode c;
            c.ID = id;
            c.Type = "Constant";
            c.Properties = {{"value", MaterialValue{MaterialValueType::Float3, std::move(rgb)}}};
            c.Outputs = {MakePin("value", MaterialValueType::Float3)};
            return c;
        };

        auto doc = MaterialGraph::Create("CommentAndRerouteGraph");
        doc.Nodes.clear();
        doc.Nodes.push_back(MakeMasterNode(1));
        doc.Nodes.push_back(makeConstFloat3(2, {0.25f, 0.75f, 0.50f}));

        MaterialGraphNode comment;
        comment.ID = 3;
        comment.Type = "CommentBox";
        comment.Properties = {
            {"title", std::string("Albedo Group")},
            {"size", MaterialValue{MaterialValueType::Float2, {320.0f, 200.0f}}},
            {"color", MaterialValue{MaterialValueType::Float4, {0.22f, 0.30f, 0.42f, 0.25f}}}
        };
        doc.Nodes.push_back(comment);

        MaterialGraphNode decl;
        decl.ID = 4;
        decl.Type = "NamedRerouteDeclaration";
        decl.Properties = {{"name", std::string("MainAlbedo")}};
        decl.Inputs = {MakePin("in", MaterialValueType::Float3, {0.0f, 0.0f, 0.0f})};
        decl.Outputs = {MakePin("out", MaterialValueType::Float3)};
        doc.Nodes.push_back(decl);

        MaterialGraphNode usage;
        usage.ID = 5;
        usage.Type = "NamedRerouteUsage";
        usage.Properties = {{"name", std::string("MainAlbedo")}};
        usage.Outputs = {MakePin("out", MaterialValueType::Float3)};
        doc.Nodes.push_back(usage);

        doc.Connections = {
            {{2, "value"}, {4, "in"}},
            {{5, "out"}, {1, "BaseColor"}}
        };

        std::string serialized;
        MaterialGraphDiagnostic diag;
        const bool okSer = MaterialGraph::Serialize(doc, serialized, &diag);
        if (!Check(okSer, ("Comment/Reroute serialize failed: " + diag.Message).c_str())) {
            return false;
        }
        MaterialGraphDocument parsed;
        const bool okParse = MaterialGraph::Parse(serialized, parsed, &diag);
        if (!Check(okParse, ("Comment/Reroute round-trip parse failed: " + diag.Message).c_str())) {
            return false;
        }

        bool foundComment = false, foundDecl = false, foundUsage = false;
        for (const auto& n : parsed.Nodes) {
            if (n.Type == "CommentBox") {
                for (const auto& p : n.Properties) {
                    if (p.Name == "title") {
                        if (const auto* s = std::get_if<std::string>(&p.Value)) {
                            foundComment = (*s == "Albedo Group");
                        }
                    }
                }
            } else if (n.Type == "NamedRerouteDeclaration") {
                foundDecl = true;
            } else if (n.Type == "NamedRerouteUsage") {
                foundUsage = true;
            }
        }
        if (!Check(foundComment && foundDecl && foundUsage,
                   "CommentBox and NamedRerouteDeclaration/Usage must round-trip cleanly")) {
            return false;
        }
        if (!CompileBothBackends(parsed, "CommentAndNamedReroute")) {
            return false;
        }

        // Negative checks: unknown usage, duplicate declaration, type mismatch must fail with MG_REROUTE
        {
            auto missingDoc = parsed;
            for (auto& n : missingDoc.Nodes) {
                if (n.ID == 5) n.Properties = {{"name", std::string("DoesNotExist")}};
            }
            MaterialGraphIR ir;
            MaterialGraphDiagnostic d;
            const bool okMissing = MaterialGraph::Validate(missingDoc, ir, &d);
            if (!Check(!okMissing && d.Code == "MG_REROUTE",
                       "Unknown NamedRerouteUsage must fail with MG_REROUTE")) {
                return false;
            }
        }
        {
            auto dupDoc = parsed;
            MaterialGraphNode dupDecl = decl;
            dupDecl.ID = 6;
            dupDoc.Nodes.push_back(dupDecl);
            MaterialGraphIR ir;
            MaterialGraphDiagnostic d;
            const bool okDup = MaterialGraph::Validate(dupDoc, ir, &d);
            if (!Check(!okDup && d.Code == "MG_REROUTE",
                       "Duplicate NamedRerouteDeclaration name must fail with MG_REROUTE")) {
                return false;
            }
        }
        {
            auto mismatchDoc = MaterialGraph::Create("MismatchReroute");
            mismatchDoc.Nodes.clear();
            mismatchDoc.Nodes.push_back(MakeMasterNode(1));
            mismatchDoc.Nodes.push_back(makeConstFloat3(2, {1.0f, 0.0f, 0.0f}));
            mismatchDoc.Nodes.push_back(decl);
            MaterialGraphNode badUsage;
            badUsage.ID = 5;
            badUsage.Type = "NamedRerouteUsage";
            badUsage.Properties = {{"name", std::string("MainAlbedo")}};
            badUsage.Outputs = {MakePin("out", MaterialValueType::Float)};
            mismatchDoc.Nodes.push_back(badUsage);
            mismatchDoc.Connections = {
                {{2, "value"}, {4, "in"}},
                {{5, "out"}, {1, "Roughness"}}
            };
            MaterialGraphIR ir;
            MaterialGraphDiagnostic d;
            const bool okMismatch = MaterialGraph::Validate(mismatchDoc, ir, &d);
            if (!Check(!okMismatch && d.Code == "MG_REROUTE",
                       "Type-mismatched NamedRerouteUsage must fail with MG_REROUTE")) {
                return false;
            }
        }
        return true;
    }
}

int main() {
    const auto shaderDir = PathFromUtf8(std::string(KITE_SOURCE_DIR) + "/Engine/Resources/Shaders");
    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(shaderDir);
    if (!RHI::RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler Init failed\n";
        return 1;
    }

    bool ok = true;
    ok &= TestRegistryCompleteness();
    ok &= TestContextGeometryInputNodes();
    ok &= TestMathVectorAndControlNodes();
    ok &= TestTextureUVAndProceduralNodes();
    ok &= TestStaticSwitchPruning();
    ok &= TestWPOValidationAndVisWPO();
    ok &= TestKiteDepthCommonCompilation();
    ok &= TestCommentAndNamedRerouteNodes();

    RHI::RHIShaderCompiler::Get().Shutdown();
    if (!ok) return 1;
    std::cout << "[PASS] All KiteMaterialGraphNodesTests checks passed.\n";
    return 0;
}
