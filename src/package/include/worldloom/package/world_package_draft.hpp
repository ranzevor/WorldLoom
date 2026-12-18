#pragma once

#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_preview.hpp>

#include <algorithm>
#include <deque>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace worldloom::package {

inline constexpr u32 kWorldPackageDraftSchemaVersion = 1;
// 当前进程内撤销与重做合计额度；满额显式拒绝，不静默丢弃作者历史。
inline constexpr std::size_t kWorldPackageDraftMaxHistoryEntries = 128;

// 草稿文档只保存作者清单和修订，不保存已解析锁定集；读取后必须重新锁定。
struct WorldPackageDraftDocument {
    u32 schema_version = kWorldPackageDraftSchemaVersion;
    u64 draft_id = 1;
    u64 revision = 1;
    std::vector<WorldPackageManifest> manifests = std::vector<WorldPackageManifest>(0);
};

// 冲突解决策略：策略由宿主显式提供，本契约不做自动填充。
// KEEP_LOCAL / KEEP_REMOTE 在真实冲突时选择对应整份候选，包括明确删除；
// REJECT 使合并返回 ERR_WORLD_PACKAGE_DRAFT_MERGE_CONFLICT。
enum class WorldPackageDraftMergeStrategy : u8 {
    KEEP_LOCAL  = 0,
    KEEP_REMOTE = 1,
    REJECT      = 2
};

// NONE 表示三方一致或单侧修改；其余类别表示双方分别作出不同修改。
enum class WorldPackageDraftMergeConflictKind : u8 {
    NONE                = 0,
    VERSION_CONFLICT    = 1,
    DEPENDENCY_CONFLICT = 2,
    FIELD_SOURCE_CONFLICT = 3,
    ROLE_CONFLICT       = 4,
    METADATA_CONFLICT   = 5,
    DELETE_MODIFY_CONFLICT = 6
};

// 单个 package_id 的合并结果诊断；进程内结构，不写入 WLD1。
struct WorldPackageDraftMergeDiagnostic {
    u32 package_id = 0;
    WorldPackageDraftMergeConflictKind conflict_kind = WorldPackageDraftMergeConflictKind::NONE;
    // 各侧真实版本；单侧修改时可以不同，缺失的一侧保留零值。
    SemVerVersionPOD base_version{};
    SemVerVersionPOD local_version{};
    SemVerVersionPOD remote_version{};
    // 实际选中版本；明确删除时 selected=false 且版本保持零值。
    SemVerVersionPOD resolved_version{};
    // 该 package_id 是否进入合并结果清单集合。
    bool selected = false;
};

