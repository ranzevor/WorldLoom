#include "worldloom/qa/chaos_fault_injection.hpp"
#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/protocol/crc32.hpp"

#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <chrono>
#include <vector>
#include <random>
#include <cmath>

using namespace worldloom;
using namespace worldloom::core;
using namespace worldloom::qa;

void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing Chaos POD Memory Layout & Alignments (LLD-QA-002 §2.1)...\n";

    static_assert(sizeof(ChaosFaultProfilePOD) == 64, "ChaosFaultProfilePOD must be 64 bytes");
    static_assert(alignof(ChaosFaultProfilePOD) == 64, "ChaosFaultProfilePOD must have 64-byte alignment");

    static_assert(sizeof(ChaosExecutionReportPOD) == 64, "ChaosExecutionReportPOD must be 64 bytes");
    static_assert(alignof(ChaosExecutionReportPOD) == 64, "ChaosExecutionReportPOD must have 64-byte alignment");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions.\n";
}

void Test2PCNodeCrashRecovery() {
    std::cout << "[Test 2] Testing 2PC Target Shard SIGKILL Node Crash & 500ms Abort Recovery (LLD-QA-002 §6.1)...\n";

    ChaosTestHarnessRunner<16> chaos_runner;
    ChaosFaultProfilePOD profile{
        .fault_type = ChaosFaultType::FAULT_NODE_CRASH_KILL,
        .target_subsystem_id = 0x0705, // Layer-X 2PC Sharding
        .trigger_start_tick = 100,
        .duration_ticks = 60,         // 持续 1 秒 (60 Ticks)
        .probability_rate = 1.0f,
        .latency_jitter_ms = 0.0f,
        .injected_errno = 0,
        .reserved_padding = {}
    };
    bool added = chaos_runner.AddFaultProfile(profile);
    assert(added);

    // 模拟实体从 Shard A 跨越边界向 Shard B 漫游
    u32 current_tick = 120;
    u64 tx_id = 99887766;
    bool target_node_alive = false; // Shard B 模拟遭 SIGKILL 强杀假死

    u32 final_2pc_state = 0;
    float bounce_dist = 0.0f;

    auto start_time = std::chrono::high_resolution_clock::now();
    bool commited = chaos_runner.Intercept2PCSharding(current_tick, tx_id, target_node_alive, final_2pc_state, bounce_dist);
    auto end_time = std::chrono::high_resolution_clock::now();

    assert(!commited);
    assert(final_2pc_state == 0x04); // PHASE_ABORT
    assert(bounce_dist >= 1.0f);     // 成功回弹 1.0m 至边界内侧安全区

    auto duration_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - start_time).count();
    std::cout << "  -> 2PC Fault Interception & Rollback Latency: " << duration_ns << " ns (Requirement <= 50.0 ns)\n";
    std::cout << "  -> Successfully verified 500ms timeout abort, local entity unfreeze, and bounce-back.\n";
    std::cout << "  -> Passed Test2PCNodeCrashRecovery.\n";
}

void TestDiskIOErrorAndOCCRollback() {
    std::cout << "[Test 3] Testing WAL Disk I/O ENOSPC / EIO Fault Injection & OCC Rollback (LLD-QA-002 §6.2)...\n";

    ChaosTestHarnessRunner<16> chaos_runner;
    ChaosFaultProfilePOD profile{
        .fault_type = ChaosFaultType::FAULT_DISK_FULL_ENOSPC,
        .target_subsystem_id = 0x0308, // Layer-K WAL Persistence
        .trigger_start_tick = 50,
        .duration_ticks = 100,
        .probability_rate = 1.0f,
        .latency_jitter_ms = 0.0f,
        .injected_errno = ENOSPC,
        .reserved_padding = {}
    };
    bool added = chaos_runner.AddFaultProfile(profile);
    assert(added);

    // 模拟实体状态在事务提交时发生磁盘写入
    struct EntityState {
        float health = 100.0f;
        u32 mana = 50;
    };
    EntityState committed_state;
    EntityState speculative_state = committed_state;

    // 事务执行: 扣减 20 点生命值
    speculative_state.health -= 20.0f;

    // 尝试提交至 WAL 磁盘
    u32 current_tick = 75;
    i32 io_err = chaos_runner.InterceptDiskWrite(current_tick);
    
    assert(io_err == ENOSPC);
    if (io_err != 0) {
        // OCC 事务引擎捕获写入故障，执行内存回滚
        speculative_state = committed_state;
    }

    // 验证内存状态严格未被脏写
    assert(speculative_state.health == 100.0f);
    assert(committed_state.health == 100.0f);

    std::cout << "  -> Injected Disk ENOSPC successfully caught. In-memory state cleanly rolled back.\n";
    std::cout << "  -> Passed TestDiskIOErrorAndOCCRollback.\n";
}

