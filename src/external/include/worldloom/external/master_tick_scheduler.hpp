#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/time.hpp>
#include <worldloom/core/error_codes.hpp>
#include <array>
#include <string_view>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <thread>
#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace worldloom::external {

using namespace worldloom::core;

// ============================================================================
// 1. 执行阶段与调度层级定义 (Execution Stages & Scheduling Tiers)
// ============================================================================

enum class ExecutionStage : uint8_t {
    STAGE_NETWORK_INGESTION = 0, // 阶段 1: 网络指令摄入 (预算 2.0ms)
    STAGE_SENSORY_PIPELINE  = 1, // 阶段 2: 空间感知管道 (预算 3.0ms)
    STAGE_DRIVER_SIMULATION = 2, // 阶段 3: 驱动算法求解 (预算 5.0ms)
    STAGE_KERNEL_OCC_COMMIT = 3, // 阶段 4: 内核 OCC 仲裁提交 (预算 2.5ms)
    STAGE_NARRATIVE_AGENT   = 4, // 阶段 5: 叙事与智能体决策 (预算 2.5ms)
    STAGE_NETWORK_BROADCAST = 5, // 阶段 6: 网络增量广播 (预算 1.66ms)
    STAGE_COUNT             = 6
};

enum class CircuitBreakerLevel : uint16_t {
    NORMAL               = 0, // 标准多频调度状态
    CIRCUIT_LEVEL_1_WARN = 1, // 连续超时计数达到警戒门槛
    CIRCUIT_LEVEL_2_DEGRADE = 2, // 降低 ShouldRun10Hz 频次并停用 ShouldRun0_1Hz
    CIRCUIT_LEVEL_3_PANIC_RESET = 3 // 单帧超过紧急门槛，重锚时钟并返回错误
};

// ============================================================================
// 2. 调度器上下文紧凑 POD 内存结构 (MasterSchedulerContextPOD: 64 Bytes)
// ============================================================================

#pragma pack(push, 1)
struct alignas(64) MasterSchedulerContextPOD {
    uint64_t current_tick_count;         // 当前控制器的帧计数 (8B)
    uint64_t epoch_start_time_ns;        // 启动时的绝对单调时戳 (8B)
    uint32_t nominal_budget_ns;          // 单帧基准配额 (16,666,666 ns) (4B)
    int32_t  accumulated_drift_ns;       // 累积时钟漂移纳秒 (4B)
    uint32_t last_frame_work_us;         // 上一帧有效工作耗时微秒 (4B)
    uint16_t consecutive_overruns;       // 连续超时帧数计数器 (2B)
    uint16_t circuit_breaker_level;      // 当前熔断降级等级 (2B)
    std::array<uint16_t, 6> stage_work_us;// 6 个执行阶段单帧微秒耗时指标 (12B)
    uint8_t  reserved_padding[20];       // 严格填充补齐至 64 字节 (20B)
};
#pragma pack(pop)

static_assert(sizeof(MasterSchedulerContextPOD) == 64, "MasterSchedulerContextPOD must be exactly 64 bytes");
static_assert(alignof(MasterSchedulerContextPOD) == 64, "MasterSchedulerContextPOD must align to 64 bytes");

// ============================================================================
// 3. 纳秒级单调高精限频器 (HighPrecisionRateLimiter)
// ============================================================================

class HighPrecisionRateLimiter {
public:
    static constexpr uint64_t kDefaultNominalFrameNs = 16'666'666ULL; // 60Hz: 16.666666 ms

