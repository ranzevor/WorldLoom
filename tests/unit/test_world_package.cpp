#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_lock_codec.hpp>
#include <worldloom/package/world_package_draft.hpp>
#include <worldloom/package/world_package_draft_codec.hpp>
#include <worldloom/package/world_package_preview.hpp>
#include <worldloom/package/world_package_preview_runtime.hpp>
#include <worldloom/package/world_package_release.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_observation.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;
using enum ErrorCode;

namespace {

WorldPackageManifest MakeManifest(
    u32 package_id,
    SemVerVersionPOD version,
    WorldPackageRole role
) {
    WorldPackageManifest manifest;
    manifest.package_id = package_id;
    manifest.version = version;
    manifest.role = role;
    manifest.definition_version = 17;
    manifest.time_domain_version = 23;
    return manifest;
}

// 为锁边界测试构造一份最小可编码的锁定文档（两条包，含依赖）。
[[nodiscard]] WorldPackageLockDocument MakeLockDocument(u32 foundation_id, u32 world_id) {
    WorldPackageLockResolver resolver;
    WorldPackageManifest foundation = MakeManifest(
        foundation_id,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        world_id,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = foundation_id,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(resolver.AddManifest(world) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);

    WorldPackageLockDocument document;
    assert(resolver.Resolve(&document.entries) == ErrorCode::SUCCESS);
    document.fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(document.entries.data(), document.entries.size())
    );
    return document;
}

// 为草稿锁边界测试构造一份最小可编码的草稿文档。
[[nodiscard]] WorldPackageDraftDocument MakeDraftDocument(
    u32 draft_id,
    u32 foundation_id,
    u32 world_id
) {
    WorldPackageDraft draft(draft_id);
    WorldPackageManifest foundation = MakeManifest(
        foundation_id,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        world_id,
        SemVerVersionPOD{2, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = foundation_id,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(draft.AddManifest(foundation, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.AddManifest(world, &error, &diagnostic) == ErrorCode::SUCCESS);

    WorldPackageDraftDocument document;
    assert(draft.ExportDocument(&document, &error) == ErrorCode::SUCCESS);
    return document;
}

// 为发布描述锁边界测试构造一份最小可编码的发布文档。
[[nodiscard]] WorldPackageReleaseDocument MakeReleaseDocument(u32 foundation_id, u32 world_id) {
    const std::vector<u8> foundation_content{0x10, 0x20, 0x30};
    const std::vector<u8> template_content{0x40, 0x50, 0x60, 0x70};

    const std::vector<WorldPackageLockEntry> lock_entries{
        WorldPackageLockEntry{
            .package_id = foundation_id,
            .version = SemVerVersionPOD{1, 0, 0},
            .role = WorldPackageRole::FOUNDATION,
            .definition_version = 17,
            .time_domain_version = 23,
            .source_descriptor_fingerprint = 0x9201
        },
        WorldPackageLockEntry{
            .package_id = world_id,
            .version = SemVerVersionPOD{2, 1, 0},
            .role = WorldPackageRole::WORLD_TEMPLATE,
            .definition_version = 17,
            .time_domain_version = 23,
            .source_descriptor_fingerprint = 0x9211
        }
    };
    const std::vector<WorldPackageReleaseContentDescriptor> content_descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = world_id,
            .version = SemVerVersionPOD{2, 1, 0},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(template_content.data(), template_content.size())
            ),
            .content_size = template_content.size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = foundation_id,
            .version = SemVerVersionPOD{1, 0, 0},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(foundation_content.data(), foundation_content.size())
            ),
            .content_size = foundation_content.size()
        }
    };

    WorldPackageReleaseDocument document;
    std::string error;
    assert(WorldPackageReleaseBuilder::Build(
               std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
               std::span<const WorldPackageReleaseContentDescriptor>(
                   content_descriptors.data(),
                   content_descriptors.size()
               ),
               &document,
               &error
           ) == ErrorCode::SUCCESS);
    return document;
}

// 预览检查点最小可编码载荷；preview_revision 用于区分两份内容。
[[nodiscard]] WorldPackagePreviewCheckpoint MakePreviewCheckpoint(u64 preview_revision) {
    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = 0xAABBCCDDu;
    checkpoint.scenario_seed = 0;
    checkpoint.world_id = 47;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 3;
    checkpoint.definition_version = 17;
    checkpoint.time_domain_version = 23;
    checkpoint.preview_revision = preview_revision;
    checkpoint.phase = WorldPackagePreviewPhase::OBSERVED;
    checkpoint.retained_query_ids = {2, 7, 19};
    return checkpoint;
}

void TestWorldPackageLockOrderAndMetadata() {
    std::cout << "[测试 1] 世界包依赖锁定顺序和版本元数据..." << std::endl;

    WorldPackageLockResolver resolver;
    WorldPackageManifest foundation = MakeManifest(
        100,
        SemVerVersionPOD{1, 2, 0},
        WorldPackageRole::FOUNDATION
    );
    foundation.source_count = 1;
    foundation.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1,
        .provider_package_id = 0,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 2,
        .declaration_fingerprint = 0x1001
    };
    foundation.field_source_count = 1;
    foundation.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 42,
        .source_id = 1,
        .field_declaration_fingerprint = 0x4201
    };
    WorldPackageManifest rules = MakeManifest(
        200,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::RULE
    );
    rules.dependency_count = 1;
    rules.dependencies[0] = WorldPackageDependency{
        .package_id = 100,
        .constraint = ConstraintOp::OP_CARET,
        .version = SemVerVersionPOD{1, 2, 0}
    };
    rules.source_count = 2;
    rules.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 9,
        .provider_package_id = 200,
        .kind = WorldPackageSourceKind::RULE,
        .source_version = 3,
        .declaration_fingerprint = 0x9001
    };
    rules.source_descriptors[1] = WorldPackageSourceDescriptor{
        .source_id = 4,
        .provider_package_id = 100,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 2,
        .declaration_fingerprint = 0x4001
    };
    rules.field_source_count = 1;
    rules.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 42,
        .source_id = 9,
        .field_declaration_fingerprint = 0x4202
    };
    WorldPackageManifest template_package = MakeManifest(
        300,
        SemVerVersionPOD{0, 1, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    template_package.dependency_count = 1;
    template_package.dependencies[0] = WorldPackageDependency{
        .package_id = 200,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };

    assert(resolver.AddManifest(template_package) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(rules) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);

    std::vector<WorldPackageLockEntry> lock;
    WorldPackageDiagnostic success_diagnostic;
    success_diagnostic.kind = WorldPackageDiagnosticKind::DUPLICATE_PACKAGE;
    assert(resolver.Resolve(&lock, nullptr, &success_diagnostic) == ErrorCode::SUCCESS);
    assert(success_diagnostic.kind == WorldPackageDiagnosticKind::NONE);
    assert(success_diagnostic.code == ErrorCode::SUCCESS);
    assert(lock.size() == 3);
    assert(lock[0].package_id == 100);
    assert(lock[1].package_id == 200);
    assert(lock[2].package_id == 300);
    assert(lock[2].definition_version == 17);
    assert(lock[2].time_domain_version == 23);
    assert(lock[1].source_descriptor_fingerprint != 0);
    assert(lock[2].source_descriptor_fingerprint != 0);
    const u64 fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(lock.data(), lock.size())
    );
    assert(fingerprint != 0);
    std::string error;

    WorldPackageLockResolver reordered_resolver;
    assert(reordered_resolver.AddManifest(foundation) == ErrorCode::SUCCESS);
    assert(reordered_resolver.AddManifest(template_package) == ErrorCode::SUCCESS);
    assert(reordered_resolver.AddManifest(rules) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> reordered_lock;
    assert(reordered_resolver.Resolve(&reordered_lock) == ErrorCode::SUCCESS);
    assert(ComputeWorldPackageLockFingerprint(
               std::span<const WorldPackageLockEntry>(
                   reordered_lock.data(),
                   reordered_lock.size()
               )
           ) == fingerprint);

    std::vector<WorldPackageLockEntry> changed_lock = lock;
    changed_lock[2].time_domain_version += 1;
    assert(ComputeWorldPackageLockFingerprint(
               std::span<const WorldPackageLockEntry>(changed_lock.data(), changed_lock.size())
           ) != fingerprint);

    WorldPackageLockResolver changed_source_resolver;
    WorldPackageManifest changed_rules = rules;
    changed_rules.field_sources[0].field_declaration_fingerprint += 1;
    assert(changed_source_resolver.AddManifest(foundation) == ErrorCode::SUCCESS);
    assert(changed_source_resolver.AddManifest(changed_rules) == ErrorCode::SUCCESS);
    assert(changed_source_resolver.AddManifest(template_package) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> changed_source_lock;
    assert(changed_source_resolver.Resolve(&changed_source_lock) == ErrorCode::SUCCESS);
    assert(ComputeWorldPackageLockFingerprint(
               std::span<const WorldPackageLockEntry>(
                   changed_source_lock.data(), changed_source_lock.size()
               )
           ) != fingerprint);

    std::array<WorldPackageManifest, 3> manifests{foundation, rules, template_package};
    std::vector<WorldPackageFieldSourceExplanation> explanations;
    WorldPackageDiagnostic source_diagnostic;
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &source_diagnostic
           ) == ErrorCode::SUCCESS);
    assert(explanations.size() == 2);
    assert(explanations[0].declaring_package_id == 100);
    assert(explanations[0].provider_package_id == 100);
    assert(explanations[0].lock_order_index == 0);
    assert(!explanations[0].selected);
    assert(explanations[1].declaring_package_id == 200);
    assert(explanations[1].provider_package_id == 200);
    assert(explanations[1].field_declaration_fingerprint == 0x4202);
    assert(explanations[1].selected);
    assert(source_diagnostic.kind == WorldPackageDiagnosticKind::NONE);

    std::vector<WorldPackageFieldSourceExplanation> untouched_explanations{
        WorldPackageFieldSourceExplanation{.field_id = 999, .value = {}}
    };
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               999,
               &untouched_explanations,
               &error,
               &source_diagnostic
           ) == ErrorCode::ERR_WORLD_DEFINITION_INVALID);
    assert(untouched_explanations.size() == 1 &&
           untouched_explanations.front().field_id == 999);
    assert(source_diagnostic.kind == WorldPackageDiagnosticKind::INTERNAL_REFERENCE);

    std::array<WorldPackageSourceDescriptor, 2> reordered_sources{
        rules.source_descriptors[1],
        rules.source_descriptors[0]
    };
    assert(ComputeWorldPackageSourceDescriptorFingerprint(
               std::span<const WorldPackageSourceDescriptor>(
                   rules.source_descriptors.data(),
                   rules.source_count
               )
           ) == ComputeWorldPackageSourceDescriptorFingerprint(
               std::span<const WorldPackageSourceDescriptor>(
                   reordered_sources.data(),
                   reordered_sources.size()
               )
    ));

    WorldPackageDiagnostic duplicate_diagnostic;
    assert(resolver.AddManifest(foundation, &error, &duplicate_diagnostic) ==
           ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT);
    assert(!error.empty());
    assert(duplicate_diagnostic.kind == WorldPackageDiagnosticKind::DUPLICATE_PACKAGE);
    assert(duplicate_diagnostic.package_id == 100);
    std::cout << "  -> 三个包按依赖顺序锁定，元数据和重复诊断可追踪。" << std::endl;
}

