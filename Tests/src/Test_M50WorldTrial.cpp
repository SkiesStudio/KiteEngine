#include <Kite/Window.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/WorldStream.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/Path.hpp>
#include <Kite/FileSystem.hpp>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {
using namespace Kite;
using namespace Kite::RHI;
using Clock = std::chrono::steady_clock;
using Path = std::filesystem::path;
double Ms(Clock::time_point start) { return std::chrono::duration<double,std::milli>(Clock::now()-start).count(); }
void Require(bool test,const std::string& error) {
    if (!test) throw std::runtime_error(error);
}

struct Trial {
    Path Output;
    std::string API;
    int Warmup, Frames, Number;
    Trial(int argc, char** argv) {
        std::map<std::string,std::string> options;
        for (int i=1; i<argc; ++i) {
            std::string key = argv[i];
            if (key=="--gpu" || key=="--no-validation") {
                Require(options.emplace(key,"yes").second,"duplicate option " + key);
                continue;
            }
            Require(i+1<argc && options.emplace(key,argv[i+1]).second,"invalid option " + key);
            ++i;
        }
        Require(options.size()==10 && options.at("--gpu")=="yes" && options.at("--no-validation")=="yes" &&
                options.at("--profile")=="desktop-1080p" && options.at("--objects")=="1000000" &&
                options.at("--grid")=="16","expected desktop-1080p, one million objects, 16x16 and --no-validation");
        API = options.at("--backend");
        Require(API=="d3d12" || API=="vulkan","unsupported backend");
        Output = PathFromUtf8(options.at("--output"));
        auto number = [&](const std::string& key,int lo,int hi) {
            const auto& s = options.at(key);
            int value = 0;
            auto end = s.data()+s.size();
            auto r = std::from_chars(s.data(),end,value);
            Require(r.ec==std::errc{} && r.ptr==end && value>=lo && value<=hi,"invalid " + key);
            return value;
        };
        Warmup = number("--warmup",120,100000);
        Frames = number("--frames",1000,100000);
        Number = number("--trial",1,3);
        Require(!Output.empty() && !std::filesystem::exists(Output/"frames.csv"),"choose a fresh trial directory");
        std::filesystem::create_directories(Output);
    }
};

struct Districts {
    WorldManifest Manifest;
    Path Dir;
    std::array<int,4> Histogram{};

    Path FixturePath(const std::string& name) const {
        // Virtual SHLD paths contain two 64-character digests. A deep Windows
        // checkout also needs room for the atomic writer's temporary suffix.
        if (name.ends_with(".kitecell")) return Dir/PathFromUtf8(name);
        return Dir/"objects"/SHA256Hasher::ComputeString(name).ToHex();
    }
    // Each tile contains a street of repeated props, independent buildings,
    // two opaque proxy members and small scene hierarchies of up to 64 objects.
    explicit Districts(const Path& dir) : Dir(dir) {
        std::filesystem::create_directories(Dir);
        std::ofstream index(Dir/"cells.csv");
        index << "x,z,first_uuid,count,sha256\n";
        uint64_t id = 1;
        for (int i=0; i<256; ++i) {
            int x = i/16, z = i%16, n = 3906+(i<64);
            std::ostringstream text;
            text.imbue(std::locale::classic());
            text << "Scene: Street\nWorldPartition:\n  Version: 1\n  WorldUUID: 88\n  Enabled: true\n"
                    "  StreamInRadiusMeters: 128\n  StreamOutRadiusMeters: 180\nEntities:\n";
            auto first = id;
            for (int j=0; j<n; ++j,++id) {
                int kind = j<2 ? 0 : j<64 ? 1 : j%4==0 ? 2 : 3;
                ++Histogram[kind];
                const int col = j%64, row = j/64;
                const int px = j<2 ? 126+j*4 : col*4+1;
                const int pz = j<2 ? 32 : 2+row*4;
                const bool child = j>=64 && col!=0;
                const int height = kind==1 ? 12+(j*17)%60 : 1;
                text << "  - Entity: " << id << "\n    TransformComponent:\n      Translation: ["
                     << (child ? 4*col : 256*x+px) << ", " << (child ? 0 : height/2) << ", "
                     << (child ? 0 : 256*z+pz) << "]\n";
                if (kind==1) text << "      Scale: [3, " << height << ", 3]\n";
                if (kind==2 && child) text << "      Scale: [0.25, 0.25, 0.25]\n";
                if (child) text << "    HierarchyComponent:\n      ParentUUID: " << id-col << "\n";
                text << "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n";
                if (!kind && i==0) text << "      HLODParticipation: Include\n";
                if (kind==2) text << "      MaxDrawDistance: 64\n";
            }
            WorldBuild built;
            std::string why;
            Require(WorldPartitionBuilder::Build(text.str(),built,why),why);
            Require(built.Manifest.Cells.size()==1 && built.Manifest.Cells[0].Key.Tile==WorldTileCoord{x,z},
                    "incorrect cell ownership");
            if (!i) Manifest.Document = built.Manifest.Document;
            auto& cell = built.Manifest.Cells[0];
            index << x << ',' << z << ',' << first << ',' << n << ',' << cell.Hash.ToHex() << '\n';
            for (auto& [name,data] : built.Files) {
                if (name.ends_with(".kiteworld")) continue;
                auto path = FixturePath(name);
                std::filesystem::create_directories(path.parent_path());
                Require(FileSystem::WriteBinaryFileAtomically(path,data.data(),data.size(),&why),why);
            }
            Manifest.Cells.push_back(std::move(cell));
            if ((i+1)%16==0) std::cout << "[M50] cooked " << i+1 << "/256 cells" << std::endl;
        }
        Manifest.Revision = 1;
        Require(id==1000001 && index.good(),"fixture inventory");
        Require(FileSystem::WriteTextFileAtomically(Dir/"manifest.kiteworld",WorldManifestCodec::Encode(Manifest)),
                "write manifest");
    }

