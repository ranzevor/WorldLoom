#pragma once

#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_branch_origins.hpp>
#include <worldloom/kernel/handle_allocator.hpp>
#include <worldloom/kernel/occ_transaction.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#ifdef STRICT
#pragma push_macro("STRICT")
#undef STRICT
#define WORLDLOOM_RESTORE_STRICT_MACRO
#endif

namespace worldloom::kernel {

enum class WorldRuntimeProfile : u8 { SCALAR = 1, RELATIONS = 2 };
inline constexpr u32 kRelationsWorldCheckpointSchemaVersion = 3;

// absent 默认不分配；复制保留来源，presence 切换仅交换独占指针。
// mutable Get 只修改调用者拥有的候选/快照，不提供权威世界写入旁路。
class RelationSection {
public:
    RelationSection() noexcept = default;
    RelationSection(RelationSection&&) noexcept = default;
    RelationSection& operator=(RelationSection&&) noexcept = default;
    explicit RelationSection(const RelationState& state) : state_(std::make_unique<RelationState>(state)) {}
    RelationSection(const RelationSection& other)
        : state_(other.state_ ? std::make_unique<RelationState>(*other.state_) : nullptr) {}
    RelationSection& operator=(const RelationSection& other) {
        if (this != &other) { RelationSection candidate(other); Swap(candidate); }
        return *this;
    }
    ~RelationSection() = default;
    [[nodiscard]] bool IsPresent() const noexcept { return state_ != nullptr; }
    [[nodiscard]] const RelationState* Get() const noexcept { return state_.get(); }
    [[nodiscard]] RelationState* Get() noexcept { return state_.get(); }
    [[nodiscard]] bool operator==(const RelationSection& other) const {
        return IsPresent() == other.IsPresent() && (!state_ || *state_ == *other.state_);
    }
    void Swap(RelationSection& other) noexcept { state_.swap(other.state_); }
private:
    std::unique_ptr<RelationState> state_;
};

struct RuleImplementationSource {
    ~RuleImplementationSource() = default;
    std::string id = std::string(0, '\0');
    u64 version = 0;
    u64 content_fingerprint = 0;
    [[nodiscard]] bool IsValid() const noexcept {
        return !id.empty() && id.size() <= kRelationMaxTextBytes && version != 0 && content_fingerprint != 0;
    }
    [[nodiscard]] bool IsAbsent() const noexcept { return id.empty() && version == 0 && content_fingerprint == 0; }
    [[nodiscard]] bool operator==(const RuleImplementationSource&) const = default;
};
struct RelationChange {
    RelationEffectKind kind = RelationEffectKind::CREATE;
    RelationIdentity identity{};
    [[nodiscard]] bool operator==(const RelationChange&) const = default;
};
enum class RelationEvaluatorRole : u8 { PRIMARY = 1, COMPANION = 2, REACTION = 3 };
struct RelationContribution {
    RelationEvaluatorRole role = RelationEvaluatorRole::PRIMARY;
    u32 evaluator_index = 0;
    u32 round = 0;
    u32 effect_begin = 0;
    u32 effect_count = 0;
    [[nodiscard]] bool operator==(const RelationContribution&) const = default;
};

// ============================================================================
// DS3 基础世界运行时：身份、分支、时间、行动与状态采用
// ============================================================================
//
// 规则从只读快照提出候选，运行时统一采用状态并发布历史。
// 领域物理、角色行为和表现语义由已安装的规则提供。

using PartitionId = u64;

enum class MutationOp : u8 {
    SET = 1,
    ADD = 2,
    REMOVE = 3
};

struct StateMutation {
    PersistentIdentity entity{};
    u32 field_id = 0;
    MutationOp operation = MutationOp::SET;
    PropertyValue value{};
    [[nodiscard]] bool operator==(const StateMutation&) const = default;
};

enum class ActionState : u8 {
    PROPOSED = 1,
    PREPARED = 2,
    RUNNING = 3,
    WAITING = 4,
    COMPLETED = 5,
    REJECTED = 6,
    CANCELLED = 7,
    INTERRUPTED = 8,
    EXPIRED = 9,
    FAILED = 10
};

struct ActionRequest {
    // 保持聚合；拥有型 rvalue 交付使用可抛复制，不消费来源或触发字符串代理移动。
    ~ActionRequest() = default;
    WorldAddress address{};
    PersistentIdentity actor{};
    PersistentIdentity target{};
    RuleId rule_id = 0;
    // 调用方幂等键。为 0 表示调用方不要求重复请求去重。
    u64 request_id = 0;
    // 为 0 表示使用当前修订；非 0 时必须精确匹配评估开始时的修订。
    Revision expected_revision = 0;
    // 未提供时使用当前世界时间；过去时间不允许直接写入当前分支。
    std::optional<WorldTime> at_time{};
    std::string parameters = std::string(0, '\0');
    // 长行动阶段使用的稳定行动身份和目标阶段；即时行动保持默认值。
    ActionId action_id = 0;
    ActionState requested_state = ActionState::PROPOSED;

    [[nodiscard]] bool WorldOrigin() const noexcept {
        return !actor.IsValid() && !target.IsValid() && action_id==0 &&
            requested_state==ActionState::PROPOSED && rule_id!=0 && parameters.empty();
    }
    [[nodiscard]] bool operator==(const ActionRequest&) const = default;
};

struct EntityCreation {
    ~EntityCreation() = default;
    PersistentIdentity identity{};
    PartitionId partition_id = 0;
    std::map<u32, PropertyValue> fields;
    [[nodiscard]] bool operator==(const EntityCreation&) const = default;
};

struct ActionEvaluation {
    ~ActionEvaluation() = default;
    ActionState state = ActionState::FAILED;
    std::vector<StateMutation> mutations = std::vector<StateMutation>(0);
    // 长行动开始时从可用资源移入预约的效果；即时行动不得携带此项。
    std::vector<StateMutation> reservation_mutations = std::vector<StateMutation>(0);
    // 可用于离散事件或动作阶段把世界推进到一个明确的边界。
    std::optional<WorldTime> resulting_time{};
    std::string reason = std::string(0, '\0');
    std::vector<RelationEffect> relation_effects = std::vector<RelationEffect>(0);
    std::vector<EntityCreation> created_entities = std::vector<EntityCreation>(0);
};

struct WorldSnapshot {
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    Revision revision = 0;
    WorldTime time = 0;
    std::map<PersistentIdentity, EntityState> entities;
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    RelationSection relations;
    BranchOriginSection branch;
    [[nodiscard]] bool operator==(const WorldSnapshot&) const = default;

    [[nodiscard]] bool HasEntity(PersistentIdentity identity) const noexcept {
        return identity.IsValid() && entities.find(identity) != entities.end();
    }

    template<class Identity> requires std::is_same_v<Identity, IssuedEntityIdentity>
    [[nodiscard]] bool HasEntity(Identity identity) const noexcept {
        if (profile != WorldRuntimeProfile::RELATIONS || !identity.IsValid()) return false;
        const auto found = entities.find(PersistentIdentity{identity.value});
        return found != entities.end() && found->second.born.address == identity.address;
    }

    template<class Identity> requires std::is_same_v<Identity, IssuedEntityIdentity>
    [[nodiscard]] std::optional<PropertyValue> ReadField(Identity identity, u32 field_id) const {
        return HasEntity(identity) ? ReadField(PersistentIdentity{identity.value}, field_id) : std::nullopt;
    }

    [[nodiscard]] std::optional<PropertyValue> ReadField(
        PersistentIdentity identity,
        u32 field_id
    ) const {
        const auto entity_it = entities.find(identity);
        if (entity_it == entities.end()) return std::nullopt;
        const auto field_it = entity_it->second.fields.find(field_id);
        if (field_it == entity_it->second.fields.end()) return std::nullopt;
        return field_it->second;
    }
};

// Owned only by a submission. The registered rule never retains an
// individual driver's effects or its view of the original boundary.
struct DriverInput {
    Revision revision{};
    RuleImplementationSource source{};
    ActionEvaluation evaluation{};
};

struct ActionSnapshot : WorldSnapshot {
    ActionRequest request{};
    u64 next_identity = 1;
    std::optional<WorldTime> started_time{};
    std::vector<StateMutation> reservations{};
    std::set<PersistentIdentity> committed_entities{};
    // Only an observed submission has a sink. Projections and cached receipts
    // must not publish the evaluator's reads into another action's history.
    std::shared_ptr<core::Value::Array> observations{};
    std::shared_ptr<const DriverInput> driver_input{};
};

struct WorldEvent {
    EventId event_id = 0;
    WorldEventKind kind = WorldEventKind::ACTION_COMMITTED;
    WorldAddress address{};
    Revision revision = 0;
    WorldTime time = 0;
    ActionId action_id = 0;
    RuleId rule_id = 0;
    u32 mutation_count = 0;
    u32 reaction_rounds = 0;
    u32 derived_event_count = 0;
    u32 relation_effect_count = 0;
    PublicationOrigin origin{};
    PersistentIdentity entity_identity{};
    [[nodiscard]] bool operator==(const WorldEvent&) const = default;
};

struct EntityReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    PersistentIdentity identity{};
    Revision revision = 0;
    PublicationOrigin origin{};

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && identity.IsValid();
    }
};

struct ActionReceipt {
    ~ActionReceipt() = default;
    ErrorCode error_code = ErrorCode::SUCCESS;
    ActionId action_id = 0;
    Revision revision = 0;
    WorldTime time = 0;
    ActionState state = ActionState::FAILED;
    bool effects_applied = false;
    std::string reason = std::string(0, '\0');
    u32 reaction_rounds = 0;
    u32 derived_event_count = 0;
    RuleImplementationSource rule_source{};
    u32 relation_effect_count = 0;
    std::vector<RelationChange> relation_changes = std::vector<RelationChange>(0);
    std::vector<RelationContribution> relation_contributions = std::vector<RelationContribution>(0);
    PublicationOrigin origin{};
    [[nodiscard]] bool operator==(const ActionReceipt&) const = default;

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && action_id != 0;
    }
};

struct ActionPhaseRecord {
    ~ActionPhaseRecord() = default;
    ActionState state = ActionState::FAILED;
    Revision revision = 0;
    WorldTime time = 0;
    bool effects_applied = false;
    std::string reason = std::string(0, '\0');
    u32 reaction_rounds = 0;
    u32 derived_event_count = 0;
    RuleImplementationSource rule_source{};
    u32 relation_effect_count = 0;
    std::vector<RelationChange> relation_changes = std::vector<RelationChange>(0);
    std::vector<RelationContribution> relation_contributions = std::vector<RelationContribution>(0);
    PublicationOrigin origin{};
    [[nodiscard]] bool operator==(const ActionPhaseRecord&) const = default;
};

struct ActionRecord {
    ~ActionRecord() = default;
    ActionId action_id = 0;
    ActionRequest request{};
    ActionState state = ActionState::FAILED;
    Revision revision = 0;
    WorldTime time = 0;
    bool effects_applied = false;
    std::string reason = std::string(0, '\0');
    u32 reaction_rounds = 0;
    u32 derived_event_count = 0;
    // 保留每个阶段的发布结果；顶层字段仍表示当前（最新）阶段。
    std::vector<ActionPhaseRecord> phases = std::vector<ActionPhaseRecord>(0);
    RuleImplementationSource rule_source{};
    u32 relation_effect_count = 0;
    std::vector<RelationChange> relation_changes = std::vector<RelationChange>(0);
    std::vector<RelationContribution> relation_contributions = std::vector<RelationContribution>(0);
    PublicationOrigin origin{};
    [[nodiscard]] bool operator==(const ActionRecord&) const = default;
};

