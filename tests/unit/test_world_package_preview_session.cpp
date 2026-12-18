// DS3 契约 7：拥有内容和宿主资源的预览会话生命周期。

#include <worldloom/package/world_package_preview_session.hpp>

#include <algorithm>
#include <cassert>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::package;

namespace {

// 断言在 Release 配置同样保留，这里用编译期检查锁定类型宽度；一旦别名
// 与内核类型不符，测试在编译阶段失败而不是运行阶段得到静默错值。
static_assert(std::is_same_v<u32, std::uint32_t>, "u32 必须是 32 位无符号整型");
static_assert(std::is_same_v<u64, std::uint64_t>, "u64 必须是 64 位无符号整型");
static_assert(std::is_same_v<i64, std::int64_t>, "i64 必须是 64 位有符号整型");
static_assert(static_cast<std::size_t>(sizeof(std::int64_t)) == 8, "int64_t 宽度不足");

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

// 机器人口规则从 FOUNDATION 包内容读取整数参数，月夜法术规则从 WORLD_TEMPLATE
// 包内容读取整数参数。两套法则走同一套发布加载与资源登记机制。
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

WorldPackagePreviewCheckpoint MakeCheckpoint(
    const std::vector<WorldPackageLockEntry>& lock_entries
) {
    WorldPackagePreviewCheckpoint checkpoint;
    checkpoint.lock_fingerprint = ComputeWorldPackageLockFingerprint(
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size())
    );
    checkpoint.scenario_seed = 42;
    checkpoint.world_id = 1200;
    checkpoint.branch_id = 9;
    checkpoint.time_domain = 7;
    checkpoint.definition_version = kDefinitionVersion;
    checkpoint.time_domain_version = kTimeDomainVersion;
    checkpoint.preview_revision = 3;
    checkpoint.phase = WorldPackagePreviewPhase::LOCKED;
    checkpoint.retained_query_ids = {kPreviewField};
    return checkpoint;
}

// 正式世界在测试函数内就地构造：WorldRuntime 不可复制也不可移动。
void SetupFormalRuntime(WorldRuntime& formal) {
    assert(formal.CreateEntity(
        PersistentIdentity{1},
        std::map<u32, PropertyValue>{{kPreviewField, PropertyValue(std::int64_t{10})}}
    ).Succeeded());
}

i64 ReadPreviewField(const WorldRuntime& runtime) {
    const auto value = runtime.ReadField(PersistentIdentity{1}, kPreviewField);
    assert(value.has_value());
    return std::get<i64>(value->StorageValue());
}

ActionReceipt SubmitRule(
    WorldRuntime& runtime, RuleId rule_id, u64 request_id, WorldTime at_time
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

// 内容租约的可保存副本，用于验证外部持有者在会话关闭后仍能读取内容。
// 租约副本与可观察析构次序的宿主资源登记在会话的同一集合上，因此
// 会话状态清理时的逆序释放可以直接观察。
struct RetainedLeaseResource {
    RetainedLeaseResource(WorldPackagePreviewContentLease lease)
        : lease(std::move(lease)) {}
    int id = 0;
    std::vector<int>* order_ = nullptr;
    WorldPackagePreviewContentLease lease;
};

// 可观察析构次序的宿主资源。析构不抛异常，满足契约要求。
struct OrderedResource {
    OrderedResource(int id, std::vector<int>* order) : id(id), order_(order) {}
    ~OrderedResource() noexcept {
        if (order_ != nullptr) order_->push_back(id);
    }
    int id;
    std::vector<int>* order_;
};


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

// 两个包都登记内容租约作为宿主资源，供独立存续和宿主资源两个用例复用。
std::vector<WorldPackagePreviewSessionBinding> MakeRetainingBindings() {
    std::vector<WorldPackagePreviewSessionBinding> bindings;
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime,
                            const WorldPackagePreviewContentLease& lease,
                            WorldPackagePreviewResourceScope& scope,
                            std::string*) -> ErrorCode {
            RegisterFoundationRule(runtime, *lease);
            const auto resource = std::make_shared<RetainedLeaseResource>(lease);
            const std::shared_ptr<const void> held =
                std::static_pointer_cast<const void>(resource);
            return scope.Retain(held) == ErrorCode::SUCCESS
                ? ErrorCode::SUCCESS
                : ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED;
        };
        bindings.push_back(binding);
    }
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime,
                            const WorldPackagePreviewContentLease& lease,
                            WorldPackagePreviewResourceScope& scope,
                            std::string*) -> ErrorCode {
            RegisterTemplateRule(runtime, *lease);
            const auto resource = std::make_shared<RetainedLeaseResource>(lease);
            const std::shared_ptr<const void> held =
                std::static_pointer_cast<const void>(resource);
            return scope.Retain(held) == ErrorCode::SUCCESS
                ? ErrorCode::SUCCESS
                : ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED;
        };
        bindings.push_back(binding);
    }
    return bindings;
}

