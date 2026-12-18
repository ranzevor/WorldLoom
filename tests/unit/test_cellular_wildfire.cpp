#include <worldloom/driver/cellular_wildfire.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace worldloom::core;
using namespace worldloom::driver;

namespace {

void TestQuantizationAndMaterials() {
    std::cout << "[Test 1] Running TestQuantizationAndMaterials...\n";
    static_assert(sizeof(CellularStatePOD) == 8);
    assert(std::abs(345.67f - UnpackTemperature(PackTemperature(345.67f))) <= 0.05f);

    MaterialCombustionTable table;
    table.SetMaterial(10, MaterialCombustionProps{250.0f, 0.08f, 2500.0f, 0.25f, 0.05f, true});
    table.SetMaterial(20, MaterialCombustionProps{9999.0f, 0.0f, 0.0f, 0.05f, 0.20f, false});
    assert(table.GetMaterial(10).flammable == true);
    assert(table.GetMaterial(20).flammable == false);
}

void TestChunkedWindSpreadAndRainExtinguish() {
    std::cout << "[Test 2] Running TestChunkedWindSpreadAndRainExtinguish...\n";
    ChunkedCellularFireSolver fire(16, 20.0f);
    fire.Materials().SetMaterial(1, MaterialCombustionProps{260.0f, 0.06f, 2400.0f, 0.25f, 0.05f, true});
    fire.Materials().SetMaterial(2, MaterialCombustionProps{9000.0f, 0.0f, 0.0f, 0.05f, 0.15f, false});

    // Populate a dry forest strip across chunk boundary, plus non-flammable stone firebreak at x=19
    for (i32 y = 12; y <= 20; ++y) {
        for (i32 x = 6; x <= 25; ++x) {
            CellularStatePOD cell{};
            cell.temperature_packed = PackTemperature(20.0f);
            cell.fuel_biomass = (x == 19) ? 0 : 120;
            cell.moisture = (x == 19) ? 100 : 10;
            fire.SetCell(x, y, cell, (x == 19) ? 2u : 1u);
        }
    }

    fire.SetWeather(80, 0, 0.0f, 20.0f);
    assert(fire.Ignite(12, 16, 850.0f, 15.0f, 5, 1));
    assert(fire.ActiveChunkCount() >= 1);

    for (int f = 0; f < 80; ++f) {
        assert(fire.Step(0.02f));
    }

    // Wind carries heat across chunk boundary to x=16 (+4 east) faster than equidistant upwind x=8 (-4 west)
    const f32 east_temp = UnpackTemperature(fire.GetCell(16, 16).temperature_packed);
    const f32 west_temp = UnpackTemperature(fire.GetCell(8, 16).temperature_packed);
    const f32 beyond_barrier = UnpackTemperature(fire.GetCell(22, 16).temperature_packed);
    assert(east_temp > west_temp);
    assert(beyond_barrier < 50.0f);

    // Heavy rainfall raises moisture and cools fire down toward ambient
    fire.SetWeather(0, 0, 1.5f, 20.0f);
    for (int f = 0; f < 250; ++f) {
        assert(fire.Step(0.05f));
    }
    assert(fire.GetCell(12, 16).moisture >= 50);
    assert(UnpackTemperature(fire.GetCell(12, 16).temperature_packed) < 200.0f);

    std::cout << "  -> Passed TestChunkedWindSpreadAndRainExtinguish.\n";
}

} // namespace

int main() {
    TestQuantizationAndMaterials();
    TestChunkedWindSpreadAndRainExtinguish();
    std::cout << "ALL CHUNKED CELLULAR WILDFIRE TESTS PASSED!\n";
    return 0;
}
