#include <worldloom/core/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::core {

namespace {
template<class T>
bool ParseIntegerText(std::string_view text, T& out) noexcept {
    if (text.empty()) return false;
    if (text.front() == '+') text.remove_prefix(1);
    T value{};
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error == std::errc{} && end == text.data() + text.size()) { out = value; return true; }
    std::string normalized;
    if (NormalizeNumber(text, normalized) != ValueError::NONE) return false;
    const auto e = normalized.find('e');
    if (e == std::string::npos) return false;
    unsigned exponent = 0;
    auto parsed = std::from_chars(normalized.data() + e + 1, normalized.data() + normalized.size(), exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != normalized.data() + normalized.size() ||
        exponent > 19 || e > 20) return false;
    auto coefficient = std::from_chars(normalized.data(), normalized.data() + e, value);
    if (coefficient.ec != std::errc{} || coefficient.ptr != normalized.data() + e) return false;
    for (unsigned i = 0; i < exponent; ++i) {
        if (value > (std::numeric_limits<T>::max)() / 10 || value < (std::numeric_limits<T>::min)() / 10) return false;
        value *= 10;
    }
    out = value;
    return true;
}
}

bool ParseJsonInteger(std::string_view text, std::int32_t& out) noexcept { return ParseIntegerText(text, out); }
bool ParseJsonInteger(std::string_view text, std::uint32_t& out) noexcept { return ParseIntegerText(text, out); }
bool ParseJsonInteger(std::string_view text, std::int64_t& out) noexcept { return ParseIntegerText(text, out); }
bool ParseJsonInteger(std::string_view text, std::uint64_t& out) noexcept { return ParseIntegerText(text, out); }