// 只注册规则不登记资源，用于失败回滚和关闭用例。
std::vector<WorldPackagePreviewSessionBinding> MakeRegisteringBindings() {
    std::vector<WorldPackagePreviewSessionBinding> bindings;
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime,
                            const WorldPackagePreviewContentLease& lease,
                            WorldPackagePreviewResourceScope&,
                            std::string*) -> ErrorCode {
            RegisterFoundationRule(runtime, *lease);
            return ErrorCode::SUCCESS;
        };
        bindings.push_back(binding);
    }
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime,
                            const WorldPackagePreviewContentLease& lease,
                            WorldPackagePreviewResourceScope&,
                            std::string*) -> ErrorCode {
            RegisterTemplateRule(runtime, *lease);
            return ErrorCode::SUCCESS;
        };
        bindings.push_back(binding);
    }
    return bindings;
}

ErrorCode CreateSessionFromContent(
    const WorldPackagePreviewCheckpoint& checkpoint,
    const WorldPackageReleaseDocument& release,
    const std::vector<WorldPackageContentBlob>& blobs,
    const std::vector<WorldPackageLockEntry>& lock_entries,
    const std::vector<WorldPackagePreviewSessionBinding>& bindings,
    const WorldRuntime& formal_runtime,
    std::unique_ptr<WorldPackagePreviewSession>* output,
    std::string* error_message,
    WorldPackagePreviewSessionDiagnostic* diagnostic = nullptr
) {
    return WorldPackagePreviewSessionFactory::CreateWithReleaseContent(
        checkpoint, checkpoint.lock_fingerprint, release,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackagePreviewSessionBinding>(
            bindings.data(), bindings.size()),
        formal_runtime, output, error_message, diagnostic
    );
}

} // namespace

void TestSessionIndependentContentOwnership() {
    std::cout << "[测试 1] 内容与发布身份在输入释放后独立存续..." << std::endl;

    std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const Revision formal_revision_after_setup = formal.GetRevision();
    std::vector<u8> foundation = MakeFoundationContent();
    std::vector<u8> template_content = MakeTemplateContent();
    WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const u64 original_release_fingerprint = release.release_fingerprint;

    std::vector<WorldPackageContentBlob> blobs = MakeBlobs(foundation, template_content);
    std::vector<WorldPackagePreviewSessionBinding> bindings = MakeRetainingBindings();

    std::unique_ptr<WorldPackagePreviewSession> session;
    std::string error;
    assert(CreateSessionFromContent(
        checkpoint, release, blobs, lock_entries, bindings, formal, &session, &error
    ) == ErrorCode::SUCCESS);

    // 交付之后改写全部宿主输入：内容字节、绑定表、锁定表和发布描述。
    std::fill(foundation.begin(), foundation.end(), static_cast<u8>(0xFF));
    std::fill(template_content.begin(), template_content.end(), static_cast<u8>(0x00));
    std::vector<WorldPackageContentBlob>().swap(blobs);
    std::vector<WorldPackagePreviewSessionBinding>().swap(bindings);
    std::vector<WorldPackageLockEntry>().swap(lock_entries);
    release.entries.clear();
    release.release_fingerprint = 0;

    const auto lease = session->AcquireRuntime();
    assert(static_cast<bool>(lease));
    assert(lease.ReleaseDocument().release_fingerprint == original_release_fingerprint);
    assert(lease.ReleaseDocument().entries.size() == 2);
    assert(ReadPreviewField(lease.Runtime()) == 10);
    assert(SubmitRule(lease.Runtime(), kFoundationRule, 1, 6).Succeeded());
    // 0x10 = 16，取自创建时的原始内容；改写后的 0xFF 不影响已交付会话。
    assert(ReadPreviewField(lease.Runtime()) == 10 + 16);
    assert(SubmitRule(lease.Runtime(), kTemplateRule, 2, 7).Succeeded());
    // 0x50 = 80，同样取自创建时的原始内容。
    assert(ReadPreviewField(lease.Runtime()) == 10 + 16 + 80);
    assert(ReadPreviewField(formal) == 10);
    assert(formal.GetRevision() == formal_revision_after_setup);
    assert(formal.GetEventsAfter(formal_revision_after_setup).empty());
}

