#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace worldloom::apps::sdk {
// The module borrows immutable, address-stable views from its own release.
// A failed or out-of-range request returns an empty span.
struct ResourceViewV1 {
    const void* object{};
    std::uint64_t bytes{};
    const std::uint8_t* (*read)(const void*,std::uint64_t,std::size_t) noexcept{};
    [[nodiscard]] std::span<const std::uint8_t> Slice(std::uint64_t offset,std::size_t count) const noexcept {
        if (!object || !read || !count || offset>bytes || count>bytes-offset) return {};
        const auto* data=read(object,offset,count);
        return data?std::span<const std::uint8_t>(data,count):std::span<const std::uint8_t>{};
    }
    [[nodiscard]] std::span<const std::uint8_t> All() const noexcept {
        return bytes>SIZE_MAX ? std::span<const std::uint8_t>{} : Slice(0,static_cast<std::size_t>(bytes));
    }
};

struct ResourceStoreV1 {
    const void* directory{};
    bool (*open)(const void*,const char*,std::size_t,ResourceViewV1*) noexcept{};
    [[nodiscard]] ResourceViewV1 Find(std::string_view name) const noexcept {
        ResourceViewV1 result{};
        if (directory && open && !name.empty()) open(directory,name.data(),name.size(),&result);
        return result;
    }
};
struct DeviceMemoryV1 {
    struct Reading {std::uint64_t total{},available{};};
    Reading (*read)() noexcept;
};
static_assert(std::is_standard_layout_v<ResourceStoreV1> && std::is_standard_layout_v<ResourceViewV1>);
} // namespace worldloom::apps::sdk
