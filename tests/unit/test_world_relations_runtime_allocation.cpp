// 真实关系运行时：量成功路径后对每个 new 点注入一次失败，诊断和重试均在关闭注入后进行。
#include <worldloom/kernel/world_temporal_evolution.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <string_view>
#include <type_traits>

namespace {
thread_local bool armed = false, injected = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "none";
std::size_t offset = 0, checks = 0;
bool core_completed = false, measure_only = false, single = false;
bool core_adopted = false;
std::size_t selected = 0;
std::string_view requested_mode = "all";
void Disarm() noexcept { armed = false; }
void Arm(std::size_t point) noexcept {
    remaining = point; calls = 0; injected = false; core_completed = false; core_adopted = false; armed = true;
}
}
void* operator new(std::size_t size) {
    if (armed) {
        ++calls;
        if (remaining == 0) { armed = false; injected = true; throw std::bad_alloc(); }
        --remaining;
    }
    if (void* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

namespace {
using namespace worldloom::kernel;
constexpr WorldAddress kAddress{750, 1};
constexpr std::size_t kTextSize = 240;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();

void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) {
        Disarm();
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d core_completed=%d reason=%s\n",
            stage, mode, offset, injected, core_completed, reason);
        std::exit(1);
    }
}
std::string Text(char value) { return std::string(kTextSize, value); }
RuleImplementationSource Source(RuleId id, u64 version = 1) {
    return {Text(static_cast<char>('a' + id)), version, 9000 + id * 10 + version};
}
RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {Text('o'), 3, 9101};
    for (const auto key : {RelationTypeKey{100, 1}, RelationTypeKey{200, 2}}) {
        RelationTypeDefinition type;
        type.key = key; type.meaning = Text(key.type_id == 100 ? 't' : 'u');
        type.source = {Text(key.type_id == 100 ? 'v' : 'w'), key.version, 9100 + key.type_id};
        type.roles = {{1, Text('i'), 1, 1, true}, {2, Text('h'), 1, 1, false}, {3, Text('j'), 2, 2, false}};
        type.attributes = {{31, {31, PropertyValueKind::TEXT, true, Text('a'), Text('b')}}};
        options.types.emplace(key, type);
    }
    return options;
}
RelationFactSpec Spec(u64 object, u64 holder, WorldTime begin, RelationTypeKey type = {100, 1}) {
    RelationFactSpec spec;
    spec.type = type; spec.endpoints = {{1, {object}}, {2, {holder}}, {3, {3}}, {3, {6}}};
    spec.attributes = {{31, PropertyValue(Text('f'))}}; spec.begin = begin;
    return spec;
}
RelationEffect Create(const RelationFactSpec& spec) { return {RelationEffectKind::CREATE, {}, spec}; }
RelationEffect Close(u64 id) { return {RelationEffectKind::CLOSE, {id}, {}}; }
ActionRequest Request(RuleId rule, u64 key, WorldTime time, char parameters) {
    return {.address = kAddress, .actor = {2}, .target = {rule == 13 ? u64{5} : u64{1}},
        .rule_id = rule, .request_id = key, .at_time = time, .parameters = Text(parameters)};
}
bool ViewIsValid(const ActionSnapshot& view) {
    if (view.address != kAddress || view.profile != WorldRuntimeProfile::RELATIONS || !view.relations.IsPresent() ||
        view.request.actor != PersistentIdentity{2} || view.request.parameters.size() != kTextSize) return false;
    for (u64 id = 1; id <= 6; ++id) {
        const auto found = view.entities.find({id});
        if (found == view.entities.end() || !found->second.fields.contains(1) || !found->second.fields.contains(2) ||
            found->second.fields.at(1).Kind() != PropertyValueKind::SIGNED_INTEGER) return false;
    }
    return true;
}
ActionEvaluation Evaluate(const ActionSnapshot& view) {
    ActionEvaluation result;
    if (!ViewIsValid(view)) { result.state = ActionState::REJECTED; result.reason = Text('e'); return result; }
    const auto& facts = view.relations.Get()->facts;
    result.state = ActionState::COMPLETED;
    switch (view.request.rule_id) {
        case 11:
            if (!facts.empty() || view.request.parameters.front() != 's') break;
            result.relation_effects = {Create(Spec(1, 2, view.time))}; result.reason = Text('s'); return result;
        case 12:
            if (!facts.contains({1}) || facts.at({1}).closed || view.request.parameters.front() != 't') break;
            result.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
            result.relation_effects = {Close(1), Create(Spec(1, 4, view.time))}; result.reason = Text('t'); return result;
        case 13:
            if (view.request.target != PersistentIdentity{5} || view.request.parameters.front() != 'l') break;
            result.state = view.request.requested_state; result.reason = Text('l');
            result.resulting_time = view.time;
            if (result.state == ActionState::PREPARED && !facts.contains({3})) {
                result.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
                result.mutations = {{{2}, 2, MutationOp::SET, PropertyValue(Text('p'))}};
                result.relation_effects = {Create(Spec(5, 2, view.time, {200, 2}))}; return result;
            }
            if (!facts.contains({3}) || facts.at({3}).closed) break;
            if (result.state == ActionState::RUNNING && !facts.contains({4})) {
                result.mutations = {{{5}, 1, MutationOp::ADD, PropertyValue(i64{2})}};
                result.relation_effects = {Create(Spec(4, 2, view.time))}; return result;
            }
            if (result.state == ActionState::WAITING && facts.contains({4}) && !facts.at({4}).closed) {
                result.mutations = {{{5}, 1, MutationOp::ADD, PropertyValue(i64{1})}}; return result;
            }
            if (result.state == ActionState::COMPLETED || result.state == ActionState::CANCELLED) {
                result.relation_effects = {Close(3)};
                if (facts.contains({4}) && !facts.at({4}).closed) result.relation_effects.push_back(Close(4));
                if (result.state == ActionState::COMPLETED)
                    result.mutations = {{{5}, 1, MutationOp::ADD, PropertyValue(i64{4})}};
                else result.mutations = {{{2}, 2, MutationOp::SET, PropertyValue(Text('c'))}};
                return result;
            }
            break;
        case 14:
            if (!facts.contains({2}) || facts.at({2}).closed || !facts.contains({3}) || facts.at({3}).closed ||
                facts.contains({4})) break;
            if (view.request.parameters.front() == 'v' || view.request.parameters.front() == 'y') {
                result.reason = Text(view.request.parameters.front()); return result;
            }
            if (view.request.parameters.front() != 'm') break;
            result.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}};
            result.relation_effects = {Close(2), Create(Spec(1, 5, 20))}; result.reason = Text('m'); return result;
        case 15:
            if (!facts.contains({2}) || facts.at({2}).closed || view.request.parameters.front() != 'd') break;
            result.mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{1})}};
            result.relation_effects = {Close(2)}; result.reason = Text('d'); return result;
        case 16:
            if (view.request.parameters.front() != 'z') break;
            result.mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(i64{1})}};
            result.reason = Text('z'); return result;
        default: break;
    }
    result.state = ActionState::REJECTED; result.mutations.clear(); result.reservation_mutations.clear();
    result.relation_effects.clear(); result.resulting_time.reset(); result.reason = Text('e'); return result;
}
ActionEvaluation Companion(const ActionSnapshot& view) {
    ActionEvaluation result; result.state = ActionState::REJECTED;
    if (!ViewIsValid(view) || view.request.rule_id != 14 || view.relations.Get()->facts.contains({4})) return result;
    result.state = ActionState::COMPLETED; result.reason = Text('c');
    if (view.request.parameters.front() == 'v' || view.request.parameters.front() == 'y') return result;
    result.mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(i64{2})}};
    result.relation_effects = {Create(Spec(4, 2, 6))}; return result;
}
ActionEvaluation Reaction(const ActionSnapshot& view) {
    ActionEvaluation result; result.state = ActionState::REJECTED;
    if (!ViewIsValid(view) || view.request.rule_id != 14 || !view.relations.Get()->facts.contains({3})) return result;
    result.state = ActionState::COMPLETED;
    if (view.request.parameters.front() == 'v') {
        if (view.time < 6) { result.resulting_time = 6; result.reason = Text('r'); }
        return result;
    }
    if (view.request.parameters.front() == 'y') {
        if (view.relations.Get()->facts.contains({2}) && !view.relations.Get()->facts.at({2}).closed) {
            result.relation_effects = {Close(2)}; result.reason = Text('r');
        }
        return result;
    }
    if (!view.relations.Get()->facts.at({3}).closed && view.time < 6) {
        result.mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(i64{1})}};
        result.relation_effects = {Close(3)}; result.resulting_time = 6; result.reason = Text('r');
    }
    return result;
}
void Bind(WorldRuntime& world) {
    for (RuleId id = 11; id <= 16; ++id) {
        RuleDefinition rule; rule.evaluator = Evaluate; rule.source = Source(id);
        if (id == 14) {
            rule.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
            rule.companions.push_back(Companion); rule.reactions.push_back(Reaction);
        }
        Require(world.RegisterRuleSet(id, rule) == ErrorCode::SUCCESS, "注册真实来源及规则");
    }
}

