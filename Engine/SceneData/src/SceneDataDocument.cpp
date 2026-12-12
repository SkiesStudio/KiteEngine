#include <Kite/SceneDataDocument.hpp>
#include <Kite/WorldPartitionDocument.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <sstream>
#include <iomanip>
#include <stdexcept>

namespace Kite {
namespace {
    bool IsLevel0StructuralSection(std::string_view section) {
        return section == "TagComponent" ||
               section == "TransformComponent" ||
               section == "HierarchyComponent" ||
               section == "SimulationPolicyComponent";
    }
}
    bool SceneDataDocument::Deserialize(const std::string& text, SceneData& scene) {
        if (text.find("Entities:") == std::string::npos ||
            !WorldPartitionDocument::BeginLoad(scene, text)) return false;
        Entity current;
        std::string section, line;
        std::vector<std::string> sectionLines;
        struct Link { Entity Child; uint64_t Parent = 0; bool InheritTransform = true; bool InheritScale = true; };
        std::vector<Link> links;
        auto& registry = scene.GetRegistry();

        const auto flush = [&] {
            if (!current || section.empty()) {
                sectionLines.clear();
                return;
            }
            if (!IsLevel0StructuralSection(section)) {
                scene.StorePassiveSection(current, section, sectionLines);
                sectionLines.clear();
                return;
            }

            const auto codecReg = ComponentCodecRegistry::Get().FindCodec(section);
            if (!codecReg || !codecReg->Codec || !codecReg->Codec->SupportsPropertyTree()) {
                sectionLines.clear();
                return;
            }

            ComponentPropertyTree tree;
            if (!codecReg->Codec->ReadYamlLines(sectionLines, tree)) {
                throw std::invalid_argument("Invalid " + section);
            }
            if (section == "TransformComponent") {
                for (const auto& rawLine : sectionLines) {
                    std::string k, v;
                    if (!CodecYaml::TrySplitKeyValue(rawLine, k, v)) continue;
                    if ((k == "Translation" || k == "Scale") && !tree.Properties.contains(k)) throw std::invalid_argument("Invalid transform");
                    if (k == "Rotation" && !tree.Properties.contains(k)) throw std::invalid_argument("Invalid transform");
                }
            }
            if (section == "HierarchyComponent") {
                const auto pIt = tree.Properties.find("ParentUUID");
                const auto tIt = tree.Properties.find("InheritTransform");
                const auto sIt = tree.Properties.find("InheritScale");
                const uint64_t parentId = pIt != tree.Properties.end() ? pIt->second.AsUInt64(0) : 0ull;
                const bool inheritT = tIt != tree.Properties.end() ? tIt->second.AsBool(true) : true;
                const bool inheritS = sIt != tree.Properties.end() ? sIt->second.AsBool(true) : true;
                if (pIt != tree.Properties.end()) {
                    links.push_back({ current, parentId, inheritT, inheritS });
                }
            }

            ComponentReadContext readCtx{ registry, static_cast<entt::entity>(current), nullptr, false, nullptr };
            if (!codecReg->Codec->ReadPropertyTree(readCtx, tree)) {
                throw std::invalid_argument("Invalid " + section);
            }
            sectionLines.clear();
        };
        try {
            std::istringstream input(text);
            while (std::getline(input, line)) {
                const auto trimmed = CodecYaml::Trim(line);
                if (line.find_first_not_of(" \t") == 2 && trimmed.starts_with("- Entity:")) {
                    flush();
                    const auto id = std::stoull(trimmed.substr(9));
                    if (!id || scene.GetEntityByUUID(UUID(id))) throw std::invalid_argument("Invalid entity UUID");
                    current = scene.CreateEntityWithUUID(UUID(id));
                    section.clear();
                } else if (current && line.starts_with("    ") && !line.starts_with("     ") && trimmed.ends_with(':')) {
                    flush();
                    section = trimmed.substr(0, trimmed.size() - 1);
                } else if (current && !section.empty()) {
                    sectionLines.push_back(line);
                }
            }
            flush();
            for (auto& link : links) {
                link.Child.SetParent(scene.GetEntityByUUID(UUID(link.Parent)), false);
                if (link.Child && link.Child.HasComponent<HierarchyComponent>()) {
                    auto& h = link.Child.GetComponent<HierarchyComponent>();
                    h.InheritTransform = link.InheritTransform;
                    h.InheritScale = link.InheritScale;
                }
            }
            scene.UpdateWorldTransforms();
            return true;
        } catch (const std::exception&) {
            scene.Clear();
            return false;
        }
    }

    std::string SceneDataDocument::Serialize(const SceneData& scene) {
        std::ostringstream out;
        out << std::setprecision(9) << "# Kite Scene Definition File\nScene: Untitled\n";
        WorldPartitionDocument::WriteHeader(scene, out);
        out << "Entities:\n";
        const auto& registry = scene.GetRegistry();
        auto& codecs = ComponentCodecRegistry::Get();
        const auto tagCodec = codecs.FindCodec("TagComponent");
        const auto transformCodec = codecs.FindCodec("TransformComponent");
        const auto hierarchyCodec = codecs.FindCodec("HierarchyComponent");
        const auto policyCodec = codecs.FindCodec("SimulationPolicyComponent");

        for (auto entity : registry.view<IDComponent, TagComponent, TransformComponent, HierarchyComponent>()) {
            out << "  - Entity: " << uint64_t(registry.get<IDComponent>(entity).ID) << '\n';
            ComponentWriteContext writeCtx{ registry, entity, nullptr, false };
            for (const auto& reg : { tagCodec, transformCodec, hierarchyCodec, policyCodec }) {
                if (!reg || !reg->Codec || !reg->Codec->SupportsPropertyTree() ||
                    !reg->Codec->HasComponent(registry, entity)) continue;
                ComponentPropertyTree tree;
                tree.ComponentName = std::string(reg->Codec->GetComponentName());
                if (!reg->Codec->WritePropertyTree(writeCtx, tree)) return {};
                if (!reg->Codec->WriteYamlSection(writeCtx, tree, out)) return {};
            }
            if (registry.all_of<PassiveExtensionComponent>(entity)) {
                for (const auto& section : registry.get<PassiveExtensionComponent>(entity).Sections) {
                    out << "    " << section.SectionName << ":\n";
                    for (const auto& raw : section.Lines) out << raw << '\n';
                }
            }
            if (!scene.SerializeExtensions(Entity{entity, const_cast<SceneData*>(&scene)}, out)) return {};
        }
        return out.str();
    }
}
