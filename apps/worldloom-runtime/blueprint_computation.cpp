#include "model_contract.hpp"
#include "world_session.hpp"
#include "typed_expression.hpp"

#include <tuple>

namespace worldloom::apps {

bool HostRuleSpec::BindComputation(const core::Value& graph, std::string& error) {
    if (const auto* binding=package::native::Scope::Current()) native_extensions=*binding;
    const bool step=IsAdvance();
    if ((!rule_id || rule_id==AuthorMutationRule || (step && (advance_time_delta<1 || mode!="immediate"))) || engine_kind!="declarative" ||
        (mode!="immediate" && !Timed()) || advance_time_delta<0) {
        error="请为自动推进或行动绑定计算模型";
        return false;
    }
    if (std::holds_alternative<std::monostate>(graph.data)) {
        if (ops.empty() && links.empty() && population_changes.empty() && !arguments.Writes() && !arguments.communication && !advance_time_delta && !Timed() && !interval_ms && !timeline) {
            error="请保留至少一个模型绑定或自动法则";
            return false;
        }
        calculation.reset();
        return true;
    }
    auto program=computation::Build(graph,error,!step);
    if (!program) return false;
    const auto& rows=std::get<core::Value::Array>(core::Member(graph,"bindings")->data);
    for (const auto& row : rows) {
        core::u64 entity{},field{};
        std::string target;
        if (sub_detail::ReadU64Json(row,"entity",entity)) target="entity:"+std::to_string(entity);
        else if (!core::common_detail::ReadString(row,"entity",target) || (target!="actor" && target!="target")) {
            error="模型输出对象无效";
            return false;
        }
        if (!sub_detail::ReadU64Json(row,"field",field)) {
            error="模型输出属性无效";
            return false;
        }
        if (const auto* candidate=core::Member(row,"candidate");candidate && *candidate==core::Value(true)) continue;
        std::set<core::u64> outputs{field};
        if (const auto* learning=core::Member(row,"adaptation")) {
            for (const auto* key:{"revision","consumed"}) {
                core::u64 id{};
                if (sub_detail::ReadU64Json(*learning,key,id)) outputs.insert(id);
            }
            const auto& terms=std::get<core::Value::Array>(core::Member(*learning,"terms")->data);
            for (const auto& term:terms) {
                core::u64 id{};
                if (sub_detail::ReadU64Json(term,"field",id)) outputs.insert(id);
            }
        }
        for (const auto& port:arguments.ports) if (port.subject==target && outputs.contains(port.field)) {
            error="计算与行动输入同时写入 "+target+" 的属性 "+std::to_string(port.field);
            return false;
        }
        for (const auto& op:ops) {
            if (!outputs.contains(op.field_id) || op.selector!=target) continue;
            error="模型与法则同时写入 "+target+" 的属性 "+std::to_string(field);
            return false;
        }
    }
    if (computation::UsesTarget(*program)) require_target=true;
    core::Value::Array pins;
    for (const auto& id : computation::ModelIds(*program)) pins.emplace_back(id);
    calculation=std::make_shared<const BoundComputation>(
        BoundComputation{graph,core::Value(std::move(pins)),std::move(program)});
    return true;
}

bool HostRuleSpec::CheckComputation(const std::map<core::u32,HostFieldSchemaSpec>& properties,
                                     const std::set<core::u64>& entities, std::string& error) const {
    std::map<core::u32,std::string> fields;
    for (const auto& [id,item]:properties) fields.emplace(id,item.kind);
    const auto exists=[&](const RelationChange::Subject& subject) {
        return subject.role!=RelationChange::Role::Fixed || entities.contains(subject.object.value);
    };
    for (const auto& link:links) {
        if (!exists(link.from) || !exists(link.to)) {
            error="关系变化引用了不存在的对象";
            return false;
        }
        if (link.guard && (!exists(link.guard->subject) || !fields.contains(link.guard->field) ||
            fields.at(link.guard->field)!="bool")) {
            error="关系变化需要有效对象的布尔属性作为条件";
            return false;
        }
    }
    for (const auto& link:links) if (!link.schedule.Valid(timeline.get(),error)) return false;
    for (const auto& op:ops) if (!op.schedule.Valid(timeline.get(),error)) return false;
    for (const auto& change:population_changes) if (!change.schedule.Valid(timeline.get(),error)) return false;
    if (calculation && !computation::CheckTimeline(*calculation->program,timeline.get(),error)) return false;
    for (const auto& change:population_changes)
        if (change.calculation && !computation::CheckTimeline(*change.calculation,timeline.get(),error)) return false;
    std::set<std::string> named;
    bool positional=population::Parameterized(population_changes) ||
        std::any_of(ops.begin(),ops.end(),[](const auto& op){return op.amount_expr=="$param" || op.amount_expr=="-$param";});
    const auto collect=[&](const auto& program) {
        const auto& used=computation::NamedArguments(program);
        named.insert(used.begin(),used.end());
        positional=positional || computation::UsesArgument(program);
    };
    if (calculation) collect(*calculation->program);
    for (const auto& change:population_changes) if (change.calculation) collect(*change.calculation);
    if (!arguments.Empty() && (positional || cost_expr=="$param" || cost_expr=="-$param")) {
        error="同一行动的输入请统一使用具名参数";
        return false;
    }
    for (const auto& port:arguments.ports) {
        const auto used=named.erase(port.id);
        if (!port.field) {
            if (!used && (!arguments.communication || !arguments.communication->Uses(port.id))) {error="行动参数 "+port.id+" 尚未连接计算、消息或属性";return false;}
            continue;
        }
        if ((port.entity && !entities.contains(port.entity)) || !fields.contains(port.field) ||
            fields.at(port.field)!=port.kind) {error="参数 "+port.id+" 的接收属性类型或对象不匹配";return false;}
        const auto& receiving=properties.at(port.field);
        if ((!port.unit.empty() && receiving.unit!=port.unit) ||
            (!port.semantic.empty() && receiving.semantic!=port.semantic)) {
            error="行动参数 "+port.id+" 与接收属性的单位或语义不一致";return false;
        }
        if (std::any_of(ops.begin(),ops.end(),[&](const auto& item){
            return item.selector==port.subject && item.field_id==port.field;
        })) {error="行动输入与法则重复写入同一属性";return false;}
    }
    if (!named.empty()) {error="计算引用未定义的行动参数 "+*named.begin();return false;}
    if (!population::References(population_changes,fields,entities,error) ||
        (calculation && !computation::CheckReferences(*calculation->program,fields,entities,error))) return false;
    if (!calculation && std::none_of(population_changes.begin(),population_changes.end(),
        [](const auto& item){return bool(item.calculation);})) return true;
    std::map<core::u32,computation::PortContract> schema;
    for (const auto& [id,item]:properties) {
        auto& spec=schema[id];
        spec.kind=item.kind;
        spec.unit=item.unit;
        spec.semantic=item.semantic;
        spec.low=item.min_val;
        spec.high=item.max_val;
    }
    std::map<std::string,computation::PortContract> ports;
    for (const auto& entry:arguments.ports) {
        auto& spec=ports[entry.id];
        spec.kind=entry.kind;
        spec.low=entry.low;
        spec.high=entry.high;
        spec.unit=entry.unit;
        spec.semantic=entry.semantic;
    }
    for (const auto& item:population_changes)
        if (item.calculation && !computation::ConnectPorts(*item.calculation,schema,ports,error)) return false;
    return !calculation || computation::ConnectPorts(*calculation->program,schema,ports,error);
}

bool HostRuleSpec::BindRelations(const core::Value& rows,std::string& error) {
    using namespace core;
    using Role=RelationChange::Role;
    const auto* items=std::get_if<Value::Array>(&rows.data);
    const auto invalid=[&](std::string message){error=std::move(message);return false;};
    if ((mode!="immediate" && !Timed()) || engine_kind!="declarative" || rule_id==0 || rule_id==AuthorMutationRule ||
        !items || items->empty() || items->size()>512) return invalid("关系变化需要声明法则和有效的操作列表");
    bool targeted=false;
    const auto read=[&](const Value& row,const char* key,RelationChange::Subject& subject) {
        std::string role;
        if (common_detail::ReadString(row,key,role) && (role=="actor" || role=="target")) {
            if (IsAdvance()) return false;
            if (role=="target") targeted=true;
            subject.role=role=="actor" ? Role::Actor : Role::Target;
            return true;
        }
        return sub_detail::ReadU64Json(row,key,subject.object.value) && subject.object.IsValid();
    };
    std::vector<RelationChange> parsed;
    for (const auto& row:*items) {
        auto& link=parsed.emplace_back();
        std::string op;
        if (!common_detail::ReadString(row,"op",op) || (op!="connect" && op!="disconnect" && op!="renew") ||
            !read(row,"from",link.from) || !read(row,"to",link.to) ||
            !common_detail::ReadString(row,"label",link.label) || !ValidUtf8(link.label,96) ||
            link.label.find_first_not_of(" \r\n\t")==std::string::npos ||
            (Member(row,"require_change") && !common_detail::ReadBool(row,"require_change",link.require_change)))
            return invalid("请指定关系变化的方向、对象和名称");
        link.renew=op=="renew";
        link.connect=op=="connect" || link.renew;
        if (!link.connect && (Member(row,"duration") || Member(row,"delay") || Member(row,"properties") || Member(row,"transfer")))
            return invalid("结束关系时不能另设期限或属性");
        if (const auto* raw=Member(row,"transfer")) {
            const auto* values=std::get_if<Value::Array>(&raw->data);
            if (!values || values->empty() || values->size()>63) return invalid("需要 1 至 63 个属性来源");
            std::set<std::string> names;
            for (const auto& item:*values) {
                auto& entry=link.transfers.emplace_back();
                u64 field{};
                std::string operation;
                if (!common_detail::ReadString(item,"name",entry.name) || entry.name.empty() ||
                    !names.insert(entry.name).second || !read(item,"entity",entry.subject) ||
                    !sub_detail::ReadU64Json(item,"field",field) || !field || !std::in_range<u32>(field) ||
                    (Member(item,"op") && (!common_detail::ReadString(item,"op",operation) ||
                        (operation!="set" && operation!="add"))))
                    return invalid("请指定关系属性、不重复的来源与写入方式");
                entry.field=static_cast<u32>(field);
                entry.accumulate=operation=="add";
            }
        }
        if (!link.term.Read(row,error)) return false;
        if (const auto* schedule=Member(row,"schedule");schedule && !link.schedule.Read(*schedule,error)) return false;
        if (const auto* gate=Member(row,"when")) {
            auto& guard=link.guard.emplace();
            u64 field{};
            if (!read(*gate,"entity",guard.subject) || !sub_detail::ReadU64Json(*gate,"field",field) ||
                !field || !std::in_range<u32>(field) || !common_detail::ReadBool(*gate,"value",guard.expected))
                return invalid("关系条件需要对象、开关属性和预期值");
            guard.field=static_cast<u32>(field);
        }
        link.source=row;
    }
    if (targeted) require_target=true;
    links=std::move(parsed);
    return true;
}

bool HostRuleSpec::ProjectRelations(const kernel::ActionSnapshot& snap,kernel::ActionEvaluation& effects,
                                    std::string& error) const {
    using namespace kernel;
    using Role=RelationChange::Role;
    using Key=std::tuple<PersistentIdentity,PersistentIdentity,std::string>;
    const auto fail=[&](std::string message){error=std::move(message);return false;};
    const auto resolve=[&](const RelationChange::Subject& subject) {
        return subject.role==Role::Actor ? snap.request.actor :
               subject.role==Role::Target ? snap.request.target : subject.object;
    };
    const auto* state=snap.relations.Get();
    if (!state) return fail("当前法则无法读取对象关系");
    const auto settlement=effects.resulting_time.value_or(snap.time);
    chronology::Moment clocks(timeline.get(),snap.time);
    std::map<Key,std::vector<RelationIdentity>> active;
    for (const auto& [id,fact]:state->facts) {
        if (fact.spec.type.type_id!=1 || !RelationTerm::Open(fact,settlement)) continue;
        const auto label=fact.spec.attributes.find(1);
        if (label==fact.spec.attributes.end()) continue;
        const auto* name=std::get_if<std::string>(&label->second.StorageValue());
        if (!name) continue;
        PersistentIdentity from{},to{};
        for (const auto& endpoint:fact.spec.endpoints) {
            if (endpoint.role_id==1) from=endpoint.entity;
            if (endpoint.role_id==2) to=endpoint.entity;
        }
        if (from.IsValid() && to.IsValid()) active[{from,to,*name}].push_back(id);
    }
    std::set<Key> touched;
    for (const auto& link:links) {
        const auto due=link.schedule.Matches(clocks,snap.time);
        if (!due) return fail("关系变化引用了不可用的时间域 "+link.schedule.domain);
        if (!*due) continue;
        if (link.guard) {
            const auto& guard=*link.guard;
            const auto owner=resolve(guard.subject);
            auto current=snap.ReadField(owner,guard.field);
            for (const auto& mutation:effects.mutations) {
                if (mutation.entity==owner && mutation.field_id==guard.field && mutation.operation==MutationOp::SET)
                    current=mutation.value;
            }
            const auto* value=current ? std::get_if<bool>(&current->StorageValue()) : nullptr;
            if (!value) return fail("无法读取关系条件 "+link.label);
            if (*value!=guard.expected) continue;
        }
        const auto from=resolve(link.from),to=resolve(link.to);
        if (!snap.entities.contains(from) || !snap.entities.contains(to))
            return fail("关系的起点或终点不可用 "+link.label);
        const Key key{from,to,link.label};
        if (!touched.insert(key).second) return fail("同一关系在本次行动中有冲突的编辑 "+link.label);
        const auto found=active.find(key);
        const bool exists=found!=active.end();
        if (!link.renew && exists==link.connect) {
            if (link.require_change) return fail(link.label+(link.connect ? " 已存在或等待生效" : " 不存在"));
            continue;
        }
        if (link.renew && link.require_change && !exists) return fail("没有可以续订的关系 "+link.label);
        if (exists) for (const auto& id:found->second) {
            RelationEffect close;
            close.kind=RelationEffectKind::CLOSE;
            close.identity=id;
            effects.relation_effects.push_back(std::move(close));
        }
        if (link.connect) {
            RelationEffect change;
            change.kind=RelationEffectKind::CREATE;
            change.spec.type=RelationTypeKey{1,1};
            change.spec.endpoints={{1,from},{2,to}};
            if (!link.term.Bind(settlement,change.spec,error)) return false;
            if (link.renew && exists) {
                if (found->second.size()!=1) return fail("续订需要唯一的原关系 "+link.label);
                change.spec.attributes=state->facts.at(found->second.front()).spec.attributes;
            }
            change.spec.attributes.insert_or_assign(1,PropertyValue(link.label));
            if (!link.term.Assign(state,change.spec,error)) return false;
            for (const auto& transfer:link.transfers) {
                const auto* target=RelationField::Find(state,change.spec.type,transfer.name);
                if (!target) return fail("没有声明关系属性 "+transfer.name);
                const auto value=snap.ReadField(resolve(transfer.subject),transfer.field);
                if (!value || value->Kind()!=target->kind) return fail("对象没有对应类型的关系读数 "+transfer.name);
                auto written=*value;
                if (transfer.accumulate) {
                    if (!written.IsNumeric()) return fail("关系累加需要数值来源 "+transfer.name);
                    const auto prior=change.spec.attributes.find(target->attribute_id);
                    if (prior!=change.spec.attributes.end() &&
                        !computation::typed::Binary("+",prior->second,*value,written,error)) return false;
                }
                if (written.Kind()!=target->kind || !computation::typed::Valid(written))
                    return fail("关系读数超出原类型范围 "+transfer.name);
                change.spec.attributes.insert_or_assign(target->attribute_id,written);
            }
            effects.relation_effects.push_back(std::move(change));
        }
    }
    return true;
}

} // namespace worldloom::apps
