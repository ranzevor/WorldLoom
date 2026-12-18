// DS3 正式采用边界；所有来源变化通过公开恢复/绑定入口，成功预期从有限规则独立计算。
#include <worldloom/kernel/world_runtime.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace worldloom::kernel;
using worldloom::core::ErrorCode;
constexpr WorldAddress kAddress{751, 4};
constexpr RuleId kImmediate = 900;
constexpr RuleId kLong = 901;
const char* stage = "rejected";
std::size_t checks = 0;

void Require(bool condition, const char* message) {
    ++checks;
    if (!condition) {
        std::fprintf(stderr, "FAIL stage=%s check=%zu reason=%s\n", stage, checks, message);
        std::exit(1);
    }
}

std::string Text(char value) { return std::string(240, value); }
std::string Reason(char value) { return std::string(180, value); }

i64 Number(const WorldCheckpoint& point, PersistentIdentity identity, u32 field = 91) {
    return std::get<i64>(point.entities.at(identity).fields.at(field).StorageValue());
}

ActionRequest Request(bool long_action = false, u64 key = 702, char parameters = 'q', WorldTime time = 2) {
    return ActionRequest{kAddress, {7}, {8}, long_action ? kLong : kImmediate,
                         key, 0, time, Text(parameters), 0, ActionState::PROPOSED};
}

ActionEvaluation Immediate(const ActionSnapshot& snapshot) {
    ActionEvaluation result;
    if (!snapshot.HasEntity(snapshot.request.actor) || !snapshot.HasEntity(snapshot.request.target)) {
        result.state = ActionState::REJECTED;
        result.reason = Reason('e');
        return result;
    }
    const auto balance = snapshot.ReadField(snapshot.request.actor, 91);
    if (!balance.has_value() || std::get<i64>(balance->StorageValue()) <= 0 ||
        (!snapshot.request.parameters.empty() && snapshot.request.parameters.front() == 'x')) {
        result.state = ActionState::REJECTED;
        result.reason = Reason('x');
        return result;
    }
    result.state = ActionState::COMPLETED;
    result.mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(i64{-1})});
    result.mutations.push_back({snapshot.request.target, 91, MutationOp::SET, PropertyValue(i64{9})});
    result.mutations.push_back({snapshot.request.target, 92, MutationOp::SET, PropertyValue(snapshot.request.parameters)});
    result.reason = Reason('s');
    return result;
}

ActionEvaluation Long(const ActionSnapshot& snapshot) {
    ActionEvaluation result;
    if (!snapshot.HasEntity(snapshot.request.actor) || !snapshot.HasEntity(snapshot.request.target)) {
        result.state = ActionState::REJECTED;
        result.reason = Reason('e');
        return result;
    }
    result.state = snapshot.request.requested_state;
    switch (result.state) {
        case ActionState::PREPARED:
            result.mutations.push_back({snapshot.request.actor, 92, MutationOp::SET, PropertyValue(snapshot.request.parameters)});
            result.reservation_mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(i64{-3})});
            result.reason = Reason('p');
            break;
        case ActionState::RUNNING:
            result.mutations.push_back({snapshot.request.target, 91, MutationOp::ADD, PropertyValue(i64{2})});
            result.mutations.push_back({snapshot.request.target, 92, MutationOp::SET, PropertyValue(Text('r'))});
            result.reason = Reason('r');
            break;
        case ActionState::COMPLETED:
            result.mutations.push_back({snapshot.request.target, 91, MutationOp::ADD, PropertyValue(i64{4})});
            result.mutations.push_back({snapshot.request.target, 92, MutationOp::SET, PropertyValue(Text('f'))});
            result.reason = Reason('f');
            break;
        case ActionState::CANCELLED:
            result.mutations.push_back({snapshot.request.actor, 92, MutationOp::SET, PropertyValue(Text('c'))});
            result.reason = Reason('c');
            break;
        default:
            result.state = ActionState::REJECTED;
            result.reason = Reason('e');
            break;
    }
    return result;
}

void Same(WorldRuntime& world, const WorldCheckpoint& expected, const char* message) {
    Require(world.ExportCheckpoint() == expected, message);
    Require(WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS, "complete expected boundary remains formally valid");
}

