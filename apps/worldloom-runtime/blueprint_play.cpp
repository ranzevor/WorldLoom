#include "presentation_assets.hpp"
#include <worldloom/package/model_frame.hpp>
#include <worldloom/core/operation_progress.hpp>
#include "blueprint_play.hpp"
#include "observation.hpp"
#include "role_metric.hpp"
#include "goal_bindings.hpp"
#include "relation_routes.hpp"
#include "runtime_support.hpp"
#include "typed_expression.hpp"
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <worldloom/driver/spherical_geometry.hpp>
#include <deque>
#include <queue>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

namespace worldloom::apps {
namespace blueprint_play {
namespace {
using namespace core;
using namespace kernel;

using sub_detail::DecI64;
using observation::ValueMatches;
using sub_detail::ReadU64Json;

ServiceResult Fail(int status, std::string message, std::string code="invalid_play") {
    return {status,{},std::move(message),std::move(code)};
}

std::string Text(const Value& item, const char* key) {
    std::string result;
    (void)common_detail::ReadString(item,key,result);
    return result;
}

const HostRuleSpec* FindRule(const RuntimeWorld& world, RuleId id) {
    const auto it=std::find_if(world.rules.begin(),world.rules.end(),
        [&](const auto& rule){return rule.rule_id==id;});
    return it!=world.rules.end() && IsPlayableAction(*it) ? &*it : nullptr;
}

bool Active(const RuntimeWorld& world, const WorldSnapshot& snapshot, u64 id) {
    const auto label=world.entity_labels.find(PersistentIdentity{id});
    if (id>=population::first_identity && !world.definition_session) {
        const auto item=snapshot.entities.find(PersistentIdentity{id});
        if (item!=snapshot.entities.end() && population::Generated(item->second)) return !population::Retired(item->second);
    }
    return (label==world.entity_labels.end() || !label->second.retired) && snapshot.entities.contains(PersistentIdentity{id});
}

std::string Name(const RuntimeWorld& world, u64 id) {
    auto it=world.entity_labels.find(PersistentIdentity{id});
    return it==world.entity_labels.end() ? "对象 "+std::to_string(id) : it->second.name;
}

std::optional<i64> IntegerAt(const WorldSnapshot& snapshot, u64 id, u32 field) {
    const auto value=snapshot.ReadField(PersistentIdentity{id},field);
    if (value) {
        if (const auto* n=std::get_if<i64>(&value->StorageValue())) return *n;
        if (const auto* n=std::get_if<u64>(&value->StorageValue()); n && *n<=static_cast<u64>((std::numeric_limits<i64>::max)()))
            return static_cast<i64>(*n);
    }
    return std::nullopt;
}

bool Matches(const WorldSnapshot& snapshot,const Condition& c) {
    return ValueMatches(snapshot.ReadField(PersistentIdentity{c.entity},c.field),c);
}

const narrative::EpistemicBeliefStore* Beliefs(const RuntimeWorld& world,const Role& role) {
    if (!world.subsystems) return nullptr;
    const auto& data=*world.subsystems;
    if (!role.memory_scope.empty()) {
        const auto at=data.role_cognition.find(role.memory_scope);
        return at==data.role_cognition.end()?nullptr:&at->second.beliefs;
    }
    const auto at=data.actor_beliefs.find(role.actor);
    return at==data.actor_beliefs.end()?nullptr:&at->second;
}

bool Knows(const narrative::EpistemicBeliefStore* beliefs,const KnowledgeCondition& c,WorldTime time) {
    const auto* entry=beliefs?beliefs->FindBelief(PersistentIdentity{c.entity},c.field):nullptr;
    if (!entry) return c.state=="unknown";
    const auto assessment=entry->Assess(time);
    const bool stored=entry->sources.empty() && !entry->is_debunked && entry->last_observed_time<=time;
    const std::string_view status=stored?(entry->is_direct_observation?"observed":"reported"):assessment.Status();
    if (c.state=="known" ? status!="observed" && status!="reported" : status!=c.state) return false;
    const auto confidence=stored?narrative::ComputeDecayedConfidence(*entry,time):assessment.confidence;
    if (confidence<c.confidence) return false;
    if (!c.comparison) return true;
    const auto claim=stored?&entry->claim_value:assessment.selected?&assessment.selected->claim:nullptr;
    return claim && ValueMatches(*claim,*c.comparison);
}

struct Correspondence {
    RuleId rule{};
    u64 sender{},message{},oldest{};
    bool answered{};
};

std::optional<Correspondence> ReplyTo(const RuntimeWorld& world,const Role& role,const Value& reply,WorldTime now) {
    if (!role.knowledge || !role.remember_actions || !world.subsystems) return {};
    const auto& channels=role.knowledge->channels;
    const auto topic=Text(reply,"channel");
    const auto channel=std::find_if(channels.begin(),channels.end(),[&](const auto& item){return item.id==topic;});
    if (channel==channels.end() || !channel->reply_rule) return {};
    u64 message{};
    if (Member(reply,"message_id") && (!ReadU64Json(reply,"message_id",message) || !message)) return {};
    Correspondence result;
    result.rule=channel->reply_rule;
    const auto& memories=world.subsystems->role_cognition;
    const auto held=memories.find(role.memory_scope);
    if (held==memories.end()) return result;
    const auto* speaker=world.gameplay->Find(channel->from_role);
    if (!speaker) return {};
    for (const auto& entry:held->second.memories.Records()) {
        if (entry.channel!=topic || entry.speaker_role!=channel->from_role || entry.primary_actor.value!=speaker->actor ||
            entry.reply_rule!=result.rule || entry.timestamp>now || (role.knowledge->retain_for &&
            narrative::ObservationAge(now,entry.timestamp)>*role.knowledge->retain_for)) continue;
        if (!entry.reply_revision && (!result.oldest || entry.memory_id<result.oldest)) result.oldest=entry.memory_id;
        if (message?message!=entry.memory_id:entry.reply_revision || (result.message && entry.memory_id>=result.message)) continue;
        result.message=entry.memory_id;
        result.answered=entry.reply_revision!=0;
        result.sender=entry.primary_actor.value;
    }
    return result;
}

Value RoleGoals(const WorldSnapshot& state,const Role* observer,const Perception& sight,const RuntimeWorld& world,
                std::optional<WorldTime> due_at=std::nullopt) {
    Value::Array options;
    if (!observer || !observer->agent_allowed) return Value(std::move(options));
    const auto visible=[&](const Value& goal,const char* key,const auto& test) {
        const auto* raw=Member(goal,key);
        if (!raw) return true;
        const auto* records=std::get_if<Value::Array>(&raw->data);
        return records && std::all_of(records->begin(),records->end(),test);
    };
    const auto knows=[&](u64 entity,u32 field) {
        return sight.Entity(entity) && sight.Field(field) &&
            state.ReadField(PersistentIdentity{entity},field).has_value();
    };
    const auto* beliefs=Beliefs(world,*observer);
    const auto timeline=world.Timeline();
    const auto program=world.LayerProgram();
    const auto turn_time=due_at.value_or(state.time);
    chronology::Moment moment(timeline.get(),turn_time);
    for (const auto& directive:observer->directives) {
        if (!directive.schedule.Matches(moment,turn_time).value_or(false)) continue;
        if (!std::all_of(directive.knowledge.begin(),directive.knowledge.end(),[&](const auto& prerequisite) {
            return Knows(beliefs,prerequisite,state.time);
        })) continue;
        if (!std::all_of(directive.triggers.begin(),directive.triggers.end(),[&](const auto& c) {
            return knows(c.entity,c.field) && Matches(state,c);
        })) continue;
        if (!directive.readings.empty()) {
            if (!program || !computation::VisibleProbes(*program,sight.Layers(world),directive.readings)) continue;
            const auto disclosed=[&](const computation::ProbePosition& position) {
                return !position.entity || (knows(position.entity,position.x) && knows(position.entity,position.y));
            };
            if (!std::all_of(directive.readings.begin(),directive.readings.end(),[&](const auto& probe) {
                return disclosed(probe.at) && (!probe.to || disclosed(*probe.to));
            })) continue;
        }
        const auto& target=directive.goal;
        const auto skip=directive.skip_blocked.value_or(observer->autonomy && observer->autonomy->skip_blocked);
        if (const auto* response=Member(target,"reply")) {
            const auto message=ReplyTo(world,*observer,*response,state.time);
            if (!message || !message->message || message->answered || !sight.Entity(message->sender)) continue;
            auto pinned=target;
            for (auto& [name,entry]:std::get<Value::Object>(pinned.data)) if (name=="reply")
                std::get<Value::Object>(entry.data).emplace_back("message_id",Value(std::to_string(message->message)));
            options.emplace_back(Value::Object{{"id",Value(directive.id)},{"title",Value(directive.title)},{"skip_blocked",Value(skip)},{"goal",std::move(pinned)}});
            continue;
        }
        if (!visible(target,"conditions",[&](const Value& item) {
            u64 id{},field{};
            return ReadU64Json(item,"entity_id",id) && ReadU64Json(item,"field_id",field) &&
                std::in_range<u32>(field) && knows(id,static_cast<u32>(field));
        }) || !visible(target,"relations",[&](const Value& item) {
            u64 from{},to{};
            return ReadU64Json(item,"from",from) && ReadU64Json(item,"to",to) &&
                sight.Entity(from) && sight.Entity(to) && sight.Link(from,to,Text(item,"label"));
        })) continue;
        if (!visible(target,"metrics",[&](const Value& row) {
            for (const auto* name:{"from","to","entity_id"}) if (Member(row,name)) {
                u64 id{};
                if (!ReadU64Json(row,name,id) || !sight.Entity(id)) return false;
            }
            return visible(row,"entities",[&](const Value& v){
                u64 id{};
                return ReadU64Json(Value(Value::Object{{"id",v}}),"id",id) && sight.Entity(id);
            });
        })) continue;
        if (!visible(target,"routes",[&](const Value& row) {
            u64 from{},to{};
            return ReadU64Json(row,"from",from) && ReadU64Json(row,"to",to) && sight.Entity(from) && sight.Entity(to);
        })) continue;
        i64 last{};
        if (sub_detail::ReadI64Json(target,"latest",last) && state.time>last) continue;
        options.emplace_back(Value::Object{{"id",Value(directive.id)},{"title",Value(directive.title)},{"skip_blocked",Value(skip)},{"goal",target}});
    }
    return Value(std::move(options));
}


using observation::ViewQuery;

struct ViewWindow {
    ViewQuery query;
    std::set<u64> targets,neighbors,selected;
    std::map<u64,std::pair<u64,double>> nearby;
    std::string neighborhood_error;

    void Locate(const RuntimeWorld& world,const WorldSnapshot& state,const Perception& sight,u64 actor) {
        if (!query.space) return;
        const auto center=query.center?query.center:actor;
        std::map<u32,std::string> properties;
        for (const auto& [id,field]:world.field_defs)
            if (field.visibility=="public" && sight.Field(id)) properties.emplace(id,field.kind);
        if (!center || !sight.Entity(center) || !Active(world,state,center)) {
            neighborhood_error="需要可见的中心对象";
            return;
        }
        const auto& space=*query.space;
        spatial::SpatialIndex index;
        std::vector<spatial::Match> rows;
        if (!space.References(properties,neighborhood_error) ||
            !index.Build(space,state,neighborhood_error,[&](u64 id){return sight.Entity(id) && Active(world,state,id);}) ||
            !index.Find(state,PersistentIdentity{center},rows,neighborhood_error)) return;
        u64 rank{};
        for (const auto& row:rows) nearby.emplace(row.entity,std::make_pair(++rank,row.distance));
    }
    u64 visible{},matches{},skipped{},links{},links_sent{},next_after{},next_link{},omitted_changes{};
    bool next{},more_links{};
    std::size_t payload{};

    bool Includes(u64 id) const {return selected.contains(id);}

    bool Select(u64 id,std::string_view title,std::string_view group,bool born,const auto& properties,
                const RuntimeWorld& world,const Perception& sight,bool observing,u64 actor) {
        ++visible;
        if (query.space && !nearby.contains(id)) return false;
        if ((query.rule && !targets.contains(id)) || !query.MatchesObject(id,title,group,born,neighbors)) return false;
        const auto can_read=[&](u32 number) {
            const auto field=world.field_defs.find(number);
            if (field==world.field_defs.end()) return false;
            if (field->second.visibility=="public") return sight.Field(number);
            return field->second.visibility=="affiliated" && (actor==id || observing);
        };
        if (!query.MatchesFields(world,properties,can_read)) return false;
        ++matches;
        if (id<=query.after) {++skipped;return false;}
        if (next || selected.size()>=query.limit) {next=true;return false;}
        std::size_t cost=256+title.size()+group.size();
        for (const auto& [field,value]:properties) {
            if ((!query.fields.empty() && !query.fields.contains(field)) || !can_read(field)) continue;
            cost+=64+world.field_defs.at(field).name.size()*2;
            if (const auto* text=std::get_if<std::string>(&value.StorageValue())) cost+=text->size()*2;
        }
        if (!selected.empty() && payload+cost>1024*1024) {next=true;return false;}
        payload+=cost;
        selected.insert(id);
        next_after=id;
        return true;
    }

    Value Describe() const {
        Value::Object properties{{"visible",sub_detail::DecU64(visible)},{"matched",sub_detail::DecU64(matches)},
            {"shown",sub_detail::DecU64(selected.size())},{"before",sub_detail::DecU64(skipped)},
            {"filtered",Value(query.only_selected)},{"partial",Value(next || skipped>0 || !query.fields.empty())},
            {"limit",sub_detail::DecU64(query.limit)},{"after",Value(std::to_string(query.after))},
            {"links",sub_detail::DecU64(links)},{"links_shown",sub_detail::DecU64(links_sent)},
            {"link_after",Value(std::to_string(query.link_after))},{"link_limit",sub_detail::DecU64(query.link_limit)},
            {"omitted_changes",sub_detail::DecU64(omitted_changes)}};
        if (!neighborhood_error.empty()) properties.emplace_back("space_error",Value(neighborhood_error));
        if (query.space) properties.emplace_back("nearby",sub_detail::DecU64(nearby.size()));
        if (next) properties.emplace_back("next_after",Value(std::to_string(next_after)));
        if (more_links) properties.emplace_back("next_link",Value(std::to_string(next_link)));
        return Value(std::move(properties));
    }
};

struct Move {
    const HostRuleSpec* rule{};
    std::string title, description, reason;
    bool targeted{},outside_page{};
    std::vector<u64> targets;
    const Parameter* parameter{};
};

class Game {
public:
    explicit Game(RuntimeWorld& world) : world_(world), design_(world.gameplay ? *world.gameplay : observation_) {}

    const Role* Find(std::string_view role) const { return design_.Find(role); }
    const Role* Seated(const std::string& subject, bool companion) const {
        const auto seat=world_.play_seats.find({subject,companion});
        return seat==world_.play_seats.end() ? nullptr : Find(seat->second);
    }
    bool Free(const Role& role, const WorldSnapshot& state) const {
        if (role.autonomy || !Active(world_,state,role.actor)) return false;
        return role.shared || std::none_of(world_.play_seats.begin(),world_.play_seats.end(),
            [&](const auto& item){return item.second==role.id;});
    }
    const Role* First(const WorldSnapshot& state, bool companion, const Role* owner=nullptr) const {
        const Role* permitted=nullptr;
        for (const auto& role:design_.roles) {
            if (!(companion ? role.agent_allowed : role.player_allowed) || !Free(role,state)) continue;
            if (companion && owner && role.actor==owner->actor) continue;
            if (!companion || (!role.shared && !role.player_allowed)) return &role;
            if (!permitted || (permitted->shared && !role.shared)) permitted=&role;
        }
        return permitted;
    }

    template<class Entry>
    const Entry* FirstMatch(const WorldSnapshot& state, const std::vector<Entry>& entries) const {
        for (const auto& entry : entries)
            if (std::all_of(entry.conditions.begin(),entry.conditions.end(),[&](const auto& c){return Matches(state,c);}))
                return &entry;
        return nullptr;
    }

    Move Inspect(const WorldSnapshot& state,const Role& role,RuleId id,bool ended,const Perception& sight,
                 const std::set<u64>* page=nullptr) const {
        Move move;
        if (std::find(role.rules.begin(),role.rules.end(),id)==role.rules.end()) return move;
        move.rule=FindRule(world_,id);
        if (!move.rule) return move;
        const auto& rule=*move.rule;
        move.title=rule.title.empty() ? rule.name : rule.title;
        move.description=rule.description;
        move.targeted=UsesTarget(rule);
        if (!Active(world_,state,role.actor)) move.reason="当前角色已离场";
        else if (ended && id!=design_.restart) move.reason="本局已经结束";
        else if (!ended && id==design_.restart) move.reason="本局结束后可以重玩";
        const auto entry=design_.actions.find(id);
        const Action* spec=entry==design_.actions.end() ? nullptr : &entry->second;
        if (spec) {
            if (!spec->description.empty()) move.description=spec->description;
            if (spec->parameter) move.parameter=&*spec->parameter;
            for (const auto& c : spec->conditions) {
                if (!move.reason.empty()) break;
                if (Matches(state,c)) continue;
                if (!sight.Entity(c.entity) || !sight.Field(c.field)) {move.reason="行动条件尚未满足";break;}
                const auto field=world_.field_defs.find(c.field);
                const auto& label=field==world_.field_defs.end() ? std::string("数值") :
                    field->second.label.empty() ? field->second.name : field->second.label;
                const auto op=c.op=="eq" ? "等于" : c.op=="ne" ? "不等于" : c.op=="lt" ? "低于" :
                              c.op=="lte" ? "不超过" : c.op=="gt" ? "高于" : "至少为";
                move.reason="需要"+Name(world_,c.entity)+"的"+label+op+computation::typed::Display(c.value);
            }
        }
        if (move.targeted) {
            const auto accepts=[&](u64 entity) {
                if (!sight.Entity(entity) || !Active(world_,state,entity)) return false;
                if (std::any_of(rule.population_changes.begin(),rule.population_changes.end(),[&](const auto& item){
                    return item.role=="target" && item.generated_only &&
                        !population::Generated(state.entities.at(PersistentIdentity{entity}));
                })) return false;
                for (const auto& op:rule.ops) {
                    if ((op.op=="transfer_to_target" || op.op=="create_relation") && role.actor==entity) return false;
                    if ((op.selector=="target" || op.selector=="target_or_actor") &&
                        op.op!="create_relation" && !state.ReadField(PersistentIdentity{entity},op.field_id)) return false;
                }
                return true;
            };
            if (spec && !spec->targets.empty()) {
                for (const auto entity:spec->targets) {
                    if (!accepts(entity)) continue;
                    if (page && !page->contains(entity)) move.outside_page=true;
                    else move.targets.push_back(entity);
                }
            } else if (page) {
                for (const auto entity:*page) if (accepts(entity)) move.targets.push_back(entity);
                if (page->size()!=state.entities.size()) {
                    for (const auto& [entity,_]:state.entities) if (!page->contains(entity.value) && accepts(entity.value)) {
                        move.outside_page=true;
                        break;
                    }
                }
            } else {
                for (const auto& [entity,_]:state.entities) if (accepts(entity.value)) move.targets.push_back(entity.value);
            }
            if (move.targets.empty() && !move.outside_page && move.reason.empty()) move.reason="当前没有符合条件的目标";
        }
        if (move.reason.empty() && NeedsParameter(rule)!=bool(move.parameter)) move.reason="行动参数已变化";
        if (move.reason.empty() && rule.cost_field_id && !rule.cost_expr.empty() &&
            rule.cost_expr!="$param" && rule.cost_expr!="-$param") {
            const auto cost=world_.rule_bridge->ResolveExpr(rule.cost_expr,{},rule.param_hint);
            if (cost<=0 || IntegerAt(state,role.actor,rule.cost_field_id).value_or(0)<cost)
                move.reason="当前角色的资源不足";
        }
        return move;
    }

    ServiceResult Interaction(const WorldSnapshot& state,const Role& role,const Value& request) const {
        const auto* input=Member(request,"interaction");
        if (!input) return Fail(400,"请选择一个视图交互","invalid_interaction");
        const auto board=Text(*input,"view_id"),name=Text(*input,"id");
        const Perception sight(world_,state,&role);
        const auto boards=ViewsFor(world_,&role,sight);
        const Value* button=nullptr;
        const Value* panel=nullptr;
        const auto rows=[](const Value& value,const char* key)->const Value::Array& {
            static const Value::Array empty;
            const auto* data=Member(value,key);
            const auto* result=data?std::get_if<Value::Array>(&data->data):nullptr;
            return result?*result:empty;
        };
        for (const auto& view:std::get<Value::Array>(boards.data)) if (Text(view,"id")==board)
            for (const auto& component:rows(view,"panels")) for (const auto& binding:rows(component,"interactions"))
                if (Text(binding,"id")==name) {button=&binding;panel=&component;}
        u64 code{};
        if (!button || !panel || !ReadU64Json(*button,"rule_id",code) || !std::in_range<RuleId>(code))
            return Fail(403,"当前角色不能使用这项视图交互","interaction_denied");
        const auto rule_id=static_cast<RuleId>(code);
        const auto* spec=FindRule(world_,rule_id);
        if (!spec) return Fail(409,"交互行动已经改变","role_changed");
        u64 selected{};
        if (Member(*input,"selection")) {
            if (!ReadU64Json(*input,"selection",selected) || !selected || !sight.Entity(selected) || !Active(world_,state,selected))
                return Fail(403,"请选择视图中的可见对象","invalid_selection");
            if (const auto& visible=rows(*panel,"objects");!visible.empty() &&
                std::none_of(visible.begin(),visible.end(),[&](const auto& raw) {
                    u64 id{};
                    return ReadU64Json(Value(Value::Object{{"id",raw}}),"id",id) && id==selected;
                })) return Fail(403,"所选对象不在组件范围内","invalid_selection");
            if (Member(*panel,"category")) {
                const auto label=world_.entity_labels.find(PersistentIdentity{selected});
                if (label==world_.entity_labels.end() || label->second.category!=Text(*panel,"category"))
                    return Fail(403,"该对象不属于组件指定的类别","invalid_selection");
            }
        }
        const auto target_source=Text(*button,"target");
        const auto target=target_source=="actor"?role.actor:target_source=="selection"?selected:0;
        if (target_source=="selection" && !target) return Fail(400,"请先选定行动目标","target_required");
        std::set<u64> requested;
        if (target) requested.insert(target);
        const auto move=Inspect(state,role,rule_id,FirstMatch(state,design_.endings)!=nullptr,sight,target?&requested:nullptr);
        if (!move.rule || !move.reason.empty()) return Fail(409,move.reason.empty()?"当前角色没有这项行动":move.reason,"condition_not_met");
        if (target && (!move.targeted || std::find(move.targets.begin(),move.targets.end(),target)==move.targets.end()))
            return Fail(409,"该行动无法作用于当前选区","forbidden_target");
        Value::Object form{{"rule_id",Value(std::to_string(rule_id))}};
        Value::Array missing;
        if (target) form.emplace_back("target",Value(std::to_string(target)));
        else if (move.targeted) missing.emplace_back("target");
        Value::Object values;
        const auto* inputs=Member(*button,"inputs");
        if (inputs) for (const auto& [key,origin]:std::get<Value::Object>(inputs->data)) {
            const auto from=Text(origin,"source");
            const auto& ports=spec->arguments.ports;
            const auto field=std::find_if(ports.begin(),ports.end(),[&](const auto& p){return p.id==key;});
            const bool single=ports.empty() && key=="parameter" && move.parameter;
            if (!single && field==ports.end()) return Fail(409,"交互引用的行动参数已变化","role_changed");
            const bool integer=single || field->kind=="int";
            const bool numeric=single || field->Numeric();
            if ((from=="selection" || from=="selection_id") && !selected)
                return Fail(400,"请先选定读取对象","selection_required");
            Value raw;
            if (from=="actor" || from=="selection") {
                const auto id=from=="actor"?role.actor:selected;
                u64 property{};
                if (!ReadU64Json(origin,"field",property) || !std::in_range<u32>(property))
                    return Fail(409,"交互引用的属性无效","field_changed");
                const auto fid=static_cast<u32>(property);
                const auto definition=world_.field_defs.find(fid);
                if (definition==world_.field_defs.end() || !sight.Entity(id) ||
                    (definition->second.visibility=="public"?!sight.Field(fid):
                        definition->second.visibility!="affiliated" || role.actor!=id))
                    return Fail(403,"角色无法读取参数 "+key+" 所需的属性","field_hidden");
                const auto stored=state.ReadField(PersistentIdentity{id},fid);
                if (!stored) return Fail(409,"所选对象没有参数 "+key+" 所需的属性","field_missing");
                raw=computation::typed::ToJson(*stored);
            } else if (from=="time") raw=sub_detail::DecI64(state.time);
            else if (from=="actor_id" || from=="selection_id") raw=sub_detail::DecU64(from=="actor_id"?role.actor:selected);
            else if (from=="u" || from=="v") {
                const auto* point=Member(*input,"point");
                double u{},v{};
                const auto& allowed=rows(*panel,"point_layers");
                if (!point || std::none_of(allowed.begin(),allowed.end(),[&](const auto& item){
                        return std::get<std::string>(item.data)==Text(*point,"layer");
                    }) || !sub_detail::ReadF64Json(*point,"u",u) ||
                    !sub_detail::ReadF64Json(*point,"v",v) || u<0 || u>1 || v<0 || v>1)
                    return Fail(400,"请在指定图层选取一个位置","point_required");
                raw=sub_detail::DecF64(from=="u"?u:v);
            } else if (const auto* constant=Member(origin,"value")) raw=*constant;
            else return Fail(409,"交互参数缺少来源 "+key,"invalid_interaction");
            if (numeric) {
                PropertyValue number;
                double scale=1,offset=0;
                if (!computation::typed::FromJson(raw,number) || !number.IsNumeric() ||
                    (Member(origin,"scale") && !sub_detail::ReadF64Json(origin,"scale",scale)) ||
                    (Member(origin,"offset") && !sub_detail::ReadF64Json(origin,"offset",offset)))
                    return Fail(400,"交互参数 "+key+" 需要数值","invalid_parameter");
                const double value=std::fma(computation::typed::Real(number),scale,offset);
                if (!std::isfinite(value) || (integer && std::abs(value)>9007199254740991.))
                    return Fail(400,"结果超出参数 "+key+" 的可表达范围","invalid_parameter");
                raw=integer?sub_detail::DecI64(static_cast<i64>(std::round(value))):sub_detail::DecF64(value);
            }
            if (single) {
                i64 n{};
                if (!sub_detail::ReadI64Json(Value(Value::Object{{"n",raw}}),"n",n) ||
                    n<move.parameter->min || n>move.parameter->max)
                    return Fail(400,"参数超出范围 "+move.parameter->label,"invalid_parameter");
                form.emplace_back("parameters",Value(std::to_string(n)));
            } else {
                PropertyValue converted;
                if (!field->Convert(raw,converted)) return Fail(400,"取值不符合参数要求 "+field->label,"invalid_parameter");
                values.emplace_back(key,computation::typed::ToJson(converted));
            }
        }
        if (!spec->arguments.Empty()) {
            for (const auto& port:spec->arguments.ports) if (!inputs || !Member(*inputs,port.id)) {
                if (port.initial) values.emplace_back(port.id,computation::typed::ToJson(*port.initial));
                else missing.emplace_back(port.id);
            }
            form.emplace_back("parameters",Value(std::move(values)));
        } else if (move.parameter && (!inputs || !Member(*inputs,"parameter"))) missing.emplace_back("parameter");
        const bool complete=missing.empty();
        return {200,Value(Value::Object{{"ok",Value(true)},{"world_key",Value(world_.world_key)},
            {"revision",Value(std::to_string(state.revision))},{"role_id",Value(role.id)},{"action",Value(std::move(form))},
            {"ready",Value(complete)},{"missing",Value(std::move(missing))},{"title",Value(Text(*button,"title"))}}),{},{}};
    }

