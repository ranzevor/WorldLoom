#pragma once
#include "spatial_neighbors.hpp"
#include "blueprint_play.hpp"
#include "runtime_support.hpp"
#include <type_traits>

namespace worldloom::apps::blueprint_play::observation {
using namespace core;
using namespace kernel;
using sub_detail::ReadU64Json;

inline bool ValueMatches(const std::optional<PropertyValue>& value,const Condition& c) {
    if (!value || value->Kind()!=c.value.Kind()) return false;
    if (c.op=="eq") return *value==c.value;
    if (c.op=="ne") return *value!=c.value;
    const auto compare=[&](auto a,auto b) {
        if (c.op=="lt") return a<b;
        if (c.op=="lte") return a<=b;
        if (c.op=="gt") return a>b;
        return c.op=="gte" && a>=b;
    };
    if (const auto* n=std::get_if<i64>(&value->StorageValue()))
        return compare(*n,std::get<i64>(c.value.StorageValue()));
    if (const auto* n=std::get_if<f64>(&value->StorageValue()))
        return compare(*n,std::get<f64>(c.value.StorageValue()));
    return false;
}

// Observation pagination follows identity order. World time keeps advancing
// when moving to the next page. expected_revision requests a fixed boundary.
struct ViewQuery {
    struct Filter { u32 field{};std::string operation;Value value; };
    struct EdgeFilter {u64 entity{};std::string direction,label;};
    std::string name,category;
    std::set<u64> objects;
    std::set<u32> fields;
    std::vector<Filter> conditions;
    std::optional<EdgeFilter> adjacent;
    std::optional<spatial::Neighborhood> space;
    u64 center{};
    std::optional<bool> generated;
    u64 after{},limit{192},link_after{},link_limit{512};
    RuleId rule{};
    bool only_selected{};

    bool Read(const Value& input,std::string& error) {
        const auto* properties=std::get_if<Value::Object>(&input.data);
        const auto fail=[&](std::string reason){error=std::move(reason);return false;};
        if (!properties) return fail("观察范围需要一个对象");
        const auto take=[&](const Value& value,auto& results) {
            using Id=typename std::remove_reference_t<decltype(results)>::value_type;
            const auto* list=std::get_if<Value::Array>(&value.data);
            if (!list || list->empty() || list->size()>512) return false;
            for (const auto& raw:*list) {
                u64 id{};
                if (!ReadU64Json(Value(Value::Object{{"id",raw}}),"id",id) || !id || !std::in_range<Id>(id) ||
                    !results.insert(static_cast<Id>(id)).second) return false;
            }
            return true;
        };
        for (const auto& [key,value]:*properties) {
            if (key=="name" && common_detail::ReadString(input,key,name) && ValidUtf8(name,256)) continue;
            if (key=="category" && common_detail::ReadString(input,key,category) && ValidUtf8(category,96)) continue;
            if (key=="generated" && common_detail::ReadBool(input,key,generated.emplace())) continue;
            if (key=="after" && ReadU64Json(input,key,after)) continue;
            if (key=="limit" && ReadU64Json(input,key,limit) && limit && limit<=512) continue;
            if (key=="link_after" && ReadU64Json(input,key,link_after)) continue;
            if (key=="link_limit" && ReadU64Json(input,key,link_limit) && link_limit && link_limit<=2048) continue;
            if (key=="objects" && take(value,objects)) continue;
            if (key=="fields" && take(value,fields)) continue;
            if (key=="space") {
                if (!space.emplace().Read(value,error)) return false;
                continue;
            }
            if (key=="center" && ReadU64Json(input,key,center) && center) continue;
            if (key=="target_rule") {
                u64 id{};
                if (!ReadU64Json(input,key,id) || !id || !std::in_range<RuleId>(id))
                    return fail("请选择要查找目标的行动编号");
                rule=static_cast<RuleId>(id);
                continue;
            }
            if (key=="adjacent") {
                auto& links=adjacent.emplace();
                links.direction=Member(value,"direction")?ReadText(value,"direction"):"both";
                if (!ReadU64Json(value,"entity_id",links.entity) || !links.entity ||
                    (links.direction!="out" && links.direction!="in" && links.direction!="both") ||
                    (Member(value,"label") && (!common_detail::ReadString(value,"label",links.label) ||
                        links.label.empty() || !ValidUtf8(links.label,256)))) return fail("请选择相邻对象和关系方向");
                continue;
            }
            if (key=="where") {
                const auto* clauses=std::get_if<Value::Array>(&value.data);
                if (!clauses || clauses->empty() || clauses->size()>16) return fail("请给出 1 至 16 条属性条件");
                for (const auto& clause:*clauses) {
                    u64 field{};
                    auto op=ReadText(clause,"op");
                    const auto* criterion=Member(clause,"value");
                    const bool presence=op=="present" || op=="absent";
                    if (!ReadU64Json(clause,"field_id",field) || !field || !std::in_range<u32>(field) ||
                        (!presence && op!="eq" && op!="ne" && op!="gt" && op!="lt" && op!="gte" && op!="lte") ||
                        (presence?criterion!=nullptr:criterion==nullptr))
                        return fail("属性条件需要属性编号、运算符和相应的比较值");
                    conditions.push_back({static_cast<u32>(field),std::move(op),criterion?*criterion:Value{}});
                }
                continue;
            }
            return fail("观察参数无效 "+key);
        }
        if (center && !space) return fail("中心对象需要相应的邻域设置");
        only_selected=space.has_value() || !name.empty() || !category.empty() || !objects.empty() || !conditions.empty() ||
            adjacent.has_value() || generated.has_value() || rule;
        return true;
    }
    static std::string ReadText(const Value& row,const char* key) {
        std::string text;
        (void)common_detail::ReadString(row,key,text);
        return text;
    }

    [[nodiscard]] bool MatchesObject(u64 id,std::string_view title,std::string_view group,bool born,
                                     const std::set<u64>& neighbors) const {
        return (objects.empty() || objects.contains(id)) && (!adjacent || neighbors.contains(id)) &&
            (!generated || born==*generated) && (category.empty() || category==group) &&
            (name.empty() || title.find(name)!=title.npos || std::to_string(id)==name);
    }

    [[nodiscard]] bool MatchesFields(const RuntimeWorld& world,const auto& properties,const auto& can_read) const {
        for (const auto& filter:conditions) {
            if (!world.field_defs.contains(filter.field) || !can_read(filter.field)) return false;
            const auto at=properties.find(filter.field);
            if (filter.operation=="absent" || filter.operation=="present") {
                if ((at!=properties.end())!=(filter.operation=="present")) return false;
                continue;
            }
            if (at==properties.end()) return false;
            Condition test;
            test.op=filter.operation;
            if (!sub_detail::JsonToProp(world.field_defs.at(filter.field).kind,filter.value,test.value) ||
                !ValueMatches(at->second,test)) return false;
        }
        return true;
    }
};

} // namespace worldloom::apps::blueprint_play::observation
