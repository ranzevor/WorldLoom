// 三方语义采用以真实有效清单和正式 Codec 为预期，不按内存 padding 比较。
#include <worldloom/package/world_package_draft_codec.hpp>

#include <cstddef>
#include <cstdio>

namespace {
using namespace worldloom::package;
int checks = 0, failures = 0;
void Check(bool value, const char* name) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL %s\n", name); }
}
WorldPackageDraftDocument Base() {
    WorldPackageDraftDocument value;
    value.draft_id = 71;
    WorldPackageManifest manifest;
    manifest.package_id = 61; manifest.version = {1, 0, 0};
    manifest.role = WorldPackageRole::FOUNDATION;
    manifest.definition_version = 17; manifest.time_domain_version = 23;
    manifest.source_count = 1;
    manifest.source_descriptors[0] = {11, 0, WorldPackageSourceKind::CONCEPT, 3, 5};
    manifest.field_source_count = 1;
    manifest.field_sources[0] = {1, 11, 7};
    value.manifests.push_back(manifest);
    return value;
}
std::vector<u8> Encode(const std::vector<WorldPackageManifest>& manifests) {
    WorldPackageDraftDocument document;
    document.draft_id = 71; document.manifests = manifests;
    std::vector<u8> bytes;
    Check(WorldPackageDraftCodec::Encode(document, &bytes) == ErrorCode::SUCCESS, "valid manifest encoding");
    return bytes;
}
void MergeExpected(const WorldPackageDraftDocument& base, const WorldPackageDraftDocument& local,
    const WorldPackageDraftDocument& remote, WorldPackageDraftMergeStrategy policy,
    const std::vector<WorldPackageManifest>& expected, bool conflict, const char* name) {
    auto output = Base().manifests;
    output[0].package_id = 771;
    const auto before = Encode(output);
    std::vector<WorldPackageDraftMergeDiagnostic> diagnostics(1);
    diagnostics[0].package_id = 772;
    const auto code = WorldPackageDraftMerger::Merge(base, local, remote, policy, &output, &diagnostics);
    if (conflict && policy == WorldPackageDraftMergeStrategy::REJECT) {
        Check(code == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT, name);
        Check(Encode(output) == before && diagnostics.size() == 1 && diagnostics[0].package_id == 772,
              "rejected conflict retains both business outputs");
        return;
    }
    Check(code == ErrorCode::SUCCESS, name);
    Check(Encode(output) == Encode(expected), "selected full manifest is semantic expected value");
    Check(diagnostics.size() == 1 && diagnostics[0].package_id == 61 &&
          diagnostics[0].selected == !expected.empty(), "diagnostic selection is real");
    if (diagnostics.size() == 1) {
        Check((diagnostics[0].conflict_kind != WorldPackageDraftMergeConflictKind::NONE) == conflict,
              "diagnostic conflict agrees with base and both endpoints");
        Check(diagnostics[0].base_version == (base.manifests.empty() ? SemVerVersionPOD{} : base.manifests[0].version) &&
              diagnostics[0].local_version == (local.manifests.empty() ? SemVerVersionPOD{} : local.manifests[0].version) &&
              diagnostics[0].remote_version == (remote.manifests.empty() ? SemVerVersionPOD{} : remote.manifests[0].version) &&
              diagnostics[0].resolved_version == (expected.empty() ? SemVerVersionPOD{} : expected[0].version),
              "diagnostic retains all three real versions and the selected version");
    }
}
constexpr WorldPackageDraftMergeStrategy policies[] = {
    WorldPackageDraftMergeStrategy::KEEP_LOCAL, WorldPackageDraftMergeStrategy::KEEP_REMOTE,
    WorldPackageDraftMergeStrategy::REJECT};

