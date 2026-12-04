#include <Kite/TerrainAsset.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <sstream>
#include <iomanip>

namespace Kite {

    std::string TerrainAsset::Serialize(const TerrainAsset& asset) {
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << "Terrain {\n";
        ss << "    name: " << AssetDSL::QuoteString(asset.Name.empty() ? "Terrain" : asset.Name) << "\n";
        ss << "    size: [" << std::fixed << std::setprecision(1) << asset.Size.x << ", " << asset.Size.y << "]\n";
        ss << "    heightScale: " << std::fixed << std::setprecision(1) << asset.HeightScale << "\n";
        ss << "    resolutionX: " << asset.ResolutionX << "\n";
        ss << "    resolutionZ: " << asset.ResolutionZ << "\n";
        ss << "    chunkSize: " << asset.ChunkSize << "\n";
        ss << "    spacing: " << std::setprecision(4) << asset.Spacing << "\n";
        ss << "    minHeight: " << std::setprecision(2) << asset.MinHeight << "\n";
        ss << "    maxHeight: " << std::setprecision(2) << asset.MaxHeight << "\n";
        if (!asset.Heightmap.empty()) {
            ss << "    heightmap: " << AssetDSL::QuoteString(asset.Heightmap) << "\n";
        }
        if (!asset.DataPath.empty()) {
            ss << "    dataPath: " << AssetDSL::QuoteString(asset.DataPath) << "\n";
        }
        if (!asset.MaterialPath.empty()) {
            ss << "    materialPath: " << AssetDSL::QuoteString(asset.MaterialPath) << "\n";
        }
        if (!asset.Layers.empty()) {
            ss << "\n    layers: [\n";
            for (size_t i = 0; i < asset.Layers.size(); ++i) {
                ss << "        " << AssetDSL::QuoteString(asset.Layers[i]) << (i + 1 < asset.Layers.size() ? "," : "") << "\n";
            }
            ss << "    ]\n";
        }
        for (const auto& layer : asset.LayerDescs) {
            ss << "\n    Layer {\n";
            ss << "        name: " << AssetDSL::QuoteString(layer.Name) << "\n";
            if (!layer.AlbedoPath.empty()) ss << "        albedo: " << AssetDSL::QuoteString(layer.AlbedoPath) << "\n";
            if (!layer.NormalPath.empty()) ss << "        normal: " << AssetDSL::QuoteString(layer.NormalPath) << "\n";
            if (!layer.ORMPath.empty()) ss << "        orm: " << AssetDSL::QuoteString(layer.ORMPath) << "\n";
            ss << "        tilingScale: " << std::setprecision(4) << layer.TilingScale << "\n";
            ss << "        roughnessScale: " << layer.RoughnessScale << "\n";
            ss << "        metallicScale: " << layer.MetallicScale << "\n";
            ss << "        surfaceTag: " << AssetDSL::QuoteString(layer.SurfaceTag) << "\n";
            ss << "        groundAlbedoRGB: [" << layer.GroundAlbedoRGB.r << ", "
               << layer.GroundAlbedoRGB.g << ", " << layer.GroundAlbedoRGB.b << "]\n";
            ss << "        slopeMinDeg: " << std::setprecision(2) << layer.SlopeMinDeg << "\n";
            ss << "        slopeMaxDeg: " << layer.SlopeMaxDeg << "\n";
            ss << "        heightMin: " << layer.HeightMin << "\n";
            ss << "        heightMax: " << layer.HeightMax << "\n";
            ss << "    }\n";
        }
        ss << "}\n";
        return ss.str();
    }