    ServiceResult Prepare(const WorldSnapshot& before,const Role& role,const Value& args,ActionRequest& request) const {
        u64 rule{},target{};
        if (Member(args,"cancel_action")) {
            u64 id{};
            if (!ReadU64Json(args,"cancel_action",id) || !id || Member(args,"rule_id") || Member(args,"target") || Member(args,"parameters") || Member(args,"action_name") || Member(args,"target_name"))
                return Fail(400,"取消时只需提供正在进行的行动编号","invalid_action");
            const auto item=world_.ActiveRuntime()->GetActiveLongAction(id);
            if (!item || item->request.actor.value!=role.actor ||
                std::find(role.rules.begin(),role.rules.end(),item->request.rule_id)==role.rules.end())
                return Fail(409,"这个角色没有该持续行动","invalid_action");
            const auto* rule_spec=world_.PendingRule(*item);
            if (!rule_spec || !rule_spec->cancellable) return Fail(403,"这项行动不允许中途取消","forbidden");
            request=item->request;
            request.action_id=id;
            request.requested_state=ActionState::CANCELLED;
            return {200,Value("已取消 "+(rule_spec->title.empty() ? rule_spec->name : rule_spec->title)),{},{}};
        }
        const Perception sight(world_,before,&role);
        if (Member(args,"action_name")) {
            const auto name=Text(args,"action_name");
            if (name.empty() || Member(args,"rule_id")) return Fail(400,"请用行动名称或编号选择一项行动");
            for (const auto id:role.rules) {
                const auto* entry=FindRule(world_,id);
                if (!entry || ((entry->title.empty()?entry->name:entry->title)!=name &&
                    (entry->engine_kind!="package" || entry->name!=name))) continue;
                if (rule) return Fail(400,"当前角色有多项同名行动，请使用编号");
                rule=id;
            }
            if (!rule) return Fail(403,"该角色没有这项行动","forbidden");
        } else if (!ReadU64Json(args,"rule_id",rule)) return Fail(400,"请选择行动");
        std::set<u64> requested;
        if (Member(args,"target_name")) {
            const auto name=Text(args,"target_name");
            if (name.empty() || Member(args,"target")) return Fail(400,"请用目标名称或编号选择一个对象");
            for (const auto& [id,label]:world_.entity_labels) {
                if (label.name!=name || !sight.Entity(id.value) || !Active(world_,before,id.value)) continue;
                if (target) return Fail(400,"可见对象有重名，请用编号指定目标");
                target=id.value;
            }
            if (!target) return Fail(403,"此目标不在可见范围","forbidden_target");
        } else if (Member(args,"target") && (!ReadU64Json(args,"target",target) || !target))
            return Fail(400,"需要有效的目标编号","target_required");
        if (target) requested.insert(target);
        const bool named=Member(args,"action_name")!=nullptr;
        const auto move=Inspect(before,role,rule,FirstMatch(before,design_.endings)!=nullptr,sight,
            named && !target?nullptr:&requested);
        if (!move.rule) return Fail(403,"该角色没有这项行动","forbidden");
        if (!move.reason.empty()) return Fail(409,move.reason,"condition_not_met");
        if (move.targeted) {
            if (named && !target && move.targets.size()==1 && !move.outside_page) target=move.targets.front();
            if (!target) return Fail(400,"请选择目标","target_required");
            if (std::find(move.targets.begin(),move.targets.end(),target)==move.targets.end())
                return Fail(403,"这个目标不在该行动允许的范围内","forbidden_target");
        } else if (target) return Fail(400,"该行动不接受目标","unexpected_target");
        std::string parameter;
        if (!move.rule->arguments.Empty()) {
            std::string reason;
            if (!move.rule->arguments.Encode(Member(args,"parameters"),parameter,reason))
                return Fail(400,reason,"invalid_parameter");
        } else if (move.parameter) {
            i64 n{};
            if (named && !Member(args,"parameters") && move.parameter->min==move.parameter->max)
                n=move.parameter->min;
            else if (!sub_detail::ReadI64Json(args,"parameters",n) || n<move.parameter->min || n>move.parameter->max)
                return Fail(400,"请填写允许范围内的"+move.parameter->label,"invalid_parameter");
            parameter=std::to_string(n);
        } else if (Member(args,"parameters")) return Fail(400,"这项行动不接受自定义数值","unexpected_parameter");
        request.address=world_.ActiveRuntime()->GetAddress();
        request.rule_id=rule;
        request.actor=PersistentIdentity{role.actor};
        if (target) request.target=PersistentIdentity{target};
        request.expected_revision=before.revision;
        request.parameters=std::move(parameter);
        return {200,Value(move.rule->Timed() ? "已开始 "+move.title : move.title),{},{}};
    }

    ServiceResult Submit(ActionRequest& request,ActionReceipt& receipt,ServiceResult prepared) const {
        request.request_id=world_.next_action_req_seq++;
        world_.CaptureComputation(request.rule_id,request.action_id);
        if (request.requested_state==ActionState::CANCELLED) {
            receipt=world_.ActiveRuntime()->AdvanceLongAction(request.action_id,ActionState::CANCELLED,std::nullopt,request.request_id);
            if (!receipt.Succeeded() || receipt.state!=ActionState::CANCELLED)
                return Fail(409,receipt.reason.empty() ? "无法返还已预约的资源" : receipt.reason,"action_rejected");
        } else {
            const auto* rule=FindRule(world_,request.rule_id);
            if (!rule) return Fail(409,"所选行动已变化","role_changed");
            if (rule->engine_kind=="package") {
                auto native=request;
                native.parameters=runtime_detail::EncodePackageOpParams(request.parameters);
                receipt=runtime_detail::SubmitSessionAction(world_,native);
            } else receipt=runtime_detail::SubmitSessionAction(world_,request);
            if (!receipt.Succeeded() || receipt.state!=(rule->Timed() ? ActionState::RUNNING : ActionState::COMPLETED))
                return Fail(409,receipt.reason.empty() ? "当前不满足法则条件" : receipt.reason,"action_rejected");
        }
        return prepared;
    }

    ServiceResult Perform(const WorldSnapshot& before,const Role& role,const Value& args,
                          ActionRequest& request,ActionReceipt& receipt) const {
        auto prepared=Prepare(before,role,args,request);
        if (prepared.status!=200) return prepared;
        return Submit(request,receipt,std::move(prepared));
    }

    Value View(const WorldSnapshot& state, const Role* player, const Role* partner, const Role* observer,
               const std::string& player_name,const std::string& summary,const WorldSnapshot* before=nullptr,
               ViewQuery query={}) const {
        const auto* end=FirstMatch(state,design_.endings);
        const auto* scene=end ? nullptr : FirstMatch(state,design_.scenes);
        const Perception sight(world_,state,observer);
        std::optional<Perception> previous_view;
        if (before) previous_view.emplace(world_,*before,observer);
        Value::Array roles,fields,entities,links,scheduled_links,changes;
        for (const auto& role : design_.roles) {
            const auto policy=design_.controls.find(role.actor);
            roles.emplace_back(Value::Object{{"id",Value(role.id)},{"title",Value(role.title)},
                {"control",Value(policy==design_.controls.end()?(role.shared?"shared":"exclusive"):policy->second.mode)},
                {"actor_id",sight.Entity(role.actor) ? Value(std::to_string(role.actor)) : Value{}},{"shared",Value(role.shared)},
                {"player_allowed",Value(role.player_allowed)},{"agent_allowed",Value(role.agent_allowed && !role.autonomy)},{"autonomous",Value(bool(role.autonomy))},
                {"available",Value(Free(role,state))}});
        }
        const auto actor=[&](const Role* role,const std::string& name) {
            if (!role) return Value{};
            const auto id=sight.Entity(role->actor) ? Value(std::to_string(role->actor)) : Value{};
            return Value(Value::Object{{"id",id},{"actor_id",id},
                {"name",Value(name)},{"role_id",Value(role->id)},{"role_title",Value(role->title)}});
        };
        ViewWindow window;
        window.query=std::move(query);
        window.Locate(world_,state,sight,observer?observer->actor:0);
        if (observer && !observer->rules.empty()) {
            const auto bound=49152u/static_cast<u64>(observer->rules.size());
            window.query.limit=(std::min)(window.query.limit,bound);
        }
        if (window.query.rule && observer) {
            const auto move=Inspect(state,*observer,window.query.rule,end!=nullptr,sight);
            if (move.targeted && (!design_.hide_unavailable || move.reason.empty()))
                window.targets.insert(move.targets.begin(),move.targets.end());
        }
        if (const auto& filter=window.query.adjacent;filter && sight.Entity(filter->entity)) {
            if (const auto* graph=state.relations.Get()) for (const auto& [id,fact]:graph->facts) {
                if (RelationModel::Query(*graph,id,state.time).status!=RelationQueryStatus::ACTIVE) continue;
                u64 from{},to{};
                for (const auto& endpoint:fact.spec.endpoints) {
                    if (endpoint.role_id==1) from=endpoint.entity.value;
                    if (endpoint.role_id==2) to=endpoint.entity.value;
                }
                const auto label=RelationLabel(world_,fact);
                if ((!filter->label.empty() && label!=filter->label) || !sight.Link(from,to,label) ||
                    !Active(world_,state,from) || !Active(world_,state,to)) continue;
                if (from==filter->entity && filter->direction!="in") window.neighbors.insert(to);
                if (to==filter->entity && filter->direction!="out") window.neighbors.insert(from);
            }
        }
        std::map<std::vector<u64>,std::string> sets;
        Value::Object target_sets;
        const auto choices=[&](const Role* role) {
            Value::Array list;
            if (role && role==observer) for (const auto id : role->rules) {
                const auto move=Inspect(state,*role,id,end!=nullptr,sight,&window.selected);
                if (!move.rule || (end && id!=design_.restart) || (!end && id==design_.restart)) continue;
                if (design_.hide_unavailable && !move.reason.empty()) continue;
                Value::Object row{{"rule_id",Value(std::to_string(id))},{"title",Value(move.title)},
                    {"description",Value(move.description)},{"reason",Value(move.reason)},{"available",Value(move.reason.empty())},
                    {"requires_target",Value(move.targeted)}};
                if (move.targeted) {
                    const auto [it,added]=sets.try_emplace(move.targets,"set"+std::to_string(sets.size()+1));
                    if (added) {
                        Value::Array ids;
                        for (const auto target:move.targets) ids.emplace_back(std::to_string(target));
                        target_sets.emplace_back(it->second,Value(std::move(ids)));
                    }
                    row.emplace_back("target_set",Value(it->second));
                    row.emplace_back("more_targets",Value(move.outside_page));
                }
                if (move.rule->Timed()) {
                    row.emplace_back("duration",DecI64(move.rule->duration));
                    row.emplace_back("cancellable",Value(move.rule->cancellable));
                    const auto field=world_.field_defs.find(move.rule->cost_field_id);
                    if (field!=world_.field_defs.end() && (field->second.visibility=="affiliated" ||
                        (field->second.visibility=="public" && sight.Field(field->first)))) {
                        row.emplace_back("reserve",Value(Value::Object{
                            {"label",Value(field->second.label.empty() ? field->second.name : field->second.label)},
                            {"amount",Value(move.rule->cost_expr)},{"spent",DecI64(move.rule->spent_at_start)}}));
                    }
                }
                if (!move.rule->arguments.Empty()) row.emplace_back("arguments",move.rule->arguments.Describe());
                if (move.parameter) row.emplace_back("parameter",Value(Value::Object{
                    {"label",Value(move.parameter->label)},{"min",DecI64(move.parameter->min)},{"max",DecI64(move.parameter->max)}}));
                list.emplace_back(std::move(row));
            }
            return Value(std::move(list));
        };
        const bool observing=world_.definition_session && !world_.gameplay;
        const u64 seen=world_.gameplay && observer ? observer->actor : 0;
        std::set<u32> projected;
        // A seat only opens its own affiliated values.
        for (const auto& [id,item] : state.entities) {
            if (!sight.Entity(id.value) || !Active(world_,state,id.value)) continue;
            const auto label=world_.entity_labels.find(id);
            auto name=observing ? "对象 "+std::to_string(id.value) : Name(world_,id.value);
            std::string category=!observing && label!=world_.entity_labels.end() ? label->second.category : "entity";
            if (!observing && population::Generated(item)) {
                name=population::Text(item,population::label_field);
                category=population::Text(item,population::category_field);
            }
            if (observing) {
                for (const auto& [fid,value]:item.fields) {
                    const auto f=world_.field_defs.find(fid);
                    if (f==world_.field_defs.end() || (f->second.visibility!="public" && f->second.visibility!="affiliated")) continue;
                    projected.insert(fid);
                    if (const auto* text=std::get_if<std::string>(&value.StorageValue());text && !text->empty()) {
                        if (fid==package::ObjectMetadata::Name) name=*text;
                        if (fid==package::ObjectMetadata::ClassTag) category=*text;
                    }
                }
            }
            const bool included=window.Select(id.value,name,category,!observing && population::Generated(item),
                item.fields,world_,sight,observing,seen);
            if (!included && !before) continue;
            Value::Object props;
            for (const auto& [fid,value] : item.fields) {
                const auto found=world_.field_defs.find(fid);
                if (found==world_.field_defs.end()) continue;
                const auto& f=found->second;
                if (f.visibility=="public" ? !sight.Field(fid) : !((observing || id.value==seen) && f.visibility=="affiliated")) continue;
                if (!window.query.fields.empty() && !window.query.fields.contains(fid)) continue;
                auto current=ClientValue(value);
                if (before && previous_view->Entity(id.value)) {
                    const auto previous=before->ReadField(id,fid);
                    if (!previous || *previous!=value) {
                        if (!included || changes.size()>=512) {++window.omitted_changes;continue;}
                        changes.emplace_back(Value::Object{{"entity_id",Value(std::to_string(id.value))},{"name",Value(name)},
                            {"field",Value(f.name)},{"before",previous ? ClientValue(*previous) : Value{}},
                            {"after",current},{"unit",Value(f.unit)}});
                    }
                }
                if (included) props.emplace_back(f.name,std::move(current));
            }
            if (!included) continue;
            entities.emplace_back(Value::Object{{"id",Value(std::to_string(id.value))},{"name",Value(name)},
                {"category",Value(std::move(category))},{"generated",Value(!observing && population::Generated(item))},
                {"fields",Value(std::move(props))}});
            if (window.query.space) {
                const auto& [rank,distance]=window.nearby.at(id.value);
                auto& row=std::get<Value::Object>(entities.back().data);
                row.emplace_back("distance",computation::typed::ToJson(PropertyValue(distance)));
                row.emplace_back("rank",sub_detail::DecU64(rank));
            }
        }
        for (const auto& [id,f] : world_.field_defs) {
            if (observing ? projected.contains(id) : ((sight.Field(id) && f.visibility=="public") || (seen && f.visibility=="affiliated")))
                fields.push_back(f.ToValue());
        }
        if (const auto* relations=state.relations.Get()) {
            for (const auto& [rid,fact] : relations->facts) {
                if (!RelationTerm::Open(fact,state.time) || (fact.spec.begin>state.time && !sight.Scheduled())) continue;
                u64 from{},to{};
                for (const auto& ep : fact.spec.endpoints) {
                    if (ep.role_id==1) from=ep.entity.value;
                    if (ep.role_id==2) to=ep.entity.value;
                }
                const auto label=RelationLabel(world_,fact);
                if (!sight.Link(from,to,label) || !Active(world_,state,from) || !Active(world_,state,to)) continue;
                if (!window.Includes(from) && !window.Includes(to)) continue;
                ++window.links;
                if (rid.value<=window.query.link_after) continue;
                if (window.links_sent>=window.query.link_limit) {window.more_links=true;continue;}
                window.next_link=rid.value;++window.links_sent;
                Value::Object edge{{"relation_id",Value(std::to_string(rid.value))},{"from_entity",Value(std::to_string(from))},
                    {"to_entity",Value(std::to_string(to))},{"label",Value(label)}};
                RelationTerm::Describe(edge,fact,state.time,state.relations.Get());
                if (!window.Includes(from)) edge.emplace_back("from_name",Value(Name(world_,from)));
                if (!window.Includes(to)) edge.emplace_back("to_name",Value(Name(world_,to)));
                (fact.spec.begin>state.time?scheduled_links:links).emplace_back(std::move(edge));
            }
        }
        Value::Array outcomes;
        for (const auto& ending:design_.endings) {
            if (std::find(outcomes.begin(),outcomes.end(),Value(ending.outcome))==outcomes.end())
                outcomes.emplace_back(ending.outcome);
        }
        const auto program=world_.LayerProgram();
        const auto visible=sight.Layers(world_);
        return Value(Value::Object{{"ok",Value(true)},{"layers",program ? computation::Layers(*program,&visible) : Value(Value::Array{})},
            {"kind",Value(observing || !world_.gameplay ? "observer" : "blueprint")},{"world_key",Value(world_.world_key)},
            {"title",Value(world_.title)},{"description",Value(world_.summary)},{"objective",Value(design_.objective)},
            {"revision",Value(std::to_string(state.revision))},{"world_time",DecI64(state.time)},
            {"surfaces",presentation::Surfaces(world_.native_extensions)},{"application",ApplicationFor(world_,observer,sight)},{"views",ViewsFor(world_,observer,sight)},{"feedback",FeedbackFor(world_,observer,sight)},{"directives",RoleGoals(state,observer,sight,world_)},
            {"has_directives",Value(observer && observer->agent_allowed && !observer->directives.empty())},
            {"observer_role",Value(observer?observer->id:"")},
            {"relation_scope",Value(observer && observer->vision ? observer->vision->links : "self")},
            {"relation_filter",Value(observer && observer->vision ? observer->vision->label : "")},
            {"relation_fields",world_.relation_types.contains(1) && (!observer || !observer->vision || observer->vision->links!="none") ?
                RelationField::Write(world_.relation_types.at(1).attributes) : Value(Value::Array{})},
            {"scheduled_visible",Value(sight.Scheduled())},{"scheduled_relations",Value(std::move(scheduled_links))},
            {"pending",observer ? runtime_detail::PendingActions(world_,observer->actor,&observer->rules,&sight) : Value(Value::Array{})},
            {"clock_blocked",Value(!world_.clock_error.empty())},{"local_times",world_.LocalTimes(state.time)},
            {"player",actor(player,player_name)},{"companion",actor(partner,"队友 · "+player_name)},
            {"cognition",observer && (observer->remember_actions || !observer->observed_fields.empty()) ?
                Recall(world_,*observer,state.time) : Value{}},
            {"outcomes",Value(std::move(outcomes))},{"roles",Value(std::move(roles))},{"choices",choices(player)},{"companion_choices",choices(partner)},
            {"scene",scene ? Value(Value::Object{{"title",Value(scene->title)},{"text",Value(scene->text)}}) : Value{}},
            {"ending",end ? Value(Value::Object{{"outcome",Value(end->outcome)},{"title",Value(end->title)}}) : Value{}},
            {"target_sets",Value(std::move(target_sets))},{"window",window.Describe()},
            {"entities",Value(std::move(entities))},{"fields",Value(std::move(fields))},{"relations",Value(std::move(links))},
            {"summary",Value(summary)},{"changes",Value(std::move(changes))}});
    }
private:
    RuntimeWorld& world_;
    const Definition observation_{};
    const Definition& design_;
};

class SharedDecision {
    using Seat=RuntimeWorld::Seat;
    RuntimeWorld& world_;
    const Game& game_;
    const WorldSnapshot& state_;
    Seat seat_;
    bool delegated_;
    std::map<std::string,std::set<bool>> eligible_;

    const Arbitration* Policy(const Role* role) const {
        if (!role || !world_.gameplay) return nullptr;
        const auto it=world_.gameplay->controls.find(role->actor);
        return it==world_.gameplay->controls.end()?nullptr:&it->second;
    }

    std::string Leader(const Arbitration& rule,const Role& role,RuleId step) const {
        if (!rule.Includes(step) || rule.mode=="quorum") return {};
        std::size_t start=0;
        if (rule.mode=="turns") {
            const auto previous=world_.last_turn.find(role.actor);
            if (previous!=world_.last_turn.end()) {
                const auto last=std::find(rule.order.begin(),rule.order.end(),previous->second);
                if (last!=rule.order.end()) start=static_cast<std::size_t>(last-rule.order.begin())+1;
            }
        }
        for (std::size_t i=0;i<rule.order.size();++i) {
            const auto& name=rule.order[(i+start)%rule.order.size()];
            const auto* current=game_.Find(name);
            if (current && eligible_.contains(name) &&
                std::find(current->rules.begin(),current->rules.end(),step)!=current->rules.end()) return name;
        }
        return {};
    }