struct Change {
    const char* name;
    void (*apply)(WorldPackageManifest&, unsigned);
};
const Change changes[] = {
    {"version", [](auto& m, unsigned n) { m.version.major += n; }},
    {"definition version", [](auto& m, unsigned n) { m.definition_version += n; }},
    {"time domain version", [](auto& m, unsigned n) { m.time_domain_version += n; }},
    {"role", [](auto& m, unsigned n) { m.role = n == 1 ? WorldPackageRole::RULE : WorldPackageRole::CONTENT; }},
    {"dependency", [](auto& m, unsigned n) { m.dependency_count = 1; m.dependencies[0] = {62 + n, ConstraintOp::OP_EXACT, {1, 0, 0}}; }},
    {"dependency constraint", [](auto& m, unsigned n) { m.dependency_count = 1; m.dependencies[0] = {62, n == 1 ? ConstraintOp::OP_GTE : ConstraintOp::OP_CARET, {1, 0, 0}}; }},
    {"dependency version", [](auto& m, unsigned n) { m.dependency_count = 1; m.dependencies[0] = {62, ConstraintOp::OP_EXACT, {1, n, 0}}; }},
    {"source identity", [](auto& m, unsigned n) { m.source_descriptors[0].source_id += n; m.field_sources[0].source_id += n; }},
    {"source provider", [](auto& m, unsigned n) { m.source_descriptors[0].provider_package_id = 62 + n; }},
    {"source version", [](auto& m, unsigned n) { m.source_descriptors[0].source_version += n; }},
    {"source declaration", [](auto& m, unsigned n) { m.source_descriptors[0].declaration_fingerprint += n; }},
    {"source kind", [](auto& m, unsigned n) { m.source_descriptors[0].kind = n == 1 ? WorldPackageSourceKind::RULE : WorldPackageSourceKind::MODEL; }},
    {"field declaration", [](auto& m, unsigned n) { m.field_sources[0].field_declaration_fingerprint += n; }},
    {"field binding", [](auto& m, unsigned n) { m.source_count = 2; m.source_descriptors[1] = {12, 0, WorldPackageSourceKind::RULE, 3, 5}; m.field_sources[0].source_id = n == 1 ? 12 : 11; }},
    {"field identity", [](auto& m, unsigned n) { m.field_sources[0].field_id += n; }}
};
void SingleAndConcurrentChanges() {
    for (const auto& change : changes) {
        const auto base = Base();
        auto local = base, remote = base;
        change.apply(remote.manifests[0], 1);
        for (const auto policy : policies) MergeExpected(base, local, remote, policy, remote.manifests, false, change.name);
        local = remote;
        for (const auto policy : policies) MergeExpected(base, local, remote, policy, local.manifests, false, "both sides make the same change");
        remote = base;
        for (const auto policy : policies) MergeExpected(base, local, remote, policy, local.manifests, false, change.name);
        change.apply(remote.manifests[0], 2);
        for (const auto policy : policies) {
            const auto& expected = policy == WorldPackageDraftMergeStrategy::KEEP_REMOTE ? remote.manifests : local.manifests;
            MergeExpected(base, local, remote, policy, expected, true, change.name);
        }
    }
}
void Deletions() {
    const auto base = Base();
    auto local = base, remote = base;
    local.manifests.clear();
    for (const auto policy : policies) MergeExpected(base, local, remote, policy, {}, false, "single local deletion");
    local = base;
    remote.manifests.clear();
    for (const auto policy : policies) MergeExpected(base, local, remote, policy, {}, false, "single remote deletion");
    local.manifests[0].version.major = 2;
    for (const auto policy : policies) {
        const auto& expected = policy == WorldPackageDraftMergeStrategy::KEEP_REMOTE ? remote.manifests : local.manifests;
        MergeExpected(base, local, remote, policy, expected, true, "modified local versus deleted remote");
    }
    remote = local; local.manifests.clear();
    for (const auto policy : policies) {
        const auto& expected = policy == WorldPackageDraftMergeStrategy::KEEP_REMOTE ? remote.manifests : local.manifests;
        MergeExpected(base, local, remote, policy, expected, true, "deleted local versus modified remote");
    }
    remote.manifests.clear();
    for (const auto policy : policies) MergeExpected(base, local, remote, policy, {}, false, "both deleted");
}
void AdditionsAndClassification() {
    auto base = Base(); base.manifests.clear();
    auto local = Base(), remote = base;
    for (const auto policy : policies) MergeExpected(base, local, remote, policy, local.manifests, false, "single local addition");
    remote = local; local = base;
    for (const auto policy : policies) MergeExpected(base, local, remote, policy, remote.manifests, false, "single remote addition");
    local = remote;
    for (const auto policy : policies) MergeExpected(base, local, remote, policy, local.manifests, false, "identical concurrent addition");
    remote.manifests[0].definition_version += 1;
    for (const auto policy : policies) MergeExpected(base, local, remote, policy,
        policy == WorldPackageDraftMergeStrategy::KEEP_REMOTE ? remote.manifests : local.manifests,
        true, "different concurrent addition is a metadata conflict");
    std::vector<WorldPackageManifest> output;
    std::vector<WorldPackageDraftMergeDiagnostic> diagnostics;
    Check(WorldPackageDraftMerger::Merge(base, local, remote, policies[0], &output, &diagnostics) == ErrorCode::SUCCESS &&
          diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::METADATA_CONFLICT,
          "metadata conflict is explicitly classified");
    base = Base(); local.manifests.clear(); remote = base; remote.manifests[0].version.major += 1;
    Check(WorldPackageDraftMerger::Merge(base, local, remote, policies[0], &output, &diagnostics) == ErrorCode::SUCCESS &&
          diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::DELETE_MODIFY_CONFLICT &&
          !diagnostics[0].selected, "delete/modify conflict retains explicit selected deletion");
}
void LayoutIndependentAndUnknownPolicy() {
    const auto base = Base();
    auto local = base, remote = base;
    // 未使用尾部不属于作者声明；Codec 的字节预期保持相同。
    local.manifests[0].dependencies.back().package_id = 888;
    local.manifests[0].source_descriptors.back().source_version = 999;
    local.manifests[0].field_sources.back().field_id = 777;
    Check(Encode(base.manifests) == Encode(local.manifests), "inactive arrays excluded from semantic bytes");
    MergeExpected(base, local, remote, WorldPackageDraftMergeStrategy::REJECT, base.manifests, false,
                  "unused tails do not conflict");
    auto ordered = base;
    auto& manifest = ordered.manifests[0];
    manifest.dependency_count = 2;
    manifest.dependencies[0] = {62, ConstraintOp::OP_EXACT, {1, 0, 0}};
    manifest.dependencies[1] = {63, ConstraintOp::OP_EXACT, {1, 0, 0}};
    manifest.source_count = 2;
    manifest.source_descriptors[1] = {12, 0, WorldPackageSourceKind::CONCEPT, 3, 5};
    manifest.field_source_count = 2;
    manifest.field_sources[1] = {2, 12, 8};
    auto reordered = ordered;
    std::swap(reordered.manifests[0].dependencies[0], reordered.manifests[0].dependencies[1]);
    std::swap(reordered.manifests[0].source_descriptors[0], reordered.manifests[0].source_descriptors[1]);
    std::swap(reordered.manifests[0].field_sources[0], reordered.manifests[0].field_sources[1]);
    MergeExpected(ordered, reordered, ordered, WorldPackageDraftMergeStrategy::REJECT,
                  reordered.manifests, false, "stable identifiers make declaration ordering irrelevant");
    auto& binding = local.manifests[0].field_sources[0];
    auto* bytes = reinterpret_cast<unsigned char*>(&binding);
    for (std::size_t i = offsetof(WorldPackageFieldSourceBinding, source_id) + sizeof(u32);
         i < offsetof(WorldPackageFieldSourceBinding, field_declaration_fingerprint); ++i) bytes[i] = 0xA5;
    Check(Encode(base.manifests) == Encode(local.manifests), "padding excluded from semantic bytes");
    MergeExpected(base, local, remote, WorldPackageDraftMergeStrategy::REJECT, base.manifests, false,
                  "padding does not conflict");
    auto output = base.manifests;
    output[0].package_id = 771;
    const auto before = Encode(output);
    std::vector<WorldPackageDraftMergeDiagnostic> diagnostics(1); diagnostics[0].package_id = 772;
    const auto code = WorldPackageDraftMerger::Merge(base, base, base,
        static_cast<WorldPackageDraftMergeStrategy>(255), &output, &diagnostics);
    Check(code != ErrorCode::SUCCESS && Encode(output) == before && diagnostics[0].package_id == 772,
          "unknown policy rejected before identical branch shortcut");
}
}
int main() {
    SingleAndConcurrentChanges(); Deletions(); AdditionsAndClassification(); LayoutIndependentAndUnknownPolicy();
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
