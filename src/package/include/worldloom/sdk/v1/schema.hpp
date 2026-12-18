#pragma once
#include "value.hpp"
#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json_schema.hpp>
namespace worldloom::apps::authoring_schema {
using core::Value;
using core::i64;
using sub_detail::DecI64;
inline std::string Str(const Value& obj, std::string_view key) {
    std::string text;
    (void)core::common_detail::ReadString(obj, key, text);
    return text;
}

inline Value ObjectSchema(Value::Object properties, bool require_all = true) {
    Value::Array required;
    if (require_all)
        for (const auto& [name, _] : properties) required.emplace_back(name);
    return Value(Value::Object{{"type", Value("object")}, {"properties", Value(std::move(properties))},
                               {"required", Value(std::move(required))}, {"additionalProperties", Value(false)}});
}

inline Value TextSchema() {
    return Value(Value::Object{{"type", Value("string")}});
}

inline Value Enum(Value::Array values) {
    return Value(Value::Object{{"type", Value("string")}, {"enum", Value(std::move(values))}});
}

inline Value Sequence(Value item, i64 limit = 32) {
    return Value(Value::Object{{"type", Value("array")}, {"items", std::move(item)}, {"maxItems", DecI64(limit)}});
}

inline bool Validate(const Value& proposal, const Value& schema, std::string& error) {
    core::JsonSchema validator;
    core::SchemaViolation issue;
    if (!core::JsonSchema::Create(schema, validator, &error)) return false;
    if (validator.Validate(proposal, &issue)) return true;
    error = "提案 " + issue.instance_path + " 不符合约定 " + issue.keyword + " " + issue.message;
    return false;
}

} // namespace worldloom::apps::authoring_schema
