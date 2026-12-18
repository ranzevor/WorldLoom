#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/core/time.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <iostream>
#include <limits>
#include <memory>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::kernel;

namespace {

class BaselineMoveDriver final : public IWorldDriver {
public:
    explicit BaselineMoveDriver(std::shared_ptr<bool> shutdown_probe = {}) noexcept
        : shutdown_probe_(std::move(shutdown_probe)) {}

    ErrorCode Initialize(const WorldDriverInitParams& params) noexcept override {
        capability_key_ = params.capability_key;
        priority_ = params.priority;
        initialized_ = true;
        return ErrorCode::SUCCESS;
    }

    ErrorCode Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept override {
        if (!initialized_) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        const auto* entities = ctx.GetExtension<std::vector<PersistentIdentity>>("active_entities");
        if (!entities) return ErrorCode::SUCCESS;
        try {
            out_batch.Reserve(entities->size());
            for (const auto id : *entities) {
                if (!out_batch.PushAdd(id, 1, PropertyValue(1.0 * ctx.delta_time))) {
                    return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
                }
            }
            return ErrorCode::SUCCESS;
        } catch (...) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
    }

    ErrorCode Shutdown() noexcept override {
        initialized_ = false;
        if (shutdown_probe_) *shutdown_probe_ = true;
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return "BaselineMoveDriver_v1"; }

private:
    std::string capability_key_{"physics.move"};
    u32 priority_{100};
    bool initialized_{false};
    std::shared_ptr<bool> shutdown_probe_;
};

class EnhancedMoveDriver final : public IWorldDriver {
public:
    ErrorCode Initialize(const WorldDriverInitParams& params) noexcept override {
        capability_key_ = params.capability_key;
        priority_ = params.priority;
        initialized_ = true;
        return ErrorCode::SUCCESS;
    }

    ErrorCode Step(const WorldDriverContext& ctx, WorldPatchBatch& out_batch) noexcept override {
        if (!initialized_) return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        const auto* entities = ctx.GetExtension<std::vector<PersistentIdentity>>("active_entities");
        if (!entities) return ErrorCode::SUCCESS;
        try {
            out_batch.Reserve(entities->size());
            for (const auto id : *entities) {
                if (!out_batch.PushAdd(id, 1, PropertyValue(2.5 * ctx.delta_time))) {
                    return ErrorCode::ERR_PATCH_INVALID_DATA_TYPE;
                }
            }
            return ErrorCode::SUCCESS;
        } catch (...) {
            return ErrorCode::ERR_DRIVER_SANDBOX_VIOLATION;
        }
    }

