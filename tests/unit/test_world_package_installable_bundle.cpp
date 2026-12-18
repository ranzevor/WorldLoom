// DS3 契约 12：可安装发布格式 WLR1。
// 单文件安装容器：24 字节头 + WPR1 描述 + 条目清单 + 内容字节。

#include <worldloom/package/world_package_installable_bundle.hpp>
#include <worldloom/package/world_package_general_runtime.hpp>
#include <worldloom/package/world_package_resource_mount.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;

namespace {

// 字节宽度与布局锁定。
static_assert(std::is_trivially_copyable_v<WorldPackageInstallableBundleHeader>);
static_assert(std::is_trivially_copyable_v<WorldPackageInstallableBundleEntry>);
static_assert(sizeof(WorldPackageInstallableBundleHeader) == 24);
static_assert(sizeof(WorldPackageInstallableBundleEntry) == 24);
static_assert(kWorldPackageInstallableHeaderBytes == 24);
static_assert(kWorldPackageInstallableMagic == 0x31524C57u);

constexpr u32 kFoundationPackageId = 920;
constexpr u32 kTemplatePackageId = 921;
constexpr u32 kPreviewField = 91;
constexpr RuleId kFoundationRule = 901;
constexpr RuleId kTemplateRule = 902;
constexpr u64 kDefinitionVersion = 17;
constexpr u64 kTimeDomainVersion = 23;
constexpr SemVerVersionPOD kFoundationVersion{1, 0, 0};
constexpr SemVerVersionPOD kTemplateVersion{2, 1, 0};

std::vector<u8> MakeFoundationContent() { return {0x10, 0x20, 0x30}; }
std::vector<u8> MakeTemplateContent() { return {0x40, 0x50, 0x60, 0x70}; }

std::vector<u8> MakeFoundationContent(u8 extra) { return {0x10, 0x20, 0x30, extra}; }
std::vector<u8> MakeTemplateContent(u8 extra) { return {0x40, 0x50, 0x60, 0x70, extra}; }

WorldPackageLockEntry MakeFoundationEntry() {
    WorldPackageLockEntry entry;
    entry.package_id = kFoundationPackageId;
    entry.version = kFoundationVersion;
    entry.role = WorldPackageRole::FOUNDATION;
    entry.definition_version = kDefinitionVersion;
    entry.time_domain_version = kTimeDomainVersion;
    entry.source_descriptor_fingerprint = 0x9201;
    return entry;
}

WorldPackageLockEntry MakeTemplateEntry() {
    WorldPackageLockEntry entry;
    entry.package_id = kTemplatePackageId;
    entry.version = kTemplateVersion;
    entry.role = WorldPackageRole::WORLD_TEMPLATE;
    entry.definition_version = kDefinitionVersion;
    entry.time_domain_version = kTimeDomainVersion;
    entry.source_descriptor_fingerprint = 0x9211;
    return entry;
}

WorldPackageReleaseDocument BuildReleaseDocument(std::string* error_message) {
    const std::vector<WorldPackageLockEntry> lock_entries{
        MakeFoundationEntry(), MakeTemplateEntry()
    };
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = kFoundationPackageId,
            .version = kFoundationVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(MakeFoundationContent().data(),
                                    MakeFoundationContent().size())
            ),
            .content_size = MakeFoundationContent().size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = kTemplatePackageId,
            .version = kTemplateVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(MakeTemplateContent().data(),
                                    MakeTemplateContent().size())
            ),
            .content_size = MakeTemplateContent().size()
        }
    };
    WorldPackageReleaseDocument document;
    assert(WorldPackageReleaseBuilder::Build(
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackageReleaseContentDescriptor>(
            descriptors.data(), descriptors.size()
        ),
        &document,
        error_message
    ) == ErrorCode::SUCCESS);
    return document;
}

// 结构体保留 blob 字节的独立所有权：span 指向 vector，
// vector 与 blob 数组在同一作用域内保持活动，避免 span 悬空。
struct BlobHolder {
    std::vector<std::vector<u8>> underlying;
    std::vector<WorldPackageContentBlob> blobs;
};

