#include "EditorServicePreamble.hpp"
#include "WorldPreview.hpp"
#include <imgui.h>
#include <Kite/WorldPartitionDocument.hpp>
#include <Kite/WorldPartitionComponents.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/WorldCellContainer.hpp>

struct EditorLayer::PartitionPanel {
    Kite::Editor::WorldPreview Preview;
    size_t Selected = 0;
    int Overlay = 0;
    std::weak_ptr<Kite::Scene> Source;
};

void EditorLayer::ProfileWorldPartition(Kite::ProfilerTelemetryData& telemetry) {
    if (!m_PartitionPanel || !m_PartitionPanel->Preview.Active) return;
    auto& preview = m_PartitionPanel->Preview;
    auto& stream = *preview.Stream();
    auto& plan = stream.Planner();
    auto& w = telemetry.World;
    w.Id = plan.Manifest().Document.WorldUUID;
    w.Cells = plan.Manifest().Cells.size();
    for (auto& cell : plan.Manifest().Cells) {
        w.Groups += cell.Roots.size();
        w.Resident += stream.Ready(cell.Key);
        w.Failures += stream.Status(cell.Key).State == Kite::WorldState::Failed;
    }
    w.Live = preview.Live->GetRegistry().view<Kite::IDComponent>().size();
    w.Pinned = preview.Pinned.size();
    w.Bytes = plan.Bytes();
    w.Reading = plan.ReadingBytes();
    w.Peak = plan.Peak();
    w.Discarded = stream.StaleResults();
    w.PumpMs = preview.PumpMs;
    w.BuildMs = preview.Active->Millis;
}

