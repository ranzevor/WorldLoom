#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace worldloom::core {

extern const std::array<std::uint8_t, 72835> kCommonSchemaV1JsonBytes;

[[nodiscard]] std::string_view CommonSchemaV1Json() noexcept;

} // namespace worldloom::core
