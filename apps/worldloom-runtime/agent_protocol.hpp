#pragma once
#include <worldloom/sdk/v1/agent.hpp>
#include "role_metric.hpp"
#include "goal_bindings.hpp"
#include "player_runtime.hpp"
#include "computation.hpp"
#include <worldloom/core/json_schema.hpp>
#include <initializer_list>
#include <algorithm>

namespace worldloom::apps::agent_protocol {
using namespace core;
using sub_detail::DecI64;

inline constexpr std::string_view kPlay = "worldloom_play_agent";

inline std::string Reference(std::string_view scope,std::string_view id) {
    std::string uri="worldloom://"+std::string(scope)+"/";
    constexpr char hex[]="0123456789ABCDEF";
    for (unsigned char ch:id) {
        if ((ch>='a' && ch<='z') || (ch>='A' && ch<='Z') || (ch>='0' && ch<='9') ||
            ch=='.' || ch=='_' || ch=='-' || ch=='~') uri.push_back(static_cast<char>(ch));
        else {
            uri.push_back('%');
            uri.push_back(hex[ch>>4]);
            uri.push_back(hex[ch&15]);
        }
    }
    return uri;
}

inline std::string WorldResource(std::string_view scheme,std::string_view world,std::string_view id) {
    const auto base=Reference(scheme,world);
    const auto child=Reference(scheme,id);
    return base+child.substr(child.rfind('/'));
}

inline Value ParameterPayload() {
    return Value(Value::Object{{"type",Value(Value::Array{Value("string"),Value("integer"),Value("object")})}});
}

inline Value RehearsalInput(const Value& goal) {
    const auto text=Type("string"),flag=Type("boolean");
    const auto id=Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
    const auto row=Object({{"op",Choice({"join","leave","step","act","cancel","prepare"})},{"interaction",Type("object")},{"seat_id",text},
        {"as_agent",flag},{"role_id",text},{"actor",id},{"actor_name",text},{"target",id},{"target_name",text},{"rule_id",id},
        {"action_name",text},{"action_id",id},{"started_at",id},
        {"parameters",ParameterPayload()},{"cancel_action",id},{"withdraw_intent",text},{"sign_intent",text},
        {"directive",text},{"goal",goal},{"max_actions",Value(Value::Object{
            {"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(32)}})}},{});
    return Value(Value::Object{{"type",Value("array")},{"items",row},{"maxItems",DecI64(1000)}});
}

inline Value RoleSequence(const Value& inputs) {
    return Object({{"title",Type("string")},{"role_id",Type("string")},{"query",Type("object")},
                   {"view",Type("object")},{"trial_inputs",inputs}},{"title","trial_inputs"});
}

// An application or a presentation can provide additional role-specific fields.
inline void DescribeParticipant(Value::Object& fields,bool rehearsal) {
    const auto object=Type("object"),text=Type("string"),flag=Type("boolean"),numeric=Type("number");
    const auto number=Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
    const auto nullable=Value(Value::Object{{"type",Value(Value::Array{Value("object"),Value("null")})}});
    const auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("boolean"),Value("number"),Value("string")})}});
    const auto record=[](Value::Object props) {
        return Value(Value::Object{{"type",Value("object")},{"properties",Value(std::move(props))}});
    };
    const auto list=[](Value value) {
        return Value(Value::Object{{"type",Value("array")},{"items",std::move(value)}});
    };
    const auto add=[&](const char* name,Value schema) {
        const auto found=std::find_if(fields.begin(),fields.end(),[&](const auto& row){return row.first==name;});
        if (found!=fields.end()) found->second=std::move(schema);
        else fields.emplace_back(name,std::move(schema));
    };
    const auto argument=record({{"id",text},{"label",text},{"semantic",text},{"unit",text},{"kind",text},{"min",numeric},{"max",numeric},
        {"samples",list(scalar)},{"options",list(scalar)},{"default",scalar},{"max_bytes",number}});
    const auto choice=record({{"rule_id",number},{"title",text},{"description",text},{"available",flag},
        {"reason",text},{"requires_target",flag},{"target_set",text},{"more_targets",flag},{"parameter",object},
        {"arguments",list(argument)},{"duration",number},{"reserve",object},{"cancellable",flag},
        {"arbitration",text},{"waiting_turn",text}});
    const auto seat=record({{"role_id",text},{"seat_id",text},{"as_agent",flag}});
    const auto inputs=record({{"binding",blueprint_play::GoalBindings::Schema(number)},{"input",numeric},
        {"value",numeric},{"clamped",flag}});
    const auto step=record({{"title",text},{"action",object},{"x",numeric},{"y",numeric},{"z",numeric},{"bindings",list(inputs)},{"cost",number},
        {"cumulative_cost",number},{"time",number},{"arbitration",text},{"projected_target",flag}});
    const auto metric=record({{"condition",object},{"initial",object},{"predicted",object}});
    const auto plan=record({{"matches",number},{"truncated",flag},{"distance",numeric},{"reachable",flag},{"cost",number},{"evaluated",number},{"reason",text},
        {"excluded_states",number},{"metrics",list(metric)},{"routes",list(object)},{"states",number},
        {"readings",list(object)},{"actions",list(step)},{"sampled_parameters",flag},{"needs_input",list(number)},
        {"waiting_for",list(object)},{"considered",list(record({{"id",text},{"title",text},{"reason",text},{"evaluated",number},{"length",number},{"remaining_cost",number},{"skip_blocked",flag}}))},{"condition_mode",text},{"ordering",text},{"revision",number},{"role_id",text}});
    const auto settlement=record({{"intent_id",text},{"state",text},{"voted_at",number},{"revision",number},
        {"action_id",number},{"action_state",text},{"cost",number}});
    add("approval",settlement);
    add("turn",number);
    add("assignment_id",text);
    add("goal_index",number);
    add("turn_history",list(record({{"request_id",text},{"turn",number},{"goal_index",number},
        {"active_directive",text},{"directive_title",text},{"reason",text},{"summary",text},{"steps",number},
        {"evaluated",number},{"replans",number},{"cost",number},{"approval",settlement},{"complete",flag},{"revision",number}})));
    add("receipts",list(record({{"request_id",text},{"turn",number},{"goal_index",number},{"assignment_id",text},
        {"revision",number},{"summary",text}})));
    add("truncated",flag);
    add("progress_metric",object);
    add("player",nullable);
    add("companion",nullable);
    add("plan",plan);
    add("roles",list(record({{"id",text},{"title",text},{"control",text},{"shared",flag},{"player_allowed",flag},
        {"agent_allowed",flag},{"autonomous",flag},{"available",flag}})));
    add("observer_role",text);
    add("choices",list(choice));
    add("companion_choices",list(choice));
    add("control",record({{"mode",text},{"role_id",text},{"votes",number},{"separate_seats",flag},{"intents",
        list(record({{"id",text},{"action",object},{"title",text},{"count",number},{"signed",flag}}))}}));
    add("target_sets",Value(Value::Object{{"type",Value("object")},{"additionalProperties",list(number)}}));
    add("directives",list(record({{"id",text},{"title",text},{"goal",object},{"skip_blocked",flag}})));
    if (!rehearsal) {
        auto job=record({{"request_id",text},{"state",text},{"mode",text},{"active",flag},{"resumable",flag},
            {"in_flight",flag},{"summary",text},{"reason",text},{"last_revision",number},{"turns",number},{"turn_limit",number},
            {"steps",number},{"cost",number},{"evaluated",number},{"interval_ms",number},{"goal_count",number},
            {"goals_reached",number},{"complete",flag},{"following",flag},{"directive",text},{"selected",text},
            {"selected_title",text},{"intent_id",text},{"directive_costs",list(record({{"directive",text},{"cost",number}}))},
            {"wake_on",Choice({"change","interval"})},{"waiting_for_change",flag},
            {"approval",Value(Value::Object{{"anyOf",Value(Value::Array{settlement,Type("null")})}})}});
        add("delegation",Value(Value::Object{{"anyOf",Value(Value::Array{std::move(job),Type("null")})}}));
    }
    add("has_directives",flag);
    add("pending",list(record({{"action_id",number},{"rule_id",number},{"title",text},{"remaining",number},
        {"state",text},{"cancellable",flag},{"reserve",record({{"field_id",number},{"amount",number},{"spent",number},{"refundable",number},{"label",text}})},{"due_at",number},{"started_at",number},{"terms_locked",flag}})));
    add("window",record({{"visible",number},{"matched",number},{"shown",number},{"limit",number},
        {"next_after",number},{"next_link",number},{"partial",flag},{"links_shown",number}}));
    add("cognition",nullable);
    add("relation_scope",text);
    add("relation_filter",text);
    add("scheduled_visible",flag);
    add("scheduled_relations",list(object));
    add("ending",nullable);
    if (rehearsal) {
        add("seats",list(seat));
        add("seated",flag);
        add("turns",list(record({{"role_id",text},{"seat_id",text},{"as_agent",flag},{"turn",number},
            {"state",text},{"rule_id",number},{"intent_id",text},{"action_id",number},{"plan",plan},{"form",object},{"action",object},
            {"directive",text},{"from_revision",number},{"revision",number},{"world_time",number}})));
    }
}

inline Value ResultObject(Value::Object properties) {
    return Value(Value::Object{{"type",Value("object")},{"properties",Value(std::move(properties))}});
}

inline Value ResultList(Value item) {
    return Value(Value::Object{{"type",Value("array")},{"items",std::move(item)}});
}

inline Value EditDelivery() {
    const auto id=IdentifierOrCount(),text=Type("string");
    return ResultObject({{"offer_id",text},{"plan_id",text},{"preview_id",text},{"merge_id",text},{"base_id",text},
        {"batch",id},{"retained",id},{"staged_revision",id},{"revision",id},{"updated_at",text},
        {"state",Choice({"staged","undone","applied","discarded","excluded","superseded"})},
        {"runtime_revision",id},{"world_time",id}});
}

inline Value EditSource() {
    const auto text=Type("string"),id=IdentifierOrCount();
    return ResultObject({{"world_key",text},{"trial_draft_id",text},{"trial_revision",id},
        {"draft_id",text},{"expected_revision",id}});
}

inline Value OfferRecord() {
    const auto text=Type("string"),id=IdentifierOrCount(),object=Type("object");
    return ResultObject({{"offer_id",text},{"plan_id",text},{"source",EditSource()},{"base_id",text},
        {"task_id",text},{"plan_revision",id},{"title",text},{"intent",text},{"steps",id},{"preview_id",text},
        {"brief_id",text},{"brief_owner",text},{"brief_revision",id},{"rehearsal_count",id},
        {"candidate_id",text},{"comparison",object},{"monitor",object},{"submitted_at",text},
        {"decision",Choice({"pending","accepted","declined","withdrawn"})},{"decided_at",text},
        {"decided_by",object},{"note",text},{"delivery",EditDelivery()}});
}

inline Value TrialReceipt() {
    const auto text=Type("string"),id=IdentifierOrCount();
    return ResultObject({{"key",text},{"identity",text},{"operation",text},{"revision",id},{"source_revision",id},
        {"runtime_revision",id},{"world_time",id},{"mode",Choice({"trial","source"})},{"batch",id},
        {"confirmation_id",text},{"confirmed",text},{"agent_input",text},{"delivery",EditDelivery()}});
}

inline void DescribeCollaboration(Value::Object& fields) {
    const auto text=Type("string"),id=IdentifierOrCount(),object=Type("object"),flag=Type("boolean");
    const auto any=Value(Value::Object{});
    const auto change=ResultObject({{"path",ResultList(id)},{"source_path",ResultList(id)},{"op",text},
        {"title",text},{"created",flag},{"previous",any},{"previous_size",id},{"previous_bytes",id}});
    const auto conflict=ResultObject({{"index",id},{"path",ResultList(id)},{"op",text},
        {"available",flag},{"reason",text},{"current",any},{"offer",any},{"current_detail",object},{"offer_detail",object}});
    const auto brief=ResultObject({{"brief_id",text},{"owner",text},{"personal",flag},{"assignee",text},
        {"source",EditSource()},{"base_id",text},{"title",text},{"intent",text},{"status",text},{"revision",id},
        {"created_at",text},{"updated_at",text},{"requirements",object},{"offer_id",text},{"messages",ResultList(
            ResultObject({{"sender",text},{"kind",text},{"revision",id},{"text",text},{"at",text},{"plan_id",text}}))}});
    const auto receipt=OfferRecord();
    const auto assessment=ResultObject({{"eligible",flag},{"reason",text},{"criteria",object},
        {"current",object},{"original",object},{"observation",object}});
    const auto replace=[&](const char* key,Value value) {
        for (auto& [name,field]:fields) if (name==key) {field=std::move(value);return;}
        fields.emplace_back(key,std::move(value));
    };
    replace("source",EditSource());
    replace("offer",receipt);
    replace("offers",ResultList(receipt));
    replace("receipt",Value(Value::Object{{"anyOf",Value(Value::Array{receipt,TrialReceipt()})}}));
    replace("brief",brief);
    replace("briefs",ResultList(brief));
    replace("delivery",EditDelivery());
    replace("change_set",ResultList(change));
    replace("conflicts",ResultList(conflict));
    replace("merge_id",text);
    replace("rebased",flag);
    replace("requires_offer",flag);
    replace("retained",id);
    replace("preview_ready",flag);
    replace("assessment",assessment);
    replace("operations",ResultList(ResultObject({{"kind",text},{"trigger",text},{"summary",text},{"details",any}})));
}

struct Tool {
    std::string_view name;
    std::string description;
    Value schema;
    std::vector<const PlayExtension*> providers{};

    Value Descriptor() const {
        const auto text=Type("string"),flag=Type("boolean"),object=Type("object"),array=Type("array");
        const auto number=Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
        const auto optional=Value(Value::Object{{"type",Value(Value::Array{Value("object"),Value("null")})}});
        Value::Object fields{{"ok",flag},{"error",text},{"code",text},{"status",Type("integer")},
            {"request_id",text},{"summary",text},{"world_key",text},{"revision",number},{"world_time",number},
            {"details",Value(Value::Object{})}};
        const auto append=[&](Value::Object entries) {
            for (auto& [key,value]:entries) fields.emplace_back(std::move(key),std::move(value));
        };
        if (name==kPlay) append({{"action",object},{"ready",flag},{"missing",array},{"title",text},{"role_id",text},{"views",array},{"player",optional},{"companion",optional},{"feedback",array},{"takeover",flag},{"lease_id",text},
            {"roles",array},{"access",text},{"running",object},{"window",object},{"target_sets",object},{"choices",array},{"companion_choices",array},{"operations",array},{"entities",array},
            {"local_times",array},{"pending",array},{"actions",array},{"directives",array},{"active_directive",text},{"has_directives",flag},{"control",object},{"goal",object},{"delegation",optional},
            {"complete",flag},{"steps",number},{"reason",text},{"replayed",flag},{"evaluated",number},
            {"cost",number},{"plan",object},{"intent_id",text},{"action_state",text},{"cognition",optional},{"relation_fields",array},{"scheduled_visible",flag},{"scheduled_relations",array},{"receipts",array},{"remaining_goals",array},{"changed_goals",array}});
        else if (name=="worldloom_authoring_agent") append({{"receipt",object},{"decision",text},{"task_id",text},{"assessment",object},{"monitor",object},{"plan_id",text},{"base_id",text},{"proposal",object},
            {"graphics",object},{"mapping",object},{"brief",object},{"briefs",array},{"can_create",flag},{"assignees",array},{"owned",flag},{"brief_id",text},{"closed",flag},
            {"operations",array},{"measurements",object},{"change_set",array},{"revisions",array},{"model",object},{"derivation",object},{"steps",number},
            {"basis",text},{"source",object},{"preview_id",text},{"base_revision",number},{"explicit_edits",number},
            {"changes",array},{"draft_id",text},{"confirmation_id",text},{"can_apply",flag},
            {"content_id",text},{"reservation_id",text},{"charged_steps",number},{"event_driven",flag},
            {"offer_id",text},{"authorized",flag},{"replayed",flag},{"cancelled",flag},{"next_cursor",text},
            {"initial",object},{"preview",object},{"offers",array},{"offer",object},{"task",object},{"decisions",array},{"boundary",object},{"model_versions",array},{"execution_order",array}});
        else if (name=="worldloom_authoring_catalog") append({{"world_models",array},{"trial_revision",number},{"worlds",array},{"projects",array},{"packages",array},{"classes",array},{"graphics",array},{"graphs",array},
            {"blueprint_schema",object},{"planning",object},{"computation",object},{"section",text},{"sections",array},
            {"models",array},{"native_extensions",array},{"package_issues",array},{"registered",array},{"attributes",text},{"next_cursor",text},{"roles",array},{"role",object}});
        else if (name=="worldloom_authoring_release") append({{"operation",object},{"draft",object},{"operations",array},
            {"release",object},{"definition",object},{"validation",object},{"preview",object},{"release_ref",object},{"instance",object}});
        else if (name=="worldloom_authoring_delivery") append({{"transfer_id",text},{"target",text},{"system",text},{"host",text},{"desktop",array},{"web",array},
            {"execution_platform",text},{"release_ref",object},{"size",number},
            {"chunk_bytes",number},{"expires_in_seconds",number},{"offset",number},{"next_offset",number},
            {"length",number},{"closed",flag},{"done",flag},{"source_id",text},{"content_id",text},
            {"data_base64",text},{"chunk_id",text},{"mime_type",text}});
        else append({{"proposal",object},{"preview_id",text},{"definition_id",text},{"preview",object},
            {"draft_id",text},{"steps",number},{"initial",object},{"model_trace",array},{"law_trace",array},{"entities",array},
            {"receipt",name=="worldloom_authoring_trial"?TrialReceipt():object},{"receipt_only",flag},{"replayed",flag},{"current",flag},{"current_revision",number},{"trial_draft_id",text},{"trial_revision",number},{"pending_edits",number},{"confirmation_id",text},
            {"can_undo",flag},{"can_redo",flag},{"can_apply",flag},{"changes",array},{"definition_changes",array},
            {"spatial",optional},{"policy",object},{"agents",array},{"local_times",array},{"event_driven",flag},
            {"fields",array},{"views",array},{"rules",array},{"action_sets",array},{"turns",array},{"layers",array},{"pending",array},
            {"mode",text},{"canvas_window",object},{"batches",number},{"source_revision",number},{"runtime_revision",number},{"draft_revision",number},
            {"source",text},{"consistency",text},{"next_cursor",text},{"complete",flag},{"delivered",number},
            {"visible",number},{"matched",number},{"groups",array},{"group_count",number},{"relations",array},{"items",object},
            {"route",object},{"model_queries",array},{"model_reading",object},{"resolutions",array},{"pools",array},{"pairings",array}});
        if (name==kPlay || name=="worldloom_authoring_compose" || name=="worldloom_authoring_trial")
            append({{"application",optional},{"native_extensions",array},{"native_lock",array},{"channels",object},{"region",object},{"tile",object},{"values",array},{"layer",object},{"value",Value(Value::Object{})}});
        if (name==kPlay || name=="worldloom_authoring_compose") DescribeParticipant(fields,name!=kPlay);
        if (name=="worldloom_authoring_agent") append({{"program",array},{"repeat",object},{"max_steps",number},{"max_evaluations",number},{"rehearsals",array},{"completion",object},
            {"projection_only",flag},{"model_tasks",array},{"artifacts",array}});
        if (name==kPlay) for (const auto* provider:providers) if (provider->protocol) {
            auto extension=provider->protocol();
            for (auto& entry:extension.outputs) {
                if (std::none_of(fields.begin(),fields.end(),[&](const auto& field){return field.first==entry.first;}))
                    fields.push_back(std::move(entry));
            }
        }
        if (name=="worldloom_authoring_agent") DescribeCollaboration(fields);
        if (name=="worldloom_authoring_compose") append({{"projection_only",flag},{"boundary",object},{"world_models",array},{"artifact",object},{"platform",text},{"model",object},
            {"content_id",text},{"tests_passed",number},{"result",Value(Value::Object{})}});
        if (name=="worldloom_authoring_trial") append({{"types",array},{"events",array},{"event",object},{"causes",array},
            {"sequence",object},{"ready",flag},{"missing",array},{"origins",array},
            {"birth_id",text},{"transitions",array},{"rows",array}});
        return Value(Value::Object{{"name",Value(std::string(name))},{"description",Value(description)},
            {"inputSchema",schema},{"outputSchema",Value(Value::Object{
                {"type",Value("object")},{"properties",Value(std::move(fields))},
                {"required",Value(Value::Array{Value("ok")})}})}});
    }
};

inline Tool PlayTool(std::vector<const PlayExtension*> providers={}) {
    const auto text = Type("string");
    const auto turn=Value(Value::Object{{"anyOf",Value(Value::Array{
        Object({{"rule_id",IdentifierOrCount()},{"target",IdentifierOrCount()},{"target_name",text},{"parameters",ParameterPayload()}},{"rule_id"}),
        Object({{"action_name",text},{"target",IdentifierOrCount()},{"target_name",text},{"parameters",ParameterPayload()}},{"action_name"}),
        Object({{"sign_intent",text}},{"sign_intent"}),Object({{"withdraw_intent",text}},{"withdraw_intent"}),
        Object({{"cancel_action",text}},{"cancel_action"})})}});
    const auto sequence = [](const Value& action, int max_count) {
        return Value(Value::Object{{"type",Value("array")},{"items",action},
                                   {"minItems",DecI64(1)},{"maxItems",DecI64(max_count)}});
    };
    Value::Array sequences{sequence(turn,32)};
    const auto positive=[](int high) {
        return Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(high)}});
    };
    const auto identifier=Value(Value::Object{{"type",Value(Value::Array{Value("string"),Value("integer")})}});
    const auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("string"),Value("boolean")})}});
    const auto condition=Object({{"entity_id",identifier},{"field_id",identifier},
        {"op",Choice({"eq","ne","lt","lte","gt","gte"})},{"value",scalar}},{"entity_id","field_id","op","value"});
    const auto relationship=Object({{"from",identifier},{"to",identifier},{"label",text},{"present",Type("boolean")},
        {"stage",Choice({"active","scheduled","open"})},{"min_remaining",Type("integer")},{"throughout",Type("boolean")},
        {"where",Object({{"attribute",text},{"op",Choice({"eq","ne","lt","lte","gt","gte"})},{"value",scalar}},{"attribute","op","value"})}},
        {"from","to","label","present"});
    const auto process=Object({{"rule_id",identifier},{"min",Type("integer")},{"max",Type("integer")}},{"rule_id"});
    const auto population=Object({{"category",text},{"min",identifier},{"max",identifier},
        {"generated_only",Type("boolean")}},{"category"});
    const auto path=Object({{"from",identifier},{"to",identifier},{"label",text},{"direction",Choice({"out","in","both"})},
        {"timing",Choice({"snapshot","earliest"})},{"depart_after",Type("integer")},
        {"depth",positive(512)},{"max_cost",identifier},{"exclude",sequence(identifier,512)},{"costs",Type("object")},{"cost_property",text},
        {"present",Type("boolean")},{"throughout",Type("boolean")}},{"from","to"});
    const auto role_goal=Object({{"reply",Object({{"channel",text},{"message_id",identifier},{"parameters",Type("object")}},{"channel"})},
        {"bindings",sequence(blueprint_play::GoalBindings::Schema(identifier),64)},{"metrics",sequence(blueprint_play::RoleMetric::Schema(identifier),16)},{"routes",sequence(path,16)},{"readings",sequence(computation::ProbeSchema(identifier),16)},{"population",sequence(population,32)},{"pending",sequence(process,32)},
        {"conditions",sequence(condition,32)},{"relations",sequence(relationship,32)},
        {"mode",Choice({"any","all"})},{"earliest",identifier},{"latest",identifier},{"outcome",Choice({"win","lose","end"})},
        {"max_depth",positive(32)},{"max_evaluations",positive(32768)},{"parameters",Type("object")},
        {"max_cost",Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(0)},{"maximum",DecI64(32000000)}})},
        {"costs",Value(Value::Object{{"type",Value("object")},{"additionalProperties",positive(1000000)}})},
        {"rules",sequence(identifier,512)},{"allow_cancel",sequence(identifier,512)}},{});
    const auto interaction=Object({{"view_id",text},{"id",text},{"selection",identifier},{"point",Object({{"layer",text},
        {"u",Type("number")},{"v",Type("number")}},{"layer","u","v"})}},{"view_id","id"});
    Value::Array goals{role_goal};
    std::string instructions;
    for (const auto* provider:providers) if (provider->protocol) {
        auto contract=provider->protocol();
        sequences.push_back(sequence(contract.action,32));
        goals.push_back(std::move(contract.goal));
        instructions+=" "+std::string(provider->id)+" "+contract.guide;
    }
    const auto alternatives=[](Value::Array variants) {
        if (variants.size()==1) return std::move(variants.front());
        return Value(Value::Object{{"anyOf",Value(std::move(variants))}});
    };
    const auto goal=alternatives(std::move(goals)),actions=alternatives(std::move(sequences));
    return {kPlay,"prepare 按可见视图和角色填写行动。interaction 使用 view_id、组件 interactions 中的 id，按需指定 selection 对象及 point 的 layer、u、v。action 可修改后交给 act，missing 是待补的输入。"
        "蓝图 status、plan、act 可附 query 按 name、category、objects、fields、generated、where、adjacent 或 target_rule 选择本页。where 元素为 field_id、op、value，present 和 absent 不带 value。adjacent 指定 entity_id 和可选的 direction 与 label。limit 至多 512，after 续读 window.next_after，link_after 续读 window.next_link。用 expected_revision 固定时刻。行动的 target_set 引用 target_sets 中本页的对象编号列表，more_targets 表示其他范围还有合法目标。"
        "goal.bindings 在每次推演中重新计算行动输入。每条指定 rule_id、数值参数 port、来源 source=memory 时用 subject_id 和 field_id 读取本角色有权记住且仍有效、无分歧的值。basis 为 known（观察或转述）、observed、reported 或 asserted。可选 channel 和 min_confidence，文本和开关参数按原类型传递。其他来源 source=reading|metric|condition 需要从 1 开始的 index 和 part=current|goal|delta（目标减当前）|gap（当前减目标）。空间量测可取 u、v、end_u、end_v、course（最短航向毫度）或 arc（球面圆心角毫度）。乘 scale 加 offset 后整数四舍五入，clamp 默认限制在允许范围内。不可与同一行动的固定候选组混用。"
        "goal.metrics 可按角色视野设置量度目标。metric 选 sum、mean、min、max、all、any、count、relations、present、field 或 time。用 op、value、tolerance 比较，throughout 表示每次行动后都必须满足。按 category、generated_only、entities 或 where 筛选统计对象。"
        "goal.reply 在 channel 指定的消息通道中回应首条待答对白，message_id 可锁定消息，parameters 给出作者指定的回应行动所需的具名参数。recall 用 query 读取当前角色的记忆和观察。section 选 events、messages 或 observations，messages 只读本角色收到的对白。status 为 asserted 时只读主动声称，reported 为转述，observed 为亲自观察。按 subject_id、field_id、rule_id、channel、since、until、status 筛选，limit 至多 64，cursor 续读。evidence 控制是否列出来源。mode 为 companion 时读取队友，否则为本人的角色。"
        "status 的 query.space 使用 metric、distance、x_field、y_field 及可选 z_field、limit、where，查询 query.center 或当前角色的邻域。球面和圆盘指定 radius，环面指定 width、height。对象附带 distance 和 rank。"
        "route 按 query 中的 from、to 和关系路径限制读取本席位可见的最低成本通路。"
        "status 观察，sample 的 query 用 layer 和 u、v 点读，用 path、samples 沿线量测，用 area 指定 left、top、right、bottom 统计区域，用 region 指定 left、top、right、bottom、columns、rows 读取含边界的逐行网格，channels 可附加同坐标的其他可见图层，球面经度可跨接缝，用 level、x、y、size 读取瓦片，join 邀请独立队友。蓝图可用 role_id 选队友角色，leave 让队友退出。"
        "蓝图 act 可直接提交 rule_id 或在 actions 指定最多 32 步。"
        "goal.allow_cancel 是允许队友为达到目标而取消的持续行动规则编号列表。缺省不取消。以开始时的条款释放预约，reserve.spent 为立即消耗的部分，pending 中的 reserve.refundable 为可退数量。"
        "持续行动在 pending 中列出，传入 cancel_action 指定可取消的行动编号。target 为目标 ID，parameters 为十进制整数文本，expected_revision 对应 status 的 revision。"
        "可用 action_name 指定行动全名。plan 按 goal 搜索可达的结局、属性、关系和可见对象数量。population 按 category 和 min、max 限定对象数量，generated_only 限定演化后产生的对象。mode 可选 all、any，pending 按 rule_id 和 min、max 限定进行中的行动数量，earliest 和 latest 限定世界时间区间，parameters 按行动编号提供候选数值。act 携带相同的 goal 和 strategy=goal 重新规划并执行至多 max_actions 步，默认一步。"
        "goal.routes 指定可见关系路径 from、to、direction、depth、max_cost、exclude。label 限定关系名，或以 costs 逐项指定允许的关系及非负整数成本。cost_property 按关系自己的整数属性计价，缺少该属性或值为负的边不可通行。present 为假时目标为断开可见路径，throughout 为真时全程受限。"
        "goal.readings 指定图层 layer、起点 at、比较 op、数值 value 和可选 tolerance。省略 to 时读取起点场值，提供 to 则比较两点的空间距离。位置用归一化 u、v 或 entity_id、x_field、y_field，球面对象坐标使用经纬毫度。throughout 为真时起点和每次行动后都须满足该限制。"
        "蓝图 goal 的 costs 按行动编号设置正整数成本，max_cost 限制总成本。对目标执行可用 max_replans 指定状态变化后最多再规划的次数，共用本次候选和步数上限。complete 表示已实际达到目标。"
        "delegate 用 goals 指定 1 至 16 个依次完成的目标，interval_ms 控制最小间隔，turn_limit 限制决策次数。wake_on 默认为 change，空等时挂起到世界或席位变化，interval 则按间隔再次尝试。每轮从当前角色视图重新计算，只执行下一步。status 的 delegation 记录当前目标和进度。"
        "作者定义的角色职责在 directives 中列出。plan、act 或 delegate 单独传 directive 为职责编号，或用 * 按优先顺序考虑已触发且尚未达成的职责，skip_blocked 为真时受阻后尝试下一项，plan.considered 列出本轮选择依据。持续职责按 turn_limit 限制轮数，每轮重新观察。"
        "共享角色的 control 声明行动优先级、轮流操作或会签。会签时提交相同的 action 表示同意，withdraw_intent 使用原 intent_id 撤回。awaiting_votes 表示尚未执行。"
        "接管须玩家单独开启，行动和归还控制时提交 lease_id。cancel 按 request_id 取消。"
        "assignment 按委托 request_id 读取未完目标。changed_goals 给出所指行动不再一致的原目标序号。pause 暂停委托，resume 以原编号和 expected_turn 继续，turns 从 delegation 读取。读档后需要重新确认接管，暂停不会补充轮数与成本。"
        "goal.relations 可选 stage=active、scheduled 或 open，min_remaining 限定最短剩余时长。where 按 attribute、op、value 绑定关系自身的属性条件。goal.routes 可设 timing=earliest 计算带等待的最早到达时间，depart_after 指出发延迟。"
        "act 可按 action_name 或 rule_id 以及 target_name 或 target 提交。parameters 可传整数或由作品定义的具名值对象。名称仅在角色可见范围按完整字面值匹配。sign_intent 用 control.intents 中的编号同意该项原始行动，withdraw_intent 撤回当前席位的签名。会签完成后，先签名的席位可用 receipt 的 approval 读取后续行动与成本。"
        "每个玩家在每个世界保留最近 64 份带 request_id 的行动回执。assignment 的 turn_history 按倒序列出当前委托在该窗口内的决策，按 request_id 读取每轮行动。receipts 列出当前角色的记录。receipt 携原编号和控制模式读取，同一请求重试只返回回执和当前可见状态。"+instructions,
        Object({{"op",Choice({"status","prepare","recall","sample","route","join","leave","plan","act","delegate","pause","resume","assignment","receipts","receipt","release","cancel"})},{"world_key",text},{"query",Type("object")},
                {"mode",Choice({"companion","takeover"})},{"interaction",interaction},{"actions",actions},
                {"directive",text},{"expected_turn",Type("integer")},{"wake_on",Choice({"change","interval"})},{"goals",sequence(goal,16)},{"interval_ms",Value(Value::Object{{"type",Value("integer")},
                    {"minimum",DecI64(100)},{"maximum",DecI64(3600000)}})},{"turn_limit",positive(1024)},
                {"action_name",text},{"strategy",Choice({"goal"})},{"goal",goal},{"max_actions",positive(32)},
                {"max_replans",Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(0)},{"maximum",DecI64(16)}})},
                {"role_id",text},{"rule_id",IdentifierOrCount()},{"cancel_action",text},{"withdraw_intent",text},{"sign_intent",text},{"target",IdentifierOrCount()},{"target_name",text},{"parameters",ParameterPayload()},{"expected_revision",text},
                {"request_id",text},{"lease_id",text}},{"op","world_key"}),std::move(providers)};
}

