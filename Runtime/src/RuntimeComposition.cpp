#include "RuntimeComposition.hpp"
#include <stdexcept>
#include <Axle/SceneDataDocument.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/ComponentCodec.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/PrefabSerializer.hpp>
#include <Axle/PrefabComposer.hpp>
#include <Axle/SceneUISystem.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <algorithm>
#include <sstream>
#include <Axle/ScriptComponents.hpp>
namespace Axle {
void ValidateCompiledRuntimeContent(const std::filesystem::path& assets) {
    std::vector<std::filesystem::path> documents;
    if (const auto* package = FileSystem::GetMountedPackage()) {
        for (const auto& [name, entry] : package->GetEntries()) documents.push_back(assets / PathFromUtf8(name));
    } else {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(assets)) if (entry.is_regular_file()) documents.push_back(entry.path());
    }
    for (const auto& path : documents) {
        auto extension = PathToUtf8(path.extension());
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
        if (extension != ".axlescene" && extension != ".axleasset") continue;
        const auto text = FileSystem::ReadTextFile(path);
        std::string error;
        if (text.find("AxlePlugin_") != std::string::npos && !ValidatePluginAssetDocument(path, error)) throw std::runtime_error(error);
        if (extension == ".axleasset") {
            if (!PrefabSerializer::IsPrefabSource(text)) continue;
            PrefabDocument doc = PrefabSerializer::LoadPrefabDocumentFromString(text, path);
            if (!doc.IsValid) throw std::runtime_error("Invalid cooked prefab document");
            doc.SourcePath = path;
            ComposedPrefabResult composed;
            if (!PrefabComposer::ComposeDocument(doc, composed)) {
                throw std::runtime_error("Invalid cooked prefab composition: " + composed.ErrorMessage);
            }
            std::function<void(const PrefabNode&)> validateNodeScripts = [&](const PrefabNode& node) {
                if (const auto* stackTree = node.FindComponent("ScriptStackComponent")) {
                    for (const auto& [propPath, propVal] : stackTree->Properties) {
                        if (!propPath.starts_with("Slots[") || !propPath.ends_with(".ScriptName")) continue;
                        const std::string& name = propVal.AsString();
                        if (!name.empty() && !ScriptRegistry::Has(name)) {
                            throw std::runtime_error("Required project script is absent from the compiled player: " + name);
                        }
                    }
                }
                for (const auto& child : node.Children) validateNodeScripts(child);
            };
            validateNodeScripts(composed.ComposedDocument.RootNode);
            continue;
        }
        SceneData document;
        if (!SceneDataDocument::Deserialize(text, document)) throw std::runtime_error("Invalid cooked scene document");
        const auto picCodecReg = ComponentCodecRegistry::Get().FindCodec("PrefabInstanceComponent");
        for (auto entity : document.GetRegistry().view<PassiveExtensionComponent>())
            for (const auto& section : document.GetRegistry().get<PassiveExtensionComponent>(entity).Sections) {
                if (section.SectionName == "ScriptStackComponent") {
                    for (const auto& line : section.Lines) {
                        const auto first = line.find_first_not_of(" \t\r\n");
                        if (first == std::string::npos || line.compare(first, 11, "ScriptName:") != 0) continue;
                        const auto begin = line.find_first_not_of(" \t", first + 11);
                        if (begin == std::string::npos) continue;
                        const auto name = line.substr(begin, line.find_last_not_of(" \t\r\n") - begin + 1);
                        if (!name.empty() && !ScriptRegistry::Has(name)) throw std::runtime_error("Required project script is absent from the compiled player: " + name);
                    }
                } else if (section.SectionName == "PrefabInstanceComponent" && picCodecReg && picCodecReg->Codec) {
                    ComponentPropertyTree picTree;
                    if (picCodecReg->Codec->ReadYamlLines(section.Lines, picTree)) {
                        for (const auto& [k, v] : picTree.Properties) {
                            if (k.starts_with("ComponentOverrides[") && k.find("].Prop.Slots[") != std::string::npos && k.ends_with(".ScriptName")) {
                                const std::string& name = v.AsString();
                                if (!name.empty() && !ScriptRegistry::Has(name)) {
                                    throw std::runtime_error("Required project script is absent from the compiled player: " + name);
                                }
                            }
                            if (k.starts_with("PropertyOverrides[") && k.ends_with("].ComponentName") && v.AsString() == "ScriptStackComponent") {
                                const std::string prefix = k.substr(0, k.size() - 13);
                                const auto pIt = picTree.Properties.find(prefix + "PropertyPath");
                                const auto vIt = picTree.Properties.find(prefix + "Value");
                                const auto rIt = picTree.Properties.find(prefix + "Remove");
                                const bool removed = (rIt != picTree.Properties.end() && rIt->second.AsBool(false));
                                if (!removed && pIt != picTree.Properties.end() && vIt != picTree.Properties.end() &&
                                    pIt->second.AsString().starts_with("Slots[") && pIt->second.AsString().ends_with(".ScriptName")) {
                                    const std::string& name = vIt->second.AsString();
                                    if (!name.empty() && !ScriptRegistry::Has(name)) {
                                        throw std::runtime_error("Required project script is absent from the compiled player: " + name);
                                    }
                                }
                            }
                        }
                    }
                }
            }
    }
    std::string uiErr;
    if (!SceneUISystem::ValidateProjectCanvasAssets(assets, uiErr)) {
        throw std::runtime_error(uiErr);
    }
}
RuntimeComposition::RuntimeComposition() {
    std::string error;
    if (!m_Services.Bind(error)) throw std::runtime_error(error);
    try {
        RegisterRuntimeModules(m_Registry, m_Services, m_Modules);
        m_Services.RehydrateScenes();
    } catch (...) {
        while (!m_Modules.empty()) { m_Modules.back()->AbortStartup(); m_Modules.pop_back(); }
        m_Services.Stop();
        throw;
    }
}
RuntimeComposition::~RuntimeComposition() {
    m_Services.Quiesce();
    while (!m_Modules.empty()) { m_Modules.back()->Stop(); m_Modules.pop_back(); }
    m_Services.Stop();
    PluginRuntime::NativePlugin::CollectRetiredModules();
}
}