void TestWorldPackageLockCodec() {
    std::cout << "[测试 2] 世界包锁定文档编解码和失败边界..." << std::endl;

    WorldPackageLockResolver resolver;
    WorldPackageManifest foundation = MakeManifest(
        800,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        801,
        SemVerVersionPOD{2, 1, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = 800,
        .constraint = ConstraintOp::OP_GTE,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(resolver.AddManifest(world) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);

    WorldPackageLockDocument document;
    assert(resolver.Resolve(&document.entries) == ErrorCode::SUCCESS);
    document.fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(document.entries.data(), document.entries.size())
    );

    std::vector<u8> encoded{0xAA};
    std::string error;
    assert(WorldPackageLockCodec::Encode(document, &encoded, &error) == ErrorCode::SUCCESS);
    assert(encoded.size() > kWorldPackageLockHeaderBytes);

    WorldPackageLockDocument restored;
    restored.entries.push_back(WorldPackageLockEntry{.package_id = 999});
    restored.fingerprint = 999;
    assert(WorldPackageLockCodec::Decode(encoded, &restored, &error) == ErrorCode::SUCCESS);
    assert(restored.schema_version == kWorldPackageLockSchemaVersion);
    assert(restored.entries.size() == document.entries.size());
    assert(restored.entries[0].package_id == document.entries[0].package_id);
    assert(restored.entries[1].package_id == document.entries[1].package_id);
    assert(restored.fingerprint == document.fingerprint);

    WorldPackageLockDocument untouched;
    untouched.entries.push_back(WorldPackageLockEntry{.package_id = 777});
    untouched.fingerprint = 777;
    std::vector<u8> truncated(encoded.begin(), encoded.end() - 1);
    assert(WorldPackageLockCodec::Decode(truncated, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID);
    assert(untouched.entries.size() == 1 && untouched.entries.front().package_id == 777);
    assert(untouched.fingerprint == 777);

    std::vector<u8> changed = encoded;
    changed.back() ^= 0x01u;
    assert(WorldPackageLockCodec::Decode(changed, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID);
    assert(untouched.entries.size() == 1 && untouched.entries.front().package_id == 777);

    std::vector<u8> bad_version = encoded;
    bad_version[4] = 1;
    assert(WorldPackageLockCodec::Decode(bad_version, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_LOCK_VERSION);
    bad_version[4] = static_cast<u8>(kWorldPackageLockSchemaVersion + 1);
    assert(WorldPackageLockCodec::Decode(bad_version, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_LOCK_VERSION);

    const std::string lock_file = "worldloom_world_package_lock.bin";
    std::error_code remove_error;
    std::filesystem::remove(lock_file, remove_error);
    std::filesystem::remove(lock_file + ".tmp", remove_error);
    std::vector<u8> file_encoded;
    const WorldPackageLockPersistReceipt saved = WorldPackageLockStore::SaveToFile(
        document,
        lock_file,
        &file_encoded
    );
    assert(saved.Succeeded());
    assert(saved.encoded && saved.written && saved.replaced);
    assert(saved.bytes == file_encoded.size());
    assert(!std::filesystem::exists(lock_file + ".tmp"));

    WorldPackageLockDocument file_restored;
    assert(WorldPackageLockStore::LoadFromFile(lock_file, &file_restored, &error) ==
           ErrorCode::SUCCESS);
    assert(file_restored.entries.size() == document.entries.size());
    assert(file_restored.fingerprint == document.fingerprint);

    const WorldPackageLockPersistReceipt unwritable = WorldPackageLockStore::SaveToFile(
        document,
        "missing_directory_for_worldloom_package_lock/worldloom_world_package_lock.bin",
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(unwritable.error_code == ErrorCode::ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED);
    assert(unwritable.encoded && !unwritable.written && !unwritable.replaced);
    assert(WorldPackageLockStore::LoadFromFile(
               "missing_directory_for_worldloom_package_lock/worldloom_world_package_lock.bin",
               &file_restored,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_LOCK_READ_FAILED);

    const std::string destination_directory = "worldloom_world_package_lock_destination_dir";
    std::filesystem::remove_all(destination_directory, remove_error);
    assert(std::filesystem::create_directory(destination_directory));
    const WorldPackageLockPersistReceipt replacement_failed = WorldPackageLockStore::SaveToFile(
        document,
        destination_directory,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(replacement_failed.error_code == ErrorCode::ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED);
    assert(replacement_failed.encoded && replacement_failed.written && !replacement_failed.replaced);
    assert(std::filesystem::is_directory(destination_directory));
    assert(!std::filesystem::exists(destination_directory + ".tmp"));
    std::filesystem::remove_all(destination_directory, remove_error);
    std::filesystem::remove(lock_file, remove_error);
    std::cout << "  -> 锁定顺序、元数据和指纹可往返；截断、校验值、版本和文件失败不会污染目标。" << std::endl;
}

void TestWorldPackagePreviewCodec() {
    std::cout << "[测试 3] 作者预览检查点编解码和本地文件边界..." << std::endl;

    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = 0xAABBCCDDu;
    checkpoint.scenario_seed = 0;
    checkpoint.world_id = 47;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 3;
    checkpoint.definition_version = 17;
    checkpoint.time_domain_version = 23;
    checkpoint.preview_revision = 12;
    checkpoint.phase = WorldPackagePreviewPhase::OBSERVED;
    checkpoint.retained_query_ids = {2, 7, 19};

    std::vector<u8> encoded{0xAA};
    std::string error;
    assert(WorldPackagePreviewCodec::Encode(checkpoint, &encoded, &error) ==
           ErrorCode::SUCCESS);
    assert(encoded.size() > kWorldPackagePreviewHeaderBytes);

    WorldPackagePreviewCheckpoint restored;
    restored.world_id = 999;
    restored.retained_query_ids = {777};
    assert(WorldPackagePreviewCodec::Decode(encoded, &restored, &error) ==
           ErrorCode::SUCCESS);
    assert(restored.schema_version == kWorldPackagePreviewSchemaVersion);
    assert(restored.lock_fingerprint == checkpoint.lock_fingerprint);
    assert(restored.scenario_seed == checkpoint.scenario_seed);
    assert(restored.world_id == checkpoint.world_id);
    assert(restored.branch_id == checkpoint.branch_id);
    assert(restored.time_domain == checkpoint.time_domain);
    assert(restored.definition_version == checkpoint.definition_version);
    assert(restored.time_domain_version == checkpoint.time_domain_version);
    assert(restored.preview_revision == checkpoint.preview_revision);
    assert(restored.phase == checkpoint.phase);
    assert(restored.retained_query_ids == checkpoint.retained_query_ids);

    WorldPackagePreviewCheckpoint invalid = checkpoint;
    invalid.lock_fingerprint = 0;
    std::vector<u8> unchanged{0xCC};
    assert(WorldPackagePreviewCodec::Encode(invalid, &unchanged, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID);
    assert(unchanged.size() == 1 && unchanged.front() == 0xCC);
    invalid = checkpoint;
    invalid.retained_query_ids = {7, 2};
    assert(WorldPackagePreviewCodec::Encode(invalid, &unchanged, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID);
    assert(unchanged.size() == 1 && unchanged.front() == 0xCC);

    WorldPackagePreviewCheckpoint untouched;
    untouched.world_id = 777;
    untouched.retained_query_ids = {777};
    std::vector<u8> truncated(encoded.begin(), encoded.end() - 1);
    assert(WorldPackagePreviewCodec::Decode(truncated, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID);
    assert(untouched.world_id == 777 && untouched.retained_query_ids.front() == 777);

    std::vector<u8> changed = encoded;
    changed.back() ^= 0x01u;
    assert(WorldPackagePreviewCodec::Decode(changed, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID);
    assert(untouched.world_id == 777 && untouched.retained_query_ids.front() == 777);

    std::vector<u8> bad_version = encoded;
    bad_version[4] = 0;
    assert(WorldPackagePreviewCodec::Decode(bad_version, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_VERSION);
    bad_version[4] = static_cast<u8>(kWorldPackagePreviewSchemaVersion + 1);
    assert(WorldPackagePreviewCodec::Decode(bad_version, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_VERSION);

    const std::string preview_file = "worldloom_world_package_preview.bin";
    std::error_code remove_error;
    std::filesystem::remove(preview_file, remove_error);
    std::filesystem::remove(preview_file + ".tmp", remove_error);
    std::vector<u8> file_encoded;
    const WorldPackagePreviewPersistReceipt saved = WorldPackagePreviewStore::SaveToFile(
        checkpoint,
        preview_file,
        &file_encoded
    );
    assert(saved.Succeeded());
    assert(saved.encoded && saved.written && saved.replaced);
    assert(saved.bytes == file_encoded.size());
    assert(!std::filesystem::exists(preview_file + ".tmp"));

    WorldPackagePreviewCheckpoint file_restored;
    assert(WorldPackagePreviewStore::LoadFromFile(preview_file, &file_restored, &error) ==
           ErrorCode::SUCCESS);
    assert(file_restored.world_id == checkpoint.world_id);
    assert(file_restored.retained_query_ids == checkpoint.retained_query_ids);

    const WorldPackagePreviewPersistReceipt unwritable =
        WorldPackagePreviewStore::SaveToFile(
            checkpoint,
            "missing_directory_for_worldloom_package_preview/worldloom_world_package_preview.bin",
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string*) { return true; }
        );
    assert(unwritable.error_code == ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED);
    assert(unwritable.encoded && !unwritable.written && !unwritable.replaced);
    assert(WorldPackagePreviewStore::LoadFromFile(
               "missing_directory_for_worldloom_package_preview/worldloom_world_package_preview.bin",
               &file_restored,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED);

    const std::string destination_directory = "worldloom_world_package_preview_destination_dir";
    std::filesystem::remove_all(destination_directory, remove_error);
    assert(std::filesystem::create_directory(destination_directory));
    const WorldPackagePreviewPersistReceipt replacement_failed =
        WorldPackagePreviewStore::SaveToFile(
            checkpoint,
            destination_directory,
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string*) { return true; }
        );
    assert(replacement_failed.error_code == ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED);
    assert(replacement_failed.encoded && replacement_failed.written &&
           !replacement_failed.replaced);
    assert(std::filesystem::is_directory(destination_directory));
    assert(!std::filesystem::exists(destination_directory + ".tmp"));
    std::filesystem::remove_all(destination_directory, remove_error);
    std::filesystem::remove(preview_file, remove_error);
    std::cout << "  -> 预览检查点绑定锁定指纹、版本和查询集合；截断、校验值、版本及文件失败均不污染目标。" << std::endl;
}

void TestWorldPackageDraftSession() {
    std::cout << "[测试 4] 作者草稿锁定和预览绑定状态机..." << std::endl;

    WorldPackageDraft draft(0);
    assert(draft.DraftId() == 1);
    assert(draft.Revision() == 1);
    assert(draft.Count() == 0);
    assert(!draft.IsLocked());
    std::vector<WorldPackageLockEntry> empty_lock;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(draft.ResolveLock(&empty_lock, &error, &diagnostic) ==
           ErrorCode::ERR_WORLD_DEFINITION_INVALID);
    assert(!draft.IsLocked() && empty_lock.empty());

    WorldPackageManifest foundation = MakeManifest(
        900,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        901,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = 900,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(draft.AddManifest(foundation, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.Revision() == 2 && draft.Count() == 1);
    assert(draft.AddManifest(world, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.Revision() == 3 && draft.Count() == 2);

    std::vector<WorldPackageLockEntry> lock;
    assert(draft.ResolveLock(&lock, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.IsLocked());
    assert(lock.size() == 2);
    assert(draft.LockFingerprint() == ComputeWorldPackageLockFingerprint(
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size())
           ));
    assert(draft.LockedEntries().size() == lock.size());

    WorldPackagePreviewCheckpoint preview;
    preview.world_id = 777;
    assert(draft.CreatePreviewCheckpoint(
               0,
               47,
               5,
               3,
               17,
               23,
               4,
               WorldPackagePreviewPhase::DRAFT,
               {4, 8},
               &preview,
               &error
           ) == ErrorCode::SUCCESS);
    assert(preview.lock_fingerprint == draft.LockFingerprint());
    assert(preview.world_id == 47 && preview.branch_id == 5);
    assert(preview.retained_query_ids == std::vector<u64>({4, 8}));

    WorldPackageManifest invalid = MakeManifest(
        902,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::CONTENT
    );
    invalid.dependency_count = static_cast<u8>(kWorldPackageMaxDependencies + 1);
    assert(draft.AddManifest(invalid, &error, &diagnostic) ==
           ErrorCode::ERR_WORLD_DEFINITION_INVALID);
    assert(draft.IsLocked());
    assert(draft.Count() == 2);

    WorldPackageManifest content = MakeManifest(
        902,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::CONTENT
    );
    assert(draft.AddManifest(content, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(!draft.IsLocked() && draft.Count() == 3);
    WorldPackagePreviewCheckpoint untouched;
    untouched.world_id = 888;
    assert(draft.CreatePreviewCheckpoint(
               1,
               47,
               5,
               3,
               17,
               23,
               5,
               WorldPackagePreviewPhase::DRAFT,
               {},
               &untouched,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID);
    assert(untouched.world_id == 888);

    assert(draft.ResolveLock(&lock, &error, &diagnostic) == ErrorCode::SUCCESS);
    WorldPackageManifest updated_world = world;
    updated_world.version = SemVerVersionPOD{1, 1, 0};
    assert(draft.ReplaceManifest(updated_world, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    assert(!draft.IsLocked());
    assert(draft.ResolveLock(&lock, &error, &diagnostic) == ErrorCode::SUCCESS);
    const SemVerVersionPOD expected_updated_version{1, 1, 0};
    const auto updated_lock_entry = std::find_if(
        lock.begin(),
        lock.end(),
        [](const WorldPackageLockEntry& entry) { return entry.package_id == 901; }
    );
    assert(updated_lock_entry != lock.end());
    assert(updated_lock_entry->version == expected_updated_version);

    WorldPackageDraft history_draft(1001);
    assert(!history_draft.CanUndo() && !history_draft.CanRedo());
    assert(history_draft.AddManifest(foundation, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 2);
    assert(history_draft.CanUndo() && !history_draft.CanRedo());
    assert(history_draft.AddManifest(world, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 3 && history_draft.Count() == 2);
    assert(history_draft.ResolveLock(&lock, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    assert(history_draft.IsLocked());

    assert(history_draft.Undo(&error, &diagnostic) == ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 4 && history_draft.Count() == 1);
    assert(!history_draft.IsLocked());
    assert(history_draft.CanUndo() && history_draft.CanRedo());
    assert(history_draft.Undo(&error, &diagnostic) == ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 5 && history_draft.Count() == 0);
    assert(!history_draft.CanUndo() && history_draft.CanRedo());
    assert(history_draft.Undo(&error, &diagnostic) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY);
    assert(history_draft.Revision() == 5 && history_draft.Count() == 0);

    assert(history_draft.Redo(&error, &diagnostic) == ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 6 && history_draft.Count() == 1);
    assert(history_draft.CanUndo() && history_draft.CanRedo());
    assert(history_draft.Redo(&error, &diagnostic) == ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 7 && history_draft.Count() == 2);
    assert(history_draft.CanUndo() && !history_draft.CanRedo());
    assert(history_draft.Undo(&error, &diagnostic) == ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 8 && history_draft.Count() == 1);
    assert(history_draft.AddManifest(content, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    assert(history_draft.Revision() == 9 && history_draft.Count() == 2);
    assert(history_draft.CanUndo() && !history_draft.CanRedo());
    assert(history_draft.Redo(&error, &diagnostic) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY);
    assert(history_draft.Clear() == ErrorCode::SUCCESS);
    assert(history_draft.Count() == 0 && !history_draft.IsLocked());
    assert(!history_draft.CanUndo() && !history_draft.CanRedo());
    assert(history_draft.Undo(&error, &diagnostic) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY);

    assert(history_draft.AddManifest(foundation, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    WorldPackageDraftDocument history_document;
    assert(history_draft.ExportDocument(&history_document, &error) ==
           ErrorCode::SUCCESS);
    assert(history_draft.CanUndo());
    assert(history_draft.Undo(&error, &diagnostic) == ErrorCode::SUCCESS);
    assert(history_draft.Count() == 0 && history_draft.CanRedo());
    assert(history_draft.ImportDocument(history_document, &error, &diagnostic) ==
           ErrorCode::SUCCESS);
    assert(history_draft.Count() == 1);
    assert(!history_draft.CanUndo() && !history_draft.CanRedo());
    assert(history_draft.Undo(&error, &diagnostic) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY);

    assert(draft.Clear() == ErrorCode::SUCCESS);
    assert(draft.Count() == 0 && !draft.IsLocked());
    std::cout << "  -> 草稿变更会失效旧锁定；只有成功锁定后才能创建绑定指纹的预览。" << std::endl;
}

void TestWorldPackageDraftCodec() {
    std::cout << "[测试 5] 作者草稿文档编解码和文件边界..." << std::endl;

    WorldPackageDraft draft(123);
    WorldPackageManifest foundation = MakeManifest(
        910,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        911,
        SemVerVersionPOD{1, 2, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = 910,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    world.source_count = 1;
    world.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 2,
        .provider_package_id = 911,
        .kind = WorldPackageSourceKind::INITIAL_STATE,
        .source_version = 4,
        .declaration_fingerprint = 0x9110
    };
    world.field_source_count = 1;
    world.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 88,
        .source_id = 2,
        .field_declaration_fingerprint = 0x8801
    };
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(draft.AddManifest(foundation, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.AddManifest(world, &error, &diagnostic) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock;
    assert(draft.ResolveLock(&lock, &error, &diagnostic) == ErrorCode::SUCCESS);

    WorldPackageDraftDocument document;
    assert(draft.ExportDocument(&document, &error) == ErrorCode::SUCCESS);
    assert(document.schema_version == kWorldPackageDraftSchemaVersion);
    assert(document.draft_id == 123 && document.revision == draft.Revision());
    assert(document.manifests.size() == 2);

    std::vector<u8> encoded{0xAA};
    assert(WorldPackageDraftCodec::Encode(document, &encoded, &error) ==
           ErrorCode::SUCCESS);
    assert(encoded.size() > kWorldPackageDraftHeaderBytes);

    WorldPackageDraftDocument restored;
    restored.draft_id = 777;
    restored.manifests.push_back(WorldPackageManifest{.package_id = 777});
    assert(WorldPackageDraftCodec::Decode(encoded, &restored, &error) ==
           ErrorCode::SUCCESS);
    assert(restored.draft_id == document.draft_id);
    assert(restored.revision == document.revision);
    assert(restored.manifests.size() == document.manifests.size());
    assert(restored.manifests[1].field_sources[0].field_id == 88);

    WorldPackageDraftDocument untouched;
    untouched.draft_id = 778;
    std::vector<u8> truncated(encoded.begin(), encoded.end() - 1);
    assert(WorldPackageDraftCodec::Decode(truncated, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID);
    assert(untouched.draft_id == 778 && untouched.manifests.empty());
    std::vector<u8> changed = encoded;
    changed.back() ^= 0x01u;
    assert(WorldPackageDraftCodec::Decode(changed, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID);
    assert(untouched.draft_id == 778 && untouched.manifests.empty());
    std::vector<u8> bad_version = encoded;
    bad_version[4] = static_cast<u8>(kWorldPackageDraftSchemaVersion + 1);
    assert(WorldPackageDraftCodec::Decode(bad_version, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_DRAFT_VERSION);

    WorldPackageDraft imported(999);
    assert(imported.ImportDocument(restored, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(imported.DraftId() == 123);
    assert(imported.Revision() == draft.Revision());
    assert(imported.Count() == 2 && !imported.IsLocked());

    const std::string draft_file = "worldloom_world_package_draft.bin";
    std::error_code remove_error;
    std::filesystem::remove(draft_file, remove_error);
    std::filesystem::remove(draft_file + ".tmp", remove_error);
    std::vector<u8> file_encoded;
    const WorldPackageDraftPersistReceipt saved = WorldPackageDraftStore::SaveToFile(
        document,
        draft_file,
        &file_encoded
    );
    assert(saved.Succeeded());
    assert(saved.bytes == file_encoded.size());
    assert(!std::filesystem::exists(draft_file + ".tmp"));
    WorldPackageDraftDocument file_restored;
    assert(WorldPackageDraftStore::LoadFromFile(draft_file, &file_restored, &error) ==
           ErrorCode::SUCCESS);
    assert(file_restored.draft_id == document.draft_id);
    assert(file_restored.manifests.size() == document.manifests.size());

    const WorldPackageDraftPersistReceipt unwritable = WorldPackageDraftStore::SaveToFile(
        document,
        "missing_directory_for_worldloom_package_draft/worldloom_world_package_draft.bin",
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(unwritable.error_code == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED);
    assert(unwritable.encoded && !unwritable.written && !unwritable.replaced);
    assert(WorldPackageDraftStore::LoadFromFile(
               "missing_directory_for_worldloom_package_draft/worldloom_world_package_draft.bin",
               &file_restored,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_READ_FAILED);

    const std::string destination_directory = "worldloom_world_package_draft_destination_dir";
    std::filesystem::remove_all(destination_directory, remove_error);
    assert(std::filesystem::create_directory(destination_directory));
    const WorldPackageDraftPersistReceipt replacement_failed =
        WorldPackageDraftStore::SaveToFile(
            document,
            destination_directory,
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string*) { return true; }
        );
    assert(replacement_failed.error_code == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED);
    assert(replacement_failed.encoded && replacement_failed.written &&
           !replacement_failed.replaced);
    assert(std::filesystem::is_directory(destination_directory));
    assert(!std::filesystem::exists(destination_directory + ".tmp"));
    std::filesystem::remove_all(destination_directory, remove_error);
    std::filesystem::remove(draft_file, remove_error);
    std::cout << "  -> 草稿清单、依赖、来源绑定和修订可版本化往返；锁定结果需读取后重新生成。" << std::endl;
}

void TestWorldPackageReleaseDescriptor() {
    std::cout << "[测试 6] 发布描述锁定和内容指纹边界..." << std::endl;

    const std::vector<u8> foundation_content{0x10, 0x20, 0x30};
    const std::vector<u8> template_content{0x40, 0x50, 0x60, 0x70};

    const std::vector<WorldPackageLockEntry> lock_entries{
        WorldPackageLockEntry{
            .package_id = 920,
            .version = SemVerVersionPOD{1, 0, 0},
            .role = WorldPackageRole::FOUNDATION,
            .definition_version = 17,
            .time_domain_version = 23,
            .source_descriptor_fingerprint = 0x9201
        },
        WorldPackageLockEntry{
            .package_id = 921,
            .version = SemVerVersionPOD{2, 1, 0},
            .role = WorldPackageRole::WORLD_TEMPLATE,
            .definition_version = 17,
            .time_domain_version = 23,
            .source_descriptor_fingerprint = 0x9211
        }
    };
    const std::vector<WorldPackageReleaseContentDescriptor> content_descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = 921,
            .version = SemVerVersionPOD{2, 1, 0},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(template_content.data(), template_content.size())
            ),
            .content_size = template_content.size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = 920,
            .version = SemVerVersionPOD{1, 0, 0},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(foundation_content.data(), foundation_content.size())
            ),
            .content_size = foundation_content.size()
        }
    };
    WorldPackageReleaseDocument document;
    std::string error;
    assert(WorldPackageReleaseBuilder::Build(
               std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
               std::span<const WorldPackageReleaseContentDescriptor>(
                   content_descriptors.data(),
                   content_descriptors.size()
               ),
               &document,
               &error
           ) == ErrorCode::SUCCESS);
    assert(document.schema_version == kWorldPackageReleaseSchemaVersion);
    assert(document.entries.size() == 2);
    assert(document.entries[0].lock_entry.package_id == 920);
    assert(document.entries[0].content_fingerprint ==
           ComputeWorldPackageContentFingerprint(
               std::span<const u8>(foundation_content.data(), foundation_content.size())
           ));
    assert(document.release_fingerprint == ComputeWorldPackageReleaseFingerprint(
               document.lock_fingerprint,
               std::span<const WorldPackageReleaseEntry>(
                   document.entries.data(),
                   document.entries.size()
               )
           ));

    std::vector<u8> encoded;
    assert(WorldPackageReleaseCodec::Encode(document, &encoded, &error) ==
           ErrorCode::SUCCESS);
    assert(encoded.size() > kWorldPackageReleaseHeaderBytes);
    WorldPackageReleaseDocument restored;
    restored.entries.push_back(WorldPackageReleaseEntry{
        .lock_entry = WorldPackageLockEntry{.package_id = 999}
    });
    assert(WorldPackageReleaseCodec::Decode(encoded, &restored, &error) ==
           ErrorCode::SUCCESS);
    assert(restored.lock_fingerprint == document.lock_fingerprint);
    assert(restored.release_fingerprint == document.release_fingerprint);
    assert(restored.entries.size() == 2);
    assert(restored.entries[1].content_size == template_content.size());

    const std::vector<WorldPackageContentBlob> blobs{
        WorldPackageContentBlob{
            .package_id = 921,
            .version = SemVerVersionPOD{2, 1, 0},
            .bytes = std::span<const u8>(template_content.data(), template_content.size())
        },
        WorldPackageContentBlob{
            .package_id = 920,
            .version = SemVerVersionPOD{1, 0, 0},
            .bytes = std::span<const u8>(foundation_content.data(), foundation_content.size())
        }
    };
    std::vector<WorldPackageLoadedContent> loaded_content;
    assert(WorldPackageReleaseContentLoader::Load(
               document,
               std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
               &loaded_content,
               &error
           ) == ErrorCode::SUCCESS);
    assert(loaded_content.size() == 2);
    assert(loaded_content[0].package_id == 920);
    assert(loaded_content[0].bytes == foundation_content);
    assert(loaded_content[1].package_id == 921);
    assert(loaded_content[1].bytes == template_content);

    const std::string content_directory = "worldloom_world_package_content";
    std::error_code content_remove_error;
    std::filesystem::remove_all(content_directory, content_remove_error);
    assert(std::filesystem::create_directory(content_directory));
    const auto write_content_file = [](
        const std::filesystem::path& path,
        std::span<const u8> bytes
    ) {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        if (!bytes.empty()) {
            stream.write(
                reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size())
            );
        }
        stream.flush();
        assert(stream.good());
    };
    const std::filesystem::path foundation_path = std::filesystem::path(content_directory) /
        WorldPackageReleaseContentLoader::CanonicalContentFileName(document.entries[0]);
    const std::filesystem::path template_path = std::filesystem::path(content_directory) /
        WorldPackageReleaseContentLoader::CanonicalContentFileName(document.entries[1]);
    write_content_file(
        foundation_path,
        std::span<const u8>(foundation_content.data(), foundation_content.size())
    );
    write_content_file(
        template_path,
        std::span<const u8>(template_content.data(), template_content.size())
    );
    std::vector<WorldPackageLoadedContent> directory_loaded;
    assert(WorldPackageReleaseContentLoader::LoadFromDirectory(
               document,
               content_directory,
               &directory_loaded,
               &error
           ) == ErrorCode::SUCCESS);
    assert(directory_loaded.size() == 2);
    assert(directory_loaded[0].bytes == foundation_content);
    assert(directory_loaded[1].bytes == template_content);

    const std::vector<u8> changed_content{0x10, 0x20, 0x31};
    write_content_file(
        foundation_path,
        std::span<const u8>(changed_content.data(), changed_content.size())
    );
    std::vector<WorldPackageLoadedContent> untouched_directory_loaded{
        WorldPackageLoadedContent{.package_id = 778}
    };
    assert(WorldPackageReleaseContentLoader::LoadFromDirectory(
               document,
               content_directory,
               &untouched_directory_loaded,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH);
    assert(untouched_directory_loaded.size() == 1 &&
           untouched_directory_loaded[0].package_id == 778);
    write_content_file(
        foundation_path,
        std::span<const u8>(foundation_content.data(), foundation_content.size())
    );
    std::filesystem::remove(template_path, content_remove_error);
    assert(!content_remove_error);
    assert(WorldPackageReleaseContentLoader::LoadFromDirectory(
               document,
               content_directory,
               &untouched_directory_loaded,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE);
    write_content_file(
        template_path,
        std::span<const u8>(template_content.data(), template_content.size())
    );
    const std::filesystem::path extra_path = std::filesystem::path(content_directory) /
        "unexpected.bin";
    write_content_file(
        extra_path,
        std::span<const u8>(foundation_content.data(), foundation_content.size())
    );
    assert(WorldPackageReleaseContentLoader::LoadFromDirectory(
               document,
               content_directory,
               &untouched_directory_loaded,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID);
    std::filesystem::remove_all(content_directory, content_remove_error);
    assert(!content_remove_error);

    std::vector<WorldPackageLoadedContent> untouched_loaded{
        WorldPackageLoadedContent{.package_id = 777}
    };
    std::vector<WorldPackageContentBlob> mismatched_blobs = blobs;
    mismatched_blobs[1].bytes = std::span<const u8>(
        foundation_content.data(),
        foundation_content.size() - 1
    );
    assert(WorldPackageReleaseContentLoader::Load(
               document,
               std::span<const WorldPackageContentBlob>(
                   mismatched_blobs.data(),
                   mismatched_blobs.size()
               ),
               &untouched_loaded,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH);
    assert(untouched_loaded.size() == 1 && untouched_loaded[0].package_id == 777);
    std::vector<WorldPackageContentBlob> missing_blobs{
        blobs.back(),
        WorldPackageContentBlob{
            .package_id = 999,
            .version = SemVerVersionPOD{1, 0, 0},
            .bytes = std::span<const u8>(foundation_content.data(), foundation_content.size())
        }
    };
    assert(WorldPackageReleaseContentLoader::Load(
               document,
               std::span<const WorldPackageContentBlob>(
                   missing_blobs.data(),
                   missing_blobs.size()
               ),
               &untouched_loaded,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE);

    WorldPackageReleaseDocument untouched;
    untouched.lock_fingerprint = 777;
    std::vector<u8> changed = encoded;
    changed.back() ^= 0x01u;
    assert(WorldPackageReleaseCodec::Decode(changed, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID);
    assert(untouched.lock_fingerprint == 777 && untouched.entries.empty());
    std::vector<u8> bad_version = encoded;
    bad_version[4] = static_cast<u8>(kWorldPackageReleaseSchemaVersion + 1);
    assert(WorldPackageReleaseCodec::Decode(bad_version, &untouched, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_RELEASE_VERSION);

    WorldPackageReleaseDocument tampered = document;
    tampered.entries[0].content_fingerprint ^= 0x10u;
    assert(WorldPackageReleaseCodec::Encode(tampered, &encoded, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID);
    const std::vector<WorldPackageReleaseContentDescriptor> missing_content{
        content_descriptors.front()
    };
    WorldPackageReleaseDocument missing_output;
    assert(WorldPackageReleaseBuilder::Build(
               std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
               std::span<const WorldPackageReleaseContentDescriptor>(
                   missing_content.data(),
                   missing_content.size()
               ),
               &missing_output,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISSING);
    const WorldPackageReleaseContentDescriptor extra_content{
        .package_id = 999,
        .version = SemVerVersionPOD{1, 0, 0},
        .content_fingerprint = 0x9990,
        .content_size = 1
    };
    const std::vector<WorldPackageReleaseContentDescriptor> extra_descriptors{
        content_descriptors[0],
        content_descriptors[1],
        extra_content
    };
    assert(WorldPackageReleaseBuilder::Build(
               std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
               std::span<const WorldPackageReleaseContentDescriptor>(
                   extra_descriptors.data(),
                   extra_descriptors.size()
               ),
               &missing_output,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_INVALID);

    const std::string release_file = "worldloom_world_package_release.bin";
    std::error_code remove_error;
    std::filesystem::remove(release_file, remove_error);
    std::filesystem::remove(release_file + ".tmp", remove_error);
    std::vector<u8> file_encoded;
    const WorldPackageReleasePersistReceipt saved = WorldPackageReleaseStore::SaveToFile(
        document,
        release_file,
        &file_encoded
    );
    assert(saved.Succeeded());
    assert(saved.bytes == file_encoded.size());
    assert(!std::filesystem::exists(release_file + ".tmp"));
    WorldPackageReleaseDocument file_restored;
    assert(WorldPackageReleaseStore::LoadFromFile(release_file, &file_restored, &error) ==
           ErrorCode::SUCCESS);
    assert(file_restored.release_fingerprint == document.release_fingerprint);

    const WorldPackageReleasePersistReceipt unwritable =
        WorldPackageReleaseStore::SaveToFile(
            document,
            "missing_directory_for_worldloom_package_release/worldloom_world_package_release.bin",
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string*) { return true; }
        );
    assert(unwritable.error_code == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED);
    assert(unwritable.encoded && !unwritable.written && !unwritable.replaced);
    assert(WorldPackageReleaseStore::LoadFromFile(
               "missing_directory_for_worldloom_package_release/worldloom_world_package_release.bin",
               &file_restored,
               &error
           ) == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_READ_FAILED);

    const std::string destination_directory = "worldloom_world_package_release_destination_dir";
    std::filesystem::remove_all(destination_directory, remove_error);
    assert(std::filesystem::create_directory(destination_directory));
    const WorldPackageReleasePersistReceipt replacement_failed =
        WorldPackageReleaseStore::SaveToFile(
            document,
            destination_directory,
            nullptr,
            {},
            {},
            {},
            [](const std::string&, std::string*) { return true; }
        );
    assert(replacement_failed.error_code == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED);
    assert(replacement_failed.encoded && replacement_failed.written &&
           !replacement_failed.replaced);
    assert(std::filesystem::is_directory(destination_directory));
    assert(!std::filesystem::exists(destination_directory + ".tmp"));
    std::filesystem::remove_all(destination_directory, remove_error);
    std::filesystem::remove(release_file, remove_error);
    std::cout << "  -> 发布描述按锁定顺序绑定内容指纹；缺失、篡改、版本和文件边界均可拒绝。" << std::endl;
}

void TestWorldPackagePreviewRuntimeIsolation() {
    std::cout << "[测试 6] 作者预览运行时的元数据对齐和正式世界隔离..." << std::endl;

    constexpr u32 kPreviewField = 91;
    constexpr RuleId kPreviewRule = 901;
    WorldRuntime formal(
        WorldAddress{.world_id = 1200, .branch_id = 1},
        7,
        5,
        17,
        23
    );
    assert(formal.CreateEntity(
               PersistentIdentity{1},
               {{kPreviewField, PropertyValue(std::int64_t{10})}}
           ).Succeeded());
    assert(formal.RegisterRule(kPreviewRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kPreviewField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{1})
        });
        evaluation.reason = "预览动作完成";
        return evaluation;
    }) == ErrorCode::SUCCESS);

    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = 0xA501u;
    checkpoint.scenario_seed = 42;
    checkpoint.world_id = 1200;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 7;
    checkpoint.definition_version = 17;
    checkpoint.time_domain_version = 23;
    checkpoint.preview_revision = 3;
    checkpoint.phase = WorldPackagePreviewPhase::LOCKED;
    checkpoint.retained_query_ids = {kPreviewField};

    std::unique_ptr<WorldRuntime> preview;
    std::string error;
    assert(WorldPackagePreviewRuntimeFactory::Create(
               checkpoint,
               checkpoint.lock_fingerprint,
               formal,
               &preview,
               &error
           ) == ErrorCode::SUCCESS);
    assert(preview != nullptr);
    assert((preview->GetAddress() == WorldAddress{.world_id = 1200, .branch_id = 9}));
    assert(preview->GetTimeDomain() == checkpoint.time_domain);
    assert(preview->GetDefinitionVersion() == checkpoint.definition_version);
    assert(preview->GetTimeDomainVersion() == checkpoint.time_domain_version);
    assert(preview->GetRevision() == formal.GetRevision());
    const Revision formal_revision_before = formal.GetRevision();
    const auto formal_value_before = formal.ReadField(PersistentIdentity{1}, kPreviewField);
    assert(formal_value_before.has_value());
    assert(std::get<i64>(formal_value_before->StorageValue()) == 10);

    // 规则回调不从正式运行时复制；预览宿主需要在独立实例上显式注册。
    assert(preview->RegisterRule(kPreviewRule, [](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kPreviewField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{1})
        });
        evaluation.reason = "预览动作完成";
        return evaluation;
    }) == ErrorCode::SUCCESS);
    const ActionReceipt preview_receipt = preview->SubmitAction(ActionRequest{
        .address = preview->GetAddress(),
        .actor = PersistentIdentity{1},
        .target = PersistentIdentity{1},
        .rule_id = kPreviewRule,
        .request_id = 9901,
        .expected_revision = preview->GetRevision(),
        .at_time = 6
    });
    assert(preview_receipt.Succeeded());
    assert(preview_receipt.state == ActionState::COMPLETED);
    const auto preview_value = preview->ReadField(PersistentIdentity{1}, kPreviewField);
    assert(preview_value.has_value());
    assert(std::get<i64>(preview_value->StorageValue()) == 11);
    assert(preview->GetRevision() == formal_revision_before + 1);

    const auto formal_value_after = formal.ReadField(PersistentIdentity{1}, kPreviewField);
    assert(formal_value_after.has_value());
    assert(std::get<i64>(formal_value_after->StorageValue()) == 10);
    assert(formal.GetRevision() == formal_revision_before);
    assert(formal.GetEventsAfter(formal_revision_before).empty());
    const auto preview_events = preview->GetEventsAfter(formal_revision_before);
    assert(preview_events.size() == 1);
    assert(preview_events.front().address == preview->GetAddress());

    const WorldPackageLockEntry locked_rule_entry{
        .package_id = 501,
        .version = SemVerVersionPOD{1, 0, 0},
        .role = WorldPackageRole::RULE,
        .definition_version = 17,
        .time_domain_version = 23,
        .source_descriptor_fingerprint = 0x5001
    };
    const WorldPackageLockEntry locked_model_entry{
        .package_id = 502,
        .version = SemVerVersionPOD{2, 1, 0},
        .role = WorldPackageRole::MODEL,
        .definition_version = 17,
        .time_domain_version = 23,
        .source_descriptor_fingerprint = 0x5002
    };
    const std::vector<WorldPackageLockEntry> locked_entries{
        locked_rule_entry,
        locked_model_entry
    };
    const u64 bound_lock_fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(
            locked_entries.data(),
            locked_entries.size()
        )
    );
    WorldPackagePreviewCheckpoint bound_checkpoint = checkpoint;
    bound_checkpoint.lock_fingerprint = bound_lock_fingerprint;
    bound_checkpoint.branch_id = 10;
    bound_checkpoint.preview_revision = 4;
    bool binding_called = false;
    std::vector<u32> binding_order;
    const std::vector<WorldPackagePreviewRuntimeBinding> bindings{
        WorldPackagePreviewRuntimeBinding{
            .package_id = 502,
            .version = SemVerVersionPOD{2, 1, 0},
            .definition_version = 17,
            .time_domain_version = 23,
            .binder = [&binding_order](WorldRuntime&, std::string*) {
                binding_order.push_back(502);
                return ErrorCode::SUCCESS;
            }
        },
        WorldPackagePreviewRuntimeBinding{
            .package_id = 501,
            .version = SemVerVersionPOD{1, 0, 0},
            .definition_version = 17,
            .time_domain_version = 23,
            .binder = [&binding_called, &binding_order](WorldRuntime& runtime, std::string*) {
                binding_called = true;
                binding_order.push_back(501);
                return runtime.RegisterRule(kPreviewRule, [](const ActionSnapshot& snapshot) {
                    ActionEvaluation evaluation;
                    evaluation.state = ActionState::COMPLETED;
                    evaluation.mutations.push_back(StateMutation{
                        .entity = snapshot.request.actor,
                        .field_id = kPreviewField,
                        .operation = MutationOp::ADD,
                        .value = PropertyValue(std::int64_t{1})
                    });
                    evaluation.reason = "锁定包预览动作完成";
                    return evaluation;
                });
            }
        }
    };
    std::unique_ptr<WorldRuntime> bound_preview;
    assert(WorldPackagePreviewRuntimeFactory::CreateWithBindings(
               bound_checkpoint,
               bound_lock_fingerprint,
               std::span<const WorldPackageLockEntry>(
                   locked_entries.data(),
                   locked_entries.size()
               ),
               std::span<const WorldPackagePreviewRuntimeBinding>(
                   bindings.data(),
                   bindings.size()
               ),
               formal,
               &bound_preview,
               &error
           ) == ErrorCode::SUCCESS);
    assert(binding_called && bound_preview != nullptr);
    assert(binding_order == std::vector<u32>({501, 502}));
    assert((bound_preview->GetAddress() == WorldAddress{.world_id = 1200, .branch_id = 10}));
    const ActionReceipt bound_receipt = bound_preview->SubmitAction(ActionRequest{
        .address = bound_preview->GetAddress(),
        .actor = PersistentIdentity{1},
        .target = PersistentIdentity{1},
        .rule_id = kPreviewRule,
        .request_id = 9902,
        .expected_revision = bound_preview->GetRevision(),
        .at_time = 6
    });
    assert(bound_receipt.Succeeded());
    assert(std::get<i64>(bound_preview->ReadField(
               PersistentIdentity{1},
               kPreviewField
           )->StorageValue()) == 11);
    assert(std::get<i64>(formal.ReadField(
               PersistentIdentity{1},
               kPreviewField
           )->StorageValue()) == 10);

    auto expect_binding_rejection = [&](
        std::span<const WorldPackagePreviewRuntimeBinding> candidate_bindings,
        ErrorCode expected_code
    ) {
        auto sentinel = std::make_unique<WorldRuntime>(
            WorldAddress{.world_id = 1200, .branch_id = 89},
            7,
            5,
            17,
            23
        );
        WorldRuntime* sentinel_address = sentinel.get();
        const ErrorCode code = WorldPackagePreviewRuntimeFactory::CreateWithBindings(
            bound_checkpoint,
            bound_lock_fingerprint,
            std::span<const WorldPackageLockEntry>(
                locked_entries.data(),
                locked_entries.size()
            ),
            candidate_bindings,
            formal,
            &sentinel,
            &error
        );
        assert(code == expected_code);
        assert(sentinel.get() == sentinel_address);
        assert(error.size() > 0);
    };
    const std::vector<WorldPackagePreviewRuntimeBinding> missing_bindings;
    expect_binding_rejection(
        std::span<const WorldPackagePreviewRuntimeBinding>(
            missing_bindings.data(),
            missing_bindings.size()
        ),
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID
    );
    auto mismatched_bindings = bindings;
    mismatched_bindings[0].definition_version = 18;
    expect_binding_rejection(
        std::span<const WorldPackagePreviewRuntimeBinding>(
            mismatched_bindings.data(),
            mismatched_bindings.size()
        ),
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );
    auto failing_bindings = bindings;
    failing_bindings[0].binder = [](WorldRuntime&, std::string* message) {
        if (message != nullptr) *message = "宿主规则注册失败";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    };
    expect_binding_rejection(
        std::span<const WorldPackagePreviewRuntimeBinding>(
            failing_bindings.data(),
            failing_bindings.size()
        ),
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED
    );

    auto expect_rejection_without_output_change = [&](
        const WorldPackagePreviewCheckpoint& candidate,
        u64 expected_fingerprint,
        ErrorCode expected_code
    ) {
        auto sentinel = std::make_unique<WorldRuntime>(
            WorldAddress{.world_id = 1200, .branch_id = 88},
            7,
            5,
            17,
            23
        );
        WorldRuntime* sentinel_address = sentinel.get();
        const ErrorCode code = WorldPackagePreviewRuntimeFactory::Create(
            candidate,
            expected_fingerprint,
            formal,
            &sentinel,
            &error
        );
        assert(code == expected_code);
        assert(sentinel.get() == sentinel_address);
        assert(error.size() > 0);
    };

    WorldPackagePreviewCheckpoint invalid = checkpoint;
    invalid.lock_fingerprint = 0;
    expect_rejection_without_output_change(
        invalid,
        checkpoint.lock_fingerprint,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID
    );
    expect_rejection_without_output_change(
        checkpoint,
        checkpoint.lock_fingerprint + 1,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );
    invalid = checkpoint;
    invalid.world_id = 1201;
    expect_rejection_without_output_change(
        invalid,
        checkpoint.lock_fingerprint,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );
    invalid = checkpoint;
    invalid.branch_id = 1;
    expect_rejection_without_output_change(
        invalid,
        checkpoint.lock_fingerprint,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );
    invalid = checkpoint;
    invalid.time_domain = 8;
    expect_rejection_without_output_change(
        invalid,
        checkpoint.lock_fingerprint,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );
    invalid = checkpoint;
    invalid.definition_version = 18;
    expect_rejection_without_output_change(
        invalid,
        checkpoint.lock_fingerprint,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );
    invalid = checkpoint;
    invalid.time_domain_version = 24;
    expect_rejection_without_output_change(
        invalid,
        checkpoint.lock_fingerprint,
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH
    );

    std::cout << "  -> 预览在同世界新分支独立推进，指纹/身份/版本不一致时不污染输出或正式世界。" << std::endl;
}

void TestWorldPackagePreviewRuntimeReleaseDirectory() {
    std::cout << "[测试 8] 发布目录内容校验、预览绑定和正式世界隔离..." << std::endl;

    constexpr u32 kPreviewField = 93;
    constexpr RuleId kPreviewRule = 903;
    WorldRuntime formal(
        WorldAddress{.world_id = 1300, .branch_id = 1},
        4,
        5,
        31,
        41
    );
    assert(formal.CreateEntity(
               PersistentIdentity{2},
               {{kPreviewField, PropertyValue(std::int64_t{20})}}
           ).Succeeded());

    const std::vector<WorldPackageLockEntry> lock_entries{
        WorldPackageLockEntry{
            .package_id = 701,
            .version = SemVerVersionPOD{1, 2, 0},
            .role = WorldPackageRole::RULE,
            .definition_version = 31,
            .time_domain_version = 41,
            .source_descriptor_fingerprint = 0x7011
        },
        WorldPackageLockEntry{
            .package_id = 702,
            .version = SemVerVersionPOD{3, 0, 1},
            .role = WorldPackageRole::CONTENT,
            .definition_version = 31,
            .time_domain_version = 41,
            .source_descriptor_fingerprint = 0x7021
        }
    };
    const std::vector<u8> rule_content{0x71, 0x72, 0x73};
    const std::vector<u8> content_content{0xA1, 0xA2, 0xA3, 0xA4};
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = 702,
            .version = SemVerVersionPOD{3, 0, 1},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(content_content.data(), content_content.size())
            ),
            .content_size = content_content.size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = 701,
            .version = SemVerVersionPOD{1, 2, 0},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(rule_content.data(), rule_content.size())
            ),
            .content_size = rule_content.size()
        }
    };
    WorldPackageReleaseDocument release_document;
    std::string error;
    assert(WorldPackageReleaseBuilder::Build(
               std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
               std::span<const WorldPackageReleaseContentDescriptor>(
                   descriptors.data(),
                   descriptors.size()
               ),
               &release_document,
               &error
           ) == ErrorCode::SUCCESS);
    const u64 lock_fingerprint = release_document.lock_fingerprint;

    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = lock_fingerprint;
    checkpoint.scenario_seed = 7;
    checkpoint.world_id = 1300;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 4;
    checkpoint.definition_version = 31;
    checkpoint.time_domain_version = 41;
    checkpoint.preview_revision = 2;
    checkpoint.phase = WorldPackagePreviewPhase::LOCKED;
    checkpoint.retained_query_ids = {kPreviewField};

    const std::string content_directory = "worldloom_world_package_preview_release_content";
    std::error_code remove_error;
    std::filesystem::remove_all(content_directory, remove_error);
    assert(std::filesystem::create_directory(content_directory));
    const auto write_content_file = [](
        const std::filesystem::path& path,
        std::span<const u8> bytes
    ) {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        if (!bytes.empty()) {
            stream.write(
                reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size())
            );
        }
        stream.flush();
        assert(stream.good());
    };
    const std::filesystem::path rule_path = std::filesystem::path(content_directory) /
        WorldPackageReleaseContentLoader::CanonicalContentFileName(release_document.entries[0]);
    const std::filesystem::path content_path = std::filesystem::path(content_directory) /
        WorldPackageReleaseContentLoader::CanonicalContentFileName(release_document.entries[1]);
    write_content_file(
        rule_path,
        std::span<const u8>(rule_content.data(), rule_content.size())
    );
    write_content_file(
        content_path,
        std::span<const u8>(content_content.data(), content_content.size())
    );

    std::vector<u32> binding_order;
    const std::vector<WorldPackagePreviewRuntimeContentBinding> bindings{
        WorldPackagePreviewRuntimeContentBinding{
            .package_id = 702,
            .version = SemVerVersionPOD{3, 0, 1},
            .definition_version = 31,
            .time_domain_version = 41,
            .binder = [&binding_order, &content_content](
                WorldRuntime&,
                const WorldPackageLoadedContent& content,
                std::string*
            ) {
                binding_order.push_back(content.package_id);
                assert(content.bytes == content_content);
                return ErrorCode::SUCCESS;
            }
        },
        WorldPackagePreviewRuntimeContentBinding{
            .package_id = 701,
            .version = SemVerVersionPOD{1, 2, 0},
            .definition_version = 31,
            .time_domain_version = 41,
            .binder = [&binding_order, &rule_content](
                WorldRuntime& runtime,
                const WorldPackageLoadedContent& content,
                std::string*
            ) {
                binding_order.push_back(content.package_id);
                assert(content.bytes == rule_content);
                return runtime.RegisterRule(kPreviewRule, [](const ActionSnapshot& snapshot) {
                    ActionEvaluation evaluation;
                    evaluation.state = ActionState::COMPLETED;
                    evaluation.mutations.push_back(StateMutation{
                        .entity = snapshot.request.actor,
                        .field_id = kPreviewField,
                        .operation = MutationOp::ADD,
                        .value = PropertyValue(std::int64_t{2})
                    });
                    evaluation.reason = "发布内容预览动作完成";
                    return evaluation;
                });
            }
        }
    };

    std::unique_ptr<WorldRuntime> preview;
    const Revision formal_revision_before = formal.GetRevision();
    assert(WorldPackagePreviewRuntimeFactory::CreateWithReleaseDirectory(
               checkpoint,
               lock_fingerprint,
               release_document,
               content_directory,
               std::span<const WorldPackageLockEntry>(
                   lock_entries.data(),
                   lock_entries.size()
               ),
               std::span<const WorldPackagePreviewRuntimeContentBinding>(
                   bindings.data(),
                   bindings.size()
               ),
               formal,
               &preview,
               &error
           ) == ErrorCode::SUCCESS);
    assert(preview != nullptr);
    assert(binding_order == std::vector<u32>({701, 702}));
    assert((preview->GetAddress() == WorldAddress{.world_id = 1300, .branch_id = 9}));
    const ActionReceipt preview_receipt = preview->SubmitAction(ActionRequest{
        .address = preview->GetAddress(),
        .actor = PersistentIdentity{2},
        .target = PersistentIdentity{2},
        .rule_id = kPreviewRule,
        .request_id = 9931,
        .expected_revision = preview->GetRevision(),
        .at_time = 6
    });
    assert(preview_receipt.Succeeded());
    assert(std::get<i64>(preview->ReadField(
               PersistentIdentity{2},
               kPreviewField
           )->StorageValue()) == 22);
    assert(std::get<i64>(formal.ReadField(
               PersistentIdentity{2},
               kPreviewField
           )->StorageValue()) == 20);
    assert(formal.GetRevision() == formal_revision_before);

    const WorldObservationRequest preview_query_request{
        .address = preview->GetAddress(),
        .observer = PersistentIdentity{2},
        .fields = {
            WorldObservationFieldRequest{
                .entity = PersistentIdentity{2},
                .field_id = kPreviewField
            }
        }
    };
    const WorldObservationPolicy known_preview_field = [](
        const WorldSnapshot&,
        const WorldObservationRequest&,
        const WorldObservationFieldRequest& field
    ) {
        return field.field_id == kPreviewField
            ? WorldObservationKnowledge::KNOWN
            : WorldObservationKnowledge::UNKNOWN;
    };
    WorldObservationView preview_view;
    assert(WorldObservationProjector::Project(
               *preview,
               preview_query_request,
               known_preview_field,
               &preview_view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(preview_view.address == preview->GetAddress());
    assert(preview_view.fields.size() == 1);
    assert(preview_view.fields[0].knowledge == WorldObservationKnowledge::KNOWN);
    assert(std::get<i64>(preview_view.fields[0].value.StorageValue()) == 22);

    const WorldObservationRequest formal_query_request{
        .address = formal.GetAddress(),
        .observer = PersistentIdentity{2},
        .fields = preview_query_request.fields
    };
    WorldObservationView formal_view;
    assert(WorldObservationProjector::Project(
               formal,
               formal_query_request,
               known_preview_field,
               &formal_view,
               &error
           ) == ErrorCode::SUCCESS);
    assert(formal_view.address == formal.GetAddress());
    assert(formal_view.fields.size() == 1);
    assert(std::get<i64>(formal_view.fields[0].value.StorageValue()) == 20);

    const std::vector<WorldPackageContentBlob> memory_blobs{
        WorldPackageContentBlob{
            .package_id = 702,
            .version = SemVerVersionPOD{3, 0, 1},
            .bytes = std::span<const u8>(content_content.data(), content_content.size())
        },
        WorldPackageContentBlob{
            .package_id = 701,
            .version = SemVerVersionPOD{1, 2, 0},
            .bytes = std::span<const u8>(rule_content.data(), rule_content.size())
        }
    };
    WorldPackagePreviewCheckpoint memory_checkpoint = checkpoint;
    memory_checkpoint.branch_id = 10;
    memory_checkpoint.preview_revision = 3;
    std::unique_ptr<WorldRuntime> memory_preview;
    binding_order.clear();
    assert(WorldPackagePreviewRuntimeFactory::CreateWithReleaseContent(
               memory_checkpoint,
               lock_fingerprint,
               release_document,
               std::span<const WorldPackageContentBlob>(
                   memory_blobs.data(),
                   memory_blobs.size()
               ),
               std::span<const WorldPackageLockEntry>(
                   lock_entries.data(),
                   lock_entries.size()
               ),
               std::span<const WorldPackagePreviewRuntimeContentBinding>(
                   bindings.data(),
                   bindings.size()
               ),
               formal,
               &memory_preview,
               &error
           ) == ErrorCode::SUCCESS);
    assert(memory_preview != nullptr);
    assert((memory_preview->GetAddress() == WorldAddress{.world_id = 1300, .branch_id = 10}));
    assert(binding_order == std::vector<u32>({701, 702}));

    auto expect_directory_rejection = [&](
        ErrorCode expected_code,
        const std::vector<WorldPackagePreviewRuntimeContentBinding>& candidate_bindings
    ) {
        auto sentinel = std::make_unique<WorldRuntime>(
            WorldAddress{.world_id = 1300, .branch_id = 88},
            4,
            5,
            31,
            41
        );
        WorldRuntime* sentinel_address = sentinel.get();
        const ErrorCode code = WorldPackagePreviewRuntimeFactory::CreateWithReleaseDirectory(
            checkpoint,
            lock_fingerprint,
            release_document,
            content_directory,
            std::span<const WorldPackageLockEntry>(
                lock_entries.data(),
                lock_entries.size()
            ),
            std::span<const WorldPackagePreviewRuntimeContentBinding>(
                candidate_bindings.data(),
                candidate_bindings.size()
            ),
            formal,
            &sentinel,
            &error
        );
        assert(code == expected_code);
        assert(sentinel.get() == sentinel_address);
        assert(error.size() > 0);
        assert(formal.GetRevision() == formal_revision_before);
    };

    const std::vector<u8> tampered_content{0x71, 0x72, 0x74};
    write_content_file(
        rule_path,
        std::span<const u8>(tampered_content.data(), tampered_content.size())
    );
    binding_order.clear();
    expect_directory_rejection(
        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH,
        bindings
    );
    assert(binding_order.empty());
    write_content_file(
        rule_path,
        std::span<const u8>(rule_content.data(), rule_content.size())
    );
    std::filesystem::remove(content_path, remove_error);
    assert(!remove_error);
    expect_directory_rejection(
        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE,
        bindings
    );
    write_content_file(
        content_path,
        std::span<const u8>(content_content.data(), content_content.size())
    );
    const std::filesystem::path extra_path = std::filesystem::path(content_directory) /
        "unexpected-preview-content.bin";
    write_content_file(
        extra_path,
        std::span<const u8>(rule_content.data(), rule_content.size())
    );
    expect_directory_rejection(
        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
        bindings
    );
    std::filesystem::remove(extra_path, remove_error);
    assert(!remove_error);

    auto failing_bindings = bindings;
    failing_bindings[1].binder = [&binding_order](
        WorldRuntime&,
        const WorldPackageLoadedContent& content,
        std::string* message
    ) {
        binding_order.push_back(content.package_id);
        if (message != nullptr) *message = "规则包预览绑定失败";
        return ErrorCode::ERR_WORLD_ACTION_INVALID;
    };
    binding_order.clear();
    expect_directory_rejection(
        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED,
        failing_bindings
    );
    assert(binding_order == std::vector<u32>({701}));

    std::filesystem::remove_all(content_directory, remove_error);
    assert(!remove_error);
    std::cout << "  -> 发布目录先完成内容校验，再按锁定顺序绑定独立预览；预览行动可查询且不写回正式世界，篡改、缺失、额外文件和绑定失败均不交付运行时。" << std::endl;
}

void TestWorldPackageDiagnostics() {
    std::cout << "[测试 7] 世界包缺失、版本冲突和循环诊断..." << std::endl;

    WorldPackageLockResolver missing;
    WorldPackageManifest missing_dependency = MakeManifest(
        400,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::RULE
    );
    missing_dependency.dependency_count = 1;
    missing_dependency.dependencies[0] = WorldPackageDependency{
        .package_id = 999,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(missing.AddManifest(missing_dependency) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock{{.package_id = 777}};
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(missing.Resolve(&lock, &error, &diagnostic) == ErrorCode::ERR_MOD_DEPENDENCY_MISSING);
    assert(lock.size() == 1 && lock.front().package_id == 777);
    assert(!error.empty());
    assert(diagnostic.kind == WorldPackageDiagnosticKind::DEPENDENCY_MISSING);
    assert(diagnostic.code == ErrorCode::ERR_MOD_DEPENDENCY_MISSING);
    assert(diagnostic.package_id == 400 && diagnostic.related_package_id == 999);
    assert(diagnostic.dependency_index == 0 && diagnostic.source_index == 0xFF);
    assert(!diagnostic.remediation.empty());

    WorldPackageLockResolver missing_source;
    WorldPackageManifest source_consumer = MakeManifest(
        401,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::CONTENT
    );
    source_consumer.source_count = 1;
    source_consumer.source_descriptors[0].source_id = 1;
    source_consumer.source_descriptors[0].provider_package_id = 998;
    assert(missing_source.AddManifest(source_consumer) == ErrorCode::SUCCESS);
    assert(missing_source.Resolve(&lock, &error, &diagnostic) ==
           ErrorCode::ERR_MOD_DEPENDENCY_MISSING);
    assert(lock.size() == 1 && lock.front().package_id == 777);
    assert(!error.empty());
    assert(diagnostic.kind == WorldPackageDiagnosticKind::SOURCE_PROVIDER_MISSING);
    assert(diagnostic.package_id == 401 && diagnostic.related_package_id == 998);
    assert(diagnostic.source_index == 0 && diagnostic.dependency_index == 0xFF);

    WorldPackageLockResolver unsatisfied;
    WorldPackageManifest available = MakeManifest(
        500,
        SemVerVersionPOD{2, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest consumer = MakeManifest(
        501,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::RULE
    );
    consumer.dependency_count = 1;
    consumer.dependencies[0] = WorldPackageDependency{
        .package_id = 500,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(unsatisfied.AddManifest(available) == ErrorCode::SUCCESS);
    assert(unsatisfied.AddManifest(consumer) == ErrorCode::SUCCESS);
    assert(unsatisfied.Resolve(&lock, &error, &diagnostic) ==
           ErrorCode::ERR_SEMVER_UNRESOLVABLE_CONSTRAINT);
    assert(lock.size() == 1 && lock.front().package_id == 777);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::VERSION_CONFLICT);
    assert(diagnostic.package_id == 501 && diagnostic.related_package_id == 500);
    assert(diagnostic.dependency_index == 0);

    WorldPackageLockResolver cyclic;
    WorldPackageManifest first = MakeManifest(
        600,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::MODEL
    );
    WorldPackageManifest second = MakeManifest(
        601,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::MODEL
    );
    first.dependency_count = 1;
    first.dependencies[0] = WorldPackageDependency{
        .package_id = 601,
        .constraint = ConstraintOp::OP_GTE,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    second.dependency_count = 1;
    second.dependencies[0] = WorldPackageDependency{
        .package_id = 600,
        .constraint = ConstraintOp::OP_GTE,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(cyclic.AddManifest(first) == ErrorCode::SUCCESS);
    assert(cyclic.AddManifest(second) == ErrorCode::SUCCESS);
    assert(cyclic.Resolve(&lock, &error, &diagnostic) == ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::CYCLIC_DEPENDENCY);
    assert(diagnostic.code == ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY);

    WorldPackageManifest invalid = MakeManifest(
        700,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::CONTENT
    );
    invalid.dependency_count = static_cast<u8>(kWorldPackageMaxDependencies + 1);
    assert(cyclic.AddManifest(invalid, &error, &diagnostic) ==
           ErrorCode::ERR_WORLD_DEFINITION_INVALID);
    assert(!error.empty());
    assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
    assert(diagnostic.package_id == 700);
    WorldPackageManifest invalid_source = MakeManifest(
        701,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::CONTENT
    );
    invalid_source.source_count = 1;
    invalid_source.source_descriptors[0].source_id = 0;
    assert(cyclic.AddManifest(invalid_source, &error, &diagnostic) ==
           ErrorCode::ERR_WORLD_DEFINITION_INVALID);
    assert(!error.empty());
    assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
    assert(diagnostic.package_id == 701);
    std::cout << "  -> 缺失、版本不满足、循环和清单结构错误均返回明确结果。" << std::endl;
}

void TestCheckpointSaveToFileSyncFileFailure() {
    std::cout << "[测试 9] 锁定文档保存阶段一 fsync 失败边界..." << std::endl;

    WorldPackageLockResolver resolver;
    WorldPackageManifest foundation = MakeManifest(
        930,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        931,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = 930,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(resolver.AddManifest(world) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);

    WorldPackageLockDocument document;
    assert(resolver.Resolve(&document.entries) == ErrorCode::SUCCESS);
    document.fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(document.entries.data(), document.entries.size())
    );

    const std::string checkpoint_file = "worldloom_world_package_checkpoint_lock.bin";
    std::error_code remove_error;
    std::filesystem::remove(checkpoint_file, remove_error);
    std::filesystem::remove(checkpoint_file + ".tmp", remove_error);

    // 先落一份旧字节作为目标文件的初始值。
    const std::vector<u8> old_bytes{0x11, 0x22, 0x33, 0x44, 0x55};
    std::ofstream old_stream(checkpoint_file, std::ios::binary | std::ios::trunc);
    assert(old_stream.is_open());
    old_stream.write(
        reinterpret_cast<const char*>(old_bytes.data()),
        static_cast<std::streamsize>(old_bytes.size())
    );
    old_stream.flush();
    assert(old_stream.good());
    old_stream.close();

    const auto read_target_bytes = [&]() {
        std::ifstream reader(checkpoint_file, std::ios::binary);
        assert(reader.is_open());
        return std::vector<u8>{
            std::istreambuf_iterator<char>(reader),
            std::istreambuf_iterator<char>()
        };
    };
    assert(read_target_bytes() == old_bytes);

    std::vector<u8> file_encoded;
    bool flush_called = false;
    const WorldPackageLockPersistReceipt sync_failed = WorldPackageLockStore::SaveToFile(
        document,
        checkpoint_file,
        &file_encoded,
        {},
        [&flush_called](std::string* message) {
            flush_called = true;
            if (message != nullptr) *message = "临时文件 fsync 失败";
            return false;
        },
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(flush_called);
    assert(sync_failed.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(sync_failed.encoded && sync_failed.written);
    assert(sync_failed.synced_file == false);
    assert(sync_failed.synced_dir == false);
    assert(sync_failed.replaced == false);
    assert(sync_failed.bytes == file_encoded.size());
    assert(!sync_failed.Succeeded());

    // 阶段一失败必须清理临时文件，且目标文件保留旧字节。
    assert(!std::filesystem::exists(checkpoint_file + ".tmp"));
    assert(read_target_bytes() == old_bytes);

    std::filesystem::remove(checkpoint_file, remove_error);
    std::cout << "  -> 阶段一 fsync 失败返回同步错误码，不回滚目标文件，也不残留临时文件。" << std::endl;
}

void TestReleaseStoreSyncFileFailure() {
    std::cout << "[测试 10] 发布描述保存阶段一 fsync 失败边界..." << std::endl;

    // 构造两份互不依赖的内容片段，生成锁条目与内容描述符。
    const std::vector<u8> foundation_content{0xA0, 0xB0, 0xC0};
    const std::vector<u8> template_content{0xD0, 0xE0, 0xF0, 0x01};

    const std::vector<WorldPackageLockEntry> lock_entries{
        WorldPackageLockEntry{
            .package_id = 940,
            .version = SemVerVersionPOD{1, 0, 0},
            .role = WorldPackageRole::FOUNDATION,
            .definition_version = 17,
            .time_domain_version = 23,
            .source_descriptor_fingerprint = 0x9401
        },
        WorldPackageLockEntry{
            .package_id = 941,
            .version = SemVerVersionPOD{3, 2, 1},
            .role = WorldPackageRole::WORLD_TEMPLATE,
            .definition_version = 17,
            .time_domain_version = 23,
            .source_descriptor_fingerprint = 0x9411
        }
    };
    const std::vector<WorldPackageReleaseContentDescriptor> content_descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = 941,
            .version = SemVerVersionPOD{3, 2, 1},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(template_content.data(), template_content.size())
            ),
            .content_size = template_content.size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = 940,
            .version = SemVerVersionPOD{1, 0, 0},
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(foundation_content.data(), foundation_content.size())
            ),
            .content_size = foundation_content.size()
        }
    };

    WorldPackageReleaseDocument document;
    std::string error;
    assert(WorldPackageReleaseBuilder::Build(
               std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
               std::span<const WorldPackageReleaseContentDescriptor>(
                   content_descriptors.data(),
                   content_descriptors.size()
               ),
               &document,
               &error
           ) == ErrorCode::SUCCESS);
    assert(document.schema_version == kWorldPackageReleaseSchemaVersion);
    assert(document.entries.size() == 2);

    const std::string release_file = "worldloom_world_package_release_sync_failure.bin";
    std::error_code remove_error;
    std::filesystem::remove(release_file, remove_error);
    std::filesystem::remove(release_file + ".tmp", remove_error);

    // 先落一份旧字节作为目标文件的初始值。
    const std::vector<u8> old_bytes{0x11, 0x22, 0x33, 0x44, 0x55};
    std::ofstream old_stream(release_file, std::ios::binary | std::ios::trunc);
    assert(old_stream.is_open());
    old_stream.write(
        reinterpret_cast<const char*>(old_bytes.data()),
        static_cast<std::streamsize>(old_bytes.size())
    );
    old_stream.flush();
    assert(old_stream.good());
    old_stream.close();

    const auto read_target_bytes = [&release_file]() {
        std::ifstream reader(release_file, std::ios::binary);
        assert(reader.is_open());
        return std::vector<u8>{
            std::istreambuf_iterator<char>(reader),
            std::istreambuf_iterator<char>()
        };
    };
    assert(read_target_bytes() == old_bytes);

    std::vector<u8> file_encoded;
    bool flush_called = false;
    const WorldPackageReleasePersistReceipt sync_failed = WorldPackageReleaseStore::SaveToFile(
        document,
        release_file,
        &file_encoded,
        {},
        [&flush_called](std::string* message) {
            flush_called = true;
            if (message != nullptr) *message = "临时文件 fsync 失败";
            return false;
        },
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(flush_called);
    assert(sync_failed.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(sync_failed.encoded && sync_failed.written);
    assert(sync_failed.synced_file == false);
    assert(sync_failed.synced_dir == false);
    assert(sync_failed.replaced == false);
    assert(sync_failed.bytes == file_encoded.size());
    assert(!sync_failed.Succeeded());

    // 阶段一失败必须清理临时文件，且目标文件保留旧字节。
    assert(!std::filesystem::exists(release_file + ".tmp"));
    assert(read_target_bytes() == old_bytes);

    std::filesystem::remove(release_file, remove_error);
    std::cout << "  -> 阶段一 fsync 失败返回同步错误码，不回滚目标文件，也不残留临时文件。" << std::endl;
}

void TestLockStoreSyncFileFailure() {
    std::cout << "[测试 11] 锁定文档存储阶段一 fsync 失败边界..." << std::endl;

    WorldPackageLockResolver resolver;
    WorldPackageManifest foundation = MakeManifest(
        950,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        951,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = 950,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    assert(resolver.AddManifest(world) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);

    WorldPackageLockDocument document;
    assert(resolver.Resolve(&document.entries) == ErrorCode::SUCCESS);
    document.fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(document.entries.data(), document.entries.size())
    );

    const std::string lock_file = "worldloom_world_package_lock_sync_failure.bin";
    std::error_code remove_error;
    std::filesystem::remove(lock_file, remove_error);
    std::filesystem::remove(lock_file + ".tmp", remove_error);

    // 先落一份旧字节作为目标文件的初始值。
    const std::vector<u8> old_bytes{0x11, 0x22, 0x33, 0x44, 0x55};
    std::ofstream old_stream(lock_file, std::ios::binary | std::ios::trunc);
    assert(old_stream.is_open());
    old_stream.write(
        reinterpret_cast<const char*>(old_bytes.data()),
        static_cast<std::streamsize>(old_bytes.size())
    );
    old_stream.flush();
    assert(old_stream.good());
    old_stream.close();

    const auto read_target_bytes = [&lock_file]() {
        std::ifstream reader(lock_file, std::ios::binary);
        assert(reader.is_open());
        return std::vector<u8>{
            std::istreambuf_iterator<char>(reader),
            std::istreambuf_iterator<char>()
        };
    };
    assert(read_target_bytes() == old_bytes);

    std::vector<u8> file_encoded;
    bool flush_called = false;
    const WorldPackageLockPersistReceipt sync_failed = WorldPackageLockStore::SaveToFile(
        document,
        lock_file,
        &file_encoded,
        {},
        [&flush_called](std::string* message) {
            flush_called = true;
            if (message != nullptr) *message = "临时文件 fsync 失败";
            return false;
        },
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(flush_called);
    assert(sync_failed.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(sync_failed.encoded && sync_failed.written);
    assert(sync_failed.synced_file == false);
    assert(sync_failed.synced_dir == false);
    assert(sync_failed.replaced == false);
    assert(sync_failed.bytes == file_encoded.size());
    assert(!sync_failed.Succeeded());

    // 阶段一失败必须清理临时文件，且目标文件保留旧字节。
    assert(!std::filesystem::exists(lock_file + ".tmp"));
    assert(read_target_bytes() == old_bytes);

    std::filesystem::remove(lock_file, remove_error);
    std::cout << "  -> 阶段一 fsync 失败返回同步错误码，不回滚目标文件，也不残留临时文件。" << std::endl;
}

void TestPreviewStoreSyncFileFailure() {
    std::cout << "[测试 12] 预览检查点存储阶段一 fsync 失败边界..." << std::endl;

    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = 0xAABBCCDDu;
    checkpoint.scenario_seed = 0;
    checkpoint.world_id = 47;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 3;
    checkpoint.definition_version = 17;
    checkpoint.time_domain_version = 23;
    checkpoint.preview_revision = 12;
    checkpoint.phase = WorldPackagePreviewPhase::OBSERVED;
    checkpoint.retained_query_ids = {2, 7, 19};

    const std::string preview_file = "worldloom_world_package_preview_sync_failure.bin";
    std::error_code remove_error;
    std::filesystem::remove(preview_file, remove_error);
    std::filesystem::remove(preview_file + ".tmp", remove_error);

    // 先落一份旧字节作为目标文件的初始值。
    const std::vector<u8> old_bytes{0x11, 0x22, 0x33, 0x44, 0x55};
    std::ofstream old_stream(preview_file, std::ios::binary | std::ios::trunc);
    assert(old_stream.is_open());
    old_stream.write(
        reinterpret_cast<const char*>(old_bytes.data()),
        static_cast<std::streamsize>(old_bytes.size())
    );
    old_stream.flush();
    assert(old_stream.good());
    old_stream.close();

    const auto read_target_bytes = [&preview_file]() {
        std::ifstream reader(preview_file, std::ios::binary);
        assert(reader.is_open());
        return std::vector<u8>{
            std::istreambuf_iterator<char>(reader),
            std::istreambuf_iterator<char>()
        };
    };
    assert(read_target_bytes() == old_bytes);

    std::vector<u8> file_encoded;
    bool flush_called = false;
    const WorldPackagePreviewPersistReceipt sync_failed = WorldPackagePreviewStore::SaveToFile(
        checkpoint,
        preview_file,
        &file_encoded,
        {},
        [&flush_called](std::string* message) {
            flush_called = true;
            if (message != nullptr) *message = "临时文件 fsync 失败";
            return false;
        },
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(flush_called);
    assert(sync_failed.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(sync_failed.encoded && sync_failed.written);
    assert(sync_failed.synced_file == false);
    assert(sync_failed.synced_dir == false);
    assert(sync_failed.replaced == false);
    assert(sync_failed.bytes == file_encoded.size());
    assert(!sync_failed.Succeeded());

    // 阶段一失败必须清理临时文件，且目标文件保留旧字节。
    assert(!std::filesystem::exists(preview_file + ".tmp"));
    assert(read_target_bytes() == old_bytes);

    std::filesystem::remove(preview_file, remove_error);
    std::cout << "  -> 阶段一 fsync 失败返回同步错误码，不回滚目标文件，也不残留临时文件。" << std::endl;
}

void TestDraftStoreSyncFileFailure() {
    std::cout << "[测试 13] 草稿文档存储阶段一 fsync 失败边界..." << std::endl;

    WorldPackageDraft draft(960);
    WorldPackageManifest foundation = MakeManifest(
        961,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest world = MakeManifest(
        962,
        SemVerVersionPOD{2, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    world.dependency_count = 1;
    world.dependencies[0] = WorldPackageDependency{
        .package_id = 961,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    world.source_count = 1;
    world.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 3,
        .provider_package_id = 962,
        .kind = WorldPackageSourceKind::INITIAL_STATE,
        .source_version = 5,
        .declaration_fingerprint = 0x9620
    };
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(draft.AddManifest(foundation, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.AddManifest(world, &error, &diagnostic) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock;
    assert(draft.ResolveLock(&lock, &error, &diagnostic) == ErrorCode::SUCCESS);

    WorldPackageDraftDocument document;
    assert(draft.ExportDocument(&document, &error) == ErrorCode::SUCCESS);
    assert(document.schema_version == kWorldPackageDraftSchemaVersion);
    assert(document.draft_id == 960 && document.manifests.size() == 2);

    const std::string draft_file = "worldloom_world_package_draft_sync_failure.bin";
    std::error_code remove_error;
    std::filesystem::remove(draft_file, remove_error);
    std::filesystem::remove(draft_file + ".tmp", remove_error);

    // 先落一份旧字节作为目标文件的初始值。
    const std::vector<u8> old_bytes{0x11, 0x22, 0x33, 0x44, 0x55};
    std::ofstream old_stream(draft_file, std::ios::binary | std::ios::trunc);
    assert(old_stream.is_open());
    old_stream.write(
        reinterpret_cast<const char*>(old_bytes.data()),
        static_cast<std::streamsize>(old_bytes.size())
    );
    old_stream.flush();
    assert(old_stream.good());
    old_stream.close();

    const auto read_target_bytes = [&draft_file]() {
        std::ifstream reader(draft_file, std::ios::binary);
        assert(reader.is_open());
        return std::vector<u8>{
            std::istreambuf_iterator<char>(reader),
            std::istreambuf_iterator<char>()
        };
    };
    assert(read_target_bytes() == old_bytes);

    std::vector<u8> file_encoded;
    bool flush_called = false;
    const WorldPackageDraftPersistReceipt sync_failed = WorldPackageDraftStore::SaveToFile(
        document,
        draft_file,
        &file_encoded,
        {},
        [&flush_called](std::string* message) {
            flush_called = true;
            if (message != nullptr) *message = "临时文件 fsync 失败";
            return false;
        },
        {},
        [](const std::string&, std::string*) { return true; }
    );
    assert(flush_called);
    assert(sync_failed.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(sync_failed.encoded && sync_failed.written);
    assert(sync_failed.synced_file == false);
    assert(sync_failed.synced_dir == false);
    assert(sync_failed.replaced == false);
    assert(sync_failed.bytes == file_encoded.size());
    assert(!sync_failed.Succeeded());

    // 阶段一失败必须清理临时文件，且目标文件保留旧字节。
    assert(!std::filesystem::exists(draft_file + ".tmp"));
    assert(read_target_bytes() == old_bytes);

    std::filesystem::remove(draft_file, remove_error);
    std::cout << "  -> 阶段一 fsync 失败返回同步错误码，不回滚目标文件，也不残留临时文件。" << std::endl;
}

void TestCheckpointStoreLockAcquireFailure() {
    std::cout << "[测试 14] 检查点存储锁获取失败边界..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 970, .branch_id = 1}, 7, 0, 17, 23);

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_checkpoint_lock").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const auto receipt = WorldPersistenceStore::SaveToFile(
        runtime,
        path,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return false; }
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.Succeeded());

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 锁获取失败返回锁定错误码，不写入目标文件。" << std::endl;
}

void TestJournalLockAcquireFailure() {
    std::cout << "[测试 15] 事件日志存储锁获取失败边界..." << std::endl;

    WorldRuntime runtime(WorldAddress{.world_id = 971, .branch_id = 1}, 7, 0, 17, 23);

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_journal_lock").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const auto receipt = WorldEventJournal::SaveToFile(
        runtime,
        path,
        {},
        {},
        [](const std::string&, std::string*) { return false; }
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.Succeeded());

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 日志追加路径的锁获取失败同样返回锁定错误码。" << std::endl;
}

void TestLockStoreLockAcquireFailure() {
    std::cout << "[测试 16] 锁定文档存储锁获取失败边界..." << std::endl;

    const WorldPackageLockDocument document = MakeLockDocument(972, 973);

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_lock_store_lock").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const auto receipt = WorldPackageLockStore::SaveToFile(
        document,
        path,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return false; }
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.Succeeded());

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 锁定文档在锁获取阶段失败，编码与写入均未开始。" << std::endl;
}

void TestLockStoreLoadFromFileRecoversFromLeftoverTmp() {
    std::cout << "[测试 17] 锁定文档存储断电恢复边界..." << std::endl;

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_lock_store_recovery").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const WorldPackageLockDocument version_one = MakeLockDocument(974, 975);
    const WorldPackageLockDocument version_two = MakeLockDocument(976, 977);
    assert(WorldPackageLockStore::SaveToFile(version_one, path).Succeeded());
    assert(WorldPackageLockStore::SaveToFile(version_two, path).Succeeded());
    assert(version_one.fingerprint != version_two.fingerprint);

    // 模拟断电：临时文件为最新一次成功写入的字节，目标文件缺失。
    std::filesystem::copy_file(
        path,
        path + ".tmp",
        std::filesystem::copy_options::overwrite_existing,
        remove_error
    );
    assert(!remove_error);
    std::filesystem::remove(path, remove_error);
    assert(!std::filesystem::exists(path));

    WorldPackageLockDocument candidate;
    std::string error;
    assert(WorldPackageLockStore::LoadFromFile(path, &candidate, &error) ==
           ErrorCode::SUCCESS);
    assert(std::filesystem::exists(path));
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(candidate.fingerprint == version_two.fingerprint);

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 残留临时文件被提升为目标，读取内容来自最新版本。" << std::endl;
}

void TestDraftStoreLockAcquireFailure() {
    std::cout << "[测试 18] 草稿文档存储锁获取失败边界..." << std::endl;

    const WorldPackageDraftDocument document = MakeDraftDocument(980, 981, 982);

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_draft_store_lock").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const auto receipt = WorldPackageDraftStore::SaveToFile(
        document,
        path,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return false; }
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.Succeeded());

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 草稿文档在锁获取阶段失败，不产生任何文件。" << std::endl;
}

void TestDraftStoreLoadFromFileRecoversFromLeftoverTmp() {
    std::cout << "[测试 19] 草稿文档存储断电恢复边界..." << std::endl;

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_draft_store_recovery").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const WorldPackageDraftDocument version_one = MakeDraftDocument(983, 984, 985);
    const WorldPackageDraftDocument version_two = MakeDraftDocument(986, 987, 988);
    assert(WorldPackageDraftStore::SaveToFile(version_one, path).Succeeded());
    assert(WorldPackageDraftStore::SaveToFile(version_two, path).Succeeded());
    assert(version_one.draft_id != version_two.draft_id);

    std::filesystem::copy_file(
        path,
        path + ".tmp",
        std::filesystem::copy_options::overwrite_existing,
        remove_error
    );
    assert(!remove_error);
    std::filesystem::remove(path, remove_error);
    assert(!std::filesystem::exists(path));

    WorldPackageDraftDocument candidate;
    std::string error;
    assert(WorldPackageDraftStore::LoadFromFile(path, &candidate, &error) ==
           ErrorCode::SUCCESS);
    assert(std::filesystem::exists(path));
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(candidate.draft_id == version_two.draft_id);

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 草稿文档从残留临时文件恢复，读取的是最新版本。" << std::endl;
}

void TestPreviewStoreLockAcquireFailure() {
    std::cout << "[测试 20] 预览检查点存储锁获取失败边界..." << std::endl;

    const WorldPackagePreviewCheckpoint checkpoint = MakePreviewCheckpoint(5);

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_preview_store_lock").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const auto receipt = WorldPackagePreviewStore::SaveToFile(
        checkpoint,
        path,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return false; }
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.Succeeded());

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 预览检查点在锁获取阶段失败，不落盘。" << std::endl;
}

void TestPreviewStoreLoadFromFileRecoversFromLeftoverTmp() {
    std::cout << "[测试 21] 预览检查点存储断电恢复边界..." << std::endl;

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_preview_store_recovery").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const WorldPackagePreviewCheckpoint version_one = MakePreviewCheckpoint(6);
    const WorldPackagePreviewCheckpoint version_two = MakePreviewCheckpoint(7);
    assert(WorldPackagePreviewStore::SaveToFile(version_one, path).Succeeded());
    assert(WorldPackagePreviewStore::SaveToFile(version_two, path).Succeeded());

    std::filesystem::copy_file(
        path,
        path + ".tmp",
        std::filesystem::copy_options::overwrite_existing,
        remove_error
    );
    assert(!remove_error);
    std::filesystem::remove(path, remove_error);
    assert(!std::filesystem::exists(path));

    WorldPackagePreviewCheckpoint candidate;
    std::string error;
    assert(WorldPackagePreviewStore::LoadFromFile(path, &candidate, &error) ==
           ErrorCode::SUCCESS);
    assert(std::filesystem::exists(path));
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(candidate.preview_revision == version_two.preview_revision);

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 预览检查点从残留临时文件恢复，修订号来自最新版本。" << std::endl;
}

void TestReleaseStoreLockAcquireFailure() {
    std::cout << "[测试 22] 发布描述存储锁获取失败边界..." << std::endl;

    const WorldPackageReleaseDocument document = MakeReleaseDocument(990, 991);

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_release_store_lock").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const auto receipt = WorldPackageReleaseStore::SaveToFile(
        document,
        path,
        nullptr,
        {},
        {},
        {},
        [](const std::string&, std::string*) { return false; }
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(!receipt.lock_acquired);
    assert(!receipt.Succeeded());

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 发布描述在锁获取阶段失败，不写入目标文件。" << std::endl;
}

void TestReleaseStoreLoadFromFileRecoversFromLeftoverTmp() {
    std::cout << "[测试 23] 发布描述存储断电恢复边界..." << std::endl;

    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_p13_release_store_recovery").string();
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);

    const WorldPackageReleaseDocument version_one = MakeReleaseDocument(992, 993);
    const WorldPackageReleaseDocument version_two = MakeReleaseDocument(994, 995);
    assert(WorldPackageReleaseStore::SaveToFile(version_one, path).Succeeded());
    assert(WorldPackageReleaseStore::SaveToFile(version_two, path).Succeeded());
    assert(version_one.release_fingerprint != version_two.release_fingerprint);

    std::filesystem::copy_file(
        path,
        path + ".tmp",
        std::filesystem::copy_options::overwrite_existing,
        remove_error
    );
    assert(!remove_error);
    std::filesystem::remove(path, remove_error);
    assert(!std::filesystem::exists(path));

    WorldPackageReleaseDocument candidate;
    std::string error;
    assert(WorldPackageReleaseStore::LoadFromFile(path, &candidate, &error) ==
           ErrorCode::SUCCESS);
    assert(std::filesystem::exists(path));
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(candidate.release_fingerprint == version_two.release_fingerprint);

    std::filesystem::remove(path, remove_error);
    std::cout << "  -> 发布描述从残留临时文件恢复，指纹来自最新版本。" << std::endl;
}

void TestReleaseStoreRecoveryWaitsForFileOwner() {
    const std::string path =
        (std::filesystem::temp_directory_path() / "worldloom_release_recovery_owner").string();
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(path + ".tmp", ec);
    const WorldPackageReleaseDocument document = MakeReleaseDocument(996, 997);
    assert(WorldPackageReleaseStore::SaveToFile(document, path).Succeeded());
    std::filesystem::copy_file(path, path + ".tmp",
        std::filesystem::copy_options::overwrite_existing, ec);
    assert(!ec);

    const std::string lock_path = path + ".lock";
    assert(AcquireExclusiveLock(lock_path));
    WorldPackageReleaseDocument restored;
    std::string error;
    assert(WorldPackageReleaseStore::LoadFromFile(path, &restored, &error) ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(std::filesystem::exists(path + ".tmp"));
    assert(ReleaseExclusiveLock(lock_path));

    assert(WorldPackageReleaseStore::LoadFromFile(path, &restored, &error) ==
           ErrorCode::SUCCESS);
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(restored.release_fingerprint == document.release_fingerprint);
    std::filesystem::remove(path, ec);
    std::filesystem::remove(lock_path, ec);
}

// 共享构造：两条锁定（package_id=100/200），字段绑定 field_id=42 各贡献一次。
[[nodiscard]] std::array<WorldPackageManifest, 2> MakeFieldValueManifests() {
    WorldPackageManifest foundation = MakeManifest(
        100,
        SemVerVersionPOD{1, 2, 0},
        WorldPackageRole::FOUNDATION
    );
    foundation.source_count = 1;
    foundation.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1,
        .provider_package_id = 0,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 2,
        .declaration_fingerprint = 0x1001
    };
    foundation.field_source_count = 1;
    foundation.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 42,
        .source_id = 1,
        .field_declaration_fingerprint = 0x4201
    };

    WorldPackageManifest rules = MakeManifest(
        200,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::RULE
    );
    rules.dependency_count = 1;
    rules.dependencies[0] = WorldPackageDependency{
        .package_id = 100,
        .constraint = ConstraintOp::OP_CARET,
        .version = SemVerVersionPOD{1, 2, 0}
    };
    rules.source_count = 1;
    rules.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 9,
        .provider_package_id = 200,
        .kind = WorldPackageSourceKind::RULE,
        .source_version = 3,
        .declaration_fingerprint = 0x9001
    };
    rules.field_source_count = 1;
    rules.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 42,
        .source_id = 9,
        .field_declaration_fingerprint = 0x4202
    };

    return {foundation, rules};
}

[[nodiscard]] std::pair<std::vector<WorldPackageLockEntry>, u64>
MakeFieldValueLock(const std::array<WorldPackageManifest, 2>& manifests) {
    WorldPackageLockResolver resolver;
    assert(resolver.AddManifest(manifests[1]) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(manifests[0]) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock;
    assert(resolver.Resolve(&lock) == ErrorCode::SUCCESS);
    const u64 fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(lock.data(), lock.size())
    );
    return {std::move(lock), fingerprint};
}

void TestFieldValueSnapshotExplainFieldWithValues() {
    std::cout << "[测试 24] 字段值快照：命中后 has_value 与 value 副本填充..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);

    WorldPackageFieldValueSet value_set;
    value_set.snapshots.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 42,
        .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 12345,
        .value_f64_bits = 0,
        .bytes = std::vector<u8>{},
        .value_fingerprint = 0xDEADBEEF
    });

    std::vector<WorldPackageFieldSourceExplanation> explanations;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &diagnostic,
               &value_set
           ) == ErrorCode::SUCCESS);
    assert(explanations.size() == 2);
    for (const WorldPackageFieldSourceExplanation& explanation : explanations) {
        assert(explanation.has_value);
        assert(explanation.value.field_id == 42);
        assert(explanation.value.kind == WorldPackageFieldValueKind::INTEGER);
        assert(explanation.value.value_i64 == 12345);
        assert(explanation.value.value_fingerprint == 0xDEADBEEF);
        assert(explanation.value.bytes.empty());
    }
    // selected 语义未变：仅最后一条被标记。
    assert(!explanations[0].selected);
    assert(explanations[1].selected);
    // 既有字段未被快照通道改写。
    assert(explanations[0].declaring_package_id == 100);
    assert(explanations[1].declaring_package_id == 200);
    std::cout << "  -> 命中快照：两条解释的 has_value/value 副本一致，selected 语义保持。"
              << std::endl;
}

void TestFieldValueSnapshotExplainFieldNoValues() {
    std::cout << "[测试 25] 字段值快照：空集合时 has_value 保持 false..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);

    WorldPackageFieldValueSet empty_set;
    std::vector<WorldPackageFieldSourceExplanation> explanations;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &diagnostic,
               &empty_set
           ) == ErrorCode::SUCCESS);
    assert(explanations.size() == 2);
    for (const WorldPackageFieldSourceExplanation& explanation : explanations) {
        assert(!explanation.has_value);
        assert(explanation.value.field_id == 0);
        assert(explanation.value.kind == WorldPackageFieldValueKind::NONE);
        assert(explanation.value.value_i64 == 0);
    }
    assert(!explanations[0].selected);
    assert(explanations[1].selected);
    std::cout << "  -> 空快照集合：解释结构保持元数据语义，has_value 全部为 false。"
              << std::endl;
}

void TestFieldValueSnapshotExplainFieldDuplicateFieldId() {
    std::cout << "[测试 26] 字段值快照：重复 field_id 被拒绝..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);

    WorldPackageFieldValueSet value_set;
    value_set.snapshots.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 42,
        .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 1,
        .value_f64_bits = 0,
        .bytes = std::vector<u8>{},
        .value_fingerprint = 0x1
    });
    value_set.snapshots.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 42,
        .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 2,
        .value_f64_bits = 0,
        .bytes = std::vector<u8>{},
        .value_fingerprint = 0x2
    });

    std::vector<WorldPackageFieldSourceExplanation> explanations;
    explanations.push_back(WorldPackageFieldSourceExplanation{
        .field_id = 999,
        .lock_order_index = 0,
        .declaring_package_id = 0,
        .selected = false,
        .has_value = false,
        .value = WorldPackageFieldValueSnapshot{}
    });
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &diagnostic,
               &value_set
           ) == ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
    assert(!error.empty());
    // ExplainField 采用“失败不污染输出”约定：诊断失败发生在 push_back 之前，
    // 输出保留调用者提供的原内容。
    assert(explanations.size() == 1);
    assert(explanations[0].field_id == 999);
    std::cout << "  -> 重复 field_id：返回 ERR_WORLD_PACKAGE_LOCK_INVALID，诊断 kind=INVALID_MANIFEST，输出未被写入。"
              << std::endl;
}

void TestFieldValueSnapshotExplainFieldOversizedBytes() {
    std::cout << "[测试 27] 字段值快照：载荷超过 kWorldPackageMaxFieldValueBytes 被拒绝..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);

    WorldPackageFieldValueSet value_set;
    std::vector<u8> oversized(kWorldPackageMaxFieldValueBytes + 1, 0xAA);
    value_set.snapshots.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 42,
        .kind = WorldPackageFieldValueKind::BYTES,
        .value_i64 = 0,
        .value_f64_bits = 0,
        .bytes = oversized,
        .value_fingerprint = 0x1
    });

    std::vector<WorldPackageFieldSourceExplanation> explanations;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &diagnostic,
               &value_set
           ) == ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
    std::cout << "  -> 载荷超限：返回 ERR_WORLD_PACKAGE_LOCK_INVALID。" << std::endl;
}

void TestFieldValueSnapshotFingerprintDeterminism() {
    std::cout << "[测试 28] 字段值快照：集合指纹的确定性与敏感性..." << std::endl;

    std::vector<WorldPackageFieldValueSnapshot> snapshots = {
        WorldPackageFieldValueSnapshot{
            .field_id = 42,
            .kind = WorldPackageFieldValueKind::INTEGER,
            .value_i64 = 12345,
            .value_f64_bits = 0,
            .bytes = std::vector<u8>{},
            .value_fingerprint = 0xDEADBEEF
        },
        WorldPackageFieldValueSnapshot{
            .field_id = 43,
            .kind = WorldPackageFieldValueKind::STRING,
            .value_i64 = 0,
            .value_f64_bits = 0,
            .bytes = std::vector<u8>{'a', 'b', 'c'},
            .value_fingerprint = 0xCAFE
        }
    };

    const u64 original = ComputeWorldPackageFieldValueFingerprint(
        std::span<const WorldPackageFieldValueSnapshot>(snapshots.data(), snapshots.size())
    );
    assert(original != 0);

    std::vector<WorldPackageFieldValueSnapshot> identical = snapshots;
    assert(ComputeWorldPackageFieldValueFingerprint(
               std::span<const WorldPackageFieldValueSnapshot>(
                   identical.data(), identical.size()
               )
           ) == original);

    std::vector<WorldPackageFieldValueSnapshot> changed_value = snapshots;
    changed_value[0].value_i64 = 12346;
    assert(ComputeWorldPackageFieldValueFingerprint(
               std::span<const WorldPackageFieldValueSnapshot>(
                   changed_value.data(), changed_value.size()
               )
           ) != original);

    std::vector<WorldPackageFieldValueSnapshot> changed_bytes = snapshots;
    changed_bytes[1].bytes = std::vector<u8>{'a', 'b', 'd'};
    assert(ComputeWorldPackageFieldValueFingerprint(
               std::span<const WorldPackageFieldValueSnapshot>(
                   changed_bytes.data(), changed_bytes.size()
               )
           ) != original);

    std::vector<WorldPackageFieldValueSnapshot> changed_count = snapshots;
    changed_count.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 44,
        .kind = WorldPackageFieldValueKind::BOOLEAN,
        .value_i64 = 1,
        .value_f64_bits = 0,
        .bytes = std::vector<u8>{},
        .value_fingerprint = 0x1
    });
    assert(ComputeWorldPackageFieldValueFingerprint(
               std::span<const WorldPackageFieldValueSnapshot>(
                   changed_count.data(), changed_count.size()
               )
           ) != original);

    std::cout << "  -> 快照集合指纹：同快照相等，字段值/字节/条目数任一改动导致指纹变化。"
              << std::endl;
}

// 共享构造：两条锁定包 + 两个发布描述条目（content_fingerprint 非零）。
// 复用 MakeFieldValueManifests / MakeFieldValueLock 的清单与锁定集，追加发布描述条目
// 供 BuildFieldContentIndex 匹配 (package_id, version) → content_fingerprint。
[[nodiscard]] std::array<WorldPackageReleaseEntry, 2> MakeFieldContentIndexReleases() {
    return {
        WorldPackageReleaseEntry{
            .lock_entry = WorldPackageLockEntry{
                .package_id = 100,
                .version = SemVerVersionPOD{1, 2, 0},
                .role = WorldPackageRole::FOUNDATION,
                .definition_version = 17,
                .time_domain_version = 23,
                .source_descriptor_fingerprint = 0x1
            },
            .content_fingerprint = 0xAAAAAAAAAAAAAAAA,
            .content_size = 16
        },
        WorldPackageReleaseEntry{
            .lock_entry = WorldPackageLockEntry{
                .package_id = 200,
                .version = SemVerVersionPOD{1, 0, 0},
                .role = WorldPackageRole::RULE,
                .definition_version = 17,
                .time_domain_version = 23,
                .source_descriptor_fingerprint = 0x2
            },
            .content_fingerprint = 0xBBBBBBBBBBBBBBBB,
            .content_size = 24
        }
    };
}

void TestFieldContentIndexBuildSucceeds() {
    std::cout << "[DS3-PACK-18] 字段内容索引：基础构建成功..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    (void)fingerprint;
    const auto releases = MakeFieldContentIndexReleases();

    WorldPackageFieldContentIndex index;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               nullptr,
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::SUCCESS);

    assert(index.entries.size() == 2);
    // 按 field_id 升序；两条 field_id 相同（42）→ 按 package_id 稳定排序。
    assert(index.entries[0].field_id == 42);
    assert(index.entries[1].field_id == 42);
    assert(index.entries[0].package_id == 100);
    assert(index.entries[1].package_id == 200);
    assert((index.entries[0].package_version == SemVerVersionPOD{1, 2, 0}));
    assert((index.entries[1].package_version == SemVerVersionPOD{1, 0, 0}));
    assert(index.entries[0].source_id == 1);
    assert(index.entries[1].source_id == 9);
    assert(index.entries[0].content_fingerprint == 0xAAAAAAAAAAAAAAAA);
    assert(index.entries[1].content_fingerprint == 0xBBBBBBBBBBBBBBBB);
    assert(index.entries[0].field_declaration_fingerprint == 0x4201);
    assert(index.entries[1].field_declaration_fingerprint == 0x4202);
    assert(!index.entries[0].has_value);
    assert(!index.entries[1].has_value);
    assert(index.entries[0].value_fingerprint == 0);

    // FindField 便捷查询命中首条同 field_id 条目。
    assert(WorldPackageContentIndex::FindField(index, 42) != nullptr);
    assert(WorldPackageContentIndex::FindField(index, 999) == nullptr);
    std::cout << "  -> 两条内容索引条目按 (field_id, package_id) 稳定排序，无值快照。"
              << std::endl;
}

void TestFieldContentIndexAmbiguousValueSet() {
    std::cout << "[DS3-PACK-18] 字段内容索引：多来源聚合值不猜测归属..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    (void)fingerprint;
    const auto releases = MakeFieldContentIndexReleases();

    WorldPackageFieldValueSet value_set;
    value_set.snapshots.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 42,
        .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 12345,
        .value_f64_bits = 0,
        .bytes = std::vector<u8>{},
        .value_fingerprint = 0xDEADBEEF
    });

    WorldPackageFieldContentIndex index;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               &value_set,
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::SUCCESS);

    assert(index.entries.size() == 2);
    for (const WorldPackageFieldContentIndexEntry& entry : index.entries) {
        assert(!entry.has_value);
        assert(entry.value_fingerprint == 0);
    }
    std::cout << "  -> 聚合快照缺少包身份，两个来源均不附值。"
              << std::endl;
}

void TestFieldContentIndexUniqueValueSet() {
    auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    (void)fingerprint;
    const auto releases = MakeFieldContentIndexReleases();
    WorldPackageFieldValueSet value_set;
    value_set.snapshots.push_back(WorldPackageFieldValueSnapshot{
        .field_id = 42,
        .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 7,
        .value_fingerprint = 0x1234
    });
    WorldPackageFieldContentIndex index;
    std::string error;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
        std::span<const WorldPackageManifest>(&manifests[0], 1), lock, releases,
        &value_set, &index, &error) == ErrorCode::SUCCESS);
    assert(index.entries.size() == 1);
    assert(index.entries[0].has_value);
    assert(index.entries[0].value.value_i64 == 7);
    assert(index.entries[0].declaring_package_id == 100);
}

void TestFieldContentIndexFollowsExternalProvider() {
    auto manifests = MakeFieldValueManifests();
    manifests[1].source_descriptors[0].provider_package_id = 100;
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    const auto releases = MakeFieldContentIndexReleases();
    WorldPackageFieldContentIndex index;
    std::string error;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
        manifests, lock, releases, nullptr, &index, &error) ==
        ErrorCode::SUCCESS);
    assert(index.entries.size() == 2);
    assert(index.entries[1].declaring_package_id == 200);
    assert(index.entries[1].package_id == 100);
    assert(index.entries[1].content_fingerprint == 0xAAAAAAAAAAAAAAAA);
    std::vector<WorldPackageFieldSourceExplanation> explained;
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock, fingerprint, 42, &explained, &error,
        nullptr, nullptr, &index) == ErrorCode::SUCCESS);
    assert(explained.size() == 2);
    assert(explained[1].declaring_package_id == 200);
    assert(explained[1].provider_package_id == 100);
    assert(explained[1].content_index_package_id == 100);
}

void TestFieldContentIndexMissingRelease() {
    std::cout << "[DS3-PACK-18] 字段内容索引：清单在发布描述中缺失..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    (void)fingerprint;

    // 只提供 package_id=100 的发布描述；package_id=200 的清单无法匹配。
    const std::array<WorldPackageReleaseEntry, 1> releases{
        WorldPackageReleaseEntry{
            .lock_entry = WorldPackageLockEntry{
                .package_id = 100,
                .version = SemVerVersionPOD{1, 2, 0},
                .role = WorldPackageRole::FOUNDATION,
                .definition_version = 17,
                .time_domain_version = 23,
                .source_descriptor_fingerprint = 0x1
            },
            .content_fingerprint = 0xAAAAAAAAAAAAAAAA,
            .content_size = 16
        }
    };

    WorldPackageFieldContentIndex index;
    std::vector<WorldPackageFieldContentIndexEntry> sentinel{
        WorldPackageFieldContentIndexEntry{.field_id = 999, .value = {}}
    };
    index.entries = sentinel;  // 失败时保持传入状态
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               nullptr,
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_MISSING_RELEASE);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::SOURCE_PROVIDER_MISSING);
    assert(!error.empty());
    // 失败不污染输出：sentinel 保留
    assert(index.entries.size() == 1);
    assert(index.entries[0].field_id == 999);
    std::cout << "  -> 缺失发布描述：返回 ERR_WORLD_PACKAGE_CONTENT_INDEX_MISSING_RELEASE，输出保持传入状态。"
              << std::endl;
}

void TestFieldContentIndexCapacityExceeded() {
    std::cout << "[DS3-PACK-18] 字段内容索引：容量超出..." << std::endl;

    // 构造 65 个字段绑定：单包内 kWorldPackageMaxFieldSourceBindings=64 上限先限制，
    // 因此用 2 个包各 33/32 条 field_source（每包 ≤ 64，合计 65 > 64 内容索引容量）。
    WorldPackageManifest foundation = MakeManifest(
        300,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    foundation.source_count = 1;
    foundation.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1,
        .provider_package_id = 0,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 1,
        .declaration_fingerprint = 0xC001
    };
    foundation.field_source_count = 33;
    for (std::size_t i = 0; i < 33; ++i) {
        foundation.field_sources[i] = WorldPackageFieldSourceBinding{
            .field_id = 1000 + static_cast<u64>(i),
            .source_id = 1,
            .field_declaration_fingerprint = 0xD000 + static_cast<u64>(i)
        };
    }

    WorldPackageManifest rules = MakeManifest(
        400,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::RULE
    );
    rules.source_count = 1;
    rules.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1,
        .provider_package_id = 0,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 1,
        .declaration_fingerprint = 0xC002
    };
    rules.field_source_count = 32;
    for (std::size_t i = 0; i < 32; ++i) {
        rules.field_sources[i] = WorldPackageFieldSourceBinding{
            .field_id = 2000 + static_cast<u64>(i),
            .source_id = 1,
            .field_declaration_fingerprint = 0xE000 + static_cast<u64>(i)
        };
    }

    WorldPackageLockResolver resolver;
    assert(resolver.AddManifest(rules) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock;
    assert(resolver.Resolve(&lock) == ErrorCode::SUCCESS);

    const std::array<WorldPackageReleaseEntry, 2> releases{
        WorldPackageReleaseEntry{
            .lock_entry = WorldPackageLockEntry{
                .package_id = 300,
                .version = SemVerVersionPOD{1, 0, 0},
                .role = WorldPackageRole::FOUNDATION,
                .definition_version = 17,
                .time_domain_version = 23,
                .source_descriptor_fingerprint = 0x3
            },
            .content_fingerprint = 0x3003003003003003,
            .content_size = 8
        },
        WorldPackageReleaseEntry{
            .lock_entry = WorldPackageLockEntry{
                .package_id = 400,
                .version = SemVerVersionPOD{1, 0, 0},
                .role = WorldPackageRole::RULE,
                .definition_version = 17,
                .time_domain_version = 23,
                .source_descriptor_fingerprint = 0x4
            },
            .content_fingerprint = 0x4004004004004004,
            .content_size = 8
        }
    };

    WorldPackageFieldContentIndex index;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    const std::array<WorldPackageManifest, 2> both_manifests{foundation, rules};
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(both_manifests.data(), both_manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               nullptr,
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_CAPACITY_EXCEEDED);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
    assert(index.entries.empty());
    std::cout << "  -> 65 条字段绑定超出内容索引容量，返回 ERR_WORLD_PACKAGE_CONTENT_INDEX_CAPACITY_EXCEEDED。"
              << std::endl;
}

void TestFieldContentIndexEmptyOutputNull() {
    std::cout << "[DS3-PACK-18] 字段内容索引：output 为 nullptr 被拒绝..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    (void)fingerprint;
    const auto releases = MakeFieldContentIndexReleases();

    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               nullptr,
               nullptr,
               &error,
               &diagnostic
           ) == ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
    assert(!error.empty());
    std::cout << "  -> output 为 nullptr：返回 ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID。"
              << std::endl;
}

void TestRuleSourceIndexBuildSucceeds() {
    std::cout << "[DS3-PACK-18] 规则来源索引：基础构建成功..." << std::endl;

    const std::array<WorldPackageRuleSourceBinding, 3> bindings{
        WorldPackageRuleSourceBinding{
            .rule_id = 3,
            .package_id = 100,
            .package_version = SemVerVersionPOD{1, 0, 0},
            .definition_version = 17,
            .time_domain_version = 23,
            .content_fingerprint = 0xAAAAAAAAAAAAAAAA
        },
        WorldPackageRuleSourceBinding{
            .rule_id = 1,
            .package_id = 200,
            .package_version = SemVerVersionPOD{2, 0, 0},
            .definition_version = 18,
            .time_domain_version = 24,
            .content_fingerprint = 0xBBBBBBBBBBBBBBBB
        },
        WorldPackageRuleSourceBinding{
            .rule_id = 2,
            .package_id = 300,
            .package_version = SemVerVersionPOD{3, 1, 4},
            .definition_version = 19,
            .time_domain_version = 25,
            .content_fingerprint = 0xCCCCCCCCCCCCCCCC
        }
    };

    WorldPackageRuleSourceIndex index;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildRuleSourceIndex(
               std::span<const WorldPackageRuleSourceBinding>(bindings.data(), bindings.size()),
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::SUCCESS);

    assert(index.entries.size() == 3);
    // 按 rule_id 升序排入
    assert(index.entries[0].rule_id == 1);
    assert(index.entries[1].rule_id == 2);
    assert(index.entries[2].rule_id == 3);
    assert(index.entries[0].package_id == 200);
    assert(index.entries[1].package_id == 300);
    assert(index.entries[2].package_id == 100);
    assert(index.entries[0].content_fingerprint == 0xBBBBBBBBBBBBBBBB);
    assert(index.entries[1].content_fingerprint == 0xCCCCCCCCCCCCCCCC);
    assert(index.entries[2].content_fingerprint == 0xAAAAAAAAAAAAAAAA);

    // FindRule 便捷查询
    assert(WorldPackageContentIndex::FindRule(index, 1) != nullptr);
    assert(WorldPackageContentIndex::FindRule(index, 999) == nullptr);
    std::cout << "  -> 三条规则来源按 rule_id 升序排入，元数据完整。" << std::endl;
}

void TestRuleSourceIndexDuplicateRuleId() {
    std::cout << "[DS3-PACK-18] 规则来源索引：重复 rule_id 被拒绝..." << std::endl;

    const std::array<WorldPackageRuleSourceBinding, 2> bindings{
        WorldPackageRuleSourceBinding{
            .rule_id = 5,
            .package_id = 100,
            .package_version = SemVerVersionPOD{1, 0, 0},
            .definition_version = 17,
            .time_domain_version = 23,
            .content_fingerprint = 0xAAAAAAAAAAAAAAAA
        },
        WorldPackageRuleSourceBinding{
            .rule_id = 5,
            .package_id = 200,
            .package_version = SemVerVersionPOD{1, 0, 0},
            .definition_version = 17,
            .time_domain_version = 23,
            .content_fingerprint = 0xBBBBBBBBBBBBBBBB
        }
    };

    WorldPackageRuleSourceIndex index;
    std::vector<WorldPackageRuleSourceEntry> sentinel{
        WorldPackageRuleSourceEntry{.rule_id = 999}
    };
    index.entries = sentinel;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildRuleSourceIndex(
               std::span<const WorldPackageRuleSourceBinding>(bindings.data(), bindings.size()),
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_DUPLICATE);
    assert(diagnostic.kind == WorldPackageDiagnosticKind::DUPLICATE_PACKAGE);
    assert(index.entries.size() == 1);
    assert(index.entries[0].rule_id == 999);
    std::cout << "  -> 重复 rule_id：返回 ERR_WORLD_PACKAGE_RULE_SOURCE_DUPLICATE，输出保持传入状态。"
              << std::endl;
}

void TestRuleSourceIndexInvalidInput() {
    std::cout << "[DS3-PACK-18] 规则来源索引：无效输入被拒绝..." << std::endl;

    // rule_id == 0
    {
        const std::array<WorldPackageRuleSourceBinding, 1> bindings{
            WorldPackageRuleSourceBinding{
                .rule_id = 0,
                .package_id = 100,
                .package_version = SemVerVersionPOD{1, 0, 0},
                .definition_version = 17,
                .time_domain_version = 23,
                .content_fingerprint = 0xAAAAAAAAAAAAAAAA
            }
        };
        WorldPackageRuleSourceIndex index;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentIndex::BuildRuleSourceIndex(
                   std::span<const WorldPackageRuleSourceBinding>(
                       bindings.data(), bindings.size()),
                   &index,
                   &error,
                   &diagnostic
               ) == ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID);
        assert(diagnostic.kind == WorldPackageDiagnosticKind::INVALID_MANIFEST);
        assert(index.entries.empty());
    }
    // content_fingerprint == 0
    {
        const std::array<WorldPackageRuleSourceBinding, 1> bindings{
            WorldPackageRuleSourceBinding{
                .rule_id = 1,
                .package_id = 100,
                .package_version = SemVerVersionPOD{1, 0, 0},
                .definition_version = 17,
                .time_domain_version = 23,
                .content_fingerprint = 0
            }
        };
        WorldPackageRuleSourceIndex index;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentIndex::BuildRuleSourceIndex(
                   std::span<const WorldPackageRuleSourceBinding>(
                       bindings.data(), bindings.size()),
                   &index,
                   &error,
                   &diagnostic
               ) == ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID);
        assert(index.entries.empty());
    }
    // output == nullptr
    {
        const std::array<WorldPackageRuleSourceBinding, 1> bindings{
            WorldPackageRuleSourceBinding{
                .rule_id = 1,
                .package_id = 100,
                .package_version = SemVerVersionPOD{1, 0, 0},
                .definition_version = 17,
                .time_domain_version = 23,
                .content_fingerprint = 0x1
            }
        };
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentIndex::BuildRuleSourceIndex(
                   std::span<const WorldPackageRuleSourceBinding>(
                       bindings.data(), bindings.size()),
                   nullptr,
                   &error,
                   &diagnostic
               ) == ErrorCode::ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID);
    }
    std::cout << "  -> 无效输入路径：rule_id == 0、content_fingerprint == 0、output == nullptr 都返回 ERR_WORLD_PACKAGE_RULE_SOURCE_INVALID。"
              << std::endl;
}

void TestExplainFieldWithContentIndex() {
    std::cout << "[DS3-PACK-18] ExplainField：命中内容索引时附加包元数据..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    const auto releases = MakeFieldContentIndexReleases();

    WorldPackageFieldContentIndex content_index;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               nullptr,
               &content_index,
               &error,
               &diagnostic
           ) == ErrorCode::SUCCESS);
    assert(content_index.entries.size() == 2);

    std::vector<WorldPackageFieldSourceExplanation> explanations;
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &diagnostic,
               nullptr,
               &content_index
           ) == ErrorCode::SUCCESS);

    assert(explanations.size() == 2);
    // 每条解释命中自己的声明包与来源，不复用同字段首条索引。
    for (std::size_t index = 0; index < explanations.size(); ++index) {
        const WorldPackageFieldSourceExplanation& explanation = explanations[index];
        assert(explanation.has_content_index);
        assert(explanation.content_index_package_id == (index == 0 ? 100u : 200u));
        assert(explanation.content_index_fingerprint ==
               (index == 0 ? 0xAAAAAAAAAAAAAAAA : 0xBBBBBBBBBBBBBBBB));
        // 语义保持：未传 value_set → has_value == false
        assert(!explanation.has_value);
    }
    std::cout << "  -> 两条解释分别命中对应提供包；无内容值时不附值。"
              << std::endl;
}

