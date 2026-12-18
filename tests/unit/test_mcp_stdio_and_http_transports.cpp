#include <worldloom/external/mcp_bridge_service.hpp>
#include <worldloom/package/authoring_workbench_service.hpp>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace worldloom::core;
using namespace worldloom::external;
using namespace worldloom::package;

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, message);
    }
}

void Require(bool condition, const char* message) {
    Check(condition, message);
    if (!condition) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", message);
        std::exit(1);
    }
}

void GrantAuthorPermissions(AuthoringWorkbenchService& wb, const CommonPrincipalRef& user, const CommonScope& scope) {
    auto& auth = wb.Authorization();
    const CommonScope wild{scope.project, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    for (std::string_view action : {
             "capability:list", "definition:compile", "definition:register", "definition:read",
             "draft:create", "draft:edit", "draft:read", "draft:validate",
             "world:preview", "world:publish", "world:create", "world:query",
             "world:migrate", "world:checkpoint", "world:restore",
             "operation:deliver", "operation:read", "operation:recover"}) {
        auth.GrantPermission(user, std::string(action), wild);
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
    ctx.purpose = "mcp_transport_workflow";
    ctx.business_key = std::move(bk);
    return Value(Value::Object{
        {"contract_version", Value("1")},
        {"context", ctx.ToValue()},
        {"input", std::move(input)},
    });
}

CommonToolResult ExtractStructuredToolResult(const Value& rpc_response) {
    const Value* res = Member(rpc_response, "result");
    Require(res != nullptr, "JSON-RPC response must contain result");
    const Value* sc = Member(*res, "structuredContent");
    Require(sc != nullptr, "MCP tools/call result must contain structuredContent");
    CommonToolResult out;
    Require(CommonToolResult::FromValue(*sc, out), "Parse CommonToolResult from structuredContent");
    return out;
}

template <typename CallFn>
CommonInstanceResult RunAuthoringWorkflowViaTransport(
    const AuthoringWorkbenchService& wb,
    const CommonScope& scope,
    const std::string& bk_prefix,
    CallFn&& call_fn
) {
    const CommonVersionRef prof = wb.ScalarProfileRef();

    const CommonToolResult d_res = ExtractStructuredToolResult(call_fn(
        "worldloom_create_world_draft",
        MakeArgs(scope, prof, bk_prefix + "-draft",
                 Value(Value::Object{
                     {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                     {"semantics", wb.ScalarSemanticsRef().ToValue()},
                 }))));
    Require(d_res.Succeeded(), "create draft via MCP");
    CommonDraftRecord drec;
    Require(CommonDraftRecord::FromValue(d_res.data->value, drec), "parse draft");

    const CommonTypedValue edit_tv{
        wb.SchemaRefFor("TypedValue"),
        Value(Value::Object{{"key", Value("biome")}, {"value", Value("forest")}})};
    const CommonToolResult e_res = ExtractStructuredToolResult(call_fn(
        "worldloom_edit_world_draft",
        MakeArgs(scope, prof, bk_prefix + "-edit",
                 Value(Value::Object{{"draft", drec.draft.ToValue()},
                                     {"edits", Value(Value::Array{edit_tv.ToValue()})}}))));
    Require(e_res.Succeeded(), "edit draft via MCP");
    CommonDraftEditResult ed;
    Require(CommonDraftEditResult::FromValue(e_res.data->value, ed), "parse edit");

    const CommonToolResult c_res = ExtractStructuredToolResult(call_fn(
        "worldloom_compile_definition",
        MakeArgs(scope, prof, bk_prefix + "-comp",
                 Value(Value::Object{
                     {"draft", ed.draft.draft.ToValue()},
                     {"catalog", wb.CatalogSnapshotRef().ToValue()},
                     {"body", CommonDefinitionBody{
                         CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("world:forest-def")},
                         wb.ScalarSemanticsRef(),
                         {}}.ToValue()},
                 }))));
    Require(c_res.Succeeded(), "compile via MCP");
    CommonCompiledDefinition comp;
    Require(CommonCompiledDefinition::FromValue(c_res.data->value, comp), "parse compiled");

    const CommonToolResult r_res = ExtractStructuredToolResult(call_fn(
        "worldloom_register_definition",
        MakeArgs(scope, prof, bk_prefix + "-reg",
                 Value(Value::Object{
                     {"candidate", comp.candidate.ToValue()},
                     {"catalog", wb.CatalogSnapshotRef().ToValue()},
                 }))));
    Require(r_res.Succeeded(), "register via MCP");

    const CommonToolResult v_res = ExtractStructuredToolResult(call_fn(
        "worldloom_validate_world_draft",
        MakeArgs(scope, prof, bk_prefix + "-val",
                 Value(Value::Object{
                     {"draft", ed.draft.draft.ToValue()},
                     {"catalog", wb.CatalogSnapshotRef().ToValue()},
                     {"semantics", wb.ScalarSemanticsRef().ToValue()},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    Require(v_res.Succeeded(), "validate via MCP");
    CommonValidationReport vrep;
    Require(CommonValidationReport::FromValue(v_res.data->value, vrep), "parse vrep");

    const CommonToolResult p_res = ExtractStructuredToolResult(call_fn(
        "worldloom_preview_world",
        MakeArgs(scope, prof, bk_prefix + "-prev",
                 Value(Value::Object{
                     {"draft", ed.draft.draft.ToValue()},
                     {"validation", vrep.reference.ToValue()},
                     {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("mcp-preview")}.ToValue()},
                     {"inputs", Value(Value::Array{})},
                     {"queries", Value(Value::Array{
                         CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("q1")}.ToValue()})},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    Require(p_res.Succeeded(), "preview via MCP");
    CommonPreviewResult prep;
    Require(CommonPreviewResult::FromValue(p_res.data->value, prep), "parse preview");

    const CommonToolResult pub_res = ExtractStructuredToolResult(call_fn(
        "worldloom_publish_world",
        MakeArgs(scope, prof, bk_prefix + "-pub",
                 Value(Value::Object{
                     {"draft", ed.draft.draft.ToValue()},
                     {"validation", vrep.reference.ToValue()},
                     {"preview", prep.reference.ToValue()},
                     {"dependencies", Value(Value::Array{})},
                 }))));
    Require(pub_res.Succeeded(), "publish via MCP");
    CommonWorldReleaseRecord rel;
    Require(CommonWorldReleaseRecord::FromValue(pub_res.data->value, rel), "parse rel");

    const CommonToolResult w_res = ExtractStructuredToolResult(call_fn(
        "worldloom_create_world",
        MakeArgs(scope, prof, bk_prefix + "-world",
                 Value(Value::Object{
                     {"release", rel.reference.ToValue()},
                     {"initial", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("start")}.ToValue()},
                     {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                 }))));
    Require(w_res.Succeeded(), "create world via MCP");
    CommonInstanceResult inst;
    Require(CommonInstanceResult::FromValue(w_res.data->value, inst), "parse inst");
    return inst;
}

void TestMcpStdioAndStreamableHttpEquivalence() {
    AuthoringWorkbenchService wb("worldloom.local");
    const CommonPrincipalRef author{"worldloom.local", "author"};
    const CommonPrincipalRef player{"worldloom.local", "player"};
    CommonScope scope;
    scope.project = CommonResourceRef{"worldloom.local", "project", "proj-mcp"};
    scope.world = CommonResourceRef{"worldloom.local", "world", "w-mcp"};
    scope.instance = CommonResourceRef{"worldloom.local", "instance", "inst-mcp"};

    wb.Authorization().RegisterPrincipalCredential("tok-author", author);
    wb.Authorization().RegisterPrincipalCredential("tok-player", player);
    GrantAuthorPermissions(wb, author, scope);
    wb.Authorization().GrantPermission(player, "world:query", scope);

    McpBridgeService bridge;
    bridge.BindWorkbench(wb);

    // 1. Stdio client: verify server/discover, tools/list, unsupported protocol rejection, legacy 2025 initialize,
    // diagnostics separation to stderr, and full authoring workflow.
    McpStdioTransport stdio_srv(bridge);
    McpStdioClient stdio_cli(stdio_srv, "tok-author");

    const Value disc = stdio_cli.Discover();
    const Value* disc_res = Member(disc, "result");
    Require(disc_res != nullptr && Member(*disc_res, "serviceProfiles") != nullptr,
            "MCP stdio server/discover returns serviceProfiles");
    Check(stdio_cli.LastStdout().find('\n') == stdio_cli.LastStdout().size() - 1u &&
              stdio_cli.LastStderr().find("[mcp-bridge] dispatch method=server/discover") != std::string::npos,
          "DS3-MCP-03: stdio writes single-line JSON-RPC to stdout and diagnostics to stderr");

    // Unsupported version rejected.
    const Value bad_ver = stdio_cli.Discover("2024-01-01");
    Check(Member(bad_ver, "error") != nullptr, "Unsupported MCP version rejected cleanly");

    const Value tools = stdio_cli.ListTools();
    const Value* t_arr = Member(*Member(tools, "result"), "tools");
    Check(t_arr != nullptr && std::get<Value::Array>(t_arr->data).size() == 15u,
          "tools/list exposes all 15 first-batch worldloom_* tools");

    Value stdio_create_request;
    const CommonInstanceResult stdio_inst = RunAuthoringWorkflowViaTransport(
        wb, scope, "bk-stdio",
        [&](std::string_view name, const Value& args) {
            if (name == "worldloom_create_world") stdio_create_request = args;
            return stdio_cli.CallTool(name, args);
        });

    // 2. Role switching on same client / token switch: player can query, cannot edit draft.
    stdio_cli.SetAuthToken("tok-player");
    const CommonToolResult player_q = ExtractStructuredToolResult(stdio_cli.CallTool(
        "worldloom_query_world",
        MakeArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                 Value(Value::Object{
                     {"world", stdio_inst.boundary.ToValue()},
                     {"query", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("view")}.ToValue()},
                     {"mode", Value("read_only")},
                     {"view", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("player")}.ToValue()},
                 }))));
    Check(player_q.Succeeded(), "DS3-MCP-02: Switched player role queries world cleanly");

    const CommonToolResult player_edit_denied = ExtractStructuredToolResult(stdio_cli.CallTool(
        "worldloom_create_world_draft",
        MakeArgs(scope, wb.ScalarProfileRef(), "bk-player-deny",
                 Value(Value::Object{
                     {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                     {"semantics", wb.ScalarSemanticsRef().ToValue()},
                 }))));
    Check(!player_edit_denied.Succeeded() &&
              player_edit_denied.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "DS3-MCP-02: Player lacks author permission and gets WL_AUTH_DENIED");
    stdio_cli.SetAuthToken("tok-author");

    // 3. Streamable HTTP transport: Origin validation, header version check, JSON & SSE responses, and real loopback TCP!
    McpStreamableHttpTransport http_srv(bridge);
    McpStreamableHttpClient http_cli(http_srv, "tok-author", "http://localhost");

    // Bad Origin -> 403 Forbidden.
    McpStreamableHttpClient bad_origin_cli(http_srv, "tok-author", "http://evil.invalid");
    const McpHttpResponse bad_orig_resp = bad_origin_cli.PostJson(
        Value(Value::Object{{"jsonrpc", Value("2.0")}, {"id", Value(Decimal{"1e0"})}, {"method", Value("tools/list")}}));
    Check(bad_orig_resp.status_code == 403, "Streamable HTTP rejects disallowed Origin with 403");

    // Header/body protocol version mismatch -> 400 Bad Request.
    const McpHttpResponse mismatch_resp = http_cli.PostJson(
        Value(Value::Object{
            {"jsonrpc", Value("2.0")},
            {"id", Value(Decimal{"2e0"})},
            {"method", Value("tools/call")},
            {"params", Value(Value::Object{
                {"_meta", Value(Value::Object{{"io.modelcontextprotocol/protocolVersion", Value("2025-03-26")}})},
                {"name", Value("worldloom_list_capabilities")},
                {"arguments", MakeArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                                       Value(Value::Object{{"categories", Value(Value::Array{})},
                                                           {"limit", Value(Decimal{"1e1"})}}))},
            })},
        }),
        false, kMcpBaselineProtocolVersion);
    Check(mismatch_resp.status_code == 400, "Header vs _meta protocol version mismatch rejected with 400");

    // Same full authoring workflow over Streamable HTTP SSE (+ real loopback TCP when bindable in host sandbox).
    McpLoopbackHttpServer tcp_srv(http_srv);
    std::optional<std::uint16_t> tcp_port;
    if (tcp_srv.Start("127.0.0.1", 0)) {
        tcp_port = tcp_srv.Port();
    }

    std::vector<McpSseEvent> last_sse;
    const auto replayed_create = ExtractStructuredToolResult(http_cli.CallTool(
        "worldloom_create_world", stdio_create_request, true, kMcpBaselineProtocolVersion, &last_sse, tcp_port));
    CommonInstanceResult replayed_instance;
    Require(replayed_create.Succeeded() && replayed_create.data &&
            CommonInstanceResult::FromValue(replayed_create.data->value, replayed_instance) && replayed_instance == stdio_inst,
            "HTTP replays the stdio creation and returns the identical instance, release and boundary");
    CommonScope http_scope = scope;
    http_scope.world = CommonResourceRef{"worldloom.local", "world", "w-mcp-http"};
    http_scope.instance = CommonResourceRef{"worldloom.local", "instance", "inst-mcp-http"};
    const CommonInstanceResult http_inst = RunAuthoringWorkflowViaTransport(
        wb, http_scope, "bk-http",
        [&](std::string_view name, const Value& args) {
            return http_cli.CallTool(name, args, true, kMcpBaselineProtocolVersion, &last_sse, tcp_port);
        });
    Check(!last_sse.empty() && last_sse.back().event == "message" && last_sse.size() >= 2u,
          "Streamable HTTP delivers SSE notification + message framing cleanly");

    // Identical objects/semantics parity check against workbench direct call and stdio client.
    Check(http_inst.world == *http_scope.world && stdio_inst.world == *scope.world &&
              http_inst.instance != stdio_inst.instance &&
              http_inst.release.content_id == stdio_inst.release.content_id &&
              http_inst.execution_profile == stdio_inst.execution_profile,
          "M4.mcp: independent stdio and HTTP creations preserve their instances with equivalent release content and profiles");

    // 4. Subscription reconnect & business_key idempotent recovery across transports!
    const Value sub_init = http_cli.ListenSubscription("", "", tcp_port);
    const std::string sub_id = std::get<std::string>(Member(*Member(sub_init, "result"), "subscriptionId")->data);
    const std::string cursor1 = std::get<std::string>(Member(*Member(sub_init, "result"), "nextCursor")->data);

    // Invoke checkpoint over HTTP, then listen via stdio after simulated disconnect using original sub_id & cursor!
    const CommonToolResult ckpt_http = ExtractStructuredToolResult(http_cli.CallTool(
        "worldloom_create_checkpoint",
        MakeArgs(http_scope, wb.ScalarProfileRef(), "bk-mcp-ckpt",
                 Value(Value::Object{
                     {"world", http_inst.boundary.ToValue()},
                     {"destination", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("http-wal")}.ToValue()},
                     {"storage_profile", wb.WalStorageProfileRef().ToValue()},
                 })),
        false, kMcpBaselineProtocolVersion, nullptr, tcp_port));
    Require(ckpt_http.Succeeded(), "Checkpoint via HTTP");

    const Value sub_resume = stdio_cli.ListenSubscription(sub_id, cursor1);
    const Value* notes = Member(*Member(sub_resume, "result"), "notifications");
    Check(notes != nullptr && std::get<Value::Array>(notes->data).size() == 1u,
          "subscriptions/listen resumes across disconnect/transport switch without missing notifications");

    // Replay same business_key via workbench directly -> identical operation snapshot & data!
    const CommonToolResult direct_replay = wb.InvokeToolValue(
        "worldloom_create_checkpoint",
        MakeArgs(http_scope, wb.ScalarProfileRef(), "bk-mcp-ckpt",
                 Value(Value::Object{
                     {"world", http_inst.boundary.ToValue()},
                     {"destination", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("http-wal")}.ToValue()},
                     {"storage_profile", wb.WalStorageProfileRef().ToValue()},
                 })),
        author);
    Check(direct_replay.Succeeded() &&
              direct_replay.operation->operation == ckpt_http.operation->operation &&
              direct_replay.data == ckpt_http.data,
          "Workbench and MCP share identical persistent OperationSnapshot and CheckpointResult via business_key");

    tcp_srv.Stop();
}

} // namespace

int main() {
    TestMcpStdioAndStreamableHttpEquivalence();
    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=mcp_stdio_and_http_transports checks=%u\n", g_checks);
    return 0;
}
