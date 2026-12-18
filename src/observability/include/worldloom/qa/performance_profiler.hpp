#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>

#include <array>
#include <vector>
#include <algorithm>
#include <numeric>
#include <cmath>
#include <cstring>
#include <span>

namespace worldloom::qa {

using namespace worldloom::core;

// 60Hz 权威单帧阶段微秒级预算常量 (LLD-QA-003 §1.1)
namespace FrameBudget {
    inline constexpr uint32_t kMaxFrameTimeUs      = 16666; // 单帧总预算 16.66ms
    inline constexpr uint32_t kStage1NetIngestUs   = 2000;  // S1 网络摄入与 Spec 26 校验: 2.0ms
    inline constexpr uint32_t kStage2SensoryUs     = 3000;  // S2 空间感知视锥与遮挡: 3.0ms
    inline constexpr uint32_t kStage3DriverUs      = 5000;  // S3 驱动层物理与环境算法: 5.0ms
    inline constexpr uint32_t kStage4KernelOCCUs   = 2500;  // S4 内核 OCC 事务仲裁: 2.5ms
    inline constexpr uint32_t kStage5NarrativeUs   = 2500;  // S5 叙事智能与上下文编译: 2.5ms
    inline constexpr uint32_t kStage6BroadcastUs   = 1666;  // S6 网络增量序列化广播: 1.66ms

