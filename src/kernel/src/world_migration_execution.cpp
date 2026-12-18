#include <worldloom/kernel/world_migration_execution.hpp>

namespace worldloom::kernel {

WorldMigrationExecution::Code WorldMigrationExecution::Prepare(WorldRuntime& owner, const WorldMigrationSource& source,
        std::span<const u8> plan_bytes, const WorldMigrationExecutionInputs& inputs, WorldPreparedMigration* output,
        std::string* error_message, const WorldMigrationExecutionOptions& requested_options) {
    const WorldMigrationExecutionOptions options(requested_options);
    if (!output || !source.HasValue()) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "迁移准备缺输出或实际来源", error_message);
    if (!OptionsValid(options)) return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移执行额度无效", error_message);
    try {
        WorldPreparedMigration prepared;
        prepared.payload_ = std::make_unique<Payload>();
        auto& p = *prepared.payload_;
        auto code = CaptureOwner(owner, options, &p.captured, error_message);
        if (code != Code::SUCCESS) return code;
        if (*p.captured.Checkpoint() != *source.Checkpoint())
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "原档检查点与实际运行所有者不符", error_message);
        code = WorldMigrationPlanCodec::Decode(plan_bytes, &p.plan, error_message, options.codec);
        if (code != Code::SUCCESS) return code;
        const auto& plan = *p.plan.Describe();
        const bool declaration = plan.schema_version == kWorldMigrationDeclarationPlanSchemaVersion &&
            plan.strategy == WorldMigrationStrategy::REL_DECLARATION_EVOLUTION && plan.declaration_evolution;
        const bool profile = plan.schema_version == kWorldMigrationExtendedPlanSchemaVersion &&
            migration_detail::IsExtendedStrategy(plan.strategy) && plan.profile_evolution;
        if (!declaration && !profile && (plan.schema_version != kWorldMigrationPlanSchemaVersion ||
            plan.strategy != WorldMigrationStrategy::REL_VERSION_CHANGE ||
            plan.declaration_evolution || plan.profile_evolution))
            return Fail(Code::ERR_WORLD_MIGRATION_VERSION, "迁移执行版本未支持", error_message);
        if (!profile && p.captured.Checkpoint()->profile != WorldRuntimeProfile::RELATIONS)
            return Fail(Code::ERR_WORLD_CHECKPOINT_VERSION, "实际迁移需要关系运行所有者", error_message);
        if (declaration && (plan.declaration_evolution->source_options != p.captured.Checkpoint()->relations.Get()->options ||
            plan.declaration_evolution->source_dispatch != p.captured.payload_->dispatch))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "计划来源配置或分派与实际捕获不符", error_message);
        if (profile) {
            const auto& evolution = *plan.profile_evolution;
            const auto& source_cp = *p.captured.Checkpoint();
            if (evolution.source_dispatch != p.captured.payload_->dispatch ||
                evolution.source_options.has_value() != source_cp.relations.IsPresent() ||
                (evolution.source_options && *evolution.source_options != source_cp.relations.Get()->options))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "计划来源配置或分派与实际捕获不符", error_message);
        }
        p.target_dispatch = declaration ? plan.declaration_evolution->target_dispatch :
            (profile ? plan.profile_evolution->target_dispatch : p.captured.payload_->dispatch);
        code = WorldMigrationPlanCodec::Encode(plan, &p.plan_bytes, error_message, options.codec);
        if (code != Code::SUCCESS) return code;
        if (!std::equal(plan_bytes.begin(), plan_bytes.end(), p.plan_bytes.begin(), p.plan_bytes.end()) ||
            plan.source_context != migration_detail::Context(*source.Checkpoint()) ||
            plan.source_bytes != migration_detail::Bytes(*source.Describe()))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "迁移计划原块或原字节绑定不符", error_message);
        p.report.plan_sha256 = SHA256::Hash(p.plan_bytes);
        code = CheckRegistry(inputs, options, error_message);
        if (code != Code::SUCCESS) return code;
        const bool allow_empty_target = profile && plan.target_context.profile == WorldRuntimeProfile::SCALAR;
        code = CheckInstallationInputBudget(inputs, options, error_message, allow_empty_target);
        if (code != Code::SUCCESS) return code;
        ResultBudget budget;
        code = CheckResultBudget(plan, p.captured, inputs, options, &budget, error_message);
        if (code != Code::SUCCESS) return code;
        const WorldMigrationExecutionInputs fixed(inputs);
        const auto& registry = fixed.registrations;
        CloneSource(source, &p.source);
        std::optional<WorldCheckpoint> converted;
        code = Execute<WorldMigrationGlobalExecutor>(registry, plan.converter,
            [&](const auto& executor) { return executor.execute(*p.source.Checkpoint(), plan, &converted, error_message); },
            &p.report, WorldMigrationExecutionUse::GLOBAL, error_message);
        if (code != Code::SUCCESS) return code;
        if (!converted || WorldRuntime::CheckCheckpoint(*converted, error_message) != Code::SUCCESS ||
            !migration_detail::BoundPlan(plan, *p.source.Checkpoint(), *converted))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "全局转换缺完整结果或改变未声明状态", error_message);
        p.target.Swap(*converted);
        code = CheckFieldExecutions(registry, plan, p.target, &p.report, error_message);
        if (code != Code::SUCCESS) return code;
        code = CheckDecisions(fixed.decisions, plan, *p.source.Checkpoint(), p.target, &p.report, options, error_message);
        if (code != Code::SUCCESS) return code;
        detail::WorldRuleCatalog catalog;
        detail::WorldRuleBindings defaults;
        code = ResolveInstallation(p.captured, plan, fixed, options, &catalog, &defaults, &p.report, error_message);
        if (code != Code::SUCCESS) return code;
        code = WorldRuntime::CreateWithCatalog(p.target, defaults, catalog, p.target_dispatch, &p.candidate, error_message);
        if (code != Code::SUCCESS) return code;
        p.target_catalog.Swap(catalog);
        p.target_defaults.swap(defaults);
        code = CheckReservations(p.target, &p.report, error_message);
        if (code != Code::SUCCESS) return code;
        code = RunQueries(registry, plan, *p.source.Checkpoint(), p.target, WorldMigrationQueryRun::PREPARED,
            p, &budget, error_message);
        if (code != Code::SUCCESS) return code;
        code = VerifyRecovery(registry, plan, p, &budget, options, error_message);
        if (code != Code::SUCCESS) return code;
        std::vector<u8> checkpoint_bytes(0), journal_bytes(0);
        code = WorldCheckpointCodec::Encode(p.target, &checkpoint_bytes, error_message);
        if (code != Code::SUCCESS) return code;
        code = WorldEventJournal::Append(p.target.revision, checkpoint_bytes, &journal_bytes, error_message);
        if (code != Code::SUCCESS) return code;
        code = WorldMigrationSourceCapture::CaptureJournal(journal_bytes, &p.target_segment, error_message);
        if (code != Code::SUCCESS) return code;
        code = WorldMigrationLinkBuilder::Build(p.source, p.target_segment, plan, &p.link, error_message, options.codec);
        if (code != Code::SUCCESS) return code;
        if (!std::equal(p.plan_bytes.begin(), p.plan_bytes.end(), p.link.PlanBytes().begin(), p.link.PlanBytes().end()))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "关联未保留指定原计划块", error_message);
        p.candidate_generation = p.candidate->binding_generation_;
        if (!p.candidate->MatchesCheckpointLocked(p.target) ||
            p.candidate->dispatch_ != p.target_dispatch ||
            !SameInstallation(p.candidate->catalog_, p.candidate->rules_, p.target_catalog, p.target_defaults))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "候选未封闭完整目标安装", error_message);
        if (!owner.MatchesMigrationBoundary(p.captured))
            return Fail(Code::ERR_WORLD_STALE_REVISION, "迁移执行期间实际来源已改变", error_message);
        for (const auto& registration : registry) {
            if (std::any_of(p.report.executions.begin(), p.report.executions.end(), [&](const auto& executed) {
                return executed.reference == registration.reference && executed.use == ExecutionUse(registration.executor);
            })) p.report.specifications.push_back({registration.reference,
                ExecutionUse(registration.executor), registration.specification});
        }
        output->Swap(prepared);
        return Code::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "实际迁移准备分配失败", error_message);
    } catch (...) {
        return Fail(Code::ERR_WORLD_MIGRATION_EXECUTION_FAILED, "实际迁移准备或执行器抛出异常", error_message);
    }
}