ActionReceipt RecordExpected(WorldCheckpoint& point, ActionRequest request, RequestKind kind,
                              ActionState state, WorldTime time, char reason, u32 effects) {
    const bool fresh = kind != RequestKind::ADVANCE_LONG_ACTION;
    const auto action_id = fresh ? point.next_action_id : request.action_id;
    const Revision revision = point.revision + 1;
    const ActionReceipt receipt{ErrorCode::SUCCESS, action_id, revision, time, state,
                                effects != 0, Reason(reason), 0, 0};
    const ActionPhaseRecord phase{state, revision, time, effects != 0, Reason(reason), 0, 0};
    auto key = request;
    if (kind == RequestKind::START_LONG_ACTION) {
        key.requested_state = ActionState::PREPARED;
        request.action_id = action_id;
        request.requested_state = state;
    }
    if (fresh) {
        point.actions.emplace(action_id, ActionRecord{action_id, request, state, revision, time,
                              effects != 0, Reason(reason), 0, 0, {phase}});
        point.next_action_id = action_id == std::numeric_limits<ActionId>::max() ? 0 : action_id + 1;
    } else {
        auto& record = point.actions.at(action_id);
        record.request = request;
        record.state = state;
        record.revision = revision;
        record.time = time;
        record.effects_applied = effects != 0;
        record.reason = Reason(reason);
        record.phases.push_back(phase);
        key = ActionRequest{};
        key.request_id = request.request_id;
        key.action_id = action_id;
        key.requested_state = state;
        key.at_time = request.at_time;
    }
    if (kind == RequestKind::START_LONG_ACTION) {
        point.active_actions.emplace(action_id, ActiveLongAction{action_id, request, state, revision, time,
            {{{7}, 91, MutationOp::ADD, PropertyValue(i64{-3})}}});
    } else if (!fresh) {
        if (state == ActionState::COMPLETED || state == ActionState::CANCELLED) point.active_actions.erase(action_id);
        else {
            point.active_actions.at(action_id).state = state;
            point.active_actions.at(action_id).request = request;
        }
    }
    if (request.request_id != 0) point.receipts.emplace(request.request_id, CachedRequestReceipt{kind, key, receipt});
    point.events.push_back({point.next_event_id, WorldEventKind::ACTION_COMMITTED, kAddress,
                            revision, time, action_id, request.rule_id, effects, 0, 0});
    point.next_event_id = point.next_event_id == std::numeric_limits<EventId>::max() ? 0 : point.next_event_id + 1;
    point.revision = revision;
    point.time = time;
    return ActionReceipt(receipt);
}

ActionReceipt ExpectedInstant(WorldCheckpoint& point, const ActionRequest& request, bool rejected = false) {
    if (!rejected) {
        point.entities.at({7}).fields.at(91) = PropertyValue(Number(point, {7}) - 1);
        point.entities.at({8}).fields.at(91) = PropertyValue(i64{9});
        point.entities.at({8}).fields.at(92) = PropertyValue(request.parameters);
    }
    return RecordExpected(point, request, RequestKind::SUBMIT_ACTION,
                           rejected ? ActionState::REJECTED : ActionState::COMPLETED,
                           request.at_time.value_or(point.time), rejected ? 'x' : 's', rejected ? 0 : 3);
}

ActionReceipt ExpectedStart(WorldCheckpoint& point, const ActionRequest& request) {
    point.entities.at({7}).fields.at(91) = PropertyValue(Number(point, {7}) - 3);
    point.entities.at({7}).fields.at(92) = PropertyValue(request.parameters);
    return RecordExpected(point, request, RequestKind::START_LONG_ACTION, ActionState::PREPARED,
                           request.at_time.value_or(point.time), 'p', 2);
}

ActionReceipt ExpectedAdvance(WorldCheckpoint& point, ActionId id, ActionState state, WorldTime time, u64 key) {
    auto request = point.active_actions.at(id).request;
    request.request_id = key;
    request.requested_state = state;
    request.at_time = time;
    char reason = 'r';
    if (state == ActionState::CANCELLED) {
        reason = 'c';
        point.entities.at({7}).fields.at(91) = PropertyValue(Number(point, {7}) + 3);
        point.entities.at({7}).fields.at(92) = PropertyValue(Text('c'));
    } else {
        const bool completed = state == ActionState::COMPLETED;
        reason = completed ? 'f' : 'r';
        point.entities.at({8}).fields.at(91) = PropertyValue(Number(point, {8}) + (completed ? 4 : 2));
        point.entities.at({8}).fields.at(92) = PropertyValue(Text(completed ? 'f' : 'r'));
    }
    return RecordExpected(point, request, RequestKind::ADVANCE_LONG_ACTION, state, time, reason, 2);
}

