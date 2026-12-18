// DS3 共同采用的真实分配回归；成功预期由下述有限规则独立构造，不读取成功结果作期望。
#include <worldloom/kernel/world_runtime.hpp>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

namespace {
thread_local bool armed = false;
thread_local bool injected = false;
thread_local std::size_t remaining = 0;
thread_local std::size_t allocation_calls = 0;
const char* stage = "submit";
std::size_t current_offset = 0;
std::size_t checks = 0;
bool trace = false;
bool core_completed = false;
const char* transfer_mode = "none";
std::string_view requested_transfer_mode = "all";
const std::string* active_source = nullptr;

void TraceInjection() noexcept {
#if defined(_WIN32)
    if (!trace) return;
    static const bool ready = ::SymInitialize(::GetCurrentProcess(), nullptr, TRUE) != FALSE;
    if (!ready) return;
    void* frames[48];
    const auto count = ::CaptureStackBackTrace(0, 48, frames, nullptr);
    alignas(SYMBOL_INFO) char bytes[sizeof(SYMBOL_INFO) + 1024]{};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(bytes);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 1023;
    std::fprintf(stderr, "INJECTION stage=%s mode=%s offset=%zu calls=%zu\n", stage, transfer_mode, current_offset, allocation_calls);
    for (USHORT i = 0; i < count; ++i) {
        DWORD64 displacement = 0;
        const auto address = reinterpret_cast<DWORD64>(frames[i]);
        if (::SymFromAddr(::GetCurrentProcess(), address, &displacement, symbol))
            std::fprintf(stderr, "  %s", symbol->Name);
        else std::fprintf(stderr, "  address=%p", frames[i]);
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD line_displacement = 0;
        if (::SymGetLineFromAddr64(::GetCurrentProcess(), address, &line_displacement, &line))
            std::fprintf(stderr, " (%s:%lu)", line.FileName, static_cast<unsigned long>(line.LineNumber));
        std::fputc('\n', stderr);
    }
#endif
}
}

void* operator new(std::size_t size) {
    if (armed) {
        ++allocation_calls;
        if (remaining == 0) {
            armed = false;
            injected = true;
            TraceInjection();
            throw std::bad_alloc();
        }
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
using worldloom::core::ErrorCode;
constexpr WorldAddress kAddress{401, 7};
constexpr std::size_t kTextSize = 240;
constexpr std::size_t kReasonSize = 180;

void Require(bool condition, const char* reason) {
    ++checks;
    if (!condition) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s mode=%s allocation_offset=%zu injected=%d core_completed=%d reason=%s\n",
                     stage, transfer_mode, current_offset, injected, core_completed, reason);
        std::exit(1);
    }
}

void Arm(std::size_t offset) noexcept {
    remaining = offset;
    allocation_calls = 0;
    injected = false;
    core_completed = false;
    armed = true;
}

std::string Text(char value) { return std::string(kTextSize, value); }
std::string Reason(char value) { return std::string(kReasonSize, value); }

ActionRequest SubmitRequest(char parameters, RuleId rule = 503, u64 key = 1002, WorldTime time = 2) {
    return ActionRequest{kAddress, {7}, {8}, rule, key, 0, time, Text(parameters), 0, ActionState::PROPOSED};
}

ActionRequest StartRequest(char parameters, WorldTime time = 2) {
    // PROPOSED 按既有公开政策规范化为 PREPARED，不能把新行动身份混入启动缓存键。
    return ActionRequest{kAddress, {7}, {8}, 504, 2001, 0, time, Text(parameters), 0, ActionState::PROPOSED};
}

ActionEvaluation EvaluateImmediate(const ActionSnapshot& snapshot) {
    ActionEvaluation result;
    if (snapshot.request.actor != PersistentIdentity{7} || snapshot.request.target != PersistentIdentity{8} ||
        !snapshot.HasEntity({7}) || !snapshot.HasEntity({8})) {
        result.state = ActionState::REJECTED;
        result.reason = Reason('e');
        return result;
    }
    if (!snapshot.request.parameters.empty() && snapshot.request.parameters.front() == 'x') {
        result.state = ActionState::REJECTED;
        result.reason = Reason('x');
        return result;
    }
    result.state = ActionState::COMPLETED;
    result.mutations.push_back({{7}, 91, MutationOp::ADD, PropertyValue(i64{-1})});
    result.mutations.push_back({{8}, 91, MutationOp::SET, PropertyValue(i64{9})});
    result.mutations.push_back({{8}, 92, MutationOp::SET, PropertyValue(snapshot.request.parameters)});
    result.reason = Reason('s');
    // 普通局部结果返回必须保留；关闭 NRVO 后仍须传播分配异常，不能以显式复制夹具隐藏移动终止。
    return result;
}

