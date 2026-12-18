#pragma once

#include "world_migration_cold_recovery_behavior.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace worldloom::tests::migration_cold_recovery {

struct SavedColdPair {
    const WorldRuntime* source;
    const WorldRuntime* target;
    WorldMigrationCapture source_capture, target_capture;
    WorldMigrationSourceDescriptor source_descriptor, target_descriptor;
    WorldMigrationRuntimeShape source_shape, target_shape;
    WorldMigrationLinkDocument link;
    std::vector<u8> plan;
    const u8* plan_address;
    explicit SavedColdPair(const WorldColdRecoveredMigration& value)
        : source(value.SourceRuntime()), target(value.TargetRuntime()), source_descriptor(*value.SourceDescriptor()),
          target_descriptor(*value.TargetDescriptor()), source_shape(*value.SourceShape()), target_shape(*value.TargetShape()),
          link(*value.Link()), plan(value.PlanBytes().begin(), value.PlanBytes().end()), plan_address(value.PlanBytes().data()) {
        rich::Good(source->CaptureMigrationBoundary(&source_capture), "保存冷source完整规则和状态");
        rich::Good(target->CaptureMigrationBoundary(&target_capture), "保存冷target完整规则和状态");
    }
    bool Matches(const WorldColdRecoveredMigration& value) const {
        return value.SourceRuntime() == source && value.TargetRuntime() == target &&
            source->MatchesMigrationBoundary(source_capture) && target->MatchesMigrationBoundary(target_capture) &&
            *value.SourceDescriptor() == source_descriptor && *value.TargetDescriptor() == target_descriptor &&
            *value.SourceShape() == source_shape && *value.TargetShape() == target_shape && *value.Link() == link &&
            value.PlanBytes().data() == plan_address &&
            std::equal(plan.begin(), plan.end(), value.PlanBytes().begin(), value.PlanBytes().end());
    }
};

struct RecoveryFixture {
    rich::Scenario scenario;
    WorldCheckpoint source_cp;
    WorldRuntimeInstallation source_installation;
    WorldRuntimeCatalogInstallation target_installation;
    WorldMigrationRuntimeShape source_shape, target_shape;
    WorldMigrationSource target;
    WorldMigrationLink link;
    std::vector<u8> source_bytes, target_bytes;
    explicit RecoveryFixture(const rich::Sample& sample = rich::samples[0], bool journal_source = false) : scenario(sample) {
        source_cp = scenario.owner->ExportCheckpoint();
        source_shape = RuntimeShape(source_cp, *scenario.owner);
        source_installation = rich::SourceInstall(source_cp, scenario.rules);
        source_bytes = scenario.source_raw;
        if (journal_source) {
            source_bytes.clear();
            rich::Good(WorldEventJournal::Save(*scenario.owner, &source_bytes).error_code, "拒绝控制真实保存WLJ来源");
            rich::Good(WorldMigrationSourceCapture::CaptureJournal(source_bytes, &scenario.source), "拒绝控制捕获实际WLJ来源");
            const auto& descriptor = *scenario.source.Describe();
            scenario.plan.source_bytes = {descriptor.checkpoint_bytes, descriptor.complete_prefix_bytes,
                descriptor.actual_bytes, descriptor.checkpoint_sha256, descriptor.complete_prefix_sha256, descriptor.actual_sha256};
            scenario.plan.manual_items.clear();
            scenario.inputs.registrations.clear();
            scenario.inputs.decisions.clear();
            scenario.AddDecision();
            scenario.BindExecutors();
        }
        WorldPreparedMigration prepared;
        rich::Good(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes,
            scenario.inputs, &prepared), "拒绝控制的真实迁移准备");
        rich::Must(WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(), "拒绝控制的真实迁移采用");
        target_shape = RuntimeShape(scenario.target, *scenario.owner);
        target_installation = rich::TargetInstall(scenario.target, scenario.rules);
        target_installation.limits = *target_shape.catalog_limits;
        rich::Good(WorldEventJournal::Save(*scenario.owner, &target_bytes).error_code, "拒绝控制保存真实目标首帧");
        rich::Good(WorldMigrationSourceCapture::CaptureJournal(target_bytes, &target), "拒绝控制捕获完整目标段");
        rich::Good(WorldMigrationLinkBuilder::Build(scenario.source, target, scenario.plan, &link), "拒绝控制绑定指定完整计划");
    }
    Code Recover(WorldColdRecoveredMigration* output) const {
        return WorldMigrationColdRecovery::Prepare(scenario.source, target, link, scenario.plan_bytes,
            source_shape, std::cref(source_installation), target_shape, std::cref(target_installation), output);
    }
};

