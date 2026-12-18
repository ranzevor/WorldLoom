// DS3 契约 10：通用包运行时。
// 从 WPR1 发布描述启动一个正式 WorldRuntime，按锁定顺序执行正式绑定，
// 全部成功后才把候选运行时交付给宿主；失败保持 *output 未构造。

#include <worldloom/package/world_package_general_runtime.hpp>
#include <worldloom/package/world_package_preview_session.hpp>
#include <worldloom/kernel/world_persistence.hpp>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;

namespace {

// 类型宽度锁定：与既有夹具一致，静态保证别名不漂移。
static_assert(std::is_same_v<u32, std::uint32_t>, "u32 必须是 32 位无符号整型");
static_assert(std::is_same_v<u64, std::uint64_t>, "u64 必须是 64 位无符号整型");
static_assert(
    std::is_trivially_copyable_v<WorldPackageGeneralRuntimeAddress>,
    "正式地址必须可平凡复制"
);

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

std::vector<WorldPackageLockEntry> MakeLockEntries() {
    return {MakeFoundationEntry(), MakeTemplateEntry()};
}

void RegisterFoundationRule(
    WorldRuntime& runtime,
    const WorldPackageLoadedContent& content
) {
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

void RegisterTemplateRule(
    WorldRuntime& runtime,
    const WorldPackageLoadedContent& content
) {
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

WorldPackageReleaseDocument BuildReleaseDocument(
    const std::vector<WorldPackageLockEntry>& lock_entries,
    const std::vector<u8>& foundation_content,
    const std::vector<u8>& template_content,
    std::string* error_message
) {
    const std::vector<WorldPackageReleaseContentDescriptor> descriptors{
        WorldPackageReleaseContentDescriptor{
            .package_id = kFoundationPackageId,
            .version = kFoundationVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(foundation_content.data(), foundation_content.size())
            ),
            .content_size = foundation_content.size()
        },
        WorldPackageReleaseContentDescriptor{
            .package_id = kTemplatePackageId,
            .version = kTemplateVersion,
            .content_fingerprint = ComputeWorldPackageContentFingerprint(
                std::span<const u8>(template_content.data(), template_content.size())
            ),
            .content_size = template_content.size()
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

std::vector<WorldPackageContentBlob> MakeBlobs(
    const std::vector<u8>& foundation,
    const std::vector<u8>& template_content
) {
    return {
        WorldPackageContentBlob{
            .package_id = kFoundationPackageId,
            .version = kFoundationVersion,
            .bytes = std::span<const u8>(foundation.data(), foundation.size())
        },
        WorldPackageContentBlob{
            .package_id = kTemplatePackageId,
            .version = kTemplateVersion,
            .bytes = std::span<const u8>(template_content.data(), template_content.size())
        }
    };
}

// 两份默认成功的正式绑定：foundation 先、template 后。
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

WorldPackageGeneralRuntimeAddress MakeAddress(
    u64 world_id,
    u64 branch_id,
    u32 time_domain,
    u64 definition_version,
    u64 time_domain_version,
    u64 initial_time
) {
    WorldPackageGeneralRuntimeAddress address;
    address.world_id = world_id;
    address.branch_id = branch_id;
    address.time_domain = time_domain;
    address.definition_version = definition_version;
    address.time_domain_version = time_domain_version;
    address.initial_time = initial_time;
    return address;
}

ActionReceipt SubmitRule(
    WorldRuntime& runtime,
    RuleId rule_id,
    u64 request_id,
    WorldTime at_time
) {
    return runtime.SubmitAction(ActionRequest{
        .address = runtime.GetAddress(),
        .actor = PersistentIdentity{1},
        .target = PersistentIdentity{1},
        .rule_id = rule_id,
        .request_id = request_id,
        .expected_revision = runtime.GetRevision(),
        .at_time = at_time
    });
}

i64 ReadPreviewField(const WorldRuntime& runtime) {
    const auto value = runtime.ReadField(PersistentIdentity{1}, kPreviewField);
    assert(value.has_value());
    return std::get<i64>(value->StorageValue());
}

// 供目录入口写入使用；文件命名与 CanonicalContentFileName 一致。
void WriteContentFile(
    const std::string& directory,
    u32 package_id,
    const SemVerVersionPOD& version,
    const std::vector<u8>& bytes
) {
    const std::filesystem::path path = std::filesystem::path(directory) /
        ("package-" + std::to_string(package_id) + "-" + std::to_string(version.major) +
         "." + std::to_string(version.minor) + "." + std::to_string(version.patch) + ".bin");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    assert(stream.is_open());
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    stream.flush();
    assert(stream.good());
}

// 建立正式运行时并写入初始字段，供提交行动测试使用。
void SetupEntityInRuntime(WorldRuntime& runtime) {
    assert(runtime.CreateEntity(
        PersistentIdentity{1},
        std::map<u32, PropertyValue>{{kPreviewField, PropertyValue(std::int64_t{10})}}
    ).Succeeded());
}

// WLP1 头部为 20 字节；header_fingerprint 用 FNV-1a 64 位覆盖
// magic(4) + schema_version(4) + entry_count(4)。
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

// 辅助：追加一个 WLP1 字段条目头（20 字节）与载荷到 out 尾部。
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
                    payload.data(), payload.size());
    }
}

// 辅助：把 i64 载荷封装为 8 字节。
[[nodiscard]] std::vector<u8> PayloadI64(i64 value) {
    std::vector<u8> payload(sizeof(i64), 0);
    std::memcpy(payload.data(), &value, sizeof(i64));
    return payload;
}

// 辅助：把 f64 载荷封装为 8 字节（位表示）。
[[nodiscard]] std::vector<u8> PayloadF64(f64 value) {
    std::vector<u8> payload(sizeof(f64), 0);
    std::memcpy(payload.data(), &value, sizeof(f64));
    return payload;
}

}  // namespace

// 测试 1：地址字段非法时返回 ADDRESS_INVALID，*output 保持未构造。
void TestGeneralRuntimeRequiresValidAddress() {
    std::cout << "[测试 1] 正式地址字段非法时拒绝交付..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto make_bindings = []() { return MakeRegisteringBindings(); };

    // world_id = 0
    {
        const auto address = MakeAddress(
            0, 5, 1, kDefinitionVersion, kTimeDomainVersion, 0);
        std::unique_ptr<WorldRuntime> output;
        std::string error;
        std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
            release,
            std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                make_bindings().data(), make_bindings().size()),
            &output,
            &diagnostics,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID);
        assert(output == nullptr);
        assert(!diagnostics.empty());
        assert(diagnostics.back().stage ==
               WorldPackagePreviewSessionStage::VALIDATION);
    }

    // branch_id = 0
    {
        const auto address = MakeAddress(
            5, 0, 1, kDefinitionVersion, kTimeDomainVersion, 0);
        std::unique_ptr<WorldRuntime> output;
        std::string error;
        std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
            release,
            std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                make_bindings().data(), make_bindings().size()),
            &output,
            &diagnostics,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID);
        assert(output == nullptr);
        assert(diagnostics.back().original_code ==
               ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID);
    }

    // time_domain_version = 0
    {
        const auto address = MakeAddress(
            5, 5, 1, kDefinitionVersion, 0, 0);
        std::unique_ptr<WorldRuntime> output;
        std::string error;
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
            release,
            std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                make_bindings().data(), make_bindings().size()),
            &output,
            nullptr,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID);
        assert(output == nullptr);
    }
}

// 测试 2：binding 的包 id 不在发布描述里时返回 DOCUMENT_REJECTED。
void TestGeneralRuntimeRejectsMismatchedBindings() {
    std::cout << "[测试 2] 绑定与发布描述不匹配时拒绝交付..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto address = MakeAddress(
        2100, 5, 1, kDefinitionVersion, kTimeDomainVersion, 0);

    // 使用不在发布描述里的包 id。
    std::vector<WorldPackageGeneralRuntimeBinding> bindings;
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = 4099;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](
            WorldRuntime&,
            const WorldPackageLoadedContent&,
            std::string*
        ) -> ErrorCode { return ErrorCode::SUCCESS; };
        bindings.push_back(binding);
    }
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](
            WorldRuntime&,
            const WorldPackageLoadedContent&,
            std::string*
        ) -> ErrorCode { return ErrorCode::SUCCESS; };
        bindings.push_back(binding);
    }

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    assert(diagnostics.back().package_id == 4099);
    assert(diagnostics.back().stage ==
           WorldPackagePreviewSessionStage::VALIDATION);
}

// 测试 3：成功路径下交付的正式运行时元数据与宿主地址一致，修订为 0。
void TestGeneralRuntimeBuildsEmptyFormalWorld() {
    std::cout << "[测试 3] 成功路径下交付空正式世界..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto address = MakeAddress(
        3100, 7, 42, kDefinitionVersion, kTimeDomainVersion, 5);
    std::vector<WorldPackageGeneralRuntimeBinding> bindings = MakeRegisteringBindings();

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert((output->GetAddress() ==
            WorldAddress{.world_id = 3100, .branch_id = 7}));
    assert(static_cast<u32>(output->GetTimeDomain()) == 42);
    assert(static_cast<u64>(output->GetDefinitionVersion()) == kDefinitionVersion);
    assert(static_cast<u64>(output->GetTimeDomainVersion()) == kTimeDomainVersion);
    assert(output->GetRevision() == 0);
}

