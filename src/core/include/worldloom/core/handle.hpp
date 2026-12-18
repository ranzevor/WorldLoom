#pragma once

#include "types.hpp"
#include <compare>

namespace worldloom::core {

#pragma pack(push, 1)
struct alignas(8) EntityHandle {
    u32 index;
    u32 generation;

    constexpr EntityHandle() noexcept : index(0xFFFFFFFFu), generation(0) {}
    constexpr EntityHandle(u32 idx, u32 gen) noexcept : index(idx), generation(gen) {}

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return index != 0xFFFFFFFFu && generation > 0;
    }

    [[nodiscard]] constexpr u64 ToUint64() const noexcept {
        return (static_cast<u64>(generation) << 32) | static_cast<u64>(index);
    }

    [[nodiscard]] static constexpr EntityHandle FromUint64(u64 val) noexcept {
        return EntityHandle(static_cast<u32>(val & 0xFFFFFFFFu), static_cast<u32>(val >> 32));
    }

    [[nodiscard]] static constexpr EntityHandle Null() noexcept {
        return EntityHandle();
    }

    constexpr auto operator<=>(const EntityHandle&) const noexcept = default;
};
#pragma pack(pop)

static_assert(sizeof(EntityHandle) == 8, "EntityHandle must be exactly 8 bytes");
static_assert(alignof(EntityHandle) == 8, "EntityHandle must align to 8 bytes");
static_assert(TriviallyCopyablePOD<EntityHandle>, "EntityHandle must be a trivially copyable POD");

} // namespace worldloom::core
