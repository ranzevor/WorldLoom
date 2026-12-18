#pragma once

#include <worldloom/narrative/class_definition.hpp>

namespace worldloom::narrative {

struct ClassOperationField {
    std::string subject, component, id;
    bool operator==(const ClassOperationField&) const = default;
};

struct ClassOperationConstraint {
    ~ClassOperationConstraint() = default;
    ClassOperationField field;
    std::string type, unit;
    std::optional<core::Decimal> minimum, maximum;
    std::optional<std::vector<Value>> allowed;
    std::vector<std::optional<VersionRef>> sources = std::vector<std::optional<VersionRef>>(0);
};

struct ClassOperationContract {
    ~ClassOperationContract() = default;
    std::string behavior;
    std::vector<ClassOperationConstraint> eligibility = std::vector<ClassOperationConstraint>(0);
    std::vector<ClassOperationConstraint> outcomes = std::vector<ClassOperationConstraint>(0);
    std::vector<ClassOperationField> writes = std::vector<ClassOperationField>(0);
    std::vector<std::vector<ClassOperationField>> write_scopes = std::vector<std::vector<ClassOperationField>>(0);
    bool relations = false;
    bool spawns = false;
    std::vector<std::optional<VersionRef>> sources = std::vector<std::optional<VersionRef>>(0);
};

namespace class_operation_detail {

inline bool FieldLess(const ClassOperationField& left, const ClassOperationField& right) noexcept {
    if (left.subject != right.subject) return core::Utf8ByteLess(left.subject, right.subject);
    if (left.component != right.component) return core::Utf8ByteLess(left.component, right.component);
    return core::Utf8ByteLess(left.id, right.id);
}

inline Value FieldValue(const ClassOperationField& field) {
    return Value(Value::Object{{"subject", Value(field.subject)}, {"component", Value(field.component)}, {"id", Value(field.id)}});
}

inline bool ParseField(const Value& value, ClassOperationField& field, bool parameter, bool allow_any_subject = false) {
    const auto* subject = kernel::definition_detail::Text(core::Member(value, "subject"));
    const auto* component = kernel::definition_detail::Text(core::Member(value, "component"));
    const auto* id = kernel::definition_detail::Text(core::Member(value, "id"));
    if (!subject || !component || !id || !kernel::definition_detail::Identifier(*id)) return false;
    if (*subject == "parameter") {
        if (!parameter || !component->empty()) return false;
    } else if ((*subject != "actor" && *subject != "target" && (!allow_any_subject || *subject != "any")) ||
        !kernel::definition_detail::Identifier(*component)) return false;
    field = {*subject, *component, *id};
    return true;
}

inline Value SourcesValue(const std::vector<std::optional<VersionRef>>& sources) {
    Value::Array result;
    for (const auto& source : sources)
        result.push_back(source ? kernel::definition_detail::ToValue(*source) : Value("self"));
    return Value(std::move(result));
}

inline bool ParseSources(const Value* value, std::vector<std::optional<VersionRef>>& sources) {
    if (!value) return true;
    const auto* array = std::get_if<Value::Array>(&value->data);
    if (!array) return false;
    for (const auto& item : *array) {
        if (const auto* text = kernel::definition_detail::Text(&item)) {
            if (*text != "self") return false;
            sources.emplace_back();
        } else {
            VersionRef source;
            if (!kernel::definition_detail::Parse(item, source)) return false;
            sources.push_back(std::move(source));
        }
    }
    return true;
}

inline Value ConstraintValue(const ClassOperationConstraint& constraint, bool sources) {
    auto value = FieldValue(constraint.field);
    auto& object = std::get<Value::Object>(value.data);
    object.emplace_back("type", Value(constraint.type));
    object.emplace_back("unit", Value(constraint.unit));
    if (constraint.minimum) object.emplace_back("min", Value(*constraint.minimum));
    if (constraint.maximum) object.emplace_back("max", Value(*constraint.maximum));
    if (constraint.allowed) object.emplace_back("allowed", Value(*constraint.allowed));
    if (sources) object.emplace_back("sources", SourcesValue(constraint.sources));
    return value;
}

inline bool ParseConstraints(const Value& value, std::vector<ClassOperationConstraint>& output, bool parameters) {
    const auto* array = std::get_if<Value::Array>(&value.data);
    if (!array) return false;
    for (const auto& item : *array) {
        ClassOperationConstraint constraint;
        if (!field_class_detail::AllowedMembers(item, {"subject", "component", "id", "type", "unit", "min", "max", "allowed", "sources"}) ||
            !ParseField(item, constraint.field, parameters) || !field_class_detail::ParseDomain(item, constraint) ||
            !ParseSources(core::Member(item, "sources"), constraint.sources)) return false;
        output.push_back(std::move(constraint));
    }
    std::sort(output.begin(), output.end(), [](const auto& left, const auto& right) { return FieldLess(left.field, right.field); });
    return std::adjacent_find(output.begin(), output.end(), [](const auto& left, const auto& right) {
        return left.field == right.field;
    }) == output.end();
}

inline Value OperationValue(const ClassOperationContract& operation, bool sources, bool dynamic = false) {
    Value::Array eligibility, outcomes, writes;
    for (const auto& constraint : operation.eligibility) eligibility.push_back(ConstraintValue(constraint, sources));
    for (const auto& constraint : operation.outcomes) outcomes.push_back(ConstraintValue(constraint, sources));
    for (const auto& field : operation.writes) writes.push_back(FieldValue(field));
    Value::Object object{{"behavior", Value(operation.behavior)}, {"eligibility", Value(std::move(eligibility))},
        {"outcomes", Value(std::move(outcomes))}, {"writes", Value(std::move(writes))}, {"relations", Value(operation.relations)}};
    if (dynamic) object.emplace_back("spawns", Value(operation.spawns));
    if (sources) object.emplace_back("sources", SourcesValue(operation.sources));
    if (sources) {
        Value::Array scopes;
        for (const auto& scope : operation.write_scopes) {
            Value::Array fields;
            for (const auto& field : scope) fields.push_back(FieldValue(field));
            scopes.emplace_back(std::move(fields));
        }
        object.emplace_back("write_scopes", Value(std::move(scopes)));
    }
    return Value(std::move(object));
}

inline bool ParseOperations(const Value& value, std::vector<ClassOperationContract>& output, bool dynamic = false) {
    const auto* array = std::get_if<Value::Array>(&value.data);
    if (!array) return false;
    for (const auto& item : *array) {
        ClassOperationContract operation;
        const auto* behavior = kernel::definition_detail::Text(core::Member(item, "behavior"));
        const auto* eligibility = core::Member(item, "eligibility");
        const auto* outcomes = core::Member(item, "outcomes");
        const auto* writes = core::Member(item, "writes");
        const auto* relations_value = core::Member(item, "relations");
        const auto* relations = relations_value ? std::get_if<bool>(&relations_value->data) : nullptr;
        const auto* spawns_value = core::Member(item, "spawns");
        const auto* spawns = spawns_value ? std::get_if<bool>(&spawns_value->data) : nullptr;
        const auto* fields = writes ? std::get_if<Value::Array>(&writes->data) : nullptr;
        const bool members_ok = dynamic
            ? field_class_detail::AllowedMembers(item, {"behavior", "eligibility", "outcomes", "writes", "relations", "spawns", "sources", "write_scopes"})
            : field_class_detail::AllowedMembers(item, {"behavior", "eligibility", "outcomes", "writes", "relations", "sources", "write_scopes"});
        if (!members_ok || (dynamic && !spawns) || (!dynamic && spawns_value != nullptr) ||
            !behavior || !kernel::definition_detail::Identifier(*behavior) || !eligibility || !outcomes || !fields || !relations ||
            !ParseConstraints(*eligibility, operation.eligibility, true) || !ParseConstraints(*outcomes, operation.outcomes, false) ||
            !ParseSources(core::Member(item, "sources"), operation.sources)) return false;
        operation.behavior = *behavior;
        operation.relations = *relations;
        operation.spawns = spawns ? *spawns : false;
        for (const auto& field : *fields) {
            ClassOperationField parsed;
            if (!field_class_detail::AllowedMembers(field, {"subject", "component", "id"}) || !ParseField(field, parsed, false, dynamic)) return false;
            operation.writes.push_back(std::move(parsed));
        }
        std::sort(operation.writes.begin(), operation.writes.end(), FieldLess);
        if (std::adjacent_find(operation.writes.begin(), operation.writes.end()) != operation.writes.end()) return false;
        if (const auto* write_scopes_value = core::Member(item, "write_scopes")) {
            const auto* scopes = std::get_if<Value::Array>(&write_scopes_value->data);
            if (!scopes) return false;
            for (const auto& scope : *scopes) {
                const auto* entries = std::get_if<Value::Array>(&scope.data);
                if (!entries) return false;
                std::vector<ClassOperationField> parsed_scope;
                for (const auto& entry : *entries) {
                    ClassOperationField field;
                    if (!field_class_detail::AllowedMembers(entry, {"subject", "component", "id"}) || !ParseField(entry, field, false, dynamic)) return false;
                    parsed_scope.push_back(std::move(field));
                }
                std::sort(parsed_scope.begin(), parsed_scope.end(), FieldLess);
                if (std::adjacent_find(parsed_scope.begin(), parsed_scope.end()) != parsed_scope.end()) return false;
                operation.write_scopes.push_back(std::move(parsed_scope));
            }
        }
        output.push_back(std::move(operation));
    }
    std::sort(output.begin(), output.end(), [](const auto& left, const auto& right) { return core::Utf8ByteLess(left.behavior, right.behavior); });
    return std::adjacent_find(output.begin(), output.end(), [](const auto& left, const auto& right) {
        return left.behavior == right.behavior;
    }) == output.end();
}

inline std::string DescribeSources(const std::vector<std::optional<VersionRef>>& sources) {
    std::string result;
    for (const auto& source : sources) {
        if (!result.empty()) result += ", ";
        result += source ? source->resource.id + "@" + source->version + " " + source->content_id : "self";
    }
    return result;
}

inline std::string DescribeDomain(const ClassOperationConstraint& constraint) {
    std::string result = constraint.type + " unit=" + constraint.unit;
    result += " min=" + (constraint.minimum ? constraint.minimum->text : "unbounded");
    result += " max=" + (constraint.maximum ? constraint.maximum->text : "unbounded");
    if (constraint.allowed) {
        result += " allowed=[";
        for (const auto& value : *constraint.allowed) {
            if (const auto* number = std::get_if<core::Decimal>(&value.data)) result += number->text;
            else if (const auto* text = std::get_if<std::string>(&value.data)) result += '"' + *text + '"';
            else result += std::get<bool>(value.data) ? "true" : "false";
            result += ',';
        }
        result += ']';
    }
    return result;
}

inline DefinitionError MergeConstraints(std::vector<ClassOperationConstraint>& target,
    const std::vector<ClassOperationConstraint>& incoming, const std::string& behavior, DefinitionDiagnostic* diagnostic) {
    for (const auto& constraint : incoming) {
        const auto existing = std::find_if(target.begin(), target.end(), [&](const auto& item) { return item.field == constraint.field; });
        if (existing == target.end()) { target.push_back(constraint); continue; }
        const auto previous = *existing;
        if (!field_class_detail::Intersect(*existing, constraint, false))
            return kernel::definition_detail::Fail(diagnostic, DefinitionError::VALIDATION_FAILED,
                behavior + "/" + constraint.field.subject + "/" + constraint.field.component + "/" + constraint.field.id,
                "Operation domains conflict: " + DescribeSources(previous.sources) + " (" + DescribeDomain(previous) + ") and " +
                DescribeSources(constraint.sources) + " (" + DescribeDomain(constraint) + ")");
        existing->sources.insert(existing->sources.end(), constraint.sources.begin(), constraint.sources.end());
    }
    std::sort(target.begin(), target.end(), [](const auto& left, const auto& right) { return FieldLess(left.field, right.field); });
    return DefinitionError::NONE;
}

inline DefinitionError NormalizeImpl(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
    DefinitionDiagnostic* diagnostic, const ResourceRef* target, bool dynamic) {
    using kernel::definition_detail::Fail;
    if (!field_class_detail::AllowedMembers(input.content,
        {"identity", "fields", "behaviors", "operations", "mro", "effective_fields", "effective_behaviors", "effective_operations"}))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "class", "Operation class contains unknown members");
    auto base = input;
    std::erase_if(std::get<Value::Object>(base.content.data), [](const auto& member) {
        return member.first == "operations" || member.first == "effective_operations";
    });
    Value normalized;
    auto code = class_definition_detail::Normalize(base, snapshot, normalized, diagnostic, target);
    if (code != DefinitionError::NONE) return code;
    const auto* local_value = core::Member(input.content, "operations");
    std::vector<ClassOperationContract> local;
    if (!local_value || !ParseOperations(*local_value, local, dynamic))
        return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "operations", "Operation constraints or effect scopes are invalid");
    std::map<std::string, ClassOperationContract> effective;
    const auto merge = [&](std::vector<ClassOperationContract> operations, const std::optional<VersionRef>& source) {
        for (auto& operation : operations) {
            operation.sources = {source};
            operation.write_scopes = {operation.writes};
            for (auto& item : operation.eligibility) item.sources = {source};
            for (auto& item : operation.outcomes) item.sources = {source};
            const auto existing = effective.find(operation.behavior);
            if (existing == effective.end()) { effective.emplace(operation.behavior, std::move(operation)); continue; }
            auto& result = existing->second;
            auto merged = MergeConstraints(result.eligibility, operation.eligibility, operation.behavior, diagnostic);
            if (merged != DefinitionError::NONE) return merged;
            merged = MergeConstraints(result.outcomes, operation.outcomes, operation.behavior, diagnostic);
            if (merged != DefinitionError::NONE) return merged;
            result.write_scopes.push_back(operation.writes);
            for (const auto& field : operation.writes)
                if (std::find(result.writes.begin(), result.writes.end(), field) == result.writes.end()) result.writes.push_back(field);
            std::sort(result.writes.begin(), result.writes.end(), FieldLess);
            result.relations = result.relations && operation.relations;
            result.spawns = result.spawns && operation.spawns;
            result.sources.push_back(source);
        }
        return DefinitionError::NONE;
    };
    for (const auto& ancestor : std::get<Value::Array>(core::Member(normalized, "mro")->data)) {
        VersionRef reference;
        if (!kernel::definition_detail::Parse(ancestor, reference)) return DefinitionError::INVALID_REFERENCE;
        const auto entry = snapshot.Lookup(reference);
        const auto* declarations = entry && entry->record ? core::Member(entry->record->body.content, "operations") : nullptr;
        std::vector<ClassOperationContract> inherited;
        if (!declarations || (!ParseOperations(*declarations, inherited, false) && (!dynamic || !ParseOperations(*declarations, inherited, true))))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, reference.resource.id, "Ancestor operation contracts are invalid");
        code = merge(std::move(inherited), reference);
        if (code != DefinitionError::NONE) return code;
    }
    code = merge(local, std::nullopt);
    if (code != DefinitionError::NONE) return code;
    std::vector<ClassBehaviorBinding> behaviors;
    std::vector<ClassField> fields;
    if (!class_definition_detail::ParseBehaviors(*core::Member(normalized, "effective_behaviors"), behaviors) ||
        !field_class_detail::ParseFields(*core::Member(normalized, "effective_fields"), fields)) return DefinitionError::VALIDATION_FAILED;
    std::set<std::uint64_t> rules;
    for (const auto& behavior : behaviors) {
        if (!effective.contains(behavior.id) || !rules.insert(behavior.rule_id).second)
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, behavior.id, "Each behavior requires one operation contract and a distinct rule");
    }
    for (const auto& [id, operation] : effective) {
        if (std::none_of(behaviors.begin(), behaviors.end(), [&](const auto& behavior) { return behavior.id == id; }))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, id, "Operation contract has no behavior binding");
        for (const auto* constraints : {&operation.eligibility, &operation.outcomes}) {
            for (const auto& constraint : *constraints) {
                if (constraint.field.subject != "actor") continue;
                const auto field = std::find_if(fields.begin(), fields.end(), [&](const auto& item) {
                    return item.component == constraint.field.component && item.id == constraint.field.id;
                });
                auto domain = constraint;
                if (field == fields.end() || field->type != domain.type || field->unit != domain.unit)
                    return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, id + "/" + constraint.field.id, "Actor constraint differs from its declared field");
                ClassOperationConstraint field_domain;
                field_domain.type = field->type; field_domain.unit = field->unit;
                field_domain.minimum = field->minimum; field_domain.maximum = field->maximum; field_domain.allowed = field->allowed;
                if (!field_class_detail::Intersect(domain, field_domain, false))
                    return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, id + "/" + constraint.field.id, "Actor constraint and field domains are disjoint");
            }
        }
        for (const auto& write : operation.writes)
            if (write.subject == "actor" && std::none_of(fields.begin(), fields.end(), [&](const auto& field) {
                return field.component == write.component && field.id == write.id;
            })) return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, id + "/" + write.id, "Operation writes an undeclared actor field");
    }
    Value::Array declarations, resolved;
    for (const auto& operation : local) declarations.push_back(OperationValue(operation, false, dynamic));
    for (const auto& [id, operation] : effective) { (void)id; resolved.push_back(OperationValue(operation, true, dynamic)); }
    auto& object = std::get<Value::Object>(normalized.data);
    object.emplace_back("operations", Value(std::move(declarations)));
    object.emplace_back("effective_operations", Value(std::move(resolved)));
    output = std::move(normalized);
    return DefinitionError::NONE;
}

