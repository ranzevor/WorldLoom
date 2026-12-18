#pragma once
#include "play.hpp"
#include <worldloom/core/common_schema.hpp>
namespace worldloom::apps::agent_protocol {
using namespace core;
using sub_detail::DecI64;
inline Value Object(Value::Object properties, std::initializer_list<const char*> required) {
    Value::Array keys;
    for (auto key : required) keys.emplace_back(key);
    return Value(Value::Object{{"type",Value("object")},{"properties",Value(std::move(properties))},
        {"required",Value(std::move(keys))},{"additionalProperties",Value(false)}});
}

inline Value Choice(std::initializer_list<const char*> options) {
    Value::Array values;
    for (auto option : options) values.emplace_back(option);
    return Value(Value::Object{{"type",Value("string")},{"enum",Value(std::move(values))}});
}

inline Value Type(const char* name) {
    return Value(Value::Object{{"type",Value(name)}});
}

inline Value IdentifierOrCount() {
    return Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
}

} // namespace worldloom::apps::agent_protocol

namespace worldloom::apps::agent_reply {
using namespace core;
inline ServiceResult Fail(int status, std::string reason, std::string code = "invalid_command") {
    return {status,{},std::move(reason),std::move(code)};
}

inline ServiceResult Reply(Value::Object body) {
    body.emplace_back("ok",Value(true));
    return {200,Value(std::move(body)),{},{}};
}

inline void Set(Value::Object& body, std::string_view field, Value value) {
    for (auto& [name,item] : body) {
        if (name==field) { item=std::move(value); return; }
    }
    body.emplace_back(std::string(field),std::move(value));
}

inline std::string Text(const Value& value, std::string_view name) {
    std::string text;
    (void)common_detail::ReadString(value,name,text);
    return text;
}

inline bool Enabled(const Value& value, std::string_view name) {
    bool enabled{};
    return common_detail::ReadBool(value,name,enabled) && enabled;
}

} // namespace worldloom::apps::agent_reply