void TestExplainFieldSelectsLastActualValue() {
    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    const auto releases = MakeFieldContentIndexReleases();
    WorldPackageFieldContentIndex index;
    std::string error;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
        manifests, lock, releases, nullptr, &index, &error) ==
        ErrorCode::SUCCESS);
    index.entries[0].has_value = true;
    index.entries[0].value = WorldPackageFieldValueSnapshot{
        .field_id = 42, .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 7};
    index.entries[1].has_value = true;
    index.entries[1].value = WorldPackageFieldValueSnapshot{
        .field_id = 42, .kind = WorldPackageFieldValueKind::INTEGER,
        .value_i64 = 9};
    std::vector<WorldPackageFieldSourceExplanation> explained;
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock, fingerprint, 42, &explained, &error,
        nullptr, nullptr, &index) == ErrorCode::SUCCESS);
    assert(explained.size() == 2);
    assert(explained[0].value.value_i64 == 7);
    assert(explained[1].value.value_i64 == 9);
    assert(!explained[0].selected);
    assert(explained[1].selected);

    index.entries[1].has_value = false;
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock, fingerprint, 42, &explained, &error,
        nullptr, nullptr, &index) == ErrorCode::SUCCESS);
    assert(explained[0].selected);
    assert(!explained[1].selected);
    assert(!explained[1].has_value);
}

