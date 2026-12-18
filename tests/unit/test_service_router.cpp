#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/time.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/service_router.hpp>
#include "../support/performance_check.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;

namespace {

class SyntheticCapabilityDriver final : public IWorldDriver {
public:
    SyntheticCapabilityDriver(std::string cap_key, std::string name, u32 priority, u64 value, bool fail = false)
        : capability_key_(std::move(cap_key)), name_(std::move(name)), priority_(priority), value_(value), fail_(fail) {}

    ErrorCode Initialize(const WorldDriverInitParams& params) noexcept override {
        priority_ = params.priority;
        return ErrorCode::SUCCESS;
    }

    ErrorCode Step(const WorldDriverContext& /*ctx*/, WorldPatchBatch& out_batch) noexcept override {
        step_count_.fetch_add(1, std::memory_order_relaxed);
        if (fail_) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        return out_batch.PushSet(worldloom::kernel::PersistentIdentity{100}, 1, worldloom::kernel::PropertyValue(value_))
            ? ErrorCode::SUCCESS
            : ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
    }

    ErrorCode Shutdown() noexcept override { return ErrorCode::SUCCESS; }
    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return name_; }
    [[nodiscard]] u32 StepCount() const noexcept { return step_count_.load(std::memory_order_relaxed); }

private:
    std::string capability_key_;
    std::string name_;
    u32 priority_{0};
    u64 value_{0};
    bool fail_{false};
    std::atomic<u32> step_count_{0};
};

void TestPriorityArbitrationAndPipeline() {
    std::cout << "[Test 1] Running TestPriorityArbitrationAndPipeline...\n";

    WorldCapabilityRouter router;
    auto builtin_nav = std::make_shared<SyntheticCapabilityDriver>(
        std::string(CapabilityKeys::kDynamicNavmesh), "BuiltinNav", 50, 50);
    auto mod_nav = std::make_shared<SyntheticCapabilityDriver>(
        std::string(CapabilityKeys::kDynamicNavmesh), "ModNav", 100, 100);
    auto exp_nav = std::make_shared<SyntheticCapabilityDriver>(
        std::string(CapabilityKeys::kDynamicNavmesh), "ExpNav", 75, 75);

    const auto active_only = static_cast<u16>(CapabilityFlags::FLAG_READS_ONLY_ACTIVE_ENTITIES);
    assert(router.RegisterDriver(std::string(CapabilityKeys::kDynamicNavmesh), builtin_nav, 50, active_only) == ErrorCode::SUCCESS);
    assert(router.RegisterDriver(std::string(CapabilityKeys::kDynamicNavmesh), mod_nav, 100, active_only) == ErrorCode::SUCCESS);
    assert(router.ReadsOnlyActiveEntities());
    assert(router.RegisterDriver(std::string(CapabilityKeys::kDynamicNavmesh), exp_nav, 75) == ErrorCode::SUCCESS);
    assert(!router.ReadsOnlyActiveEntities());
    assert(router.RegisterDriver(std::string(CapabilityKeys::kDynamicNavmesh), exp_nav, 75) == ErrorCode::ERR_WORLD_MUTATION_CONFLICT);

    const auto* slot = router.FindSlot(CapabilityKeys::kDynamicNavmesh);
    assert(slot != nullptr && slot->candidates.size() == 3);
    assert(slot->HighestPriority() == 100);
    assert(slot->ActiveDriver() == mod_nav);

    WorldDriverContext ctx{};
    WorldPatchBatch batch;
    assert(router.DispatchCapability(CapabilityKeys::kDynamicNavmesh, ctx, batch) == ErrorCode::SUCCESS);
    assert(batch.Size() == 1 && std::get<u64>(batch.Patches()[0].value.StorageValue()) == 100);

    auto fire_drv = std::make_shared<SyntheticCapabilityDriver>(
        std::string(CapabilityKeys::kCellularFire), "Wildfire", 100, 777);
    assert(router.RegisterDriver(std::string(CapabilityKeys::kCellularFire), fire_drv, 100) == ErrorCode::SUCCESS);
    const std::string_view pipeline[] = {CapabilityKeys::kDynamicNavmesh, CapabilityKeys::kCellularFire};
    WorldPatchBatch piped;
    assert(router.ExecutePipeline(pipeline, ctx, piped) == ErrorCode::SUCCESS);
    assert(piped.Size() == 2);

    std::cout << "  -> Passed TestPriorityArbitrationAndPipeline.\n";
}

