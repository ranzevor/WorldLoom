#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/protocol/crc32.hpp"
#include <span>
#include <array>
#include <vector>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cerrno>
#include <random>

namespace worldloom::qa {

enum class ChaosFaultType : core::u16 {
    FAULT_NET_PACKET_DROP    = 0x0001, // 网络数据包随机丢弃
    FAULT_NET_LATENCY_JITTER = 0x0002, // 网络延迟与乱序注入
    FAULT_DISK_IO_ERROR      = 0x0003, // POSIX pwrite 模拟 EIO 故障
    FAULT_DISK_FULL_ENOSPC   = 0x0004, // 磁盘空间耗尽模拟 ENOSPC
    FAULT_WASM_FUEL_EXHAUST  = 0x0005, // 动态驱动死循环消耗 Fuel 熔断
    FAULT_NODE_CRASH_KILL    = 0x0006, // 分片节点进程 SIGKILL 强杀
    FAULT_MEM_CORRUPT        = 0x0007  // 内存位翻转扰动
};

#pragma pack(push, 1)
struct alignas(64) ChaosFaultProfilePOD {
    ChaosFaultType fault_type;           // 故障类型枚举 (2B)
    core::u16      target_subsystem_id;  // 注入目标子系统 (2B)
    core::u32      trigger_start_tick;   // 故障激活世界 Tick (4B)
    core::u32      duration_ticks;       // 故障持续物理 Tick 数 (4B)
    float          probability_rate;     // 触发概率 [0.0, 1.0] (如丢包率) (4B)
    float          latency_jitter_ms;    // 延迟抖动均值 (4B)
    core::i32      injected_errno;       // 注入的 POSIX 错误代码 (4B)
    std::array<core::u8, 40> reserved_padding; // 严格填充补齐至 64 字节 (40B)
};
static_assert(sizeof(ChaosFaultProfilePOD) == 64, "ChaosFaultProfilePOD must be 64 bytes");
static_assert(alignof(ChaosFaultProfilePOD) == 64, "ChaosFaultProfilePOD must have 64-byte alignment");

struct alignas(64) ChaosExecutionReportPOD {
    core::u32 injected_fault_count;      // 注入的故障总数 (4B)
    core::u32 intercepted_events_count;  // 成功拦截并模拟的事件数 (4B)
    core::u32 recovered_events_count;    // 成功自愈恢复的事件数 (4B)
    core::u32 max_recovery_ticks;        // 最大自愈耗时 Tick 数 (4B)
    core::u32 state_divergence_count;    // 发生状态分歧的事件数 (4B)
    core::u32 circuit_breaker_triggers;  // 触发熔断保护的次数 (4B)
    core::u32 p99_latency_during_fault_us;// 故障期间 P99 延迟 (4B)
    core::u32 flags;                     // 状态标志位 (4B)
    std::array<core::u8, 32> reserved_padding; // 严格填充补齐至 64 字节 (32B)
};
static_assert(sizeof(ChaosExecutionReportPOD) == 64, "ChaosExecutionReportPOD must be 64 bytes");
static_assert(alignof(ChaosExecutionReportPOD) == 64, "ChaosExecutionReportPOD must have 64-byte alignment");
#pragma pack(pop)

template <size_t kMaxProfiles = 32>
class ChaosTestHarnessRunner {
public:
    ChaosTestHarnessRunner() noexcept : profiles_{}, active_profiles_count_(0), report_{} {}

    [[nodiscard]] bool AddFaultProfile(const ChaosFaultProfilePOD& profile) noexcept {
        if (active_profiles_count_ >= kMaxProfiles) return false;
        profiles_[active_profiles_count_++] = profile;
        return true;
    }

    void ClearProfiles() noexcept {
        active_profiles_count_ = 0;
        report_ = ChaosExecutionReportPOD{};
    }

    [[nodiscard]] const ChaosExecutionReportPOD& GetReport() const noexcept {
        return report_;
    }