    std::string Blocked(const Arbitration& rule,const Role& role,RuleId step) const {
        const auto first=Leader(rule,role,step);
        if (first.empty()) return {};
        if (first!=role.id) return "等待「"+game_.Find(first)->title+"」行动";
        if (rule.prefer.empty()) return {};
        const bool favored=rule.prefer=="companion";
        if (favored==seat_.second || !eligible_.at(first).contains(favored)) return {};
        return favored ? "当前由队友席位优先行动" : "当前由玩家席位优先行动";
    }

    static Value Command(const ActionRequest& request) {
        if (request.requested_state==ActionState::CANCELLED)
            return Value(Value::Object{{"cancel_action",Value(std::to_string(request.action_id))}});
        Value::Object action{{"rule_id",Value(std::to_string(request.rule_id))}};
        if (request.target.IsValid()) action.emplace_back("target",Value(std::to_string(request.target.value)));
        if (!request.parameters.empty()) {
            Value detail;
            if (request.parameters.starts_with("{") && ParseJson(request.parameters,detail)==JsonError::NONE)
                action.emplace_back("parameters",std::move(detail));
            else action.emplace_back("parameters",Value(request.parameters));
        }
        return Value(std::move(action));
    }

    u64 Count(std::string_view id) const {
        return static_cast<u64>(std::count_if(world_.votes.begin(),world_.votes.end(),
            [&](const auto& entry){return entry.second.id==id;}));
    }

public:
    SharedDecision(RuntimeWorld& world,const Game& game,const WorldSnapshot& state,Seat caller,bool delegated,
                   const auto& authorized)
        :world_(world),game_(game),state_(state),seat_(std::move(caller)),delegated_(delegated) {
        if (!world_.gameplay || world_.gameplay->controls.empty()) {
            world_.DropApprovals("revoked");
            return;
        }
        std::map<Seat,bool> active;
        for (const auto& [seat,id]:world_.play_seats) {
            const auto* role=game_.Find(id);
            if (!Policy(role)) continue;
            bool leased=false;
            if (!authorized(seat,leased)) continue;
            eligible_[id].insert(seat.second);
            active.emplace(seat,leased);
        }
        std::erase_if(world_.votes,[&](const auto& entry) {
            const auto& [seat,vote]=entry;
            const auto changed=[&](std::string_view why) {
                world_.FinishApproval(seat,vote,why);
                return true;
            };
            if (vote.ticket && (vote.ticket->revoked || vote.ticket->until<=CompanionPass::Clock::now()))
                return changed("revoked");
            const auto at=active.find(seat);
            if (at==active.end() || at->second!=vote.delegated || world_.play_seats.at(seat)!=vote.role)
                return changed("revoked");
            if (vote.revision!=state_.revision) return changed("expired");
            const auto* role=game_.Find(vote.role);
            const auto* rule=Policy(role);
            if (!rule || rule->mode!="quorum" || role->actor!=vote.actor) return changed("expired");
            return false;
        });
    }

    ServiceResult Prepare(const Role& role,const Value& args,ActionRequest& action) const {
        if (!Member(args,"sign_intent")) return game_.Prepare(state_,role,args,action);
        for (const auto* key:{"rule_id","action_name","target","target_name","parameters","cancel_action","withdraw_intent"})
            if (Member(args,key)) return Fail(400,"会签需要单独指定待签编号");
        const auto id=Text(args,"sign_intent");
        const auto* policy=Policy(&role);
        if (id.empty() || !policy || policy->mode!="quorum") return Fail(400,"请选择当前角色可用的会签");
        const RuntimeWorld::Approval* proposal{};
        for (const auto& [voter,approval]:world_.votes) {
            if (approval.id!=id || approval.actor!=role.actor || approval.revision!=state_.revision) continue;
            if (voter==seat_) return Fail(409,"当前席位已经同意本次行动","already_signed");
            proposal=&approval;
        }
        if (!proposal) return Fail(409,"当前角色没有这份待签行动","vote_changed");
        auto prepared=game_.Prepare(state_,role,proposal->command,action);
        if (prepared.status!=200 || !policy->Includes(action.rule_id) || Command(action)!=proposal->command)
            return Fail(409,"当前角色无法同意这份行动","vote_changed");
        return prepared;
    }

    ServiceResult Agree(const Role& role,const ActionRequest& request) {
        const auto* policy=Policy(&role);
        if (!policy || !policy->Includes(request.rule_id)) return {200,{},{},{}};
        if (const auto reason=Blocked(*policy,role,request.rule_id);!reason.empty()) return Fail(409,reason,"waiting_turn");
        if (policy->mode!="quorum") return {200,{},{},{}};
        const auto command=Command(request);
        const Value fingerprint(Value::Array{Value(world_.world_key),Value(std::to_string(role.actor)),
            Value(std::to_string(state_.revision)),command});
        std::string id;
        if (CanonicalJsonSha256Hex(fingerprint,id)!=JsonError::NONE) return Fail(400,"无法识别待会签的行动");
        const Seat other{seat_.first,!seat_.second};
        if (!policy->separate_seats) {
            const auto neighbor=world_.votes.find(other);
            if (neighbor!=world_.votes.end() && neighbor->second.actor==role.actor)
                return Fail(409,"同一位玩家的两个席位只能提交一份会签，请先撤回另一份","vote_conflict");
        }
        world_.DropApproval(seat_,"superseded");
        world_.votes.insert_or_assign(seat_,RuntimeWorld::Approval{id,role.id,role.actor,state_.revision,command,delegated_});
        const auto count=Count(id);
        if (count>=policy->votes) return {200,{},{},{}};
        return {202,Value(id),"等待会签 · "+std::to_string(count)+" / "+std::to_string(policy->votes),"awaiting_votes"};
    }

    bool Withdraw(const std::string& id) {
        const auto it=world_.votes.find(seat_);
        if (it==world_.votes.end() || it->second.id!=id) return false;
        world_.DropApproval(seat_,"withdrawn");
        return true;
    }

    Value Participation(const Role& role,const ActionRequest& request,const ActionReceipt& receipt,
                        const Value* chosen) const {
        const auto* rule=FindRule(world_,request.rule_id);
        const auto* arbitration=Policy(&role);
        const bool shared=arbitration && arbitration->Includes(request.rule_id);
        const auto own=world_.votes.find(seat_);
        const bool quorum=shared && arbitration->mode=="quorum" && own!=world_.votes.end();
        Value::Array signers;
        const auto signer=[&](const Role& who,bool companion,bool takeover,const std::string& directive,u64 cost) {
            Value::Object fields{{"role_id",Value(who.id)},{"title",Value(who.title)},
                {"source",Value(companion?"companion":takeover?"takeover":"player")},
                {"as_agent",Value(companion || takeover)}};
            if (!directive.empty()) fields.emplace_back("directive",Value(directive));
            if (cost) fields.emplace_back("cost",sub_detail::DecU64(cost));
            signers.emplace_back(std::move(fields));
        };
        if (quorum) for (const auto& [seat,item]:world_.votes) {
            if (seat==seat_ || item.id!=own->second.id) continue;
            if (const auto* voter=game_.Find(item.role)) signer(*voter,seat.second,item.delegated,item.directive,item.cost);
        }
        u64 cost{};
        if (chosen) (void)ReadU64Json(*chosen,"cost",cost);
        signer(role,seat_.second,delegated_,chosen?Text(*chosen,"directive"):std::string{},cost);
        Value::Object result{{"role_id",Value(role.id)},{"title",Value(role.title)},{"signers",Value(std::move(signers))},
            {"source",Value(seat_.second?"companion":delegated_?"takeover":"player")},
            {"control",Value(shared?arbitration->mode:"direct")},
            {"state",Value(runtime_detail::ActionStateName(receipt.state))}};
        if (chosen) for (const auto* field:{"directive","cost","turn","goal_index","evaluated"})
            if (const auto* v=Member(*chosen,field)) result.emplace_back(field,*v);
        if (!rule || request.requested_state==ActionState::CANCELLED) return Value(std::move(result));
        const auto& name=rule->engine_kind=="package" || rule->title.empty()?rule->name:rule->title;
        Value::Object command{{"op",Value("act")},{"action_name",Value(name)}};
        Value::Array missing;
        if (request.target.IsValid()) {
            if (request.target.value>=population::serial_identity) missing.emplace_back("target");
            else command.emplace_back("target",Value(std::to_string(request.target.value)));
        }
        if (!request.parameters.empty()) {
            if (rule->arguments.Empty()) command.emplace_back("parameters",Value(request.parameters));
            else {
                Value parameters;
                if (ParseJson(request.parameters,parameters)!=JsonError::NONE ||
                    !std::holds_alternative<Value::Object>(parameters.data)) return Value(std::move(result));
                auto& fields=std::get<Value::Object>(parameters.data);
                std::erase_if(fields,[&](const auto& field) {
                    if (!std::holds_alternative<std::string>(field.second.data)) return false;
                    missing.emplace_back("parameters."+field.first);
                    return true;
                });
                command.emplace_back("parameters",std::move(parameters));
            }
        }
        result.emplace_back("action",Value(std::move(command)));
        result.emplace_back("missing",Value(std::move(missing)));
        return Value(std::move(result));
    }

    void Applied(const Role& role,RuleId step,bool success,const ActionReceipt* receipt=nullptr) {
        const auto* rule=Policy(&role);
        const auto current=world_.votes.find(seat_);
        const bool signed_command=rule && rule->mode=="quorum" && rule->Includes(step) && current!=world_.votes.end();
        const std::string subject=signed_command?current->second.id:std::string{};
        if (!success) {
            if (!signed_command) return;
            std::erase_if(world_.votes,[&](const auto& entry) {
                if (entry.second.id!=subject) return false;
                world_.FinishApproval(entry.first,entry.second,"rejected");
                return true;
            });
            return;
        }
        for (const auto& [seat,vote]:world_.votes)
            world_.FinishApproval(seat,vote,"expired",signed_command && subject==vote.id?receipt:nullptr);
        world_.votes.clear();
        if (rule && rule->mode=="turns" && rule->Includes(step))
            world_.last_turn.insert_or_assign(role.actor,role.id);
    }

    void Describe(Value& view,const Role* role) const {
        const auto* control=Policy(role);
        if (!control) return;
        Value::Object decision{{"mode",Value(control->mode)},{"companion",Value(seat_.second)},
            {"role_id",Value(role->id)}};
        if (control->mode=="quorum") {
            decision.emplace_back("votes",sub_detail::DecU64(control->votes));
            decision.emplace_back("separate_seats",Value(control->separate_seats));
            Value::Array open;
            std::set<std::string> seen;
            const auto own=world_.votes.find(seat_);
            for (const auto& [seat,vote]:world_.votes) {
                (void)seat;
                if (vote.actor!=role->actor || !seen.insert(vote.id).second) continue;
                ActionRequest action;
                if (game_.Prepare(state_,*role,vote.command,action).status!=200) continue;
                const auto* rule=FindRule(world_,action.rule_id);
                if (!rule) continue;
                const auto title=rule->title.empty()?rule->name:rule->title;
                open.emplace_back(Value::Object{{"id",Value(vote.id)},{"action",vote.command},
                    {"title",Value(Member(vote.command,"cancel_action")?"取消 "+title:title)},
                    {"count",sub_detail::DecU64(Count(vote.id))},{"signed",Value(own!=world_.votes.end() && own->second.id==vote.id)}});
            }
            decision.emplace_back("intents",Value(std::move(open)));
        }
        auto& fields=std::get<Value::Object>(view.data);
        for (auto& [key,value]:fields) {
            const bool pending=key=="pending";
            if (!pending && key!=(seat_.second?"companion_choices":"choices")) continue;
            auto* rows=std::get_if<Value::Array>(&value.data);
            if (!rows) continue;
            for (auto& item:*rows) {
                u64 id{};
                if (!ReadU64Json(item,"rule_id",id) || !control->Includes(id)) continue;
                auto& options=std::get<Value::Object>(item.data);
                options.emplace_back("arbitration",Value(control->mode));
                const auto reason=Blocked(*control,*role,id);
                if (reason.empty()) continue;
                options.emplace_back("waiting_turn",Value(reason));
                for (auto& [field,part]:options) {
                    if (field==(pending?"cancellable":"available")) part=Value(false);
                    if (field=="reason") part=Value(reason);
                }
            }
        }
        fields.emplace_back("control",Value(std::move(decision)));
    }
};

using Cell=std::pair<PersistentIdentity,u32>;
using CellValues=std::map<Cell,PropertyValue>;

struct TimedTurn {
    WorldTime start{},due{};
    ActionRequest request;
    std::vector<StateMutation> reservations;
};
using Timetable=std::vector<TimedTurn>;
using Births=std::map<PersistentIdentity,EntityState>;

void Schedule(Timetable& line,TimedTurn task) {
    const auto place=std::upper_bound(line.begin(),line.end(),task.due,
        [](WorldTime time,const TimedTurn& item){return time<item.due;});
    line.insert(place,std::move(task));
}

struct RouteNode {
    std::size_t parent{};
    std::size_t depth{};
    u64 cost{};
    Value command;
    std::shared_ptr<const Value::Array> input_source;
    RuleId cancelled_rule{};
    std::string title;
    WorldTime time{};
    CellValues values;
    Revision revision{};
    std::shared_ptr<const Timetable> active;
    std::shared_ptr<const Births> births;
    u64 next_identity{1};
    bool projected_target{};
    std::shared_ptr<const RelationSection> relations;
    std::string relation_key;
};

using Edge=std::tuple<u64,u64,std::string>;
struct VisibleTerm {
    WorldTime begin{};
    std::optional<WorldTime> until;
    const RelationFact* fact{};
};
using VisibleEdges=std::map<Edge,std::vector<VisibleTerm>>;

struct RelationGoal {
    u64 from{},to{};
    std::string label,stage{"active"};
    bool present{},throughout{};
    u64 remaining{};
    std::optional<Condition> predicate;

    bool Met(const VisibleEdges& edges,const Perception& sight,WorldTime time) const {
        if (!sight.Link(from,to,label)) return false;
        const auto at=edges.find({from,to,label});
        if (at==edges.end()) return !present;
        return std::any_of(at->second.begin(),at->second.end(),[&](const auto& span) {
            if ((stage=="active" && span.begin>time) || (stage=="scheduled" && span.begin<=time)) return false;
            if (predicate) {
                if (!span.fact) return false;
                const auto found=span.fact->spec.attributes.find(predicate->field);
                if (found==span.fact->spec.attributes.end() || !ValueMatches(found->second,*predicate)) return false;
            }
            const auto start=(std::max)(time,span.begin);
            return !span.until || (*span.until>start &&
                static_cast<u64>(*span.until)-static_cast<u64>(start)>=remaining);
        })==present;
    }
};

VisibleEdges ParticipantLinks(const RelationSection& section,WorldTime time,u64 observer,bool scheduled) {
    VisibleEdges result;
    const auto* relations=section.Get();
    if (!relations) return result;
    for (const auto& [_,fact]:relations->facts) {
        if (!RelationTerm::Open(fact,time) || (!scheduled && fact.spec.begin>time)) continue;
        u64 from{},to{};
        for (const auto& ep:fact.spec.endpoints) {
            if (ep.role_id==1) from=ep.entity.value;
            if (ep.role_id==2) to=ep.entity.value;
        }
        if (!from || !to || (observer && from!=observer && to!=observer)) continue;
        const auto note=fact.spec.attributes.find(1);
        if (note==fact.spec.attributes.end()) continue;
        if (const auto* label=std::get_if<std::string>(&note->second.StorageValue()))
            result[{from,to,*label}].push_back({fact.spec.begin,fact.spec.planned_end,&fact});
    }
    return result;
}

std::string LinkSignature(const RelationSection& section,WorldTime time,u64 observer) {
    std::string key;
    auto edges=ParticipantLinks(section,time,observer,true);
    for (auto& [id,terms]:edges) {
        const auto& [from,to,label]=id;
        key+=std::to_string(from)+"/"+std::to_string(to)+"/"+std::to_string(label.size())+"/"+label;
        for (const auto& span:terms) {
            key+="@"+std::to_string(span.begin)+"/"+(span.until?std::to_string(*span.until):"*");
            if (span.fact && span.fact->spec.attributes.size()>1) {
                std::string digest;
                const auto properties=RelationField::Describe(section.Get(),*span.fact);
                (void)CanonicalJsonSha256Hex(Value(properties),digest);
                key+="/"+digest;
            }
        }
        key+=";";
    }
    return Sha256::HashPrefixedHex(key);
}

struct GoalPlanner {
    std::optional<Correspondence> reply;
    RuntimeWorld scene;
    Role role;
    ActionSnapshot state;
    Revision revision{};
    std::map<RuleId,RuleDefinition> actions;
    std::map<RuleId,RuleDefinition> completions;
    std::map<ActionId,RuleDefinition> committed;
    std::map<ActionId,std::string> stoppable;
    std::set<RuleId> allow_cancel;
    Timetable running;
    std::map<RuleId,std::pair<u64,u64>> pending_counts;
    std::map<RuleId,std::vector<i64>> parameters;
    std::map<RuleId,std::vector<std::string>> input_choices;
    std::set<RuleId> missing_inputs;
    std::map<RuleId,u64> costs;
    std::map<RuleId,std::string> cooperation;
    std::map<RuleId,std::string> blocked;
    u64 max_cost{(std::numeric_limits<u64>::max)()};
    bool observation_only{};
    std::vector<Condition> conditions;
    std::vector<RelationGoal> relation_goals;
    std::vector<relational::Request> route_goals;
    std::vector<relational::Route> initial_routes,current_routes;
    std::shared_ptr<const computation::Program> program;
    std::shared_ptr<const chronology::Timeline> timeline;
    GoalBindings bindings;
    std::map<std::pair<u64,u32>,narrative::EpistemicBeliefRecord> remembered;
    std::shared_ptr<const Value::Array> reply_origins;

    void CopyReadings(const RuntimeWorld& world,const Value& goal) {
        const auto* raw=Member(goal,"bindings");
        const auto* sources=raw?std::get_if<Value::Array>(&raw->data):nullptr;
        const auto* beliefs=Beliefs(world,role);
        if (!sources || !beliefs || sources->size()>64) return;
        for (const auto& row:*sources) {
            u64 subject{},field{};
            if (Text(row,"source")!="memory" || !ReadU64Json(row,"subject_id",subject) ||
                !ReadU64Json(row,"field_id",field) || !std::in_range<u32>(field)) continue;
            const auto id=static_cast<u32>(field);
            if (!role.observed_fields.contains(id) || !world.field_defs.contains(id) ||
                world.field_defs.at(id).visibility!="public") continue;
            if (const auto* evidence=beliefs->FindBelief(PersistentIdentity{subject},id))
                remembered.emplace(std::pair{subject,id},*evidence);
        }
    }

    GoalBindings::Input Remembered(const GoalBindings::Term& term) const {
        const auto found=remembered.find({term.subject,term.field});
        if (found==remembered.end()) return {};
        const auto assessment=found->second.Assess(state.time);
        const auto* choice=assessment.selected;
        if (!choice || assessment.opposing || assessment.confidence<term.confidence ||
            (term.basis=="known"?choice->asserted:term.basis!=assessment.Status()) ||
            (!term.channel.empty() && choice->channel!=term.channel) ||
            (role.knowledge && role.knowledge->retain_for &&
                narrative::ObservationAge(state.time,choice->observed)>*role.knowledge->retain_for)) return {};
        GoalBindings::Input input;
        if (choice->claim.IsNumeric()) input.current=computation::typed::Real(choice->claim);
        input.remembered=choice->claim;
        input.origin=Value(Value::Object{{"channel",Value(choice->channel)},{"status",Value(assessment.Status())},
            {"observed_time",DecI64(choice->observed)},{"received_time",DecI64(choice->received)},
            {"revision",Value(std::to_string(choice->source_revision))},
            {"confidence",computation::typed::ToJson(PropertyValue(static_cast<double>(assessment.confidence)))}});
        return input;
    }

    std::vector<computation::Probe> probes;
    std::vector<computation::ProbeFrame> frames;
    std::vector<double> initial_readings,current_readings;
    std::size_t limited_nodes{};
    bool has_guard{};
    bool has_reading_goal{};

    std::vector<RoleMetric> metrics;
    std::vector<RoleMetric::Reading> initial_metrics,current_metrics;

    void ReadMetrics() {
        current_metrics.clear();
        if (metrics.empty()) return;
        // Projected changes can move an entity out of view, change its
        // affiliation or create relations. Use the participant projection
        // again at this boundary before evaluating any aggregate.
        WorldSnapshot visible=state;
        runtime_detail::RestrictParticipantSnapshot(visible,scene,PersistentIdentity{role.actor},&role);
        std::erase_if(visible.entities,[&](const auto& item){return !Active(scene,state,item.first.value);});
        if (auto* graph=visible.relations.Get()) {
            std::erase_if(graph->facts,[&](const auto& row) {
                for (const auto& endpoint:row.second.spec.endpoints)
                    if (!visible.HasEntity(endpoint.entity)) return true;
                return false;
            });
        }
        for (const auto& metric:metrics) {
            const auto include=[&](PersistentIdentity id) {
                if (!metric.generated_only && metric.category.empty()) return true;
                const auto& entity=state.entities.at(id);
                if (population::Generated(entity))
                    return metric.category.empty() || population::Text(entity,population::category_field)==metric.category;
                if (metric.generated_only) return false;
                const auto label=scene.entity_labels.find(id);
                return label!=scene.entity_labels.end() && label->second.category==metric.category;
            };
            current_metrics.emplace_back(metric.criterion.ReadAt(visible,include));
        }
    }

    Value ReportMetrics(bool found) const {
        Value::Array rows;
        for (std::size_t i=0;i<metrics.size();++i) {
            Value::Object row{{"condition",metrics[i].definition}};
            const auto append=[&](const char* prefix,const RoleMetric::Reading& reading) {
                Value::Object cell{{"available",Value(reading.has_value())}};
                if (reading) {
                    cell.emplace_back("value",sub_detail::PropToJson(reading->actual));
                    cell.emplace_back("included",sub_detail::DecU64(reading->included));
                    cell.emplace_back("satisfied",Value(reading->decision.satisfied));
                }
                row.emplace_back(prefix,Value(std::move(cell)));
            };
            append("initial",initial_metrics[i]);
            if (found && i<current_metrics.size()) append("predicted",current_metrics[i]);
            rows.emplace_back(std::move(row));
        }
        return Value(std::move(rows));
    }

    bool ReadRoutes(std::string& error,const std::atomic_bool* cancelled=nullptr) {
        current_routes.clear();
        if (route_goals.empty()) return true;
        const Perception sight(scene,state,&role);
        relational::Network network;
        if (!network.Build(scene,state,&sight,cancelled,error)) return false;
        for (const auto& request:route_goals) {
            relational::Route value;
            if (!network.Find(request,value,error,cancelled)) {current_routes.clear();return false;}
            current_routes.push_back(std::move(value));
        }
        return true;
    }

    bool ReadMeasures(std::string& error) {
        if (probes.empty()) return true;
        current_readings.clear();
        const Perception sight(scene,state,&role);
        if (!program || !computation::VisibleProbes(*program,sight.Layers(scene),probes)) {
            error="量测涉及不可见的对象、坐标或图层";
            return false;
        }
        if (!computation::Observe(*program,state,timeline.get(),probes,current_readings,error,&frames)) {
            current_readings.clear();
            return false;
        }
        return true;
    }

