#include "authoring_blueprint.hpp"
#include "../worldloom-runtime/model_contract.hpp"
#include "authoring_pipeline.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <worldloom/core/json_schema.hpp>

#include <algorithm>
#include <initializer_list>
#include <map>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace worldloom::apps::authoring_blueprint {
namespace {

using core::Value;
using core::i64;
using sub_detail::DecI64;
using sub_detail::ReadI64Json;

constexpr i64 kMaxFields = 128;
constexpr i64 kMaxEntities = 512;
constexpr i64 kMaxLaws = 512;
constexpr i64 kExactInteger = 9007199254740991LL;

Value Record(Value::Object properties) {
    Value::Array required;
    for (const auto& [key, _] : properties) required.emplace_back(key);
    return Value{Value::Object{
        {"type", Value{"object"}}, {"properties", Value{std::move(properties)}},
        {"required", Value{std::move(required)}}, {"additionalProperties", Value{false}}}};
}

void Optional(Value& record, const char* key, Value property) {
    for (auto& [name,value] : std::get<Value::Object>(record.data))
        if (name=="properties") std::get<Value::Object>(value.data).emplace_back(key,std::move(property));
}

Value List(Value item, i64 minimum, i64 maximum) {
    return Value{Value::Object{{"type", Value{"array"}}, {"items", std::move(item)},
                               {"minItems", DecI64(minimum)}, {"maxItems", DecI64(maximum)}}};
}

Value Text(i64 limit, i64 minimum = 1) {
    return Value{Value::Object{{"type", Value{"string"}}, {"minLength", DecI64(minimum)}, {"maxLength", DecI64(limit)}}};
}

Value Choice(std::initializer_list<const char*> names) {
    Value::Array values;
    for (const auto* name : names) values.emplace_back(name);
    return Value{Value::Object{{"type", Value{"string"}}, {"enum", Value{std::move(values)}}}};
}

Value Integer(i64 minimum = -kExactInteger, i64 maximum = kExactInteger) {
    return Value{Value::Object{{"type", Value{"integer"}}, {"minimum", DecI64(minimum)}, {"maximum", DecI64(maximum)}}};
}

const Value::Array& Rows(const Value& record, std::string_view key) {
    static const Value::Array empty;
    const auto* list=core::Member(record,key);
    return list ? std::get<Value::Array>(list->data) : empty;
}

std::string String(const Value& record, std::string_view key) {
    std::string value;
    (void)core::common_detail::ReadString(record,key,value);
    return value;
}

bool Blank(std::string_view text) {
    return text.find_first_not_of(" \r\n\t") == std::string_view::npos;
}

bool Fail(std::string& error, std::string message) {
    error = std::move(message);
    return false;
}

bool MakeRules(const Value& proposal, const std::set<i64>& subjects, const std::vector<std::string>& kinds,
               Value::Array& rules, std::string& error) {
    const auto field_count=static_cast<i64>(kinds.size());
    const auto ids=ResolveRuleNumbers(proposal);
    if (!ids.error.empty()) return Fail(error,ids.error);
    const auto* binding=core::Member(proposal,"clock");
    const auto clock_option=[&](const char* key,const char* fallback) {
        return binding && core::Member(*binding,key)?String(*binding,key):std::string(fallback);
    };
    i64 delta=1;
    if (binding && core::Member(*binding,"delta") && (!ReadI64Json(*binding,"delta",delta) || delta<1))
        return Fail(error,"时钟推进量必须是正整数");
    auto step=HostRuleSpec::Advance(ids.advance,clock_option("name","advance"),clock_option("title","推进一步"),delta);
    if (Blank(step.name) || Blank(step.title)) return Fail(error,"时钟需要有效的名称和标题");
    std::set<std::string> names;
    std::vector<HostRuleSpec> actions;
    const auto add_action=[&](const std::string& title) {
        actions.emplace_back();
        auto action=std::prev(actions.end());
        action->rule_id=ids.actions.at(title);
        action->name="action_"+std::to_string(action->rule_id);
        action->title=title;
        return action;
    };
    for (const auto& law : Rows(proposal,"laws")) {
        const auto& name = String(law, "name");
        const bool automatic = String(law,"trigger") == "step";
        auto action = std::find_if(actions.begin(),actions.end(),[&](const auto& item){return item.title==name;});
        if (Blank(name) || (!names.insert(name).second && (automatic || action==actions.end())))
            return Fail(error, "法则名称为空或与自动法则重复 " + name);
        const auto prefix = "法则「" + name + "」";
        i64 entity{}, field{}, amount{}, period{}, source{}, threshold{}, otherwise{};
        const auto optional=[&](const char* key,i64& value) {
            return !core::Member(law,key) || ReadI64Json(law,key,value);
        };
        const auto selector=core::Member(law,"selector")?String(law,"selector"):std::string("fixed");
        const bool relative=selector=="actor" || selector=="target";
        if ((!relative && (!ReadI64Json(law,"entity",entity) || !subjects.contains(entity))) ||
            !ReadI64Json(law, "field", field) || field < 1 || field > field_count ||
            !optional("period", period) ||
            !optional("source", source) || !optional("threshold", threshold) ||
            !optional("otherwise", otherwise))
            return Fail(error, prefix + "的对象、属性编号或整数参数无效");
        const auto& kind=kinds[static_cast<std::size_t>(field-1)];
        HostDeclarativeOp op;
        if (const auto* clock=core::Member(law,"schedule");clock && !op.schedule.Read(*clock,error)) return false;
        op.selector = "entity:" + std::to_string(entity);
        op.field_id = static_cast<core::u32>(field);
        op.op = String(law, "op");
        const auto& input=*core::Member(law,"amount");
        if (kind=="int") {
            if (!std::holds_alternative<core::Decimal>(input.data) || !ReadI64Json(law,"amount",amount) ||
                amount < -kExactInteger || amount>kExactInteger)
                return Fail(error,prefix+"需要范围内的整数");
            op.amount_expr=std::to_string(amount);
        } else {
            if (op.op!="set") return Fail(error,prefix+"只有设值或计算可以写入非整数属性");
            kernel::PropertyValue value;
            if ((kind=="real" && !std::holds_alternative<core::Decimal>(input.data)) ||
                (kind=="text" && !std::holds_alternative<std::string>(input.data)) ||
                (kind=="bool" && !std::holds_alternative<bool>(input.data)) ||
                !sub_detail::JsonToProp(kind,input,value)) return Fail(error,prefix+"设值类型与属性不符");
            op.amount_expr.clear();
            op.literal=input;
        }
        bool variable = false;
        (void)core::common_detail::ReadBool(law,"use_parameter",variable);
        if (automatic && (selector!="fixed" || variable))
            return Fail(error,prefix+"自动法则需要固定对象和确定的参数");
        if (selector!="fixed") op.selector=selector;
        if (variable) {
            if (op.literal || (op.op!="set" && op.op!="add")) return Fail(error,prefix+"只有整数增加和整数设值可以使用玩家参数");
            op.amount_expr="$param";
        }
        if (op.op != "cycle" && period != 0) return Fail(error, prefix + "只有 cycle 使用周期，其他操作应省略周期");
        if (op.op != "when" && (source || threshold || otherwise))
            return Fail(error, prefix + "只有 when 使用判断属性、阈值与否则分支，其他操作应省略这些参数");
        if (op.op == "cycle") {
            if (period < 2 || amount % period == 0) return Fail(error, prefix + "需要有效周期和非零相位变化");
            op.threshold = period;
        } else if (op.op == "when") {
            if (!core::Member(law,"threshold")) return Fail(error,prefix+"缺少判断阈值");
            if (source < 1 || source > field_count) return Fail(error, prefix + "的判断属性不存在");
            if (kinds[static_cast<std::size_t>(source-1)]!="int")
                return Fail(error,prefix+"需要整数判断属性");
            if (!amount && !otherwise) return Fail(error, prefix + "两个条件分支都不会改变数值");
            op.secondary_field_id = static_cast<core::u32>(source);
            op.threshold = threshold;
            op.false_val = otherwise;
        } else if (!amount && op.op=="add" && !variable) return Fail(error, prefix + "的增量不能为零");

        if (automatic) {
            for (const auto& previous : step.ops) {
                if (previous.field_id != op.field_id || previous.selector != op.selector || previous.schedule.Disjoint(op.schedule)) continue;
                if (op.op=="cycle" || previous.op=="cycle" || op.op=="set" || previous.op=="set")
                    return Fail(error,prefix+"和另一条自动法则同时给同一属性设值");
                if (op.op==previous.op && op.amount_expr==previous.amount_expr &&
                    op.secondary_field_id==previous.secondary_field_id && op.threshold==previous.threshold &&
                    op.false_val==previous.false_val) return Fail(error,prefix+"与另一条自动法则重复");
            }
            if (!step.description.empty()) step.description += "、";
            step.description += name;
            op.label=name;
            step.ops.push_back(std::move(op));
        } else {
            if (action==actions.end()) action=add_action(name);
            for (const auto& previous : action->ops) {
                if (previous.field_id!=op.field_id || previous.selector!=op.selector || previous.schedule.Disjoint(op.schedule)) continue;
                if (previous.op=="cycle" || previous.op=="set" || op.op=="cycle" || op.op=="set" ||
                    previous.ToValue()==op.ToValue())
                    return Fail(error,prefix+"同一次行动中存在重复或冲突的效果");
            }
            if (selector=="target") action->require_target=true;
            action->ops.push_back(std::move(op));
        }
    }
    std::set<std::string> extended;
    for (const auto& info:Rows(proposal,"actions")) {
        const auto& title=String(info,"name");
        if (Blank(title) || !extended.insert(title).second) return Fail(error,"行动定义重复或缺少名称 "+title);
        auto action=std::find_if(actions.begin(),actions.end(),[&](const auto& item){return item.title==title;});
        if (action==actions.end()) {
            if (!names.insert(title).second) return Fail(error,"行动与自动法则重名 "+title);
            action=add_action(title);
        }
        if (core::Member(info,"elapsed") && (!ReadI64Json(info,"elapsed",action->advance_time_delta) ||
            action->advance_time_delta<1)) return Fail(error,"行动耗时需要正整数 "+title);
        if (core::Member(info,"duration")) {
            if (action->advance_time_delta || !ReadI64Json(info,"duration",action->duration) || action->duration<1)
                return Fail(error,"请为持续行动单独指定正整数时长 "+title);
            action->mode="long";
            if (core::Member(info,"cancellable") && !core::common_detail::ReadBool(info,"cancellable",action->cancellable))
                return Fail(error,"取消权限需要布尔值");
            if (const auto* reserve=core::Member(info,"reserve")) {
                i64 field{},amount{};
                if (!ReadI64Json(*reserve,"field",field) || field<1 || field>field_count ||
                    kinds[static_cast<std::size_t>(field-1)]!="int" || !ReadI64Json(*reserve,"amount",amount) || amount<1)
                    return Fail(error,"预约需要行动者的整数属性和正整数数量");
                action->cost_field_id=static_cast<core::u32>(field);
                if (core::Member(*reserve,"spent") && (!ReadI64Json(*reserve,"spent",action->spent_at_start) ||
                    action->spent_at_start<0 || action->spent_at_start>amount))
                    return Fail(error,"启动即消耗的数量应在零和总扣款之间");
                action->cost_expr=std::to_string(amount);
                action->reject_reason="行动者缺少可预约的资源";
            }
        } else if (core::Member(info,"cancellable") || core::Member(info,"reserve"))
            return Fail(error,"只有持续行动才能指定取消权限或预约");
        if (const auto* inputs=core::Member(info,"arguments"))
            if (!action->arguments.Read(*inputs,action->require_target,error)) return false;
        if (const auto* send=core::Member(info,"communication"))
            if (!action->arguments.ReadCommunication(*send,action->require_target,error)) return false;
        if (const auto* changes=core::Member(info,"population"))
            if (!population::Bind(*changes,false,action->population_changes,action->require_target,error)) return false;
        if (const auto* effects=core::Member(info,"links"))
            if (!action->BindRelations(*effects,error)) return false;
        if (const auto* graph=core::Member(info,"computation"))
            if (!action->BindComputation(*graph,error)) return false;
        if (action->ops.empty() && !action->calculation && action->links.empty() && action->population_changes.empty() && !action->arguments.Writes() && !action->arguments.communication && !action->advance_time_delta && !action->Timed())
            return Fail(error,"请为「"+title+"」指定计算、关系变化或行动耗时");
    }
    if (const auto* changes=core::Member(proposal,"population"))
        if (!population::Bind(*changes,true,step.population_changes,step.require_target,error)) return false;
    if (const auto* effects=core::Member(proposal,"step_links"))
        if (!step.BindRelations(*effects,error)) return false;
    if (const auto* graph=core::Member(proposal,"computation"))
        if (!step.BindComputation(*graph,error)) return false;
    if (const auto* clock=core::Member(proposal,"clock")) {
        const auto* interval=core::Member(*clock,"interval_ms");
        if (interval && !step.SetInterval(*interval,error)) return false;
        if (const auto* domains=core::Member(*clock,"domains")) {
            step.timeline=chronology::Timeline::Bind(*domains,error);
            if (!step.timeline) return false;
            for (auto& rule:actions) if (rule.UsesTimeline()) rule.timeline=step.timeline;
        }
        if (std::get<Value::Object>(clock->data).empty()) return Fail(error,"请声明时钟标识、间隔、时间域或推进量");
    }
    bool scheduled=false;
    for (const auto& link:Rows(proposal,"links")) scheduled=scheduled || core::Member(link,"delay") || core::Member(link,"duration");
    for (const auto& rule:actions) {
        for (const auto& link:rule.links) scheduled=scheduled || link.term.delay || link.term.duration;
        for (const auto& change:rule.population_changes) scheduled=scheduled || change.term.delay || change.term.duration;
    }
    if (binding || scheduled || !step.ops.empty() || step.calculation || !step.links.empty() || !step.population_changes.empty() || step.interval_ms || step.timeline ||
        std::any_of(actions.begin(),actions.end(),[](const auto& rule){return rule.Timed();})) rules.push_back(step.ToValue());
    for (const auto& action : actions) rules.push_back(action.ToValue());
    return true;
}

Value Scalar();

Value Timing() {
    auto clock=Record({{"every",Integer(1,4294967295LL)},{"offset",Integer(0,4294967294LL)}});
    Optional(clock,"domain",Text(64));
    Optional(clock,"phase",Text(64));
    Optional(clock,"event",Choice({"sample","tick","cycle","phase"}));
    return clock;
}

Value LawList() {
    auto law=Record({{"name",Text(48)},{"trigger",Choice({"step","action"})},
        {"field",Integer(1,kMaxFields)},{"op",Choice({"add","set","cycle","when"})},{"amount",Scalar()}});
    Optional(law,"entity",Integer(1,static_cast<i64>(population::serial_identity-1)));
    Optional(law,"period",Integer(0));
    Optional(law,"schedule",Timing());
    Optional(law,"source",Integer(0,kMaxFields));
    Optional(law,"threshold",Integer());
    Optional(law,"otherwise",Integer());
    Optional(law,"selector",Choice({"fixed","actor","target"}));
    Optional(law,"use_parameter",Value(Value::Object{{"type",Value("boolean")}}));
    return List(std::move(law),0,kMaxLaws);
}

Value Scalar() {
    return Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("boolean"),Value("string")})}});
}

} // namespace

