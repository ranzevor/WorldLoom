#pragma once

#include <worldloom/package/objective.hpp>
#include <map>

namespace worldloom::apps::blueprint_play {

struct RoleMetric {
    using Value=core::Value;
    using Object=Value::Object;
    using Array=Value::Array;
    using Reading=std::optional<package::ObjectiveCondition::Reading>;

    package::ObjectiveCondition criterion;
    std::string category;
    bool generated_only{},throughout{};
    Value definition;

    static Value Schema(const Value& id) {
        const auto text=Value(Object{{"type",Value("string")}});
        const auto number=Value(Object{{"type",Value("number")}});
        const auto flag=Value(Object{{"type",Value("boolean")}});
        const auto scalar=Value(Object{{"type",Value(Array{Value("string"),Value("number"),Value("boolean")})}});
        const auto compare=Value(Object{{"enum",Value(Array{Value("eq"),Value("ne"),Value("gt"),Value("gte"),Value("lt"),Value("lte")})}});
        const auto subset=Value(Object{{"type",Value("array")},{"items",id},{"minItems",Value(core::Decimal{"1"})},
            {"maxItems",Value(core::Decimal{"512"})}});
        const auto object=[](Object fields,Array required) {
            return Value(Object{{"type",Value("object")},{"properties",Value(std::move(fields))},
                {"required",Value(std::move(required))},{"additionalProperties",Value(false)}});
        };
        auto predicate=object({{"field_id",id},{"op",compare},{"value",scalar},{"tolerance",number}},
            {Value("field_id"),Value("op"),Value("value")});
        const auto metric=Value(Object{{"enum",Value(Array{Value("count"),Value("mean"),Value("max"),Value("min"),
            Value("sum"),Value("any"),Value("all"),Value("relations"),Value("field"),Value("present"),Value("time")})}});
        return object({{"metric",metric},{"op",compare},{"value",scalar},{"tolerance",number},
            {"throughout",flag},{"where",std::move(predicate)},{"category",text},{"generated_only",flag},{"field_id",id},
            {"entity_id",id},{"entities",subset},{"from",id},{"to",id},{"type_id",id},{"label",text}},
            {Value("metric"),Value("op"),Value("value")});
    }

    template<class Known>
    bool Read(const Value& input,const std::map<core::u32,std::string>& visible,const Known& known,
              bool allow_links,const std::string& visible_label,std::string& error) {
        const auto fail=[&](std::string message){error=std::move(message);return false;};
        const auto* fields=std::get_if<Object>(&input.data);
        if (!fields) return fail("量度目标需要一组条件");
        Object options;
        for (const auto& [name,item]:*fields) {
            if (name=="category") {
                if (!core::common_detail::ReadString(input,name,category) || category.empty() || !core::ValidUtf8(category,96))
                    return fail("请填写有效的类别名称");
            } else if (name=="throughout" || name=="generated_only") {
                if (!core::common_detail::ReadBool(input,name,name=="throughout"?throughout:generated_only))
                    return fail("过程约束和生成对象筛选应使用开关");
            } else options.emplace_back(name,item);
        }
        if (!criterion.Read(Value(std::move(options)),error)) return false;
        const auto& metric=criterion.Metric();
        if (metric=="revision") return fail("职责目标不能用内部修订编号判断");
        const bool aggregate=metric!="relations" && metric!="present" && metric!="time" && metric!="field";
        if ((!category.empty() || generated_only) && !aggregate) return fail("类别与生成来源仅用于统计对象");
        if (metric=="relations") {
            std::string label;
            (void)core::common_detail::ReadString(input,"label",label);
            if (!allow_links || (!label.empty() && !visible_label.empty() && label!=visible_label))
                return fail("该角色不能按指定关系进行统计");
        }
        const auto number=[](const Value& value,auto& id) {
            const auto* text=std::get_if<std::string>(&value.data);
            if (!text) if (const auto* d=std::get_if<core::Decimal>(&value.data)) text=&d->text;
            return text && core::ParseJsonInteger(*text,id) && id;
        };
        for (const auto* name:{"entity_id","from","to"}) if (const auto* value=core::Member(input,name)) {
            core::u64 id{};
            if (!number(*value,id) || !known(id)) return fail("量度引用了不可见的对象");
        }
        if (const auto* ids=core::Member(input,"entities")) {
            for (const auto& value:std::get<Array>(ids->data)) {
                core::u64 id{};
                if (!number(value,id) || !known(id)) return fail("量度范围包含不可见的对象");
            }
        }
        const auto check=[&](const Value& spec,const std::string& kind) {
            const auto* value=core::Member(spec,"value");
            if (kind=="int" || kind=="real") return value && std::holds_alternative<core::Decimal>(value->data);
            const auto* op=core::Member(spec,"op");
            return value && op && (*op==Value("eq") || *op==Value("ne")) && !core::Member(spec,"tolerance") &&
                (kind=="bool"?std::holds_alternative<bool>(value->data):kind=="text" && std::holds_alternative<std::string>(value->data));
        };
        const auto kind_of=[&](const Value& spec) {
            core::u32 id{};
            const auto* field=core::Member(spec,"field_id");
            return field && number(*field,id) && visible.contains(id)?visible.at(id):std::string{};
        };
        const auto kind=kind_of(input);
        if (core::Member(input,"field_id") && kind.empty()) return fail("量度属性不在角色可见范围");
        if (const auto* where=core::Member(input,"where");where && !check(*where,kind_of(*where)))
            return fail("筛选条件需要可见属性和相符的取值类型");
        if ((metric=="sum" || metric=="min" || metric=="max" || metric=="mean") && kind!="int" && kind!="real")
            return fail("统计量需要整数或小数属性");
        if ((metric=="all" || metric=="any") && kind!="bool") return fail("全部或任一成立需要开关属性");
        if (!check(input,metric=="field"?kind:metric=="present" || metric=="all" || metric=="any"?"bool":"real"))
            return fail("目标值类型与所选量度不符");
        definition=input;
        return true;
    }
};

} // namespace worldloom::apps::blueprint_play
