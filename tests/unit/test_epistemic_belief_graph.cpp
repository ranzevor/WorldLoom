#include <worldloom/narrative/epistemic_belief_graph.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace worldloom::core;
using namespace worldloom::narrative;
using worldloom::kernel::PersistentIdentity;
using worldloom::kernel::PropertyValue;

namespace {

void TestNoisyOrAndDecay() {
    std::cout << "[Test 1] Running TestNoisyOrAndDecay...\n";
    assert(std::abs(FuseBeliefEvidence(0.40f, 0.70f, 1.0f) - 0.82f) < 1e-4f);
    assert(std::abs(FuseBeliefEvidence(0.40f, 0.70f, 0.50f) - 0.61f) < 1e-4f);

    EpistemicBeliefRecord rec{};
    rec.confidence = 0.80f;
    rec.decay_lambda = 0.05f;
    rec.last_observed_time = 1000;
    const f32 decayed = ComputeDecayedConfidence(rec, 1060, 1.0 / 60.0);
    assert(std::abs(decayed - 0.761f) < 0.01f);
}

void TestFactDebunkingAndJsonRoundTrip() {
    std::cout << "[Test 2] Running TestFactDebunkingAndJsonRoundTrip...\n";

    EpistemicBeliefStore store(32);
    const PersistentIdentity camp{100}, scout{200};
    assert(store.FuseObservation(camp, 1, PropertyValue(true), 0.80f, 1.0f, 1000, 1.0, scout, 0, false));
    assert(store.FuseObservation(scout, 2, PropertyValue(std::string("friendly")), 0.65f, 0.8f, 1010, 1.0, scout, 55, false));

    store.ExecuteFactDebunking(camp, 1, PropertyValue(false), 888, 1100);
    const auto* updated = store.FindBelief(camp, 1);
    assert(updated != nullptr && updated->is_direct_observation &&
           !updated->is_debunked &&
           std::get<bool>(updated->claim_value.StorageValue()) == false &&
           updated->confidence == 1.0f && updated->source_fact_id == 888);

    const std::string json = store.SerializeToJson();
    EpistemicBeliefStore restored;
    assert(restored.DeserializeFromJson(json));
    assert(restored.Size() == 2);
    const auto* r1 = restored.FindBelief(camp, 1);
    assert(r1 != nullptr && std::get<bool>(r1->claim_value.StorageValue()) == false && r1->source_fact_id == 888);
    const auto* r2 = restored.FindBelief(scout, 2);
    assert(r2 != nullptr && std::get<std::string>(r2->claim_value.StorageValue()) == "friendly");

    std::cout << "  -> Passed TestFactDebunkingAndJsonRoundTrip.\n";
}

} // namespace

int main() {
    TestNoisyOrAndDecay();
    TestFactDebunkingAndJsonRoundTrip();
    std::cout << "ALL EPISTEMIC BELIEF STORE TESTS PASSED!\n";
    return 0;
}
