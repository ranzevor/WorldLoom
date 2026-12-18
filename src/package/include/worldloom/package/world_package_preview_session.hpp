#pragma once

#include <worldloom/package/world_package_preview_runtime.hpp>
#include <worldloom/package/definition_runtime.hpp>

#include <mutex>
#include <stdexcept>

namespace worldloom::package {

using WorldPackagePreviewContentLease = std::shared_ptr<const WorldPackageLoadedContent>;

// 预览绑定期间由宿主登记需要跨越会话生命周期的资源。资源由 shared_ptr
// 代表，因此外部仍持有 lease 时，会话关闭不会提前析构共享资源。
class WorldPackagePreviewResourceScope {
public:
    WorldPackagePreviewResourceScope() = default;
    WorldPackagePreviewResourceScope(const WorldPackagePreviewResourceScope&) = delete;
    WorldPackagePreviewResourceScope& operator=(const WorldPackagePreviewResourceScope&) = delete;
    WorldPackagePreviewResourceScope(WorldPackagePreviewResourceScope&&) = delete;
    WorldPackagePreviewResourceScope& operator=(WorldPackagePreviewResourceScope&&) = delete;
    ~WorldPackagePreviewResourceScope() noexcept {
        Clear();
    }

    // 仅会话状态在析构时调用，用于保证明确的逆登记释放顺序。
    void Clear() noexcept {
        while (!resources_.empty()) resources_.pop_back();
    }

    [[nodiscard]] ErrorCode Retain(std::shared_ptr<const void> resource) noexcept {
        if (!resource) return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID;
        try {
            resources_.push_back(std::move(resource));
            return ErrorCode::SUCCESS;
        } catch (...) {
            return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED;
        }
    }

private:
    std::vector<std::shared_ptr<const void>> resources_;
};

using WorldPackagePreviewSessionBinder = std::function<ErrorCode(
    WorldRuntime&,
    const WorldPackagePreviewContentLease&,
    WorldPackagePreviewResourceScope&,
    std::string*
)>;

struct WorldPackagePreviewSessionBinding {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    WorldPackagePreviewSessionBinder binder;
};

enum class WorldPackagePreviewSessionStage : u8 {
    NONE = 0,
    VALIDATION,
    CONTENT_LOADING,
    RUNTIME_CREATION,
    BINDING,
    // 场景配方加载阶段，位于 BINDING 与 DELIVERY 之间。
    // 预览会话不使用此阶段，仅通用包运行时工厂的 CreateWithRelease*AndScene 入口使用。
    SCENE_LOADING,
    DELIVERY
};

struct WorldPackagePreviewSessionDiagnostic {
    u32 package_id = 0;
    WorldPackagePreviewSessionStage stage = WorldPackagePreviewSessionStage::NONE;
    ErrorCode original_code = ErrorCode::SUCCESS;
    std::string message;
};

class WorldPackagePreviewSessionFactory;

class WorldPackagePreviewSession {
private:
    struct State {
        explicit State(const WorldPackageReleaseDocument& document)
            : release_document(document) {}
        ~State() noexcept {
            runtime.reset();
            // ResourceScope 的析构按登记逆序释放；它先于 content 销毁。
            resources.Clear();
            content.clear();
        }
        WorldPackageReleaseDocument release_document;
        std::vector<WorldPackagePreviewContentLease> content;
        WorldPackagePreviewResourceScope resources;
        std::unique_ptr<WorldRuntime> runtime;
    };

public:
    class RuntimeLease {
    public:
        RuntimeLease() noexcept = default;
        RuntimeLease(const RuntimeLease&) noexcept = default;
        RuntimeLease& operator=(const RuntimeLease&) noexcept = default;
        RuntimeLease(RuntimeLease&&) noexcept = default;
        RuntimeLease& operator=(RuntimeLease&&) noexcept = default;
        ~RuntimeLease() = default;

        [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(state_); }
        [[nodiscard]] WorldRuntime& Runtime() const {
            if (!state_ || !state_->runtime) throw std::logic_error("空的预览运行时租约");
            return *state_->runtime;
        }
        [[nodiscard]] const WorldPackageReleaseDocument& ReleaseDocument() const {
            if (!state_) throw std::logic_error("空的预览运行时租约");
            return state_->release_document;
        }

    private:
        friend class WorldPackagePreviewSession;
        explicit RuntimeLease(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}
        std::shared_ptr<State> state_;
    };

    WorldPackagePreviewSession(const WorldPackagePreviewSession&) = delete;
    WorldPackagePreviewSession& operator=(const WorldPackagePreviewSession&) = delete;
    WorldPackagePreviewSession(WorldPackagePreviewSession&&) = delete;
    WorldPackagePreviewSession& operator=(WorldPackagePreviewSession&&) = delete;

    [[nodiscard]] RuntimeLease AcquireRuntime() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) return RuntimeLease{};
        return RuntimeLease(state_);
    }

    void Close() noexcept {
        std::shared_ptr<State> retired;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_) return;
            closed_ = true;
            retired = std::move(state_);
        }
        // 在锁外析构，避免资源析构回调重入会话锁。
        retired.reset();
    }

    ~WorldPackagePreviewSession() noexcept { Close(); }

