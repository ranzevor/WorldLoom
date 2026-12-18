#pragma once

#include <worldloom/kernel/world_migration_decision.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::kernel {

namespace detail {
// 普通值增长判定；最大值在加法前拒绝，不持有或改写运行时代数。
[[nodiscard]] constexpr std::optional<u64> NextWorldMigrationBindingGeneration(u64 current) noexcept {
    if (current == std::numeric_limits<u64>::max()) return std::nullopt;
    return current + 1;
}
}

// 非零额度分别限制规范原字节、目录来源文本和回调数量。
// std::function捕获对象的内部存储及同步宿主代码耗时由宿主控制。
struct WorldMigrationExecutionOptions {
    WorldMigrationCodecOptions codec;
    u64 max_registrations = 4096;
    u64 max_specification_bytes = 8ull * 1024 * 1024;
    u64 max_rule_entries = 4096;
    u64 max_rule_callbacks = 16384;
    u64 max_rule_source_bytes = 4ull * 1024 * 1024;
    u64 max_result_entries = 100000;
    u64 max_typed_result_bytes = 16ull * 1024 * 1024;
};

enum class WorldMigrationQueryState : u8 {
    VALUE = 1, ABSENT = 2, PRESERVED = 3, UNKNOWN = 4, NOT_APPLICABLE = 5, UNSUPPORTED = 6
};
struct WorldMigrationQueryValue {
    ~WorldMigrationQueryValue() = default;
    WorldMigrationQueryState state = WorldMigrationQueryState::UNKNOWN;
    std::optional<PropertyValue> value;
    [[nodiscard]] bool operator==(const WorldMigrationQueryValue&) const = default;
};

struct WorldMigrationPreservedMarker {
    [[nodiscard]] bool operator==(const WorldMigrationPreservedMarker&) const = default;
};
struct WorldMigrationTypedQueryValue {
    ~WorldMigrationTypedQueryValue() = default;
    WorldMigrationQueryState state = WorldMigrationQueryState::UNKNOWN;
    std::variant<std::monostate, RelationTypeDefinition, RelationLimits,
        WorldMigrationPreservedMarker, WorldMigrationActiveProbeResult> value;
    [[nodiscard]] bool operator==(const WorldMigrationTypedQueryValue&) const = default;
};

struct WorldMigrationGlobalExecutor {
    std::function<ErrorCode(const WorldCheckpoint&, const WorldMigrationPlanDocument&,
        std::optional<WorldCheckpoint>*, std::string*)> execute;
};
struct WorldMigrationFieldValue {
    ~WorldMigrationFieldValue() = default;
    std::optional<PropertyValue> value;
};
struct WorldMigrationFieldExecutor {
    std::function<ErrorCode(const std::optional<PropertyValue>&, const WorldMigrationFieldMapping&,
        std::optional<WorldMigrationFieldValue>*, std::string*)> execute;
};
struct WorldMigrationInverseExecutor {
    std::function<ErrorCode(const PropertyValue&, const WorldMigrationFieldMapping&,
        std::optional<PropertyValue>*, std::string*)> execute;
};
struct WorldMigrationQueryExecutor {
    std::function<ErrorCode(const WorldCheckpoint&, const WorldCheckpoint&, const WorldMigrationQuery&,
        std::optional<WorldMigrationQueryValue>*, std::string*)> execute;
};
struct WorldMigrationRecoveryExecutor {
    std::function<ErrorCode(std::span<const u8>, const WorldMigrationPlanDocument&,
        std::optional<WorldCheckpoint>*, std::string*)> execute;
};
struct WorldMigrationTypedQueryExecutor {
    std::function<ErrorCode(const WorldCheckpoint&, const WorldCheckpoint&, const WorldMigrationQuery&,
        std::optional<WorldMigrationTypedQueryValue>*, std::string*)> execute;
};
using WorldMigrationExecutor = std::variant<WorldMigrationGlobalExecutor, WorldMigrationFieldExecutor,
    WorldMigrationInverseExecutor, WorldMigrationQueryExecutor, WorldMigrationRecoveryExecutor,
    WorldMigrationTypedQueryExecutor>;

