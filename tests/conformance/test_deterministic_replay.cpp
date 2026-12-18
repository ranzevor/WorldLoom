#include "worldloom/qa/deterministic_replay.hpp"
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
    std::cout << "[Test 1] Testing Replay POD Memory Layout & Alignments (LLD-QA-001 §2.1)...\n";

    static_assert(sizeof(ReplayFrameSnapshotPOD) == 64, "ReplayFrameSnapshotPOD must be 64 bytes");
    static_assert(alignof(ReplayFrameSnapshotPOD) == 64, "ReplayFrameSnapshotPOD must have 64-byte alignment");

    static_assert(sizeof(DivergenceReportPOD) == 64, "DivergenceReportPOD must be 64 bytes");
    static_assert(alignof(DivergenceReportPOD) == 64, "DivergenceReportPOD must have 64-byte alignment");

    static_assert(sizeof(SimulatedEntityStatePOD) == 32, "SimulatedEntityStatePOD must be 32 bytes");
    static_assert(alignof(SimulatedEntityStatePOD) == 32, "SimulatedEntityStatePOD must have 32-byte alignment");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions.\n";
}

// 模拟多物理场演化步骤 (确定性伪随机数与经典数值积分)
void StepSimulation(StateSnapshot& state, std::mt19937& rng, float dt) {
    std::uniform_real_distribution<float> force_dist(-2.0f, 2.0f);
    std::uniform_real_distribution<float> damage_dist(0.0f, 0.5f);

    for (auto& e : state.entities) {
        float fx = force_dist(rng);
        float fy = force_dist(rng);
        float fz = force_dist(rng);

        e.vel_x += fx * dt;
        e.vel_y += fy * dt;
        e.vel_z += fz * dt;

        e.pos_x += e.vel_x * dt;
        e.pos_y += e.vel_y * dt;
        e.pos_z += e.vel_z * dt;

        e.health = std::max(0.0f, e.health - damage_dist(rng));
    }
    state.tick++;
    state.patch_count += static_cast<u32>(state.entities.size());
}

void TestDeterministicReplayLongRun() {
    std::cout << "[Test 2] Testing 10,000 Frames Multi-Physics Long-Run Deterministic Replay (LLD-QA-001 §6.1)...\n";

    constexpr u64 kTotalTicks = 10000;
    constexpr u32 kEntityCount = 100;

    // 1. 初始化世界状态
    StateSnapshot initial_state;
    initial_state.tick = 0;
    initial_state.entities.resize(kEntityCount);

    for (u32 i = 0; i < kEntityCount; ++i) {
        initial_state.entities[i] = SimulatedEntityStatePOD{
            .entity_idx = i,
            .pos_x = static_cast<float>(i * 2),
            .pos_y = 10.0f,
            .pos_z = static_cast<float>(i * 3),
            .vel_x = 0.0f,
            .vel_y = 0.0f,
            .vel_z = 0.0f,
            .health = 100.0f
        };
    }

    // 2. 录制运行 (Recording Phase)
    std::vector<ReplayFrameSnapshotPOD> recorded_snapshots;
    recorded_snapshots.reserve(kTotalTicks);

    StateSnapshot sim_state = initial_state;
    std::mt19937 record_rng(123456789);

    auto record_start = std::chrono::high_resolution_clock::now();
    for (u64 tick = 1; tick <= kTotalTicks; ++tick) {
        StepSimulation(sim_state, record_rng, 0.016666f);
        recorded_snapshots.push_back(DeterministicReplayHarness::RecordSnapshot(tick, sim_state));
    }
    auto record_end = std::chrono::high_resolution_clock::now();
    double record_time_ms = std::chrono::duration<double, std::milli>(record_end - record_start).count();

    std::cout << "  -> 10,000 Frames Recorded in " << record_time_ms << " ms (" 
              << (record_time_ms / kTotalTicks * 1000.0) << " us/frame)\n";

    // 3. 重放验证 (Playback & Verification Phase)
    StateSnapshot replay_state = initial_state;
    std::mt19937 replay_rng(123456789); // 相同的确定性种子

    DeterministicReplayHarness harness;
    DivergenceReportPOD divergence{};

    auto verify_start = std::chrono::high_resolution_clock::now();
    for (u64 tick = 1; tick <= kTotalTicks; ++tick) {
        StepSimulation(replay_state, replay_rng, 0.016666f);
        bool match = harness.VerifyFrameTick(tick, replay_state, recorded_snapshots[tick - 1], divergence);
        assert(match && "Replay state must match recorded snapshot bitwise!");
    }
    auto verify_end = std::chrono::high_resolution_clock::now();
    double verify_time_ms = std::chrono::duration<double, std::milli>(verify_end - verify_start).count();

    std::cout << "  -> 10,000 Frames Replayed & 100% Bitwise Verified in " << verify_time_ms << " ms ("
              << (verify_time_ms / kTotalTicks * 1000.0) << " us/frame, Target <= 15.0 us)\n";
    std::cout << "  -> Divergence Count = 0, Determinism Ratio = 100.0%\n";
    std::cout << "  -> Passed TestDeterministicReplayLongRun.\n";
}

