#pragma once
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/WorldRecords.hpp>
namespace Kite {
    class SceneData;
    bool BuildWorldProxy(SceneData&, const WorldRecords&, WorldCellSpec&, LiveWorldCell&, WorldBuild&,
                         DerivedCacheStore*, std::string&);
}
