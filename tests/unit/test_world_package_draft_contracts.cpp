// 作者会话的历史容量和修订边界不能通过成功清空来绕过。
#include <worldloom/package/world_package_draft_codec.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace worldloom::package;
int checks = 0, failures = 0;
void Check(bool value, const char* name) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL %s\n", name); }
}
WorldPackageManifest Manifest() {
    WorldPackageManifest value;
    value.package_id = 61; value.version = {1, 0, 0};
    value.role = WorldPackageRole::FOUNDATION;
    value.definition_version = 17; value.time_domain_version = 23;
    return value;
}
std::vector<u8> Document(const WorldPackageDraft& draft) {
    WorldPackageDraftDocument document;
    std::vector<u8> encoded;
    Check(draft.ExportDocument(&document) == ErrorCode::SUCCESS, "export state");
    Check(WorldPackageDraftCodec::Encode(document, &encoded) == ErrorCode::SUCCESS, "encode state");
    return encoded;
}
void ExhaustedRevision() {
    WorldPackageDraft draft(93);
    Check(draft.AddManifest(Manifest()) == ErrorCode::SUCCESS, "seed exhausted state");
    WorldPackageDraftDocument exhausted;
    Check(draft.ExportDocument(&exhausted) == ErrorCode::SUCCESS, "source exhausted document");
    exhausted.revision = std::numeric_limits<u64>::max();
    Check(draft.ImportDocument(exhausted) == ErrorCode::SUCCESS, "import last revision");
    std::vector<WorldPackageLockEntry> lock;
    Check(draft.ResolveLock(&lock) == ErrorCode::SUCCESS, "lock exhausted state");
    const auto before = Document(draft);
    const auto fingerprint = draft.LockFingerprint();
    Check(draft.Clear() == ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED, "exhausted Clear reports refusal");
    Check(Document(draft) == before, "exhausted Clear retains complete definition and revision");
    Check(draft.IsLocked() && draft.LockFingerprint() == fingerprint && draft.LockedEntries().size() == lock.size(),
          "exhausted Clear retains lock");
    auto changed = Manifest(); changed.version.patch = 1;
    Check(draft.ReplaceManifest(changed) == ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED,
          "exhausted edit refused");
    std::vector<WorldPackageDraftMergeDiagnostic> diagnostics(1);
    diagnostics[0].package_id = 771;
    Check(draft.MergeRemoteDocument(exhausted, exhausted, WorldPackageDraftMergeStrategy::REJECT,
                                   &diagnostics) == ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED,
          "exhausted merge refused without revision wrap");
    Check(diagnostics.size() == 1 && diagnostics[0].package_id == 771 && Document(draft) == before,
          "exhausted merge retains output and definition");
}
void BoundedHistory() {
    WorldPackageDraft draft(94);
    auto manifest = Manifest();
    Check(draft.AddManifest(manifest) == ErrorCode::SUCCESS, "initial history");
    // 实施契约的额度是 128 项，不按当前实现返回的常量生成预期。
    for (unsigned i = 1; i != 128; ++i) {
        manifest.version.patch = i;
        Check(draft.ReplaceManifest(manifest) == ErrorCode::SUCCESS, "fill history");
    }
    std::vector<WorldPackageLockEntry> lock;
    Check(draft.ResolveLock(&lock) == ErrorCode::SUCCESS, "lock full history");
    const auto before = Document(draft);
    const auto fingerprint = draft.LockFingerprint();
    manifest.version.patch = 128;
    Check(draft.ReplaceManifest(manifest) == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
          "history overflow rejected");
    Check(Document(draft) == before && draft.IsLocked() && draft.LockFingerprint() == fingerprint,
          "history overflow retains state and lock");
    auto discarded = draft;
    discarded.DiscardHistory();
    Check(Document(discarded) == before && discarded.IsLocked() && discarded.LockFingerprint() == fingerprint,
          "explicit history discard retains definition revision and lock");
    Check(!discarded.CanUndo() && !discarded.CanRedo(), "explicit discard clears only history");
    Check(discarded.ReplaceManifest(manifest) == ErrorCode::SUCCESS && discarded.CanUndo(),
          "edit resumes after explicit discard");
    Check(draft.Undo() == ErrorCode::SUCCESS && draft.CanRedo(), "full history permits undo");
    Check(draft.ReplaceManifest(manifest) == ErrorCode::SUCCESS && !draft.CanRedo(),
          "new edit after undo reuses history quota and discards redo");
    unsigned undo_count = 0;
    while (draft.CanUndo()) {
        Check(draft.Undo() == ErrorCode::SUCCESS, "full history remains usable");
        ++undo_count;
    }
    Check(undo_count == 128 && draft.Count() == 0, "all original history retained without silent pruning");
}
void LastSuccessfulClear() {
    WorldPackageDraft draft(95);
    Check(draft.AddManifest(Manifest()) == ErrorCode::SUCCESS, "seed last successful clear");
    WorldPackageDraftDocument document;
    Check(draft.ExportDocument(&document) == ErrorCode::SUCCESS, "last clear input");
    document.revision = std::numeric_limits<u64>::max() - 1;
    Check(draft.ImportDocument(document) == ErrorCode::SUCCESS, "import penultimate revision");
    Check(draft.Clear() == ErrorCode::SUCCESS && draft.Count() == 0 &&
          draft.Revision() == std::numeric_limits<u64>::max() && !draft.CanUndo() && !draft.CanRedo(),
          "last Clear publishes empty definition at final revision");
}
}
int main() {
    ExhaustedRevision(); BoundedHistory(); LastSuccessfulClear();
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
