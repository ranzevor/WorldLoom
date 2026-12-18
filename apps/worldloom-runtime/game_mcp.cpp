#include "agent_protocol.hpp"
#include "runtime_support.hpp"
#include "game_server.hpp"

#include <algorithm>
#include <worldloom/core/sha256.hpp>

namespace worldloom::apps {
using namespace agent_protocol;

namespace {

std::string PassText(const Value& in,std::string_view key) {
    std::string out;
    (void)common_detail::ReadString(in,key,out);
    return out;
}

void ScopeResult(Value& response,const CompanionPass& pass) {
    auto* body=std::get_if<Value::Object>(&response.data);
    if (!body) return;
    const auto prefix=pass.Prefix();
    const auto identify=[&](Value& row) {
        auto* fields=std::get_if<Value::Object>(&row.data);
        if (!fields) return false;
        for (auto& [name,item]:*fields) if (name=="request_id" || name=="id") {
            auto* text=std::get_if<std::string>(&item.data);
            if (text && text->starts_with(prefix)) {text->erase(0,prefix.size());return true;}
        }
        return false;
    };
    Value::Object scope;
    for (auto& [name,data]:*body) {
        if (name=="lease_id" || name=="connection_id" || name=="takeover" || name=="player" ||
            name=="choices" || name=="player_choices" || name=="player_role" || name=="player_role_id") continue;
        if ((name=="delegation" || name=="running") && !identify(data)) continue;
        if (name=="request_id" || name=="assignment_id") {
            auto* text=std::get_if<std::string>(&data.data);
            if (!text || !text->starts_with(prefix)) continue;
            text->erase(0,prefix.size());
        }
        if (name=="receipts" || name=="turn_history") {
            Value::Array filtered;
            if (auto* rows=std::get_if<Value::Array>(&data.data)) {
                for (auto& row:*rows) if (identify(row)) {
                    auto& fields=std::get<Value::Object>(row.data);
                    std::erase_if(fields,[&](auto& field){
                        if (field.first!="assignment_id") return false;
                        const auto* text=std::get_if<std::string>(&field.second.data);
                        return !text || !text->starts_with(prefix);
                    });
                    for (auto& [key,value]:fields) if (key=="assignment_id")
                        std::get<std::string>(value.data).erase(0,prefix.size());
                    filtered.push_back(std::move(row));
                }
            }
            data=Value(std::move(filtered));
        }
        scope.emplace_back(std::move(name),std::move(data));
    }
    *body=std::move(scope);
    body->emplace_back("access",Value(pass.action?"act":"observe"));
}

void AssignmentResource(std::vector<external::McpRequestTools::Resource>& entries,const RuntimeWorld& world,
                        const std::optional<Value>& assignment) {
    if (!assignment) return;
    std::string revision;
    if (CanonicalJsonSha256Hex(*assignment,revision,nullptr,runtime_detail::HostJsonLimits())!=JsonError::NONE) return;
    entries.push_back({Reference("assignment",world.world_key),world.title+" · 队友委托",
        "目标队列、已用成本、轮次与对应的行动回执",std::move(revision)});
}

agent_protocol::Tool CompanionDescriptor(bool action,std::vector<const PlayExtension*> providers) {
    auto tool=PlayTool(std::move(providers));
    tool.description=action?"已授权的独立队友。仅操作授权时选定的角色。行动与委托请给出 1 至 90 字的 request_id，重复请求按本次授权读取已有结果。"
        "prepare 按视图选区准备行动，plan 仅规划，act 执行规则、动作序列或目标，delegate 按目标队列或职责逐轮行动。pause 暂停，resume 按 expected_turn 继续。"
        "receipt、receipts、assignment、cancel 只访问本次授权发起的请求。"
        :"已授权的独立队友。status 读取角色观察，recall 查询认知，sample 采样可见图层，route 查询关系路径，prepare 按视图准备行动，plan 规划可达目标。";
    for (auto& [name,item]:std::get<Value::Object>(tool.schema.data)) {
        if (name!="properties") continue;
        auto& fields=std::get<Value::Object>(item.data);
        std::erase_if(fields,[&](const auto& field) {
            const auto& key=field.first;
            if (key=="lease_id") return true;
            return !action && key!="interaction" && key!="world_key" && key!="op" && key!="mode" && key!="query" && key!="directive" &&
                key!="goal" && key!="role_id" && key!="expected_revision" && key!="request_id";
        });
        for (auto& [key,property]:fields) {
            if (key=="mode") property=Choice({"companion"});
            if (key=="op") property=action?
                Choice({"status","prepare","recall","sample","route","plan","act","delegate","pause","resume","assignment","receipt","receipts","cancel"}):
                Choice({"status","prepare","recall","sample","route","plan"});
        }
    }
    return tool;
}
} // namespace

std::vector<const PlayExtension*> PlayerRuntime::PlayerServices(const core::CommonPrincipalRef& actor,
                                                                std::string_view key) {
    std::vector<const PlayExtension*> entries;
    std::lock_guard guard(worlds_mutex_);
    const auto visit=[&](RuntimeWorld& world) {
        if (world.play && world.ActiveRuntime() && CanAccessHostedWorld(actor,world,"world:query") &&
            std::find(entries.begin(),entries.end(),world.play)==entries.end())
            entries.push_back(world.play);
    };
    if (key.empty()) VisitWorldsLocked(visit);
    else if (auto* world=LookupWorldLocked(std::string(key))) visit(*world);
    return entries;
}

external::McpRequestTools PlayerRuntime::CompanionTools(std::shared_ptr<CompanionPass> pass) {
    using Hooks=external::McpRequestTools;
    using Caller=Hooks::Caller;
    Hooks hooks;
    hooks.discover=[this,pass](const Caller&,Value::Object& response,std::string_view) {
        bool service=false;
        for (auto& [name,data]:response) {
            if (name=="serviceProfiles") data=Value(Value::Array{});
            if (name=="serverInfo") service=true;
            if (name=="tools") {
                auto description=CompanionDescriptor(pass->action,PlayerServices(pass->player,pass->world)).Descriptor();
                for (auto& [key,reply]:std::get<Value::Object>(description.data)) if (key=="outputSchema") {
                    for (auto& [field,value]:std::get<Value::Object>(reply.data)) if (field=="properties")
                        std::erase_if(std::get<Value::Object>(value.data),[](const auto& member) {
                            return member.first=="player" || member.first=="choices" ||
                                member.first=="lease_id" || member.first=="takeover";
                        });
                }
                data=Value(Value::Array{std::move(description)});
            }
        }
        if (service) response.emplace_back("worldloomCompanion",Value(Value::Object{
            {"world_key",Value(pass->world)},{"role_id",Value(pass->role)},{"actor_id",Value(std::to_string(pass->actor))},
            {"access",Value(pass->action?"act":"observe")},{"label",Value(pass->label)}}));
    };
    hooks.call=[this,pass](const Caller&,std::string_view name,const Value& args,std::string_view,
                           Hooks::Cancellation cancel)->std::optional<Hooks::Reply> {
        const auto deny=[](int status,const std::string& code,const std::string& reason) {
            return Hooks::Reply{Value(Value::Object{{"ok",Value(false)},{"error",Value(reason)},
                {"code",Value(code)},{"status",DecI64(status)}}),true};
        };
        if (name!=kPlay || PassText(args,"world_key")!=pass->world || Member(args,"lease_id") ||
            (Member(args,"mode") && PassText(args,"mode")!="companion"))
            return deny(403,"forbidden","本次授权只适用于指定世界的队友");
        if (auto issue=agent_protocol::Validate(CompanionDescriptor(pass->action,PlayerServices(pass->player,pass->world)),args))
            return deny(issue->status,issue->code,issue->error);
        const auto op=PassText(args,"op");
        const auto request=PassText(args,"request_id");
        if ((op=="act" || op=="delegate" || Member(args,"request_id")) &&
            (request.empty() || !ValidUtf8(request,90))) return deny(400,"request_id","请填写 1 至 90 字的请求编号");
        auto command=args;
        auto& fields=std::get<Value::Object>(command.data);
        if (!Member(command,"mode")) fields.emplace_back("mode",Value("companion"));
        for (auto& [key,data]:fields) if (key=="request_id") data=Value(pass->Prefix()+request);
        auto result=PlayAgent(pass->player,command,std::move(cancel),pass);
        if (result.status!=200) return deny(result.status,result.code,result.error);
        ScopeResult(result.body,*pass);
        if (!Member(result.body,"ok") && std::holds_alternative<Value::Object>(result.body.data))
            std::get<Value::Object>(result.body.data).emplace_back("ok",Value(true));
        return Hooks::Reply{std::move(result.body),false};
    };
    hooks.cancellable=[](std::string_view name){return name==kPlay;};
    hooks.visible_world=[this,pass](const Caller&,std::string_view key) {
        std::lock_guard lock(worlds_mutex_);
        return key==pass->world && CompanionActiveLocked(*pass);
    };
    hooks.resources=[this,pass](const Caller&) {
        std::vector<Hooks::Resource> resources;
        std::lock_guard lock(worlds_mutex_);
        if (CompanionActiveLocked(*pass)) {
            auto& world=*LookupWorldLocked(pass->world);
            resources.push_back({Reference("play",pass->world),world.title,"获授权的队友视图",PlayRevisionLocked(world,pass->player)});
            AssignmentResource(resources,world,CompanionAssignmentLocked(world,pass->player,pass.get()));
        }
        return resources;
    };
    hooks.read=[this,pass](const Caller&,std::string_view uri)->std::optional<Value> {
        if (uri==Reference("assignment",pass->world)) {
            std::lock_guard lock(worlds_mutex_);
            if (!CompanionActiveLocked(*pass)) return {};
            auto result=CompanionAssignmentLocked(*LookupWorldLocked(pass->world),pass->player,pass.get());
            if (result) ScopeResult(*result,*pass);
            return result;
        }
        if (uri!=Reference("play",pass->world)) return {};
        auto status=PlayAgent(pass->player,Value(Value::Object{{"world_key",Value(pass->world)},
            {"mode",Value("companion")},{"op",Value("status")}}),{},pass);
        if (status.status!=200) return {};
        ScopeResult(status.body,*pass);
        return std::move(status.body);
    };
    return hooks;
}

external::McpRequestTools PlayerRuntime::PlayMcpTools() {
    using Hooks=external::McpRequestTools;
    using Caller=Hooks::Caller;
    Hooks hooks;
    hooks.channel=[this](std::string_view credential,Caller& actor,Hooks& channel) {
        if (!credential.starts_with("wlca1-")) return false;
        if (credential.size()!=70) return true;
        std::shared_ptr<CompanionPass> pass;
        {
            std::lock_guard lock(worlds_mutex_);
            const auto found=companion_passes_.find(Sha256::HashPrefixedHex(std::string(credential)));
            if (found==companion_passes_.end()) return true;
            pass=found->second;
            if (!CompanionActiveLocked(*pass)) {
                RevokeCompanionLocked(*pass);
                companion_passes_.erase(found);
                return true;
            }
        }
        actor=pass->player;
        actor->subject="companion:"+pass->id;
        channel=CompanionTools(std::move(pass));
        return true;
    };
    const auto player=[](const Caller& actor) {
        return actor && actor->subject.starts_with("player:") && actor->subject.size()>7;
    };
    hooks.discover=[this,player](const Caller& actor,Value::Object& response,std::string_view) {
        if (!player(actor)) return;
        for (auto& [name,value]:response)
            if (name=="tools") std::get<Value::Array>(value.data).push_back(PlayTool(PlayerServices(*actor)).Descriptor());
    };
    hooks.call=[this,player](const Caller& actor,std::string_view name,const Value& args,
                             std::string_view,Hooks::Cancellation cancellation)->std::optional<Hooks::Reply> {
        if (name!=kPlay) return std::nullopt;
        ServiceResult result;
        if (!player(actor)) result={401,{},"请使用当前世界的玩家身份","unauthorized"};
        else if (auto issue=agent_protocol::Validate(PlayTool(PlayerServices(*actor,PassText(args,"world_key"))),args)) result=std::move(*issue);
        else {
            const auto* op=core::Member(args,"op");
            if (op && !core::Member(args,"mode") && (*op==Value("recall") || *op==Value("sample") || *op==Value("route"))) {
                auto query=args;
                std::get<Value::Object>(query.data).emplace_back("mode",Value("companion"));
                result=PlayAgent(*actor,query,std::move(cancellation));
            } else result=PlayAgent(*actor,args,std::move(cancellation));
        }
        const bool failed=result.status!=200;
        if (!failed && !Member(result.body,"ok") && std::holds_alternative<Value::Object>(result.body.data))
            std::get<Value::Object>(result.body.data).emplace_back("ok",Value(true));
        if (failed) result.body=Value(Value::Object{{"ok",Value(false)},{"error",Value(result.error)},
            {"code",Value(result.code)},{"status",DecI64(result.status)}});
        return Hooks::Reply{std::move(result.body),failed};
    };
    hooks.cancellable=[](std::string_view tool_name){return tool_name==kPlay;};
    hooks.visible_world=[this,player](const Caller& actor,std::string_view key) {
        if (!player(actor)) return false;
        std::lock_guard lock(worlds_mutex_);
        auto* world=LookupWorldLocked(std::string(key));
        return world && CanAccessHostedWorld(*actor,*world,"world:query");
    };
    hooks.resources=[this,player](const Caller& actor) {
        std::vector<Hooks::Resource> rows;
        if (!player(actor)) return rows;
        std::lock_guard lock(worlds_mutex_);
        VisitWorldsLocked([&](RuntimeWorld& world) {
            if (!world.ActiveRuntime() || !CanAccessHostedWorld(*actor,world,"world:query") ||
                !CanAccessHostedWorld(*actor,world,"world:interact")) return;
            rows.push_back({Reference("play",world.world_key),world.title,
                "当前队友的可见状态、角色与行动",PlayRevisionLocked(world,*actor)});
            AssignmentResource(rows,world,CompanionAssignmentLocked(world,*actor));
        });
        return rows;
    };
    hooks.read=[this,player](const Caller& actor,std::string_view uri)->std::optional<Value> {
        if (!player(actor)) return {};
        std::string key;
        {
            std::lock_guard lock(worlds_mutex_);
            std::optional<Value> assignment;
            VisitWorldsLocked([&](RuntimeWorld& world){
                if (Reference("play",world.world_key)==uri) key=world.world_key;
                else if (Reference("assignment",world.world_key)==uri)
                    assignment=CompanionAssignmentLocked(world,*actor);
            });
            if (assignment) return assignment;
        }
        if (key.empty()) return {};
        auto result=PlayAgent(*actor,Value(Value::Object{{"world_key",Value(key)},{"op",Value("status")}}));
        if (result.status!=200) return {};
        return std::move(result.body);
    };
    return hooks;
}

external::McpHttpResponse GameServer::HandlePlayMcp(const external::McpHttpRequest& request) {
    return play_transport_.HandleHttpRequest(request,PlayMcpTools());
}

} // namespace worldloom::apps