using RuleEvaluator = std::function<ActionEvaluation(const ActionSnapshot&)>;
struct WorldCheckpoint;
using RulePrecondition = std::function<ErrorCode(const ActionSnapshot&, std::string*)>;
using RulePostcondition = std::function<ErrorCode(const ActionSnapshot&, const WorldCheckpoint&, std::string*)>;
using ActionStateValidator = std::function<ErrorCode(WorldCheckpoint&, std::string*)>;
using ActionDeltaValidator = std::function<ErrorCode(WorldCheckpoint&, std::span<const PersistentIdentity>, std::string*)>;
using RuleEntityScopeSelector = std::function<void(const ActionRequest&, std::vector<PersistentIdentity>&)>;
struct SnapshotEntityFilter {
    // A matching row is omitted unless it is needed by an action or a relation.
    std::map<u32, PropertyValue> exclude_matching_fields;
};

struct WorldHistoryRetentionPolicy {
    std::size_t max_retained_actions = 4096;
    std::size_t max_retained_events = 8192;
    u64 min_retained_revisions = 256;
    bool auto_compact = false;
    [[nodiscard]] bool operator==(const WorldHistoryRetentionPolicy&) const = default;
};

struct HistoryCompactionReceipt {
    Revision history_floor_revision = 0;
    ActionId history_floor_action_id = 0;
    std::size_t compacted_actions = 0;
    std::size_t compacted_events = 0;
    std::size_t compacted_receipts = 0;
    std::size_t retained_actions = 0;
    std::size_t retained_events = 0;
    [[nodiscard]] bool operator==(const HistoryCompactionReceipt&) const = default;
};

enum class RuleCompositionPolicy : u8 {
    STRICT = 1,
    MERGE_COMPATIBLE = 2
};

struct RuleBudget {
    u32 max_reaction_rounds = 32;
    u32 max_derived_events = 256;
};

inline constexpr u64 kDefaultPartitionStride = 64;
inline constexpr u64 kPartitionPageShift = 6;
inline constexpr u64 kPartitionGroupShift = 6;

enum class ActionSnapshotScope : u8 {
    FULL_WORLD = 0,
    ACCESSED_PARTITIONS = 1
};

struct ActionScope {
    ~ActionScope() = default;
    std::vector<PartitionId> partitions = std::vector<PartitionId>(0);
    std::vector<PersistentIdentity> entities = std::vector<PersistentIdentity>(0);
    bool include_actor_and_target = true;
};

// 一个规则入口可以由主评估器、同轮组合评估器和后续反应评估器组成。
// 所有评估器都只读取快照；状态采用仍由 WorldRuntime 统一完成。
struct RuleDefinition {
    ~RuleDefinition() = default;
    RuleEvaluator evaluator;
    std::vector<RuleEvaluator> companions = std::vector<RuleEvaluator>(0);
    std::vector<RuleEvaluator> reactions = std::vector<RuleEvaluator>(0);
    RuleCompositionPolicy composition = RuleCompositionPolicy::STRICT;
    RuleBudget budget{};
    RuleImplementationSource source{};
    std::vector<RulePrecondition> preconditions = std::vector<RulePrecondition>(0);
    std::vector<RulePostcondition> postconditions = std::vector<RulePostcondition>(0);
    bool postcondition_needs_full_history = true;
    ActionSnapshotScope snapshot_scope = ActionSnapshotScope::FULL_WORLD;
    std::vector<PartitionId> read_partitions = std::vector<PartitionId>(0);
    RuleEntityScopeSelector read_entity_scope{};
    // Composed rules and guards keep the full input. A selected view carries the actor, target and relation endpoints.
    std::optional<SnapshotEntityFilter> entity_filter{};
    std::function<bool()> can_filter_entities{};
    bool checks_use_delta{};
    bool reads_commitments{};
    bool allow_world_origin{};
    bool driver_input{};
};

enum class WorldActionDispatchPolicy : u8 { DEFAULT_MATCH = 1, EXACT_ACTION = 2 };

struct WorldRuntimeDispatchPolicy {
    u32 schema_version = 1;
    WorldActionDispatchPolicy value = WorldActionDispatchPolicy::DEFAULT_MATCH;
    [[nodiscard]] bool IsValid() const noexcept {
        return schema_version == 1 && (value == WorldActionDispatchPolicy::DEFAULT_MATCH ||
            value == WorldActionDispatchPolicy::EXACT_ACTION);
    }
    [[nodiscard]] bool operator==(const WorldRuntimeDispatchPolicy&) const = default;
};

namespace detail {
struct WorldRuleCatalogKey {
    ~WorldRuleCatalogKey() = default;
    RuleId rule_id = 0;
    RuleImplementationSource source;
};
struct WorldRuleCatalogLookup {
    RuleId rule_id;
    const RuleImplementationSource& source;
};
struct WorldRuleCatalogLess {
    using is_transparent = void;
    template<class A, class B>
    bool operator()(const A& a, const B& b) const noexcept {
        return std::tie(a.rule_id, a.source.id, a.source.version, a.source.content_fingerprint) <
            std::tie(b.rule_id, b.source.id, b.source.version, b.source.content_fingerprint);
    }
};
using WorldRuleEntry = std::shared_ptr<const RuleDefinition>;
using WorldRuleBindings = std::map<RuleId, WorldRuleEntry>;
using WorldRuleEntries = std::map<WorldRuleCatalogKey, WorldRuleEntry, WorldRuleCatalogLess>;

// 当前默认与历史解析共享不可变定义身份；空目录与尚未启用分别表示。
struct WorldRuleCatalog {
    bool enabled = false;
    u64 max_entries = 4096;
    u64 max_callbacks = 16384;
    u64 max_source_bytes = 4ull * 1024 * 1024;
    WorldRuleEntries entries;
    // Only unresolved actions can hold these entries. They cannot be used for
    // newly submitted requests, even if the rule identifier is reused.
    std::map<ActionId,std::pair<RuleId,WorldRuleEntry>> in_flight;
    void Swap(WorldRuleCatalog& other) noexcept {
        using std::swap;
        swap(enabled, other.enabled);
        swap(max_entries, other.max_entries);
        swap(max_callbacks, other.max_callbacks);
        swap(max_source_bytes, other.max_source_bytes);
        entries.swap(other.entries);
        in_flight.swap(other.in_flight);
    }
};
}

struct RuleEvaluationTrace {
    ~RuleEvaluationTrace() = default;
    ActionEvaluation evaluation{};
    ErrorCode error_code = ErrorCode::SUCCESS;
    std::string reason = std::string(0, '\0');
    u32 reaction_rounds = 0;
    u32 derived_event_count = 0;
    RuleImplementationSource rule_source{};
    std::vector<RelationContribution> relation_contributions = std::vector<RelationContribution>(0);
    // 同轮标量前缀长度：正式启动须按主/伴随→预约→反应重建同一暂视图。
    u32 primary_mutation_count = 0;
};

struct ActiveLongAction {
    ~ActiveLongAction() = default;
    ActionId action_id = 0;
    ActionRequest request{};
    ActionState state = ActionState::PROPOSED;
    Revision started_revision = 0;
    WorldTime started_time = 0;
    // 预约效果已经从资源字段扣除；终止时按逆效果释放，完成时视为已消耗。
    std::vector<StateMutation> reservations = std::vector<StateMutation>(0);
    RuleImplementationSource rule_source{};
    PublicationOrigin start_origin{};
    [[nodiscard]] bool operator==(const ActiveLongAction&) const = default;
};

enum class RequestKind : u8 {
    SUBMIT_ACTION = 1,
    START_LONG_ACTION = 2,
    ADVANCE_LONG_ACTION = 3
};

struct CachedRequestReceipt {
    RequestKind kind = RequestKind::SUBMIT_ACTION;
    // 对推进请求只保存 action_id、requested_state、at_time 和 request_id，
    // 以便终止后仍能判断重复请求；启动/即时请求保存完整请求内容。
    ActionRequest request{};
    ActionReceipt receipt{};
    [[nodiscard]] bool operator==(const CachedRequestReceipt&) const = default;
};

// 版本 2 保存世界定义和时间域版本；版本 1 缺少这两个字段，恢复须显式迁移。
inline constexpr u32 kWorldCheckpointSchemaVersion = 2;

// 可恢复边界的进程内表示。规则回调本身不在检查点中复制；恢复后由宿主
// 按已锁定的世界定义重新注册同一组规则，再恢复状态、行动和已采用事件。
struct WorldCheckpoint {
    // 保持聚合初始化，同时让 rvalue 交付使用可抛复制；MSVC Debug 的
    // vector 隐式 noexcept 移动可能分配，不能把可恢复的内存不足变为终止。
    ~WorldCheckpoint() = default;
    u32 schema_version = kWorldCheckpointSchemaVersion;
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 1;
    TimeDomainVersion time_domain_version = 1;
    Revision revision = 0;
    WorldTime time = 0;
    u64 next_identity = 1;
    ActionId next_action_id = 1;
    EventId next_event_id = 1;
    std::map<PersistentIdentity, EntityState> entities;
    std::map<ActionId, ActionRecord> actions;
    std::map<ActionId, ActiveLongAction> active_actions;
    std::map<u64, CachedRequestReceipt> receipts;
    std::vector<WorldEvent> events = std::vector<WorldEvent>(0);
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    RelationSection relations;
    BranchOriginSection branch;
    Revision history_floor_revision = 0;
    ActionId history_floor_action_id = 0;
    [[nodiscard]] bool operator==(const WorldCheckpoint&) const = default;

    // 独立候选准备完成后共同交付，不使用可能部分改写输出的复制赋值。
    void Swap(WorldCheckpoint& other) noexcept {
        using std::swap;
        swap(schema_version, other.schema_version);
        swap(address, other.address);
        swap(time_domain, other.time_domain);
        swap(definition_version, other.definition_version);
        swap(time_domain_version, other.time_domain_version);
        swap(revision, other.revision);
        swap(time, other.time);
        swap(next_identity, other.next_identity);
        swap(next_action_id, other.next_action_id);
        swap(next_event_id, other.next_event_id);
        entities.swap(other.entities);
        actions.swap(other.actions);
        active_actions.swap(other.active_actions);
        receipts.swap(other.receipts);
        events.swap(other.events);
        swap(profile, other.profile);
        relations.Swap(other.relations);
        branch.Swap(other.branch);
        swap(history_floor_revision, other.history_floor_revision);
        swap(history_floor_action_id, other.history_floor_action_id);
    }
};

struct WorldPartitionPage {
    ~WorldPartitionPage() = default;
    std::map<PersistentIdentity, EntityState> entities;
};
using WorldPartitionPagePtr = std::shared_ptr<const WorldPartitionPage>;

struct WorldPartitionPageGroup {
    ~WorldPartitionPageGroup() = default;
    std::map<u64, WorldPartitionPagePtr> pages;
};
using WorldPartitionPageGroupPtr = std::shared_ptr<const WorldPartitionPageGroup>;

struct WorldPartitionBucket {
    ~WorldPartitionBucket() = default;
    PartitionId partition_id = 0;
    Revision revision = 0;
    u64 version = 0;
    std::size_t entity_count = 0;
    std::map<u64, WorldPartitionPageGroupPtr> groups;

    [[nodiscard]] const EntityState* FindEntity(PersistentIdentity identity) const noexcept {
        if (!identity.IsValid()) return nullptr;
        const u64 page_index = identity.value >> kPartitionPageShift;
        const u64 group_index = page_index >> kPartitionGroupShift;
        const auto group_it = groups.find(group_index);
        if (group_it == groups.end() || !group_it->second) return nullptr;
        const auto page_it = group_it->second->pages.find(page_index);
        if (page_it == group_it->second->pages.end() || !page_it->second) return nullptr;
        const auto ent_it = page_it->second->entities.find(identity);
        return ent_it == page_it->second->entities.end() ? nullptr : &ent_it->second;
    }

