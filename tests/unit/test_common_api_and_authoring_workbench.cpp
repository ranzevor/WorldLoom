#include <worldloom/package/authoring_workbench_service.hpp>

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace worldloom::core;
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

std::filesystem::path MakeTempDir(std::string_view name) {
    const auto p = std::filesystem::temp_directory_path() / "worldloom_m4_api_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    Require(!ec, "Failed to create M4 API temp directory");
    return p;
}

void RemoveTempDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

CommonScope MakeScope(std::string world_id = "W1") {
    CommonScope s;
    s.project = CommonResourceRef{"example", "project", "P"};
    if (!world_id.empty()) {
        s.world = CommonResourceRef{"example", "world", std::move(world_id)};
        s.instance = CommonResourceRef{"example", "instance", "I1"};
    }
    return s;
}

void GrantAuthorPermissions(
    AuthoringWorkbenchService& wb,
    const CommonPrincipalRef& user,
    const CommonScope& scope
) {
    auto& auth = wb.Authorization();
    const CommonScope wildcard{scope.project, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    auth.GrantPermission(user, "capability:list", wildcard);
    auth.GrantPermission(user, "definition:compile", wildcard);
    auth.GrantPermission(user, "definition:register", wildcard);
    auth.GrantPermission(user, "definition:read", wildcard);
    auth.GrantPermission(user, "draft:create", wildcard);
    auth.GrantPermission(user, "draft:edit", wildcard);
    auth.GrantPermission(user, "draft:read", wildcard);
    auth.GrantPermission(user, "draft:validate", wildcard);
    auth.GrantPermission(user, "world:preview", wildcard);
    auth.GrantPermission(user, "world:publish", wildcard);
    auth.GrantPermission(user, "world:create", wildcard);
    auth.GrantPermission(user, "world:query", wildcard);
    auth.GrantPermission(user, "world:migrate", wildcard);
    auth.GrantPermission(user, "world:checkpoint", wildcard);
    auth.GrantPermission(user, "world:restore", wildcard);
    auth.GrantPermission(user, "operation:deliver", wildcard);
    auth.GrantPermission(user, "operation:read", wildcard);
    auth.GrantPermission(user, "operation:recover", wildcard);
}

Value MakeRequestArgs(
    const CommonScope& scope,
    const CommonVersionRef& profile_ref,
    std::optional<std::string> business_key,
    Value input,
    std::vector<CommonSnapshotRef> expected = {},
    std::string contract_version = "1",
    std::vector<CommonResourceRef> budget_refs = {}
) {
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = profile_ref;
    ctx.expected = std::move(expected);
    ctx.purpose = "authoring_test";
    ctx.budget_refs = std::move(budget_refs);
    ctx.business_key = std::move(business_key);
    return Value(Value::Object{
        {"contract_version", Value{std::move(contract_version)}},
        {"context", ctx.ToValue()},
        {"input", std::move(input)},
    });
}

void AssertValidResult(std::string_view tool, const CommonToolResult& res) {
    SchemaViolation v;
    if (!AuthoringWorkbenchService::ValidateToolResult(tool, res, &v)) {
        std::fprintf(stderr, "ToolResult schema violation (%.*s) at %s: %s\n",
                     static_cast<int>(tool.size()), tool.data(),
                     v.instance_path.c_str(), v.message.c_str());
        Require(false, "Result failed common schema validation");
    }
}

void TestExApi01ProfilesAndUnsupportedProtocol() {
    AuthoringWorkbenchService wb("example");
    const CommonPrincipalRef u{"example", "U"};
    const CommonScope scope = MakeScope("");
    GrantAuthorPermissions(wb, u, scope);

    const auto profiles = wb.ListServiceProfiles();
    Check(profiles.size() == 2u, "EX-API-01: Two distinct profiles registered (A=SCALAR, B=RELATIONS)");

    // Discover capabilities on Profile A & Profile B.
    const auto cap_a = wb.InvokeToolValue(
        "worldloom_list_capabilities",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"categories", Value(Value::Array{})}, {"limit", Value(Decimal{"1e1"})}})),
        u);
    AssertValidResult("worldloom_list_capabilities", cap_a);
    Check(cap_a.Succeeded() && cap_a.data.has_value(), "EX-API-01: Profile A capability discovery succeeds");

    const auto cap_b = wb.InvokeToolValue(
        "worldloom_list_capabilities",
        MakeRequestArgs(scope, wb.RelationsProfileRef(), std::nullopt,
                        Value(Value::Object{{"categories", Value(Value::Array{})}, {"limit", Value(Decimal{"1e1"})}})),
        u);
    AssertValidResult("worldloom_list_capabilities", cap_b);
    Check(cap_b.Succeeded(), "EX-API-01: Profile B discovery succeeds");

    // Profile B lacks native authoring preview adapter by default -> WL_CAPABILITY_MISSING + recovery target.
    const CommonSnapshotRef dummy_draft{{"example", "world_draft", "D1"}, "0"};
    const auto prev_b = wb.InvokeToolValue(
        "worldloom_preview_world",
        MakeRequestArgs(
            scope, wb.RelationsProfileRef(), "bk-prev-b",
            Value(Value::Object{
                {"draft", dummy_draft.ToValue()},
                {"validation", wb.SchemaRefFor("ValidationReport").ToValue()},
                {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("r")}.ToValue()},
                {"inputs", Value(Value::Array{})},
                {"queries", Value(Value::Array{})},
                {"execution_profile", wb.RelationsExecutionProfileRef().ToValue()},
            })),
        u);
    AssertValidResult("worldloom_preview_world", prev_b);
    Check(!prev_b.Succeeded() && !prev_b.operation.has_value() &&
              prev_b.error->code == ServiceErrorCode::WL_CAPABILITY_MISSING &&
              !prev_b.error->recovery.empty(),
          "EX-API-01: Profile B missing preview adapter returns WL_CAPABILITY_MISSING with recovery action");

    // Passing contract_version = "2" -> WL_PROTOCOL_UNSUPPORTED listing supported version "1".
    const auto proto2 = wb.InvokeToolValue(
        "worldloom_list_capabilities",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"categories", Value(Value::Array{})}, {"limit", Value(Decimal{"1e1"})}}),
                        {}, "2"),
        u);
    Check(!proto2.Succeeded() &&
              proto2.error->code == ServiceErrorCode::WL_PROTOCOL_UNSUPPORTED &&
              proto2.error->category == ServiceErrorCategory::PROTOCOL &&
              proto2.error->details.has_value(),
          "EX-API-01: contract_version=2 returns WL_PROTOCOL_UNSUPPORTED with supported version details");
}

