#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::core {

struct Decimal {
    std::string text;
    bool operator==(const Decimal&) const = default;
};

struct Value {
    using Array = std::vector<Value>;
    using Object = std::vector<std::pair<std::string, Value>>;
    std::variant<std::monostate, bool, Decimal, std::string, Array, Object> data;

    Value() = default;
    explicit Value(bool value) : data(value) {}
    explicit Value(Decimal value) : data(std::move(value)) {}
    explicit Value(std::string value) : data(std::move(value)) {}
    explicit Value(const char* value) : data(std::string(value)) {}
    explicit Value(Array value) : data(std::move(value)) {}
    explicit Value(Object value) : data(std::move(value)) {}
    bool operator==(const Value&) const = default;
};

enum class ValueError {
    NONE, INVALID_NUMBER, INVALID_UNICODE, DUPLICATE_KEY,
    LIMIT_EXCEEDED, MALFORMED_ENCODING, ALLOCATION_FAILED
};

struct ValueLimits {
    std::size_t max_depth = 64;
    std::size_t max_nodes = 65536;
    std::size_t max_bytes = 1024 * 1024;
    std::size_t max_string_bytes = 256 * 1024;
};

inline bool ValidUtf8(std::string_view text, std::size_t max_scalars = (std::numeric_limits<std::size_t>::max)()) noexcept {
    std::size_t scalars = 0;
    for (std::size_t i = 0; i < text.size();) {
        if (scalars == max_scalars) return false;
        ++scalars;
        const auto first = static_cast<unsigned char>(text[i]);
        if (first < 0x80) { ++i; continue; }
        unsigned length = 0;
        if (first >= 0xc2 && first <= 0xdf) length = 2;
        else if (first >= 0xe0 && first <= 0xef) length = 3;
        else if (first >= 0xf0 && first <= 0xf4) length = 4;
        else return false;
        if (length > text.size() - i) return false;
        const auto second = static_cast<unsigned char>(text[i + 1]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return false;
        for (unsigned j = 1; j < length; ++j) {
            const auto byte = static_cast<unsigned char>(text[i + j]);
            if (byte < 0x80 || byte > 0xbf) return false;
        }
        i += length;
    }
    return true;
}

inline bool Utf8ByteLess(std::string_view left, std::string_view right) noexcept {
    return std::lexicographical_compare(left.begin(), left.end(), right.begin(), right.end(),
        [](char a, char b) { return static_cast<unsigned char>(a) < static_cast<unsigned char>(b); });
}

inline const Value* Member(const Value& value, std::string_view key) noexcept {
    const auto* object = std::get_if<Value::Object>(&value.data);
    if (!object) return nullptr;
    const auto found = std::find_if(object->begin(), object->end(),
        [&](const auto& item) { return item.first == key; });
    return found == object->end() ? nullptr : &found->second;
}

namespace value_detail {

inline std::string Magnitude(std::string_view text) {
    const auto first = text.find_first_not_of('0');
    return first == std::string_view::npos ? "0" : std::string(text.substr(first));
}

inline int CompareMagnitude(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) return left.size() < right.size() ? -1 : 1;
    const auto order = left.compare(right);
    return (order > 0) - (order < 0);
}

inline std::string AddMagnitude(std::string_view left, std::string_view right) {
    std::string result((std::max)(left.size(), right.size()) + 1, '0');
    auto l = left.size(), r = right.size(), position = result.size();
    unsigned carry = 0;
    while (l || r || carry) {
        unsigned digit = carry;
        if (l) digit += static_cast<unsigned>(left[--l] - '0');
        if (r) digit += static_cast<unsigned>(right[--r] - '0');
        result[--position] = static_cast<char>('0' + digit % 10);
        carry = digit / 10;
    }
    return Magnitude(result);
}

inline std::string SubtractMagnitude(std::string_view left, std::string_view right) {
    std::string result(left);
    auto l = left.size(), r = right.size();
    int borrow = 0;
    while (l) {
        --l;
        int digit = left[l] - '0' - borrow;
        if (r) digit -= right[--r] - '0';
        borrow = digit < 0 ? 1 : 0;
        if (borrow) digit += 10;
        result[l] = static_cast<char>('0' + digit);
    }
    return Magnitude(result);
}

inline std::string SignedSum(std::string_view left, std::string_view right) {
    const bool negative_left = left.starts_with('-');
    const bool negative_right = right.starts_with('-');
    if (negative_left) left.remove_prefix(1);
    if (negative_right) right.remove_prefix(1);
    std::string magnitude;
    bool negative = negative_left;
    if (negative_left == negative_right) magnitude = AddMagnitude(left, right);
    else if (CompareMagnitude(left, right) >= 0) magnitude = SubtractMagnitude(left, right);
    else { magnitude = SubtractMagnitude(right, left); negative = negative_right; }
    if (magnitude == "0") return magnitude;
    return negative ? "-" + magnitude : magnitude;
}

inline bool Digit(char value) noexcept { return value >= '0' && value <= '9'; }

inline bool NormalizeNumber(std::string_view text, std::string& output) {
    std::size_t position = 0;
    const bool negative = text.starts_with('-');
    if (negative) ++position;
    if (position == text.size()) return false;
    const auto integer_start = position;
    if (text[position] == '0') ++position;
    else {
        if (text[position] < '1' || text[position] > '9') return false;
        while (position < text.size() && Digit(text[position])) ++position;
    }
    std::string coefficient(text.substr(integer_start, position - integer_start));
    std::size_t fractional_digits = 0;
    if (position < text.size() && text[position] == '.') {
        const auto start = ++position;
        while (position < text.size() && Digit(text[position])) ++position;
        fractional_digits = position - start;
        if (!fractional_digits) return false;
        coefficient.append(text.substr(start, fractional_digits));
    }
    std::string exponent = "0";
    if (position < text.size() && (text[position] == 'e' || text[position] == 'E')) {
        ++position;
        bool negative_exponent = false;
        if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
            negative_exponent = text[position++] == '-';
        }
        const auto start = position;
        while (position < text.size() && Digit(text[position])) ++position;
        if (position == start) return false;
        exponent = Magnitude(text.substr(start, position - start));
        if (negative_exponent && exponent != "0") exponent.insert(exponent.begin(), '-');
    }
    if (position != text.size()) return false;
    coefficient = Magnitude(coefficient);
    if (coefficient == "0") { output = "0e0"; return true; }
    std::size_t trailing = 0;
    while (coefficient.back() == '0') { coefficient.pop_back(); ++trailing; }
    exponent = SignedSum(exponent, "-" + std::to_string(fractional_digits));
    exponent = SignedSum(exponent, std::to_string(trailing));
    output = (negative ? "-" : "") + coefficient + "e" + exponent;
    return true;
}

