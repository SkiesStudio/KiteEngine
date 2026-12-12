#include <Kite/AssetLinter.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/WorldRecords.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <set>

namespace Kite {
using Severity = CookGraphDiagnosticSeverity;

void AssetLinter::ValidateWorldBuild(const WorldBuild& build, std::vector<CookGraphDiagnostic>& out,
                                     bool requireProxies) {
    const auto& m = build.Manifest;
    const auto& doc = m.Document;
    const auto manifest = WorldManifestCodec::Path(doc.WorldUUID);
    auto report = [&](std::string path,std::string code,std::string detail, bool warning = false) {
        out.push_back({warning ? Severity::Warning : Severity::Error,code,path,"WorldPartition",
                       std::to_string(doc.WorldUUID),detail,{manifest,path}});
    };
    auto content = [&](const std::string& path) -> std::span<const uint8_t> {
        auto it = build.Files.find(path);
        return it == build.Files.end() ? std::span<const uint8_t>{} : std::span<const uint8_t>(it->second);
    };
    std::string why;
    WorldManifest readback;
    WorldRecords root;
    auto raw = content(manifest);
    const std::string encoded(raw.begin(),raw.end());
    SceneData header;
    if (!doc.Validate(&why) || !doc.Streaming.Enabled || !root.Parse(build.Root,why) ||
        !WorldPartitionDocument::BeginLoad(header,build.Root,&why) ||
        !WorldPartitionDocument::Get(header) || WorldPartitionDocument::Get(header)->WorldUUID != doc.WorldUUID ||
        encoded != WorldManifestCodec::Encode(m) || !WorldManifestCodec::Decode(encoded,doc,readback,why)) {
        report(manifest,"H001","Restore the root, configuration and matching manifest. " + why);
        return;
    }
    std::set<uint64_t> owners;
    for (auto& [id,record] : root.Entities) owners.insert(id);
    if (owners.size()>1024)
        report(manifest,"H003","Always-loaded entities " + std::to_string(owners.size()) +
               ". Review hard references or explicitly keep them resident.",true);
    for (const auto& c : m.Cells) {
        LiveWorldCell cell;
        WorldRecords records;
        auto bytes = content(c.Path);
        if (c.ExpandedBytes > doc.Streaming.RamBudgetBytes || bytes.size()!=c.Bytes ||
            SHA256Hasher::Compute(bytes)!=c.Hash || !WorldCellContainer::Decode(bytes,cell,why) ||
            cell.World!=doc.WorldUUID || cell.Revision!=c.ContentRevision || cell.Roots!=c.Roots ||
            cell.Payload.TileX!=c.Key.Tile.X || cell.Payload.TileZ!=c.Key.Tile.Z || cell.Layer!=c.Key.Layer ||
            cell.Source!=SHA256Hasher::ComputeString(cell.Payload.SceneDeltaText) ||
            cell.Dependencies.size()!=c.Dependencies.size() ||
            !records.Parse(cell.Payload.SceneDeltaText,why)) {
            report(c.Path,"H001","Rebuild the cell and verify ownership, bounds and memory budget. " + why);
            continue;
        }
        for (int axis=0; axis<3; ++axis)
            if (c.Min[axis]!=cell.Min[axis] || c.Max[axis]!=cell.Max[axis]) {
                report(c.Path,"H001","Regenerate the manifest and cell from the same world bounds.");
                break;
            }
        uint64_t remaining = doc.Streaming.RamBudgetBytes-c.ExpandedBytes;
        std::set<std::string> unique;
        for (auto& d : c.Dependencies) {
            if (!unique.insert(d.Path).second || d.Bytes>remaining) {
                report(c.Path,"H001","Repair duplicated or unaffordable dependencies. Check " + d.Path);
                break;
            }
            remaining -= d.Bytes;
        }
        for (size_t i=0; i<c.Dependencies.size(); ++i)
            if (cell.Dependencies[i]!=c.Dependencies[i].Path)
                report(c.Path,"H001","Recook the dependency list for " + cell.Dependencies[i]);
        std::vector<uint64_t> expectedRoots;
        for (auto& [id,record] : records.Entities) {
            if (!owners.insert(id).second) report(c.Path,"H001","Remove duplicate owner for UUID " + std::to_string(id));
            if (!record.Parent) expectedRoots.push_back(id);
        }
        if (expectedRoots!=c.Roots)
            report(c.Path,"H001","Regenerate root ownership from the complete hierarchy.");
        if (c.ExpandedBytes > doc.Streaming.RamBudgetBytes/4 || records.Entities.size() > 4096)
            report(c.Path,"H003","Split the group or raise its budget. Entities " + std::to_string(records.Entities.size()) +
                   ", expanded bytes " + std::to_string(c.ExpandedBytes),true);
        if (c.Key.Layer==uint8_t(BuiltinWorldLayer::SmallProps) && records.Entities.size()>64 &&
            cell.Payload.SceneDeltaText.find("MaxDrawDistance:")==std::string::npos)
            report(c.Path,"H003","Set MaxDrawDistance on " + std::to_string(records.Entities.size()) +
                   " SmallProps or move landmarks to a separate layer.",true);
        const bool listed = std::any_of(c.Dependencies.begin(),c.Dependencies.end(),
            [](auto& d){ return d.Path.ends_with(".kitehlod"); });
        if (cell.HLODAssetPath.empty() && !listed) {
            if (cell.Payload.SceneDeltaText.find("HLODParticipation: Include")!=std::string::npos)
                report(c.Path,"H003","No eligible proxy. Check static ownership, solid opaque color or explicitly exclude.",true);
            continue;
        }
        auto listedFile = [&](const std::string& path) {
            return std::any_of(c.Dependencies.begin(),c.Dependencies.end(),[&](auto& d){
                return d.Path==path && d.Bytes && d.Bytes==content(path).size();
            });
        };
        StaticHLOD p;
        bool valid = listedFile(cell.HLODAssetPath) && StaticHLODContainer::Decode(content(cell.HLODAssetPath),p,why) &&
            p.Path()==cell.HLODAssetPath && p.World==cell.World && p.Layer==cell.Layer &&
            p.X==c.Key.Tile.X && p.Z==c.Key.Tile.Z && p.Coverage==p.CoverageKey() && !p.Members.empty();
        if (valid) {
            for (auto& member : p.Members)
                if (member.Submesh || !records.Entities.contains(member.Entity)) valid = false;
            for (size_t i=0; i<p.Pages.size(); ++i)
                if (!listedFile(p.PagePath(i)) || SHA256Hasher::Compute(content(p.PagePath(i)))!=p.Pages[i]) valid = false;
        }
        const bool required = requireProxies || std::any_of(c.Dependencies.begin(),c.Dependencies.end(),
            [](auto& d){ return d.Required && d.Path.ends_with(".kitehlod"); });
        if (!valid) report(c.Path,"H002","Rebake SHLD coverage and all three atlas pages. " +
            (required ? cell.HLODAssetPath : "Falling back to detail for " + cell.HLODAssetPath),!required);
    }
}

namespace Detail {
bool ValidateWorldSource(const std::string& path, const std::string& text, std::set<uint64_t>& ids,
                         std::vector<CookGraphDiagnostic>& out) {
    if (text.find("WorldPartition:")==text.npos) return false;
    SceneData scene;
    scene.SetPassiveOnlyDocument(true);
    std::string why;
    if (WorldPartitionDocument::BeginLoad(scene,text,&why)) {
        auto* doc = WorldPartitionDocument::Get(scene);
        if (!doc || !doc->Streaming.Enabled) return false;
        WorldBuild build;
        // Mandatory extension availability is verified by composition preflight.
        if (!ids.insert(doc->WorldUUID).second) why = "Duplicate world identity";
        else if (WorldPartitionBuilder::Build(text,build,why,[](auto){return true;})) {
            AssetLinter::ValidateWorldBuild(build,out,true);
            return true;
        }
    }
    out.push_back({Severity::Error,"H001",path,"WorldPartition","source",why + ". Repair the world before cooking.",{path}});
    return true;
}

void ValidateWorldShaders(const AssetLintOptions& options,std::vector<CookGraphDiagnostic>& out) {
    auto dir = options.ShaderDirectory;
    if (dir.empty()) for (auto folder : {"Engine/Resources/Shaders","../../Engine/Resources/Shaders",
                                        "../../../Engine/Resources/Shaders","Resources/Shaders"}) {
        if (std::filesystem::is_directory(folder)) { dir = folder; break; }
    }
    std::vector<M37ShaderAuditIssue> issues;
    const auto& paths = options.PrewarmedShaderVirtualPaths;
    if (!ShaderPrewarmer::AuditM50OpenWorldShaders(dir,issues,paths.empty() ? nullptr : &paths))
        for (auto& issue : issues)
            out.push_back({Severity::Error,"H004",issue.Filename,issue.EntryPoint,issue.ReasonCode,
                           issue.Message,{PathToUtf8(dir)}});
}
}
}
