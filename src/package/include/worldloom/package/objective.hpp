#pragma once

#include <worldloom/core/json.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/core/common_schema.hpp>
#include <set>
#include <functional>
#include <vector>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace worldloom::package {

struct ObjectiveMatch {
    bool satisfied{};
    double distance{};
};

class Objective {
    template<typename Number>
    static bool NumberOf(const core::Value& value,Number& result) {
        const auto* decimal=std::get_if<core::Decimal>(&value.data);
        const auto* text=std::get_if<std::string>(&value.data);
        if (!decimal && !text) return false;
        const auto& raw=decimal ? decimal->text : *text;
        if constexpr (std::is_integral_v<Number>) return core::ParseJsonInteger(raw,result);
        else {
            const auto* end=raw.data()+raw.size();
            const auto parsed=std::from_chars(raw.data(),end,result);
            return parsed.ec==std::errc{} && parsed.ptr==end && std::isfinite(result);
        }
    }

    template<typename Number>
    static std::optional<ObjectiveMatch> CompareNumber(Number actual,const core::Value& input,
                                                       std::string_view op,double tolerance) {
        Number value{};
        if (!NumberOf(input,value)) return {};
        double difference{};
        if constexpr (std::is_integral_v<Number>) {
            const auto hi=static_cast<core::u64>((std::max)(value,actual));
            const auto lo=static_cast<core::u64>((std::min)(value,actual));
            difference=static_cast<double>(hi-lo);
        } else {
            if (!std::isfinite(actual)) return {};
            difference=std::abs(actual-value);
            if (!std::isfinite(difference)) difference=(std::numeric_limits<double>::max)();
        }
        const bool close=difference<=tolerance;
        bool satisfied{};
        if (op=="eq") satisfied=close;
        else if (op=="ne") satisfied=!close;
        else if (op=="gt") satisfied=actual>value && !close;
        else if (op=="gte") satisfied=actual>=value || close;
        else if (op=="lt") satisfied=actual<value && !close;
        else if (op=="lte") satisfied=actual<=value || close;
        else return {};
        double gap{};
        if (!satisfied) {
            if (op=="ne" || op=="gt" || op=="lt") {
                const double next=std::is_integral_v<Number> ? std::floor(tolerance)+1 :
                    std::nextafter(tolerance,(std::numeric_limits<double>::max)());
                const bool reversed=(op=="gt" && actual<value) || (op=="lt" && actual>value);
                gap=reversed ? difference+next : next-difference;
            } else gap=difference-tolerance;
            if (!std::isfinite(gap)) gap=(std::numeric_limits<double>::max)();
        }
        return ObjectiveMatch{satisfied,gap};
    }

public:
    [[nodiscard]] static std::optional<ObjectiveMatch> Compare(const kernel::PropertyValue& property,
        const core::Value& condition,std::string_view op) {
        const auto* value=core::Member(condition,"value");
        if (!value) return {};
        double tolerance{};
        if (const auto* t=core::Member(condition,"tolerance");t && (!NumberOf(*t,tolerance) || tolerance<0)) return {};
        const auto& actual=property.StorageValue();
        if (const auto* n=std::get_if<core::i64>(&actual)) return CompareNumber(*n,*value,op,tolerance);
        if (const auto* n=std::get_if<core::u64>(&actual)) return CompareNumber(*n,*value,op,tolerance);
        if (const auto* n=std::get_if<core::f64>(&actual)) return CompareNumber(*n,*value,op,tolerance);
        if (tolerance!=0 || (op!="eq" && op!="ne")) return {};
        bool same{};
        if (const auto* flag=std::get_if<bool>(&actual)) {
            const auto* other=std::get_if<bool>(&value->data);
            if (!other) return {};
            same=*flag==*other;
        } else if (const auto* text=std::get_if<std::string>(&actual)) {
            const auto* other=std::get_if<std::string>(&value->data);
            if (!other) return {};
            same=*text==*other;
        } else return {};
        const bool match=same==(op=="eq");
        return ObjectiveMatch{match,match ? 0.0 : 1.0};
    }
};


class ObjectiveCondition {
    using Value=core::Value;
    using Scalar=kernel::PropertyValue;
    using u32=core::u32;
    using u64=core::u64;
    using i64=core::i64;
    using World=kernel::WorldSnapshot;
    u64 subject_{},source_{},destination_{},type_{};
    u32 field_{},predicate_{};
    std::set<u64> selected_;
    std::string metric_,op_,predicate_op_,relation_;
    Value spec_;

