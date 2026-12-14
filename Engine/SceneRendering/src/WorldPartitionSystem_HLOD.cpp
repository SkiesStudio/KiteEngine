#include <Kite/WorldHLOD.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/StaticHLODResources.hpp>
#include <Kite/WorldStream.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <atomic>
#include <memory>
#include <unordered_map>

namespace Kite {
namespace {
    struct Receipt final : RenderCoverageReceipt {
        struct Item {
            std::weak_ptr<WorldHLODState> State;
            uint64_t Sequence;
        };
        std::vector<Item> Items;
        void Accept() const override {
            for (auto& item : Items) if (auto state = item.State.lock()) {
                auto old = state->Submitted.load();
                while (old < item.Sequence && !state->Submitted.compare_exchange_weak(old,item.Sequence)) {}
            }
        }
    };

    struct RuntimeProxy final : WorldProxyRuntime {
        enum class Stage : uint8_t { Pending = 0, Decoded = 1, Uploaded = 2, Failed = 3 };
        std::shared_ptr<WorldHLODState> State = std::make_shared<WorldHLODState>();
        StaticHLODResources Resources;
        StaticHLOD Product;
        std::atomic<uint8_t> DecodeState{ static_cast<uint8_t>(Stage::Pending) };
        std::unique_ptr<StaticHLODDecodedPayload> Decoded;
        std::string DecodeError;
        JobHandle DecodeJob;
        ~RuntimeProxy() override {
            if (DecodeJob.IsValid() && !DecodeJob.IsComplete()) {
                DecodeJob.Wait();
            }
        }
        bool StartSync(const WorldProxyInput& input, std::string& error) {
            auto payload = std::make_unique<StaticHLODDecodedPayload>();
            std::array<std::span<const uint8_t>, 3> pages;
            for (size_t i = 0; i < 3; ++i) pages[i] = input.Pages[i];
            {
                KITE_PROFILE_SCOPE_CAT("Scene::Extract::HLODProxyDecode", "Render");
                if (!StaticHLODResources::DecodePayload(input.Mesh, pages, *payload, error)) {
                    DecodeState.store(static_cast<uint8_t>(Stage::Failed), std::memory_order_release);
                    return false;
                }
            }
            {
                KITE_PROFILE_SCOPE_CAT("Scene::Extract::HLODProxyUpload", "Render");
                if (!Resources.UploadDecoded(*payload, error)) {
                    DecodeState.store(static_cast<uint8_t>(Stage::Failed), std::memory_order_release);
                    return false;
                }
            }
            Product = std::move(payload->Product);
            DecodeState.store(static_cast<uint8_t>(Stage::Uploaded), std::memory_order_release);
            return true;
        }
    };

