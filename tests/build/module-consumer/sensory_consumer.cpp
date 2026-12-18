#include <worldloom/sensory/multisensory_pipeline.hpp>
#include "consumer_checks.hpp"
#include <cmath>
using namespace worldloom::core;
using namespace worldloom::sensory;
int main() {
    try {
        CHECK(std::fabs(ComputeNoisyORMultimodalFusion(0.7f, 0.5f, 0.0f, 0.0f) - 0.82f) < 0.00001f);
        CHECK(ComputeNoisyORMultimodalFusion(0, 0, 0, 0) == 0.0f &&
              ComputeNoisyORMultimodalFusion(1, 0, 0, 0) == 1.0f);
        HysteresisTracker tracker;
        float confidence = 0.0f;
        float3 perceived{};
        const worldloom::kernel::PersistentIdentity target{3};
        CHECK(tracker.UpdateTarget(target, 0.3f, {1, 2, 0}, {0, 0, 0}, 0.016f, confidence, perceived) == TrackingState::UNSEEN);
        CHECK(tracker.UpdateTarget(target, 0.5f, {1, 2, 0}, {0, 0, 0}, 0.016f, confidence, perceived) == TrackingState::ACTIVE_TRACKING);
        CHECK(tracker.UpdateTarget(target, 0.05f, {1, 2, 0}, {0, 0, 0}, 0.016f, confidence, perceived) == TrackingState::GHOST_LOST);
        for (unsigned i = 0; i < 95; ++i) {
            (void)tracker.UpdateTarget(target, 0.0f, {1, 2, 0}, {0, 0, 0}, 0.016f, confidence, perceived);
        }
        CHECK(tracker.UpdateTarget(target, 0.0f, {1, 2, 0}, {0, 0, 0}, 0.016f, confidence, perceived) == TrackingState::UNSEEN);
        tracker.Clear();
        CHECK(tracker.UpdateTarget(target, 0.5f, {5, 6, 0}, {0, 0, 0}, 0.016f, confidence, perceived) == TrackingState::ACTIVE_TRACKING &&
              perceived.x == 5.0f);
        return consumer::Finish();
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