void TestSingleBitPerturbationInterception() {
    std::cout << "[Test 3] Testing 1-Bit Floating-Point Perturbation Interception (LLD-QA-001 §6.2)...\n";

    constexpr u32 kEntityCount = 50;

    StateSnapshot state_a;
    state_a.tick = 0;
    state_a.entities.resize(kEntityCount);
    for (u32 i = 0; i < kEntityCount; ++i) {
        state_a.entities[i] = SimulatedEntityStatePOD{
            .entity_idx = i,
            .pos_x = static_cast<float>(i * 5),
            .pos_y = 0.0f,
            .pos_z = 0.0f,
            .vel_x = 1.0f,
            .vel_y = 0.0f,
            .vel_z = 0.0f,
            .health = 100.0f
        };
    }

    StateSnapshot state_b = state_a;
    std::mt19937 rng_a(42);
    std::mt19937 rng_b(42);

    std::vector<StateSnapshot> baseline_states;
    baseline_states.reserve(600);
    std::vector<ReplayFrameSnapshotPOD> baseline_snaps;
    baseline_snaps.reserve(600);

    for (u64 tick = 1; tick <= 600; ++tick) {
        StepSimulation(state_a, rng_a, 0.016666f);
        baseline_states.push_back(state_a);
        baseline_snaps.push_back(DeterministicReplayHarness::RecordSnapshot(tick, state_a));
    }

    // 重放并在第 500 帧注入 1 比特扰动
    DeterministicReplayHarness harness;
    DivergenceReportPOD report{};

    bool caught = false;
    for (u64 tick = 1; tick <= 600; ++tick) {
        StepSimulation(state_b, rng_b, 0.016666f);

        if (tick == 500) {
            // 人为对 Entity #42 的 Position.x 注入浮点最低有效位微小扰动
            u32 raw_bits;
            std::memcpy(&raw_bits, &state_b.entities[42].pos_x, 4);
            raw_bits ^= 0x00000001u; // 翻转最低 1 位 (ULP = 1)
            std::memcpy(&state_b.entities[42].pos_x, &raw_bits, 4);
        }

        bool match = harness.VerifyFrameTick(tick, state_b, baseline_snaps[tick - 1], report);
        if (!match) {
            caught = true;
            assert(tick == 500 && "Divergence must be caught at exact perturbation tick 500!");
            
            // 细粒度定位
            bool located = DeterministicReplayHarness::LocateFirstDivergence(tick, state_b, baseline_states[tick - 1], report);
            assert(located && "Divergence must be located!");
            assert(report.entity_idx == 42 && "Divergent entity must be #42!");
            assert(report.component_type_id == 0x0001 && "Component ID must be 0x0001 (Transform)!");
            assert(report.field_offset == 0 && "Field offset must be 0 (pos_x)!");
            assert(report.divergence_type == 1 && "Divergence type must be 1 (POS)!");
            break;
        }
    }

    assert(caught && "Single bit perturbation must be intercepted by Merkle root comparison!");
    std::cout << "  -> Successfully intercepted 1-bit float perturbation at Tick " << report.divergence_tick 
              << " for Entity #" << report.entity_idx << " (Comp: 0x" << std::hex << report.component_type_id 
              << ", Offset: " << std::dec << report.field_offset << ")\n";
    std::cout << "  -> Passed TestSingleBitPerturbationInterception.\n";
}

void TestCrossSeedDivergenceAndRepeatability() {
    std::cout << "[Test 4] Testing Cross-Seed Predictable Divergence & Strict Repeatability...\n";

    StateSnapshot base_state;
    base_state.tick = 0;
    base_state.entities.resize(20);
    for (u32 i = 0; i < 20; ++i) {
        base_state.entities[i] = SimulatedEntityStatePOD{
            .entity_idx = i,
            .pos_x = static_cast<float>(i),
            .pos_y = 0.0f,
            .pos_z = 0.0f,
            .vel_x = 0.0f,
            .vel_y = 0.0f,
            .vel_z = 0.0f,
            .health = 100.0f
        };
    }

    StateSnapshot s1 = base_state;
    StateSnapshot s2 = base_state;
    StateSnapshot s3 = base_state;

    std::mt19937 rng1(999);
    std::mt19937 rng2(999); // 同种子
    std::mt19937 rng3(888); // 异种子

    for (u64 tick = 1; tick <= 1000; ++tick) {
        StepSimulation(s1, rng1, 0.016666f);
        StepSimulation(s2, rng2, 0.016666f);
        StepSimulation(s3, rng3, 0.016666f);

        auto hash1 = DeterministicReplayHarness::ComputeStateMerkleRoot(s1);
        auto hash2 = DeterministicReplayHarness::ComputeStateMerkleRoot(s2);
        auto hash3 = DeterministicReplayHarness::ComputeStateMerkleRoot(s3);

        assert(hash1 == hash2 && "Identical seeds must produce identical state Merkle hashes!");
        assert(hash1 != hash3 && "Different seeds must produce different state Merkle hashes!");
    }

    std::cout << "  -> Verified 1,000 frames identical seed repeatability and cross-seed variance.\n";
    std::cout << "  -> Passed TestCrossSeedDivergenceAndRepeatability.\n";
}