    ErrorCode Shutdown() noexcept override {
        initialized_ = false;
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] std::string_view GetCapabilityKey() const noexcept override { return capability_key_; }
    [[nodiscard]] u32 GetPriority() const noexcept override { return priority_; }
    [[nodiscard]] std::string_view GetDriverName() const noexcept override { return "EnhancedMoveDriver_v2"; }

private:
    std::string capability_key_{"physics.move"};
    u32 priority_{200};
    bool initialized_{false};
};

void TestFieldPatchValidationAndBatchApply() {
    std::cout << "[Test 1] Running TestFieldPatchValidationAndBatchApply...\n";

    WorldFieldPatch bad{};
    assert(bad.Validate() == ErrorCode::ERR_PATCH_ENTITY_HANDLE_EXPIRED);
    bad.entity = PersistentIdentity{1};
    assert(bad.Validate() == ErrorCode::ERR_PATCH_FIELD_RANGE_INVALID);
    bad.field_id = 1;
    assert(bad.Validate() == ErrorCode::ERR_PATCH_INVALID_DATA_TYPE);
    bad.value = PropertyValue(std::numeric_limits<f64>::quiet_NaN());
    assert(bad.Validate() == ErrorCode::ERR_PATCH_NONFINITE_VALUE);
    bad.value = PropertyValue(std::string("ok"));
    bad.op = WorldPatchOp::ADD;
    assert(bad.Validate() == ErrorCode::ERR_PATCH_INVALID_OPCODE);

    WorldRuntime runtime(WorldAddress{1, 1});
    const PersistentIdentity e1{10};
    assert(runtime.CreateEntity(e1).Succeeded());

    WorldPatchBatch batch;
    assert(batch.PushSet(e1, 1, PropertyValue(10.0)));
    assert(batch.PushAdd(e1, 1, PropertyValue(5.5)));
    assert(batch.PushSet(e1, 2, PropertyValue(static_cast<u64>(0x05))));
    assert(batch.Push(WorldFieldPatch{e1, 2, WorldPatchOp::BIT_OR, PropertyValue(static_cast<u64>(0x0A))}));

    const auto receipt = batch.ApplyToRuntime(runtime, 1001, e1);
    assert(receipt.Succeeded());
    assert(std::get<f64>(runtime.ReadField(e1, 1)->StorageValue()) == 15.5);
    assert(std::get<u64>(runtime.ReadField(e1, 2)->StorageValue()) == 0x0Fu);

    std::cout << "  -> Passed TestFieldPatchValidationAndBatchApply.\n";
}

void TestDriverContextAndZeroDowntimeHotSwap() {
    std::cout << "[Test 2] Running TestDriverContextAndZeroDowntimeHotSwap...\n";

    WorldRuntime runtime(WorldAddress{1, 2});
    const PersistentIdentity e1{10};
    assert(runtime.CreateEntity(e1).Succeeded());
    const auto snap = runtime.Snapshot();

    std::vector<PersistentIdentity> entities{e1};
    WorldDriverContext ctx{};
    ctx.BindFromSnapshot(snap, 0.5, 1);
    ctx.SetExtension("active_entities", &entities);

    WorldDriverHost host;
    auto v1_shutdown = std::make_shared<bool>(false);
    assert(host.RegisterOrHotSwap(
        std::make_unique<BaselineMoveDriver>(v1_shutdown),
        WorldDriverInitParams{"physics.move", 100, {}}));
    assert(host.GetActiveDriver()->GetDriverName() == "BaselineMoveDriver_v1");

    WorldPatchBatch b1;
    assert(host.ExecuteStep(ctx, b1) == ErrorCode::SUCCESS);
    assert(b1.Size() == 1 && std::get<f64>(b1.Patches()[0].value.StorageValue()) == 0.5);

    const u64 t0 = GetMonotonicTimeNs();
    assert(host.RegisterOrHotSwap(
        std::make_unique<EnhancedMoveDriver>(),
        WorldDriverInitParams{"physics.move", 200, {}}));
    const u64 t1 = GetMonotonicTimeNs();
    const f64 swap_us = static_cast<f64>(t1 - t0) / 1000.0;
    std::cout << "  -> Hot-swap transition completed in " << swap_us << " us.\n";
    WORLDLOOM_CHECK_PERFORMANCE(swap_us <= 500.0);

    assert(*v1_shutdown);
    assert(host.GetActiveDriver()->GetDriverName() == "EnhancedMoveDriver_v2");

    WorldPatchBatch b2;
    assert(host.ExecuteStep(ctx, b2) == ErrorCode::SUCCESS);
    assert(b2.Size() == 1 && std::get<f64>(b2.Patches()[0].value.StorageValue()) == 1.25);

    host.Shutdown();
    assert(host.GetActiveDriver() == nullptr);
    std::cout << "  -> Passed TestDriverContextAndZeroDowntimeHotSwap.\n";
}

void Test2000EntitiesDriverStress() {
    std::cout << "[Test 3] Running Test2000EntitiesDriverStress...\n";

    std::vector<PersistentIdentity> entities;
    entities.reserve(2000);
    for (u64 i = 1; i <= 2000; ++i) entities.emplace_back(PersistentIdentity{i});

    WorldDriverContext ctx{};
    ctx.delta_time = 1.0 / 60.0;
    ctx.SetExtension("active_entities", &entities);

    WorldDriverHost host;
    assert(host.RegisterOrHotSwap(
        std::make_unique<EnhancedMoveDriver>(),
        WorldDriverInitParams{"physics.move", 200, {}}));

    WorldPatchBatch out;
    for (int w = 0; w < 5; ++w) {
        out.Clear();
        (void)host.ExecuteStep(ctx, out);
    }

    const u64 t0 = GetMonotonicTimeNs();
    for (int f = 0; f < 50; ++f) {
        out.Clear();
        assert(host.ExecuteStep(ctx, out) == ErrorCode::SUCCESS);
        assert(out.Size() == 2000);
    }
    const u64 t1 = GetMonotonicTimeNs();
    const f64 avg_ms = static_cast<f64>(t1 - t0) / (50.0 * 1e6);
    std::cout << "  -> 2,000 entities Step() avg: " << avg_ms << " ms/frame.\n";
    WORLDLOOM_CHECK_PERFORMANCE(avg_ms <= 5.0);
    host.Shutdown();
}

} // namespace

int main() {
    TestFieldPatchValidationAndBatchApply();
    TestDriverContextAndZeroDowntimeHotSwap();
    Test2000EntitiesDriverStress();
    std::cout << "ALL WORLD DRIVER ABI TESTS PASSED!\n";
    return 0;
}