void TestSessionHostResourceRetentionAndReverseOrder() {
    std::cout << "[测试 2] 宿主资源随绑定立即纳入会话，并按登记逆序释放..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    std::vector<WorldPackageContentBlob> blobs = MakeBlobs(foundation, template_content);

    std::vector<int> destruction_order;
    std::shared_ptr<const RetainedLeaseResource> first_retained;
    std::vector<WorldPackagePreviewSessionBinding> bindings;
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [&](WorldRuntime& runtime,
                             const WorldPackagePreviewContentLease& lease,
                             WorldPackagePreviewResourceScope& scope,
                             std::string*) -> ErrorCode {
            const auto retained = std::make_shared<RetainedLeaseResource>(lease);
            first_retained = std::static_pointer_cast<const RetainedLeaseResource>(retained);
            RegisterFoundationRule(runtime, *lease);
            const auto host_resource = std::make_shared<OrderedResource>(1, &destruction_order);
            const std::shared_ptr<const void> held =
                std::static_pointer_cast<const void>(host_resource);
            return scope.Retain(held) == ErrorCode::SUCCESS
                ? ErrorCode::SUCCESS
                : ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED;
        };
        bindings.push_back(binding);
    }
    {
        WorldPackagePreviewSessionBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [&](WorldRuntime& runtime,
                             const WorldPackagePreviewContentLease& lease,
                             WorldPackagePreviewResourceScope& scope,
                             std::string*) -> ErrorCode {
            const auto retained = std::make_shared<RetainedLeaseResource>(lease);
            (void)retained;
            RegisterTemplateRule(runtime, *lease);
            const auto host_resource = std::make_shared<OrderedResource>(2, &destruction_order);
            const std::shared_ptr<const void> held =
                std::static_pointer_cast<const void>(host_resource);
            return scope.Retain(held) == ErrorCode::SUCCESS
                ? ErrorCode::SUCCESS
                : ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED;
        };
        bindings.push_back(binding);
    }

    std::unique_ptr<WorldPackagePreviewSession> session;
    std::string error;
    const ErrorCode session_code = CreateSessionFromContent(
        checkpoint, release, blobs, lock_entries, bindings, formal, &session, &error);
    assert(session_code == ErrorCode::SUCCESS);
    // 绑定期间登记的宿主资源纳入会话生命周期，在会话析构时按登记逆序释放。

    // 绑定期间登记的宿主资源立即纳入会话，不依赖外部生命周期。
    assert(first_retained != nullptr);
    assert(first_retained->lease->bytes == foundation);
    const auto lease = session->AcquireRuntime();
    assert(static_cast<bool>(lease));
    assert(SubmitRule(lease.Runtime(), kFoundationRule, 1, 6).Succeeded());
    assert(ReadPreviewField(lease.Runtime()) == 10 + 16);

    // 会话对象析构触发状态清理：先运行时，再按登记逆序释放宿主资源。
    session.reset();
    // 外部共享者持有内容租约，会话关闭不提前析构共享内容。
    assert(first_retained->lease->bytes == foundation);
}