struct WorldMigrationExecutionRegistration {
    ~WorldMigrationExecutionRegistration() = default;
    WorldMigrationReference reference;
    std::vector<u8> specification = std::vector<u8>(0);
    WorldMigrationExecutor executor;
};
struct WorldMigrationDecisionRegistration {
    ~WorldMigrationDecisionRegistration() = default;
    WorldMigrationReference reference;
    std::vector<u8> document = std::vector<u8>(0);
};
struct WorldMigrationCapturedRuleSelection {
    ~WorldMigrationCapturedRuleSelection() = default;
    RuleImplementationSource source;
};
struct WorldMigrationNewRuleSelection {
    ~WorldMigrationNewRuleSelection() = default;
    RuleDefinition definition;
};
struct WorldMigrationDefaultRuleSelection {
    ~WorldMigrationDefaultRuleSelection() = default;
    RuleId rule_id = 0;
    std::variant<WorldMigrationCapturedRuleSelection, WorldMigrationNewRuleSelection> selection;
};
struct WorldMigrationHistoricalRuleDefinition {
    ~WorldMigrationHistoricalRuleDefinition() = default;
    RuleId rule_id = 0;
    RuleDefinition definition;
};
struct WorldMigrationExecutionInputs {
    ~WorldMigrationExecutionInputs() = default;
    std::vector<WorldMigrationExecutionRegistration> registrations = std::vector<WorldMigrationExecutionRegistration>(0);
    std::vector<WorldMigrationDecisionRegistration> decisions = std::vector<WorldMigrationDecisionRegistration>(0);
    std::vector<WorldMigrationDefaultRuleSelection> defaults = std::vector<WorldMigrationDefaultRuleSelection>(0);
    std::vector<WorldMigrationHistoricalRuleDefinition> historical = std::vector<WorldMigrationHistoricalRuleDefinition>(0);
};

enum class WorldMigrationRuleOrigin : u8 { LIVE_DEFAULT = 1, CAPTURED_CATALOG = 2, HOST_HISTORICAL = 3, HOST_NEW = 4 };
enum class WorldMigrationExecutionUse : u8 { GLOBAL = 1, FIELD = 2, INVERSE = 3, QUERY = 4, RECOVERY = 5, TYPED_QUERY = 6 };
enum class WorldMigrationQueryRun : u8 { PREPARED = 1, SOURCE_RESTORED = 2, TARGET_RESTORED = 3 };
struct WorldMigrationExecutedReference {
    ~WorldMigrationExecutedReference() = default;
    WorldMigrationReference reference;
    WorldMigrationExecutionUse use = WorldMigrationExecutionUse::GLOBAL;
};
struct WorldMigrationResolvedRule {
    ~WorldMigrationResolvedRule() = default;
    WorldMigrationRuleSelector selector;
    WorldMigrationRuleOrigin origin = WorldMigrationRuleOrigin::LIVE_DEFAULT;
    bool is_target_default = false;
};
struct WorldMigrationExecutedQuery {
    ~WorldMigrationExecutedQuery() = default;
    WorldMigrationReference reference;
    WorldMigrationQueryRun run = WorldMigrationQueryRun::PREPARED;
    WorldMigrationQueryValue result;
};
struct WorldMigrationExecutedTypedQuery {
    ~WorldMigrationExecutedTypedQuery() = default;
    WorldMigrationReference reference;
    WorldMigrationQueryRun run = WorldMigrationQueryRun::PREPARED;
    WorldMigrationTypedQueryValue result;
};
struct WorldMigrationSpecificationRecord {
    ~WorldMigrationSpecificationRecord() = default;
    WorldMigrationReference reference;
    WorldMigrationExecutionUse use = WorldMigrationExecutionUse::GLOBAL;
    std::vector<u8> bytes = std::vector<u8>(0);
};
struct WorldMigrationDecisionRecord {
    ~WorldMigrationDecisionRecord() = default;
    WorldMigrationNamedKey item;
    WorldMigrationReference reference;
    std::vector<u8> bytes = std::vector<u8>(0);
};
struct WorldMigrationExecutionReport {
    ~WorldMigrationExecutionReport() = default;
    SHA256::Digest plan_sha256;
    std::vector<WorldMigrationExecutedReference> executions = std::vector<WorldMigrationExecutedReference>(0);
    std::vector<WorldMigrationResolvedRule> rules = std::vector<WorldMigrationResolvedRule>(0);
    std::vector<WorldMigrationExecutedQuery> queries = std::vector<WorldMigrationExecutedQuery>(0);
    std::vector<WorldMigrationNamedKey> approved_items = std::vector<WorldMigrationNamedKey>(0);
    std::vector<WorldMigrationSpecificationRecord> specifications = std::vector<WorldMigrationSpecificationRecord>(0);
    std::vector<WorldMigrationDecisionRecord> decisions = std::vector<WorldMigrationDecisionRecord>(0);
    u64 reservation_actions_checked = 0;
    u64 replayed_source_requests = 0;
    u64 replayed_target_requests = 0;
    bool source_restored = false;
    bool target_restored = false;
    std::vector<WorldMigrationExecutedTypedQuery> typed_queries = std::vector<WorldMigrationExecutedTypedQuery>(0);
};

