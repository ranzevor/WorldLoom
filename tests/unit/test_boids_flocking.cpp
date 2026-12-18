#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/driver/boids_flocking.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using worldloom::kernel::PersistentIdentity;

namespace {

void TestFlockAlignmentAndVoxelObstacles() {
    std::cout << "[Test 1] Running TestFlockAlignmentAndVoxelObstacles...\n";
    DynamicBoidsFlockingSolver solver;
    std::mt19937 rng(42);
    std::uniform_real_distribution<f32> dist_pos(0.0f, 30.0f);
    std::uniform_real_distribution<f32> dist_vel(-5.0f, 5.0f);

    constexpr usize kCount = 400;
    std::vector<float3> init_v;
    for (usize i = 0; i < kCount; ++i) {
        BoidAgent agent{};
        agent.entity = PersistentIdentity{i + 1};
        agent.pos = {dist_pos(rng), dist_pos(rng), dist_pos(rng)};
        agent.vel = {dist_vel(rng), dist_vel(rng), dist_vel(rng)};
        agent.flock_id = 1;
        assert(solver.AddBoid(agent));
        init_v.push_back(agent.vel);
    }

    auto calc_var = [](std::span<const float3> vs) {
        float3 avg{0, 0, 0};
        for (const auto& v : vs) avg += v;
        avg /= static_cast<f32>(vs.size());
        f32 var = 0.0f;
        for (const auto& v : vs) {
            const float3 d = v - avg;
            var += Dot(d, d);
        }
        return var / static_cast<f32>(vs.size());
    };
    const f32 var_before = calc_var(init_v);

    solver.SetVoxelObstacleSampler([](i32, i32 y, i32) -> VoxelCellInfo {
        return y <= 0 ? VoxelCellInfo{VoxelSolidity::SOLID} : VoxelCellInfo{VoxelSolidity::EMPTY};
    });

    WorldPatchBatch patches;
    for (int f = 0; f < 180; ++f) {
        patches.Clear();
        assert(solver.StepSimulation(1.0f / 60.0f, {50.0f, 20.0f, 50.0f}, f == 179 ? &patches : nullptr));
    }
    assert(patches.Size() == kCount * 6);

    std::vector<float3> final_v;
    for (const auto& b : solver.GetBoids()) final_v.push_back(b.vel);
    const f32 var_after = calc_var(final_v);
    std::cout << "  -> Velocity variance reduced from " << var_before << " to " << var_after << "\n";
    assert(var_after < var_before);
}

void TestDriverWrapperAndSafetyGuards() {
    std::cout << "[Test 2] Running TestDriverWrapperAndSafetyGuards...\n";
    DynamicBoidsFlockingSolver solver;
    assert(!solver.AddBoid(BoidAgent{})); // invalid identity
    assert(solver.AddBoid(BoidAgent{PersistentIdentity{99}, {1, 2, 3}, {1, 0, 0}, 1, 0}));
    assert(!solver.AddBoid(BoidAgent{PersistentIdentity{99}, {1, 2, 3}, {1, 0, 0}, 1, 0})); // duplicate

    BoidsFlockingDriver drv(solver);
    assert(drv.Initialize(WorldDriverInitParams{"simulation.boids_flocking", 100, {}}) == ErrorCode::SUCCESS);
    WorldDriverContext ctx{};
    ctx.delta_time = 0.016;
    const float3 target{10.0f, 2.0f, 3.0f};
    ctx.SetExtension("boids.target", &target);
    WorldPatchBatch out;
    assert(drv.Step(ctx, out) == ErrorCode::SUCCESS);
    assert(out.Size() == 6);
    assert(drv.Shutdown() == ErrorCode::SUCCESS);
}

} // namespace

int main() {
    TestFlockAlignmentAndVoxelObstacles();
    TestDriverWrapperAndSafetyGuards();
    std::cout << "ALL DYNAMIC BOIDS FLOCKING TESTS PASSED!\n";
    return 0;
}