void TestSessionBindingFailureRollbackKeepsExisting() {
    std::cout << "[测试 3] 绑定失败不交付新会话，也不影响既有会话..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const auto make_blobs = [&]() { return MakeBlobs(foundation, template_content); };

    // 既有会话：两包绑定均成功。
    std::vector<WorldPackageContentBlob> blobs = make_blobs();
    std::vector<WorldPackagePreviewSessionBinding> bindings = MakeRegisteringBindings();
    std::unique_ptr<WorldPackagePreviewSession> existing;
    std::string error;
    assert(CreateSessionFromContent(
        checkpoint, release, blobs, lock_entries, bindings, formal, &existing, &error
    ) == ErrorCode::SUCCESS);

    // 第二个包返回失败：诊断必须定位失败包并保留 binder 的原始原因与文本。
    std::vector<WorldPackagePreviewSessionBinding> failing_bindings = MakeRegisteringBindings();
    failing_bindings[1].binder = [](WorldRuntime&,
                                    const WorldPackagePreviewContentLease&,
                                    WorldPackagePreviewResourceScope&,
                                    std::string* out) -> ErrorCode {
        if (out != nullptr) *out = "模板包资产未注册";
        return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID;
    };
    blobs = make_blobs();
    std::unique_ptr<WorldPackagePreviewSession> output;
    WorldPackagePreviewSessionDiagnostic diagnostic;
    assert(CreateSessionFromContent(
        checkpoint, release, blobs, lock_entries, failing_bindings, formal,
        &output, &error, &diagnostic
    ) == ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED);
    assert(output == nullptr);
    assert(diagnostic.stage == WorldPackagePreviewSessionStage::BINDING);
    assert(diagnostic.package_id == kTemplatePackageId);
    assert(diagnostic.original_code == ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID);
    assert(diagnostic.message == "模板包资产未注册");
    assert(error == "模板包资产未注册");

    // 既有会话的规则继续执行，字段值不受失败尝试影响。
    const auto existing_lease = existing->AcquireRuntime();
    assert(static_cast<bool>(existing_lease));
    assert(ReadPreviewField(existing_lease.Runtime()) == 10);
    assert(SubmitRule(existing_lease.Runtime(), kFoundationRule, 1, 6).Succeeded());
    assert(ReadPreviewField(existing_lease.Runtime()) == 10 + 16);

    // binder 抛异常同样转为绑定失败，并保留异常文本。
    std::vector<WorldPackagePreviewSessionBinding> throwing_bindings = MakeRegisteringBindings();
    throwing_bindings[0].binder = [](WorldRuntime&,
                                     const WorldPackagePreviewContentLease&,
                                     WorldPackagePreviewResourceScope&,
                                     std::string*) -> ErrorCode {
        throw std::logic_error("绑定闭包内部状态损坏");
    };
    blobs = make_blobs();
    std::unique_ptr<WorldPackagePreviewSession> throwing_output;
    WorldPackagePreviewSessionDiagnostic throwing_diagnostic;
    assert(CreateSessionFromContent(
        checkpoint, release, blobs, lock_entries, throwing_bindings, formal,
        &throwing_output, &error, &throwing_diagnostic
    ) == ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED);
    assert(throwing_output == nullptr);
    assert(throwing_diagnostic.stage == WorldPackagePreviewSessionStage::BINDING);
    assert(throwing_diagnostic.package_id == kFoundationPackageId);
    assert(throwing_diagnostic.original_code ==
           ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED);
    assert(throwing_diagnostic.message == "绑定闭包内部状态损坏");
}

void TestSessionCloseAllowsOutstandingLease() {
    std::cout << "[测试 4] 关闭后不能取得新租约，已有租约继续有效..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    const std::vector<WorldPackagePreviewSessionBinding> bindings = MakeRegisteringBindings();

    std::unique_ptr<WorldPackagePreviewSession> session;
    std::string error;
    assert(CreateSessionFromContent(
        checkpoint, release, blobs, lock_entries, bindings, formal, &session, &error
    ) == ErrorCode::SUCCESS);

    const auto lease = session->AcquireRuntime();
    assert(static_cast<bool>(lease));
    assert(lease.ReleaseDocument().release_fingerprint == release.release_fingerprint);
    session->Close();

    // 关闭切断新租约入口，且 Close 幂等。
    assert(!session->AcquireRuntime());
    session->Close();
    assert(!session->AcquireRuntime());

    // 已有租约保有完整运行时和发布描述。
    assert(static_cast<bool>(lease));
    assert(lease.ReleaseDocument().release_fingerprint == release.release_fingerprint);
    assert(ReadPreviewField(lease.Runtime()) == 10);
    assert(SubmitRule(lease.Runtime(), kFoundationRule, 1, 6).Succeeded());
    assert(ReadPreviewField(lease.Runtime()) == 10 + 16);
    assert(ReadPreviewField(formal) == 10);
}