class WorldPreparedMigration {
public:
    WorldPreparedMigration() noexcept = default;
    ~WorldPreparedMigration() = default;
    WorldPreparedMigration(const WorldPreparedMigration&) = delete;
    WorldPreparedMigration& operator=(const WorldPreparedMigration&) = delete;
    [[nodiscard]] bool HasValue() const noexcept { return payload_ != nullptr; }
    [[nodiscard]] const WorldCheckpoint* SourceCheckpoint() const noexcept {
        return payload_ ? payload_->captured.Checkpoint() : nullptr;
    }
    [[nodiscard]] const WorldCheckpoint* TargetCheckpoint() const noexcept {
        return payload_ ? &payload_->target : nullptr;
    }
    [[nodiscard]] const WorldMigrationSource* Source() const noexcept { return payload_ ? &payload_->source : nullptr; }
    [[nodiscard]] const WorldMigrationSource* TargetSegment() const noexcept { return payload_ ? &payload_->target_segment : nullptr; }
    [[nodiscard]] const WorldMigrationLink* Link() const noexcept { return payload_ ? &payload_->link : nullptr; }
    [[nodiscard]] const WorldMigrationExecutionReport* Report() const noexcept { return payload_ ? &payload_->report : nullptr; }
    [[nodiscard]] std::span<const u8> PlanBytes() const noexcept {
        return payload_ ? std::span<const u8>(payload_->plan_bytes) : std::span<const u8>{};
    }
    void Swap(WorldPreparedMigration& other) noexcept { payload_.swap(other.payload_); }
private:
    struct Payload {
        ~Payload() = default;
        WorldMigrationCapture captured;
        WorldMigrationSource source, target_segment;
        WorldMigrationPlan plan;
        std::vector<u8> plan_bytes = std::vector<u8>(0);
        WorldCheckpoint target;
        WorldMigrationLink link;
        WorldMigrationExecutionReport report;
        std::unique_ptr<WorldRuntime> candidate;
        detail::WorldRuleCatalog target_catalog;
        detail::WorldRuleBindings target_defaults;
        WorldRuntimeDispatchPolicy target_dispatch;
        u64 candidate_generation = 0;
    };
    std::unique_ptr<Payload> payload_;
    friend class WorldMigrationExecution;
};

enum class WorldMigrationAdoptionState : u8 { APPLIED = 1, INVALID_PREPARED = 2, STALE_SOURCE = 3,
    INVALID_CANDIDATE = 4, SEQUENCE_EXHAUSTED = 5 };
