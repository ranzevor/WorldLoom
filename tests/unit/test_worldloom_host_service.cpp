#include "../../apps/worldloom-host/host_app.hpp"
#include "../../apps/worldloom-host/authoring_blueprint.hpp"

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>
#include <worldloom/external/world_http_ws_server.hpp>

#include <array>
#include <barrier>
#include <charconv>
#include <chrono>
#include <cstdlib>
#ifdef _WIN32
#include <crtdbg.h>
#endif
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace worldloom::apps;
using namespace worldloom::core;
using namespace worldloom::external;

void Require(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cout << "[FAIL line " << line << "] condition failed: " << expr << std::endl;
        std::cerr << "[FAIL line " << line << "] condition failed: " << expr << std::endl;
        std::exit(1);
    }
}

#define WL_CHECK(expr) Require(static_cast<bool>(expr), #expr, __LINE__)

void RequireHttp(const WorldHttpApiResponse& resp, int expected, const char* label, int line) {
    if (resp.status_code != expected) {
        std::cout << "[FAIL line " << line << "] HTTP " << label << " expected " << expected
                  << " got " << resp.status_code << " body: " << resp.body << std::endl;
        std::cerr << "[FAIL line " << line << "] HTTP " << label << " expected " << expected
                  << " got " << resp.status_code << " body: " << resp.body << std::endl;
        std::exit(1);
    }
}
#define WL_CHECK_HTTP(resp, code) RequireHttp((resp), (code), #resp, __LINE__)

Value ParseJsonOrFail(std::string_view raw, int line) {
    Value doc;
    JsonLimits lim;
    lim.max_bytes = 16u * 1024u * 1024u;
    lim.max_nodes = 524288u;
    lim.max_string_bytes = 8u * 1024u * 1024u;
    const auto err = ParseJson(raw, doc, nullptr, lim);
    if (err != JsonError::NONE) {
        std::cerr << "[FAIL line " << line << "] invalid JSON: " << raw << "\n";
        std::exit(1);
    }
    return doc;
}

std::string SerializeJsonOrFail(const Value& v) {
    std::string out;
    JsonLimits lim;
    lim.max_bytes = 16u * 1024u * 1024u;
    lim.max_nodes = 524288u;
    lim.max_string_bytes = 8u * 1024u * 1024u;
    WL_CHECK(SerializeCanonicalJson(v, out, nullptr, lim) == JsonError::NONE);
    return out;
}

std::string ReadDecimalOrStr(const Value& obj, std::string_view key) {
    const Value* m = Member(obj, key);
    if (m == nullptr) return {};
    if (const auto* s = std::get_if<std::string>(&m->data)) return *s;
    if (const auto* d = std::get_if<Decimal>(&m->data)) return d->text;
    return {};
}

bool ParseSignedI64Text(std::string_view raw, std::int64_t& out) {
    if (raw.empty()) return false;
    const auto e_pos = raw.find_first_of("eE");
    if (e_pos == std::string_view::npos && raw.find('.') == std::string_view::npos) {
        const char* begin = raw.data();
        const char* end = raw.data() + raw.size();
        if (*begin == '+') ++begin;
        if (begin == end) return false;
        std::int64_t val = 0;
        const auto [ptr, ec] = std::from_chars(begin, end, val);
        if (ec != std::errc{} || ptr != end) return false;
        out = val;
        return true;
    }
    const std::string_view mant = (e_pos == std::string_view::npos) ? raw : raw.substr(0, e_pos);
    std::int64_t exp = 0;
    if (e_pos != std::string_view::npos) {
        if (!ParseSignedI64Text(raw.substr(e_pos + 1u), exp)) return false;
    }
    bool neg = false;
    std::size_t idx = 0;
    if (idx < mant.size() && (mant[idx] == '-' || mant[idx] == '+')) {
        neg = (mant[idx] == '-');
        ++idx;
    }
    std::string digits;
    bool seen_dot = false;
    std::int64_t frac_len = 0;
    for (; idx < mant.size(); ++idx) {
        const char ch = mant[idx];
        if (ch == '.') {
            if (seen_dot) return false;
            seen_dot = true;
            continue;
        }
        if (ch < '0' || ch > '9') return false;
        digits.push_back(ch);
        if (seen_dot) ++frac_len;
    }
    if (digits.empty()) return false;
    const std::int64_t shift = exp - frac_len;
    if (shift < 0 || shift > 18) return false;
    std::int64_t m = 0;
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), m);
    if (ec != std::errc{} || ptr != digits.data() + digits.size()) return false;
    for (std::int64_t i = 0; i < shift; ++i) m *= 10;
    out = neg ? -m : m;
    return true;
}

Value MakeDecimal(std::int64_t v) {
    std::string norm;
    WL_CHECK(NormalizeNumber(std::to_string(v), norm) == ValueError::NONE);
    return Value{Decimal{std::move(norm)}};
}

std::int64_t ReadI64OrFail(const Value& obj, std::string_view key, int line) {
    const std::string txt = ReadDecimalOrStr(obj, key);
    std::int64_t v = 0;
    if (txt.empty() || !ParseSignedI64Text(txt, v)) {
        std::cerr << "[FAIL line " << line << "] expected integer at key '" << key << "', got '" << txt << "'\n";
        std::exit(1);
    }
    return v;
}

bool ReadBoolOrFail(const Value& obj, std::string_view key, int line) {
    const Value* m = Member(obj, key);
    if (m == nullptr) {
        std::cerr << "[FAIL line " << line << "] missing bool key '" << key << "'\n";
        std::exit(1);
    }
    if (const auto* b = std::get_if<bool>(&m->data)) return *b;
    std::cerr << "[FAIL line " << line << "] key '" << key << "' is not bool\n";
    std::exit(1);
}

const Value* FindEntityById(const Value& inspect_doc, std::int64_t target_id) {
    const Value* ents = Member(inspect_doc, "entities");
    if (!ents) return nullptr;
    const auto* arr = std::get_if<Value::Array>(&ents->data);
    if (!arr) return nullptr;
    for (const auto& item : *arr) {
        const std::string txt = ReadDecimalOrStr(item, "id");
        std::int64_t parsed = 0;
        if (!txt.empty() && ParseSignedI64Text(txt, parsed) && parsed == target_id) {
            return &item;
        }
    }
    return nullptr;
}

Value MakeDraftToolArgs(
    WorldLoomHostApp& app,
    std::string_view business_key
) {
    auto& wb = app.Workbench();
    const CommonScope scope{
        CommonResourceRef{app.Config().authority, "project", "studio"},
        std::nullopt,
        std::nullopt,
        std::nullopt,
        std::nullopt,
    };
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = wb.ScalarProfileRef();
    ctx.purpose = "studio_host_test";
    ctx.business_key = std::string(business_key);
    return Value(Value::Object{
        {"contract_version", Value{"1"}},
        {"context", ctx.ToValue()},
        {"input", Value(Value::Object{
            {"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
            {"semantics", wb.ScalarSemanticsRef().ToValue()},
        })},
    });
}

std::string g_active_bearer_token{};

WorldHttpApiResponse HostHttp(
    std::uint16_t port,
    std::string_view method,
    std::string_view path,
    std::string_view body = {},
    std::string_view override_token = {}
) {
    std::map<std::string, std::string> hdrs;
    const std::string_view tok = override_token.empty() ? std::string_view(g_active_bearer_token) : override_token;
    if (!tok.empty()) {
        hdrs["Authorization"] = "Bearer " + std::string(tok);
    }
    return WorldHttpWsTestClient::HttpRequest("127.0.0.1", port, method, path, body, hdrs);
}

constexpr std::string_view kTidalProposal = R"json({
        "kind":"blueprint","title":"潮汐港","summary":"按潮位供电","missing":["尚未模拟海浪声"],
        "fields":[{"name":"潮位","unit":"格"},{"name":"电量","unit":"度"}],
        "entities":[{"name":"潮汐站","values":[2,20]},{"name":"港口","values":[0,6]}],
        "links":[{"from":1,"to":2,"label":"供电"}],
        "laws":[
            {"name":"涨潮","trigger":"step","entity":1,"field":1,"op":"cycle","amount":1,"period":4,"source":0,"threshold":0,"otherwise":0},
            {"name":"发电","trigger":"step","entity":1,"field":2,"op":"when","amount":5,"period":0,"source":1,"threshold":2,"otherwise":-1},
            {"name":"退潮","trigger":"step","entity":2,"field":1,"op":"cycle","amount":-1,"period":4,"source":0,"threshold":0,"otherwise":0},
            {"name":"港口充电","trigger":"action","entity":2,"field":2,"op":"add","amount":4,"period":0,"source":0,"threshold":0,"otherwise":0}
        ]})json";