ActionEvaluation EvaluateLong(const ActionSnapshot& snapshot) {
    ActionEvaluation result;
    if (snapshot.request.actor != PersistentIdentity{7} || snapshot.request.target != PersistentIdentity{8} ||
        !snapshot.HasEntity({7}) || !snapshot.HasEntity({8})) {
        result.state = ActionState::REJECTED;
        result.reason = Reason('e');
        return result;
    }
    result.state = snapshot.request.requested_state;
    result.resulting_time = snapshot.time;
    switch (snapshot.request.requested_state) {
        case ActionState::PREPARED:
            result.mutations.push_back({{7}, 92, MutationOp::SET, PropertyValue(snapshot.request.parameters)});
            result.reservation_mutations.push_back({{7}, 91, MutationOp::ADD, PropertyValue(i64{-3})});
            result.reason = Reason('p');
            break;
        case ActionState::RUNNING:
            result.mutations.push_back({{8}, 91, MutationOp::ADD, PropertyValue(i64{2})});
            result.mutations.push_back({{8}, 92, MutationOp::SET, PropertyValue(Text('r'))});
            result.reason = Reason('r');
            break;
        case ActionState::WAITING:
            result.mutations.push_back({{7}, 92, MutationOp::SET, PropertyValue(Text('w'))});
            result.mutations.push_back({{8}, 91, MutationOp::ADD, PropertyValue(i64{1})});
            result.reason = Reason('w');
            break;
        case ActionState::COMPLETED:
            result.mutations.push_back({{8}, 91, MutationOp::ADD, PropertyValue(i64{4})});
            result.mutations.push_back({{8}, 92, MutationOp::SET, PropertyValue(Text('f'))});
            result.reason = Reason('f');
            break;
        case ActionState::CANCELLED:
            result.mutations.push_back({{7}, 92, MutationOp::SET, PropertyValue(Text('c'))});
            result.reason = Reason('c');
            break;
        default:
            result.state = ActionState::REJECTED;
            result.reason = Reason('e');
            break;
    }
    return result;
}

void RegisterRules(WorldRuntime& world) {
    Require(world.RegisterRule(503, EvaluateImmediate) == ErrorCode::SUCCESS, "bind actual scalar/text rule");
    Require(world.RegisterRule(504, EvaluateLong) == ErrorCode::SUCCESS, "bind actual reservation and phase rule");
    RuleDefinition composition;
    composition.evaluator = EvaluateImmediate;
    composition.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    composition.companions.push_back([](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        result.mutations.push_back({snapshot.request.actor, 91, MutationOp::ADD, PropertyValue(i64{-2})});
        result.mutations.push_back({snapshot.request.target, 93, MutationOp::SET, PropertyValue(i64{1})});
        return result;
    });
    composition.reactions.push_back([](const ActionSnapshot& snapshot) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        const auto value = snapshot.ReadField(snapshot.request.target, 93);
        if (value.has_value() && std::get<i64>(value->StorageValue()) < 3)
            result.mutations.push_back({snapshot.request.target, 93, MutationOp::ADD, PropertyValue(i64{1})});
        return result;
    });
    composition.budget = {4, 8};
    Require(world.RegisterRuleSet(505, composition) == ErrorCode::SUCCESS, "bind finite compatible composition and reactions");
}

ActionReceipt ExpectedAction(WorldCheckpoint& expected, const ActionRequest& input,
                             RequestKind kind, ActionState state, WorldTime time,
                             char reason, u32 mutation_count, u32 rounds = 0, u32 derived = 0) {
    const bool fresh = kind != RequestKind::ADVANCE_LONG_ACTION;
    const ActionId action_id = fresh ? expected.next_action_id : input.action_id;
    const Revision revision = expected.revision + 1;
    const ActionReceipt receipt{ErrorCode::SUCCESS, action_id, revision, time, state,
                                mutation_count != 0, Reason(reason), rounds, derived};
    const ActionPhaseRecord phase{state, revision, time, mutation_count != 0, Reason(reason), rounds, derived};
    ActionRequest recorded = input;
    ActionRequest key = input;
    if (kind == RequestKind::START_LONG_ACTION) {
        key.requested_state = ActionState::PREPARED;
        recorded.action_id = action_id;
        recorded.requested_state = state;
    }
    if (fresh) {
        ActionRecord record{action_id, recorded, state, revision, time, mutation_count != 0,
                            Reason(reason), rounds, derived, {phase}};
        expected.actions.emplace(action_id, record);
        ++expected.next_action_id;
    } else {
        auto& record = expected.actions.at(action_id);
        record.request = recorded;
        record.state = state;
        record.revision = revision;
        record.time = time;
        record.effects_applied = mutation_count != 0;
        record.reason = Reason(reason);
        record.reaction_rounds = rounds;
        record.derived_event_count = derived;
        record.phases.push_back(phase);
        key = ActionRequest{};
        key.request_id = input.request_id;
        key.action_id = action_id;
        key.requested_state = state;
        key.at_time = input.at_time;
    }
    if (kind == RequestKind::START_LONG_ACTION) {
        expected.active_actions.emplace(action_id, ActiveLongAction{
            action_id, recorded, state, revision, time,
            {{{7}, 91, MutationOp::ADD, PropertyValue(i64{-3})}}});
    } else if (!fresh) {
        if (state == ActionState::COMPLETED || state == ActionState::CANCELLED)
            expected.active_actions.erase(action_id);
        else {
            expected.active_actions.at(action_id).state = state;
            expected.active_actions.at(action_id).request = recorded;
        }
    }
    expected.receipts.emplace(input.request_id, CachedRequestReceipt{kind, key, receipt});
    expected.events.push_back({expected.next_event_id, WorldEventKind::ACTION_COMMITTED, kAddress,
                               revision, time, action_id, input.rule_id, mutation_count, rounds, derived});
    ++expected.next_event_id;
    expected.revision = revision;
    expected.time = time;
    return ActionReceipt(receipt);
}

