#pragma once

#include "world_migration_execution_fixtures.hpp"

#include <memory>
#include <string>
#include <vector>

namespace worldloom::tests::migration_execution_allocation {
using namespace kernel;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;

struct Scenario {
    std::unique_ptr<WorldRuntime> owner;
    WorldMigrationSource source;
    WorldCheckpoint target;
    WorldMigrationPlanDocument plan;
    WorldMigrationDecisionDocument decision;
    std::vector<u8> plan_bytes, decision_bytes;
    WorldMigrationExecutionInputs inputs;
    bool external_binding_changed = false;

    Scenario() : owner(fixture::Source(true, true)) {
        fixture::Capture(owner->ExportCheckpoint(), &source, true, 3, true);
        execution::Plan(source, &target, &plan, &plan_bytes);
        WorldMigrationManualItem item;
        item.key = fixture::Key("allocation-item");
        item.subject = WorldMigrationFieldSelector{{source.Checkpoint()->entities.at({1}).born.address, 1}, 4};
        item.reason = std::string(200, 'm');
        item.responsible_role = fixture::Key("allocation-role");
        plan.manual_items.push_back(item);
        decision.key = fixture::Key("allocation-decision");
        decision.version = 1;
        decision.plan_key = plan.key;
        decision.plan_version = plan.version;
        fixture::Must(WorldMigrationDecisionCodec::ComputePlanScope(plan, &decision.plan_scope_sha256) == ErrorCode::SUCCESS);
        decision.source_context = plan.source_context;
        decision.target_context = plan.target_context;
        decision.item = item;
        decision.outcome = WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
        const IssuedEntityIdentity entity{source.Checkpoint()->entities.at({1}).born.address, 1};
        decision.conditions = {
            WorldMigrationDecisionSourceField{{entity, 0}, PropertyValue(true)},
            WorldMigrationDecisionSourceField{{entity, 4}, source.Checkpoint()->entities.at({1}).fields.at(4)},
            WorldMigrationDecisionPreservedBoundary{}};
        BindDecision();
        inputs = execution::Inputs(plan);
        inputs.decisions.push_back({*plan.manual_items.front().decision, decision_bytes});
        const auto original = std::get<WorldMigrationGlobalExecutor>(inputs.registrations.front().executor);
        // 非短字符串的实际来源字段使执行器复制覆盖其拥有型堆存储。
        const auto& text = std::get<std::string>(source.Checkpoint()->entities.at({1}).fields.at(4).StorageValue());
        WorldMigrationGlobalExecutor owned{[original, storage = text](
            const WorldCheckpoint& before, const WorldMigrationPlanDocument& document,
            std::optional<WorldCheckpoint>* output, std::string* error) {
            if (std::get<std::string>(before.entities.at({1}).fields.at(4).StorageValue()) != storage)
                return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            return original.execute(before, document, output, error);
        }};
        inputs.registrations.front().executor = owned;
    }

    void BindDecision() {
        fixture::Must(WorldMigrationDecisionCodec::Encode(decision, &decision_bytes) == ErrorCode::SUCCESS);
        plan.manual_items.front().decision = WorldMigrationReference{decision.key, decision.version, SHA256::Hash(decision_bytes)};
        fixture::Must(WorldMigrationPlanCodec::Encode(plan, &plan_bytes) == ErrorCode::SUCCESS);
    }
};
}
