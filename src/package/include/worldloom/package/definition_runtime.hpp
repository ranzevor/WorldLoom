#pragma once

#include <worldloom/driver/partitioned_spatial_field.hpp>
#include <worldloom/driver/service_router.hpp>
#include <worldloom/narrative/episodic_memory_store.hpp>
#include <worldloom/narrative/epistemic_belief_graph.hpp>
#include <worldloom/narrative/msnt_narrative_tree.hpp>
#include <worldloom/package/native_model_definition.hpp>
#include <worldloom/sensory/multisensory_pipeline.hpp>
#include <algorithm>
#include <map>
#include <set>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace worldloom::package {

struct NativeEntityOverride {
    NativeFieldKey field;
    Value value;
};
struct NativeEntityDefinition {
    std::uint64_t id = 0;
    VersionRef class_definition;
    std::vector<NativeEntityOverride> overrides;
};
struct NativeModelSelection {
    VersionRef model;
    Value parameters;
};
struct NativeCapabilityRequirement {
    VersionRef model, capability;
};
struct NativeQueryBinding {
    ~NativeQueryBinding() = default;
    std::string id;
    VersionRef model, requirement, provider;
    std::vector<VersionRef> mappings = std::vector<VersionRef>(0);
    std::vector<std::pair<std::string, NativeFieldKey>> inputs = std::vector<std::pair<std::string, NativeFieldKey>>(0);
};
struct NativeSpawnableClass {
    ~NativeSpawnableClass() = default;
    std::string tag;
    VersionRef class_definition;
};
struct NativeWorldDefinition {
    ResourceRef identity;
    VersionRef runtime_options;
    std::uint32_t time_domain = 1;
    std::uint64_t definition_version = 1, time_domain_version = 1, authority = 0;
    std::int64_t initial_time = 0;
    std::vector<NativeFieldBinding> fields;
    std::vector<NativeEntityDefinition> entities;
    std::vector<NativeModelSelection> models;
    std::vector<NativeCapabilityRequirement> requirements;
    std::vector<NativeQueryBinding> query_bindings = std::vector<NativeQueryBinding>(0);
    std::optional<NativeFieldKey> class_tag_field;
    std::vector<NativeSpawnableClass> spawnable_classes = std::vector<NativeSpawnableClass>(0);
};
struct NativeRuntimeContext {
    worldloom::kernel::WorldAddress address;
    worldloom::package::WorldModelAdoptionContext adoption;
    std::vector<std::shared_ptr<const NativeModelProvider>> providers;
};

