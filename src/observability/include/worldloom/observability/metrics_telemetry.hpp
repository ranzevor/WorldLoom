#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include <span>
#include <array>
#include <atomic>
#include <thread>
#include <cmath>
#include <algorithm>
#include <string>
#include <sstream>
#include <iomanip>
#include <vector>

namespace worldloom::observability {

enum class MetricType : core::u8 {
    METRIC_COUNTER   = 0x01,
    METRIC_GAUGE     = 0x02,
    METRIC_HISTOGRAM = 0x03
};

#pragma pack(push, 1)
struct alignas(64) TelemetryMetricSamplePOD {
    core::u32  metric_id;          // 指标唯一注册 ID (4B)
    MetricType metric_type;        // 指标类型枚举 (1B)
    core::u8   stage_id;           // 执行阶段 ID (1: NET, 2: SENSORY, 3: DRIVER...) (1B)
    core::u16  flags;              // 标志位 (0x01: OVERRUN_SPIKE) (2B)
    core::u64  timestamp_ns;       // 采样单调纳秒时戳 (8B)
    core::u64  duration_ns;        // 阶段持续时间纳秒 (8B)
    core::f64  gauge_value;        // 仪表盘浮点瞬态值 (8B)
    core::u64  counter_value;      // 计数器单调累加值 (8B)
    core::u64  actor_guid;         // 关联的实体/模块 GUID (8B)
    std::array<core::u8, 16> reserved_padding; // 严格填充补齐至 64 字节 (16B)
};
#pragma pack(pop)
static_assert(sizeof(TelemetryMetricSamplePOD) == 64, "TelemetryMetricSamplePOD must be exactly 64 bytes");
static_assert(alignof(TelemetryMetricSamplePOD) == 64, "TelemetryMetricSamplePOD must have 64-byte alignment");

// Bounded, synchronized multi-writer sampling. Overrun discards oldest samples.
// Readers keep independent cursors. Reset requires callers to reset their cursors.
template <core::usize kCapacity = 65536>
class alignas(64) SynchronizedTelemetryRing {
    static_assert(kCapacity > 0 && (kCapacity & (kCapacity - 1)) == 0, "Capacity must be a nonzero power of two");
    struct Guard {
        std::atomic_flag& flag;
        explicit Guard(std::atomic_flag& value) noexcept : flag(value) {
            while (flag.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
        }
        ~Guard() { flag.clear(std::memory_order_release); }
    };
public:
    SynchronizedTelemetryRing() noexcept = default;
    void RecordSample(const TelemetryMetricSamplePOD& sample) noexcept {
        Guard guard(access_);
        const auto cursor = write_cursor_.load(std::memory_order_relaxed);
        if (cursor == UINT64_MAX) return;
        samples_[cursor & (kCapacity - 1)] = sample;
        write_cursor_.store(cursor + 1, std::memory_order_release);
    }
    [[nodiscard]] core::usize ReadBatch(core::u64& read_cursor, std::span<TelemetryMetricSamplePOD> output) noexcept {
        Guard guard(access_);
        const auto written = write_cursor_.load(std::memory_order_acquire);
        if (read_cursor > written) read_cursor = written;
        const auto oldest = written > kCapacity ? written - kCapacity : 0;
        if (read_cursor < oldest) read_cursor = oldest;
        const auto count = std::min<core::u64>(written - read_cursor, output.size());
        for (core::u64 i = 0; i < count; ++i) output[i] = samples_[(read_cursor + i) & (kCapacity - 1)];
        read_cursor += count;
        return static_cast<core::usize>(count);
    }
    [[nodiscard]] core::u64 GetWriteCursor() const noexcept { return write_cursor_.load(std::memory_order_acquire); }
    void Reset() noexcept {
        Guard guard(access_);
        samples_.fill(TelemetryMetricSamplePOD{});
        write_cursor_.store(0, std::memory_order_release);
    }
private:
    std::array<TelemetryMetricSamplePOD, kCapacity> samples_{};
    alignas(64) std::atomic<core::u64> write_cursor_{0};
    std::atomic_flag access_ = ATOMIC_FLAG_INIT;
};
template <core::usize Capacity = 65536>
using LockFreeTelemetryRing [[deprecated("Use SynchronizedTelemetryRing; sampling is synchronized")]] = SynchronizedTelemetryRing<Capacity>;

class TelemetryAggregator {
public:
    TelemetryAggregator() noexcept
        : ewma_frame_us_(16666.0),
          alpha_(0.05),
          spike_alert_count_(0),
          last_spike_stage_(0),
          last_spike_dur_us_(0.0) {}

