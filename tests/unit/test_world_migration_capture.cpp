#include <worldloom/kernel/world_runtime.hpp>
#include "../support/world_migration_fixtures.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
constexpr RuleId kCompositeRule = 14;
unsigned checks = 0;
const char* stage = "initial";

static_assert(!std::is_copy_constructible_v<WorldMigrationCapture>);
static_assert(!std::is_copy_assignable_v<WorldMigrationCapture>);
static_assert(!std::is_constructible_v<WorldMigrationCapture, const WorldCheckpoint&>);
static_assert(!std::is_constructible_v<WorldMigrationCapture, const WorldAdoptionBoundary&>);
static_assert(!std::is_constructible_v<WorldMigrationCapture, const WorldMigrationSource&>);
static_assert(std::is_same_v<decltype(std::declval<WorldMigrationCapture&>().Checkpoint()), const WorldCheckpoint*>);
static_assert(std::is_same_v<decltype(std::declval<WorldMigrationCapture&>().DefaultRule(1)),
    std::optional<WorldRuleDefinitionView>>);
static_assert(std::is_same_v<decltype(std::declval<WorldMigrationCapture&>().FindRule(1,
    std::declval<const RuleImplementationSource&>())), std::optional<WorldRuleDefinitionView>>);
static_assert(std::is_same_v<decltype(std::declval<WorldRuleDefinitionView>().source), const RuleImplementationSource*>);
static_assert(std::is_trivially_copyable_v<WorldRuleDefinitionView>);
template<class T> concept ExposesEvaluator = requires(T view) { view.evaluator; };
template<class T> concept ExposesCompanions = requires(T view) { view.companions; };
template<class T> concept ExposesReactions = requires(T view) { view.reactions; };
static_assert(!ExposesEvaluator<WorldRuleDefinitionView> && !ExposesCompanions<WorldRuleDefinitionView> &&
    !ExposesReactions<WorldRuleDefinitionView>);
static_assert(noexcept(std::declval<WorldMigrationCapture&>().Swap(std::declval<WorldMigrationCapture&>())));

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL stage=%s check=%u reason=%s\n", stage, checks, reason);
        std::exit(2);
    }
}

ActionEvaluation Add(const ActionSnapshot& view, PersistentIdentity entity, u32 field, const PropertyValue& delta) {
    ActionEvaluation result;
    const auto current = view.ReadField(entity, field);
    if (!current || current->Kind() != delta.Kind()) return result;
    result.state = ActionState::COMPLETED;
    result.mutations = {{entity, field, MutationOp::ADD, delta}};
    return result;
}

RuleDefinition Composite() {
    RuleDefinition rule;
    rule.source = {"capture-composite", 3, 8410};
    rule.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    rule.budget = {5, 13};
    rule.evaluator = [](const ActionSnapshot& view) {
        return Add(view, view.request.target, 1, PropertyValue(i64{4}));
    };
    rule.companions.push_back([](const ActionSnapshot& view) {
        return Add(view, view.request.actor, 1, PropertyValue(i64{2}));
    });
    rule.reactions.push_back([](const ActionSnapshot& view) {
        ActionEvaluation result;
        const auto flag = view.ReadField(view.request.target, 0);
        if (!flag || flag->Kind() != PropertyValueKind::BOOLEAN) return result;
        result.state = ActionState::COMPLETED;
        // 布尔标记只翻转一次，真实反应在下一轮稳定。
        if (std::get<bool>(flag->StorageValue()))
            result.mutations = {{view.request.target, 0, MutationOp::SET, PropertyValue(false)}};
        return result;
    });
    return rule;
}

void Capture(const WorldRuntime& runtime, WorldMigrationCapture& output) {
    Require(runtime.CaptureMigrationBoundary(&output) == ErrorCode::SUCCESS, "真实关系边界捕获成功");
    Require(output.HasValue() && output.Checkpoint() != nullptr, "捕获交付完整非空payload");
}

bool SameView(const std::optional<WorldRuleDefinitionView>& left,
    const std::optional<WorldRuleDefinitionView>& right) {
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    return left->source == right->source && left->composition == right->composition &&
        left->budget.max_reaction_rounds == right->budget.max_reaction_rounds &&
        left->budget.max_derived_events == right->budget.max_derived_events &&
        left->companion_count == right->companion_count && left->reaction_count == right->reaction_count;
}

