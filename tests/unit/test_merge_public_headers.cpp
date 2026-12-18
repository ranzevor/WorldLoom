// 此程序先包含 persistence，另一回归程序反向包含，验证公开头可共同使用。
#include <worldloom/persistence/three_way_merge.hpp>
#include <worldloom/observability/three_way_merge.hpp>
#include <worldloom/kernel/wal_persistence.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <type_traits>
#include <vector>

namespace allocation_probe {
thread_local int fail_after = -1;
thread_local std::size_t allocations = 0;
struct FailureScope {
    explicit FailureScope(int successful_allocations) { fail_after = successful_allocations; }
    ~FailureScope() { fail_after = -1; }
};
}

// 替换本测试进程的真实分配入口；成功时仍分配内存，只在选定分配点抛出。
#if defined(_MSC_VER)
#define WORLDLOOM_TEST_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_TEST_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_TEST_NOINLINE void* operator new(std::size_t size) {
    ++allocation_probe::allocations;
    if (allocation_probe::fail_after == 0) {
        // 单点注入允许异常对象本身及平台诊断分配，避免递归失败遮盖结果。
        allocation_probe::fail_after = -1;
        throw std::bad_alloc{};
    }
    if (allocation_probe::fail_after > 0) --allocation_probe::fail_after;
    if (void* pointer = std::malloc(size ? size : 1)) return pointer;
    throw std::bad_alloc{};
}
WORLDLOOM_TEST_NOINLINE void operator delete(void* pointer) noexcept { std::free(pointer); }
WORLDLOOM_TEST_NOINLINE void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
WORLDLOOM_TEST_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_TEST_NOINLINE void operator delete[](void* pointer) noexcept { ::operator delete(pointer); }
WORLDLOOM_TEST_NOINLINE void operator delete[](void* pointer, std::size_t) noexcept { ::operator delete(pointer); }
#undef WORLDLOOM_TEST_NOINLINE

int main() {
    using namespace worldloom::core;
    namespace d = worldloom::driver;
    namespace o = worldloom::observability;
    namespace p = worldloom::persistence;
    namespace k = worldloom::kernel;
    static_assert(std::is_same_v<o::WorldThreeWayMerger, p::WorldThreeWayMerger>);
    static_assert(std::is_same_v<o::WorldThreeWayMerger, p::ThreeWaySemanticMerger>);
    static_assert(std::is_same_v<o::SemanticMergeStatus, p::SemanticMergeStatus>);

    d::WorldPatchBatch trunk_batch, branch_batch;
    const k::PersistentIdentity e1{1};
    assert(trunk_batch.PushAdd(e1, 1, k::PropertyValue(u64{0x100000003ull})));
    assert(branch_batch.PushAdd(e1, 1, k::PropertyValue(u64{0x100000003ull})));
    const auto obs = o::WorldThreeWayMerger::MergePatchBatches(trunk_batch, branch_batch);
    const auto persistence = p::ThreeWaySemanticMerger::MergePatchBatches(trunk_batch, branch_batch);
    assert(obs.status == o::SemanticMergeStatus::SUCCESS && persistence.status == p::SemanticMergeStatus::SUCCESS);
    assert(std::ranges::equal(obs.merged_batch.Patches(), persistence.merged_batch.Patches()));
    assert(obs.merged_batch.Size() == 1 &&
           std::get<u64>(obs.merged_batch.Patches()[0].value.StorageValue()) == 0x200000006ull);

    k::AtomicComponentPatch left{};
    left.target_entity_idx = 1;
    left.target_entity_gen = 1;
    left.component_type_id = 1;
    left.op_code = k::PatchOpCode::PATCH_OP_SET_RAW;
    left.data_type = k::PatchDataType::TYPE_U64;
    left.payload_value.val_u64 = 17;
    auto right = left;
    right.target_entity_idx = 2;
    auto sentinel = left;
    sentinel.target_entity_idx = 999;
    std::vector<k::AtomicComponentPatch> output{sentinel};
    // 先预热，再实测真实成功路径的分配次数；Debug 的容器代理也进入门禁。
    auto result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(std::span(&left, 1), std::span(&right, 1), output);
    assert(result == ErrorCode::SUCCESS);
    allocation_probe::allocations = 0;
    result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(std::span(&left, 1), std::span(&right, 1), output);
    assert(result == ErrorCode::SUCCESS);
    const auto allocation_points = allocation_probe::allocations;
    assert(allocation_points >= 2);
    output.assign(1, sentinel);
    const auto* original_data = output.data();
    const auto original_capacity = output.capacity();
    const auto preserved = [&] {
        return output.size() == 1 && output.data() == original_data && output.capacity() == original_capacity &&
            std::memcmp(&output[0], &sentinel, sizeof(sentinel)) == 0;
    };
    for (std::size_t point = 0; point < allocation_points; ++point) {
        {
            allocation_probe::FailureScope failure(static_cast<int>(point));
            result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(std::span(&left, 1), std::span(&right, 1), output);
        }
        assert(result == ErrorCode::ERR_MERGE_ALLOCATION_FAILED && preserved());
    }
    bool rejected = false;
    {
        allocation_probe::FailureScope failure(0);
        rejected = k::ThreeWayMergeEngine::DetectMergeConflict(std::span(&left, 1), std::span(&right, 1));
    }
    assert(rejected && preserved());
    {
        allocation_probe::FailureScope failure(0);
        result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(std::span(&left, 1), {}, output);
    }
    assert(result == ErrorCode::ERR_MERGE_ALLOCATION_FAILED && preserved());
    result = k::ThreeWayMergeEngine::MergeForkIntoTrunk(std::span(&left, 1), std::span(&right, 1), output);
    assert(result == ErrorCode::SUCCESS && output.size() == 2);
    assert(std::memcmp(&output[0], &left, sizeof(left)) == 0 && std::memcmp(&output[1], &right, sizeof(right)) == 0);
    std::cout << "public header compatibility, typed metadata, defaults and allocation failure: PASS\n";
    std::cout << "allocation_points=" << allocation_points << "; all single-point failures preserved old output\n";
    return 0;
}
