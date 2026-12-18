#include <worldloom/kernel/world_migration_cold_recovery.hpp>
#include "../support/world_migration_execution_schema2_strong_fixtures.hpp"
#include "../support/world_migration_execution_schema2_strong_exact_fixtures.hpp"
#include "../support/world_migration_cold_recovery_behavior.hpp"
#include "../support/world_migration_cold_recovery_files.hpp"
#include "../support/world_migration_cold_recovery_failures.hpp"
#include "../support/world_migration_cold_recovery_streams.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace worldloom::kernel;
namespace rich = worldloom::tests::migration_execution_schema2_strong;
namespace exact = worldloom::tests::migration_execution_schema2_strong_exact;
using Code = ErrorCode;

namespace {
unsigned checks = 0;
unsigned matrix_cases = 0;

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) throw std::runtime_error(reason);
}

WorldMigrationRuntimeShape Shape(const WorldCheckpoint& cp, const WorldRuntime& runtime) {
    WorldMigrationRuntimeShape result;
    result.address = cp.address;
    result.profile = cp.profile;
    result.time_domain = cp.time_domain;
    result.definition_version = cp.definition_version;
    result.time_domain_version = cp.time_domain_version;
    result.relations = cp.relations.Get()->options;
    result.dispatch = runtime.GetDispatchPolicy();
    result.catalog_limits = runtime.GetCatalogLimits();
    return result;
}

void RichPairAndFailure() {
    rich::Scenario scenario(rich::samples[0]);
    const auto source_cp = scenario.owner->ExportCheckpoint();
    const auto source_shape = Shape(source_cp, *scenario.owner);
    const auto source_installation = rich::SourceInstall(source_cp, scenario.rules);
    WorldMigrationCapture original_capture;
    Require(scenario.owner->CaptureMigrationBoundary(&original_capture) == Code::SUCCESS,
        "真实迁移前捕获保持独立权限");
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes,
        scenario.inputs, &prepared) == Code::SUCCESS &&
        WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(), "复杂非空样本真实准备及采用");
    Require(scenario.owner->ExportCheckpoint() == scenario.target, "实际采用等于独立完整目标");
    const auto target_shape = Shape(scenario.target, *scenario.owner);
    const auto target_installation = rich::TargetInstall(scenario.target, scenario.rules);
    std::vector<worldloom::core::u8> journal;
    Require(WorldEventJournal::Save(*scenario.owner, &journal).error_code == Code::SUCCESS,
        "正式保存实际采用后的目标首帧");
    WorldMigrationSource target;
    Require(WorldMigrationSourceCapture::CaptureJournal(journal, &target) == Code::SUCCESS,
        "实际目标日志捕获成功");
    WorldMigrationLink link;
    Require(WorldMigrationLinkBuilder::Build(scenario.source, target, scenario.plan, &link) == Code::SUCCESS,
        "实际两端与指定完整计划绑定成功");
    WorldColdRecoveredMigration output;
    auto recover = [&](const auto& supplied_target, std::span<const worldloom::core::u8> plan_bytes) {
        return WorldMigrationColdRecovery::Prepare(scenario.source, target, link, plan_bytes,
            source_shape, std::cref(source_installation), target_shape, std::cref(supplied_target), &output);
    };
    Require(recover(target_installation, scenario.plan_bytes) == Code::SUCCESS && output.HasValue(),
        "两侧真实工厂全部成功后共同交付");
    Require(output.SourceRuntime()->ExportCheckpoint() == source_cp &&
        output.TargetRuntime()->ExportCheckpoint() == scenario.target, "冷两端完整状态保持");
    Require(!output.SourceRuntime()->MatchesMigrationBoundary(original_capture) &&
        !WorldMigrationExecution::Adopt(*output.SourceRuntime(), prepared).Applied(),
        "同址冷新实例不能继承旧采用权限");
    Require(*output.SourceDescriptor() == *scenario.source.Describe() &&
        *output.TargetDescriptor() == *target.Describe() && *output.Link() == *link.Describe() &&
        *output.SourceShape() == source_shape && *output.TargetShape() == target_shape &&
        std::equal(output.PlanBytes().begin(), output.PlanBytes().end(),
            scenario.plan_bytes.begin(), scenario.plan_bytes.end()), "共同输出持有真实描述、完整形状、关联及原块");
    auto* old_source = output.SourceRuntime();
    auto* old_target = output.TargetRuntime();
    const auto old_link = *output.Link();
    auto wrong_default = target_installation;
    wrong_default.installation.rules[11] = rich::Old(scenario.rules);
    wrong_default.historical.clear();
    std::unique_ptr<WorldRuntime> individually_valid;
    Require(WorldRuntime::CreateFromCheckpointWithCatalog(scenario.target, wrong_default, &individually_valid) == Code::SUCCESS &&
        individually_valid->ExportCheckpoint() == scenario.target,
        "错误目标默认仍可独立恢复全部旧活动与完整CP");
    const auto wrong_default_code = recover(wrong_default, scenario.plan_bytes);
    if (wrong_default_code != Code::ERR_WORLD_CHECKPOINT_VERSION)
        std::fprintf(stderr, "cold2_wrong_default actual_code=%u source_replaced=%u target_replaced=%u\n",
            static_cast<unsigned>(wrong_default_code), output.SourceRuntime() != old_source,
            output.TargetRuntime() != old_target);
    Require(wrong_default_code == Code::ERR_WORLD_CHECKPOINT_VERSION &&
        output.SourceRuntime() == old_source && output.TargetRuntime() == old_target && *output.Link() == old_link,
        "冷目标实际默认必须符合Plan2指定新默认并保护旧共同输出");
    auto bad = target_installation;
    ++bad.limits.max_entries;
    Require(recover(bad, scenario.plan_bytes) == Code::ERR_WORLD_CHECKPOINT_VERSION,
        "充分但不同的实际目录额度在构造前拒绝");
    Require(output.SourceRuntime() == old_source && output.TargetRuntime() == old_target &&
        output.SourceRuntime()->ExportCheckpoint() == source_cp &&
        output.TargetRuntime()->ExportCheckpoint() == scenario.target && *output.Link() == old_link,
        "拒绝保持非空两实例身份、状态和拥有描述");
    auto altered_plan = scenario.plan_bytes;
    altered_plan.back() ^= 1;
    Require(recover(target_installation, altered_plan) == Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH &&
        output.SourceRuntime() == old_source && output.TargetRuntime() == old_target,
        "指定原块不同保护整个旧输出");
    Require(recover(target_installation, output.PlanBytes()) == Code::SUCCESS &&
        output.SourceRuntime() != old_source && output.TargetRuntime() != old_target,
        "修正后使用旧原块借用立即重试并共同交付新对");
}

