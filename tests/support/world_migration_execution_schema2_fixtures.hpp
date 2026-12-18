#pragma once

#include <worldloom/kernel/world_migration_execution.hpp>
#include "world_migration_execution_fixtures.hpp"
#include "world_migration_schema2_golden.hpp"
#include "world_migration_execution_schema2_nonempty_fixed.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace worldloom::tests::migration_execution_schema2 {
using namespace kernel;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
namespace golden = worldloom::tests::world_migration_schema2_golden;

struct Calls {
    u64 global = 0, recovery = 0, legacy_query = 0, typed_query = 0;
    u64 old_rule = 0, new_rule = 0;
};

inline RuleDefinition Rule(u64 version, Calls* calls) {
    RuleDefinition rule;
    rule.source = {"r", version, version == 1 ? 201u : 202u};
    rule.evaluator = [version, calls](const ActionSnapshot& view) {
        if (version == 1) ++calls->old_rule; else ++calls->new_rule;
        ActionEvaluation result;
        result.state = view.request.requested_state;
        result.reason = std::string("r\0\xff", 3);
        const auto old_value = std::get<i64>(view.entities.at(view.request.actor).fields.at(1).StorageValue());
        if (old_value < 5) throw std::runtime_error("旧规则依赖字段不满足完整输入");
        result.mutations = {{view.request.actor, 1, MutationOp::ADD, PropertyValue(i64{version == 1 ? 1 : 10})}};
        RelationFactSpec fact;
        fact.type = {100, 1};
        fact.endpoints = {{2, view.request.actor}};
        fact.attributes = {{8, PropertyValue(i64{1})}};
        fact.begin = view.time;
        result.relation_effects = {{RelationEffectKind::CREATE, {}, fact}};
        return result;
    };
    return rule;
}

inline RuleDefinition SeedRule() {
    RuleDefinition rule;
    rule.source = {"probe-relation",1,203};
    rule.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation result;
        result.state = ActionState::COMPLETED;
        RelationFactSpec fact;
        fact.type = {100,1}; fact.endpoints = {{2,view.request.target}};
        fact.attributes = {{8,PropertyValue(i64{7})}}; fact.begin = view.time;
        result.relation_effects = {{RelationEffectKind::CREATE,{},fact}};
        return result;
    };
    return rule;
}

inline WorldMigrationExecutionRegistration Registration(const WorldMigrationReference& reference,
    const WorldMigrationExecutor& executor) {
    const auto& name = reference.key.name;
    const std::string original = "schema2-codec:" + name + "@1";
    std::vector<u8> specification(original.begin(), original.end());
    fixture::Must(SHA256::Hash(specification) == reference.spec_sha256);
    return {reference, specification, executor};
}

struct Scenario {
    Calls calls;
    WorldMigrationSource source;
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    WorldMigrationDecisionDocument decision;
    std::vector<u8> plan_bytes, decision_bytes;
    WorldMigrationExecutionInputs inputs;
    std::unique_ptr<WorldRuntime> owner;