// 测试 4：即便输入绑定顺序颠倒，回调仍按发布描述里的锁定顺序执行。
void TestGeneralRuntimeBindsInLockOrder() {
    std::cout << "[测试 4] 按发布描述里的锁定顺序执行绑定..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto address = MakeAddress(
        4100, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);

    std::vector<u32> call_order;
    // 输入绑定顺序颠倒：template 在前，foundation 在后。发布描述的锁定顺序里
    // FOUNDATION 先，本工厂必须以发布描述顺序调用回调。
    std::vector<WorldPackageGeneralRuntimeBinding> bindings;
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        const u32 bound_package_id = binding.package_id;
        binding.binder = [&call_order, bound_package_id](
            WorldRuntime& runtime,
            const WorldPackageLoadedContent& content,
            std::string*
        ) -> ErrorCode {
            call_order.push_back(bound_package_id);
            RegisterTemplateRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        bindings.push_back(binding);
    }
    {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        const u32 bound_package_id = binding.package_id;
        binding.binder = [&call_order, bound_package_id](
            WorldRuntime& runtime,
            const WorldPackageLoadedContent& content,
            std::string*
        ) -> ErrorCode {
            call_order.push_back(bound_package_id);
            RegisterFoundationRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        bindings.push_back(binding);
    }

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(call_order.size() == 2);
    assert(call_order[0] == kFoundationPackageId);
    assert(call_order[1] == kTemplatePackageId);
    assert(output != nullptr);
}

// 测试 5：内容指纹不匹配时返回 CONTENT_REJECTED，*output 保持未构造。
void TestGeneralRuntimeContentLoadingRejectsTamperedContent() {
    std::cout << "[测试 5] 内容指纹不匹配时拒绝交付..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const auto address = MakeAddress(
        5100, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);

    // 篡改 template 内容字节（同长度，但指纹不同）。
    std::vector<u8> tampered = template_content;
    tampered[0] = 0xEE;
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(foundation, tampered);

    std::vector<WorldPackageGeneralRuntimeBinding> bindings = MakeRegisteringBindings();
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    assert(diagnostics.back().stage ==
           WorldPackagePreviewSessionStage::CONTENT_LOADING);
    assert(diagnostics.back().original_code ==
           ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED);
}

// 测试 6：第二个 binder 返回错误时保留失败诊断、不交付候选运行时。
void TestGeneralRuntimeBinderFailurePreservesNoDelivery() {
    std::cout << "[测试 6] 绑定失败不交付候选运行时..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto address = MakeAddress(
        6100, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);

    std::vector<WorldPackageGeneralRuntimeBinding> bindings = MakeRegisteringBindings();
    bindings[1].binder = [](
        WorldRuntime&,
        const WorldPackageLoadedContent&,
        std::string* out
    ) -> ErrorCode {
        if (out != nullptr) *out = "模板包资产未注册";
        return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID;
    };

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    assert(diagnostics.back().package_id == kTemplatePackageId);
    assert(diagnostics.back().stage == WorldPackagePreviewSessionStage::BINDING);
    assert(diagnostics.back().original_code ==
           ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID);
    assert(diagnostics.back().message == "模板包资产未注册");
    assert(error == "模板包资产未注册");
}

// 测试 7：binder 抛异常时转为绑定失败，不交付候选运行时。
void TestGeneralRuntimeBinderExceptionPropagatesAsFailure() {
    std::cout << "[测试 7] 绑定回调异常传播为绑定失败..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto address = MakeAddress(
        7100, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);

    std::vector<WorldPackageGeneralRuntimeBinding> bindings = MakeRegisteringBindings();
    bindings[0].binder = [](
        WorldRuntime&,
        const WorldPackageLoadedContent&,
        std::string*
    ) -> ErrorCode {
        throw std::logic_error("绑定闭包内部状态损坏");
    };

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    assert(diagnostics.back().package_id == kFoundationPackageId);
    assert(diagnostics.back().stage == WorldPackagePreviewSessionStage::BINDING);
    assert(diagnostics.back().original_code ==
           ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED);
    assert(diagnostics.back().message == "绑定闭包内部状态损坏");
    assert(error == "绑定闭包内部状态损坏");
}

// 测试 8：绑定写入的正式运行时可执行行动，修订推进。
void TestGeneralRuntimeRegistersRulesIntoFormalWorld() {
    std::cout << "[测试 8] 正式绑定后可执行行动..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const auto address = MakeAddress(
        8100, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);

    // 使用自定义 binder：先写入初始实体，再注册规则。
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
            SetupEntityInRuntime(runtime);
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

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            bindings.data(), bindings.size()),
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert(ReadPreviewField(*output) == 10);
    assert(SubmitRule(*output, kFoundationRule, 1, 1).Succeeded());
    assert(ReadPreviewField(*output) == 10 + 16);
    assert(SubmitRule(*output, kTemplateRule, 2, 2).Succeeded());
    assert(ReadPreviewField(*output) == 10 + 16 + 80);
    assert(output->GetRevision() > 0);
}

// 测试 9：目录入口等价于内存入口；同时覆盖缺失文件、未声明文件、指纹不匹配。
void TestGeneralRuntimeLoadFromDirectoryPath() {
    std::cout << "[测试 9] 目录入口与三类拒绝..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const auto address = MakeAddress(
        9100, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);
    const auto make_bindings = []() { return MakeRegisteringBindings(); };

    const std::string directory = "worldloom_world_package_general_content";
    std::error_code remove_error;
    std::filesystem::remove_all(directory, remove_error);
    assert(std::filesystem::create_directory(directory));

    // 成功路径：两个包文件齐全。
    WriteContentFile(directory, kFoundationPackageId, kFoundationVersion, foundation);
    WriteContentFile(directory, kTemplatePackageId, kTemplateVersion, template_content);
    {
        std::unique_ptr<WorldRuntime> output;
        std::string error;
        std::vector<WorldPackageGeneralRuntimeBinding> bindings = make_bindings();
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectory(
            release,
            std::filesystem::path(directory),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                bindings.data(), bindings.size()),
            &output,
            nullptr,
            &error
        ) == ErrorCode::SUCCESS);
        assert(output != nullptr);
        assert((output->GetAddress() ==
                WorldAddress{.world_id = 9100, .branch_id = 1}));
    }

    // 指纹不匹配：改写 template 文件字节，大小不变。
    {
        std::vector<u8> tampered = template_content;
        tampered[1] = 0xFF;
        WriteContentFile(directory, kTemplatePackageId, kTemplateVersion, tampered);
        std::unique_ptr<WorldRuntime> output;
        std::string error;
        std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
        std::vector<WorldPackageGeneralRuntimeBinding> bindings = make_bindings();
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectory(
            release,
            std::filesystem::path(directory),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                bindings.data(), bindings.size()),
            &output,
            &diagnostics,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED);
        assert(output == nullptr);
        assert(!diagnostics.empty());
        assert(diagnostics.back().stage ==
               WorldPackagePreviewSessionStage::CONTENT_LOADING);
    }

    // 缺失文件：删除 foundation 文件。
    {
        std::vector<u8> restored = template_content;
        WriteContentFile(directory, kTemplatePackageId, kTemplateVersion, restored);
        const std::filesystem::path missing = std::filesystem::path(directory) /
            ("package-" + std::to_string(kFoundationPackageId) + "-1.0.0.bin");
        std::error_code remove_file_error;
        std::filesystem::remove(missing, remove_file_error);
        assert(!std::filesystem::exists(missing));

        std::unique_ptr<WorldRuntime> output;
        std::string error;
        std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
        std::vector<WorldPackageGeneralRuntimeBinding> bindings = make_bindings();
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectory(
            release,
            std::filesystem::path(directory),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                bindings.data(), bindings.size()),
            &output,
            &diagnostics,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED);
        assert(output == nullptr);
        assert(!diagnostics.empty());
        assert(diagnostics.back().stage ==
               WorldPackagePreviewSessionStage::CONTENT_LOADING);
    }

    // 未声明文件：目录里多一个未出现在发布描述里的包。
    {
        WriteContentFile(directory, kFoundationPackageId, kFoundationVersion, foundation);
        WriteContentFile(directory, kTemplatePackageId, kTemplateVersion, template_content);
        const std::vector<u8> undeclared = {0xAA, 0xBB};
        WriteContentFile(directory, 9999, SemVerVersionPOD{1, 0, 0}, undeclared);

        std::unique_ptr<WorldRuntime> output;
        std::string error;
        std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
        std::vector<WorldPackageGeneralRuntimeBinding> bindings = make_bindings();
        assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectory(
            release,
            std::filesystem::path(directory),
            address,
            std::span<const WorldPackageGeneralRuntimeBinding>(
                bindings.data(), bindings.size()),
            &output,
            &diagnostics,
            &error
        ) == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED);
        assert(output == nullptr);
        assert(!diagnostics.empty());
        assert(diagnostics.back().stage ==
               WorldPackagePreviewSessionStage::CONTENT_LOADING);
    }

    std::error_code cleanup_error;
    std::filesystem::remove_all(directory, cleanup_error);
}