    [[nodiscard]] bool HasEntity(PersistentIdentity identity) const noexcept {
        return FindEntity(identity) != nullptr;
    }

    [[nodiscard]] std::optional<PropertyValue> ReadField(
        PersistentIdentity identity,
        u32 field_id
    ) const {
        const EntityState* entity = FindEntity(identity);
        if (entity == nullptr) return std::nullopt;
        const auto it = entity->fields.find(field_id);
        return it == entity->fields.end() ? std::nullopt : std::optional<PropertyValue>(it->second);
    }

    template <class Callback>
    void ForEachEntity(Callback&& callback) const {
        for (const auto& [group_index, group] : groups) {
            (void)group_index;
            if (!group) continue;
            for (const auto& [page_index, page] : group->pages) {
                (void)page_index;
                if (!page) continue;
                for (const auto& [identity, entity] : page->entities) {
                    (void)identity;
                    callback(entity);
                }
            }
        }
    }
};
using WorldPartitionChunk = std::shared_ptr<const WorldPartitionBucket>;

namespace detail {
template <class Vector>
inline void EnsureAppendCapacity(Vector& vec, std::size_t extra) {
    if (extra == 0) return;
    const std::size_t size = vec.size();
    const std::size_t max_size = vec.max_size();
    if (extra > max_size - size) {
        vec.reserve(std::numeric_limits<std::size_t>::max());
        return;
    }
    const std::size_t required = size + extra;
    if (required <= vec.capacity()) return;
    const std::size_t cap = vec.capacity();
    const std::size_t doubled = (cap > max_size / 2) ? max_size : (cap * 2);
    vec.reserve(doubled > required ? doubled : required);
}

[[nodiscard]] inline WorldPartitionChunk PartitionUpsertEntity(
    const WorldPartitionChunk& previous,
    PartitionId partition_id,
    Revision revision,
    const EntityState& entity
) {
    auto next = previous ? std::make_shared<WorldPartitionBucket>(*previous)
                         : std::make_shared<WorldPartitionBucket>();
    next->partition_id = partition_id;
    next->revision = revision;
    next->version = previous ? (previous->version + 1) : 1;

    const u64 page_index = entity.identity.value >> kPartitionPageShift;
    const u64 group_index = page_index >> kPartitionGroupShift;

    WorldPartitionPageGroupPtr old_group;
    if (const auto git = next->groups.find(group_index); git != next->groups.end()) {
        old_group = git->second;
    }
    auto next_group = old_group ? std::make_shared<WorldPartitionPageGroup>(*old_group)
                                : std::make_shared<WorldPartitionPageGroup>();

    WorldPartitionPagePtr old_page;
    if (const auto pit = next_group->pages.find(page_index); pit != next_group->pages.end()) {
        old_page = pit->second;
    }
    auto next_page = old_page ? std::make_shared<WorldPartitionPage>(*old_page)
                              : std::make_shared<WorldPartitionPage>();

    const auto [it, inserted] = next_page->entities.emplace(entity.identity, entity);
    if (!inserted) {
        it->second = entity;
    } else {
        ++next->entity_count;
    }
    next_group->pages[page_index] = std::move(next_page);
    next->groups[group_index] = std::move(next_group);
    return next;
}

[[nodiscard]] inline WorldPartitionChunk PartitionEraseEntity(
    const WorldPartitionChunk& previous,
    PartitionId partition_id,
    Revision revision,
    PersistentIdentity identity,
    bool* erased = nullptr
) {
    if (erased != nullptr) *erased = false;
    if (!previous || !identity.IsValid()) return previous;

    const u64 page_index = identity.value >> kPartitionPageShift;
    const u64 group_index = page_index >> kPartitionGroupShift;
    const auto git = previous->groups.find(group_index);
    if (git == previous->groups.end() || !git->second) return previous;
    const auto pit = git->second->pages.find(page_index);
    if (pit == git->second->pages.end() || !pit->second) return previous;
    if (pit->second->entities.find(identity) == pit->second->entities.end()) return previous;

    auto next = std::make_shared<WorldPartitionBucket>(*previous);
    next->partition_id = partition_id;
    next->revision = revision;
    next->version = previous->version + 1;

    auto next_group = std::make_shared<WorldPartitionPageGroup>(*git->second);
    auto next_page = std::make_shared<WorldPartitionPage>(*pit->second);
    next_page->entities.erase(identity);
    if (next->entity_count != 0) --next->entity_count;
    if (erased != nullptr) *erased = true;

    if (next_page->entities.empty()) {
        next_group->pages.erase(page_index);
    } else {
        next_group->pages[page_index] = std::move(next_page);
    }
    if (next_group->pages.empty()) {
        next->groups.erase(group_index);
    } else {
        next->groups[group_index] = std::move(next_group);
    }
    return next;
}
} // namespace detail

struct PartitionedWorldSnapshot {
    ~PartitionedWorldSnapshot() = default;
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    Revision revision = 0;
    WorldTime time = 0;
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    std::map<PartitionId, WorldPartitionChunk> partitions;

    [[nodiscard]] bool HasPartition(PartitionId partition_id) const noexcept {
        return partitions.find(partition_id) != partitions.end();
    }

    [[nodiscard]] std::size_t PartitionCount() const noexcept {
        return partitions.size();
    }

    [[nodiscard]] std::size_t EntityCount() const noexcept {
        std::size_t total = 0;
        for (const auto& [pid, chunk] : partitions) {
            (void)pid;
            if (chunk) total += chunk->entity_count;
        }
        return total;
    }

    [[nodiscard]] const EntityState* FindEntity(
        PartitionId partition_id,
        PersistentIdentity identity
    ) const noexcept {
        const auto it = partitions.find(partition_id);
        return (it == partitions.end() || !it->second) ? nullptr : it->second->FindEntity(identity);
    }