    bool TerrainAsset::Deserialize(std::string_view source, TerrainAsset& outAsset) {
        AssetDocument doc;
        std::string err;
        if (!AssetDSL::ParseSource(source, doc, &err) || !doc.IsValid() || !doc.Root) {
            KITE_ERROR("TerrainAsset: Failed to parse .kiteasset: {0}", err);
            return false;
        }

        if (doc.Kind != AssetKind::Terrain && doc.Root->Type != "Terrain") {
            KITE_ERROR("TerrainAsset: Root block is not 'Terrain' (found '{0}')", doc.Root->Type);
            return false;
        }

        outAsset = TerrainAsset{};
        outAsset.Name = doc.Root->GetString("name", "NewTerrain");
        if (doc.Root->HasProperty("size")) {
            outAsset.Size = doc.Root->GetVec2("size", glm::vec2(1024.0f, 1024.0f));
        }
        outAsset.HeightScale = doc.Root->GetFloat("heightScale", 60.0f);
        outAsset.Heightmap = doc.Root->GetString("heightmap", "");
        outAsset.DataPath = doc.Root->GetString("dataPath", "");
        outAsset.MaterialPath = doc.Root->GetString("materialPath", "");
        outAsset.ResolutionX = doc.Root->GetUInt("resolutionX", 65u);
        outAsset.ResolutionZ = doc.Root->GetUInt("resolutionZ", 65u);
        outAsset.ChunkSize = doc.Root->GetUInt("chunkSize", 33u);
        outAsset.Spacing = doc.Root->GetFloat("spacing", 1.0f);
        outAsset.MinHeight = doc.Root->GetFloat("minHeight", 0.0f);
        outAsset.MaxHeight = doc.Root->GetFloat("maxHeight", outAsset.MinHeight + outAsset.HeightScale);
        if (doc.Root->HasProperty("layers")) {
            outAsset.Layers = doc.Root->GetProperty("layers")->AsStringArray();
        }
        for (const auto& child : doc.Root->Children) {
            if (!child || child->Type != "Layer") continue;
            TerrainLayerDesc layer{};
            layer.Name = child->GetString("name", "Layer");
            layer.AlbedoPath = child->GetString("albedo", "");
            layer.NormalPath = child->GetString("normal", "");
            layer.ORMPath = child->GetString("orm", "");
            layer.TilingScale = child->GetFloat("tilingScale", 0.25f);
            layer.RoughnessScale = child->GetFloat("roughnessScale", 1.0f);
            layer.MetallicScale = child->GetFloat("metallicScale", 0.0f);
            layer.SurfaceTag = child->GetString("surfaceTag", "default");
            layer.GroundAlbedoRGB = child->GetVec3("groundAlbedoRGB", glm::vec3(0.5f, 0.5f, 0.5f));
            layer.SlopeMinDeg = child->GetFloat("slopeMinDeg", 0.0f);
            layer.SlopeMaxDeg = child->GetFloat("slopeMaxDeg", 90.0f);
            layer.HeightMin = child->GetFloat("heightMin", -10000.0f);
            layer.HeightMax = child->GetFloat("heightMax", 10000.0f);
            outAsset.LayerDescs.push_back(std::move(layer));
        }
        return true;
    }

    bool TerrainAsset::Save(const std::filesystem::path& filepath, const TerrainAsset& asset) {
        std::string content = Serialize(asset);
        return FileSystem::WriteIdentifiedTextFile(filepath, content);
    }

    bool TerrainAsset::Load(const std::filesystem::path& filepath, TerrainAsset& outAsset) {
        std::filesystem::path actualPath = filepath;
        if (!FileSystem::Exists(actualPath)) {
            if (actualPath.extension() == ".terrain") {
                actualPath.replace_extension(".kiteasset");
            }
        }
        std::string content = FileSystem::ReadTextFile(actualPath);
        if (content.empty()) {
            KITE_ERROR("TerrainAsset: Failed to read file: '{0}'", filepath.string());
            return false;
        }
        if (outAsset.Name.empty() || outAsset.Name == "NewTerrain") {
            outAsset.Name = actualPath.stem().string();
        }
        return Deserialize(content, outAsset);
    }

} // namespace Kite
