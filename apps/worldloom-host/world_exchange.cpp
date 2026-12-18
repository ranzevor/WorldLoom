#include "studio_support.hpp"
#include "authoring_schema.hpp"
#include "authoring_source.hpp"
#include "../worldloom-runtime/blueprint_play.hpp"

#include <worldloom/core/json_schema.hpp>
#include "../worldloom-runtime/population.hpp"
#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace worldloom::apps {
using namespace studio_detail;
namespace {
using authoring_schema::Str;
using Object=Value::Object;
using Array=Value::Array;

bool AllowedLinkActor(const HostedWorldSession& world,u64 actor) {
    if (!actor || (world.subsystems && world.subsystems->control_handoff.GetControlBinding(std::to_string(actor)))) return false;
    if (!world.UsesRoleActions()) return actor==world.definition_session->WorldDefinition().authority;
    return !world.gameplay || std::none_of(world.gameplay->roles.begin(),world.gameplay->roles.end(),
        [&](const auto& role){return role.actor==actor;});
}

bool EnabledLink(const Value& row) {
    bool enabled{};
    return common_detail::ReadBool(row,"active",enabled) && enabled;
}

u64 LinkRevision(const Value& row) {
    u64 revision{};
    return sub_detail::ReadU64Json(row,"revision",revision)?revision:1;
}

bool BindSchema(const Value& schema,const Value* input,std::string& error) {
    core::JsonSchema contract;
    if (!std::holds_alternative<Object>(schema.data) || !Member(schema,"type") ||
        !core::JsonSchema::Create(schema,contract,&error)) {
        if (error.empty()) error="请为数据格式声明明确的 JSON 类型";
        return false;
    }
    if (!input) return true;
    core::SchemaViolation issue;
    if (contract.Validate(*input,&issue)) return true;
    error=issue.instance_path+" · "+issue.keyword+" · "+issue.message;
    return false;
}

bool CheckExchangePayload(const Value& contract,const std::string& operation,const char* part,
                          const Value& data,std::string& error) {
    const auto* definitions=Member(contract,"operation_contracts");
    const auto* pair=definitions?Member(*definitions,operation):nullptr;
    const auto* spec=pair?Member(*pair,part):nullptr;
    return !spec || BindSchema(*spec,&data,error);
}

bool ReadExchangeContract(const Value& input,Object& fields,const Array* operations,std::string& error) {
    if (const auto* schema=Member(input,"input_schema")) {
        if (!BindSchema(*schema,nullptr,error)) return false;
        fields.emplace_back("input_schema",*schema);
    }
    if (const auto* definitions=Member(input,"operation_contracts")) {
        const auto* table=std::get_if<Object>(&definitions->data);
        if (!table || !operations) {error="请先声明对外操作";return false;}
        for (const auto& [id,spec]:*table) {
            const auto* pair=std::get_if<Object>(&spec.data);
            if (!pair || pair->empty() || std::find(operations->begin(),operations->end(),Value(id))==operations->end()) {
                error="数据格式需要对应已声明的操作 "+id;
                return false;
            }
            for (const auto& [name,part]:*pair) {
                if (name!="input" && name!="result" && name!="rejection") {
                    error="对外操作的格式可声明 input、result 和 rejection";
                    return false;
                }
                if (!BindSchema(part,nullptr,error)) return false;
            }
        }
        fields.emplace_back("operation_contracts",*definitions);
    }
    return true;
}

bool ValidAction(const HostedWorldSession& world,const Value& action) {
    u64 actor{},rule{},target{};
    if (!sub_detail::ReadU64Json(action,"actor",actor) || !actor ||
        !sub_detail::ReadU64Json(action,"rule_id",rule) || !std::in_range<RuleId>(rule) || !rule ||
        (Member(action,"target") && (!sub_detail::ReadU64Json(action,"target",target) || !target))) return false;
    if (!world.ActiveRuntime() || !AllowedLinkActor(world,actor) || !world.ActiveRuntime()->HasRule(static_cast<RuleId>(rule))) return false;
    const auto snapshot=world.ActiveRuntime()->Snapshot();
    const auto live=[&](u64 entity) {
        const auto it=snapshot.entities.find(PersistentIdentity{entity});
        return it!=snapshot.entities.end() && (world.definition_session || !population::Retired(it->second));
    };
    if (!live(actor) || (target && !live(target))) return false;
    if (!world.UsesRoleActions()) return world.Interactive(static_cast<RuleId>(rule));
    return std::any_of(world.rules.begin(),world.rules.end(),[&](const auto& item) {
        return item.rule_id==rule && blueprint_play::IsPlayableAction(item) && blueprint_play::UsesTarget(item)==bool(target) &&
            (!item.arguments.Empty() ? Member(action,"parameters") || std::all_of(item.arguments.ports.begin(),item.arguments.ports.end(),
                [](const auto& port){return port.initial.has_value();}) :
                blueprint_play::NeedsParameter(item)==(Member(action,"parameters")!=nullptr));
    });
}

Value EndpointCatalog(const HostedWorldSession& world,std::string_view needle,u64 after,u64 limit) {
    Array rules,entities;
    const auto snapshot=world.ActiveRuntime()->Snapshot();
    if (!world.UsesRoleActions()) {
        for (const auto id:world.ActiveRuntime()->RegisteredRules()) if (world.Interactive(id))
            rules.emplace_back(Object{{"rule_id",Value(std::to_string(id))},{"title",Value("包行动 #"+std::to_string(id))},
                {"parameters",Value("object")},{"target",Value("optional")}});
    } else for (const auto& rule:world.rules) if (blueprint_play::IsPlayableAction(rule))
        rules.emplace_back(Object{{"rule_id",Value(std::to_string(rule.rule_id))},
            {"title",Value(rule.title.empty()?rule.name:rule.title)},{"name",Value(rule.name)},
            {"parameters",Value(!rule.arguments.Empty()?"object":blueprint_play::NeedsParameter(rule)?"integer":"none")},
            {"arguments",rule.arguments.Empty()?Value(Array{}):rule.arguments.Describe()},
            {"target",Value(blueprint_play::UsesTarget(rule)?"required":"none")}});
    std::map<u64,std::string> selection;
    for (const auto& [key,entity]:snapshot.entities) {
        if (key.value<=after || (!world.definition_session && population::Retired(entity))) continue;
        const auto label=world.entity_labels.find(key);
        const auto text=label==world.entity_labels.end()?std::string{}:label->second.name;
        if (!needle.empty() && text.find(needle)==text.npos && std::to_string(key.value).find(needle)==std::string::npos) continue;
        selection.emplace(key.value,text);
        if (selection.size()>limit+1) selection.erase(std::prev(selection.end()));
    }
    u64 last{};
    for (const auto& [id,text]:selection) {
        if (entities.size()==limit) break;
        entities.emplace_back(Object{{"entity_id",Value(std::to_string(id))},{"name",Value(text)},
            {"actor",Value(AllowedLinkActor(world,id))}});
        last=id;
    }
    Object output{{"world_key",Value(world.world_key)},{"package",Value(!world.UsesRoleActions())},
        {"revision",Value(FormatRevisionU64(snapshot.revision))},{"actions",Value(std::move(rules))},{"objects",Value(std::move(entities))}};
    if (selection.size()>limit) output.emplace_back("next_cursor",Value(std::to_string(last)));
    return Value(std::move(output));
}

bool Fill(Value& parameter,const Value& input) {
    if (auto* object=std::get_if<Object>(&parameter.data)) {
        if (const auto* slot=Member(parameter,"$input")) {
            if (object->size()!=1) return false;
            const auto* value=&input;
            if (const auto* field=std::get_if<std::string>(&slot->data)) {
                if (!field->empty()) value=Member(input,*field);
            } else if (const auto* steps=std::get_if<Array>(&slot->data)) {
                if (steps->size()>32) return false;
                for (const auto& part:*steps) {
                    if (const auto* key=std::get_if<std::string>(&part.data)) value=Member(*value,*key);
                    else {
                        const auto* items=std::get_if<Array>(&value->data);
                        const auto* index=std::get_if<Decimal>(&part.data);
                        u64 at{};
                        if (!items || !index || !ParseJsonInteger(index->text,at) || !at || at>items->size()) return false;
                        value=&(*items)[static_cast<std::size_t>(at-1)];
                    }
                    if (!value) return false;
                }
            } else return false;
            if (!value) return false;
            parameter=*value;
        } else for (auto& [_,part]:*object) if (!Fill(part,input)) return false;
    } else if (auto* list=std::get_if<Array>(&parameter.data)) {
        for (auto& part:*list) if (!Fill(part,input)) return false;
    }
    return true;
}

struct PreparedAction {
    std::unique_ptr<HostedWorldSession> trial;
    WorldSnapshot before;
    ActionRequest action;
    ActionReceipt receipt;
    bool lifecycle{};
    struct Transition {
        WorldSnapshot after;
        ActionRequest request;
        ActionReceipt result;
        std::optional<Value::Array> calculations;
    };
    std::vector<Transition> transitions;

