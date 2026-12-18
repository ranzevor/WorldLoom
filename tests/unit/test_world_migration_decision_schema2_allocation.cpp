// 实际堆分配逐点故障保护完整输入、旧输出与借用；重试复用同一对象和输入。
#include <worldloom/kernel/world_migration_decision.hpp>
#include "../support/world_migration_decision_schema2_golden.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {
thread_local bool armed = false, injected = false, persistent = false;
thread_local std::size_t remaining = 0, calls = 0;
const char* stage = "initial";
const char* mode = "single";
std::string_view sample_name = "initial";
std::size_t offset = 0, checks = 0;
void ObserveAllocation() {
    if (!armed) return;
    ++calls;
    if (remaining == 0) {
        injected = true;
        if (!persistent) armed = false;
        throw std::bad_alloc();
    }
    --remaining;
}
}

#if defined(_MSC_VER)
#define WORLDLOOM_ALLOC_NOINLINE __declspec(noinline)
#else
#define WORLDLOOM_ALLOC_NOINLINE __attribute__((noinline))
#endif
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size) {
    ObserveAllocation();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size) { return ::operator new(size); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t) noexcept { std::free(value); }
WORLDLOOM_ALLOC_NOINLINE void* operator new(std::size_t size, std::align_val_t alignment) {
    ObserveAllocation();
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
WORLDLOOM_ALLOC_NOINLINE void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t) noexcept {
#if defined(_WIN32)
    ::_aligned_free(value);
#else
    std::free(value);
#endif
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(value, alignment);
}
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
WORLDLOOM_ALLOC_NOINLINE void operator delete(void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    ::operator delete(value, alignment);
}
WORLDLOOM_ALLOC_NOINLINE void operator delete[](void* value, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    ::operator delete[](value, alignment);
}
#undef WORLDLOOM_ALLOC_NOINLINE

