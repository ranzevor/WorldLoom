#include <worldloom/driver/navmesh_pathfinder.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;

namespace {

void TestFunnelStringPulling() {
    std::cout << "[Test 1] Running TestFunnelStringPulling...\n";
    const std::vector<PortalEdge> portals = {
        {float2(0, 4), float2(6, 4)},
        {float2(0, 8), float2(6, 8)},
        {float2(0, 12), float2(6, 12)},
        {float2(0, 16), float2(6, 16)},
        {float2(6, 22), float2(6, 16)},
        {float2(12, 22), float2(12, 16)},
        {float2(18, 22), float2(18, 16)},
        {float2(24, 16), float2(18, 16)},
        {float2(24, 12), float2(18, 12)},
        {float2(24, 8), float2(18, 8)},
        {float2(24, 4), float2(18, 4)},
    };
    const WaypointPath path = StringPullFunnel(float2(3.0f, 1.0f), float2(21.0f, 1.0f), portals);
    assert(path.is_valid && path.waypoints.size() >= 4);
    assert(path.waypoints[1] == float2(6.0f, 16.0f));
    assert(path.waypoints[2] == float2(18.0f, 16.0f));
}

void TestDynamicNavMeshAndPatchSteer() {
    std::cout << "[Test 2] Running TestDynamicNavMeshAndPatchSteer...\n";
    NavMeshGraph graph;
    const u32 v0 = graph.AddVertex({0, 0});
    const u32 v1 = graph.AddVertex({4, 0});
    const u32 v2 = graph.AddVertex({4, 4});
    const u32 v3 = graph.AddVertex({0, 4});
    const u32 v4 = graph.AddVertex({8, 0});
    const u32 v5 = graph.AddVertex({8, 4});

    NavMeshPolygon p0{};
    p0.vertex_indices = {v0, v1, v2, v3};
    p0.neighbor_poly_ids = {NavMeshGraph::kInvalidIndex, 1, NavMeshGraph::kInvalidIndex, NavMeshGraph::kInvalidIndex};
    p0.flags = NAVMESH_FLAG_WALKABLE;
    assert(graph.AddPolygon(p0) == 0);

    NavMeshPolygon p1{};
    p1.vertex_indices = {v1, v4, v5, v2};
    p1.neighbor_poly_ids = {NavMeshGraph::kInvalidIndex, NavMeshGraph::kInvalidIndex, NavMeshGraph::kInvalidIndex, 0};
    p1.flags = NAVMESH_FLAG_WALKABLE;
    assert(graph.AddPolygon(p1) == 1);

    const auto path = graph.FindPath({1.0f, 2.0f}, {7.0f, 2.0f});
    assert(path.is_valid && path.waypoints.size() >= 2);

    PathFollowerContext follower{{1.0f, 2.0f}, 1, 5.0f};
    WorldPatchBatch batch;
    assert(graph.StepFollowerAndEmitPatches(follower, path, 0.2f, batch, worldloom::kernel::PersistentIdentity{77}));
    assert(batch.Size() == 2 && follower.pos.x > 1.0f);
}

void TestVoxel3DAndPlatform2DPathfinders() {
    std::cout << "[Test 3] Running TestVoxel3DAndPlatform2DPathfinders...\n";

    // 3D world with floor at y=0, step up at x=3,y=1, wall blocking direct z=0 at x=5 except detour z=1
    const VoxelSampler3D sampler3d = [](i32 x, i32 y, i32 z) -> VoxelCellInfo {
        if (y <= 0) return {VoxelSolidity::SOLID};
        if (x == 3 && y == 1) return {VoxelSolidity::SOLID};
        if (x == 5 && z == 0 && y >= 1 && y <= 4) return {VoxelSolidity::SOLID};
        return {VoxelSolidity::EMPTY};
    };
    const auto p3d = VoxelPathfinder3D::FindPath(0, 1, 0, 7, 1, 0, sampler3d);
    assert(p3d.found && p3d.waypoints.size() >= 6);

    // 2D platformer world with gap / elevated one-way platform
    const VoxelSampler2D sampler2d = [](i32 x, i32 y) -> VoxelCellInfo {
        if (y <= 0) return {VoxelSolidity::SOLID};
        if (y == 3 && x >= 3 && x <= 7) return {VoxelSolidity::ONE_WAY_PLATFORM};
        return {VoxelSolidity::EMPTY};
    };
    const auto p2d = PlatformPathfinder2D::FindPath(1, 1, 6, 4, sampler2d);
    assert(p2d.found && !p2d.waypoints.empty());
    std::cout << "  -> 3D path waypoints=" << p3d.waypoints.size()
              << ", 2D path waypoints=" << p2d.waypoints.size() << "\n";
}

} // namespace

int main() {
    TestFunnelStringPulling();
    TestDynamicNavMeshAndPatchSteer();
    TestVoxel3DAndPlatform2DPathfinders();
    std::cout << "ALL NAVMESH & VOXEL PATHFINDER TESTS PASSED!\n";
    return 0;
}
