#include "studio_support.hpp"
#include "authoring_schema.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <algorithm>
#include <utility>

namespace worldloom::apps {
using namespace studio_detail;
using authoring_schema::Str;
namespace {

Value Describe(const HostedApplication& item) {
    return Value(Value::Object{{"binding_id",Value(item.binding_id)},{"app_id",Value(item.app_id)},
        {"instance_id",Value(item.instance_id)},{"app_config_version",Value(item.app_config_version)},
        {"can_trigger_advance",Value(item.can_trigger_advance)},{"can_trigger_completion",Value(item.can_trigger_completion)},
        {"open",Value(item.open)},{"owner",Value(item.owner)},{"purpose",Value(item.purpose)},
        {"observation_policy",item.observation_policy},
        {"requirements",Value(item.requirements)}});
}

bool Application(const Value& input,const std::string& key,HostedApplication& app) {
    if (const auto* raw=Member(input,"requirements")) {
        const auto* list=std::get_if<Value::Array>(&raw->data);
        if (!list || list->size()>128) return false;
        app.requirements=*list;
    }
    if (const auto* policy=Member(input,"observation_policy"); policy && !std::holds_alternative<std::monostate>(policy->data)) {
        const auto* fields=std::get_if<Value::Object>(&policy->data);
        const auto* ops=Member(*policy,"queries");
        const auto* rows=ops?std::get_if<Value::Array>(&ops->data):nullptr;
        u64 steps{};
        bool advance{};
        if (!fields || !rows || rows->empty() || rows->size()>16 ||
            !common_detail::ReadBool(input,"can_trigger_advance",advance) || !advance ||
            !sub_detail::ReadU64Json(*policy,"max_steps",steps) || !steps || steps>100000) return false;
        for (const auto& [name,_]:*fields) if (name!="queries" && name!="max_steps" && name!="budget_ref" &&
            name!="view") return false;
        if (Member(*policy,"view") && Str(*policy,"view")!="actor" && Str(*policy,"view")!="author") return false;
        CommonResourceRef budget;
        if (Member(*policy,"budget_ref") && (!common_detail::ReadStruct(*policy,"budget_ref",budget) || budget.kind!="budget"))
            return false;
        std::set<std::string> kinds;
        for (const auto& value:*rows) {
            const auto* kind=std::get_if<std::string>(&value.data);
            if (!kind || (*kind!="entity" && *kind!="entities" && *kind!="neighbors" && *kind!="relations" && *kind!="aggregate" &&
                *kind!="sample" && *kind!="status" && *kind!="pending" && *kind!="agents" && *kind!="fields" &&
                *kind!="route" && *kind!="cognition") || !kinds.insert(*kind).second) return false;
        }
        app.observation_policy=*policy;
    }
    app.owner=Str(input,"owner");
    app.purpose=Str(input,"purpose");
    app.binding_id=Str(input,"binding_id");
    app.app_id=Str(input,"app_id");
    app.instance_id=Str(input,"instance_id");
    app.app_config_version=Str(input,"app_config_version");
    return !app.binding_id.empty() && !app.app_id.empty() && app.instance_id==key && !app.app_config_version.empty() &&
        (!Member(input,"can_trigger_advance") || common_detail::ReadBool(input,"can_trigger_advance",app.can_trigger_advance)) &&
        (!Member(input,"can_trigger_completion") || common_detail::ReadBool(input,"can_trigger_completion",app.can_trigger_completion));
}

std::string DeliveryName(sensory::DeliveryMode mode) {
    return mode==sensory::DeliveryMode::DUAL_MODE ? "both" :
        mode==sensory::DeliveryMode::STATE_SNAPSHOT_COALESCING ? "state" : "events";
}

Value Describe(const sensory::CursorState& cursor) {
    Value::Array gaps,playback,received;
    for (const auto n:cursor.holes) gaps.push_back(MakeDecimalU64(n));
    for (const auto n:cursor.out_of_order_acked) received.push_back(MakeDecimalU64(n));
    for (const auto& [channel,entry]:cursor.playback)
        playback.emplace_back(Value::Object{{"media_channel",MakeDecimalU64(channel)},{"position",MakeDecimalU64(entry.position)},
            {"segment",MakeDecimalU64(entry.confirmed_segment)},{"complete",Value(entry.complete)}});
    return Value(Value::Object{{"cursor_id",Value(cursor.cursor_id)},{"subscription_id",Value(cursor.subscription_id)},
        {"view_version",Value(cursor.view_version)},{"app_binding_id",Value(cursor.app_binding_id)},
        {"continuous_ack_pos",MakeDecimalU64(cursor.continuous_ack_pos)},{"holes",Value(std::move(gaps))},
        {"delivered_through",MakeDecimalU64(cursor.delivered_through)},{"delivered_revision",MakeDecimalU64(cursor.delivered_revision)},
        {"snapshot_position",MakeDecimalU64(cursor.snapshot_position)},{"playback",Value(std::move(playback))},
        {"last_network_seq",MakeDecimalU64(cursor.last_network_seq)},{"last_state_revision",MakeDecimalU64(cursor.last_state_revision)},
        {"out_of_order_acked",Value(std::move(received))},{"transport_acked_pos",MakeDecimalU64(cursor.transport_acked_pos)},
        {"applied_acked_pos",MakeDecimalU64(cursor.applied_acked_pos)},{"playback_acked_pos",MakeDecimalU64(cursor.playback_acked_pos)}});
}

Value StatePage(const HostedWorldSession& world,const CommonPrincipalRef& reader,bool author,u64 first,u64 size,
                std::optional<std::string>& next) {
    auto snapshot=world.ActiveRuntime()->Snapshot();
    if (!author) {
        const auto observer=!world.UsesRoleActions() && reader.subject.starts_with("player:") ?
            FindPlayerEntityByName(world,snapshot,reader.subject.substr(7)) : blueprint_play::Observer(world,reader);
        RestrictParticipantSnapshot(snapshot,world,observer,blueprint_play::ObserverRole(world,reader));
    }
    Value::Array objects,links;
    const auto* relations=snapshot.relations.Get();
    auto it=first?snapshot.entities.upper_bound(PersistentIdentity{first}):snapshot.entities.begin();
    u64 last{};
    for (;it!=snapshot.entities.end() && objects.size()<size;++it) {
        const auto& [id,object]=*it;
        last=id.value;
        Value::Object properties;
        for (const auto& [key,value]:object.fields) if (world.definition_session || !population::Internal(key))
            properties.emplace_back(std::to_string(key),sub_detail::PropToJson(value));
        Value::Object item{{"entity_id",Value(std::to_string(last))},{"fields",Value(std::move(properties))}};
        if (const auto label=world.entity_labels.find(id);label!=world.entity_labels.end()) {
            item.emplace_back("name",Value(label->second.name));
            item.emplace_back("category",Value(label->second.category));
        }
        objects.emplace_back(std::move(item));
    }
    if (it!=snapshot.entities.end()) next=std::to_string(snapshot.revision)+"/"+std::to_string(last);
    if (relations) for (const auto& [id,fact]:relations->facts) {
        if (RelationModel::Query(*relations,id,snapshot.time).status!=RelationQueryStatus::ACTIVE) continue;
        u64 from{},to{};
        for (const auto& ep:fact.spec.endpoints) {
            if (ep.role_id==1) from=ep.entity.value;
            if (ep.role_id==2) to=ep.entity.value;
        }
        if (!from || from<=first || from>last || !snapshot.HasEntity({from}) || !snapshot.HasEntity({to})) continue;
        links.emplace_back(Value::Object{{"relation_id",Value(std::to_string(id.value))},
            {"from",Value(std::to_string(from))},{"to",Value(std::to_string(to))},
            {"label",Value(blueprint_play::RelationLabel(world,fact))}});
    }
    return Value(Value::Object{{"revision",Value(std::to_string(snapshot.revision))},
        {"world_time",Value(std::to_string(snapshot.time))},{"view",Value(author?"author":"actor")},
        {"entities",Value(std::move(objects))},{"relations",Value(std::move(links))}});
}

} // namespace

const HostedApplication* HostedWorldSession::ApplicationFor(std::string_view id,const CommonPrincipalRef& principal) const {
    const auto it=applications.find(std::string(id));
    return it!=applications.end() && it->second.open && it->second.owner==principal.subject ? &it->second : nullptr;
}

bool HostedApplication::Compatible(const RuntimeWorld& session,std::string& reason) const {
    const auto matches=[](const Value& row,const char* name,const std::string& value) {
        return !Member(row,name) || Str(row,name)==value;
    };
    for (const auto& need:requirements) {
        const auto kind=Str(need,"kind"),id=Str(need,"id");
        if (id.empty() || !ValidUtf8(id,256)) {
            reason="请为应用需要的能力填写准确标识";
            return false;
        }
        bool found=false;
        if (kind=="field") {
            for (const auto& [_,field]:session.field_defs)
                if (field.name==id && field.visibility!="author_only" && matches(need,"type",field.kind) &&
                    matches(need,"unit",field.unit) && matches(need,"semantic",field.semantic) &&
                    matches(need,"visibility",field.visibility)) {found=true;break;}
        } else if (kind=="action") {
            for (const auto& rule:session.rules)
                if (rule.name==id && blueprint_play::IsPlayableAction(rule)) {found=true;break;}
        } else if (kind=="role") found=session.gameplay && session.gameplay->Find(id);
        else if (kind=="view")
            found=std::any_of(session.views.begin(),session.views.end(),[&](const Value& view){return Str(view,"id")==id;});
        else if (kind=="model") {
            std::string mismatch;
            for (const auto& rule:session.rules) {
                if (rule.calculation && rule.calculation->program &&
                    computation::ProvidesModel(*rule.calculation->program,need,mismatch)) {found=true;break;}
                for (const auto& population:rule.population_changes)
                    if (population.calculation && computation::ProvidesModel(*population.calculation,need,mismatch)) {
                        found=true;break;
                    }
                if (found) break;
            }
            if (!found && !mismatch.empty()) {
                reason="应用「"+app_id+"」需要 "+id+" · "+mismatch;
                return false;
            }
        } else if (kind=="layer") {
            if (const auto program=session.LayerProgram()) {
                const auto layers=computation::Layers(*program);
                for (const auto& layer:std::get<Value::Array>(layers.data))
                    if (Str(layer,"id")==id && matches(need,"projection",Str(layer,"projection")) &&
                        matches(need,"unit",Str(layer,"unit"))) {found=true;break;}
            }
        } else if (kind=="package") found=session.package_id==id && matches(need,"content_id",session.package_content_id);
        else if (kind=="clock") {
            found=id=="step" && (session.definition_session || std::any_of(session.rules.begin(),session.rules.end(),
                [](const auto& rule){return rule.IsAdvance() && rule.advance_time_delta>0;}));
        }
        if (!found) {
            reason="应用「"+app_id+"」需要 "+kind+" · "+id+"，当前定义无法匹配";
            return false;
        }
    }
    return true;
}

bool HostedWorldSession::AcceptsDefinition(const RuntimeWorld& session,std::string& reason) const {
    for (const auto& [_,app]:applications)
        if (app.open && !app.Compatible(session,reason)) return false;
    if (subsystems) for (const auto& [id,binding]:subsystems->control_handoff.Bindings()) {
        if (session.gameplay && std::any_of(session.gameplay->roles.begin(),session.gameplay->roles.end(),
                [&](const auto& role){return std::to_string(role.actor)==id;})) {
            reason="对象 "+id+" 正在受控制绑定管理，需要先释放才能分配玩家角色";
            return false;
        }
        for (const auto rule:binding.rules) {
            const auto prior=std::find_if(rules.begin(),rules.end(),[&](const auto& item){return item.rule_id==rule;});
            const auto next=std::find_if(session.rules.begin(),session.rules.end(),[&](const auto& item){return item.rule_id==rule;});
            if (prior==rules.end() || next==session.rules.end() || prior->title!=next->title ||
                prior->name!=next->name || !blueprint_play::IsPlayableAction(*next)) {
                reason="控制绑定 "+binding.binding_id+" 仍引用该行动，请先调整控制范围";
                return false;
            }
        }
    }
    return true;
}

Value HostedWorldSession::AccessState() const {
    Value::Array bindings;
    for (const auto& [_,item]:applications) bindings.push_back(Describe(item));
    Value::Object owners;
    for (const auto& [id,subject]:subscription_owners) owners.emplace_back(id,Value(subject));
    auto delivery=subsystems->delivery.SnapshotToValue();
    for (auto& [key,items]:std::get<Value::Object>(delivery.data)) {
        auto* rows=std::get_if<Value::Array>(&items.data);
        if (!rows) continue;
        if (key=="subscriptions" || key=="cursors" || key=="pending_queues")
            std::erase_if(*rows,[&](const auto& item){return !subscription_owners.contains(Str(item,"subscription_id"));});
        if (key=="paused_subscriptions")
            std::erase_if(*rows,[&](const auto& item) {
                const auto* id=std::get_if<std::string>(&item.data);
                return !id || !subscription_owners.contains(*id);
            });
    }
    return Value(Value::Object{{"applications",Value(std::move(bindings))},{"owners",Value(std::move(owners))},
        {"delivery",std::move(delivery)}});
}

bool HostedWorldSession::ReadAccessState(const Value& data) {
    const auto* entries=Member(data,"applications");
    const auto* owners=Member(data,"owners");
    const auto* delivery=Member(data,"delivery");
    if (!subsystems || !entries || !owners || !delivery || !std::holds_alternative<Value::Array>(entries->data) ||
        !std::holds_alternative<Value::Object>(owners->data)) return false;
    for (const auto& item:std::get<Value::Array>(entries->data)) {
        HostedApplication app;
        if (!Application(item,world_key,app) || !common_detail::ReadBool(item,"open",app.open) ||
            !applications.emplace(app.binding_id,app).second) return false;
    }
    if (!subsystems->delivery.RestoreFromValue(*delivery)) return false;
    for (const auto& spec:subsystems->delivery.ListSubscriptions()) {
        const auto owner=Str(*owners,spec.subscription_id);
        const auto cursor=subsystems->delivery.InspectCursor("cur-"+spec.subscription_id);
        if (owner.empty() || spec.branch_id!=branch_id || !cursor || cursor->subscription_id!=spec.subscription_id ||
            (!spec.app_binding_id.empty() && (!applications.contains(spec.app_binding_id) ||
                !applications.at(spec.app_binding_id).open))) return false;
        subscription_owners[spec.subscription_id]=owner;
        subsystems->subscriptions_meta[spec.subscription_id]=spec;
        subsystems->cursors_meta[spec.subscription_id]=*cursor;
    }
    return subscription_owners.size()==std::get<Value::Object>(owners->data).size();
}

CommonToolResult WorldLoomHostApp::AccessOperation(std::string_view name,const CommonRequestContext& context,
        const CommonPrincipalRef& actor,const Value& input) {
    const auto& scope=context.scope;
    const auto fail=[&](std::string reason,ServiceErrorCode code=ServiceErrorCode::WL_SCHEMA_INVALID) {
        CommonToolResult reply;
        reply.error=CommonServiceError::Make(code,"decide",std::move(reason),{scope.world.value_or(scope.project)});
        return reply;
    };
    const auto deny=[&](std::string message) {return fail(std::move(message),ServiceErrorCode::WL_AUTH_DENIED);};
    const auto conflict=[&](std::string message) {return fail(std::move(message),ServiceErrorCode::WL_REVISION_CONFLICT);};
    const auto send=[&](Value value) {
        CommonToolResult reply;
        reply.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(value)};
        return reply;
    };
    if (!scope.world || !scope.instance || !scope.branch) return fail("需要世界、实例与分支范围");
    const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
    if (!key) return fail("世界与分支范围不匹配");
    std::lock_guard guard(worlds_mutex_);
    const auto it=worlds_.find(*key);
    if (it==worlds_.end() || !it->second.ActiveRuntime() || !it->second.subsystems) return fail("当前实例不可用");
    auto& world=it->second;
    const auto allowed=[&](std::string_view permission) {return CanAccessHostedWorld(actor,world,permission);};
    if (!allowed("world:query")) return deny("无权查看这个世界");
    auto& sub=*world.subsystems;
    const auto close=[&](const std::string& id) {
        if (!sub.delivery.CloseSubscription(id)) return false;
        world.subscription_owners.erase(id);
        sub.subscriptions_meta.erase(id);
        sub.cursors_meta.erase(id);
        return true;
    };
    if (name=="worldloom_list_application_bindings" || name=="worldloom_list_subscriptions") {
        const bool bindings=name=="worldloom_list_application_bindings";
        if (bindings && !allowed("binding:read")) return deny("无权读取应用绑定");
        const auto cursor=Str(input,"cursor");
        u64 limit=32;
        if (Member(input,"limit") && (!sub_detail::ReadU64Json(input,"limit",limit) || !limit || limit>128))
            return fail("分页大小应为 1 至 128");
        Value::Array items;
        Value::Object page;
        std::string last;
        const auto full=[&]() {
            if (items.size()<limit) return false;
            page.emplace_back("next_cursor",Value(last));
            return true;
        };
        if (bindings) {
            const auto manage=allowed("binding:manage");
            for (auto at=world.applications.upper_bound(cursor);at!=world.applications.end();++at) {
                if (at->second.owner!=actor.subject && !manage) continue;
                if (full()) break;
                items.push_back(Describe(at->second));
                last=at->first;
            }
        } else {
            for (auto at=world.subscription_owners.upper_bound(cursor);at!=world.subscription_owners.end();++at) {
                if (at->second!=actor.subject) continue;
                const auto& spec=sub.subscriptions_meta.at(at->first);
                if (scope.application_binding && spec.app_binding_id!=scope.application_binding->id) continue;
                if (full()) break;
                auto data=Describe(sub.cursors_meta.at(at->first));
                auto& body=std::get<Value::Object>(data.data);
                body.emplace_back("mode",Value(DeliveryName(spec.mode)));
                body.emplace_back("allow_out_of_order_ack",Value(spec.allow_out_of_order_ack));
                body.emplace_back("author",Value(spec.can_read_hidden_author_reason && allowed("draft:edit")));
                body.emplace_back("next_position",MakeDecimalU64(sub.delivery.NextPosition()));
                items.push_back(std::move(data));
                last=at->first;
            }
        }
        page.emplace_back("items",Value(std::move(items)));
        return send(Value(std::move(page)));
    }
    if (name=="worldloom_reveal_subscription") {
        if (!allowed("policy:admin") || !allowed("draft:edit") || wb_.Authorization().ProposalsOnly(actor))
            return deny("公开事件需要作者授权");
        const auto text=Str(input,"visible_summary");
        u64 position{};
        bool confirmed{};
        if (!sub_detail::ReadU64Json(input,"position",position) || !position || text.empty() || !ValidUtf8(text,2048) ||
            !common_detail::ReadBool(input,"confirm",confirmed) || !confirmed)
            return fail("请确认需要公开的事件位置和说明");
        (void)sub.delivery.SyncFromWorldRuntime();
        const auto event=sub.delivery.Reveal(position,text,actor.subject);
        if (!event) return conflict("原事件未保存、已公开或不属于未知事件");
        return send(Value(Value::Object{{"position",MakeDecimalU64(event->position)},{"prior_position",MakeDecimalU64(position)},
            {"delivery_id",Value(event->delivery_id)},{"revision",MakeDecimalU64(event->projection_revision)},
            {"visible_summary",Value(event->visible_summary)}}));
    }
    if (name.ends_with("_application_binding")) {
        const auto id=Str(input,"binding_id");
        if (id.empty()) return fail("需要应用绑定标识");
        const auto found=world.applications.find(id);
        if (name=="worldloom_get_application_binding") {
            if (!allowed("binding:read")) return deny("无权读取绑定");
            if (found==world.applications.end() || (found->second.owner!=actor.subject && !allowed("binding:manage"))) return fail("应用绑定不存在");
            return send(Describe(found->second));
        }
        if (!allowed("binding:manage")) return deny("无权管理应用绑定");
        if (name=="worldloom_create_application_binding") {
            if (found!=world.applications.end()) return conflict("应用绑定标识已使用");
            HostedApplication app;
            if (!Application(input,*key,app)) return fail("请选择目标实例、应用及配置版本");
            if ((app.can_trigger_advance && !allowed("runtime:advance")) ||
                (app.can_trigger_completion && !allowed("world:action"))) return deny("无法授予当前身份未持有的应用能力");
            if (std::holds_alternative<Value::Object>(app.observation_policy.data)) {
                if (!allowed("world:query") || !allowed("draft:edit")) return deny("只有具备作品编辑权限的身份能配置推进后观察");
                if (Member(app.observation_policy,"budget_ref")) {
                    CommonResourceRef budget;
                    if (!common_detail::ReadStruct(app.observation_policy,"budget_ref",budget) || !allowed("budget:manage"))
                        return deny("无权使用指定预算");
                    const auto record=wb_.Budgets().GetBudget(budget);
                    if (!record || !record->active || record->closed || !record->Covers(context.scope) ||
                        (record->unit!="simulation_steps" && record->unit!="compute_units")) return fail("请指定适用的演化预算");
                }
            }
            app.owner=actor.subject;
            if (app.purpose.empty()) app.purpose=context.purpose;
            std::string reason;
            if (!app.Compatible(world,reason)) return fail(reason,ServiceErrorCode::WL_CAPABILITY_MISSING);
            world.applications.emplace(id,app);
            return send(Describe(app));
        }
        if (found==world.applications.end() || !found->second.open) return conflict("当前应用绑定没有开启");
        std::vector<std::string> attached;
        for (const auto& [sid,entry]:sub.subscriptions_meta)
            if (entry.app_binding_id==id && world.subscription_owners.contains(sid)) attached.push_back(sid);
        for (const auto& sid:attached) (void)close(sid);
        found->second.open=false;
        return send(Describe(found->second));
    }
    if (name.ends_with("_subscription")) {
        auto id=Str(input,"subscription_id");
        const auto specified=Str(input,"cursor_id");
        if (id.empty() && specified.starts_with("cur-")) id=specified.substr(4);
        if (id.empty() || id.size()>128 || (!specified.empty() && specified!="cur-"+id))
            return fail("请指定当前订阅及其游标");
        const auto cursor_id="cur-"+id;
        const bool read=name=="worldloom_read_subscription";
        if (!read && !allowed("subscription:manage")) return deny("无权管理订阅");
        if (name=="worldloom_create_subscription") {
            if (sub.subscriptions_meta.contains(id) || world.subscription_owners.contains(id) ||
                sub.delivery.InspectCursor(cursor_id)) return conflict("订阅标识已存在");
            sensory::SubscriptionSpec spec;
            spec.branch_id=world.branch_id;
            spec.subscription_id=id;
            spec.app_binding_id=Str(input,"app_binding_id");
            if (scope.application_binding) {
                if (!spec.app_binding_id.empty() && spec.app_binding_id!=scope.application_binding->id)
                    return deny("订阅与所选的应用绑定不同");
                spec.app_binding_id=scope.application_binding->id;
            }
            spec.view_version=Str(input,"view_version");
            const auto mode=Str(input,"mode");
            if (mode=="state") spec.mode=sensory::DeliveryMode::STATE_SNAPSHOT_COALESCING;
            else if (mode=="both") spec.mode=sensory::DeliveryMode::DUAL_MODE;
            else if (Member(input,"mode") && mode!="events") return fail("订阅模式支持 events、state、both");
            if ((Member(input,"branch_id") && Str(input,"branch_id")!=world.branch_id) || spec.view_version.empty())
                return fail("请选择当前分支和投影视图版本");
            if (!spec.app_binding_id.empty()) {
                if (!allowed("binding:read") || !world.ApplicationFor(spec.app_binding_id,actor))
                    return deny("应用绑定不可用");
            }
            (void)common_detail::ReadBool(input,"can_read_hidden_author_reason",spec.can_read_hidden_author_reason);
            (void)common_detail::ReadBool(input,"allow_out_of_order_ack",spec.allow_out_of_order_ack);
            if (spec.can_read_hidden_author_reason && !allowed("draft:edit")) return deny("需要作者视角才能读取隐藏信息");
            sensory::CursorState cursor;
            cursor.cursor_id=cursor_id;
            cursor.subscription_id=id;
            cursor.branch_id=spec.branch_id;
            cursor.app_binding_id=spec.app_binding_id;
            cursor.view_version=spec.view_version;
            (void)sub.delivery.SyncFromWorldRuntime();
            u64 start=1;
            if (Member(input,"from_position") && (!sub_detail::ReadU64Json(input,"from_position",start) ||
                !start || start>sub.delivery.NextPosition())) return fail("订阅起点超出当前事件流");
            cursor.continuous_ack_pos=start-1;
            cursor.delivered_through=start-1;
            sub.delivery.RegisterSubscription(spec);
            sub.delivery.RegisterCursor(cursor);
            sub.subscriptions_meta.emplace(id,spec);
            sub.cursors_meta.emplace(id,cursor);
            world.subscription_owners.emplace(id,actor.subject);
            return send(Describe(cursor));
        }
        const auto owner=world.subscription_owners.find(id);
        if (owner==world.subscription_owners.end() || owner->second!=actor.subject) return deny("该订阅不属于当前身份");
        if (name=="worldloom_close_subscription") {
            if (!close(id)) return conflict("订阅已经关闭");
            return send(Value(Value::Object{{"subscription_id",Value(id)},{"closed",Value(true)}}));
        }
        const auto current=sub.delivery.InspectCursor(cursor_id);
        if (!current) return fail("订阅没有有效游标");
        const auto& spec=sub.subscriptions_meta.at(id);
        if ((scope.application_binding && spec.app_binding_id!=scope.application_binding->id) ||
            (!spec.app_binding_id.empty() && (!allowed("binding:read") || !world.ApplicationFor(spec.app_binding_id,actor))))
            return deny("订阅关联的应用绑定已经关闭或超出当前权限");
        if (Member(input,"view_version") && Str(input,"view_version")!=spec.view_version)
            return conflict("订阅投影视图版本已经改变");
        if (read) {
            const bool hidden=spec.can_read_hidden_author_reason && allowed("draft:edit");
            sub.delivery.SetHiddenAuthorPermission(id,hidden);
            (void)sub.delivery.SyncFromWorldRuntime();
            const auto latest=sub.delivery.NextPosition()-1;
            const auto revision=world.ActiveRuntime()->GetRevision();
            u64 limit=128;
            bool rebase=false;
            if ((Member(input,"limit") && (!sub_detail::ReadU64Json(input,"limit",limit) || !limit || limit>512)) ||
                (Member(input,"rebase") && !common_detail::ReadBool(input,"rebase",rebase)))
                return fail("分页大小应为 1 至 512，重新对齐需要明确选择");
            const bool snapshot=rebase || spec.mode!=sensory::DeliveryMode::EVENT_STREAM;
            const bool stream=!rebase && spec.mode!=sensory::DeliveryMode::STATE_SNAPSHOT_COALESCING;
            auto start=current->continuous_ack_pos+1;
            if (Member(input,"from_position") && (!sub_detail::ReadU64Json(input,"from_position",start) ||
                !start || start>current->delivered_through+1 || start>latest+1))
                return fail("请从已读取边界以内或下一个连续位置开始");
            u64 after{};
            const auto page=Str(input,"state_cursor");
            if (Member(input,"state_cursor")) {
                const auto slash=page.find('/');
                if (!snapshot || page.empty() || page!=current->state_cursor || slash==page.npos ||
                    page.substr(0,slash)!=std::to_string(revision) || !ParseRevisionU64(page.substr(slash+1),after) ||
                    !after || latest!=current->state_head) return conflict("状态或游标已变化，请重新读取首个状态页");
            }
            sensory::DeliveryPollResult poll;
            if (stream && !after) {
                poll=sub.delivery.PollDelivery(id,start,std::nullopt,{},static_cast<std::size_t>(limit));
                if (!poll.ok && !poll.has_event_gap)
                    return fail(poll.error ? poll.error->reason : "事件投递失败",ServiceErrorCode::WL_EXECUTION_FAILED);
            }
            Value::Array messages;
            auto position=start;
            for (const auto& event:poll.events) {
                position=event.position+1;
                Value::Object entry{{"delivery_id",Value(event.delivery_id)},{"position",MakeDecimalU64(event.position)},
                    {"revision",MakeDecimalU64(event.projection_revision)},{"action_id",Value(event.action_id)},
                    {"visible_summary",Value(event.visible_summary)},{"knowledge",Value(event.epistemic_knowledge)}};
                if (event.prior_position) entry.emplace_back("prior_position",MakeDecimalU64(*event.prior_position));
                if (event.prior_projection_revision) entry.emplace_back("prior_revision",MakeDecimalU64(*event.prior_projection_revision));
                if (hidden && !event.hidden_author_reason.empty()) entry.emplace_back("hidden_author_reason",Value(event.hidden_author_reason));
                if (hidden && !event.prior_position) {
                    const auto found=world.event_audits.find(event.projection_revision);
                    if (found!=world.event_audits.end()) entry.emplace_back("event",found->second.Describe(false));
                }
                messages.emplace_back(std::move(entry));
            }
            Value::Object body{{"subscription_id",Value(id)},{"mode",Value(DeliveryName(spec.mode))},
                {"state_revision",MakeDecimalU64(revision)},{"has_event_gap",Value(poll.has_event_gap)},
                {"latest_position",MakeDecimalU64(latest)},{"events",Value(std::move(messages))}};
            if (poll.has_event_gap) {
                body.emplace_back("missing_from",MakeDecimalU64(start));
                body.emplace_back("missing_to",MakeDecimalU64(sub.delivery.FirstPosition()-1));
                body.emplace_back("recovery",Value("request_state_rebase"));
            }
            std::optional<std::string> next;
            if (snapshot) {
                body.emplace_back("state",StatePage(world,actor,hidden,after,limit,next));
                body.emplace_back("aligned_position",MakeDecimalU64(latest));
                if (next) body.emplace_back("state_cursor",Value(*next));
            }
            const bool aligned=snapshot && !next && !stream;
            if (aligned) position=latest+1;
            const auto acknowledged=after && !aligned ? current->delivered_through : position-1;
            const auto delivered=sub.delivery.RecordDelivery(cursor_id,acknowledged,revision,aligned,next.value_or(""),latest);
            sub.cursors_meta.insert_or_assign(id,delivered);
            body.emplace_back("cursor",Describe(delivered));
            body.emplace_back("next_position",MakeDecimalU64(after && !aligned ? delivered.delivered_through+1 : position));
            return send(Value(std::move(body)));
        }
        u64 position{},media{},seq{},revision{},segment{};
        const auto extra=[&](const char* field,u64& value){
            return !Member(input,field) || sub_detail::ReadU64Json(input,field,value);
        };
        bool cumulative=false,restart=false,complete=true;
        const auto flag=[&](const char* name_key,bool& value) {
            return !Member(input,name_key) || common_detail::ReadBool(input,name_key,value);
        };
        const auto stage=Str(input,"ack_stage");
        if (!sub_detail::ReadU64Json(input,"ack_position",position) || !position || position>current->delivered_through ||
            position>=sub.delivery.NextPosition() || !extra("media_channel",media) || media>255 ||
            !extra("network_seq",seq) || !extra("state_revision",revision) || revision>current->delivered_revision ||
            !extra("segment",segment) || !flag("cumulative",cumulative) || !flag("restart",restart) ||
            !flag("complete",complete) || (stage!="applied" && stage!="transport" && stage!="playback"))
            return fail("确认的投递位置、通道、阶段或状态修订无效");
        if (stage!="playback" && (Member(input,"segment") || Member(input,"complete") ||
            Member(input,"restart") || Member(input,"media_channel"))) return fail("媒体进度只适用于播放确认");
        if (seq && seq<current->last_network_seq && !spec.allow_out_of_order_ack)
            return conflict("网络顺序已经改变");
        sensory::CursorState next;
        if (stage=="playback") {
            const auto progress=sub.delivery.RecordPlayback(cursor_id,position,static_cast<std::uint8_t>(media),
                segment,complete,restart,seq,revision);
            if (!progress) return conflict("此通道仍有未完成内容或确认片段已前移，请继续播放或明确重新开始");
            next=*progress;
        } else if (stage=="transport") {
            next=sub.delivery.AckSubscriptionStage(cursor_id,sensory::AckStage::TRANSPORT,position,0,seq,revision);
        } else if (cumulative || position==current->snapshot_position) {
            next=sub.delivery.AckSubscriptionCumulative(cursor_id,position,seq,revision);
        } else {
            if (position>current->continuous_ack_pos+1 &&
                (!spec.allow_out_of_order_ack || position-current->continuous_ack_pos>4096))
                return conflict("请先确认缺少的位置，或明确累计确认已经处理的连续区间");
            next=sub.delivery.AckSubscriptionPosition(cursor_id,position,seq,revision);
        }
        sub.cursors_meta.insert_or_assign(id,next);
        return send(Describe(next));
    }
    if (name=="worldloom_list_control_bindings") {
        const auto& records=sub.control_handoff.Bindings();
        const auto cursor=Str(input,"cursor");
        const auto manager_access=allowed("control:manage");
        u64 limit=64;
        if (Member(input,"limit") && (!sub_detail::ReadU64Json(input,"limit",limit) || !limit || limit>256))
            return fail("分页大小应为 1 至 256");
        Value::Array items;
        std::string last;
        Value::Object result;
        for (auto entry=records.upper_bound(cursor);entry!=records.end();++entry) {
            const auto& [subject,binding]=*entry;
            const auto decides=binding.controller_id==actor.subject;
            if (!manager_access && !decides && !binding.CanPropose(actor.subject)) continue;
            if (items.size()>=limit) {result.emplace_back("next_cursor",Value(last));break;}
            last=subject;
            auto value=binding.Describe(manager_access || decides);
            auto& fields=std::get<Value::Object>(value.data);
            fields.emplace_back("actor_id",Value(subject));
            fields.emplace_back("can_decide",Value(decides));
            fields.emplace_back("can_propose",Value(binding.CanPropose(actor.subject)));
            fields.emplace_back("expired",Value(binding.until && world.ActiveRuntime()->GetWorldTime()>=*binding.until));
            items.push_back(std::move(value));
        }
        result.emplace_back("items",Value(std::move(items)));
        return send(Value(std::move(result)));
    }
    u64 number{};
    if (!sub_detail::ReadU64Json(input,"actor_id",number) || !number) return fail("请选择对象");
    const auto id=std::to_string(number);
    auto* runtime=world.ActiveRuntime();
    const auto state=runtime->Snapshot();
    const auto object=state.entities.find(PersistentIdentity{number});
    auto& control=sub.control_handoff;
    const auto previous=control.GetControlBinding(id);
    const auto revision=control.Revision(id);
    const auto current_id=previous ? previous->binding_id : std::string{};
    const bool manager=allowed("control:manage");
    const bool member=previous && (previous->controller_id==actor.subject || previous->CanPropose(actor.subject));
    const bool decides=previous && previous->controller_id==actor.subject;
    if (!manager && !member) return deny("只能读取本人参与或受托管理的绑定");
    const bool exists=object!=state.entities.end() && (world.definition_session || !population::Retired(object->second));
    if (!exists && !previous) return fail("请选择仍在场的对象");
    const auto entitled=[&](const std::string& caller) {
        if (caller.empty() || caller.starts_with("player:")) return false;
        const CommonPrincipalRef principal{config_.authority,caller};
        return CanAccessHostedWorld(principal,world,"world:action") && CanAccessHostedWorld(principal,world,"world:query");
    };
    const auto valid_rule=[&](u64 rule) {
        return rule!=AuthorMutationRule && !world.Advances(rule) && std::any_of(world.rules.begin(),world.rules.end(),
            [&](const auto& spec){return spec.rule_id==rule && blueprint_play::IsPlayableAction(spec);});
    };
    const auto open=control.Intents(id,state.revision);
    Value::Object response{{"actor_id",Value(id)},{"instance_id",Value(*key)},{"bound",Value(previous.has_value())},
        {"binding_id",Value(current_id)},{"revision",MakeDecimalU64(revision)},
        {"world_revision",Value(std::to_string(state.revision))},{"world_time",MakeDecimalI64(state.time)},
        {"present",Value(exists)},{"can_decide",Value(decides)},{"can_propose",Value(previous && previous->CanPropose(actor.subject))}};
    if (previous) {
        response.emplace_back("binding",previous->Describe(manager || decides));
        response.emplace_back("expired",Value(previous->until && state.time>=*previous->until));
        if (manager || decides) response.emplace_back("controller_id",Value(previous->controller_id));
    }
    if ((name=="worldloom_get_control_binding" || name=="worldloom_list_control_intents") && previous &&
        world.UsesRoleActions() && (decides || manager || previous->CanPropose(actor.subject))) {
        Value::Array actions;
        for (const auto& rule:world.rules) if (valid_rule(rule.rule_id) && previous->Accepts(rule.rule_id,state.time)) {
            Value::Object choice{{"rule_id",Value(std::to_string(rule.rule_id))},
                {"title",Value(rule.title.empty()?rule.name:rule.title)},
                {"target",Value(blueprint_play::UsesTarget(rule))},{"integer",Value(blueprint_play::NeedsParameter(rule))}};
            if (!rule.arguments.Empty()) choice.emplace_back("arguments",rule.arguments.Describe());
            actions.emplace_back(std::move(choice));
        }
        response.emplace_back("actions",Value(std::move(actions)));
    }
    if (name=="worldloom_get_control_binding") {
        if (manager || decides) response.emplace_back("pending",PendingActions(world,number));
        return send(Value(std::move(response)));
    }
    if (name=="worldloom_list_control_intents") {
        Value::Array entries;
        bool first=true;
        for (const auto& intent:open) {
            if (manager || decides || intent.source==actor.subject) {
                auto row=intent.Describe(manager || decides);
                auto& fields=std::get<Value::Object>(row.data);
                fields.emplace_back("own",Value(intent.source==actor.subject));
                fields.emplace_back("first",Value(first));
                fields.emplace_back("authorized",Value(entitled(intent.source)));
                entries.push_back(std::move(row));
            }
            first=false;
        }
        response.emplace_back("intents",Value(std::move(entries)));
        return send(Value(std::move(response)));
    }
    if (name.ends_with("_control_intent")) {
        if (!member || !entitled(actor.subject) || !world.UsesRoleActions() || !exists)
            return deny("当前身份没有此对象的行动资格");
        u64 expected{},boundary{};
        if (Str(input,"binding_id")!=current_id || !sub_detail::ReadU64Json(input,"binding_revision",expected) ||
            expected!=revision || !sub_detail::ReadU64Json(input,"world_revision",boundary) || boundary!=state.revision)
            return conflict("请按当前绑定和世界修订重新提出或裁定");
        const bool proposing=name=="worldloom_propose_control_intent";
        const auto intent_id=Str(input,"intent_id");
        const auto intent=std::find_if(open.begin(),open.end(),[&](const auto& row){return row.id==intent_id;});
        if (proposing) {
            if (!previous->CanPropose(actor.subject)) return deny("该绑定没有授予当前身份提议权");
        } else {
            if (intent==open.end()) return conflict("这个意图不在当前待裁定列表中");
            const auto decision=Str(input,"decision");
            if (decision=="withdraw" || decision=="reject") {
                if (decision=="withdraw" ? intent->source!=actor.subject : !decides)
                    return deny("撤回需要提议人身份，拒绝需要裁定人身份");
                if (!control.Remove(intent_id)) return conflict("该意图已被处理");
                response.emplace_back("intent_id",Value(intent_id));
                response.emplace_back("decision",Value(decision));
                return send(Value(std::move(response)));
            }
            if (decision!="execute" || !decides) return deny("请使用获准的裁定身份");
            if (!entitled(intent->source)) return deny("原提议人当前已无行动权限");
            if (intent!=open.begin()) return conflict("请先处理更高优先级的意图");
        }
        const auto* spec=proposing?Member(input,"action"):&intent->action;
        const auto* properties=spec?std::get_if<Value::Object>(&spec->data):nullptr;
        if (!properties || std::any_of(properties->begin(),properties->end(),[](const auto& pair) {
            return pair.first!="cancel_action" && pair.first!="target" && pair.first!="rule_id" && pair.first!="parameters";
        })) return fail("请提供明确的行动或取消编号");
        ActionRequest action;
        action.address=runtime->GetAddress();
        action.actor=PersistentIdentity{number};
        action.expected_revision=state.revision;
        if (Member(*spec,"cancel_action")) {
            if (properties->size()!=1 || !sub_detail::ReadU64Json(*spec,"cancel_action",action.action_id) || !action.action_id)
                return fail("取消需要单独指定行动编号");
            const auto active=runtime->GetActiveLongAction(action.action_id);
            if (!active || active->request.actor!=action.actor) return conflict("该持续行动不属于当前绑定或已经结束");
            const auto* terms=world.PendingRule(*active);
            if (!terms || !terms->cancellable) return deny("该行动不允许中途取消");
            action.rule_id=active->request.rule_id;
            action.target=active->request.target;
            action.requested_state=ActionState::CANCELLED;
        } else {
            if (!sub_detail::ReadU64Json(*spec,"rule_id",action.rule_id) || !valid_rule(action.rule_id))
                return fail("请选择当前对象可用的行动");
            const auto& term=*std::find_if(world.rules.begin(),world.rules.end(),[&](const auto& r){return r.rule_id==action.rule_id;});
            if (blueprint_play::UsesTarget(term)!=(Member(*spec,"target")!=nullptr) ||
                (term.arguments.Empty() && blueprint_play::NeedsParameter(term)!=(Member(*spec,"parameters")!=nullptr)))
                return fail("行动目标或参数不符合当前法则");
            if (Member(*spec,"target")) {
                if (!sub_detail::ReadU64Json(*spec,"target",action.target.value) || !state.entities.contains(action.target) ||
                    population::Retired(state.entities.at(action.target))) return fail("目标不在当前世界中");
            }
            if (!term.arguments.Empty()) {
                std::string reason;
                if (!term.arguments.Encode(Member(*spec,"parameters"),action.parameters,reason)) return fail(reason);
            } else if (Member(*spec,"parameters")) {
                i64 quantity{};
                if (!sub_detail::ReadI64Json(*spec,"parameters",quantity)) return fail("行动参数需要整数");
                action.parameters=std::to_string(quantity);
            }
        }
        if (!previous->Accepts(action.rule_id,state.time)) return deny("该行动超出控制范围或绑定已到期");
        if (proposing) {
            const auto digest=authoring::DefinitionId(Value(Value::Array{Value(*key),Value(current_id),
                Value(actor.subject),Value(std::to_string(state.revision)),Value(context.business_key.value_or("")),*spec}));
            narrative::ControlIntent proposal{digest,actor.subject,current_id,id,revision,state.revision,*spec};
            control.AdvanceBoundary(state.revision);
            if (!control.Propose(proposal)) return conflict("请先撤回当前身份尚未裁定的意图");
            response.emplace_back("intent",proposal.Describe(true));
            return send(Value(std::move(response)));
        }
        if (persistence_failed_.load()) return conflict("世界持久化当前不可用");
        action.request_id=world.next_action_req_seq++;
        world.CaptureComputation(action.rule_id,action.action_id);
        const auto receipt=action.action_id ? runtime->AdvanceLongAction(action.action_id,ActionState::CANCELLED,
            std::nullopt,action.request_id) : SubmitSessionAction(world,action);
        if (!receipt.Succeeded() || receipt.state==ActionState::REJECTED || receipt.state==ActionState::FAILED)
            return conflict(receipt.reason.empty()?"世界法则拒绝了该意图":receipt.reason);
        const auto after=runtime->Snapshot();
        RecordSnapshotTransitionLocked(world,state,after,receipt.action_id,action.rule_id,action.actor,action.target,
            intent->source,receipt.state==ActionState::RUNNING);
        PersistSessionDeltaLocked(world,state,after);
        response.emplace_back("intent_id",Value(intent_id));
        response.emplace_back("decision",Value("execute"));
        response.emplace_back("source",Value(intent->source));
        response.emplace_back("decided_by",Value(actor.subject));
        response.emplace_back("action_id",Value(std::to_string(receipt.action_id)));
        response.emplace_back("action_state",Value(ActionStateName(receipt.state)));
        if (!SettleDueLocked(world,true,world.Advances(action.rule_id))) response.emplace_back("clock_error",Value(world.clock_error));
        response.emplace_back("result_revision",Value(std::to_string(runtime->GetRevision())));
        return send(Value(std::move(response)));
    }
    if (!manager) return deny("当前身份不能更改控制绑定");
    bool release{};
    if (Member(input,"release") && !common_detail::ReadBool(input,"release",release)) return fail("释放控制需要明确的开关值");
    if (release && !previous) return conflict("对象当前没有控制绑定");
    if (!release && (!exists || !world.UsesRoleActions() || (world.gameplay &&
        std::any_of(world.gameplay->roles.begin(),world.gameplay->roles.end(),[&](const auto& role){return role.actor==number;}))))
        return deny("游玩角色只能通过参与席位和明确接管控制");
    auto disposition=Str(input,"in_flight");
    if (disposition.empty()) disposition="wait";
    if (disposition!="wait" && disposition!="transfer") return fail("在途行动只支持等待或移交");
    std::vector<u64> active;
    Value::Array pending;
    for (const auto& item:runtime->ActiveActions()) if (item.request.actor.value==number) {
        active.push_back(item.action_id);
        Value::Array reserved;
        for (const auto& slot:item.reservations) {
            reserved.emplace_back(Value::Object{{"entity_id",Value(std::to_string(slot.entity.value))},
                {"field_id",MakeDecimalU64(slot.field_id)},{"value",sub_detail::PropToJson(slot.value)}});
        }
        pending.emplace_back(Value::Object{{"action_id",Value(std::to_string(item.action_id))},
            {"rule_id",Value(std::to_string(item.request.rule_id))},{"started_at",MakeDecimalI64(item.started_time)},
            {"reservations",Value(std::move(reserved))}});
    }
    std::optional<narrative::ActorControlBinding> next;
    if (!release) {
        auto& binding=next.emplace();
        binding.binding_id=Str(input,"new_binding_id");
        binding.controller_id=Str(input,"new_controller_id");
        binding.proposer_id=Str(input,"proposer_id");
        const auto mode=Str(input,"mode");
        if (mode=="collaborative") binding.mode=narrative::ControlMode::COLLABORATIVE_PROPOSE_CONFIRM;
        else if (mode=="priority") binding.mode=narrative::ControlMode::ARBITRATED_PRIORITY;
        else if (!mode.empty() && mode!="exclusive") return fail("请选择独占、协作或优先裁定");
        if (const auto* value=Member(input,"priority_order")) {
            const auto* order=std::get_if<Value::Array>(&value->data);
            if (!order) return fail("优先顺序需要身份列表");
            for (const auto& item:*order) {
                const auto* subject=std::get_if<std::string>(&item.data);
                if (!subject || !entitled(*subject)) return deny("每个提议人都需要当前世界的行动权限");
                binding.priority_order.push_back(*subject);
            }
        }
        if (const auto* value=Member(input,"rule_ids")) {
            const auto* rules=std::get_if<Value::Array>(&value->data);
            if (!rules || rules->empty()) return fail("请提供非空的授权范围，或省略以允许本对象的全部行动");
            for (const auto& row:*rules) {
                u64 rule{};
                if (!sub_detail::ReadU64Json(Value(Value::Object{{"n",row}}),"n",rule) ||
                    !valid_rule(rule) || !binding.rules.insert(rule).second) return fail("所选行动无效或重复");
            }
        }
        if (Member(input,"until")) {
            i64 time{};
            if (!sub_detail::ReadI64Json(input,"until",time) || time<=state.time) return fail("控制截止时间需要晚于当前世界时间");
            binding.until=time;
        }
        if (!entitled(binding.controller_id) || (!binding.proposer_id.empty() && !entitled(binding.proposer_id)))
            return deny("目标控制者和提议人需要当前世界的查询和行动权限");
        if (binding.binding_id.empty()) {
            binding.binding_id=authoring::DefinitionId(Value(Value::Array{Value(*key),Value(id),
                MakeDecimalU64(revision),Value(binding.controller_id)}));
        }
        if (!binding.Valid() || binding.binding_id==current_id || !core::ValidUtf8(binding.binding_id,192))
            return fail("请检查控制者、提议人、优先顺序和新的绑定编号");
    } else if (Member(input,"new_controller_id") || Member(input,"new_binding_id") || Member(input,"mode") ||
        Member(input,"proposer_id") || Member(input,"priority_order") || Member(input,"rule_ids") || Member(input,"until"))
        return fail("释放控制时请移除新绑定参数");
    Value::Array discarded;
    for (const auto& item:open) discarded.emplace_back(item.id);
    const auto plan=authoring::DefinitionId(Value(Value::Array{Value(*key),Value(id),Value(current_id),
        MakeDecimalU64(revision),MakeDecimalU64(state.revision),Value(disposition),Value(pending),Value(discarded),
        next?next->Describe(true):Value{}}));
    if (name=="worldloom_plan_control_change") {
        response.emplace_back("plan_id",Value(plan));
        response.emplace_back("next",next?next->Describe(true):Value{});
        response.emplace_back("release",Value(release));
        response.emplace_back("in_flight",Value(disposition));
        response.emplace_back("pending",Value(std::move(pending)));
        response.emplace_back("discarded_intents",Value(std::move(discarded)));
        response.emplace_back("applicable",Value(active.empty() || disposition=="transfer"));
        return send(Value(std::move(response)));
    }
    if (name!="worldloom_apply_control_change" || plan.empty() || Str(input,"plan_id")!=plan ||
        Str(input,"expected_binding_id")!=current_id) return conflict("绑定、待裁定意图或世界状态已变化，请重新规划");
    const auto result=control.Replace(id,current_id,revision,std::move(next),context.business_key.value_or(plan),
        state.revision,disposition,std::move(active));
    if (!result.ok) return conflict(result.error?result.error->reason:"交接未完成");
    if (world.rule_bridge) {
        std::lock_guard binding_lock(world.rule_bridge->mtx);
        if (release) world.rule_bridge->controlled.erase(number);
        else world.rule_bridge->controlled.insert(number);
    }
    return send(Value(Value::Object{{"actor_id",Value(id)},{"bound",Value(!release)},
        {"binding_id",Value(result.new_binding_id)},{"controller_id",Value(result.to_controller)},
        {"handoff_id",Value(result.handoff_id)},{"in_flight",Value(result.disposition)},
        {"discarded_intents",Value(std::move(discarded))},{"revision",MakeDecimalU64(result.new_revision)}}));
}

} // namespace worldloom::apps