// 测试 10：预览会话与通用包运行时独立；正式运行时上的行动不影响预览会话。
void TestGeneralRuntimeIndependentFromPreviewSession() {
    std::cout << "[测试 10] 正式运行时与预览会话独立..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const auto make_blobs = [&]() { return MakeBlobs(foundation, template_content); };

    // 正式世界供预览工厂复制。
    WorldRuntime formal_seed(WorldAddress{.world_id = 10200, .branch_id = 1},
                             1, 0, kDefinitionVersion, kTimeDomainVersion);
    SetupEntityInRuntime(formal_seed);
    const Revision formal_seed_revision = formal_seed.GetRevision();

    // 预览会话：走既有 DS3-PACK-07 边界。
    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()));
    checkpoint.scenario_seed = 42;
    checkpoint.world_id = 10200;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 1;
    checkpoint.definition_version = kDefinitionVersion;
    checkpoint.time_domain_version = kTimeDomainVersion;
    checkpoint.preview_revision = 3;
    checkpoint.phase = WorldPackagePreviewPhase::LOCKED;
    checkpoint.retained_query_ids = {kPreviewField};

    std::vector<WorldPackagePreviewSessionBinding> preview_bindings;
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](
            WorldRuntime& runtime,
            const WorldPackagePreviewContentLease& lease,
            WorldPackagePreviewResourceScope&,
            std::string*
        ) -> ErrorCode {
            RegisterFoundationRule(runtime, *lease);
            return ErrorCode::SUCCESS;
        };
        preview_bindings.push_back(binding);
    }
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](
            WorldRuntime& runtime,
            const WorldPackagePreviewContentLease& lease,
            WorldPackagePreviewResourceScope&,
            std::string*
        ) -> ErrorCode {
            RegisterTemplateRule(runtime, *lease);
            return ErrorCode::SUCCESS;
        };
        preview_bindings.push_back(binding);
    }

    std::vector<WorldPackageContentBlob> preview_blobs = make_blobs();
    std::unique_ptr<WorldPackagePreviewSession> preview_session;
    std::string error;
    assert(WorldPackagePreviewSessionFactory::CreateWithReleaseContent(
        checkpoint, checkpoint.lock_fingerprint, release,
        std::span<const WorldPackageContentBlob>(
            preview_blobs.data(), preview_blobs.size()),
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackagePreviewSessionBinding>(
            preview_bindings.data(), preview_bindings.size()),
        formal_seed, &preview_session, &error
    ) == ErrorCode::SUCCESS);
    assert(preview_session != nullptr);
    const auto preview_lease = preview_session->AcquireRuntime();
    assert(static_cast<bool>(preview_lease));

    // 通用包运行时：与预览会话走同一份发布描述，但用不同地址。
    const auto address = MakeAddress(
        10300, 3, 1, kDefinitionVersion, kTimeDomainVersion, 0);
    std::vector<WorldPackageContentBlob> general_blobs = make_blobs();
    std::vector<WorldPackageGeneralRuntimeBinding> general_bindings;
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
            SetupEntityInRuntime(runtime);
            RegisterFoundationRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        general_bindings.push_back(binding);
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
        general_bindings.push_back(binding);
    }
    std::unique_ptr<WorldRuntime> general_runtime;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        release,
        std::span<const WorldPackageContentBlob>(
            general_blobs.data(), general_blobs.size()),
        address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            general_bindings.data(), general_bindings.size()),
        &general_runtime,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(general_runtime != nullptr);

    // 两个运行时的地址不同。
    assert((general_runtime->GetAddress() != preview_lease.Runtime().GetAddress()));
    assert((general_runtime->GetAddress() ==
            WorldAddress{.world_id = 10300, .branch_id = 3}));
    assert((preview_lease.Runtime().GetAddress() ==
            WorldAddress{.world_id = 10200, .branch_id = 9}));

    // 在正式运行时上执行行动，预览分支和正式种子世界都不受影响。
    assert(ReadPreviewField(*general_runtime) == 10);
    assert(SubmitRule(*general_runtime, kFoundationRule, 1, 1).Succeeded());
    assert(ReadPreviewField(*general_runtime) == 10 + 16);
    assert(general_runtime->GetRevision() > 0);

    assert(ReadPreviewField(preview_lease.Runtime()) == 10);
    assert(ReadPreviewField(formal_seed) == 10);
    assert(formal_seed.GetRevision() == formal_seed_revision);
}

// ---- DS3-PACK-20：场景配方加载测试 ----

// 场景加载辅助：构造一个成功的发布描述 + 内容 blob + 绑定集合。
// foundation_content / template_content 是场景配方测试用的 WLP1 字节；
// 场景配方测试不依赖任何 binder 写入规则，因此绑定回调只做成功返回。
struct SceneTestFixture {
    std::vector<u8> foundation_content;
    std::vector<u8> template_content;
    WorldPackageReleaseDocument release;
    std::vector<WorldPackageContentBlob> blobs;
    std::vector<WorldPackageGeneralRuntimeBinding> bindings;
    WorldPackageGeneralRuntimeAddress address;
};

SceneTestFixture MakeSceneTestFixture(
    const std::vector<u8>& foundation_input,
    const std::vector<u8>& template_input
) {
    SceneTestFixture fixture;
    // 用局部副本作为唯一权威：descriptors 与 blobs 都从它派生。
    fixture.foundation_content = foundation_input;
    fixture.template_content = template_input;
    fixture.release = BuildReleaseDocument(
        MakeLockEntries(),
        fixture.foundation_content,
        fixture.template_content,
        nullptr
    );
    fixture.blobs = MakeBlobs(fixture.foundation_content, fixture.template_content);

    const auto SuccessBinder = [](
        WorldRuntime&,
        const WorldPackageLoadedContent&,
        std::string*
    ) -> ErrorCode {
        return ErrorCode::SUCCESS;
    };
    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    for (const WorldPackageLockEntry& entry : lock_entries) {
        WorldPackageGeneralRuntimeBinding binding;
        binding.package_id = entry.package_id;
        binding.version = entry.version;
        binding.definition_version = entry.definition_version;
        binding.time_domain_version = entry.time_domain_version;
        binding.binder = SuccessBinder;
        fixture.bindings.push_back(binding);
    }
    fixture.address = MakeAddress(
        20001, 1, 1, kDefinitionVersion, kTimeDomainVersion, 0);
    return fixture;
}

// 测试 11：scene_recipe 为 nullptr 时行为等同既有 CreateWithReleaseContent
// （空运行时，无初始实体），保持向后兼容。
void TestSceneLoadingNullRecipeMatchesLegacy() {
    std::cout << "[测试 11] scene_recipe=nullptr 时行为等同既有入口..." << std::endl;
    // 用普通 MakeFoundationContent / MakeTemplateContent 的原始字节即可，
    // 因为它们不是合法 WLP1 但 CreateWithReleaseContentAndScene 在 scene_recipe
    // == nullptr 时会跳过 SCENE_LOADING 阶段。
    const SceneTestFixture fixture = MakeSceneTestFixture(
        MakeFoundationContent(), MakeTemplateContent());
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        nullptr,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert(output->GetRevision() == 0);
    assert(output->Snapshot().entities.empty());
    std::cout << "  -> 空配方路径与既有入口一致。" << std::endl;
}

// 测试 12：scene_recipe 非空但 entities 为空时行为同样等同既有入口。
void TestSceneLoadingEmptyEntitiesMatchesLegacy() {
    std::cout << "[测试 12] 空实体配方行为等同既有入口..." << std::endl;
    const SceneTestFixture fixture = MakeSceneTestFixture(
        MakeFoundationContent(), MakeTemplateContent());
    WorldPackageSceneRecipe recipe;
    recipe.scenario_seed = 42;
    // entities 为空
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert(output->GetRevision() == 0);
    assert(output->Snapshot().entities.empty());
    std::cout << "  -> 空实体路径保持向后兼容。" << std::endl;
}

// 测试 13：单个实体 + 单个 INTEGER 字段，正确写入运行时。
void TestSceneLoadingSingleEntityWithIntegerField() {
    std::cout << "[测试 13] 单实体单 INTEGER 字段..." << std::endl;
    constexpr u32 kFieldId = 102;
    // WLP1：foundation 包，一个 INTEGER 字段 102 = -123456。
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, kFieldId, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(-123456), false, 0);
    // template 包空条目集。
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 7, .field_ids = {kFieldId}});

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    const WorldSnapshot snap = output->Snapshot();
    assert(snap.entities.size() == 1);
    const EntityState& entity = snap.entities.begin()->second;
    assert(entity.identity.value == 7);
    assert(entity.fields.size() == 1);
    const PropertyValue& value = entity.fields.at(kFieldId);
    assert(value.Kind() == PropertyValueKind::SIGNED_INTEGER);
    assert(std::get<i64>(value.StorageValue()) == -123456);
    std::cout << "  -> 单字段写入正确。" << std::endl;
}