// 字面效果建立独立黄金；不调用生产 Prepare/Restore 或回调来推算预期世界。
struct Publication {
    ActionState state = ActionState::COMPLETED;
    WorldTime time = 0;
    std::string reason;
    std::vector<StateMutation> mutations, reservations;
    std::vector<RelationEffect> relations;
    std::vector<RelationContribution> contributions;
    u32 rounds = 0, derived = 0;
};
PublicationOrigin ExpectedOrigin(const WorldCheckpoint& expected, WorldEventKind kind,
    PersistentIdentity entity = {}, ActionId action = 0, RuleId rule = 0) {
    return {expected.address, expected.next_event_id, expected.revision, expected.time, kind,
        entity, action, rule, expected.time_domain, expected.definition_version, expected.time_domain_version};
}
ActionReceipt Publish(WorldCheckpoint& expected, ActionRequest request, RequestKind kind, const Publication& input) {
    const ActionId id = kind == RequestKind::ADVANCE_LONG_ACTION ? request.action_id : expected.next_action_id++;
    ActionRequest key = request;
    if (kind == RequestKind::ADVANCE_LONG_ACTION) {
        key = {}; key.action_id = id; key.request_id = request.request_id;
        key.requested_state = request.requested_state; key.at_time = request.at_time;
    }
    if (kind != RequestKind::SUBMIT_ACTION) { request.action_id = id; request.requested_state = input.state; }
    const auto source = Source(request.rule_id);
    auto mutations = input.mutations;
    if (kind == RequestKind::START_LONG_ACTION)
        mutations.insert(mutations.end(), input.reservations.begin(), input.reservations.end());
    if (kind == RequestKind::ADVANCE_LONG_ACTION && input.state == ActionState::CANCELLED)
        mutations.push_back({{2}, 1, MutationOp::ADD, PropertyValue(i64{3})});
    for (const auto& mutation : mutations) {
        auto& value = expected.entities.at(mutation.entity).fields.at(mutation.field_id);
        if (mutation.operation == MutationOp::SET) value = mutation.value;
        else value = PropertyValue(std::get<i64>(value.StorageValue()) + std::get<i64>(mutation.value.StorageValue()));
    }
    ++expected.revision; expected.time = input.time;
    const auto origin = ExpectedOrigin(expected, WorldEventKind::ACTION_COMMITTED, {}, id, request.rule_id);
    const RelationSettlement settlement{kAddress, expected.revision, input.time, id, request.rule_id};
    std::vector<RelationChange> changes;
    for (const auto& effect : input.relations) {
        if (effect.kind == RelationEffectKind::CLOSE) {
            expected.relations.Get()->facts.at(effect.identity).closed = settlement;
            changes.push_back({RelationEffectKind::CLOSE, effect.identity});
        } else {
            const RelationIdentity identity{expected.relations.Get()->next_relation_id++};
            expected.relations.Get()->facts.emplace(identity, RelationFact{effect.spec, settlement, std::nullopt});
            changes.push_back({RelationEffectKind::CREATE, identity});
        }
    }
    const u32 relation_count = static_cast<u32>(input.relations.size());
    const bool applied = !mutations.empty() || relation_count != 0;
    ActionPhaseRecord phase{.state = input.state, .revision = expected.revision, .time = input.time,
        .effects_applied = applied, .reason = input.reason, .reaction_rounds = input.rounds,
        .derived_event_count = input.derived, .rule_source = source, .relation_effect_count = relation_count,
        .relation_changes = changes, .relation_contributions = input.contributions, .origin = origin};
    auto phases = kind == RequestKind::ADVANCE_LONG_ACTION ? expected.actions.at(id).phases : std::vector<ActionPhaseRecord>{};
    phases.push_back(phase);
    expected.actions[id] = {.action_id = id, .request = request, .state = input.state,
        .revision = expected.revision, .time = input.time, .effects_applied = applied, .reason = input.reason,
        .reaction_rounds = input.rounds, .derived_event_count = input.derived, .phases = phases,
        .rule_source = source, .relation_effect_count = relation_count, .relation_changes = changes,
        .relation_contributions = input.contributions, .origin = origin};
    if (kind == RequestKind::START_LONG_ACTION) expected.active_actions[id] = {.action_id = id,
        .request = request, .state = input.state, .started_revision = expected.revision, .started_time = input.time,
        .reservations = input.reservations, .rule_source = source, .start_origin = origin};
    else if (kind == RequestKind::ADVANCE_LONG_ACTION) {
        if (input.state == ActionState::COMPLETED || input.state == ActionState::CANCELLED) expected.active_actions.erase(id);
        else { expected.active_actions.at(id).request = request; expected.active_actions.at(id).state = input.state; }
    }
    expected.events.push_back({expected.next_event_id++, WorldEventKind::ACTION_COMMITTED, kAddress,
        expected.revision, input.time, id, request.rule_id, static_cast<u32>(mutations.size()),
        input.rounds, input.derived, relation_count, origin});
    ActionReceipt receipt{.action_id = id, .revision = expected.revision, .time = input.time, .state = input.state,
        .effects_applied = applied, .reason = input.reason, .reaction_rounds = input.rounds,
        .derived_event_count = input.derived, .rule_source = source, .relation_effect_count = relation_count,
        .relation_changes = changes, .relation_contributions = input.contributions, .origin = origin};
    if (key.request_id) expected.receipts.emplace(key.request_id, CachedRequestReceipt{kind, key, receipt});
    return receipt;
}
Publication SeedPlan() { return {.time = 0, .reason = Text('s'), .relations = {Create(Spec(1, 2, 0))},
    .contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}}}; }
Publication TransferPlan() { return {.time = 2, .reason = Text('t'),
    .mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}},
    .relations = {Close(1), Create(Spec(1, 4, 2))}, .contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 2}}}; }
Publication LongPlan(ActionState state, WorldTime time, bool has_fourth = true) {
    Publication plan; plan.state = state; plan.time = time; plan.reason = Text('l');
    if (state == ActionState::PREPARED) {
        plan.mutations = {{{2}, 2, MutationOp::SET, PropertyValue(Text('p'))}};
        plan.reservations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        plan.relations = {Create(Spec(5, 2, time, {200, 2}))};
    } else if (state == ActionState::RUNNING) {
        plan.mutations = {{{5}, 1, MutationOp::ADD, PropertyValue(i64{2})}};
        plan.relations = {Create(Spec(4, 2, time))};
    } else if (state == ActionState::WAITING) plan.mutations = {{{5}, 1, MutationOp::ADD, PropertyValue(i64{1})}};
    else {
        plan.relations = {Close(3)}; if (has_fourth) plan.relations.push_back(Close(4));
        if (state == ActionState::COMPLETED) plan.mutations = {{{5}, 1, MutationOp::ADD, PropertyValue(i64{4})}};
        else plan.mutations = {{{2}, 2, MutationOp::SET, PropertyValue(Text('c'))}};
    }
    if (!plan.relations.empty()) plan.contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0,
        static_cast<u32>(plan.relations.size())}};
    return plan;
}
Publication MixedPlan() { return {.time = 6, .reason = Text('m') + "；" + Text('c') + "；" + Text('r'),
    .mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-1})}, {{1}, 1, MutationOp::ADD, PropertyValue(i64{2})},
        {{1}, 1, MutationOp::ADD, PropertyValue(i64{1})}},
    .relations = {Close(2), Create(Spec(1, 5, 20)), Create(Spec(4, 2, 6)), Close(3)},
    .contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 2}, {RelationEvaluatorRole::COMPANION, 0, 0, 2, 1},
        {RelationEvaluatorRole::REACTION, 0, 1, 3, 1}}, .rounds = 1, .derived = 2}; }
Publication CandidatePlan() { return {.time = 20, .reason = Text('d'),
    .mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{1})}}, .relations = {Close(2)},
    .contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}}}; }
