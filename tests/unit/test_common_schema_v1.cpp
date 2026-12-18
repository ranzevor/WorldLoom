#include "worldloom/core/common_schema.hpp"
#include "worldloom/core/json.hpp"
#include "worldloom/core/json_schema.hpp"
#include "worldloom/core/sha256.hpp"

#include <cassert>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace worldloom::core;

void TestSha256Vectors() {
    assert(Sha256::ToHex(Sha256::Hash(std::string_view(""))) ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(Sha256::ToHex(Sha256::Hash(std::string_view("abc"))) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(Sha256::HashPrefixedHex(std::string_view("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
           "sha256:248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    Sha256Digest parsed;
    assert(Sha256::ParsePrefixedHex("sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", parsed));
    assert(parsed == Sha256::Hash(std::string_view("abc")));
    assert(!Sha256::ParsePrefixedHex("sha256:short", parsed));
    assert(!Sha256::ParsePrefixedHex("md5:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", parsed));
}

void TestJsonParserAndCanonicalSerializer() {
    Value v;
    JsonDiagnostic diag;
    const std::string surrogate_pair_json =
        std::string(R"({"b":1.00,"a":[-0,42.50,"世界\)") + "uD83C\\" + "uDF0D\"]}";
    assert(ParseJson(surrogate_pair_json, v, &diag) == JsonError::NONE);
    assert(diag.Ok());

    std::string canonical;
    assert(SerializeCanonicalJson(v, canonical, &diag) == JsonError::NONE);
    assert(canonical == "{\"a\":[0,42.5,\"世界🌍\"],\"b\":1}");

    // Verify additional canonical decimal formatting forms.
    Value v_nums;
    assert(ParseJson(R"([0.00120,12e1,-120.50,1e-7,1e21])", v_nums) == JsonError::NONE);
    assert(SerializeCanonicalJson(v_nums, canonical) == JsonError::NONE);
    assert(canonical == "[0.0012,120,-120.5,1e-7,1e21]");

    // Number canonical equivalence yields identical SHA-256 and WorldLoom content_id.
    Value v_alt;
    assert(ParseJson(R"({"a":[0e5,4.25e1,"世界🌍"],"b":1e0})", v_alt) == JsonError::NONE);
    std::string h1, h2, cid1, cid2;
    assert(CanonicalJsonSha256Hex(v, h1) == JsonError::NONE);
    assert(CanonicalJsonSha256Hex(v_alt, h2) == JsonError::NONE);
    assert(h1 == h2);
    assert(ComputeValueContentId(v, cid1) && ComputeValueContentId(v_alt, cid2) && cid1 == cid2);

    // Reject malformed inputs while preserving existing output.
    const Value sentinel{std::string("keep-me")};
    Value out = sentinel;
    assert(ParseJson(R"({"a":1} trailing)", out, &diag) == JsonError::TRAILING_DATA && out == sentinel);
    assert(ParseJson(R"({"a":1,"a":2})", out, &diag) == JsonError::DUPLICATE_KEY && out == sentinel);
    assert(ParseJson(R"({"a":1,"\u0061":2})", out, &diag) == JsonError::DUPLICATE_KEY && out == sentinel);
    std::string bad_utf8;
    bad_utf8.push_back('"');
    bad_utf8.push_back(static_cast<char>(0xFFu));
    bad_utf8.push_back('"');
    assert(ParseJson(bad_utf8, out, &diag) == JsonError::INVALID_UTF8 && out == sentinel);
    assert(ParseJson(std::string("\"\\") + "uD800\"", out, &diag) == JsonError::LONE_SURROGATE && out == sentinel);
    assert(ParseJson(std::string("\"\\") + "uDC00\"", out, &diag) == JsonError::LONE_SURROGATE && out == sentinel);
    assert(ParseJson(std::string("\"\\") + "uD800\\" + "u0041\"", out, &diag) == JsonError::LONE_SURROGATE && out == sentinel);
    assert(ParseJson("01", out, &diag) == JsonError::INVALID_NUMBER && out == sentinel);
    assert(ParseJson(".5", out, &diag) == JsonError::SYNTAX && out == sentinel);
    assert(ParseJson("1.", out, &diag) == JsonError::INVALID_NUMBER && out == sentinel);
    assert(ParseJson("+1", out, &diag) == JsonError::SYNTAX && out == sentinel);

    JsonLimits tight;
    tight.max_depth = 1;
    assert(ParseJson("[[1]]", out, &diag, tight) == JsonError::MAX_DEPTH);
    tight = {};
    tight.max_container_items = 1;
    assert(ParseJson("[1,2]", out, &diag, tight) == JsonError::MAX_CONTAINER_ITEMS);
    tight = {};
    tight.max_string_bytes = 3;
    assert(ParseJson("\"abcd\"", out, &diag, tight) == JsonError::MAX_STRING_BYTES);
}

void TestJsonSchemaDraft2020_12() {
    JsonSchema schema;
    std::string err;
    const std::string_view schema_json = R"({
        "type": "object",
        "properties": {
            "count": { "type": "integer", "minimum": 0, "maximum": 100 },
            "step": { "type": "number", "multipleOf": 0.1 },
            "tag": { "type": "string", "minLength": 1, "maxLength": 2 },
            "tuple": { "prefixItems": [{"type": "string"}], "items": {"type": "integer"}, "uniqueItems": true }
        },
        "required": ["count"],
        "additionalProperties": false
    })";
    assert(JsonSchema::CreateFromJson(schema_json, schema, &err));

    Value good;
    assert(ParseJson(R"({"count":1e1,"step":0.3,"tag":"🌍","tuple":["x",1,2]})", good) == JsonError::NONE);
    SchemaViolation violation;
    assert(schema.Validate(good, &violation));

    Value bad_int;
    assert(ParseJson(R"({"count":1.5})", bad_int) == JsonError::NONE);
    assert(!schema.Validate(bad_int, &violation) && violation.instance_path == "/count" && violation.keyword == "type");

    Value bad_len;
    assert(ParseJson(R"({"count":1,"tag":"🌍🌍🌍"})", bad_len) == JsonError::NONE);
    assert(!schema.Validate(bad_len, &violation) && violation.instance_path == "/tag" && violation.keyword == "maxLength");

    Value bad_mul;
    assert(ParseJson(R"({"count":1,"step":0.35})", bad_mul) == JsonError::NONE);
    assert(!schema.Validate(bad_mul, &violation) && violation.instance_path == "/step" && violation.keyword == "multipleOf");

    Value bad_extra;
    assert(ParseJson(R"({"count":1,"extra":true})", bad_extra) == JsonError::NONE);
    assert(!schema.Validate(bad_extra, &violation) && violation.keyword == "false");
}

void TestCommonSchemaContracts() {
    assert(CommonSchemaValidator().IsLoaded());

    // Pattern trailing newline must be rejected.
    SchemaViolation violation;
    assert(ValidateCommonDefinition("Revision", Value{std::string("0")}));
    assert(ValidateCommonDefinition("Revision", Value{std::string("42")}));
    assert(!ValidateCommonDefinition("Revision", Value{std::string("0\n")}, &violation));
    assert(!ValidateCommonDefinition("Revision", Value{std::string("\n0")}, &violation));
    assert(!ValidateCommonDefinition("Revision", Value{std::string("01")}, &violation));
    const std::string cid_ok = "sha256:" + std::string(64, 'a');
    assert(ValidateCommonDefinition("ContentId", Value{cid_ok}));
    assert(!ValidateCommonDefinition("ContentId", Value{cid_ok + "\n"}));
    assert(!ValidateCommonDefinition("ContentId", Value{"\n" + cid_ok}));

    CommonResourceRef proj{"example", "project", "P"};
    CommonResourceRef world{"example", "world", "W"};
    CommonResourceRef inst{"example", "instance", "I"};
    CommonResourceRef branch{"example", "branch", "B"};
    CommonResourceRef app{"example", "application", "A"};

    // Scope.dependentRequired verification.
    CommonScope valid_scope{proj, world, inst, branch, std::nullopt};
    assert(ValidateCommonDefinition("Scope", valid_scope.ToValue(), &violation));

    CommonScope invalid_scope;
    invalid_scope.project = proj;
    invalid_scope.branch = branch; // missing world & instance!
    assert(!ValidateCommonDefinition("Scope", invalid_scope.ToValue(), &violation));

    // RequestContext vs MutationContext.
    CommonVersionRef profile{{"example", "service_profile", "default"}, "1.0.0", cid_ok};
    CommonRequestContext req{valid_scope, profile, {{{"example", "catalog", "C"}, "1"}}, "validate", {}, std::nullopt, std::nullopt, {}, false};
    assert(ValidateCommonDefinition("RequestContext", req.ToValue(), &violation));
    assert(!ValidateCommonDefinition("MutationContext", req.ToValue(), &violation));
    req.business_key = "op-key-1";
    assert(ValidateCommonDefinition("MutationContext", req.ToValue(), &violation));

    // ServiceError category <-> code enforcement (allOf if/then).
    auto err_ok = CommonServiceError::Make(
        ServiceErrorCode::WL_AUTH_DENIED, "decide", "Principal lacks publish grant", {proj}
    );
    assert(ValidateCommonDefinition("ServiceError", err_ok.ToValue(), &violation));
    auto err_bad = err_ok;
    err_bad.category = ServiceErrorCategory::CONFLICT; // inconsistent category!
    assert(!ValidateCommonDefinition("ServiceError", err_bad.ToValue(), &violation));

    // OperationSnapshot conditional invariants.
    CommonPrincipalRef user{"example", "U"};
    CommonResourceRef op{"example", "operation", "op1"};
    CommonOperationSnapshot snap{
        op, "1", user, "worldloom_register_definition", cid_ok,
        OperationStatus::RUNNING, false, std::nullopt, std::nullopt, {},
        {AdoptionStage::NOT_DECIDED, std::nullopt, {}, {}}, {}, std::nullopt, {}, std::nullopt
    };
    assert(ValidateCommonDefinition("OperationSnapshot", snap.ToValue(), &violation));

    auto snap_cancelled_no_cancel_op = snap;
    snap_cancelled_no_cancel_op.status = OperationStatus::CANCELLED;
    snap_cancelled_no_cancel_op.cancel_requested = true;
    assert(!ValidateCommonDefinition("OperationSnapshot", snap_cancelled_no_cancel_op.ToValue(), &violation));

    snap_cancelled_no_cancel_op.cancel_operation = CommonResourceRef{"example", "operation", "cancel1"};
    assert(ValidateCommonDefinition("OperationSnapshot", snap_cancelled_no_cancel_op.ToValue(), &violation));

    auto snap_cancelled_not_requested = snap_cancelled_no_cancel_op;
    snap_cancelled_not_requested.cancel_requested = false;
    assert(!ValidateCommonDefinition("OperationSnapshot", snap_cancelled_not_requested.ToValue(), &violation));

    // AuthorizationDecision unavailable forbids authority_revision and requires error.
    CommonVersionRef clock{{"example", "clock", "utc"}, "1", cid_ok};
    CommonSnapshotRef ev{{"example", "evidence", "e1"}, "1"};
    CommonAuthorizationDecision dec_unavail{
        {"example", "decision", "d1"}, user, cid_ok, AuthorizationOutcome::UNAVAILABLE,
        valid_scope, std::nullopt, clock, "2026-01-01T00:00:00Z", std::nullopt,
        ev, std::nullopt, std::nullopt,
        CommonServiceError::Make(ServiceErrorCode::WL_AUTH_UNAVAILABLE, "decide", "Auth store unreachable"),
        "rev-0"
    };
    assert(ValidateCommonDefinition("AuthorizationDecision", dec_unavail.ToValue(), &violation));
    dec_unavail.authority_revision = "rev-1";
    assert(!ValidateCommonDefinition("AuthorizationDecision", dec_unavail.ToValue(), &violation));

    // Roundtrip through Value serialization + FromValue.
    CommonAuthorizationDecision roundtrip;
    assert(CommonAuthorizationDecision::FromValue(
        CommonAuthorizationDecision{
            {"example", "decision", "d2"}, user, cid_ok, AuthorizationOutcome::ALLOWED,
            valid_scope, std::string("rev-2"), clock, "2026-01-01T00:00:00Z", std::nullopt,
            ev, std::nullopt, std::nullopt, std::nullopt, std::nullopt
        }.ToValue(),
        roundtrip
    ));
    assert(ValidateCommonDefinition("AuthorizationDecision", roundtrip.ToValue(), &violation));

    // Validate full ToolResult / CompileDefinitionResult using ValidateCommonDefinitionJson.
    const std::string_view compile_res_json = R"({
        "contract_version": "1",
        "operation": {
            "operation": {"authority":"example","kind":"operation","id":"op1"},
            "revision": "1",
            "principal": {"authority":"example","subject":"U"},
            "tool": "worldloom_compile_definition",
            "input_identity": "sha256:0000000000000000000000000000000000000000000000000000000000000000",
            "status": "completed",
            "cancel_requested": false,
            "artifacts": [],
            "adoption": {"stage":"not_applicable","boundaries":[],"receipts":[]},
            "persistence": [],
            "children": []
        },
        "data": {
            "schema": {"resource":{"authority":"example","kind":"schema","id":"CompiledDefinition"},"version":"1","content_id":"sha256:0000000000000000000000000000000000000000000000000000000000000000"},
            "value": {
                "candidate": {"resource":{"authority":"example","kind":"candidate","id":"cand1"},"revision":"1"},
                "body": {
                    "content": {"schema":{"resource":{"authority":"example","kind":"schema","id":"Class"},"version":"1","content_id":"sha256:0000000000000000000000000000000000000000000000000000000000000000"},"value":{"x":1}},
                    "semantics": {"resource":{"authority":"example","kind":"semantics","id":"S1"},"version":"1","content_id":"sha256:0000000000000000000000000000000000000000000000000000000000000000"},
                    "dependencies": []
                },
                "canonicalization": "worldloom.value/1",
                "content_id": "sha256:1111111111111111111111111111111111111111111111111111111111111111",
                "evidence": []
            }
        }
    })";
    JsonDiagnostic jdiag;
    assert(ValidateCommonDefinitionJson("CompileDefinitionResult", compile_res_json, nullptr, &jdiag, &violation));
    (void)app;

    // Verify every definition in worldloom-common-v1.schema.json resolves cleanly.
    const Value* defs_node = Member(*CommonSchemaValidator().Root(), "$defs");
    assert(defs_node != nullptr);
    const auto* defs_obj = std::get_if<Value::Object>(&defs_node->data);
    assert(defs_obj != nullptr && defs_obj->size() == 71u);
    for (const auto& def_entry : *defs_obj) {
        const std::string ref = "#/$defs/" + def_entry.first;
        assert(schema_detail::ResolveJsonPointer(*CommonSchemaValidator().Root(), ref) == &def_entry.second);
    }

    // Verify EX-API-01..03 category mappings and Limit bounds.
    assert(CategoryForErrorCode(ServiceErrorCode::WL_PROTOCOL_UNSUPPORTED) == ServiceErrorCategory::PROTOCOL);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_SCHEMA_INVALID) == ServiceErrorCategory::SCHEMA);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_AUTH_DENIED) == ServiceErrorCategory::AUTHORIZATION);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_AUTH_UNAVAILABLE) == ServiceErrorCategory::AUTHORIZATION);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_REVISION_CONFLICT) == ServiceErrorCategory::CONFLICT);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_IDEMPOTENCY_CONFLICT) == ServiceErrorCategory::CONFLICT);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_CONTENT_CONFLICT) == ServiceErrorCategory::CONFLICT);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_CAPABILITY_MISSING) == ServiceErrorCategory::MISSING_CAPABILITY);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_RULE_REJECTED) == ServiceErrorCategory::BUSINESS_REJECTION);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_BUDGET_EXHAUSTED) == ServiceErrorCategory::BUDGET);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_EXECUTION_FAILED) == ServiceErrorCategory::EXECUTION);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_PERSISTENCE_FAILED) == ServiceErrorCategory::PERSISTENCE);
    assert(CategoryForErrorCode(ServiceErrorCode::WL_RESULT_UNKNOWN) == ServiceErrorCategory::RESULT_UNKNOWN);

    CommonLimits default_limits;
    assert(ValidateCommonDefinition("Limits", default_limits.ToValue(), &violation));
    default_limits.max_depth = "1";
    assert(ValidateCommonDefinition("Limits", default_limits.ToValue(), &violation));
    default_limits.max_depth = "0";
    assert(!ValidateCommonDefinition("Limits", default_limits.ToValue(), &violation));
    default_limits.max_depth = "-1";
    assert(!ValidateCommonDefinition("Limits", default_limits.ToValue(), &violation));
}

} // namespace

int main() {
    TestSha256Vectors();
    TestJsonParserAndCanonicalSerializer();
    TestJsonSchemaDraft2020_12();
    TestCommonSchemaContracts();
    std::cout << "status=passed suite=common_schema_v1 scenarios=4\n";
    return 0;
}
