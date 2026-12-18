#include "../worldloom-runtime/blueprint_play.hpp"
#include <worldloom/core/operation_progress.hpp>
#include "studio_support.hpp"
#include "advancement.hpp"
#include <thread>

namespace worldloom::apps {
using namespace studio_detail;

external::WorldHttpApiResponse WorldLoomHostApp::AdvanceWorldLocked(
        HostedWorldSession& sess,i64 ticks,const CommonPrincipalRef& principal,const std::function<bool()>& interrupted) {
    if (!interrupted && !sess.advancing.expired()) return ErrorResponse(409,"此世界正在按请求推进","advance_active");
    if (sess.execution_suspended) return ErrorResponse(409,"世界已暂停","suspended");
    std::uint64_t final_rev=sess.ActiveRuntime()->GetRevision();
    WorldTime final_time=sess.ActiveRuntime()->GetWorldTime();
    auto* rt = sess.ActiveRuntime();
    PersistentIdentity step_actor{};
    const auto* advance=sess.AdvanceRule();
    if (sess.definition_session) {
        if (!sess.generic_shared) return ErrorResponse(400, "Package clock configuration unavailable");
        step_actor = PersistentIdentity{sess.definition_session->WorldDefinition().authority};
    } else {
        if (!advance) return ErrorResponse(409,"当前世界由事件驱动，没有推进法则","event_driven");
    }
    for (std::int64_t i = 0; i < ticks; ++i) {
        if (interrupted && interrupted()) break;
        if (sess.definition_session) {
            SessionActionBoundary boundary(sess);
            const auto step_error = [&](const std::string& message, std::string_view code, std::int64_t advanced) {
                const Value details{Value::Object{
                    {"advanced_ticks", MakeDecimalI64(advanced)}, {"revision", MakeDecimalU64(rt->GetRevision())},
                    {"world_time", MakeDecimalI64(rt->GetWorldTime())}}};
                return ErrorResponse(400, "step failed: " + message, code, &details);
            };
            const auto step = AdvancePackageTickLocked(sess, scheduled_rule_ns_, scheduled_rule_calls_, scheduled_rule_failures_,principal.subject);
            if (!step.advanced) return step_error(step.error, "clock_advance_failed", i);
            const auto after = boundary.After();
            if (sess.projection) sess.projection->SyncFromSnapshot(after);
            if (!sess.ObjectPackage() && sess.extension_schedule.empty()) RecordSnapshotTransitionLocked(
                sess, boundary.before, after, step.last_action, step.last_rule, step_actor, {}, principal.subject, false);
            CompactPackageHistoryLocked(sess, after.revision);
            PersistSessionDeltaLocked(sess, boundary.before, after);
            if (!step.error.empty()) return step_error(step.error, "rule_rejected", i + 1);
            final_rev = after.revision;
            final_time = after.time;
        } else {
            const auto before = rt->Snapshot();
            ActionRequest req;
            req.address = rt->GetAddress();
            req.actor = step_actor;
            req.rule_id = advance->rule_id;
            req.request_id = sess.next_action_req_seq++;
            sess.CaptureComputation(req.rule_id);
            const auto rc = rt->SubmitAction(req);
            if (!rc.Succeeded() || rc.state!=ActionState::COMPLETED) {
                const Value details(Value::Object{{"advanced_ticks",MakeDecimalI64(i)},{"revision",MakeDecimalU64(rt->GetRevision())}});
                return ErrorResponse(400,"step failed: "+rc.reason,"rule_rejected",&details);
            }
            const auto after = rt->Snapshot();
            RecordSnapshotTransitionLocked(
                sess, before, after, rc.action_id, req.rule_id, step_actor, {}, principal.subject, false);
            PersistSessionDeltaLocked(sess, before, after);
            if (!FinishClockStepLocked(sess)) {
                const Value details(Value::Object{{"advanced_ticks",MakeDecimalI64(i+1)},{"revision",MakeDecimalU64(rt->GetRevision())}});
                return ErrorResponse(409,sess.clock_error,"pending_action",&details);
            }
            final_rev = rt->GetRevision();
            final_time = rt->GetWorldTime();
        }
    }
    Value::Object out{{"ok",Value(true)},{"world_key",Value(sess.world_key)},
        {"revision",MakeDecimalU64(final_rev)},{"world_time",MakeDecimalI64(final_time)}};
    if (ticks) EmitStudioEvent("world_stepped",common_detail::MakeObject(out));
    return JsonResponse(200,common_detail::MakeObject(std::move(out)));
}

CommonToolResult WorldLoomHostApp::AdvanceRequested(const CommonRequestContext& context,
        const CommonPrincipalRef& principal,const Value& input,const CommonResourceRef& operation,
        const std::shared_ptr<std::atomic_bool>& cancellation,const std::string& key,
        std::unique_lock<std::mutex>& lock) {
    const auto& scope=context.scope;
    const auto& target=*scope.world;
    const auto reject=[&](ServiceErrorCode code,std::string reason) {
        CommonToolResult reply;
        reply.error=CommonServiceError::Make(code,"execute",std::move(reason),{target});
        return reply;
    };
    auto& first=worlds_.at(key);
    if (!first.advancing.expired()) return reject(ServiceErrorCode::WL_RULE_REJECTED,"已有推进请求正在处理");
    if (first.execution_suspended) return reject(ServiceErrorCode::WL_RULE_REJECTED,"世界已暂停");
    const auto* start=first.ActiveRuntime();
    const auto from=start->GetWorldTime();
    const auto initial_revision=start->GetRevision();
    const auto definition=start->GetDefinitionVersion();
    i64 goal{};
    if (!sub_detail::ReadI64Json(input,"target_time",goal) || goal<from)
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"目标时间必须不早于当前世界时刻");
    const auto delta=static_cast<u64>(goal)-static_cast<u64>(from);
    u64 interval=1;
    if (delta && !first.definition_session) {
        const auto rule=std::find_if(first.rules.begin(),first.rules.end(),[](const auto& item){return item.IsAdvance();});
        if (rule==first.rules.end() || rule->advance_time_delta<=0)
            return reject(ServiceErrorCode::WL_RULE_REJECTED,"此世界没有推进时钟的法则");
        interval=static_cast<u64>(rule->advance_time_delta);
    }
    if (delta%interval) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择法则可以到达的完整时刻");
    std::string binding;
    if (scope.application_binding) binding=scope.application_binding->id;
    if (Member(input,"app_binding_id")) {
        std::string requested;
        if (!common_detail::ReadString(input,"app_binding_id",requested) || requested.empty() ||
            (!binding.empty() && requested!=binding)) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"应用绑定与上下文不一致");
        binding=requested;
    }
    const auto may_advance=[&](const HostedWorldSession& world) {
        if (!CanAccessHostedWorld(principal,world,"runtime:advance")) return false;
        if (binding.empty()) return true;
        const auto* app=world.ApplicationFor(binding,principal);
        return app && app->can_trigger_advance &&
            CanAccessHostedWorld(principal,world,"binding:read");
    };
    if (!may_advance(first)) return reject(ServiceErrorCode::WL_AUTH_DENIED,"应用或当前身份无权推进实例");
    std::optional<CommonResourceRef> source;
    if (context.budget_refs.size()>1)
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"单次推进只能选择一个计量预算");
    if (!context.budget_refs.empty()) source=context.budget_refs.front();
    if (Member(input,"budget_ref")) {
        CommonResourceRef selected;
        if (!common_detail::ReadStruct(input,"budget_ref",selected) || (source && *source!=selected))
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"预算引用与上下文不一致");
        source=std::move(selected);
    }
    if (source && !CanAccessHostedWorld(principal,first,"budget:manage"))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份不能使用所选预算");
    Advancement stop;
    std::string detail;
    const auto author=CanAccessHostedWorld(principal,first,"draft:edit");
    if (!stop.Read(input,author,detail)) return reject(ServiceErrorCode::WL_SCHEMA_INVALID,detail);
    if (Member(input,"until") && !CanAccessHostedWorld(principal,first,"world:query"))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份不能读取停止条件");
    const auto* observation=Member(input,"observation");
    const auto* query=observation?Member(*observation,"query"):nullptr;
    std::string observation_view;
    if (observation) {
        if (!query || !common_detail::ReadString(*observation,"view",observation_view) ||
            (observation_view!="actor" && observation_view!="author"))
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"推进后观察需要明确的 query 和 view");
        if (!CanAccessHostedWorld(principal,first,"world:query") || (!author && observation_view=="author"))
            return reject(ServiceErrorCode::WL_AUTH_DENIED,"推进后观察需要对应的查询权限");
        const auto* app=binding.empty()?nullptr:first.ApplicationFor(binding,principal);
        if (!author && !app) return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份需要具有观察权限的应用绑定");
        const Value::Array* queries=nullptr;
        if (app) {
            const auto& policy=app->observation_policy;
            const auto* allowed=Member(policy,"queries");
            queries=allowed?std::get_if<Value::Array>(&allowed->data):nullptr;
            u64 max_steps{};
            std::string view="actor";
            if (!queries || !sub_detail::ReadU64Json(policy,"max_steps",max_steps) ||
                (Member(policy,"view") && !common_detail::ReadString(policy,"view",view)) ||
                (observation_view=="author" && view!="author"))
                return reject(ServiceErrorCode::WL_AUTH_DENIED,"应用没有为此视角开放推进后观察");
            stop.limit=(std::min)(stop.limit,max_steps);
            if (Member(policy,"budget_ref")) {
                CommonResourceRef required;
                if (!common_detail::ReadStruct(policy,"budget_ref",required) || (source && *source!=required) ||
                    !CanAccessHostedWorld(principal,first,"budget:manage"))
                    return reject(ServiceErrorCode::WL_AUTH_DENIED,"需要使用应用指定的观察预算");
                source=std::move(required);
            }
        }
        const auto category=[](const Value& value) {
            std::string kind;
            (void)common_detail::ReadString(value,"op",kind);
            return kind;
        };
        const auto current=[](const Value& value){
            return !Member(value,"checkpoint_id") && !Member(value,"at_time") && !Member(value,"cursor") &&
                !Member(value,"from_checkpoint") && !Member(value,"advance") &&
                (!Member(value,"consistency") || *Member(value,"consistency")==Value("pinned"));
        };
        const auto allowed_query=[&](const Value& item) {
            const auto kind=category(item);
            if (!current(item) || (kind!="entity" && kind!="entities" && kind!="neighbors" && kind!="aggregate" && kind!="relations" &&
                kind!="route" && kind!="fields" && kind!="status" && kind!="agents" && kind!="pending" &&
                kind!="cognition" && kind!="sample")) return false;
            if (kind=="agents" && observation_view!="author") return false;
            if (queries && std::find(queries->begin(),queries->end(),Value(kind))==queries->end()) return false;
            return true;
        };
        if (category(*query)=="group") {
            const auto* entries=Member(*query,"items");
            const auto* items=entries?std::get_if<Value::Array>(&entries->data):nullptr;
            if (!current(*query) || !items || items->empty() || items->size()>32)
                return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"组合观察需要 1 至 32 项同一时刻的查询");
            std::set<std::string> identifiers;
            for (const auto& row:*items) {
                std::string id;
                const auto* request=Member(row,"query");
                if (!common_detail::ReadString(row,"id",id) || id.empty() || !identifiers.insert(id).second ||
                    !request || !allowed_query(*request))
                    return reject(ServiceErrorCode::WL_RULE_REJECTED,"组合观察中有重复标识或未获许可的查询");
            }
        } else if (!allowed_query(*query))
            return reject(ServiceErrorCode::WL_RULE_REJECTED,"该项观察不可用于本次推进");
    }
    if (stop.AtBoundary(first,principal) && !stop.satisfied)
        return reject(ServiceErrorCode::WL_SCHEMA_INVALID,stop.detail);

    const bool role_turns=first.gameplay && std::any_of(first.gameplay->roles.begin(),first.gameplay->roles.end(),
        [](const auto& role){return role.autonomy.has_value();});
    const u64 planned=stop.satisfied ? 0 : (std::min)(delta/interval,stop.limit);
    SimulationBudget meter(wb_.Budgets(),scope,operation);
    if (source && !meter.Begin(*source,planned,detail)) return reject(ServiceErrorCode::WL_BUDGET_EXHAUSTED,detail);
    const auto owner=std::make_shared<std::string>(operation.id);
    first.advancing=owner;
    auto end=from;
    auto revision=initial_revision;
    auto count=start->Snapshot().entities.size();
    bool suspended=false;
    while (meter.advanced<planned && stop.reason.empty()) {
        const auto entry=worlds_.find(key);
        if (entry==worlds_.end() || entry->second.advancing.lock()!=owner || !entry->second.ActiveRuntime()) {
            stop.reason="instance_changed";
            break;
        }
        auto& session=entry->second;
        const auto* runtime=session.ActiveRuntime();
        if (runtime->GetRevision()!=revision || runtime->GetWorldTime()!=end || runtime->GetDefinitionVersion()!=definition) {
            stop.reason="boundary_changed";
            break;
        }
        if (session.execution_suspended) {suspended=true;stop.reason="suspended";break;}
        if (!may_advance(session) || (source && !CanAccessHostedWorld(principal,session,"budget:manage")) ||
            ((observation || Member(input,"until")) && (!CanAccessHostedWorld(principal,session,"world:query") ||
             (author && !CanAccessHostedWorld(principal,session,"draft:edit"))))) {
            stop.reason="authorization_changed";
            break;
        }
        const auto requested=role_turns ? u64{1} : (std::min)(planned-meter.advanced,u64{16});
        const auto before=end;
        const auto interrupted=[&]() {
            if (cancellation && cancellation->load()) {stop.reason="cancelled";return true;}
            if (persistence_failed_.load()) {stop.reason="persistence_failed";return true;}
            return runtime->GetWorldTime()!=before && stop.AtBoundary(session,principal);
        };
        const auto response=AdvanceWorldLocked(session,static_cast<i64>(requested),principal,interrupted);
        end=runtime->GetWorldTime();
        revision=runtime->GetRevision();
        count=runtime->Snapshot().entities.size();
        if (end<before) {stop.reason="clock_regressed";break;}
        const auto elapsed=static_cast<u64>(end)-static_cast<u64>(before);
        meter.advanced+=(std::min)(requested,elapsed/interval);
        core::OperationProgress::Report("推进世界",meter.advanced,planned);
        if (response.status_code!=200) {
            stop.reason=session.clock_error.empty()?"rule_rejected":"pending_action";
            stop.detail=HostResponseError(response);
            break;
        }
        if (role_turns && elapsed>=interval && stop.reason.empty()) {
            if (stop.AtBoundary(session,principal) || end==goal) break;
            if (end>goal) {stop.reason="target_crossed";stop.detail="本轮角色行动结束时已超过指定时刻";break;}
        } else if (stop.reason.empty() && (elapsed%interval || elapsed/interval!=requested)) {
            stop.reason="clock_mismatch";
            break;
        }
        if (!stop.reason.empty() || stop.AtBoundary(session,principal) || meter.advanced>=planned) break;
        lock.unlock();
        std::this_thread::yield();
        lock.lock();
    }
    const bool settled=meter.Finish();
    if (!settled) {stop.reason="metering_unknown";stop.detail="实际用量等待结算";}
    Value::Object output{{"world",target.ToValue()},{"instance_id",Value(key)},
        {"stage",Value(suspended?"suspended":"active")},{"revision",Value(FormatRevisionU64(revision))},
        {"world_time",Value(std::to_string(end))},{"entity_count",Value(std::to_string(count))}};
    stop.Describe(output,meter,from,goal,end,initial_revision);
    if (query) {
        output.emplace_back("observation_limit",sub_detail::DecU64(stop.limit));
        const auto at=worlds_.find(key);
        if (at==worlds_.end() || at->second.advancing.lock()!=owner || !at->second.ActiveRuntime() ||
            at->second.ActiveRuntime()->GetRevision()!=revision || !may_advance(at->second) ||
            !CanAccessHostedWorld(principal,at->second,"world:query") ||
            (observation_view=="author" && !CanAccessHostedWorld(principal,at->second,"draft:edit"))) {
            output.emplace_back("observation_error",Value("结束边界或读取权限已变化"));
        } else if (cancellation && cancellation->load()) {
            output.emplace_back("observation_error",Value("已取消等待观察结果"));
        } else {
            const auto input_query=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),*query};
            const auto input_view=CommonTypedValue{wb_.SchemaRefFor("Identifier"),Value(observation_view)};
            const auto world=CommonSnapshotRef{target,FormatRevisionU64(revision)};
            const Value args(Value::Object{{"contract_version",Value("1")},{"context",context.ToValue()},
                {"input",Value(Value::Object{{"view",input_view.ToValue()},{"query",input_query.ToValue()},
                                             {"world",world.ToValue()}})}});
            const auto read=HostedWorkbenchTool(principal,"worldloom_query_world",args,core::CurrentIso8601Utc(),
                                                cancellation.get(),&lock);
            if (read && read->data && !read->error) output.emplace_back("observation",read->data->value);
            else output.emplace_back("observation_error",Value(read && read->error ? read->error->reason : "结束边界不可读"));
        }
    }
    if (!settled) {
        std::erase_if(output,[](const auto& item){return item.first=="charged_steps";});
        output.emplace_back("unsettled_steps",sub_detail::DecU64(meter.advanced));
    }
    CommonToolResult reply;
    reply.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(output))};
    return reply;
}

