#include <worldloom/package/definition_runtime.hpp>

namespace worldloom::package {

namespace {
template<class Field>
bool WithinRuntimeField(const Field& field, const kernel::PropertyValue& value) {
    if (field.minimum || field.maximum || field.allowed)
        return narrative::field_class_detail::Within(field, native_definition_detail::CommonValue(value));
    if (!native_definition_detail::KindMatches(field, value.Kind())) return false;
    if (const auto* text = std::get_if<std::string>(&value.StorageValue())) return core::ValidUtf8(*text);
    if (const auto* real = std::get_if<core::f64>(&value.StorageValue())) return std::isfinite(*real);
    return true;
}
} // namespace

native_definition_detail::NativeWritePermissions::NativeWritePermissions(
        const narrative::ClassOperationContract& contract,
        const std::map<NativeFieldKey, NativeFieldBinding>& fields) {
    for (const auto& scope : contract.write_scopes) {
        // Alternatives within a scope are additive. Each inherited scope narrows the preceding ones.
        std::map<std::uint32_t, unsigned> permitted;
        for (const auto& write : scope) {
            const auto field = fields.find({write.component, write.id});
            if (field == fields.end()) continue;
            unsigned mask = Any;
            if (write.subject != "any") mask = Both | (write.subject == "actor" ? Actor : Target);
            permitted[field->second.field_id] |= mask;
        }
        if (by_field.empty()) {
            by_field.assign(permitted.begin(), permitted.end());
        } else {
            for (auto& [id, mask] : by_field) {
                const auto entry = permitted.find(id);
                mask &= entry == permitted.end() ? 0u : entry->second;
            }
            std::erase_if(by_field, [](const auto& entry) { return entry.second == 0; });
        }
        if (by_field.empty()) break;
    }
}

RuntimeError DefinitionRuntimeSession::Error(std::string* error, std::string_view message,
                              RuntimeError code) noexcept {
    try { if (error) *error = message; } catch (...) {}
    return code;
}

RuntimeError DefinitionRuntimeSession::CheckStateEntitiesAndContracts(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error) const {
    const bool allow_spawned = class_tag_field_id_ != 0 && !spawnable_contracts_.empty();
    if (checkpoint.definition_version != world_.definition_version || checkpoint.time_domain != world_.time_domain ||
        checkpoint.time_domain_version != world_.time_domain_version || checkpoint.profile != worldloom::kernel::WorldRuntimeProfile::RELATIONS ||
        checkpoint.time < world_.initial_time ||
        (!allow_spawned && checkpoint.entities.size() != contracts_.size()) ||
        (allow_spawned && checkpoint.entities.size() < contracts_.size()))
        return Error(error, "Runtime state does not match its complete world definition");
    for (const auto& [id, contracts] : contracts_) {
        const auto entity = checkpoint.entities.find({id});
        if (entity == checkpoint.entities.end() || entity->second.fields.size() != contracts.size())
            return Error(error, "Entity fields differ from their class definition");
        for (const auto& contract : contracts) {
            const auto field = entity->second.fields.find(contract.binding.field_id);
            if (field == entity->second.fields.end() || field->second.Kind() != contract.binding.kind ||
                !WithinRuntimeField(contract.field, field->second))
                return Error(error, contract.field.component + "/" + contract.field.id + " violates its class contract", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
        }
    }
    if (allow_spawned) {
        for (const auto& [identity, entity] : checkpoint.entities) {
            if (contracts_.contains(identity.value)) continue;
            const auto tag_it = entity.fields.find(class_tag_field_id_);
            if (tag_it == entity.fields.end() || tag_it->second.Kind() != worldloom::kernel::PropertyValueKind::TEXT)
                return Error(error, "Spawned entity is missing its declared class_tag");
            const auto& tag = std::get<std::string>(tag_it->second.StorageValue());
            const auto sc_it = spawnable_contracts_.find(tag);
            if (sc_it == spawnable_contracts_.end() || entity.fields.size() != sc_it->second.size())
                return Error(error, "Spawned entity fields differ from their class definition");
            for (const auto& contract : sc_it->second) {
                const auto field = entity.fields.find(contract.binding.field_id);
                if (field == entity.fields.end() || field->second.Kind() != contract.binding.kind ||
                    !WithinRuntimeField(contract.field, field->second))
                    return Error(error, contract.field.component + "/" + contract.field.id + " violates its class contract", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            }
        }
    }
    return RuntimeError::SUCCESS;
}

RuntimeError DefinitionRuntimeSession::CheckDeltaEntitiesAndContracts(
        const worldloom::kernel::WorldCheckpoint& checkpoint,
        std::span<const worldloom::kernel::PersistentIdentity> touched_entities,
        std::string* error) const {
    const bool allow_spawned = class_tag_field_id_ != 0 && !spawnable_contracts_.empty();
    if (checkpoint.definition_version != world_.definition_version || checkpoint.time_domain != world_.time_domain ||
        checkpoint.time_domain_version != world_.time_domain_version || checkpoint.profile != worldloom::kernel::WorldRuntimeProfile::RELATIONS ||
        checkpoint.time < world_.initial_time ||
        (!allow_spawned && checkpoint.entities.size() != contracts_.size()) ||
        (allow_spawned && checkpoint.entities.size() < contracts_.size()))
        return Error(error, "Runtime state does not match its complete world definition");
    for (const auto& identity : touched_entities) {
        const auto ent_it = checkpoint.entities.find(identity);
        if (ent_it == checkpoint.entities.end()) {
            if (contracts_.contains(identity.value)) {
                return Error(error, "Required declared entity is missing from runtime state");
            }
            continue;
        }
        const auto& entity = ent_it->second;
        if (const auto cit = contracts_.find(identity.value); cit != contracts_.end()) {
            if (entity.fields.size() != cit->second.size())
                return Error(error, "Entity fields differ from their class definition");
            for (const auto& contract : cit->second) {
                const auto field = entity.fields.find(contract.binding.field_id);
                if (field == entity.fields.end() || field->second.Kind() != contract.binding.kind ||
                    !WithinRuntimeField(contract.field, field->second))
                    return Error(error, contract.field.component + "/" + contract.field.id + " violates its class contract", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            }
        } else if (allow_spawned) {
            const auto tag_it = entity.fields.find(class_tag_field_id_);
            if (tag_it == entity.fields.end() || tag_it->second.Kind() != worldloom::kernel::PropertyValueKind::TEXT)
                return Error(error, "Spawned entity is missing its declared class_tag");
            const auto& tag = std::get<std::string>(tag_it->second.StorageValue());
            const auto sc_it = spawnable_contracts_.find(tag);
            if (sc_it == spawnable_contracts_.end() || entity.fields.size() != sc_it->second.size())
                return Error(error, "Spawned entity fields differ from their class definition");
            for (const auto& contract : sc_it->second) {
                const auto field = entity.fields.find(contract.binding.field_id);
                if (field == entity.fields.end() || field->second.Kind() != contract.binding.kind ||
                    !WithinRuntimeField(contract.field, field->second))
                    return Error(error, contract.field.component + "/" + contract.field.id + " violates its class contract", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            }
        } else {
            return Error(error, "Runtime state contains undeclared entity");
        }
    }
    return RuntimeError::SUCCESS;
}

RuntimeError DefinitionRuntimeSession::CheckModels(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error) const {
    for (const auto& model : models_) {
        const auto code = model.Validate(checkpoint, error);
        if (code != RuntimeError::SUCCESS) return code;
    }
    return RuntimeError::SUCCESS;
}

RuntimeError DefinitionRuntimeSession::CheckStateEntitiesAndModels(worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error) const {
    const auto code = CheckStateEntitiesAndContracts(checkpoint, error);
    if (code != RuntimeError::SUCCESS) return code;
    if (checkpoint.actions.empty() && !marker_actions_.empty()) {
        checkpoint.actions = marker_actions_;
    }
    return CheckModels(checkpoint, error);
}

RuntimeError DefinitionRuntimeSession::CheckDeltaEntitiesAndModels(
        worldloom::kernel::WorldCheckpoint& checkpoint,
        std::span<const worldloom::kernel::PersistentIdentity> touched_entities,
        std::string* error) const {
    const auto code = CheckDeltaEntitiesAndContracts(checkpoint, touched_entities, error);
    if (code != RuntimeError::SUCCESS) return code;
    if (checkpoint.actions.empty() && !marker_actions_.empty()) {
        checkpoint.actions = marker_actions_;
    }
    return CheckModels(checkpoint, error);
}

RuntimeError DefinitionRuntimeSession::CheckState(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error,
                                                  worldloom::kernel::ActionId min_history_action_id) const {
    const auto ec = CheckStateEntitiesAndContracts(checkpoint, error);
    if (ec != RuntimeError::SUCCESS) return ec;
    std::size_t definition_markers = 0;
    for (const auto& [id, action] : checkpoint.actions) {
        (void)id;
        if (action.request.rule_id != native_definition_detail::kDefinitionRule) continue;
        ++definition_markers;
        if (action.state != worldloom::kernel::ActionState::COMPLETED || action.rule_source != definition_source_ ||
            action.request.parameters != definition_tag_)
            return Error(error, "Saved world definition binding differs from the selected exact definition", RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
    }
    if (definition_markers != 1) return Error(error, "World definition binding is missing or duplicated", RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
    if (operation_checks_) {
        const auto code = operation_checks_->CheckHistory(checkpoint, error, min_history_action_id);
        if (code != RuntimeError::SUCCESS) return code;
    }
    return CheckModels(checkpoint, error);
}

RuntimeError DefinitionRuntimeSession::InstantiateClassFields(std::string_view class_tag,
        const std::vector<NativeEntityOverride>& overrides,
        std::map<std::uint32_t, worldloom::kernel::PropertyValue>* out_fields,
        std::string* error) const noexcept {
    try {
        if (!out_fields || class_tag_field_id_ == 0 || !world_.class_tag_field)
            return Error(error, "World definition does not declare spawnable classes");
        const std::string tag_str(class_tag);
        const auto sc_it = spawnable_contracts_.find(tag_str);
        if (sc_it == spawnable_contracts_.end())
            return Error(error, "Class tag is not declared in spawnable_classes");
        std::set<NativeFieldKey> seen;
        for (const auto& ov : overrides) {
            if (!seen.insert(ov.field).second)
                return Error(error, "Duplicate override field in SpawnClassEntity");
            const auto found = std::find_if(sc_it->second.begin(), sc_it->second.end(),
                [&](const FieldContract& c) { return c.binding.key == ov.field; });
            if (found == sc_it->second.end())
                return Error(error, "Override references an undeclared class field");
        }
        std::map<std::uint32_t, worldloom::kernel::PropertyValue> result;
        for (const auto& contract : sc_it->second) {
            Value val = contract.binding.key == *world_.class_tag_field
                ? Value(tag_str) : contract.field.default_value;
            const auto ov_it = std::find_if(overrides.begin(), overrides.end(),
                [&](const NativeEntityOverride& ov) { return ov.field == contract.binding.key; });
            if (ov_it != overrides.end()) val = ov_it->value;
            if (contract.binding.key == *world_.class_tag_field && val != Value(tag_str))
                return Error(error, "Spawned entity class_tag_field cannot differ from its class tag");
            worldloom::kernel::PropertyValue native;
            if (!narrative::field_class_detail::CanonicalPrimitive(val) ||
                !narrative::field_class_detail::Within(contract.field, val) ||
                !native_definition_detail::NativeValue(val, contract.binding.kind, native))
                return Error(error, contract.field.component + "/" + contract.field.id + " violates its class contract",
                    RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            result.emplace(contract.binding.field_id, std::move(native));
        }
        out_fields->swap(result);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Error(error, "Spawned entity field allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
    } catch (...) {
        return Error(error, "Spawned entity instantiation failed");
    }
}

RuntimeError DefinitionRuntimeSession::SpawnClassEntity(std::string_view class_tag,
        const std::vector<NativeEntityOverride>& overrides,
        std::optional<worldloom::kernel::PartitionId> partition_id,
        worldloom::kernel::PersistentIdentity requested_identity,
        worldloom::kernel::EntityReceipt* out_receipt,
        std::string* error) noexcept {
    if (!out_receipt) return Error(error, "SpawnClassEntity requires an output receipt");
    std::map<std::uint32_t, worldloom::kernel::PropertyValue> fields;
    const auto code = InstantiateClassFields(class_tag, overrides, &fields, error);
    if (code != RuntimeError::SUCCESS) return code;
    try {
        const auto receipt = partition_id.has_value()
            ? runtime_->CreateEntityInPartition(*partition_id, requested_identity, fields)
            : runtime_->CreateEntity(requested_identity, fields);
        if (!receipt.Succeeded()) return Error(error, "Runtime entity creation failed", receipt.error_code);
        *out_receipt = receipt;
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Error(error, "SpawnClassEntity allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
    } catch (...) {
        return Error(error, "SpawnClassEntity failed");
    }
}

RuntimeError DefinitionRuntimeSession::QueryCapability(std::string_view id, worldloom::kernel::PersistentIdentity subject,
        std::shared_ptr<const NativeCapabilityQueryResult>* output, std::string* error) const noexcept {
    using namespace native_definition_detail;
    try {
        if (!output) return Error(error, "Capability query requires a result owner");
        const auto use = std::find_if(world_.query_bindings.begin(), world_.query_bindings.end(), [&](const auto& binding) { return binding.id == id; });
        if (use == world_.query_bindings.end()) return Error(error, "Typed query binding is unavailable");
        const auto model = std::find_if(world_.models.begin(), world_.models.end(), [&](const auto& selected) { return selected.model == use->model; });
        if (model == world_.models.end()) return Error(error, "Typed query model is unavailable");
        const auto index = static_cast<std::size_t>(model - world_.models.begin());
        CapabilityContract contract, requirement;
        if (!capability_detail::Load(definition_.catalog, use->provider, kCapabilityContractSchema, contract, capability_detail::ReadContract) ||
            !capability_detail::Load(definition_.catalog, use->requirement, kCapabilityContractSchema, requirement, capability_detail::ReadContract))
            return Error(error, "Typed query contracts are unavailable");
        const auto boundary = runtime_->CaptureAdoptionBoundary();
        const auto entity = boundary.checkpoint.entities.find(subject);
        if (!use->inputs.empty() && entity == boundary.checkpoint.entities.end()) return Error(error, "Query subject is unavailable", RuntimeError::ERR_WORLD_ENTITY_NOT_FOUND);
        for (const auto& [input, key] : use->inputs) {
            const auto field = std::find_if(world_.fields.begin(), world_.fields.end(), [&](const auto& binding) { return binding.key == key; });
            const auto expected = std::find_if(requirement.inputs.begin(), requirement.inputs.end(), [&](const auto& domain) { return domain.id == input; });
            const auto accepted = std::find_if(contract.inputs.begin(), contract.inputs.end(), [&](const auto& domain) { return domain.id == input; });
            if (field == world_.fields.end() || expected == requirement.inputs.end() || accepted == contract.inputs.end())
                return Error(error, "Typed query input binding is invalid");
            const auto value = entity->second.fields.find(field->field_id);
            if (value == entity->second.fields.end() || !narrative::field_class_detail::Within(*expected, CommonValue(value->second)) ||
                !narrative::field_class_detail::Within(*accepted, CommonValue(value->second)))
                return Error(error, "Query input " + input + " is outside its checked domain", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
        }
        const auto& descriptor = providers_[index]->descriptor;
        const auto capability = std::find_if(descriptor.capabilities.begin(), descriptor.capabilities.end(), [&](const auto& binding) { return binding.reference == use->provider; });
        if (capability == descriptor.capabilities.end()) return Error(error, "Typed query provider is unavailable");
        std::shared_ptr<const worldloom::package::WorldModelQueryResult> native;
        auto code = models_[index].Query(*runtime_, subject, capability->query, &native, error);
        if (code != RuntimeError::SUCCESS) return code;
        const auto state = native->knowledge == worldloom::package::WorldModelKnowledge::KNOWN ? "known" :
            native->knowledge == worldloom::package::WorldModelKnowledge::UNKNOWN ? "unknown" : "unsupported";
        if (std::find(contract.results.begin(), contract.results.end(), state) == contract.results.end() ||
            std::find(requirement.results.begin(), requirement.results.end(), state) == requirement.results.end())
            return Error(error, "Query returned a state outside its capability contract");
        auto result = std::make_shared<NativeCapabilityQueryResult>();
        result->requirement = use->requirement; result->provider = use->provider; result->native = native;
        if (native->value) {
            auto value = CommonValue(*native->value);
            if (!narrative::field_class_detail::Within(contract.output, value))
                return Error(error, "Query output violates its provider contract", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            Value mapped;
            DefinitionDiagnostic diagnostic;
            const auto mapped_code = MapCapabilityValue(definition_.catalog, use->mappings, value, mapped, &diagnostic);
            if (mapped_code != DefinitionError::NONE)
                return Error(error, diagnostic.message, mapped_code == DefinitionError::ALLOCATION_FAILED ?
                    RuntimeError::ERR_WORLD_ALLOCATION_FAILED : RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            if (!narrative::field_class_detail::Within(requirement.output, mapped))
                return Error(error, "Mapped query output violates its requirement", RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
            result->value = std::move(mapped);
        }
        const auto* reports = CompatibilityReports();
        if (!reports) return Error(error, "Query compatibility report is unavailable");
        for (const auto& item : std::get<Value::Array>(reports->data)) {
            const auto* name = Text(core::Member(item, "id"));
            const auto* report = core::Member(item, "report");
            if (name && *name == id && report) {
                const auto* identity = Text(core::Member(*report, "input_id"));
                if (identity) result->check_id = *identity;
            }
        }
        if (result->check_id.empty()) return Error(error, "Query compatibility input identity is unavailable");
        if (!runtime_->MatchesAdoptionBoundary(boundary)) return Error(error, "Query boundary changed", RuntimeError::ERR_WORLD_STALE_REVISION);
        std::shared_ptr<const NativeCapabilityQueryResult> owned = std::move(result);
        output->swap(owned);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) { return Error(error, "Capability query allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "Capability query failed"); }
}

RuntimeError DefinitionRuntimeSession::SubmitAction(const worldloom::kernel::ActionRequest& request,
                              std::shared_ptr<const worldloom::kernel::ActionReceipt>* output,
                              std::string* error,core::Value::Array* observations) noexcept {
    if (!output || request.rule_id == native_definition_detail::kDefinitionRule || worldloom::package::model_detail::Reserved(request.rule_id))
        return Error(error, "Action cannot access definition or model binding operations");
    try {
        std::string reason;
        std::vector<worldloom::kernel::PersistentIdentity> declared;
        std::optional<std::span<const worldloom::kernel::PersistentIdentity>> validation_entities;
        if (!spawnable_contracts_.empty() && std::none_of(models_.begin(), models_.end(),
                [](const auto& model) { return model.CheckpointValidationReadsEntities(); })) {
            declared.reserve(contracts_.size());
            for (const auto& [id, contract] : contracts_) {
                (void)contract;
                declared.push_back(worldloom::kernel::PersistentIdentity{id});
            }
            validation_entities.emplace(declared);
        }
        const auto code = runtime_->SubmitActionWithDeltaValidationScope(
            request,
            [this](worldloom::kernel::WorldCheckpoint& checkpoint,
                   std::span<const worldloom::kernel::PersistentIdentity> touched,
                   std::string* validation_error) {
                return CheckDeltaEntitiesAndModels(checkpoint, touched, validation_error);
            },
            validation_entities, output, &reason,observations);
        if (code != RuntimeError::SUCCESS) return Error(error, reason, code);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) { return Error(error, "Action candidate allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "Action candidate failed"); }
}

RuntimeError DefinitionRuntimeSession::StartLongAction(const worldloom::kernel::ActionRequest& request,
        std::shared_ptr<const worldloom::kernel::ActionReceipt>* output, std::string* error) noexcept {
    if (request.rule_id == native_definition_detail::kDefinitionRule || worldloom::package::model_detail::Reserved(request.rule_id))
        return Error(error, "Action cannot access definition or model binding operations");
    return ApplyAction([&](auto& candidate) { return candidate.StartLongAction(request); }, output, error);
}

RuntimeError DefinitionRuntimeSession::AdvanceLongAction(worldloom::kernel::ActionId action_id, worldloom::kernel::ActionState state,
        std::optional<worldloom::kernel::WorldTime> time, std::uint64_t request_id,
        std::shared_ptr<const worldloom::kernel::ActionReceipt>* output, std::string* error) noexcept {
    return ApplyAction([&](auto& candidate) { return candidate.AdvanceLongAction(action_id, state, time, request_id); }, output, error);
}

RuntimeError DefinitionRuntimeSession::AdvanceTime(worldloom::kernel::WorldTime target,
                             worldloom::kernel::Revision* out_revision,
                             std::string* error) noexcept {
    try {
        const auto code = runtime_->AdvanceTime(target, out_revision);
        if (code != RuntimeError::SUCCESS) return Error(error, "AdvanceTime failed", code);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) { return Error(error, "AdvanceTime allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "AdvanceTime failed"); }
}

RuntimeError DefinitionRuntimeSession::AdvanceModel(const VersionRef& reference, worldloom::kernel::WorldTime target, std::uint32_t boundaries,
                              std::string* error) noexcept {
    try {
        const auto selected = std::find_if(world_.models.begin(), world_.models.end(), [&](const auto& model) { return model.model == reference; });
        if (selected == world_.models.end()) return Error(error, "Model is not bound to this world");
        const auto index = static_cast<std::size_t>(selected - world_.models.begin());
        if (!models_[index].Valid() || boundaries > models_[index].Definition()->contract.max_boundaries_per_request)
            return Error(error, "Requested boundaries exceed the bound model contract");
        const auto start_time = runtime_->GetWorldTime();
        if (target < start_time) return RuntimeError::ERR_WORLD_TIME_REGRESSION;
        const auto& ev = models_[index].Definition()->evolution;
        if (!ev.next_boundary) return RuntimeError::ERR_WORLD_ACTION_INVALID;
        if (target == start_time) {
            std::optional<worldloom::kernel::WorldTime> next;
            const auto rc = ev.next_boundary(*runtime_, target, &next, error);
            if (rc != RuntimeError::SUCCESS) return rc;
            return next.has_value() ? RuntimeError::ERR_WORLD_ACTION_INVALID : RuntimeError::SUCCESS;
        }
        return runtime_->RunAtomicEvolution(
            [&](worldloom::kernel::WorldRuntime& rt, std::string* err) -> RuntimeError {
                std::uint32_t processed = 0;
                for (;;) {
                    const auto prev = rt.GetWorldTime();
                    std::optional<worldloom::kernel::WorldTime> next;
                    auto rc = ev.next_boundary(rt, target, &next, err);
                    if (rc != RuntimeError::SUCCESS) return rc;
                    if (prev == target) return next.has_value() ? RuntimeError::ERR_WORLD_ACTION_INVALID : RuntimeError::SUCCESS;
                    if (!next.has_value()) {
                        return rt.AdvanceTime(target);
                    }
                    if (*next <= prev || *next > target) return Error(err, "Model returned an out-of-range boundary", RuntimeError::ERR_WORLD_ACTION_INVALID);
                    if (processed == boundaries) return Error(err, "Evolution boundary budget exceeded", RuntimeError::ERR_WORLD_REACTION_BUDGET_EXCEEDED);
                    rc = rt.AdvanceTime(*next);
                    if (rc != RuntimeError::SUCCESS) return rc;
                    if (ev.process_due) {
                        rc = ev.process_due(rt, *next, err);
                        if (rc != RuntimeError::SUCCESS) return rc;
                    }
                    if (rt.GetWorldTime() != *next) return RuntimeError::ERR_WORLD_ACTION_INVALID;
                    if (ev.complete_actions) {
                        rc = ev.complete_actions(rt, *next, err);
                        if (rc != RuntimeError::SUCCESS) return rc;
                    }
                    if (rt.GetWorldTime() != *next) return RuntimeError::ERR_WORLD_ACTION_INVALID;
                    ++processed;
                }
            },
            [this](const worldloom::kernel::WorldSnapshot& snap, std::string* err) -> RuntimeError {
                worldloom::kernel::WorldCheckpoint shell;
                shell.schema_version = worldloom::kernel::kRelationsWorldCheckpointSchemaVersion;
                shell.profile = worldloom::kernel::WorldRuntimeProfile::RELATIONS;
                shell.address = snap.address;
                shell.time_domain = world_.time_domain;
                shell.definition_version = world_.definition_version;
                shell.time_domain_version = world_.time_domain_version;
                shell.revision = snap.revision;
                shell.time = snap.time;
                shell.entities = snap.entities;
                shell.relations = snap.relations;
                return CheckStateEntitiesAndModels(shell, err);
            },
            error);
    } catch (const std::bad_alloc&) { return Error(error, "Model candidate allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "Model candidate failed"); }
}

RuntimeError DefinitionRuntimeSession::AdvanceWorld(worldloom::kernel::WorldTime target, std::uint32_t boundaries,
                              std::string* error) noexcept {
    try {
        for (const auto& model : models_) {
            if (!model.Valid() || boundaries > model.Definition()->contract.max_boundaries_per_request)
                return Error(error, "Requested boundaries exceed a bound model contract");
        }
        const auto start_time = runtime_->GetWorldTime();
        if (target < start_time) return RuntimeError::ERR_WORLD_TIME_REGRESSION;

        std::vector<std::size_t> due_indices;
        due_indices.reserve(models_.size());
        auto find_earliest = [&](const worldloom::kernel::WorldRuntime& rt,
                                 std::optional<worldloom::kernel::WorldTime>* out_next,
                                 std::string* err) -> RuntimeError {
            due_indices.clear();
            std::optional<worldloom::kernel::WorldTime> earliest;
            for (std::size_t i = 0; i < models_.size(); ++i) {
                const auto& ev = models_[i].Definition()->evolution;
                if (!ev.next_boundary) return RuntimeError::ERR_WORLD_ACTION_INVALID;
                std::optional<worldloom::kernel::WorldTime> cand;
                const auto rc = ev.next_boundary(rt, target, &cand, err);
                if (rc != RuntimeError::SUCCESS) return rc;
                if (!cand.has_value()) continue;
                if (!earliest.has_value() || *cand < *earliest) {
                    earliest = *cand;
                    due_indices.clear();
                    due_indices.push_back(i);
                } else if (*cand == *earliest) {
                    due_indices.push_back(i);
                }
            }
            *out_next = earliest;
            return RuntimeError::SUCCESS;
        };

        if (target == start_time) {
            std::optional<worldloom::kernel::WorldTime> next;
            const auto rc = find_earliest(*runtime_, &next, error);
            if (rc != RuntimeError::SUCCESS) return rc;
            return next.has_value() ? RuntimeError::ERR_WORLD_ACTION_INVALID : RuntimeError::SUCCESS;
        }

        return runtime_->RunAtomicEvolution(
            [&](worldloom::kernel::WorldRuntime& rt, std::string* err) -> RuntimeError {
                std::uint32_t processed = 0;
                for (;;) {
                    const auto prev = rt.GetWorldTime();
                    std::optional<worldloom::kernel::WorldTime> next;
                    auto rc = find_earliest(rt, &next, err);
                    if (rc != RuntimeError::SUCCESS) return rc;
                    if (prev == target) return next.has_value() ? RuntimeError::ERR_WORLD_ACTION_INVALID : RuntimeError::SUCCESS;
                    if (!next.has_value()) {
                        return rt.AdvanceTime(target);
                    }
                    if (*next <= prev || *next > target) return Error(err, "World evolution returned an out-of-range boundary", RuntimeError::ERR_WORLD_ACTION_INVALID);
                    if (processed == boundaries) return Error(err, "World evolution boundary budget exceeded", RuntimeError::ERR_WORLD_REACTION_BUDGET_EXCEEDED);
                    rc = rt.AdvanceTime(*next);
                    if (rc != RuntimeError::SUCCESS) return rc;
                    for (const std::size_t idx : due_indices) {
                        const auto& ev = models_[idx].Definition()->evolution;
                        if (ev.process_due) {
                            rc = ev.process_due(rt, *next, err);
                            if (rc != RuntimeError::SUCCESS) return rc;
                        }
                    }
                    if (rt.GetWorldTime() != *next) return RuntimeError::ERR_WORLD_ACTION_INVALID;
                    for (const std::size_t idx : due_indices) {
                        const auto& ev = models_[idx].Definition()->evolution;
                        if (ev.complete_actions) {
                            rc = ev.complete_actions(rt, *next, err);
                            if (rc != RuntimeError::SUCCESS) return rc;
                        }
                    }
                    if (rt.GetWorldTime() != *next) return RuntimeError::ERR_WORLD_ACTION_INVALID;
                    ++processed;
                }
            },
            [this](const worldloom::kernel::WorldSnapshot& snap, std::string* err) -> RuntimeError {
                worldloom::kernel::WorldCheckpoint shell;
                shell.schema_version = worldloom::kernel::kRelationsWorldCheckpointSchemaVersion;
                shell.profile = worldloom::kernel::WorldRuntimeProfile::RELATIONS;
                shell.address = snap.address;
                shell.time_domain = world_.time_domain;
                shell.definition_version = world_.definition_version;
                shell.time_domain_version = world_.time_domain_version;
                shell.revision = snap.revision;
                shell.time = snap.time;
                shell.entities = snap.entities;
                shell.relations = snap.relations;
                return CheckStateEntitiesAndModels(shell, err);
            },
            error);
    } catch (const std::bad_alloc&) { return Error(error, "World evolution allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "World evolution failed"); }
}

RuntimeError DefinitionRuntimeSession::Query(const VersionRef& reference, worldloom::kernel::PersistentIdentity subject, std::string_view query,
                       std::shared_ptr<const worldloom::package::WorldModelQueryResult>* output,
                       std::string* error) const noexcept {
    try {
        const auto selected = std::find_if(world_.models.begin(), world_.models.end(), [&](const auto& model) { return model.model == reference; });
        if (selected == world_.models.end()) return Error(error, "Model is not bound to this world");
        return models_[static_cast<std::size_t>(selected - world_.models.begin())].Query(*runtime_, subject, query, output, error);
    } catch (const std::bad_alloc&) { return Error(error, "Model query allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "Model query failed"); }
}

RuntimeError DefinitionRuntimeSession::RestoreCheckpointChecked(const worldloom::kernel::WorldCheckpoint& checkpoint,
                                          std::string* error) noexcept {
    try {
        if (checkpoint.address != runtime_->GetAddress()) {
            return Error(error, "Restored checkpoint address differs from the target session", RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
        }
        auto code = CheckState(checkpoint, error);
        if (code != RuntimeError::SUCCESS) return code;
        std::unique_ptr<worldloom::kernel::WorldRuntime> restored;
        code = runtime_->ReinstantiateFromCheckpoint(checkpoint, &restored, error);
        if (code != RuntimeError::SUCCESS) return code;
        std::map<worldloom::kernel::ActionId, worldloom::kernel::ActionRecord> refreshed_markers;
        for (const auto& [aid, rec] : checkpoint.actions) {
            if (rec.request.rule_id == native_definition_detail::kDefinitionRule ||
                worldloom::package::model_detail::Reserved(rec.request.rule_id)) {
                refreshed_markers.emplace(aid, rec);
            }
        }
        runtime_.swap(restored);
        marker_actions_.swap(refreshed_markers);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) { return Error(error, "Checkpoint restore allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "Checkpoint restore failed", RuntimeError::ERR_WORLD_CHECKPOINT_INVALID); }
}

RuntimeError DefinitionRuntimeSession::ForkBranch(const NativeRuntimeContext& child_context,
                            std::unique_ptr<DefinitionRuntimeSession>* out_branch,
                            std::string* error) const noexcept {
    try {
        if (!out_branch || !child_context.address.IsValid() || !child_context.adoption.authorize ||
            child_context.adoption.authority.value != world_.authority)
            return Error(error, "Branch fork requires valid child address and matching authority");
        std::unique_ptr<worldloom::kernel::WorldRuntime> branched_runtime;
        auto code = runtime_->CloneForBranch(child_context.address, &branched_runtime, error);
        if (code != RuntimeError::SUCCESS) return code;
        const auto branched_cp = branched_runtime->ExportCheckpoint();
        code = CheckState(branched_cp, error);
        if (code != RuntimeError::SUCCESS) return code;
        auto branch = std::make_unique<DefinitionRuntimeSession>();
        branch->definition_ = definition_;
        branch->world_ = world_;
        branch->models_ = models_;
        branch->providers_ = providers_;
        branch->contracts_ = contracts_;
        branch->class_tag_field_id_ = class_tag_field_id_;
        branch->spawnable_contracts_ = spawnable_contracts_;
        branch->operation_checks_ = operation_checks_;
        branch->definitions_ = definitions_;
        branch->definition_tag_ = definition_tag_;
        branch->definition_source_ = definition_source_;
        for (const auto& [aid, rec] : branched_cp.actions) {
            if (rec.request.rule_id == native_definition_detail::kDefinitionRule ||
                worldloom::package::model_detail::Reserved(rec.request.rule_id)) {
                branch->marker_actions_.emplace(aid, rec);
            }
        }
        branch->runtime_ = std::move(branched_runtime);
        out_branch->swap(branch);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) { return Error(error, "Branch fork allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "Branch fork failed"); }
}

RuntimeError DefinitionRuntimeSession::PlanMigrationTo(
    const DefinitionCatalog& /*target_catalog*/,
    const kernel::DefinitionLease& target_definition,
    std::vector<std::string>* out_warnings,
    std::vector<std::string>* out_manual_items,
    std::string* error
) const noexcept {
    using namespace native_definition_detail;
    try {
        if (out_warnings) out_warnings->clear();
        if (out_manual_items) out_manual_items->clear();
        if (!target_definition.Record()) {
            return Error(error, "Target definition lease is empty", RuntimeError::ERR_WORLD_MIGRATION_INVALID);
        }
        const auto entry = target_definition.catalog.Lookup(target_definition.Record()->reference);
        const auto schema = entry && entry->record ? target_definition.catalog.Lookup(entry->record->body.schema) : nullptr;
        const auto schema_text = schema
            ? std::string_view(reinterpret_cast<const char*>(schema->bytes.data()), schema->bytes.size())
            : std::string_view{};
        if (!entry || !entry->record || !schema ||
            (schema_text != kNativeWorldSchema && schema_text != kNativeSemanticWorldSchema && schema_text != kNativeDynamicWorldSchema)) {
            return Error(error, "Target world definition is not a supported native world schema", RuntimeError::ERR_WORLD_MIGRATION_INVALID);
        }
        const auto world_mode = schema_text == kNativeDynamicWorldSchema ? WorldSchemaMode::DYNAMIC
            : (schema_text == kNativeSemanticWorldSchema ? WorldSchemaMode::SEMANTIC : WorldSchemaMode::BASIC);
        NativeWorldDefinition target_world;
        if (!ReadWorld(entry->record->body.content, target_world, world_mode)) {
            return Error(error, "Target world definition content is invalid", RuntimeError::ERR_WORLD_MIGRATION_INVALID);
        }

        std::map<std::uint32_t, NativeFieldBinding> cur_by_id;
        for (const auto& f : world_.fields) cur_by_id.emplace(f.field_id, f);
        std::map<std::uint32_t, NativeFieldBinding> tgt_by_id;
        for (const auto& f : target_world.fields) tgt_by_id.emplace(f.field_id, f);

        std::vector<std::string> manual;
        std::vector<std::string> warnings;
        for (const auto& [fid, cur_f] : cur_by_id) {
            const auto tit = tgt_by_id.find(fid);
            if (tit == tgt_by_id.end()) {
                manual.push_back("field_removed:" + std::to_string(fid));
            } else if (tit->second.kind != cur_f.kind) {
                manual.push_back("field_kind_changed:" + std::to_string(fid));
            }
        }
        for (const auto& [fid, tgt_f] : tgt_by_id) {
            (void)tgt_f;
            if (!cur_by_id.contains(fid)) {
                warnings.push_back("field_added:" + std::to_string(fid));
            }
        }
        if (runtime_) {
            const auto cp = runtime_->ExportCheckpoint();
            if (!cp.active_actions.empty()) {
                warnings.push_back("active_long_actions:" + std::to_string(cp.active_actions.size()));
            }
        }
        if (out_warnings) *out_warnings = warnings;
        if (out_manual_items) *out_manual_items = manual;
        if (!manual.empty()) {
            return Error(error, "Target definition requires manual migration decisions for incompatible fields",
                         RuntimeError::ERR_WORLD_MIGRATION_INVALID);
        }
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Error(error, "Migration plan allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
    } catch (...) {
        return Error(error, "Migration planning failed", RuntimeError::ERR_WORLD_MIGRATION_INVALID);
    }
}

RuntimeError DefinitionRuntimeSession::ApplyMigrationTo(
    const DefinitionCatalog& target_catalog,
    const kernel::DefinitionLease& target_definition,
    const NativeRuntimeContext& target_context,
    std::string* error
) noexcept {
    try {
        std::vector<std::string> warnings;
        std::vector<std::string> manual;
        auto plan_rc = PlanMigrationTo(target_catalog, target_definition, &warnings, &manual, error);
        if (plan_rc != RuntimeError::SUCCESS) return plan_rc;

        const auto src_cp = runtime_->ExportCheckpoint();
        std::unique_ptr<DefinitionRuntimeSession> migrated;
        auto rc = DefinitionRuntimeFactory::Create(target_catalog, target_definition, target_context, &migrated, error);
        if (rc != RuntimeError::SUCCESS || !migrated) return rc;

        // Advance time monotonically if source is ahead of target's initial time.
        if (src_cp.time > migrated->runtime_->GetWorldTime()) {
            rc = migrated->runtime_->AdvanceTime(src_cp.time);
            if (rc != RuntimeError::SUCCESS) return rc;
        }

        std::set<std::uint32_t> target_field_ids;
        for (const auto& f : migrated->world_.fields) target_field_ids.insert(f.field_id);

        auto build_migrated_fields = [&](worldloom::kernel::PersistentIdentity eid,
                                         const worldloom::kernel::EntityState& src_ent) {
            std::map<std::uint32_t, worldloom::kernel::PropertyValue> out_fields;
            for (const auto& [fid, val] : src_ent.fields) {
                if (target_field_ids.contains(fid)) {
                    out_fields.emplace(fid, val);
                }
            }
            const auto cit = migrated->contracts_.find(eid.value);
            if (cit != migrated->contracts_.end()) {
                for (const auto& c : cit->second) {
                    if (!out_fields.contains(c.binding.field_id)) {
                        worldloom::kernel::PropertyValue def_val;
                        if (native_definition_detail::NativeValue(c.field.default_value, c.binding.kind, def_val)) {
                            out_fields.emplace(c.binding.field_id, std::move(def_val));
                        }
                    }
                }
            } else if (migrated->class_tag_field_id_ != 0) {
                const auto tag_it = out_fields.find(migrated->class_tag_field_id_);
                if (tag_it != out_fields.end() &&
                    tag_it->second.Kind() == worldloom::kernel::PropertyValueKind::TEXT) {
                    const auto sc_it = migrated->spawnable_contracts_.find(
                        std::get<std::string>(tag_it->second.StorageValue()));
                    if (sc_it != migrated->spawnable_contracts_.end()) {
                        for (const auto& c : sc_it->second) {
                            if (!out_fields.contains(c.binding.field_id)) {
                                worldloom::kernel::PropertyValue def_val;
                                if (native_definition_detail::NativeValue(c.field.default_value, c.binding.kind, def_val)) {
                                    out_fields.emplace(c.binding.field_id, std::move(def_val));
                                }
                            }
                        }
                    }
                }
            }
            return out_fields;
        };

        // Materialize any dynamically spawned source entities on the target runtime first so
        // every entity owns a valid immutable ENTITY_CREATED birth event.
        const auto existing_snap = migrated->runtime_->Snapshot();
        for (const auto& [eid, src_ent] : src_cp.entities) {
            if (existing_snap.entities.contains(eid)) continue;
            const auto fields = build_migrated_fields(eid, src_ent);
            const auto created = migrated->runtime_->CreateEntity(eid, fields);
            if (!created.Succeeded()) return created.error_code;
        }

        // Update fields of pre-existing entities cleanly and verify via RestoreCheckpointChecked.
        worldloom::kernel::WorldCheckpoint target_cp = migrated->runtime_->ExportCheckpoint();
        target_cp.next_identity = (std::max)(src_cp.next_identity, target_cp.next_identity);
        for (const auto& [eid, src_ent] : src_cp.entities) {
            const auto dst_it = target_cp.entities.find(eid);
            if (dst_it != target_cp.entities.end()) {
                dst_it->second.fields = build_migrated_fields(eid, src_ent);
            }
        }

        rc = migrated->RestoreCheckpointChecked(target_cp, error);
        if (rc != RuntimeError::SUCCESS) return rc;

        runtime_.swap(migrated->runtime_);
        definition_ = std::move(migrated->definition_);
        world_ = std::move(migrated->world_);
        models_ = std::move(migrated->models_);
        providers_ = std::move(migrated->providers_);
        contracts_ = std::move(migrated->contracts_);
        class_tag_field_id_ = migrated->class_tag_field_id_;
        spawnable_contracts_ = std::move(migrated->spawnable_contracts_);
        operation_checks_ = std::move(migrated->operation_checks_);
        definitions_ = std::move(migrated->definitions_);
        definition_tag_ = std::move(migrated->definition_tag_);
        definition_source_ = std::move(migrated->definition_source_);
        marker_actions_ = std::move(migrated->marker_actions_);
        return RuntimeError::SUCCESS;
    } catch (const std::bad_alloc&) {
        return Error(error, "Migration execution allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
    } catch (...) {
        return Error(error, "Migration execution failed", RuntimeError::ERR_WORLD_MIGRATION_INVALID);
    }
}

RuntimeError DefinitionRuntimeSession::Save(std::vector<std::uint8_t>& output, std::string* error) const noexcept {
    try {
        const auto checkpoint = runtime_->ExportCheckpoint();
        auto code = CheckState(checkpoint, error);
        if (code != RuntimeError::SUCCESS) return code;
        std::vector<std::uint8_t> state;
        code = worldloom::kernel::WorldCheckpointCodec::Encode(checkpoint, &state, error);
        if (code != RuntimeError::SUCCESS) return code;
        constexpr std::size_t limit = 128 * 1024 * 1024;
        if (definitions_.size() > limit / 4 || state.size() > limit / 4)
            return Error(error, "World save exceeds the native bundle limit");
        Value bundle(Value::Object{{"format", Value("worldloom.native-world/1")},
            {"definition", native_definition_detail::ToValue(definition_.Record()->reference)},
            {"definitions", Value(kernel::definition_detail::Hex(definitions_))},
            {"checkpoint", Value(kernel::definition_detail::Hex(state))}});
        auto limits = core::ValueLimits{};
        limits.max_bytes = limit;
        limits.max_string_bytes = limit;
        limits.max_nodes = 4u * 1024u * 1024u;
        const auto encoded = core::EncodeValue(bundle, output, limits);
        if (encoded == core::ValueError::ALLOCATION_FAILED) return Error(error, "World save allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
        return encoded == core::ValueError::NONE ? RuntimeError::SUCCESS : Error(error, "World save encoding failed");
    } catch (const std::bad_alloc&) { return Error(error, "World save allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Error(error, "World save failed"); }
}

RuntimeError DefinitionRuntimeFactory::Build(const DefinitionCatalog& catalog, const kernel::DefinitionLease& supplied,
                              const NativeRuntimeContext& context, const worldloom::kernel::WorldCheckpoint* saved,
                              std::unique_ptr<DefinitionRuntimeFactory::Session>* output, std::string* error) {
    using namespace native_definition_detail;
    if (!output || !supplied.Record() || !context.address.IsValid() || !context.adoption.authorize)
        return Session::Error(error, "World creation requires a definition, address and explicit model authorization");
    const auto entry = supplied.catalog.Lookup(supplied.Record()->reference);
    const auto schema = entry && entry->record ? supplied.catalog.Lookup(entry->record->body.schema) : nullptr;
    const auto schema_text = schema ? std::string_view(reinterpret_cast<const char*>(schema->bytes.data()), schema->bytes.size()) : std::string_view{};
    if (!entry || !entry->record || !schema ||
        (schema_text != kNativeWorldSchema && schema_text != kNativeSemanticWorldSchema && schema_text != kNativeDynamicWorldSchema))
        return Session::Error(error, "Native world definition is not registered with the expected schema");
    DefinitionCatalog pinned(supplied.catalog);
    kernel::CompiledDefinition checked;
    DefinitionDiagnostic diagnostic;
    const auto compiled = pinned.Compile(entry->record->body, checked, &diagnostic);
    if (compiled == DefinitionError::ALLOCATION_FAILED)
        return Session::Error(error, "World definition validation allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
    if (compiled != DefinitionError::NONE || checked.canonical_bytes != entry->bytes || checked.content_id != entry->reference.content_id)
        return Session::Error(error, diagnostic.message.empty() ? "World definition content differs from its reference" : diagnostic.message);
    auto session = std::make_unique<Session>();
    session->definition_ = {supplied.catalog, entry};
    const auto world_mode = schema_text == kNativeDynamicWorldSchema ? WorldSchemaMode::DYNAMIC
        : (schema_text == kNativeSemanticWorldSchema ? WorldSchemaMode::SEMANTIC : WorldSchemaMode::BASIC);
    if (!ReadWorld(entry->record->body.content, session->world_, world_mode) || session->world_.identity != entry->reference.resource ||
        context.adoption.authority.value != session->world_.authority)
        return Session::Error(error, "World identity or model authority differs from the complete definition");
    worldloom::kernel::RelationOptions options;
    if (!DecodeOptions(*supplied.catalog.Lookup(session->world_.runtime_options), options))
        return Session::Error(error, "Native world options are invalid");
    session->runtime_ = std::make_unique<worldloom::kernel::WorldRuntime>(context.address, session->world_.time_domain,
        session->world_.initial_time, session->world_.definition_version, session->world_.time_domain_version, options);
    auto operation_checks = std::make_shared<NativeOperationChecks>();
    for (const auto& field : session->world_.fields) operation_checks->fields.emplace(field.key, field);
    if (session->world_.class_tag_field.has_value()) {
        const auto tag_it = operation_checks->fields.find(*session->world_.class_tag_field);
        if (tag_it == operation_checks->fields.end() || tag_it->second.kind != worldloom::kernel::PropertyValueKind::TEXT)
            return Session::Error(error, "Dynamic world class_tag_field binding is invalid");
        session->class_tag_field_id_ = tag_it->second.field_id;
        operation_checks->class_tag_field_id = tag_it->second.field_id;
    }
    const auto build_operation_class = [&](const VersionRef& class_ref, NativeOperationClass& out_op_class, bool& has_ops) -> RuntimeError {
        has_ops = false;
        const auto class_entry = supplied.catalog.Lookup(class_ref);
        const auto* declarations = class_entry && class_entry->record ? core::Member(class_entry->record->body.content, "effective_operations") : nullptr;
        if (!declarations) return RuntimeError::SUCCESS;
        has_ops = true;
        out_op_class.definition = class_ref;
        std::vector<narrative::ClassOperationContract> operations;
        std::vector<narrative::ClassBehaviorBinding> behaviors;
        if (!ParseEffectiveOperations(*declarations, operations) ||
            !narrative::class_definition_detail::ParseBehaviors(*core::Member(class_entry->record->body.content, "effective_behaviors"), behaviors))
            return Session::Error(error, "Class operation contracts are invalid");
        for (const auto& behavior : behaviors) {
            const auto operation = std::find_if(operations.begin(), operations.end(), [&](const auto& item) { return item.behavior == behavior.id; });
            if (operation == operations.end()) return Session::Error(error, "Class operation contract is missing");
            const auto model_entry = supplied.catalog.Lookup(behavior.model);
            NativeModelDescriptor descriptor;
            if (!model_entry || !ReadDescriptor(*model_entry, descriptor)) return Session::Error(error, "Class operation model is missing");
            const auto source = descriptor.contract.rule_sources.find(behavior.rule_id);
            if (source == descriptor.contract.rule_sources.end()) return Session::Error(error, "Class operation rule source is missing");
            out_op_class.operations.emplace(behavior.rule_id, NativeOperationBinding{
                behavior, *operation, source->second, NativeWritePermissions(*operation, operation_checks->fields)});
        }
        return RuntimeError::SUCCESS;
    };
    for (const auto& entity : session->world_.entities) {
        std::vector<narrative::ClassField> fields;
        if (!ClassFields(supplied.catalog, entity.class_definition, entry->record->body.semantics, fields))
            return Session::Error(error, "Entity class is unavailable");
        std::map<std::uint32_t, worldloom::kernel::PropertyValue> values;
        std::vector<Session::FieldContract> contracts;
        for (const auto& field : fields) {
            const auto binding = std::find_if(session->world_.fields.begin(), session->world_.fields.end(),
                [&](const auto& value) { return value.key == NativeFieldKey{field.component, field.id}; });
            if (binding == session->world_.fields.end()) return Session::Error(error, "Field binding is missing");
            auto initial = field.default_value;
            const auto change = std::find_if(entity.overrides.begin(), entity.overrides.end(),
                [&](const auto& value) { return value.field == binding->key; });
            if (change != entity.overrides.end()) initial = change->value;
            worldloom::kernel::PropertyValue value;
            if (!NativeValue(initial, binding->kind, value)) return Session::Error(error, "Initial value cannot be represented by the native runtime");
            values.emplace(binding->field_id, value);
            contracts.push_back({*binding, field});
        }
        session->contracts_.emplace(entity.id, std::move(contracts));
        NativeOperationClass operation_class;
        bool has_ops = false;
        const auto op_rc = build_operation_class(entity.class_definition, operation_class, has_ops);
        if (op_rc != RuntimeError::SUCCESS) return op_rc;
        if (has_ops) operation_checks->classes.emplace(entity.id, std::move(operation_class));
        const auto created = session->runtime_->CreateEntity({entity.id}, values);
        if (!created.Succeeded()) return created.error_code;
    }
    for (const auto& sc : session->world_.spawnable_classes) {
        std::vector<narrative::ClassField> fields;
        if (!ClassFields(supplied.catalog, sc.class_definition, entry->record->body.semantics, fields))
            return Session::Error(error, "Spawnable entity class is unavailable");
        std::vector<Session::FieldContract> contracts;
        std::vector<NativeSpawnableFieldContract> op_contracts;
        for (const auto& field : fields) {
            const auto binding = std::find_if(session->world_.fields.begin(), session->world_.fields.end(),
                [&](const auto& value) { return value.key == NativeFieldKey{field.component, field.id}; });
            if (binding == session->world_.fields.end()) return Session::Error(error, "Spawnable field binding is missing");
            contracts.push_back({*binding, field});
            op_contracts.push_back({*binding, field});
        }
        session->spawnable_contracts_.emplace(sc.tag, std::move(contracts));
        operation_checks->spawnable_contracts.emplace(sc.tag, std::move(op_contracts));
        NativeOperationClass operation_class;
        bool has_ops = false;
        const auto op_rc = build_operation_class(sc.class_definition, operation_class, has_ops);
        if (op_rc != RuntimeError::SUCCESS) return op_rc;
        if (has_ops) operation_checks->spawnable_classes.emplace(sc.tag, std::move(operation_class));
    }
    std::vector<std::uint8_t> tag;
    const auto encoded_tag = core::EncodeValue(ToValue(entry->reference), tag);
    if (encoded_tag == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
    if (encoded_tag != core::ValueError::NONE)
        return Session::Error(error, "World binding tag could not be encoded");
    session->definition_tag_ = kernel::definition_detail::Hex(tag);
    std::uint64_t fingerprint = 0;
    const auto digest = std::string_view(entry->reference.content_id).substr(7, 16);
    std::from_chars(digest.data(), digest.data() + digest.size(), fingerprint, 16);
    session->definition_source_ = {"worldloom.definition", 1, fingerprint ? fingerprint : 1};
    auto code = session->runtime_->RegisterRule(kDefinitionRule, [expected_tag = session->definition_tag_](const worldloom::kernel::ActionSnapshot& snapshot) {
        worldloom::kernel::ActionEvaluation result;
        result.state = snapshot.request.parameters == expected_tag ? worldloom::kernel::ActionState::COMPLETED : worldloom::kernel::ActionState::REJECTED;
        return result;
    }, session->definition_source_);
    if (code != RuntimeError::SUCCESS) return code;
    worldloom::kernel::ActionRequest binding;
    binding.address = context.address;
    binding.actor = context.adoption.authority;
    binding.rule_id = kDefinitionRule;
    binding.parameters = session->definition_tag_;
    const auto adopted = session->runtime_->SubmitAction(binding);
    if (!adopted.Succeeded()) return adopted.error_code;

    worldloom::package::WorldModelRegistry models;
    for (const auto& selected : session->world_.models) {
        const auto provider = std::find_if(context.providers.begin(), context.providers.end(), [&](const auto& candidate) {
            return candidate && (candidate->instantiate || candidate->instantiate_with_catalog) &&
                   ProviderReference(*candidate) == selected.model;
        });
        if (provider == context.providers.end()) return Session::Error(error, "Exact native model implementation is not installed", RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
        const auto artifact = supplied.catalog.Lookup(selected.model);
        NativeModelDescriptor descriptor;
        if (!artifact || !ReadDescriptor(*artifact, descriptor)) return Session::Error(error, "Native model artifact is invalid");
        worldloom::package::WorldModelDefinition definition;
        if ((*provider)->instantiate_with_catalog) {
            code = (*provider)->instantiate_with_catalog(selected.parameters, session->world_.fields, supplied.catalog, definition, error);
        } else {
            code = (*provider)->instantiate(selected.parameters, session->world_.fields, definition, error);
        }
        if (code != RuntimeError::SUCCESS) return code;
        if (worldloom::package::model_detail::Canonical(definition.contract) != worldloom::package::model_detail::Canonical(descriptor.contract))
            return Session::Error(error, "Instantiated model contract differs from its exact artifact");
        code = models.Register(definition, error);
        if (code != RuntimeError::SUCCESS) return code;
        std::vector<worldloom::package::WorldModelLease> resolved;
        code = models.Resolve(definition.contract.key, &resolved, error);
        if (code != RuntimeError::SUCCESS) return code;
        if (resolved.empty()) return Session::Error(error, "Native model resolution returned no executable model");
        session->models_.push_back(resolved.back());
        session->providers_.push_back(*provider);
    }
    code = worldloom::package::WorldModelRegistry::Bind(*session->runtime_, session->models_, context.adoption, error);
    if (code != RuntimeError::SUCCESS) return code;
    if (!operation_checks->classes.empty() || !operation_checks->spawnable_classes.empty()) {
        session->operation_checks_ = operation_checks;
        for (const auto& model : session->models_) {
            for (const auto& [id, source] : model.Definition()->contract.rule_sources) {
                (void)source;
                code = session->runtime_->AddRuleChecksForDelta(id,
                    [checks = session->operation_checks_](const auto& snapshot, auto* message) { return checks->Before(snapshot, message); },
                    [checks = session->operation_checks_](const auto& snapshot, const auto& candidate, auto* message) { return checks->After(snapshot, candidate, message); });
                if (code != RuntimeError::SUCCESS) return code;
            }
        }
    }
    if (saved) {
        if (saved->address != context.address) return Session::Error(error, "Saved world address differs from the restoration target", RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
        code = session->CheckState(*saved, error);
        if (code != RuntimeError::SUCCESS) return code;
        std::unique_ptr<worldloom::kernel::WorldRuntime> restored;
        code = session->runtime_->ReinstantiateFromCheckpoint(*saved, &restored, error);
        if (code != RuntimeError::SUCCESS) return code;
        session->runtime_ = std::move(restored);
    }
    const auto built_checkpoint = session->runtime_->ExportCheckpoint();
    code = session->CheckState(built_checkpoint, error);
    if (code != RuntimeError::SUCCESS) return code;
    for (const auto& [aid, rec] : built_checkpoint.actions) {
        if (rec.request.rule_id == native_definition_detail::kDefinitionRule ||
            worldloom::package::model_detail::Reserved(rec.request.rule_id)) {
            session->marker_actions_.emplace(aid, rec);
        }
    }
    const auto exported = catalog.Export(supplied.catalog, session->definitions_, &diagnostic);
    if (exported != DefinitionError::NONE)
        return Session::Error(error, diagnostic.message, exported == DefinitionError::ALLOCATION_FAILED ? RuntimeError::ERR_WORLD_ALLOCATION_FAILED : RuntimeError::ERR_WORLD_DEFINITION_INVALID);
    output->swap(session);
    return RuntimeError::SUCCESS;
}

RuntimeError DefinitionRuntimeFactory::Create(const DefinitionCatalog& catalog, const kernel::DefinitionLease& definition,
                               const NativeRuntimeContext& context, std::unique_ptr<DefinitionRuntimeFactory::Session>* output,
                               std::string* error) noexcept {
    try { return Build(catalog, definition, context, nullptr, output, error); }
    catch (const std::bad_alloc&) { return Session::Error(error, "World creation allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Session::Error(error, "World creation failed"); }
}

RuntimeError DefinitionRuntimeFactory::Restore(std::span<const std::uint8_t> bytes, const DefinitionCatalog& installed,
                                const NativeRuntimeContext& context, std::unique_ptr<DefinitionRuntimeFactory::Session>* output,
                                std::string* error) noexcept {
    using namespace native_definition_detail;
    try {
        if (!output) return Session::Error(error, "World restoration requires an output owner");
        auto limits = core::ValueLimits{};
        limits.max_bytes = 128 * 1024 * 1024;
        limits.max_string_bytes = limits.max_bytes;
        limits.max_nodes = 4u * 1024u * 1024u;
        Value bundle;
        const auto decoded = core::DecodeValue(bytes, bundle, limits);
        if (decoded == core::ValueError::ALLOCATION_FAILED) return Session::Error(error, "World restore allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED);
        if (decoded != core::ValueError::NONE || !kernel::definition_detail::ObjectSize(bundle, 4))
            return Session::Error(error, "Native world bundle is invalid", RuntimeError::ERR_WORLD_CHECKPOINT_INVALID);
        const auto* format = Text(core::Member(bundle, "format"));
        const auto* reference_value = core::Member(bundle, "definition");
        const auto* definitions = Text(core::Member(bundle, "definitions"));
        const auto* state = Text(core::Member(bundle, "checkpoint"));
        VersionRef reference;
        if (!format || *format != "worldloom.native-world/1" || !reference_value || !Parse(*reference_value, reference) || !definitions || !state)
            return Session::Error(error, "Native world bundle fields are invalid", RuntimeError::ERR_WORLD_CHECKPOINT_INVALID);
        std::vector<std::uint8_t> definition_bytes, state_bytes;
        if (!kernel::definition_detail::Unhex(*definitions, limits.max_bytes / 4, definition_bytes) ||
            !kernel::definition_detail::Unhex(*state, limits.max_bytes / 4, state_bytes))
            return Session::Error(error, "Native world bundle bytes are invalid", RuntimeError::ERR_WORLD_CHECKPOINT_INVALID);
        DefinitionCatalog restored(installed.Snapshot());
        DefinitionDiagnostic diagnostic;
        const auto restored_catalog = restored.Restore(definition_bytes, restored.Snapshot().Revision(), &diagnostic);
        if (restored_catalog != DefinitionError::NONE)
            return Session::Error(error, diagnostic.message, restored_catalog == DefinitionError::ALLOCATION_FAILED ? RuntimeError::ERR_WORLD_ALLOCATION_FAILED : RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
        const auto definition = restored.Acquire(reference);
        if (!definition.Record()) return Session::Error(error, "Saved exact world definition is missing", RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
        worldloom::kernel::WorldCheckpoint checkpoint;
        const auto state_result = worldloom::kernel::WorldCheckpointCodec::Decode(state_bytes, &checkpoint, error);
        if (state_result != RuntimeError::SUCCESS) return state_result;
        return Build(restored, definition, context, &checkpoint, output, error);
    } catch (const std::bad_alloc&) { return Session::Error(error, "World restoration allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Session::Error(error, "World restoration failed", RuntimeError::ERR_WORLD_CHECKPOINT_INVALID); }
}

RuntimeError DefinitionRuntimeFactory::RestoreFromCheckpoint(const DefinitionCatalog& catalog, const kernel::DefinitionLease& definition,
                                              const NativeRuntimeContext& context,
                                              const worldloom::kernel::WorldCheckpoint& checkpoint,
                                              std::unique_ptr<DefinitionRuntimeFactory::Session>* output,
                                              std::string* error) noexcept {
    try { return Build(catalog, definition, context, &checkpoint, output, error); }
    catch (const std::bad_alloc&) { return Session::Error(error, "World checkpoint restoration allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
    catch (...) { return Session::Error(error, "World checkpoint restoration failed", RuntimeError::ERR_WORLD_CHECKPOINT_INVALID); }
}

} // namespace worldloom::package