void EmptyAndSwap() {
    stage = "empty-swap";
    WorldMigrationCapture empty;
    Require(!empty.HasValue() && empty.Checkpoint() == nullptr && empty.DefaultRuleCount() == 0 &&
        empty.RuleEntryCount() == 0 && !empty.DefaultRule(11) &&
        !empty.FindRule(11, fixture::RuleSource(2)), "默认构造全部只读视图为空");
    auto runtime = fixture::Source();
    const auto before = runtime->ExportCheckpoint();
    Require(!runtime->MatchesMigrationBoundary(empty), "空捕获不能匹配实际owner");
    WorldMigrationCapture captured;
    Capture(*runtime, captured);
    const auto* point = captured.Checkpoint();
    const auto rule = captured.DefaultRule(11);
    captured.Swap(empty);
    Require(!captured.HasValue() && captured.Checkpoint() == nullptr && captured.DefaultRuleCount() == 0,
        "交换后原捕获成为空对象");
    Require(empty.Checkpoint() == point && SameView(empty.DefaultRule(11), rule) &&
        *empty.Checkpoint() == before && runtime->MatchesMigrationBoundary(empty),
        "无分配交换交付原payload和完整来源边界");
    empty.Swap(empty);
    Require(empty.Checkpoint() == point && SameView(empty.DefaultRule(11), rule) &&
        runtime->MatchesMigrationBoundary(empty), "自交换保持封闭payload");
    captured.Swap(empty);
    Require(captured.Checkpoint() == point && !empty.HasValue() && runtime->ExportCheckpoint() == before,
        "重复交换不改变正式世界");
}

void CompleteStateAndDefaults() {
    stage = "state-defaults";
    auto runtime = fixture::Source(true, true);
    const auto composite = Composite();
    Require(runtime->RegisterRuleSet(kCompositeRule, composite) == ErrorCode::SUCCESS,
        "安装未入历史的真实组合默认规则");
    const auto before = runtime->ExportCheckpoint();
    Require(!before.entities.empty() && !before.actions.empty() && !before.receipts.empty() &&
        !before.events.empty() && !before.active_actions.empty() && before.relations.IsPresent() &&
        !before.relations.Get()->facts.empty() && before.branch.IsPresent() && !before.branch.Get()->forks.empty(),
        "夹具包含实体关系活动阶段缓存和分支出生");
    Require(std::any_of(before.actions.begin(), before.actions.end(), [](const auto& item) {
        return item.second.request.rule_id == 11 && item.second.rule_source == fixture::RuleSource(1);
    }), "真实历史保留已被默认v2替代的v1规则来源");
    Require(std::none_of(before.actions.begin(), before.actions.end(), [](const auto& item) {
        return item.second.request.rule_id == kCompositeRule;
    }), "新增默认未被历史引用");
    const auto adoption = runtime->CaptureAdoptionBoundary();
    WorldMigrationCapture captured;
    Capture(*runtime, captured);
    Require(*captured.Checkpoint() == before && runtime->ExportCheckpoint() == before &&
        runtime->MatchesAdoptionBoundary(adoption) && runtime->MatchesMigrationBoundary(captured),
        "捕获完整状态且不改变权威状态或绑定代数");
    Require(captured.DefaultRuleCount() == 4 && captured.RuleEntryCount() == 4,
        "捕获所有默认而非仅历史引用规则");
    for (const RuleId id : {RuleId{10}, RuleId{11}, RuleId{12}, kCompositeRule}) {
        const auto rule = captured.DefaultRule(id);
        Require(rule && rule->source != nullptr && rule->source->IsValid(), "每项实际默认定义视图存在");
        Require(SameView(captured.FindRule(id, *rule->source), rule), "默认与查找目录复用确切实际定义来源");
        Require(!runtime->ResolveHistoricalRule(id, *rule->source), "捕获不启用正式历史目录");
    }
    Require(!captured.DefaultRule(999) && !captured.FindRule(999, fixture::RuleSource(2)),
        "未安装默认和不存在规则查找为空");
    Require(!captured.FindRule(11, fixture::RuleSource(1)),
        "缺失历史v1实现不从来源字符串伪造");
    auto wrong = fixture::RuleSource(2);
    wrong.id += "other";
    Require(!captured.FindRule(11, wrong), "查找精确区分实现id");
    wrong = fixture::RuleSource(2);
    ++wrong.version;
    Require(!captured.FindRule(11, wrong), "查找精确区分实现版本");
    wrong = fixture::RuleSource(2);
    ++wrong.content_fingerprint;
    Require(!captured.FindRule(11, wrong), "查找精确区分完整指纹");
    Require(!captured.FindRule(kCompositeRule, fixture::RuleSource(2)), "查找同时核规则身份");
    const auto rule = captured.DefaultRule(kCompositeRule);
    Require(rule && rule->source != nullptr && *rule->source == composite.source && rule->composition == composite.composition &&
        rule->budget.max_reaction_rounds == 5 && rule->budget.max_derived_events == 13 &&
        rule->companion_count == 1 && rule->reaction_count == 1, "只读视图完整保留来源组合预算和回调数量");
    auto local = *rule;
    local.budget.max_reaction_rounds = 99;
    local.composition = RuleCompositionPolicy::STRICT;
    local.companion_count = 0;
    local.reaction_count = 0;
    Require(local.budget.max_reaction_rounds == 99 && local.composition == RuleCompositionPolicy::STRICT &&
        local.companion_count == 0 && local.reaction_count == 0 &&
        SameView(captured.DefaultRule(kCompositeRule), rule) && runtime->ExportCheckpoint() == before,
        "修改本地元数据副本不改变捕获定义和正式世界");
    std::unique_ptr<WorldRuntime> clone;
    Require(runtime->CloneForCheckpoint(*captured.Checkpoint(), &clone) == ErrorCode::SUCCESS,
        "独立运行时装配完整非空捕获状态");
    const auto receipt = clone->SubmitAction(fixture::Request(*clone, kCompositeRule, 401));
    Require(receipt.Succeeded() && receipt.effects_applied && receipt.reaction_rounds == 1,
        "组合和反应实际运行并达到稳定边界");
    Require(clone->ReadField({1}, 1) == PropertyValue(i64{1004}) &&
        clone->ReadField({2}, 1) == PropertyValue(i64{39}) && clone->ReadField({1}, 0) == PropertyValue(false),
        "主规则伴随和反应的三个实际效果共同采用");
    Require(runtime->ExportCheckpoint() == before && *captured.Checkpoint() == before &&
        runtime->MatchesMigrationBoundary(captured), "独立演练不改来源捕获或正式世界");
}