struct CopyLife {
    unsigned copies = 0, live = 0;
};
struct TrackedEvaluator {
    std::shared_ptr<CopyLife> state;
    decltype(RuleDefinition{}.evaluator) original;
    TrackedEvaluator(const std::shared_ptr<CopyLife>& life, const decltype(original)& callback)
        : state(life), original(callback) { ++state->live; }
    TrackedEvaluator(const TrackedEvaluator& other) : state(other.state), original(other.original) {
        ++state->live;
        ++state->copies;
    }
    ~TrackedEvaluator() { --state->live; }
    ActionEvaluation operator()(const ActionSnapshot& snapshot) const { return original(snapshot); }
};

template<class Check>
void InstallationFailures(Check check) {
    RecoveryFixture fixture;
    WorldColdRecoveredMigration output;
    check(fixture.Recover(&output) == Code::SUCCESS, "拒绝控制先填充完整非空共同输出");
    const migration_execution_schema2::SavedSource source_before(fixture.scenario.source), target_before(fixture.target);
    const auto plan_before = fixture.scenario.plan_bytes;
    const auto link_before = *fixture.link.Describe();
    WorldMigrationCapture live_before;
    rich::Good(fixture.scenario.owner->CaptureMigrationBoundary(&live_before), "保存迁移后真实owner");
    const auto counts = Counters(fixture.scenario.rules);
    auto reject = [&](const WorldMigrationRuntimeShape& source_shape, const WorldMigrationInstallationView& source,
        const WorldMigrationRuntimeShape& target_shape, const WorldMigrationInstallationView& target, Code expected) {
        const SavedColdPair old(output);
        const auto actual = WorldMigrationColdRecovery::Prepare(fixture.scenario.source, fixture.target, fixture.link,
            fixture.scenario.plan_bytes, source_shape, source, target_shape, target, &output);
        check(actual == expected, "成对恢复拒绝保留正式形状或工厂错误分类");
        check(old.Matches(output) && source_before.Matches(fixture.scenario.source) && target_before.Matches(fixture.target) &&
            fixture.scenario.plan_bytes == plan_before && *fixture.link.Describe() == link_before &&
            fixture.scenario.owner->MatchesMigrationBoundary(live_before) && Counters(fixture.scenario.rules) == counts,
            "拒绝保护全部非空旧输出、正式live owner及完整借用输入");
        check(fixture.Recover(&output) == Code::SUCCESS, "纠正形状或规则后立即重试成对交付");
    };
    for (unsigned side = 0; side < 2; ++side) for (unsigned axis = 0; axis < 16; ++axis) {
        auto source_shape = fixture.source_shape, target_shape = fixture.target_shape;
        auto& shape = side == 0 ? source_shape : target_shape;
        if (axis == 0) ++shape.address.world_id;
        if (axis == 1) ++shape.address.branch_id;
        if (axis == 2) shape.profile = WorldRuntimeProfile::SCALAR;
        if (axis == 3) ++shape.time_domain;
        if (axis == 4) ++shape.definition_version;
        if (axis == 5) ++shape.time_domain_version;
        if (axis == 6) shape.relations.reset();
        if (axis == 7) ++shape.relations->limits.max_facts;
        if (axis == 8) ++shape.relations->limits.source.content_fingerprint;
        if (axis == 9) ++shape.dispatch.schema_version;
        if (axis == 10) shape.dispatch.value = side == 0 ? WorldActionDispatchPolicy::EXACT_ACTION : WorldActionDispatchPolicy::DEFAULT_MATCH;
        if (axis == 11) shape.catalog_limits = shape.catalog_limits ? std::nullopt : std::optional<WorldRuntimeCatalogLimits>{{37, 113, 8192}};
        if (axis >= 12) {
            if (!shape.catalog_limits) shape.catalog_limits = WorldRuntimeCatalogLimits{37, 113, 8192};
            if (axis == 12) ++shape.catalog_limits->max_entries;
            if (axis == 13) ++shape.catalog_limits->max_callbacks;
            if (axis == 14) ++shape.catalog_limits->max_source_bytes;
            if (axis == 15) shape.catalog_limits->max_entries = 0;
        }
        reject(source_shape, std::cref(fixture.source_installation), target_shape,
            std::cref(fixture.target_installation), Code::ERR_WORLD_CHECKPOINT_VERSION);
    }
    for (unsigned axis = 0; axis < 9; ++axis) {
        auto supplied = fixture.target_installation;
        auto& declaration = supplied.installation;
        if (axis == 0) ++declaration.address.world_id;
        if (axis == 1) ++declaration.address.branch_id;
        if (axis == 2) declaration.profile = WorldRuntimeProfile::SCALAR;
        if (axis == 3) ++declaration.time_domain;
        if (axis == 4) ++declaration.definition_version;
        if (axis == 5) ++declaration.time_domain_version;
        if (axis == 6) declaration.relations.reset();
        if (axis == 7) ++declaration.relations->limits.max_facts;
        if (axis == 8) ++supplied.limits.max_entries;
        reject(fixture.source_shape, std::cref(fixture.source_installation), fixture.target_shape,
            std::cref(supplied), Code::ERR_WORLD_CHECKPOINT_VERSION);
    }
    WorldRuntimeCatalogInstallation enabled;
    enabled.installation = fixture.source_installation;
    enabled.limits = {37, 113, 8192};
    auto enabled_shape = fixture.source_shape;
    enabled_shape.catalog_limits = enabled.limits;
    reject(fixture.source_shape, std::cref(enabled), fixture.target_shape, std::cref(fixture.target_installation),
        Code::ERR_WORLD_CHECKPOINT_VERSION);
    reject(enabled_shape, std::cref(fixture.source_installation), fixture.target_shape, std::cref(fixture.target_installation),
        Code::ERR_WORLD_CHECKPOINT_VERSION);
    enabled.dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
    std::unique_ptr<WorldRuntime> still_resolves;
    check(WorldRuntime::CreateFromCheckpointWithCatalog(fixture.source_cp, enabled, &still_resolves) == Code::SUCCESS,
        "错dispatch的单一旧默认仍能实际解析所有旧行动");
    enabled_shape.dispatch = enabled.dispatch;
    reject(enabled_shape, std::cref(enabled), fixture.target_shape, std::cref(fixture.target_installation),
        Code::ERR_WORLD_CHECKPOINT_VERSION);
    for (unsigned axis = 0; axis < 5; ++axis) {
        auto supplied = fixture.target_installation;
        if (axis == 0) {
            supplied.installation.rules[11] = rich::Old(fixture.scenario.rules);
            supplied.historical.clear();
        }
        if (axis == 1) ++supplied.installation.rules.at(11).source.version;
        if (axis == 2) ++supplied.installation.rules.at(11).source.content_fingerprint;
        if (axis == 3) supplied.installation.rules.emplace(13, rich::Seed());
        if (axis == 4) {
            supplied.historical.push_back({11, supplied.installation.rules.at(11)});
            supplied.installation.rules.erase(11);
        }
        std::unique_ptr<WorldRuntime> independently_valid;
        check(WorldRuntime::CreateFromCheckpointWithCatalog(fixture.scenario.target, supplied, &independently_valid) == Code::SUCCESS &&
            independently_valid->ExportCheckpoint() == fixture.scenario.target,
            "缺项、多项或错selector目标默认各自仍能恢复全部旧历史");
        reject(fixture.source_shape, std::cref(fixture.source_installation), fixture.target_shape, std::cref(supplied),
            Code::ERR_WORLD_CHECKPOINT_VERSION);
    }
    for (unsigned dimension = 0; dimension < 3; ++dimension) {
        auto supplied = fixture.target_installation;
        if (dimension == 0) supplied.limits.max_entries = 1;
        if (dimension == 1) supplied.limits.max_callbacks = 1;
        if (dimension == 2) supplied.limits.max_source_bytes = 1;
        auto shape = fixture.target_shape;
        shape.catalog_limits = supplied.limits;
        reject(fixture.source_shape, std::cref(fixture.source_installation), shape, std::cref(supplied),
            Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED);
    }
    auto tracked_source = fixture.source_installation;
    const auto life = std::make_shared<CopyLife>();
    tracked_source.rules.at(11).evaluator = TrackedEvaluator(life, tracked_source.rules.at(11).evaluator);
    for (unsigned fault = 0; fault < 5; ++fault) {
        auto supplied = fixture.target_installation;
        Code expected = Code::ERR_WORLD_ACTION_INVALID;
        if (fault == 0) { supplied.historical.clear(); expected = Code::ERR_WORLD_RULE_NOT_FOUND; }
        if (fault == 1) supplied.historical.front().definition.evaluator = {};
        if (fault == 2) supplied.historical.push_back(supplied.historical.front());
        if (fault == 3) {
            auto conflicting = supplied.installation.rules.at(11);
            ++conflicting.source.content_fingerprint;
            supplied.historical.push_back({11, conflicting});
            expected = Code::ERR_WORLD_CHECKPOINT_VERSION;
        }
        if (fault == 4) supplied.historical.push_back({11, supplied.installation.rules.at(11)});
        const auto copies = life->copies, live = life->live;
        reject(fixture.source_shape, std::cref(tracked_source), fixture.target_shape, std::cref(supplied), expected);
        check(life->copies > copies && life->live == live,
            "source真实工厂已复制规则后target工厂失败，候选规则全部释放");
    }
    const auto* old_source = output.SourceRuntime();
    const auto* old_target = output.TargetRuntime();
    check(WorldMigrationColdRecovery::Prepare(fixture.scenario.source, fixture.target, fixture.link,
        output.PlanBytes(), *output.SourceShape(), std::cref(fixture.source_installation), *output.TargetShape(),
        std::cref(fixture.target_installation), &output) == Code::SUCCESS &&
        output.SourceRuntime() != old_source && output.TargetRuntime() != old_target,
        "成功允许同步借用旧共同输出的两形状与完整指定Plan");
}