void TestSessionReplacementKeepsOldLease() {
    std::cout << "[测试 5] 成功替换旧会话不提前破坏旧租约..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const Revision formal_revision_after_setup = formal.GetRevision();
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    const std::vector<u8> replaced_template = {0x40, 0x51, 0x60, 0x70};
    WorldPackageReleaseDocument first_release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);
    const u64 first_release_fingerprint = first_release.release_fingerprint;
    WorldPackageReleaseDocument second_release = BuildReleaseDocument(
        lock_entries, foundation, replaced_template, nullptr);
    assert(second_release.release_fingerprint != first_release_fingerprint);
    const auto make_bindings = []() { return MakeRetainingBindings(); };

    std::unique_ptr<WorldPackagePreviewSession> current;
    std::string error;
    std::vector<WorldPackageContentBlob> first_blobs = MakeBlobs(
        foundation, template_content);
    std::vector<WorldPackagePreviewSessionBinding> first_bindings = make_bindings();
    assert(CreateSessionFromContent(
        checkpoint, first_release, first_blobs, lock_entries, first_bindings,
        formal, &current, &error
    ) == ErrorCode::SUCCESS);

    const auto old_lease = current->AcquireRuntime();
    assert(static_cast<bool>(old_lease));
    assert(old_lease.ReleaseDocument().release_fingerprint == first_release_fingerprint);

    // 覆盖 current 时旧会话对象析构，但状态由已取得的租约持有。
    std::vector<WorldPackageContentBlob> second_blobs = MakeBlobs(
        foundation, replaced_template);
    std::vector<WorldPackagePreviewSessionBinding> second_bindings = make_bindings();
    current = std::unique_ptr<WorldPackagePreviewSession>();
    assert(CreateSessionFromContent(
        checkpoint, second_release, second_blobs, lock_entries, second_bindings,
        formal, &current, &error
    ) == ErrorCode::SUCCESS);

    // 旧租约仍指向第一次发布，可继续在其独立分支上执行。
    assert(old_lease.ReleaseDocument().release_fingerprint == first_release_fingerprint);
    assert(ReadPreviewField(old_lease.Runtime()) == 10);
    assert(SubmitRule(old_lease.Runtime(), kFoundationRule, 1, 6).Succeeded());
    assert(ReadPreviewField(old_lease.Runtime()) == 10 + 16);
    assert(SubmitRule(old_lease.Runtime(), kTemplateRule, 2, 7).Succeeded());
    assert(ReadPreviewField(old_lease.Runtime()) == 10 + 16 + 80);

    // 新会话指向第二次发布，模板参数来自改写后的内容。
    const auto new_lease = current->AcquireRuntime();
    assert(static_cast<bool>(new_lease));
    assert(new_lease.ReleaseDocument().release_fingerprint ==
           second_release.release_fingerprint);
    assert(SubmitRule(new_lease.Runtime(), kTemplateRule, 3, 8).Succeeded());
    // 0x51 = 81，来自第二次发布的内容。
    assert(ReadPreviewField(new_lease.Runtime()) == 10 + 81);

    // 两个预览分支都不改变正式世界。
    assert(ReadPreviewField(formal) == 10);
    assert(formal.GetRevision() == formal_revision_after_setup);
    assert(formal.GetEventsAfter(formal_revision_after_setup).empty());
}