bool WorldMigrationExecution::MatchesCandidateBoundary(
        const WorldRuntime& candidate, const WorldMigrationCapture& expected
    ) {
    if (!expected.payload_) return false;
    std::lock_guard<std::mutex> lock(candidate.mutex_);
    const auto& fixed = *expected.payload_;
    return MatchesCandidateLocked(candidate, fixed.generation, fixed.dispatch,
        fixed.checkpoint, fixed.catalog, fixed.rules);
}

WorldMigrationAdoptionReceipt WorldMigrationExecution::Adopt(WorldRuntime& owner, const WorldPreparedMigration& prepared) {
    if (!prepared.payload_ || !prepared.payload_->candidate || !prepared.payload_->captured.payload_)
        return {WorldMigrationAdoptionState::INVALID_PREPARED, Code::ERR_WORLD_MIGRATION_INVALID};
    auto& p = *prepared.payload_;
    auto& candidate = *p.candidate;
    std::scoped_lock lock(owner.mutex_, candidate.mutex_);
    const auto& captured = *p.captured.payload_;
    if (owner.authority_ != captured.authority || owner.binding_generation_ != captured.generation || owner.dispatch_ != captured.dispatch ||
        !owner.MatchesCheckpointLocked(captured.checkpoint))
        return {WorldMigrationAdoptionState::STALE_SOURCE, Code::ERR_WORLD_STALE_REVISION};
    if (!MatchesCandidateLocked(candidate, p.candidate_generation, p.target_dispatch,
        p.target, p.target_catalog, p.target_defaults))
        return {WorldMigrationAdoptionState::INVALID_CANDIDATE, Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH};
    const auto next_generation = detail::NextWorldMigrationBindingGeneration(owner.binding_generation_);
    if (!next_generation)
        return {WorldMigrationAdoptionState::SEQUENCE_EXHAUSTED, Code::ERR_WORLD_SEQUENCE_EXHAUSTED};
    owner.entities_.swap(candidate.entities_);
    owner.actions_.swap(candidate.actions_);
    owner.active_actions_.swap(candidate.active_actions_);
    owner.receipts_.swap(candidate.receipts_);
    owner.events_.swap(candidate.events_);
    owner.relations_.Swap(candidate.relations_);
    owner.branch_.Swap(candidate.branch_);
    owner.rules_.swap(candidate.rules_);
    owner.catalog_.Swap(candidate.catalog_);
    std::swap(owner.dispatch_, candidate.dispatch_);
    owner.current_revision_ = p.target.revision;
    owner.current_time_ = p.target.time;
    owner.next_identity_ = p.target.next_identity;
    owner.next_action_id_ = p.target.next_action_id;
    owner.next_event_id_ = p.target.next_event_id;
    owner.definition_version_ = p.target.definition_version;
    owner.time_domain_version_ = p.target.time_domain_version;
    std::swap(owner.profile_, candidate.profile_);
    owner.checkpoint_installed_ = true;
    owner.migration_proof_.reset();
    owner.binding_generation_ = *next_generation;
    return {WorldMigrationAdoptionState::APPLIED, Code::SUCCESS};
}

WorldMigrationExecution::Code WorldMigrationExecution::Fail(WorldMigrationExecution::Code code, const char* message, std::string* output) {
    if (output) *output = message;
    return code;
}

bool WorldMigrationExecution::OptionsValid(const WorldMigrationExecutionOptions& options) noexcept {
    return migration_detail::OptionsValid(options.codec) && options.max_registrations && options.max_specification_bytes &&
        options.max_rule_entries && options.max_rule_callbacks && options.max_rule_source_bytes &&
        options.max_result_entries && options.max_typed_result_bytes;
}

WorldMigrationExecutionUse WorldMigrationExecution::ExecutionUse(const WorldMigrationExecutor& executor) noexcept {
    if (executor.valueless_by_exception()) return static_cast<WorldMigrationExecutionUse>(0);
    if (std::holds_alternative<WorldMigrationGlobalExecutor>(executor)) return WorldMigrationExecutionUse::GLOBAL;
    if (std::holds_alternative<WorldMigrationFieldExecutor>(executor)) return WorldMigrationExecutionUse::FIELD;
    if (std::holds_alternative<WorldMigrationInverseExecutor>(executor)) return WorldMigrationExecutionUse::INVERSE;
    if (std::holds_alternative<WorldMigrationQueryExecutor>(executor)) return WorldMigrationExecutionUse::QUERY;
    if (std::holds_alternative<WorldMigrationRecoveryExecutor>(executor)) return WorldMigrationExecutionUse::RECOVERY;
    if (std::holds_alternative<WorldMigrationTypedQueryExecutor>(executor)) return WorldMigrationExecutionUse::TYPED_QUERY;
    return static_cast<WorldMigrationExecutionUse>(0);
}

bool WorldMigrationExecution::SameInstallation(const detail::WorldRuleCatalog& actual, const detail::WorldRuleBindings& defaults,
        const detail::WorldRuleCatalog& expected, const detail::WorldRuleBindings& expected_defaults) noexcept {
    return actual.enabled == expected.enabled && actual.max_entries == expected.max_entries &&
        actual.max_callbacks == expected.max_callbacks && actual.max_source_bytes == expected.max_source_bytes &&
        actual.entries.size() == expected.entries.size() && defaults == expected_defaults &&
        std::equal(actual.entries.begin(), actual.entries.end(), expected.entries.begin(), [](const auto& a, const auto& b) {
            return a.first.rule_id == b.first.rule_id && a.first.source == b.first.source && a.second == b.second;
        });
}

bool WorldMigrationExecution::MatchesCandidateLocked(const WorldRuntime& candidate, u64 generation,
        WorldRuntimeDispatchPolicy dispatch, const WorldCheckpoint& checkpoint,
        const detail::WorldRuleCatalog& catalog, const detail::WorldRuleBindings& defaults) {
    return candidate.binding_generation_ == generation && candidate.dispatch_ == dispatch &&
        candidate.MatchesCheckpointLocked(checkpoint) &&
        SameInstallation(candidate.catalog_, candidate.rules_, catalog, defaults) &&
        candidate.catalog_.enabled &&
        WorldRuntime::CatalogMatchesBindings(candidate.catalog_, candidate.rules_, checkpoint.profile) &&
        WorldRuntime::CatalogResolvesCheckpoint(candidate.catalog_, checkpoint);
}