inline DefinitionError Normalize(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
    DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    return NormalizeImpl(input, snapshot, output, diagnostic, target, false);
}

inline DefinitionError NormalizeDynamic(const DefinitionBody& input, const DefinitionSnapshot& snapshot, Value& output,
    DefinitionDiagnostic* diagnostic, const ResourceRef* target) {
    return NormalizeImpl(input, snapshot, output, diagnostic, target, true);
}

} // namespace class_operation_detail

inline constexpr std::string_view kClassOperationSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:class-definition:2",
 "type":"object","additionalProperties":false,"required":["identity","fields","behaviors","operations"],
 "properties":{
  "identity":{"$ref":"urn:worldloom:field-class:1#/$defs/resource"},
  "fields":{"type":"array","items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
  "behaviors":{"type":"array","items":{"$ref":"urn:worldloom:class-definition:1#/$defs/behavior"}},
  "operations":{"type":"array","items":{"$ref":"#/$defs/operation"}},
  "mro":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
  "effective_fields":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
  "effective_behaviors":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:class-definition:1#/$defs/behavior"}},
  "effective_operations":{"type":"array","readOnly":true,"items":{"$ref":"#/$defs/operation"}}
 },
 "$defs":{
  "field":{"type":"object","additionalProperties":false,"required":["subject","component","id"],"properties":{
   "subject":{"enum":["actor","target"]},"component":{"type":"string","minLength":1},"id":{"type":"string","minLength":1}}},
  "sources":{"type":"array","items":{"oneOf":[{"const":"self"},{"$ref":"urn:worldloom:field-class:1#/$defs/version"}]}},
  "constraint":{"type":"object","additionalProperties":false,"required":["subject","component","id","type","unit"],"properties":{
   "subject":{"enum":["actor","target","parameter"]},"component":{"type":"string"},"id":{"type":"string","minLength":1},
   "type":{"enum":["boolean","integer","number","string"]},"unit":{"type":"string"},"min":{"type":"number"},"max":{"type":"number"},
   "allowed":{"type":"array","minItems":1,"items":{"type":["boolean","number","string"]}},"sources":{"$ref":"#/$defs/sources"}}},
  "operation":{"type":"object","additionalProperties":false,"required":["behavior","eligibility","outcomes","writes","relations"],"properties":{
   "behavior":{"type":"string","minLength":1},"eligibility":{"type":"array","items":{"$ref":"#/$defs/constraint"}},
   "outcomes":{"type":"array","items":{"$ref":"#/$defs/constraint"}},"writes":{"type":"array","items":{"$ref":"#/$defs/field"}},
   "relations":{"type":"boolean"},"sources":{"$ref":"#/$defs/sources"},
   "write_scopes":{"type":"array","readOnly":true,"items":{"type":"array","items":{"$ref":"#/$defs/field"}}}}}
 }
})json";

