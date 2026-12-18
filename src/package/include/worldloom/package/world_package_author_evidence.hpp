#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/package/world_package_persistence_utils.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// 作者证据台账与迁移计划原型。
//
// 该文档把"行动 → 查询 → 丢弃/采用"的可追溯证据落成一份独立可保存文件：
// 它只记录作者侧观察到的行动、查询意图、字段差异元数据和迁移计划，
// 不会写回正式世界，也不替代通用包运行时。
//
// 与既有 WPR1/WPP1/WorldCheckpoint 一样使用 24 字节小端头部与 FNV-1a 校验。
namespace worldloom::package {

using worldloom::core::ErrorCode;
using worldloom::core::i64;
using worldloom::core::u8;
using worldloom::core::u32;
using worldloom::core::u64;

inline constexpr u32 kWorldPackageAuthorEvidenceMagic = 0x31454157u; // 小端字节为 "WAE1"
inline constexpr u32 kWorldPackageAuthorEvidenceSchemaVersion = 2;
inline constexpr std::size_t kWorldPackageAuthorEvidenceHeaderBytes = 24;
inline constexpr u64 kWorldPackageAuthorEvidenceMaxPayloadBytes = 512ull * 1024ull;
inline constexpr std::size_t kWorldPackageAuthorEvidenceMaxActions = 1024;
inline constexpr std::size_t kWorldPackageAuthorEvidenceMaxQueries = 1024;
inline constexpr std::size_t kWorldPackageAuthorEvidenceMaxFieldDiffs = 4096;
inline constexpr std::size_t kWorldPackageAuthorEvidenceMaxPendingActions = 128;
inline constexpr std::size_t kWorldPackageAuthorEvidenceMaxNonAutomatable = 64;
inline constexpr std::size_t kWorldPackageAuthorEvidenceMaxAcceptanceQueries = 128;

// 作者决策只描述台账侧的准备状态，不会自动撤回已产生的行动事件，也不会
// 触发正式世界写回。ADOPT_PENDING 表示作者侧已准备待采用状态，仍由宿主
// 在显式采用阶段提交。
enum class WorldPackageAuthorEvidenceDecision : u8 {
    NONE = 0,
    DISCARDED = 1,
    ADOPT_PENDING = 2
};

// 台账阶段区分收集、审阅与冻结，冻结后不再追加行动或查询。
enum class WorldPackageAuthorEvidencePhase : u8 {
    COLLECTING = 1,
    REVIEWING = 2,
    FROZEN = 3
};

// schema 2 记录真实前后类型化值；整数差可表示时附带 delta，其他类型不做数值降级。
enum class WorldPackageFieldDiffKind : u8 {
    INTEGER = 1,
    REAL = 2,
    PRESENCE = 3,
    VALUE = 4
};

struct WorldPackageAuthorEvidenceAction {
    u64 request_key = 0;
    u64 action_id = 0;
    u64 revision_before = 0;
    u64 revision_after = 0;
    std::string rule_id = std::string(0, '\0');
    worldloom::kernel::RequestKind request_kind = worldloom::kernel::RequestKind::SUBMIT_ACTION;
    worldloom::kernel::ActionRequest request;
    worldloom::kernel::ActionState result_state = worldloom::kernel::ActionState::COMPLETED;
    // schema 1 未记录结果阶段，读取时显式标为未知，不能补造来源结果。
    bool result_state_known = true;
    [[nodiscard]] bool operator==(const WorldPackageAuthorEvidenceAction&) const = default;
};

struct WorldPackageAuthorEvidenceQuery {
    u64 query_id = 0;
    std::string subject_entity_id = std::string(0, '\0');
    std::vector<std::string> field_ids = std::vector<std::string>(0);
    [[nodiscard]] bool operator==(const WorldPackageAuthorEvidenceQuery&) const = default;
};

struct WorldPackageFieldDiff {
    u64 entity_id = 0;
    std::string field_id = std::string(0, '\0');
    WorldPackageFieldDiffKind kind = WorldPackageFieldDiffKind::PRESENCE;
    bool present_before = false;
    bool present_after = false;
    i64 integer_delta = 0;
    u64 revision_at = 0;
    worldloom::kernel::PropertyValue before_value;
    worldloom::kernel::PropertyValue after_value;
    [[nodiscard]] bool operator==(const WorldPackageFieldDiff&) const = default;
};

struct WorldPackageAuthorEvidencePendingAction {
    u64 revision = 0;
    u64 action_id = 0;
    std::string note = std::string(0, '\0');
    [[nodiscard]] bool operator==(const WorldPackageAuthorEvidencePendingAction&) const = default;
};

struct WorldPackageNonAutomatableItem {
    std::string target = std::string(0, '\0');
    std::string reason = std::string(0, '\0');
    std::string owner = std::string(0, '\0');
    [[nodiscard]] bool operator==(const WorldPackageNonAutomatableItem&) const = default;
};

struct WorldPackageMigrationPlan {
    u64 source_definition_version = 0;
    u64 target_definition_version = 0;
    u64 source_time_domain_version = 0;
    u64 target_time_domain_version = 0;
    std::string transformed_objects = std::string(0, '\0');
    bool keep_old_rules = false;
    std::string recovery_method = std::string(0, '\0');
    std::vector<std::string> acceptance_query_ids = std::vector<std::string>(0);
    [[nodiscard]] bool operator==(const WorldPackageMigrationPlan&) const = default;
};

struct WorldPackageAuthorEvidence {
    u32 schema_version = kWorldPackageAuthorEvidenceSchemaVersion;
    u64 release_fingerprint = 0;
    u64 lock_fingerprint = 0;
    u64 world_id = 0;
    u64 branch_id = 0;
    u32 time_domain = 0;
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    WorldPackageAuthorEvidencePhase phase = WorldPackageAuthorEvidencePhase::COLLECTING;
    WorldPackageAuthorEvidenceDecision decision = WorldPackageAuthorEvidenceDecision::NONE;
    std::string preview_session_id = std::string(0, '\0');
    std::vector<WorldPackageAuthorEvidenceAction> actions = std::vector<WorldPackageAuthorEvidenceAction>(0);
    std::vector<WorldPackageAuthorEvidenceQuery> queries = std::vector<WorldPackageAuthorEvidenceQuery>(0);
    std::vector<WorldPackageFieldDiff> field_diffs = std::vector<WorldPackageFieldDiff>(0);
    std::vector<WorldPackageAuthorEvidencePendingAction> pending_actions = std::vector<WorldPackageAuthorEvidencePendingAction>(0);
    std::vector<WorldPackageNonAutomatableItem> non_automatable_items = std::vector<WorldPackageNonAutomatableItem>(0);
    WorldPackageMigrationPlan migration_plan{};
    // 旧文件按固定 actor/target=1、parameters=request_key 的历史政策显式解码。
    // origin_schema_version 保留原文件版本，供后续请求重建选择对应策略。
    u32 origin_schema_version = kWorldPackageAuthorEvidenceSchemaVersion;
    [[nodiscard]] bool operator==(const WorldPackageAuthorEvidence&) const = default;
};

namespace detail {
[[nodiscard]] inline bool ParseEvidenceRuleId(const std::string& text, u64* value) noexcept {
    if (value == nullptr || text.empty() || (text.size() > 1 && text.front() == '0')) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), *value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() && *value != 0;
}

[[nodiscard]] inline bool ValidEvidenceRequest(
    worldloom::kernel::RequestKind kind, const worldloom::kernel::ActionRequest& request
) noexcept {
    using worldloom::kernel::ActionState;
    using worldloom::kernel::RequestKind;
    if (!request.address.IsValid() || !request.actor.IsValid() ||
        request.rule_id == 0 || request.request_id == 0) return false;
    switch (kind) {
        case RequestKind::SUBMIT_ACTION:
            return request.action_id == 0 && request.requested_state == ActionState::PROPOSED;
        case RequestKind::START_LONG_ACTION:
            return request.action_id == 0 && (request.requested_state == ActionState::PREPARED ||
                request.requested_state == ActionState::RUNNING || request.requested_state == ActionState::WAITING);
        case RequestKind::ADVANCE_LONG_ACTION:
            return request.action_id != 0 &&
                static_cast<u8>(request.requested_state) >= static_cast<u8>(ActionState::RUNNING) &&
                static_cast<u8>(request.requested_state) <= static_cast<u8>(ActionState::FAILED) &&
                request.requested_state != ActionState::REJECTED;
        default: return false;
    }
}

[[nodiscard]] inline worldloom::kernel::ActionRequest EvidenceRuntimeKey(
    worldloom::kernel::RequestKind kind, const worldloom::kernel::ActionRequest& request
) {
    if (kind != worldloom::kernel::RequestKind::ADVANCE_LONG_ACTION) return request;
    worldloom::kernel::ActionRequest key;
    key.request_id = request.request_id;
    key.action_id = request.action_id;
    key.requested_state = request.requested_state;
    key.at_time = request.at_time;
    return key;
}

// 有序身份/字段并集给出稳定差异顺序。缺席与存在的 NONE 由 presence 明确区分。
[[nodiscard]] inline std::vector<WorldPackageFieldDiff> TypedEvidenceDiff(
    const std::map<worldloom::kernel::PersistentIdentity, worldloom::kernel::EntityState>& before,
    const std::map<worldloom::kernel::PersistentIdentity, worldloom::kernel::EntityState>& after, u64 revision
) {
    std::set<worldloom::kernel::PersistentIdentity> identities;
    for (const auto& [identity, entity] : before) { (void)entity; identities.insert(identity); }
    for (const auto& [identity, entity] : after) { (void)entity; identities.insert(identity); }
    std::vector<WorldPackageFieldDiff> diffs = std::vector<WorldPackageFieldDiff>(0);
    std::size_t field_capacity = 0;
    for (const auto* entities : {&before, &after}) {
        for (const auto& [id, entity] : *entities) { (void)id; field_capacity += entity.fields.size(); }
    }
    diffs.reserve(field_capacity);
    for (const auto identity : identities) {
        std::map<u32, std::pair<const worldloom::kernel::PropertyValue*, const worldloom::kernel::PropertyValue*>> fields;
        if (const auto it = before.find(identity); it != before.end()) {
            for (const auto& [id, value] : it->second.fields) fields[id].first = &value;
        }
        if (const auto it = after.find(identity); it != after.end()) {
            for (const auto& [id, value] : it->second.fields) fields[id].second = &value;
        }
        for (const auto& [field, values] : fields) {
            const auto [old_value, new_value] = values;
            if (old_value && new_value && *old_value == *new_value) continue;
            WorldPackageFieldDiff diff;
            diff.entity_id = identity.value;
            diff.field_id = std::to_string(field);
            diff.revision_at = revision;
            diff.present_before = old_value != nullptr;
            diff.present_after = new_value != nullptr;
            if (old_value) diff.before_value = *old_value;
            if (new_value) diff.after_value = *new_value;
            diff.kind = old_value && new_value ? WorldPackageFieldDiffKind::VALUE : WorldPackageFieldDiffKind::PRESENCE;
            if (old_value && new_value && old_value->Kind() == worldloom::kernel::PropertyValueKind::SIGNED_INTEGER &&
                new_value->Kind() == worldloom::kernel::PropertyValueKind::SIGNED_INTEGER) {
                const i64 lhs = std::get<i64>(old_value->StorageValue());
                const i64 rhs = std::get<i64>(new_value->StorageValue());
                if (!((lhs < 0 && rhs > std::numeric_limits<i64>::max() + lhs) ||
                      (lhs > 0 && rhs < std::numeric_limits<i64>::min() + lhs))) {
                    diff.kind = WorldPackageFieldDiffKind::INTEGER;
                    diff.integer_delta = rhs - lhs;
                }
            } else if (old_value && new_value && old_value->Kind() == worldloom::kernel::PropertyValueKind::REAL &&
                       new_value->Kind() == worldloom::kernel::PropertyValueKind::REAL) {
                diff.kind = WorldPackageFieldDiffKind::REAL;
            }
            diffs.push_back(diff);
        }
    }
    return diffs;
}
} // namespace detail