namespace json_detail {

std::string EscapeJsonPointerToken(std::string_view token) {
    std::string out;
    out.reserve(token.size());
    for (const char ch : token) {
        if (ch == '~') {
            out += "~0";
        } else if (ch == '/') {
            out += "~1";
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::size_t Utf8ScalarCount(std::string_view text) noexcept {
    std::size_t count = 0;
    for (const unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

namespace {

[[nodiscard]] bool IsJsonWhitespace(unsigned char ch) noexcept {
    return ch == 0x20u || ch == 0x09u || ch == 0x0Au || ch == 0x0Du;
}

[[nodiscard]] int HexValue(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

void AppendUtf8CodePoint(std::uint32_t cp, std::string& out) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6u) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12u) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18u) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

[[nodiscard]] bool FormatCanonicalJsonNumber(
    std::string_view input,
    std::string& output
) {
    std::string canonical;
    if (NormalizeNumber(input, canonical) != ValueError::NONE) {
        return false;
    }
    if (canonical == "0e0") {
        output += '0';
        return true;
    }

    std::size_t pos = 0;
    const bool negative = canonical[pos] == '-';
    if (negative) {
        ++pos;
    }
    const std::size_t e_pos = canonical.find('e', pos);
    if (e_pos == std::string_view::npos) {
        return false;
    }
    const std::string_view canonical_view(canonical);
    const std::string_view mantissa = canonical_view.substr(pos, e_pos - pos);
    const std::string_view exp_view = canonical_view.substr(e_pos + 1u);

    long long exp = 0;
    bool exp_neg = false;
    std::size_t exp_idx = 0;
    if (!exp_view.empty() && exp_view[0] == '-') {
        exp_neg = true;
        exp_idx = 1;
    }
    for (; exp_idx < exp_view.size(); ++exp_idx) {
        const char ch = exp_view[exp_idx];
        if (ch < '0' || ch > '9') {
            return false;
        }
        if (exp > (std::numeric_limits<long long>::max() - 9) / 10) {
            exp = std::numeric_limits<long long>::max();
            break;
        }
        exp = exp * 10 + (ch - '0');
    }
    if (exp_neg) {
        exp = -exp;
    }

    std::string digits;
    digits.reserve(mantissa.size());
    for (const char ch : mantissa) {
        if (ch != '.') {
            digits.push_back(ch);
        }
    }
    if (digits.empty()) {
        return false;
    }
    if (digits.size() > 1000u || exp < -1024 || exp > 64) {
        output += canonical;
        return true;
    }
    const long long sci_exp = static_cast<long long>(digits.size()) - 1 + exp;
    if (sci_exp < -6 || sci_exp > 20) {
        output += canonical;
        return true;
    }

    if (negative) {
        output.push_back('-');
    }
    const long long point_pos = static_cast<long long>(digits.size()) + exp;
    if (point_pos <= 0) {
        output += "0.";
        output.append(static_cast<std::size_t>(-point_pos), '0');
        output += digits;
    } else if (static_cast<std::size_t>(point_pos) >= digits.size()) {
        output += digits;
        output.append(static_cast<std::size_t>(point_pos) - digits.size(), '0');
    } else {
        const auto split = static_cast<std::size_t>(point_pos);
        output.append(digits.data(), split);
        output.push_back('.');
        output.append(digits.data() + split, digits.size() - split);
    }
    return true;
}

class Parser {
public:
    Parser(std::string_view input, JsonLimits limits, JsonDiagnostic* diag) noexcept
        : input_(input), limits_(limits), diag_(diag) {}

    [[nodiscard]] JsonError ParseDocument(Value& out) {
        if (input_.size() > limits_.max_bytes) {
            return Fail(JsonError::MAX_BYTES, 0, "JSON input exceeds max_bytes limit");
        }
        SkipWs();
        Value root;
        const JsonError err = ParseValue(0, root);
        if (err != JsonError::NONE) {
            return err;
        }
        SkipWs();
        if (pos_ != input_.size()) {
            return Fail(JsonError::TRAILING_DATA, pos_, "Trailing data after JSON root value");
        }
        out = std::move(root);
        return JsonError::NONE;
    }

private:
    JsonError Fail(JsonError err, std::size_t offset, std::string_view msg) {
        if (diag_ != nullptr) {
            diag_->error = err;
            diag_->offset = offset;
            diag_->pointer = CurrentPointer();
            diag_->message = std::string(msg);
        }
        return err;
    }

    [[nodiscard]] std::string CurrentPointer() const {
        if (path_.empty()) {
            return "";
        }
        std::string out;
        for (const auto& seg : path_) {
            out.push_back('/');
            out += EscapeJsonPointerToken(seg);
        }
        return out;
    }

    void SkipWs() noexcept {
        while (pos_ < input_.size() && IsJsonWhitespace(static_cast<unsigned char>(input_[pos_]))) {
            ++pos_;
        }
    }

    [[nodiscard]] JsonError CountNode(std::size_t offset) {
        if (nodes_ >= limits_.max_nodes) {
            return Fail(JsonError::MAX_NODES, offset, "JSON node count exceeds max_nodes limit");
        }
        ++nodes_;
        return JsonError::NONE;
    }

    [[nodiscard]] JsonError ParseValue(std::size_t depth, Value& out) {
        SkipWs();
        if (pos_ >= input_.size()) {
            return Fail(JsonError::SYNTAX, pos_, "Unexpected end of JSON input");
        }
        const std::size_t start = pos_;
        if (const JsonError node_err = CountNode(start); node_err != JsonError::NONE) {
            return node_err;
        }
        const char ch = input_[pos_];
        if (ch == 'n') return ParseLiteral("null", std::monostate{}, out);
        if (ch == 't') return ParseLiteral("true", true, out);
        if (ch == 'f') return ParseLiteral("false", false, out);
        if (ch == '"') {
            std::string str;
            const JsonError err = ParseString(str);
            if (err != JsonError::NONE) return err;
            out.data = std::move(str);
            return JsonError::NONE;
        }
        if (ch == '[') return ParseArray(depth, out);
        if (ch == '{') return ParseObject(depth, out);
        if (ch == '-' || (ch >= '0' && ch <= '9')) return ParseNumber(out);
        return Fail(JsonError::SYNTAX, start, "Unexpected token in JSON value");
    }

    template <typename T>
    [[nodiscard]] JsonError ParseLiteral(std::string_view lit, T&& value, Value& out) {
        const std::size_t start = pos_;
        if (input_.substr(pos_, lit.size()) != lit) {
            return Fail(JsonError::SYNTAX, start, "Invalid literal in JSON input");
        }
        pos_ += lit.size();
        out.data = std::forward<T>(value);
        return JsonError::NONE;
    }

    [[nodiscard]] JsonError ParseHex4(std::size_t esc_offset, std::uint32_t& code_unit) {
        if (pos_ + 4u > input_.size()) {
            return Fail(JsonError::INVALID_ESCAPE, esc_offset, "Incomplete \\uXXXX escape sequence");
        }
        std::uint32_t v = 0;
        for (std::size_t i = 0; i < 4u; ++i) {
            const int d = HexValue(input_[pos_ + i]);
            if (d < 0) {
                return Fail(JsonError::INVALID_ESCAPE, esc_offset, "Invalid hex digit in \\uXXXX escape");
            }
            v = (v << 4u) | static_cast<std::uint32_t>(d);
        }
        pos_ += 4u;
        code_unit = v;
        return JsonError::NONE;
    }

    [[nodiscard]] JsonError ParseString(std::string& out) {
        const std::size_t quote_offset = pos_;
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            return Fail(JsonError::SYNTAX, pos_, "Expected opening quote");
        }
        ++pos_;
        out.clear();

        while (pos_ < input_.size()) {
            const std::size_t chunk_start = pos_;
            while (pos_ < input_.size()) {
                const unsigned char byte = static_cast<unsigned char>(input_[pos_]);
                if (byte == '"' || byte == '\\') {
                    break;
                }
                if (byte < 0x20u) {
                    return Fail(JsonError::SYNTAX, pos_, "Unescaped control character in JSON string");
                }
                ++pos_;
            }
            if (pos_ > chunk_start) {
                const std::string_view chunk = input_.substr(chunk_start, pos_ - chunk_start);
                if (!ValidUtf8(chunk)) {
                    return Fail(JsonError::INVALID_UTF8, chunk_start, "Invalid UTF-8 sequence in JSON string");
                }
                if (out.size() + chunk.size() > limits_.max_string_bytes) {
                    return Fail(JsonError::MAX_STRING_BYTES, chunk_start, "JSON string exceeds max_string_bytes");
                }
                out.append(chunk);
            }
            if (pos_ >= input_.size()) {
                return Fail(JsonError::SYNTAX, quote_offset, "Unterminated JSON string");
            }
            if (input_[pos_] == '"') {
                ++pos_;
                return JsonError::NONE;
            }
            const std::size_t esc_offset = pos_;
            ++pos_;
            if (pos_ >= input_.size()) {
                return Fail(JsonError::INVALID_ESCAPE, esc_offset, "Unterminated escape in JSON string");
            }
            const char esc = input_[pos_++];
            std::uint32_t cp = 0;
            bool is_single_byte = true;
            char single = 0;
            switch (esc) {
                case '"': single = '"'; break;
                case '\\': single = '\\'; break;
                case '/': single = '/'; break;
                case 'b': single = '\b'; break;
                case 'f': single = '\f'; break;
                case 'n': single = '\n'; break;
                case 'r': single = '\r'; break;
                case 't': single = '\t'; break;
                case 'u': {
                    is_single_byte = false;
                    std::uint32_t u1 = 0;
                    const JsonError hex_err = ParseHex4(esc_offset, u1);
                    if (hex_err != JsonError::NONE) return hex_err;
                    if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        return Fail(JsonError::LONE_SURROGATE, esc_offset, "Unpaired low UTF-16 surrogate in JSON string");
                    }
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (pos_ + 2u > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1u] != 'u') {
                            return Fail(JsonError::LONE_SURROGATE, esc_offset, "Unpaired high UTF-16 surrogate in JSON string");
                        }
                        const std::size_t low_esc_offset = pos_;
                        pos_ += 2u;
                        std::uint32_t u2 = 0;
                        const JsonError low_err = ParseHex4(low_esc_offset, u2);
                        if (low_err != JsonError::NONE) return low_err;
                        if (u2 < 0xDC00u || u2 > 0xDFFFu) {
                            return Fail(JsonError::LONE_SURROGATE, esc_offset, "High surrogate not followed by low surrogate");
                        }
                        cp = 0x10000u + (((u1 - 0xD800u) << 10u) | (u2 - 0xDC00u));
                    } else {
                        cp = u1;
                    }
                    break;
                }
                default:
                    return Fail(JsonError::INVALID_ESCAPE, esc_offset, "Invalid JSON escape character");
            }
            if (is_single_byte) {
                if (out.size() + 1u > limits_.max_string_bytes) {
                    return Fail(JsonError::MAX_STRING_BYTES, esc_offset, "JSON string exceeds max_string_bytes");
                }
                out.push_back(single);
            } else {
                std::string encoded;
                AppendUtf8CodePoint(cp, encoded);
                if (out.size() + encoded.size() > limits_.max_string_bytes) {
                    return Fail(JsonError::MAX_STRING_BYTES, esc_offset, "JSON string exceeds max_string_bytes");
                }
                out.append(encoded);
            }
        }
        return Fail(JsonError::SYNTAX, quote_offset, "Unterminated JSON string");
    }

    [[nodiscard]] JsonError ParseNumber(Value& out) {
        const std::size_t start = pos_;
        if (input_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= input_.size()) {
            return Fail(JsonError::INVALID_NUMBER, start, "Incomplete JSON number after '-'");
        }
        if (input_[pos_] == '0') {
            ++pos_;
            if (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                return Fail(JsonError::INVALID_NUMBER, start, "Leading zeros are invalid in JSON numbers");
            }
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            ++pos_;
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return Fail(JsonError::INVALID_NUMBER, start, "Invalid mantissa in JSON number");
        }

        if (pos_ < input_.size() && input_[pos_] == '.') {
            ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                return Fail(JsonError::INVALID_NUMBER, start, "Expected fractional digits in JSON number");
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }

        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                return Fail(JsonError::INVALID_NUMBER, start, "Expected exponent digits in JSON number");
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }

        const std::string_view token = input_.substr(start, pos_ - start);
        if (token.size() > limits_.max_string_bytes) {
            return Fail(JsonError::MAX_STRING_BYTES, start, "JSON number token exceeds max_string_bytes");
        }
        std::string canonical;
        if (NormalizeNumber(token, canonical) != ValueError::NONE) {
            return Fail(JsonError::INVALID_NUMBER, start, "Number cannot be normalized");
        }
        out.data = Decimal{std::move(canonical)};
        return JsonError::NONE;
    }

