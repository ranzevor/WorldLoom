#include "../worldloom-runtime/runtime_support.hpp"
#include "authoring_trial.hpp"
#include "authoring_blueprint.hpp"
#include "authoring_pipeline.hpp"
#include "authoring_source.hpp"
#include "studio_support.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <tuple>

namespace worldloom::apps::authoring {
namespace {
using namespace core;
using namespace kernel;

bool Invalid(std::string& error,std::string message) {
    error=std::move(message);
    return false;
}

bool Conflict(std::string& error,std::string message) {
    return Invalid(error,"conflict: "+std::move(message));
}

using Edge=std::tuple<PersistentIdentity,PersistentIdentity,u64,std::string>;
std::map<Edge,RelationTerm> Edges(const BlueprintDescriptor& bp,bool roster) {
    std::map<Edge,RelationTerm> edges;
    for (const auto& rel:bp.relations) {
        if ((rel.from.value>=population::first_identity || rel.to.value>=population::first_identity)!=roster) continue;
        edges.emplace(Edge{rel.from,rel.to,rel.type_id,rel.note},rel.term);
    }
    return edges;
}

bool Mutate(WorldRuntime& runtime,PersistentIdentity actor,PersistentIdentity target,
            std::string parameters,std::string& error) {
    ActionRequest request;
    request.address=runtime.GetAddress();
    request.actor=actor;
    request.target=target;
    request.rule_id=AuthorMutationRule;
    request.parameters=std::move(parameters);
    const auto result=runtime.SubmitAction(request);
    if (!result.Succeeded() || result.state!=ActionState::COMPLETED)
        return Invalid(error,result.reason.empty() ? "内核未接受这项编辑" : result.reason);
    return true;
}

bool UpdateRelations(WorldRuntime& world,const BlueprintDescriptor& base,const BlueprintDescriptor& edited,
                     Value::Array& touched,Value::Array& summary,std::string& error,bool roster=false) {
    const auto previous=Edges(base,roster);
    const auto next=Edges(edited,roster);
    if (previous==next) return true;
    const auto snapshot=world.Snapshot();
    const auto* relations=snapshot.relations.Get();
    if (!relations) return Invalid(error,"当前世界没有关系语义");
    std::map<Edge,std::vector<RelationIdentity>> current;
    for (const auto& [id,fact]:relations->facts) {
        if (!RelationTerm::Open(fact,snapshot.time)) continue;
        PersistentIdentity from{},to{};
        for (const auto& endpoint:fact.spec.endpoints) {
            if (endpoint.role_id==1) from=endpoint.entity;
            if (endpoint.role_id==2) to=endpoint.entity;
        }
        const auto note=fact.spec.attributes.find(1);
        if (note==fact.spec.attributes.end()) continue;
        const auto* label=std::get_if<std::string>(&note->second.StorageValue());
        if (label) current[{from,to,fact.spec.type.type_id,*label}].push_back(id);
    }
    const auto describe=[&](const Edge& edge) {
        const auto& [from,to,_,label]=edge;
        const auto name=[&](PersistentIdentity id) {
            for (const auto* bp:{&edited,&base}) {
                for (const auto& object:bp->entities) if (object.id==id) return object.name;
                for (const auto& rule:bp->rules) for (const auto& batch:rule.population_changes)
                    for (const auto& slot:batch.roster) if (slot.second.id==id.value) return slot.second.name;
            }
            return "#"+std::to_string(id.value);
        };
        return name(from)+" → "+label+" → "+name(to);
    };
    for (const auto& [edge,term]:previous) {
        const auto revised=next.find(edge);
        if (revised!=next.end() && revised->second==term) continue;
        const auto live=current.find(edge);
        if (live==current.end()) {
            touched.emplace_back("ended:"+describe(edge));
            if (revised==next.end()) summary.emplace_back("从开局移除已经结束的关系 "+describe(edge));
            continue;
        }
        if (live->second.size()!=1) return Conflict(error,"无法唯一找到原关系 "+describe(edge));
        const auto identity=live->second.front();
        const auto& fact=relations->facts.at(identity);
        if (fact.created.rule_id!=AuthorMutationRule || !term.Matches(fact,relations))
            return Conflict(error,"关系已由世界重新建立或续订 "+describe(edge));
        touched.emplace_back("relationship:"+std::to_string(identity.value));
        if (!Mutate(world,std::get<0>(edge),std::get<1>(edge),"rel_close:"+std::to_string(identity.value),error)) return false;
        if (revised==next.end()) summary.emplace_back("结束关系 "+describe(edge));
        current.erase(live);
    }
    for (const auto& [edge,term]:next) {
        const auto original=previous.find(edge);
        if (original!=previous.end() && original->second==term) continue;
        if (current.contains(edge)) return Conflict(error,"运行中已经建立同一关系 "+describe(edge));
        const auto& [from,to,type,label]=edge;
        const auto available=[&](PersistentIdentity id) {
            const auto position=snapshot.entities.find(id);
            return position!=snapshot.entities.end() && !population::Retired(position->second);
        };
        if (!available(from) || !available(to)) return Conflict(error,"关系引用的成员不在当前世界 "+describe(edge));
        if (!Mutate(world,from,to,term.Request(type,sub_detail::HexEncode(label)),error)) return false;
        auto description=(original!=previous.end()?"重新安排关系 ":"新增关系 ")+describe(edge);
        if (term.delay) description+=" · 延迟 "+std::to_string(term.delay);
        if (term.duration) description+=" · 期限 "+std::to_string(term.duration);
        else if (original!=previous.end()) description+=" · 无固定期限";
        if (!term.properties.empty()) description+=" · "+std::to_string(term.properties.size())+" 项属性";
        summary.emplace_back(std::move(description));
    }
    return true;
}

bool Set(WorldRuntime& world,PersistentIdentity actor,const HostFieldSchemaSpec& field,
         const PropertyValue& value,std::string& error) {
    const auto& storage=value.StorageValue();
    std::string encoded;
    if (const auto* s=std::get_if<std::string>(&storage)) encoded=*s;
    else if (const auto* b=std::get_if<bool>(&storage)) encoded=*b ? "true" : "false";
    else if (const auto* i=std::get_if<i64>(&storage)) encoded=std::to_string(*i);
    else if (const auto* n=std::get_if<f64>(&storage)) {
        const auto number=sub_detail::DecF64(*n);
        const auto* decimal=std::get_if<Decimal>(&number.data);
        if (!decimal) return Invalid(error,"无法写入非有限小数");
        encoded=decimal->text;
    } else return Invalid(error,"作者不能写入该类型");
    return Mutate(world,actor,{},"set:"+std::to_string(field.field_id)+":"+field.kind+":"+
        sub_detail::HexEncode(encoded),error);
}

bool UpdateObjects(HostedWorldSession& scene,const BlueprintDescriptor& base,const BlueprintDescriptor& edited,
                   Value::Array& touched,Value::Array& summary,std::string& error) {
    if (edited.entities.size()<base.entities.size() || edited.fields.size()<base.fields.size())
        return Invalid(error,"已有世界使用稳定编号。请保留已存在的对象和属性，删除结构后可创建独立作品");
    std::map<std::string,u32> field_ids;
    for (const auto& f:base.fields) field_ids.emplace(f.name,f.field_id);
    for (std::size_t i=0;i<edited.fields.size();++i) {
        const auto& f=edited.fields[i];
        if (f.field_id!=i+1 || (field_ids.contains(f.name) && field_ids.at(f.name)!=f.field_id))
            return Conflict(error,"不能调换既有属性身份 "+f.name);
        if (i<base.fields.size()) {
            const auto& old=base.fields[i];
            if (old.field_id!=f.field_id || old.kind!=f.kind) return Invalid(error,"已有属性不能改变存储类型 "+old.name);
            if (old.ToValue()!=f.ToValue()) summary.emplace_back("调整属性 "+old.name+" → "+f.name);
        } else {
            if (scene.field_defs.contains(f.field_id)) return Conflict(error,"新增属性的编号已使用 "+f.name);
            summary.emplace_back("新增属性 "+f.name+" · "+f.kind);
        }
        scene.field_defs.insert_or_assign(f.field_id,f);
    }
    std::map<std::string,PersistentIdentity> ids;
    for (const auto& e:base.entities) ids.emplace(e.name,e.id);
    for (std::size_t i=0;i<edited.entities.size();++i) {
        const auto& entity=edited.entities[i];
        if (entity.id.value!=i+1 || (ids.contains(entity.name) && ids.at(entity.name)!=entity.id))
            return Conflict(error,"不能调换既有对象身份 "+entity.name);
        if (i>=base.entities.size()) {
            if (scene.entity_labels.contains(entity.id) || !scene.runtime->CreateEntity(entity.id,entity.fields).Succeeded())
                return Conflict(error,"新对象编号已使用或内核无法接纳 "+entity.name);
            scene.entity_labels.emplace(entity.id,HostEntityLabelSpec{entity.name,entity.category,
                entity.grid_x,entity.grid_y,std::nullopt,std::nullopt,false});
            summary.emplace_back("新增对象 "+entity.name+" · "+entity.category);
            continue;
        }
        const auto& old=base.entities[i];
        auto label=scene.entity_labels.find(entity.id);
        if (entity.id!=old.id || label==scene.entity_labels.end() || label->second.retired)
            return Conflict(error,"原对象身份已变化 "+old.name);
        if (entity.name!=old.name || old.category!=entity.category) {
            if (label->second.name!=old.name || label->second.category!=old.category)
                return Conflict(error,"原对象名称或类型已变化 "+old.name);
            label->second.name=entity.name;
            label->second.category=entity.category;
            summary.emplace_back("对象 "+old.name+" → "+entity.name+" · "+entity.category);
        }
        for (const auto& f:edited.fields) {
            const auto seed=old.fields.find(f.field_id);
            const auto entry=entity.fields.find(f.field_id);
            const auto live=scene.runtime->ReadField(entity.id,f.field_id);
            const auto name=entity.name+" · "+f.name;
            if (entry==entity.fields.end()) {
                if (seed==old.fields.end()) continue;
                if (!live) return Conflict(error,"属性已经移除 "+name);
                touched.emplace_back(Value::Array{sub_detail::DecU64(entity.id.value),sub_detail::DecU64(f.field_id),ExactValue(*live)});
                if (!Mutate(*scene.runtime,entity.id,{},"remove_field:"+std::to_string(f.field_id),error)) return false;
                summary.emplace_back("移除对象属性 "+name);
                continue;
            }
            const auto& proposed=entry->second;
            if (seed!=old.fields.end() && seed->second==proposed) {
                if (!live || !f.Accepts(*live)) return Conflict(error,name+" 的当前值超出新定义范围");
                continue;
            }
            if ((seed!=old.fields.end())!=bool(live)) return Conflict(error,"属性结构已变化 "+name);
            if (live) touched.emplace_back(Value::Array{sub_detail::DecU64(entity.id.value),
                sub_detail::DecU64(f.field_id),ExactValue(*live)});
            if (!Set(*scene.runtime,entity.id,f,proposed,error)) return false;
            std::string text;
            if (SerializeCanonicalJson(authoring_pipeline::EditorValue(proposed),text)!=JsonError::NONE)
                return Invalid(error,"无法表示属性 "+name);
            summary.emplace_back(name+" → "+text);
        }
    }
    return true;
}

bool SeatsAgree(const HostedWorldSession& scene,const BlueprintDescriptor& bp,std::string& error) {
    std::set<std::string> busy;
    if (scene.subsystems && bp.gameplay) for (const auto& role:bp.gameplay->roles)
        if (scene.subsystems->control_handoff.GetControlBinding(std::to_string(role.actor)))
            return Conflict(error,"角色「"+role.title+"」对应的对象还有独立的控制绑定，请先解除绑定");
    for (const auto& [seat,id]:scene.play_seats) {
        const auto* old=scene.gameplay ? scene.gameplay->Find(id) : nullptr;
        const auto* next=bp.gameplay ? bp.gameplay->Find(id) : nullptr;
        if (!old || !next || next->autonomy || old->actor!=next->actor || !(seat.second ? next->agent_allowed : next->player_allowed) ||
            (!next->shared && !busy.insert(id).second))
            return Conflict(error,"角色「"+id+"」正在使用，不能移除、重绑定或取消现有参与者的权限");
    }
    return true;
}

} // namespace

std::string DefinitionId(const core::Value& proposal) {
    std::string id;
    if (core::CanonicalJsonSha256Hex(proposal,id,nullptr,runtime_detail::HostJsonLimits())!=core::JsonError::NONE) return {};
    return id;
}

bool ApplyDefinition(HostedWorldSession& scene,const Value& edit,Value& before,std::string& error) {
    const auto* proposal=Member(edit,"value");
    std::string expected,kind;
    if (!scene.runtime || scene.definition_session || !proposal ||
        !common_detail::ReadString(*proposal,"kind",kind) || kind!="blueprint" ||
        !common_detail::ReadString(edit,"expected",expected) || expected.empty())
        return Invalid(error,"需要原开局 definition_id 和完整蓝图提案");
    Value prior,compiled;
    if (!authoring_source::ToProposal(scene.authored_opening,prior,error)) return false;
    if (DefinitionId(prior)!=expected) return Conflict(error,"开局定义已变化，请重新打开原世界");
    if (!CompileDefinition(edit,compiled,error)) return false;
    const auto base=authoring_pipeline::ReadBlueprint("opening",scene.authored_opening,true,error);
    const auto edited=authoring_pipeline::ReadBlueprint("opening",compiled,true,error);
    if (!base || !edited || !SeatsAgree(scene,*edited,error)) return false;
    const auto pool_index=[](const auto& rules) {
        std::map<std::string,const population::Change*> found;
        for (const auto& rule:rules) for (const auto& change:rule.population_changes)
            if (change.pool) found.emplace(change.pool->id,&change);
        return found;
    };
    const auto prior_pools=pool_index(scene.rules);
    const auto revised_pools=pool_index(edited->rules);
    if (!prior_pools.empty()) {
        const auto snapshot=scene.runtime->Snapshot();
        std::set<std::string> owned;
        for (const auto& [id,item]:snapshot.entities) if (population::Generated(item) &&
            (!population::Retired(item) || population::Dormant(item)) && item.fields.contains(population::cohort_field))
            owned.insert(population::Text(item,population::cohort_field));
        for (const auto& running:scene.runtime->ActiveActions()) {
            const auto rule=std::find_if(scene.rules.begin(),scene.rules.end(),[&](const auto& item){
                return item.rule_id==running.request.rule_id;
            });
            if (rule!=scene.rules.end()) for (const auto& item:rule->population_changes)
                if (item.pool) owned.insert(item.pool->id);
            if (const auto pinned=scene.action_terms.find(running.action_id);pinned!=scene.action_terms.end())
                for (const auto& item:pinned->second->population_changes) if (item.pool) owned.insert(item.pool->id);
        }
        for (const auto& id:owned) {
            const auto prior_it=prior_pools.find(id),next_it=revised_pools.find(id);
            if (prior_it==prior_pools.end() || next_it==revised_pools.end() ||
                next_it->second->object!=prior_it->second->object || next_it->second->kind!=prior_it->second->kind ||
                !next_it->second->pool->Compatible(*prior_it->second->pool))
                return Conflict(error,"群体 "+id+" 仍有成员或在途行动，不能移除或重用其身份与资源属性");
        }
    }
    std::map<RuleId,std::shared_ptr<const HostRuleSpec>> starting;
    for (const auto& active:scene.runtime->ActiveActions()) {
        const auto matches=[&](const auto& spec){return spec.rule_id==active.request.rule_id;};
        const auto old=std::find_if(scene.rules.begin(),scene.rules.end(),matches);
        const auto updated=std::find_if(edited->rules.begin(),edited->rules.end(),matches);
        if (old==scene.rules.end() || updated==edited->rules.end() || !updated->Timed() || !old->Timed() ||
            updated->title!=old->title)
            return Conflict(error,"正在进行的行动 "+std::to_string(active.action_id)+" 仍需要原行动名称和编号");
        if (BuildDeclarativeRuleDefinition(*updated,scene.rule_bridge).source==active.rule_source) {
            scene.action_terms.erase(active.action_id);
            continue;
        }
        if (!scene.action_terms.contains(active.action_id)) {
            auto& pin=starting[old->rule_id];
            if (!pin) pin=std::make_shared<const HostRuleSpec>(*old);
            scene.action_terms.emplace(active.action_id,pin);
        }
    }
    Value::Array touched,summary;
    for (const auto& updated:edited->relation_types) {
        const auto old=scene.relation_types.find(updated.type_id);
        if (old==scene.relation_types.end()) return Conflict(error,"找不到原关系类型 "+updated.name);
        const auto& installed=old->second.attributes;
        if (installed==updated.attributes) continue;
        if (updated.attributes.size()<installed.size() ||
            !std::equal(installed.begin(),installed.end(),updated.attributes.begin()))
            return Conflict(error,"正在运行的关系属性采用稳定编号，请在原声明之后添加新属性");
        for (auto n=installed.size();n<updated.attributes.size();++n)
            summary.emplace_back("新增关系属性 "+updated.attributes[n].name);
        old->second=updated;
        scene.rule_bridge->relation_types=scene.relation_types;
        auto expanded=studio_detail::PrepareUpdatedRuntime(scene,false,&error);
        if (!expanded) return false;
        scene.runtime=std::move(expanded);
    }
    const auto before_objects=scene.runtime->Snapshot();
    if (!UpdateObjects(scene,*base,*edited,touched,summary,error) ||
        !UpdateRelations(*scene.runtime,*base,*edited,touched,summary,error)) return false;
    if (base->title!=edited->title) {
        scene.title=edited->title;
        summary.emplace_back("世界名称 → "+edited->title);
    }
    if (base->summary!=edited->summary) {
        scene.summary=edited->summary;
        summary.emplace_back("修改世界简介");
    }
    if (base->application!=edited->application) summary.emplace_back("调整作品的表现和交互定义");
    if (base->views!=edited->views) summary.emplace_back("调整作品视图与交互面板");
    if (bool(base->gameplay)!=bool(edited->gameplay) ||
        (base->gameplay && base->gameplay->source!=edited->gameplay->source)) summary.emplace_back("调整角色、参与权限或剧情");
    if (bool(base->semantics)!=bool(edited->semantics) ||
        (base->semantics && base->semantics->identity!=edited->semantics->identity)) summary.emplace_back("调整世界语义约束");
    const auto changed=[&](const HostRuleSpec& rule,const auto& list) {
        return std::none_of(list.begin(),list.end(),[&](const auto& r){
            return r.rule_id==rule.rule_id && r.ToValue()==rule.ToValue();
        });
    };
    for (const auto& rule:edited->rules)
        if (changed(rule,base->rules)) summary.emplace_back("更新法则 "+rule.title);
    for (const auto& rule:base->rules)
        if (std::none_of(edited->rules.begin(),edited->rules.end(),[&](const auto& r){return r.rule_id==rule.rule_id;}))
            summary.emplace_back("移除法则 "+rule.title);
    std::map<std::string,const population::Change*> launched;
    for (const auto& rule:base->rules) for (const auto& item:rule.population_changes)
        if (!item.opening.empty()) launched.emplace(item.opening,&item);
    for (const auto& rule:edited->rules) for (const auto& item:rule.population_changes) if (!item.opening.empty()) {
        if (const auto old=launched.find(item.opening);old!=launched.end()) {
            for (const auto& [ordinal,member]:item.roster) {
                const auto issued=old->second->roster.find(ordinal);
                if (issued==old->second->roster.end() || issued->second.id!=member.id)
                    return Conflict(error,"原批次已经执行。要在当前世界引入新的固定身份，请新建开局批次 "+item.opening);
            }
            if (old->second->source!=item.source) summary.emplace_back("更新后续新世界的开局批次 "+item.opening);
            launched.erase(old);
        } else summary.emplace_back("在当前世界执行新增批次 "+item.opening);
    }
    for (const auto& [name,_]:launched) summary.emplace_back("从开局移除 "+name+"，保留已经发生的变化");
    scene.categories.clear();
    for (const auto& category:edited->categories) scene.categories.emplace(category.id,category);
    const auto mutator=std::find_if(scene.rules.begin(),scene.rules.end(),[](const auto& rule){return rule.rule_id==AuthorMutationRule;});
    auto rules=edited->rules;
    if (mutator!=scene.rules.end()) rules.push_back(*mutator);
    scene.rules=std::move(rules);
    scene.gameplay=edited->gameplay;
    scene.role_activity.clear();
    scene.views=edited->views;
    scene.native_extensions=edited->native_extensions;
    scene.application=edited->application;
    scene.rule_bridge->semantics=edited->semantics;
    scene.rule_bridge->fields=scene.field_defs;
    scene.rule_bridge->entity_labels=scene.entity_labels;
    scene.rule_bridge->relation_types=scene.relation_types;
    if (scene.runtime->GetDefinitionVersion()==(std::numeric_limits<DefinitionVersion>::max)())
        return Invalid(error,"世界定义版本号已用尽");
    auto next=studio_detail::PrepareUpdatedRuntime(scene,true,&error);
    if (!next) return false;
    scene.runtime=std::move(next);
    if (before_objects.revision!=scene.runtime->GetRevision()) {
        const auto after_objects=scene.runtime->Snapshot();
        PlayerRuntime::RecordSnapshotTransitionLocked(scene,before_objects,after_objects,0,
            AuthorMutationRule,{},{},"author",false);
        auto& adopted=scene.event_audits.at(after_objects.revision);
        adopted.rule_title="作者修改定义";
        adopted.summary=adopted.rule_title+" · r"+std::to_string(after_objects.revision);
    }
    if (!studio_detail::ApplyOpeningBatches(scene,base->rules,error)) return false;
    if (Edges(*base,true)!=Edges(*edited,true)) {
        const auto prior=scene.runtime->Snapshot();
        if (!UpdateRelations(*scene.runtime,*base,*edited,touched,summary,error,true)) return false;
        if (prior.revision!=scene.runtime->GetRevision()) {
            const auto after=scene.runtime->Snapshot();
            PlayerRuntime::RecordSnapshotTransitionLocked(scene,prior,after,0,AuthorMutationRule,
                {},{},"author",false);
            auto& adopted=scene.event_audits.at(after.revision);
            adopted.rule_title="作者修改开局成员关系";
            adopted.summary=adopted.rule_title+" · r"+std::to_string(after.revision);
        }
    }
    if (!scene.rule_bridge->AcceptState(*scene.runtime,error)) return false;
    if (summary.empty()) return Invalid(error,"没有发现可应用的定义改动");
    if (!MatchOrCapture(before,Value(Value::Object{{"touched",Value(std::move(touched))},
        {"summary",Value(std::move(summary))}}),error)) return false;

    scene.authored_opening=std::move(compiled);
    return true;
}

bool CompileDefinition(const Value& edit,Value& content,std::string& error) {
    const auto* proposed=Member(edit,"value");
    if (!proposed || !authoring_blueprint::Compile(*proposed,content,error)) return false;
    if (Member(edit,"source")) return Invalid(error,"仅接受结构化世界定义");
    return true;
}

} // namespace worldloom::apps::authoring