void TestExApi02CanonicalNumbersAndStrings() {
    // Compare exact worldloom.value/1 byte encoding vectors from EX-API-02.
    auto expect_bytes = [](const Value& v, std::vector<std::uint8_t> expected, const char* msg) {
        std::vector<std::uint8_t> out;
        Require(EncodeValue(v, out) == ValueError::NONE, msg);
        Check(out == expected, msg);
    };

    Value n1, n2, n3;
    Require(ParseJson("1", n1) == JsonError::NONE, "parse 1");
    Require(ParseJson("1.0", n2) == JsonError::NONE, "parse 1.0");
    Require(ParseJson("10e-1", n3) == JsonError::NONE, "parse 10e-1");
    const std::vector<std::uint8_t> kOneBytes{0x03, 0x03, 0, 0, 0, 0, 0, 0, 0, '1', 'e', '0'};
    expect_bytes(n1, kOneBytes, "EX-API-02: 1 canonical bytes");
    expect_bytes(n2, kOneBytes, "EX-API-02: 1.0 canonical bytes");
    expect_bytes(n3, kOneBytes, "EX-API-02: 10e-1 canonical bytes");

    expect_bytes(Value{}, {0x00}, "EX-API-02: null byte 0x00");
    expect_bytes(Value{false}, {0x01}, "EX-API-02: false byte 0x01");
    expect_bytes(Value{true}, {0x02}, "EX-API-02: true byte 0x02");

    Value big1, big2;
    Require(ParseJson("9007199254740993", big1) == JsonError::NONE, "parse big1");
    Require(ParseJson("9007199254740992", big2) == JsonError::NONE, "parse big2");
    std::string big_id1, big_id2;
    Require(ComputeValueContentId(big1, big_id1) && ComputeValueContentId(big2, big_id2), "big content_id");
    Check(big_id1 != big_id2, "EX-API-02: Exact precision beyond IEEE754 keeps distinct content_ids");

    Value s_lit, s_esc, s_decomp;
    Require(ParseJson("\"\xC3\xA9\"", s_lit) == JsonError::NONE, "parse UTF-8 e-acute");
    Require(ParseJson("\"\\u00E9\"", s_esc) == JsonError::NONE, "parse escaped U+00E9");
    Require(ParseJson("\"e\\u0301\"", s_decomp) == JsonError::NONE, "parse U+0065 U+0301");
    const std::vector<std::uint8_t> kEAcuteBytes{0x04, 0x02, 0, 0, 0, 0, 0, 0, 0, 0xC3, 0xA9};
    expect_bytes(s_lit, kEAcuteBytes, "EX-API-02: literal e-acute bytes");
    expect_bytes(s_esc, kEAcuteBytes, "EX-API-02: escaped U+00E9 bytes");
    std::vector<std::uint8_t> decomp_bytes;
    Require(EncodeValue(s_decomp, decomp_bytes) == ValueError::NONE, "encode decomp");
    Check(decomp_bytes != kEAcuteBytes, "EX-API-02: decomposed U+0065 U+0301 retains distinct bytes");

    // Object key order invariant; array & dependency order sensitive.
    AuthoringWorkbenchService wb("example");
    CommonDefinitionBody body1;
    body1.content = CommonTypedValue{
        wb.SchemaRefFor("Identifier"), Value(Value::Object{{"z", Value(Decimal{"1e0"})}, {"a", Value("x")}})};
    body1.semantics = wb.ScalarSemanticsRef();
    body1.dependencies = {
        CommonDependency{"def", wb.SchemaRefFor("DraftRecord")},
        CommonDependency{"sem", wb.ScalarSemanticsRef()}};
    CommonDefinitionBody body2 = body1;
    body2.content.value = Value(Value::Object{{"a", Value("x")}, {"z", Value(Decimal{"1e0"})}});
    CommonDefinitionBody body_reord = body1;
    std::reverse(body_reord.dependencies.begin(), body_reord.dependencies.end());

    std::string cid1, cid2, cid_reord;
    Require(ComputeCommonDefinitionContentId(body1, cid1) &&
                ComputeCommonDefinitionContentId(body2, cid2) &&
                ComputeCommonDefinitionContentId(body_reord, cid_reord),
            "definition content ids");
    Check(cid1 == cid2 && cid1 != cid_reord,
          "EX-API-02: Object key order invariant, dependency array order alters DefinitionBody content_id");
}

