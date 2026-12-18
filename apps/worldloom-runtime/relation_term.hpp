#pragma once

#include <worldloom/core/json.hpp>
#include <worldloom/kernel/world_relations.hpp>

#include <worldloom/core/common_schema.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>
#include <vector>
#include <limits>
#include <string>
#include <string_view>

namespace worldloom::apps {

struct RelationField {
    std::string name,kind,unit;
    bool operator==(const RelationField&) const=default;
    [[nodiscard]] kernel::PropertyValueKind Kind() const {
        using K=kernel::PropertyValueKind;
        if (kind=="bool") return K::BOOLEAN;
        if (kind=="int") return K::SIGNED_INTEGER;
        if (kind=="real") return K::REAL;
        if (kind=="text") return K::TEXT;
        return K::NONE;
    }
    static bool Read(const core::Value* rows,std::vector<RelationField>& fields) {
        fields.clear();
        if (!rows) return true;
        const auto* list=std::get_if<core::Value::Array>(&rows->data);
        if (!list || list->size()>63) return false;
        std::set<std::string> names;
        for (const auto& row:*list) {
            auto& item=fields.emplace_back();
            const auto* record=std::get_if<core::Value::Object>(&row.data);
            if (!record || !core::common_detail::ReadString(row,"name",item.name) ||
                !core::common_detail::ReadString(row,"kind",item.kind) ||
                (core::Member(row,"unit") && !core::common_detail::ReadString(row,"unit",item.unit)) ||
                record->size()!=(core::Member(row,"unit")?3u:2u) || item.name.find(':')!=item.name.npos ||
                item.name.find_first_not_of(" \t\n\r")==item.name.npos ||
                !core::ValidUtf8(item.name,64) || !core::ValidUtf8(item.unit,24) ||
                item.Kind()==kernel::PropertyValueKind::NONE || !names.insert(item.name).second) return false;
        }
        return true;
    }
    static core::Value Write(const std::vector<RelationField>& fields) {
        core::Value::Array rows;
        for (const auto& field:fields) {
            core::Value::Object row{{"name",core::Value(field.name)},{"kind",core::Value(field.kind)}};
            if (!field.unit.empty()) row.emplace_back("unit",core::Value(field.unit));
            rows.emplace_back(std::move(row));
        }
        return core::Value(std::move(rows));
    }

    static const kernel::RelationAttributeDefinition* Find(const kernel::RelationState* graph,
        kernel::RelationTypeKey type,std::string_view name) {
        if (!graph) return nullptr;
        const auto it=graph->options.types.find(type);
        if (it!=graph->options.types.end())
            for (const auto& [n,field]:it->second.attributes) if (n>1 && field.meaning==name) return &field;
        return nullptr;
    }

    static bool Convert(const core::Value& value,kernel::PropertyValueKind kind,kernel::PropertyValue& out) {
        using K=kernel::PropertyValueKind;
        if (const auto* v=std::get_if<bool>(&value.data);v && kind==K::BOOLEAN) {
            out=kernel::PropertyValue(*v);
            return true;
        }
        if (const auto* text=std::get_if<std::string>(&value.data);text && kind==K::TEXT) {
            if (!core::ValidUtf8(*text,2048)) return false;
            out=kernel::PropertyValue(*text);
            return true;
        }
        if (const auto* number=std::get_if<core::Decimal>(&value.data)) {
            if (kind==K::SIGNED_INTEGER) {
                core::i64 n{};
                if (!core::ParseJsonInteger(number->text,n) || n>9007199254740991LL || n< -9007199254740991LL) return false;
                out=kernel::PropertyValue(n);
                return true;
            }
            if (kind==K::REAL) {
                const auto* begin=number->text.data();
                const auto* end=begin+number->text.size();
                double v{};
                const auto parsed=std::from_chars(begin,end,v);
                if (parsed.ec!=std::errc{} || parsed.ptr!=end || !std::isfinite(v)) return false;
                out=kernel::PropertyValue(v);
                return true;
            }
        }
        return false;
    }

    static core::Value Scalar(const kernel::PropertyValue& v) {
        const auto& raw=v.StorageValue();
        if (auto* text=std::get_if<std::string>(&raw)) return core::Value(*text);
        if (auto* flag=std::get_if<bool>(&raw)) return core::Value(*flag);
        if (auto* integer=std::get_if<core::i64>(&raw)) return core::Value(core::Decimal{std::to_string(*integer)});
        if (auto* integer=std::get_if<core::u64>(&raw)) return core::Value(core::Decimal{std::to_string(*integer)});
        if (auto* real=std::get_if<double>(&raw)) {
            char digits[64];
            const auto converted=std::to_chars(digits,digits+sizeof digits,*real);
            std::string number;
            if (converted.ec==std::errc{})
                (void)core::NormalizeNumber(std::string_view(digits,static_cast<std::size_t>(converted.ptr-digits)),number);
            if (!number.empty()) return core::Value(core::Decimal{std::move(number)});
        }
        return {};
    }
    static core::Value::Object Describe(const kernel::RelationState* graph,const kernel::RelationFact& fact) {
        core::Value::Object fields;
        if (!graph || fact.spec.attributes.size()<2) return fields;
        const auto type=graph->options.types.find(fact.spec.type);
        if (type==graph->options.types.end()) return fields;
        for (const auto& [id,value]:fact.spec.attributes) if (id>1) {
            const auto field=type->second.attributes.find(id);
            if (field!=type->second.attributes.end()) fields.emplace_back(field->second.meaning,Scalar(value));
        }
        return fields;
    }
};

// Authored lengths are relative to the settlement which creates the fact.
// The kernel stores only the resulting absolute, half-open interval.
struct RelationTerm {
    kernel::WorldTime delay{},duration{};
    core::Value::Object properties{};
    bool operator==(const RelationTerm&) const=default;