    [[nodiscard]] JsonError ParseArray(std::size_t depth, Value& out) {
        const std::size_t open_offset = pos_;
        if (depth + 1u > limits_.max_depth) {
            return Fail(JsonError::MAX_DEPTH, open_offset, "JSON nesting exceeds max_depth");
        }
        ++pos_;
        SkipWs();
        Value::Array items;
        if (pos_ < input_.size() && input_[pos_] == ']') {
            ++pos_;
            out.data = std::move(items);
            return JsonError::NONE;
        }
        while (true) {
            if (items.size() >= limits_.max_container_items) {
                return Fail(JsonError::MAX_CONTAINER_ITEMS, pos_, "JSON array exceeds max_container_items");
            }
            path_.push_back(std::to_string(items.size()));
            Value elem;
            const JsonError elem_err = ParseValue(depth + 1u, elem);
            if (elem_err != JsonError::NONE) {
                return elem_err;
            }
            path_.pop_back();
            items.push_back(std::move(elem));
            SkipWs();
            if (pos_ >= input_.size()) {
                return Fail(JsonError::SYNTAX, open_offset, "Unterminated JSON array");
            }
            if (input_[pos_] == ']') {
                ++pos_;
                out.data = std::move(items);
                return JsonError::NONE;
            }
            if (input_[pos_] != ',') {
                return Fail(JsonError::SYNTAX, pos_, "Expected ',' or ']' in JSON array");
            }
            ++pos_;
        }
    }

