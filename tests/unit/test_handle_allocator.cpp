#include <worldloom/core/types.hpp>
#include <worldloom/core/handle.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/time.hpp>
#include <worldloom/kernel/handle_allocator.hpp>

#include <iostream>
#include <vector>
#include <thread>
#include <chrono>
#include "../support/performance_check.hpp"
#include <cassert>
#include <memory>

using namespace worldloom::core;
using namespace worldloom::kernel;

void TestBasicAllocationAndFree() {
    std::cout << "[Test] Running TestBasicAllocationAndFree...\n";
    GenerationalHandleAllocator<1024> allocator;
    assert(allocator.GetFreeCount() == 1024);
    assert(allocator.GetAllocatedCount() == 0);

    auto h1 = allocator.AllocateHandle();
    assert(h1.has_value());
    assert(h1->IsValid());
    assert(h1->generation == 1);
    assert(allocator.IsAlive(*h1));
    assert(allocator.GetFreeCount() == 1023);
    assert(allocator.GetAllocatedCount() == 1);

    auto h2 = allocator.AllocateHandle();
    assert(h2.has_value());
    assert(h2->IsValid());
    assert(h2->index != h1->index);
    assert(allocator.IsAlive(*h2));
    assert(allocator.GetFreeCount() == 1022);

    ErrorCode err = allocator.FreeHandle(*h1);
    assert(err == ErrorCode::SUCCESS);
    assert(!allocator.IsAlive(*h1));
    assert(allocator.GetFreeCount() == 1023);

    std::cout << "  -> Passed TestBasicAllocationAndFree.\n";
}

void TestUAFMitigationAndSlotReuse() {
    std::cout << "[Test] Running TestUAFMitigationAndSlotReuse...\n";
    GenerationalHandleAllocator<64> allocator;

    // 1. 分配句柄 H1
    auto h1 = allocator.AllocateHandle();
    assert(h1.has_value());
    u32 original_index = h1->index;
    u32 original_gen = h1->generation;
    assert(original_gen == 1);

    // 2. 释放句柄 H1
    ErrorCode free_err = allocator.FreeHandle(*h1);
    assert(free_err == ErrorCode::SUCCESS);
    assert(!allocator.IsAlive(*h1));

    // 3. 多次分配直至槽位复用
    std::vector<EntityHandle> temp_handles;
    EntityHandle reused_handle;
    bool found_reused = false;

    for (int i = 0; i < 128; ++i) {
        auto h = allocator.AllocateHandle();
        if (!h.has_value()) break;
        if (h->index == original_index) {
            reused_handle = *h;
            found_reused = true;
            break;
        }
        temp_handles.push_back(*h);
    }

    assert(found_reused);
    assert(reused_handle.index == original_index);
    assert(reused_handle.generation == original_gen + 1); // 代际递增为 2

    // 4. 断言旧句柄 H1 访问完全失效 (UAF 成功拦截)
    assert(!allocator.IsAlive(*h1));
    assert(allocator.FreeHandle(*h1) == ErrorCode::ERR_HANDLE_GENERATION_MISMATCH);

    // 5. 新句柄正常存活
    assert(allocator.IsAlive(reused_handle));

    // 清理释放
    ErrorCode free_reused_err = allocator.FreeHandle(reused_handle);
    assert(free_reused_err == ErrorCode::SUCCESS);

    for (auto& th : temp_handles) {
        ErrorCode th_err = allocator.FreeHandle(th);
        assert(th_err == ErrorCode::SUCCESS);
    }

    std::cout << "  -> Passed TestUAFMitigationAndSlotReuse.\n";
}

void TestFullCapacityAndExhaustion() {
    std::cout << "[Test] Running TestFullCapacityAndExhaustion (131,072 slots)...\n";
    auto allocator_ptr = std::make_unique<GenerationalHandleAllocator<131072>>();
    auto& allocator = *allocator_ptr;

    assert(allocator.GetFreeCount() == 131072);

    std::vector<EntityHandle> all_handles;
    all_handles.reserve(131072);

    for (usize i = 0; i < 131072; ++i) {
        auto h = allocator.AllocateHandle();
        assert(h.has_value());
        all_handles.push_back(*h);
    }

    assert(allocator.GetFreeCount() == 0);
    assert(allocator.GetAllocatedCount() == 131072);

    // 第 131,073 次分配必须失败返回 nullopt
    auto overflow_h = allocator.AllocateHandle();
    assert(!overflow_h.has_value());

    // 释放全部句柄
    for (const auto& h : all_handles) {
        assert(allocator.IsAlive(h));
        ErrorCode err = allocator.FreeHandle(h);
        assert(err == ErrorCode::SUCCESS);
    }

    assert(allocator.GetFreeCount() == 131072);
    assert(allocator.GetAllocatedCount() == 0);

    std::cout << "  -> Passed TestFullCapacityAndExhaustion.\n";
}