WorldCheckpoint InitialActionExpectation() {
    WorldCheckpoint point;
    point.address = kAddress;
    point.time_domain = 3;
    point.definition_version = 17;
    point.time_domain_version = 23;
    point.next_identity = 9;
    point.revision = 2;
    point.next_event_id = 3;
    point.entities.emplace(PersistentIdentity{7}, EntityState{{7}, {{91, PropertyValue(i64{20})}, {92, PropertyValue(Text('a'))}}});
    point.entities.emplace(PersistentIdentity{8}, EntityState{{8}, {{91, PropertyValue(i64{0})}, {92, PropertyValue(Text('t'))}, {93, PropertyValue(i64{0})}}});
    point.events.push_back({1, WorldEventKind::ENTITY_CREATED, kAddress, 1, 0, 0, 0, 0, 0, 0});
    point.events.push_back({2, WorldEventKind::ENTITY_CREATED, kAddress, 2, 0, 0, 0, 0, 0, 0});
    point.entities.at({7}).fields.at(91) = PropertyValue(i64{19});
    point.entities.at({8}).fields.at(91) = PropertyValue(i64{9});
    point.entities.at({8}).fields.at(92) = PropertyValue(Text('h'));
    (void)ExpectedAction(point, SubmitRequest('h', 503, 1001, 0), RequestKind::SUBMIT_ACTION,
                         ActionState::COMPLETED, 0, 's', 3);
    return point;
}

bool IsPhase(std::string_view name) {
    return name == "running" || name == "waiting" || name == "complete" || name == "cancel";
}

ActionState PhaseState(std::string_view name) {
    if (name == "running") return ActionState::RUNNING;
    if (name == "waiting") return ActionState::WAITING;
    if (name == "complete") return ActionState::COMPLETED;
    return ActionState::CANCELLED;
}

std::unique_ptr<WorldRuntime> MakeActionWorld(std::string_view name) {
    auto world = std::make_unique<WorldRuntime>(kAddress, 3, 0, 17, 23);
    Require(world->CreateEntity({7}, {{91, PropertyValue(i64{20})}, {92, PropertyValue(Text('a'))}}).Succeeded(), "create real actor");
    Require(world->CreateEntity({8}, {{91, PropertyValue(i64{0})}, {92, PropertyValue(Text('t'))}, {93, PropertyValue(i64{0})}}).Succeeded(), "create real target");
    RegisterRules(*world);
    Require(world->SubmitAction(SubmitRequest('h', 503, 1001, 0)).Succeeded(), "seed real prior action and cache");
    auto expected = InitialActionExpectation();
    if (IsPhase(name)) {
        Require(world->StartLongAction(StartRequest('p', 0)).Succeeded(), "seed actual reservation");
        expected.entities.at({7}).fields.at(91) = PropertyValue(i64{16});
        expected.entities.at({7}).fields.at(92) = PropertyValue(Text('p'));
        (void)ExpectedAction(expected, StartRequest('p', 0), RequestKind::START_LONG_ACTION,
                             ActionState::PREPARED, 0, 'p', 2);
        if (name != "running") {
            Require(world->AdvanceLongAction(2, ActionState::RUNNING, 1, 2002).Succeeded(), "seed actual running phase");
            ActionRequest running = expected.active_actions.at(2).request;
            running.request_id = 2002;
            running.at_time = 1;
            running.requested_state = ActionState::RUNNING;
            expected.entities.at({8}).fields.at(91) = PropertyValue(i64{11});
            expected.entities.at({8}).fields.at(92) = PropertyValue(Text('r'));
            (void)ExpectedAction(expected, running, RequestKind::ADVANCE_LONG_ACTION, ActionState::RUNNING, 1, 'r', 2);
        }
    }
    Require(world->ExportCheckpoint() == expected, "independent complete seed expectations including event/cache/sequence");
    Require(WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS, "seed full checkpoint is formally valid");
    return world;
}

ActionRequest RequestFor(std::string_view name, const WorldCheckpoint& before) {
    if (name == "start") return StartRequest('q');
    if (!IsPhase(name)) return SubmitRequest(name == "submit_rejected" ? 'x' : 'q', name == "submit_reaction" ? 505 : 503);
    auto request = before.active_actions.at(2).request;
    request.request_id = 2003;
    request.at_time = 2;
    request.requested_state = PhaseState(name);
    return request;
}

