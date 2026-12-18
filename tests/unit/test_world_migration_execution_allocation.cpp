#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_allocation_fixtures.hpp"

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
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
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
#define WORLDLOOM_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size) {
    Observe();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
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
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) { return ::operator new(size, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, const std::nothrow_t&) noexcept { ::operator delete[](value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete(value, alignment); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept { ::operator delete[](value, alignment); }
#undef WORLDLOOM_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
namespace allocation = worldloom::tests::migration_execution_allocation;
void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr, "FAIL stage=%s mode=%s offset=%zu injected=%d calls=%zu reason=%s\n",
            stage, mode, offset, injected, calls, reason);
        std::exit(1);
    }
}
bool Equal(std::span<const u8> left, std::span<const u8> right) {
    return std::equal(left.begin(), left.end(), right.begin(), right.end());
}
WorldMigrationExecutionUse ExpectedUse(const WorldMigrationExecutor& executor) {
    Require(!executor.valueless_by_exception(), "实际执行器variant保持闭合类型");
    if (std::holds_alternative<WorldMigrationGlobalExecutor>(executor)) return WorldMigrationExecutionUse::GLOBAL;
    if (std::holds_alternative<WorldMigrationFieldExecutor>(executor)) return WorldMigrationExecutionUse::FIELD;
    if (std::holds_alternative<WorldMigrationInverseExecutor>(executor)) return WorldMigrationExecutionUse::INVERSE;
    if (std::holds_alternative<WorldMigrationQueryExecutor>(executor)) return WorldMigrationExecutionUse::QUERY;
    if (std::holds_alternative<WorldMigrationRecoveryExecutor>(executor)) return WorldMigrationExecutionUse::RECOVERY;
    Require(std::holds_alternative<WorldMigrationTypedQueryExecutor>(executor), "新增执行器只映射显式typed用途");
    return WorldMigrationExecutionUse::TYPED_QUERY;
}
bool ReportEqual(const WorldMigrationExecutionReport& left, const WorldMigrationExecutionReport& right) {
    return left.plan_sha256 == right.plan_sha256 && left.approved_items == right.approved_items &&
        left.reservation_actions_checked == right.reservation_actions_checked && left.source_restored == right.source_restored &&
        left.target_restored == right.target_restored && left.replayed_source_requests == right.replayed_source_requests &&
        left.replayed_target_requests == right.replayed_target_requests &&
        std::equal(left.executions.begin(), left.executions.end(), right.executions.begin(), right.executions.end(),
            [](const auto& a, const auto& b) { return a.reference == b.reference && a.use == b.use; }) &&
        std::equal(left.rules.begin(), left.rules.end(), right.rules.begin(), right.rules.end(),
            [](const auto& a, const auto& b) { return a.selector == b.selector && a.origin == b.origin && a.is_target_default == b.is_target_default; }) &&
        std::equal(left.queries.begin(), left.queries.end(), right.queries.begin(), right.queries.end(),
            [](const auto& a, const auto& b) { return a.reference == b.reference && a.run == b.run && a.result == b.result; }) &&
        std::equal(left.typed_queries.begin(), left.typed_queries.end(), right.typed_queries.begin(), right.typed_queries.end(),
            [](const auto& a, const auto& b) { return a.reference == b.reference && a.run == b.run && a.result == b.result; }) &&
        std::equal(left.specifications.begin(), left.specifications.end(), right.specifications.begin(), right.specifications.end(),
            [](const auto& a, const auto& b) { return a.reference == b.reference && a.use == b.use && a.bytes == b.bytes; }) &&
        std::equal(left.decisions.begin(), left.decisions.end(), right.decisions.begin(), right.decisions.end(),
            [](const auto& a, const auto& b) { return a.item == b.item && a.reference == b.reference && a.bytes == b.bytes; });
}
bool DefinitionMetadataEqual(const RuleDefinition& left, const RuleDefinition& right) {
    const auto same_callback_type = [](const auto& a, const auto& b) {
        return bool(a) == bool(b) && a.target_type() == b.target_type();
    };
    return left.source == right.source && left.composition == right.composition &&
        left.budget.max_reaction_rounds == right.budget.max_reaction_rounds &&
        left.budget.max_derived_events == right.budget.max_derived_events && same_callback_type(left.evaluator, right.evaluator) &&
        std::equal(left.companions.begin(), left.companions.end(), right.companions.begin(), right.companions.end(), same_callback_type) &&
        std::equal(left.reactions.begin(), left.reactions.end(), right.reactions.begin(), right.reactions.end(), same_callback_type);
}
bool InputMetadataEqual(const WorldMigrationExecutionInputs& left, const WorldMigrationExecutionInputs& right) {
    return std::equal(left.registrations.begin(), left.registrations.end(), right.registrations.begin(), right.registrations.end(),
        [](const auto& a, const auto& b) {
            if (a.reference != b.reference || a.specification != b.specification || a.executor.index() != b.executor.index()) return false;
            return std::visit([&](const auto& actual) {
                const auto& expected = std::get<std::decay_t<decltype(actual)>>(b.executor);
                return bool(actual.execute) == bool(expected.execute) && actual.execute.target_type() == expected.execute.target_type();
            }, a.executor);
        }) && std::equal(left.decisions.begin(), left.decisions.end(), right.decisions.begin(), right.decisions.end(),
            [](const auto& a, const auto& b) { return a.reference == b.reference && a.document == b.document; }) &&
        std::equal(left.defaults.begin(), left.defaults.end(), right.defaults.begin(), right.defaults.end(),
            [](const auto& a, const auto& b) {
                if (a.rule_id != b.rule_id || a.selection.index() != b.selection.index()) return false;
                if (const auto* actual = std::get_if<WorldMigrationCapturedRuleSelection>(&a.selection))
                    return actual->source == std::get<WorldMigrationCapturedRuleSelection>(b.selection).source;
                return DefinitionMetadataEqual(std::get<WorldMigrationNewRuleSelection>(a.selection).definition,
                    std::get<WorldMigrationNewRuleSelection>(b.selection).definition);
            }) && std::equal(left.historical.begin(), left.historical.end(), right.historical.begin(), right.historical.end(),
                [](const auto& a, const auto& b) { return a.rule_id == b.rule_id && DefinitionMetadataEqual(a.definition, b.definition); });
}
bool SameView(const std::optional<WorldRuleDefinitionView>& left, const std::optional<WorldRuleDefinitionView>& right) {
    if (left.has_value() != right.has_value()) return false;
    return !left || (left->source == right->source && left->composition == right->composition &&
        left->budget.max_reaction_rounds == right->budget.max_reaction_rounds &&
        left->budget.max_derived_events == right->budget.max_derived_events &&
        left->companion_count == right->companion_count && left->reaction_count == right->reaction_count);
}
struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> bytes, first, last;
    const WorldMigrationSourceDescriptor* descriptor_pointer;
    const WorldCheckpoint* checkpoint_pointer;
    const u8* bytes_pointer;
    const u8* first_pointer = nullptr;
    const u8* last_pointer = nullptr;
    explicit SavedSource(const WorldMigrationSource& value)
        : descriptor(*value.Describe()), checkpoint(*value.Checkpoint()),
          bytes(value.CheckpointBytes().begin(), value.CheckpointBytes().end()), descriptor_pointer(value.Describe()),
          checkpoint_pointer(value.Checkpoint()), bytes_pointer(value.CheckpointBytes().data()) {
        if (const auto frame = value.FirstFrame()) { first.assign(frame->bytes.begin(), frame->bytes.end()); first_pointer = frame->bytes.data(); }
        if (const auto frame = value.LastFrame()) { last.assign(frame->bytes.begin(), frame->bytes.end()); last_pointer = frame->bytes.data(); }
    }
    void Check(const WorldMigrationSource& value, bool identity = true) const {
        Require(value.HasValue() && *value.Describe() == descriptor && *value.Checkpoint() == checkpoint &&
            Equal(value.CheckpointBytes(), bytes), "原档完整描述检查点及实际WLC保持");
        const auto a = value.FirstFrame(), b = value.LastFrame();
        Require(a.has_value() == !first.empty() && b.has_value() == !last.empty(), "原档首末帧可见状态保持");
        if (a) Require(Equal(a->bytes, first) && Equal(b->bytes, last), "原档首末完整WLJ字节保持");
        if (identity) {
            Require(value.Describe() == descriptor_pointer && value.Checkpoint() == checkpoint_pointer &&
                value.CheckpointBytes().data() == bytes_pointer, "原档拥有对象和原字节借用地址保持");
            if (a) Require(a->bytes.data() == first_pointer && b->bytes.data() == last_pointer,
                "原档首末借用地址保持");
        }
    }
};
struct SavedPrepared {
    WorldCheckpoint source, target;
    SavedSource original, segment;
    WorldMigrationLinkDocument link;
    WorldMigrationExecutionReport report;
    std::vector<u8> plan, link_plan;
    const WorldCheckpoint* source_pointer;
    const WorldCheckpoint* target_pointer;
    const WorldMigrationExecutionReport* report_pointer;
    const WorldMigrationLink* link_pointer;
    const WorldMigrationLinkDocument* link_document_pointer;
    const u8* plan_pointer;
    const u8* link_plan_pointer;
    explicit SavedPrepared(const WorldPreparedMigration& value)
        : source(*value.SourceCheckpoint()), target(*value.TargetCheckpoint()), original(*value.Source()), segment(*value.TargetSegment()),
          link(*value.Link()->Describe()), report(*value.Report()), plan(value.PlanBytes().begin(), value.PlanBytes().end()),
          link_plan(value.Link()->PlanBytes().begin(), value.Link()->PlanBytes().end()), source_pointer(value.SourceCheckpoint()),
          target_pointer(value.TargetCheckpoint()), report_pointer(value.Report()), link_pointer(value.Link()),
          link_document_pointer(value.Link()->Describe()), plan_pointer(value.PlanBytes().data()), link_plan_pointer(value.Link()->PlanBytes().data()) {}
    void Check(const WorldPreparedMigration& value) const {
        Require(value.HasValue() && *value.SourceCheckpoint() == source && *value.TargetCheckpoint() == target &&
            *value.Link()->Describe() == link && ReportEqual(*value.Report(), report) && Equal(value.PlanBytes(), plan) &&
            Equal(value.Link()->PlanBytes(), link_plan), "非空旧Prepared全部边界计划关联及报告保持");
        Require(value.SourceCheckpoint() == source_pointer && value.TargetCheckpoint() == target_pointer &&
            value.Report() == report_pointer && value.Link() == link_pointer && value.Link()->Describe() == link_document_pointer &&
            value.PlanBytes().data() == plan_pointer && value.Link()->PlanBytes().data() == link_plan_pointer,
            "旧Prepared拥有对象和全部借用入口保持");
        original.Check(*value.Source());
        segment.Check(*value.TargetSegment());
    }
};
enum class Operation { Capture, Encode, Decode, Scope, Binding, Prepare };
enum class Rejection { None, Binding, History, Recovery, Query, Decision, HostReject, HostThrow, StaleBinding };
struct Case { const char* name; Operation operation; bool diagnostic = false; Rejection rejection = Rejection::None; bool alias = false; };
constexpr std::array cases{
    Case{"capture", Operation::Capture}, Case{"capture_diagnostic", Operation::Capture, true},
    Case{"decision_encode", Operation::Encode}, Case{"decision_encode_diagnostic", Operation::Encode, true},
    Case{"decision_decode", Operation::Decode}, Case{"decision_decode_diagnostic", Operation::Decode, true},
    Case{"decision_scope", Operation::Scope}, Case{"decision_scope_diagnostic", Operation::Scope, true},
    Case{"decision_binding", Operation::Binding}, Case{"decision_binding_diagnostic", Operation::Binding, true},
    Case{"decision_binding_rejected", Operation::Binding, true, Rejection::Binding},
    Case{"prepare", Operation::Prepare}, Case{"prepare_diagnostic", Operation::Prepare, true},
    Case{"prepare_alias", Operation::Prepare, true, Rejection::None, true},
    Case{"prepare_missing_history", Operation::Prepare, true, Rejection::History},
    Case{"prepare_absent_recovery", Operation::Prepare, true, Rejection::Recovery},
    Case{"prepare_wrong_query", Operation::Prepare, true, Rejection::Query},
    Case{"prepare_wrong_decision", Operation::Prepare, true, Rejection::Decision},
    Case{"prepare_host_rejected", Operation::Prepare, true, Rejection::HostReject},
    Case{"prepare_host_thrown", Operation::Prepare, true, Rejection::HostThrow},
    Case{"prepare_stale_binding", Operation::Prepare, true, Rejection::StaleBinding}
};
ErrorCode Expected(const Case& test) {
    switch (test.rejection) {
        case Rejection::None: return ErrorCode::SUCCESS;
        case Rejection::History: return ErrorCode::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND;
        case Rejection::HostReject: return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        case Rejection::HostThrow: return ErrorCode::ERR_WORLD_MIGRATION_EXECUTION_FAILED;
        case Rejection::StaleBinding: return ErrorCode::ERR_WORLD_STALE_REVISION;
        case Rejection::Binding: case Rejection::Recovery: case Rejection::Query: case Rejection::Decision:
            return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
    }
    std::abort();
}
void Change(const Case& test, allocation::Scenario& value) {
    if (test.rejection == Rejection::History) value.inputs.historical.clear();
    if (test.rejection == Rejection::Recovery)
        std::get<WorldMigrationRecoveryExecutor>(value.inputs.registrations[1].executor).execute =
            [](std::span<const u8>, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*) { return ErrorCode::SUCCESS; };
    if (test.rejection == Rejection::Query)
        std::get<WorldMigrationQueryExecutor>(value.inputs.registrations[2].executor).execute =
            [](const WorldCheckpoint&, const WorldCheckpoint&, const WorldMigrationQuery&,
                std::optional<WorldMigrationQueryValue>* output, std::string*) {
                output->emplace(WorldMigrationQueryValue{WorldMigrationQueryState::UNSUPPORTED, std::nullopt});
                return ErrorCode::SUCCESS;
            };
    if (test.rejection == Rejection::Binding || test.rejection == Rejection::Decision) {
        std::get<WorldMigrationDecisionSourceField>(value.decision.conditions.front()).expected = PropertyValue(false);
        value.BindDecision();
        value.inputs.decisions.front() = {*value.plan.manual_items.front().decision, value.decision_bytes};
    }
    if (test.rejection == Rejection::HostReject)
        std::get<WorldMigrationGlobalExecutor>(value.inputs.registrations.front().executor).execute =
            [](const WorldCheckpoint&, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*) {
                return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
            };
    if (test.rejection == Rejection::HostThrow)
        std::get<WorldMigrationGlobalExecutor>(value.inputs.registrations.front().executor).execute =
            [](const WorldCheckpoint&, const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>*, std::string*) -> ErrorCode {
                throw std::runtime_error("host rejected migration allocation fixture");
            };
    if (test.rejection == Rejection::StaleBinding) {
        const auto original = std::get<WorldMigrationGlobalExecutor>(value.inputs.registrations.front().executor);
        auto* owner = value.owner.get();
        auto* changed = &value.external_binding_changed;
        std::get<WorldMigrationGlobalExecutor>(value.inputs.registrations.front().executor).execute =
            [original, owner, changed](const WorldCheckpoint& before, const WorldMigrationPlanDocument& plan,
                std::optional<WorldCheckpoint>* output, std::string* error) {
                const auto code = owner->RegisterRuleSet(99, execution::Counter(4, 3));
                if (code != ErrorCode::SUCCESS) return code;
                *changed = true;
                return original.execute(before, plan, output, error);
            };
    }
}
void PrepareOld(allocation::Scenario& input, WorldPreparedMigration& output) {
    std::string error;
    const auto code = WorldMigrationExecution::Prepare(*input.owner, input.source, input.plan_bytes, input.inputs, &output, &error);
    if (code != ErrorCode::SUCCESS) std::fprintf(stderr, "PRECONDITION code=%u error=%s\n", unsigned(code), error.c_str());
    Require(code == ErrorCode::SUCCESS && output.HasValue(), "真实非空旧Prepared前置成立");
}
struct Outputs {
    WorldMigrationCapture capture;
    WorldMigrationDecision decision;
    WorldPreparedMigration prepared;
    std::vector<u8> bytes = std::vector<u8>(260, 0xad);
    SHA256::Digest digest = SHA256::Hash(std::string_view("old-scope"));
};
ErrorCode Invoke(const Case& test, allocation::Scenario& input, Outputs& output, std::string* diagnostic) {
    switch (test.operation) {
        case Operation::Capture: return input.owner->CaptureMigrationBoundary(&output.capture, diagnostic);
        case Operation::Encode: return WorldMigrationDecisionCodec::Encode(input.decision, &output.bytes, diagnostic);
        case Operation::Decode: return WorldMigrationDecisionCodec::Decode(input.decision_bytes, &output.decision, diagnostic);
        case Operation::Scope: return WorldMigrationDecisionCodec::ComputePlanScope(input.plan, &output.digest, diagnostic);
        case Operation::Binding: return WorldMigrationDecisionCodec::CheckBinding(input.decision_bytes, input.plan,
            input.plan.manual_items.front(), *input.source.Checkpoint(), input.target, diagnostic);
        case Operation::Prepare: return WorldMigrationExecution::Prepare(*input.owner,
            test.alias ? *output.prepared.Source() : input.source,
            test.alias ? output.prepared.PlanBytes() : std::span<const u8>(input.plan_bytes),
            input.inputs, &output.prepared, diagnostic);
    }
    std::abort();
}
struct RunResult { std::size_t points; bool threw; bool fault; };
RunResult Run(const Case& test, std::size_t point) {
    allocation::Scenario input;
    Outputs output;
    auto old_owner = fixture::Source(false);
    if (test.operation == Operation::Capture)
        Require(old_owner->CaptureMigrationBoundary(&output.capture) == ErrorCode::SUCCESS, "非空旧capture前置成立");
    if (test.operation == Operation::Decode)
        Require(WorldMigrationDecisionCodec::Decode(input.decision_bytes, &output.decision) == ErrorCode::SUCCESS, "非空旧decision前置成立");
    if (test.operation == Operation::Prepare) PrepareOld(input, output.prepared);
    std::unique_ptr<SavedPrepared> old_prepared;
    if (output.prepared.HasValue()) old_prepared = std::make_unique<SavedPrepared>(output.prepared);
    const WorldCheckpoint old_capture = old_owner->ExportCheckpoint();
    const auto* capture_pointer = output.capture.Checkpoint();
    const auto capture_rule10 = output.capture.DefaultRule(10), capture_rule11 = output.capture.DefaultRule(11);
    const auto capture_defaults = output.capture.DefaultRuleCount(), capture_entries = output.capture.RuleEntryCount();
    const auto* decision_pointer = output.decision.Describe();
    const auto old_decision = input.decision;
    const auto old_bytes = output.bytes;
    const auto* bytes_pointer = output.bytes.data();
    const auto old_digest = output.digest;
    Change(test, input);
    const SavedSource saved_source(input.source);
    const auto before = input.owner->CaptureAdoptionBoundary();
    const auto saved_plan = input.plan;
    const auto saved_plan_bytes = input.plan_bytes;
    const auto saved_decision = input.decision;
    const auto saved_decision_bytes = input.decision_bytes;
    const auto saved_inputs = input.inputs;
    SHA256::Digest expected_scope;
    Require(WorldMigrationDecisionCodec::ComputePlanScope(input.plan, &expected_scope) == ErrorCode::SUCCESS,
        "独立无故障范围控制成立");
    std::string diagnostic;
    auto code = ErrorCode::ERR_WORLD_MIGRATION_INVALID;
    bool threw = false;
    Arm(point);
    try { code = Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr); }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { armed = false; Require(false, "注入只允许bad_alloc传播"); }
    armed = false;
    const auto points = calls;
    const auto fault = injected;
    const auto check_inputs = [&] {
        saved_source.Check(input.source);
        Require(input.plan == saved_plan && input.plan_bytes == saved_plan_bytes && input.decision == saved_decision &&
            input.decision_bytes == saved_decision_bytes, "借用计划和实际决定全部内容保持");
        Require(InputMetadataEqual(input.inputs, saved_inputs), "借用执行注册决定和安装输入的全部元信息及规范原字节保持");
        Require(input.owner->ExportCheckpoint() == before.checkpoint, "正式完整CP保护");
        Require(input.owner->MatchesAdoptionBoundary(before) == !input.external_binding_changed,
            "只有实际外部合法绑定改变代数且不被准备回退");
        Require(input.owner->HasRule(99) == input.external_binding_changed, "外部合法绑定的实际可见结果保持");
    };
    const auto check_old = [&] {
        if (test.operation == Operation::Capture)
            Require(output.capture.HasValue() && output.capture.Checkpoint() == capture_pointer &&
                *output.capture.Checkpoint() == old_capture && old_owner->MatchesMigrationBoundary(output.capture),
                "分配失败完整保护非空旧capture及来源身份");
        if (test.operation == Operation::Capture)
            Require(output.capture.DefaultRuleCount() == capture_defaults && output.capture.RuleEntryCount() == capture_entries &&
                SameView(output.capture.DefaultRule(10), capture_rule10) && SameView(output.capture.DefaultRule(11), capture_rule11),
                "分配失败保护旧capture全部默认视图及确切条目");
        if (test.operation == Operation::Decode)
            Require(output.decision.HasValue() && output.decision.Describe() == decision_pointer &&
                *output.decision.Describe() == old_decision, "分配失败完整保护旧decision及指针");
        if (test.operation == Operation::Encode)
            Require(output.bytes == old_bytes && output.bytes.data() == bytes_pointer, "分配失败完整保护旧编码字节及指针");
        if (test.operation == Operation::Scope) Require(output.digest == old_digest, "分配失败保护旧范围摘要");
        if (old_prepared) old_prepared->Check(output.prepared);
    };
    const auto check_success = [&] {
        if (test.operation == Operation::Capture)
            Require(output.capture.HasValue() && *output.capture.Checkpoint() == before.checkpoint &&
                input.owner->MatchesMigrationBoundary(output.capture) && output.capture.DefaultRuleCount() == 3,
                "成功capture交付完整实际状态和全部默认");
        if (test.operation == Operation::Decode) Require(output.decision.HasValue() && *output.decision.Describe() == input.decision,
            "成功decision交付完整实际决定");
        if (test.operation == Operation::Encode) Require(output.bytes == input.decision_bytes, "成功编码完整规范决定字节");
        if (test.operation == Operation::Scope) Require(output.digest == expected_scope, "成功范围等于实际计划控制");
        if (test.operation == Operation::Prepare) {
            Require(output.prepared.HasValue() && *output.prepared.SourceCheckpoint() == before.checkpoint &&
                *output.prepared.TargetCheckpoint() == input.target && Equal(output.prepared.PlanBytes(), input.plan_bytes) &&
                output.prepared.Report()->source_restored && output.prepared.Report()->target_restored &&
                output.prepared.Report()->replayed_source_requests == before.checkpoint.receipts.size() &&
                output.prepared.Report()->replayed_target_requests == input.target.receipts.size() &&
                output.prepared.Report()->approved_items == std::vector<WorldMigrationNamedKey>{input.plan.manual_items.front().key},
                "成功Prepared交付完整原首边界计划及真实恢复和决定结果");
            Require(output.prepared.Report()->decisions.size() == 1 &&
                output.prepared.Report()->decisions.front().item == input.plan.manual_items.front().key &&
                output.prepared.Report()->decisions.front().reference == *input.plan.manual_items.front().decision &&
                output.prepared.Report()->decisions.front().bytes == input.decision_bytes &&
                !output.prepared.Report()->specifications.empty(), "成功Prepared记录实际决定及执行规范原字节");
            const auto& report = *output.prepared.Report();
            Require(report.specifications.size() == input.inputs.registrations.size(), "本场景全部实际执行用途均记录完整规范");
            for (const auto& registration : input.inputs.registrations)
                Require(std::any_of(report.specifications.begin(), report.specifications.end(), [&](const auto& record) {
                    return record.reference == registration.reference && record.bytes == registration.specification &&
                        record.use == ExpectedUse(registration.executor);
                }), "每项实际规范的用途引用和原字节准确");
            for (std::size_t i = 0; i < report.rules.size(); ++i)
                Require(std::none_of(report.rules.begin(), report.rules.begin() + static_cast<std::ptrdiff_t>(i),
                    [&](const auto& previous) { return previous.selector == report.rules[i].selector; }),
                    "完整目录每个确切selector仅记录一次实际来源");
            saved_source.Check(*output.prepared.Source(), false);
            Require(WorldMigrationLinkBuilder::CheckBinding(*output.prepared.Link(), *output.prepared.Source(),
                *output.prepared.TargetSegment()) == ErrorCode::SUCCESS, "成功Prepared的实际原档关联成立");
        }
    };
    check_inputs();
    if (fault) {
        Require(threw || code == ErrorCode::ERR_WORLD_ALLOCATION_FAILED,
            "实际分配故障只能明确分配失败或bad_alloc传播");
        check_old();
    } else {
        Require(!threw && code == Expected(test), "双控制或末尾哨兵返回指定真实结果");
        if (test.rejection == Rejection::None) check_success(); else check_old();
    }
    if (fault) {
        const auto retried = Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr);
        Require(retried == Expected(test), "关闭故障后同对象同输入立即重试返回指定结果");
        check_inputs();
        if (test.rejection == Rejection::None) check_success(); else check_old();
    }
    return {points, threw, fault};
}