    [[nodiscard]] JsonError ParseObject(std::size_t depth, Value& out) {
        const std::size_t open_offset = pos_;
        if (depth + 1u > limits_.max_depth) {
            return Fail(JsonError::MAX_DEPTH, open_offset, "JSON nesting exceeds max_depth");
        }
        ++pos_;
        SkipWs();
        Value::Object members;
        if (pos_ < input_.size() && input_[pos_] == '}') {
            ++pos_;
            out.data = std::move(members);
            return JsonError::NONE;
        }
        while (true) {
            SkipWs();
            if (pos_ >= input_.size() || input_[pos_] != '"') {
                return Fail(JsonError::SYNTAX, pos_, "Expected string key in JSON object");
            }
            if (members.size() >= limits_.max_container_items) {
                return Fail(JsonError::MAX_CONTAINER_ITEMS, pos_, "JSON object exceeds max_container_items");
            }
            const std::size_t key_offset = pos_;
            std::string key;
            const JsonError key_err = ParseString(key);
            if (key_err != JsonError::NONE) {
                return key_err;
            }
            for (const auto& existing : members) {
                if (existing.first == key) {
                    path_.push_back(key);
                    return Fail(JsonError::DUPLICATE_KEY, key_offset, "Duplicate object key in JSON");
                }
            }
            SkipWs();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                return Fail(JsonError::SYNTAX, pos_, "Expected ':' after JSON object key");
            }
            ++pos_;
            path_.push_back(key);
            Value val;
            const JsonError val_err = ParseValue(depth + 1u, val);
            if (val_err != JsonError::NONE) {
                return val_err;
            }
            path_.pop_back();
            members.emplace_back(std::move(key), std::move(val));
            SkipWs();
            if (pos_ >= input_.size()) {
                return Fail(JsonError::SYNTAX, open_offset, "Unterminated JSON object");
            }
            if (input_[pos_] == '}') {
                ++pos_;
                std::sort(members.begin(), members.end(),
                          [](const Value::Object::value_type& a, const Value::Object::value_type& b) {
                              return Utf8ByteLess(a.first, b.first);
                          });
                out.data = std::move(members);
                return JsonError::NONE;
            }
            if (input_[pos_] != ',') {
                return Fail(JsonError::SYNTAX, pos_, "Expected ',' or '}' in JSON object");
            }
            ++pos_;
        }
    }

    std::string_view input_;
    JsonLimits limits_;
    JsonDiagnostic* diag_{nullptr};
    std::size_t pos_{0};
    std::size_t nodes_{0};
    std::vector<std::string> path_{};
};

