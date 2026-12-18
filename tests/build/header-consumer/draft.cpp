#include <worldloom/package/world_package_draft.hpp>

int main() {
    using namespace worldloom::package;
    WorldPackageDraft draft(61);
    WorldPackageManifest manifest;
    manifest.package_id = 71; manifest.version = {1, 0, 0};
    manifest.role = WorldPackageRole::FOUNDATION;
    if (draft.AddManifest(manifest) != ErrorCode::SUCCESS) return 1;
    std::vector<WorldPackageLockEntry> lock;
    if (draft.ResolveLock(&lock) != ErrorCode::SUCCESS) return 2;
    WorldPackageDraftDocument document;
    if (draft.ExportDocument(&document) != ErrorCode::SUCCESS) return 3;
    draft.DiscardHistory();
    return draft.IsLocked() && !draft.CanUndo() && draft.Clear() == ErrorCode::SUCCESS ? 0 : 4;
}
