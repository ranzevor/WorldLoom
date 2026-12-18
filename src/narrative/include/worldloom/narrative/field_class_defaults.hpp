#pragma once

#include <worldloom/narrative/field_class.hpp>

namespace worldloom::narrative {

inline constexpr std::string_view kFieldClassDefaultsSchema = R"json({
  "$schema":"https://json-schema.org/draft/2020-12/schema",
  "$id":"urn:worldloom:field-class:2",
  "type":"object","additionalProperties":false,
  "required":["identity","fields","inherit_defaults"],
  "properties":{
    "identity":{"$ref":"urn:worldloom:field-class:1#/$defs/resource"},
    "origin":{"$ref":"urn:worldloom:field-class:1#/$defs/version"},
    "fields":{"type":"array","items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}},
    "inherit_defaults":{"type":"array","items":{"type":"object","additionalProperties":false,
      "required":["component","id"],"properties":{
        "component":{"type":"string","minLength":1,"maxLength":256},
        "id":{"type":"string","minLength":1,"maxLength":256}}}},
    "mro":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/version"}},
    "effective_fields":{"type":"array","readOnly":true,"items":{"$ref":"urn:worldloom:field-class:1#/$defs/field"}}
  }
})json";

inline DefinitionError InstallFieldClassDefaultsSchema(kernel::DefinitionCatalog& catalog, const ResourceRef& resource,
    std::uint64_t expected_revision, VersionRef& output, DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    try {
        if (resource.kind != "schema") return kernel::definition_detail::Fail(diagnostic,
            DefinitionError::INVALID_REFERENCE, "schema", "Schema resource kind must be schema");
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(kFieldClassDefaultsSchema.data()), kFieldClassDefaultsSchema.size());
        VersionRef reference{resource, "2", kernel::definition_detail::Digest(bytes)};
        const auto error = catalog.RegisterArtifact(reference, bytes, expected_revision,
            [](const auto& input, const auto& snapshot, auto& value, auto* detail, const auto* target) {
                return field_class_detail::NormalizeFields(input, snapshot, value, detail, target, true);
            }, diagnostic);
        if (error == DefinitionError::NONE) output = std::move(reference);
        return error;
    } catch (const std::bad_alloc&) {
        return kernel::definition_detail::Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "schema", "Field default schema allocation failed");
    }
}

inline DefinitionBody FieldClassDefaultsBody(const VersionRef& schema, const VersionRef& semantics,
    const ResourceRef& identity, const std::vector<ClassField>& fields, std::vector<DefinitionDependency> parents = {},
    const std::vector<ClassFieldKey>& inherit_defaults = {}, const std::optional<VersionRef>& origin = {}) {
    auto body = FieldClassBody(schema, semantics, identity, fields, std::move(parents));
    Value::Array keys;
    for (const auto& [component, id] : inherit_defaults)
        keys.emplace_back(Value::Object{{"component", Value(component)}, {"id", Value(id)}});
    std::get<Value::Object>(body.content.data).emplace_back("inherit_defaults", Value(std::move(keys)));
    if (origin) {
        std::get<Value::Object>(body.content.data).emplace_back("origin", kernel::definition_detail::ToValue(*origin));
        body.dependencies.push_back({"origin", *origin});
    }
    return body;
}

} // namespace worldloom::narrative