    bool ReadProperties(const core::Value& data,std::string& issue) {
        const auto* record=std::get_if<core::Value::Object>(&data.data);
        if (!record || record->size()>63) {issue="关系属性需要键值记录";return false;}
        for (const auto& [name,item]:*record) {
            if (name.empty() || std::holds_alternative<core::Value::Object>(item.data) ||
                std::holds_alternative<core::Value::Array>(item.data)) {
                issue="关系属性需要名称和标量值";
                return false;
            }
        }
        properties=*record;
        std::sort(properties.begin(),properties.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        return true;
    }

    bool Assign(const kernel::RelationState* state,kernel::RelationFactSpec& spec,std::string& issue) const {
        for (const auto& [name,value]:properties) {
            const auto* field=RelationField::Find(state,spec.type,name);
            if (!field) {issue="关系属性未声明 "+name;return false;}
            if (std::holds_alternative<std::monostate>(value.data)) spec.attributes.erase(field->attribute_id);
            else {
                kernel::PropertyValue converted;
                if (!RelationField::Convert(value,field->kind,converted)) {
                    issue="关系属性值与声明类型不符 "+name;
                    return false;
                }
                spec.attributes.insert_or_assign(field->attribute_id,converted);
            }
        }
        return true;
    }

    bool Read(const core::Value& row,std::string& issue) {
        if (const auto* values=core::Member(row,"properties");values && !ReadProperties(*values,issue)) return false;
        const auto number=[&](const char* key,kernel::WorldTime& n,core::i64 minimum) {
            const auto* item=core::Member(row,key);
            if (!item) return true;
            const auto* value=std::get_if<core::Decimal>(&item->data);
            return value && core::ParseJsonInteger(value->text,n) && n>=minimum;
        };
        if (number("delay",delay,0) && number("duration",duration,1) &&
            delay<=(std::numeric_limits<kernel::WorldTime>::max)()-duration) return true;
        issue="关系的生效延迟需要非负整数，期限需要正整数，合计不能超出世界时间范围";
        return false;
    }

    void Write(core::Value::Object& row) const {
        if (!properties.empty()) row.emplace_back("properties",core::Value(properties));
        if (delay) row.emplace_back("delay",core::Value(core::Decimal{std::to_string(delay)}));
        if (duration) row.emplace_back("duration",core::Value(core::Decimal{std::to_string(duration)}));
    }

    [[nodiscard]] bool Bind(kernel::WorldTime at,kernel::RelationFactSpec& spec,std::string& issue) const {
        constexpr auto last=(std::numeric_limits<kernel::WorldTime>::max)();
        if (delay<0 || duration<0 || at>last-delay || at+delay>last-duration) {
            issue="关系生效区间超出世界时间范围";
            return false;
        }
        spec.begin=at+delay;
        if (duration) spec.planned_end=spec.begin+duration;
        else spec.planned_end.reset();
        return true;
    }

    [[nodiscard]] bool Matches(const kernel::RelationFact& fact,const kernel::RelationState* state) const {
        kernel::RelationFactSpec spec;
        std::string issue;
        spec.type=fact.spec.type;
        if (const auto note=fact.spec.attributes.find(1);note!=fact.spec.attributes.end()) spec.attributes.emplace(*note);
        return Assign(state,spec,issue) && spec.attributes==fact.spec.attributes &&
            Bind(fact.created.time,spec,issue) && spec.begin==fact.spec.begin &&
            fact.spec.planned_end==spec.planned_end;
    }

    [[nodiscard]] std::string Request(core::u64 type,const std::string& encoded) const {
        std::string data;
        if (core::SerializeCanonicalJson(core::Value(properties),data)!=core::JsonError::NONE) return {};
        return "rel_create:"+std::to_string(type)+":"+std::to_string(delay)+":"+
            std::to_string(duration)+":"+encoded+":"+data;
    }

    [[nodiscard]] static bool Open(const kernel::RelationFact& fact,kernel::WorldTime time) noexcept {
        return (!fact.closed || fact.closed->time>time) && !fact.IsCancelled() &&
            (!fact.spec.planned_end || *fact.spec.planned_end>time);
    }

    [[nodiscard]] static std::string Stage(const kernel::RelationFact& fact,kernel::WorldTime time) {
        if (fact.closed && fact.closed->time<=time) {
            if (fact.IsCancelled()) return "cancelled";
            if (!fact.spec.planned_end || *fact.spec.planned_end>fact.closed->time) return "closed";
        }
        if (time<fact.spec.begin) return "scheduled";
        return fact.spec.planned_end && time>=*fact.spec.planned_end?"expired":"active";
    }

    static void Describe(core::Value::Object& row,const kernel::RelationFact& fact,kernel::WorldTime time,
                         const kernel::RelationState* graph) {
        auto properties=RelationField::Describe(graph,fact);
        if (!properties.empty()) row.emplace_back("properties",core::Value(std::move(properties)));
        row.emplace_back("stage",core::Value(Stage(fact,time)));
        row.emplace_back("begin",core::Value(core::Decimal{std::to_string(fact.spec.begin)}));
        if (fact.spec.planned_end)
            row.emplace_back("until",core::Value(core::Decimal{std::to_string(*fact.spec.planned_end)}));
        if (fact.closed) row.emplace_back("ended",core::Value(core::Decimal{std::to_string(fact.closed->time)}));
    }
};

} // namespace worldloom::apps
