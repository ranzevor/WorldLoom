// 子分支通过正式时间采用关闭祖先关系和预约；失败不发布区间前缀。
#include <worldloom/kernel/world_temporal_evolution.hpp>

#include <cstdio>
#include <cstdlib>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kParent{763, 1}, kChild{763, 2};
std::size_t checks = 0;
void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) { std::fprintf(stderr, "FAIL check=%zu reason=%s\n", checks, reason); std::exit(1); }
}
RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {"branch-temporal-capacity", 1, 7631};
    RelationTypeDefinition type;
    type.key = {1, 1}; type.meaning = "持有关系"; type.source = {"branch-temporal-relation", 1, 7632};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    options.types.emplace(type.key, type);
    return options;
}
ActionRequest Request(const WorldRuntime& world, RuleId rule, u64 key) {
    ActionRequest request;
    request.address = world.GetAddress(); request.actor = {2}; request.target = {1}; request.rule_id = rule; request.request_id = key;
    return request;
}
std::unique_ptr<WorldRuntime> Parent() {
    auto world = std::make_unique<WorldRuntime>(kParent, 4, 0, 1, 1, Options());
    Require(world->CreateEntity({1}).Succeeded() && world->CreateEntity({2}, {{1, PropertyValue(i64{10})}}).Succeeded(),
        "父实体真实发布");
    Require(world->RegisterRule(1, [](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = ActionState::COMPLETED;
        RelationFactSpec spec; spec.type = {1, 1}; spec.begin = view.time; spec.endpoints = {{1, {1}}, {2, {2}}};
        value.relation_effects = {{RelationEffectKind::CREATE, {}, spec}}; return value;
    }, {"temporal-create", 1, 7633}) == ErrorCode::SUCCESS, "实际创建规则绑定");
    Require(world->RegisterRule(2, [](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = view.request.requested_state;
        if (value.state == ActionState::PREPARED) value.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        return value;
    }, {"temporal-reserve", 1, 7634}) == ErrorCode::SUCCESS, "实际预约规则绑定");
    Require(world->RegisterRule(3, [](const ActionSnapshot&) {
        ActionEvaluation value; value.state = ActionState::COMPLETED;
        value.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}}}; return value;
    }, {"temporal-close", 1, 7635}) == ErrorCode::SUCCESS, "实际关闭规则绑定");
    Require(world->SubmitAction(Request(*world, 1, 11)).Succeeded(), "父关系创建");
    Require(world->StartLongAction(Request(*world, 2, 12)).Succeeded(), "父预约实际扣除");
    return world;
}
WorldTemporalEvolutionModel Model(bool fail_second = false) {
    WorldTemporalEvolutionModel model;
    model.next_boundary = [](const WorldRuntime& world, WorldTime target, std::optional<WorldTime>* next, std::string*) {
        next->reset();
        for (WorldTime boundary : {5, 8}) if (world.GetWorldTime() < boundary && boundary <= target) { *next = boundary; break; }
        return ErrorCode::SUCCESS;
    };
    model.process_due = [fail_second](WorldRuntime& world, WorldTime time, std::string*) {
        if (time == 8 && fail_second) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        return time == 5 ? world.SubmitAction(Request(world, 3, 13)).error_code : ErrorCode::SUCCESS;
    };
    model.complete_actions = [](WorldRuntime& world, WorldTime time, std::string*) {
        if (time != 5) return ErrorCode::SUCCESS;
        return world.AdvanceLongAction(2, ActionState::CANCELLED, time, 14).error_code;
    };
    return model;
}
i64 Resource(const WorldRuntime& world) { return std::get<i64>(world.ReadField({2}, 1)->StorageValue()); }
void Verify(const WorldRuntime& world, const WorldCheckpoint& before) {
    const auto after = world.ExportCheckpoint();
    Require(WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS && after.time == 10, "子分支完整时间边界有效");
    Require(after.branch == before.branch && after.entities.at({2}).born == before.entities.at({2}).born,
        "区间采用保持出生链和祖先实体来源");
    Require(after.relations.Get()->facts.at({1}).created == before.relations.Get()->facts.at({1}).created &&
        after.relations.Get()->facts.at({1}).closed->address == kChild && after.relations.Get()->facts.at({1}).closed->time == 5,
        "实际关闭保留祖先创建并记录子分支来源");
    Require(after.active_actions.empty() && Resource(world) == 10, "取消祖先行动恰好释放已扣三份预约");
    const auto action = world.GetAction(IssuedActionIdentity{kParent, 2});
    Require(action && action->state == ActionState::CANCELLED && action->phases.front().origin.address == kParent &&
        action->phases.back().origin.address == kChild, "稳定祖先行动键跨子阶段查询");
    Require(world.GetRelation(IssuedRelationIdentity{kParent, 1}, 4).status == RelationQueryStatus::ACTIVE &&
        world.GetRelation(IssuedRelationIdentity{kParent, 1}, 5).status == RelationQueryStatus::INACTIVE,
        "有效区间按真实关闭边界查询");
    for (std::size_t i = before.events.size(); i < after.events.size(); ++i)
        Require(after.events[i].origin.address == kChild, "新时间和行动发行属于子分支");
}
}

