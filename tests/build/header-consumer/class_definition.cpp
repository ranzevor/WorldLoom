#include <worldloom/narrative/class_definition.hpp>
#include <worldloom/narrative/class_operation.hpp>

int main() {
    using namespace worldloom;
    kernel::DefinitionCatalog catalog;
    kernel::VersionRef defaults_schema;
    if (narrative::InstallFieldClassDefaultsSchema(catalog, {"consumer", "schema", "defaults"}, catalog.Snapshot().Revision(), defaults_schema) != kernel::DefinitionError::NONE) return 9;
    kernel::VersionRef schema;
    if (narrative::InstallClassDefinitionSchema(catalog, {"consumer", "schema", "class"}, catalog.Snapshot().Revision(), schema) != kernel::DefinitionError::NONE) return 1;
    const std::string text = "consumer class semantics/1";
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    kernel::VersionRef semantics{{"consumer", "semantics", "class"}, "1", kernel::definition_detail::Digest(bytes)};
    if (catalog.RegisterArtifact(semantics, bytes, catalog.Snapshot().Revision()) != kernel::DefinitionError::NONE) return 2;
    const kernel::ResourceRef identity{"consumer", "definition", "object"};
    const auto body = narrative::ClassDefinitionBody(schema, semantics, identity, {}, {});
    kernel::CompiledDefinition compiled;
    if (catalog.Compile(body, compiled) != kernel::DefinitionError::NONE) return 3;
    const std::array<kernel::DefinitionPublication, 1> publications{{
        {identity, "1", body, {"consumer", "operation", "create"}}}};
    kernel::DefinitionBatchResult result;
    if (catalog.PublishBatch({}, publications, catalog.Snapshot().Revision(), result) != kernel::DefinitionError::NONE) return 4;
    if (result.definitions.size() != 1 || result.definitions.front().Record()->reference.content_id != compiled.content_id) return 5;
    kernel::VersionRef operation_schema;
    if (narrative::InstallClassOperationSchema(catalog, {"consumer", "schema", "operations"},
        catalog.Snapshot().Revision(), operation_schema) != kernel::DefinitionError::NONE) return 6;
    const auto operation_body = narrative::ClassOperationBody(operation_schema, semantics,
        {"consumer", "definition", "passive"}, {}, {}, {});
    if (catalog.Compile(operation_body, compiled) != kernel::DefinitionError::NONE) return 7;
    std::string parameters;
    return narrative::EncodeOperationParameters(core::Value(core::Value::Object{}), parameters) == core::ValueError::NONE ? 0 : 8;
}