RuleNumbers ResolveRuleNumbers(const core::Value& proposal) {
    RuleNumbers ids;
    std::set<core::u64> occupied;
    const auto assign=[&](const Value& item,core::u64& target) {
        if (!core::Member(item,"rule_id")) return true;
        if (!sub_detail::ReadU64Json(item,"rule_id",target) || !target || target>MaxApplicationRule ||
            !occupied.insert(target).second) {
            ids.error="时钟与行动需要互不重复的正整数标识，且不能超过 9007199254740991";
            return false;
        }
        return true;
    };
    if (const auto* clock=core::Member(proposal,"clock");clock && !assign(*clock,ids.advance)) return ids;
    const auto list=[&](const char* key)->const Value::Array& {
        static const Value::Array empty;
        const auto* field=core::Member(proposal,key);
        const auto* array=field?std::get_if<Value::Array>(&field->data):nullptr;
        return array?*array:empty;
    };
    for (const auto& entry:list("actions")) {
        auto& id=ids.actions[String(entry,"name")];
        if (!assign(entry,id)) return ids;
    }
    core::u64 available=1;
    const auto allocate=[&](core::u64& id) {
        if (id) return;
        while (occupied.contains(available)) ++available;
        id=available++;
    };
    allocate(ids.advance);
    for (const auto& law:list("laws")) if (String(law,"trigger")=="action") allocate(ids.actions[String(law,"name")]);
    for (const auto& entry:list("actions")) allocate(ids.actions[String(entry,"name")]);
    return ids;
}