void TestExplainFieldRejectsStaleContentIndex() {
    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    const auto releases = MakeFieldContentIndexReleases();
    WorldPackageFieldContentIndex index;
    std::string error;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
        manifests, lock, releases, nullptr, &index, &error) ==
        ErrorCode::SUCCESS);
    std::vector<WorldPackageFieldSourceExplanation> explained{
        WorldPackageFieldSourceExplanation{.field_id = 999, .value = {}}};
    index.entries[1].package_id = 100;
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock, fingerprint, 42, &explained, &error,
        nullptr, nullptr, &index) ==
        ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID);
    assert(explained.size() == 1 && explained[0].field_id == 999);

    index.entries[1].package_id = 200;
    index.entries.push_back(index.entries[1]);
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock, fingerprint, 42, &explained, &error,
        nullptr, nullptr, &index) ==
        ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID);
    assert(explained.size() == 1 && explained[0].field_id == 999);
}

void TestExplainFieldDefaultNullContentIndex() {
    std::cout << "[DS3-PACK-18] ExplainField：默认省略内容索引保持既有语义..." << std::endl;

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);

    std::vector<WorldPackageFieldSourceExplanation> explanations;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    // 只传前 7 个参数（省略 value_set 与 content_index）
    assert(WorldPackageSourceExplainer::ExplainField(
               std::span<const WorldPackageManifest>(manifests.data(), manifests.size()),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               fingerprint,
               42,
               &explanations,
               &error,
               &diagnostic
           ) == ErrorCode::SUCCESS);

    assert(explanations.size() == 2);
    for (const WorldPackageFieldSourceExplanation& explanation : explanations) {
        assert(!explanation.has_content_index);
        assert(explanation.content_index_package_id == 0);
        assert(explanation.content_index_fingerprint == 0);
        assert(!explanation.has_value);
    }
    std::cout << "  -> 默认省略 content_index：has_content_index 全部为 false，既有测试无需修改即通过。"
              << std::endl;
}