void SameCheckpointDifferentOwner() {
    stage = "different-owner";
    auto runtime = fixture::Source();
    WorldMigrationCapture captured;
    Capture(*runtime, captured);
    std::unique_ptr<WorldRuntime> clone;
    Require(runtime->CloneForCheckpoint(*captured.Checkpoint(), &clone) == ErrorCode::SUCCESS,
        "同CP异owner由正式clone产生");
    Require(clone->ExportCheckpoint() == *captured.Checkpoint() && runtime->MatchesMigrationBoundary(captured) &&
        !clone->MatchesMigrationBoundary(captured), "完整CP相同仍精确拒绝其他authority");
    WorldMigrationCapture other;
    Capture(*clone, other);
    Require(clone->MatchesMigrationBoundary(other) && !runtime->MatchesMigrationBoundary(other),
        "独立owner的新捕获只匹配自身");
    captured.Swap(other);
    Require(clone->MatchesMigrationBoundary(captured) && runtime->MatchesMigrationBoundary(other),
        "两个非空捕获交换后保持各自来源身份");
}

void SameAddressNewOwner() {
    stage = "rebuilt-owner";
    auto source = fixture::Source(false);
    const auto point = source->ExportCheckpoint();
    alignas(WorldRuntime) std::byte storage[sizeof(WorldRuntime)];
    auto install = [&]() {
        auto* runtime = std::construct_at(reinterpret_cast<WorldRuntime*>(storage), point.address, point.time_domain,
            point.time, point.definition_version, point.time_domain_version, point.relations.Get()->options);
        fixture::BindCounter(*runtime, 2);
        Require(runtime->RestoreCheckpoint(point) == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == point,
            "同址实例实际恢复非空完整历史");
        return runtime;
    };
    auto* first = install();
    const auto generation = first->CaptureAdoptionBoundary().binding_generation;
    WorldMigrationCapture captured;
    Capture(*first, captured);
    Require(first->MatchesMigrationBoundary(captured), "同址旧owner原捕获可用");
    std::destroy_at(first);
    Require(*captured.Checkpoint() == point, "owner销毁后拥有型捕获保留独立完整状态");
    auto* second = install();
    Require(second == first && second->CaptureAdoptionBoundary().binding_generation == generation &&
        second->ExportCheckpoint() == point, "新owner与旧owner地址代数和完整CP均相同");
    Require(!second->MatchesMigrationBoundary(captured), "同内存重建的新authority拒绝旧捕获");
    WorldMigrationCapture fresh;
    Capture(*second, fresh);
    Require(second->MatchesMigrationBoundary(fresh) && !second->MatchesMigrationBoundary(captured),
        "重建实例仅接受自己的新捕获");
    std::destroy_at(second);
    Require(*fresh.Checkpoint() == point && *captured.Checkpoint() == point,
        "两个owner已销毁而两个捕获独立保持完整数据");
}

