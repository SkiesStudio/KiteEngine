#include "WorldProxyBuilder.hpp"
#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/BuiltinMeshSource.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <algorithm>

namespace Kite {
namespace {
    // Only explicitly authored, immutable single-mesh records are eligible.
    // Unknown behavior, attached gameplay, or a material graph retains detail.
    bool Eligible(const WorldRecord& record) {
        std::string_view text = record.Text;
        if (record.Parent || text.find("      HLODParticipation:") == text.npos) return false;
        while (!text.empty()) {
            auto end = text.find('\n');
            auto line = text.substr(0,end);
            text.remove_prefix(end == text.npos ? text.size() : end + 1);
            if (!line.starts_with("    ") || line.starts_with("     ")) continue;
            if (line != "    TagComponent:" && line != "    TransformComponent:" &&
                line != "    MeshInstance3D:" && line != "    MeshComponent:" &&
                line != "    WorldPartitionGroupComponent:" && line != "    HierarchyComponent:" &&
                line != "    EntityStateComponent:" && line != "    LayerComponent:") return false;
        }
        return true;
    }

    bool Populate(const KiteMeshSource& mesh, HLODSource& s) {
        if (mesh.Indices.empty() || mesh.Indices.size()%3 || mesh.Vertices.empty()) return false;
        const bool explicitNormals = mesh.Normals.size() == mesh.Vertices.size();
        s.Vertices.resize(mesh.Vertices.size());
        s.Indices = mesh.Indices;
        for (auto index : s.Indices) if (index >= s.Vertices.size()) return false;
        for (size_t i=0; i<s.Vertices.size(); ++i) {
            auto& v = s.Vertices[i];
            v.Position = mesh.Vertices[i];
            v.Normal = explicitNormals ? mesh.Normals[i] : glm::vec3(0);
            if (mesh.UVs.size() == mesh.Vertices.size()) v.UV = mesh.UVs[i];
        }
        if (!explicitNormals) for (size_t i = 0; i < s.Indices.size(); i+=3) {
            auto a=s.Indices[i], b=s.Indices[i+1], c=s.Indices[i+2];
            auto normal = glm::cross(mesh.Vertices[b]-mesh.Vertices[a],mesh.Vertices[c]-mesh.Vertices[a]);
            for (auto j : {a,b,c}) s.Vertices[j].Normal += normal;
        }
        for (auto& v : s.Vertices) {
            if (!(glm::length(v.Normal) > 0)) return false;
            v.Normal = glm::normalize(v.Normal);
            auto axis = std::abs(v.Normal.y) < 0.9f ? glm::vec3(0,1,0) : glm::vec3(0,0,1);
            v.Tangent = glm::vec4(glm::normalize(glm::cross(axis,v.Normal)),1);
        }
        return true;
    }
}

bool BuildWorldProxy(SceneData& scene, const WorldRecords& records, WorldCellSpec& spec, LiveWorldCell& cell,
                     WorldBuild& build, DerivedCacheStore* cache, std::string& error) {
    const auto& doc = build.Manifest.Document;
    for (auto& layer : doc.Layers) if (layer.Id == spec.Key.Layer && layer.SavePolicy == WorldSavePolicy::Persistent)
        return true;
    WorldRecords eligible;
    eligible.Header = records.Header;
    for (auto& [id,record] : records.Entities) if (Eligible(record)) eligible.Entities.emplace(id,record);
    for (auto& [id,record] : records.Entities) if (record.Parent) eligible.Entities.erase(record.Parent);
    if (eligible.Entities.empty()) return true;
    HLODBakeRequest request;
    request.World = cell.World;
    request.X = spec.Key.Tile.X; request.Z = spec.Key.Tile.Z; request.Layer = spec.Key.Layer;
    request.Origin = {request.X * doc.Streaming.CellSizeMeters,0,request.Z * doc.Streaming.CellSizeMeters};
    request.SwitchMeters = float(std::min(256.,doc.Streaming.StreamInRadiusMeters * 0.6));
    for (auto& [id,record] : eligible.Entities) {
        auto e = scene.GetEntityByUUID(UUID(id));
        if (!e || !e.HasComponent<TransformComponent>()) continue;
        const auto* sections = scene.GetPassiveSections(e);
        if (!sections) continue;
        std::map<std::string,std::string> fields;
        bool skip = false;
        for (auto& sec : *sections) {
            for (auto& line : sec.Lines) {
                std::string key, raw;
                if (!CodecYaml::TrySplitKeyValue(line,key,raw)) continue;
                auto value = CodecYaml::UnescapeQuotedString(raw);
                if (sec.SectionName == "WorldPartitionGroupComponent" && key == "SavePolicy" &&
                    value != "ResetOnUnload" && value != "0") skip = true;
                if (sec.SectionName == "MeshInstance3D" || sec.SectionName == "MeshComponent")
                    if (!fields.emplace(key,value).second) skip = true;
            }
        }
        auto differs = [&](const char* name, const char* expected) {
            return fields.contains(name) && fields.at(name) != expected;
        };
        if (skip || (fields["HLODParticipation"] != "Include" && fields["HLODParticipation"] != "0") ||
            fields["PatternMode"] != "3" || differs("MaxWPOExtent","0") || differs("MinScreenSizePx","0") ||
            differs("MaxDrawDistance","0") || differs("LightChannelMask","4294967295") ||
            (differs("RTParticipation","Default") && differs("RTParticipation","0")) ||
            differs("CastRTShadows","true") || differs("VisibleInRTReflections","true") ||
            differs("ReceiveDecals","true") || differs("DecalReceiverMask","4294967295")) continue;
        glm::vec4 color(0.88f,0.89f,0.92f,1);
        if ((fields.contains("Color1") && !CodecYaml::ParseVec4(fields.at("Color1"),color)) || color.a != 1) continue;
        const auto& path = fields["AssetPath"];
        std::shared_ptr<const KiteMeshSource> geometry;
        if (auto builtin = ParseBuiltinMesh(path)) geometry = BuildBuiltinMeshSourceCPU(*builtin);
        else {
            auto asset = AssetSerializer::LoadMesh(FileSystem::ResolveAssetPath(PathFromUtf8(path)));
            if (asset.Success) geometry = std::make_shared<KiteMeshSource>(std::move(asset.SourceData));
        }
        // Optional synthesis is bounded. The ordinary graph validates source dependencies.
        if (!geometry) continue;
        HLODSource src;
        src.Member = {id,0};
        src.Surface = HLODSurface::Opaque;
        auto& tr = e.GetComponent<TransformComponent>();
        src.Model = glm::dmat4(tr.GetLocalTransform());
        src.Model[3] = glm::dvec4(tr.GetLocalTranslationD(),1);
        src.LinearColor = glm::vec3(color);
        if (!Populate(*geometry,src)) continue;
        request.Sources.push_back(std::move(src));
        // A single page fits 256 surfaces. Uncovered records stay on the detail path.
        if (request.Sources.size()==256) break;
    }
    if (request.Sources.empty()) return true;
    HLODBakeResult result;
    if (!StaticMeshHLODBaker::Bake(request,result,error,cache)) return false;
    cell.HLODAssetPath = result.Proxy.Path();
    for (auto& [path,bytes] : result.Files) {
        spec.Dependencies.push_back({path,uint64_t(bytes.size()),false});
        auto [it,inserted] = build.Files.try_emplace(path,std::move(bytes));
        if (!inserted && it->second != bytes) { error = "Conflicting HLOD product"; return false; }
    }
    return true;
}
}