private:
    friend class WorldPackagePreviewSessionFactory;
    explicit WorldPackagePreviewSession(std::shared_ptr<State> state) noexcept
        : state_(std::move(state)) {}
    mutable std::mutex mutex_;
    std::shared_ptr<State> state_;
    bool closed_ = false;
};

class WorldPackagePreviewSessionFactory {
public:
    [[nodiscard]] static ErrorCode CreateFromDefinition(
        const ::worldloom::kernel::DefinitionCatalog& catalog,
        const ::worldloom::kernel::DefinitionLease& definition,
        const ::worldloom::package::NativeRuntimeContext& context,
        std::unique_ptr<::worldloom::package::DefinitionRuntimeSession>* output,
        std::string* error_message = nullptr
    ) {
        return ::worldloom::package::DefinitionRuntimeFactory::Create(catalog, definition, context, output, error_message);
    }

    [[nodiscard]] static ErrorCode CreateWithReleaseContent(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        std::span<const WorldPackageContentBlob> content_blobs,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewSessionBinding> bindings,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldPackagePreviewSession>* output,
        std::string* error_message = nullptr,
        WorldPackagePreviewSessionDiagnostic* diagnostic = nullptr
    ) {
        if (const auto code = ValidateScalarContext(formal_runtime, output, error_message, diagnostic);
            code != ErrorCode::SUCCESS) return code;
        std::vector<WorldPackageLoadedContent> loaded;
        const ErrorCode load_code = WorldPackageReleaseContentLoader::Load(
            release_document, content_blobs, &loaded, error_message);
        return CreateLoaded(checkpoint, expected_lock_fingerprint, release_document,
                            lock_entries, bindings, loaded, formal_runtime, output,
                            load_code, error_message, diagnostic);
    }

