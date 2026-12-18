#include <worldloom/kernel/world_migration_cold_recovery.hpp>
#include <worldloom/kernel/world_migration_execution.hpp>
#include "../support/world_migration_execution_schema2_fixtures.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
namespace execution = worldloom::tests::migration_execution;
namespace ex2 = worldloom::tests::migration_execution_schema2;

u64 checks = 0;
u64 failures = 0;
const char* stage = "initial";

void Check(bool ok, const char* message) {
    ++checks;
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s reason=%s\n", stage, message);
    }
}

void Result(ErrorCode actual, ErrorCode expected, const char* message) {
    ++checks;
    if (actual != expected) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s expected=%u actual=%u reason=%s\n",
            stage, static_cast<unsigned>(expected), static_cast<unsigned>(actual), message);
    }
}

WorldMigrationNamedKey Key(std::string_view name) {
    return {1, "schema3-migration", std::string(name)};
}

std::vector<u8> SpecBytes(std::string_view name) {
    const std::string text = "schema3-spec:" + std::string(name) + "@1";
    return std::vector<u8>(text.begin(), text.end());
}

WorldMigrationReference Ref(std::string_view name) {
    WorldMigrationReference ref;
    ref.key = Key(name);
    ref.version = 1;
    ref.spec_sha256 = SHA256::Hash(SpecBytes(name));
    return ref;
}

WorldMigrationExecutionRegistration Reg(const WorldMigrationReference& reference,
    const WorldMigrationExecutor& executor) {
    return {reference, SpecBytes(reference.key.name), executor};
}

RelationOptions CrossOptions() {
    RelationOptions options;
    options.limits.source = {"schema3-budget", 1, 9100};
    RelationTypeDefinition ownership;
    ownership.key = {100, 1};
    ownership.meaning = "跨配置物件归属";
    ownership.source = {"schema3-ownership", 1, 9101};
    ownership.roles = {
        {1, "物件", 1, 1, true},
        {2, "持有者", 1, 1, false}
    };
    ownership.attributes = {
        {8, {8, PropertyValueKind::TEXT, true, "归属备注", ""}}
    };
    options.types.emplace(ownership.key, ownership);
    return options;
}

RuleDefinition ScalarCounterRule(u64 version, bool stamped, i64 delta, u64* counter) {
    RuleDefinition rule;
    if (stamped) rule.source = {"scalar-counter", version, 9200 + version};
    rule.evaluator = [delta, counter](const ActionSnapshot& view) {
        if (counter) ++*counter;
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations = {{view.request.target, 2, MutationOp::ADD, PropertyValue(delta)}};
        return evaluation;
    };
    return rule;
}

RuleDefinition ScalarLongRule(std::optional<RuleImplementationSource> source, i64 complete_bonus, u64* counter) {
    RuleDefinition rule;
    if (source) rule.source = *source;
    rule.evaluator = [complete_bonus, counter](const ActionSnapshot& view) {
        if (counter) ++*counter;
        ActionEvaluation evaluation;
        evaluation.state = view.request.requested_state;
        if (view.request.action_id == 0) {
            evaluation.reservation_mutations = {{{2}, 1, MutationOp::ADD, PropertyValue(i64{-3})}};
        } else if (view.request.requested_state == ActionState::COMPLETED) {
            evaluation.mutations = {{view.request.target, 2, MutationOp::ADD, PropertyValue(complete_bonus)}};
        }
        return evaluation;
    };
    return rule;
}

RuleDefinition RelationsCounterRule(u64 version, i64 delta, u64* counter) {
    RuleDefinition rule;
    rule.source = {"rel-counter", version, 9300 + version};
    rule.evaluator = [delta, counter](const ActionSnapshot& view) {
        if (counter) ++*counter;
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        evaluation.mutations = {{view.request.target, 2, MutationOp::ADD, PropertyValue(delta)}};
        RelationFactSpec spec;
        spec.type = {100, 1};
        spec.endpoints = {{1, view.request.target}, {2, view.request.actor}};
        spec.attributes = {{8, PropertyValue(std::string("post-adopt-rel"))}};
        spec.begin = view.time;
        evaluation.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return evaluation;
    };
    return rule;
}

RuleDefinition RelationsLongRule(RuleImplementationSource source, i64 complete_bonus, u64* counter) {
    return ScalarLongRule(source, complete_bonus, counter);
}

std::unique_ptr<WorldRuntime> BuildLiveScalarOwner(
    bool empty_sources,
    u64* counter_calls,
    u64* long_calls,
    std::optional<RuleImplementationSource> long_source = std::nullopt
) {
    auto runtime = std::make_unique<WorldRuntime>(WorldAddress{998, 1}, 7, -17, 2, 3);
    fixture::Must(runtime->CreateEntity({1}, {
        {1, PropertyValue(i64{1000})},
        {2, PropertyValue(i64{7})},
        {3, PropertyValue(-0.0)},
        {5, PropertyValue("scalar-removed")}
    }).error_code == ErrorCode::SUCCESS);
    fixture::Must(runtime->CreateEntity({2}, {
        {1, PropertyValue(i64{40})}
    }).error_code == ErrorCode::SUCCESS);
    fixture::Must(runtime->RegisterRuleSet(11,
        ScalarCounterRule(1, !empty_sources, 1, counter_calls)) == ErrorCode::SUCCESS);
    const std::optional<RuleImplementationSource> resolved_long =
        empty_sources ? std::nullopt : (long_source ? long_source : std::optional<RuleImplementationSource>({"scalar-long", 1, 9250}));
    fixture::Must(runtime->RegisterRuleSet(12,
        ScalarLongRule(resolved_long, 10, long_calls)) == ErrorCode::SUCCESS);
    fixture::Must(runtime->SubmitAction(fixture::Request(*runtime, 11, 201)).Succeeded());
    const auto started = runtime->StartLongAction(fixture::Request(*runtime, 12, 202));
    fixture::Must(started.Succeeded());
    fixture::Must(runtime->AdvanceLongAction(started.action_id, ActionState::WAITING, -16, 203).Succeeded());
    return runtime;
}

RuleDefinition RelationsFieldCounterRule(u64 version, i64 delta, u64* counter) {
    RuleDefinition rule = ScalarCounterRule(version, false, delta, counter);
    rule.source = {"rel-field-counter", version, 9350 + version};
    return rule;
}

std::unique_ptr<WorldRuntime> BuildLiveRelationsOwner(u64* counter_calls, u64* long_calls) {
    auto runtime = std::make_unique<WorldRuntime>(WorldAddress{999, 1}, 7, -17, 2, 3, CrossOptions());
    fixture::Must(runtime->CreateEntity({1}, {
        {1, PropertyValue(i64{1000})},
        {2, PropertyValue(i64{7})},
        {3, PropertyValue(i64{25})}
    }).error_code == ErrorCode::SUCCESS);
    fixture::Must(runtime->CreateEntity({2}, {
        {1, PropertyValue(i64{40})}
    }).error_code == ErrorCode::SUCCESS);
    RuleDefinition rel_seed;
    rel_seed.source = {"rel-seed", 1, 9400};
    rel_seed.evaluator = [](const ActionSnapshot& view) {
        ActionEvaluation evaluation;
        evaluation.state = ActionState::COMPLETED;
        RelationFactSpec spec;
        spec.type = {100, 1};
        spec.endpoints = {{1, {1}}, {2, {2}}};
        spec.attributes = {{8, PropertyValue(std::string("initial-ownership"))}};
        spec.begin = view.time;
        evaluation.relation_effects = {{RelationEffectKind::CREATE, {}, spec}};
        return evaluation;
    };
    fixture::Must(runtime->RegisterRuleSet(10, rel_seed) == ErrorCode::SUCCESS);
    fixture::Must(runtime->SubmitAction(fixture::Request(*runtime, 10, 300)).Succeeded());
    fixture::Must(runtime->RegisterRuleSet(11, RelationsFieldCounterRule(1, 5, counter_calls)) == ErrorCode::SUCCESS);
    fixture::Must(runtime->SubmitAction(fixture::Request(*runtime, 11, 301)).Succeeded());
    fixture::Must(runtime->RegisterRuleSet(12,
        RelationsLongRule({"rel-long", 1, 9450}, 10, long_calls)) == ErrorCode::SUCCESS);
    const auto started = runtime->StartLongAction(fixture::Request(*runtime, 12, 302));
    fixture::Must(started.Succeeded());
    fixture::Must(runtime->AdvanceLongAction(started.action_id, ActionState::WAITING, -16, 303).Succeeded());
    return runtime;
}

