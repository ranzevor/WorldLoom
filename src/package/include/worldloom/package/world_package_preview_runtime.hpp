#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_preview.hpp>
#include <worldloom/package/world_package_release.hpp>

// Windows SDK 会把 STRICT 定义成宏，而运行时枚举也使用该枚举项名称。
// 包头可以在运行时头之前被包含，因此只在解析该头时暂时隐藏宏。
#if defined(STRICT)
#pragma push_macro("STRICT")
#undef STRICT
#define WORLDLOOM_PACKAGE_PREVIEW_RUNTIME_RESTORE_STRICT
#endif
#include <worldloom/kernel/world_runtime.hpp>
#if defined(WORLDLOOM_PACKAGE_PREVIEW_RUNTIME_RESTORE_STRICT)
#pragma pop_macro("STRICT")
#undef WORLDLOOM_PACKAGE_PREVIEW_RUNTIME_RESTORE_STRICT
#endif

#include <algorithm>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::package {

using worldloom::core::ErrorCode;
using worldloom::core::u32;
using worldloom::core::u8;
using worldloom::core::u64;
using worldloom::kernel::WorldAddress;
using worldloom::kernel::WorldRuntime;

// 回调只接收已经复制的预览运行时；它可以注册规则或建立预览专属的初始
// 内容，但不能通过该接口取得正式运行时。回调身份不进入检查点字节格式。
using WorldPackagePreviewRuntimeBinder = std::function<ErrorCode(
    WorldRuntime&,
    std::string*
)>;

// 内容绑定回调只在预览运行时创建期间借用已经校验的内容副本；回调返回后
// 不得保存 `content` 的引用或其字节地址。内容不会进入正式运行时。
using WorldPackagePreviewRuntimeContentBinder = std::function<ErrorCode(
    WorldRuntime&,
    const WorldPackageLoadedContent&,
    std::string*
)>;

struct WorldPackagePreviewRuntimeBinding {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    WorldPackagePreviewRuntimeBinder binder;
};

struct WorldPackagePreviewRuntimeContentBinding {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    WorldPackagePreviewRuntimeContentBinder binder;
};

// 预览运行时工厂只负责把作者检查点接到一个独立的同世界分支。
// 规则回调和包内容不随检查点复制，宿主必须按锁定定义重新注册规则。
class WorldPackagePreviewRuntimeFactory {
public:
    [[nodiscard]] static ErrorCode Create(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) {
        return CreateRuntime(checkpoint, expected_lock_fingerprint, formal_runtime,
                             output, error_message, nullptr);
    }

private:
    friend class WorldPackagePreviewSessionFactory;

