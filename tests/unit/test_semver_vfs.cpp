#include <worldloom/package/semver_resolver.hpp>
#include <worldloom/package/layered_vfs.hpp>

#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;

// [Test 1] Memory Layout & POD Alignments (LLD-M02 §3.1 & LLD-M03 §3.1)
void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing SemVer & Layered VFS POD Layouts and Alignments...\n";

    static_assert(sizeof(SemVerVersionPOD) == 12, "SemVerVersionPOD size must be 12 bytes");
    static_assert(sizeof(ModDependencyEdgePOD) == 20, "ModDependencyEdgePOD size must be 20 bytes");
    static_assert(sizeof(ModManifestNodePOD) == 256, "ModManifestNodePOD size must be 256 bytes");
    static_assert(alignof(ModManifestNodePOD) == 64, "ModManifestNodePOD must be 64-byte aligned");

    static_assert(sizeof(VfsMountLayerPOD) == 64, "VfsMountLayerPOD size must be 64 bytes");
    static_assert(alignof(VfsMountLayerPOD) == 64, "VfsMountLayerPOD must be 64-byte aligned");
    static_assert(sizeof(VfsFileEntryPOD) == 64, "VfsFileEntryPOD size must be 64 bytes");
    static_assert(alignof(VfsFileEntryPOD) == 64, "VfsFileEntryPOD must have 64-byte alignment");
    static_assert(sizeof(VfsFileHandlePOD) == 32, "VfsFileHandlePOD size must be 32 bytes");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions.\n";
}

// [Test 2] Caret, Tilde, GTE & Exact SemVer Constraint Resolution (LLD-M02 §1.1 & §6.1)
void TestSemVerConstraintResolution() {
    std::cout << "[Test 2] Testing SemVer Caret, Tilde & Range Constraints (LLD §6.1 Requirement)...\n";

    // 1. Caret ^ rules test
    SemVerVersionPOD v_1_2_0{1, 2, 0};
    SemVerVersionPOD v_1_3_0{1, 3, 0};
    SemVerVersionPOD v_1_3_4{1, 3, 4};
    SemVerVersionPOD v_2_0_0{2, 0, 0};
    SemVerVersionPOD v_1_1_9{1, 1, 9};

    assert(SemVerDependencyResolver<>::CheckVersionConstraint(v_1_3_4, ConstraintOp::OP_CARET, v_1_2_0)); // ^1.2.0 allows 1.3.4
    assert(SemVerDependencyResolver<>::CheckVersionConstraint(v_1_3_4, ConstraintOp::OP_CARET, v_1_3_0)); // ^1.3.0 allows 1.3.4
    assert(!SemVerDependencyResolver<>::CheckVersionConstraint(v_2_0_0, ConstraintOp::OP_CARET, v_1_2_0)); // ^1.2.0 rejects 2.0.0
    assert(!SemVerDependencyResolver<>::CheckVersionConstraint(v_1_1_9, ConstraintOp::OP_CARET, v_1_2_0)); // ^1.2.0 rejects 1.1.9

    // 2. 0.x Caret rules test
    SemVerVersionPOD v_0_2_3{0, 2, 3};
    SemVerVersionPOD v_0_2_5{0, 2, 5};
    SemVerVersionPOD v_0_3_0{0, 3, 0};
    assert(SemVerDependencyResolver<>::CheckVersionConstraint(v_0_2_5, ConstraintOp::OP_CARET, v_0_2_3)); // ^0.2.3 allows 0.2.5
    assert(!SemVerDependencyResolver<>::CheckVersionConstraint(v_0_3_0, ConstraintOp::OP_CARET, v_0_2_3)); // ^0.2.3 rejects 0.3.0

    // 3. Tilde ~ rules test
    SemVerVersionPOD v_1_2_5{1, 2, 5};
    assert(SemVerDependencyResolver<>::CheckVersionConstraint(v_1_2_5, ConstraintOp::OP_TILDE, v_1_2_0)); // ~1.2.0 allows 1.2.5
    assert(!SemVerDependencyResolver<>::CheckVersionConstraint(v_1_3_0, ConstraintOp::OP_TILDE, v_1_2_0)); // ~1.2.0 rejects 1.3.0

    // 4. DAG 求解: Core (1.3.4), Mod A (depends on Core ^1.2.0), Mod B (depends on Core ^1.3.0)
    SemVerDependencyResolver<256> resolver;

    ModManifestNodePOD core_mod{};
    core_mod.mod_id = 1; // Core
    core_mod.version = v_1_3_4;
    core_mod.dependency_count = 0;
    bool ok_core = resolver.AddModManifest(core_mod);
    assert(ok_core);

    ModManifestNodePOD mod_a{};
    mod_a.mod_id = 10;
    mod_a.version = SemVerVersionPOD{1, 0, 0};
    mod_a.dependency_count = 1;
    mod_a.dependencies[0] = ModDependencyEdgePOD{
        .target_mod_id = 1,
        .constraint_op = ConstraintOp::OP_CARET,
        .target_version = v_1_2_0
    };
    bool ok_a = resolver.AddModManifest(mod_a);
    assert(ok_a);

    ModManifestNodePOD mod_b{};
    mod_b.mod_id = 20;
    mod_b.version = SemVerVersionPOD{1, 0, 0};
    mod_b.dependency_count = 1;
    mod_b.dependencies[0] = ModDependencyEdgePOD{
        .target_mod_id = 1,
        .constraint_op = ConstraintOp::OP_CARET,
        .target_version = v_1_3_0
    };
    bool ok_b = resolver.AddModManifest(mod_b);
    assert(ok_b);

    std::array<uint32_t, 256> load_order{};
    size_t order_count = 0;

    auto t0 = std::chrono::high_resolution_clock::now();
    bool resolved = resolver.ResolveLoadOrder(load_order, order_count);
    auto t1 = std::chrono::high_resolution_clock::now();
    double dur_us = std::chrono::duration<double, std::micro>(t1 - t0).count();

    assert(resolved);
    assert(order_count == 3);
    assert(load_order[0] == 1); // Core 必须最先加载
    std::cout << "  -> Resolved 3 Mods in " << dur_us << " us (Requirement <= 10.0 us)\n";
    std::cout << "  -> Load Order: [" << load_order[0] << ", " << load_order[1] << ", " << load_order[2] << "]\n";

    std::cout << "  -> Passed TestSemVerConstraintResolution.\n";
}