class Serializer {
public:
    Serializer(JsonLimits limits, int indent, JsonDiagnostic* diag) noexcept
        : limits_(limits), indent_(indent), diag_(diag) {}

    [[nodiscard]] JsonError Write(const Value& value, std::string& out) {
        std::string buf;
        const JsonError err = WriteValue(value, 0, buf);
        if (err != JsonError::NONE) {
            return err;
        }
        if (buf.size() > limits_.max_bytes) {
            return Fail(JsonError::MAX_BYTES, "Serialized JSON exceeds max_bytes limit");
        }
        out = std::move(buf);
        return JsonError::NONE;
    }

private:
    JsonError Fail(JsonError err, std::string_view msg) {
        if (diag_ != nullptr) {
            diag_->error = err;
            diag_->offset = 0;
            diag_->pointer.clear();
            for (const auto& seg : path_) {
                diag_->pointer.push_back('/');
                diag_->pointer += EscapeJsonPointerToken(seg);
            }
            diag_->message = std::string(msg);
        }
        return err;
    }

    [[nodiscard]] JsonError WriteString(std::string_view text, std::string& out) {
        if (!ValidUtf8(text)) {
            return Fail(JsonError::INVALID_UTF8, "Invalid UTF-8 sequence in Value string");
        }
        if (text.size() > limits_.max_string_bytes) {
            return Fail(JsonError::MAX_STRING_BYTES, "Value string exceeds max_string_bytes");
        }
        static constexpr char kHex[] = "0123456789abcdef";
        out.push_back('"');
        for (const unsigned char ch : text) {
            switch (ch) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (ch < 0x20u) {
                        out += "\\u00";
                        out.push_back(kHex[(ch >> 4u) & 0x0Fu]);
                        out.push_back(kHex[ch & 0x0Fu]);
                    } else {
                        out.push_back(static_cast<char>(ch));
                    }
                    break;
            }
        }
        out.push_back('"');
        return JsonError::NONE;
    }

    void AppendIndent(std::size_t depth, std::string& out) const {
        if (indent_ > 0) {
            out.push_back('\n');
            out.append(depth * static_cast<std::size_t>(indent_), ' ');
        }
    }

    [[nodiscard]] JsonError WriteValue(const Value& value, std::size_t depth, std::string& out) {
        if (nodes_ >= limits_.max_nodes) {
            return Fail(JsonError::MAX_NODES, "Value node count exceeds max_nodes limit");
        }
        ++nodes_;
        if (out.size() > limits_.max_bytes) {
            return Fail(JsonError::MAX_BYTES, "Serialized JSON exceeds max_bytes limit");
        }

        if (std::holds_alternative<std::monostate>(value.data)) {
            out += "null";
            return JsonError::NONE;
        }
        if (const auto* b = std::get_if<bool>(&value.data)) {
            out += (*b ? "true" : "false");
            return JsonError::NONE;
        }
        if (const auto* dec = std::get_if<Decimal>(&value.data)) {
            if (!FormatCanonicalJsonNumber(dec->text, out)) {
                return Fail(JsonError::INVALID_NUMBER, "Invalid Decimal in Value");
            }
            return JsonError::NONE;
        }
        if (const auto* str = std::get_if<std::string>(&value.data)) {
            return WriteString(*str, out);
        }
        if (const auto* arr = std::get_if<Value::Array>(&value.data)) {
            if (depth + 1u > limits_.max_depth) {
                return Fail(JsonError::MAX_DEPTH, "Value nesting exceeds max_depth");
            }
            if (arr->size() > limits_.max_container_items) {
                return Fail(JsonError::MAX_CONTAINER_ITEMS, "Array exceeds max_container_items");
            }
            out.push_back('[');
            for (std::size_t i = 0; i < arr->size(); ++i) {
                if (i > 0u) out.push_back(',');
                if (indent_ > 0) AppendIndent(depth + 1u, out);
                path_.push_back(std::to_string(i));
                const JsonError err = WriteValue((*arr)[i], depth + 1u, out);
                if (err != JsonError::NONE) return err;
                path_.pop_back();
            }
            if (!arr->empty() && indent_ > 0) AppendIndent(depth, out);
            out.push_back(']');
            return JsonError::NONE;
        }
        if (const auto* obj = std::get_if<Value::Object>(&value.data)) {
            if (depth + 1u > limits_.max_depth) {
                return Fail(JsonError::MAX_DEPTH, "Value nesting exceeds max_depth");
            }
            if (obj->size() > limits_.max_container_items) {
                return Fail(JsonError::MAX_CONTAINER_ITEMS, "Object exceeds max_container_items");
            }
            std::vector<const Value::Object::value_type*> sorted;
            sorted.reserve(obj->size());
            for (const auto& entry : *obj) {
                if (!ValidUtf8(entry.first)) {
                    return Fail(JsonError::INVALID_UTF8, "Invalid UTF-8 object key");
                }
                sorted.push_back(&entry);
            }
            std::sort(sorted.begin(), sorted.end(),
                      [](const Value::Object::value_type* a, const Value::Object::value_type* b) {
                          return Utf8ByteLess(a->first, b->first);
                      });
            for (std::size_t i = 1; i < sorted.size(); ++i) {
                if (sorted[i - 1u]->first == sorted[i]->first) {
                    path_.push_back(sorted[i]->first);
                    return Fail(JsonError::DUPLICATE_KEY, "Duplicate object key in Value");
                }
            }
            out.push_back('{');
            for (std::size_t i = 0; i < sorted.size(); ++i) {
                if (i > 0u) out.push_back(',');
                if (indent_ > 0) AppendIndent(depth + 1u, out);
                const JsonError kerr = WriteString(sorted[i]->first, out);
                if (kerr != JsonError::NONE) return kerr;
                out.push_back(':');
                if (indent_ > 0) out.push_back(' ');
                path_.push_back(sorted[i]->first);
                const JsonError verr = WriteValue(sorted[i]->second, depth + 1u, out);
                if (verr != JsonError::NONE) return verr;
                path_.pop_back();
            }
            if (!sorted.empty() && indent_ > 0) AppendIndent(depth, out);
            out.push_back('}');
            return JsonError::NONE;
        }
        return Fail(JsonError::SYNTAX, "Unsupported Value variant state");
    }

    JsonLimits limits_;
    int indent_;
    JsonDiagnostic* diag_{nullptr};
    std::size_t nodes_{0};
    std::vector<std::string> path_{};
};

} // namespace

} // namespace json_detail