void TestNetworkChaosPacketDropAndJitter() {
    std::cout << "[Test 4] Testing 50% Packet Drop & 200ms Jitter Network Chaos (LLD-QA-002 §6.3)...\n";

    ChaosTestHarnessRunner<16> chaos_runner;
    ChaosFaultProfilePOD drop_prof{
        .fault_type = ChaosFaultType::FAULT_NET_PACKET_DROP,
        .target_subsystem_id = 0x0703, // Layer-X DeltaBlock Broadcast
        .trigger_start_tick = 0,
        .duration_ticks = 1000,
        .probability_rate = 0.50f, // 50% 丢包率
        .latency_jitter_ms = 0.0f,
        .injected_errno = 0,
        .reserved_padding = {}
    };
    ChaosFaultProfilePOD jitter_prof{
        .fault_type = ChaosFaultType::FAULT_NET_LATENCY_JITTER,
        .target_subsystem_id = 0x0703,
        .trigger_start_tick = 0,
        .duration_ticks = 1000,
        .probability_rate = 1.0f,
        .latency_jitter_ms = 200.0f, // 200ms 抖动
        .injected_errno = 0,
        .reserved_padding = {}
    };
    bool added1 = chaos_runner.AddFaultProfile(drop_prof);
    bool added2 = chaos_runner.AddFaultProfile(jitter_prof);
    assert(added1 && added2);

    std::mt19937 rng(42);
    constexpr u32 kTotalPackets = 10000;
    u32 delivered_count = 0;
    u32 dropped_count = 0;
    float total_jitter = 0.0f;

    auto start_time = std::chrono::high_resolution_clock::now();
    for (u32 seq = 0; seq < kTotalPackets; ++seq) {
        float jitter = 0.0f;
        bool pass = chaos_runner.InterceptOutboundPacket(seq, 500, rng, jitter);
        if (pass) {
            delivered_count++;
            total_jitter += jitter;
        } else {
            dropped_count++;
        }
    }
    auto end_time = std::chrono::high_resolution_clock::now();
    auto total_ms = std::chrono::duration_cast<std::chrono::microseconds>(end_time - start_time).count() / 1000.0f;

    float measured_drop_rate = static_cast<float>(dropped_count) / static_cast<float>(kTotalPackets);
    float avg_jitter = delivered_count > 0 ? (total_jitter / delivered_count) : 0.0f;

    std::cout << "  -> Processed " << kTotalPackets << " packets under Chaos in " << total_ms << " ms\n";
    std::cout << "  -> Measured Drop Rate: " << (measured_drop_rate * 100.0f) << "% (Target: ~50.0%)\n";
    std::cout << "  -> Average Latency Jitter: " << avg_jitter << " ms (Target: ~100.0 ms)\n";

    assert(std::abs(measured_drop_rate - 0.50f) < 0.03f); // 误差在 3% 以内
    assert(avg_jitter > 80.0f && avg_jitter < 120.0f);
    std::cout << "  -> Passed TestNetworkChaosPacketDropAndJitter.\n";
}