std::unique_ptr<WorldRuntime> MakeWorld(bool history = true) {
    auto world = std::make_unique<WorldRuntime>(kAddress, 5, 0, 29, 43);
    Require(world->CreateEntity({7}, {{91, PropertyValue(i64{20})}, {92, PropertyValue(Text('a'))}}).Succeeded(), "create actor with actual scalar/text");
    Require(world->CreateEntity({8}, {{91, PropertyValue(i64{0})}, {92, PropertyValue(Text('t'))}}).Succeeded(), "create target with actual scalar/text");
    Require(world->RegisterRule(kImmediate, Immediate) == ErrorCode::SUCCESS, "register actual immediate rule");
    Require(world->RegisterRule(kLong, Long) == ErrorCode::SUCCESS, "register actual resource/phase rule");
    WorldCheckpoint expected;
    expected.address = kAddress;
    expected.time_domain = 5;
    expected.definition_version = 29;
    expected.time_domain_version = 43;
    expected.revision = 2;
    expected.next_identity = 9;
    expected.next_event_id = 3;
    expected.entities.emplace(PersistentIdentity{7}, EntityState{{7}, {{91, PropertyValue(i64{20})}, {92, PropertyValue(Text('a'))}}});
    expected.entities.emplace(PersistentIdentity{8}, EntityState{{8}, {{91, PropertyValue(i64{0})}, {92, PropertyValue(Text('t'))}}});
    expected.events.push_back({1, WorldEventKind::ENTITY_CREATED, kAddress, 1, 0, 0, 0, 0, 0, 0});
    expected.events.push_back({2, WorldEventKind::ENTITY_CREATED, kAddress, 2, 0, 0, 0, 0, 0, 0});
    if (history) {
        const auto request = Request(false, 701, 'h', 0);
        const auto receipt = ExpectedInstant(expected, request);
        Require(world->SubmitAction(request) == receipt, "real seed action has independently expected receipt");
    }
    Same(*world, expected, "independent full seed fields/actions/receipts/events/sequences");
    return world;
}

void Restore(WorldRuntime& world, const WorldCheckpoint& point) {
    Require(WorldRuntime::CheckCheckpoint(point) == ErrorCode::SUCCESS, "selected serialized boundary is formally legal");
    Require(world.RestoreCheckpoint(point) == ErrorCode::SUCCESS, "formal restore adopts legal source boundary");
    Same(world, point, "restore preserves selected complete boundary");
}

void SeedLong(WorldRuntime& world) {
    auto point = world.ExportCheckpoint();
    const auto request = Request(true, 801, 'p', 0);
    const auto expected = ExpectedStart(point, request);
    Require(world.StartLongAction(request) == expected, "actual prepared long action reserves exactly three");
    Same(world, point, "actual long seed has full independently expected history/reservation/cache");
}

ActionReceipt Invoke(WorldRuntime& world, std::string_view operation, const ActionRequest& request) {
    if (operation == "start") return world.StartLongAction(request);
    if (operation == "advance") return world.AdvanceLongAction(2, ActionState::RUNNING, 2, 802);
    return world.SubmitAction(request);
}

ActionReceipt Expect(WorldCheckpoint& point, std::string_view operation, const ActionRequest& request) {
    if (operation == "start") return ExpectedStart(point, request);
    if (operation == "advance") return ExpectedAdvance(point, 2, ActionState::RUNNING, 2, 802);
    return ExpectedInstant(point, request);
}