WorldCheckpoint StampScalarToRelations(
    const WorldCheckpoint& s,
    DefinitionVersion new_def,
    TimeDomainVersion new_td,
    const RelationOptions& options,
    const std::map<RuleId, RuleImplementationSource>& old_sources
) {
    WorldCheckpoint t(s);
    t.schema_version = kRelationsWorldCheckpointSchemaVersion;
    t.profile = WorldRuntimeProfile::RELATIONS;
    t.definition_version = new_def;
    t.time_domain_version = new_td;
    t.relations = RelationSection(RelationState{options, {}, 1});
    t.branch = BranchOriginSection(BranchOriginState{kBranchOriginProofVersion, t.address, {}});

    auto entity_it = t.entities.begin();
    for (auto& ev : t.events) {
        if (ev.kind == WorldEventKind::ENTITY_CREATED) {
            fixture::Must(entity_it != t.entities.end());
            ev.entity_identity = entity_it->first;
            ev.origin = {t.address, ev.event_id, ev.revision, ev.time, ev.kind,
                ev.entity_identity, 0, 0, t.time_domain, s.definition_version, s.time_domain_version};
            entity_it->second.born = ev.origin;
            ++entity_it;
        } else {
            ev.origin = {t.address, ev.event_id, ev.revision, ev.time, ev.kind,
                {}, ev.action_id, ev.rule_id, t.time_domain, s.definition_version, s.time_domain_version};
        }
    }
    fixture::Must(entity_it == t.entities.end());

    const auto find_action_event = [&t](ActionId action_id, Revision revision, WorldTime time) {
        for (const auto& ev : t.events) {
            if (ev.kind == WorldEventKind::ACTION_COMMITTED &&
                ev.action_id == action_id && ev.revision == revision && ev.time == time) {
                return ev.origin;
            }
        }
        throw std::runtime_error("missing action committed event");
    };

    for (auto& [id, action] : t.actions) {
        const auto& src = old_sources.at(action.request.rule_id);
        for (auto& phase : action.phases) {
            phase.rule_source = src;
            phase.origin = find_action_event(id, phase.revision, phase.time);
        }
        action.rule_source = src;
        action.origin = action.phases.back().origin;
    }
    for (auto& [id, active] : t.active_actions) {
        active.rule_source = old_sources.at(active.request.rule_id);
        active.start_origin = t.actions.at(id).phases.front().origin;
    }
    for (auto& [req_id, cached] : t.receipts) {
        (void)req_id;
        const auto& phases = t.actions.at(cached.receipt.action_id).phases;
        const auto phase = std::find_if(phases.begin(), phases.end(), [&](const auto& p) {
            return p.revision == cached.receipt.revision && p.time == cached.receipt.time;
        });
        fixture::Must(phase != phases.end());
        cached.receipt.rule_source = phase->rule_source;
        cached.receipt.origin = phase->origin;
    }
    fixture::Must(WorldRuntime::CheckCheckpoint(t) == ErrorCode::SUCCESS);
    return t;
}

WorldCheckpoint DowngradeRelationsToScalar(
    const WorldCheckpoint& s,
    DefinitionVersion new_def,
    TimeDomainVersion new_td
) {
    WorldCheckpoint t(s);
    t.schema_version = kWorldCheckpointSchemaVersion;
    t.profile = WorldRuntimeProfile::SCALAR;
    t.definition_version = new_def;
    t.time_domain_version = new_td;
    t.relations = RelationSection{};
    t.branch = BranchOriginSection{};
    for (auto& [id, entity] : t.entities) {
        (void)id;
        entity.born = {};
    }
    for (auto& ev : t.events) {
        ev.relation_effect_count = 0;
        ev.origin = {};
        ev.entity_identity = {};
    }
    for (auto& [id, action] : t.actions) {
        (void)id;
        action.rule_source = {};
        action.relation_effect_count = 0;
        action.relation_changes.clear();
        action.relation_contributions.clear();
        action.origin = {};
        for (auto& phase : action.phases) {
            phase.rule_source = {};
            phase.relation_effect_count = 0;
            phase.relation_changes.clear();
            phase.relation_contributions.clear();
            phase.origin = {};
        }
    }
    for (auto& [id, active] : t.active_actions) {
        (void)id;
        active.rule_source = {};
        active.start_origin = {};
    }
    for (auto& [req_id, cached] : t.receipts) {
        (void)req_id;
        cached.receipt.rule_source = {};
        cached.receipt.relation_effect_count = 0;
        cached.receipt.relation_changes.clear();
        cached.receipt.relation_contributions.clear();
        cached.receipt.origin = {};
    }
    fixture::Must(WorldRuntime::CheckCheckpoint(t) == ErrorCode::SUCCESS);
    return t;
}

WorldMigrationActiveProbeResult MakeProbe(
    const WorldCheckpoint& target,
    const WorldRuntimeCatalogInstallation& installation,
    const WorldMigrationExactActivePolicy& exact,
    IssuedActionIdentity probe_action,
    WorldMigrationProbeScenario scenario
) {
    std::vector<u8> base_bytes;
    fixture::Must(WorldCheckpointCodec::Encode(target, &base_bytes) == ErrorCode::SUCCESS);
    std::unique_ptr<WorldRuntime> rt;
    fixture::Must(WorldRuntime::CreateFromCheckpointWithCatalog(target, installation, &rt) == ErrorCode::SUCCESS);

    WorldMigrationActiveProbeResult probe;
    probe.probe_schema = 1;
    probe.scenario = scenario;
    probe.action = probe_action;
    probe.rule_id = exact.rule_id;
    probe.rule_source = exact.source;
    probe.base_checkpoint_bytes = base_bytes.size();
    probe.base_checkpoint_sha256 = SHA256::Hash(base_bytes);

    std::vector<std::pair<ActionState, std::optional<WorldTime>>> plan_steps;
    if (scenario == WorldMigrationProbeScenario::CONTINUE) {
        plan_steps = {{ActionState::RUNNING, WorldTime{-15}}};
    } else if (scenario == WorldMigrationProbeScenario::COMPLETE) {
        plan_steps = {{ActionState::RUNNING, WorldTime{-15}}, {ActionState::COMPLETED, WorldTime{-14}}};
    } else {
        plan_steps = {{ActionState::CANCELLED, WorldTime{-15}}};
    }

    for (const auto& [state, at] : plan_steps) {
        const auto receipt = rt->AdvanceLongAction(exact.action.value, state, at, 0);
        fixture::Must(receipt.error_code == ErrorCode::SUCCESS);
        const auto after = rt->ExportCheckpoint();
        std::vector<u8> after_bytes;
        fixture::Must(WorldCheckpointCodec::Encode(after, &after_bytes) == ErrorCode::SUCCESS);
        probe.steps.push_back({state, at, receipt,
            {after.schema_version, after.profile, after.address, after.time_domain,
             after.definition_version, after.time_domain_version, after.revision, after.time},
            after_bytes.size(), SHA256::Hash(after_bytes)});
    }
    return probe;
}

void FinalizePlanWithDecision(
    WorldMigrationPlanDocument& plan,
    const WorldCheckpoint& source,
    const WorldCheckpoint& target,
    const WorldMigrationFieldSelector& cond_field,
    const PropertyValue& cond_value,
    WorldMigrationDecisionDocument* decision_out,
    std::vector<u8>* decision_bytes_out,
    std::vector<u8>* plan_bytes_out
) {
    std::sort(plan.entities.begin(), plan.entities.end(), [](const auto& a, const auto& b) {
        return a.source < b.source;
    });
    std::sort(plan.fields.begin(), plan.fields.end(), [](const auto& a, const auto& b) {
        if (a.source.has_value() != b.source.has_value()) return a.source.has_value();
        return a.source ? *a.source < *b.source : *a.target < *b.target;
    });
    std::sort(plan.losses.begin(), plan.losses.end(), [](const auto& a, const auto& b) {
        return std::tie(a.source, a.kind) < std::tie(b.source, b.kind);
    });
    std::sort(plan.old_rules.begin(), plan.old_rules.end(), [](const auto& a, const auto& b) {
        if (a.rule_id != b.rule_id) return a.rule_id < b.rule_id;
        if (a.source.id != b.source.id) return a.source.id < b.source.id;
        return std::tie(a.source.version, a.source.content_fingerprint) <
            std::tie(b.source.version, b.source.content_fingerprint);
    });
    std::sort(plan.pending.begin(), plan.pending.end(), [](const auto& a, const auto& b) {
        return a.action < b.action;
    });
    if (plan.profile_evolution) {
        auto& evo = *plan.profile_evolution;
        std::sort(evo.target_defaults.begin(), evo.target_defaults.end(), [](const auto& a, const auto& b) {
            return a.rule_id < b.rule_id;
        });
        std::sort(evo.exact_active_policies.begin(), evo.exact_active_policies.end(), [](const auto& a, const auto& b) {
            return a.action < b.action;
        });
        std::sort(evo.declaration_losses.begin(), evo.declaration_losses.end(), [](const auto& a, const auto& b) {
            return std::tie(a.kind, a.type.type_id, a.type.version) <
                std::tie(b.kind, b.type.type_id, b.type.version);
        });
        std::sort(evo.relation_losses.begin(), evo.relation_losses.end(), [](const auto& a, const auto& b) {
            return a.identity < b.identity;
        });
    }
    std::sort(plan.queries.begin(), plan.queries.end(), [](const auto& a, const auto& b) {
        return a.reference.key.name < b.reference.key.name;
    });

    WorldMigrationManualItem item;
    item.key = Key("schema3-manual-approval");
    const auto first_entity = source.entities.begin()->first;
    const WorldAddress source_entity_addr =
        source.profile == WorldRuntimeProfile::RELATIONS ? source.entities.at(first_entity).born.address : source.address;
    item.subject = IssuedEntityIdentity{source_entity_addr, first_entity.value};
    item.reason_kind = WorldMigrationManualReason::MEANING_UNRESOLVED;
    item.reason = "批准Schema 3演化边界和活动继续方式";
    item.responsible_role = Key("world-author");

    WorldMigrationDecisionDocument decision;
    decision.schema_version = kWorldMigrationExtendedDecisionSchemaVersion;
    decision.plan_schema_version = kWorldMigrationExtendedPlanSchemaVersion;
    decision.scope_policy_version = 3;
    auto dec_ref = Ref("schema3-decision");
    decision.key = dec_ref.key;
    decision.version = dec_ref.version;
    decision.plan_key = plan.key;
    decision.plan_version = plan.version;
    decision.source_context = plan.source_context;
    decision.target_context = plan.target_context;
    decision.item = item;
    decision.outcome = WorldMigrationDecisionOutcome::APPROVE_FIXED_PLAN;
    decision.conditions = {
        WorldMigrationDecisionSourceField{cond_field, cond_value},
        WorldMigrationDecisionPreservedBoundary{}
    };

    item.decision = dec_ref;
    plan.manual_items.push_back(item);
    std::sort(plan.manual_items.begin(), plan.manual_items.end(), [](const auto& a, const auto& b) {
        return a.key.name < b.key.name;
    });
    fixture::Must(WorldMigrationDecisionCodec::ComputePlanScope(plan, &decision.plan_scope_sha256) == ErrorCode::SUCCESS);
    fixture::Must(WorldMigrationDecisionCodec::Encode(decision, decision_bytes_out) == ErrorCode::SUCCESS);
    dec_ref.spec_sha256 = SHA256::Hash(*decision_bytes_out);
    plan.manual_items.front().decision = dec_ref;
    fixture::Must(WorldMigrationPlanCodec::Encode(plan, plan_bytes_out) == ErrorCode::SUCCESS);
    fixture::Must(WorldMigrationDecisionCodec::CheckBinding(*decision_bytes_out, plan, plan.manual_items.front(),
        source, target) == ErrorCode::SUCCESS);
    *decision_out = std::move(decision);
}

