#include <worldloom/core/types.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/kernel/sparse_set.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;

struct TransformSample {
    f32 x{0.0f}, y{0.0f}, z{0.0f};
    u32 flags{0};
};

void TestBasicAndHighIdPaging() {
    std::cout << "[Test] Running TestBasicAndHighIdPaging...\n";

    PagedSparseSet<TransformSample, 64> set;
    assert(set.Empty() && set.Size() == 0);

    const PersistentIdentity invalid{};
    assert(!set.Emplace(invalid, TransformSample{1.0f, 0.0f, 0.0f, 0}));
    assert(!set.Contains(invalid));
    assert(set.Get(invalid) == nullptr);
    assert(!set.Remove(invalid));

    const PersistentIdentity low_id{10};
    const PersistentIdentity sparse_page_id{50000};
    const PersistentIdentity overflow_id{1000000000ULL};

    assert(set.Emplace(low_id, TransformSample{1.0f, 2.0f, 3.0f, 1}));
    assert(set.Emplace(sparse_page_id, TransformSample{4.0f, 5.0f, 6.0f, 2}));
    assert(set.Emplace(overflow_id, TransformSample{7.0f, 8.0f, 9.0f, 3}));
    assert(set.Size() == 3);

    assert(set.Get(low_id)->x == 1.0f);
    assert(set.Get(sparse_page_id)->y == 5.0f);
    assert(set.Get(overflow_id)->z == 9.0f);

    assert(set.Emplace(low_id, TransformSample{99.0f, 2.0f, 3.0f, 9}));
    assert(set.Size() == 3 && set.Get(low_id)->x == 99.0f);

    std::cout << "  -> Passed TestBasicAndHighIdPaging.\n";
}

void TestSwapAndPopInvariants() {
    std::cout << "[Test] Running TestSwapAndPopInvariants...\n";

    PagedSparseSet<TransformSample> set;
    const PersistentIdentity h0{1}, h1{2}, h2{3}, h3{4}, h4{5};
    assert(set.Emplace(h0, {0.0f, 0, 0, 0}));
    assert(set.Emplace(h1, {10.0f, 0, 0, 0}));
    assert(set.Emplace(h2, {20.0f, 0, 0, 0}));
    assert(set.Emplace(h3, {30.0f, 0, 0, 0}));
    assert(set.Emplace(h4, {40.0f, 0, 0, 0}));

    assert(set.Remove(h1));
    assert(set.Size() == 4);
    assert(!set.Contains(h1) && set.Get(h1) == nullptr);
    assert(set.Keys()[1] == h4 && set.Values()[1].x == 40.0f);
    assert(set.Get(h4)->x == 40.0f);

    assert(set.Remove(h3));
    assert(set.Size() == 3 && !set.Contains(h3));

    set.Clear();
    assert(set.Empty() && !set.Contains(h0));
    std::cout << "  -> Passed TestSwapAndPopInvariants.\n";
}

void TestWorldFieldProjection() {
    std::cout << "[Test] Running TestWorldFieldProjection...\n";

    WorldSnapshot snap{};
    const PersistentIdentity e1{101}, e2{102}, e3{103};
    snap.entities.emplace(e1, EntityState{e1, {{10, PropertyValue(25.5)}, {11, PropertyValue(true)}}});
    snap.entities.emplace(e2, EntityState{e2, {{10, PropertyValue(static_cast<i64>(40))}, {12, PropertyValue(static_cast<i64>(-7))}}});
    snap.entities.emplace(e3, EntityState{e3, {{11, PropertyValue(false)}}});

    auto real_col = WorldFieldColumnProjection::ProjectRealColumn(snap, 10);
    assert(real_col.Size() == 2);
    assert(*real_col.Get(e1) == 25.5);
    assert(*real_col.Get(e2) == 40.0);

    *real_col.Get(e1) += 4.5;
    const auto mutations = WorldFieldColumnProjection::EmitMutationsFromColumn(real_col, 10);
    assert(mutations.size() == 2);
    assert(mutations[0].field_id == 10);

    const auto bool_col = WorldFieldColumnProjection::ProjectBoolColumn(snap, 11);
    assert(bool_col.Size() == 2 && *bool_col.Get(e1) == 1 && *bool_col.Get(e3) == 0);

    const auto int_col = WorldFieldColumnProjection::ProjectIntColumn(snap, 12);
    assert(int_col.Size() == 1 && *int_col.Get(e2) == -7);

    std::cout << "  -> Passed TestWorldFieldProjection.\n";
}

void TestLargeScaleIterationStress() {
    std::cout << "[Test] Running TestLargeScaleIterationStress (100,000 entities)...\n";

    PagedSparseSet<TransformSample> table;
    constexpr u32 kCount = 100000;
    for (u32 i = 1; i <= kCount; ++i) {
        assert(table.Emplace(PersistentIdentity{i}, TransformSample{1.0f, 2.0f, 3.0f, 0}));
    }
    assert(table.Size() == kCount);

    const auto start = std::chrono::high_resolution_clock::now();
    f32 sx = 0.0f, sy = 0.0f, sz = 0.0f;
    for (const auto& v : table.Values()) {
        sx += v.x;
        sy += v.y;
        sz += v.z;
    }
    const auto end = std::chrono::high_resolution_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(end - start).count();

    assert(sx == static_cast<f32>(kCount) * 1.0f);
    assert(sy == static_cast<f32>(kCount) * 2.0f);
    assert(sz == static_cast<f32>(kCount) * 3.0f);
    std::cout << "  -> 100,000 entities dense scan completed in " << ms << " ms.\n";
    WORLDLOOM_CHECK_PERFORMANCE(ms <= 20.0);
}

int main() {
    TestBasicAndHighIdPaging();
    TestSwapAndPopInvariants();
    TestWorldFieldProjection();
    TestLargeScaleIterationStress();
    std::cout << "ALL PAGED SPARSE-SET TESTS PASSED!\n";
    return 0;
}