    // 旧预览格式只描述标量分支；外层加载入口和 friend 复制路径共用此边界。
    [[nodiscard]] static ErrorCode RequireScalarRuntime(const WorldRuntime& runtime,
        std::string* error_message, ErrorCode* original_code = nullptr) {
        if (runtime.GetProfile() == worldloom::kernel::WorldRuntimeProfile::SCALAR) return ErrorCode::SUCCESS;
        if (original_code != nullptr) *original_code = ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
            "当前预览工作流尚不支持关系 profile", error_message);
    }

    // 会话工厂复用复制路径，同时保留编码、导出和恢复阶段的原始错误。
    [[nodiscard]] static ErrorCode CreateRuntime(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message,
        ErrorCode* original_code
    ) {
        if (original_code != nullptr) *original_code = ErrorCode::SUCCESS;
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID,
                "预览运行时输出不能为空",
                error_message
            );
        }

        if (const auto code = RequireScalarRuntime(formal_runtime, error_message, original_code);
            code != ErrorCode::SUCCESS) return code;

        // 失败时不覆盖调用方已有的指针。编码器的严格校验与预览文件格式
        // 共用同一组身份、版本和查询集合边界。
        std::vector<u8> ignored_encoding;
        const ErrorCode checkpoint_validation = WorldPackagePreviewCodec::Encode(
            checkpoint,
            &ignored_encoding,
            error_message
        );
        if (checkpoint_validation != ErrorCode::SUCCESS) {
            if (original_code != nullptr) *original_code = checkpoint_validation;
            return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID;
        }
        if (expected_lock_fingerprint == 0 ||
            expected_lock_fingerprint != checkpoint.lock_fingerprint) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                "预览检查点锁定指纹与当前锁定集不一致",
                error_message
            );
        }

        const WorldAddress formal_address = formal_runtime.GetAddress();
        if (!formal_address.IsValid() || checkpoint.world_id != formal_address.world_id ||
            checkpoint.time_domain != formal_runtime.GetTimeDomain() ||
            checkpoint.definition_version != formal_runtime.GetDefinitionVersion() ||
            checkpoint.time_domain_version != formal_runtime.GetTimeDomainVersion()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                "预览检查点与正式运行时的世界、时间域或定义版本不一致",
                error_message
            );
        }

        const WorldAddress preview_address{
            .world_id = checkpoint.world_id,
            .branch_id = checkpoint.branch_id
        };
        if (!preview_address.IsValid() ||
            preview_address.branch_id == formal_address.branch_id) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                "预览分支必须属于同一世界且不同于正式分支",
                error_message
            );
        }

        try {
            worldloom::kernel::WorldCheckpoint branch_checkpoint;
            const ErrorCode export_code = formal_runtime.ExportCheckpointForBranch(
                preview_address,
                &branch_checkpoint,
                error_message
            );
            if (export_code != ErrorCode::SUCCESS) {
                if (original_code != nullptr) *original_code = export_code;
                return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH;
            }
            if (branch_checkpoint.address != preview_address ||
                branch_checkpoint.time_domain != checkpoint.time_domain ||
                branch_checkpoint.definition_version != checkpoint.definition_version ||
                branch_checkpoint.time_domain_version != checkpoint.time_domain_version) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                    "复制出的预览检查点元数据与作者检查点不一致",
                    error_message
                );
            }

            auto preview_runtime = std::make_unique<WorldRuntime>(
                preview_address,
                checkpoint.time_domain,
                branch_checkpoint.time,
                checkpoint.definition_version,
                checkpoint.time_domain_version
            );
            const ErrorCode restore_code = preview_runtime->RestoreCheckpoint(
                branch_checkpoint,
                error_message
            );
            if (restore_code != ErrorCode::SUCCESS) {
                if (original_code != nullptr) *original_code = restore_code;
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED,
                    "预览运行时无法恢复独立分支检查点",
                    error_message
                );
            }

            // 校验与恢复全部成功后交换候选输出。
            *output = std::move(preview_runtime);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED,
                "预览运行时分配或复制失败",
                error_message
            );
        }
    }

public:
    [[nodiscard]] static ErrorCode CreateWithBindings(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewRuntimeBinding> bindings,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID,
                "预览运行时绑定输出不能为空",
                error_message
            );
        }
        if (const auto code = RequireScalarRuntime(formal_runtime, error_message);
            code != ErrorCode::SUCCESS) return code;
        const ErrorCode binding_validation = ValidateBindings(
            expected_lock_fingerprint,
            lock_entries,
            bindings,
            error_message
        );
        if (binding_validation != ErrorCode::SUCCESS) return binding_validation;

        // 先在局部候选运行时上完成复制和绑定，所有步骤成功后才交付给调用方。
        std::unique_ptr<WorldRuntime> candidate;
        const ErrorCode create_code = Create(
            checkpoint,
            expected_lock_fingerprint,
            formal_runtime,
            &candidate,
            error_message
        );
        if (create_code != ErrorCode::SUCCESS) return create_code;

        try {
            for (const WorldPackageLockEntry& entry : lock_entries) {
                const auto binding_it = std::find_if(
                    bindings.begin(),
                    bindings.end(),
                    [&entry](const WorldPackagePreviewRuntimeBinding& binding) {
                        return binding.package_id == entry.package_id;
                    }
                );
                if (binding_it == bindings.end() || !binding_it->binder) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                        "锁定包缺少可执行的预览绑定",
                        error_message
                    );
                }
                const ErrorCode bind_code = binding_it->binder(*candidate, error_message);
                if (bind_code != ErrorCode::SUCCESS) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED,
                        "锁定包预览绑定执行失败",
                        error_message
                    );
                }
            }
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED,
                "锁定包预览绑定分配或执行失败",
                error_message
            );
        }

        *output = std::move(candidate);
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode CreateWithReleaseContent(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        std::span<const WorldPackageContentBlob> content_blobs,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewRuntimeContentBinding> bindings,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID,
                "预览运行时内容绑定输出不能为空",
                error_message
            );
        }
        if (const auto code = RequireScalarRuntime(formal_runtime, error_message);
            code != ErrorCode::SUCCESS) return code;
        const ErrorCode release_validation = ValidateReleaseDocument(
            expected_lock_fingerprint,
            release_document,
            lock_entries,
            error_message
        );
        if (release_validation != ErrorCode::SUCCESS) return release_validation;

        std::vector<WorldPackageLoadedContent> loaded_content;
        const ErrorCode load_code = WorldPackageReleaseContentLoader::Load(
            release_document,
            content_blobs,
            &loaded_content,
            error_message
        );
        if (load_code != ErrorCode::SUCCESS) return load_code;
        return CreateWithLoadedContent(
            checkpoint,
            expected_lock_fingerprint,
            release_document,
            lock_entries,
            bindings,
            std::span<const WorldPackageLoadedContent>(
                loaded_content.data(),
                loaded_content.size()
            ),
            formal_runtime,
            output,
            error_message
        );
    }

    [[nodiscard]] static ErrorCode CreateWithReleaseDirectory(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        const std::string& content_directory,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewRuntimeContentBinding> bindings,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID,
                "预览运行时内容绑定输出不能为空",
                error_message
            );
        }
        if (const auto code = RequireScalarRuntime(formal_runtime, error_message);
            code != ErrorCode::SUCCESS) return code;

        const ErrorCode release_validation = ValidateReleaseDocument(
            expected_lock_fingerprint,
            release_document,
            lock_entries,
            error_message
        );
        if (release_validation != ErrorCode::SUCCESS) return release_validation;

        std::vector<WorldPackageLoadedContent> loaded_content;
        const ErrorCode load_code = WorldPackageReleaseContentLoader::LoadFromDirectory(
            release_document,
            content_directory,
            &loaded_content,
            error_message
        );
        if (load_code != ErrorCode::SUCCESS) return load_code;
        return CreateWithLoadedContent(
            checkpoint,
            expected_lock_fingerprint,
            release_document,
            lock_entries,
            bindings,
            std::span<const WorldPackageLoadedContent>(
                loaded_content.data(),
                loaded_content.size()
            ),
            formal_runtime,
            output,
            error_message
        );
    }

