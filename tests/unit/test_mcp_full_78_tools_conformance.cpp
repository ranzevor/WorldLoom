#include <worldloom/external/mcp_bridge_service.hpp>
#include <worldloom/package/agent_extension_service.hpp>
#include <worldloom/package/authoring_workbench_service.hpp>
#include <worldloom/package/model_execution_service.hpp>

#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::external;
using namespace worldloom::kernel;
using namespace worldloom::narrative;
using namespace worldloom::observability;
using namespace worldloom::package;
using namespace worldloom::sensory;

namespace {

int g_pass = 0;
int g_fail = 0;

void Check(bool cond, const char* msg) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::cerr << "[FAIL] " << msg << "\n";
    }
}

void Require(bool cond, const char* msg) {
    if (!cond) {
        ++g_fail;
        std::cerr << "[FATAL] " << msg << "\n";
        std::exit(1);
    }
    ++g_pass;
}

CommonScope MakeScope(std::string proj, std::string world, std::string inst) {
    CommonScope s;
    s.project = CommonResourceRef{"worldloom.local", "project", std::move(proj)};
    s.world = CommonResourceRef{"worldloom.local", "world", std::move(world)};
    s.instance = CommonResourceRef{"worldloom.local", "instance", std::move(inst)};
    return s;
}

Value MakeArgs(const CommonScope& scope,
               const CommonVersionRef& profile,
               std::optional<std::string> bkey,
               Value input) {
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = profile;
    ctx.purpose = "mcp-78-conformance";
    ctx.business_key = std::move(bkey);
    return Value(Value::Object{
        {"contract_version", Value("1")},
        {"context", ctx.ToValue()},
        {"input", std::move(input)},
    });
}

CommonToolResult ExtractResult(const Value& rpc_resp) {
    CommonToolResult out;
    const Value* r = Member(rpc_resp, "result");
    if (!r) return out;
    const Value* sc = Member(*r, "structuredContent");
    if (!sc) return out;
    (void)CommonToolResult::FromValue(*sc, out);
    return out;
}

void GrantAllFullPermissions(AuthorizationService& auth,
                             const CommonPrincipalRef& principal,
                             const CommonResourceRef& project) {
    CommonScope s;
    s.project = project;
    static constexpr const char* kActions[] = {
        "capability:list", "draft:create", "draft:read", "draft:edit", "draft:validate",
        "definition:compile", "definition:register", "definition:read",
        "world:validate", "world:preview", "world:publish", "world:create",
        "world:query", "world:action", "world:checkpoint", "world:restore",
        "world:migrate", "operation:read", "operation:deliver", "operation:recover",
        "extension:develop", "extension:build", "extension:test",
        "model:register", "model_task:request", "model_task:claim", "model_task:submit",
        "task:manage", "budget:manage", "budget:read",
        "runtime:read", "runtime:manage", "runtime:advance",
        "binding:manage", "binding:read", "subscription:manage",
        "control:manage", "connection:manage",
        "external:manage", "external:input", "external:execute",
        "retention:manage", "policy:read", "policy:admin",
        "policy:review", "policy:revoke_review",
    };
    for (const char* act : kActions) {
        auth.GrantPermission(principal, act, s);
    }
}

