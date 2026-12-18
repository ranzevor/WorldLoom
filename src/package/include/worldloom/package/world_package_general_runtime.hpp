#pragma once

// DS3 契约 10：通用包运行时。
// 从 WPR1 发布描述直接启动一个**正式** WorldRuntime（不从任何既有正式运行时复制、
// 不产生独立分支），按锁定条目顺序执行包级正式绑定，全部成功后才把候选运行时
// 交付给宿主。失败保留 *output 原有值。
//
// 与 WorldPackagePreviewRuntimeFactory 的差异：预览工厂从正式运行时复制并切到
// 同世界新分支，本工厂构造全新空世界并直接以宿主提供的地址作为正式地址。
//
// Windows STRICT 宏规避：Windows.h 可能通过 windef.h 定义 STRICT，会破坏
// std::map/std::vector 的 <algorithm> 内建比较器，因此在引入 world_runtime.hpp
// 前后保存并恢复 STRICT 宏状态。

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/package/world_package_release.hpp>
#include <worldloom/package/world_package_preview_session.hpp>

#if defined(STRICT)
#pragma push_macro("STRICT")
#undef STRICT
#define WORLDLOOM_PACKAGE_GENERAL_RUNTIME_RESTORE_STRICT
#endif
#include <worldloom/kernel/world_runtime.hpp>
#if defined(WORLDLOOM_PACKAGE_GENERAL_RUNTIME_RESTORE_STRICT)
#pragma pop_macro("STRICT")
#undef WORLDLOOM_PACKAGE_GENERAL_RUNTIME_RESTORE_STRICT
#endif

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::package {

// 正式绑定回调：与 WorldPackagePreviewRuntimeContentBinder 同形状，但语义是
// "写入正式运行时"。内容回调只在创建候选期间借用内容，回调返回后不得保存
// content 的引用或字节地址。
using WorldPackageGeneralRuntimeBinder = std::function<ErrorCode(
    kernel::WorldRuntime&,
    const WorldPackageLoadedContent&,
    std::string*
)>;

// 单条正式绑定声明：把 (package_id, version, definition_version, time_domain_version)
// 显式绑定到发布描述里的一个条目，绑定回调负责把包内容写入正式运行时。
struct WorldPackageGeneralRuntimeBinding {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    WorldPackageGeneralRuntimeBinder binder;
};

// 宿主提供的正式运行时地址。字段与 WorldRuntime 构造函数一一对应；world_id
// 与 branch_id 由本工厂显式拒绝为 0，与 WorldAddress::IsValid() 语义对齐。
struct WorldPackageGeneralRuntimeAddress {
    u64 world_id = 0;
    u64 branch_id = 0;
    u32 time_domain = 1;
    u64 definition_version = 1;
    u64 time_domain_version = 1;
    // 保留旧宿主的无符号接口；必须位于 [0, WorldTime::max]，窄化前校验。
    u64 initial_time = 0;
};

// 结构化诊断：package_id 无法归属到单个包时使用 0；stage 复用
// WorldPackagePreviewSessionStage 的五级命名，不新造重复枚举。
struct WorldPackageGeneralRuntimeDiagnostic {
    u32 package_id = 0;
    WorldPackagePreviewSessionStage stage =
        WorldPackagePreviewSessionStage::NONE;
    ErrorCode original_code = ErrorCode::SUCCESS;
    std::string message = std::string(0, '\0');
};

namespace detail {

[[nodiscard]] inline ErrorCode Fail(
    ErrorCode code,
    const char* reason,
    std::string* error_message
) {
    if (error_message != nullptr) *error_message = reason;
    return code;
}

// 与 WorldPackagePreviewRuntimeFactory::SameLockEntry 同字段比较，但只比较
// 工厂显式校验的四个字段；source_descriptor_fingerprint 由发布描述本身
// 承担（本工厂不使用外部锁定条目对齐），role 由发布描述继承。
[[nodiscard]] inline bool SameGeneralEntry(
    const WorldPackageReleaseEntry& entry,
    u32 package_id,
    const SemVerVersionPOD& version,
    u64 definition_version,
    u64 time_domain_version
) noexcept {
    return entry.lock_entry.package_id == package_id &&
           entry.lock_entry.version == version &&
           entry.lock_entry.definition_version == definition_version &&
           entry.lock_entry.time_domain_version == time_domain_version;
}

// 校验发布描述本身可编码、条目非空、无重复包 id、无零指纹字段。返回
// ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED。
[[nodiscard]] inline ErrorCode ValidateReleaseDocument(
    const WorldPackageReleaseDocument& document,
    std::string* error_message,
    u32* failed_package_id
) {
    if (failed_package_id != nullptr) *failed_package_id = 0;
    std::vector<u8> ignored_encoding = std::vector<u8>(0);
    const ErrorCode release_validation = WorldPackageReleaseCodec::Encode(
        document,
        &ignored_encoding,
        error_message
    );
    if (release_validation != ErrorCode::SUCCESS) {
        return ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED;
    }
    if (document.entries.empty()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
            "通用包运行时发布描述为空",
            error_message
        );
    }
    if (document.lock_fingerprint == 0 || document.release_fingerprint == 0) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
            "通用包运行时发布描述指纹为零",
            error_message
        );
    }
    for (std::size_t index = 0; index < document.entries.size(); ++index) {
        const auto& entry = document.entries[index];
        if (entry.lock_entry.package_id == 0 ||
            entry.lock_entry.definition_version == 0 ||
            entry.lock_entry.time_domain_version == 0 ||
            entry.content_fingerprint == 0 ||
            entry.content_size == 0) {
            if (failed_package_id != nullptr) {
                *failed_package_id = entry.lock_entry.package_id;
            }
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
                "通用包运行时发布条目存在零值字段",
                error_message
            );
        }
        for (std::size_t other = 0; other < index; ++other) {
            if (document.entries[other].lock_entry.package_id ==
                entry.lock_entry.package_id) {
                if (failed_package_id != nullptr) {
                    *failed_package_id = entry.lock_entry.package_id;
                }
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
                    "通用包运行时发布描述存在重复包标识",
                    error_message
                );
            }
        }
    }
    return ErrorCode::SUCCESS;
}