namespace native_definition_detail {

inline bool ReadInt(const Value* value, std::int64_t& output) {
    const auto* text = Text(value);
    if (!text) return false;
    const auto parsed = std::from_chars(text->data(), text->data() + text->size(), output);
    return parsed.ec == std::errc{} && parsed.ptr == text->data() + text->size() && std::to_string(output) == *text;
}

inline Value QueryBindingValue(const NativeQueryBinding& binding) {
    Value::Array mappings, inputs;
    for (const auto& mapping : binding.mappings) mappings.push_back(ToValue(mapping));
    for (const auto& [id, field] : binding.inputs) inputs.emplace_back(Value::Object{
        {"id", Value(id)}, {"component", Value(field.first)}, {"field", Value(field.second)}});
    return Value(Value::Object{{"id", Value(binding.id)}, {"model", ToValue(binding.model)},
        {"requirement", ToValue(binding.requirement)}, {"provider", ToValue(binding.provider)},
        {"mappings", Value(std::move(mappings))}, {"inputs", Value(std::move(inputs))}});
}

enum class WorldSchemaMode : std::uint8_t { BASIC = 0, SEMANTIC = 1, DYNAMIC = 2 };

inline Value WorldValue(const NativeWorldDefinition& world, WorldSchemaMode mode = WorldSchemaMode::BASIC) {
    const bool typed_queries = mode != WorldSchemaMode::BASIC;
    Value::Array fields, entities, models, requirements;
    for (const auto& field : world.fields) fields.emplace_back(Value::Object{
        {"component", Value(field.key.first)}, {"field", Value(field.key.second)},
        {"field_id", UInt(field.field_id)}, {"kind", UInt(static_cast<std::uint8_t>(field.kind))}});
    for (const auto& entity : world.entities) {
        Value::Array overrides;
        for (const auto& change : entity.overrides) overrides.emplace_back(Value::Object{
            {"component", Value(change.field.first)}, {"field", Value(change.field.second)}, {"value", change.value}});
        entities.emplace_back(Value::Object{{"id", UInt(entity.id)}, {"class", ToValue(entity.class_definition)},
            {"overrides", Value(std::move(overrides))}});
    }
    for (const auto& model : world.models) models.emplace_back(Value::Object{{"model", ToValue(model.model)}, {"parameters", model.parameters}});
    for (const auto& requirement : world.requirements) requirements.emplace_back(Value::Object{
        {"model", ToValue(requirement.model)}, {"capability", ToValue(requirement.capability)}});
    Value result(Value::Object{{"identity", ToValue(world.identity)}, {"runtime_options", ToValue(world.runtime_options)},
        {"time_domain", UInt(world.time_domain)}, {"definition_version", UInt(world.definition_version)},
        {"time_domain_version", UInt(world.time_domain_version)}, {"initial_time", Value(std::to_string(world.initial_time))},
        {"authority", UInt(world.authority)}, {"fields", Value(std::move(fields))}, {"entities", Value(std::move(entities))},
        {"models", Value(std::move(models))}, {"requirements", Value(std::move(requirements))}});
    if (typed_queries) {
        Value::Array queries;
        for (const auto& query : world.query_bindings) queries.push_back(QueryBindingValue(query));
        std::get<Value::Object>(result.data).emplace_back("query_bindings", Value(std::move(queries)));
    }
    if (mode == WorldSchemaMode::DYNAMIC) {
        const NativeFieldKey tag_key = world.class_tag_field.value_or(NativeFieldKey{});
        std::get<Value::Object>(result.data).emplace_back("class_tag_field", Value(Value::Object{
            {"component", Value(tag_key.first)}, {"field", Value(tag_key.second)}}));
        Value::Array spawnables;
        for (const auto& sc : world.spawnable_classes) {
            spawnables.emplace_back(Value::Object{{"tag", Value(sc.tag)}, {"class", ToValue(sc.class_definition)}});
        }
        std::get<Value::Object>(result.data).emplace_back("spawnable_classes", Value(std::move(spawnables)));
    }
    return result;
}

inline bool ReadWorld(const Value& value, NativeWorldDefinition& world, WorldSchemaMode mode = WorldSchemaMode::BASIC) {
    const bool typed_queries = mode != WorldSchemaMode::BASIC;
    if (mode == WorldSchemaMode::BASIC && !kernel::definition_detail::ObjectSize(value, 11)) return false;
    if (mode == WorldSchemaMode::SEMANTIC && (!narrative::field_class_detail::AllowedMembers(value, {"identity", "runtime_options", "time_domain",
        "definition_version", "time_domain_version", "initial_time", "authority", "fields", "entities", "models", "requirements",
        "query_bindings", "compatibility"}) || (!kernel::definition_detail::ObjectSize(value, 12) &&
        !kernel::definition_detail::ObjectSize(value, 13)))) return false;
    if (mode == WorldSchemaMode::DYNAMIC && (!narrative::field_class_detail::AllowedMembers(value, {"identity", "runtime_options", "time_domain",
        "definition_version", "time_domain_version", "initial_time", "authority", "fields", "entities", "models", "requirements",
        "query_bindings", "class_tag_field", "spawnable_classes", "compatibility"}) || (!kernel::definition_detail::ObjectSize(value, 14) &&
        !kernel::definition_detail::ObjectSize(value, 15)))) return false;
    const auto* identity = core::Member(value, "identity");
    const auto* options = core::Member(value, "runtime_options");
    std::uint64_t time_domain = 0;
    if (!identity || !options || !Parse(*identity, world.identity) || !Parse(*options, world.runtime_options) ||
        world.identity.kind != "definition" || !ReadUInt(core::Member(value, "time_domain"), time_domain) ||
        !time_domain || time_domain > (std::numeric_limits<std::uint32_t>::max)() ||
        !ReadUInt(core::Member(value, "definition_version"), world.definition_version) || !world.definition_version ||
        !ReadUInt(core::Member(value, "time_domain_version"), world.time_domain_version) || !world.time_domain_version ||
        !ReadInt(core::Member(value, "initial_time"), world.initial_time) ||
        !ReadUInt(core::Member(value, "authority"), world.authority) || !world.authority) return false;
    world.time_domain = static_cast<std::uint32_t>(time_domain);
    const auto array = [&](std::string_view name) -> const Value::Array* {
        const auto* item = core::Member(value, name);
        return item ? std::get_if<Value::Array>(&item->data) : nullptr;
    };
    const auto* fields = array("fields");
    const auto* entities = array("entities");
    const auto* models = array("models");
    const auto* requirements = array("requirements");
    if (!fields || !entities || entities->empty() || !models || models->empty() || models->size() > 32 || !requirements) return false;
    std::set<std::uint32_t> field_ids;
    std::set<NativeFieldKey> field_keys;
    for (const auto& item : *fields) {
        NativeFieldBinding field;
        std::uint64_t id = 0;
        if (!kernel::definition_detail::ObjectSize(item, 4) || !ReadKey(item, field.key) ||
            !ReadKind(core::Member(item, "kind"), field.kind) || !ReadUInt(core::Member(item, "field_id"), id) ||
            !id || id > (std::numeric_limits<std::uint32_t>::max)()) return false;
        field.field_id = static_cast<std::uint32_t>(id);
        if (!field_ids.insert(field.field_id).second || !field_keys.insert(field.key).second) return false;
        world.fields.push_back(std::move(field));
    }
    std::set<std::uint64_t> entity_ids;
    for (const auto& item : *entities) {
        NativeEntityDefinition entity;
        const auto* class_ref = core::Member(item, "class");
        const auto* changes = core::Member(item, "overrides");
        const auto* overrides = changes ? std::get_if<Value::Array>(&changes->data) : nullptr;
        if (!kernel::definition_detail::ObjectSize(item, 3) || !ReadUInt(core::Member(item, "id"), entity.id) ||
            !entity.id || !entity_ids.insert(entity.id).second || !class_ref || !Parse(*class_ref, entity.class_definition) || !overrides) return false;
        std::set<NativeFieldKey> changed;
        for (const auto& change : *overrides) {
            NativeEntityOverride override_value;
            const auto* field_value = core::Member(change, "value");
            if (!kernel::definition_detail::ObjectSize(change, 3) || !ReadKey(change, override_value.field) || !field_value ||
                !changed.insert(override_value.field).second) return false;
            override_value.value = *field_value;
            entity.overrides.push_back(std::move(override_value));
        }
        world.entities.push_back(std::move(entity));
    }
    if (!entity_ids.contains(world.authority)) return false;
    std::set<VersionRef> selected;
    for (const auto& item : *models) {
        NativeModelSelection model;
        const auto* reference = core::Member(item, "model");
        const auto* parameters = core::Member(item, "parameters");
        if (!kernel::definition_detail::ObjectSize(item, 2) || !reference || !parameters || !Parse(*reference, model.model) ||
            model.model.resource.kind != "model" || !selected.insert(model.model).second) return false;
        model.parameters = *parameters;
        world.models.push_back(std::move(model));
    }
    for (const auto& item : *requirements) {
        NativeCapabilityRequirement requirement;
        const auto* model = core::Member(item, "model");
        const auto* capability = core::Member(item, "capability");
        if (!kernel::definition_detail::ObjectSize(item, 2) || !model || !capability ||
            !Parse(*model, requirement.model) || !Parse(*capability, requirement.capability) || !selected.contains(requirement.model)) return false;
        world.requirements.push_back(std::move(requirement));
    }
    if (typed_queries) {
        const auto* queries = array("query_bindings");
        if (!queries || queries->size() > 128) return false;
        std::set<std::string> names;
        for (const auto& item : *queries) {
            NativeQueryBinding binding;
            const auto* id = Text(core::Member(item, "id"));
            const auto* model = core::Member(item, "model");
            const auto* requirement = core::Member(item, "requirement");
            const auto* provider = core::Member(item, "provider");
            if (!kernel::definition_detail::ObjectSize(item, 6) || !id || !kernel::definition_detail::Identifier(*id) ||
                !names.insert(*id).second || !model || !requirement || !provider ||
                !Parse(*model, binding.model) || !selected.contains(binding.model) || !Parse(*requirement, binding.requirement) ||
                !Parse(*provider, binding.provider) || !capability_detail::ReadList(core::Member(item, "mappings"), binding.mappings,
                    capability_detail::ReadReference)) return false;
            binding.id = *id;
            const auto* values = core::Member(item, "inputs");
            const auto* inputs = values ? std::get_if<Value::Array>(&values->data) : nullptr;
            if (!inputs) return false;
            std::set<std::string> input_names;
            for (const auto& input : *inputs) {
                const auto* name = Text(core::Member(input, "id"));
                NativeFieldKey field;
                if (!kernel::definition_detail::ObjectSize(input, 3) || !name || !kernel::definition_detail::Identifier(*name) ||
                    !input_names.insert(*name).second || !ReadKey(input, field)) return false;
                binding.inputs.emplace_back(*name, std::move(field));
            }
            std::sort(binding.inputs.begin(), binding.inputs.end());
            world.query_bindings.push_back(binding);
        }
        std::sort(world.query_bindings.begin(), world.query_bindings.end(), [](const auto& a, const auto& b) { return core::Utf8ByteLess(a.id, b.id); });
    }
    if (mode == WorldSchemaMode::DYNAMIC) {
        const auto* tag_obj = core::Member(value, "class_tag_field");
        NativeFieldKey tag_key;
        if (!tag_obj || !kernel::definition_detail::ObjectSize(*tag_obj, 2) || !ReadKey(*tag_obj, tag_key)) return false;
        world.class_tag_field = std::move(tag_key);
        const auto* spawnables = array("spawnable_classes");
        if (!spawnables || spawnables->size() > 256) return false;
        std::set<std::string> tags;
        for (const auto& item : *spawnables) {
            NativeSpawnableClass sc;
            const auto* tag_text = Text(core::Member(item, "tag"));
            const auto* class_ref = core::Member(item, "class");
            if (!kernel::definition_detail::ObjectSize(item, 2) || !tag_text || !kernel::definition_detail::Identifier(*tag_text) ||
                !tags.insert(*tag_text).second || !class_ref || !Parse(*class_ref, sc.class_definition)) return false;
            sc.tag = *tag_text;
            world.spawnable_classes.push_back(std::move(sc));
        }
        std::sort(world.spawnable_classes.begin(), world.spawnable_classes.end(),
            [](const auto& a, const auto& b) { return core::Utf8ByteLess(a.tag, b.tag); });
    }
    return true;
}

template<class Domain>
inline bool KindMatches(const Domain& field, worldloom::kernel::PropertyValueKind kind) noexcept {
    using Kind = worldloom::kernel::PropertyValueKind;
    if (field.type == "boolean") return kind == Kind::BOOLEAN;
    if (field.type == "string") return kind == Kind::TEXT;
    if (field.type == "number") return kind == Kind::REAL;
    return field.type == "integer" && (kind == Kind::SIGNED_INTEGER || kind == Kind::UNSIGNED_INTEGER);
}

inline Value CommonValue(const worldloom::kernel::PropertyValue& input) {
    using Kind = worldloom::kernel::PropertyValueKind;
    switch (input.Kind()) {
        case Kind::BOOLEAN: return Value(std::get<bool>(input.StorageValue()));
        case Kind::TEXT: {
            const auto& text = std::get<std::string>(input.StorageValue());
            if (!core::ValidUtf8(text)) return {};
            return Value(text);
        }
        case Kind::SIGNED_INTEGER:
        case Kind::UNSIGNED_INTEGER: {
            auto text = input.Kind() == Kind::SIGNED_INTEGER ? std::to_string(std::get<worldloom::core::i64>(input.StorageValue())) :
                std::to_string(std::get<worldloom::core::u64>(input.StorageValue()));
            Value value(core::Decimal{std::move(text)});
            if (!narrative::field_class_detail::CanonicalPrimitive(value)) return {};
            return value;
        }
        case Kind::REAL: {
            const auto value = std::get<double>(input.StorageValue());
            if (!std::isfinite(value)) return {};
            char buffer[64];
            const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
            if (converted.ec != std::errc{}) return {};
            std::string normalized;
            const auto result = core::NormalizeNumber({buffer, static_cast<std::size_t>(converted.ptr - buffer)}, normalized);
            if (result == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
            if (result != core::ValueError::NONE) return {};
            return Value(core::Decimal{std::move(normalized)});
        }
        default: return {};
    }
}

inline bool NativeValue(Value value, worldloom::kernel::PropertyValueKind kind, worldloom::kernel::PropertyValue& output) {
    using Kind = worldloom::kernel::PropertyValueKind;
    if (!narrative::field_class_detail::CanonicalPrimitive(value)) return false;
    if (kind == Kind::BOOLEAN) {
        const auto* boolean = std::get_if<bool>(&value.data);
        if (!boolean) return false;
        output = worldloom::kernel::PropertyValue(*boolean);
        return true;
    }
    if (kind == Kind::TEXT) {
        const auto* text = std::get_if<std::string>(&value.data);
        if (!text || !core::ValidUtf8(*text)) return false;
        output = worldloom::kernel::PropertyValue(*text);
        return true;
    }
    const auto* number = std::get_if<core::Decimal>(&value.data);
    if (!number) return false;
    if (kind == Kind::REAL) {
        double real = 0;
        const auto parsed = std::from_chars(number->text.data(), number->text.data() + number->text.size(), real, std::chars_format::general);
        if (parsed.ec != std::errc{} || parsed.ptr != number->text.data() + number->text.size() || !std::isfinite(real)) return false;
        worldloom::kernel::PropertyValue converted(real);
        if (CommonValue(converted) != value) return false;
        output = converted;
        return true;
    }
    const auto exponent_at = number->text.find('e');
    unsigned exponent = 0;
    const auto parsed_exponent = std::from_chars(number->text.data() + exponent_at + 1, number->text.data() + number->text.size(), exponent);
    if (parsed_exponent.ec != std::errc{} || exponent > 20 || exponent_at + exponent > 21) return false;
    std::string digits = number->text.substr(0, exponent_at) + std::string(exponent, '0');
    if (kind == Kind::SIGNED_INTEGER) {
        std::int64_t integer = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), integer);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) return false;
        output = worldloom::kernel::PropertyValue(integer);
        return true;
    }
    if (kind == Kind::UNSIGNED_INTEGER) {
        std::uint64_t integer = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), integer);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) return false;
        output = worldloom::kernel::PropertyValue(integer);
        return true;
    }
    return false;
}