void TestAll78ToolsAndRbacMatrix() {
    AuthoringWorkbenchService wb("worldloom.local");
    ModelExecutionService exec(wb.Authorization(), wb.Operations(), wb.Budgets(), "worldloom.local");
    AgentExtensionWorkbench ext_wb(wb, exec);

    const CommonPrincipalRef admin{"worldloom.local", "admin-author"};
    const CommonPrincipalRef reviewer{"worldloom.local", "reviewer-1"};
    const CommonPrincipalRef observer{"worldloom.local", "observer-readonly"};
    const CommonScope scope = MakeScope("proj-m78", "w-m78", "i-m78");

    wb.Authorization().RegisterPrincipalCredential("tok-admin", admin);
    wb.Authorization().RegisterPrincipalCredential("tok-reviewer", reviewer);
    wb.Authorization().RegisterPrincipalCredential("tok-observer", observer);

    GrantAllFullPermissions(wb.Authorization(), admin, scope.project);
    CommonScope proj_scope;
    proj_scope.project = scope.project;
    wb.Authorization().GrantPermission(reviewer, "policy:read", proj_scope);
    wb.Authorization().GrantPermission(reviewer, "policy:review", proj_scope);
    wb.Authorization().GrantPermission(reviewer, "policy:revoke_review", proj_scope);
    wb.Authorization().GrantPermission(reviewer, "operation:read", proj_scope);
    wb.Authorization().GrantPermission(reviewer, "operation:deliver", proj_scope);

    wb.Authorization().GrantPermission(observer, "world:query", proj_scope);
    wb.Authorization().GrantPermission(observer, "operation:read", proj_scope);
    wb.Authorization().GrantPermission(observer, "operation:deliver", proj_scope);

    McpBridgeService bridge;
    bridge.BindWorkbench(ext_wb);
    McpStdioTransport srv(bridge);
    McpStdioClient cli(srv, "tok-admin");

    auto call = [&](std::string_view name, std::optional<std::string> bkey, Value input) {
        return ExtractResult(cli.CallTool(name, MakeArgs(scope, wb.ScalarProfileRef(), std::move(bkey), std::move(input))));
    };

    // 1. Verify exact 78 unique Doc 13 tool names exposed via MCP tools/list.
    const Value tools_resp = cli.ListTools();
    const Value* tools_arr = Member(*Member(tools_resp, "result"), "tools");
    Require(tools_arr != nullptr, "tools/list has tools array");
    const auto& vec = std::get<Value::Array>(tools_arr->data);
    Check(vec.size() == 78u, "MCP tools/list exposes exact 78 Doc 13 tools");
    std::set<std::string> listed_names;
    for (const auto& t : vec) {
        const Value* n = Member(t, "name");
        if (n && std::holds_alternative<std::string>(n->data)) {
            listed_names.insert(std::get<std::string>(n->data));
        }
    }
    Check(listed_names.size() == 78u, "All 78 MCP tool names are distinct");
    for (const auto tool_sv : AgentExtensionWorkbench::kPlatformMcpToolNames) {
        Check(listed_names.contains(std::string(tool_sv)), "Every Doc 13 platform tool is listed");
    }

    // 2. Group B: Tasks, objectives & budgets (8 tools) + idempotency + RBAC deny.
    const auto t_create = call("worldloom_create_task", "bk-task-1", Value(Value::Object{
        {"title", Value("Refactor world")},
        {"intent", Value("Validate task lifecycle")},
        {"plan_steps", Value(Value::Array{Value("step-a"), Value("step-b")})},
    }));
    Require(t_create.Succeeded() && t_create.data.has_value(), "worldloom_create_task succeeds");
    const auto t_create_replay = call("worldloom_create_task", "bk-task-1", Value(Value::Object{
        {"title", Value("Refactor world")},
        {"intent", Value("Validate task lifecycle")},
        {"plan_steps", Value(Value::Array{Value("step-a"), Value("step-b")})},
    }));
    Check(t_create_replay.Succeeded() && t_create_replay.operation->operation == t_create.operation->operation,
          "worldloom_create_task replays idempotently by business_key");

    CommonResourceRef task_ref;
    Require(common_detail::ReadStruct(t_create.data->value, "task_ref", task_ref), "read task_ref");
    const auto t_get = call("worldloom_get_task", std::nullopt, Value(Value::Object{{"task", task_ref.ToValue()}}));
    Check(t_get.Succeeded(), "worldloom_get_task succeeds");
    const auto t_rev = call("worldloom_revise_task_plan", "bk-task-rev", Value(Value::Object{
        {"task", task_ref.ToValue()},
        {"expected_plan_revision", Value("1")},
        {"plan_steps", Value(Value::Array{Value("step-a"), Value("step-c")})},
    }));
    Check(t_rev.Succeeded(), "worldloom_revise_task_plan succeeds");
    const auto t_ctrl = call("worldloom_control_task", "bk-task-start", Value(Value::Object{
        {"task", task_ref.ToValue()},
        {"command", Value("start")},
    }));
    Check(t_ctrl.Succeeded(), "worldloom_control_task succeeds");

    const auto b_root = call("worldloom_create_resource_budget", "bk-bud-root", Value(Value::Object{
        {"budget_id", Value("bud-root")},
        {"limit", Value("100")},
        {"unit", Value("compute_units")},
    }));
    Check(b_root.Succeeded(), "worldloom_create_resource_budget (root) succeeds");
    const auto b_child = call("worldloom_create_resource_budget", "bk-bud-child", Value(Value::Object{
        {"budget_id", Value("bud-child")},
        {"parent_budget_id", Value("bud-root")},
        {"derivation_mode", Value("preallocated")},
        {"limit", Value("40")},
    }));
    Check(b_child.Succeeded(), "worldloom_create_resource_budget (child) succeeds");
    const auto b_get = call("worldloom_get_resource_budget", std::nullopt, Value(Value::Object{
        {"budget_id", Value("bud-child")},
    }));
    Check(b_get.Succeeded(), "worldloom_get_resource_budget succeeds");
    const auto b_rev = call("worldloom_revise_resource_budget", "bk-bud-rev", Value(Value::Object{
        {"budget_id", Value("bud-child")},
        {"new_limit", Value("50")},
    }));
    Check(b_rev.Succeeded(), "worldloom_revise_resource_budget succeeds");

    // 3. Group C: Draft branch, 3-way merge, class revision, compile/publish/create live world.
    const auto d0 = call("worldloom_create_world_draft", "bk-d0", Value(Value::Object{
        {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
        {"semantics", wb.ScalarSemanticsRef().ToValue()},
    }));
    Require(d0.Succeeded(), "create base draft");
    CommonDraftRecord d0_rec;
    Require(CommonDraftRecord::FromValue(d0.data->value, d0_rec), "parse d0");

    const auto d_br = call("worldloom_create_draft_branch", "bk-dbr", Value(Value::Object{
        {"base_draft", d0_rec.draft.resource.ToValue()},
        {"new_branch_id", Value("draft-feature")},
    }));
    Require(d_br.Succeeded(), "worldloom_create_draft_branch succeeds");
    CommonDraftRecord d_br_rec;
    Require(CommonDraftRecord::FromValue(d_br.data->value, d_br_rec), "parse d_br");

    // Edit disjoint keys on main draft vs branch draft -> clean 3-way merge!
    const CommonTypedValue edit_main{wb.SchemaRefFor("TypedValue"), Value(Value::Object{{"key", Value("alpha")}, {"value", Value("1")}})};
    const CommonTypedValue edit_branch{wb.SchemaRefFor("TypedValue"), Value(Value::Object{{"key", Value("beta")}, {"value", Value("2")}})};
    Require(call("worldloom_edit_world_draft", "bk-ed-main", Value(Value::Object{
        {"draft", d0_rec.draft.ToValue()},
        {"edits", Value(Value::Array{edit_main.ToValue()})},
    })).Succeeded(), "edit main draft");
    Require(call("worldloom_edit_world_draft", "bk-ed-br", Value(Value::Object{
        {"draft", d_br_rec.draft.ToValue()},
        {"edits", Value(Value::Array{edit_branch.ToValue()})},
    })).Succeeded(), "edit branch draft");

    const auto d_merge = call("worldloom_merge_world_draft", "bk-merge", Value(Value::Object{
        {"target_draft", d0_rec.draft.resource.ToValue()},
        {"branch_draft", d_br_rec.draft.resource.ToValue()},
    }));
    Check(d_merge.Succeeded(), "worldloom_merge_world_draft succeeds via WorldThreeWayMerger");

    const auto cls_bad = call("worldloom_create_class_revision", "bk-cls-bad", Value(Value::Object{
        {"class_name", Value("BadContainer")},
        {"base_class_id", Value("1")},
        {"trait_ids", Value(Value::Array{Value("9999")})},
    }));
    Check(!cls_bad.Succeeded(), "worldloom_create_class_revision rejects unknown trait id 9999");

    // Validate, preview, publish v1, and create live world instance.
    const auto d_cur = call("worldloom_get_world_draft", std::nullopt, Value(Value::Object{
        {"draft", d0_rec.draft.resource.ToValue()},
    }));
    Require(d_cur.Succeeded(), "get merged draft");
    CommonDraftRecord d_cur_rec;
    Require(CommonDraftRecord::FromValue(d_cur.data->value, d_cur_rec), "parse merged draft");

    const auto v1 = call("worldloom_validate_world_draft", "bk-v1", Value(Value::Object{
        {"draft", d_cur_rec.draft.ToValue()},
        {"catalog", wb.CatalogSnapshotRef().ToValue()},
        {"semantics", wb.ScalarSemanticsRef().ToValue()},
        {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
    }));
    Require(v1.Succeeded(), "validate v1");
    CommonValidationReport v1_rec;
    Require(CommonValidationReport::FromValue(v1.data->value, v1_rec), "parse v1");

    const auto p1 = call("worldloom_preview_world", "bk-p1", Value(Value::Object{
        {"draft", d_cur_rec.draft.ToValue()},
        {"validation", v1_rec.reference.ToValue()},
        {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("m78-preview")}.ToValue()},
        {"inputs", Value(Value::Array{})},
        {"queries", Value(Value::Array{})},
        {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
    }));
    Require(p1.Succeeded(), "preview v1");
    CommonPreviewResult p1_rec;
    Require(CommonPreviewResult::FromValue(p1.data->value, p1_rec), "parse p1");

    const auto pub1 = call("worldloom_publish_world", "bk-pub1", Value(Value::Object{
        {"draft", d_cur_rec.draft.ToValue()},
        {"validation", v1_rec.reference.ToValue()},
        {"preview", p1_rec.reference.ToValue()},
        {"dependencies", Value(Value::Array{})},
    }));
    Require(pub1.Succeeded(), "publish v1");
    CommonWorldReleaseRecord pub1_rec;
    Require(CommonWorldReleaseRecord::FromValue(pub1.data->value, pub1_rec), "parse pub1");

    const auto w_create = call("worldloom_create_world", "bk-w1", Value(Value::Object{
        {"release", pub1_rec.reference.ToValue()},
        {"initial", CommonTypedValue{
            wb.SchemaRefFor("Identifier"),
            Value(Value::Object{{"initial_time", Value("0")}})}.ToValue()},
        {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
    }));
    Require(w_create.Succeeded(), "create live world");
    CommonInstanceResult w_inst;
    Require(CommonInstanceResult::FromValue(w_create.data->value, w_inst), "parse world inst");

    // Seed an entity with both public field (1) and hidden author-only field (90001) on the live WorldRuntime.
    wb.WithWorldKernelRuntime(w_inst.world, [](WorldRuntime& rt) {
        std::map<u32, PropertyValue> fields;
        fields.emplace(1u, PropertyValue(i64{42}));
        fields.emplace(90001u, PropertyValue(std::string("author-secret-note")));
        static_cast<void>(rt.CreateEntity(PersistentIdentity{500}, fields));
    });

    // 4. Group B (objective on live world) & Group D (query_entity, runtime, execution, advance, explain).
    const auto obj_eval = call("worldloom_evaluate_objective", std::nullopt, Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"entity_id", Value("500")},
        {"metric_field_id", Value("1")},
        {"target_threshold", Value("40")},
    }));
    Check(obj_eval.Succeeded(), "worldloom_evaluate_objective succeeds on live WorldRuntime");

    const auto qe_author = call("worldloom_query_entity", std::nullopt, Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"entity_id", Value("500")},
        {"view", Value("author")},
    }));
    Check(qe_author.Succeeded() && Member(*Member(qe_author.data->value, "fields"), "90001") != nullptr,
          "worldloom_query_entity author view includes field 90001");

    // Switch to observer: actor view strips 90001; author view denied; mutations denied.
    cli.SetAuthToken("tok-observer");
    const auto qe_obs_actor = call("worldloom_query_entity", std::nullopt, Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"entity_id", Value("500")},
        {"view", Value("actor")},
    }));
    Check(qe_obs_actor.Succeeded() && Member(*Member(qe_obs_actor.data->value, "fields"), "90001") == nullptr,
          "worldloom_query_entity actor view strips hidden author fields >= 90000");
    const auto qe_obs_author = call("worldloom_query_entity", std::nullopt, Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"entity_id", Value("500")},
        {"view", Value("author")},
    }));
    Check(!qe_obs_author.Succeeded(), "Observer denied view=author on worldloom_query_entity");
    const auto obs_denied_task = call("worldloom_create_task", "bk-obs-deny", Value(Value::Object{
        {"title", Value("Unauthorized")},
    }));
    Check(!obs_denied_task.Succeeded(), "Observer denied worldloom_create_task");
    const auto obs_explain = call("worldloom_explain_operation", std::nullopt, Value(Value::Object{
        {"operation", t_create.operation->operation.ToValue()},
        {"view", Value("author")},
    }));
    Check(obs_explain.Succeeded() && Member(obs_explain.data->value, "receipts") == nullptr,
          "Observer worldloom_explain_operation downgrades to actor view without author receipts");

    // Back to admin for remaining groups.
    cli.SetAuthToken("tok-admin");
    const auto admin_explain = call("worldloom_explain_operation", std::nullopt, Value(Value::Object{
        {"operation", t_create.operation->operation.ToValue()},
        {"view", Value("author")},
    }));
    Check(admin_explain.Succeeded() && Member(admin_explain.data->value, "receipts") != nullptr,
          "Admin worldloom_explain_operation exposes receipts and valid audit chain");

    const auto rt_get = call("worldloom_get_world_runtime", std::nullopt, Value(Value::Object{
        {"world", w_inst.world.ToValue()},
    }));
    Check(rt_get.Succeeded(), "worldloom_get_world_runtime succeeds");
    const auto rt_exec = call("worldloom_set_world_execution", "bk-exec-1", Value(Value::Object{
        {"instance_id", Value(w_inst.world.id)},
        {"stage", Value("suspended")},
    }));
    Check(rt_exec.Succeeded(), "worldloom_set_world_execution (suspended) succeeds");
    const auto rt_exec2 = call("worldloom_set_world_execution", "bk-exec-2", Value(Value::Object{
        {"instance_id", Value(w_inst.world.id)},
        {"stage", Value("active")},
    }));
    Check(rt_exec2.Succeeded(), "worldloom_set_world_execution (active) succeeds");
    const auto rt_adv = call("worldloom_request_world_advancement", "bk-adv-1", Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"target_time", Value("10")},
    }));
    Check(rt_adv.Succeeded(), "worldloom_request_world_advancement advances live WorldRuntime time");

    // 5. Group E: World branch, adopt, history change (6 tools).
    const auto w_br = call("worldloom_create_world_branch", "bk-wbr-1", Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"source_branch", Value("main")},
        {"new_branch_id", Value("branch-alt")},
    }));
    Check(w_br.Succeeded(), "worldloom_create_world_branch clones live WorldRuntime");
    const auto w_bplan = call("worldloom_plan_branch_adoption", std::nullopt, Value(Value::Object{
        {"target_branch", Value("main")},
        {"source_branch", Value("branch-alt")},
    }));
    Check(w_bplan.Succeeded(), "worldloom_plan_branch_adoption succeeds");
    const auto w_badopt = call("worldloom_apply_branch_adoption", "bk-badopt-1", Value(Value::Object{
        {"target_branch", Value("main")},
        {"source_branch", Value("branch-alt")},
    }));
    Check(w_badopt.Succeeded(), "worldloom_apply_branch_adoption succeeds");
    const auto h_plan = call("worldloom_plan_history_change", std::nullopt, Value(Value::Object{
        {"delta_n", Value("3")},
    }));
    Require(h_plan.Succeeded(), "worldloom_plan_history_change succeeds");
    std::string h_cid;
    Require(common_detail::ReadString(h_plan.data->value, "change_id", h_cid), "read history change_id");
    const auto h_apply = call("worldloom_apply_history_change", "bk-happly-1", Value(Value::Object{
        {"change_id", Value(h_cid)},
    }));
    Check(h_apply.Succeeded(), "worldloom_apply_history_change succeeds");
    const auto h_get = call("worldloom_get_history_change", std::nullopt, Value(Value::Object{
        {"change_id", Value(h_cid)},
    }));
    Check(h_get.Succeeded(), "worldloom_get_history_change succeeds");

    // 6. Group F: App bindings & durable subscriptions with 3-stage ACK (7 tools).
    const auto ab_c = call("worldloom_create_application_binding", "bk-ab-c", Value(Value::Object{
        {"binding_id", Value("bind-1")},
        {"app_id", Value("studio-app")},
        {"instance_id", Value(w_inst.world.id)},
    }));
    Check(ab_c.Succeeded(), "worldloom_create_application_binding succeeds");
    const auto ab_g = call("worldloom_get_application_binding", std::nullopt, Value(Value::Object{
        {"binding_id", Value("bind-1")},
    }));
    Check(ab_g.Succeeded(), "worldloom_get_application_binding succeeds");
    const auto ab_cl = call("worldloom_close_application_binding", "bk-ab-cl", Value(Value::Object{
        {"binding_id", Value("bind-1")},
    }));
    Check(ab_cl.Succeeded(), "worldloom_close_application_binding succeeds");

    const auto sub_c = call("worldloom_create_subscription", "bk-sub-c", Value(Value::Object{
        {"subscription_id", Value("sub-1")},
        {"branch_id", Value("main")},
        {"app_binding_id", Value("bind-1")},
    }));
    Check(sub_c.Succeeded(), "worldloom_create_subscription succeeds");
    const auto sub_r = call("worldloom_read_subscription", std::nullopt, Value(Value::Object{
        {"subscription_id", Value("sub-1")},
        {"from_position", Value("1")},
    }));
    Check(sub_r.Succeeded(), "worldloom_read_subscription succeeds");
    const auto sub_ack_t = call("worldloom_ack_subscription", "bk-sub-ack-t", Value(Value::Object{
        {"subscription_id", Value("sub-1")},
        {"ack_stage", Value("transport")},
        {"ack_position", Value("5")},
    }));
    const auto sub_ack_a = call("worldloom_ack_subscription", "bk-sub-ack-a", Value(Value::Object{
        {"subscription_id", Value("sub-1")},
        {"ack_stage", Value("applied")},
        {"ack_position", Value("3")},
    }));
    const auto sub_ack_p = call("worldloom_ack_subscription", "bk-sub-ack-p", Value(Value::Object{
        {"subscription_id", Value("sub-1")},
        {"ack_stage", Value("playback")},
        {"ack_position", Value("2")},
        {"media_channel", Value("1")},
    }));
    Check(sub_ack_t.Succeeded() && sub_ack_a.Succeeded() && sub_ack_p.Succeeded(),
          "worldloom_ack_subscription persists independent transport/applied/playback ACK stages");
    const auto sub_cl = call("worldloom_close_subscription", "bk-sub-cl", Value(Value::Object{
        {"subscription_id", Value("sub-1")},
    }));
    Check(sub_cl.Succeeded(), "worldloom_close_subscription succeeds");

    // 7. Group G: Actor control handoff (3 tools).
    const auto ctl_p = call("worldloom_plan_control_change", std::nullopt, Value(Value::Object{
        {"actor_id", Value("actor-1")},
        {"new_controller_id", Value("agent-ai")},
    }));
    Check(ctl_p.Succeeded(), "worldloom_plan_control_change succeeds");
    const auto ctl_a = call("worldloom_apply_control_change", "bk-ctl-a", Value(Value::Object{
        {"actor_id", Value("actor-1")},
        {"new_controller_id", Value("agent-ai")},
    }));
    Check(ctl_a.Succeeded(), "worldloom_apply_control_change succeeds");
    const auto ctl_g = call("worldloom_get_control_binding", std::nullopt, Value(Value::Object{
        {"actor_id", Value("actor-1")},
    }));
    Check(ctl_g.Succeeded(), "worldloom_get_control_binding succeeds");

    // 8. Group H: Cross-world 2PC & external bridge (10 tools).
    const auto xw_p = call("worldloom_plan_world_connection", std::nullopt, Value(Value::Object{
        {"connection_id", Value("xw-a-b")},
        {"source_world", Value("source-a")},
        {"target_world", Value("target-b")},
    }));
    Check(xw_p.Succeeded(), "worldloom_plan_world_connection succeeds");
    const auto xw_a = call("worldloom_apply_world_connection", "bk-xw-a", Value(Value::Object{
        {"connection_id", Value("xw-a-b")},
        {"source_world", Value("source-a")},
        {"target_world", Value("target-b")},
    }));
    Check(xw_a.Succeeded(), "worldloom_apply_world_connection succeeds");
    const auto xw_g = call("worldloom_get_world_connection", std::nullopt, Value(Value::Object{
        {"connection_id", Value("xw-a-b")},
    }));
    Check(xw_g.Succeeded(), "worldloom_get_world_connection succeeds");
    const auto xw_op = call("worldloom_submit_connection_operation", "bk-xw-op", Value(Value::Object{
        {"source_world", Value("source-a")},
        {"target_world", Value("target-b")},
        {"amount", Value("5")},
    }));
    Check(xw_op.Succeeded() && ext_wb.CrossWorld().TwoPcCommittedCount() >= 1u,
          "worldloom_submit_connection_operation commits via Sharding2PCHandoffEngine");

    const auto ext_p = call("worldloom_plan_external_connection", std::nullopt, Value(Value::Object{
        {"connection_id", Value("ext-erp")},
        {"target_system", Value("warehouse-erp")},
    }));
    Check(ext_p.Succeeded(), "worldloom_plan_external_connection succeeds");
    const auto ext_a = call("worldloom_apply_external_connection", "bk-ext-a", Value(Value::Object{
        {"connection_id", Value("ext-erp")},
        {"target_system", Value("warehouse-erp")},
        {"expected_unit", Value("cm")},
        {"unit_divisor", Value("10")},
    }));
    Check(ext_a.Succeeded(), "worldloom_apply_external_connection succeeds");
    const auto ext_g = call("worldloom_get_external_connection", std::nullopt, Value(Value::Object{
        {"connection_id", Value("ext-erp")},
    }));
    Check(ext_g.Succeeded(), "worldloom_get_external_connection succeeds");
    const auto ext_in = call("worldloom_submit_external_input", "bk-ext-in", Value(Value::Object{
        {"connection_id", Value("ext-erp")},
        {"record_id", Value("rec-1")},
        {"raw_value", Value("150")},
        {"raw_unit", Value("mm")},
    }));
    Check(ext_in.Succeeded(), "worldloom_submit_external_input succeeds");
    const auto ext_op = call("worldloom_submit_external_operation", "bk-ext-op", Value(Value::Object{
        {"connection_id", Value("ext-erp")},
    }));
    Require(ext_op.Succeeded(), "worldloom_submit_external_operation succeeds");
    std::string ext_op_id;
    Require(common_detail::ReadString(ext_op.data->value, "operation_id", ext_op_id), "read ext op id");
    const auto ext_op_g = call("worldloom_get_external_operation", std::nullopt, Value(Value::Object{
        {"operation_id", Value(ext_op_id)},
    }));
    Check(ext_op_g.Succeeded(), "worldloom_get_external_operation succeeds");

    // 9. Group I: World migration & data retention (5 tools).
    const auto mig_p = call("worldloom_plan_world_migration", std::nullopt, Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"target_release", pub1_rec.reference.ToValue()},
    }));
    Check(mig_p.Succeeded(), "worldloom_plan_world_migration succeeds");
    const auto mig_a = call("worldloom_apply_world_migration", "bk-mig-a", Value(Value::Object{
        {"world", w_inst.world.ToValue()},
        {"target_release", pub1_rec.reference.ToValue()},
    }));
    Check(mig_a.Succeeded(), "worldloom_apply_world_migration succeeds");

    // Seed an online checkpoint into Retention service and execute plan/apply/get retention.
    wb.WithWorldKernelRuntime(w_inst.world, [&](WorldRuntime& rt) {
        static_cast<void>(ext_wb.Retention().RegisterOnlineCheckpoint("ckpt-m78-1", rt.ExportCheckpoint()));
    });
    const auto ret_p = call("worldloom_plan_data_retention", std::nullopt, Value(Value::Object{
        {"checkpoint_id", Value("ckpt-m78-1")},
    }));
    Check(ret_p.Succeeded(), "worldloom_plan_data_retention succeeds");
    const auto ret_a = call("worldloom_apply_data_retention", "bk-ret-a", Value(Value::Object{
        {"checkpoint_id", Value("ckpt-m78-1")},
        {"branches_remapped_to_archive", Value(true)},
    }));
    Require(ret_a.Succeeded(), "worldloom_apply_data_retention succeeds");
    std::string ret_id;
    Require(common_detail::ReadString(ret_a.data->value, "retention_id", ret_id), "read retention_id");
    const auto ret_g = call("worldloom_get_data_retention", std::nullopt, Value(Value::Object{
        {"retention_id", Value(ret_id)},
    }));
    Check(ret_g.Succeeded(), "worldloom_get_data_retention succeeds");

    // 10. Group K: Adoption policies, candidates, reviews & revocations (5 tools).
    // Seed a policy candidate and exercise initialize, resolve, get_candidate, review, revoke.
    ScopedPolicyDefinition init_pol;
    init_pol.policy_ref = CommonVersionRef{CommonResourceRef{"worldloom.local", "policy", "pol-root"}, "1"};
    init_pol.scope_id = "global";
    CategoryPolicyRule pchange_rule;
    pchange_rule.category = "policy_change";
    pchange_rule.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    pchange_rule.required_approvals = 1;
    init_pol.categories["policy_change"] = pchange_rule;
    CategoryPolicyRule content_rule;
    content_rule.category = "content_update";
    content_rule.adoption_mode = AdoptionMode::MANUAL_CONFIRM;
    content_rule.required_approvals = 1;
    init_pol.categories["content_update"] = content_rule;

    CandidatePart ppart;
    ppart.part_id = "part-init-1";
    ppart.category = "policy_change";
    ppart.target_scope_id = "global";
    ppart.proposed_policy_definition = init_pol;
    ppart.RecomputeDiffDigest();
    const CommonResourceRef init_cand_ref{"worldloom.local", "candidate", "cand-init-1"};
    AdoptionCandidateRecord init_cand;
    init_cand.candidate_ref = init_cand_ref;
    init_cand.revision = 1;
    init_cand.submitted_world_revision = 1;
    init_cand.parts = {ppart};
    init_cand.validation_passed = true;
    init_cand.validation_evidence_id = "ev-1";
    Require(wb.Policies().SubmitOrEditCandidate(init_cand), "seed init candidate");

    const auto k_get_cand = call("worldloom_get_change_candidate", std::nullopt, Value(Value::Object{
        {"candidate", init_cand_ref.ToValue()},
    }));
    Check(k_get_cand.Succeeded(), "worldloom_get_change_candidate succeeds");

    const auto k_init = call("worldloom_initialize_adoption_policy", "bk-pol-init", Value(Value::Object{
        {"candidate", init_cand_ref.ToValue()},
    }));
    Check(k_init.Succeeded(), "worldloom_initialize_adoption_policy succeeds");

    const auto k_res = call("worldloom_resolve_adoption_policy", std::nullopt, Value(Value::Object{
        {"category", Value("content_update")},
        {"target_scope", Value("global")},
    }));
    Check(k_res.Succeeded(), "worldloom_resolve_adoption_policy succeeds");

    CandidatePart cpart;
    cpart.part_id = "part-content-1";
    cpart.category = "content_update";
    cpart.target_scope_id = "global";
    cpart.source_baseline_value = Value("old");
    cpart.proposed_value = Value("new");
    cpart.RecomputeDiffDigest();
    const CommonResourceRef content_cand_ref{"worldloom.local", "candidate", "cand-content-1"};
    AdoptionCandidateRecord content_cand;
    content_cand.candidate_ref = content_cand_ref;
    content_cand.revision = 1;
    content_cand.submitted_world_revision = 1;
    content_cand.parts = {cpart};
    content_cand.validation_passed = true;
    content_cand.validation_evidence_id = "ev-2";
    Require(wb.Policies().SubmitOrEditCandidate(content_cand), "seed content candidate");

    // Reviewer role reviews and revokes review.
    cli.SetAuthToken("tok-reviewer");
    const auto k_rev = call("worldloom_review_change", "bk-pol-rev", Value(Value::Object{
        {"candidate", content_cand_ref.ToValue()},
        {"part_ids", Value(Value::Array{Value("part-content-1")})},
        {"approved", Value(true)},
        {"expected_candidate_revision", Value("1")},
    }));
    Require(k_rev.Succeeded(), "worldloom_review_change succeeds under reviewer role");
    CommonResourceRef dec_ref;
    Require(common_detail::ReadStruct(k_rev.data->value, "decision_ref", dec_ref), "read decision_ref");
    const auto k_revoke = call("worldloom_revoke_change_review", "bk-pol-revoke", Value(Value::Object{
        {"decision", dec_ref.ToValue()},
    }));
    Check(k_revoke.Succeeded(), "worldloom_revoke_change_review succeeds under reviewer role");

    // Verify CryptographicAuditLedger integrity across all audited tool invocations.
    const auto verify = ext_wb.AuditLedger().VerifyChainIntegrity(ext_wb.AuditEntries());
    Check(verify.valid && ext_wb.AuditEntries().size() >= 6u,
          "CryptographicAuditLedger maintains intact SHA-256 chain across MCP mutations");
}

} // namespace

int main() {
    TestAll78ToolsAndRbacMatrix();
    std::cout << "test_mcp_full_78_tools_conformance: " << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