inline bool Nonempty(const Value& args, const char* key) {
    std::string value;
    return common_detail::ReadString(args,key,value) && !value.empty();
}

inline std::optional<ServiceResult> Validate(const Tool& tool,const Value& args) {
    std::string op;
    (void)common_detail::ReadString(args,"op",op);
    if (op=="takeover")
        return ServiceResult{403,{},"接管需要玩家单独确认","confirmation_required"};
    if (op=="apply" || op=="discard") {
        bool confirmed{};
        if (tool.name!="worldloom_authoring_trial" || !Nonempty(args,"confirmation_id") ||
            !Nonempty(args,"expected_revision") || !common_detail::ReadBool(args,"confirm",confirmed) || !confirmed)
            return ServiceResult{400,{},"请确认当前试运行版本及编辑清单","confirmation_required"};
    }
    JsonSchema schema;
    SchemaViolation violation;
    if (!JsonSchema::Create(tool.schema,schema)) return ServiceResult{500,{},"工具输入模式不可用","invalid_tool"};
    if (!schema.Validate(args,&violation))
        return ServiceResult{400,{},"参数 "+violation.instance_path+" "+violation.message,"invalid_arguments"};
    if (tool.name==kPlay &&
        (op=="release" || ((op=="act" || op=="plan" || op=="delegate" || op=="receipt" || op=="receipts" || op=="assignment" || op=="pause" || op=="resume") && Member(args,"mode") && *Member(args,"mode")==Value("takeover"))) &&
        !Nonempty(args,"lease_id")) return ServiceResult{400,{},"请提供有效的控制授权编号","invalid_arguments"};
    if ((op=="cancel" || op=="receipt" || op=="delegate" || (tool.name==kPlay && (op=="assignment" || op=="pause" || op=="resume"))) && !Nonempty(args,"request_id"))
        return ServiceResult{400,{},"这项操作需要 request_id","invalid_arguments"};
    return std::nullopt;
}

} // namespace worldloom::apps::agent_protocol