inline bool ClassFields(const DefinitionSnapshot& snapshot, const VersionRef& reference, const VersionRef& semantics,
                        std::vector<narrative::ClassField>& fields) {
    const auto entry = snapshot.Lookup(reference);
    if (!entry || !entry->record || entry->record->body.semantics != semantics) return false;
    const auto schema = snapshot.Lookup(entry->record->body.schema);
    if (!schema) return false;
    const auto schema_text = std::string_view(reinterpret_cast<const char*>(schema->bytes.data()), schema->bytes.size());
    if (schema_text != narrative::kFieldClassSchema && schema_text != narrative::kFieldClassDefaultsSchema && schema_text != narrative::kClassDefinitionSchema &&
        schema_text != narrative::kClassOperationSchema && schema_text != narrative::kClassDynamicOperationSchema) return false;
    const auto* values = core::Member(entry->record->body.content, "effective_fields");
    return values && narrative::field_class_detail::ParseFields(*values, fields);
}

inline bool ParseEffectiveOperations(const Value& value, std::vector<narrative::ClassOperationContract>& output) {
    if (narrative::class_operation_detail::ParseOperations(value, output, false)) return true;
    output.clear();
    return narrative::class_operation_detail::ParseOperations(value, output, true);
}

struct NativeSpawnableFieldContract {
    NativeFieldBinding binding;
    narrative::ClassField field;
};

struct NativeWritePermissions {
    // Actor and target may denote the same entity. Their intersection must still allow that entity.
    enum : unsigned { Other = 1, Actor = 2, Target = 4, Both = 8, Any = Other | Actor | Target | Both };
    std::vector<std::pair<std::uint32_t, unsigned>> by_field;

    NativeWritePermissions(const narrative::ClassOperationContract& contract,
                           const std::map<NativeFieldKey, NativeFieldBinding>& fields);

    [[nodiscard]] bool Allows(std::uint32_t id, unsigned subject) const noexcept {
        const auto it = std::lower_bound(by_field.begin(), by_field.end(), id,
            [](const auto& entry, std::uint32_t key) { return entry.first < key; });
        return it != by_field.end() && it->first == id && (it->second & subject) != 0;
    }
};

struct NativeOperationBinding {
    narrative::ClassBehaviorBinding behavior;
    narrative::ClassOperationContract contract;
    worldloom::kernel::RuleImplementationSource source;
    std::optional<NativeWritePermissions> writes{};
};

struct NativeOperationClass {
    VersionRef definition;
    std::map<std::uint64_t, NativeOperationBinding> operations;
};

struct NativeOperationChecks {
    std::map<std::uint64_t, NativeOperationClass> classes;
    std::uint32_t class_tag_field_id = 0;
    std::map<std::string, NativeOperationClass> spawnable_classes;
    std::map<std::string, std::vector<NativeSpawnableFieldContract>> spawnable_contracts;
    std::map<NativeFieldKey, NativeFieldBinding> fields;

    static RuntimeError Failure(std::string* error, const std::string& message) {
        if (error) *error = message;
        return RuntimeError::ERR_WORLD_ACTION_INVALID;
    }

    const NativeOperationClass* FindClass(std::uint64_t actor_id,
        const std::map<worldloom::kernel::PersistentIdentity, worldloom::kernel::EntityState>& entities) const {
        const auto owner = classes.find(actor_id);
        if (owner != classes.end()) return &owner->second;
        if (class_tag_field_id == 0 || spawnable_classes.empty()) return nullptr;
        const auto ent = entities.find({actor_id});
        if (ent == entities.end()) return nullptr;
        const auto tag_val = ent->second.fields.find(class_tag_field_id);
        if (tag_val == ent->second.fields.end() || tag_val->second.Kind() != worldloom::kernel::PropertyValueKind::TEXT) return nullptr;
        const auto& tag = std::get<std::string>(tag_val->second.StorageValue());
        const auto dynamic_owner = spawnable_classes.find(tag);
        return dynamic_owner == spawnable_classes.end() ? nullptr : &dynamic_owner->second;
    }

    const NativeOperationBinding* Find(const worldloom::kernel::ActionRequest& request,
        const std::map<worldloom::kernel::PersistentIdentity, worldloom::kernel::EntityState>& entities) const {
        const auto* owner = FindClass(request.actor.value, entities);
        if (!owner) return nullptr;
        const auto operation = owner->operations.find(request.rule_id);
        return operation == owner->operations.end() ? nullptr : &operation->second;
    }

    RuntimeError CheckParameters(const worldloom::kernel::ActionRequest& request,
        const NativeOperationBinding& binding, std::string* error) const {
        Value parameters(Value::Object{});
        if (!request.parameters.empty()) {
            const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(request.parameters.data()), request.parameters.size());
            const auto code = core::DecodeValue(bytes, parameters);
            if (code == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
            if (code != core::ValueError::NONE)
                return Failure(error, binding.behavior.id + "/parameters has invalid canonical encoding");
        }
        const auto* object = std::get_if<Value::Object>(&parameters.data);
        if (!object) return Failure(error, binding.behavior.id + "/parameters requires an object");
        std::size_t count = 0;
        for (const auto& constraint : binding.contract.eligibility) {
            if (constraint.field.subject != "parameter") continue;
            ++count;
            const auto* value = core::Member(parameters, constraint.field.id);
            if (!value || !narrative::field_class_detail::Within(constraint, *value))
                return Failure(error, binding.behavior.id + "/parameters/" + constraint.field.id + " violates " +
                    narrative::class_operation_detail::DescribeDomain(constraint) + " from " +
                    narrative::class_operation_detail::DescribeSources(constraint.sources));
        }
        if (count != object->size()) return Failure(error, binding.behavior.id + "/parameters contains undeclared arguments");
        return RuntimeError::SUCCESS;
    }

    RuntimeError CheckFields(const worldloom::kernel::ActionRequest& request,
        const std::map<worldloom::kernel::PersistentIdentity, worldloom::kernel::EntityState>& entities,
        const NativeOperationBinding& binding, const std::vector<narrative::ClassOperationConstraint>& constraints,
        std::string* error) const {
        for (const auto& constraint : constraints) {
            if (constraint.field.subject == "parameter") continue;
            const auto identity = constraint.field.subject == "actor" ? request.actor : request.target;
            const auto entity = entities.find(identity);
            const auto field = fields.find({constraint.field.component, constraint.field.id});
            if (entity == entities.end() || field == fields.end())
                return Failure(error, binding.behavior.id + "/" + constraint.field.subject + " field is unavailable");
            const auto value = entity->second.fields.find(field->second.field_id);
            if (value == entity->second.fields.end() ||
                !narrative::field_class_detail::Within(constraint, CommonValue(value->second)))
                return Failure(error, binding.behavior.id + "/" + constraint.field.subject + "/" +
                    constraint.field.component + "/" + constraint.field.id + " violates " +
                    narrative::class_operation_detail::DescribeDomain(constraint) + " from " +
                    narrative::class_operation_detail::DescribeSources(constraint.sources));
        }
        return RuntimeError::SUCCESS;
    }

    RuntimeError Before(const worldloom::kernel::ActionSnapshot& snapshot, std::string* error) const {
        const auto* owner = FindClass(snapshot.request.actor.value, snapshot.entities);
        if (!owner) return RuntimeError::SUCCESS;
        const auto it = owner->operations.find(snapshot.request.rule_id);
        if (it == owner->operations.end()) return Failure(error, "Actor class " + owner->definition.resource.id +
            " does not declare rule " + std::to_string(snapshot.request.rule_id));
        const auto& operation = it->second;
        const auto code = CheckParameters(snapshot.request, operation, error);
        if (code != RuntimeError::SUCCESS || snapshot.request.action_id != 0) return code;
        return CheckFields(snapshot.request, snapshot.entities, operation, operation.contract.eligibility, error);
    }

