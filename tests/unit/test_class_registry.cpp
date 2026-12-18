#include "worldloom/kernel/class_revision.hpp"
#include "../support/independent_sha256.hpp"
#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <vector>
#include <thread>
#include <chrono>

using namespace worldloom::core;
using namespace worldloom::kernel;

// ----------------------------------------------------------------------------
// Test 1: NIST FIPS 180-4 SHA-256 标准测试向量验证
// ----------------------------------------------------------------------------
void TestSHA256StandardVectors() {
    std::cout << "[Test 1] Running TestSHA256StandardVectors..." << std::endl;

    // Vector 1: 空字符串 ""
    {
        auto d = SHA256::Hash("");
        assert(d == worldloom::tests::IndependentSHA256(std::string_view{}));
    }

    // Vector 2: "abc"
    {
        auto d = SHA256::Hash("abc");
        assert(d == worldloom::tests::IndependentSHA256(std::string_view{"abc"}));
    }

    // Vector 3: "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
    {
        constexpr std::string_view input = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        auto d = SHA256::Hash(input);
        assert(d == worldloom::tests::IndependentSHA256(input));
    }

    std::cout << "  -> Passed TestSHA256StandardVectors." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 2: 256 位原型掩码 ArchetypeMask 位运算检验
// ----------------------------------------------------------------------------
void TestArchetypeMaskOperations() {
    std::cout << "[Test 2] Running TestArchetypeMaskOperations..." << std::endl;

    ArchetypeMask mask;
    assert(mask.IsEmpty());

    mask.SetBit(0);
    mask.SetBit(63);
    mask.SetBit(64);
    mask.SetBit(127);
    mask.SetBit(255);

    assert(mask.TestBit(0));
    assert(mask.TestBit(63));
    assert(mask.TestBit(64));
    assert(mask.TestBit(127));
    assert(mask.TestBit(255));
    assert(!mask.TestBit(1));
    assert(!mask.TestBit(128));

    ArchetypeMask subset;
    subset.SetBit(0);
    subset.SetBit(64);
    assert(mask.HasAll(subset));
    assert(!subset.HasAll(mask));

    mask.ClearBit(64);
    assert(!mask.TestBit(64));
    assert(!mask.HasAll(subset));

    std::cout << "  -> Passed TestArchetypeMaskOperations." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 3: 经典菱形多重继承 C3 线性化检验 (LLD §6.1 Requirement)
// ----------------------------------------------------------------------------
void TestC3DiamondInheritance() {
    std::cout << "[Test 3] Running TestC3DiamondInheritance (Diamond Inheritance)..." << std::endl;

    // 体系结构:
    // O (基类) = 1
    // A(O)     = 2
    // B(O)     = 3
    // C(A, B)  = 4

    auto mro_lookup = [](u32 class_id) -> std::span<const u32> {
        static const u32 mro_O[] = {1};
        static const u32 mro_A[] = {2, 1};
        static const u32 mro_B[] = {3, 1};

        if (class_id == 1) return mro_O;
        if (class_id == 2) return mro_A;
        if (class_id == 3) return mro_B;
        return {};
    };

    const u32 direct_parents[] = {2, 3};
    MROResult res = ComputeC3Linearization(4, direct_parents, mro_lookup);

    assert(res.success);
    assert(res.count == 4);
    assert(res.sequence[0] == 4); // C
    assert(res.sequence[1] == 2); // A
    assert(res.sequence[2] == 3); // B
    assert(res.sequence[3] == 1); // O

    std::cout << "  -> C3 Diamond MRO: [" << res.sequence[0] << ", " << res.sequence[1] 
              << ", " << res.sequence[2] << ", " << res.sequence[3] << "]" << std::endl;
    std::cout << "  -> Passed TestC3DiamondInheritance." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 4: 复杂多重继承 C3 线性化 (Python 标准测试图谱)
// ----------------------------------------------------------------------------
void TestC3ComplexHierarchy() {
    std::cout << "[Test 4] Running TestC3ComplexHierarchy (Complex Multi-Parent Graph)..." << std::endl;

    // 图谱定义:
    // O = 1
    // A(O) = 2, B(O) = 3, C(O) = 4, D(O) = 5, E(O) = 6
    // K1(A, B, C) = 7
    // K2(D, B, E) = 8
    // K3(D, A) = 9
    // Z(K1, K2, K3) = 10 -> Expected: [Z, K1, K2, K3, D, A, B, C, E, O]

    auto mro_lookup = [](u32 class_id) -> std::span<const u32> {
        static const u32 mro_O[]  = {1};
        static const u32 mro_A[]  = {2, 1};
        static const u32 mro_B[]  = {3, 1};
        static const u32 mro_C[]  = {4, 1};
        static const u32 mro_D[]  = {5, 1};
        static const u32 mro_E[]  = {6, 1};
        static const u32 mro_K1[] = {7, 2, 3, 4, 1};
        static const u32 mro_K2[] = {8, 5, 3, 6, 1};
        static const u32 mro_K3[] = {9, 5, 2, 1};

        switch (class_id) {
            case 1: return mro_O;
            case 2: return mro_A;
            case 3: return mro_B;
            case 4: return mro_C;
            case 5: return mro_D;
            case 6: return mro_E;
            case 7: return mro_K1;
            case 8: return mro_K2;
            case 9: return mro_K3;
            default: return {};
        }
    };

    const u32 direct_parents[] = {7, 8, 9};
    MROResult res = ComputeC3Linearization(10, direct_parents, mro_lookup);

    assert(res.success);
    assert(res.count == 10);

    const u32 expected[] = {10, 7, 8, 9, 5, 2, 3, 4, 6, 1};
    for (size_t i = 0; i < 10; ++i) {
        assert(res.sequence[i] == expected[i]);
    }

    std::cout << "  -> Complex C3 MRO result matches standard Python C3 specification exactly." << std::endl;
    std::cout << "  -> Passed TestC3ComplexHierarchy." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 5: 环形依赖与不可线性化继承冲突拦截 (LLD §5 Error Code Verification)
// ----------------------------------------------------------------------------
void TestC3InconsistentRejection() {
    std::cout << "[Test 5] Running TestC3InconsistentRejection..." << std::endl;

    // 冲突图谱:
    // A(O) = 2, B(O) = 3
    // X(A, B) = 4 -> MRO: [X, A, B, O]
    // Y(B, A) = 5 -> MRO: [Y, B, A, O]
    // Z(X, Y) = 6 -> X 要求 A 先于 B，Y 要求 B 先于 A，无法线性化！

    auto mro_lookup = [](u32 class_id) -> std::span<const u32> {
        static const u32 mro_X[] = {4, 2, 3, 1};
        static const u32 mro_Y[] = {5, 3, 2, 1};

        if (class_id == 4) return mro_X;
        if (class_id == 5) return mro_Y;
        return {};
    };

    const u32 direct_parents[] = {4, 5};
    MROResult res = ComputeC3Linearization(6, direct_parents, mro_lookup);

    assert(!res.success);
    assert(res.error_code == ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY);

    // 自环检验
    const u32 self_parent[] = {6};
    MROResult res_self = ComputeC3Linearization(6, self_parent, mro_lookup);
    assert(!res_self.success);
    assert(res_self.error_code == ErrorCode::ERR_MRO_CYCLIC_INHERITANCE);

    std::cout << "  -> Passed TestC3InconsistentRejection." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 6: 字段约束收紧法则检验 (LLD §3 & §6.2 Requirement)
// ----------------------------------------------------------------------------
void TestConstraintTighteningRules() {
    std::cout << "[Test 6] Running TestConstraintTighteningRules..." << std::endl;

    // 数值区间约束收紧
    NumericConstraintDomain parent_hp{ .min_val = 0.0f, .max_val = 100.0f };
    NumericConstraintDomain valid_child_hp{ .min_val = 10.0f, .max_val = 80.0f };
    NumericConstraintDomain invalid_child_hp_min{ .min_val = -10.0f, .max_val = 80.0f };
    NumericConstraintDomain invalid_child_hp_max{ .min_val = 10.0f, .max_val = 150.0f };

    assert(valid_child_hp.IsSubtypeTightened(parent_hp));
    assert(!invalid_child_hp_min.IsSubtypeTightened(parent_hp));
    assert(!invalid_child_hp_max.IsSubtypeTightened(parent_hp));

    // 枚举集合约束收紧
    EnumConstraintDomain parent_elements{ .allowed_mask = 0x07 }; // FIRE(1), WATER(2), EARTH(4)
    EnumConstraintDomain valid_child_elements{ .allowed_mask = 0x03 }; // FIRE(1), WATER(2)
    EnumConstraintDomain invalid_child_elements{ .allowed_mask = 0x0F }; // FIRE(1), WATER(2), EARTH(4), WIND(8)

    assert(valid_child_elements.IsSubtypeTightened(parent_elements));
    assert(!invalid_child_elements.IsSubtypeTightened(parent_elements));

    std::cout << "  -> Passed TestConstraintTighteningRules." << std::endl;
}

// ----------------------------------------------------------------------------
// Test 7: 4,096 类版本全局注册表功能与并发压测 (LLD §6.3 Requirement)
// ----------------------------------------------------------------------------
void TestClassRevisionRegistryStress() {
    std::cout << "[Test 7] Running TestClassRevisionRegistryStress (4,096 Revisions & 1,000,000 Lookups)..." << std::endl;

    static ClassRevisionRegistry<4096> registry;
    registry.Clear();

    // 1. 装填 4,096 个真实不可变类快照
    for (u32 i = 0; i < 4096; ++i) {
        ClassRevisionPOD pod{};
        pod.class_id = i;
        pod.parent_count = 1;
        pod.trait_count = 0;
        pod.mro_count = 2;
        pod.direct_parents[0] = 0;
        pod.mro_sequence[0] = i;
        pod.mro_sequence[1] = 0;
        pod.created_tick = 1000 + i;

        // 计算唯一内容哈希
        std::string name = "EngineClass_" + std::to_string(i);
        auto digest = SHA256::Hash(name);
        pod.revision_hash = digest.bytes;

        ErrorCode err = registry.RegisterRevision(pod);
        assert(err == ErrorCode::SUCCESS);
    }

    assert(registry.GetCount() == 4096);

    // 幂等重复注册检验
    {
        const auto* item0 = registry.FindByClassId(0);
        assert(item0 != nullptr);
        assert(registry.RegisterRevision(*item0) == ErrorCode::SUCCESS);
        assert(registry.GetCount() == 4096);
    }

    // 2. 8 线程并发执行 1,000,000 次无锁查询
    constexpr usize kNumThreads = 8;
    constexpr usize kLookupsPerThread = 125'000;
    std::vector<std::thread> threads;
    std::atomic<bool> start_flag{false};

    auto start_time = std::chrono::steady_clock::now();

    for (usize t = 0; t < kNumThreads; ++t) {
        threads.emplace_back([t, &start_flag]() {
            while (!start_flag.load(std::memory_order_acquire)) {}

            for (usize i = 0; i < kLookupsPerThread; ++i) {
                u32 target_id = static_cast<u32>((t * 131071 + i * 37) % 4096);
                const auto* rev = registry.FindLatestByClassId(target_id);
                assert(rev != nullptr);
                assert(rev->class_id == target_id);

                // 哈希查找
                const auto* rev_by_hash = registry.FindByHash(rev->revision_hash);
                assert(rev_by_hash != nullptr);
                assert(rev_by_hash->class_id == target_id);
            }
        });
    }

    start_time = std::chrono::steady_clock::now();
    start_flag.store(true, std::memory_order_release);

    for (auto& th : threads) {
        th.join();
    }

    auto end_time = std::chrono::steady_clock::now();
    double total_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    double avg_ns_per_lookup = (total_ms * 1'000'000.0) / (kNumThreads * kLookupsPerThread * 2.0);

    std::cout << "  -> 1,000,000 concurrent lookups completed in " << total_ms << " ms." << std::endl;
    std::cout << "  -> Average lookup latency: " << avg_ns_per_lookup << " ns (LLD Gate: <= 30.0 ns)." << std::endl;
    WORLDLOOM_CHECK_PERFORMANCE(avg_ns_per_lookup <= 30.0);

    std::cout << "  -> Passed TestClassRevisionRegistryStress." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom ClassRevision and C3 MRO tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestSHA256StandardVectors();
    TestArchetypeMaskOperations();
    TestC3DiamondInheritance();
    TestC3ComplexHierarchy();
    TestC3InconsistentRejection();
    TestConstraintTighteningRules();
    TestClassRevisionRegistryStress();

    std::cout << "=================================================" << std::endl;
    std::cout << "  status=passed suite=class_registry" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