void BindingChanges() {
    stage = "binding-generation";
    auto runtime = fixture::Source();
    WorldMigrationCapture captured;
    Capture(*runtime, captured);
    const auto before = runtime->ExportCheckpoint();
    const auto old_rule = captured.DefaultRule(11);
    Require(old_rule && old_rule->source != nullptr && *old_rule->source == fixture::RuleSource(2),
        "原捕获保存真实默认v2来源视图");
    const auto replaced = runtime->RegisterRule(11, [](const ActionSnapshot& state) {
        return Add(state, state.request.target, 2, PropertyValue(u64{5}));
    }, fixture::RuleSource(2));
    Require(replaced == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == before,
        "捕获不启用目录且同selector合法重绑不改CP");
    Require(!runtime->MatchesMigrationBoundary(captured) && SameView(captured.DefaultRule(11), old_rule) &&
        *captured.Checkpoint() == before, "绑定变化使旧边界陈旧而旧捕获定义完整保留");
    WorldMigrationCapture rebound;
    Capture(*runtime, rebound);
    Require(rebound.DefaultRule(11)->source != old_rule->source &&
        *rebound.DefaultRule(11)->source == *old_rule->source,
        "同selector重绑产生独立不可变条目而旧来源视图仍有效");
    Require(runtime->MatchesMigrationBoundary(rebound), "重新捕获识别实际新绑定");
    Require(runtime->AddRuleCompanion(11, [](const ActionSnapshot& state) {
        return Add(state, state.request.actor, 1, PropertyValue(i64{1}));
    }) == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == before &&
        !runtime->MatchesMigrationBoundary(rebound), "伴随绑定变化也使相同CP捕获陈旧");
    WorldMigrationCapture companion;
    Capture(*runtime, companion);
    Require(companion.DefaultRule(11)->companion_count == 1 && rebound.DefaultRule(11)->companion_count == 0,
        "新伴随定义不改写旧捕获的不可变条目");
    Require(runtime->AddRuleReaction(11, Composite().reactions.front()) == ErrorCode::SUCCESS &&
        runtime->ExportCheckpoint() == before && !runtime->MatchesMigrationBoundary(companion),
        "反应绑定变化同样使捕获陈旧");
    WorldMigrationCapture reaction;
    Capture(*runtime, reaction);
    Require(reaction.DefaultRule(11)->reaction_count == 1 && companion.DefaultRule(11)->reaction_count == 0,
        "新反应定义与此前捕获相互独立");
    const auto invalid = runtime->RegisterRule(11, RuleEvaluator{}, fixture::RuleSource(2));
    Require(invalid == ErrorCode::ERR_WORLD_ACTION_INVALID && runtime->ExportCheckpoint() == before &&
        runtime->MatchesMigrationBoundary(reaction), "拒绝非法绑定不增加代数或破坏现有捕获");
    const auto receipt = runtime->SubmitAction(fixture::Request(*runtime, 11, 405));
    Require(receipt.Succeeded() && runtime->ReadField({1}, 2) == PropertyValue(u64{14}) &&
        runtime->ReadField({2}, 1) == PropertyValue(i64{38}) && runtime->ReadField({1}, 0) == PropertyValue(false),
        "实际新计数器伴随和反应仍经正式行动共同采用");
    Require(*captured.Checkpoint() == before && SameView(captured.DefaultRule(11), old_rule),
        "实际新规则运行不改写旧捕获完整状态和来源视图");
}