WorldMigrationExecution::Code WorldMigrationExecution::CaptureOwner(WorldRuntime& owner, const WorldMigrationExecutionOptions& options,
        WorldMigrationCapture* output, std::string* error) {
    std::lock_guard<std::mutex> lock(owner.mutex_);
    if (owner.profile_ != WorldRuntimeProfile::SCALAR &&
        (owner.profile_ != WorldRuntimeProfile::RELATIONS || !owner.relations_.IsPresent()))
        return Fail(Code::ERR_WORLD_CHECKPOINT_VERSION, "实际迁移需要受支持的运行所有者", error);
    u64 count = 0, bytes = 0, callbacks = 0;
    const auto fits = [&](const detail::WorldRuleEntry& entry) {
        if (!entry || count == options.max_rule_entries || entry->source.id.size() > options.max_rule_source_bytes - bytes ||
            callbacks == options.max_rule_callbacks) return false;
        ++count;
        bytes += entry->source.id.size();
        ++callbacks;
        if (entry->companions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += entry->companions.size();
        if (entry->reactions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += entry->reactions.size();
        if (entry->preconditions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += entry->preconditions.size();
        if (entry->postconditions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += entry->postconditions.size();
        return true;
    };
    for (const auto& [key, entry] : owner.catalog_.entries) {
        (void)key;
        if (!fits(entry)) return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "捕获历史目录在复制前超额", error);
    }
    for (const auto& [id, entry] : owner.rules_) {
        if (!entry) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "实际默认规则条目缺失", error);
        if (!WorldRuntime::FindCatalogEntry(owner.catalog_, id, entry->source) && !fits(entry))
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "捕获实际默认在复制前超额", error);
    }
    auto captured = std::make_unique<WorldMigrationCapture::Payload>(owner.ExportCheckpointLocked(), owner.rules_,
        owner.catalog_, owner.dispatch_, owner.authority_, owner.binding_generation_);
    output->payload_.swap(captured);
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckRegistry(const WorldMigrationExecutionInputs& inputs, const WorldMigrationExecutionOptions& options,
        std::string* error) {
    if (inputs.registrations.size() > options.max_registrations ||
        inputs.decisions.size() > options.max_registrations - inputs.registrations.size())
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移执行注册数量超额", error);
    u64 bytes = 0;
    for (std::size_t i = 0; i < inputs.registrations.size(); ++i) {
        const auto& registration = inputs.registrations[i];
        if (registration.specification.size() > options.max_specification_bytes - bytes)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移执行规范总字节超额", error);
        bytes += registration.specification.size();
        if (!ValidReference(registration.reference) || registration.specification.empty() ||
            SHA256::Hash(registration.specification) != registration.reference.spec_sha256 || registration.executor.valueless_by_exception() ||
            !std::visit([](const auto& executor) { return bool(executor.execute); }, registration.executor))
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "迁移执行引用、实际规范或回调无效", error);
        for (std::size_t j = 0; j < i; ++j) {
            const auto& previous = inputs.registrations[j];
            if (!SameLogicalReference(registration.reference, previous.reference)) continue;
            if (registration.specification != previous.specification || registration.reference != previous.reference ||
                ExecutionUse(registration.executor) == ExecutionUse(previous.executor))
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "同用途重复注册或同版本规范冲突", error);
        }
    }
    for (std::size_t i = 0; i < inputs.decisions.size(); ++i) {
        const auto& decision = inputs.decisions[i];
        if (decision.document.size() > options.max_specification_bytes - bytes)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "人工决定总字节超额", error);
        bytes += decision.document.size();
        if (!ValidReference(decision.reference) || decision.document.empty() ||
            SHA256::Hash(decision.document) != decision.reference.spec_sha256)
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "人工决定引用与实际字节不符", error);
        for (std::size_t j = 0; j < i; ++j)
            if (SameLogicalReference(decision.reference, inputs.decisions[j].reference))
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "人工决定重复注册", error);
        for (const auto& executor : inputs.registrations)
            if (SameLogicalReference(decision.reference, executor.reference) &&
                (decision.reference != executor.reference || decision.document != executor.specification))
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "人工决定与执行规范同版本冲突", error);
    }
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckInstallationInputBudget(const WorldMigrationExecutionInputs& inputs,
        const WorldMigrationExecutionOptions& options, std::string* error,
        bool allow_empty_target) {
    if (inputs.historical.size() > options.max_rule_entries || inputs.defaults.size() > options.max_rule_entries)
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "规则安装输入数量超额", error);
    u64 bytes = 0, callbacks = 0;
    const auto check = [&](const RuleDefinition& rule) {
        if (rule.source.id.size() > options.max_rule_source_bytes - bytes || callbacks == options.max_rule_callbacks) return false;
        bytes += rule.source.id.size();
        ++callbacks;
        if (rule.companions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += rule.companions.size();
        if (rule.reactions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += rule.reactions.size();
        if (rule.preconditions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += rule.preconditions.size();
        if (rule.postconditions.size() > options.max_rule_callbacks - callbacks) return false;
        callbacks += rule.postconditions.size();
        return true;
    };
    for (const auto& supplied : inputs.historical) if (!check(supplied.definition))
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "历史规则输入字节或回调超额", error);
    for (const auto& supplied : inputs.defaults) {
        if (supplied.selection.valueless_by_exception()) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "规则默认选择无效", error);
        if (std::holds_alternative<WorldMigrationCapturedRuleSelection>(supplied.selection)) {
            const auto& source = std::get<WorldMigrationCapturedRuleSelection>(supplied.selection).source;
            if (!source.IsValid() && !(allow_empty_target && source.IsAbsent()))
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "捕获规则选择来源无效", error);
            if (source.id.size() > options.max_rule_source_bytes - bytes)
                return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "捕获规则选择来源总字节超额", error);
            bytes += source.id.size();
        }
        if (std::holds_alternative<WorldMigrationNewRuleSelection>(supplied.selection) &&
            !check(std::get<WorldMigrationNewRuleSelection>(supplied.selection).definition))
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "新默认规则输入字节或回调超额", error);
    }
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckResultBudget(const WorldMigrationPlanDocument& plan, const WorldMigrationCapture& captured,
        const WorldMigrationExecutionInputs& inputs,
        const WorldMigrationExecutionOptions& options, WorldMigrationExecution::ResultBudget* output, std::string* error) {
    u64 count = 0;
    const auto add = [&](u64 amount) { if (amount > options.max_result_entries - count) return false; count += amount; return true; };
    if (!add(2) || !add(plan.fields.size()) || !add(plan.fields.size()) || !add(plan.manual_items.size()) || !add(plan.manual_items.size()) ||
        !add(captured.RuleEntryCount()) || !add(inputs.defaults.size()) || !add(inputs.historical.size()) || !add(inputs.registrations.size()) ||
        !add(captured.Checkpoint()->receipts.size()) || !add(captured.Checkpoint()->receipts.size()))
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移执行结果总项数超额", error);
    for (const auto& query : plan.queries) {
        const u8 kind = migration_detail::QueryKind(query.subject);
        const u64 rounds = plan.schema_version == kWorldMigrationPlanSchemaVersion ? 3 :
            (kind == 6 ? 1 : (kind == 2 || kind == 5 ? 3 : 2));
        if (kind == 0) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "迁移查询用途无效", error);
        if (!add(rounds) || !add(rounds))
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移查询外壳总项数超额", error);
    }
    *output = {options.max_result_entries - count, options.max_typed_result_bytes};
    return Code::SUCCESS;
}

