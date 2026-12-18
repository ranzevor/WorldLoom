#include <worldloom/core/json.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>
#include <worldloom/driver/partitioned_spatial_field.hpp>
#include <worldloom/package/definition_runtime.hpp>

#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::package;

namespace {

void Test3D2DAnd0DSpatialDimensions() {
    // 1. 3D PartitionedSpatialField across negative & positive quadrants + WLC4 roundtrip + CompactPalette
    PartitionedSpatialField f3(16, 96, 16);
    assert(f3.Is3D());
    assert(f3.SetCell(-17, 40, -1, SpatialFieldLayer::LAYER_0, 7u, true));
    assert(f3.SetCell(17, 40, 17, SpatialFieldLayer::LAYER_0, 19u, true));
    assert(f3.SetCell(-17, 40, -1, SpatialFieldLayer::LAYER_2, PackFluidCell(1u, 200u), true));
    assert(f3.SetCell(-17, 40, -1, SpatialFieldLayer::LAYER_3, PackSignalLight(15u, 2u, 12u), true));

    assert(f3.GetCell(-17, 40, -1, SpatialFieldLayer::LAYER_0) == 7u);
    assert(UnpackFluidId(f3.GetCell(-17, 40, -1, SpatialFieldLayer::LAYER_2)) == 1u);
    assert(UnpackFluidLevel(f3.GetCell(-17, 40, -1, SpatialFieldLayer::LAYER_2)) == 200u);
    assert(UnpackPackedLight(f3.GetCell(-17, 40, -1, SpatialFieldLayer::LAYER_3)) == 12u);

    const auto pneg = f3.WorldToPartition(-17, 40, -1);
    assert(pneg.cx == -2 && pneg.cy == 0 && pneg.cz == -1);
    const auto* rec3 = f3.FindPartition(pneg);
    assert(rec3 != nullptr);
    const std::string blob = EncodeSpatialPartitionBlobBase64(*rec3);
    assert(!blob.empty());

    SpatialPartitionRecord decoded3;
    assert(DecodeSpatialPartitionBlobBase64(blob, f3.CellsPerPartition(), decoded3));
    const usize li = f3.LinearIndex(15, 40, 15); // -17 mod 16 = 15, -1 mod 16 = 15
    assert(decoded3.layers[0].Get(li) == 7u);

    // 2. 2D PartitionedSpatialField (Z collapsed to 0) + SweptAABB2D + platform & solid queries
    PartitionedSpatialField f2(16, 16, 1);
    assert(!f2.Is3D());
    assert(f2.SetCell(-3, 10, 42, SpatialFieldLayer::LAYER_0, 3u, true));
    assert(f2.PeekCell(-3, 10, 0, SpatialFieldLayer::LAYER_0) == 3u);
    const auto mv2 = SweptAABB2D::MoveAndSlide({-2.5f, 12.2f}, {0.35f, 0.9f}, {0.0f, -15.0f}, 0.2f, f2.MakeSampler2D());
    assert(mv2.on_ground && mv2.new_pos.y >= 11.8f);

    // 3. 3D CastSegment3D exact cell hit
    const auto hit = PartitionedSpatialField::CastSegment3D(
        {-16.5f, 42.5f, -0.5f}, {-16.5f, 38.0f, -0.5f},
        [&](i32 x, i32 y, i32 z) { return f3.PeekCell(x, y, z, SpatialFieldLayer::LAYER_0) != 0u; });
    assert(hit.hit && hit.cell_x == -17 && hit.cell_y == 40 && hit.cell_z == -1);

    // 4. 0D Non-Spatial Projection Adapter
    NonSpatialDefaultProjectionAdapter non_spatial("Diplomacy Arena");
    assert(!non_spatial.IsSpatial());
    assert(non_spatial.Dimensions() == 0);
    const auto psize0 = non_spatial.PartitionSize();
    assert(psize0[0] == 0 && psize0[1] == 0 && psize0[2] == 0);
    u64 rev = 0;
    u8 mask = 0;
    std::array<std::vector<u8>, 4> layers;
    assert(!non_spatial.ExportPartitionWlc4(0, 0, 0, rev, mask, layers));
    worldloom::kernel::WorldSnapshot empty_snap;
    const Value mf0 = non_spatial.BuildManifestJson("diplomacy@main", empty_snap);
    std::string mf0_s;
    assert(SerializeCanonicalJson(mf0, mf0_s) == JsonError::NONE);
    assert(mf0_s.find("generic_actor_view") != std::string::npos);
}

} // namespace

int main() {
    Test3D2DAnd0DSpatialDimensions();
    std::cout << "test_partitioned_spatial_field_dimensions passed\n";
    return 0;
}
