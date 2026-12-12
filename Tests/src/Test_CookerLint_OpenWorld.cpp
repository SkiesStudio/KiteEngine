#include <Kite/AssetLinter.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <iostream>
#include <set>

namespace Kite::Detail {
    void ValidateWorldShaders(const AssetLintOptions&,std::vector<CookGraphDiagnostic>&);
    bool ValidateWorldSource(const std::string&,const std::string&,std::set<uint64_t>&,std::vector<CookGraphDiagnostic>&);
}

bool RunOpenWorldLintTests() {
    using namespace Kite;
    std::vector<CookGraphDiagnostic> diagnostics;
    auto expect = [&](std::string_view code, CookGraphDiagnosticSeverity level = CookGraphDiagnosticSeverity::Error) {
        bool ok = code.empty() ? diagnostics.empty() :
            std::any_of(diagnostics.begin(),diagnostics.end(),[&](auto& d){
                return d.Code==code && d.Severity==level && !d.SourcePath.empty() && !d.Message.empty();
            });
        if (!ok) {
            std::cerr << "[M50] expected " << code << ", got " << diagnostics.size() << " diagnostics\n";
            for (auto& d : diagnostics) std::cerr << d.Code << " " << d.SourcePath << " " << d.FieldOrNode << " " << d.Message << "\n";
        }
        diagnostics.clear();
        return ok;
    };
    const std::string source = "Scene: Lint\nWorldPartition:\n  Version: 1\n  WorldUUID: 88\n  Enabled: true\nEntities:\n"
        "  - Entity: 9\n    TransformComponent:\n      Translation: [1, 0, 0]\n"
        "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n      HLODParticipation: Include\n";
    WorldBuild build;
    std::string error;
    if (!WorldPartitionBuilder::Build(source,build,error)) { std::cerr << error << "\n"; return false; }
    AssetLinter::ValidateWorldBuild(build,diagnostics,true);
    bool ok = expect("");
    auto original = build;
    build.Manifest.Cells.front().Key.Layer = 252;
    AssetLinter::ValidateWorldBuild(build,diagnostics,true);
    ok &= expect("H001");
    build = original;
    auto& deps = build.Manifest.Cells.front().Dependencies;
    if (deps.size()!=4) return false;
    for (auto& d : deps) {
        auto& bytes = build.Files.at(d.Path);
        auto saved = std::move(bytes);
        bytes.clear();
        AssetLinter::ValidateWorldBuild(build,diagnostics,true);
        ok &= expect("H002");
        AssetLinter::ValidateWorldBuild(build,diagnostics,false);
        ok &= expect("H002",CookGraphDiagnosticSeverity::Warning);
        bytes = std::move(saved);
    }
    auto excluded = source;
    excluded.replace(excluded.find("PatternMode: 3"),14,"PatternMode: 1");
    std::set<uint64_t> ids;
    Detail::ValidateWorldSource("test.kitescene",excluded,ids,diagnostics);
    ok &= expect("H003",CookGraphDiagnosticSeverity::Warning);
    Detail::ValidateWorldSource("test.kitescene",source,ids,diagnostics);
    ok &= expect("H001");
    AssetLintOptions options;
    options.ShaderDirectory = PathFromUtf8(KITE_SOURCE_DIR)/"Engine"/"Resources"/"Shaders";
    Detail::ValidateWorldShaders(options,diagnostics);
    ok &= expect("");
    options.ShaderDirectory /= "_missing";
    Detail::ValidateWorldShaders(options,diagnostics);
    ok &= expect("H004");
    if (ok) std::cout << "[M50] H001-H004 world products and shader inventory PASS\n";
    return ok;
}