    static bool Fail(std::string& error,std::string message) {
        error=std::move(message);
        return false;
    }
    template<class Number>
    static bool Positive(const Value* value,Number& n) {
        if (!value) return false;
        const auto* text=std::get_if<std::string>(&value->data);
        if (!text) if (const auto* number=std::get_if<core::Decimal>(&value->data)) text=&number->text;
        return text && core::ParseJsonInteger(*text,n) && n>0;
    }
    static bool Predicate(const Value& item,std::string& op) {
        const auto* desired=core::Member(item,"value");
        if (!desired || (!std::holds_alternative<core::Decimal>(desired->data) &&
            !std::holds_alternative<bool>(desired->data) && !std::holds_alternative<std::string>(desired->data)))
            return false;
        if (!core::common_detail::ReadString(item,"op",op) ||
            (op!="eq" && op!="ne" && op!="lt" && op!="lte" && op!="gt" && op!="gte")) return false;
        if (const auto* margin=core::Member(item,"tolerance")) {
            const auto* number=std::get_if<core::Decimal>(&margin->data);
            if (!number || number->text.empty() || number->text.front()=='-') return false;
        }
        return true;
    }
    using Membership=std::function<bool(kernel::PersistentIdentity)>;
    std::optional<Scalar> Aggregate(const World& world,u64& covered,const Membership& eligible) const {
        const bool count=metric_=="count";
        const bool logical=metric_=="any" || metric_=="all";
        const bool extreme=metric_=="min" || metric_=="max";
        bool result=metric_=="all";
        std::optional<Scalar> best;
        std::optional<kernel::PropertyValueKind> kind;
        i64 signed_sum{};
        u64 unsigned_sum{};
        double total{},correction{};
        const auto add=[&](double value){
            const auto x=total+value;
            correction+=std::abs(total)>=std::abs(value)?(total-x)+value:(value-x)+total;
            total=x;
        };
        for (const auto& [id,row]:world.entities) {
            if ((!selected_.empty() && !selected_.contains(id.value)) || (eligible && !eligible(id))) continue;
            if (predicate_) {
                const auto it=row.fields.find(predicate_);
                if (it==row.fields.end()) continue;
                const auto match=Objective::Compare(it->second,*core::Member(spec_,"where"),predicate_op_);
                if (!match) return {};
                if (!match->satisfied) continue;
            }
            if (count && !field_) {++covered;continue;}
            const auto found=row.fields.find(field_);
            if (found==row.fields.end()) continue;
            ++covered;
            if (count) continue;
            const auto& value=found->second;
            if (kind && *kind!=value.Kind()) return {};
            kind=value.Kind();
            const auto& actual=value.StorageValue();
            if (logical) {
                const auto* flag=std::get_if<bool>(&actual);
                if (!flag) return {};
                result=metric_=="all"?result && *flag:result || *flag;
                continue;
            }
            const auto retain=[&](auto number) {
                if (!best) {best=value;return;}
                const auto n=std::get<decltype(number)>(best->StorageValue());
                if (metric_=="min"?number<n:number>n) best=value;
            };
            if (const auto* signed_value=std::get_if<i64>(&actual)) {
                if (extreme) retain(*signed_value);
                else if (metric_=="mean") add(static_cast<double>(*signed_value));
                else {
                    if ((*signed_value>0 && signed_sum>(std::numeric_limits<i64>::max)()-*signed_value) ||
                        (*signed_value<0 && signed_sum<(std::numeric_limits<i64>::min)()-*signed_value)) return {};
                    signed_sum+=*signed_value;
                }
            } else if (const auto* unsigned_value=std::get_if<u64>(&actual)) {
                if (extreme) retain(*unsigned_value);
                else if (metric_=="mean") add(static_cast<double>(*unsigned_value));
                else {
                    if (unsigned_sum>(std::numeric_limits<u64>::max)()-*unsigned_value) return {};
                    unsigned_sum+=*unsigned_value;
                }
            } else if (const auto* real=std::get_if<double>(&actual)) {
                if (!std::isfinite(*real)) return {};
                if (extreme) retain(*real);
                else add(*real);
            } else return {};
        }
        if (count) return Scalar(covered);
        if (!covered) return {};
        if (logical) return Scalar(result);
        if (extreme) return best;
        if (metric_=="sum" && *kind==kernel::PropertyValueKind::SIGNED_INTEGER) return Scalar(signed_sum);
        if (metric_=="sum" && *kind==kernel::PropertyValueKind::UNSIGNED_INTEGER) return Scalar(unsigned_sum);
        const auto amount=metric_=="mean"?(total+correction)/static_cast<double>(covered):total+correction;
        if (!std::isfinite(amount)) return {};
        return Scalar(amount);
    }