Value CheckTidalBlueprint(WorldLoomHostApp& app, const Value* saved = nullptr) {
    const auto port = app.BoundPort();
    const auto author = app.BootstrapAuthorToken();
    const auto post = [&](std::string_view path, Value::Object body) {
        const auto response = HostHttp(port, "POST", path, SerializeJsonOrFail(Value{std::move(body)}), author);
        WL_CHECK_HTTP(response, 200);
        return ParseJsonOrFail(response.body, __LINE__);
    };
    const auto inspect = [&] {
        const auto response = HostHttp(port, "GET", "/api/v1/worlds/inspect?world=tidal@main&perspective=author", "", author);
        WL_CHECK_HTTP(response, 200);
        return ParseJsonOrFail(response.body, __LINE__);
    };
    const auto check = [](const Value& state, int time, int phase, int energy, int port_phase, int port_energy) {
        WL_CHECK(ReadI64OrFail(state, "world_time", __LINE__) == time);
        const auto* station = FindEntityById(state, 1);
        const auto* harbour = FindEntityById(state, 2);
        WL_CHECK(station && harbour);
        WL_CHECK(ReadI64OrFail(*Member(*station, "fields"), "潮位", __LINE__) == phase);
        WL_CHECK(ReadI64OrFail(*Member(*station, "fields"), "电量", __LINE__) == energy);
        WL_CHECK(ReadI64OrFail(*Member(*harbour, "fields"), "潮位", __LINE__) == port_phase);
        WL_CHECK(ReadI64OrFail(*Member(*harbour, "fields"), "电量", __LINE__) == port_energy);
    };
    const Value key{"tidal@main"};
    const auto advance = [&] {
        post("/api/v1/worlds/step", {{"world_key", key}, {"ticks", MakeDecimal(1)}});
        return inspect();
    };
    if (saved) {
        const auto restored = inspect();
        for (const auto* section : {"release_ref", "revision", "world_time", "field_schema", "rules", "relations", "entities"})
            WL_CHECK(Member(*saved, section) && Member(restored, section) && *Member(*saved, section) == *Member(restored, section));
        const auto next = advance();
        check(next, 3, 1, 29, 1, 10);
        return next;
    }

    const std::string proposal{kTidalProposal};
    const auto reject = [&](std::string_view from, std::string_view to) {
        auto invalid = proposal;
        const auto pos = invalid.find(from);
        WL_CHECK(pos != std::string::npos);
        invalid.replace(pos, from.size(), to);
        std::string reason;
        Value untouched{"original"};
        WL_CHECK(!authoring_blueprint::Compile(ParseJsonOrFail(invalid, __LINE__), untouched, reason));
        WL_CHECK(!reason.empty() && untouched == Value{"original"});
    };
    reject("电量", "潮位");
    reject("港口充电", "发电");
    reject("[2,20]", "[2]");
    reject(R"("to":2)", R"("to":3)");
    reject(R"("source":1)", R"("source":3)");
    reject(R"("period":4)", R"("period":0)");
    reject(R"("amount":5)", R"("amount":"$param")");
    reject(R"("field":2)", R"("field":1)");
    reject(R"("op":"cycle")", R"("op":"unknown")");
    reject(R"("op":"cycle")", R"("op":"add")");
    reject(R"("op":"when")", R"("op":"add")");
    reject(R"("amount":4)", R"("amount":9007199254740992)");
    reject("潮汐站", std::string(49, 'x'));
    reject(R"("missing":)", R"("script":"x","missing":)");
    Value content;
    std::string error;
    const auto input = ParseJsonOrFail(proposal, __LINE__);
    WL_CHECK(authoring_blueprint::Compile(input, content, error));
    WL_CHECK(*Member(content, "missing") == *Member(input, "missing"));
    const auto created = post("/api/v1/authoring/create-draft", {{"title", Value{"潮汐港"}}});
    CommonSnapshotRef draft;
    WL_CHECK(common_detail::ReadStruct(*Member(created, "draft"), "draft", draft));
    const Value id{draft.resource.id};
    post("/api/v1/authoring/edit-draft", {{"draft_id", id}, {"expected_revision", Value{draft.revision}}, {"patches", content}});
    const Value tick{Value::Object{{"rule_id", MakeDecimal(1)}, {"actor", MakeDecimal(1)}}};
    const auto published = post("/api/v1/authoring/pipeline",
        {{"draft_id", id}, {"step", Value{"all"}}, {"trial_inputs", Value{Value::Array{tick, tick}}}});
    check(*Member(published, "trial_result"), 2, 0, 30, 2, 6);
    post("/api/v1/authoring/instantiate-release", {{"world_id", Value{"tidal"}},
         {"release_ref", *Member(*Member(published, "release"), "reference")}});
    const auto initial = inspect();
    check(initial, 0, 2, 20, 0, 6);
    const auto& links = std::get<Value::Array>(Member(initial, "relations")->data);
    WL_CHECK(links.size() == 1 && ReadDecimalOrStr(links.front(), "note") == "供电");
    // Compare against the old phase, including equality and the wrap from 3 to 0.
    check(advance(), 1, 3, 25, 3, 6);
    check(advance(), 2, 0, 30, 2, 6);
    post("/api/v1/worlds/action", {{"world_key", key}, {"rule_id", MakeDecimal(2)}, {"actor", MakeDecimal(1)}});
    const auto live = inspect();
    check(live, 2, 0, 30, 2, 10);
    return live;
}

const Value& RequiredMember(const Value& object, std::string_view key) {
    const auto* value = Member(object, key);
    WL_CHECK(value);
    return *value;
}

const Value::Array& RequiredArray(const Value& object, std::string_view key) {
    const auto& value = RequiredMember(object, key);
    WL_CHECK(std::holds_alternative<Value::Array>(value.data));
    return std::get<Value::Array>(value.data);
}

void CheckBlueprintTrial(WorldLoomHostApp& app, bool cold) {
    const auto port = app.BoundPort();
    const auto author = app.BootstrapAuthorToken();
    const auto post = [&](std::string_view path, std::string_view body, int status = 200) {
        const auto response = HostHttp(port, "POST", path, body, author);
        WL_CHECK_HTTP(response, status);
        return ParseJsonOrFail(response.body, __LINE__);
    };
    const auto inspect = [&] {
        const auto response = HostHttp(port, "GET", "/api/v1/worlds/inspect?world=constant-lab@main&perspective=author", "", author);
        WL_CHECK_HTTP(response, 200);
        return ParseJsonOrFail(response.body, __LINE__);
    };
    const auto check = [](const Value& state, int metric, int time, int amount) {
        const auto* entity = FindEntityById(state, 1);
        WL_CHECK(entity && ReadI64OrFail(*Member(*entity, "fields"), "metric_a", __LINE__) == metric);
        WL_CHECK(ReadI64OrFail(state, "world_time", __LINE__) == time);
        for (const auto& rule : std::get<Value::Array>(Member(state, "rules")->data)) {
            if (ReadI64OrFail(rule, "rule_id", __LINE__) != 5) continue;
            const auto& ops = std::get<Value::Array>(Member(rule, "ops")->data);
            WL_CHECK(ops.size() == 2 && ReadI64OrFail(ops.front(), "amount_expr", __LINE__) == amount);
            WL_CHECK(ReadDecimalOrStr(ops.back(), "amount_expr") == "$param");
            return;
        }
        WL_CHECK(false);
    };
    const auto live_action = [&] {
        post("/api/v1/worlds/action", R"({"world_key":"constant-lab@main","actor":1,"rule_id":5})");
    };
    if (cold) {
        check(inspect(), 17, 2, 7);
        live_action();
        check(inspect(), 24, 4, 7);
        return;
    }

    post("/api/v1/templates/instantiate", R"({"template_id":"blank-world","world_id":"constant-lab"})");
    const auto upsert = [&](int amount) {
        post("/api/v1/worlds/rules/upsert",
             std::string(R"({"world_key":"constant-lab@main","rule":{"rule_id":5,"name":"grow","advance_time_delta":2,)")
             + R"("ops":[{"op":"add","field_id":1,"amount_expr":")" + std::to_string(amount)
             + R"("},{"op":"add","field_id":1,"amount_expr":"$param"}]}})");
    };
    upsert(3);
    const auto trial = [&](const char* op, const Value& prior, Value::Object fields = {}, int status = 200) {
        fields.emplace_back("world_key", Value{"constant-lab@main"});
        fields.emplace_back("op", Value{op});
        if (std::string_view(op) != "open") {
            fields.emplace_back("draft_id", *Member(prior, "draft_id"));
            fields.emplace_back("expected_revision", *Member(prior, "revision"));
        }
        return post("/api/v1/authoring/trial", SerializeJsonOrFail(Value{std::move(fields)}), status);
    };
    const auto amount_edit = [](int index, Value amount) {
        return Value{Value::Object{{"kind", Value{"rule_amount"}}, {"rule_id", MakeDecimal(5)},
                                   {"op_index", MakeDecimal(index)}, {"amount", std::move(amount)}}};
    };
    const Value::Object confirmed{{"confirm", Value{true}}};
    const Value::Object action{{"rule_id", MakeDecimal(5)}, {"actor", MakeDecimal(1)}};
    const auto start = trial("open", {});
    for (const auto& bad : {amount_edit(0, Value{"$param"}), amount_edit(1, MakeDecimal(7)), amount_edit(2, MakeDecimal(7))})
        trial("edit", start, {{"edits", Value{Value::Array{bad}}}}, 400);
    const auto pending = trial("edit", start, {{"edits", Value{Value::Array{amount_edit(0, MakeDecimal(7))}}}});
    check(pending, 0, 0, 7);
    upsert(4);
    WL_CHECK(ReadDecimalOrStr(trial("apply", pending, confirmed, 409), "code") == "edit_conflict");
    check(inspect(), 0, 0, 4);
    const auto cleared = trial("discard", pending);

    const auto field = ParseJsonOrFail(R"({"kind":"field","entity_id":1,"field_id":1,"value":10})", __LINE__);
    const auto edited = trial("edit", cleared, {{"edits", Value{Value::Array{field, amount_edit(0, Value{"7"})}}}});
    check(edited, 10, 0, 7);
    const auto once = trial("act", edited, action);
    check(once, 17, 2, 7);
    const auto twice = trial("act", once, action);
    check(twice, 24, 4, 7);
    const auto reset = trial("reset", twice);
    check(reset, 10, 0, 7);
    const auto undone = trial("undo", reset);
    check(undone, 0, 0, 4);
    const auto redone = trial("redo", undone);
    check(redone, 10, 0, 7);
    const auto simulated = trial("act", redone, action);
    check(simulated, 17, 2, 7);
    WL_CHECK(ReadDecimalOrStr(trial("apply", redone, confirmed, 409), "code") == "revision_conflict");
    WL_CHECK(ReadDecimalOrStr(trial("apply", simulated, {}, 400), "code") == "confirmation_required");
    check(inspect(), 0, 0, 4);

    // Only the explicit field and rule edits cross the boundary, never the simulated action or its clock.
    const auto applied = trial("apply", simulated, confirmed);
    WL_CHECK(ReadDecimalOrStr(applied, "mode") == "source");
    const auto live = inspect();
    check(live, 10, 0, 7);
    WL_CHECK(ReadI64OrFail(live, "revision", __LINE__) == ReadI64OrFail(edited, "runtime_revision", __LINE__));
    for (const auto& event : std::get<Value::Array>(Member(live, "recent_events")->data))
        WL_CHECK(ReadI64OrFail(event, "rule_id", __LINE__) != 5);
    live_action();
    check(inspect(), 17, 2, 7);
}