ActionReceipt ExpectInvocation(WorldCheckpoint& point, std::string_view name, const ActionRequest& request) {
    if (name == "start") {
        point.entities.at({7}).fields.at(91) = PropertyValue(i64{16});
        point.entities.at({7}).fields.at(92) = PropertyValue(Text('q'));
        return ExpectedAction(point, request, RequestKind::START_LONG_ACTION, ActionState::PREPARED, 2, 'p', 2);
    }
    if (!IsPhase(name)) {
        if (name == "submit_rejected")
            return ExpectedAction(point, request, RequestKind::SUBMIT_ACTION, ActionState::REJECTED, 2, 'x', 0);
        const auto resource_before = std::get<i64>(point.entities.at({7}).fields.at(91).StorageValue());
        point.entities.at({7}).fields.at(91) = PropertyValue(resource_before - (name == "submit_reaction" ? i64{3} : i64{1}));
        point.entities.at({8}).fields.at(91) = PropertyValue(i64{9});
        point.entities.at({8}).fields.at(92) = PropertyValue(Text('q'));
        if (name == "submit_reaction") point.entities.at({8}).fields.at(93) = PropertyValue(i64{3});
        return ExpectedAction(point, request, RequestKind::SUBMIT_ACTION, ActionState::COMPLETED, 2,
                               's', name == "submit_reaction" ? 7 : 3,
                               name == "submit_reaction" ? 2 : 0, name == "submit_reaction" ? 2 : 0);
    }
    char reason = 'r';
    if (name == "running") {
        point.entities.at({8}).fields.at(91) = PropertyValue(i64{11});
        point.entities.at({8}).fields.at(92) = PropertyValue(Text('r'));
    } else if (name == "waiting") {
        reason = 'w';
        point.entities.at({7}).fields.at(92) = PropertyValue(Text('w'));
        point.entities.at({8}).fields.at(91) = PropertyValue(i64{12});
    } else if (name == "complete") {
        reason = 'f';
        point.entities.at({8}).fields.at(91) = PropertyValue(i64{15});
        point.entities.at({8}).fields.at(92) = PropertyValue(Text('f'));
    } else {
        reason = 'c';
        point.entities.at({7}).fields.at(91) = PropertyValue(i64{19});
        point.entities.at({7}).fields.at(92) = PropertyValue(Text('c'));
    }
    return ExpectedAction(point, request, RequestKind::ADVANCE_LONG_ACTION, PhaseState(name), 2, reason, 2);
}

ActionReceipt InvokeCore(WorldRuntime& world, std::string_view name, const ActionRequest& request) {
    if (name == "start") return world.StartLongAction(request);
    if (IsPhase(name)) return world.AdvanceLongAction(2, PhaseState(name), 2, 2003);
    return world.SubmitAction(request);
}

ActionReceipt InvokeForward(WorldRuntime& world, const ActionRequest& request) {
    const auto receipt = world.SubmitAction(request);
    core_completed = receipt.Succeeded();
    // 此拥有型副本在核心已经返回后交付。复制失败不能回滚已成功采用的核心，必须保留缓存供同键取回。
    return ActionReceipt(receipt);
}

ActionReceipt InvokeSelected(WorldRuntime& world, std::string_view name, const ActionRequest& request) {
    // MSVC 的同型 prvalue 条件表达式在核心已返回后另作复制；显式分发保持
    // 核心扫描的边界，真正的外层副本仍由 forward 阶段标记并独立检查。
    if (name == "forward") return InvokeForward(world, request);
    return InvokeCore(world, name, request);
}

void SameBoundary(const WorldCheckpoint& actual, const WorldCheckpoint& expected, const char* reason) {
    if (actual != expected) {
        std::fprintf(stderr, "BOUNDARY_DIFF entities=%d actions=%d active=%d receipts=%d events=%d time=%d revision=%d"
                     " next_identity=%d next_action=%d next_event=%d\n",
            actual.entities != expected.entities, actual.actions != expected.actions,
            actual.active_actions != expected.active_actions, actual.receipts != expected.receipts,
            actual.events != expected.events, actual.time != expected.time, actual.revision != expected.revision,
            actual.next_identity != expected.next_identity, actual.next_action_id != expected.next_action_id,
            actual.next_event_id != expected.next_event_id);
        std::fprintf(stderr, "BOUNDARY_VALUES expected_revision=%llu actual_revision=%llu expected_time=%lld actual_time=%lld"
                     " expected_next_identity=%llu actual_next_identity=%llu expected_next_action=%llu actual_next_action=%llu"
                     " expected_next_event=%llu actual_next_event=%llu expected_events=%zu actual_events=%zu\n",
            static_cast<unsigned long long>(expected.revision), static_cast<unsigned long long>(actual.revision),
            static_cast<long long>(expected.time), static_cast<long long>(actual.time),
            static_cast<unsigned long long>(expected.next_identity), static_cast<unsigned long long>(actual.next_identity),
            static_cast<unsigned long long>(expected.next_action_id), static_cast<unsigned long long>(actual.next_action_id),
            static_cast<unsigned long long>(expected.next_event_id), static_cast<unsigned long long>(actual.next_event_id),
            expected.events.size(), actual.events.size());
    }
    Require(actual == expected, reason);
}