    std::optional<Scalar> Measure(const World& world,u64& covered,const Membership& eligible) const {
        covered=1;
        if (metric_=="field" || metric_=="present") {
            const kernel::PersistentIdentity id{subject_};
            const bool present=world.HasEntity(id) && (!eligible || eligible(id));
            if (metric_=="present") return Scalar(present);
            if (!present) return {};
            return world.ReadField(id,field_);
        }
        if (metric_=="time") return Scalar(static_cast<i64>(world.time));
        if (metric_=="revision") return Scalar(static_cast<u64>(world.revision));
        covered=0;
        if (metric_!="relations") return Aggregate(world,covered,eligible);
        const auto* relationships=world.relations.Get();
        if (!relationships) return {};
        for (const auto& [id,fact]:relationships->facts) {
            if (type_ && fact.spec.type.type_id!=type_) continue;
            if (eligible && std::any_of(fact.spec.endpoints.begin(),fact.spec.endpoints.end(),
                [&](const auto& endpoint){return !world.HasEntity(endpoint.entity) || !eligible(endpoint.entity);})) continue;
            if (kernel::RelationModel::Query(*relationships,id,world.time).status!=kernel::RelationQueryStatus::ACTIVE)
                continue;
            if (!relation_.empty()) {
                const auto it=fact.spec.attributes.find(1);
                if (it==fact.spec.attributes.end()) continue;
                const auto* label=std::get_if<std::string>(&it->second.StorageValue());
                if (!label || *label!=relation_) continue;
            }
            bool from=!source_,to=!destination_;
            for (const auto& endpoint:fact.spec.endpoints) {
                if (endpoint.role_id==1 && endpoint.entity.value==source_) from=true;
                if (endpoint.role_id==2 && endpoint.entity.value==destination_) to=true;
            }
            if (from && to) ++covered;
        }
        return Scalar(covered);
    }
public:
    struct Reading {
        Scalar actual;
        ObjectiveMatch decision;
        core::u64 included{};
    };
    const Value& Spec() const noexcept {return spec_;}
    const std::string& Metric() const noexcept {return metric_;}
    std::optional<Reading> ReadAt(const World& snapshot,const Membership& eligible={}) const {
        Reading result;
        const auto value=Measure(snapshot,result.included,eligible);
        if (!value) return {};
        const auto decision=Objective::Compare(*value,spec_,op_);
        if (!decision) return {};
        result.actual=*value;
        result.decision=*decision;
        return result;
    }

