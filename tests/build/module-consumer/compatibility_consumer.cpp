#include <worldloom/core/error_codes.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include "../../support/checkpoint_schema2_compatibility.hpp"
#include "../../support/relations_checkpoint_schema3_golden.hpp"
#include <type_traits>

static_assert(std::is_same_v<worldloom::core::ErrorCode, worldloom::core::ErrorCode>);
static_assert(std::is_same_v<worldloom::kernel::WorldRuntime, worldloom::kernel::WorldRuntime>);
static_assert(std::is_same_v<worldloom::kernel::PropertyValue, worldloom::kernel::PropertyValue>);

bool CheckLegacyCheckpoint(std::span<const worldloom::core::u8> bytes,
                           worldloom::kernel::WorldRuntimeProfile profile) {
    using namespace worldloom::kernel;
    using worldloom::core::ErrorCode;
    WorldCheckpoint checkpoint;
    if (WorldCheckpointCodec::Decode(bytes, &checkpoint) != ErrorCode::SUCCESS ||
        checkpoint.profile != profile || checkpoint.entities.empty() || checkpoint.actions.empty() ||
        checkpoint.events.empty()) return false;
    if ((profile == WorldRuntimeProfile::RELATIONS) != checkpoint.relations.IsPresent()) return false;
    worldloom::kernel::WorldCheckpoint legacy;
    if (worldloom::kernel::WorldCheckpointCodec::Decode(bytes, &legacy) != ErrorCode::SUCCESS ||
        legacy != checkpoint) return false;
    std::vector<worldloom::core::u8> encoded;
    if (WorldCheckpointCodec::Encode(checkpoint, &encoded) != ErrorCode::SUCCESS ||
        !std::equal(encoded.begin(), encoded.end(), bytes.begin(), bytes.end())) return false;
    encoded.back() ^= 1;
    return WorldCheckpointCodec::Decode(encoded, &checkpoint) != ErrorCode::SUCCESS &&
        checkpoint == legacy;
}

int main() {
    worldloom::kernel::WorldRuntime runtime({7, 1});
    if (!runtime.CreateEntity({1}, {{1, worldloom::kernel::PropertyValue(worldloom::core::i64{9})}}).Succeeded()) return 1;
    worldloom::kernel::WorldRuntime& legacy = runtime;
    const auto checkpoint = legacy.ExportCheckpoint();
    std::vector<worldloom::core::u8> bytes;
    if (worldloom::kernel::WorldCheckpointCodec::Encode(checkpoint, &bytes) != worldloom::core::ErrorCode::SUCCESS) return 2;
    worldloom::kernel::WorldCheckpoint restored;
    if (worldloom::kernel::WorldCheckpointCodec::Decode(bytes, &restored) != worldloom::core::ErrorCode::SUCCESS) return 3;
    if (restored != checkpoint) return 4;
    if (!CheckLegacyCheckpoint(worldloom::tests::checkpoint_schema2_compatibility::station_pending,
                               worldloom::kernel::WorldRuntimeProfile::SCALAR)) return 5;
    if (!CheckLegacyCheckpoint(worldloom::tests::relations_checkpoint_schema3_golden::ownership_created,
                               worldloom::kernel::WorldRuntimeProfile::RELATIONS)) return 6;
    return 0;
}