void ScanAction(std::string_view name, bool single, std::size_t selected) {
    auto baseline = MakeActionWorld(name);
    const auto before = baseline->ExportCheckpoint();
    const auto request = RequestFor(name, before);
    auto expected = before;
    const auto expected_receipt = ExpectInvocation(expected, name, request);
    Require(WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS, "independent successful boundary is valid");
    Arm(std::numeric_limits<std::size_t>::max());
    const auto measured = InvokeSelected(*baseline, name, request);
    armed = false;
    const auto count = allocation_calls;
    Require(measured == expected_receipt, "measured receipt matches independent reason/state/revision/effect counts");
    SameBoundary(baseline->ExportCheckpoint(), expected, "measured complete result matches independent expected checkpoint");
    Require(count > 0, "actual owning allocation points were measured");
    std::printf("measured stage=%s allocations=%zu reason_bytes=%zu\n", stage, count, measured.reason.size());
    Require(!single || selected <= count, "selected offset is within measured points or final success sentinel");
    std::size_t forward_failures = 0;
    for (current_offset = single ? selected : 0; current_offset <= (single ? selected : count); ++current_offset) {
        auto world = MakeActionWorld(name);
        SameBoundary(world->ExportCheckpoint(), before, "fresh scan source equals complete seed");
        bool success = false;
        bool threw = false;
        auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        Arm(current_offset);
        try {
            const auto receipt = InvokeSelected(*world, name, request);
            armed = false;
            success = receipt.Succeeded();
            code = receipt.error_code;
            if (success) Require(receipt == expected_receipt, "successful injected invocation has complete expected receipt");
        } catch (const std::bad_alloc&) { armed = false; threw = true; }
        catch (...) { armed = false; Require(false, "only documented bad_alloc may escape the tested owning path"); }
        armed = false;
        Require((injected && !success && (threw || code != ErrorCode::SUCCESS)) ||
                (!injected && success && !threw), "every reached allocation fault propagates or returns an explicit error");
        const bool adopted_forward = name == "forward" && core_completed;
        SameBoundary(world->ExportCheckpoint(), success || adopted_forward ? expected : before,
                     adopted_forward ? "external copy failure retains already adopted core" : "core failure preserves entire old checkpoint");
        if (adopted_forward && !success) ++forward_failures;
        const auto retry = InvokeCore(*world, name, request);
        Require(retry == expected_receipt, "same key retries failed core or fetches successful core cache");
        SameBoundary(world->ExportCheckpoint(), expected, "retry adopts exactly the independently expected complete boundary");
        const auto duplicate = InvokeCore(*world, name, request);
        Require(duplicate == expected_receipt, "duplicate has the same full cached receipt");
        SameBoundary(world->ExportCheckpoint(), expected, "duplicate never recharges/refunds/appends history/advances sequences");
        if (name == "start") {
            auto normalized = request;
            normalized.requested_state = ActionState::PREPARED;
            Require(world->StartLongAction(normalized) == expected_receipt, "PROPOSED/PREPARED startup keys are equivalent");
            SameBoundary(world->ExportCheckpoint(), expected, "normalized duplicate preserves every boundary member");
            normalized.parameters = Text('z');
            Require(world->StartLongAction(normalized).error_code == ErrorCode::ERR_WORLD_REQUEST_CONFLICT,
                    "same startup key with different content conflicts");
            SameBoundary(world->ExportCheckpoint(), expected, "startup key conflict does not alter history or reservation");
        }
        if (single || current_offset == count) break;
    }
    if (name == "forward" && !single) Require(forward_failures > 0, "long successful reason exercises post-core external copy failure");
    std::printf("PASS stage=%s offsets=%zu complete_checkpoint_retained=1 retry_idempotent=1 forward_failures=%zu\n",
                stage, single ? 1 : count, forward_failures);
}

std::unique_ptr<WorldRuntime> MakeEntityWorld(bool low_cursor, bool exhausted) {
    auto world = std::make_unique<WorldRuntime>(WorldAddress{631, 4}, 2, 0, 13, 19);
    Require(world->CreateEntity({1}, {{41, PropertyValue(i64{5})}, {42, PropertyValue(Text('a'))}}).Succeeded(), "real creation seed one");
    Require(world->CreateEntity({2}, {{41, PropertyValue(i64{7})}, {42, PropertyValue(Text('b'))}}).Succeeded(), "real creation seed two");
    auto source = world->ExportCheckpoint();
    Require(source.entities.size() == 2 && source.events.size() == 2 && source.revision == 2 &&
            source.next_identity == 3 && source.next_event_id == 3, "entity seed identity/revision/event sequences");
    if (low_cursor) source.next_identity = 1;
    if (exhausted) {
        source.revision = std::numeric_limits<Revision>::max();
        source.events.back().revision = source.revision;
    }
    Require(WorldRuntime::CheckCheckpoint(source) == ErrorCode::SUCCESS, "low cursor/max revision are valid restored inputs");
    if (low_cursor || exhausted) {
        Require(world->RestoreCheckpoint(source) == ErrorCode::SUCCESS, "formal restore owns the unusual valid boundary");
        SameBoundary(world->ExportCheckpoint(), source, "formal restored input remains exact");
    }
    return world;
}

