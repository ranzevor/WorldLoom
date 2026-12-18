#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/observability/time_travel_fork_tree.hpp>
#include <worldloom/observability/three_way_merge.hpp>

#include <cassert>
#include <iostream>

using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::kernel;
using namespace worldloom::observability;

namespace {

void TestObservabilityForkBudgetAndPrune() {
    std::cout << "[Test 1] Running TestObservabilityForkBudgetAndPrune...\n";

    WorldBranchForkTree tree;
    WorldRuntime r1(WorldAddress{9, 1});
    assert(tree.InitTrunk(r1) == ErrorCode::SUCCESS);
    assert(tree.ForkBranch(r1, 2, 100) == ErrorCode::SUCCESS);

    WorldCheckpoint r2_cp;
    assert(r1.ExportCheckpointForBranch(WorldAddress{9, 2}, &r2_cp) == ErrorCode::SUCCESS);
    WorldRuntime r2(WorldAddress{9, 2});
    assert(r2.RestoreCheckpoint(r2_cp) == ErrorCode::SUCCESS);
    assert(r2.AdvanceTime(50) == ErrorCode::SUCCESS);
    assert(tree.SyncBranchHead(r2) == ErrorCode::SUCCESS);

    // Exceed time budget 100 -> freezes branch
    assert(r2.AdvanceTime(130) == ErrorCode::SUCCESS);
    assert(tree.SyncBranchHead(r2) == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED);
    assert(tree.GetNode(WorldAddress{9, 2})->status == BranchStatus::BRANCH_FROZEN);

    assert(tree.MarkBranchMerged(WorldAddress{9, 2}));
    assert(tree.PruneBranch(WorldAddress{9, 2}));
    assert(tree.ActiveBranchCount() == 1);
}

void TestObservabilityPatchBatchMerge() {
    std::cout << "[Test 2] Running TestObservabilityPatchBatchMerge...\n";

    WorldPatchBatch trunk, branch;
    const PersistentIdentity e1{1}, e2{2}, e3{3};
    assert(trunk.PushAdd(e1, 1, PropertyValue(i64{10})));
    assert(trunk.PushSet(e2, 1, PropertyValue(50.0)));
    assert(branch.PushAdd(e1, 1, PropertyValue(i64{5})));
    assert(branch.PushSet(e3, 1, PropertyValue(true)));

    const auto clean = ThreeWaySemanticMerger::MergePatchBatches(trunk, branch);
    assert(clean.status == SemanticMergeStatus::SUCCESS && clean.merged_batch.Size() == 3);
    assert(std::get<i64>(clean.merged_batch.Patches()[0].value.StorageValue()) == 15);

    WorldPatchBatch conflict_branch;
    assert(conflict_branch.PushSet(e2, 1, PropertyValue(99.0)));
    const auto conflicted = ThreeWaySemanticMerger::MergePatchBatches(trunk, conflict_branch);
    assert(conflicted.status == SemanticMergeStatus::CONFLICT && conflicted.hard_conflict_count == 1);
}

} // namespace

int main() {
    TestObservabilityForkBudgetAndPrune();
    TestObservabilityPatchBatchMerge();
    std::cout << "ALL OBSERVABILITY TIME-TRAVEL MERGE TESTS PASSED!\n";
    return 0;
}