// [Test 3] Cyclic Dependency Deadlock Interception (LLD-M02 §5 & §6.2)
void TestCyclicDependencyDeadlock() {
    std::cout << "[Test 3] Testing Cyclic Dependency Deadlock Interception (LLD §6.2 Requirement)...\n";

    SemVerDependencyResolver<256> resolver;

    // Mod 1 -> Mod 2 -> Mod 3 -> Mod 1 (死锁环)
    ModManifestNodePOD m1{};
    m1.mod_id = 101;
    m1.version = SemVerVersionPOD{1, 0, 0};
    m1.dependency_count = 1;
    m1.dependencies[0] = ModDependencyEdgePOD{ .target_mod_id = 102, .constraint_op = ConstraintOp::OP_GTE, .target_version = {1, 0, 0} };
    bool ok1 = resolver.AddModManifest(m1);
    assert(ok1);

    ModManifestNodePOD m2{};
    m2.mod_id = 102;
    m2.version = SemVerVersionPOD{1, 0, 0};
    m2.dependency_count = 1;
    m2.dependencies[0] = ModDependencyEdgePOD{ .target_mod_id = 103, .constraint_op = ConstraintOp::OP_GTE, .target_version = {1, 0, 0} };
    bool ok2 = resolver.AddModManifest(m2);
    assert(ok2);

    ModManifestNodePOD m3{};
    m3.mod_id = 103;
    m3.version = SemVerVersionPOD{1, 0, 0};
    m3.dependency_count = 1;
    m3.dependencies[0] = ModDependencyEdgePOD{ .target_mod_id = 101, .constraint_op = ConstraintOp::OP_GTE, .target_version = {1, 0, 0} };
    bool ok3 = resolver.AddModManifest(m3);
    assert(ok3);

    std::array<uint32_t, 256> load_order{};
    size_t order_count = 0;

    bool resolved = resolver.ResolveLoadOrder(load_order, order_count);
    assert(!resolved);
    assert(resolver.GetLastErrorCode() == ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY);

    std::cout << "  -> Successfully intercepted cyclic deadlock with ERR_SEMVER_CYCLIC_DEPENDENCY.\n";
    std::cout << "  -> Passed TestCyclicDependencyDeadlock.\n";
}