void WorldMigrationExecution::CloneSource(const WorldMigrationSource& source, WorldMigrationSource* output) {
    auto copied = std::make_unique<WorldMigrationSource::Payload>();
    copied->descriptor = source.payload_->descriptor;
    copied->checkpoint = source.payload_->checkpoint;
    copied->document = source.payload_->document;
    if (source.payload_->first) copied->first = std::make_unique<WorldMigrationSource::Frame>(*source.payload_->first);
    if (source.payload_->last) copied->last = std::make_unique<WorldMigrationSource::Frame>(*source.payload_->last);
    output->payload_.swap(copied);
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckFieldExecutions(const WorldMigrationExecution::Registry& registry, const WorldMigrationPlanDocument& plan,
        const WorldCheckpoint& target, WorldMigrationExecutionReport* report, std::string* error) {
    for (const auto& field : plan.fields) {
        if (field.converter) {
            std::optional<WorldMigrationFieldValue> actual;
            const auto code = Execute<WorldMigrationFieldExecutor>(registry, *field.converter,
                [&](const auto& executor) { return executor.execute(field.source_value, field, &actual, error); },
                report, WorldMigrationExecutionUse::FIELD, error);
            if (code != Code::SUCCESS) return code;
            const auto* value = field.target ? migration_detail::ReadField(target, *field.target) : nullptr;
            if (!actual || actual->value != field.target_value ||
                (field.target && (!value || !actual->value || *actual->value != *value)))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "局部转换结果与实际目标字段不符", error);
        }
        if (field.conversion_policy == WorldMigrationConversionPolicy::REVERSIBLE) {
            std::optional<PropertyValue> restored;
            const auto* actual = migration_detail::ReadField(target, *field.target);
            if (!actual) return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "逆转换缺实际新值", error);
            const auto code = Execute<WorldMigrationInverseExecutor>(registry, *field.inverse_converter,
                [&](const auto& executor) { return executor.execute(*actual, field, &restored, error); },
                report, WorldMigrationExecutionUse::INVERSE, error);
            if (code != Code::SUCCESS) return code;
            if (!restored || restored != field.source_value)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际逆转换不能还原原字段值", error);
        }
    }
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckDecisions(const std::vector<WorldMigrationDecisionRegistration>& decisions,
        const WorldMigrationPlanDocument& plan, const WorldCheckpoint& source, const WorldCheckpoint& target,
        WorldMigrationExecutionReport* report, const WorldMigrationExecutionOptions& options, std::string* error) {
    for (const auto& item : plan.manual_items) {
        if (!item.decision) return Fail(Code::ERR_WORLD_MIGRATION_DECISION_UNRESOLVED, "迁移人工事项缺具体决定", error);
        const auto found = std::find_if(decisions.begin(), decisions.end(), [&](const auto& decision) {
            return decision.reference == *item.decision;
        });
        if (found == decisions.end()) return Fail(Code::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND, "迁移人工事项缺实际决定文档", error);
        const auto code = WorldMigrationDecisionCodec::CheckBinding(found->document, plan, item, source, target, error, options.codec);
        if (code != Code::SUCCESS) return code;
        report->approved_items.push_back(item.key);
        report->decisions.push_back({item.key, found->reference, found->document});
    }
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckRuleBudget(const detail::WorldRuleCatalog& catalog, const WorldMigrationExecutionOptions& options,
        std::string* error, bool allow_empty_source) {
    if (catalog.entries.size() > options.max_rule_entries)
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "实际规则目录数量超额", error);
    if (catalog.enabled && !WorldRuntime::CatalogWithinCapacity(catalog))
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "已封闭规则目录额度超额", error);
    u64 bytes = 0, callbacks = 0;
    for (const auto& [key, entry] : catalog.entries) {
        if (!key.rule_id || !entry || entry->source != key.source ||
            !WorldRuntime::ValidRuleDefinition(*entry, allow_empty_source))
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "实际规则定义或完整来源无效", error);
        if (key.source.id.size() > options.max_rule_source_bytes - bytes)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "规则来源总字节超额", error);
        bytes += key.source.id.size();
        if (callbacks == options.max_rule_callbacks) return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "规则回调总数量超额", error);
        ++callbacks;
        if (entry->companions.size() > options.max_rule_callbacks - callbacks)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "规则伴随回调总数量超额", error);
        callbacks += entry->companions.size();
        if (entry->reactions.size() > options.max_rule_callbacks - callbacks)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "规则反应回调总数量超额", error);
        callbacks += entry->reactions.size();
        if (entry->preconditions.size() > options.max_rule_callbacks - callbacks)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移规则资格检查超额", error);
        callbacks += entry->preconditions.size();
        if (entry->postconditions.size() > options.max_rule_callbacks - callbacks)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "迁移规则后果检查超额", error);
        callbacks += entry->postconditions.size();
    }
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::ResolveInstallation(const WorldMigrationCapture& captured, const WorldMigrationPlanDocument& plan,
        const WorldMigrationExecutionInputs& inputs, const WorldMigrationExecutionOptions& options,
        detail::WorldRuleCatalog* output_catalog, detail::WorldRuleBindings* output_defaults,
        WorldMigrationExecutionReport* report, std::string* error) {
    if (inputs.historical.size() > options.max_rule_entries || inputs.defaults.size() > options.max_rule_entries)
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "规则安装输入数量超额", error);
    const bool source_scalar = captured.Checkpoint()->profile == WorldRuntimeProfile::SCALAR;
    const bool target_scalar = plan.target_context.profile == WorldRuntimeProfile::SCALAR;
    const bool allow_empty_historical = plan.strategy == WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
    const bool allow_empty_target = plan.profile_evolution && target_scalar;
    auto code = CheckRuleBudget(captured.payload_->catalog, options, error, source_scalar);
    if (code != Code::SUCCESS) return code;
    auto catalog = captured.payload_->catalog;
    if (plan.strategy == WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS) {
        std::erase_if(catalog.entries, [](const auto& row) { return row.first.source.IsAbsent(); });
    }
    catalog.enabled = true;
    catalog.max_entries = captured.payload_->catalog.enabled ? std::min(catalog.max_entries, options.max_rule_entries) : options.max_rule_entries;
    catalog.max_callbacks = captured.payload_->catalog.enabled ? std::min(catalog.max_callbacks, options.max_rule_callbacks) : options.max_rule_callbacks;
    catalog.max_source_bytes = captured.payload_->catalog.enabled ? std::min(catalog.max_source_bytes, options.max_rule_source_bytes) : options.max_rule_source_bytes;
    code = CheckRuleBudget(catalog, options, error, allow_empty_historical || allow_empty_target);
    if (code != Code::SUCCESS) return code;
    const auto add_catalog_entry = [&](RuleId rule_id, const detail::WorldRuleEntry& entry, const char* overflow_msg) -> Code {
        if (catalog.entries.size() == options.max_rule_entries)
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, overflow_msg, error);
        if (!WorldRuntime::CatalogCanAdd(catalog, *entry))
            return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, overflow_msg, error);
        catalog.entries.emplace(detail::WorldRuleCatalogKey{rule_id, entry->source}, entry);
        return CheckRuleBudget(catalog, options, error, allow_empty_historical || allow_empty_target);
    };
    for (const auto& historical : inputs.historical) {
        const auto& rule = historical.definition;
        const WorldMigrationRuleSelector selector{historical.rule_id, rule.source};
        if (std::find(plan.old_rules.begin(), plan.old_rules.end(), selector) == plan.old_rules.end() ||
            WorldRuntime::FindCatalogEntry(catalog, historical.rule_id, rule.source) ||
            ((plan.declaration_evolution || plan.profile_evolution) &&
                WorldRuntime::HasPublishedRuleConflict(catalog, historical.rule_id, rule.source)))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "历史供应不是缺失的确切计划依赖", error);
        if (!WorldRuntime::ValidRuleDefinition(rule, allow_empty_historical))
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "历史规则定义无效", error);
        code = add_catalog_entry(historical.rule_id, std::make_shared<const RuleDefinition>(rule), "历史规则目录或字节超额");
        if (code != Code::SUCCESS) return code;
    }
    if (!plan.profile_evolution) {
        for (const auto& selector : plan.old_rules) {
            if (!WorldRuntime::FindCatalogEntry(catalog, selector.rule_id, selector.source))
                return Fail(Code::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND, "计划历史来源缺实际规则定义", error);
        }
    }
    detail::WorldRuleBindings defaults;
    for (const auto& selected : inputs.defaults) {
        if (!selected.rule_id || defaults.contains(selected.rule_id) || selected.selection.valueless_by_exception())
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "目标默认规则重复或无效", error);
        detail::WorldRuleEntry entry;
        if (std::holds_alternative<WorldMigrationCapturedRuleSelection>(selected.selection)) {
            const auto& source = std::get<WorldMigrationCapturedRuleSelection>(selected.selection).source;
            const auto* captured_entry = WorldRuntime::FindCatalogEntry(captured.payload_->catalog, selected.rule_id, source);
            if (!captured_entry && plan.profile_evolution && !captured.payload_->catalog.enabled) {
                const auto live = captured.payload_->rules.find(selected.rule_id);
                if (live != captured.payload_->rules.end() && live->second && live->second->source == source) {
                    captured_entry = &live->second;
                    if (!WorldRuntime::FindCatalogEntry(catalog, selected.rule_id, source)) {
                        if (WorldRuntime::HasPublishedRuleConflict(catalog, selected.rule_id, source))
                            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "捕获默认改写已知发布版本", error);
                        code = add_catalog_entry(selected.rule_id, *captured_entry, "捕获默认加入目录超额");
                        if (code != Code::SUCCESS) return code;
                    }
                }
            }
            if (!captured_entry) return Fail(Code::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND, "目标默认缺确切捕获定义", error);
            entry = *captured_entry;
        } else {
            const auto& rule = std::get<WorldMigrationNewRuleSelection>(selected.selection).definition;
            if (!WorldRuntime::ValidRuleDefinition(rule, allow_empty_target) ||
                WorldRuntime::FindCatalogEntry(catalog, selected.rule_id, rule.source) ||
                WorldRuntime::HasPublishedRuleConflict(catalog, selected.rule_id, rule.source))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "目标新定义覆盖已封闭来源或改写已知发布版本", error);
            entry = std::make_shared<const RuleDefinition>(rule);
            code = add_catalog_entry(selected.rule_id, entry, "目标新规则目录、字节或回调超额");
            if (code != Code::SUCCESS) return code;
        }
        defaults.emplace(selected.rule_id, entry);
    }
    if (plan.profile_evolution) {
        if (!captured.payload_->catalog.enabled) {
            for (const auto& selector : plan.old_rules) {
                if (WorldRuntime::FindCatalogEntry(catalog, selector.rule_id, selector.source)) continue;
                const auto live = captured.payload_->rules.find(selector.rule_id);
                if (live != captured.payload_->rules.end() && live->second && live->second->source == selector.source) {
                    if (WorldRuntime::HasPublishedRuleConflict(catalog, selector.rule_id, selector.source))
                        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "捕获默认与历史版本冲突", error);
                    code = add_catalog_entry(selector.rule_id, live->second, "捕获历史加入目录超额");
                    if (code != Code::SUCCESS) return code;
                }
            }
        }
        for (const auto& selector : plan.old_rules) {
            if (!WorldRuntime::FindCatalogEntry(catalog, selector.rule_id, selector.source))
                return Fail(Code::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND, "计划历史来源缺实际规则定义", error);
        }
        code = CheckRuleBudget(catalog, options, error, allow_empty_target);
        if (code != Code::SUCCESS) return code;
    }
    // 检查点不含默认规则；同配置同双版本的完整no-op还须保留确切共享实现。
    if (plan.source_context.profile == plan.target_context.profile &&
        plan.source_context.definition_version == plan.target_context.definition_version &&
        plan.source_context.time_domain_version == plan.target_context.time_domain_version &&
        defaults != captured.payload_->rules)
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "同版本迁移改变默认规则集合或实际定义", error);
    const auto find_exact = [&](ActionId action_id) -> const WorldMigrationExactActivePolicy* {
        const auto& policies = plan.declaration_evolution ? plan.declaration_evolution->exact_active_policies :
            plan.profile_evolution->exact_active_policies;
        const auto found = std::find_if(policies.begin(), policies.end(), [action_id](const auto& item) {
            return item.action.value == action_id;
        });
        return found == policies.end() ? nullptr : &*found;
    };
    for (const auto& [id, active] : captured.Checkpoint()->active_actions) {
        (void)id;
        if (plan.declaration_evolution) {
            const auto* original = WorldRuntime::FindActiveRule(captured.payload_->rules, captured.payload_->catalog,
                captured.payload_->dispatch, captured.Checkpoint()->profile, active);
            const auto* retained = WorldRuntime::FindCatalogEntry(catalog, active.request.rule_id, active.rule_source);
            if (!original || !*original || (*original)->source != active.rule_source || !retained || *retained != *original)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "保留活动未复用实际旧共享实现", error);
        } else if (plan.profile_evolution) {
            const auto* exact = find_exact(active.action_id);
            const auto* original = WorldRuntime::FindActiveRule(captured.payload_->rules, captured.payload_->catalog,
                captured.payload_->dispatch, captured.Checkpoint()->profile, active);
            if (!exact || !original || !*original)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "保留活动缺少实际源或策略匹配", error);
            if (captured.Checkpoint()->profile == WorldRuntimeProfile::RELATIONS && (*original)->source != active.rule_source)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "保留活动未复用实际旧共享实现", error);
            if ((*original)->source != exact->source &&
                !(source_scalar && (*original)->source.IsAbsent()))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "保留活动来源与计划策略不符", error);
            const auto* retained = WorldRuntime::FindCatalogEntry(catalog, active.request.rule_id, exact->source);
            if (!retained || !*retained)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "保留活动缺少完整目标目录条目", error);
            if (!((*original)->source.IsAbsent() && exact->source.IsValid()) && *retained != *original)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "保留活动未复用实际旧共享实现", error);
            if (target_scalar) {
                const auto rule = defaults.find(active.request.rule_id);
                if (rule == defaults.end() || !rule->second || rule->second != *retained)
                    return Fail(Code::ERR_WORLD_ACTION_STATE_CONFLICT, "标量目标默认与保留活动行动实现冲突", error);
            }
        } else {
            const auto rule = defaults.find(active.request.rule_id);
            if (rule == defaults.end() || rule->second->source != active.rule_source)
                return Fail(Code::ERR_WORLD_ACTION_STATE_CONFLICT, "目标默认与保留活动行动实现冲突", error);
        }
    }
    if (plan.declaration_evolution || plan.profile_evolution) {
        const auto& expected = plan.declaration_evolution ? plan.declaration_evolution->target_defaults :
            plan.profile_evolution->target_defaults;
        if (defaults.size() != expected.size())
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "目标默认与计划数量不符", error);
        for (const auto& selector : expected) {
            const auto found = defaults.find(selector.rule_id);
            if (found == defaults.end() || !found->second || found->second->source != selector.source)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "目标默认与计划完整来源不符", error);
        }
    }
    for (const auto& [key, entry] : catalog.entries) {
        const auto current = captured.payload_->rules.find(key.rule_id);
        const auto selected = defaults.find(key.rule_id);
        const bool is_default = selected != defaults.end() && selected->second == entry;
        const auto origin = current != captured.payload_->rules.end() && current->second == entry ?
            WorldMigrationRuleOrigin::LIVE_DEFAULT :
            (WorldRuntime::FindCatalogEntry(captured.payload_->catalog, key.rule_id, key.source) ? WorldMigrationRuleOrigin::CAPTURED_CATALOG :
                (std::find(plan.old_rules.begin(), plan.old_rules.end(), WorldMigrationRuleSelector{key.rule_id, key.source}) != plan.old_rules.end() ?
                    WorldMigrationRuleOrigin::HOST_HISTORICAL : WorldMigrationRuleOrigin::HOST_NEW));
        report->rules.push_back({{key.rule_id, key.source}, origin, is_default});
    }
    output_catalog->Swap(catalog);
    output_defaults->swap(defaults);
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CheckReservations(const WorldCheckpoint& target, WorldMigrationExecutionReport* report, std::string* error) {
    auto refunded = target.entities;
    for (const auto& [id, active] : target.active_actions) {
        (void)id;
        std::vector<StateMutation> releases(0);
        auto code = WorldRuntime::BuildReservationRelease(active.reservations, &releases, error);
        if (code != Code::SUCCESS) return code;
        code = WorldRuntime::ApplyMutations(refunded, releases, error);
        if (code != Code::SUCCESS) return code;
        ++report->reservation_actions_checked;
    }
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::RunQueries(const WorldMigrationExecution::Registry& registry, const WorldMigrationPlanDocument& plan,
        const WorldCheckpoint& source, const WorldCheckpoint& target, WorldMigrationQueryRun run,
        WorldMigrationExecution::Payload& p, WorldMigrationExecution::ResultBudget* budget, std::string* error) {
    auto* report = &p.report;
    for (const auto& query : plan.queries) {
        const u8 kind = migration_detail::QueryKind(query.subject);
        if (kind == 0) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "迁移查询用途无效", error);
        if (kind >= 3) {
            if (!QueryApplies(query, run)) continue;
            const auto code = RunTypedQuery(registry, plan, source, target, query, run, p, budget, error);
            if (code != Code::SUCCESS) return code;
            continue;
        }
        if (std::holds_alternative<WorldMigrationFieldExpectation>(query.subject)) {
            const auto& expected = std::get<WorldMigrationFieldExpectation>(query.subject);
            if ((run == WorldMigrationQueryRun::SOURCE_RESTORED && expected.boundary != WorldMigrationQueryBoundary::SOURCE_CAPTURE) ||
                (run == WorldMigrationQueryRun::TARGET_RESTORED && expected.boundary != WorldMigrationQueryBoundary::TARGET_FIRST)) continue;
        }
        std::optional<WorldMigrationQueryValue> result;
        const auto code = Execute<WorldMigrationQueryExecutor>(registry, query.reference,
            [&](const auto& executor) { return executor.execute(source, target, query, &result, error); },
            report, WorldMigrationExecutionUse::QUERY, error);
        if (code != Code::SUCCESS) return code;
        if (!result) return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "迁移查询未交付类型化结果", error);
        if (std::holds_alternative<WorldMigrationFieldExpectation>(query.subject)) {
            const auto& expected = std::get<WorldMigrationFieldExpectation>(query.subject);
            const auto& state = expected.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? source : target;
            if (!migration_detail::FieldQuery(state, expected) || result->value != expected.expected ||
                result->state != (expected.expected ? WorldMigrationQueryState::VALUE : WorldMigrationQueryState::ABSENT))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际查询结果、发行实体或计划期望不符", error);
        } else if (result->state != WorldMigrationQueryState::PRESERVED || result->value ||
            !(plan.profile_evolution ? migration_detail::PreservedProfileHistory(plan, source, target) :
                migration_detail::PreservedPair(source, target))) {
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "迁移保留状态查询不符", error);
        }
        report->queries.push_back({query.reference, run, *result});
    }
    return Code::SUCCESS;
}