    [[nodiscard]] static ErrorCode CreateWithReleaseDirectory(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        const std::string& content_directory,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewSessionBinding> bindings,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldPackagePreviewSession>* output,
        std::string* error_message = nullptr,
        WorldPackagePreviewSessionDiagnostic* diagnostic = nullptr
    ) {
        if (const auto code = ValidateScalarContext(formal_runtime, output, error_message, diagnostic);
            code != ErrorCode::SUCCESS) return code;
        std::vector<WorldPackageLoadedContent> loaded;
        const ErrorCode load_code = WorldPackageReleaseContentLoader::LoadFromDirectory(
            release_document, content_directory, &loaded, error_message);
        return CreateLoaded(checkpoint, expected_lock_fingerprint, release_document,
                            lock_entries, bindings, loaded, formal_runtime, output,
                            load_code, error_message, diagnostic);
    }

private:
    // null 仍是原输出错误；未支持 profile 在加载目录、内容副本和绑定资源前拒绝。
    [[nodiscard]] static ErrorCode ValidateScalarContext(const WorldRuntime& runtime,
        std::unique_ptr<WorldPackagePreviewSession>* output, std::string* error_message,
        WorldPackagePreviewSessionDiagnostic* diagnostic) {
        if (output == nullptr) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID,
                WorldPackagePreviewSessionStage::VALIDATION, 0,
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID,
                "预览会话输出不能为空", error_message, diagnostic);
        }
        if (runtime.GetProfile() != worldloom::kernel::WorldRuntimeProfile::SCALAR) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                WorldPackagePreviewSessionStage::VALIDATION, 0,
                ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
                "当前预览会话工作流尚不支持关系 profile", error_message, diagnostic);
        }
        return ErrorCode::SUCCESS;
    }

    static void ResetDiagnostic(WorldPackagePreviewSessionDiagnostic* diagnostic) noexcept {
        if (diagnostic != nullptr) {
            diagnostic->package_id = 0;
            diagnostic->stage = WorldPackagePreviewSessionStage::NONE;
            diagnostic->original_code = ErrorCode::SUCCESS;
            diagnostic->message.clear();
        }
    }

    static ErrorCode Fail(ErrorCode code, WorldPackagePreviewSessionStage stage,
                             u32 package_id, ErrorCode original,
                             const std::string& message, std::string* error_message,
                             WorldPackagePreviewSessionDiagnostic* diagnostic) {
        if (error_message != nullptr) *error_message = message;
        if (diagnostic != nullptr) {
            diagnostic->package_id = package_id;
            diagnostic->stage = stage;
            diagnostic->original_code = original;
            diagnostic->message = message;
        }
        return code;
    }

    static ErrorCode CreateLoaded(
        const WorldPackagePreviewCheckpoint& checkpoint,
        u64 expected_lock_fingerprint,
        const WorldPackageReleaseDocument& release_document,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackagePreviewSessionBinding> bindings,
        const std::vector<WorldPackageLoadedContent>& loaded,
        const WorldRuntime& formal_runtime,
        std::unique_ptr<WorldPackagePreviewSession>* output,
        ErrorCode load_code,
        std::string* error_message,
        WorldPackagePreviewSessionDiagnostic* diagnostic
    ) {
        ResetDiagnostic(diagnostic);
        if (const auto code = ValidateScalarContext(formal_runtime, output, error_message, diagnostic);
            code != ErrorCode::SUCCESS) return code;
        u32 failed_package = 0;
        const ErrorCode release_code = WorldPackagePreviewRuntimeFactory::ValidateReleaseDocument(
            expected_lock_fingerprint, release_document, lock_entries, error_message,
            &failed_package);
        if (release_code != ErrorCode::SUCCESS) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH,
                        WorldPackagePreviewSessionStage::VALIDATION, failed_package,
                        release_code, error_message ? *error_message : "发布描述校验失败",
                        error_message, diagnostic);
        }
        const ErrorCode binding_code = WorldPackagePreviewRuntimeFactory::ValidateBindings(
            expected_lock_fingerprint, lock_entries, bindings, error_message,
            &failed_package);
        if (binding_code != ErrorCode::SUCCESS) {
            return Fail(binding_code, WorldPackagePreviewSessionStage::VALIDATION,
                        failed_package, binding_code,
                        error_message ? *error_message : "预览会话绑定校验失败",
                        error_message, diagnostic);
        }
        if (load_code != ErrorCode::SUCCESS) {
            return Fail(load_code, WorldPackagePreviewSessionStage::CONTENT_LOADING, 0,
                        load_code, error_message ? *error_message : "发布内容加载失败",
                        error_message, diagnostic);
        }
        if (loaded.size() != release_document.entries.size()) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                        WorldPackagePreviewSessionStage::CONTENT_LOADING, 0,
                        ErrorCode::ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID,
                        "发布内容副本数量与发布描述不一致", error_message, diagnostic);
        }

        try {
            auto state = std::make_shared<WorldPackagePreviewSession::State>(release_document);
            state->content.reserve(loaded.size());
            for (const auto& item : loaded) {
                state->content.push_back(std::make_shared<const WorldPackageLoadedContent>(item));
            }
            std::unique_ptr<WorldRuntime> runtime;
            ErrorCode original = ErrorCode::SUCCESS;
            const ErrorCode runtime_code = WorldPackagePreviewRuntimeFactory::CreateRuntime(
                checkpoint, expected_lock_fingerprint, formal_runtime, &runtime,
                error_message, &original);
            if (runtime_code != ErrorCode::SUCCESS) {
                return Fail(runtime_code, WorldPackagePreviewSessionStage::RUNTIME_CREATION, 0,
                            original == ErrorCode::SUCCESS ? runtime_code : original,
                            error_message ? *error_message : "预览运行时创建失败",
                            error_message, diagnostic);
            }
            state->runtime = std::move(runtime);
            for (const auto& entry : lock_entries) {
                const auto bit = std::find_if(bindings.begin(), bindings.end(),
                    [&entry](const WorldPackagePreviewSessionBinding& b) {
                        return b.package_id == entry.package_id;
                    });
                const auto cit = std::find_if(state->content.begin(), state->content.end(),
                    [&entry](const WorldPackagePreviewContentLease& c) {
                        return c->package_id == entry.package_id && c->version == entry.version;
                    });
                if (bit == bindings.end() || cit == state->content.end()) {
                    return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                                WorldPackagePreviewSessionStage::BINDING, entry.package_id,
                                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID,
                                "锁定包缺少已加载内容或预览绑定", error_message, diagnostic);
                }
                std::string callback_error;
                ErrorCode code = ErrorCode::SUCCESS;
                try {
                    code = bit->binder(*state->runtime, *cit, state->resources, &callback_error);
                } catch (const std::exception& exception) {
                    callback_error = exception.what();
                    code = ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED;
                } catch (...) {
                    callback_error = "预览绑定抛出未知异常";
                    code = ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED;
                }
                if (code != ErrorCode::SUCCESS) {
                    return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED,
                                WorldPackagePreviewSessionStage::BINDING, entry.package_id,
                                code, callback_error.empty() ? "预览绑定执行失败" : callback_error,
                                error_message, diagnostic);
                }
            }
            // 构造函数是私有的；直接 new 保持工厂友元访问，不经 make_unique 的外部模板访问检查。
            auto session = std::unique_ptr<WorldPackagePreviewSession>(
                new WorldPackagePreviewSession(std::move(state)));
            *output = std::move(session);
            return ErrorCode::SUCCESS;
        } catch (const std::exception& exception) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED,
                        WorldPackagePreviewSessionStage::DELIVERY, 0,
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED,
                        exception.what(), error_message, diagnostic);
        } catch (...) {
            return Fail(ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED,
                        WorldPackagePreviewSessionStage::DELIVERY, 0,
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED,
                        "预览会话分配或交付失败", error_message, diagnostic);
        }
    }
};

} // namespace worldloom::package