// 多人草稿合并：无状态纯函数入口，接收 base / local / remote 三个
// 草稿文档与显式冲突策略，输出合并后的清单集合与每个 package_id 的诊断。
// 合并不写入 WLD1 字节布局，也不触发网络传输或跨进程同步。
// 该类先于 WorldPackageDraft 定义，因为 WorldPackageDraft::MergeRemoteDocument
// 与 MergeRemoteDocumentDryRun 委托到本类。
class WorldPackageDraftMerger {
public:
    [[nodiscard]] static ErrorCode Merge(
        const WorldPackageDraftDocument& base,
        const WorldPackageDraftDocument& local,
        const WorldPackageDraftDocument& remote,
        WorldPackageDraftMergeStrategy strategy,
        std::vector<WorldPackageManifest>* output_manifests,
        std::vector<WorldPackageDraftMergeDiagnostic>* output_diagnostics,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

private:
    [[nodiscard]] static bool ValidateDocument(
        const WorldPackageDraftDocument& document
    ) noexcept;

    [[nodiscard]] static bool HasDuplicatePackageId(
        const std::vector<WorldPackageManifest>& manifests
    );

    [[nodiscard]] static const WorldPackageManifest* FindManifest(
        const std::vector<WorldPackageManifest>& manifests,
        u32 package_id
    ) noexcept;

    [[nodiscard]] static bool ManifestEquals(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept;

    [[nodiscard]] static bool OptionalManifestEquals(
        const WorldPackageManifest* a, const WorldPackageManifest* b
    ) noexcept;

    // 清单已通过计数和唯一标识校验；有界按标识查询不分配，忽略声明重排、
    // 对齐填充及未使用尾部。最坏比较次数由 8/16/64 项公开容量界定。
    [[nodiscard]] static bool DependenciesDiffer(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept;

    [[nodiscard]] static bool SourceDescriptorsDiffer(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept;

    [[nodiscard]] static bool FieldSourcesDiffer(
        const WorldPackageManifest& a, const WorldPackageManifest& b
    ) noexcept;

    [[nodiscard]] static WorldPackageDraftMergeConflictKind ClassifyConflict(
        const WorldPackageManifest* local, const WorldPackageManifest* remote
    ) noexcept;

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    );
};

// 作者草稿只保存进程内清单、编辑历史和最近一次成功锁定结果，不是发布包或世界实例。
class WorldPackageDraft {
public:
    // Debug 容器代理也可能分配；空容器采用可抛出构造，失败交给调用方。
    explicit WorldPackageDraft(u64 draft_id = 1);

    [[nodiscard]] u64 DraftId() const noexcept { return draft_id_; }
    [[nodiscard]] u64 Revision() const noexcept { return revision_; }
    [[nodiscard]] std::size_t Count() const noexcept { return manifests_.size(); }
    [[nodiscard]] bool IsLocked() const noexcept { return locked_; }
    [[nodiscard]] u64 LockFingerprint() const noexcept { return lock_fingerprint_; }
    [[nodiscard]] bool CanUndo() const noexcept { return !undo_history_.empty(); }
    [[nodiscard]] bool CanRedo() const noexcept { return !redo_history_.empty(); }

    [[nodiscard]] ErrorCode AddManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    [[nodiscard]] ErrorCode ReplaceManifest(
        const WorldPackageManifest& manifest,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    // 清空定义也是新修订；序列耗尽时不改变清单、历史或锁定。
    [[nodiscard]] ErrorCode Clear() noexcept;

    // 宿主显式放弃进程内历史，不改作者定义、修订及最近成功锁定。
    void DiscardHistory() noexcept;

    [[nodiscard]] ErrorCode Undo(
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    [[nodiscard]] ErrorCode Redo(
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    [[nodiscard]] ErrorCode ResolveLock(
        std::vector<WorldPackageLockEntry>* output,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    // 查询集合仅同步借用；成功输出拥有副本，失败保护草稿锁定与旧输出。
    [[nodiscard]] ErrorCode CreatePreviewCheckpoint(
        u64 scenario_seed,
        u64 world_id,
        u64 branch_id,
        u32 time_domain,
        u64 definition_version,
        u64 time_domain_version,
        u64 preview_revision,
        WorldPackagePreviewPhase phase,
        const std::vector<u64>& retained_query_ids,
        WorldPackagePreviewCheckpoint* output,
        std::string* error_message = nullptr
    ) const;

    [[nodiscard]] std::span<const WorldPackageManifest> Manifests() const noexcept {
        return std::span<const WorldPackageManifest>(manifests_.data(), manifests_.size());
    }

    [[nodiscard]] std::span<const WorldPackageLockEntry> LockedEntries() const noexcept;

    [[nodiscard]] ErrorCode ExportDocument(
        WorldPackageDraftDocument* output,
        std::string* error_message = nullptr
    ) const;

    // 以宿主草稿作为 local，把 remote 合并进 local；成功后通过 ImportDocument
    // 提交合并结果作为宿主草稿的新一版（清空撤销/重做历史，修订递增）。
    [[nodiscard]] ErrorCode MergeRemoteDocument(
        const WorldPackageDraftDocument& base,
        const WorldPackageDraftDocument& remote,
        WorldPackageDraftMergeStrategy strategy,
        std::vector<WorldPackageDraftMergeDiagnostic>* output_diagnostics,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    // 只计算合并结果与诊断，不修改宿主草稿；宿主可先审视再决定是否 MergeRemoteDocument。
    [[nodiscard]] ErrorCode MergeRemoteDocumentDryRun(
        const WorldPackageDraftDocument& base,
        const WorldPackageDraftDocument& remote,
        WorldPackageDraftMergeStrategy strategy,
        std::vector<WorldPackageManifest>* output_manifests,
        std::vector<WorldPackageDraftMergeDiagnostic>* output_diagnostics,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    ) const;

    [[nodiscard]] ErrorCode ImportDocument(
        const WorldPackageDraftDocument& document,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

private:
    [[nodiscard]] bool EnsureHistoryAvailable(
        std::string* error_message, WorldPackageDiagnostic* diagnostic
    );

    [[nodiscard]] bool EnsureRevisionAvailable(
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    );

    void InvalidateLock() noexcept;

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    );

    [[nodiscard]] static ErrorCode FailConst(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );

    u64 draft_id_ = 1;
    u64 revision_ = 1;
    std::vector<WorldPackageManifest> manifests_ = std::vector<WorldPackageManifest>(0);
    // 历史只存在于当前进程；WLD1 仍只保存当前清单和修订。
    // 分段历史追加不移动既有快照，避免 Debug 向量移动中的代理分配终止；
    // 新快照复制失败由编辑边界捕获，原历史仍可逐项撤销/重做。
    std::deque<std::vector<WorldPackageManifest>> undo_history_;
    std::deque<std::vector<WorldPackageManifest>> redo_history_;
    std::vector<WorldPackageLockEntry> locked_entries_ = std::vector<WorldPackageLockEntry>(0);
    u64 lock_fingerprint_ = 0;
    ErrorCode last_error_ = ErrorCode::SUCCESS;
    bool locked_ = false;
};

} // namespace worldloom::package
