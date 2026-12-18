#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/error_codes.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <vector>
#include <algorithm>

namespace worldloom::package {

using namespace worldloom::core;

// Wasm 线性内存页大小 (64KB = 65,536 Bytes)
inline constexpr uint32_t kWasmPageSizeBytes = 65536;
// 单 Mod 最大允许的线性内存页数 (256 页 = 16MB)
inline constexpr uint16_t kMaxWasmPagesAllowed = 256;
// 单 Mod 单帧默认燃油配额 (1,000,000 units ≈ 1.0ms)
inline constexpr uint64_t kDefaultFuelBudgetPerTick = 1'000'000ULL;

// Mod 运行时状态机枚举 (LLD-M01 §3.1)
enum class ModRuntimeState : uint8_t {
    STATE_UNINITIALIZED = 0x00,
    STATE_ACTIVE_RUNNING= 0x01,
    STATE_PAUSED        = 0x02,
    STATE_DISABLED_TRAP = 0x03  // 连续触发 Trap 异常已被永久隔离禁用
};

// 指令燃油开销常数模型 (LLD-M01 §2.1)
namespace FuelCost {
    inline constexpr uint64_t kScalarMathOp = 1;     // 标量算术/位运算 (i32.add, f32.mul, i32.xor)
    inline constexpr uint64_t kMemoryAccess = 3;     // 内存读写指令 (i32.load, f32.store)
    inline constexpr uint64_t kControlFlow  = 2;     // 分支与循环跳转 (br, br_if, loop)
    inline constexpr uint64_t kHostCall     = 10;    // 跨层 Host Call 宿主调用
}

#pragma pack(push, 1)
// 紧凑 Wasm 沙箱实例状态结构体 (严格 Cache-Line 64B 对齐) (LLD-M01 §3.1)
struct alignas(64) WasmSandboxInstancePOD {
    uint32_t        mod_id;                  // Mod 唯一整型 ID (4B)
    uint32_t        mod_version_hash;        // Mod 编译字节码 SHA-256 截断哈希 (4B)
    uint16_t        allocated_pages;         // 当前分配的 64KB 内存页数 (2B)
    uint16_t        max_allowed_pages;       // 最大允许的内存页数 (256 = 16MB) (2B)
    uint64_t        fuel_budget_per_tick;    // 单帧燃油基准配额 (8B)
    uint64_t        fuel_consumed_last_tick; // 上一帧实际消耗燃油 (8B)
    ModRuntimeState runtime_state;           // 运行时状态机枚举 (1B)
    uint8_t         consecutive_trap_count;  // 连续触发 Trap 计数器 (1B)
    uint16_t        reserved_flags;          // 标志位 (2B)
    uint64_t        linear_memory_base_ptr;  // 宿主虚拟地址空间中的线性内存基址 (8B)
    uint8_t         reserved_padding[24];    // 严格填充补齐至 64 字节 (24B)
};
#pragma pack(pop)

static_assert(sizeof(WasmSandboxInstancePOD) == 64, "WasmSandboxInstancePOD must be exactly 64 bytes");
static_assert(alignof(WasmSandboxInstancePOD) == 64, "WasmSandboxInstancePOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<WasmSandboxInstancePOD>, "WasmSandboxInstancePOD must be POD");

// 单 Mod 隔离线性内存物理容器 (支持最大 16MB 连续内存与安全页增长) (LLD-M01 §1.1)
class WasmLinearMemory {
public:
    explicit WasmLinearMemory(uint16_t initial_pages = 16, uint16_t max_pages = kMaxWasmPagesAllowed)
        : allocated_pages_(std::min(initial_pages, std::min(max_pages, kMaxWasmPagesAllowed))),
          max_pages_(std::min(max_pages, kMaxWasmPagesAllowed)) {
        size_t alloc_size = static_cast<size_t>(allocated_pages_) * kWasmPageSizeBytes;
        storage_.resize(alloc_size, 0);
    }

    ~WasmLinearMemory() = default;

    // 内存安全边界检查 (LLD-M01 §1.1)
    [[nodiscard]] inline bool IsRangeValid(uint32_t offset, uint32_t len) const noexcept {
        uint64_t current_size = static_cast<uint64_t>(allocated_pages_) * kWasmPageSizeBytes;
        return (static_cast<uint64_t>(offset) + static_cast<uint64_t>(len)) <= current_size;
    }

    // 线性内存安全读取
    [[nodiscard]] bool ReadBytes(uint32_t offset, void* dst, uint32_t len) const noexcept {
        if (!IsRangeValid(offset, len) || dst == nullptr) [[unlikely]] {
            return false;
        }
        if (len) std::memcpy(dst, storage_.data() + offset, len);
        return true;
    }

    // 线性内存安全写入
    [[nodiscard]] bool WriteBytes(uint32_t offset, const void* src, uint32_t len) noexcept {
        if (!IsRangeValid(offset, len) || src == nullptr) [[unlikely]] {
            return false;
        }
        if (len) std::memcpy(storage_.data() + offset, src, len);
        return true;
    }

    // 动态内存页增长 (memory.grow)
    [[nodiscard]] int32_t GrowPages(uint16_t delta_pages) noexcept {
        if (delta_pages == 0) return static_cast<int32_t>(allocated_pages_);
        if (static_cast<uint32_t>(allocated_pages_) + delta_pages > max_pages_) [[unlikely]] {
            return -1; // 超过 16MB 上限
        }
        uint16_t old_pages = allocated_pages_;
        const auto next_pages = static_cast<uint16_t>(allocated_pages_ + delta_pages);
        try {
            storage_.resize(static_cast<size_t>(next_pages) * kWasmPageSizeBytes, 0);
        } catch (...) { return -1; }
        allocated_pages_ = next_pages;
        return static_cast<int32_t>(old_pages);
    }

    [[nodiscard]] uint8_t* Data() noexcept { return storage_.data(); }
    [[nodiscard]] const uint8_t* Data() const noexcept { return storage_.data(); }
    [[nodiscard]] uint16_t AllocatedPages() const noexcept { return allocated_pages_; }
    [[nodiscard]] uint16_t MaxPages() const noexcept { return max_pages_; }
    void SetMaxAllowedPages(uint16_t max_pages) noexcept {
        max_pages_ = std::min(max_pages, kMaxWasmPagesAllowed);
        if (max_pages_ < allocated_pages_) max_pages_ = allocated_pages_;
    }
    [[nodiscard]] uint32_t SizeBytes() const noexcept { return static_cast<uint32_t>(allocated_pages_) * kWasmPageSizeBytes; }
    [[nodiscard]] uint64_t BaseAddress() const noexcept { return reinterpret_cast<uint64_t>(storage_.data()); }

private:
    uint16_t allocated_pages_;
    uint16_t max_pages_;
    std::vector<uint8_t> storage_;
};

// Wasm 沙箱实例管理器 (LLD-M01 §2, §3)
class WasmSandboxInstance {
public:
    WasmSandboxInstance(
        uint32_t mod_id,
        uint32_t mod_version_hash,
        uint16_t initial_pages = 16,
        uint64_t fuel_budget = kDefaultFuelBudgetPerTick
    )
        : memory_(initial_pages, kMaxWasmPagesAllowed),
          remaining_fuel_(fuel_budget) {
        pod_.mod_id = mod_id;
        pod_.mod_version_hash = mod_version_hash;
        pod_.allocated_pages = memory_.AllocatedPages();
        pod_.max_allowed_pages = kMaxWasmPagesAllowed;
        pod_.fuel_budget_per_tick = fuel_budget;
        pod_.fuel_consumed_last_tick = 0;
        pod_.runtime_state = ModRuntimeState::STATE_ACTIVE_RUNNING;
        pod_.consecutive_trap_count = 0;
        pod_.reserved_flags = 0;
        pod_.linear_memory_base_ptr = memory_.BaseAddress();
        std::memset(pod_.reserved_padding, 0, sizeof(pod_.reserved_padding));
    }

    // 单帧开始重置燃油配额
    void BeginTick() noexcept {
        if (pod_.runtime_state == ModRuntimeState::STATE_DISABLED_TRAP) return;
        remaining_fuel_ = pod_.fuel_budget_per_tick;
        pod_.fuel_consumed_last_tick = 0;
        pod_.linear_memory_base_ptr = memory_.BaseAddress();
        pod_.allocated_pages = memory_.AllocatedPages();
    }

    // 指令燃油计量与消耗算子 (LLD-M01 §2.1)
    [[nodiscard]] bool ConsumeFuel(uint64_t amount) noexcept {
        if (pod_.runtime_state != ModRuntimeState::STATE_ACTIVE_RUNNING) return false;
        if (amount >= remaining_fuel_) {
            pod_.fuel_consumed_last_tick += remaining_fuel_;
            remaining_fuel_ = 0;
            OnTrapTriggered(ErrorCode::ERR_WASM_FUEL_EXHAUSTED);
            return false; // 燃油耗尽触发 Trap 熔断
        }
        remaining_fuel_ -= amount;
        pod_.fuel_consumed_last_tick += amount;
        return true;
    }

    // 捕获 Trap 异常处理
    void OnTrapTriggered(ErrorCode trap_code) noexcept {
        if (pod_.runtime_state != ModRuntimeState::STATE_ACTIVE_RUNNING) return;
        last_trap_code_ = trap_code;
        if (pod_.consecutive_trap_count < 3) ++pod_.consecutive_trap_count;
        if (pod_.consecutive_trap_count >= 3) {
            // 连续 3 帧异常: 永久隔离禁用
            pod_.runtime_state = ModRuntimeState::STATE_DISABLED_TRAP;
        } else {
            pod_.runtime_state = ModRuntimeState::STATE_PAUSED;
        }
    }

    // 成功完成单帧重置 Trap 计数器
    void EndTickSuccess() noexcept {
        if (pod_.runtime_state == ModRuntimeState::STATE_ACTIVE_RUNNING) {
            pod_.consecutive_trap_count = 0;
        }
    }

    // 恢复运行
    void Resume() noexcept {
        if (pod_.runtime_state != ModRuntimeState::STATE_DISABLED_TRAP) {
            pod_.runtime_state = ModRuntimeState::STATE_ACTIVE_RUNNING;
        }
    }

    void SyncPOD() noexcept {
        pod_.allocated_pages = memory_.AllocatedPages();
        pod_.max_allowed_pages = memory_.MaxPages();
        pod_.linear_memory_base_ptr = memory_.BaseAddress();
    }

    [[nodiscard]] WasmSandboxInstancePOD& GetPOD() noexcept { return pod_; }
    [[nodiscard]] const WasmSandboxInstancePOD& GetPOD() const noexcept { return pod_; }
    [[nodiscard]] WasmLinearMemory& GetMemory() noexcept { return memory_; }
    [[nodiscard]] const WasmLinearMemory& GetMemory() const noexcept { return memory_; }
    [[nodiscard]] uint64_t RemainingFuel() const noexcept { return remaining_fuel_; }
    [[nodiscard]] ModRuntimeState State() const noexcept { return pod_.runtime_state; }
    [[nodiscard]] ErrorCode LastTrapCode() const noexcept { return last_trap_code_; }

private:
    WasmSandboxInstancePOD pod_;
    WasmLinearMemory memory_;
    uint64_t remaining_fuel_;
    ErrorCode last_trap_code_ = ErrorCode::SUCCESS;
};

} // namespace worldloom::package