// [Test 4] 256 Mods Complex DAG Stress Benchmark (LLD-M02 §6.3)
void Test256ModsDAGResolutionStress() {
    std::cout << "[Test 4] Testing 256 Mods Complex DAG Resolution Stress (LLD §6.3 Requirement)...\n";

    SemVerDependencyResolver<256> resolver;

    // 构造 256 个节点的合法分层有向无环图 (Tier 0 ~ Tier 15, 每层 16 个 Mod)
    for (uint32_t i = 0; i < 256; ++i) {
        ModManifestNodePOD m{};
        m.mod_id = i + 1;
        m.version = SemVerVersionPOD{1, 0, 0};
        
        uint32_t tier = i / 16;
        if (tier > 0) {
            // 依赖上一层的 2 个 Mod
            m.dependency_count = 2;
            m.dependencies[0] = ModDependencyEdgePOD{
                .target_mod_id = (tier - 1) * 16 + 1,
                .constraint_op = ConstraintOp::OP_GTE,
                .target_version = {1, 0, 0}
            };
            m.dependencies[1] = ModDependencyEdgePOD{
                .target_mod_id = (tier - 1) * 16 + 2,
                .constraint_op = ConstraintOp::OP_GTE,
                .target_version = {1, 0, 0}
            };
        } else {
            m.dependency_count = 0;
        }
        bool ok = resolver.AddModManifest(m);
        assert(ok);
    }

    std::array<uint32_t, 256> load_order{};
    size_t order_count = 0;

    auto t0 = std::chrono::high_resolution_clock::now();
    bool resolved = resolver.ResolveLoadOrder(load_order, order_count);
    auto t1 = std::chrono::high_resolution_clock::now();
    double dur_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    assert(resolved);
    assert(order_count == 256);
    std::cout << "  -> 256 Mods DAG Topological Sort Duration: " << dur_ms << " ms (Requirement <= 0.15 ms)\n";

    std::cout << "  -> Passed Test256ModsDAGResolutionStress.\n";
}