void EditorLayer::DrawWorldPartition() {
    using namespace Kite;
    if (!m_ShowWorldPartition && !m_PartitionPanel) return;
    if (!m_EditorScene) return;
    if (m_PartitionPanel && m_PartitionPanel->Source.lock() != m_EditorScene) m_PartitionPanel.reset();
    if (!m_ShowWorldPartition && !m_PartitionPanel) return;
    if (!m_PartitionPanel) {
        m_PartitionPanel = std::make_shared<PartitionPanel>();
        m_PartitionPanel->Source = m_EditorScene;
    }
    auto& panel = *m_PartitionPanel;
    auto& preview = panel.Preview;
    auto* doc = WorldPartitionDocument::Get(*m_EditorScene);
    const auto dir = Project::GetActive() ? Project::GetIntermediateDirectory()/"WorldPreview" : std::filesystem::path{};
    if (preview.Pending && preview.Complete()) {
        try {
            if (!doc || dir.empty()) preview.Cancel();
            preview.Finish(SerializeEditorScene(),dir/std::to_string(doc ? doc->WorldUUID : 0));
        } catch (const std::exception& e) { preview.Pending.reset(); preview.Message = e.what(); }
    }
    if (!m_ShowWorldPartition) return;
    ImGui::SetNextWindowSize(ImVec2(490,600),ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("World Partition",&m_ShowWorldPartition)) { ImGui::End(); return; }
    const bool frozen = m_SceneState != SceneState::Edit || WorkFrozen() || dir.empty();
    ImGui::BeginDisabled(frozen || bool(preview.Pending));
    auto apply = [&](const WorldPartitionDocument& changed) {
        if (!changed.Validate(&preview.Message)) return;
        m_SceneHistory.BeginTransaction(*m_EditorScene,"World partition settings",{},EditorPhysics(),&m_SerializerContext);
        if (changed.Apply(*m_EditorScene,&preview.Message)) {
            m_SceneHistory.CommitTransaction(*m_EditorScene,EditorPhysics(),&m_SerializerContext,false);
            doc = WorldPartitionDocument::Get(*m_EditorScene);
            preview.Message = "Rebuild to preview the changed document.";
        } else m_SceneHistory.CancelTransaction();
    };
    if (!doc || !doc->Streaming.Enabled) {
        if (ImGui::Button("Enable World Partition")) {
            WorldPartitionDocument world;
            if (doc) world = *doc;
            else world.WorldUUID = uint64_t(Kite::UUID());
            world.Streaming.Enabled = true;
            apply(world);
        }
    } else {
        ImGui::Text("World %llu", static_cast<unsigned long long>(doc->WorldUUID));
        auto changed = *doc;
        double radii[]{doc->Streaming.StreamInRadiusMeters,doc->Streaming.StreamOutRadiusMeters};
        if (ImGui::InputScalarN("Load / unload (m)",ImGuiDataType_Double,radii,2,nullptr,nullptr,"%.1f",
                ImGuiInputTextFlags_EnterReturnsTrue)) {
            changed.Streaming.StreamInRadiusMeters = radii[0];
            changed.Streaming.StreamOutRadiusMeters = radii[1];
            apply(changed);
        }
        auto selected = m_SceneHierarchyPanel.GetSelectedEntity();
        if (m_SceneState == SceneState::Edit && selected && selected.HasComponent<MeshInstance3D>() &&
            ImGui::TreeNode("Selected mesh")) {
            auto& mesh = selected.GetComponent<MeshInstance3D>();
            int layer = int(mesh.WorldPartitionLayer), mode = int(mesh.HLODParticipation);
            float distance = mesh.MaxDrawDistance, pixels = mesh.MinScreenSizePx;
            bool edit = ImGui::InputInt("Layer ID",&layer,1,10,ImGuiInputTextFlags_EnterReturnsTrue);
            edit |= ImGui::Combo("HLOD",&mode,"Include\0Exclude\0Proxy only\0");
            edit |= ImGui::InputFloat("Maximum distance (m)",&distance,0,0,"%.1f",ImGuiInputTextFlags_EnterReturnsTrue);
            edit |= ImGui::InputFloat("Minimum size (px)",&pixels,0,0,"%.2f",ImGuiInputTextFlags_EnterReturnsTrue);
            if (edit) {
                if (layer<0 || !changed.HasLayer(uint32_t(layer)) || !std::isfinite(distance) || distance<0 ||
                    !std::isfinite(pixels) || pixels<0) preview.Message = "Choose a defined layer and finite nonnegative limits.";
                else {
                    m_SceneHistory.BeginTransaction(*m_EditorScene,"World mesh policy",{},EditorPhysics(),&m_SerializerContext);
                    mesh.WorldPartitionLayer = uint32_t(layer);
                    if (selected.HasComponent<WorldPartitionGroupComponent>())
                        selected.GetComponent<WorldPartitionGroupComponent>().WorldPartitionLayer = uint32_t(layer);
                    mesh.HLODParticipation = HLODParticipationMode(mode);
                    mesh.MaxDrawDistance = distance;
                    mesh.MinScreenSizePx = pixels;
                    m_SceneHistory.CommitTransaction(*m_EditorScene,EditorPhysics(),&m_SerializerContext,false);
                    preview.Message = "Rebuild to preview the changed mesh.";
                }
            }
            ImGui::TreePop();
        }
        bool incremental = ImGui::Button("Build World Partition & HLOD");
        ImGui::SameLine();
        bool full = ImGui::Button("Rebuild all");
        if (incremental || full) {
            try { preview.Start(SerializeEditorScene(),dir/"cache",full); }
            catch (const std::exception& e) { preview.Message = e.what(); }
        }
    }
    ImGui::EndDisabled();
    if (preview.Pending && ImGui::Button("Cancel build")) preview.Cancel();
    if (!preview.Message.empty()) ImGui::TextWrapped("%s",preview.Message.c_str());
    if (preview.Active && doc && preview.Active->Product.Manifest.Document.WorldUUID == doc->WorldUUID) {
        ImGui::SeparatorText("Isolated preview");
        auto& stream = *preview.Stream();
        auto& plan = stream.Planner();
        auto& cells = plan.Manifest().Cells;
        if (!cells.empty()) {
            panel.Selected = std::min(panel.Selected,cells.size()-1);
            if (ImGui::Button("Load All")) preview.LoadAll();
            ImGui::SameLine();
            if (ImGui::Button("Load Selected Region")) preview.Pin(cells[panel.Selected].Key,true);
            if (ImGui::Button("Unload Unpinned")) preview.Streaming = false;
            ImGui::SameLine();
            ImGui::Checkbox("Preview Streaming",&preview.Streaming);
            ImGui::InputScalarN("Source XYZ",ImGuiDataType_Double,&preview.Position.x,3,nullptr,nullptr,"%.1f");
            if (ImGui::TreeNode("Layer overrides")) {
                for (auto& [id,layer] : plan.Layers()) {
                    if (id == 1) continue;
                    bool on = layer.Enabled;
                    if (ImGui::Checkbox(layer.Name.c_str(),&on) && !plan.SetLayers({{id,on}}))
                        preview.Message = "Release the pins on this layer before disabling it.";
                }
                ImGui::TreePop();
            }
            preview.Pump();
            ImGui::Combo("View",&panel.Overlay,"Residency\0Streaming rings\0HLOD products\0");
            auto base = ImGui::GetCursorScreenPos();
            const float width = std::max(100.f,ImGui::GetContentRegionAvail().x);
            const float size = std::min(320.f,width);
            int minX = cells.front().Key.Tile.X, minZ = cells.front().Key.Tile.Z, maxX = minX, maxZ = minZ;
            for (auto& c : cells) {
                minX = std::min(minX,c.Key.Tile.X); maxX = std::max(maxX,c.Key.Tile.X);
                minZ = std::min(minZ,c.Key.Tile.Z); maxZ = std::max(maxZ,c.Key.Tile.Z);
            }
            float step = float(size / (1.0 + std::max(double(maxX)-minX,double(maxZ)-minZ)));
            auto* draw = ImGui::GetWindowDrawList();
            ImGui::InvisibleButton("##worldmap",ImVec2(size,size));
            auto mouse = ImGui::GetMousePos();
            draw->PushClipRect(base,ImVec2(base.x+size,base.y+size),true);
            for (size_t i=0; i<cells.size(); ++i) {
                auto& c = cells[i];
                ImVec2 a(base.x+float(c.Key.Tile.X-double(minX))*step,base.y+float(c.Key.Tile.Z-double(minZ))*step);
                ImVec2 b(a.x+step,a.y+step);
                auto color = stream.Ready(c.Key) ? IM_COL32(35,147,116,255) : IM_COL32(57,69,89,255);
                if (panel.Overlay == 2 && std::any_of(c.Dependencies.begin(),c.Dependencies.end(),
                    [](auto& dep){return dep.Path.ends_with(".kitehlod");})) color = IM_COL32(62,119,210,255);
                draw->AddRectFilled(a,b,color);
                draw->AddRect(a,b,panel.Selected==i ? IM_COL32(255,210,82,255) : IM_COL32(30,34,44,255));
                if (ImGui::IsItemClicked() && mouse.x>=a.x && mouse.x<b.x && mouse.y>=a.y && mouse.y<b.y) panel.Selected=i;
            }
            if (panel.Overlay == 1) {
                auto& cfg = plan.Manifest().Document.Streaming;
                auto origin = ImVec2(base.x+float(preview.Position.x/cfg.CellSizeMeters-minX)*step,
                                     base.y+float(preview.Position.z/cfg.CellSizeMeters-minZ)*step);
                for (auto r : {cfg.StreamInRadiusMeters,cfg.StreamOutRadiusMeters})
                    draw->AddCircle(origin,float(r/cfg.CellSizeMeters)*step,IM_COL32(246,222,120,255),64);
            }
            draw->PopClipRect();
            int selected = int(panel.Selected);
            if (ImGui::SliderInt("Cell",&selected,0,int(cells.size()-1))) panel.Selected = size_t(selected);
            auto& cell = cells[panel.Selected];
            auto status = stream.Status(cell.Key);
            bool pin = preview.Pinned.contains(cell.Key);
            if (ImGui::Checkbox("Pinned",&pin)) preview.Pin(cell.Key,pin);
            ImGui::SameLine();
            ImGui::Text("(%d, %d) layer %u   %zu roots",cell.Key.Tile.X,cell.Key.Tile.Z,unsigned(cell.Key.Layer),cell.Roots.size());
            static const char* states[]{"Absent","Reading","Staged","Activating","Resident","Retiring","Failed"};
            ImGui::Text("%s   Generation %llu   %zu/%zu",states[size_t(status.State)],
                        static_cast<unsigned long long>(status.Generation),status.Prepared,status.Count);
            if (!status.Reason.empty()) ImGui::TextWrapped("%s",status.Reason.c_str());
            if (ImGui::TreeNode("Dependencies")) {
                for (auto& dep : cell.Dependencies) ImGui::TextWrapped("%s  (%llu B)",dep.Path.c_str(),
                    static_cast<unsigned long long>(dep.Bytes));
                ImGui::TreePop();
            }
        }
        ImGui::SeparatorText("Streaming profile");
        ImGui::Text("%zu cells   %zu pins   %.2f MiB reserved",cells.size(),preview.Pinned.size(),plan.Bytes()/1048576.);
        ImGui::Text("Read %.2f MiB   Peak %.2f MiB   Pump %.3f ms",plan.ReadingBytes()/1048576.,plan.Peak()/1048576.,preview.PumpMs);
        ImGui::Text("Build %.1f ms   Cache hits %llu",preview.Active->Millis,static_cast<unsigned long long>(preview.Active->Hits));
    }
    ImGui::End();
}
