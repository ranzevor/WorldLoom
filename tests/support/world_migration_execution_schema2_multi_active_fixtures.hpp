#pragma once
#include "world_migration_execution_schema2_fixtures.hpp"

namespace worldloom::tests::migration_execution_schema2_multi_active {
using namespace kernel;
namespace baseline = worldloom::tests::migration_execution_schema2;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
using baseline::Registration;
using baseline::Calls;
using baseline::Rule;
using baseline::SeedRule;
using baseline::EqualBytes;
using baseline::SavedPrepared;
using baseline::SavedSource;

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
        fixture::Must(plan.declaration_evolution && source.Checkpoint()->active_actions.size() == 2);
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
            installed.installation.rules = {{11, Rule(1, &calls)}};
            if constexpr (requires {sample.after;}) installed.installation.rules.emplace(12,SeedRule());
            installed.historical = {{11, Rule(2, &calls)}};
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

}