// 校验 bindings 非空、数量与发布描述一致、每条 binding 字段非零且 binder 非空，
// 每条 binding 都能按 (package_id, version, definition_version, time_domain_version)
// 对应到 document.entries 里的一条。返回
// ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED。
[[nodiscard]] inline ErrorCode ValidateBindings(
    const WorldPackageReleaseDocument& document,
    std::span<const WorldPackageGeneralRuntimeBinding> bindings,
    std::string* error_message,
    u32* failed_package_id
) {
    if (failed_package_id != nullptr) *failed_package_id = 0;
    if (bindings.empty() || bindings.size() != document.entries.size()) {
        return Fail(
            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
            "通用包运行时绑定数量与发布描述不一致",
            error_message
        );
    }
    for (std::size_t index = 0; index < bindings.size(); ++index) {
        const WorldPackageGeneralRuntimeBinding& binding = bindings[index];
        if (binding.package_id == 0 || binding.definition_version == 0 ||
            binding.time_domain_version == 0 || !binding.binder) {
            if (failed_package_id != nullptr) {
                *failed_package_id = binding.package_id;
            }
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
                "通用包运行时绑定字段非法或回调为空",
                error_message
            );
        }
        bool matched = false;
        for (const WorldPackageReleaseEntry& entry : document.entries) {
            if (SameGeneralEntry(
                    entry,
                    binding.package_id,
                    binding.version,
                    binding.definition_version,
                    binding.time_domain_version
                )) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            if (failed_package_id != nullptr) {
                *failed_package_id = binding.package_id;
            }
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
                "通用包运行时绑定与发布描述条目不匹配",
                error_message
            );
        }
    }
    return ErrorCode::SUCCESS;
}

[[nodiscard]] inline bool IsValidAddress(
    const WorldPackageGeneralRuntimeAddress& address
) noexcept {
    return address.world_id != 0 && address.branch_id != 0 &&
           address.time_domain != 0 && address.definition_version != 0 &&
           address.time_domain_version != 0 &&
           address.initial_time <= static_cast<u64>(std::numeric_limits<kernel::WorldTime>::max());
}

}  // namespace detail

// 场景配方容量上限。
// 与 kWorldPackageMaxFieldSourceBindings（64）保持一致的容量语义。
inline constexpr std::size_t kWorldPackageMaxSceneEntities = 64;

