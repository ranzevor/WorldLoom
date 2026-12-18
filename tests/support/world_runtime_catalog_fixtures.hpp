#pragma once

#include <worldloom/kernel/world_runtime.hpp>

#include <cstdlib>
#include <memory>
#include <string>

namespace worldloom::tests::runtime_catalog {
using namespace kernel;

inline constexpr WorldAddress kAddress{799, 1};
inline constexpr RuleId kRule = 11;
inline constexpr u64 kStartKey = 101;
inline constexpr u64 kRunningKey = 102;
inline constexpr u64 kTerminalKey = 103;

struct EvaluationCounts {
    u64 primary = 0;
    u64 companion = 0;
    u64 reaction = 0;
    [[nodiscard]] u64 Total() const noexcept { return primary + companion + reaction; }
};

inline void Must(bool ok) { if (!ok) std::abort(); }

inline RuleImplementationSource Source(u64 version, RuleId id = kRule) {
    return {std::string(160, 's') + "/runtime-catalog-" + std::to_string(id),
        version, 99000 + id * 10 + version};
}

inline RelationOptions Options() {
    RelationOptions result;
    result.limits.source = {"catalog-capacity", 1, 9901};
    RelationTypeDefinition type;
    type.key = {100, 1};
    type.meaning = "行动贡献";
    type.source = {"catalog-contribution", 1, 9902};
    type.roles = {{1, "行动者", 1, 1, false}, {2, "对象", 1, 1, false}};
    type.attributes = {
        {31, {31, PropertyValueKind::SIGNED_INTEGER, true, "规则版本", ""}},
        {32, {32, PropertyValueKind::SIGNED_INTEGER, true, "贡献类别", ""}},
        {33, {33, PropertyValueKind::TEXT, true, "贡献说明", ""}}
    };
    result.types.emplace(type.key, type);
    return result;
}

inline RelationFactSpec Spec(const ActionSnapshot& view, u64 version, i64 contributor,
    const std::string& text) {
    RelationFactSpec result;
    result.type = {100, 1};
    result.endpoints = {{1, view.request.actor}, {2, view.request.target}};
    result.attributes = {{31, PropertyValue(static_cast<i64>(version))},
        {32, PropertyValue(contributor)}, {33, PropertyValue(text)}};
    result.begin = view.time;
    return result;
}

inline ActionState RequestedState(const ActionSnapshot& view) {
    return view.request.requested_state == ActionState::PROPOSED ? ActionState::COMPLETED :
        view.request.requested_state;
}

inline RuleDefinition Rule(u64 version, std::shared_ptr<EvaluationCounts> counts = {}, RuleId id = kRule) {
    RuleDefinition result;
    result.source = Source(version, id);
    result.composition = version == 1 ? RuleCompositionPolicy::STRICT : RuleCompositionPolicy::MERGE_COMPATIBLE;
    result.budget = version == 1 ? RuleBudget{2, 4} : RuleBudget{1, 2};
    const std::string text(160, version == 1 ? 'a' : 'b');
    result.evaluator = [version, counts, text](const ActionSnapshot& view) {
        if (counts) ++counts->primary;
        ActionEvaluation value;
        value.state = RequestedState(view);
        value.mutations = {{view.request.actor, 2, MutationOp::ADD, PropertyValue(static_cast<i64>(version))}};
        if (view.request.action_id == 0 && view.request.requested_state != ActionState::PROPOSED)
            value.reservation_mutations = {{view.request.actor, 1, MutationOp::ADD,
                PropertyValue(version == 1 ? i64{-3} : i64{-7})}};
        if (view.request.action_id != 0 && (value.state == ActionState::COMPLETED || value.state == ActionState::CANCELLED))
            for (const auto& [identity, fact] : view.relations.Get()->facts)
                if (!fact.closed && fact.created.action_id == view.request.action_id)
                    value.relation_effects.push_back({RelationEffectKind::CLOSE, identity, {}});
        value.relation_effects.push_back({RelationEffectKind::CREATE, {}, Spec(view, version, 1, text)});
        return value;
    };
    result.companions.push_back([version, counts, text](const ActionSnapshot& view) {
        if (counts) ++counts->companion;
        ActionEvaluation value;
        value.state = RequestedState(view);
        value.mutations = {{view.request.actor, 3, MutationOp::ADD, PropertyValue(static_cast<i64>(version * 10))}};
        value.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(view, version, 2, text)}};
        return value;
    });
    result.reactions.push_back([version, counts, text](const ActionSnapshot& view) {
        if (counts) ++counts->reaction;
        ActionEvaluation value;
        value.state = RequestedState(view);
        const auto& fields = view.entities.at(view.request.actor).fields;
        const i64 primary = std::get<i64>(fields.at(2).StorageValue());
        const i64 reaction = std::get<i64>(fields.at(4).StorageValue());
        // 主效果每增加一单位派生一百单位；v1分两轮，v2一次收敛。
        if (reaction < primary * 100) {
            value.mutations = {{view.request.actor, 4, MutationOp::ADD,
                PropertyValue(version == 1 ? i64{50} : static_cast<i64>(version * 100))}};
            value.relation_effects = {{RelationEffectKind::CREATE, {}, Spec(view, version, 3, text)}};
        }
        return value;
    });
    return result;
}