void TestManualAndAutoFallback() {
    std::cout << "[Test 2] Running TestManualAndAutoFallback...\n";

    WorldCapabilityRouter router;
    auto broken_high = std::make_shared<SyntheticCapabilityDriver>("custom.cap", "Broken", 200, 999, true);
    auto mid = std::make_shared<SyntheticCapabilityDriver>("custom.cap", "Mid", 100, 100, false);
    auto low = std::make_shared<SyntheticCapabilityDriver>("custom.cap", "Low", 50, 50, false);

    assert(router.RegisterDriver("custom.cap", broken_high, 200) == ErrorCode::SUCCESS);
    assert(router.RegisterDriver("custom.cap", mid, 100) == ErrorCode::SUCCESS);
    assert(router.RegisterDriver("custom.cap", low, 50) == ErrorCode::SUCCESS);

    WorldDriverContext ctx{};
    WorldPatchBatch batch;
    assert(router.DispatchCapability("custom.cap", ctx, batch, false) == ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION);

    // Auto fallback demotes broken_high and dispatches to mid cleanly
    assert(router.DispatchCapability("custom.cap", ctx, batch, true) == ErrorCode::SUCCESS);
    assert(batch.Size() == 1 && std::get<u64>(batch.Patches()[0].value.StorageValue()) == 100);

    // Manual fallback from mid -> low
    assert(router.TriggerFallback("custom.cap", mid.get()) == ErrorCode::SUCCESS);
    batch.Clear();
    assert(router.DispatchCapability("custom.cap", ctx, batch) == ErrorCode::SUCCESS);
    assert(std::get<u64>(batch.Patches()[0].value.StorageValue()) == 50);

    // Cannot fallback past last remaining candidate
    assert(router.TriggerFallback("custom.cap", low.get()) == ErrorCode::ERR_CAPABILITY_FALLBACK_FAILED);
    assert(router.UnregisterDriver("custom.cap", low.get()) == ErrorCode::SUCCESS);
    assert(router.Count() == 0);

    std::cout << "  -> Passed TestManualAndAutoFallback.\n";
}

void TestConcurrentDispatchReads() {
    std::cout << "[Test 3] Running TestConcurrentDispatchReads...\n";

    WorldCapabilityRouter router;
    std::vector<std::string> caps;
    for (u32 i = 0; i < 16; ++i) {
        caps.push_back("cap." + std::to_string(i));
        auto drv = std::make_shared<SyntheticCapabilityDriver>(caps.back(), "Worker", 100, i);
        assert(router.RegisterDriver(caps.back(), drv, 100) == ErrorCode::SUCCESS);
    }

    constexpr int kThreads = 4;
    constexpr int kOpsPerThread = 25000;
    std::atomic<u64> completed{0};
    std::vector<std::thread> threads;
    const u64 t0 = GetMonotonicTimeNs();
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            WorldDriverContext ctx{};
            WorldPatchBatch local;
            u64 ok = 0;
            for (int i = 0; i < kOpsPerThread; ++i) {
                local.Clear();
                if (router.DispatchCapability(caps[(i + t) & 15], ctx, local) == ErrorCode::SUCCESS && local.Size() == 1) {
                    ++ok;
                }
            }
            completed.fetch_add(ok, std::memory_order_relaxed);
        });
    }
    for (auto& th : threads) th.join();
    const u64 t1 = GetMonotonicTimeNs();
    assert(completed.load() == kThreads * kOpsPerThread);
    const f64 ms = static_cast<f64>(t1 - t0) / 1e6;
    std::cout << "  -> " << completed.load() << " dispatches completed in " << ms << " ms.\n";
    WORLDLOOM_CHECK_PERFORMANCE(ms <= 5000.0);
}

} // namespace

int main() {
    TestPriorityArbitrationAndPipeline();
    TestManualAndAutoFallback();
    TestConcurrentDispatchReads();
    std::cout << "ALL SERVICE ROUTER TESTS PASSED!\n";
    return 0;
}
