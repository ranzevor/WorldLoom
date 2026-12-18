#include <worldloom/kernel/world_runtime.hpp>

#include <cstdio>
#include <memory>

namespace {
using namespace worldloom::kernel;

RuleDefinition Rule(u64 version) {
    RuleDefinition rule;
    rule.source = {"consumer-rule", version, 1000 + version};
    rule.evaluator = [version](const ActionSnapshot& view) {
        ActionEvaluation effect;
        effect.state = view.request.requested_state == ActionState::PROPOSED ?
            ActionState::COMPLETED : view.request.requested_state;
        effect.mutations = {{view.request.actor, 2, MutationOp::ADD,
            PropertyValue(version == 1 ? i64{1} : i64{10})}};
        if (!view.request.action_id && view.request.requested_state != ActionState::PROPOSED)
            effect.reservation_mutations = {{view.request.actor, 1, MutationOp::ADD,
                PropertyValue(version == 1 ? i64{-3} : i64{-7})}};
        return effect;
    };
    return rule;
}

bool Fields(const WorldRuntime& owner, i64 resource, i64 effect) {
    return owner.ReadField({1}, 1) == PropertyValue(resource) &&
        owner.ReadField({1}, 2) == PropertyValue(effect);
}
}

int main() {
    WorldRuntime runtime({7, 3});
    const auto checkpoint = runtime.ExportCheckpoint();
    if (WorldRuntime::CheckCheckpoint(checkpoint) != ErrorCode::SUCCESS) return 1;
    std::unique_ptr<WorldRuntime> legacy;
    if (WorldRuntime::CreateFromCheckpoint(checkpoint, {}, &legacy) !=
        ErrorCode::ERR_WORLD_CHECKPOINT_VERSION) return 2;

    RelationOptions options;
    options.limits.source = {"consumer-capacity", 1, 901};
    auto source = std::make_unique<WorldRuntime>(WorldAddress{77, 1}, 4, 0, 2, 3, options);
    if (source->RegisterRuleSet(11, Rule(1)) != ErrorCode::SUCCESS ||
        !source->CreateEntity({1}, {{1, PropertyValue(i64{100})}, {2, PropertyValue(i64{0})}}).Succeeded()) return 3;
    ActionRequest request;
    request.address = source->GetAddress(); request.actor = {1}; request.rule_id = 11;
    request.request_id = 101; request.requested_state = ActionState::PREPARED;
    const auto started = source->StartLongAction(request);
    if (!started.Succeeded() || !Fields(*source, 97, 1)) return 4;
    const auto captured = source->ExportCheckpoint();
    const auto original = captured;
    WorldRuntimeCatalogInstallation catalog;
    catalog.installation.address = captured.address;
    catalog.installation.time_domain = captured.time_domain;
    catalog.installation.definition_version = captured.definition_version;
    catalog.installation.time_domain_version = captured.time_domain_version;
    catalog.installation.profile = captured.profile;
    catalog.installation.relations = options;
    catalog.installation.rules.emplace(11, Rule(2));
    catalog.historical.push_back({11, Rule(1)});
    catalog.dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
    const auto limits = catalog.limits;
    std::unique_ptr<WorldRuntime> restored;
    if (WorldRuntime::CreateFromCheckpointWithCatalog(captured, catalog, &restored) !=
        ErrorCode::SUCCESS || !restored || captured != original) return 5;
    catalog = {};
    source.reset();
    if (restored->GetDispatchPolicy().value != WorldActionDispatchPolicy::EXACT_ACTION ||
        restored->GetCatalogLimits() != limits || restored->ExportCheckpoint() != captured) return 6;
    WorldForkSeed seed;
    WorldMigrationCapture captured_rules;
    if (restored->CaptureForkSeed(&seed) != ErrorCode::SUCCESS ||
        restored->CaptureMigrationBoundary(&captured_rules) != ErrorCode::SUCCESS) return 13;
    if (!restored->AdvanceLongAction(started.action_id, ActionState::RUNNING, 1, 102).Succeeded() ||
        !Fields(*restored, 97, 2)) return 7;
    const auto finished = restored->AdvanceLongAction(started.action_id, ActionState::COMPLETED, 2, 103);
    if (!finished.Succeeded() || finished.rule_source != Rule(1).source || !Fields(*restored, 97, 3)) return 8;
    const auto terminal = restored->ExportCheckpoint();
    if (restored->AdvanceLongAction(started.action_id, ActionState::COMPLETED, 2, 103) != finished ||
        restored->ExportCheckpoint() != terminal) return 9;
    request.request_id = 104; request.requested_state = ActionState::PROPOSED;
    const auto submitted = restored->SubmitAction(request);
    if (!submitted.Succeeded() || submitted.rule_source != Rule(2).source || !Fields(*restored, 97, 13)) return 10;
    request.request_id = 105; request.requested_state = ActionState::PREPARED;
    const auto current = restored->StartLongAction(request);
    if (!current.Succeeded() || current.rule_source != Rule(2).source || !Fields(*restored, 90, 23)) return 11;
    const auto cancelled = restored->AdvanceLongAction(current.action_id, ActionState::CANCELLED, 3, 106);
    if (!cancelled.Succeeded() || cancelled.rule_source != Rule(2).source || !Fields(*restored, 97, 33)) return 12;
    const auto parent = restored->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> branch;
    if (restored->CloneForBranch({77, 2}, seed, &branch) != ErrorCode::SUCCESS ||
        !Fields(*branch, 97, 1) || branch->GetDispatchPolicy().value != WorldActionDispatchPolicy::EXACT_ACTION ||
        branch->GetCatalogLimits() != limits || !restored->MatchesAdoptionBoundary(parent) || *seed.View() != captured) return 14;
    WorldMigrationCapture branch_rules;
    const auto source_default = captured_rules.DefaultRule(11);
    const auto source_old = captured_rules.FindRule(11, Rule(1).source);
    if (branch->CaptureMigrationBoundary(&branch_rules) != ErrorCode::SUCCESS ||
        !source_default || !source_old) return 15;
    const auto branch_default = branch_rules.DefaultRule(11);
    const auto branch_old = branch_rules.FindRule(11, Rule(1).source);
    if (!branch_default || !branch_old || branch_default->source != source_default->source ||
        branch_old->source != source_old->source) return 15;
    const auto child_before = branch->ExportCheckpoint();
    auto replay = seed.View()->receipts.at(101).request;
    replay.address = branch->GetAddress();
    const auto cached = branch->StartLongAction(replay);
    if (cached != captured.receipts.at(101).receipt || branch->ExportCheckpoint() != child_before) return 16;
    restored.reset();
    const auto continued = branch->AdvanceLongAction(started.action_id, ActionState::RUNNING, 1, 202);
    if (!continued.Succeeded() || continued.rule_source != Rule(1).source || !Fields(*branch, 97, 2) ||
        branch->ExportCheckpoint().receipts.at(101) != child_before.receipts.at(101)) return 17;
    std::puts("world_runtime_consumer: old-v1/new-v2 ownership, reservation, replay, historical seed passed");
    return 0;
}