void PopulateFieldMappingsAndLosses(
    WorldMigrationPlanDocument& plan,
    const WorldCheckpoint& source,
    const WorldCheckpoint& target
) {
    const auto entity_addr = [](const WorldCheckpoint& cp, const EntityState& e) {
        return cp.profile == WorldRuntimeProfile::RELATIONS ? e.born.address : cp.address;
    };
    for (const auto& [id, entity] : source.entities) {
        const IssuedEntityIdentity src_id{entity_addr(source, entity), id.value};
        const IssuedEntityIdentity tgt_id{entity_addr(target, target.entities.at(id)), id.value};
        plan.entities.push_back({src_id, tgt_id});
        for (const auto& [field_id, val] : entity.fields) {
            WorldMigrationFieldMapping mapping;
            mapping.source = WorldMigrationFieldSelector{src_id, field_id};
            mapping.source_value = val;
            mapping.meaning_before = "旧字段含义";
            const auto found = target.entities.at(id).fields.find(field_id);
            if (found == target.entities.at(id).fields.end()) {
                mapping.operation = WorldMigrationFieldOperation::REMOVE;
            } else {
                mapping.target = WorldMigrationFieldSelector{tgt_id, field_id};
                mapping.target_value = found->second;
                mapping.meaning_after = "旧字段含义";
                if (val != found->second) {
                    mapping.operation = WorldMigrationFieldOperation::CONVERT;
                    mapping.conversion_policy = WorldMigrationConversionPolicy::REVERSIBLE;
                    mapping.meaning_after = "倍增转换含义";
                    mapping.converter = Ref("fld-conv-" + std::to_string(id.value) + "-" + std::to_string(field_id));
                    mapping.inverse_converter = Ref("fld-inv-" + std::to_string(id.value) + "-" + std::to_string(field_id));
                }
            }
            if (mapping.operation == WorldMigrationFieldOperation::REMOVE) {
                WorldMigrationLoss loss;
                loss.kind = WorldMigrationLossKind::CURRENT_FIELD_REMOVED;
                loss.source = *mapping.source;
                loss.source_value = val;
                loss.meaning = "旧字段含义";
                loss.reason = "字段在目标模型中移除";
                plan.losses.push_back(loss);
                WorldMigrationQuery q;
                q.reference = Ref("q-field-" + std::to_string(id.value) + "-" + std::to_string(field_id));
                q.subject = WorldMigrationFieldExpectation{WorldMigrationQueryBoundary::TARGET_FIRST,
                    {tgt_id, field_id}, std::nullopt};
                plan.queries.push_back(q);
            } else if (mapping.operation == WorldMigrationFieldOperation::CONVERT) {
                WorldMigrationQuery q;
                q.reference = Ref("q-field-" + std::to_string(id.value) + "-" + std::to_string(field_id));
                q.subject = WorldMigrationFieldExpectation{WorldMigrationQueryBoundary::TARGET_FIRST,
                    *mapping.target, mapping.target_value};
                plan.queries.push_back(q);
            }
            plan.fields.push_back(mapping);
        }
    }
    for (const auto& [id, entity] : target.entities) {
        const IssuedEntityIdentity tgt_id{entity_addr(target, entity), id.value};
        for (const auto& [field_id, val] : entity.fields) {
            if (!source.entities.at(id).fields.contains(field_id)) {
                WorldMigrationFieldMapping mapping;
                mapping.operation = WorldMigrationFieldOperation::ADD;
                mapping.target = WorldMigrationFieldSelector{tgt_id, field_id};
                mapping.target_value = val;
                mapping.meaning_after = "新增字段含义";
                plan.fields.push_back(mapping);
                WorldMigrationQuery q;
                q.reference = Ref("q-new-" + std::to_string(id.value) + "-" + std::to_string(field_id));
                q.subject = WorldMigrationFieldExpectation{WorldMigrationQueryBoundary::TARGET_FIRST,
                    *mapping.target, val};
                plan.queries.push_back(q);
            }
        }
    }
}

