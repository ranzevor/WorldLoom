#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/core/error_codes.hpp>
#include "../support/performance_check.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <iostream>
#include <limits>
#include <random>
#include <thread>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using worldloom::kernel::PersistentIdentity;
using worldloom::kernel::PropertyValue;

namespace {

void TestMonoidFoldingAndIeeePreservation() {
    std::cout << "[Test 1] Running TestMonoidFoldingAndIeeePreservation...\n";

    WorldPatchBatch batch;
    const PersistentIdentity e100{100}, e101{101};

    // 10 repeated REAL ADDs without a base SET must preserve operation order (not fold)
    for (int i = 0; i < 10; ++i) {
        assert(batch.PushAdd(e100, 1, PropertyValue(-5.0)));
    }
    // 3 integer BIT_ORs fold into 1
    for (int i = 0; i < 3; ++i) {
        assert(batch.Push(WorldFieldPatch{e100, 2, WorldPatchOp::BIT_OR, PropertyValue(u64{0x01})}));
    }
    // 2 SETs on same field fold to last writer
    assert(batch.PushSet(e101, 1, PropertyValue(10.0)));
    assert(batch.PushSet(e101, 1, PropertyValue(25.0)));

    assert(batch.Size() == 15);
    assert(WorldPatchCompactor::Compact(batch) == ErrorCode::SUCCESS);
    assert(batch.Size() == 12);
    assert(std::get<u64>(batch.Patches()[10].value.StorageValue()) == 0x01ULL);
    assert(std::get<f64>(batch.Patches()[11].value.StorageValue()) == 25.0);

    // SET(100.0) followed by ADD(-30.0) folds into SET(70.0)
    WorldPatchBatch set_add;
    assert(set_add.PushSet(e100, 5, PropertyValue(100.0)));
    assert(set_add.PushAdd(e100, 5, PropertyValue(-30.0)));
    assert(WorldPatchCompactor::Compact(set_add) == ErrorCode::SUCCESS);
    assert(set_add.Size() == 1 && set_add.Patches()[0].op == WorldPatchOp::SET);
    assert(std::get<f64>(set_add.Patches()[0].value.StorageValue()) == 70.0);

    // Overflow guard on signed/unsigned ADD preserves separate ops cleanly without UB
    WorldPatchBatch overflow;
    assert(overflow.PushAdd(e100, 7, PropertyValue(std::numeric_limits<i64>::max())));
    assert(overflow.PushAdd(e100, 7, PropertyValue(i64{1})));
    assert(WorldPatchCompactor::Compact(overflow) == ErrorCode::SUCCESS);
    assert(overflow.Size() == 2);

    std::cout << "  -> Passed TestMonoidFoldingAndIeeePreservation.\n";
}

void TestAliasingAndInvalidInputProtection() {
    std::cout << "[Test 2] Running TestAliasingAndInvalidInputProtection...\n";

    WorldPatchBatch out;
    assert(out.PushAdd(PersistentIdentity{1}, 1, PropertyValue(u64{3})));
    WorldPatchBatch b2;
    assert(b2.PushAdd(PersistentIdentity{1}, 1, PropertyValue(u64{4})));
    const std::array<const WorldPatchBatch*, 3> sources{&out, nullptr, &b2};
    assert(WorldPatchCompactor::MergeAndCompact(sources, out) == ErrorCode::SUCCESS);
    assert(out.Size() == 1 && std::get<u64>(out.Patches()[0].value.StorageValue()) == 7ULL);

    // Invalid patch rejected cleanly before mutating output
    WorldPatchBatch bad;
    bad.PatchVectorMut().push_back(WorldFieldPatch{PersistentIdentity{}, 1, WorldPatchOp::SET, PropertyValue(1.0)});
    const std::array<const WorldPatchBatch*, 1> bad_sources{&bad};
    assert(WorldPatchCompactor::MergeAndCompact(bad_sources, out) == ErrorCode::ERR_PATCH_ENTITY_HANDLE_EXPIRED);
    assert(out.Size() == 1 && std::get<u64>(out.Patches()[0].value.StorageValue()) == 7ULL);

    std::cout << "  -> Passed TestAliasingAndInvalidInputProtection.\n";
}

void TestMultiThreaded50kPatchesConsolidationStress() {
    std::cout << "[Test 3] Running TestMultiThreaded50kPatchesConsolidationStress...\n";

    constexpr size_t kThreads = 4;
    constexpr size_t kPatchesPerThread = 12500;
    std::vector<WorldPatchBatch> workers(kThreads);
    std::vector<u64> expected(4000, 700);

    std::vector<std::thread> threads;
    for (size_t t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            std::mt19937 rng(1337 + static_cast<unsigned>(t));
            workers[t].Reserve(kPatchesPerThread);
            for (size_t i = 0; i < kPatchesPerThread; ++i) {
                const u64 entity = (rng() % 1000) + 1;
                const u32 field = static_cast<u32>((rng() % 4) + 1);
                assert(workers[t].PushAdd(PersistentIdentity{entity}, field, PropertyValue(static_cast<u64>(i % 32))));
            }
        });
    }
    for (auto& th : threads) th.join();

    for (const auto& w : workers) {
        for (const auto& p : w.Patches()) {
            expected[(p.entity.value - 1) * 4 + (p.field_id - 1)] += std::get<u64>(p.value.StorageValue());
        }
    }

    std::array<const WorldPatchBatch*, kThreads> ptrs{&workers[0], &workers[1], &workers[2], &workers[3]};
    WorldPatchBatch merged;
    const auto t0 = std::chrono::high_resolution_clock::now();
    assert(WorldPatchCompactor::MergeAndCompact(ptrs, merged) == ErrorCode::SUCCESS);
    const auto t1 = std::chrono::high_resolution_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    std::vector<u64> actual(4000, 700);
    for (const auto& p : merged.Patches()) {
        actual[(p.entity.value - 1) * 4 + (p.field_id - 1)] += std::get<u64>(p.value.StorageValue());
    }
    assert(actual == expected);
    assert(merged.Size() <= 4000);
    std::cout << "  -> 50,000 U64 patches compacted to " << merged.Size() << " in " << ms << " ms.\n";
    WORLDLOOM_CHECK_PERFORMANCE(ms <= 50.0);
}

} // namespace

int main() {
    TestMonoidFoldingAndIeeePreservation();
    TestAliasingAndInvalidInputProtection();
    TestMultiThreaded50kPatchesConsolidationStress();
    std::cout << "ALL PATCH COMPACTION TESTS PASSED!\n";
    return 0;
}
