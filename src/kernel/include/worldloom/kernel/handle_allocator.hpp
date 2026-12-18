#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/error_codes.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <optional>
#include <thread>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace worldloom::kernel {

using worldloom::core::EntityHandle;
using worldloom::core::ErrorCode;
using worldloom::core::i32;
using worldloom::core::kCacheLineSize;
using worldloom::core::kMaxEntitiesPerShard;
using worldloom::core::u8;
using worldloom::core::u32;
using worldloom::core::u64;
using worldloom::core::usize;

// 槽位生命周期状态枚举
enum class SlotState : u8 {
    SLOT_FREE_UNALLOCATED = 0x00, // 未分配空闲
    SLOT_ACTIVE_ALIVE     = 0x01, // 活跃存活实体
    SLOT_TOMBSTONE_DEAD   = 0x02, // 墓碑状态 (销毁过渡中)
    SLOT_OVERFLOW_RETIRED = 0x03  // 代际溢出永久退役
};

// 槽位元数据表 (强制 64 字节 CacheLine 对齐)
template <usize kMaxSlots = kMaxEntitiesPerShard>
struct alignas(kCacheLineSize) SlotMetadataTable {
    // Generation and ownership state are one atomic decision.
    // This is in-memory metadata, not a serialized checkpoint layout.
    std::array<std::atomic<u64>, kMaxSlots> ownership;

};

// 代数句柄分配器 (Generational Handle Allocator)
template <usize kCapacity = kMaxEntitiesPerShard>
class alignas(kCacheLineSize) GenerationalHandleAllocator {
private:
    struct FreeCell {
        std::atomic<u32> sequence;
        u32 slot;
    };

public:
    static_assert((kCapacity & (kCapacity - 1)) == 0, "Capacity must be a power of 2");
    static_assert(kCapacity > 0, "Capacity must be greater than zero");
    static_assert(kCapacity < (u64{1} << 31), "Queue capacity must fit the modular half range");
    [[nodiscard]] static constexpr i32 SequenceDifference(u32 a, u32 b) noexcept {
        return static_cast<i32>(a - b);
    }

    GenerationalHandleAllocator() noexcept {
        for (usize i = 0; i < kCapacity; ++i) {
            meta_.ownership[i].store(Pack(1, SlotState::SLOT_FREE_UNALLOCATED), std::memory_order_relaxed);
            free_cells_[i].slot = static_cast<u32>(i);
            free_cells_[i].sequence.store(static_cast<u32>(i + 1), std::memory_order_relaxed); // 初始可被 dequeue (即已填充)
        }
        head_.store(0, std::memory_order_relaxed);
        tail_.store(static_cast<u32>(kCapacity), std::memory_order_relaxed);
        free_count_.store(static_cast<u32>(kCapacity), std::memory_order_relaxed);
    }

    // 严禁拷贝与移动 (单例或受控容器内部管理)
    GenerationalHandleAllocator(const GenerationalHandleAllocator&) = delete;
    GenerationalHandleAllocator& operator=(const GenerationalHandleAllocator&) = delete;
    GenerationalHandleAllocator(GenerationalHandleAllocator&&) = delete;
    GenerationalHandleAllocator& operator=(GenerationalHandleAllocator&&) = delete;

