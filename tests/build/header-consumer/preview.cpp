#include <worldloom/package/world_package_preview.hpp>

int main() {
    using namespace worldloom::package;
    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = 13; checkpoint.world_id = 1; checkpoint.branch_id = 2;
    checkpoint.time_domain = 1; checkpoint.definition_version = 1;
    checkpoint.time_domain_version = 1; checkpoint.preview_revision = 3;
    checkpoint.retained_query_ids = {7, 9};
    std::vector<u8> bytes;
    if (WorldPackagePreviewCodec::Encode(checkpoint, &bytes) != ErrorCode::SUCCESS) return 1;
    WorldPackagePreviewCheckpoint restored;
    if (WorldPackagePreviewCodec::Decode(bytes, &restored) != ErrorCode::SUCCESS) return 2;
    return restored.retained_query_ids == checkpoint.retained_query_ids &&
           restored.lock_fingerprint == checkpoint.lock_fingerprint ? 0 : 3;
}