[[nodiscard]] inline ErrorCode ValidateCompleteAuthorEvidence(
    const WorldPackageAuthorEvidence& evidence, std::string* error_message);

// 构建器在单线程内持有文档与运行时引用。冻结前允许追加行动与查询；冻结后
// 只能读取。差异保持类型化前后值，不再把字符串或类型变化伪装为整数。
class WorldPackageAuthorEvidenceBuilder {
public:
    explicit WorldPackageAuthorEvidenceBuilder(
        worldloom::kernel::WorldRuntime& runtime,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode SetIdentity(
        u64 release_fingerprint,
        u64 lock_fingerprint,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode SetPreviewSessionId(
        const std::string& session_id,
        std::string* error_message = nullptr
    );

    // 兼容旧固定请求策略。任意主体/目标/参数使用完整请求重载。
    [[nodiscard]] ErrorCode RecordAction(
        u64 request_key, worldloom::kernel::RuleId rule_id, std::string* error_message = nullptr
    );

    // 单所有者台账：候选执行和文档容量准备完成后再提交运行时，失败均不追加记录。
    // 相同键/完整请求返回已有结果；同键不同内容明确拒绝。
    [[nodiscard]] ErrorCode RecordAction(
        const worldloom::kernel::ActionRequest& request,
        worldloom::kernel::RequestKind kind = worldloom::kernel::RequestKind::SUBMIT_ACTION,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode RecordAdvanceLongAction(
        worldloom::kernel::ActionId action_id, worldloom::kernel::ActionState state,
        std::optional<worldloom::kernel::WorldTime> at_time, u64 request_key,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode RecordQuery(
        u64 query_id,
        const std::string& subject_entity_id,
        std::span<const std::string> field_ids,
        std::string* error_message = nullptr
    );

    // 首次比较空基线，以后只追加真实改变的字段；不改变已有差异或基线直到成功。
    [[nodiscard]] ErrorCode DiffSnapshots(u64 revision_at, std::string* error_message = nullptr);

    [[nodiscard]] ErrorCode AddPendingAction(
        u64 revision,
        u64 action_id,
        const std::string& note,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode AddNonAutomatableItem(
        const std::string& target,
        const std::string& reason,
        const std::string& owner,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode SetMigrationPlan(
        const WorldPackageMigrationPlan& plan,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode CommitDecision(
        WorldPackageAuthorEvidenceDecision decision,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode Freeze(std::string* error_message = nullptr);

    [[nodiscard]] const WorldPackageAuthorEvidence& Document() const noexcept {
        return doc_;
    }

private:
    static constexpr u8 kIdentityMaxBytes = 64;

    // WAE1 的收集上下文只支持标量；拒绝必须早于执行、基线或文档写入。
    [[nodiscard]] ErrorCode RequireScalarContext(std::string* error_message) const;

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );

    worldloom::kernel::WorldRuntime& runtime_;
    std::string* error_message_ = nullptr;
    WorldPackageAuthorEvidence doc_{};
    u64 last_snapshot_revision_ = 0;
    std::map<worldloom::kernel::PersistentIdentity, worldloom::kernel::EntityState> last_snapshot_fields_;
};

// 台账编码与 WorldPackagePreviewCodec 保持相同的头部结构与校验方式：
// 24 字节 magic + schema_version + payload_bytes + checksum。
class WorldPackageAuthorEvidenceCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        const WorldPackageAuthorEvidence& evidence,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackageAuthorEvidence* output,
        std::string* error_message = nullptr
    );

private:
    class ByteWriter {
    public:
        std::vector<u8> bytes = std::vector<u8>(0);
        explicit ByteWriter(u64 limit = kWorldPackageAuthorEvidenceMaxPayloadBytes) : limit_(limit) {}

        [[nodiscard]] bool PutU8(u8 value) {
            if (!Ensure(1)) return false;
            bytes.push_back(value);
            return true;
        }
        [[nodiscard]] bool PutU32(u32 value) {
            if (!Ensure(4)) return false;
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                bytes.push_back(static_cast<u8>((value >> shift) & 0xFFu));
            }
            return true;
        }
        [[nodiscard]] bool PutU64(u64 value) {
            if (!Ensure(8)) return false;
            for (unsigned int shift = 0; shift < 64; shift += 8) {
                bytes.push_back(static_cast<u8>((value >> shift) & 0xFFull));
            }
            return true;
        }
        [[nodiscard]] bool PutBytes(std::span<const u8> input) {
            if (!Ensure(input.size())) return false;
            bytes.insert(bytes.end(), input.begin(), input.end());
            return true;
        }
        [[nodiscard]] bool PutString(const std::string& value) {
            if (value.size() > kWorldPackageAuthorEvidenceMaxPayloadBytes || !Ensure(value.size() + 4)) return false;
            if (!PutU32(static_cast<u32>(value.size()))) return false;
            if (!value.empty()) {
                bytes.insert(bytes.end(), value.begin(), value.end());
            }
            return true;
        }
    private:
        [[nodiscard]] bool Ensure(std::size_t count) const noexcept {
            return count <= limit_ - bytes.size();
        }
        u64 limit_;
    };

    class ByteReader {
    public:
        explicit ByteReader(std::span<const u8> input) : input_(input) {}

        [[nodiscard]] bool ReadU8(u8* value) {
            if (value == nullptr || !Ensure(1)) return false;
            *value = input_[offset_++];
            return true;
        }
        [[nodiscard]] bool ReadU32(u32* value) {
            if (value == nullptr || !Ensure(4)) return false;
            u32 result = 0;
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                result |= static_cast<u32>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }
        [[nodiscard]] bool ReadU64(u64* value) {
            if (value == nullptr || !Ensure(8)) return false;
            u64 result = 0;
            for (unsigned int shift = 0; shift < 64; shift += 8) {
                result |= static_cast<u64>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }
        [[nodiscard]] bool ReadCount(std::size_t* count, std::size_t max) {
            u64 encoded = 0;
            if (count == nullptr || !ReadU64(&encoded) ||
                encoded > max ||
                encoded > static_cast<u64>(std::numeric_limits<std::size_t>::max())) {
                return false;
            }
            *count = static_cast<std::size_t>(encoded);
            return true;
        }
        [[nodiscard]] bool ReadString(std::string* value) {
            if (value == nullptr) return false;
            u32 length = 0;
            if (!ReadU32(&length)) return false;
            if (static_cast<u64>(length) > kWorldPackageAuthorEvidenceMaxPayloadBytes || !Ensure(length)) return false;
            value->resize(length);
            if (length > 0) {
                std::copy_n(input_.data() + offset_, length, value->begin());
                offset_ += length;
            }
            return true;
        }
        [[nodiscard]] bool Done() const noexcept { return offset_ == input_.size(); }

    private:
        [[nodiscard]] bool Ensure(std::size_t bytes) const noexcept {
            return bytes <= input_.size() - offset_;
        }
        std::span<const u8> input_;
        std::size_t offset_ = 0;
    };

    static_assert(sizeof(u8) == 1, "u8 必须是单字节");

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );

    [[nodiscard]] static u64 Checksum(std::span<const u8> bytes) noexcept;

    [[nodiscard]] static bool WriteIdentity(
        ByteWriter& writer,
        const WorldPackageAuthorEvidence& evidence
    );

    [[nodiscard]] static bool ReadIdentity(
        ByteReader& reader,
        WorldPackageAuthorEvidence& evidence
    );

    [[nodiscard]] static bool WriteEnumerations(
        ByteWriter& writer,
        const WorldPackageAuthorEvidence& evidence
    );

    [[nodiscard]] static bool ReadEnumerations(
        ByteReader& reader,
        WorldPackageAuthorEvidence& evidence
    );

    [[nodiscard]] static bool WritePreviewSessionId(
        ByteWriter& writer,
        const std::string& session_id
    );

    [[nodiscard]] static bool ReadPreviewSessionId(
        ByteReader& reader,
        std::string& session_id
    );

    [[nodiscard]] static bool ReadOrigin(ByteReader& reader, u32 version, WorldPackageAuthorEvidence& doc);

    [[nodiscard]] static bool WriteRequest(ByteWriter& writer, const worldloom::kernel::ActionRequest& request);

    [[nodiscard]] static bool ReadRequest(ByteReader& reader, worldloom::kernel::ActionRequest& request);

    [[nodiscard]] static bool WriteValue(ByteWriter& writer, const worldloom::kernel::PropertyValue& value);

    [[nodiscard]] static bool ReadValue(ByteReader& reader, worldloom::kernel::PropertyValue& value);

    [[nodiscard]] static bool WriteActions(
        ByteWriter& writer,
        const std::vector<WorldPackageAuthorEvidenceAction>& actions
    );

    [[nodiscard]] static bool ReadActions(
        ByteReader& reader,
        std::vector<WorldPackageAuthorEvidenceAction>& actions, u32 version
    );

    [[nodiscard]] static bool WriteQueries(
        ByteWriter& writer,
        const std::vector<WorldPackageAuthorEvidenceQuery>& queries
    );

    [[nodiscard]] static bool ReadQueries(
        ByteReader& reader,
        std::vector<WorldPackageAuthorEvidenceQuery>& queries
    );

    [[nodiscard]] static bool WriteFieldDiffs(
        ByteWriter& writer,
        const std::vector<WorldPackageFieldDiff>& diffs
    );

    [[nodiscard]] static bool ReadFieldDiffs(
        ByteReader& reader,
        std::vector<WorldPackageFieldDiff>& diffs, u32 version
    );

    [[nodiscard]] static bool WritePendingActions(
        ByteWriter& writer,
        const std::vector<WorldPackageAuthorEvidencePendingAction>& pending
    );

    [[nodiscard]] static bool ReadPendingActions(
        ByteReader& reader,
        std::vector<WorldPackageAuthorEvidencePendingAction>& pending
    );

    [[nodiscard]] static bool WriteNonAutomatableItems(
        ByteWriter& writer,
        const std::vector<WorldPackageNonAutomatableItem>& items
    );

    [[nodiscard]] static bool ReadNonAutomatableItems(
        ByteReader& reader,
        std::vector<WorldPackageNonAutomatableItem>& items
    );

    [[nodiscard]] static bool WriteMigrationPlan(
        ByteWriter& writer,
        const WorldPackageMigrationPlan& plan
    );

    [[nodiscard]] static bool ReadMigrationPlan(
        ByteReader& reader,
        WorldPackageMigrationPlan& plan
    );

public:
    // 采用与编码共用校验，避免进程内对象绕过字节格式的完整性约束。
    [[nodiscard]] static ErrorCode Validate(
        const WorldPackageAuthorEvidence& evidence,
        std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode ValidateImpl(
        const WorldPackageAuthorEvidence& evidence, std::string* error_message
    );
};

[[nodiscard]] inline ErrorCode ValidateCompleteAuthorEvidence(
    const WorldPackageAuthorEvidence& evidence, std::string* error_message
) {
    std::vector<u8> bytes = std::vector<u8>(0);
    return WorldPackageAuthorEvidenceCodec::Encode(evidence, &bytes, error_message);
}

struct WorldPackageAuthorEvidencePersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    std::size_t bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;   // fsync(tmp) 成功
    bool synced_dir = false;    // 目录 fsync 成功（仅在 replaced == true 后执行）
    // 跨进程文件锁状态。
    bool lock_acquired = false;  // 跨进程锁已成功获取
    bool lock_released = false;  // 跨进程锁已成功释放
    bool recovered     = false;  // 保存回执中保持 false。

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

// 台账文档通过公共文件替换阶段保存，回执分别记录写入、替换与同步。
class WorldPackageAuthorEvidenceStore {
public:
    // 与 WorldPersistenceStore 一致的三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackageAuthorEvidencePersistReceipt>;

    [[nodiscard]] static WorldPackageAuthorEvidencePersistReceipt SaveToFile(
        const WorldPackageAuthorEvidence& evidence,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    );

    [[nodiscard]] static ErrorCode LoadFromFile(
        const std::string& path,
        WorldPackageAuthorEvidence* output,
        std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackageAuthorEvidence* output,
        std::string* error_message,
        bool recover
    );

};

} // namespace worldloom::package