    RuntimeError After(const worldloom::kernel::ActionSnapshot& before, const worldloom::kernel::WorldCheckpoint& after,
        std::string* error) const {
        const auto* operation = Find(before.request, before.entities);
        if (!operation) return RuntimeError::SUCCESS;
        if (!operation->contract.spawns && before.entities.size() != after.entities.size())
            return Failure(error, operation->behavior.id + " changes the declared entity set");
        if (after.entities.size() < before.entities.size())
            return Failure(error, operation->behavior.id + " removes declared entities");
        std::optional<NativeWritePermissions> local_writes;
        if (!operation->writes) local_writes.emplace(operation->contract, fields);
        const auto& writes = operation->writes ? *operation->writes : *local_writes;
        std::size_t spawned_count = 0;
        auto previous = before.entities.begin();
        for (const auto& [identity, entity] : after.entities) {
            while (previous != before.entities.end() && previous->first < identity) ++previous;
            if (previous == before.entities.end() || previous->first != identity) {
                if (!operation->contract.spawns || class_tag_field_id == 0)
                    return Failure(error, operation->behavior.id + " changes the declared entity set");
                ++spawned_count;
                const auto tag_it = entity.fields.find(class_tag_field_id);
                if (tag_it == entity.fields.end() || tag_it->second.Kind() != worldloom::kernel::PropertyValueKind::TEXT)
                    return Failure(error, operation->behavior.id + " spawns an entity without a valid class_tag");
                const auto& tag = std::get<std::string>(tag_it->second.StorageValue());
                const auto contracts_it = spawnable_contracts.find(tag);
                if (contracts_it == spawnable_contracts.end() || entity.fields.size() != contracts_it->second.size())
                    return Failure(error, operation->behavior.id + " spawns an entity whose fields differ from class " + tag);
                for (const auto& contract : contracts_it->second) {
                    const auto f_it = entity.fields.find(contract.binding.field_id);
                    if (f_it == entity.fields.end() || f_it->second.Kind() != contract.binding.kind ||
                        !narrative::field_class_detail::Within(contract.field, CommonValue(f_it->second))) {
                        if (error) *error = contract.field.component + "/" + contract.field.id + " violates its class contract";
                        return RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE;
                    }
                }
                continue;
            }
            const auto& old_fields = previous->second.fields;
            ++previous;
            if (old_fields.size() != entity.fields.size())
                return Failure(error, operation->behavior.id + " changes the declared field set");
            const auto subject = identity == before.request.actor
                ? (identity == before.request.target ? NativeWritePermissions::Both : NativeWritePermissions::Actor)
                : (identity == before.request.target ? NativeWritePermissions::Target : NativeWritePermissions::Other);
            auto old = old_fields.begin();
            for (const auto& [id, value] : entity.fields) {
                while (old != old_fields.end() && old->first < id) ++old;
                if (old != old_fields.end() && old->first == id) {
                    const bool unchanged = old->second == value;
                    ++old;
                    if (unchanged) continue;
                }
                if (!writes.Allows(id, subject)) return Failure(error, operation->behavior.id + " changes a field outside its effect scope from " +
                    narrative::class_operation_detail::DescribeSources(operation->contract.sources));
            }
        }
        if (before.entities.size() + spawned_count != after.entities.size())
            return Failure(error, operation->behavior.id + " changes the declared entity set");
        if (!operation->contract.relations && before.relations != after.relations)
            return Failure(error, operation->behavior.id + " changes relations outside its effect scope");
        return CheckFields(before.request, after.entities, *operation, operation->contract.outcomes, error);
    }

    RuntimeError CheckHistory(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error,
        worldloom::kernel::ActionId min_action_id = 0) const {
        const auto begin_it = min_action_id > 0 ? checkpoint.actions.lower_bound(min_action_id) : checkpoint.actions.begin();
        for (auto it = begin_it; it != checkpoint.actions.end(); ++it) {
            const auto& action = it->second;
            if (action.request.rule_id == kDefinitionRule || worldloom::package::model_detail::Reserved(action.request.rule_id)) continue;
            const auto* owner = FindClass(action.request.actor.value, checkpoint.entities);
            if (!owner) continue;
            const auto op_it = owner->operations.find(action.request.rule_id);
            if (op_it == owner->operations.end()) return Failure(error, "Recorded action is absent from its exact class operation contract");
            const auto* operation = &op_it->second;
            if (action.rule_source != operation->source || std::any_of(action.phases.begin(), action.phases.end(),
                [&](const auto& phase) { return phase.rule_source != operation->source; }))
                return Failure(error, "Recorded action differs from its exact operation rule source");
            const auto code = CheckParameters(action.request, *operation, error);
            if (code != RuntimeError::SUCCESS) return code;
        }
        return RuntimeError::SUCCESS;
    }
};

inline bool Dependencies(const NativeWorldDefinition& world, const DefinitionSnapshot& snapshot,
                         std::vector<kernel::DefinitionDependency>& output) {
    const auto add = [&](std::string role, const VersionRef& ref) {
        const kernel::DefinitionDependency dependency{std::move(role), ref};
        if (std::find(output.begin(), output.end(), dependency) == output.end()) output.push_back(dependency);
    };
    add("runtime-options", world.runtime_options);
    for (const auto& entity : world.entities) add("class", entity.class_definition);
    auto sorted_spawnables = world.spawnable_classes;
    std::sort(sorted_spawnables.begin(), sorted_spawnables.end(),
        [](const auto& a, const auto& b) { return core::Utf8ByteLess(a.tag, b.tag); });
    for (const auto& sc : sorted_spawnables) add("spawnable-class", sc.class_definition);
    for (const auto& selected : world.models) {
        const auto entry = snapshot.Lookup(selected.model);
        NativeModelDescriptor model;
        if (!entry || !ReadDescriptor(*entry, model)) return false;
        add("model", selected.model);
        add("implementation", model.implementation);
        add("parameter-schema", model.parameter_schema);
        for (const auto& dependency : model.dependencies) add("model", dependency);
        for (const auto& capability : model.capabilities) add("capability", capability.reference);
    }
    for (const auto& binding : world.query_bindings) {
        add("capability", binding.requirement);
        add("capability", binding.provider);
        for (const auto& mapping : binding.mappings) add("adapter", mapping);
    }
    return true;
}