void TestRejected() {
    auto world = MakeWorld();
    const auto request = Request(false, 702, 'x');
    auto point = world->ExportCheckpoint();
    const auto entities = point.entities;
    const auto expected = ExpectedInstant(point, request, true);
    const auto result = world->SubmitAction(request);
    Require(result == expected && result.Succeeded() && result.state == ActionState::REJECTED && !result.effects_applied,
            "legal no-effect REJECTED is a recorded successful settlement");
    Require(point.entities == entities && point.revision == 4 && point.time == 2 &&
            point.next_action_id == 3 && point.next_event_id == 5, "rejection changes history/time/sequence once, never entity values");
    Same(*world, point, "recorded rejection jointly publishes complete phase/event/cache");
    Require(world->SubmitAction(request) == expected, "duplicate recorded rejection fetches same full receipt");
    Same(*world, point, "duplicate rejection never advances world again");
    auto conflict = request;
    conflict.parameters = Text('q');
    Require(world->SubmitAction(conflict).error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT, "recorded rejection owns its request key");
    Same(*world, point, "rejected-key conflict keeps adopted rejection");
    auto restored = MakeWorld();
    Restore(*restored, point);
    Require(restored->SubmitAction(request) == expected, "restored rejection remains cached rather than re-evaluated");
    Same(*restored, point, "restored duplicate rejection keeps full original state");
}

void TestKeys() {
    auto world = MakeWorld();
    auto point = world->ExportCheckpoint();
    const auto request = Request(true, 801, 'p');
    const auto expected = ExpectedStart(point, request);
    Require(world->StartLongAction(request) == expected, "PROPOSED startup records normalized PREPARED key");
    Same(*world, point, "startup holds normalized key separate from action-bound record");
    auto normalized = request;
    normalized.requested_state = ActionState::PREPARED;
    Require(world->StartLongAction(normalized) == expected, "explicit PREPARED is equivalent to default PROPOSED");
    auto restored = MakeWorld();
    Restore(*restored, point);
    Require(restored->StartLongAction(normalized) == expected, "old persisted normalized key remains equivalent after restore");
    Same(*restored, point, "restored normalized duplicate never reserves again");
    for (const int variant : {0, 1, 2}) {
        auto conflict = normalized;
        if (variant == 0) conflict.requested_state = ActionState::RUNNING;
        else if (variant == 1) conflict.parameters = Text('z');
        else conflict.at_time = 3;
        Require(restored->StartLongAction(conflict).error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT,
                "normalized startup key still distinguishes phase/content/time");
        Same(*restored, point, "startup conflict protects all history/cache/sequence/reservation");
    }
}

void TestZeroKey() {
    auto world = MakeWorld();
    auto point = world->ExportCheckpoint();
    const auto request = Request(false, 0);
    const auto first = ExpectedInstant(point, request);
    Require(world->SubmitAction(request) == first, "zero-key first action adopts actual effects");
    const auto second = ExpectedInstant(point, request);
    Require(world->SubmitAction(request) == second && first.action_id != second.action_id,
            "zero-key repeated immediate call is a separate settlement");
    Require(Number(point, {7}) == 17 && point.receipts.size() == 1 && !point.receipts.contains(0), "zero key has no dedup cache and pays each valid action");
    Same(*world, point, "zero-key repeated action preserves independently expected two histories");
    auto longs = MakeWorld();
    auto long_point = longs->ExportCheckpoint();
    const auto start = Request(true, 0, 'p');
    const auto first_start = ExpectedStart(long_point, start);
    Require(longs->StartLongAction(start) == first_start, "zero-key long start creates first reservation");
    const auto second_start = ExpectedStart(long_point, start);
    Require(longs->StartLongAction(start) == second_start && first_start.action_id != second_start.action_id,
            "zero-key repeated long start creates second action/reservation");
    Require(Number(long_point, {7}) == 13 && long_point.active_actions.size() == 2 && long_point.receipts.size() == 1,
            "two zero-key starts reserve separately without a fake idempotency promise");
    Same(*longs, long_point, "two zero-key starts jointly record both reservations");
    const auto cancelled = ExpectedAdvance(long_point, first_start.action_id, ActionState::CANCELLED, 3, 0);
    Require(longs->AdvanceLongAction(first_start.action_id, ActionState::CANCELLED, 3, 0) == cancelled, "zero-key cancel releases first reservation exactly once");
    Require(longs->AdvanceLongAction(first_start.action_id, ActionState::CANCELLED, 3, 0).error_code == ErrorCode::ERR_WORLD_ACTION_NOT_FOUND,
            "without a key, terminal repeat follows missing-active-action policy rather than cached success");
    Require(Number(long_point, {7}) == 16 && long_point.active_actions.size() == 1, "uncached terminal repeat cannot refund second reservation");
    Same(*longs, long_point, "zero-key terminal repetition leaves already adopted boundary");
}