    void Capture(const WorldSnapshot& after,const ActionRequest& request,const ActionReceipt& outcome) {
        Transition step{after,request,outcome,{}};
        if (trial->rule_bridge) step.calculations=std::move(trial->rule_bridge->model_trace);
        transitions.push_back(std::move(step));
    }

    bool Prepare(const package::WorldPackageLoader& loader,HostedWorldSession& world,const Value& operation,
                 const Value& data,std::string& error) {
        if (!ValidAction(world,operation)) {error="当前实例不能执行连接指定的行动";return false;}
        auto* rt=world.ActiveRuntime();
        before=rt->Snapshot();
        trial=authoring::Isolate(world);
        if (!authoring::InstallRuntime(loader,*trial,rt->ExportCheckpoint(),error)) return false;
        u64 actor{},rule{},target{};
        (void)sub_detail::ReadU64Json(operation,"actor",actor);
        (void)sub_detail::ReadU64Json(operation,"rule_id",rule);
        (void)sub_detail::ReadU64Json(operation,"target",target);
        if (blueprint_play::Autonomous(world,actor)) {error="连接不能替自主角色执行行动";return false;}
        action.address=rt->GetAddress();
        action.expected_revision=before.revision;
        action.rule_id=static_cast<RuleId>(rule);
        action.actor=PersistentIdentity{actor};
        action.target=PersistentIdentity{target};
        if (world.ObjectPackage()) {
            Value params;
            const auto* spec=Member(operation,"parameters");
            if (spec) {
                params=*spec;
                if (!Fill(params,data)) {error="连接缺少声明的输入字段";return false;}
            }
            if (!EncodeObjectAction(world,action.rule_id,action.target,spec?&params:nullptr,action.parameters,error)) return false;
        } else if (const auto* spec=Member(operation,"parameters")) {
            auto params=*spec;
            if (!Fill(params,data)) {error="连接缺少声明的输入字段";return false;}
            if (world.definition_session) {
                if (!std::holds_alternative<Object>(params.data) || (trial->generic_shared && trial->generic_shared->privileged_commands.contains(Str(params,"op")))) {
                    error="世界包连接的输入需要明确的业务参数";return false;
                }
                action.parameters=EncodePackageOpParams(authoring_schema::Json(params));
            } else {
                const auto bound=std::find_if(world.rules.begin(),world.rules.end(),[&](const auto& r){return r.rule_id==action.rule_id;});
                if (bound==world.rules.end()) {error="连接法则已变化";return false;}
                if (!bound->arguments.Empty()) {
                    if (!bound->arguments.Encode(&params,action.parameters,error)) return false;
                } else {
                    const auto* text=std::get_if<std::string>(&params.data);
                    action.parameters=text ? *text : authoring_schema::Json(params);
                    i64 parameter{};
                    if (!sub_detail::ParseI64Text(action.parameters,parameter)) {error="此行动需要整数参数";return false;}
                }
            }
        }
        trial->CaptureComputation(action.rule_id);
        action.request_id=trial->next_action_req_seq++;
        receipt=SubmitSessionAction(*trial,action);
        if (!receipt.Succeeded() || (receipt.state!=ActionState::COMPLETED && receipt.state!=ActionState::RUNNING)) {
            error=receipt.reason.empty() ? "连接行动被世界拒绝" : receipt.reason;
            return false;
        }
        Capture(trial->ActiveRuntime()->Snapshot(),action,receipt);
        if (!runtime_detail::SettleDue(*trial,error,[&](const WorldSnapshot&,const WorldSnapshot& after,
                const ActiveLongAction& item,const ActionReceipt& result) {
            Capture(after,item.request,result);
        })) return false;
        receipt.revision=trial->ActiveRuntime()->GetRevision();
        return true;
    }