void CheckBlueprintDecoding(WorldLoomHostApp& app) {
    const auto port = app.BoundPort();
    const auto author = app.BootstrapAuthorToken();
    const auto post = [&](std::string_view path, Value::Object body, int status = 200) {
        const auto response = HostHttp(port, "POST", path, SerializeJsonOrFail(Value{std::move(body)}), author);
        WL_CHECK_HTTP(response, status);
        return ParseJsonOrFail(response.body, __LINE__);
    };
    const auto created = post("/api/v1/authoring/create-draft", {{"title", Value{"Empty studio"}}});
    CommonSnapshotRef draft;
    WL_CHECK(common_detail::ReadStruct(*Member(created, "draft"), "draft", draft));
    const Value id{draft.resource.id};
    const auto edit = [&](const char* patches) {
        post("/api/v1/authoring/edit-draft", {{"draft_id", id}, {"patches", ParseJsonOrFail(patches, __LINE__)}});
    };
    const auto preview = [&](int status) {
        return post("/api/v1/authoring/pipeline",
                    {{"draft_id", id}, {"step", Value{"preview"}}, {"trial_inputs", Value{Value::Array{}}}}, status);
    };
    for (const auto key : {"validation", "preview"}) {
        const auto rejected = post("/api/v1/authoring/pipeline",
            {{"draft_id", id}, {"step", Value{"publish"}}, {key, Value{Value::Object{}}}}, 400);
        WL_CHECK(ReadDecimalOrStr(rejected, "code") == "invalid_" + std::string(key) + "_ref");
    }
    const auto initial = preview(200);
    WL_CHECK(FindEntityById(*Member(initial, "trial_result"), 1));
    edit(R"({"fields":[{"field_id":1,"name":"metric_a","kind":"int"},{"field_id":2,"name":"ratio","kind":"real"}],
        "entities":[{"id":"9007199254740993","fields":{"metric_a":"9007199254740995","ratio":0.123456789012345}}]})");
    const auto precise = preview(200);
    const auto* large = FindEntityById(*Member(precise, "trial_result"), 9007199254740993LL);
    WL_CHECK(large && *Member(*large, "id") == Value("9007199254740993"));
    const auto* values = Member(*large, "fields");
    WL_CHECK(values && *Member(*values, "metric_a") == Value("9007199254740995"));
    WL_CHECK(*Member(*values, "ratio") == ParseJsonOrFail("0.123456789012345", __LINE__));
    for (const auto bad : {
            R"({"entities":[null]})",
            R"({"entities":[{"id":1},{"id":1}]})",
            R"({"entities":[{"fields":{"unknown":5}}]})",
            R"({"entities":[{"fields":{"metric_a":"wrong"}}]})",
            R"({"entities":[{"fields":[{"field_id":1,"kind":"bool","value":1}]}]})",
            R"({"entities":[{"id":1}],"relations":[{"from":1}]})",
            R"({"relations":[{"from_entity":1,"to_entity":2}]})",
            R"({"relations":[],"rules":[{"rule_id":7,"name":"grow","ops":[{"op":"add","field_id":42}]}]})",
            R"({"rules":[],"fields":[{"field_id":4294967297,"name":"oversized"}]})"}) {
        edit(bad);
        WL_CHECK(ReadDecimalOrStr(preview(400), "code") == "invalid_blueprint");
    }

    // The two endpoints consume one pinned definition. An omitted starter section
    // gets defaults, while an explicitly empty section must stay empty.
    edit(R"({"entities":[],"fields":[],"categories":[],"relation_types":[],"relations":[],"rules":[]})");
    const auto empty = preview(200);
    const auto* result = Member(empty, "trial_result");
    WL_CHECK(result && std::get<Value::Array>(Member(*result, "entities")->data).empty());
    const auto& preview_ref = *Member(*Member(empty, "preview"), "reference");
    const auto published = post("/api/v1/authoring/pipeline",
        {{"draft_id", id}, {"step", Value{"publish"}}, {"preview", preview_ref}});
    const auto* release = Member(published, "release");
    WL_CHECK(release && *Member(*release, "preview") == preview_ref);
    post("/api/v1/authoring/instantiate-release",
         {{"world_id", Value{"empty-studio"}}, {"release_ref", *Member(*release, "reference")}});
    const auto inspect = HostHttp(port, "GET", "/api/v1/worlds/inspect?world=empty-studio@main", "", author);
    WL_CHECK_HTTP(inspect, 200);
    const auto world = ParseJsonOrFail(inspect.body, __LINE__);
    for (const auto* key : {"entities", "field_schema", "categories", "relation_types", "relations"})
        WL_CHECK(std::get<Value::Array>(Member(world, key)->data).empty());
    for (const auto& rule : std::get<Value::Array>(Member(world, "rules")->data))
        WL_CHECK(ReadI64OrFail(rule, "rule_id", __LINE__) == 99);

    // A migration only consumes structure. Invalid seed values must never create a fresh instance.
    edit(R"({"fields":[{"field_id":3,"name":"volume","kind":"int"}],"entities":[{"id":1,"fields":{"volume":false}}]})");
    const auto next = post("/api/v1/authoring/pipeline", {{"draft_id", id}, {"step", Value{"all"}}});
    const auto& ref = *Member(*Member(next, "release"), "reference");
    const auto rejected = post("/api/v1/authoring/instantiate-release",
        {{"release_ref", ref}, {"world_id", Value{"bad-seed"}}}, 400);
    WL_CHECK(ReadDecimalOrStr(rejected, "code") == "invalid_blueprint");
    WL_CHECK_HTTP(HostHttp(port, "GET", "/api/v1/worlds/inspect?world=bad-seed@main", "", author), 404);
    post("/api/v1/worlds/migrate", {{"world_key", Value{"empty-studio@main"}}, {"target_release", ref}});
    const auto migrated = HostHttp(port, "GET", "/api/v1/worlds/inspect?world=empty-studio@main", "", author);
    WL_CHECK_HTTP(migrated, 200);
    const auto updated = ParseJsonOrFail(migrated.body, __LINE__);
    WL_CHECK(std::get<Value::Array>(Member(updated, "entities")->data).empty());
    WL_CHECK(std::get<Value::Array>(Member(updated, "field_schema")->data).size() == 1);
}

} // namespace