void TestExhausted() {
    for (const auto operation : {"submit", "start", "advance"}) {
        for (const auto limit : {"revision", "action", "event"}) {
            auto world = MakeWorld();
            if (std::string_view(operation) == "advance") SeedLong(*world);
            if (std::string_view(limit) == "revision")
                Require(world->AdvanceTime(1) == ErrorCode::SUCCESS, "real time event supplies independent revision boundary");
            auto point = world->ExportCheckpoint();
            if (std::string_view(limit) == "revision") {
                // 集合/事件来自真实已采用边界；最大修订是已被公开校验接受的恢复输入。
                point.revision = std::numeric_limits<Revision>::max();
                point.events.back().revision = point.revision;
            } else if (std::string_view(limit) == "action") point.next_action_id = 0;
            else point.next_event_id = 0;
            Restore(*world, point);
            const auto request = Request(std::string_view(operation) == "start", 802);
            if (std::string_view(limit) == "action" && std::string_view(operation) == "advance") {
                const auto expected = Expect(point, operation, request);
                Require(Invoke(*world, operation, request) == expected, "existing long phase does not allocate a new action identity");
                Require(point.next_action_id == 0, "phase advance keeps exhausted action sequence sentinel");
                Same(*world, point, "phase with exhausted new-action sequence still has full joint adoption");
            } else {
                const auto result = Invoke(*world, operation, request);
                const auto expected_code = std::string_view(limit) == "revision" ? ErrorCode::ERR_WORLD_REVISION_EXHAUSTED :
                    ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
                Require(!result.Succeeded() && result.error_code == expected_code, "new adoption rejects exact exhausted boundary");
                Same(*world, point, "exhaustion refusal preserves entities/records/reservations/cache/all sequences");
                Require(!point.receipts.contains(802), "exhaustion never occupies retry key");
            }
            Require(world->SubmitAction(Request(false, 701, 'h', 0)) == point.receipts.at(701).receipt,
                    "old cached request remains fetchable even when new allocation/revision is exhausted");
            Same(*world, point, "fetching old cached receipt never consumes exhausted sequences");
        }
    }
}

void TestLastIdentifiers() {
    for (const auto limit : {"action", "event", "revision"}) {
        auto world = MakeWorld();
        if (std::string_view(limit) == "revision")
            Require(world->AdvanceTime(1) == ErrorCode::SUCCESS, "real time event precedes last revision restore input");
        auto point = world->ExportCheckpoint();
        if (std::string_view(limit) == "action") point.next_action_id = std::numeric_limits<ActionId>::max();
        else if (std::string_view(limit) == "event") point.next_event_id = std::numeric_limits<EventId>::max();
        else {
            point.revision = std::numeric_limits<Revision>::max() - 1;
            point.events.back().revision = point.revision;
        }
        Restore(*world, point);
        const auto request = Request(false, 702);
        const auto expected = ExpectedInstant(point, request);
        Require(world->SubmitAction(request) == expected, "last legal action/event/revision boundary is adopted once");
        Same(*world, point, "last identity transition independently verifies zero sentinel and full recorded state");
        Require(world->SubmitAction(request) == expected, "last successful key returns cache after exhaustion");
        Same(*world, point, "duplicate last key retains final legal boundary");
        const auto new_request = Request(false, 703);
        const auto code = std::string_view(limit) == "revision" ? ErrorCode::ERR_WORLD_REVISION_EXHAUSTED :
            ErrorCode::ERR_WORLD_SEQUENCE_EXHAUSTED;
        Require(world->SubmitAction(new_request).error_code == code, "next distinct request refuses exhausted sequence without wrapping");
        Same(*world, point, "refusal after last legal identity preserves exact cached terminal boundary");
    }
}

