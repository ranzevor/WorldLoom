#include "worldloom/observability/metrics_telemetry.hpp"
#include "worldloom/observability/cryptographic_audit.hpp"
#include <iostream>
#include <cassert>
#include <chrono>
#include <thread>
#include <vector>

using namespace worldloom;
using namespace worldloom::core;
using namespace worldloom::observability;

void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing Telemetry & Audit POD Memory Layout & Alignments (LLD-M05 & M06 §3)...\n";

    static_assert(sizeof(TelemetryMetricSamplePOD) == 64, "TelemetryMetricSamplePOD size must be 64 bytes");
    static_assert(alignof(TelemetryMetricSamplePOD) == 64, "TelemetryMetricSamplePOD alignment must be 64 bytes");

    static_assert(sizeof(AuditLogEntryPOD) == 64, "AuditLogEntryPOD size must be 64 bytes");
    static_assert(alignof(AuditLogEntryPOD) == 64, "AuditLogEntryPOD alignment must be 64 bytes");

    static_assert(sizeof(AuditSectorPOD<64>) == 4096, "AuditSectorPOD size must be 4096 bytes");
    static_assert(alignof(AuditSectorPOD<64>) == 4096, "AuditSectorPOD alignment must be 4096 bytes");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions.\n";
}

void TestTelemetrySamplingBenchmark() {
    std::cout << "[Test 2] Testing 60Hz Telemetry 100,000 Samples High-Frequency Sampling (LLD-M05 §6.1)...\n";

    SynchronizedTelemetryRing<65536> ring;

    TelemetryMetricSamplePOD sample{};
    sample.metric_id = 1001;
    sample.metric_type = MetricType::METRIC_HISTOGRAM;
    sample.stage_id = 3; // DRIVER stage
    sample.flags = 0;
    sample.timestamp_ns = 123456789ULL;
    sample.duration_ns = 1500000ULL; // 1.5ms
    sample.gauge_value = 0.0;
    sample.counter_value = 1;
    sample.actor_guid = 9999ULL;

    auto t_start = std::chrono::steady_clock::now();
    constexpr usize kIterations = 100000;
    for (usize i = 0; i < kIterations; ++i) {
        sample.timestamp_ns += 16666666ULL;
        ring.RecordSample(sample);
    }
    auto t_end = std::chrono::steady_clock::now();

    double elapsed_ns = std::chrono::duration<double, std::nano>(t_end - t_start).count();
    double avg_ns = elapsed_ns / kIterations;

    std::cout << "  -> Total Duration for 100,000 samples: " << elapsed_ns / 1e6 << " ms\n";
    std::cout << "  -> Average Time per RecordSample: " << avg_ns << " ns (Target <= 2.8 ns in native C++)\n";

    assert(ring.GetWriteCursor() == kIterations);

    // 验证异步批量读取
    u64 read_cursor = kIterations - 100;
    std::array<TelemetryMetricSamplePOD, 100> batch{};
    usize read_count = ring.ReadBatch(read_cursor, batch);
    assert(read_count == 100);
    assert(read_cursor == kIterations);

    std::cout << "  -> Passed TestTelemetrySamplingBenchmark.\n";
}

void TestSpikeAlertAndEWMA() {
    std::cout << "[Test 3] Testing Latency Spike Alert & EWMA Smoothing (LLD-M05 §6.2)...\n";

    TelemetryAggregator aggregator;

    // 1. 注入 150 帧基准耗时 1.0ms (1000 us) 进行稳态收敛
    TelemetryMetricSamplePOD sample{};
    sample.metric_id = 2001;
    sample.metric_type = MetricType::METRIC_HISTOGRAM;
    sample.stage_id = 4; // KERNEL stage
    sample.duration_ns = 1000000ULL; // 1000 us

    for (int i = 0; i < 150; ++i) {
        aggregator.ProcessSample(sample);
    }

    double baseline_ewma = aggregator.GetEWMA();
    std::cout << "  -> Baseline EWMA after 150 frames of 1000us: " << baseline_ewma << " us\n";
    assert(baseline_ewma > 950.0 && baseline_ewma < 1050.0);
    assert(aggregator.GetSpikeAlertCount() == 0);

    // 2. 注入 5.0ms (5000 us) 突刺 (大于 3x EWMA 且 > 2000us)
    sample.duration_ns = 5000000ULL;
    aggregator.ProcessSample(sample);

    assert(aggregator.GetSpikeAlertCount() == 1);
    assert(aggregator.GetLastSpikeStage() == 4);
    assert(aggregator.GetLastSpikeDuration() == 5000.0);
    std::cout << "  -> Spike successfully caught! Alert Count = " << aggregator.GetSpikeAlertCount() << "\n";

    // 3. 后续 20 帧恢复 1000us
    sample.duration_ns = 1000000ULL;
    for (int i = 0; i < 20; ++i) {
        aggregator.ProcessSample(sample);
    }

    assert(aggregator.GetSpikeAlertCount() == 1); // 未发生虚假告警
    std::cout << "  -> Converged EWMA after 20 frames recovery: " << aggregator.GetEWMA() << " us\n";

    // 4. 验证 Prometheus 导出格式
    std::string prom_text = aggregator.ExportPrometheusText(3600, 500, 1420.5);
    assert(prom_text.find("worldloom_server_ticks_total 3600") != std::string::npos);
    assert(prom_text.find("worldloom_active_entities_count 500") != std::string::npos);
    assert(prom_text.find("worldloom_frame_spike_alerts_total 1") != std::string::npos);

    std::cout << "  -> Passed TestSpikeAlertAndEWMA.\n";
}