struct Encoder {
    const ValueLimits& limits;
    std::vector<std::uint8_t> bytes;
    std::size_t nodes = 0;
    ValueError error = ValueError::NONE;

    bool Append(std::span<const std::uint8_t> data) {
        if (data.size() > limits.max_bytes - bytes.size()) {
            error = ValueError::LIMIT_EXCEEDED;
            return false;
        }
        bytes.insert(bytes.end(), data.begin(), data.end());
        return true;
    }
    bool Byte(std::uint8_t value) { return Append({&value, 1}); }
    bool Length(std::uint64_t value) {
        std::uint8_t encoded[8];
        for (unsigned i = 0; i < 8; ++i) encoded[i] = static_cast<std::uint8_t>(value >> (i * 8));
        return Append(encoded);
    }
    bool Text(std::uint8_t tag, std::string_view text) {
        if (text.size() > limits.max_string_bytes) { error = ValueError::LIMIT_EXCEEDED; return false; }
        return Byte(tag) && Length(text.size()) && Append({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    }
    bool Write(const Value& value, std::size_t depth) {
        if (depth > limits.max_depth || nodes >= limits.max_nodes) {
            error = ValueError::LIMIT_EXCEEDED;
            return false;
        }
        ++nodes;
        switch (value.data.index()) {
            case 0: return Byte(0);
            case 1: return Byte(std::get<bool>(value.data) ? 2 : 1);
            case 2: {
                const auto& number = std::get<Decimal>(value.data).text;
                if (number.size() > limits.max_string_bytes) { error = ValueError::LIMIT_EXCEEDED; return false; }
                std::string canonical;
                if (!NormalizeNumber(number, canonical)) { error = ValueError::INVALID_NUMBER; return false; }
                return Text(3, canonical);
            }
            case 3: {
                const auto& text = std::get<std::string>(value.data);
                if (text.size() > limits.max_string_bytes) { error = ValueError::LIMIT_EXCEEDED; return false; }
                if (!ValidUtf8(text)) { error = ValueError::INVALID_UNICODE; return false; }
                return Text(4, text);
            }
            case 4: {
                const auto& array = std::get<Value::Array>(value.data);
                if (array.size() > limits.max_nodes - nodes) { error = ValueError::LIMIT_EXCEEDED; return false; }
                if (!Byte(5) || !Length(array.size())) return false;
                for (const auto& item : array) if (!Write(item, depth + 1)) return false;
                return true;
            }
            case 5: {
                const auto& object = std::get<Value::Object>(value.data);
                if (object.size() > (limits.max_nodes - nodes) / 2) { error = ValueError::LIMIT_EXCEEDED; return false; }
                std::vector<const Value::Object::value_type*> order;
                order.reserve(object.size());
                for (const auto& item : object) {
                    if (item.first.size() > limits.max_string_bytes) { error = ValueError::LIMIT_EXCEEDED; return false; }
                    if (!ValidUtf8(item.first)) { error = ValueError::INVALID_UNICODE; return false; }
                    order.push_back(&item);
                }
                std::sort(order.begin(), order.end(), [](const auto* a, const auto* b) { return Utf8ByteLess(a->first, b->first); });
                if (!Byte(6) || !Length(order.size())) return false;
                const std::string* previous = nullptr;
                for (const auto* item : order) {
                    if (previous && *previous == item->first) { error = ValueError::DUPLICATE_KEY; return false; }
                    previous = &item->first;
                    if (nodes >= limits.max_nodes) { error = ValueError::LIMIT_EXCEEDED; return false; }
                    ++nodes;
                    if (!Text(4, item->first) || !Write(item->second, depth + 1)) return false;
                }
                return true;
            }
        }
        error = ValueError::MALFORMED_ENCODING;
        return false;
    }
};

struct Decoder {
    std::span<const std::uint8_t> bytes;
    const ValueLimits& limits;
    std::size_t position = 0, nodes = 0;
    ValueError error = ValueError::MALFORMED_ENCODING;

    bool Length(std::uint64_t& value) {
        if (bytes.size() - position < 8) return false;
        value = 0;
        for (unsigned i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[position++]) << (8 * i);
        return true;
    }
    bool Text(std::string& output) {
        std::uint64_t length;
        if (!Length(length)) return false;
        if (length > limits.max_string_bytes) { error = ValueError::LIMIT_EXCEEDED; return false; }
        if (length > bytes.size() - position) return false;
        output.assign(reinterpret_cast<const char*>(bytes.data() + position), static_cast<std::size_t>(length));
        position += static_cast<std::size_t>(length);
        if (!ValidUtf8(output)) { error = ValueError::INVALID_UNICODE; return false; }
        return true;
    }
    bool Read(Value& output, std::size_t depth) {
        if (depth > limits.max_depth || nodes >= limits.max_nodes) { error = ValueError::LIMIT_EXCEEDED; return false; }
        ++nodes;
        if (position == bytes.size()) return false;
        const auto tag = bytes[position++];
        if (tag == 0) { output = Value{}; return true; }
        if (tag == 1 || tag == 2) { output = Value(tag == 2); return true; }
        if (tag == 3 || tag == 4) {
            std::string text;
            if (!Text(text)) return false;
            if (tag == 4) { output = Value(std::move(text)); return true; }
            std::string canonical;
            if (!NormalizeNumber(text, canonical) || canonical != text) { error = ValueError::INVALID_NUMBER; return false; }
            output = Value(Decimal{std::move(text)});
            return true;
        }
        if (tag != 5 && tag != 6) return false;
        std::uint64_t count;
        if (!Length(count)) return false;
        const auto divisor = tag == 6 ? 2 : 1;
        if (count > (limits.max_nodes - nodes) / divisor) { error = ValueError::LIMIT_EXCEEDED; return false; }
        if (count > bytes.size() - position) return false;
        if (tag == 5) {
            Value::Array array;
            array.reserve(static_cast<std::size_t>(count));
            for (std::uint64_t i = 0; i < count; ++i) {
                Value item;
                if (!Read(item, depth + 1)) return false;
                array.push_back(std::move(item));
            }
            output = Value(std::move(array));
        } else {
            Value::Object object;
            object.reserve(static_cast<std::size_t>(count));
            for (std::uint64_t i = 0; i < count; ++i) {
                if (nodes >= limits.max_nodes) { error = ValueError::LIMIT_EXCEEDED; return false; }
                ++nodes;
                if (position == bytes.size() || bytes[position++] != 4) return false;
                std::string key;
                Value item;
                if (!Text(key)) return false;
                if (!object.empty() && !Utf8ByteLess(object.back().first, key)) {
                    error = ValueError::DUPLICATE_KEY;
                    return false;
                }
                if (!Read(item, depth + 1)) return false;
                object.emplace_back(std::move(key), std::move(item));
            }
            output = Value(std::move(object));
        }
        return true;
    }
};

} // namespace value_detail

inline ValueError NormalizeNumber(std::string_view input, std::string& output, std::size_t max_bytes = 256 * 1024) noexcept {
    try {
        if (input.size() > max_bytes) return ValueError::LIMIT_EXCEEDED;
        std::string result;
        if (!value_detail::NormalizeNumber(input, result)) return ValueError::INVALID_NUMBER;
        if (result.size() > max_bytes) return ValueError::LIMIT_EXCEEDED;
        output = std::move(result);
        return ValueError::NONE;
    } catch (const std::bad_alloc&) { return ValueError::ALLOCATION_FAILED; }
    catch (const std::length_error&) { return ValueError::LIMIT_EXCEEDED; }
}

// Both operands are normalized coefficient/exponent strings produced by NormalizeNumber.
inline int CompareCanonicalNumbers(std::string_view left, std::string_view right) {
    if (left == right) return 0;
    const bool negative_left = left.starts_with('-'), negative_right = right.starts_with('-');
    if (negative_left != negative_right) return negative_left ? -1 : 1;
    if (left == "0e0") return negative_right ? 1 : -1;
    if (right == "0e0") return negative_left ? -1 : 1;
    if (negative_left) left.remove_prefix(1);
    if (negative_right) right.remove_prefix(1);
    const auto left_e = left.find('e'), right_e = right.find('e');
    const auto left_order = value_detail::SignedSum(left.substr(left_e + 1), std::to_string(left_e));
    const auto right_order = value_detail::SignedSum(right.substr(right_e + 1), std::to_string(right_e));
    const bool lo_negative = left_order.starts_with('-'), ro_negative = right_order.starts_with('-');
    int order = 0;
    if (lo_negative != ro_negative) order = lo_negative ? -1 : 1;
    else {
        order = value_detail::CompareMagnitude(std::string_view(left_order).substr(lo_negative), std::string_view(right_order).substr(ro_negative));
        if (lo_negative) order = -order;
    }
    if (!order) {
        for (std::size_t i = 0; i < (std::max)(left_e, right_e); ++i) {
            const char a = i < left_e ? left[i] : '0';
            const char b = i < right_e ? right[i] : '0';
            if (a != b) { order = a < b ? -1 : 1; break; }
        }
    }
    return negative_left ? -order : order;
}

inline ValueError EncodeValue(const Value& value, std::vector<std::uint8_t>& output, const ValueLimits& limits = {}) noexcept {
    try {
        value_detail::Encoder encoder{limits, {}};
        if (!encoder.Write(value, 0)) return encoder.error;
        output = std::move(encoder.bytes);
        return ValueError::NONE;
    } catch (const std::bad_alloc&) { return ValueError::ALLOCATION_FAILED; }
    catch (const std::length_error&) { return ValueError::LIMIT_EXCEEDED; }
}

inline ValueError DecodeValue(std::span<const std::uint8_t> bytes, Value& output, const ValueLimits& limits = {}) noexcept {
    try {
        if (bytes.size() > limits.max_bytes) return ValueError::LIMIT_EXCEEDED;
        value_detail::Decoder decoder{bytes, limits};
        Value result;
        if (!decoder.Read(result, 0)) return decoder.error;
        if (decoder.position != bytes.size()) return ValueError::MALFORMED_ENCODING;
        output = std::move(result);
        return ValueError::NONE;
    } catch (const std::bad_alloc&) { return ValueError::ALLOCATION_FAILED; }
    catch (const std::length_error&) { return ValueError::LIMIT_EXCEEDED; }
}

} // namespace worldloom::core
