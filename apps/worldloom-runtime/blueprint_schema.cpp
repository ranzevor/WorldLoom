#include <worldloom/package/objective.hpp>
#include "relation_routes.hpp"
#include "role_metric.hpp"
#include "goal_bindings.hpp"
#include "blueprint_play.hpp"
#include "typed_expression.hpp"
#include <numbers>
#include <tuple>
#include <utility>
#include <cmath>
#include <worldloom/core/sha256.hpp>

#include <worldloom/core/json_schema.hpp>

namespace worldloom::apps::blueprint_play {
namespace {
using namespace core;
using namespace kernel;
using sub_detail::DecI64;
using sub_detail::ReadI64Json;
using sub_detail::ReadU64Json;

constexpr i64 kExact = 9007199254740991LL;

Value Record(Value::Object properties, std::initializer_list<const char*> names) {
    Value::Array required;
    for (auto name : names) required.emplace_back(name);
    return Value(Value::Object{{"type",Value("object")},{"properties",Value(std::move(properties))},
        {"additionalProperties",Value(false)},{"required",Value(std::move(required))}});
}

Value List(Value element, i64 min, i64 max) {
    return Value(Value::Object{{"type",Value("array")},{"items",std::move(element)},
        {"minItems",DecI64(min)},{"maxItems",DecI64(max)}});
}

Value Choice(std::initializer_list<const char*> names) {
    Value::Array values;
    for (auto name : names) values.emplace_back(name);
    return Value(Value::Object{{"type",Value("string")},{"enum",Value(std::move(values))}});
}

const Value::Array& Rows(const Value& parent, const char* key) {
    static const Value::Array empty;
    const auto* v = Member(parent,key);
    const auto* items = v ? std::get_if<Value::Array>(&v->data) : nullptr;
    return items ? *items : empty;
}

std::string Text(const Value& item, const char* key) {
    std::string value;
    (void)common_detail::ReadString(item,key,value);
    return value;
}

bool Bad(std::string& error, std::string reason) {
    error = std::move(reason);
    return false;
}

bool Id(const Value& value, u64& id) {
    if (const auto* d = std::get_if<Decimal>(&value.data)) return ParseJsonInteger(d->text,id) && id;
    if (const auto* s = std::get_if<std::string>(&value.data)) return ParseJsonInteger(*s,id) && id;
    return false;
}

struct Scope {
    bool package_clock{};
    std::set<u64> entities;
    std::map<u32,std::string> public_fields;
    std::map<RuleId,const HostRuleSpec*> rules;