BlobHolder MakeBlobs() {
    BlobHolder holder;
    holder.underlying.push_back(MakeFoundationContent());
    holder.underlying.push_back(MakeTemplateContent());
    holder.blobs.push_back(WorldPackageContentBlob{
        .package_id = kFoundationPackageId,
        .version = kFoundationVersion,
        .bytes = std::span<const u8>(holder.underlying[0].data(), holder.underlying[0].size())
    });
    holder.blobs.push_back(WorldPackageContentBlob{
        .package_id = kTemplatePackageId,
        .version = kTemplateVersion,
        .bytes = std::span<const u8>(holder.underlying[1].data(), holder.underlying[1].size())
    });
    return holder;
}

// 从 bundle 提取 document 与 blobs，供 CreateWithReleaseContent 使用。
bool ExtractBundlePayload(
    const WorldPackageInstallableBundle& bundle,
    WorldPackageReleaseDocument* document,
    std::vector<std::vector<u8>>* blob_bytes,
    std::string* error_message
) {
    const ErrorCode doc_code = WorldPackageReleaseCodec::Decode(
        std::span<const u8>(bundle.release_document_bytes.data(),
                            bundle.release_document_bytes.size()),
        document,
        error_message
    );
    if (doc_code != ErrorCode::SUCCESS) return false;
    blob_bytes->clear();
    blob_bytes->reserve(bundle.entries.size());
    for (const WorldPackageInstallableBundleEntry& entry : bundle.entries) {
        std::vector<u8> bytes(
            bundle.content_bytes.begin() + static_cast<std::ptrdiff_t>(entry.content_offset),
            bundle.content_bytes.begin() +
                static_cast<std::ptrdiff_t>(entry.content_offset + entry.content_size)
        );
        blob_bytes->push_back(std::move(bytes));
    }
    return true;
}

// 组装 blob span 序列：每份独立 vector 存 u8，然后转成 span 数组。
std::vector<WorldPackageContentBlob> AssembleBlobs(
    const WorldPackageReleaseDocument& document,
    const std::vector<std::vector<u8>>& blob_bytes
) {
    std::vector<WorldPackageContentBlob> blobs;
    blobs.reserve(blob_bytes.size());
    for (std::size_t i = 0; i < blob_bytes.size(); ++i) {
        blobs.push_back(WorldPackageContentBlob{
            .package_id = document.entries[i].lock_entry.package_id,
            .version = document.entries[i].lock_entry.version,
            .bytes = std::span<const u8>(blob_bytes[i].data(), blob_bytes[i].size())
        });
    }
    return blobs;
}

void RegisterFoundationRule(WorldRuntime& runtime, const WorldPackageLoadedContent& content) {
    const i64 parameter = content.bytes.empty() ? 0 : static_cast<i64>(content.bytes[0]);
    assert(runtime.RegisterRule(kFoundationRule, [parameter](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kPreviewField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{parameter})
        });
        evaluation.reason = "机器人口维修完成";
        return evaluation;
    }) == ErrorCode::SUCCESS);
}

void RegisterTemplateRule(WorldRuntime& runtime, const WorldPackageLoadedContent& content) {
    const i64 parameter = content.bytes.size() < 2 ? 0 : static_cast<i64>(content.bytes[1]);
    assert(runtime.RegisterRule(kTemplateRule, [parameter](const ActionSnapshot& snapshot) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations.push_back(StateMutation{
            .entity = snapshot.request.actor,
            .field_id = kPreviewField,
            .operation = MutationOp::ADD,
            .value = PropertyValue(std::int64_t{parameter})
        });
        evaluation.reason = "月夜法术施放完成";
        return evaluation;
    }) == ErrorCode::SUCCESS);
}

std::vector<WorldPackageGeneralRuntimeBinding> MakeRegisteringBindings() {
    std::vector<WorldPackageGeneralRuntimeBinding> bindings;
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](
            WorldRuntime& runtime,
            const WorldPackageLoadedContent& content,
            std::string*
        ) -> ErrorCode {
            RegisterFoundationRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        bindings.push_back(binding);
    }
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](
            WorldRuntime& runtime,
            const WorldPackageLoadedContent& content,
            std::string*
        ) -> ErrorCode {
            RegisterTemplateRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        bindings.push_back(binding);
    }
    return bindings;
}