template<class Scenario, class TargetFactory>
void MatrixCase(Scenario& scenario, const WorldMigrationInstallationView& source_installation,
    bool journal_source, TargetFactory make_target) {
    const auto source_cp = scenario.owner->ExportCheckpoint();
    const auto source_shape = Shape(source_cp, *scenario.owner);
    auto source_bytes = scenario.source_raw;
    if (journal_source) {
        source_bytes.clear();
        Require(WorldEventJournal::Save(*scenario.owner, &source_bytes).error_code == Code::SUCCESS,
            "WLJ来源从实际源运行实例正式发布");
        WorldMigrationSource captured;
        Require(WorldMigrationSourceCapture::CaptureJournal(source_bytes, &captured) == Code::SUCCESS,
            "WLJ来源捕获真实原段");
        scenario.source.Swap(captured);
    }
    const auto& descriptor = *scenario.source.Describe();
    scenario.plan.source_bytes = {descriptor.checkpoint_bytes, descriptor.complete_prefix_bytes,
        descriptor.actual_bytes, descriptor.checkpoint_sha256, descriptor.complete_prefix_sha256, descriptor.actual_sha256};
    scenario.plan.manual_items.clear();
    scenario.inputs.registrations.clear();
    scenario.inputs.decisions.clear();
    scenario.AddDecision();
    scenario.BindExecutors();
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes,
        scenario.inputs, &prepared) == Code::SUCCESS && WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(),
        "来源模式重绑完整Plan和决定后真实准备采用");
    Require(scenario.owner->ExportCheckpoint() == scenario.target, "矩阵采用保持独立目标完整边界");
    std::vector<worldloom::core::u8> target_log;
    Require(WorldEventJournal::Save(*scenario.owner, &target_log).error_code == Code::SUCCESS,
        "矩阵实际目标首帧正式发布");
    for (unsigned step = 1; step <= 2; ++step) {
        Require(scenario.owner->AdvanceTime(scenario.target.time + step) == Code::SUCCESS &&
            WorldEventJournal::Save(*scenario.owner, &target_log).error_code == Code::SUCCESS,
            "目标在原声明下实际推进并发布两次后缀");
    }
    const auto last = scenario.owner->ExportCheckpoint();
    const auto target_shape = Shape(last, *scenario.owner);
    auto target_installation = make_target(last, scenario.rules);
    Require(target_shape.catalog_limits.has_value(), "目标实际安装启用目录");
    target_installation.limits = *target_shape.catalog_limits;
    WorldMigrationSource target;
    Require(WorldMigrationSourceCapture::CaptureJournal(target_log, &target) == Code::SUCCESS &&
        target.Describe()->journal->complete_frames == 3 && *target.Checkpoint() == last && last != scenario.target,
        "真实三帧段末完整CP与迁移首边界分别保存");
    WorldMigrationLink link;
    Require(WorldMigrationLinkBuilder::Build(scenario.source, target, scenario.plan, &link) == Code::SUCCESS,
        "真实后缀保持首帧迁移关联");
    WorldColdRecoveredMigration output;
    Require(WorldMigrationColdRecovery::Prepare(scenario.source, target, link, scenario.plan_bytes,
        source_shape, source_installation, target_shape, std::cref(target_installation), &output) == Code::SUCCESS,
        "三种源安装和两种原档来源实际成对恢复");
    Require(output.SourceRuntime()->ExportCheckpoint() == source_cp && output.TargetRuntime()->ExportCheckpoint() == last,
        "矩阵冷实例逐字段等于各自末完整边界");
    Require(output.SourceRuntime()->GetCatalogLimits() == source_shape.catalog_limits &&
        output.SourceRuntime()->GetDispatchPolicy() == source_shape.dispatch &&
        output.TargetRuntime()->GetCatalogLimits() == target_shape.catalog_limits &&
        output.TargetRuntime()->GetDispatchPolicy() == target_shape.dispatch,
        "两侧原安装种类、实际额度和分派分别恢复");
    Require(*output.SourceDescriptor() == descriptor && *output.TargetDescriptor() == *target.Describe() &&
        *output.Link() == *link.Describe() && *output.SourceShape() == source_shape && *output.TargetShape() == target_shape,
        "矩阵完整拥有描述与首末关联分别保留");
    worldloom::tests::migration_cold_recovery::FileRoundTrip(scenario.source, target, link, scenario.plan_bytes,
        source_shape, source_installation, target_shape, std::cref(target_installation),
        source_bytes, target_log, matrix_cases, Require);
    ++matrix_cases;
}

