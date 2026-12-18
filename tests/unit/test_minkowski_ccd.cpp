#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>

using namespace worldloom::core;
using namespace worldloom::driver;

namespace {

void TestFastBulletAntiTunneling() {
    std::cout << "[Test 1] Running TestFastBulletAntiTunneling...\n";

    ColliderShape wall{};
    wall.shape_type = ColliderShapeType::SHAPE_OBB;
    wall.half_extents = {0.05f, 5.0f, 5.0f};
    const float3 wall_pos{1.05f, 0.0f, 0.0f};

    ColliderShape bullet{};
    bullet.shape_type = ColliderShapeType::SHAPE_SPHERE;
    bullet.radius = 0.01f;
    const float3 bullet_pos{0.0f, 0.0f, 0.0f};
    const float3 bullet_vel{200.0f, 0.0f, 0.0f};
    const float dt = 1.0f / 60.0f;

    const GJKResult res = GJKPhysicsSolver::SolveSweptCCD(
        bullet, bullet_pos, bullet_vel,
        wall, wall_pos, float3{0.0f, 0.0f, 0.0f}, dt);
    assert(res.intersecting);
    const float expected_toi = 0.99f / (200.0f * dt);
    assert(std::abs(res.toi - expected_toi) <= 0.01f);
    const float3 impact = bullet_pos + bullet_vel * (dt * res.toi);
    assert(impact.x <= 1.0001f);

    std::cout << "  -> Passed TestFastBulletAntiTunneling.\n";
}

void TestConvexHullAndCapsuleCollision() {
    std::cout << "[Test 2] Running TestConvexHullAndCapsuleCollision...\n";

    ColliderShape cap_a{};
    cap_a.shape_type = ColliderShapeType::SHAPE_CAPSULE;
    cap_a.radius = 0.5f;
    cap_a.half_extents = {0.0f, 0.5f, 0.0f};

    ColliderShape box_b{};
    box_b.shape_type = ColliderShapeType::SHAPE_AABB;
    box_b.half_extents = {0.5f, 0.5f, 0.5f};

    const GJKResult hit = GJKPhysicsSolver::SolveStaticGJK(cap_a, {0.0f, 0.0f, 0.0f}, box_b, {0.8f, 0.0f, 0.0f});
    assert(hit.intersecting);
    const GJKResult miss = GJKPhysicsSolver::SolveStaticGJK(cap_a, {0.0f, 0.0f, 0.0f}, box_b, {1.5f, 0.0f, 0.0f});
    assert(!miss.intersecting);

    ColliderShape hull{};
    hull.shape_type = ColliderShapeType::SHAPE_CONVEX_HULL;
    hull.convex_vertices = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const GJKResult hull_hit = GJKPhysicsSolver::SolveStaticGJK(hull, {0, 0, 0}, box_b, {0.6f, 0.1f, 0.1f});
    assert(hull_hit.intersecting);

    std::cout << "  -> Passed TestConvexHullAndCapsuleCollision.\n";
}

void TestSweptVoxel3DAnd2D() {
    std::cout << "[Test 3] Running TestSweptVoxel3DAnd2D...\n";

    // Floor at y <= 0, step block at x == 2, y == 1
    const VoxelSampler3D sampler3d = [](i32 x, i32 y, i32 /*z*/) -> VoxelCellInfo {
        if (y <= 0) return {VoxelSolidity::SOLID};
        if (x == 2 && y == 1) return {VoxelSolidity::SOLID};
        if (x == 5 && y == 1) return {VoxelSolidity::FLUID};
        return {VoxelSolidity::EMPTY};
    };

    // Gravity drop onto y=1 surface (half_extent y=0.9 -> center ends near y=1.9)
    const auto drop = SweptAABB3D::MoveAndSlide({0.5f, 2.2f, 0.5f}, {0.3f, 0.9f, 0.3f}, {0.0f, -5.0f, 0.0f}, 0.2f, sampler3d);
    assert(drop.on_ground && drop.new_pos.y >= 1.89f);

    // Step-up over 1-block ledge at x == 2
    const auto step = SweptAABB3D::MoveAndSlide({1.4f, 1.91f, 0.5f}, {0.3f, 0.9f, 0.3f}, {2.5f, -0.1f, 0.0f}, 0.4f, sampler3d, 1.1f);
    assert(step.stepped_up && step.new_pos.x > 1.7f && step.new_pos.y >= 2.89f);

    // 2D platform & fluid/climbable support
    const VoxelSampler2D sampler2d = [](i32 x, i32 y) -> VoxelCellInfo {
        if (y <= 0) return {VoxelSolidity::SOLID};
        if (y == 3 && x >= 1 && x <= 4) return {VoxelSolidity::ONE_WAY_PLATFORM};
        if (x == 6 && y >= 1 && y <= 4) return {VoxelSolidity::CLIMBABLE};
        return {VoxelSolidity::EMPTY};
    };
    const auto land_plat = SweptAABB2D::MoveAndSlide({2.5f, 4.85f}, {0.4f, 0.8f}, {0.0f, -4.0f}, 0.2f, sampler2d, false);
    assert(land_plat.on_ground && land_plat.on_platform);
    const auto drop_plat = SweptAABB2D::MoveAndSlide({2.5f, 4.85f}, {0.4f, 0.8f}, {0.0f, -4.0f}, 0.2f, sampler2d, true);
    assert(!drop_plat.on_platform && drop_plat.new_pos.y < land_plat.new_pos.y);

    std::cout << "  -> Passed TestSweptVoxel3DAnd2D.\n";
}

} // namespace

int main() {
    TestFastBulletAntiTunneling();
    TestConvexHullAndCapsuleCollision();
    TestSweptVoxel3DAnd2D();
    std::cout << "ALL MINKOWSKI CCD & SWEPT VOXEL TESTS PASSED!\n";
    return 0;
}