// 测试 14：五种 kind（INTEGER / REAL / BOOLEAN / STRING / ENUM）在同一实体上
// 全部映射到 PropertyValue 并写入运行时。
void TestSceneLoadingAllSupportedKinds() {
    std::cout << "[测试 14] 五种 kind 全覆盖..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(5);
    AppendWLP1Entry(foundation, 101, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(-7), false, 0);
    AppendWLP1Entry(foundation, 102, WorldPackageFieldValueKind::REAL,
                    PayloadF64(3.14), false, 0);
    AppendWLP1Entry(foundation, 103, WorldPackageFieldValueKind::BOOLEAN,
                    PayloadI64(1), false, 0);
    AppendWLP1Entry(foundation, 104, WorldPackageFieldValueKind::STRING,
                    std::vector<u8>{'W', 'o', 'r', 'l', 'd', 'L', 'o', 'o', 'm'}, false, 0);
    AppendWLP1Entry(foundation, 105, WorldPackageFieldValueKind::ENUM,
                    PayloadI64(42), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(WorldPackageSceneEntitySpec{
        .entity_id = 11,
        .field_ids = {101, 102, 103, 104, 105}
    });

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    const WorldSnapshot snap = output->Snapshot();
    assert(snap.HasEntity(PersistentIdentity{11}));
    assert(snap.ReadField(PersistentIdentity{11}, 101)->Kind() ==
           PropertyValueKind::SIGNED_INTEGER);
    assert(std::get<i64>(
        snap.ReadField(PersistentIdentity{11}, 101)->StorageValue()) == -7);
    assert(snap.ReadField(PersistentIdentity{11}, 102)->Kind() ==
           PropertyValueKind::REAL);
    assert(std::get<f64>(
        snap.ReadField(PersistentIdentity{11}, 102)->StorageValue()) == 3.14);
    assert(snap.ReadField(PersistentIdentity{11}, 103)->Kind() ==
           PropertyValueKind::BOOLEAN);
    assert(std::get<bool>(
        snap.ReadField(PersistentIdentity{11}, 103)->StorageValue()) == true);
    assert(snap.ReadField(PersistentIdentity{11}, 104)->Kind() ==
           PropertyValueKind::TEXT);
    assert(std::get<std::string>(
        snap.ReadField(PersistentIdentity{11}, 104)->StorageValue()) == "WorldLoom");
    assert(snap.ReadField(PersistentIdentity{11}, 105)->Kind() ==
           PropertyValueKind::SIGNED_INTEGER);
    assert(std::get<i64>(
        snap.ReadField(PersistentIdentity{11}, 105)->StorageValue()) == 42);
    std::cout << "  -> 五种 kind 全部正确映射。" << std::endl;
}

// 测试 15：三实体两字段，全部写入运行时。
void TestSceneLoadingMultiEntityMultipleFields() {
    std::cout << "[测试 15] 三实体两字段..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(2);
    AppendWLP1Entry(foundation, 201, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(1), false, 0);
    AppendWLP1Entry(foundation, 202, WorldPackageFieldValueKind::STRING,
                    std::vector<u8>{'a', 'b'}, false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    for (u64 id : {21, 22, 23}) {
        recipe.entities.push_back(
            WorldPackageSceneEntitySpec{.entity_id = id, .field_ids = {201, 202}});
    }
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert(output->Snapshot().entities.size() == 3);
    assert(output->Snapshot().HasEntity(PersistentIdentity{21}));
    assert(output->Snapshot().HasEntity(PersistentIdentity{22}));
    assert(output->Snapshot().HasEntity(PersistentIdentity{23}));
    std::cout << "  -> 三实体全部写入。" << std::endl;
}

// 测试 16：entity_id == 0 时由 CreateEntity 自动分配，且不同实体身份不同。
void TestSceneLoadingAutoAssignsIdentity() {
    std::cout << "[测试 16] entity_id=0 时自动分配身份..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 301, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(5), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 0, .field_ids = {301}});
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 0, .field_ids = {301}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    const WorldSnapshot snap = output->Snapshot();
    assert(snap.entities.size() == 2);
    u64 first_id = snap.entities.begin()->first.value;
    u64 second_id = std::next(snap.entities.begin())->first.value;
    assert(first_id != 0);
    assert(second_id != 0);
    assert(first_id != second_id);
    std::cout << "  -> 自动分配身份不重复。" << std::endl;
}

// 测试 17：超过 kWorldPackageMaxSceneEntities 时返回 CAPACITY_EXCEEDED。
void TestSceneLoadingRejectsEntityCapacityExceeded() {
    std::cout << "[测试 17] 实体容量超限拒绝..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 401, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(1), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    for (u64 id = 1; id <= kWorldPackageMaxSceneEntities + 1; ++id) {
        recipe.entities.push_back(
            WorldPackageSceneEntitySpec{.entity_id = id, .field_ids = {401}});
    }
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_CAPACITY_EXCEEDED);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    assert(diagnostics.back().stage ==
           WorldPackagePreviewSessionStage::SCENE_LOADING);
    std::cout << "  -> 超容量拒绝并写入 SCENE_LOADING 诊断。" << std::endl;
}

// 测试 18：entity_id 重复时返回 DUPLICATE，output 保持未构造。
void TestSceneLoadingRejectsDuplicateEntityId() {
    std::cout << "[测试 18] 重复实体标识拒绝..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 501, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(1), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 42, .field_ids = {501}});
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 42, .field_ids = {501}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_DUPLICATE);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    assert(diagnostics.back().stage ==
           WorldPackagePreviewSessionStage::SCENE_LOADING);
    std::cout << "  -> 重复实体拒绝。" << std::endl;
}

// 测试 19：配方引用快照池中不存在的 field_id 时返回 FIELD_MISSING。
void TestSceneLoadingRejectsMissingField() {
    std::cout << "[测试 19] 缺失字段拒绝..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 601, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(1), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 61, .field_ids = {9999}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_MISSING);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    std::cout << "  -> 缺失字段拒绝。" << std::endl;
}

// 测试 20：配方引用 BYTES 字段时返回 TYPE_UNSUPPORTED（PropertyValue 不支持
// 不透明字节）。
void TestSceneLoadingRejectsBytesField() {
    std::cout << "[测试 20] BYTES 字段拒绝..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 701, WorldPackageFieldValueKind::BYTES,
                    std::vector<u8>{0xDE, 0xAD, 0xBE, 0xEF}, false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 71, .field_ids = {701}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_TYPE_UNSUPPORTED);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    std::cout << "  -> BYTES 字段类型拒绝。" << std::endl;
}

// 测试 21：field_id 超 u32 范围时返回 ID_OUT_OF_RANGE。
void TestSceneLoadingRejectsFieldIdOutOfRange() {
    std::cout << "[测试 21] 字段标识超 u32 范围拒绝..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 701, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(1), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    // 0x100000001 超 u32 上限
    recipe.entities.push_back(WorldPackageSceneEntitySpec{
        .entity_id = 81,
        .field_ids = {static_cast<u64>(0x100000001ull)}
    });
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        &diagnostics,
        &error
    ) == ErrorCode::ERR_WORLD_PACKAGE_SCENE_FIELD_ID_OUT_OF_RANGE);
    assert(output == nullptr);
    assert(!diagnostics.empty());
    std::cout << "  -> 超范围字段拒绝。" << std::endl;
}

// 测试 22：field_content_index 副産品生成。宿主构造 manifest（含 field_sources
// 声明 field_id=801），工厂在 SCENE_LOADING 阶段调 BuildFieldContentIndex
// 生成真实索引；断言条目命中快照（has_value == true），且不写入运行时。
void TestSceneLoadingProducesFieldContentIndex() {
    std::cout << "[测试 22] field_content_index 副産品生成..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 801, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(7), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 900, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);

    // 构造 foundation 包的 manifest：声明 field_id=801 来自 source_id=1。
    WorldPackageManifest foundation_manifest;
    foundation_manifest.package_id = kFoundationPackageId;
    foundation_manifest.version = kFoundationVersion;
    foundation_manifest.role = WorldPackageRole::FOUNDATION;
    foundation_manifest.definition_version = kDefinitionVersion;
    foundation_manifest.time_domain_version = kTimeDomainVersion;
    foundation_manifest.source_count = 1;
    foundation_manifest.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1,
        .provider_package_id = 0,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 1,
        .declaration_fingerprint = 1
    };
    foundation_manifest.field_source_count = 1;
    foundation_manifest.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 801,
        .source_id = 1,
        .field_declaration_fingerprint = 1
    };
    // 构造 template 包的 manifest：不声明任何字段来源。
    WorldPackageManifest template_manifest;
    template_manifest.package_id = kTemplatePackageId;
    template_manifest.version = kTemplateVersion;
    template_manifest.role = WorldPackageRole::WORLD_TEMPLATE;
    template_manifest.definition_version = kDefinitionVersion;
    template_manifest.time_domain_version = kTimeDomainVersion;
    template_manifest.field_source_count = 0;

    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 81, .field_ids = {801}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    WorldPackageFieldContentIndex index_out;
    std::vector<WorldPackageManifest> manifests{foundation_manifest, template_manifest};
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release,
        std::span<const WorldPackageContentBlob>(
            fixture.blobs.data(), fixture.blobs.size()),
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        nullptr,
        &error,
        &index_out,
        std::span<const WorldPackageManifest>(
            manifests.data(), manifests.size())
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    // 索引有 1 条条目（仅 foundation 声明字段来源）。
    assert(index_out.entries.size() == 1);
    const WorldPackageFieldContentIndexEntry& entry = index_out.entries[0];
    assert(entry.has_value == true);
    assert(entry.field_id == 801);
    assert(entry.package_id == kFoundationPackageId);
    assert(entry.package_version == kFoundationVersion);
    assert(entry.source_id == 1);
    assert(entry.content_fingerprint ==
           fixture.release.entries[0].content_fingerprint);
    // 快照命中：INTEGER 值 7 复制进 entry.value。
    assert(entry.value.kind == WorldPackageFieldValueKind::INTEGER);
    assert(entry.value.value_i64 == 7);
    // 索引副産品不写入运行时。
    assert(output->Snapshot().entities.size() == 1);
    std::cout << "  -> 副産品索引生成成功，运行时独立。" << std::endl;
}