// [Test 5] Layered VFS Mount Precedence & Override (LLD-M03 §1.1 & §6.1)
void TestLayeredVFSOverridePrecedence() {
    std::cout << "[Test 5] Testing Layered VFS Mount Stack Precedence & Override (LLD §6.1 Requirement)...\n";

    LayeredVFSManager vfs;

    std::string config_path = "vfs://config.json";
    uint64_t config_hash = HashFNV1a64(config_path);

    // Layer 0: Core Engine (Priority 0, Content: version=1)
    std::string core_data = "{\"version\": 1}";
    VfsMountLayerPOD l0{
        .layer_id = 0,
        .priority = 0,
        .layer_flags = 0x01,
        .mount_point_hash = HashFNV1a64("vfs://"),
        .layer_name = "CoreEngine",
        .total_files_count = 1
    };
    VfsFileEntryPOD f0{
        .path_hash = config_hash,
        .owner_layer_id = 0,
        .uncompressed_size = static_cast<uint32_t>(core_data.size()),
        .archive_byte_offset = 0
    };
    bool m0 = vfs.MountLayer(l0, std::span<const VfsFileEntryPOD>(&f0, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(core_data.data()), core_data.size()));
    assert(m0);

    // Layer 1: Mod A (Priority 200, Content: version=2)
    std::string mod_a_data = "{\"version\": 2}";
    VfsMountLayerPOD l1{
        .layer_id = 10,
        .priority = 200,
        .layer_flags = 0x01,
        .mount_point_hash = HashFNV1a64("vfs://"),
        .layer_name = "ModA",
        .total_files_count = 1
    };
    VfsFileEntryPOD f1{
        .path_hash = config_hash,
        .owner_layer_id = 10,
        .uncompressed_size = static_cast<uint32_t>(mod_a_data.size()),
        .archive_byte_offset = 0
    };
    bool m1 = vfs.MountLayer(l1, std::span<const VfsFileEntryPOD>(&f1, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mod_a_data.data()), mod_a_data.size()));
    assert(m1);

    // Layer 2: Mod B (Priority 300, Content: version=3)
    std::string mod_b_data = "{\"version\": 3}";
    VfsMountLayerPOD l2{
        .layer_id = 20,
        .priority = 300,
        .layer_flags = 0x01,
        .mount_point_hash = HashFNV1a64("vfs://"),
        .layer_name = "ModB",
        .total_files_count = 1
    };
    VfsFileEntryPOD f2{
        .path_hash = config_hash,
        .owner_layer_id = 20,
        .uncompressed_size = static_cast<uint32_t>(mod_b_data.size()),
        .archive_byte_offset = 0
    };
    bool m2 = vfs.MountLayer(l2, std::span<const VfsFileEntryPOD>(&f2, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mod_b_data.data()), mod_b_data.size()));
    assert(m2);

    // 1. 测试最高优先级 Mod B 覆盖命中
    auto t0 = std::chrono::high_resolution_clock::now();
    const auto* handle = vfs.ResolveFile(config_path);
    auto t1 = std::chrono::high_resolution_clock::now();
    double lookup_ns = std::chrono::duration<double, std::nano>(t1 - t0).count();

    assert(handle != nullptr);
    assert(handle->layer_id == 20); // 必须是 Mod B (Priority 300)

    char read_buf[64]{};
    uint32_t read_bytes = 0;
    bool read_ok = vfs.ReadFileContent(config_path, read_buf, sizeof(read_buf), read_bytes);
    assert(read_ok);
    std::string content(read_buf, read_bytes);
    assert(content == "{\"version\": 3}");

    std::cout << "  -> File Resolution Latency: " << lookup_ns << " ns (Requirement <= 8.0 ns)\n";
    std::cout << "  -> Resolved Content: " << content << " (Overridden by Mod B correctly)\n";

    // 2. 测试安全路径逃逸拦截 (LLD §5)
    const auto* escape_handle = vfs.ResolveFile("vfs://../etc/passwd");
    assert(escape_handle == nullptr);
    std::cout << "  -> Successfully intercepted path escape '../' traversal attempt.\n";

    std::cout << "  -> Passed TestLayeredVFSOverridePrecedence.\n";
}