inline DefinitionError NormalizeWorldImpl(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
                                      DefinitionDiagnostic* diagnostic, const ResourceRef* target, WorldSchemaMode mode) {
    const bool typed_queries = mode != WorldSchemaMode::BASIC;
    NativeWorldDefinition world;
    if (!ReadWorld(input.content, world, mode) || (target && *target != world.identity))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "world", "Native world structure or identity is invalid");
    const auto options_entry = snapshot.Lookup(world.runtime_options);
    worldloom::kernel::RelationOptions options;
    if (!options_entry || !DecodeOptions(*options_entry, options))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "runtime_options", "Exact native relation options are unavailable");
    std::vector<kernel::DefinitionDependency> dependencies;
    if (!Dependencies(world, snapshot, dependencies) || dependencies != input.dependencies)
        return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "dependencies", "World dependency list does not match its complete bindings");
    for (const auto& dependency : dependencies) if (!snapshot.Lookup(dependency.reference))
        return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, dependency.role, "An exact world dependency is missing");
    if (mode == WorldSchemaMode::DYNAMIC) {
        const auto tag_binding = std::find_if(world.fields.begin(), world.fields.end(),
            [&](const auto& item) { return item.key == *world.class_tag_field; });
        if (tag_binding == world.fields.end() || tag_binding->kind != worldloom::kernel::PropertyValueKind::TEXT)
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "class_tag_field", "Dynamic world requires a TEXT class_tag_field binding");
    }
    std::map<NativeFieldKey, narrative::ClassField> field_types;
    std::set<NativeFieldKey> used;
    for (auto& entity : world.entities) {
        std::vector<narrative::ClassField> fields;
        if (!ClassFields(snapshot, entity.class_definition, input.semantics, fields))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "class", "Entity requires an exact field class with matching semantics");
        for (const auto& change : entity.overrides) {
            const auto found = std::find_if(fields.begin(), fields.end(), [&](const auto& field) { return NativeFieldKey{field.component, field.id} == change.field; });
            if (found == fields.end()) return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "overrides", "Entity overrides an undeclared field");
        }
        for (const auto& field : fields) {
            const NativeFieldKey key{field.component, field.id};
            const auto binding = std::find_if(world.fields.begin(), world.fields.end(), [&](const auto& item) { return item.key == key; });
            if (binding == world.fields.end() || !KindMatches(field, binding->kind))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Field has no matching native representation");
            const auto old = field_types.find(key);
            if (old != field_types.end() && (old->second.type != field.type || old->second.unit != field.unit))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Shared native field has incompatible type or unit");
            field_types.emplace(key, field);
            used.insert(key);
            auto initial = field.default_value;
            const auto override_value = std::find_if(entity.overrides.begin(), entity.overrides.end(), [&](const auto& item) { return item.field == key; });
            if (override_value != entity.overrides.end()) initial = override_value->value;
            worldloom::kernel::PropertyValue native;
            if (!narrative::field_class_detail::CanonicalPrimitive(initial) || !narrative::field_class_detail::Within(field, initial) ||
                !NativeValue(initial, binding->kind, native))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Initial field value violates its class or native representation");
        }
    }
    for (const auto& sc : world.spawnable_classes) {
        std::vector<narrative::ClassField> fields;
        if (!ClassFields(snapshot, sc.class_definition, input.semantics, fields))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "spawnable_classes", "Spawnable class requires an exact field class with matching semantics");
        bool has_tag_field = false;
        for (const auto& field : fields) {
            const NativeFieldKey key{field.component, field.id};
            if (world.class_tag_field && key == *world.class_tag_field) {
                has_tag_field = true;
                if (!narrative::field_class_detail::Within(field, Value(sc.tag)))
                    return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, sc.tag, "Spawnable class tag is outside its class_tag_field domain");
            }
            const auto binding = std::find_if(world.fields.begin(), world.fields.end(), [&](const auto& item) { return item.key == key; });
            if (binding == world.fields.end() || !KindMatches(field, binding->kind))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Spawnable field has no matching native representation");
            const auto old = field_types.find(key);
            if (old != field_types.end() && (old->second.type != field.type || old->second.unit != field.unit))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Shared native field has incompatible type or unit");
            field_types.emplace(key, field);
            used.insert(key);
            auto initial = field.default_value;
            worldloom::kernel::PropertyValue native;
            if (!narrative::field_class_detail::CanonicalPrimitive(initial) || !narrative::field_class_detail::Within(field, initial) ||
                !NativeValue(initial, binding->kind, native))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, field.component + "/" + field.id, "Spawnable default field value violates its class or native representation");
        }
        if (!has_tag_field)
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, sc.tag, "Spawnable class must declare class_tag_field");
    }
    if (mode == WorldSchemaMode::DYNAMIC && world.class_tag_field) used.insert(*world.class_tag_field);
    if (used.size() != world.fields.size())
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "fields", "Native field map includes unused entries");
    std::set<VersionRef> ordered_models;
    std::set<std::string> model_ids;
    std::set<std::uint64_t> rules;
    std::optional<std::string> time_unit;
    std::map<std::string, worldloom::package::WorldModelQueryContract> queries;
    std::map<VersionRef, NativeModelDescriptor> descriptors;
    for (auto& selected : world.models) {
        NativeModelDescriptor model;
        const auto entry = snapshot.Lookup(selected.model);
        if (!entry || !ReadDescriptor(*entry, model) || !model_ids.insert(model.contract.key.id).second)
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "models", "Native model selection is invalid or duplicated");
        if (time_unit && *time_unit != model.contract.time_unit)
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "models", "Native models require an explicit common time unit");
        time_unit = model.contract.time_unit;
        for (const auto& query : model.contract.queries) {
            const auto previous = queries.find(query.id);
            if (previous != queries.end() && previous->second != query)
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, query.id, "Native query meaning, type or unit conflicts");
            queries.emplace(query.id, query);
        }
        for (const auto& dependency : model.dependencies) if (!ordered_models.contains(dependency))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "models", "Native model dependencies must precede their consumers");
        for (const auto& [id, source] : model.contract.rule_sources) {
            (void)source;
            if (!rules.insert(id).second) return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "rules", "Selected native models claim the same rule");
        }
        for (const auto& required : model.fields) {
            const auto field = field_types.find(required.key);
            const auto binding = std::find_if(world.fields.begin(), world.fields.end(), [&](const auto& item) { return item.key == required.key; });
            if (field == field_types.end() || binding == world.fields.end() || binding->kind != required.kind || field->second.unit != required.unit)
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, required.key.first + "/" + required.key.second, "Model state requirement does not match the world field contract");
        }
        const auto parameter_schema = snapshot.Lookup(model.parameter_schema);
        if (!parameter_schema || !parameter_schema->normalize)
            return Fail(diagnostic, DefinitionError::UNSUPPORTED_SCHEMA, "parameters", "Native parameter schema has no installed validator");
        DefinitionBody parameter_body{model.parameter_schema, input.semantics, selected.parameters, {}};
        Value parameters;
        const auto result = parameter_schema->normalize(parameter_body, snapshot, parameters, diagnostic, nullptr);
        if (result != DefinitionError::NONE) return result;
        selected.parameters = std::move(parameters);
        ordered_models.insert(selected.model);
        descriptors.emplace(selected.model, std::move(model));
    }
    const auto check_class_behaviors = [&](const VersionRef& class_ref) -> DefinitionError {
        const auto entry = snapshot.Lookup(class_ref);
        const auto* declared = core::Member(entry->record->body.content, "effective_behaviors");
        if (declared) {
            std::vector<narrative::ClassBehaviorBinding> behaviors;
            if (!narrative::class_definition_detail::ParseBehaviors(*declared, behaviors))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "class", "Effective class behaviors are invalid");
            for (const auto& behavior : behaviors) {
                const auto model = descriptors.find(behavior.model);
                if (model == descriptors.end())
                    return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, behavior.id, "Class behavior requires an exact selected model");
                const auto& capabilities = model->second.capabilities;
                if (std::none_of(capabilities.begin(), capabilities.end(), [&](const auto& offered) {
                    return offered.reference == behavior.capability && offered.rule_id == behavior.rule_id;
                })) return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, behavior.id, "Class behavior capability and rule differ from the selected model");
            }
        }
        const auto* contracts = core::Member(entry->record->body.content, "effective_operations");
        if (contracts) {
            std::vector<narrative::ClassOperationContract> operations;
            if (!ParseEffectiveOperations(*contracts, operations))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "operations", "Effective operation contracts are invalid");
            for (const auto& operation : operations) {
                for (const auto* constraints : {&operation.eligibility, &operation.outcomes}) {
                    for (const auto& constraint : *constraints) {
                        if (constraint.field.subject == "parameter") continue;
                        const auto field = field_types.find({constraint.field.component, constraint.field.id});
                        if (field == field_types.end() || field->second.type != constraint.type || field->second.unit != constraint.unit)
                            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, operation.behavior + "/" + constraint.field.id,
                                "Operation field type or unit differs from the world binding");
                    }
                }
                for (const auto& write : operation.writes)
                    if (!field_types.contains({write.component, write.id}))
                        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, operation.behavior + "/" + write.id,
                            "Operation effect scope requires a world field binding");
            }
        }
        return DefinitionError::NONE;
    };
    for (const auto& entity : world.entities) {
        const auto checked_cls = check_class_behaviors(entity.class_definition);
        if (checked_cls != DefinitionError::NONE) return checked_cls;
    }
    for (const auto& sc : world.spawnable_classes) {
        const auto checked_cls = check_class_behaviors(sc.class_definition);
        if (checked_cls != DefinitionError::NONE) return checked_cls;
    }
    for (const auto& requirement : world.requirements) {
        const auto& capabilities = descriptors.at(requirement.model).capabilities;
        if (std::none_of(capabilities.begin(), capabilities.end(), [&](const auto& offered) { return offered.reference == requirement.capability; }))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "requirements", "Selected model does not provide the exact required capability");
    }
    auto normalized = WorldValue(world, mode);
    if (typed_queries) {
        Value::Array reports;
        for (const auto& binding : world.query_bindings) {
            const auto model = descriptors.find(binding.model);
            if (model == descriptors.end()) return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, binding.id, "Query model is unavailable");
            const auto offered = std::find_if(model->second.capabilities.begin(), model->second.capabilities.end(),
                [&](const auto& item) { return item.reference == binding.provider && !item.query.empty(); });
            if (offered == model->second.capabilities.end())
                return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, binding.id, "Model does not offer the selected query capability");
            CapabilityCompatibilityReport report;
            const auto checked = CheckCapabilityCompatibility(snapshot, binding.requirement, binding.provider, binding.mappings,
                normalized, report, diagnostic);
            if (checked != DefinitionError::NONE) return checked;
            if (report.status != CompatibilityStatus::SATISFIED)
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, binding.id,
                    std::string(capability_detail::StatusName(report.status)) + ": " + report.issues.front().first + " " + report.issues.front().second);
            CapabilityContract contract, requirement;
            if (!capability_detail::Load(snapshot, binding.provider, kCapabilityContractSchema, contract, capability_detail::ReadContract) ||
                !capability_detail::Load(snapshot, binding.requirement, kCapabilityContractSchema, requirement, capability_detail::ReadContract))
                return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, binding.id, "Typed query contracts are unavailable");
            const auto query = std::find_if(model->second.contract.queries.begin(), model->second.contract.queries.end(),
                [&](const auto& item) { return item.id == offered->query; });
            if (query == model->second.contract.queries.end() || !KindMatches(contract.output, query->kind) ||
                contract.output.unit != query->unit || !contract.effects.empty() || binding.inputs.size() != contract.inputs.size() ||
                requirement.phases != std::vector<std::string>{"query"} ||
                snapshot.Lookup(binding.requirement)->record->body.semantics != input.semantics ||
                std::any_of(contract.results.begin(), contract.results.end(), [](const auto& state) {
                    return state != "known" && state != "unknown" && state != "unsupported";
                }))
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, binding.id, "Typed capability differs from its native query execution contract");
            for (const auto& input_domain : contract.inputs) {
                const auto source = std::find_if(binding.inputs.begin(), binding.inputs.end(), [&](const auto& item) { return item.first == input_domain.id; });
                const auto field = source == binding.inputs.end() ? field_types.end() : field_types.find(source->second);
                if (field == field_types.end() || field->second.type != input_domain.type || field->second.unit != input_domain.unit)
                    return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, binding.id + "/" + input_domain.id, "Query input differs from its native field binding");
            }
            reports.emplace_back(Value::Object{{"id", Value(binding.id)}, {"report", CapabilityReportValue(report)}});
        }
        std::get<Value::Object>(normalized.data).emplace_back("compatibility", Value(std::move(reports)));
    }
    output = std::move(normalized);
    return DefinitionError::NONE;
}

inline DefinitionError NormalizeWorld(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
    DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    return NormalizeWorldImpl(input, snapshot, output, diagnostic, target, WorldSchemaMode::BASIC);
}

inline DefinitionError NormalizeSemanticWorld(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
    DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    return NormalizeWorldImpl(input, snapshot, output, diagnostic, target, WorldSchemaMode::SEMANTIC);
}

inline DefinitionError NormalizeDynamicWorld(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
    DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    return NormalizeWorldImpl(input, snapshot, output, diagnostic, target, WorldSchemaMode::DYNAMIC);
}

} // namespace native_definition_detail

