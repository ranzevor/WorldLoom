#include <worldloom/external/master_tick_scheduler.hpp>
#include <iostream>
#include "../support/performance_check.hpp"
#include <cassert>
#include <vector>
#include <cmath>

using namespace worldloom::core;
using namespace worldloom::external;

void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Testing MasterSchedulerContextPOD Memory Layout & Alignments..." << std::endl;

    static_assert(sizeof(MasterSchedulerContextPOD) == 64, "MasterSchedulerContextPOD size must be 64 bytes");
    static_assert(alignof(MasterSchedulerContextPOD) == 64, "MasterSchedulerContextPOD alignment must be 64 bytes");

    MasterSchedulerContextPOD ctx{};
    assert(reinterpret_cast<uintptr_t>(&ctx) % 64 == 0);
    assert(sizeof(ctx.current_tick_count) == 8);
    assert(sizeof(ctx.epoch_start_time_ns) == 8);
    assert(sizeof(ctx.nominal_budget_ns) == 4);
    assert(sizeof(ctx.accumulated_drift_ns) == 4);
    assert(sizeof(ctx.last_frame_work_us) == 4);
    assert(sizeof(ctx.consecutive_overruns) == 2);
    assert(sizeof(ctx.circuit_breaker_level) == 2);
    assert(sizeof(ctx.stage_work_us) == 12);
    assert(sizeof(ctx.reserved_padding) == 20);

    std::cout << "  -> Passed TestMemoryLayoutAndPODAssertions." << std::endl;
}

void TestHighPrecisionRateLimiterStability() {
    std::cout << "[Test 2] Testing HighPrecisionRateLimiter & Clock Stability (LLD §6.1)..." << std::endl;

    HighPrecisionRateLimiter limiter(60);
    uint64_t start_ns = HighPrecisionRateLimiter::GetCurrentMonotonicNs();

    // 运行 30 帧 (0.5s)，每帧模拟 1.0ms 工作负载
    constexpr uint32_t kTestFrames = 30;
    for (uint32_t f = 0; f < kTestFrames; ++f) {
        // 模拟 1.0ms (1,000,000 ns) 工作负载
        limiter.SyncFrameEnd(1'000'000ULL);
    }

    uint64_t end_ns = HighPrecisionRateLimiter::GetCurrentMonotonicNs();
    double total_elapsed_s = static_cast<double>(end_ns - start_ns) / 1e9;
    double expected_s = kTestFrames * (1.0 / 60.0); // 0.500s

    std::cout << "  -> Total Elapsed Time for " << kTestFrames << " frames: " << total_elapsed_s << " s (Expected: " << expected_s << " s)" << std::endl;
    std::cout << "  -> Accumulated Drift: " << limiter.GetAccumulatedDriftNs() << " ns" << std::endl;

    // 沿用原用例的 50ms 累积误差范围。
    // 等待不能提前结束是功能要求；宿主调度造成的额外延迟单独观察。
    assert(total_elapsed_s > expected_s - 0.05);
    WORLDLOOM_CHECK_PERFORMANCE(total_elapsed_s < expected_s + 0.05);

    std::cout << "  -> Passed TestHighPrecisionRateLimiterStability." << std::endl;
}

void TestMultiRateRatioInvariant() {
    std::cout << "[Test 3] Testing Multi-Rate Ratio Invariant (LLD §6.2 Requirement)..." << std::endl;

    MasterTickLoopController controller;
    uint32_t count_60hz = 0;
    uint32_t count_10hz = 0;
    uint32_t count_0_1hz = 0;

    constexpr uint32_t kTestTicks = 600; // 模拟 600 个 Tick (10.0s)
    for (uint32_t t = 0; t < kTestTicks; ++t) {
        controller.BeginFrame();

        if (controller.ShouldRun60Hz()) count_60hz++;
        if (controller.ShouldRun10Hz()) count_10hz++;
        if (controller.ShouldRun0_1Hz()) count_0_1hz++;

        // 快速完成当前帧 (零休眠模拟)
        controller.GetContextMut().last_frame_work_us = 5000; // 5ms
    }

    std::cout << "  -> In 600 Ticks: 60Hz Runs = " << count_60hz 
              << ", 10Hz Runs = " << count_10hz 
              << ", 0.1Hz Runs = " << count_0_1hz << std::endl;

    assert(count_60hz == 600);
    assert(count_10hz == 100);
    assert(count_0_1hz == 1);

    std::cout << "  -> Passed TestMultiRateRatioInvariant." << std::endl;
}