    explicit HighPrecisionRateLimiter(uint64_t target_fps = 60) noexcept
        : frame_budget_ns_(target_fps > 0 ? (1'000'000'000ULL / target_fps) : kDefaultNominalFrameNs),
          accumulated_drift_ns_(0),
          current_tick_(0) {
        ResetEpoch();
    }

    void ResetEpoch() noexcept {
        ResetEpochAtTime(GetCurrentMonotonicNs());
    }

    void ResetEpochAtTime(uint64_t new_start_time_ns, uint64_t start_tick = 0) noexcept {
        start_time_ns_ = new_start_time_ns;
        accumulated_drift_ns_ = 0;
        current_tick_ = start_tick;
        epoch_tick_ = start_tick;
    }

    [[nodiscard]] static uint64_t GetCurrentMonotonicNs() noexcept {
        return worldloom::core::GetMonotonicTimeNs();
    }

    // 等待帧截止时刻，返回传入工作耗时换算的微秒数。
    uint32_t SyncFrameEnd(uint64_t work_duration_ns) noexcept {
        ++current_tick_;
        uint64_t now_ns = GetCurrentMonotonicNs();
        uint64_t elapsed_total_ns = now_ns >= start_time_ns_ ? (now_ns - start_time_ns_) : 0;
        uint64_t expected_total_ns = (current_tick_ - epoch_tick_) * frame_budget_ns_;

        int64_t drift_ns = static_cast<int64_t>(elapsed_total_ns) - static_cast<int64_t>(expected_total_ns);
        accumulated_drift_ns_ = static_cast<int32_t>(drift_ns);

        const int64_t sleep_ns = -drift_ns;

        // 混合等待策略: 剩余时间 > 1.5ms 时用标准库定时休眠让出 CPU
        if (sleep_ns > 1'500'000) {
            std::this_thread::sleep_for(std::chrono::nanoseconds(sleep_ns - 1'000'000));
        }

        // 定时休眠后轮询帧截止时刻；x86 使用 pause，其他平台使用 yield。
        while (true) {
            uint64_t curr_ns = GetCurrentMonotonicNs();
            uint64_t curr_elapsed = curr_ns >= start_time_ns_ ? (curr_ns - start_time_ns_) : 0;
            if (curr_elapsed >= expected_total_ns) break;
#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
            _mm_pause(); // x86 高能效自旋停顿
#else
            std::this_thread::yield();
#endif
        }

        return static_cast<uint32_t>(work_duration_ns / 1'000ULL);
    }

    [[nodiscard]] uint64_t GetFrameBudgetNs() const noexcept { return frame_budget_ns_; }
    [[nodiscard]] int32_t GetAccumulatedDriftNs() const noexcept { return accumulated_drift_ns_; }
    [[nodiscard]] uint64_t GetCurrentTick() const noexcept { return current_tick_; }
    [[nodiscard]] uint64_t GetStartEpochNs() const noexcept { return start_time_ns_; }

private:
    uint64_t frame_budget_ns_;
    int32_t  accumulated_drift_ns_;
    uint64_t current_tick_;
    uint64_t epoch_tick_;
    uint64_t start_time_ns_;
};

// ============================================================================
// 4. Kahn DAG 子系统依赖拓扑调度器 (KahnDAGScheduler)
// ============================================================================

template <size_t kMaxNodes = 32>
class KahnDAGScheduler {
public:
    struct DAGNode {
        uint32_t         id;
        std::string_view name;
        ExecutionStage   stage;
        uint32_t         in_degree;
    };

    KahnDAGScheduler() noexcept : node_count_(0), edge_count_(0) {
        nodes_.fill(DAGNode{0, "", ExecutionStage::STAGE_NETWORK_INGESTION, 0});
        adj_matrix_.fill(0);
    }

    [[nodiscard]] ErrorCode RegisterNode(uint32_t id, std::string_view name, ExecutionStage stage) noexcept {
        if (node_count_ >= kMaxNodes) {
            return ErrorCode::ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL;
        }
        for (size_t i = 0; i < node_count_; ++i) {
            if (nodes_[i].id == id) {
                return ErrorCode::ERR_SCHEDULER_DAG_CYCLE_DETECTED; // 重复注册
            }
        }
        nodes_[node_count_++] = DAGNode{id, name, stage, 0};
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] ErrorCode AddDependency(uint32_t from_id, uint32_t to_id) noexcept {
        int32_t from_idx = FindNodeIndex(from_id);
        int32_t to_idx = FindNodeIndex(to_id);
        if (from_idx < 0 || to_idx < 0 || from_idx == to_idx) {
            return ErrorCode::ERR_SCHEDULER_DAG_CYCLE_DETECTED;
        }

        size_t matrix_idx = static_cast<size_t>(from_idx) * kMaxNodes + static_cast<size_t>(to_idx);
        if (adj_matrix_[matrix_idx] == 0) {
            adj_matrix_[matrix_idx] = 1;
            nodes_[to_idx].in_degree++;
            edge_count_++;
        }
        return ErrorCode::SUCCESS;
    }

    // 执行 Kahn 拓扑排序算法，并检测是否存在有向环 (Cycle Detection)
    [[nodiscard]] ErrorCode ComputeTopologicalOrder(std::array<uint32_t, kMaxNodes>& out_order, size_t& out_count) noexcept {
        std::array<uint32_t, kMaxNodes> in_deg{};
        for (size_t i = 0; i < node_count_; ++i) {
            in_deg[i] = nodes_[i].in_degree;
        }

        std::array<size_t, kMaxNodes> queue{};
        size_t q_head = 0;
        size_t q_tail = 0;

        for (size_t i = 0; i < node_count_; ++i) {
            if (in_deg[i] == 0) {
                queue[q_tail++] = i;
            }
        }

        out_count = 0;
        while (q_head < q_tail) {
            size_t curr = queue[q_head++];
            out_order[out_count++] = nodes_[curr].id;

            for (size_t next = 0; next < node_count_; ++next) {
                size_t matrix_idx = curr * kMaxNodes + next;
                if (adj_matrix_[matrix_idx] == 1) {
                    if (--in_deg[next] == 0) {
                        queue[q_tail++] = next;
                    }
                }
            }
        }

        if (out_count < node_count_) {
            return ErrorCode::ERR_SCHEDULER_DAG_CYCLE_DETECTED; // 检测到环路死锁
        }
        return ErrorCode::SUCCESS;
    }

private:
    [[nodiscard]] int32_t FindNodeIndex(uint32_t id) const noexcept {
        for (size_t i = 0; i < node_count_; ++i) {
            if (nodes_[i].id == id) return static_cast<int32_t>(i);
        }
        return -1;
    }

    std::array<DAGNode, kMaxNodes> nodes_;
    std::array<uint8_t, kMaxNodes * kMaxNodes> adj_matrix_;
    size_t node_count_;
    size_t edge_count_;
};

// ============================================================================
// 5. 60Hz 物理主循环权威调度控制器 (MasterTickLoopController)
// ============================================================================

class MasterTickLoopController {
public:
    static constexpr uint32_t kNominalFrameBudgetNs = 16'666'666U; // 16.666666 ms
    static constexpr uint32_t kWarnThresholdUs       = 14'000U;     // 14.0 ms 警戒线
    static constexpr uint32_t kDegradeThresholdUs    = 16'666U;     // 16.66 ms 降级线
    static constexpr uint32_t kPanicThresholdUs      = 25'000U;     // 25.0 ms 紧急熔断线

    MasterTickLoopController() noexcept
        : rate_limiter_(60),
          frame_start_ns_(0) {
        context_ = MasterSchedulerContextPOD{
            .current_tick_count = 0,
            .epoch_start_time_ns = rate_limiter_.GetStartEpochNs(),
            .nominal_budget_ns = kNominalFrameBudgetNs,
            .accumulated_drift_ns = 0,
            .last_frame_work_us = 0,
            .consecutive_overruns = 0,
            .circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::NORMAL),
            .stage_work_us = {0, 0, 0, 0, 0, 0},
            .reserved_padding = {}
        };
    }

    // 开启新帧，记录帧起始纳秒并自增 Tick
    void BeginFrame() noexcept {
        frame_start_ns_ = HighPrecisionRateLimiter::GetCurrentMonotonicNs();
        context_.current_tick_count++;
        for (auto& stage_time : context_.stage_work_us) {
            stage_time = 0;
        }
    }

    // 记录单阶段微秒耗时
    void RecordStageDuration(ExecutionStage stage, uint16_t duration_us) noexcept {
        auto idx = static_cast<size_t>(stage);
        if (idx < static_cast<size_t>(ExecutionStage::STAGE_COUNT)) {
            context_.stage_work_us[idx] = duration_us;
        }
    }

    // 更新熔断等级并限频；非零 custom_work_ns 采用宿主传入的工作耗时。
    [[nodiscard]] ErrorCode EndFrame(uint64_t custom_work_ns = 0) noexcept {
        uint64_t now_ns = HighPrecisionRateLimiter::GetCurrentMonotonicNs();
        uint64_t work_duration_ns = (custom_work_ns > 0) ? custom_work_ns : (now_ns >= frame_start_ns_ ? (now_ns - frame_start_ns_) : 0);
        uint32_t work_us = static_cast<uint32_t>(work_duration_ns / 1'000ULL);
        context_.last_frame_work_us = work_us;

        // 1. 根据当前耗时与连续超时计数更新熔断等级。
        if (work_us > kPanicThresholdUs) {
            // Level 3: 紧急截断熔断
            context_.circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_3_PANIC_RESET);
            context_.consecutive_overruns++;
            TriggerPanicReset();
            return ErrorCode::ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL;
        } else if (work_us > kDegradeThresholdUs) {
            context_.consecutive_overruns++;
            if (context_.consecutive_overruns >= 5) {
                // 当前帧超过降级门槛，且连续超时计数达到 5。
                context_.circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_2_DEGRADE);
            } else if (context_.consecutive_overruns >= 3) {
                // Level 1: 警戒降级 (连续 3 帧超过 14.0ms)
                context_.circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_1_WARN);
            }
        } else if (work_us > kWarnThresholdUs) {
            context_.consecutive_overruns++;
            if (context_.consecutive_overruns >= 3) {
                context_.circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_1_WARN);
            }
        } else {
            // 当前帧不超过 14.0ms：清零连续超时计数并恢复 NORMAL。
            context_.consecutive_overruns = 0;
            context_.circuit_breaker_level = static_cast<uint16_t>(CircuitBreakerLevel::NORMAL);
        }

