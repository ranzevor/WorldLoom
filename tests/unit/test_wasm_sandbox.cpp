#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/package/wasm_sandbox.hpp>
#include <worldloom/package/host_ffi_binding.hpp>
#include <worldloom/driver/driver_abi.hpp>

#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <unordered_map>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::package;
using namespace worldloom::driver;
using worldloom::kernel::PersistentIdentity;

namespace {

class MockStateSnapshotProvider final : public IEntityStateSnapshotProvider {
public:
    void SetEntityPosition(PersistentIdentity id, double x, double y, double z) {
        positions_[id.value] = ComponentTransformPOD{x, y, z};
    }

    [[nodiscard]] bool GetPosition(
        PersistentIdentity entity,
        ComponentTransformPOD& out_pos
    ) const noexcept override {
        const auto it = positions_.find(entity.value);
        if (it == positions_.end()) return false;
        out_pos = it->second;
        return true;
    }

    [[nodiscard]] size_t QueryEntitiesInRadius(
        double center_x, double center_y, double radius,
        std::span<u64> out_entity_ids
    ) const noexcept override {
        size_t count = 0;
        const double r_sq = radius * radius;
        for (const auto& [raw_id, pos] : positions_) {
            if (count >= out_entity_ids.size()) break;
            const double dx = pos.x - center_x;
            const double dy = pos.y - center_y;
            if (dx * dx + dy * dy <= r_sq) out_entity_ids[count++] = raw_id;
        }
        return count;
    }

private:
    std::unordered_map<u64, ComponentTransformPOD> positions_;
};

void TestMemoryLayoutAndPODAssertions() {
    std::cout << "[Test 1] Running TestMemoryLayoutAndPODAssertions...\n";
    static_assert(sizeof(WasmSandboxInstancePOD) == 64);
    static_assert(alignof(WasmSandboxInstancePOD) == 64);
    static_assert(sizeof(WasmFFIContextPOD) == 64);
    static_assert(alignof(WasmFFIContextPOD) == 64);

    WasmSandboxInstance sandbox(101, 0xABCDEF01, 16, 1'000'000);
    assert(sandbox.GetPOD().mod_id == 101);
    assert(sandbox.GetPOD().allocated_pages == 16);
    assert(sandbox.GetPOD().max_allowed_pages == 256);
    assert(sandbox.GetPOD().runtime_state == ModRuntimeState::STATE_ACTIVE_RUNNING);
}

void TestWasmLinearMemoryBoundsAndGrowth() {
    std::cout << "[Test 2] Running TestWasmLinearMemoryBoundsAndGrowth...\n";
    WasmLinearMemory memory(16, 256);
    uint32_t test_value = 0x12345678, read_back = 0;
    assert(memory.WriteBytes(0x000F0000, &test_value, sizeof(test_value)));
    assert(memory.ReadBytes(0x000F0000, &read_back, sizeof(read_back)) && read_back == test_value);
    assert(!memory.IsRangeValid(0x02000000, 4));
    assert(memory.GrowPages(16) == 16 && memory.AllocatedPages() == 32);
    assert(memory.GrowPages(300) == -1 && memory.AllocatedPages() == 32);
}

void TestInstructionFuelMeteringAndTriTrapIsolation() {
    std::cout << "[Test 3] Running TestInstructionFuelMeteringAndTriTrapIsolation...\n";
    WasmSandboxInstance sandbox(102, 0x12345678, 16, 1'000'000);
    sandbox.BeginTick();
    assert(sandbox.ConsumeFuel(FuelCost::kScalarMathOp * 5000));
    assert(!sandbox.ConsumeFuel(1'000'000));
    assert(sandbox.State() == ModRuntimeState::STATE_PAUSED && sandbox.GetPOD().consecutive_trap_count == 1);
    sandbox.Resume();
    sandbox.BeginTick();
    static_cast<void>(sandbox.ConsumeFuel(2'000'000));
    sandbox.Resume();
    sandbox.BeginTick();
    static_cast<void>(sandbox.ConsumeFuel(2'000'000));
    assert(sandbox.State() == ModRuntimeState::STATE_DISABLED_TRAP && sandbox.GetPOD().consecutive_trap_count == 3);
}

void TestHostGuestFFIDataFlowAndPatches() {
    std::cout << "[Test 4] Running TestHostGuestFFIDataFlowAndPatches...\n";
    WasmSandboxInstance sandbox(103, 0x99887766, 16, 1'000'000);
    WorldPatchBatch batch;
    MockStateSnapshotProvider state_provider;
    const PersistentIdentity e1{100};
    state_provider.SetEntityPosition(e1, 10.0, 20.0, 30.0);

    WasmFFIBindingManager ffi(sandbox, batch, &state_provider);
    sandbox.BeginTick();

    assert(ffi.HostGetTransform(e1.value, 0x1000) == 0);
    ComponentTransformPOD read_pos{};
    assert(sandbox.GetMemory().ReadBytes(0x1000, &read_pos, sizeof(read_pos)));
    assert(read_pos.x == 10.0 && read_pos.y == 20.0 && read_pos.z == 30.0);

    assert(ffi.HostQuerySpatialEntities(10.0, 20.0, 5.0, 0x2000, 4) == 1);
    u64 queried_id = 0;
    assert(sandbox.GetMemory().ReadBytes(0x2000, &queried_id, sizeof(queried_id)) && queried_id == 100ULL);

    assert(ffi.HostEmitRealPatch(e1.value, 1, static_cast<u8>(WorldPatchOp::ADD), 5.5) == 0);
    assert(ffi.HostEmitFieldPatch(e1.value, 2, static_cast<u8>(WorldPatchOp::BIT_OR), 0x05ULL) == 0);
    assert(batch.Size() == 2);
    assert(std::get<f64>(batch.Patches()[0].value.StorageValue()) == 5.5);
    assert(std::get<u64>(batch.Patches()[1].value.StorageValue()) == 0x05ULL);

    assert(ffi.HostGetTransform(e1.value, 0x02000000) == -1);
    assert(ffi.HostGetTransform(0, 0x1000) == -2);

    const u64 high_bit_tick = uint64_t{1} << 63;
    assert(std::bit_cast<uint64_t>(ffi.HostGetWorldTick(high_bit_tick)) == high_bit_tick);
}

void TestPausedAndTrapSafety() {
    std::cout << "[Test 5] Running TestPausedAndTrapSafety...\n";
    WasmSandboxInstance sandbox(106, 0x11223344, 1, 40);
    WorldPatchBatch batch;
    MockStateSnapshotProvider state_provider;
    const PersistentIdentity e1{100};
    state_provider.SetEntityPosition(e1, 1.0, 2.0, 3.0);
    WasmFFIBindingManager ffi(sandbox, batch, &state_provider);

    assert(ffi.HostGetWorldTick(42) == 42);
    assert(sandbox.RemainingFuel() == 30);
    sandbox.BeginTick(); // paused if paused state set? BeginTick on active clears pauses only on non-disabled; test OnTrapTriggered
    sandbox.OnTrapTriggered(ErrorCode::ERR_WASM_MEMORY_ACCESS_VIOLATION);
    assert(sandbox.State() == ModRuntimeState::STATE_PAUSED);
    assert(ffi.HostEmitRealPatch(e1.value, 1, static_cast<u8>(WorldPatchOp::ADD), 1.0) == -1);
    assert(batch.Size() == 0);
}

} // namespace

int main() {
    TestMemoryLayoutAndPODAssertions();
    TestWasmLinearMemoryBoundsAndGrowth();
    TestInstructionFuelMeteringAndTriTrapIsolation();
    TestHostGuestFFIDataFlowAndPatches();
    TestPausedAndTrapSafety();
    std::cout << "ALL WASM SANDBOX TESTS PASSED!\n";
    return 0;
}