// 两包同字段：索引各保留自己的内容值，实体只采用锁定顺序最后的值。
void TestSceneLoadingKeepsPerPackageFieldValues() {
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 1101, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(7), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 1101, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(9), false, 0);
    SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageManifest foundation_manifest;
    foundation_manifest.package_id = kFoundationPackageId;
    foundation_manifest.version = kFoundationVersion;
    foundation_manifest.role = WorldPackageRole::FOUNDATION;
    foundation_manifest.definition_version = kDefinitionVersion;
    foundation_manifest.time_domain_version = kTimeDomainVersion;
    foundation_manifest.source_count = 1;
    foundation_manifest.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1, .provider_package_id = 0,
        .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 1, .declaration_fingerprint = 1};
    foundation_manifest.field_source_count = 1;
    foundation_manifest.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 1101, .source_id = 1, .field_declaration_fingerprint = 1};
    WorldPackageManifest template_manifest = foundation_manifest;
    template_manifest.package_id = kTemplatePackageId;
    template_manifest.version = kTemplateVersion;
    template_manifest.role = WorldPackageRole::WORLD_TEMPLATE;
    template_manifest.source_descriptors[0].source_id = 2;
    template_manifest.field_sources[0].source_id = 2;
    template_manifest.dependency_count = 1;
    template_manifest.dependencies[0] = WorldPackageDependency{
        .package_id = kFoundationPackageId,
        .constraint = ConstraintOp::OP_CARET,
        .version = kFoundationVersion};
    std::vector<WorldPackageManifest> manifests{
        foundation_manifest, template_manifest};
    WorldPackageLockResolver resolver;
    assert(resolver.AddManifest(template_manifest) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation_manifest) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock_entries;
    assert(resolver.Resolve(&lock_entries) == ErrorCode::SUCCESS);
    fixture.release = BuildReleaseDocument(
        lock_entries, fixture.foundation_content, fixture.template_content, nullptr);

    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(WorldPackageSceneEntitySpec{
        .entity_id = 111, .field_ids = {1101}});
    WorldPackageFieldContentIndex index;
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release, fixture.blobs, fixture.address, fixture.bindings,
        &recipe, &output, nullptr, &error, &index, manifests) ==
        ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert(std::get<i64>(output->Snapshot().ReadField(
        PersistentIdentity{111}, 1101)->StorageValue()) == 9);
    assert(index.entries.size() == 2);
    assert(index.entries[0].declaring_package_id == kFoundationPackageId);
    assert(index.entries[0].package_id == kFoundationPackageId);
    assert(index.entries[0].has_value);
    assert(index.entries[0].value.value_i64 == 7);
    assert(index.entries[1].declaring_package_id == kTemplatePackageId);
    assert(index.entries[1].package_id == kTemplatePackageId);
    assert(index.entries[1].has_value);
    assert(index.entries[1].value.value_i64 == 9);
    std::vector<WorldPackageFieldSourceExplanation> explained;
    const u64 lock_fingerprint = ComputeWorldPackageLockFingerprint(lock_entries);
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock_entries, lock_fingerprint, 1101, &explained,
        &error, nullptr, nullptr, &index) == ErrorCode::SUCCESS);
    assert(explained.size() == 2);
    assert(explained[0].has_value && explained[0].value.value_i64 == 7);
    assert(explained[1].has_value && explained[1].value.value_i64 == 9);
    assert(!explained[0].selected && explained[1].selected);

    // 后包提供值 9 却未声明来源时，不能把它解释成基础包的值 7。
    WorldPackageManifest template_without_binding = template_manifest;
    template_without_binding.field_source_count = 0;
    const std::vector<WorldPackageManifest> incomplete_manifests{
        foundation_manifest, template_without_binding};
    WorldPackageLockResolver incomplete_resolver;
    assert(incomplete_resolver.AddManifest(template_without_binding) ==
           ErrorCode::SUCCESS);
    assert(incomplete_resolver.AddManifest(foundation_manifest) ==
           ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> incomplete_lock;
    assert(incomplete_resolver.Resolve(&incomplete_lock) == ErrorCode::SUCCESS);
    const WorldPackageReleaseDocument incomplete_release = BuildReleaseDocument(
        incomplete_lock, fixture.foundation_content, fixture.template_content, nullptr);
    WorldPackageFieldContentIndex rejected_index;
    rejected_index.entries.push_back(WorldPackageFieldContentIndexEntry{
        .field_id = 999, .value = {}});
    std::unique_ptr<WorldRuntime> rejected_output;
    std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        incomplete_release, fixture.blobs, fixture.address, fixture.bindings,
        &recipe, &rejected_output, &diagnostics, &error,
        &rejected_index, incomplete_manifests) ==
        ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID);
    assert(rejected_output == nullptr);
    assert(rejected_index.entries.size() == 1 &&
           rejected_index.entries[0].field_id == 999);
    assert(!diagnostics.empty() &&
           diagnostics.back().stage == WorldPackagePreviewSessionStage::SCENE_LOADING);

    // 后包只声明但未提供该字段时，下层值 7 仍是可解释的实际贡献。
    std::vector<u8> placeholder = BuildWLP1Header(1);
    AppendWLP1Entry(placeholder, 1200, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    SceneTestFixture lower_fixture = MakeSceneTestFixture(foundation, placeholder);
    lower_fixture.release = BuildReleaseDocument(
        lock_entries, lower_fixture.foundation_content,
        lower_fixture.template_content, nullptr);
    WorldPackageFieldContentIndex lower_index;
    std::unique_ptr<WorldRuntime> lower_output;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        lower_fixture.release, lower_fixture.blobs, lower_fixture.address,
        lower_fixture.bindings, &recipe, &lower_output, nullptr, &error,
        &lower_index, manifests) == ErrorCode::SUCCESS);
    assert(lower_output != nullptr);
    assert(std::get<i64>(lower_output->Snapshot().ReadField(
        PersistentIdentity{111}, 1101)->StorageValue()) == 7);
    assert(lower_index.entries.size() == 2);
    assert(lower_index.entries[0].has_value);
    assert(!lower_index.entries[1].has_value);
    assert(WorldPackageSourceExplainer::ExplainField(
        manifests, lock_entries, lock_fingerprint, 1101, &explained,
        &error, nullptr, nullptr, &lower_index) == ErrorCode::SUCCESS);
    assert(explained[0].selected && !explained[1].selected);
}

