#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <array>
#include <cassert>
#include <iostream>
#include <string>

using namespace worldloom::core;
using namespace worldloom::kernel;

namespace {

void TestScheduledHistoryKeepsRequestsAndReceipts() {
    WorldRuntime rt({702, 1});
    assert(rt.CreateEntity({1}).Succeeded());
    const auto evaluate = [](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        const auto state = snapshot.request.requested_state;
        result.state = state == ActionState::PROPOSED ? ActionState::COMPLETED : state;
        return result;
    };
    assert(rt.RegisterRule(11, evaluate) == ErrorCode::SUCCESS);
    assert(rt.RegisterRule(12, evaluate) == ErrorCode::SUCCESS);
    const auto request = [&](RuleId rule, u64 key = 0) {
        return ActionRequest{.address = rt.GetAddress(), .actor = {1}, .rule_id = rule, .request_id = key};
    };
    const auto expired = rt.SubmitAction(request(11));
    const auto manual = rt.SubmitAction(request(12));
    const auto keyed = rt.SubmitAction(request(11, 72));
    const auto start = rt.StartLongAction(request(11));
    assert(expired.Succeeded() && manual.Succeeded() && keyed.Succeeded() && start.Succeeded());
    const auto phase = rt.AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 902);
    assert(phase.Succeeded() && rt.AdvanceLongAction(start.action_id, ActionState::COMPLETED, 2).Succeeded());
    const auto recent = rt.SubmitAction(request(11));
    assert(recent.Succeeded());

    const auto before = rt.ExportCheckpoint();
    assert(before.actions.at(start.action_id).request.request_id == 0);
    assert(before.receipts.at(902).receipt == phase);
    WorldRuntime reference(rt.GetAddress());
    assert(reference.RestoreCheckpoint(before) == ErrorCode::SUCCESS);
    const std::array<ActionId, 3> pinned{manual.action_id, keyed.action_id, start.action_id};
    const std::array<RuleId, 1> scheduled{11};
    HistoryCompactionReceipt expected, observed;
    assert(reference.CompactHistoryBefore(recent.revision, pinned, &expected) == ErrorCode::SUCCESS);
    assert(rt.CompactScheduledHistoryBefore(recent.revision, scheduled, &observed) == ErrorCode::SUCCESS);
    const auto after = rt.ExportCheckpoint();
    assert(observed == expected && observed.compacted_actions == 1 && observed.compacted_receipts == 0);
    assert(after == reference.ExportCheckpoint() && !after.actions.contains(expired.action_id));
    assert(WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS);
    assert(rt.SubmitAction(request(11, 72)) == keyed);
    assert(rt.AdvanceLongAction(start.action_id, ActionState::RUNNING, 1, 902) == phase);
    assert(rt.ExportCheckpoint() == after);

    WorldRuntime no_schedule(rt.GetAddress());
    assert(no_schedule.RestoreCheckpoint(before) == ErrorCode::SUCCESS);
    assert(no_schedule.CompactScheduledHistoryBefore(recent.revision, {}, &observed) == ErrorCode::SUCCESS);
    assert(observed.compacted_actions == 0 && no_schedule.ExportCheckpoint().actions == before.actions);
}