void SameCheckpointRestore() {
    stage = "restore-generation";
    auto runtime = fixture::Source();
    WorldMigrationCapture captured;
    Capture(*runtime, captured);
    const auto before = runtime->ExportCheckpoint();
    Require(runtime->RestoreCheckpoint(before) == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == before,
        "普通恢复成功保持完整相同CP");
    Require(!runtime->MatchesMigrationBoundary(captured) && *captured.Checkpoint() == before,
        "普通恢复增加代数使完整CP相同的旧捕获陈旧");
    WorldMigrationCapture fresh;
    Capture(*runtime, fresh);
    Require(runtime->MatchesMigrationBoundary(fresh), "相同CP恢复后新捕获有效");
    auto invalid = before;
    ++invalid.schema_version;
    Require(runtime->RestoreCheckpoint(invalid) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        runtime->ExportCheckpoint() == before && runtime->MatchesMigrationBoundary(fresh),
        "失败恢复保护完整正式状态与有效代数");
}

void LegalStateEvolution() {
    stage = "legal-evolution";
    auto runtime = fixture::Source();
    WorldMigrationCapture captured;
    Capture(*runtime, captured);
    const auto before = runtime->ExportCheckpoint();
    const auto receipt = runtime->SubmitAction(fixture::Request(*runtime, 11, 402));
    const auto after = runtime->ExportCheckpoint();
    Require(receipt.Succeeded() && receipt.effects_applied && runtime->ReadField({1}, 2) == PropertyValue(u64{10}) &&
        after.revision == before.revision + 1 && after.events.size() == before.events.size() + 1 &&
        after.receipts.size() == before.receipts.size() + 1, "正式新行动合法改变字段发布历史与请求缓存");
    Require(after.relations == before.relations && after.branch == before.branch &&
        after.active_actions == before.active_actions && after.time == before.time &&
        WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS, "合法演化保持关系分支活动与完整有效性");
    Require(!runtime->MatchesMigrationBoundary(captured) && *captured.Checkpoint() == before,
        "状态演化使旧边界陈旧且原完整捕获不被改写");
    Capture(*runtime, captured);
    Require(*captured.Checkpoint() == after && runtime->MatchesMigrationBoundary(captured),
        "成功重新捕获替换旧非空输出并保留正式新状态");
    const auto repeat = runtime->SubmitAction(fixture::Request(*runtime, 11, 402));
    Require(repeat == receipt && runtime->ExportCheckpoint() == after && runtime->MatchesMigrationBoundary(captured),
        "幂等重复行动不改状态或使新捕获陈旧");
}

void RejectionPreservesOldOutput() {
    stage = "capture-rejection";
    auto runtime = fixture::Source();
    WorldMigrationCapture output;
    Capture(*runtime, output);
    const auto before = runtime->ExportCheckpoint();
    const auto* old_point = output.Checkpoint();
    const auto old_rule = output.DefaultRule(11);
    Require(runtime->CaptureMigrationBoundary(nullptr) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        runtime->ExportCheckpoint() == before && runtime->MatchesMigrationBoundary(output),
        "空输出参数明确拒绝且正式非空边界不变");
    WorldRuntime scalar({998, 1}, 7, -17, 2, 3);
    Require(scalar.CreateEntity({1}, {{1, PropertyValue(i64{9})}}).Succeeded(), "标量拒绝夹具有真实非空实体");
    const auto scalar_before = scalar.ExportCheckpoint();
    std::string error;
    Require(scalar.CaptureMigrationBoundary(&output, &error) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
        "SCALAR不生成关系迁移捕获");
    Require(output.Checkpoint() == old_point && SameView(output.DefaultRule(11), old_rule) &&
        *output.Checkpoint() == before && output.DefaultRuleCount() == 3 && output.RuleEntryCount() == 3 &&
        runtime->ExportCheckpoint() == before && scalar.ExportCheckpoint() == scalar_before &&
        runtime->MatchesMigrationBoundary(output), "失败完整保护非空旧输出两端状态与原捕获身份");
    Require(!scalar.MatchesMigrationBoundary(output), "标量owner不能匹配关系捕获");
    WorldMigrationCapture empty;
    Require(scalar.CaptureMigrationBoundary(&empty) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
        !empty.HasValue() && empty.Checkpoint() == nullptr && scalar.ExportCheckpoint() == scalar_before,
        "标量拒绝保持空输出与完整标量状态");
}
}

int main() {
    EmptyAndSwap();
    CompleteStateAndDefaults();
    SameCheckpointDifferentOwner();
    SameAddressNewOwner();
    BindingChanges();
    SameCheckpointRestore();
    LegalStateEvolution();
    RejectionPreservesOldOutput();
    std::printf("SUCCESS migration_capture checks=%u stages=8\n", checks);
    return 0;
}