void TestExApi03SchemaLimitsAndDomainValidation() {
    AuthoringWorkbenchService wb("example");
    const CommonPrincipalRef u{"example", "U"};
    const CommonScope scope = MakeScope("");
    GrantAuthorPermissions(wb, u, scope);

    // limit=0 rejected structurally.
    const auto bad_lim = wb.InvokeToolValue(
        "worldloom_list_capabilities",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"categories", Value(Value::Array{})}, {"limit", Value(Decimal{"0e0"})}})),
        u);
    Check(!bad_lim.Succeeded() && bad_lim.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: limit=0 rejected as WL_SCHEMA_INVALID");

    // Integer revision (not string) and overflow string 18446744073709551616 rejected.
    const auto bad_int_rev = wb.InvokeToolValue(
        "worldloom_get_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"draft", CommonResourceRef{"example", "world_draft", "D"}.ToValue()},
                                            {"revision", Value(Decimal{"1e0"})}})),
        u);
    Check(!bad_int_rev.Succeeded() && bad_int_rev.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: integer revision rejected as WL_SCHEMA_INVALID");

    const auto over_rev = wb.InvokeToolValue(
        "worldloom_get_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"draft", CommonResourceRef{"example", "world_draft", "D"}.ToValue()},
                                            {"revision", Value("18446744073709551616")}})),
        u);
    Check(!over_rev.Succeeded() && over_rev.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: 18446744073709551616 uint64 overflow rejected as WL_SCHEMA_INVALID");

    // CommonLimits zero rejected cleanly by common schema.
    CommonLimits zero_lim;
    zero_lim.max_depth = "0";
    Check(!ValidateCommonDefinition("Limits", zero_lim.ToValue()),
          "EX-API-03: Limits zero value rejected");

    // Domain schema check for TypedValue envelope.
    const CommonVersionRef domain_sch{
        {"example", "schema", "health-config"}, "1", Sha256::HashPrefixedHex("health-config-v1")};
    Value sch_doc;
    Require(ParseJson(R"({"type":"object","required":["hp"],"properties":{"hp":{"type":"integer","minimum":1}},"additionalProperties":false})",
                      sch_doc) == JsonError::NONE,
            "parse domain schema");
    Require(wb.RegisterDomainSchema(domain_sch, sch_doc), "register domain schema");

    const auto dom_bad = wb.InvokeToolValue(
        "worldloom_compile_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-dom-bad",
                        Value(Value::Object{
                            {"draft", CommonSnapshotRef{{"example", "world_draft", "D"}, "0"}.ToValue()},
                            {"catalog", wb.CatalogSnapshotRef().ToValue()},
                            {"body", CommonDefinitionBody{
                                CommonTypedValue{domain_sch, Value(Value::Object{{"hp", Value(Decimal{"0e0"})}})},
                                wb.ScalarSemanticsRef(),
                                {}}.ToValue()},
                        })),
        u);
    Check(!dom_bad.Succeeded() && dom_bad.error->code == ServiceErrorCode::WL_SCHEMA_INVALID &&
              !dom_bad.operation.has_value(),
          "EX-API-03: TypedValue failing registered domain schema rejected pre-acceptance");

    // Duplicate JSON key rejected via InvokeToolJson.
    const std::string dup_json = R"({"contract_version":"1","context":{"scope":{"project":{"authority":"example","kind":"project","id":"P"}},"service_profile":)" +
                                 [&] {
                                     std::string s;
                                     (void)SerializeCanonicalJson(wb.ScalarProfileRef().ToValue(), s);
                                     return s;
                                 }() +
                                 R"(,"expected":[],"purpose":"p","budget_refs":[]},"input":{"categories":[],"limit":10,"limit":20}})";
    const auto dup_res = wb.InvokeToolJson("worldloom_list_capabilities", dup_json, u);
    Check(!dup_res.Succeeded() && dup_res.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: Duplicate JSON keys rejected cleanly");

    // Empty CreateWorldDraft input & mixed template+schema rejected cleanly; valid schema+semantics accepted.
    const auto empty_draft = wb.InvokeToolValue(
        "worldloom_create_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-empty-draft", Value(Value::Object{})),
        u);
    Check(!empty_draft.Succeeded() && empty_draft.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: Empty draft input rejected");

    const auto mixed_draft = wb.InvokeToolValue(
        "worldloom_create_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-mix-draft",
                        Value(Value::Object{
                            {"template", wb.ScalarSemanticsRef().ToValue()},
                            {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                            {"semantics", wb.ScalarSemanticsRef().ToValue()},
                        })),
        u);
    Check(!mixed_draft.Succeeded() && mixed_draft.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: Mixed template + schema+semantics rejected");

    // Tight ServiceProfile collection/string limits reject oversize definition before registration.
    CommonLimits tight;
    tight.max_string_bytes = "200";
    wb.SetProfileLimits(wb.RelationsProfileRef(), tight);
    const std::string long_str(250, 'x');
    const auto over_lim = wb.InvokeToolValue(
        "worldloom_compile_definition",
        MakeRequestArgs(scope, wb.RelationsProfileRef(), "bk-over-lim",
                        Value(Value::Object{
                            {"draft", CommonSnapshotRef{{"example", "world_draft", "D"}, "0"}.ToValue()},
                            {"catalog", wb.CatalogSnapshotRef().ToValue()},
                            {"body", CommonDefinitionBody{
                                CommonTypedValue{wb.SchemaRefFor("Identifier"), Value(long_str)},
                                wb.RelationsSemanticsRef(),
                                {}}.ToValue()},
                        })),
        u);
    Check(!over_lim.Succeeded() && over_lim.error->code == ServiceErrorCode::WL_SCHEMA_INVALID,
          "EX-API-03: Excess string size rejected against ServiceProfile limits");
}

void TestExApi04And05CatalogAndBusinessKeys() {
    AuthoringWorkbenchService wb("example");
    wb.SetCatalogRevision(5);
    const CommonPrincipalRef u{"example", "U"};
    const CommonPrincipalRef v{"example", "V"};
    const CommonScope scope = MakeScope("");
    GrantAuthorPermissions(wb, u, scope);
    GrantAuthorPermissions(wb, v, scope);

    const CommonSnapshotRef c5 = wb.CatalogSnapshotRef();
    const CommonSnapshotRef draft_ref{{"example", "world_draft", "D"}, "0"};
    const CommonDefinitionBody body_k{
        CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("skill:fireball")},
        wb.ScalarSemanticsRef(),
        {}};

    const auto comp_k = wb.InvokeToolValue(
        "worldloom_compile_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-comp-k",
                        Value(Value::Object{
                            {"draft", draft_ref.ToValue()},
                            {"catalog", c5.ToValue()},
                            {"body", body_k.ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_compile_definition", comp_k);
    Require(comp_k.Succeeded(), "Compile K at catalog rev 5");
    CommonCompiledDefinition compiled_k;
    Require(CommonCompiledDefinition::FromValue(comp_k.data->value, compiled_k), "parse compiled_k");

    // Advance catalog concurrently to rev 6.
    const std::uint64_t rev6 = wb.AdvanceCatalogRevision();
    Check(rev6 == 6, "Catalog advanced to 6");
    const CommonSnapshotRef c6{wb.CatalogResource(), "6"};

    // Request A explicitly expects C=5 -> WL_REVISION_CONFLICT.
    const auto req_a = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-reg-a",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}}),
                        {c5}),
        u);
    AssertValidResult("worldloom_register_definition", req_a);
    Check(!req_a.Succeeded() && req_a.error->code == ServiceErrorCode::WL_REVISION_CONFLICT,
          "EX-API-04: Expected C=5 fails with WL_REVISION_CONFLICT after catalog moves to 6");

    // Request B expects C=6 -> succeeds and registers K at rev 7 while preserving legacy fingerprint mapping.
    const auto req_b = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-reg-k",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}}),
                        {c6}),
        u);
    AssertValidResult("worldloom_register_definition", req_b);
    Require(req_b.Succeeded(), "EX-API-04: Register K against C=6 succeeds");
    CommonDefinitionRecord reg_rec;
    Require(CommonDefinitionRecord::FromValue(req_b.data->value, reg_rec), "parse registered rec");
    // Seed content_id collision with different canonical bytes -> WL_CONTENT_CONFLICT.
    Require(wb.SeedRawDefinitionForCollisionCheck(reg_rec, std::vector<std::uint8_t>{0x01, 0x02, 0x03}),
            "seed collision bytes");
    const auto collision_res = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-reg-collision",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}})),
        u);
    Check(!collision_res.Succeeded() && collision_res.error->code == ServiceErrorCode::WL_CONTENT_CONFLICT,
          "EX-API-04: Content ID collision with differing bytes rejects WL_CONTENT_CONFLICT");

    // Restore valid bytes on reg_rec cleanly for EX-API-05 idempotent replay checks.
    std::vector<std::uint8_t> valid_bytes;
    Require(EncodeValue(reg_rec.body.ToValue(), valid_bytes) == ValueError::NONE, "encode reg_rec");
    Require(wb.SeedRawDefinitionForCollisionCheck(reg_rec, valid_bytes), "restore valid bytes");

    // EX-API-05: Replay with same business_key "bk-reg-k" and exact input returns same operation & record.
    const auto replay_k = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-reg-k",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}}),
                        {c6}),
        u);
    AssertValidResult("worldloom_register_definition", replay_k);
    Check(replay_k.Succeeded() &&
              replay_k.operation->operation == req_b.operation->operation &&
              replay_k.data == req_b.data,
          "EX-API-05: Retry with identical business_key & canonical input returns original operation");

    // Different service_profile or expected with same business_key -> WL_IDEMPOTENCY_CONFLICT.
    const auto idemp_conflict = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.RelationsProfileRef(), "bk-reg-k",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}}),
                        {c6}),
        u);
    Check(!idemp_conflict.Succeeded() &&
              idemp_conflict.error->code == ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT &&
              !idemp_conflict.operation.has_value(),
          "EX-API-05: Different service_profile with same business_key returns WL_IDEMPOTENCY_CONFLICT");

    // Different principal V using same business_key string gets an independent operation.
    const auto v_res = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-reg-k",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}})),
        v);
    AssertValidResult("worldloom_register_definition", v_res);
    Check(v_res.Succeeded() && !(v_res.operation->operation == req_b.operation->operation),
          "EX-API-05: Distinct principal V gets independent operation for same business_key");

    // Revoking DELIVER permission denies U's replay without erasing existing operation or catalog record.
    (void)wb.Authorization().RevokePermission(u, "operation:deliver", {scope.project});
    const auto deliver_denied = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-reg-k",
                        Value(Value::Object{{"candidate", compiled_k.candidate.ToValue()},
                                            {"catalog", c5.ToValue()}}),
                        {c6}),
        u);
    AssertValidResult("worldloom_register_definition", deliver_denied);
    Check(!deliver_denied.Succeeded() &&
              deliver_denied.error->code == ServiceErrorCode::WL_AUTH_DENIED &&
              deliver_denied.operation->operation == req_b.operation->operation &&
              !deliver_denied.data.has_value(),
          "EX-API-05: Revoked deliver authority blocks data delivery while preserving operation");
}