inline DefinitionError InstallClassOperationSchema(kernel::DefinitionCatalog& catalog, const ResourceRef& resource,
    std::uint64_t expected_revision, VersionRef& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema")
            return kernel::definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "Operation class requires a schema resource");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(kClassOperationSchema.data()), kClassOperationSchema.size());
        VersionRef reference{resource, "2", kernel::definition_detail::Digest(bytes)};
        const auto code = catalog.RegisterArtifact(reference, bytes, expected_revision, class_operation_detail::Normalize, diagnostic);
        if (code == DefinitionError::NONE) output = std::move(reference);
        return code;
    } catch (const std::bad_alloc&) {
        return kernel::definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "Operation class schema allocation failed");
    }
}

inline DefinitionBody ClassOperationBody(const VersionRef& schema, const VersionRef& semantics, const ResourceRef& identity,
    const std::vector<ClassField>& fields, const std::vector<ClassBehaviorBinding>& behaviors,
    const std::vector<ClassOperationContract>& operations, std::vector<DefinitionDependency> parents = {}) {
    auto result = ClassDefinitionBody(schema, semantics, identity, fields, behaviors, std::move(parents));
    Value::Array values;
    for (const auto& operation : operations) values.push_back(class_operation_detail::OperationValue(operation, false, false));
    std::get<Value::Object>(result.content.data).emplace_back("operations", Value(std::move(values)));
    return result;
}