inline ActionRequest Request(const WorldRuntime& runtime, u64 key = 0,
    ActionState state = ActionState::PROPOSED, RuleId id = kRule) {
    ActionRequest result;
    result.address = runtime.GetAddress();
    result.actor = {1}; result.target = {2}; result.rule_id = id;
    result.request_id = key; result.requested_state = state;
    return result;
}

inline std::unique_ptr<WorldRuntime> Initial(u64 version = 1, std::shared_ptr<EvaluationCounts> counts = {}) {
    auto result = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, Options());
    Must(result->RegisterRuleSet(kRule, Rule(version, counts)) == ErrorCode::SUCCESS);
    Must(result->CreateEntity({1}, {{1, PropertyValue(i64{100})}, {2, PropertyValue(i64{0})},
        {3, PropertyValue(i64{0})}, {4, PropertyValue(i64{0})}}).Succeeded());
    Must(result->CreateEntity({2}, {{1, PropertyValue(i64{7})}}).Succeeded());
    return result;
}

struct Scenario {
    std::unique_ptr<WorldRuntime> owner;
    ActionId action_id = 0;
    ActionRequest start_request;
    ActionReceipt start_receipt;
    ActionReceipt running_receipt;
    ActionReceipt terminal_receipt;
};

inline Scenario Active(bool cached = true, std::shared_ptr<EvaluationCounts> counts = {}) {
    Scenario result;
    result.owner = Initial(1, counts);
    result.start_request = Request(*result.owner, cached ? kStartKey : 0, ActionState::PREPARED);
    result.start_receipt = result.owner->StartLongAction(result.start_request);
    Must(result.start_receipt.Succeeded());
    result.action_id = result.start_receipt.action_id;
    result.running_receipt = result.owner->AdvanceLongAction(result.action_id, ActionState::RUNNING, 1,
        cached ? kRunningKey : 0);
    Must(result.running_receipt.Succeeded());
    return result;
}

inline Scenario Completed(bool cached = true, std::shared_ptr<EvaluationCounts> counts = {}) {
    auto result = Active(cached, counts);
    result.terminal_receipt = result.owner->AdvanceLongAction(result.action_id, ActionState::COMPLETED, 2,
        cached ? kTerminalKey : 0);
    Must(result.terminal_receipt.Succeeded());
    return result;
}