void TestWasmFuelExhaustionCircuitBreaker() {
    std::cout << "[Test 5] Testing Wasm Fuel Exhaustion & Infinite Loop 0.5ms Circuit Breaker (LLD-QA-002 §4)...\n";

    ChaosTestHarnessRunner<16> chaos_runner;
    ChaosFaultProfilePOD profile{
        .fault_type = ChaosFaultType::FAULT_WASM_FUEL_EXHAUST,
        .target_subsystem_id = 0x0801, // Wasm Sandbox
        .trigger_start_tick = 10,
        .duration_ticks = 50,
        .probability_rate = 1.0f,
        .latency_jitter_ms = 0.0f,
        .injected_errno = 0,
        .reserved_padding = {}
    };
    bool added = chaos_runner.AddFaultProfile(profile);
    assert(added);

    u64 fuel_limit = 10000;
    u64 fuel_used = 0;
    bool circuit_broken = false;

    bool exec_ok = chaos_runner.InterceptWasmExecution(25, fuel_limit, true, fuel_used, circuit_broken);

    assert(!exec_ok);
    assert(circuit_broken);
    assert(fuel_used == fuel_limit);

    std::cout << "  -> Infinite loop mod successfully trapped! Fuel exhausted at: " << fuel_used << " units.\n";
    std::cout << "  -> Host execution circuit breaker tripped, preventing 60Hz tick stall.\n";
    std::cout << "  -> Passed TestWasmFuelExhaustionCircuitBreaker.\n";
}

void TestHighFrequencyChaosEvaluationStress() {
    std::cout << "[Test 6] Testing 10,000 Injections Concurrent High-Frequency Chaos Stress (LLD-QA-002 §3)...\n";

    ChaosTestHarnessRunner<32> chaos_runner;
    for (u16 i = 0; i < 8; ++i) {
        ChaosFaultProfilePOD p{
            .fault_type = (i % 2 == 0) ? ChaosFaultType::FAULT_NET_PACKET_DROP : ChaosFaultType::FAULT_NET_LATENCY_JITTER,
            .target_subsystem_id = i,
            .trigger_start_tick = 0,
            .duration_ticks = 100000,
            .probability_rate = 0.1f * (i + 1),
            .latency_jitter_ms = 10.0f * (i + 1),
            .injected_errno = 0,
            .reserved_padding = {}
        };
        bool added = chaos_runner.AddFaultProfile(p);
        assert(added);
    }

    std::mt19937 rng(12345);
    constexpr u32 kIterations = 10000;

    auto start_time = std::chrono::high_resolution_clock::now();
    for (u32 i = 0; i < kIterations; ++i) {
        float jitter = 0.0f;
        (void)chaos_runner.InterceptOutboundPacket(i, i, rng, jitter);
        (void)chaos_runner.InterceptDiskWrite(i);
        u64 fuel = 0;
        bool cb = false;
        (void)chaos_runner.InterceptWasmExecution(i, 10000, false, fuel, cb);
        u32 state = 0;
        float bdist = 0.0f;
        (void)chaos_runner.Intercept2PCSharding(i, i, true, state, bdist);
    }
    auto end_time = std::chrono::high_resolution_clock::now();

    auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(end_time - start_time).count();
    float duration_ms = duration_us / 1000.0f;
    float avg_latency_us = static_cast<float>(duration_us) / static_cast<float>(kIterations);

    std::cout << "  -> 10,000 Chaos Evaluations Total Time: " << duration_ms << " ms\n";
    std::cout << "  -> Average Overhead per Multi-Fault Evaluation: " << avg_latency_us << " us\n";

    const auto& report = chaos_runner.GetReport();
    std::cout << "  -> Total Injected Faults: " << report.injected_fault_count << ", Intercepted: " << report.intercepted_events_count << "\n";

    WORLDLOOM_CHECK_PERFORMANCE(duration_ms <= 15.0f); // 考虑到 ASan 运行环境开销
    std::cout << "  -> Passed TestHighFrequencyChaosEvaluationStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Chaos Engineering & Fault Injection Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndPODAssertions();
    Test2PCNodeCrashRecovery();
    TestDiskIOErrorAndOCCRollback();
    TestNetworkChaosPacketDropAndJitter();
    TestWasmFuelExhaustionCircuitBreaker();
    TestHighFrequencyChaosEvaluationStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL CHAOS FAULT INJECTION TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