enum class Adoption { Applied, Empty, ForeignOwner, RebuiltOwner, ChangedBinding, Restored, Evolved, Repeated };
constexpr std::array adoptions{Adoption::Applied, Adoption::Empty, Adoption::ForeignOwner,
    Adoption::RebuiltOwner, Adoption::ChangedBinding, Adoption::Restored, Adoption::Evolved, Adoption::Repeated};
const char* AdoptionName(Adoption value) {
    switch (value) {
        case Adoption::Applied: return "adopt_applied";
        case Adoption::Empty: return "adopt_empty";
        case Adoption::ForeignOwner: return "adopt_foreign_owner";
        case Adoption::RebuiltOwner: return "adopt_rebuilt_same_memory";
        case Adoption::ChangedBinding: return "adopt_changed_binding";
        case Adoption::Restored: return "adopt_restored_same_cp";
        case Adoption::Evolved: return "adopt_evolved";
        case Adoption::Repeated: return "adopt_repeated";
    }
    std::abort();
}
void CheckAdoption(Adoption kind, std::size_t point) {
    allocation::Scenario input;
    WorldPreparedMigration prepared, empty;
    WorldRuntime* owner = input.owner.get();
    alignas(WorldRuntime) std::byte storage[sizeof(WorldRuntime)];
    const auto install = [&]() {
        const auto& point = *input.source.Checkpoint();
        auto* value = std::construct_at(reinterpret_cast<WorldRuntime*>(storage), point.address, point.time_domain,
            point.time, point.definition_version, point.time_domain_version, point.relations.Get()->options);
        fixture::Must(value->RegisterRule(10, [](const ActionSnapshot& view) {
            ActionEvaluation result;
            result.state = ActionState::COMPLETED;
            RelationFactSpec relation;
            relation.type = {100, 1}; relation.endpoints = {{1, {1}}, {2, {2}}};
            relation.attributes = {{8, PropertyValue(std::string(200, 'r'))}}; relation.begin = view.time;
            result.relation_effects = {{RelationEffectKind::CREATE, {}, relation}};
            return result;
        }, {"migration-rel", 1, 8330}) == ErrorCode::SUCCESS);
        fixture::BindCounter(*value, 2);
        fixture::BindLong(*value);
        fixture::Must(value->RestoreCheckpoint(point) == ErrorCode::SUCCESS);
        return value;
    };
    if (kind == Adoption::RebuiltOwner) {
        owner = install();
        Require(WorldMigrationExecution::Prepare(*owner, input.source, input.plan_bytes, input.inputs, &prepared)
            == ErrorCode::SUCCESS, "同址旧owner实际准备封闭迁移");
    } else PrepareOld(input, prepared);
    const SavedPrepared saved(prepared);
    if (kind == Adoption::RebuiltOwner) {
        auto* address = owner;
        const auto generation = owner->CaptureAdoptionBoundary().binding_generation;
        std::destroy_at(owner);
        owner = install();
        Require(owner == address && owner->CaptureAdoptionBoundary().binding_generation == generation &&
            owner->ExportCheckpoint() == *input.source.Checkpoint(), "同址新owner的地址代数与完整CP均等于旧owner");
    }
    std::unique_ptr<WorldRuntime> foreign;
    if (kind == Adoption::ForeignOwner) {
        Require(owner->CloneForCheckpoint(owner->ExportCheckpoint(), &foreign) == ErrorCode::SUCCESS,
            "采用异owner前置为完整同CP真实clone");
        owner = foreign.get();
    }
    if (kind == Adoption::ChangedBinding)
        Require(owner->RegisterRuleSet(11, execution::Counter(2, 7)) == ErrorCode::SUCCESS,
            "采用前真实同selector绑定改变");
    if (kind == Adoption::Restored)
        Require(owner->RestoreCheckpoint(owner->ExportCheckpoint()) == ErrorCode::SUCCESS,
            "采用前普通恢复相同完整CP");
    if (kind == Adoption::Evolved)
        Require(owner->SubmitAction(fixture::Request(*owner, 11, 901)).Succeeded(), "采用前合法正式状态演化");
    if (kind == Adoption::Repeated)
        Require(WorldMigrationExecution::Adopt(*owner, prepared).Applied(), "重复采用前第一次真实成功");
    const auto before = owner->CaptureAdoptionBoundary();
    const auto expected = kind == Adoption::Applied ? WorldMigrationAdoptionState::APPLIED :
        kind == Adoption::Empty ? WorldMigrationAdoptionState::INVALID_PREPARED : WorldMigrationAdoptionState::STALE_SOURCE;
    Arm(point);
    const auto receipt = WorldMigrationExecution::Adopt(*owner, kind == Adoption::Empty ? empty : prepared);
    armed = false;
    Require(calls == 0 && !injected && receipt.state == expected, "采用成功和各陈旧路径全程零分配且状态准确");
    Require(receipt.error_code == (kind == Adoption::Applied ? ErrorCode::SUCCESS :
        kind == Adoption::Empty ? ErrorCode::ERR_WORLD_MIGRATION_INVALID : ErrorCode::ERR_WORLD_STALE_REVISION),
        "采用回执错误码与实际路径一致");
    if (kind == Adoption::Applied) {
        Require(owner->ExportCheckpoint() == input.target, "零分配采用真实交付完整目标");
        Arm(point);
        const auto second = WorldMigrationExecution::Adopt(*owner, prepared);
        armed = false;
        Require(calls == 0 && !injected && second.state == WorldMigrationAdoptionState::STALE_SOURCE &&
            owner->ExportCheckpoint() == input.target, "同Prepared重复采用零分配且无第二次效果");
    } else Require(owner->MatchesAdoptionBoundary(before), "采用拒绝保护正式完整状态及合法新绑定");
    saved.Check(prepared);
    if (kind == Adoption::RebuiltOwner) std::destroy_at(owner);
}
void ReadonlyViews(std::size_t point) {
    allocation::Scenario input;
    WorldMigrationCapture capture, other_capture;
    WorldMigrationDecision decision, other_decision;
    WorldPreparedMigration prepared, other_prepared;
    Require(input.owner->CaptureMigrationBoundary(&capture) == ErrorCode::SUCCESS, "无分配视图的真实捕获前置成立");
    Require(WorldMigrationDecisionCodec::Decode(input.decision_bytes, &decision) == ErrorCode::SUCCESS,
        "无分配视图的真实决定前置成立");
    PrepareOld(input, prepared);
    const auto* point_pointer = capture.Checkpoint();
    const auto* decision_pointer = decision.Describe();
    const auto* prepared_pointer = prepared.Report();
    const auto* plan_pointer = prepared.PlanBytes().data();
    const auto* source = capture.DefaultRule(11)->source;
    Arm(point);
    const bool present = capture.HasValue() && capture.Checkpoint() && capture.DefaultRuleCount() == 3 &&
        capture.RuleEntryCount() == 3 && capture.DefaultRule(11) && capture.FindRule(11, *source) &&
        input.owner->MatchesMigrationBoundary(capture) && decision.HasValue() && decision.Describe() &&
        prepared.HasValue() && prepared.SourceCheckpoint() && prepared.TargetCheckpoint() && prepared.Source() &&
        prepared.TargetSegment() && prepared.Link() && prepared.Report() && !prepared.PlanBytes().empty();
    capture.Swap(other_capture);
    decision.Swap(other_decision);
    prepared.Swap(other_prepared);
    const bool swapped = !capture.HasValue() && !decision.HasValue() && !prepared.HasValue() &&
        other_capture.Checkpoint() == point_pointer && other_decision.Describe() == decision_pointer &&
        other_prepared.Report() == prepared_pointer && other_prepared.PlanBytes().data() == plan_pointer;
    armed = false;
    Require(calls == 0 && !injected && present && swapped, "全部只读视图比较及Swap无分配并保持原payload地址");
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
    if (!selected_mode.empty() && selected_mode != "single" && selected_mode != "persistent") return 2;
    std::size_t groups = 0, fault_points = 0, propagated = 0, measured_points = 0;
    for (const auto& test : cases) {
        if (!filter.empty() && std::string_view(test.name).find(filter) == std::string_view::npos) continue;
        stage = test.name;
        for (const char* chosen : {"single", "persistent"}) {
            if (!selected_mode.empty() && selected_mode != chosen) continue;
            mode = chosen;
            persistent = mode[0] == 'p';
            const auto first = Run(test, kMeasure), second = Run(test, kMeasure);
            Require(first.points == second.points && first.points != 0, "双成功控制实际分配点数相等且非零");
            measured_points += first.points;
            std::size_t group_faults = 0, group_thrown = 0;
            if (!measure_only) {
                if (selected_point && *selected_point > first.points) return 2;
                const auto begin = selected_point.value_or(0), end = selected_point.value_or(first.points);
                for (offset = begin; offset <= end; ++offset) {
                    const auto run = Run(test, offset);
                    Require(run.fault == (offset < first.points), "全部实际分配点注入且末尾哨兵不注入");
                    group_faults += run.fault;
                    group_thrown += run.threw;
                }
                if (!selected_point && persistent && test.diagnostic)
                    Require(group_thrown != 0, "持续故障实际覆盖诊断bad_alloc传播");
            }
            fault_points += group_faults;
            propagated += group_thrown;
            ++groups;
            std::printf("allocation_group=%s mode=%s points=%zu fault_points=%zu propagated=%zu status=%s\n",
                stage, mode, first.points, group_faults, group_thrown, measure_only ? "measured" : "passed");
        }
    }
    for (const auto kind : adoptions) {
        stage = AdoptionName(kind);
        if (!filter.empty() && std::string_view(stage).find(filter) == std::string_view::npos) continue;
        for (const char* chosen : {"single", "persistent"}) {
            if (!selected_mode.empty() && selected_mode != chosen) continue;
            mode = chosen;
            persistent = mode[0] == 'p';
            CheckAdoption(kind, kMeasure);
            CheckAdoption(kind, kMeasure);
            if (!measure_only) { offset = 0; CheckAdoption(kind, 0); }
            ++groups;
            std::printf("allocation_group=%s mode=%s points=0 fault_points=0 propagated=0 status=%s\n",
                stage, mode, measure_only ? "measured" : "passed");
        }
    }
    stage = "readonly_views";
    if (filter.empty() || std::string_view(stage).find(filter) != std::string_view::npos) {
        for (const char* chosen : {"single", "persistent"}) {
            if (!selected_mode.empty() && selected_mode != chosen) continue;
            mode = chosen;
            persistent = mode[0] == 'p';
            ReadonlyViews(kMeasure);
            ReadonlyViews(kMeasure);
            if (!measure_only) { offset = 0; ReadonlyViews(0); }
            ++groups;
            std::printf("allocation_group=%s mode=%s points=0 fault_points=0 propagated=0 status=%s\n",
                stage, mode, measure_only ? "measured" : "passed");
        }
    }
    if (groups == 0) return 2;
    std::printf("migration_execution_allocation groups=%zu measured_points=%zu fault_points=%zu propagated=%zu checks=%zu status=%s\n",
        groups, measured_points, fault_points, propagated, checks, measure_only ? "measured" : "passed");
    return 0;
}