inline WorldRuntimeCatalogInstallation Installation(const WorldCheckpoint& checkpoint,
    u64 default_version = 2, bool include_history = true,
    WorldActionDispatchPolicy policy = WorldActionDispatchPolicy::EXACT_ACTION,
    std::shared_ptr<EvaluationCounts> counts = {}) {
    WorldRuntimeCatalogInstallation result;
    auto& installed = result.installation;
    installed.address = checkpoint.address; installed.time_domain = checkpoint.time_domain;
    installed.definition_version = checkpoint.definition_version;
    installed.time_domain_version = checkpoint.time_domain_version;
    installed.profile = checkpoint.profile;
    if (checkpoint.relations.IsPresent()) installed.relations = checkpoint.relations.Get()->options;
    installed.rules.emplace(kRule, Rule(default_version, counts));
    if (include_history && default_version != 1) result.historical.push_back({kRule, Rule(1, counts)});
    result.dispatch.value = policy;
    return result;
}

inline std::unique_ptr<WorldRuntime> Installed(const WorldCheckpoint& checkpoint,
    u64 default_version = 2, bool include_history = true,
    WorldActionDispatchPolicy policy = WorldActionDispatchPolicy::EXACT_ACTION,
    std::shared_ptr<EvaluationCounts> counts = {}) {
    auto installation = Installation(checkpoint, default_version, include_history, policy, counts);
    std::unique_ptr<WorldRuntime> result;
    Must(WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &result) == ErrorCode::SUCCESS);
    Must(result && result->ExportCheckpoint() == checkpoint);
    return result;
}

inline std::unique_ptr<WorldRuntime> NonemptyOutput() {
    auto source = Initial(2);
    const auto started = source->StartLongAction(Request(*source, 701, ActionState::PREPARED));
    Must(started.Succeeded() && source->AdvanceLongAction(started.action_id, ActionState::RUNNING, 1, 702).Succeeded());
    return Installed(source->ExportCheckpoint(), 2, false, WorldActionDispatchPolicy::DEFAULT_MATCH);
}

inline bool CheckDefinition(const WorldRuleDefinitionView& definition, u64 version, RuleId id = kRule) {
    return definition.source && *definition.source == Source(version, id) && definition.companion_count == 1 &&
        definition.reaction_count == 1 && definition.composition == (version == 1 ? RuleCompositionPolicy::STRICT :
            RuleCompositionPolicy::MERGE_COMPATIBLE) && definition.budget.max_reaction_rounds == (version == 1 ? 2u : 1u) &&
        definition.budget.max_derived_events == (version == 1 ? 4u : 2u);
}

inline bool CheckInstalled(WorldRuntime& runtime, WorldActionDispatchPolicy policy,
    u64 default_version = 2, bool historical = true) {
    WorldMigrationCapture capture;
    if (runtime.CaptureMigrationBoundary(&capture) != ErrorCode::SUCCESS) return false;
    const WorldRuntimeDispatchPolicy expected{1, policy};
    const auto actual_default = capture.DefaultRule(kRule);
    const auto actual_entry = capture.FindRule(kRule, Source(default_version));
    const auto historical_entry = capture.FindRule(kRule, Source(1));
    const bool distinct_history = historical && default_version != 1;
    return runtime.GetDispatchPolicy() == expected && capture.DispatchPolicy() == expected &&
        runtime.GetCatalogLimits() == WorldRuntimeCatalogLimits{} && capture.DefaultRuleCount() == 1 &&
        capture.RuleEntryCount() == (distinct_history ? 2u : 1u) && actual_default && actual_entry &&
        actual_default->source == actual_entry->source && CheckDefinition(*actual_default, default_version) &&
        CheckDefinition(*actual_entry, default_version) &&
        (distinct_history ? historical_entry && CheckDefinition(*historical_entry, 1) :
            (default_version == 1 ? historical_entry.has_value() : !historical_entry));
}

inline i64 Field(const WorldCheckpoint& checkpoint, u32 field) {
    return std::get<i64>(checkpoint.entities.at({1}).fields.at(field).StorageValue());
}

} // namespace worldloom::tests::runtime_catalog
