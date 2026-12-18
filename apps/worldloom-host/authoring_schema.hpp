#pragma once
#include <worldloom/sdk/v1/schema.hpp>

#include "../worldloom-runtime/world_session.hpp"
#include "../worldloom-runtime/runtime_support.hpp"
#include <worldloom/core/json_schema.hpp>

namespace worldloom::apps::authoring_schema {

using core::Value;
using core::i64;
using sub_detail::DecI64;

inline std::string Json(const Value& value) {
    std::string text;
    if (core::SerializeCanonicalJson(value,text,nullptr,runtime_detail::HostJsonLimits()) != core::JsonError::NONE) return {};
    return text;
}

struct OpeningSubject {
    core::u64 id{};
    const Value* entry{};
    const Value* batch{};

    static const Value::Array& Members(const Value& source,std::string_view key) {
        static const Value::Array empty;
        const auto* field=core::Member(source,key);
        const auto* list=field?std::get_if<Value::Array>(&field->data):nullptr;
        return list?*list:empty;
    }

    [[nodiscard]] static OpeningSubject Find(const Value& proposal,const Value& ref) {
        const auto& ordinary=Members(proposal,"entities");
        core::u64 number{};
        const auto* text=std::get_if<std::string>(&ref.data);
        const auto* decimal=std::get_if<core::Decimal>(&ref.data);
        if (decimal || text) (void)core::ParseJsonInteger(decimal?decimal->text:*text,number);
        if (number && number<=ordinary.size()) return {number,&ordinary[static_cast<std::size_t>(number-1)],nullptr};
        OpeningSubject found;
        bool ambiguous{};
        const auto consider=[&](core::u64 id,const Value& member,const Value* batch) {
            if (!text || text->empty() || Str(member,"name")!=*text) return;
            if (found.entry) ambiguous=true;
            found={id,&member,batch};
        };
        if (text) for (std::size_t i=0;i<ordinary.size();++i)
            consider(i+1,ordinary[i],nullptr);
        for (const auto& batch:Members(proposal,"population")) for (const auto& member:Members(batch,"roster")) {
            core::u64 id{};
            if (!sub_detail::ReadU64Json(member,"id",id) || !id) continue;
            if (number==id) return {id,&member,&batch};
            consider(id,member,&batch);
        }
        return ambiguous?OpeningSubject{}:found;
    }

    [[nodiscard]] std::string Name() const { return entry?Str(*entry,"name"):std::string{}; }
    [[nodiscard]] std::string Category() const {
        if (!entry) return {};
        return batch?Str(*batch,"kind"):Str(*entry,"category");
    }
};

inline bool Empty(std::string_view text) {
    return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

} // namespace worldloom::apps::authoring_schema