ActionRequest PhaseRequest(const WorldCheckpoint& before, ActionState state, WorldTime time, u64 key) {
    auto request = before.active_actions.at(3).request;
    request.requested_state = state; request.at_time = time; request.request_id = key; return request;
}
void ExpectedTime(WorldCheckpoint& expected, WorldTime time) {
    ++expected.revision; expected.time = time;
    const auto origin = ExpectedOrigin(expected, WorldEventKind::TIME_ADVANCED);
    expected.events.push_back({.event_id = expected.next_event_id++, .kind = WorldEventKind::TIME_ADVANCED,
        .address = kAddress, .revision = expected.revision, .time = time, .origin = origin});
}
WorldCheckpoint ExpectedBase(bool started = true) {
    WorldCheckpoint expected; expected.schema_version = 3; expected.address = kAddress; expected.time_domain = 4;
    expected.definition_version = 2; expected.time_domain_version = 3; expected.profile = WorldRuntimeProfile::RELATIONS;
    RelationState relations; relations.options = Options(); expected.relations = RelationSection(relations);
    BranchOriginState branch; branch.root_address = kAddress; expected.branch = BranchOriginSection(branch);
    for (u64 id = 1; id <= 6; ++id) {
        ++expected.revision; expected.next_identity = id + 1;
        const auto origin = ExpectedOrigin(expected, WorldEventKind::ENTITY_CREATED, {id});
        expected.entities.emplace(PersistentIdentity{id}, EntityState{{id},
            {{1, PropertyValue(i64{10})}, {2, PropertyValue(Text('e'))}}, origin});
        expected.events.push_back({.event_id = expected.next_event_id++, .kind = WorldEventKind::ENTITY_CREATED,
            .address = kAddress, .revision = expected.revision, .time = 0, .origin = origin, .entity_identity = {id}});
    }
    (void)Publish(expected, Request(11, 1001, 0, 's'), RequestKind::SUBMIT_ACTION, SeedPlan());
    (void)Publish(expected, Request(12, 1002, 2, 't'), RequestKind::SUBMIT_ACTION, TransferPlan());
    if (started) {
        auto request = Request(13, 1003, 3, 'l'); request.requested_state = ActionState::PREPARED;
        (void)Publish(expected, request, RequestKind::START_LONG_ACTION, LongPlan(ActionState::PREPARED, 3));
    }
    return expected;
}
void SameBoundary(const WorldCheckpoint& actual, const WorldCheckpoint& expected) {
    Require(actual.profile == expected.profile && actual.schema_version == expected.schema_version &&
        actual.address == expected.address && actual.time_domain == expected.time_domain &&
        actual.definition_version == expected.definition_version && actual.time_domain_version == expected.time_domain_version,
        "profile/schema/地址和版本完整");
    Require(actual.relations.IsPresent() && expected.relations.IsPresent(), "关系配置presence保留");
    Require(actual.branch.IsPresent() && actual.branch == expected.branch, "分支出生链及证明版本完整");
    const auto& left = *actual.relations.Get(); const auto& right = *expected.relations.Get();
    Require(left.options == right.options && left.next_relation_id == right.next_relation_id && left.facts.size() == right.facts.size(),
        "声明来源/全部配置和第四游标完整");
    for (const auto& [id, fact] : right.facts) {
        Require(left.facts.contains(id), "每个历史关系身份保留");
        const auto& observed = left.facts.at(id);
        Require(observed.spec.type == fact.spec.type && observed.spec.endpoints == fact.spec.endpoints &&
            observed.spec.attributes == fact.spec.attributes && observed.spec.begin == fact.spec.begin &&
            observed.spec.planned_end == fact.spec.planned_end && observed.created == fact.created && observed.closed == fact.closed,
            "角色/属性/有效区间及确切创建关闭来源完整");
        for (const auto* source : {&fact.created, fact.closed ? &*fact.closed : nullptr}) {
            if (!source) continue;
            const auto& record = actual.actions.at(source->action_id);
            bool phase_found = false, event_found = false;
            for (const auto& phase : record.phases) if (phase.revision == source->revision && phase.time == source->time) phase_found = true;
            for (const auto& event : actual.events) if (event.kind == WorldEventKind::ACTION_COMMITTED &&
                event.action_id == source->action_id && event.rule_id == source->rule_id &&
                event.revision == source->revision && event.time == source->time) event_found = true;
            Require(record.action_id == source->action_id && record.request.rule_id == source->rule_id && phase_found && event_found,
                "事实来源对应真实行动/确切阶段/采用事件");
        }
    }
    Require(actual.revision == expected.revision && actual.time == expected.time && actual.next_identity == expected.next_identity &&
        actual.next_action_id == expected.next_action_id && actual.next_event_id == expected.next_event_id, "时刻修订及另三身份游标完整");
    Require(actual.entities == expected.entities && actual.actions == expected.actions && actual.active_actions == expected.active_actions &&
        actual.receipts == expected.receipts && actual.events == expected.events, "实体/行动/phase/预约/cache/event所有拥有字段完整");
    Require(actual == expected, "完整检查点补充比较");
}
std::unique_ptr<WorldRuntime> Base(bool started = true, ActionState phase = ActionState::PREPARED) {
    auto world = std::make_unique<WorldRuntime>(kAddress, 4, 0, 2, 3, Options());
    Bind(*world);
    for (u64 id = 1; id <= 6; ++id)
        Require(world->CreateEntity({id}, {{1, PropertyValue(i64{10})}, {2, PropertyValue(Text('e'))}}).Succeeded(), "正式创建非空实体");
    Require(world->SubmitAction(Request(11, 1001, 0, 's')).Succeeded(), "正式行动建立R1");
    Require(world->SubmitAction(Request(12, 1002, 2, 't')).Succeeded(), "真实移交关闭R1创建R2");
    auto expected = ExpectedBase(started);
    if (started) Require(world->StartLongAction(Request(13, 1003, 3, 'l')).Succeeded(), "真实预约及Prepared创建R3");
    if (started && phase != ActionState::PREPARED) {
        Require(world->AdvanceLongAction(3, ActionState::RUNNING, 4, 1004).Succeeded(), "真实Running创建R4");
        (void)Publish(expected, PhaseRequest(expected, ActionState::RUNNING, 4, 1004),
            RequestKind::ADVANCE_LONG_ACTION, LongPlan(ActionState::RUNNING, 4));
        if (phase == ActionState::WAITING) {
            Require(world->AdvanceLongAction(3, ActionState::WAITING, 5, 1005).Succeeded(), "真实Waiting保留已采用关系");
            (void)Publish(expected, PhaseRequest(expected, ActionState::WAITING, 5, 1005),
                RequestKind::ADVANCE_LONG_ACTION, LongPlan(ActionState::WAITING, 5));
        }
    }
    SameBoundary(world->ExportCheckpoint(), expected); return world;
}