void TestConcurrentTelemetryStress() {
    std::cout << "[Test 4] Testing Multi-Threaded Concurrent Telemetry Stress (LLD-M05 §6.3)...\n";

    SynchronizedTelemetryRing<65536> ring;
    constexpr usize kThreadCount = 16;
    constexpr usize kSamplesPerThread = 20000;

    std::vector<std::thread> threads;
    threads.reserve(kThreadCount);

    auto t_start = std::chrono::steady_clock::now();

    for (usize t = 0; t < kThreadCount; ++t) {
        threads.emplace_back([&ring, t]() {
            TelemetryMetricSamplePOD sample{};
            sample.metric_id = static_cast<u32>(100 + t);
            sample.metric_type = MetricType::METRIC_COUNTER;
            sample.stage_id = static_cast<u8>(t % 6);
            sample.timestamp_ns = 1000ULL * t;
            sample.actor_guid = 10000ULL + t;

            for (usize i = 0; i < kSamplesPerThread; ++i) {
                sample.counter_value = i;
                ring.RecordSample(sample);
            }
        });
    }

    for (auto& th : threads) {
        th.join();
    }

    auto t_end = std::chrono::steady_clock::now();
    double total_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
    usize total_samples = kThreadCount * kSamplesPerThread;
    double throughput = (static_cast<double>(total_samples) / (total_ms / 1000.0));

    std::cout << "  -> 16 Threads 320,000 Total Samples Duration: " << total_ms << " ms\n";
    std::cout << "  -> Throughput: " << throughput << " samples/sec\n";
    assert(ring.GetWriteCursor() == total_samples);

    std::cout << "  -> Passed TestConcurrentTelemetryStress.\n";
}

void TestAuditLogChainInvariant() {
    std::cout << "[Test 5] Testing 1,000 Audit Entries Sequential Hash Chaining (LLD-M06 §6.1)...\n";

    CryptographicAuditLedger ledger;
    std::vector<AuditLogEntryPOD> chain;
    chain.reserve(1000);

    const std::string test_payload = "{\"action\":\"spawn_class\",\"class_name\":\"WarriorUnit\",\"class_id\":1024}";

    auto t_start = std::chrono::steady_clock::now();
    for (u32 tick = 1; tick <= 1000; ++tick) {
        auto entry = ledger.AppendAuditLog(
            AuditOpcode::OP_CREATOR_SPAWN_CLASS,
            888888ULL,
            tick,
            std::span<const u8>(reinterpret_cast<const u8*>(test_payload.data()), test_payload.size())
        );
        chain.push_back(entry);
    }
    auto t_end = std::chrono::steady_clock::now();

    double total_us = std::chrono::duration<double, std::micro>(t_end - t_start).count();
    std::cout << "  -> 1,000 Audit Entries Append & SHA-256 Duration: " << total_us << " us (" << total_us / 1000.0 << " us/entry)\n";

    // 验证整条哈希链
    auto verify_res = ledger.VerifyChainIntegrity(chain);
    assert(verify_res.valid == true);
    assert(verify_res.error_code == ErrorCode::SUCCESS);
    std::cout << "  -> 1,000 Audit Log Hash Chain 100% Validated!\n";

    std::cout << "  -> Passed TestAuditLogChainInvariant.\n";
}