    [[nodiscard]] const EntityState* FindEntity(PersistentIdentity identity) const noexcept {
        if (!identity.IsValid()) return nullptr;
        for (const auto& [pid, chunk] : partitions) {
            (void)pid;
            if (chunk) {
                if (const EntityState* found = chunk->FindEntity(identity)) return found;
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool HasEntity(
        PartitionId partition_id,
        PersistentIdentity identity
    ) const noexcept {
        return FindEntity(partition_id, identity) != nullptr;
    }

    [[nodiscard]] bool HasEntity(PersistentIdentity identity) const noexcept {
        return FindEntity(identity) != nullptr;
    }

    [[nodiscard]] std::optional<PropertyValue> ReadField(
        PartitionId partition_id,
        PersistentIdentity identity,
        u32 field_id
    ) const {
        const auto it = partitions.find(partition_id);
        if (it == partitions.end() || !it->second) return std::nullopt;
        return it->second->ReadField(identity, field_id);
    }

    [[nodiscard]] std::optional<PropertyValue> ReadField(
        PersistentIdentity identity,
        u32 field_id
    ) const {
        const EntityState* entity = FindEntity(identity);
        if (entity == nullptr) return std::nullopt;
        const auto field_it = entity->fields.find(field_id);
        return field_it == entity->fields.end() ? std::nullopt : std::optional<PropertyValue>(field_it->second);
    }

    [[nodiscard]] std::vector<PartitionId> PartitionIds() const {
        std::vector<PartitionId> ids(0);
        ids.reserve(partitions.size());
        for (const auto& [pid, chunk] : partitions) {
            (void)chunk;
            ids.push_back(pid);
        }
        return ids;
    }
};

struct DynamicObjectReceipt {
    ~DynamicObjectReceipt() = default;
    ErrorCode error_code = ErrorCode::SUCCESS;
    EntityHandle handle{};
    PersistentIdentity identity{};
    PartitionId partition_id = 0;
    Revision revision = 0;

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && handle.IsValid() && identity.IsValid();
    }
};

struct WorldRuntimeMetrics {
    u64 incremental_commits = 0;
    u64 full_world_copies = 0;
    u64 full_checkpoint_checks = 0;
    u64 partition_chunk_updates = 0;
    u64 occ_commits = 0;
    u64 occ_conflicts = 0;
    u64 entities_copied_for_snapshots = 0;
    u64 dynamic_objects_spawned = 0;
    u64 dynamic_objects_despawned = 0;
    u64 dynamic_objects_alive = 0;
};

// 进程内的采用令牌，不属于存档格式。规则/恢复代数补足纯修订无法识别的变化。
class WorldRuntime;
class WorldMigrationExecution;

struct WorldTransaction {
    ~WorldTransaction() = default;
    struct FieldExpectation {
        ~FieldExpectation() = default;
        PersistentIdentity entity{};
        u32 field_id = 0;
        PropertyValue expected{};
    };
    struct MinFieldExpectation {
        ~MinFieldExpectation() = default;
        PersistentIdentity entity{};
        u32 field_id = 0;
        PropertyValue minimum{};
    };
    struct PendingEntityCreate {
        ~PendingEntityCreate() = default;
        PartitionId partition_id = 0;
        PersistentIdentity identity{};
        std::map<u32, PropertyValue> fields;
    };

    const WorldRuntime* runtime = nullptr;
    TransactionContext occ{};
    Revision base_revision = 0;
    u64 base_binding_generation = 0;
    TransactionState state = TransactionState::TX_STATE_ABORTED;
    bool conflict_detected = false;
    bool require_exact_partition_versions = true;
    bool require_exact_revision = false;
    std::map<std::pair<PersistentIdentity, u32>, Revision> read_fields;
    std::map<PersistentIdentity, bool> read_existence;
    std::map<PartitionId, u64> read_partitions;
    std::vector<FieldExpectation> field_expectations = std::vector<FieldExpectation>(0);
    std::vector<MinFieldExpectation> min_expectations = std::vector<MinFieldExpectation>(0);
    std::vector<PendingEntityCreate> creates = std::vector<PendingEntityCreate>(0);
    std::vector<StateMutation> writes = std::vector<StateMutation>(0);
    std::map<PersistentIdentity, EntityState> staged_entities;
    std::set<std::pair<PersistentIdentity, u32>> written_fields;
};
struct WorldAdoptionBoundary {
    WorldCheckpoint checkpoint;
    u64 binding_generation = 0;
    // 借用来源实例身份，令牌仅在该实例生命周期内有效。
    const WorldRuntime* owner = nullptr;
};

// 版本升级必须由宿主提供显式转换。转换器读取旧检查点并写入独立的新检查点，
// 不得直接修改输入；目标运行时仍会对转换后的地址、版本、身份和事件序列做完整校验。
using WorldCheckpointMigration = std::function<ErrorCode(
    const WorldCheckpoint& source,
    WorldCheckpoint* migrated,
    std::string* error_message
)>;

namespace detail {
struct WorldRuntimeAuthorityTag {};

// 只读关系安装连续性；完整检查点和历史由运行时另行校验，不生成authority凭证。
// 类型键查找为O(T_before * log(T_after))，定义比较随文本、角色和属性规模增长；不复制输入。
inline ErrorCode CheckForkSeedDeclarationContinuity(
    const WorldCheckpoint& before, const WorldCheckpoint& after, std::string* error = nullptr
) {
    const auto fail = [error](const char* reason) {
        if (error != nullptr) *error = reason;
        return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    };
    if (before.profile != WorldRuntimeProfile::RELATIONS || after.profile != WorldRuntimeProfile::RELATIONS ||
        before.schema_version != kRelationsWorldCheckpointSchemaVersion || after.schema_version != before.schema_version ||
        !before.relations.IsPresent() || !after.relations.IsPresent() || after.definition_version <= before.definition_version)
        return fail("历史seed声明演化须使用完整关系格式并严格提升定义版本");
    const auto& source = before.relations.Get()->options;
    const auto& target = after.relations.Get()->options;
    if (RelationModel::ValidateOptions(source) != ErrorCode::SUCCESS ||
        RelationModel::ValidateOptions(target) != ErrorCode::SUCCESS)
        return fail("历史seed两端关系配置须各自合法");
    if (source.limits.source.id == target.limits.source.id &&
        (target.limits.source.version < source.limits.source.version ||
            (target.limits.source.version == source.limits.source.version && target.limits != source.limits)))
        return fail("历史seed额度来源版本回退或同版本额度改变");
    for (const auto& [key, definition] : source.types) {
        const auto found = target.types.find(key);
        if (found == target.types.end() || found->second != definition)
            return fail("历史seed既有关系声明须完整保留");
    }
    return ErrorCode::SUCCESS;
}
}

struct WorldRuleDefinitionView {
    const RuleImplementationSource* source = nullptr;
    RuleCompositionPolicy composition = RuleCompositionPolicy::STRICT;
    RuleBudget budget{};
    u64 companion_count = 0;
    u64 reaction_count = 0;
    u64 precondition_count = 0;
    u64 postcondition_count = 0;
};

// 锁内捕获完整状态和实际定义；共享身份不延长来源运行时寿命。
// 仅运行时能生成payload，裸检查点和公开采用令牌不能构造此捕获。
class WorldMigrationCapture {
public:
    WorldMigrationCapture() noexcept = default;
    ~WorldMigrationCapture() = default;
    WorldMigrationCapture(const WorldMigrationCapture&) = delete;
    WorldMigrationCapture& operator=(const WorldMigrationCapture&) = delete;
    [[nodiscard]] bool HasValue() const noexcept { return payload_ != nullptr; }
    [[nodiscard]] const WorldCheckpoint* Checkpoint() const noexcept {
        return payload_ ? &payload_->checkpoint : nullptr;
    }
    [[nodiscard]] u64 DefaultRuleCount() const noexcept { return payload_ ? payload_->rules.size() : 0; }
    [[nodiscard]] u64 RuleEntryCount() const noexcept { return payload_ ? payload_->catalog.entries.size() : 0; }
    [[nodiscard]] std::optional<WorldRuleDefinitionView> DefaultRule(RuleId id) const noexcept {
        if (!payload_) return std::nullopt;
        const auto found = payload_->rules.find(id);
        return found == payload_->rules.end() ? std::nullopt : View(*found->second);
    }
    [[nodiscard]] std::optional<WorldRuleDefinitionView> FindRule(RuleId id, const RuleImplementationSource& source) const noexcept {
        if (!payload_) return std::nullopt;
        const auto found = payload_->catalog.entries.find(detail::WorldRuleCatalogLookup{id, source});
        return found == payload_->catalog.entries.end() ? std::nullopt : View(*found->second);
    }
    [[nodiscard]] std::optional<WorldRuntimeDispatchPolicy> DispatchPolicy() const noexcept {
        return payload_ ? std::optional<WorldRuntimeDispatchPolicy>(payload_->dispatch) : std::nullopt;
    }
    void Swap(WorldMigrationCapture& other) noexcept { payload_.swap(other.payload_); }
private:
    static std::optional<WorldRuleDefinitionView> View(const RuleDefinition& rule) noexcept {
        return WorldRuleDefinitionView{&rule.source, rule.composition, rule.budget, rule.companions.size(),
            rule.reactions.size(), rule.preconditions.size(), rule.postconditions.size()};
    }
    struct Payload {
        ~Payload() = default;
        WorldCheckpoint checkpoint;
        detail::WorldRuleBindings rules;
        detail::WorldRuleCatalog catalog;
        WorldRuntimeDispatchPolicy dispatch;
        std::shared_ptr<const detail::WorldRuntimeAuthorityTag> authority;
        u64 generation = 0;
        Payload(const WorldCheckpoint& state, const detail::WorldRuleBindings& bindings,
            const detail::WorldRuleCatalog& existing, WorldRuntimeDispatchPolicy policy,
            const std::shared_ptr<const detail::WorldRuntimeAuthorityTag>& owner, u64 captured_generation)
            : checkpoint(state), rules(bindings), catalog(existing), dispatch(policy), authority(owner), generation(captured_generation) {
            for (const auto& [id, rule] : rules) catalog.entries.emplace(detail::WorldRuleCatalogKey{id, rule->source}, rule);
        }
    };
    std::unique_ptr<Payload> payload_;
    friend class WorldRuntime;
    friend class WorldMigrationExecution;
};

// 封闭捕获包含当时的完整状态与实际绑定；公开视图不允许修改来源。
// 来源身份独立于对象地址，持有身份不延长运行时寿命。
class WorldForkSeed {
public:
    WorldForkSeed() noexcept = default;
    WorldForkSeed(const WorldForkSeed& other)
        : payload_(other.payload_ ? std::make_unique<Payload>(*other.payload_) : nullptr) {}
    WorldForkSeed& operator=(const WorldForkSeed& other) {
        if (this != &other) { WorldForkSeed candidate(other); Swap(candidate); }
        return *this;
    }
    ~WorldForkSeed() = default;
    [[nodiscard]] bool IsPresent() const noexcept { return payload_ != nullptr; }
    [[nodiscard]] const WorldCheckpoint* View() const noexcept {
        return payload_ ? &payload_->checkpoint : nullptr;
    }
    [[nodiscard]] std::optional<WorldRuntimeDispatchPolicy> DispatchPolicy() const noexcept {
        return payload_ ? std::optional<WorldRuntimeDispatchPolicy>(payload_->dispatch) : std::nullopt;
    }
    void Swap(WorldForkSeed& other) noexcept { payload_.swap(other.payload_); }
private:
    struct Payload {
        ~Payload() = default;
        WorldCheckpoint checkpoint;
        detail::WorldRuleBindings rules;
        detail::WorldRuleCatalog catalog;
        WorldRuntimeDispatchPolicy dispatch;
        std::shared_ptr<const detail::WorldRuntimeAuthorityTag> authority;
        Payload(const WorldCheckpoint& captured, const detail::WorldRuleBindings& bindings,
            const detail::WorldRuleCatalog& definitions, WorldRuntimeDispatchPolicy policy, const std::shared_ptr<const detail::WorldRuntimeAuthorityTag>& owner)
            : checkpoint(captured), rules(bindings), catalog(definitions), dispatch(policy), authority(owner) {}
    };
    std::unique_ptr<Payload> payload_;
    friend class WorldRuntime;
};

// 宿主提供真实安装声明和实现；检查点中的声明不能替代实际绑定。
struct WorldRuntimeInstallation {
    ~WorldRuntimeInstallation() = default;
    WorldAddress address{};
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;
    WorldRuntimeProfile profile = WorldRuntimeProfile::SCALAR;
    std::optional<RelationOptions> relations;
    std::map<RuleId, RuleDefinition> rules;
    std::map<ActionId,RuleDefinition> in_flight{};
};

struct WorldRuntimeHistoricalRuleDefinition {
    ~WorldRuntimeHistoricalRuleDefinition() = default;
    RuleId rule_id = 0;
    RuleDefinition definition;
};

struct WorldRuntimeCatalogLimits {
    u64 max_entries = 4096;
    u64 max_callbacks = 16384;
    u64 max_source_bytes = 4ull * 1024 * 1024;
    [[nodiscard]] bool operator==(const WorldRuntimeCatalogLimits&) const = default;
};

// 拥有默认及历史实现；历史只供应默认集合之外的完整selector。
struct WorldRuntimeCatalogInstallation {
    ~WorldRuntimeCatalogInstallation() = default;
    WorldRuntimeInstallation installation;
    std::vector<WorldRuntimeHistoricalRuleDefinition> historical = std::vector<WorldRuntimeHistoricalRuleDefinition>(0);
    WorldRuntimeDispatchPolicy dispatch;
    WorldRuntimeCatalogLimits limits;
};

class WorldRuntime {
    struct MigrationProof {
        ~MigrationProof() = default;
        WorldCheckpoint source;
        WorldCheckpoint target;
        MigrationProof(const WorldCheckpoint& before, const WorldCheckpoint& after) : source(before), target(after) {}
    };
public:
    // 标准容器构造可能分配；允许失败传播给工厂/候选复制的异常边界。
    // 空 vector 使用大小构造，避免 MSVC Debug 的默认容器代理在 noexcept 中失败。
    explicit WorldRuntime(
        WorldAddress address,
        TimeDomainId time_domain = 1,
        WorldTime initial_time = 0,
        DefinitionVersion definition_version = 1,
        TimeDomainVersion time_domain_version = 1
    );

    // 显式启用关系；配置/版本错误不能默补，初始事实只允许由正式行动产生。
    WorldRuntime(WorldAddress address, TimeDomainId time_domain, WorldTime initial_time,
        DefinitionVersion definition_version, TimeDomainVersion time_domain_version,
        const RelationOptions& options);

    WorldRuntime(const WorldRuntime&) = delete;
    WorldRuntime& operator=(const WorldRuntime&) = delete;
    WorldRuntime(WorldRuntime&&) = delete;
    WorldRuntime& operator=(WorldRuntime&&) = delete;

    [[nodiscard]] WorldAddress GetAddress() const noexcept { return address_; }
    [[nodiscard]] WorldRuntimeProfile GetProfile() const noexcept { return profile_; }
    [[nodiscard]] WorldRuntimeDispatchPolicy GetDispatchPolicy() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return dispatch_;
    }

    [[nodiscard]] std::optional<WorldRuntimeCatalogLimits> GetCatalogLimits() const;

    [[nodiscard]] static bool IsScalarSnapshotRepresentation(const WorldSnapshot& snapshot) noexcept;
    // 不构造默认容器或默认来源，编码/作者可在I/O和规则执行前识别隐藏的关系元数据。
    [[nodiscard]] static bool IsScalarCheckpointRepresentation(const WorldCheckpoint& checkpoint) noexcept;
    [[nodiscard]] TimeDomainId GetTimeDomain() const noexcept { return time_domain_; }
    [[nodiscard]] DefinitionVersion GetDefinitionVersion() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return definition_version_;
    }
    [[nodiscard]] TimeDomainVersion GetTimeDomainVersion() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return time_domain_version_;
    }

    [[nodiscard]] Revision GetRevision() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return current_revision_;
    }

    [[nodiscard]] WorldTime GetWorldTime() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return current_time_;
    }

    [[nodiscard]] std::vector<RuleId> RegisteredRules() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<RuleId> result;
        result.reserve(rules_.size());
        for (const auto& entry:rules_) result.push_back(entry.first);
        return result;
    }

    [[nodiscard]] bool HasRule(RuleId rule_id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return rules_.contains(rule_id);
    }

    [[nodiscard]] ErrorCode CaptureProfileMigrationBoundary(
        WorldMigrationCapture* output,
        std::string* error_message = nullptr
    ) const;

    // 同步借用回调/定义并持有副本；复制失败不采用本次绑定，宿主已发布的变化保留，异常可传播。
    [[nodiscard]] ErrorCode RegisterRule(RuleId rule_id, const RuleEvaluator& evaluator) {
        RuleDefinition definition{.evaluator = evaluator};
        return RegisterRuleSet(rule_id, definition);
    }
    [[nodiscard]] ErrorCode RegisterRule(RuleId rule_id, const RuleEvaluator& evaluator,
        const RuleImplementationSource& source);

    [[nodiscard]] ErrorCode RegisterRuleSet(
        RuleId rule_id,
        const RuleDefinition& definition
    );

    [[nodiscard]] ErrorCode AddRuleCompanion(
        RuleId rule_id,
        RuleEvaluator evaluator
    );

    [[nodiscard]] ErrorCode AddRuleReaction(
        RuleId rule_id,
        RuleEvaluator evaluator
    );

    [[nodiscard]] ErrorCode AddRuleChecks(RuleId rule_id,
        const RulePrecondition& precondition, const RulePostcondition& postcondition,
        bool postcondition_needs_full_history = true);
    // Delta checks use actor, target and all changed or created entities at the publication boundary.
    [[nodiscard]] ErrorCode AddRuleChecksForDelta(RuleId rule_id,
        const RulePrecondition& precondition, const RulePostcondition& postcondition);

    [[nodiscard]] static PartitionId DefaultPartitionFor(PersistentIdentity identity) noexcept {
        if (!identity.IsValid()) return 0;
        return ((identity.value - 1) >> kPartitionPageShift) + 1;
    }

    [[nodiscard]] PartitionId PartitionOf(PersistentIdentity identity) const;

    [[nodiscard]] bool HasPartition(PartitionId partition_id) const;

    [[nodiscard]] std::size_t PartitionCount() const;

    [[nodiscard]] std::size_t PartitionEntityCount(PartitionId partition_id) const;

    [[nodiscard]] WorldPartitionChunk PartitionSnapshot(PartitionId partition_id) const;

    [[nodiscard]] PartitionedWorldSnapshot PartitionedSnapshot(
        std::span<const PartitionId> partition_ids
    ) const;

    [[nodiscard]] WorldRuntimeMetrics GetRuntimeMetrics() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return metrics_;
    }

    void SetHistoryRetentionPolicy(const WorldHistoryRetentionPolicy& policy) {
        std::lock_guard<std::mutex> lock(mutex_);
        history_policy_ = policy;
    }

    [[nodiscard]] WorldHistoryRetentionPolicy GetHistoryRetentionPolicy() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return history_policy_;
    }

    [[nodiscard]] Revision HistoryFloorRevision() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return history_floor_revision_;
    }

    [[nodiscard]] ActionId HistoryFloorActionId() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return history_floor_action_id_;
    }

    [[nodiscard]] ErrorCode CompactHistoryBefore(
        Revision floor_rev,
        std::span<const ActionId> pinned_actions = {},
        HistoryCompactionReceipt* out = nullptr,
        std::span<const RuleId> pinned_rule_ids = {}
    );

    // 仅压缩指定定时规则的历史，保留所有带请求键或回执的行动。
    [[nodiscard]] ErrorCode CompactScheduledHistoryBefore(
        Revision floor_rev,
        std::span<const RuleId> scheduled_rule_ids,
        HistoryCompactionReceipt* out = nullptr
    );

    [[nodiscard]] EntityReceipt CreateEntity(
        PersistentIdentity requested_identity = {},
        const std::map<u32, PropertyValue>& initial_fields = {}
    );

    [[nodiscard]] EntityReceipt CreateEntityInPartition(
        PartitionId partition_id,
        PersistentIdentity requested_identity = {},
        const std::map<u32, PropertyValue>& initial_fields = {}
    );

    [[nodiscard]] DynamicObjectReceipt SpawnDynamicObject(
        PartitionId partition_id,
        const std::map<u32, PropertyValue>& initial_fields = {}
    );

    [[nodiscard]] bool HasDynamicObject(EntityHandle handle) const;

    [[nodiscard]] ErrorCode GetDynamicObject(
        EntityHandle handle,
        EntityState* output,
        PartitionId* out_partition = nullptr
    ) const;

    [[nodiscard]] std::optional<PropertyValue> ReadDynamicField(
        EntityHandle handle,
        u32 field_id
    ) const;

    [[nodiscard]] ErrorCode UpdateDynamicObject(
        EntityHandle handle,
        const std::vector<StateMutation>& mutations
    );

    [[nodiscard]] ErrorCode DespawnDynamicObject(EntityHandle handle);

    [[nodiscard]] WorldPartitionChunk DynamicPartitionSnapshot(PartitionId partition_id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return FindDynamicPartitionLocked(partition_id);
    }

    [[nodiscard]] PartitionedWorldSnapshot DynamicPartitionedSnapshot(
        std::span<const PartitionId> partition_ids
    ) const;

    [[nodiscard]] WorldTransaction BeginTransaction() const;

    [[nodiscard]] std::optional<PropertyValue> ReadFieldInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id
    ) const;

    [[nodiscard]] bool HasEntityInTx(WorldTransaction& tx, PersistentIdentity entity) const;

    [[nodiscard]] WorldPartitionChunk ReadPartitionInTx(
        WorldTransaction& tx,
        PartitionId partition_id
    ) const;

    [[nodiscard]] ErrorCode CreateEntityInTx(
        WorldTransaction& tx,
        PartitionId partition_id,
        PersistentIdentity identity,
        const std::map<u32, PropertyValue>& initial_fields = {}
    ) const;

    [[nodiscard]] ErrorCode MutateInTx(
        WorldTransaction& tx,
        const StateMutation& mutation
    ) const;

    [[nodiscard]] ErrorCode SetFieldInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& value
    ) const;

    [[nodiscard]] ErrorCode AddFieldInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& delta
    ) const;

    [[nodiscard]] ErrorCode RequireFieldEqualsInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& expected
    ) const;

    [[nodiscard]] ErrorCode RequireFieldAtLeastInTx(
        WorldTransaction& tx,
        PersistentIdentity entity,
        u32 field_id,
        const PropertyValue& minimum
    ) const;

    [[nodiscard]] ErrorCode ValidateOCCContext(const TransactionContext& ctx) const;

    [[nodiscard]] ErrorCode CommitTransaction(
        WorldTransaction& tx,
        std::string* error_message = nullptr
    );

    [[nodiscard]] bool HasEntity(PersistentIdentity identity) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return identity.IsValid() && entities_.find(identity) != entities_.end();
    }

    [[nodiscard]] std::optional<PropertyValue> ReadField(
        PersistentIdentity identity,
        u32 field_id
    ) const;

    [[nodiscard]] WorldSnapshot Snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return SnapshotLocked();
    }

    [[nodiscard]] WorldSnapshot FilteredSnapshot(const SnapshotEntityFilter& filter) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return SnapshotLocked(&filter);
    }

    // The filtered view and all immutable partition pages belong to the same revision.
    [[nodiscard]] WorldSnapshot FilteredSnapshotWithPartitions(
        const SnapshotEntityFilter& filter, PartitionedWorldSnapshot& complete
    ) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto view = SnapshotLocked(&filter);
        auto pages = partitions_;
        complete.partitions.swap(pages);
        complete.address = address_;
        complete.time_domain = time_domain_;
        complete.revision = current_revision_;
        complete.time = current_time_;
        complete.profile = profile_;
        return view;
    }

    // 完整发行键由不可变来源派生；兄弟分支的同号句柄不能查询彼此对象。
    [[nodiscard]] std::optional<IssuedEntityIdentity> ResolveEntityIdentity(PersistentIdentity identity) const;

    [[nodiscard]] std::optional<IssuedActionIdentity> ResolveActionIdentity(ActionId id) const;

    [[nodiscard]] std::optional<IssuedEventIdentity> ResolveEventIdentity(EventId id) const;

    [[nodiscard]] std::optional<IssuedRelationIdentity> ResolveRelationIdentity(RelationIdentity id) const;

    [[nodiscard]] std::optional<EntityState> GetEntity(IssuedEntityIdentity identity) const;

    [[nodiscard]] std::optional<WorldEvent> GetEvent(IssuedEventIdentity identity) const;

    [[nodiscard]] RelationQueryResult GetRelation(IssuedRelationIdentity identity, WorldTime at_time) const;

    [[nodiscard]] WorldCheckpoint ExportCheckpoint() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ExportCheckpointLocked();
    }

    [[nodiscard]] WorldAdoptionBoundary CaptureAdoptionBoundary() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return {ExportCheckpointLocked(), binding_generation_, this};
    }

    [[nodiscard]] bool MatchesAdoptionBoundary(const WorldAdoptionBoundary& boundary) const;

    // 同步捕获关系状态、全部默认与既有历史目录；失败保留非空旧输出。
    [[nodiscard]] ErrorCode CaptureMigrationBoundary(
        WorldMigrationCapture* output, std::string* error_message = nullptr
    ) const;

    // 完整比较不分配；相同状态的独立实例及同址重建实例均拒绝。
    [[nodiscard]] bool MatchesMigrationBoundary(const WorldMigrationCapture& captured) const;

    // 历史解析交付独立定义副本；执行其mutable回调不改变正式封闭条目。
    [[nodiscard]] std::shared_ptr<const RuleDefinition> ResolveHistoricalRule(
        RuleId id, const RuleImplementationSource& source
    ) const;

    [[nodiscard]] static ErrorCode CheckCheckpoint(
        const WorldCheckpoint& checkpoint, std::string* error_message = nullptr
    );

    // 此处校验检查点结构与历史，恢复入口核对规则安装；诊断独立于两端来源，分配失败允许传播。
    // 标量沿用结构、语境和修订政策；关系另验证全部已知过去的保留。
    // 普通日志续帧的段版本由日志入口校验。
    [[nodiscard]] static ErrorCode CheckCheckpointHistory(
        const WorldCheckpoint& before, const WorldCheckpoint& after,
        std::string* error_message = nullptr
    );

    // 从本实例复制同版本规则绑定，并以指定检查点建立独立候选；不改写来源。
    // 评估器仍须遵守只读快照契约，捕获的外部可变对象不是隔离世界状态。
    [[nodiscard]] ErrorCode CloneForCheckpoint(
        const WorldCheckpoint& checkpoint, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) const;

    // Check actual immutable binding identities against a captured source.
    // Providers may only change declared slots; reusing a Source cannot replace
    // the existing callback object. This checks metadata, never invokes callbacks.
    [[nodiscard]] ErrorCode CheckRuleBindingDelta(
        const WorldMigrationCapture& source, std::span<const RuleId> allowed
    ) const;

    // 完整状态与规则一并交付；锁内确认原边界仍有效后只执行不抛出的交换。
    // 允许显式迁移升级版本。候选不可与本实例相同，失败保护正式状态。
    [[nodiscard]] ErrorCode CommitCandidateIfUnchanged(
        const WorldAdoptionBoundary& boundary, const WorldRuntime& candidate,
        std::string* error_message = nullptr, const WorldCheckpoint* expected_candidate = nullptr
    );

    // 同步捕获完整关系边界与实际规则。失败保护旧 seed，复制失败返回无效检查点。
    [[nodiscard]] ErrorCode CaptureForkSeed(
        WorldForkSeed* output, std::string* error_message = nullptr
    ) const;

    // 历史分叉只接受本实例真实捕获；父后续演化保留捕获有效性。
    // 操作地址重绑定到子分支，所有不可变发行来源和历史版本保持。
    [[nodiscard]] ErrorCode ExportCheckpointForBranch(
        WorldAddress branch_address, const WorldForkSeed& seed, WorldCheckpoint* output,
        std::string* error_message = nullptr
    ) const;

    // 当前分叉捕获完整状态；不执行历史合流或规则迁移。
    [[nodiscard]] ErrorCode ExportCheckpointForBranch(
        WorldAddress branch_address,
        WorldCheckpoint* output,
        std::string* error_message = nullptr
    ) const;

    // 历史候选使用捕获时的实际规则，旧版本不绑定父当前的新实现。
    [[nodiscard]] ErrorCode CloneForBranch(
        WorldAddress branch_address, const WorldForkSeed& seed, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) const;

    [[nodiscard]] ErrorCode CloneForBranch(
        WorldAddress branch_address, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) const;

    // RELATIONS冷安装先计量拥有型输入，再创建不可变目录和独立authority。
    // 诊断须独立于输入和旧输出；诊断自身分配可传播。成功前保护非空旧输出。
    [[nodiscard]] static ErrorCode CreateFromCheckpointWithCatalog(
        const WorldCheckpoint& checkpoint, const WorldRuntimeCatalogInstallation& supplied,
        std::unique_ptr<WorldRuntime>* output, std::string* error_message = nullptr
    );

    // 宿主协调的独立冷恢复：复用本实例已安装的规则、目录与调度策略构造新实例，
    // 完整验证目标检查点（含历史分支谱系与活动规则），不要求目标是当前活态历史的未来延伸。
    [[nodiscard]] ErrorCode ReinstantiateFromCheckpoint(
        const WorldCheckpoint& checkpoint, std::unique_ptr<WorldRuntime>* output,
        std::string* error_message = nullptr
    ) const;

    // 独立恢复须显式安装上下文与规则；完整成功后交换非空旧输出。
    // 同址 owner 的替换由宿主协调，不能作为存活 owner 的历史回退入口。
    [[nodiscard]] static ErrorCode CreateFromCheckpoint(
        const WorldCheckpoint& checkpoint, const WorldRuntimeInstallation& installation,
        std::unique_ptr<WorldRuntime>* output, std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode PrepareBranchCheckpoint(
        WorldAddress branch_address, WorldCheckpoint& branch, std::string* error_message
    );

public:
    [[nodiscard]] ErrorCode RestoreCheckpoint(
        const WorldCheckpoint& checkpoint, std::string* error_message = nullptr
    );

private:
    [[nodiscard]] ErrorCode RestoreCheckpointImpl(
        const WorldCheckpoint& checkpoint, std::string* error_message,
        std::unique_ptr<MigrationProof>* prepared_migration
    );

public:
    // 不提供隐式迁移。调用方必须明确声明如何把旧定义/时间域的检查点
    // 转换到当前运行时，再由同一无污染恢复路径验证并交换目标容器。
    [[nodiscard]] ErrorCode RestoreCheckpointWithMigration(
        const WorldCheckpoint& source,
        const WorldCheckpointMigration& migration,
        std::string* error_message = nullptr
    );

    [[nodiscard]] std::optional<ActionRecord> GetAction(ActionId action_id) const;

    [[nodiscard]] std::optional<ActionRecord> GetAction(IssuedActionIdentity identity) const;

    [[nodiscard]] std::vector<WorldEvent> GetEventsAfter(Revision revision) const;

    // 仅推进单域时刻，不执行领域到期。事件存储成功后才采用时间、修订和
    // 序列；分配失败保护完整旧边界及输出，调用者可用同一时刻重试。
    [[nodiscard]] ErrorCode AdvanceTime(
        WorldTime new_time,
        Revision* out_revision = nullptr
    );

    // Projection reads only the supplied boundary. New identities and their
    // relationships belong to the projected action until the kernel commits it.
    struct ProjectedEffects {
        std::vector<StateMutation> values;
        std::map<PersistentIdentity,EntityState> created;
        u64 next_identity{};
        Revision revision{};
        std::optional<RelationSection> relations;
        WorldTime time{};
    };

    [[nodiscard]] static std::optional<ProjectedEffects> ProjectCancellation(
        const ActionSnapshot& boundary,ActionEvaluation evaluation
    ) {
        if (!boundary.request.action_id || boundary.request.requested_state!=ActionState::CANCELLED ||
            evaluation.state!=ActionState::CANCELLED || !evaluation.reservation_mutations.empty()) return std::nullopt;
        std::vector<StateMutation> releases;
        std::string issue;
        if (BuildReservationRelease(boundary.reservations,&releases,&issue)!=ErrorCode::SUCCESS) return std::nullopt;
        evaluation.mutations.insert(evaluation.mutations.end(),releases.begin(),releases.end());
        evaluation.state=ActionState::COMPLETED;
        return ProjectImmediate(boundary,evaluation);
    }

    [[nodiscard]] static std::optional<ProjectedEffects> ProjectImmediate(
        const ActionSnapshot& boundary, const ActionEvaluation& evaluation
    ) {
        if (evaluation.state!=ActionState::COMPLETED || !evaluation.reservation_mutations.empty() ||
            evaluation.created_entities.size()>=std::numeric_limits<Revision>::max()-boundary.revision)
            return std::nullopt;
        ProjectedEffects output;
        output.next_identity=boundary.next_identity;
        output.revision=boundary.revision+1;
        for (const auto& created:evaluation.created_entities) {
            if (!created.identity.IsValid() || boundary.HasEntity(created.identity) ||
                !output.next_identity || output.created.contains(created.identity)) return std::nullopt;
            auto& entity=output.created[created.identity];
            entity.identity=created.identity;
            entity.fields=created.fields;
            entity.born.address=boundary.address;
            entity.born.revision=output.revision++;
            if (created.identity.value>=output.next_identity)
                output.next_identity=created.identity.value==std::numeric_limits<u64>::max()?0:created.identity.value+1;
        }
        output.time=evaluation.resulting_time.value_or(boundary.time);
        if (output.time<boundary.time) return std::nullopt;
        for (const auto& mutation:evaluation.mutations)
            if (!boundary.ReadField(mutation.entity,mutation.field_id)) return std::nullopt;
        std::map<PersistentIdentity,EntityState> overlay;
        if (ApplyMutationsToOverlay(boundary.entities,overlay,evaluation.mutations,nullptr)!=ErrorCode::SUCCESS)
            return std::nullopt;
        for (const auto& mutation:evaluation.mutations) {
            const auto& fields=overlay.at(mutation.entity).fields;
            const auto field=fields.find(mutation.field_id);
            if (field==fields.end()) output.values.push_back({mutation.entity,mutation.field_id,MutationOp::REMOVE,mutation.value});
            else output.values.push_back({mutation.entity,mutation.field_id,MutationOp::SET,field->second});
        }
        if (!evaluation.relation_effects.empty()) {
            if (!boundary.relations.Get() || boundary.profile!=WorldRuntimeProfile::RELATIONS) return std::nullopt;
            RelationState updated;
            const auto revision=output.revision;
            std::map<PersistentIdentity,EntityState> identities;
            if (!output.created.empty()) {
                for (const auto& [id,_]:boundary.entities) identities[id].identity=id;
                for (const auto& [id,_]:output.created) identities[id].identity=id;
            }
            if (RelationModel::PrepareEffects(*boundary.relations.Get(),output.created.empty()?boundary.entities:identities,
                {boundary.address,revision,output.time,revision,boundary.request.rule_id},
                evaluation.relation_effects,&updated,nullptr)!=ErrorCode::SUCCESS) return std::nullopt;
            output.relations.emplace(updated);
        }
        return output;
    }

    [[nodiscard]] ErrorCode RegisterDriverRule(RuleId id,const RuleImplementationSource& source) {
        if (!source.IsValid()) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        RuleDefinition definition;
        definition.source=source;
        definition.driver_input=true;
        definition.evaluator=[](const ActionSnapshot& snapshot) {
            if (snapshot.driver_input) return snapshot.driver_input->evaluation;
            ActionEvaluation rejected;
            rejected.state=ActionState::REJECTED;
            rejected.reason="此法则需要由驱动提交本次计算结果";
            return rejected;
        };
        return RegisterRuleSet(id,definition);
    }

    [[nodiscard]] ActionReceipt SubmitDriverAction(const ActionRequest& request,DriverInput input) {
        if (input.evaluation.state!=ActionState::COMPLETED || request.parameters.empty() ||
            !input.evaluation.reservation_mutations.empty() || request.WorldOrigin()) {
            ActionReceipt denied;
            denied.error_code=ErrorCode::ERR_WORLD_ACTION_INVALID;
            return denied;
        }
        return SubmitActionImpl(request,nullptr,std::make_shared<const DriverInput>(std::move(input)));
    }

    [[nodiscard]] ActionReceipt SubmitAction(const ActionRequest& input_request) {
        return SubmitActionImpl(input_request, nullptr);
    }

    using EvolutionStepCallback = std::function<ErrorCode(WorldRuntime&, std::string*)>;
    using EvolutionStateValidator = std::function<ErrorCode(const WorldSnapshot&, std::string*)>;

    // 单时间域、单所有者的 O(1) 历史开销原子推进事务：
    // 仅保存当前实体/关系/活动行动与序列游标作为回滚标记（不复制历史 actions_/events_/receipts_），
    // 提交前核对锁定规则绑定与实体状态契约；任意失败或异常均原子回滚至事务前完整边界。
    [[nodiscard]] ErrorCode RunAtomicEvolution(
        const EvolutionStepCallback& step_fn,
        const EvolutionStateValidator& state_validator,
        std::string* error_message = nullptr
    );

    [[nodiscard]] ErrorCode SubmitActionWithStateValidator(
        const ActionRequest& input_request,
        const ActionStateValidator& validator,
        std::shared_ptr<const ActionReceipt>* out_shared_receipt,
        std::string* out_error_reason = nullptr
    );

    [[nodiscard]] ErrorCode SubmitActionWithDeltaValidator(
        const ActionRequest& input_request,
        const ActionDeltaValidator& validator,
        std::shared_ptr<const ActionReceipt>* out_shared_receipt,
        std::string* out_error_reason = nullptr
    );
    // A validator that opts into the evaluator's filtered view can name additional required entities.
    [[nodiscard]] ErrorCode SubmitActionWithDeltaValidationScope(
        const ActionRequest& input_request,
        const ActionDeltaValidator& validator,
        std::optional<std::span<const PersistentIdentity>> validation_entities,
        std::shared_ptr<const ActionReceipt>* out_shared_receipt,
        std::string* out_error_reason = nullptr,
        core::Value::Array* observations = nullptr
    );

    [[nodiscard]] ActionReceipt SubmitScopedAction(
        const ActionRequest& input_request,
        const ActionScope& scope
    );

    // 启动一个需要跨越多个结算边界的行动。规则评估器在此阶段返回
    // PREPARED/RUNNING/WAITING，并可通过 reservation_mutations 扣除预约资源。
    [[nodiscard]] ActionReceipt StartLongAction(const ActionRequest& input_request) {
        return StartLongActionImpl(input_request, nullptr);
    }

    [[nodiscard]] ActionReceipt StartScopedLongAction(
        const ActionRequest& input_request,
        const ActionScope& scope
    );

    // 推进或终止长行动。终止状态默认释放尚未消耗的预约；完成状态消费预约。
    [[nodiscard]] ActionReceipt AdvanceLongAction(
        ActionId action_id,
        ActionState requested_state,
        std::optional<WorldTime> requested_time = std::nullopt,
        u64 request_id = 0
    );

    [[nodiscard]] ActionReceipt AdvanceScopedLongAction(
        ActionId action_id,
        ActionState requested_state,
        const ActionScope& scope,
        std::optional<WorldTime> requested_time = std::nullopt,
        u64 request_id = 0
    );

    [[nodiscard]] std::optional<ActiveLongAction> GetActiveLongAction(ActionId action_id) const;
    [[nodiscard]] std::vector<ActiveLongAction> ActiveActions() const;

private:
    struct ActionDeltaCandidate {
        ~ActionDeltaCandidate() = default;
        RequestKind kind = RequestKind::SUBMIT_ACTION;
        bool fresh = true;
        ActionState expected_active_state = ActionState::PROPOSED;

        Revision base_revision = 0;
        WorldTime base_time = 0;
        u64 base_mutation_seq = 0;
        u64 base_binding_generation = 0;
        DefinitionVersion base_definition_version = 1;
        TimeDomainVersion base_time_domain_version = 1;
        u64 base_next_identity = 1;
        ActionId base_next_action_id = 1;
        EventId base_next_event_id = 1;

        Revision new_revision = 0;
        WorldTime new_time = 0;
        u64 next_identity = 1;
        ActionId action_id = 0;
        ActionId next_action_id = 1;
        EventId next_event_id = 1;

        std::vector<std::pair<PartitionId, EntityState>> created_entities =
            std::vector<std::pair<PartitionId, EntityState>>(0);
        std::vector<WorldEvent> created_events = std::vector<WorldEvent>(0);
        std::map<PersistentIdentity, EntityState> updated_entities;
        std::set<std::pair<PersistentIdentity, u32>> written_fields;
        TransactionContext occ_writes{};

        bool update_relations = false;
        RelationSection next_relations;

        std::optional<ActionRecord> action_record;
        bool erase_active_action = false;
        std::optional<ActiveLongAction> active_action;
        std::optional<CachedRequestReceipt> cached_receipt;
        WorldEvent committed_event{};

        std::size_t copied_entities_for_snapshot = 0;
        bool used_full_world_snapshot = false;
        bool used_rule_entity_filter = false;

        std::map<ActionId, ActionRecord>::node_type action_node;
        std::map<ActionId, ActiveLongAction>::node_type active_node;
        std::map<u64, CachedRequestReceipt>::node_type receipt_node;
        std::vector<std::map<PersistentIdentity, EntityState>::node_type> new_entity_nodes =
            std::vector<std::map<PersistentIdentity, EntityState>::node_type>(0);
        std::vector<std::map<PersistentIdentity, PartitionId>::node_type> new_entity_part_nodes =
            std::vector<std::map<PersistentIdentity, PartitionId>::node_type>(0);
        std::vector<std::pair<PartitionId, WorldPartitionChunk>> existing_part_updates =
            std::vector<std::pair<PartitionId, WorldPartitionChunk>>(0);
        std::vector<std::map<PartitionId, WorldPartitionChunk>::node_type> new_part_nodes =
            std::vector<std::map<PartitionId, WorldPartitionChunk>::node_type>(0);
        std::vector<PartitionId> existing_part_rev_ids = std::vector<PartitionId>(0);
        std::vector<std::map<PartitionId, Revision>::node_type> new_part_rev_nodes =
            std::vector<std::map<PartitionId, Revision>::node_type>(0);
        std::vector<PersistentIdentity> existing_ent_rev_ids = std::vector<PersistentIdentity>(0);
        std::vector<std::map<PersistentIdentity, Revision>::node_type> new_ent_rev_nodes =
            std::vector<std::map<PersistentIdentity, Revision>::node_type>(0);
        std::vector<std::pair<PersistentIdentity, u32>> existing_field_rev_keys =
            std::vector<std::pair<PersistentIdentity, u32>>(0);
        std::vector<std::map<std::pair<PersistentIdentity, u32>, Revision>::node_type> new_field_rev_nodes =
            std::vector<std::map<std::pair<PersistentIdentity, u32>, Revision>::node_type>(0);
    };

    [[nodiscard]] bool HasActiveRuleLocked(RuleId rule_id) const noexcept;
    // 最后声明的守卫先于最终锁析构。return 的拥有型结果先构造；若其复制失败，
    // 异常计数增加，候选丢弃；正常返回才共同采用，不依赖可选 NRVO。
    class NormalReturnAdoption {
    public:
        NormalReturnAdoption(WorldRuntime& owner, ActionDeltaCandidate& candidate) noexcept
            : owner_(owner), candidate_(candidate), exceptions_(std::uncaught_exceptions()) {}
        NormalReturnAdoption(const NormalReturnAdoption&) = delete;
        NormalReturnAdoption& operator=(const NormalReturnAdoption&) = delete;
        ~NormalReturnAdoption() noexcept {
            if (std::uncaught_exceptions() == exceptions_) owner_.AdoptActionDeltaLocked(candidate_);
        }
    private:
        WorldRuntime& owner_;
        ActionDeltaCandidate& candidate_;
        int exceptions_;
    };

    void CaptureActionSnapshotLocked(
        const RuleDefinition& definition,
        const ActionRequest& request,
        const ActionScope* scope,
        const ActiveLongAction* active,
        WorldTime eval_time,
        ActionSnapshot& snapshot,
        ActionDeltaCandidate& delta,
        std::map<PersistentIdentity, EntityState>& relation_extra_entities,
        std::optional<WorldCheckpoint>& postcondition_base
    ) const;

    [[nodiscard]] static ErrorCode EvaluatePostconditionsForDelta(
        const RuleDefinition& definition,
        ActionSnapshot& before_snapshot,
        std::optional<WorldCheckpoint>& postcondition_base,
        const ActionDeltaCandidate& delta,
        std::string* error_message,
        std::map<PersistentIdentity, EntityState>* validation_rows = nullptr
    );

    [[nodiscard]] ErrorCode TryBeginActionCommitLocked(
        ActionDeltaCandidate& delta,
        const ActionRequest& request_key,
        RequestKind kind,
        const char* conflict_reason,
        const char* stale_reason,
        ActionReceipt& receipt,
        bool& hit_cached,
        ActionReceipt& cached_out
    );

    [[nodiscard]] ActionReceipt CommitActionDeltaImpl(
        ActionDeltaCandidate& delta,
        const ActionRequest& request_key,
        RequestKind kind,
        const char* conflict_reason,
        const char* stale_reason,
        ActionReceipt& receipt
    );

    [[nodiscard]] static constexpr bool IsPublishedInstantActionState(ActionState state) noexcept {
        switch (state) {
            case ActionState::PREPARED:
            case ActionState::RUNNING:
            case ActionState::WAITING:
            case ActionState::COMPLETED:
            case ActionState::REJECTED:
            case ActionState::CANCELLED:
            case ActionState::INTERRUPTED:
            case ActionState::EXPIRED:
            case ActionState::FAILED:
                return true;
            default:
                return false;
        }
    }

    [[nodiscard]] ErrorCode PrepareInstantActionDelta(
        const ActionRequest& request,
        const ActionScope* scope,
        const ActionStateValidator* state_validator,
        const ActionDeltaValidator* delta_validator,
        ActionReceipt& receipt,
        ActionDeltaCandidate& delta,
        bool& hit_cached,
        ActionReceipt& cached_out,
        std::optional<std::span<const PersistentIdentity>> validation_entities = std::nullopt,
        const std::shared_ptr<core::Value::Array>& observations = {},
        const std::shared_ptr<const DriverInput>& driver = {}
    );

    void MaybeAutoCompactHistory();
    [[nodiscard]] ErrorCode CompactHistoryBeforeImpl(Revision floor_rev,
        std::span<const ActionId> pinned_actions, HistoryCompactionReceipt* out,
        std::span<const RuleId> pinned_rule_ids, std::optional<std::span<const RuleId>> scheduled_rule_ids);
    ErrorCode AddRuleChecksImpl(RuleId rule_id, const RulePrecondition& precondition,
        const RulePostcondition& postcondition, bool needs_history, bool accepts_delta);

    [[nodiscard]] ActionReceipt SubmitActionImpl(
        const ActionRequest& input_request,
        const ActionScope* scope,
        const std::shared_ptr<const DriverInput>& driver = {}
    );

    [[nodiscard]] ActionReceipt StartLongActionImpl(
        const ActionRequest& input_request,
        const ActionScope* scope
    );

    [[nodiscard]] ActionReceipt AdvanceLongActionImpl(
        ActionId action_id,
        ActionState requested_state,
        const ActionScope* scope,
        std::optional<WorldTime> requested_time,
        u64 request_id
    );

    template<class Container>
    [[nodiscard]] static bool CanAppend(const Container& values, std::size_t count = 1) noexcept {
        return values.size() <= values.max_size() && count <= values.max_size() - values.size();
    }

    [[nodiscard]] static bool AppendReason(std::string& destination, const std::string& reason);

    // 已知完整边界的过去不可被普通恢复或采用替换；迁移只转换当前字段与版本。
    [[nodiscard]] static ErrorCode CheckHistoryPreserved(
        const WorldCheckpoint& before, const WorldCheckpoint& after, bool explicit_migration,
        std::string* error = nullptr
    );

    // 封闭seed沿原安装分叉；跨配置仅在各自完整合法边界及声明连续性成立后比较历史。
    [[nodiscard]] static ErrorCode CheckForkSeedHistoryPreserved(
        const WorldCheckpoint& before, const WorldCheckpoint& after, std::string* error
    );

    // 调用路径分别核配置；此处复用完整出生链、历史前缀及发行游标的原判断顺序。
    [[nodiscard]] static ErrorCode CheckHistoryPrefix(
        const WorldCheckpoint& before, const WorldCheckpoint& after, bool explicit_migration,
        std::string* error
    );

    [[nodiscard]] static PublicationOrigin OriginForPublication(
        WorldRuntimeProfile profile, WorldAddress address, TimeDomainId time_domain,
        DefinitionVersion definition_version, TimeDomainVersion time_domain_version,
        EventId event_id, Revision revision, WorldTime time, WorldEventKind kind,
        PersistentIdentity entity = {}, ActionId action_id = 0, RuleId rule_id = 0
    ) noexcept;

    [[nodiscard]] static u64 TakeSequence(u64& sequence) noexcept;

    [[nodiscard]] static bool ValidRuleDefinition(const RuleDefinition& rule,
        bool allow_empty_source = false) noexcept;

    // 纯输入计量不复制宿主callable；全部selector逐对检查，不以覆盖减小额度。
    [[nodiscard]] static ErrorCode CheckCatalogInstallation(const WorldRuntimeCatalogInstallation& supplied) noexcept;

    [[nodiscard]] static const detail::WorldRuleEntry* FindActiveRule(
        const detail::WorldRuleBindings& defaults, const detail::WorldRuleCatalog& catalog,
        WorldRuntimeDispatchPolicy dispatch, WorldRuntimeProfile profile, const ActiveLongAction& active
    ) noexcept;

    [[nodiscard]] static ErrorCode CheckActiveRule(
        const detail::WorldRuleBindings& defaults, const detail::WorldRuleCatalog& catalog,
        WorldRuntimeDispatchPolicy dispatch, WorldRuntimeProfile profile, const ActiveLongAction& active
    ) noexcept;

    [[nodiscard]] static const detail::WorldRuleEntry* FindCatalogEntry(
        const detail::WorldRuleCatalog& catalog, RuleId id, const RuleImplementationSource& source
    ) noexcept;

    [[nodiscard]] static bool HasPublishedRuleConflict(
        const detail::WorldRuleCatalog& catalog, RuleId id, const RuleImplementationSource& source
    ) noexcept;

    [[nodiscard]] static bool CatalogResolvesCheckpoint(
        const detail::WorldRuleCatalog& catalog, const WorldCheckpoint& checkpoint
    ) noexcept;

    [[nodiscard]] static bool CatalogMatchesBindings(
        const detail::WorldRuleCatalog& catalog, const detail::WorldRuleBindings& bindings,
        WorldRuntimeProfile profile = WorldRuntimeProfile::RELATIONS
    ) noexcept;

    [[nodiscard]] static bool CatalogWithinCapacity(const detail::WorldRuleCatalog& catalog) noexcept;

    [[nodiscard]] static bool CatalogCanAdd(const detail::WorldRuleCatalog& catalog, const RuleDefinition& incoming) noexcept;

    // 低层采用保留已封闭历史；重叠定义必须复用同一不可变条目身份。
    [[nodiscard]] static ErrorCode MergeRuleCatalog(const detail::WorldRuleCatalog& existing,
        detail::WorldRuleCatalog& candidate, const detail::WorldRuleBindings& bindings, const WorldCheckpoint& checkpoint
    );

    [[nodiscard]] static ErrorCode CreateWithCatalog(const WorldCheckpoint& checkpoint,
        const detail::WorldRuleBindings& bindings, const detail::WorldRuleCatalog& catalog,
        WorldRuntimeDispatchPolicy dispatch, std::unique_ptr<WorldRuntime>* output, std::string* error_message
    );

    [[nodiscard]] bool MatchesCheckpointLocked(const WorldCheckpoint& before) const;

    [[nodiscard]] ErrorCode PrepareActionDeltaPublication(
        ActionDeltaCandidate& delta,
        const ActionSnapshot& snapshot,
        const std::map<PersistentIdentity, EntityState>& relation_extra_entities,
        const ActionRecord* existing_action,
        const ActiveLongAction* base_active,
        const ActionRequest& input_request,
        const ActionRequest& request_key,
        RequestKind kind,
        const ActionEvaluation& evaluation,
        const RuleEvaluationTrace& trace,
        std::size_t mutation_count,
        WorldTime committed_time,
        ActionReceipt* receipt
    ) const;

    [[nodiscard]] ErrorCode PrepareActionAdoptionLocked(
        ActionDeltaCandidate& delta,
        std::string* error_message
    );

    void AdoptActionDeltaLocked(ActionDeltaCandidate& delta) noexcept;

    [[nodiscard]] static bool AppendPhaseRecord(std::vector<ActionPhaseRecord>& phases, const ActionPhaseRecord& phase);

    [[nodiscard]] WorldCheckpoint ExportCheckpointLocked() const;
    [[nodiscard]] WorldCheckpoint ExportCheckpointLocked(const WorldCheckpoint* since) const;

    [[nodiscard]] static bool FitsU32(std::size_t value) noexcept {
        return value <= static_cast<std::size_t>(std::numeric_limits<u32>::max());
    }

    [[nodiscard]] static ErrorCode ValidateCheckpoint(
        const WorldCheckpoint& checkpoint,
        WorldAddress expected_address,
        TimeDomainId expected_time_domain,
        DefinitionVersion expected_definition_version,
        TimeDomainVersion expected_time_domain_version,
        std::string* error_message
    );

    // 逐事实与逐阶段双向核验，保留祖先来源；历史来源与当前安装分别校验。
    [[nodiscard]] static ErrorCode ValidateRelationCheckpoint(
        const WorldCheckpoint& checkpoint, std::string* error_message
    );

    [[nodiscard]] bool CanAllocateEventIdLocked() const noexcept {
        return next_event_id_ != 0;
    }

    [[nodiscard]] EventId AllocateEventIdLocked() noexcept;

    [[nodiscard]] bool TryGetCachedReceiptLocked(
        u64 request_id,
        RequestKind kind,
        const ActionRequest& request,
        ActionReceipt* cached,
        bool* conflict
    ) const;

    [[nodiscard]] bool CanAdvanceRevisionLocked() const noexcept {
        return current_revision_ != std::numeric_limits<Revision>::max();
    }

    [[nodiscard]] static bool IsRejectedState(ActionState state) noexcept;

    [[nodiscard]] static bool IsTerminalActionState(ActionState state) noexcept;

    [[nodiscard]] static bool IsLongActionPhaseState(ActionState state) noexcept;

    [[nodiscard]] static bool IsAllowedTransition(
        ActionState from,
        ActionState to
    ) noexcept;

    [[nodiscard]] static ErrorCode ValidateReservations(
        const std::vector<StateMutation>& reservations,
        std::string* error_message
    );

    [[nodiscard]] static ErrorCode BuildReservationRelease(
        const std::vector<StateMutation>& reservations,
        std::vector<StateMutation>* releases,
        std::string* error_message
    );

    struct MutationOrigin {
        std::size_t source_index = 0;
        std::size_t mutation_index = 0;
        MutationOp operation = MutationOp::SET;
    };

    [[nodiscard]] static ErrorCode MergeMutationList(
        const std::vector<StateMutation>& source,
        std::size_t source_index,
        RuleCompositionPolicy policy,
        std::vector<StateMutation>* destination,
        std::map<std::pair<PersistentIdentity, u32>, MutationOrigin>* origins,
        std::string* error_message
    );

    [[nodiscard]] static ErrorCode MergeEvaluations(
        const std::vector<ActionEvaluation>& evaluations,
        RuleCompositionPolicy policy,
        ActionEvaluation* merged,
        std::string* error_message
    );

    // 所有关系效果均从本结算 before 重建；暂身份只用于只读观察，不能关闭本结算新事实。
    [[nodiscard]] static ErrorCode PrepareEvaluationRelations(
        const ActionSnapshot& base, const std::map<PersistentIdentity, EntityState>& entities,
        ActionId action_id, WorldTime time, const std::vector<RelationEffect>& effects,
        RelationSection* output, std::string* error
    );

    [[nodiscard]] static bool AppendContributions(
        const std::vector<ActionEvaluation>& results, bool reaction, u32 round, u32 effect_begin,
        std::vector<RelationContribution>* contributions
    );

    static void EvaluateRule(
        const RuleDefinition& definition,
        const ActionSnapshot& base_snapshot,
        ActionId action_id,
        const std::map<PersistentIdentity, EntityState>* relation_extra_entities,
        RuleEvaluationTrace& trace,
        std::map<PersistentIdentity, EntityState>& touched_entities
    );

    [[nodiscard]] static ErrorCode CheckRuleOutcome(const RuleDefinition& definition,
        const ActionSnapshot& before, const WorldCheckpoint& candidate, std::string* error);

    [[nodiscard]] WorldSnapshot SnapshotLocked(const SnapshotEntityFilter* filter = nullptr) const;
    void CopyFilteredEntitiesLocked(const SnapshotEntityFilter& filter, std::map<PersistentIdentity, EntityState>& out) const;

    [[nodiscard]] static bool ValidFieldMap(const std::map<u32, PropertyValue>& fields) noexcept;

    [[nodiscard]] static bool ValueAtLeast(
        const PropertyValue& actual,
        const PropertyValue& minimum
    ) noexcept;

    [[nodiscard]] static ErrorCode ApplySingleMutation(
        EntityState& entity,
        u32 field_id,
        MutationOp op,
        const PropertyValue& value,
        std::string* error_message
    );

    [[nodiscard]] static ErrorCode ApplyMutationsToOverlay(
        const std::map<PersistentIdentity, EntityState>& base,
        std::map<PersistentIdentity, EntityState>& overlay,
        const std::vector<StateMutation>& mutations,
        std::string* error_message
    );

    [[nodiscard]] static ErrorCode ApplyMutations(
        std::map<PersistentIdentity, EntityState>& candidate,
        const std::vector<StateMutation>& mutations,
        std::string* error_message
    );

    void EnsurePartitionIndexSyncedLocked() const;

    [[nodiscard]] PartitionId PartitionOfLocked(PersistentIdentity identity) const noexcept;

    [[nodiscard]] WorldPartitionChunk FindPartitionLocked(PartitionId partition_id) const noexcept {
        const auto it = partitions_.find(partition_id);
        return it == partitions_.end() ? nullptr : it->second;
    }

    [[nodiscard]] WorldPartitionChunk FindDynamicPartitionLocked(PartitionId partition_id) const noexcept {
        const auto it = dynamic_partitions_.find(partition_id);
        return it == dynamic_partitions_.end() ? nullptr : it->second;
    }

    [[nodiscard]] Revision GetPartitionWriteRevisionLocked(PartitionId partition_id) const noexcept {
        const auto it = partition_write_revisions_.find(partition_id);
        return it == partition_write_revisions_.end() ? 0 : it->second;
    }

    [[nodiscard]] Revision GetEntityWriteRevisionLocked(PersistentIdentity identity) const noexcept {
        const auto it = entity_write_revisions_.find(identity);
        return it == entity_write_revisions_.end() ? 0 : it->second;
    }

    [[nodiscard]] Revision GetFieldWriteRevisionLocked(PersistentIdentity identity, u32 field_id) const noexcept {
        const auto it = field_write_revisions_.find(std::make_pair(identity, field_id));
        return it == field_write_revisions_.end() ? 0 : it->second;
    }

    [[nodiscard]] EntityReceipt CreateEntityInPartitionImpl(
        std::optional<PartitionId> explicit_partition,
        PersistentIdentity requested_identity,
        const std::map<u32, PropertyValue>& initial_fields
    );

    struct DynamicObjectSlot {
        ~DynamicObjectSlot() = default;
        u32 generation = 1;
        bool alive = false;
        PartitionId partition_id = 0;
        PersistentIdentity identity{};
        EntityState state{};
    };

    WorldAddress address_{};
    TimeDomainId time_domain_ = 0;
    DefinitionVersion definition_version_ = 1;
    TimeDomainVersion time_domain_version_ = 1;
    WorldRuntimeProfile profile_ = WorldRuntimeProfile::SCALAR;
    RelationSection relations_;
    BranchOriginSection branch_;
    std::shared_ptr<const detail::WorldRuntimeAuthorityTag> authority_;
    // 首次恢复只适用于未采用边界；实体、行动、时间和恢复均关闭该入口。
    bool checkpoint_installed_ = false;
    std::unique_ptr<MigrationProof> migration_proof_;
    mutable std::mutex mutex_;
    u64 binding_generation_ = 0;
    u64 mutation_seq_ = 0;
    Revision current_revision_ = 0;
    WorldTime current_time_ = 0;
    u64 next_identity_ = 1;
    ActionId next_action_id_ = 1;
    EventId next_event_id_ = 1;
    std::map<PersistentIdentity, EntityState> entities_;
    mutable u64 partition_sync_generation_ = 0;
    mutable std::map<PersistentIdentity, PartitionId> entity_partitions_;
    mutable std::map<PartitionId, WorldPartitionChunk> partitions_;
    struct FilteredPartition {
        std::weak_ptr<const WorldPartitionBucket> source;
        std::vector<const EntityState*> selected;
    };
    mutable std::map<u32, PropertyValue> cached_excluded_fields_;
    mutable std::map<PartitionId, FilteredPartition> filtered_partitions_;
    mutable std::map<PartitionId, Revision> partition_write_revisions_;
    mutable std::map<PersistentIdentity, Revision> entity_write_revisions_;
    mutable std::map<std::pair<PersistentIdentity, u32>, Revision> field_write_revisions_;
    RecentWriteHistoryTracker<64> occ_write_history_{};
    detail::WorldRuleBindings rules_;
    detail::WorldRuleCatalog catalog_;
    WorldRuntimeDispatchPolicy dispatch_;
    std::map<ActionId, ActionRecord> actions_;
    std::map<ActionId, ActiveLongAction> active_actions_;
    std::map<u64, CachedRequestReceipt> receipts_;
    std::vector<WorldEvent> events_ = std::vector<WorldEvent>(0);
    std::vector<DynamicObjectSlot> dynamic_slots_ = std::vector<DynamicObjectSlot>(0);
    std::vector<u32> free_dynamic_slots_ = std::vector<u32>(0);
    u64 next_dynamic_identity_ = 1;
    std::map<PartitionId, WorldPartitionChunk> dynamic_partitions_;
    WorldRuntimeMetrics metrics_{};
    WorldHistoryRetentionPolicy history_policy_{};
    Revision history_floor_revision_ = 0;
    ActionId history_floor_action_id_ = 0;
    friend class WorldDurableStore;
    friend class WorldMigrationExecution;
};

} // namespace worldloom::kernel

#ifdef WORLDLOOM_RESTORE_STRICT_MACRO
#pragma pop_macro("STRICT")
#undef WORLDLOOM_RESTORE_STRICT_MACRO
#endif
