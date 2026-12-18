#pragma once

#include <worldloom/kernel/world_migration_execution.hpp>
#include "world_migration_fixtures.hpp"

#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace worldloom::tests::migration_execution {
using namespace kernel;
namespace fixture = worldloom::tests::migration;

inline RuleDefinition Counter(u64 version, u64 amount = 1) {
    RuleDefinition definition;
    definition.source = fixture::RuleSource(version);
    definition.evaluator = [amount](const ActionSnapshot& view) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations = {{view.request.target, 2, MutationOp::ADD, PropertyValue(amount)}};
        return evaluation;
    };
    return definition;
}

inline ErrorCode TransformValue(const PropertyValue& source, std::optional<PropertyValue>* output) {
    const auto& value = source.StorageValue();
    if (std::holds_alternative<f64>(value)) output->emplace(-std::get<f64>(value));
    else if (std::holds_alternative<i64>(value)) {
        const i64 number = std::get<i64>(value);
        if (number > std::numeric_limits<i64>::max() / 2 || number < std::numeric_limits<i64>::min() / 2)
            return ErrorCode::ERR_WORLD_MUTATION_CONFLICT;
        output->emplace(number * 2);
    } else return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
    return ErrorCode::SUCCESS;
}

inline WorldMigrationExecutionRegistration Registration(const WorldMigrationReference& reference,
    const WorldMigrationExecutor& executor) {
    WorldMigrationExecutionRegistration result;
    result.reference = reference;
    result.specification.assign(reference.key.name.begin(), reference.key.name.end());
    result.executor = executor;
    return result;
}

inline WorldMigrationQueryExecutor QueryExecutor() {
    return {[](const WorldCheckpoint& source, const WorldCheckpoint& target, const WorldMigrationQuery& query,
        std::optional<WorldMigrationQueryValue>* output, std::string*) {
        WorldMigrationQueryValue actual;
        if (std::holds_alternative<WorldMigrationFieldExpectation>(query.subject)) {
            const auto& expected = std::get<WorldMigrationFieldExpectation>(query.subject);
            const auto& checkpoint = expected.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? source : target;
            const auto entity = checkpoint.entities.find(PersistentIdentity{expected.field.entity.value});
            if (entity == checkpoint.entities.end() || entity->second.born.address != expected.field.entity.address)
                return ErrorCode::ERR_WORLD_ENTITY_NOT_FOUND;
            const auto field = entity->second.fields.find(expected.field.field_id);
            actual.state = field == entity->second.fields.end() ? WorldMigrationQueryState::ABSENT : WorldMigrationQueryState::VALUE;
            if (field != entity->second.fields.end()) actual.value = field->second;
        } else {
            if (source.profile != WorldRuntimeProfile::RELATIONS || !source.relations.IsPresent() ||
                target.definition_version < source.definition_version || target.time_domain_version < source.time_domain_version)
                return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            WorldCheckpoint expected(source);
            const bool upgraded = target.definition_version != source.definition_version ||
                target.time_domain_version != source.time_domain_version;
            if (upgraded) {
                expected.definition_version = target.definition_version;
                expected.time_domain_version = target.time_domain_version;
                for (auto& [id, entity] : expected.entities) {
                    const auto found = target.entities.find(id);
                    if (found == target.entities.end()) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    entity.fields = found->second.fields;
                }
            }
            if (expected != target) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            actual.state = WorldMigrationQueryState::PRESERVED;
        }
        output->emplace(actual);
        return ErrorCode::SUCCESS;
    }};
}