    WorldRead Read(const WorldCellSpec& c) const {
        auto bytes = FileSystem::ReadBinaryFile(Dir/PathFromUtf8(c.Path));
        LiveWorldCell cell;
        std::string why;
        Require(SHA256Hasher::Compute(bytes)==c.Hash && WorldCellContainer::Decode(bytes,cell,why),"corrupt " + c.Path);
        WorldRead read{{},std::move(cell.Payload.SceneDeltaText)};
        if (!cell.HLODAssetPath.empty()) {
            auto data = std::make_shared<WorldProxyInput>();
            data->Key = c.Key;
            data->Mesh = FileSystem::ReadBinaryFile(FixturePath(cell.HLODAssetPath));
            StaticHLOD p;
            Require(StaticHLODContainer::Decode(data->Mesh,p,why),"invalid proxy");
            for (size_t i=0; i<p.Pages.size(); ++i) {
                data->Pages[i] = FileSystem::ReadBinaryFile(FixturePath(p.PagePath(i)));
                Require(SHA256Hasher::Compute(data->Pages[i])==p.Pages[i],"invalid atlas");
            }
            read.Proxy = std::move(data);
        }
        return read;
    }
};

struct RoutePoint { const char* Label; glm::dvec3 Eye; bool Cut = false; };
RoutePoint Route(int f) {
    if (f<0) return {"warmup",{128,2,70}};
    if (f<180) return {"street",{128,2,70+f*.5}};
    if (f<300) return {"aerial",{128,2+(f-180)*.65,160}};
    if (f<420) return {"boundary",{256+8*std::sin(f*.1),8,138},f==300};
    if (f<600) return {"high_speed",{256+3.*(f-420),8,138}};
    if (f<800) return {"teleport",{3712,8,3712},f==600};
    return {"revisit",{128,2,std::max(65.,160-(f-800)*.6)},f==800};
}
double Percentile(std::vector<double> v,double p) {
    std::sort(v.begin(),v.end());
    return v.at(size_t(std::ceil(p*v.size()))-1);
}
}