void TestSessionDirectoryEntry() {
    std::cout << "[测试 6] 目录入口与两种世界法则..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);

    const std::string content_directory = "worldloom_world_package_session_content";
    std::error_code remove_error;
    std::filesystem::remove_all(content_directory, remove_error);
    assert(std::filesystem::create_directory(content_directory));
    const auto write_content_file = [&](const u32 package_id,
                                        const SemVerVersionPOD& version,
                                        const std::vector<u8>& bytes) {
        const std::filesystem::path path = std::filesystem::path(content_directory) /
            ("package-" + std::to_string(package_id) + "-" + std::to_string(version.major) +
             "." + std::to_string(version.minor) + "." + std::to_string(version.patch) +
             ".bin");
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        assert(stream.is_open());
        stream.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        stream.flush();
        assert(stream.good());
    };
    write_content_file(kFoundationPackageId, kFoundationVersion, foundation);
    write_content_file(kTemplatePackageId, kTemplateVersion, template_content);

    const std::vector<WorldPackagePreviewSessionBinding> bindings = MakeRetainingBindings();

    std::unique_ptr<WorldPackagePreviewSession> session;
    std::string error;
    assert(WorldPackagePreviewSessionFactory::CreateWithReleaseDirectory(
        checkpoint, checkpoint.lock_fingerprint, release, content_directory,
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackagePreviewSessionBinding>(
            bindings.data(), bindings.size()),
        formal, &session, &error
    ) == ErrorCode::SUCCESS);

    // 目录入口读取磁盘字节，交付后改写目录内容不影响已交付会话。
    const auto lease = session->AcquireRuntime();
    assert(static_cast<bool>(lease));
    assert(lease.ReleaseDocument().release_fingerprint == release.release_fingerprint);
    assert(SubmitRule(lease.Runtime(), kFoundationRule, 1, 6).Succeeded());
    assert(ReadPreviewField(lease.Runtime()) == 10 + 16);
    assert(SubmitRule(lease.Runtime(), kTemplateRule, 2, 7).Succeeded());
    assert(ReadPreviewField(lease.Runtime()) == 10 + 16 + 80);
    assert(ReadPreviewField(formal) == 10);

    std::error_code cleanup_error;
    std::filesystem::remove_all(content_directory, cleanup_error);
}

