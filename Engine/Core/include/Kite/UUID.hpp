#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>

namespace Kite {

    class UUID {
    public:
        KITE_API UUID();
        KITE_API UUID(u64 uuid);
        UUID(const UUID&) = default;

        operator u64() const { return m_UUID; }

    private:
        u64 m_UUID;
    };

}

namespace std {
    template <typename T> struct hash;

    template<>
    struct hash<Kite::UUID> {
        size_t operator()(const Kite::UUID& uuid) const {
            return (size_t)(uint64_t)uuid;
        }
    };
}