    inline constexpr uint64_t kMaxTotalMemoryRSS   = 256ULL * 1024ULL * 1024ULL; // 256.0 MB 静态物理内存上限
}

#pragma pack(push, 1)

// 64 字节紧凑性能基准测试结果报告结构体 (严格 64 字节对齐) (LLD-QA-003 §4.1)
struct alignas(64) BenchmarkReportPOD {
    uint64_t total_sampled_frames{0};       // 采样总帧数 (8B)
    uint32_t p50_frame_time_us{0};          // P50 帧耗时微秒 (4B)
    uint32_t p90_frame_time_us{0};          // P90 帧耗时微秒 (4B)
    uint32_t p99_frame_time_us{0};          // P99 帧耗时微秒 (4B)
    uint32_t max_frame_time_us{0};          // 单帧最大尖峰微秒 (4B)
    uint32_t overrun_frame_count{0};        // 超时帧（>16.66ms）数量 (4B)
    uint32_t min_frame_time_us{0};          // 最小单帧耗时微秒 (4B)
    uint64_t memory_rss_bytes{0};           // 物理常驻内存字节数 (8B)
    uint64_t memory_leak_bytes{0};          // 内存泄漏检测字节数 (恒等于0) (8B)
    float    average_fps{0.0f};             // 平均帧率 FPS (4B)
    uint8_t  reserved_padding[12]{0};       // 严格填充补齐至 64 字节 (12B)
};
static_assert(sizeof(BenchmarkReportPOD) == 64, "BenchmarkReportPOD must be exactly 64 bytes");
static_assert(alignof(BenchmarkReportPOD) == 64, "BenchmarkReportPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<BenchmarkReportPOD>, "BenchmarkReportPOD must be POD");

// 64 字节单帧微秒级阶段拆解剖析结构体 (严格 64 字节对齐) (LLD-QA-003 §1.1)
struct alignas(64) PhaseBudgetBreakdownPOD {
    std::array<uint32_t, 6> stage_duration_us{0, 0, 0, 0, 0, 0}; // S1~S6 各阶段耗时微秒 (24B)
    uint32_t total_frame_duration_us{0};                          // 单帧总耗时微秒 (4B)
    uint8_t  overrun_stage_mask{0};                               // 超时阶段位掩码 (1B)
    uint8_t  is_frame_overrun{0};                                 // 是否整帧超时 (1B)
    uint8_t  reserved_padding[34]{0};                             // 严格填充补齐至 64 字节 (34B)
};
static_assert(sizeof(PhaseBudgetBreakdownPOD) == 64, "PhaseBudgetBreakdownPOD must be exactly 64 bytes");
static_assert(alignof(PhaseBudgetBreakdownPOD) == 64, "PhaseBudgetBreakdownPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<PhaseBudgetBreakdownPOD>, "PhaseBudgetBreakdownPOD must be POD");

#pragma pack(pop)

// 高精性能剖析与基准评估采样器 (LLD-QA-003 §4.2)
template <size_t kMaxSamples = 36000> // 支持连续 10 分钟 60Hz 采样
class alignas(64) HighPrecisionProfiler {
public:
    HighPrecisionProfiler() noexcept : sample_count_(0), overrun_count_(0) {
        samples_.fill(0);
    }

    void Reset() noexcept {
        sample_count_ = 0;
        overrun_count_ = 0;
        samples_.fill(0);
    }

    // 记录单帧执行耗时
    inline void RecordFrameSample(uint32_t frame_duration_us) noexcept {
        if (sample_count_ < kMaxSamples) {
            samples_[sample_count_++] = frame_duration_us;
        }
        if (frame_duration_us > FrameBudget::kMaxFrameTimeUs) {
            overrun_count_++;
        }
    }

    // 单帧六阶段预算剖析与越界判定
    [[nodiscard]] static PhaseBudgetBreakdownPOD ProfilePhaseBudget(
        uint32_t s1_net_us,
        uint32_t s2_sensory_us,
        uint32_t s3_driver_us,
        uint32_t s4_kernel_us,
        uint32_t s5_narrative_us,
        uint32_t s6_broadcast_us
    ) noexcept {
        PhaseBudgetBreakdownPOD pod{};
        pod.stage_duration_us[0] = s1_net_us;
        pod.stage_duration_us[1] = s2_sensory_us;
        pod.stage_duration_us[2] = s3_driver_us;
        pod.stage_duration_us[3] = s4_kernel_us;
        pod.stage_duration_us[4] = s5_narrative_us;
        pod.stage_duration_us[5] = s6_broadcast_us;

        pod.total_frame_duration_us = s1_net_us + s2_sensory_us + s3_driver_us + 
                                     s4_kernel_us + s5_narrative_us + s6_broadcast_us;

        uint8_t mask = 0;
        if (s1_net_us > FrameBudget::kStage1NetIngestUs)   mask |= (1 << 0);
        if (s2_sensory_us > FrameBudget::kStage2SensoryUs) mask |= (1 << 1);
        if (s3_driver_us > FrameBudget::kStage3DriverUs)   mask |= (1 << 2);
        if (s4_kernel_us > FrameBudget::kStage4KernelOCCUs) mask |= (1 << 3);
        if (s5_narrative_us > FrameBudget::kStage5NarrativeUs) mask |= (1 << 4);
        if (s6_broadcast_us > FrameBudget::kStage6BroadcastUs) mask |= (1 << 5);

        pod.overrun_stage_mask = mask;
        pod.is_frame_overrun = (pod.total_frame_duration_us > FrameBudget::kMaxFrameTimeUs) ? 1 : 0;

        return pod;
    }

    // 生成性能基准综合报告
    [[nodiscard]] BenchmarkReportPOD GenerateReport(
        uint64_t current_rss_bytes,
        uint64_t leak_bytes = 0
    ) noexcept {
        BenchmarkReportPOD rep{};
        rep.total_sampled_frames = sample_count_;
        rep.overrun_frame_count = overrun_count_;
        rep.memory_rss_bytes = current_rss_bytes;
        rep.memory_leak_bytes = leak_bytes;

        if (sample_count_ == 0) return rep;

        // 原位排序计算精确百分位数
        std::sort(samples_.begin(), samples_.begin() + sample_count_);

        rep.min_frame_time_us = samples_[0];
        rep.p50_frame_time_us = samples_[sample_count_ * 50 / 100];
        rep.p90_frame_time_us = samples_[sample_count_ * 90 / 100];
        rep.p99_frame_time_us = samples_[sample_count_ * 99 / 100];
        rep.max_frame_time_us = samples_[sample_count_ - 1];

        uint64_t sum_us = 0;
        for (size_t i = 0; i < sample_count_; ++i) sum_us += samples_[i];
        float avg_us = static_cast<float>(sum_us) / static_cast<float>(sample_count_);
        rep.average_fps = (avg_us > 0.0f) ? (1'000'000.0f / avg_us) : 0.0f;

        return rep;
    }

    // 计算帧时间方差（Jitter Variance, ms^2）
    [[nodiscard]] double ComputeJitterVarianceMs2() const noexcept {
        if (sample_count_ < 2) return 0.0;

        double sum_ms = 0.0;
        for (size_t i = 0; i < sample_count_; ++i) {
            sum_ms += static_cast<double>(samples_[i]) / 1000.0;
        }
        double mean_ms = sum_ms / static_cast<double>(sample_count_);

        double var_sum = 0.0;
        for (size_t i = 0; i < sample_count_; ++i) {
            double diff = (static_cast<double>(samples_[i]) / 1000.0) - mean_ms;
            var_sum += diff * diff;
        }
        return var_sum / static_cast<double>(sample_count_);
    }

    // 校验是否符合性能门禁 (LLD-QA-003 §1.2 & §3.1)
    [[nodiscard]] static bool ValidateConformance(
        const BenchmarkReportPOD& report,
        double jitter_var_ms2
    ) noexcept {
        if (report.total_sampled_frames == 0 || report.overrun_frame_count > report.total_sampled_frames ||
            !std::isfinite(jitter_var_ms2) || jitter_var_ms2 < 0 ||
            report.p50_frame_time_us > report.p90_frame_time_us ||
            report.p90_frame_time_us > report.p99_frame_time_us) return false;

        // 1. 百分位数门禁
        if (report.p50_frame_time_us > 12500) return false;
        if (report.p90_frame_time_us > 14000) return false;
        if (report.p99_frame_time_us > 15500) return false;

        // 2. 超时帧率门禁 (<= 0.01%)
        if (report.total_sampled_frames > 0) {
            double overrun_rate = static_cast<double>(report.overrun_frame_count) / static_cast<double>(report.total_sampled_frames);
            if (overrun_rate > 0.0001) return false;
        }

        // 3. 内存与泄漏门禁
        if (report.memory_rss_bytes > FrameBudget::kMaxTotalMemoryRSS) return false;
        if (report.memory_leak_bytes != 0) return false;

        // 4. 抖动方差门禁 (<= 0.05 ms^2)
        if (jitter_var_ms2 > 0.05) return false;

        return true;
    }

    [[nodiscard]] size_t GetSampleCount() const noexcept { return sample_count_; }
    [[nodiscard]] uint32_t GetOverrunCount() const noexcept { return overrun_count_; }

private:
    std::array<uint32_t, kMaxSamples> samples_;
    size_t sample_count_;
    uint32_t overrun_count_;
};

} // namespace worldloom::qa
