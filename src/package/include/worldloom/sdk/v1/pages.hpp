#pragma once
#include <worldloom/core/types.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace worldloom::apps::sdk {
inline constexpr std::string_view emptyIndex="wl.pages/1:";
struct PageDelta {
    core::u32 page{},slot{};
    std::optional<core::i64> value;
    bool compare{};
    std::optional<core::i64> expected;
};

// Index identities are immutable. Only the world field containing the new
// root participates in the ordinary action/draft commit.
struct PageServicesV1 {
    bool (*Find)(std::string_view root,core::u32 page,core::u32 slot,
                 std::optional<core::i64>& value,std::string& error);
    bool (*Apply)(std::string_view root,std::span<const PageDelta> changes,
                  std::string& next,std::string& error);
};
} // namespace worldloom::apps::sdk
