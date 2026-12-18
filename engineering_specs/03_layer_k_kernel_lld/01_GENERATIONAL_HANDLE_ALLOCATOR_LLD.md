# [WorldLoom-SPEC-LLD-K01] Layer-K 代数句柄分配器详细设计说明书 (Generational Handle Allocator - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K01`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/03-kernel-world-algebra.md`, `docs/design/20-world-meta-model.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/28-normative-glossary-and-registries.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K01]`, `[Ref: WorldLoom-SPEC-REQ-003 §1, §4.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §3]`  

---

## 1. 代数句柄底层数据结构与内存布局 (Handle Low-Level Memory Layout & Alignment)

本文定义原生参考适配的局部实体句柄和容量。稳定世界身份及历史引用由世界身份记录维护，存储回收和具象化转换同时更新其解析关系。容量压力下的转换遵循[保留契约](../../docs/design/05-world-materialization.md)。

### 1.1 `EntityHandle` 二进制结构与静态断言 (Binary Layout & Static Assertions)
在 WorldLoom 引擎内核中，所有实体必须通过固定 8 字节安全代数句柄 `EntityHandle` 进行全局唯一定位，彻底消除 C++ 裸指针与悬垂引用：

```cpp
// 严格 8 字节紧凑对齐与 64 位无符号整数互转
struct alignas(8) EntityHandle {
    uint32_t index;       // 全局实体槽位索引 (0 ~ 131071) (4B)
    uint32_t generation;  // 代际生命周期计数器 (初始为 1) (4B)

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return generation != 0 && index != UINT32_MAX;
    }

    [[nodiscard]] constexpr uint64_t ToU64() const noexcept {
        return (static_cast<uint64_t>(generation) << 32) | static_cast<uint64_t>(index);
    }

    [[nodiscard]] static constexpr EntityHandle FromU64(uint64_t raw) noexcept {
        return EntityHandle{
            .index = static_cast<uint32_t>(raw & 0xFFFFFFFFULL),
            .generation = static_cast<uint32_t>(raw >> 32)
        };
    }

    constexpr bool operator==(const EntityHandle& other) const noexcept = default;
    constexpr auto operator<=>(const EntityHandle& other) const noexcept = default;
};
static_assert(sizeof(EntityHandle) == 8, "EntityHandle must be exactly 8 bytes");
static_assert(alignof(EntityHandle) == 8, "EntityHandle must have 8-byte alignment");
```

### 1.2 槽位元数据表内存拓扑 (Slot Metadata Table)
分配器维护定长 131,072 个槽位的全局元数据表，强制采用连续物理内存分配（$1.0\text{MB}$）：

```cpp
enum class SlotState : uint8_t {
    SLOT_FREE_UNALLOCATED = 0x00, // 未分配空闲
    SLOT_ACTIVE_ALIVE     = 0x01, // 活跃存活实体
    SLOT_TOMBSTONE_DEAD   = 0x02, // 墓碑状态 (待帧末回收)
    SLOT_OVERFLOW_RETIRED = 0x03  // 代际溢出永久退役
};

template <uint32_t kMaxSlots = 131072>
struct alignas(64) SlotMetadataTable {
    std::array<std::atomic<uint32_t>, kMaxSlots> generations; // 各槽位当前代际 (512KB)
    std::array<std::atomic<uint8_t>, kMaxSlots>  states;      // 各槽位生命周期状态 (128KB)
};
```

---

## 2. 环形空闲队列与无锁分配算法 (Lock-Free FreeQueue & Allocation Pipeline)

### 2.1 环形空闲队列结构体 (Circular FreeQueue)