    bool Conditions(const Value& row, std::vector<Condition>& result, std::string& error) const {
        for (const auto& item : Rows(row,"conditions")) {
            Condition condition;
            u64 field{};
            if (!ReadU64Json(item,"entity_id",condition.entity) || !entities.contains(condition.entity) ||
                !ReadU64Json(item,"field_id",field) || field > (std::numeric_limits<u32>::max)() ||
                !public_fields.contains(static_cast<u32>(field)))
                return Bad(error,"玩法条件需要当前对象和公开属性");
            condition.field = static_cast<u32>(field);
            condition.op = Text(item,"op");
            const auto& kind=public_fields.at(condition.field);
            const auto* value=Member(item,"value");
            if (!value || (kind=="bool" && !std::holds_alternative<bool>(value->data)) ||
                (kind=="text" && !std::holds_alternative<std::string>(value->data)) ||
                ((kind=="int" || kind=="real") && !std::holds_alternative<Decimal>(value->data)) ||
                !sub_detail::JsonToProp(kind,*value,condition.value))
                return Bad(error,"比较值与属性类型不一致");
            if ((kind=="bool" || kind=="text") && condition.op!="eq" && condition.op!="ne")
                return Bad(error,"文字和开关只允许等于或不等于");
            if (kind=="int") {
                const auto number=std::get<i64>(condition.value.StorageValue());
                if (number < -kExact || number>kExact) return Bad(error,"比较值超出整数精度范围");
            }
            result.push_back(std::move(condition));
        }
        return true;
    }
};

bool ReadConfidence(const Value& record,const char* name,double& out) {
    const auto* raw=Member(record,name);
    if (!raw) return true;
    computation::typed::Scalar value;
    if (!computation::typed::FromJson(*raw,value) || !value.IsNumeric()) return false;
    out=computation::typed::Real(value);
    return out>=0 && out<=1;
}

bool ReadKnowledge(const Value& source,const Scope& scope,Role& role,std::string& error) {
    auto& rules=role.knowledge.emplace();
    const auto fail=[&](std::string_view text){return Bad(error,"角色「"+role.title+"」"+std::string(text));};
    const auto duration=[&](const char* name,std::optional<u64>& value) {
        return !Member(source,name) || (ReadU64Json(source,name,value.emplace()) && *value<=static_cast<u64>(kExact));
    };
    if (!duration("valid_for",rules.valid_for) || !duration("retain_for",rules.retain_for) ||
        (rules.valid_for && rules.retain_for && *rules.retain_for<*rules.valid_for))
        return fail("的记忆保留时长应大于或等于观察有效时长");
    u64 half_life{};
    if (Member(source,"half_life")) {
        if (!ReadU64Json(source,"half_life",half_life) || !half_life || half_life>static_cast<u64>(kExact))
            return fail("的置信半衰期必须为正整数");
        rules.decay=static_cast<f32>(std::numbers::ln2/static_cast<double>(half_life));
    }
    double weight=1.;
    if (!ReadConfidence(source,"confidence",weight)) return fail("的观察置信度应为 0 至 1 之间的数值");
    rules.confidence=static_cast<f32>(weight);
    rules.on_sight=Text(source,"observe")=="sight";
    if ((Member(source,"max_facts") && (!ReadU64Json(source,"max_facts",rules.max_facts) ||
            !rules.max_facts || rules.max_facts>65536)) ||
        (Member(source,"max_events") && (!ReadU64Json(source,"max_events",rules.max_events) ||
            !rules.max_events || rules.max_events>65536)))
        return fail("的认知容量应在 1 到 65536 之间");
    std::set<std::string> names;
    std::set<RuleId> response_actions;
    for (const auto& raw:Rows(source,"channels")) {
        auto& item=rules.channels.emplace_back();
        item.id=Text(raw,"id");
        item.title=Text(raw,"title");
        item.from_role=Text(raw,"from_role");
        u64 action{},field{};
        if (item.id.empty() || item.id=="direct" || item.title.empty() || !names.insert(item.id).second ||
            !ReadU64Json(raw,"rule_id",action) || !std::in_range<RuleId>(action) ||
            !scope.rules.contains(static_cast<RuleId>(action)))
            return fail("的消息通道需要唯一标识、名称和可用行动");
        item.rule=static_cast<RuleId>(action);
        const auto& communication=scope.rules.at(item.rule)->arguments.communication;
        item.addressed=Text(raw,"audience")!="named";
        if (communication) {
            if (item.addressed!=communication->targeted || Member(raw,"relay"))
                return fail("的对白通道按行动声明的范围直接接收，不能把另一条消息当成当前行动的内容");
            if (!communication->message.empty() && !role.remember_actions)
                return fail("需要开启行动记忆才能保存对白");
        }
        if (!communication || !communication->claim.empty()) {
            if (!ReadU64Json(raw,"subject_id",item.subject) || !scope.entities.contains(item.subject) ||
                !ReadU64Json(raw,"field_id",field) || !std::in_range<u32>(field) ||
                !role.observed_fields.contains(static_cast<u32>(field)))
                return fail("的消息通道应指定可记忆的对象和属性");
            item.field=static_cast<u32>(field);
            if (communication && (!scope.public_fields.contains(item.field) ||
                communication->kind!=scope.public_fields.at(item.field))) return fail("的声称参数与接收属性的类型不同");
        } else if (Member(raw,"subject_id") || Member(raw,"field_id"))
            return fail("的纯对白通道不需要属性和对象");
        if (Member(raw,"reply_rule_id")) {
            u64 reply{};
            if (!communication || communication->message.empty() || !ReadU64Json(raw,"reply_rule_id",reply) ||
                !std::in_range<RuleId>(reply) || !scope.rules.contains(static_cast<RuleId>(reply)) ||
                !response_actions.insert(static_cast<RuleId>(reply)).second)
                return fail("的回应需要独立的行动和带文字的消息通道");
            item.reply_rule=static_cast<RuleId>(reply);
            const auto& response=*scope.rules.at(item.reply_rule);
            if (!IsImmediateAction(response) || !UsesTarget(response) || NeedsParameter(response) || response.IsAdvance())
                return fail("的回应需要一项有目标的即时行动，输入请使用具名参数");
        }
        double trust=1.;
        if (!ReadConfidence(raw,"trust",trust)) return fail("的通道信任权重应在 0 到 1 之间");
        item.trust=static_cast<f32>(trust);
        (void)common_detail::ReadBool(raw,"relay",item.relay);
    }
    const Value identity(Value::Array{Value(std::to_string(role.actor)),Value(role.id),Value(role.memory_scope)});
    if (CanonicalJsonSha256Hex(identity,role.memory_scope)!=JsonError::NONE) return fail("无法确定记忆所属范围");
    return true;
}

bool ReadPrerequisites(const Value& raw,const Scope& scope,const Role& role,Directive& directive,std::string& error) {
    for (const auto& condition:Rows(raw,"knowledge")) {
        auto& trigger=directive.knowledge.emplace_back();
        trigger.state=Text(condition,"state");
        u64 field{};
        if (!ReadU64Json(condition,"entity_id",trigger.entity) || !scope.entities.contains(trigger.entity) ||
            !ReadU64Json(condition,"field_id",field) || !std::in_range<u32>(field) ||
            !role.observed_fields.contains(static_cast<u32>(field)) ||
            !ReadConfidence(condition,"min_confidence",trigger.confidence))
            return Bad(error,"职责「"+directive.title+"」依赖的记忆字段或置信度无效");
        trigger.field=static_cast<u32>(field);
        if (Member(condition,"value") || Member(condition,"op")) {
            std::vector<Condition> comparison;
            if (!Member(condition,"op") || !Member(condition,"value") || trigger.state=="expired" ||
                trigger.state=="unknown" || !scope.Conditions(Value(Value::Object{
                    {"conditions",Value(Value::Array{condition})}}),comparison,error) || comparison.size()!=1)
                return Bad(error,"职责「"+directive.title+"」只能比较该角色可知的记忆值");
            trigger.comparison=std::move(comparison.front());
        }
    }
    return true;
}

bool ReadVision(const Value& source,const Scope& scope,Role& role,std::string& error) {
    auto& vision=role.vision.emplace();
    vision.scope=Text(source,"scope");
    const auto fail=[&](std::string message){return Bad(error,"角色「"+role.title+"」的视野 "+message);};
    if (Member(source,"links")) vision.links=Text(source,"links");
    if (Member(source,"scheduled") && !common_detail::ReadBool(source,"scheduled",vision.scheduled))
        return Bad(error,"预约关系可见性需要布尔值");
    if (Member(source,"fields")) {
        auto& list=vision.fields.emplace();
        for (const auto& item:Rows(source,"fields")) {
            u64 id{};
            if (!Id(item,id) || !std::in_range<u32>(id) || !scope.public_fields.contains(static_cast<u32>(id)) ||
                !list.insert(static_cast<u32>(id)).second) return fail("只能选择不重复的公开属性");
        }
    }
    if (Member(source,"layers")) {
        auto& list=vision.layers.emplace();
        for (const auto& item:Rows(source,"layers"))
            if (!list.insert(std::get<std::string>(item.data)).second) return fail("不能重复选择图层");
    }
    const auto uses=[&](std::initializer_list<const char*> names) {
        return std::any_of(names.begin(),names.end(),[&](const char* name){return Member(source,name)!=nullptr;});
    };
    if (vision.scope=="objects") {
        for (const auto& item:Rows(source,"objects")) {
            u64 id{};
            if (!Id(item,id) || !scope.entities.contains(id) || !vision.objects.insert(id).second)
                return fail("请指定存在且未重复的对象");
        }
        if (vision.objects.empty()) return fail("请选择可见对象");
    } else if (Member(source,"objects")) return fail("只有指定对象模式可设置对象清单");
    if (vision.scope=="network") {
        if (Member(source,"direction")) vision.direction=Text(source,"direction");
        if (!Member(source,"links")) vision.links="visible";
        vision.label=Text(source,"label");
        u64 hops{};
        if (Member(source,"hops")) {
            if (!ReadU64Json(source,"hops",hops) || !hops || hops>32) return fail("关系深度应在 1 至 32 之间");
            vision.hops=static_cast<u32>(hops);
        }
    } else if (uses({"direction","label","hops"})) return fail("关系筛选仅可用于关系范围");
    if (vision.scope=="range") {
        if (Member(source,"metric")) vision.metric=Text(source,"metric");
        const auto field=[&](const char* key,u32& result) {
            u64 id{};
            if (!ReadU64Json(source,key,id) || !std::in_range<u32>(id) || !id) return false;
            result=static_cast<u32>(id);
            const auto which=scope.public_fields.find(result);
            return which!=scope.public_fields.end() && (which->second=="int" || which->second=="real") &&
                (!vision.fields || vision.fields->contains(result));
        };
        const auto positive=[&](const char* key,double& result) {
            const auto* item=Member(source,key);
            PropertyValue number;
            if (!item || !sub_detail::JsonToProp("real",*item,number)) return false;
            const auto* real=std::get_if<double>(&number.StorageValue());
            if (!real || !std::isfinite(*real) || *real<=0) return false;
            result=*real;
            return true;
        };
        if (!field("x_field",vision.x) || !field("y_field",vision.y) || vision.x==vision.y ||
            !positive("distance",vision.distance)) return fail("请指定两个不同的可见数值坐标及正距离");
        if (Member(source,"z_field") && (vision.metric!="plane" || !field("z_field",vision.z) ||
            vision.z==vision.x || vision.z==vision.y)) return fail("第三坐标须为不同的可见数值属性，限直角坐标");
        if (vision.metric=="torus") {
            if (!positive("width",vision.width) || !positive("height",vision.height))
                return fail("环绕坐标须指定两个方向的周期");
        } else if (uses({"width","height"})) return fail("宽高周期只适用于环绕坐标");
        if (vision.metric=="sphere" || vision.metric=="poincare") {
            if (!positive("radius",vision.radius)) return fail("请指定空间半径");
        } else if (Member(source,"radius")) return fail("球面与庞加莱圆盘可指定半径");
    } else if (uses({"metric","x_field","y_field","z_field","distance","radius","width","height"}))
        return fail("坐标与距离仅适用于空间范围");
    const Value identity(Value::Array{Value(std::to_string(role.actor)),Value(role.id),source});
    if (CanonicalJsonSha256Hex(identity,role.memory_scope)!=JsonError::NONE) return fail("无法记录角色认知范围");
    return true;
}

bool Parse(const Value& input, const Scope& scope, Definition& out, std::string& error) {
    static const auto schema = [] {
        JsonSchema result;
        std::string err;
        if (!JsonSchema::Create(Schema(),result,&err)) throw std::logic_error(err);
        return result;
    }();
    SchemaViolation problem;
    if (!schema.Validate(input,&problem))
        return Bad(error,"玩法设定 "+problem.instance_path+" 无效 "+problem.keyword);
    out.source = input;
    if (const auto* policy=Member(input,"initiative")) {
        out.common_boundary=Text(*policy,"planning")=="common";
        out.initiative=Text(*policy,"order");
        if (out.initiative=="field") {
            u64 field{};
            if (!ReadU64Json(*policy,"field",field) || !std::in_range<u32>(field) ||
                !scope.public_fields.contains(static_cast<u32>(field))) return Bad(error,"行动顺序需要公开属性");
            out.priority_field=static_cast<u32>(field);
            const auto& kind=scope.public_fields.at(out.priority_field);
            if (kind!="int" && kind!="real") return Bad(error,"行动顺序需要数值属性");
            (void)common_detail::ReadBool(*policy,"descending",out.descending);
        } else if (Member(*policy,"field") || Member(*policy,"descending"))
            return Bad(error,"按属性排序时才能指定优先级属性和排序方向");
    }
    out.objective = Text(input,"objective");
    (void)common_detail::ReadBool(input,"hide_unavailable",out.hide_unavailable);
    std::map<u64,bool> shared;
    std::set<RuleId> offered;
    for (const auto& raw : Rows(input,"roles")) {
        Role role;
        role.id = Text(raw,"id");
        role.title = Text(raw,"title");
        if (role.id.find_first_not_of(" \r\n\t")==std::string::npos ||
            role.title.find_first_not_of(" \r\n\t")==std::string::npos || out.Find(role.id))
            return Bad(error,"角色标识与名称不能为空，标识不能重复");
        if (!ReadU64Json(raw,"actor_id",role.actor) || !scope.entities.contains(role.actor))
            return Bad(error,"角色「"+role.title+"」没有对应的世界对象");
        (void)common_detail::ReadBool(raw,"shared",role.shared);
        (void)common_detail::ReadBool(raw,"player_allowed",role.player_allowed);
        (void)common_detail::ReadBool(raw,"agent_allowed",role.agent_allowed);
        (void)common_detail::ReadBool(raw,"remember_actions",role.remember_actions);
        if (const auto* vision=Member(raw,"vision");vision && !ReadVision(*vision,scope,role,error)) return false;
        for (const auto& item:Rows(raw,"observed_fields")) {
            u64 field{};
            if (!Id(item,field) || !std::in_range<u32>(field) || !scope.public_fields.contains(static_cast<u32>(field)) ||
                (role.vision && role.vision->fields && !role.vision->fields->contains(static_cast<u32>(field))) ||
                !role.observed_fields.insert(static_cast<u32>(field)).second)
                return Bad(error,"角色「"+role.title+"」只能记住本角色可见且未重复选择的公开属性");
        }
        if (const auto* rules=Member(raw,"knowledge");rules && !ReadKnowledge(*rules,scope,role,error)) return false;
        if (!role.player_allowed && !role.agent_allowed) return Bad(error,"请为角色指定玩家或 Agent");
        const auto [where,first] = shared.emplace(role.actor,role.shared);
        if (!first && (!where->second || !role.shared)) return Bad(error,"同一个对象分配给多个角色时须设为共享");
        for (const auto& id : Rows(raw,"rule_ids")) {
            u64 rule{};
            if (!Id(id,rule) || !scope.rules.contains(rule) || !IsPlayableAction(*scope.rules.at(rule)))
                return Bad(error,"角色「"+role.title+"」引用的行动不存在或不能用于游玩");
            if (std::find(role.rules.begin(),role.rules.end(),rule)!=role.rules.end())
                return Bad(error,"同一角色重复分配了相同行动");
            role.rules.push_back(rule);
            offered.insert(rule);
        }
        std::set<std::string> goals;
        for (const auto& directive:Rows(raw,"directives")) {
            auto& entry=role.directives.emplace_back();
            entry.id=Text(directive,"id");
            entry.title=Text(directive,"title");
            if (Member(directive,"skip_blocked") &&
                !common_detail::ReadBool(directive,"skip_blocked",entry.skip_blocked.emplace()))
                return Bad(error,"职责受阻后的处理方式需要开关值");
            const auto* goal=Member(directive,"goal");
            if (!goal || !role.agent_allowed || entry.id=="*" || entry.id.find_first_not_of(" \r\n\t")==entry.id.npos ||
                entry.title.find_first_not_of(" \r\n\t")==entry.title.npos || !goals.insert(entry.id).second)
                return Bad(error,"角色职责需要 Agent 权限、不重复的标识、名称和目标");
            entry.goal=*goal;
            if (!ReadPrerequisites(directive,scope,role,entry,error)) return false;
            if (const auto* timing=Member(directive,"schedule")) {
                const auto step=std::find_if(scope.rules.begin(),scope.rules.end(),[](const auto& row){return row.second->IsAdvance();});
                if (!entry.schedule.Read(*timing,error) || !entry.schedule.Valid(
                    step==scope.rules.end()?nullptr:step->second->timeline.get(),error)) return false;
            }
            const auto read_conditions=[&](const Value& owner,std::vector<Condition>& list) {
                if (!scope.Conditions(owner,list,error)) return false;
                for (const auto& c:list) {
                    if (!role.vision) continue;
                    const auto& vision=*role.vision;
                    if ((vision.fields && !vision.fields->contains(c.field)) ||
                        (vision.scope=="self" && c.entity!=role.actor) ||
                        (vision.scope=="objects" && c.entity!=role.actor && !vision.objects.contains(c.entity)))
                        return Bad(error,"职责「"+entry.title+"」依赖不在角色视野内的属性");
                }
                return true;
            };
            std::vector<Condition> requested;
            if (!read_conditions(directive,entry.triggers) || !read_conditions(*goal,requested)) return false;
            bool seeks_metric=false;
            for (const auto& condition:Rows(*goal,"metrics")) {
                RoleMetric metric;
                auto fields=scope.public_fields;
                if (role.vision && role.vision->fields)
                    std::erase_if(fields,[&](const auto& item){return !role.vision->fields->contains(item.first);});
                const auto known=[&](u64 id) {
                    return scope.entities.contains(id) && (!role.vision || id==role.actor ||
                        (role.vision->scope!="self" && (role.vision->scope!="objects" || role.vision->objects.contains(id))));
                };
                if (!metric.Read(condition,fields,known,!role.vision || role.vision->links!="none",
                        role.vision?role.vision->label:std::string{},error)) return false;
                if (!metric.throughout) seeks_metric=true;
            }
            if (const auto* readings=Member(*goal,"readings")) {
                if (!computation::ReadProbes(*readings,entry.readings,error)) return false;
                const auto step=std::find_if(scope.rules.begin(),scope.rules.end(),[](const auto& row){return row.second->IsAdvance();});
                if (step==scope.rules.end() || !step->second->calculation) return Bad(error,"职责量测需要世界图层");
                computation::LayerAccess access;
                for (const auto& field:scope.public_fields)
                    if (!role.vision || !role.vision->fields || role.vision->fields->contains(field.first)) access.fields.insert(field.first);
                if (role.vision) access.layers=role.vision->layers;
                if (role.vision && role.vision->scope!="world") access.objects=scope.entities;
                if (role.vision && (role.vision->scope=="self" || role.vision->scope=="objects")) {
                    access.objects=role.vision->objects;
                    access.objects->insert(role.actor);
                }
                const auto coordinate=[&](const computation::ProbePosition& p) {
                    const auto numeric=[&](u32 id) {
                        const auto it=scope.public_fields.find(id);
                        return it!=scope.public_fields.end() && (it->second=="int" || it->second=="real");
                    };
                    return p.entity==0 || (scope.entities.contains(p.entity) && numeric(p.x) && numeric(p.y));
                };
                const auto& program=step->second->calculation->program;
                if (!program || !computation::VisibleProbes(*program,access,entry.readings) ||
                    !std::all_of(entry.readings.begin(),entry.readings.end(),[&](const auto& probe) {
                        return coordinate(probe.at) && (!probe.to || coordinate(*probe.to));
                    })) return Bad(error,"职责「"+entry.title+"」需要角色可见的图层、对象和数值坐标");
            }
            bool seeks_route=false;
            for (const auto& item:Rows(*goal,"routes")) {
                relational::Request route;
                if (!route.Read(item,error)) return false;
                if (!scope.entities.contains(route.from) || !scope.entities.contains(route.to) ||
                    (role.vision && role.vision->links=="none"))
                    return Bad(error,"路径目标需要两个世界对象和可见的关系");
                if (role.vision && !role.vision->label.empty() &&
                    ((!route.label.empty() && route.label!=role.vision->label) ||
                     (!route.costs.empty() && (route.costs.size()!=1 || !route.costs.contains(role.vision->label)))))
                    return Bad(error,"路径包含不可见的关系");
                for (const auto id:route.excluded)
                    if (!scope.entities.contains(id)) return Bad(error,"绕行路径引用了未知对象");
                if (!route.throughout) seeks_route=true;
            }
            if (!Member(*goal,"reply") && !seeks_metric && !seeks_route && requested.empty() && std::none_of(entry.readings.begin(),entry.readings.end(),
                [](const auto& probe){return !probe.throughout;}) && Rows(*goal,"population").empty() && Rows(*goal,"pending").empty() &&
                Rows(*goal,"relations").empty() && !Member(*goal,"outcome") && !Member(*goal,"earliest") && !Member(*goal,"latest"))
                return Bad(error,"职责「"+entry.title+"」需要具体目标");
            const auto permitted=[&](u64 id) {return std::find(role.rules.begin(),role.rules.end(),id)!=role.rules.end();};
            if (const auto* reply=Member(*goal,"reply")) {
                if (!role.knowledge) return Bad(error,"请先为角色配置对白接收通道");
                const auto& channels=role.knowledge->channels;
                const auto channel=std::find_if(channels.begin(),channels.end(),[&](const auto& item){
                    return item.id==Text(*reply,"channel");
                });
                if (channel==channels.end() || !channel->reply_rule || !permitted(channel->reply_rule))
                    return Bad(error,"该职责需要本角色可用的消息通道和回应行动");
                for (const auto& [name,_]:std::get<Value::Object>(goal->data))
                    if (name!="reply" && name!="bindings" && name!="max_evaluations" && name!="max_depth" && name!="costs" && name!="max_cost")
                        return Bad(error,"回应是一项独立行动，请把其他要求设为职责触发条件");
                const auto& response=*scope.rules.at(channel->reply_rule);
                ActionArguments::Values values;
                std::set<std::string> dynamic;
                for (const auto& term:Rows(*goal,"bindings")) {
                    u64 number{};
                    if (Text(term,"source")!="memory" || !ReadU64Json(term,"rule_id",number) || number!=channel->reply_rule)
                        return Bad(error,"回应的动态输入应从角色记忆中取得");
                    dynamic.insert(Text(term,"port"));
                }
                if (!response.arguments.Resolve(Member(*reply,"parameters"),values,error,&dynamic)) return false;
            }
            for (const auto& rule:Rows(*goal,"rules")) {
                u64 number{};
                if (!Id(rule,number) || !permitted(number)) return Bad(error,"职责范围引用了未开放的行动");
            }
            std::set<u64> cancellation;
            for (const auto& item:Rows(*goal,"allow_cancel")) {
                u64 number{};
                if (!Id(item,number) || !permitted(number) || !scope.rules.at(number)->Timed() ||
                    !scope.rules.at(number)->cancellable || !cancellation.insert(number).second)
                    return Bad(error,"职责只能允许取消角色可用、可中断的持续行动");
                const auto& options=Rows(*goal,"rules");
                if (!options.empty() && std::none_of(options.begin(),options.end(),[&](const auto& raw_id){
                    u64 selected{};
                    return Id(raw_id,selected) && selected==number;
                })) return Bad(error,"取消权限不能超出该职责的行动范围");
            }
            for (const auto& item:Rows(*goal,"pending")) {
                u64 number{};
                if (!ReadU64Json(item,"rule_id",number) || !permitted(number) || !scope.rules.at(number)->Timed())
                    return Bad(error,"职责中的未决目标需要该角色可执行的持续行动");
            }
            for (const auto& item:Rows(*goal,"relations")) {
                u64 from{},to{};
                if (!ReadU64Json(item,"from",from) || !ReadU64Json(item,"to",to) ||
                    !scope.entities.contains(from) || !scope.entities.contains(to))
                    return Bad(error,"职责引用的关系端点不属于当前作品");
                const auto stage=Text(item,"stage");
                if ((stage=="scheduled" || stage=="open") && (!role.vision || !role.vision->scheduled))
                    return Bad(error,"角色需要能看到已预约的关系才能按预约状态履行职责");
                const auto links=role.vision ? role.vision->links : "self";
                if (links=="none" || (links=="self" && from!=role.actor && to!=role.actor) ||
                    (role.vision && !role.vision->label.empty() && Text(item,"label")!=role.vision->label))
                    return Bad(error,"职责使用了该角色无法观察的关系");
            }
            for (const auto& term:Rows(*goal,"bindings")) if (Text(term,"source")=="memory") {
                u64 field{},subject{};
                if (!ReadU64Json(term,"subject_id",subject) || !scope.entities.contains(subject) ||
                    !ReadU64Json(term,"field_id",field) || !std::in_range<u32>(field) ||
                    !role.observed_fields.contains(static_cast<u32>(field))) return Bad(error,"动态输入只能取本角色获准记住的属性");
                const auto channel=Text(term,"channel");
                if (!channel.empty() && channel!="direct" && (!role.knowledge ||
                    std::none_of(role.knowledge->channels.begin(),role.knowledge->channels.end(),[&](const auto& option) {
                        return option.id==channel && option.field==field && option.subject==subject;
                    }))) return Bad(error,"动态输入选择的消息通道不提供该对象的属性");
            }
            GoalBindings bindings;
            if (!bindings.Read(*goal,[&](u64 id)->const ActionArguments* {
                if (!permitted(id)) return nullptr;
                const auto& include=Rows(*goal,"rules");
                if (!include.empty() && std::none_of(include.begin(),include.end(),[&](const auto& raw_id){
                    u64 number{};
                    return Id(raw_id,number) && number==id;
                })) return nullptr;
                const auto candidate=scope.rules.find(id);
                return candidate==scope.rules.end()?nullptr:&candidate->second->arguments;
            },error)) return false;
            for (const auto* field:{"parameters","costs"}) if (const auto* mapping=Member(*goal,field))
                for (const auto& [name,_]:std::get<Value::Object>(mapping->data)) {
                    u64 number{};
                    if (!ParseJsonInteger(name,number) || !permitted(number))
                        return Bad(error,"职责中的参数或成本引用了未开放的行动");
                }
        }
        if (const auto* config=Member(raw,"autonomy")) {
            const auto step=std::find_if(scope.rules.begin(),scope.rules.end(),[](const auto& row){return row.second->IsAdvance();});
            if (role.player_allowed || !role.agent_allowed || role.shared || role.directives.empty() ||
                role.rules.empty() || (step!=scope.rules.end() && std::find(role.rules.begin(),role.rules.end(),step->first)!=role.rules.end()))
                return Bad(error,"自主角色「"+role.title+"」需要独立的 Agent 席位、行动和职责");
            auto& policy=role.autonomy.emplace();
            std::set<std::tuple<RuleId,std::string,std::string>> unique;
            for (const auto& signal:Rows(*config,"after_actions")) {
                auto& trigger=policy.after.emplace_back();
                u64 number{};
                if (!ReadU64Json(signal,"rule_id",number) || !number || (step!=scope.rules.end() && number==step->first) || number==AuthorMutationRule || !std::in_range<RuleId>(number) ||
                    !scope.rules.contains(static_cast<RuleId>(number))) return Bad(error,"角色反应需要作品定义的行动");
                trigger.rule=static_cast<RuleId>(number);
                trigger.phase=Member(signal,"phase")?Text(signal,"phase"):"completed";
                trigger.participant=Member(signal,"participant")?Text(signal,"participant"):"visible";
                const auto& action=*scope.rules.at(trigger.rule);
                if (!IsPlayableAction(action) || (trigger.participant=="target" && !UsesTarget(action)) ||
                    (trigger.phase!="completed" && !action.Timed()) ||
                    !unique.emplace(trigger.rule,trigger.phase,trigger.participant).second)
                    return Bad(error,"角色反应重复，或行动没有指定的阶段与目标");
            }
            if (!policy.after.empty()) out.reactive=true;
            policy.on_clock=policy.after.empty();
            (void)common_detail::ReadBool(*config,"on_clock",policy.on_clock);
            if (!policy.on_clock && policy.after.empty()) return Bad(error,"请选择自主角色的行动触发条件");
            if (!scope.package_clock && (policy.on_clock || Member(*config,"schedule")) &&
                (step==scope.rules.end() || step->second->advance_time_delta<=0))
                return Bad(error,"定时行动需要可推进的世界时钟，事件驱动的角色可以只设置行动触发条件");
            (void)common_detail::ReadBool(*config,"skip_blocked",policy.skip_blocked);
            (void)common_detail::ReadBool(*config,"wait_for_completion",policy.wait_for_completion);
            if (Member(*config,"max_evaluations") && (!ReadU64Json(*config,"max_evaluations",policy.budget) ||
                !policy.budget || policy.budget>32768)) return Bad(error,"每轮决策可评估 1 至 32768 个候选行动");
            if (const auto* timing=Member(*config,"schedule"))
                if (!policy.schedule.Read(*timing,error) || !policy.schedule.Valid(step==scope.rules.end()?nullptr:step->second->timeline.get(),error)) return false;
        }
        out.roles.push_back(std::move(role));
    }
    for (const auto& receiver:out.roles) if (receiver.knowledge) {
        for (const auto& channel:receiver.knowledge->channels) {
            if (channel.reply_rule &&
                (std::find(receiver.rules.begin(),receiver.rules.end(),channel.reply_rule)==receiver.rules.end() ||
                 std::any_of(out.roles.begin(),out.roles.end(),[&](const auto& other){
                    return other.actor==receiver.actor && other.id!=receiver.id &&
                        std::find(other.rules.begin(),other.rules.end(),channel.reply_rule)!=other.rules.end();
                 }))) return Bad(error,"回应行动须开放给接收角色，不能与同一对象的其他席位共用");
            const auto* speaker=out.Find(channel.from_role);
            const auto speaks=[&](const Role& candidate){
                return std::find(candidate.rules.begin(),candidate.rules.end(),channel.rule)!=candidate.rules.end();
            };
            const auto& utterance=scope.rules.at(channel.rule)->arguments.communication;
            if (!speaker || speaker->actor==receiver.actor || (!utterance && !speaker->observed_fields.contains(channel.field)) ||
                !speaks(*speaker) || (channel.addressed && !UsesTarget(*scope.rules.at(channel.rule))))
                return Bad(error,"通道「"+channel.title+"」需要另一主体、发送方可用的行动和双方都能记住的属性。定向通道还需要目标。");
            if (std::any_of(out.roles.begin(),out.roles.end(),[&](const auto& other) {
                return other.actor==speaker->actor && other.id!=speaker->id && speaks(other);
            })) return Bad(error,"通道「"+channel.title+"」的发送者与其他席位共享同一对象和行动，请选用能区分发送席位的行动");
        }
    }
    for (const auto& raw:Rows(input,"controls")) {
        u64 actor{};
        if (!ReadU64Json(raw,"actor_id",actor) || !shared.contains(actor) || !shared.at(actor) || out.controls.contains(actor))
            return Bad(error,"请为一个共享对象设置一套行动裁定方式");
        auto& control=out.controls[actor];
        control.mode=Text(raw,"mode");
        control.prefer=Text(raw,"prefer");
        std::set<std::string> actors;
        std::set<RuleId> allowed;
        for (const auto& role:out.roles) if (role.actor==actor) {
            actors.insert(role.id);
            allowed.insert(role.rules.begin(),role.rules.end());
        }
        for (const auto& entry:Rows(raw,"rule_ids")) {
            u64 id{};
            if (!Id(entry,id) || !allowed.contains(id) || !control.rules.insert(id).second)
                return Bad(error,"裁定范围需要该对象已获准且未重复的行动");
        }
        if (control.mode=="quorum") {
            if (Member(raw,"order") || Member(raw,"prefer") || !ReadU64Json(raw,"votes",control.votes) ||
                control.votes<2 || control.votes>64) return Bad(error,"会签需要 2 至 64 份同意");
            (void)common_detail::ReadBool(raw,"separate_seats",control.separate_seats);
        } else {
            if (Member(raw,"votes") || Member(raw,"separate_seats") || (control.mode=="turns" && Member(raw,"prefer")))
                return Bad(error,"优先和轮流控制不能使用会签设置，仅优先控制可以选择输入来源");
            if (Member(raw,"order")) {
                for (const auto& item:Rows(raw,"order")) {
                    const auto* role=std::get_if<std::string>(&item.data);
                    if (!role || !actors.erase(*role)) return Bad(error,"控制顺序中的角色重复或不属于同一对象");
                    control.order.push_back(*role);
                }
                if (!actors.empty()) return Bad(error,"请在控制顺序中包含该对象的所有角色");
            } else {
                for (const auto& role:out.roles) if (role.actor==actor) control.order.push_back(role.id);
            }
            if (control.mode=="turns" && control.order.size()<2)
                return Bad(error,"轮流控制需要至少两个共享同一对象的角色");
        }
    }
    for (const auto& raw : Rows(input,"actions")) {
        u64 rule{};
        if (!ReadU64Json(raw,"rule_id",rule) || !scope.rules.contains(rule) || !IsPlayableAction(*scope.rules.at(rule)))
            return Bad(error,"玩法设置引用了不存在或不支持的行动");
        auto [it,inserted] = out.actions.try_emplace(rule);
        if (!inserted) return Bad(error,"同一行动的玩法设置重复");
        auto& action = it->second;
        action.description = Text(raw,"description");
        if (!scope.Conditions(raw,action.conditions,error)) return false;
        for (const auto& target : Rows(raw,"targets")) {
            u64 entity{};
            if (!Id(target,entity) || !scope.entities.contains(entity) ||
                std::find(action.targets.begin(),action.targets.end(),entity)!=action.targets.end())
                return Bad(error,"行动目标不存在或重复");
            action.targets.push_back(entity);
        }
        const auto& spec = *scope.rules.at(rule);
        if (!action.targets.empty() && !UsesTarget(spec)) return Bad(error,"只有使用目标的法则可以设置目标列表");
        if (const auto* arg=Member(raw,"parameter")) {
            Parameter p;
            p.label = Text(*arg,"label");
            if (!NeedsParameter(spec) || p.label.empty() || !ReadI64Json(*arg,"min",p.min) ||
                !ReadI64Json(*arg,"max",p.max) || p.min>p.max)
                return Bad(error,"请为可调数值提供有效的名称和取值范围");
            action.parameter = std::move(p);
        }
    }
    for (RuleId id : offered) {
        if (NeedsParameter(*scope.rules.at(id)) && (!out.actions.contains(id) || !out.actions.at(id).parameter))
            return Bad(error,"可调行动「"+scope.rules.at(id)->title+"」需要作者指定允许的整数范围");
    }
    for (const auto& raw : Rows(input,"scenes")) {
        Scene scene{Text(raw,"title"),Text(raw,"text"),{}};
        if (!scope.Conditions(raw,scene.conditions,error)) return false;
        out.scenes.push_back(std::move(scene));
    }
    for (const auto& raw : Rows(input,"endings")) {
        Ending end;
        end.title = Text(raw,"title");
        end.outcome = Text(raw,"outcome");
        if (!scope.Conditions(raw,end.conditions,error)) return false;
        out.endings.push_back(std::move(end));
    }
    if (Member(input,"restart_rule_id") && (!ReadU64Json(input,"restart_rule_id",out.restart) ||
            !offered.contains(out.restart) || !IsImmediateAction(*scope.rules.at(out.restart)) || out.endings.empty()))
        return Bad(error,"重玩需要至少一个结局和一个已分配给角色的重玩行动");
    return true;
}

} // namespace

core::Value Schema(bool numeric_ids) {
    const auto text = [](i64 size,i64 min=1) {
        return Value(Value::Object{{"type",Value("string")},{"minLength",DecI64(min)},{"maxLength",DecI64(size)}});
    };
    const auto id = numeric_ids ? Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)}})
        : Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
    const auto flag = Value(Value::Object{{"type",Value("boolean")}});
    const auto integer = Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(-kExact)},{"maximum",DecI64(kExact)}});
    const auto condition = Record({{"entity_id",id},{"field_id",id},{"op",Choice({"eq","ne","lt","lte","gt","gte"})},
        {"value",Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("boolean"),Value("string")})}})}},
        {"entity_id","field_id","op","value"});
    const auto numeric=Value(Value::Object{{"type",Value("number")}});
    const auto vision=Record({{"scope",Choice({"world","self","objects","network","range"})},
        {"links",Choice({"self","visible","none"})},{"scheduled",flag},{"objects",List(id,1,512)},{"fields",List(id,0,128)},
        {"layers",List(text(128),0,256)},{"hops",integer},{"direction",Choice({"in","out","both"})},
        {"label",text(256)},{"metric",Choice({"plane","torus","sphere","poincare"})},{"x_field",id},{"y_field",id},
        {"z_field",id},{"distance",numeric},{"radius",numeric},{"width",numeric},{"height",numeric}},{"scope"});
    const auto natural=Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(0)},{"maximum",DecI64(kExact)}});
    const auto object=Value(Value::Object{{"type",Value("object")}});
    const auto path=Record({{"from",id},{"to",id},{"label",text(96)},{"direction",Choice({"out","in","both"})},
        {"timing",Choice({"snapshot","earliest"})},{"depart_after",natural},{"depth",natural},{"max_cost",natural},{"exclude",List(id,0,512)},{"costs",object},{"cost_property",text(64)},{"present",flag},
        {"throughout",flag}},{"from","to"});
    const auto goal=Record({
        {"reply",Record({{"channel",text(96)},{"parameters",object}},{"channel"})},{"bindings",List(GoalBindings::Schema(id),1,64)},{"metrics",List(RoleMetric::Schema(id),1,16)},{"routes",List(path,1,16)},{"readings",List(computation::ProbeSchema(id),1,16)},
        {"outcome",Choice({"win","lose","end"})},{"mode",Choice({"all","any"})},{"conditions",List(condition,1,32)},
        {"relations",List(Record({{"from",id},{"to",id},{"label",text(96)},{"present",flag},
            {"stage",Choice({"active","scheduled","open"})},{"min_remaining",natural},{"throughout",flag},
            {"where",Record({{"attribute",text(64)},{"op",Choice({"eq","ne","lt","lte","gt","gte"})},
                {"value",Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("string"),Value("boolean")})}})}},
                {"attribute","op","value"})}},
            {"from","to","label","present"}),1,32)},
        {"pending",List(Record({{"rule_id",id},{"min",natural},{"max",natural}},{"rule_id"}),1,32)},
        {"population",List(Record({{"category",text(96)},{"min",natural},{"max",natural},{"generated_only",flag}},
            {"category"}),1,32)},
        {"earliest",integer},{"latest",integer},{"rules",List(id,1,512)},{"allow_cancel",List(id,1,512)},{"parameters",object},{"costs",object},
        {"max_evaluations",natural},{"max_cost",natural},{"max_depth",natural}},{});
    const auto channel=Record({{"id",text(96)},{"title",text(128)},{"from_role",text(96)},{"rule_id",id},
        {"subject_id",id},{"field_id",id},{"reply_rule_id",id},{"trust",numeric},{"relay",flag},{"audience",Choice({"target","named"})}},
        {"id","title","from_role","rule_id","audience"});
    const auto knowledge=Record({{"confidence",numeric},{"observe",Choice({"changes","sight"})},
        {"valid_for",natural},{"retain_for",natural},{"half_life",natural},{"max_events",natural},{"max_facts",natural},
        {"channels",List(channel,0,64)}},{});
    const auto memory=Record({{"entity_id",id},{"field_id",id},{"min_confidence",numeric},
        {"state",Choice({"known","observed","reported","asserted","unknown","disputed","expired"})},
        {"op",Choice({"eq","ne","lt","lte","gt","gte"})},{"value",Value(Value::Object{{"type",
            Value(Value::Array{Value("number"),Value("boolean"),Value("string")})}})}},{"entity_id","field_id","state"});
    const auto directive=Record({{"id",text(96)},{"title",text(128)},{"skip_blocked",flag},{"conditions",List(condition,0,32)},{"knowledge",List(memory,0,32)},{"schedule",object},{"goal",goal}},
        {"id","title","goal"});
    const auto trigger=Record({{"rule_id",id},{"phase",Choice({"started","completed","cancelled"})},
        {"participant",Choice({"self","target","visible"})}},{"rule_id"});
    const auto autonomy=Record({{"schedule",object},{"after_actions",List(trigger,1,128)},{"on_clock",flag},
        {"max_evaluations",natural},{"skip_blocked",flag},
        {"wait_for_completion",flag}},{});
    const auto role = Record({{"id",text(96)},{"title",text(96)},{"actor_id",id},{"player_allowed",flag},
        {"agent_allowed",flag},{"shared",flag},{"autonomy",autonomy},{"rule_ids",List(id,0,512)},
        {"remember_actions",flag},{"observed_fields",List(id,0,128)},{"vision",vision},{"knowledge",knowledge},{"directives",List(directive,0,16)}},
        {"id","title","actor_id","player_allowed","agent_allowed","shared","rule_ids"});
    const auto control=Record({{"actor_id",id},{"mode",Choice({"priority","turns","quorum"})},
        {"rule_ids",List(id,1,512)},{"order",List(text(96),1,32)},{"prefer",Choice({"player","companion"})},
        {"votes",integer},{"separate_seats",flag}},{"actor_id","mode"});
    const auto number = Record({{"label",text(96)},{"min",integer},{"max",integer}},{"label","min","max"});
    const auto action = Record({{"rule_id",id},{"description",text(512,0)},{"targets",List(id,0,512)},
        {"parameter",number},{"conditions",List(condition,0,32)}},{"rule_id"});
    const auto ending = Record({{"title",text(256)},{"outcome",Choice({"win","lose","end"})},
        {"conditions",List(condition,1,32)}},{"title","outcome","conditions"});
    const auto scene = Record({{"title",text(96)},{"text",text(2048)},
        {"conditions",List(condition,1,32)}},{"title","text","conditions"});
    const auto initiative=Record({{"order",Choice({"declared","rotate","field"})},{"field",id},{"descending",flag},
        {"planning",Choice({"sequential","common"})}},{"order","planning"});
    return Record({{"objective",text(1024,0)},{"initiative",initiative},{"roles",List(role,1,32)},{"controls",List(control,0,32)},{"actions",List(action,0,512)},
        {"scenes",List(scene,0,64)},{"hide_unavailable",flag},{"endings",List(ending,0,32)},
        {"restart_rule_id",id}},{"roles"});
}

