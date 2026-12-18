#pragma once

#include <worldloom/kernel/world_migration.hpp>

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace worldloom::tests::migration {
using namespace kernel;
inline void Must(bool ok) { if (!ok) throw std::runtime_error("迁移真实夹具前置失败"); }
inline WorldMigrationNamedKey Key(const char* name) { return {1, "migration-fixture", name}; }
inline WorldMigrationReference Ref(const char* name) {
    WorldMigrationReference reference;
    reference.key = Key(name); reference.version = 1;
    reference.spec_sha256 = SHA256::Hash(std::string_view(name));
    return reference;
}
inline RelationOptions Options() {
    RelationOptions options;
    options.limits.source = {"migration-budget", 1, 8300};
    RelationTypeDefinition type;
    type.key = {100, 1}; type.meaning = "物件归属"; type.source = {"migration-ownership", 1, 8301};
    type.roles = {{1, "物件", 1, 1, true}, {2, "持有者", 1, 1, false}};
    type.attributes = {{8, {8, PropertyValueKind::TEXT, true, "移交记录", ""}}};
    options.types.emplace(type.key, type);
    return options;
}
inline RuleImplementationSource RuleSource(u64 version = 1) {
    return {std::string("rule\0\xff", 6), version, 8310 + version};
}
inline ActionRequest Request(WorldRuntime& runtime, RuleId rule, u64 key) {
    ActionRequest r;
    r.address = runtime.GetAddress(); r.actor = {2}; r.target = {1}; r.rule_id = rule; r.request_id = key;
    r.parameters = std::string("request\0\xfe", 9);
    return r;
}
inline void BindCounter(WorldRuntime& runtime, u64 version) {
    Must(runtime.RegisterRule(11, [](const ActionSnapshot& view) {
        ActionEvaluation evaluation; evaluation.state = ActionState::COMPLETED;
        evaluation.mutations = {{view.request.target, 2, MutationOp::ADD, PropertyValue(u64{1})}};
        return evaluation;
    }, RuleSource(version)) == ErrorCode::SUCCESS);
}
inline void BindLong(WorldRuntime& runtime) {
    Must(runtime.RegisterRule(12, [](const ActionSnapshot& view) {
        ActionEvaluation evaluation; evaluation.state = view.request.requested_state;
        if (view.request.action_id == 0)
            evaluation.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        return evaluation;
    }, {"migration-long", 1, 8320}) == ErrorCode::SUCCESS);
}
inline std::unique_ptr<WorldRuntime> Source(bool active = true, bool branch = false, bool empty = false) {
    auto runtime = std::make_unique<WorldRuntime>(WorldAddress{995, 1}, 7, -17, 2, 3, Options());
    if (empty) return runtime;
    std::string bytes(260, 'x'); bytes[0] = '\0'; bytes[1] = static_cast<char>(0xff);
    Must(runtime->CreateEntity({1}, {{0, PropertyValue(true)}, {1, PropertyValue(i64{1000})},
        {2, PropertyValue(u64{7})}, {3, PropertyValue(-0.0)}, {4, PropertyValue(bytes)}, {5, PropertyValue("旧字段")}}).error_code == ErrorCode::SUCCESS);
    Must(runtime->CreateEntity({2}, {{1, PropertyValue(i64{40})}}).error_code == ErrorCode::SUCCESS);
    Must(runtime->RegisterRule(10, [](const ActionSnapshot& view) {
        ActionEvaluation evaluation; evaluation.state = ActionState::COMPLETED;
        RelationFactSpec spec; spec.type = {100, 1}; spec.endpoints = {{1, {1}}, {2, {2}}};
        spec.attributes = {{8, PropertyValue(std::string(200, 'r'))}}; spec.begin = view.time;
        evaluation.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return evaluation;
    }, {"migration-rel", 1, 8330}) == ErrorCode::SUCCESS);
    Must(runtime->SubmitAction(Request(*runtime, 10, 100)).Succeeded());
    BindCounter(*runtime, 1); Must(runtime->SubmitAction(Request(*runtime, 11, 101)).Succeeded());
    BindCounter(*runtime, 2); Must(runtime->SubmitAction(Request(*runtime, 11, 102)).Succeeded());
    if (active) {
        BindLong(*runtime);
        const auto started = runtime->StartLongAction(Request(*runtime, 12, 103));
        Must(started.Succeeded());
        Must(runtime->AdvanceLongAction(started.action_id, ActionState::WAITING, -16, 104).Succeeded());
    }
    if (branch) {
        std::unique_ptr<WorldRuntime> child;
        Must(runtime->CloneForBranch({995, 2}, &child) == ErrorCode::SUCCESS);
        runtime.swap(child);
    }
    return runtime;
}
inline void Capture(const WorldCheckpoint& checkpoint, WorldMigrationSource* output, bool journal = false,
    u64 repetitions = 1, bool tail = false) {
    std::vector<u8> bytes;
    Must(WorldCheckpointCodec::Encode(checkpoint, &bytes) == ErrorCode::SUCCESS);
    if (!journal) { Must(WorldMigrationSourceCapture::CaptureCheckpoint(bytes, output) == ErrorCode::SUCCESS); return; }
    std::vector<u8> frames;
    for (u64 i = 0; i < repetitions; ++i) Must(WorldEventJournal::Append(checkpoint.revision, bytes, &frames) == ErrorCode::SUCCESS);
    if (tail) { frames.push_back('W'); frames.push_back('L'); }
    Must(WorldMigrationSourceCapture::CaptureJournal(frames, output) == ErrorCode::SUCCESS);
}
inline void AddRule(std::vector<WorldMigrationRuleSelector>& rules, RuleId id, const RuleImplementationSource& source) {
    WorldMigrationRuleSelector selector; selector.rule_id = id; selector.source = source;
    rules.push_back(selector);
}
inline void Query(WorldMigrationPlanDocument& plan, const WorldMigrationFieldSelector& field,
    const std::optional<PropertyValue>& value, const char* name) {
    WorldMigrationQuery query; query.reference = Ref(name);
    WorldMigrationFieldExpectation expected; expected.field = field; expected.expected = value;
    query.subject = expected; plan.queries.push_back(query);
}
inline void Plan(const WorldMigrationSource& source, const WorldCheckpoint& target, WorldMigrationPlanDocument* output) {
    WorldMigrationPlanDocument plan;
    plan.key = Key("plan"); plan.version = 1; plan.source_key = Key("source"); plan.target_key = Key("target");
    const auto& descriptor = *source.Describe();
    plan.source_context = {descriptor.schema_version, descriptor.profile, descriptor.address, descriptor.time_domain,
        descriptor.definition_version, descriptor.time_domain_version, descriptor.revision, descriptor.time};
    plan.source_bytes = {descriptor.checkpoint_bytes, descriptor.complete_prefix_bytes, descriptor.actual_bytes,
        descriptor.checkpoint_sha256, descriptor.complete_prefix_sha256, descriptor.actual_sha256};
    plan.target_context = {target.schema_version, target.profile, target.address, target.time_domain,
        target.definition_version, target.time_domain_version, target.revision, target.time};
    plan.converter = Ref("converter"); plan.recovery = Ref("recovery");
    for (const auto& [id, entity] : source.Checkpoint()->entities) {
        const IssuedEntityIdentity key{entity.born.address, id.value};
        plan.entities.push_back({key, key});
        for (const auto& [field, value] : entity.fields) {
            WorldMigrationFieldMapping mapping;
            mapping.source = WorldMigrationFieldSelector{key, field}; mapping.source_value = value;
            const auto found = target.entities.at(id).fields.find(field);
            mapping.meaning_before = "原字段";
            if (found == target.entities.at(id).fields.end()) mapping.operation = WorldMigrationFieldOperation::REMOVE;
            else {
                mapping.target = *mapping.source; mapping.target_value = found->second; mapping.meaning_after = "原字段";
                if (value != found->second) {
                    mapping.operation = WorldMigrationFieldOperation::CONVERT;
                    mapping.conversion_policy = WorldMigrationConversionPolicy::SOURCE_ARCHIVE_ONLY;
                    mapping.meaning_after = "转换字段";
                }
            }
            if (mapping.operation != WorldMigrationFieldOperation::KEEP) {
                WorldMigrationLoss loss;
                loss.kind = mapping.operation == WorldMigrationFieldOperation::REMOVE ? WorldMigrationLossKind::CURRENT_FIELD_REMOVED :
                    WorldMigrationLossKind::CURRENT_FIELD_MEANING_CHANGED;
                loss.source = *mapping.source; loss.source_value = value; loss.meaning = "原字段"; loss.reason = "版本字段变化";
                plan.losses.push_back(loss);
                const std::string name = "field-" + std::to_string(id.value) + "-" + std::to_string(field);
                Query(plan, *mapping.source, mapping.target_value, name.c_str());
            }
            plan.fields.push_back(mapping);
        }
    }
    for (const auto& [id, entity] : target.entities) for (const auto& [field, value] : entity.fields)
        if (!source.Checkpoint()->entities.at(id).fields.contains(field)) {
            WorldMigrationFieldMapping mapping; mapping.operation = WorldMigrationFieldOperation::ADD;
            mapping.target = WorldMigrationFieldSelector{{entity.born.address, id.value}, field}; mapping.target_value = value;
            mapping.meaning_after = "新增字段"; plan.fields.push_back(mapping);
            const auto name = "new-" + std::to_string(id.value) + "-" + std::to_string(field);
            Query(plan, *mapping.target, mapping.target_value, name.c_str());
        }
    for (const auto& [id, action] : source.Checkpoint()->actions) {
        (void)id;
        AddRule(plan.old_rules, action.request.rule_id, action.rule_source);
        for (const auto& phase : action.phases) AddRule(plan.old_rules, action.request.rule_id, phase.rule_source);
    }
    std::sort(plan.old_rules.begin(), plan.old_rules.end(), [](const auto& a, const auto& b) {
        if (a.rule_id != b.rule_id) return a.rule_id < b.rule_id;
        if (a.source.id != b.source.id) return a.source.id < b.source.id;
        return std::tie(a.source.version, a.source.content_fingerprint) < std::tie(b.source.version, b.source.content_fingerprint);
    });
    plan.old_rules.erase(std::unique(plan.old_rules.begin(), plan.old_rules.end()), plan.old_rules.end());
    for (const auto& [id, active] : source.Checkpoint()->active_actions) {
        WorldMigrationPendingAction row;
        row.action = {active.start_origin.address, id}; row.state = active.state;
        row.started_revision = active.started_revision; row.started_time = active.started_time; row.rule_source = active.rule_source;
        plan.pending.push_back(row);
    }
    WorldMigrationQuery preserved; preserved.reference = Ref("preserved"); preserved.subject = WorldMigrationPreservedState{};
    plan.queries.push_back(preserved);
    std::sort(plan.entities.begin(), plan.entities.end(), [](const auto& a, const auto& b) { return a.source < b.source; });
    std::sort(plan.fields.begin(), plan.fields.end(), [](const auto& a, const auto& b) {
        if (a.source.has_value() != b.source.has_value()) return a.source.has_value();
        return a.source ? *a.source < *b.source : *a.target < *b.target;
    });
    std::sort(plan.losses.begin(), plan.losses.end(), [](const auto& a, const auto& b) { return std::tie(a.source, a.kind) < std::tie(b.source, b.kind); });
    std::sort(plan.pending.begin(), plan.pending.end(), [](const auto& a, const auto& b) { return a.action < b.action; });
    std::sort(plan.queries.begin(), plan.queries.end(), [](const auto& a, const auto& b) { return a.reference.key.name < b.reference.key.name; });
    *output = plan;
}
inline void ChangedTarget(const WorldCheckpoint& source, WorldCheckpoint* output) {
    WorldCheckpoint candidate(source); ++candidate.definition_version;
    candidate.entities.at({1}).fields.at(3) = PropertyValue(0.0);
    candidate.entities.at({1}).fields.erase(5);
    candidate.entities.at({1}).fields.emplace(6, PropertyValue("新增内容"));
    output->Swap(candidate);
}
} // namespace worldloom::tests::migration