```cpp
template <uint32_t kCapacity = 131072>
class alignas(64) GenerationalHandleAllocator {
public:
    static_assert((kCapacity & (kCapacity - 1)) == 0, "Capacity must be power of 2");

    GenerationalHandleAllocator() {
        for (uint32_t i = 0; i < kCapacity; ++i) {
            meta_.generations[i].store(1, std::memory_order_relaxed);
            meta_.states[i].store(static_cast<uint8_t>(SlotState::SLOT_FREE_UNALLOCATED), std::memory_order_relaxed);
            free_slots_[i] = i;
        }
        head_.store(0, std::memory_order_relaxed);
        tail_.store(kCapacity, std::memory_order_relaxed);
        free_count_.store(kCapacity, std::memory_order_relaxed);
    }

    // O(1) 极速句柄分配算子
    [[nodiscard]] Result<EntityHandle, ErrorCode> AllocateHandle() noexcept {
        uint32_t current_count = free_count_.load(std::memory_order_relaxed);
        while (current_count > 0) {
            if (free_count_.compare_exchange_weak(
                    current_count, current_count - 1,
                    std::memory_order_acquire, std::memory_order_relaxed)) {
                
                uint32_t h = head_.fetch_add(1, std::memory_order_acq_rel);
                uint32_t slot = free_slots_[h & kMask];
                uint32_t gen = meta_.generations[slot].load(std::memory_order_acquire);

                meta_.states[slot].store(static_cast<uint8_t>(SlotState::SLOT_ACTIVE_ALIVE), std::memory_order_release);
                return EntityHandle{ .index = slot, .generation = gen };
            }
        }
        return MakeError(ErrorCode::ERR_ENTITY_CAPACITY_EXCEEDED);
    }

    // O(1) 句柄释放与代际单调递增推进算子
    [[nodiscard]] ErrorCode FreeHandle(EntityHandle handle) noexcept {
        if (handle.index >= kCapacity) [[unlikely]] {
            return ErrorCode::ERR_HANDLE_OUT_OF_BOUNDS;
        }

        uint32_t current_gen = meta_.generations[handle.index].load(std::memory_order_acquire);
        if (current_gen != handle.generation) [[unlikely]] {
            return ErrorCode::ERR_HANDLE_INVALID; // 已被销毁或 Use-After-Free 拦截
        }

        uint8_t expected_state = static_cast<uint8_t>(SlotState::SLOT_ACTIVE_ALIVE);
        if (!meta_.states[handle.index].compare_exchange_strong(
                expected_state, static_cast<uint8_t>(SlotState::SLOT_TOMBSTONE_DEAD),
                std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return ErrorCode::ERR_HANDLE_INVALID;
        }

        // 代际防回绕安全处理
        if (current_gen >= UINT32_MAX - 1) [[unlikely]] {
            meta_.states[handle.index].store(static_cast<uint8_t>(SlotState::SLOT_OVERFLOW_RETIRED), std::memory_order_release);
            return ErrorCode::SUCCESS; // 槽位永久退役，不压回队列
        }

        // 代际自增并入队
        meta_.generations[handle.index].store(current_gen + 1, std::memory_order_release);
        meta_.states[handle.index].store(static_cast<uint8_t>(SlotState::SLOT_FREE_UNALLOCATED), std::memory_order_release);

        uint32_t t = tail_.fetch_add(1, std::memory_order_acq_rel);
        free_slots_[t & kMask] = handle.index;
        free_count_.fetch_add(1, std::memory_order_release);

        return ErrorCode::SUCCESS;
    }

    // O(1) 句柄有效性极速检验
    [[nodiscard]] bool IsAlive(EntityHandle handle) const noexcept {
        if (handle.index >= kCapacity || !handle.IsValid()) return false;
        uint32_t current_gen = meta_.generations[handle.index].load(std::memory_order_acquire);
        uint8_t current_state = meta_.states[handle.index].load(std::memory_order_acquire);
        return (current_gen == handle.generation) && 
               (current_state == static_cast<uint8_t>(SlotState::SLOT_ACTIVE_ALIVE));
    }

private:
    static constexpr uint32_t kMask = kCapacity - 1;
    SlotMetadataTable<kCapacity> meta_{};
    std::array<uint32_t, kCapacity> free_slots_{};
    alignas(64) std::atomic<uint32_t> head_{0};
    alignas(64) std::atomic<uint32_t> tail_{0};
    alignas(64) std::atomic<uint32_t> free_count_{0};
};
```

---

## 3. 事务性句柄分配与回滚流水线 (Transactional Allocation Pipeline)

### 3.1 事务局部句柄缓冲池 (Local Allocation Buffer)
为了支持 OCC 乐观事务的原子提交与回滚，事务执行器在线程局部维持轻量临时分配缓冲区：

