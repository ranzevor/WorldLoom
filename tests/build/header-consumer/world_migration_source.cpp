#include <worldloom/kernel/world_migration_source.hpp>

int main() {
    using namespace worldloom::kernel;
    WorldRuntime runtime({7, 3});
    if (!runtime.CreateEntity({9}, {{1, PropertyValue(i64{7})}}).Succeeded()) return 1;
    std::vector<u8> bytes;
    if (WorldCheckpointCodec::Encode(runtime.ExportCheckpoint(), &bytes) != ErrorCode::SUCCESS) return 2;
    WorldMigrationSource source;
    if (WorldMigrationSourceCapture::CaptureCheckpoint(bytes, &source) != ErrorCode::SUCCESS) return 3;
    return source.HasValue() && source.Checkpoint()->entities.size() == 1 &&
        source.Describe()->actual_bytes == bytes.size() && !source.FirstFrame() ? 0 : 4;
}