    template<class Sample>
    explicit Scenario(const Sample& sample) {
        fixture::Must(WorldMigrationSourceCapture::CaptureCheckpoint(sample.source, &source) == ErrorCode::SUCCESS);
        fixture::Must(WorldCheckpointCodec::Decode(sample.target, &target) == ErrorCode::SUCCESS);
        WorldMigrationPlan decoded;
        fixture::Must(WorldMigrationPlanCodec::Decode(sample.plan, &decoded) == ErrorCode::SUCCESS);
        plan = *decoded.Describe();
        fixture::Must(plan.manual_items.empty());
        WorldMigrationManualItem item;
        item.key = fixture::Key("ex2-fixed-approval");
        const auto& entity = source.Checkpoint()->entities.at({41});
        item.subject = IssuedEntityIdentity{entity.born.address, 41};
        item.reason_kind = WorldMigrationManualReason::MEANING_UNRESOLVED;
        item.reason = "批准固定计划中的声明和旧活动边界";
        item.responsible_role = fixture::Key("world-author");
        auto reference = fixture::Ref("ex2-approval");
        decision.schema_version = 2;
        decision.plan_schema_version = 2;
        decision.scope_policy_version = 2;
        decision.key = reference.key; decision.version = reference.version;
        decision.plan_key = plan.key; decision.plan_version = plan.version;
        decision.source_context = plan.source_context; decision.target_context = plan.target_context;
        decision.item = item;
        decision.outcome = WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
        decision.conditions = {WorldMigrationDecisionSourceField{{{entity.born.address, 41}, 0}, PropertyValue(i64{14})},
            WorldMigrationDecisionDeclarationPreservedBoundary{}};
        item.decision = reference;
        plan.manual_items.push_back(item);
        fixture::Must(WorldMigrationDecisionCodec::ComputePlanScope(plan, &decision.plan_scope_sha256) == ErrorCode::SUCCESS);
        fixture::Must(WorldMigrationDecisionCodec::Encode(decision, &decision_bytes) == ErrorCode::SUCCESS);
        reference.spec_sha256 = SHA256::Hash(decision_bytes);
        plan.manual_items.front().decision = reference;
        fixture::Must(WorldMigrationPlanCodec::Encode(plan, &plan_bytes) == ErrorCode::SUCCESS);
        fixture::Must(WorldMigrationDecisionCodec::CheckBinding(decision_bytes, plan, plan.manual_items.front(),
            *source.Checkpoint(), target) == ErrorCode::SUCCESS);
        fixture::Must(plan.declaration_evolution && source.Checkpoint()->active_actions.size() == 1);
        const auto& cp = *source.Checkpoint();
        const auto& evolution = *plan.declaration_evolution;
        WorldRuntimeCatalogInstallation installed;
        installed.installation.address = cp.address;
        installed.installation.time_domain = cp.time_domain;
        installed.installation.definition_version = cp.definition_version;
        installed.installation.time_domain_version = cp.time_domain_version;
        installed.installation.profile = cp.profile;
        installed.installation.relations = cp.relations.Get()->options;
        installed.dispatch = evolution.source_dispatch;
        if (installed.dispatch.value == WorldActionDispatchPolicy::DEFAULT_MATCH) {
            installed.installation.rules = {{11, Rule(1, &calls)}};
            if constexpr (requires {sample.after;}) installed.installation.rules.emplace(12,SeedRule());
            fixture::Must(WorldRuntime::CreateFromCheckpoint(cp, installed.installation, &owner) == ErrorCode::SUCCESS);
            inputs.defaults.push_back({11, WorldMigrationNewRuleSelection{Rule(2, &calls)}});
        } else {
            installed.installation.rules = {{11, Rule(2, &calls)}};
            if constexpr (requires {sample.after;}) installed.installation.rules.emplace(12,SeedRule());
            installed.historical = {{11, Rule(1, &calls)}};
            fixture::Must(WorldRuntime::CreateFromCheckpointWithCatalog(cp, installed, &owner) == ErrorCode::SUCCESS);
            inputs.defaults.push_back({11, WorldMigrationCapturedRuleSelection{{"r", 2, 202}}});
        }
        fixture::Must(owner->ExportCheckpoint() == cp && owner->GetDispatchPolicy() == evolution.source_dispatch);
        if constexpr (requires {sample.after;})
            inputs.defaults.push_back({12,WorldMigrationCapturedRuleSelection{{"probe-relation",1,203}}});
        BindExecutors();
    }

