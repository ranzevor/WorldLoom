// 分支运行：发行身份、封闭历史边界、实际规则安装与祖先行动续行。
#include <worldloom/kernel/world_runtime.hpp>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kA{759, 1}, kB{759, 2}, kC{759, 3}, kSibling{759, 4};
constexpr TimeDomainId kDomain = 4;
unsigned checks = 0;
const char* stage = "initial";

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        std::fprintf(stderr, "FAIL stage=%s check=%u reason=%s\n", stage, checks, reason);
        std::exit(1);
    }
}
RuleImplementationSource Source(u64 version = 1) {
    return {std::string(220, 'r'), version, 7600 + version};
}
RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {std::string(210, 'c'), 1, 5601};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "物件多方归属";
    type.source = {std::string(220, 't'), 1, 5602};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}, {3, "见证人", 1, 1, false}};
    type.attributes = {{31, {31, PropertyValueKind::TEXT, true, "移交说明", ""}}};
    options.types.emplace(type.key, type);
    return options;
}
RelationFactSpec Spec(u64 object = 1, u64 owner = 2, WorldTime begin = 0) {
    RelationFactSpec spec;
    spec.type = {100, 1}; spec.endpoints = {{1, {object}}, {2, {owner}}, {3, {3}}};
    spec.attributes = {{31, PropertyValue(std::string(230, 'a'))}}; spec.begin = begin;
    return spec;
}
RelationEffect Create(const RelationFactSpec& spec) { return {RelationEffectKind::CREATE, {}, spec}; }
RelationEffect Close(u64 identity) { return {RelationEffectKind::CLOSE, {identity}, {}}; }
ActionEvaluation Value(ActionState state = ActionState::COMPLETED) {
    ActionEvaluation result; result.state = state; return result;
}
RuleDefinition Definition(const RuleEvaluator& evaluator, u64 version = 1) {
    RuleDefinition rule; rule.source = Source(version); rule.evaluator = evaluator; return rule;
}
void Bind(WorldRuntime& runtime, RuleId id, const RuleDefinition& rule) {
    Require(runtime.RegisterRuleSet(id, rule) == ErrorCode::SUCCESS, "安装真实规则和来源");
}
ActionRequest Request(const WorldRuntime& runtime, RuleId rule, u64 key = 0) {
    return {.address = runtime.GetAddress(), .actor = {2}, .target = {1}, .rule_id = rule,
        .request_id = key, .at_time = std::nullopt};
}
std::unique_ptr<WorldRuntime> Initial() {
    auto runtime = std::make_unique<WorldRuntime>(kA, kDomain, 0, 2, 3, Options());
    for (u64 id = 1; id <= 6; ++id)
        Require(runtime->CreateEntity({id}, {{1, PropertyValue(i64{10})},
            {2, PropertyValue(std::string(210, 'e'))}}).Succeeded(), "正式创建非空实体");
    return runtime;
}
void Validate(const WorldRuntime& runtime) {
    std::string error;
    const auto result = WorldRuntime::CheckCheckpoint(runtime.ExportCheckpoint(), &error);
    if (result != ErrorCode::SUCCESS) std::fprintf(stderr, "validation=%s\n", error.c_str());
    Require(result == ErrorCode::SUCCESS, "完整来源检查成功");
}
ActionReceipt MakeFact(WorldRuntime& runtime) {
    Bind(runtime, 11, Definition([](const auto& view) {
        auto result = Value(); result.relation_effects = {Create(Spec(1, 2, view.time))}; return result;
    }));
    const auto receipt = runtime.SubmitAction(Request(runtime, 11, 111));
    Require(receipt.Succeeded() && receipt.relation_effect_count == 1, "真实行动建立关系");
    return receipt;
}
RuleDefinition LongRule() {
    return Definition([](const ActionSnapshot& view) {
        auto result = Value(view.request.requested_state);
        if (view.request.action_id == 0) {
            result.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-2})}};
            result.relation_effects = {Create(Spec(5, 6, view.time))};
        } else if (view.request.requested_state == ActionState::RUNNING &&
            view.relations.Get()->facts.size() == 3) {
            result.relation_effects = {Create(Spec(4, 5, view.time))};
        } else if (view.request.requested_state == ActionState::WAITING) {
            result.relation_effects = {Close(4)};
        } else if (view.request.requested_state == ActionState::CANCELLED) {
            result.relation_effects = {Close(3)};
        }
        return result;
    });
}
ActionReceipt PrepareNonempty(WorldRuntime& runtime) {
    MakeFact(runtime);
    Bind(runtime, 12, Definition([](const auto& view) {
        auto result = Value(); result.resulting_time = 5;
        result.relation_effects = {Close(1), Create(Spec(1, 4, 5))};
        result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
        return result;
    }));
    Require(runtime.SubmitAction(Request(runtime, 12, 112)).Succeeded(), "真实移交保留关闭史");
    Bind(runtime, 31, LongRule());
    const auto start = runtime.StartLongAction(Request(runtime, 31, 131));
    Require(start.Succeeded() && start.state == ActionState::PREPARED, "长行动正式预约");
    return start;
}
void CheckForkPreserved(const WorldCheckpoint& before, const WorldCheckpoint& after, WorldAddress child) {
    Require(after.address == child && after.profile == before.profile && after.schema_version == before.schema_version,
        "分叉只更换操作地址");
    Require(after.time == before.time && after.revision == before.revision &&
        after.time_domain == before.time_domain && after.definition_version == before.definition_version &&
        after.time_domain_version == before.time_domain_version, "分叉不制造发布或版本升级");
    Require(after.next_identity == before.next_identity && after.next_action_id == before.next_action_id &&
        after.next_event_id == before.next_event_id &&
        after.relations.Get()->next_relation_id == before.relations.Get()->next_relation_id, "四个发行游标不变");
    Require(after.entities == before.entities && after.relations == before.relations,
        "实体出生和关系完整历史不变");
    Require(after.branch.Get()->root_address == before.branch.Get()->root_address &&
        after.branch.Get()->forks.size() == before.branch.Get()->forks.size() + 1,
        "只增加一条完整出生边");
    for (std::size_t index = 0; index < before.branch.Get()->forks.size(); ++index)
        Require(after.branch.Get()->forks[index] == before.branch.Get()->forks[index], "祖先出生边保持");
    const auto& edge = after.branch.Get()->forks.back();
    Require(edge.parent == before.address && edge.child == child && edge.revision == before.revision &&
        edge.time == before.time && edge.event_prefix == before.events.size() &&
        edge.anchor == (before.events.empty() ? PublicationOrigin{} : before.events.back().origin),
        "新边锚定实际完整边界");
    Require(after.events.size() == before.events.size() && after.actions.size() == before.actions.size() &&
        after.active_actions.size() == before.active_actions.size() && after.receipts.size() == before.receipts.size(),
        "全部已发布容器保持数量");
    for (std::size_t index = 0; index < before.events.size(); ++index) {
        auto expected = before.events[index]; expected.address = child;
        Require(after.events[index] == expected, "事件仅重绑定操作地址");
    }
    for (const auto& [id, original] : before.actions) {
        auto expected = original; expected.request.address = child;
        Require(after.actions.at(id) == expected, "行动发行与全部阶段保持");
    }
    for (const auto& [id, original] : before.active_actions) {
        auto expected = original; expected.request.address = child;
        Require(after.active_actions.at(id) == expected, "活动预约和开始来源保持");
    }
    for (const auto& [id, original] : before.receipts) {
        auto expected = original;
        if (expected.kind != RequestKind::ADVANCE_LONG_ACTION) expected.request.address = child;
        Require(after.receipts.at(id) == expected, "缓存按请求种类保留确切来源");
    }
}
void TestEmptyWorldTimePublication() {
    stage = "empty-world-time-publication";
    WorldRuntime owner(kA, kDomain, 0, 2, 3, Options());
    const auto initial = owner.ExportCheckpoint(); WorldForkSeed initial_seed;
    Require(owner.CaptureForkSeed(&initial_seed) == ErrorCode::SUCCESS, "空实体边界真实捕获");
    Revision revision = 999;
    Require(owner.AdvanceTime(5, &revision) == ErrorCode::SUCCESS && revision == 1, "空实体世界正式发布TIME");
    const auto published = owner.ExportCheckpoint(); const auto boundary = owner.CaptureAdoptionBoundary();
    Require(published.entities.empty() && published.actions.empty() && published.events.size() == 1 &&
        published.revision == 1 && published.time == 5 && published.next_event_id == 2 &&
        published.events.front().origin.kind == WorldEventKind::TIME_ADVANCED &&
        published.events.front().origin.address == kA && WorldRuntime::CheckCheckpoint(published) == ErrorCode::SUCCESS,
        "无实体TIME发布仍具有真实来源和序列");
    auto old_clone = Initial(); MakeFact(*old_clone); const auto old_pointer = old_clone.get();
    const auto old_clone_cp = old_clone->ExportCheckpoint();
    Require(owner.CloneForCheckpoint(initial, &old_clone) != ErrorCode::SUCCESS && old_clone.get() == old_pointer &&
        old_clone->ExportCheckpoint() == old_clone_cp && owner.ExportCheckpoint() == published,
        "TIME后旧rawClone拒绝并保护非空旧实例");
    WorldRuntime past(kA, kDomain, 0, 2, 3, Options());
    Require(owner.CommitCandidateIfUnchanged(boundary, past) != ErrorCode::SUCCESS &&
        owner.ExportCheckpoint() == published && past.ExportCheckpoint() == initial, "TIME后旧CAS拒绝并保护双方");
    Require(owner.RestoreCheckpoint(initial) != ErrorCode::SUCCESS && owner.ExportCheckpoint() == published,
        "正式TIME后关闭初装豁免 旧Restore不能删历史或回退游标");
    Require(owner.RestoreCheckpoint(published) == ErrorCode::SUCCESS && owner.ExportCheckpoint() == published &&
        owner.AdvanceTime(5, &revision) == ErrorCode::SUCCESS && revision == 1 &&
        owner.ExportCheckpoint() == published, "合法恢复及同刻重试保持TIME完整边界");
    revision = 999;
    Require(owner.AdvanceTime(4, &revision) != ErrorCode::SUCCESS && revision == 999 &&
        owner.ExportCheckpoint() == published && owner.RestoreCheckpoint(initial) != ErrorCode::SUCCESS &&
        owner.ExportCheckpoint() == published, "时间失败不会重新打开初装豁免");
    std::unique_ptr<WorldRuntime> old_child, current_child;
    Require(owner.CloneForBranch(kB, initial_seed, &old_child) == ErrorCode::SUCCESS &&
        owner.CloneForBranch(kC, &current_child) == ErrorCode::SUCCESS, "正式TIME后封闭旧边界和当前边界仍可独立分叉");
    CheckForkPreserved(initial, old_child->ExportCheckpoint(), kB);
    CheckForkPreserved(published, current_child->ExportCheckpoint(), kC);
    Require(old_child->GetWorldTime() == 0 && current_child->GetWorldTime() == 5 &&
        current_child->GetEvent(IssuedEventIdentity{kA, 1})->origin == published.events.front().origin,
        "时间历史分叉不丢真实祖先事件");
    std::unique_ptr<WorldRuntime> future;
    const auto current_boundary = owner.CaptureAdoptionBoundary();
    Require(owner.CloneForCheckpoint(published, &future) == ErrorCode::SUCCESS &&
        future->AdvanceTime(6) == ErrorCode::SUCCESS, "正常较新TIME候选通过真实运行形成");
    const auto expected = future->ExportCheckpoint();
    Require(owner.CommitCandidateIfUnchanged(current_boundary, *future, nullptr, &expected) == ErrorCode::SUCCESS &&
        owner.ExportCheckpoint() == expected && future->ExportCheckpoint() == expected,
        "正常较新TIME候选共同采用且源不变");
    WorldRuntime migration_owner(kA, kDomain, 0, 2, 3, Options());
    Require(migration_owner.AdvanceTime(7) == ErrorCode::SUCCESS, "显式迁移控制先正式发布TIME");
    const auto migration_before = migration_owner.ExportCheckpoint(); unsigned migration_calls = 0;
    Require(migration_owner.RestoreCheckpointWithMigration(initial,
        [&migration_calls](const auto& source, auto* output, auto*) {
            ++migration_calls; *output = source; return ErrorCode::SUCCESS;
        }) != ErrorCode::SUCCESS && migration_owner.ExportCheckpoint() == migration_before,
        "正式TIME后旧显式迁移不能删除已知发布");
    WorldRuntime fresh(kA, kDomain, 0, 2, 3, Options());
    Require(fresh.AdvanceTime(0) == ErrorCode::SUCCESS && fresh.AdvanceTime(-1) != ErrorCode::SUCCESS &&
        fresh.ExportCheckpoint() == initial && fresh.RestoreCheckpoint(published) == ErrorCode::SUCCESS &&
        fresh.ExportCheckpoint() == published, "无发布的等刻或失败不阻断真实首次安装");
    Validate(owner); Validate(migration_owner); Validate(*old_child); Validate(*current_child);
}
void TestAncestorContinuation() {
    stage = "ancestor-continuation";
    auto a = Initial(); const auto start = PrepareNonempty(*a); const auto before = a->ExportCheckpoint();
    const auto issued_action = a->ResolveActionIdentity(start.action_id);
    Require(issued_action == IssuedActionIdentity{kA, start.action_id}, "行动发行来自首阶段");
    const auto issued_relation = a->ResolveRelationIdentity({3});
    Require(issued_relation == IssuedRelationIdentity{kA, 3}, "关系发行来自真实created");
    std::unique_ptr<WorldRuntime> b;
    Require(a->CloneForBranch(kB, &b) == ErrorCode::SUCCESS && b != nullptr, "当前非空分叉成功");
    CheckForkPreserved(before, b->ExportCheckpoint(), kB);
    Require(a->ExportCheckpoint() == before, "分叉保护父完整状态");
    Require(b->GetEntity(IssuedEntityIdentity{kA, 2})->fields.at(1) == PropertyValue(i64{7}),
        "子分支查询祖先实体及预约字段");
    Require(b->ResolveEntityIdentity({2}) == IssuedEntityIdentity{kA, 2} &&
        b->GetEvent(IssuedEventIdentity{kA, start.origin.event_id})->origin == start.origin,
        "祖先实体与事件键可解释");
    const auto running = b->AdvanceLongAction(start.action_id, ActionState::RUNNING, 6, 132);
    const auto waiting = b->AdvanceLongAction(start.action_id, ActionState::WAITING, 7, 133);
    Require(running.Succeeded() && waiting.Succeeded() && running.origin.address == kB && waiting.origin.address == kB,
        "祖先行动在子分支真实发布新阶段");
    const auto b_waiting = b->ExportCheckpoint();
    Require(b->ResolveActionIdentity(start.action_id) == issued_action &&
        b->GetAction(*issued_action)->origin == waiting.origin &&
        !b->GetAction(IssuedActionIdentity{kB, start.action_id}), "顶层续行来源不改变行动发行键");
    Require(b_waiting.active_actions.at(start.action_id).start_origin == start.origin &&
        b_waiting.active_actions.at(start.action_id).rule_source == Source() &&
        b_waiting.active_actions.at(start.action_id).reservations == before.active_actions.at(start.action_id).reservations,
        "预约、开始来源与实际实现稳定");
    Require(b_waiting.relations.Get()->facts.at({4}).created.address == kB &&
        b_waiting.relations.Get()->facts.at({4}).closed->address == kB &&
        b->ResolveRelationIdentity({4}) == IssuedRelationIdentity{kB, 4}, "子事实创建关闭归于子分支");
    auto duplicate_start = Request(*b, 31, 131);
    Require(b->StartLongAction(duplicate_start) == start &&
        b->AdvanceLongAction(start.action_id, ActionState::WAITING, 7, 133) == waiting &&
        b->ExportCheckpoint() == b_waiting, "重绑定缓存重复返回确切祖先与子阶段");
    std::unique_ptr<WorldRuntime> c;
    Require(b->CloneForBranch(kC, &c) == ErrorCode::SUCCESS, "孙分支继承等待态");
    CheckForkPreserved(b_waiting, c->ExportCheckpoint(), kC);
    const auto cancelled = c->AdvanceLongAction(start.action_id, ActionState::CANCELLED, 8, 134);
    Require(cancelled.Succeeded() && cancelled.origin.address == kC && cancelled.relation_effect_count == 1,
        "孙分支真实关闭祖先关系并取消行动");
    const auto after = c->ExportCheckpoint();
    Require(after.active_actions.empty() && c->ReadField({2}, 1) == PropertyValue(i64{9}) &&
        after.actions.at(start.action_id).phases.size() == 4, "取消释放原预约并保留四阶段");
    Require(c->ResolveActionIdentity(start.action_id) == issued_action &&
        c->ResolveRelationIdentity({3}) == issued_relation &&
        after.relations.Get()->facts.at({3}).created.address == kA &&
        after.relations.Get()->facts.at({3}).closed->address == kC, "关闭祖先事实保留发行地址");
    Require(c->GetRelation(*issued_relation, 7).status == RelationQueryStatus::ACTIVE &&
        c->GetRelation(*issued_relation, 8).status == RelationQueryStatus::INACTIVE &&
        c->GetRelation(IssuedRelationIdentity{kC, 3}, 8).status == RelationQueryStatus::NOT_FOUND,
        "祖先强键按半开区间查询且拒绝错发行者");
    Require(a->ExportCheckpoint() == before && b->ExportCheckpoint() == b_waiting, "子孙演化隔离父与祖先分支");
    Validate(*a); Validate(*b); Validate(*c);
}
void TestSiblingIdentities() {
    stage = "sibling-issued-identities";
    static_assert(!std::is_convertible_v<IssuedEntityIdentity, IssuedActionIdentity>);
    static_assert(!std::is_convertible_v<IssuedActionIdentity, IssuedEventIdentity>);
    static_assert(!std::is_convertible_v<IssuedEventIdentity, IssuedRelationIdentity>);
    auto a = Initial(); MakeFact(*a);
    Bind(*a, 40, Definition([](const ActionSnapshot& view) {
        auto result = Value(); result.relation_effects = {Create(Spec(view.request.target.value, 2, view.time))};
        result.mutations = {{view.request.target, 1, MutationOp::ADD, PropertyValue(i64{1})}}; return result;
    }));
    const auto before = a->ExportCheckpoint();
    std::unique_ptr<WorldRuntime> b, sibling;
    Require(a->CloneForBranch(kB, &b) == ErrorCode::SUCCESS &&
        a->CloneForBranch(kSibling, &sibling) == ErrorCode::SUCCESS, "同边界建立两个独立兄弟");
    const auto eb = b->CreateEntity({}, {{1, PropertyValue(i64{20})}});
    const auto es = sibling->CreateEntity({}, {{1, PropertyValue(i64{20})}});
    Require(eb.Succeeded() && es.Succeeded() && eb.identity == es.identity && eb.origin.address == kB &&
        es.origin.address == kSibling, "兄弟自动实体同号但发行地址不同");
    auto rb = Request(*b, 40, 140); rb.target = eb.identity;
    auto rs = Request(*sibling, 40, 140); rs.target = es.identity;
    const auto ab = b->SubmitAction(rb); const auto as = sibling->SubmitAction(rs);
    Require(ab.Succeeded() && as.Succeeded() && ab.action_id == as.action_id &&
        ab.origin.event_id == as.origin.event_id && ab.relation_changes == as.relation_changes,
        "兄弟四种局部句柄可相同");
    const auto entity_b = *b->ResolveEntityIdentity(eb.identity), entity_s = *sibling->ResolveEntityIdentity(es.identity);
    const auto action_b = *b->ResolveActionIdentity(ab.action_id), action_s = *sibling->ResolveActionIdentity(as.action_id);
    const auto event_b = *b->ResolveEventIdentity(ab.origin.event_id), event_s = *sibling->ResolveEventIdentity(as.origin.event_id);
    const auto relation_b = *b->ResolveRelationIdentity(ab.relation_changes.front().identity);
    const auto relation_s = *sibling->ResolveRelationIdentity(as.relation_changes.front().identity);
    Require(entity_b != entity_s && action_b != action_s && event_b != event_s && relation_b != relation_s,
        "四种完整发行键区分兄弟同号身份");
    Require(b->GetEntity(entity_b).has_value() && !b->GetEntity(entity_s) &&
        b->GetAction(action_b).has_value() && !b->GetAction(action_s) &&
        b->GetEvent(event_b).has_value() && !b->GetEvent(event_s) &&
        b->GetRelation(relation_b, 0).status == RelationQueryStatus::ACTIVE &&
        b->GetRelation(relation_s, 0).status == RelationQueryStatus::NOT_FOUND, "强键精确查询拒绝兄弟映射");
    Require(!sibling->GetEntity(entity_b) && !sibling->GetAction(action_b) && !sibling->GetEvent(event_b) &&
        sibling->GetRelation(relation_b, 0).status == RelationQueryStatus::NOT_FOUND, "反向兄弟查询同样拒绝");
    const auto snapshot = b->Snapshot();
    Require(snapshot.entities == b->ExportCheckpoint().entities && snapshot.branch == b->ExportCheckpoint().branch &&
        snapshot.relations == b->ExportCheckpoint().relations, "快照携带完整来源与非空状态");
    Require(b->ResolveEntityIdentity({1}) == IssuedEntityIdentity{kA, 1} &&
        sibling->ResolveEntityIdentity({1}) == IssuedEntityIdentity{kA, 1}, "共享祖先发行键保持一致");
    Require(!b->GetEntity(IssuedEntityIdentity{kB, 1}) &&
        !b->ResolveEntityIdentity({999}) && !b->ResolveActionIdentity(999) && !b->ResolveEventIdentity(999) &&
        !b->ResolveRelationIdentity({999}) && !b->GetEntity({}) && !b->GetAction(IssuedActionIdentity{}) &&
        !b->GetEvent({}) && b->GetRelation({}, 0).status == RelationQueryStatus::NOT_FOUND,
        "不存在与非法强键不匹配其他对象");
    const auto b_before = b->ExportCheckpoint();
    auto detached = *b->GetEntity(entity_b); detached.fields.at(1) = PropertyValue(i64{999});
    Require(b->ReadField(eb.identity, 1) == PropertyValue(i64{21}) && b->ExportCheckpoint() == b_before,
        "强键返回深复制保护正式状态");
    Require(a->ExportCheckpoint() == before, "兄弟发行保护父世界");
    Validate(*b); Validate(*sibling);
}
void TestHistoricalSeeds() {
    stage = "historical-seed-bindings";
    static_assert(std::is_same_v<decltype(std::declval<const WorldForkSeed&>().View()), const WorldCheckpoint*>);
    auto a = Initial(); MakeFact(*a);
    Bind(*a, 60, Definition([](const auto& view) {
        auto result = Value(); result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{2})}};
        return result;
    }));
    WorldForkSeed old;
    Require(a->CaptureForkSeed(&old) == ErrorCode::SUCCESS && old.IsPresent(), "捕获完整非空历史边界");
    const auto old_cp = *old.View();
    WorldForkSeed copy(old), assigned; assigned = old;
    Require(copy.View() != old.View() && assigned.View() != old.View() && *copy.View() == old_cp &&
        *assigned.View() == old_cp, "封闭seed深复制独立拥有旧字段");
    Require(a->SubmitAction(Request(*a, 60, 160)).Succeeded(), "父按旧绑定真实演化");
    Bind(*a, 60, Definition([](const auto& view) {
        auto result = Value(); result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{5})}};
        return result;
    }, 2));
    Require(a->SubmitAction(Request(*a, 60, 161)).Succeeded() && a->ReadField({2}, 1) == PropertyValue(i64{17}),
        "父升级实际规则后再次演化");
    const auto current = a->ExportCheckpoint();
    WorldForkSeed current_seed;
    Require(a->CaptureForkSeed(&current_seed) == ErrorCode::SUCCESS && *current_seed.View() == current,
        "当前seed来自当前完整采用边界");
    std::unique_ptr<WorldRuntime> historical, repeated, present, present_repeated;
    Require(a->CloneForBranch(kB, old, &historical) == ErrorCode::SUCCESS &&
        a->CloneForBranch(kB, copy, &repeated) == ErrorCode::SUCCESS &&
        a->CloneForBranch(kSibling, &present) == ErrorCode::SUCCESS &&
        a->CloneForBranch(kSibling, current_seed, &present_repeated) == ErrorCode::SUCCESS,
        "旧与当前完整边界各自分叉");
    CheckForkPreserved(old_cp, historical->ExportCheckpoint(), kB);
    Require(historical->ExportCheckpoint() == repeated->ExportCheckpoint() &&
        historical->ReadField({2}, 1) == PropertyValue(i64{10}) && present->ReadField({2}, 1) == PropertyValue(i64{17}),
        "历史字段不从父当前值推测且重复分叉确定");
    Require(present->ExportCheckpoint() == present_repeated->ExportCheckpoint(), "当前自动捕获与显式seed分叉确定");
    const auto h = historical->SubmitAction(Request(*historical, 60, 162));
    const auto r = repeated->SubmitAction(Request(*repeated, 60, 162));
    const auto p = present->SubmitAction(Request(*present, 60, 162));
    const auto pr = present_repeated->SubmitAction(Request(*present_repeated, 60, 162));
    Require(h.Succeeded() && r == h && p.Succeeded() && historical->ReadField({2}, 1) == PropertyValue(i64{12}) &&
        present->ReadField({2}, 1) == PropertyValue(i64{22}) && pr == p &&
        present_repeated->ExportCheckpoint() == present->ExportCheckpoint(),
        "历史子执行旧加2绑定 当前子执行新加5绑定且重复运行确定");
    Require(historical->ExportCheckpoint() == repeated->ExportCheckpoint() &&
        historical->GetAction(h.action_id)->rule_source == Source(1) &&
        present->GetAction(p.action_id)->rule_source == Source(2), "真实运行保存相应实现来源和确定结果");
    Require(a->ExportCheckpoint() == current && *old.View() == old_cp && *assigned.View() == old_cp,
        "历史分叉及运行保护父与所有seed副本");
    std::unique_ptr<WorldRuntime> same_address;
    Require(a->CloneForCheckpoint(current, &same_address) == ErrorCode::SUCCESS, "同地址建立独立owner");
    auto output = current; const auto output_before = output;
    Require(same_address->ExportCheckpointForBranch(kC, old, &output) != ErrorCode::SUCCESS && output == output_before,
        "同地址不同owner拒绝旧seed并保护非空输出");
    const auto prior = repeated.get(); const auto prior_cp = repeated->ExportCheckpoint(); WorldForkSeed absent;
    Require(a->CloneForBranch(kC, absent, &repeated) != ErrorCode::SUCCESS && repeated.get() == prior &&
        repeated->ExportCheckpoint() == prior_cp, "缺seed拒绝保护旧实例");
    for (const WorldAddress invalid : {WorldAddress{}, kA, WorldAddress{760, 2}})
        Require(a->ExportCheckpointForBranch(invalid, old, &output) != ErrorCode::SUCCESS && output == output_before,
            "无效子地址拒绝保护旧输出");
    Require(a->CaptureForkSeed(nullptr) != ErrorCode::SUCCESS &&
        a->ExportCheckpointForBranch(kC, old, nullptr) != ErrorCode::SUCCESS &&
        a->CloneForBranch(kC, old, nullptr) != ErrorCode::SUCCESS, "缺输出入口明确失败");
    Validate(*historical); Validate(*present);
}
void TestOwnerAddressReuse() {
    stage = "owner-object-address-reuse";
    alignas(WorldRuntime) std::byte storage[sizeof(WorldRuntime)];
    auto* first = ::new (static_cast<void*>(storage)) WorldRuntime(kA, kDomain, 0, 2, 3, Options());
    Require(first->CreateEntity({1}, {{1, PropertyValue(i64{21})}}).Succeeded(), "第一owner实际创建字段");
    WorldForkSeed old;
    Require(first->CaptureForkSeed(&old) == ErrorCode::SUCCESS, "捕获第一owner seed");
    const auto captured = *old.View(); const void* original_address = first;
    first->~WorldRuntime();
    auto* second = ::new (static_cast<void*>(storage)) WorldRuntime(kA, kDomain, 0, 2, 3, Options());
    Require(static_cast<const void*>(second) == original_address &&
        second->CreateEntity({1}, {{1, PropertyValue(i64{99})}}).Succeeded(), "真实复用对象地址为不同owner");
    const auto second_before = second->ExportCheckpoint(); auto output = captured;
    Require(second->ExportCheckpointForBranch(kB, old, &output) != ErrorCode::SUCCESS && output == captured &&
        second->ExportCheckpoint() == second_before && *old.View() == captured, "地址复用不能接受旧owner封闭seed");
    std::unique_ptr<WorldRuntime> child;
    Require(second->CloneForBranch(kB, &child) == ErrorCode::SUCCESS &&
        child->ReadField({1}, 1) == PropertyValue(i64{99}), "新owner正常分叉不受旧tag存活影响");
    second->~WorldRuntime();
    Require(*old.View() == captured, "owner销毁后seed仍拥有完整只读捕获");
}
void TestSeedsAcrossVersionMigration() {
    stage = "seed-across-real-version-migration";
    auto owner = Initial(); MakeFact(*owner);
    Bind(*owner, 60, Definition([](const auto& view) {
        auto result = Value(); result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{2})}};
        return result;
    }));
    WorldForkSeed old_seed;
    Require(owner->CaptureForkSeed(&old_seed) == ErrorCode::SUCCESS, "迁移前捕获旧字段版本和绑定");
    const auto boundary = owner->CaptureAdoptionBoundary(); const auto old_cp = boundary.checkpoint;
    WorldRuntime candidate(kA, kDomain, 0, 3, 4, Options());
    Bind(candidate, 60, Definition([](const auto& view) {
        auto result = Value(); result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{5})}};
        return result;
    }, 2));
    unsigned calls = 0;
    Require(candidate.RestoreCheckpointWithMigration(old_cp,
        [&calls](const WorldCheckpoint& source, WorldCheckpoint* output, std::string*) {
            ++calls; *output = source; output->definition_version = 3; output->time_domain_version = 4;
            output->entities.at({2}).fields.at(1) = PropertyValue(i64{110}); return ErrorCode::SUCCESS;
        }) == ErrorCode::SUCCESS && calls == 1, "真实迁移只转换已有字段与当前版本");
    const auto migrated = candidate.ExportCheckpoint();
    Require(owner->CommitCandidateIfUnchanged(boundary, candidate, nullptr, &migrated) == ErrorCode::SUCCESS &&
        owner->ExportCheckpoint() == migrated, "正式采用真实迁移候选");
    Require(migrated.revision == old_cp.revision && migrated.time == old_cp.time &&
        migrated.events == old_cp.events && migrated.events.back().origin.definition_version == 2 &&
        migrated.events.back().origin.time_domain_version == 3, "无新发布的当前版本与末历史版本分别保持");
    Require(owner->RestoreCheckpoint(migrated) == ErrorCode::SUCCESS, "同边界合法恢复保持owner身份");
    WorldForkSeed current_seed;
    Require(owner->CaptureForkSeed(&current_seed) == ErrorCode::SUCCESS, "迁移后捕获当前版本边界");
    std::unique_ptr<WorldRuntime> old_child, current_child;
    Require(owner->CloneForBranch(kB, old_seed, &old_child) == ErrorCode::SUCCESS &&
        owner->CloneForBranch(kC, current_seed, &current_child) == ErrorCode::SUCCESS,
        "迁移及恢复保留tag 旧新版seed均可真实分叉");
    const auto old_branch = old_child->ExportCheckpoint(), new_branch = current_child->ExportCheckpoint();
    CheckForkPreserved(old_cp, old_branch, kB); CheckForkPreserved(migrated, new_branch, kC);
    Require(old_branch.definition_version == 2 && old_branch.time_domain_version == 3 &&
        old_child->ReadField({2}, 1) == PropertyValue(i64{10}) && new_branch.definition_version == 3 &&
        new_branch.time_domain_version == 4 && current_child->ReadField({2}, 1) == PropertyValue(i64{110}),
        "旧字段版本和新字段版本互不混入");
    Require(new_branch.branch.Get()->forks.back().definition_version == 3 &&
        new_branch.branch.Get()->forks.back().anchor.definition_version == 2 &&
        new_branch.branch.Get()->forks.back().time_domain_version == 4 &&
        new_branch.branch.Get()->forks.back().anchor.time_domain_version == 3,
        "新出生安装版本与末历史锚版本合法分离");
    const auto old_result = old_child->SubmitAction(Request(*old_child, 60, 180));
    const auto new_result = current_child->SubmitAction(Request(*current_child, 60, 180));
    Require(old_result.Succeeded() && new_result.Succeeded() && old_child->ReadField({2}, 1) == PropertyValue(i64{12}) &&
        current_child->ReadField({2}, 1) == PropertyValue(i64{115}) &&
        old_result.origin.definition_version == 2 && new_result.origin.definition_version == 3 &&
        old_child->GetAction(old_result.action_id)->rule_source == Source(1) &&
        current_child->GetAction(new_result.action_id)->rule_source == Source(2), "分叉后真实执行对应历史版本绑定");
    Require(*old_seed.View() == old_cp && *current_seed.View() == migrated && owner->ExportCheckpoint() == migrated,
        "全部捕获与正式父边界保持");
    Validate(*old_child); Validate(*current_child);
}
void TestMaximumChain() {
    stage = "64-65-runtime-chain";
    auto current = std::make_unique<WorldRuntime>(kA, kDomain, 17, 2, 3, Options());
    for (u64 index = 1; index <= 64; ++index) {
        const auto before = current->ExportCheckpoint(); std::unique_ptr<WorldRuntime> child;
        const WorldAddress address{kA.world_id, 100 + index};
        Require(current->CloneForBranch(address, &child) == ErrorCode::SUCCESS, "合法64边逐次真实分叉");
        CheckForkPreserved(before, child->ExportCheckpoint(), address);
        Require(current->ExportCheckpoint() == before && child->ExportCheckpoint().events.empty() &&
            child->ExportCheckpoint().branch.Get()->forks.size() == index, "空等值分叉不发布事件");
        current.swap(child);
    }
    const auto maximum = current->ExportCheckpoint(); Validate(*current);
    auto preserved = Initial(); MakeFact(*preserved); const auto saved_pointer = preserved.get();
    const auto saved_cp = preserved->ExportCheckpoint(); auto output = saved_cp;
    Require(current->CloneForBranch({kA.world_id, 999}, &preserved) != ErrorCode::SUCCESS &&
        preserved.get() == saved_pointer && preserved->ExportCheckpoint() == saved_cp &&
        current->ExportCheckpoint() == maximum, "第65边拒绝保护非空实例与四游标");
    Require(current->ExportCheckpointForBranch({kA.world_id, 999}, &output) != ErrorCode::SUCCESS &&
        output == saved_cp && current->ExportCheckpoint() == maximum, "第65边导出保护非空旧检查点");
}
WorldRuntimeInstallation Installation(const WorldCheckpoint& checkpoint) {
    WorldRuntimeInstallation result;
    result.address = checkpoint.address; result.time_domain = checkpoint.time_domain;
    result.definition_version = checkpoint.definition_version; result.time_domain_version = checkpoint.time_domain_version;
    result.profile = checkpoint.profile; result.relations = checkpoint.relations.Get()->options;
    result.rules.emplace(31, LongRule()); return result;
}
void TestInstalledRestoration() {
    stage = "actual-installation-factory";
    auto a = Initial(); const auto start = PrepareNonempty(*a); WorldCheckpoint branch;
    Require(a->ExportCheckpointForBranch(kB, &branch) == ErrorCode::SUCCESS, "准备非空活动子检查点");
    const auto source = a->ExportCheckpoint(); const auto installation = Installation(branch);
    auto output = Initial(); MakeFact(*output); const auto old_pointer = output.get();
    const auto old_cp = output->ExportCheckpoint();
    for (unsigned index = 0; index < 12; ++index) {
        auto bad = installation;
        switch (index) {
            case 0: bad.address = kC; break;
            case 1: ++bad.time_domain; break;
            case 2: ++bad.definition_version; break;
            case 3: ++bad.time_domain_version; break;
            case 4: bad.profile = WorldRuntimeProfile::SCALAR; break;
            case 5: bad.relations.reset(); break;
            case 6: ++bad.relations->limits.source.content_fingerprint; break;
            case 7: bad.rules.clear(); break;
            case 8: bad.rules.at(31).source = Source(2); break;
            case 9: bad.rules.at(31).source.id += "changed"; break;
            case 10: ++bad.rules.at(31).source.content_fingerprint; break;
            case 11: bad.rules.at(31).evaluator = {}; break;
        }
        Require(WorldRuntime::CreateFromCheckpoint(branch, bad, &output) != ErrorCode::SUCCESS &&
            output.get() == old_pointer && output->ExportCheckpoint() == old_cp && a->ExportCheckpoint() == source,
            "实际安装不匹配或缺实现拒绝保护非空旧实例");
    }
    auto invalid = branch; invalid.entities.at({2}).born = {};
    Require(WorldRuntime::CreateFromCheckpoint(invalid, installation, &output) != ErrorCode::SUCCESS &&
        output.get() == old_pointer && output->ExportCheckpoint() == old_cp, "缺正式出生来源不可新实例导入");
    Require(WorldRuntime::CreateFromCheckpoint(branch, installation, nullptr) != ErrorCode::SUCCESS,
        "工厂缺输出明确拒绝");
    Require(WorldRuntime::CreateFromCheckpoint(branch, installation, &output) == ErrorCode::SUCCESS &&
        output.get() != old_pointer && output->ExportCheckpoint() == branch, "确切实际安装共同交付非空恢复结果");
    const auto running = output->AdvanceLongAction(start.action_id, ActionState::RUNNING, 6, 132);
    const auto completed = output->AdvanceLongAction(start.action_id, ActionState::COMPLETED, 7, 133);
    Require(running.Succeeded() && running.relation_effect_count == 1 && completed.Succeeded() &&
        output->ReadField({2}, 1) == PropertyValue(i64{7}) && output->ExportCheckpoint().active_actions.empty(),
        "工厂恢复真实绑定可继续执行并消费预约");
    Require(output->ResolveActionIdentity(start.action_id) == IssuedActionIdentity{kA, start.action_id} &&
        output->ResolveRelationIdentity({4}) == IssuedRelationIdentity{kB, 4} && a->ExportCheckpoint() == source,
        "独立恢复发行映射正确且保护原owner");
    WorldForkSeed source_seed; Require(a->CaptureForkSeed(&source_seed) == ErrorCode::SUCCESS, "捕获原owner种子");
    auto old_output = branch;
    Require(output->ExportCheckpointForBranch(kC, source_seed, &old_output) != ErrorCode::SUCCESS && old_output == branch,
        "独立安装实例不能继承源owner捕获权限");
    Validate(*output);
}
void TestScalarAndOldOrigins() {
    stage = "scalar-and-old-origin-guards";
    WorldRuntime scalar(kA);
    Require(scalar.CreateEntity({1}, {{1, PropertyValue(i64{7})}}).Succeeded(), "标量真实实体创建");
    const auto before = scalar.ExportCheckpoint(); WorldForkSeed seed;
    Require(scalar.CaptureForkSeed(&seed) != ErrorCode::SUCCESS && !seed.IsPresent(), "标量没有关系历史seed");
    Require(!scalar.ResolveEntityIdentity({1}) && !scalar.ResolveActionIdentity(1) && !scalar.ResolveEventIdentity(1) &&
        !scalar.ResolveRelationIdentity({1}) && !scalar.GetEntity(IssuedEntityIdentity{kA, 1}) &&
        scalar.GetRelation(IssuedRelationIdentity{kA, 1}, 0).status == RelationQueryStatus::UNSUPPORTED,
        "标量不伪造关系发行来源");
    std::unique_ptr<WorldRuntime> branch;
    Require(scalar.CloneForBranch(kB, &branch) == ErrorCode::SUCCESS && branch->GetAddress() == kB &&
        branch->ReadField({1}, 1) == PropertyValue(i64{7}) && scalar.ExportCheckpoint() == before,
        "原标量分叉兼容保留字段");
    auto relation = Initial(); MakeFact(*relation); auto v0 = relation->ExportCheckpoint();
    v0.branch.Get()->proof_version = 0;
    Require(WorldRuntime::CheckCheckpoint(v0) != ErrorCode::SUCCESS, "旧来源版本不能普通导入");
    const auto relation_before = relation->ExportCheckpoint(); unsigned migration_calls = 0;
    Require(relation->RestoreCheckpoint(v0) != ErrorCode::SUCCESS && relation->ExportCheckpoint() == relation_before,
        "旧来源普通恢复保护正式非空世界");
    Require(relation->RestoreCheckpointWithMigration(v0,
        [&migration_calls](const WorldCheckpoint& source, WorldCheckpoint* output, std::string*) {
            ++migration_calls; *output = source; return ErrorCode::SUCCESS;
        }) != ErrorCode::SUCCESS && migration_calls == 0 && relation->ExportCheckpoint() == relation_before,
        "旧来源迁移在回调前拒绝且保留正式世界");
    auto installed_output = Initial(); MakeFact(*installed_output);
    const auto installed_pointer = installed_output.get(); const auto installed_before = installed_output->ExportCheckpoint();
    Require(WorldRuntime::CreateFromCheckpoint(v0, Installation(v0), &installed_output) != ErrorCode::SUCCESS &&
        installed_output.get() == installed_pointer && installed_output->ExportCheckpoint() == installed_before,
        "旧来源独立安装拒绝保护非空旧输出");
    auto hidden = before; hidden.entities.at({1}).born = relation->ExportCheckpoint().entities.at({1}).born;
    Require(!WorldRuntime::IsScalarCheckpointRepresentation(hidden) &&
        scalar.RestoreCheckpoint(hidden) != ErrorCode::SUCCESS && scalar.ExportCheckpoint() == before,
        "标量隐藏出生来源提前拒绝");
}
}

int main() {
    TestEmptyWorldTimePublication(); TestAncestorContinuation(); TestSiblingIdentities(); TestHistoricalSeeds(); TestOwnerAddressReuse();
    TestSeedsAcrossVersionMigration(); TestMaximumChain(); TestInstalledRestoration(); TestScalarAndOldOrigins();
    std::printf("PASS world_branch_runtime checks=%u\n", checks);
}