    void Track(Receipt& receipt, const std::shared_ptr<WorldHLODState>& state, bool proxy) {
        receipt.Items.push_back({state,(++state->Sequence << 1) | uint64_t(proxy)});
    }
}

void TrackWorldCoverage(RenderWorld& world, const std::shared_ptr<WorldHLODState>& state, bool proxy) {
    auto receipt = std::make_shared<Receipt>();
    Track(*receipt,state,proxy);
    world.CoverageReceipt = std::move(receipt);
}

void ApplyWorldHLOD(Scene& scene, RenderWorld& world) {
    KITE_PROFILE_SCOPE_CAT("Scene::Extract::WorldHLOD", "Render");
    auto* stream = WorldStream::Get(scene);
    if (!stream || !stream->IsOpen() || world.Meshes.empty() || !RHI::RHIDevice::Get().IsNativeReady()) return;
    const auto& config = stream->Planner().Manifest().Document.Streaming;
    const auto nearEdge = std::min(256.,config.StreamInRadiusMeters * 0.6);
    const auto farEdge = nearEdge * 1.1;
    const auto limit = std::min(2048.,config.StreamOutRadiusMeters);
    struct Group {
        std::shared_ptr<const WorldProxyInput> Data;
        std::map<uint64_t,size_t> Slots;
        bool Duplicate = false;
    };
    std::map<WorldCellKey, Group> groups;
    const auto count = world.Meshes.size();
    for (size_t i=0; i<count; ++i) {
        const auto& item = world.Meshes[i];
        if (item.IsHLODProxy || item.HLODParticipation != HLODParticipationMode::Include) continue;
        uint64_t id = item.StableUUID;
        auto input = stream->ProxyFor(id);
        if (!input) continue;
        auto& group = groups[input->Key];
        group.Data = input;
        if (!group.Slots.emplace(id,i).second) group.Duplicate = true;
    }
    if (groups.empty()) return;
    auto receipt = std::make_shared<Receipt>();
    std::vector<bool> replaced(count,false);
    size_t uploads = 0;
    size_t dispatches = 0;
    for (auto& [key,group] : groups) {
        auto& input = *group.Data;
        if (!input.Runtime) {
            if (dispatches >= 4) continue;
            ++dispatches;
            auto runtime = std::make_shared<RuntimeProxy>();
            if (JobSystem::IsInitialized()) {
                std::vector<uint8_t> meshCopy = input.Mesh;
                std::array<std::vector<uint8_t>, 3> pageCopies = input.Pages;
                std::weak_ptr<RuntimeProxy> weakRuntime = runtime;
                runtime->DecodeJob = JobSystem::Dispatch(
                    [weakRuntime, mesh = std::move(meshCopy), pages = std::move(pageCopies)]() mutable {
                        KITE_PROFILE_SCOPE_CAT("Scene::Extract::HLODProxyDecode", "Render");
                        auto locked = weakRuntime.lock();
                        if (!locked) return;
                        auto payload = std::make_unique<StaticHLODDecodedPayload>();
                        std::array<std::span<const uint8_t>, 3> pageSpans;
                        for (size_t i = 0; i < 3; ++i) pageSpans[i] = pages[i];
                        std::string err;
                        if (StaticHLODResources::DecodePayload(mesh, pageSpans, *payload, err)) {
                            locked->Decoded = std::move(payload);
                            locked->DecodeState.store(static_cast<uint8_t>(RuntimeProxy::Stage::Decoded),
                                                      std::memory_order_release);
                        } else {
                            locked->DecodeError = std::move(err);
                            locked->DecodeState.store(static_cast<uint8_t>(RuntimeProxy::Stage::Failed),
                                                      std::memory_order_release);
                        }
                    });
            } else {
                std::string error;
                if (!runtime->StartSync(input, error)) {
                    KITE_CORE_WARN("Static proxy unavailable. Keeping detail. {0}", error);
                }
            }
            input.Runtime = runtime;
        }
        auto runtime = std::dynamic_pointer_cast<RuntimeProxy>(input.Runtime);
        if (!runtime) continue;
        const auto stage = static_cast<RuntimeProxy::Stage>(
            runtime->DecodeState.load(std::memory_order_acquire));
        if (stage == RuntimeProxy::Stage::Failed || stage == RuntimeProxy::Stage::Pending) continue;
        if (stage == RuntimeProxy::Stage::Decoded) {
            if (uploads >= 1u) continue;
            ++uploads;
            std::string error;
            bool ok = false;
            {
                KITE_PROFILE_SCOPE_CAT("Scene::Extract::HLODProxyUpload", "Render");
                ok = runtime->Decoded && runtime->Resources.UploadDecoded(*runtime->Decoded, error);
            }
            if (ok) {
                runtime->Product = std::move(runtime->Decoded->Product);
                runtime->Decoded.reset();
                runtime->DecodeState.store(static_cast<uint8_t>(RuntimeProxy::Stage::Uploaded),
                                           std::memory_order_release);
            } else {
                runtime->Decoded.reset();
                runtime->DecodeState.store(static_cast<uint8_t>(RuntimeProxy::Stage::Failed),
                                           std::memory_order_release);
                KITE_CORE_WARN("Static proxy unavailable. Keeping detail. {0}", error);
                continue;
            }
        }
        auto& p = runtime->Product;
        bool complete = !group.Duplicate;
        uint32_t mask = 0;
        bool haveMask = false;
        for (auto m : p.Members) {
            auto it = group.Slots.find(m.Entity);
            if (m.Submesh || it == group.Slots.end()) { complete = false; break; }
            auto& item = world.Meshes[it->second];
            if (!haveMask) { mask = item.CandidateViewMask; haveMask = true; }
            if (mask != item.CandidateViewMask || item.SubmeshMaterialCount) { complete = false; break; }
        }
        const auto pos = world.Camera.WorldPositionD - p.Origin;
        const double distance = glm::length(pos - glm::clamp(pos,glm::dvec3(p.Min),glm::dvec3(p.Max)));
        bool use = complete && runtime->State->Select(distance,nearEdge,farEdge,limit,
                                                       runtime->Resources.Ready(),true);
        if (use) {
            const auto& first = world.Meshes[group.Slots.at(p.Members.front().Entity)];
            glm::mat4 transform(1);
            transform[3] = glm::vec4(glm::vec3(p.Origin - world.ViewOriginD),1);
            use = runtime->Resources.Append(world,first.EntityID,first.StableUUID,transform);
            if (use) world.Meshes.back().CandidateViewMask = mask;
        }
        for (auto member : p.Members) {
            auto it = group.Slots.find(member.Entity);
            if (it == group.Slots.end()) continue;
            if (use) replaced[it->second] = true;
            else if (runtime->State->Proxy()) {
                auto& mesh = world.Meshes[it->second];
                mesh.HasMotionHistory = false;
                mesh.PrevWorldTransform = mesh.WorldTransform;
            }
        }
        Track(*receipt,runtime->State,use);
    }
    // Compact the original array before any pass creates per-view lists. The
    // appended proxy records, native views and materials belong to this frame.
    size_t write = 0;
    for (size_t i=0; i<world.Meshes.size(); ++i) {
        if (i < count && replaced[i]) continue;
        if (write != i) world.Meshes[write] = std::move(world.Meshes[i]);
        ++write;
    }
    world.Meshes.resize(write);
    if (!receipt->Items.empty()) world.CoverageReceipt = std::move(receipt);
}
}