core::Value NeighborhoodSchema(bool named) {
    const auto real=Value(Value::Object{{"type",Value("number")}});
    auto neighborhood=Record({{"metric",Choice({"plane","sphere","torus","poincare"})},
        {"distance",real},{"x_field",Integer(1,kMaxFields)},{"y_field",Integer(1,kMaxFields)}});
    if (named) {
        Optional(neighborhood,"id",Text(96));
        for (auto& [name,keys]:std::get<Value::Object>(neighborhood.data))
            if (name=="required") std::get<Value::Array>(keys.data).emplace_back("id");
    }
    Optional(neighborhood,"z_field",Integer(1,kMaxFields));
    for (const auto* key:{"width","height","radius"}) Optional(neighborhood,key,real);
    Optional(neighborhood,"limit",Integer(1,2147483647));
    Optional(neighborhood,"include_self",Value(Value::Object{{"type",Value("boolean")}}));
    Optional(neighborhood,"generated_only",Value(Value::Object{{"type",Value("boolean")}}));
    auto filter=Record({{"field",Integer(1,kMaxFields)},{"op",Choice({"eq","ne","lt","lte","gt","gte"})},{"value",Scalar()}});
    Optional(filter,"tolerance",real);
    Optional(neighborhood,"where",filter);
    return neighborhood;
}

