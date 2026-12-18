#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_fixtures.hpp"
#include "../support/world_migration_execution_schema2_strong_fixtures.hpp"
#include "../support/world_migration_execution_schema2_strong_exact_fixtures.hpp"

#include <algorithm>
#include <vector>

#include <cstdio>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using namespace worldloom::kernel;
namespace ex2 = worldloom::tests::migration_execution_schema2;
unsigned checks = 0;
unsigned failures = 0;

void Require(bool value, const char* reason) {
    ++checks;
    if (!value) throw std::runtime_error(reason);
}

void ExpectedSuccess(unsigned model, const char* operation, ErrorCode actual) {
    ++checks;
    if (actual != ErrorCode::SUCCESS) {
        ++failures;
        std::fprintf(stderr, "FAIL seed2 model=%u operation=%s expected=%u actual=%u\n", model, operation,
            static_cast<unsigned>(ErrorCode::SUCCESS), static_cast<unsigned>(actual));
    }
}

void Reproduce(unsigned model) {
    ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[model]);
    auto& owner = *scenario.owner;
    const auto original = owner.ExportCheckpoint();
    Require(original.entities.size() == 1 && original.active_actions.size() == 1 &&
        original.receipts.size() == 2 && original.relations.Get()->facts.size() == 1,
        "完整非空旧边界包含实体、活动、缓存和关系事实");
    Require(original.address.branch_id < std::numeric_limits<u64>::max() - 102, "子地址加法不回绕");
    const WorldAddress child{original.address.world_id, original.address.branch_id + 100};
    const WorldAddress prior_child{original.address.world_id, original.address.branch_id + 101};
    WorldForkSeed seed;
    Require(owner.CaptureForkSeed(&seed) == ErrorCode::SUCCESS && seed.IsPresent() &&
        *seed.View() == original, "正式入口捕获同authority完整旧seed");
    const auto* seed_view = seed.View();
    std::unique_ptr<WorldRuntime> control;
    Require(owner.CloneForBranch(child, seed, &control) == ErrorCode::SUCCESS && control,
        "未升级完整旧seed可在有效子地址真实分叉");
    const auto expected = control->ExportCheckpoint();
    Require(expected.address == child && expected.relations.Get()->options == original.relations.Get()->options &&
        WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS,
        "成功对照使用seed原配置且完整分支检查点合法");
    std::unique_ptr<WorldRuntime> output;
    Require(owner.CloneForBranch(prior_child, seed, &output) == ErrorCode::SUCCESS && output,
        "非空旧实例来自不同合法子地址");
    const auto* prior_pointer = output.get();
    const auto prior_checkpoint = output->ExportCheckpoint();
    Require(prior_checkpoint != expected && owner.ExportCheckpoint() == original &&
        seed.View() == seed_view && *seed.View() == original, "对照保护父与seed，旧输出区分目标分支");

    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(owner, scenario.source, scenario.plan_bytes, scenario.inputs, &prepared) ==
        ErrorCode::SUCCESS, "真实合法Plan2准备成功");
    const auto adopted = WorldMigrationExecution::Adopt(owner, prepared);
    Require(adopted.state == WorldMigrationAdoptionState::APPLIED && adopted.error_code == ErrorCode::SUCCESS &&
        owner.ExportCheckpoint() == scenario.target, "封闭共同采用交付完整目标");
    const auto parent = owner.ExportCheckpoint();
    const bool changed_options = parent.relations.Get()->options != original.relations.Get()->options;
    Require((model == 0 ? changed_options : !changed_options) &&
        parent.definition_version > original.definition_version &&
        WorldRuntime::CheckCheckpoint(parent) == ErrorCode::SUCCESS,
        "独立原字节区分Options演化与相等，完整合法父边界严格提升定义");
    WorldMigrationCapture installed;
    Require(owner.CaptureMigrationBoundary(&installed) == ErrorCode::SUCCESS, "保存完整父安装和状态");
    const auto public_history = WorldRuntime::CheckCheckpointHistory(original, parent);
    Require(public_history == (changed_options ? ErrorCode::ERR_WORLD_CHECKPOINT_INVALID : ErrorCode::SUCCESS),
        "公开纯历史入口保持跨Options拒绝及相等配置原成功");

    auto checkpoint_output = original;
    std::string export_error;
    const auto exported = owner.ExportCheckpointForBranch(child, seed, &checkpoint_output, &export_error);
    ExpectedSuccess(model, "export", exported);
    Require(exported == ErrorCode::SUCCESS ? checkpoint_output == expected : checkpoint_output == original,
        "导出成功交付原seed完整分支，失败保护非空不同输出");
    std::string clone_error;
    const auto cloned = owner.CloneForBranch(child, seed, &output, &clone_error);
    ExpectedSuccess(model, "clone", cloned);
    Require(cloned == ErrorCode::SUCCESS ? output && output.get() != prior_pointer && output->ExportCheckpoint() == expected :
        output.get() == prior_pointer && output->ExportCheckpoint() == prior_checkpoint,
        "Clone成功替换真实实例，失败保护非空旧实例");
    Require(owner.ExportCheckpoint() == parent && owner.MatchesMigrationBoundary(installed) &&
        seed.View() == seed_view && *seed.View() == original, "实际拒绝或交付保持完整父、安装和封闭seed");
    std::printf("seed2_reproduction model=%u options_changed=%u source_dispatch=%u source_branch=%llu baseline=passed adopt=applied "
        "public_history=%u export=%u clone=%u owner_seed=preserved outputs=%s export_reason=%s clone_reason=%s\n",
        model, static_cast<unsigned>(changed_options), static_cast<unsigned>(scenario.plan.declaration_evolution->source_dispatch.value),
        static_cast<unsigned long long>(original.address.branch_id), static_cast<unsigned>(public_history),
        static_cast<unsigned>(exported), static_cast<unsigned>(cloned),
        exported == ErrorCode::SUCCESS && cloned == ErrorCode::SUCCESS ? "delivered" : "preserved",
        export_error.c_str(), clone_error.c_str());
}