const Role* Definition::Find(std::string_view id) const {
    const auto it = std::find_if(roles.begin(),roles.end(),[&](const auto& role){return role.id==id;});
    return it==roles.end() ? nullptr : &*it;
}

bool GoalConditions(const Value& goal,const kernel::WorldSnapshot& view,
                    const std::map<u32,HostFieldSchemaSpec>& fields,
                    std::vector<Condition>& conditions,std::string& error) {
    Scope scope;
    if (const auto* value=Member(goal,"conditions")) {
        const auto* entries=std::get_if<Value::Array>(&value->data);
        if (!entries || entries->size()>32) return Bad(error,"目标需要 0 至 32 个条件");
        for (const auto& entry:*entries) {
            const auto op=Text(entry,"op");
            if (op!="eq" && op!="ne" && op!="lt" && op!="lte" && op!="gt" && op!="gte")
                return Bad(error,"目标需要明确的比较运算");
        }
    }
    for (const auto& [id,_]:view.entities) scope.entities.insert(id.value);
    for (const auto& [id,field]:fields) scope.public_fields.emplace(id,field.kind);
    if (!scope.Conditions(goal,conditions,error)) return false;
    for (const auto& c:conditions)
        if (!view.ReadField(kernel::PersistentIdentity{c.entity},c.field))
            return Bad(error,"该角色不能看到目标属性");
    return true;
}

