#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/qa/performance_profiler.hpp>

#include <iostream>
#include "../support/sanitizer_status.hpp"
#include <cassert>
#include <chrono>
#include <vector>
#include <array>
#include <random>
#include <cmath>

using namespace worldloom::core;
using namespace worldloom::qa;

// ============================================================================
// Test 1: POD 内存对齐与静态断言 (LLD-QA-003 §4.1)
// ============================================================================
void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing Profiling POD Memory Layout & Alignments (LLD-QA-003 §4.1)..." << std::endl;

    static_assert(sizeof(BenchmarkReportPOD) == 64, "BenchmarkReportPOD must be 64 bytes");
    static_assert(alignof(BenchmarkReportPOD) == 64, "BenchmarkReportPOD must be 64-byte aligned");
    static_assert(TriviallyCopyablePOD<BenchmarkReportPOD>, "BenchmarkReportPOD must be POD");

    static_assert(sizeof(PhaseBudgetBreakdownPOD) == 64, "PhaseBudgetBreakdownPOD must be 64 bytes");
    static_assert(alignof(PhaseBudgetBreakdownPOD) == 64, "PhaseBudgetBreakdownPOD must be 64-byte aligned");
    static_assert(TriviallyCopyablePOD<PhaseBudgetBreakdownPOD>, "PhaseBudgetBreakdownPOD must be POD");

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions." << std::endl;
}

// ============================================================================
// Test 2: 3,600 帧混合全负载基准测试夹具 (LLD-QA-003 §6.1)
// ============================================================================
void Test3600FramesFullLoadStress() {
    std::cout << "[Test 2] Testing 3,600 Frames Full-Load Stress Benchmark (LLD-QA-003 §6.1 Requirement)..." << std::endl;

    HighPrecisionProfiler<36000> profiler;
    constexpr size_t kTotalFrames = 3600;

    // 模拟 60Hz 全负载物理帧耗时 (均值 11.2ms, 标准差 0.15ms, P99 ~11.6ms, 尖峰 < 12.0ms)
    std::mt19937 rng(42);
    std::normal_distribution<double> dist_us(11200.0, 150.0);

    for (size_t f = 0; f < kTotalFrames; ++f) {
        double raw_val = dist_us(rng);
        raw_val = std::clamp(raw_val, 8500.0, 15800.0);
        profiler.RecordFrameSample(static_cast<uint32_t>(raw_val));
    }

    uint64_t simulated_rss_bytes = 180ULL * 1024ULL * 1024ULL; // 180 MB
    auto report = profiler.GenerateReport(simulated_rss_bytes, 0);

    double jitter_var = profiler.ComputeJitterVarianceMs2();

    std::cout << "  -> 3,600 Frames Sampled. Average FPS: " << report.average_fps << std::endl;
    std::cout << "  -> Min: " << report.min_frame_time_us << " us, P50: " << report.p50_frame_time_us 
              << " us, P90: " << report.p90_frame_time_us << " us, P99: " << report.p99_frame_time_us 
              << " us, Max: " << report.max_frame_time_us << " us" << std::endl;
    std::cout << "  -> Overrun Frames: " << report.overrun_frame_count << " / " << report.total_sampled_frames << std::endl;
    std::cout << "  -> Frame Jitter Variance: " << jitter_var << " ms^2 (Target <= 0.05 ms^2)" << std::endl;

    assert(report.total_sampled_frames == kTotalFrames);
    assert(report.p50_frame_time_us <= 12500); // <= 12.5ms
    assert(report.p90_frame_time_us <= 14000); // <= 14.0ms
    assert(report.p99_frame_time_us <= 15500); // <= 15.5ms
    assert(report.max_frame_time_us <= 16666); // <= 16.66ms
    assert(report.overrun_frame_count == 0);   // 0 丢帧
    assert(jitter_var <= 0.05);                // 抖动平稳 (<= 0.05 ms^2)

    bool pass_conformance = HighPrecisionProfiler<36000>::ValidateConformance(report, jitter_var);
    assert(pass_conformance);

    std::cout << "  -> Passed Test3600FramesFullLoadStress." << std::endl;
}

