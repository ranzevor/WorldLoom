#include <worldloom/narrative/agent_drives_homeostasis.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <iostream>
#include <map>

using namespace worldloom::core;
using namespace worldloom::narrative;
using namespace worldloom::kernel;

namespace {

void TestConfigurableDrivesPreemptionAndHomeostasis() {
    std::cout << "[Test 1] Running TestConfigurableDrivesPreemptionAndHomeostasis...\n";

    ConfigurableDrivesModel model;
    model.AddChannel(DriveChannelDef{1, 101, 10, "hunger", 0.0f, 100.0f, 0.2f, 0.0f, 65.0f, 0.15f, 1.0f, 80.0f, 2});
    model.AddChannel(DriveChannelDef{2, 102, 11, "safety", 0.0f, 100.0f, 0.0f, 0.1f, 60.0f, 0.20f, 1.2f, 80.0f, 1});
    model.AddChannel(DriveChannelDef{3, 103, 12, "curiosity", 0.0f, 100.0f, 0.05f, 0.0f, 70.0f, 0.12f, 0.7f, 101.0f, 9});

    AgentDrivesState st{};
    st.values[1] = 95.0f;
    st.values[2] = 20.0f;
    assert(model.ArbitrateTopGoal(st, 999) == 101 && st.is_preempted);

    // Lower preemption_tier (1) wins over tier (2) when safety spikes
    st.values[2] = 85.0f;
    assert(model.ArbitrateTopGoal(st, 999) == 102 && st.is_preempted);

    // StepHomeostasis increases hunger over time without stimuli and heals safety via decay
    model.StepHomeostasis(st, {}, 10.0, 200);
    assert(st.values[1] > 95.0f && st.values[2] < 85.0f && st.last_updated_time == 200);

    // All drives relaxed -> falls back to idle goal
    st.values[1] = 5.0f;
    st.values[2] = 5.0f;
    st.values[3] = 5.0f;
    assert(model.ArbitrateTopGoal(st, 999) == 999 && !st.is_preempted);
}

void TestSnapshotRoundTripMutations() {
    std::cout << "[Test 2] Running TestSnapshotRoundTripMutations...\n";

    ConfigurableDrivesModel model;
    model.AddChannel(DriveChannelDef{1, 101, 10, "hunger", 0.0f, 100.0f, 1.0f, 0.0f, 65.0f, 0.15f, 1.0f, 80.0f, 1});

    WorldRuntime rt(WorldAddress{1, 1});
    const PersistentIdentity npc{5};
    assert(rt.CreateEntity(npc).Succeeded());

    AgentDrivesState st{};
    st.values[1] = 62.5f;
    st.current_goal_id = 101;
    const auto muts = model.EmitMutations(npc, st, 20);
    assert(muts.size() == 2);
    assert(rt.RegisterRule(1, [&](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations = muts;
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(rt.SubmitAction(ActionRequest{WorldAddress{1, 1}, npc, npc, 1}).Succeeded());

    const auto loaded = model.ReadFromSnapshot(rt.Snapshot(), npc);
    assert(loaded.values.at(1) == 62.5f);
}

} // namespace

int main() {
    TestConfigurableDrivesPreemptionAndHomeostasis();
    TestSnapshotRoundTripMutations();
    std::cout << "ALL CONFIGURABLE DRIVES TESTS PASSED!\n";
    return 0;
}
