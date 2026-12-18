#pragma once
#include <worldloom/core/json.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <cmath>
#include <cstdlib>
#include <charconv>
#include <optional>
#include <limits>
namespace worldloom::apps {
namespace sub_detail {

[[nodiscard]] inline core::Value DecI64(std::int64_t val) {
    std::string norm;
    (void)core::NormalizeNumber(std::to_string(val), norm);
    return core::Value{core::Decimal{std::move(norm)}};
}

[[nodiscard]] inline core::Value DecU64(std::uint64_t val) {
    std::string norm;
    (void)core::NormalizeNumber(std::to_string(val), norm);
    return core::Value{core::Decimal{std::move(norm)}};
}

[[nodiscard]] inline core::Value DecF64(double val) {
    if (!std::isfinite(val)) return {};
    std::array<char,64> buffer{};
    const auto result=std::to_chars(buffer.data(),buffer.data()+buffer.size(),val);
    std::string norm;
    if (result.ec!=std::errc{} ||
        core::NormalizeNumber(std::string_view(buffer.data(),static_cast<std::size_t>(result.ptr-buffer.data())),norm)!=core::ValueError::NONE)
        return {};
    return core::Value{core::Decimal{std::move(norm)}};
}

[[nodiscard]] inline bool ParseI64Text(std::string_view raw, std::int64_t& out) noexcept {
    return core::ParseJsonInteger(raw, out);
}

[[nodiscard]] inline bool ReadI64Json(const core::Value& obj, std::string_view key, std::int64_t& out) {
    const core::Value* m = core::Member(obj, key);
    if (!m) return false;
    if (const auto* d = std::get_if<core::Decimal>(&m->data)) return ParseI64Text(d->text, out);
    if (const auto* s = std::get_if<std::string>(&m->data)) return ParseI64Text(*s, out);
    return false;
}

[[nodiscard]] inline bool ReadU64Json(const core::Value& obj, std::string_view key, std::uint64_t& out) {
    const auto* value = core::Member(obj, key);
    if (!value) return false;
    if (const auto* d = std::get_if<core::Decimal>(&value->data)) return core::ParseJsonInteger(d->text, out);
    if (const auto* text = std::get_if<std::string>(&value->data)) return core::ParseJsonInteger(*text, out);
    return false;
}

[[nodiscard]] inline bool ReadF64Json(const core::Value& obj, std::string_view key, double& out) {
    const core::Value* m = core::Member(obj, key);
    if (!m) return false;
    std::string txt;
    if (const auto* d = std::get_if<core::Decimal>(&m->data)) txt = d->text;
    else if (const auto* s = std::get_if<std::string>(&m->data)) txt = *s;
    else return false;
    double number{};
    const auto [end,code]=std::from_chars(txt.data(),txt.data()+txt.size(),number);
    if (code!=std::errc{} || end!=txt.data()+txt.size() || !std::isfinite(number)) return false;
    out=number;
    return true;
}

[[nodiscard]] inline std::string HexEncode(std::string_view bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (unsigned char c : bytes) {
        out.push_back(kHex[(c >> 4) & 0xFu]);
        out.push_back(kHex[c & 0xFu]);
    }
    return out;
}

[[nodiscard]] inline bool HexDecode(std::string_view hex, std::string& out) {
    if ((hex.size() & 1u) != 0u) return false;
    auto nib = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
        if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
        return -1;
    };
    out.clear();
    out.reserve(hex.size() / 2u);
    for (std::size_t i = 0; i < hex.size(); i += 2u) {
        const int hi = nib(hex[i]);
        const int lo = nib(hex[i + 1u]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

[[nodiscard]] inline core::Value PropToJson(const kernel::PropertyValue& pv) {
    const auto& st = pv.StorageValue();
    if (std::holds_alternative<bool>(st)) return core::Value{std::get<bool>(st)};
    if (std::holds_alternative<core::i64>(st)) return DecI64(std::get<core::i64>(st));
    if (std::holds_alternative<core::u64>(st)) return DecU64(std::get<core::u64>(st));
    if (std::holds_alternative<core::f64>(st)) return DecF64(std::get<core::f64>(st));
    if (std::holds_alternative<std::string>(st)) return core::Value{std::get<std::string>(st)};
    return core::Value{};
}

[[nodiscard]] inline bool JsonToProp(std::string_view kind, const core::Value& v, kernel::PropertyValue& out) {
    if (kind == "bool") {
        if (const auto* b = std::get_if<bool>(&v.data)) { out = kernel::PropertyValue(*b); return true; }
        if (const auto* s = std::get_if<std::string>(&v.data)) {
            if (*s == "true" || *s == "1") { out = kernel::PropertyValue(true); return true; }
            if (*s == "false" || *s == "0") { out = kernel::PropertyValue(false); return true; }
        }
        return false;
    }
    if (kind == "real") {
        double dv = 0.0;
        if (ReadF64Json(core::Value(core::Value::Object{{"v", v}}), "v", dv)) {
            out = kernel::PropertyValue(core::f64{dv});
            return true;
        }
        return false;
    }
    if (kind == "text") {
        if (const auto* s = std::get_if<std::string>(&v.data)) { out = kernel::PropertyValue(*s); return true; }
        if (const auto* d = std::get_if<core::Decimal>(&v.data)) { out = kernel::PropertyValue(d->text); return true; }
        if (const auto* b = std::get_if<bool>(&v.data)) { out = kernel::PropertyValue(std::string(*b ? "true" : "false")); return true; }
        return false;
    }
    std::int64_t iv = 0;
    if (ReadI64Json(core::Value(core::Value::Object{{"v", v}}), "v", iv)) {
        out = kernel::PropertyValue(core::i64{iv});
        return true;
    }
    return false;
}

[[nodiscard]] inline std::optional<core::i64> ReadSnapI64(
    const kernel::WorldSnapshot& snap,
    kernel::PersistentIdentity ent,
    core::u32 fid
) noexcept {
    const auto v = snap.ReadField(ent, fid);
    if (!v.has_value()) return std::nullopt;
    if (const auto* s = std::get_if<core::i64>(&v->StorageValue())) return *s;
    if (const auto* u = std::get_if<core::u64>(&v->StorageValue())) return static_cast<core::i64>(*u);
    if (const auto* r = std::get_if<core::f64>(&v->StorageValue())) return static_cast<core::i64>(*r);
    return std::nullopt;
}

[[nodiscard]] inline std::optional<double> ReadSnapF64(
    const kernel::WorldSnapshot& snap,
    kernel::PersistentIdentity ent,
    core::u32 fid
) noexcept {
    const auto v = snap.ReadField(ent, fid);
    if (!v.has_value()) return std::nullopt;
    if (const auto* r = std::get_if<core::f64>(&v->StorageValue())) return *r;
    if (const auto* s = std::get_if<core::i64>(&v->StorageValue())) return static_cast<double>(*s);
    if (const auto* u = std::get_if<core::u64>(&v->StorageValue())) return static_cast<double>(*u);
    return std::nullopt;
}

} // namespace sub_detail
} // namespace worldloom::apps