inline constexpr std::string_view kNativeWorldSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:native-relations-world:1",
 "type":"object","additionalProperties":false,
 "required":["identity","runtime_options","time_domain","definition_version","time_domain_version","initial_time","authority","fields","entities","models","requirements"],
 "properties":{
  "identity":{"$ref":"#/$defs/resource"},"runtime_options":{"$ref":"#/$defs/version"},
  "time_domain":{"$ref":"#/$defs/uint"},"definition_version":{"$ref":"#/$defs/uint"},
  "time_domain_version":{"$ref":"#/$defs/uint"},"initial_time":{"type":"string","pattern":"^(0|-?[1-9][0-9]*)$"},
  "authority":{"$ref":"#/$defs/uint"},
  "fields":{"type":"array","items":{"type":"object","additionalProperties":false,"required":["component","field","field_id","kind"],"properties":{
   "component":{"type":"string"},"field":{"type":"string"},"field_id":{"$ref":"#/$defs/uint"},"kind":{"enum":["1","2","3","4","5"]}}}},
  "entities":{"type":"array","minItems":1,"items":{"type":"object","additionalProperties":false,"required":["id","class","overrides"],"properties":{
   "id":{"$ref":"#/$defs/uint"},"class":{"$ref":"#/$defs/version"},"overrides":{"type":"array","items":{"type":"object","additionalProperties":false,"required":["component","field","value"],"properties":{
    "component":{"type":"string"},"field":{"type":"string"},"value":{"type":["boolean","number","string"]}}}}}}},
  "models":{"type":"array","minItems":1,"maxItems":32,"items":{"type":"object","additionalProperties":false,"required":["model","parameters"],"properties":{
   "model":{"$ref":"#/$defs/version"},"parameters":{}}}},
  "requirements":{"type":"array","items":{"type":"object","additionalProperties":false,"required":["model","capability"],"properties":{
   "model":{"$ref":"#/$defs/version"},"capability":{"$ref":"#/$defs/version"}}}}
 },
 "$defs":{
  "uint":{"type":"string","pattern":"^(0|[1-9][0-9]*)$"},
  "resource":{"type":"object","additionalProperties":false,"required":["authority","kind","id"],"properties":{
   "authority":{"type":"string","minLength":1,"maxLength":256},"kind":{"type":"string","minLength":1,"maxLength":256},"id":{"type":"string","minLength":1,"maxLength":256}}},
  "version":{"type":"object","additionalProperties":false,"required":["resource","version","content_id"],"properties":{
   "resource":{"$ref":"#/$defs/resource"},"version":{"type":"string","minLength":1,"maxLength":256},"content_id":{"type":"string","pattern":"^sha256:[0-9a-f]{64}$"}}}
 }
})json";

inline constexpr std::string_view kNativeSemanticWorldSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:native-relations-world:2",
 "type":"object","additionalProperties":false,
 "required":["identity","runtime_options","time_domain","definition_version","time_domain_version","initial_time","authority","fields","entities","models","requirements","query_bindings"],
 "properties":{
  "identity":{"$ref":"urn:worldloom:native-relations-world:1#/properties/identity"},
  "runtime_options":{"$ref":"urn:worldloom:native-relations-world:1#/properties/runtime_options"},
  "time_domain":{"$ref":"urn:worldloom:native-relations-world:1#/properties/time_domain"},
  "definition_version":{"$ref":"urn:worldloom:native-relations-world:1#/properties/definition_version"},
  "time_domain_version":{"$ref":"urn:worldloom:native-relations-world:1#/properties/time_domain_version"},
  "initial_time":{"$ref":"urn:worldloom:native-relations-world:1#/properties/initial_time"},
  "authority":{"$ref":"urn:worldloom:native-relations-world:1#/properties/authority"},
  "fields":{"$ref":"urn:worldloom:native-relations-world:1#/properties/fields"},
  "entities":{"$ref":"urn:worldloom:native-relations-world:1#/properties/entities"},
  "models":{"$ref":"urn:worldloom:native-relations-world:1#/properties/models"},
  "requirements":{"$ref":"urn:worldloom:native-relations-world:1#/properties/requirements"},
  "query_bindings":{"type":"array","maxItems":128,"items":{"type":"object","additionalProperties":false,
   "required":["id","model","requirement","provider","mappings","inputs"],"properties":{
    "id":{"type":"string","minLength":1},
    "model":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
    "requirement":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
    "provider":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
    "mappings":{"type":"array","maxItems":64,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
    "inputs":{"type":"array","items":{"type":"object","additionalProperties":false,"required":["id","component","field"],
     "properties":{"id":{"type":"string"},"component":{"type":"string"},"field":{"type":"string"}}}}}}},
  "compatibility":{"type":"array","readOnly":true}
 }
})json";

inline DefinitionError InstallNativeSemanticWorldSchema(DefinitionCatalog& catalog, const ResourceRef& resource,
    std::uint64_t revision, VersionRef& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema") return native_definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "World schema requires a schema resource");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(kNativeSemanticWorldSchema.data()), kNativeSemanticWorldSchema.size());
        VersionRef reference{resource, "2", kernel::definition_detail::Digest(bytes)};
        const auto code = catalog.RegisterArtifact(reference, bytes, revision, native_definition_detail::NormalizeSemanticWorld, diagnostic);
        if (code == DefinitionError::NONE) output = std::move(reference);
        return code;
    } catch (const std::bad_alloc&) {
        return native_definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "World schema allocation failed");
    }
}

inline DefinitionError InstallNativeWorldSchema(DefinitionCatalog& catalog, const ResourceRef& resource,
                                                std::uint64_t expected_revision, VersionRef& output,
                                                DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema") return native_definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "World schema requires a schema resource");
        const auto bytes = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(kNativeWorldSchema.data()), kNativeWorldSchema.size());
        VersionRef reference{resource, "1", kernel::definition_detail::Digest(bytes)};
        const auto result = catalog.RegisterArtifact(reference, bytes, expected_revision, native_definition_detail::NormalizeWorld, diagnostic);
        if (result == DefinitionError::NONE) output = std::move(reference);
        return result;
    } catch (const std::bad_alloc&) {
        return native_definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "World schema allocation failed");
    }
}

inline constexpr std::string_view kNativeDynamicWorldSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:native-relations-world:3",
 "type":"object","additionalProperties":false,
 "required":["identity","runtime_options","time_domain","definition_version","time_domain_version","initial_time","authority","fields","entities","models","requirements","query_bindings","class_tag_field","spawnable_classes"],
 "properties":{
  "identity":{"$ref":"urn:worldloom:native-relations-world:1#/properties/identity"},
  "runtime_options":{"$ref":"urn:worldloom:native-relations-world:1#/properties/runtime_options"},
  "time_domain":{"$ref":"urn:worldloom:native-relations-world:1#/properties/time_domain"},
  "definition_version":{"$ref":"urn:worldloom:native-relations-world:1#/properties/definition_version"},
  "time_domain_version":{"$ref":"urn:worldloom:native-relations-world:1#/properties/time_domain_version"},
  "initial_time":{"$ref":"urn:worldloom:native-relations-world:1#/properties/initial_time"},
  "authority":{"$ref":"urn:worldloom:native-relations-world:1#/properties/authority"},
  "fields":{"$ref":"urn:worldloom:native-relations-world:1#/properties/fields"},
  "entities":{"$ref":"urn:worldloom:native-relations-world:1#/properties/entities"},
  "models":{"$ref":"urn:worldloom:native-relations-world:1#/properties/models"},
  "requirements":{"$ref":"urn:worldloom:native-relations-world:1#/properties/requirements"},
  "query_bindings":{"$ref":"urn:worldloom:native-relations-world:2#/properties/query_bindings"},
  "class_tag_field":{"type":"object","additionalProperties":false,"required":["component","field"],
   "properties":{"component":{"type":"string"},"field":{"type":"string"}}},
  "spawnable_classes":{"type":"array","maxItems":256,"items":{"type":"object","additionalProperties":false,
   "required":["tag","class"],"properties":{"tag":{"type":"string","minLength":1},"class":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}}}},
  "compatibility":{"type":"array","readOnly":true}
 }
})json";

inline DefinitionError InstallNativeDynamicWorldSchema(DefinitionCatalog& catalog, const ResourceRef& resource,
    std::uint64_t revision, VersionRef& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema") return native_definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "World schema requires a schema resource");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(kNativeDynamicWorldSchema.data()), kNativeDynamicWorldSchema.size());
        VersionRef reference{resource, "3", kernel::definition_detail::Digest(bytes)};
        const auto code = catalog.RegisterArtifact(reference, bytes, revision, native_definition_detail::NormalizeDynamicWorld, diagnostic);
        if (code == DefinitionError::NONE) output = std::move(reference);
        return code;
    } catch (const std::bad_alloc&) {
        return native_definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "World schema allocation failed");
    }
}

inline DefinitionError NativeWorldBody(const NativeWorldDefinition& world, const VersionRef& schema,
                                       const VersionRef& semantics, const DefinitionSnapshot& snapshot,
                                       DefinitionBody& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        const auto schema_entry = snapshot.Lookup(schema);
        const auto schema_text = schema_entry
            ? std::string_view(reinterpret_cast<const char*>(schema_entry->bytes.data()), schema_entry->bytes.size())
            : std::string_view{};
        const auto mode = schema_text == kNativeDynamicWorldSchema ? native_definition_detail::WorldSchemaMode::DYNAMIC
            : (schema_text == kNativeSemanticWorldSchema ? native_definition_detail::WorldSchemaMode::SEMANTIC
                : native_definition_detail::WorldSchemaMode::BASIC);
        if (mode == native_definition_detail::WorldSchemaMode::BASIC && !world.query_bindings.empty())
            return native_definition_detail::Fail(diagnostic, DefinitionError::UNSUPPORTED_SCHEMA, "query_bindings", "Typed query bindings require the native world schema version 2");
        if (mode != native_definition_detail::WorldSchemaMode::DYNAMIC && (world.class_tag_field.has_value() || !world.spawnable_classes.empty()))
            return native_definition_detail::Fail(diagnostic, DefinitionError::UNSUPPORTED_SCHEMA, "spawnable_classes", "Spawnable classes require the native world schema version 3");
        DefinitionBody result{schema, semantics, native_definition_detail::WorldValue(world, mode), {}};
        if (!native_definition_detail::Dependencies(world, snapshot, result.dependencies))
            return native_definition_detail::Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "models", "World requires complete model artifacts");
        output = std::move(result);
        return DefinitionError::NONE;
    } catch (const std::bad_alloc&) {
        return native_definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "world", "World definition allocation failed");
    }
}

