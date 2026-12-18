#include <worldloom/kernel/world_runtime.hpp>
#include "../support/world_runtime_catalog_fixtures.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "single";
std::size_t offset = 0, checks = 0;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Observe() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
void Arm(std::size_t point) noexcept { remaining = point; calls = 0; injected = false; armed = true; }
}

#if defined(_MSC_VER)
#define WORLDLOOM_CATALOG_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_CATALOG_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new(std::size_t size) {
    Observe();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    Observe();
    const auto align = static_cast<std::size_t>(alignment);
#if defined(_WIN32)
    if (auto* value = ::_aligned_malloc(size == 0 ? 1 : size, align)) return value;
#else
    const auto bytes = size == 0 ? align : size;
    if (bytes > std::numeric_limits<std::size_t>::max() - (align - 1)) throw std::bad_alloc();
    if (auto* value = std::aligned_alloc(align, (bytes + align - 1) / align * align)) return value;
#endif
    throw std::bad_alloc();
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete[](void* value, const std::nothrow_t&) noexcept { ::operator delete[](value); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_CATALOG_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete[](value, alignment); }
#undef WORLDLOOM_CATALOG_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::runtime_catalog;
void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d calls=%zu reason=%s\n",
            stage, mode, offset, injected, calls, reason);
        std::exit(1);
    }
}
bool DefinitionEqual(const RuleDefinition& left, const RuleDefinition& right) {
    const auto callback = [](const RuleEvaluator& a, const RuleEvaluator& b) {
        return bool(a) == bool(b) && a.target_type() == b.target_type();
    };
    return left.source == right.source && left.composition == right.composition &&
        left.budget.max_reaction_rounds == right.budget.max_reaction_rounds &&
        left.budget.max_derived_events == right.budget.max_derived_events && callback(left.evaluator, right.evaluator) &&
        std::equal(left.companions.begin(), left.companions.end(), right.companions.begin(), right.companions.end(), callback) &&
        std::equal(left.reactions.begin(), left.reactions.end(), right.reactions.begin(), right.reactions.end(), callback);
}
bool InstallationEqual(const WorldRuntimeCatalogInstallation& left, const WorldRuntimeCatalogInstallation& right) {
    const auto& a = left.installation;
    const auto& b = right.installation;
    return a.address == b.address && a.time_domain == b.time_domain && a.definition_version == b.definition_version &&
        a.time_domain_version == b.time_domain_version && a.profile == b.profile && a.relations == b.relations &&
        left.dispatch == right.dispatch && left.limits == right.limits &&
        std::equal(a.rules.begin(), a.rules.end(), b.rules.begin(), b.rules.end(),
            [](const auto& x, const auto& y) { return x.first == y.first && DefinitionEqual(x.second, y.second); }) &&
        std::equal(left.historical.begin(), left.historical.end(), right.historical.begin(), right.historical.end(),
            [](const auto& x, const auto& y) { return x.rule_id == y.rule_id && DefinitionEqual(x.definition, y.definition); });
}
bool SameView(const std::optional<WorldRuleDefinitionView>& left, const std::optional<WorldRuleDefinitionView>& right) {
    if (left.has_value() != right.has_value()) return false;
    return !left || (left->source == right->source && *left->source == *right->source &&
        left->composition == right->composition && left->budget.max_reaction_rounds == right->budget.max_reaction_rounds &&
        left->budget.max_derived_events == right->budget.max_derived_events &&
        left->companion_count == right->companion_count && left->reaction_count == right->reaction_count);
}
struct SavedRuntime {
    const WorldRuntime* pointer;
    WorldMigrationCapture capture;
    WorldRuntimeDispatchPolicy policy;
    std::optional<WorldRuntimeCatalogLimits> limits;
    std::optional<WorldRuleDefinitionView> default_rule, first, second;
    explicit SavedRuntime(const WorldRuntime& world)
        : pointer(&world), policy(world.GetDispatchPolicy()), limits(world.GetCatalogLimits()) {
        Require(world.CaptureMigrationBoundary(&capture) == ErrorCode::SUCCESS, "真实旧所有者封闭捕获成立");
        Require(capture.DispatchPolicy() == policy, "旧捕获保存实际分派政策");
        default_rule = capture.DefaultRule(fixture::kRule);
        first = capture.FindRule(fixture::kRule, fixture::Source(1));
        second = capture.FindRule(fixture::kRule, fixture::Source(2));
    }
    void Check(const WorldRuntime& world) const {
        Require(&world == pointer && world.GetDispatchPolicy() == policy && world.GetCatalogLimits() == limits &&
            world.ExportCheckpoint() == *capture.Checkpoint() && world.MatchesMigrationBoundary(capture),
            "旧所有者指针、实际政策、目录额度、完整状态、身份与代数保持");
        WorldMigrationCapture now;
        Require(world.CaptureMigrationBoundary(&now) == ErrorCode::SUCCESS && now.DispatchPolicy() == capture.DispatchPolicy() &&
            now.DefaultRuleCount() == capture.DefaultRuleCount() && now.RuleEntryCount() == capture.RuleEntryCount() &&
            SameView(now.DefaultRule(fixture::kRule), default_rule) && SameView(now.FindRule(fixture::kRule, fixture::Source(1)), first) &&
            SameView(now.FindRule(fixture::kRule, fixture::Source(2)), second),
            "旧默认和全部确切目录的共享定义身份与元信息保持");
    }
};
struct CopyFailure {
    bool reject = false;
    bool observed = false;
};
struct ThrowingCopy {
    RuleEvaluator forward;
    std::string owned;
    std::shared_ptr<CopyFailure> failure;
    ThrowingCopy(const RuleEvaluator& callback, std::shared_ptr<CopyFailure> state)
        : forward(callback), owned(180, 'c'), failure(std::move(state)) {}
    ThrowingCopy(const ThrowingCopy& other) : forward(other.forward), owned(other.owned), failure(other.failure) {
        if (failure->reject) {
            failure->observed = true;
            throw std::runtime_error("宿主规则复制拒绝");
        }
    }
    ActionEvaluation operator()(const ActionSnapshot& snapshot) const { return forward(snapshot); }
};
bool SameImmutableRequest(const ActionRequest& left, const ActionRequest& right) {
    return left.address == right.address && left.actor == right.actor && left.target == right.target &&
        left.rule_id == right.rule_id && left.expected_revision == right.expected_revision && left.parameters == right.parameters;
}
void CheckHistoryPrefix(const WorldCheckpoint& before, const WorldCheckpoint& after, ActionId published) {
    Require(after.actions.size() == before.actions.size() + (before.actions.contains(published) ? 0u : 1u) &&
        after.events.size() == before.events.size() + 1 &&
        std::equal(before.events.begin(), before.events.end(), after.events.begin()) &&
        after.receipts.size() == before.receipts.size() + 1, "阶段发布只追加一行动阶段、一事件和一请求缓存");
    for (const auto& [id, action] : before.actions) {
        const auto& current = after.actions.at(id);
        if (id == published) {
            Require(current.phases.size() == action.phases.size() + 1 &&
                std::equal(action.phases.begin(), action.phases.end(), current.phases.begin()) &&
                SameImmutableRequest(current.request, action.request),
                "原行动全部阶段前缀与地址、实体、规则、参数及期望修订逐字段保持");
        } else {
            Require(current == action, "其他行动完整记录逐字段保持");
        }
    }
    for (const auto& [id, active] : before.active_actions)
        if (id != published) Require(after.active_actions.at(id) == active, "其他活动的完整请求、启动边界及预约保持");
    for (const auto& [key, cached] : before.receipts)
        Require(after.receipts.at(key) == cached, "全部原缓存的类型、完整请求和完整回执逐字段保持");
}
void CheckEffects(const WorldCheckpoint& before, const WorldCheckpoint& after, const ActionReceipt& receipt,
    u64 version, ActionState state, i64 resource_change) {
    Require(receipt.Succeeded() && receipt.state == state && receipt.effects_applied && receipt.reason.empty() &&
        receipt.rule_source == fixture::Source(version) && receipt.reaction_rounds == (version == 1 ? 2u : 1u) &&
        receipt.derived_event_count == (version == 1 ? 4u : 2u),
        "正式回执采用确切主、伴随、反应来源及该版本预算");
    Require(fixture::Field(after, 1) - fixture::Field(before, 1) == resource_change &&
        fixture::Field(after, 2) - fixture::Field(before, 2) == static_cast<i64>(version) &&
        fixture::Field(after, 3) - fixture::Field(before, 3) == static_cast<i64>(version * 10) &&
        fixture::Field(after, 4) - fixture::Field(before, 4) == static_cast<i64>(version * 100),
        "资源、主、伴随及反应的实际字段效果区分两个版本");
    Require(after.revision == before.revision + 1 && receipt.revision == after.revision && receipt.time == after.time &&
        after.entities.at({2}) == before.entities.at({2}) && WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS,
        "一次行动正式发布且非目标实体与完整检查点保持正确");
    const auto& action = after.actions.at(receipt.action_id);
    const auto& phase = action.phases.back();
    Require(action.state == receipt.state && action.rule_source == receipt.rule_source && action.revision == receipt.revision &&
        action.time == receipt.time && action.reason == receipt.reason && action.reaction_rounds == receipt.reaction_rounds &&
        action.derived_event_count == receipt.derived_event_count && action.relation_effect_count == receipt.relation_effect_count &&
        action.relation_changes == receipt.relation_changes && action.relation_contributions == receipt.relation_contributions &&
        action.origin == receipt.origin && phase.rule_source == receipt.rule_source &&
        phase.revision == receipt.revision && phase.time == receipt.time &&
        phase.relation_changes == receipt.relation_changes && phase.relation_contributions == receipt.relation_contributions,
        "完整行动、阶段与回执的来源、发布、关系效果及贡献一致");
    CheckHistoryPrefix(before, after, receipt.action_id);
    std::size_t primary = 0, companion = 0, reactions = 0, created = 0;
    for (const auto& contribution : receipt.relation_contributions) {
        if (contribution.role == RelationEvaluatorRole::PRIMARY) ++primary;
        else if (contribution.role == RelationEvaluatorRole::COMPANION) ++companion;
        else if (contribution.role == RelationEvaluatorRole::REACTION) ++reactions;
        else Require(false, "关系贡献角色闭合");
    }
    Require(primary == 1 && companion == 1 && reactions == (version == 1 ? 2u : 1u),
        "实际关系贡献包含完整主、伴随及逐轮反应");
    for (const auto& [identity, fact] : after.relations.Get()->facts) {
        if (before.relations.Get()->facts.contains(identity)) continue;
        ++created;
        Require(fact.created.action_id == receipt.action_id && fact.created.revision == receipt.revision &&
            fact.spec.type == RelationTypeKey{100, 1} &&
            std::get<i64>(fact.spec.attributes.at(31).StorageValue()) == static_cast<i64>(version) &&
            std::get<std::string>(fact.spec.attributes.at(33).StorageValue()) == std::string(160, version == 1 ? 'a' : 'b'),
            "实际新关系保留确切版本和回调拥有型长文本");
    }
    Require(created == 2 + (version == 1 ? 2u : 1u), "实际新关系数区分两套反应实现");
}
void CheckBehavior(WorldRuntime& runtime, WorldActionDispatchPolicy policy, u64 default_version, bool historical) {
    const auto checkpoint = runtime.ExportCheckpoint();
    Require(fixture::CheckInstalled(runtime, policy, default_version, historical), "行为验证前完整安装视图正确");
    const auto clone = [&] {
        std::unique_ptr<WorldRuntime> result;
        Require(runtime.CloneForCheckpoint(checkpoint, &result) == ErrorCode::SUCCESS && result &&
            result->ExportCheckpoint() == checkpoint && fixture::CheckInstalled(*result, policy, default_version, historical),
            "独立克隆保留完整状态、目录、额度和分派政策");
        return result;
    };
    if (!checkpoint.active_actions.empty()) {
        const auto& active = *checkpoint.active_actions.begin();
        const auto active_version = active.second.rule_source.version;
        const auto original_reservations = active.second.reservations;
        Require(original_reservations.size() == 1 && original_reservations.front().operation == MutationOp::ADD &&
            std::get<i64>(original_reservations.front().value.StorageValue()) == (active_version == 1 ? -3 : -7),
            "旧活动持有原版本的真实预约");
        const auto original_start = std::find_if(checkpoint.receipts.begin(), checkpoint.receipts.end(), [&](const auto& entry) {
            return entry.second.kind == RequestKind::START_LONG_ACTION && entry.second.receipt.action_id == active.first;
        });
        Require(original_start != checkpoint.receipts.end() &&
            SameImmutableRequest(active.second.request, original_start->second.request) &&
            active.second.started_revision == original_start->second.receipt.revision &&
            active.second.started_time == original_start->second.receipt.time &&
            active.second.rule_source == original_start->second.receipt.rule_source &&
            active.second.start_origin == original_start->second.receipt.origin &&
            active.second.start_origin == checkpoint.actions.at(active.first).phases.front().origin,
            "原活动和原启动缓存拥有同一不可变请求内容、启动修订、时刻及发行来源");
        for (const auto state : {ActionState::WAITING, ActionState::COMPLETED, ActionState::CANCELLED}) {
            auto verifier = clone();
            const auto receipt = verifier->AdvanceLongAction(active.first, state, checkpoint.time + 1, 9001);
            const auto after = verifier->ExportCheckpoint();
            CheckEffects(checkpoint, after, receipt, active_version, state,
                state == ActionState::CANCELLED ? (active_version == 1 ? 3 : 7) : 0);
            ActionRequest expected_phase = active.second.request;
            expected_phase.action_id = active.first;
            expected_phase.requested_state = state;
            expected_phase.request_id = 9001;
            expected_phase.at_time = checkpoint.time + 1;
            Require(after.actions.at(active.first).request == expected_phase &&
                SameImmutableRequest(expected_phase, original_start->second.request) &&
                after.receipts.at(original_start->first) == original_start->second,
                "当前行动请求绑定确切阶段、发行身份、新键和时刻，原启动请求与完整回执逐字段保持");
            ActionRequest phase_key;
            phase_key.request_id = 9001;
            phase_key.action_id = active.first;
            phase_key.requested_state = state;
            phase_key.at_time = checkpoint.time + 1;
            Require(after.receipts.at(9001) == CachedRequestReceipt{RequestKind::ADVANCE_LONG_ACTION, phase_key, receipt},
                "新阶段缓存仅保存规范阶段键且携带完整实际回执");
            if (state == ActionState::WAITING) {
                ActiveLongAction expected_active = active.second;
                expected_active.state = state;
                expected_active.request = expected_phase;
                const auto& continued = after.active_actions.at(active.first);
                Require(continued == expected_active && continued.rule_source == original_start->second.receipt.rule_source &&
                    continued.started_revision == original_start->second.receipt.revision &&
                    continued.started_time == original_start->second.receipt.time &&
                    continued.start_origin == original_start->second.receipt.origin &&
                    continued.reservations == original_reservations,
                    "续行采用完整阶段请求并保留开始版本、修订、时刻、来源和原预约且不重新预约");
            } else {
                Require(!after.active_actions.contains(active.first), "完成或取消移除且仅移除原活动");
            }
            const auto settled = after;
            Require(verifier->StartLongAction(original_start->second.request) == original_start->second.receipt &&
                verifier->ExportCheckpoint() == settled, "更新阶段或终止后仍逐字段重放原启动缓存且不重复预约");
            Require(verifier->AdvanceLongAction(active.first, state, checkpoint.time + 1, 9001) == receipt &&
                verifier->ExportCheckpoint() == settled, "原阶段键重放完整回执且不重复效果或释放预约");
        }
    }
    {
        auto verifier = clone();
        const auto request = fixture::Request(*verifier, 9011);
        const auto receipt = verifier->SubmitAction(request);
        CheckEffects(checkpoint, verifier->ExportCheckpoint(), receipt, default_version, ActionState::COMPLETED, 0);
        const auto settled = verifier->ExportCheckpoint();
        Require(verifier->SubmitAction(request) == receipt && verifier->ExportCheckpoint() == settled,
            "新Submit选当前默认且原请求重放完整回执");
    }
    {
        auto verifier = clone();
        const auto request = fixture::Request(*verifier, 9012, ActionState::PREPARED);
        const auto receipt = verifier->StartLongAction(request);
        const auto after = verifier->ExportCheckpoint();
        CheckEffects(checkpoint, after, receipt, default_version, ActionState::PREPARED, default_version == 1 ? -3 : -7);
        ActionRequest expected_start = request;
        expected_start.action_id = receipt.action_id;
        expected_start.requested_state = receipt.state;
        const auto& active = after.active_actions.at(receipt.action_id);
        const std::vector<StateMutation> expected_reservations{{request.actor, 1, MutationOp::ADD,
            PropertyValue(default_version == 1 ? i64{-3} : i64{-7})}};
        Require(active.action_id == receipt.action_id && active.state == ActionState::PREPARED &&
            active.request == expected_start && after.actions.at(receipt.action_id).request == expected_start &&
            SameImmutableRequest(active.request, request) && active.rule_source == fixture::Source(default_version) &&
            active.started_revision == receipt.revision && active.started_time == receipt.time &&
            active.start_origin == receipt.origin && active.reservations == expected_reservations &&
            after.receipts.at(request.request_id) == CachedRequestReceipt{RequestKind::START_LONG_ACTION, request, receipt},
            "新Start当前请求含发行身份与规范阶段，完整原请求缓存、启动边界和确切版本预约一致");
        Require(verifier->StartLongAction(request) == receipt && verifier->ExportCheckpoint() == after,
            "新Start原键重放不重复建立预约");
    }
    Require(runtime.ExportCheckpoint() == checkpoint && fixture::CheckInstalled(runtime, policy, default_version, historical),
        "行为验证只修改独立克隆，原待重试所有者保持");
}
enum class Kind { Exact, Default, MissingActive, MissingCompleted, MissingCompletedCached, DefaultMismatch, InvalidCheckpoint, HostCopy };
struct Case { const char* name; Kind kind; bool diagnostic; };
constexpr std::array cases{
    Case{"exact", Kind::Exact, false}, Case{"exact_diagnostic", Kind::Exact, true},
    Case{"default", Kind::Default, false}, Case{"default_diagnostic", Kind::Default, true},
    Case{"missing_active_history", Kind::MissingActive, true},
    Case{"missing_completed_history", Kind::MissingCompleted, true},
    Case{"missing_completed_cached_history", Kind::MissingCompletedCached, true},
    Case{"default_active_mismatch", Kind::DefaultMismatch, true},
    Case{"late_checkpoint_invalid", Kind::InvalidCheckpoint, true},
    Case{"host_copy_throw", Kind::HostCopy, false}, Case{"host_copy_throw_diagnostic", Kind::HostCopy, true}
};
ErrorCode Expected(const Case& test) {
    switch (test.kind) {
        case Kind::Exact: case Kind::Default: return ErrorCode::SUCCESS;
        case Kind::MissingActive: case Kind::MissingCompleted: case Kind::MissingCompletedCached:
            return ErrorCode::ERR_WORLD_RULE_NOT_FOUND;
        case Kind::DefaultMismatch: return ErrorCode::ERR_WORLD_CHECKPOINT_VERSION;
        case Kind::InvalidCheckpoint: case Kind::HostCopy: return ErrorCode::ERR_WORLD_CHECKPOINT_INVALID;
    }
    std::abort();
}
struct RunResult { std::size_t points; bool fault; bool threw; };
RunResult Run(const Case& test, std::size_t point) {
    auto source_counts = std::make_shared<fixture::EvaluationCounts>();
    auto input = test.kind == Kind::MissingCompleted || test.kind == Kind::MissingCompletedCached ?
        fixture::Completed(test.kind == Kind::MissingCompletedCached, source_counts) : fixture::Active(true, source_counts);
    auto checkpoint = input.owner->ExportCheckpoint();
    const auto default_version = test.kind == Kind::Default ? 1u : 2u;
    const auto policy = test.kind == Kind::Default || test.kind == Kind::DefaultMismatch ?
        WorldActionDispatchPolicy::DEFAULT_MATCH : WorldActionDispatchPolicy::EXACT_ACTION;
    const bool history = test.kind != Kind::Default && test.kind != Kind::MissingActive &&
        test.kind != Kind::MissingCompleted && test.kind != Kind::MissingCompletedCached;
    if (test.kind == Kind::InvalidCheckpoint) {
        Require(checkpoint.receipts.size() >= 2, "晚期错误来源已有两个真实阶段缓存");
        checkpoint.receipts.rbegin()->second.receipt.reason = std::string(180, 'x');
        Require(WorldRuntime::CheckCheckpoint(checkpoint) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID,
            "只改晚期缓存关联得到确定检查点错误");
    }
    if (test.kind == Kind::MissingCompleted || test.kind == Kind::MissingCompletedCached)
        Require(checkpoint.active_actions.empty() && !checkpoint.actions.empty() &&
            checkpoint.receipts.empty() == (test.kind == Kind::MissingCompleted), "历史拒绝来自真实已完成且有或无缓存场景");
    auto installed_counts = std::make_shared<fixture::EvaluationCounts>();
    auto installation = fixture::Installation(checkpoint, default_version, history, policy, installed_counts);
    auto copy_failure = std::make_shared<CopyFailure>();
    if (test.kind == Kind::HostCopy)
        installation.installation.rules.at(fixture::kRule).evaluator =
            ThrowingCopy(installation.installation.rules.at(fixture::kRule).evaluator, copy_failure);
    const auto saved_installation = installation;
    const auto saved_checkpoint = checkpoint;
    const SavedRuntime source_before(*input.owner);
    auto output = fixture::NonemptyOutput();
    Require(output && fixture::CheckInstalled(*output, WorldActionDispatchPolicy::DEFAULT_MATCH, 2, false),
        "非空旧输出拥有不同v2实际活动、DEFAULT政策和启用目录");
    const SavedRuntime old_output(*output);
    const auto source_evaluations = source_counts->Total(), installed_evaluations = installed_counts->Total();
    std::string diagnostic;
    if (test.kind == Kind::HostCopy) copy_failure->reject = true;
    auto code = ErrorCode::ERR_WORLD_ACTION_INVALID;
    bool threw = false;
    Arm(point);
    try { code = WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &output,
        test.diagnostic ? &diagnostic : nullptr); }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { armed = false; Require(false, "工厂只允许独立诊断bad_alloc传播"); }
    armed = false;
    const auto measured = calls;
    const bool fault = injected;
    const auto check_inputs = [&] {
        Require(checkpoint == saved_checkpoint && InstallationEqual(installation, saved_installation),
            "借用检查点、全部安装声明、默认、历史、额度和政策保持");
        source_before.Check(*input.owner);
        if (test.kind == Kind::HostCopy) {
            const auto* actual = installation.installation.rules.at(fixture::kRule).evaluator.target<ThrowingCopy>();
            const auto* expected = saved_installation.installation.rules.at(fixture::kRule).evaluator.target<ThrowingCopy>();
            Require(actual && expected && actual->owned == expected->owned && actual->failure == expected->failure &&
                actual->forward.target_type() == expected->forward.target_type(), "宿主复制拒绝仍保护借用回调拥有型捕获");
        }
    };
    check_inputs();
    Require(source_counts->Total() == source_evaluations && installed_counts->Total() == installed_evaluations,
        "安装和拒绝只复制定义，不提前执行主、伴随或反应");
    const auto check_success = [&] {
        Require(output && output.get() != old_output.pointer && output->ExportCheckpoint() == saved_checkpoint &&
            output->GetDispatchPolicy() == WorldRuntimeDispatchPolicy{1, policy} &&
            output->GetCatalogLimits() == saved_installation.limits &&
            fixture::CheckInstalled(*output, policy, default_version, history) &&
            !output->MatchesMigrationBoundary(source_before.capture), "成功交付完整安装与状态且生成独立authority");
        // 清除公开安装的全部拥有内容后再实际执行，检查候选持有独立定义。
        installation = WorldRuntimeCatalogInstallation{};
        CheckBehavior(*output, policy, default_version, history);
    };
    if (fault) {
        Require(test.diagnostic ? (threw || code == ErrorCode::ERR_WORLD_ALLOCATION_FAILED) :
            (!threw && code == ErrorCode::ERR_WORLD_ALLOCATION_FAILED),
            "核心分配失败精确分类；仅独立诊断允许bad_alloc传播");
        Require(output.get() == old_output.pointer, "任意故障保持非空旧unique_ptr身份");
        old_output.Check(*output);
        CheckBehavior(*output, WorldActionDispatchPolicy::DEFAULT_MATCH, 2, false);
        old_output.Check(*output);
    } else {
        Require(!threw && code == Expected(test), "两控制和末尾哨兵返回真实成功或指定拒绝");
        if (code == ErrorCode::SUCCESS) check_success();
        else {
            Require(output.get() == old_output.pointer, "真实拒绝保持非空旧unique_ptr身份");
            old_output.Check(*output);
            CheckBehavior(*output, WorldActionDispatchPolicy::DEFAULT_MATCH, 2, false);
            old_output.Check(*output);
            if (test.diagnostic) Require(!diagnostic.empty(), "真实拒绝提供独立具体诊断");
            if (test.kind == Kind::HostCopy) Require(copy_failure->observed, "实际宿主复制异常触发工厂准备拒绝");
        }
    }
    if (fault || test.kind == Kind::HostCopy) {
        if (test.kind == Kind::HostCopy) copy_failure->reject = false;
        const auto retried = WorldRuntime::CreateFromCheckpointWithCatalog(checkpoint, installation, &output,
            test.diagnostic ? &diagnostic : nullptr);
        const auto expected_retry = test.kind == Kind::HostCopy ? ErrorCode::SUCCESS : Expected(test);
        Require(retried == expected_retry, "关闭分配故障和宿主复制拒绝后同对象同输入立即重试");
        check_inputs();
        if (retried == ErrorCode::SUCCESS) check_success();
        else {
            Require(output.get() == old_output.pointer, "重试真实拒绝仍保持旧所有者");
            old_output.Check(*output);
        }
    }
    return {measured, fault, threw};
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d calls=%zu\n",
            stage, mode, offset, injected, calls);
        std::_Exit(86);
    });
    bool measure_only = false;
    std::string_view filter, selected_mode;
    std::optional<std::size_t> selected_point;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        if (argument == "--measure") measure_only = true;
        else if (argument.starts_with("--filter=")) filter = argument.substr(9);
        else if (argument.starts_with("--mode=")) selected_mode = argument.substr(7);
        else if (argument.starts_with("--point=")) {
            std::size_t value;
            const auto text = argument.substr(8);
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return 2;
            selected_point = value;
        } else return 2;
    }
    if ((!selected_mode.empty() && selected_mode != "single" && selected_mode != "persistent") ||
        (measure_only && selected_point)) return 2;
    std::size_t groups = 0, measured_points = 0, fault_points = 0, propagated = 0;
    for (const auto& test : cases) {
        if (!filter.empty() && std::string_view(test.name).find(filter) == std::string_view::npos) continue;
        stage = test.name;
        for (const char* chosen : {"single", "persistent"}) {
            if (!selected_mode.empty() && selected_mode != chosen) continue;
            mode = chosen;
            persistent = mode[0] == 'p';
            const auto first = Run(test, kMeasure), second = Run(test, kMeasure);
            Require(first.points == second.points && !first.fault && !second.fault && !first.threw && !second.threw,
                "两次独立真实控制的分配数与结果相同");
            if (Expected(test) == ErrorCode::SUCCESS || test.kind == Kind::HostCopy)
                Require(first.points != 0, "实际拥有型候选与回调复制具有非零分配点");
            measured_points += first.points;
            std::size_t group_faults = 0, group_thrown = 0;
            if (!measure_only) {
                if (selected_point && *selected_point > first.points) return 2;
                const auto begin = selected_point.value_or(0), end = selected_point.value_or(first.points);
                for (offset = begin; offset <= end; ++offset) {
                    const auto result = Run(test, offset);
                    Require(result.fault == (offset < first.points), "每个实测偏移真实注入且末尾哨兵无故障");
                    group_faults += result.fault;
                    group_thrown += result.threw;
                }
                if (!selected_point && persistent && test.diagnostic && first.points != 0)
                    Require(group_thrown != 0, "持续故障实际覆盖独立诊断分配传播");
            }
            fault_points += group_faults;
            propagated += group_thrown;
            ++groups;
            std::printf("allocation_group=%s mode=%s points=%zu fault_points=%zu propagated=%zu status=%s\n",
                stage, mode, first.points, group_faults, group_thrown, measure_only ? "measured" : "passed");
        }
    }
    if (groups == 0) return 2;
    std::printf("runtime_catalog_allocation groups=%zu measured_points=%zu fault_points=%zu propagated=%zu checks=%zu status=%s\n",
        groups, measured_points, fault_points, propagated, checks, measure_only ? "measured" : "passed");
    return 0;
}