// 场景实体配方。
// entity_id == 0 时由 WorldRuntime::CreateEntity 按 next_identity_ 自动分配；
// field_ids 是快照池中的 field_id 白名单，空表示该实体不携带任何初始字段。
// 进程内结构，不写入任何持久化格式。
struct WorldPackageSceneEntitySpec {
    u64 entity_id = 0;
    std::vector<u64> field_ids = std::vector<u64>(0);
};

// 场景配方。
// 进程内结构，不引入持久化 Codec / Store；宿主显式构造并传入工厂。
// scenario_seed 当前仅作为诊断字段透传，本工厂不做种子化派生。
struct WorldPackageSceneRecipe {
    u64 scenario_seed = 0;
    std::vector<WorldPackageSceneEntitySpec> entities = std::vector<WorldPackageSceneEntitySpec>(0);
};

// 场景加载失败诊断。
// 复用 WorldPackagePreviewSessionStage::SCENE_LOADING 作为阶段标记；
// entity_id 为 0 时无法定位到具体实体（配方级错误），field_id 为 0 时同理。
struct WorldPackageSceneLoadDiagnostic {
    u32 package_id = 0;
    u64 entity_id = 0;
    u64 field_id = 0;
    ErrorCode original_code = ErrorCode::SUCCESS;
    std::string message = std::string(0, '\0');
};