void EntityRefusal(std::string_view name) {
    const bool exhausted = name == "create_revision_exhausted";
    auto world = MakeEntityWorld(true, exhausted);
    const auto before = world->ExportCheckpoint();
    const std::map<u32, PropertyValue> fields = exhausted
        ? std::map<u32, PropertyValue>{{41, PropertyValue(i64{11})}, {42, PropertyValue(Text('c'))}}
        : std::map<u32, PropertyValue>{{41, name == "create_nonfinite" ?
            PropertyValue(std::numeric_limits<f64>::infinity()) : PropertyValue()}};
    const auto result = world->CreateEntity({}, fields);
    Require(!result.Succeeded() && result.error_code == (exhausted ? ErrorCode::ERR_WORLD_REVISION_EXHAUSTED :
        ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE), "explicit invalid-value/exhausted-revision refusal");
    SameBoundary(world->ExportCheckpoint(), before, "refusal never consumes low identity cursor or modifies any record");
    const auto repeated = world->CreateEntity({}, fields);
    Require(repeated.error_code == result.error_code, "repeated refusal reports same defined reason");
    SameBoundary(world->ExportCheckpoint(), before, "repeated refusal protects complete old boundary");
    if (!exhausted) {
        const auto retry = world->CreateEntity({}, {{41, PropertyValue(i64{11})}});
        Require(retry.Succeeded() && retry.identity == PersistentIdentity{3} && retry.revision == 3,
                "valid retry finds original first free identity after rejected low-cursor request");
    }
    std::printf("PASS stage=%s full_refusal_boundary_retained=1\n", stage);
}

void ScanEntity(std::string_view name, bool single, std::size_t selected) {
    const bool low = name == "create_low_cursor";
    const PersistentIdentity requested = name == "create_explicit" ? PersistentIdentity{9} : PersistentIdentity{};
    const PersistentIdentity expected_identity = requested.IsValid() ? requested : PersistentIdentity{3};
    const std::map<u32, PropertyValue> fields{{41, PropertyValue(i64{11})}, {42, PropertyValue(Text('c'))}};
    auto measured_world = MakeEntityWorld(low, false);
    const auto before = measured_world->ExportCheckpoint();
    auto expected = before;
    expected.entities.emplace(expected_identity, EntityState{expected_identity, fields});
    expected.next_identity = requested.IsValid() ? 10 : 4;
    expected.revision = 3;
    expected.events.push_back({3, WorldEventKind::ENTITY_CREATED, before.address, 3, 0, 0, 0, 0, 0, 0});
    expected.next_event_id = 4;
    Arm(std::numeric_limits<std::size_t>::max());
    const auto measured = measured_world->CreateEntity(requested, fields);
    armed = false;
    const auto count = allocation_calls;
    Require(measured.Succeeded() && measured.identity == expected_identity && measured.revision == 3,
            "independent successful creation receipt");
    SameBoundary(measured_world->ExportCheckpoint(), expected, "independent full creation expected fields/events/sequences");
    Require(count > 0 && (!single || selected <= count), "creation scans real measured allocation points");
    std::printf("measured stage=%s allocations=%zu identity=%llu\n", stage, count,
                static_cast<unsigned long long>(expected_identity.value));
    for (current_offset = single ? selected : 0; current_offset <= (single ? selected : count); ++current_offset) {
        auto world = MakeEntityWorld(low, false);
        bool success = false;
        bool threw = false;
        auto code = ErrorCode::ERR_WORLD_ALLOCATION_FAILED;
        Arm(current_offset);
        try {
            const auto receipt = world->CreateEntity(requested, fields);
            armed = false;
            success = receipt.Succeeded();
            code = receipt.error_code;
            if (success) Require(receipt.identity == expected_identity && receipt.revision == 3, "success identity/revision exact");
        } catch (const std::bad_alloc&) { armed = false; threw = true; }
        catch (...) { armed = false; Require(false, "only bad_alloc escapes creation ownership preparation"); }
        armed = false;
        Require((injected && !success && (threw || code != ErrorCode::SUCCESS)) || (!injected && success && !threw),
                "every create allocation fault propagates or returns an explicit error");
        SameBoundary(world->ExportCheckpoint(), success ? expected : before, "create fault preserves complete old boundary");
        if (!success) {
            const auto retry = world->CreateEntity(requested, fields);
            Require(retry.Succeeded() && retry.identity == expected_identity && retry.revision == 3, "same creation retries original identity");
            SameBoundary(world->ExportCheckpoint(), expected, "creation retry adopts exactly one full expected boundary");
        }
        // CreateEntity 没有幂等请求键：显式重复冲突；自动成功后再调用会依法创建下一个实体。
        const auto duplicate = world->CreateEntity(expected_identity, fields);
        Require(!duplicate.Succeeded() && duplicate.error_code == ErrorCode::ERR_WORLD_MUTATION_CONFLICT,
                "existing explicit identity refuses without a second entity/event");
        SameBoundary(world->ExportCheckpoint(), expected, "explicit repeated identity keeps complete successful boundary");
        if (single || current_offset == count) break;
    }
    std::printf("PASS stage=%s offsets=%zu complete_checkpoint_retained=1 retry_identity_retained=1\n", stage, single ? 1 : count);
}

PropertyValue ConstructProperty(std::string_view name, std::string& source) {
    if (name == "string_lvalue") return PropertyValue(static_cast<const std::string&>(source));
    if (name == "string_mutable_lvalue") return PropertyValue(source);
    if (name == "string_rvalue") return PropertyValue(std::move(source));
    return PropertyValue(std::string(kTextSize, 'v'));
}

void VerifyProperty(const PropertyValue& value) {
    Require(value.Kind() == PropertyValueKind::TEXT && value.IsPresent(), "constructed property owns a present text");
    Require(std::get<std::string>(value.StorageValue()) == Text('v'), "constructed property owns all independently expected long bytes");
}

