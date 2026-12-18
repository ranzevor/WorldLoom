#include <worldloom/driver/cellular_wildfire.hpp>
#include <worldloom/driver/partitioned_spatial_field.hpp>
#include <worldloom/driver/patch_compaction.hpp>

#include <array>
#include <variant>

// 使用平台默认栈，不链接测试专用的大栈选项。大结果由调用者放在堆上，
// 引擎内部候选也必须遵守默认调用栈；同时真实检查高位值与重复工作区。
int main() {
    using namespace worldloom::driver;
    using worldloom::core::ErrorCode;
    using worldloom::kernel::PersistentIdentity;
    using worldloom::kernel::PropertyValue;

    WorldPatchBatch source;
    WorldPatchBatch output;
    WorldFieldPatch patch{};
    patch.entity = PersistentIdentity{1};
    patch.field_id = 1;
    patch.op = WorldPatchOp::ADD;
    patch.value = PropertyValue(static_cast<worldloom::core::u64>(0x100000003ull));
    if (!source.Push(patch) || !source.Push(patch)) return 1;
    const std::array<const WorldPatchBatch*, 1> sources{&source};
    for (int iteration = 0; iteration < 8; ++iteration) {
        const auto error = WorldPatchCompactor::MergeAndCompact(sources, output);
        if (error != ErrorCode::SUCCESS || output.Size() != 1 ||
            std::get<worldloom::core::u64>(output.Patches()[0].value.StorageValue()) != 0x200000006ull) {
            return 2;
        }
    }
    const std::array<const WorldPatchBatch*, 1> aliased_sources{&output};
    const auto error = WorldPatchCompactor::MergeAndCompact(aliased_sources, output);
    if (error != ErrorCode::SUCCESS || output.Size() != 1 ||
        std::get<worldloom::core::u64>(output.Patches()[0].value.StorageValue()) != 0x200000006ull) {
        return 3;
    }
    PartitionedSpatialField vf(16, 16, 16);
    if (!vf.SetCell(-3, 4, -5, SpatialFieldLayer::LAYER_0, 7u) ||
        vf.GetCell(-3, 4, -5, SpatialFieldLayer::LAYER_0) != 7u) {
        return 4;
    }
    return 0;
}
