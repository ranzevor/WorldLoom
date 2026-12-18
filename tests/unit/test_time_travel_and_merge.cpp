#include <worldloom/persistence/time_travel_fork_tree.hpp>
#include <worldloom/persistence/three_way_merge.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <cassert>
#include <iostream>
#include <vector>

using namespace worldloom;
using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::persistence;

namespace {

void TestForkIsolationAndAncestry() {
    std::cout << "[Test 1] Running TestForkIsolationAndAncestry...\n";

    WorldRuntime trunk(WorldAddress{1, 1});
    const PersistentIdentity hero{50};
    assert(trunk.CreateEntity(hero).Succeeded());
    assert(trunk.RegisterRule(1, [hero](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({hero, 1, MutationOp::SET, PropertyValue(100.0)});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(trunk.SubmitAction(ActionRequest{WorldAddress{1, 1}, hero, hero, 1}).Succeeded());
    assert(trunk.AdvanceTime(1000) == ErrorCode::SUCCESS);

    WorldBranchForkTree tree;
    assert(tree.InitTrunk(trunk) == ErrorCode::SUCCESS);
    assert(tree.ForkBranch(trunk, 2, 3600) == ErrorCode::SUCCESS);

    WorldCheckpoint branch1_cp;
    assert(trunk.ExportCheckpointForBranch(WorldAddress{1, 2}, &branch1_cp) == ErrorCode::SUCCESS);
    WorldRuntime branch1(WorldAddress{1, 2});
    assert(branch1.RestoreCheckpoint(branch1_cp) == ErrorCode::SUCCESS);
    assert(branch1.RegisterRule(2, [hero](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({hero, 1, MutationOp::SET, PropertyValue(45.0)});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(branch1.SubmitAction(ActionRequest{WorldAddress{1, 2}, hero, hero, 2}).Succeeded());
    assert(branch1.AdvanceTime(1500) == ErrorCode::SUCCESS);
    assert(tree.SyncBranchHead(branch1) == ErrorCode::SUCCESS);

    // Trunk remains completely untouched at 100.0 while branch1 updated to 45.0
    assert(std::get<f64>(trunk.ReadField(hero, 1)->StorageValue()) == 100.0);
    assert(std::get<f64>(branch1.ReadField(hero, 1)->StorageValue()) == 45.0);
    assert(tree.GetNode(WorldAddress{1, 2})->dirty_entity_count == 1);

    // Nested branch & LCA lookup
    assert(tree.ForkBranch(branch1, 3, 1000) == ErrorCode::SUCCESS);
    const auto lca = tree.FindLowestCommonAncestor(WorldAddress{1, 1}, WorldAddress{1, 3});
    assert(lca.has_value() && *lca == (WorldAddress{1, 1}));
}

void TestWorldCheckpointThreeWayMerge() {
    std::cout << "[Test 2] Running TestWorldCheckpointThreeWayMerge...\n";

    WorldRuntime base_rt(WorldAddress{1, 1});
    const PersistentIdentity e1{1}, e2{2};
    assert(base_rt.CreateEntity(e1).Succeeded());
    assert(base_rt.CreateEntity(e2).Succeeded());
    assert(base_rt.RegisterRule(1, [&](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({e1, 1, MutationOp::SET, PropertyValue(i64{100})});
        ev.mutations.push_back({e2, 2, MutationOp::SET, PropertyValue(10.0)});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(base_rt.SubmitAction(ActionRequest{WorldAddress{1, 1}, e1, e1, 1}).Succeeded());
    const auto base_cp = base_rt.ExportCheckpoint();

    // Trunk adds +20 to e1.1 (monoid field); Branch adds +5 to e1.1 and edits disjoint e2.2
    WorldRuntime trunk_rt(WorldAddress{1, 1});
    assert(trunk_rt.RestoreCheckpoint(base_cp) == ErrorCode::SUCCESS);
    assert(trunk_rt.RegisterRule(2, [&](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({e1, 1, MutationOp::SET, PropertyValue(i64{120})});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(trunk_rt.SubmitAction(ActionRequest{WorldAddress{1, 1}, e1, e1, 2}).Succeeded());

    WorldCheckpoint branch_cp;
    assert(base_rt.ExportCheckpointForBranch(WorldAddress{1, 2}, &branch_cp) == ErrorCode::SUCCESS);
    WorldRuntime branch_rt(WorldAddress{1, 2});
    assert(branch_rt.RestoreCheckpoint(branch_cp) == ErrorCode::SUCCESS);
    assert(branch_rt.RegisterRule(3, [&](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({e1, 1, MutationOp::SET, PropertyValue(i64{105})});
        ev.mutations.push_back({e2, 2, MutationOp::SET, PropertyValue(25.0)});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(branch_rt.SubmitAction(ActionRequest{WorldAddress{1, 2}, e2, e2, 3}).Succeeded());

    WorldMergeOptions opts;
    opts.monoid_add_fields.insert(1);
    const auto merged = WorldThreeWayMerger::MergeCheckpoints(
        base_cp, trunk_rt.ExportCheckpoint(), branch_rt.ExportCheckpoint(), opts);
    assert(merged.status == SemanticMergeStatus::SUCCESS && merged.merged_checkpoint.has_value());
    assert(std::get<i64>(merged.merged_checkpoint->entities.at(e1).fields.at(1).StorageValue()) == 125);
    assert(std::get<f64>(merged.merged_checkpoint->entities.at(e2).fields.at(2).StorageValue()) == 25.0);

    // Divergent edit on non-monoid field triggers conflict
    const auto conflict_res = WorldThreeWayMerger::MergeCheckpoints(
        base_cp, trunk_rt.ExportCheckpoint(), branch_rt.ExportCheckpoint(), WorldMergeOptions{});
    assert(conflict_res.status == SemanticMergeStatus::CONFLICT && !conflict_res.conflicts.empty());
}

} // namespace

int main() {
    TestForkIsolationAndAncestry();
    TestWorldCheckpointThreeWayMerge();
    std::cout << "ALL PERSISTENCE TIME-TRAVEL & 3-WAY MERGE TESTS PASSED!\n";
    return 0;
}