void TestConcurrentMultithreadedStress() {
    std::cout << "[Test] Running TestConcurrentMultithreadedStress (8 Threads, 1,000,000 ops)...\n";
    auto allocator_ptr = std::make_unique<GenerationalHandleAllocator<131072>>();
    auto& allocator = *allocator_ptr;

    constexpr int kNumThreads = 8;
    constexpr int kOpsPerThread = 125000; // 总计 1,000,000 次操作

    std::atomic<bool> start_flag{false};
    std::atomic<u64> total_success_ops{0};
    std::vector<std::thread> threads;

    u64 t_start = GetMonotonicTimeNs();

    for (int t = 0; t < kNumThreads; ++t) {
        threads.emplace_back([&, t]() {
            while (!start_flag.load(std::memory_order_acquire)) {
                // 等待同步触发
            }

            std::vector<EntityHandle> local_handles;
            local_handles.reserve(256);
            u64 local_ops = 0;

            for (int i = 0; i < kOpsPerThread; ++i) {
                if (local_handles.size() < 128) {
                    auto h = allocator.AllocateHandle();
                    if (h.has_value()) {
                        local_handles.push_back(*h);
                        local_ops++;
                    }
                } else {
                    EntityHandle h = local_handles.back();
                    local_handles.pop_back();
                    if (allocator.FreeHandle(h) == ErrorCode::SUCCESS) {
                        local_ops++;
                    }
                }
            }

            // 清理剩余
            for (auto& h : local_handles) {
                if (allocator.FreeHandle(h) == ErrorCode::SUCCESS) {
                    local_ops++;
                }
            }

            total_success_ops.fetch_add(local_ops, std::memory_order_relaxed);
        });
    }

    start_flag.store(true, std::memory_order_release);
    for (auto& th : threads) {
        th.join();
    }

    u64 t_end = GetMonotonicTimeNs();
    f64 elapsed_seconds = static_cast<f64>(t_end - t_start) / 1e9;
    f64 throughput = static_cast<f64>(total_success_ops.load()) / elapsed_seconds;

    std::cout << "  -> Total ops completed: " << total_success_ops.load() 
              << " in " << elapsed_seconds * 1000.0 << " ms.\n";
    std::cout << "  -> Throughput: " << static_cast<u64>(throughput) << " ops/sec.\n";

    WORLDLOOM_CHECK_PERFORMANCE(throughput >= 1000000.0); // 必须具有极高吞吐
    assert(allocator.GetFreeCount() == 131072); // 零句柄泄漏
    assert(allocator.GetAllocatedCount() == 0);

    std::cout << "  -> Passed TestConcurrentMultithreadedStress.\n";
}

void TestTransactionalBufferRollback() {
    std::cout << "[Test] Running TestTransactionalBufferRollback...\n";
    GenerationalHandleAllocator<1024> allocator;
    TransactionalHandleBuffer<128> tx_buf;

    auto h1 = allocator.AllocateHandle();
    auto h2 = allocator.AllocateHandle();
    assert(h1.has_value() && h2.has_value());

    bool rec1 = tx_buf.RecordAlloc(*h1);
    bool rec2 = tx_buf.RecordAlloc(*h2);
    assert(rec1 && rec2);
    assert(allocator.GetFreeCount() == 1022);

    // 触发回滚
    tx_buf.Rollback(allocator);
    assert(!allocator.IsAlive(*h1));
    assert(!allocator.IsAlive(*h2));
    assert(allocator.GetFreeCount() == 1024);

    std::cout << "  -> Passed TestTransactionalBufferRollback.\n";
}

int main() {
    std::cout << "=================================================\n";
    std::cout << "  WorldLoom Kernel Generational Handle Allocator Tests\n";
    std::cout << "=================================================\n";

    TestBasicAllocationAndFree();
    TestUAFMitigationAndSlotReuse();
    TestFullCapacityAndExhaustion();
    TestConcurrentMultithreadedStress();
    TestTransactionalBufferRollback();

    std::cout << "=================================================\n";
    std::cout << "  ALL HANDLE ALLOCATOR TESTS PASSED!\n";
    std::cout << "=================================================\n";
    return 0;
}