template<class Function> void ForOffsets(std::size_t count, Function function) {
    Require(count > 0 && (!single || selected <= count), "非空成功路径实测全部真实点");
    std::printf("measured stage=%s mode=%s allocations=%zu\n", stage, mode, count);
    if (measure_only) return;
    for (offset = single ? selected : 0; offset <= (single ? selected : count); ++offset) {
        function(); if (single || offset == count) break;
    }
    std::printf("PASS stage=%s mode=%s offsets=%zu sentinel=%d\n", stage, mode, single ? std::size_t{1} : count,
        !single || selected == count);
}
bool Same(const ActionEvaluation& left, const ActionEvaluation& right) {
    return left.state == right.state && left.mutations == right.mutations && left.reservation_mutations == right.reservation_mutations &&
        left.resulting_time == right.resulting_time && left.reason == right.reason && left.relation_effects == right.relation_effects;
}
bool Same(const RuleEvaluationTrace& left, const RuleEvaluationTrace& right) {
    return Same(left.evaluation, right.evaluation) && left.error_code == right.error_code && left.reason == right.reason &&
        left.reaction_rounds == right.reaction_rounds && left.derived_event_count == right.derived_event_count &&
        left.primary_mutation_count == right.primary_mutation_count &&
        left.rule_source == right.rule_source && left.relation_contributions == right.relation_contributions;
}
bool Same(const WorldAdoptionBoundary& left, const WorldAdoptionBoundary& right) {
    return left.checkpoint == right.checkpoint && left.binding_generation == right.binding_generation && left.owner == right.owner;
}
bool Same(const ActionSnapshot& left, const ActionSnapshot& right) {
    return static_cast<const WorldSnapshot&>(left) == static_cast<const WorldSnapshot&>(right) && left.request == right.request;
}
template<class Value> bool Same(const Value& left, const Value& right) { return left == right; }
template<class Value> Value Transfer(Value& source, std::string_view expression) {
    if (expression == "copy") return Value(static_cast<const Value&>(source));
    if (expression == "mutable_copy") return Value(source);
    if (expression == "rvalue") return Value(std::move(source));
    Value local(source); return local;
}
template<class Value> void ScanValue(const Value& original) {
    for (const char* expression : {"copy", "mutable_copy", "rvalue", "local_return"}) {
        if (requested_mode != "all" && requested_mode != expression) continue;
        mode = expression; Value measured_source(original);
        Arm(kMeasure); const auto measured = Transfer(measured_source, expression); Disarm();
        const auto count = calls;
        Require(Same(measured, original) && Same(measured_source, original), "成功owning交付保留完整来源和新字段");
        ForOffsets(count, [&] {
            Value source(original); bool success = false, threw = false;
            Arm(offset);
            try { const auto value = Transfer(source, expression); Disarm(); Require(Same(value, original), "交付目标全部字段"); success = true; }
            catch (const std::bad_alloc&) { Disarm(); threw = true; }
            catch (...) { Disarm(); Require(false, "owning交付只传播bad_alloc"); }
            Disarm(); Require(injected ? threw && !success : success && !threw, "每个真实拥有点异常可捕获");
            Require(Same(source, original), "失败/rvalue/local return完整保源");
            const auto retry = Transfer(source, expression);
            Require(Same(retry, original) && Same(source, original), "原拥有来源立即可重试");
        });
    }
    mode = "none";
}

ActionState InputPhase(std::string_view operation) {
    if (operation == "waiting" || operation == "complete") return ActionState::RUNNING;
    if (operation == "cancel") return ActionState::WAITING;
    return ActionState::PREPARED;
}
ActionReceipt ExpectedAction(WorldCheckpoint& expected, std::string_view operation) {
    if (operation == "submit") return Publish(expected, Request(14, 1014, 3, 'm'), RequestKind::SUBMIT_ACTION, MixedPlan());
    if (operation == "submit_time_only") {
        const Publication plan{.time = 6, .reason = Text('v') + "；" + Text('c') + "；" + Text('r'), .rounds = 1, .derived = 1};
        return Publish(expected, Request(14, 1017, 3, 'v'), RequestKind::SUBMIT_ACTION, plan);
    }
    if (operation == "submit_relation_only") {
        const Publication plan{.time = 3, .reason = Text('y') + "；" + Text('c') + "；" + Text('r'), .relations = {Close(2)},
            .contributions = {{RelationEvaluatorRole::REACTION, 0, 1, 0, 1}}, .rounds = 1, .derived = 1};
        return Publish(expected, Request(14, 1018, 3, 'y'), RequestKind::SUBMIT_ACTION, plan);
    }
    if (operation == "start") {
        auto request = Request(13, 1003, 3, 'l'); request.requested_state = ActionState::PREPARED;
        return Publish(expected, request, RequestKind::START_LONG_ACTION, LongPlan(ActionState::PREPARED, 3));
    }
    ActionState state = ActionState::RUNNING; WorldTime time = 4; u64 key = 1004;
    if (operation == "waiting") { state = ActionState::WAITING; time = 5; key = 1005; }
    if (operation == "complete") { state = ActionState::COMPLETED; time = 7; key = 1006; }
    if (operation == "cancel") { state = ActionState::CANCELLED; time = 7; key = 1007; }
    return Publish(expected, PhaseRequest(expected, state, time, key), RequestKind::ADVANCE_LONG_ACTION, LongPlan(state, time));
}
ActionRequest InvocationRequest(std::string_view operation) {
    if (operation == "submit") return Request(14, 1014, 3, 'm');
    if (operation == "submit_time_only") return Request(14, 1017, 3, 'v');
    if (operation == "submit_relation_only") return Request(14, 1018, 3, 'y');
    if (operation == "start") return Request(13, 1003, 3, 'l');
    return {};
}
ActionReceipt InvokeCore(WorldRuntime& world, std::string_view operation, const ActionRequest* input = nullptr) {
    // 明确分支避免同型条件表达式插入核心返回后的隐藏复制。
    if (input && operation.starts_with("submit")) return world.SubmitAction(*input);
    if (input && operation == "start") return world.StartLongAction(*input);
    if (operation == "submit") return world.SubmitAction(Request(14, 1014, 3, 'm'));
    if (operation == "submit_time_only") return world.SubmitAction(Request(14, 1017, 3, 'v'));
    if (operation == "submit_relation_only") return world.SubmitAction(Request(14, 1018, 3, 'y'));
    if (operation == "start") return world.StartLongAction(Request(13, 1003, 3, 'l'));
    if (operation == "running") return world.AdvanceLongAction(3, ActionState::RUNNING, 4, 1004);
    if (operation == "waiting") return world.AdvanceLongAction(3, ActionState::WAITING, 5, 1005);
    if (operation == "complete") return world.AdvanceLongAction(3, ActionState::COMPLETED, 7, 1006);
    return world.AdvanceLongAction(3, ActionState::CANCELLED, 7, 1007);
}
ActionReceipt Invoke(WorldRuntime& world, std::string_view operation, bool wrapper, const ActionRequest* input) {
    if (!wrapper) return InvokeCore(world, operation, input);
    const auto inner = InvokeCore(world, operation, input);
    core_completed = true; core_adopted = inner.Succeeded();
    // 这份额外 owning 副本属于宿主，抛出时核心可能已经采用；不能要求回滚。
    return ActionReceipt(inner);
}
void ScanAction(std::string_view name) {
    const bool wrapper = name.starts_with("forward_");
    const auto operation = wrapper ? name.substr(8) : name;
    auto measured_world = Base(operation != "start", InputPhase(operation));
    const auto before = measured_world->ExportCheckpoint(); auto expected = before;
    const auto expected_receipt = ExpectedAction(expected, operation);
    const auto measured_request = InvocationRequest(operation); const auto request_before = measured_request;
    Arm(kMeasure); const auto measured = Invoke(*measured_world, operation, wrapper, &measured_request); Disarm();
    const auto count = calls;
    if (measured != expected_receipt) std::fprintf(stderr,
        "receipt actual(code=%u,state=%u,id=%llu,rev=%llu,time=%lld,reason=%s,count=%u,rounds=%u,derived=%u) expected(code=%u,state=%u,id=%llu,rev=%llu,time=%lld,reason_bytes=%zu,count=%u,rounds=%u,derived=%u)\n",
        static_cast<unsigned>(measured.error_code), static_cast<unsigned>(measured.state), static_cast<unsigned long long>(measured.action_id),
        static_cast<unsigned long long>(measured.revision), static_cast<long long>(measured.time), measured.reason.c_str(),
        measured.relation_effect_count, measured.reaction_rounds, measured.derived_event_count,
        static_cast<unsigned>(expected_receipt.error_code), static_cast<unsigned>(expected_receipt.state), static_cast<unsigned long long>(expected_receipt.action_id),
        static_cast<unsigned long long>(expected_receipt.revision), static_cast<long long>(expected_receipt.time), expected_receipt.reason.size(),
        expected_receipt.relation_effect_count, expected_receipt.reaction_rounds, expected_receipt.derived_event_count);
    Require(measured == expected_receipt, "字面主/伴随/反应及阶段回执黄金");
    Require(measured_request == request_before, "成功保护同一拥有请求对象");
    SameBoundary(measured_world->ExportCheckpoint(), expected);
    std::size_t external_failures = 0;
    ForOffsets(count, [&] {
        auto world = Base(operation != "start", InputPhase(operation));
        const auto request = InvocationRequest(operation);
        bool success = false, threw = false; auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        Arm(offset);
        try {
            const auto result = Invoke(*world, operation, wrapper, &request); Disarm();
            core_completed = true; core_adopted = result.Succeeded(); success = result.Succeeded(); code = result.error_code;
            if (success) Require(result == expected_receipt, "正式返回完整新关系回执");
        } catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "核心拥有交付只允许bad_alloc或定义错误"); }
        Disarm();
        Require(injected ? !success && (threw || code != ErrorCode::SUCCESS) : success && !threw,
            "实际故障明确失败，末尾成功控制");
        if (injected && threw && core_adopted) { Require(wrapper && core_completed, "额外副本失败确实在核心正常返回后"); ++external_failures; }
        SameBoundary(world->ExportCheckpoint(), core_adopted ? expected : before);
        Require(request == request_before, "核心和宿主副本失败保同一拥有输入");
        const auto retry = InvokeCore(*world, operation, &request);
        Require(retry == expected_receipt, "原非零键立即重试取回完整结果");
        SameBoundary(world->ExportCheckpoint(), expected);
        Require(InvokeCore(*world, operation, &request) == expected_receipt && request == request_before, "原对象重复原键不再采用或消费输入");
        SameBoundary(world->ExportCheckpoint(), expected);
    });
    if (wrapper && !measure_only && !single) Require(external_failures != 0, "长reason实际覆盖核心后的宿主副本失败");
    std::printf("classification stage=%s external_copy_failures=%zu\n", stage, external_failures);
}