class DefinitionRuntimeFactory;

struct NativeCapabilityQueryResult {
    ~NativeCapabilityQueryResult() = default;
    VersionRef requirement, provider;
    std::string check_id;
    std::optional<Value> value;
    std::shared_ptr<const worldloom::package::WorldModelQueryResult> native;
};

// Domain-neutral spatial & presentation projection adapter (no concrete game/voxel types in host)
struct SpatialCellQueryResult {
    bool solid{false};
    bool platform{false};
    bool climbable{false};
    bool fluid{false};
    bool hazardous{false};
    std::uint8_t fluid_type{0};
    std::uint8_t fluid_level{0};
    std::uint16_t hazard_damage{0};
};

struct ProjectedAudioEvent {
    std::uint64_t event_id{0};
    std::uint64_t revision{0};
    std::uint64_t action_id{0};
    std::uint64_t source_entity{0};
    std::string cue_kind{};
    double x{0.0};
    double y{0.0};
    double z{0.0};
    float base_intensity{1.0f};
};

class IWorldSpatialProjectionAdapter {
public:
    virtual ~IWorldSpatialProjectionAdapter() = default;
    [[nodiscard]] virtual bool IsSpatial() const noexcept = 0;
    [[nodiscard]] virtual std::int32_t Dimensions() const noexcept = 0; // 0, 2, or 3
    [[nodiscard]] virtual std::array<std::int32_t, 3> PartitionSize() const noexcept = 0;
    [[nodiscard]] virtual std::array<std::int32_t, 3> PartitionCoordForPos(double x, double y, double z) const noexcept = 0;
    virtual void SyncFromSnapshot(const worldloom::kernel::WorldSnapshot& snap) = 0;
    [[nodiscard]] virtual SpatialCellQueryResult QueryCell(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept = 0;
    [[nodiscard]] virtual bool ExportPartitionWlc4(
        std::int32_t cx, std::int32_t cy, std::int32_t cz,
        std::uint64_t& out_part_rev,
        std::uint8_t& out_layer_mask,
        std::array<std::vector<core::u8>, 4>& out_layers
    ) const = 0;
    [[nodiscard]] virtual core::Value BuildManifestJson(
        std::string_view world_key,
        const worldloom::kernel::WorldSnapshot& snap
    ) const = 0;
    [[nodiscard]] virtual std::vector<ProjectedAudioEvent> DrainAudioEventsAfter(
        std::uint64_t after_event_id
    ) const = 0;
    [[nodiscard]] virtual std::pair<std::uint64_t,std::uint64_t> PartitionChangeVersions() const noexcept { return {}; }
    [[nodiscard]] virtual std::uint64_t PartitionRevisionIfLoaded(
        std::int32_t /*cx*/, std::int32_t /*cy*/, std::int32_t /*cz*/
    ) const noexcept { return 0; }
};

class DefinitionRuntimeSession {
    struct FieldContract {
        NativeFieldBinding binding;
        narrative::ClassField field;
    };
    std::unique_ptr<worldloom::kernel::WorldRuntime> runtime_;
    kernel::DefinitionLease definition_;
    NativeWorldDefinition world_;
    std::vector<worldloom::package::WorldModelLease> models_;
    std::vector<std::shared_ptr<const NativeModelProvider>> providers_;
    std::map<std::uint64_t, std::vector<FieldContract>> contracts_;
    std::uint32_t class_tag_field_id_ = 0;
    std::map<std::string, std::vector<FieldContract>> spawnable_contracts_;
    std::shared_ptr<const native_definition_detail::NativeOperationChecks> operation_checks_;
    std::vector<std::uint8_t> definitions_;
    std::string definition_tag_;
    worldloom::kernel::RuleImplementationSource definition_source_;
    std::map<worldloom::kernel::ActionId, worldloom::kernel::ActionRecord> marker_actions_;
    std::shared_ptr<IWorldSpatialProjectionAdapter> projection_adapter_;
    friend class DefinitionRuntimeFactory;

    static RuntimeError Error(std::string* error, std::string_view message,
                              RuntimeError code = RuntimeError::ERR_WORLD_DEFINITION_INVALID) noexcept;

    RuntimeError CheckStateEntitiesAndContracts(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error) const;

    RuntimeError CheckDeltaEntitiesAndContracts(
        const worldloom::kernel::WorldCheckpoint& checkpoint,
        std::span<const worldloom::kernel::PersistentIdentity> touched_entities,
        std::string* error) const;

    RuntimeError CheckModels(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error) const;

    RuntimeError CheckStateEntitiesAndModels(worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error) const;

    RuntimeError CheckDeltaEntitiesAndModels(
        worldloom::kernel::WorldCheckpoint& checkpoint,
        std::span<const worldloom::kernel::PersistentIdentity> touched_entities,
        std::string* error) const;

    RuntimeError CheckState(const worldloom::kernel::WorldCheckpoint& checkpoint, std::string* error,
                            worldloom::kernel::ActionId min_history_action_id = 0) const;

    template<class Execute>
    RuntimeError ApplyAction(Execute execute, std::shared_ptr<const worldloom::kernel::ActionReceipt>* output,
        std::string* error) noexcept {
        if (!output) return Error(error, "Action requires a receipt output");
        try {
            const auto boundary = runtime_->CaptureAdoptionBoundary();
            std::unique_ptr<worldloom::kernel::WorldRuntime> candidate;
            auto code = runtime_->CloneForCheckpoint(boundary.checkpoint, &candidate, error);
            if (code != RuntimeError::SUCCESS) return code;
            const auto receipt = execute(*candidate);
            if (receipt.error_code != RuntimeError::SUCCESS) return Error(error, receipt.reason, receipt.error_code);
            code = CheckState(candidate->ExportCheckpoint(), error, boundary.checkpoint.next_action_id);
            if (code != RuntimeError::SUCCESS) return code;
            auto result = std::make_shared<const worldloom::kernel::ActionReceipt>(receipt);
            code = runtime_->CommitCandidateIfUnchanged(boundary, *candidate, error);
            if (code == RuntimeError::SUCCESS) output->swap(result);
            return code;
        } catch (const std::bad_alloc&) { return Error(error, "Action candidate allocation failed", RuntimeError::ERR_WORLD_ALLOCATION_FAILED); }
        catch (...) { return Error(error, "Action candidate failed"); }
    }

public:
    const kernel::DefinitionLease& Definition() const noexcept { return definition_; }
    const NativeWorldDefinition& WorldDefinition() const noexcept { return world_; }
    // Bind operations to the actor's current class, including dynamically spawned classes.
    [[nodiscard]] const native_definition_detail::NativeOperationClass* OperationsFor(
        kernel::PersistentIdentity actor,const kernel::WorldSnapshot& snapshot) const {
        return actor.IsValid() && operation_checks_ && snapshot.entities.contains(actor) ?
            operation_checks_->FindClass(actor.value,snapshot.entities) : nullptr;
    }
    const DefinitionSnapshot& CatalogSnapshot() const noexcept { return definition_.catalog; }
    const worldloom::kernel::WorldRuntime& Runtime() const noexcept { return *runtime_; }
    worldloom::kernel::WorldRuntime* MutableRuntime() noexcept { return runtime_.get(); }
    void SetProjectionAdapter(std::shared_ptr<IWorldSpatialProjectionAdapter> adapter) noexcept {
        projection_adapter_ = std::move(adapter);
    }
    const std::shared_ptr<IWorldSpatialProjectionAdapter>& ProjectionAdapter() const noexcept {
        return projection_adapter_;
    }
    worldloom::kernel::WorldSnapshot Snapshot() const { return runtime_->Snapshot(); }
    worldloom::kernel::WorldCheckpoint Checkpoint() const { return runtime_->ExportCheckpoint(); }
    const Value* CompatibilityReports() const noexcept {
        return core::Member(definition_.Record()->body.content, "compatibility");
    }

    RuntimeError InstantiateClassFields(std::string_view class_tag,
        const std::vector<NativeEntityOverride>& overrides,
        std::map<std::uint32_t, worldloom::kernel::PropertyValue>* out_fields,
        std::string* error = nullptr) const noexcept;

    RuntimeError SpawnClassEntity(std::string_view class_tag,
        const std::vector<NativeEntityOverride>& overrides,
        std::optional<worldloom::kernel::PartitionId> partition_id,
        worldloom::kernel::PersistentIdentity requested_identity,
        worldloom::kernel::EntityReceipt* out_receipt,
        std::string* error = nullptr) noexcept;

    struct QueryOption {
        VersionRef model;
        WorldModelQueryContract contract;
        std::optional<NativeQueryBinding> binding;
    };