    void ProcessSample(const TelemetryMetricSamplePOD& sample) noexcept {
        if (sample.metric_type == MetricType::METRIC_HISTOGRAM) {
            core::f64 dur_us = static_cast<core::f64>(sample.duration_ns) / 1000.0;

            // 1. 突刺检测 (超过平均值 3 倍且大于 2000.0 us)
            if (dur_us > 3.0 * ewma_frame_us_ && dur_us > 2000.0) {
                spike_alert_count_++;
                last_spike_stage_ = sample.stage_id;
                last_spike_dur_us_ = dur_us;
            }

            // 2. 更新 EWMA 滑动平均
            ewma_frame_us_ = alpha_ * dur_us + (1.0 - alpha_) * ewma_frame_us_;
        }
    }

    [[nodiscard]] core::f64 GetEWMA() const noexcept {
        return ewma_frame_us_;
    }

    [[nodiscard]] core::u32 GetSpikeAlertCount() const noexcept {
        return spike_alert_count_;
    }

    [[nodiscard]] core::u8 GetLastSpikeStage() const noexcept {
        return last_spike_stage_;
    }

    [[nodiscard]] core::f64 GetLastSpikeDuration() const noexcept {
        return last_spike_dur_us_;
    }

    // 计算给定样本列表的分位数 (P50, P90, P99)
    struct Quantiles {
        core::f64 p50_us = 0.0;
        core::f64 p90_us = 0.0;
        core::f64 p99_us = 0.0;
        core::f64 max_us = 0.0;
        core::f64 min_us = 0.0;
        core::f64 avg_us = 0.0;
    };

    [[nodiscard]] static Quantiles ComputeQuantiles(std::span<core::f64> sorted_latencies_us) noexcept {
        Quantiles q;
        if (sorted_latencies_us.empty()) return q;

        std::sort(sorted_latencies_us.begin(), sorted_latencies_us.end());

        core::usize n = sorted_latencies_us.size();
        q.min_us = sorted_latencies_us[0];
        q.max_us = sorted_latencies_us[n - 1];

        core::f64 sum = 0.0;
        for (core::f64 v : sorted_latencies_us) sum += v;
        q.avg_us = sum / static_cast<core::f64>(n);

        auto get_percentile = [&](core::f64 p) -> core::f64 {
            core::usize idx = static_cast<core::usize>(std::floor(p * (n - 1)));
            return sorted_latencies_us[std::min(idx, n - 1)];
        };

        q.p50_us = get_percentile(0.50);
        q.p90_us = get_percentile(0.90);
        q.p99_us = get_percentile(0.99);
        return q;
    }

    // 格式化输出 Prometheus 格式监控文本
    [[nodiscard]] std::string ExportPrometheusText(core::u64 total_ticks, core::u64 active_entities, core::f64 p99_frame_us) const {
        std::ostringstream oss;
        oss << "# HELP worldloom_server_ticks_total Total number of server physics ticks completed.\n";
        oss << "# TYPE worldloom_server_ticks_total counter\n";
        oss << "worldloom_server_ticks_total " << total_ticks << "\n";

        oss << "# HELP worldloom_active_entities_count Current number of active entities in world.\n";
        oss << "# TYPE worldloom_active_entities_count gauge\n";
        oss << "worldloom_active_entities_count " << active_entities << "\n";

        oss << "# HELP worldloom_frame_time_ewma_microseconds Exponentially weighted moving average of frame duration.\n";
        oss << "# TYPE worldloom_frame_time_ewma_microseconds gauge\n";
        oss << "worldloom_frame_time_ewma_microseconds " << std::fixed << std::setprecision(2) << ewma_frame_us_ << "\n";

        oss << "# HELP worldloom_frame_time_p99_microseconds 99th percentile frame latency in microseconds.\n";
        oss << "# TYPE worldloom_frame_time_p99_microseconds gauge\n";
        oss << "worldloom_frame_time_p99_microseconds " << std::fixed << std::setprecision(2) << p99_frame_us << "\n";

        oss << "# HELP worldloom_frame_spike_alerts_total Total latency spike alerts triggered.\n";
        oss << "# TYPE worldloom_frame_spike_alerts_total counter\n";
        oss << "worldloom_frame_spike_alerts_total " << spike_alert_count_ << "\n";

        return oss.str();
    }

private:
    core::f64 ewma_frame_us_;
    core::f64 alpha_;
    core::u32 spike_alert_count_;
    core::u8  last_spike_stage_;
    core::f64 last_spike_dur_us_;
};

} // namespace worldloom::observability