struct WorldMigrationAdoptionReceipt {
    WorldMigrationAdoptionState state = WorldMigrationAdoptionState::INVALID_PREPARED;
    ErrorCode error_code = ErrorCode::ERR_WORLD_MIGRATION_INVALID;
    [[nodiscard]] bool Applied() const noexcept { return state == WorldMigrationAdoptionState::APPLIED; }
};

class WorldMigrationExecution {
    using Code = ErrorCode;
    using Payload = WorldPreparedMigration::Payload;
    using Registry = std::vector<WorldMigrationExecutionRegistration>;
    struct ResultBudget {
        u64 entries = 0;
        u64 typed_bytes = 0;
    };
public:
    // 同步借用所有输入，成功交付独占候选；输入可借用旧Prepared的只读视图。
    // 宿主回调只收到独立状态，引用捕获的外部资源仍由宿主保持生命周期。
    // 诊断存储须独立于借用输入、旧输出及运行所有者，分配失败允许传播。
    [[nodiscard]] static Code Prepare(WorldRuntime& owner, const WorldMigrationSource& source,
        std::span<const u8> plan_bytes, const WorldMigrationExecutionInputs& inputs, WorldPreparedMigration* output,
        std::string* error_message = nullptr, const WorldMigrationExecutionOptions& requested_options = {});

    // 同步借用正式捕获的完整目标和安装；调用期间不能Swap或销毁捕获。
    // 只比较候选，不核source authority或授予采用权；锁异常允许传播。
    // 不分配或复制callable；完整状态比较随数据规模增长，历史解析为O(H log R)。
    [[nodiscard]] static bool MatchesCandidateBoundary(
        const WorldRuntime& candidate, const WorldMigrationCapture& expected
    );

    // 单所有者调用；锁内比较和共同交付不分配，互斥锁异常允许传播。
    // 成功后相同Prepared因正式代数变化返回陈旧，不再次执行任何宿主回调。
    [[nodiscard]] static WorldMigrationAdoptionReceipt Adopt(WorldRuntime& owner, const WorldPreparedMigration& prepared);
private:
    static Code Fail(Code code, const char* message, std::string* output);
    static bool OptionsValid(const WorldMigrationExecutionOptions& options) noexcept;
    static WorldMigrationExecutionUse ExecutionUse(const WorldMigrationExecutor& executor) noexcept;
    static bool SameInstallation(const detail::WorldRuleCatalog& actual, const detail::WorldRuleBindings& defaults,
        const detail::WorldRuleCatalog& expected, const detail::WorldRuleBindings& expected_defaults) noexcept;
    // candidate锁由调用入口持有；顺序与正式采用的完整守卫一致。
    static bool MatchesCandidateLocked(const WorldRuntime& candidate, u64 generation,
        WorldRuntimeDispatchPolicy dispatch, const WorldCheckpoint& checkpoint,
        const detail::WorldRuleCatalog& catalog, const detail::WorldRuleBindings& defaults);
    static bool SameLogicalReference(const WorldMigrationReference& a, const WorldMigrationReference& b) noexcept {
        return a.key == b.key && a.version == b.version;
    }
    static bool ValidReference(const WorldMigrationReference& reference) noexcept {
        return migration_detail::ValidKey(reference.key) && reference.version != 0;
    }
    static Code CaptureOwner(WorldRuntime& owner, const WorldMigrationExecutionOptions& options,
        WorldMigrationCapture* output, std::string* error);
    static Code CheckRegistry(const WorldMigrationExecutionInputs& inputs, const WorldMigrationExecutionOptions& options,
        std::string* error);