WorldPackageGeneralRuntimeAddress MakeAddress() {
    return WorldPackageGeneralRuntimeAddress{
        .world_id = 0x7710,
        .branch_id = 0x7711,
        .time_domain = 1,
        .definition_version = kDefinitionVersion,
        .time_domain_version = kTimeDomainVersion,
        .initial_time = 0
    };
}

void SetupEntityInRuntime(WorldRuntime& runtime) {
    assert(runtime.CreateEntity(
        PersistentIdentity{1},
        std::map<u32, PropertyValue>{{kPreviewField, PropertyValue(std::int64_t{10})}}
    ).Succeeded());
}

}  // namespace

// 测试 1：Build 成功、编码字节头 4 字节为 "WLR1"，总长度符合公式。
void TestInstallableBundleBuildAndEncode() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    assert(bundle.header.magic == kWorldPackageInstallableMagic);
    assert(bundle.header.schema_version == kWorldPackageInstallableSchemaVersion);
    assert(bundle.header.entry_count == 2);
    assert(bundle.header.release_fingerprint == document.release_fingerprint);
    assert(bundle.header.release_document_bytes == bundle.release_document_bytes.size());
    assert(bundle.entries.size() == 2);
    assert(bundle.entries[0].content_offset == 0);
    assert(bundle.entries[1].content_offset == MakeFoundationContent().size());

    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);
    assert(encoded.size() >= kWorldPackageInstallableHeaderBytes + 4);
    // Magic 0x31524C57 小端编码字节顺序为 W, L, R, 1
    assert(encoded[0] == 'W');
    assert(encoded[1] == 'L');
    assert(encoded[2] == 'R');
    assert(encoded[3] == '1');

    const std::size_t expected_total =
        kWorldPackageInstallableHeaderBytes + bundle.release_document_bytes.size() +
        bundle.entries.size() * kWorldPackageInstallableEntryBytes + bundle.content_bytes.size();
    assert(encoded.size() == expected_total);

    std::cout << "[PASS] TestInstallableBundleBuildAndEncode\n";
}

// 测试 2：Encode → Decode 后逐字段一致。
void TestInstallableBundleDecodeRoundTrip() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle decoded;
    assert(WorldPackageInstallableBundleCodec::Decode(encoded, &decoded, &message) ==
           ErrorCode::SUCCESS);
    assert(decoded.header.magic == bundle.header.magic);
    assert(decoded.header.schema_version == bundle.header.schema_version);
    assert(decoded.header.entry_count == bundle.header.entry_count);
    assert(decoded.header.release_fingerprint == bundle.header.release_fingerprint);
    assert(decoded.header.release_document_bytes == bundle.header.release_document_bytes);
    assert(decoded.release_document_bytes == bundle.release_document_bytes);
    assert(decoded.content_bytes == bundle.content_bytes);
    assert(decoded.entries.size() == bundle.entries.size());
    for (std::size_t i = 0; i < bundle.entries.size(); ++i) {
        assert(decoded.entries[i].package_id == bundle.entries[i].package_id);
        assert(decoded.entries[i].major == bundle.entries[i].major);
        assert(decoded.entries[i].minor == bundle.entries[i].minor);
        assert(decoded.entries[i].patch == bundle.entries[i].patch);
        assert(decoded.entries[i].content_offset == bundle.entries[i].content_offset);
        assert(decoded.entries[i].content_size == bundle.entries[i].content_size);
    }

    std::cout << "[PASS] TestInstallableBundleDecodeRoundTrip\n";
}

// 测试 3：翻转 magic 字节 → Decode 返回 INSTALLABLE_INVALID。
void TestInstallableBundleRejectsBadMagic() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);
    encoded[0] ^= 0xFF;

    WorldPackageInstallableBundle decoded;
    const ErrorCode code =
        WorldPackageInstallableBundleCodec::Decode(encoded, &decoded, &message);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID);
    assert(message.find("magic mismatch") != std::string::npos);

    std::cout << "[PASS] TestInstallableBundleRejectsBadMagic\n";
}

// 测试 4：schema_version = 2 → Decode 返回 INSTALLABLE_VERSION。
void TestInstallableBundleRejectsUnsupportedVersion() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);
    // 偏移 5 是 schema_version 最低位；写成 2
    encoded[5] = static_cast<u8>((2u) & 0xFFu);
    encoded[4] = static_cast<u8>(((2u >> 8) & 0xFFu));

    WorldPackageInstallableBundle decoded;
    const ErrorCode code =
        WorldPackageInstallableBundleCodec::Decode(encoded, &decoded, &message);
    assert(code == ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_VERSION);
    assert(message.find("schema version") != std::string::npos);

    std::cout << "[PASS] TestInstallableBundleRejectsUnsupportedVersion\n";
}