    bool WithinLimits() const {
        if (!has_guard) return true;
        for (std::size_t i=0;i<metrics.size();++i) {
            if (!metrics[i].throughout) continue;
            if (i>=current_metrics.size() || !current_metrics[i] || !current_metrics[i]->decision.satisfied) return false;
        }
        if (std::any_of(relation_goals.begin(),relation_goals.end(),[](const auto& item){return item.throughout;})) {
            const Perception sight(scene,state,&role);
            const auto edges=ParticipantLinks(state.relations,state.time,LinkObserver(),sight.Scheduled());
            for (const auto& c:relation_goals)
                if (c.throughout && !c.Met(edges,sight,state.time)) return false;
        }
        for (std::size_t i=0;i<route_goals.size();++i) {
            const auto& request=route_goals[i];
            if (request.throughout && (i>=current_routes.size() || current_routes[i].reached!=request.present)) return false;
        }
        if (current_readings.size()!=probes.size()) return false;
        for (std::size_t i=0;i<probes.size();++i)
            if (probes[i].throughout && !probes[i].Matches(current_readings[i])) return false;
        return true;
    }

    struct PopulationGoal {
        std::string category;
        u64 minimum{},maximum{(std::numeric_limits<u64>::max)()};
        bool generated_only{};
    };
    std::vector<PopulationGoal> populations;
    std::optional<WorldTime> earliest,latest;
    bool any{};
    std::string outcome;
    u64 max_depth{8},max_evaluations{2048};
    bool sampled{};
    std::size_t evaluated{};
    CellValues initial;
    std::deque<RouteNode> queue;

    u64 LinkObserver() const {
        return role.vision && role.vision->links=="visible" ? 0 : role.actor;
    }

    bool Read(const Value& goal,std::string& error) {
        const auto bad=[&](std::string reason){error=std::move(reason);return false;};
        const auto* fields=std::get_if<Value::Object>(&goal.data);
        if (!fields) return bad("请声明行动目标");
        if (const auto* request=Member(goal,"reply")) {
            if (!reply) return bad("角色没有所选通道的回应行动");
            for (const auto& [name,_]:*fields) if (name!="reply" && name!="bindings" && name!="max_depth" && name!="max_evaluations" &&
                name!="costs" && name!="max_cost") return bad("请单独指定回应目标和本次预算");
            const auto* selected=std::get_if<Value::Object>(&request->data);
            if (!selected) return bad("请指定回复通道");
            for (const auto& [name,_]:*selected) if (name!="channel" && name!="message_id" && name!="parameters")
                return bad("回应只接受通道、可选消息编号和行动参数");
            if (reply->message && !reply->answered && reply->message!=reply->oldest)
                return bad("该通道还有更早的消息尚未回应");
            if (reply->message && !reply->answered && !state.HasEntity(PersistentIdentity{reply->sender}))
                return bad("当前视野中没有消息发送者");
            if (Member(goal,"max_cost") && (!ReadU64Json(goal,"max_cost",max_cost) || max_cost>32000000))
                return bad("行动总成本应在 0 至 32000000 之间");
            if (const auto* prices=Member(goal,"costs")) {
                const auto key=std::to_string(reply->rule);
                u64 cost{};
                if (Member(*prices,key)) {
                    if (!ReadU64Json(*prices,key,cost) || !cost || cost>1000000) return bad("请指定有效回应成本");
                    costs[reply->rule]=cost;
                }
            }
            max_depth=1;
            max_evaluations=1;
            if (observation_only || !reply->message || reply->answered) return true;
            const auto* definition=FindRule(scene,reply->rule);
            if (!definition || !actions.contains(reply->rule) || !UsesTarget(*definition) || !IsImmediateAction(*definition) ||
                NeedsParameter(*definition) || reply->rule==scene.gameplay->restart)
                return bad("本次没有可用的回应行动");
            role.rules={reply->rule};
            if (!bindings.Read(goal,[&](u64 id)->const ActionArguments* {
                    return id==reply->rule?&definition->arguments:nullptr;
                },error)) return false;
            GoalBindings::Candidate chosen;
            if (!bindings.Resolve(reply->rule,definition->arguments,[&](const auto& term){
                    return term.source=="memory"?Remembered(term):GoalBindings::Input{};
                },chosen)) {
                missing_inputs.insert(reply->rule);
                role.rules.clear();
                return true;
            }
            if (!definition->arguments.Empty()) {
                const auto* constants=Member(*request,"parameters");
                Value combined=constants?*constants:Value(Value::Object{});
                auto* entries=std::get_if<Value::Object>(&combined.data);
                if (!entries) return bad("请按名称提供回应参数");
                for (const auto& [name,value]:chosen.values) {
                    if (Member(combined,name)) return bad("回应输入 "+name+" 已从记忆取得，请移除常量");
                    entries->emplace_back(name,computation::typed::ToJson(value));
                }
                std::string encoded;
                if (!definition->arguments.Encode(&combined,encoded,error)) return false;
                input_choices[reply->rule].push_back(std::move(encoded));
                if (!chosen.origins.empty()) reply_origins=std::make_shared<const Value::Array>(std::move(chosen.origins));
            } else if (Member(*request,"parameters")) return bad("此回应行动不接受参数");
            return true;
        }
        for (const auto& [key,_]:*fields)
            if (key!="outcome" && key!="conditions" && key!="max_depth" && key!="max_evaluations" &&
                key!="bindings" && key!="metrics" && key!="readings" && key!="routes" && key!="population" && key!="pending" && key!="allow_cancel" && key!="parameters" && key!="costs" && key!="max_cost" && key!="rules" && key!="relations" && key!="mode" && key!="earliest" && key!="latest") return bad("未识别的目标选项 "+key);
        outcome=Text(goal,"outcome");
        if (Member(goal,"outcome") && outcome!="win" && outcome!="end" && outcome!="lose")
            return bad("请指定作者定义的结局类型");
        if (Member(goal,"conditions") && !GoalConditions(goal,state,scene.field_defs,conditions,error)) return false;
        if (const auto* requested=Member(goal,"metrics")) {
            const auto* list=std::get_if<Value::Array>(&requested->data);
            if (!list || list->empty() || list->size()>16) return bad("请选择 1 至 16 个量度");
            const Perception sight(scene,state,&role);
            std::map<core::u32,std::string> visible;
            for (const auto& [id,field]:scene.field_defs)
                if (field.visibility=="public" && sight.Field(id)) visible.emplace(id,field.kind);
            const auto known=[&](u64 id){return sight.Entity(id) && Active(scene,state,id);};
            for (const auto& spec:*list) {
                auto& metric=metrics.emplace_back();
                if (!metric.Read(spec,visible,known,!role.vision || role.vision->links!="none",
                        role.vision?role.vision->label:std::string{},error)) return false;
                if (metric.throughout) has_guard=true;
                else has_reading_goal=true;
            }
            ReadMetrics();
            initial_metrics=current_metrics;
        }
        if (const auto* readings=Member(goal,"readings")) {
            if (!computation::ReadProbes(*readings,probes,error) || !ReadMeasures(error)) return false;
            initial_readings=current_readings;
            for (const auto& probe:probes) {
                if (probe.throughout) has_guard=true;
                else has_reading_goal=true;
            }
        }
        if (const auto* routes=Member(goal,"routes")) {
            const auto* entries=std::get_if<Value::Array>(&routes->data);
            if (!entries || entries->empty() || entries->size()>16) return bad("请指定 1 至 16 个关系路径目标");
            if (role.vision && role.vision->links=="none") return bad("该角色没有关系视野");
            for (const auto& item:*entries) {
                auto& spec=route_goals.emplace_back();
                if (!spec.Read(item,error)) return false;
                if (role.vision && !role.vision->label.empty() &&
                    ((!spec.label.empty() && spec.label!=role.vision->label) ||
                     (!spec.costs.empty() && (spec.costs.size()!=1 || !spec.costs.contains(role.vision->label)))))
                    return bad("关系路径指定了角色不可见的关系名");
                if (spec.throughout) has_guard=true;
                else has_reading_goal=true;
            }
            if (!ReadRoutes(error)) return false;
            initial_routes=current_routes;
        }
        if (const auto* raw=Member(goal,"population")) {
            const auto* entries=std::get_if<Value::Array>(&raw->data);
            if (!entries || entries->empty() || entries->size()>32) return bad("请指定 1 到 32 项对象数量目标");
            for (const auto& item:*entries) {
                auto& spec=populations.emplace_back();
                spec.category=Text(item,"category");
                if (spec.category.empty() || !ValidUtf8(spec.category,96) || (!Member(item,"min") && !Member(item,"max")) ||
                    (Member(item,"min") && !ReadU64Json(item,"min",spec.minimum)) ||
                    (Member(item,"max") && !ReadU64Json(item,"max",spec.maximum)) ||
                    (Member(item,"generated_only") && !common_detail::ReadBool(item,"generated_only",spec.generated_only)) ||
                    spec.minimum>spec.maximum)
                    return bad("对象数量目标需要指定类别和有效数量范围");
            }
        }
        if (const auto* raw=Member(goal,"relations")) {
            const auto* entries=std::get_if<Value::Array>(&raw->data);
            if (!entries || entries->empty() || entries->size()>32) return bad("请指定 1 至 32 个关系目标");
            const Perception sight(scene,state,&role);
            for (const auto& entry:*entries) {
                auto& condition=relation_goals.emplace_back();
                if (const auto* where=Member(entry,"where")) {
                    const auto* definition=RelationField::Find(state.relations.Get(),{1,1},Text(*where,"attribute"));
                    const auto* wanted=Member(*where,"value");
                    auto& gate=condition.predicate.emplace();
                    gate.op=Text(*where,"op");
                    if (!definition || !wanted || !RelationField::Convert(*wanted,definition->kind,gate.value) ||
                        ((gate.op!="eq" && gate.op!="ne") && (!gate.value.IsNumeric() ||
                            (gate.op!="lt" && gate.op!="lte" && gate.op!="gt" && gate.op!="gte"))))
                        return bad("关系目标的属性名、值或比较方式无效");
                    gate.field=definition->attribute_id;
                }
                if (Member(entry,"stage")) condition.stage=Text(entry,"stage");
                if ((condition.stage!="active" && condition.stage!="scheduled" && condition.stage!="open") ||
                    (condition.stage!="active" && !sight.Scheduled()) ||
                    (Member(entry,"min_remaining") && !ReadU64Json(entry,"min_remaining",condition.remaining)) ||
                    (Member(entry,"throughout") && !common_detail::ReadBool(entry,"throughout",condition.throughout)))
                    return bad("请指定可见的关系阶段、非负期限和约束方式");
                if (condition.throughout) has_guard=true;
                else has_reading_goal=true;
                if (!ReadU64Json(entry,"from",condition.from) || !ReadU64Json(entry,"to",condition.to) ||
                    !state.entities.contains(PersistentIdentity{condition.from}) || !state.entities.contains(PersistentIdentity{condition.to}) ||
                    !common_detail::ReadString(entry,"label",condition.label) || !ValidUtf8(condition.label,96) ||
                    condition.label.find_first_not_of(" \r\n\t")==std::string::npos ||
                    !common_detail::ReadBool(entry,"present",condition.present) ||
                    !sight.Link(condition.from,condition.to,condition.label))
                    return bad("关系目标需要指定本角色可见的起点、终点、关系名和是否存在");
            }
        }
        const auto mode=Text(goal,"mode");
        if (Member(goal,"mode") && mode!="all" && mode!="any") return bad("目标的组合方式应为 all 或 any");
        any=mode=="any";
        if ((Member(goal,"earliest") && !sub_detail::ReadI64Json(goal,"earliest",earliest.emplace())) ||
            (Member(goal,"latest") && !sub_detail::ReadI64Json(goal,"latest",latest.emplace())) ||
            (earliest && latest && *earliest>*latest)) return bad("请指定有效的世界时间区间");
        if (const auto* raw=Member(goal,"pending")) {
            const auto* items=std::get_if<Value::Array>(&raw->data);
            if (!items || items->empty() || items->size()>32) return bad("请指定 1 至 32 个持续行动目标");
            for (const auto& item:*items) {
                u64 id{},lo{},hi{(std::numeric_limits<u64>::max)()};
                if (!ReadU64Json(item,"rule_id",id) || !std::in_range<RuleId>(id) ||
                    !completions.contains(static_cast<RuleId>(id)) || (!Member(item,"min") && !Member(item,"max")) ||
                    (Member(item,"min") && !ReadU64Json(item,"min",lo)) ||
                    (Member(item,"max") && !ReadU64Json(item,"max",hi)) || lo>hi ||
                    !pending_counts.emplace(static_cast<RuleId>(id),std::pair{lo,hi}).second)
                    return bad("持续行动目标需要可见的行动编号和有效数量范围");
            }
        }
        if (!has_reading_goal && outcome.empty() && conditions.empty() && populations.empty() && pending_counts.empty() && !earliest && !latest)
            return bad("请指定可见属性、量测、关系、持续行动、时间或结局目标");
        if (Member(goal,"max_depth") && (!ReadU64Json(goal,"max_depth",max_depth) || !max_depth || max_depth>32))
            return bad("规划深度须为 1 至 32");
        if (Member(goal,"max_evaluations") && (!ReadU64Json(goal,"max_evaluations",max_evaluations) ||
            !max_evaluations || max_evaluations>32768)) return bad("候选行动预算须为 1 至 32768");
        if (observation_only) return true;
        if (Member(goal,"max_cost") && (!ReadU64Json(goal,"max_cost",max_cost) || max_cost>32000000))
            return bad("行动总成本应在 0 至 32000000 之间");
        const auto permit=[&](const Value& value,RuleId& id) {
            const auto* decimal=std::get_if<Decimal>(&value.data);
            const auto* text=decimal?&decimal->text:std::get_if<std::string>(&value.data);
            u64 n{};
            if (!text || !ParseJsonInteger(*text,n) || !std::in_range<RuleId>(n) ||
                !actions.contains(static_cast<RuleId>(n))) return false;
            id=static_cast<RuleId>(n);
            return true;
        };
        if (const auto* rules=Member(goal,"rules")) {
            const auto* ids=std::get_if<Value::Array>(&rules->data);
            if (!ids || ids->empty()) return bad("请选择可用的行动范围");
            std::vector<RuleId> allowed;
            for (const auto& item:*ids) {
                RuleId id{};
                if (!permit(item,id) || std::find(allowed.begin(),allowed.end(),id)!=allowed.end())
                    return bad("行动范围包含未开放或重复的行动");
                allowed.push_back(id);
            }
            role.rules=std::move(allowed);
        }
        if (const auto* permissions=Member(goal,"allow_cancel")) {
            const auto* ids=std::get_if<Value::Array>(&permissions->data);
            if (!ids || ids->empty()) return bad("请选择允许主动取消的持续行动");
            for (const auto& entry:*ids) {
                u64 id{};
                if (!ReadU64Json(Value(Value::Object{{"id",entry}}),"id",id) || !std::in_range<RuleId>(id) ||
                    std::find(role.rules.begin(),role.rules.end(),id)==role.rules.end() ||
                    !completions.contains(static_cast<RuleId>(id)) || !allow_cancel.insert(static_cast<RuleId>(id)).second)
                    return bad("只能允许取消本次规划范围内的持续行动");
            }
        }
        if (!bindings.Read(goal,[&](u64 id)->const ActionArguments* {
            if (std::find(role.rules.begin(),role.rules.end(),id)==role.rules.end()) return nullptr;
            const auto spec=std::find_if(scene.rules.begin(),scene.rules.end(),[&](const auto& action){return action.rule_id==id;});
            return spec==scene.rules.end()?nullptr:&spec->arguments;
        },error)) return false;
        if (const auto* price=Member(goal,"costs")) {
            const auto* table=std::get_if<Value::Object>(&price->data);
            if (!table) return bad("请按行动编号设置成本");
            for (const auto& [name,_]:*table) {
                RuleId id{};
                u64 units{};
                if (!permit(Value(name),id) || !ReadU64Json(*price,name,units) || !units || units>1000000)
                    return bad("行动成本需要指定可用的行动编号和 1 至 1000000 的整数");
                costs.emplace(id,units);
            }
        }
        if (const auto* choices=Member(goal,"parameters")) {
            const auto* sets=std::get_if<Value::Object>(&choices->data);
            if (!sets) return bad("请按行动编号指定可选整数参数");
            for (const auto& [key,values]:*sets) {
                RuleId id{};
                const auto* list=std::get_if<Value::Array>(&values.data);
                if (!permit(Value(key),id) || !list || list->empty() || list->size()>256)
                    return bad("需要为可见行动提供 1 至 256 个候选参数");
                const auto definition=std::find_if(scene.rules.begin(),scene.rules.end(),[&](const auto& rule){return rule.rule_id==id;});
                if (definition!=scene.rules.end() && !definition->arguments.Empty()) {
                    auto& alternatives=input_choices[id];
                    for (const auto& item:*list) {
                        std::string data,reason;
                        if (!definition->arguments.Encode(&item,data,reason)) return bad(reason);
                        if (std::find(alternatives.begin(),alternatives.end(),data)==alternatives.end())
                            alternatives.push_back(std::move(data));
                    }
                    continue;
                }
                const auto action=scene.gameplay->actions.find(id);
                if (action==scene.gameplay->actions.end() || !action->second.parameter)
                    return bad("指定的行动不接受参数");
                const auto& spec=*action->second.parameter;
                auto& selected=parameters[id];
                for (const auto& item:*list) {
                    i64 value{};
                    const auto* number=std::get_if<Decimal>(&item.data);
                    const auto* text=std::get_if<std::string>(&item.data);
                    if ((!number && !text) || !ParseJsonInteger(number ? number->text : *text,value) ||
                        value<spec.min || value>spec.max) return bad("参数不在作者允许的范围内");
                    if (std::find(selected.begin(),selected.end(),value)==selected.end()) selected.push_back(value);
                }
            }
        }
        return true;
    }

    std::vector<i64> Domain(const Move& move) {
        if (!move.parameter) return {0};
        if (const auto it=parameters.find(move.rule->rule_id);it!=parameters.end()) return it->second;
        const auto lo=move.parameter->min,hi=move.parameter->max;
        std::vector<i64> domain;
        const auto push=[&](i64 number) {
            if (number>=lo && number<=hi && std::find(domain.begin(),domain.end(),number)==domain.end())
                domain.push_back(number);
        };
        if (static_cast<u64>(hi)-static_cast<u64>(lo)<128u) {
            for (i64 n=lo;;++n) {
                domain.push_back(n);
                if (n==hi) break;
            }
        } else {
            sampled=true;
            for (const auto& condition:conditions) {
                const auto* n=std::get_if<i64>(&condition.value.StorageValue());
                const auto current=IntegerAt(state,condition.entity,condition.field);
                if (!n || !current || *current < -9007199254740991LL || *current>9007199254740991LL) continue;
                const auto target=*n+(condition.op=="gt" ? 1 : condition.op=="lt" ? -1 : 0);
                push(target);
                push(target-*current);
                push(*current-target);
            }
            push(lo);
            push(hi);
            push(0);
            push(1);
            push(-1);
        }
        return domain;
    }

    GoalBindings::Input ReadInput(const GoalBindings::Term& term,const Perception& sight) const {
        if (term.source=="memory") return Remembered(term);
        GoalBindings::Input input;
        const auto slot=term.index;
        if (term.source=="reading") {
            if (slot>=current_readings.size() || slot>=frames.size() || slot>=probes.size()) return {};
            input.current=current_readings[slot];
            input.goal=probes[slot].expected;
            input.frame=&frames[slot];
        } else if (term.source=="metric") {
            if (slot>=current_metrics.size() || slot>=metrics.size() || !current_metrics[slot]) return {};
            const auto& actual=current_metrics[slot]->actual;
            if (!actual.IsNumeric() || !computation::typed::Valid(actual)) return {};
            input.current=computation::typed::Real(actual);
            input.goal=GoalBindings::Number(Member(metrics[slot].definition,"value"));
        } else {
            if (slot>=conditions.size()) return {};
            const auto& goal=conditions[slot];
            if (!sight.Entity(goal.entity) || !Active(scene,state,goal.entity) ||
                (!sight.Field(goal.field) && goal.entity!=role.actor)) return {};
            const auto value=state.ReadField(PersistentIdentity{goal.entity},goal.field);
            if (!value || !value->IsNumeric() || !goal.value.IsNumeric() ||
                !computation::typed::Valid(*value) || !computation::typed::Valid(goal.value)) return {};
            input.current=computation::typed::Real(*value);
            input.goal=computation::typed::Real(goal.value);
        }
        return input;
    }

    std::vector<std::string> Inputs(const Move& move,const Perception& sight,
                                    std::shared_ptr<const Value::Array>& origin) {
        if (move.rule->arguments.Empty()) {
            std::vector<std::string> positional;
            for (const auto value:Domain(move)) positional.push_back(move.parameter?std::to_string(value):"");
            return positional;
        }
        if (const auto found=input_choices.find(move.rule->rule_id);found!=input_choices.end()) {
            if (reply) origin=reply_origins;
            return found->second;
        }
        std::map<std::string,std::vector<PropertyValue>> hints;
        for (const auto& port:move.rule->arguments.ports) if (port.field)
            for (const auto& goal:conditions) if (goal.field==port.field &&
                (port.subject=="target" || (port.entity?port.entity:role.actor)==goal.entity)) {
                if (!port.add) hints[port.id].push_back(goal.value);
                else if (const auto current=state.ReadField(PersistentIdentity{goal.entity},port.field)) {
                    const auto* goal_int=std::get_if<i64>(&goal.value.StorageValue());
                    const auto* initial_int=std::get_if<i64>(&current->StorageValue());
                    const auto* goal_real=std::get_if<double>(&goal.value.StorageValue());
                    const auto* initial_real=std::get_if<double>(&current->StorageValue());
                    if (goal_int && initial_int && computation::typed::Valid(*current) && computation::typed::Valid(goal.value)) {
                        const auto delta=*goal_int-*initial_int;
                        if (computation::typed::Valid(PropertyValue(delta))) hints[port.id].emplace_back(delta);
                    }
                    if (goal_real && initial_real && std::isfinite(*goal_real-*initial_real) &&
                        computation::typed::Valid(PropertyValue(*goal_real-*initial_real))) hints[port.id].emplace_back(*goal_real-*initial_real);
                }
            }
        GoalBindings::Candidate candidate;
        if (!bindings.Resolve(move.rule->rule_id,move.rule->arguments,[&](const auto& term){
            return ReadInput(term,sight);
        },candidate)) {
            missing_inputs.insert(move.rule->rule_id);
            return {};
        }
        if (!candidate.origins.empty()) origin=std::make_shared<const Value::Array>(std::move(candidate.origins));
        auto domain=move.rule->arguments.Domain(hints,sampled,candidate.values);
        if (domain.empty()) missing_inputs.insert(move.rule->rule_id);
        return domain;
    }

    bool Reached(const Game& game,const RouteNode& node) const {
        if (reply) return reply->answered || node.depth!=0;
        if ((earliest && state.time<*earliest) || (latest && state.time>*latest)) return false;
        bool considered=false;
        const auto final=[&](bool matched){considered=true;return any==matched;};
        for (std::size_t i=0;i<metrics.size();++i) {
            if (metrics[i].throughout) continue;
            if (final(i<current_metrics.size() && current_metrics[i] && current_metrics[i]->decision.satisfied)) return any;
        }
        if (!outcome.empty()) {
            const auto* ending=game.FirstMatch(state,scene.gameplay->endings);
            if (final(ending && ending->outcome==outcome)) return any;
        }
        const Perception sight(scene,state,&role);
        for (const auto& c:conditions) if (final(sight.Entity(c.entity) && (sight.Field(c.field) || (role.actor==c.entity && scene.field_defs.at(c.field).visibility=="affiliated")) && Matches(state,c))) return any;
        for (std::size_t i=0;i<probes.size();++i) {
            if (probes[i].throughout) continue;
            if (final(i<current_readings.size() && probes[i].Matches(current_readings[i]))) return any;
        }
        for (std::size_t i=0;i<route_goals.size();++i) {
            const auto& request=route_goals[i];
            if (!request.throughout && final(i<current_routes.size() && current_routes[i].reached==request.present)) return any;
        }
        for (const auto& goal:populations) {
            u64 count{};
            for (const auto& [identity,item]:state.entities) {
                if (!sight.Entity(identity.value) || !Active(scene,state,identity.value)) continue;
                if (population::Generated(item)) {
                    if (population::Text(item,population::category_field)==goal.category) ++count;
                } else if (!goal.generated_only) {
                    const auto found=scene.entity_labels.find(identity);
                    if (found!=scene.entity_labels.end() && found->second.category==goal.category) ++count;
                }
            }
            if (final(count>=goal.minimum && count<=goal.maximum)) return any;
        }
        for (const auto& [id,range]:pending_counts) {
            u64 count{};
            if (node.active) for (const auto& item:*node.active) if (item.request.rule_id==id) ++count;
            if (final(count>=range.first && count<=range.second)) return any;
        }
        if (!relation_goals.empty()) {
            const auto edges=ParticipantLinks(state.relations,state.time,LinkObserver(),sight.Scheduled());
            for (const auto& c:relation_goals)
                if (!c.throughout && final(c.Met(edges,sight,state.time))) return any;
        }
        return !considered || !any;
    }