void DeclarationAndHistoryGuards() {
    ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[0]);
    const auto before = scenario.owner->ExportCheckpoint();
    const auto after = scenario.target;
    const auto check = [](const char* name, const WorldCheckpoint& source, const WorldCheckpoint& target,
        ErrorCode expected) {
        std::string source_error, target_error;
        const auto source_code = WorldRuntime::CheckCheckpoint(source, &source_error);
        const auto target_code = WorldRuntime::CheckCheckpoint(target, &target_error);
        std::printf("seed2_guard_input case=%s source_code=%u target_code=%u source_reason=%s target_reason=%s\n",
            name, static_cast<unsigned>(source_code), static_cast<unsigned>(target_code),
            source_error.c_str(), target_error.c_str());
        Require(source_code == ErrorCode::SUCCESS && target_code == ErrorCode::SUCCESS,
            "守卫输入各自为完整合法CP");
        const auto saved_source = source;
        const auto saved_target = target;
        std::string error;
        const auto actual = detail::CheckForkSeedDeclarationContinuity(source, target, &error);
        Require(actual == expected && source == saved_source && target == saved_target,
            "真实共享声明守卫分类正确且两端完整输入保持");
        std::printf("seed2_declaration_guard case=%s code=%u status=passed\n", name, static_cast<unsigned>(actual));
    };
    check("valid_evolution", before, after, ErrorCode::SUCCESS);
    auto equal_version = after;
    equal_version.definition_version = before.definition_version;
    check("definition_not_increased", before, equal_version, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    auto older = before;
    older.definition_version = after.definition_version + 1;
    check("definition_regressed", older, after, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    auto source_limits = before;
    source_limits.relations.Get()->options.limits = after.relations.Get()->options.limits;
    auto same_source_limits = after;
    ++same_source_limits.relations.Get()->options.limits.max_facts;
    check("same_source_version_capacity_changed", source_limits, same_source_limits, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    same_source_limits = after;
    ++same_source_limits.relations.Get()->options.limits.source.content_fingerprint;
    check("same_source_version_fingerprint_changed", source_limits, same_source_limits, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    auto newer_limits_source = before;
    newer_limits_source.relations.Get()->options.limits.source.version = after.relations.Get()->options.limits.source.version + 1;
    check("limits_source_version_regressed", newer_limits_source, after, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    auto other_limits_source = after;
    other_limits_source.relations.Get()->options.limits.source.id += "-other";
    other_limits_source.relations.Get()->options.limits.source.version = 1;
    check("different_legal_limits_source", before, other_limits_source, ErrorCode::SUCCESS);
    auto changed_definition = after;
    const auto key = before.relations.Get()->options.types.begin()->first;
    for (auto& [target_key, definition] : changed_definition.relations.Get()->options.types)
        if (target_key.type_id == key.type_id) definition.meaning += "-changed";
    check("existing_meaning_changed", before, changed_definition, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    changed_definition = after;
    ++changed_definition.relations.Get()->options.types.at(key).source.content_fingerprint;
    check("existing_source_changed", before, changed_definition, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    changed_definition = after;
    const auto role = before.relations.Get()->options.types.at(key).roles.front().role_id;
    for (auto& [target_key, definition] : changed_definition.relations.Get()->options.types)
        if (target_key.type_id == key.type_id)
            for (auto& target_role : definition.roles)
                if (target_role.role_id == role) target_role.meaning += "-changed";
    check("existing_role_meaning_changed", before, changed_definition, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    changed_definition = after;
    ++changed_definition.relations.Get()->options.types.at(key).roles.front().max_count;
    check("existing_role_count_changed", before, changed_definition, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    changed_definition = after;
    changed_definition.relations.Get()->options.types.at(key).attributes.begin()->second.unit += "-changed";
    check("existing_attribute_unit_changed", before, changed_definition, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);
    auto extra_source_declaration = before;
    auto unused = extra_source_declaration.relations.Get()->options.types.at(key);
    unused.key = {991, 1};
    Require(!extra_source_declaration.relations.Get()->options.types.contains(unused.key) &&
        !after.relations.Get()->options.types.contains(unused.key), "额外旧声明完整键确实缺失");
    extra_source_declaration.relations.Get()->options.types.emplace(unused.key, unused);
    check("old_declaration_missing", extra_source_declaration, after, ErrorCode::ERR_WORLD_CHECKPOINT_INVALID);

    const auto history = [](const char* name, const WorldCheckpoint& source, const WorldCheckpoint& target) {
        Require(WorldRuntime::CheckCheckpoint(source) == ErrorCode::SUCCESS &&
            WorldRuntime::CheckCheckpoint(target) == ErrorCode::SUCCESS, "游标差异两端各自完整合法");
        const auto saved_source = source;
        const auto saved_target = target;
        Require(WorldRuntime::CheckCheckpointHistory(source, target) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            source == saved_source && target == saved_target, "共享历史前缀拒绝合法CP的旧发行游标回退");
        std::printf("seed2_history_guard case=%s status=passed\n", name);
    };
    auto source_cursor = before;
    auto target_cursor = before;
    source_cursor.next_identity = 100;
    target_cursor.next_identity = 99;
    history("entity_cursor_regressed", source_cursor, target_cursor);
    source_cursor = before;
    target_cursor = before;
    source_cursor.next_action_id = 100;
    target_cursor.next_action_id = 99;
    history("action_cursor_regressed", source_cursor, target_cursor);
    source_cursor = before;
    target_cursor = before;
    source_cursor.next_event_id = 100;
    target_cursor.next_event_id = 99;
    history("event_cursor_regressed", source_cursor, target_cursor);
    source_cursor = before;
    target_cursor = before;
    source_cursor.relations.Get()->next_relation_id = 100;
    target_cursor.relations.Get()->next_relation_id = 99;
    history("relation_cursor_regressed", source_cursor, target_cursor);
}
template<class Calls>
bool SameRuleCalls(const Calls& a, const Calls& b) {
    return a.old_primary == b.old_primary && a.old_companion == b.old_companion && a.old_reaction == b.old_reaction &&
        a.new_primary == b.new_primary && a.new_companion == b.new_companion && a.new_reaction == b.new_reaction;
}

WorldCheckpoint ExpectedOldBranch(const WorldCheckpoint& original, WorldAddress child) {
    WorldCheckpoint result(original);
    result.branch.Get()->forks.push_back({original.address, child, original.revision, original.time, original.time_domain,
        original.definition_version, original.time_domain_version, static_cast<u64>(original.events.size()),
        original.events.empty() ? PublicationOrigin{} : original.events.back().origin});
    result.address = child;
    for (auto& [id, record] : result.actions) { (void)id; record.request.address = child; }
    for (auto& [id, active] : result.active_actions) { (void)id; active.request.address = child; }
    for (auto& [id, cached] : result.receipts) {
        (void)id;
        if (cached.kind != RequestKind::ADVANCE_LONG_ACTION) cached.request.address = child;
    }
    for (auto& event : result.events) event.address = child;
    return result;
}

template<class Calls>
void ReplayOldCache(WorldRuntime& branch, Calls& calls) {
    const auto before = branch.ExportCheckpoint();
    const auto called = calls;
    for (const auto& [key, cached] : before.receipts) {
        Require(cached.request.request_id == key, "旧缓存请求键完整保持");
        ActionReceipt actual;
        switch (cached.kind) {
        case RequestKind::SUBMIT_ACTION: actual = branch.SubmitAction(cached.request); break;
        case RequestKind::START_LONG_ACTION: actual = branch.StartLongAction(cached.request); break;
        case RequestKind::ADVANCE_LONG_ACTION:
            actual = branch.AdvanceLongAction(cached.request.action_id, cached.request.requested_state,
                cached.request.at_time, key); break;
        }
        Require(actual == cached.receipt && branch.ExportCheckpoint() == before && SameRuleCalls(calls, called),
            "原缓存完整重放不再次执行规则、扣预约或推进正式边界");
    }
}

void RequireSharedRule(const WorldRuleDefinitionView& expected, const WorldRuleDefinitionView& actual) {
    Require(actual.source == expected.source && actual.composition == expected.composition && actual.budget.max_reaction_rounds == expected.budget.max_reaction_rounds &&
        actual.budget.max_derived_events == expected.budget.max_derived_events &&
        actual.companion_count == expected.companion_count && actual.reaction_count == expected.reaction_count,
        "分支共享seed原条目身份、组合、预算及真实主伴随反应");
}

template<class Scenario, class Sample>
void SeedLifecycle(const Sample& sample) {
    for (const auto scene : {WorldMigrationProbeScenario::CONTINUE, WorldMigrationProbeScenario::COMPLETE,
            WorldMigrationProbeScenario::CANCEL}) {
        std::printf("seed2_lifecycle_begin case=%s scene=%u\n", std::string(sample.name).c_str(), static_cast<unsigned>(scene));
        Scenario scenario(sample);
        auto& owner = *scenario.owner;
        const auto original = owner.ExportCheckpoint();
        Require(original.active_actions.at(1).reservations.size() == 1 &&
            original.active_actions.at(1).reservations.front().field_id == 0 &&
            original.active_actions.at(1).reservations.front().operation == MutationOp::ADD &&
            original.active_actions.at(1).reservations.front().value == PropertyValue(i64{-3}),
            "独立字段原件中的实际预约为field0减3，取消归还3");
        const auto dispatch = owner.GetDispatchPolicy();
        const auto limits = owner.GetCatalogLimits();
        WorldForkSeed seed;
        Require(owner.CaptureForkSeed(&seed) == ErrorCode::SUCCESS && *seed.View() == original,
            "真实root或fork非空源捕获封闭seed");
        WorldMigrationCapture installed;
        Require(owner.CaptureMigrationBoundary(&installed) == ErrorCode::SUCCESS,
            "保留源默认和历史目录的公开只读身份");
        const WorldAddress child{original.address.world_id, original.address.branch_id + 100};
        const auto expected = ExpectedOldBranch(original, child);
        Require(WorldRuntime::CheckCheckpoint(expected) == ErrorCode::SUCCESS,
            "独立逐字段地址变换及新增分叉边界形成合法预期");
        std::unique_ptr<WorldRuntime> control;
        Require(owner.CloneForBranch(child, seed, &control) == ErrorCode::SUCCESS &&
            control->ExportCheckpoint() == expected, "迁移前真实分叉完整等于独立预期");
        WorldPreparedMigration prepared;
        Require(WorldMigrationExecution::Prepare(owner, scenario.source, scenario.plan_bytes, scenario.inputs, &prepared) ==
            ErrorCode::SUCCESS, "强组合样本沿正式Plan2及决定准备");
        Require(WorldMigrationExecution::Adopt(owner, prepared).Applied() && owner.ExportCheckpoint() == scenario.target,
            "强组合样本正式采用完整演化目标");
        Require(original.relations.Get()->options != scenario.target.relations.Get()->options,
            "DEFAULT与EXACT样本均实际跨Options");

        const auto parent_before = owner.ExportCheckpoint();
        const auto parent_calls = scenario.rules;
        ActionRequest request;
        request.address = parent_before.address; request.actor = request.target = {41}; request.rule_id = 11;
        const auto new_receipt = owner.SubmitAction(request);
        Require(new_receipt.Succeeded() && new_receipt.rule_source == RuleImplementationSource{"ex2-rich-rule", 2, 702} &&
            new_receipt.relation_effect_count == 4 && new_receipt.reaction_rounds == 2 &&
            scenario.rules.new_primary == parent_calls.new_primary + 1 &&
            scenario.rules.new_companion == parent_calls.new_companion + 1 &&
            scenario.rules.new_reaction == parent_calls.new_reaction + 3 &&
            scenario.rules.old_primary == parent_calls.old_primary,
            "父升级后新默认实际执行主、伴随和两轮反应");
        auto parent_after_action = owner.ExportCheckpoint();
        Require(std::get<i64>(parent_after_action.entities.at({41}).fields.at(2).StorageValue()) == 150 &&
            std::get<i64>(parent_after_action.entities.at({41}).fields.at(4).StorageValue()) == 20 &&
            std::get<i64>(parent_after_action.entities.at({41}).fields.at(5).StorageValue()) == 2 &&
            parent_after_action.active_actions == parent_before.active_actions,
            "父新v2效果满足独立字段算式且保留原活动");
        Require(owner.AdvanceTime(original.time + 1) == ErrorCode::SUCCESS, "父升级后实际推进世界时间");
        RuleDefinition close;
        close.source = {"seed2-close", 1, 809};
        close.evaluator = [](const ActionSnapshot&) {
            ActionEvaluation value; value.state = ActionState::COMPLETED;
            value.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}}};
            return value;
        };
        Require(owner.RegisterRuleSet(13, close) == ErrorCode::SUCCESS, "父独立绑定真实关系关闭规则");
        request.rule_id = 13;
        const auto closed = owner.SubmitAction(request);
        Require(closed.Succeeded() && owner.ExportCheckpoint().relations.Get()->facts.at({1}).closed.has_value(),
            "父升级后通过正式行动关闭seed中开放的事实");
        const auto parent = owner.ExportCheckpoint();
        const auto parent_boundary = owner.CaptureAdoptionBoundary();
        Require(WorldRuntime::CheckCheckpoint(parent) == ErrorCode::SUCCESS &&
            parent.events.size() == original.events.size() + 3 && parent.time == original.time + 1,
            "父实际新行动、时间和关闭的完整未来合法");

        WorldCheckpoint exported(original);
        std::unique_ptr<WorldRuntime> branch;
        Require(owner.ExportCheckpointForBranch(child, seed, &exported) == ErrorCode::SUCCESS && exported == expected &&
            owner.CloneForBranch(child, seed, &branch) == ErrorCode::SUCCESS && branch->ExportCheckpoint() == expected,
            "父完整后续历史存在时旧seed导出和Clone仍准确回到原边界");
        Require(branch->GetDispatchPolicy() == dispatch && branch->GetCatalogLimits() == limits &&
            branch->ExportCheckpoint().definition_version == original.definition_version &&
            !branch->ExportCheckpoint().relations.Get()->facts.at({1}).closed,
            "新分支保持旧版本、旧配置和开放事实及原目录启用状态与额度");
        WorldMigrationCapture actual_installation;
        Require(branch->CaptureMigrationBoundary(&actual_installation) == ErrorCode::SUCCESS &&
            actual_installation.DefaultRuleCount() == installed.DefaultRuleCount() &&
            actual_installation.RuleEntryCount() == installed.RuleEntryCount(), "分支原安装条目数量完整保持");
        for (const RuleId rule : {11, 12}) {
            Require(installed.DefaultRule(rule).has_value() && actual_installation.DefaultRule(rule).has_value(),
                "原默认完整存在");
            RequireSharedRule(*installed.DefaultRule(rule), *actual_installation.DefaultRule(rule));
        }
        if (limits) {
            Require(installed.FindRule(11, {"ex2-rich-rule", 1, 701}).has_value() &&
                actual_installation.FindRule(11, {"ex2-rich-rule", 1, 701}).has_value(), "EXACT旧v1历史条目实际存在");
            RequireSharedRule(*installed.FindRule(11, {"ex2-rich-rule", 1, 701}),
                *actual_installation.FindRule(11, {"ex2-rich-rule", 1, 701}));
        }

        const auto unchanged = branch->ExportCheckpoint();
        const auto* pointer = branch.get();
        const auto reject = [&](const WorldRuntime& authority, WorldAddress address, const WorldForkSeed& supplied,
            ErrorCode code) {
            WorldCheckpoint old(original);
            Require(authority.ExportCheckpointForBranch(address, supplied, &old) == code && old == original &&
                authority.CloneForBranch(address, supplied, &branch) == code && branch.get() == pointer &&
                branch->ExportCheckpoint() == unchanged && owner.MatchesAdoptionBoundary(parent_boundary) &&
                *seed.View() == original, "实际拒绝保护父、seed及非空不同CP和实例输出");
        };
        WorldForkSeed empty;
        reject(owner, child, empty, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
        reject(*control, child, seed, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
        std::unique_ptr<WorldRuntime> same_address;
        Require(owner.CloneForCheckpoint(parent, &same_address) == ErrorCode::SUCCESS &&
            same_address->GetAddress() == owner.GetAddress(), "公开克隆建立同址不同authority完整实例");
        reject(*same_address, child, seed, ErrorCode::ERR_WORLD_CHECKPOINT_VERSION);
        reject(owner, original.address, seed, ErrorCode::ERR_WORLD_INVALID_ID);
        reject(owner, {original.address.world_id + 1, child.branch_id}, seed, ErrorCode::ERR_WORLD_INVALID_ID);
        Require(owner.MatchesAdoptionBoundary(parent_boundary) && *seed.View() == original,
            "成功交付及各拒绝后父完整未来与seed原边界保持");

        ReplayOldCache(*branch, scenario.rules);
        const WorldAddress self_child{child.world_id, child.branch_id + 1};
        Require(owner.CloneForBranch(self_child, seed, &scenario.owner) == ErrorCode::SUCCESS &&
            scenario.owner->ExportCheckpoint() == ExpectedOldBranch(original, self_child),
            "历史Clone的来源实例同时作为旧输出，完整准备后交付旧seed子分支");
        const auto query = std::find_if(scenario.plan.queries.begin(), scenario.plan.queries.end(), [&](const auto& item) {
            const auto* probe = std::get_if<WorldMigrationActiveExpectation>(&item.subject);
            return probe && probe->expected.scenario == scene;
        });
        Require(query != scenario.plan.queries.end(), "独立固定计划存在指定旧活动场景");
        const auto steps = std::get<WorldMigrationActiveExpectation>(query->subject).expected.steps;
        const auto prior_calls = scenario.rules;
        scenario.owner.reset();
        scenario.inputs = WorldMigrationExecutionInputs{};
        const auto initial_value = std::get<i64>(original.entities.at({41}).fields.at(1).StorageValue());
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const auto& step = steps[i];
            auto receipt_expected = step.receipt;
            receipt_expected.origin.address = child;
            receipt_expected.origin.definition_version = original.definition_version;
            receipt_expected.origin.time_domain_version = original.time_domain_version;
            const auto receipt_control = control->AdvanceLongAction(1, step.requested_state, step.requested_time, 0);
            const auto receipt = branch->AdvanceLongAction(1, step.requested_state, step.requested_time, 0);
            const auto after = branch->ExportCheckpoint();
            Require(receipt.Succeeded() && receipt == receipt_expected && receipt == receipt_control &&
                after == control->ExportCheckpoint() && WorldRuntime::CheckCheckpoint(after) == ErrorCode::SUCCESS,
                "父与安装输入销毁后旧v1完整回执等于独立计划并与升级前真实控制完整一致");
            Require(std::get<i64>(after.entities.at({41}).fields.at(1).StorageValue()) == initial_value + 7 * static_cast<i64>(i + 1) &&
                after.relations.Get()->facts.size() == original.relations.Get()->facts.size() + 3 * (i + 1) &&
                after.receipts == expected.receipts && after.definition_version == original.definition_version,
                "旧v1三段净加7与三条关系逐步满足独立算式，原cache和定义版本保持");
        }
        Require(scenario.rules.old_primary == prior_calls.old_primary + 2 * steps.size() &&
            scenario.rules.old_companion == prior_calls.old_companion + 2 * steps.size() &&
            scenario.rules.old_reaction == prior_calls.old_reaction + 4 * steps.size() &&
            scenario.rules.new_primary == prior_calls.new_primary &&
            scenario.rules.new_companion == prior_calls.new_companion && scenario.rules.new_reaction == prior_calls.new_reaction,
            "控制与旧seed分支每步仅执行真旧v1组合，未调换为新默认");
        const auto after_steps = branch->ExportCheckpoint();
        Require(std::get<i64>(after_steps.entities.at({41}).fields.at(0).StorageValue()) == (scene == WorldMigrationProbeScenario::CANCEL ? 17 : 14) &&
            after_steps.active_actions.contains(1) == (scene == WorldMigrationProbeScenario::CONTINUE),
            "完成清理活动，取消实际退还原预约，续行保持活动");
        ReplayOldCache(*branch, scenario.rules);
        request.address = child; request.rule_id = 11;
        const auto fresh_calls = scenario.rules;
        const auto fresh = branch->StartLongAction(request);
        if (dispatch.value == WorldActionDispatchPolicy::DEFAULT_MATCH) {
            Require(fresh.Succeeded() && fresh.rule_source == RuleImplementationSource{"ex2-rich-rule", 1, 701} &&
                std::get<i64>(branch->ExportCheckpoint().entities.at({41}).fields.at(1).StorageValue()) ==
                std::get<i64>(after_steps.entities.at({41}).fields.at(1).StorageValue()) + 7,
                "DEFAULT旧分支新请求仍执行原v1默认，与父v2新增字段效果区分");
        } else {
            Require(fresh.error_code == ErrorCode::ERR_WORLD_ACTION_INVALID && branch->ExportCheckpoint() == after_steps &&
                scenario.rules.new_primary == fresh_calls.new_primary + 1 &&
                scenario.rules.new_companion == fresh_calls.new_companion && scenario.rules.new_reaction == fresh_calls.new_reaction &&
                scenario.rules.old_primary == fresh_calls.old_primary && scenario.rules.old_companion == fresh_calls.old_companion &&
                scenario.rules.old_reaction == fresh_calls.old_reaction,
                "EXACT原v2默认因seed缺少新字段真实拒绝；旧v1活动仍可由历史目录续行");
        }
        std::printf("seed2_lifecycle case=%s scene=%u dispatch=%u old_steps=%zu parent_future=preserved cache=replayed parent_destroyed=1 status=passed\n",
            std::string(sample.name).c_str(), static_cast<unsigned>(scene), static_cast<unsigned>(dispatch.value), steps.size());
    }
}

void HistoryDifferenceGuards() {
    ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[0]);
    const auto before = scenario.owner->ExportCheckpoint();
    auto baseline = before;
    ++baseline.definition_version;
    Require(WorldRuntime::CheckCheckpoint(baseline) == ErrorCode::SUCCESS &&
        WorldRuntime::CheckCheckpointHistory(before, baseline) == ErrorCode::SUCCESS,
        "相等Options及完整历史的升版对照成功，区别实际前缀改写");
    const auto reject = [&](const char* name, const WorldCheckpoint& changed) {
        std::string error;
        const auto valid = WorldRuntime::CheckCheckpoint(changed, &error);
        if (valid != ErrorCode::SUCCESS)
            std::fprintf(stderr, "HISTORY_INPUT_FAILURE case=%s code=%u reason=%s\n", name,
                static_cast<unsigned>(valid), error.c_str());
        Require(valid == ErrorCode::SUCCESS, "历史差异输入本身仍为完整合法检查点");
        const auto source_saved = before;
        const auto target_saved = changed;
        Require(WorldRuntime::CheckCheckpointHistory(before, changed) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            source_saved == before && target_saved == changed, "共享历史前缀拒绝改写且保护完整两端");
        std::printf("seed2_history_difference case=%s status=passed\n", name);
    };
    auto changed = baseline;
    changed.relations.Get()->facts.at({1}).spec.attributes.at(8) = PropertyValue(i64{17});
    reject("existing_fact_attributes_changed", changed);
    changed = baseline;
    auto& action = changed.actions.at(2);
    action.reason = "changed";
    action.phases.back().reason = action.reason;
    for (auto& [key, cached] : changed.receipts) {
        (void)key;
        if (cached.receipt.action_id == 2) cached.receipt.reason = action.reason;
    }
    reject("existing_phase_and_matching_cache_changed", changed);
    changed = baseline;
    changed.active_actions.at(1).reservations.front().value = PropertyValue(i64{-4});
    reject("existing_reservation_changed", changed);
    changed = baseline;
    changed.actions.at(1).request.parameters = "changed";
    changed.active_actions.at(1).request.parameters = "changed";
    changed.receipts.at(101).request.parameters = "changed";
    reject("existing_action_and_active_request_changed", changed);
    changed = baseline;
    changed.receipts.erase(102);
    reject("existing_cache_removed", changed);
}

void SeedBoundaryGuards() {
    ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[0]);
    auto& parent = *scenario.owner;
    const auto original = parent.ExportCheckpoint();
    WorldForkSeed seed;
    Require(parent.CaptureForkSeed(&seed) == ErrorCode::SUCCESS, "满祖先控制先捕获真实旧seed");
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(parent, scenario.source, scenario.plan_bytes, scenario.inputs, &prepared) ==
        ErrorCode::SUCCESS && WorldMigrationExecution::Adopt(parent, prepared).Applied(),
        "满祖先控制真实完成Options演化");
    const auto parent_boundary = parent.CaptureAdoptionBoundary();
    const WorldAddress first{original.address.world_id, original.address.branch_id + 100};
    Require(parent.ExportCheckpointForBranch(first, seed, nullptr) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        parent.CloneForBranch(first, seed, nullptr) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        parent.MatchesAdoptionBoundary(parent_boundary) && *seed.View() == original,
        "两个历史入口空输出拒绝且父、旧seed保持");
    std::unique_ptr<WorldRuntime> branch;
    Require(parent.CloneForBranch(first, seed, &branch) == ErrorCode::SUCCESS, "实际跨Options交付首历史分支");
    const auto old_output = branch->ExportCheckpoint();
    WorldRuntime scalar(original.address);
    const auto scalar_before = scalar.ExportCheckpoint();
    WorldCheckpoint output(original);
    const auto* old_pointer = branch.get();
    Require(scalar.ExportCheckpointForBranch({first.world_id, first.branch_id + 1}, seed, &output) ==
        ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && output == original &&
        scalar.CloneForBranch({first.world_id, first.branch_id + 1}, seed, &branch) ==
        ErrorCode::ERR_WORLD_CHECKPOINT_VERSION && branch.get() == old_pointer &&
        branch->ExportCheckpoint() == old_output && scalar.ExportCheckpoint() == scalar_before,
        "SCALAR入口拒绝关系seed并保护完整旧输出与标量状态");
    for (std::size_t depth = 1; depth < kMaxBranchAncestorForks; ++depth) {
        std::unique_ptr<WorldRuntime> next;
        const WorldAddress address{first.world_id, first.branch_id + static_cast<u64>(depth)};
        Require(branch->CloneForBranch(address, &next) == ErrorCode::SUCCESS &&
            next->ExportCheckpoint().branch.Get()->forks.size() == depth + 1,
            "首历史分支沿正式入口逐个追加真实祖先，达到64边");
        branch.swap(next);
    }
    const auto maximum = branch->ExportCheckpoint();
    WorldForkSeed maximum_seed;
    Require(branch->CaptureForkSeed(&maximum_seed) == ErrorCode::SUCCESS &&
        maximum.branch.Get()->forks.size() == kMaxBranchAncestorForks,
        "达到实际祖先上限后捕获封闭seed");
    const auto maximum_boundary = branch->CaptureAdoptionBoundary();
    const WorldAddress excess{first.world_id, first.branch_id + kMaxBranchAncestorForks};
    auto failed_output = original;
    std::unique_ptr<WorldRuntime> failed_instance;
    Require(parent.CloneForBranch({first.world_id, excess.branch_id + 1}, seed, &failed_instance) == ErrorCode::SUCCESS,
        "满容量拒绝使用非空不同旧实例输出");
    const auto old_instance = failed_instance->ExportCheckpoint();
    const auto* saved_pointer = failed_instance.get();
    for (unsigned repeat = 0; repeat < 2; ++repeat)
        Require(branch->ExportCheckpointForBranch(excess, maximum_seed, &failed_output) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            failed_output == original && branch->CloneForBranch(excess, maximum_seed, &failed_instance) ==
            ErrorCode::ERR_WORLD_CHECKPOINT_INVALID && failed_instance.get() == saved_pointer &&
            failed_instance->ExportCheckpoint() == old_instance && branch->MatchesAdoptionBoundary(maximum_boundary) &&
            *maximum_seed.View() == maximum && parent.MatchesAdoptionBoundary(parent_boundary) && *seed.View() == original,
            "第65边重复拒绝保持深分支、两seed、升级父及非空不同CP和实例");

    auto invalid = original;
    invalid.relations.Get()->options.limits.max_type_declarations = 0;
    const auto invalid_saved = invalid;
    Require(WorldRuntime::CheckCheckpoint(invalid) == ErrorCode::ERR_WORLD_DEFINITION_INVALID &&
        detail::CheckForkSeedDeclarationContinuity(invalid, scenario.target) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        invalid == invalid_saved, "结构无效的完整CP分类与声明连续性失败分别保持，输入不改写");
    std::printf("seed2_boundary_guards maximum_ancestors=%zu excess_repetitions=2 null_outputs=2 scalar=rejected invalid_options=classified status=passed\n",
        kMaxBranchAncestorForks);
}

void ExhaustedHistoryGuards() {
    ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[0]);
    const auto original = scenario.owner->ExportCheckpoint();
    auto target = original;
    ++target.definition_version;
    const auto maximum = std::numeric_limits<u64>::max();
    const auto reject = [&](const char* name, const WorldCheckpoint& source) {
        std::string error;
        const auto source_code = WorldRuntime::CheckCheckpoint(source, &error);
        if (source_code != ErrorCode::SUCCESS)
            std::fprintf(stderr, "EXHAUSTED_INPUT_FAILURE case=%s code=%u reason=%s\n", name,
                static_cast<unsigned>(source_code), error.c_str());
        Require(source_code == ErrorCode::SUCCESS && WorldRuntime::CheckCheckpoint(target) == ErrorCode::SUCCESS,
            "实际最大身份完整映射使耗尽源和非耗尽目标各自合法");
        const auto saved_source = source;
        const auto saved_target = target;
        error.clear();
        Require(WorldRuntime::CheckCheckpointHistory(source, target, &error) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
            error == "关系恢复不能回退发行序列或复活已耗尽序列" && source == saved_source && target == saved_target,
            "共享历史前缀在发行游标守卫实际拒绝耗尽复活，完整两端保持");
        std::printf("seed2_exhausted_history case=%s status=passed\n", name);
    };
    auto source = original;
    auto action = source.actions.at(2);
    source.actions.erase(2);
    action.action_id = maximum;
    action.origin.action_id = maximum;
    action.phases.back().origin.action_id = maximum;
    source.actions.emplace(maximum, action);
    source.events.back().action_id = maximum;
    source.events.back().origin.action_id = maximum;
    source.receipts.at(102).receipt.action_id = maximum;
    source.receipts.at(102).receipt.origin.action_id = maximum;
    source.relations.Get()->facts.at({1}).created.action_id = maximum;
    source.next_action_id = 0;
    reject("action_issuer_revived", source);

    source = original;
    source.events.back().event_id = maximum;
    source.events.back().origin.event_id = maximum;
    source.actions.at(2).origin.event_id = maximum;
    source.actions.at(2).phases.back().origin.event_id = maximum;
    source.receipts.at(102).receipt.origin.event_id = maximum;
    source.next_event_id = 0;
    reject("event_issuer_revived", source);

    source = original;
    auto fact = source.relations.Get()->facts.at({1});
    source.relations.Get()->facts.clear();
    source.relations.Get()->facts.emplace(RelationIdentity{maximum}, fact);
    source.actions.at(2).relation_changes.front().identity = {maximum};
    source.actions.at(2).phases.back().relation_changes.front().identity = {maximum};
    source.receipts.at(102).receipt.relation_changes.front().identity = {maximum};
    source.relations.Get()->next_relation_id = 0;
    reject("relation_issuer_revived", source);
}

void ClosedFactHistoryGuards() {
    ex2::Scenario scenario(worldloom::tests::ex2_nonempty_fixed::samples[0]);
    auto& parent = *scenario.owner;
    const auto original = parent.ExportCheckpoint();
    WorldForkSeed first_seed;
    Require(parent.CaptureForkSeed(&first_seed) == ErrorCode::SUCCESS, "真实源先捕获非空开放历史");
    WorldPreparedMigration prepared;
    Require(WorldMigrationExecution::Prepare(parent, scenario.source, scenario.plan_bytes, scenario.inputs, &prepared) ==
        ErrorCode::SUCCESS && WorldMigrationExecution::Adopt(parent, prepared).Applied(),
        "关闭历史控制实际完成声明演化");
    const auto parent_boundary = parent.CaptureAdoptionBoundary();
    std::unique_ptr<WorldRuntime> owner;
    Require(parent.CloneForBranch({original.address.world_id, original.address.branch_id + 100}, first_seed, &owner) ==
        ErrorCode::SUCCESS, "旧seed实际交付独立原配置分支");
    RuleDefinition close;
    close.source = {"seed2-closed-history", 1, 810};
    close.evaluator = [](const ActionSnapshot&) {
        ActionEvaluation value; value.state = ActionState::COMPLETED;
        value.relation_effects = {{RelationEffectKind::CLOSE, {1}, {}}};
        return value;
    };
    Require(owner->RegisterRuleSet(13, close) == ErrorCode::SUCCESS, "实际绑定关闭规则");
    ActionRequest request;
    request.address = owner->GetAddress(); request.actor = request.target = {41}; request.rule_id = 13;
    Require(owner->SubmitAction(request).Succeeded(), "正式行动记录既有事实的关闭来源");
    const auto closed = owner->ExportCheckpoint();
    Require(closed.relations.Get()->facts.at({1}).closed.has_value() &&
        WorldRuntime::CheckCheckpoint(closed) == ErrorCode::SUCCESS,
        "关闭事实与真实事件及行动阶段共同构成合法完整历史");
    WorldForkSeed closed_seed;
    Require(owner->CaptureForkSeed(&closed_seed) == ErrorCode::SUCCESS && *closed_seed.View() == closed &&
        owner->AdvanceTime(closed.time + 1) == ErrorCode::SUCCESS,
        "封闭seed捕获实际既有关闭，父后续发布时间");
    const auto future = owner->ExportCheckpoint();
    const auto future_boundary = owner->CaptureAdoptionBoundary();
    auto corrupted = future;
    corrupted.relations.Get()->facts.at({1}).closed.reset();
    const auto corrupted_before = corrupted;
    Require(WorldRuntime::CheckCheckpoint(corrupted) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        WorldRuntime::CheckCheckpointHistory(closed, corrupted) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        owner->RestoreCheckpoint(corrupted) == ErrorCode::ERR_WORLD_CHECKPOINT_INVALID &&
        owner->MatchesAdoptionBoundary(future_boundary) && corrupted == corrupted_before && *closed_seed.View() == closed,
        "删除真实关闭来源先由完整CP拒绝；历史和正式Restore保持完整父、seed和输入");
    const WorldAddress child{closed.address.world_id, closed.address.branch_id + 100};
    const auto expected = ExpectedOldBranch(closed, child);
    WorldCheckpoint output(original);
    std::unique_ptr<WorldRuntime> branch;
    Require(owner->ExportCheckpointForBranch(child, closed_seed, &output) == ErrorCode::SUCCESS && output == expected &&
        owner->CloneForBranch(child, closed_seed, &branch) == ErrorCode::SUCCESS && branch->ExportCheckpoint() == expected &&
        output.relations.Get()->facts.at({1}).closed == closed.relations.Get()->facts.at({1}).closed &&
        owner->MatchesAdoptionBoundary(future_boundary) && parent.MatchesAdoptionBoundary(parent_boundary),
        "既有关闭的封闭旧seed经共享历史路径实际分叉，完整终止来源及两父未来保持");
    std::printf("seed2_closed_history actual_closed_seed=1 original_settlement=preserved corrupt_closed_state=rejected status=passed\n");
}

}

int main() {
    try {
        for (unsigned model = 0; model != std::size(worldloom::tests::ex2_nonempty_fixed::samples); ++model) Reproduce(model);
        DeclarationAndHistoryGuards();
        HistoryDifferenceGuards();
        SeedBoundaryGuards();
        ExhaustedHistoryGuards();
        ClosedFactHistoryGuards();
        for (const auto& sample : worldloom::tests::migration_execution_schema2_strong::samples)
            if (!sample.removed) SeedLifecycle<worldloom::tests::migration_execution_schema2_strong::Scenario>(sample);
        for (const auto& sample : worldloom::tests::migration_execution_schema2_strong_exact::samples)
            if (!sample.removed) SeedLifecycle<worldloom::tests::migration_execution_schema2_strong_exact::Scenario>(sample);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "SETUP_FAILURE seed2 reason=%s\n", error.what());
        return 2;
    }
    std::printf("world_fork_seed_schema2 checks=%u failures=%u status=%s\n", checks, failures, failures ? "failed" : "passed");
    return failures ? 1 : 0;
}