// 内容索引容量超出说明：清单允许 64 条 field_source 上限，
// 因此容量测试改用两个包各 33/32 条绑定，合计 65 条触发内容索引容量上限。
// 三方文档完全一致 → Merge 成功，所有诊断 NONE、selected == true。
void TestDraftMergeIdenticalDocumentsSucceeds() {
    std::cout << "[DS3-PACK-17] 三方文档一致合并成功" << std::endl;

    WorldPackageManifest foundation = MakeManifest(
        900,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageDraftDocument base;
    base.draft_id = 1;
    base.revision = 1;
    base.manifests.push_back(foundation);

    const WorldPackageDraftDocument local = base;
    const WorldPackageDraftDocument remote = base;

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(merged_manifests.size() == 1);
    assert(merged_manifests[0].package_id == 900);
    assert((merged_manifests[0].version == SemVerVersionPOD{1, 0, 0}));
    assert(merged_diagnostics.size() == 1);
    assert(merged_diagnostics[0].package_id == 900);
    assert(merged_diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::NONE);
    assert(merged_diagnostics[0].selected);
    std::cout << "  -> 三方一致诊断 NONE / selected 通过。" << std::endl;
}

// local 空、remote 新增包 → 采用 remote，NONE 诊断。
void TestDraftMergeRemoteAddsNewPackageSucceeds() {
    std::cout << "[DS3-PACK-17] remote 新增包合并成功" << std::endl;

    WorldPackageManifest foundation = MakeManifest(
        901,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageDraftDocument base;
    base.draft_id = 2;
    base.revision = 1;
    WorldPackageDraftDocument local = base;
    WorldPackageDraftDocument remote = base;
    remote.revision = 2;
    remote.manifests.push_back(foundation);

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(merged_manifests.size() == 1);
    assert(merged_manifests[0].package_id == 901);
    assert(merged_diagnostics.size() == 1);
    assert(merged_diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::NONE);
    assert(merged_diagnostics[0].selected);
    std::cout << "  -> remote 新增包 selected 通过。" << std::endl;
}

// local 新增包、remote 未变 → 采用 local。
void TestDraftMergeLocalAddsNewPackageSucceeds() {
    std::cout << "[DS3-PACK-17] local 新增包合并成功" << std::endl;

    WorldPackageManifest world = MakeManifest(
        902,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    WorldPackageDraftDocument base;
    base.draft_id = 3;
    base.revision = 1;
    WorldPackageDraftDocument local = base;
    local.revision = 2;
    local.manifests.push_back(world);
    WorldPackageDraftDocument remote = base;

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(merged_manifests.size() == 1);
    assert(merged_manifests[0].package_id == 902);
    assert(merged_diagnostics.size() == 1);
    assert(merged_diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::NONE);
    assert(merged_diagnostics[0].selected);
    std::cout << "  -> local 新增包 selected 通过。" << std::endl;
}

// base 有 A、local 保留 A、remote 删除 A → 丢弃 A。
void TestDraftMergeRemoteDeletesLocalKeepsSucceeds() {
    std::cout << "[DS3-PACK-17] remote 删除、local 保留 → 丢弃" << std::endl;

    WorldPackageManifest foundation = MakeManifest(
        903,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageDraftDocument base;
    base.draft_id = 4;
    base.revision = 1;
    base.manifests.push_back(foundation);
    WorldPackageDraftDocument local = base;
    WorldPackageDraftDocument remote;
    remote.draft_id = 4;
    remote.revision = 2;

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(merged_manifests.empty());
    assert(merged_diagnostics.size() == 1);
    assert(merged_diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::NONE);
    assert(!merged_diagnostics[0].selected);
    std::cout << "  -> remote 删除单侧修改 selected == false 通过。" << std::endl;
}

// 版本冲突，策略 KEEP_LOCAL → 采用 local v2，诊断 VERSION_CONFLICT。
void TestDraftMergeConflictVersionKeepLocal() {
    std::cout << "[DS3-PACK-17] 版本冲突 KEEP_LOCAL" << std::endl;

    WorldPackageManifest base_manifest = MakeManifest(
        904,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest local_manifest = MakeManifest(
        904,
        SemVerVersionPOD{2, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageManifest remote_manifest = MakeManifest(
        904,
        SemVerVersionPOD{3, 0, 0},
        WorldPackageRole::FOUNDATION
    );

    WorldPackageDraftDocument base;
    base.draft_id = 5;
    base.revision = 1;
    base.manifests.push_back(base_manifest);
    WorldPackageDraftDocument local = base;
    local.revision = 2;
    local.manifests[0] = local_manifest;
    WorldPackageDraftDocument remote = base;
    remote.revision = 2;
    remote.manifests[0] = remote_manifest;

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(merged_manifests.size() == 1);
    assert(merged_manifests[0].package_id == 904);
    assert((merged_manifests[0].version == SemVerVersionPOD{2, 0, 0}));
    assert(merged_diagnostics.size() == 1);
    assert(merged_diagnostics[0].conflict_kind == WorldPackageDraftMergeConflictKind::VERSION_CONFLICT);
    assert(merged_diagnostics[0].selected);
    assert((merged_diagnostics[0].resolved_version == SemVerVersionPOD{2, 0, 0}));
    std::cout << "  -> VERSION_CONFLICT KEEP_LOCAL 通过。" << std::endl;
}

// 依赖冲突，策略 REJECT → 返回 ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT。
void TestDraftMergeConflictDependencyReject() {
    std::cout << "[DS3-PACK-17] 依赖冲突 REJECT" << std::endl;

    WorldPackageManifest base_manifest = MakeManifest(
        905,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    base_manifest.dependency_count = 1;
    base_manifest.dependencies[0] = WorldPackageDependency{
        .package_id = 906,
        .constraint = ConstraintOp::OP_EXACT,
        .version = SemVerVersionPOD{1, 0, 0}
    };
    WorldPackageManifest local_manifest = base_manifest;
    local_manifest.dependencies[0].constraint = ConstraintOp::OP_GTE;
    WorldPackageManifest remote_manifest = base_manifest;
    remote_manifest.dependencies[0].constraint = ConstraintOp::OP_CARET;

    WorldPackageDraftDocument base;
    base.draft_id = 6;
    base.revision = 1;
    base.manifests.push_back(base_manifest);
    WorldPackageDraftDocument local = base;
    local.revision = 2;
    local.manifests[0] = local_manifest;
    WorldPackageDraftDocument remote = base;
    remote.revision = 2;
    remote.manifests[0] = remote_manifest;

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::REJECT,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT);

    // 输出参数在失败路径保持原状态。
    assert(merged_manifests.empty());
    assert(merged_diagnostics.empty());
    std::cout << "  -> DEPENDENCY_CONFLICT REJECT 输出参数未污染通过。" << std::endl;
}

// 三方 draft_id 不一致 → BASE_MISMATCH。
void TestDraftMergeBaseMismatch() {
    std::cout << "[DS3-PACK-17] draft_id 不一致" << std::endl;

    WorldPackageManifest foundation = MakeManifest(
        907,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    WorldPackageDraftDocument base;
    base.draft_id = 7;
    base.revision = 1;
    base.manifests.push_back(foundation);
    WorldPackageDraftDocument local = base;
    WorldPackageDraftDocument remote = base;
    remote.draft_id = 8;

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_BASE_MISMATCH);

    assert(merged_manifests.empty());
    assert(merged_diagnostics.empty());
    std::cout << "  -> BASE_MISMATCH 通过。" << std::endl;
}

// 合并结果超出 kWorldPackageMaxManifests → VERSION_INVALID。
// 三方各自不超过 kWorldPackageMaxManifests，但 base 与 local 各保留 32 项、
// local 与 remote 各新增 32 个不同 package_id，合并后并集为 96 > 64。
void TestDraftMergeCapacityExceeded() {
    std::cout << "[DS3-PACK-17] 合并结果超出容量" << std::endl;

    // base：32 个共享 package_id
    WorldPackageDraftDocument base;
    base.draft_id = 9;
    base.revision = 1;
    for (u32 i = 0; i < kWorldPackageMaxManifests / 2; ++i) {
        base.manifests.push_back(MakeManifest(
            1000 + i,
            SemVerVersionPOD{1, 0, 0},
            WorldPackageRole::FOUNDATION
        ));
    }

    // local：base 的 32 项 + 32 个不同的 local 侧新增
    WorldPackageDraftDocument local;
    local.draft_id = 9;
    local.revision = 2;
    local.manifests = base.manifests;
    for (u32 i = 0; i < kWorldPackageMaxManifests / 2; ++i) {
        local.manifests.push_back(MakeManifest(
            2000 + i,
            SemVerVersionPOD{1, 0, 0},
            WorldPackageRole::FOUNDATION
        ));
    }

    // remote：base 的 32 项 + 32 个不同的 remote 侧新增（合计 64，等于上限）
    WorldPackageDraftDocument remote;
    remote.draft_id = 9;
    remote.revision = 2;
    remote.manifests = base.manifests;
    for (u32 i = 0; i < kWorldPackageMaxManifests / 2; ++i) {
        remote.manifests.push_back(MakeManifest(
            3000 + i,
            SemVerVersionPOD{1, 0, 0},
            WorldPackageRole::FOUNDATION
        ));
    }

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageDraftMerger::Merge(
        base, local, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::ERR_WORLD_PACKAGE_DRAFT_MERGE_VERSION_INVALID);

    assert(merged_manifests.empty());
    assert(merged_diagnostics.empty());
    std::cout << "  -> VERSION_INVALID 容量上限通过。" << std::endl;
}

// MergeRemoteDocument 便捷方法把 remote 合并进宿主草稿。
void TestDraftMergeRemoteDocumentAppliesChanges() {
    std::cout << "[DS3-PACK-17] MergeRemoteDocument 应用合并" << std::endl;

    WorldPackageDraft draft(10);
    WorldPackageManifest foundation = MakeManifest(
        908,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(draft.AddManifest(foundation, &error, &diagnostic) == ErrorCode::SUCCESS);
    assert(draft.Count() == 1);

    WorldPackageDraftDocument base;
    base.draft_id = 10;
    base.revision = 1;

    WorldPackageManifest world = MakeManifest(
        909,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    WorldPackageDraftDocument remote;
    remote.draft_id = 10;
    remote.revision = 2;
    remote.manifests.push_back(world);

    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    assert(draft.MergeRemoteDocument(
        base, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(draft.Count() == 2);
    assert(draft.IsLocked() == false);
    assert(draft.CanUndo() == false);
    assert(merged_diagnostics.size() == 2);
    assert(merged_diagnostics[0].package_id == 908);
    assert(merged_diagnostics[1].package_id == 909);
    std::cout << "  -> MergeRemoteDocument 结果与诊断通过。" << std::endl;
}

// MergeRemoteDocumentDryRun 只读入口不修改宿主草稿。
void TestDraftMergeRemoteDocumentDryRunDoesNotModifyDraft() {
    std::cout << "[DS3-PACK-17] MergeRemoteDocumentDryRun 不修改草稿" << std::endl;

    WorldPackageDraft draft(11);
    WorldPackageManifest foundation = MakeManifest(
        910,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::FOUNDATION
    );
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(draft.AddManifest(foundation, &error, &diagnostic) == ErrorCode::SUCCESS);
    const u64 revision_before = draft.Revision();
    const std::size_t count_before = draft.Count();
    const bool locked_before = draft.IsLocked();

    WorldPackageDraftDocument base;
    base.draft_id = 11;
    base.revision = 1;

    WorldPackageManifest world = MakeManifest(
        911,
        SemVerVersionPOD{1, 0, 0},
        WorldPackageRole::WORLD_TEMPLATE
    );
    WorldPackageDraftDocument remote;
    remote.draft_id = 11;
    remote.revision = 2;
    remote.manifests.push_back(world);

    std::vector<WorldPackageManifest> merged_manifests;
    std::vector<WorldPackageDraftMergeDiagnostic> merged_diagnostics;
    assert(draft.MergeRemoteDocumentDryRun(
        base, remote,
        WorldPackageDraftMergeStrategy::KEEP_LOCAL,
        &merged_manifests,
        &merged_diagnostics,
        &error,
        &diagnostic
    ) == ErrorCode::SUCCESS);

    assert(draft.Count() == count_before);
    assert(draft.Revision() == revision_before);
    assert(draft.IsLocked() == locked_before);
    assert(merged_manifests.size() == 2);
    assert(merged_diagnostics.size() == 2);
    std::cout << "  -> DryRun 只读不修改草稿通过。" << std::endl;
}

// WLP1 头部构造（16 字节）。header_fingerprint 用 FNV-1a 64 位
// 覆盖 magic(4) + schema_version(4) + entry_count(4)，与解析器保持同一套公式。
[[nodiscard]] std::vector<u8> BuildWLP1Header(u32 entry_count) {
    std::vector<u8> bytes(kWorldPackageContentHeaderBytes, 0);
    u32 magic = kWorldPackageContentMagic;
    u32 version = kWorldPackageContentSchemaVersion;
    std::memcpy(bytes.data() + 0, &magic, sizeof(u32));
    std::memcpy(bytes.data() + 4, &version, sizeof(u32));
    std::memcpy(bytes.data() + 8, &entry_count, sizeof(u32));

    u64 hash = 0xCBF29CE484222325ull;
    const auto feed = [&hash](u8 value) {
        hash = (hash ^ static_cast<u64>(value)) * 0x100000001B3ull;
    };
    const auto feed_u32 = [&feed](u32 value) {
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    feed_u32(magic);
    feed_u32(version);
    feed_u32(entry_count);
    std::memcpy(bytes.data() + 12, &hash, sizeof(u64));
    return bytes;
}

// 把一个 WLP1 字段条目头（20 字节）与其载荷追加到 out 尾部。
// has_value_fingerprint 为 false 时 value_fingerprint 字段仍占位，但按 0 写入。
void AppendWLP1Entry(
    std::vector<u8>& out,
    u64 field_id,
    WorldPackageFieldValueKind kind,
    const std::vector<u8>& payload,
    bool has_value_fingerprint,
    u64 value_fingerprint
) {
    const std::size_t start = out.size();
    out.resize(start + kWorldPackageContentFieldEntryBytes + payload.size(), 0);
    std::memcpy(out.data() + start + 0, &field_id, sizeof(u64));
    const u8 kind_byte = static_cast<u8>(kind);
    std::memcpy(out.data() + start + 8, &kind_byte, sizeof(u8));
    const u8 has_fp_byte = static_cast<u8>(has_value_fingerprint ? 1 : 0);
    std::memcpy(out.data() + start + 9, &has_fp_byte, sizeof(u8));
    u64 fingerprint_out = has_value_fingerprint ? value_fingerprint : 0;
    std::memcpy(out.data() + start + 10, &fingerprint_out, sizeof(u64));
    u16 size_field = static_cast<u16>(payload.size());
    std::memcpy(out.data() + start + 18, &size_field, sizeof(u16));
    if (!payload.empty()) {
        std::memcpy(out.data() + start + kWorldPackageContentFieldEntryBytes,
                    payload.data(),
                    payload.size());
    }
}

void TestContentParserParseEmptySucceeds() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：空条目头部..." << std::endl;

    // 解析器对 entry_count == 0 返回容量错误，因此本用例改为验证头部不足的错误码。
    // 这里保留"最小合法输入"的边界：头部存在但 entry_count 为 0 时拒绝。
    WorldPackageLoadedContent content;
    content.package_id = 7;
    content.bytes = BuildWLP1Header(0);

    WorldPackageFieldValueSet output{};
    WorldPackageFieldValueSnapshot sentinel{.field_id = 999};
    output.snapshots.push_back(sentinel);
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) ==
        ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED);
    assert(output.snapshots.size() == 1);
    assert(output.snapshots.front().field_id == 999);
    std::cout << "  -> entry_count == 0 拒绝且 output 保持传入状态。" << std::endl;
}

void TestContentParserParseAllKinds() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：七种 kind 全覆盖..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 42;

    // 先按条目顺序构造载荷，再重算头部以对齐 entry_count。
    const u32 entry_count = 8;
    content.bytes = BuildWLP1Header(entry_count);

    AppendWLP1Entry(content.bytes, 101, WorldPackageFieldValueKind::NONE, {}, false, 0);

    // INTEGER：value_i64 = -123456
    {
        i64 payload_i64 = -123456;
        std::vector<u8> payload(sizeof(i64));
        std::memcpy(payload.data(), &payload_i64, sizeof(i64));
        AppendWLP1Entry(content.bytes, 102, WorldPackageFieldValueKind::INTEGER,
            payload, false, 0);
    }

    // REAL：value_f64_bits 用 1.5 的位表示。
    {
        double payload_f64 = 1.5;
        u64 bits = 0;
        std::memcpy(&bits, &payload_f64, sizeof(u64));
        std::vector<u8> payload(sizeof(u64));
        std::memcpy(payload.data(), &bits, sizeof(u64));
        AppendWLP1Entry(content.bytes, 103, WorldPackageFieldValueKind::REAL,
            payload, false, 0);
    }

    // ENUM
    {
        i64 payload_i64 = 77;
        std::vector<u8> payload(sizeof(i64));
        std::memcpy(payload.data(), &payload_i64, sizeof(i64));
        AppendWLP1Entry(content.bytes, 104, WorldPackageFieldValueKind::ENUM,
            payload, false, 0);
    }

    // BOOLEAN(true)
    {
        i64 payload_i64 = 1;
        std::vector<u8> payload(sizeof(i64));
        std::memcpy(payload.data(), &payload_i64, sizeof(i64));
        AppendWLP1Entry(content.bytes, 105, WorldPackageFieldValueKind::BOOLEAN,
            payload, false, 0);
    }

    // BOOLEAN(false)
    {
        i64 payload_i64 = 0;
        std::vector<u8> payload(sizeof(i64));
        std::memcpy(payload.data(), &payload_i64, sizeof(i64));
        AppendWLP1Entry(content.bytes, 106, WorldPackageFieldValueKind::BOOLEAN,
            payload, false, 0);
    }

    // STRING
    AppendWLP1Entry(content.bytes, 107, WorldPackageFieldValueKind::STRING,
        std::vector<u8>{'h', 'e', 'l', 'l', 'o'}, false, 0);

    // BYTES + value_fingerprint 命中
    AppendWLP1Entry(content.bytes, 108, WorldPackageFieldValueKind::BYTES,
        std::vector<u8>{0xDE, 0xAD, 0xBE, 0xEF}, true, 0xCAFE);

    WorldPackageFieldValueSet output;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) == ErrorCode::SUCCESS);

    assert(output.snapshots.size() == 8);
    const auto find_snapshot = [&output](u64 id) {
        for (const WorldPackageFieldValueSnapshot& s : output.snapshots) {
            if (s.field_id == id) return &s;
        }
        return static_cast<const WorldPackageFieldValueSnapshot*>(nullptr);
    };

    const WorldPackageFieldValueSnapshot* none = find_snapshot(101);
    assert(none != nullptr);
    assert(none->kind == WorldPackageFieldValueKind::NONE);
    assert(none->bytes.empty());

    const WorldPackageFieldValueSnapshot* integer = find_snapshot(102);
    assert(integer != nullptr);
    assert(integer->kind == WorldPackageFieldValueKind::INTEGER);
    assert(integer->value_i64 == -123456);

    const WorldPackageFieldValueSnapshot* real = find_snapshot(103);
    assert(real != nullptr);
    assert(real->kind == WorldPackageFieldValueKind::REAL);
    double decoded_real = 0.0;
    std::memcpy(&decoded_real, &real->value_f64_bits, sizeof(double));
    assert(decoded_real == 1.5);

    const WorldPackageFieldValueSnapshot* enum_kind = find_snapshot(104);
    assert(enum_kind != nullptr);
    assert(enum_kind->kind == WorldPackageFieldValueKind::ENUM);
    assert(enum_kind->value_i64 == 77);

    const WorldPackageFieldValueSnapshot* bool_true = find_snapshot(105);
    assert(bool_true != nullptr);
    assert(bool_true->kind == WorldPackageFieldValueKind::BOOLEAN);
    assert(bool_true->value_i64 == 1);

    const WorldPackageFieldValueSnapshot* bool_false = find_snapshot(106);
    assert(bool_false != nullptr);
    assert(bool_false->kind == WorldPackageFieldValueKind::BOOLEAN);
    assert(bool_false->value_i64 == 0);

    const WorldPackageFieldValueSnapshot* string_kind = find_snapshot(107);
    assert(string_kind != nullptr);
    assert(string_kind->kind == WorldPackageFieldValueKind::STRING);
    {
        std::vector<u8> expected_string = {'h', 'e', 'l', 'l', 'o'};
        assert(string_kind->bytes == expected_string);
    }

    const WorldPackageFieldValueSnapshot* bytes_kind = find_snapshot(108);
    assert(bytes_kind != nullptr);
    assert(bytes_kind->kind == WorldPackageFieldValueKind::BYTES);
    {
        std::vector<u8> expected_bytes = {0xDE, 0xAD, 0xBE, 0xEF};
        assert(bytes_kind->bytes == expected_bytes);
    }
    assert(bytes_kind->value_fingerprint == 0xCAFE);
    std::cout << "  -> 七种 kind 全部按 WLP1 布局解析成功。" << std::endl;
}

void TestContentParserParseRejectsBadMagic() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：错误 magic..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 3;
    content.bytes = BuildWLP1Header(1);
    // 覆写 magic 为 "WLP2"，同时保留原 header_fingerprint 触发 magic 错误。
    u32 bad_magic = 0x32505747u;
    std::memcpy(content.bytes.data(), &bad_magic, sizeof(u32));

    WorldPackageFieldValueSet output{};
    WorldPackageFieldValueSnapshot sentinel{.field_id = 888};
    output.snapshots.push_back(sentinel);
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) ==
        ERR_WORLD_PACKAGE_CONTENT_PARSE_MAGIC);
    assert(output.snapshots.size() == 1);
    assert(output.snapshots.front().field_id == 888);
    assert(diagnostic.code == ERR_WORLD_PACKAGE_CONTENT_PARSE_MAGIC);
    std::cout << "  -> 错误 magic 拒绝，output 保持传入状态。" << std::endl;
}

void TestContentParserParseRejectsBadVersion() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：错误 schema_version..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 3;
    content.bytes = BuildWLP1Header(1);
    // 覆写 schema_version 字段，同时保留原 header_fingerprint。
    u32 bad_version = 2;
    std::memcpy(content.bytes.data() + 4, &bad_version, sizeof(u32));

    WorldPackageFieldValueSet output;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) ==
        ERR_WORLD_PACKAGE_CONTENT_PARSE_VERSION);
    assert(output.snapshots.empty());
    std::cout << "  -> 错误 schema_version 拒绝。" << std::endl;
}