void TestCorruptedSnapshotAndCRCInterception() {
    std::cout << "[Test 5] Testing Corrupted Snapshot and CRC32 Interception (LLD-QA-001 §5)...\n";

    StateSnapshot state;
    state.tick = 100;
    state.entities.push_back(SimulatedEntityStatePOD{ 
        .entity_idx = 1, 
        .pos_x = 1.0f, 
        .pos_y = 0.0f, 
        .pos_z = 0.0f, 
        .vel_x = 0.0f, 
        .vel_y = 0.0f, 
        .vel_z = 0.0f, 
        .health = 100.0f 
    });

    auto snap = DeterministicReplayHarness::RecordSnapshot(100, state);

    // 校验初始 CRC
    u32 valid_crc = protocol::Spec26CRC32::Compute(
        std::span<const u8>(reinterpret_cast<const u8*>(&snap), 48)
    );
    assert(snap.crc32_checksum == valid_crc && "Initial snapshot CRC32 must match!");

    // 人为破坏 1 字节哈希
    snap.merkle_root_hash[0] ^= 0xFF;

    u32 corrupted_crc = protocol::Spec26CRC32::Compute(
        std::span<const u8>(reinterpret_cast<const u8*>(&snap), 48)
    );
    assert(corrupted_crc != snap.crc32_checksum && "Corrupted snapshot CRC must fail validation!");

    DeterministicReplayHarness harness;
    DivergenceReportPOD report{};
    bool match = harness.VerifyFrameTick(100, state, snap, report);
    assert(!match && "Corrupted Merkle root must fail verification!");

    std::cout << "  -> Successfully intercepted corrupted Merkle root and CRC invalidation.\n";
    std::cout << "  -> Passed TestCorruptedSnapshotAndCRCInterception.\n";
}

void TestHighFrequencyReplayStress() {
    std::cout << "[Test 6] Testing High-Frequency Replay Verification Stress (LLD-QA-001 §6.3)...\n";

    constexpr u64 kStressTicks = 10000;
    constexpr u32 kEntities = 200;

    StateSnapshot state;
    state.tick = 0;
    state.entities.resize(kEntities);
    for (u32 i = 0; i < kEntities; ++i) {
        state.entities[i] = SimulatedEntityStatePOD{
            .entity_idx = i,
            .pos_x = static_cast<float>(i * 1.5f),
            .pos_y = 2.0f,
            .pos_z = 3.0f,
            .vel_x = 0.5f,
            .vel_y = 0.0f,
            .vel_z = 0.0f,
            .health = 100.0f
        };
    }

    const auto initial_state = state;
    std::vector<ReplayFrameSnapshotPOD> recorded;
    recorded.reserve(kStressTicks);

    std::mt19937 rng(777);
    for (u64 tick = 1; tick <= kStressTicks; ++tick) {
        StepSimulation(state, rng, 0.016666f);
        recorded.push_back(DeterministicReplayHarness::RecordSnapshot(tick, state));
    }

    DeterministicReplayHarness harness;
    DivergenceReportPOD report{};
    state = initial_state;
    std::mt19937 replay_rng(777);
    double total_us = 0;
    u64 verified_ticks = 0;
    for (u64 tick = 1; tick <= kStressTicks; ++tick) {
        StepSimulation(state, replay_rng, 0.016666f);
        const auto before = std::chrono::steady_clock::now();
        const bool ok = harness.VerifyFrameTick(tick, state, recorded[tick - 1], report);
        const auto after = std::chrono::steady_clock::now();
        total_us += std::chrono::duration<double, std::micro>(after - before).count();
        assert(ok && "Every recorded frame must match the corresponding replay state");
        ++verified_ticks;
    }
    assert(verified_ticks == kStressTicks);
    std::cout << "  -> Verified ticks: " << verified_ticks
              << "; measured verification time: " << total_us / 1000.0 << " ms; average: "
              << total_us / verified_ticks << " us\n";
    WORLDLOOM_CHECK_PERFORMANCE(total_us / verified_ticks <= 15.0 && "Average latency must satisfy <= 15us budget!");

    std::cout << "  -> Passed TestHighFrequencyReplayStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Deterministic Replay & QA Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndPODAssertions();
    TestDeterministicReplayLongRun();
    TestSingleBitPerturbationInterception();
    TestCrossSeedDivergenceAndRepeatability();
    TestCorruptedSnapshotAndCRCInterception();
    TestHighFrequencyReplayStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL DETERMINISTIC REPLAY TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
