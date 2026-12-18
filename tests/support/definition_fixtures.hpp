#pragma once

#include <worldloom/narrative/field_class.hpp>
#include <cassert>

namespace worldloom::tests {

inline kernel::VersionRef InstallArtifact(kernel::DefinitionCatalog& catalog, std::string id,
                                          std::string_view payload, std::string kind = "semantics") {
    const auto bytes = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    kernel::VersionRef reference{{"test", std::move(kind), std::move(id)}, "1", kernel::definition_detail::Digest(bytes)};
    assert(catalog.RegisterArtifact(reference, bytes, catalog.Snapshot().Revision()) == kernel::DefinitionError::NONE);
    return reference;
}

inline narrative::ClassField NumberField(std::string value = "5", std::string minimum = "0",
                                        std::string maximum = "100", std::string unit = "points") {
    narrative::ClassField field;
    field.component = "stats";
    field.id = "health";
    field.type = "number";
    field.unit = std::move(unit);
    field.default_value = core::Value(core::Decimal{std::move(value)});
    field.minimum = core::Decimal{std::move(minimum)};
    field.maximum = core::Decimal{std::move(maximum)};
    return field;
}

struct DefinitionFixture {
    kernel::DefinitionCatalog catalog;
    kernel::VersionRef schema, semantics;
    kernel::ResourceRef operation{"test", "operation", "author-change"};

    DefinitionFixture() {
        assert(narrative::InstallFieldClassSchema(catalog, {"test", "schema", "field-class"}, 0, schema) == kernel::DefinitionError::NONE);
        semantics = InstallArtifact(catalog, "field-semantics", "field-semantics/1");
    }

    kernel::DefinitionBody Body(std::string id, std::vector<narrative::ClassField> fields,
                               std::vector<kernel::DefinitionDependency> parents = {}) const {
        return narrative::FieldClassBody(schema, semantics, {"test", "definition", std::move(id)}, fields, std::move(parents));
    }

    kernel::DefinitionLease Publish(const kernel::DefinitionBody& body, std::string version = "1") {
        kernel::CompiledDefinition compiled;
        kernel::DefinitionDiagnostic diagnostic;
        assert(catalog.Compile(body, compiled, &diagnostic) == kernel::DefinitionError::NONE);
        kernel::ResourceRef resource;
        assert(kernel::definition_detail::Parse(*core::Member(body.content, "identity"), resource));
        kernel::DefinitionLease result;
        assert(catalog.Register(compiled, resource, version, operation, catalog.Snapshot().Revision(), result, &diagnostic) == kernel::DefinitionError::NONE);
        return result;
    }
};

} // namespace worldloom::tests