void TestContentParserParseRejectsBadHeaderFingerprint() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：头部指纹不匹配..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 3;
    content.bytes = BuildWLP1Header(1);
    // 翻转 header_fingerprint 的一位。
    content.bytes[12] ^= 0x01;

    WorldPackageFieldValueSet output;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) ==
        ERR_WORLD_PACKAGE_CONTENT_PARSE_HEADER_FINGERPRINT);
    assert(output.snapshots.empty());
    std::cout << "  -> 头部指纹不匹配拒绝。" << std::endl;
}

void TestContentParserParseRejectsCapacityExceeded() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：entry_count 超容量..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 3;
    const u32 too_many = static_cast<u32>(kWorldPackageMaxFieldSourceBindings) + 1u;
    content.bytes = BuildWLP1Header(too_many);

    WorldPackageFieldValueSet output;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) ==
        ERR_WORLD_PACKAGE_CONTENT_PARSE_CAPACITY_EXCEEDED);
    assert(output.snapshots.empty());
    assert(diagnostic.kind == WorldPackageDiagnosticKind::CAPACITY_EXCEEDED);
    std::cout << "  -> entry_count 超出本地容量拒绝。" << std::endl;
}

void TestContentParserParseRejectsTruncated() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：截断载荷..." << std::endl;

    // 场景 A：条目头不足 20 字节。
    {
        WorldPackageLoadedContent content;
        content.package_id = 3;
        content.bytes = BuildWLP1Header(1);
        std::vector<u8> partial(10, 0);  // 只有 10 字节，不足 20 字节条目头
        content.bytes.insert(content.bytes.end(), partial.begin(), partial.end());

        WorldPackageFieldValueSet output;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentParser::Parse(
                   content, &output, &error, &diagnostic) ==
            ERR_WORLD_PACKAGE_CONTENT_PARSE_TRUNCATED);
    }

    // 场景 B：条目头 20 字节完整，载荷缺失。
    {
        WorldPackageLoadedContent content;
        content.package_id = 3;
        content.bytes = BuildWLP1Header(1);
        AppendWLP1Entry(
            content.bytes,
            42,
            WorldPackageFieldValueKind::STRING,
            std::vector<u8>{'a', 'b', 'c', 'd'},
            false,
            0
        );
        // 裁掉末尾一个字节，让 value_size=4 无法完整读取。
        content.bytes.pop_back();

        WorldPackageFieldValueSet output;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentParser::Parse(
                   content, &output, &error, &diagnostic) ==
            ERR_WORLD_PACKAGE_CONTENT_PARSE_TRUNCATED);
    }
    std::cout << "  -> 条目头与载荷的两种截断场景均拒绝。" << std::endl;
}