void ScanProperty(std::string_view name, bool single, std::size_t selected) {
    std::string baseline_source = Text('v');
    active_source = &baseline_source;
    Arm(std::numeric_limits<std::size_t>::max());
    const auto measured = ConstructProperty(name, baseline_source);
    armed = false;
    const auto count = allocation_calls;
    VerifyProperty(measured);
    const bool baseline_retained = baseline_source == Text('v');
    // 未修 rvalue 基线会消费来源，先记录而不提前退出，让 Debug 第0点的真实 noexcept 终止仍被扫描并保存。
    std::printf("measured stage=%s allocations=%zu baseline_source_retained=%d\n", stage, count, baseline_retained);
    Require(count > 0 && (!single || selected <= count), "property construction scans actual owning allocations");
    for (current_offset = single ? selected : 0; current_offset <= (single ? selected : count); ++current_offset) {
        std::string source = Text('v');
        active_source = &source;
        bool success = false;
        bool threw = false;
        Arm(current_offset);
        try {
            const auto value = ConstructProperty(name, source);
            armed = false;
            VerifyProperty(value);
            success = true;
        } catch (const std::bad_alloc&) { armed = false; threw = true; }
        catch (...) { armed = false; Require(false, "only documented bad_alloc escapes string construction expression"); }
        armed = false;
        Require((injected && threw && !success) || (!injected && success && !threw), "string allocation fault reaches outer catch");
        Require(source == Text('v'), "string source retained after success and allocation failure including rvalue");
        const auto retry = ConstructProperty(name, source);
        VerifyProperty(retry);
        Require(source == Text('v'), "same string retries without consumption");
        if (single || current_offset == count) break;
    }
    active_source = nullptr;
    Require(baseline_retained, "measured successful string construction keeps source bytes");
    std::printf("PASS stage=%s offsets=%zu source_success_and_failure_retained=1\n", stage, single ? 1 : count);
}

bool SameTransfer(const ActionEvaluation& left, const ActionEvaluation& right) {
    return left.state == right.state && left.mutations == right.mutations &&
        left.reservation_mutations == right.reservation_mutations && left.resulting_time == right.resulting_time &&
        left.reason == right.reason;
}

bool SameTransfer(const RuleEvaluationTrace& left, const RuleEvaluationTrace& right) {
    return SameTransfer(left.evaluation, right.evaluation) && left.error_code == right.error_code &&
        left.reason == right.reason && left.reaction_rounds == right.reaction_rounds &&
        left.derived_event_count == right.derived_event_count;
}

template<class Value>
bool SameTransfer(const Value& left, const Value& right) { return left == right; }

template<class Value>
Value Transfer(Value& source, std::string_view mode) {
    if (mode == "copy") return Value(static_cast<const Value&>(source));
    if (mode == "rvalue") return Value(std::move(source));
    Value local(source);
    return local;
}

template<class Value>
void ScanTransferValue(const Value& original, bool single, std::size_t selected) {
    for (const auto mode : {"copy", "rvalue", "local_return"}) {
        if (requested_transfer_mode != "all" && requested_transfer_mode != mode) continue;
        transfer_mode = mode;
        Value measured_source(original);
        Arm(std::numeric_limits<std::size_t>::max());
        const auto measured = Transfer(measured_source, mode);
        armed = false;
        const auto count = allocation_calls;
        Require(SameTransfer(measured, original), "owning transfer baseline preserves every public destination field");
        const bool baseline_retained = SameTransfer(measured_source, original);
        std::printf("measured stage=%s mode=%s allocations=%zu baseline_source_retained=%d\n",
                    stage, mode, count, baseline_retained);
        Require(count > 0 && (!single || selected <= count), "nonempty public transfer scans actual allocations");
        // 与字符串同样先保留未修基线的消费事实，再实际运行失败点，不能跳过 Debug noexcept 终止。
        for (current_offset = single ? selected : 0; current_offset <= (single ? selected : count); ++current_offset) {
            Value source(original);
            bool success = false;
            bool threw = false;
            Arm(current_offset);
            try {
                const auto value = Transfer(source, mode);
                armed = false;
                Require(SameTransfer(value, original), "successful transfer delivers all nonempty public fields");
                success = true;
            } catch (const std::bad_alloc&) { armed = false; threw = true; }
            catch (...) { armed = false; Require(false, "public owning transfer only propagates bad_alloc"); }
            armed = false;
            Require((injected && threw && !success) || (!injected && success && !threw),
                    "each public transfer allocation fault is catchable rather than terminating");
            Require(SameTransfer(source, original), "copy/rvalue/local-return retain full source on success and failure");
            const auto retry = Transfer(source, mode);
            Require(SameTransfer(retry, original) && SameTransfer(source, original), "same owning source retries intact");
            if (single || current_offset == count) break;
        }
        Require(baseline_retained, "successful measured public rvalue transfer keeps original source");
        std::printf("PASS stage=%s mode=%s offsets=%zu source_retained=1 all_public_fields_retained=1\n",
                    stage, mode, single ? 1 : count);
    }
    transfer_mode = "none";
}

