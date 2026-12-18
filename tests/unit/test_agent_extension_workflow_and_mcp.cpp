#include <worldloom/package/agent_extension_service.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>
#include <worldloom/core/sha256.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;
using namespace worldloom::external;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, msg);
    }
}

void Require(bool ok, const char* msg) {
    Check(ok, msg);
    if (!ok) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", msg);
        std::exit(1);
    }
}

std::filesystem::path MakeTempDir(std::string_view tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::filesystem::path p = std::filesystem::temp_directory_path() /
                              ("wl_m5_" + std::string(tag) + "_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    return p;
}

void RemoveTempDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

void GrantAllAuthorPermissions(
    AuthorizationService& auth,
    const CommonPrincipalRef& user,
    const CommonResourceRef& proj
) {
    const CommonScope wildcard{proj, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    for (const char* act : {
             "capability:list", "definition:compile", "definition:register", "definition:read",
             "draft:create", "draft:edit", "draft:read", "draft:validate",
             "world:preview", "world:publish", "world:create", "world:query", "world:action",
             "world:migrate", "world:checkpoint", "world:restore",
             "operation:deliver", "operation:read", "operation:recover",
             "extension:develop", "extension:build", "extension:test",
             "model:register", "model_task:request", "model_task:claim", "model_task:submit"}) {
        auth.GrantPermission(user, act, wildcard);
    }
}

Value MakeArgs(
    const CommonScope& scope,
    const CommonVersionRef& profile_ref,
    std::optional<std::string> bk,
    Value input
) {
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = profile_ref;
    ctx.purpose = "mcp_extension_test";
    ctx.business_key = std::move(bk);
    return Value(Value::Object{
        {"contract_version", Value("1")},
        {"context", ctx.ToValue()},
        {"input", std::move(input)},
    });
}

CommonToolResult ExtractResult(const Value& rpc_response) {
    const Value* res = Member(rpc_response, "result");
    Require(res != nullptr, "JSON-RPC response must contain result");
    const Value* sc = Member(*res, "structuredContent");
    Require(sc != nullptr, "MCP response must contain structuredContent");
    CommonToolResult out;
    Require(CommonToolResult::FromValue(*sc, out), "Parse CommonToolResult");
    return out;
}

CommonScope MakeScope(std::string proj_id, std::string world_id = "w1", std::string inst_id = "inst1") {
    CommonScope s;
    s.project = CommonResourceRef{"worldloom.local", "project", std::move(proj_id)};
    s.world = CommonResourceRef{"worldloom.local", "world", std::move(world_id)};
    s.instance = CommonResourceRef{"worldloom.local", "instance", std::move(inst_id)};
    return s;
}

template <typename CallFn>
CommonInstanceResult BuildAndCreateWorldFromDraft(
    const AuthoringWorkbenchService& wb,
    const CommonScope& scope,
    const CommonSnapshotRef& draft_snap,
    const std::string& bk_prefix,
    std::string_view initial_time,
    CallFn&& call_fn
) {
    const CommonVersionRef prof = wb.ScalarProfileRef();
    const CommonToolResult val_res = ExtractResult(call_fn(
        "worldloom_validate_world_draft",
        MakeArgs(scope, prof, bk_prefix + "-val",
                 Value(Value::Object{
                     {"draft", draft_snap.ToValue()},
                     {"catalog", wb.CatalogSnapshotRef().ToValue()},
                     {"semantics", wb.ScalarSemanticsRef().ToValue()},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    Require(val_res.Succeeded(), "validate draft succeeded");
    CommonValidationReport vrep;
    Require(CommonValidationReport::FromValue(val_res.data->value, vrep), "parse vrep");
    Require(vrep.outcome == "satisfied", "validation outcome must be satisfied");

    const CommonToolResult prev_res = ExtractResult(call_fn(
        "worldloom_preview_world",
        MakeArgs(scope, prof, bk_prefix + "-prev",
                 Value(Value::Object{
                     {"draft", draft_snap.ToValue()},
                     {"validation", vrep.reference.ToValue()},
                     {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("bazaar-preview")}.ToValue()},
                     {"inputs", Value(Value::Array{})},
                     {"queries", Value(Value::Array{})},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    Require(prev_res.Succeeded(), "preview succeeded");
    CommonPreviewResult prep;
    Require(CommonPreviewResult::FromValue(prev_res.data->value, prep), "parse preview");

    const CommonToolResult pub_res = ExtractResult(call_fn(
        "worldloom_publish_world",
        MakeArgs(scope, prof, bk_prefix + "-pub",
                 Value(Value::Object{
                     {"draft", draft_snap.ToValue()},
                     {"validation", vrep.reference.ToValue()},
                     {"preview", prep.reference.ToValue()},
                     {"dependencies", Value(Value::Array{})},
                 }))));
    Require(pub_res.Succeeded(), "publish succeeded");
    CommonWorldReleaseRecord rel;
    Require(CommonWorldReleaseRecord::FromValue(pub_res.data->value, rel), "parse rel");

    const CommonToolResult cw_res = ExtractResult(call_fn(
        "worldloom_create_world",
        MakeArgs(scope, prof, bk_prefix + "-cw",
                 Value(Value::Object{
                     {"release", rel.reference.ToValue()},
                     {"initial", CommonTypedValue{
                         wb.SchemaRefFor("Identifier"),
                         Value(Value::Object{{"initial_time", Value(std::string(initial_time))}})}.ToValue()},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    Require(cw_res.Succeeded(), "create world succeeded");
    CommonInstanceResult inst;
    Require(CommonInstanceResult::FromValue(cw_res.data->value, inst), "parse inst");
    return inst;
}

void TestExCreate01And02AndCrossTaskReuseOverMcp() {
    const auto dir = MakeTempDir("ext_mcp");
    AuthoringWorkbenchService wb("worldloom.local");
    ModelExecutionService exec(wb.Authorization(), wb.Operations(), wb.Budgets(), "worldloom.local");
    AgentExtensionWorkbench ext_wb(wb, exec, AgentExtensionWorkbench::LegacyExamples{});

    const CommonPrincipalRef author{"worldloom.local", "author"};
    const CommonPrincipalRef player{"worldloom.local", "player"};
    const CommonPrincipalRef provider{"worldloom.local", "model-provider"};
    const CommonScope scope1 = MakeScope("proj-bazaar", "w-bazaar", "i-bazaar");
    const CommonScope scope2 = MakeScope("proj-second", "w-second", "i-second");

    wb.Authorization().RegisterPrincipalCredential("tok-author", author);
    wb.Authorization().RegisterPrincipalCredential("tok-player", player);
    wb.Authorization().RegisterPrincipalCredential("tok-provider", provider);
    GrantAllAuthorPermissions(wb.Authorization(), author, scope1.project);
    GrantAllAuthorPermissions(wb.Authorization(), author, scope2.project);
    wb.Authorization().GrantPermission(player, "world:query", scope1);
    wb.Authorization().GrantPermission(player, "world:action", scope1);
    wb.Authorization().GrantPermission(player, "operation:deliver", scope1);
    wb.Authorization().GrantPermission(player, "operation:read", scope1);
    wb.Authorization().GrantPermission(provider, "model_task:claim", scope1);
    wb.Authorization().GrantPermission(provider, "model_task:submit", scope1);
    wb.Authorization().GrantPermission(provider, "operation:deliver", scope1);

    McpBridgeService bridge;
    bridge.BindWorkbench(ext_wb);

    McpStdioTransport stdio_srv(bridge);
    McpStdioClient stdio_cli(stdio_srv, "tok-author");
    auto call_stdio = [&](std::string_view name, const Value& args) {
        return stdio_cli.CallTool(name, args);
    };

    const Value tools = stdio_cli.ListTools();
    const Value* t_arr = Member(*Member(tools, "result"), "tools");
    Check(t_arr != nullptr && std::get<Value::Array>(t_arr->data).size() == 78u,
          "DS3-MCP-03: MCP tools/list exposes all 78 Doc 13 tools (15 workbench + 11 M5 + 52 platform)");

    const auto ordinary_scope = MakeScope("proj-bazaar", "w-ordinary", "i-ordinary");
    const auto empty = ExtractResult(call_stdio("worldloom_create_world_draft",
        MakeArgs(ordinary_scope, wb.ScalarProfileRef(), "bk-ordinary-draft", Value(Value::Object{
            {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
            {"semantics", wb.ScalarSemanticsRef().ToValue()}}))));
    CommonDraftRecord ordinary_draft;
    Require(empty.Succeeded() && empty.data && CommonDraftRecord::FromValue(empty.data->value, ordinary_draft),
            "Create an ordinary world in a workbench that also supports reference scenarios");
    const auto ordinary = BuildAndCreateWorldFromDraft(
        wb, ordinary_scope, ordinary_draft.draft, "bk-ordinary", "0", call_stdio);
    Check(!ext_wb.GetWorldActionState(ordinary.world) &&
          ext_wb.GetExtensionWorldSnapshot(ordinary.world) == wb.GetWorldKernelSnapshot(ordinary.world),
          "Explicit compatibility does not install example rules in ordinary worlds");

    // 1. EX-CREATE-01: Empty draft -> Floating Island Bazaar -> create world -> deliver_crystal at t=0.
    const CommonToolResult d1_res = ExtractResult(call_stdio(
        "worldloom_create_world_draft",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-bazaar-d0",
                 Value(Value::Object{{"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                                     {"semantics", wb.ScalarSemanticsRef().ToValue()}}))));
    Require(d1_res.Succeeded(), "create empty draft");
    CommonDraftRecord d1;
    Require(CommonDraftRecord::FromValue(d1_res.data->value, d1), "parse draft");

    const CommonTypedValue e_bazaar{
        wb.SchemaRefFor("TypedValue"),
        Value(Value::Object{{"key", Value("rule_name")}, {"value", Value("floating_bazaar_delivery")}})};
    const CommonToolResult ed1_res = ExtractResult(call_stdio(
        "worldloom_edit_world_draft",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-bazaar-e1",
                 Value(Value::Object{{"draft", d1.draft.ToValue()},
                                     {"edits", Value(Value::Array{e_bazaar.ToValue()})}}))));
    Require(ed1_res.Succeeded(), "edit bazaar draft");
    CommonDraftEditResult ed1;
    Require(CommonDraftEditResult::FromValue(ed1_res.data->value, ed1), "parse ed1");

    const CommonInstanceResult inst_bazaar = BuildAndCreateWorldFromDraft(
        wb, scope1, ed1.draft.draft, "bk-bazaar", "0", call_stdio);

    // Player role switches cleanly and delivers crystal once (R=10 -> 8, S=0 -> 1, crystal -> depository-1).
    stdio_cli.SetAuthToken("tok-player");
    const CommonToolResult act0 = ExtractResult(call_stdio(
        "worldloom_submit_action",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-deliver-0",
                 Value(Value::Object{
                     {"world", inst_bazaar.boundary.ToValue()},
                     {"action", Value("deliver_crystal")},
                     {"actor_id", Value("bot-1")},
                     {"start_time", Value("0")},
                 }))));
    Check(act0.Succeeded(), "EX-CREATE-01: deliver_crystal succeeds at t=0");
    // Replay with same business_key preserves single debit and unique ownership.
    const CommonToolResult act0_replay = ExtractResult(call_stdio(
        "worldloom_submit_action",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-deliver-0",
                 Value(Value::Object{
                     {"world", inst_bazaar.boundary.ToValue()},
                     {"action", Value("deliver_crystal")},
                     {"actor_id", Value("bot-1")},
                     {"start_time", Value("0")},
                 }))));
    Check(act0_replay.Succeeded() &&
              act0_replay.operation->operation == act0.operation->operation &&
              ext_wb.GetWorldActionState(inst_bazaar.world)->bot_resource == 8 &&
              ext_wb.GetWorldActionState(inst_bazaar.world)->crystal_owner == "depository-1",
          "EX-CREATE-01: Repeated business_key delivery preserves single resource cost R=8 and unique crystal ownership");

    // EX-CREATE-09 & DS3-MCP-02: Player denied extension build & draft edit, and player view omits hidden release info.
    const CommonToolResult player_q = ExtractResult(call_stdio(
        "worldloom_query_world",
        MakeArgs(scope1, wb.ScalarProfileRef(), std::nullopt,
                 Value(Value::Object{
                     {"world", inst_bazaar.boundary.ToValue()},
                     {"query", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("state")}.ToValue()},
                     {"mode", Value("read_only")},
                     {"view", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("player")}.ToValue()},
                 }))));
    CommonWorldQueryResult pq;
    Require(player_q.Succeeded() && CommonWorldQueryResult::FromValue(player_q.data->value, pq), "player query");
    Check(Member(pq.answer.value, "crystal_owner") != nullptr &&
              Member(pq.answer.value, "release") == nullptr,
          "DS3-MCP-02: Player view sees observable crystal state without hidden author release data");

    const CommonToolResult player_build_denied = ExtractResult(call_stdio(
        "worldloom_build_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-p-deny",
                 Value(Value::Object{{"extension_task", CommonResourceRef{"worldloom.local", "extension_task", "ext-1"}.ToValue()}}))));
    Check(!player_build_denied.Succeeded() && player_build_denied.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-CREATE-09: Participant player denied extension build with WL_AUTH_DENIED");
    stdio_cli.SetAuthToken("tok-author");

    // 2. EX-CREATE-02 & EX-EVOLVE-05: Missing Resonance Bridge phase model -> agent develops, fails first, fixes, registers, resumes draft!
    const CommonTypedValue e_res_rule{
        wb.SchemaRefFor("TypedValue"),
        Value(Value::Object{{"key", Value("rule_name")}, {"value", Value("resonance_bridge")}})};
    const CommonTypedValue e_res_query{
        wb.SchemaRefFor("TypedValue"),
        Value(Value::Object{{"key", Value("required_query")}, {"value", Value("query.resonance_bridge.phase")}})};
    const CommonToolResult ed2_res = ExtractResult(call_stdio(
        "worldloom_edit_world_draft",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-bazaar-e2",
                 Value(Value::Object{{"draft", ed1.draft.draft.ToValue()},
                                     {"edits", Value(Value::Array{e_res_rule.ToValue(), e_res_query.ToValue()})}}))));
    Require(ed2_res.Succeeded(), "add resonance bridge rule to draft");
    CommonDraftEditResult ed2;
    Require(CommonDraftEditResult::FromValue(ed2_res.data->value, ed2), "parse ed2");

    const CommonToolResult val_missing = ExtractResult(call_stdio(
        "worldloom_validate_world_draft",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-val-miss",
                 Value(Value::Object{
                     {"draft", ed2.draft.draft.ToValue()},
                     {"catalog", wb.CatalogSnapshotRef().ToValue()},
                     {"semantics", wb.ScalarSemanticsRef().ToValue()},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    CommonValidationReport missing_rep;
    Require(val_missing.Succeeded() && CommonValidationReport::FromValue(val_missing.data->value, missing_rep),
            "validate draft reports missing query");
    Check(missing_rep.outcome == "incomplete" &&
              !missing_rep.diagnostics.empty() &&
              missing_rep.diagnostics.front().code == ServiceErrorCode::WL_CAPABILITY_MISSING &&
              !missing_rep.diagnostics.front().recovery.empty() &&
              missing_rep.diagnostics.front().recovery.front().action == "worldloom_create_extension",
          "EX-CREATE-02 / DS3-MCP-05: Missing model query surfaces WL_CAPABILITY_MISSING & create_extension action");

    // Agent creates extension task in isolated workspace.
    const CommonToolResult cext = ExtractResult(call_stdio(
        "worldloom_create_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-create",
                 Value(Value::Object{
                     {"extension_level", Value("L3_MODEL")},
                     {"capability_id", Value("query.resonance_bridge.phase")},
                     {"target_draft", ed2.draft.draft.ToValue()},
                     {"query_formula", Value("t_mod_4")},
                 }))));
    Require(cext.Succeeded(), "create extension task");
    ExtensionTaskRecord ext_rec;
    Require(ExtensionTaskRecord::FromValue(cext.data->value, ext_rec), "parse ext task");

    // Failure case A: COMPILE_ERROR leaves active worlds untouched and blocks registration.
    Require(ExtractResult(call_stdio(
        "worldloom_update_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-up-badbuild",
                 Value(Value::Object{
                     {"extension_task", ext_rec.task_ref.ToValue()},
                     {"source_code", Value("int phase(int t){ COMPILE_ERROR }")},
                 })))).Succeeded(),
        "update bad build source");
    const CommonToolResult bad_build = ExtractResult(call_stdio(
        "worldloom_build_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-build-fail",
                 Value(Value::Object{{"extension_task", ext_rec.task_ref.ToValue()}}))));
    Check(!bad_build.Succeeded() && bad_build.error->code == ServiceErrorCode::WL_RULE_REJECTED &&
              ext_wb.GetExtensionTask(ext_rec.task_ref)->stage == "build_failed",
          "EX-CREATE-02 / EX-EVOLVE-05: Failed build recorded on task without altering active worlds");

    // Failure case B: builds cleanly but TEST_FAIL fails contract test & blocks model registration.
    Require(ExtractResult(call_stdio(
        "worldloom_update_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-up-badtest",
                 Value(Value::Object{
                     {"extension_task", ext_rec.task_ref.ToValue()},
                     {"source_code", Value("int phase(int t){ return TEST_FAIL; }")},
                 })))).Succeeded(),
        "update failing test source");
    const CommonToolResult ok_build_bad_test = ExtractResult(call_stdio(
        "worldloom_build_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-build-2",
                 Value(Value::Object{{"extension_task", ext_rec.task_ref.ToValue()}}))));
    Require(ok_build_bad_test.Succeeded(), "build bad-test source");
    ExtensionTaskRecord bt_rec;
    Require(ExtensionTaskRecord::FromValue(ok_build_bad_test.data->value, bt_rec), "parse bt_rec");

    const CommonToolResult bad_test = ExtractResult(call_stdio(
        "worldloom_test_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-test-fail",
                 Value(Value::Object{{"extension_task", ext_rec.task_ref.ToValue()}}))));
    Check(!bad_test.Succeeded() && bad_test.error->code == ServiceErrorCode::WL_RULE_REJECTED,
          "EX-EVOLVE-05: Failing contract test rejects cleanly");

    const CommonToolResult reg_untested = ExtractResult(call_stdio(
        "worldloom_register_model",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-reg-fail",
                 Value(Value::Object{
                     {"extension_task", ext_rec.task_ref.ToValue()},
                     {"artifact", bt_rec.built_artifact_ref->ToValue()},
                     {"capability_id", Value("query.resonance_bridge.phase")},
                 }))));
    Check(!reg_untested.Succeeded() && reg_untested.error->code == ServiceErrorCode::WL_RULE_REJECTED,
          "EX-CREATE-02 / EX-EVOLVE-05: Registering untested/failed build rejected with WL_RULE_REJECTED");

    // Valid fix -> build -> test (t=0..7) -> test artifact mismatch rejection -> exact registration!
    Require(ExtractResult(call_stdio(
        "worldloom_update_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-up-good",
                 Value(Value::Object{
                     {"extension_task", ext_rec.task_ref.ToValue()},
                     {"source_code", Value("int phase(int t) { return t % 4; }")},
                     {"dependencies", Value(Value::Array{
                         CommonDependency{"runtime", wb.ScalarProfileRef()}.ToValue()})},
                 })))).Succeeded(),
        "update valid phase source");
    const CommonToolResult good_build = ExtractResult(call_stdio(
        "worldloom_build_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-build-good",
                 Value(Value::Object{{"extension_task", ext_rec.task_ref.ToValue()}}))));
    Require(good_build.Succeeded(), "build valid source");
    ExtensionTaskRecord built_rec;
    Require(ExtensionTaskRecord::FromValue(good_build.data->value, built_rec), "parse built_rec");

    const CommonToolResult good_test = ExtractResult(call_stdio(
        "worldloom_test_extension",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-ext-test-good",
                 Value(Value::Object{{"extension_task", ext_rec.task_ref.ToValue()}}))));
    Require(good_test.Succeeded(), "contract test t=0..7 passes");

    CommonVersionRef spoofed_art = *built_rec.built_artifact_ref;
    spoofed_art.content_id = Sha256::HashPrefixedHex("tampered-artifact");
    const CommonToolResult reg_mismatch = ExtractResult(call_stdio(
        "worldloom_register_model",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-reg-mismatch",
                 Value(Value::Object{
                     {"extension_task", ext_rec.task_ref.ToValue()},
                     {"artifact", spoofed_art.ToValue()},
                     {"capability_id", Value("query.resonance_bridge.phase")},
                 }))));
    Check(!reg_mismatch.Succeeded() && reg_mismatch.error->code == ServiceErrorCode::WL_CONTENT_CONFLICT,
          "EX-CREATE-02 / EX-EVOLVE-05: Mismatched artifact content_id rejected with WL_CONTENT_CONFLICT");

    const CommonToolResult reg_ok = ExtractResult(call_stdio(
        "worldloom_register_model",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-reg-ok",
                 Value(Value::Object{
                     {"extension_task", ext_rec.task_ref.ToValue()},
                     {"artifact", built_rec.built_artifact_ref->ToValue()},
                     {"capability_id", Value("query.resonance_bridge.phase")},
                 }))));
    Require(reg_ok.Succeeded(), "register verified model artifact");
    RegisteredModelArtifact reg_model;
    Require(RegisteredModelArtifact::FromValue(reg_ok.data->value, reg_model), "parse registered model");
    Check(reg_model.test_passed && reg_model.test_inputs.size() == 8u &&
              Member(reg_model.test_inputs.front(), "expected_phase") &&
              Member(reg_model.test_inputs.front(), "allow_delivery_start") &&
              reg_model.artifact_content_id == built_rec.built_artifact_content_id,
          "EX-CREATE-02: Registered model retains exact artifact content_id and 8 verified phase test cases");

    // Original draft resumes and passes validation -> preview -> publish -> 3 independent instances at t=0, t=1, t=2!
    const CommonScope s_t0 = MakeScope("proj-bazaar", "w-t0", "i-t0");
    const CommonScope s_t1 = MakeScope("proj-bazaar", "w-t1", "i-t1");
    const CommonScope s_t2 = MakeScope("proj-bazaar", "w-t2", "i-t2");
    const CommonInstanceResult w_t0 = BuildAndCreateWorldFromDraft(wb, s_t0, ed2.draft.draft, "bk-w0", "0", call_stdio);
    const CommonInstanceResult w_t1 = BuildAndCreateWorldFromDraft(wb, s_t1, ed2.draft.draft, "bk-w1", "1", call_stdio);
    const CommonInstanceResult w_t2 = BuildAndCreateWorldFromDraft(wb, s_t2, ed2.draft.draft, "bk-w2", "2", call_stdio);

    const CommonToolResult d_t0 = ExtractResult(call_stdio(
        "worldloom_submit_action",
        MakeArgs(s_t0, wb.ScalarProfileRef(), "bk-phase-t0",
                 Value(Value::Object{{"world", w_t0.boundary.ToValue()}, {"action", Value("deliver_crystal")}, {"start_time", Value("0")}}))));
    const CommonToolResult d_t1 = ExtractResult(call_stdio(
        "worldloom_submit_action",
        MakeArgs(s_t1, wb.ScalarProfileRef(), "bk-phase-t1",
                 Value(Value::Object{{"world", w_t1.boundary.ToValue()}, {"action", Value("deliver_crystal")}, {"start_time", Value("1")}}))));
    const CommonToolResult d_t2 = ExtractResult(call_stdio(
        "worldloom_submit_action",
        MakeArgs(s_t2, wb.ScalarProfileRef(), "bk-phase-t2",
                 Value(Value::Object{{"world", w_t2.boundary.ToValue()}, {"action", Value("deliver_crystal")}, {"start_time", Value("2")}}))));
    Check(d_t0.Succeeded() && ext_wb.GetWorldActionState(w_t0.world)->bot_resource == 8 &&
              ext_wb.GetWorldActionState(w_t0.world)->world_time == 1,
          "EX-CREATE-02: t=0 start allowed (phase=0), completes t=1 with R=8");
    Check(d_t1.Succeeded() && ext_wb.GetWorldActionState(w_t1.world)->bot_resource == 8 &&
              ext_wb.GetWorldActionState(w_t1.world)->world_time == 2,
          "EX-CREATE-02: t=1 start allowed (phase=1), completes t=2 with R=8");
    Check(!d_t2.Succeeded() && d_t2.error->code == ServiceErrorCode::WL_RULE_REJECTED &&
              ext_wb.GetWorldActionState(w_t2.world)->bot_resource == 10 &&
              ext_wb.GetWorldActionState(w_t2.world)->crystal_owner == "bot-1",
          "EX-CREATE-02: t=2 start rejected (phase=2) preserving R=10 and crystal on bot-1");

    // 3. Cross-task reuse & Streamable HTTP client parity (DS3-DEC-16, DS3-MCP-01, EX-GOAL-02).
    McpStreamableHttpTransport http_srv(bridge);
    McpStreamableHttpClient http_cli(http_srv, "tok-author", "http://localhost");
    auto call_http = [&](std::string_view name, const Value& args) {
        return http_cli.CallTool(name, args);
    };

    const CommonToolResult caps_http = ExtractResult(call_http(
        "worldloom_list_capabilities",
        MakeArgs(scope2, wb.ScalarProfileRef(), std::nullopt,
                 Value(Value::Object{{"categories", Value(Value::Array{})}, {"limit", Value(Decimal{"2e1"})}}))));
    CommonCapabilityPage page2;
    Require(caps_http.Succeeded() && CommonCapabilityPage::FromValue(caps_http.data->value, page2),
            "list capabilities via Streamable HTTP");
    bool found_phase_cap = false;
    for (const auto& entry : page2.entries) {
        if (entry.reference.resource.id == "query.resonance_bridge.phase" &&
            entry.reference.content_id == reg_model.artifact_content_id) {
            found_phase_cap = true;
        }
    }
    Check(found_phase_cap, "M5.extensions: Independent task discovers registered model artifact via Streamable HTTP");

    const CommonToolResult d2_res = ExtractResult(call_http(
        "worldloom_create_world_draft",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-second-d0",
                 Value(Value::Object{{"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                                     {"semantics", wb.ScalarSemanticsRef().ToValue()}}))));
    CommonDraftRecord d2;
    Require(d2_res.Succeeded() && CommonDraftRecord::FromValue(d2_res.data->value, d2), "create second draft via HTTP");
    const CommonToolResult ed_second_res = ExtractResult(call_http(
        "worldloom_edit_world_draft",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-second-e1",
                 Value(Value::Object{{"draft", d2.draft.ToValue()},
                                     {"edits", Value(Value::Array{e_res_query.ToValue()})}}))));
    CommonDraftEditResult ed_second;
    Require(ed_second_res.Succeeded() && CommonDraftEditResult::FromValue(ed_second_res.data->value, ed_second),
            "edit second draft via HTTP");
    const CommonInstanceResult inst_second = BuildAndCreateWorldFromDraft(
        wb, scope2, ed_second.draft.draft, "bk-second", "0", call_http);
    const CommonToolResult act_second = ExtractResult(call_http(
        "worldloom_submit_action",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-second-act",
                 Value(Value::Object{{"world", inst_second.boundary.ToValue()}, {"action", Value("deliver_crystal")}, {"start_time", Value("0")}}))));
    Check(act_second.Succeeded() && ext_wb.GetWorldActionState(inst_second.world)->bot_resource == 8 &&
              ext_wb.GetWorldActionState(inst_second.world)->s_count == 1,
          "M5.extensions: Second independent task reuses extension model cleanly via Streamable HTTP");

    const CommonToolResult compat_ok = ExtractResult(call_http(
        "worldloom_check_compatibility",
        MakeArgs(scope2, wb.ScalarProfileRef(), std::nullopt,
                 Value(Value::Object{{"capability_id", Value("query.resonance_bridge.phase")},
                                     {"require_process_fault_isolation", Value(false)}}))));
    bool comp_flag = false;
    Check(compat_ok.Succeeded() && common_detail::ReadBool(compat_ok.data->value, "compatible", comp_flag) && comp_flag,
          "worldloom_check_compatibility confirms registered extension capability compatibility");

    // EX-GOAL-02: Missing Raise model preserves parent objective intent -> built/registered -> Raise reaches R=8, S=1.
    const CommonResourceRef goal_obj_ref{"worldloom.local", "task", "goal-raise-s1"};
    const CommonToolResult g_ext = ExtractResult(call_http(
        "worldloom_create_extension",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-ext",
                 Value(Value::Object{
                     {"extension_level", Value("L3_MODEL")},
                     {"capability_id", Value("model.raise.eval")},
                     {"parent_task", goal_obj_ref.ToValue()},
                     {"query_formula", Value("raise_eval")},
                 }))));
    ExtensionTaskRecord g_rec;
    Require(g_ext.Succeeded() && ExtensionTaskRecord::FromValue(g_ext.data->value, g_rec), "goal ext");
    Require(ExtractResult(call_http(
        "worldloom_update_extension",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-upd",
                 Value(Value::Object{{"extension_task", g_rec.task_ref.ToValue()},
                                     {"source_code", Value("int raise_cost() { return 2; }")}})))).Succeeded(),
        "goal upd");
    const CommonToolResult g_bld = ExtractResult(call_http(
        "worldloom_build_extension",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-bld",
                 Value(Value::Object{{"extension_task", g_rec.task_ref.ToValue()}}))));
    Require(g_bld.Succeeded() && ExtensionTaskRecord::FromValue(g_bld.data->value, g_rec), "goal bld");
    Require(ExtractResult(call_http(
        "worldloom_test_extension",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-tst",
                 Value(Value::Object{{"extension_task", g_rec.task_ref.ToValue()}})))).Succeeded(),
        "goal tst");
    Require(ExtractResult(call_http(
        "worldloom_register_model",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-reg",
                 Value(Value::Object{
                     {"extension_task", g_rec.task_ref.ToValue()},
                     {"artifact", g_rec.built_artifact_ref->ToValue()},
                     {"capability_id", Value("model.raise.eval")},
                 })))).Succeeded(),
        "goal reg");
    const auto goal_model = ext_wb.GetRegisteredModelForCapability("model.raise.eval");
    Check(goal_model && goal_model->test_inputs.size() == 8u &&
          Member(goal_model->test_inputs.front(), "result") &&
          !Member(goal_model->test_inputs.front(), "expected_phase") &&
          !Member(goal_model->test_inputs.front(), "allow_delivery_start"),
          "An unrelated model receives scalar samples without delivery assumptions");

    const CommonToolResult dg_res = ExtractResult(call_http(
        "worldloom_create_world_draft",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-d0",
                 Value(Value::Object{{"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                                     {"semantics", wb.ScalarSemanticsRef().ToValue()}}))));
    CommonDraftRecord dg;
    Require(dg_res.Succeeded() && CommonDraftRecord::FromValue(dg_res.data->value, dg), "goal draft");
    const CommonTypedValue e_raise_cap{
        wb.SchemaRefFor("TypedValue"),
        Value(Value::Object{{"key", Value("required_query")}, {"value", Value("model.raise.eval")}})};
    const CommonToolResult ed_goal = ExtractResult(call_http(
        "worldloom_edit_world_draft",
        MakeArgs(scope2, wb.ScalarProfileRef(), "bk-goal-e1",
                 Value(Value::Object{{"draft", dg.draft.ToValue()},
                                     {"edits", Value(Value::Array{e_raise_cap.ToValue()})}}))));
    CommonDraftEditResult edg;
    Require(ed_goal.Succeeded() && CommonDraftEditResult::FromValue(ed_goal.data->value, edg), "edit goal draft");
    const CommonScope sg_run = MakeScope("proj-second", "w-goal", "i-goal");
    const CommonInstanceResult inst_goal = BuildAndCreateWorldFromDraft(
        wb, sg_run, edg.draft.draft, "bk-goal-cw", "0", call_http);
    const CommonToolResult raise_act = ExtractResult(call_http(
        "worldloom_submit_action",
        MakeArgs(sg_run, wb.ScalarProfileRef(), "bk-goal-raise",
                 Value(Value::Object{{"world", inst_goal.boundary.ToValue()}, {"action", Value("raise")}}))));
    Check(raise_act.Succeeded() &&
              ext_wb.GetWorldActionState(inst_goal.world)->bot_resource == 8 &&
              ext_wb.GetWorldActionState(inst_goal.world)->s_count == 1 &&
              ext_wb.GetExtensionTask(g_rec.task_ref)->parent_task_ref == goal_obj_ref,
          "EX-GOAL-02: Missing Raise model registered with parent_task linkage and achieves R=8, S=1");

    // 4. DS3-MCP-08: Shared model task lease, expiry reassignment, and single deterministic result adoption.
    const CommonToolResult req_mt = ExtractResult(call_http(
        "worldloom_request_model_task",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-mt-req",
                 Value(Value::Object{
                     {"capability_id", Value("query.resonance_bridge.phase")},
                     {"model", reg_model.model_ref.ToValue()},
                     {"world", inst_bazaar.boundary.ToValue()},
                     {"input", Value("tick=4")},
                 }))));
    Require(req_mt.Succeeded(), "request model task");
    CommonResourceRef mt_ref;
    Require(common_detail::ReadStruct(req_mt.data->value, "task_ref", mt_ref), "read mtask ref");

    http_cli.SetAuthToken("tok-provider");
    const CommonToolResult claim1 = ExtractResult(call_http(
        "worldloom_claim_model_task",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-mt-claim1",
                 Value(Value::Object{
                     {"model_task", mt_ref.ToValue()},
                     {"provider_capability", Value("query.resonance_bridge.phase")},
                     {"current_tick", Value("0")},
                     {"lease_duration_ticks", Value("5")},
                 }))));
    std::string lease1;
    Require(claim1.Succeeded() && common_detail::ReadString(claim1.data->value, "active_lease_token", lease1),
            "claim 1 active lease");

    // Before expiry -> claim 2 rejected cleanly.
    const CommonToolResult claim_early = ExtractResult(call_http(
        "worldloom_claim_model_task",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-mt-claim-early",
                 Value(Value::Object{
                     {"model_task", mt_ref.ToValue()},
                     {"provider_capability", Value("query.resonance_bridge.phase")},
                     {"current_tick", Value("3")},
                 }))));
    Check(!claim_early.Succeeded() && claim_early.error->code == ServiceErrorCode::WL_REVISION_CONFLICT,
          "DS3-MCP-08: Unexpired lease blocks concurrent claim");

    // At tick >= 5 -> lease expired, reassigned with lease2; late submit with lease1 rejected!
    const CommonToolResult claim2 = ExtractResult(call_http(
        "worldloom_claim_model_task",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-mt-claim2",
                 Value(Value::Object{
                     {"model_task", mt_ref.ToValue()},
                     {"provider_capability", Value("query.resonance_bridge.phase")},
                     {"current_tick", Value("5")},
                     {"lease_duration_ticks", Value("5")},
                 }))));
    std::string lease2;
    Require(claim2.Succeeded() && common_detail::ReadString(claim2.data->value, "active_lease_token", lease2) &&
                lease2 != lease1,
            "lease expired & reassigned");

    const CommonTypedValue mt_out{wb.SchemaRefFor("Identifier"), Value("phase=0")};
    const CommonToolResult stale_sub = ExtractResult(call_http(
        "worldloom_submit_model_result",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-mt-sub-stale",
                 Value(Value::Object{
                     {"model_task", mt_ref.ToValue()},
                     {"expected_model", reg_model.model_ref.ToValue()},
                     {"lease_token", Value(lease1)},
                     {"result", mt_out.ToValue()},
                 }))));
    Check(!stale_sub.Succeeded() && stale_sub.error->code == ServiceErrorCode::WL_REVISION_CONFLICT,
          "DS3-MCP-08: Stale lease submission rejected");

    const CommonToolResult good_sub = ExtractResult(call_http(
        "worldloom_submit_model_result",
        MakeArgs(scope1, wb.ScalarProfileRef(), "bk-mt-sub-ok",
                 Value(Value::Object{
                     {"model_task", mt_ref.ToValue()},
                     {"expected_model", reg_model.model_ref.ToValue()},
                     {"lease_token", Value(lease2)},
                     {"result", mt_out.ToValue()},
                 }))));
    Check(good_sub.Succeeded(), "DS3-MCP-08: Current valid lease adopts single deterministic model result");

    // 5. Cold save & reload persistence check + query preserved operation & state.
    const auto before_restart = ext_wb.InspectExtensionState();
    Require(ext_wb.SaveToDirectory(dir.string()), "Save extension workbench to disk");
    {
        AuthoringWorkbenchService regular("worldloom.local");
        ModelExecutionService regular_exec(regular.Authorization(), regular.Operations(), regular.Budgets(), "worldloom.local");
        AgentExtensionWorkbench regular_ext(regular, regular_exec);
        Require(regular_ext.LoadFromDirectory(dir.string()), "Open a mixed workspace without an example adapter");
        const auto current = regular.GetWorldKernelSnapshot(inst_bazaar.world);
        Check(current && current == regular_ext.GetExtensionWorldSnapshot(inst_bazaar.world) &&
              !regular_ext.GetWorldActionState(inst_bazaar.world) && !regular_ext.GetWorldActionState(ordinary.world),
              "Persisted example records do not opt a regular client into extra runtimes");
        const auto no_adapter = regular_ext.InvokeToolValue("worldloom_submit_action",
            MakeArgs(scope1, regular.ScalarProfileRef(), "bk-regular-raise", Value(Value::Object{
                {"world", inst_bazaar.boundary.ToValue()}, {"action", Value("raise")}})), author);
        Check(no_adapter.operation && no_adapter.operation->status == OperationStatus::REJECTED &&
              current == regular.GetWorldKernelSnapshot(inst_bazaar.world),
              "The former example action cannot run when the adapter is disabled");
        Require(regular_ext.SaveToDirectory(dir.string()), "Resave a mixed workspace without activating the examples");
    }
    AuthoringWorkbenchService wb_reloaded("worldloom.local");
    ModelExecutionService exec_reloaded(
        wb_reloaded.Authorization(), wb_reloaded.Operations(), wb_reloaded.Budgets(), "worldloom.local");
    AgentExtensionWorkbench ext_reloaded(wb_reloaded, exec_reloaded, AgentExtensionWorkbench::LegacyExamples{});
    Require(ext_reloaded.LoadFromDirectory(dir.string()), "Load extension workbench from disk");
    Check(!ext_reloaded.GetWorldActionState(ordinary.world) &&
          ext_reloaded.GetExtensionWorldSnapshot(ordinary.world) == wb_reloaded.GetWorldKernelSnapshot(ordinary.world),
          "Re-enabling reference scenarios leaves ordinary worlds on the workbench runtime");
    const auto after_restart = ext_reloaded.InspectExtensionState();
    for (const auto field : {"model_tasks", "action_results"}) {
        const auto* before = Member(before_restart, field);
        const auto* after = Member(after_restart, field);
        Check(before && after && !std::get<Value::Array>(before->data).empty() && *before == *after,
              "Cold reload preserves every model task and action result at the saved boundary");
    }

    const auto reloaded_model = ext_reloaded.GetRegisteredModelForCapability("query.resonance_bridge.phase");
    const auto reloaded_world = ext_reloaded.GetWorldActionState(inst_bazaar.world);
    const auto reloaded_act = ext_reloaded.InvokeToolValue(
        "worldloom_get_action_result",
        MakeArgs(scope1, wb_reloaded.ScalarProfileRef(), std::nullopt,
                 Value(Value::Object{
                     {"lookup", CommonOperationLookup{
                         std::nullopt, std::string("bk-deliver-0"), std::string("worldloom_submit_action")}.ToValue()},
                     {"world", inst_bazaar.world.ToValue()},
                 })),
        player);
    Check(reloaded_model.has_value() && reloaded_model->artifact_content_id == reg_model.artifact_content_id &&
              reloaded_world.has_value() && reloaded_world->bot_resource == 8 && reloaded_world->s_count == 1 &&
              reloaded_act.Succeeded() && reloaded_act.operation->operation == act0.operation->operation,
          "DS3-MCP-09/10: Cold reload preserves registered model artifact, world state, and business_key action result");

    RemoveTempDir(dir);
}

} // namespace

int main() {
    TestExCreate01And02AndCrossTaskReuseOverMcp();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=agent_extension_workflow_and_mcp checks=%u\n", g_checks);
    return 0;
}
