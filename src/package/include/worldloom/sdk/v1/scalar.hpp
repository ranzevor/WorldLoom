#pragma once

#include <worldloom/core/json.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/kernel/world_values.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <numbers>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::apps::computation::typed {
using Scalar = kernel::PropertyValue;
using core::i64;
using core::f64;
using core::Value;
inline constexpr i64 exact = 9007199254740991LL;

inline bool Fail(std::string& error, std::string reason) {
    error = std::move(reason);
    return false;
}

inline bool Valid(const Scalar& value) {
    const auto& storage = value.StorageValue();
    if (const auto* integer = std::get_if<i64>(&storage)) return *integer >= -exact && *integer <= exact;
    if (const auto* real = std::get_if<f64>(&storage))
        return std::isfinite(*real) && std::abs(*real) <= static_cast<f64>(exact);
    if (const auto* text = std::get_if<std::string>(&storage)) return core::ValidUtf8(*text, 1024);
    return std::holds_alternative<bool>(storage);
}

inline bool FromJson(const Value& value, Scalar& result) {
    if (const auto* flag = std::get_if<bool>(&value.data)) result = Scalar(*flag);
    else if (const auto* text = std::get_if<std::string>(&value.data)) result = Scalar(*text);
    else if (const auto* number = std::get_if<core::Decimal>(&value.data)) {
        i64 integer{};
        if (core::ParseJsonInteger(number->text, integer)) result = Scalar(integer);
        else {
            f64 real{};
            const auto* end = number->text.data() + number->text.size();
            const auto [ptr, ec] = std::from_chars(number->text.data(), end, real);
            // A non-integral decimal that rounds to an integer must not enter an integer port.
            if (ec != std::errc{} || ptr != end || !std::isfinite(real) || std::trunc(real) == real) return false;
            result = Scalar(real);
        }
    } else return false;
    return Valid(result);
}

inline bool Literal(std::string_view source, Scalar& result) {
    Value value;
    return core::ParseJson(source, value) == core::JsonError::NONE && FromJson(value, result);
}

inline Value ToJson(const Scalar& value) {
    const auto& storage = value.StorageValue();
    if (const auto* text = std::get_if<std::string>(&storage)) return Value(*text);
    if (const auto* flag = std::get_if<bool>(&storage)) return Value(*flag);
    std::string normalized;
    if (const auto* integer = std::get_if<i64>(&storage)) {
        (void)core::NormalizeNumber(std::to_string(*integer), normalized);
    } else {
        char buffer[64];
        const auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), std::get<f64>(storage));
        if (ec == std::errc{})
            (void)core::NormalizeNumber(std::string_view(buffer, static_cast<std::size_t>(end - buffer)), normalized);
    }
    return Value(core::Decimal{std::move(normalized)});
}

inline std::string Display(const Scalar& value) {
    std::string text;
    (void)core::SerializeCanonicalJson(ToJson(value), text);
    return text;
}

inline bool Integer(const Scalar& value, i64& result) {
    if (const auto* integer = std::get_if<i64>(&value.StorageValue())) result = *integer;
    else if (const auto* real = std::get_if<f64>(&value.StorageValue())) {
        if (!Valid(value) || std::trunc(*real) != *real) return false;
        result = static_cast<i64>(*real);
    } else return false;
    return true;
}

inline f64 Real(const Scalar& value) {
    if (const auto* integer = std::get_if<i64>(&value.StorageValue())) return static_cast<f64>(*integer);
    return std::get<f64>(value.StorageValue());
}

} // namespace worldloom::apps::computation::typed