// 测试 5：Decode → 提取 document + blobs → CreateWithReleaseContent → GetRevision() 递增。
void TestInstallableBundleBootstrapsGeneralRuntime() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageInstallableBundle decoded;
    assert(WorldPackageInstallableBundleCodec::Decode(encoded, &decoded, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageReleaseDocument extracted_document;
    std::vector<std::vector<u8>> blob_bytes;
    assert(ExtractBundlePayload(decoded, &extracted_document, &blob_bytes, &message));
    std::vector<WorldPackageContentBlob> extracted_blobs =
        AssembleBlobs(extracted_document, blob_bytes);

    auto address = MakeAddress();
    auto bindings = MakeRegisteringBindings();
    std::unique_ptr<WorldRuntime> runtime;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        extracted_document,
        extracted_blobs,
        address,
        bindings,
        &runtime,
        &diagnostics,
        &message
    ) == ErrorCode::SUCCESS);
    assert(runtime != nullptr);
    assert(runtime->GetRevision() == 0);

    SetupEntityInRuntime(*runtime);
    const auto receipt = runtime->SubmitAction(ActionRequest{
        .address = runtime->GetAddress(),
        .actor = PersistentIdentity{1},
        .target = PersistentIdentity{1},
        .rule_id = kFoundationRule,
        .request_id = 1,
        .expected_revision = runtime->GetRevision(),
        .at_time = WorldTime{1000}
    });
    assert(receipt.Succeeded());
    assert(runtime->GetRevision() > 0);

    std::cout << "[PASS] TestInstallableBundleBootstrapsGeneralRuntime\n";
}

// 测试 6：bundle 启动运行时 + binder 内把内容登记到 mount，交付后 mount 完整。
void TestInstallableBundleBootstrapsWithResourceMount() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);
    WorldPackageInstallableBundle decoded;
    assert(WorldPackageInstallableBundleCodec::Decode(encoded, &decoded, &message) ==
           ErrorCode::SUCCESS);

    WorldPackageReleaseDocument extracted_document;
    std::vector<std::vector<u8>> blob_bytes;
    assert(ExtractBundlePayload(decoded, &extracted_document, &blob_bytes, &message));
    std::vector<WorldPackageContentBlob> extracted_blobs =
        AssembleBlobs(extracted_document, blob_bytes);

    WorldPackageResourceMount mount;
    auto address = MakeAddress();
    std::vector<WorldPackageGeneralRuntimeBinding> bindings;
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [&mount](
            WorldRuntime& runtime,
            const WorldPackageLoadedContent& content,
            std::string* _message
        ) -> ErrorCode {
            RegisterFoundationRule(runtime, content);
            const ErrorCode code = mount.Mount(
                WorldPackageResourceKey{.package_id = content.package_id,
                                        .version = content.version},
                std::make_shared<const WorldPackageLoadedContent>(content),
                _message
            );
            return code;
        };
        bindings.push_back(binding);
    }
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [&mount](
            WorldRuntime& runtime,
            const WorldPackageLoadedContent& content,
            std::string* _message
        ) -> ErrorCode {
            RegisterTemplateRule(runtime, content);
            const ErrorCode code = mount.Mount(
                WorldPackageResourceKey{.package_id = content.package_id,
                                        .version = content.version},
                std::make_shared<const WorldPackageLoadedContent>(content),
                _message
            );
            return code;
        };
        bindings.push_back(binding);
    }

    std::unique_ptr<WorldRuntime> runtime;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        extracted_document,
        extracted_blobs,
        address,
        bindings,
        &runtime,
        &diagnostics,
        &message
    ) == ErrorCode::SUCCESS);
    assert(runtime != nullptr);
    assert(mount.Size() == 2);

    const WorldPackageLoadedContent* foundation = mount.Find(
        WorldPackageResourceKey{.package_id = kFoundationPackageId,
                                .version = kFoundationVersion}
    );
    assert(foundation != nullptr);
    assert(foundation->bytes == MakeFoundationContent());

    const WorldPackageLoadedContent* template_content = mount.Find(
        WorldPackageResourceKey{.package_id = kTemplatePackageId,
                                .version = kTemplateVersion}
    );
    assert(template_content != nullptr);
    assert(template_content->bytes == MakeTemplateContent());

    std::cout << "[PASS] TestInstallableBundleBootstrapsWithResourceMount\n";
}

