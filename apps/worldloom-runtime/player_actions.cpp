#include "presentation_assets.hpp"
#include "runtime_support.hpp"
#include "blueprint_play.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cmath>
#include <unordered_set>

namespace worldloom::apps {
using namespace runtime_detail;

std::string PlayerRuntime::ExtractRequestToken(
    const std::map<std::string, std::string>& headers,
    const Value* body_doc,
    std::string_view query
) {
    if (const auto it = headers.find("authorization"); it != headers.end() && !it->second.empty()) {
        std::string_view val(it->second);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
        if (val.size() > 7u) {
            std::string prefix(val.substr(0, 7u));
            for (char& c : prefix) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (prefix == "bearer ") {
                std::string_view tok = val.substr(7u);
                while (!tok.empty() && (tok.front() == ' ' || tok.front() == '\t')) tok.remove_prefix(1);
                while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t' || tok.back() == '\r')) tok.remove_suffix(1);
                if (!tok.empty()) return std::string(tok);
            }
        }
    }
    if (const auto it = headers.find("x-worldloom-token"); it != headers.end() && !it->second.empty()) {
        return it->second;
    }
    std::string token;
    if (body_doc != nullptr) {
        (void)common_detail::ReadString(*body_doc, "principal_token", token);
    }
    if (token.empty()) token = QueryParam(query, "token");
    return token;
}


external::WorldHttpApiResponse PlayerRuntime::CoordinateActionLocked(RuntimeWorld&, u64,
        const std::string&, const Value&, const Value&, const CommonPrincipalRef&, ActionReceipt*) {
    return ErrorResponse(409,"独立游戏没有可用的跨世界协作目标","transfer_unavailable");
}

external::WorldHttpApiResponse PlayerRuntime::GameManifest(
        const CommonPrincipalRef& player,const std::string& wkey_param) {
    std::lock_guard<std::mutex> lock(worlds_mutex_);
    const auto* sess = FindRuntimeLocked(wkey_param);
    if (!sess || !sess->ActiveRuntime()) {
        return ErrorResponse(404, "world not found: " + wkey_param, "not_found");
    }
    if (!CanAccessHostedWorld(player,*sess,"world:query"))
        return ErrorResponse(403,"当前角色无法查看该世界","forbidden");
    const auto snap = sess->ActiveRuntime()->Snapshot();
    Value manifest_val;
    if (sess->projection) {
        manifest_val = sess->projection->BuildManifestJson(sess->world_key, snap);
    } else {
        NonSpatialDefaultProjectionAdapter non_spatial(sess->title);
        manifest_val = non_spatial.BuildManifestJson(sess->world_key, snap);
    }
    // Merge host-level metadata cleanly into manifest object without duplicate keys
    if (auto* mobj = std::get_if<Value::Object>(&manifest_val.data)) {
        UpsertField(*mobj, "ok", Value{true});
        UpsertField(*mobj, "world_key", Value{sess->world_key});
        UpsertField(*mobj,"presentation",Value(sess->presenter.empty()?std::string(presentation::objects):sess->presenter));
        UpsertField(*mobj, "world_id", Value{sess->world_id});
        UpsertField(*mobj, "branch_id", Value{sess->branch_id});
        UpsertField(*mobj, "title", Value{sess->title});
        UpsertField(*mobj, "domain", Value{sess->domain});
        UpsertField(*mobj, "package_id", Value{sess->package_id});
        UpsertField(*mobj, "revision", MakeDecimalU64(snap.revision));
        UpsertField(*mobj, "world_time", MakeDecimalI64(snap.time));
        UpsertField(*mobj, "definition_version", MakeDecimalU64(sess->ActiveRuntime()->GetDefinitionVersion()));
        if (!sess->UsesRoleActions()) {
            const auto permission=CanAccessHostedWorld(player,*sess,"world:action");
            const auto principal=player.subject.starts_with("player:") ?
                FindPlayerEntityByName(*sess,snap,player.subject.substr(7)) : PersistentIdentity{};
            const auto authority=PersistentIdentity{sess->definition_session->WorldDefinition().authority};
            const auto* owner=sess->definition_session->OperationsFor(principal.IsValid() ? principal : authority,snap);
            Value::Array actions;
            if (owner) for (const auto& [id,op]:owner->operations) {
                if (!permission && !principal.IsValid() && (!sess->generic_shared || id!=sess->generic_shared->join_rule)) continue;
                if (sess->generic_shared && (sess->extension_schedule.contains(id) || sess->generic_shared->author_operations.contains(id)) && !permission) continue;
                actions.emplace_back(Value::Object{{"rule_id",Value(std::to_string(id))},
                    {"action_type",Value(op.behavior.id)},{"capability",Value(op.behavior.capability.resource.id)},
                    {"model",Value(op.behavior.model.resource.id)}});
            }
            UpsertField(*mobj,"actions",Value(std::move(actions)));
        }
        if (!sess->package_id.empty()) {
            if (const auto* pkg = package_loader_.FindPackage(sess->package_id, sess->package_content_id)) {
                UpsertField(*mobj, "renderer_binding", pkg->renderer_binding_json);
                UpsertField(*mobj, "package_version", Value{pkg->version_text});
                UpsertField(*mobj, "content_digest", Value{pkg->content_digest});
            }
        }
    }
    return JsonResponse(200, manifest_val);
}

external::WorldHttpApiResponse PlayerRuntime::PlayerCommand(const CommonPrincipalRef& principal,
        std::string_view path, const Value& doc) {
    if (path=="/api/v1/play/control" || path=="/api/v1/play/blueprint") {
        if (!principal.subject.starts_with("player:"))
            return ErrorResponse(403, "请用玩家身份参与游玩", "forbidden");
        std::string format,frames;
        const bool packed=common_detail::ReadString(doc,"format",format) && format=="binary";
        const auto dispatch=[&]() -> ServiceResult {
            if (path=="/api/v1/play/control") {
                std::string op;
                if (!common_detail::ReadString(doc,"op",op))
                    return {400,{},"请选择控制操作","invalid_operation"};
                if (op=="takeover") return PlayAgent(principal,doc);
                return CompanionControl(principal,doc);
            }
            std::string operation;
            if (common_detail::ReadString(doc,"op",operation) &&
                (operation=="sample" || operation=="recall" || operation=="route")) {
                if (Member(doc,"mode") || Member(doc,"lease_id")) return {400,{},"请在队友入口选择队友或接管视角","invalid_mode"};
                if (packed && operation!="sample") return {400,{},"二进制格式只适用于空间读取","invalid_format"};
                return PlayAgent(principal,doc,{},{},{},packed?&frames:nullptr);
            }
            if (packed) return {400,{},"二进制格式只适用于空间读取","invalid_format"};
            std::string key;
            if (!common_detail::ReadString(doc,"world_key",key) || key.empty())
                return {400,{},"请选择游玩世界","invalid_world"};
            std::lock_guard lock(worlds_mutex_);
            auto* world=LookupWorldLocked(key);
            if (!world) return {404,{},"找不到这个世界","not_found"};
            return BlueprintPlayLocked(*world,principal,doc,false,false);
        };
        const auto result=dispatch();
        if (result.status!=200) return ErrorResponse(result.status,result.error,result.code,&result.body);
        if (packed) return {200,"application/octet-stream",std::move(frames)};
        return JsonResponse(200,result.body);
    }
    std::string key;
    if (!MatchWorldSubpath(path,"/actions",key)) return ErrorResponse(404,"未找到游玩接口","not_found");
    std::lock_guard lock(worlds_mutex_);
    auto* sess=FindRuntimeLocked(key);
    if (!sess || !sess->ActiveRuntime()) return ErrorResponse(404,"找不到这个世界","not_found");
    return SubmitPlayerActionLocked(*sess,principal,doc);
}

// Both direct player requests and Agent actions use the same world rules,
// persistence and pose synchronization. Only the host selects a companion.
external::WorldHttpApiResponse PlayerRuntime::SubmitPlayerActionLocked(
    RuntimeWorld& session, const core::CommonPrincipalRef& principal,
    const core::Value& doc, std::string_view controlled_player
) {
    auto* sess = &session;
    auto* rt = sess->ActiveRuntime();

    if (!CanAccessHostedWorld(principal, *sess, "world:interact"))
        return ErrorResponse(403, "World interaction is outside the granted scope", "forbidden");
    if (!sess->definition_session)
        return ErrorResponse(403, "请从蓝图的角色行动菜单参与游玩", "blueprint_action_required");
    if (sess->ObjectPackage()) {
        if (!sess->gameplay) return ErrorResponse(403,"这个世界仅开放观察","observer_only");
        return ErrorResponse(403,"请通过当前角色选择行动","role_required");
    }
    if (controlled_player.empty() && PlayerControlledLocked(*sess, principal))
        return ErrorResponse(409, "请先收回角色控制权再手动行动", "player_delegated");
    const bool has_policy_admin = CanAccessHostedWorld(principal, *sess, "policy:admin");
    const bool has_world_action = CanAccessHostedWorld(principal, *sess, "world:action");
    const bool is_bound_player = !controlled_player.empty() || (!has_world_action && principal.subject.starts_with("player:"));
    const std::string bound_player_name = !controlled_player.empty() ? std::string(controlled_player)
        : is_bound_player ? principal.subject.substr(7u) : std::string{};

    std::uint64_t rule_id = 0, actor_id = 0, target_id = 0, exp_rev = 0;
    const bool has_exp_rev = ReadU64Any(doc, "expected_revision", exp_rev);
    (void)ReadU64Any(doc, "rule_id", rule_id);
    const bool caller_supplied_actor = ReadU64Any(doc, "actor_id", actor_id) || ReadU64Any(doc, "actor", actor_id);
    const auto authority=sess->definition_session->WorldDefinition().authority;
    if (!caller_supplied_actor && has_world_action) actor_id=authority;
    (void)ReadU64Any(doc, "target_id", target_id);
    if (target_id == 0) (void)ReadU64Any(doc, "target", target_id);
    std::string action_type;
    (void)common_detail::ReadString(doc, "action_type", action_type);

    Value payload_doc{Value::Object{}};
    std::string raw_payload_json;
    if (const Value* pv = Member(doc, "payload")) {
        if (const auto* ps = std::get_if<std::string>(&pv->data)) {
            raw_payload_json = *ps;
            Value parsed_p;
            if (ParseJson(*ps, parsed_p) == JsonError::NONE && std::holds_alternative<Value::Object>(parsed_p.data)) {
                payload_doc = std::move(parsed_p);
            }
        } else {
            payload_doc = *pv;
            raw_payload_json = SerializeCompactJson(*pv);
        }
    } else if (const Value* pv2 = Member(doc, "parameters")) {
        if (const auto* ps = std::get_if<std::string>(&pv2->data)) {
            raw_payload_json = *ps;
            Value parsed_p;
            if (ParseJson(*ps, parsed_p) == JsonError::NONE && std::holds_alternative<Value::Object>(parsed_p.data)) {
                payload_doc = std::move(parsed_p);
            }
        } else {
            payload_doc = *pv2;
            raw_payload_json = SerializeCompactJson(*pv2);
        }
    }

    if (!sess->generic_shared) return ErrorResponse(400,"缺少玩家操作定义");
    const auto& profile=*sess->generic_shared;
    std::string payload_op;
    (void)common_detail::ReadString(payload_doc, "op", payload_op);

    if (is_bound_player && caller_supplied_actor && actor_id==authority)
        return ErrorResponse(403,"玩家不能以世界权威身份行动","forbidden");
    if (is_bound_player) {
        const auto cur_snap = rt->FilteredSnapshot(sess->SnapshotFilter());
        const auto bound_pid = FindPlayerEntityByName(*sess,cur_snap, bound_player_name);
        if (bound_pid.IsValid() && caller_supplied_actor && actor_id != 0u && actor_id != bound_pid.value) {
            return ErrorResponse(403, "Player principal cannot act as another entity", "forbidden");
        }
        std::string req_pname;
        if (common_detail::ReadString(payload_doc, profile.participant_property, req_pname) &&
            !req_pname.empty() && req_pname != bound_player_name) {
            return ErrorResponse(403, "Player principal cannot spoof another player's name in payload", "forbidden");
        }
        if (bound_pid.IsValid()) {
            actor_id = bound_pid.value;
        } else if (payload_op!=profile.join_operation) {
            return ErrorResponse(403,"请先加入此世界","forbidden");
        } else {
            if (caller_supplied_actor && actor_id) return ErrorResponse(403,"加入前不能指定其他对象","forbidden");
            actor_id=authority;
        }
        if (auto* pobj = std::get_if<Value::Object>(&payload_doc.data)) {
            UpsertField(*pobj, profile.participant_property, Value{bound_player_name});
            raw_payload_json = SerializeCompactJson(payload_doc);
            if (raw_payload_json == "{}") {
                return ErrorResponse(400, "failed encoding bound player payload");
            }
        }
    }

    if (!actor_id) return ErrorResponse(400,"请指定行动者","actor_required");
    const auto requested=action_type.empty() ? std::string_view(payload_op) : std::string_view(action_type);
    if (!rule_id) {
        const auto key=std::make_pair(std::string(requested),payload_op);
        if (const auto variant=profile.action_variants.find(key);variant!=profile.action_variants.end()) rule_id=variant->second;
        else if (const auto command=profile.actions.find(requested);command!=profile.actions.end()) rule_id=command->second;
        if (!rule_id && !requested.empty()) {
            const auto state=rt->Snapshot();
            const auto* owner=sess->definition_session->OperationsFor(PersistentIdentity{actor_id},state);
            if (owner) for (const auto& [id,op]:owner->operations) {
                if (requested!=op.behavior.id) continue;
                if (rule_id) return ErrorResponse(400,"同名行为需要明确的法则标识","ambiguous_action");
                rule_id=id;
            }
        }
        if (!rule_id) return ErrorResponse(400,"当前对象没有对应的行动","invalid_action");
    }
    if (is_bound_player && actor_id==authority && (rule_id!=profile.join_rule || payload_op!=profile.join_operation))
        return ErrorResponse(403,"该身份只能申请加入世界","forbidden");
    if (profile.Restricted(rule_id,payload_op) && !has_policy_admin)
        return ErrorResponse(403,"当前身份没有设置环境策略的权限","forbidden");
    if (sess->extension_schedule.contains(rule_id) && !has_world_action)
        return ErrorResponse(403,"当前身份没有推进世界时钟的权限","forbidden");
    if (profile.coordinated_operations.contains(rule_id) && !profile.Coordinated(rule_id,payload_op) && !has_world_action)
        return ErrorResponse(403,"此操作需要由世界协调器执行","forbidden");
    if (profile.Coordinated(rule_id,payload_op)) {
        return CoordinateActionLocked(*sess, actor_id, bound_player_name, payload_doc, doc, principal);
    }

    // Causal Sync Boundary #1 for REST actions: flush actor kinematic pose before rule evaluation
    if (actor_id != 0 && sess->kinematics.FlushActorPoseToRuntime(actor_id, *rt, NowMonotonicMs())) {
        PersistSessionBoundaryLocked(*sess);
    }
    const bool authority_actor = sess->definition_session &&
        actor_id == sess->definition_session->WorldDefinition().authority;
    SessionActionBoundary boundary(*sess, actor_id == 0 || target_id != 0 ||
        (caller_supplied_actor && !is_bound_player && !authority_actor));
    const auto& before = boundary.before;
    if (has_exp_rev && before.revision != exp_rev) {
        return ErrorResponse(409, "Optimistic concurrency conflict", "revision_conflict");
    }

    ActionRequest req;
    req.address = rt->GetAddress();
    req.actor = PersistentIdentity{actor_id};
    if (target_id != 0) req.target = PersistentIdentity{target_id};
    req.rule_id = rule_id;
    req.request_id = sess->next_action_req_seq++;
    if (has_exp_rev) req.expected_revision = exp_rev;
    if (profile.wrapped_parameters.contains(rule_id)) {
        std::string enc;
        const Value wrapped = Value(Value::Object{{"payload", Value{raw_payload_json.empty() ? "{}" : raw_payload_json}}});
        if (narrative::EncodeOperationParameters(wrapped, enc) != ValueError::NONE) {
            return ErrorResponse(400, "failed encoding operation parameters");
        }
        req.parameters = std::move(enc);
    } else {
        req.parameters = raw_payload_json;
    }

    const ActionReceipt rc = SubmitSessionAction(*sess, req);
    if (rc.Succeeded()) {
        const auto after = boundary.After();
        if (sess->projection) sess->projection->SyncFromSnapshot(after);
        if (auto* motion=sess->kinematics.Get();motion && motion->FindActor(actor_id)) {
            const auto moved=[&](core::u32 field) {
                const PersistentIdentity actor{actor_id};
                return field && !(before.ReadField(actor,field)==after.ReadField(actor,field));
            };
            if (std::any_of(profile.position_fields.begin(),profile.position_fields.end(),moved))
                motion->RefreshActor(actor_id,after,NowMonotonicMs());
        }
        RecordSnapshotTransitionLocked(
            *sess, before, after, rc.action_id, rule_id, req.actor, req.target, principal.subject, false);
        PersistSessionDeltaLocked(*sess, before, after);
    }

    Value::Object out;
    common_detail::PutField(out, "ok", Value{rc.Succeeded()});
    common_detail::PutField(out, "world_key", Value{sess->world_key});
    common_detail::PutField(out, "action_id", MakeDecimalU64(rc.action_id));
    common_detail::PutField(out, "rule_id", MakeDecimalU64(rule_id));
    common_detail::PutField(out, "state", Value{ActionStateName(rc.state)});
    common_detail::PutField(out, "effects_applied", Value{rc.effects_applied});
    common_detail::PutField(out, "revision", MakeDecimalU64(rc.revision));
    common_detail::PutField(out, "world_time", MakeDecimalI64(rc.time));
    common_detail::PutField(out, "reason", Value{rc.reason});
    if (!rc.Succeeded()) common_detail::PutField(out, "error", Value{rc.reason.empty() ? "action rejected" : rc.reason});
    OnPlayerAction(common_detail::MakeObject(out));
    const int st = rc.Succeeded() ? 200 : (rc.error_code == ErrorCode::ERR_WORLD_STALE_REVISION ? 409 : 400);
    return JsonResponse(st, common_detail::MakeObject(std::move(out)));
}


} // namespace worldloom::apps