    std::string Signature(const RouteNode& node) const {
        Value::Array key{DecI64(node.time),Value(node.relation_key),Value(std::to_string(node.next_identity))};
        if (reply) key.emplace_back(node.depth!=0);
        if (node.births) for (const auto& [id,entity]:*node.births) {
            Value::Object properties;
            for (const auto& [field,value]:entity.fields)
                properties.emplace_back(std::to_string(field),computation::typed::ToJson(value));
            key.emplace_back(Value::Array{Value(std::to_string(id.value)),Value(std::move(properties))});
        }
        if (node.active) for (const auto& task:*node.active)
            key.emplace_back(Value::Array{DecI64(task.start),DecI64(task.due),sub_detail::DecU64(task.request.rule_id),
                sub_detail::DecU64(task.request.target.value),Value(task.request.parameters),sub_detail::DecU64(task.request.action_id)});
        for (const auto& [cell,value]:node.values) {
            key.emplace_back(Value::Array{Value(std::to_string(cell.first.value)),sub_detail::DecU64(cell.second),
                computation::typed::ToJson(value)});
        }
        std::string json;
        if (SerializeCanonicalJson(Value(std::move(key)),json)!=JsonError::NONE) return {};
        return Sha256::HashPrefixedHex(json);
    }

    ServiceResult Result(std::size_t index,const char* reason,bool found) const {
        Value::Array moves,missing;
        for (const auto id:missing_inputs) missing.emplace_back(std::to_string(id));
        const auto total=queue[index].cost;
        if (found) {
            while (index) {
                const auto& item=queue[index];
                u64 rule=item.cancelled_rule;
                if (!rule) (void)ReadU64Json(item.command,"rule_id",rule);
                const auto policy=cooperation.find(static_cast<RuleId>(rule));
                moves.emplace_back(Value::Object{{"title",Value(item.title)},{"action",item.command},
                    {"arbitration",Value(policy==cooperation.end()?std::string{}:policy->second)},
                    {"projected_target",Value(item.projected_target)},
                    {"cost",sub_detail::DecU64(item.cost-queue[item.parent].cost)},{"cumulative_cost",sub_detail::DecU64(item.cost)},
                    {"time",DecI64(item.time)}});
                if (item.input_source)
                    std::get<Value::Object>(moves.back().data).emplace_back("bindings",Value(*item.input_source));
                index=item.parent;
            }
            std::reverse(moves.begin(),moves.end());
        }
        Value::Array waiting;
        for (const auto id:role.rules)
            if (const auto at=blocked.find(id);at!=blocked.end())
                waiting.emplace_back(Value::Object{{"rule_id",Value(std::to_string(id))},{"reason",Value(at->second)}});
        Value::Array observed;
        for (std::size_t n=0;n<probes.size();++n) {
            const auto& probe=probes[n];
            Value::Object observation{{"layer",Value(probe.layer)},{"kind",Value(probe.to?"distance":"value")},
                {"initial",computation::typed::ToJson(kernel::PropertyValue(initial_readings[n]))},
                {"throughout",Value(probe.throughout)},{"initial_match",Value(probe.Matches(initial_readings[n]))}};
            if (found && n<current_readings.size()) {
                observation.emplace_back("predicted",computation::typed::ToJson(kernel::PropertyValue(current_readings[n])));
                observation.emplace_back("predicted_match",Value(probe.Matches(current_readings[n])));
            }
            observed.emplace_back(std::move(observation));
        }
        Value::Array paths;
        for (std::size_t n=0;n<route_goals.size();++n) {
            const auto& request=route_goals[n];
            Value::Object path{{"initial",initial_routes[n].Describe(request)},{"throughout",Value(request.throughout)}};
            if (found && n<current_routes.size()) path.emplace_back("predicted",current_routes[n].Describe(request));
            paths.emplace_back(std::move(path));
        }
        return {200,Value(Value::Object{{"routes",Value(std::move(paths))},{"metrics",ReportMetrics(found)},
            {"reachable",Value(found)},{"reason",Value(reason)},{"waiting_for",Value(std::move(waiting))},
            {"readings",Value(std::move(observed))},{"excluded_states",sub_detail::DecU64(limited_nodes)},
            {"condition_mode",Value(any ? "any" : "all")},{"cost",sub_detail::DecU64(total)},
            {"ordering",Value(costs.empty() ? "actions" : "cost_then_actions")},
            {"actions",Value(std::move(moves))},{"evaluated",sub_detail::DecU64(evaluated)},
            {"states",sub_detail::DecU64(queue.size())},{"sampled_parameters",Value(sampled)},{"needs_input",Value(std::move(missing))},
            {"scope",Value("role")},{"role_id",Value(role.id)},
            {"revision",Value(std::to_string(revision))}}),{},{}};
    }

    bool Cancel(const RouteNode& parent,std::size_t slot,RouteNode& next) {
        const auto& turn=parent.active->at(slot);
        const auto id=turn.request.action_id;
        const auto original=committed.find(id);
        const auto fallback=completions.find(turn.request.rule_id);
        const auto* rule=original!=committed.end()?&original->second:
            fallback!=completions.end()?&fallback->second:nullptr;
        if (!rule || !rule->evaluator) return false;
        auto at=state;
        at.request=turn.request;
        at.request.requested_state=ActionState::CANCELLED;
        at.request.expected_revision=state.revision;
        at.started_time=turn.start;
        at.reservations=turn.reservations;
        at.committed_entities.clear();
        for (const auto& other:*parent.active) {
            at.committed_entities.insert(other.request.actor);
            if (other.request.target.IsValid()) at.committed_entities.insert(other.request.target);
            for (const auto& hold:other.reservations) at.committed_entities.insert(hold.entity);
        }
        const auto effect=WorldRuntime::ProjectCancellation(at,rule->evaluator(at));
        if (!effect || effect->time!=state.time || !effect->created.empty() || effect->relations) return false;
        next.revision=effect->revision;
        next.time=effect->time;
        next.next_identity=effect->next_identity;
        next.births=parent.births;
        next.relations=parent.relations;
        next.relation_key=parent.relation_key;
        next.values=parent.values;
        for (const auto& change:effect->values) {
            if (change.operation==MutationOp::REMOVE || !state.ReadField(change.entity,change.field_id)) return false;
            const Cell cell{change.entity,change.field_id};
            const auto baseline=initial.try_emplace(cell,state.entities.at(cell.first).fields.at(cell.second)).first;
            if (baseline->second==change.value) next.values.erase(cell);
            else next.values.insert_or_assign(cell,change.value);
        }
        if (parent.active->size()>1) {
            auto remaining=std::make_shared<Timetable>(*parent.active);
            remaining->erase(remaining->begin()+static_cast<std::ptrdiff_t>(slot));
            next.active=std::move(remaining);
        }
        next.cancelled_rule=turn.request.rule_id;
        next.title="取消 "+stoppable.at(id);
        next.command=Value(Value::Object{{"cancel_action",Value(std::to_string(id))}});
        return true;
    }

    // Use the ordinary rule evaluator on the role's visible boundary. A clock
    // edge may cause several completions. Each observes all earlier effects.
    bool Project(const RouteNode& parent,const HostRuleSpec& spec,RouteNode& next,const std::atomic_bool& cancelled) {
        auto& request=state.request;
        request.action_id=0;
        request.requested_state=spec.Timed() ? ActionState::RUNNING : ActionState::PROPOSED;
        next.projected_target=parent.births && parent.births->contains(request.target);
        const auto commitments=[](ActionSnapshot& at,const std::shared_ptr<const Timetable>& pending,std::size_t start) {
            at.committed_entities.clear();
            if (!pending) return;
            for (std::size_t i=start;i<pending->size();++i) {
                const auto& item=(*pending)[i];
                at.committed_entities.insert(item.request.actor);
                if (item.request.target.IsValid()) at.committed_entities.insert(item.request.target);
                for (const auto& reservation:item.reservations) at.committed_entities.insert(reservation.entity);
            }
        };
        commitments(state,parent.active,0);
        const bool native=spec.engine_kind=="package";
        std::string original_parameters;
        if (native) {
            original_parameters=std::move(request.parameters);
            request.parameters=runtime_detail::EncodePackageOpParams(original_parameters);
        }
        auto evaluation=actions.at(spec.rule_id).evaluator(state);
        if (native) {
            request.parameters=std::move(original_parameters);
            for (const auto& change:evaluation.mutations)
                if (!state.ReadField(change.entity,change.field_id)) return false;
        }
        next.active=parent.active;
        if (spec.Timed()) {
            const auto due=spec.Due(state.time);
            if (!due || evaluation.state!=ActionState::RUNNING) return false;
            auto line=std::make_shared<Timetable>();
            if (parent.active) *line=*parent.active;
            Schedule(*line,TimedTurn{state.time,*due,request,evaluation.reservation_mutations});
            next.active=std::move(line);
            evaluation.mutations.insert(evaluation.mutations.end(),evaluation.reservation_mutations.begin(),
                                        evaluation.reservation_mutations.end());
            evaluation.reservation_mutations.clear();
            evaluation.state=ActionState::COMPLETED;
        }
        auto effect=WorldRuntime::ProjectImmediate(state,evaluation);
        if (!effect || (latest && effect->time>*latest)) return false;
        next.values=parent.values;
        next.relations=parent.relations;
        next.revision=state.revision;
        next.births=parent.births;
        const auto merge=[&](WorldRuntime::ProjectedEffects& change) {
            next.revision=change.revision;
            next.next_identity=change.next_identity;
            std::shared_ptr<Births> modified;
            const auto writable=[&]() -> Births& {
                if (!modified) {
                    modified=next.births?std::make_shared<Births>(*next.births):std::make_shared<Births>();
                    next.births=modified;
                }
                return *modified;
            };
            if (!change.created.empty()) {
                auto& born=writable();
                for (auto& [id,entity]:change.created) {
                    std::erase_if(entity.fields,[&](const auto& entry){
                        if (entry.first==population::present_field || entry.first==population::label_field ||
                            entry.first==population::category_field || entry.first==population::cohort_field ||
                            entry.first==population::dormant_field) return false;
                        const auto f=scene.field_defs.find(entry.first);
                        return f==scene.field_defs.end() || f->second.visibility!="public";
                    });
                    if (!born.emplace(id,std::move(entity)).second) return false;
                }
            }
            next.time=change.time;
            if (change.relations) next.relations=std::make_shared<RelationSection>(std::move(*change.relations));
            for (const auto& mutation:change.values) {
                if (mutation.operation==MutationOp::REMOVE) return false;
                if (next.births && next.births->contains(mutation.entity)) {
                    writable().at(mutation.entity).fields.insert_or_assign(mutation.field_id,mutation.value);
                    continue;
                }
                const Cell cell{mutation.entity,mutation.field_id};
                const auto [original,_]=initial.try_emplace(cell,state.entities.at(cell.first).fields.at(cell.second));
                if (original->second==mutation.value) next.values.erase(cell);
                else next.values.insert_or_assign(cell,mutation.value);
            }
            return true;
        };
        if (!merge(*effect)) return false;
        if (next.active && !next.active->empty() && next.active->front().due<=next.time) {
            ActionSnapshot at=state;
            std::size_t count{};
            for (const auto& item:*next.active) {
                if (item.due>next.time) break;
                if (cancelled.load() || evaluated>=max_evaluations) return false;
                ++evaluated;
                    core::OperationProgress::Report("规划候选行动",evaluated,max_evaluations);
                ++count;
                at.time=next.time;
                at.revision=next.revision;
                at.next_identity=next.next_identity;
                commitments(at,next.active,count);
                if (next.births) for (const auto& [id,entity]:*next.births) at.entities.insert_or_assign(id,entity);
                for (const auto& cell:effect->values) at.entities.at(cell.entity).fields.at(cell.field_id)=cell.value;
                if (effect->relations && next.relations) at.relations=*next.relations;
                at.started_time=item.start;
                at.reservations=item.reservations;
                at.request=item.request;
                if (!at.request.action_id) at.request.action_id=next.revision;
                at.request.requested_state=ActionState::COMPLETED;
                at.request.expected_revision=at.revision;
                const auto captured=committed.find(item.request.action_id);
                const auto rule=completions.find(at.request.rule_id);
                const auto* definition=captured!=committed.end() ? &captured->second :
                    rule!=completions.end() ? &rule->second : nullptr;
                if (!definition) return false;
                effect=WorldRuntime::ProjectImmediate(at,definition->evaluator(at));
                if (!effect || !merge(*effect)) return false;
            }
            if (count==next.active->size()) next.active.reset();
            else next.active=std::make_shared<Timetable>(
                next.active->begin()+static_cast<std::ptrdiff_t>(count),next.active->end());
        }
        next.relation_key=next.relations==parent.relations && next.time==parent.time ? parent.relation_key :
            LinkSignature(next.relations ? *next.relations : state.relations,next.time,LinkObserver());
        return true;
    }

