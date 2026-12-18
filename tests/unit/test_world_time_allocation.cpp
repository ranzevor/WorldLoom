// 单次真实分配失败必须保护世界时间、修订、事件序列和既有状态。
#include <worldloom/kernel/world_runtime.hpp>

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>

namespace {
thread_local bool armed = false;
thread_local std::size_t remaining = 0;
}
void* operator new(std::size_t size) {
    if (armed) {
        if (remaining == 0) { armed = false; throw std::bad_alloc(); }
        --remaining;
    }
    if (void* pointer = std::malloc(size == 0 ? 1 : size)) return pointer;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

int main() {
    using namespace worldloom::core;
    using namespace worldloom::kernel;
    WorldRuntime runtime({91, 1}, 4, 0, 3, 2);
    if (!runtime.CreateEntity({101}, {{1, PropertyValue(i64{20})}}).Succeeded()) return 2;
    const auto before = runtime.ExportCheckpoint();
    Revision delivered = 777;
    ErrorCode code = ErrorCode::SUCCESS;
    bool threw = false;
    armed = true; remaining = 0;
    try { code = runtime.AdvanceTime(1, &delivered); }
    catch (...) { threw = true; }
    armed = false;
    const bool unchanged = runtime.ExportCheckpoint() == before;
    const bool failed = threw || code != ErrorCode::SUCCESS;
    std::printf("allocation_failure=%d checkpoint_unchanged=%d output_unchanged=%d threw=%d\n",
                failed, unchanged, delivered == 777, threw);
    if (!failed || !unchanged || delivered != 777) return 1;
    if (runtime.AdvanceTime(1, &delivered) != ErrorCode::SUCCESS ||
        delivered != before.revision + 1) return 3;
    const auto adopted = runtime.ExportCheckpoint();
    if (adopted.time != 1 || adopted.next_event_id != before.next_event_id + 1 ||
        adopted.events.size() != before.events.size() + 1 ||
        adopted.events.back().event_id != before.next_event_id) return 4;
    if (runtime.AdvanceTime(1) != ErrorCode::SUCCESS ||
        runtime.ExportCheckpoint() != adopted) return 5;
    if (runtime.AdvanceTime(0) != ErrorCode::ERR_WORLD_TIME_REGRESSION ||
        runtime.ExportCheckpoint() != adopted) return 6;
    std::puts("PASS time failure, exact retry, duplicate and regression");
    return 0;
}