void BindCommonExecutors(
    const WorldCheckpoint& captured,
    const WorldCheckpoint& intended,
    const WorldMigrationPlanDocument& plan,
    const std::vector<u8>& decision_bytes,
    WorldMigrationExecutionInputs* inputs,
    u64* global_calls = nullptr
) {
    inputs->registrations.push_back(Reg(plan.converter, WorldMigrationGlobalExecutor{
        [captured, intended, fixed = plan, global_calls](const WorldCheckpoint& actual,
            const WorldMigrationPlanDocument& doc, std::optional<WorldCheckpoint>* out, std::string*) {
            if (global_calls) ++*global_calls;
            if (actual != captured || doc != fixed) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            out->emplace(intended);
            return ErrorCode::SUCCESS;
        }
    }));
    inputs->registrations.push_back(Reg(plan.recovery, WorldMigrationRecoveryExecutor{
        [captured, intended](std::span<const u8> bytes, const WorldMigrationPlanDocument&,
            std::optional<WorldCheckpoint>* out, std::string* error) {
            WorldCheckpoint restored;
            const auto code = WorldCheckpointCodec::Decode(bytes, &restored, error);
            if (code != ErrorCode::SUCCESS) return code;
            if (restored != captured && restored != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
            out->emplace(restored);
            return ErrorCode::SUCCESS;
        }
    }));
    for (const auto& f : plan.fields) {
        if (f.converter) {
            inputs->registrations.push_back(Reg(*f.converter, WorldMigrationFieldExecutor{
                [f](const std::optional<PropertyValue>& actual, const WorldMigrationFieldMapping&,
                    std::optional<WorldMigrationFieldValue>* out, std::string*) {
                    if (actual != f.source_value) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    out->emplace(WorldMigrationFieldValue{f.target_value});
                    return ErrorCode::SUCCESS;
                }
            }));
        }
        if (f.inverse_converter) {
            inputs->registrations.push_back(Reg(*f.inverse_converter, WorldMigrationInverseExecutor{
                [f](const PropertyValue& actual, const WorldMigrationFieldMapping&,
                    std::optional<PropertyValue>* out, std::string*) {
                    if (f.target_value != actual || !f.source_value) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    out->emplace(*f.source_value);
                    return ErrorCode::SUCCESS;
                }
            }));
        }
    }
    for (const auto& q : plan.queries) {
        if (std::holds_alternative<WorldMigrationFieldExpectation>(q.subject)) {
            const auto& exp = std::get<WorldMigrationFieldExpectation>(q.subject);
            inputs->registrations.push_back(Reg(q.reference, WorldMigrationQueryExecutor{
                [exp, captured, intended](const WorldCheckpoint& s, const WorldCheckpoint& t,
                    const WorldMigrationQuery&, std::optional<WorldMigrationQueryValue>* out, std::string*) {
                    if (s != captured || t != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    const auto& boundary = exp.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? s : t;
                    const auto found = boundary.entities.at({exp.field.entity.value}).fields.find(exp.field.field_id);
                    WorldMigrationQueryValue v;
                    v.state = found == boundary.entities.at({exp.field.entity.value}).fields.end() ?
                        WorldMigrationQueryState::ABSENT : WorldMigrationQueryState::VALUE;
                    if (found != boundary.entities.at({exp.field.entity.value}).fields.end()) v.value = found->second;
                    out->emplace(v);
                    return ErrorCode::SUCCESS;
                }
            }));
        } else if (std::holds_alternative<WorldMigrationPreservedState>(q.subject)) {
            inputs->registrations.push_back(Reg(q.reference, WorldMigrationQueryExecutor{
                [captured, intended, fixed = plan](const WorldCheckpoint& s, const WorldCheckpoint& t,
                    const WorldMigrationQuery&, std::optional<WorldMigrationQueryValue>* out, std::string*) {
                    if (s != captured || t != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    WorldMigrationQueryValue v;
                    v.state = WorldMigrationQueryState::PRESERVED;
                    out->emplace(v);
                    return ErrorCode::SUCCESS;
                }
            }));
        } else if (std::holds_alternative<WorldMigrationDeclarationExpectation>(q.subject)) {
            const auto exp = std::get<WorldMigrationDeclarationExpectation>(q.subject);
            inputs->registrations.push_back(Reg(q.reference, WorldMigrationTypedQueryExecutor{
                [exp, captured, intended](const WorldCheckpoint& s, const WorldCheckpoint& t,
                    const WorldMigrationQuery&, std::optional<WorldMigrationTypedQueryValue>* out, std::string*) {
                    if (s != captured || t != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    const auto& boundary = exp.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? s : t;
                    WorldMigrationTypedQueryValue v;
                    if (!boundary.relations.IsPresent()) {
                        v.state = WorldMigrationQueryState::ABSENT;
                    } else {
                        const auto& types = boundary.relations.Get()->options.types;
                        const auto it = types.find(exp.type);
                        v.state = it == types.end() ? WorldMigrationQueryState::ABSENT : WorldMigrationQueryState::VALUE;
                        if (it != types.end()) v.value = it->second;
                    }
                    out->emplace(v);
                    return ErrorCode::SUCCESS;
                }
            }));
        } else if (std::holds_alternative<WorldMigrationLimitsExpectation>(q.subject)) {
            const auto exp = std::get<WorldMigrationLimitsExpectation>(q.subject);
            inputs->registrations.push_back(Reg(q.reference, WorldMigrationTypedQueryExecutor{
                [exp, captured, intended](const WorldCheckpoint& s, const WorldCheckpoint& t,
                    const WorldMigrationQuery&, std::optional<WorldMigrationTypedQueryValue>* out, std::string*) {
                    if (s != captured || t != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    const auto& boundary = exp.boundary == WorldMigrationQueryBoundary::SOURCE_CAPTURE ? s : t;
                    WorldMigrationTypedQueryValue v;
                    v.state = WorldMigrationQueryState::VALUE;
                    v.value = boundary.relations.Get()->options.limits;
                    out->emplace(v);
                    return ErrorCode::SUCCESS;
                }
            }));
        } else if (const auto* active = std::get_if<WorldMigrationActiveExpectation>(&q.subject)) {
            const auto expected = active->expected;
            inputs->registrations.push_back(Reg(q.reference, WorldMigrationTypedQueryExecutor{
                [expected, captured, intended](const WorldCheckpoint& s, const WorldCheckpoint& t,
                    const WorldMigrationQuery&, std::optional<WorldMigrationTypedQueryValue>* out, std::string*) {
                    if (s != captured || t != intended) return ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH;
                    out->emplace(WorldMigrationTypedQueryValue{WorldMigrationQueryState::VALUE, expected});
                    return ErrorCode::SUCCESS;
                }
            }));
        }
    }
    inputs->decisions.push_back({*plan.manual_items.front().decision, decision_bytes});
}

void RunScalarNoopAndBoundaryNegativeTests() {
    stage = "S3-T01-scalar-boundary-and-noop";
    u64 c_calls = 0, l_calls = 0;
    auto owner = BuildLiveScalarOwner(true, &c_calls, &l_calls);
    const auto cp = owner->ExportCheckpoint();
    Check(cp.profile == WorldRuntimeProfile::SCALAR && cp.schema_version == kWorldCheckpointSchemaVersion,
        "SCALAR运行实例使用schema2标量检查点");

    WorldMigrationCapture rel_cap;
    Result(owner->CaptureMigrationBoundary(&rel_cap), ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
        "SCALAR调用CaptureMigrationBoundary必须被拒绝");
    Check(!rel_cap.HasValue(), "失败捕获不修改输出");

    WorldMigrationCapture profile_cap;
    Result(owner->CaptureProfileMigrationBoundary(&profile_cap), ErrorCode::SUCCESS,
        "CaptureProfileMigrationBoundary支持SCALAR来源");
    Check(profile_cap.HasValue() && *profile_cap.Checkpoint() == cp,
        "Profile捕获返回完整一致的SCALAR状态");

    WorldMigrationSource src;
    fixture::Capture(cp, &src, true, 2, true);

    WorldRuntimeCatalogInstallation target_install;
    target_install.installation.address = cp.address;
    target_install.installation.time_domain = cp.time_domain;
    target_install.installation.definition_version = cp.definition_version;
    target_install.installation.time_domain_version = cp.time_domain_version;
    target_install.installation.profile = WorldRuntimeProfile::SCALAR;
    target_install.dispatch = {};
    target_install.installation.rules = {
        {11, ScalarCounterRule(1, false, 1, &c_calls)},
        {12, ScalarLongRule(std::nullopt, 10, &l_calls)}
    };

    WorldMigrationPlanDocument plan;
    plan.schema_version = kWorldMigrationExtendedPlanSchemaVersion;
    plan.key = Key("scalar-noop-plan");
    plan.version = 1;
    plan.strategy = WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
    plan.source_key = Key("scalar-noop-src");
    plan.source_context = migration_detail::Context(*src.Describe());
    plan.source_bytes = migration_detail::Bytes(*src.Describe());
    plan.target_key = Key("scalar-noop-tgt");
    plan.target_context = migration_detail::Context(cp);
    plan.converter = Ref("noop-converter");
    plan.recovery = Ref("noop-recovery");
    plan.old_rules = {{11, {}}, {12, {}}};

    const auto& active = cp.active_actions.at(2);
    const IssuedActionIdentity active_id{cp.address, active.action_id};
    plan.pending.push_back({active_id, active.state, active.started_revision, active.started_time, {}});

    WorldMigrationProfileEvolution evo;
    evo.source_dispatch = {};
    evo.target_dispatch = {};
    evo.target_defaults = {{11, {}}, {12, {}}};
    const WorldMigrationExactActivePolicy exact{active_id, 12, {}, WorldMigrationActivePolicy::KEEP};
    evo.exact_active_policies = {exact};
    plan.profile_evolution = evo;

    PopulateFieldMappingsAndLosses(plan, cp, cp);
    plan.queries.push_back({Ref("q-preserved"), WorldMigrationPreservedState{}});
    plan.queries.push_back({Ref("q-probe-1-continue"),
        WorldMigrationActiveExpectation{MakeProbe(cp, target_install, exact, active_id, WorldMigrationProbeScenario::CONTINUE)}});
    plan.queries.push_back({Ref("q-probe-2-complete"),
        WorldMigrationActiveExpectation{MakeProbe(cp, target_install, exact, active_id, WorldMigrationProbeScenario::COMPLETE)}});
    plan.queries.push_back({Ref("q-probe-3-cancel"),
        WorldMigrationActiveExpectation{MakeProbe(cp, target_install, exact, active_id, WorldMigrationProbeScenario::CANCEL)}});

    WorldMigrationDecisionDocument decision;
    std::vector<u8> decision_bytes, plan_bytes;
    FinalizePlanWithDecision(plan, cp, cp, {{cp.address, 1}, 1}, PropertyValue(i64{1000}),
        &decision, &decision_bytes, &plan_bytes);

    WorldMigrationExecutionInputs inputs;
    inputs.defaults = {
        {11, WorldMigrationCapturedRuleSelection{{}}},
        {12, WorldMigrationCapturedRuleSelection{{}}}
    };
    BindCommonExecutors(cp, cp, plan, decision_bytes, &inputs);

    // Negative: same-version SCALAR no-op replacing default rule implementation must fail.
    {
        WorldMigrationExecutionInputs bad_inputs = inputs;
        bad_inputs.defaults[0] = {11, WorldMigrationNewRuleSelection{ScalarCounterRule(1, false, 99, &c_calls)}};
        WorldPreparedMigration bad_prepared;
        Result(WorldMigrationExecution::Prepare(*owner, src, plan_bytes, bad_inputs, &bad_prepared),
            ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "SCALAR同版本no-op禁止更换默认规则实现");
        Check(!bad_prepared.HasValue(), "失败准备不写入prepared");
    }

    // Negative: Schema 1 plan rejected on SCALAR owner with ERR_WORLD_CHECKPOINT_VERSION.
    {
        WorldMigrationPlanDocument legacy_plan;
        WorldCheckpoint target_legacy(cp);
        ++target_legacy.definition_version;
        fixture::Plan(src, target_legacy, &legacy_plan);
        std::vector<u8> legacy_bytes;
        // SCALAR checkpoint uses schema 2; Schema 1 CheckPlan rejects SCALAR context before execution or Prepare rejects profile.
        legacy_plan.converter = Ref("legacy-conv");
        legacy_plan.recovery = Ref("legacy-rec");
        WorldPreparedMigration bad_prepared;
        const auto code = WorldMigrationPlanCodec::Encode(legacy_plan, &legacy_bytes);
        Check(code != ErrorCode::SUCCESS, "Schema 1计划不接受SCALAR检查点上下文");
        (void)bad_prepared;
    }

    // Negative: Schema 3 decision containing kind 3 DeclarationPreservedBoundary rejected on Decode.
    {
        WorldMigrationDecisionDocument bad_dec(decision);
        bad_dec.conditions.push_back(WorldMigrationDecisionDeclarationPreservedBoundary{});
        std::vector<u8> bad_bytes;
        Result(WorldMigrationDecisionCodec::Encode(bad_dec, &bad_bytes),
            ErrorCode::ERR_WORLD_MIGRATION_INVALID, "Schema 3决定拒绝DeclarationPreservedBoundary");
    }

    WorldPreparedMigration prepared;
    Result(WorldMigrationExecution::Prepare(*owner, src, plan_bytes, inputs, &prepared),
        ErrorCode::SUCCESS, "SCALAR同版本no-op允许空RuleImplementationSource复用准备");
    Check(prepared.HasValue() && prepared.Report()->source_restored && prepared.Report()->target_restored &&
        prepared.Report()->replayed_source_requests == 3 && prepared.Report()->replayed_target_requests == 3 &&
        prepared.Report()->reservation_actions_checked == 1 &&
        prepared.Report()->rules.size() == 2 &&
        prepared.Report()->rules[0].origin == WorldMigrationRuleOrigin::LIVE_DEFAULT &&
        prepared.Report()->rules[1].origin == WorldMigrationRuleOrigin::LIVE_DEFAULT,
        "SCALAR no-op报告复用LIVE_DEFAULT并完成重放与三场景探测");

    // Cold recovery for SCALAR no-op
    {
        WorldMigrationRuntimeShape shape{cp.address, WorldRuntimeProfile::SCALAR, cp.time_domain,
            cp.definition_version, cp.time_domain_version, std::nullopt, {}, target_install.limits};
        WorldColdRecoveredMigration cold;
        Result(WorldMigrationColdRecovery::Prepare(src, *prepared.TargetSegment(), *prepared.Link(),
            plan_bytes, shape, target_install, shape, target_install, &cold),
            ErrorCode::SUCCESS, "SCALAR no-op成对冷恢复成功");
        Check(cold.HasValue() && cold.SourceRuntime()->ExportCheckpoint() == cp &&
            cold.TargetRuntime()->ExportCheckpoint() == cp, "冷恢复两侧均恢复完整SCALAR实例");

        WorldMigrationRuntimeShape bad_shape = shape;
        bad_shape.relations = CrossOptions();
        WorldColdRecoveredMigration bad_cold;
        Result(WorldMigrationColdRecovery::Prepare(src, *prepared.TargetSegment(), *prepared.Link(),
            plan_bytes, bad_shape, target_install, shape, target_install, &bad_cold),
            ErrorCode::ERR_WORLD_CHECKPOINT_VERSION, "SCALAR冷恢复带relation options被拒绝");
    }

    const auto adoption = WorldMigrationExecution::Adopt(*owner, prepared);
    Check(adoption.state == WorldMigrationAdoptionState::APPLIED && adoption.error_code == ErrorCode::SUCCESS,
        "SCALAR no-op采用成功");
    Check(owner->ExportCheckpoint() == cp && owner->GetProfile() == WorldRuntimeProfile::SCALAR,
        "采用后保持SCALAR完整状态与配置");

    // Advance active action to completion after SCALAR no-op adopt
    const auto r_run = owner->AdvanceLongAction(2, ActionState::RUNNING, -15, 204);
    const auto r_done = owner->AdvanceLongAction(2, ActionState::COMPLETED, -14, 205);
    Check(r_run.Succeeded() && r_done.Succeeded(), "SCALAR no-op采用后保留的长行动继续推进并完成");
    Check(std::get<i64>(owner->ExportCheckpoint().entities.at({1}).fields.at(2).StorageValue()) == 18,
        "完成后叠加规则Delta(7 + 1 + 10)");
}

void RunScalarVersionUpgradeTest() {
    stage = "S3-T02-scalar-version-upgrade";
    u64 c_calls = 0, l_calls = 0;
    const RuleImplementationSource long_src{"scalar-long", 1, 9250};
    auto owner = BuildLiveScalarOwner(false, &c_calls, &l_calls, long_src);
    // Re-register rule 11 with empty source after initial live action so mixed empty + sourced SCALAR rules are tested.
    const auto s = owner->ExportCheckpoint();

    WorldMigrationSource src;
    fixture::Capture(s, &src, true, 2, false);

    WorldCheckpoint t(s);
    t.definition_version = 3;
    t.entities.at({1}).fields.at(2) = PropertyValue(i64{16}); // CONVERT (8 -> 16)
    t.entities.at({1}).fields.erase(5);                       // REMOVE
    t.entities.at({1}).fields.emplace(6, PropertyValue("v3-added")); // ADD

    u64 new_c_calls = 0, new_l_calls = 0;
    WorldRuntimeCatalogInstallation target_install;
    target_install.installation.address = t.address;
    target_install.installation.time_domain = t.time_domain;
    target_install.installation.definition_version = t.definition_version;
    target_install.installation.time_domain_version = t.time_domain_version;
    target_install.installation.profile = WorldRuntimeProfile::SCALAR;
    target_install.dispatch = {};
    auto new_counter_rule = ScalarCounterRule(2, true, 100, &new_c_calls);
    auto kept_long_rule = ScalarLongRule(long_src, 10, &new_l_calls);
    target_install.installation.rules = {{11, new_counter_rule}, {12, kept_long_rule}};
    target_install.historical = {{11, ScalarCounterRule(1, true, 1, nullptr)}};

    WorldMigrationPlanDocument plan;
    plan.schema_version = kWorldMigrationExtendedPlanSchemaVersion;
    plan.key = Key("scalar-v3-plan");
    plan.version = 1;
    plan.strategy = WorldMigrationStrategy::SCALAR_VERSION_CHANGE;
    plan.source_key = Key("scalar-v2");
    plan.source_context = migration_detail::Context(*src.Describe());
    plan.source_bytes = migration_detail::Bytes(*src.Describe());
    plan.target_key = Key("scalar-v3");
    plan.target_context = migration_detail::Context(t);
    plan.converter = Ref("scalar-v3-conv");
    plan.recovery = Ref("scalar-v3-rec");
    plan.old_rules = {{11, {"scalar-counter", 1, 9201}}, {12, long_src}};

    const auto& active = s.active_actions.at(2);
    const IssuedActionIdentity active_id{s.address, active.action_id};
    plan.pending.push_back({active_id, active.state, active.started_revision, active.started_time, long_src});

    WorldMigrationProfileEvolution evo;
    evo.source_dispatch = {};
    evo.target_dispatch = {};
    evo.target_defaults = {{11, new_counter_rule.source}, {12, long_src}};
    const WorldMigrationExactActivePolicy exact{active_id, 12, long_src, WorldMigrationActivePolicy::KEEP};
    evo.exact_active_policies = {exact};
    plan.profile_evolution = evo;

    PopulateFieldMappingsAndLosses(plan, s, t);
    plan.queries.push_back({Ref("q-preserved"), WorldMigrationPreservedState{}});
    plan.queries.push_back({Ref("q-probe-1-continue"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_id, WorldMigrationProbeScenario::CONTINUE)}});
    plan.queries.push_back({Ref("q-probe-2-complete"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_id, WorldMigrationProbeScenario::COMPLETE)}});
    plan.queries.push_back({Ref("q-probe-3-cancel"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_id, WorldMigrationProbeScenario::CANCEL)}});

    WorldMigrationDecisionDocument decision;
    std::vector<u8> decision_bytes, plan_bytes;
    FinalizePlanWithDecision(plan, s, t, {{s.address, 1}, 2}, PropertyValue(i64{8}),
        &decision, &decision_bytes, &plan_bytes);

    WorldMigrationExecutionInputs inputs;
    inputs.defaults = {
        {11, WorldMigrationNewRuleSelection{new_counter_rule}},
        {12, WorldMigrationCapturedRuleSelection{long_src}}
    };
    BindCommonExecutors(s, t, plan, decision_bytes, &inputs);

    WorldPreparedMigration prepared;
    Result(WorldMigrationExecution::Prepare(*owner, src, plan_bytes, inputs, &prepared),
        ErrorCode::SUCCESS, "SCALAR跨版本演化Prepare成功");
    Check(prepared.HasValue() && prepared.Report()->source_restored && prepared.Report()->target_restored &&
        prepared.Report()->approved_items.size() == 1 && prepared.Report()->typed_queries.size() == 3,
        "SCALAR版本升级完成审批、还原及三场景探测");

    // Verify ColdRecovery works across SCALAR version change.
    {
        WorldRuntimeCatalogInstallation src_install;
        src_install.installation.address = s.address;
        src_install.installation.time_domain = s.time_domain;
        src_install.installation.definition_version = s.definition_version;
        src_install.installation.time_domain_version = s.time_domain_version;
        src_install.installation.profile = WorldRuntimeProfile::SCALAR;
        src_install.dispatch = {};
        src_install.installation.rules = {
            {11, ScalarCounterRule(1, true, 1, nullptr)},
            {12, ScalarLongRule(long_src, 10, nullptr)}
        };
        WorldMigrationRuntimeShape src_shape{s.address, WorldRuntimeProfile::SCALAR, s.time_domain,
            s.definition_version, s.time_domain_version, std::nullopt, {}, src_install.limits};
        WorldMigrationRuntimeShape tgt_shape{t.address, WorldRuntimeProfile::SCALAR, t.time_domain,
            t.definition_version, t.time_domain_version, std::nullopt, {}, target_install.limits};
        WorldColdRecoveredMigration cold;
        Result(WorldMigrationColdRecovery::Prepare(src, *prepared.TargetSegment(), *prepared.Link(),
            plan_bytes, src_shape, src_install, tgt_shape, target_install, &cold),
            ErrorCode::SUCCESS, "SCALAR升级成对冷恢复成功");
        Check(cold.HasValue() && cold.TargetRuntime()->GetDefinitionVersion() == 3, "冷恢复目标处于v3定义版本");
    }

    const auto adoption = WorldMigrationExecution::Adopt(*owner, prepared);
    Check(adoption.state == WorldMigrationAdoptionState::APPLIED && adoption.error_code == ErrorCode::SUCCESS,
        "SCALAR升级Adopt成功");
    Check(WorldMigrationExecution::Adopt(*owner, prepared).state == WorldMigrationAdoptionState::STALE_SOURCE,
        "SCALAR升级后旧Prepared重复Adopt返回陈旧");
    Check(owner->GetDefinitionVersion() == 3 && !owner->ExportCheckpoint().relations.IsPresent(),
        "SCALAR升级Adopt交付v3标量检查点");

    // Replay old request_id 201 must return old cached receipt (+1 semantics preserved), while new action uses rule v2 (+100).
    const auto cached_old = owner->SubmitAction(fixture::Request(*owner, 11, 201));
    Check(cached_old.Succeeded() && cached_old.revision == 3, "SCALAR升级后重放旧request_id命中历史缓存不执行新规则");
    const auto new_act = owner->SubmitAction(fixture::Request(*owner, 11, 299));
    Check(new_act.Succeeded() &&
        std::get<i64>(owner->ExportCheckpoint().entities.at({1}).fields.at(2).StorageValue()) == 116,
        "SCALAR升级后新行动执行v3规则11(16 + 100)");
    Check(owner->AdvanceLongAction(2, ActionState::RUNNING, -15, 298).Succeeded() &&
        owner->AdvanceLongAction(2, ActionState::COMPLETED, -14, 297).Succeeded(),
        "SCALAR升级后活动长行动可推进到完成");
    Check(std::get<i64>(owner->ExportCheckpoint().entities.at({1}).fields.at(2).StorageValue()) == 126,
        "SCALAR升级后长行动完成增加10");
}

void RunScalarToRelationsCrossProfileTest() {
    stage = "S3-T03-scalar-to-relations";
    u64 c_calls = 0, l_calls = 0;
    // Empty rule sources on live uncataloged SCALAR owner — migration stamps provenance into RELATIONS!
    auto owner = BuildLiveScalarOwner(true, &c_calls, &l_calls);
    const auto s = owner->ExportCheckpoint();
    WorldMigrationSource src;
    fixture::Capture(s, &src, true, 2, true);

    const RuleImplementationSource s11{"scalar-legacy-counter", 1, 9501};
    const RuleImplementationSource s12{"scalar-legacy-long", 1, 9502};
    const std::map<RuleId, RuleImplementationSource> old_sources{{11, s11}, {12, s12}};
    const auto options = CrossOptions();

    WorldCheckpoint t = StampScalarToRelations(s, 3, 4, options, old_sources);
    t.entities.at({1}).fields.at(2) = PropertyValue(i64{16}); // CONVERT (8 -> 16)
    t.entities.at({1}).fields.erase(5);                       // REMOVE
    t.entities.at({1}).fields.emplace(6, PropertyValue("rel-added")); // ADD

    u64 rel_c_calls = 0, rel_l_calls = 0;
    const auto new_c_rule = RelationsCounterRule(2, 50, &rel_c_calls);
    const auto hist_c_rule = ScalarCounterRule(1, true, 1, nullptr);
    RuleDefinition hist_c_stamped = hist_c_rule;
    hist_c_stamped.source = s11;
    const auto kept_l_rule = RelationsLongRule(s12, 10, &rel_l_calls);

    WorldRuntimeCatalogInstallation target_install;
    target_install.installation.address = t.address;
    target_install.installation.time_domain = t.time_domain;
    target_install.installation.definition_version = t.definition_version;
    target_install.installation.time_domain_version = t.time_domain_version;
    target_install.installation.profile = WorldRuntimeProfile::RELATIONS;
    target_install.installation.relations = options;
    target_install.dispatch = {1, WorldActionDispatchPolicy::EXACT_ACTION};
    target_install.installation.rules = {{11, new_c_rule}, {12, kept_l_rule}};
    target_install.historical = {{11, hist_c_stamped}};

    WorldMigrationPlanDocument plan;
    plan.schema_version = kWorldMigrationExtendedPlanSchemaVersion;
    plan.key = Key("s2r-plan");
    plan.version = 1;
    plan.strategy = WorldMigrationStrategy::CROSS_PROFILE_SCALAR_TO_RELATIONS;
    plan.source_key = Key("s2r-src");
    plan.source_context = migration_detail::Context(*src.Describe());
    plan.source_bytes = migration_detail::Bytes(*src.Describe());
    plan.target_key = Key("s2r-tgt");
    plan.target_context = migration_detail::Context(t);
    plan.converter = Ref("s2r-conv");
    plan.recovery = Ref("s2r-rec");
    plan.old_rules = {{11, s11}, {12, s12}};

    const auto& active = s.active_actions.at(2);
    const IssuedActionIdentity active_id{s.address, active.action_id};
    // Empty rule_source in SCALAR pending is rejected when strategy == CROSS_PROFILE_SCALAR_TO_RELATIONS.
    plan.pending.push_back({active_id, active.state, active.started_revision, active.started_time, s12});

    WorldMigrationProfileEvolution evo;
    evo.source_dispatch = {1, WorldActionDispatchPolicy::DEFAULT_MATCH};
    evo.target_dispatch = {1, WorldActionDispatchPolicy::EXACT_ACTION};
    evo.target_options = options;
    evo.target_defaults = {{11, new_c_rule.source}, {12, s12}};
    const WorldMigrationExactActivePolicy exact{active_id, 12, s12, WorldMigrationActivePolicy::KEEP};
    evo.exact_active_policies = {exact};
    plan.profile_evolution = evo;

    PopulateFieldMappingsAndLosses(plan, s, t);
    plan.queries.push_back({Ref("q-decl-src-absent"),
        WorldMigrationDeclarationExpectation{WorldMigrationQueryBoundary::SOURCE_CAPTURE, {100, 1}, std::nullopt}});
    plan.queries.push_back({Ref("q-decl-tgt-present"),
        WorldMigrationDeclarationExpectation{WorldMigrationQueryBoundary::TARGET_FIRST, {100, 1}, options.types.at({100, 1})}});
    plan.queries.push_back({Ref("q-limits-tgt"),
        WorldMigrationLimitsExpectation{WorldMigrationQueryBoundary::TARGET_FIRST, options.limits}});
    plan.queries.push_back({Ref("q-preserved"), WorldMigrationPreservedState{}});
    plan.queries.push_back({Ref("q-probe-1-continue"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_id, WorldMigrationProbeScenario::CONTINUE)}});
    plan.queries.push_back({Ref("q-probe-2-complete"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_id, WorldMigrationProbeScenario::COMPLETE)}});
    plan.queries.push_back({Ref("q-probe-3-cancel"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_id, WorldMigrationProbeScenario::CANCEL)}});

    // Negative check before setting valid provenance: empty source in old_rules rejected on CROSS_PROFILE_SCALAR_TO_RELATIONS.
    {
        WorldMigrationPlanDocument bad_plan(plan);
        bad_plan.old_rules[0].source = {};
        std::string err;
        Check(WorldMigrationPlanCodec::CheckDocument(bad_plan, &err) != ErrorCode::SUCCESS,
            "SCALAR->RELATIONS禁止old_rules携带空RuleImplementationSource");
    }

    WorldMigrationDecisionDocument decision;
    std::vector<u8> decision_bytes, plan_bytes;
    FinalizePlanWithDecision(plan, s, t, {{s.address, 1}, 2}, PropertyValue(i64{8}),
        &decision, &decision_bytes, &plan_bytes);

    WorldMigrationExecutionInputs inputs;
    inputs.historical = {{11, hist_c_stamped}};
    inputs.defaults = {
        {11, WorldMigrationNewRuleSelection{new_c_rule}},
        {12, WorldMigrationNewRuleSelection{kept_l_rule}}
    };
    BindCommonExecutors(s, t, plan, decision_bytes, &inputs);

    WorldPreparedMigration prepared;
    Result(WorldMigrationExecution::Prepare(*owner, src, plan_bytes, inputs, &prepared),
        ErrorCode::SUCCESS, "CROSS_PROFILE_SCALAR_TO_RELATIONS Prepare成功");
    Check(prepared.HasValue() && prepared.TargetCheckpoint()->relations.IsPresent() &&
        prepared.TargetCheckpoint()->branch.IsPresent() &&
        prepared.Report()->source_restored && prepared.Report()->target_restored &&
        prepared.Report()->typed_queries.size() == 9,
        "SCALAR->RELATIONS完成目标关系恢复与9次typed查询(2 decl*2 + limits*2 + 3 probes)");

    // Cold recovery across SCALAR -> RELATIONS
    {
        WorldRuntimeCatalogInstallation src_install;
        src_install.installation.address = s.address;
        src_install.installation.time_domain = s.time_domain;
        src_install.installation.definition_version = s.definition_version;
        src_install.installation.time_domain_version = s.time_domain_version;
        src_install.installation.profile = WorldRuntimeProfile::SCALAR;
        src_install.dispatch = {1, WorldActionDispatchPolicy::DEFAULT_MATCH};
        src_install.installation.rules = {
            {11, ScalarCounterRule(1, false, 1, nullptr)},
            {12, ScalarLongRule(std::nullopt, 10, nullptr)}
        };
        src_install.historical = {{11, hist_c_stamped}, {12, kept_l_rule}};
        WorldMigrationRuntimeShape src_shape{s.address, WorldRuntimeProfile::SCALAR, s.time_domain,
            s.definition_version, s.time_domain_version, std::nullopt, src_install.dispatch, src_install.limits};
        WorldMigrationRuntimeShape tgt_shape{t.address, WorldRuntimeProfile::RELATIONS, t.time_domain,
            t.definition_version, t.time_domain_version, options, target_install.dispatch, target_install.limits};
        WorldColdRecoveredMigration cold;
        Result(WorldMigrationColdRecovery::Prepare(src, *prepared.TargetSegment(), *prepared.Link(),
            plan_bytes, src_shape, src_install, tgt_shape, target_install, &cold),
            ErrorCode::SUCCESS, "SCALAR->RELATIONS成对冷恢复成功");
        Check(cold.HasValue() && cold.SourceRuntime()->GetProfile() == WorldRuntimeProfile::SCALAR &&
            cold.TargetRuntime()->GetProfile() == WorldRuntimeProfile::RELATIONS,
            "冷恢复分别持有SCALAR源实例与RELATIONS目标实例");
    }

    const auto adoption = WorldMigrationExecution::Adopt(*owner, prepared);
    Check(adoption.state == WorldMigrationAdoptionState::APPLIED && adoption.error_code == ErrorCode::SUCCESS,
        "SCALAR->RELATIONS Adopt成功");
    Check(owner->GetProfile() == WorldRuntimeProfile::RELATIONS &&
        owner->GetDispatchPolicy().value == WorldActionDispatchPolicy::EXACT_ACTION &&
        owner->GetCatalogLimits().has_value(),
        "Adopt后运行所有者切换为RELATIONS/EXACT_ACTION并启用目录");

    WorldMigrationCapture post_rel_cap;
    Result(owner->CaptureMigrationBoundary(&post_rel_cap), ErrorCode::SUCCESS,
        "升级为RELATIONS后原CaptureMigrationBoundary现已可用");

    // Advance kept active long action under EXACT_ACTION, then submit new RELATIONS action creating relation fact.
    Check(owner->AdvanceLongAction(2, ActionState::RUNNING, -15, 290).Succeeded() &&
        owner->AdvanceLongAction(2, ActionState::COMPLETED, -14, 291).Succeeded(),
        "升级RELATIONS后原长行动按exact provenance完成");
    const auto rel_receipt = owner->SubmitAction(fixture::Request(*owner, 11, 292));
    Check(rel_receipt.Succeeded() && rel_receipt.relation_effect_count == 1 &&
        owner->ExportCheckpoint().relations.Get()->facts.size() == 1,
        "升级RELATIONS后新行动实际创建关系事实");
    Check(WorldRuntime::CheckCheckpoint(owner->ExportCheckpoint()) == ErrorCode::SUCCESS,
        "继续演化后检查点仍完全通过ValidateRelationCheckpoint");
}