// 测试 23：目录入口带场景配方端到端。
void TestSceneLoadingDirectoryEntryPoint() {
    std::cout << "[测试 23] 目录入口带场景配方..." << std::endl;
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 901, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(99), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 902, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    // 把两个内容按 CanonicalContentFileName 写入临时目录。
    std::string directory = (std::filesystem::temp_directory_path() / "worldloom_scene_dir_test").string();
    std::error_code remove_err;
    std::filesystem::remove_all(directory, remove_err);
    std::filesystem::create_directories(directory);
    WriteContentFile(directory, kFoundationPackageId, kFoundationVersion,
                     fixture.foundation_content);
    WriteContentFile(directory, kTemplatePackageId, kTemplateVersion,
                     fixture.template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(
        WorldPackageSceneEntitySpec{.entity_id = 91, .field_ids = {901}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectoryAndScene(
        fixture.release,
        directory,
        fixture.address,
        std::span<const WorldPackageGeneralRuntimeBinding>(
            fixture.bindings.data(), fixture.bindings.size()),
        &recipe,
        &output,
        nullptr,
        &error
    ) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    const WorldSnapshot snap = output->Snapshot();
    assert(snap.entities.size() == 1);
    assert(snap.HasEntity(PersistentIdentity{91}));
    assert(std::get<i64>(
        snap.ReadField(PersistentIdentity{91}, 901)->StorageValue()) == 99);
    std::filesystem::remove_all(directory, remove_err);
    std::cout << "  -> 目录入口带场景配方成功。" << std::endl;
}

// NONE 是已声明但没有初始值，引用它不应向实体写入默认标量。
void TestSceneLoadingSkipsNoneField() {
    std::vector<u8> foundation = BuildWLP1Header(2);
    AppendWLP1Entry(foundation, 1001, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    AppendWLP1Entry(foundation, 1002, WorldPackageFieldValueKind::INTEGER,
                    PayloadI64(12), false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 1003, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(WorldPackageSceneEntitySpec{
        .entity_id = 101, .field_ids = {1001, 1002}});

    std::unique_ptr<WorldRuntime> output;
    std::string error;
    const ErrorCode result = WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release, fixture.blobs, fixture.address, fixture.bindings,
        &recipe, &output, nullptr, &error);
    if (result != ErrorCode::SUCCESS) std::cerr << error << std::endl;
    assert(result == ErrorCode::SUCCESS);
    assert(output != nullptr);
    const WorldSnapshot snapshot = output->Snapshot();
    assert(!snapshot.ReadField(PersistentIdentity{101}, 1001).has_value());
    assert(std::get<i64>(snapshot.ReadField(
        PersistentIdentity{101}, 1002)->StorageValue()) == 12);
}

// 空配方成功交付时，输出索引不能保留调用者上一轮的条目。
void TestSceneLoadingEmptyRecipeClearsIndex() {
    const SceneTestFixture fixture = MakeSceneTestFixture(
        MakeFoundationContent(), MakeTemplateContent());
    WorldPackageSceneRecipe recipe;
    WorldPackageFieldContentIndex index_out;
    index_out.entries.push_back(WorldPackageFieldContentIndexEntry{
        .field_id = 1234, .value = {}});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release, fixture.blobs, fixture.address, fixture.bindings,
        &recipe, &output, nullptr, &error, &index_out) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    assert(index_out.entries.empty());
}

// 配方顺序可以先自动身份、后显式身份；显式 1 必须留给声明者。
void TestSceneLoadingReservesExplicitIdentityBeforeAutoAssignment() {
    std::vector<u8> foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 1004, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    std::vector<u8> template_content = BuildWLP1Header(1);
    AppendWLP1Entry(template_content, 1005, WorldPackageFieldValueKind::NONE,
                    {}, false, 0);
    const SceneTestFixture fixture = MakeSceneTestFixture(
        foundation, template_content);
    WorldPackageSceneRecipe recipe;
    recipe.entities.push_back(WorldPackageSceneEntitySpec{.entity_id = 0});
    recipe.entities.push_back(WorldPackageSceneEntitySpec{.entity_id = 1});
    std::unique_ptr<WorldRuntime> output;
    std::string error;
    assert(WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release, fixture.blobs, fixture.address, fixture.bindings,
        &recipe, &output, nullptr, &error) == ErrorCode::SUCCESS);
    assert(output != nullptr);
    const WorldSnapshot snapshot = output->Snapshot();
    assert(snapshot.entities.size() == 2);
    assert(snapshot.HasEntity(PersistentIdentity{1}));
    assert(snapshot.HasEntity(PersistentIdentity{2}));
}

namespace {

// 四个公开入口的结果记录用于比较修改前后；不序列化任何新产品格式。
std::ofstream pipeline_report;
usize pipeline_case_count = 0;

std::string HexBytes(std::span<const u8> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (u8 byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15]);
    }
    return result;
}
std::string HexText(const std::string& text) {
    return HexBytes({reinterpret_cast<const u8*>(text.data()), text.size()});
}
std::vector<u8> CheckpointBytes(const WorldRuntime& runtime) {
    std::vector<u8> bytes;
    assert(WorldCheckpointCodec::Encode(runtime.ExportCheckpoint(), &bytes) ==
           ErrorCode::SUCCESS);
    return bytes;
}
std::string IndexSignature(const WorldPackageFieldContentIndex& index) {
    std::ostringstream out;
    out << index.entries.size();
    for (const auto& entry : index.entries) {
        out << ':' << entry.field_id << ',' << entry.declaring_package_id << ','
            << entry.package_id << ',' << entry.package_version.major << ','
            << entry.package_version.minor << ',' << entry.package_version.patch << ','
            << entry.source_id << ',' << entry.content_fingerprint << ','
            << entry.field_declaration_fingerprint << ',' << entry.value_fingerprint << ','
            << entry.has_value << ',' << entry.value.field_id << ','
            << static_cast<u32>(entry.value.kind) << ',' << entry.value.value_i64 << ','
            << entry.value.value_f64_bits << ',' << HexBytes(entry.value.bytes);
    }
    return out.str();
}
WorldPackageFieldContentIndex SentinelIndex() {
    WorldPackageFieldContentIndex index;
    index.entries.push_back(WorldPackageFieldContentIndexEntry{
        .field_id = 98765, .declaring_package_id = 44, .package_id = 55, .value = {}});
    return index;
}
std::unique_ptr<WorldRuntime> PreviousRuntime(std::weak_ptr<int>* resource = nullptr) {
    auto output = std::make_unique<WorldRuntime>(
        WorldAddress{40001, 3}, 1, 4, kDefinitionVersion, kTimeDomainVersion);
    SetupEntityInRuntime(*output);
    if (resource != nullptr) {
        auto token = std::make_shared<int>(29);
        *resource = token;
        assert(output->RegisterRule(777, [token](const ActionSnapshot&) {
            assert(*token == 29);
            ActionEvaluation evaluation;
            evaluation.state = ActionState::COMPLETED;
            return evaluation;
        }) == ErrorCode::SUCCESS);
    }
    return output;
}

// 只清理当前程序工作目录下的固定夹具；在清理前核对绝对父目录。
class PipelineDirectory {
public:
    PipelineDirectory() : path(std::filesystem::absolute("worldloom-pipeline-contract")),
                          parent(std::filesystem::current_path()) {
        assert(path.parent_path() == parent);
        std::filesystem::remove_all(path);
        assert(std::filesystem::create_directory(path));
    }
    ~PipelineDirectory() {
        assert(path.parent_path() == parent);
        std::error_code error;
        std::filesystem::remove_all(path, error);
        assert(!error);
    }
    void Write(const SceneTestFixture& fixture) const {
        WriteContentFile(path.string(), kFoundationPackageId, kFoundationVersion,
                         fixture.foundation_content);
        WriteContentFile(path.string(), kTemplatePackageId, kTemplateVersion,
                         fixture.template_content);
    }
    std::filesystem::path path;
private:
    std::filesystem::path parent;
};

// 0/1 为普通内存/目录入口，2/3 为带场景内存/目录入口。
ErrorCode InvokePipeline(
    int entry, const SceneTestFixture& fixture, const PipelineDirectory& directory,
    const WorldPackageSceneRecipe* recipe, std::unique_ptr<WorldRuntime>* output,
    std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics, std::string* error,
    WorldPackageFieldContentIndex* index = nullptr,
    std::span<const WorldPackageManifest> manifests = {}
) {
    if (entry == 0) return WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(
        fixture.release, fixture.blobs, fixture.address, fixture.bindings,
        output, diagnostics, error);
    if (entry == 1) return WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectory(
        fixture.release, directory.path, fixture.address, fixture.bindings,
        output, diagnostics, error);
    if (entry == 2) return WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene(
        fixture.release, fixture.blobs, fixture.address, fixture.bindings,
        recipe, output, diagnostics, error, index, manifests);
    assert(entry == 3);
    return WorldPackageGeneralRuntimeFactory::CreateWithReleaseDirectoryAndScene(
        fixture.release, directory.path, fixture.address, fixture.bindings,
        recipe, output, diagnostics, error, index, manifests);
}
void RecordPipeline(
    const char* group, int entry, int scenario, ErrorCode code,
    const WorldRuntime& output, const WorldPackageFieldContentIndex& index,
    const std::vector<WorldPackageGeneralRuntimeDiagnostic>& diagnostics,
    const std::string& error, std::span<const u32> calls
) {
    ++pipeline_case_count;
    if (!pipeline_report.is_open()) return;
    pipeline_report << group << ' ' << entry << ' ' << scenario << ' '
                    << static_cast<u32>(code) << ' ' << HexText(error) << '\n';
    pipeline_report << "checkpoint " << HexBytes(CheckpointBytes(output)) << '\n';
    pipeline_report << "index " << IndexSignature(index) << "\ncalls";
    for (u32 package : calls) pipeline_report << ' ' << package;
    pipeline_report << '\n';
    for (const auto& diagnostic : diagnostics) {
        pipeline_report << "diagnostic " << diagnostic.package_id << ' '
            << static_cast<u32>(diagnostic.stage) << ' '
            << static_cast<u32>(diagnostic.original_code) << ' '
            << HexText(diagnostic.message) << '\n';
    }
}

std::vector<WorldPackageManifest> SceneManifests(SceneTestFixture* fixture, bool gap) {
    WorldPackageManifest foundation;
    foundation.package_id = kFoundationPackageId;
    foundation.version = kFoundationVersion;
    foundation.role = WorldPackageRole::FOUNDATION;
    foundation.definition_version = kDefinitionVersion;
    foundation.time_domain_version = kTimeDomainVersion;
    foundation.source_count = 1;
    foundation.source_descriptors[0] = WorldPackageSourceDescriptor{
        .source_id = 1, .kind = WorldPackageSourceKind::CONCEPT,
        .source_version = 1, .declaration_fingerprint = 1};
    foundation.field_source_count = 1;
    foundation.field_sources[0] = WorldPackageFieldSourceBinding{
        .field_id = 1101, .source_id = 1, .field_declaration_fingerprint = 1};
    WorldPackageManifest overlay = foundation;
    overlay.package_id = kTemplatePackageId;
    overlay.version = kTemplateVersion;
    overlay.role = WorldPackageRole::WORLD_TEMPLATE;
    overlay.source_descriptors[0].source_id = 2;
    overlay.field_sources[0].source_id = 2;
    overlay.dependency_count = 1;
    overlay.dependencies[0] = WorldPackageDependency{
        .package_id = kFoundationPackageId, .constraint = ConstraintOp::OP_CARET,
        .version = kFoundationVersion};
    if (gap) overlay.field_source_count = 0;
    WorldPackageLockResolver resolver;
    assert(resolver.AddManifest(overlay) == ErrorCode::SUCCESS);
    assert(resolver.AddManifest(foundation) == ErrorCode::SUCCESS);
    std::vector<WorldPackageLockEntry> lock_entries;
    assert(resolver.Resolve(&lock_entries) == ErrorCode::SUCCESS);
    fixture->release = BuildReleaseDocument(lock_entries, fixture->foundation_content,
                                             fixture->template_content, nullptr);
    return {foundation, overlay};
}
SceneTestFixture PipelineSceneFixture(bool malformed) {
    auto foundation = BuildWLP1Header(1);
    AppendWLP1Entry(foundation, 1101, WorldPackageFieldValueKind::INTEGER,
                   PayloadI64(7), true, 7007);
    auto overlay = BuildWLP1Header(1);
    AppendWLP1Entry(overlay, 1101, WorldPackageFieldValueKind::INTEGER,
                   PayloadI64(9), true, 9009);
    if (malformed) foundation[0] ^= 0xFF;
    return MakeSceneTestFixture(foundation, overlay);
}

} // namespace