// 测试 7：SaveToFile → LoadFromFile 往返；回执成功、replaced 二次为 true。
void TestInstallableBundleSaveLoadFile() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);

    const std::string directory = (std::filesystem::temp_directory_path() / "worldloom_installable").string();
    std::error_code fs_error;
    std::filesystem::create_directories(directory, fs_error);
    const std::string path = directory + "/bundle.wlr";
    {
        std::error_code remove_error;
        std::filesystem::remove(path, remove_error);
    }

    auto first_receipt = WorldPackageInstallableBundleStore::SaveToFile(bundle, path);
    assert(first_receipt.Succeeded());
    assert(first_receipt.replaced);
    assert(first_receipt.encoded);
    assert(first_receipt.written);

    WorldPackageInstallableBundle reloaded;
    assert(WorldPackageInstallableBundleStore::LoadFromFile(path, &reloaded, &message) ==
           ErrorCode::SUCCESS);
    assert(reloaded.header.magic == bundle.header.magic);
    assert(reloaded.header.schema_version == bundle.header.schema_version);
    assert(reloaded.header.entry_count == bundle.header.entry_count);
    assert(reloaded.header.release_fingerprint == bundle.header.release_fingerprint);
    assert(reloaded.header.release_document_bytes == bundle.header.release_document_bytes);
    assert(reloaded.release_document_bytes == bundle.release_document_bytes);
    assert(reloaded.content_bytes == bundle.content_bytes);
    assert(reloaded.entries.size() == bundle.entries.size());

    auto second_receipt = WorldPackageInstallableBundleStore::SaveToFile(bundle, path);
    assert(second_receipt.Succeeded());
    assert(second_receipt.replaced);

    std::error_code cleanup_error;
    std::filesystem::remove(path, cleanup_error);
    std::filesystem::remove(directory, cleanup_error);

    std::cout << "[PASS] TestInstallableBundleSaveLoadFile\n";
}

// 测试 8：尾部多余字节与内容篡改都拒绝。
void TestInstallableBundleRejectsTrailingBytes() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    assert(WorldPackageInstallableBundleCodec::Encode(bundle, &encoded, &message) ==
           ErrorCode::SUCCESS);

    // 尾部追加 1 字节
    std::vector<u8> with_trailing = encoded;
    with_trailing.push_back(0xAB);
    WorldPackageInstallableBundle decoded_trailing;
    message.clear();
    const ErrorCode trailing_code =
        WorldPackageInstallableBundleCodec::Decode(with_trailing, &decoded_trailing, &message);
    assert(trailing_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID);
    assert(message.find("trailing bytes") != std::string::npos);

    // 篡改某条 blob 字节（改一个字节）→ 内容指纹不匹配
    std::vector<u8> tampered = encoded;
    // 内容起点：24 + release_document_bytes + 2 * 24（entry table）
    const std::size_t content_start = kWorldPackageInstallableHeaderBytes +
                                      bundle.release_document_bytes.size() +
                                      2 * kWorldPackageInstallableEntryBytes;
    assert(content_start < tampered.size());
    tampered[content_start] ^= 0xFF;
    WorldPackageInstallableBundle decoded_tampered;
    message.clear();
    const ErrorCode tampered_code =
        WorldPackageInstallableBundleCodec::Decode(tampered, &decoded_tampered, &message);
    assert(tampered_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID);
    assert(message.find("fingerprint") != std::string::npos ||
           message.find("checksum") != std::string::npos);

    std::cout << "[PASS] TestInstallableBundleRejectsTrailingBytes\n";
}

