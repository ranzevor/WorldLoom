#include <worldloom/sensory/multisensory_pipeline.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::sensory;
using worldloom::kernel::PersistentIdentity;

namespace {

void TestMultimodalNoisyORFusion() {
    std::cout << "[Test 1] Running TestMultimodalNoisyORFusion...\n";
    assert(std::abs(ComputeNoisyORMultimodalFusion(0.70f, 0.50f, 0.0f, 0.0f) - 0.8200f) < 1e-4f);
    assert(std::abs(ComputeNoisyORMultimodalFusion(0.80f, 0.60f, 0.40f, 0.90f) - 0.99168f) < 1e-4f);
}

void TestHysteresisFSMAndPipeline() {
    std::cout << "[Test 2] Running TestHysteresisFSMAndPipeline...\n";
    HysteresisTracker tracker;
    const PersistentIdentity observer{10};
    const PersistentIdentity enemy{101};

    f32 smoothed = 0.0f;
    float3 perceived{};
    assert(tracker.UpdateTarget(enemy, 0.30f, {10, 0, 0}, {1, 0, 0}, 0.016f, smoothed, perceived) == TrackingState::UNSEEN);
    assert(tracker.UpdateTarget(enemy, 0.50f, {10, 0, 0}, {1, 0, 0}, 0.016f, smoothed, perceived) == TrackingState::ACTIVE_TRACKING);
    assert(tracker.UpdateTarget(enemy, 0.20f, {10.1f, 0, 0}, {1, 0, 0}, 0.016f, smoothed, perceived) == TrackingState::ACTIVE_TRACKING);
    assert(tracker.UpdateTarget(enemy, 0.05f, {10.2f, 0, 0}, {2, 0, 0}, 0.016f, smoothed, perceived) == TrackingState::GHOST_LOST);

    for (int i = 0; i < 100; ++i) {
        static_cast<void>(tracker.UpdateTarget(enemy, 0.0f, {11, 0, 0}, {0, 0, 0}, 0.02f, smoothed, perceived));
    }
    assert(tracker.UpdateTarget(enemy, 0.0f, {11, 0, 0}, {0, 0, 0}, 0.02f, smoothed, perceived) == TrackingState::UNSEEN);

    SensoryObservationRing<WorldObservationRecord> ring(16);
    MultisensoryPipelineProcessor proc(8);
    const std::vector<MultimodalStimulusInput> stimuli{
        {PersistentIdentity{201}, 0.8f, 0.5f, 0.0f, 0.0f, {5, 0, 0}, {0, 0, 0}, 0.9f, 0.5f, true, 5001},
        {PersistentIdentity{202}, 0.4f, 0.0f, 0.0f, 0.0f, {25, 0, 0}, {0, 0, 0}, 0.1f, 0.2f, true, 5002}
    };
    const usize pushed = proc.ProcessAgentPerceptions(observer, {0, 0, 0}, 0.0f, stimuli, tracker, ring, 0.016f, 100);
    assert(pushed == 2);

    WorldObservationRecord first{};
    assert(ring.Pop(first) && first.target == PersistentIdentity{201} && first.observer == observer);
}

} // namespace

int main() {
    TestMultimodalNoisyORFusion();
    TestHysteresisFSMAndPipeline();
    std::cout << "ALL MULTISENSORY PIPELINE TESTS PASSED!\n";
    return 0;
}
