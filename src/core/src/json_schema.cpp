#include <worldloom/core/json_schema.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iterator>
#include <limits>
#include <regex>
#include <unordered_map>
#include <utility>
#include <variant>

namespace worldloom::core {

namespace schema_detail {

namespace {

[[nodiscard]] bool ValueDeepEqual(const Value& a, const Value& b) noexcept {
    return a == b;
}

[[nodiscard]] bool ParseSignedDecimal(
    std::string_view canonical,
    bool& negative,
    std::string& digits,
    long long& scale
) {
    if (canonical == "0e0") {
        negative = false;
        digits = "0";
        scale = 0;
        return true;
    }
    std::size_t pos = 0;
    negative = false;
    if (!canonical.empty() && canonical[pos] == '-') {
        negative = true;
        ++pos;
    }
    const std::size_t e_pos = canonical.find('e', pos);
    if (e_pos == std::string_view::npos) {
        return false;
    }
    const std::string_view mantissa = canonical.substr(pos, e_pos - pos);
    const std::string_view exp_view = canonical.substr(e_pos + 1u);

    long long exp = 0;
    bool exp_neg = false;
    std::size_t i = 0;
    if (!exp_view.empty() && exp_view[0] == '-') {
        exp_neg = true;
        i = 1u;
    }
    for (; i < exp_view.size(); ++i) {
        const char ch = exp_view[i];
        if (ch < '0' || ch > '9') return false;
        if (exp > 1'000'000'000LL) return false;
        exp = exp * 10 + (ch - '0');
    }
    if (exp_neg) exp = -exp;

    std::size_t frac_len = 0;
    const std::size_t dot = mantissa.find('.');
    digits.clear();
    if (dot == std::string_view::npos) {
        digits.assign(mantissa);
    } else {
        digits.assign(mantissa.substr(0, dot));
        const std::string_view frac = mantissa.substr(dot + 1u);
        frac_len = frac.size();
        digits.append(frac);
    }
    scale = exp - static_cast<long long>(frac_len);
    return !digits.empty();
}

[[nodiscard]] bool IsCanonicalInteger(std::string_view text) {
    std::string canonical;
    if (NormalizeNumber(text, canonical) != ValueError::NONE) {
        return false;
    }
    bool neg = false;
    std::string digits;
    long long scale = 0;
    if (!ParseSignedDecimal(canonical, neg, digits, scale)) {
        return false;
    }
    return digits == "0" || scale >= 0;
}

[[nodiscard]] bool IsMultipleOf(const Decimal& value, const Decimal& divisor) {
    std::string v_norm;
    std::string d_norm;
    if (NormalizeNumber(value.text, v_norm) != ValueError::NONE ||
        NormalizeNumber(divisor.text, d_norm) != ValueError::NONE) {
        return false;
    }
    bool v_neg = false;
    bool d_neg = false;
    std::string v_digits;
    std::string d_digits;
    long long v_scale = 0;
    long long d_scale = 0;
    if (!ParseSignedDecimal(v_norm, v_neg, v_digits, v_scale) ||
        !ParseSignedDecimal(d_norm, d_neg, d_digits, d_scale)) {
        return false;
    }
    if (d_digits == "0" || d_neg) {
        return false;
    }
    if (v_digits == "0") {
        return true;
    }
    const long long min_scale = std::min(v_scale, d_scale);
    if (v_scale - min_scale > 10000 || d_scale - min_scale > 10000) {
        return false;
    }
    v_digits.append(static_cast<std::size_t>(v_scale - min_scale), '0');
    d_digits.append(static_cast<std::size_t>(d_scale - min_scale), '0');

    auto cmp_decimal = [](const std::string& a, const std::string& b) -> int {
        if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
        if (a == b) return 0;
        return a < b ? -1 : 1;
    };
    auto sub_decimal = [](std::string& a, const std::string& b) {
        int borrow = 0;
        std::size_t ia = a.size();
        std::size_t ib = b.size();
        while (ia > 0u) {
            --ia;
            const int da = a[ia] - '0';
            const int db = (ib > 0u) ? (b[--ib] - '0') : 0;
            int diff = da - db - borrow;
            if (diff < 0) {
                diff += 10;
                borrow = 1;
            } else {
                borrow = 0;
            }
            a[ia] = static_cast<char>('0' + diff);
        }
        const std::size_t nz = a.find_first_not_of('0');
        a = (nz == std::string::npos) ? "0" : a.substr(nz);
    };

    std::string rem = "0";
    for (const char ch : v_digits) {
        if (rem == "0") {
            rem.assign(1u, ch);
        } else {
            rem.push_back(ch);
        }
        while (cmp_decimal(rem, d_digits) >= 0) {
            sub_decimal(rem, d_digits);
        }
    }
    return rem == "0";
}

[[nodiscard]] bool UnescapePointerToken(std::string_view token, std::string& out) {
    out.clear();
    out.reserve(token.size());
    for (std::size_t i = 0; i < token.size(); ++i) {
        if (token[i] == '~') {
            if (i + 1u >= token.size()) return false;
            if (token[i + 1u] == '0') {
                out.push_back('~');
            } else if (token[i + 1u] == '1') {
                out.push_back('/');
            } else {
                return false;
            }
            ++i;
        } else {
            out.push_back(token[i]);
        }
    }
    return true;
}

[[nodiscard]] bool NonNegativeSizeT(const Value& v, std::size_t& out) {
    const auto* dec = std::get_if<Decimal>(&v.data);
    if (dec == nullptr || !IsCanonicalInteger(dec->text)) {
        return false;
    }
    bool neg = false;
    std::string digits;
    long long scale = 0;
    if (!ParseSignedDecimal(dec->text, neg, digits, scale) || neg) {
        return false;
    }
    if (digits == "0") {
        out = 0;
        return true;
    }
    if (scale < 0 || scale > 18 || digits.size() + static_cast<std::size_t>(scale) > 19u) {
        return false;
    }
    std::size_t acc = 0;
    for (const char ch : digits) {
        acc = acc * 10u + static_cast<std::size_t>(ch - '0');
    }
    for (long long i = 0; i < scale; ++i) {
        acc *= 10u;
    }
    out = acc;
    return true;
}

[[nodiscard]] bool MatchesTypeName(std::string_view type_name, const Value& v) {
    if (type_name == "null") return std::holds_alternative<std::monostate>(v.data);
    if (type_name == "boolean") return std::holds_alternative<bool>(v.data);
    if (type_name == "string") return std::holds_alternative<std::string>(v.data);
    if (type_name == "array") return std::holds_alternative<Value::Array>(v.data);
    if (type_name == "object") return std::holds_alternative<Value::Object>(v.data);
    if (type_name == "number") return std::holds_alternative<Decimal>(v.data);
    if (type_name == "integer") {
        const auto* dec = std::get_if<Decimal>(&v.data);
        return dec != nullptr && IsCanonicalInteger(dec->text);
    }
    return false;
}

struct CompiledRegex {
    struct Branch {
        std::regex rx;
        bool anchored_start{false};
        bool anchored_end{false};
    };
    std::vector<Branch> branches{};

    [[nodiscard]] bool Match(std::string_view input) const {
        const std::string_view safe = input.empty() ? std::string_view("", 0) : input;
        const char* begin = safe.data();
        const char* end = safe.data() + safe.size();
        for (const auto& b : branches) {
            if (b.anchored_start && b.anchored_end) {
                if (std::regex_match(begin, end, b.rx)) {
                    return true;
                }
            } else if (b.anchored_start) {
                std::cmatch m;
                if (std::regex_search(begin, end, m, b.rx) && m[0].first == begin) {
                    return true;
                }
            } else if (b.anchored_end) {
                for (std::size_t pos = 0; pos <= safe.size();) {
                    std::cmatch m;
                    const auto flags = (pos > 0u) ? std::regex_constants::match_not_bol
                                                  : std::regex_constants::match_default;
                    if (!std::regex_search(begin + pos, end, m, b.rx, flags)) {
                        break;
                    }
                    if (m[0].second == end) {
                        return true;
                    }
                    const std::size_t match_start = static_cast<std::size_t>(m[0].first - begin);
                    pos = match_start + 1u;
                }
            } else {
                if (std::regex_search(begin, end, b.rx)) {
                    return true;
                }
            }
        }
        return false;
    }

    [[nodiscard]] static bool Compile(std::string_view pattern, CompiledRegex& out, std::string& error) {
        std::vector<std::size_t> pipe_offsets;
        bool has_anchor_outside_class = false;
        bool escaped = false;
        bool in_class = false;
        bool class_first = false;
        int paren_depth = 0;

        for (std::size_t i = 0; i < pattern.size(); ++i) {
            const char ch = pattern[i];
            if (escaped) {
                escaped = false;
                continue;
            }
            if (ch == '\\') {
                escaped = true;
                continue;
            }
            if (in_class) {
                if (class_first && (ch == '^' || ch == ']')) {
                    class_first = (ch == '^');
                    continue;
                }
                class_first = false;
                if (ch == ']') {
                    in_class = false;
                }
                continue;
            }
            if (ch == '[') {
                in_class = true;
                class_first = true;
            } else if (ch == '(') {
                ++paren_depth;
            } else if (ch == ')' && paren_depth > 0) {
                --paren_depth;
            } else if (ch == '^' || ch == '$') {
                has_anchor_outside_class = true;
            } else if (ch == '|' && paren_depth == 0) {
                pipe_offsets.push_back(i);
            }
        }

        std::vector<std::string_view> parts;
        if (!pipe_offsets.empty() && has_anchor_outside_class) {
            std::size_t prev = 0;
            for (const std::size_t pos : pipe_offsets) {
                parts.push_back(pattern.substr(prev, pos - prev));
                prev = pos + 1u;
            }
            parts.push_back(pattern.substr(prev));
        } else {
            parts.push_back(pattern);
        }

        CompiledRegex compiled;
        compiled.branches.reserve(parts.size());
        for (const std::string_view part : parts) {
            bool start_caret = !part.empty() && part.front() == '^';
            bool end_dollar = false;
            if (!part.empty() && part.back() == '$') {
                std::size_t backslashes = 0;
                for (std::size_t k = part.size() - 1u; k > 0u && part[k - 1u] == '\\'; --k) {
                    ++backslashes;
                }
                end_dollar = (backslashes % 2u) == 0u;
            }
            try {
                compiled.branches.push_back(Branch{
                    std::regex(part.begin(), part.end(), std::regex::ECMAScript),
                    start_caret,
                    end_dollar
                });
            } catch (const std::regex_error& ex) {
                error = std::string("Invalid schema regex pattern: ") + ex.what();
                return false;
            }
        }
        out = std::move(compiled);
        return true;
    }
};

[[nodiscard]] bool CollectRegexes(
    const Value& node,
    std::unordered_map<std::string, CompiledRegex>& patterns,
    std::string& error
) {
    const auto* obj = std::get_if<Value::Object>(&node.data);
    if (obj == nullptr) {
        if (const auto* arr = std::get_if<Value::Array>(&node.data)) {
            for (const auto& item : *arr) {
                if (!CollectRegexes(item, patterns, error)) return false;
            }
        }
        return true;
    }
    for (const auto& entry : *obj) {
        if (entry.first == "pattern") {
            if (const auto* pat = std::get_if<std::string>(&entry.second.data)) {
                if (!patterns.contains(*pat)) {
                    CompiledRegex compiled;
                    if (!CompiledRegex::Compile(*pat, compiled, error)) return false;
                    patterns.emplace(*pat, std::move(compiled));
                }
            }
        } else if (entry.first == "patternProperties") {
            if (const auto* pp = std::get_if<Value::Object>(&entry.second.data)) {
                for (const auto& pp_entry : *pp) {
                    if (!patterns.contains(pp_entry.first)) {
                        CompiledRegex compiled;
                        if (!CompiledRegex::Compile(pp_entry.first, compiled, error)) return false;
                        patterns.emplace(pp_entry.first, std::move(compiled));
                    }
                    if (!CollectRegexes(pp_entry.second, patterns, error)) return false;
                }
            }
        } else if (entry.first != "enum" && entry.first != "const") {
            if (!CollectRegexes(entry.second, patterns, error)) return false;
        }
    }
    return true;
}

} // namespace

const Value* ResolveJsonPointer(const Value& root, std::string_view ref) {
    if (ref == "#" || ref.empty()) {
        return &root;
    }
    if (!ref.starts_with("#/")) {
        return nullptr;
    }
    std::string_view rest = ref.substr(2u);
    const Value* cur = &root;
    while (true) {
        const std::size_t slash = rest.find('/');
        const std::string_view raw_seg = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
        std::string seg;
        if (!UnescapePointerToken(raw_seg, seg)) {
            return nullptr;
        }
        if (const auto* obj = std::get_if<Value::Object>(&cur->data)) {
            const Value* next = Member(*cur, seg);
            (void)obj;
            if (next == nullptr) return nullptr;
            cur = next;
        } else if (const auto* arr = std::get_if<Value::Array>(&cur->data)) {
            if (seg.empty()) return nullptr;
            if (seg.size() > 1u && seg[0] == '0') return nullptr;
            std::size_t idx = 0;
            for (const char ch : seg) {
                if (ch < '0' || ch > '9') return nullptr;
                if (idx > (std::numeric_limits<std::size_t>::max() - 9u) / 10u) return nullptr;
                idx = idx * 10u + static_cast<std::size_t>(ch - '0');
            }
            if (idx >= arr->size()) return nullptr;
            cur = &(*arr)[idx];
        } else {
            return nullptr;
        }
        if (slash == std::string_view::npos) {
            return cur;
        }
        rest = rest.substr(slash + 1u);
    }
}

} // namespace schema_detail

struct JsonSchema::Storage {
    Value root{};
    std::unordered_map<std::string, schema_detail::CompiledRegex> patterns{};
};

namespace {

struct ValidationContext {
    const Value* root_schema;
    const std::unordered_map<std::string, schema_detail::CompiledRegex>* patterns;
    std::size_t max_depth;
    bool collect_all;
    SchemaViolation* first;
    std::vector<SchemaViolation>* all;
    bool has_first;
};

[[nodiscard]] std::string JoinPointer(const std::vector<std::string>& segs) {
    if (segs.empty()) return "";
    std::string out;
    for (const auto& s : segs) {
        out.push_back('/');
        out += json_detail::EscapeJsonPointerToken(s);
    }
    return out;
}

[[nodiscard]] std::string JoinSchemaPointer(const std::vector<std::string>& segs) {
    std::string out = segs.empty() ? "#" : segs.front();
    for (std::size_t i = 1u; i < segs.size(); ++i) {
        out.push_back('/');
        out += json_detail::EscapeJsonPointerToken(segs[i]);
    }
    return out;
}

bool RecordViolation(
    const std::vector<std::string>& inst_path,
    const std::vector<std::string>& sch_path,
    std::string_view keyword,
    std::string_view msg,
    ValidationContext& ctx
) {
    SchemaViolation v{
        JoinPointer(inst_path),
        JoinSchemaPointer(sch_path),
        std::string(keyword),
        std::string(msg)
    };
    if (!ctx.has_first) {
        ctx.has_first = true;
        if (ctx.first != nullptr) {
            *ctx.first = v;
        }
    }
    if (ctx.collect_all && ctx.all != nullptr) {
        ctx.all->push_back(std::move(v));
    }
    return false;
}

[[nodiscard]] bool ValidateNode(
    const Value& schema,
    const Value& instance,
    std::size_t depth,
    std::vector<std::string>& inst_path,
    std::vector<std::string>& sch_path,
    ValidationContext& ctx
);

[[nodiscard]] bool ProbeNode(
    const Value& schema,
    const Value& instance,
    std::size_t depth,
    const std::vector<std::string>& inst_path,
    const std::vector<std::string>& sch_path,
    const ValidationContext& parent_ctx
) {
    ValidationContext probe{
        parent_ctx.root_schema,
        parent_ctx.patterns,
        parent_ctx.max_depth,
        false,
        nullptr,
        nullptr,
        false
    };
    std::vector<std::string> inst_copy = inst_path;
    std::vector<std::string> sch_copy = sch_path;
    return ValidateNode(schema, instance, depth, inst_copy, sch_copy, probe);
}

[[nodiscard]] bool ValidateNode(
    const Value& schema,
    const Value& instance,
    std::size_t depth,
    std::vector<std::string>& inst_path,
    std::vector<std::string>& sch_path,
    ValidationContext& ctx
) {
    if (depth > ctx.max_depth) {
        return RecordViolation(inst_path, sch_path, "$ref", "Maximum schema validation depth exceeded", ctx);
    }
    if (const auto* b = std::get_if<bool>(&schema.data)) {
        if (!*b) {
            return RecordViolation(inst_path, sch_path, "false", "Schema is false", ctx);
        }
        return true;
    }
    const auto* obj = std::get_if<Value::Object>(&schema.data);
    if (obj == nullptr) {
        return RecordViolation(inst_path, sch_path, "$schema", "Schema node must be an object or boolean", ctx);
    }
    (void)obj;

    bool all_ok = true;
    auto fail = [&](std::string_view kw, std::string_view msg) -> bool {
        all_ok = false;
        RecordViolation(inst_path, sch_path, kw, msg, ctx);
        return ctx.collect_all;
    };

    if (const Value* ref = Member(schema, "$ref")) {
        const auto* ref_str = std::get_if<std::string>(&ref->data);
        if (ref_str == nullptr) {
            if (!fail("$ref", "$ref must be a string")) return false;
        } else {
            const Value* target = schema_detail::ResolveJsonPointer(*ctx.root_schema, *ref_str);
            if (target == nullptr) {
                if (!fail("$ref", "Unresolved schema reference")) return false;
            } else {
                std::vector<std::string> ref_sch{*ref_str};
                if (!ValidateNode(*target, instance, depth + 1u, inst_path, ref_sch, ctx)) {
                    all_ok = false;
                    if (!ctx.collect_all) return false;
                }
            }
        }
    }

    if (const Value* type_kw = Member(schema, "type")) {
        bool matched = false;
        if (const auto* s = std::get_if<std::string>(&type_kw->data)) {
            matched = schema_detail::MatchesTypeName(*s, instance);
        } else if (const auto* arr = std::get_if<Value::Array>(&type_kw->data)) {
            for (const auto& item : *arr) {
                if (const auto* elem_str = std::get_if<std::string>(&item.data)) {
                    if (schema_detail::MatchesTypeName(*elem_str, instance)) {
                        matched = true;
                        break;
                    }
                }
            }
        }
        if (!matched) {
            if (!fail("type", "Value does not match declared type")) return false;
        }
    }

    if (const Value* c = Member(schema, "const")) {
        if (!schema_detail::ValueDeepEqual(instance, *c)) {
            if (!fail("const", "Value does not match const")) return false;
        }
    }

    if (const Value* e = Member(schema, "enum")) {
        bool found = false;
        if (const auto* arr = std::get_if<Value::Array>(&e->data)) {
            for (const auto& opt : *arr) {
                if (schema_detail::ValueDeepEqual(instance, opt)) {
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            if (!fail("enum", "Value is not one of enum options")) return false;
        }
    }

    if (const auto* dec = std::get_if<Decimal>(&instance.data)) {
        auto check_bound = [&](std::string_view kw, int req1, int req2) -> bool {
            if (const Value* b = Member(schema, kw)) {
                if (const auto* bd = std::get_if<Decimal>(&b->data)) {
                    const int cmp = CompareCanonicalNumbers(dec->text, bd->text);
                    if (cmp != req1 && cmp != req2) {
                        return fail(kw, "Numeric value violates constraint");
                    }
                }
            }
            return true;
        };
        if (!check_bound("minimum", 1, 0)) return false;
        if (!check_bound("exclusiveMinimum", 1, 1)) return false;
        if (!check_bound("maximum", -1, 0)) return false;
        if (!check_bound("exclusiveMaximum", -1, -1)) return false;
        if (const Value* mul = Member(schema, "multipleOf")) {
            if (const auto* md = std::get_if<Decimal>(&mul->data)) {
                if (!schema_detail::IsMultipleOf(*dec, *md)) {
                    if (!fail("multipleOf", "Number is not a multiple of divisor")) return false;
                }
            }
        }
    }

    if (const auto* str = std::get_if<std::string>(&instance.data)) {
        const std::size_t cp_len = json_detail::Utf8ScalarCount(*str);
        if (const Value* mn = Member(schema, "minLength")) {
            std::size_t n = 0;
            if (schema_detail::NonNegativeSizeT(*mn, n) && cp_len < n) {
                if (!fail("minLength", "String shorter than minLength")) return false;
            }
        }
        if (const Value* mx = Member(schema, "maxLength")) {
            std::size_t n = 0;
            if (schema_detail::NonNegativeSizeT(*mx, n) && cp_len > n) {
                if (!fail("maxLength", "String longer than maxLength")) return false;
            }
        }
        if (const Value* pat = Member(schema, "pattern")) {
            if (const auto* pat_str = std::get_if<std::string>(&pat->data)) {
                const auto it = ctx.patterns->find(*pat_str);
                if (it == ctx.patterns->end() || !it->second.Match(*str)) {
                    if (!fail("pattern", "String does not match pattern")) return false;
                }
            }
        }
    }

    if (const auto* arr = std::get_if<Value::Array>(&instance.data)) {
        if (const Value* mn = Member(schema, "minItems")) {
            std::size_t n = 0;
            if (schema_detail::NonNegativeSizeT(*mn, n) && arr->size() < n) {
                if (!fail("minItems", "Array has fewer than minItems elements")) return false;
            }
        }
        if (const Value* mx = Member(schema, "maxItems")) {
            std::size_t n = 0;
            if (schema_detail::NonNegativeSizeT(*mx, n) && arr->size() > n) {
                if (!fail("maxItems", "Array exceeds maxItems elements")) return false;
            }
        }
        if (const Value* uq = Member(schema, "uniqueItems")) {
            if (const auto* b = std::get_if<bool>(&uq->data); b != nullptr && *b) {
                bool dup = false;
                for (std::size_t i = 0; i < arr->size() && !dup; ++i) {
                    for (std::size_t j = i + 1u; j < arr->size(); ++j) {
                        if (schema_detail::ValueDeepEqual((*arr)[i], (*arr)[j])) {
                            dup = true;
                            break;
                        }
                    }
                }
                if (dup && !fail("uniqueItems", "Array contains duplicate elements")) return false;
            }
        }
        std::size_t prefix_count = 0;
        if (const Value* prefix = Member(schema, "prefixItems")) {
            if (const auto* ps = std::get_if<Value::Array>(&prefix->data)) {
                prefix_count = ps->size();
                const std::size_t n = std::min(prefix_count, arr->size());
                sch_path.push_back("prefixItems");
                for (std::size_t i = 0; i < n; ++i) {
                    inst_path.push_back(std::to_string(i));
                    sch_path.push_back(std::to_string(i));
                    if (!ValidateNode((*ps)[i], (*arr)[i], depth + 1u, inst_path, sch_path, ctx)) {
                        all_ok = false;
                        if (!ctx.collect_all) {
                            sch_path.pop_back();
                            inst_path.pop_back();
                            sch_path.pop_back();
                            return false;
                        }
                    }
                    sch_path.pop_back();
                    inst_path.pop_back();
                }
                sch_path.pop_back();
            }
        }
        if (const Value* items = Member(schema, "items")) {
            sch_path.push_back("items");
            for (std::size_t i = prefix_count; i < arr->size(); ++i) {
                inst_path.push_back(std::to_string(i));
                if (!ValidateNode(*items, (*arr)[i], depth + 1u, inst_path, sch_path, ctx)) {
                    all_ok = false;
                    if (!ctx.collect_all) {
                        inst_path.pop_back();
                        sch_path.pop_back();
                        return false;
                    }
                }
                inst_path.pop_back();
            }
            sch_path.pop_back();
        }
    }

    if (const auto* inst_obj = std::get_if<Value::Object>(&instance.data)) {
        if (const Value* mn = Member(schema, "minProperties")) {
            std::size_t n = 0;
            if (schema_detail::NonNegativeSizeT(*mn, n) && inst_obj->size() < n) {
                if (!fail("minProperties", "Object has fewer than minProperties entries")) return false;
            }
        }
        if (const Value* mx = Member(schema, "maxProperties")) {
            std::size_t n = 0;
            if (schema_detail::NonNegativeSizeT(*mx, n) && inst_obj->size() > n) {
                if (!fail("maxProperties", "Object exceeds maxProperties entries")) return false;
            }
        }
        if (const Value* req = Member(schema, "required")) {
            if (const auto* req_arr = std::get_if<Value::Array>(&req->data)) {
                for (const auto& r : *req_arr) {
                    if (const auto* key = std::get_if<std::string>(&r.data)) {
                        if (Member(instance, *key) == nullptr) {
                            sch_path.push_back("required");
                            inst_path.push_back(*key);
                            const bool cont = fail("required", "Missing required property");
                            inst_path.pop_back();
                            sch_path.pop_back();
                            if (!cont) return false;
                        }
                    }
                }
            }
        }
        if (const Value* dep = Member(schema, "dependentRequired")) {
            if (const auto* dep_obj = std::get_if<Value::Object>(&dep->data)) {
                sch_path.push_back("dependentRequired");
                for (const auto& d : *dep_obj) {
                    if (Member(instance, d.first) != nullptr) {
                        if (const auto* deps = std::get_if<Value::Array>(&d.second.data)) {
                            sch_path.push_back(d.first);
                            for (const auto& need : *deps) {
                                if (const auto* need_key = std::get_if<std::string>(&need.data)) {
                                    if (Member(instance, *need_key) == nullptr) {
                                        inst_path.push_back(*need_key);
                                        const bool cont = fail("dependentRequired", "Missing dependent required property");
                                        inst_path.pop_back();
                                        if (!cont) {
                                            sch_path.pop_back();
                                            sch_path.pop_back();
                                            return false;
                                        }
                                    }
                                }
                            }
                            sch_path.pop_back();
                        }
                    }
                }
                sch_path.pop_back();
            }
        }
        if (const Value* pnames = Member(schema, "propertyNames")) {
            sch_path.push_back("propertyNames");
            for (const auto& entry : *inst_obj) {
                Value key_val{entry.first};
                inst_path.push_back(entry.first);
                if (!ValidateNode(*pnames, key_val, depth + 1u, inst_path, sch_path, ctx)) {
                    all_ok = false;
                    if (!ctx.collect_all) {
                        inst_path.pop_back();
                        sch_path.pop_back();
                        return false;
                    }
                }
                inst_path.pop_back();
            }
            sch_path.pop_back();
        }

        const Value* props = Member(schema, "properties");
        const Value* pat_props = Member(schema, "patternProperties");
        const Value* add_props = Member(schema, "additionalProperties");
        const auto* pat_obj = pat_props ? std::get_if<Value::Object>(&pat_props->data) : nullptr;

        for (const auto& entry : *inst_obj) {
            bool evaluated_by_prop = false;
            if (props != nullptr) {
                if (const Value* prop_schema = Member(*props, entry.first)) {
                    evaluated_by_prop = true;
                    sch_path.push_back("properties");
                    sch_path.push_back(entry.first);
                    inst_path.push_back(entry.first);
                    if (!ValidateNode(*prop_schema, entry.second, depth + 1u, inst_path, sch_path, ctx)) {
                        all_ok = false;
                        if (!ctx.collect_all) {
                            inst_path.pop_back();
                            sch_path.pop_back();
                            sch_path.pop_back();
                            return false;
                        }
                    }
                    inst_path.pop_back();
                    sch_path.pop_back();
                    sch_path.pop_back();
                }
            }
            if (pat_obj != nullptr) {
                for (const auto& pp : *pat_obj) {
                    const auto it = ctx.patterns->find(pp.first);
                    if (it != ctx.patterns->end() && it->second.Match(entry.first)) {
                        evaluated_by_prop = true;
                        sch_path.push_back("patternProperties");
                        sch_path.push_back(pp.first);
                        inst_path.push_back(entry.first);
                        if (!ValidateNode(pp.second, entry.second, depth + 1u, inst_path, sch_path, ctx)) {
                            all_ok = false;
                            if (!ctx.collect_all) {
                                inst_path.pop_back();
                                sch_path.pop_back();
                                sch_path.pop_back();
                                return false;
                            }
                        }
                        inst_path.pop_back();
                        sch_path.pop_back();
                        sch_path.pop_back();
                    }
                }
            }
            if (!evaluated_by_prop && add_props != nullptr) {
                sch_path.push_back("additionalProperties");
                inst_path.push_back(entry.first);
                if (!ValidateNode(*add_props, entry.second, depth + 1u, inst_path, sch_path, ctx)) {
                    all_ok = false;
                    if (!ctx.collect_all) {
                        inst_path.pop_back();
                        sch_path.pop_back();
                        return false;
                    }
                }
                inst_path.pop_back();
                sch_path.pop_back();
            }
        }
    }

    if (const Value* all_of = Member(schema, "allOf")) {
        if (const auto* arr = std::get_if<Value::Array>(&all_of->data)) {
            sch_path.push_back("allOf");
            for (std::size_t i = 0; i < arr->size(); ++i) {
                sch_path.push_back(std::to_string(i));
                if (!ValidateNode((*arr)[i], instance, depth + 1u, inst_path, sch_path, ctx)) {
                    all_ok = false;
                    if (!ctx.collect_all) {
                        sch_path.pop_back();
                        sch_path.pop_back();
                        return false;
                    }
                }
                sch_path.pop_back();
            }
            sch_path.pop_back();
        }
    }

    if (const Value* any_of = Member(schema, "anyOf")) {
        if (const auto* arr = std::get_if<Value::Array>(&any_of->data)) {
            bool any_ok = false;
            sch_path.push_back("anyOf");
            for (std::size_t i = 0; i < arr->size(); ++i) {
                sch_path.push_back(std::to_string(i));
                if (ProbeNode((*arr)[i], instance, depth + 1u, inst_path, sch_path, ctx)) {
                    any_ok = true;
                    sch_path.pop_back();
                    break;
                }
                sch_path.pop_back();
            }
            if (!any_ok) {
                if (!fail("anyOf", "Value matched none of anyOf branches")) {
                    sch_path.pop_back();
                    return false;
                }
            }
            sch_path.pop_back();
        }
    }

    if (const Value* one_of = Member(schema, "oneOf")) {
        if (const auto* arr = std::get_if<Value::Array>(&one_of->data)) {
            std::size_t matches = 0;
            sch_path.push_back("oneOf");
            for (std::size_t i = 0; i < arr->size(); ++i) {
                sch_path.push_back(std::to_string(i));
                if (ProbeNode((*arr)[i], instance, depth + 1u, inst_path, sch_path, ctx)) {
                    ++matches;
                }
                sch_path.pop_back();
            }
            if (matches != 1u) {
                if (!fail("oneOf", matches == 0u ? "Value matched none of oneOf branches" : "Value matched multiple oneOf branches")) {
                    sch_path.pop_back();
                    return false;
                }
            }
            sch_path.pop_back();
        }
    }

    if (const Value* not_kw = Member(schema, "not")) {
        sch_path.push_back("not");
        if (ProbeNode(*not_kw, instance, depth + 1u, inst_path, sch_path, ctx)) {
            if (!fail("not", "Value matched forbidden 'not' schema")) {
                sch_path.pop_back();
                return false;
            }
        }
        sch_path.pop_back();
    }

    if (const Value* if_kw = Member(schema, "if")) {
        sch_path.push_back("if");
        const bool cond = ProbeNode(*if_kw, instance, depth + 1u, inst_path, sch_path, ctx);
        sch_path.pop_back();
        const Value* branch = cond ? Member(schema, "then") : Member(schema, "else");
        const char* branch_kw = cond ? "then" : "else";
        if (branch != nullptr) {
            sch_path.push_back(branch_kw);
            if (!ValidateNode(*branch, instance, depth + 1u, inst_path, sch_path, ctx)) {
                all_ok = false;
                if (!ctx.collect_all) {
                    sch_path.pop_back();
                    return false;
                }
            }
            sch_path.pop_back();
        }
    }

    return all_ok;
}

} // namespace

bool JsonSchema::Create(
    const Value& root_schema,
    JsonSchema& out,
    std::string* error
) {
    auto compiled = std::make_shared<Storage>();
    compiled->root = root_schema;
    std::string err;
    if (!schema_detail::CollectRegexes(compiled->root, compiled->patterns, err)) {
        if (error != nullptr) *error = std::move(err);
        return false;
    }
    out.storage_ = std::move(compiled);
    return true;
}

bool JsonSchema::CreateFromJson(
    std::string_view schema_json,
    JsonSchema& out,
    std::string* error,
    JsonLimits limits
) {
    Value parsed;
    JsonDiagnostic diag;
    if (ParseJson(schema_json, parsed, &diag, limits) != JsonError::NONE) {
        if (error != nullptr) *error = diag.message;
        return false;
    }
    return Create(parsed, out, error);
}

const Value* JsonSchema::Root() const noexcept {
    return storage_ ? &storage_->root : nullptr;
}

bool JsonSchema::Validate(
    const Value& instance,
    SchemaViolation* first_violation,
    std::vector<SchemaViolation>* all_violations,
    std::size_t max_depth
) const {
    return ValidateRef("#", instance, first_violation, all_violations, max_depth);
}

bool JsonSchema::ValidateRef(
    std::string_view schema_ref,
    const Value& instance,
    SchemaViolation* first_violation,
    std::vector<SchemaViolation>* all_violations,
    std::size_t max_depth
) const {
    if (!storage_) {
        SchemaViolation v{"", std::string(schema_ref), "$schema", "JsonSchema is not initialized"};
        if (first_violation != nullptr) *first_violation = v;
        if (all_violations != nullptr) all_violations->push_back(std::move(v));
        return false;
    }
    const Value* target = schema_detail::ResolveJsonPointer(storage_->root, schema_ref);
    if (target == nullptr) {
        SchemaViolation v{"", std::string(schema_ref), "$ref", "Schema reference target not found"};
        if (first_violation != nullptr) *first_violation = v;
        if (all_violations != nullptr) all_violations->push_back(std::move(v));
        return false;
    }
    std::vector<SchemaViolation> collected;
    ValidationContext ctx{
        &storage_->root,
        &storage_->patterns,
        max_depth,
        all_violations != nullptr,
        first_violation,
        &collected,
        false
    };
    std::vector<std::string> inst_path;
    std::vector<std::string> sch_path{std::string(schema_ref)};
    const bool ok = ValidateNode(*target, instance, 0, inst_path, sch_path, ctx);
    if (all_violations != nullptr) {
        all_violations->insert(
            all_violations->end(),
            std::make_move_iterator(collected.begin()),
            std::make_move_iterator(collected.end())
        );
    }
    return ok;
}

} // namespace worldloom::core