    [[nodiscard]] std::vector<QueryOption> QueryOptions() const {
        std::vector<QueryOption> choices;
        for (std::size_t i=0;i<world_.models.size();++i) {
            const auto& reference=world_.models[i].model;
            const auto artifact=models_[i].Definition();
            if (!artifact) continue;
            for (const auto& contract:artifact->contract.queries) {
                bool mapped=false;
                for (const auto& binding:world_.query_bindings) {
                    if (binding.model!=reference) continue;
                    const auto& capabilities=providers_[i]->descriptor.capabilities;
                    if (std::none_of(capabilities.begin(),capabilities.end(),[&](const auto& capability) {
                        return capability.reference==binding.provider && capability.query==contract.id;
                    })) continue;
                    choices.push_back({reference,contract,binding});
                    mapped=true;
                }
                if (!mapped) choices.push_back({reference,contract,{}});
            }
        }
        return choices;
    }

    RuntimeError QueryCapability(std::string_view id, worldloom::kernel::PersistentIdentity subject,
        std::shared_ptr<const NativeCapabilityQueryResult>* output, std::string* error = nullptr) const noexcept;

    RuntimeError SubmitAction(const worldloom::kernel::ActionRequest& request,
                              std::shared_ptr<const worldloom::kernel::ActionReceipt>* output,
                              std::string* error = nullptr,core::Value::Array* observations = nullptr) noexcept;

    RuntimeError StartLongAction(const worldloom::kernel::ActionRequest& request,
        std::shared_ptr<const worldloom::kernel::ActionReceipt>* output, std::string* error = nullptr) noexcept;

    RuntimeError AdvanceLongAction(worldloom::kernel::ActionId action_id, worldloom::kernel::ActionState state,
        std::optional<worldloom::kernel::WorldTime> time, std::uint64_t request_id,
        std::shared_ptr<const worldloom::kernel::ActionReceipt>* output, std::string* error = nullptr) noexcept;

    RuntimeError AdvanceTime(worldloom::kernel::WorldTime target,
                             worldloom::kernel::Revision* out_revision = nullptr,
                             std::string* error = nullptr) noexcept;

    RuntimeError AdvanceModel(const VersionRef& reference, worldloom::kernel::WorldTime target, std::uint32_t boundaries,
                              std::string* error = nullptr) noexcept;

    RuntimeError AdvanceWorld(worldloom::kernel::WorldTime target, std::uint32_t boundaries,
                              std::string* error = nullptr) noexcept;

    RuntimeError Query(const VersionRef& reference, worldloom::kernel::PersistentIdentity subject, std::string_view query,
                       std::shared_ptr<const worldloom::package::WorldModelQueryResult>* output,
                       std::string* error = nullptr) const noexcept;

    RuntimeError RestoreCheckpointChecked(const worldloom::kernel::WorldCheckpoint& checkpoint,
                                          std::string* error = nullptr) noexcept;

    RuntimeError ForkBranch(const NativeRuntimeContext& child_context,
                            std::unique_ptr<DefinitionRuntimeSession>* out_branch,
                            std::string* error = nullptr) const noexcept;

    RuntimeError PlanMigrationTo(const DefinitionCatalog& target_catalog,
                                 const kernel::DefinitionLease& target_definition,
                                 std::vector<std::string>* out_warnings = nullptr,
                                 std::vector<std::string>* out_manual_items = nullptr,
                                 std::string* error = nullptr) const noexcept;

    RuntimeError ApplyMigrationTo(const DefinitionCatalog& target_catalog,
                                  const kernel::DefinitionLease& target_definition,
                                  const NativeRuntimeContext& target_context,
                                  std::string* error = nullptr) noexcept;

    RuntimeError Save(std::vector<std::uint8_t>& output, std::string* error = nullptr) const noexcept;
};

class DefinitionRuntimeFactory {
    using Session = DefinitionRuntimeSession;

    static RuntimeError Build(const DefinitionCatalog& catalog, const kernel::DefinitionLease& supplied,
                              const NativeRuntimeContext& context, const worldloom::kernel::WorldCheckpoint* saved,
                              std::unique_ptr<Session>* output, std::string* error);

public:
    static RuntimeError Create(const DefinitionCatalog& catalog, const kernel::DefinitionLease& definition,
                               const NativeRuntimeContext& context, std::unique_ptr<Session>* output,
                               std::string* error = nullptr) noexcept;

    static RuntimeError Restore(std::span<const std::uint8_t> bytes, const DefinitionCatalog& installed,
                                const NativeRuntimeContext& context, std::unique_ptr<Session>* output,
                                std::string* error = nullptr) noexcept;

    static RuntimeError RestoreFromCheckpoint(const DefinitionCatalog& catalog, const kernel::DefinitionLease& definition,
                                              const NativeRuntimeContext& context,
                                              const worldloom::kernel::WorldCheckpoint& checkpoint,
                                              std::unique_ptr<Session>* output,
                                              std::string* error = nullptr) noexcept;
};

class NonSpatialDefaultProjectionAdapter final : public IWorldSpatialProjectionAdapter {
public:
    explicit NonSpatialDefaultProjectionAdapter(
        std::string display_name = "World",
        core::Value hud_schema = {},
        core::Value controls_schema = {}
    ) : display_name_(std::move(display_name)),
        hud_schema_(std::move(hud_schema)),
        controls_schema_(std::move(controls_schema)) {}

    [[nodiscard]] bool IsSpatial() const noexcept override { return false; }
    [[nodiscard]] std::int32_t Dimensions() const noexcept override { return 0; }
    [[nodiscard]] std::array<std::int32_t, 3> PartitionSize() const noexcept override { return {0, 0, 0}; }
    [[nodiscard]] std::array<std::int32_t, 3> PartitionCoordForPos(double, double, double) const noexcept override { return {0, 0, 0}; }
    void SyncFromSnapshot(const worldloom::kernel::WorldSnapshot&) override {}
    [[nodiscard]] SpatialCellQueryResult QueryCell(std::int32_t, std::int32_t, std::int32_t) const noexcept override { return {}; }
    [[nodiscard]] bool ExportPartitionWlc4(std::int32_t, std::int32_t, std::int32_t, std::uint64_t&, std::uint8_t&,
                                           std::array<std::vector<core::u8>, 4>&) const override { return false; }
    [[nodiscard]] core::Value BuildManifestJson(std::string_view world_key,
                                                 const worldloom::kernel::WorldSnapshot& snap) const override;
    [[nodiscard]] std::vector<ProjectedAudioEvent> DrainAudioEventsAfter(std::uint64_t) const override { return {}; }

private:
    std::string display_name_;
    core::Value hud_schema_;
    core::Value controls_schema_;
};

struct DeclaredState;

namespace ObjectMetadata {
inline constexpr core::u32 ClassTag=1;
inline constexpr core::u32 Name=3;
}

struct PackageContext {
    virtual ~PackageContext()=default;
    std::string extension;
    std::shared_ptr<const DeclaredState> object_state;
    std::shared_ptr<IWorldSpatialProjectionAdapter> projection;
    driver::WorldCapabilityRouter capability_router;
    std::int32_t configured_tick_hz{20};
    std::uint64_t scheduled_history_revisions{};
    enum class ClockPolicy { REALTIME, WHILE_SUBSCRIBED, MANUAL };
    ClockPolicy clock_policy{ClockPolicy::REALTIME};
    kernel::SnapshotEntityFilter snapshot_filter{};
    std::array<core::u32,3> position_fields{};
    std::map<kernel::RuleId,std::string> coordinated_operations;
    std::string participant_class;
    std::string participant_property;
    std::string join_operation;
    kernel::RuleId join_rule{};
    std::set<kernel::RuleId> wrapped_parameters;
    std::map<std::pair<std::string,std::string>,kernel::RuleId> action_variants;
    std::set<kernel::RuleId> author_operations;
    std::set<std::string,std::less<>> privileged_commands;
    [[nodiscard]] bool Restricted(kernel::RuleId rule,std::string_view operation) const {
        return author_operations.contains(rule) || privileged_commands.contains(operation);
    }
    [[nodiscard]] bool Coordinated(kernel::RuleId rule,std::string_view operation) const {
        const auto slot=coordinated_operations.find(rule);
        return slot!=coordinated_operations.end() && slot->second==operation;
    }
    std::map<std::string,kernel::RuleId,std::less<>> actions;
    std::map<kernel::RuleId,std::pair<core::u64,core::u64>> schedule;
    std::vector<kernel::RuleId> ordering;
    core::Value instance_parameters{};
};

struct PackageAssembly {
    std::shared_ptr<PackageContext> context;
    kernel::RelationOptions relations;
    std::vector<NativeFieldBinding> bindings;
    std::vector<narrative::ClassField> fields;
    std::vector<NativeEntityDefinition> entities;
    std::vector<std::string> spawnable;
    std::map<std::string,std::set<std::string>> components;
    std::vector<std::shared_ptr<const NativeModelProvider>> providers;
    std::set<kernel::RuleId> payload_rules;
    std::uint64_t authority{10};
    NativeFieldKey class_tag{"meta","class_tag"};
};

[[nodiscard]] RuntimeError BuildPackageDefinition(
    const PackageAssembly&,
    std::string_view world_def_id,
    std::span<const std::string> capability_ids,
    const core::Value& instantiation_params,
    DefinitionCatalog& out_catalog,
    kernel::DefinitionLease& out_world_lease,
    std::vector<std::shared_ptr<const NativeModelProvider>>& out_providers,
    std::string* out_error = nullptr,
    std::span<const std::shared_ptr<const NativeModelProvider>> extra_providers = {}
);

[[nodiscard]] bool PrepareObjectDefinition(const core::Value& definition,const core::Value& content,
    const core::Value& parameters,const std::string& title,PackageAssembly& assembly,std::string& error);

} // namespace worldloom::package