    ServiceResult Run(const Value& goal,const std::atomic_bool& cancelled) {
        std::string error;
        if (!Read(goal,error)) return Fail(400,error,"invalid_goal");
        const Game game(scene);
        auto& root=queue.emplace_back();
        root.time=state.time;
        root.revision=state.revision;
        root.next_identity=state.next_identity;
        if (!running.empty()) root.active=std::make_shared<Timetable>(std::move(running));
        root.relation_key=LinkSignature(state.relations,state.time,LinkObserver());
        if (reply && !reply->message) return Result(0,"waiting_for_condition",false);
        if (!WithinLimits()) return Result(0,"outside_limits",false);
        if (Reached(game,root)) return Result(0,"already_met",true);
        if (observation_only) return Result(0,"not_met",false);
        using Rank=std::tuple<u64,std::size_t,std::size_t>;
        std::priority_queue<Rank,std::vector<Rank>,std::greater<Rank>> pending;
        pending.emplace(0,0,0);
        // A cheaper but longer path may be unable to fit the remaining depth.
        // Retain the non-dominated (cost, depth) alternatives for every state.
        std::map<std::string,std::vector<Rank>> frontier;
        frontier[Signature(root)].emplace_back(0,0,0);
        std::set<std::size_t> superseded;
        bool depth_limited=false,cost_limited=false,turn_limited=false;
        std::size_t retained=0;
        RelationSection base_relations;
        const RouteNode* previous=&root;
        while (!pending.empty()) {
            if (cancelled.load()) return Fail(409,"规划已取消","cancelled");
            const auto index=std::get<2>(pending.top());
            pending.pop();
            if (superseded.erase(index)) continue;
            const auto& node=queue[index];
            for (const auto& [cell,_]:previous->values)
                state.entities.at(cell.first).fields.at(cell.second)=initial.at(cell);
            if (node.births!=previous->births) {
                if (previous->births) for (const auto& [id,_]:*previous->births) state.entities.erase(id);
                if (node.births) state.entities.insert(node.births->begin(),node.births->end());
            }
            state.next_identity=node.next_identity;
            if (node.relations!=previous->relations) {
                if (!previous->relations) base_relations.Swap(state.relations);
                if (node.relations) state.relations=*node.relations;
                else base_relations.Swap(state.relations);
            }
            previous=&node;
            state.time=node.time;
            state.revision=node.revision;
            for (const auto& [cell,value]:node.values)
                state.entities.at(cell.first).fields.at(cell.second)=value;
            if (index && (has_guard || !probes.empty() || !route_goals.empty() || !metrics.empty())) {
                ReadMetrics();
                const bool measured=ReadMeasures(error);
                const bool routed=ReadRoutes(error,&cancelled);
                if (cancelled.load()) return Fail(409,"规划已取消","cancelled");
                if (((!measured || !routed) && has_guard) || !WithinLimits()) {++limited_nodes;continue;}
            }
            if (index && Reached(game,node)) return Result(index,"found",true);
            if (latest && node.time>*latest) continue;
            if (node.depth>=max_depth) {depth_limited=true;continue;}
            if (game.FirstMatch(state,scene.gameplay->endings)) continue;
            if (evaluated>=max_evaluations || retained>262144) continue;
            const auto keep=[&](RouteNode next) {
                auto signature=Signature(next);
                if (signature.empty()) return;
                auto& alternatives=frontier[std::move(signature)];
                if (std::any_of(alternatives.begin(),alternatives.end(),[&](const Rank& route) {
                    return std::get<0>(route)<=next.cost && std::get<1>(route)<=next.depth;
                })) return;
                std::erase_if(alternatives,[&](const Rank& route){
                    if (std::get<0>(route)<next.cost || std::get<1>(route)<next.depth) return false;
                    superseded.insert(std::get<2>(route));
                    return true;
                });
                const Rank rank{next.cost,next.depth,queue.size()};
                alternatives.push_back(rank);
                pending.push(rank);
                retained+=next.values.size()+1;
                if (next.births && next.births!=node.births)
                    for (const auto& [_,entity]:*next.births) retained+=1+entity.fields.size();
                if (next.active && next.active!=node.active) retained+=next.active->size()*2;
                if (next.relations && next.relations!=node.relations && next.relations->Get())
                    retained+=next.relations->Get()->facts.size()*4;
                queue.push_back(std::move(next));
            };
            if (node.active && !allow_cancel.empty()) {
                for (std::size_t i=0;i<node.active->size();++i) {
                    if (cancelled.load()) return Fail(409,"规划已取消","cancelled");
                    if (evaluated>=max_evaluations || retained>262144) break;
                    const auto& next_request=(*node.active)[i].request;
                    const auto id=next_request.rule_id;
                    if (!next_request.action_id || !allow_cancel.contains(id) || !stoppable.contains(next_request.action_id))
                        continue;
                    if (!index && blocked.contains(id)) {turn_limited=true;continue;}
                    const auto cost=costs.contains(id)?costs.at(id):u64{1};
                    if (node.cost>max_cost || cost>max_cost-node.cost) {cost_limited=true;continue;}
                    ++evaluated;
                    RouteNode next;
                    next.parent=index;
                    next.depth=node.depth+1;
                    next.cost=node.cost+cost;
                    if (Cancel(node,i,next)) keep(std::move(next));
                }
            }
            const Perception sight(scene,state,&role);
            for (const auto id:role.rules) {
                if (evaluated>=max_evaluations || retained>262144) break;
                if (!actions.contains(id) || id==scene.gameplay->restart) continue;
                const auto move=game.Inspect(state,role,id,false,sight);
                if (!move.rule || !move.reason.empty()) continue;
                if (index==0 && blocked.contains(id)) {turn_limited=true;continue;}
                const u64 cost=costs.contains(id) ? costs.at(id) : u64{1};
                if (node.cost>max_cost || cost>max_cost-node.cost) {cost_limited=true;continue;}
                std::shared_ptr<const Value::Array> bindings_used;
                const auto domain=Inputs(move,sight,bindings_used);
                const auto targets=move.targeted ? move.targets : std::vector<u64>{0};
                for (const auto target:targets) for (const auto& value:domain) {
                    if (reply && target!=reply->sender) continue;
                    if (cancelled.load()) return Fail(409,"规划已取消","cancelled");
                    if (evaluated>=max_evaluations || retained>262144) break;
                    ++evaluated;
                    core::OperationProgress::Report("规划候选行动",evaluated,max_evaluations);
                    auto& request=state.request;
                    request.address=state.address;
                    request.actor=PersistentIdentity{role.actor};
                    request.target=PersistentIdentity{target};
                    request.rule_id=id;
                    request.expected_revision=state.revision;
                    request.parameters=value;
                    RouteNode next;
                    next.parent=index;
                    next.depth=node.depth+1;
                    next.cost=node.cost+cost;
                    if (!Project(node,*move.rule,next,cancelled)) continue;
                    Value::Object command{{"rule_id",Value(std::to_string(id))}};
                    if (target) command.emplace_back("target",Value(std::to_string(target)));
                    if (!move.rule->arguments.Empty()) {
                        Value data;
                        if (ParseJson(request.parameters,data)!=JsonError::NONE) continue;
                        command.emplace_back("parameters",std::move(data));
                    } else if (move.parameter) command.emplace_back("parameters",Value(request.parameters));
                    next.input_source=bindings_used;
                    next.command=Value(std::move(command));
                    next.title=move.title;
                    keep(std::move(next));
                }
            }
        }
        const auto* reason=evaluated>=max_evaluations || retained>262144 ? "budget_limit" :
            turn_limited ? "waiting_turn" : cost_limited ? "cost_limit" : depth_limited ? "depth_limit" : sampled ? "parameter_limit" : "no_route";
        return Result(0,reason,false);
    }
};

} // namespace

std::string RelationLabel(const RuntimeWorld& world,const RelationFact& fact) {
    if (const auto it=fact.spec.attributes.find(1);it!=fact.spec.attributes.end())
        if (const auto* label=std::get_if<std::string>(&it->second.StorageValue())) return *label;
    const auto type=world.relation_types.find(fact.spec.type.type_id);
    return type==world.relation_types.end() ? "关联" : type->second.label;
}

Perception::Perception(const RuntimeWorld& world,const WorldSnapshot& state,const Role* role)
    :vision_(role && role->vision ? &*role->vision : nullptr), actor_(role ? role->actor : 0),
     unseated_(world.gameplay && !role) {
    if (unseated_ && std::any_of(world.gameplay->roles.begin(),world.gameplay->roles.end(),
            [](const Role& item){return item.vision.has_value();})) {
        closed_=true;
        objects_.emplace();
        return;
    }
    if (!vision_) return;
    const auto& spec=*vision_;
    auto& known=objects_.emplace();
    if (!Active(world,state,actor_)) {closed_=true;return;}
    known.insert(actor_);
    if (spec.scope=="self") return;
    if (spec.scope=="network") {
        const auto* relations=state.relations.Get();
        if (!relations) return;
        std::map<u64,std::vector<u64>> adjacent;
        for (const auto& [id,fact]:relations->facts) {
            if (RelationModel::Query(*relations,id,state.time).status!=RelationQueryStatus::ACTIVE ||
                (!spec.label.empty() && RelationLabel(world,fact)!=spec.label)) continue;
            u64 from{},to{};
            for (const auto& ep:fact.spec.endpoints) {
                if (ep.role_id==1) from=ep.entity.value;
                if (ep.role_id==2) to=ep.entity.value;
            }
            if (!from || !to || !Active(world,state,from) || !Active(world,state,to)) continue;
            if (spec.direction!="in") adjacent[from].push_back(to);
            if (spec.direction!="out") adjacent[to].push_back(from);
        }
        std::vector<u64> front{actor_};
        for (u32 hop=0;hop<spec.hops && !front.empty();++hop) {
            std::vector<u64> next;
            for (const auto id:front) {
                const auto neighbors=adjacent.find(id);
                if (neighbors==adjacent.end()) continue;
                for (const auto peer:neighbors->second) if (known.insert(peer).second) next.push_back(peer);
            }
            front.swap(next);
        }
        return;
    }
    struct Point {double x{},y{},z{};};
    const auto point=[&](u64 id,Point& p) {
        const auto read=[&](u32 field,double& n) {
            const auto raw=state.ReadField(PersistentIdentity{id},field);
            if (!raw) return false;
            const auto& value=raw->StorageValue();
            if (const auto* real=std::get_if<double>(&value)) n=*real;
            else if (const auto* integer=std::get_if<i64>(&value)) n=static_cast<double>(*integer);
            else return false;
            return std::isfinite(n);
        };
        return read(spec.x,p.x) && read(spec.y,p.y) && (!spec.z || read(spec.z,p.z)) &&
            (spec.metric!="sphere" || std::abs(p.y)<=90000.0) &&
            (spec.metric!="poincare" || std::hypot(p.x,p.y)<1.0);
    };
    Point origin;
    if (spec.scope=="range" && !point(actor_,origin)) return;
    const auto distance=[&](const Point& p) {
        if (spec.metric=="sphere") {
            constexpr double radians=std::numbers::pi/180000.0;
            return spec.radius*driver::sphere::Separation(
                {origin.y*radians,std::remainder(origin.x,360000.0)*radians},
                {p.y*radians,std::remainder(p.x,360000.0)*radians});
        }
        if (spec.metric=="torus")
            return std::hypot(std::remainder(p.x-origin.x,spec.width),std::remainder(p.y-origin.y,spec.height));
        if (spec.metric=="poincare") {
            const auto scale=[](const Point& a) {const auto r=std::hypot(a.x,a.y);return (1.0-r)*(1.0+r);};
            return 2*spec.radius*std::asinh(std::hypot(p.x-origin.x,p.y-origin.y)/std::sqrt(scale(p)*scale(origin)));
        }
        return std::hypot(p.x-origin.x,p.y-origin.y,p.z-origin.z);
    };
    for (const auto& [id,_]:state.entities) {
        if (!Active(world,state,id.value)) continue;
        Point other;
        if (spec.scope=="world" || spec.objects.contains(id.value) ||
            (spec.scope=="range" && point(id.value,other) && distance(other)<=spec.distance))
            known.insert(id.value);
    }
}

bool Perception::Scheduled() const noexcept {
    return !unseated_ && !closed_ && vision_ && vision_->links!="none" && vision_->scheduled;
}

bool Perception::Link(u64 from,u64 to,std::string_view label) const noexcept {
    if (unseated_ || !Entity(from) || !Entity(to)) return false;
    if (!vision_) return !actor_ || from==actor_ || to==actor_;
    if (vision_->links=="none" || (!vision_->label.empty() && vision_->label!=label)) return false;
    return vision_->links=="visible" || from==actor_ || to==actor_;
}

computation::LayerAccess Perception::Layers(const RuntimeWorld& world) const {
    computation::LayerAccess access;
    if (closed_) {access.layers.emplace();return access;}
    access.fields=world.PublicFields();
    if (!vision_ || vision_->scope!="world") access.objects=objects_;
    if (vision_) {
        access.layers=vision_->layers;
        std::erase_if(access.fields,[&](u32 id){return !Field(id);});
    }
    return access;
}

void Remember(RuntimeWorld& world,const WorldSnapshot& snapshot,const HostEventAuditRecord& event) {
    if (!world.subsystems || !world.gameplay || !world.UsesRoleActions()) return;
    auto& sub=*world.subsystems;
    const auto books=[&](const Role& role)->narrative::EpistemicBeliefStore& {
        return role.memory_scope.empty() ? sub.actor_beliefs[role.actor] : sub.role_cognition[role.memory_scope].beliefs;
    };
    const auto episodes=[&](const Role& role)->narrative::DynamicAgentMemoryStore& {
        return role.memory_scope.empty() ? sub.actor_memories[role.actor] : sub.role_cognition[role.memory_scope].memories;
    };
    const auto& roles=world.gameplay->roles;
    const auto action=event.action_id && world.ActiveRuntime()?world.ActiveRuntime()->GetAction(event.action_id):std::nullopt;
    std::set<u64> episodic;
    std::set<std::pair<u64,u32>> tracked;
    for (const auto& role:roles) {
        const PersistentIdentity observer{role.actor};
        if (!snapshot.HasEntity(observer) || (!role.remember_actions && role.observed_fields.empty())) continue;
        if (role.knowledge) {
            const auto& policy=*role.knowledge;
            if (role.remember_actions) episodes(role).Retain(snapshot.time,policy.retain_for,static_cast<usize>(policy.max_events));
            if (!role.observed_fields.empty()) books(role).Retain(snapshot.time,policy.retain_for,static_cast<usize>(policy.max_facts));
        }
        const Perception sight(world,snapshot,&role);
        if (!sight.Entity(role.actor)) continue;
        bool answered=false;
        if (role.remember_actions && role.knowledge && action && action->state==ActionState::COMPLETED &&
            event.actor_id==role.actor && event.target_id && action->revision==snapshot.revision &&
            std::any_of(role.knowledge->channels.begin(),role.knowledge->channels.end(),[&](const auto& channel){
                return channel.reply_rule==event.rule_id;
            })) answered=episodes(role).Respond(event.rule_id,event.target_id,snapshot.revision);
        if (!answered && role.remember_actions && event.action_id && event.rule_id!=AuthorMutationRule &&
            event.principal_subject!="world-clock" && (role.actor==event.actor_id || role.actor==event.target_id) &&
            (!role.memory_scope.empty() || episodic.insert(role.actor).second)) {
            narrative::EpisodicMemoryRecord memory;
            memory.memory_id=sub.next_memory_id++;
            memory.timestamp=snapshot.time;
            memory.event_type_id=event.rule_id;
            memory.primary_actor=PersistentIdentity{sight.Entity(event.actor_id) ? event.actor_id : 0};
            memory.summary=event.rule_title;
            if (action) {
                if (action->state==ActionState::RUNNING) memory.summary+=" · 进行中";
                if (action->state==ActionState::CANCELLED) memory.summary+=" · 已取消";
                if (action->state==ActionState::COMPLETED) memory.summary+=" · 完成";
            }
            if (event.target_id && sight.Entity(event.actor_id) && sight.Entity(event.target_id))
                memory.summary+=" · "+Name(world,event.actor_id)+" → "+Name(world,event.target_id);
            (void)episodes(role).InsertMemory(std::move(memory));
        }
        for (const auto field:role.observed_fields) {
            if (!sight.Field(field) || (role.memory_scope.empty() && !tracked.emplace(role.actor,field).second)) continue;
            const auto definition=world.field_defs.find(field);
            if (definition==world.field_defs.end() || definition->second.visibility!="public") continue;
            const auto observe=[&](u64 subject) {
                if (!sight.Entity(subject) || !Active(world,snapshot,subject)) return;
                const auto value=snapshot.ReadField(PersistentIdentity{subject},field);
                if (!value) return;
                narrative::ObservationEvidence evidence;
                evidence.claim=*value;
                evidence.subject_name=Name(world,subject);
                evidence.channel="direct";
                evidence.origin=observer;
                evidence.origin_role=role.id;
                evidence.observed=evidence.received=snapshot.time;
                evidence.source_revision=evidence.received_revision=snapshot.revision;
                if (role.knowledge) {
                    evidence.confidence=role.knowledge->confidence;
                    evidence.decay=role.knowledge->decay;
                    evidence.LimitAge(role.knowledge->valid_for);
                }
                (void)books(role).Record({PersistentIdentity{subject},field},std::move(evidence));
            };
            if (role.knowledge && role.knowledge->on_sight) {
                for (const auto& [id,entity]:snapshot.entities) if (entity.fields.contains(field)) observe(id.value);
            } else {
                for (const auto& change:event.field_changes) if (change.field_id==field) observe(change.entity_id);
            }
        }
    }

    // Every sender uses the same post-action observations. Deliver only after
    // collecting the whole batch so declaration order cannot create a relay.
    if (!action || action->state!=ActionState::COMPLETED || action->revision!=snapshot.revision) return;
    const auto* rule=FindRule(world,event.rule_id);
    if (const auto locked=world.action_terms.find(event.action_id);locked!=world.action_terms.end()) rule=locked->second.get();
    const auto* speech=rule && rule->arguments.communication?&*rule->arguments.communication:nullptr;
    ActionArguments::Values spoken;
    if (speech) {
        std::string issue;
        if (rule->engine_kind=="package") {
            Value parameters;
            if (!package::ModelFrame::Parameters(action->request,parameters) ||
                !rule->arguments.Resolve(&parameters,spoken,issue)) return;
        } else if (!rule->arguments.Decode(action->request.parameters,spoken,issue)) return;
    }
    struct Delivery {const Role* receiver; narrative::BeliefKey key; narrative::ObservationEvidence evidence;};
    std::vector<Delivery> deliveries;
    for (const auto& role:roles) if (role.knowledge && Active(world,snapshot,role.actor)) {
        for (const auto& channel:role.knowledge->channels) {
            if (channel.rule!=event.rule_id || (channel.addressed && event.target_id!=role.actor)) continue;
            const auto* source=world.gameplay->Find(channel.from_role);
            if (!source || source->actor!=event.actor_id || !Active(world,snapshot,source->actor)) continue;
            if (speech) {
                if (speech->targeted!=channel.addressed) continue;
                if (role.remember_actions && !speech->message.empty()) {
                    const auto message=spoken.find(speech->message);
                    const auto* body=message==spoken.end()?nullptr:std::get_if<std::string>(&message->second.StorageValue());
                    if (body && !body->empty()) {
                        narrative::EpisodicMemoryRecord memory;
                        memory.memory_id=sub.next_memory_id++;
                        memory.timestamp=snapshot.time;
                        memory.event_type_id=event.rule_id;
                        memory.primary_actor=PersistentIdentity{source->actor};
                        memory.channel=channel.id;
                        memory.reply_rule=channel.reply_rule;
                        memory.channel_title=channel.title;
                        memory.speaker_role=source->id;
                        memory.revision=snapshot.revision;
                        memory.summary=*body;
                        (void)episodes(role).InsertMemory(std::move(memory));
                    }
                }
                if (!speech->claim.empty() && channel.subject && channel.field && role.observed_fields.contains(channel.field)) {
                    const auto value=spoken.find(speech->claim);
                    const auto definition=world.field_defs.find(channel.field);
                    if (value==spoken.end() || definition==world.field_defs.end() || definition->second.visibility!="public" ||
                        definition->second.kind!=speech->kind) continue;
                    narrative::ObservationEvidence statement;
                    statement.claim=value->second;
                    statement.subject_name=Name(world,channel.subject);
                    statement.origin=statement.speaker=PersistentIdentity{source->actor};
                    statement.origin_role=source->id;
                    statement.channel=channel.id;
                    statement.asserted=true;
                    statement.hops=1;
                    statement.observed=statement.received=snapshot.time;
                    statement.source_revision=statement.received_revision=snapshot.revision;
                    statement.confidence=channel.trust;
                    statement.decay=role.knowledge->decay;
                    statement.LimitAge(role.knowledge->valid_for);
                    deliveries.push_back({&role,{PersistentIdentity{channel.subject},channel.field},std::move(statement)});
                }
                continue;
            }
            const auto* known=books(*source).FindBelief(PersistentIdentity{channel.subject},channel.field);
            if (!known) continue;
            const auto basis=known->Assess(snapshot.time);
            if (!basis.selected || basis.opposing || (!channel.relay && !basis.selected->Direct()) ||
                basis.selected->origin.value==role.actor || basis.selected->hops==(std::numeric_limits<u64>::max)()) continue;
            auto evidence=*basis.selected;
            evidence.channel=channel.id;
            ++evidence.hops;
            evidence.received=snapshot.time;
            evidence.received_revision=snapshot.revision;
            evidence.speaker=PersistentIdentity{source->actor};
            evidence.confidence=basis.confidence*channel.trust;
            evidence.decay=(std::max)(evidence.decay,role.knowledge->decay);
            evidence.LimitAge(role.knowledge->valid_for);
            if (evidence.Active(snapshot.time) && (!role.knowledge->retain_for ||
                narrative::ObservationAge(snapshot.time,evidence.observed)<=*role.knowledge->retain_for))
                deliveries.push_back({&role,known->key,std::move(evidence)});
        }
    }
    for (auto& row:deliveries) (void)books(*row.receiver).Record(row.key,std::move(row.evidence));
}

void NoticeOpening(RuntimeWorld& world) {
    if (!world.gameplay || !world.ActiveRuntime() || !world.subsystems ||
        std::none_of(world.gameplay->roles.begin(),world.gameplay->roles.end(),[](const auto& role) {
            return role.knowledge && role.knowledge->on_sight;
        })) return;
    Remember(world,world.ActiveRuntime()->Snapshot(),HostEventAuditRecord{});
}

namespace {
struct Retrieval {
    u64 subject{},field{},rule{},after{};
    std::size_t limit{32};
    std::optional<WorldTime> since,until;
    std::string status,channel,section;
    bool evidence{};
    std::string anchor;
    [[nodiscard]] bool Contains(WorldTime time) const {
        return (!since || time>=*since) && (!until || time<=*until);
    }
};

Value MemoryView(const RuntimeWorld& world,const Role& role,WorldTime time,const Retrieval& request) {
    Value::Array events,observations;
    const narrative::DynamicAgentMemoryStore* memories=nullptr;
    const auto* beliefs=Beliefs(world,role);
    if (world.subsystems) {
        const auto& data=*world.subsystems;
        if (!role.memory_scope.empty()) {
            if (const auto it=data.role_cognition.find(role.memory_scope);it!=data.role_cognition.end())
                memories=&it->second.memories;
        } else if (const auto it=data.actor_memories.find(role.actor);it!=data.actor_memories.end())
            memories=&it->second;
    }
    bool more=false;
    std::size_t total{};
    if (memories && role.remember_actions && request.section!="observations" &&
        !request.field && request.status.empty()) {
        std::vector<const narrative::EpisodicMemoryRecord*> ordered;
        for (const auto& event:memories->Records()) {
            if (event.timestamp>time || !request.Contains(event.timestamp) ||
                (request.section=="messages" && event.channel.empty()) ||
                (!request.channel.empty() && request.channel!=event.channel) ||
                (request.rule && event.event_type_id!=request.rule) ||
                (request.subject && event.primary_actor.value!=request.subject) ||
                (role.knowledge && role.knowledge->retain_for &&
                    narrative::ObservationAge(time,event.timestamp)>*role.knowledge->retain_for)) continue;
            ordered.push_back(&event);
        }
        std::sort(ordered.begin(),ordered.end(),[](const auto* a,const auto* b){return a->memory_id>b->memory_id;});
        total+=ordered.size();
        for (std::size_t index=static_cast<std::size_t>(request.after);index<ordered.size();++index) {
            if (events.size()>=request.limit) {more=true;break;}
            const auto* event=ordered[index];
            events.emplace_back(Value::Object{{"id",Value(std::to_string(event->memory_id))},
                {"time",DecI64(event->timestamp)},{"summary",Value(event->summary)},
                {"actor_id",Value(std::to_string(event->primary_actor.value))},
                {"rule_id",Value(std::to_string(event->event_type_id))}});
            if (!event->channel.empty()) {
                auto& contact=std::get<Value::Object>(events.back().data);
                contact.emplace_back("channel",Value(event->channel));
                contact.emplace_back("title",Value(event->channel_title));
                contact.emplace_back("from_role",Value(event->speaker_role));
                contact.emplace_back("revision",Value(std::to_string(event->revision)));
                if (event->reply_rule) contact.emplace_back("reply_rule_id",Value(std::to_string(event->reply_rule)));
                if (event->reply_revision) contact.emplace_back("reply_revision",Value(std::to_string(event->reply_revision)));
            }
        }
    }
    const auto real=[](double value){return computation::typed::ToJson(PropertyValue(value));};
    if (beliefs && request.section!="events" && request.section!="messages" && !request.rule && !role.observed_fields.empty()) {
        struct Remembered {
            const narrative::EpistemicBeliefRecord* record;
            narrative::EvidenceAssessment view;
            std::string status;
            u64 revision;
        };
        std::vector<Remembered> ordered;
        for (const auto& [key,record]:beliefs->Records()) {
            if (!std::in_range<u32>(key.predicate_id) || record.last_observed_time>time ||
                (request.subject && key.subject.value!=request.subject) ||
                (request.field && key.predicate_id!=request.field) ||
                !role.observed_fields.contains(static_cast<u32>(key.predicate_id))) continue;
            const auto field=world.field_defs.find(static_cast<u32>(key.predicate_id));
            if (field==world.field_defs.end() || field->second.visibility!="public") continue;
            const auto assessment=record.Assess(time);
            const std::string status=record.sources.empty() && !record.is_debunked ?
                (record.is_direct_observation?"observed":"reported"):assessment.Status();
            if (!request.status.empty() && status!=request.status) continue;
            u64 revision=record.source_fact_id;
            bool matches=request.channel.empty();
            for (const auto& source:record.sources) {
                if (source.received>time) continue;
                revision=(std::max)(source.received_revision,revision);
                if (source.channel==request.channel) matches=true;
            }
            if (!matches || !request.Contains(record.last_observed_time)) continue;
            ordered.push_back({&record,assessment,status,revision});
        }
        std::stable_sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){return a.revision>b.revision;});
        total+=ordered.size();
        for (std::size_t index=static_cast<std::size_t>(request.after);index<ordered.size();++index) {
            if (observations.size()>=request.limit) {more=true;break;}
            const auto& entry=ordered[index];
            const auto* record=entry.record;
            const auto& key=record->key;
            const auto& field=world.field_defs.at(static_cast<u32>(key.predicate_id));
            const auto* chosen=entry.view.selected;
            const auto* latest=chosen?chosen:record->sources.empty()?nullptr:&record->sources.back();
            const auto display=latest && !latest->subject_name.empty()?latest->subject_name:"对象 "+std::to_string(key.subject.value);
            Value::Object item{{"subject_id",Value(std::to_string(key.subject.value))},{"subject",Value(display)},
                {"field",Value(field.name)},{"field_id",Value(std::to_string(key.predicate_id))},
                {"status",Value(entry.status)},{"observed_time",DecI64(chosen?chosen->observed:record->last_observed_time)},
                {"confidence",real(narrative::ComputeDecayedConfidence(*record,time))},
                {"supporting",sub_detail::DecU64(entry.view.supporting)},{"opposing",sub_detail::DecU64(entry.view.opposing)},
                {"revision",Value(std::to_string(chosen?chosen->source_revision:record->source_fact_id))}};
            if (entry.status!="expired" && entry.status!="unknown")
                item.emplace_back("claim",ClientValue(chosen?chosen->claim:record->claim_value));
            if (latest) {
                item.emplace_back("channel",Value(latest->channel));
                if (latest->asserted) item.emplace_back("asserted",Value(true));
                item.emplace_back("received_time",DecI64(latest->received));
                if (latest->valid_through) item.emplace_back("valid_through",DecI64(*latest->valid_through));
            }
            if (request.evidence) {
                Value::Array sources;
                u64 own{};
                for (const auto& source:record->sources)
                    if (source.Direct() && source.received<=time) own=(std::max)(own,source.source_revision);
                for (const auto& source:record->sources) {
                    if (source.received>time) continue;
                    const auto standing=!source.Active(time) ? "expired" : source.source_revision<own ? "superseded" :
                        !chosen?"unknown":source.claim==chosen->claim?"supports":"opposes";
                    Value::Object row{{"channel",Value(source.channel)},{"origin",Value(std::to_string(source.origin.value))},
                        {"origin_role",Value(source.origin_role)},{"direct",Value(source.Direct())},{"asserted",Value(source.asserted)},
                        {"claim",ClientValue(source.claim)},{"standing",Value(standing)},
                        {"confidence",real(source.Strength(time))},{"hops",sub_detail::DecU64(source.hops)},
                        {"observed_time",DecI64(source.observed)},{"received_time",DecI64(source.received)},
                        {"revision",Value(std::to_string(source.source_revision))},
                        {"received_revision",Value(std::to_string(source.received_revision))}};
                    if (source.speaker.IsValid()) row.emplace_back("speaker",Value(std::to_string(source.speaker.value)));
                    if (source.valid_through) row.emplace_back("valid_through",DecI64(*source.valid_through));
                    if (!source.Direct() && role.knowledge) for (const auto& channel:role.knowledge->channels)
                        if (channel.id==source.channel) {row.emplace_back("title",Value(channel.title));break;}
                    sources.emplace_back(std::move(row));
                }
                item.emplace_back("sources",Value(std::move(sources)));
            }
            observations.emplace_back(std::move(item));
        }
    }
    Value::Object result{{"role_id",Value(role.id)},{"memories",Value(std::move(events))},
        {"observations",Value(std::move(observations))},{"total",sub_detail::DecU64(total)},{"more",Value(more)}};
    if (more && !request.anchor.empty()) result.emplace_back("next_cursor",Value(request.anchor+std::to_string(request.after+request.limit)));
    return Value(std::move(result));
}
} // namespace

Value Recall(const RuntimeWorld& world,const Role& role,WorldTime time,std::size_t limit) {
    Retrieval query;
    query.limit=limit;
    return MemoryView(world,role,time,query);
}

ServiceResult Retrieve(const RuntimeWorld& world,const Role& role,const Value& query) {
    const auto invalid=[](){return Fail(400,"请选择记忆类型、对象、属性、行动或时间区间，单页最多 64 条","invalid_recall");};
    const auto* params=std::get_if<Value::Object>(&query.data);
    if (!params || !world.ActiveRuntime()) return invalid();
    Retrieval request;
    request.evidence=true;
    request.section=Text(query,"section");
    request.channel=Text(query,"channel");
    request.status=Text(query,"status");
    u64 limit=request.limit;
    if ((Member(query,"section") && request.section!="events" && request.section!="observations" && request.section!="messages") ||
        (Member(query,"channel") && request.channel.empty()) ||
        (Member(query,"status") && request.status!="observed" && request.status!="reported" && request.status!="asserted" &&
            request.status!="expired" && request.status!="disputed" && request.status!="unknown") ||
        (Member(query,"subject_id") && (!ReadU64Json(query,"subject_id",request.subject) || !request.subject)) ||
        (Member(query,"field_id") && (!ReadU64Json(query,"field_id",request.field) || !request.field)) ||
        (Member(query,"rule_id") && (!ReadU64Json(query,"rule_id",request.rule) || !request.rule)) ||
        (Member(query,"since") && !sub_detail::ReadI64Json(query,"since",request.since.emplace())) ||
        (Member(query,"until") && !sub_detail::ReadI64Json(query,"until",request.until.emplace())) ||
        (request.since && request.until && *request.since>*request.until) ||
        (Member(query,"limit") && (!ReadU64Json(query,"limit",limit) || !limit || limit>64)) ||
        (Member(query,"evidence") && !common_detail::ReadBool(query,"evidence",request.evidence)))
        return invalid();
    request.limit=static_cast<std::size_t>(limit);
    Value::Object filters;
    for (const auto& [key,param]:*params) {
        if (key=="cursor") continue;
        if (key!="section" && key!="status" && key!="channel" && key!="subject_id" && key!="field_id" &&
            key!="rule_id" && key!="since" && key!="until" && key!="limit" && key!="evidence") return invalid();
        filters.emplace_back(key,param);
    }
    const auto revision=std::to_string(world.ActiveRuntime()->GetRevision());
    const auto time=world.ActiveRuntime()->GetWorldTime();
    if (CanonicalJsonSha256Hex(Value(Value::Array{Value(world.world_key),Value(revision),Value(role.id),
        Value(std::to_string(role.actor)),Value(role.memory_scope),Value(std::to_string(world.ActiveRuntime()->GetDefinitionVersion())),
        Value(std::move(filters))}),request.anchor)!=JsonError::NONE) return invalid();
    request.anchor+="/";
    if (Member(query,"cursor")) {
        const auto cursor=Text(query,"cursor");
        if (!cursor.starts_with(request.anchor) || !ParseRevisionU64(std::string_view(cursor).substr(request.anchor.size()),request.after) ||
            !request.after || request.after>(std::numeric_limits<std::size_t>::max)()-request.limit)
            return Fail(409,"角色、记忆筛选条件或世界修订已变化，请重新读取","revision_conflict");
    }
    return {200,Value(Value::Object{{"ok",Value(true)},{"world_key",Value(world.world_key)},{"revision",Value(revision)},
        {"world_time",DecI64(time)},{"cognition",MemoryView(world,role,time,request)}}),{},{}};
}

bool PinReply(const RuntimeWorld& world,const std::string& role_id,Value& goal) {
    const auto* assigned=world.gameplay?world.gameplay->Find(role_id):nullptr;
    if (!assigned || !world.ActiveRuntime()) return false;
    auto* fields=std::get_if<Value::Object>(&goal.data);
    if (!fields) return false;
    for (auto& [name,item]:*fields) if (name=="reply") {
        const auto message=ReplyTo(world,*assigned,item,world.ActiveRuntime()->GetWorldTime());
        if (!message) return false;
        if (message->message && !Member(item,"message_id"))
            std::get<Value::Object>(item.data).emplace_back("message_id",Value(std::to_string(message->message)));
        return true;
    }
    return false;
}