    // O(1) 极速句柄分配算子 (Vyukov MPMC Bounded Queue Dequeue)
    [[nodiscard]] std::optional<EntityHandle> AllocateHandle() noexcept {
        u32 pos = head_.load(std::memory_order_relaxed);
        for (;;) {
            FreeCell& cell = free_cells_[pos & kMask];
            u32 seq = cell.sequence.load(std::memory_order_acquire);
            int32_t diff = SequenceDifference(seq, pos + 1u);

            if (diff == 0) {
                if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    u32 slot = cell.slot;
                    cell.sequence.store(pos + static_cast<u32>(kCapacity), std::memory_order_release);
                    free_count_.fetch_sub(1, std::memory_order_relaxed);

                    u32 gen = Generation(meta_.ownership[slot].load(std::memory_order_acquire));
                    meta_.ownership[slot].store(Pack(gen, SlotState::SLOT_ACTIVE_ALIVE), std::memory_order_release);
                    return EntityHandle(slot, gen);
                }
            } else if (diff < 0) {
                // 队列为空 (容量耗尽)
                return std::nullopt;
            } else {
                pos = head_.load(std::memory_order_relaxed);
            }
        }
    }

    // O(1) 句柄释放与代际单调递增推进算子 (防 Use-After-Free 核心门禁)
    [[nodiscard]] ErrorCode FreeHandle(EntityHandle handle) noexcept {
        if (handle.index >= kCapacity) [[unlikely]] {
            return ErrorCode::ERR_HANDLE_INVALID_INDEX;
        }

        const u32 current_gen = handle.generation;
        u64 expected = Pack(current_gen, SlotState::SLOT_ACTIVE_ALIVE);
        if (!handle.IsValid() || !meta_.ownership[handle.index].compare_exchange_strong(
                expected, Pack(current_gen, SlotState::SLOT_TOMBSTONE_DEAD),
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            return ErrorCode::ERR_HANDLE_GENERATION_MISMATCH;
        }

        // 代际防溢出回绕安全处理 (若达到 2^32-2 则永久退役)
        if (current_gen >= 0xFFFFFFFEu) [[unlikely]] {
            meta_.ownership[handle.index].store(Pack(current_gen, SlotState::SLOT_OVERFLOW_RETIRED), std::memory_order_release);
            return ErrorCode::SUCCESS; // 永久退役，不再压回空闲环
        }

        // 代际自增
        meta_.ownership[handle.index].store(Pack(current_gen + 1, SlotState::SLOT_FREE_UNALLOCATED), std::memory_order_release);

        // Vyukov MPMC Bounded Queue Enqueue (自旋直至完成入队，杜绝丢弃已释放槽位)
        u32 pos = tail_.load(std::memory_order_relaxed);
        for (;;) {
            FreeCell& cell = free_cells_[pos & kMask];
            u32 seq = cell.sequence.load(std::memory_order_acquire);
            int32_t diff = SequenceDifference(seq, pos);

            if (diff == 0) {
                if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    cell.slot = handle.index;
                    cell.sequence.store(pos + 1, std::memory_order_release);
                    free_count_.fetch_add(1, std::memory_order_release);
                    return ErrorCode::SUCCESS;
                }
            } else if (diff < 0) {
                u32 current_tail = tail_.load(std::memory_order_relaxed);
                if (current_tail != pos) {
                    pos = current_tail;
                } else {
#if defined(__x86_64__) || defined(_M_X64)
                    _mm_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
                    __asm__ __volatile__("yield" ::: "memory");
#else
                    std::this_thread::yield();
#endif
                }
            } else {
                pos = tail_.load(std::memory_order_relaxed);
            }
        }
    }

    // O(1) 句柄有效性极速检验
    [[nodiscard]] bool IsAlive(EntityHandle handle) const noexcept {
        if (handle.index >= kCapacity || !handle.IsValid()) return false;
        return meta_.ownership[handle.index].load(std::memory_order_acquire) ==
               Pack(handle.generation, SlotState::SLOT_ACTIVE_ALIVE);
    }

    // 观察性接口
    [[nodiscard]] u32 GetGeneration(u32 index) const noexcept {
        if (index >= kCapacity) return 0;
        return Generation(meta_.ownership[index].load(std::memory_order_acquire));
    }

    [[nodiscard]] SlotState GetState(u32 index) const noexcept {
        if (index >= kCapacity) return SlotState::SLOT_OVERFLOW_RETIRED;
        return static_cast<SlotState>(meta_.ownership[index].load(std::memory_order_acquire) & 0xffu);
    }

    [[nodiscard]] u32 GetFreeCount() const noexcept {
        return free_count_.load(std::memory_order_acquire);
    }

    [[nodiscard]] u32 GetAllocatedCount() const noexcept {
        u32 free_cnt = GetFreeCount();
        return (free_cnt <= kCapacity) ? static_cast<u32>(kCapacity - free_cnt) : 0;
    }

    [[nodiscard]] static constexpr usize Capacity() noexcept {
        return kCapacity;
    }

private:
    [[nodiscard]] static constexpr u64 Pack(u32 generation, SlotState state) noexcept {
        return (static_cast<u64>(generation) << 8) | static_cast<u8>(state);
    }
    [[nodiscard]] static constexpr u32 Generation(u64 ownership) noexcept {
        return static_cast<u32>(ownership >> 8);
    }
    static constexpr u32 kMask = static_cast<u32>(kCapacity - 1);

    SlotMetadataTable<kCapacity> meta_{};
    alignas(kCacheLineSize) std::array<FreeCell, kCapacity> free_cells_{};

    // 独立 CacheLine 消除多核伪共享 (False Sharing)
    alignas(kCacheLineSize) std::atomic<u32> head_{0};
    alignas(kCacheLineSize) std::atomic<u32> tail_{0};
    alignas(kCacheLineSize) std::atomic<u32> free_count_{0};
};

// 事务局部句柄缓冲池 (用于 OCC 乐观事务临时分配与异常回滚)
template <usize kMaxTxHandles = 128>
struct alignas(kCacheLineSize) TransactionalHandleBuffer {
    std::array<EntityHandle, kMaxTxHandles> allocated_handles{};
    std::array<EntityHandle, kMaxTxHandles> freed_handles{};
    u32 alloc_count = 0;
    u32 free_count = 0;

    void Reset() noexcept {
        alloc_count = 0;
        free_count = 0;
    }

    [[nodiscard]] bool RecordAlloc(EntityHandle h) noexcept {
        if (alloc_count >= kMaxTxHandles) return false;
        allocated_handles[alloc_count++] = h;
        return true;
    }

    [[nodiscard]] bool RecordFree(EntityHandle h) noexcept {
        if (free_count >= kMaxTxHandles) return false;
        freed_handles[free_count++] = h;
        return true;
    }

    template <usize kCapacity>
    void Rollback(GenerationalHandleAllocator<kCapacity>& allocator) noexcept {
        // 撤销新分配的句柄
        for (u32 i = 0; i < alloc_count; ++i) {
            (void)allocator.FreeHandle(allocated_handles[i]);
        }
        Reset();
    }
};

} // namespace worldloom::kernel