static core::Value ModelSchema(const core::Value& version) {
    const auto model=[&](bool typed,bool builtin,bool source=false) {
        const auto arg=typed ? Scalar() : Integer(-2147483648LL,2147483647LL);
        const auto test=Record({{"args",List(arg,typed ? 0 : 1,16)},{"expected",arg}});
        Value::Object spec{{"id",Text(96)},{"version",version},{"description",Text(512)},
            {"inputs",List(Text(48),typed ? 0 : 1,16)},{"tests",List(test,(typed || builtin) ? 0 : 1,source ? 256 : 32)}};
        if (typed) spec.emplace_back("profile",Choice({"typed"}));
        if (source) {
            spec.emplace_back("profile",Choice({"wasm_c_subset"}));
            spec.emplace_back("source",Text(16384));
            spec.emplace_back("entry",Text(96));
        } else if (builtin) spec.emplace_back("provider",Text(96));
        else spec.emplace_back("expression",Text(1024));
        return Record(std::move(spec));
    };
    const auto object=Value(Value::Object{{"type",Value("object")}});
    const auto composition=Record({{"id",Text(96)},{"version",version},{"description",Text(512)},
        {"inputs",List(Text(48),0,16)},{"profile",Choice({"composition"})},
        {"tests",List(Record({{"args",List(Scalar(),0,16)},{"expected",Scalar()}}),0,256)},
        {"nodes",List(Record({{"id",Text(96)},{"model",object},{"arguments",object}}),1,64)},{"output",Text(96)}});
    const auto response=Record({{"id",Text(96)},{"version",version},{"description",Text(512)},
        {"inputs",List(Text(48),1,16)},{"profile",Choice({"response"})},{"response",object},
        {"tests",List(Record({{"args",List(Scalar(),1,16)},{"expected",Scalar()}}),0,32)}});
    const auto distribution=Record({{"id",Text(96)},{"version",version},{"description",Text(512)},
        {"inputs",List(Text(48),1,16)},{"profile",Choice({"distribution"})},{"distribution",object},
        {"tests",List(Record({{"args",List(Scalar(),1,16)},{"expected",Scalar()}}),0,32)}});
    const auto linked=Record({{"id",Text(96)},{"version",version},{"description",Text(512)},
        {"inputs",List(Text(48),1,16)},{"profile",Choice({"registered_i64"})},{"binding",Text(96)},{"artifact",Text(96)},
        {"tests",List(Record({{"args",List(Scalar(),1,16)},{"expected",Scalar()}}),0,32)}});
    const auto signature=computation::ModelContract::Schema();
    Value::Array options{model(false,false),model(true,false),composition,response,distribution,linked,model(false,false,true)};
    for (auto& row:options) Optional(row,"contract",signature);
    auto ratio=Record({{"numerator",Integer()},{"denominator",Integer(1)}});
    Optional(ratio,"offset",Integer());
    options.push_back(Record({{"id",Text(96)},{"version",version},{"description",Text(512)},
        {"inputs",List(Text(48),1,1)},{"profile",Choice({"conversion"})},{"conversion",std::move(ratio)},
        {"contract",signature},{"tests",List(Record({{"args",List(Scalar(),1,1)},{"expected",Scalar()}}),0,32)}}));
    options.push_back(model(false,true));
    options.push_back(model(true,true));
    options.push_back(Record({{"content_id",Text(96)}}));
    Value definition(Value::Object{{"oneOf",Value(std::move(options))}});
    return definition;
}

core::Value ComputationSchema(bool action) {
    const auto version=Value(Value::Object{{"oneOf",Value(Value::Array{Integer(1,2147483647LL),Text(64)})}});
    auto definition=ModelSchema(version);
    auto subject=Integer(1,static_cast<i64>(population::serial_identity-1));
    if (action) subject=Value(Value::Object{{"oneOf",Value(Value::Array{subject,Choice({"actor","target"})})}});
    auto binding=Record({{"id",Text(96)},{"model",Text(96)},{"version",version},
        {"entity",subject},{"field",Integer(1,kMaxFields)},{"inputs",List(Text(512),0,16)}});
    const auto real=Value(Value::Object{{"type",Value("number")}});
    Optional(binding,"guard",Text(512));
    auto participant=Record({{"id",Text(96)},{"role",Choice({"select","compare","require"})},
        {"model",Text(96)},{"version",version}});
    Optional(participant,"when",Text(2048));
    Optional(participant,"inputs",Value(Value::Object{{"type",Value("object")},{"additionalProperties",Text(96)}}));
    Optional(participant,"absolute",real);
    Optional(participant,"relative",real);
    Optional(participant,"required",Value(Value::Object{{"type",Value("boolean")}}));
    Optional(binding,"participants",List(std::move(participant),1,16));
    Optional(binding,"schedule",Timing());
    auto fixed=Record({{"method",Choice({"fixed_point"})},{"group",Text(96)},{"tolerance",real},{"iterations",Integer(1,1024)}});
    Optional(fixed,"relative",real);
    Optional(fixed,"relaxation",real);
    auto adaptive=Record({{"method",Choice({"dopri5"})},{"group",Text(96)},{"duration",real},{"tolerance",real},
        {"max_step",real},{"attempts",Integer(1,1024)}});
    Optional(adaptive,"relative",real);
    Optional(binding,"evolution",Value(Value::Object{{"oneOf",Value(Value::Array{
        Record({{"method",Choice({"rk4"})},{"group",Text(96)},{"duration",real},{"substeps",Integer(1,256)}}),
        std::move(adaptive),std::move(fixed)
    })}}));
    auto learning=Record({{"method",Choice({"normalized_lms"})},{"observation",Integer(1,kMaxFields)},
        {"revision",Integer(1,kMaxFields)},{"rate",real},{"epsilon",real},{"max_delta",real},
        {"max_updates",Integer(1,2147483647)},{"output",Choice({"before","after"})},
        {"terms",List(Record({{"feature",Text(96)},{"field",Integer(1,kMaxFields)},{"min",real},{"max",real}}),1,18)}});
    for (const auto* field:{"enabled","sample","consumed"}) Optional(learning,field,Integer(1,kMaxFields));
    Optional(learning,"cutoff",real);
    Optional(binding,"candidate",Value(Value::Object{{"type",Value("boolean")}}));
    Optional(binding,"adaptation",learning);
    auto graph=Record({{"models",List(std::move(definition),1,64)},{"bindings",List(binding,0,256)}});
    auto layer=Record({{"id",Text(96)},{"title",Text(96)},{"unit",Text(24,0)},
        {"projection",Choice({"sphere","plane","torus","poincare"})},{"radius",real},{"low",real},{"high",real},
        {"model",Text(96)},{"version",version},{"inputs",List(Text(512),0,16)}});
    const auto center=Value(Value::Object{{"oneOf",Value(Value::Array{
        Record({{"u",real},{"v",real}}),
        Record({{"entity",Integer(1,kMaxEntities)},{"x_field",Integer(1,kMaxFields)},{"y_field",Integer(1,kMaxFields)}}),
        Record({{"population",Text(96)},{"x_field",Integer(1,kMaxFields)},{"y_field",Integer(1,kMaxFields)}})
    })}});
    const auto intensity=Value(Value::Object{{"oneOf",Value(Value::Array{real,
        Record({{"entity",Integer(1,kMaxEntities)},{"field",Integer(1,kMaxFields)}}),
        Record({{"field",Integer(1,kMaxFields)}})
    })}});
    auto region=Record({{"id",Text(96)},{"op",Choice({"set","add","scale","min","max"})},{"extent",intensity},
        {"center",center},{"value",intensity}});
    Optional(region,"feather",real);
    Optional(region,"start",Value(Value::Object{{"type",Value("integer")}}));
    Optional(region,"end",Value(Value::Object{{"type",Value("integer")}}));
    Optional(layer,"regions",List(region,0,4096));
    auto raster=Record({{"width",Integer(1,8192)},{"height",Integer(1,8192)},{"blocks",List(Text(65536),1,1024)}});
    Optional(raster,"frames",Integer(1,512));
    for (const auto* key:{"period","epoch","bias","scale"}) Optional(raster,key,real);
    Optional(raster,"levels",List(real,256,256));
    Optional(raster,"interpolation",Choice({"linear","nearest"}));
    Optional(raster,"source",Text(512));
    Optional(layer,"raster",std::move(raster));
    Optional(graph,"layers",List(layer,1,64));
    auto neighborhood=NeighborhoodSchema(true);
    Optional(graph,"neighborhoods",List(neighborhood,0,64));
    return graph;
}