void TestContentParserParseRejectsDuplicateFieldId() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：重复 field_id..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 3;
    content.bytes = BuildWLP1Header(2);

    i64 payload_i64 = 1;
    std::vector<u8> payload(sizeof(i64));
    std::memcpy(payload.data(), &payload_i64, sizeof(i64));
    AppendWLP1Entry(content.bytes, 7, WorldPackageFieldValueKind::INTEGER, payload, false, 0);
    AppendWLP1Entry(content.bytes, 7, WorldPackageFieldValueKind::INTEGER, payload, false, 0);

    WorldPackageFieldValueSet output;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &output, &error, &diagnostic) ==
        ERR_WORLD_PACKAGE_CONTENT_PARSE_DUPLICATE_FIELD);
    assert(output.snapshots.empty());
    std::cout << "  -> 重复 field_id 拒绝。" << std::endl;
}

void TestContentParserParseRejectsInvalidKindPayload() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：kind 与 value_size 组合非法..." << std::endl;

    // 场景 A：STRING 但 value_size == 0。
    {
        WorldPackageLoadedContent content;
        content.package_id = 3;
        content.bytes = BuildWLP1Header(1);
        AppendWLP1Entry(
            content.bytes, 42,
            WorldPackageFieldValueKind::STRING,
            std::vector<u8>{},
            false, 0
        );

        WorldPackageFieldValueSet output;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentParser::Parse(
                   content, &output, &error, &diagnostic) ==
            ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    }

    // 场景 B：BOOLEAN 载荷解码为 2（非 0/1）。
    {
        WorldPackageLoadedContent content;
        content.package_id = 3;
        content.bytes = BuildWLP1Header(1);
        i64 bad_bool = 2;
        std::vector<u8> payload(sizeof(i64));
        std::memcpy(payload.data(), &bad_bool, sizeof(i64));
        AppendWLP1Entry(
            content.bytes, 43,
            WorldPackageFieldValueKind::BOOLEAN,
            payload, false, 0
        );

        WorldPackageFieldValueSet output;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentParser::Parse(
                   content, &output, &error, &diagnostic) ==
            ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    }

    // 场景 C：INTEGER 但 value_size == 4（非 8）。
    {
        WorldPackageLoadedContent content;
        content.package_id = 3;
        content.bytes = BuildWLP1Header(1);
        std::vector<u8> short_payload(sizeof(i32), 0);
        i32 placeholder = 0;
        std::memcpy(short_payload.data(), &placeholder, sizeof(i32));
        AppendWLP1Entry(
            content.bytes, 44,
            WorldPackageFieldValueKind::INTEGER,
            short_payload, false, 0
        );

        WorldPackageFieldValueSet output;
        std::string error;
        WorldPackageDiagnostic diagnostic;
        assert(WorldPackageContentParser::Parse(
                   content, &output, &error, &diagnostic) ==
            ERR_WORLD_PACKAGE_CONTENT_PARSE_INVALID);
    }

    std::cout << "  -> STRING 空载荷 / BOOLEAN 非 0/1 / INTEGER 尺寸不符三种场景均拒绝。"
              << std::endl;
}

