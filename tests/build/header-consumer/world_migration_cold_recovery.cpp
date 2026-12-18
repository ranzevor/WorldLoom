#include <worldloom/kernel/world_migration_cold_recovery.hpp>
#include "../../support/world_migration_execution_schema2_strong_fixtures.hpp"

#include <cstdio>
#include <functional>
#include <stdexcept>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace rich = worldloom::tests::migration_execution_schema2_strong;
using Code = ErrorCode;

WorldMigrationRuntimeShape Shape(const WorldCheckpoint& cp, const WorldRuntime& runtime) {
    return {cp.address, cp.profile, cp.time_domain, cp.definition_version, cp.time_domain_version,
        cp.relations.Get()->options, runtime.GetDispatchPolicy(), runtime.GetCatalogLimits()};
}

void Require(bool condition) {
    if (!condition) throw std::runtime_error("成对冷恢复独立消费者失败");
}
}

int main() {
    try {
        rich::Scenario scenario(rich::samples[0]);
        const auto source_cp = scenario.owner->ExportCheckpoint();
        const auto source_shape = Shape(source_cp, *scenario.owner);
        const auto source_installation = rich::SourceInstall(source_cp, scenario.rules);
        WorldPreparedMigration prepared;
        Require(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes,
            scenario.inputs, &prepared) == Code::SUCCESS && WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied());
        const auto target_shape = Shape(scenario.target, *scenario.owner);
        auto target_installation = rich::TargetInstall(scenario.target, scenario.rules);
        target_installation.limits = *target_shape.catalog_limits;
        std::vector<worldloom::core::u8> bytes;
        WorldMigrationSource target;
        WorldMigrationLink link;
        Require(WorldEventJournal::Save(*scenario.owner, &bytes).error_code == Code::SUCCESS &&
            WorldMigrationSourceCapture::CaptureJournal(bytes, &target) == Code::SUCCESS &&
            WorldMigrationLinkBuilder::Build(scenario.source, target, scenario.plan, &link) == Code::SUCCESS);
        WorldColdRecoveredMigration output;
        Require(WorldMigrationColdRecovery::Prepare(scenario.source, target, link, scenario.plan_bytes, source_shape,
            std::cref(source_installation), target_shape, std::cref(target_installation), &output) == Code::SUCCESS &&
            output.SourceRuntime()->ExportCheckpoint() == source_cp && output.TargetRuntime()->ExportCheckpoint() == scenario.target);
        const auto* old_source = output.SourceRuntime();
        const auto* old_target = output.TargetRuntime();
        auto wrong = target_installation;
        wrong.installation.rules[11] = rich::Old(scenario.rules);
        wrong.historical.clear();
        Require(WorldMigrationColdRecovery::Prepare(scenario.source, target, link, output.PlanBytes(), *output.SourceShape(),
            std::cref(source_installation), *output.TargetShape(), std::cref(wrong), &output) == Code::ERR_WORLD_CHECKPOINT_VERSION &&
            output.SourceRuntime() == old_source && output.TargetRuntime() == old_target);
        Require(WorldMigrationColdRecovery::Prepare(scenario.source, target, link, output.PlanBytes(), *output.SourceShape(),
            std::cref(source_installation), *output.TargetShape(), std::cref(target_installation), &output) == Code::SUCCESS);
        const auto cancelled = output.SourceRuntime()->AdvanceLongAction(1, ActionState::CANCELLED, std::nullopt, 0);
        Require(cancelled.error_code == Code::SUCCESS && rich::Value(output.SourceRuntime()->ExportCheckpoint(), 0) == 17);
        ActionRequest request;
        request.address = scenario.target.address;
        request.actor = request.target = {41};
        request.rule_id = 11;
        const auto receipt = output.TargetRuntime()->SubmitAction(request);
        Require(receipt.error_code == Code::SUCCESS && receipt.rule_source == RuleImplementationSource{"ex2-rich-rule", 2, 702} &&
            rich::Value(output.TargetRuntime()->ExportCheckpoint(), 2) == 150);
        std::puts("world_migration_cold_recovery_consumer status=passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