ServiceResult SelectDirective(const Value& visible,std::string_view wanted,u64& evaluations,
                              const std::map<std::string,u64>& costs,DirectiveTurn& chosen,
                              const DirectiveSearch& decide) {
    const auto* duties=std::get_if<Value::Array>(&visible.data);
    if (!duties || wanted.empty() || evaluations>=32768) return Fail(400,"无法选择当前职责","invalid_goal");
    bool eligible=false,failed=false;
    chosen={};
    Value::Array considered;
    ServiceResult outcome{200,{},{},{}};
    const auto finish=[&](ServiceResult response) {
        if (response.status==200)
            std::get<Value::Object>(response.body.data).emplace_back("considered",Value(std::move(considered)));
        return response;
    };
    for (const auto& duty:*duties) {
        if (evaluations>=32768) break;
        const auto id=Text(duty,"id");
        if (wanted!="*" && wanted!=id) continue;
        const auto* initial=Member(duty,"goal");
        if (!initial || !std::holds_alternative<Value::Object>(initial->data))
            return Fail(400,"角色职责缺少目标","invalid_goal");
        eligible=true;
        DirectiveTurn option;
        option.id=id;
        option.title=Text(duty,"title");
        option.goal=*initial;
        u64 local=2048;
        if ((Member(*initial,"max_evaluations") && (!ReadU64Json(*initial,"max_evaluations",local) || !local || local>32768)) ||
            (Member(*initial,"max_cost") && (!ReadU64Json(*initial,"max_cost",option.allowance) || option.allowance>32000000)))
            return Fail(400,"角色职责的决策上限无效","invalid_goal");
        local=(std::min)(local,u64{32768}-evaluations);
        if (const auto spent=costs.find(id);spent!=costs.end())
            option.allowance-=(std::min)(option.allowance,spent->second);
        auto& fields=std::get<Value::Object>(option.goal.data);
        std::erase_if(fields,[](const auto& field){return field.first=="max_evaluations" || field.first=="max_cost";});
        fields.emplace_back("max_evaluations",sub_detail::DecU64(local));
        fields.emplace_back("max_cost",sub_detail::DecU64(option.allowance));
        auto result=decide(option.goal);
        if (result.status!=200) return result;
        const auto reason=Text(result.body,"reason");
        const auto* path=Member(result.body,"actions");
        const auto* actions=path?std::get_if<Value::Array>(&path->data):nullptr;
        u64 used{};
        if (!actions || !ReadU64Json(result.body,"evaluated",used) || used>local)
            return Fail(500,"角色规划没有返回行动或实际用量","invalid_plan");
        evaluations+=used;
        bool skip=false;
        (void)core::common_detail::ReadBool(duty,"skip_blocked",skip);
        considered.emplace_back(Value::Object{{"id",Value(id)},{"title",Value(option.title)},{"reason",Value(reason)},
            {"evaluated",sub_detail::DecU64(used)},{"length",sub_detail::DecU64(actions->size())},
            {"skip_blocked",Value(skip)},{"remaining_cost",sub_detail::DecU64(option.allowance)}});
        if (reason=="already_met" && wanted=="*") continue;
        if (!actions->empty() || !skip || wanted!="*") {
            chosen=std::move(option);
            return finish(std::move(result));
        }
        if (!failed) {
            failed=true;
            chosen=std::move(option);
            outcome=std::move(result);
        }
    }
    if (failed) return finish(std::move(outcome));
    return finish({200,Value(Value::Object{{"reason",Value(eligible?"already_met":"waiting_for_condition")},
        {"actions",Value(Value::Array{})},{"evaluated",sub_detail::DecU64(0)},{"reachable",Value(eligible)}}),{},{}});
}

GoalSearch PrepareSearch(const RuntimeWorld& world,const std::string& role_id,const Value& options,const Value& choices,bool observation_only) {
    if (!world.ActiveRuntime() || !world.gameplay || !world.rule_bridge) return {};
    const auto* assigned=world.gameplay->Find(role_id);
    const auto* visible=std::get_if<Value::Array>(&choices.data);
    if (!assigned || !assigned->agent_allowed || !visible) return {};
    auto search=std::make_shared<GoalPlanner>();
    search->role=*assigned;
    search->CopyReadings(world,options);
    search->program=world.LayerProgram();
    search->timeline=world.Timeline();
    search->observation_only=observation_only;
    auto& scene=search->scene;
    scene.gameplay=world.gameplay;
    scene.entity_labels=world.entity_labels;
    scene.rule_bridge=world.rule_bridge->Clone();
    auto& state=search->state;
    static_cast<WorldSnapshot&>(state)=world.ActiveRuntime()->Snapshot();
    search->revision=state.revision;
    if (const auto* topic=Member(options,"reply")) search->reply=ReplyTo(world,*assigned,*topic,state.time);
    const Perception sight(world,state,assigned);
    for (const auto& [id,field]:world.field_defs)
        if ((field.visibility=="public" && sight.Field(id)) || field.visibility=="affiliated")
            scene.field_defs.emplace(id,field);
    scene.relation_types=world.relation_types;
    std::map<PersistentIdentity,std::string> generated;
    for (const auto& [id,entity]:state.entities) if (sight.Entity(id.value) && population::Generated(entity) &&
        !population::Retired(entity)) generated.emplace(id,population::Text(entity,population::cohort_field));
    runtime_detail::RestrictParticipantSnapshot(state,world,PersistentIdentity{assigned->actor},assigned);
    std::erase_if(state.entities,[&](const auto& item){return !Active(world,state,item.first.value);});
    std::erase_if(scene.entity_labels,[&](const auto& item){return !state.entities.contains(item.first);});
    scene.rule_bridge->entity_labels=scene.entity_labels;
    scene.rule_bridge->fields=scene.field_defs;
    state.next_identity=population::serial_identity;
    for (const auto& [id,cohort]:generated) {
        const auto label=scene.entity_labels.find(id);
        if (label==scene.entity_labels.end() || !state.entities.contains(id)) continue;
        auto& fields=state.entities.at(id).fields;
        fields.emplace(population::label_field,PropertyValue(label->second.name));
        fields.emplace(population::category_field,PropertyValue(label->second.category));
        fields.emplace(population::present_field,PropertyValue(true));
        if (!cohort.empty()) {
            fields.emplace(population::cohort_field,PropertyValue(cohort));
            fields.emplace(population::dormant_field,PropertyValue(false));
        }
        if (id.value>=state.next_identity) state.next_identity=id.value+1;
    }
    if (auto* relations=state.relations.Get())
        std::erase_if(relations->facts,[&](const auto& entry){
            return !RelationTerm::Open(entry.second,state.time) ||
                (entry.second.spec.begin>state.time && !sight.Scheduled());
        });
    if ((observation_only && Member(options,"pending")) || Member(options,"allow_cancel")) {
        for (const auto id:assigned->rules) if (const auto* spec=FindRule(world,id);spec && spec->Timed())
            search->completions.emplace(id,BuildDeclarativeRuleDefinition(*spec,scene.rule_bridge));
    }
    for (const auto& item:world.ActiveRuntime()->ActiveActions()) {
        const auto& req=item.request;
        if (req.actor.value!=assigned->actor || item.state!=ActionState::RUNNING ||
            std::find(assigned->rules.begin(),assigned->rules.end(),req.rule_id)==assigned->rules.end()) continue;
        const auto* source=world.PendingRule(item);
        if (!source) continue;
        const auto end=source->Due(item.started_time);
        if (!end) continue;
        auto action=req;
        action.action_id=item.action_id;
        Schedule(search->running,TimedTurn{item.started_time,*end,std::move(action),item.reservations});
        if (source->cancellable)
            search->stoppable.emplace(item.action_id,source->title.empty()?source->name:source->title);
        if (world.action_terms.contains(item.action_id))
            search->committed.emplace(item.action_id,BuildDeclarativeRuleDefinition(*source,scene.rule_bridge));
        const auto* current=FindRule(world,req.rule_id);
        if (current && !search->completions.contains(req.rule_id))
            search->completions.emplace(req.rule_id,BuildDeclarativeRuleDefinition(*current,scene.rule_bridge));
    }
    for (const auto& option:*visible) {
        u64 rule{};
        if (!ReadU64Json(option,"rule_id",rule) || !std::in_range<RuleId>(rule)) continue;
        const auto* source=FindRule(world,static_cast<RuleId>(rule));
        if (!source || std::find(assigned->rules.begin(),assigned->rules.end(),rule)==assigned->rules.end()) continue;
        if (source->Timed() && !search->completions.contains(source->rule_id))
            search->completions.emplace(source->rule_id,BuildDeclarativeRuleDefinition(*source,scene.rule_bridge));
        if (observation_only) continue;
        const auto arbitration=Text(option,"arbitration");
        if (!arbitration.empty()) search->cooperation.emplace(source->rule_id,arbitration);
        const auto wait=Text(option,"waiting_turn");
        if (!wait.empty()) search->blocked.emplace(source->rule_id,wait);
        scene.rules.push_back(*source);
        if (source->engine_kind=="package") {
            if (!world.ObjectPackage()) return {};
            const auto* owner=world.definition_session->OperationsFor(PersistentIdentity{assigned->actor},state);
            if (!owner) return {};
            const auto found=owner->operations.find(source->rule_id);
            if (found==owner->operations.end()) return {};
            const auto active=world.ActiveRuntime()->ResolveHistoricalRule(source->rule_id,found->second.source);
            if (!active || !active->evaluator) return {};
            search->actions.emplace(source->rule_id,*active);
        } else {
            search->actions.emplace(source->rule_id,BuildDeclarativeRuleDefinition(*source,scene.rule_bridge));
        }
    }
    return [search,options](const std::atomic_bool& cancelled) {return search->Run(options,cancelled);};
}


Value RoleActivity(const RuntimeWorld& world) {
    Value::Array list;
    if (world.gameplay) for (const auto& role:world.gameplay->roles) {
        if (!role.autonomy) continue;
        Value::Object info{{"id",Value(role.id)},{"title",Value(role.title)},
            {"actor_id",Value(std::to_string(role.actor))},{"max_evaluations",sub_detail::DecU64(role.autonomy->budget)}};
        if (const auto at=world.role_activity.find(role.id);at!=world.role_activity.end()) info.emplace_back("last",at->second);
        list.emplace_back(std::move(info));
    }
    return Value(std::move(list));
}

bool RunRoleTurns(RuntimeWorld& world,std::string& error,const std::atomic_bool* cancelled,bool clock_step) {
    if (world.resolving_roles) return true;
    auto signals=std::move(world.role_signals);
    world.role_signals.clear();
    if (!world.gameplay || !world.ActiveRuntime() || (!clock_step && signals.empty())) return true;
    struct Round {
        bool& active;
        explicit Round(bool& flag):active(flag) {active=true;}
        ~Round() {active=false;}
    } round_scope(world.resolving_roles);
    const Game game(world);
    const auto boundary=world.ActiveRuntime()->GetWorldTime();
    const auto timeline=world.Timeline();
    chronology::Moment clock(timeline.get(),boundary);
    const std::atomic_bool uninterrupted{false};
    const auto& stop=cancelled?*cancelled:uninterrupted;
    struct ScheduledRole {
        const Role* role{};
        std::optional<double> priority;
    };
    struct Intention {
        const Role* role{};
        Value action;
        Value::Array considered;
        u64 used{},position{},origin{};
    };
    const auto& scheme=*world.gameplay;
    std::vector<ScheduledRole> ready;
    std::vector<Intention> intents;
    std::map<std::string,const RuntimeWorld::RoleSignal*> triggers;
    std::optional<WorldSnapshot> common;
    if (!signals.empty()) common=world.ActiveRuntime()->Snapshot();
    u64 round{};
    for (const auto& [_,report]:world.role_activity) {
        u64 previous{};
        if (ReadU64Json(report,"round",previous)) round=(std::max)(round,previous);
    }
    if (round==(std::numeric_limits<u64>::max)()) {error="自主行动轮数已用尽";return false;}
    ++round;
    for (const auto& role:scheme.roles) if (role.autonomy) {
        const auto due=role.autonomy->schedule.Matches(clock,boundary);
        if (!due) {error="角色「"+role.title+"」的时钟越界";return false;}
        if (!*due) continue;
        if (common && !role.autonomy->after.empty()) {
            const Perception sight(world,*common,&role);
            for (const auto& event:signals) {
                if (std::any_of(role.autonomy->after.begin(),role.autonomy->after.end(),[&](const auto& rule) {
                    if (rule.rule!=event.rule || rule.phase!=event.phase) return false;
                    if (rule.participant=="self") return role.actor==event.actor;
                    if (rule.participant=="target") return role.actor==event.target;
                    return sight.Entity(event.actor) && (!event.target || sight.Entity(event.target));
                })) {
                    triggers.emplace(role.id,&event);
                    break;
                }
            }
        }
        if (!(clock_step && role.autonomy->on_clock) && !triggers.contains(role.id)) continue;
        auto& item=ready.emplace_back();
        item.role=&role;
        if (scheme.priority_field) {
            const auto value=world.ActiveRuntime()->ReadField(PersistentIdentity{role.actor},scheme.priority_field);
            if (value && value->IsNumeric()) item.priority=computation::typed::Real(*value);
        }
    }
    if (ready.empty()) return true;
    if (scheme.initiative=="rotate") {
        const auto pivot=static_cast<std::ptrdiff_t>((round-1)%ready.size());
        std::rotate(ready.begin(),ready.begin()+pivot,ready.end());
    } else if (scheme.priority_field) {
        std::stable_sort(ready.begin(),ready.end(),[&](const auto& a,const auto& b) {
            if (a.priority.has_value()!=b.priority.has_value()) return a.priority.has_value();
            if (!a.priority) return false;
            return scheme.descending ? *a.priority>*b.priority : *a.priority<*b.priority;
        });
    }

    const auto publish=[&](const Role& role,std::string state,u64 origin,u64 accepted,
                           u64 position,u64 used,Value::Array considered) {
        world.role_activity.insert_or_assign(role.id,Value(Value::Object{
            {"state",Value(std::move(state))},{"world_time",Value(std::to_string(boundary))},
            {"from_revision",Value(std::to_string(origin))},{"settled_from",Value(std::to_string(accepted))},
            {"planning",Value(scheme.common_boundary?"common":"sequential")},{"order",Value(scheme.initiative)},
            {"round",Value(std::to_string(round))},{"position",sub_detail::DecU64(position)},
            {"revision",Value(std::to_string(world.ActiveRuntime()->GetRevision()))},
            {"evaluated",sub_detail::DecU64(used)},{"considered",Value(std::move(considered))}}));
        if (const auto at=triggers.find(role.id);at!=triggers.end()) {
            const auto& event=*at->second;
            auto& record=std::get<Value::Object>(world.role_activity.at(role.id).data);
            record.emplace_back("trigger",Value(Value::Object{{"phase",Value(event.phase)},
                {"rule_id",Value(std::to_string(event.rule))},{"action_id",Value(std::to_string(event.action))},
                {"actor",Value(std::to_string(event.actor))},{"target",Value(std::to_string(event.target))}}));
        }
    };
    const auto resolve=[&](const Role& role,const WorldSnapshot& snapshot,const Value& choice,
                            Value::Object& entry,std::string& state) {
        if (game.FirstMatch(snapshot,scheme.endings)) {state="ended";return true;}
        if (!Active(world,snapshot,role.actor)) {state="retired";return true;}
        ActionRequest action;
        ActionReceipt receipt;
        const auto done=game.Perform(snapshot,role,choice,action,receipt);
        if (done.status!=200) {
            entry.emplace_back("message",Value(done.error));
            state=scheme.common_boundary?"preempted":"rejected";
            return true;
        }
        state=receipt.state==ActionState::RUNNING?"started":receipt.state==ActionState::CANCELLED?"cancelled":"acted";
        entry.emplace_back("action_id",Value(std::to_string(receipt.action_id)));
        PlayerRuntime::RecordSnapshotTransitionLocked(world,snapshot,world.ActiveRuntime()->Snapshot(),receipt.action_id,
            action.rule_id,action.actor,action.target,"world-role/"+role.id,receipt.state==ActionState::RUNNING);
        if (const auto at=world.event_audits.find(receipt.revision);at!=world.event_audits.end() &&
            receipt.revision>snapshot.revision && at->second.action_id==receipt.action_id) {
            Value::Object selection{{"role_id",Value(role.id)},{"title",Value(role.title)},
                {"source",Value("autonomous")},{"control",Value(scheme.common_boundary?"common":"sequential")},
                {"state",Value(runtime_detail::ActionStateName(receipt.state))}};
            for (const auto& [name,value]:entry) {
                if (name=="id") selection.emplace_back("directive",value);
                if (name=="cost" || name=="evaluated") selection.emplace_back(name,value);
            }
            at->second.participation=Value(std::move(selection));
        }
        return runtime_detail::SettleDue(world,error,[&](const WorldSnapshot& start,const WorldSnapshot& end,
                const ActiveLongAction& item,const ActionReceipt& completed) {
            const auto& request=item.request;
            PlayerRuntime::RecordSnapshotTransitionLocked(world,start,end,completed.action_id,request.rule_id,
                request.actor,request.target,"world-clock",false);
        });
    };
    u64 position{};
    for (const auto& scheduled:ready) {
        ++position;
        const auto& role=*scheduled.role;
        if (stop.load()) {error="已取消角色决策";return false;}
        const auto& policy=*role.autonomy;
        const auto before=world.ActiveRuntime()->Snapshot();
        Value::Array considered;
        u64 used{};
        std::string state="idle";
        const auto report=[&] {
            publish(role,state,before.revision,before.revision,position,used,std::move(considered));
        };
        if (!Active(world,before,role.actor)) state="retired";
        else if (game.FirstMatch(before,world.gameplay->endings)) state="ended";
        else if (policy.wait_for_completion) {
            for (const auto& item:world.ActiveRuntime()->ActiveActions())
                if (item.request.actor.value==role.actor && item.state==ActionState::RUNNING) {state="waiting";break;}
        }
        if (state!="idle") {report();continue;}
        const Perception sight(world,before,&role);
        auto duties=RoleGoals(before,&role,sight,world,boundary);
        Value::Array options;
        for (const auto id:role.rules) if (id!=world.gameplay->restart && !world.Advances(id))
            options.emplace_back(Value::Object{{"rule_id",Value(std::to_string(id))}});
        const Value choices(std::move(options));
        for (const auto& duty:std::get<Value::Array>(duties.data)) {
            if (used>=policy.budget) {state="budget_limit";break;}
            bool skip=policy.skip_blocked;
            (void)common_detail::ReadBool(duty,"skip_blocked",skip);
            auto goal=*Member(duty,"goal");
            auto& args=std::get<Value::Object>(goal.data);
            u64 allowance=policy.budget-used;
            u64 local{};
            if (ReadU64Json(goal,"max_evaluations",local)) allowance=(std::min)(allowance,local);
            std::erase_if(args,[](const auto& field){return field.first=="max_evaluations";});
            args.emplace_back("max_evaluations",sub_detail::DecU64(allowance));
            const auto planner=PrepareSearch(world,role.id,goal,choices);
            const auto plan=planner?planner(stop):Fail(409,"角色决策缺少有效的世界或行动");
            if (stop.load()) {error="已取消角色决策";return false;}
            u64 count{};
            (void)ReadU64Json(plan.body,"evaluated",count);
            used+=count;
            const auto reason=plan.status==200 ? Text(plan.body,"reason") : "invalid_goal";
            considered.emplace_back(Value::Object{{"id",Value(Text(duty,"id"))},{"title",Value(Text(duty,"title"))},
                {"reason",Value(reason)},{"evaluated",sub_detail::DecU64(count)}});
            auto& entry=std::get<Value::Object>(considered.back().data);
            if (reason=="already_met") continue;
            if (plan.status!=200) entry.emplace_back("message",Value(plan.error));
            const auto* raw=Member(plan.body,"actions");
            const auto* steps=raw ? std::get_if<Value::Array>(&raw->data):nullptr;
            const auto* first=steps && !steps->empty()?Member(steps->front(),"action"):nullptr;
            if (!first) {
                state=reason;
                if (skip) continue;
                break;
            }
            entry.emplace_back("action",*first);
            entry.emplace_back("length",sub_detail::DecU64(steps->size()));
            for (const auto key:{"title","cost","bindings"}) if (const auto* field=Member(steps->front(),key))
                entry.emplace_back(key==std::string_view("title")?"action_title":key,*field);
            if (scheme.common_boundary) {
                state="proposed";
                intents.push_back(Intention{&role,*first,std::move(considered),used,position,before.revision});
                break;
            }
            if (!resolve(role,before,*first,entry,state)) {report();return false;}
            if (state!="rejected" || !skip) break;
        }
        if (state!="proposed") report();
    }
    // Shared-boundary planning freezes perceptions only. Committing an intent
    // always asks the world again, including target visibility and reservations.
    for (auto& intent:intents) {
        if (stop.load()) {error="已取消角色结算";return false;}
        const auto snapshot=world.ActiveRuntime()->Snapshot();
        auto& entry=std::get<Value::Object>(intent.considered.back().data);
        std::string status;
        const auto ok=resolve(*intent.role,snapshot,intent.action,entry,status);
        publish(*intent.role,std::move(status),intent.origin,snapshot.revision,intent.position,intent.used,std::move(intent.considered));
        if (!ok) return false;
    }
    return true;
}

const Role* ObserverRole(const RuntimeWorld& world,const core::CommonPrincipalRef& principal,bool companion) {
    if (!world.gameplay) return nullptr;
    const auto seat=world.play_seats.find({principal.subject,companion});
    return seat==world.play_seats.end() ? nullptr : world.gameplay->Find(seat->second);
}

kernel::PersistentIdentity Observer(const RuntimeWorld& world, const core::CommonPrincipalRef& principal) {
    const auto* role=ObserverRole(world,principal);
    return role ? kernel::PersistentIdentity{role->actor} : kernel::PersistentIdentity{};
}

} // namespace blueprint_play

void PlayerRuntime::AppendSeatInterestsLocked(core::Value::Object& data,RuntimeWorld& world,
                                               const core::CommonPrincipalRef& principal) {
    using namespace blueprint_play;
    using namespace core;
    if (!world.gameplay || !world.ActiveRuntime()) return;
    const Game game(world);
    const auto state=world.ActiveRuntime()->Snapshot();
    Value::Array seats;
    for (const auto& role:world.gameplay->roles)
        seats.emplace_back(Value::Array{Value(role.id),Value(game.Free(role,state))});
    data.emplace_back("seats",Value(std::move(seats)));
    for (bool companion:{false,true}) {
        const auto* role=game.Seated(principal.subject,companion);
        if (role) data.emplace_back(companion?"companion":"player",Value(role->id));
    }
    const auto* observer=game.Seated(principal.subject,true);
    if (!observer || !world.gameplay->controls.contains(observer->actor)) return;
    const auto allowed=[&](const RuntimeWorld::Seat& entry,bool& leased) {
        const CommonPrincipalRef caller{principal.authority,entry.first};
        leased=!entry.second && PlayerControlledLocked(world,caller);
        return CanAccessHostedWorld(caller,world,"world:query") && CanAccessHostedWorld(caller,world,"world:interact");
    };
    Value::Array rules;
    for (const auto id:observer->rules)
        rules.emplace_back(Value::Object{{"rule_id",Value(std::to_string(id))}});
    Value control(Value::Object{{"companion_choices",Value(std::move(rules))}});
    SharedDecision(world,game,state,{principal.subject,true},false,allowed).Describe(control,observer);
    data.emplace_back("coordination",std::move(control));
}