template<class Read, class Verify> void ScanRead(Read read, Verify verify) {
    auto measured_world = Base(); const auto before = measured_world->ExportCheckpoint();
    Arm(kMeasure); const auto measured = read(*measured_world); Disarm(); const auto count = calls;
    verify(measured, *measured_world); SameBoundary(measured_world->ExportCheckpoint(), before);
    ForOffsets(count, [&] {
        auto world = Base(); bool success = false, threw = false;
        Arm(offset);
        try { const auto value = read(*world); Disarm(); verify(value, *world); success = true; }
        catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "公开捕获/查询只传播bad_alloc"); }
        Disarm(); Require(injected ? threw && !success : success && !threw, "全部拥有返回失败可捕获");
        SameBoundary(world->ExportCheckpoint(), before);
        const auto retry = read(*world); verify(retry, *world); SameBoundary(world->ExportCheckpoint(), before);
    });
}
WorldSnapshot SnapshotExpected(const WorldCheckpoint& checkpoint) {
    return {.address = checkpoint.address, .time_domain = checkpoint.time_domain, .revision = checkpoint.revision,
        .time = checkpoint.time, .entities = checkpoint.entities, .profile = checkpoint.profile,
        .relations = checkpoint.relations, .branch = checkpoint.branch};
}
void ScanCapture(std::string_view name) {
    const auto expected = ExpectedBase();
    if (name == "snapshot") ScanRead([](const auto& world) { return world.Snapshot(); }, [&](const auto& value, const auto&) {
        Require(value == SnapshotExpected(expected), "快照完整字面关系和实体");
    });
    else if (name == "checkpoint") ScanRead([](const auto& world) { return world.ExportCheckpoint(); }, [&](const auto& value, const auto&) {
        SameBoundary(value, expected);
    });
    else if (name == "boundary") ScanRead([](const auto& world) { return world.CaptureAdoptionBoundary(); }, [&](const auto& value, const auto& world) {
        SameBoundary(value.checkpoint, expected);
        Require(value.owner == &world && value.binding_generation == 6 && world.MatchesAdoptionBoundary(value), "令牌包含实际实例及完整绑定代数");
    });
    else {
        const bool history = name == "query_history";
        ScanRead([history](const auto& world) { const auto view = world.Snapshot();
            return RelationModel::Query(*view.relations.Get(), history ? RelationIdentity{1} : RelationIdentity{2}, history ? 1 : 3);
        }, [&](const auto& value, const auto&) {
            const RelationIdentity identity{history ? u64{1} : u64{2}};
            Require(value.status == RelationQueryStatus::ACTIVE && value.identity == identity && value.fact &&
                *value.fact == expected.relations.Get()->facts.at(identity), "当前/历史查询拥有确切事实来源");
        });
    }
}
void ScanProfile() {
    const auto options = Options(); const auto original = options;
    Arm(kMeasure); WorldRuntime measured(kAddress, 4, 0, 2, 3, options); Disarm(); const auto count = calls;
    Require(measured.GetProfile() == WorldRuntimeProfile::RELATIONS && *measured.Snapshot().relations.Get() ==
        RelationState{.options = options}, "六参构造完整配置和空事实present");
    ForOffsets(count, [&] {
        bool success = false, threw = false;
        Arm(offset);
        try { WorldRuntime value(kAddress, 4, 0, 2, 3, options); Disarm();
            Require(value.GetProfile() == WorldRuntimeProfile::RELATIONS && value.Snapshot().relations.Get()->options == options, "有效构造独立拥有来源配置"); success = true;
        } catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "合法关系构造失败明确bad_alloc"); }
        Disarm(); Require(injected ? threw && !success : success && !threw, "真实构造点可捕获");
        Require(options == original, "构造失败保护原配置所有来源");
        WorldRuntime retry(kAddress, 4, 0, 2, 3, options);
        Require(retry.Snapshot().relations.Get()->options == original && options == original, "原配置立即重试完整");
    });
}
void SectionAndSwap() {
    static_assert(std::is_nothrow_default_constructible_v<RelationSection>);
    static_assert(noexcept(std::declval<RelationSection&>().Swap(std::declval<RelationSection&>())));
    const auto expected = ExpectedBase(); RelationSection present(expected.relations);
    Arm(0); RelationSection absent; Disarm(); Require(calls == 0 && !injected && !absent.IsPresent(), "canonical absence默认真实零分配");
    Arm(0); absent.Swap(present); Disarm();
    Require(calls == 0 && !injected && !present.IsPresent() && absent == expected.relations, "absent到present交换真实零分配");
    auto different = expected; different.relations.Get()->facts.at({2}).spec.attributes.at(31) = PropertyValue(Text('q'));
    RelationSection other(different.relations);
    Arm(0); absent.Swap(other); Disarm();
    Require(calls == 0 && !injected && absent == different.relations && other == expected.relations, "两非空section交换全事实零分配");
    Arm(0); absent = absent; Disarm();
    Require(calls == 0 && !injected && absent == different.relations, "允许的section自赋值别名零分配保完整值");
    auto first = expected; auto second = different;
    Arm(0); first.Swap(second); Disarm();
    Require(calls == 0 && !injected && first == different && second == expected, "检查点最终Swap含profile/section零分配");
    other.Get()->facts.clear(); Require(expected.relations.Get()->facts.size() == 3, "section深复制隔离源事实");
    std::printf("PASS stage=%s absent_allocations=0 swaps_allocations=0 deep_copy=1\n", stage);
}
void ScanSectionAssignment() {
    const auto expected = ExpectedBase(); RelationSection source(expected.relations);
    auto different = expected; different.relations.Get()->facts.at({2}).spec.attributes.at(31) = PropertyValue(Text('q'));
    const RelationSection old_value(different.relations); RelationSection measured_output(old_value);
    Arm(kMeasure); measured_output = source; Disarm(); const auto count = calls;
    Require(measured_output == source && source == expected.relations, "section赋值候选深复制成功控制");
    ForOffsets(count, [&] {
        RelationSection output(old_value); bool success = false, threw = false; Arm(offset);
        try { output = source; Disarm(); success = true; }
        catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "section拥有赋值仅传播bad_alloc"); }
        Disarm(); Require(injected ? threw && !success : success && !threw, "section赋值真实点失败可捕获");
        Require(output == (success ? source : old_value) && source == expected.relations, "失败保非空旧输出及完整来源");
        output = source; Require(output == source && source == expected.relations, "同一section立即完整重试");
        output.Get()->facts.clear(); Require(source.Get()->facts.size() == 3, "已交付赋值副本隔离源历史");
    });
}
void ScanEntityOrTime(bool entity) {
    auto measured_world = Base(); const auto before = measured_world->ExportCheckpoint(); auto expected = before;
    // Restore 的拥有复制使事件容量等于真实长度；下一次时间事件实际需要扩容，不能虚构分配点。
    if (!entity) Require(measured_world->RestoreCheckpoint(before) == ErrorCode::SUCCESS, "正式恢复形成真实事件扩容输入");
    const std::map<u32, PropertyValue> fields{{1, PropertyValue(i64{17})}, {2, PropertyValue(Text('n'))}};
    if (entity) {
        expected.next_identity = 8; ++expected.revision;
        const auto origin = ExpectedOrigin(expected, WorldEventKind::ENTITY_CREATED, {7});
        expected.entities.emplace(PersistentIdentity{7}, EntityState{{7}, fields, origin});
        expected.events.push_back({.event_id = expected.next_event_id++, .kind = WorldEventKind::ENTITY_CREATED,
            .address = kAddress, .revision = expected.revision, .time = 3, .origin = origin, .entity_identity = {7}});
    } else ExpectedTime(expected, 6);
    Revision revision = 777; bool success = false;
    Arm(kMeasure);
    if (entity) success = measured_world->CreateEntity({}, fields).Succeeded();
    else success = measured_world->AdvanceTime(6, &revision) == ErrorCode::SUCCESS;
    Disarm(); const auto count = calls; Require(success, "真实创建/推进成功控制"); SameBoundary(measured_world->ExportCheckpoint(), expected);
    ForOffsets(count, [&] {
        auto world = Base(); revision = 777; success = false; bool threw = false;
        if (!entity) Require(world->RestoreCheckpoint(before) == ErrorCode::SUCCESS, "同一正式事件容量输入");
        Arm(offset);
        try {
            if (entity) { const auto receipt = world->CreateEntity({}, fields); Disarm(); success = receipt.Succeeded();
                if (success) Require(receipt.identity == PersistentIdentity{7} && receipt.revision == expected.revision &&
                    receipt.origin == expected.entities.at({7}).born, "创建正确原游标及出生来源"); }
            else { success = world->AdvanceTime(6, &revision) == ErrorCode::SUCCESS; Disarm(); }
        } catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "创建/时间only定义错误或bad_alloc"); }
        Disarm(); Require(injected ? !success : success && !threw, "创建/时间真实故障不伪成功");
        if (!entity && !success) Require(revision == 777, "时间失败保护非空旧revision输出");
        SameBoundary(world->ExportCheckpoint(), success ? expected : before);
        if (!success) {
            if (entity) Require(world->CreateEntity({}, fields).Succeeded(), "原实体输入立即重试");
            else Require(world->AdvanceTime(6, &revision) == ErrorCode::SUCCESS && revision == expected.revision, "原时刻立即重试");
        }
        SameBoundary(world->ExportCheckpoint(), expected);
        if (entity) Require(world->CreateEntity({7}, fields).error_code == ErrorCode::ERR_WORLD_MUTATION_CONFLICT, "显式重复实体无幂等键依法拒绝");
        else Require(world->AdvanceTime(6, &revision) == ErrorCode::SUCCESS, "同时间确认不再增序列");
        SameBoundary(world->ExportCheckpoint(), expected);
    });
}