namespace {
using namespace worldloom::kernel;
using Code = ErrorCode;
namespace fixed = worldloom::tests::world_migration_decision_schema2_golden;
constexpr std::size_t kMeasure = std::numeric_limits<std::size_t>::max();
void Require(bool value, const char* reason) {
    ++checks;
    if (!value) {
        armed = false;
        std::fprintf(stderr, "FAIL sample=%.*s stage=%s mode=%s offset=%zu injected=%d reason=%s\n",
            static_cast<int>(sample_name.size()), sample_name.data(), stage, mode, offset, injected, reason);
        std::exit(1);
    }
}
void Arm(std::size_t point) noexcept {
    remaining = point; calls = 0; injected = false; armed = true;
}
bool Equal(std::span<const u8> first, std::span<const u8> second) {
    return first.size() == second.size() && std::equal(first.begin(), first.end(), second.begin());
}

// 指针目录只在关闭注入后构造；输入等值之外，逐项核其公开拥有型成员的借用地址。
struct Addresses {
    std::vector<const void*> values;
    void Pointer(const void* value) { values.push_back(value); }
    void Text(const std::string& value) { Pointer(value.data()); }
    template<class T> void Vector(const std::vector<T>& value) { Pointer(value.data()); }
    void Value(const PropertyValue& value) {
        if (const auto* text = std::get_if<std::string>(&value.StorageValue())) Text(*text);
    }
    void Key(const WorldMigrationNamedKey& value) { Text(value.scope); Text(value.name); }
    void Reference(const WorldMigrationReference& value) { Key(value.key); }
    void Source(const RuleImplementationSource& value) { Text(value.id); }
    void Declaration(const RelationTypeDefinition& value) {
        Text(value.meaning); Text(value.source.id); Vector(value.roles);
        for (const auto& role : value.roles) Text(role.meaning);
        for (const auto& entry : value.attributes) {
            Pointer(std::addressof(entry)); Text(entry.second.meaning); Text(entry.second.unit);
        }
    }
    void Options(const RelationOptions& value) {
        Text(value.limits.source.id);
        for (const auto& entry : value.types) { Pointer(std::addressof(entry)); Declaration(entry.second); }
    }
    template<class Receipt> void History(const Receipt& value) {
        Text(value.reason); Source(value.rule_source); Vector(value.relation_changes); Vector(value.relation_contributions);
    }
    void Manual(const WorldMigrationManualItem& value) {
        Key(value.key); Text(value.reason); Key(value.responsible_role);
        if (value.decision) Reference(*value.decision);
        if (const auto* rule = std::get_if<WorldMigrationRuleSelector>(&value.subject)) Source(rule->source);
    }
    void Plan(const WorldMigrationPlanDocument& value) {
        Key(value.key); Key(value.source_key); Key(value.target_key); Reference(value.converter); Reference(value.recovery);
        Vector(value.entities); Vector(value.fields); Vector(value.losses); Vector(value.old_rules);
        Vector(value.pending); Vector(value.manual_items); Vector(value.queries);
        for (const auto& field : value.fields) {
            if (field.source_value) Value(*field.source_value);
            if (field.target_value) Value(*field.target_value);
            Text(field.meaning_before); Text(field.meaning_after); Text(field.unit_before); Text(field.unit_after);
            if (field.converter) Reference(*field.converter);
            if (field.inverse_converter) Reference(*field.inverse_converter);
        }
        for (const auto& loss : value.losses) { Value(loss.source_value); Text(loss.meaning); Text(loss.reason); }
        for (const auto& rule : value.old_rules) Source(rule.source);
        for (const auto& pending : value.pending) Source(pending.rule_source);
        for (const auto& manual : value.manual_items) Manual(manual);
        for (const auto& query : value.queries) {
            Reference(query.reference);
            if (const auto* field = std::get_if<WorldMigrationFieldExpectation>(&query.subject)) {
                if (field->expected) Value(*field->expected);
            } else if (const auto* declaration = std::get_if<WorldMigrationDeclarationExpectation>(&query.subject)) {
                if (declaration->expected) Declaration(*declaration->expected);
            } else if (const auto* limits = std::get_if<WorldMigrationLimitsExpectation>(&query.subject)) {
                Text(limits->expected.source.id);
            } else if (const auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject)) {
                Source(active->expected.rule_source); Vector(active->expected.steps);
                for (const auto& step : active->expected.steps) History(step.receipt);
            }
        }
        if (value.declaration_evolution) {
            const auto& evolution = *value.declaration_evolution;
            Options(evolution.source_options); Options(evolution.target_options);
            Vector(evolution.target_defaults); Vector(evolution.exact_active_policies);
            for (const auto& rule : evolution.target_defaults) Source(rule.source);
            for (const auto& policy : evolution.exact_active_policies) Source(policy.source);
        }
    }
    void Decision(const WorldMigrationDecisionDocument& value) {
        Key(value.key); Key(value.plan_key); Manual(value.item); Vector(value.conditions);
        for (const auto& condition : value.conditions)
            if (const auto* field = std::get_if<WorldMigrationDecisionSourceField>(&condition))
                if (field->expected) Value(*field->expected);
    }
    void Checkpoint(const WorldCheckpoint& value) {
        for (const auto& entity : value.entities) {
            Pointer(std::addressof(entity));
            for (const auto& field : entity.second.fields) { Pointer(std::addressof(field)); Value(field.second); }
        }
        for (const auto& entry : value.actions) {
            Pointer(std::addressof(entry)); const auto& action = entry.second;
            Text(action.request.parameters); History(action); Vector(action.phases);
            for (const auto& phase : action.phases) History(phase);
        }
        for (const auto& entry : value.active_actions) {
            Pointer(std::addressof(entry)); const auto& action = entry.second;
            Text(action.request.parameters); Source(action.rule_source); Vector(action.reservations);
            for (const auto& reservation : action.reservations) Value(reservation.value);
        }
        for (const auto& entry : value.receipts) {
            Pointer(std::addressof(entry)); Text(entry.second.request.parameters); History(entry.second.receipt);
        }
        Vector(value.events); Pointer(value.relations.Get()); Pointer(value.branch.Get());
        if (value.relations.IsPresent()) {
            const auto& state = *value.relations.Get(); Options(state.options);
            for (const auto& entry : state.facts) {
                Pointer(std::addressof(entry)); Vector(entry.second.spec.endpoints);
                for (const auto& attribute : entry.second.spec.attributes) {
                    Pointer(std::addressof(attribute)); Value(attribute.second);
                }
            }
        }
        if (value.branch.IsPresent()) Vector(value.branch.Get()->forks);
    }
};
Addresses Borrowed(const WorldMigrationPlanDocument& value) { Addresses a; a.Plan(value); return a; }
Addresses Borrowed(const WorldMigrationDecisionDocument& value) { Addresses a; a.Decision(value); return a; }
Addresses Borrowed(const WorldCheckpoint& value) { Addresses a; a.Checkpoint(value); return a; }
struct SavedPlan {
    WorldMigrationPlanDocument document;
    const WorldMigrationPlanDocument* pointer;
    Addresses borrowed;
    explicit SavedPlan(const WorldMigrationPlan& plan)
        : document(*plan.Describe()), pointer(plan.Describe()), borrowed(Borrowed(*plan.Describe())) {}
    void Check(const WorldMigrationPlan& plan) const {
        Require(plan.HasValue() && *plan.Describe() == document && plan.Describe() == pointer,
            "完整计划内容与Describe借用保持");
        Require(Borrowed(*plan.Describe()).values == borrowed.values, "完整计划容器、字符串和嵌套声明借用保持");
    }
};
struct SavedDecision {
    WorldMigrationDecisionDocument document;
    const WorldMigrationDecisionDocument* pointer;
    Addresses borrowed;
    explicit SavedDecision(const WorldMigrationDecision& decision)
        : document(*decision.Describe()), pointer(decision.Describe()), borrowed(Borrowed(*decision.Describe())) {}
    void Check(const WorldMigrationDecision& decision) const {
        Require(decision.HasValue() && *decision.Describe() == document && decision.Describe() == pointer,
            "非空完整决定与Describe借用保持");
        Require(Borrowed(*decision.Describe()).values == borrowed.values, "决定项目、条件和文本借用保持");
    }
};
struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> bytes;
    const WorldMigrationSourceDescriptor* descriptor_pointer;
    const WorldCheckpoint* checkpoint_pointer;
    const u8* bytes_pointer;
    Addresses borrowed;
    explicit SavedSource(const WorldMigrationSource& source)
        : descriptor(*source.Describe()), checkpoint(*source.Checkpoint()),
          bytes(source.CheckpointBytes().begin(), source.CheckpointBytes().end()), descriptor_pointer(source.Describe()),
          checkpoint_pointer(source.Checkpoint()), bytes_pointer(source.CheckpointBytes().data()),
          borrowed(Borrowed(*source.Checkpoint())) {}
    void Check(const WorldMigrationSource& source) const {
        Require(source.HasValue() && *source.Describe() == descriptor && *source.Checkpoint() == checkpoint &&
            Equal(source.CheckpointBytes(), bytes), "实际非空两端完整描述、世界状态和原字节保持");
        Require(source.Describe() == descriptor_pointer && source.Checkpoint() == checkpoint_pointer &&
            source.CheckpointBytes().data() == bytes_pointer && Borrowed(*source.Checkpoint()).values == borrowed.values,
            "实际两端拥有对象、容器、文本和原字节借用保持");
    }
};
u64 FNV(std::span<const u8> bytes) noexcept {
    u64 hash = 14695981039346656037ull;
    for (const auto byte : bytes) { hash ^= byte; hash *= 1099511628211ull; }
    return hash;
}
void Put(std::vector<u8>& bytes, std::size_t begin, u64 value) {
    for (unsigned index = 0; index < 8; ++index) bytes.at(begin + index) = static_cast<u8>(value >> (index * 8));
}
const WorldMigrationManualItem& Item(const WorldMigrationPlanDocument& plan) {
    Require(plan.manual_items.size() == 1 && plan.manual_items.front().decision.has_value(),
        "独立完整Plan2精确持有一个已绑定决定的人工项目");
    return plan.manual_items.front();
}
struct Inputs {
    const fixed::Sample& sample;
    const fixed::Sample& other;
    WorldMigrationSource source, target;
    WorldMigrationPlan plan;
    WorldMigrationDecision decision;
    WorldMigrationPlanDocument rejected_plan, saved_rejected_plan;
    WorldMigrationDecisionDocument rejected_decision, saved_rejected_decision;
    std::vector<u8> rejected_bytes, saved_rejected_bytes;
    const u8* rejected_bytes_pointer = nullptr;
    Addresses rejected_plan_borrowed, rejected_decision_borrowed;
    SHA256::Digest original_plan_sha, original_decision_sha, original_scope_sha;
    std::unique_ptr<SavedSource> saved_source, saved_target;
    std::unique_ptr<SavedPlan> saved_plan;
    std::unique_ptr<SavedDecision> saved_decision;
    explicit Inputs(std::size_t index) : sample(fixed::samples[index]), other(fixed::samples[1 - index]) {
        Require(WorldMigrationSourceCapture::CaptureCheckpoint(sample.source, &source) == Code::SUCCESS &&
            WorldMigrationSourceCapture::CaptureCheckpoint(sample.target, &target) == Code::SUCCESS,
            "独立非空来源和目标首WLC3捕获成功");
        Require(WorldMigrationPlanCodec::Decode(sample.plan, &plan) == Code::SUCCESS &&
            WorldMigrationDecisionCodec::Decode(sample.decision, &decision) == Code::SUCCESS,
            "独立完整Plan2和WMD2控制解码成功");
        Require(plan.Describe()->schema_version == 2 && decision.Describe()->schema_version == 2 &&
            !source.Checkpoint()->entities.empty() && !source.Checkpoint()->actions.empty() &&
            !source.Checkpoint()->active_actions.empty() && !source.Checkpoint()->events.empty() &&
            !source.Checkpoint()->receipts.empty() && source.Checkpoint()->relations.IsPresent() &&
            !source.Checkpoint()->relations.Get()->options.types.empty(),
            "实际来源包含实体、活动预约、声明、事件及历史回执");
        Require(WorldMigrationDecisionCodec::CheckBinding(sample.decision, *plan.Describe(), Item(*plan.Describe()),
            *source.Checkpoint(), *target.Checkpoint()) == Code::SUCCESS, "完整独立批准及两端实际绑定成功");
        rejected_plan = *plan.Describe();
        rejected_plan.queries.erase(std::remove_if(rejected_plan.queries.begin(), rejected_plan.queries.end(),
            [](const auto& query) { return std::holds_alternative<WorldMigrationDeclarationPreservedState>(query.subject); }),
            rejected_plan.queries.end());
        Require(WorldMigrationPlanCodec::CheckDocument(rejected_plan) == Code::ERR_WORLD_MIGRATION_INVALID,
            "缺声明保留查询的完整计划拒绝控制");
        rejected_decision = *decision.Describe();
        rejected_decision.outcome = static_cast<WorldMigrationDecisionOutcome>(255);
        Require(WorldMigrationDecisionCodec::CheckDocument(rejected_decision) == Code::ERR_WORLD_MIGRATION_INVALID,
            "完整决定非法outcome晚期校验拒绝控制");
        rejected_bytes.assign(sample.decision.begin(), sample.decision.end()); rejected_bytes.pop_back();
        Put(rejected_bytes, 8, rejected_bytes.size() - kWorldMigrationDecisionHeaderBytes);
        Put(rejected_bytes, 16, FNV(std::span<const u8>(rejected_bytes).subspan(kWorldMigrationDecisionHeaderBytes)));
        WorldMigrationDecision rejected_control;
        Require(WorldMigrationDecisionCodec::Decode(rejected_bytes, &rejected_control) == Code::ERR_WORLD_MIGRATION_INVALID,
            "重算外头后缺末条件字节的实际解码拒绝控制");
        saved_source = std::make_unique<SavedSource>(source); saved_target = std::make_unique<SavedSource>(target);
        saved_plan = std::make_unique<SavedPlan>(plan); saved_decision = std::make_unique<SavedDecision>(decision);
        original_plan_sha = SHA256::Hash(sample.plan); original_decision_sha = SHA256::Hash(sample.decision);
        original_scope_sha = SHA256::Hash(sample.scope);
        saved_rejected_plan = rejected_plan; saved_rejected_decision = rejected_decision;
        saved_rejected_bytes = rejected_bytes; rejected_bytes_pointer = rejected_bytes.data();
        rejected_plan_borrowed = Borrowed(rejected_plan); rejected_decision_borrowed = Borrowed(rejected_decision);
    }
    void Check() const {
        saved_source->Check(source); saved_target->Check(target); saved_plan->Check(plan); saved_decision->Check(decision);
        Require(Equal(sample.source, saved_source->bytes) && Equal(sample.target, saved_target->bytes) &&
            SHA256::Hash(sample.plan) == original_plan_sha && SHA256::Hash(sample.decision) == original_decision_sha &&
            SHA256::Hash(sample.scope) == original_scope_sha, "完整独立来源、目标、计划、决定和范围原字节保持");
        Require(rejected_plan == saved_rejected_plan && rejected_decision == saved_rejected_decision &&
            Equal(rejected_bytes, saved_rejected_bytes), "全部非法完整输入保持");
        Require(Borrowed(rejected_plan).values == rejected_plan_borrowed.values &&
            Borrowed(rejected_decision).values == rejected_decision_borrowed.values &&
            rejected_bytes.data() == rejected_bytes_pointer, "全部非法输入容器、文本和原字节借用保持");
    }
};
enum class Operation { CheckDocument, ComputePlanScope, Encode, Decode, CheckApplicability, CheckBinding };
struct Case { const char* name; Operation operation; bool diagnostic = false, reject = false, alias = false, self_borrow = false; };
constexpr std::array<Case, 38> cases{{
    {"check-document", Operation::CheckDocument}, {"check-document-diagnostic", Operation::CheckDocument, true},
    {"compute-scope", Operation::ComputePlanScope}, {"compute-scope-diagnostic", Operation::ComputePlanScope, true},
    {"decision-encode", Operation::Encode}, {"decision-encode-diagnostic", Operation::Encode, true},
    {"decision-decode", Operation::Decode}, {"decision-decode-diagnostic", Operation::Decode, true},
    {"check-applicability", Operation::CheckApplicability}, {"check-applicability-diagnostic", Operation::CheckApplicability, true},
    {"check-binding", Operation::CheckBinding}, {"check-binding-diagnostic", Operation::CheckBinding, true},
    {"check-document-borrow-old", Operation::CheckDocument, false, false, true},
    {"check-document-borrow-old-diagnostic", Operation::CheckDocument, true, false, true},
    {"compute-scope-borrow-old", Operation::ComputePlanScope, false, false, true},
    {"compute-scope-borrow-old-diagnostic", Operation::ComputePlanScope, true, false, true},
    {"decision-encode-borrow-old", Operation::Encode, false, false, true},
    {"decision-encode-borrow-old-diagnostic", Operation::Encode, true, false, true},
    {"decision-decode-borrow-old-bytes", Operation::Decode, false, false, true},
    {"decision-decode-borrow-old-bytes-diagnostic", Operation::Decode, true, false, true},
    {"check-applicability-borrow-old", Operation::CheckApplicability, false, false, true},
    {"check-applicability-borrow-old-diagnostic", Operation::CheckApplicability, true, false, true},
    {"check-binding-borrow-old", Operation::CheckBinding, false, false, true},
    {"check-binding-borrow-old-diagnostic", Operation::CheckBinding, true, false, true},
    {"check-document-reject", Operation::CheckDocument, false, true},
    {"check-document-reject-diagnostic", Operation::CheckDocument, true, true},
    {"compute-scope-reject", Operation::ComputePlanScope, false, true},
    {"compute-scope-reject-diagnostic", Operation::ComputePlanScope, true, true},
    {"decision-encode-reject", Operation::Encode, false, true},
    {"decision-encode-reject-diagnostic", Operation::Encode, true, true},
    {"decision-decode-reject", Operation::Decode, false, true},
    {"decision-decode-reject-diagnostic", Operation::Decode, true, true},
    {"check-applicability-reject", Operation::CheckApplicability, false, true},
    {"check-applicability-reject-diagnostic", Operation::CheckApplicability, true, true},
    {"check-binding-reject", Operation::CheckBinding, false, true},
    {"check-binding-reject-diagnostic", Operation::CheckBinding, true, true},
    {"decision-decode-self-borrow", Operation::Decode, false, false, false, true},
    {"decision-decode-self-borrow-diagnostic", Operation::Decode, true, false, false, true}
}};
struct Outputs {
    WorldMigrationPlan plan;
    WorldMigrationDecision decision;
    std::vector<u8> bytes, saved_bytes;
    SHA256::Digest scope = SHA256::Hash("nonempty previous decision scope"), saved_scope = scope;
    const u8* bytes_pointer = nullptr;
    std::unique_ptr<SavedPlan> saved_plan;
    std::unique_ptr<SavedDecision> saved_decision;
    Outputs(const Case& test, const Inputs& input) {
        const auto& old = test.alias ? input.sample : input.other;
        Require(WorldMigrationPlanCodec::Decode(old.plan, &plan) == Code::SUCCESS &&
            WorldMigrationDecisionCodec::Decode(old.decision, &decision) == Code::SUCCESS,
            "旧输出持有完整非空Plan2和WMD2");
        if (test.self_borrow) {
            auto document = *decision.Describe();
            auto& condition = std::get<WorldMigrationDecisionSourceField>(document.conditions.front());
            condition.expected = PropertyValue(std::string(
                reinterpret_cast<const char*>(input.sample.decision.data()), input.sample.decision.size()));
            std::vector<u8> nested;
            Require(WorldMigrationDecisionCodec::Encode(document, &nested) == Code::SUCCESS &&
                WorldMigrationDecisionCodec::Decode(nested, &decision) == Code::SUCCESS,
                "旧目标条件TEXT完整持有另一份合法WMD2原字节");
        }
        bytes.assign(old.decision.begin(), old.decision.end()); saved_bytes = bytes; bytes_pointer = bytes.data();
        saved_plan = std::make_unique<SavedPlan>(plan); saved_decision = std::make_unique<SavedDecision>(decision);
    }
    void CheckBytes() const {
        Require(Equal(bytes, saved_bytes) && bytes.data() == bytes_pointer, "非空旧完整字节与借用地址保持");
    }
    void CheckOld() const {
        saved_plan->Check(plan); saved_decision->Check(decision); CheckBytes();
        Require(scope == saved_scope, "非空旧范围摘要保持");
    }
};
Code Expected(const Case& test) noexcept {
    if (!test.reject) return Code::SUCCESS;
    if (test.operation == Operation::CheckApplicability || test.operation == Operation::CheckBinding)
        return Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
    return Code::ERR_WORLD_MIGRATION_INVALID;
}
std::span<const u8> SelfBorrowedBytes(const Outputs& output) {
    const auto& condition = std::get<WorldMigrationDecisionSourceField>(output.decision.Describe()->conditions.front());
    const auto& text = std::get<std::string>(condition.expected->StorageValue());
    return {reinterpret_cast<const u8*>(text.data()), text.size()};
}
Code Invoke(const Case& test, const Inputs& input, Outputs& output, std::string* diagnostic) {
    const auto& decision = test.alias ? *output.decision.Describe() :
        test.reject ? input.rejected_decision : *input.decision.Describe();
    const auto& plan = test.alias ? *output.plan.Describe() : *input.plan.Describe();
    switch (test.operation) {
        case Operation::CheckDocument: return WorldMigrationDecisionCodec::CheckDocument(decision, diagnostic);
        case Operation::ComputePlanScope: return WorldMigrationDecisionCodec::ComputePlanScope(
            test.reject ? input.rejected_plan : plan, &output.scope, diagnostic);
        case Operation::Encode: return WorldMigrationDecisionCodec::Encode(decision, &output.bytes, diagnostic);
        case Operation::Decode: return WorldMigrationDecisionCodec::Decode(test.self_borrow ? SelfBorrowedBytes(output) :
            test.alias ? std::span<const u8>(output.bytes) :
            test.reject ? std::span<const u8>(input.rejected_bytes) : input.sample.decision, &output.decision, diagnostic);
        case Operation::CheckApplicability: return WorldMigrationDecisionCodec::CheckApplicability(
            test.alias ? decision : *input.decision.Describe(), plan, Item(plan),
            test.reject ? *input.target.Checkpoint() : *input.source.Checkpoint(), *input.target.Checkpoint(), diagnostic);
        case Operation::CheckBinding: return WorldMigrationDecisionCodec::CheckBinding(
            test.alias ? std::span<const u8>(output.bytes) : input.sample.decision, plan, Item(plan),
            test.reject ? *input.target.Checkpoint() : *input.source.Checkpoint(), *input.target.Checkpoint(), diagnostic);
    }
    std::abort();
}
void CheckSuccess(const Case& test, const Inputs& input, const Outputs& output) {
    switch (test.operation) {
        case Operation::ComputePlanScope:
            Require(output.scope == SHA256::Hash(input.sample.scope), "范围成功等于独立完整Plan2投影摘要");
            output.saved_plan->Check(output.plan); output.saved_decision->Check(output.decision); output.CheckBytes(); break;
        case Operation::Encode:
            Require(Equal(output.bytes, input.sample.decision), "编码成功交付完整独立WMD2原件");
            output.saved_plan->Check(output.plan); output.saved_decision->Check(output.decision);
            Require(output.scope == output.saved_scope, "编码保持范围旧输出"); break;
        case Operation::Decode:
            Require(output.decision.HasValue() && *output.decision.Describe() == *input.decision.Describe(),
                "解码成功交付完整独立WMD2文档");
            output.saved_plan->Check(output.plan); output.CheckBytes();
            Require(output.scope == output.saved_scope, "解码保持范围旧输出"); break;
        case Operation::CheckDocument: case Operation::CheckApplicability: case Operation::CheckBinding:
            output.CheckOld(); break;
    }
}
struct RunResult { std::size_t points; bool threw, hit; };
RunResult Run(const Case& test, const Inputs& input, std::size_t point) {
    Outputs output(test, input);
    // 空诊断独立于全部输入和输出；持久故障必须触及其真实分配。
    std::string diagnostic(0, '\0');
    auto code = Code::ERR_WORLD_MIGRATION_INVALID;
    bool threw = false;
    // 输入直接借用将被替换的旧决定；成功交换后旧span失效，故只在失败时再次读取。
    const auto self_bytes = test.self_borrow ? SelfBorrowedBytes(output) : std::span<const u8>{};
    if (test.self_borrow) Require(Equal(self_bytes, input.sample.decision), "自借用输入指向旧目标内完整合法原件");
    Arm(point);
    try { code = Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr); }
    catch (const std::bad_alloc&) { threw = true; }
    catch (...) { armed = false; Require(false, "注入仅允许独立诊断bad_alloc传播"); }
    armed = false;
    const auto points = calls;
    const bool hit = injected;
    input.Check();
    if (hit) {
        Require(threw || code != Code::SUCCESS, "实际分配失败不能交付成功");
        if (threw) Require(test.diagnostic, "仅独立诊断分配失败允许bad_alloc传播");
        else Require(code == Code::ERR_WORLD_ALLOCATION_FAILED,
            "实际分配失败返回既有ALLOCATION_FAILED");
        output.CheckOld();
        if (test.self_borrow) Require(SelfBorrowedBytes(output).data() == self_bytes.data() &&
            Equal(self_bytes, input.sample.decision), "分配失败保持旧目标内自借用字节和原地址");
    } else {
        Require(!threw && code == Expected(test), "无故障控制与末尾哨兵返回成功或具体拒绝原因");
        if (test.reject) output.CheckOld(); else CheckSuccess(test, input, output);
    }
    if (hit) {
        Require(Invoke(test, input, output, test.diagnostic ? &diagnostic : nullptr) == Expected(test),
            "关闭故障后同对象同输入和同诊断立即完整重试");
        if (test.reject) output.CheckOld(); else CheckSuccess(test, input, output);
        input.Check();
    }
    return {points, threw, hit};
}
bool AllowsNoAllocation(const Case& test) noexcept {
    if (test.operation == Operation::CheckDocument) return !test.reject || !test.diagnostic;
    return test.reject && test.operation == Operation::Encode && !test.diagnostic;
}
void ViewsAndSwap(const Inputs& input) {
    WorldMigrationDecision decision, other;
    Require(WorldMigrationDecisionCodec::Decode(input.sample.decision, &decision) == Code::SUCCESS,
        "决定视图与Swap控制成功");
    const auto* pointer = decision.Describe();
    Arm(kMeasure);
    const bool present = decision.HasValue() && decision.Describe() == pointer;
    decision.Swap(other);
    const bool transferred = !decision.HasValue() && other.HasValue() && other.Describe() == pointer;
    armed = false;
    Require(present && transferred && calls == 0 && !injected, "WMD2视图和Swap无分配且交付原拥有地址");
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 2) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate([] {
        armed = false;
        std::fprintf(stderr, "UNEXPECTED_TERMINATE sample=%.*s stage=%s mode=%s offset=%zu injected=%d\n",
            static_cast<int>(sample_name.size()), sample_name.data(), stage, mode, offset, injected);
        std::_Exit(86);
    });
    std::size_t groups = 0, fault_points = 0, propagated = 0, allocation_free_groups = 0;
    for (std::size_t index = 0; index < 2; ++index) {
        sample_name = fixed::samples[index].name;
        const Inputs input(index);
        ViewsAndSwap(input);
        for (const auto& test : cases) {
            if (argc == 2 && std::strstr(test.name, argv[1]) == nullptr) continue;
            stage = test.name;
            for (const auto* selected : {"single", "persistent"}) {
                mode = selected; persistent = mode[0] == 'p'; offset = kMeasure;
                const auto first = Run(test, input, kMeasure), second = Run(test, input, kMeasure);
                Require(first.points == second.points, "两次控制实际分配点数一致");
                Require(first.points != 0 || AllowsNoAllocation(test), "需要候选资源的操作具有实际分配点");
                std::size_t group_throws = 0;
                for (offset = 0; offset <= first.points; ++offset) {
                    const auto result = Run(test, input, offset);
                    Require(result.hit == (offset < first.points), "每个测得分配点实际注入且末尾哨兵不注入");
                    fault_points += result.hit; group_throws += result.threw;
                }
                if (persistent && test.diagnostic && first.points != 0)
                    Require(group_throws != 0, "持续失败实际覆盖独立诊断分配异常");
                if (!test.diagnostic) Require(group_throws == 0, "无诊断路径不传播分配异常");
                propagated += group_throws; allocation_free_groups += first.points == 0; ++groups;
                std::printf("allocation_group=%s sample=%.*s mode=%s points=%zu propagated=%zu allocation_free=%d status=passed\n",
                    stage, static_cast<int>(sample_name.size()), sample_name.data(), mode, first.points, group_throws,
                    first.points == 0);
            }
        }
    }
    if (groups == 0) return 2;
    std::printf("world_migration_decision_schema2_allocation groups=%zu fault_points=%zu propagated=%zu allocation_free_groups=%zu checks=%zu status=passed\n",
        groups, fault_points, propagated, allocation_free_groups, checks);
    return 0;
}
