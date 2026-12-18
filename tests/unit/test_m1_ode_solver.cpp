#include <worldloom/core/types.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

using namespace worldloom;
using namespace worldloom::kernel;

namespace {

void TestRk4ExponentialAccuracy() {
    std::cout << "[Test 1] Running TestRk4ExponentialAccuracy...\n";

    // dy/dt = -0.5 * y => y(t) = y0 * exp(-0.5 * t)
    const OdeDerivativeFn decay = [](f64 /*t*/, std::span<const f64> y, std::span<const f64>, std::span<f64> dy) {
        dy[0] = -0.5 * y[0];
    };
    const std::vector<f64> y0{10.0};
    std::vector<f64> y1;
    assert(GenericRK4Solver::Integrate(0.0, 2.0, 0.1, y0, {}, decay, y1));
    const f64 exact = 10.0 * std::exp(-1.0);
    assert(std::abs(y1[0] - exact) < 1e-6);

    // Reject non-finite inputs while preserving y1
    const std::vector<f64> bad{std::numeric_limits<f64>::quiet_NaN()};
    assert(!GenericRK4Solver::StepRK4(0.0, bad, {}, 0.1, decay, y1));
    assert(std::abs(y1[0] - exact) < 1e-6);

    std::cout << "  -> Passed TestRk4ExponentialAccuracy.\n";
}

void TestEcologyOrbitAndDisasterClamping() {
    std::cout << "[Test 2] Running TestEcologyOrbitAndDisasterClamping...\n";

    std::vector<f64> y{100.0, 100.0, 20.0, 200.0};
    const std::vector<f64> env{20.0, 1.0, 1.0};
    const std::vector<OdeVariableBound> bounds(4, OdeVariableBound{true, 0.0, false, 0.0});

    f64 min_prey = y[1], max_prey = y[1], min_pred = y[2], max_pred = y[2];
    for (int step = 0; step < 200; ++step) {
        assert(GenericRK4Solver::StepRK4(static_cast<f64>(step) * 0.5, y, env, 0.5, EcologyOdePreset::Evaluate, y, bounds));
        assert(std::isfinite(y[1]) && std::isfinite(y[2]) && y[1] >= 0.0 && y[2] >= 0.0);
        min_prey = std::min(min_prey, y[1]);
        max_prey = std::max(max_prey, y[1]);
        min_pred = std::min(min_pred, y[2]);
        max_pred = std::max(max_pred, y[2]);
    }
    assert(max_prey > min_prey && max_pred > min_pred);

    std::vector<f64> extreme{10.0, 5.0, 2.0, 1.0};
    const std::vector<f64> extreme_env{60.0, 0.0, 1.5};
    for (int step = 0; step < 50; ++step) {
        assert(GenericRK4Solver::StepRK4(0.0, extreme, extreme_env, 10.0, EcologyOdePreset::Evaluate, extreme, bounds));
        for (const f64 v : extreme) {
            assert(std::isfinite(v) && v >= 0.0);
        }
    }

    std::cout << "  -> Passed TestEcologyOrbitAndDisasterClamping.\n";
}

void TestWorldOdeBindingSnapshot() {
    std::cout << "[Test 3] Running TestWorldOdeBindingSnapshot...\n";

    const PersistentIdentity eco{10}, env_ent{11};
    WorldSnapshot snap{};
    snap.time = 100;
    snap.entities.emplace(eco, EntityState{eco, {
        {1, PropertyValue(120.0)},
        {2, PropertyValue(80.0)},
        {3, PropertyValue(15.0)},
        {4, PropertyValue(150.0)}
    }});
    snap.entities.emplace(env_ent, EntityState{env_ent, {
        {10, PropertyValue(22.0)},
        {11, PropertyValue(1.2)},
        {12, PropertyValue(1.0)}
    }});

    WorldOdeBinding binding;
    const OdeVariableBound non_neg{true, 0.0, false, 0.0};
    binding.AddStateField(eco, 1, non_neg);
    binding.AddStateField(eco, 2, non_neg);
    binding.AddStateField(eco, 3, non_neg);
    binding.AddStateField(eco, 4, non_neg);
    binding.AddEnvField(env_ent, 10, 20.0);
    binding.AddEnvField(env_ent, 11, 1.0);
    binding.AddEnvField(env_ent, 12, 1.0);

    std::vector<StateMutation> muts;
    assert(binding.StepSnapshot(snap, 2.0, EcologyOdePreset::Evaluate, muts, 0.5));
    assert(muts.size() == 4);
    for (const auto& m : muts) {
        assert(m.entity == eco && m.operation == MutationOp::SET);
        assert(std::get<f64>(m.value.StorageValue()) >= 0.0);
    }

    std::cout << "  -> Passed TestWorldOdeBindingSnapshot.\n";
}

void Test4096RegionsBenchmark() {
    std::cout << "[Test 4] Running Test4096RegionsBenchmark...\n";

    std::vector<std::vector<f64>> states(4096, {100.0, 100.0, 20.0, 200.0});
    const std::vector<f64> env{20.0, 1.0, 1.0};
    const std::vector<OdeVariableBound> bounds(4, OdeVariableBound{true, 0.0, false, 0.0});

    const auto start = std::chrono::high_resolution_clock::now();
    for (auto& y : states) {
        assert(GenericRK4Solver::StepRK4(0.0, y, env, 1.0, EcologyOdePreset::Evaluate, y, bounds));
    }
    const auto end = std::chrono::high_resolution_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(end - start).count();
    std::cout << "  -> 4,096 4D RK4 steps completed in " << ms << " ms.\n";
    WORLDLOOM_CHECK_PERFORMANCE(ms <= 25.0);
}

} // namespace

int main() {
    TestRk4ExponentialAccuracy();
    TestEcologyOrbitAndDisasterClamping();
    TestWorldOdeBindingSnapshot();
    Test4096RegionsBenchmark();
    std::cout << "ALL GENERIC ODE SOLVER TESTS PASSED!\n";
    return 0;
}
