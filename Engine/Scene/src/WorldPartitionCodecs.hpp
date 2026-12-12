#pragma once

namespace Kite {
    class ComponentCodecRegistry;
    struct TypeDescriptor;

    void RegisterWorldPartitionCodecs(ComponentCodecRegistry& codecs, TypeDescriptor mesh);
}