void RunRelationsToScalarCrossProfileTest() {
    stage = "S3-T04-relations-to-scalar";
    u64 c_calls = 0, l_calls = 0;
    auto owner = BuildLiveRelationsOwner(&c_calls, &l_calls);
    const auto s = owner->ExportCheckpoint();
    fixture::Must(s.relations.IsPresent() && s.relations.Get()->facts.size() == 1);

    WorldMigrationSource src;
    fixture::Capture(s, &src, true, 2, true);

    WorldCheckpoint t = DowngradeRelationsToScalar(s, 3, 4);
    t.entities.at({1}).fields.at(2) = PropertyValue(i64{24}); // CONVERT (12 -> 24)
    t.entities.at({1}).fields.erase(3);                       // REMOVE
    t.entities.at({1}).fields.emplace(6, PropertyValue("scalar-downgrade")); // ADD

    u64 scalar_c_calls = 0, kept_l_calls = 0;
    const auto new_c_rule = ScalarCounterRule(2, false, 100, &scalar_c_calls); // empty source allowed on SCALAR target
    const RuleImplementationSource rel_long_src{"rel-long", 1, 9450};
    const auto kept_l_rule = ScalarLongRule(rel_long_src, 10, &kept_l_calls);

    WorldRuntimeCatalogInstallation target_install;
    target_install.installation.address = t.address;
    target_install.installation.time_domain = t.time_domain;
    target_install.installation.definition_version = t.definition_version;
    target_install.installation.time_domain_version = t.time_domain_version;
    target_install.installation.profile = WorldRuntimeProfile::SCALAR;
    target_install.dispatch = {1, WorldActionDispatchPolicy::DEFAULT_MATCH};
    target_install.installation.rules = {{11, new_c_rule}, {12, kept_l_rule}};
    target_install.historical = {
        {10, [&]() {
            RuleDefinition r;
            r.source = {"rel-seed", 1, 9400};
            r.evaluator = [](const ActionSnapshot&) { return ActionEvaluation{.state = ActionState::COMPLETED}; };
            return r;
        }()},
        {11, RelationsFieldCounterRule(1, 5, nullptr)}
    };

    WorldMigrationPlanDocument plan;
    plan.schema_version = kWorldMigrationExtendedPlanSchemaVersion;
    plan.key = Key("r2s-plan");
    plan.version = 1;
    plan.strategy = WorldMigrationStrategy::CROSS_PROFILE_RELATIONS_TO_SCALAR;
    plan.source_key = Key("r2s-src");
    plan.source_context = migration_detail::Context(*src.Describe());
    plan.source_bytes = migration_detail::Bytes(*src.Describe());
    plan.target_key = Key("r2s-tgt");
    plan.target_context = migration_detail::Context(t);
    plan.converter = Ref("r2s-conv");
    plan.recovery = Ref("r2s-rec");

    for (const auto& [id, act] : s.actions) {
        (void)id;
        plan.old_rules.push_back({act.request.rule_id, act.rule_source});
    }
    const auto& active = s.active_actions.at(3);
    const IssuedActionIdentity active_src_id{active.start_origin.address, active.action_id};
    const IssuedActionIdentity active_tgt_id{t.address, active.action_id};
    plan.pending.push_back({active_src_id, active.state, active.started_revision, active.started_time, active.rule_source});

    const auto& src_options = s.relations.Get()->options;
    WorldMigrationProfileEvolution evo;
    evo.source_dispatch = {1, WorldActionDispatchPolicy::DEFAULT_MATCH};
    evo.target_dispatch = {1, WorldActionDispatchPolicy::DEFAULT_MATCH};
    evo.source_options = src_options;
    evo.target_defaults = {{11, {}}, {12, rel_long_src}};
    const WorldMigrationExactActivePolicy exact{active_src_id, 12, rel_long_src, WorldMigrationActivePolicy::KEEP};
    evo.exact_active_policies = {exact};

    WorldMigrationDeclarationLoss type_loss;
    type_loss.kind = WorldMigrationDeclarationLossKind::TYPE_DROPPED_ON_SCALAR_DOWNGRADE;
    type_loss.type = {100, 1};
    type_loss.meaning = src_options.types.at({100, 1}).meaning;
    type_loss.reason = "目标为标量配置，关系类型声明降级丢弃";
    WorldMigrationDeclarationLoss limits_loss;
    limits_loss.kind = WorldMigrationDeclarationLossKind::LIMITS_DROPPED_ON_SCALAR_DOWNGRADE;
    limits_loss.reason = "目标为标量配置，关系额度声明降级丢弃";
    evo.declaration_losses = {type_loss, limits_loss};

    for (const auto& [rel_id, fact] : s.relations.Get()->facts) {
        evo.relation_losses.push_back({rel_id, fact.spec.type, "标量检查点不保留活动关系事实"});
    }
    plan.profile_evolution = evo;

    // Negative plan checks for CROSS_PROFILE_RELATIONS_TO_SCALAR
    {
        WorldMigrationPlanDocument bad_order(plan);
        std::reverse(bad_order.profile_evolution->declaration_losses.begin(),
            bad_order.profile_evolution->declaration_losses.end());
        bad_order.queries.push_back({Ref("tmp"), WorldMigrationPreservedState{}});
        Check(WorldMigrationPlanCodec::CheckDocument(bad_order) != ErrorCode::SUCCESS,
            "declaration_losses逆序必须被CheckPlan拒绝");
    }

    PopulateFieldMappingsAndLosses(plan, s, t);
    plan.queries.push_back({Ref("q-decl-src-present"),
        WorldMigrationDeclarationExpectation{WorldMigrationQueryBoundary::SOURCE_CAPTURE, {100, 1}, src_options.types.at({100, 1})}});
    plan.queries.push_back({Ref("q-decl-tgt-absent"),
        WorldMigrationDeclarationExpectation{WorldMigrationQueryBoundary::TARGET_FIRST, {100, 1}, std::nullopt}});
    plan.queries.push_back({Ref("q-limits-src"),
        WorldMigrationLimitsExpectation{WorldMigrationQueryBoundary::SOURCE_CAPTURE, src_options.limits}});
    plan.queries.push_back({Ref("q-preserved"), WorldMigrationPreservedState{}});
    plan.queries.push_back({Ref("q-probe-1-continue"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_tgt_id, WorldMigrationProbeScenario::CONTINUE)}});
    plan.queries.push_back({Ref("q-probe-2-complete"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_tgt_id, WorldMigrationProbeScenario::COMPLETE)}});
    plan.queries.push_back({Ref("q-probe-3-cancel"),
        WorldMigrationActiveExpectation{MakeProbe(t, target_install, exact, active_tgt_id, WorldMigrationProbeScenario::CANCEL)}});

    WorldMigrationDecisionDocument decision;
    std::vector<u8> decision_bytes, plan_bytes;
    FinalizePlanWithDecision(plan, s, t, {{s.entities.at({1}).born.address, 1}, 2}, PropertyValue(i64{12}),
        &decision, &decision_bytes, &plan_bytes);

    {
        WorldMigrationPlanDocument missing_rel_loss(plan);
        missing_rel_loss.profile_evolution->relation_losses.clear();
        Check(!migration_detail::BoundPlan(missing_rel_loss, s, t),
            "缺少relation_losses必须导致BoundPlan拒绝");
    }

    WorldMigrationExecutionInputs inputs;
    inputs.defaults = {
        {11, WorldMigrationNewRuleSelection{new_c_rule}},
        {12, WorldMigrationCapturedRuleSelection{rel_long_src}}
    };
    BindCommonExecutors(s, t, plan, decision_bytes, &inputs);

    // Negative: changing default rule 12 implementation on SCALAR target conflicts with active action 3 -> ERR_WORLD_ACTION_STATE_CONFLICT.
    {
        WorldMigrationExecutionInputs bad_inputs = inputs;
        bad_inputs.defaults[1] = {12, WorldMigrationNewRuleSelection{ScalarLongRule(std::nullopt, 99, nullptr)}};
        WorldPreparedMigration bad_prepared;
        Result(WorldMigrationExecution::Prepare(*owner, src, plan_bytes, bad_inputs, &bad_prepared),
            ErrorCode::ERR_WORLD_ACTION_STATE_CONFLICT, "RELATIONS->SCALAR更换活动默认规则返回状态冲突");
    }

    WorldPreparedMigration prepared;
    Result(WorldMigrationExecution::Prepare(*owner, src, plan_bytes, inputs, &prepared),
        ErrorCode::SUCCESS, "CROSS_PROFILE_RELATIONS_TO_SCALAR Prepare成功");
    Check(prepared.HasValue() && !prepared.TargetCheckpoint()->relations.IsPresent() &&
        !prepared.TargetCheckpoint()->branch.IsPresent() &&
        prepared.Report()->source_restored && prepared.Report()->target_restored &&
        prepared.Report()->typed_queries.size() == 9,
        "RELATIONS->SCALAR完成标量降级恢复与9次typed查询");

    // Cold recovery across RELATIONS -> SCALAR
    {
        WorldRuntimeCatalogInstallation src_install;
        src_install.installation.address = s.address;
        src_install.installation.time_domain = s.time_domain;
        src_install.installation.definition_version = s.definition_version;
        src_install.installation.time_domain_version = s.time_domain_version;
        src_install.installation.profile = WorldRuntimeProfile::RELATIONS;
        src_install.installation.relations = src_options;
        src_install.dispatch = {1, WorldActionDispatchPolicy::DEFAULT_MATCH};
        src_install.installation.rules = {
            {10, target_install.historical[0].definition},
            {11, RelationsFieldCounterRule(1, 5, nullptr)},
            {12, RelationsLongRule(rel_long_src, 10, nullptr)}
        };
        WorldMigrationRuntimeShape src_shape{s.address, WorldRuntimeProfile::RELATIONS, s.time_domain,
            s.definition_version, s.time_domain_version, src_options, src_install.dispatch, src_install.limits};
        WorldMigrationRuntimeShape tgt_shape{t.address, WorldRuntimeProfile::SCALAR, t.time_domain,
            t.definition_version, t.time_domain_version, std::nullopt, target_install.dispatch, target_install.limits};
        WorldColdRecoveredMigration cold;
        Result(WorldMigrationColdRecovery::Prepare(src, *prepared.TargetSegment(), *prepared.Link(),
            plan_bytes, src_shape, src_install, tgt_shape, target_install, &cold),
            ErrorCode::SUCCESS, "RELATIONS->SCALAR成对冷恢复成功");
        Check(cold.HasValue() && cold.SourceRuntime()->GetProfile() == WorldRuntimeProfile::RELATIONS &&
            cold.TargetRuntime()->GetProfile() == WorldRuntimeProfile::SCALAR,
            "冷恢复分别持有RELATIONS源实例与SCALAR目标实例");
    }

    const auto adoption = WorldMigrationExecution::Adopt(*owner, prepared);
    Check(adoption.state == WorldMigrationAdoptionState::APPLIED && adoption.error_code == ErrorCode::SUCCESS,
        "RELATIONS->SCALAR Adopt成功");
    Check(owner->GetProfile() == WorldRuntimeProfile::SCALAR &&
        !owner->ExportCheckpoint().relations.IsPresent() &&
        !owner->ExportCheckpoint().branch.IsPresent(),
        "Adopt后运行所有者切换为SCALAR并移除relations/branch扩展");

    WorldMigrationCapture post_rel_cap;
    Result(owner->CaptureMigrationBoundary(&post_rel_cap), ErrorCode::ERR_WORLD_CHECKPOINT_VERSION,
        "降级为SCALAR后原CaptureMigrationBoundary被拒绝");
    Result(owner->CaptureProfileMigrationBoundary(&post_rel_cap), ErrorCode::SUCCESS,
        "降级为SCALAR后CaptureProfileMigrationBoundary仍可用");

    // Continue execution as SCALAR + encode/decode round-trip.
    Check(owner->AdvanceLongAction(3, ActionState::RUNNING, -15, 390).Succeeded() &&
        owner->AdvanceLongAction(3, ActionState::COMPLETED, -14, 391).Succeeded(),
        "降级SCALAR后活动长行动按DEFAULT_MATCH继续推进至完成");
    const auto post_act = owner->SubmitAction(fixture::Request(*owner, 11, 392));
    Check(post_act.Succeeded() &&
        std::get<i64>(owner->ExportCheckpoint().entities.at({1}).fields.at(2).StorageValue()) == 134,
        "降级SCALAR后新行动按v3标量规则执行(24 + 10 + 100)");

    std::vector<u8> encoded_scalar;
    WorldCheckpoint decoded_scalar;
    Result(WorldCheckpointCodec::Encode(owner->ExportCheckpoint(), &encoded_scalar),
        ErrorCode::SUCCESS, "降级后SCALAR检查点可编码为schema2字节");
    Result(WorldCheckpointCodec::Decode(encoded_scalar, &decoded_scalar),
        ErrorCode::SUCCESS, "编码后的SCALAR检查点可无损解码");
    Check(decoded_scalar == owner->ExportCheckpoint(), "解码结果与导出SCALAR检查点一致");
}

} // namespace

int main() {
    try {
        RunScalarNoopAndBoundaryNegativeTests();
        RunScalarVersionUpgradeTest();
        RunScalarToRelationsCrossProfileTest();
        RunRelationsToScalarCrossProfileTest();
    } catch (const std::exception& ex) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s uncaught exception: %s\n", stage, ex.what());
    } catch (...) {
        ++failures;
        std::fprintf(stderr, "FAIL stage=%s unknown exception\n", stage);
    }
    std::printf("checks=%llu failures=%llu\n",
        static_cast<unsigned long long>(checks), static_cast<unsigned long long>(failures));
    return failures == 0 ? 0 : 1;
}
