#pragma once

#include "worldloom/core/sha256.hpp"
#include "worldloom/core/value.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace worldloom::core {

enum class JsonError {
    NONE = 0,
    SYNTAX,
    INVALID_UTF8,
    INVALID_NUMBER,
    DUPLICATE_KEY,
    INVALID_ESCAPE,
    LONE_SURROGATE,
    TRAILING_DATA,
    MAX_DEPTH,
    MAX_NODES,
    MAX_BYTES,
    MAX_STRING_BYTES,
    MAX_CONTAINER_ITEMS,
};

struct JsonDiagnostic {
    JsonError error{JsonError::NONE};
    std::size_t offset{0};
    std::string pointer{};
    std::string message{};

    [[nodiscard]] bool Ok() const noexcept { return error == JsonError::NONE; }
    [[nodiscard]] bool operator==(const JsonDiagnostic&) const = default;
};

struct JsonLimits {
    std::size_t max_depth = 64;
    std::size_t max_nodes = 65536;
    std::size_t max_bytes = 1024 * 1024;
    std::size_t max_string_bytes = 256 * 1024;
    std::size_t max_container_items = 4096;

    [[nodiscard]] constexpr ValueLimits ToValueLimits() const noexcept {
        return ValueLimits{max_depth, max_nodes, max_bytes, max_string_bytes};
    }
};

namespace json_detail {

[[nodiscard]] std::string EscapeJsonPointerToken(std::string_view token);
[[nodiscard]] std::size_t Utf8ScalarCount(std::string_view text) noexcept;

} // namespace json_detail

[[nodiscard]] bool ParseJsonInteger(std::string_view text, std::int32_t& out) noexcept;
[[nodiscard]] bool ParseJsonInteger(std::string_view text, std::uint32_t& out) noexcept;
[[nodiscard]] bool ParseJsonInteger(std::string_view text, std::int64_t& out) noexcept;
[[nodiscard]] bool ParseJsonInteger(std::string_view text, std::uint64_t& out) noexcept;

[[nodiscard]] JsonError ParseJson(
    std::string_view input,
    Value& output,
    JsonDiagnostic* diag = nullptr,
    JsonLimits limits = {}
);

[[nodiscard]] JsonError SerializeCanonicalJson(
    const Value& value,
    std::string& output,
    JsonDiagnostic* diag = nullptr,
    JsonLimits limits = {}
);

[[nodiscard]] JsonError SerializePrettyJson(
    const Value& value,
    std::string& output,
    int indent = 2,
    JsonDiagnostic* diag = nullptr,
    JsonLimits limits = {}
);

[[nodiscard]] JsonError CanonicalJsonSha256Hex(
    const Value& value,
    std::string& output_prefixed_hex,
    JsonDiagnostic* diag = nullptr,
    JsonLimits limits = {}
);

} // namespace worldloom::core