    void Adopt(HostedWorldSession& world) {
        world.next_action_req_seq=trial->next_action_req_seq;
        if (trial->definition_session) {
            trial->definition_session.swap(world.definition_session);
            trial->projection.swap(world.projection);
            trial->generic_shared.swap(world.generic_shared);
            trial->loaded_native_libs.swap(world.loaded_native_libs);
            trial->loaded_wasm_modules.swap(world.loaded_wasm_modules);
            trial->loaded_workers.swap(world.loaded_workers);
        } else {
            trial->rule_bridge.swap(world.rule_bridge);
            trial->runtime.swap(world.runtime);
            trial->action_terms.swap(world.action_terms);
            if (world.clock_error.starts_with("持续行动")) world.clock_error.clear();
        }
    }
};

} // namespace

CommonToolResult WorldLoomHostApp::ExchangeOperation(std::string_view name,const CommonRequestContext& context,
        const CommonPrincipalRef& actor,const Value& input) {
    using authoring_schema::Str;
    const auto& scope=context.scope;
    const auto fail=[&](std::string message,ServiceErrorCode code=ServiceErrorCode::WL_SCHEMA_INVALID) {
        CommonToolResult result;
        result.error=CommonServiceError::Make(code,"execute",std::move(message),{scope.world.value_or(scope.project)});
        return result;
    };
    const auto reject=[&](std::string error){return fail(std::move(error),ServiceErrorCode::WL_RULE_REJECTED);};
    const auto conflict=[&](std::string error){return fail(std::move(error),ServiceErrorCode::WL_REVISION_CONFLICT);};
    const auto deny=[&](){return fail("当前身份无法使用这条连接",ServiceErrorCode::WL_AUTH_DENIED);};
    const auto answer=[&](Value output) {
        CommonToolResult result;
        result.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(output)};
        return result;
    };
    if (!scope.world || !scope.branch || !scope.instance) return fail("连接需要明确的世界、实例和分支");
    const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
    const auto id=Str(input,"connection_id");
    const bool catalog=name=="worldloom_get_connection_endpoints" || name=="worldloom_list_world_connections" ||
        name=="worldloom_list_external_connections";
    if (!key || (!catalog && (id.empty() || !ValidUtf8(id,128)))) return fail("需要正确的目标范围和连接标识");
    std::unique_lock storage(storage_mutex_);
    std::unique_lock lock(worlds_mutex_);
    const auto found=worlds_.find(*key);
    if (found==worlds_.end() || !found->second.ActiveRuntime()) return fail("连接源世界不存在");
    auto& source=found->second;
    const auto allowed=[&](const HostedWorldSession& world,std::string_view permission) {
        return CanAccessHostedWorld(actor,world,permission);
    };
    if (!allowed(source,"world:query")) return deny();
    const auto durable=[&](Value output) {
        lock.unlock();
        if (!config_.data_dir.empty()) {
            std::string issue;
            if (!SaveWithStorageLock(config_.data_dir,&issue)) {
                persistence_failed_.store(true);
                return fail(issue.empty() ? "连接已变更但无法写入存储" : issue,ServiceErrorCode::WL_EXECUTION_FAILED);
            }
        }
        return answer(std::move(output));
    };
    const auto definition=[&](const HostedWorldSession& world) {
        Value data;
        std::string reason;
        if (!authoring_source::ResolveWorld(world,wb_,package_loader_,data,reason)) return std::string{};
        return authoring::DefinitionId(data);
    };
    const auto stored=source.connections.find(id);
    const bool journal=name=="worldloom_list_connection_operations";
    const bool external=journal ? stored!=source.connections.end() && Str(stored->second,"kind")=="external" :
        name.find("_external_")!=std::string_view::npos;
    const auto kind=external ? "external" : "world";
    const bool manager=allowed(source,external?"external:manage":"connection:manage");
    const auto participant=[&](const Value& row) {
        if (external) return actor.subject==Str(row,"provider_id") || allowed(source,"external:execute");
        const auto at=worlds_.find(Str(row,"target"));
        return at!=worlds_.end() && at->second.ActiveRuntime() && allowed(source,"world:action") &&
               allowed(at->second,"world:action") && allowed(at->second,"world:query");
    };
    const bool directory=name=="worldloom_list_world_connections" || name=="worldloom_list_external_connections";
    const auto scoped=[&](const Value& row) {
        return Str(row,"kind")==kind && (manager || participant(row));
    };
    std::map<std::string,std::string> definitions;
    const auto matches=[&](const HostedWorldSession& world,const std::string& pin) {
        auto [it,fresh]=definitions.try_emplace(world.world_key);
        if (fresh) it->second=definition(world);
        return !pin.empty() && pin==it->second;
    };
    const auto applicable=[&](const Value& row) {
        if (!matches(source,Str(row,"source_definition"))) return false;
        if (external) {
            const auto* inbound=Member(row,"input_action");
            return !inbound || ValidAction(source,*inbound);
        }
        const auto target=worlds_.find(Str(row,"target"));
        const auto* a=Member(row,"source_action");
        const auto* b=Member(row,"target_action");
        return target!=worlds_.end() && target->second.ActiveRuntime() && a && b &&
            matches(target->second,Str(row,"target_definition")) && ValidAction(source,*a) && ValidAction(target->second,*b);
    };
    struct OperationsView {Array stamps;u64 pending{};};
    std::map<std::string,OperationsView> activity;
    const bool view_activity=allowed(source,"operation:read");
    if (view_activity && (directory || name.starts_with("worldloom_get_") || name.starts_with("worldloom_set_"))) {
        for (const auto& [operation,item]:source.exchange_operations) {
            const auto endpoint=Str(item,"connection_id");
            if (!directory && endpoint!=id) continue;
            const auto link=source.connections.find(endpoint);
            if (link==source.connections.end() || Str(link->second,"kind")!=kind ||
                (!manager && actor.subject!=Str(item,"requester") && actor.subject!=Str(link->second,"provider_id"))) continue;
            auto& view=activity[endpoint];
            const auto status=Str(item,"status");
            view.stamps.emplace_back(Array{Value(operation),Value(status)});
            if (status=="pending") ++view.pending;
        }
    }
    const auto present=[&](const Value& row) {
        auto result=std::get<Object>(row.data);
        const bool assigned=external && actor.subject==Str(row,"provider_id");
        if (!manager && !assigned) std::erase_if(result,[](const auto& item){
            return item.first=="provider_id" || item.first=="input_action" ||
                item.first=="source_action" || item.first=="target_action";
        });
        UpsertField(result,"revision",Value(FormatRevisionU64(LinkRevision(row))));
        if (view_activity) {
            const auto& activity_row=activity[Str(row,"connection_id")];
            result.emplace_back("operations_version",Value(authoring::DefinitionId(Value(activity_row.stamps))));
            result.emplace_back("operation_count",MakeDecimalU64(static_cast<u64>(activity_row.stamps.size())));
            result.emplace_back("pending_count",MakeDecimalU64(activity_row.pending));
        }
        result.emplace_back("can_manage",Value(manager));
        result.emplace_back("can_submit",Value(external?allowed(source,"external:execute"):participant(row)));
        result.emplace_back("can_input",Value(assigned && allowed(source,"external:input") && Member(row,"input_action")!=nullptr));
        result.emplace_back("can_respond",Value(assigned && allowed(source,"external:execute")));
        result.emplace_back("available",Value(EnabledLink(row) && applicable(row)));
        return Value(std::move(result));
    };
    if (directory || journal || name=="worldloom_get_connection_endpoints") {
        u64 limit=64;
        const auto cursor=Str(input,"cursor");
        if ((Member(input,"limit") && (!sub_detail::ReadU64Json(input,"limit",limit) || !limit || limit>256)) ||
            (Member(input,"cursor") && cursor.empty())) return fail("每次可读取 1 至 256 项，请使用上页返回的游标");
        if (name=="worldloom_get_connection_endpoints") {
            if ((!allowed(source,"connection:manage") && !allowed(source,"external:manage")) ||
                !allowed(source,"draft:edit") || !allowed(source,"world:action")) return deny();
            u64 after{};
            if (!cursor.empty() && !ParseRevisionU64(cursor,after)) return fail("对象游标无效");
            return answer(EndpointCatalog(source,Str(input,"search"),after,limit));
        }
        Array page;
        bool more=false;
        std::string last;
        if (directory) {
            for (auto it=source.connections.upper_bound(cursor);it!=source.connections.end();++it) {
                if (!scoped(it->second)) continue;
                if (page.size()==limit) {more=true;break;}
                page.push_back(present(it->second));
                last=it->first;
            }
        } else {
            if (stored==source.connections.end() || !scoped(stored->second) || !allowed(source,"operation:read")) return deny();
            const bool provider=actor.subject==Str(stored->second,"provider_id");
            const auto filter=Str(input,"kind"),status=Str(input,"status");
            for (auto it=source.exchange_operations.upper_bound(cursor);it!=source.exchange_operations.end();++it) {
                const auto& row=it->second;
                if (Str(row,"connection_id")!=id || (!manager && !provider && Str(row,"requester")!=actor.subject) ||
                    (!filter.empty() && filter!=Str(row,"kind")) || (!status.empty() && Str(row,"status")!=status)) continue;
                if (page.size()==limit) {more=true;break;}
                auto item=std::get<Object>(row.data);
                item.emplace_back("can_withdraw",Value((manager || actor.subject==Str(row,"requester")) &&
                    Str(row,"kind")=="outbound" && Str(row,"status")=="pending" && allowed(source,"external:execute")));
                page.emplace_back(std::move(item));
                last=it->first;
            }
        }
        Object response{{"items",Value(std::move(page))}};
        if (more) response.emplace_back("next_cursor",Value(last));
        return answer(Value(std::move(response)));
    }
    const bool creating=name.starts_with("worldloom_plan_") || name.starts_with("worldloom_apply_");
    if (!creating && (stored==source.connections.end() || Str(stored->second,"kind")!=kind)) return fail("连接不可用");
    if (creating) {
        if (!allowed(source,external ? "external:manage" : "connection:manage") || !allowed(source,"world:action")) return deny();
        if (stored!=source.connections.end()) return conflict("连接标识已存在");
        const auto boundary=definition(source);
        if (boundary.empty()) return conflict("源世界缺少可固定的定义");
        Object contract{{"kind",Value(kind)},{"connection_id",Value(id)},{"source",Value(*key)},
            {"source_definition",Value(boundary)}};
        if (external) {
            const auto provider=Str(input,"provider_id"),system=Str(input,"target_system");
            if (system.empty() || provider.empty() || wb_.Authorization().ProposalsOnly({config_.authority,provider}) || provider.starts_with("player:"))
                return fail("外部连接需要系统标识和提供者身份");
            const auto* inbound=Member(input,"input_action");
            const auto* outbound=Member(input,"operations");
            const auto* operations=outbound ? std::get_if<Array>(&outbound->data) : nullptr;
            if (!inbound && (!operations || operations->empty())) return fail("请选择输入行动或对外操作");
            if (inbound && !ValidAction(source,*inbound)) return fail("输入行动不适用于当前世界");
            if (outbound && (!operations || operations->size()>128 ||
                std::any_of(operations->begin(),operations->end(),[](const auto& value) {
                    const auto* op=std::get_if<std::string>(&value.data);
                    return !op || op->empty();
                }))) return fail("对外操作需要非空的标识列表");
            contract.emplace_back("provider_id",Value(provider));
            contract.emplace_back("target_system",Value(system));
            if (inbound) contract.emplace_back("input_action",*inbound);
            if (outbound) {
                std::set<std::string> unique;
                for (const auto& operation:*operations)
                    if (!unique.insert(std::get<std::string>(operation.data)).second) return fail("对外操作标识重复");
                contract.emplace_back("operations",*outbound);
            }
            if (!inbound && (Member(input,"expected_unit") || Member(input,"unit_divisor") || Member(input,"input_schema")))
                return fail("请先声明接收外部输入的行动");
            std::string issue;
            if (!ReadExchangeContract(input,contract,operations,issue)) return fail(issue);
            if (const auto* unit=Member(input,"expected_unit")) {
                if (Str(input,"expected_unit").empty()) return fail("缺少有效单位");
                contract.emplace_back("expected_unit",*unit);
            }
            if (Member(input,"unit_divisor")) {
                i64 divisor{};
                if (!sub_detail::ReadI64Json(input,"unit_divisor",divisor) || divisor<=0 || !Member(input,"expected_unit"))
                    return fail("换算需要声明单位和正整数除数");
                contract.emplace_back("unit_divisor",MakeDecimalI64(divisor));
            }
        } else {
            if (Str(input,"source_world")!=source.world_id || Str(input,"source_branch")!=source.branch_id)
                return fail("源世界必须与调用范围一致");
            const auto dest=Str(input,"target_world")+"@"+Str(input,"target_branch");
            const auto other=worlds_.find(dest);
            if (other==worlds_.end() || dest==*key || !other->second.ActiveRuntime()) return fail("请选择不同的目标实例");
            const auto& target=other->second;
            if (!allowed(target,"connection:manage") || !allowed(target,"world:action") || !allowed(target,"world:query")) return deny();
            const auto destination=definition(target);
            const auto* a=Member(input,"source_action");
            const auto* b=Member(input,"target_action");
            if (!a || !b || !ValidAction(source,*a) || !ValidAction(target,*b) || destination.empty())
                return fail("请为两端分别选择有效的行动与行动者");
            contract.emplace_back("target",Value(dest));
            contract.emplace_back("target_definition",Value(destination));
            contract.emplace_back("source_action",*a);
            contract.emplace_back("target_action",*b);
            std::string issue;
            if (!ReadExchangeContract(input,contract,nullptr,issue)) return fail(issue);
        }
        const auto plan=authoring::DefinitionId(Value(contract));
        if (plan.empty()) return fail("连接无法固定为确定版本");
        const bool apply=name.starts_with("worldloom_apply_");
        contract.emplace_back("plan_id",Value(plan));
        contract.emplace_back("active",Value(apply));
        contract.emplace_back("revision",Value("1"));
        if (!apply) return answer(Value(std::move(contract)));
        if (Str(input,"plan_id")!=plan) return conflict("连接或世界定义发生改变");
        Value record(std::move(contract));
        source.connections.emplace(id,record);
        return durable(std::move(record));
    }

    const auto& contract=stored->second;
    if (name=="worldloom_set_world_connection" || name=="worldloom_set_external_connection") {
        if (!manager) return deny();
        u64 expected{};
        bool enabled{};
        if (!sub_detail::ReadU64Json(input,"expected_revision",expected) ||
            !common_detail::ReadBool(input,"enabled",enabled)) return fail("连接变更需要当前修订和开关状态");
        if (LinkRevision(contract)!=expected || expected==(std::numeric_limits<u64>::max)())
            return conflict("连接修订已变化");
        if (enabled && (!allowed(source,"world:action") || !applicable(contract)))
            return conflict("当前定义或行动权限不再支持这条连接");
        if (enabled && !external && !allowed(worlds_.at(Str(contract,"target")),"connection:manage")) return deny();
        if (EnabledLink(contract)==enabled) return answer(present(contract));
        auto& row=std::get<Object>(stored->second.data);
        UpsertField(row,"active",Value(enabled));
        UpsertField(row,"revision",Value(FormatRevisionU64(expected+1)));
        return durable(present(contract));
    }
    const auto provider=actor.subject==Str(contract,"provider_id");
    if (name=="worldloom_get_world_connection" || name=="worldloom_get_external_connection") {
        if (!scoped(contract)) return deny();
        return answer(present(contract));
    }
    const auto identify=[&](std::string_view action,std::string_view identity){
        return authoring::DefinitionId(Value(Array{Value(id),Value(std::string(action)),Value(std::string(identity))}));
    };
    auto& records=source.exchange_operations;
    if (name=="worldloom_get_external_operation") {
        if (!provider && !manager && !allowed(source,"external:execute")) return deny();
        const auto operation=Str(input,"operation_id");
        const auto readable=[&](const Value& entry){
            return Str(entry,"connection_id")==id && Str(entry,"kind")=="outbound" &&
                   (provider || manager || Str(entry,"requester")==actor.subject);
        };
        if (!operation.empty()) {
            const auto hit=records.find(operation);
            if (hit==records.end() || !readable(hit->second)) return fail("找不到操作记录");
            return answer(hit->second);
        }
        Array waiting;
        for (const auto& [_,row]:records) if (readable(row) && Str(row,"status")=="pending") {
            waiting.push_back(row);
            if (waiting.size()==128) break;
        }
        return answer(Value(Object{{"pending",Value(std::move(waiting))}}));
    }
    if (name=="worldloom_submit_external_operation") {
        if (!allowed(source,"external:execute")) return deny();
        const auto mode=Str(input,"op");
        if (mode=="submit") {
            if (!EnabledLink(contract)) return conflict("连接已暂停");
            if (!applicable(contract)) return conflict("连接定义或行动已变化");
            const auto operation=Str(input,"operation");
            const auto* declared=Member(contract,"operations");
            const auto* operations=declared ? std::get_if<Array>(&declared->data) : nullptr;
            const auto* body=Member(input,"input");
            if (!body || !operations || std::find(operations->begin(),operations->end(),Value(operation))==operations->end() ||
                !context.business_key || context.business_key->empty()) return fail("请选择已声明操作、输入和业务标识");
            std::string issue;
            if (!CheckExchangePayload(contract,operation,"input",*body,issue)) return fail("请求数据格式不符 · "+issue);
            const auto operation_id=identify("outbound",*context.business_key);
            if (operation_id.empty()) return fail("无法识别请求");
            const auto hit=records.find(operation_id);
            if (hit!=records.end()) {
                const auto* old=Member(hit->second,"input");
                if (!old || *old!=*body || Str(hit->second,"operation")!=operation || Str(hit->second,"requester")!=actor.subject)
                    return conflict("业务标识已对应另一项外部请求");
                return answer(hit->second);
            }
            Value record(Object{{"kind",Value("outbound")},{"operation_id",Value(operation_id)},{"status",Value("pending")},
                {"requester",Value(actor.subject)},{"connection_id",Value(id)},{"operation",Value(operation)},{"input",*body},
                {"submitted_at",Value(CurrentIso8601Utc())},{"plan_id",Value(Str(contract,"plan_id"))},
                {"connection_revision",Value(FormatRevisionU64(LinkRevision(contract)))}});
            records.emplace(operation_id,record);
            return durable(std::move(record));
        }
        const auto hit=records.find(Str(input,"operation_id"));
        if (mode=="withdraw") {
            if (hit==records.end() || Str(hit->second,"connection_id")!=id || Str(hit->second,"kind")!="outbound" ||
                (!manager && actor.subject!=Str(hit->second,"requester"))) return deny();
            if (Str(hit->second,"status")!="pending") return conflict("只能撤回尚未完成的操作");
            auto& data=std::get<Object>(hit->second.data);
            UpsertField(data,"status",Value("withdrawn"));
            data.emplace_back("completed_at",Value(CurrentIso8601Utc()));
            return durable(hit->second);
        }
        if (!provider) return deny();
        const auto* result=Member(input,"result");
        if (hit==records.end() || Str(hit->second,"connection_id")!=id || Str(hit->second,"kind")!="outbound" ||
            (mode!="complete" && mode!="reject") || !result) return fail("需要当前连接的操作编号、处理决定和结果");
        if (Str(hit->second,"status")!="pending") return conflict("外部操作已经处理");
        std::string issue;
        if (!CheckExchangePayload(contract,Str(hit->second,"operation"),mode=="complete"?"result":"rejection",*result,issue))
            return fail("处理结果格式不符 · "+issue);
        auto& fields=std::get<Object>(hit->second.data);
        UpsertField(fields,"status",Value(mode=="complete" ? "completed" : "rejected"));
        fields.emplace_back("result",*result);
        fields.emplace_back("completed_at",Value(CurrentIso8601Utc()));
        return durable(hit->second);
    }
    if (!EnabledLink(contract)) return conflict("连接已暂停");
    if (definition(source)!=Str(contract,"source_definition")) return conflict("源世界定义已改变，请重新建立连接");
    PreparedAction first,second;
    HostedWorldSession* target=nullptr;
    Value payload;
    std::string receipt_id,error;
    Object receipt{{"connection_id",Value(id)}};
    if (external) {
        if (!provider || !allowed(source,"external:input")) return deny();
        const auto record=Str(input,"record_id");
        const auto* inbound=Member(contract,"input_action");
        const auto* raw=Member(input,"raw_value");
        const auto unit=Str(input,"raw_unit");
        u64 revision{};
        i64 occurred{},received{};
        if (!inbound || record.empty() || !raw || !sub_detail::ReadU64Json(input,"revision",revision) || !revision ||
            !sub_detail::ReadI64Json(input,"occurred_tick",occurred) || !sub_detail::ReadI64Json(input,"received_tick",received) ||
            occurred>received || (Member(contract,"expected_unit") && Str(contract,"expected_unit")!=unit))
            return fail("请指定外部记录、修订、原始值、匹配的单位和先后有序的发生与接收时刻");
        const auto digest=authoring::DefinitionId(input);
        if (digest.empty()) return fail("外部记录无法固定为确定内容");
        receipt_id=identify("inbound",authoring_schema::Json(Value(Array{Value(record),Value(FormatRevisionU64(revision))})));
        if (receipt_id.empty()) return fail("记录编号过长");
        if (const auto hit=records.find(receipt_id);hit!=records.end()) {
            if (Str(hit->second,"digest")==digest) return answer(hit->second);
            return conflict("同一外部记录和修订已有不同内容");
        }
        for (const auto& [_,prior]:records) {
            if (Str(prior,"kind")!="inbound" || Str(prior,"connection_id")!=id || Str(prior,"record_id")!=record) continue;
            u64 old{};
            if (Str(prior,"digest")==digest) return answer(prior);
            if (!sub_detail::ReadU64Json(prior,"revision",old) || revision<=old)
                return conflict("外部记录的修订没有前进");
        }
        if (const auto* schema=Member(contract,"input_schema");schema && !BindSchema(*schema,raw,error))
            return fail("原始数据格式不符 · "+error);
        auto value=*raw;
        if (Member(contract,"unit_divisor")) {
            i64 n{},divisor{};
            if (!sub_detail::ReadI64Json(input,"raw_value",n) || !sub_detail::ReadI64Json(contract,"unit_divisor",divisor) ||
                divisor<=0 || n%divisor) return fail("本次单位换算无法得到精确整数");
            value=MakeDecimalI64(n/divisor);
        }
        payload=Value(Object{{"value",value},{"record_id",Value(record)},{"revision",MakeDecimalU64(revision)},
            {"occurred_tick",MakeDecimalI64(occurred)},{"received_tick",MakeDecimalI64(received)}});
        if (!first.Prepare(package_loader_,source,*inbound,payload,error)) return reject(error);
        receipt.emplace_back("kind",Value("inbound"));
        receipt.emplace_back("digest",Value(digest));
        receipt.emplace_back("revision",MakeDecimalU64(revision));
        receipt.emplace_back("record_id",Value(record));
        receipt.emplace_back("occurred_tick",Value(std::to_string(occurred)));
        receipt.emplace_back("received_tick",Value(std::to_string(received)));
        receipt.emplace_back("raw_unit",Value(unit));
        receipt.emplace_back("raw_value",*raw);
        receipt.emplace_back("adopted_value",std::move(value));
    } else {
        const auto other=worlds_.find(Str(contract,"target"));
        const auto identity=Str(input,"unique_identity");
        const auto* body=Member(input,"input");
        if (other==worlds_.end() || !body || identity.empty()) return fail("需要有效连接、唯一业务身份和正式输入");
        if (const auto* schema=Member(contract,"input_schema");schema && !BindSchema(*schema,body,error))
            return fail("交换数据格式不符 · "+error);
        target=&other->second;
        if (!target->ActiveRuntime()) return conflict("目标实例当前不可用");
        if (!allowed(source,"world:action") || !allowed(*target,"world:action") || !allowed(*target,"world:query")) return deny();
        receipt_id=identify("exchange",identity);
        const auto digest=authoring::DefinitionId(*body);
        if (digest.empty() || receipt_id.empty()) return fail("连接操作缺少可固定的业务输入");
        if (const auto hit=records.find(receipt_id);hit!=records.end()) {
            if (!manager && actor.subject!=Str(hit->second,"requester")) return deny();
            if (Str(hit->second,"digest")!=digest) return conflict("业务身份对应的操作输入发生改变");
            return answer(hit->second);
        }
        if (definition(*target)!=Str(contract,"target_definition")) return conflict("目标定义已变化，请重新建立连接");
        const auto* a=Member(contract,"source_action");
        const auto* b=Member(contract,"target_action");
        if (!a || !b) return fail("连接缺少行动定义");
        if (!first.Prepare(package_loader_,source,*a,*body,error) ||
            !second.Prepare(package_loader_,*target,*b,*body,error)) return reject(error);
        receipt.emplace_back("kind",Value("exchange"));
        receipt.emplace_back("unique_identity",Value(identity));
        receipt.emplace_back("digest",Value(digest));
        receipt.emplace_back("target_revision",Value(FormatRevisionU64(second.receipt.revision)));
        receipt.emplace_back("target_action",Value(FormatRevisionU64(second.receipt.action_id)));
        receipt.emplace_back("target_state",Value(ActionStateName(second.receipt.state)));
    }
    receipt.emplace_back("connection_revision",Value(FormatRevisionU64(LinkRevision(contract))));
    receipt.emplace_back("status",Value("committed"));
    receipt.emplace_back("source_revision",Value(FormatRevisionU64(first.receipt.revision)));
    receipt.emplace_back("source_action",Value(FormatRevisionU64(first.receipt.action_id)));
    receipt.emplace_back("source_state",Value(ActionStateName(first.receipt.state)));
    receipt.emplace_back("operation_id",Value(receipt_id));
    const auto decision=config_.data_dir/"pair.pending";
    receipt.emplace_back("requester",Value(actor.subject));
    receipt.emplace_back("completed_at",Value(CurrentIso8601Utc()));
    receipt.emplace_back("plan_id",Value(Str(contract,"plan_id")));
    auto record=Value(std::move(receipt));
    if (!config_.data_dir.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(decision,ec) || ec) return conflict("存储仍有待处理的世界交换");
        std::optional<WorldCheckpoint> destination;
        if (target) destination=second.trial->ActiveRuntime()->ExportCheckpoint();
        const auto saved=WritePairDecision(decision,first.trial->ActiveRuntime()->ExportCheckpoint(),
                                             destination?&*destination:nullptr,record);
        if (saved.error_code!=ErrorCode::SUCCESS) {
            if (saved.replaced) persistence_failed_.store(true);
            return fail("交换操作无法写入存储",ServiceErrorCode::WL_EXECUTION_FAILED);
        }
    }
    first.lifecycle=ext_wb_.Lifecycle().GetWorldRuntime()==source.ActiveRuntime();
    if (target) second.lifecycle=ext_wb_.Lifecycle().GetWorldRuntime()==target->ActiveRuntime();
    first.Adopt(source);
    if (target) second.Adopt(*target);
    records.insert_or_assign(receipt_id,record);
    const auto notify=[&](HostedWorldSession& scene,PreparedAction& applied) {
        RebindRestoredRuntimeLocked(scene,applied.lifecycle);
        const WorldSnapshot* prior=&applied.before;
        for (auto& step:applied.transitions) {
            if (scene.rule_bridge) scene.rule_bridge->model_trace=std::move(step.calculations);
            RecordSnapshotTransitionLocked(scene,*prior,step.after,step.result.action_id,step.request.rule_id,
                step.request.actor,step.request.target,prior==&applied.before ? actor.subject : "world-clock",
                step.result.state==ActionState::RUNNING);
            prior=&step.after;
        }
        if (scene.projection) scene.projection->SyncFromSnapshot(*prior);
        PersistSessionDeltaLocked(scene,applied.before,*prior);
        if (scene.runtime && scene.gameplay && !applied.transitions.empty())
            (void)SettleDueLocked(scene,true,scene.Advances(applied.transitions.front().request.rule_id));
    };
    notify(source,first);
    if (target) notify(*target,second);
    auto response=durable(std::move(record));
    if (response.Succeeded() && !config_.data_dir.empty() && !RetirePairDecision(decision)) {
        persistence_failed_.store(true);
        return fail("操作已采用，存储仍有待处理的连接决定",ServiceErrorCode::WL_EXECUTION_FAILED);
    }
    return response;
}

} // namespace worldloom::apps