bool NeedsParameter(const HostRuleSpec& rule) {
    return population::Parameterized(rule.population_changes) ||
        (rule.calculation && computation::UsesArgument(*rule.calculation->program)) ||
        rule.cost_expr=="$param" || rule.cost_expr=="-$param" ||
        std::any_of(rule.ops.begin(),rule.ops.end(),[](const auto& op) {
        return op.amount_expr=="$param" || op.amount_expr=="-$param";
    });
}

bool UsesTarget(const HostRuleSpec& rule) {
    return rule.require_target || std::any_of(rule.ops.begin(),rule.ops.end(),[](const auto& op) {
        return op.selector=="target" || op.selector=="target_or_actor" ||
               op.selector.starts_with("target_or_first_category:") ||
               op.op=="create_relation" || op.op=="transfer_to_target";
    });
}

bool IsImmediateAction(const HostRuleSpec& rule) {
    return rule.rule_id && rule.rule_id!=AuthorMutationRule && rule.mode=="immediate" && (rule.engine_kind=="declarative" || rule.engine_kind=="package");
}

bool IsPlayableAction(const HostRuleSpec& rule) {
    return IsImmediateAction(rule) || (rule.rule_id && rule.rule_id!=AuthorMutationRule &&
           rule.engine_kind=="declarative" && rule.Timed());
}