inline constexpr std::string_view kClassDynamicOperationSchema = R"json({
 "$schema":"https://json-schema.org/draft/2020-12/schema","$id":"urn:worldloom:class-definition:3",
 "type":"object","additionalProperties":false,"required":["identity","fields","behaviors","operations"],
 "properties":{
  "identity":{"$ref":"urn:worldloom:field-class:1#/$defs/resource"},
  "fields":{"type":"array","items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
  "behaviors":{"type":"array","items":{"$ref":"urn:worldloom:class-definition:1#/$defs/behavior"}},
  "operations":{"type":"array","items":{"$ref":"#/$defs/operation"}},
  "mro":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
  "effective_fields":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
  "effective_behaviors":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:class-definition:1#/$defs/behavior"}},
  "effective_operations":{"type":"array","readOnly":true,"items":{"$ref":"#/$defs/operation"}}
 },
 "$defs":{
  "field":{"type":"object","additionalProperties":false,"required":["subject","component","id"],"properties":{
   "subject":{"enum":["actor","target","any"]},"component":{"type":"string","minLength":1},"id":{"type":"string","minLength":1}}},
  "sources":{"type":"array","items":{"oneOf":[{"const":"self"},{"$ref":"urn:worldloom:field-class:1#/$defs/version"}]}},
  "constraint":{"type":"object","additionalProperties":false,"required":["subject","component","id","type","unit"],"properties":{
   "subject":{"enum":["actor","target","parameter"]},"component":{"type":"string"},"id":{"type":"string","minLength":1},
   "type":{"enum":["boolean","integer","number","string"]},"unit":{"type":"string"},"min":{"type":"number"},"max":{"type":"number"},
   "allowed":{"type":"array","minItems":1,"items":{"type":["boolean","number","string"]}},"sources":{"$ref":"#/$defs/sources"}}},
  "operation":{"type":"object","additionalProperties":false,"required":["behavior","eligibility","outcomes","writes","relations","spawns"],"properties":{
   "behavior":{"type":"string","minLength":1},"eligibility":{"type":"array","items":{"$ref":"#/$defs/constraint"}},
   "outcomes":{"type":"array","items":{"$ref":"#/$defs/constraint"}},"writes":{"type":"array","items":{"$ref":"#/$defs/field"}},
   "relations":{"type":"boolean"},"spawns":{"type":"boolean"},"sources":{"$ref":"#/$defs/sources"},
   "write_scopes":{"type":"array","readOnly":true,"items":{"type":"array","items":{"$ref":"#/$defs/field"}}}}}
 }
})json";