inline WorldMigrationExecutionInputs Inputs(const WorldMigrationPlanDocument& plan, bool active = true) {
    WorldMigrationExecutionInputs inputs;
    WorldMigrationGlobalExecutor converter{[](const WorldCheckpoint& source, const WorldMigrationPlanDocument& document,
        std::optional<WorldCheckpoint>* output, std::string*) {
        WorldCheckpoint target(source);
        target.definition_version = document.target_context.definition_version;
        target.time_domain_version = document.target_context.time_domain_version;
        for (const auto& field : document.fields) {
            if (field.operation == WorldMigrationFieldOperation::CONVERT) {
                const auto original = source.entities.at({field.source->entity.value}).fields.at(field.source->field_id);
                std::optional<PropertyValue> converted;
                const auto code = TransformValue(original, &converted);
                if (code != ErrorCode::SUCCESS) return code;
                if (*field.target != *field.source) target.entities.at({field.source->entity.value}).fields.erase(field.source->field_id);
                target.entities.at({field.target->entity.value}).fields.insert_or_assign(field.target->field_id, *converted);
            } else if (field.operation == WorldMigrationFieldOperation::REMOVE) {
                target.entities.at({field.source->entity.value}).fields.erase(field.source->field_id);
            } else if (field.operation == WorldMigrationFieldOperation::ADD) {
                target.entities.at({field.target->entity.value}).fields.emplace(field.target->field_id, PropertyValue("新增内容"));
            }
        }
        output->emplace(target);
        return ErrorCode::SUCCESS;
    }};
    inputs.registrations.push_back(Registration(plan.converter, converter));
    WorldMigrationRecoveryExecutor recovery{[](std::span<const u8> bytes, const WorldMigrationPlanDocument&,
        std::optional<WorldCheckpoint>* output, std::string* error) {
        WorldCheckpoint restored;
        const auto code = WorldCheckpointCodec::Decode(bytes, &restored, error);
        if (code == ErrorCode::SUCCESS) output->emplace(restored);
        return code;
    }};
    inputs.registrations.push_back(Registration(plan.recovery, recovery));
    for (const auto& query : plan.queries) inputs.registrations.push_back(Registration(query.reference, QueryExecutor()));
    for (const auto& field : plan.fields) {
        if (field.converter) {
            WorldMigrationFieldExecutor local{[](const std::optional<PropertyValue>& source, const WorldMigrationFieldMapping& field,
                std::optional<WorldMigrationFieldValue>* output, std::string*) {
                WorldMigrationFieldValue result;
                if (field.operation == WorldMigrationFieldOperation::KEEP) result.value = source;
                else if (field.operation == WorldMigrationFieldOperation::ADD) result.value = PropertyValue("新增内容");
                else if (field.operation == WorldMigrationFieldOperation::CONVERT) {
                    if (!source) return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
                    const auto code = TransformValue(*source, &result.value);
                    if (code != ErrorCode::SUCCESS) return code;
                }
                output->emplace(result);
                return ErrorCode::SUCCESS;
            }};
            inputs.registrations.push_back(Registration(*field.converter, local));
        }
        if (field.inverse_converter) {
            WorldMigrationInverseExecutor inverse{[](const PropertyValue& target, const WorldMigrationFieldMapping&,
                std::optional<PropertyValue>* output, std::string*) {
                const auto& value = target.StorageValue();
                if (std::holds_alternative<f64>(value)) output->emplace(-std::get<f64>(value));
                else if (std::holds_alternative<i64>(value)) output->emplace(std::get<i64>(value) / 2);
                else return ErrorCode::ERR_WORLD_UNSUPPORTED_VALUE;
                return ErrorCode::SUCCESS;
            }};
            inputs.registrations.push_back(Registration(*field.inverse_converter, inverse));
        }
    }
    inputs.historical.push_back({11, Counter(1)});
    inputs.defaults.push_back({10, WorldMigrationCapturedRuleSelection{{"migration-rel", 1, 8330}}});
    inputs.defaults.push_back({11, WorldMigrationCapturedRuleSelection{fixture::RuleSource(2)}});
    if (active) inputs.defaults.push_back({12, WorldMigrationCapturedRuleSelection{{"migration-long", 1, 8320}}});
    return WorldMigrationExecutionInputs(inputs);
}

