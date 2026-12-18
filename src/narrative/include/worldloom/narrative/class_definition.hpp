#pragma once

#include <worldloom/narrative/field_class.hpp>
#include <charconv>

namespace worldloom::narrative {

struct ClassBehaviorBinding {
    std::string id;
    VersionRef model, capability;
    std::uint64_t rule_id = 0;
    std::optional<VersionRef> source;
};

namespace class_definition_detail {

inline Value BehaviorValue(const ClassBehaviorBinding& behavior, bool include_source) {
    Value::Object value{{"id", Value(behavior.id)}, {"model", kernel::definition_detail::ToValue(behavior.model)},
        {"capability", kernel::definition_detail::ToValue(behavior.capability)},
        {"rule", Value(std::to_string(behavior.rule_id))}};
    if (include_source)
        value.emplace_back("source", behavior.source ? kernel::definition_detail::ToValue(*behavior.source) : Value("self"));
    return Value(std::move(value));
}

inline bool ParseBehaviors(const Value& value, std::vector<ClassBehaviorBinding>& output) {
    const auto* array = std::get_if<Value::Array>(&value.data);
    if (!array) return false;
    for (const auto& item : *array) {
        if (!field_class_detail::AllowedMembers(item, {"id", "model", "capability", "rule", "source"})) return false;
        const auto* id = kernel::definition_detail::Text(core::Member(item, "id"));
        const auto* model = core::Member(item, "model");
        const auto* capability = core::Member(item, "capability");
        const auto* rule = kernel::definition_detail::Text(core::Member(item, "rule"));
        ClassBehaviorBinding behavior;
        if (!id || !kernel::definition_detail::Identifier(*id) || !model || !capability || !rule || rule->empty() ||
            !kernel::definition_detail::Parse(*model, behavior.model) ||
            !kernel::definition_detail::Parse(*capability, behavior.capability) ||
            behavior.model.resource.kind != "model" || behavior.capability.resource.kind != "capability") return false;
        behavior.id = *id;
        const auto parsed = std::from_chars(rule->data(), rule->data() + rule->size(), behavior.rule_id);
        if (parsed.ec != std::errc{} || parsed.ptr != rule->data() + rule->size() || !behavior.rule_id ||
            std::to_string(behavior.rule_id) != *rule) return false;
        if (const auto* source = core::Member(item, "source")) {
            if (const auto* text = kernel::definition_detail::Text(source)) {
                if (*text != "self") return false;
            } else {
                VersionRef reference;
                if (!kernel::definition_detail::Parse(*source, reference)) return false;
                behavior.source = std::move(reference);
            }
        }
        output.push_back(std::move(behavior));
    }
    std::sort(output.begin(), output.end(), [](const auto& left, const auto& right) { return core::Utf8ByteLess(left.id, right.id); });
    return std::adjacent_find(output.begin(), output.end(), [](const auto& left, const auto& right) { return left.id == right.id; }) == output.end();
}

inline void AppendDependencies(std::vector<DefinitionDependency>& dependencies,
                               const std::vector<ClassBehaviorBinding>& behaviors) {
    std::set<VersionRef> models, capabilities;
    for (const auto& behavior : behaviors) {
        models.insert(behavior.model);
        capabilities.insert(behavior.capability);
    }
    for (const auto& model : models) dependencies.push_back({"model", model});
    for (const auto& capability : capabilities) dependencies.push_back({"capability", capability});
}

inline DefinitionError Normalize(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
                                 DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    using kernel::definition_detail::Fail;
    if (!field_class_detail::AllowedMembers(input.content,
        {"identity", "fields", "behaviors", "mro", "effective_fields", "effective_behaviors"}))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "class", "Class contains unknown members");
    const auto* identity = core::Member(input.content, "identity");
    const auto* fields = core::Member(input.content, "fields");
    const auto* behavior_values = core::Member(input.content, "behaviors");
    std::vector<ClassBehaviorBinding> local;
    if (!identity || !fields || !behavior_values || !ParseBehaviors(*behavior_values, local))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "behaviors", "Class behavior bindings are invalid");
    DefinitionBody field_input{input.schema, input.semantics,
        Value(Value::Object{{"identity", *identity}, {"fields", *fields}}), {}};
    for (const auto& dependency : input.dependencies)
        if (dependency.role == "parent" || dependency.role == "trait") field_input.dependencies.push_back(dependency);
    auto dependencies = field_input.dependencies;
    AppendDependencies(dependencies, local);
    if (dependencies != input.dependencies)
        return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "dependencies", "Class dependencies differ from its exact behavior bindings");
    Value normalized;
    const auto result = field_class_detail::Normalize(field_input, snapshot, normalized, diagnostic, target);
    if (result != DefinitionError::NONE) return result;
    std::map<std::string, ClassBehaviorBinding> effective;
    const auto* ancestry = core::Member(normalized, "mro");
    const auto format_ref = [](const VersionRef& ref) {
        return ref.resource.id + "@" + ref.version + " " + ref.content_id;
    };
    for (const auto& ancestor : std::get<Value::Array>(ancestry->data)) {
        VersionRef reference;
        if (!kernel::definition_detail::Parse(ancestor, reference)) return DefinitionError::INVALID_REFERENCE;
        const auto entry = snapshot.Lookup(reference);
        const auto* inherited_value = entry && entry->record ? core::Member(entry->record->body.content, "behaviors") : nullptr;
        std::vector<ClassBehaviorBinding> inherited;
        if (!inherited_value || !ParseBehaviors(*inherited_value, inherited))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, reference.resource.id, "Ancestor behavior declarations are invalid");
        for (auto& behavior : inherited) {
            const auto existing = effective.find(behavior.id);
            if (existing != effective.end() && existing->second.capability != behavior.capability) {
                const std::string prior_src = existing->second.source ? (" from " + format_ref(*existing->second.source)) : std::string();
                return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, behavior.id,
                            "Inherited behavior capability '" + format_ref(existing->second.capability) + "'" + prior_src +
                            " conflicts with '" + format_ref(behavior.capability) + "' from " + format_ref(reference));
            }
            behavior.source = reference;
            effective.try_emplace(behavior.id, std::move(behavior));
        }
    }
    Value::Array local_values, effective_values;
    for (auto& behavior : local) {
        const auto existing = effective.find(behavior.id);
        if (existing != effective.end() && existing->second.capability != behavior.capability) {
            const std::string prior_src = existing->second.source
                ? (" (" + format_ref(*existing->second.source) + ")")
                : std::string();
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, behavior.id,
                        "Behavior override changes exact capability semantics from '" + format_ref(existing->second.capability) + "'" +
                        prior_src + " to '" + format_ref(behavior.capability) + "'");
        }
        behavior.source.reset();
        local_values.push_back(BehaviorValue(behavior, false));
        effective.insert_or_assign(behavior.id, behavior);
    }
    for (const auto& [id, behavior] : effective) {
        (void)id;
        effective_values.push_back(BehaviorValue(behavior, true));
    }
    auto& object = std::get<Value::Object>(normalized.data);
    object.emplace_back("behaviors", Value(std::move(local_values)));
    object.emplace_back("effective_behaviors", Value(std::move(effective_values)));
    output = std::move(normalized);
    return DefinitionError::NONE;
}

} // namespace class_definition_detail

