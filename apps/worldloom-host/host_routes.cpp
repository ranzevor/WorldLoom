#include "studio_support.hpp"
#include "creation_roles.hpp"

namespace worldloom::apps {
using namespace studio_detail;

external::WorldHttpApiResponse WorldLoomHostApp::HandleApi(
    std::string_view method,
    std::string_view path,
    std::string_view query,
    std::string_view body,
    const std::map<std::string, std::string>& headers
) {
    const auto t0 = std::chrono::steady_clock::now();
    total_api_requests_.fetch_add(1);
    external::WorldHttpApiResponse resp;
    if (method == "GET") {
        resp = HandleApiGet(path, query, headers);
    } else if (method == "POST") {
        resp = HandleApiPost(path, query, body, headers);
    } else {
        resp = ErrorResponse(405, "Method not allowed", "method_not_allowed");
    }
    const auto dt_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - t0).count());
    RecordApiSample(1u, dt_ns);
    return resp;
}

external::WorldHttpApiResponse WorldLoomHostApp::HandleApiPost(
    std::string_view path,
    std::string_view query,
    std::string_view body,
    const std::map<std::string, std::string>& headers
) {
    Value doc;
    if (!ParseBodyJson(body, doc)) {
        return ErrorResponse(400, "invalid JSON body");
    }


    // Public session exchange / player login endpoint (no pre-existing Bearer token required)
    if (path == "/api/v1/auth/session") {
        std::string provided_tok;
        (void)common_detail::ReadString(doc, "token", provided_tok);
        if (provided_tok.empty()) provided_tok = ExtractRequestToken(headers, &doc, query);

        auto collect_grants = [&](const CommonPrincipalRef& p) -> Value::Array {
            Value::Array p_grants;
            std::set<std::string> seen;
            for (const auto& grant:wb_.Authorization().AccessFor(p,CurrentIso8601Utc()).grants)
                if (seen.insert(grant.action).second) p_grants.emplace_back(grant.action);
            return p_grants;
        };

        if (!provided_tok.empty()) {
            CommonPrincipalRef p;
            if (!wb_.Authorization().ResolvePrincipal(provided_tok, p)) {
                return ErrorResponse(401, "Invalid or unregistered token", "unauthorized");
            }
            std::string role = p.subject.starts_with("player:")?"player":"custom", label = p.subject;
            {
                std::lock_guard<std::mutex> lock(worlds_mutex_);
                if (const auto it = principal_directory_.find(wb_.Authorization().CredentialBinding(provided_tok)); it != principal_directory_.end()) {
                    role = it->second.first;
                    label = it->second.second;
                }
            }
            Value::Object out;
            common_detail::PutField(out, "ok", Value{true});
            common_detail::PutField(out, "token_hint", Value{MaskTokenHint(provided_tok)});
            common_detail::PutField(out, "role", Value{role});
            if (const auto* assignment=PrincipalRole(p)) out.emplace_back("creation_role",creation::Describe(*assignment));
            if (!p.subject.starts_with("player:")) out.emplace_back("creation_roles",creation::Directory());
            common_detail::PutField(out, "label", Value{label});
            common_detail::PutField(out, "principal", p.ToValue());
            common_detail::PutField(out, "actions", Value{collect_grants(p)});
            Value::Array project_actions;
            std::set<std::string> seen;
            for (const auto& grant:wb_.Authorization().AccessFor(p,CurrentIso8601Utc()).grants) {
                const auto& owned=grant.scope_filter;
                if (owned.world || owned.instance || owned.branch || owned.application_binding ||
                    (owned.project.id!="studio" && owned.project.id!="*")) continue;
                if (seen.insert(grant.action).second) project_actions.emplace_back(grant.action);
            }
            common_detail::PutField(out,"project_actions",Value(std::move(project_actions)));
            common_detail::PutField(out, "proposals_only", Value(wb_.Authorization().ProposalsOnly(p)));
            return JsonResponse(200, common_detail::MakeObject(std::move(out)));
        }

        std::string username, role = "player";
        (void)common_detail::ReadString(doc, "username", username);
        (void)common_detail::ReadString(doc, "role", role);
        if (username.empty()) {
            return ErrorResponse(400, "token or username is required");
        }
        if (role != "player") {
            return ErrorResponse(403, "unauthenticated session creation is restricted to least-privilege 'player' role", "forbidden");
        }
        if (!ValidPlayerName(username))
            return ErrorResponse(400, "请使用有效的玩家昵称，[AI] 前缀留给队友", "invalid_player_name");
        const auto& clean_user = username;
        std::string new_tok;
        if (Member(doc,"player_key")) {
            if (!common_detail::ReadString(doc,"player_key",new_tok) || new_tok.empty())
                return ErrorResponse(400,"玩家密钥格式无效","invalid_player_key");
        } else new_tok=runtime_detail::NewPlayerCredential();
        const CommonPrincipalRef p{config_.authority, "player:" + clean_user};
        using Enrollment=AuthorizationService::Enrollment;
        auto& access=wb_.Authorization();
        CommonPrincipalRef bound;
        if (!access.ResolvePrincipal(new_tok,bound) || bound!=p) {
            const auto result=access.EnrollPlayer(p,new_tok);
            if (result==Enrollment::INVALID) return ErrorResponse(400,"请使用该玩家的密钥","invalid_player_key");
            if (result==Enrollment::RESERVED)
                return ErrorResponse(409,"昵称已登记，请使用该玩家的密钥继续，或换一个新昵称","player_key_required");
            if (result==Enrollment::CREATED) {
                const auto directory=wb_.PersistenceDirectory();
                if (!directory.empty() && !wb_.SaveToDirectory(directory))
                    return ErrorResponse(503,"无法写入玩家身份","persistence_failed");
                std::lock_guard guard(worlds_mutex_);
                AppendAuditEntryLocked(observability::AuditOpcode::OP_SYSTEM_CONFIG_MUT,
                    0,SubjectToAuditGuid(p.subject),"register_player:"+p.subject);
            }
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "token", Value{new_tok});
        common_detail::PutField(out, "token_hint", Value{MaskTokenHint(new_tok)});
        common_detail::PutField(out, "role", Value{"player"});
        common_detail::PutField(out, "label", Value{"玩家 " + clean_user});
        common_detail::PutField(out, "principal", p.ToValue());
        common_detail::PutField(out, "actions", Value{collect_grants(p)});
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/worlds/resource-balance/recover") {
        std::string key; u64 id = 0, fid = 0;
        if (!common_detail::ReadString(doc, "world_key", key) || !ReadU64Any(doc, "entity_id", id) ||
            !ReadU64Any(doc, "field_id", fid) || fid > (std::numeric_limits<u32>::max)()) return ErrorResponse(400, "Invalid balance target");
        CommonPrincipalRef principal; int status = 401; std::string error;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "", &principal, &status, &error)) return ErrorResponse(status, error);
        std::lock_guard lock(worlds_mutex_);
        auto* session = FindWorldSessionByKey(worlds_, key);
        if (!session || !session->ActiveRuntime()) return ErrorResponse(404, "World not found");
        if (!CanAccessHostedWorld(principal, *session, "operation:recover")) return ErrorResponse(403, "Recovery denied", "forbidden");
        const auto cp = session->ActiveRuntime()->ExportCheckpoint();
        const auto recovery = session->resource_balances.Rebuild(cp, {id}, static_cast<u32>(fid), true,
                                                                 {config_.authority, "world", session->world_id});
        if (!recovery.rebuilt_ok) return ErrorResponse(409, recovery.error ? recovery.error->reason : "Rebuild failed");
        return JsonResponse(200, Value(Value::Object{{"revision", MakeDecimalU64(cp.revision)}, {"anomaly_detected", Value(recovery.anomaly_detected)},
            {"available", MakeDecimalI64(recovery.available_after)}, {"reserved", MakeDecimalI64(recovery.reserved_after)}}));
    }

    if (path == "/api/v1/packages/instantiate") {
        CommonPrincipalRef actor;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:create", &actor, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string package_id, world_id, title;
        if (!common_detail::ReadString(doc, "package_id", package_id) || package_id.empty()) {
            return ErrorResponse(400, "package_id is required");
        }
        (void)common_detail::ReadString(doc, "world_id", world_id);
        (void)common_detail::ReadString(doc, "title", title);
        const Value* pv = Member(doc, "params");
        const Value params = pv ? *pv : Value{Value::Object{}};
        std::string created_key, perr;
        if (!InstantiateWorldPackage(package_id, world_id, title, params, &created_key, &perr)) {
            return ErrorResponse(400, perr);
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{true});
        common_detail::PutField(out, "package_id", Value{package_id});
        common_detail::PutField(out, "world_key", Value{created_key});
        common_detail::PutField(out, "play_url", Value{"/play/?world=" + created_key});
        EmitStudioEvent("world_created", common_detail::MakeObject(out));
        return JsonResponse(200, common_detail::MakeObject(std::move(out)));
    }


    std::string game;
    if (path=="/api/v1/play/control" || path=="/api/v1/play/blueprint" ||
        MatchWorldSubpath(path,"/actions",game)) {
        CommonPrincipalRef principal;
        int status=401;
        std::string error;
        if (!RequireAuthorizedPrincipal(headers,&doc,query,"",&principal,&status,&error))
            return ErrorResponse(status,error,status==401 ? "unauthorized" : "forbidden");
        return PlayerCommand(principal,path,doc);
    }
    if (path.starts_with("/api/v1/authoring/"))
        return AuthoringCommand(path,query,doc,headers);
    if (path.starts_with("/api/v1/worlds/"))
        return WorldCommand(path,query,doc,headers);
    if (path.starts_with("/api/v1/auth/") || path=="/api/v1/budgets" ||
        path.starts_with("/api/v1/persistence/"))
        return ManagementCommand(path,query,doc,headers);

    return ErrorResponse(404, "unknown API endpoint: " + std::string(path), "not_found");
}

} // namespace worldloom::apps