```cpp
struct TransactionalHandleBuffer {
    std::array<EntityHandle, 128> allocated_handles;
    std::array<EntityHandle, 128> freed_handles;
    uint32_t alloc_count = 0;
    uint32_t free_count = 0;

    void Reset() noexcept {
        alloc_count = 0;
        free_count = 0;
    }
};
```

- **事务回滚处理（Transaction Abort Rollback）**：  
  若当前 OCC 事务因读写冲突回滚：
  1. 对 `allocated_handles` 中的所有新句柄立即调用 `FreeHandle()` 撤销分配；
  2. 对 `freed_handles` 中的暂存释放句柄不推进代际，恢复 `SLOT_ACTIVE_ALIVE`，保证全局代数状态严格自洽。

---

## 4. 错误矩阵、防护不变量与自愈策略 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_HANDLE_INVALID` | 访问句柄的 `generation != meta_.generations[index]` | Layer-K / Allocator | P1 (High) | 拦截指针访问，返回 `std::nullopt` 空值，阻断非法内存读写。 |
| `ERR_HANDLE_OUT_OF_BOUNDS` | 传入句柄 `index >= 131072` | Layer-K / Allocator | P0 (Critical) | 拦截越界访问，记录严重安全告警并返回错误码。 |
| `ERR_ENTITY_CAPACITY_EXCEEDED` | 空闲队列 `free_count == 0` | Layer-K / Allocator | P0 (Critical) | 返回容量错误并保留已有实体。调度器可对满足身份、义务、查询及误差保留契约的对象执行抽象转换，取得有效容量后重试原请求。 |
| `ERR_HANDLE_GENERATION_OVERFLOW` | 槽位代际达到 $2^{32}-1$ 上限 | Layer-K / Allocator | P2 (Medium) | 槽位状态标记为 `SLOT_OVERFLOW_RETIRED`，永久退役不再复用。 |

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

### 5.1 真实代际防 Use-After-Free 压力测试夹具 (Test Fixture: UAF Attack Mitigation)
- **测试配置**：
  1. 调用 `AllocateHandle()` 分配句柄 $H_1 = \langle \text{index}=42, \text{gen}=1 \rangle$；
  2. 调用 `FreeHandle(H_1)` 释放该句柄，代际自增为 2；
  3. 再次调用 `AllocateHandle()` 重新复用该槽位，获得 $H_2 = \langle \text{index}=42, \text{gen}=2 \rangle$；
  4. 使用旧句柄 $H_1$ 调用 `IsAlive(H_1)` 与 `FreeHandle(H_1)`；
- **断言门禁**：
  - `IsAlive(H_1)` 严格返回 `false`；
  - `FreeHandle(H_1)` 严格返回 `ERR_HANDLE_INVALID`；
  - `IsAlive(H_2)` 严格返回 `true`，槽位复用数据完全隔离。

### 5.2 真实 8 线程并发无锁分配吞吐压测夹具 (Test Fixture: 8-Thread Concurrency Stress)
- **测试配置**：
  - 启动 8 个并发物理线程，同时执行 1,000,000 次句柄分配与释放；
- **断言门禁**：
  1. 全局分配吞吐量严格 $\ge 50,000,000\,\text{ops/s}$；
  2. 单次分配耗时 P99 延迟严格 $\le 50.0\,\text{ns}$；
  3. ThreadSanitizer（TSan）检出数据竞态（Data Race）数量恒等于 $0$；
  4. 压测完成后 `free_count` 准确回滚至 131,072，零句柄泄漏。

### 5.3 131,072 满容量边界与溢出退役测试夹具 (Test Fixture: Capacity & Overflow Benchmark)
- **测试配置**：
  - 连续调用 `AllocateHandle()` 131,072 次直至耗尽；
  - 第 131,073 次调用分配；
- **断言门禁**：
  1. 第 131,073 次分配精准返回 `ERR_ENTITY_CAPACITY_EXCEEDED`；
  2. 进程物理内存稳定在 $1.0\text{MB}$，无任何非法堆内存增长与段错误崩溃。