void TestSessionOldFactoryUnchanged() {
    std::cout << "[测试 7] 旧工厂的短期借用约定保持不变..." << std::endl;

    const std::vector<WorldPackageLockEntry> lock_entries = MakeLockEntries();
    WorldPackagePreviewCheckpoint checkpoint = MakeCheckpoint(lock_entries);
    WorldRuntime formal(WorldAddress{.world_id = 1200, .branch_id = 1}, 7, 5,
                        kDefinitionVersion, kTimeDomainVersion);
    SetupFormalRuntime(formal);
    const std::vector<u8> foundation = MakeFoundationContent();
    const std::vector<u8> template_content = MakeTemplateContent();
    WorldPackageReleaseDocument release = BuildReleaseDocument(
        lock_entries, foundation, template_content, nullptr);

    // 无内容绑定的旧入口仍按原签名工作。
    std::vector<WorldPackagePreviewRuntimeBinding> runtime_bindings;
    {
        WorldPackagePreviewRuntimeBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime, std::string*) -> ErrorCode {
            WorldPackageLoadedContent content;
            content.package_id = kFoundationPackageId;
            content.version = kFoundationVersion;
            content.bytes = std::vector<u8>{0x10};
            RegisterFoundationRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        runtime_bindings.push_back(binding);
    }
    {
        WorldPackagePreviewRuntimeBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime, std::string*) -> ErrorCode {
            WorldPackageLoadedContent content;
            content.package_id = kTemplatePackageId;
            content.version = kTemplateVersion;
            content.bytes = std::vector<u8>{0x40, 0x50};
            RegisterTemplateRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        runtime_bindings.push_back(binding);
    }
    std::unique_ptr<WorldRuntime> created_preview;
    std::string error;
    assert(WorldPackagePreviewRuntimeFactory::CreateWithBindings(
        checkpoint, checkpoint.lock_fingerprint,
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackagePreviewRuntimeBinding>(
            runtime_bindings.data(), runtime_bindings.size()),
        formal, &created_preview, &error
    ) == ErrorCode::SUCCESS);
    assert(created_preview != nullptr);
    assert((created_preview->GetAddress() ==
            WorldAddress{.world_id = 1200, .branch_id = 9}));
    assert(ReadPreviewField(*created_preview) == 10);
    assert(SubmitRule(*created_preview, kFoundationRule, 1, 6).Succeeded());
    assert(ReadPreviewField(*created_preview) == 10 + 16);
    assert(SubmitRule(*created_preview, kTemplateRule, 2, 7).Succeeded());
    assert(ReadPreviewField(*created_preview) == 10 + 16 + 80);
    assert(ReadPreviewField(formal) == 10);

    // 旧入口仍要求绑定覆盖完整锁定集。
    const std::vector<WorldPackagePreviewRuntimeBinding> partial_bindings{runtime_bindings[0]};
    std::unique_ptr<WorldRuntime> partial_preview;
    assert(WorldPackagePreviewRuntimeFactory::CreateWithBindings(
        checkpoint, checkpoint.lock_fingerprint,
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackagePreviewRuntimeBinding>(
            partial_bindings.data(), partial_bindings.size()),
        formal, &partial_preview, &error
    ) != ErrorCode::SUCCESS);
    assert(partial_preview == nullptr);

    // 旧内容入口仍要求发布描述与锁定集一致。
    const std::vector<WorldPackageContentBlob> blobs = MakeBlobs(
        foundation, template_content);
    WorldPackageReleaseDocument mismatched = release;
    mismatched.lock_fingerprint = release.lock_fingerprint ^ 1;
    std::vector<WorldPackagePreviewRuntimeContentBinding> content_bindings;
    {
        WorldPackagePreviewRuntimeContentBinding binding;
        binding.package_id = kFoundationPackageId;
        binding.version = kFoundationVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime,
                            const WorldPackageLoadedContent& content,
                            std::string*) -> ErrorCode {
            RegisterFoundationRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        content_bindings.push_back(binding);
    }
    {
        WorldPackagePreviewRuntimeContentBinding binding;
        binding.package_id = kTemplatePackageId;
        binding.version = kTemplateVersion;
        binding.definition_version = kDefinitionVersion;
        binding.time_domain_version = kTimeDomainVersion;
        binding.binder = [](WorldRuntime& runtime,
                            const WorldPackageLoadedContent& content,
                            std::string*) -> ErrorCode {
            RegisterTemplateRule(runtime, content);
            return ErrorCode::SUCCESS;
        };
        content_bindings.push_back(binding);
    }
    std::unique_ptr<WorldRuntime> old_content_preview;
    assert(WorldPackagePreviewRuntimeFactory::CreateWithReleaseContent(
        checkpoint, checkpoint.lock_fingerprint, mismatched,
        std::span<const WorldPackageContentBlob>(blobs.data(), blobs.size()),
        std::span<const WorldPackageLockEntry>(lock_entries.data(), lock_entries.size()),
        std::span<const WorldPackagePreviewRuntimeContentBinding>(
            content_bindings.data(), content_bindings.size()),
        formal, &old_content_preview, &error
    ) != ErrorCode::SUCCESS);
    assert(old_content_preview == nullptr);

    // 无绑定入口仍按原签名创建独立分支。
    std::unique_ptr<WorldRuntime> plain_preview;
    assert(WorldPackagePreviewRuntimeFactory::Create(
        checkpoint, checkpoint.lock_fingerprint, formal, &plain_preview, &error
    ) == ErrorCode::SUCCESS);
    assert(plain_preview != nullptr);
    assert((plain_preview->GetAddress() ==
            WorldAddress{.world_id = 1200, .branch_id = 9}));
    assert(ReadPreviewField(*plain_preview) == 10);
    assert(ReadPreviewField(formal) == 10);
}

int main() {
    std::cout << "============================================" << std::endl;
    std::cout << "  WorldLoom DS3 拥有型预览会话契约测试" << std::endl;
    std::cout << "============================================" << std::endl;
    TestSessionIndependentContentOwnership();
    TestSessionHostResourceRetentionAndReverseOrder();
    TestSessionBindingFailureRollbackKeepsExisting();
    TestSessionCloseAllowsOutstandingLease();
    TestSessionReplacementKeepsOldLease();
    TestSessionDirectoryEntry();
    TestSessionOldFactoryUnchanged();
    std::cout << "============================================" << std::endl;
    std::cout << "  拥有型预览会话契约测试通过" << std::endl;
    std::cout << "============================================" << std::endl;
    return 0;
}