ServiceResult PlayerRuntime::BlueprintPlayLocked(
    RuntimeWorld& world, const core::CommonPrincipalRef& principal, const core::Value& request,
    bool companion, bool delegated,const core::Value* decision_context) {
    using namespace blueprint_play;
    using namespace kernel;
    using namespace core;
    const bool observing=runtime_detail::IsObserverPackage(world,package_loader_);
    if (principal.authority!=runtime_config_.authority || !principal.subject.starts_with("player:") ||
        principal.subject.size()==7 || !CanAccessHostedWorld(principal,world,"world:query") ||
        (!observing && !CanAccessHostedWorld(principal,world,"world:interact")))
        return Fail(403,"请用有权参与本局的玩家身份进入","forbidden");
    if (!observing && (!world.ActiveRuntime() || !world.UsesRoleActions()))
        return Fail(400,"这个世界没有开放角色行动","unsupported_world");
    const auto op=Text(request,"op");
    if (op!="status" && op!="prepare" && op!="act" && op!="join" && op!="leave") return Fail(400,"未知的参与方式");
    if (!tick_running_.load() || (op!="status" && persistence_failed_.load()))
        return Fail(503,"当前世界暂时无法接收行动","world_unavailable");
    if (observing && (op!="status" || companion || delegated))
        return Fail(403,"这个世界仅开放观察","observer_only");
    ViewQuery selection;
    if (const auto* query=Member(request,"query")) {
        std::string issue;
        if ((op!="status" && op!="act") || !selection.Read(*query,issue))
            return Fail(400,issue.empty()?"角色切换时请清除观察筛选":issue,"invalid_projection");
    }
    for (const auto& [key,_] : std::get<Value::Object>(request.data)) {
        if (key!="world_key" && key!="op" && key!="role_id" && key!="expected_revision" && key!="query" &&
            !(op=="prepare" && key=="interaction") &&
            !(op=="act" && (key=="rule_id" || key=="action_name" || key=="target_name" || key=="target" ||
                key=="parameters" || key=="cancel_action" || key=="withdraw_intent" || key=="sign_intent")))
            return Fail(400,"角色和行动由玩法设定决定，请从当前列表选择","unexpected_argument");
    }
    if (observing) {
        auto state=world.definition_session->Runtime().FilteredSnapshot(world.SnapshotFilter());
        const auto bound=runtime_detail::FindPlayerEntityByName(world,state,principal.subject.substr(7));
        runtime_detail::RestrictParticipantSnapshot(state,world,bound);
        if (Member(request,"expected_revision") && Text(request,"expected_revision")!=std::to_string(state.revision))
            return Fail(409,"世界修订已变化","revision_conflict");
        auto body=Game(world).View(state,nullptr,nullptr,nullptr,{},{},nullptr,std::move(selection));
        auto& fields=std::get<Value::Object>(body.data);
        fields.emplace_back("takeover",Value(false));
        fields.emplace_back("lease_id",Value(""));
        fields.emplace_back("connection_id",Value(""));
        return {200,std::move(body),{},{}};
    }
    if (!world.gameplay && (op!="status" || companion || delegated))
        return Fail(403,"作者未开放参与角色","observer_only");
    if (op!="status" && !companion && PlayerControlledLocked(world,principal)!=delegated)
        return Fail(409,delegated ? "角色接管已结束" : "请先收回角色控制权","control_changed");

    const auto before=world.ActiveRuntime()->Snapshot();
    if ((op=="act" || Member(request,"expected_revision")) &&
        Text(request,"expected_revision")!=std::to_string(before.revision))
        return Fail(409,"本局已有新变化，请刷新后再选择行动","revision_conflict");
    const Game game(world);
    const auto* player=game.Seated(principal.subject,false);
    const auto* partner=game.Seated(principal.subject,true);
    const auto* current=companion ? partner : player;
    const auto seat=std::make_pair(principal.subject,companion);
    const std::string role_id=Text(request,"role_id");
    if (op!="join" && Member(request,"role_id") && (!current || current->id!=role_id))
        return Fail(409,"角色已经变化，请重新选择","role_changed");
    if (companion && op!="status" && !player) return Fail(403,"请先选择你的角色","not_joined");
    if (op=="prepare") {
        if (!current || ((companion || delegated) && !current->agent_allowed))
            return Fail(403,"当前身份没有该角色的操作权","role_denied");
        return game.Interaction(before,*current,request);
    }
    const auto authorized=[&](const RuntimeWorld::Seat& source,bool& leased) {
        const CommonPrincipalRef other{principal.authority,source.first};
        leased=!source.second && PlayerControlledLocked(world,other);
        return CanAccessHostedWorld(other,world,"world:query") && CanAccessHostedWorld(other,world,"world:interact");
    };
    std::string summary;
    if (op=="join") {
        const auto* chosen=role_id.empty() ? (current ? current : game.First(before,companion,player)) : game.Find(role_id);
        if (!chosen) return Fail(409,"当前没有可加入的角色","role_unavailable");
        if (!(companion ? chosen->agent_allowed : chosen->player_allowed))
            return Fail(403,"作者未向该身份开放这个角色","role_denied");
        if (chosen!=current && !game.Free(*chosen,before)) return Fail(409,"这个角色已被占用或离场","role_taken");
        if (current!=chosen) world.DropApproval(seat,"revoked");
        world.play_seats.insert_or_assign(seat,chosen->id);
        if (current!=chosen) WakeDelegationsLocked(world.world_key);
        summary=std::string(companion ? "队友已加入 · " : "已加入 · ")+chosen->title;
    } else if (op=="leave") {
        world.DropApproval(seat,"withdrawn");
        if (!companion) world.DropApproval({principal.subject,true},"revoked");
        world.play_seats.erase(seat);
        if (!companion) world.play_seats.erase({principal.subject,true});
        if (current || (!companion && partner)) WakeDelegationsLocked(world.world_key);
        summary=companion ? "队友已离席" : "已离开角色";
    } else if (op=="act") {
        if (!current) return Fail(403,"请先加入一个角色","not_joined");
        if ((companion || delegated) && !current->agent_allowed)
            return Fail(403,"这个角色仅允许玩家亲自操作","role_denied");
        if (world.subsystems && world.subsystems->control_handoff.GetControlBinding(std::to_string(current->actor)))
            return Fail(403,"这个角色由控制交接服务管理","controlled_actor");
        SharedDecision decision(world,game,before,seat,delegated,authorized);
        const auto waiting=[&](const std::string& message,const std::string& kind,Value intent) {
            auto view=game.View(before,player,partner,current,principal.subject.substr(7),message,nullptr,selection);
            decision.Describe(view,current);
            auto& fields=std::get<Value::Object>(view.data);
            fields.emplace_back("action_state",Value(kind));
            fields.emplace_back("intent_id",std::move(intent));
            AppendPlayControlLocked(view,world,principal);
            return ServiceResult{200,std::move(view),{},{}};
        };
        if (Member(request,"withdraw_intent")) {
            if (Member(request,"rule_id") || Member(request,"action_name") || Member(request,"target_name") || Member(request,"parameters") || Member(request,"target") || Member(request,"cancel_action") || Member(request,"sign_intent"))
                return Fail(400,"撤回会签时请只提交待处理编号");
            const auto id=Text(request,"withdraw_intent");
            if (!decision.Withdraw(id)) return Fail(409,"这份会签已失效或不属于本席位","vote_changed");
            WakeDelegationsLocked(world.world_key);
            return waiting("已撤回会签","WITHDRAWN",Value(id));
        }
        ActionRequest action;
        ActionReceipt receipt;
        auto prepared=decision.Prepare(*current,request,action);
        if (prepared.status!=200) return prepared;
        auto agreement=decision.Agree(*current,action);
        if (agreement.status==202) {
            WakeDelegationsLocked(world.world_key);
            return waiting(agreement.error,"AWAITING_VOTES",std::move(agreement.body));
        }
        if (agreement.status!=200) return agreement;
        auto done=game.Submit(action,receipt,std::move(prepared));
        Value participation;
        if (done.status==200) participation=decision.Participation(*current,action,receipt,decision_context);
        decision.Applied(*current,action.rule_id,done.status==200,&receipt);
        if (done.status!=200) {
            WakeDelegationsLocked(world.world_key);
            return done;
        }
        auto after=world.ActiveRuntime()->Snapshot();
        const auto actor=principal.subject+(companion ? "/companion" : delegated ? "/takeover" : "");
        RecordSnapshotTransitionLocked(world,before,after,receipt.action_id,action.rule_id,action.actor,action.target,actor,receipt.state==ActionState::RUNNING);
        if (const auto at=world.event_audits.find(after.revision);at!=world.event_audits.end() &&
            after.revision>before.revision && at->second.action_id==receipt.action_id)
            at->second.participation=std::move(participation);
        PersistSessionDeltaLocked(world,before,after);
        summary=current->title+" · "+std::get<std::string>(done.body.data);
        if (!(world.Advances(action.rule_id)?FinishClockStepLocked(world):SettleDueLocked(world)))
            summary+=" · "+world.clock_error;
        if (world.ActiveRuntime()->GetRevision()!=after.revision) after=world.ActiveRuntime()->Snapshot();
        auto result=game.View(after,player,partner,current,principal.subject.substr(7),summary,&before,selection);
        auto& fields=std::get<Value::Object>(result.data);
        fields.emplace_back("action_id",Value(std::to_string(receipt.action_id)));
        fields.emplace_back("action_state",Value(runtime_detail::ActionStateName(receipt.state)));
        SharedDecision(world,game,after,seat,delegated,authorized).Describe(result,current);
        AppendPlayControlLocked(result,world,principal);
        return {200,std::move(result),{},{}};
    }

    player=game.Seated(principal.subject,false);
    partner=game.Seated(principal.subject,true);
    auto body=game.View(before,player,partner,companion ? partner : player,principal.subject.substr(7),summary,nullptr,std::move(selection));
    SharedDecision(world,game,before,seat,delegated,authorized).Describe(body,companion?partner:player);
    AppendPlayControlLocked(body,world,principal);
    return {200,std::move(body),{},{}};
}

ServiceResult PlayerRuntime::ReplayGame(RuntimeWorld& game_session,const core::Value& request,const std::atomic_bool* cancelled) {
    using namespace core;
    using namespace kernel;
    using namespace blueprint_play;
    auto* scene = &game_session;
    auto state=scene->ActiveRuntime()->Snapshot();
    const Game game(*scene);
    const auto selected=Text(request,"role_id");
    ViewQuery query;
    if (const auto* scope=Member(request,"query")) {
        std::string error;
        if (!query.Read(*scope,error)) return Fail(400,error,"invalid_query");
    }
    const auto* role=selected.empty() ? game.First(state,false) : game.Find(selected);
    if (!role && selected.empty()) role=game.First(state,true);
    if (!role && selected.empty() && scene->gameplay && !scene->gameplay->roles.empty())
        role=&scene->gameplay->roles.front();
    if (!scene->gameplay && selected.empty()) {
        const auto* commands=Member(request,"trial_inputs");
        if (!commands || (std::holds_alternative<Value::Array>(commands->data) && std::get<Value::Array>(commands->data).empty()))
            return {200,game.View(state,nullptr,nullptr,nullptr,{},{},nullptr,std::move(query)),{},{}};
    }
    if (!role) return Fail(400,"请选择要参与的角色","role_unavailable");

    const std::atomic_bool live{false};
    const auto& stop=cancelled?*cancelled:live;
    std::optional<WorldSnapshot> before;
    std::string summary;
    Value::Array results;
    using Seat=RuntimeWorld::Seat;
    struct Turn {
        const Role* actor;
        const Value* input;
        Seat seat;
        bool decide;
    };
    std::vector<Turn> turns;
    const auto eligible=[](const Seat&,bool& leased){leased=false;return true;};
    const auto* raw=Member(request,"trial_inputs");
    if (raw) {
        const auto* inputs=std::get_if<Value::Array>(&raw->data);
        if (!inputs || inputs->size()>1000) return Fail(400,"每组最多可提交 1000 个行动");
        for (const auto& item:*inputs) {
            const auto* actor=Member(item,"role_id")?game.Find(Text(item,"role_id")):role;
            if (!actor || actor->autonomy) return Fail(400,"请选择允许参与者操作的角色","role_unavailable");
            if (Member(item,"actor") || Member(item,"actor_name") || Member(item,"action_id") || Member(item,"started_at"))
                return Fail(400,"角色回放由 role_id 确定行动者，取消使用 cancel_action");
            const bool decide=Member(item,"goal") || Member(item,"directive");
            if (decide && (Member(item,"rule_id") || Member(item,"action_name") || Member(item,"target_name") || Member(item,"parameters") || Member(item,"target") ||
                Member(item,"cancel_action") || (Member(item,"goal") && Member(item,"directive"))))
                return Fail(400,"每项只指定一个行动、目标或职责");
            bool agent=decide || !actor->player_allowed;
            if (Member(item,"as_agent") && !common_detail::ReadBool(item,"as_agent",agent))
                return Fail(400,"as_agent 应为开关");
            if ((decide && !agent) || !(agent?actor->agent_allowed:actor->player_allowed))
                return Fail(403,"所选角色不允许这种参与方式","role_denied");
            const auto name=Member(item,"seat_id")?Text(item,"seat_id"):actor->id;
            if (name.empty() || !ValidUtf8(name,128)) return Fail(400,"请指定有效的参与席位");
            Seat seat{name,agent};
            const auto op=Text(item,"op");
            if (!op.empty() && op!="act" && op!="prepare" && op!="join" && op!="leave")
                return Fail(400,"角色操作应为 join、leave、prepare 或 act");
            if (op=="prepare" && (!Member(item,"interaction") || Member(item,"target") || Member(item,"parameters")))
                return Fail(400,"准备行动需要单独指定交互及其选区");
            if (Member(item,"interaction") && (decide || Member(item,"max_actions") || Member(item,"rule_id") ||
                Member(item,"action_name") || Member(item,"target_name") || Member(item,"cancel_action") ||
                Member(item,"withdraw_intent") || (op!="prepare" && op!="act")))
                return Fail(400,"交互需要单独的 prepare 或 act 操作");
            const auto presence=op=="join" || op=="leave";
            if (Member(item,"sign_intent") && (presence || decide || Member(item,"interaction") ||
                Member(item,"withdraw_intent") || Member(item,"max_actions")))
                return Fail(400,"会签需要单独提交待签编号");
            const bool withdraw=Member(item,"withdraw_intent")!=nullptr;
            if (presence || withdraw) {
                if ((presence && withdraw) || decide || Member(item,"rule_id") || Member(item,"action_name") || Member(item,"target_name") || Member(item,"cancel_action") ||
                    Member(item,"parameters") || Member(item,"target") || Member(item,"max_actions"))
                    return Fail(400,"入席、离席和撤回会签需要分别提交");
            }
            turns.push_back({actor,&item,std::move(seat),decide});
        }
    }
    u64 processed{};
    for (const auto& turn:turns) {
        const auto& actor=*turn.actor;
        const auto& command=*turn.input;
        if (stop.load()) return Fail(409,"行动回放已取消","cancelled");
        const auto op=Text(command,"op");
        const auto prior=scene->play_seats.find(turn.seat);
        if (prior!=scene->play_seats.end() && prior->second!=actor.id)
            return Fail(409,"同一席位不能同时扮演多个角色","seat_conflict");
        const bool withdraw=Member(command,"withdraw_intent")!=nullptr;
        if (op=="leave" || withdraw) {
            if (prior==scene->play_seats.end()) return Fail(409,"当前席位尚未入席","seat_missing");
            if (withdraw) {
                SharedDecision decision(*scene,game,state,turn.seat,false,eligible);
                if (!decision.Withdraw(Text(command,"withdraw_intent")))
                    return Fail(409,"这份会签已经失效","vote_missing");
            } else {
                scene->votes.erase(turn.seat);
                scene->play_seats.erase(prior);
            }
        } else if (prior==scene->play_seats.end()) {
            if (!game.Free(actor,state)) return Fail(409,"当前角色无法再接受新席位","seat_conflict");
            scene->play_seats.emplace(turn.seat,actor.id);
        }
        if (op=="join" || op=="leave" || withdraw) {
            results.emplace_back(Value::Object{{"role_id",Value(actor.id)},{"seat_id",Value(turn.seat.first)},
                {"as_agent",Value(turn.seat.second)},{"turn",sub_detail::DecU64(processed+1)},
                {"revision",Value(std::to_string(state.revision))},{"world_time",sub_detail::DecI64(state.time)},
                {"state",Value(withdraw?"WITHDRAWN":op=="leave"?"LEFT":"JOINED")}});
            core::OperationProgress::Report("角色行动",++processed,turns.size());
            continue;
        }
        if (op=="prepare") {
            auto proposed=game.Interaction(state,actor,command);
            if (proposed.status!=200) return proposed;
            Value::Object outcome{{"role_id",Value(actor.id)},{"seat_id",Value(turn.seat.first)},
                {"as_agent",Value(turn.seat.second)},{"turn",sub_detail::DecU64(processed+1)},
                {"revision",Value(std::to_string(state.revision))},{"world_time",sub_detail::DecI64(state.time)},
                {"state",Value("PREPARED")}};
            if (actor.id==role->id) outcome.emplace_back("form",std::move(proposed.body));
            results.emplace_back(std::move(outcome));
            core::OperationProgress::Report("准备行动",++processed,turns.size());
            continue;
        }
        u64 limit=1;
        if (Member(command,"max_actions") && (!turn.decide || !sub_detail::ReadU64Json(command,"max_actions",limit) ||
            !limit || limit>32)) return Fail(400,"每项目标允许执行 1 到 32 个行动");
        for (u64 pass=0;pass<limit;++pass) {
            if (stop.load()) return Fail(409,"行动回放已取消","cancelled");
            if (results.size()>=1000) return Fail(400,"同一轮回放已达到 1000 个行动");
            SharedDecision decision(*scene,game,state,turn.seat,false,eligible);
            Value::Object outcome{{"role_id",Value(actor.id)},{"seat_id",Value(turn.seat.first)},
                {"as_agent",Value(turn.seat.second)},{"from_revision",Value(std::to_string(state.revision))},
                {"turn",sub_detail::DecU64(processed+1)}};
            Value resolved;
            if (turn.decide) {
                auto view=game.View(state,nullptr,&actor,&actor,turn.seat.first,{});
                decision.Describe(view,&actor);
                const auto* options=Member(view,"companion_choices");
                if (!options) return Fail(409,"无法读取该席位的行动范围","role_unavailable");
                const auto search=[&](const Value& goal) {
                    auto solve=PrepareSearch(*scene,actor.id,goal,*options);
                    if (!solve) return Fail(409,"无法准备该角色的目标规划","invalid_goal");
                    return solve(stop);
                };
                ServiceResult plan;
                if (const auto* goal=Member(command,"goal")) plan=search(*goal);
                else {
                    const auto duties=RoleGoals(state,&actor,Perception(*scene,state,&actor),*scene);
                    DirectiveTurn selected;
                    u64 used{};
                    plan=SelectDirective(duties,Text(command,"directive"),used,{},selected,search);
                    if (!selected.id.empty()) outcome.emplace_back("directive",Value(selected.id));
                    else if (plan.status==200) {
                        outcome.emplace_back("state",Value("NO_ACTIVE_DIRECTIVE"));
                        if (actor.id==role->id) outcome.emplace_back("plan",std::move(plan.body));
                        results.emplace_back(std::move(outcome));
                        break;
                    }
                }
                if (plan.status!=200) return plan;
                const auto* path=Member(plan.body,"actions");
                const auto* actions=path?std::get_if<Value::Array>(&path->data):nullptr;
                if (actions && !actions->empty()) resolved=*Member(actions->front(),"action");
                outcome.emplace_back("reason",Value(Text(plan.body,"reason")));
                if (actor.id==role->id) outcome.emplace_back("plan",std::move(plan.body));
                if (!std::holds_alternative<Value::Object>(resolved.data)) {
                    outcome.emplace_back("state",Value("NO_ACTION"));
                    results.emplace_back(std::move(outcome));
                    break;
                }
            }
            const bool from_component=Member(command,"interaction")!=nullptr;
            if (from_component) {
                auto proposed=game.Interaction(state,actor,command);
                if (proposed.status!=200) return proposed;
                resolved=*Member(proposed.body,"action");
                auto& bindings=std::get<Value::Object>(resolved.data);
                for (const auto field:{"target","parameters"}) if (const auto* changed=Member(command,field)) {
                    std::erase_if(bindings,[&](const auto& entry){return entry.first==field;});
                    bindings.emplace_back(field,*changed);
                }
                if (actor.id==role->id) {
                    outcome.emplace_back("form",std::move(proposed.body));
                    outcome.emplace_back("action",resolved);
                }
            }
            ActionRequest action;
            ActionReceipt receipt;
            auto prepared=decision.Prepare(actor,turn.decide || from_component?resolved:command,action);
            if (prepared.status!=200) return prepared;
            auto agreement=decision.Agree(actor,action);
            if (agreement.status==202) {
                outcome.emplace_back("state",Value("AWAITING_VOTES"));
                outcome.emplace_back("intent_id",std::move(agreement.body));
                summary=agreement.error;
                results.emplace_back(std::move(outcome));
                break;
            }
            if (agreement.status!=200) return agreement;
            auto done=game.Submit(action,receipt,std::move(prepared));
            decision.Applied(actor,action.rule_id,done.status==200);
            if (done.status!=200) return done;
            summary=actor.title+" · "+std::get<std::string>(done.body.data);
            before=std::move(state);
            state=scene->ActiveRuntime()->Snapshot();
            RecordSnapshotTransitionLocked(*scene,*before,state,receipt.action_id,action.rule_id,action.actor,
                                            action.target,actor.id,receipt.state==ActionState::RUNNING);
            std::string message;
            if (!runtime_detail::SettleDue(*scene,message,[&](const WorldSnapshot& start,const WorldSnapshot& end,
                   const ActiveLongAction& item,const ActionReceipt& completed) {
                const auto& req=item.request;
                RecordSnapshotTransitionLocked(*scene,start,end,completed.action_id,req.rule_id,
                                               req.actor,req.target,"world-clock",false);
            })) return Fail(409,message,"pending_action");
            if (!RunRoleTurns(*scene,message,cancelled,scene->Advances(action.rule_id)))
                return Fail(409,message,"clock_error");
            if (state.revision!=scene->ActiveRuntime()->GetRevision()) state=scene->ActiveRuntime()->Snapshot();
            outcome.emplace_back("rule_id",Value(std::to_string(action.rule_id)));
            outcome.emplace_back("action_id",Value(std::to_string(receipt.action_id)));
            outcome.emplace_back("state",Value(runtime_detail::ActionStateName(receipt.state)));
            outcome.emplace_back("revision",Value(std::to_string(state.revision)));
            outcome.emplace_back("world_time",sub_detail::DecI64(state.time));
            results.emplace_back(std::move(outcome));
        }
        core::OperationProgress::Report("角色行动",++processed,turns.size());
    }
    const auto last=std::find_if(turns.rbegin(),turns.rend(),[&](const auto& turn){
        return turn.actor==role && scene->play_seats.contains(turn.seat) && scene->play_seats.at(turn.seat)==role->id;
    });
    Seat reader=last!=turns.rend()?last->seat:Seat{role->id,!role->player_allowed};
    if (const auto* view=Member(request,"view")) {
        if (Member(*view,"seat_id")) {
            reader.first=Text(*view,"seat_id");
            if (reader.first.empty() || !ValidUtf8(reader.first,128)) return Fail(400,"请填写有效的观察席位");
        }
        if (Member(*view,"as_agent") && !common_detail::ReadBool(*view,"as_agent",reader.second))
            return Fail(400,"观察席位的 as_agent 应为开关");
    }
    const bool seated=scene->play_seats.contains(reader) && scene->play_seats.at(reader)==role->id;
    auto body=game.View(state,reader.second?nullptr:role,reader.second?role:nullptr,role,reader.first,
                        summary,before?&*before:nullptr,std::move(query));
    if (seated) SharedDecision(*scene,game,state,reader,false,eligible).Describe(body,role);
    Value::Array occupants;
    for (const auto& [seat,id]:scene->play_seats)
        occupants.emplace_back(Value::Object{{"role_id",Value(id)},{"seat_id",Value(seat.first)},{"as_agent",Value(seat.second)}});
    auto& results_view=std::get<Value::Object>(body.data);
    results_view.emplace_back("seated",Value(seated));
    results_view.emplace_back("seats",Value(std::move(occupants)));
    results_view.emplace_back("turns",Value(std::move(results)));
    return {200,std::move(body),{},{}};

}

} // namespace worldloom::apps
