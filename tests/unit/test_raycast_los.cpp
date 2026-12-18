#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/sensory/raycast_los.hpp>
#include <worldloom/driver/cellular_wildfire.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>

using namespace worldloom::core;
using namespace worldloom::sensory;
using worldloom::driver::ChunkedCellularFireSolver;
using worldloom::kernel::PersistentIdentity;

namespace {

void TestDynamicBvh2DAnd3D() {
    std::cout << "[Test 1] Running TestDynamicBvh2DAnd3D...\n";

    SpatialBVH2D bvh2d;
    assert(bvh2d.InsertAABB(AABB2D{{9.0f, -1.0f}, {11.0f, 1.0f}, PersistentIdentity{42}}));
    bvh2d.Build();

    const Ray2D r2_hit(0.0f, 0.0f, 20.0f, 0.0f, 50.0f);
    const auto h2 = bvh2d.RaycastFirstHit(r2_hit);
    assert(h2.hit && h2.blocking_entity == PersistentIdentity{42} && std::abs(h2.distance - 9.0f) < 1e-4f);

    const Ray2D r2_miss(0.0f, 0.0f, 20.0f, 2.5f, 50.0f);
    assert(!bvh2d.RaycastFirstHit(r2_miss).hit);

    SpatialBVH3D bvh3d;
    assert(bvh3d.InsertAABB(AABB3D{{5.0f, 0.0f, -1.0f}, {7.0f, 3.0f, 1.0f}, PersistentIdentity{99}}));
    assert(bvh3d.InsertAABB(AABB3D{{12.0f, 0.0f, -1.0f}, {14.0f, 3.0f, 1.0f}, PersistentIdentity{100}}));
    bvh3d.Build();

    const Ray3D r3_hit({0.0f, 1.5f, 0.0f}, {1.0f, 0.0f, 0.0f}, 30.0f);
    const auto h3 = bvh3d.RaycastFirstHit(r3_hit);
    assert(h3.hit && h3.blocking_entity == PersistentIdentity{99} && std::abs(h3.distance - 5.0f) < 1e-4f);

    std::cout << "  -> Passed TestDynamicBvh2DAnd3D.\n";
}

void TestVoxelDda3DAndTile2D() {
    std::cout << "[Test 2] Running TestVoxelDda3DAndTile2D...\n";

    const VoxelSolidPredicate3D solid3d = [](i32 x, i32 y, i32 z) {
        return x == 4 && y == 1 && z == 0;
    };
    const auto vhit = VoxelRaycast3D({0.5f, 1.5f, 0.5f}, {1.0f, 0.0f, 0.0f}, 20.0f, solid3d);
    assert(vhit.hit && vhit.voxel_x == 4 && vhit.voxel_y == 1 && vhit.voxel_z == 0);
    assert(vhit.prev_x == 3 && vhit.normal_x == -1 && std::abs(vhit.distance - 3.5f) < 1e-4f);

    const TileSolidPredicate2D solid2d = [](i32 x, i32 y) {
        return x == 2 && y == 5;
    };
    const auto thit = TileRaycast2D({2.5f, 0.5f}, {0.0f, 1.0f}, 15.0f, solid2d);
    assert(thit.hit && thit.tile_x == 2 && thit.tile_y == 5 && thit.prev_y == 4 && thit.normal_y == -1);

    std::cout << "  -> Passed TestVoxelDda3DAndTile2D.\n";
}

void TestChunkedSmokeBeerLambertExtinction() {
    std::cout << "[Test 3] Running TestChunkedSmokeBeerLambertExtinction...\n";

    ChunkedCellularFireSolver fire(16, 20.0f);
    for (i32 x = 5; x <= 9; ++x) {
        assert(fire.Ignite(x, 2, 700.0f, 15.0f, 5));
    }

    f32 optical_depth = 0.0f;
    const f32 trans = RayMarchChunkedSmokeExtinction({0.5f, 2.5f}, {12.5f, 2.5f}, fire, 20.0f, optical_depth, 0.4f);
    assert(optical_depth > 0.5f && trans > 0.0f && trans < 0.8f);

    f32 clear_depth = 0.0f;
    const f32 clear_trans = RayMarchChunkedSmokeExtinction({0.5f, -5.5f}, {12.5f, -5.5f}, fire, 20.0f, clear_depth, 0.4f);
    assert(clear_depth == 0.0f && std::abs(clear_trans - 1.0f) < 1e-5f);

    std::cout << "  -> Smoke transmittance=" << trans << ", optical_depth=" << optical_depth << "\n";
}

} // namespace

int main() {
    TestDynamicBvh2DAnd3D();
    TestVoxelDda3DAndTile2D();
    TestChunkedSmokeBeerLambertExtinction();
    std::cout << "ALL DYNAMIC RAYCAST LOS TESTS PASSED!\n";
    return 0;
}