void TestCallbackChange(bool restoring) {
    for (const auto operation : {"submit", "start", "advance"}) {
        auto world = MakeWorld();
        if (std::string_view(operation) == "advance") SeedLong(*world);
        const auto before = world->ExportCheckpoint();
        auto changed = before;
        if (restoring) {
            changed.entities.at({7}).fields.at(91) = PropertyValue(i64{41});
            changed.entities.at({8}).fields.at(91) = PropertyValue(i64{99});
            changed.entities.at({8}).fields.at(92) = PropertyValue(Text('z'));
            Require(WorldRuntime::CheckCheckpoint(changed) == ErrorCode::SUCCESS, "same-revision different-state restore input is legal");
        }
        bool fired = false;
        const RuleId rule = std::string_view(operation) == "submit" ? kImmediate : kLong;
        const RuleEvaluator original = rule == kImmediate ? RuleEvaluator(Immediate) : RuleEvaluator(Long);
        Require(world->RegisterRule(rule, [&](const ActionSnapshot& snapshot) {
            if (!fired) {
                fired = true;
                // 回调只通过正式公开入口改变来源；快照本身仍是只读拥有型输入。
                const auto code = restoring ? world->RestoreCheckpoint(changed) : world->RegisterRule(rule, original);
                Require(code == ErrorCode::SUCCESS, "callback formally changes restored source or rule binding");
            }
            return original(snapshot);
        }) == ErrorCode::SUCCESS, "bind real evaluator with a one-time formal source change");
        const auto captured = world->CaptureAdoptionBoundary();
        const auto request = Request(std::string_view(operation) == "start", 802);
        const auto result = Invoke(*world, operation, request);
        Require(fired && !result.Succeeded() && result.error_code == ErrorCode::ERR_WORLD_STALE_REVISION,
                "candidate from old binding/source is explicitly stale");
        const auto observed = world->CaptureAdoptionBoundary();
        Require(observed.binding_generation > captured.binding_generation, "formal callback change advances binding boundary at same revision");
        Same(*world, restoring ? changed : before, "stale refusal preserves callback's newly adopted source, not pre-callback state");
        auto expected = restoring ? changed : before;
        const auto retry = Expect(expected, operation, request);
        Require(Invoke(*world, operation, request) == retry, "same failed request key retries on current source and binding");
        Same(*world, expected, "retry publishes complete current-source candidate");
    }
}

struct OuterSignal {};
template<class Function>
void DuringOuterUnwind(const Function& function) {
    bool observed = false;
    bool escaped = false;
    struct Cleanup {
        const Function& function;
        bool& observed;
        bool& escaped;
        ~Cleanup() noexcept {
            observed = std::uncaught_exceptions() > 0;
            try { function(); } catch (...) { escaped = true; }
        }
    };
    try {
        Cleanup cleanup{function, observed, escaped};
        throw OuterSignal{};
    } catch (const OuterSignal&) {}
    Require(observed && !escaped, "actual enclosing exception was unwinding while core call returned normally");
}

void TestOuterUnwind() {
    for (const auto operation : {"submit", "start", "advance"}) {
        auto world = MakeWorld();
        if (std::string_view(operation) == "advance") SeedLong(*world);
        auto point = world->ExportCheckpoint();
        const auto request = Request(std::string_view(operation) == "start", 802);
        const auto expected = Expect(point, operation, request);
        std::optional<ActionReceipt> result;
        DuringOuterUnwind([&] { result.emplace(Invoke(*world, operation, request)); });
        Require(result.has_value() && *result == expected, "core returns complete normal receipt during unrelated outer unwind");
        Same(*world, point, "normal-return guard adopts at captured exception-count baseline rather than requiring zero");
    }
}

void TestReentrantKey() {
    for (const bool conflict : {false, true}) {
        auto world = MakeWorld();
        auto point = world->ExportCheckpoint();
        const auto request = Request(false, 702);
        auto inner_request = request;
        if (conflict) inner_request.parameters = Text('x');
        const auto inner_expected = ExpectedInstant(point, inner_request, conflict);
        bool entered = false;
        Require(world->RegisterRule(kImmediate, [&](const ActionSnapshot& snapshot) {
            if (!entered) {
                entered = true;
                Require(world->SubmitAction(inner_request) == inner_expected, "inner actual action records same key once");
            }
            return Immediate(snapshot);
        }) == ErrorCode::SUCCESS, "bind finite real same-key reentrant evaluation");
        const auto outer = world->SubmitAction(request);
        Require(entered, "outer evaluator actually issued inner public action");
        if (conflict) Require(outer.error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT && !outer.Succeeded(),
                              "inner different-content key adoption conflicts with outer candidate");
        else Require(outer == inner_expected, "outer candidate fetches inner same-request cache instead of charging again");
        Same(*world, point, "final key recheck preserves one real inner settlement and complete owned cache");
    }
}