// 通用包运行时工厂：从 WPR1 发布描述启动正式 WorldRuntime。
class WorldPackageGeneralRuntimeFactory {
public:
    [[nodiscard]] static ErrorCode CreateFromDefinition(
        const ::worldloom::kernel::DefinitionCatalog& catalog,
        const ::worldloom::kernel::DefinitionLease& definition,
        const ::worldloom::package::NativeRuntimeContext& context,
        std::unique_ptr<::worldloom::package::DefinitionRuntimeSession>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode RestoreFromDefinition(
        std::span<const u8> bytes,
        const ::worldloom::kernel::DefinitionCatalog& catalog,
        const ::worldloom::package::NativeRuntimeContext& context,
        std::unique_ptr<::worldloom::package::DefinitionRuntimeSession>* output,
        std::string* error_message = nullptr
    );

    // 内存内容入口：content_inputs 与
    // WorldPackageReleaseContentLoader::Load 的入参一致，宿主必须保证 span
    // 内的字节在回调返回前有效。
    [[nodiscard]] static ErrorCode CreateWithReleaseContent(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics = nullptr,
        std::string* error_message = nullptr
    );

    // 稳定目录入口：按 package-<id>-<major>.<minor>.<patch>.bin 约定读取目录。
    [[nodiscard]] static ErrorCode CreateWithReleaseDirectory(
        const WorldPackageReleaseDocument& document,
        const std::filesystem::path& directory,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics = nullptr,
        std::string* error_message = nullptr
    );

    // 带场景配方的内存内容入口。scene_recipe 为 nullptr 或
    // entities 为空时行为等同 CreateWithReleaseContent（空运行时 + 仅 binder
    // 写入），保持向后兼容。field_content_index 传入非空指针时作为副产品
    // 生成；不写入运行时，仅供宿主后续 ExplainField 使用。manifests 非空时
    // 走 BuildFieldContentIndex 生成真实索引；为空时零候选返回空索引，
    // 占位语义自然保留。
    [[nodiscard]] static ErrorCode CreateWithReleaseContentAndScene(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics = nullptr,
        std::string* error_message = nullptr,
        WorldPackageFieldContentIndex* field_content_index = nullptr,
        std::span<const WorldPackageManifest> manifests = {}
    );

    // Explicit relation scene; existing scalar entry points retain their ABI and behavior.
    [[nodiscard]] static ErrorCode CreateWithReleaseContentAndRelationScene(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        const kernel::RelationOptions& relation_options,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics = nullptr,
        std::string* error_message = nullptr,
        WorldPackageFieldContentIndex* field_content_index = nullptr,
        std::span<const WorldPackageManifest> manifests = {}
    );

    // 带场景配方的稳定目录入口。语义同 CreateWithReleaseContentAndScene。
    [[nodiscard]] static ErrorCode CreateWithReleaseDirectoryAndScene(
        const WorldPackageReleaseDocument& document,
        const std::filesystem::path& directory,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics = nullptr,
        std::string* error_message = nullptr,
        WorldPackageFieldContentIndex* field_content_index = nullptr,
        std::span<const WorldPackageManifest> manifests = {}
    );

private:
    // 私有工具：快照池合并结果。
    // 场景池同一 field_id 按锁定顺序后者覆盖前者；内容索引另保留逐包贡献。
    struct FieldPoolEntry {
        // 内部快照池通过可抛出复制扩容，不进入 bytes 调试代理的 noexcept 移动。
        FieldPoolEntry() = default;
        FieldPoolEntry(const FieldPoolEntry&) = default;
        FieldPoolEntry& operator=(const FieldPoolEntry&) = default;
        u32 package_id = 0;
        SemVerVersionPOD package_version{};
        u64 content_fingerprint = 0;
        WorldPackageFieldValueSnapshot snapshot;
    };

    // 私有工具：把 WorldPackageFieldValueSnapshot 映射到
    // kernel::PropertyValue。映射失败返回 false 并写入 error_message。
    // NONE 不写入 initial_fields（跳过）；BYTES 无映射（PropertyValue 不支持
    // 不透明字节），返回 false 走 TYPE_UNSUPPORTED 错误路径。
    [[nodiscard]] static bool MapFieldValueToPropertyValue(
        const WorldPackageFieldValueSnapshot& snapshot,
        kernel::PropertyValue* output,
        std::string* error_message
    );

    // 私有工具：解析并合并所有已加载内容的 WLP1 快照池。
    // 按 document.entries 锁定顺序遍历；同一 field_id 后者覆盖前者。
    // 失败时返回错误码；调用方只使用成功构造的局部结果。
    [[nodiscard]] static ErrorCode MergeFieldSets(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageLoadedContent> loaded,
        std::vector<FieldPoolEntry>* snapshot_pool,
        std::vector<FieldPoolEntry>* contributions,
        u32* failed_package_id,
        std::string* error_message
    );

    // 私有工具：校验场景配方容量与实体唯一性。
    // 返回错误码或 SUCCESS；entity_id / field_id 用于诊断定位。
    [[nodiscard]] static ErrorCode ValidateSceneRecipe(
        const WorldPackageSceneRecipe* scene_recipe,
        WorldPackageSceneLoadDiagnostic* diagnostic_out,
        std::string* error_message
    );

    // 私有工具：把场景配方写入候选运行时。
    // 遍历 entities，构造 initial_fields 并调 CreateEntity；失败时保持
    // candidate 部分状态（不回滚已写入实体）。
    [[nodiscard]] static ErrorCode LoadSceneEntities(
        kernel::WorldRuntime& candidate,
        const WorldPackageSceneRecipe& scene_recipe,
        std::span<const FieldPoolEntry> snapshot_pool,
        WorldPackageSceneLoadDiagnostic* diagnostic_out,
        std::string* error_message
    );

    // 四个公开入口共用校验、加载、构造、绑定、异常处理和最终交付。
    // 普通入口传入空场景/索引；可选场景阶段仅在配方有实体，或请求索引且
    // manifests 非空时执行。无场景且无需索引快照时不解析 WLP1。
    // 运行时与索引始终保留为本地候选，所有阶段成功后才交付给宿主。
    // loader 仅在本次调用同步执行，入口可借用文档/目录，不复制后再移动
    // 带容器的 const 捕获；返回的运行时不持有此加载器或其输入引用。
    template <typename Loader>
    [[nodiscard]] static ErrorCode CreateRuntimeCore(
        const WorldPackageReleaseDocument& document,
        Loader&& loader,
        const WorldPackageGeneralRuntimeAddress& address,
        std::span<const WorldPackageGeneralRuntimeBinding> bindings,
        const WorldPackageSceneRecipe* scene_recipe,
        std::unique_ptr<kernel::WorldRuntime>* output,
        std::vector<WorldPackageGeneralRuntimeDiagnostic>* diagnostics_out,
        std::string* error_message,
        WorldPackageFieldContentIndex* field_content_index,
        std::span<const WorldPackageManifest> manifests,
        const kernel::RelationOptions* relation_options = nullptr
    ) {
        using namespace worldloom::kernel;
        auto MarkFail = [&](
            WorldPackagePreviewSessionStage stage,
            u32 package_id,
            ErrorCode code,
            const std::string& message,
            ErrorCode original_code = ErrorCode::SUCCESS
        ) {
            if (diagnostics_out != nullptr) {
                diagnostics_out->push_back(WorldPackageGeneralRuntimeDiagnostic{
                    .package_id = package_id,
                    .stage = stage,
                    .original_code = original_code != ErrorCode::SUCCESS
                        ? original_code
                        : code,
                    .message = message
                });
            }
            return code;
        };

        // ---- VALIDATION 阶段 ----
        if (!detail::IsValidAddress(address)) {
            return MarkFail(
                WorldPackagePreviewSessionStage::VALIDATION,
                0,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
                "通用包运行时地址字段非法"
            );
        }
        if (relation_options != nullptr &&
            RelationModel::ValidateOptions(*relation_options, error_message) != ErrorCode::SUCCESS) {
            return MarkFail(WorldPackagePreviewSessionStage::VALIDATION, 0,
                ErrorCode::ERR_WORLD_DEFINITION_INVALID, "invalid relation scene declaration");
        }
        u32 failed_package_id = 0;
        const ErrorCode doc_code = detail::ValidateReleaseDocument(
            document, error_message, &failed_package_id);
        if (doc_code != ErrorCode::SUCCESS) {
            return MarkFail(
                WorldPackagePreviewSessionStage::VALIDATION,
                failed_package_id,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
                error_message != nullptr ? *error_message : ""
            );
        }
        const ErrorCode binding_code = detail::ValidateBindings(
            document, bindings, error_message, &failed_package_id);
        if (binding_code != ErrorCode::SUCCESS) {
            return MarkFail(
                WorldPackagePreviewSessionStage::VALIDATION,
                failed_package_id,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED,
                error_message != nullptr ? *error_message : ""
            );
        }

        // ---- CONTENT_LOADING 阶段 ----
        std::vector<WorldPackageLoadedContent> loaded = std::vector<WorldPackageLoadedContent>(0);
        std::string inner_error = std::string(0, '\0');
        const ErrorCode load_code = loader(&loaded, &inner_error);
        if (load_code != ErrorCode::SUCCESS) {
            if (error_message != nullptr) *error_message = inner_error;
            return MarkFail(
                WorldPackagePreviewSessionStage::CONTENT_LOADING,
                0,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED,
                inner_error
            );
        }
        if (loaded.size() != document.entries.size()) {
            if (error_message != nullptr) {
                *error_message = "通用包运行时加载内容数量与发布描述不一致";
            }
            return MarkFail(
                WorldPackagePreviewSessionStage::CONTENT_LOADING,
                0,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED,
                "通用包运行时加载内容数量与发布描述不一致"
            );
        }

        // ---- RUNTIME_CREATION 阶段 ----
        try {
            WorldAddress world_address{};
            world_address.world_id = address.world_id;
            world_address.branch_id = address.branch_id;
            std::unique_ptr<WorldRuntime> candidate;
            if (relation_options != nullptr) {
                candidate = std::make_unique<WorldRuntime>(world_address,
                    static_cast<TimeDomainId>(address.time_domain),
                    static_cast<WorldTime>(address.initial_time),
                    static_cast<DefinitionVersion>(address.definition_version),
                    static_cast<TimeDomainVersion>(address.time_domain_version), *relation_options);
            } else {
                candidate = std::make_unique<WorldRuntime>(
                world_address,
                static_cast<TimeDomainId>(address.time_domain),
                static_cast<WorldTime>(address.initial_time),
                static_cast<DefinitionVersion>(address.definition_version),
                static_cast<TimeDomainVersion>(address.time_domain_version)
            );
            }

            // ---- BINDING 阶段 ----
            for (const WorldPackageReleaseEntry& entry : document.entries) {
                const WorldPackageLoadedContent* content = nullptr;
                for (const WorldPackageLoadedContent& candidate_content : loaded) {
                    if (candidate_content.package_id == entry.lock_entry.package_id &&
                        candidate_content.version == entry.lock_entry.version) {
                        content = &candidate_content;
                        break;
                    }
                }
                const WorldPackageGeneralRuntimeBinding* binding = nullptr;
                for (const WorldPackageGeneralRuntimeBinding& candidate_binding :
                     bindings) {
                    if (candidate_binding.package_id == entry.lock_entry.package_id &&
                        candidate_binding.version == entry.lock_entry.version &&
                        candidate_binding.definition_version ==
                            entry.lock_entry.definition_version &&
                        candidate_binding.time_domain_version ==
                            entry.lock_entry.time_domain_version) {
                        binding = &candidate_binding;
                        break;
                    }
                }
                if (content == nullptr || binding == nullptr) {
                    return MarkFail(
                        WorldPackagePreviewSessionStage::BINDING,
                        entry.lock_entry.package_id,
                        ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED,
                        "通用包运行时绑定缺少对应内容或声明"
                    );
                }
                std::string callback_error = std::string(0, '\0');
                try {
                    const ErrorCode binding_result =
                        binding->binder(*candidate, *content, &callback_error);
                    if (binding_result != ErrorCode::SUCCESS) {
                        if (error_message != nullptr) *error_message = callback_error;
                        return MarkFail(
                            WorldPackagePreviewSessionStage::BINDING,
                            entry.lock_entry.package_id,
                            ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED,
                            callback_error,
                            binding_result
                        );
                    }
                } catch (const std::exception& exception) {
                    if (error_message != nullptr) *error_message = exception.what();
                    return MarkFail(
                        WorldPackagePreviewSessionStage::BINDING,
                        entry.lock_entry.package_id,
                        ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED,
                        exception.what(),
                        ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED
                    );
                } catch (...) {
                    if (error_message != nullptr) {
                        *error_message = "通用包运行时绑定回调抛出未识别异常";
                    }
                    return MarkFail(
                        WorldPackagePreviewSessionStage::BINDING,
                        entry.lock_entry.package_id,
                        ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED,
                        "通用包运行时绑定回调抛出未识别异常",
                        ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED
                    );
                }
            }

            // ---- SCENE_LOADING 阶段 ----
            // 进入条件：场景配方激活（有实体），或请求索引副产物且 manifests
            // 非空（需要解析逐包快照供来源索引使用）。
            // 两个条件都不满足时跳过，保持既有空运行时语义。
            const bool scene_active = scene_recipe != nullptr &&
                                      !scene_recipe->entities.empty();
            const bool index_requested = field_content_index != nullptr;
            const bool index_needs_pool = index_requested && !manifests.empty();
            WorldPackageFieldContentIndex candidate_content_index;
            if (scene_active || index_needs_pool) {
                if (scene_active) {
                    WorldPackageSceneLoadDiagnostic scene_diagnostic{};
                    const ErrorCode validate_code = ValidateSceneRecipe(
                        scene_recipe, &scene_diagnostic, error_message);
                    if (validate_code != ErrorCode::SUCCESS) {
                        return MarkFail(
                            WorldPackagePreviewSessionStage::SCENE_LOADING,
                            0,
                            validate_code,
                            scene_diagnostic.message,
                            scene_diagnostic.original_code
                        );
                    }
                }
                std::vector<FieldPoolEntry> snapshot_pool = std::vector<FieldPoolEntry>(0);
                std::vector<FieldPoolEntry> contributions = std::vector<FieldPoolEntry>(0);
                const ErrorCode merge_code = MergeFieldSets(
                    document, loaded, &snapshot_pool,
                    index_requested && !manifests.empty() ? &contributions : nullptr,
                    &failed_package_id, error_message);
                if (merge_code != ErrorCode::SUCCESS) {
                    return MarkFail(
                        WorldPackagePreviewSessionStage::SCENE_LOADING,
                        failed_package_id,
                        merge_code,
                        error_message != nullptr ? *error_message : ""
                    );
                }
                if (scene_active) {
                    WorldPackageSceneLoadDiagnostic scene_diagnostic{};
                    const ErrorCode load_scene_code = LoadSceneEntities(
                        *candidate, *scene_recipe, snapshot_pool,
                        &scene_diagnostic, error_message);
                    if (load_scene_code != ErrorCode::SUCCESS) {
                        return MarkFail(
                            WorldPackagePreviewSessionStage::SCENE_LOADING,
                            0,
                            load_scene_code,
                            scene_diagnostic.message,
                            scene_diagnostic.original_code
                        );
                    }
                }

                // ---- 可选：字段内容索引副产品 ----
                // manifests 非空时先生成声明与提供包元数据，再从逐包 WLP1
                // 贡献附值；不能把合并后的单个场景值复制到所有来源。
                // manifests 为空时返回空索引。
                if (index_needs_pool) {
                    std::vector<WorldPackageLockEntry> lock_entries = std::vector<WorldPackageLockEntry>(0);
                    lock_entries.reserve(document.entries.size());
                    for (const WorldPackageReleaseEntry& entry :
                         document.entries) {
                        lock_entries.push_back(entry.lock_entry);
                    }
                    std::string index_error = std::string(0, '\0');
                    WorldPackageDiagnostic index_diagnostic{};
                    const ErrorCode index_code =
                        WorldPackageContentIndex::BuildFieldContentIndex(
                            manifests,
                            lock_entries,
                            document.entries,
                            nullptr,
                            &candidate_content_index,
                            &index_error,
                            &index_diagnostic
                        );
                    if (index_code != ErrorCode::SUCCESS) {
                        if (error_message != nullptr) *error_message = index_error;
                        return MarkFail(
                            WorldPackagePreviewSessionStage::SCENE_LOADING,
                            0,
                            index_code,
                            index_error
                        );
                    }
                    for (WorldPackageFieldContentIndexEntry& index_entry :
                         candidate_content_index.entries) {
                        for (const FieldPoolEntry& contribution : contributions) {
                            if (contribution.package_id != index_entry.package_id ||
                                contribution.package_version != index_entry.package_version ||
                                contribution.content_fingerprint != index_entry.content_fingerprint ||
                                contribution.snapshot.field_id != index_entry.field_id) {
                                continue;
                            }
                            index_entry.value = contribution.snapshot;
                            index_entry.value_fingerprint =
                                contribution.snapshot.value_fingerprint;
                            index_entry.has_value = true;
                            break;
                        }
                    }
                    if (scene_active) {
                        for (const WorldPackageSceneEntitySpec& entity :
                             scene_recipe->entities) {
                            for (u64 field_id : entity.field_ids) {
                                const auto effective = std::find_if(
                                    snapshot_pool.begin(), snapshot_pool.end(),
                                    [field_id](const FieldPoolEntry& entry) {
                                        return entry.snapshot.field_id == field_id;
                                    }
                                );
                                if (effective == snapshot_pool.end()) continue;
                                const bool explained = std::any_of(
                                    candidate_content_index.entries.begin(),
                                    candidate_content_index.entries.end(),
                                    [&](const WorldPackageFieldContentIndexEntry& entry) {
                                        return entry.field_id == field_id &&
                                               entry.package_id == effective->package_id &&
                                               entry.package_version == effective->package_version &&
                                               entry.content_fingerprint ==
                                                   effective->content_fingerprint &&
                                               entry.has_value;
                                    }
                                );
                                if (!explained) {
                                    const std::string message =
                                        "场景字段最终值缺少对应内容来源：field_id=" +
                                        std::to_string(field_id);
                                    if (error_message != nullptr) *error_message = message;
                                    return MarkFail(
                                        WorldPackagePreviewSessionStage::SCENE_LOADING,
                                        effective->package_id,
                                        ErrorCode::ERR_WORLD_PACKAGE_CONTENT_INDEX_INVALID,
                                        message
                                    );
                                }
                            }
                        }
                    }
                }
            }

            // ---- DELIVERY 阶段 ----
            if (index_requested) *field_content_index = std::move(candidate_content_index);
            *output = std::move(candidate);
            return ErrorCode::SUCCESS;
        } catch (const std::exception& exception) {
            if (error_message != nullptr) *error_message = exception.what();
            return MarkFail(
                WorldPackagePreviewSessionStage::RUNTIME_CREATION,
                0,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
                exception.what()
            );
        } catch (...) {
            if (error_message != nullptr) {
                *error_message = "通用包运行时构造抛出未识别异常";
            }
            return MarkFail(
                WorldPackagePreviewSessionStage::RUNTIME_CREATION,
                0,
                ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID,
                "通用包运行时构造抛出未识别异常"
            );
        }
    }
};

}  // namespace worldloom::package
