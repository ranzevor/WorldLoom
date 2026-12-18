#include <worldloom/driver/hydrology_swe.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <unordered_map>

using namespace worldloom::core;
using namespace worldloom::driver;

namespace {

void TestPODLayoutAndAlignment() {
    std::cout << "[Test 1] Running TestPODLayoutAndAlignment...\n";
    static_assert(sizeof(HydrologyCellPOD) == 8);
    assert(std::abs(3.456f - UnpackWaterHeight(PackWaterHeight(3.456f))) <= 0.001f);
    assert(std::abs(-12.345f - UnpackVelocity(PackVelocity(-12.345f))) <= 0.001f);
    assert(std::abs(15.6f - UnpackSediment(PackSediment(15.6f))) <= 0.1f);
}

void TestChunkedDamBreakSpreadAndSleep() {
    std::cout << "[Test 2] Running TestChunkedDamBreakSpreadAndSleep...\n";
    ChunkedHydrologySolver solver(16);

    for (i32 x = 0; x <= 32; ++x) {
        HydrologyCellPOD cell{};
        cell.water_height_packed = PackWaterHeight(8.0f);
        solver.SetCell(x, 16, cell);
    }
    assert(solver.ChunkCount() >= 2 && solver.ActiveChunkCount() >= 2);

    for (int f = 0; f < 15; ++f) {
        assert(solver.Step(0.016666f));
    }

    const auto downstream = solver.GetCell(34, 16);
    assert(UnpackWaterHeight(downstream.water_height_packed) > 0.0f);
    std::cout << "  -> Downstream water depth at x=34: "
              << UnpackWaterHeight(downstream.water_height_packed) << " m\n";
}

void TestVoxelFluidWaterLavaReaction() {
    std::cout << "[Test 3] Running TestVoxelFluidWaterLavaReaction...\n";
    ChunkedVoxelFluidSolver fluid(true);
    fluid.RegisterFluidType(FluidTypeDef{1, 8, 1, 1, false}); // water
    fluid.RegisterFluidType(FluidTypeDef{2, 8, 2, 1, false}); // lava
    fluid.RegisterInteractionRule(FluidInteractionRule{1, 2, 49, true, true}); // water+lava -> obsidian(49)

    std::unordered_map<u64, u32> placed_blocks;
    auto key_of = [](i32 x, i32 y, i32 z) -> u64 {
        return (static_cast<u64>(static_cast<u32>(x)) * 73856093ULL) ^
               (static_cast<u64>(static_cast<u32>(y)) * 19349663ULL) ^
               (static_cast<u64>(static_cast<u32>(z)) * 83492791ULL);
    };
    fluid.SetSolidQuery([&](i32 x, i32 y, i32 z) {
        return y <= 0 || placed_blocks.contains(key_of(x, y, z));
    });
    fluid.SetSolidPlace([&](i32 x, i32 y, i32 z, u32 block_id) {
        placed_blocks[key_of(x, y, z)] = block_id;
    });

    fluid.SetFluid(0, 2, 0, 1, 8); // water source above lava at y=1
    fluid.SetFluid(0, 1, 0, 2, 8);
    for (u64 tick = 1; tick <= 6; ++tick) {
        (void)fluid.StepFrontier(tick);
    }

    assert(placed_blocks.contains(key_of(0, 1, 0)) && placed_blocks[key_of(0, 1, 0)] == 49);
    std::cout << "  -> Obsidian reaction block 49 placed at (0, 1, 0).\n";
}

} // namespace

int main() {
    TestPODLayoutAndAlignment();
    TestChunkedDamBreakSpreadAndSleep();
    TestVoxelFluidWaterLavaReaction();
    std::cout << "ALL CHUNKED HYDROLOGY & FLUID TESTS PASSED!\n";
    return 0;
}