inline constexpr std::string_view kClassDefinitionSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:class-definition:1",
 "type":"object","additionalProperties":false,"required":["identity","fields","behaviors"],
 "properties":{
  "identity":{"$ref":"urn:worldloom:field-class:1#/$defs/resource"},
  "fields":{"type":"array","items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
  "behaviors":{"type":"array","items":{"$ref":"#/$defs/behavior"}},
  "mro":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
  "effective_fields":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
  "effective_behaviors":{"type":"array","readOnly":true,"items":{"$ref":"#/$defs/behavior"}}
 },
 "$defs":{"behavior":{"type":"object","additionalProperties":false,"required":["id","model","capability","rule"],
  "properties":{"id":{"type":"string","minLength":1,"maxLength":256},
   "model":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
   "capability":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
   "rule":{"type":"string","pattern":"^[1-9][0-9]*$"},
   "source":{"oneOf":[{"const":"self"},{"$ref":"urn:worldloom:field-class:1#/$defs/version"}]}}}}
})json";

inline DefinitionError InstallClassDefinitionSchema(kernel::DefinitionCatalog& catalog, const ResourceRef& resource,
    std::uint64_t expected_revision, VersionRef& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema")
            return kernel::definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "Class schema resource kind must be schema");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(kClassDefinitionSchema.data()), kClassDefinitionSchema.size());
        VersionRef reference{resource, "1", kernel::definition_detail::Digest(bytes)};
        const auto result = catalog.RegisterArtifact(reference, bytes, expected_revision, class_definition_detail::Normalize, diagnostic);
        if (result == DefinitionError::NONE) output = std::move(reference);
        return result;
    } catch (const std::bad_alloc&) {
        return kernel::definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "Class schema allocation failed");
    }
}

inline DefinitionBody ClassDefinitionBody(const VersionRef& schema, const VersionRef& semantics,
    const ResourceRef& identity, const std::vector<ClassField>& fields,
    const std::vector<ClassBehaviorBinding>& behaviors, std::vector<DefinitionDependency> parents = {}) {
    auto body = FieldClassBody(schema, semantics, identity, fields, std::move(parents));
    Value::Array values;
    for (const auto& behavior : behaviors) values.push_back(class_definition_detail::BehaviorValue(behavior, false));
    std::get<Value::Object>(body.content.data).emplace_back("behaviors", Value(std::move(values)));
    class_definition_detail::AppendDependencies(body.dependencies, behaviors);
    return body;
}

} // namespace worldloom::narrative