private:
    [[nodiscard]] static ErrorCode ValidateReleaseDocument(
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::string* error_message,
        u32* failed_package_id = nullptr
    ) {
        if (failed_package_id != nullptr) *failed_package_id = 0;
        std::vector<u8> ignored_encoding;
        const ErrorCode release_validation = WorldPackageReleaseCodec::Encode(
            release_document,
            &ignored_encoding,
            error_message
        );
        if (release_validation != ErrorCode::SUCCESS) return release_validation;
        if (release_document.lock_fingerprint != expected_lock_fingerprint ||
            lock_entries.size() != release_document.entries.size()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                "预览内容发布描述与当前锁定集不一致",
                error_message
            );
        }
        for (std::size_t index = 0; index < lock_entries.size(); ++index) {
            if (!SameLockEntry(lock_entries[index], release_document.entries[index].lock_entry)) {
                if (failed_package_id != nullptr) {
                    *failed_package_id = lock_entries[index].package_id;
                }
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                    "预览内容发布条目未按当前锁定顺序绑定",
                    error_message
                );
            }
        }
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode CreateWithLoadedContent(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewRuntimeContentBinding> bindings,
        std::span<const WorldPackageLoadedContent> loaded_content,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldRuntime>* output,
        std::string* error_message
    ) {
        if (const auto code = RequireScalarRuntime(formal_runtime, error_message);
            code != ErrorCode::SUCCESS) return code;
        if (loaded_content.size() != release_document.entries.size()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                "预览内容副本数量与发布描述不一致",
                error_message
            );
        }

        try {
            std::vector<WorldPackagePreviewRuntimeBinding> runtime_bindings;
            runtime_bindings.reserve(bindings.size());
            const std::span<const WorldPackagePreviewRuntimeContentBinding> binding_span =
                bindings;
            for (std::size_t binding_index = 0; binding_index < bindings.size(); ++binding_index) {
                const WorldPackagePreviewRuntimeContentBinding& content_binding =
                    bindings[binding_index];
                WorldPackagePreviewRuntimeBinding runtime_binding{
                    .package_id = content_binding.package_id,
                    .version = content_binding.version,
                    .definition_version = content_binding.definition_version,
                    .time_domain_version = content_binding.time_domain_version,
                    .binder = {}
                };
                if (content_binding.binder) {
                    runtime_binding.binder = [
                        loaded_content,
                        binding_span,
                        binding_index
                    ](WorldRuntime& runtime, std::string* callback_error) {
                        const WorldPackagePreviewRuntimeContentBinding& binding =
                            binding_span[binding_index];
                        const auto content_it = std::find_if(
                            loaded_content.begin(),
                            loaded_content.end(),
                            [&binding](const WorldPackageLoadedContent& content) {
                                return content.package_id == binding.package_id &&
                                       content.version == binding.version;
                            }
                        );
                        if (content_it == loaded_content.end()) {
                            if (callback_error != nullptr) {
                                *callback_error = "预览绑定缺少已校验的世界包内容";
                            }
                            return ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE;
                        }
                        return binding.binder(runtime, *content_it, callback_error);
                    };
                }
                runtime_bindings.push_back(std::move(runtime_binding));
            }

            return CreateWithBindings(
                checkpoint,
                expected_lock_fingerprint,
                lock_entries,
                std::span<const WorldPackagePreviewRuntimeBinding>(
                    runtime_bindings.data(),
                    runtime_bindings.size()
                ),
                formal_runtime,
                output,
                error_message
            );
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED,
                "预览内容绑定分配或执行失败",
                error_message
            );
        }
    }

    [[nodiscard]] static bool SameLockEntry(
        const WorldPackageLockEntry& left,
        const WorldPackageLockEntry& right
    ) noexcept {
        return left.package_id == right.package_id && left.version == right.version &&
               left.role == right.role &&
               left.definition_version == right.definition_version &&
               left.time_domain_version == right.time_domain_version &&
               left.source_descriptor_fingerprint == right.source_descriptor_fingerprint;
    }

    template <typename Binding>
    [[nodiscard]] static ErrorCode ValidateBindings(
        u64 expected_lock_fingerprint,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const Binding> bindings,
        std::string* error_message,
        u32* failed_package_id = nullptr
    ) {
        if (failed_package_id != nullptr) *failed_package_id = 0;
        if (expected_lock_fingerprint == 0 || lock_entries.empty() ||
            lock_entries.size() != bindings.size() ||
            lock_entries.size() > kWorldPackageMaxManifests) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                "预览绑定必须覆盖非空且容量合法的锁定集",
                error_message
            );
        }
        if (ComputeWorldPackageLockFingerprint(lock_entries) != expected_lock_fingerprint) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                "预览绑定使用的锁定集指纹与当前锁定指纹不一致",
                error_message
            );
        }

        for (std::size_t entry_index = 0; entry_index < lock_entries.size(); ++entry_index) {
            const WorldPackageLockEntry& entry = lock_entries[entry_index];
            if (failed_package_id != nullptr) *failed_package_id = entry.package_id;
            const u8 role = static_cast<u8>(entry.role);
            if (entry.package_id == 0 || entry.definition_version == 0 ||
                entry.time_domain_version == 0 || entry.source_descriptor_fingerprint == 0 ||
                role < static_cast<u8>(WorldPackageRole::FOUNDATION) ||
                role > static_cast<u8>(WorldPackageRole::PRESENTATION)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                    "预览绑定使用的锁定条目元数据无效",
                    error_message
                );
            }
            for (std::size_t previous = 0; previous < entry_index; ++previous) {
                if (lock_entries[previous].package_id == entry.package_id) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                        "预览绑定锁定集包含重复包标识",
                        error_message
                    );
                }
            }
        }

        for (std::size_t binding_index = 0; binding_index < bindings.size(); ++binding_index) {
            const Binding& binding = bindings[binding_index];
            if (failed_package_id != nullptr) *failed_package_id = binding.package_id;
            if (binding.package_id == 0 || binding.definition_version == 0 ||
                binding.time_domain_version == 0 || !binding.binder) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                    "预览绑定缺少包标识、版本或回调",
                    error_message
                );
            }
            for (std::size_t previous = 0; previous < binding_index; ++previous) {
                if (bindings[previous].package_id == binding.package_id) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                        "预览绑定包含重复包标识",
                        error_message
                    );
                }
            }

            bool found = false;
            for (const WorldPackageLockEntry& entry : lock_entries) {
                if (entry.package_id != binding.package_id) continue;
                found = true;
                if (entry.version != binding.version ||
                    entry.definition_version != binding.definition_version ||
                    entry.time_domain_version != binding.time_domain_version) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                        "预览绑定版本与锁定条目不一致",
                        error_message
                    );
                }
                break;
            }
            if (!found) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                    "预览绑定包不在锁定集内",
                    error_message
                );
            }
        }
        if (failed_package_id != nullptr) *failed_package_id = 0;
        return ErrorCode::SUCCESS;
    }

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    ) {
        if (error_message != nullptr) *error_message = message;
        return code;
    }
};

} // namespace worldloom::package