// 公共阶段在四个入口上的 36 个实际调用；已有输出和候选资源均进入检查。
void TestCreationEntryPointsPreservePipelineContract() {
    PipelineDirectory directory;
    for (int entry = 0; entry < 4; ++entry) {
        for (int scenario = 0; scenario < 9; ++scenario) {
            auto fixture = MakeSceneTestFixture(MakeFoundationContent(), MakeTemplateContent());
            std::vector<u32> calls;
            std::weak_ptr<int> candidate_resource;
            fixture.bindings[0].binder = [&](WorldRuntime& runtime,
                const WorldPackageLoadedContent& content, std::string*) {
                calls.push_back(content.package_id);
                assert(runtime.CreateEntity(PersistentIdentity{99}, {}).Succeeded());
                auto token = std::make_shared<int>(31);
                candidate_resource = token;
                assert(runtime.RegisterRule(778, [token](const ActionSnapshot&) {
                    assert(*token == 31);
                    ActionEvaluation evaluation;
                    evaluation.state = ActionState::COMPLETED;
                    return evaluation;
                }) == ErrorCode::SUCCESS);
                return ErrorCode::SUCCESS;
            };
            fixture.bindings[1].binder = [&](WorldRuntime&,
                const WorldPackageLoadedContent& content, std::string* error) {
                calls.push_back(content.package_id);
                if (scenario == 5) {
                    *error = "模板绑定拒绝";
                    return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID;
                }
                if (scenario == 6) throw std::logic_error("模板绑定异常");
                if (scenario == 7) throw 42;
                return ErrorCode::SUCCESS;
            };
            // 绑定声明顺序故意与发布顺序相反，回调仍须按锁定顺序执行。
            std::reverse(fixture.bindings.begin(), fixture.bindings.end());
            if (scenario == 1) fixture.address.world_id = 0;
            if (scenario == 2) fixture.release.release_fingerprint ^= 1;
            if (scenario == 3) fixture.bindings[0].definition_version += 1;
            if (scenario == 4) {
                fixture.template_content[0] ^= 0xFF;
                fixture.blobs = MakeBlobs(fixture.foundation_content, fixture.template_content);
            }
            directory.Write(fixture);
            std::weak_ptr<int> old_resource;
            auto output = PreviousRuntime(&old_resource);
            auto* previous = output.get();
            const auto previous_bytes = CheckpointBytes(*output);
            auto index = SentinelIndex();
            const auto old_index = IndexSignature(index);
            std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics{
                {.package_id = 999, .message = "已有诊断"}};
            std::string error = "已有错误文本";
            const auto code = InvokePipeline(entry, fixture, directory, nullptr,
                scenario == 0 ? nullptr : &output, &diagnostics, &error, &index);
            const auto expected = scenario < 2
                ? ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID
                : scenario < 4 ? ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED
                : scenario == 4 ? ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED
                : scenario < 8 ? ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED
                : ErrorCode::SUCCESS;
            assert(code == expected && diagnostics.front().package_id == 999);
            const bool success = scenario == 8;
            assert((output.get() == previous) == !success);
            assert(old_resource.expired() == success);
            assert(candidate_resource.expired() == !success);
            assert(IndexSignature(index) == (success && entry >= 2 ? "0" : old_index));
            if (!success) assert(CheckpointBytes(*output) == previous_bytes);
            else assert(output->Snapshot().HasEntity(PersistentIdentity{99}));
            assert(calls == (scenario < 5 ? std::vector<u32>{}
                : std::vector<u32>{kFoundationPackageId, kTemplatePackageId}));
            if (scenario == 0 || success) assert(diagnostics.size() == 1);
            else {
                assert(diagnostics.size() == 2);
                const auto& last = diagnostics.back();
                assert(last.stage == (scenario < 4 ? WorldPackagePreviewSessionStage::VALIDATION
                    : scenario == 4 ? WorldPackagePreviewSessionStage::CONTENT_LOADING
                    : WorldPackagePreviewSessionStage::BINDING));
                assert(last.package_id == (scenario == 3 || scenario >= 5 ? kTemplatePackageId : 0));
                assert(last.original_code == (scenario == 5
                    ? ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID : code));
            }
            if (scenario == 1 || success) assert(error == "已有错误文本");
            RecordPipeline("common", entry, scenario, code, *output, index, diagnostics, error, calls);
            output.reset();
            assert(old_resource.expired() && candidate_resource.expired());
        }
    }
}

// 无场景、空场景、索引单独请求和来源门禁；两种内容来源共 32 个调用。
void TestSceneIndexActivationAndOldOutputBoundary() {
    struct Scenario { int recipe; bool index; bool manifests; bool malformed; bool gap; };
    const Scenario scenarios[] = {
        {0,true,false,true,false}, {1,true,false,true,false},
        {0,false,true,true,false}, {1,false,true,true,false},
        {0,true,true,false,false}, {1,true,true,false,false},
        {0,true,true,true,false}, {1,true,true,true,false},
        {2,true,true,false,false}, {2,true,true,true,false},
        {2,true,false,false,false}, {2,false,true,false,false},
        {2,true,true,false,true}, {2,false,true,false,true},
        {2,true,false,false,true}, {3,true,true,true,false}
    };
    PipelineDirectory directory;
    for (int entry : {2, 3}) {
        for (int scenario = 0; scenario < 16; ++scenario) {
            const auto options = scenarios[scenario];
            auto fixture = PipelineSceneFixture(options.malformed);
            auto manifests = SceneManifests(&fixture, options.gap);
            directory.Write(fixture);
            std::vector<u32> calls;
            for (auto& binding : fixture.bindings) {
                binding.binder = [&](WorldRuntime&, const WorldPackageLoadedContent& content,
                                      std::string*) {
                    calls.push_back(content.package_id);
                    return ErrorCode::SUCCESS;
                };
            }
            WorldPackageSceneRecipe recipe;
            if (options.recipe >= 2) recipe.entities.push_back({.entity_id=111, .field_ids={1101}});
            if (options.recipe == 3) recipe.entities.push_back({.entity_id=111, .field_ids={1101}});
            auto output = PreviousRuntime();
            auto* previous = output.get();
            const auto previous_bytes = CheckpointBytes(*output);
            auto index = SentinelIndex();
            const auto old_index = IndexSignature(index);
            std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
            std::string error;
            const auto code = InvokePipeline(entry, fixture, directory,
                options.recipe == 0 ? nullptr : &recipe, &output, &diagnostics, &error,
                options.index ? &index : nullptr,
                options.manifests ? std::span<const WorldPackageManifest>(manifests)
                                  : std::span<const WorldPackageManifest>{});
            const bool active = options.recipe >= 2;
            const bool parse = active || (options.index && options.manifests);
            const auto expected = options.recipe == 3
                ? ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_DUPLICATE
                : parse && options.malformed ? ErrorCode::ERR_WORLD_PACKAGE_CONTENT_PARSE_MAGIC
                : active && options.index && options.manifests && options.gap
                    ? ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID : ErrorCode::SUCCESS;
            assert(code == expected);
            assert(calls == (std::vector<u32>{kFoundationPackageId, kTemplatePackageId}));
            if (code != ErrorCode::SUCCESS) {
                assert(output.get() == previous && CheckpointBytes(*output) == previous_bytes);
                assert(IndexSignature(index) == old_index && diagnostics.size() == 1);
                assert(diagnostics[0].stage == WorldPackagePreviewSessionStage::SCENE_LOADING);
                assert(diagnostics[0].original_code == code);
            } else {
                assert(output.get() != previous && diagnostics.empty());
                if (active) {
                    assert(std::get<i64>(output->ReadField(PersistentIdentity{111},1101)->StorageValue()) == 9);
                } else assert(output->Snapshot().entities.empty() && output->GetRevision() == 0);
                if (!options.index) assert(IndexSignature(index) == old_index);
                else if (!options.manifests) assert(index.entries.empty());
                else {
                    assert(index.entries.size() == 2);
                    assert(index.entries[0].has_value && index.entries[0].value.value_i64 == 7);
                    assert(index.entries[1].has_value && index.entries[1].value.value_i64 == 9);
                }
            }
            RecordPipeline("scene", entry, scenario, code, *output, index, diagnostics, error, calls);
        }
    }
}