    void BindExecutors() {
        const WorldCheckpoint captured(*source.Checkpoint());
        const WorldCheckpoint intended(target);
        const WorldMigrationPlanDocument fixed(plan);
        WorldMigrationGlobalExecutor global{[this, captured, intended, fixed](const WorldCheckpoint& actual,
            const WorldMigrationPlanDocument& document, std::optional<WorldCheckpoint>* output, std::string*) {
            ++calls.global;
            if (actual != captured || document != fixed) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            output->emplace(intended);
            return ErrorCode::SUCCESS;
        }};
        inputs.registrations.push_back(Registration(plan.converter, global));
        WorldMigrationRecoveryExecutor recover{[this, captured, intended](std::span<const u8> bytes,
            const WorldMigrationPlanDocument&, std::optional<WorldCheckpoint>* output, std::string* error) {
            ++calls.recovery;
            WorldCheckpoint restored;
            const auto code = WorldCheckpointCodec::Decode(bytes, &restored, error);
            if (code != ErrorCode::SUCCESS) return code;
            if (restored != captured && restored != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            output->emplace(restored);
            return ErrorCode::SUCCESS;
        }};
        inputs.registrations.push_back(Registration(plan.recovery, recover));
        for (const auto& query : plan.queries) {
            if (std::holds_alternative<WorldMigrationFieldExpectation>(query.subject) ||
                std::holds_alternative<WorldMigrationPreservedState>(query.subject)) {
                const auto original = execution::QueryExecutor();
                WorldMigrationQueryExecutor legacy{[this, original](const WorldCheckpoint& a, const WorldCheckpoint& b,
                    const WorldMigrationQuery& q, std::optional<WorldMigrationQueryValue>* out, std::string* error) {
                    ++calls.legacy_query;
                    return original.execute(a, b, q, out, error);
                }};
                inputs.registrations.push_back(Registration(query.reference, legacy));
                continue;
            }
            // q6数据取自独立原件；回调核固定两端和查询，实际旧规则由库另行执行。
            WorldMigrationTypedQueryExecutor typed{[this, captured, intended, fixed_query = query](
                const WorldCheckpoint& actual_source, const WorldCheckpoint& actual_target, const WorldMigrationQuery& q,
                std::optional<WorldMigrationTypedQueryValue>* out, std::string*) {
                ++calls.typed_query;
                if (actual_source != captured || actual_target != intended || q != fixed_query)
                    return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                WorldMigrationTypedQueryValue result;
                if (const auto* declaration = std::get_if<WorldMigrationDeclarationExpectation>(&q.subject)) {
                    const auto& boundary = declaration->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                        actual_source : actual_target;
                    const auto& types = boundary.relations.Get()->options.types;
                    const auto found = types.find(declaration->type);
                    result.state = found == types.end() ? WorldMigrationQueryState::ABSENT : WorldMigrationQueryState::VALUE;
                    if (found != types.end()) result.value = found->second;
                } else if (const auto* limits = std::get_if<WorldMigrationLimitsExpectation>(&q.subject)) {
                    const auto& boundary = limits->boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ?
                        actual_source : actual_target;
                    result.state = WorldMigrationQueryState::VALUE;
                    result.value = boundary.relations.Get()->options.limits;
                } else if (std::holds_alternative<WorldMigrationDeclarationPreservedState>(q.subject)) {
                    result.state = WorldMigrationQueryState::PRESERVED;
                    result.value = WorldMigrationPreservedMarker{};
                } else if (const auto* active = std::get_if<WorldMigrationActiveExpectation>(&fixed_query.subject)) {
                    result.state = WorldMigrationQueryState::VALUE;
                    result.value = active->expected;
                } else return ErrorCode::ERR_WORLD_MIGRATION_INVALID;
                out->emplace(result);
                return ErrorCode::SUCCESS;
            }};
            inputs.registrations.push_back(Registration(query.reference, typed));
        }
        inputs.decisions.push_back({*plan.manual_items.front().decision, decision_bytes});
    }
};

inline bool EqualBytes(std::span<const u8> a, std::span<const u8> b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}
inline bool ReportEqual(const WorldMigrationExecutionReport& a, const WorldMigrationExecutionReport& b) {
    const auto same = [](const auto& left, const auto& right, const auto& compare) {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(), compare);
    };
    return a.plan_sha256 == b.plan_sha256 && a.approved_items == b.approved_items &&
        a.reservation_actions_checked == b.reservation_actions_checked && a.source_restored == b.source_restored &&
        a.target_restored == b.target_restored && a.replayed_source_requests == b.replayed_source_requests &&
        a.replayed_target_requests == b.replayed_target_requests &&
        same(a.executions,b.executions,[](const auto& x,const auto& y){return x.reference==y.reference && x.use==y.use;}) &&
        same(a.rules,b.rules,[](const auto& x,const auto& y){return x.selector==y.selector && x.origin==y.origin && x.is_target_default==y.is_target_default;}) &&
        same(a.queries,b.queries,[](const auto& x,const auto& y){return x.reference==y.reference && x.run==y.run && x.result==y.result;}) &&
        same(a.typed_queries,b.typed_queries,[](const auto& x,const auto& y){return x.reference==y.reference && x.run==y.run && x.result==y.result;}) &&
        same(a.specifications,b.specifications,[](const auto& x,const auto& y){return x.reference==y.reference && x.use==y.use && x.bytes==y.bytes;}) &&
        same(a.decisions,b.decisions,[](const auto& x,const auto& y){return x.item==y.item && x.reference==y.reference && x.bytes==y.bytes;});
}

