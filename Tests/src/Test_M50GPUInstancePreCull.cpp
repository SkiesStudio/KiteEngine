#include <Kite/ClusterDAGData.hpp>
#include "../../Engine/SceneRendering/src/GPUInstanceCullMirror.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace Kite;

namespace {
    void Require(bool condition, const char* diagnostic) {
        if (!condition) throw std::runtime_error(diagnostic);
    }

    void CheckMetadata() {
        static_assert(sizeof(GPUInstanceData) == 256 && sizeof(DAGInstanceInput) == 32);
        static_assert(sizeof(GPUInstanceCullMeta) == 16 && alignof(GPUInstanceCullMeta) == 16);
        static_assert(offsetof(DAGInstanceInput, InstanceIndex) == 0);
        static_assert(offsetof(DAGInstanceInput, MaterialIndex) == 4);
        static_assert(offsetof(DAGInstanceInput, Reserved1) == 28);
        RenderMeshInstance a{}, b{};
        a.MaxDrawDistance = 32;
        a.MinScreenSizePx = 1.5f;
        a.IsHLODProxy = a.DisableHiZInstanceCull = a.DisableShadowDistanceCull = true;
        b.MaxDrawDistance = 95;
        Require(Detail::PackCullMeta(a) == GPUInstanceCullMeta{32, 1.5f, 0, 7}, "metadata ABI");
        Require(Detail::PackCullMeta(b) == GPUInstanceCullMeta{95, 0, 0, 0}, "inherited size");
        Detail::InstanceCullMirror mirror;
        struct Slot {
            uint64_t Epoch = 0;
            std::vector<GPUInstanceCullMeta> Data;
        } x, y;
        uint64_t epoch = 1;
        auto sync = [&](Slot& slot, std::initializer_list<const RenderMeshInstance*> meshes, size_t expected) {
            ++epoch;
            mirror.Resize(meshes.size());
            size_t index = 0;
            std::vector<GPUInstanceCullMeta> reference;
            for (auto* mesh : meshes) {
                reference.push_back(mesh ? Detail::PackCullMeta(*mesh) : GPUInstanceCullMeta{});
                mirror.Set(index++, reference.back(), epoch);
            }
            if (slot.Data.size() != meshes.size()) slot.Epoch = 0;
            slot.Data.resize(meshes.size());
            size_t touched = 0;
            Require(mirror.Upload(slot.Epoch, [&](size_t start, const auto* data, size_t count) {
                std::copy_n(data, count, slot.Data.begin() + start);
                touched += count;
                return true;
            }), "mirror upload");
            slot.Epoch = epoch;
            Require(touched == expected && reference == slot.Data, "delta differs from fresh upload");
        };
        sync(x, {&a, &b}, 2);
        sync(y, {&a, &b}, 2);
        a.MinScreenSizePx = -1;
        sync(x, {&a, &b}, 1);
        sync(x, {&a, &b}, 0);
        b.MaxDrawDistance = 97;
        sync(y, {&a, &b}, 2);
        sync(x, {&b, &a}, 2);
        sync(x, {&b, &a, &a, &b}, 4);
        sync(x, {nullptr, &a, &a, &b}, 1);
        sync(x, {&a}, 1);
        sync(x, {}, 0);
        sync(x, {&b}, 1);
        Require(!mirror.Upload(0, [](auto...) { return false; }), "write failure must propagate");
        std::cout << "M50 metadata layouts=256/32/16 full+delta lag reorder resize tombstone reuse PASS\n";
    }
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--cpu-only") {
            CheckMetadata();
            return 0;
        }
        throw std::runtime_error("Unexpected suite B arguments");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
