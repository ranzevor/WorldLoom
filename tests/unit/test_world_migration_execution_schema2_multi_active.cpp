#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_fixtures.hpp"
#include "../support/world_migration_execution_schema2_multi_active_fixtures.hpp"
#include "../support/world_migration_execution_schema2_multi_active_fixed.hpp"
#include "../support/world_migration_execution_schema2_multi_active_budget_fixed.hpp"

#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>

using namespace worldloom::kernel;
namespace ex2 = worldloom::tests::migration_execution_schema2_multi_active;
namespace original = worldloom::tests::migration_execution_schema2;
namespace fixed = worldloom::tests::world_migration_execution_schema2_multi_active_fixed;
namespace table = worldloom::tests::world_migration_execution_schema2_multi_active_budget_fixed;
std::string stage = "initial";
u64 checks = 0, runs = 0;
void Require(bool value, const char* why) {
    ++checks;
    if (!value) throw std::runtime_error(std::string(stage) + ": " + why);
}
void ValidateBytes(std::span<const u8> bytes) {
    WorldCheckpoint cp;
    Require(WorldCheckpointCodec::Decode(bytes, &cp) == ErrorCode::SUCCESS, "独立完整CP解码");
    Require(WorldRuntime::CheckCheckpoint(cp) == ErrorCode::SUCCESS, "独立完整CP合法");
    std::vector<u8> encoded;
    Require(WorldCheckpointCodec::Encode(cp, &encoded) == ErrorCode::SUCCESS &&
        original::EqualBytes(bytes, encoded), "独立完整原字节往返");
}
void Run(unsigned index, const WorldMigrationExecutionOptions& options, bool success,
    u64 expected_typed, u64 expected_old, const char* label) {
    stage = label; ++runs;
    ex2::Scenario s(fixed::samples[index]);
    // 非空旧凭证的外部callable资源覆盖本次失败或成功检查的生命周期。
    original::Scenario sentinel(original::golden::samples[0]);
    WorldPreparedMigration p;
    Require(WorldMigrationExecution::Prepare(*sentinel.owner, sentinel.source, sentinel.plan_bytes,
        sentinel.inputs, &p) == ErrorCode::SUCCESS, "建立真实非空旧Prepared");
    ex2::SavedPrepared previous(p);
    ex2::SavedSource source(s.source);
    WorldMigrationCapture boundary;
    Require(s.owner->CaptureMigrationBoundary(&boundary) == ErrorCode::SUCCESS &&
        boundary.RuleEntryCount() == (index == 0 ? 2u : 3u), "两活动确切复用同一旧规则捕获条目");
    const auto before_dispatch = s.owner->GetDispatchPolicy();
    const auto code = WorldMigrationExecution::Prepare(*s.owner, s.source, s.plan_bytes, s.inputs, &p, nullptr, options);
    const auto expected = success ? ErrorCode::SUCCESS : ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED;
    if (code != expected) std::fprintf(stderr, "sample=%u label=%s code=%u expected=%u entries=%llu bytes=%llu\n",
        index, label, static_cast<unsigned>(code), static_cast<unsigned>(expected),
        static_cast<unsigned long long>(options.max_result_entries), static_cast<unsigned long long>(options.max_typed_result_bytes));
    Require(code == expected, "实际Prepare共同额度得到准确成功或容量错误");
    Require(s.calls.typed_query == expected_typed && s.calls.old_rule == expected_old && s.calls.new_rule == 0,
        "失败发生在独立计量指定的实际payload及活动，旧缓存未执行任何规则");
    Require(s.owner->MatchesMigrationBoundary(boundary) && s.owner->GetDispatchPolicy() == before_dispatch && source.Matches(s.source),
        "共同额度保护完整owner、实际安装捕获及来源所有视图");
    if (!success) Require(previous.Matches(p), "额度失败保护非空旧Prepared全部地址和内容");
    else {
        Require(p.HasValue() && *p.SourceCheckpoint() == *s.source.Checkpoint() && *p.TargetCheckpoint() == s.target &&
            original::EqualBytes(p.PlanBytes(), s.plan_bytes), "恰限完整交付未推进候选和当前全部Plan原文");
        Require(p.Report()->replayed_source_requests == 3 && p.Report()->replayed_target_requests == 3 &&
            p.Report()->source_restored && p.Report()->target_restored, "两端真实恢复复用全部三条旧cache且不重新评估");
        u64 probes = 0;
        for (const auto& row : p.Report()->typed_queries)
            if (std::holds_alternative<WorldMigrationActiveProbeResult>(row.result.value)) ++probes;
        Require(probes == 6 && p.Report()->typed_queries.size() == 15 && s.target.active_actions.size() == 2,
            "两个活动各三独立真实场景，累计八步且候选仍保留两个原活动");
    }
    std::printf("sample=%u label=%s entries=%llu bytes=%llu code=%u actual_typed=%llu actual_v1=%llu actual_v2=%llu old_prepared_preserved=%u status=passed\n",
        index, label, static_cast<unsigned long long>(options.max_result_entries),
        static_cast<unsigned long long>(options.max_typed_result_bytes), static_cast<unsigned>(code),
        static_cast<unsigned long long>(s.calls.typed_query), static_cast<unsigned long long>(s.calls.old_rule),
        static_cast<unsigned long long>(s.calls.new_rule), !success);
}
u64 source_checks = 0;
void SourceRequire(bool value, const char* reason) {
    ++source_checks;
    if (!value) throw std::runtime_error(reason);
}
void ReproduceSources() {
        for (unsigned index = 0; index < 2; ++index) {
            const auto bytes = worldloom::tests::ex2_nonempty_fixed::samples[index].source;
            WorldCheckpoint initial;
            SourceRequire(WorldCheckpointCodec::Decode(bytes, &initial) == ErrorCode::SUCCESS, "原固定源完整解码");
            ex2::Calls calls;
            WorldRuntimeCatalogInstallation install;
            install.installation = {initial.address, initial.time_domain, initial.definition_version,
                initial.time_domain_version, initial.profile, initial.relations.Get()->options,
                {{11, ex2::Rule(1, &calls)}, {12, ex2::SeedRule()}}};
            install.dispatch.value = index == 0 ? WorldActionDispatchPolicy::DEFAULT_MATCH : WorldActionDispatchPolicy::EXACT_ACTION;
            if (index == 1) install.historical = {{11, ex2::Rule(2, &calls)}};
            std::unique_ptr<WorldRuntime> runtime;
            const auto factory = index == 0 ? WorldRuntime::CreateFromCheckpoint(initial, install.installation, &runtime) :
                WorldRuntime::CreateFromCheckpointWithCatalog(initial, install, &runtime);
            SourceRequire(factory == ErrorCode::SUCCESS && runtime->ExportCheckpoint() == initial, "正式冷工厂恢复完整源");
            ActionRequest request; request.address = initial.address; request.actor = {41}; request.target = {41};
            request.rule_id = 11; request.request_id = 103; request.parameters = std::string("s\0\xff", 3);
            const auto receipt = runtime->StartLongAction(request);
            SourceRequire(receipt.error_code == ErrorCode::SUCCESS && receipt.action_id == 3 &&
                receipt.state == ActionState::PREPARED && calls.old_rule == 1 && calls.new_rule == 0,
                "正式旧v1成功启动第二真实活动");
            const auto source = runtime->ExportCheckpoint();
            SourceRequire(source.active_actions.size() == 2 && source.relations.Get()->facts.size() == 2 &&
                source.active_actions.at(1).rule_source == source.active_actions.at(3).rule_source &&
                source.active_actions.at(1).reservations.size() == 1 && source.active_actions.at(3).reservations.empty(),
                "两真实活动共享确切旧来源且分别保留预约");
            SourceRequire(runtime->StartLongAction(request) == receipt && runtime->ExportCheckpoint() == source && calls.old_rule == 1,
                "真实启动缓存不再次运行或改变完整源");
            WorldMigrationCapture capture;
            SourceRequire(runtime->CaptureMigrationBoundary(&capture) == ErrorCode::SUCCESS &&
                capture.RuleEntryCount() == (index == 0 ? 2u : 3u), "真实捕获目录条目与模式一致");
            std::vector<u8> output;
            SourceRequire(WorldCheckpointCodec::Encode(source, &output) == ErrorCode::SUCCESS, "实际源检查点完整编码");
            SourceRequire(original::EqualBytes(output, fixed::samples[index].source),
                "正式factory/Start完整源字节与独立固定期望相等");
            std::printf("sample=%u factory=0 start=0 active=2 facts=2 old_calls=1 new_calls=0 cache=3 capture=%zu original_reservation=1 second_reservation=0 status=passed\n",
                index, static_cast<std::size_t>(capture.RuleEntryCount()));
        }
    std::printf("multi_active_source_reproduction checks=%llu status=passed\n", static_cast<unsigned long long>(source_checks));
}