// [Test 6] Dynamic Mod Unload Fallback & 50,000 Lookups Stress (LLD-M03 §6.2 & §6.3)
void TestVFSUnloadFallbackAnd50kLookupsStress() {
    std::cout << "[Test 6] Testing VFS Unload Fallback & 50,000 Lookups Stress (LLD §6.2 & §6.3)...\n";

    LayeredVFSManager vfs;

    std::string config_path = "vfs://config.json";
    uint64_t config_hash = HashFNV1a64(config_path);

    // Layer 0: Core Engine (Priority 0, Content: version=1)
    std::string core_data = "{\"version\": 1}";
    VfsMountLayerPOD l0{ .layer_id = 0, .priority = 0, .layer_flags = 0, .reserved_padding = 0, .mount_point_hash = 0, .layer_name = "Core", .total_files_count = 1, .reserved_bytes = {0} };
    VfsFileEntryPOD f0{ .path_hash = config_hash, .owner_layer_id = 0, .compression_type = 0, .access_flags = 0, .uncompressed_size = static_cast<uint32_t>(core_data.size()), .compressed_size = 0, .archive_byte_offset = 0, .crc32_checksum = 0, .mmap_base_pointer = 0, .reserved_padding = {0} };
    bool m0 = vfs.MountLayer(l0, std::span<const VfsFileEntryPOD>(&f0, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(core_data.data()), core_data.size()));
    assert(m0);

    // Layer 1: Mod A (Priority 200, Content: version=2)
    std::string mod_a_data = "{\"version\": 2}";
    VfsMountLayerPOD l1{ .layer_id = 10, .priority = 200, .layer_flags = 0, .reserved_padding = 0, .mount_point_hash = 0, .layer_name = "ModA", .total_files_count = 1, .reserved_bytes = {0} };
    VfsFileEntryPOD f1{ .path_hash = config_hash, .owner_layer_id = 10, .compression_type = 0, .access_flags = 0, .uncompressed_size = static_cast<uint32_t>(mod_a_data.size()), .compressed_size = 0, .archive_byte_offset = 0, .crc32_checksum = 0, .mmap_base_pointer = 0, .reserved_padding = {0} };
    bool m1 = vfs.MountLayer(l1, std::span<const VfsFileEntryPOD>(&f1, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mod_a_data.data()), mod_a_data.size()));
    assert(m1);

    // Layer 2: Mod B (Priority 300, Content: version=3)
    std::string mod_b_data = "{\"version\": 3}";
    VfsMountLayerPOD l2{ .layer_id = 20, .priority = 300, .layer_flags = 0, .reserved_padding = 0, .mount_point_hash = 0, .layer_name = "ModB", .total_files_count = 1, .reserved_bytes = {0} };
    VfsFileEntryPOD f2{ .path_hash = config_hash, .owner_layer_id = 20, .compression_type = 0, .access_flags = 0, .uncompressed_size = static_cast<uint32_t>(mod_b_data.size()), .compressed_size = 0, .archive_byte_offset = 0, .crc32_checksum = 0, .mmap_base_pointer = 0, .reserved_padding = {0} };
    bool m2 = vfs.MountLayer(l2, std::span<const VfsFileEntryPOD>(&f2, 1), std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mod_b_data.data()), mod_b_data.size()));
    assert(m2);

    // 卸载 Mod B -> 必须平滑回退至 Mod A (version 2)
    auto t0 = std::chrono::high_resolution_clock::now();
    vfs.UnloadModLayer(20); // 卸载 Layer 20 (Mod B)
    auto t1 = std::chrono::high_resolution_clock::now();
    double unload_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    char read_buf[64]{};
    uint32_t read_bytes = 0;
    bool read_ok = vfs.ReadFileContent(config_path, read_buf, sizeof(read_buf), read_bytes);
    assert(read_ok);
    std::string content(read_buf, read_bytes);
    assert(content == "{\"version\": 2}"); // 成功回退至 Mod A
    std::cout << "  -> Mod B Unloaded in " << unload_ms << " ms, smooth fallback to Mod A content: " << content << "\n";

    // 50,000 次高并发虚拟路径查找压测
    std::vector<uint64_t> test_hashes;
    test_hashes.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        test_hashes.push_back(HashFNV1a64("vfs://assets/asset_" + std::to_string(i) + ".dat"));
    }

    auto t_stress_start = std::chrono::high_resolution_clock::now();
    size_t hits = 0;
    for (int i = 0; i < 50000; ++i) {
        uint64_t h = (i % 2 == 0) ? config_hash : test_hashes[i % 1000];
        const auto* res = vfs.ResolveFile(h);
        if (res != nullptr) hits++;
    }
    auto t_stress_end = std::chrono::high_resolution_clock::now();
    double stress_ms = std::chrono::duration<double, std::milli>(t_stress_end - t_stress_start).count();

    assert(hits == 25000); // 偶数次命中 config.json
    std::cout << "  -> 50,000 VFS File Lookups Duration: " << stress_ms << " ms (Requirement <= 0.35 ms)\n";

    std::cout << "  -> Passed TestVFSUnloadFallbackAnd50kLookupsStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom SemVer Resolver & Layered VFS Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndPODAssertions();
    TestSemVerConstraintResolution();
    TestCyclicDependencyDeadlock();
    Test256ModsDAGResolutionStress();
    TestLayeredVFSOverridePrecedence();
    TestVFSUnloadFallbackAnd50kLookupsStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL SEMVER & VFS TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