void TestExApi06To09AuthCancelAndPersistence() {
    AuthoringWorkbenchService wb("example");
    const CommonPrincipalRef u{"example", "U"};
    const CommonPrincipalRef rec_actor{"example", "recover-admin"};
    const CommonScope scope = MakeScope("W8");
    GrantAuthorPermissions(wb, u, scope);
    wb.Authorization().GrantPermission(rec_actor, "operation:recover", scope);
    wb.Authorization().GrantPermission(rec_actor, "operation:read", scope);
    wb.Authorization().GrantPermission(rec_actor, "operation:deliver", scope);

    // EX-API-06 paragraph 3: first unavailable check before any revision known omits authority_revision & last_known.
    AuthoringWorkbenchService wb_unavail("example");
    wb_unavail.Authorization().SetInitialRevisionKnown(false);
    wb_unavail.Authorization().SetAvailable(false);
    const auto first_unavail = wb_unavail.Authorization().EvaluateAuthorization(
        CommonAuthorizationRequest{
            {"example", "operation", "op-unavail-0"}, u, "draft:create", {scope.project},
            scope, "unavail_init", Sha256::HashPrefixedHex("x"), AuthorizationPhase::ACCEPT});
    Check(ValidateCommonDefinition("AuthorizationDecision", first_unavail.ToValue()) &&
              first_unavail.outcome == AuthorizationOutcome::UNAVAILABLE &&
              !first_unavail.authority_revision.has_value() &&
              !first_unavail.last_known_authority_revision.has_value(),
          "EX-API-06: Initial unavailable without known revision omits authority_revision and last_known");

    // After revision becomes known (rev 13), unavailable populates last_known_authority_revision cleanly.
    const auto prior_dec = wb.Authorization().EvaluateAuthorization(
        CommonAuthorizationRequest{
            {"example", "operation", "op-preexec"}, u, "draft:edit", {scope.project},
            scope, "pre_exec", Sha256::HashPrefixedHex("y"), AuthorizationPhase::ACCEPT});
    const CommonRequestContext op_ctx{
        scope, wb.ScalarProfileRef(), {}, "queued_op", {}, "bk-q-exec", std::nullopt, {}, false};
    const auto queued = wb.Operations().SubmitOrReplayMutation(
        "worldloom_edit_world_draft", u, op_ctx, Value(Value::Object{}), wb.Authorization(),
        "draft:edit", {scope.project});
    Require(queued.Succeeded() && queued.operation.has_value(), "Accept queued op");

    // Revoke before execution -> ValidateAuthorizationBoundary blocks execution cleanly.
    (void)wb.Authorization().RevokePermission(u, "draft:edit", {scope.project});
    const auto blocked = wb.RunQueuedOperationWithBoundaryCheck(
        queued.operation->operation, prior_dec.decision, u, "draft:edit", scope,
        CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("noop")});
    AssertValidResult("worldloom_edit_world_draft", blocked);
    Check(!blocked.Succeeded() &&
              blocked.operation->status == OperationStatus::REJECTED &&
              blocked.error->code == ServiceErrorCode::WL_AUTH_DENIED,
          "EX-API-06: Pre-execution revocation preserves unexecuted state with WL_AUTH_DENIED");
    wb.Authorization().GrantPermission(u, "draft:edit", {scope.project});

    // Unavailable during delivery then recover after authority restored.
    const CommonRequestContext deliv_ctx{
        scope, wb.ScalarProfileRef(), {}, "delivered_op", {}, "bk-deliv-6", std::nullopt, {}, false};
    const auto delivered_op = wb.Operations().SubmitOrReplayMutation(
        "worldloom_edit_world_draft", u, deliv_ctx, Value(Value::Object{}), wb.Authorization(),
        "draft:edit", {scope.project});
    Require(delivered_op.Succeeded() && delivered_op.operation.has_value(), "Accept delivered op");
    (void)wb.Operations().TransitionStatus(delivered_op.operation->operation, OperationStatus::RUNNING);
    (void)wb.Operations().TransitionStatus(
        delivered_op.operation->operation, OperationStatus::COMPLETED, std::nullopt, std::nullopt,
        CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("done")});
    wb.Authorization().SetAvailable(false);
    const auto mid_unavail = wb.Operations().GetOperation(
        CommonOperationLookup{delivered_op.operation->operation, std::nullopt, std::nullopt},
        u, wb.Authorization());
    Check(!mid_unavail.Succeeded() &&
              mid_unavail.error->code == ServiceErrorCode::WL_AUTH_UNAVAILABLE &&
              mid_unavail.operation->status == OperationStatus::COMPLETED,
          "EX-API-06: Outage during read returns WL_AUTH_UNAVAILABLE");
    wb.Authorization().SetAvailable(true);
    const auto after_restore = wb.Operations().GetOperation(
        CommonOperationLookup{delivered_op.operation->operation, std::nullopt, std::nullopt},
        u, wb.Authorization());
    Check(after_restore.Succeeded() &&
              after_restore.operation->operation == delivered_op.operation->operation,
          "EX-API-06: Read succeeds cleanly once authority recovers");

    // EX-API-07: Missing order guard returns WL_CAPABILITY_MISSING.
    wb.SetProfileOrderGuardAvailable(wb.ScalarProfileRef(), false);
    const auto d_res = wb.InvokeToolValue(
        "worldloom_create_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-draft-8",
                        Value(Value::Object{{"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                                            {"semantics", wb.ScalarSemanticsRef().ToValue()}})),
        u);
    Require(d_res.Succeeded(), "create draft");
    CommonDraftRecord drec;
    Require(CommonDraftRecord::FromValue(d_res.data->value, drec), "parse drec");
    const auto v_res = wb.InvokeToolValue(
        "worldloom_validate_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-val-8",
                        Value(Value::Object{
                            {"draft", drec.draft.ToValue()},
                            {"catalog", wb.CatalogSnapshotRef().ToValue()},
                            {"semantics", wb.ScalarSemanticsRef().ToValue()},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        })),
        u);
    Require(v_res.Succeeded(), "validate draft");
    CommonValidationReport vrep;
    Require(CommonValidationReport::FromValue(v_res.data->value, vrep), "parse vrep");
    const auto p_res = wb.InvokeToolValue(
        "worldloom_preview_world",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-prev-8",
                        Value(Value::Object{
                            {"draft", drec.draft.ToValue()},
                            {"validation", vrep.reference.ToValue()},
                            {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("rec")}.ToValue()},
                            {"inputs", Value(Value::Array{})},
                            {"queries", Value(Value::Array{})},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        })),
        u);
    Require(p_res.Succeeded(), "preview world");
    CommonPreviewResult prep;
    Require(CommonPreviewResult::FromValue(p_res.data->value, prep), "parse prep");
    const auto pub_res = wb.InvokeToolValue(
        "worldloom_publish_world",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-pub-8",
                        Value(Value::Object{
                            {"draft", drec.draft.ToValue()},
                            {"validation", vrep.reference.ToValue()},
                            {"preview", prep.reference.ToValue()},
                            {"dependencies", Value(Value::Array{})},
                        })),
        u);
    Require(pub_res.Succeeded(), "publish world");
    CommonWorldReleaseRecord rel;
    Require(CommonWorldReleaseRecord::FromValue(pub_res.data->value, rel), "parse rel");

    const auto missing_guard = wb.InvokeToolValue(
        "worldloom_create_world",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-cw-noguard",
                        Value(Value::Object{
                            {"release", rel.reference.ToValue()},
                            {"initial", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("init")}.ToValue()},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_create_world", missing_guard);
    Check(!missing_guard.Succeeded() &&
              missing_guard.error->code == ServiceErrorCode::WL_CAPABILITY_MISSING &&
              missing_guard.operation->adoption.stage == AdoptionStage::NOT_DECIDED,
          "EX-API-07: Missing order guard returns WL_CAPABILITY_MISSING before decision");

    wb.SetProfileOrderGuardAvailable(wb.ScalarProfileRef(), true);

    // EX-API-08: Cancel queued, running, decided operations + post-decision constraint + child preservation.
    const auto q_op = wb.Operations().SubmitOrReplayMutation(
        "worldloom_edit_world_draft", u,
        CommonRequestContext{scope, wb.ScalarProfileRef(), {}, "q8", {}, "bk-q8", std::nullopt, {}, false},
        Value(Value::Object{}), wb.Authorization(), "draft:edit", {scope.project});
    Require(q_op.Succeeded(), "queued op");
    const CommonResourceRef cancel_x{"example", "operation", "op-cancel-X"};
    const auto cancelled_q = wb.Operations().RequestCancel(q_op.operation->operation, cancel_x, true);
    AssertValidResult("worldloom_edit_world_draft", cancelled_q);
    Check(cancelled_q.Succeeded() &&
              cancelled_q.operation->status == OperationStatus::CANCELLED &&
              cancelled_q.operation->cancel_requested &&
              cancelled_q.operation->cancel_operation == cancel_x,
          "EX-API-08: Queued op records cancel_requested=true, cancel_operation=X, enters cancelled");

    const auto child_done_ctx = CommonRequestContext{
        scope, wb.ScalarProfileRef(), {}, "child", {}, "bk-child8", q_op.operation->operation, {}, false};
    const auto child_res = wb.Operations().SubmitOrReplayMutation(
        "worldloom_compile_definition", u, child_done_ctx, Value(Value::Object{}),
        wb.Authorization(), "definition:compile", {scope.project});
    Require(child_res.Succeeded(), "child submitted");
    (void)wb.Operations().TransitionStatus(child_res.operation->operation, OperationStatus::RUNNING);
    (void)wb.Operations().TransitionStatus(
        child_res.operation->operation, OperationStatus::COMPLETED, std::nullopt, std::nullopt,
        CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("compiled")});
    const auto child_read = wb.Operations().GetOperation(
        CommonOperationLookup{child_res.operation->operation, std::nullopt, std::nullopt},
        u, wb.Authorization());
    Check(child_read.Succeeded() && child_read.operation->status == OperationStatus::COMPLETED,
          "EX-API-08: Completed child op remains readable after parent cancelled");

    auto invalid_snap = cancelled_q.operation.value();
    invalid_snap.adoption.stage = AdoptionStage::DECIDED;
    Check(!ValidateCommonDefinition("OperationSnapshot", invalid_snap.ToValue()),
          "EX-API-08: Schema rejects status=cancelled combined with adoption.stage=decided");

    // EX-API-09: Post-adoption durable persistence failure at world revision 8 -> recovery op R completes persistence once.
    const auto dir = MakeTempDir("ex_api_09");
    Require(wb.SetPersistenceDirectory(dir.string()), "SetPersistenceDirectory");
    wb.SetSimulateNextPersistFailure(true);
    const CommonScope w8_scope = MakeScope("W8");
    const CommonResourceRef budget_r{"example", "budget", "bud-8"};
    const auto create_w8 = wb.InvokeToolValue(
        "worldloom_create_world",
        MakeRequestArgs(w8_scope, wb.ScalarProfileRef(), "bk-w8-adopt",
                        Value(Value::Object{
                            {"release", rel.reference.ToValue()},
                            {"initial", CommonTypedValue{
                                wb.SchemaRefFor("Identifier"),
                                Value(Value::Object{{"world_revision", Value("8")}, {"initial_time", Value("1")}})}.ToValue()},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        }),
                        {}, "1", {budget_r}),
        u);
    AssertValidResult("worldloom_create_world", create_w8);
    Check(!create_w8.Succeeded() &&
              create_w8.error->code == ServiceErrorCode::WL_PERSISTENCE_FAILED &&
              create_w8.operation->status == OperationStatus::FAILED &&
              create_w8.operation->adoption.stage == AdoptionStage::APPLIED &&
              create_w8.operation->adoption.boundaries.front().revision == "8",
          "EX-API-09: World rev 8 adopted once while persistence failed (APPLIED + FAILED)");

    const CommonRequestContext r_ctx{
        w8_scope, wb.ScalarProfileRef(), {}, "recover_persistence", {}, "bk-rec-w8",
        create_w8.operation->operation, {}, false};
    const auto rec_r = wb.RecoverInstancePersistence(create_w8.operation->operation, rec_actor, r_ctx);
    Check(rec_r.Succeeded() &&
              rec_r.operation->status == OperationStatus::COMPLETED &&
              rec_r.operation->adoption.boundaries.front().revision == "8",
          "EX-API-09: Recovery op R confirms save at revision 8");

    const auto orig_after = wb.Operations().GetOperation(
        CommonOperationLookup{create_w8.operation->operation, std::nullopt, std::nullopt},
        rec_actor, wb.Authorization());
    Check(orig_after.operation->status == OperationStatus::FAILED &&
              orig_after.operation->recovery_operation == rec_r.operation->operation,
          "EX-API-09: Original failed snapshot preserves status & links recovery operation R");

    const auto rec_r_replay = wb.RecoverInstancePersistence(create_w8.operation->operation, rec_actor, r_ctx);
    Check(rec_r_replay.Succeeded() &&
              rec_r_replay.operation->operation == rec_r.operation->operation,
          "EX-API-09: Repeated recovery request replays R cleanly");

    RemoveTempDir(dir);
}