JsonError ParseJson(
    std::string_view input,
    Value& output,
    JsonDiagnostic* diag,
    JsonLimits limits
) {
    if (diag != nullptr) {
        *diag = JsonDiagnostic{};
    }
    json_detail::Parser parser(input, limits, diag);
    return parser.ParseDocument(output);
}

JsonError SerializeCanonicalJson(
    const Value& value,
    std::string& output,
    JsonDiagnostic* diag,
    JsonLimits limits
) {
    if (diag != nullptr) {
        *diag = JsonDiagnostic{};
    }
    json_detail::Serializer serializer(limits, 0, diag);
    return serializer.Write(value, output);
}

JsonError SerializePrettyJson(
    const Value& value,
    std::string& output,
    int indent,
    JsonDiagnostic* diag,
    JsonLimits limits
) {
    if (diag != nullptr) {
        *diag = JsonDiagnostic{};
    }
    json_detail::Serializer serializer(limits, indent > 0 ? indent : 2, diag);
    return serializer.Write(value, output);
}

JsonError CanonicalJsonSha256Hex(
    const Value& value,
    std::string& output_prefixed_hex,
    JsonDiagnostic* diag,
    JsonLimits limits
) {
    std::string canonical;
    const JsonError err = SerializeCanonicalJson(value, canonical, diag, limits);
    if (err != JsonError::NONE) {
        return err;
    }
    output_prefixed_hex = Sha256::HashPrefixedHex(canonical);
    return JsonError::NONE;
}

} // namespace worldloom::core