void CheckBinding(const WorldRuntime& world, const WorldCheckpoint& before, i64 amount, const RuleImplementationSource& source) {
    std::unique_ptr<WorldRuntime> verifier;
    Require(world.CloneForCheckpoint(before, &verifier) == ErrorCode::SUCCESS, "克隆实际规则绑定以区分旧新含义");
    const auto result = verifier->SubmitAction(Request(16, 1016, 3, 'z'));
    Require(result.Succeeded() && result.rule_source == source &&
        std::get<i64>(verifier->ReadField({1}, 1)->StorageValue()) == 10 + amount && result.reason == Text(amount == 1 ? 'z' : 'q'),
        "实际执行旧+1或新+5，不能仅比较来源标记");
}
void ScanRegistration() {
    RuleDefinition replacement; replacement.source = Source(16, 2);
    replacement.evaluator = [reason = Text('q')](const ActionSnapshot& view) {
        ActionEvaluation result; result.state = ActionState::REJECTED;
        if (!ViewIsValid(view) || view.request.rule_id != 16 || view.request.parameters.front() != 'z') return result;
        result.state = ActionState::COMPLETED; result.reason = reason;
        result.mutations = {{{1}, 1, MutationOp::ADD, PropertyValue(i64{5})}}; return result;
    };
    auto measured_world = Base(); const auto boundary = measured_world->CaptureAdoptionBoundary();
    Arm(kMeasure); const auto measured = measured_world->RegisterRuleSet(16, replacement); Disarm(); const auto count = calls;
    Require(measured == ErrorCode::SUCCESS && measured_world->CaptureAdoptionBoundary().binding_generation == 7, "真实替换绑定采用代数");
    CheckBinding(*measured_world, boundary.checkpoint, 5, replacement.source);
    ForOffsets(count, [&] {
        auto world = Base(); const auto old = world->CaptureAdoptionBoundary();
        bool success = false, threw = false; Arm(offset);
        try { success = world->RegisterRuleSet(16, replacement) == ErrorCode::SUCCESS; Disarm(); }
        catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "注册复制只允许bad_alloc"); }
        Disarm(); Require(injected ? !success && threw : success && !threw, "替换每点失败真实可捕获");
        SameBoundary(world->ExportCheckpoint(), old.checkpoint);
        if (!success) {
            Require(world->MatchesAdoptionBoundary(old), "失败保持实际旧绑定和代数");
            CheckBinding(*world, old.checkpoint, 1, Source(16));
            Require(world->RegisterRuleSet(16, replacement) == ErrorCode::SUCCESS, "同一替换立即重试");
        }
        Require(world->CaptureAdoptionBoundary().binding_generation == 7, "替换只增长一次绑定代数");
        CheckBinding(*world, old.checkpoint, 5, replacement.source);
        Require(replacement.source == Source(16, 2), "原声明输入未消费");
    });
}
void ScanCloneRestoreCas(std::string_view operation) {
    auto prefix = ExpectedBase(); ExpectedTime(prefix, 20);
    auto before = prefix;
    if (operation != "cas") ExpectedTime(before, 30);
    auto expected = before;
    const auto candidate_request = Request(15, 1015, 20, 'd');
    ActionReceipt candidate_receipt;
    if (operation == "cas") candidate_receipt = Publish(expected, candidate_request, RequestKind::SUBMIT_ACTION, CandidatePlan());
    auto measured_source = Base();
    Require(measured_source->AdvanceTime(20) == ErrorCode::SUCCESS, "来源正式发布公共时间前缀");
    if (operation != "cas") Require(measured_source->AdvanceTime(30) == ErrorCode::SUCCESS, "来源正式追加较新发布");
    SameBoundary(measured_source->ExportCheckpoint(), before);
    auto measured_target = Base(); Require(measured_target->AdvanceTime(20) == ErrorCode::SUCCESS, "非空旧目标保有完整真实公共前缀");
    const auto old_target = measured_target->ExportCheckpoint();
    const auto boundary = measured_source->CaptureAdoptionBoundary();
    const auto old_target_boundary = measured_target->CaptureAdoptionBoundary();
    const auto prior_target = measured_target.get();
    const auto old_input = ExpectedBase();
    Require(measured_source->CloneForCheckpoint(old_input, &measured_target) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        measured_target.get() == prior_target && measured_target->MatchesAdoptionBoundary(old_target_boundary) &&
        measured_source->MatchesAdoptionBoundary(boundary), "旧检查点不能借克隆回退来源或覆盖旧输出");
    Require(measured_target->RestoreCheckpoint(old_input) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        measured_target->MatchesAdoptionBoundary(old_target_boundary), "旧检查点恢复不能删除已知未来");
    SameBoundary(measured_target->ExportCheckpoint(), prefix);
    SameBoundary(measured_source->ExportCheckpoint(), before);
    if (operation == "cas") {
        Require(measured_source->CommitCandidateIfUnchanged(boundary, *measured_source) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            measured_source->MatchesAdoptionBoundary(boundary), "公开禁止source自身作为CAS候选，失败无副作用");
        auto stale_candidate = Base();
        const auto stale_boundary = stale_candidate->CaptureAdoptionBoundary();
        Require(measured_source->CommitCandidateIfUnchanged(boundary, *stale_candidate) == ErrorCode::ERR_WORLD_CHECKPOINT_VERSION &&
            measured_source->MatchesAdoptionBoundary(boundary) && stale_candidate->MatchesAdoptionBoundary(stale_boundary),
            "较旧真实候选不能回退正式时间与历史");
        Require(measured_source->CloneForCheckpoint(before, &measured_target) == ErrorCode::SUCCESS, "构建完整同地址CAS候选");
        Require(measured_target->SubmitAction(candidate_request) == candidate_receipt, "候选通过真实标量和关系混合行动追加较新发布");
        SameBoundary(measured_target->ExportCheckpoint(), expected);
    }
    auto measured = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
    Arm(kMeasure);
    if (operation == "clone") measured = measured_source->CloneForCheckpoint(before, &measured_target);
    else if (operation == "restore") measured = measured_target->RestoreCheckpoint(before);
    else measured = measured_source->CommitCandidateIfUnchanged(boundary, *measured_target);
    Disarm(); const auto count = calls; Require(measured == ErrorCode::SUCCESS, "完整关系候选入口成功控制");
    SameBoundary(measured_source->ExportCheckpoint(), operation == "cas" ? expected : before);
    SameBoundary(measured_target->ExportCheckpoint(), operation == "cas" ? expected : before);
    ForOffsets(count, [&] {
        auto source = Base(); Require(source->AdvanceTime(20) == ErrorCode::SUCCESS, "逐点来源正式发布相同公共前缀");
        if (operation != "cas") Require(source->AdvanceTime(30) == ErrorCode::SUCCESS, "逐点来源正式追加较新发布");
        const auto original = source->ExportCheckpoint(); const auto token = source->CaptureAdoptionBoundary();
        auto target = Base(); Require(target->AdvanceTime(20) == ErrorCode::SUCCESS, "逐点非空旧目标完整保留真实公共前缀");
        if (operation == "cas") {
            Require(source->CloneForCheckpoint(original, &target) == ErrorCode::SUCCESS, "同地址实际CAS候选");
            Require(target->SubmitAction(candidate_request) == candidate_receipt, "逐点候选真实标量和关系混合行动");
        }
        const auto prior = target.get(); const auto target_before = target->ExportCheckpoint();
        const auto target_boundary = target->CaptureAdoptionBoundary();
        bool success = false, threw = false; auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        Arm(offset);
        try {
            if (operation == "clone") code = source->CloneForCheckpoint(original, &target);
            else if (operation == "restore") code = target->RestoreCheckpoint(original);
            else code = source->CommitCandidateIfUnchanged(token, *target);
            Disarm(); success = code == ErrorCode::SUCCESS;
        } catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "候选公开入口仅bad_alloc或定义错误"); }
        Disarm(); Require(injected ? !success && (threw || code != ErrorCode::SUCCESS) : success && !threw, "每个完整候选分配点明确失败");
        SameBoundary(original, before); SameBoundary(token.checkpoint, before);
        SameBoundary(source->ExportCheckpoint(), success && operation == "cas" ? expected : before);
        if (operation == "cas") SameBoundary(target->ExportCheckpoint(), expected);
        else SameBoundary(target->ExportCheckpoint(), success ? before : target_before);
        if (!success) {
            Require(target.get() == prior, "失败保护非空旧runtime输出句柄");
            Require(target->MatchesAdoptionBoundary(target_boundary), "失败保旧输出实际规则绑定及恢复代数");
            Require(source->MatchesAdoptionBoundary(token), "失败保护来源及规则绑定代数");
            if (operation == "clone") code = source->CloneForCheckpoint(original, &target);
            else if (operation == "restore") code = target->RestoreCheckpoint(original);
            else code = source->CommitCandidateIfUnchanged(token, *target);
            Require(code == ErrorCode::SUCCESS, "原候选输入立即可重试");
        }
        SameBoundary(source->ExportCheckpoint(), operation == "cas" ? expected : before);
        SameBoundary(target->ExportCheckpoint(), operation == "cas" ? expected : before);
        if (operation == "cas") {
            Require(source->CommitCandidateIfUnchanged(token, *target) == ErrorCode::ERR_WORLD_STALE_REVISION, "已采用后原令牌依法陈旧");
            SameBoundary(source->ExportCheckpoint(), expected); SameBoundary(target->ExportCheckpoint(), expected);
        }
    });
    SameBoundary(old_target, prefix);
}
WorldTemporalEvolutionModel Model() {
    WorldTemporalEvolutionModel model;
    model.next_boundary = [](const WorldRuntime& world, WorldTime target, std::optional<WorldTime>* next, std::string*) {
        const auto now = world.GetWorldTime();
        if (!next || (target != 4 && target != 7) || (now != 3 && now != 4 && now != 7)) return ErrorCode::ERR_WORLD_ACTION_INVALID;
        if (now == target) next->reset();
        else if (now == 3) *next = 4;
        else if (now == 4 && target == 7) *next = 7;
        else return ErrorCode::ERR_WORLD_ACTION_INVALID;
        return ErrorCode::SUCCESS;
    };
    model.process_due = [](WorldRuntime& world, WorldTime time, std::string*) {
        const auto checkpoint = world.ExportCheckpoint();
        if (time == 4 && !checkpoint.relations.Get()->facts.at({2}).closed) {
            const auto receipt = world.SubmitAction(Request(15, 1015, 4, 'd'));
            return receipt.Succeeded() ? ErrorCode::SUCCESS : receipt.error_code;
        }
        if (time == 7 && checkpoint.relations.Get()->facts.at({2}).closed &&
            checkpoint.relations.Get()->facts.at({2}).closed->time == 4 &&
            std::get<i64>(checkpoint.entities.at({2}).fields.at(1).StorageValue()) == 7) return ErrorCode::SUCCESS;
        return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
    };
    model.complete_actions = [](WorldRuntime& world, WorldTime time, std::string*) {
        const auto active = world.GetActiveLongAction(3);
        if (!active) return ErrorCode::ERR_WORLD_ACTION_NOT_FOUND;
        if (time == 4 && active->state == ActionState::PREPARED) {
            const auto receipt = world.AdvanceLongAction(3, ActionState::RUNNING, 4, 1004);
            return receipt.Succeeded() ? ErrorCode::SUCCESS : receipt.error_code;
        }
        if (time == 7 && active->state == ActionState::RUNNING) {
            const auto receipt = world.AdvanceLongAction(3, ActionState::COMPLETED, 7, 1006);
            return receipt.Succeeded() ? ErrorCode::SUCCESS : receipt.error_code;
        }
        return ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT;
    };
    return model;
}
WorldCheckpoint TemporalExpected(WorldTime target) {
    auto expected = ExpectedBase(); ExpectedTime(expected, 4);
    Publication due{.time = 4, .reason = Text('d'), .mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{1})}},
        .relations = {Close(2)}, .contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}}};
    (void)Publish(expected, Request(15, 1015, 4, 'd'), RequestKind::SUBMIT_ACTION, due);
    (void)Publish(expected, PhaseRequest(expected, ActionState::RUNNING, 4, 1004), RequestKind::ADVANCE_LONG_ACTION, LongPlan(ActionState::RUNNING, 4));
    if (target == 7) {
        ExpectedTime(expected, 7);
        (void)Publish(expected, PhaseRequest(expected, ActionState::COMPLETED, 7, 1006),
            RequestKind::ADVANCE_LONG_ACTION, LongPlan(ActionState::COMPLETED, 7));
    }
    return expected;
}
void ScanTemporal(std::string_view operation) {
    const auto model = Model(); const auto before = ExpectedBase(); const auto expected = TemporalExpected(7);
    auto measured_world = Base(); WorldTemporalEvolutionCandidate measured_candidate;
    if (operation != "temporal_advance") Require(WorldTemporalEvolution::Prepare(*measured_world,
        operation == "temporal_prepare" ? 4 : 7, 2, model, &measured_candidate) == ErrorCode::SUCCESS, "真实非空旧Temporal候选");
    auto measured = ErrorCode::ERR_WORLD_ALLOCATION_FAILED; Arm(kMeasure);
    if (operation == "temporal_prepare") measured = WorldTemporalEvolution::Prepare(*measured_world, 7, 2, model, &measured_candidate);
    else if (operation == "temporal_commit") measured = WorldTemporalEvolution::Commit(*measured_world, measured_candidate);
    else measured = WorldTemporalEvolution::Advance(*measured_world, 7, 2, model);
    Disarm(); const auto count = calls; Require(measured == ErrorCode::SUCCESS, "实际两模型阶段完整时间流水线成功");
    SameBoundary(measured_world->ExportCheckpoint(), operation == "temporal_prepare" ? before : expected);
    if (operation != "temporal_advance") SameBoundary(measured_candidate.Runtime()->ExportCheckpoint(), expected);
    ForOffsets(count, [&] {
        auto world = Base(); WorldTemporalEvolutionCandidate candidate;
        const auto source_boundary = world->CaptureAdoptionBoundary();
        if (operation != "temporal_advance") Require(WorldTemporalEvolution::Prepare(*world,
            operation == "temporal_prepare" ? 4 : 7, 2, model, &candidate) == ErrorCode::SUCCESS, "同输入实际旧Temporal候选");
        const auto prior = candidate.Runtime(); const auto prior_checkpoint = prior ? prior->ExportCheckpoint() : before;
        const auto prior_prepared = candidate.IsPrepared(); const auto prior_target = candidate.TargetTime();
        const auto prior_count = candidate.BoundaryCount();
        const auto prior_boundary = prior ? prior->CaptureAdoptionBoundary() : source_boundary;
        auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED; bool success = false, threw = false;
        Arm(offset);
        try {
            if (operation == "temporal_prepare") code = WorldTemporalEvolution::Prepare(*world, 7, 2, model, &candidate);
            else if (operation == "temporal_commit") code = WorldTemporalEvolution::Commit(*world, candidate);
            else code = WorldTemporalEvolution::Advance(*world, 7, 2, model);
            Disarm(); success = code == ErrorCode::SUCCESS;
        } catch (const std::bad_alloc&) { Disarm(); threw = true; }
        catch (...) { Disarm(); Require(false, "完整时间边界不隐式终止"); }
        Disarm(); Require(injected ? !success && (threw || code != ErrorCode::SUCCESS) : success && !threw, "完整流水线每真实点失败明确");
        SameBoundary(world->ExportCheckpoint(), success && operation != "temporal_prepare" ? expected : before);
        if (!success || operation == "temporal_prepare")
            Require(world->MatchesAdoptionBoundary(source_boundary), "失败或只准备保持来源完整绑定代数");
        if (operation != "temporal_advance") {
            if (!success) Require(candidate.Runtime() == prior && candidate.IsPrepared() == prior_prepared &&
                candidate.TargetTime() == prior_target && candidate.BoundaryCount() == prior_count &&
                prior->MatchesAdoptionBoundary(prior_boundary), "Prepare/Commit失败保护旧指针、目标、阶段数和实际绑定");
            SameBoundary(candidate.Runtime()->ExportCheckpoint(), success ? expected : prior_checkpoint);
        }
        if (!success) {
            if (operation == "temporal_prepare") code = WorldTemporalEvolution::Prepare(*world, 7, 2, model, &candidate);
            else if (operation == "temporal_commit") code = WorldTemporalEvolution::Commit(*world, candidate);
            else code = WorldTemporalEvolution::Advance(*world, 7, 2, model);
            Require(code == ErrorCode::SUCCESS, "原两阶段流水线立即完整重试");
        }
        SameBoundary(world->ExportCheckpoint(), operation == "temporal_prepare" ? before : expected);
        if (operation != "temporal_advance") {
            Require(candidate.BoundaryCount() == 2 && candidate.TargetTime() == 7, "实际两个模型边界及目标保留");
            SameBoundary(candidate.Runtime()->ExportCheckpoint(), expected);
        }
        const auto& final_state = operation == "temporal_prepare" ? *candidate.Runtime() : *world;
        const auto view = final_state.Snapshot();
        Require(RelationModel::Query(*view.relations.Get(), {2}, 3).status == RelationQueryStatus::ACTIVE &&
            RelationModel::Query(*view.relations.Get(), {2}, 4).status == RelationQueryStatus::INACTIVE &&
            RelationModel::Query(*view.relations.Get(), {3}, 7).status == RelationQueryStatus::INACTIVE && view.entities.at({5}).fields.at(1) == PropertyValue(i64{16}),
            "真实关闭/完成效果和历史查询，不能以仅AdvanceTime替代");
    });
}
void ScanOwning(std::string_view name) {
    auto world = Base(); const auto before = world->ExportCheckpoint();
    if (name == "value_section") ScanValue(before.relations);
    else if (name == "value_source") ScanValue(Source(13));
    else if (name == "value_snapshot") ScanValue(world->Snapshot());
    else if (name == "value_checkpoint") ScanValue(before);
    else if (name == "value_boundary") ScanValue(world->CaptureAdoptionBoundary());
    else if (name == "value_active") ScanValue(before.active_actions.at(3));
    else if (name == "value_action_snapshot" || name == "value_evaluation" || name == "value_trace") {
        ActionSnapshot view; static_cast<WorldSnapshot&>(view) = world->Snapshot(); view.request = Request(14, 1014, 3, 'm');
        const auto result = Evaluate(view);
        Require(result.state == ActionState::COMPLETED && result.relation_effects.size() == 2 && result.reason == Text('m'), "真实非空关系回调交付值");
        if (name == "value_action_snapshot") ScanValue(view);
        else if (name == "value_evaluation") ScanValue(result);
        else {
            RuleEvaluationTrace trace_value; trace_value.evaluation = result; trace_value.rule_source = Source(14);
            trace_value.primary_mutation_count = static_cast<u32>(result.mutations.size());
            trace_value.reason = result.reason; trace_value.relation_contributions = {{RelationEvaluatorRole::PRIMARY, 0, 0, 0, 2}};
            ScanValue(trace_value);
        }
    } else {
        auto expected = before; const auto receipt = ExpectedAction(expected, "submit");
        Require(InvokeCore(*world, "submit") == receipt, "真实三角色混合行动提供拥有结果");
        SameBoundary(world->ExportCheckpoint(), expected);
        const auto& record = expected.actions.at(4);
        if (name == "value_receipt") ScanValue(receipt);
        else if (name == "value_phase") ScanValue(record.phases.back());
        else ScanValue(record);
        SameBoundary(world->ExportCheckpoint(), expected); return;
    }
    SameBoundary(world->ExportCheckpoint(), before);
}
void TestOuterUnwind() {
    for (const auto operation : {"submit", "start", "complete"}) {
        auto world = Base(operation != std::string_view{"start"}, InputPhase(operation));
        auto expected = world->ExportCheckpoint(); const auto receipt = ExpectedAction(expected, operation);
        struct DuringUnwind {
            WorldRuntime& world; std::string_view operation; const ActionReceipt& expected;
            ~DuringUnwind() { const auto result = InvokeCore(world, operation); Require(result == expected, "外层展开时核心正常返回仍采用"); }
        };
        try { DuringUnwind guard{*world, operation, receipt}; throw 17; } catch (int value) { Require(value == 17, "保留原外层异常"); }
        SameBoundary(world->ExportCheckpoint(), expected);
    }
    std::printf("PASS stage=%s actual_outer_unwind_actions=3\n", stage);
}
constexpr std::array kStages{
    "profile", "section_swap", "section_assignment", "snapshot", "checkpoint", "boundary", "query_current", "query_history",
    "submit", "submit_time_only", "submit_relation_only", "start", "running", "waiting", "complete", "cancel", "forward_submit", "forward_start", "forward_complete",
    "entity", "time", "register", "clone", "restore", "cas", "temporal_prepare", "temporal_commit", "temporal_advance",
    "value_section", "value_source", "value_snapshot", "value_action_snapshot", "value_checkpoint", "value_boundary",
    "value_receipt", "value_phase", "value_record", "value_active", "value_evaluation", "value_trace", "outer_unwind"
};
}
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        Disarm(); std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu injected=%d core_completed=%d\n",
            stage, mode, offset, injected, core_completed); std::_Exit(86);
    });
    std::string_view requested_stage = "all";
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--measure") measure_only = true;
        else if (argument == "--stage" && index + 1 < argc) requested_stage = argv[++index];
        else if (argument == "--offset" && index + 1 < argc) { selected = std::strtoull(argv[++index], nullptr, 10); single = true; }
        else if (argument == "--mode" && index + 1 < argc) requested_mode = argv[++index];
        else { std::fprintf(stderr, "unknown argument\n"); return 2; }
    }
    bool found = false;
    for (const char* name : kStages) {
        if (requested_stage != "all" && requested_stage != name) continue;
        found = true; stage = name; mode = "none"; offset = 0;
        const std::string_view operation = name;
        if (operation == "profile") ScanProfile();
        else if (operation == "section_swap") SectionAndSwap();
        else if (operation == "section_assignment") ScanSectionAssignment();
        else if (operation == "snapshot" || operation == "checkpoint" || operation == "boundary" || operation.starts_with("query_")) ScanCapture(operation);
        else if (operation == "entity" || operation == "time") ScanEntityOrTime(operation == "entity");
        else if (operation == "register") ScanRegistration();
        else if (operation == "clone" || operation == "restore" || operation == "cas") ScanCloneRestoreCas(operation);
        else if (operation.starts_with("temporal_")) ScanTemporal(operation);
        else if (operation.starts_with("value_")) ScanOwning(operation);
        else if (operation == "outer_unwind") TestOuterUnwind();
        else ScanAction(operation);
    }
    if (!found) { std::fprintf(stderr, "unknown stage\n"); return 2; }
    std::printf("world_relations_runtime_allocation checks=%zu measure_only=%d\n", checks, measure_only); return 0;
}