int main() {
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    const auto stamp = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() / ("worldloom_host_test_" + stamp);
    std::error_code ec;
    std::filesystem::remove_all(data_dir, ec);

    WorldLoomHostConfig cfg;
    cfg.bind_host = "127.0.0.1";
    cfg.port = 0;
    cfg.authority = "worldloom.local";
    cfg.studio_root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "apps" / "worldloom-host" / "studio";

    WorldLoomHostApp app(cfg);
    std::string init_err;
    WL_CHECK(app.Initialize(&init_err));
    const std::string author_tok = app.BootstrapAuthorToken();
    const std::string reviewer_tok = app.BootstrapReviewerToken();
    const std::string agent_tok = app.BootstrapAgentToken();
    const std::string observer_tok = app.BootstrapObserverToken();
    WL_CHECK(!author_tok.empty() && author_tok.starts_with("wlt-aut-"));
    WL_CHECK(!reviewer_tok.empty() && reviewer_tok.starts_with("wlt-rev-"));
    WL_CHECK(!agent_tok.empty() && agent_tok.starts_with("wlt-agt-"));
    WL_CHECK(!observer_tok.empty() && observer_tok.starts_with("wlt-obs-"));
    g_active_bearer_token = author_tok;

    // 1. Test --stdio-mcp transport over app.McpBridge()
    {
        McpStdioTransport stdio_tx(app.McpBridge());
        McpStdioClient stdio_cli(stdio_tx, author_tok);

        const auto disc = stdio_cli.Discover();
        WL_CHECK(Member(disc, "result") != nullptr);

        const auto tools_resp = stdio_cli.ListTools();
        const Value* res_obj = Member(tools_resp, "result");
        WL_CHECK(res_obj != nullptr);
        const Value* tools_val = Member(*res_obj, "tools");
        WL_CHECK(tools_val != nullptr);
        const auto* tools_arr = std::get_if<Value::Array>(&tools_val->data);
        WL_CHECK(tools_arr != nullptr && tools_arr->size() == 78u);

        const auto call_resp = stdio_cli.CallTool(
            "worldloom_create_world_draft",
            MakeDraftToolArgs(app, "stdio-draft-1"));
        const Value* call_res = Member(call_resp, "result");
        WL_CHECK(call_res != nullptr);
        if (ReadBoolOrFail(*call_res, "isError", __LINE__)) {
            std::cerr << "[INFO] CallTool error payload: " << SerializeJsonOrFail(*call_res) << "\n";
        }
        WL_CHECK(!ReadBoolOrFail(*call_res, "isError", __LINE__));
        WL_CHECK(Member(*call_res, "structuredContent") != nullptr);
    }

    // 2. Start real loopback HTTP/WS + /mcp + Studio server
    WL_CHECK(app.Start());
    const std::uint16_t port = app.BoundPort();
    WL_CHECK(port != 0);
    std::string health_err;
    WL_CHECK(app.RunOnceHealthCheck(&health_err));
    for (const char* asset : {"/", "/studio.css", "/api.js", "/graph.js", "/studio.js", "/worldloom.svg"}) {
        const auto ar = WorldHttpWsTestClient::HttpRequest("127.0.0.1", port, "GET", asset);
        WL_CHECK(ar.status_code == 200 && !ar.body.empty());
    }
    WL_CHECK(WorldHttpWsTestClient::HttpRequest("127.0.0.1", port, "GET", "/../CMakeLists.txt").status_code == 403);

    // 3. Status, profiles, principals, templates
    {
        const auto status_r = WorldHttpWsTestClient::HttpRequest("127.0.0.1", port, "GET", "/api/v1/status");
        WL_CHECK(status_r.status_code == 200);
        const auto status_doc = ParseJsonOrFail(status_r.body, __LINE__);
        WL_CHECK(ReadBoolOrFail(status_doc, "ok", __LINE__));
        std::string svc;
        WL_CHECK(common_detail::ReadString(status_doc, "service", svc) && svc == "worldloom_host");

        const auto prof_r = HostHttp(port, "GET", "/api/v1/profiles");
        WL_CHECK(prof_r.status_code == 200);
        const auto prof_doc = ParseJsonOrFail(prof_r.body, __LINE__);
        WL_CHECK(ReadBoolOrFail(prof_doc, "ok", __LINE__));

        const auto prin_r = HostHttp(port, "GET", "/api/v1/principals");
        WL_CHECK(prin_r.status_code == 200);
        const auto prin_doc = ParseJsonOrFail(prin_r.body, __LINE__);
        const auto* p_arr = std::get_if<Value::Array>(&Member(prin_doc, "principals")->data);
        WL_CHECK(p_arr != nullptr && p_arr->size() == 4u);

        const auto tpl_r = HostHttp(port, "GET", "/api/v1/templates");
        WL_CHECK(tpl_r.status_code == 200);
        const auto tpl_doc = ParseJsonOrFail(tpl_r.body, __LINE__);
        const auto* t_arr = std::get_if<Value::Array>(&Member(tpl_doc, "templates")->data);
        WL_CHECK(t_arr != nullptr && t_arr->size() == 1u);
        std::string only_tpl_id;
        WL_CHECK(common_detail::ReadString((*t_arr)[0], "id", only_tpl_id) && only_tpl_id == "blank-world");

        const auto w0_r = HostHttp(port, "GET", "/api/v1/worlds");
        WL_CHECK(w0_r.status_code == 200);
        const auto w0_doc = ParseJsonOrFail(w0_r.body, __LINE__);
        const auto* w0_arr = std::get_if<Value::Array>(&Member(w0_doc, "worlds")->data);
        WL_CHECK(w0_arr != nullptr && w0_arr->empty());
    }

    // 4. Streamable HTTP /mcp + REST /api/v1/tools/call + authoring state inspection
    {
        McpStreamableHttpTransport client_tx(app.McpBridge());
        McpStreamableHttpClient mcp_http(client_tx, author_tok, "http://127.0.0.1");
        const auto list_rpc = mcp_http.PostJson(
            Value(Value::Object{
                {"jsonrpc", Value{"2.0"}},
                {"id", Value{Decimal{"1"}}},
                {"method", Value{"tools/list"}},
                {"params", Value(Value::Object{})},
            }),
            true,
            kMcpBaselineProtocolVersion,
            port);
        WL_CHECK(list_rpc.status_code == 200);
        Value list_doc;
        WL_CHECK(mcp_http.ExtractRpcFromResponse(list_rpc, list_doc));
        const Value* res_obj = Member(list_doc, "result");
        WL_CHECK(res_obj != nullptr);

        const std::string tool_body = SerializeJsonOrFail(Value(Value::Object{
            {"tool", Value{"worldloom_create_world_draft"}},
            {"principal_token", Value{author_tok}},
            {"arguments", MakeDraftToolArgs(app, "rest-draft-1")},
        }));
        const auto call_r = HostHttp(port, "POST", "/api/v1/tools/call", tool_body);
        WL_CHECK(call_r.status_code == 200);
        const auto call_doc = ParseJsonOrFail(call_r.body, __LINE__);
        WL_CHECK(ReadBoolOrFail(call_doc, "ok", __LINE__));

        const auto auth_r = HostHttp(port, "GET", "/api/v1/authoring/state");
        WL_CHECK(auth_r.status_code == 200);
        const auto auth_doc = ParseJsonOrFail(auth_r.body, __LINE__);
        const Value* wb_val = Member(auth_doc, "workbench");
        WL_CHECK(wb_val != nullptr);
        const auto* drafts_arr = std::get_if<Value::Array>(&Member(*wb_val, "drafts")->data);
        WL_CHECK(drafts_arr != nullptr && drafts_arr->size() >= 2u);
    }

    // 5. Dynamically author world from blank-world & check perspective boundaries (zero DEMO blueprints)
    {
        const auto ir = HostHttp(port, "POST", "/api/v1/templates/instantiate",
            R"({"template_id":"blank-world","world_id":"sim-alpha","title":"Alpha Authoring Canvas"})");
        WL_CHECK_HTTP(ir, 200);

        const auto wr = HostHttp(port, "GET", "/api/v1/worlds");
        WL_CHECK(wr.status_code == 200);
        const auto wdoc = ParseJsonOrFail(wr.body, __LINE__);
        const auto* warr = std::get_if<Value::Array>(&Member(wdoc, "worlds")->data);
        WL_CHECK(warr != nullptr && warr->size() == 1u);

        // Register public, affiliated, and author_only schema fields on sim-alpha@main
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"upsert_field_schema","field_id":2,"name":"integrity_pct","label":"Integrity","kind":"int","unit":"%","visibility":"public","min_val":0,"max_val":100})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"upsert_field_schema","field_id":7,"name":"energy_reserve","label":"Energy Reserve","kind":"int","unit":"%","visibility":"public","min_val":0,"max_val":100})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"upsert_field_schema","field_id":9,"name":"private_directive","label":"Private Directive","kind":"text","visibility":"affiliated"})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"upsert_field_schema","field_id":10,"name":"author_secret_key","label":"Author Key","kind":"text","visibility":"author_only"})"), 200);

        // Configure Entity #1 fields and create Entities #2, #3, #4 + topology relations
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"set_field","entity_id":1,"field_id":2,"kind":"int","value":98})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"set_field","entity_id":1,"field_id":10,"kind":"text","value":"ALPHA-KEY-7"})"), 200);

        const auto e2_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"create_entity","name":"Aux Node","category":"facility","grid_x":11,"grid_y":4,"fields":[{"field_id":2,"name":"integrity_pct","kind":"int","value":94}]})");
        WL_CHECK_HTTP(e2_r, 200);
        WL_CHECK(ReadI64OrFail(ParseJsonOrFail(e2_r.body, __LINE__), "entity_id", __LINE__) == 2);

        const auto e3_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"create_entity","name":"Agent Alpha","category":"actor","grid_x":4,"grid_y":10,"fields":[{"field_id":9,"name":"private_directive","kind":"text","value":"Guard-Core-Anchor"}]})");
        WL_CHECK_HTTP(e3_r, 200);
        WL_CHECK(ReadI64OrFail(ParseJsonOrFail(e3_r.body, __LINE__), "entity_id", __LINE__) == 3);

        const auto e4_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"create_entity","name":"Scout Unit","category":"unit","grid_x":11,"grid_y":10,"fields":[{"field_id":7,"name":"energy_reserve","kind":"int","value":85}]})");
        WL_CHECK_HTTP(e4_r, 200);
        WL_CHECK(ReadI64OrFail(ParseJsonOrFail(e4_r.body, __LINE__), "entity_id", __LINE__) == 4);

        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"assert_relation","from_entity":1,"to_entity":2,"relation_type":"connected_to","note":"primary_link"})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"assert_relation","from_entity":3,"to_entity":1,"relation_type":"assigned_to","note":"anchor_lead"})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"assert_relation","from_entity":4,"to_entity":2,"relation_type":"assigned_to","note":"aux_patrol"})"), 200);

        // Install step rule (#1) and long-action rule (#3 with $policy:step_delta:2)
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/rules/upsert",
            R"({"world_key":"sim-alpha@main","rule":{"rule_id":1,"name":"step_world_clock","title":"Step Clock","mode":"immediate","engine_kind":"declarative","advance_time_delta":1,"ops":[{"selector":"category:unit","field_id":7,"op":"add","amount_expr":"-2"}]}})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/rules/upsert",
            R"({"world_key":"sim-alpha@main","rule":{"rule_id":3,"name":"long_repair_action","title":"Long Repair","mode":"long","engine_kind":"declarative","param_hint":"15","cost_field_id":7,"cost_expr":"$param","ops":[{"selector":"target","field_id":2,"op":"add","amount_expr":"$policy:step_delta:2"}]}})"), 200);

        // Author view: full fields, zero redacted
        const auto author_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=author");
        WL_CHECK(author_ir.status_code == 200);
        const auto author_doc = ParseJsonOrFail(author_ir.body, __LINE__);
        WL_CHECK(ReadI64OrFail(author_doc, "redacted_field_count", __LINE__) == 0);
        const Value* anchor_a = FindEntityById(author_doc, 1);
        WL_CHECK(anchor_a != nullptr);
        std::string secret_code;
        WL_CHECK(common_detail::ReadString(*Member(*anchor_a, "fields"), "author_secret_key", secret_code) &&
                 secret_code == "ALPHA-KEY-7");

        // Actor view (Agent Alpha = 3): author_secret_key redacted, own private_directive visible
        const auto actor3_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=actor&observer_entity=3");
        WL_CHECK(actor3_ir.status_code == 200);
        const auto actor3_doc = ParseJsonOrFail(actor3_ir.body, __LINE__);
        WL_CHECK(ReadI64OrFail(actor3_doc, "redacted_field_count", __LINE__) == 1);
        const Value* anchor_l = FindEntityById(actor3_doc, 1);
        WL_CHECK(anchor_l != nullptr);
        WL_CHECK(Member(*Member(*anchor_l, "fields"), "author_secret_key") == nullptr);
        const Value* actor3_e = FindEntityById(actor3_doc, 3);
        WL_CHECK(actor3_e != nullptr);
        std::string directive;
        WL_CHECK(common_detail::ReadString(*Member(*actor3_e, "fields"), "private_directive", directive) &&
                 directive == "Guard-Core-Anchor");

        // Actor view (Scout Unit = 4, unaffiliated with #3): both author_secret_key and private_directive redacted
        const auto unit4_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=actor&observer_entity=4");
        WL_CHECK(unit4_ir.status_code == 200);
        const auto unit4_doc = ParseJsonOrFail(unit4_ir.body, __LINE__);
        WL_CHECK(ReadI64OrFail(unit4_doc, "redacted_field_count", __LINE__) == 2);
        const Value* actor3_from_4 = FindEntityById(unit4_doc, 3);
        WL_CHECK(actor3_from_4 != nullptr);
        WL_CHECK(Member(*Member(*actor3_from_4, "fields"), "private_directive") == nullptr);
    }

    // 6. WebSocket /ws live stream + /api/v1/worlds/step
    {
        WorldHttpWsTestClient ws;
        WL_CHECK(ws.ConnectWs("127.0.0.1", port, "/ws"));
        std::string hello_msg;
        WL_CHECK(ws.ReceiveWsText(hello_msg, 5000));
        WL_CHECK(hello_msg.find("\"type\":\"hello\"") != std::string::npos);

        const auto sr = HostHttp(port, "POST", "/api/v1/worlds/step",
            R"({"world_key":"sim-alpha@main","ticks":2})");
        WL_CHECK(sr.status_code == 200);
        const auto sdoc = ParseJsonOrFail(sr.body, __LINE__);
        WL_CHECK(ReadI64OrFail(sdoc, "world_time", __LINE__) == 2);

        std::string ev_msg;
        WL_CHECK(ws.ReceiveWsText(ev_msg, 5000));
        WL_CHECK(ev_msg.find("\"topic\":\"world_stepped\"") != std::string::npos);
        ws.CloseWs();
    }

    // 7. Long action lifecycle (start_long reservation -> advance_long COMPLETED) & single-authority mutations
    {
        const auto start_r = HostHttp(port, "POST", "/api/v1/worlds/action",
            R"({"world_key":"sim-alpha@main","rule_id":3,"mode":"start_long","actor":4,"target":1,"parameters":"15"})");
        WL_CHECK(start_r.status_code == 200);
        const auto start_doc = ParseJsonOrFail(start_r.body, __LINE__);
        std::string st_name;
        WL_CHECK(common_detail::ReadString(start_doc, "state", st_name) && st_name == "RUNNING");
        const std::int64_t action_id = ReadI64OrFail(start_doc, "action_id", __LINE__);
        WL_CHECK(action_id > 0);

        const auto mid_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=author");
        WL_CHECK(mid_ir.status_code == 200);
        const auto mid_doc = ParseJsonOrFail(mid_ir.body, __LINE__);
        const Value* unit_mid = FindEntityById(mid_doc, 4);
        WL_CHECK(unit_mid != nullptr);
        // Initial 85 - 2*2 (2 steps) - 15 (long action reservation) = 66
        WL_CHECK(ReadI64OrFail(*Member(*unit_mid, "fields"), "energy_reserve", __LINE__) == 66);
        const auto* aa_arr = std::get_if<Value::Array>(&Member(mid_doc, "active_actions")->data);
        WL_CHECK(aa_arr != nullptr && aa_arr->size() == 1u);

        const std::string adv_body = SerializeJsonOrFail(Value(Value::Object{
            {"world_key", Value{"sim-alpha@main"}},
            {"mode", Value{"advance_long"}},
            {"action_id", MakeDecimal(action_id)},
            {"requested_state", Value{"COMPLETED"}},
        }));
        const auto adv_r = HostHttp(port, "POST", "/api/v1/worlds/action", adv_body);
        WL_CHECK(adv_r.status_code == 200);
        const auto adv_doc = ParseJsonOrFail(adv_r.body, __LINE__);
        WL_CHECK(common_detail::ReadString(adv_doc, "state", st_name) && st_name == "COMPLETED");

        // Entity #1 integrity_pct went from 98 -> 100
        const auto post_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=author");
        WL_CHECK(post_ir.status_code == 200);
        const auto post_doc = ParseJsonOrFail(post_ir.body, __LINE__);
        const Value* anchor_post = FindEntityById(post_doc, 1);
        WL_CHECK(anchor_post != nullptr);
        WL_CHECK(ReadI64OrFail(*Member(*anchor_post, "fields"), "integrity_pct", __LINE__) == 100);

        // Create entity, set_field, assert_relation, close_relation
        const auto ce_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"create_entity","name":"Relay Station","category":"facility","fields":[{"field_id":2,"name":"integrity_pct","kind":"int","visibility":"public","value":90}]})");
        WL_CHECK(ce_r.status_code == 200);
        const auto ce_doc = ParseJsonOrFail(ce_r.body, __LINE__);
        const std::int64_t new_eid = ReadI64OrFail(ce_doc, "entity_id", __LINE__);
        WL_CHECK(new_eid >= 5);

        const auto sf_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"sim-alpha@main"}},
                {"op", Value{"set_field"}},
                {"entity_id", MakeDecimal(new_eid)},
                {"field_id", MakeDecimal(2)},
                {"value", MakeDecimal(95)},
            })));
        WL_CHECK(sf_r.status_code == 200);

        const auto ar_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"sim-alpha@main"}},
                {"op", Value{"assert_relation"}},
                {"from_entity", MakeDecimal(1)},
                {"to_entity", MakeDecimal(new_eid)},
                {"relation_type", Value{"connected_to"}},
                {"note", Value{"aux_feed"}},
            })));
        WL_CHECK(ar_r.status_code == 200);

        const auto rel_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=author");
        WL_CHECK(rel_ir.status_code == 200);
        const auto rel_doc = ParseJsonOrFail(rel_ir.body, __LINE__);
        const auto* rel_arr = std::get_if<Value::Array>(&Member(rel_doc, "relations")->data);
        WL_CHECK(rel_arr != nullptr);
        std::int64_t aux_rid = 0;
        for (const auto& ritem : *rel_arr) {
            std::string note;
            if (common_detail::ReadString(ritem, "note", note) && note == "aux_feed") {
                aux_rid = ReadI64OrFail(ritem, "relation_id", __LINE__);
            }
        }
        WL_CHECK(aux_rid > 0);

        const auto cr_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"sim-alpha@main"}},
                {"op", Value{"close_relation"}},
                {"relation_id", MakeDecimal(aux_rid)},
            })));
        WL_CHECK(cr_r.status_code == 200);
    }

    // 8. Branching & diff + WLC1 checkpoint/restore
    {
        const auto br_r = HostHttp(port, "POST", "/api/v1/worlds/branch",
            R"({"world_key":"sim-alpha@main","branch_id":"alt"})");
        WL_CHECK(br_r.status_code == 200);
        const auto br_doc = ParseJsonOrFail(br_r.body, __LINE__);
        std::string alt_key;
        WL_CHECK(common_detail::ReadString(br_doc, "world_key", alt_key) &&
                 alt_key == "sim-alpha@alt");

        const auto alt_step = HostHttp(port, "POST", "/api/v1/worlds/step",
            R"({"world_key":"sim-alpha@alt","ticks":1})");
        WL_CHECK(alt_step.status_code == 200);

        const auto diff_r = HostHttp(port, "GET",
            "/api/v1/worlds/diff?left=sim-alpha@main&right=sim-alpha@alt");
        WL_CHECK(diff_r.status_code == 200);
        const auto diff_doc = ParseJsonOrFail(diff_r.body, __LINE__);
        const auto* fdiffs = std::get_if<Value::Array>(&Member(diff_doc, "field_diffs")->data);
        WL_CHECK(fdiffs != nullptr && !fdiffs->empty());

        const auto ck_r = HostHttp(port, "POST", "/api/v1/worlds/checkpoint",
            R"({"world_key":"sim-alpha@main","label":"pre-divergence"})");
        WL_CHECK(ck_r.status_code == 200);
        const auto ck_doc = ParseJsonOrFail(ck_r.body, __LINE__);
        std::string ck_id;
        WL_CHECK(common_detail::ReadString(ck_doc, "checkpoint_id", ck_id) && !ck_id.empty());
        const std::int64_t saved_rev = ReadI64OrFail(ck_doc, "revision", __LINE__);
        const std::int64_t saved_time = ReadI64OrFail(ck_doc, "world_time", __LINE__);
        WL_CHECK(ReadI64OrFail(ck_doc, "byte_count", __LINE__) > 16);

        const auto fwd_r = HostHttp(port, "POST", "/api/v1/worlds/step",
            R"({"world_key":"sim-alpha@main","ticks":3})");
        WL_CHECK(fwd_r.status_code == 200);
        const auto fwd_doc = ParseJsonOrFail(fwd_r.body, __LINE__);
        WL_CHECK(ReadI64OrFail(fwd_doc, "revision", __LINE__) > saved_rev);
        WL_CHECK(ReadI64OrFail(fwd_doc, "world_time", __LINE__) == saved_time + 3);

        const auto rst_r = HostHttp(port, "POST", "/api/v1/worlds/restore",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"sim-alpha@main"}},
                {"checkpoint_id", Value{ck_id}},
            })));
        WL_CHECK(rst_r.status_code == 200);
        const auto rst_doc = ParseJsonOrFail(rst_r.body, __LINE__);
        WL_CHECK(ReadI64OrFail(rst_doc, "revision", __LINE__) == saved_rev);
        WL_CHECK(ReadI64OrFail(rst_doc, "world_time", __LINE__) == saved_time);
    }

    // 9. Policies (governed candidate review — ZERO InstallPolicyDirect backdoor!) & Wasm eval
    {
        const auto boot_r = HostHttp(
            port, "POST", "/api/v1/policies/bootstrap",
            R"({"initial_mode":"manual_review"})", author_tok);
        WL_CHECK_HTTP(boot_r, 200);
        WL_CHECK(ReadBoolOrFail(ParseJsonOrFail(boot_r.body, __LINE__), "ok", __LINE__));

        // Defect 5 verification: policy upsert after manual_review bootstrap returns 202 policy_review_required
        const auto ups_r = HostHttp(
            port, "POST", "/api/v1/policies/upsert",
            R"({"candidate_id":"pol-rule-change-1","category":"rule_change","scope_id":"studio","mode":"manual_review","required_approvals":1})",
            author_tok);
        WL_CHECK(ups_r.status_code == 202);
        const auto ups_rev = HostHttp(
            port, "POST", "/api/v1/policies/review",
            R"({"candidate_id":"pol-rule-change-1","approved":true,"business_key":"rev-pol-1"})", reviewer_tok);
        WL_CHECK_HTTP(ups_rev, 200);
        const auto ups_adopt = HostHttp(
            port, "POST", "/api/v1/policies/adopt",
            R"({"candidate_id":"pol-rule-change-1","business_key":"adopt-pol-1"})", author_tok);
        WL_CHECK_HTTP(ups_adopt, 200);

        const auto cand_r = HostHttp(
            port, "POST", "/api/v1/policies/candidate",
            R"({"candidate_id":"cand-1","category":"rule_change","scope_id":"studio","state_key":"rule_param","value":"enabled"})",
            author_tok);
        WL_CHECK_HTTP(cand_r, 200);

        const auto rev_r = HostHttp(
            port, "POST", "/api/v1/policies/review",
            R"({"candidate_id":"cand-1","approved":true,"business_key":"rev-cand-1"})",
            reviewer_tok);
        WL_CHECK_HTTP(rev_r, 200);

        const auto adopt_r = HostHttp(
            port, "POST", "/api/v1/policies/adopt",
            R"({"candidate_id":"cand-1","business_key":"adopt-cand-1"})",
            author_tok);
        WL_CHECK_HTTP(adopt_r, 200);
        WL_CHECK(ReadBoolOrFail(ParseJsonOrFail(adopt_r.body, __LINE__), "ok", __LINE__));

        const auto wasm_r = HostHttp(
            port, "POST", "/api/v1/extensions/wasm-eval",
            R"({"source_code":"int phase(int t) { return t * 2 + 1; }","entry":"phase","arg0":20})",
            author_tok);
        WL_CHECK_HTTP(wasm_r, 200);
        const auto wasm_doc = ParseJsonOrFail(wasm_r.body, __LINE__);
        WL_CHECK(ReadBoolOrFail(wasm_doc, "ok", __LINE__));
        WL_CHECK(ReadI64OrFail(wasm_doc, "result_i64", __LINE__) == 41);

        // Defect 3 verification: observer lacks extension:test permission -> 403
        const auto wasm_obs = HostHttp(
            port, "POST", "/api/v1/extensions/wasm-eval",
            R"({"source_code":"int phase(int t) { return t + 1; }","entry":"phase","arg0":1})",
            observer_tok);
        WL_CHECK(wasm_obs.status_code == 403);

        const auto tel_r = HostHttp(port, "GET", "/api/v1/telemetry");
        WL_CHECK_HTTP(tel_r, 200);
        WL_CHECK(ReadI64OrFail(ParseJsonOrFail(tel_r.body, __LINE__), "api_requests", __LINE__) >= 10);
    }

    // 9b. RBAC Separation of Duties, Review Revocation & Live $policy World Parameter Sync
    {
        // Observer token must be rejected (403) when attempting world mutation/step
        const auto obs_deny = HostHttp(
            port, "POST", "/api/v1/worlds/step",
            R"({"world_key":"sim-alpha@main","ticks":1})", observer_tok);
        WL_CHECK(obs_deny.status_code == 403);

        // Submit candidate updating live rule parameter step_delta -> 25
        const auto cand2_r = HostHttp(
            port, "POST", "/api/v1/policies/candidate",
            R"({"candidate_id":"cand-gain-25","category":"rule_change","scope_id":"studio","state_key":"step_delta","value":"25"})",
            author_tok);
        WL_CHECK_HTTP(cand2_r, 200);

        // Author self-review must fail with 403 (no reviewer token spoofing!)
        const auto self_rev = HostHttp(
            port, "POST", "/api/v1/policies/review",
            R"({"candidate_id":"cand-gain-25","approved":true,"business_key":"self-rev-deny"})",
            author_tok);
        WL_CHECK(self_rev.status_code == 403);

        // Reviewer approves, then revokes before adoption
        const auto rev_ok1 = HostHttp(
            port, "POST", "/api/v1/policies/review",
            R"({"candidate_id":"cand-gain-25","approved":true,"business_key":"rev-gain-1"})",
            reviewer_tok);
        WL_CHECK_HTTP(rev_ok1, 200);
        const auto rev_doc1 = ParseJsonOrFail(rev_ok1.body, __LINE__);
        std::string dec_id1;
        WL_CHECK(common_detail::ReadString(*Member(rev_doc1, "decision"), "input_identity", dec_id1));
        const Value* dref = Member(*Member(rev_doc1, "decision"), "decision_ref");
        WL_CHECK(dref != nullptr && common_detail::ReadString(*dref, "id", dec_id1) && !dec_id1.empty());

        const auto revoke_r = HostHttp(
            port, "POST", "/api/v1/policies/revoke-review",
            SerializeJsonOrFail(Value(Value::Object{
                {"decision_id", Value{dec_id1}},
                {"business_key", Value{"revoke-gain-1"}},
            })), reviewer_tok);
        WL_CHECK_HTTP(revoke_r, 200);

        // Adopting with revoked approval must fail
        const auto adopt_fail = HostHttp(
            port, "POST", "/api/v1/policies/adopt",
            R"({"candidate_id":"cand-gain-25","business_key":"adopt-revoked-fail"})",
            author_tok);
        WL_CHECK(adopt_fail.status_code != 200);

        // Re-approve by reviewer and adopt by author
        const auto rev_ok2 = HostHttp(
            port, "POST", "/api/v1/policies/review",
            R"({"candidate_id":"cand-gain-25","approved":true,"business_key":"rev-gain-2"})",
            reviewer_tok);
        WL_CHECK_HTTP(rev_ok2, 200);

        const auto adopt_ok = HostHttp(
            port, "POST", "/api/v1/policies/adopt",
            R"({"candidate_id":"cand-gain-25","business_key":"adopt-gain-ok"})",
            author_tok);
        WL_CHECK_HTTP(adopt_ok, 200);

        // Verify live $policy:step_delta:2 now evaluates to +25 on sim-alpha@main!
        WL_CHECK(HostHttp(
            port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"sim-alpha@main","op":"set_field","entity_id":1,"field_id":2,"value":60})").status_code == 200);
        const auto repair_start = HostHttp(
            port, "POST", "/api/v1/worlds/action",
            R"({"world_key":"sim-alpha@main","rule_id":3,"mode":"start_long","actor":4,"target":1,"parameters":"5"})");
        WL_CHECK(repair_start.status_code == 200);
        const std::int64_t repair_aid = ReadI64OrFail(ParseJsonOrFail(repair_start.body, __LINE__), "action_id", __LINE__);
        WL_CHECK(HostHttp(
            port, "POST", "/api/v1/worlds/action",
            std::string(R"({"world_key":"sim-alpha@main","mode":"advance_long","action_id":)") +
                std::to_string(repair_aid) + R"(,"requested_state":"COMPLETED"})").status_code == 200);
        const auto after_pol_ir = HostHttp(
            port, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=author");
        const auto after_pol_doc = ParseJsonOrFail(after_pol_ir.body, __LINE__);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(after_pol_doc, 1), "fields"), "integrity_pct", __LINE__) == 85);
    }

    // 9c. Blank World From Scratch: Custom Schema, Custom Relation Type (>5), Online Graph-Flow Rule & OCC 409
    std::int64_t blank_e1 = 0, blank_e2 = 0;
    {
        const auto bw_r = HostHttp(port, "POST", "/api/v1/templates/instantiate",
            R"({"template_id":"blank-world","world_id":"custom-grid","title":"Custom Thermal Grid"})");
        WL_CHECK(bw_r.status_code == 200);

        WL_CHECK(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"custom-grid@main","op":"upsert_field_schema","field_id":11,"name":"heat_mw","label":"Thermal Load","kind":"int","unit":"MW","visibility":"public","min_val":0,"max_val":500})").status_code == 200);

        const auto rt_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"custom-grid@main","op":"upsert_relation_type","name":"thermal_pipe","label":"Thermal Pipe"})");
        WL_CHECK(rt_r.status_code == 200);

        const auto e1_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"custom-grid@main","op":"create_entity","name":"Boiler A","category":"facility","grid_x":2,"grid_y":2,"fields":[{"field_id":11,"name":"heat_mw","kind":"int","value":100}]})");
        WL_CHECK(e1_r.status_code == 200);
        blank_e1 = ReadI64OrFail(ParseJsonOrFail(e1_r.body, __LINE__), "entity_id", __LINE__);

        const auto e2_r = HostHttp(port, "POST", "/api/v1/worlds/mutate",
            R"({"world_key":"custom-grid@main","op":"create_entity","name":"Radiator B","category":"facility","grid_x":10,"grid_y":10,"fields":[{"field_id":11,"name":"heat_mw","kind":"int","value":10}]})");
        WL_CHECK(e2_r.status_code == 200);
        blank_e2 = ReadI64OrFail(ParseJsonOrFail(e2_r.body, __LINE__), "entity_id", __LINE__);

        WL_CHECK(HostHttp(port, "POST", "/api/v1/worlds/mutate",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"custom-grid@main"}},
                {"op", Value{"assert_relation"}},
                {"from_entity", MakeDecimal(blank_e1)},
                {"to_entity", MakeDecimal(blank_e2)},
                {"relation_type", Value{"thermal_pipe"}},
                {"note", Value{"loop-1"}},
            }))).status_code == 200);

        const auto rule_up = HostHttp(port, "POST", "/api/v1/worlds/rules/upsert",
            R"({"world_key":"custom-grid@main","rule":{"rule_id":4,"name":"pipe_conduct","title":"Pipe Heat Flow","mode":"immediate","engine_kind":"declarative","param_hint":"20","ops":[{"selector":"relation_edges:thermal_pipe","op":"graph_flow","field_id":11,"amount_expr":"$param","relation_type":"thermal_pipe"}]}})");
        WL_CHECK(rule_up.status_code == 200);

        const auto exec_flow = HostHttp(port, "POST", "/api/v1/worlds/action",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"custom-grid@main"}},
                {"rule_id", MakeDecimal(4)},
                {"mode", Value{"immediate"}},
                {"actor", MakeDecimal(blank_e1)},
                {"parameters", Value{"20"}},
            })));
        WL_CHECK(exec_flow.status_code == 200);

        const auto cg_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=custom-grid@main&perspective=author");
        const auto cg_doc = ParseJsonOrFail(cg_ir.body, __LINE__);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(cg_doc, blank_e1), "fields"), "heat_mw", __LINE__) == 100);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(cg_doc, blank_e2), "fields"), "heat_mw", __LINE__) == 30);

        // Stale expected_revision must trigger HTTP 409 conflict
        const auto occ_409 = HostHttp(port, "POST", "/api/v1/worlds/action",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"custom-grid@main"}},
                {"rule_id", MakeDecimal(4)},
                {"mode", Value{"immediate"}},
                {"actor", MakeDecimal(blank_e1)},
                {"expected_revision", MakeDecimal(1)},
            })));
        WL_CHECK(occ_409.status_code == 409);
    }

    // 9d. Authoring Closed-Loop: Create Draft -> Visual Edit -> Full Pipeline -> Instantiate Live World -> Online Migrate
    std::string published_release_id;
    {
        const auto cd_r = HostHttp(port, "POST", "/api/v1/authoring/create-draft",
            R"({"semantics_mode":"relations","title":"Quantum Foundry","domain_label":"Industrial Sim"})");
        WL_CHECK(cd_r.status_code == 200);
        const auto cd_doc = ParseJsonOrFail(cd_r.body, __LINE__);
        std::string draft_id;
        WL_CHECK(common_detail::ReadString(*Member(*Member(*Member(cd_doc, "draft"), "draft"), "resource"), "id", draft_id) && !draft_id.empty());

        const auto edit_boost = [&](const std::string& amount) {
            return HostHttp(port, "POST", "/api/v1/authoring/edit-draft",
                std::string(R"json({"draft_id":")json") + draft_id +
                R"json(","patches":{"fields":[{"field_id":1,"name":"metric","label":"Metric","kind":"int","visibility":"public"},{"field_id":12,"name":"plasma_kv","label":"Plasma kV","kind":"int","visibility":"public","min_val":5}],"rules":[{"rule_id":1,"name":"step","title":"Step","mode":"immediate","engine_kind":"declarative","advance_time_delta":1},{"rule_id":5,"name":"boost_plasma","title":"Boost Plasma","mode":"immediate","engine_kind":"declarative","ops":[{"selector":"target_or_actor","op":"add","field_id":1,"amount_expr":")json" +
                amount + R"json("}]}],"entities":[{"id":1,"name":"Core Chamber","category":"facility","fields":{"metric":10,"plasma_kv":40}}]}})json");
        };
        const auto ed_r = edit_boost("33");
        WL_CHECK(ed_r.status_code == 200);

        const auto edited = ParseJsonOrFail(ed_r.body, __LINE__);
        CommonSnapshotRef baseline;
        WL_CHECK(common_detail::ReadStruct(*Member(edited, "draft"), "draft", baseline));
        for (const std::string key : {"package_source", "instance_edits"}) {
            const auto edit = CommonTypedValue{app.Workbench().SchemaRefFor("TypedValue"),
                Value{Value::Object{{"key", Value{key}}, {"value", Value{Value::Object{}}}}}}.ToValue();
            const auto args = MakeDraftToolArgs(app, "reserved-" + key);
            const Value input{Value::Object{{"draft", baseline.ToValue()}, {"edits", Value{Value::Array{edit}}}}};
            const Value arguments{Value::Object{{"contract_version", Value{"1"}},
                {"context", *Member(args, "context")}, {"input", input}}};
            const auto denied = HostHttp(port, "POST", "/api/v1/tools/call", SerializeJsonOrFail(Value{Value::Object{
                {"tool", Value{"worldloom_edit_world_draft"}}, {"arguments", arguments}}}));
            WL_CHECK_HTTP(denied, 400);
            WL_CHECK(denied.body.find("WL_RULE_REJECTED") != std::string::npos);
        }
        const auto preview_boost = [&](const std::string& revision, int rule_id) {
            return HostHttp(port, "POST", "/api/v1/authoring/pipeline",
                SerializeJsonOrFail(Value(Value::Object{
                    {"draft_id", Value{draft_id}}, {"expected_revision", Value{revision}}, {"step", Value{"preview"}},
                    {"trial_inputs", Value{Value::Array{Value{Value::Object{
                        {"rule_id", MakeDecimal(rule_id)}, {"actor", MakeDecimal(1)}, {"parameters", Value{"boost"}}}}}}}
                })));
        };
        WL_CHECK_HTTP(preview_boost("0", 5), 409);
        WL_CHECK_HTTP(preview_boost(baseline.revision, 99), 400);
        const auto trial = preview_boost(baseline.revision, 5);
        WL_CHECK_HTTP(trial, 200);
        const auto trial_doc = ParseJsonOrFail(trial.body, __LINE__);
        const auto* result = Member(trial_doc, "trial_result");
        CommonSnapshotRef previewed;
        WL_CHECK(result && common_detail::ReadStruct(*result, "draft", previewed) && previewed == baseline);
        const auto* entity = FindEntityById(*result, 1);
        WL_CHECK(entity && ReadI64OrFail(*Member(*entity, "fields"), "metric", __LINE__) == 43);
        worldloom::package::CommonPreviewResult preview;
        WL_CHECK(common_detail::ReadStruct(trial_doc, "preview", preview) && preview.draft == baseline);
        WL_CHECK(preview.queries.size() == 2 && preview.results.size() == 2 && preview.inputs.size() == 1);
        WL_CHECK(preview.queries[0].value == Value{"entities"} && preview.queries[1].value == Value{"rules"});
        WL_CHECK(ReadDecimalOrStr(preview.inputs[0].value, "parameters") == "boost");
        const auto* saved_result = Member(preview.results[0].value, "trial_result");
        WL_CHECK(saved_result && *saved_result == *result);
        WL_CHECK(!Member(trial_doc, "release"));
        const auto after_trial = app.Workbench().GetStoredDraft(baseline.resource);
        WL_CHECK(after_trial && after_trial->draft == baseline);
        const auto* original_entity = FindEntityById(after_trial->content.value, 1);
        WL_CHECK(original_entity && ReadI64OrFail(*Member(*original_entity, "fields"), "metric", __LINE__) == 10);
        WL_CHECK_HTTP(HostHttp(port, "GET", "/api/v1/worlds/inspect?world=preview-" + draft_id + "@main"), 404);

        const auto pipe_r = HostHttp(port, "POST", "/api/v1/authoring/pipeline",
            std::string(R"json({"draft_id":")json") + draft_id + R"json(","step":"all"})json");
        WL_CHECK(pipe_r.status_code == 200);
        const auto pipe_doc = ParseJsonOrFail(pipe_r.body, __LINE__);
        WL_CHECK(Member(pipe_doc, "release") != nullptr);
        WL_CHECK(common_detail::ReadString(*Member(*Member(*Member(pipe_doc, "release"), "reference"), "resource"), "id", published_release_id) && !published_release_id.empty());

        // Later edits must not change what the published version creates or migrates.
        WL_CHECK_HTTP(edit_boost("77"), 200);
        CommonVersionRef published;
        WL_CHECK(common_detail::ReadStruct(*Member(pipe_doc, "release"), "reference", published));
        const auto reject_reference = [&](const Value& ref, int status) {
            WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/authoring/instantiate-release",
                SerializeJsonOrFail(Value(Value::Object{
                    {"world_id", Value{"quantum-foundry"}}, {"release_id", Value{published_release_id}}, {"release_ref", ref}
                }))), status);
            WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/migrate",
                SerializeJsonOrFail(Value(Value::Object{
                    {"world_key", Value{"custom-grid@main"}}, {"release_id", Value{published_release_id}}, {"target_release", ref}
                }))), status);
        };
        auto mismatch = published;
        mismatch.version += "0";
        reject_reference(mismatch.ToValue(), 404);
        mismatch = published;
        WL_CHECK(!mismatch.content_id.empty());
        mismatch.content_id.back() = mismatch.content_id.back() == '0' ? '1' : '0';
        reject_reference(mismatch.ToValue(), 404);
        reject_reference(Value(Value::Object{}), 400);
        WL_CHECK_HTTP(HostHttp(port, "GET", "/api/v1/worlds/inspect?world=quantum-foundry@main"), 404);
        const auto unchanged = ParseJsonOrFail(HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world=custom-grid@main&perspective=author").body, __LINE__);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(unchanged, 1), "fields"), "metric_a", __LINE__) == 0);

        // A valid release with a world ID outside the workbench schema must leave no host instance.
        const std::string oversized_id(257, 'w');
        const auto rejected = HostHttp(port, "POST", "/api/v1/authoring/instantiate-release",
            SerializeJsonOrFail(Value(Value::Object{
                {"release_ref", published.ToValue()}, {"world_id", Value{oversized_id}}
            })));
        WL_CHECK_HTTP(rejected, 400);
        WL_CHECK(ReadDecimalOrStr(ParseJsonOrFail(rejected.body, __LINE__), "code") == "world_creation_failed");
        WL_CHECK_HTTP(HostHttp(port, "GET", "/api/v1/worlds/inspect?world=" + oversized_id + "@main"), 404);

        const auto inst_r = HostHttp(port, "POST", "/api/v1/authoring/instantiate-release",
            std::string(R"json({"release_id":")json") + published_release_id + R"json(","world_id":"quantum-foundry"})json");
        WL_CHECK(inst_r.status_code == 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/authoring/instantiate-release",
            SerializeJsonOrFail(Value(Value::Object{
                {"release_ref", published.ToValue()}, {"world_id", Value{"quantum-foundry"}}
            }))), 409);
        WL_CHECK_HTTP(HostHttp(port, "GET", "/api/v1/worlds/inspect?world=quantum-foundry-2@main"), 404);

        // Execute custom rule #5 on the newly instantiated live world
        WL_CHECK(HostHttp(port, "POST", "/api/v1/worlds/action",
            R"({"world_key":"quantum-foundry@main","rule_id":5,"mode":"immediate","actor":1})").status_code == 200);
        const auto qf_ir = HostHttp(port, "GET",
            "/api/v1/worlds/inspect?world_key=quantum-foundry@main&perspective=author");
        const auto qf_doc = ParseJsonOrFail(qf_ir.body, __LINE__);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(qf_doc, 1), "fields"), "metric", __LINE__) == 43);

        // Online migration of custom-grid@main to published release preserves existing entities & upgrades definition_version
        auto& extensions = app.ExtensionWorkbench();
        auto* grid = extensions.Branches().GetBranchRuntime("custom-grid@main");
        WL_CHECK(grid != nullptr);
        extensions.Lifecycle().BindLiveWorldRuntime(grid);
        const auto mig_r = HostHttp(port, "POST", "/api/v1/worlds/migrate",
            SerializeJsonOrFail(Value(Value::Object{
                {"world_key", Value{"custom-grid@main"}},
                {"release_id", Value{published_release_id}},
            })));
        WL_CHECK(mig_r.status_code == 200);
        const auto mig_doc = ParseJsonOrFail(mig_r.body, __LINE__);
        WL_CHECK(ReadI64OrFail(mig_doc, "definition_version", __LINE__) >= 2);
        grid = extensions.Branches().GetBranchRuntime("custom-grid@main");
        WL_CHECK(grid != nullptr && grid == extensions.Lifecycle().GetWorldRuntime());
        WL_CHECK(grid->GetDefinitionVersion() == static_cast<std::uint64_t>(ReadI64OrFail(mig_doc, "definition_version", __LINE__)));
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/action",
            R"({"world_key":"custom-grid@main","rule_id":5,"mode":"immediate","actor":1})"), 200);
        const auto inspect_grid = [&] {
            return ParseJsonOrFail(HostHttp(port, "GET",
                "/api/v1/worlds/inspect?world=custom-grid@main&perspective=author").body, __LINE__);
        };
        const auto migrated = inspect_grid();
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(migrated, 1), "fields"), "metric", __LINE__) == 33);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(migrated, 1), "fields"), "plasma_kv", __LINE__) == 5);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(migrated, blank_e2), "fields"), "heat_mw", __LINE__) == 30);

        const auto workbench_grid = [&] {
            const auto state = app.Workbench().InspectWorkbenchState();
            for (const auto& row : std::get<Value::Array>(Member(state, "worlds")->data)) {
                const auto& instance = *Member(row, "instance");
                if (ReadDecimalOrStr(*Member(instance, "world"), "id") == "custom-grid") return instance;
            }
            return Value{};
        };
        const auto adopted = workbench_grid();
        CommonVersionRef adopted_release;
        WL_CHECK(common_detail::ReadStruct(adopted, "release", adopted_release) && adopted_release == published);
        const auto reject_migration = [&](Value patches, std::string_view expected_error) {
            WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/authoring/edit-draft",
                SerializeJsonOrFail(Value(Value::Object{
                    {"draft_id", Value{draft_id}}, {"patches", std::move(patches)}
                }))), 200);
            const auto published_update = HostHttp(port, "POST", "/api/v1/authoring/pipeline",
                SerializeJsonOrFail(Value(Value::Object{{"draft_id", Value{draft_id}}, {"step", Value{"all"}}})));
            WL_CHECK_HTTP(published_update, 200);
            const auto update = ParseJsonOrFail(published_update.body, __LINE__);
            const auto refusal = HostHttp(port, "POST", "/api/v1/worlds/migrate",
                SerializeJsonOrFail(Value(Value::Object{
                    {"world_key", Value{"custom-grid@main"}}, {"target_release", *Member(*Member(update, "release"), "reference")}
                })));
            WL_CHECK_HTTP(refusal, 400);
            WL_CHECK(ReadDecimalOrStr(ParseJsonOrFail(refusal.body, __LINE__), "error").starts_with(expected_error));
            WL_CHECK(workbench_grid() == adopted);
            WL_CHECK(extensions.Branches().GetBranchRuntime("custom-grid@main") == grid);
            WL_CHECK(extensions.Lifecycle().GetWorldRuntime() == grid);
            const auto retained = inspect_grid();
            for (const auto* key : {"title", "release_ref", "definition_version", "revision", "world_time",
                                    "field_schema", "relation_types", "rules", "entities", "relations"}) {
                WL_CHECK(Member(migrated, key) && Member(retained, key) && *Member(migrated, key) == *Member(retained, key));
            }
        };
        // The first default can be initialized, the second exceeds the integer field's range.
        reject_migration(ParseJsonOrFail(R"({"title":"Invalid default","fields":[
            {"field_id":13,"name":"voltage","kind":"int","min_val":5},
            {"field_id":14,"name":"overflow","kind":"int","min_val":1e30}]})", __LINE__),
            "Cannot initialize field overflow");
        Value::Array too_many_types;
        for (int i = 1; i <= 65; ++i) {
            too_many_types.emplace_back(Value::Object{{"type_id", MakeDecimal(i)}, {"name", Value{"edge_" + std::to_string(i)}}});
        }
        reject_migration(Value(Value::Object{{"title", Value{"Too many relations"}}, {"relation_types", Value{std::move(too_many_types)}}}),
            "migration runtime upgrade failed");
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/action",
            R"({"world_key":"custom-grid@main","rule_id":5,"mode":"immediate","actor":1})"), 200);
        const auto continued = inspect_grid();
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(continued, 1), "fields"), "metric", __LINE__) == 66);
    }

    // 9e. Wasm FFI Sandbox, Extension Registration, Mounting Wasm as Live World Rule & Coupled Solver
    {
        const std::string ffi_src =
            "int apply_boost(int tick_in, int actor_id, int target_id, int param) {\n"
            "  int t = host_get_world_tick();\n"
            "  int dst = actor_id >= 1 ? actor_id : 1;\n"
            "  host_emit_field_patch(dst, 1, 2, 17 + (t % 2) + (param * 0) + (tick_in * 0) + (target_id * 0));\n"
            "  return 17;\n"
            "}\n";

        const auto eval_ffi = HostHttp(port, "POST", "/api/v1/extensions/wasm-eval",
            SerializeJsonOrFail(Value(Value::Object{
                {"source_code", Value{ffi_src}},
                {"entry", Value{"apply_boost"}},
                {"args", Value(Value::Array{MakeDecimal(0), MakeDecimal(1), MakeDecimal(1), MakeDecimal(5)})},
                {"sweep", Value(Value::Object{{"start", MakeDecimal(0)}, {"end", MakeDecimal(3)}, {"step", MakeDecimal(1)}})},
            })));
        WL_CHECK_HTTP(eval_ffi, 200);
        const auto eval_doc = ParseJsonOrFail(eval_ffi.body, __LINE__);
        const auto* patches = std::get_if<Value::Array>(&Member(eval_doc, "emitted_patches")->data);
        WL_CHECK(patches != nullptr && patches->size() == 1u);

        const auto wf_r = HostHttp(port, "POST", "/api/v1/extensions/workflow",
            R"json({"op":"full_pipeline","capability_id":"query.test.solar","source_code":"int solar(int t) { return t + 10; }","query_formula":"solar(t)","tests":[{"args":[1],"expected":11}]})json");
        WL_CHECK_HTTP(wf_r, 200);

        const auto mt_req = HostHttp(port, "POST", "/api/v1/extensions/workflow",
            R"({"op":"request_task","capability_id":"query.test.solar","world_key":"quantum-foundry@main","input":{"tick":1}})");
        WL_CHECK_HTTP(mt_req, 200);
        std::string mtask_id;
        WL_CHECK(common_detail::ReadString(*Member(*Member(ParseJsonOrFail(mt_req.body, __LINE__), "model_task"), "task_ref"), "id", mtask_id));

        const auto mt_claim = HostHttp(port, "POST", "/api/v1/extensions/workflow",
            SerializeJsonOrFail(Value(Value::Object{
                {"op", Value{"claim_task"}},
                {"task_id", Value{mtask_id}},
                {"capability_id", Value{"query.test.solar"}},
            })));
        WL_CHECK_HTTP(mt_claim, 200);
        std::string lease_tok;
        WL_CHECK(common_detail::ReadString(*Member(ParseJsonOrFail(mt_claim.body, __LINE__), "model_task"), "active_lease_token", lease_tok) && !lease_tok.empty());

        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/extensions/workflow",
            SerializeJsonOrFail(Value(Value::Object{
                {"op", Value{"submit_result"}},
                {"task_id", Value{mtask_id}},
                {"capability_id", Value{"query.test.solar"}},
                {"lease_token", Value{lease_tok}},
                {"result_value",MakeDecimal(11)},
            }))), 200);

    }

    // 9f. Cognition, GOAP, Control Handoff, Subscriptions, Spatial RaycastLOS, Pagination, Dynamic RBAC & Budgets
    {
        // Belief fusion + fact debunking against ground truth
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"sim-alpha@main","op":"fuse_belief","actor_id":3,"subject_id":1,"predicate_field_id":2,"claim_value":999,"confidence":0.85})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"sim-alpha@main","op":"debunk_belief","actor_id":3,"subject_id":1,"predicate_field_id":2})"), 200);

        // Episodic memory + Top-K recall
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"sim-alpha@main","op":"add_memory","actor_id":3,"summary":"Northern ore vein sighted","significance":0.95,"permanent":true})"), 200);
        const auto mem_q = HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"sim-alpha@main","op":"query_memories","actor_id":3,"query_text":"Northern ore","k":3})");
        WL_CHECK_HTTP(mem_q, 200);
        const auto mem_doc = ParseJsonOrFail(mem_q.body, __LINE__);
        const auto* mhits = std::get_if<Value::Array>(&Member(mem_doc, "hits")->data);
        WL_CHECK(mhits != nullptr && !mhits->empty());

        // GOAP action registration + A* plan & dispatch on quantum-foundry@main
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"quantum-foundry@main","op":"upsert_goap_action","actor_id":1,"name":"Boost Metric","effect_field_id":1,"effect_value":33,"world_rule_id":5})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"quantum-foundry@main","op":"execute_goap","actor_id":1,"goal_field_id":1,"compare_op":"GE","goal_value":70})"), 200);

        // Actor control handoff
        const auto ho_r = HostHttp(port, "POST", "/api/v1/worlds/cognition",
            R"({"world_key":"sim-alpha@main","op":"handoff_control","actor_id":3,"new_controller_id":"mcp-agent"})");
        WL_CHECK_HTTP(ho_r, 200);

        // Subscriptions out-of-order ACK
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/subscriptions",
            R"({"world_key":"sim-alpha@main","op":"register","subscription_id":"sub-test-1","mode":"DUAL_MODE","allow_out_of_order_ack":true})"), 200);
        const auto ack_ooo = HostHttp(port, "POST", "/api/v1/worlds/subscriptions",
            R"({"world_key":"sim-alpha@main","op":"ack","subscription_id":"sub-test-1","position":3})");
        WL_CHECK_HTTP(ack_ooo, 200);
        WL_CHECK(ReadI64OrFail(ParseJsonOrFail(ack_ooo.body, __LINE__), "hole_count", __LINE__) == 2);

        // Spatial obstacle wall paint & RaycastLOS occlusion check
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/spatial",
            R"({"world_key":"custom-grid@main","op":"paint","layer":1,"x":6,"y":6,"value":1,"radius":1})"), 200);
        const auto los_r = HostHttp(port, "POST", "/api/v1/worlds/spatial",
            R"({"world_key":"custom-grid@main","op":"raycast","x0":2,"y0":2,"x1":10,"y1":10})");
        WL_CHECK_HTTP(los_r, 200);
        WL_CHECK(!ReadBoolOrFail(ParseJsonOrFail(los_r.body, __LINE__), "clear_los", __LINE__));

        // Cursor pagination & composed query + dynamic RBAC & budgets
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/query-page",
            R"({"op":"start","world_key":"sim-alpha@main","page_size":2})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/worlds/query-page",
            R"({"op":"composed","require_common_boundary":false})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/budgets",
            R"({"op":"derive_child","budget_id":"bgt-test-child","parent_id":"studio-root","amount":1200})"), 200);
        WL_CHECK_HTTP(HostHttp(port, "POST", "/api/v1/auth/grants",
            R"({"op":"grant","subject":"perspective-observer","action":"capability:list","project_id":"*"})"), 200);
    }

    // 10. Cold persistence save & reload into a fresh host instance
    {
        const auto save_r = HostHttp(port, "POST", "/api/v1/persistence/save",
            SerializeJsonOrFail(Value(Value::Object{
                {"data_dir", Value{data_dir.string()}},
            })));
        WL_CHECK_HTTP(save_r, 200);
        WL_CHECK(std::filesystem::is_regular_file(data_dir / "workbench.json"));
        WL_CHECK(std::filesystem::is_regular_file(data_dir / "adoption_policies.json"));
        WL_CHECK(std::filesystem::is_regular_file(data_dir / "hosted_worlds" / "manifest.json"));
    }

    app.Stop();

    {
        WorldLoomHostConfig cfg2;
        cfg2.bind_host = "127.0.0.1";
        cfg2.port = 0;
        cfg2.authority = "worldloom.local";
        cfg2.data_dir = data_dir;

        WorldLoomHostApp app2(cfg2);
        std::string err2;
        if (!app2.Initialize(&err2)) {
            std::cout << "[FAIL app2.Initialize] " << err2 << std::endl;
            return 1;
        }
        WL_CHECK(app2.Start());
        const auto p2 = app2.BoundPort();
        g_active_bearer_token = app2.BootstrapAuthorToken();

        const auto w2_r = HostHttp(p2, "GET", "/api/v1/worlds");
        WL_CHECK_HTTP(w2_r, 200);
        const auto w2_doc = ParseJsonOrFail(w2_r.body, __LINE__);
        const auto* w2_arr = std::get_if<Value::Array>(&Member(w2_doc, "worlds")->data);
        if (!w2_arr || w2_arr->size() != 4u) {
            std::cout << "[FAIL w2_arr size] " << (w2_arr ? w2_arr->size() : 0u) << " body=" << w2_r.body << std::endl;
        }
        WL_CHECK(w2_arr != nullptr && w2_arr->size() == 4u);

        const auto insp2 = HostHttp(p2, "GET",
            "/api/v1/worlds/inspect?world_key=sim-alpha@main&perspective=author");
        WL_CHECK(insp2.status_code == 200);
        const auto insp2_doc = ParseJsonOrFail(insp2.body, __LINE__);
        // Check Relay Station (entity >= 5) and closed relation persisted across cold restart
        WL_CHECK(FindEntityById(insp2_doc, 5) != nullptr);

        // Verify custom world custom relation type (>5) & cognition survived cold restart
        const auto cg2 = ParseJsonOrFail(HostHttp(p2, "GET",
            "/api/v1/worlds/inspect?world_key=custom-grid@main&perspective=author").body, __LINE__);
        WL_CHECK(FindEntityById(cg2, blank_e1) != nullptr);
        CommonVersionRef recovered_release;
        WL_CHECK(common_detail::ReadStruct(cg2, "release_ref", recovered_release));
        WL_CHECK(recovered_release.resource.id == published_release_id);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(cg2, 1), "fields"), "metric", __LINE__) == 66);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(cg2, 1), "fields"), "plasma_kv", __LINE__) == 5);
        WL_CHECK(ReadI64OrFail(*Member(*FindEntityById(cg2, blank_e2), "fields"), "heat_mw", __LINE__) == 30);
        const auto cog2 = ParseJsonOrFail(HostHttp(p2, "GET",
            "/api/v1/worlds/cognition?world_key=sim-alpha@main&actor_id=3").body, __LINE__);
        const auto* bel2 = std::get_if<Value::Array>(&Member(cog2, "beliefs")->data);
        WL_CHECK(bel2 != nullptr && !bel2->empty() &&
                 ReadBoolOrFail((*bel2)[0], "matches_ground_truth", __LINE__) &&
                 ReadI64OrFail((*bel2)[0], "claim_value", __LINE__) == 85);

        const auto pol2 = HostHttp(p2, "GET", "/api/v1/policies");
        WL_CHECK(pol2.status_code == 200);
        const auto pol2_doc = ParseJsonOrFail(pol2.body, __LINE__);
        const Value* ps = Member(pol2_doc, "policy_state");
        WL_CHECK(ps != nullptr);
        const Value* bs = Member(*ps, "bootstrap_state");
        WL_CHECK(bs != nullptr && ReadBoolOrFail(*bs, "policy_change_initialized", __LINE__));

        app2.Stop();
    }

    // 10. Studio, audit chain and blueprint persistence
    {
        const auto unified_data = std::filesystem::temp_directory_path() / ("wl_unified_pkg_" + stamp);
        std::filesystem::remove_all(unified_data, ec);
        WL_CHECK(std::filesystem::create_directories(unified_data));

        WorldLoomHostConfig pkg_cfg;
        pkg_cfg.bind_host = "127.0.0.1";
        pkg_cfg.port = 0;
        pkg_cfg.authority = "worldloom.local";
        pkg_cfg.studio_root = cfg.studio_root;
        pkg_cfg.data_dir = unified_data;

        WorldLoomHostApp unified_app(pkg_cfg);
        std::string uerr;
        if (!unified_app.Initialize(&uerr)) {
            std::cout << "[FAIL unified_app.Initialize] " << uerr << std::endl;
            return 1;
        }
        WL_CHECK(unified_app.Start());
        const auto up = unified_app.BoundPort();
        WL_CHECK(up != 0);
        const std::string u_tok = unified_app.BootstrapAuthorToken();

        const auto ust = WorldHttpWsTestClient::HttpRequest("127.0.0.1", up, "GET", "/api/v1/status");
        WL_CHECK_HTTP(ust, 200);
        const auto ust_doc = ParseJsonOrFail(ust.body, __LINE__);
        WL_CHECK(ReadI64OrFail(ust_doc, "mcp_tools_count", __LINE__) == 78);

        // The authoring surface always has one canvas. Installed content is discovered on demand.
        const auto studio_html = WorldHttpWsTestClient::HttpRequest("127.0.0.1", up, "GET", "/");
        WL_CHECK_HTTP(studio_html, 200);
        const auto canvas_pos = studio_html.body.find("<canvas ");
        WL_CHECK(canvas_pos != std::string::npos);
        WL_CHECK(studio_html.body.find("<canvas ", canvas_pos + 1) == std::string::npos);
        WL_CHECK(studio_html.body.find("<iframe") == std::string::npos);

        const auto upkgs = HostHttp(up, "GET", "/api/v1/packages", "", u_tok);
        WL_CHECK_HTTP(upkgs, 200);

        const auto audit_r = HostHttp(up, "GET", "/api/v1/audit", "", u_tok);
        WL_CHECK_HTTP(audit_r, 200);
        WL_CHECK(audit_r.body.find("\"chain_valid\":true") != std::string::npos);

        std::string save_err, reload_err;
        CheckBlueprintTrial(unified_app, false);
        const auto tidal = CheckTidalBlueprint(unified_app);
        WL_CHECK(unified_app.SaveAllToDirectory(unified_data, &save_err));
        WL_CHECK(unified_app.LoadAllFromDirectory(unified_data, &reload_err));
        unified_app.Stop();
        {
            auto cold = std::make_unique<WorldLoomHostApp>(pkg_cfg);
            WL_CHECK(cold->Initialize() && cold->Start());
            CheckBlueprintTrial(*cold, true);
            (void)CheckTidalBlueprint(*cold, &tidal);
            cold->Stop();
        }
        std::filesystem::remove_all(unified_data, ec);
    }

    std::filesystem::remove_all(data_dir, ec);
    std::cout << "test_worldloom_host_service: all assertions passed\n";
    return 0;
}
