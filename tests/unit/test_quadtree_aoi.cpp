#include <worldloom/external/quadtree_aoi.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
#include <vector>

using namespace worldloom::external;
using namespace worldloom::core;
using namespace worldloom::kernel;

namespace {

void TestSignedInfiniteChunksAndDiff() {
    std::cout << "[Test 1] Running TestSignedInfiniteChunksAndDiff...\n";
    ChunkedSpatialAoiIndex aoi(16.0f, true, 1, 1);

    const auto c_neg = aoi.PositionToChunk({-20.0f, -5.0f, 35.0f});
    assert(c_neg.cx == -2 && c_neg.cy == -1 && c_neg.cz == 2);

    const auto diff = ChunkedSpatialAoiIndex::ComputeChunkDiff({10, 0, 10}, {11, 0, 10}, 1, 0);
    assert(diff.enter_chunks.size() == 3);
    assert(diff.leave_chunks.size() == 3);
    assert(diff.maintain_chunks.size() == 6);
}

void TestUpsertVisibilityAndSnapshotSync() {
    std::cout << "[Test 2] Running TestUpsertVisibilityAndSnapshotSync...\n";
    ChunkedSpatialAoiIndex aoi(16.0f, true, 1, 1);

    const PersistentIdentity player{1}, mob{2}, distant{3};
    static_cast<void>(aoi.UpsertEntity(player, {8.0f, 8.0f, 8.0f}));
    static_cast<void>(aoi.UpsertEntity(mob, {40.0f, 8.0f, 8.0f}));      // chunk (2, 0, 0)
    static_cast<void>(aoi.UpsertEntity(distant, {-1000.0f, 0.0f, 500.0f}));

    const auto vdiff = aoi.ComputeEntityVisibilityDiff(player, {8.0f, 8.0f, 8.0f}, {24.0f, 8.0f, 8.0f}, 1, 1);
    assert(vdiff.enter_entities.size() == 1 && vdiff.enter_entities[0] == mob);

    const auto nearby = aoi.QueryEntitiesInRadius({10.0f, 8.0f, 8.0f}, 35.0f);
    assert(nearby.size() == 2);

    WorldSnapshot snap{};
    snap.entities.emplace(mob, EntityState{mob, {{1, PropertyValue(10.0)}, {2, PropertyValue(64.0)}, {3, PropertyValue(20.0)}}});
    aoi.SyncFromSnapshot(snap, 1, 2, 3);
    assert(aoi.EntityCount() == 1);
    const auto q = aoi.QueryEntitiesInRadius({10.0f, 64.0f, 20.0f}, 1.0f);
    assert(q.size() == 1 && q[0] == mob);
}

void Test20kEntityMovesAndQueries() {
    std::cout << "[Test 3] Running Test20kEntityMovesAndQueries...\n";
    ChunkedSpatialAoiIndex aoi(16.0f, false, 1, 0);
    std::mt19937 rng(42);
    std::uniform_real_distribution<f32> dist(-5000.0f, 5000.0f);

    const auto t0 = std::chrono::high_resolution_clock::now();
    for (u64 id = 1; id <= 20000; ++id) {
        static_cast<void>(aoi.UpsertEntity(PersistentIdentity{id}, {dist(rng), 0.0f, dist(rng)}));
    }
    for (u64 id = 1; id <= 20000; ++id) {
        static_cast<void>(aoi.UpsertEntity(PersistentIdentity{id}, {dist(rng), 0.0f, dist(rng)}));
    }
    const auto t1 = std::chrono::high_resolution_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    assert(aoi.EntityCount() == 20000);
    std::cout << "  -> 20,000 upserts + 20,000 moves finished in " << ms << " ms.\n";
    WORLDLOOM_CHECK_PERFORMANCE(ms <= 250.0);
}

} // namespace

int main() {
    TestSignedInfiniteChunksAndDiff();
    TestUpsertVisibilityAndSnapshotSync();
    Test20kEntityMovesAndQueries();
    std::cout << "ALL CHUNKED SPATIAL AOI TESTS PASSED!\n";
    return 0;
}
