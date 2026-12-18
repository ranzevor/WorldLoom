#pragma once
#include <worldloom/core/common_schema.hpp>
namespace worldloom::apps::opening_value {
using namespace core;
inline bool Fail(std::string& error, std::string reason) {
    error=std::move(reason);
    return false;
}

inline std::string Text(const Value& value, std::string_view key) {
    std::string result;
    (void)common_detail::ReadString(value,key,result);
    return result;
}

inline Value* Field(Value& value,std::string_view key) {
    if (auto* entries=std::get_if<Value::Object>(&value.data))
        for (auto& [name,item] : *entries) if (name==key) return &item;
    return nullptr;
}

inline Value& Put(Value& value, std::string_view key, Value item) {
    if (auto* previous=Field(value,key)) {
        *previous=std::move(item);
        return *previous;
    }
    return std::get<Value::Object>(value.data).emplace_back(std::string(key),std::move(item)).second;
}

} // namespace worldloom::apps::opening_value