void ScanTransfer(std::string_view name, bool single, std::size_t selected) {
    auto world = MakeActionWorld("waiting");
    auto before = world->ExportCheckpoint();
    const auto reaction_request = SubmitRequest('q', 505);
    auto reaction_expected = before;
    const auto reaction_receipt = ExpectInvocation(reaction_expected, "submit_reaction", reaction_request);
    Require(world->SubmitAction(reaction_request) == reaction_receipt, "real reaction source has nonzero trace counters");
    SameBoundary(world->ExportCheckpoint(), reaction_expected, "reaction transfer source independently checks full adopted boundary");
    before = world->ExportCheckpoint();
    const auto& record = before.actions.at(3);
    if (name == "transfer_request") {
        auto request = before.active_actions.at(2).request;
        request.expected_revision = before.revision;
        ScanTransferValue(request, single, selected);
    }
    else if (name == "transfer_receipt") ScanTransferValue(before.receipts.at(1002).receipt, single, selected);
    else if (name == "transfer_phase") ScanTransferValue(record.phases.back(), single, selected);
    else if (name == "transfer_record") ScanTransferValue(record, single, selected);
    else if (name == "transfer_active") ScanTransferValue(before.active_actions.at(2), single, selected);
    else {
        ActionSnapshot snapshot;
        static_cast<WorldSnapshot&>(snapshot) = world->Snapshot();
        snapshot.time = 2;
        snapshot.request = StartRequest('p', 2);
        snapshot.request.requested_state = ActionState::PREPARED;
        const auto evaluated = EvaluateLong(snapshot);
        Require(evaluated.mutations.size() == 1 && evaluated.reservation_mutations.size() == 1 &&
                evaluated.reason == Reason('p'), "actual finite evaluator supplies nonempty transfer source");
        if (name == "transfer_evaluation") ScanTransferValue(evaluated, single, selected);
        else {
            RuleEvaluationTrace evaluation_trace;
            evaluation_trace.evaluation = evaluated;
            // 独立待交付诊断值，不写回运行时；非默认字段能区分漏复制的实现。
            evaluation_trace.error_code = ErrorCode::ERR_WORLD_REACTION_BUDGET_EXCEEDED;
            evaluation_trace.reason = record.reason;
            evaluation_trace.reaction_rounds = record.reaction_rounds;
            evaluation_trace.derived_event_count = record.derived_event_count;
            ScanTransferValue(evaluation_trace, single, selected);
        }
    }
    SameBoundary(world->ExportCheckpoint(), before, "public value transfer never modifies source runtime authority");
}

constexpr std::array kStages{
    "submit", "start", "running", "waiting", "complete", "cancel", "forward", "submit_reaction", "submit_rejected",
    "create_auto", "create_explicit", "create_low_cursor", "create_invalid", "create_nonfinite", "create_revision_exhausted",
    "string_lvalue", "string_mutable_lvalue", "string_prvalue", "string_rvalue",
    "transfer_request", "transfer_evaluation", "transfer_receipt", "transfer_phase",
    "transfer_record", "transfer_active", "transfer_trace"};

void Run(std::string_view name, bool single, std::size_t selected) {
    if (name.starts_with("transfer_")) ScanTransfer(name, single, selected);
    else if (name.starts_with("string_")) ScanProperty(name, single, selected);
    else if (name == "create_invalid" || name == "create_nonfinite" || name == "create_revision_exhausted") EntityRefusal(name);
    else if (name.starts_with("create_")) ScanEntity(name, single, selected);
    else ScanAction(name, single, selected);
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string_view selected_stage = argc > 1 ? argv[1] : "all";
    const bool single = argc > 2 && std::string_view(argv[2]) != "all";
    std::size_t selected = 0;
    if (single) {
        char* end = nullptr;
        errno = 0;
        const auto value = std::strtoull(argv[2], &end, 10);
        if (end == argv[2] || *end != '\0' || argv[2][0] == '-' || errno == ERANGE ||
            value > std::numeric_limits<std::size_t>::max()) return 2;
        selected = static_cast<std::size_t>(value);
    }
    for (int i = 3; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        if (argument == "trace") trace = true;
        else if (argument == "copy" || argument == "rvalue" || argument == "local_return") requested_transfer_mode = argument;
        else return 2;
    }
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE stage=%s mode=%s offset=%zu calls=%zu injected=%d source_size=%zu\n",
                     stage, transfer_mode, current_offset, allocation_calls, injected,
                     active_source == nullptr ? 0 : active_source->size());
        std::_Exit(86);
    });
    if ((selected_stage == "all" || selected_stage == "transfers") && single) return 2;
    bool found = false;
    for (const auto name : kStages) {
        if (selected_stage != "all" && selected_stage != name &&
            !(selected_stage == "transfers" && std::string_view(name).starts_with("transfer_"))) continue;
        found = true;
        stage = name;
        current_offset = 0;
        Run(name, single, selected);
    }
    if (!found) {
        std::fprintf(stderr, "usage: test_world_action_allocation [all|transfers|stage] [allocation_offset|all] [trace] [copy|rvalue|local_return]\n");
        return 2;
    }
    std::printf("checks=%zu failures=0 stages=%zu\n", checks,
                selected_stage == "all" ? kStages.size() : selected_stage == "transfers" ? std::size_t{7} : std::size_t{1});
    return 0;
}