void TestAuditTamperDetection() {
    std::cout << "[Test 6] Testing Single-Bit Tamper Detection Invariant (LLD-M06 §6.2)...\n";

    CryptographicAuditLedger ledger;
    std::vector<AuditLogEntryPOD> chain;
    chain.reserve(1000);

    const std::string payload_template = "{\"admin_op\":\"force_occ_commit\",\"tx_id\":";

    for (u32 tick = 1; tick <= 1000; ++tick) {
        std::string p = payload_template + std::to_string(tick) + "}";
        auto entry = ledger.AppendAuditLog(
            AuditOpcode::OP_OCC_ADMIN_OVERRIDE,
            123456ULL,
            tick,
            std::span<const u8>(reinterpret_cast<const u8*>(p.data()), p.size())
        );
        chain.push_back(entry);
    }

    // 初始验证必须通过
    assert(ledger.VerifyChainIntegrity(chain).valid == true);

    // 人为篡改第 500 条记录 (翻转 action_opcode 中的 1 个比特)
    chain[499].action_opcode ^= 0x0001;

    // 巡检器必须在第 500 或 501 条精准拦截
    auto verify_tampered = ledger.VerifyChainIntegrity(chain);
    assert(verify_tampered.valid == false);
    assert(verify_tampered.error_code == ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH);
    std::cout << "  -> Tampering caught! Corrupted Sequence ID = " << verify_tampered.corrupted_seq_id
              << ", Corrupted Index = " << verify_tampered.corrupted_index << "\n";
    assert(verify_tampered.corrupted_seq_id == 500 || verify_tampered.corrupted_seq_id == 501);

    // 恢复原样后必须重新通过
    chain[499].action_opcode ^= 0x0001;
    assert(ledger.VerifyChainIntegrity(chain).valid == true);

    std::cout << "  -> Passed TestAuditTamperDetection.\n";
}

void Test50kAuditEntriesStress() {
    std::cout << "[Test 7] Testing 50,000 Audit Entries Throughput & Sector Packing Stress (LLD-M06 §6.3)...\n";

    CryptographicAuditLedger ledger;
    constexpr usize kTotalEntries = 50000;
    std::vector<AuditLogEntryPOD> chain;
    chain.reserve(kTotalEntries);

    const std::string payload = "{\"event\":\"2pc_handoff\",\"src\":1,\"dst\":2}";
    auto payload_span = std::span<const u8>(reinterpret_cast<const u8*>(payload.data()), payload.size());

    auto t_start = std::chrono::steady_clock::now();
    for (u32 i = 0; i < kTotalEntries; ++i) {
        auto entry = ledger.AppendAuditLog(
            AuditOpcode::OP_2PC_CROSS_SHARD_TX,
            7777ULL,
            i + 1,
            payload_span
        );
        chain.push_back(entry);
    }
    auto t_end = std::chrono::steady_clock::now();

    double total_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
    double throughput = static_cast<double>(kTotalEntries) / (total_ms / 1000.0);

    std::cout << "  -> 50,000 Entries Generated & Hashed in: " << total_ms << " ms\n";
    std::cout << "  -> Hashing Throughput: " << throughput << " entries/sec (Target >= 50,000 entries/sec)\n";

    // 验证整条 50,000 条记录链
    auto verify_res = ledger.VerifyChainIntegrity(chain);
    assert(verify_res.valid == true);

    // 4KB 扇区打包验证 (50,000 / 64 = 781.25 扇区)
    constexpr usize kSectorCount = (kTotalEntries + 63) / 64;
    std::vector<AuditSectorPOD<64>> sectors(kSectorCount);
    for (usize i = 0; i < kTotalEntries; ++i) {
        sectors[i / 64].entries[i % 64] = chain[i];
    }
    assert(sectors.size() == 782);
    assert(sizeof(AuditSectorPOD<64>) == 4096);

    std::cout << "  -> Passed Test50kAuditEntriesStress.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Metrics Telemetry & Audit Tests\n";
    std::cout << "=================================================\n";

    TestMemoryLayoutAndPODAssertions();
    TestTelemetrySamplingBenchmark();
    TestSpikeAlertAndEWMA();
    TestConcurrentTelemetryStress();
    TestAuditLogChainInvariant();
    TestAuditTamperDetection();
    Test50kAuditEntriesStress();

    std::cout << "=================================================\n";
    std::cout << "  ALL TELEMETRY & AUDIT TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