int RunWorldTrial(int argc,char** argv) {
    using namespace Kite;
    using namespace Kite::RHI;
    Trial trial(argc,argv);
    auto cold = Clock::now();
    Districts data(trial.Output/"world");
    const double cook = Ms(cold);
    WindowProps props;
    props.StartHidden = true;
    props.Maximized = props.VSync = false;
    props.Width = 1920; props.Height = 1080;
    props.GraphicsBackend = trial.API=="vulkan" ? GraphicsAPI::Vulkan : GraphicsAPI::Direct3D12;
    Window window(props);
    RHIDeviceDesc desc;
    desc.PreferredBackend = trial.API=="vulkan" ? RHIType::Vulkan : RHIType::Direct3D12;
    desc.AllowFallback = desc.Headless = desc.EnableValidation = false;
    auto& device = RHIDevice::Get();
    Require(device.Init(desc),"RHI init");
    struct Cleanup {
        ~Cleanup() {
            RHIDevice::Get().WaitIdle();
            RenderService::Get().Shutdown();
            RHIBindlessRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIShaderCompiler::Get().Shutdown();
            RHIDevice::Get().Shutdown();
        }
    } cleanup;
    device.SetContextReady(true);
    RHIPresentationContext presenter;
    RHISwapChainDesc swap;
    swap.VSync = false;
    swap.FramesInFlight = 3;
    Require(presenter.Init(window.GetNativeWindow(),swap),"presenter init");
    auto& renderer = RenderService::Get();
    Require(RHIShaderCompiler::Get().Init() && renderer.Init(),"render service init");
    Scene scene;
    auto& stream = WorldStream::Attach(scene);
    WorldServices services;
    services.Read = [&](auto& c,auto,auto){ return data.Read(c); };
    WorldLimits limits;
    limits.MutationMicros = 2000;
    Require(stream.Open(data.Manifest,services,limits),"stream open");
    ViewRequest view;
    ApplyRenderQualityPreset(view.Settings,RenderQualityPreset::High);
    view.Settings.EnableSpatialGridExtraction = true;
    view.Settings.SpatialGridExtractionThreshold = 1024;
    view.Settings.EnableSmallFeatureInstanceCull = true;
    view.Settings.EnableAutoExposure = false;
    view.Settings.Exposure = view.Settings.RenderScale = 1;
    view.Width = 1920; view.Height = 1080;
    view.Camera = PerspectiveCamera(60.f,1920.f/1080,0.1f,3000.f);
    view.IsGameplayView = true;
    std::ofstream csv(trial.Output/"frames.csv");
    csv << "frame,segment,cut,x,y,z,present_ms,owner_ms,pump_ms,gpu_ms,reserved_bytes,reading_bytes,live_entities,extracted_meshes,proxies,draws,rendered,ready_cells,used_grid,active,candidates,scratch_fallback,dag_inputs,indirect_candidates,gpu_frame_index,extract_ms\n";
    auto startup = Ms(cold);
    auto last = Clock::now();
    std::vector<double> intervals, pump, gpu;
    uint64_t farCount = 0, reverse = 0, retired = 0, previousLive = 0;
    bool wasProxy = false;
    size_t gridFrames = 0, fallbackFrames = 0;
    auto key = data.Manifest.Cells.front().Key;
    for (int f=-trial.Warmup; f<trial.Frames; ++f) {
        auto begin = Clock::now();
        window.PollEvents();
        auto point = Route(f);
        std::array sources{WorldSource{1,point.Eye}};
        auto before = Clock::now();
        stream.Pump(sources);
        const double pumpTime = Ms(before);
        size_t ready = 0;
        for (auto& c : data.Manifest.Cells) {
            auto status = stream.Status(c.Key);
            Require(status.State!=WorldState::Failed,"stream failure " + status.Reason);
            ready += status.State==WorldState::Resident;
        }
        view.CameraCut = point.Cut || f==-trial.Warmup;
        view.Camera.SetPositionD(point.Eye);
        view.ProfilerFrameIndex = 1+trial.Warmup+f;
        SceneExtractionOptions options;
        options.CameraOverride = &view.Camera;
        options.Settings = &view.Settings;
        options.SceneTimeOverride = (f+trial.Warmup)/60.f;
        RenderWorld world;
        auto extractStart = Clock::now();
        ExtractRenderWorldInto(scene,world,options);
        const auto stats = world.MeshExtraction;
        const double extractTime = Ms(extractStart);
        const auto live = scene.GetRegistry().view<IDComponent>().size();
        const auto count = world.Meshes.size();
        size_t proxies = 0, detail = 0;
        for (auto& m : world.Meshes) {
            proxies += m.IsHLODProxy;
            detail += !m.IsHLODProxy && (m.StableUUID==1 || m.StableUUID==2);
        }
        Require(!proxies || (proxies==1 && !detail),"duplicate proxy coverage");
        auto result = renderer.RenderView(std::move(world),view);
        Require(result.Success,"render failure " + result.ErrorMessage);
        auto* target = renderer.GetDefaultMainColorTarget();
        auto ownerTime = Ms(begin);
        Require(target && presenter.RenderFrame(1920,1080,false,{},{},target->GetNative())==RHIPresentOutcome::Presented,
                "presentation failed or skipped");
        double interval = Ms(last);
        last = Clock::now();
        auto* backend = renderer.GetSceneRendererForTest();
        double gpuTime = backend->IsLastGPUTimestampValid() ? backend->GetLastGPUTimestampMilliseconds() : -1;
        csv << f << ',' << point.Label << ',' << view.CameraCut << ',' << point.Eye.x << ',' << point.Eye.y << ','
            << point.Eye.z << ',' << interval << ',' << ownerTime << ',' << pumpTime << ',' << gpuTime << ','
            << stream.Planner().Bytes() << ',' << stream.Planner().ReadingBytes() << ',' << live << ',' << count << ','
            << proxies << ',' << result.DrawCallCount << ',' << result.RenderedEntityCount << ',' << ready
            << ',' << stats.UsedGrid << ',' << stats.Active << ',' << stats.Candidates << ',' << stats.ScratchFallback
            << ',' << backend->GetLastVisibilityDAGCandidateCount() << ',' << backend->GetLastCameraGPUIndirectCandidateCount()
            << ',' << backend->GetLastGPUTimingFrame().ProfilerFrameIndex << ',' << extractTime << '\n';
        if (f>=0) {
            if (stream.Ready(key) && !point.Cut) {
                if (proxies && !wasProxy) ++farCount;
                if (detail==2 && wasProxy) ++reverse;
                if (proxies || detail==2) wasProxy = proxies!=0;
            }
            if (previousLive>live) retired += previousLive-live;
            gridFrames += stats.UsedGrid;
            fallbackFrames += stats.ScratchFallback;
            intervals.push_back(interval);
            pump.push_back(pumpTime);
            if (gpuTime>=0) gpu.push_back(gpuTime);
        }
        previousLive = live;
        if (f%50==0) {
            csv.flush();
            std::cout << "[M50] frame=" << f << " live=" << live << " ready=" << ready << " proxy=" << proxies << std::endl;
        }
    }
    std::array empty{WorldSource{1,glm::dvec3(50000)}};
    for (int tick=0; tick<5000 && stream.Planner().Bytes(); ++tick) {
        stream.Pump(empty);
        std::this_thread::yield();
    }
    Require(device.WaitIdle(),"drain GPU");
    auto drained = stream.Planner().Bytes();
    auto remaining = scene.GetRegistry().view<IDComponent>().size();
    bool budget = Percentile(intervals,.95)<=16.67 && Percentile(intervals,.99)<=25 &&
                  Percentile(pump,.99)<=2 && !drained && !remaining && farCount && reverse && retired && !gpu.empty() &&
                  gridFrames && !fallbackFrames && presenter.GetPresentCount()==uint64_t(trial.Frames+trial.Warmup);
    std::ofstream report(trial.Output/"trial.json");
    report << "{\n  \"schema\":1,\"backend\":\"" << trial.API << "\",\"trial\":" << trial.Number
           << ",\"profile\":\"desktop-1080p\",\"quality\":\"High\",\"vsync\":false,\"exposure\":1,"
           << "\"spatial_grid\":true,\"grid_threshold\":1024,\"small_feature_cull\":true,\"seed\":0,"
           << "\"objects\":1000000,\"grid\":16,\"warmup\":" << trial.Warmup << ",\"frames\":" << trial.Frames
           << ",\"presented_including_warmup\":" << presenter.GetPresentCount() << ",\"cook_ms\":" << cook
           << ",\"startup_including_cook_ms\":" << startup << ",\"categories\":{\"landmarks\":" << data.Histogram[0]
           << ",\"skyline\":" << data.Histogram[1] << ",\"small_props\":" << data.Histogram[2]
           << ",\"repeated\":" << data.Histogram[3] << "},\"forward\":" << farCount << ",\"reverse\":" << reverse
           << ",\"grid_frames\":" << gridFrames << ",\"scratch_fallbacks\":" << fallbackFrames
           << ",\"net_retirements\":" << retired << ",\"peak_reserved_bytes\":" << stream.Planner().Peak()
           << ",\"drained_bytes\":" << drained << ",\"remaining_entities\":" << remaining;
    auto stats = [&](const char* name,const auto& v) {
        if (!v.empty()) report << ",\"" << name << "\":{\"samples\":" << v.size() << ",\"p50\":" << Percentile(v,.5)
           << ",\"p95\":" << Percentile(v,.95) << ",\"p99\":" << Percentile(v,.99) << ",\"max\":" << Percentile(v,1) << '}';
    };
    stats("present_ms",intervals); stats("pump_ms",pump); stats("gpu_ms",gpu);
    report << ",\"measured_budgets_pass\":" << (budget ? "true" : "false")
           << ",\"unverified\":[\"collision_deadlines\",\"gpu_residency\",\"independent_visibility\",\"human_walkthrough\"]}\n";
    report.flush(); csv.flush();
    Require(report.good() && csv.good(),"write trial");
    stream.Stop();
    Require(budget,"scorecard budget or transition failed. See trial.json");
    return 0;
}