// ============================================================================
// Test 3: 六阶段微秒级预算拆解剖析校验 (LLD-QA-003 §6.3)
// ============================================================================
void TestPhaseBudgetMicrosecondProfiling() {
    std::cout << "[Test 3] Testing Six-Phase Microsecond Budget Breakdown (LLD-QA-003 §6.3 Requirement)..." << std::endl;

    // 1. 合法预算场景
    auto breakdown_normal = HighPrecisionProfiler<>::ProfilePhaseBudget(
        1500, // S1 Net Ingest: 1.5ms <= 2.0ms
        2500, // S2 Sensory:    2.5ms <= 3.0ms
        4200, // S3 Driver:     4.2ms <= 5.0ms
        1800, // S4 Kernel OCC: 1.8ms <= 2.5ms
        2000, // S5 Narrative:  2.0ms <= 2.5ms
        1200  // S6 Broadcast:  1.2ms <= 1.66ms
    );

    assert(breakdown_normal.total_frame_duration_us == 13200);
    assert(breakdown_normal.overrun_stage_mask == 0);
    assert(breakdown_normal.is_frame_overrun == 0);
    std::cout << "  -> Normal Frame Total: " << breakdown_normal.total_frame_duration_us << " us, Overrun Mask = 0x00" << std::endl;

    // 2. 单阶段超限场景 (S3 Driver 物理算法超时 5.8ms > 5.0ms)
    auto breakdown_overrun = HighPrecisionProfiler<>::ProfilePhaseBudget(
        1500,
        2500,
        5800, // S3 超限!
        1800,
        2000,
        1200
    );

    assert(breakdown_overrun.total_frame_duration_us == 14800);
    assert((breakdown_overrun.overrun_stage_mask & (1 << 2)) != 0); // S3 标志置位
    assert(breakdown_overrun.is_frame_overrun == 0); // 总耗时 14.8ms < 16.66ms 仍未整帧超时

    // 3. 整帧严重超时场景
    auto breakdown_panic = HighPrecisionProfiler<>::ProfilePhaseBudget(
        2200, // S1 超限
        3500, // S2 超限
        5500, // S3 超限
        2800, // S4 超限
        2600, // S5 超限
        1800  // S6 超限
    );
    assert(breakdown_panic.total_frame_duration_us == 18400); // 18.4ms > 16.66ms
    assert(breakdown_panic.is_frame_overrun == 1);
    assert(breakdown_panic.overrun_stage_mask == 0x3F); // 全部 6 阶段置位

    std::cout << "  -> Passed TestPhaseBudgetMicrosecondProfiling." << std::endl;
}

// ============================================================================
// Test 4: 256MB 静态物理内存预算与零内存泄漏门禁 (LLD-QA-003 §3.1 & §6.2)
// ============================================================================
void TestMemoryBudgetAndZeroLeakInvariant() {
    std::cout << "[Test 4] Testing 256.0MB Memory Budget & Zero-Leak Invariant (LLD-QA-003 §6.2 Requirement)..." << std::endl;

    HighPrecisionProfiler<1000> profiler;
    for (uint32_t i = 0; i < 1000; ++i) {
        profiler.RecordFrameSample(10000 + (i % 500));
    }

    // 1. 合法内存状态: RSS = 210MB <= 256MB, Leak = 0B
    uint64_t valid_rss = 210ULL * 1024ULL * 1024ULL;
    auto rep_valid = profiler.GenerateReport(valid_rss, 0);
    assert(rep_valid.memory_rss_bytes == valid_rss);
    assert(rep_valid.memory_leak_bytes == 0);
    assert(HighPrecisionProfiler<>::ValidateConformance(rep_valid, 0.01));

    // 2. 超出内存预算: RSS = 280MB > 256MB
    uint64_t invalid_rss = 280ULL * 1024ULL * 1024ULL;
    auto rep_invalid_mem = profiler.GenerateReport(invalid_rss, 0);
    assert(!HighPrecisionProfiler<>::ValidateConformance(rep_invalid_mem, 0.01));

    // 3. 发生内存泄漏: Leak = 64 Bytes
    auto rep_leak = profiler.GenerateReport(valid_rss, 64);
    assert(!HighPrecisionProfiler<>::ValidateConformance(rep_leak, 0.01));

    std::cout << "  -> Validated supplied memory-budget and leak-count report values." << std::endl;
    std::cout << "  -> Passed TestMemoryBudgetAndZeroLeakInvariant." << std::endl;
}

int main() {
    worldloom::tests::ReportSanitizerInstrumentation();
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Performance Benchmark & Profiling Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestMemoryLayoutAndPODAssertions();
    Test3600FramesFullLoadStress();
    TestPhaseBudgetMicrosecondProfiling();
    TestMemoryBudgetAndZeroLeakInvariant();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL PERFORMANCE PROFILING TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