inline DefinitionError InstallClassDynamicOperationSchema(kernel::DefinitionCatalog& catalog, const ResourceRef& resource,
    std::uint64_t expected_revision, VersionRef& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema")
            return kernel::definition_detail::Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "schema", "Operation class requires a schema resource");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(kClassDynamicOperationSchema.data()), kClassDynamicOperationSchema.size());
        VersionRef reference{resource, "3", kernel::definition_detail::Digest(bytes)};
        const auto code = catalog.RegisterArtifact(reference, bytes, expected_revision, class_operation_detail::NormalizeDynamic, diagnostic);
        if (code == DefinitionError::NONE) output = std::move(reference);
        return code;
    } catch (const std::bad_alloc&) {
        return kernel::definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "Operation class schema allocation failed");
    }
}

inline DefinitionBody ClassDynamicOperationBody(const VersionRef& schema, const VersionRef& semantics, const ResourceRef& identity,
    const std::vector<ClassField>& fields, const std::vector<ClassBehaviorBinding>& behaviors,
    const std::vector<ClassOperationContract>& operations, std::vector<DefinitionDependency> parents = {}) {
    auto result = ClassDefinitionBody(schema, semantics, identity, fields, behaviors, std::move(parents));
    Value::Array values;
    for (const auto& operation : operations) values.push_back(class_operation_detail::OperationValue(operation, false, true));
    std::get<Value::Object>(result.content.data).emplace_back("operations", Value(std::move(values)));
    return result;
}

inline core::ValueError EncodeOperationParameters(const Value& parameters, std::string& output) noexcept {
    try {
        if (!std::holds_alternative<Value::Object>(parameters.data)) return core::ValueError::MALFORMED_ENCODING;
        std::vector<std::uint8_t> bytes;
        const auto code = core::EncodeValue(parameters, bytes);
        if (code != core::ValueError::NONE) return code;
        std::string result(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        output.swap(result);
        return core::ValueError::NONE;
    } catch (const std::bad_alloc&) { return core::ValueError::ALLOCATION_FAILED; }
}

} // namespace worldloom::narrative