external::WorldHttpApiResponse WorldLoomHostApp::WorldCommand(
    std::string_view path, std::string_view query, const Value& doc, const HttpHeaders& headers) {
    if (path == "/api/v1/worlds/step") {
        CommonPrincipalRef principal;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:action", &principal, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string world_key;
        if (!common_detail::ReadString(doc, "world_key", world_key)) {
            return ErrorResponse(400, "world_key is required");
        }
        std::int64_t ticks = 1;
        if ((Member(doc,"ticks") && !ReadInt64(doc,"ticks",ticks)) || ticks<1 || ticks>1000)
            return ErrorResponse(400,"ticks must be an integer between 1 and 1000");
        std::lock_guard lock(worlds_mutex_);
        auto* world=FindWorldSessionByKey(worlds_,world_key);
        if (!world || !world->ActiveRuntime()) return ErrorResponse(404,"world not found","not_found");
        if (!CanAccessHostedWorld(principal,*world,"world:action")) return ErrorResponse(403,"world action denied","forbidden");
        return AdvanceWorldLocked(*world,ticks,principal);
    }

    if (path == "/api/v1/worlds/action") {
        CommonPrincipalRef principal;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:action", &principal, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string world_key, mode = "immediate", params, requested_state_str = "COMPLETED", expected_binding_id;
        if (!common_detail::ReadString(doc, "world_key", world_key)) {
            return ErrorResponse(400, "world_key is required");
        }
        (void)common_detail::ReadString(doc, "mode", mode);
        if (const auto* raw=Member(doc,"parameters");raw && !common_detail::ReadString(doc,"parameters",params)) {
            if ((!std::holds_alternative<Value::Object>(raw->data) && !std::holds_alternative<Decimal>(raw->data)) ||
                SerializeCanonicalJson(*raw,params)!=JsonError::NONE) return ErrorResponse(400,"请按行动契约提供参数");
        }
        (void)common_detail::ReadString(doc, "requested_state", requested_state_str);
        (void)common_detail::ReadString(doc, "binding_id", expected_binding_id);
        std::uint64_t rule_id = 0;
        std::uint64_t actor_id = 0, target_id = 0, action_id = 0, exp_rev = 0;
        const bool has_exp_rev = ReadU64Any(doc, "expected_revision", exp_rev);
        std::int64_t at_time_val = 0;
        const bool has_at_time = ReadInt64(doc, "at_time", at_time_val);
        if (mode!="immediate" && mode!="start_long" && mode!="advance_long")
            return ErrorResponse(400,"unknown action mode");
        if (mode!="advance_long" && (!ReadU64Any(doc,"rule_id",rule_id) || !rule_id))
            return ErrorResponse(400,"rule_id is required");
        (void)ReadU64Any(doc, "actor", actor_id);
        (void)ReadU64Any(doc, "target", target_id);
        (void)ReadU64Any(doc, "action_id", action_id);

        ActionReceipt rc;
        int status_code = 200;
        {
            std::lock_guard<std::mutex> lock(worlds_mutex_);
            auto* sess_ptr = FindWorldSessionByKey(worlds_, world_key);
            if (!sess_ptr || !sess_ptr->ActiveRuntime()) {
                return ErrorResponse(404, "world not found", "not_found");
            }
            auto& sess = *sess_ptr;
            if (!CanAccessHostedWorld(principal,sess,"world:action"))
                return ErrorResponse(403,"world action denied","forbidden");
            auto* rt = sess.ActiveRuntime();
            const auto before = rt->Snapshot();
            if (has_exp_rev && before.revision != exp_rev) {
                Value::Object conflict_det;
                common_detail::PutField(conflict_det, "expected_revision", MakeDecimalU64(exp_rev));
                common_detail::PutField(conflict_det, "actual_revision", MakeDecimalU64(before.revision));
                const Value det = common_detail::MakeObject(std::move(conflict_det));
                return ErrorResponse(
                    409,
                    "Optimistic concurrency conflict: expected revision " + std::to_string(exp_rev) +
                        " != actual revision " + std::to_string(before.revision),
                    "revision_conflict",
                    &det);
            }

            if (sess.ObjectPackage()) {
                if (mode!="immediate" || has_at_time)
                    return ErrorResponse(400,"世界包行动在当前时刻结算","invalid_action");
                if (principal.subject.starts_with("player:") ||
                    (sess.gameplay && std::any_of(sess.gameplay->roles.begin(),sess.gameplay->roles.end(),
                        [&](const auto& role){return role.actor==actor_id;})))
                    return ErrorResponse(403,"请从角色席位参与该行动","role_required");
                std::string issue;
                if (!EncodeObjectAction(sess,rule_id,PersistentIdentity{target_id},Member(doc,"parameters"),params,issue))
                    return ErrorResponse(400,issue,"invalid_action");
            }
            if (sess.runtime && rule_id==AuthorMutationRule)
                return ErrorResponse(403,"编辑只能提交到创作试运行","trial_required");
            std::uint64_t effective_actor = actor_id;
            if (mode == "advance_long") {
                const auto active=rt->GetActiveLongAction(action_id);
                if (!active || (effective_actor && effective_actor!=active->request.actor.value))
                    return ErrorResponse(409,"持续行动或所属对象不匹配","action_conflict");
                effective_actor=active->request.actor.value;
                rule_id=active->request.rule_id;
                if (sess.PendingRule(*active) &&
                    (has_at_time || requested_state_str!="CANCELLED"))
                    return ErrorResponse(400,"该行动按世界时间结算，只能主动取消","scheduled_action");
            }
            if (sess.runtime && sess.Advances(rule_id)) return ErrorResponse(403,"请通过世界推进入口控制时钟","advance_required");
            if (blueprint_play::Autonomous(sess,effective_actor)) return ErrorResponse(403,"该角色由世界时钟调度","autonomous_actor");
            if (effective_actor==0) return ErrorResponse(400,"actor is required for this action");
            if (sess.subsystems && effective_actor != 0) {
                const std::string akey = std::to_string(effective_actor);
                const auto holder=sess.subsystems->control_handoff.GetControlBinding(akey);
                if (!holder && !expected_binding_id.empty()) return ErrorResponse(409,"原控制绑定已失效","control_changed");
                if (holder) {
                    u64 revision{};
                    if (!ReadU64Any(doc,"binding_revision",revision) || revision!=holder->revision)
                        return ErrorResponse(409,"请使用当前的控制修订","control_changed");
                    if (!holder->Accepts(rule_id,before.time)) return ErrorResponse(403,"行动超出授权范围或已过期","control_denied");
                    CommonServiceError cerr;
                    if (!sess.subsystems->control_handoff.ValidateActorActionAuthority(
                            akey, principal.subject, expected_binding_id, &cerr)) {
                        return ErrorResponse(
                            403,
                            cerr.reason.empty()
                                ? ("Principal '" + principal.subject + "' does not hold active control authority over actor " + akey)
                                : cerr.reason,
                            "control_authority_denied");
                    }
                }
            }

            if (mode == "advance_long") {
                if (action_id == 0) return ErrorResponse(400, "action_id required for advance_long");
                const ActionState target_st = ParseActionStateName(requested_state_str, ActionState::COMPLETED);
                std::optional<WorldTime> opt_time;
                if (has_at_time) opt_time = static_cast<WorldTime>(at_time_val);
                RuleId act_rule = rule_id;
                PersistentIdentity act_actor{}, act_target{};
                if (const auto rec_opt = rt->GetAction(action_id); rec_opt.has_value()) {
                    act_rule = rec_opt->request.rule_id;
                    act_actor = rec_opt->request.actor;
                    act_target = rec_opt->request.target;
                }
                rc = rt->AdvanceLongAction(
                    action_id, target_st, opt_time, sess.next_action_req_seq++);
                if (rc.Succeeded()) {
                    const auto after = rt->Snapshot();
                    RecordSnapshotTransitionLocked(
                        sess, before, after,
                        rc.action_id, act_rule, act_actor, act_target, principal.subject, false);
                    PersistSessionDeltaLocked(sess, before, after);
                }
            } else {
                actor_id = effective_actor;
                ActionRequest req;
                req.address = rt->GetAddress();
                req.actor = PersistentIdentity{actor_id};
                if (target_id != 0) req.target = PersistentIdentity{target_id};
                req.rule_id = rule_id;
                req.request_id = sess.next_action_req_seq++;
                req.parameters = params;
                if (has_exp_rev) req.expected_revision = exp_rev;
                if (has_at_time) req.at_time = static_cast<WorldTime>(at_time_val);

                sess.CaptureComputation(req.rule_id);
                if (mode == "start_long") {
                    req.requested_state = (requested_state_str == "PREPARED" || requested_state_str == "WAITING")
                        ? ParseActionStateName(requested_state_str, ActionState::RUNNING)
                        : ActionState::RUNNING;
                    if (runtime_detail::TimedRule(sess,req.rule_id)) req.requested_state=ActionState::RUNNING;
                    rc = rt->StartLongAction(req);
                    if (rc.Succeeded()) {
                        const auto after = rt->Snapshot();
                        RecordSnapshotTransitionLocked(
                            sess, before, after,
                            rc.action_id, rule_id, req.actor, req.target, principal.subject, true);
                        PersistSessionDeltaLocked(sess, before, after);
                    }
                } else {
                    rc = SubmitSessionAction(sess, req);
                    if (rc.Succeeded()) {
                        const auto after = rt->Snapshot();
                        if (sess.projection) sess.projection->SyncFromSnapshot(after);
                        RecordSnapshotTransitionLocked(
                            sess, before, after,
                            rc.action_id, rule_id, req.actor, req.target, principal.subject, rc.state==ActionState::RUNNING);
                        PersistSessionDeltaLocked(sess, before, after);
                    }
                }
            }
            if (rc.Succeeded() && sess.UsesRoleActions()) {
                (void)SettleDueLocked(sess,true,sess.Advances(rule_id) && mode!="advance");
                rc.revision=rt->GetRevision();
                rc.time=rt->GetWorldTime();
                if (!sess.clock_error.empty()) rc.reason=sess.clock_error;
            }
            if (!rc.Succeeded()) {
                status_code = (rc.error_code == ErrorCode::ERR_WORLD_STALE_REVISION) ? 409 : 400;
            }
        }
        Value::Object out;
        common_detail::PutField(out, "ok", Value{rc.Succeeded()});
        common_detail::PutField(out, "world_key", Value{world_key});
        common_detail::PutField(out, "action_id", MakeDecimalU64(rc.action_id));
        common_detail::PutField(out, "state", Value{ActionStateName(rc.state)});
        common_detail::PutField(out, "effects_applied", Value{rc.effects_applied});
        common_detail::PutField(out, "revision", MakeDecimalU64(rc.revision));
        common_detail::PutField(out, "world_time", MakeDecimalI64(rc.time));
        common_detail::PutField(out, "reason", Value{rc.reason});
        if (!rc.Succeeded()) common_detail::PutField(out, "error", Value{rc.reason.empty() ? "action rejected" : rc.reason});
        EmitStudioEvent("world_action", common_detail::MakeObject(out));
        return JsonResponse(status_code, common_detail::MakeObject(std::move(out)));
    }

    if (path == "/api/v1/worlds/branch") {
        CommonPrincipalRef principal;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:create", &principal, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string world_key, branch_id, from_ckpt_id;
        if (!common_detail::ReadString(doc, "world_key", world_key) ||
            !common_detail::ReadString(doc, "branch_id", branch_id) || branch_id.empty()) {
            return ErrorResponse(400, "world_key and branch_id are required");
        }
        (void)common_detail::ReadString(doc, "checkpoint_id", from_ckpt_id);
        branch_id = SanitizeId(branch_id);

        std::lock_guard<std::mutex> lock(worlds_mutex_);
        auto wit = worlds_.find(world_key);
        if (wit == worlds_.end() || !wit->second.ActiveRuntime()) {
            return ErrorResponse(404, "world not found", "not_found");
        }
        return CreateBranchLocked(wit->second, branch_id, from_ckpt_id, principal);
    }

    if (path == "/api/v1/worlds/checkpoint") {
        CommonPrincipalRef principal;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:checkpoint", &principal, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string world_key, label = "manual";
        if (!common_detail::ReadString(doc, "world_key", world_key)) {
            return ErrorResponse(400, "world_key is required");
        }
        (void)common_detail::ReadString(doc, "label", label);

        std::lock_guard<std::mutex> lock(worlds_mutex_);
        auto* sess_ptr = FindWorldSessionByKey(worlds_, world_key);
        if (!sess_ptr || !sess_ptr->ActiveRuntime()) {
            return ErrorResponse(404, "world not found", "not_found");
        }
        auto& sess = *sess_ptr;
        return CreateCheckpointLocked(sess, label);
    }

    if (path == "/api/v1/worlds/restore") {
        CommonPrincipalRef principal;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:restore", &principal, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string world_key, checkpoint_id;
        if (!common_detail::ReadString(doc, "world_key", world_key)) {
            return ErrorResponse(400, "world_key is required");
        }
        (void)common_detail::ReadString(doc, "checkpoint_id", checkpoint_id);

        std::lock_guard<std::mutex> lock(worlds_mutex_);
        auto wit = worlds_.find(world_key);
        if (wit == worlds_.end() || !wit->second.ActiveRuntime()) {
            return ErrorResponse(404, "world not found", "not_found");
        }
        auto& sess = wit->second;
        if (sess.checkpoints.empty()) return ErrorResponse(404, "no checkpoints recorded", "not_found");
        const HostSavedCheckpoint* target_ck = &sess.checkpoints.back();
        if (!checkpoint_id.empty()) {
            target_ck = nullptr;
            for (const auto& ck : sess.checkpoints) {
                if (ck.checkpoint_id == checkpoint_id) {
                    target_ck = &ck;
                    break;
                }
            }
            if (target_ck == nullptr) return ErrorResponse(404, "checkpoint not found", "not_found");
        }

        return RestoreCheckpointLocked(sess, *target_ck);
    }

    if (path == "/api/v1/worlds/query-page") {
        CommonPrincipalRef principal;
        int auth_status = 401;
        std::string auth_err;
        if (!RequireAuthorizedPrincipal(headers, &doc, query, "world:query", &principal, &auth_status, &auth_err)) {
            return ErrorResponse(auth_status, auth_err, auth_status == 401 ? "unauthorized" : "forbidden");
        }
        std::string op = "start", world_key, cursor_id, filter_expr, mode_str = "FIXED_SNAPSHOT";
        (void)common_detail::ReadString(doc, "op", op);
        (void)common_detail::ReadString(doc, "world_key", world_key);
        (void)common_detail::ReadString(doc, "cursor_id", cursor_id);
        (void)common_detail::ReadString(doc, "filter_expr", filter_expr);
        (void)common_detail::ReadString(doc, "mode", mode_str);
        u64 page_size = 4;
        (void)ReadU64Any(doc, "page_size", page_size);
        if (page_size == 0 || page_size > 100) page_size = 4;

        std::lock_guard<std::mutex> lock(worlds_mutex_);
        if (op == "composed") {
            std::vector<std::string> wkeys;
            if (const auto* wv = Member(doc, "world_keys")) {
                if (const auto* arr = std::get_if<Value::Array>(&wv->data)) {
                    for (const auto& item : *arr) {
                        if (const auto* s = std::get_if<std::string>(&item.data)) wkeys.push_back(*s);
                    }
                }
            }
            if (wkeys.empty()) {
                for (const auto& [wk, _] : worlds_) wkeys.push_back(wk);
            }
            bool req_common = true;
            (void)common_detail::ReadBool(doc, "require_common_boundary", req_common);
            const auto cres = pagination_svc_.QueryComposedWorlds(wkeys, req_common);
            Value::Array per_arr;
            for (const auto& pw : cres.per_world_results) {
                Value::Object o;
                common_detail::PutField(o, "world_key", Value{pw.world_id});
                common_detail::PutField(o, "definition_id", Value{pw.definition_id});
                common_detail::PutField(o, "world_time", MakeDecimalU64(pw.world_time));
                common_detail::PutField(o, "revision", MakeDecimalU64(pw.revision));
                common_detail::PutField(o, "value", MakeDecimalI64(pw.value));
                per_arr.push_back(common_detail::MakeObject(std::move(o)));
            }
            Value::Object out;
            common_detail::PutField(out, "ok", Value{cres.ok});
            common_detail::PutField(out, "common_boundary_supported", Value{cres.common_boundary_supported});
            common_detail::PutField(out, "results", Value{std::move(per_arr)});
            if (!cres.missing_condition.empty()) common_detail::PutField(out, "missing_condition", Value{cres.missing_condition});
            return JsonResponse(200, common_detail::MakeObject(std::move(out)));
        }

        const auto* sess_ptr = FindWorldSessionByKey(worlds_, world_key);
        if (!sess_ptr || !sess_ptr->ActiveRuntime()) {
            return ErrorResponse(404, "world not found", "not_found");
        }
        const auto& sess = *sess_ptr;
        const auto snap = sess.ActiveRuntime()->Snapshot();
        std::vector<std::string> items;
        for (const auto& [pid, est] : snap.entities) {
            const auto lit = sess.entity_labels.find(pid);
            if (lit != sess.entity_labels.end() && lit->second.retired) continue;
            std::string row = "#" + std::to_string(pid.value) + " " +
                (lit != sess.entity_labels.end() ? lit->second.name : "Entity") +
                " [" + (lit != sess.entity_labels.end() ? lit->second.category : "entity") + "]";
            for (const auto& [fid, pv] : est.fields) {
                const auto fdef = sess.field_defs.find(fid);
                if (fdef != sess.field_defs.end() && fdef->second.visibility == "author_only") continue;
                const std::string fn = fdef != sess.field_defs.end() ? fdef->second.name : ("f" + std::to_string(fid));
                row += " " + fn + "=" + SerializeCompactJson(sub_detail::PropToJson(pv));
            }
            items.push_back(std::move(row));
        }
        pagination_svc_.SetSnapshotItems(snap.revision, std::move(items));
        pagination_svc_.AdvanceCurrentTick(static_cast<u64>(std::max<WorldTime>(0, snap.time)));

        QueryCursorContext qctx{"studio-ui", world_key, "v1", filter_expr};
        PagedQueryResult pres = (op == "next" && !cursor_id.empty())
            ? pagination_svc_.NextPage(cursor_id, qctx)
            : pagination_svc_.StartQuery(
                  qctx,
                  mode_str == "CONTINUOUS_EVOLVING" ? PaginationMode::CONTINUOUS_EVOLVING : PaginationMode::FIXED_SNAPSHOT,
                  snap.revision,
                  static_cast<std::size_t>(page_size),
                  100);

        Value::Array iarr, rarr;
        for (const auto& s : pres.items) iarr.push_back(Value{s});
        for (const auto r : pres.observed_revisions) rarr.push_back(MakeDecimalU64(r));

        Value::Object out;
        common_detail::PutField(out, "ok", Value{pres.ok});
        common_detail::PutField(out, "items", Value{std::move(iarr)});
        common_detail::PutField(out, "observed_revisions", Value{std::move(rarr)});
        common_detail::PutField(out, "next_cursor_id", Value{pres.next_cursor_id});
        common_detail::PutField(out, "has_more", Value{pres.has_more});
        common_detail::PutField(out, "complete_coverage", Value{pres.complete_coverage});
        if (pres.error) common_detail::PutField(out, "error", Value{pres.error->reason});
        return JsonResponse(pres.ok ? 200 : 400, common_detail::MakeObject(std::move(out)));
    }

    return ErrorResponse(404, "unknown API endpoint: " + std::string(path), "not_found");
}

} // namespace worldloom::apps