    static Code CheckInstallationInputBudget(const WorldMigrationExecutionInputs& inputs,
        const WorldMigrationExecutionOptions& options, std::string* error,
        bool allow_empty_target = false);
    template<class Executor, class Call>
    static Code Execute(const Registry& registry, const WorldMigrationReference& reference, Call call,
        WorldMigrationExecutionReport* report, WorldMigrationExecutionUse use, std::string* error) {
        const auto found = std::find_if(registry.begin(), registry.end(), [&](const auto& registration) {
            return registration.reference == reference && std::holds_alternative<Executor>(registration.executor);
        });
        if (found == registry.end()) return Fail(Code::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND, "迁移缺少确切用途、版本或规范执行器", error);
        const auto code = call(std::get<Executor>(found->executor));
        if (code != Code::SUCCESS) return code;
        report->executions.push_back({reference, use});
        return Code::SUCCESS;
    }
    static Code CheckResultBudget(const WorldMigrationPlanDocument& plan, const WorldMigrationCapture& captured,
        const WorldMigrationExecutionInputs& inputs,
        const WorldMigrationExecutionOptions& options, ResultBudget* output, std::string* error);
    static void CloneSource(const WorldMigrationSource& source, WorldMigrationSource* output);
    static Code CheckFieldExecutions(const Registry& registry, const WorldMigrationPlanDocument& plan,
        const WorldCheckpoint& target, WorldMigrationExecutionReport* report, std::string* error);
    static Code CheckDecisions(const std::vector<WorldMigrationDecisionRegistration>& decisions,
        const WorldMigrationPlanDocument& plan, const WorldCheckpoint& source, const WorldCheckpoint& target,
        WorldMigrationExecutionReport* report, const WorldMigrationExecutionOptions& options, std::string* error);
    static Code CheckRuleBudget(const detail::WorldRuleCatalog& catalog, const WorldMigrationExecutionOptions& options,
        std::string* error, bool allow_empty_source = false);
    static Code ResolveInstallation(const WorldMigrationCapture& captured, const WorldMigrationPlanDocument& plan,
        const WorldMigrationExecutionInputs& inputs, const WorldMigrationExecutionOptions& options,
        detail::WorldRuleCatalog* output_catalog, detail::WorldRuleBindings* output_defaults,
        WorldMigrationExecutionReport* report, std::string* error);
    static Code CheckReservations(const WorldCheckpoint& target, WorldMigrationExecutionReport* report, std::string* error);
    static Code RunQueries(const Registry& registry, const WorldMigrationPlanDocument& plan,
        const WorldCheckpoint& source, const WorldCheckpoint& target, WorldMigrationQueryRun run,
        Payload& p, ResultBudget* budget, std::string* error);
    static bool QueryApplies(const WorldMigrationQuery& query, WorldMigrationQueryRun run) noexcept;
    // 不复制或编码宿主任意大对象；同一结果只扣嵌套条目及完整规范值字节一次。
    static Code MeasureTypedValue(const WorldMigrationTypedQueryValue& value, const RelationLimits* limits,
        ResultBudget* budget, std::string* error);
    static Code RunTypedQuery(const Registry& registry, const WorldMigrationPlanDocument& plan,
        const WorldCheckpoint& source, const WorldCheckpoint& target, const WorldMigrationQuery& query,
        WorldMigrationQueryRun run, Payload& p, ResultBudget* budget, std::string* error);
    // 每个场景从独立target-first恢复；request_id=0保证真实评估不命中旧请求缓存。
    static Code ExecuteProbe(const WorldMigrationActiveProbeResult& expected, const WorldCheckpoint& target,
        std::span<const u8> base_bytes, const Payload& p, WorldMigrationActiveProbeResult* output, std::string* error);
    static Code VerifyRecovery(const Registry& registry, const WorldMigrationPlanDocument& plan, Payload& p,
        ResultBudget* budget, const WorldMigrationExecutionOptions& options, std::string* error);
    // 源恢复沿捕获的原安装；补齐历史解析不启用目录或改变已有额度。
    static Code CreateCapturedSource(const WorldCheckpoint& checkpoint, const WorldMigrationCapture& captured,
        const detail::WorldRuleCatalog& supplied_catalog, std::unique_ptr<WorldRuntime>* output,
        bool profile_evolution, std::string* error);
    static Code ReplayCachedRequests(WorldRuntime& runtime, const WorldCheckpoint& checkpoint, u64* count, std::string* error);
};

} // namespace worldloom::kernel
