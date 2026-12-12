#pragma once
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldStream.hpp>
#include <future>
#include <Kite/Scene.hpp>
#include <atomic>
#include <filesystem>

namespace Kite::Editor {
    struct WorldPreview {
        struct Build {
            WorldBuild Product;
            SHA256Digest Source;
            bool Success = false;
            std::atomic<bool> Cancelled{false};
            double Millis = 0;
            uint64_t Hits = 0;
            std::string Error;
        };
        std::shared_ptr<Build> Active, Pending;
        std::future<void> Job;
        bool Complete() const {
            return Job.valid() && Job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }
        std::shared_ptr<Scene> Live;
        std::map<WorldCellKey,uint64_t> Pinned;
        uint64_t Serial = 0;
        double PumpMs = 0;
        bool Streaming = false;
        glm::dvec3 Position{0};
        std::string Message;
        ~WorldPreview();
        bool Start(std::string source, const std::filesystem::path& cacheRoot, bool rebuild);
        bool Finish(std::string_view current, const std::filesystem::path& output);
        void Cancel() { if (Pending) Pending->Cancelled = true; }
        WorldStream* Stream() { return Live ? WorldStream::Get(*Live) : nullptr; }
        bool Pin(WorldCellKey key, bool enabled);
        void LoadAll();
        void Pump();
    };
    int VerifyWorldPartition(const std::filesystem::path& output);
}