void TestRefusedInputs() {
    for (const int variant : {0, 1, 2, 3}) {
        auto world = MakeWorld();
        auto point = world->ExportCheckpoint();
        auto invalid = Request(false, 702);
        auto expected_code = ErrorCode::ERR_WORLD_STALE_REVISION;
        if (variant == 0) invalid.expected_revision = 2;
        else if (variant == 1) { invalid.at_time = -1; expected_code = ErrorCode::ERR_WORLD_TIME_REGRESSION; }
        else if (variant == 2) { invalid.target = {999}; expected_code = ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND; }
        else { invalid.rule_id = 999; expected_code = ErrorCode::ERR_WORLD_RULE_NOT_FOUND; }
        const auto result = world->SubmitAction(invalid);
        Require(!result.Succeeded() && result.error_code == expected_code, "refused public input reports its actual declared error");
        Same(*world, point, "refused public input protects all world history and does not occupy request key");
        const auto valid = Request(false, 702);
        const auto expected = ExpectedInstant(point, valid);
        Require(world->SubmitAction(valid) == expected, "corrected input can retry the previously refused request key");
        Same(*world, point, "corrected retry jointly adopts exact independent effects and owned history");
    }
}

void TestCreateHistory() {
    auto world = MakeWorld();
    SeedLong(*world);
    const auto before = world->ExportCheckpoint();
    auto point = before;
    const std::map<u32, PropertyValue> fields{{91, PropertyValue(i64{11})}, {92, PropertyValue(Text('n'))}};
    point.entities.emplace(PersistentIdentity{9}, EntityState{{9}, fields});
    point.next_identity = 10;
    point.revision = 5;
    point.events.push_back({5, WorldEventKind::ENTITY_CREATED, kAddress, 5, 0, 0, 0, 0, 0, 0});
    point.next_event_id = 6;
    std::optional<EntityReceipt> created;
    DuringOuterUnwind([&] { created.emplace(world->CreateEntity({9}, fields)); });
    Require(created.has_value() && created->Succeeded() && created->identity == PersistentIdentity{9} && created->revision == 5,
            "actual creation succeeds during outer unwind with independently expected identity/revision");
    Require(point.actions == before.actions && point.active_actions == before.active_actions &&
            point.receipts == before.receipts && point.next_action_id == before.next_action_id,
            "creation expectation protects nonempty action/history/reservation/cache");
    Same(*world, point, "creation jointly appends only its entity/event and preserves all live action data");
    Require(world->CreateEntity({9}, fields).error_code == ErrorCode::ERR_WORLD_MUTATION_CONFLICT,
            "explicit duplicate creation refuses without touching live histories");
    Same(*world, point, "duplicate creation preserves complete live action boundary");
}

constexpr std::array kStages{"rejected", "keys", "zero_key", "exhausted", "last_identifiers",
                              "rebind", "restore_stale", "outer_unwind", "reentrant_key", "refused_inputs", "create_history"};
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string_view selection = argc > 1 ? argv[1] : "all";
    bool found = false;
    for (const auto name : kStages) {
        if (selection != "all" && selection != name) continue;
        found = true;
        stage = name;
        const std::string_view selected(name);
        if (selected == "rejected") TestRejected();
        else if (selected == "keys") TestKeys();
        else if (selected == "zero_key") TestZeroKey();
        else if (selected == "exhausted") TestExhausted();
        else if (selected == "last_identifiers") TestLastIdentifiers();
        else if (selected == "rebind" || selected == "restore_stale") TestCallbackChange(selected == "restore_stale");
        else if (selected == "outer_unwind") TestOuterUnwind();
        else if (selected == "reentrant_key") TestReentrantKey();
        else if (selected == "refused_inputs") TestRefusedInputs();
        else TestCreateHistory();
        std::printf("PASS stage=%s complete_boundary_verified=1\n", stage);
    }
    if (!found || argc > 2) {
        std::fprintf(stderr, "usage: test_world_action_adoption [all|stage]\n");
        return 2;
    }
    std::printf("checks=%zu failures=0 stages=%zu\n", checks, selection == "all" ? kStages.size() : std::size_t{1});
    return 0;
}
