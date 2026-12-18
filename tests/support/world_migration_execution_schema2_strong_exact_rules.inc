inline i64 Value(const ActionSnapshot& snapshot, u32 field) {
    return std::get<i64>(snapshot.entities.at(snapshot.request.actor).fields.at(field).StorageValue());
}
inline i64 Value(const WorldCheckpoint& cp, u32 field) {
    return std::get<i64>(cp.entities.at({41}).fields.at(field).StorageValue());
}
inline RelationEffect Fact(const ActionSnapshot& snapshot, i64 attribute) {
    RelationFactSpec spec;
    spec.type = {100, 1}; spec.endpoints = {{2, snapshot.request.actor}};
    spec.attributes = {{8, PropertyValue(attribute)}}; spec.begin = snapshot.time;
    return {RelationEffectKind::CREATE, {}, spec};
}
struct Calls { unsigned old_primary = 0, old_companion = 0, old_reaction = 0;
    unsigned new_primary = 0, new_companion = 0, new_reaction = 0; };
inline RuleDefinition Old(Calls& calls) {
    RuleDefinition result;
    result.source = {"ex2-rich-rule", 1, 701};
    result.composition = RuleCompositionPolicy::MERGE_COMPATIBLE;
    result.budget = {1, 3};
    result.evaluator = [&calls](const ActionSnapshot& snapshot) {
        ++calls.old_primary;
        if (Value(snapshot, 1) < 5) throw std::runtime_error("旧字段1不足");
        ActionEvaluation value;
        value.state = snapshot.request.requested_state;
        value.reason = std::string("p\0\xff", 3);
        value.mutations = {{snapshot.request.actor, 1, MutationOp::ADD, PropertyValue(i64{1})},
            {snapshot.request.actor, 3, MutationOp::SET, PropertyValue(i64{0})}};
        value.relation_effects = {Fact(snapshot, 1)};
        return value;
    };
    result.companions.push_back([&calls](const ActionSnapshot& snapshot) {
        ++calls.old_companion;
        ActionEvaluation value;
        value.state = snapshot.request.requested_state; value.reason = "c";
        value.mutations = {{snapshot.request.actor, 1, MutationOp::ADD, PropertyValue(i64{2})}};
        value.relation_effects = {Fact(snapshot, 2)};
        return value;
    });
    result.reactions.push_back([&calls](const ActionSnapshot& snapshot) {
        ++calls.old_reaction;
        ActionEvaluation value;
        value.state = snapshot.request.requested_state;
        if (Value(snapshot, 3) == 0) {
            value.reason = "r";
            value.mutations = {{snapshot.request.actor, 1, MutationOp::ADD, PropertyValue(i64{4})},
                {snapshot.request.actor, 3, MutationOp::SET, PropertyValue(i64{1})}};
            value.relation_effects = {Fact(snapshot, 3)};
        }
        return value;
    });
    return result;
}
inline RuleDefinition New(Calls& calls) {
    RuleDefinition result;
    result.source = {"ex2-rich-rule", 2, 702};
    result.composition = RuleCompositionPolicy::STRICT;
    result.budget = {2, 6};
    result.evaluator = [&calls](const ActionSnapshot& snapshot) {
        ++calls.new_primary;
        if (Value(snapshot, 2) < 70) throw std::runtime_error("新字段2不足");
        ActionEvaluation value;
        value.state = snapshot.request.action_id == 0 ? ActionState::COMPLETED : snapshot.request.requested_state;
        value.mutations = {{snapshot.request.actor, 2, MutationOp::ADD, PropertyValue(i64{10})},
            {snapshot.request.actor, 5, MutationOp::SET, PropertyValue(i64{0})}};
        value.relation_effects = {Fact(snapshot, 10)};
        return value;
    };
    result.companions.push_back([&calls](const ActionSnapshot& snapshot) {
        ++calls.new_companion;
        ActionEvaluation value;
        value.state = snapshot.request.action_id == 0 ? ActionState::COMPLETED : snapshot.request.requested_state;
        value.mutations = {{snapshot.request.actor, 4, MutationOp::ADD, PropertyValue(i64{20})}};
        value.relation_effects = {Fact(snapshot, 20)};
        return value;
    });
    result.reactions.push_back([&calls](const ActionSnapshot& snapshot) {
        ++calls.new_reaction;
        ActionEvaluation value;
        value.state = snapshot.request.action_id == 0 ? ActionState::COMPLETED : snapshot.request.requested_state;
        const auto latch = Value(snapshot, 5);
        if (latch < 2) {
            const i64 amount = latch == 0 ? 30 : 40;
            value.mutations = {{snapshot.request.actor, 2, MutationOp::ADD, PropertyValue(amount)},
                {snapshot.request.actor, 5, MutationOp::SET, PropertyValue(latch + 1)}};
            value.relation_effects = {Fact(snapshot, amount)};
        }
        return value;
    });
    return result;
}
inline RuleDefinition Seed() {
    RuleDefinition result;
    result.source = {"probe-relation", 1, 203};
    result.evaluator = [](const ActionSnapshot& snapshot) {
        ActionEvaluation value; value.state = ActionState::COMPLETED;
        value.relation_effects = {Fact(snapshot, 7)}; return value;
    };
    return result;
}
inline WorldRuntimeInstallation SourceInstall(const WorldCheckpoint& cp, Calls& calls) {
    WorldRuntimeInstallation result;
    result.address = cp.address; result.time_domain = cp.time_domain;
    result.definition_version = cp.definition_version; result.time_domain_version = cp.time_domain_version;
    result.profile = cp.profile; result.relations = cp.relations.Get()->options;
    result.rules = {{11, Old(calls)}, {12, Seed()}};
    return result;
}
inline WorldRuntimeCatalogInstallation TargetInstall(const WorldCheckpoint& cp, Calls& calls) {
    WorldRuntimeCatalogInstallation result;
    result.installation = SourceInstall(cp, calls);
    result.installation.rules[11] = New(calls);
    result.historical = {{11, Old(calls)}};
    result.dispatch.value = WorldActionDispatchPolicy::EXACT_ACTION;
    return result;
}
inline ActionReceipt Receipt(const WorldCheckpoint& cp) {
    const auto& action = cp.actions.at(1);
    return {Code::SUCCESS, 1, action.revision, action.time, action.state, action.effects_applied,
        action.reason, action.reaction_rounds, action.derived_event_count, action.rule_source,
        action.relation_effect_count, action.relation_changes, action.relation_contributions, action.origin};
}