bool WorldMigrationExecution::QueryApplies(const WorldMigrationQuery& query, WorldMigrationQueryRun run) noexcept {
    if (std::holds_alternative<WorldMigrationActiveExpectation>(query.subject))
        return run == WorldMigrationQueryRun::TARGET_RESTORED;
    const auto* declaration = std::get_if<WorldMigrationDeclarationExpectation>(&query.subject);
    const auto* limits = std::get_if<WorldMigrationLimitsExpectation>(&query.subject);
    if (!declaration && !limits) return true;
    const auto boundary = declaration ? declaration->boundary : limits->boundary;
    return run == WorldMigrationQueryRun::PREPARED ||
        (run == WorldMigrationQueryRun::SOURCE_RESTORED && boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE) ||
        (run == WorldMigrationQueryRun::TARGET_RESTORED && boundary == WorldMigrationQueryBoundary::TARGET_FIRST);
}

WorldMigrationExecution::Code WorldMigrationExecution::MeasureTypedValue(const WorldMigrationTypedQueryValue& value, const RelationLimits* limits,
        WorldMigrationExecution::ResultBudget* budget, std::string* error) {
    if (value.value.valueless_by_exception())
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询结果类型无效", error);
    u8 tag = 0;
    if (std::holds_alternative<RelationTypeDefinition>(value.value)) tag = 1;
    else if (std::holds_alternative<RelationLimits>(value.value)) tag = 2;
    else if (std::holds_alternative<WorldMigrationPreservedMarker>(value.value)) tag = 3;
    else if (std::holds_alternative<WorldMigrationActiveProbeResult>(value.value)) tag = 4;
    WorldMigrationCodecOptions options;
    options.max_payload_bytes = budget->typed_bytes;
    options.max_total_entries = budget->entries;
    migration_detail::Writer writer(options);
    bool valid = writer.Atom(static_cast<u8>(value.state)) && writer.Atom(tag);
    if (valid && tag == 1) valid = limits != nullptr && writer.UseEntries(1) &&
        migration_detail::RelationDefinitionPayload(writer, std::get<RelationTypeDefinition>(value.value), *limits);
    else if (valid && tag == 2) valid = limits != nullptr &&
        migration_detail::RelationLimitsPayload(writer, std::get<RelationLimits>(value.value));
    else if (valid && tag == 4) valid =
        migration_detail::ActiveProbePayload(writer, std::get<WorldMigrationActiveProbeResult>(value.value),
            limits ? limits->max_effects_per_settlement : 0u);
    if (!valid) return Fail(writer.Error() == Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED ?
        Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED : Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
        "查询实际值容量或完整形状不符", error);
    budget->entries -= writer.EntriesUsed();
    budget->typed_bytes -= writer.Size();
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::RunTypedQuery(const WorldMigrationExecution::Registry& registry, const WorldMigrationPlanDocument& plan,
        const WorldCheckpoint& source, const WorldCheckpoint& target, const WorldMigrationQuery& query,
        WorldMigrationQueryRun run, WorldMigrationExecution::Payload& p, WorldMigrationExecution::ResultBudget* budget, std::string* error) {
    const auto* declaration = std::get_if<WorldMigrationDeclarationExpectation>(&query.subject);
    const auto* limits = std::get_if<WorldMigrationLimitsExpectation>(&query.subject);
    const auto* active = std::get_if<WorldMigrationActiveExpectation>(&query.subject);
    const bool preserved = std::holds_alternative<WorldMigrationDeclarationPreservedState>(query.subject);
    if ((!plan.declaration_evolution && !plan.profile_evolution) ||
        (!declaration && !limits && !active && !preserved) ||
        (preserved && !plan.declaration_evolution))
        return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "类型化查询不适用当前计划", error);
    const auto boundary = declaration ? declaration->boundary :
        (limits ? limits->boundary : WorldMigrationQueryBoundary::TARGET_FIRST);
    const auto& state = boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? source : target;
    const bool allows_absent_relations = plan.profile_evolution &&
        ((declaration && !declaration->expected) || active);
    if (!state.relations.IsPresent() && !allows_absent_relations)
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "类型化查询缺实际关系状态", error);
    std::vector<u8> base_bytes(0);
    if (active) {
        const auto& expected = active->expected;
        const auto found = target.active_actions.find(expected.action.value);
        const bool matching_provenance = target.profile == WorldRuntimeProfile::RELATIONS ?
            (found != target.active_actions.end() && found->second.rule_source == expected.rule_source) :
            (found != target.active_actions.end() && found->second.rule_source.IsAbsent());
        if (found == target.active_actions.end() ||
            migration_detail::ActiveAddress(target, found->second) != expected.action.address ||
            found->second.request.rule_id != expected.rule_id || !matching_provenance)
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "探测强活动键与目标首边界不符", error);
        auto code = WorldCheckpointCodec::Encode(target, &base_bytes, error);
        if (code != Code::SUCCESS) return code;
        if (base_bytes.size() != expected.base_checkpoint_bytes || SHA256::Hash(base_bytes) != expected.base_checkpoint_sha256)
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "探测base未绑定完整目标首字节", error);
    }
    std::optional<WorldMigrationTypedQueryValue> result;
    const auto code = Execute<WorldMigrationTypedQueryExecutor>(registry, query.reference,
        [&](const auto& executor) {
            auto status = executor.execute(source, target, query, &result, error);
            if (status != Code::SUCCESS) return status;
            if (!result || result->value.valueless_by_exception())
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询未交付完整类型化值", error);
            const auto value_state = result->state;
            const bool shape = declaration ?
                (declaration->expected ? value_state == WorldMigrationQueryState::VALUE &&
                    std::holds_alternative<RelationTypeDefinition>(result->value) :
                    value_state == WorldMigrationQueryState::ABSENT && std::holds_alternative<std::monostate>(result->value)) :
                (limits ? value_state == WorldMigrationQueryState::VALUE && std::holds_alternative<RelationLimits>(result->value) :
                    (preserved ? value_state == WorldMigrationQueryState::PRESERVED &&
                        std::holds_alternative<WorldMigrationPreservedMarker>(result->value) :
                        value_state == WorldMigrationQueryState::VALUE && std::holds_alternative<WorldMigrationActiveProbeResult>(result->value)));
            if (!shape) return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询成功值状态或类型不符", error);
            if (limits && std::get<RelationLimits>(result->value).schema_version != 1)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询Limits与实际配置版本不符", error);
            if (active && std::get<WorldMigrationActiveProbeResult>(result->value).probe_schema != 1)
                return Fail(Code::ERR_WORLD_MIGRATION_VERSION, "活动探测结果版本未支持", error);
            const RelationLimits* state_limits = state.relations.IsPresent() ? &state.relations.Get()->options.limits : nullptr;
            return MeasureTypedValue(*result, state_limits, budget, error);
        }, &p.report, WorldMigrationExecutionUse::TYPED_QUERY, error);
    if (code != Code::SUCCESS) return code;
    WorldMigrationTypedQueryValue verified;
    if (declaration) {
        if (!state.relations.IsPresent()) {
            if (declaration->expected)
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "标量状态不存在关系声明", error);
            verified.state = WorldMigrationQueryState::ABSENT;
        } else {
            const auto& types = state.relations.Get()->options.types;
            const auto found = types.find(declaration->type);
            if (declaration->expected) {
                if (found == types.end() || found->second != *declaration->expected ||
                    std::get<RelationTypeDefinition>(result->value) != found->second)
                    return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询完整声明与计划及实际值不符", error);
                verified.state = WorldMigrationQueryState::VALUE;
                verified.value = found->second;
            } else {
                if (found != types.end())
                    return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询声明缺失与完整键不符", error);
                verified.state = WorldMigrationQueryState::ABSENT;
            }
        }
    } else if (limits) {
        const auto& actual = state.relations.Get()->options.limits;
        if (actual != limits->expected || std::get<RelationLimits>(result->value) != actual)
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "查询完整Limits与计划及实际值不符", error);
        verified.state = WorldMigrationQueryState::VALUE;
        verified.value = actual;
    } else if (preserved) {
        if (!migration_detail::DeclarationOptionsPreserved(source.relations.Get()->options, target.relations.Get()->options) ||
            !migration_detail::BoundPlan(plan, source, target))
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "声明演化查询未保留完整实际边界", error);
        verified.state = WorldMigrationQueryState::PRESERVED;
        verified.value = WorldMigrationPreservedMarker{};
    } else {
        if (std::get<WorldMigrationActiveProbeResult>(result->value) != active->expected)
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "宿主探测与完整计划期望不符", error);
        WorldMigrationActiveProbeResult actual;
        const auto status = ExecuteProbe(active->expected, target, base_bytes, p, &actual, error);
        if (status != Code::SUCCESS) return status;
        if (actual != active->expected)
            return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "真实旧活动探测与宿主及计划不符", error);
        verified.state = WorldMigrationQueryState::VALUE;
        verified.value = actual;
    }
    p.report.typed_queries.push_back({query.reference, run, verified});
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::ExecuteProbe(const WorldMigrationActiveProbeResult& expected, const WorldCheckpoint& target,
        std::span<const u8> base_bytes, const WorldMigrationExecution::Payload& p, WorldMigrationActiveProbeResult* output, std::string* error) {
    std::unique_ptr<WorldRuntime> runtime;
    auto code = WorldRuntime::CreateWithCatalog(target, p.target_defaults, p.target_catalog, p.target_dispatch, &runtime, error);
    if (code != Code::SUCCESS) return code;
    WorldMigrationActiveProbeResult actual;
    actual.scenario = expected.scenario;
    actual.action = expected.action;
    actual.rule_id = expected.rule_id;
    actual.rule_source = expected.rule_source;
    actual.base_checkpoint_bytes = base_bytes.size();
    actual.base_checkpoint_sha256 = SHA256::Hash(base_bytes);
    for (const auto& input : expected.steps) {
        const auto receipt = runtime->AdvanceLongAction(expected.action.value, input.requested_state, input.requested_time, 0);
        if (receipt.error_code != Code::SUCCESS) return receipt.error_code;
        const auto after = runtime->ExportCheckpoint();
        code = WorldRuntime::CheckCheckpoint(after, error);
        if (code != Code::SUCCESS) return code;
        std::vector<u8> bytes(0);
        code = WorldCheckpointCodec::Encode(after, &bytes, error);
        if (code != Code::SUCCESS) return code;
        actual.steps.push_back({input.requested_state, input.requested_time, receipt,
            migration_detail::Context(after), static_cast<u64>(bytes.size()), SHA256::Hash(bytes)});
    }
    *output = actual;
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::VerifyRecovery(const WorldMigrationExecution::Registry& registry, const WorldMigrationPlanDocument& plan, WorldMigrationExecution::Payload& p,
        WorldMigrationExecution::ResultBudget* budget, const WorldMigrationExecutionOptions& options, std::string* error) {
    std::optional<WorldCheckpoint> recovered;
    auto code = Execute<WorldMigrationRecoveryExecutor>(registry, plan.recovery,
        [&](const auto& executor) { return executor.execute(p.source.CheckpointBytes(), plan, &recovered, error); },
        &p.report, WorldMigrationExecutionUse::RECOVERY, error);
    if (code != Code::SUCCESS) return code;
    if (!recovered || *recovered != *p.captured.Checkpoint())
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "实际原档恢复未交付完整源状态", error);
    std::unique_ptr<WorldRuntime> source_runtime;
    auto source_catalog = p.captured.payload_->catalog;
    const bool upgraded_source = plan.declaration_evolution || plan.profile_evolution;
    if (!upgraded_source) {
        source_catalog.enabled = true;
        source_catalog.max_entries = p.target_catalog.max_entries;
        source_catalog.max_callbacks = p.target_catalog.max_callbacks;
        source_catalog.max_source_bytes = p.target_catalog.max_source_bytes;
    }
    for (const auto& rule : plan.old_rules) {
        const auto* entry = WorldRuntime::FindCatalogEntry(p.target_catalog, rule.rule_id, rule.source);
        if (!entry) return Fail(Code::ERR_WORLD_MIGRATION_REFERENCE_NOT_FOUND, "独立源恢复缺确切历史条目", error);
        source_catalog.entries.emplace(detail::WorldRuleCatalogKey{rule.rule_id, rule.source}, *entry);
    }
    if (upgraded_source) {
        code = CheckRuleBudget(source_catalog, options, error,
            p.captured.Checkpoint()->profile == WorldRuntimeProfile::SCALAR);
        if (code != Code::SUCCESS) return code;
    }
    code = upgraded_source ? CreateCapturedSource(*recovered, p.captured, source_catalog, &source_runtime,
            plan.profile_evolution.has_value(), error) :
        WorldRuntime::CreateWithCatalog(*recovered, p.captured.payload_->rules, source_catalog,
            p.captured.payload_->dispatch, &source_runtime, error);
    if (code != Code::SUCCESS) return code;
    const auto source_checkpoint = source_runtime->ExportCheckpoint();
    if (source_checkpoint != *p.captured.Checkpoint())
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "原档独立源实例恢复不符", error);
    code = ReplayCachedRequests(*source_runtime, source_checkpoint, &p.report.replayed_source_requests, error);
    if (code != Code::SUCCESS) return code;
    if (source_runtime->dispatch_ != p.captured.payload_->dispatch ||
        !SameInstallation(source_runtime->catalog_, source_runtime->rules_, source_catalog, p.captured.payload_->rules))
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "独立源恢复未保留真实安装", error);
    code = RunQueries(registry, plan, source_checkpoint, p.target, WorldMigrationQueryRun::SOURCE_RESTORED, p, budget, error);
    if (code != Code::SUCCESS) return code;
    p.report.source_restored = true;
    std::unique_ptr<WorldRuntime> target_runtime;
    code = WorldRuntime::CreateWithCatalog(p.target, p.target_defaults, p.target_catalog, p.target_dispatch, &target_runtime, error);
    if (code != Code::SUCCESS) return code;
    const auto target_checkpoint = target_runtime->ExportCheckpoint();
    if (target_checkpoint != p.target) return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "独立目标首边界恢复不符", error);
    if (target_runtime->dispatch_ != p.target_dispatch ||
        !SameInstallation(target_runtime->catalog_, target_runtime->rules_, p.target_catalog, p.target_defaults))
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "独立目标恢复未保留真实安装", error);
    code = ReplayCachedRequests(*target_runtime, target_checkpoint, &p.report.replayed_target_requests, error);
    if (code != Code::SUCCESS) return code;
    code = RunQueries(registry, plan, *p.source.Checkpoint(), target_checkpoint, WorldMigrationQueryRun::TARGET_RESTORED, p, budget, error);
    if (code != Code::SUCCESS) return code;
    p.report.target_restored = true;
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::CreateCapturedSource(const WorldCheckpoint& checkpoint, const WorldMigrationCapture& captured,
        const detail::WorldRuleCatalog& supplied_catalog, std::unique_ptr<WorldRuntime>* output,
        bool profile_evolution, std::string* error) {
    const auto& fixed = *captured.payload_;
    const bool scalar = checkpoint.profile == WorldRuntimeProfile::SCALAR;
    const bool bindings_ok = (!profile_evolution || supplied_catalog.enabled) ?
        WorldRuntime::CatalogMatchesBindings(supplied_catalog, fixed.rules, checkpoint.profile) :
        std::all_of(fixed.rules.begin(), fixed.rules.end(), [scalar](const auto& row) {
            return row.second && WorldRuntime::ValidRuleDefinition(*row.second, scalar);
        });
    if (checkpoint != fixed.checkpoint || supplied_catalog.enabled != fixed.catalog.enabled ||
        supplied_catalog.max_entries != fixed.catalog.max_entries || supplied_catalog.max_callbacks != fixed.catalog.max_callbacks ||
        supplied_catalog.max_source_bytes != fixed.catalog.max_source_bytes ||
        !bindings_ok ||
        !WorldRuntime::CatalogResolvesCheckpoint(supplied_catalog, checkpoint))
        return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "独立源恢复与捕获安装不符", error);
    if (supplied_catalog.enabled && !WorldRuntime::CatalogWithinCapacity(supplied_catalog))
        return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "独立源恢复超出原目录额度", error);
    const auto validation = WorldRuntime::CheckCheckpoint(checkpoint, error);
    if (validation != Code::SUCCESS) return validation;
    auto candidate = checkpoint.profile == WorldRuntimeProfile::RELATIONS ?
        std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
            checkpoint.definition_version, checkpoint.time_domain_version, checkpoint.relations.Get()->options) :
        std::make_unique<WorldRuntime>(checkpoint.address, checkpoint.time_domain, checkpoint.time,
            checkpoint.definition_version, checkpoint.time_domain_version);
    auto defaults = fixed.rules;
    auto catalog = supplied_catalog;
    candidate->rules_.swap(defaults);
    candidate->catalog_.Swap(catalog);
    candidate->dispatch_ = fixed.dispatch;
    const auto code = candidate->RestoreCheckpoint(checkpoint, error);
    if (code != Code::SUCCESS) return code;
    output->swap(candidate);
    return Code::SUCCESS;
}

WorldMigrationExecution::Code WorldMigrationExecution::ReplayCachedRequests(WorldRuntime& runtime, const WorldCheckpoint& checkpoint, u64* count, std::string* error) {
    for (const auto& [key, cached] : checkpoint.receipts) {
        (void)key;
        const auto receipt = cached.kind == RequestKind::SUBMIT_ACTION ? runtime.SubmitAction(cached.request) :
            (cached.kind == RequestKind::START_LONG_ACTION ? runtime.StartLongAction(cached.request) :
                runtime.AdvanceLongAction(cached.request.action_id, cached.request.requested_state,
                    cached.request.at_time, cached.request.request_id));
        if (receipt != cached.receipt) return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "恢复后旧请求回执不符", error);
        ++*count;
    }
    return runtime.ExportCheckpoint() == checkpoint ? Code::SUCCESS :
        Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "恢复后重复请求改变完整状态", error);
}

} // namespace worldloom::kernel