// 场景已写一项后才失败，候选整体销毁，原运行时与索引仍保持。
void TestPartialSceneFailureDiscardsCandidateResources() {
    PipelineDirectory directory;
    for (int entry : {2, 3}) {
        auto fixture = PipelineSceneFixture(false);
        auto manifests = SceneManifests(&fixture, false);
        directory.Write(fixture);
        std::weak_ptr<int> candidate_resource;
        fixture.bindings[0].binder = [&](WorldRuntime& runtime,
            const WorldPackageLoadedContent&, std::string*) {
            assert(runtime.CreateEntity(PersistentIdentity{99}, {}).Succeeded());
            auto token = std::make_shared<int>(37);
            candidate_resource = token;
            return runtime.RegisterRule(779, [token](const ActionSnapshot&) {
                assert(*token == 37);
                ActionEvaluation evaluation;
                evaluation.state = ActionState::COMPLETED;
                return evaluation;
            });
        };
        WorldPackageSceneRecipe recipe;
        recipe.entities = {{.entity_id=111,.field_ids={1101}}, {.entity_id=99,.field_ids={1101}}};
        auto output = PreviousRuntime();
        auto* previous = output.get();
        const auto previous_bytes = CheckpointBytes(*output);
        auto index = SentinelIndex();
        const auto old_index = IndexSignature(index);
        std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
        std::string error;
        const auto code = InvokePipeline(entry, fixture, directory, &recipe,
                                         &output, &diagnostics, &error, &index, manifests);
        assert(code == ErrorCode::ERR_WORLD_PACKAGE_SCENE_ENTITY_CREATE_FAILED);
        assert(output.get() == previous && CheckpointBytes(*output) == previous_bytes);
        assert(IndexSignature(index) == old_index && candidate_resource.expired());
        assert(diagnostics.size() == 1 &&
               diagnostics[0].stage == WorldPackagePreviewSessionStage::SCENE_LOADING &&
               diagnostics[0].original_code == ErrorCode::ERR_WORLD_MUTATION_CONFLICT);
        RecordPipeline("partial", entry, 0, code, *output, index, diagnostics, error, {});
    }
}

// 地址仍以 u64 接收旧宿主输入，但世界时刻只容纳非负 i64。
// 四条真实内容/场景入口在加载和绑定前拒绝窄化溢出，保留既有交付。
void TestGeneralRuntimeTimeBounds() {
    PipelineDirectory directory;
    for (int entry : {0, 1, 2, 3}) {
        for (u64 time : {static_cast<u64>(std::numeric_limits<WorldTime>::max()) + 1,
                         std::numeric_limits<u64>::max()}) {
            auto fixture = PipelineSceneFixture(false);
            fixture.address.initial_time = time;
            auto manifests = SceneManifests(&fixture, false);
            directory.Write(fixture);
            unsigned bound = 0;
            for (auto& binding : fixture.bindings) {
                const auto original = binding.binder;
                binding.binder = [&, original](WorldRuntime& runtime, const WorldPackageLoadedContent& content,
                                               std::string* error) {
                    ++bound;
                    return original(runtime, content, error);
                };
            }
            std::weak_ptr<int> old_resource;
            auto output = PreviousRuntime(&old_resource);
            const auto* previous = output.get();
            const auto bytes = CheckpointBytes(*output);
            auto index = SentinelIndex();
            const auto old_index = IndexSignature(index);
            WorldPackageSceneRecipe recipe;
            recipe.entities.push_back({.entity_id=111, .field_ids={1101}});
            std::vector<WorldPackageGeneralRuntimeDiagnostic> diagnostics;
            std::string error;
            const auto code = InvokePipeline(entry, fixture, directory, &recipe,
                                             &output, &diagnostics, &error, &index, manifests);
            std::cout << "time_bound entry=" << entry << " input=" << time
                      << " code=" << static_cast<u32>(code) << " bound=" << bound << std::endl;
            assert(code == ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID);
            assert(bound == 0 && output.get() == previous && CheckpointBytes(*output) == bytes);
            assert(!old_resource.expired() && IndexSignature(index) == old_index);
            assert(diagnostics.size() == 1 && diagnostics[0].stage == WorldPackagePreviewSessionStage::VALIDATION);
        }
        auto fixture = PipelineSceneFixture(false);
        fixture.address.initial_time = static_cast<u64>(std::numeric_limits<WorldTime>::max());
        directory.Write(fixture);
        std::unique_ptr<WorldRuntime> output;
        assert(InvokePipeline(entry, fixture, directory, nullptr, &output, nullptr, nullptr, nullptr, {}) == ErrorCode::SUCCESS);
        assert(output->GetWorldTime() == std::numeric_limits<WorldTime>::max());
        assert(WorldRuntime::CheckCheckpoint(output->ExportCheckpoint()) == ErrorCode::SUCCESS);
    }
}

int main(int argc, char** argv) {
    if (argc != 1) {
        assert(argc == 3 && std::string(argv[1]) == "--pipeline-report");
        pipeline_report.open(argv[2], std::ios::binary | std::ios::trunc);
        assert(pipeline_report.is_open());
    }
    std::cout << "============================================" << std::endl;
    std::cout << "  WorldLoom DS3 通用包运行时契约测试" << std::endl;
    std::cout << "============================================" << std::endl;
    TestGeneralRuntimeTimeBounds();
    TestGeneralRuntimeRequiresValidAddress();
    TestGeneralRuntimeRejectsMismatchedBindings();
    TestGeneralRuntimeBuildsEmptyFormalWorld();
    TestGeneralRuntimeBindsInLockOrder();
    TestGeneralRuntimeContentLoadingRejectsTamperedContent();
    TestGeneralRuntimeBinderFailurePreservesNoDelivery();
    TestGeneralRuntimeBinderExceptionPropagatesAsFailure();
    TestGeneralRuntimeRegistersRulesIntoFormalWorld();
    TestGeneralRuntimeLoadFromDirectoryPath();
    TestGeneralRuntimeIndependentFromPreviewSession();
    TestSceneLoadingNullRecipeMatchesLegacy();
    TestSceneLoadingEmptyEntitiesMatchesLegacy();
    TestSceneLoadingSingleEntityWithIntegerField();
    TestSceneLoadingAllSupportedKinds();
    TestSceneLoadingMultiEntityMultipleFields();
    TestSceneLoadingAutoAssignsIdentity();
    TestSceneLoadingRejectsEntityCapacityExceeded();
    TestSceneLoadingRejectsDuplicateEntityId();
    TestSceneLoadingRejectsMissingField();
    TestSceneLoadingRejectsBytesField();
    TestSceneLoadingRejectsFieldIdOutOfRange();
    TestSceneLoadingProducesFieldContentIndex();
    TestSceneLoadingKeepsPerPackageFieldValues();
    TestSceneLoadingDirectoryEntryPoint();
    TestSceneLoadingSkipsNoneField();
    TestSceneLoadingEmptyRecipeClearsIndex();
    TestSceneLoadingReservesExplicitIdentityBeforeAutoAssignment();
    TestCreationEntryPointsPreservePipelineContract();
    TestSceneIndexActivationAndOldOutputBoundary();
    TestPartialSceneFailureDiscardsCandidateResources();
    assert(pipeline_case_count == 70);
    if (pipeline_report.is_open()) {
        pipeline_report.flush();
        assert(pipeline_report.good());
    }
    std::cout << "============================================" << std::endl;
    std::cout << "  通用包运行时契约测试通过" << std::endl;
    std::cout << "============================================" << std::endl;
    return 0;
}