void TestKahnDAGSchedulerAndCycleDetection() {
    std::cout << "[Test 4] Testing Kahn DAG Scheduler & Cycle Detection (LLD §1.1 & §5)..." << std::endl;

    KahnDAGScheduler<8> dag;
    // 注册 6 个阶段
    assert(dag.RegisterNode(1, "NetworkIngest", ExecutionStage::STAGE_NETWORK_INGESTION) == ErrorCode::SUCCESS);
    assert(dag.RegisterNode(2, "SensoryPipeline", ExecutionStage::STAGE_SENSORY_PIPELINE) == ErrorCode::SUCCESS);
    assert(dag.RegisterNode(3, "DriverSimulation", ExecutionStage::STAGE_DRIVER_SIMULATION) == ErrorCode::SUCCESS);
    assert(dag.RegisterNode(4, "KernelOCCCommit", ExecutionStage::STAGE_KERNEL_OCC_COMMIT) == ErrorCode::SUCCESS);
    assert(dag.RegisterNode(5, "NarrativeDecision", ExecutionStage::STAGE_NARRATIVE_AGENT) == ErrorCode::SUCCESS);
    assert(dag.RegisterNode(6, "NetworkBroadcast", ExecutionStage::STAGE_NETWORK_BROADCAST) == ErrorCode::SUCCESS);

    // 建立单向线性依赖
    assert(dag.AddDependency(1, 2) == ErrorCode::SUCCESS);
    assert(dag.AddDependency(2, 3) == ErrorCode::SUCCESS);
    assert(dag.AddDependency(3, 4) == ErrorCode::SUCCESS);
    assert(dag.AddDependency(4, 5) == ErrorCode::SUCCESS);
    assert(dag.AddDependency(5, 6) == ErrorCode::SUCCESS);

    std::array<uint32_t, 8> topo_order{};
    size_t topo_count = 0;
    assert(dag.ComputeTopologicalOrder(topo_order, topo_count) == ErrorCode::SUCCESS);
    assert(topo_count == 6);
    assert(topo_order[0] == 1 && topo_order[1] == 2 && topo_order[2] == 3 &&
           topo_order[3] == 4 && topo_order[5] == 6 && topo_order[4] == 5);

    std::cout << "  -> Successfully verified topological execution order." << std::endl;

    // 测试环路检测 (Cycle Detection)
    KahnDAGScheduler<4> cyclic_dag;
    assert(cyclic_dag.RegisterNode(10, "A", ExecutionStage::STAGE_NETWORK_INGESTION) == ErrorCode::SUCCESS);
    assert(cyclic_dag.RegisterNode(20, "B", ExecutionStage::STAGE_DRIVER_SIMULATION) == ErrorCode::SUCCESS);
    assert(cyclic_dag.RegisterNode(30, "C", ExecutionStage::STAGE_NETWORK_BROADCAST) == ErrorCode::SUCCESS);

    assert(cyclic_dag.AddDependency(10, 20) == ErrorCode::SUCCESS);
    assert(cyclic_dag.AddDependency(20, 30) == ErrorCode::SUCCESS);
    assert(cyclic_dag.AddDependency(30, 10) == ErrorCode::SUCCESS); // 构成环路 A -> B -> C -> A

    std::array<uint32_t, 4> cyclic_order{};
    size_t cyclic_count = 0;
    ErrorCode err = cyclic_dag.ComputeTopologicalOrder(cyclic_order, cyclic_count);
    assert(err == ErrorCode::ERR_SCHEDULER_DAG_CYCLE_DETECTED);
    std::cout << "  -> Successfully intercepted cyclic dependency with ERR_SCHEDULER_DAG_CYCLE_DETECTED." << std::endl;

    std::cout << "  -> Passed TestKahnDAGSchedulerAndCycleDetection." << std::endl;
}

