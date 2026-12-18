#pragma once

#include <worldloom/core/json.hpp>
#include <map>
#include <string>

namespace worldloom::apps::computation {

struct ExecutionBindings {
    using Value=core::Value;
    std::map<std::string,std::string> artifacts;
    std::string issue;

    static const Value::Array& Rows(const Value& item,const char* key) {
        static const Value::Array empty;
        const auto* raw=core::Member(item,key);
        const auto* list=raw?std::get_if<Value::Array>(&raw->data):nullptr;
        return list?*list:empty;
    }
    bool Fail(std::string message) {
        issue=std::move(message);
        return false;
    }

    bool Include(const Value& model,unsigned depth=0) {
        if (depth>8) return Fail("组合模型层数超过交付范围");
        const auto text=[&](const char* key) {
            const auto* raw=core::Member(model,key);
            const auto* value=raw?std::get_if<std::string>(&raw->data):nullptr;
            return value?*value:std::string{};
        };
        const auto profile=text("profile");
        if (profile=="registered_i64") {
            const auto binding=text("binding"),artifact=text("artifact");
            if (binding.empty() || artifact.empty()) return Fail("登记计算缺少绑定或制品身份");
            const auto [it,added]=artifacts.emplace(binding,artifact);
            if (!added && it->second!=artifact) return Fail("同一执行绑定指向不同制品");
        } else if (profile=="composition") {
            for (const auto& node:Rows(model,"nodes")) {
                const auto* child=core::Member(node,"model");
                if (!child) return Fail("组合节点缺少计算模型");
                if (!Include(*child,depth+1)) return false;
            }
        }
        return true;
    }

    bool Graph(const Value* program) {
        if (program) for (const auto& model:Rows(*program,"models")) if (!Include(model)) return false;
        return true;
    }

    bool World(const Value& world) {
        if (!Graph(core::Member(world,"semantics"))) return false;
        for (const auto& rule:Rows(world,"rules")) {
            if (!Graph(core::Member(rule,"computation"))) return false;
            for (const auto& change:Rows(rule,"population"))
                if (!Graph(core::Member(change,"computation"))) return false;
        }
        return true;
    }

    Value Describe() const {
        Value::Array rows;
        for (const auto& [key,digest]:artifacts)
            rows.emplace_back(Value::Object{{"binding",Value(key)},{"artifact",Value(digest)}});
        return Value(std::move(rows));
    }
};

} // namespace worldloom::apps::computation