core::Value Schema() {
    auto field=Record({{"name",Text(48)},{"unit",Text(24,0)}});
    Optional(field,"kind",Choice({"int","bool","text","real"}));
    Optional(field,"visibility",Choice({"public","affiliated","author_only"}));
    Optional(field,"semantic",Text(96));
    Optional(field,"label",Text(96));
    for (const auto* name : {"min_val","max_val"})
        Optional(field,name,Value(Value::Object{{"type",Value("number")}}));
    auto initial=Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("boolean"),Value("string"),Value("null")})}});
    auto entity=Record({{"name",Text(48)},{"values",List(std::move(initial),0,kMaxFields)}});
    Optional(entity,"category",Text(96));
    auto connection=Record({{"from",Integer(1,4294967295ll)},{"to",Integer(1,4294967295ll)},{"label",Text(96)}});
    Optional(connection,"properties",Value(Value::Object{{"type",Value("object")}}));
    Optional(connection,"delay",Integer(0));
    Optional(connection,"duration",Integer(1));
    auto schema=Record({
        {"kind",Choice({"blueprint"})},{"title",Text(96)},{"summary",Text(1024)},
        {"fields",List(std::move(field),0,kMaxFields)},
        {"entities",List(std::move(entity),0,kMaxEntities)},
        {"links",List(std::move(connection),0,2048)},
        {"laws",LawList()}});
    auto relation_field=Record({{"name",Text(64)},{"kind",Choice({"int","real","text","bool"})}});
    Optional(relation_field,"unit",Text(24,0));
    Optional(schema,"relation_fields",List(std::move(relation_field),0,63));
    Optional(schema,"gameplay",blueprint_play::Schema());
    Optional(schema,"views",blueprint_play::ViewSchema());
    Optional(schema,"application",blueprint_play::ApplicationSchema());
    Optional(schema,"native_extensions",package::native::RequirementSchema());
    const auto computation=ComputationSchema();
    Optional(schema,"computation",computation);
    const auto flag=Value(Value::Object{{"type",Value("boolean")}});
    const auto links=[&flag](bool dynamic) {
        auto subject=Integer(1,static_cast<i64>(population::serial_identity-1));
        if (dynamic) subject=Value(Value::Object{{"oneOf",Value(Value::Array{subject,Choice({"actor","target"})})}});
        auto link=Record({{"op",Choice({"connect","disconnect","renew"})},{"from",subject},{"to",subject},{"label",Text(96)}});
        Optional(link,"require_change",flag);
        Optional(link,"properties",Value(Value::Object{{"type",Value("object")}}));
        auto transfer=Record({{"name",Text(64)},{"entity",subject},{"field",Integer(1,kMaxFields)}});
        Optional(transfer,"op",Choice({"set","add"}));
        Optional(link,"transfer",List(std::move(transfer),1,63));
        Optional(link,"delay",Integer(0));
        Optional(link,"duration",Integer(1));
        Optional(link,"schedule",Timing());
        Optional(link,"when",Record({{"entity",subject},{"field",Integer(1,kMaxFields)},{"value",flag}}));
        return List(std::move(link),1,512);
    };
    const auto changes=[&](bool dynamic) {
        const auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("boolean"),Value("string")})}});
        auto initial_value=Record({{"field",Integer(1,kMaxFields)}});
        Optional(initial_value,"value",scalar);
        Optional(initial_value,"from",Integer(1,kMaxFields));
        Optional(initial_value,"context",dynamic?Choice({"identity","source","index","time","argument"}):
            Choice({"identity","source","index","time"}));
        auto condition=Record({{"field",Integer(1,kMaxFields)},{"op",Choice({"eq","ne","lt","lte","gt","gte"})},
            {"value",scalar}});
        Optional(condition,"tolerance",Value(Value::Object{{"type",Value("number")},{"minimum",DecI64(0)}}));
        auto change=Record({{"op",Choice({"spawn","materialize","evolve","retire"})}});
        Optional(change,"entity",Integer(1,static_cast<i64>(population::serial_identity-1)));
        Optional(change,"role",dynamic ? Choice({"actor","target"}) : Choice({"world"}));
        Optional(change,"category",Text(96));
        Optional(change,"generated_only",flag);
        Optional(change,"every",Integer(1));
        Optional(change,"domain",Text(64));
        Optional(change,"phase",Text(64));
        Optional(change,"event",Choice({"sample","tick","cycle","phase"}));
        Optional(change,"offset",Integer(0));
        Optional(change,"when",condition);
        Optional(change,"name",Text(96));
        Optional(change,"kind",Text(96));
        auto stock=Record({{"aggregate",Integer(1,kMaxFields)},{"individual",Integer(1,kMaxFields)}});
        Optional(stock,"amount",Integer(0));
        auto pool=Record({{"id",Text(96)},{"remaining",Integer(1,kMaxFields)},{"demand",Integer(1,kMaxFields)}});
        Optional(pool,"limit",Integer(1,1024));
        Optional(pool,"preserve",Integer(1,kMaxFields));
        Optional(pool,"resources",List(std::move(stock),0,64));
        Optional(change,"pool",std::move(pool));
        Optional(change,"copies",Integer(1,1024));
        Optional(change,"capacity",Integer(1));
        Optional(change,"inherit",flag);
        Optional(change,"assign",List(std::move(initial_value),0,kMaxFields));
        auto origin=Record({{"direction",Choice({"in","out"})},{"label",Text(96)}});
        Optional(origin,"properties",Value(Value::Object{{"type",Value("object")}}));
        Optional(origin,"delay",Integer(0));
        Optional(origin,"duration",Integer(1));
        Optional(change,"link",std::move(origin));
        Optional(change,"on_links",Choice({"block","close"}));
        if (!dynamic) {
            auto band=Record({{"through",Value(Value::Object{{"type",Value("number")}})},{"every",Integer(1,4294967295LL)}});
            Optional(band,"offset",Integer(0,4294967294LL));
            auto network=Record({{"category",Text(96)},{"direction",Choice({"out","in","both"})}});
            Optional(network,"label",Text(96));
            auto resolution=Record({{"bands",List(band,1,32)},{"every",Integer(1,4294967295LL)}});
            Optional(resolution,"offset",Integer(0,4294967294LL));
            Optional(resolution,"stamp",Integer(1,kMaxFields));
            Optional(resolution,"spread",flag);
            Optional(resolution,"field",Integer(1,kMaxFields));
            Optional(resolution,"network",network);
            Optional(resolution,"space",NeighborhoodSchema(false));
            Optional(change,"resolution",resolution);
        }
        Optional(change,"computation",ComputationSchema(true));
        auto side=Record({});
        Optional(side,"objects",List(Integer(1,kMaxEntities),1,kMaxEntities));
        Optional(side,"category",Text(96));
        Optional(side,"generated_only",flag);
        Optional(side,"capacity",Integer(0,4096));
        Optional(side,"capacity_field",Integer(1,kMaxFields));
        Optional(side,"key",Integer(1,kMaxFields));
        Optional(side,"where",condition);
        auto matching=Record({{"op",Choice({"match"})},{"from",side},{"to",side},{"label",Text(96)}});
        Optional(matching,"policy",Choice({"extend","rebalance"}));
        Optional(matching,"allow_self",flag);
        Optional(matching,"limit",Integer(1,4096));
        Optional(matching,"cost_property",Text(64));
        Optional(matching,"properties",Value(Value::Object{{"type",Value("object")}}));
        Optional(matching,"minimum",Integer(0,4096));
        Optional(matching,"every",Integer(1));
        Optional(matching,"offset",Integer(0));
        Optional(matching,"domain",Text(64));
        Optional(matching,"phase",Text(64));
        Optional(matching,"event",Choice({"sample","tick","cycle","phase"}));
        Optional(matching,"delay",Integer(0));
        Optional(matching,"duration",Integer(1));
        const auto port=Value(Value::Object{{"oneOf",Value(Value::Array{
            Record({{"from",Integer(1,kMaxFields)}}),Record({{"to",Integer(1,kMaxFields)}}),
            Record({{"literal",Scalar()}}),Record({{"context",Choice({"from_id","to_id","time","from_category","to_category","linked"})}})
        })}});
        const auto version=Value(Value::Object{{"oneOf",Value(Value::Array{Integer(1,2147483647LL),Text(64)})}});
        if (!dynamic) {
            Optional(change,"opening",Text(96));
            Optional(change,"roster",List(Record({{"index",Integer(1,1024)},
                {"id",Integer(static_cast<i64>(population::first_identity),static_cast<i64>(population::serial_identity-1))},
                {"name",Text(96)}}),1,1024));
            Optional(matching,"opening",Text(96));
        }
        Optional(matching,"computation",Record({{"models",List(ModelSchema(version),1,1)},{"inputs",List(port,0,16)}}));
        return List(Value(Value::Object{{"oneOf",Value(Value::Array{std::move(change),std::move(matching)})}}),1,128);
    };
    Optional(schema,"population",changes(false));
    Optional(schema,"step_links",links(false));
    auto action=Record({{"name",Text(48)}});
    Optional(action,"rule_id",Integer(1));
    auto argument=Record({{"id",Text(64)},{"kind",Choice({"int","real","bool","text"})}});
    Optional(argument,"label",Text(128));
    Optional(argument,"min",Value(Value::Object{{"type",Value("number")}}));
    Optional(argument,"max",Value(Value::Object{{"type",Value("number")}}));
    Optional(argument,"unit",Text(128));
    Optional(argument,"semantic",Text(128));
    Optional(argument,"max_bytes",Integer(1,1024));
    Optional(argument,"default",Scalar());
    Optional(argument,"options",List(Scalar(),1,128));
    Optional(argument,"samples",List(Scalar(),1,128));
    auto receiver=Record({{"to",Value(Value::Object{{"oneOf",Value(Value::Array{
        Choice({"actor","target"}),Integer(1,kMaxEntities)})}})},{"field",Integer(1,kMaxFields)}});
    Optional(receiver,"op",Choice({"add","set"}));
    Optional(argument,"write",std::move(receiver));
    Optional(action,"arguments",List(std::move(argument),1,16));
    auto communication=Record({{"audience",Choice({"named","target"})}});
    Optional(communication,"message",Text(48));
    Optional(communication,"claim",Text(48));
    Optional(action,"communication",std::move(communication));
    Optional(action,"links",links(true));
    Optional(action,"population",changes(true));
    Optional(action,"elapsed",Integer(1));
    Optional(action,"duration",Integer(1));
    Optional(action,"cancellable",flag);
    auto reservation=Record({{"field",Integer(1,kMaxFields)},{"amount",Integer(1)}});
    Optional(reservation,"spent",Integer(0));
    Optional(action,"reserve",std::move(reservation));
    Optional(action,"computation",ComputationSchema(true));
    Optional(schema,"actions",List(std::move(action),1,kMaxLaws));
    const auto* model_list=core::Member(*core::Member(computation,"properties"),"models");
    auto semantic=Record({
        {"models",List(*core::Member(*model_list,"items"),0,64)},
        {"constraints",List(Record({{"id",Text(96)},{"message",Text(512)},{"phase",Choice({"state","transition"})},
            {"scope",Text(128)},{"model",Text(96)},{"version",Value(Value::Object{{"oneOf",Value(Value::Array{Integer(1,2147483647LL),Text(64)})}})},{"inputs",List(Text(512),0,16)}}),0,256)}});
    const Value struct_value(Value::Object{{"type",Value("object")}});
    const auto assigned=List(Integer(1,kMaxFields),0,kMaxFields);
    auto category_assignment=Record({{"category",Text(128)},{"fields",assigned}});
    Optional(category_assignment,"origin",Choice({"all","initial","generated"}));
    auto assignment=Value(Value::Object{{"oneOf",Value(Value::Array{
        Record({{"entity",Integer(1,4294967295LL)},{"fields",assigned}}),std::move(category_assignment)})}});
    Optional(semantic,"types",List(Record({{"class_name",Text(48)},{"reference",struct_value},{"definition",struct_value},
        {"instances",List(std::move(assignment),1,kMaxEntities)}}),1,kMaxEntities));
    Optional(schema,"semantics",std::move(semantic));
    auto clock=Record({});
    Optional(clock,"rule_id",Integer(1));
    Optional(clock,"name",Text(96));
    Optional(clock,"title",Text(128));
    Optional(clock,"delta",Integer(1));
    Optional(clock,"interval_ms",Integer(0,86400000));
    auto epoch=Record({{"at",Integer()},{"origin",Integer()},{"numerator",Integer(-1000000,1000000)},{"denominator",Integer(1,1000000)}});
    auto domain=Record({{"id",Text(64)},{"title",Text(96)},{"unit",Text(32)},{"at",Integer()},{"origin",Integer()},
        {"numerator",Integer(-1000000,1000000)},{"denominator",Integer(1,1000000)}});
    Optional(domain,"parent",Text(64));
    Optional(domain,"period",Integer(1));
    Optional(domain,"epochs",List(std::move(epoch),0,256));
    Optional(domain,"phases",List(Record({{"id",Text(64)},{"title",Text(96)},{"length",Integer(1)}}),1,256));
    Optional(clock,"domains",List(std::move(domain),1,64));
    Optional(schema,"clock",std::move(clock));
    return schema;
}