bool ExposesActor(const BlueprintDescriptor& bp, u64 actor) {
    return bp.gameplay && std::any_of(bp.gameplay->roles.begin(),bp.gameplay->roles.end(),
        [&](const auto& role){return role.actor==actor;});
}

bool Compile(const Value* data, BlueprintDescriptor& bp, const RuntimeWorld* migration, std::string& error) {
    if (!data || std::holds_alternative<std::monostate>(data->data)) {
        bp.gameplay.reset();
        return true;
    }
    Scope scope;
    if (migration) {
        scope.package_clock=migration->ObjectPackage();
        for (const auto& [id,field] : migration->field_defs)
            if (field.visibility=="public") scope.public_fields.emplace(id,field.kind);
        for (const auto& [id,label] : migration->entity_labels)
            if (!label.retired) scope.entities.insert(id.value);
    }
    for (const auto& field : bp.fields) {
        if (field.visibility=="public") scope.public_fields.insert_or_assign(field.field_id,field.kind);
        else scope.public_fields.erase(field.field_id);
    }
    for (const auto& entity : bp.entities) scope.entities.insert(entity.id.value);
    for (const auto& rule : bp.rules) {
        scope.rules.emplace(rule.rule_id,&rule);
        for (const auto& change:rule.population_changes)
            for (const auto& [_,slot]:change.roster) scope.entities.emplace(slot.id);
    }
    auto definition=std::make_shared<Definition>();
    if (!Parse(*data,scope,*definition,error)) return false;
    bp.gameplay=std::move(definition);
    return true;
}

namespace {

Value DrawingSchema(const Value& id,const Value& flag) {
    const auto text=[](i64 max) {
        return Value(Value::Object{{"type",Value("string")},{"minLength",DecI64(1)},{"maxLength",DecI64(max)}});
    };
    const auto numeric=[](i64 low,i64 high) {
        return Value(Value::Object{{"type",Value("number")},{"minimum",DecI64(low)},{"maximum",DecI64(high)}});
    };
    const auto ordinate=numeric(-1000000,1000000);
    const auto range=List(ordinate,2,2);
    const auto domain=List(numeric(-kExact,kExact),2,2);
    const auto dynamic=Record({{"field",id},{"domain",domain},{"range",range}},{"field","range"});
    const auto channel=Value(Value::Object{{"anyOf",Value(Value::Array{ordinate,dynamic})}});
    const auto color=Record({{"field",id},{"domain",domain},{"low",text(7)},{"high",text(7)}},{"field","low","high"});
    const auto paint=Value(Value::Object{{"anyOf",Value(Value::Array{text(7),color})}});
    const auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("string"),Value("boolean")})}});
    const auto condition=Record({{"field",id},{"equals",scalar}},{"field","equals"});
    const auto mark=Record({{"shape",Choice({"ellipse","rect","polygon","line","arc","text","link"})},
        {"category",text(128)},{"when",condition},{"dx",channel},{"dy",channel},{"width",channel},{"height",channel},
        {"angle",channel},{"sweep",channel},{"opacity",channel},{"fill",paint},{"stroke",paint},{"weight",channel},
        {"text",text(256)},{"reading",id},{"points",List(List(numeric(-4,4),2,2),2,128)},
        {"relation",text(96)},{"arrow",flag},{"scheduled",flag},{"bend",channel}},{"shape"});
    return Record({{"width",numeric(80,8192)},{"height",numeric(80,8192)},{"background",text(7)},
        {"x",channel},{"y",channel},{"marks",List(mark,1,32)}},{"width","height","marks"});
}

bool DrawingReferences(const Value& node,const auto& visible) {
    if (const auto* array=std::get_if<Value::Array>(&node.data)) {
        for (const auto& item:*array) if (!DrawingReferences(item,visible)) return false;
    } else if (const auto* fields=std::get_if<Value::Object>(&node.data)) {
        for (const auto& [name,value]:*fields) {
            if (name=="field" || name=="reading") {
                if (!visible(value)) return false;
            } else if (!DrawingReferences(value,visible)) return false;
        }
    }
    return true;
}

bool DrawingRules(const Value& drawing,const std::map<u64,std::string>& fields,const Value& panel) {
    std::set<u64> allow;
    for (const auto& field:Rows(panel,"fields")) {
        u64 id{};
        if (!Id(field,id)) return false;
        allow.insert(id);
    }
    const auto check_field=[&](const Value& item,bool number) {
        u64 id{};
        return Id(item,id) && fields.contains(id) && (allow.empty() || allow.contains(id)) &&
            (!number || fields.at(id)=="real" || fields.at(id)=="int");
    };
    const auto color=[](const Value& value) {
        const auto* text=std::get_if<std::string>(&value.data);
        return text && text->size()==7 && text->front()=='#' &&
            text->find_first_not_of("0123456789abcdefABCDEF",1)==text->npos;
    };
    const auto bindings=[&](const Value& item) {
        for (const auto& [key,node]:std::get<Value::Object>(item.data)) {
            if (key=="reading" && !check_field(node,false)) return false;
            if (key=="fill" || key=="stroke" || key=="background") {
                if (const auto* low=Member(node,"low")) {
                    const auto* high=Member(node,"high");
                    if (!high || !color(*low) || !color(*high)) return false;
                } else if (!color(node)) return false;
            }
            const auto* field=Member(node,"field");
            if (!field) continue;
            if (!check_field(*field,key!="when")) return false;
            const auto& domain=Rows(node,"domain");
            if (!domain.empty() && domain.front()==domain.back()) return false;
            if (key=="when") {
                u64 code{};
                const auto* expected=Member(node,"equals");
                if (!expected || !Id(*field,code)) return false;
                const auto& kind=fields.at(code);
                if (kind=="bool" ? !std::holds_alternative<bool>(expected->data) :
                    kind=="text" ? !std::holds_alternative<std::string>(expected->data) :
                    !std::holds_alternative<Decimal>(expected->data)) return false;
            }
        }
        return true;
    };
    if (!bindings(drawing)) return false;
    for (const auto& mark:Rows(drawing,"marks")) {
        if (!bindings(mark)) return false;
        const auto shape=Text(mark,"shape");
        if (shape=="polygon" && Rows(mark,"points").size()<3) return false;
        if (shape=="line" && Rows(mark,"points").size()<2) return false;
        if (shape!="link" && (Member(mark,"arrow") || Member(mark,"relation") || Member(mark,"scheduled") || Member(mark,"bend"))) return false;
        if (shape!="text" && (Member(mark,"reading") || Member(mark,"text"))) return false;
        if (shape!="arc" && Member(mark,"sweep")) return false;
        if (shape!="polygon" && shape!="line" && Member(mark,"points")) return false;
    }
    return true;
}

