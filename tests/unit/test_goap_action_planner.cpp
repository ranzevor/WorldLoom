#include <worldloom/narrative/goap_action_planner.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::narrative;
using namespace worldloom::kernel;

namespace {

void TestDynamicForagingAndMultiTypeConditions() {
    std::cout << "[Test 1] Running TestDynamicForagingAndMultiTypeConditions...\n";

    constexpr u64 kHungry = 1;
    constexpr u64 kAtSource = 2;
    constexpr u64 kFoodCount = 3;

    const std::vector<GoapActionDef> actions{
        GoapActionDef{
            101, "eat_berry",
            {{kFoodCount, GoapCompareOp::GE, PropertyValue(i64{1})}},
            {{kHungry, MutationOp::SET, PropertyValue(false)},
             {kFoodCount, MutationOp::ADD, PropertyValue(i64{-1})}},
            1.0f, 1, PersistentIdentity{1}
        },
        GoapActionDef{
            102, "pick_berry",
            {{kAtSource, GoapCompareOp::EQ, PropertyValue(true)}},
            {{kFoodCount, MutationOp::ADD, PropertyValue(i64{1})}},
            2.0f, 1, PersistentIdentity{1}
        },
        GoapActionDef{
            103, "walk_to_bush",
            {},
            {{kAtSource, MutationOp::SET, PropertyValue(true)}},
            3.0f, 1, PersistentIdentity{1}
        }
    };

    const GoapState init{
        {kHungry, PropertyValue(true)},
        {kAtSource, PropertyValue(false)},
        {kFoodCount, PropertyValue(i64{0})}
    };
    const std::vector<GoapCondition> goals{
        {kHungry, GoapCompareOp::EQ, PropertyValue(false)}
    };

    const auto res = DynamicGoapPlanner::Plan(init, goals, actions);
    assert(res.success && res.steps.size() == 3);
    assert(res.steps[0].action_id == 103);
    assert(res.steps[1].action_id == 102);
    assert(res.steps[2].action_id == 101);
    assert(std::abs(res.total_cost - 6.0f) < 1e-4f);

    // Unreachable goal returns clean error
    const std::vector<GoapCondition> impossible{
        {999, GoapCompareOp::EQ, PropertyValue(std::string("artifact"))}
    };
    const auto fail = DynamicGoapPlanner::Plan(init, impossible, actions, 64);
    assert(!fail.success && fail.error_code == ErrorCode::ERR_GOAP_NO_VALID_PLAN);

    std::cout << "  -> Passed TestDynamicForagingAndMultiTypeConditions.\n";
}

void TestSnapshotBindingPlan() {
    std::cout << "[Test 2] Running TestSnapshotBindingPlan...\n";
    WorldRuntime rt(WorldAddress{1, 1});
    const PersistentIdentity npc{10};
    assert(rt.CreateEntity(npc).Succeeded());
    assert(rt.RegisterRule(1, [](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({PersistentIdentity{10}, 10, MutationOp::SET, PropertyValue(i64{25})});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(rt.SubmitAction(ActionRequest{WorldAddress{1, 1}, npc, npc, 1}).Succeeded());

    const u32 fields[] = {10};
    const auto state = DynamicGoapPlanner::BuildGoapStateFromSnapshot(rt.Snapshot(), npc, fields);
    assert(std::get<i64>(state.at(10).StorageValue()) == 25);

    const std::vector<GoapActionDef> actions{
        {1, "gather_wood", {}, {{10, MutationOp::ADD, PropertyValue(i64{30})}}, 1.5f, 1, npc}
    };
    const std::vector<GoapCondition> goals{
        {10, GoapCompareOp::GE, PropertyValue(i64{80})}
    };
    const auto res = DynamicGoapPlanner::Plan(state, goals, actions);
    assert(res.success && res.steps.size() == 2);
}

} // namespace

int main() {
    TestDynamicForagingAndMultiTypeConditions();
    TestSnapshotBindingPlan();
    std::cout << "ALL DYNAMIC GOAP PLANNER TESTS PASSED!\n";
    return 0;
}