int main() {
    try {
        ReproduceSources();
        for (unsigned index = 0; index < 2; ++index) {
            stage = "independent-complete-byte-model";
            ValidateBytes(fixed::samples[index].source); ValidateBytes(fixed::samples[index].target);
            for (const auto after : fixed::samples[index].after) ValidateBytes(after);
            const auto& budget = table::samples[index];
            WorldMigrationExecutionOptions options;
            options.max_result_entries = budget.entries; options.max_typed_result_bytes = budget.bytes;
            Run(index, options, true, 15, 8, "all-values-exact");
            --options.max_result_entries;
            Run(index, options, false, 15, 7, "second-active-final-entry-one-short");
            ++options.max_result_entries; --options.max_typed_result_bytes;
            Run(index, options, false, 15, 7, "second-active-final-byte-one-short");
            u64 prefix_bytes = 0, prefix_entries = 0, old_calls = 0;
            for (std::size_t row_index = 0; row_index + 1 < budget.values.size(); ++row_index) {
                const auto& row = budget.values[row_index];
                prefix_bytes += row.bytes; prefix_entries += row.entries;
                const auto prior_old = old_calls; old_calls += row.steps;
                const auto label = std::string("payload-tag-") + std::to_string(row.tag) + "-row-" + std::to_string(row_index);
                options = {};
                options.max_typed_result_bytes = prefix_bytes;
                Run(index, options, false, row_index + 2, old_calls, (label + "-byte-exact-admitted-next-refused").c_str());
                --options.max_typed_result_bytes;
                Run(index, options, false, row_index + 1, prior_old, (label + "-byte-one-short-current-refused").c_str());
                if (row.entries != 0) {
                    options = {};
                    options.max_result_entries = budget.base + prefix_entries;
                    auto next = row_index + 1;
                    while (next < budget.values.size() && budget.values[next].entries == 0) ++next;
                    Require(next < budget.values.size(), "当前嵌套值后仍有未支付真实值");
                    Run(index, options, false, next + 1, old_calls, (label + "-entry-exact-admitted-next-refused").c_str());
                    --options.max_result_entries;
                    Run(index, options, false, row_index + 1, prior_old, (label + "-entry-one-short-current-refused").c_str());
                }
            }
        }
        std::printf("multi_active_shared_budget models=2 runs=%llu checks=%llu status=passed\n",
            static_cast<unsigned long long>(runs), static_cast<unsigned long long>(checks));
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL stage=%s checks=%llu reason=%s\n", stage.c_str(),
            static_cast<unsigned long long>(checks), error.what());
        return 1;
    }
}