        // 2. 限频与时钟漂移更新
        rate_limiter_.SyncFrameEnd(work_duration_ns);
        context_.accumulated_drift_ns = rate_limiter_.GetAccumulatedDriftNs();

        return ErrorCode::SUCCESS;
    }

    // 紧急熔断重锚定时钟
    void TriggerPanicReset() noexcept {
        uint64_t now_ns = HighPrecisionRateLimiter::GetCurrentMonotonicNs();
        rate_limiter_.ResetEpochAtTime(now_ns, context_.current_tick_count);
        context_.epoch_start_time_ns = now_ns;
        context_.accumulated_drift_ns = 0;
        context_.consecutive_overruns = 0;
    }

    // Multi-Rate 调度判定
    [[nodiscard]] inline bool ShouldRun60Hz() const noexcept {
        return true; // 每 Tick 必然运行物理层
    }

    [[nodiscard]] inline bool ShouldRun10Hz() const noexcept {
        // 若处于 Level 2 降级模式，10Hz 寻路/感知降频为 5Hz (每 12 Ticks)
        if (context_.circuit_breaker_level >= static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_2_DEGRADE)) {
            return (context_.current_tick_count % 12) == 0;
        }
        return (context_.current_tick_count % 6) == 0; // 标准 10Hz (每 6 Ticks)
    }

    [[nodiscard]] inline bool ShouldRun0_1Hz() const noexcept {
        // 若处于降级模式，暂停 0.1Hz 宏观气象与生态 ODE 计算
        if (context_.circuit_breaker_level >= static_cast<uint16_t>(CircuitBreakerLevel::CIRCUIT_LEVEL_2_DEGRADE)) {
            return false;
        }
        return (context_.current_tick_count % 600) == 0; // 标准 0.1Hz (每 600 Ticks / 10.0s)
    }

    [[nodiscard]] const MasterSchedulerContextPOD& GetContext() const noexcept { return context_; }
    [[nodiscard]] MasterSchedulerContextPOD& GetContextMut() noexcept { return context_; }
    [[nodiscard]] HighPrecisionRateLimiter& GetRateLimiter() noexcept { return rate_limiter_; }

private:
    MasterSchedulerContextPOD context_;
    HighPrecisionRateLimiter  rate_limiter_;
    uint64_t                  frame_start_ns_;
};

} // namespace worldloom::external