// 测试 9：SaveToFile 的 flush_callback 返回 false → 阶段一文件 fsync 失败，
// 回执 SYNC_FAILED，synced_file 为 false，目标文件保留旧字节。
void TestInstallableBundleStoreSyncFileFailure() {
    std::string message;
    WorldPackageReleaseDocument document = BuildReleaseDocument(&message);
    const BlobHolder blob_holder = MakeBlobs(); const std::vector<WorldPackageContentBlob>& blobs = blob_holder.blobs;

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(document, blobs, &bundle, &message) ==
           ErrorCode::SUCCESS);

    const std::string directory = (std::filesystem::temp_directory_path() / "worldloom_installable_sync_fail").string();
    std::error_code fs_error;
    std::filesystem::create_directories(directory, fs_error);
    const std::string path = directory + "/bundle.wlr";

    // 先落一次成功保存，作为"旧字节"基线。
    std::vector<u8> old_bytes;
    {
        std::error_code remove_error;
        std::filesystem::remove(path, remove_error);
        auto seed_receipt = WorldPackageInstallableBundleStore::SaveToFile(
            bundle, path, &old_bytes);
        assert(seed_receipt.Succeeded());
        assert(!old_bytes.empty());
    }

    // flush_callback 返回 false：阶段一文件 fsync 拒绝，目标文件不得被替换。
    const auto receipt = WorldPackageInstallableBundleStore::SaveToFile(
        bundle,
        path,
        nullptr,
        {},
        [](std::string* /*error_message*/) -> bool { return false; },
        {}
    );
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED);
    assert(receipt.synced_file == false);
    assert(receipt.replaced == false);
    assert(receipt.encoded == true);
    assert(receipt.written == true);

    // 目标文件字节保持旧值；临时文件已清理。
    std::ifstream probe(path, std::ios::binary);
    assert(probe.is_open());
    const std::vector<u8> target_bytes{
        std::istreambuf_iterator<char>(probe),
        std::istreambuf_iterator<char>()
    };
    probe.close();
    assert(target_bytes == old_bytes);

    std::error_code remove_error;
    assert(!std::filesystem::exists(path + ".tmp", remove_error));

    std::error_code cleanup_error;
    std::filesystem::remove(path, cleanup_error);
    std::filesystem::remove(directory, cleanup_error);

    std::cout << "[PASS] TestInstallableBundleStoreSyncFileFailure\n";
}

// 构造使用自定义内容字节的 Bundle，以便在同目录下构造版本不同的两份文档用于断电恢复测试。
[[nodiscard]] WorldPackageInstallableBundle BuildBundleWithContent(
    const std::vector<u8>& foundation_bytes,
    const std::vector<u8>& template_bytes,
    std::string* error_message
) {
    std::vector<u8> foundation_storage = foundation_bytes;
    std::vector<u8> template_storage = template_bytes;

    const std::vector<WorldPackageLockEntry> lock_entries{
        MakeFoundationEntry(), MakeTemplateEntry()
    };
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = kFoundationPackageId,
            .version = kFoundationVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(foundation_storage.data(), foundation_storage.size())
            ),
            .content_size = static_cast<u32>(foundation_storage.size())
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = kTemplatePackageId,
            .version = kTemplateVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(template_storage.data(), template_storage.size())
            ),
            .content_size = static_cast<u32>(template_storage.size())
        }
    };
    WorldPackageReleaseDocument document;
    assert(WorldPackageReleaseBuilder::Build(
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackageReleaseContentDescriptor>(
            descriptors.data(), descriptors.size()
        ),
        &document,
        error_message
    ) == ErrorCode::SUCCESS);

    WorldPackageContentBlob foundation_blob{
        .package_id = kFoundationPackageId,
        .version = kFoundationVersion,
        .bytes = std::span<const u8>(foundation_storage.data(), foundation_storage.size())
    };
    WorldPackageContentBlob template_blob{
        .package_id = kTemplatePackageId,
        .version = kTemplateVersion,
        .bytes = std::span<const u8>(template_storage.data(), template_storage.size())
    };
    const std::vector<WorldPackageContentBlob> blobs{foundation_blob, template_blob};

    WorldPackageInstallableBundle bundle;
    assert(WorldPackageInstallableBundleCodec::Build(
        document,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        &bundle,
        error_message
    ) == ErrorCode::SUCCESS);
    return bundle;
}