void CompleteMemoryMatrix() {
    for (const auto& sample : rich::samples) {
        if (sample.removed) continue;
        for (const bool catalog : {false, true}) {
            for (const bool journal : {false, true}) {
                rich::Scenario scenario(sample);
                const auto source_cp = scenario.owner->ExportCheckpoint();
                const auto ordinary = rich::SourceInstall(source_cp, scenario.rules);
                WorldRuntimeCatalogInstallation supplied;
                supplied.installation = ordinary;
                supplied.limits = {37, 113, 8192};
                if (catalog) {
                    std::unique_ptr<WorldRuntime> enabled;
                    Require(WorldRuntime::CreateFromCheckpointWithCatalog(source_cp, supplied, &enabled) == Code::SUCCESS,
                        "DEFAULT源通过正式工厂启用真实目录");
                    scenario.owner.swap(enabled);
                }
                const WorldMigrationInstallationView source = catalog ? WorldMigrationInstallationView(std::cref(supplied)) :
                    WorldMigrationInstallationView(std::cref(ordinary));
                MatrixCase(scenario, source, journal, rich::TargetInstall);
            }
        }
    }
    for (const auto& sample : exact::samples) {
        if (sample.removed) continue;
        for (const bool journal : {false, true}) {
            exact::Scenario scenario(sample);
            const auto supplied = exact::TargetInstall(scenario.owner->ExportCheckpoint(), scenario.rules);
            MatrixCase(scenario, std::cref(supplied), journal, exact::TargetInstall);
        }
    }
    Require(matrix_cases == 36, "root/fork乘三安装形状乘三活动状态乘两来源共36个非空场景");
}
}

static_assert(!std::is_copy_constructible_v<WorldColdRecoveredMigration>);
static_assert(noexcept(std::declval<WorldColdRecoveredMigration&>().Swap(
    std::declval<WorldColdRecoveredMigration&>())));

int main() {
    try {
        RichPairAndFailure();
        CompleteMemoryMatrix();
        const auto behavior_cases = worldloom::tests::migration_cold_recovery::CompleteOwnedBehavior(Require);
        worldloom::tests::migration_cold_recovery::InstallationFailures(Require);
        worldloom::tests::migration_cold_recovery::ColdAuthority(Require);
        worldloom::tests::migration_cold_recovery::RawStreamFailures(Require);
        worldloom::tests::migration_cold_recovery::AllPositionTruncation(Require);
        worldloom::tests::migration_cold_recovery::FileBindingFailures(Require);
        std::printf("world_migration_cold_recovery memory_matrix_cases=%u behavior_cases=%u checks=%u status=passed\n",
            matrix_cases, behavior_cases, checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "world_migration_cold_recovery checks=%u failure=%s\n", checks, error.what());
        return 1;
    }
}
