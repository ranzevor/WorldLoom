#pragma once

#include <worldloom/kernel/world_migration_cold_recovery.hpp>
#include "world_migration_execution_schema2_strong_fixtures.hpp"
#include "world_migration_execution_schema2_strong_exact_fixtures.hpp"
#include "world_migration_cold_recovery_files.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace worldloom::tests::migration_cold_recovery {
using namespace worldloom::kernel;
namespace rich = migration_execution_schema2_strong;
namespace exact = migration_execution_schema2_strong_exact;
using Code = ErrorCode;

inline WorldMigrationRuntimeShape RuntimeShape(const WorldCheckpoint& cp, const WorldRuntime& runtime) {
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

template<class Calls>
RuleDefinition OwnRule(RuleDefinition rule, const std::shared_ptr<Calls>& calls) {
    auto own = [&calls](auto& callback) {
        if (callback) callback = [keep = calls, original = callback](const ActionSnapshot& snapshot) {
            return original(snapshot);
        };
    };
    // 原回调借用的Calls与包装持有的Calls必须是同一个对象。
    own(rule.evaluator);
    for (auto& callback : rule.companions) own(callback);
    for (auto& callback : rule.reactions) own(callback);
    return rule;
}

template<class Calls>
void OwnInstallation(WorldRuntimeInstallation& installation, const std::shared_ptr<Calls>& calls) {
    for (auto& [id, rule] : installation.rules) {
        (void)id;
        rule = OwnRule(rule, calls);
    }
}

template<class Calls>
void OwnInstallation(WorldRuntimeCatalogInstallation& installation, const std::shared_ptr<Calls>& calls) {
    OwnInstallation(installation.installation, calls);
    for (auto& historical : installation.historical) historical.definition = OwnRule(historical.definition, calls);
}

template<class Calls>
auto Counters(const Calls& calls) {
    return std::tuple{calls.old_primary, calls.old_companion, calls.old_reaction,
        calls.new_primary, calls.new_companion, calls.new_reaction};
}

template<class Calls, class Check>
void CachedRequests(WorldRuntime& runtime, const Calls& calls, Check check) {
    const auto before = runtime.ExportCheckpoint();
    const auto counters = Counters(calls);
    check(!before.receipts.empty(), "冷实例有真实旧请求缓存");
    for (const auto& [id, cached] : before.receipts) {
        (void)id;
        const auto receipt = cached.kind == RequestKind::SUBMIT_ACTION ? runtime.SubmitAction(cached.request) :
            (cached.kind == RequestKind::START_LONG_ACTION ? runtime.StartLongAction(cached.request) :
                runtime.AdvanceLongAction(cached.request.action_id, cached.request.requested_state,
                    cached.request.at_time, cached.request.request_id));
        check(receipt == cached.receipt, "冷恢复旧请求返回原完整回执");
    }
    check(runtime.ExportCheckpoint() == before && Counters(calls) == counters,
        "缓存重放保持完整状态、时间、发行游标、预约及宿主调用数");
}

template<class Calls, class Check>
void NewDefault(WorldRuntime& runtime, const Calls& calls, Check check) {
    const auto before = runtime.ExportCheckpoint();
    const auto counts = calls;
    ActionRequest request;
    request.address = before.address;
    request.actor = request.target = {41};
    request.rule_id = 11;
    const auto receipt = runtime.SubmitAction(request);
    const auto after = runtime.ExportCheckpoint();
    check(receipt.error_code == Code::SUCCESS && receipt.state == ActionState::COMPLETED &&
        receipt.rule_source == RuleImplementationSource{"ex2-rich-rule", 2, 702} && receipt.reaction_rounds == 2 &&
        receipt.derived_event_count == 6 && receipt.relation_effect_count == 4,
        "冷目标新请求使用真实v2严格组合及两轮反应预算");
    check(calls.new_primary == counts.new_primary + 1 && calls.new_companion == counts.new_companion + 1 &&
        calls.new_reaction == counts.new_reaction + 3 && calls.old_primary == counts.old_primary &&
        calls.old_companion == counts.old_companion && calls.old_reaction == counts.old_reaction,
        "新默认主、伴随和反应调用完整且未执行旧v1");
    check(rich::Value(after, 2) == 150 && rich::Value(after, 4) == 20 && rich::Value(after, 5) == 2 &&
        after.active_actions == before.active_actions && after.receipts == before.receipts,
        "新默认新增字段净效果正确并保持旧活动和缓存");
    for (const auto& [field, value] : before.entities.at({41}).fields)
        if (field != 2 && field != 4 && field != 5)
            check(after.entities.at({41}).fields.at(field) == value, "新默认保持旧字段与实际预约资源");
    check(receipt.relation_contributions == std::vector<RelationContribution>{
        {RelationEvaluatorRole::PRIMARY, 0, 0, 0, 1}, {RelationEvaluatorRole::COMPANION, 0, 0, 1, 1},
        {RelationEvaluatorRole::REACTION, 0, 1, 2, 1}, {RelationEvaluatorRole::REACTION, 0, 2, 3, 1}} &&
        WorldRuntime::CheckCheckpoint(after) == Code::SUCCESS,
        "冷目标关系贡献覆盖全部效果且完整新边界语义有效");
}

template<class Scenario, class Sample, class SourceFactory, class TargetFactory, class NewFactory, class Read, class Check>
void OwnedCase(const Sample& sample, bool catalog, bool journal, SourceFactory source_factory,
    TargetFactory target_factory, NewFactory new_factory, Read read, Check check) {
    using Calls = std::remove_cvref_t<decltype(std::declval<Scenario>().rules)>;
    std::weak_ptr<Calls> weak;
    std::array<WorldColdRecoveredMigration, 4> recovered;
    WorldCheckpoint source_cp, target_cp;
    std::vector<WorldMigrationActiveProbeResult> expected;
    std::vector<std::vector<std::vector<u8>>> expected_bytes;
    {
        auto calls = std::make_shared<Calls>();
        weak = calls;
        Scenario scenario(sample);
        source_cp = scenario.owner->ExportCheckpoint();
        auto source_installation = source_factory(source_cp, *calls);
        OwnInstallation(source_installation, calls);
        WorldRuntimeCatalogInstallation enabled;
        if constexpr (std::is_same_v<decltype(source_installation), WorldRuntimeInstallation>) {
            if (catalog) {
                enabled.installation = source_installation;
                enabled.limits = {37, 113, 8192};
                check(WorldRuntime::CreateFromCheckpointWithCatalog(source_cp, enabled, &scenario.owner) == Code::SUCCESS,
                    "共享资源的DEFAULT源正式启用目录");
            } else check(WorldRuntime::CreateFromCheckpoint(source_cp, source_installation, &scenario.owner) == Code::SUCCESS,
                "共享资源的DEFAULT源保持普通安装");
        } else check(WorldRuntime::CreateFromCheckpointWithCatalog(source_cp, source_installation, &scenario.owner) == Code::SUCCESS,
            "共享资源的EXACT源保留v2默认与v1历史");
        const auto source_shape = RuntimeShape(source_cp, *scenario.owner);
        WorldMigrationInstallationView source_view = std::cref(source_installation);
        if constexpr (std::is_same_v<decltype(source_installation), WorldRuntimeInstallation>)
            if (catalog) source_view = std::cref(enabled);
        auto source_bytes = scenario.source_raw;
        if (journal) {
            source_bytes.clear();
            check(WorldEventJournal::Save(*scenario.owner, &source_bytes).error_code == Code::SUCCESS &&
                WorldMigrationSourceCapture::CaptureJournal(source_bytes, &scenario.source) == Code::SUCCESS,
                "共享资源场景从正式源保存WLJ原段");
        }
        if constexpr (std::is_same_v<decltype(source_installation), WorldRuntimeInstallation>)
            scenario.inputs.defaults.front().selection = WorldMigrationNewRuleSelection{OwnRule(new_factory(*calls), calls)};
        const auto& descriptor = *scenario.source.Describe();
        scenario.plan.source_bytes = {descriptor.checkpoint_bytes, descriptor.complete_prefix_bytes,
            descriptor.actual_bytes, descriptor.checkpoint_sha256, descriptor.complete_prefix_sha256, descriptor.actual_sha256};
        scenario.plan.manual_items.clear();
        scenario.inputs.registrations.clear();
        scenario.inputs.decisions.clear();
        scenario.AddDecision();
        scenario.BindExecutors();
        WorldPreparedMigration prepared;
        check(WorldMigrationExecution::Prepare(*scenario.owner, scenario.source, scenario.plan_bytes,
            scenario.inputs, &prepared) == Code::SUCCESS && WorldMigrationExecution::Adopt(*scenario.owner, prepared).Applied(),
            "拥有同一Calls的真实规则通过完整Plan2准备及采用");
        target_cp = scenario.target;
        const auto target_shape = RuntimeShape(target_cp, *scenario.owner);
        auto target_installation = target_factory(target_cp, *calls);
        target_installation.limits = *target_shape.catalog_limits;
        OwnInstallation(target_installation, calls);
        std::vector<u8> bytes;
        WorldMigrationSource target;
        WorldMigrationLink link;
        check(WorldEventJournal::Save(*scenario.owner, &bytes).error_code == Code::SUCCESS &&
            WorldMigrationSourceCapture::CaptureJournal(bytes, &target) == Code::SUCCESS &&
            WorldMigrationLinkBuilder::Build(scenario.source, target, scenario.plan, &link) == Code::SUCCESS,
            "实际首帧与重绑计划生成完整迁移关联");
        const auto directory = std::filesystem::current_path() / ("cold2-owned-files-" + std::string(sample.name) + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        check(std::filesystem::create_directory(directory), "输入寿命场景使用新的实际文件目录");
        files::MigrationFileRequest request;
        request.source_kind = scenario.source.Describe()->kind;
        request.source = directory / "source.raw";
        request.target = directory / "target.wlj";
        request.link = directory / "link.wlm";
        request.plan = directory / "plan.raw";
        std::vector<u8> link_bytes;
        check(WorldMigrationLinkCodec::Encode(link, &link_bytes) == Code::SUCCESS, "输入寿命场景编码真实WLM");
        WriteClosed(request.source, source_bytes, check);
        WriteClosed(request.target, bytes, check);
        WriteClosed(request.link, link_bytes, check);
        WriteClosed(request.plan, scenario.plan_bytes, check);
        for (auto& output : recovered) {
            files::MigrationRecoveredFiles from_files;
            check(files::MigrationFileHost::Recover(request, source_shape, source_view, target_shape,
                std::cref(target_installation), &from_files) == Code::SUCCESS, "每条业务路径通过正式文件宿主取得独立冷恢复实例");
            output.Swap(*from_files.Recovery());
        }
        for (const auto& query : scenario.plan.queries) {
            const auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject);
            if (!active) continue;
            expected.push_back(active->expected);
            std::vector<std::vector<u8>> steps;
            for (std::size_t index = 0; index < active->expected.steps.size(); ++index)
                steps.push_back(read(std::string(sample.name) + "/scenario-" +
                    std::to_string(static_cast<unsigned>(active->expected.scenario)) + "-step-" +
                    std::to_string(index + 1) + ".wlc"));
            expected_bytes.push_back(steps);
        }
    }
    check(!weak.expired() && expected.size() == 3,
        "安装、live owner、Prepared、读取与关联输入销毁后仅冷实例持有规则资源");
    {
        const auto calls = weak.lock();
        for (auto& output : recovered) {
            check(output.SourceRuntime()->ExportCheckpoint() == source_cp &&
                output.TargetRuntime()->ExportCheckpoint() == target_cp, "输入销毁后完整两端仍保持独立原边界");
            CachedRequests(*output.SourceRuntime(), *calls, check);
            CachedRequests(*output.TargetRuntime(), *calls, check);
        }
        for (std::size_t scene = 0; scene < expected.size(); ++scene) {
            auto& target = *recovered[scene].TargetRuntime();
            const auto before = *calls;
            const auto& probe = expected[scene];
            for (std::size_t index = 0; index < probe.steps.size(); ++index) {
                const auto& step = probe.steps[index];
                const auto receipt = target.AdvanceLongAction(1, step.requested_state, step.requested_time, 0);
                const auto fixed = rich::Decode(expected_bytes[scene][index]);
                std::vector<u8> actual;
                check(WorldCheckpointCodec::Encode(target.ExportCheckpoint(), &actual) == Code::SUCCESS &&
                    receipt == step.receipt && target.ExportCheckpoint() == fixed && actual == expected_bytes[scene][index],
                    "输入销毁后旧v1三场景每步完整回执、CP和原字节等于独立固定事实");
            }
            check(calls->old_primary == before.old_primary + probe.steps.size() &&
                calls->old_companion == before.old_companion + probe.steps.size() &&
                calls->old_reaction == before.old_reaction + 2 * probe.steps.size() &&
                calls->new_primary == before.new_primary && calls->new_companion == before.new_companion &&
                calls->new_reaction == before.new_reaction, "旧v1续行完成取消保持真实旧组合及调用数");
        }
        NewDefault(*recovered.back().TargetRuntime(), *calls, check);
        auto& source = *recovered.back().SourceRuntime();
        const auto before = *calls;
        const auto receipt = source.AdvanceLongAction(1, ActionState::CANCELLED, std::nullopt, 0);
        const auto after = source.ExportCheckpoint();
        check(receipt.error_code == Code::SUCCESS && receipt.state == ActionState::CANCELLED &&
            receipt.rule_source == RuleImplementationSource{"ex2-rich-rule", 1, 701} &&
            calls->old_primary == before.old_primary + 1 && calls->old_companion == before.old_companion + 1 &&
            calls->old_reaction == before.old_reaction + 2 && calls->new_primary == before.new_primary &&
            source_cp.active_actions.at(1).reservations == std::vector<StateMutation>{
                {{41}, 0, MutationOp::ADD, PropertyValue(i64{-3})}} &&
            rich::Value(after, 0) == rich::Value(source_cp, 0) + 3 &&
            rich::Value(after, 1) == rich::Value(source_cp, 1) + 7 && after.active_actions.empty() &&
            WorldRuntime::CheckCheckpoint(after) == Code::SUCCESS,
            "冷source按确切旧v1取消并归还原预约资源");
    }
    for (auto& output : recovered) {
        WorldColdRecoveredMigration empty;
        output.Swap(empty);
    }
    check(weak.expired(), "最后冷实例销毁时释放同一规则资源");
}

template<class Check>
unsigned CompleteOwnedBehavior(Check check) {
    unsigned cases = 0;
    for (const auto& sample : rich::samples) if (!sample.removed)
        for (const bool catalog : {false, true}) for (const bool journal : {false, true}) {
            OwnedCase<rich::Scenario>(sample, catalog, journal, rich::SourceInstall, rich::TargetInstall,
                rich::New, rich::Read, check);
            ++cases;
        }
    for (const auto& sample : exact::samples) if (!sample.removed)
        for (const bool journal : {false, true}) {
            OwnedCase<exact::Scenario>(sample, true, journal, exact::TargetInstall, exact::TargetInstall,
                exact::New, exact::Read, check);
            ++cases;
        }
    check(cases == 36, "完整36种安装和来源组合均完成独立业务与输入寿命核验");
    return cases;
}
} // namespace worldloom::tests::migration_cold_recovery