void TestInstallableBundleStoreLockAcquireFailure() {
    std::string message;
    const WorldPackageInstallableBundle bundle = BuildBundleWithContent(
        MakeFoundationContent(),
        MakeTemplateContent(),
        &message
    );

    const std::string directory = (std::filesystem::temp_directory_path() / "worldloom_installable_lock_fail").string();
    std::error_code fs_error;
    std::filesystem::create_directories(directory, fs_error);
    const std::string path = directory + "/bundle.wlr";

    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);
    std::filesystem::remove(path + ".lock", remove_error);

    bool lock_called = false;
    auto receipt = WorldPackageInstallableBundleStore::SaveToFile(
        bundle,
        path,
        nullptr,
        {},
        {},
        {},
        [&lock_called](const std::string&, std::string*) {
            lock_called = true;
            return false;
        }
    );
    assert(lock_called);
    assert(receipt.error_code == ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
    assert(receipt.lock_acquired == false);
    assert(!receipt.Succeeded());
    assert(!receipt.encoded && !receipt.written && !receipt.replaced);
    assert(!receipt.synced_file && !receipt.synced_dir);
    assert(!std::filesystem::exists(path, remove_error));
    assert(!std::filesystem::exists(path + ".tmp", remove_error));

    std::filesystem::remove(path + ".lock", remove_error);
    std::filesystem::remove(directory, remove_error);
    std::cout << "[PASS] TestInstallableBundleStoreLockAcquireFailure\n";
}

void TestInstallableBundleStoreLoadFromFileRecoversFromLeftoverTmp() {
    std::string message;
    const WorldPackageInstallableBundle v1 = BuildBundleWithContent(
        MakeFoundationContent(0x01),
        MakeTemplateContent(0x01),
        &message
    );
    const WorldPackageInstallableBundle v2 = BuildBundleWithContent(
        MakeFoundationContent(0x02),
        MakeTemplateContent(0x02),
        &message
    );
    assert(v1.header.release_fingerprint != v2.header.release_fingerprint);

    const std::string directory = (std::filesystem::temp_directory_path() / "worldloom_installable_recover").string();
    std::error_code fs_error;
    std::filesystem::create_directories(directory, fs_error);
    const std::string path = directory + "/bundle.wlr";

    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".tmp", remove_error);
    std::filesystem::remove(path + ".lock", remove_error);

    auto receipt_v1 = WorldPackageInstallableBundleStore::SaveToFile(v1, path);
    assert(receipt_v1.Succeeded());
    auto receipt_v2 = WorldPackageInstallableBundleStore::SaveToFile(v2, path);
    assert(receipt_v2.Succeeded());

    std::error_code copy_error;
    std::filesystem::copy_file(
        path,
        path + ".tmp",
        std::filesystem::copy_options::overwrite_existing,
        copy_error
    );
    assert(!copy_error);
    std::filesystem::remove(path, copy_error);
    assert(!std::filesystem::exists(path, copy_error));

    WorldPackageInstallableBundle loaded;
    assert(
        WorldPackageInstallableBundleStore::LoadFromFile(path, &loaded, &message)
        == ErrorCode::SUCCESS
    );
    assert(std::filesystem::exists(path, copy_error));
    assert(!std::filesystem::exists(path + ".tmp", copy_error));
    assert(loaded.header.release_fingerprint == v2.header.release_fingerprint);
    assert(loaded.header.release_fingerprint != v1.header.release_fingerprint);

    std::filesystem::remove(path, remove_error);
    std::filesystem::remove(path + ".lock", remove_error);
    std::filesystem::remove(directory, remove_error);
    std::cout << "[PASS] TestInstallableBundleStoreLoadFromFileRecoversFromLeftoverTmp\n";
}

int main() {
    TestInstallableBundleBuildAndEncode();
    TestInstallableBundleDecodeRoundTrip();
    TestInstallableBundleRejectsBadMagic();
    TestInstallableBundleRejectsUnsupportedVersion();
    TestInstallableBundleBootstrapsGeneralRuntime();
    TestInstallableBundleBootstrapsWithResourceMount();
    TestInstallableBundleSaveLoadFile();
    TestInstallableBundleRejectsTrailingBytes();
    TestInstallableBundleStoreSyncFileFailure();
    TestInstallableBundleStoreLockAcquireFailure();
    TestInstallableBundleStoreLoadFromFileRecoversFromLeftoverTmp();
    std::cout << "world_package_installable_bundle: all tests passed\n";
    return 0;
}
