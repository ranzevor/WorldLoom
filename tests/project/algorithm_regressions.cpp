#include <worldloom/driver/navmesh_pathfinder.hpp>
#include <worldloom/sensory/raycast_los.hpp>
#include <worldloom/package/layered_vfs.hpp>
#include <worldloom/package/semver_resolver.hpp>
#include <worldloom/persistence/time_travel_fork_tree.hpp>
#include <worldloom/observability/time_travel_fork_tree.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <vector>

static std::atomic<bool> fail_next{false};
void* operator new(std::size_t n) {
    if (fail_next.exchange(false)) throw std::bad_alloc();
    if (auto p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}

using namespace worldloom;
static int checks = 0, failures = 0;
void Check(bool x, const char* s) {
    ++checks;
    if (!x) {
        ++failures;
        std::cerr << "FAIL " << s << '\n';
    }
}

void Nav() {
    auto graph = std::make_unique<driver::NavMeshGraph>();
    driver::NavMeshPolygon bad{};
    bad.vertex_indices = {0xffffu, 0xffffu, 0xffffu};
    Check(graph->AddPolygon(bad) == graph->kInvalidIndex && graph->PolygonCount() == 0,
          "nav vertex indices bounded");

    const auto a = graph->AddVertex({0, 0}), b = graph->AddVertex({3, 0}), c = graph->AddVertex({0, 3});
    driver::NavMeshPolygon tri{};
    tri.vertex_indices = {a, b, c};
    tri.neighbor_poly_ids = {graph->kInvalidIndex, graph->kInvalidIndex, graph->kInvalidIndex};
    tri.flags = driver::NAVMESH_FLAG_WALKABLE;
    Check(graph->AddPolygon(tri) == 0, "nav legal triangle");

    auto path = graph->FindPath({0.2f, 0.2f}, {1.0f, 1.0f});
    Check(path.is_valid && path.waypoints.size() == 2, "nav same polygon route");

    // Funnel accepts corridors with > 64 portals now (no artificial cap)
    std::vector<driver::PortalEdge> portals(70, driver::PortalEdge{{0, 0}, {2, 2}});
    Check(driver::StringPullFunnel({0, 0}, {1, 1}, portals).is_valid,
          "funnel handles arbitrary dynamic corridors");

    driver::WorldPatchBatch patches;
    driver::PathFollowerContext ctx{};
    Check(graph->StepFollowerAndEmitPatches(ctx, path, 0.01f, patches, kernel::PersistentIdentity{2}),
          "nav legal steering");
    Check(patches.Size() == 2 &&
          std::get<core::f64>(patches.Patches()[0].value.StorageValue()) > 0 &&
          std::get<core::f64>(patches.Patches()[1].value.StorageValue()) > 0,
          "nav emits actual X and Y positions");

    auto invalid = path;
    invalid.is_valid = false;
    const auto adopted = ctx;
    Check(!graph->StepFollowerAndEmitPatches(ctx, invalid, 0.01f, patches, kernel::PersistentIdentity{2}) &&
          ctx.pos == adopted.pos,
          "nav invalid path rejected");
}

void Smoke() {
    driver::ChunkedCellularFireSolver fire(16, 20.0f);
    driver::CellularStatePOD burning{};
    burning.burn_flags = 2;
    burning.fuel_biomass = 10;
    fire.SetCell(0, 0, burning);
    float depth = 0;
    auto tau = sensory::RayMarchChunkedSmokeExtinction({0.5f, 0.5f}, {2.5f, 0.5f}, fire, 2.0f, depth);
    Check(std::abs(depth - 0.225f) < 1e-6f && std::abs(tau - std::exp(-0.225f)) < 1e-6f,
          "DDA integrates starting cell length");
    tau = sensory::RayMarchChunkedSmokeExtinction({0.5f, 0.5f}, {2.5f, 0.5f}, fire, 0.25f, depth);
    Check(std::abs(depth - 0.1125f) < 1e-6f, "DDA normalizes true distance before clipping");

    fire.Clear();
    fire.SetCell(2, 0, burning);
    tau = sensory::RayMarchChunkedSmokeExtinction({0.5f, 0.5f}, {2.5f, 0.5f}, fire, 2.0f, depth);
    Check(std::abs(depth - 0.225f) < 1e-6f, "DDA endpoint cell owns only its segment");
    tau = sensory::RayMarchChunkedSmokeExtinction({2.5f, 0.5f}, {0.5f, 0.5f}, fire, 2.0f, depth);
    Check(std::abs(depth - 0.225f) < 1e-6f, "DDA reversed direction neighbor");
    tau = sensory::RayMarchChunkedSmokeExtinction({std::numeric_limits<float>::quiet_NaN(), 0}, {1, 1}, fire, 2.0f, depth);
    Check(tau == 0 && std::isinf(depth), "DDA invalid inputs fail closed");

    sensory::SpatialBVH2D bvh;
    sensory::AABB2D box{{1, 0}, {2, 2}, kernel::PersistentIdentity{9}};
    Check(bvh.InsertAABB(box), "BVH insert");
    bvh.Build();
    const auto hit = bvh.RaycastFirstHit(sensory::Ray2D(0.0f, 1.0f, 1.0f, 0.0f, 10.0f));
    Check(hit.hit && hit.blocking_entity == kernel::PersistentIdentity{9}, "BVH dynamic raycast hit");
}

void CompatibilityFork() {
    observability::WorldBranchForkTree tree;
    kernel::WorldRuntime trunk(kernel::WorldAddress{1, 1});
    Check(trunk.CreateEntity(kernel::PersistentIdentity{1}).Succeeded(),
          "compatibility fork entity created");
    Check(tree.InitTrunk(trunk) == core::ErrorCode::SUCCESS &&
          tree.ForkBranch(trunk, 2) == core::ErrorCode::SUCCESS,
          "compatibility fork trunk and child created");

    kernel::WorldRuntime branch(kernel::WorldAddress{1, 2});
    static_cast<void>(branch.RestoreCheckpoint(trunk.ExportCheckpoint()));
    Check(tree.ForkBranch(branch, 3) == core::ErrorCode::SUCCESS &&
          !tree.PruneBranch(kernel::WorldAddress{1, 2}),
          "compatibility ancestor cannot be pruned under live child");
    Check(tree.PruneBranch(kernel::WorldAddress{1, 3}) &&
          tree.PruneBranch(kernel::WorldAddress{1, 2}),
          "compatibility leaf-to-root prune");

    const auto lca = tree.FindLowestCommonAncestor(kernel::WorldAddress{1, 1}, kernel::WorldAddress{1, 1});
    Check(lca.has_value() && *lca == (kernel::WorldAddress{1, 1}), "compatibility trunk LCA");
}

void Vfs() {
    auto vfs = std::make_unique<package::LayeredVFSManager>();
    package::VfsMountLayerPOD layer{};
    layer.layer_id = 1;
    package::VfsFileEntryPOD file{};
    file.path_hash = package::HashFNV1a64("one");
    file.owner_layer_id = 1;
    file.uncompressed_size = 4;
    file.archive_byte_offset = 8;
    const std::array<core::u8, 4> buffer{1, 2, 3, 4};
    Check(!vfs->MountLayer(layer, {&file, 1}, buffer) && vfs->ActiveLayersCount() == 0,
          "VFS backing range rejected before mount");
    file.archive_byte_offset = 0;
    Check(vfs->MountLayer(layer, {&file, 1}, buffer), "VFS actual bounded mount");
    core::u8 read[4]{};
    core::u32 count = 0;
    Check(vfs->ReadFileContent("one", read, 4, count) && count == 4 && read[3] == 4,
          "VFS actual content read");
    package::VfsMountLayerPOD next{};
    next.layer_id = 2;
    file.owner_layer_id = 2;
    file.path_hash = package::HashFNV1a64("two");
    fail_next = true;
    const auto failed = vfs->MountLayer(next, {&file, 1}, buffer);
    fail_next = false;
    Check(!failed && vfs->ActiveLayersCount() == 1 && vfs->ReadFileContent("one", read, 4, count),
          "VFS allocation failure preserves mounted content");
    std::array<package::VfsFileEntryPOD, 17> collision{};
    for (std::size_t i = 0; i < collision.size(); ++i) {
        collision[i].path_hash = (i + 1) * 4096 + 1;
        collision[i].owner_layer_id = 2;
        collision[i].uncompressed_size = 4;
    }
    Check(vfs->MountLayer(next, collision, buffer), "VFS colliding entries mount");
    bool complete = true;
    for (auto f : collision) complete &= vfs->ResolveFile(f.path_hash) != nullptr;
    Check(complete, "VFS seventeen hash collisions lose no files");
    package::SemVerDependencyResolver<4> resolver;
    package::ModManifestNodePOD mod{};
    mod.mod_id = 1;
    mod.dependency_count = 9;
    Check(!resolver.AddModManifest(mod) && resolver.Count() == 0, "SemVer invalid dependency count");
    mod.dependency_count = 0;
    Check(resolver.AddModManifest(mod) && !resolver.AddModManifest(mod) && resolver.Count() == 1,
          "SemVer duplicate identity rejected");
}

int main() {
    Nav();
    Smoke();
    CompatibilityFork();
    Vfs();
    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    return failures ? 1 : 0;
}