template<class Check>
void ColdAuthority(Check check) {
    for (const auto index : {0u, 6u}) {
        RecoveryFixture fixture(rich::samples[index]);
        WorldColdRecoveredMigration output;
        check(fixture.Recover(&output) == Code::SUCCESS, "同址权限控制先取得完整冷两端");
        rich::Scenario live(rich::samples[index]);
        WorldPreparedMigration prepared;
        check(WorldMigrationExecution::Prepare(*live.owner, live.source, live.plan_bytes, live.inputs, &prepared) == Code::SUCCESS,
            "同址同完整source的原live owner持有尚可采用的封闭Prepared");
        WorldMigrationCapture capture;
        WorldForkSeed seed;
        rich::Good(live.owner->CaptureMigrationBoundary(&capture), "保存原live权限");
        rich::Good(live.owner->CaptureForkSeed(&seed), "保存原live分支seed");
        const auto before = live.owner->CaptureAdoptionBoundary();
        const migration_execution_schema2::SavedPrepared prepared_before(prepared);
        const SavedColdPair cold_before(output);
        check(output.SourceRuntime()->ExportCheckpoint() == before.checkpoint &&
            !output.SourceRuntime()->MatchesMigrationBoundary(capture), "同址同完整CP的冷source拥有不同authority");
        const auto rejected = WorldMigrationExecution::Adopt(*output.SourceRuntime(), prepared);
        check(rejected.state == WorldMigrationAdoptionState::STALE_SOURCE && rejected.error_code == Code::ERR_WORLD_STALE_REVISION &&
            cold_before.Matches(output) && prepared_before.Matches(prepared) && live.owner->MatchesAdoptionBoundary(before),
            "冷source实际拒绝尚有效的原live Prepared并保持两端及原权限");
        auto branch_address = before.checkpoint.address;
        branch_address.branch_id += 100;
        std::unique_ptr<WorldRuntime> branch;
        check(live.owner->CloneForBranch(branch_address, seed, &branch) == Code::SUCCESS, "原live seed仍可真实创建分支");
        auto* branch_before = branch.get();
        const auto branch_cp = branch->ExportCheckpoint();
        check(output.SourceRuntime()->CloneForBranch(branch_address, seed, &branch) == Code::ERR_WORLD_CHECKPOINT_VERSION &&
            branch.get() == branch_before && branch->ExportCheckpoint() == branch_cp && cold_before.Matches(output) &&
            live.owner->MatchesMigrationBoundary(capture), "冷source拒绝原seed且保持非空分支输出及原live代数");
        check(WorldMigrationExecution::Adopt(*live.owner, prepared).Applied() &&
            live.owner->ExportCheckpoint() == live.target && cold_before.Matches(output),
            "冷恢复及拒绝后原live Prepared仍可正式采用，冷两端保持");
    }
}
} // namespace worldloom::tests::migration_cold_recovery