inline void Plan(const WorldMigrationSource& source, WorldCheckpoint* target, WorldMigrationPlanDocument* output,
    std::vector<u8>* bytes, bool inverse = true) {
    fixture::ChangedTarget(*source.Checkpoint(), target);
    fixture::Plan(source, *target, output);
    for (auto& field : output->fields) if (field.operation == WorldMigrationFieldOperation::CONVERT) {
        field.converter = fixture::Ref("local");
        if (inverse) {
            field.conversion_policy = WorldMigrationConversionPolicy::REVERSIBLE;
            field.inverse_converter = fixture::Ref("inverse");
        }
    }
    if (inverse) {
        output->losses.erase(std::remove_if(output->losses.begin(), output->losses.end(), [](const auto& loss) {
            return loss.kind == WorldMigrationLossKind::CURRENT_FIELD_MEANING_CHANGED;
        }), output->losses.end());
    }
    fixture::Must(WorldMigrationPlanCodec::Encode(*output, bytes) == ErrorCode::SUCCESS);
}

inline void AddDecision(const WorldCheckpoint& source, const WorldCheckpoint& target, WorldMigrationPlanDocument* plan,
    WorldMigrationExecutionInputs* inputs, std::vector<u8>* plan_bytes, bool shared_query = false) {
    WorldMigrationReference reference = fixture::Ref("decision");
    WorldMigrationManualItem item;
    item.key = fixture::Key("meaning-approved"); item.subject = IssuedEntityIdentity{source.entities.at({1}).born.address, 1};
    item.reason_kind = WorldMigrationManualReason::MEANING_UNRESOLVED;
    item.reason = "确认此发行实体的版本字段变换"; item.responsible_role = fixture::Key("world-author");
    WorldMigrationDecisionDocument document;
    document.key = reference.key; document.version = reference.version;
    document.plan_key = plan->key; document.plan_version = plan->version;
    document.source_context = plan->source_context; document.target_context = plan->target_context;
    document.item = item; document.outcome = WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
    document.conditions.push_back(WorldMigrationDecisionSourceField{{{source.entities.at({1}).born.address, 1}, 2}, PropertyValue(u64{9})});
    document.conditions.push_back(WorldMigrationDecisionPreservedBoundary{});
    item.decision = reference;
    plan->manual_items.push_back(item);
    if (shared_query) {
        for (auto& query : plan->queries) if (std::holds_alternative<WorldMigrationPreservedState>(query.subject)) query.reference = reference;
        std::sort(plan->queries.begin(), plan->queries.end(), [](const auto& a, const auto& b) {
            return migration_detail::KeyLess(a.reference.key, b.reference.key);
        });
    }
    fixture::Must(WorldMigrationDecisionCodec::ComputePlanScope(*plan, &document.plan_scope_sha256) == ErrorCode::SUCCESS);
    std::vector<u8> encoded;
    fixture::Must(WorldMigrationDecisionCodec::Encode(document, &encoded) == ErrorCode::SUCCESS);
    reference.spec_sha256 = SHA256::Hash(encoded);
    plan->manual_items.back().decision = reference;
    const auto bind = [&](WorldMigrationReference& value) {
        if (value.key == reference.key && value.version == reference.version) value = reference;
    };
    bind(plan->converter);
    bind(plan->recovery);
    for (auto& field : plan->fields) {
        if (field.converter) bind(*field.converter);
        if (field.inverse_converter) bind(*field.inverse_converter);
    }
    for (auto& query : plan->queries) bind(query.reference);
    *inputs = Inputs(*plan, !source.active_actions.empty());
    for (auto& registered : inputs->registrations)
        if (registered.reference.key == reference.key && registered.reference.version == reference.version) registered.specification = encoded;
    inputs->decisions.push_back({reference, encoded});
    fixture::Must(WorldMigrationPlanCodec::Encode(*plan, plan_bytes) == ErrorCode::SUCCESS);
    fixture::Must(WorldMigrationDecisionCodec::CheckBinding(encoded, *plan, plan->manual_items.back(), source, target) == ErrorCode::SUCCESS);
}
}