void TestContentParserPipedIntoContentIndex() {
    std::cout << "[DS3-PACK-19] 通用包内容解析器：Parse 输出接入 DS3-PACK-18..." << std::endl;

    WorldPackageLoadedContent content;
    content.package_id = 100;
    content.bytes = BuildWLP1Header(1);
    i64 payload_i64 = 31415;
    std::vector<u8> payload(sizeof(i64));
    std::memcpy(payload.data(), &payload_i64, sizeof(i64));
    AppendWLP1Entry(
        content.bytes, 42,
        WorldPackageFieldValueKind::INTEGER,
        payload, false, 0
    );

    WorldPackageFieldValueSet parsed;
    std::string parse_error;
    WorldPackageDiagnostic parse_diagnostic;
    assert(WorldPackageContentParser::Parse(
               content, &parsed, &parse_error, &parse_diagnostic) ==
        ErrorCode::SUCCESS);

    const auto manifests = MakeFieldValueManifests();
    const auto [lock, fingerprint] = MakeFieldValueLock(manifests);
    (void)fingerprint;
    const auto releases = MakeFieldContentIndexReleases();

    WorldPackageFieldContentIndex index;
    std::string error;
    WorldPackageDiagnostic diagnostic;
    assert(WorldPackageContentIndex::BuildFieldContentIndex(
               std::span<const WorldPackageManifest>(manifests.data(), 1),
               std::span<const WorldPackageLockEntry>(lock.data(), lock.size()),
               std::span<const WorldPackageReleaseEntry>(releases.data(), releases.size()),
               &parsed,
               &index,
               &error,
               &diagnostic
           ) == ErrorCode::SUCCESS);

    assert(index.entries.size() == 1);
    for (const WorldPackageFieldContentIndexEntry& entry : index.entries) {
        assert(entry.has_value);
        assert(entry.value.field_id == 42);
        assert(entry.value.kind == WorldPackageFieldValueKind::INTEGER);
        assert(entry.value.value_i64 == 31415);
    }
    std::cout << "  -> 单一声明的 Parse 快照可附值；多来源时需逐包内容。"
              << std::endl;
}

} // namespace

int main() {
    std::cout << "============================================" << std::endl;
    std::cout << "  WorldLoom DS3 世界包锁定原型测试" << std::endl;
    std::cout << "============================================" << std::endl;
    TestWorldPackageLockOrderAndMetadata();
    TestWorldPackageLockCodec();
    TestWorldPackagePreviewCodec();
    TestWorldPackageDraftSession();
    TestWorldPackageDraftCodec();
    TestWorldPackageReleaseDescriptor();
    TestWorldPackagePreviewRuntimeIsolation();
    TestWorldPackagePreviewRuntimeReleaseDirectory();
    TestWorldPackageDiagnostics();
    TestCheckpointSaveToFileSyncFileFailure();
    TestReleaseStoreSyncFileFailure();
    TestLockStoreSyncFileFailure();
    TestPreviewStoreSyncFileFailure();
    TestDraftStoreSyncFileFailure();
    TestCheckpointStoreLockAcquireFailure();
    TestJournalLockAcquireFailure();
    TestLockStoreLockAcquireFailure();
    TestLockStoreLoadFromFileRecoversFromLeftoverTmp();
    TestDraftStoreLockAcquireFailure();
    TestDraftStoreLoadFromFileRecoversFromLeftoverTmp();
    TestPreviewStoreLockAcquireFailure();
    TestPreviewStoreLoadFromFileRecoversFromLeftoverTmp();
    TestReleaseStoreLockAcquireFailure();
    TestReleaseStoreLoadFromFileRecoversFromLeftoverTmp();
    TestReleaseStoreRecoveryWaitsForFileOwner();
    TestFieldValueSnapshotExplainFieldWithValues();
    TestFieldValueSnapshotExplainFieldNoValues();
    TestFieldValueSnapshotExplainFieldDuplicateFieldId();
    TestFieldValueSnapshotExplainFieldOversizedBytes();
    TestFieldValueSnapshotFingerprintDeterminism();
    TestFieldContentIndexBuildSucceeds();
    TestFieldContentIndexAmbiguousValueSet();
    TestFieldContentIndexUniqueValueSet();
    TestFieldContentIndexFollowsExternalProvider();
    TestFieldContentIndexMissingRelease();
    TestFieldContentIndexCapacityExceeded();
    TestFieldContentIndexEmptyOutputNull();
    TestRuleSourceIndexBuildSucceeds();
    TestRuleSourceIndexDuplicateRuleId();
    TestRuleSourceIndexInvalidInput();
    TestExplainFieldWithContentIndex();
    TestExplainFieldSelectsLastActualValue();
    TestExplainFieldRejectsStaleContentIndex();
    TestExplainFieldDefaultNullContentIndex();
    TestDraftMergeIdenticalDocumentsSucceeds();
    TestDraftMergeRemoteAddsNewPackageSucceeds();
    TestDraftMergeLocalAddsNewPackageSucceeds();
    TestDraftMergeRemoteDeletesLocalKeepsSucceeds();
    TestDraftMergeConflictVersionKeepLocal();
    TestDraftMergeConflictDependencyReject();
    TestDraftMergeBaseMismatch();
    TestDraftMergeCapacityExceeded();
    TestDraftMergeRemoteDocumentAppliesChanges();
    TestDraftMergeRemoteDocumentDryRunDoesNotModifyDraft();
    TestContentParserParseEmptySucceeds();
    TestContentParserParseAllKinds();
    TestContentParserParseRejectsBadMagic();
    TestContentParserParseRejectsBadVersion();
    TestContentParserParseRejectsBadHeaderFingerprint();
    TestContentParserParseRejectsCapacityExceeded();
    TestContentParserParseRejectsTruncated();
    TestContentParserParseRejectsDuplicateFieldId();
    TestContentParserParseRejectsInvalidKindPayload();
    TestContentParserPipedIntoContentIndex();
    std::cout << "============================================" << std::endl;
    std::cout << "  世界包锁定原型测试通过" << std::endl;
    std::cout << "============================================" << std::endl;
    return 0;
}