bool Compile(const core::Value& proposal, core::Value& content, std::string& error) {
    error.clear();
    core::JsonSchema schema;
    core::SchemaViolation violation;
    if (!core::JsonSchema::Create(Schema(), schema, &error)) return false;
    std::string encoded;
    if (core::SerializeCanonicalJson(proposal, encoded) != core::JsonError::NONE)
        return Fail(error, "提案的 JSON 格式或大小无效");
    if (!schema.Validate(proposal, &violation))
        return Fail(error, "提案 " + violation.instance_path + " 不符合约定 " + violation.keyword);
    if (Blank(String(proposal, "title")) || Blank(String(proposal, "summary")))
        return Fail(error, "请填写世界标题和简介");
    package::native::Dependencies extensions;
    if (!package::native::Local()->Resolve(proposal,extensions,error)) return false;
    const package::native::Scope binding(extensions);
    Value::Array fields, entities, relations, rules, categories, types;
    std::set<std::string> field_names, entity_names;
    std::vector<std::string> kinds;
    const auto& attributes = Rows(proposal, "fields");
    for (const auto& row : attributes) {
        HostFieldSchemaSpec field;
        auto spec=std::get<Value::Object>(row.data);
        spec.emplace_back("field_id",sub_detail::DecU64(fields.size()+1));
        if (!HostFieldSchemaSpec::FromValue(Value(std::move(spec)),field))
            return Fail(error,"属性「"+String(row,"name")+"」定义或取值范围无效");
        kinds.push_back(field.kind);
        if (Blank(field.name) || !field_names.insert(field.name).second)
            return Fail(error, "属性名称为空或重复 " + field.name);
        fields.push_back(field.ToValue());
    }

    auto category_map=DefaultCategories();
    const auto& objects = Rows(proposal, "entities");
    std::size_t columns = 1;
    while (columns * columns < objects.size()) ++columns;
    const auto rows = (objects.size() + columns - 1) / columns;
    for (const auto& row : objects) {
        const auto& name = String(row, "name");
        if (Blank(name) || !entity_names.insert(name).second) return Fail(error, "对象名称为空或重复 " + name);
        const auto& values = Rows(row, "values");
        if (values.size() != attributes.size()) return Fail(error, "对象「" + name + "」的初值数量与属性数量不一致");
        Value::Object initial;
        for (std::size_t i = 0; i < values.size(); ++i) {
            const auto& key=String(attributes[i],"name");
            const auto& kind=kinds[i];
            const auto& input=values[i];
            if (std::holds_alternative<std::monostate>(input.data)) continue;
            const auto* decimal=std::get_if<core::Decimal>(&input.data);
            i64 n{};
            kernel::PropertyValue parsed;
            if ((kind=="int" && (!decimal || !core::ParseJsonInteger(decimal->text,n) ||
                                  n < -kExactInteger || n > kExactInteger)) ||
                (kind=="bool" && !std::holds_alternative<bool>(input.data)) ||
                (kind=="real" && !decimal) || (kind=="text" && !std::holds_alternative<std::string>(input.data)) ||
                !sub_detail::JsonToProp(kind,input,parsed))
                return Fail(error,"对象「"+name+"」的「"+key+"」初值需要 "+kind+" 类型且在范围内");
            initial.emplace_back(key,authoring_pipeline::EditorValue(parsed));
        }
        const auto i = entities.size();
        const auto category=core::Member(row,"category") ? String(row,"category") : std::string("entity");
        if (Blank(category)) return Fail(error,"对象类别不能为空白");
        category_map.try_emplace(category,HostCategorySpec{category,category,"#82d4cc"});
        entities.emplace_back(Value::Object{
            {"id", sub_detail::DecU64(i + 1)}, {"name", Value{name}}, {"category", Value{category}},
            {"grid_x", sub_detail::DecU64(16 * (i % columns + 1) / (columns + 1))},
            {"grid_y", sub_detail::DecU64(16 * (i / columns + 1) / (rows + 1))},
            {"fields", Value{std::move(initial)}}});
    }

    const auto count = static_cast<i64>(entities.size());
    std::set<std::tuple<i64, i64, std::string>> links;
    std::set<i64> subjects;
    for (i64 n=1;n<=count;++n) subjects.insert(n);
    for (const auto& batch:Rows(proposal,"population")) for (const auto& alias:Rows(batch,"roster")) {
        i64 id{};
        if (!ReadI64Json(alias,"id",id) || !subjects.insert(id).second ||
            !entity_names.insert(String(alias,"name")).second)
            return Fail(error,"开局成员的身份或名称与其他对象重复");
    }
    for (const auto& link : Rows(proposal, "links")) {
        i64 from{}, to{};
        const auto& label = String(link, "label");
        if (!ReadI64Json(link, "from", from) || !ReadI64Json(link, "to", to) ||
            !subjects.contains(from) || !subjects.contains(to) || Blank(label))
            return Fail(error, "关联的起点、终点或名称无效");
        if (!links.emplace(from, to, label).second) return Fail(error, "关联重复 " + label);
        RelationTerm term;
        if (!term.Read(link,error)) return false;
        Value::Object definition{{"from_entity", DecI64(from)}, {"to_entity", DecI64(to)},
            {"type_id", DecI64(1)}, {"note", Value{label}}};
        term.Write(definition);
        relations.emplace_back(std::move(definition));
    }
    for (const auto& law:Rows(proposal,"laws")) {
        const auto* selector=core::Member(law,"selector");
        if (selector && *selector!=Value("fixed")) continue;
        i64 entity{},field{},source{};
        if (!ReadI64Json(law,"entity",entity) || !subjects.contains(entity)) return Fail(error,"法则对象无效");
        if (entity>count) continue;
        const auto& values=Rows(objects[static_cast<std::size_t>(entity-1)],"values");
        const auto present=[&](i64 id) {
            return id>0 && static_cast<std::size_t>(id)<=values.size() &&
                !std::holds_alternative<std::monostate>(values[static_cast<std::size_t>(id-1)].data);
        };
        if (!ReadI64Json(law,"field",field) || !present(field) ||
            (String(law,"op")=="when" && (!ReadI64Json(law,"source",source) || !present(source))))
            return Fail(error,"法则「"+String(law,"name")+"」引用了该对象不具备的属性");
    }
    if (!MakeRules(proposal,subjects,kinds,rules,error)) return false;

    for (const auto& [_, category] : category_map) categories.push_back(category.ToValue());
    auto defaults=DefaultRelationTypes();
    if (!RelationField::Read(core::Member(proposal,"relation_fields"),defaults.at(1).attributes))
        return Fail(error,"关系属性需要不重复且不含冒号的名称、存储类型与可选单位");
    for (const auto& [_, type] : defaults) types.push_back(type.ToValue());
    Value generated{Value::Object{
        {"title", *core::Member(proposal, "title")}, {"summary", *core::Member(proposal, "summary")},
        {"domain", Value{"custom"}}, {"domain_label", Value{"通用世界"}},
        {"categories", Value{std::move(categories)}}, {"relation_types", Value{std::move(types)}},
        {"fields", Value{std::move(fields)}}, {"entities", Value{std::move(entities)}},
        {"relations", Value{std::move(relations)}}, {"rules", Value{std::move(rules)}}}};
    if (const auto* data=core::Member(proposal,"semantics")) {
        const auto semantics=computation::DefineSemantics(*data,error);
        if (!semantics) return false;
        auto& body=std::get<Value::Object>(generated.data);
        body.emplace_back("semantics",semantics->source);
        body.emplace_back("semantics_lock",semantics->lock);
    }
    if (extensions) extensions->Write(std::get<Value::Object>(generated.data));
    if (const auto* application=core::Member(proposal,"application"))
        std::get<Value::Object>(generated.data).emplace_back("application",*application);
    if (const auto* views=core::Member(proposal,"views"))
        std::get<Value::Object>(generated.data).emplace_back("views",*views);
    if (const auto* gameplay=core::Member(proposal,"gameplay"))
        std::get<Value::Object>(generated.data).emplace_back("gameplay",*gameplay);
    core::u64 max_bytes{};
    if (!core::ParseRevisionU64(authoring_pipeline::StudioLimits().max_definition_bytes, max_bytes) ||
        core::SerializeCanonicalJson(generated, encoded) != core::JsonError::NONE || encoded.size() > max_bytes)
        return Fail(error, "生成的蓝图超出工作台定义容量，请精简名称或条目");

    const auto blueprint = authoring_pipeline::ReadBlueprint("proposal", generated, true, error);
    if (!blueprint) return false;
    for (const auto& rule : blueprint->rules)
        if (blueprint_play::NeedsParameter(rule) && (!blueprint->gameplay ||
            !blueprint->gameplay->actions.contains(rule.rule_id) ||
            !blueprint->gameplay->actions.at(rule.rule_id).parameter))
            return Fail(error,"请为「"+rule.title+"」设置玩家参数的整数范围");
    content = std::move(generated);
    return true;
}

} // namespace worldloom::apps::authoring_blueprint