void TestManualAndAutoHistoryCompaction() {
    WorldRuntime rt({701, 1}, 1, 0, 1, 1);

    RuleDefinition inc_rule;
    inc_rule.source = {"test.inc", 1, 0x1001ULL};
    inc_rule.evaluator = [](const ActionSnapshot& snap) -> ActionEvaluation {
        ActionEvaluation ev;
        i64 cur = 0;
        if (const auto v = snap.ReadField({1}, 1)) {
            if (const auto* iv = std::get_if<i64>(&v->StorageValue())) cur = *iv;
        }
        ev.mutations.push_back({{1}, 1, MutationOp::SET, PropertyValue(cur + 1)});
        ev.state = ActionState::COMPLETED;
        return ev;
    };
    assert(rt.RegisterRuleSet(1, inc_rule) == ErrorCode::SUCCESS);
    assert(rt.CreateEntity({1}, {{1, PropertyValue(i64{0})}}).Succeeded());

    // Submit 120 actions without auto-compaction
    for (u64 i = 1; i <= 120; ++i) {
        ActionRequest req;
        req.address = rt.GetAddress();
        req.actor = {1};
        req.rule_id = 1;
        req.request_id = i;
        assert(rt.SubmitAction(req).Succeeded());
    }
    const Revision rev_before = rt.GetRevision();
    assert(rev_before >= 121);
    const std::size_t events_before = rt.GetEventsAfter(0).size();
    assert(events_before >= 120u);

    // Compact history before rev_before - 20
    HistoryCompactionReceipt rec;
    const Revision floor_target = rev_before - 20;
    assert(rt.CompactHistoryBefore(floor_target, {}, &rec) == ErrorCode::SUCCESS);
    assert(rec.compacted_actions > 0u);
    assert(rec.compacted_events > 0u);
    assert(rt.HistoryFloorRevision() >= floor_target);
    assert(rt.GetRevision() == rev_before); // Monotonic revision never regresses!

    // Entity state remains completely intact after compaction
    const auto snap = rt.Snapshot();
    const auto v1 = snap.ReadField({1}, 1);
    assert(v1 && std::get<i64>(v1->StorageValue()) == 120);

    // Checkpoint roundtrip preserves compacted history floor and live state
    const WorldCheckpoint cp = rt.ExportCheckpoint();
    assert(cp.history_floor_revision == rt.HistoryFloorRevision());
    std::vector<u8> wlc1;
    std::string err;
    assert(WorldCheckpointCodec::Encode(cp, &wlc1, &err) == ErrorCode::SUCCESS);
    WorldCheckpoint dec;
    assert(WorldCheckpointCodec::Decode(wlc1, &dec, &err) == ErrorCode::SUCCESS);
    assert(dec.history_floor_revision == cp.history_floor_revision);

    WorldRuntimeInstallation inst;
    inst.address = cp.address;
    inst.time_domain = cp.time_domain;
    inst.definition_version = cp.definition_version;
    inst.time_domain_version = cp.time_domain_version;
    inst.profile = cp.profile;
    inst.rules[1] = inc_rule;
    std::unique_ptr<WorldRuntime> restored;
    assert(WorldRuntime::CreateFromCheckpoint(dec, inst, &restored, &err) == ErrorCode::SUCCESS && restored);
    assert(restored->HistoryFloorRevision() == cp.history_floor_revision);
    assert(std::get<i64>(restored->Snapshot().ReadField({1}, 1)->StorageValue()) == 120);

    // Auto-compaction policy keeps retained events/actions strictly bounded across 300 more mutations
    WorldHistoryRetentionPolicy pol;
    pol.max_retained_actions = 32;
    pol.max_retained_events = 64;
    pol.min_retained_revisions = 16;
    pol.auto_compact = true;
    restored->SetHistoryRetentionPolicy(pol);
    assert(restored->GetHistoryRetentionPolicy() == pol);

    for (u64 i = 200; i < 500; ++i) {
        ActionRequest req;
        req.address = restored->GetAddress();
        req.actor = {1};
        req.rule_id = 1;
        req.request_id = i;
        assert(restored->SubmitAction(req).Succeeded());
    }
    assert(std::get<i64>(restored->Snapshot().ReadField({1}, 1)->StorageValue()) == 420);
    assert(restored->GetEventsAfter(0).size() <= 96u);
    assert(restored->HistoryFloorRevision() > floor_target);
}

} // namespace

int main() {
    TestScheduledHistoryKeepsRequestsAndReceipts();
    TestManualAndAutoHistoryCompaction();
    std::cout << "test_world_runtime_history_compaction passed\n";
    return 0;
}