using LayerIds=std::set<std::string>;

LayerIds InteractionLayers(const Value& panel,const Value& application,const LayerIds& visible,
                           const LayerIds& spheres) {
    const auto type=Text(panel,"type");
    const auto fixed=Text(panel,"layer");
    LayerIds eligible;
    const auto include=[&](const std::string& id) {
        if (fixed.empty() || fixed==id) eligible.insert(id);
    };
    if (type=="layers") {
        for (const auto& id:visible) include(id);
    } else if (type=="space") {
        const auto* custom=Member(application,"projections");
        const auto add=[&](const Value& frame) {
            const auto projection=Text(frame,"projection");
            const auto* binding=custom?Member(*custom,projection):nullptr;
            if (binding ? Text(*binding,"domain")!="angular" || !Member(*binding,"inverse") :
                projection!="globe" && projection!="atlas") return;
            if (Member(frame,"layers")) {
                for (const auto& item:Rows(frame,"layers")) {
                    const auto& id=std::get<std::string>(item.data);
                    if (spheres.contains(id)) include(id);
                }
            } else {
                for (const auto& id:spheres) include(id);
            }
        };
        if (Member(panel,"projection")) add(panel);
        else {
            const auto name=Text(panel,"space");
            for (const auto& frame:Rows(application,"spaces"))
                if (name.empty() || Text(frame,"id")==name) add(frame);
        }
    }
    return eligible;
}

} // namespace

Value ViewSchema() {
    const auto text=[](i64 length) {
        return Value(Value::Object{{"type",Value("string")},{"minLength",DecI64(1)},{"maxLength",DecI64(length)}});
    };
    const auto count=[](i64 max) {
        return Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(max)}});
    };
    const auto id=Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
    const auto flag=Value(Value::Object{{"type",Value("boolean")}});
    const auto channels=Record({{"x",id},{"y",id},{"z",id},{"longitude",id},{"latitude",id},
        {"magnitude",id},{"color",id},{"layer",id}}, {});
    const auto interaction_scalar=Value(Value::Object{{"type",Value(Value::Array{Value("boolean"),Value("string"),Value("number")})}});
    const auto reading=Record({{"source",Choice({"actor","selection","actor_id","selection_id","time","u","v","constant"})},
        {"field",id},{"value",interaction_scalar},{"scale",Value(Value::Object{{"type",Value("number")}})},
        {"offset",Value(Value::Object{{"type",Value("number")}})}},{"source"});
    const auto interaction=Record({{"id",text(96)},{"title",text(128)},{"rule_id",id},
        {"target",Choice({"actor","selection"})},{"event",Choice({"button","key","select","probe","activate"})},{"key",text(64)},{"inputs",Value(Value::Object{{"type",Value("object")},
            {"additionalProperties",reading}})}},{"id","title","rule_id"});
    const auto panel=Record({{"type",text(80)},{"title",text(128)},{"span",count(4)},
        {"objects",List(id,1,512)},{"category",text(128)},{"fields",List(id,1,128)},
        {"relation",text(256)},{"layer",text(128)},{"order_by",id},{"descending",flag},{"max_rows",count(512)},
        {"group_by",id},{"aggregate",Choice({"count","sum","mean","min","max"})},{"channels",channels},
        {"projection",text(96)},{"space",text(96)},{"actions",List(id,1,512)},
        {"interactions",List(interaction,1,32)},{"graphics",DrawingSchema(id,flag)},{"options",Value(Value::Object{{"type",Value("object")}})}},{"type"});
    const auto tone=Record({{"hz",count(16000)},{"ms",count(3000)},{"gap",count(3000)}},{"hz","ms"});
    const auto cue=Record({{"id",text(96)},{"text",text(512)},
        {"on",Choice({"started","completed","cancelled","changed","enter","leave","connected","ended"})},
        {"rule_id",id},{"participant",Choice({"self","target","visible"})},
        {"field",id},{"entity",id},{"category",text(96)},{"relation",text(256)},
        {"op",Choice({"eq","ne","lt","lte","gt","gte"})},{"value",Value(Value::Object{})},
        {"notes",List(tone,1,12)},{"wave",Choice({"sine","triangle","square","sawtooth"})},
        {"strength",count(100)}},{"id","text","on"});
    return List(Record({{"id",text(96)},{"title",text(128)},{"columns",count(4)},{"roles",List(text(96),1,32)},
        {"feedback",List(cue,1,64)},{"panels",List(panel,1,24)}},{"id","title","panels"}),0,32);
}