    bool Read(const Value& condition,std::string& error) {
        metric_="field";
        const auto* entry=std::get_if<Value::Object>(&condition.data);
        if (!entry || (core::Member(condition,"metric") &&
            !core::common_detail::ReadString(condition,"metric",metric_)) || !Predicate(condition,op_))
            return Fail(error,"目标需要有效的量度、比较方式和目标值");
        const bool scalar=metric_=="field",subject=scalar || metric_=="present";
        const bool link=metric_=="relations";
        const bool aggregate=metric_=="count" || metric_=="min" || metric_=="max" || metric_=="sum" ||
            metric_=="mean" || metric_=="any" || metric_=="all";
        if (!subject && !link && !aggregate && metric_!="time" && metric_!="revision")
            return Fail(error,"未知的目标量度 "+metric_);
        for (const auto& [key,_]:*entry) {
            if (key=="metric" || key=="op" || key=="value" || key=="tolerance") continue;
            if (subject && key=="entity_id") continue;
            if ((scalar || aggregate) && key=="field_id") continue;
            if (link && (key=="from" || key=="to" || key=="label" || key=="type_id")) continue;
            if (aggregate && (key=="entities" || key=="where")) continue;
            return Fail(error,metric_+" 目标不能使用 "+key);
        }
        if (subject && !Positive(core::Member(condition,"entity_id"),subject_))
            return Fail(error,"请指定目标对象");
        if ((scalar || (aggregate && (metric_!="count" || core::Member(condition,"field_id")))) &&
            !Positive(core::Member(condition,"field_id"),field_)) return Fail(error,"请指定目标属性");
        const auto optional=[&](const char* key,u64& n) {
            const auto* raw=core::Member(condition,key);
            return !raw || Positive(raw,n);
        };
        if (link && (!optional("from",source_) || !optional("to",destination_) || !optional("type_id",type_) ||
            (core::Member(condition,"label") && (!core::common_detail::ReadString(condition,"label",relation_) || relation_.empty()))))
            return Fail(error,"请提供有效的关系标签和端点");
        if (const auto* raw=core::Member(condition,"entities")) {
            const auto* ids=std::get_if<Value::Array>(&raw->data);
            if (!ids || ids->empty() || ids->size()>4096) return Fail(error,"对象筛选范围应含 1 到 4096 个编号");
            for (const auto& item:*ids) {
                u64 id{};
                if (!Positive(&item,id) || !selected_.insert(id).second) return Fail(error,"范围内含重复或无效的对象编号");
            }
        }
        if (const auto* where=core::Member(condition,"where")) {
            if (!Positive(core::Member(*where,"field_id"),predicate_) || !Predicate(*where,predicate_op_))
                return Fail(error,"筛选条件需要属性、比较方式和值");
            for (const auto& [key,_]:std::get<Value::Object>(where->data)) if (key!="field_id" && key!="op" &&
                key!="value" && key!="tolerance") return Fail(error,"未知的目标筛选参数 "+key);
        }
        if (metric_=="present" || metric_=="all" || metric_=="any") {
            if (!std::holds_alternative<bool>(core::Member(condition,"value")->data) ||
                (op_!="eq" && op_!="ne") || core::Member(condition,"tolerance"))
                return Fail(error,"布尔目标需要明确的是或否");
        }
        spec_=condition;
        return true;
    }
};

struct WorldObjective {
    using Value=core::Value;
    core::CommonVersionRef reference;
    core::CommonScope scope;
    core::CommonPrincipalRef author;
    std::string created_at,title,view{"actor"},mode{"all"};
    Value::Array conditions;

    bool Read(const Value& options,std::vector<ObjectiveCondition>& compiled,std::string& error) {
        if ((core::Member(options,"mode") && !core::common_detail::ReadString(options,"mode",mode)) ||
            (mode!="all" && mode!="any") ||
            (core::Member(options,"view") && !core::common_detail::ReadString(options,"view",view)) ||
            (view!="actor" && view!="author")) {
            error="目标组合方式应为 all 或 any，观察视角应为 actor 或 author";
            return false;
        }
        const auto* data=core::Member(options,"conditions");
        const auto* list=data?std::get_if<Value::Array>(&data->data):nullptr;
        if (!list || list->empty() || list->size()>256) {error="请提供 1 至 256 条目标条件";return false;}
        compiled.clear();
        for (const auto& item:*list) if (!compiled.emplace_back().Read(item,error)) return false;
        conditions=*list;
        return true;
    }
    Value Definition() const {
        return Value(Value::Object{{"mode",Value(mode)},{"view",Value(view)},{"conditions",Value(conditions)}});
    }
    bool Identify() {
        const auto& key=reference.resource;
        if (key.kind!="objective" || key.id.empty() || key.id.size()>128 || reference.version.empty() ||
            reference.version.size()>64 || title.empty() || !core::ValidUtf8(title,512) || !scope.world ||
            key.authority!=scope.world->authority || author.authority!=key.authority) return false;
        return core::ComputeValueContentId(Value(Value::Array{key.ToValue(),Value(reference.version),
            scope.ToValue(),author.ToValue(),Value(title),Definition()}),reference.content_id);
    }
    Value ToValue() const {
        return Value(Value::Object{{"objective",reference.ToValue()},{"scope",scope.ToValue()},{"author",author.ToValue()},
            {"created_at",Value(created_at)},{"title",Value(title)},{"criteria",Definition()}});
    }
    bool Restore(const Value& value) {
        const auto* config=core::Member(value,"criteria");
        core::CommonVersionRef saved;
        if (!config || !core::common_detail::ReadStruct(value,"objective",saved) ||
            !core::common_detail::ReadStruct(value,"scope",scope) || !core::common_detail::ReadStruct(value,"author",author) ||
            !core::common_detail::ReadString(value,"title",title) || !core::common_detail::ReadString(value,"created_at",created_at)) return false;
        reference=saved;
        std::vector<ObjectiveCondition> compiled;
        std::string message;
        return Read(*config,compiled,message) && Identify() && reference==saved;
    }
};

} // namespace worldloom::package
