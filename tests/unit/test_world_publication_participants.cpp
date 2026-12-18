// 发布参与者须先于使用它的行动或关系出生；长行动各阶段保留启动时的实现来源。
#include <worldloom/kernel/world_runtime.hpp>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kRoot{779, 1};
constexpr WorldAddress kChild{779, 2};
unsigned checks = 0, failures = 0;
const char* stage = "initial";

void Check(bool ok, const char* reason) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL stage=%s %s\n", stage, reason); }
}
void Require(bool ok, const char* reason) {
    Check(ok, reason);
    if (!ok) std::exit(2);
}
RelationOptions Options() {
    RelationOptions value;
    value.limits.source = {"publication-capacity", 1, 7901};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "物件归属"; type.source = {"publication-ownership", 1, 7902};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    value.types.emplace(type.key, type);
    return value;
}
RuleDefinition FactRule() {
    RuleDefinition rule; rule.source = {"publication-fact-rule", 1, 7903};
    rule.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = ActionState::REJECTED;
        const auto object = view.request.parameters == "endpoint" ? PersistentIdentity{99} : view.request.target;
        if (!view.HasEntity(view.request.actor) || !view.HasEntity(view.request.target) || !view.HasEntity(object)) return value;
        value.state = ActionState::COMPLETED;
        RelationFactSpec spec; spec.type = {100, 1}; spec.endpoints = {{1, object}, {2, {2}}}; spec.begin = view.time;
        value.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return value;
    };
    return rule;
}
RuleDefinition LongRule() {
    RuleDefinition rule; rule.source = {"publication-long-rule", 1, 7904};
    rule.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation value; value.state = ActionState::REJECTED;
        if (!view.HasEntity(view.request.actor) || !view.HasEntity(view.request.target)) return value;
        value.state = view.request.requested_state;
        if (view.request.action_id == 0)
            value.reservation_mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
        else value.mutations = {{view.request.target, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        return value;
    };
    return rule;
}
void Bind(WorldRuntime& world) {
    Require(world.RegisterRuleSet(11, FactRule()) == ErrorCode::SUCCESS &&
        world.RegisterRuleSet(12, LongRule()) == ErrorCode::SUCCESS, "实际安装关系与长行动实现");
}
ActionRequest Request(const WorldRuntime& world, PersistentIdentity actor, PersistentIdentity target,
    RuleId rule = 11, std::string_view mode = "normal") {
    ActionRequest request;
    request.address = world.GetAddress(); request.actor = actor; request.target = target;
    request.rule_id = rule; request.parameters = mode;
    return request;
}
std::unique_ptr<WorldRuntime> Base() {
    auto world = std::make_unique<WorldRuntime>(kRoot, 4, 0, 2, 3, Options()); Bind(*world);
    for (u64 id = 1; id <= 4; ++id)
        Require(world->CreateEntity({id}, {{1, PropertyValue(i64{10})}}).Succeeded(), "正式发布初始实体");
    Require(world->SubmitAction(Request(*world, {2}, {3})).Succeeded(), "正式建立非空旧行动和关系前缀");
    return world;
}
std::unique_ptr<WorldRuntime> Copy(const WorldRuntime& world) {
    const auto before = world.CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> value;
    Require(world.CloneForCheckpoint(before.checkpoint, &value) == ErrorCode::SUCCESS &&
        value->ExportCheckpoint() == before.checkpoint && world.MatchesAdoptionBoundary(before), "完整复制真实旧边界和安装规则");
    return value;
}
WorldRuntimeInstallation Installation(const WorldCheckpoint& point) {
    WorldRuntimeInstallation installation;
    installation.address = point.address; installation.time_domain = 4;
    installation.definition_version = 2; installation.time_domain_version = 3;
    installation.profile = WorldRuntimeProfile::RELATIONS; installation.relations = Options();
    installation.rules.emplace(11, FactRule()); installation.rules.emplace(12, LongRule());
    return installation;
}
void VerifyInterfaces(const WorldRuntime& source, const WorldCheckpoint& good, const WorldCheckpoint* invalid = nullptr) {
    const auto source_before = source.CaptureAdoptionBoundary();
    const auto& input = invalid ? *invalid : good;
    const WorldCheckpoint original_input(input);
    const auto expected = invalid ? ErrorCode::ERR_WORLD_CHECKPOINT_INVALID : ErrorCode::SUCCESS;
    Check(WorldRuntime::CheckCheckpoint(good) == ErrorCode::SUCCESS, "实际合法候选完整有效");
    Check(WorldRuntime::CheckCheckpoint(input) == expected && input == original_input, "公开检查区分出生或实现来源错误并保留原输入");

    auto owner = Copy(source); const auto owner_before = owner->CaptureAdoptionBoundary();
    const auto restored = owner->RestoreCheckpoint(input);
    Check(restored == expected, "存活来源恢复必须拒绝非法新发布历史");
    if (invalid) {
        Check(owner->MatchesAdoptionBoundary(owner_before) && owner->ExportCheckpoint() == owner_before.checkpoint,
            "恢复失败保护完整旧状态与绑定代数");
        if (restored != ErrorCode::SUCCESS)
            Check(owner->RestoreCheckpoint(good) == ErrorCode::SUCCESS && owner->ExportCheckpoint() == good,
                "恢复失败后同一合法候选立即可重试");
    } else Check(owner->ExportCheckpoint() == good, "合法恢复完整采用真实候选");

    auto output = Copy(source); const auto old_pointer = output.get(); const auto output_before = output->CaptureAdoptionBoundary();
    const auto cloned = source.CloneForCheckpoint(input, &output);
    Check(cloned == expected, "复制候选必须拒绝非法新发布历史");
    if (invalid) {
        Check(output.get() == old_pointer && output->MatchesAdoptionBoundary(output_before) &&
            output->ExportCheckpoint() == output_before.checkpoint, "复制失败保非空旧输出、历史与规则代数");
        if (cloned != ErrorCode::SUCCESS)
            Check(source.CloneForCheckpoint(good, &output) == ErrorCode::SUCCESS && output->ExportCheckpoint() == good,
                "复制失败后原来源与合法输入立即可重试");
    } else Check(output->ExportCheckpoint() == good, "合法复制保留完整来源与出生链");

    auto candidate = Copy(source); const auto candidate_pointer = candidate.get();
    const auto candidate_before = candidate->CaptureAdoptionBoundary(); const auto installation = Installation(good);
    const auto installed = WorldRuntime::CreateFromCheckpoint(input, installation, &candidate);
    Check(installed == expected, "独立正式安装拒绝非法历史并允许合法控制");
    if (invalid && installed != ErrorCode::SUCCESS) {
        Check(candidate.get() == candidate_pointer && candidate->MatchesAdoptionBoundary(candidate_before) &&
            candidate->ExportCheckpoint() == candidate_before.checkpoint, "安装失败保护旧实例和完整采用边界");
        Require(WorldRuntime::CreateFromCheckpoint(good, installation, &candidate) == ErrorCode::SUCCESS,
            "安装失败后合法原上下文立即可重试");
    }
    auto formal = Copy(source); const auto boundary = formal->CaptureAdoptionBoundary();
    const auto candidate_boundary = candidate->CaptureAdoptionBoundary();
    // 非法状态已在安装边界拒绝时，仍核对采用入口的确切候选匹配与重试。
    const auto committed = formal->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &input);
    Check(committed == expected, "正式采用拒绝非法候选或不匹配的完整候选输入");
    if (invalid) {
        Check(formal->MatchesAdoptionBoundary(boundary) && formal->ExportCheckpoint() == boundary.checkpoint &&
            candidate->MatchesAdoptionBoundary(candidate_boundary), "采用失败保护正式世界、候选和两侧绑定代数");
        if (committed != ErrorCode::SUCCESS)
            Check(formal->CommitCandidateIfUnchanged(boundary, *candidate, nullptr, &good) == ErrorCode::SUCCESS &&
                formal->ExportCheckpoint() == good && candidate->ExportCheckpoint() == good,
                "采用失败后同一令牌与合法候选立即可重试");
    } else Check(formal->ExportCheckpoint() == good && candidate->ExportCheckpoint() == good,
        "合法正式采用完整保留参与者、阶段和来源");
    if (committed == ErrorCode::SUCCESS || (invalid && committed != ErrorCode::SUCCESS)) {
        Check(formal->CommitCandidateIfUnchanged(boundary, *candidate) == ErrorCode::ERR_WORLD_STALE_REVISION,
            "成功采用后原令牌陈旧且不重复采用");
    }
    Check(source.MatchesAdoptionBoundary(source_before) && source.ExportCheckpoint() == source_before.checkpoint &&
        input == original_input, "全部候选入口保持真实来源与原输入不变");
}
struct BirthState {
    ~BirthState() = default;
    WorldCheckpoint point;
    ActionId action = 0;
};
BirthState MakeBirthState(const WorldRuntime& source, std::string_view role, bool born_before) {
    auto candidate = Copy(source);
    if (born_before) Require(candidate->CreateEntity({99}, {{1, PropertyValue(i64{20})}}).Succeeded(), "使用之前正式创建新实体");
    const auto request = Request(*candidate, born_before && role == "actor" ? PersistentIdentity{99} : PersistentIdentity{2},
        born_before && role == "target" ? PersistentIdentity{99} : PersistentIdentity{1}, 11,
        born_before && role == "endpoint" ? "endpoint" : "normal");
    const auto receipt = candidate->SubmitAction(request);
    Require(receipt.Succeeded() && receipt.relation_effect_count == 1, "真实新行动正式创建新关系");
    if (!born_before) Require(candidate->CreateEntity({99}, {{1, PropertyValue(i64{20})}}).Succeeded(), "行动之后正式创建新实体");
    BirthState value{candidate->ExportCheckpoint(), receipt.action_id};
    Require(WorldRuntime::CheckCheckpoint(value.point) == ErrorCode::SUCCESS, "未修改的真实候选有效");
    const auto& born = value.point.entities.at({99}).born;
    const auto& used = value.point.actions.at(value.action).phases.front();
    Require(born.time == used.time && (born_before ? born.revision < used.revision : born.revision > used.revision),
        "同一世界时刻以真实发布修订区分出生先后");
    return value;
}
void BirthCases(const WorldRuntime& source, bool negative) {
    for (const auto role : {"actor", "target", "endpoint"}) {
        stage = role;
        const auto good = MakeBirthState(source, role, true);
        VerifyInterfaces(source, good.point);
        if (!negative) {
            Check(good.point.entities.at({99}).born.address == kChild &&
                good.point.actions.at(good.action).phases.front().origin.address == kChild,
                "新本地实体与使用行动确实在子分支发布");
            continue;
        }
        auto bad = MakeBirthState(source, role, false);
        const auto original = bad.point;
        Require(!source.ExportCheckpoint().actions.contains(bad.action) && !source.HasEntity({99}),
            "来源旧前缀不包含待检查的新行动和晚出生实体");
        if (std::string_view(role) == "actor") bad.point.actions.at(bad.action).request.actor = {99};
        else if (std::string_view(role) == "target") bad.point.actions.at(bad.action).request.target = {99};
        else bad.point.relations.Get()->facts.at({2}).spec.endpoints.front().entity = {99};
        Require(bad.point.entities == original.entities && bad.point.events == original.events &&
            bad.point.actions.at(bad.action).phases == original.actions.at(bad.action).phases &&
            bad.point.relations.Get()->facts.at({2}).created == original.relations.Get()->facts.at({2}).created,
            "非法使用夹具保持出生、事件、阶段和关系创建来源原值");
        VerifyInterfaces(source, good.point, &bad.point);
    }
}
void AncestorAndLocalControls() {
    stage = "ancestor-participants";
    auto root = Base(); const auto root_before = root->CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> child;
    Require(root->CloneForBranch(kChild, &child) == ErrorCode::SUCCESS, "从真实父边界创建子分支");
    auto candidate = Copy(*child);
    const auto receipt = candidate->SubmitAction(Request(*candidate, {2}, {1}));
    Require(receipt.Succeeded(), "祖先参与者在子分支正式建立新关系");
    const auto good = candidate->ExportCheckpoint();
    Check(good.entities.at({1}).born.address == kRoot && good.entities.at({2}).born.address == kRoot &&
        good.actions.at(receipt.action_id).phases.front().origin.address == kChild &&
        good.relations.Get()->facts.at({2}).created.address == kChild, "祖先出生来源与子分支使用来源分别保留");
    VerifyInterfaces(*child, good);
    BirthCases(*child, false);
    Check(root->MatchesAdoptionBoundary(root_before), "祖先与本地参与者使用保持父世界不变");
}
void TerminalPhaseSource() {
    stage = "terminal-phase-source";
    auto source = Base(); auto candidate = Copy(*source);
    const auto start = candidate->StartLongAction(Request(*candidate, {2}, {1}, 12));
    Require(start.Succeeded() && start.state == ActionState::PREPARED, "长行动实际扣除预约并发布Prepared");
    Require(candidate->AdvanceLongAction(start.action_id, ActionState::RUNNING, 1).Succeeded() &&
        candidate->AdvanceLongAction(start.action_id, ActionState::COMPLETED, 2).Succeeded(), "实际运行与完成阶段使用已安装实现");
    const auto good = candidate->ExportCheckpoint(); const auto first_source = LongRule().source;
    Require(good.active_actions.empty() && good.actions.at(start.action_id).phases.size() == 3 && good.receipts.empty(),
        "真实终态包含三阶段且无请求缓存侧路");
    for (const auto& phase : good.actions.at(start.action_id).phases)
        Require(phase.rule_source == first_source, "三个真实阶段都保留同一实现来源");
    Check(good.entities.at({2}).fields.at(1) == PropertyValue(i64{8}) &&
        good.entities.at({1}).fields.at(1) == PropertyValue(i64{12}), "真实预约消费与两次标量效果完整采用");
    VerifyInterfaces(*source, good);
    auto bad = good; const RuleImplementationSource second_source{"publication-long-rule", 2, 7905};
    bad.actions.at(start.action_id).rule_source = second_source;
    bad.actions.at(start.action_id).phases.back().rule_source = second_source;
    Require(bad.entities == good.entities && bad.events == good.events &&
        bad.actions.at(start.action_id).phases.front() == good.actions.at(start.action_id).phases.front() &&
        bad.actions.at(start.action_id).phases[1] == good.actions.at(start.action_id).phases[1] &&
        bad.actions.at(start.action_id).phases.back().origin == good.actions.at(start.action_id).phases.back().origin,
        "终态实现篡改保持原字段、事件、前两阶段与发布来源");
    VerifyInterfaces(*source, good, &bad);
}
}
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    auto source = Base(); BirthCases(*source, true);
    AncestorAndLocalControls(); TerminalPhaseSource();
    std::printf("world_publication_participants checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