bool ReadViews(const Value* views,BlueprintDescriptor& bp,const RuntimeWorld* current,std::string& error) {
    bp.views.clear();
    std::map<u64,std::string> fields;
    std::set<u64> objects,rules;
    std::set<std::string> layers,spheres;
    if (current) {
        for (const auto& [id,field]:current->field_defs) if (field.visibility!="author_only") fields.emplace(id,field.kind);
        for (const auto& [id,label]:current->entity_labels) if (!label.retired) objects.insert(id.value);
    }
    for (const auto& field:bp.fields)
        if (field.visibility!="author_only") fields.insert_or_assign(field.field_id,field.kind);
    for (const auto& entity:bp.entities) objects.insert(entity.id.value);
    for (const auto& rule:bp.rules) for (const auto& change:rule.population_changes)
        for (const auto& [_,slot]:change.roster) objects.insert(slot.id);
    for (const auto& rule:bp.rules) {
        if (IsPlayableAction(rule)) rules.insert(rule.rule_id);
        if (rule.IsAdvance() && rule.calculation)
            for (const auto& item:Rows(rule.calculation->graph,"layers")) {
                layers.insert(Text(item,"id"));
                if (Text(item,"projection")=="sphere") spheres.insert(Text(item,"id"));
            }
    }
    if (bp.gameplay) for (const auto& role:bp.gameplay->roles)
        if (role.vision && role.vision->layers) for (const auto& id:*role.vision->layers)
            if (!layers.contains(id)) return Bad(error,"角色「"+role.title+"」看不到未定义的连续场 "+id);
    const auto entry=Text(bp.application,"entry");
    if (!views) return entry.empty() || Bad(error,"应用入口没有匹配的作品视图");
    const auto& spaces=Rows(bp.application,"spaces");
    const auto* projections=Member(bp.application,"projections");
    static const auto schema=[] {
        JsonSchema value;
        std::string message;
        if (!JsonSchema::Create(ViewSchema(),value,&message)) throw std::logic_error(message);
        return value;
    }();
    SchemaViolation problem;
    if (!schema.Validate(*views,&problem)) return Bad(error,"表现视图 "+problem.instance_path+" 无效 "+problem.keyword);
    std::set<std::string> ids;
    for (const auto& board:std::get<Value::Array>(views->data)) {
        const auto id=Text(board,"id"),title=Text(board,"title");
        if (!ids.insert(id).second || id.find_first_not_of(" \r\n\t")==std::string::npos ||
            title.find_first_not_of(" \r\n\t")==std::string::npos) return Bad(error,"视图需要独立标识与名称");
        std::set<std::string> roles;
        for (const auto& raw:Rows(board,"roles")) {
            const auto& role=std::get<std::string>(raw.data);
            if (!bp.gameplay || !bp.gameplay->Find(role) || !roles.insert(role).second)
                return Bad(error,"视图「"+title+"」需要不重复的参与角色");
        }
        std::set<std::string> cues;
        for (const auto& cue:Rows(board,"feedback")) {
            const auto on=Text(cue,"on"),key=Text(cue,"id");
            const auto field=on=="enter" || on=="leave" || on=="changed";
            const auto link=on=="connected" || on=="ended";
            const auto action=!link && !field;
            if (key.find_first_not_of(" \t\r\n")==std::string::npos ||
                Text(cue,"text").find_first_not_of(" \t\r\n")==std::string::npos || !cues.insert(key).second)
                return Bad(error,"视图「"+title+"」的反馈需要独立标识和可读的文字");
            if (bool(Member(cue,"rule_id"))!=action || bool(Member(cue,"field"))!=field ||
                (Member(cue,"participant") && !action) || (Member(cue,"relation") && !link) ||
                ((Member(cue,"entity") || Member(cue,"category")) && !field) ||
                (bool(Member(cue,"op"))!=(field && on!="changed")) ||
                (bool(Member(cue,"value"))!=(field && on!="changed")))
                return Bad(error,"视图「"+title+"」的反馈来源或条件与事件不一致");
            u64 number{};
            if (action && (!ReadU64Json(cue,"rule_id",number) || !rules.contains(number)))
                return Bad(error,"请选择反馈对应的可用行动");
            if (field) {
                if (Member(cue,"entity") && (!ReadU64Json(cue,"entity",number) || !objects.contains(number)))
                    return Bad(error,"反馈引用了不存在的对象");
                if (!ReadU64Json(cue,"field",number) || !fields.contains(number))
                    return Bad(error,"反馈只能引用可见属性");
                if (on!="changed") {
                    PropertyValue value;
                    if (!sub_detail::JsonToProp(fields.at(number),*Member(cue,"value"),value) ||
                        !package::Objective::Compare(value,cue,Text(cue,"op")))
                        return Bad(error,"反馈目标值与属性的类型不符");
                }
            }
            u64 length{};
            for (const auto& note:Rows(cue,"notes")) {
                u64 hz{},ms{},gap{};
                if (!ReadU64Json(note,"hz",hz) || hz<20 || !ReadU64Json(note,"ms",ms)) return Bad(error,"音符需要 20 至 16000 赫兹的频率");
                (void)ReadU64Json(note,"gap",gap);
                length+=ms+gap;
            }
            if (length>8000) return Bad(error,"一组提示音最多持续 8 秒");
        }
        std::set<std::string> interaction_ids;
        u64 columns=1;
        (void)ReadU64Json(board,"columns",columns);
        for (const auto& panel:Rows(board,"panels")) {
            const auto type=Text(panel,"type");
            const auto fail=[&](std::string why){return Bad(error,"视图「"+title+"」 "+why);};
            if (const auto* binding=Member(panel,"space")) {
                const auto* space_id=std::get_if<std::string>(&binding->data);
                if (!space_id || type!="space" || Member(panel,"projection") || Member(panel,"channels") ||
                    std::none_of(spaces.begin(),spaces.end(),[&](const Value& space){return Text(space,"id")==*space_id;}))
                    return fail("请绑定已定义的空间，或单独指定投影与坐标通道");
            }
            const auto projection=Text(panel,"projection");
            const auto* custom=projections?Member(*projections,projection):nullptr;
            const bool angular=custom?Text(*custom,"domain")=="angular":projection=="atlas" || projection=="globe";
            if (!projection.empty() && !custom && !angular && projection!="plane" && projection!="volume")
                return fail("缺少投影定义 "+projection);
            if (type.empty() || type.front()<'a' || type.front()>'z' ||
                type.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-")!=std::string::npos)
                return fail("表现组件标识无效");
            u64 span{};
            if (ReadU64Json(panel,"span",span) && span>columns) return fail("组件跨度超过列数");
            const auto known=[&](const char* key,const auto& names) {
                std::set<u64> seen;
                for (const auto& raw:Rows(panel,key)) {
                    u64 value{};
                    if (!Id(raw,value) || !names.contains(value) || !seen.insert(value).second) return false;
                }
                return true;
            };
            if (!known("fields",fields) || !known("objects",objects) || !known("actions",rules))
                return fail("组件引用的对象、可见属性或行动不存在或重复");
            const auto allowed_layers=InteractionLayers(panel,bp.application,layers,spheres);
            std::set<std::pair<std::string,std::string>> triggers;
            for (const auto& prompt:Rows(panel,"interactions")) {
                const auto event=Text(prompt,"event"),key=Text(prompt,"key");
                if ((event=="key")!=!key.empty() || (!event.empty() && event!="button" &&
                    !triggers.emplace(event,key).second)) return fail("交互的事件或按键绑定冲突");
                if ((event=="probe" || event=="activate") && type!="space" && type!="layers")
                    return fail("坐标触发需要空间或连续场面板");
                const auto name=Text(prompt,"id");
                u64 number{};
                if (name.find_first_not_of(" \t\r\n")==std::string::npos ||
                    !interaction_ids.insert(name).second || !ReadU64Json(prompt,"rule_id",number) || !rules.contains(number))
                    return fail("交互需要视图内唯一的标识和已声明的行动");
                const auto spec=std::find_if(bp.rules.begin(),bp.rules.end(),[&](const auto& r){return r.rule_id==number;});
                if (spec==bp.rules.end()) return fail("没有找到交互引用的行动");
                const auto& declared=Rows(panel,"actions");
                if (!declared.empty() && std::none_of(declared.begin(),declared.end(),[&](const auto& item) {
                    u64 n{};
                    return Id(item,n) && n==number;
                })) return fail("交互引用的行动不在组件的行动范围内");
                const auto* inputs=Member(prompt,"inputs");
                if (!inputs) continue;
                for (const auto& [port,origin]:std::get<Value::Object>(inputs->data)) {
                    const auto& arguments=spec->arguments.ports;
                    const auto found=std::find_if(arguments.begin(),arguments.end(),[&](const auto& p){return p.id==port;});
                    const bool single=arguments.empty() && port=="parameter" && bp.gameplay &&
                        bp.gameplay->actions.contains(spec->rule_id) && bp.gameplay->actions.at(spec->rule_id).parameter.has_value();
                    if (!single && found==arguments.end()) return fail("行动「"+spec->title+"」没有参数 "+port);
                    const auto from=Text(origin,"source");
                    const bool property=from=="selection" || from=="actor";
                    const bool coordinate=from=="u" || from=="v";
                    const bool numeric=single || found->Numeric();
                    const bool transform=Member(origin,"scale") || Member(origin,"offset");
                    if (property!=(Member(origin,"field")!=nullptr) ||
                        (from=="constant")!=(Member(origin,"value")!=nullptr) || (coordinate && allowed_layers.empty()) ||
                        (!numeric && (transform || (!property && from!="constant"))))
                        return fail("交互参数 "+port+" 的来源、图层或数值映射与行动不符");
                    if (property) {
                        u64 source_id{};
                        if (!ReadU64Json(origin,"field",source_id) || !fields.contains(source_id))
                            return fail("交互引用了不可见的属性");
                        const auto& type_name=fields.at(source_id);
                        if (numeric?(type_name!="int" && type_name!="real"):found->kind!=type_name)
                            return fail("交互参数 "+port+" 与来源属性的类型不符");
                    }
                    if (from=="constant" && !transform && !single) {
                        PropertyValue value;
                        if (!found->Convert(*Member(origin,"value"),value)) return fail("交互参数 "+port+" 的默认值超出范围");
                    }
                }
            }
            if (const auto* drawing=Member(panel,"graphics")) {
                if (type!="marks" || !DrawingRules(*drawing,fields,panel))
                    return fail("自绘面板需要可见的属性、有效的数值映射、图形及十六进制颜色");
            } else if (type=="marks") return fail("自绘面板缺少图形定义");
            if (Member(panel,"layer") && !layers.contains(Text(panel,"layer"))) return fail("指定的连续场不存在");
            if (type=="space" && Member(panel,"layer") && allowed_layers.empty())
                return fail("底图必须属于所选空间的可用球面连续场");
            for (const auto* name:{"group_by","order_by"}) if (const auto* ref=Member(panel,name)) {
                u64 field{};
                if (!Id(*ref,field) || !fields.contains(field)) return fail("排序和分组需要可见属性");
            }
            if (const auto* mapping=Member(panel,"channels")) {
                for (const auto& [channel,ref]:std::get<Value::Object>(mapping->data)) {
                    u64 field{};
                    if (!Id(ref,field) || !fields.contains(field) || (channel!="layer" && channel!="color" &&
                        fields.at(field)!="int" && fields.at(field)!="real")) return fail("坐标与大小需要数值属性");
                }
                const auto axis=Text(panel,"projection");
                const bool sphere=angular;
                if (type=="space" && (sphere ? !Member(*mapping,"longitude") || !Member(*mapping,"latitude") :
                    !Member(*mapping,"x") || !Member(*mapping,"y") || (axis=="volume" && !Member(*mapping,"z"))))
                    return fail("请设置该投影需要的所有坐标");
            }
        }
        bp.views.push_back(board);
    }
    return entry.empty() || ids.contains(entry) || Bad(error,"应用入口没有匹配的作品视图 "+entry);
}

namespace {
bool BoardAllows(const Value& board,const Role* role) {
    const auto& roles=Rows(board,"roles");
    return roles.empty() || (role && std::find(roles.begin(),roles.end(),Value(role->id))!=roles.end());
}

bool CueVisible(const Value& cue,const RuntimeWorld& world,const Role* role,const Perception& sight) {
    u64 entity{},key{};
    if (ReadU64Json(cue,"entity",entity) && !sight.Entity(entity)) return false;
    if (ReadU64Json(cue,"field",key)) {
        if (!std::in_range<u32>(key)) return false;
        const auto field=world.field_defs.find(static_cast<u32>(key));
        if (field==world.field_defs.end()) return false;
        if (field->second.visibility=="affiliated") return role && (!entity || role->actor==entity);
        return field->second.visibility=="public" && sight.Field(field->first);
    }
    return true;
}

u64 MatchingEvents(const RuntimeWorld& world,const Value& cue,const Role* role,const HostEventAuditRecord& event,
                   const WorldSnapshot& before,const WorldSnapshot& after,
                   const Perception& prior,const Perception& sight,std::string_view phase) {
    const auto on=Text(cue,"on");
    u64 rule{},field{},object{};
    if (ReadU64Json(cue,"rule_id",rule)) {
        if (event.rule_id!=rule || phase!=on || !event.action_id || !sight.Entity(event.actor_id) ||
            (event.target_id && !sight.Entity(event.target_id))) return 0;
        const auto involvement=Text(cue,"participant");
        if (involvement=="visible") return !role ||
            std::find(role->rules.begin(),role->rules.end(),rule)!=role->rules.end() ||
            role->actor==event.actor_id || role->actor==event.target_id;
        return role && role->actor==(involvement=="target"?event.target_id:event.actor_id);
    }
    u64 count{};
    if (ReadU64Json(cue,"field",field)) {
        const auto category=Text(cue,"category"),comparison=Text(cue,"op");
        const auto definition=world.field_defs.find(static_cast<u32>(field));
        if (definition==world.field_defs.end()) return 0;
        (void)ReadU64Json(cue,"entity",object);
        for (const auto& update:event.field_changes) {
            const auto subject=update.entity_id;
            if (update.field_id!=field || (object && subject!=object) || !sight.Entity(subject) || !prior.Entity(subject)) continue;
            if (definition->second.visibility=="affiliated" && (!role || role->actor!=subject)) continue;
            const auto id=PersistentIdentity{subject};
            const auto label=world.entity_labels.find(id);
            if (!category.empty() && (label==world.entity_labels.end() || label->second.category!=category)) continue;
            const auto old_value=before.ReadField(id,update.field_id),new_value=after.ReadField(id,update.field_id);
            if (!new_value || !old_value || *new_value==*old_value) continue;
            if (on=="changed") {++count;continue;}
            const auto was=package::Objective::Compare(*old_value,cue,comparison);
            const auto now=package::Objective::Compare(*new_value,cue,comparison);
            if (was && now && was->satisfied!=now->satisfied && (on=="enter")==now->satisfied) ++count;
        }
    } else {
        const auto label=Text(cue,"relation");
        for (const auto& edge:event.relation_changes) {
            if (!label.empty() && label!=edge.note) continue;
            if (on=="connected" && (edge.kind=="ACTIVATE" || edge.kind=="CREATE") &&
                sight.Link(edge.from_entity,edge.to_entity,edge.note)) ++count;
            if (on=="ended" && (edge.kind=="EXPIRE" || edge.kind=="CLOSE") &&
                prior.Link(edge.from_entity,edge.to_entity,edge.note) &&
                sight.Entity(edge.from_entity) && sight.Entity(edge.to_entity)) ++count;
        }
    }
    return count;
}
} // namespace

void CaptureFeedback(RuntimeWorld& world,const WorldSnapshot& before,const WorldSnapshot& after,
                     const HostEventAuditRecord& event) {
    if (!world.ActiveRuntime() || event.rule_id==AuthorMutationRule || std::none_of(world.views.begin(),world.views.end(),
        [](const auto& board){return Member(board,"feedback")!=nullptr;})) return;
    std::string_view phase;
    if (event.action_id && event.rule_id && !world.Advances(event.rule_id)) {
        const auto action=world.ActiveRuntime()->GetAction(event.action_id);
        if (action) {
            if (action->state==ActionState::RUNNING) phase="started";
            if (action->state==ActionState::COMPLETED) phase="completed";
            if (action->state==ActionState::CANCELLED) phase="cancelled";
        }
    }
    const auto deliver=[&](const Role* role) {
        const Perception prior(world,before,role),sight(world,after,role);
        if (role && !sight.Entity(role->actor)) return;
        for (const auto& board:world.views) {
            if (!BoardAllows(board,role)) continue;
            for (const auto& cue:Rows(board,"feedback")) {
                if (!CueVisible(cue,world,role,sight) || !CueVisible(cue,world,role,prior)) continue;
                const auto hits=MatchingEvents(world,cue,role,event,before,after,prior,sight,phase);
                if (!hits) continue;
                Value::Object row{{"board",Value(Text(board,"id"))},{"id",Value(Text(cue,"id"))},
                    {"revision",Value(std::to_string(event.revision))},{"world_time",DecI64(event.world_time)},
                    {"count",sub_detail::DecU64(hits)}};
                if (Member(cue,"rule_id")) row.emplace_back("action_id",Value(std::to_string(event.action_id)));
                auto& received=world.presentation_events[role?role->id:""];
                if (received.size()>=64) received.erase(received.begin());
                received.emplace_back(std::move(row));
            }
        }
    };
    if (world.gameplay && !world.gameplay->roles.empty()) {
        for (const auto& role:world.gameplay->roles) deliver(&role);
    } else deliver(nullptr);
}

Value FeedbackFor(const RuntimeWorld& world,const Role* observer,const Perception& sight) {
    Value::Array result;
    const auto events=world.presentation_events.find(observer?observer->id:"");
    if (events==world.presentation_events.end()) return Value(std::move(result));
    std::map<std::pair<std::string,std::string>,const Value*> available;
    for (const auto& board:world.views) if (BoardAllows(board,observer)) {
        const auto id=Text(board,"id");
        for (const auto& cue:Rows(board,"feedback")) if (CueVisible(cue,world,observer,sight))
            available.emplace(std::make_pair(id,Text(cue,"id")),&cue);
    }
    for (const auto& row:events->second) {
        const auto it=available.find({Text(row,"board"),Text(row,"id")});
        if (it==available.end()) continue;
        Value::Object content;
        for (const auto* field:{"board","id","revision","world_time","count","action_id"})
            if (const auto* value=Member(row,field)) content.emplace_back(field,*value);
        for (const auto* field:{"on","text","notes","wave","strength"})
            if (const auto* value=Member(*it->second,field)) content.emplace_back(field,*value);
        result.emplace_back(std::move(content));
    }
    return Value(std::move(result));
}

Value ViewsFor(const RuntimeWorld& world,const Role* role,const Perception& sight) {
    Value::Array views;
    const auto application=ApplicationFor(world,role,sight);
    const auto& spaces=Rows(application,"spaces");
    LayerIds visible,spheres;
    if (const auto program=world.LayerProgram()) {
        const auto access=sight.Layers(world);
        const auto layers=computation::Layers(*program,&access);
        for (const auto& layer:std::get<Value::Array>(layers.data)) {
            const auto id=Text(layer,"id");
            visible.insert(id);
            if (Text(layer,"projection")=="sphere") spheres.insert(id);
        }
    }
    const auto field=[&](const Value& ref) {
        u64 id{};
        if (!Id(ref,id) || !std::in_range<u32>(id)) return false;
        const auto it=world.field_defs.find(static_cast<u32>(id));
        return it!=world.field_defs.end() && (it->second.visibility=="public" ? sight.Field(it->first) :
            it->second.visibility=="affiliated" && role);
    };
    for (const auto& board:world.views) {
        if (!BoardAllows(board,role)) continue;
        Value::Array panels;
        for (const auto& source:Rows(board,"panels")) {
            const auto space=Text(source,"space");
            if (!space.empty() && std::none_of(spaces.begin(),spaces.end(),[&](const auto& item){
                return Text(item,"id")==space;
            })) continue;
            if (Member(source,"layer") && !visible.contains(Text(source,"layer"))) continue;
            const auto points=InteractionLayers(source,application,visible,spheres);
            auto panel=source;
            bool available=true,uses_point=false;
            for (auto& [key,value]:std::get<Value::Object>(panel.data)) {
                if (key=="fields" || key=="objects" || key=="actions") {
                    auto& rows=std::get<Value::Array>(value.data);
                    std::erase_if(rows,[&](const Value& ref){
                        if (key=="fields") return !field(ref);
                        u64 id{};
                        if (!Id(ref,id)) return true;
                        if (key=="objects") return !sight.Entity(id);
                        return !role || std::find(role->rules.begin(),role->rules.end(),id)==role->rules.end();
                    });
                    if (rows.empty()) available=false;
                } else if (key=="interactions") {
                    auto& buttons=std::get<Value::Array>(value.data);
                    std::erase_if(buttons,[&](const auto& button){
                        u64 number{};
                        if (!role || !ReadU64Json(button,"rule_id",number) ||
                            std::find(role->rules.begin(),role->rules.end(),number)==role->rules.end()) return true;
                        bool reads_point=false;
                        if (const auto* inputs=Member(button,"inputs")) for (const auto& [_,origin]:std::get<Value::Object>(inputs->data)) {
                            if (const auto* ref=Member(origin,"field");ref && !field(*ref)) return true;
                            const auto from=Text(origin,"source");
                            if (from=="u" || from=="v") reads_point=true;
                        }
                        if (reads_point && points.empty()) return true;
                        uses_point|=reads_point;
                        return false;
                    });
                } else if (key=="graphics") {
                    for (auto& [channel,mapping]:std::get<Value::Object>(value.data)) {
                        if (channel=="marks") {
                            auto& marks=std::get<Value::Array>(mapping.data);
                            std::erase_if(marks,[&](const auto& mark){return !DrawingReferences(mark,field);});
                            if (marks.empty()) available=false;
                        } else if (!DrawingReferences(mapping,field)) available=false;
                    }
                } else if ((key=="group_by" || key=="order_by") && !field(value)) available=false;
                else if (key=="channels") {
                    for (const auto& [_,ref]:std::get<Value::Object>(value.data)) if (!field(ref)) available=false;
                }
            }
            if (!available) continue;
            if (uses_point) {
                Value::Array ids;
                for (const auto& id:points) ids.emplace_back(id);
                std::get<Value::Object>(panel.data).emplace_back("point_layers",Value(std::move(ids)));
            }
            panels.push_back(std::move(panel));
        }
        if (panels.empty()) continue;
        Value::Object record{{"id",Value(Text(board,"id"))},{"title",Value(Text(board,"title"))},
            {"panels",Value(std::move(panels))}};
        if (const auto* count=Member(board,"columns")) record.emplace_back("columns",*count);
        if (Member(board,"feedback")) record.emplace_back("has_feedback",Value(true));
        views.emplace_back(std::move(record));
    }
    return Value(std::move(views));
}

void Save(const RuntimeWorld& world, Value::Object& destination) {
    if (world.gameplay) destination.emplace_back("gameplay",world.gameplay->source);
    if (!world.views.empty()) destination.emplace_back("views",Value(world.views));
    if (std::holds_alternative<Value::Object>(world.application.data)) destination.emplace_back("application",world.application);
    if (world.gameplay && !world.last_turn.empty()) {
        Value::Array turns;
        for (const auto& [actor,id]:world.last_turn) {
            const auto* role=world.gameplay->Find(id);
            if (role && role->actor==actor && world.gameplay->controls.contains(actor) &&
                world.gameplay->controls.at(actor).mode=="turns") turns.emplace_back(id);
        }
        if (!turns.empty()) destination.emplace_back("turns",Value(std::move(turns)));
    }
    if (world.gameplay && !world.role_activity.empty())
        destination.emplace_back("role_activity",Value(Value::Object(world.role_activity.begin(),world.role_activity.end())));
    if (!world.presentation_events.empty()) {
        Value::Array streams;
        for (const auto& [role,events]:world.presentation_events)
            if (!events.empty()) streams.emplace_back(Value::Object{{"role",Value(role)},{"events",Value(events)}});
        destination.emplace_back("presentation_events",Value(std::move(streams)));
    }
    if (world.play_seats.empty()) return;
    Value::Array seats;
    for (const auto& [key,id] : world.play_seats)
        seats.emplace_back(Value::Object{{"subject",Value(key.first)},{"companion",Value(key.second)},{"role_id",Value(id)}});
    destination.emplace_back("play_seats",Value(std::move(seats)));
}

bool Restore(RuntimeWorld& world, const Value& entry, std::string& error) {
    if (world.runtime && world.rule_bridge && !world.rule_bridge->AcceptState(*world.runtime,error)) return false;
    if (std::any_of(world.rules.begin(),world.rules.end(),[](const auto& r){return bool(r.calculation) || !r.links.empty() || !r.population_changes.empty();})) {
        std::set<u64> active;
        for (const auto& [id,label] : world.entity_labels) if (!label.retired) active.insert(id.value);
        for (const auto& rule : world.rules)
            if (!rule.CheckComputation(world.field_defs,active,error)) return false;
    }
    if (world.runtime) population::Synchronize(world,world.runtime->Snapshot());
    BlueprintDescriptor bp;
    bp.rules=world.rules;
    if (!Compile(Member(entry,"gameplay"),bp,&world,error)) return false;
    if (!BindApplication(Member(entry,"application"),bp,&world,error) ||
        !ReadViews(Member(entry,"views"),bp,&world,error)) return false;
    world.application=std::move(bp.application);
    world.views=std::move(bp.views);
    world.gameplay=std::move(bp.gameplay);
    world.presentation_events.clear();
    for (const auto& stream:Rows(entry,"presentation_events")) {
        const auto id=Text(stream,"role");
        if (world.gameplay && !world.gameplay->roles.empty()) {
            if (!world.gameplay->Find(id)) continue;
        } else if (!id.empty()) continue;
        const auto& rows=Rows(stream,"events");
        if (rows.size()>64) return Bad(error,"视图消息数量超过上限");
        auto& events=world.presentation_events[id];
        for (const auto& row:rows) {
            u64 revision{},count{};
            i64 time{};
            if (!ReadU64Json(row,"revision",revision) || !ReadU64Json(row,"count",count) || !count ||
                !ReadI64Json(row,"world_time",time) || Text(row,"board").empty() || Text(row,"id").empty())
                return Bad(error,"视图消息缺少时刻、修订或事件标识");
            if (world.ActiveRuntime() && world.ActiveRuntime()->GetRevision()>=revision) events.push_back(row);
        }
    }
    world.role_activity.clear();
    if (const auto* records=Member(entry,"role_activity")) {
        const auto* items=std::get_if<Value::Object>(&records->data);
        if (!items) return Bad(error,"角色行动记录格式有误");
        for (const auto& [id,item]:*items) {
            const auto* role=world.gameplay?world.gameplay->Find(id):nullptr;
            if (role && role->autonomy && std::holds_alternative<Value::Object>(item.data))
                world.role_activity.emplace(id,item);
        }
    }
    world.last_turn.clear();
    world.votes.clear();
    for (const auto& item:Rows(entry,"turns")) {
        const auto* id=std::get_if<std::string>(&item.data);
        const auto* role=id && world.gameplay ? world.gameplay->Find(*id) : nullptr;
        if (!role || !world.gameplay->controls.contains(role->actor) ||
            world.gameplay->controls.at(role->actor).mode!="turns" || !world.last_turn.emplace(role->actor,*id).second)
            return Bad(error,"存档中的行动交接顺序与玩法不一致");
    }
    std::set<std::string> occupied;
    if (const auto* rows=Member(entry,"play_seats"); rows && !std::holds_alternative<Value::Array>(rows->data))
        return Bad(error,"存档中的游玩席位无效");
    for (const auto& item : Rows(entry,"play_seats")) {
        const auto subject=Text(item,"subject"), id=Text(item,"role_id");
        bool companion{};
        const auto* role=world.gameplay ? world.gameplay->Find(id) : nullptr;
        if (!subject.starts_with("player:") || !common_detail::ReadBool(item,"companion",companion) ||
            (!role || role->autonomy || !(companion ? role->agent_allowed : role->player_allowed)) ||
            (role && !role->shared && !occupied.insert(id).second) ||
            !world.play_seats.emplace(std::make_pair(subject,companion),id).second)
            return Bad(error,"存档中的角色与玩法不一致");
    }
    for (const auto& [key,id] : world.play_seats) {
        (void)id;
        if (key.second && !world.play_seats.contains({key.first,false})) return Bad(error,"队友没有对应的玩家");
    }
    return true;
}

} // namespace worldloom::apps::blueprint_play