    // 网络层出站数据包拦截 (模拟丢包与延迟抖动)
    [[nodiscard]] bool InterceptOutboundPacket(
        [[maybe_unused]] core::u32 packet_seq, 
        core::u32 current_tick, 
        std::mt19937& rng,
        float& out_jitter_ms
    ) noexcept {
        out_jitter_ms = 0.0f;
        for (size_t i = 0; i < active_profiles_count_; ++i) {
            const auto& prof = profiles_[i];
            if (current_tick >= prof.trigger_start_tick && 
                current_tick < prof.trigger_start_tick + prof.duration_ticks) {
                
                if (prof.fault_type == ChaosFaultType::FAULT_NET_PACKET_DROP) {
                    std::uniform_real_distribution<float> dist(0.0f, 1.0f);
                    if (dist(rng) < prof.probability_rate) {
                        report_.injected_fault_count++;
                        report_.intercepted_events_count++;
                        return false; // 模拟丢弃数据包
                    }
                } else if (prof.fault_type == ChaosFaultType::FAULT_NET_LATENCY_JITTER) {
                    std::uniform_real_distribution<float> jitter_dist(0.0f, prof.latency_jitter_ms);
                    out_jitter_ms += jitter_dist(rng);
                    report_.injected_fault_count++;
                    report_.intercepted_events_count++;
                }
            }
        }
        return true; // 正常放行
    }

    // 存储层 POSIX I/O 写入拦截 (模拟 EIO / ENOSPC 故障)
    [[nodiscard]] core::i32 InterceptDiskWrite(core::u32 current_tick) noexcept {
        for (size_t i = 0; i < active_profiles_count_; ++i) {
            const auto& prof = profiles_[i];
            if (current_tick >= prof.trigger_start_tick && 
                current_tick < prof.trigger_start_tick + prof.duration_ticks) {
                
                if (prof.fault_type == ChaosFaultType::FAULT_DISK_IO_ERROR) {
                    report_.injected_fault_count++;
                    report_.intercepted_events_count++;
                    return prof.injected_errno ? prof.injected_errno : EIO;
                }
                if (prof.fault_type == ChaosFaultType::FAULT_DISK_FULL_ENOSPC) {
                    report_.injected_fault_count++;
                    report_.intercepted_events_count++;
                    return ENOSPC;
                }
            }
        }
        return 0; // 正常无错误
    }

    // Wasm 沙箱执行拦截 (模拟死循环 Fuel 耗尽与熔断)
    [[nodiscard]] bool InterceptWasmExecution(
        core::u32 current_tick,
        core::u64 fuel_limit,
        bool is_infinite_loop,
        core::u64& out_fuel_consumed,
        bool& out_circuit_broken
    ) noexcept {
        out_circuit_broken = false;
        out_fuel_consumed = 0;

        for (size_t i = 0; i < active_profiles_count_; ++i) {
            const auto& prof = profiles_[i];
            if (current_tick >= prof.trigger_start_tick && 
                current_tick < prof.trigger_start_tick + prof.duration_ticks) {
                
                if (prof.fault_type == ChaosFaultType::FAULT_WASM_FUEL_EXHAUST || is_infinite_loop) {
                    report_.injected_fault_count++;
                    report_.intercepted_events_count++;
                    out_fuel_consumed = fuel_limit; // 耗尽燃料
                    out_circuit_broken = true;      // 触发熔断
                    report_.circuit_breaker_triggers++;
                    return false; // 触发 Trap 阻断
                }
            }
        }

        out_fuel_consumed = 1500; // 正常消耗
        return true;
    }

    // 跨服 2PC 节点故障与超时回滚模拟
    [[nodiscard]] bool Intercept2PCSharding(
        core::u32 current_tick,
        [[maybe_unused]] core::u64 transaction_id,
        bool target_node_alive,
        core::u32& out_final_state,
        float& out_bounce_distance
    ) noexcept {
        out_bounce_distance = 0.0f;

        for (size_t i = 0; i < active_profiles_count_; ++i) {
            const auto& prof = profiles_[i];
            if (current_tick >= prof.trigger_start_tick && 
                current_tick < prof.trigger_start_tick + prof.duration_ticks) {
                
                if (prof.fault_type == ChaosFaultType::FAULT_NODE_CRASH_KILL || !target_node_alive) {
                    report_.injected_fault_count++;
                    report_.intercepted_events_count++;
                    // 模拟 500ms 超时回滚自愈 (ABORT)
                    out_final_state = 0x04; // PHASE_ABORT
                    out_bounce_distance = 1.0f; // 沿法向回弹 1.0m
                    report_.recovered_events_count++;
                    return false; // 2PC 未提交成功，触发自愈回滚
                }
            }
        }

        out_final_state = 0x03; // PHASE_COMMIT
        return true;
    }

private:
    std::array<ChaosFaultProfilePOD, kMaxProfiles> profiles_;
    size_t active_profiles_count_;
    ChaosExecutionReportPOD report_;
};

} // namespace worldloom::qa