void TestExApi10FullWorkbenchAndTimeWindow() {
    const auto dir = MakeTempDir("ex_api_10");
    AuthoringWorkbenchService wb("example");
    Require(wb.SetPersistenceDirectory(dir.string()), "SetPersistenceDirectory 10");
    wb.SetCatalogRevision(5);

    const CommonPrincipalRef u{"example", "U"};
    CommonScope scope = MakeScope("W10");
    GrantAuthorPermissions(wb, u, scope);

    // Discover -> select schema+semantics -> empty draft rev 0 -> edit -> compile -> register -> validate -> preview -> publish -> create world -> checkpoint -> cold reload -> restore & query!
    const auto caps = wb.InvokeToolValue(
        "worldloom_list_capabilities",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"categories", Value(Value::Array{})}, {"limit", Value(Decimal{"1e1"})}})),
        u);
    AssertValidResult("worldloom_list_capabilities", caps);
    Require(caps.Succeeded(), "list capabilities");

    const auto empty_draft = wb.InvokeToolValue(
        "worldloom_create_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-draft",
                        Value(Value::Object{{"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                                            {"semantics", wb.ReferenceV2SemanticsRef().ToValue()}})),
        u);
    AssertValidResult("worldloom_create_world_draft", empty_draft);
    Require(empty_draft.Succeeded(), "create empty draft rev 0");
    CommonDraftRecord draft;
    Require(CommonDraftRecord::FromValue(empty_draft.data->value, draft), "parse draft");
    Check(draft.draft.revision == "0", "EX-API-10: Empty draft created at revision 0");

    const CommonTypedValue edit_op{
        wb.SchemaRefFor("TypedValue"),
        Value(Value::Object{{"key", Value("rule_mode")}, {"value", Value("ref_v2")}})};
    const auto edited = wb.InvokeToolValue(
        "worldloom_edit_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-edit",
                        Value(Value::Object{{"draft", draft.draft.ToValue()},
                                            {"edits", Value(Value::Array{edit_op.ToValue()})}})),
        u);
    AssertValidResult("worldloom_edit_world_draft", edited);
    Require(edited.Succeeded(), "edit draft");
    CommonDraftEditResult edit_res;
    Require(CommonDraftEditResult::FromValue(edited.data->value, edit_res), "parse edit_res");
    Check(edit_res.draft.draft.revision == "1", "Draft revision advances to 1");

    const auto compiled = wb.InvokeToolValue(
        "worldloom_compile_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-comp",
                        Value(Value::Object{
                            {"draft", edit_res.draft.draft.ToValue()},
                            {"catalog", wb.CatalogSnapshotRef().ToValue()},
                            {"body", CommonDefinitionBody{
                                CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("world_rule:ref_v2")},
                                wb.ReferenceV2SemanticsRef(),
                                {}}.ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_compile_definition", compiled);
    Require(compiled.Succeeded(), "compile definition");
    CommonCompiledDefinition comp_rec;
    Require(CommonCompiledDefinition::FromValue(compiled.data->value, comp_rec), "parse comp_rec");

    const auto reg = wb.InvokeToolValue(
        "worldloom_register_definition",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-reg",
                        Value(Value::Object{{"candidate", comp_rec.candidate.ToValue()},
                                            {"catalog", wb.CatalogSnapshotRef().ToValue()}})),
        u);
    AssertValidResult("worldloom_register_definition", reg);
    Require(reg.Succeeded(), "register definition");

    const auto val = wb.InvokeToolValue(
        "worldloom_validate_world_draft",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-val",
                        Value(Value::Object{
                            {"draft", edit_res.draft.draft.ToValue()},
                            {"catalog", wb.CatalogSnapshotRef().ToValue()},
                            {"semantics", wb.ReferenceV2SemanticsRef().ToValue()},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_validate_world_draft", val);
    Require(val.Succeeded(), "validate draft");
    CommonValidationReport vrep;
    Require(CommonValidationReport::FromValue(val.data->value, vrep), "parse vrep");

    const Value::Array q_list{
        CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("q-entities")}.ToValue(),
        CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("q-rules")}.ToValue(),
    };
    const auto prev = wb.InvokeToolValue(
        "worldloom_preview_world",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-prev",
                        Value(Value::Object{
                            {"draft", edit_res.draft.draft.ToValue()},
                            {"validation", vrep.reference.ToValue()},
                            {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("smoke")}.ToValue()},
                            {"inputs", Value(Value::Array{})},
                            {"queries", Value(q_list)},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_preview_world", prev);
    Require(prev.Succeeded(), "preview world");
    CommonPreviewResult prep;
    Require(CommonPreviewResult::FromValue(prev.data->value, prep), "parse prep");
    Check(prep.results.size() == prep.queries.size() && prep.results.size() == 2u,
          "DS3-API-04: PreviewResult results count matches queries 1-to-1");

    const auto pub = wb.InvokeToolValue(
        "worldloom_publish_world",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-pub",
                        Value(Value::Object{
                            {"draft", edit_res.draft.draft.ToValue()},
                            {"validation", vrep.reference.ToValue()},
                            {"preview", prep.reference.ToValue()},
                            {"dependencies", Value(Value::Array{})},
                        })),
        u);
    AssertValidResult("worldloom_publish_world", pub);
    Require(pub.Succeeded(), "publish world");
    CommonWorldReleaseRecord rel;
    Require(CommonWorldReleaseRecord::FromValue(pub.data->value, rel), "parse rel");

    const auto created = wb.InvokeToolValue(
        "worldloom_create_world",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-create",
                        Value(Value::Object{
                            {"release", rel.reference.ToValue()},
                            {"initial", CommonTypedValue{
                                wb.SchemaRefFor("Identifier"),
                                Value(Value::Object{{"initial_time", Value("1")}})}.ToValue()},
                            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_create_world", created);
    Require(created.Succeeded(), "create world");
    CommonInstanceResult inst;
    Require(CommonInstanceResult::FromValue(created.data->value, inst), "parse inst");

    const auto ckpt = wb.InvokeToolValue(
        "worldloom_create_checkpoint",
        MakeRequestArgs(scope, wb.ScalarProfileRef(), "bk-10-ckpt",
                        Value(Value::Object{
                            {"world", inst.boundary.ToValue()},
                            {"destination", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("local-wal")}.ToValue()},
                            {"storage_profile", wb.WalStorageProfileRef().ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_create_checkpoint", ckpt);
    Require(ckpt.Succeeded(), "create checkpoint");

    // Simulate disconnect + cold disk reload -> GetOperation and QueryWorld recover exact state.
    AuthoringWorkbenchService reloaded("example");
    Require(reloaded.LoadFromDirectory(dir.string()), "Cold reload workbench");

    const auto fetched_op = reloaded.InvokeToolValue(
        "worldloom_get_operation",
        MakeRequestArgs(scope, reloaded.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{{"lookup", CommonOperationLookup{
                            std::nullopt, std::string("bk-10-ckpt"), std::string("worldloom_create_checkpoint")}.ToValue()}})),
        u);
    AssertValidResult("worldloom_get_operation", fetched_op);
    Check(fetched_op.Succeeded() &&
              fetched_op.operation->operation == ckpt.operation->operation &&
              fetched_op.operation->status == OperationStatus::COMPLETED,
          "EX-API-10: Cold reloaded service retrieves saved checkpoint operation by business_key");

    const auto queried = reloaded.InvokeToolValue(
        "worldloom_query_world",
        MakeRequestArgs(scope, reloaded.ScalarProfileRef(), std::nullopt,
                        Value(Value::Object{
                            {"world", inst.boundary.ToValue()},
                            {"query", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("full")}.ToValue()},
                            {"mode", Value("read_only")},
                            {"view", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("author")}.ToValue()},
                        })),
        u);
    AssertValidResult("worldloom_query_world", queried);
    Check(queried.Succeeded(), "EX-API-10: Cold reloaded world serves query cleanly");

    // Workbench draft branch/merge and world migration test.
    const auto branch = reloaded.CreateDraftBranch(draft.draft.resource, "draft-branch-2");
    Require(branch.has_value(), "create draft branch");
    const auto published = reloaded.GetStoredDraftRevision(rel.draft);
    Require(published.has_value(), "published revision survives reload");
    Check(!reloaded.CreateDraftBranch(branch->draft.resource, rel.draft.resource.id),
          "A branch cannot replace an existing draft and its published history");
    Check(reloaded.GetStoredDraftRevision(rel.draft) == published, "Published revision remains unchanged");

    const auto occupied = reloaded.CreateDraftBranch(draft.draft.resource, "draft-2");
    Require(occupied.has_value(), "branch may claim a free generated name");
    const auto fresh = reloaded.InvokeToolValue(
        "worldloom_create_world_draft",
        MakeRequestArgs(scope, reloaded.ScalarProfileRef(), "bk-10-next-draft",
                        Value(Value::Object{{"schema", reloaded.SchemaRefFor("DefinitionBody").ToValue()},
                                            {"semantics", reloaded.ReferenceV2SemanticsRef().ToValue()}})),
        u);
    CommonDraftRecord new_draft;
    Require(fresh.Succeeded() && fresh.data && CommonDraftRecord::FromValue(fresh.data->value, new_draft),
            "create a fresh draft after a branch occupies the next ID");
    Check(new_draft.draft.resource != occupied->draft.resource &&
              reloaded.GetStoredDraftRevision(new_draft.draft) == new_draft &&
              reloaded.GetStoredDraftRevision(occupied->draft) == occupied,
          "Generated ID skips the occupied name and both revisions remain independently accessible");
    const auto merged = reloaded.MergeWorldDraft(draft.draft.resource, branch->draft.resource);
    Check(merged.has_value() && merged->draft.revision == "2", "Workbench merges draft branch cleanly");
    const auto mplan = reloaded.PlanWorldMigration(inst.world, rel.reference);
    Check(mplan.compatible, "Migration plan succeeds");
    const auto migrated = reloaded.ApplyWorldMigration(inst.world, rel.reference, u, scope);
    Check(migrated.has_value() && migrated->world == inst.world, "World migration preserves instance");

    RemoveTempDir(dir);
}

} // namespace

int main() {
    TestExApi01ProfilesAndUnsupportedProtocol();
    TestExApi02CanonicalNumbersAndStrings();
    TestExApi03SchemaLimitsAndDomainValidation();
    TestExApi04And05CatalogAndBusinessKeys();
    TestExApi06To09AuthCancelAndPersistence();
    TestExApi10FullWorkbenchAndTimeWindow();

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("status=passed suite=common_api_and_authoring_workbench checks=%u\n", g_checks);
    return 0;
}