struct SavedSource {
    WorldMigrationSourceDescriptor descriptor;
    WorldCheckpoint checkpoint;
    std::vector<u8> bytes, first, last, first_checkpoint, last_checkpoint;
    std::optional<WorldCapturedJournalFrameView> first_view, last_view;
    const WorldMigrationSourceDescriptor* descriptor_address;
    const WorldCheckpoint* checkpoint_address;
    const u8 *bytes_address, *first_address = nullptr, *last_address = nullptr;
    explicit SavedSource(const WorldMigrationSource& source)
        : descriptor(*source.Describe()), checkpoint(*source.Checkpoint()),
          bytes(source.CheckpointBytes().begin(),source.CheckpointBytes().end()),
          descriptor_address(source.Describe()),checkpoint_address(source.Checkpoint()),bytes_address(source.CheckpointBytes().data()) {
        if (const auto frame=source.FirstFrame()) {
            first_view=frame; first.assign(frame->bytes.begin(),frame->bytes.end()); first_address=frame->bytes.data();
            first_checkpoint.assign(frame->checkpoint_bytes.begin(),frame->checkpoint_bytes.end());
        }
        if (const auto frame=source.LastFrame()) {
            last_view=frame; last.assign(frame->bytes.begin(),frame->bytes.end()); last_address=frame->bytes.data();
            last_checkpoint.assign(frame->checkpoint_bytes.begin(),frame->checkpoint_bytes.end());
        }
    }
    static bool FrameMatches(const std::optional<WorldCapturedJournalFrameView>& actual,
        const std::optional<WorldCapturedJournalFrameView>& saved, const std::vector<u8>& checkpoint) {
        if (actual.has_value()!=saved.has_value()) return false;
        return !actual || (actual->begin==saved->begin && actual->end==saved->end &&
            actual->schema_version==saved->schema_version && actual->revision==saved->revision &&
            actual->bytes.data()==saved->bytes.data() && actual->bytes.size()==saved->bytes.size() &&
            actual->checkpoint_bytes.data()==saved->checkpoint_bytes.data() &&
            actual->checkpoint_bytes.size()==saved->checkpoint_bytes.size() &&
            EqualBytes(actual->checkpoint_bytes,checkpoint));
    }
    bool Matches(const WorldMigrationSource& source) const {
        if (!source.HasValue() || *source.Describe()!=descriptor || *source.Checkpoint()!=checkpoint ||
            !EqualBytes(source.CheckpointBytes(),bytes) || source.Describe()!=descriptor_address ||
            source.Checkpoint()!=checkpoint_address || source.CheckpointBytes().data()!=bytes_address) return false;
        const auto a=source.FirstFrame(), b=source.LastFrame();
        if (a.has_value()!=!first.empty() || b.has_value()!=!last.empty() ||
            !FrameMatches(a,first_view,first_checkpoint) || !FrameMatches(b,last_view,last_checkpoint)) return false;
        return !a || (EqualBytes(a->bytes,first) && EqualBytes(b->bytes,last) &&
            a->bytes.data()==first_address && b->bytes.data()==last_address);
    }
};
struct SavedPrepared {
    WorldCheckpoint source, target;
    SavedSource original, segment;
    WorldMigrationLinkDocument link;
    WorldMigrationExecutionReport report;
    std::vector<u8> plan, link_plan;
    const WorldCheckpoint *source_address, *target_address;
    const WorldMigrationExecutionReport* report_address;
    const WorldMigrationLink* link_address;
    const WorldMigrationSource *source_wrapper_address, *target_wrapper_address;
    const WorldMigrationLinkDocument* document_address;
    const u8 *plan_address, *link_plan_address;
    explicit SavedPrepared(const WorldPreparedMigration& p)
        : source(*p.SourceCheckpoint()),target(*p.TargetCheckpoint()),original(*p.Source()),segment(*p.TargetSegment()),
          link(*p.Link()->Describe()),report(*p.Report()),plan(p.PlanBytes().begin(),p.PlanBytes().end()),
          link_plan(p.Link()->PlanBytes().begin(),p.Link()->PlanBytes().end()),source_address(p.SourceCheckpoint()),
          target_address(p.TargetCheckpoint()),report_address(p.Report()),link_address(p.Link()),source_wrapper_address(p.Source()),target_wrapper_address(p.TargetSegment()),document_address(p.Link()->Describe()),
          plan_address(p.PlanBytes().data()),link_plan_address(p.Link()->PlanBytes().data()) {}
    bool Matches(const WorldPreparedMigration& p) const {
        return p.HasValue() && p.SourceCheckpoint()==source_address && p.TargetCheckpoint()==target_address &&
            *p.SourceCheckpoint()==source && *p.TargetCheckpoint()==target && p.Report()==report_address &&
            ReportEqual(*p.Report(),report) && p.Link()==link_address && p.Link()->Describe()==document_address &&
            *p.Link()->Describe()==link && p.PlanBytes().data()==plan_address && EqualBytes(p.PlanBytes(),plan) &&
            p.Link()->PlanBytes().data()==link_plan_address && EqualBytes(p.Link()->PlanBytes(),link_plan) &&
            p.Source()==source_wrapper_address && p.TargetSegment()==target_wrapper_address &&
            original.Matches(*p.Source()) && segment.Matches(*p.TargetSegment());
    }
};
} // namespace worldloom::tests::migration_execution_schema2