void TestCircuitBreakerOverrunAndRecovery() {
    std::cout << "[Test 5] Testing Three-Tier Circuit Breaker Overrun & Recovery (LLD §4 & §6.3)..." << std::endl;

    MasterTickLoopController controller;

    // 1. 正常状态 (5ms 耗时)
    controller.BeginFrame();
    assert(controller.EndFrame(5'000'000ULL) == ErrorCode::SUCCESS);
    assert(controller.GetContext().circuit_breaker_level == static_cast<uint16_t>(CircuitBreakerLevel::NORMAL));

    // 2. 注入 15ms 耗时连续 3 帧 -> 触发 Level 1 WARN
    for (int i = 0; i < 3; ++i) {
        controller.BeginFrame();
        ErrorCode res = controller.EndFrame(15'000'000ULL);
        assert(res == ErrorCode::SUCCESS);
    }
    assert(controller.GetContext().circuit_breaker_level == static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_1_WARN));
    std::cout << "  -> Level 1 Warn triggered after 3 consecutive 15ms overruns." << std::endl;

    // 3. 连续 5 帧超过 16.66ms (18ms) -> 触发 Level 2 DEGRADE
    for (int i = 0; i < 5; ++i) {
        controller.BeginFrame();
        ErrorCode res = controller.EndFrame(18'000'000ULL);
        assert(res == ErrorCode::SUCCESS);
    }
    assert(controller.GetContext().circuit_breaker_level == static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_2_DEGRADE));
    // 验证 Level 2 模式下 0.1Hz 暂停
    assert(controller.ShouldRun0_1Hz() == false);
    std::cout << "  -> Level 2 Degrade triggered after 5 consecutive 18ms overruns (0.1Hz paused)." << std::endl;

    // 4. 突发 30ms 耗时 -> 触发 Level 3 PANIC RESET
    controller.BeginFrame();
    ErrorCode panic_err = controller.EndFrame(30'000'000ULL);
    assert(panic_err == ErrorCode::ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL);
    assert(controller.GetContext().circuit_breaker_level == static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_3_PANIC_RESET));
    std::cout << "  -> Level 3 Panic Reset triggered after 30ms overrun (ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL)." << std::endl;

    // 5. 恢复正常负载 (8ms 耗时) -> 自动拉回 NORMAL
    controller.BeginFrame();
    ErrorCode normal_err = controller.EndFrame(8'000'000ULL);
    assert(normal_err == ErrorCode::SUCCESS);
    assert(controller.GetContext().circuit_breaker_level == static_cast<uint16_t>(CircuitBreakerLevel::NORMAL));
    std::cout << "  -> Successfully recovered to NORMAL state on nominal workload." << std::endl;

    std::cout << "  -> Passed TestCircuitBreakerOverrunAndRecovery." << std::endl;
}

void TestHighFrequencySchedulerStress() {
    std::cout << "[Test 6] Testing High-Frequency Scheduler Evaluation Stress (LLD §6 Requirement)..." << std::endl;

    MasterTickLoopController controller;
    constexpr uint32_t kStressTicks = 10000;

    auto t0 = std::chrono::high_resolution_clock::now();
    for (uint32_t t = 0; t < kStressTicks; ++t) {
        controller.BeginFrame();
        controller.RecordStageDuration(ExecutionStage::STAGE_NETWORK_INGESTION, 500);
        controller.RecordStageDuration(ExecutionStage::STAGE_SENSORY_PIPELINE, 1000);
        controller.RecordStageDuration(ExecutionStage::STAGE_DRIVER_SIMULATION, 2000);
        controller.RecordStageDuration(ExecutionStage::STAGE_KERNEL_OCC_COMMIT, 800);
        controller.RecordStageDuration(ExecutionStage::STAGE_NARRATIVE_AGENT, 900);
        controller.RecordStageDuration(ExecutionStage::STAGE_NETWORK_BROADCAST, 600);
        controller.GetContextMut().last_frame_work_us = 5800;
        // 快速模拟状态机转移
        if (t % 100 == 0) {
            controller.GetContextMut().consecutive_overruns = 0;
            controller.GetContextMut().circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::NORMAL);
        }
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    double total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double avg_us = (total_ms * 1000.0) / kStressTicks;

    std::cout << "  -> 10,000 Ticks Scheduler Evaluation Total Duration: " << total_ms << " ms" << std::endl;
    std::cout << "  -> Average Overhead per Tick Evaluation: " << avg_us << " us (Requirement <= 1.0 us)" << std::endl;

    WORLDLOOM_CHECK_PERFORMANCE(avg_us < 1.0);
    assert(controller.GetContext().current_tick_count == kStressTicks);

    std::cout << "  -> Passed TestHighFrequencySchedulerStress." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Master Tick Loop Scheduler Tests" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestMemoryLayoutAndPODAssertions();
    TestHighPrecisionRateLimiterStability();
    TestMultiRateRatioInvariant();
    TestKahnDAGSchedulerAndCycleDetection();
    TestCircuitBreakerOverrunAndRecovery();
    TestHighFrequencySchedulerStress();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL TICK SCHEDULER TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