int main() {
    auto parent = Parent(); const auto parent_before = parent->ExportCheckpoint();
    std::unique_ptr<WorldRuntime> child;
    Require(parent->CloneForBranch(kChild, &child) == ErrorCode::SUCCESS, "真实非空分叉");
    const auto before = child->ExportCheckpoint();
    Require(Resource(*child) == 7, "子分支继承已经扣除的祖先预约");
    WorldTemporalEvolutionCandidate candidate;
    Require(WorldTemporalEvolution::Prepare(*child, 10, 2, Model(), &candidate) == ErrorCode::SUCCESS &&
        candidate.BoundaryCount() == 2 && child->ExportCheckpoint() == before, "完整准备独立候选");
    const auto* held = candidate.Runtime(); const auto prepared = held->ExportCheckpoint();
    Require(WorldTemporalEvolution::Prepare(*child, 10, 1, Model(), &candidate) == ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED &&
        candidate.Runtime() == held && candidate.Runtime()->ExportCheckpoint() == prepared && child->ExportCheckpoint() == before,
        "预算拒绝保护旧候选和正式世界，不发布关闭前缀");
    Require(WorldTemporalEvolution::Prepare(*child, 10, 2, Model(true), &candidate) == ErrorCode::ERR_WORLD_ACTION_INVALID &&
        candidate.Runtime() == held && candidate.Runtime()->ExportCheckpoint() == prepared && child->ExportCheckpoint() == before,
        "后续到期失败保护已有关闭前缀及旧输出");
    Require(child->RegisterRule(4, [](const ActionSnapshot&) {
        ActionEvaluation value; value.state = ActionState::COMPLETED; value.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return value;
    }, {"temporal-extra", 1, 7636}) == ErrorCode::SUCCESS, "真实新规则绑定");
    Require(WorldTemporalEvolution::Commit(*child, candidate) == ErrorCode::ERR_WORLD_STALE_REVISION &&
        child->ExportCheckpoint() == before && candidate.Runtime()->ExportCheckpoint() == prepared, "陈旧绑定拒绝完整区间采用");
    Require(WorldTemporalEvolution::Prepare(*child, 10, 2, Model(), &candidate) == ErrorCode::SUCCESS &&
        WorldTemporalEvolution::Commit(*child, candidate) == ErrorCode::SUCCESS, "最新边界重试正式共同采用");
    Verify(*child, before);
    Require(parent->ExportCheckpoint() == parent_before && Resource(*parent) == 7 &&
        !parent->ExportCheckpoint().relations.Get()->facts.at({1}).closed, "子未来不改变父事实和资源");
    std::unique_ptr<WorldRuntime> split;
    Require(parent->CloneForBranch(kChild, &split) == ErrorCode::SUCCESS &&
        WorldTemporalEvolution::Advance(*split, 5, 1, Model()) == ErrorCode::SUCCESS &&
        WorldTemporalEvolution::Advance(*split, 10, 1, Model()) == ErrorCode::SUCCESS, "分段真实推进");
    Require(split->ExportCheckpoint() == child->ExportCheckpoint(), "直接和分段轨迹具有相同完整状态与来源");
    std::printf("world branch temporal checks=%zu status=passed\n", checks);
    return 0;
}
